/*
 * sh_term.h - a tiny "terminal toolkit" shared by cat, nano and htop.
 *
 *   keys     : term_getkey() turns the bytes a terminal sends (arrow keys = ESC [ A ...) into one number.
 *   screen   : lb_* builds one row of text (with colours); scr_* remembers the previous frame and only
 *              re-sends rows that changed, so typing in nano or refreshing htop needs very little serial traffic.
 *   fullscreen: switches to the terminal's "alternate screen" (like vim/htop do) and silences log output.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CTRL(c)   ((c) & 0x1f)           /* CTRL('x') is the byte Ctrl+X sends */

enum {
    KEY_UP = 0x100, KEY_DOWN, KEY_RIGHT, KEY_LEFT, KEY_HOME, KEY_END, KEY_PGUP, KEY_PGDN, KEY_DEL, KEY_INS, KEY_BTAB,
    KEY_F1 = 0x120, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10,
    KEY_OTHER = 0x1ff,                    /* an escape sequence we do not know: ignore it            */
    KEY_ALT = 0x400                       /* KEY_ALT + 'x'  means  Alt+x  (the terminal sends ESC x) */
};

/* Wait for one byte / one key. timeout_ms: 0 = just look, <0 = wait forever. Returns -1 on timeout. */
int  term_getc(int timeout_ms);
int  term_getkey(int timeout_ms);
void term_drain(void);                                /* throw away pending input                    */
void term_size(int *rows, int *cols);                 /* asks the terminal; falls back to 24 x 80    */
void term_fullscreen_begin(bool hide_cursor);
void term_fullscreen_end(void);

/* ---- one row of text under construction ---- */
typedef struct { char *b; int n, cap, vis, max; } lb_t;
void lb_init(lb_t *l, char *buf, int cap, int max_cols);
void lb_attr(lb_t *l, const char *sgr);               /* "\x1b[7m" etc.: takes no space on screen      */
void lb_putn(lb_t *l, const char *s, int n);          /* visible text, clipped at the right edge       */
void lb_puts(lb_t *l, const char *s);
void lb_printf(lb_t *l, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void lb_pad(lb_t *l, int width);                      /* spaces until `width` columns are filled       */

/* ---- a whole screen of rows ---- */
typedef struct term_screen term_screen_t;
term_screen_t *scr_open(int rows, int cols);
void scr_close(term_screen_t *s);
void scr_begin(term_screen_t *s);                     /* start a new frame: every row empty            */
void scr_row(term_screen_t *s, int row, lb_t *l);     /* lb now writes straight into that row          */
void scr_invalidate(term_screen_t *s);                /* next flush repaints everything                */
void scr_flush(term_screen_t *s, int cur_row, int cur_col);   /* cur_row < 0 hides the cursor           */
