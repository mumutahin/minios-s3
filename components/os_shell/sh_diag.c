/*
 * sh_diag.c - diagnostics and administration commands: info, heap, tasks, stacks, parts, logs, dmesg,
 * events, svc, app, settings, ota, safemode, pins, memtest, crash, memwatch.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "board_hal.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_app.h"
#include "os_diag.h"
#include "os_events.h"
#include "os_log.h"
#include "os_ota.h"
#include "os_safemode.h"
#include "os_service.h"
#include "os_settings.h"
#include "os_supervisor.h"
#include "sh_internal.h"

static int cmd_info(int argc, char **argv)   { (void)argc; (void)argv; os_diag_boot_report(); return 0; }
static int cmd_heap(int argc, char **argv)   { (void)argc; (void)argv; os_diag_heap(); return 0; }
static int cmd_tasks(int argc, char **argv)  { (void)argc; (void)argv; os_diag_tasks(); return 0; }
static int cmd_parts(int argc, char **argv)  { (void)argc; (void)argv; os_diag_partitions(); return 0; }

static int cmd_logs(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "clear") == 0) {
        os_log_clear();
        printf("log ring cleared\n");
        return 0;
    }
    size_t n = argc > 1 ? (size_t)atoi(argv[1]) : 40;
    printf("--- last %u lines (ring %u/%u bytes) ---\n", (unsigned)n, (unsigned)os_log_used(), (unsigned)os_log_capacity());
    os_log_tail(n);
    return 0;
}

static int cmd_events(int argc, char **argv)
{
    (void)argc; (void)argv;
    os_events_stats_t s;
    os_events_get_stats(&s);
    printf("event bus v%d: published=%u dispatched=%u dropped=%u subscribers=%u\n", OS_EVENTS_VERSION,
           (unsigned)s.published, (unsigned)s.dispatched, (unsigned)s.dropped, (unsigned)s.subscribers);
    return 0;
}

/* ---------------------------------------------------------------- stacks, memwatch */

static int cmp_stack(const void *a, const void *b)
{
    const os_cpu_row_t *x = a, *y = b;
    return (x->stack_free > y->stack_free) - (x->stack_free < y->stack_free);
}

static int cmd_stacks(int argc, char **argv)
{
    (void)argc; (void)argv;
    os_mem_report_t rep = os_supervisor_check_now();
    os_cpu_row_t *rows = malloc(48 * sizeof(os_cpu_row_t));
    if (!rows) {
        return 1;
    }
    int n = os_diag_cpu_rows(rows, 48, NULL);
    qsort(rows, (size_t)n, sizeof(os_cpu_row_t), cmp_stack);
    printf("%-16s %10s   (smallest amount EVER free = high-water mark)\n", "TASK", "FREE-STACK");
    for (int i = 0; i < n; i++) {
        printf("%-16s %9uB   %s\n", rows[i].name, (unsigned)rows[i].stack_free,
               rows[i].stack_free < (uint32_t)rep.stack_limit_b ? "<-- BELOW LIMIT" : "");
    }
    free(rows);
    printf("limit = %d bytes (change with: memwatch stack <bytes>)\n", rep.stack_limit_b);
    return 0;
}

static int cmd_memwatch(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "heap") == 0) {
        printf("%s\n", os_settings_set("lowmem_kb", argv[2]) == ESP_OK ? "heap warning limit saved" : "rejected (4..400 KB)");
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "stack") == 0) {
        printf("%s\n", os_settings_set("stack_warn_b", argv[2]) == ESP_OK ? "stack warning limit saved" : "rejected (32..4096 bytes)");
        return 0;
    }
    os_mem_report_t r = os_supervisor_check_now();
    printf("heap : %u KB free, limit %d KB   -> %s\n", (unsigned)r.heap_free_kb, r.heap_limit_kb, r.heap_low ? "LOW MEMORY" : "ok");
    printf("stack: least free stack is %u B in task '%s', limit %d B   -> %s (%d task(s) below)\n", (unsigned)r.worst_free,
           r.worst_task, r.stack_limit_b, r.stack_low ? "LOW STACK" : "ok", r.stack_low);
    printf("warnings raised so far: %u   (checked automatically every 5 s)\n", (unsigned)os_supervisor_warning_count());
    return 0;
}

/* ---------------------------------------------------------------- settings, svc, app */

static int cmd_settings(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "list") == 0) {
        os_settings_print_all();
        return 0;
    }
    if (strcmp(argv[1], "get") == 0 && argc == 3) {
        char v[40];
        if (os_settings_get_str(argv[2], v, sizeof(v)) != ESP_OK) {
            snprintf(v, sizeof(v), "%d", (int)os_settings_get_int(argv[2]));
        }
        printf("%s = %s\n", argv[2], v);
        return 0;
    }
    if (strcmp(argv[1], "set") == 0 && argc == 4) {
        esp_err_t e = os_settings_set(argv[2], argv[3]);
        printf("%s\n", e == ESP_OK ? "ok" : e == ESP_ERR_NOT_FOUND ? "unknown key (see: settings list)"
                                            : "rejected (wrong type or out of range)");
        return e == ESP_OK ? 0 : 1;
    }
    if (strcmp(argv[1], "reset") == 0 && argc == 3) {
        printf("%s\n", os_settings_reset_key(argv[2]) == ESP_OK ? "ok (back to default)" : "unknown key");
        return 0;
    }
    if (strcmp(argv[1], "factory-reset") == 0) {
        printf("%s\n", os_settings_factory_reset() == ESP_OK ? "all user settings erased" : "failed");
        return 0;
    }
    printf("usage: settings [list] | get <key> | set <key> <value> | reset <key> | factory-reset\n");
    return 1;
}

static int cmd_svc(int argc, char **argv)
{
    (void)argc; (void)argv;
    printf("%-11s %-9s %-9s %-8s %-6s %s\n", "service", "state", "start", "health", "ess.", "deps");
    for (int i = 0; i < os_service_count(); i++) {
        os_service_t *s = os_service_at(i);
        printf("%-11s %-9s %6u ms %6u %-6s", s->name, os_svc_state_name(s->state), (unsigned)s->start_ms,
               (unsigned)s->health_fails, s->essential ? "yes" : "no");
        for (int d = 0; d < 4 && s->deps[d]; d++) {
            printf(" %s", s->deps[d]);
        }
        if (s->state == OS_SVC_FAILED) {
            printf("  [%s]", esp_err_to_name(s->last_err));
        }
        printf("\n");
    }
    printf("stable boot: %s (%u/%d s healthy)\n", os_supervisor_is_stable() ? "yes" : "not yet",
           (unsigned)os_supervisor_healthy_seconds(), CONFIG_OS_STABLE_SECONDS);
    return 0;
}

static int cmd_app(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "list") == 0) {
        printf("%-9s %-9s %s\n", "daemon", "state", "description");
        for (int i = 0; i < os_app_count(); i++) {
            os_app_t *a = os_app_at(i);
            printf("%-9s %-9s %s\n", a->name, os_app_state_name(os_app_current_state(a)), a->desc);
        }
        if (os_safemode_active()) {
            printf("(safe mode: daemons are not auto-started; you may still start them by hand)\n");
        }
        return 0;
    }
    if (argc == 3 && (strcmp(argv[1], "start") == 0 || strcmp(argv[1], "stop") == 0)) {
        esp_err_t e = argv[1][2] == 'a' ? os_app_start(argv[2]) : os_app_stop(argv[2]);
        printf("%s\n", e == ESP_OK ? "ok" : esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    }
    printf("usage: app [list] | start <name> | stop <name>\n");
    return 1;
}

static int cmd_ota(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        os_ota_print_status();
        return 0;
    }
    if (strcmp(argv[1], "confirm") == 0) {
        printf("%s\n", os_ota_confirm() == ESP_OK ? "ok" : "failed");
        return 0;
    }
    if (strcmp(argv[1], "rollback") == 0) {
        os_safemode_note_planned_reboot();
        printf("rolling back (fails harmlessly if there is no previous valid image)...\n");
        esp_err_t e = os_ota_rollback();
        printf("rollback not possible: %s\n", esp_err_to_name(e));
        return 1;
    }
    printf("usage: ota [status] | confirm | rollback\n");
    return 1;
}

static int cmd_safemode(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        os_safemode_print_status();
        return 0;
    }
    if (strcmp(argv[1], "enter") == 0) {
        os_safemode_request_next_boot();
        printf("next boot will be SAFE MODE. Rebooting.\n");
        return sh_cmd_reboot(0, NULL);
    }
    if (strcmp(argv[1], "clear") == 0) {
        os_safemode_clear();
        printf("crash-loop counter cleared (the NEXT boot will be a normal boot; this one stays as it is)\n");
        return 0;
    }
    printf("usage: safemode [status] | enter | clear\n");
    return 1;
}

static int cmd_pins(int argc, char **argv)
{
    if (argc == 2) {
        int g = atoi(argv[1]);
        const char *why;
        board_pin_class_t c = board_gpio_class(g, &why);
        printf("GPIO%d: %s - %s\n", g, board_pin_class_name(c), why);
        return 0;
    }
    board_print_pinmap();
    return 0;
}

static int cmd_memtest(int argc, char **argv)
{
    int psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
    size_t kb = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "internal") == 0) {
            psram = 0;
        } else if (strcmp(argv[i], "psram") == 0) {
            psram = 1;
        } else {
            kb = (size_t)atoi(argv[i]);
        }
    }
    if (psram && heap_caps_get_total_size(MALLOC_CAP_SPIRAM) == 0) {
        printf("no PSRAM detected - check `info` and docs/01_SETUP_GUIDE.md, Part 11 (flash/PSRAM mode trap)\n");
        return 1;
    }
    if (!psram && kb == 0) {
        kb = 64;
    }
    return os_diag_memtest(psram, kb) == 0 ? 0 : 1;
}

static int cmd_crash(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "info") == 0) {
        if (esp_core_dump_image_check() != ESP_OK) {
            printf("no core dump stored (good: the system has not crashed)\n");
            return 0;
        }
        esp_core_dump_summary_t *s = calloc(1, sizeof(*s));
        if (s && esp_core_dump_get_summary(s) == ESP_OK) {
            printf("a core dump from an earlier crash is stored. crashed task: %s, pc=0x%08x\n", s->exc_task, (unsigned)s->exc_pc);
        } else {
            printf("a core dump from an earlier crash is stored (summary unavailable)\n");
        }
        printf("decode it on your PC:  idf.py coredump-info   (or coredump-debug)\n");
        free(s);
        return 0;
    }
    if (strcmp(argv[1], "erase") == 0) {
        printf("%s\n", esp_core_dump_image_erase() == ESP_OK ? "core dump erased" : "nothing to erase");
        return 0;
    }
    printf("usage: crash [info] | erase\n");
    return 1;
}

void sh_register_diag(void)
{
    sh_register("info", "boot report: chip, flash, PSRAM, reset reason, board check", NULL, cmd_info,
                MAN("info", "the OS checks the real hardware against what it was configured for and reports mismatches", "info"));
    sh_register("heap", "heap totals per memory region", NULL, cmd_heap,
                MAN("heap", "memory regions: internal RAM (fast), DMA-capable, PSRAM (large)", "heap"));
    sh_register("tasks", "FreeRTOS task table (kernel view)", NULL, cmd_tasks,
                MAN("tasks", "FreeRTOS only knows tasks; `ps` adds our process layer on top", "tasks   then   ps"));
    sh_register("stacks", "stack high-water mark of every task", NULL, cmd_stacks,
                MAN("stacks", "each task owns a fixed stack; the high-water mark shows how close it came to overflowing",
                    "stacks   |   lab mem"));
    sh_register("memwatch", "heap/stack warning limits", "[heap <KB>|stack <bytes>]", cmd_memwatch,
                MAN("memwatch | memwatch heap <KB> | memwatch stack <bytes>",
                    "resource limits: the supervisor warns (log + event) when a limit is crossed",
                    "memwatch   |   memwatch heap 100   |   run memhog 150 ; memwatch"));
    sh_register("parts", "flash partition table", NULL, cmd_parts,
                MAN("parts", "flash is divided into partitions: bootloader, OTA slots, settings, storage", "parts   |   cat /proc/partitions"));
    sh_register("logs", "recent log lines", "[n|clear]", cmd_logs,
                MAN("logs [n | clear]", "the log ring keeps messages even when no terminal was connected", "logs 20"));
    sh_register("dmesg", "kernel log messages (same as logs)", "[n]", cmd_logs,
                MAN("dmesg [n]", "like Linux dmesg: the kernel's message buffer", "dmesg 30"));
    sh_register("events", "event bus statistics", NULL, cmd_events,
                MAN("events", "the event bus is a queue + dispatcher task: publishers never call subscribers directly", "events"));
    sh_register("svc", "service manager table", NULL, cmd_svc,
                MAN("svc", "services start in dependency order; essential ones decide whether the boot is 'stable'", "svc"));
    sh_register("app", "list / start / stop daemons", "[list|start <n>|stop <n>]", cmd_app,
                MAN("app [list | start <name> | stop <name>]", "daemons are background processes managed by the app manager",
                    "app list ; app stop sysmon ; app start sysmon"));
    sh_register("settings", "list / get / set validated settings", "[list|get k|set k v|reset k|factory-reset]", cmd_settings,
                MAN("settings [list | get <k> | set <k> <v> | reset <k> | factory-reset]",
                    "persistent configuration stored in NVS flash; every value is range-checked",
                    "settings list   |   settings set mon_period_s 2"));
    sh_register("ota", "OTA slot state, confirm or roll back", "[status|confirm|rollback]", cmd_ota,
                MAN("ota [status | confirm | rollback]", "a new firmware boots 'pending' and is rolled back automatically unless it proves healthy",
                    "ota status"));
    sh_register("safemode", "crash-loop protection", "[status|enter|clear]", cmd_safemode,
                MAN("safemode [status | enter | clear]", "after repeated bad boots the OS starts with core services only",
                    "safemode status"));
    sh_register("pins", "GPIO safety map", "[gpio]", cmd_pins,
                MAN("pins [gpio]", "some GPIO pins are wired to flash/PSRAM or read at boot: using them breaks the board",
                    "pins   |   pins 35"));
    sh_register("memtest", "pattern-test PSRAM or internal RAM", "[psram|internal] [kb]", cmd_memtest,
                MAN("memtest [psram|internal] [kb]", "writes patterns into free memory and reads them back (detects fake/faulty RAM)",
                    "memtest psram 512"));
    sh_register("crash", "stored crash dump info / erase", "[info|erase]", cmd_crash,
                MAN("crash [info | erase]", "if the chip ever crashes, a core dump is saved to flash for later analysis (we never crash it on purpose)",
                    "crash info"));
}
