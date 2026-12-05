#include "os_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#define LINE_MAX_LEN 160

static char           *s_ring;
static size_t          s_cap;
static size_t          s_head;   /* next write index */
static size_t          s_used;   /* valid bytes, <= s_cap */
static vprintf_like_t  s_orig;
static volatile bool   s_mute;   /* true while a full-screen program (nano/htop) owns the screen */
static void (*s_pre)(void), (*s_post)(void);   /* called around every printed log line */
static portMUX_TYPE    s_mux = portMUX_INITIALIZER_UNLOCKED;

static void ring_put(const char *data, size_t len)
{
    portENTER_CRITICAL(&s_mux);
    for (size_t i = 0; i < len; i++) {
        s_ring[s_head] = data[i];
        s_head = (s_head + 1) % s_cap;
    }
    s_used = (s_used + len > s_cap) ? s_cap : s_used + len;
    portEXIT_CRITICAL(&s_mux);
}

static int log_hook(const char *fmt, va_list ap)
{
    char line[LINE_MAX_LEN];
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(line, sizeof(line), fmt, copy);
    va_end(copy);
    if (n > 0 && s_ring) {
        size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
        ring_put(line, len);
    }
    if (s_mute) {
        return n > 0 ? n : 0;          /* kept in the ring buffer (dmesg / logs), just not printed */
    }
    if (s_pre) {
        s_pre();
    }
    int r = s_orig ? s_orig(fmt, ap) : vprintf(fmt, ap);
    if (s_post) {
        s_post();
    }
    return r;
}

esp_err_t os_log_init(void)
{
    if (s_ring) {
        return ESP_OK;
    }
    s_cap  = CONFIG_OS_LOG_RING_BYTES;
    /* Internal RAM on purpose: safe to touch while the flash cache is busy. */
    s_ring = heap_caps_malloc(s_cap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_ring) {
        return ESP_ERR_NO_MEM;
    }
    s_head = s_used = 0;
    s_orig = esp_log_set_vprintf(log_hook);
    return ESP_OK;
}

size_t os_log_capacity(void) { return s_cap; }
size_t os_log_used(void)     { return s_used; }
void   os_log_mute(bool on)  { s_mute = on; }
void   os_log_set_console_hooks(void (*pre)(void), void (*post)(void)) { s_pre = pre; s_post = post; }

void os_log_clear(void)
{
    portENTER_CRITICAL(&s_mux);
    s_head = s_used = 0;
    portEXIT_CRITICAL(&s_mux);
}

void os_log_tail(size_t lines)
{
    if (!s_ring) {
        printf("(log capture not running)\n");
        return;
    }
    char *tmp = heap_caps_malloc(s_cap + 1, MALLOC_CAP_DEFAULT);
    if (!tmp) {
        printf("(out of memory)\n");
        return;
    }

    size_t used;
    portENTER_CRITICAL(&s_mux);
    used = s_used;
    size_t start = (s_head + s_cap - used) % s_cap; /* oldest byte */
    for (size_t i = 0; i < used; i++) {
        tmp[i] = s_ring[(start + i) % s_cap];
    }
    portEXIT_CRITICAL(&s_mux);
    tmp[used] = '\0';

    const char *from = tmp;
    if (lines > 0) {
        size_t seen = 0;
        const char *p = tmp + used;
        /* walk backwards counting newlines; ignore a trailing newline */
        if (p > tmp && *(p - 1) == '\n') {
            p--;
        }
        while (p > tmp) {
            if (*(p - 1) == '\n') {
                if (++seen == lines) {
                    break;
                }
            }
            p--;
        }
        from = p;
    } else if (used == s_cap) {
        /* ring wrapped: first line is probably cut - skip to next newline */
        const char *nl = strchr(tmp, '\n');
        if (nl) {
            from = nl + 1;
        }
    }
    fputs(from, stdout);
    if (used == 0 || tmp[used - 1] != '\n') {
        fputc('\n', stdout);
    }
    free(tmp);
}
