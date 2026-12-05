/* sh_term.c - see sh_term.h */
#include "sh_term.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_log.h"

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* ------------------------------------------------------------------ input */

int term_getc(int timeout_ms)
{
    uint32_t start = now_ms();
    for (;;) {
        int wait = timeout_ms;
        if (timeout_ms < 0) {
            wait = 1000;
        } else {
            uint32_t used = now_ms() - start;
            wait = used >= (uint32_t)timeout_ms ? 0 : timeout_ms - (int)used;
        }
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(STDIN_FILENO, &rf);
        struct timeval tv = { .tv_sec = wait / 1000, .tv_usec = (wait % 1000) * 1000 };
        int r = select(STDIN_FILENO + 1, &rf, NULL, NULL, &tv);
        if (r > 0) {
            unsigned char c;
            ssize_t n = read(STDIN_FILENO, &c, 1);
            if (n == 1) {
                return c;
            }
            vTaskDelay(1);                              /* nothing readable after all: do not spin */
        }
        if (timeout_ms >= 0 && now_ms() - start >= (uint32_t)timeout_ms) {
            return -1;
        }
    }
}

void term_drain(void)
{
    while (term_getc(0) >= 0) {
    }
}

int term_getkey(int timeout_ms)
{
    int c = term_getc(timeout_ms);
    if (c != 0x1b) {
        return c;
    }
    int c2 = term_getc(40);                             /* an ESC alone is the Esc key */
    if (c2 < 0) {
        return 0x1b;
    }
    if (c2 != '[' && c2 != 'O') {
        return KEY_ALT + c2;                            /* ESC x  =  Alt+x */
    }
    int p[4] = { 0, 0, 0, 0 }, np = 0, f;
    for (;;) {
        f = term_getc(40);
        if (f < 0) {
            return KEY_OTHER;
        }
        if (f >= '0' && f <= '9') {
            p[np] = p[np] * 10 + (f - '0');
        } else if (f == ';') {
            if (np < 3) {
                np++;
            }
        } else if (f >= 0x40 && f <= 0x7e) {
            break;                                      /* final byte of the sequence */
        } else if (f < 0x20 || f > 0x3f) {
            return KEY_OTHER;                           /* not part of an escape sequence at all */
        }                                               /* (0x20..0x3f: other parameter bytes, ignored) */
    }
    switch (f) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case 'Z': return KEY_BTAB;
    case 'P': return KEY_F1;
    case 'Q': return KEY_F2;
    case 'R': return np ? KEY_OTHER : KEY_F3;           /* ESC [ 24 ; 80 R is a cursor-position report, not F3 */
    case 'S': return KEY_F4;
    case '~':
        switch (p[0]) {
        case 1: case 7: return KEY_HOME;
        case 2:  return KEY_INS;
        case 3:  return KEY_DEL;
        case 4: case 8: return KEY_END;
        case 5:  return KEY_PGUP;
        case 6:  return KEY_PGDN;
        case 11: return KEY_F1;
        case 12: return KEY_F2;
        case 13: return KEY_F3;
        case 14: return KEY_F4;
        case 15: return KEY_F5;
        case 17: return KEY_F6;
        case 18: return KEY_F7;
        case 19: return KEY_F8;
        case 20: return KEY_F9;
        case 21: return KEY_F10;
        default: return KEY_OTHER;
        }
    default:
        return KEY_OTHER;
    }
}

void term_size(int *rows, int *cols)
{
    int r = 24, c = 80;
    term_drain();
    fputs("\x1b[999;999H\x1b[6n", stdout);               /* "go far right/down, then tell me where you are" */
    fflush(stdout);
    char buf[32];
    int n = 0, ch;
    while (n < (int)sizeof(buf) - 1 && (ch = term_getc(n ? 80 : 350)) >= 0) {
        buf[n++] = (char)ch;
        if (ch == 'R') {
            break;
        }
    }
    buf[n] = '\0';
    const char *p = strstr(buf, "\x1b[");
    int rr, cc;
    if (p && sscanf(p + 2, "%d;%d", &rr, &cc) == 2 && rr >= 8 && cc >= 30) {
        r = rr > 60 ? 60 : rr;
        c = cc > 160 ? 160 : cc;
    }
    *rows = r;
    *cols = c;
}

void term_fullscreen_begin(bool hide_cursor)
{
    os_log_mute(true);                                  /* log lines would scribble over the screen; dmesg still keeps them */
    fputs("\x1b[?1049h\x1b[0m\x1b[2J\x1b[H", stdout);
    if (hide_cursor) {
        fputs("\x1b[?25l", stdout);
    }
    fflush(stdout);
    term_drain();
}

void term_fullscreen_end(void)
{
    fputs("\x1b[0m\x1b[?25h\x1b[?1049l", stdout);
    fflush(stdout);
    os_log_mute(false);
}

/* ------------------------------------------------------------------ one row */

void lb_init(lb_t *l, char *buf, int cap, int max_cols)
{
    l->b = buf;
    l->n = 0;
    l->cap = cap;
    l->vis = 0;
    l->max = max_cols;
    if (cap > 0) {
        buf[0] = '\0';
    }
}

void lb_attr(lb_t *l, const char *sgr)
{
    int k = (int)strlen(sgr);
    if (l->n + k < l->cap - 1) {
        memcpy(l->b + l->n, sgr, (size_t)k);
        l->n += k;
        l->b[l->n] = '\0';
    }
}

void lb_putn(lb_t *l, const char *s, int n)
{
    bool inside = false;                                /* inside a UTF-8 character we already accepted */
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c & 0xC0) == 0x80) {                       /* continuation byte: takes no extra column */
            if (!inside) {
                continue;
            }
        } else {
            if (l->vis >= l->max) {
                break;
            }
            l->vis++;
            inside = true;
        }
        if (l->n >= l->cap - 1) {
            break;
        }
        l->b[l->n++] = (char)c;
    }
    l->b[l->n] = '\0';
}

void lb_puts(lb_t *l, const char *s) { lb_putn(l, s, (int)strlen(s)); }

void lb_printf(lb_t *l, const char *fmt, ...)
{
    char t[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    lb_putn(l, t, n < (int)sizeof(t) ? n : (int)sizeof(t) - 1);
}

void lb_pad(lb_t *l, int width)
{
    if (width > l->max) {
        width = l->max;
    }
    while (l->vis < width && l->n < l->cap - 1) {
        l->b[l->n++] = ' ';
        l->vis++;
    }
    l->b[l->n] = '\0';
}

/* ------------------------------------------------------------------ whole screen */

struct term_screen {
    int    rows, cols, rowcap;
    char **cur, **prev;
    char  *out;
    size_t outcap;
};

static void *t_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
}

term_screen_t *scr_open(int rows, int cols)
{
    term_screen_t *s = t_alloc(sizeof(*s));
    if (!s) {
        return NULL;
    }
    memset(s, 0, sizeof(*s));
    s->rows = rows;
    s->cols = cols;
    s->rowcap = cols * 4 + 320;                         /* text + colour codes */
    s->cur = t_alloc(sizeof(char *) * (size_t)rows);
    s->prev = t_alloc(sizeof(char *) * (size_t)rows);
    s->outcap = (size_t)rows * ((size_t)s->rowcap + 16) + 64;
    s->out = t_alloc(s->outcap);
    if (!s->cur || !s->prev || !s->out) {
        scr_close(s);
        return NULL;
    }
    memset(s->cur, 0, sizeof(char *) * (size_t)rows);
    memset(s->prev, 0, sizeof(char *) * (size_t)rows);
    for (int r = 0; r < rows; r++) {
        s->cur[r] = t_alloc((size_t)s->rowcap);
        s->prev[r] = t_alloc((size_t)s->rowcap);
        if (!s->cur[r] || !s->prev[r]) {
            scr_close(s);
            return NULL;
        }
        s->cur[r][0] = '\0';
        s->prev[r][0] = '\1';                           /* never equal to a real row: first flush paints all */
        s->prev[r][1] = '\0';
    }
    return s;
}

void scr_close(term_screen_t *s)
{
    if (!s) {
        return;
    }
    for (int r = 0; r < s->rows; r++) {
        if (s->cur && s->cur[r]) heap_caps_free(s->cur[r]);
        if (s->prev && s->prev[r]) heap_caps_free(s->prev[r]);
    }
    heap_caps_free(s->cur);
    heap_caps_free(s->prev);
    heap_caps_free(s->out);
    heap_caps_free(s);
}

void scr_begin(term_screen_t *s)
{
    for (int r = 0; r < s->rows; r++) {
        s->cur[r][0] = '\0';
    }
}

void scr_row(term_screen_t *s, int row, lb_t *l)
{
    lb_init(l, s->cur[row], s->rowcap, s->cols);
}

void scr_invalidate(term_screen_t *s)
{
    for (int r = 0; r < s->rows; r++) {
        s->prev[r][0] = '\1';
        s->prev[r][1] = '\0';
    }
    fputs("\x1b[2J", stdout);
}

void scr_flush(term_screen_t *s, int cur_row, int cur_col)
{
    size_t n = 0;
    n += (size_t)snprintf(s->out + n, s->outcap - n, "\x1b[?25l");
    for (int r = 0; r < s->rows; r++) {
        if (strcmp(s->cur[r], s->prev[r]) == 0) {
            continue;
        }
        size_t need = strlen(s->cur[r]) + 32;
        if (n + need + 64 > s->outcap) {
            break;
        }
        n += (size_t)snprintf(s->out + n, s->outcap - n, "\x1b[%d;1H%s\x1b[0m\x1b[K", r + 1, s->cur[r]);
        strcpy(s->prev[r], s->cur[r]);
    }
    if (cur_row >= 0) {
        n += (size_t)snprintf(s->out + n, s->outcap - n, "\x1b[%d;%dH\x1b[?25h", cur_row + 1, cur_col + 1);
    }
    fwrite(s->out, 1, n, stdout);                       /* one write: telemetry/log lines cannot get in between */
    fflush(stdout);
}
