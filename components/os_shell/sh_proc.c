/*
 * sh_proc.c - process and scheduler commands: ps, kill, renice, run, top, sched, ipcs, liveness, free.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_app.h"
#include "os_diag.h"
#include "os_events.h"
#include "os_ipc.h"
#include "os_liveness.h"
#include "os_prog.h"
#include "os_proc.h"
#include "os_report.h"
#include "os_safemode.h"
#include "os_service.h"
#include "os_supervisor.h"
#include "sh_internal.h"

#ifndef CONFIG_FREERTOS_NUMBER_OF_CORES
#define CONFIG_FREERTOS_NUMBER_OF_CORES 2
#endif

/* ---------------------------------------------------------------- ps */

static int cmd_ps(int argc, char **argv)
{
    bool user_only = argc > 1 && strcmp(argv[1], "-u") == 0;
    os_proc_info_t *pi = malloc(PROC_MAX * sizeof(os_proc_info_t));
    if (!pi) {
        return 1;
    }
    int n = os_proc_snapshot(pi, PROC_MAX, true);       /* true: finished (zombie) processes are reaped now */
    printf("%4s %-14s %1s %4s %4s %5s %10s %9s %7s %s\n", "PID", "NAME", "S", "PRIO", "CORE", "CPU%", "STACK-FREE",
           "PROGRESS", "AGE", "TYPE");
    for (int i = 0; i < n; i++) {
        if (user_only && pi[i].kernel) {
            continue;
        }
        char core[12];
        if (pi[i].core < 0) snprintf(core, sizeof(core), "any"); else snprintf(core, sizeof(core), "%d", pi[i].core);
        printf("%4d %-14s %c %4d %4s %4d%% %9uB %9u %6us %s", pi[i].pid, pi[i].name, pi[i].state, pi[i].prio, core,
               pi[i].cpu_pct, (unsigned)pi[i].stack_free, (unsigned)pi[i].progress, (unsigned)pi[i].age_s,
               pi[i].kernel ? "kernel" : "user");
        if (pi[i].state == 'Z') {
            printf("  (exited, code %d)", pi[i].exit_code);
        }
        printf("\n");
    }
    printf("S: R=running/ready  S=sleeping (blocked)  T=stopped  Z=finished.  PROGRESS = counter the process increments.\n");
    free(pi);
    return 0;
}

/* ---------------------------------------------------------------- kill, renice, run */

static const char *kill_err(esp_err_t e)
{
    switch (e) {
    case ESP_ERR_NOT_FOUND:    return "No such process";
    case ESP_ERR_NOT_ALLOWED:  return "Operation not permitted (kernel process or priority out of range)";
    case ESP_ERR_INVALID_ARG:  return "Invalid argument";
    case ESP_ERR_INVALID_STATE:return "Process already finished";
    default:                   return esp_err_to_name(e);
    }
}

static int cmd_kill(int argc, char **argv)
{
    int sig = OS_SIGTERM;
    int pidarg = 1;
    if (argc >= 3 && argv[1][0] == '-') {
        const char *s = argv[1] + 1;
        if (!strcmp(s, "9") || !strcasecmp(s, "KILL") || !strcasecmp(s, "SIGKILL")) sig = OS_SIGKILL;
        else if (!strcmp(s, "15") || !strcasecmp(s, "TERM") || !strcasecmp(s, "SIGTERM")) sig = OS_SIGTERM;
        else if (!strcmp(s, "19") || !strcasecmp(s, "STOP") || !strcasecmp(s, "SIGSTOP")) sig = OS_SIGSTOP;
        else if (!strcmp(s, "18") || !strcasecmp(s, "CONT") || !strcasecmp(s, "SIGCONT")) sig = OS_SIGCONT;
        else {
            printf("kill: unknown signal '%s' (use TERM, KILL, STOP, CONT)\n", argv[1]);
            return 1;
        }
        pidarg = 2;
    }
    if (argc <= pidarg) {
        printf("usage: kill [-TERM|-KILL|-STOP|-CONT] <pid>\n");
        return 1;
    }
    int pid = atoi(argv[pidarg]);
    esp_err_t e = os_proc_signal(pid, sig);
    if (e != ESP_OK) {
        printf("kill: (%d): %s\n", pid, kill_err(e));
        return 1;
    }
    printf("sent %s to pid %d\n", os_signal_name(sig), pid);
    return 0;
}

static int cmd_renice(int argc, char **argv)
{
    if (argc != 3) {
        printf("usage: renice <priority 1-%d> <pid>      (HIGHER number = MORE important, the opposite of Linux nice)\n",
               OS_NICE_MAX_PRIO);
        return 1;
    }
    int prio = atoi(argv[1]), pid = atoi(argv[2]);
    esp_err_t e = os_proc_renice(pid, prio);
    if (e != ESP_OK) {
        printf("renice: (%d): %s\n", pid, kill_err(e));
        return 1;
    }
    printf("pid %d now has priority %d\n", pid, prio);
    return 0;
}

static int cmd_run(int argc, char **argv)
{
    if (argc < 2) {
        printf("%-10s %s\n", "PROGRAM", "DESCRIPTION / USAGE");
        for (int i = 0; i < os_prog_count(); i++) {
            const os_prog_t *p = os_prog_at(i);
            printf("%-10s %s\n           %s\n", p->name, p->desc, p->usage);
        }
        return 0;
    }
    char args[48] = "";
    size_t n = 0;
    for (int i = 2; i < argc; i++) {
        n += (size_t)snprintf(args + n, sizeof(args) - n, "%s%s", i > 2 ? " " : "", argv[i]);
    }
    int pid = os_prog_run(argv[1], args, 0);
    if (pid == -100) {
        printf("run: %s: no such program (list them with `run` or `ls /bin`)\n", argv[1]);
        return 1;
    }
    if (pid < 0) {
        printf("run: could not start %s (code %d: process table or memory full)\n", argv[1], pid);
        return 1;
    }
    printf("started '%s' as pid %d   (see it with `ps`, stop it with `kill %d`)\n", argv[1], pid, pid);
    return 0;
}

/* ---------------------------------------------------------------- top */

static void bar(int pct, int width)
{
    int fill = pct * width / 100;
    putchar('[');
    for (int i = 0; i < width; i++) {
        putchar(i < fill ? '#' : '-');
    }
    putchar(']');
}

static int cmp_rows(const void *a, const void *b)
{
    const os_cpu_row_t *x = a, *y = b;
    if (y->cpu_pct != x->cpu_pct) return y->cpu_pct - x->cpu_pct;
    return y->prio - x->prio;
}

#define EL "\x1b[K"

static void top_frame(bool ansi)
{
    const esp_app_desc_t *app = esp_app_get_description();
    char up[40];
    os_diag_uptime_str(up, sizeof(up));
    size_t i_tot = heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t i_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t p_tot = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t p_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    int busy = os_diag_busy_pct();
    const char *el = ansi ? EL : "";

    if (ansi) printf("\x1b[H");
    printf("MiniOS-S3 v%s   up %s   mode: %s   boot: %s%s\n", app->version, up, os_safemode_active() ? "SAFE" : "normal",
           os_supervisor_is_stable() ? "stable" : "proving", el);
    printf("----------------------------------------------------------------------%s\n", el);
    printf("CPU      "); bar(busy, 24); printf(" %3d%% busy (%d cores)%s\n", busy, CONFIG_FREERTOS_NUMBER_OF_CORES, el);
    printf("INT RAM  "); bar(i_tot ? (int)((i_tot - i_free) * 100 / i_tot) : 0, 24);
    printf(" %uK free / %uK   lowest ever %uK%s\n", (unsigned)(i_free / 1024), (unsigned)(i_tot / 1024),
           (unsigned)os_diag_min_free_internal_kb(), el);
    if (p_tot) {
        printf("PSRAM    "); bar((int)((p_tot - p_free) * 100 / p_tot), 24);
        printf(" %uK free / %uK%s\n", (unsigned)(p_free / 1024), (unsigned)(p_tot / 1024), el);
    } else {
        printf("PSRAM    none detected%s\n", el);
    }
    os_events_stats_t es;
    os_events_get_stats(&es);
    printf("EVENTS   published=%u dispatched=%u dropped=%u   IPC objects=%d%s\n", (unsigned)es.published,
           (unsigned)es.dispatched, (unsigned)es.dropped, ipc_count_used(), el);
    printf("----------------------------------------------------------------------%s\n", el);
    printf("%-16s %-6s %4s %4s %5s %10s%s\n", "TASK", "STATE", "PRIO", "CORE", "CPU%", "STACK-FREE", el);
    os_cpu_row_t *rows = malloc(48 * sizeof(os_cpu_row_t));
    if (rows) {
        int n = os_diag_cpu_rows(rows, 48, NULL);
        qsort(rows, (size_t)n, sizeof(os_cpu_row_t), cmp_rows);
        for (int k = 0; k < n && k < 12; k++) {
            char core[12];
            if (rows[k].core < 0) snprintf(core, sizeof(core), "any"); else snprintf(core, sizeof(core), "%d", rows[k].core);
            printf("%-16s %-6s %4d %4s %4d%% %9uB%s\n", rows[k].name, os_diag_task_state_name(rows[k].state), rows[k].prio,
                   core, rows[k].cpu_pct, (unsigned)rows[k].stack_free, el);
        }
        free(rows);
    }
    if (ansi) printf("\x1b[J");
}

static int cmd_top(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 60;
    if (secs < 1) secs = 1;
    if (secs > 3600) secs = 3600;
    if (os_report_enabled()) {                           /* a GUI is attached: it has its own live charts */
        printf("(dashboard connected: showing one snapshot; the live view is in the dashboard window)\n");
        top_frame(false);
        return 0;
    }
    printf("\x1b[2J");
    for (int s = 0; s < secs; s++) {
        top_frame(true);
        printf("[press any key to quit, auto-exit in %ds]%s", secs - s - 1, EL);
        fflush(stdout);
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(STDIN_FILENO, &rf);
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        int r = select(STDIN_FILENO + 1, &rf, NULL, NULL, &tv);
        if (r > 0) {
            (void)getchar();
            break;
        } else if (r < 0) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    printf("\x1b[0m\n");
    return 0;
}

/* ---------------------------------------------------------------- sched, ipcs, liveness, free */

static int cmp_prio(const void *a, const void *b)
{
    const os_cpu_row_t *x = a, *y = b;
    return y->prio - x->prio;
}

static int cmd_sched(int argc, char **argv)
{
    (void)argc; (void)argv;
    printf("Scheduler: PREEMPTIVE, priority based; tasks of EQUAL priority share the CPU by time slices.\n");
    printf("  tick = %d ms (the scheduler runs every tick), cores = %d (SMP: one ready list for both cores)\n",
           1000 / configTICK_RATE_HZ, CONFIG_FREERTOS_NUMBER_OF_CORES);
    printf("  priorities 0 (idle) .. %d (highest). Higher number = runs first.  Kernel daemons 4-6, user processes 1-4.\n",
           configMAX_PRIORITIES - 1);
    printf("\nWhat the scheduler sees right now (highest priority first):\n");
    os_cpu_row_t *rows = malloc(48 * sizeof(os_cpu_row_t));
    if (!rows) {
        return 1;
    }
    int n = os_diag_cpu_rows(rows, 48, NULL);
    qsort(rows, (size_t)n, sizeof(os_cpu_row_t), cmp_prio);
    printf("%4s %-16s %-6s %4s %5s\n", "PRIO", "TASK", "STATE", "CORE", "CPU%");
    for (int i = 0; i < n; i++) {
        char core[12];
        if (rows[i].core < 0) snprintf(core, sizeof(core), "any"); else snprintf(core, sizeof(core), "%d", rows[i].core);
        printf("%4d %-16s %-6s %4s %4d%%\n", rows[i].prio, rows[i].name, os_diag_task_state_name(rows[i].state), core,
               rows[i].cpu_pct);
    }
    printf("(state: run = on a CPU now, ready = could run, block = waiting for time/event/lock, susp = suspended)\n");
    free(rows);
    return 0;
}

static int cmd_ipcs(int argc, char **argv)      { (void)argc; (void)argv; ipc_print_table(); return 0; }
static int cmd_liveness(int argc, char **argv)  { (void)argc; (void)argv; live_print(); return 0; }

static int cmd_free(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct { const char *n; uint32_t caps; } r[] = {
        { "Internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT },
        { "PSRAM",    MALLOC_CAP_SPIRAM },
    };
    printf("%-9s %9s %9s %9s %10s %10s\n", "", "total", "used", "free", "lowest-free", "biggest");
    for (int i = 0; i < 2; i++) {
        size_t t = heap_caps_get_total_size(r[i].caps);
        if (!t) {
            printf("%-9s %9s\n", r[i].n, "(none)");
            continue;
        }
        size_t f = heap_caps_get_free_size(r[i].caps);
        printf("%-9s %8uK %8uK %8uK %9uK %9uK\n", r[i].n, (unsigned)(t / 1024), (unsigned)((t - f) / 1024),
               (unsigned)(f / 1024), (unsigned)(heap_caps_get_minimum_free_size(r[i].caps) / 1024),
               (unsigned)(heap_caps_get_largest_free_block(r[i].caps) / 1024));
    }
    printf("(lowest-free = least free memory ever seen since boot; biggest = largest single block you can still allocate)\n");
    return 0;
}

void sh_register_proc(void)
{
    sh_register("ps", "list processes", "[-u]", cmd_ps,
                MAN("ps [-u]   (-u = user processes only)",
                    "the PROCESS TABLE: each row is a Process Control Block (PID, state, priority, stack, progress)",
                    "run counter   then   ps   (watch PROGRESS grow)"));
    sh_register("kill", "send a signal to a process", "[-TERM|-KILL|-STOP|-CONT] <pid>", cmd_kill,
                MAN("kill [-TERM|-KILL|-STOP|-CONT] <pid>",
                    "signals: TERM asks politely (the process cleans up), KILL forces, STOP suspends, CONT resumes",
                    "run counter ; kill -STOP <pid> ; ps ; kill -CONT <pid> ; kill <pid>"));
    sh_register("renice", "change a process priority", "<prio 1-4> <pid>", cmd_renice,
                MAN("renice <priority 1-4> <pid>",
                    "PRIORITY SCHEDULING: the scheduler always runs the highest-priority ready task (here higher = more important)",
                    "run spinner 60 ; run spinner 60 ; renice 4 <pid1> ; top"));
    sh_register("run", "start a program as a new process", "[program] [args]", cmd_run,
                MAN("run [program] [args...]   (no program = list them)",
                    "creating a process (like fork+exec); programs are compiled in, no loader exists on a microcontroller",
                    "run heartbeat 2   |   run spinner 70   |   run memhog 64"));
    sh_register("top", "live system monitor", "[seconds]", cmd_top,
                MAN("top [seconds]   (press any key to quit)",
                    "runtime monitoring: CPU share per task (measured from FreeRTOS run-time counters), memory, events",
                    "run spinner 80 ; top"));
    sh_register("sched", "scheduler configuration and run queue view", NULL, cmd_sched,
                MAN("sched", "preemptive priority scheduling, time slicing, tick, cores: what FreeRTOS decides for us",
                    "sched"));
    sh_register("ipcs", "list queues, mutexes and semaphores", NULL, cmd_ipcs,
                MAN("ipcs", "IPC = inter-process communication objects: who holds a mutex, how full a queue is, contention counters",
                    "ipcs   (then run `lab race` in a second look and compare)"));
    sh_register("liveness", "software watchdog table", NULL, cmd_liveness,
                MAN("liveness", "heartbeat monitoring: age of the last heartbeat of every watched task, stalls, recoveries",
                    "lab watchdog   or   run beater w1 ; stall w1 ; liveness"));
    sh_register("free", "memory usage (heap)", NULL, cmd_free,
                MAN("free", "heap memory: internal RAM (fast, small) and PSRAM (big, slower)", "free   then   run memhog 64 ; free"));
}
