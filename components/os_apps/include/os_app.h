/*
 * os_app - the DAEMON (background service) framework.
 *
 * An "app" here is a long-running background process with a lifecycle: init (once) -> start ->
 * stop. Each app runs as an ordinary process (see os_proc.h), so it appears in `ps` and can be
 * stopped with `kill`. The app manager starts the ones marked `autostart` (never in safe mode).
 *
 * Cooperative structure, NOT isolation: an app can still hang or corrupt memory. The software
 * watchdog (os_liveness) and the crash-loop protection (safe mode) are what protect the device.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "os_events.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OS_APP_STOPPED = 0,
    OS_APP_RUNNING,
    OS_APP_FAILED,
} os_app_state_t;

typedef struct os_app {
    const char *name;
    const char *desc;
    esp_err_t (*init)(void);     /* optional, called once at registration */
    esp_err_t (*start)(void);
    esp_err_t (*stop)(void);
    bool      (*running)(void);  /* optional: true while its process is alive */
    bool        autostart;

    esp_err_t      last_err;     /* owned by the manager */
    bool           failed;
} os_app_t;

#define OS_APP_MAX 8

esp_err_t       os_app_register(os_app_t *app);
esp_err_t       os_app_start(const char *name);
esp_err_t       os_app_stop(const char *name);
void            os_apps_autostart(void);       /* skipped by the caller in safe mode */
int             os_app_count(void);
os_app_t       *os_app_at(int index);
os_app_state_t  os_app_current_state(const os_app_t *app);
const char     *os_app_state_name(os_app_state_t s);

/* Built-in daemons (defined in this component). */
extern os_app_t g_app_sysmon;
extern os_app_t g_app_ticker;
extern os_app_t g_app_jobd;
extern os_app_t g_app_evtd;
void os_apps_register_builtin(void);

#ifdef __cplusplus
}
#endif
