/*
 * system_init - the single place that defines WHAT the OS is made of and in WHAT ORDER it starts.
 *
 *   kernel -> events -> settings -> fs -> supervisor -> liveness -> labs -> apps -> shell
 *
 * Add a new service by writing an os_service_t here (declare its dependencies by name).
 */
#include "system_init.h"

#include "esp_log.h"
#include "os_app.h"
#include "os_events.h"
#include "os_fs.h"
#include "os_ipc.h"
#include "os_labs.h"
#include "os_liveness.h"
#include "os_procfs.h"
#include "os_proc.h"
#include "os_safemode.h"
#include "os_service.h"
#include "os_settings.h"
#include "os_shell.h"
#include "os_supervisor.h"

static const char *TAG = "init";

/* Process table, IPC registry and /proc must exist BEFORE any other task is created. */
static esp_err_t kernel_start(void)
{
    ipc_init();
    os_proc_init();
    os_procfs_register_core();
    return ESP_OK;
}

static esp_err_t fs_start(void)     { return fs_init(); }
static esp_err_t labs_start(void)   { return lab_init(); }

static esp_err_t apps_service_start(void)
{
    os_apps_register_builtin();
    if (os_safemode_active()) {
        ESP_LOGW(TAG, "SAFE MODE: daemons are registered but NOT started");
        return ESP_OK;
    }
    os_apps_autostart();
    return ESP_OK;
}

static esp_err_t shell_service_start(void)
{
    int failed = 0;
    for (int i = 0; i < os_service_count(); i++) {
        if (os_service_at(i)->state == OS_SVC_FAILED) {
            failed++;
        }
    }
    if (os_safemode_active()) {
        os_events_publish(OS_EVT_SAFE_MODE, os_safemode_unproven_boots(), 0);
    }
    os_events_publish(OS_EVT_BOOT_COMPLETE, (uint32_t)failed, os_safemode_active() ? 1 : 0);
    return os_shell_start();
}

static os_service_t s_kernel   = { .name = "kernel",     .start = kernel_start, .essential = true };
static os_service_t s_events   = { .name = "events",     .start = os_events_start, .deps = { "kernel" }, .essential = true };
static os_service_t s_settings = { .name = "settings",   .start = os_settings_start, .deps = { "events" }, .essential = true };
static os_service_t s_fs       = { .name = "fs",         .start = fs_start, .deps = { "settings" } };
static os_service_t s_super    = { .name = "supervisor", .start = os_supervisor_start, .health = os_supervisor_health,
                                   .deps = { "events", "settings" }, .essential = true };
static os_service_t s_live     = { .name = "liveness",   .start = os_live_start, .deps = { "events" } };
static os_service_t s_labs     = { .name = "labs",       .start = labs_start, .deps = { "kernel" } };
static os_service_t s_apps     = { .name = "apps",       .start = apps_service_start, .deps = { "events", "settings", "fs", "supervisor" } };
static os_service_t s_shell    = { .name = "shell",      .start = shell_service_start, .deps = { "settings", "fs" } };

int system_init(void)
{
    os_service_register(&s_kernel);
    os_service_register(&s_events);
    os_service_register(&s_settings);
    os_service_register(&s_fs);
    os_service_register(&s_super);
    os_service_register(&s_live);
    os_service_register(&s_labs);
    os_service_register(&s_apps);
    os_service_register(&s_shell);
    return os_service_start_all();
}
