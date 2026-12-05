/*
 * os_service - service manager.
 *
 * A service is a long-lived OS component (event bus, settings, supervisor, shell...).
 * Services are started in REGISTRATION ORDER; each one may declare dependencies by name and is
 * refused (state FAILED) if a dependency is not RUNNING. `essential` services count against
 * system health and delay the "stable boot" verdict.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OS_SVC_STOPPED = 0,
    OS_SVC_STARTING,
    OS_SVC_RUNNING,
    OS_SVC_FAILED,
} os_svc_state_t;

typedef struct os_service {
    const char *name;
    esp_err_t (*start)(void);
    esp_err_t (*stop)(void);    /* optional */
    esp_err_t (*health)(void);  /* optional: ESP_OK = healthy */
    const char *deps[4];        /* NULL-terminated list of service names */
    bool        essential;

    /* --- runtime state, owned by the manager --- */
    os_svc_state_t state;
    esp_err_t      last_err;
    uint32_t       start_ms;    /* how long start() took */
    uint32_t       started_at_ms;
    uint32_t       health_fails;
} os_service_t;

#define OS_SERVICE_MAX 16

esp_err_t     os_service_register(os_service_t *svc);
int           os_service_start_all(void);                /* returns number of FAILED services */
esp_err_t     os_service_stop(const char *name);
os_service_t *os_service_find(const char *name);
int           os_service_count(void);
os_service_t *os_service_at(int index);
int           os_service_index(const os_service_t *svc);
/* Run health() of every RUNNING service; returns how many ESSENTIAL services are unhealthy now. */
int           os_service_health_pass(void);
const char   *os_svc_state_name(os_svc_state_t s);

#ifdef __cplusplus
}
#endif
