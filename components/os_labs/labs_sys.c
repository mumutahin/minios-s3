/*
 * labs_sys.c - SYSTEM labs: software watchdog (stall detection + recovery), memory/stack limit
 * warnings, and `lab all` (runs everything and saves a report).
 */
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "os_diag.h"
#include "os_fs.h"
#include "os_liveness.h"
#include "os_prog.h"
#include "os_supervisor.h"
#include "labs_common.h"

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* =============================================================== lab watchdog */

static void kill_all_named(const char *name)
{
    os_proc_info_t pi[PROC_MAX];
    int n = os_proc_snapshot(pi, PROC_MAX, false);
    for (int i = 0; i < n; i++) {
        if (!pi[i].kernel && strcmp(pi[i].name, name) == 0 && pi[i].state != 'Z') {
            os_proc_signal(pi[i].pid, OS_SIGKILL);
        }
    }
}

lab_result_t lab_watchdog(void)
{
    if (!lab_begin()) {
        return lab_finish("watchdog", LAB_INFO, "busy");
    }
    printf("LAB SOFTWARE WATCHDOG: three workers send a heartbeat every 200 ms. We make ONE of them hang.\n");
    printf("The monitor must notice (silence > 1000 ms), log a warning and restart it, without touching the others.\n\n");
    const char *names[3] = { "wd-a", "wd-b", "wd-c" };
    int pids[3];
    for (int i = 0; i < 3; i++) {
        pids[i] = os_prog_run("beater", names[i], 0);
    }
    lab_sleep_ms(700);
    int idb = live_find("wd-b");
    live_info_t before;
    bool started = idb >= 0 && live_get(idb, &before) && live_find("wd-a") >= 0 && live_find("wd-c") >= 0;
    if (!started) {
        kill_all_named("beater");
        lab_end();
        return lab_finish("watchdog", LAB_FAIL, "workers did not register with the watchdog");
    }
    printf("  workers running: wd-a pid %d, wd-b pid %d, wd-c pid %d\n", pids[0], pids[1], pids[2]);
    uint32_t t_inj = now_ms();
    live_inject_stall("wd-b");
    printf("  t=+0 ms     fault injected: wd-b will hang\n");

    live_info_t li = before;
    bool recovered = false;
    for (int i = 0; i < 100; i++) {                      /* wait up to 5 s */
        lab_sleep_ms(50);
        live_get(idb, &li);
        if (li.stalls > before.stalls && li.recoveries > before.recoveries && !li.stalled) {
            recovered = true;
            break;
        }
    }
    live_info_t a, c;
    live_get(live_find("wd-a"), &a);
    live_get(live_find("wd-c"), &c);
    if (li.detect_ms >= t_inj) {
        printf("  t=+%-5u ms  monitor DETECTED the stall (silent > %u ms) and restarted wd-b\n",
               (unsigned)(li.detect_ms - t_inj), (unsigned)li.timeout_ms);
    }
    if (recovered && li.recover_ms >= t_inj) {
        printf("  t=+%-5u ms  heartbeats of the restarted wd-b are back: RECOVERED (new pid %d)\n",
               (unsigned)(li.recover_ms - t_inj), li.pid);
    } else {
        printf("  wd-b did not recover within 5 s\n");
    }
    printf("  other workers: wd-a stalls=%u, wd-c stalls=%u (must both be 0)\n", (unsigned)a.stalls, (unsigned)c.stalls);
    printf("\nWhy: a healthy task proves it is alive by calling live_beat(). The monitor compares the age of the last\n"
           "heartbeat with the task's timeout; too old => STALLED => warning + recovery action (kill and restart).\n"
           "This is the software layer; the ESP32 hardware watchdog (TWDT) stays as the last-resort safety net.\n");

    kill_all_named("beater");
    lab_sleep_ms(400);
    lab_end();
    if (recovered && a.stalls == 0 && c.stalls == 0) {
        return lab_finish("watchdog", LAB_PASS, "stall detected after %u ms, recovered after %u ms, others unaffected",
                          (unsigned)(li.detect_ms - t_inj), (unsigned)(li.recover_ms - t_inj));
    }
    return lab_finish("watchdog", LAB_FAIL, "recovered=%d stalls a=%u c=%u", recovered, (unsigned)a.stalls, (unsigned)c.stalls);
}

/* =============================================================== lab mem */

lab_result_t lab_mem(void)
{
    if (!lab_begin()) {
        return lab_finish("mem", LAB_INFO, "busy");
    }
    printf("LAB MEMORY AND STACK MONITOR\n\n");
    printf("Part 1 - heap limit. The supervisor warns when free internal RAM drops below a limit.\n");
    uint32_t free0 = os_diag_free_internal_kb();
    int limit = (int)free0 - 8;
    os_supervisor_set_override(limit, -1);
    os_mem_report_t r0 = os_supervisor_check_now();
    void *blk = heap_caps_malloc(24 * 1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (blk) {
        memset(blk, 0x5A, 24 * 1024);
    }
    os_mem_report_t r1 = os_supervisor_check_now();
    if (blk) {
        heap_caps_free(blk);
    }
    os_mem_report_t r2 = os_supervisor_check_now();
    printf("  limit set to %d KB (free is %u KB)       -> warning: %s\n", limit, (unsigned)free0, r0.heap_low ? "YES" : "no");
    printf("  allocated 24 KB (free now %u KB)         -> warning: %s\n", (unsigned)r1.heap_free_kb, r1.heap_low ? "YES (LOW MEMORY)" : "no");
    printf("  freed it (free now %u KB)                -> warning: %s\n", (unsigned)r2.heap_free_kb, r2.heap_low ? "YES" : "no (cleared)");
    bool heap_ok = !r0.heap_low && r1.heap_low && !r2.heap_low;
    os_supervisor_set_override(-1, -1);

    printf("\nPart 2 - stack high-water marks. Three processes with different stack sizes each use a controlled amount.\n");
    const uint32_t stacks[3] = { 2560, 3584, 4608 };
    const char *use[3] = { "800", "1600", "2400" };
    int pids[3];
    for (int i = 0; i < 3; i++) {
        pids[i] = os_prog_run("stackuse", use[i], stacks[i]);
    }
    lab_sleep_ms(500);
    os_proc_info_t pi[PROC_MAX];
    int n = os_proc_snapshot(pi, PROC_MAX, false);
    printf("  %-6s %10s %12s %12s %8s\n", "PID", "STACK-SIZE", "USED(est)", "FREE(min)", "USED%");
    uint32_t min_free = 0xFFFFFFFFu;
    int found = 0;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < 3; k++) {
            if (pi[i].pid == pids[k] && pi[i].pid > 0) {
                uint32_t used = pi[i].stack_bytes - pi[i].stack_free;
                printf("  %-6d %9uB %11uB %11uB %7u%%\n", pi[i].pid, (unsigned)pi[i].stack_bytes, (unsigned)used,
                       (unsigned)pi[i].stack_free, (unsigned)(used * 100 / pi[i].stack_bytes));
                if (pi[i].stack_free < min_free) {
                    min_free = pi[i].stack_free;
                }
                found++;
            }
        }
    }
    bool stack_ok = false;
    if (found == 3) {
        os_supervisor_set_override(-1, (int)min_free + 1);        /* limit just above the smallest free value */
        os_mem_report_t rs = os_supervisor_check_now();
        printf("  limit set just above the smallest of the three; system tasks (ipc0/ipc1/IDLE...) have little spare stack by design\n");
        printf("  stack limit set to %u B -> %d task(s) below it; least free: '%s' with %u B  -> warning: %s\n",
               (unsigned)(min_free + 1), rs.stack_low, rs.worst_task, (unsigned)rs.worst_free,
               rs.stack_low ? "YES (LOW STACK)" : "no");
        stack_ok = rs.stack_low >= 1 && rs.worst_free <= min_free;
        os_supervisor_set_override(-1, -1);
    }
    for (int i = 0; i < 3; i++) {
        if (pids[i] > 0) {
            os_proc_signal(pids[i], OS_SIGKILL);
        }
    }
    printf("\nWhy: every task owns a fixed-size STACK (local variables + function calls). If it is too small the task\n"
           "crashes (stack overflow); too big wastes RAM. FreeRTOS records the HIGH-WATER MARK (the least free stack\n"
           "ever seen); we read it and warn BEFORE an overflow. The heap is the shared pool for malloc().\n");
    lab_end();
    if (heap_ok && stack_ok) {
        return lab_finish("mem", LAB_PASS, "heap warning raised at limit and cleared; stack limit warning raised for '%u B free' task",
                          (unsigned)min_free);
    }
    return lab_finish("mem", LAB_FAIL, "heap_ok=%d stack_ok=%d (found %d stack processes)", heap_ok, stack_ok, found);
}

/* =============================================================== lab all */

void lab_all(void)
{
    lab_result_t res[8];
    int n = 0;
    uint32_t t0 = now_ms();
    printf("===== RUNNING ALL LABS (about 40 seconds) =====\n\n");
    res[n++] = lab_race(50000, "both");        printf("\n");
    res[n++] = lab_sched(3);                   printf("\n");
    res[n++] = lab_inversion();                printf("\n");
    res[n++] = lab_phil(3);                    printf("\n");
    res[n++] = lab_prodcons(40, 4);            printf("\n");
    res[n++] = lab_events(40);                 printf("\n");
    res[n++] = lab_watchdog();                 printf("\n");
    res[n++] = lab_mem();                      printf("\n");

    static char report[2200];
    int len = snprintf(report, sizeof(report), "MiniOS-S3 lab report (uptime %u s, duration %u s)\n", (unsigned)(now_ms() / 1000),
                       (unsigned)((now_ms() - t0) / 1000));
    int pass = 0, fail = 0, info = 0;
    printf("===== SUMMARY =====\n%-10s %-5s %s\n", "LAB", "RESULT", "DETAIL");
    for (int i = 0; i < n; i++) {
        printf("%-10s %-5s %s\n", res[i].name, lab_status_name(res[i].status), res[i].detail);
        if (len < (int)sizeof(report)) {
            len += snprintf(report + len, sizeof(report) - (size_t)len, "%-10s %-5s %s\n", res[i].name,
                            lab_status_name(res[i].status), res[i].detail);
        }
        pass += res[i].status == LAB_PASS;
        fail += res[i].status == LAB_FAIL;
        info += res[i].status == LAB_INFO;
    }
    printf("\n%d PASS, %d FAIL, %d INFO\n", pass, fail, info);
    const char *path = fs_flash_mounted() ? "/flash/lab_report.txt" : "/tmp/lab_report.txt";
    if (fs_write(path, report, (size_t)len < sizeof(report) ? (size_t)len : sizeof(report) - 1, false) == ESP_OK) {
        printf("report saved to %s  (show it with: cat %s)\n", path, path);
    }
}
