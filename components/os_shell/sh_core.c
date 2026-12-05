/*
 * sh_core.c - command registration helper, `man`, `status`, `uname`, `hostname`, ...
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_diag.h"
#include "os_evtd.h"
#include "os_fs.h"
#include "os_ipc.h"
#include "os_jobs.h"
#include "os_labs.h"
#include "os_liveness.h"
#include "os_proc.h"
#include "os_safemode.h"
#include "os_service.h"
#include "os_settings.h"
#include "os_supervisor.h"
#include "sh_internal.h"

#define MAN_MAX 90
static struct { const char *name; const char *help; const char *man; esp_console_cmd_func_t fn; } s_man[MAN_MAX];
static int s_man_n;

/* Every command runs through this wrapper. Our commands print their own error messages, so the wrapper
 * always reports success to the console (otherwise it would add a confusing
 * "Command returned non-zero error code" line after every error). */
static int dispatch(void *ctx, int argc, char **argv)
{
    esp_console_cmd_func_t fn = *(esp_console_cmd_func_t *)ctx;
    (void)fn(argc, argv);
    return 0;
}

int sh_cmd_count(void) { return s_man_n; }
const char *sh_cmd_name(int i) { return i >= 0 && i < s_man_n ? s_man[i].name : ""; }

void sh_register(const char *name, const char *help, const char *hint, esp_console_cmd_func_t fn, const char *man)
{
    if (s_man_n >= MAN_MAX) {
        printf("warning: too many commands, '%s' not registered\n", name);
        return;
    }
    s_man[s_man_n].name = name;
    s_man[s_man_n].help = help;
    s_man[s_man_n].man = man;
    s_man[s_man_n].fn = fn;
    esp_console_cmd_t c = { .command = name, .help = help, .hint = hint, .func_w_context = dispatch,
                            .context = &s_man[s_man_n].fn };
    if (esp_console_cmd_register(&c) != ESP_OK) {
        printf("warning: could not register command '%s'\n", name);
        return;
    }
    s_man_n++;
}

void sh_man_print(const char *name)
{
    for (int i = 0; i < s_man_n; i++) {
        if (strcmp(s_man[i].name, name) == 0) {
            printf("NAME     %s - %s\n%s", name, s_man[i].help, s_man[i].man ? s_man[i].man : "");
            return;
        }
    }
    printf("man: no manual entry for '%s' (type 'man' for the list)\n", name);
}

void sh_man_list(void)
{
    printf("Manual pages (type `man <command>`):\n");
    for (int i = 0; i < s_man_n; i++) {
        printf("  %-10s %s\n", s_man[i].name, s_man[i].help);
    }
}

static int cmd_man(int argc, char **argv)
{
    if (argc < 2) {
        sh_man_list();
    } else {
        sh_man_print(argv[1]);
    }
    return 0;
}

static int cmd_uname(int argc, char **argv)
{
    const esp_app_desc_t *a = esp_app_get_description();
    char host[40];
    os_settings_get_str("hostname", host, sizeof(host));
    if (argc > 1 && strcmp(argv[1], "-a") == 0) {
        printf("MiniOS-S3 %s %s FreeRTOS/ESP-IDF-%s xtensa-esp32s3 (2 cores)\n", host, a->version, esp_get_idf_version());
    } else {
        printf("MiniOS-S3\n");
    }
    return 0;
}

static int cmd_hostname(int argc, char **argv)
{
    char host[40];
    if (argc > 1) {
        printf("%s\n", os_settings_set("hostname", argv[1]) == ESP_OK ? "hostname saved (kept after reboot)" : "invalid name (1-31 chars)");
        return 0;
    }
    os_settings_get_str("hostname", host, sizeof(host));
    printf("%s\n", host);
    return 0;
}

static int cmd_whoami(int argc, char **argv)  { (void)argc; (void)argv; printf("root\n"); return 0; }
static int cmd_clear(int argc, char **argv)   { (void)argc; (void)argv; printf("\x1b[2J\x1b[H"); return 0; }

static int cmd_uptime(int argc, char **argv)
{
    (void)argc; (void)argv;
    char b[40];
    os_diag_uptime_str(b, sizeof(b));
    printf("up %s,  load %d%%,  %d processes\n", b, os_diag_busy_pct(), os_proc_count_alive());
    return 0;
}

int sh_cmd_reboot(int argc, char **argv)
{
    (void)argc; (void)argv;
    os_safemode_note_planned_reboot();
    printf("rebooting...\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    return 0;
}

/* status - the one-screen summary the lab requires ("including status"). */
static int cmd_status(int argc, char **argv)
{
    (void)argc; (void)argv;
    const esp_app_desc_t *a = esp_app_get_description();
    char up[40];
    os_diag_uptime_str(up, sizeof(up));
    os_proc_info_t *pi = malloc(PROC_MAX * sizeof(os_proc_info_t));
    int np = pi ? os_proc_snapshot(pi, PROC_MAX, false) : 0;
    int kern = 0, user = 0;
    for (int i = 0; i < np; i++) {
        if (pi[i].state == 'Z') continue;
        if (pi[i].kernel) kern++; else user++;
    }
    free(pi);

    int svc_ok = 0, svc_bad = 0;
    for (int i = 0; i < os_service_count(); i++) {
        os_service_t *s = os_service_at(i);
        if (s->state == OS_SVC_RUNNING) svc_ok++; else svc_bad++;
    }
    int live_n = 0, live_stalled = 0;
    uint32_t stalls = 0, recov = 0;
    for (int i = 0; i < LIVE_MAX; i++) {
        live_info_t li;
        if (live_get(i, &li)) {
            live_n++;
            live_stalled += li.stalled;
            stalls += li.stalls;
            recov += li.recoveries;
        }
    }
    os_events_stats_t es;
    os_events_get_stats(&es);
    job_stats_t js;
    jobs_get_stats(&js);
    size_t ru, rc;
    uint64_t ft, ff;
    fs_usage(&ru, &rc, &ft, &ff);
    uint32_t contended = 0;
    for (int i = 0; i < IPC_MAX; i++) {
        ipc_obj_t o;
        char st[24];
        if (ipc_get(i, &o, st, sizeof(st)) && (o.type == IPC_MUTEX || o.type == IPC_SEM_BINARY || o.type == IPC_SEM_COUNTING)) {
            contended += o.ops_b;
        }
    }

    printf("MiniOS-S3 %s status\n", a->version);
    printf("  uptime       : %s\n", up);
    printf("  mode         : %s, boot %s\n", os_safemode_active() ? "SAFE MODE (core + shell only)" : "normal",
           os_supervisor_is_stable() ? "proven stable" : "still proving itself");
    printf("  last reset   : %s\n", os_reset_reason_name(os_safemode_reset_reason()));
    printf("  CPU load     : %d%% (2 cores, last second)\n", os_diag_busy_pct());
    printf("  internal RAM : %u KB free, lowest ever %u KB\n", (unsigned)os_diag_free_internal_kb(), (unsigned)os_diag_min_free_internal_kb());
    printf("  PSRAM        : %u KB free of %u KB\n", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
           (unsigned)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024));
    printf("  processes    : %d alive (%d kernel, %d user), %d kernel tasks in total\n", kern + user, kern, user,
           (int)uxTaskGetNumberOfTasks());
    printf("  services     : %d running, %d failed\n", svc_ok, svc_bad);
    printf("  IPC objects  : %d, contended lock attempts so far: %u\n", ipc_count_used(), (unsigned)contended);
    printf("  event bus    : %u published, %u dropped\n", (unsigned)es.published, (unsigned)es.dropped);
    printf("  job queue    : %u/%u pending, %u done, %u rejected, worker %s\n", (unsigned)js.pending, (unsigned)js.capacity,
           (unsigned)js.done, (unsigned)js.rejected, js.worker_alive ? "running" : "stopped");
    printf("  watchdog     : %d task(s) watched, %d stalled now, %u stalls detected, %u recovered\n", live_n, live_stalled,
           (unsigned)stalls, (unsigned)recov);
    printf("  warnings     : %u (low heap / low stack)\n", (unsigned)os_supervisor_warning_count());
    printf("  files        : / ramfs %u/%u KB", (unsigned)(ru / 1024), (unsigned)(rc / 1024));
    if (fs_flash_mounted()) {
        printf(", /flash %u/%u KB", (unsigned)((ft - ff) / 1024), (unsigned)(ft / 1024));
    } else {
        printf(", /flash NOT mounted (see `dmesg`)");
    }
    printf("\n  labs         : %s\n", lab_is_running() ? "one is running now" : "idle (try: lab all)");
    return 0;
}

void sh_register_core(void)
{
    sh_register("man", "manual page of a command", "[command]", cmd_man,
                MAN("man [command]", "documentation built into the OS, like Linux man pages",
                    "man ls   |   man lab   |   man"));
    sh_register("status", "one-screen summary of the whole OS", NULL, cmd_status,
                MAN("status", "runtime monitoring: uptime, CPU, memory, processes, services, IPC, watchdog, files",
                    "status"));
    sh_register("uname", "OS name and version", "[-a]", cmd_uname,
                MAN("uname [-a]", "identifies the kernel (FreeRTOS) and the OS built on top of it", "uname -a"));
    sh_register("hostname", "show or set the device name", "[name]", cmd_hostname,
                MAN("hostname [newname]", "a persistent setting stored in NVS flash", "hostname lab-team5"));
    sh_register("whoami", "current user", NULL, cmd_whoami,
                MAN("whoami", "there is only one user (root): this OS has no accounts, like many embedded systems", "whoami"));
    sh_register("clear", "clear the screen", NULL, cmd_clear, MAN("clear", "sends the ANSI clear-screen code", "clear"));
    sh_register("uptime", "time since boot, load, process count", NULL, cmd_uptime,
                MAN("uptime", "how long the system has been running without a reset", "uptime"));
    sh_register("reboot", "restart the chip", NULL, sh_cmd_reboot,
                MAN("reboot", "planned restart; it does NOT count towards crash-loop (safe mode) detection", "reboot"));
}
