#include "os_procfs.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    const char  *name;
    const char  *desc;
    procfs_gen_t gen;
} entry_t;

static entry_t s_entries[PROCFS_MAX];
static int     s_count;

esp_err_t procfs_register(const char *name, procfs_gen_t gen, const char *desc)
{
    if (!name || !gen || s_count >= PROCFS_MAX) {
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < s_count; i++) {
        if (strcmp(s_entries[i].name, name) == 0) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    s_entries[s_count++] = (entry_t){ .name = name, .desc = desc, .gen = gen };
    return ESP_OK;
}

int         procfs_count(void)       { return s_count; }
const char *procfs_name(int i)       { return (i >= 0 && i < s_count) ? s_entries[i].name : NULL; }
const char *procfs_desc(int i)       { return (i >= 0 && i < s_count) ? s_entries[i].desc : NULL; }

int procfs_read(const char *name, char *buf, size_t cap)
{
    for (int i = 0; i < s_count; i++) {
        if (strcmp(s_entries[i].name, name) == 0) {
            buf[0] = '\0';
            return (int)s_entries[i].gen(buf, cap);
        }
    }
    return -1;
}

/* ======================================================================================
 * The /proc files owned by os_core. Each generator writes fresh text every time it is read.
 * ==================================================================================== */
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "os_diag.h"
#include "os_events.h"
#include "os_ipc.h"
#include "os_liveness.h"
#include "os_proc.h"
#include "os_safemode.h"
#include "sdkconfig.h"

#define APPEND(...) do { if (n < cap) { n += (size_t)snprintf(buf + n, cap - n, __VA_ARGS__); } } while (0)
#define DONE() do { if (n >= cap) { n = cap ? cap - 1 : 0; } return n; } while (0)

static size_t gen_version(char *buf, size_t cap)
{
    size_t n = 0;
    const esp_app_desc_t *a = esp_app_get_description();
    APPEND("MiniOS-S3 %s (built %s %s)\n", a->version, a->date, a->time);
    APPEND("kernel: FreeRTOS (ESP-IDF %s), xtensa-esp32s3\n", esp_get_idf_version());
    DONE();
}

static size_t gen_uptime(char *buf, size_t cap)
{
    size_t n = 0;
    uint64_t us = (uint64_t)esp_timer_get_time();
    APPEND("%u.%02u seconds\n", (unsigned)(us / 1000000), (unsigned)((us / 10000) % 100));
    APPEND("last_reset: %s\n", os_reset_reason_name(os_safemode_reset_reason()));
    APPEND("unproven_boots: %u\n", (unsigned)os_safemode_unproven_boots());
    DONE();
}

static size_t gen_meminfo(char *buf, size_t cap)
{
    size_t n = 0;
    uint32_t i = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    APPEND("InternalTotal: %8u kB\n", (unsigned)(heap_caps_get_total_size(i) / 1024));
    APPEND("InternalFree:  %8u kB\n", (unsigned)(heap_caps_get_free_size(i) / 1024));
    APPEND("InternalMin:   %8u kB   (lowest free since boot)\n", (unsigned)(heap_caps_get_minimum_free_size(i) / 1024));
    APPEND("InternalLargestBlock: %u kB\n", (unsigned)(heap_caps_get_largest_free_block(i) / 1024));
    APPEND("PsramTotal:    %8u kB\n", (unsigned)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024));
    APPEND("PsramFree:     %8u kB\n", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    APPEND("PsramMin:      %8u kB\n", (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM) / 1024));
    DONE();
}

static size_t gen_cpuinfo(char *buf, size_t cap)
{
    size_t n = 0;
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    APPEND("model:    ESP32-S3 rev v%d.%d\n", ci.revision / 100, ci.revision % 100);
    APPEND("cores:    %d (Xtensa LX7)\n", ci.cores);
    APPEND("max_mhz:  %d\n", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    APPEND("tick_hz:  %d  (one scheduler tick = %d ms)\n", CONFIG_FREERTOS_HZ, 1000 / CONFIG_FREERTOS_HZ);
    APPEND("busy:     %d%% over the last second\n", os_diag_busy_pct());
    DONE();
}

static size_t gen_tasks(char *buf, size_t cap)
{
    size_t n = 0;
    os_cpu_row_t rows[48];
    int busy;
    int cnt = os_diag_cpu_rows(rows, 48, &busy);
    APPEND("%-16s %-6s %4s %4s %6s %10s\n", "TASK", "STATE", "PRIO", "CORE", "CPU%", "STACK-FREE");
    for (int i = 0; i < cnt; i++) {
        char core[12];
        if (rows[i].core < 0) snprintf(core, sizeof(core), "any"); else snprintf(core, sizeof(core), "%d", rows[i].core);
        APPEND("%-16s %-6s %4d %4s %5d%% %9uB\n", rows[i].name, os_diag_task_state_name(rows[i].state),
               rows[i].prio, core, rows[i].cpu_pct, (unsigned)rows[i].stack_free);
    }
    DONE();
}

static size_t gen_ps(char *buf, size_t cap)
{
    size_t n = 0;
    os_proc_info_t pi[PROC_MAX];
    int cnt = os_proc_snapshot(pi, PROC_MAX, false);
    APPEND("%4s %-14s %1s %4s %4s %5s %10s %9s %7s %s\n", "PID", "NAME", "S", "PRIO", "CORE", "CPU%", "STACK-FREE",
           "PROGRESS", "AGE", "FLAGS");
    for (int i = 0; i < cnt; i++) {
        char core[12];
        if (pi[i].core < 0) snprintf(core, sizeof(core), "any"); else snprintf(core, sizeof(core), "%d", pi[i].core);
        APPEND("%4d %-14s %c %4d %4s %4d%% %9uB %9u %6us %s\n", pi[i].pid, pi[i].name, pi[i].state, pi[i].prio, core,
               pi[i].cpu_pct, (unsigned)pi[i].stack_free, (unsigned)pi[i].progress, (unsigned)pi[i].age_s,
               pi[i].kernel ? "kernel" : "user");
    }
    DONE();
}

static size_t gen_ipc(char *buf, size_t cap)
{
    size_t n = 0;
    APPEND("%-3s %-14s %-8s %-16s %9s %9s %9s\n", "ID", "NAME", "TYPE", "STATE", "A", "B", "C");
    for (int i = 0; i < IPC_MAX; i++) {
        ipc_obj_t o;
        char st[24];
        if (ipc_get(i, &o, st, sizeof(st))) {
            APPEND("%-3d %-14s %-8s %-16s %9u %9u %9u\n", i, o.name, ipc_type_name(o.type), st, (unsigned)o.ops_a,
                   (unsigned)o.ops_b, (unsigned)o.ops_c);
        }
    }
    DONE();
}

static size_t gen_liveness(char *buf, size_t cap)
{
    size_t n = 0;
    APPEND("%-3s %-12s %6s %9s %9s %7s %9s %s\n", "ID", "NAME", "PID", "TIMEOUT", "LAST-BEAT", "STALLS", "RECOVERED",
           "STATE");
    for (int i = 0; i < LIVE_MAX; i++) {
        live_info_t li;
        if (live_get(i, &li)) {
            APPEND("%-3d %-12s %6d %7ums %7ums %7u %9u %s\n", i, li.name, li.pid, (unsigned)li.timeout_ms,
                   (unsigned)li.age_ms, (unsigned)li.stalls, (unsigned)li.recoveries, li.stalled ? "STALLED" : "ok");
        }
    }
    DONE();
}

static size_t gen_partitions(char *buf, size_t cap)
{
    size_t n = 0;
    APPEND("%-10s %-5s %-5s %-10s %-10s\n", "LABEL", "TYPE", "SUB", "OFFSET", "SIZE");
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it != NULL; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        APPEND("%-10s %-5s 0x%02x  0x%08x 0x%08x\n", p->label, p->type == ESP_PARTITION_TYPE_APP ? "app" : "data",
               (unsigned)p->subtype, (unsigned)p->address, (unsigned)p->size);
    }
    DONE();
}

static size_t gen_events(char *buf, size_t cap)
{
    size_t n = 0;
    os_events_stats_t s;
    os_events_get_stats(&s);
    APPEND("event_bus_version: %d\npublished: %u\ndispatched: %u\ndropped: %u\nsubscribers: %u\n", OS_EVENTS_VERSION,
           (unsigned)s.published, (unsigned)s.dispatched, (unsigned)s.dropped, (unsigned)s.subscribers);
    DONE();
}

void os_procfs_register_core(void)
{
    procfs_register("version",    gen_version,    "OS name, version, kernel");
    procfs_register("uptime",     gen_uptime,     "seconds since boot, last reset reason");
    procfs_register("meminfo",    gen_meminfo,    "heap (internal RAM) and PSRAM usage");
    procfs_register("cpuinfo",    gen_cpuinfo,    "chip, cores, tick rate, CPU load");
    procfs_register("tasks",      gen_tasks,      "every FreeRTOS task (kernel view)");
    procfs_register("ps",         gen_ps,         "process table (our PCBs)");
    procfs_register("ipc",        gen_ipc,        "queues, mutexes, semaphores");
    procfs_register("liveness",   gen_liveness,   "software watchdog table");
    procfs_register("partitions", gen_partitions, "flash partition table");
    procfs_register("events",     gen_events,     "event bus statistics");
}
