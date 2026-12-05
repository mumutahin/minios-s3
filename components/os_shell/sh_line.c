/*
 * sh_line.c - the shell's own line editor for the "minios> " prompt.
 *
 *   Keys     : Left/Right, Home/End, Del, Backspace, Up/Down = command history, Tab = complete a command name,
 *              Ctrl+A / Ctrl+E start / end, Ctrl+B / Ctrl+F left / right, Ctrl+P / Ctrl+N history,
 *              Ctrl+K cut to end, Ctrl+U cut to start, Ctrl+W cut a word, Ctrl+L clear screen, Ctrl+C cancel the line.
 *   Prompt   : the prompt is always the LAST thing on the screen. A log line that arrives while you sit at the
 *              prompt is printed above it, then the prompt and what you have typed so far are drawn again.
 *   Why      : ESP-IDF's own line editor asks the terminal "do you understand escape sequences?" once, right when the
 *              board starts. If the terminal answers too late (idf.py monitor often does) it switches line editing OFF for
 *              good ("dumb mode": no arrow keys, no history). This editor never asks, so it always works.
 *
 * OS concepts: a shell is a loop "read a line, run it, print the prompt". Several tasks write to the same screen
 * (the console), so the writes are protected by a lock, exactly like a shared resource in a lab on mutual exclusion.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_console.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "os_log.h"
#include "sh_internal.h"
#include "sh_term.h"

#define LINE_MAX_LEN 255
#define HIST_N       20

static SemaphoreHandle_t s_lock;               /* one writer at a time on the console                      */
static volatile bool     s_idle;               /* true while we are waiting for the user at the prompt     */
static char              s_prompt[24];         /* "minios> "                                                */
static char              s_prompt_c[48];       /* the same in green                                         */
static char              s_buf[LINE_MAX_LEN + 1];
static int               s_len, s_pos;         /* bytes typed / cursor position (bytes)                     */
static char             *s_hist[HIST_N];
static int               s_hn, s_hi;           /* history count, and which entry is shown (s_hn = the new line) */
static char              s_saved[LINE_MAX_LEN + 1];   /* the line you were typing when you pressed Up      */

static void lock(void)   { xSemaphoreTakeRecursive(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGiveRecursive(s_lock); }

static int columns(const char *s, int n)       /* screen columns of n bytes of UTF-8 text */
{
    int c = 0;
    for (int i = 0; i < n; i++) {
        if (((unsigned char)s[i] & 0xC0) != 0x80) {
            c++;
        }
    }
    return c;
}

/* ------------------------------------------------------------------ drawing (lock held) */

static void redraw(void)
{
    char t[LINE_MAX_LEN + 128];
    int n = snprintf(t, sizeof(t), "\r%s%s\x1b[K", s_prompt_c, s_buf);
    if (n < 0 || n >= (int)sizeof(t)) {
        return;
    }
    int back = columns(s_buf + s_pos, s_len - s_pos);
    if (back > 0) {
        n += snprintf(t + n, sizeof(t) - (size_t)n, "\x1b[%dD", back);
    }
    fwrite(t, 1, (size_t)n, stdout);
    fflush(stdout);
}

/* Hooks the log system calls around every log line it prints (see os_log.c). */
static void hook_pre(void)
{
    lock();
    if (s_idle) {
        fputs("\r\x1b[K", stdout);              /* wipe the prompt line, the log text takes its place */
    }
}

static void hook_post(void)
{
    if (s_idle) {
        redraw();                               /* and the prompt (with your typing) comes back, last */
    }
    unlock();
}

static void show_prompt(void)
{
    lock();
    s_len = s_pos = 0;
    s_buf[0] = '\0';
    s_hi = s_hn;
    fputs(s_prompt_c, stdout);
    fflush(stdout);
    s_idle = true;
    unlock();
}

/* ------------------------------------------------------------------ editing */

static void insert_byte(unsigned char c)
{
    if (s_len >= LINE_MAX_LEN) {
        return;
    }
    lock();
    bool at_end = s_pos == s_len;
    memmove(s_buf + s_pos + 1, s_buf + s_pos, (size_t)(s_len - s_pos));
    s_buf[s_pos++] = (char)c;
    s_buf[++s_len] = '\0';
    if (at_end) {
        fputc(c, stdout);                       /* typing at the end of the line: just echo the byte */
        fflush(stdout);
    } else {
        redraw();
    }
    unlock();
}

static int prev_char(int i)
{
    do {
        i--;
    } while (i > 0 && ((unsigned char)s_buf[i] & 0xC0) == 0x80);
    return i < 0 ? 0 : i;
}

static int next_char(int i)
{
    do {
        i++;
    } while (i < s_len && ((unsigned char)s_buf[i] & 0xC0) == 0x80);
    return i > s_len ? s_len : i;
}

static void delete_range(int from, int to)      /* remove bytes [from, to) */
{
    if (to <= from) {
        return;
    }
    lock();
    memmove(s_buf + from, s_buf + to, (size_t)(s_len - to + 1));
    s_len -= to - from;
    s_pos = from;
    redraw();
    unlock();
}

static void set_line(const char *t)
{
    lock();
    snprintf(s_buf, sizeof(s_buf), "%s", t);
    s_len = s_pos = (int)strlen(s_buf);
    redraw();
    unlock();
}

static void move_to(int pos)
{
    lock();
    s_pos = pos;
    redraw();
    unlock();
}

static void history_move(int dir)
{
    int ni = s_hi + dir;
    if (ni < 0 || ni > s_hn) {
        return;
    }
    if (s_hi == s_hn) {
        snprintf(s_saved, sizeof(s_saved), "%s", s_buf);    /* keep what was being typed */
    }
    s_hi = ni;
    set_line(s_hi == s_hn ? s_saved : s_hist[s_hi]);
}

static void history_add(const char *line)
{
    if (!line[0] || (s_hn > 0 && strcmp(s_hist[s_hn - 1], line) == 0)) {
        return;
    }
    char *copy = heap_caps_malloc(strlen(line) + 1, MALLOC_CAP_8BIT);
    if (!copy) {
        return;
    }
    strcpy(copy, line);
    if (s_hn == HIST_N) {
        heap_caps_free(s_hist[0]);
        memmove(&s_hist[0], &s_hist[1], sizeof(char *) * (HIST_N - 1));
        s_hn--;
    }
    s_hist[s_hn++] = copy;
}

static void complete(void)                      /* Tab: finish the command name (first word only) */
{
    for (int i = 0; i < s_pos; i++) {
        if (s_buf[i] == ' ') {
            return;
        }
    }
    int plen = s_pos, nmatch = 0;
    char common[32] = "";
    const char *first = NULL;
    int total = sh_cmd_count();
    for (int i = -1; i < total; i++) {
        const char *name = i < 0 ? "help" : sh_cmd_name(i);       /* "help" is provided by ESP-IDF itself */
        if (strncmp(name, s_buf, (size_t)plen) != 0) {
            continue;
        }
        if (nmatch == 0) {
            snprintf(common, sizeof(common), "%s", name);
            first = name;
        } else {
            int k = 0;
            while (common[k] && common[k] == name[k]) {
                k++;
            }
            common[k] = '\0';
        }
        nmatch++;
    }
    if (nmatch == 0) {
        fputc('\a', stdout);
        fflush(stdout);
        return;
    }
    int clen = (int)strlen(common);
    if (clen > plen || nmatch == 1) {
        char add[40];
        snprintf(add, sizeof(add), "%s%s", common + plen, nmatch == 1 ? " " : "");
        for (const char *p = add; *p; p++) {
            insert_byte((unsigned char)*p);
        }
        return;
    }
    lock();                                     /* several matches and nothing more to add: list them above the prompt */
    fputs("\n", stdout);
    for (int i = -1; i < total; i++) {
        const char *name = i < 0 ? "help" : sh_cmd_name(i);
        if (strncmp(name, s_buf, (size_t)plen) == 0) {
            printf("%s  ", name);
        }
    }
    fputs("\n", stdout);
    (void)first;
    fputs(s_prompt_c, stdout);
    redraw();
    unlock();
}

/* Read one line. Returns when Enter is pressed; the text is in s_buf. */
static void read_line(void)
{
    show_prompt();
    for (;;) {
        int k = term_getkey(-1);
        switch (k) {
        case '\r': case '\n':
            lock();
            s_idle = false;
            fputc('\n', stdout);
            fflush(stdout);
            unlock();
            return;
        case CTRL('C'):
            lock();
            s_idle = false;
            fputs("^C\n", stdout);
            fflush(stdout);
            unlock();
            show_prompt();
            break;
        case 0x7f: case 0x08:
            if (s_pos > 0) {
                int p = prev_char(s_pos);
                if (s_pos == s_len && s_pos - p == 1) {            /* erase the last character: simple and quick */
                    lock();
                    s_buf[--s_len] = '\0';
                    s_pos = s_len;
                    fputs("\b \b", stdout);
                    fflush(stdout);
                    unlock();
                } else {
                    delete_range(p, s_pos);
                }
            }
            break;
        case KEY_DEL:
            delete_range(s_pos, next_char(s_pos));
            break;
        case CTRL('D'):
            if (s_len > 0) {
                delete_range(s_pos, next_char(s_pos));
            }
            break;
        case KEY_LEFT:  case CTRL('B'): if (s_pos > 0) move_to(prev_char(s_pos)); break;
        case KEY_RIGHT: case CTRL('F'): if (s_pos < s_len) move_to(next_char(s_pos)); break;
        case KEY_HOME:  case CTRL('A'): move_to(0); break;
        case KEY_END:   case CTRL('E'): move_to(s_len); break;
        case KEY_UP:    case CTRL('P'): history_move(-1); break;
        case KEY_DOWN:  case CTRL('N'): history_move(1); break;
        case CTRL('K'): delete_range(s_pos, s_len); break;
        case CTRL('U'): delete_range(0, s_pos); break;
        case CTRL('W'): {
            int p = s_pos;
            while (p > 0 && s_buf[p - 1] == ' ') p--;
            while (p > 0 && s_buf[p - 1] != ' ') p--;
            delete_range(p, s_pos);
            break;
        }
        case CTRL('L'):
            lock();
            fputs("\x1b[2J\x1b[H", stdout);
            redraw();
            unlock();
            break;
        case '\t':
            complete();
            break;
        default:
            if ((k >= 0x20 && k < 0x7f) || (k >= 0x80 && k <= 0xff)) {
                insert_byte((unsigned char)k);
            }                                   /* other keys (F1.., Alt+x, unknown sequences): ignored */
            break;
        }
    }
}

static void line_task(void *arg)
{
    (void)arg;
    for (;;) {
        read_line();
        char *line = s_buf;
        while (*line == ' ') {
            line++;
        }
        if (!*line) {
            continue;
        }
        history_add(line);
        int ret = 0;
        esp_err_t err = esp_console_run(line, &ret);     /* find the command and run it (our dispatcher) */
        if (err == ESP_ERR_NOT_FOUND) {
            printf("Unrecognized command\n");
        } else if (err == ESP_ERR_INVALID_ARG) {
            /* empty command: nothing to do */
        } else if (err == ESP_OK && ret != ESP_OK) {
            printf("Command returned non-zero error code: 0x%x (%s)\n", (unsigned)ret, esp_err_to_name(ret));
        } else if (err != ESP_OK) {
            printf("Internal error: %s\n", esp_err_to_name(err));
        }
    }
}

esp_err_t sh_line_start(const char *prompt)
{
    s_lock = xSemaphoreCreateRecursiveMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(s_prompt, sizeof(s_prompt), "%s", prompt);
    snprintf(s_prompt_c, sizeof(s_prompt_c), "\x1b[0;32m%s\x1b[0m", s_prompt);
    os_log_set_console_hooks(hook_pre, hook_post);
    if (xTaskCreate(line_task, "sh_line", 10240, NULL, 2, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
