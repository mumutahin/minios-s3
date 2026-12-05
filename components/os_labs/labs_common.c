#include "labs_common.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_random.h"
#include "esp_timer.h"
#include "os_procfs.h"
#include "os_report.h"

static volatile bool s_running;
#define LAST_MAX 12
static lab_result_t s_last[LAST_MAX];
static char         s_last_name[LAST_MAX][16];
static int          s_last_n;

bool lab_is_running(void) { return s_running; }

bool lab_begin(void)
{
    if (s_running) {
        printf("another lab is still running - wait for it to finish\n");
        return false;
    }
    s_running = true;
    return true;
}

void lab_end(void)
{
    os_proc_reap_zombies();
    s_running = false;
}

const char *lab_status_name(lab_status_t s)
{
    switch (s) {
    case LAB_PASS: return "PASS";
    case LAB_FAIL: return "FAIL";
    case LAB_INFO: return "INFO";
    }
    return "?";
}

lab_result_t lab_finish(const char *name, lab_status_t st, const char *fmt, ...)
{
    lab_result_t r;
    memset(&r, 0, sizeof(r));
    r.name = name;
    r.status = st;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r.detail, sizeof(r.detail), fmt, ap);
    va_end(ap);

    printf("\nRESULT: %s  [%s]  %s\n", lab_status_name(st), name, r.detail);

    /* remember it (for /proc/labs and the dashboard); replace an older result of the same lab */
    int slot = -1;
    for (int i = 0; i < s_last_n; i++) {
        if (strcmp(s_last_name[i], name) == 0) {
            slot = i;
        }
    }
    if (slot < 0 && s_last_n < LAST_MAX) {
        slot = s_last_n++;
    }
    if (slot >= 0) {
        snprintf(s_last_name[slot], sizeof(s_last_name[slot]), "%s", name);
        s_last[slot] = r;
        s_last[slot].name = s_last_name[slot];
    }

    char json[300];
    char clean[170];
    snprintf(clean, sizeof(clean), "%s", r.detail);
    for (char *c = clean; *c; c++) {
        if (*c == '"' || *c == '\\') {
            *c = '\'';
        }
    }
    snprintf(json, sizeof(json), "{\"lab\":\"%s\",\"status\":\"%s\",\"detail\":\"%s\"}", name, lab_status_name(st), clean);
    os_report_emit('R', json);
    return r;
}

int lab_last_results(lab_result_t *out, int max)
{
    int n = s_last_n < max ? s_last_n : max;
    for (int i = 0; i < n; i++) {
        out[i] = s_last[i];
        out[i].name = s_last_name[i];
    }
    return n;
}

void lab_sleep_ms(uint32_t ms)
{
    TickType_t t = pdMS_TO_TICKS(ms);
    vTaskDelay(t ? t : 1);
}

uint32_t lab_rand(uint32_t lo, uint32_t hi)
{
    return lo + (esp_random() % (hi - lo + 1));
}

uint32_t lab_calibrate_iters_per_ms(void)
{
    uint64_t best = UINT64_MAX;
    for (int k = 0; k < 3; k++) {                 /* take the fastest of 3 runs: least disturbed */
        int64_t t0 = esp_timer_get_time();
        lab_burn(100000);
        uint64_t dt = (uint64_t)(esp_timer_get_time() - t0);
        if (dt < best) {
            best = dt;
        }
    }
    if (best == 0) {
        best = 1;
    }
    uint32_t ipms = (uint32_t)((100000ULL * 1000ULL) / best);
    return ipms ? ipms : 1;
}

int lab_spawn(const char *name, os_proc_fn_t fn, const char *arg, int prio, uint32_t stack, int core)
{
    int pid = os_proc_spawn(name, fn, arg, prio, stack, core, false);
    if (pid < 0) {
        printf("lab: could not start process '%s' (code %d)\n", name, pid);
    }
    return pid;
}

bool lab_wait_bits(EventGroupHandle_t eg, uint32_t bits, uint32_t timeout_ms)
{
    EventBits_t got = xEventGroupWaitBits(eg, bits, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_ms));
    return (got & bits) == bits;
}

void lab_emit_json(char tag, const char *json)
{
    os_report_emit(tag, json);
}

static size_t gen_labs(char *buf, size_t cap)
{
    size_t n = 0;
    lab_result_t r[LAST_MAX];
    int cnt = lab_last_results(r, LAST_MAX);
    n += (size_t)snprintf(buf + n, cap - n, "%-10s %-5s %s\n", "LAB", "RESULT", "DETAIL");
    for (int i = 0; i < cnt && n < cap; i++) {
        n += (size_t)snprintf(buf + n, cap - n, "%-10s %-5s %s\n", r[i].name, lab_status_name(r[i].status), r[i].detail);
    }
    if (cnt == 0 && n < cap) {
        n += (size_t)snprintf(buf + n, cap - n, "(no lab has run yet: try `lab all`)\n");
    }
    return n < cap ? n : cap - 1;
}

esp_err_t lab_init(void)
{
    return procfs_register("labs", gen_labs, "results of the last lab runs");
}
