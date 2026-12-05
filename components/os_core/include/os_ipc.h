/*
 * os_ipc - registry of IPC (inter-process communication) objects: queues, mutexes, semaphores.
 *
 * FreeRTOS gives us the objects themselves (xQueueCreate, xSemaphoreCreateMutex, ...). It does
 * NOT keep a list of them or count how they are used. This module adds that (our own code):
 *   - every object gets a human-readable name and shows up in the `ipcs` command, /proc/ipc
 *     and the dashboard (like Linux's `ipcs`, or RT-Thread's list_mutex / list_sem);
 *   - the instrumented helpers below count how often a mutex was CONTENDED (someone had to
 *     wait because another task held it) and how often a queue was FULL.
 *
 * Use ipc_register() once after creating the object, then use the ipc_* helpers (or the plain
 * FreeRTOS calls if you do not care about the counters).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IPC_QUEUE = 0,
    IPC_MUTEX,
    IPC_SEM_BINARY,
    IPC_SEM_COUNTING,
    IPC_EVENTGROUP,
} ipc_type_t;

#define IPC_MAX 40

typedef struct {
    bool       used;
    char       name[16];
    ipc_type_t type;
    void      *handle;
    uint32_t   ops_a;   /* mutex/semaphore: successful takes   | queue: items sent     */
    uint32_t   ops_b;   /* mutex/semaphore: contended takes    | queue: items received */
    uint32_t   ops_c;   /*                                     | queue: send failures (queue FULL) */
} ipc_obj_t;

int         ipc_register(const char *name, ipc_type_t type, void *handle);  /* returns slot or -1 */
void        ipc_unregister(int slot);
int         ipc_count_used(void);

/* Instrumented operations (timeout in milliseconds; UINT32_MAX = wait forever). */
bool        ipc_take(int slot, uint32_t timeout_ms);
void        ipc_give(int slot);
bool        ipc_queue_send(int slot, const void *item, uint32_t timeout_ms);
bool        ipc_queue_recv(int slot, void *item, uint32_t timeout_ms);

/* Read-only view for ipcs / dashboard. `state` receives a short text like "free" or "held by jobd". */
bool        ipc_get(int slot, ipc_obj_t *out, char *state, size_t state_len);
const char *ipc_type_name(ipc_type_t t);
void        ipc_print_table(void);

void        ipc_init(void);

#ifdef __cplusplus
}
#endif
