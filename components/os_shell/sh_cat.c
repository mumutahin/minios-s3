/*
 * sh_cat.c - the `cat` command: show, join, number AND write files.
 *
 *   cat file...                  show files             cat -n f      number every line
 *   cat a b > c                  join a and b into c    cat -b f      number only non-empty lines
 *   cat a >> c                   append a to c          cat -s f      squeeze repeated empty lines
 *   cat > f                      type text, save it     cat -E f      mark line ends with $
 *   cat >> f                     type text, add to f    cat -T f      show tabs as ^I
 *   cat -n > f   /  cat < f      (also work)            cat -v f      show control characters (^X, M-x)
 *
 * While typing:  Enter = new line, Backspace = erase, Ctrl+U = erase the line,
 *                Ctrl+D (or a line holding only a dot) = finish and save, Ctrl+C = cancel (nothing is written).
 *
 * OS concepts: redirection (> and >>) is done by the command itself because our shell has no pipes;
 * reading the keyboard = reading "standard input" (file descriptor 0).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "os_fs.h"
#include "sh_internal.h"
#include "sh_term.h"

#define CHUNK      1024
#define KB_MAX     (60 * 1024)        /* most text accepted from the keyboard */
#define HOLD_MAX   (64 * 1024)        /* a RAM-file cannot be bigger anyway    */
#define LINE_MAX_C 255

typedef struct {
    bool   number, number_nb, squeeze, ends, tabs, nonprint, raw;
    long   lineno;
    bool   bol, prev_blank;
} fmt_t;

typedef struct {
    bool    to_file, append, hold, started;
    char    path[160];
    char    stage[CHUNK];
    size_t  n;
    char   *held;                     /* hold mode: everything is kept here until we are sure to save it */
    size_t  held_n, held_cap;
    size_t  bytes;                    /* bytes handed to the output file */
    esp_err_t err;
    char    last;                     /* last byte shown on screen (to finish the line) */
    bool    wrote;
} sink_t;

/* ------------------------------------------------------------------ output side */

static void sink_flush(sink_t *s)
{
    if (!s->to_file || s->hold || s->n == 0) {
        s->n = 0;
        return;
    }
    if (s->err == ESP_OK) {
        esp_err_t e = fs_write(s->path, s->stage, s->n, s->append || s->started);
        s->started = true;
        if (e != ESP_OK) {
            s->err = e;
        }
    }
    s->n = 0;
}

static void sink_put(sink_t *s, const char *d, size_t n)
{
    if (!n) {
        return;
    }
    if (!s->to_file) {
        fwrite(d, 1, n, stdout);
        s->last = d[n - 1];
        s->wrote = true;
        return;
    }
    if (s->err != ESP_OK) {
        return;
    }
    s->bytes += n;
    if (s->hold) {
        if (s->held_n + n > HOLD_MAX) {
            s->err = FS_ERR_TOOBIG;
            return;
        }
        if (s->held_n + n > s->held_cap) {
            size_t nc = s->held_cap ? s->held_cap * 2 : 1024;
            while (nc < s->held_n + n) {
                nc *= 2;
            }
            char *nb = heap_caps_realloc(s->held, nc, MALLOC_CAP_8BIT);
            if (!nb) {
                s->err = ESP_ERR_NO_MEM;
                return;
            }
            s->held = nb;
            s->held_cap = nc;
        }
        memcpy(s->held + s->held_n, d, n);
        s->held_n += n;
        return;
    }
    while (n) {
        size_t room = sizeof(s->stage) - s->n, k = n < room ? n : room;
        memcpy(s->stage + s->n, d, k);
        s->n += k;
        d += k;
        n -= k;
        if (s->n == sizeof(s->stage)) {
            sink_flush(s);
        }
    }
}

/* Called when everything went well: really write the held text / the last partial chunk. */
static esp_err_t sink_commit(sink_t *s)
{
    if (!s->to_file) {
        return ESP_OK;
    }
    if (s->hold) {
        if (s->err == ESP_OK) {
            s->err = fs_write(s->path, s->held ? s->held : "", s->held_n, s->append);
        }
    } else {
        sink_flush(s);
    }
    return s->err;
}

/* ------------------------------------------------------------------ the cat transformations */

static void put_number(fmt_t *f, sink_t *s)
{
    char t[24];
    int k = snprintf(t, sizeof(t), "%6ld\t", ++f->lineno);
    sink_put(s, t, (size_t)k);
}

static void put_char(fmt_t *f, sink_t *s, unsigned char c)
{
    char t[8];
    int k = 0;
    if (c == '\t') {
        if (f->tabs) { t[k++] = '^'; t[k++] = 'I'; } else { t[k++] = '\t'; }
    } else if (f->nonprint && c < 32) {
        t[k++] = '^'; t[k++] = (char)(c + 64);
    } else if (f->nonprint && c == 127) {
        t[k++] = '^'; t[k++] = '?';
    } else if (f->nonprint && c >= 128) {
        t[k++] = 'M'; t[k++] = '-';
        unsigned char d = (unsigned char)(c - 128);
        if (d < 32)        { t[k++] = '^'; t[k++] = (char)(d + 64); }
        else if (d == 127) { t[k++] = '^'; t[k++] = '?'; }
        else               { t[k++] = (char)d; }
    } else {
        t[k++] = (char)c;
    }
    sink_put(s, t, (size_t)k);
}

static void fmt_feed(fmt_t *f, sink_t *s, const unsigned char *d, size_t n)
{
    if (f->raw) {
        sink_put(s, (const char *)d, n);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = d[i];
        if (f->bol) {
            if (c == '\n') {                                   /* an empty line */
                if (f->squeeze && f->prev_blank) {
                    continue;
                }
                if (f->number) {
                    put_number(f, s);
                }
                if (f->ends) {
                    sink_put(s, "$", 1);
                }
                sink_put(s, "\n", 1);
                f->prev_blank = true;
                continue;
            }
            if (f->number || f->number_nb) {
                put_number(f, s);
            }
            f->bol = false;
            f->prev_blank = false;
        }
        if (c == '\n') {
            if (f->ends) {
                sink_put(s, "$", 1);
            }
            sink_put(s, "\n", 1);
            f->bol = true;
            continue;
        }
        put_char(f, s, c);
    }
}

/* ------------------------------------------------------------------ input side */

static void cat_err(const char *name, esp_err_t e)
{
    printf("cat: %s: %s\n", name, fs_strerror(e));
}

/* Compare two paths even if one of them goes through the /home -> /flash/home alias. */
static void canon(char *p)
{
    if (strncmp(p, "/flash/home", 11) == 0 && (p[11] == '\0' || p[11] == '/')) {
        memmove(p, p + 6, strlen(p + 6) + 1);
    }
}

static int cat_file(fmt_t *f, sink_t *s, const char *name)
{
    char abs[160];
    fs_abspath(name, abs, sizeof(abs));
    char *buf = heap_caps_malloc(CHUNK, MALLOC_CAP_8BIT);
    if (!buf) {
        printf("cat: out of memory\n");
        return 1;
    }
    size_t off = 0, got = 0;
    int rc = 0;
    for (;;) {
        esp_err_t e = fs_read_at(abs, off, buf, CHUNK, &got);
        if (e != ESP_OK) {
            cat_err(name, e);
            rc = 1;
            break;
        }
        if (got == 0) {
            break;
        }
        fmt_feed(f, s, (const unsigned char *)buf, got);
        off += got;
        if (s->err != ESP_OK) {
            break;
        }
        if (!s->to_file && term_getc(0) == CTRL('C')) {          /* let the user stop a long listing */
            printf("^C\n");
            rc = 1;
            break;
        }
    }
    heap_caps_free(buf);
    return rc;
}

/* Read text from the keyboard.  0 = finished, 1 = cancelled (Ctrl+C), -1 = too much text / no memory. */
static int cat_keyboard(fmt_t *f, sink_t *s)
{
    char *line = heap_caps_malloc(LINE_MAX_C + 2, MALLOC_CAP_8BIT);
    if (!line) {
        return -1;
    }
    printf("[cat: type text. Ctrl+D (or a line with only a dot) finishes, Ctrl+C cancels]\n");
    int len = 0, rc = 0;
    size_t total = 0;
    for (;;) {
        int k = term_getkey(-1);
        if (k == CTRL('C')) {
            printf("^C\n");
            rc = 1;
            break;
        }
        if (k == CTRL('D')) {
            if (len) {
                fmt_feed(f, s, (const unsigned char *)line, (size_t)len);
            }
            printf("\n");
            break;
        }
        if (k == '\n' || k == '\r') {
            printf("\n");
            if (len == 1 && line[0] == '.') {
                break;
            }
            line[len++] = '\n';
            total += (size_t)len;
            fmt_feed(f, s, (const unsigned char *)line, (size_t)len);
            len = 0;
            if (total > KB_MAX || s->err != ESP_OK) {
                printf("cat: input too large or no space left\n");
                rc = -1;
                break;
            }
        } else if (k == 0x7f || k == 0x08) {
            if (len > 0) {
                len--;
                fputs("\b \b", stdout);
            }
        } else if (k == CTRL('U')) {
            while (len > 0) {
                len--;
                fputs("\b \b", stdout);
            }
        } else if ((k >= 0x20 && k < 0x7f) || k == '\t' || (k >= 0x80 && k <= 0xff)) {
            if (len < LINE_MAX_C) {
                line[len++] = (char)k;
                fputc(k, stdout);
            }
        }                                                       /* arrow keys and other sequences: ignored */
        fflush(stdout);
    }
    heap_caps_free(line);
    return rc;
}

/* ------------------------------------------------------------------ the command */

static void cat_usage(void)
{
    printf("usage: cat [-nbsETvAet] [file | -]... [> out | >> out]\n"
           "  -n number all lines      -b number non-empty lines   -s squeeze repeated empty lines\n"
           "  -E show $ at line ends   -T show tabs as ^I          -v show control characters\n"
           "  -A = -vET   -e = -vE   -t = -vT      '-' or no file = read the keyboard\n"
           "  > out  write (replace)   >> out  append               < in  read from file\n"
           "typing: Ctrl+D or a lone '.' saves, Ctrl+C cancels, Ctrl+U erases the line\n");
}

int sh_cmd_cat(int argc, char **argv)
{
    bool n = false, b = false, v = false;
    fmt_t f;
    memset(&f, 0, sizeof(f));
    const char *files[16];
    int nf = 0;
    const char *out = NULL;
    bool append = false, opts = true;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (opts && strcmp(a, "--") == 0) {
            opts = false;
        } else if (strcmp(a, ">") == 0 || strcmp(a, ">>") == 0) {
            if (i + 1 >= argc) {
                printf("cat: missing file name after %s\n", a);
                return 1;
            }
            append = a[1] == '>';
            out = argv[++i];
        } else if (a[0] == '>' && a[1]) {                      /* >file  or  >>file */
            append = a[1] == '>';
            out = a + (append ? 2 : 1);
        } else if (strcmp(a, "<") == 0) {
            if (i + 1 >= argc || nf >= 16) {
                printf("cat: missing file name after <\n");
                return 1;
            }
            files[nf++] = argv[++i];
        } else if (opts && a[0] == '-' && a[1] == '-') {
            if      (!strcmp(a, "--number"))           n = true;
            else if (!strcmp(a, "--number-nonblank"))  b = true;
            else if (!strcmp(a, "--squeeze-blank"))    f.squeeze = true;
            else if (!strcmp(a, "--show-ends"))        f.ends = true;
            else if (!strcmp(a, "--show-tabs"))        f.tabs = true;
            else if (!strcmp(a, "--show-nonprinting")) v = true;
            else if (!strcmp(a, "--show-all"))         { v = true; f.ends = true; f.tabs = true; }
            else if (!strcmp(a, "--help"))             { cat_usage(); return 0; }
            else { printf("cat: unknown option '%s'  (try: cat --help)\n", a); return 1; }
        } else if (opts && a[0] == '-' && a[1]) {
            for (const char *p = a + 1; *p; p++) {
                switch (*p) {
                case 'n': n = true; break;
                case 'b': b = true; break;
                case 's': f.squeeze = true; break;
                case 'E': f.ends = true; break;
                case 'T': f.tabs = true; break;
                case 'v': v = true; break;
                case 'A': v = true; f.ends = true; f.tabs = true; break;
                case 'e': v = true; f.ends = true; break;
                case 't': v = true; f.tabs = true; break;
                case 'u': break;                               /* accepted, ignored (as in GNU cat) */
                default:
                    printf("cat: unknown option -%c  (try: cat --help)\n", *p);
                    return 1;
                }
            }
        } else {
            if (nf >= 16) {
                printf("cat: too many files (max 16)\n");
                return 1;
            }
            files[nf++] = a;
        }
    }
    f.number = n && !b;
    f.number_nb = b;
    f.nonprint = v;
    f.raw = !(f.number || f.number_nb || f.squeeze || f.ends || f.tabs || f.nonprint);
    f.bol = true;
    if (nf == 0) {
        files[nf++] = "-";
    }

    /* Check every input BEFORE touching the output file, so a typo never destroys data. */
    char oabs[160] = "";
    if (out) {
        fs_abspath(out, oabs, sizeof(oabs));
        canon(oabs);
    }
    bool uses_kb = false;
    int bad = 0;
    for (int i = 0; i < nf; i++) {
        if (strcmp(files[i], "-") == 0) {
            uses_kb = true;
            continue;
        }
        char abs[160];
        fs_abspath(files[i], abs, sizeof(abs));
        fs_dirent_t st;
        esp_err_t e = fs_stat(abs, &st);
        if (e != ESP_OK) {
            cat_err(files[i], e);
            bad++;
        } else if (st.is_dir) {
            printf("cat: %s: Is a directory\n", files[i]);
            bad++;
        } else if (out) {
            canon(abs);
            if (strcmp(abs, oabs) == 0) {
                printf("cat: %s: input file is output file\n", files[i]);
                bad++;
            }
        }
    }
    if (bad && out) {
        printf("cat: nothing written to %s\n", out);
        return 1;
    }

    sink_t *s = heap_caps_calloc(1, sizeof(sink_t), MALLOC_CAP_8BIT);
    if (!s) {
        printf("cat: out of memory\n");
        return 1;
    }
    int rc = bad ? 1 : 0;
    if (out) {
        s->to_file = true;
        s->append = append;
        s->hold = uses_kb;                                     /* keyboard text is saved only when finished */
        fs_abspath(out, s->path, sizeof(s->path));
        if (!s->hold && !append) {
            esp_err_t e = fs_write(s->path, "", 0, false);     /* like the shell: ">" creates / empties the file first */
            if (e != ESP_OK) {
                cat_err(out, e);
                heap_caps_free(s);
                return 1;
            }
            s->started = true;
        }
    }

    bool cancelled = false;
    for (int i = 0; i < nf && !cancelled; i++) {
        if (strcmp(files[i], "-") == 0) {
            int k = cat_keyboard(&f, s);
            if (k == 1) {
                cancelled = true;
            } else if (k < 0) {
                rc = 1;
                break;
            }
        } else {
            rc |= cat_file(&f, s, files[i]);
        }
        if (s->err != ESP_OK) {
            break;
        }
    }

    if (cancelled) {
        if (out) {
            printf("cat: cancelled, %s was not changed\n", out);
        }
        rc = 1;
    } else {
        esp_err_t e = sink_commit(s);
        if (e != ESP_OK) {
            cat_err(out ? out : "output", e);
            rc = 1;
        } else if (out) {
            printf("[wrote %s: %u bytes]\n", out, (unsigned)s->bytes);
        }
    }
    if (!out && s->wrote && s->last != '\n') {
        printf("\n");                                          /* keep the prompt on its own line */
    }
    heap_caps_free(s->held);
    heap_caps_free(s);
    return rc;
}
