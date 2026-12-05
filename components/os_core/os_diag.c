#include "os_diag.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "board_hal.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_safemode.h"

uint32_t os_diag_uptime_s(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000);
}

void os_diag_uptime_str(char *buf, size_t len)
{
    uint32_t s = os_diag_uptime_s();
    snprintf(buf, len, "%ud %02uh %02um %02us", (unsigned)(s / 86400), (unsigned)((s / 3600) % 24),
             (unsigned)((s / 60) % 60), (unsigned)(s % 60));
}

uint32_t os_diag_free_internal_kb(void)
{
    return (uint32_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
}

uint32_t os_diag_min_free_internal_kb(void)
{
    return (uint32_t)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024);
}

const char *os_diag_task_state_name(int state)
{
    switch (state) {
    case eRunning:   return "run";
    case eReady:     return "ready";
    case eBlocked:   return "block";
    case eSuspended: return "susp";
    case eDeleted:   return "del";
    default:         return "?";
    }
}

void os_diag_boot_report(void)
{
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    const esp_app_desc_t *app = esp_app_get_description();
    board_probe_t bp;
    board_probe(&bp);
    const esp_partition_t *run = esp_ota_get_running_partition();

    const char *verdict = bp.verdict == BOARD_VERDICT_OK ? "OK" :
                          bp.verdict == BOARD_VERDICT_WARN ? "WARN" : "MISMATCH";

    printf("------------------------------------------------------------\n");
    printf(" MiniOS-S3 v%s  (%s %s)\n", app->version, app->date, app->time);
    printf("------------------------------------------------------------\n");
    printf(" chip        : ESP32-S3 rev v%d.%d, %d cores @ up to %d MHz%s%s%s\n",
           ci.revision / 100, ci.revision % 100, ci.cores, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
           (ci.features & CHIP_FEATURE_WIFI_BGN) ? ", Wi-Fi" : "",
           (ci.features & CHIP_FEATURE_BLE) ? ", BLE" : "",
           (ci.features & CHIP_FEATURE_EMB_PSRAM) ? ", in-package PSRAM" : "");
    printf(" ESP-IDF     : %s\n", esp_get_idf_version());
    printf(" reset reason: %s\n", os_reset_reason_name(os_safemode_reset_reason()));
    printf(" flash       : %u MB detected (expected %u MB)\n", (unsigned)(bp.flash_bytes >> 20),
           (unsigned)(bp.expect_flash_bytes >> 20));
    printf(" PSRAM       : %u MB detected, %u KB in heap (expected %u MB, built for %s)\n",
           (unsigned)(bp.psram_bytes >> 20), (unsigned)(bp.psram_heap_bytes >> 10),
           (unsigned)(bp.expect_psram_bytes >> 20), bp.psram_octal_cfg ? "OCTAL" : "quad/none");
    printf(" board check : %s - %s\n", verdict, bp.summary);
    printf(" internal RAM: %u KB free (min ever %u KB)\n", (unsigned)os_diag_free_internal_kb(),
           (unsigned)os_diag_min_free_internal_kb());
    if (run) {
        printf(" running from: '%s' @ 0x%06" PRIx32 " (%u KB)\n", run->label, run->address, (unsigned)(run->size >> 10));
    }
    printf(" mode        : %s\n", os_safemode_active() ? "SAFE MODE" : "normal");
    printf("------------------------------------------------------------\n");
}

void os_diag_heap(void)
{
    struct { const char *name; uint32_t caps; } r[] = {
        { "internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT },
        { "dma-capable", MALLOC_CAP_DMA },
        { "PSRAM", MALLOC_CAP_SPIRAM },
    };
    printf("%-12s %10s %10s %10s %12s\n", "region", "total", "free", "min-free", "largest-blk");
    for (size_t i = 0; i < sizeof(r) / sizeof(r[0]); i++) {
        size_t total = heap_caps_get_total_size(r[i].caps);
        if (total == 0) {
            printf("%-12s %10s\n", r[i].name, "(none)");
            continue;
        }
        printf("%-12s %9uK %9uK %9uK %11uK\n", r[i].name, (unsigned)(total / 1024),
               (unsigned)(heap_caps_get_free_size(r[i].caps) / 1024),
               (unsigned)(heap_caps_get_minimum_free_size(r[i].caps) / 1024),
               (unsigned)(heap_caps_get_largest_free_block(r[i].caps) / 1024));
    }
    printf("(min-free = lowest free amount since boot; the number that predicts out-of-memory)\n");
}

int os_diag_snapshot_tasks(os_task_info_t *out, int max, uint32_t *total_rt)
{
    UBaseType_t n = uxTaskGetNumberOfTasks();
    TaskStatus_t *arr = malloc(n * sizeof(TaskStatus_t));
    if (!arr) {
        return 0;
    }
    configRUN_TIME_COUNTER_TYPE total = 0;
    n = uxTaskGetSystemState(arr, n, &total);
    int cnt = 0;
    for (UBaseType_t i = 0; i < n && cnt < max; i++) {
        os_task_info_t *t = &out[cnt++];
        snprintf(t->name, sizeof(t->name), "%s", arr[i].pcTaskName);
        t->prio      = (int)arr[i].uxCurrentPriority;
        t->state     = (int)arr[i].eCurrentState;
        t->stack_hwm = (uint32_t)arr[i].usStackHighWaterMark;
        t->runtime   = (uint32_t)arr[i].ulRunTimeCounter;
#if CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID
        t->core = (arr[i].xCoreID == tskNO_AFFINITY) ? -1 : (int)arr[i].xCoreID;
#else
        t->core = -1;
#endif
    }
    free(arr);
    if (total_rt) {
        *total_rt = (uint32_t)total;
    }
    return cnt;
}

void os_diag_tasks(void)
{
    os_task_info_t *t = malloc(40 * sizeof(os_task_info_t));
    if (!t) {
        printf("out of memory\n");
        return;
    }
    int n = os_diag_snapshot_tasks(t, 40, NULL);
    printf("%-16s %-6s %4s %4s %10s\n", "task", "state", "prio", "core", "stack-free");
    for (int i = 0; i < n; i++) {
        char core[12];
        if (t[i].core < 0) {
            snprintf(core, sizeof(core), "any");
        } else {
            snprintf(core, sizeof(core), "%d", t[i].core);
        }
        printf("%-16s %-6s %4d %4s %9uB\n", t[i].name, os_diag_task_state_name(t[i].state), t[i].prio, core,
               (unsigned)t[i].stack_hwm);
    }
    printf("(stack-free = smallest free stack ever seen; if it nears 0 the task is about to overflow)\n");
    free(t);
}

void os_diag_partitions(void)
{
    const esp_partition_t *run  = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    printf("%-10s %-5s %-4s %-10s %-10s\n", "label", "type", "sub", "offset", "size");
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it != NULL; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        printf("%-10s %-5s 0x%02x 0x%08" PRIx32 " 0x%08" PRIx32 " (%u KB)%s%s\n", p->label,
               p->type == ESP_PARTITION_TYPE_APP ? "app" : "data", (unsigned)p->subtype, p->address, p->size,
               (unsigned)(p->size >> 10), p == run ? "  <- running" : "",
               (p == boot && p != run) ? "  <- next boot" : "");
    }
}

uint32_t os_diag_memtest(int use_psram, size_t kb)
{
    uint32_t caps = use_psram ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest = heap_caps_get_largest_free_block(caps);
    size_t bytes = kb ? kb * 1024 : (largest / 100) * 95;
    if (bytes > largest) {
        bytes = (largest / 100) * 95;
    }
    bytes &= ~(size_t)3;
    if (bytes < 4096) {
        printf("memtest: not enough free memory in that region\n");
        return 0;
    }
    volatile uint32_t *mem = heap_caps_malloc(bytes, caps);
    if (!mem) {
        printf("memtest: allocation of %u KB failed\n", (unsigned)(bytes / 1024));
        return 0;
    }
    size_t words = bytes / 4;
    uint32_t bad = 0;
    uint32_t first_bad = 0xFFFFFFFFu;
    int64_t t0 = esp_timer_get_time();

    static const uint32_t patterns[] = { 0, 0xFFFFFFFFu, 0xAAAAAAAAu, 0x55555555u };
    for (int pass = 0; pass < 4; pass++) {
        uint32_t pat = patterns[pass];
        for (size_t i = 0; i < words; i++) {
            mem[i] = (pass == 0) ? (uint32_t)(i * 2654435761u) : (pass == 1 ? ~(uint32_t)(i * 2654435761u) : pat);
            if ((i & 0xFFFF) == 0xFFFF) {
                vTaskDelay(1); /* let the idle task run so the watchdog stays happy */
            }
        }
        for (size_t i = 0; i < words; i++) {
            uint32_t want = (pass == 0) ? (uint32_t)(i * 2654435761u) : (pass == 1 ? ~(uint32_t)(i * 2654435761u) : pat);
            if (mem[i] != want) {
                if (first_bad == 0xFFFFFFFFu) {
                    first_bad = (uint32_t)(i * 4);
                }
                bad++;
            }
            if ((i & 0xFFFF) == 0xFFFF) {
                vTaskDelay(1);
            }
        }
    }
    int64_t us = esp_timer_get_time() - t0;
    printf("memtest %s: %u KB x 4 passes in %.2f s -> %s\n", use_psram ? "PSRAM" : "internal",
           (unsigned)(bytes / 1024), us / 1e6, bad ? "FAIL" : "PASS");
    if (bad) {
        printf("  %u bad words, first bad byte offset 0x%08x (a real 8 MB module must have zero)\n",
               (unsigned)bad, (unsigned)first_bad);
    }
    heap_caps_free((void *)mem);
    return bad;
}


/* ------------------------------------------------------------------ CPU sampler */

#define CPU_MAX 48
#ifndef CONFIG_FREERTOS_NUMBER_OF_CORES
#define CONFIG_FREERTOS_NUMBER_OF_CORES 2
#endif

typedef struct { char name[16]; uint32_t rt; } rt_prev_t;

static rt_prev_t    s_prev[CPU_MAX];
static int          s_prev_n;
static uint32_t     s_prev_total;
static os_cpu_row_t s_rows[CPU_MAX];
static int          s_rows_n;
static int          s_busy;
static portMUX_TYPE s_cpu_mux = portMUX_INITIALIZER_UNLOCKED;

void os_diag_cpu_update(void)
{
    os_task_info_t *t = malloc(CPU_MAX * sizeof(os_task_info_t));
    os_cpu_row_t   *rows = malloc(CPU_MAX * sizeof(os_cpu_row_t));
    if (!t || !rows) {
        free(t);
        free(rows);
        return;
    }
    uint32_t total = 0;
    int n = os_diag_snapshot_tasks(t, CPU_MAX, &total);
    uint32_t dt = total - s_prev_total;
    int idle_sum = 0;
    rt_prev_t newprev[CPU_MAX];

    for (int i = 0; i < n; i++) {
        int pct = 0;
        for (int j = 0; j < s_prev_n; j++) {
            if (strncmp(t[i].name, s_prev[j].name, sizeof(t[i].name)) == 0) {
                uint32_t d = t[i].runtime - s_prev[j].rt;
                pct = dt ? (int)(((uint64_t)d * 100) / ((uint64_t)dt * CONFIG_FREERTOS_NUMBER_OF_CORES)) : 0;
                break;
            }
        }
        if (pct > 100) {
            pct = 100;
        }
        snprintf(rows[i].name, sizeof(rows[i].name), "%s", t[i].name);
        rows[i].prio = t[i].prio;
        rows[i].state = t[i].state;
        rows[i].core = t[i].core;
        rows[i].stack_free = t[i].stack_hwm;
        rows[i].cpu_pct = pct;
        if (strncmp(t[i].name, "IDLE", 4) == 0) {
            idle_sum += pct;
        }
        snprintf(newprev[i].name, sizeof(newprev[i].name), "%s", t[i].name);
        newprev[i].rt = t[i].runtime;
    }
    int busy = 100 - idle_sum;
    if (s_prev_n == 0) {
        busy = 0;                     /* first sample: nothing to compare with yet */
    }
    if (busy < 0) busy = 0;
    if (busy > 100) busy = 100;

    portENTER_CRITICAL(&s_cpu_mux);
    memcpy(s_rows, rows, (size_t)n * sizeof(os_cpu_row_t));
    s_rows_n = n;
    s_busy = busy;
    memcpy(s_prev, newprev, (size_t)n * sizeof(rt_prev_t));
    s_prev_n = n;
    s_prev_total = total;
    portEXIT_CRITICAL(&s_cpu_mux);
    free(t);
    free(rows);
}

int os_diag_cpu_pct_for(const char *task_name)
{
    int pct = 0;
    portENTER_CRITICAL(&s_cpu_mux);
    for (int i = 0; i < s_rows_n; i++) {
        if (strncmp(s_rows[i].name, task_name, sizeof(s_rows[i].name) - 1) == 0) {
            pct = s_rows[i].cpu_pct;
            break;
        }
    }
    portEXIT_CRITICAL(&s_cpu_mux);
    return pct;
}

int os_diag_cpu_rows(os_cpu_row_t *out, int max, int *busy_pct)
{
    int n;
    portENTER_CRITICAL(&s_cpu_mux);
    n = s_rows_n < max ? s_rows_n : max;
    memcpy(out, s_rows, (size_t)n * sizeof(os_cpu_row_t));
    if (busy_pct) {
        *busy_pct = s_busy;
    }
    portEXIT_CRITICAL(&s_cpu_mux);
    return n;
}

int os_diag_busy_pct(void)
{
    int b;
    portENTER_CRITICAL(&s_cpu_mux);
    b = s_busy;
    portEXIT_CRITICAL(&s_cpu_mux);
    return b;
}
