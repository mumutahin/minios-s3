/*
 * sh_nano.c - `nano`: a small full-screen text editor in the style of GNU nano.
 *
 *   nano file          edit (or create) a file        nano -l file   show line numbers
 *   nano +20 file      start at line 20               nano           empty buffer, asks for a name when saving
 *
 * Keys (the real nano keys):
 *   Ctrl+O write out (save)   Ctrl+X exit        Ctrl+W search (Alt+W = next)   Ctrl+K cut line   Ctrl+U paste
 *   Ctrl+R insert a file      Ctrl+G help        Ctrl+_ (or Alt+G) go to line   Ctrl+C show position
 *   arrow keys, Home/End, PgUp/PgDn  -- or without them:  Ctrl+B/F left/right, Ctrl+P/N up/down,
 *   Ctrl+A/E start/end of line, Ctrl+Y/V page up/down.   Ctrl+D or Del deletes, Backspace erases, Alt+N line numbers.
 *
 * OS concepts: the editor keeps the file in RAM (an array of lines) and only touches the file system when you
 * save, through the same VFS calls every command uses. It runs in the shell's own task, reading the keyboard
 * as "standard input". Files under /home are stored in flash and survive a reboot.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "os_fs.h"
#include "sh_internal.h"
#include "sh_term.h"

#define NANO_VER   "1.0"
#define MAX_BYTES  (60 * 1024)           /* file size limit (also the size limit of a RAM file) */
#define MAX_LINES  3000
#define TABW       4

typedef struct { char *s; int len, cap; } line_t;

typedef struct {
    line_t *ln;
    int     n, cap;
    int     cy, cx;                      /* cursor: line, byte offset in the line               */
    int     top, left;                   /* first visible line, first visible screen column     */
    int     want;                        /* column we want to stay in when moving up/down       */
    bool    dirty, numbers, cut_chain, has_name;
    size_t  bytes;                       /* characters + line separators (saved file = this + 1) */
    char    path[160], shown[96];
    char   *cut;
    int     cut_n, cut_cap;
    char    msg[100], find[64];
    int     rows, cols;
    term_screen_t *scr;
} ed_t;

static void *nalloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
}

static void *nrealloc(void *old, size_t n)
{
    void *p = heap_caps_realloc(old, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_realloc(old, n, MALLOC_CAP_8BIT);
}

static void say(ed_t *e, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(ed_t *e, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->msg, sizeof(e->msg), fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------ text helpers (UTF-8 aware) */

static int next_off(const line_t *l, int i)
{
    i++;
    while (i < l->len && (l->s[i] & 0xC0) == 0x80) {
        i++;
    }
    return i;
}

static int prev_off(const line_t *l, int i)
{
    i--;
    while (i > 0 && (l->s[i] & 0xC0) == 0x80) {
        i--;
    }
    return i < 0 ? 0 : i;
}

static int cwidth(unsigned char c, int col)
{
    if (c == '\t') return TABW - (col % TABW);
    if (c < 32 || c == 127) return 2;                    /* shown as ^X */
    if ((c & 0xC0) == 0x80) return 0;
    return 1;
}

static int col_of(const line_t *l, int upto)
{
    int col = 0;
    for (int i = 0; i < upto && i < l->len; i++) {
        col += cwidth((unsigned char)l->s[i], col);
    }
    return col;
}

static int off_for_col(const line_t *l, int col)
{
    int i = 0, c = 0;
    while (i < l->len) {
        int j = next_off(l, i);
        int w = cwidth((unsigned char)l->s[i], c);
        if (c + w > col) {
            break;
        }
        c += w;
        i = j;
    }
    return i;
}

/* ------------------------------------------------------------------ the buffer */

static bool ln_reserve(line_t *l, int need)
{
    if (need <= l->cap) {
        return true;
    }
    int nc = l->cap ? l->cap : 16;
    while (nc < need) {
        nc *= 2;
    }
    char *p = nrealloc(l->s, (size_t)nc);
    if (!p) {
        return false;
    }
    l->s = p;
    l->cap = nc;
    return true;
}

static bool ed_add_line(ed_t *e, int at)                 /* insert an empty line at index `at` */
{
    if (e->n >= MAX_LINES) {
        return false;
    }
    if (e->n >= e->cap) {
        int nc = e->cap ? e->cap * 2 : 64;
        line_t *p = nrealloc(e->ln, sizeof(line_t) * (size_t)nc);
        if (!p) {
            return false;
        }
        e->ln = p;
        e->cap = nc;
    }
    memmove(&e->ln[at + 1], &e->ln[at], sizeof(line_t) * (size_t)(e->n - at));
    memset(&e->ln[at], 0, sizeof(line_t));
    if (!ln_reserve(&e->ln[at], 16)) {
        memmove(&e->ln[at], &e->ln[at + 1], sizeof(line_t) * (size_t)(e->n - at));
        return false;
    }
    e->ln[at].s[0] = '\0';
    e->n++;
    return true;
}

static void ed_del_line(ed_t *e, int at)
{
    heap_caps_free(e->ln[at].s);
    memmove(&e->ln[at], &e->ln[at + 1], sizeof(line_t) * (size_t)(e->n - at - 1));
    e->n--;
}

static void touch(ed_t *e)
{
    e->dirty = true;
    e->cut_chain = false;
}

static void set_want(ed_t *e) { e->want = col_of(&e->ln[e->cy], e->cx); }

static bool ed_insert_char(ed_t *e, unsigned char c)
{
    if (e->bytes + 1 > MAX_BYTES) {
        say(e, "File too large for this editor (limit %d KB)", MAX_BYTES / 1024);
        return false;
    }
    line_t *l = &e->ln[e->cy];
    if (!ln_reserve(l, l->len + 2)) {
        say(e, "Out of memory");
        return false;
    }
    memmove(l->s + e->cx + 1, l->s + e->cx, (size_t)(l->len - e->cx));
    l->s[e->cx] = (char)c;
    l->len++;
    l->s[l->len] = '\0';
    e->cx++;
    e->bytes++;
    touch(e);
    return true;
}

static bool ed_newline(ed_t *e)
{
    if (e->bytes + 1 > MAX_BYTES || e->n >= MAX_LINES) {
        say(e, "File too large for this editor (limit %d KB / %d lines)", MAX_BYTES / 1024, MAX_LINES);
        return false;
    }
    if (!ed_add_line(e, e->cy + 1)) {
        say(e, "Out of memory");
        return false;
    }
    line_t *a = &e->ln[e->cy], *b = &e->ln[e->cy + 1];
    int tail = a->len - e->cx;
    if (!ln_reserve(b, tail + 1)) {
        ed_del_line(e, e->cy + 1);
        say(e, "Out of memory");
        return false;
    }
    memcpy(b->s, a->s + e->cx, (size_t)tail);
    b->len = tail;
    b->s[tail] = '\0';
    a->len = e->cx;
    a->s[a->len] = '\0';
    e->cy++;
    e->cx = 0;
    e->bytes++;
    touch(e);
    return true;
}

static void ed_join_next(ed_t *e)                        /* append line cy+1 to line cy */
{
    line_t *a = &e->ln[e->cy], *b = &e->ln[e->cy + 1];
    if (!ln_reserve(a, a->len + b->len + 1)) {
        say(e, "Out of memory");
        return;
    }
    memcpy(a->s + a->len, b->s, (size_t)b->len);
    a->len += b->len;
    a->s[a->len] = '\0';
    ed_del_line(e, e->cy + 1);
    e->bytes--;
    touch(e);
}

static void ed_backspace(ed_t *e)
{
    line_t *l = &e->ln[e->cy];
    if (e->cx > 0) {
        int p = prev_off(l, e->cx), k = e->cx - p;
        memmove(l->s + p, l->s + e->cx, (size_t)(l->len - e->cx));
        l->len -= k;
        l->s[l->len] = '\0';
        e->cx = p;
        e->bytes -= (size_t)k;
        touch(e);
    } else if (e->cy > 0) {
        e->cy--;
        e->cx = e->ln[e->cy].len;
        ed_join_next(e);
    }
}

static void ed_delete(ed_t *e)
{
    line_t *l = &e->ln[e->cy];
    if (e->cx < l->len) {
        int q = next_off(l, e->cx), k = q - e->cx;
        memmove(l->s + e->cx, l->s + q, (size_t)(l->len - q));
        l->len -= k;
        l->s[l->len] = '\0';
        e->bytes -= (size_t)k;
        touch(e);
    } else if (e->cy + 1 < e->n) {
        ed_join_next(e);
    }
}

static bool ed_insert_text(ed_t *e, const char *t, int n)
{
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)t[i];
        if (c == '\r') {
            continue;                                    /* Windows line ends */
        }
        if (c == '\n' ? !ed_newline(e) : !ed_insert_char(e, c)) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------ files */

static char *load_text(const char *abs, size_t *outlen, esp_err_t *err)
{
    char *b = nalloc(MAX_BYTES + 2048);
    if (!b) {
        *err = ESP_ERR_NO_MEM;
        return NULL;
    }
    size_t n = 0, got = 0;
    for (;;) {
        esp_err_t r = fs_read_at(abs, n, b + n, 1024, &got);
        if (r != ESP_OK) {
            *err = r;
            heap_caps_free(b);
            return NULL;
        }
        if (!got) {
            break;
        }
        n += got;
        if (n > MAX_BYTES) {
            *err = FS_ERR_TOOBIG;
            heap_caps_free(b);
            return NULL;
        }
    }
    b[n] = '\0';
    *outlen = n;
    *err = ESP_OK;
    return b;
}

static bool ed_save(ed_t *e, const char *abs)
{
    size_t total = 0;
    for (int i = 0; i < e->n; i++) {
        total += (size_t)e->ln[i].len + 1;
    }
    if (e->n == 1 && e->ln[0].len == 0) {
        total = 0;                                       /* an empty buffer is an empty file */
    }
    char *buf = nalloc(total + 1);
    if (!buf) {
        say(e, "Out of memory");
        return false;
    }
    size_t o = 0;
    for (int i = 0; total && i < e->n; i++) {
        memcpy(buf + o, e->ln[i].s, (size_t)e->ln[i].len);
        o += (size_t)e->ln[i].len;
        buf[o++] = '\n';
    }
    esp_err_t r = fs_write(abs, buf, total, false);
    heap_caps_free(buf);
    if (r != ESP_OK) {
        say(e, "Error writing %s: %s", abs, fs_strerror(r));
        return false;
    }
    say(e, "Wrote %d line%s (%u bytes)", e->n, e->n == 1 ? "" : "s", (unsigned)total);
    return true;
}

/* ------------------------------------------------------------------ drawing */

static int digits(int v) { int d = 1; while (v >= 10) { v /= 10; d++; } return d; }

static void draw_text(lb_t *lb, const line_t *l, int left, int tw)
{
    int col = 0;
    for (int i = 0; i < l->len && col < left + tw;) {
        unsigned char c = (unsigned char)l->s[i];
        int j = next_off(l, i), w = cwidth(c, col);
        if (c == '\t') {
            for (int k = 0; k < w; k++) {
                if (col + k >= left && col + k < left + tw) {
                    lb_putn(lb, " ", 1);
                }
            }
        } else if (c < 32 || c == 127) {
            char t[2] = { '^', c == 127 ? '?' : (char)(c + 64) };
            lb_attr(lb, "\x1b[7m");
            for (int k = 0; k < 2; k++) {
                if (col + k >= left && col + k < left + tw) {
                    lb_putn(lb, &t[k], 1);
                }
            }
            lb_attr(lb, "\x1b[0m");
        } else if (col >= left) {
            lb_putn(lb, l->s + i, j - i);
        }
        col += w;
        i = j;
    }
}

typedef struct { const char *key, *label; } bar_t;

static void draw_bar(term_screen_t *s, int row, int cols, const bar_t *b, int count)
{
    lb_t lb;
    scr_row(s, row, &lb);
    int cell = cols / 6 < 10 ? 10 : cols / 6;
    for (int i = 0; i < count; i++) {
        lb_pad(&lb, i * cell);
        lb_attr(&lb, "\x1b[7m");
        lb_puts(&lb, b[i].key);
        lb_attr(&lb, "\x1b[0m");
        lb_putn(&lb, " ", 1);
        lb_puts(&lb, b[i].label);
    }
}

static void scroll_to_cursor(ed_t *e, int th, int tw)
{
    if (e->cy < e->top) e->top = e->cy;
    if (e->cy >= e->top + th) e->top = e->cy - th + 1;
    int col = col_of(&e->ln[e->cy], e->cx);
    if (col < tw - 1) {
        e->left = 0;
    } else if (col < e->left) {
        e->left = col - tw / 2 > 0 ? col - tw / 2 : 0;
    } else if (col >= e->left + tw) {
        e->left = col - tw / 2;
    }
}

enum { M_EDIT, M_PROMPT, M_ASK };

static void ed_draw(ed_t *e, int mode, const char *label, const char *pbuf)
{
    int th = e->rows - 4;
    int gw = e->numbers ? (digits(e->n) < 3 ? 3 : digits(e->n)) + 1 : 0;
    int tw = e->cols - gw;
    scroll_to_cursor(e, th, tw);
    scr_begin(e->scr);
    lb_t lb;

    scr_row(e->scr, 0, &lb);                             /* title bar */
    lb_attr(&lb, "\x1b[7m");
    lb_puts(&lb, "  MiniOS nano " NANO_VER);
    const char *nm = e->has_name ? e->shown : "New Buffer";
    lb_pad(&lb, (e->cols - (int)strlen(nm)) / 2);
    lb_puts(&lb, nm);
    lb_pad(&lb, e->cols - 10);
    lb_puts(&lb, e->dirty ? "Modified" : "");
    lb_pad(&lb, e->cols);
    lb_attr(&lb, "\x1b[0m");

    for (int r = 0; r < th; r++) {                       /* the text */
        int li = e->top + r;
        scr_row(e->scr, 1 + r, &lb);
        if (li >= e->n) {
            continue;
        }
        if (gw) {
            lb_attr(&lb, "\x1b[36m");
            lb_printf(&lb, "%*d ", gw - 1, li + 1);
            lb_attr(&lb, "\x1b[0m");
        }
        draw_text(&lb, &e->ln[li], e->left, tw);
    }

    int cr = 1 + e->cy - e->top, cc = gw + col_of(&e->ln[e->cy], e->cx) - e->left;
    scr_row(e->scr, e->rows - 3, &lb);                   /* status / prompt line */
    if (mode == M_EDIT) {
        if (e->msg[0]) {
            int len = (int)strlen(e->msg) + 4;
            lb_pad(&lb, (e->cols - len) / 2);
            lb_attr(&lb, "\x1b[7m");
            lb_printf(&lb, "[ %s ]", e->msg);
            lb_attr(&lb, "\x1b[0m");
        }
    } else {
        lb_attr(&lb, "\x1b[1m");
        lb_puts(&lb, label);
        lb_attr(&lb, "\x1b[0m");
        if (mode == M_PROMPT) {
            lb_puts(&lb, pbuf);
        }
        cr = e->rows - 3;
        cc = lb.vis < e->cols - 1 ? lb.vis : e->cols - 1;
    }

    static const bar_t b1[] = { {"^G", "Help"}, {"^O", "Write Out"}, {"^W", "Where Is"}, {"^K", "Cut"}, {"^C", "Cur Pos"}, {"^_", "Go To Line"} };
    static const bar_t b2[] = { {"^X", "Exit"}, {"^R", "Read File"}, {"^Y", "Prev Page"}, {"^V", "Next Page"}, {"^U", "Paste"}, {"^L", "Redraw"} };
    static const bar_t p1[] = { {"^C", "Cancel"} };
    static const bar_t a1[] = { {"Y", "Yes"}, {"N", "No"}, {"^C", "Cancel"} };
    if (mode == M_EDIT) {
        draw_bar(e->scr, e->rows - 2, e->cols, b1, 6);
        draw_bar(e->scr, e->rows - 1, e->cols, b2, 6);
    } else {
        draw_bar(e->scr, e->rows - 2, e->cols, mode == M_PROMPT ? p1 : a1, mode == M_PROMPT ? 1 : 3);
    }
    scr_flush(e->scr, cr, cc);
}

/* ------------------------------------------------------------------ prompts */

static int ed_prompt(ed_t *e, const char *label, char *buf, int cap)   /* 1 = Enter, 0 = cancelled */
{
    int len = (int)strlen(buf);
    for (;;) {
        ed_draw(e, M_PROMPT, label, buf);
        int k = term_getkey(-1);
        if (k == '\n' || k == '\r') {
            return 1;
        }
        if (k == CTRL('C') || k == 0x1b) {
            return 0;
        }
        if (k == 0x7f || k == 0x08) {
            while (len > 0) {
                len--;
                if (((unsigned char)buf[len] & 0xC0) != 0x80) {
                    break;
                }
            }
            buf[len] = '\0';
        } else if (k == CTRL('U')) {
            len = 0;
            buf[0] = '\0';
        } else if (((k >= 0x20 && k < 0x7f) || (k >= 0x80 && k <= 0xff)) && len < cap - 1) {
            buf[len++] = (char)k;
            buf[len] = '\0';
        }
    }
}

static int ed_ask(ed_t *e, const char *question)         /* 'y', 'n' or 0 (cancel) */
{
    for (;;) {
        ed_draw(e, M_ASK, question, "");
        int k = term_getkey(-1);
        if (k == 'y' || k == 'Y') return 'y';
        if (k == 'n' || k == 'N') return 'n';
        if (k == CTRL('C') || k == 0x1b) return 0;
    }
}

static bool ed_write_out(ed_t *e)
{
    char name[160];
    snprintf(name, sizeof(name), "%s", e->has_name ? e->shown : "");
    if (!ed_prompt(e, "File Name to Write: ", name, sizeof(name)) || !name[0]) {
        say(e, "Cancelled");
        return false;
    }
    char abs[160];
    fs_abspath(name, abs, sizeof(abs));
    if (!e->has_name || strcmp(abs, e->path) != 0) {
        fs_dirent_t st;
        if (fs_stat(abs, &st) == ESP_OK) {
            if (st.is_dir) {
                say(e, "%s is a directory", name);
                return false;
            }
            if (ed_ask(e, "File exists. OVERWRITE? (Y/N)") != 'y') {
                say(e, "Cancelled");
                return false;
            }
        }
    }
    if (!ed_save(e, abs)) {
        return false;
    }
    snprintf(e->path, sizeof(e->path), "%s", abs);
    snprintf(e->shown, sizeof(e->shown), "%.95s", name);
    e->has_name = true;
    e->dirty = false;
    return true;
}

/* ------------------------------------------------------------------ commands */

static bool match_ci(const char *h, const char *nd, int nl)
{
    for (int i = 0; i < nl; i++) {
        char a = h[i], b = nd[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return false;
    }
    return true;
}

static void ed_search(ed_t *e, bool ask)
{
    if (ask) {
        char buf[64] = "";
        char label[96];
        if (e->find[0]) snprintf(label, sizeof(label), "Search [%.40s]: ", e->find); else snprintf(label, sizeof(label), "Search: ");
        if (!ed_prompt(e, label, buf, sizeof(buf))) {
            say(e, "Cancelled");
            return;
        }
        if (buf[0]) {
            snprintf(e->find, sizeof(e->find), "%s", buf);
        }
    }
    if (!e->find[0]) {
        say(e, "No current search pattern");
        return;
    }
    int nl = (int)strlen(e->find);
    for (int step = 0; step <= e->n; step++) {
        int li = (e->cy + step) % e->n;
        const line_t *l = &e->ln[li];
        int from = 0;
        if (step == 0) {
            from = e->cx < l->len ? next_off(l, e->cx) : l->len + 1;
        }
        for (int i = from; i + nl <= l->len; i++) {
            if (match_ci(l->s + i, e->find, nl)) {
                bool wrapped = e->cy + step >= e->n;
                e->cy = li;
                e->cx = i;
                set_want(e);
                if (wrapped) say(e, "Search Wrapped");
                return;
            }
        }
    }
    say(e, "\"%.50s\" not found", e->find);
}

static void ed_goto(ed_t *e)
{
    char buf[40] = "";
    if (!ed_prompt(e, "Enter line number, column number: ", buf, sizeof(buf)) || !buf[0]) {
        say(e, "Cancelled");
        return;
    }
    int ln = 0, col = 1;
    if (sscanf(buf, "%d , %d", &ln, &col) < 1 && sscanf(buf, "%d", &ln) < 1) {
        say(e, "Invalid line number");
        return;
    }
    if (ln < 1) ln = 1;
    if (ln > e->n) ln = e->n;
    e->cy = ln - 1;
    e->cx = off_for_col(&e->ln[e->cy], col > 1 ? col - 1 : 0);
    set_want(e);
}

static void ed_curpos(ed_t *e)
{
    size_t before = 0;
    for (int i = 0; i < e->cy; i++) {
        before += (size_t)e->ln[i].len + 1;
    }
    before += (size_t)e->cx + 1;
    const line_t *l = &e->ln[e->cy];
    int col = col_of(l, e->cx) + 1, cols = col_of(l, l->len) + 1;
    size_t tot = e->bytes + ((e->n == 1 && e->ln[0].len == 0) ? 0 : 1);   /* + the final newline written on save */
    if (tot == 0) tot = 1;
    say(e, "line %d/%d (%d%%), col %d/%d (%d%%), char %u/%u (%d%%)", e->cy + 1, e->n, (e->cy + 1) * 100 / e->n, col, cols,
        col * 100 / cols, (unsigned)before, (unsigned)tot, (int)(before * 100 / tot));
}

static void ed_cut(ed_t *e)
{
    line_t *l = &e->ln[e->cy];
    bool chain = e->cut_chain;
    if (!chain) {
        e->cut_n = 0;
    }
    int need = e->cut_n + l->len + 2;
    if (need > e->cut_cap) {
        int nc = need < 256 ? 256 : need * 2;
        char *p = nrealloc(e->cut, (size_t)nc);
        if (!p) {
            say(e, "Out of memory");
            return;
        }
        e->cut = p;
        e->cut_cap = nc;
    }
    memcpy(e->cut + e->cut_n, l->s, (size_t)l->len);
    e->cut_n += l->len;
    e->cut[e->cut_n++] = '\n';
    if (e->n == 1) {
        e->bytes -= (size_t)l->len;
        l->len = 0;
        l->s[0] = '\0';
    } else {
        e->bytes -= (size_t)l->len + 1;
        ed_del_line(e, e->cy);
        if (e->cy >= e->n) {
            e->cy = e->n - 1;
        }
    }
    e->cx = 0;
    set_want(e);
    touch(e);
    e->cut_chain = true;                                 /* a second Ctrl+K adds to the same cut buffer */
}

static void ed_uncut(ed_t *e)
{
    if (e->cut_n == 0) {
        say(e, "Cutbuffer is empty");
        return;
    }
    e->cx = 0;                                           /* whole lines go in above the cursor line */
    ed_insert_text(e, e->cut, e->cut_n);
    set_want(e);
}

static void ed_read_file(ed_t *e)
{
    char name[160] = "";
    if (!ed_prompt(e, "File to insert: ", name, sizeof(name)) || !name[0]) {
        say(e, "Cancelled");
        return;
    }
    char abs[160];
    fs_abspath(name, abs, sizeof(abs));
    size_t n;
    esp_err_t r;
    char *t = load_text(abs, &n, &r);
    if (!t) {
        say(e, "Error reading %s: %s", name, fs_strerror(r));
        return;
    }
    int before = e->n;
    ed_insert_text(e, t, (int)n);
    heap_caps_free(t);
    set_want(e);
    say(e, "Read %d line%s", e->n - before + 1, e->n - before == 0 ? "" : "s");
}

static void ed_help(ed_t *e)
{
    static const char *const h[] = {
        "MiniOS nano - help                                   (any key returns)",
        "",
        "  Ctrl+O  Write Out (save)         Ctrl+X  Exit",
        "  Ctrl+W  Where Is (search)        Alt+W   search again",
        "  Ctrl+K  Cut the line             Ctrl+U  Paste (uncut)",
        "  Ctrl+R  Read (insert) a file     Ctrl+_  Go to line [,column]   (or Alt+G)",
        "  Ctrl+C  Show the cursor position Ctrl+L  Redraw the screen",
        "  Alt+N   Turn line numbers on/off",
        "",
        "  Moving: arrow keys, Home, End, PgUp, PgDn  - or  Ctrl+B back, Ctrl+F forward,",
        "          Ctrl+P previous line, Ctrl+N next line, Ctrl+A start, Ctrl+E end,",
        "          Ctrl+Y page up, Ctrl+V page down",
        "  Editing: type to insert, Backspace erases, Del or Ctrl+D deletes, Enter = new line",
        "",
        "  Files under /home are kept in flash and survive a reboot; /tmp is RAM only.",
        "  Limit: 60 KB per file, 3000 lines.",
    };
    scr_begin(e->scr);
    for (int i = 0; i < (int)(sizeof(h) / sizeof(h[0])) && i < e->rows; i++) {
        lb_t lb;
        scr_row(e->scr, i, &lb);
        if (i == 0) lb_attr(&lb, "\x1b[7m");
        lb_puts(&lb, h[i]);
        if (i == 0) { lb_pad(&lb, e->cols); lb_attr(&lb, "\x1b[0m"); }
    }
    scr_flush(e->scr, -1, 0);
    term_getkey(-1);
}

/* ------------------------------------------------------------------ main loop */

static void ed_move_vert(ed_t *e, int delta)
{
    int ny = e->cy + delta;
    if (ny < 0) ny = 0;
    if (ny >= e->n) ny = e->n - 1;
    e->cy = ny;
    e->cx = off_for_col(&e->ln[e->cy], e->want);
}

static void ed_page(ed_t *e, int dir)                    /* PgUp / PgDn: move the view AND the cursor one page */
{
    int step = (e->rows - 4) - 1;
    e->top += dir * step;
    if (e->top > e->n - 1) e->top = e->n - 1;
    if (e->top < 0) e->top = 0;
    ed_move_vert(e, dir * step);
}

static void ed_free(ed_t *e)
{
    for (int i = 0; i < e->n; i++) {
        heap_caps_free(e->ln[i].s);
    }
    heap_caps_free(e->ln);
    heap_caps_free(e->cut);
    scr_close(e->scr);
}

static int ed_run(ed_t *e)
{
    bool refresh_size = true;
    for (;;) {
        if (refresh_size) {
            refresh_size = false;
            if (e->scr) scr_close(e->scr);
            term_size(&e->rows, &e->cols);
            if (e->rows < 10) e->rows = 10;
            if (e->cols < 40) e->cols = 40;
            e->scr = scr_open(e->rows, e->cols);
            if (!e->scr) {
                return 1;
            }
            fputs("\x1b[2J", stdout);
        }
        ed_draw(e, M_EDIT, "", "");
        int k = term_getkey(-1);
        e->msg[0] = '\0';
        bool was_cut = e->cut_chain;
        e->cut_chain = false;
        switch (k) {
        case KEY_LEFT: case CTRL('B'):
            if (e->cx > 0) e->cx = prev_off(&e->ln[e->cy], e->cx);
            else if (e->cy > 0) { e->cy--; e->cx = e->ln[e->cy].len; }
            set_want(e);
            break;
        case KEY_RIGHT: case CTRL('F'):
            if (e->cx < e->ln[e->cy].len) e->cx = next_off(&e->ln[e->cy], e->cx);
            else if (e->cy + 1 < e->n) { e->cy++; e->cx = 0; }
            set_want(e);
            break;
        case KEY_UP: case CTRL('P'):   ed_move_vert(e, -1); break;
        case KEY_DOWN: case CTRL('N'): ed_move_vert(e, 1); break;
        case KEY_PGUP: case CTRL('Y'): ed_page(e, -1); break;
        case KEY_PGDN: case CTRL('V'): ed_page(e, 1); break;
        case KEY_HOME: case CTRL('A'): e->cx = 0; set_want(e); break;
        case KEY_END: case CTRL('E'):  e->cx = e->ln[e->cy].len; set_want(e); break;
        case 0x7f: case 0x08:          ed_backspace(e); set_want(e); break;
        case KEY_DEL: case CTRL('D'):  ed_delete(e); set_want(e); break;
        case '\n': case '\r':          ed_newline(e); set_want(e); break;
        case '\t':                     ed_insert_char(e, '\t'); set_want(e); break;
        case CTRL('O'):                ed_write_out(e); break;
        case CTRL('X'):
            if (e->dirty) {
                int a = ed_ask(e, "Save modified buffer?  (Y/N)");
                if (a == 'y') {
                    if (ed_write_out(e)) return 0;
                    break;
                }
                if (a == 0) { say(e, "Cancelled"); break; }
            }
            return 0;
        case CTRL('W'):                ed_search(e, true); break;
        case KEY_ALT + 'w':            ed_search(e, false); break;
        case CTRL('K'):                e->cut_chain = was_cut; ed_cut(e); break;
        case CTRL('U'):                ed_uncut(e); break;
        case CTRL('C'):                ed_curpos(e); break;
        case CTRL('_'): case KEY_ALT + 'g': ed_goto(e); break;
        case CTRL('R'):                ed_read_file(e); break;
        case CTRL('G'): case KEY_F1:   ed_help(e); scr_invalidate(e->scr); break;
        case CTRL('L'):                refresh_size = true; break;
        case KEY_ALT + 'n':            e->numbers = !e->numbers; break;
        default:
            if ((k >= 0x20 && k < 0x7f) || (k >= 0x80 && k <= 0xff)) {
                ed_insert_char(e, (unsigned char)k);
                set_want(e);
            }
            break;
        }
    }
}

static void nano_usage(void)
{
    printf("usage: nano [-l] [+line[,col]] [file]\n"
           "  full-screen text editor.  Ctrl+O saves, Ctrl+X exits, Ctrl+G shows all keys.\n"
           "  -l  show line numbers      +N  start on line N\n"
           "  Use a real terminal (PuTTY, idf.py monitor, or the dashboard's terminal), not the Arduino serial monitor.\n");
}

static int cmd_nano(int argc, char **argv)
{
    const char *file = NULL;
    int start_line = 1, start_col = 1;
    bool numbers = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            nano_usage();
            return 0;
        } else if (!strcmp(a, "-l") || !strcmp(a, "--linenumbers")) {
            numbers = true;
        } else if (a[0] == '+' && a[1] >= '0' && a[1] <= '9') {
            if (sscanf(a + 1, "%d,%d", &start_line, &start_col) < 1) {
                start_line = 1;
            }
        } else if (a[0] == '-' && a[1]) {
            printf("nano: unknown option %s  (try: nano --help)\n", a);
            return 1;
        } else if (!file) {
            file = a;
        } else {
            printf("nano: only one file at a time\n");
            return 1;
        }
    }

    ed_t *e = heap_caps_calloc(1, sizeof(ed_t), MALLOC_CAP_8BIT);
    if (!e) {
        printf("nano: out of memory\n");
        return 1;
    }
    e->numbers = numbers;
    if (!ed_add_line(e, 0)) {
        printf("nano: out of memory\n");
        heap_caps_free(e);
        return 1;
    }
    e->bytes = 0;
    bool is_new = false;
    if (file) {
        fs_abspath(file, e->path, sizeof(e->path));
        snprintf(e->shown, sizeof(e->shown), "%.95s", file);
        e->has_name = true;
        fs_dirent_t st;
        esp_err_t r = fs_stat(e->path, &st);
        if (r == ESP_OK && st.is_dir) {
            printf("nano: %s: Is a directory\n", file);
            ed_free(e);
            heap_caps_free(e);
            return 1;
        }
        if (r == ESP_OK) {
            size_t n;
            char *t = load_text(e->path, &n, &r);
            if (!t) {
                printf("nano: %s: %s%s\n", file, fs_strerror(r), r == FS_ERR_TOOBIG ? " (limit 60 KB)" : "");
                ed_free(e);
                heap_caps_free(e);
                return 1;
            }
            ed_insert_text(e, t, (int)n);
            heap_caps_free(t);
            if (n && e->n > 1 && e->ln[e->n - 1].len == 0) {   /* the final newline does not start a new line */
                ed_del_line(e, e->n - 1);
                e->bytes--;                                    /* bytes = characters + line separators */
            }
            e->cy = e->cx = 0;
            e->dirty = false;
        } else {
            is_new = true;
        }
    }
    if (start_line > e->n) start_line = e->n;
    if (start_line > 1) {
        e->cy = start_line - 1;
        e->cx = off_for_col(&e->ln[e->cy], start_col > 1 ? start_col - 1 : 0);
    }
    set_want(e);
    if (is_new) {
        say(e, "New File");
    } else if (file) {
        say(e, "Read %d line%s", e->n, e->n == 1 ? "" : "s");
    } else {
        say(e, "Welcome to nano.  Ctrl+G = help");
    }

    term_fullscreen_begin(false);
    int rc = ed_run(e);
    term_fullscreen_end();
    ed_free(e);
    heap_caps_free(e);
    return rc;
}

void sh_register_nano(void)
{
    sh_register("nano", "full-screen text editor", "[-l] [+line] [file]", cmd_nano,
                MAN("nano [-l] [+line] [file]   (Ctrl+O save, Ctrl+X exit, Ctrl+G all keys)",
                    "a text editor keeps the document in memory and writes it back through the file system only when you save",
                    "nano /home/notes.txt   |   nano -l /tmp/a.txt"));
}
