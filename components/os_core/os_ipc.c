#include "os_ipc.h"

#include <stdio.h>
#include <string.h>

#include "freertos/task.h"
#include "os_procfs.h"

static ipc_obj_t    s_obj[IPC_MAX];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

#define ATOMIC_INC(x) __atomic_fetch_add(&(x), 1, __ATOMIC_RELAXED)

static TickType_t to_ticks(uint32_t ms)
{
    return ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(ms);
}

const char *ipc_type_name(ipc_type_t t)
{
    switch (t) {
    case IPC_QUEUE:         return "queue";
    case IPC_MUTEX:         return "mutex";
    case IPC_SEM_BINARY:    return "sem-bin";
    case IPC_SEM_COUNTING:  return "sem-cnt";
    case IPC_EVENTGROUP:    return "evgroup";
    }
    return "?";
}

int ipc_register(const char *name, ipc_type_t type, void *handle)
{
    int slot = -1;
    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < IPC_MAX; i++) {
        if (!s_obj[i].used) {
            memset(&s_obj[i], 0, sizeof(s_obj[i]));
            snprintf(s_obj[i].name, sizeof(s_obj[i].name), "%s", name);
            s_obj[i].type = type;
            s_obj[i].handle = handle;
            s_obj[i].used = true;
            slot = i;
            break;
        }
    }
    portEXIT_CRITICAL(&s_mux);
    return slot;
}

void ipc_unregister(int slot)
{
    if (slot < 0 || slot >= IPC_MAX) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    s_obj[slot].used = false;
    portEXIT_CRITICAL(&s_mux);
}

int ipc_count_used(void)
{
    int n = 0;
    for (int i = 0; i < IPC_MAX; i++) {
        if (s_obj[i].used) {
            n++;
        }
    }
    return n;
}

bool ipc_take(int slot, uint32_t timeout_ms)
{
    if (slot < 0 || slot >= IPC_MAX || !s_obj[slot].used) {
        return false;
    }
    SemaphoreHandle_t h = (SemaphoreHandle_t)s_obj[slot].handle;
    /* First try without waiting: if that fails, somebody else holds it => CONTENTION. */
    if (xSemaphoreTake(h, 0) == pdTRUE) {
        ATOMIC_INC(s_obj[slot].ops_a);
        return true;
    }
    ATOMIC_INC(s_obj[slot].ops_b);
    if (xSemaphoreTake(h, to_ticks(timeout_ms)) == pdTRUE) {
        ATOMIC_INC(s_obj[slot].ops_a);
        return true;
    }
    return false;
}

void ipc_give(int slot)
{
    if (slot >= 0 && slot < IPC_MAX && s_obj[slot].used) {
        xSemaphoreGive((SemaphoreHandle_t)s_obj[slot].handle);
    }
}

bool ipc_queue_send(int slot, const void *item, uint32_t timeout_ms)
{
    if (slot < 0 || slot >= IPC_MAX || !s_obj[slot].used) {
        return false;
    }
    if (xQueueSend((QueueHandle_t)s_obj[slot].handle, item, to_ticks(timeout_ms)) == pdTRUE) {
        ATOMIC_INC(s_obj[slot].ops_a);
        return true;
    }
    ATOMIC_INC(s_obj[slot].ops_c);   /* queue was full for the whole timeout */
    return false;
}

bool ipc_queue_recv(int slot, void *item, uint32_t timeout_ms)
{
    if (slot < 0 || slot >= IPC_MAX || !s_obj[slot].used) {
        return false;
    }
    if (xQueueReceive((QueueHandle_t)s_obj[slot].handle, item, to_ticks(timeout_ms)) == pdTRUE) {
        ATOMIC_INC(s_obj[slot].ops_b);
        return true;
    }
    return false;
}

bool ipc_get(int slot, ipc_obj_t *out, char *state, size_t state_len)
{
    if (slot < 0 || slot >= IPC_MAX || !s_obj[slot].used) {
        return false;
    }
    *out = s_obj[slot];
    if (state && state_len) {
        switch (out->type) {
        case IPC_QUEUE: {
            UBaseType_t used  = uxQueueMessagesWaiting((QueueHandle_t)out->handle);
            UBaseType_t space = uxQueueSpacesAvailable((QueueHandle_t)out->handle);
            snprintf(state, state_len, "%u/%u used", (unsigned)used, (unsigned)(used + space));
            break;
        }
        case IPC_MUTEX: {
            TaskHandle_t holder = xSemaphoreGetMutexHolder((SemaphoreHandle_t)out->handle);
            if (holder) {
                snprintf(state, state_len, "held by %s", pcTaskGetName(holder));
            } else {
                snprintf(state, state_len, "free");
            }
            break;
        }
        case IPC_SEM_BINARY:
        case IPC_SEM_COUNTING:
            snprintf(state, state_len, "count=%u", (unsigned)uxSemaphoreGetCount((SemaphoreHandle_t)out->handle));
            break;
        case IPC_EVENTGROUP:
            snprintf(state, state_len, "bits=0x%x", (unsigned)xEventGroupGetBits((EventGroupHandle_t)out->handle));
            break;
        }
    }
    return true;
}

void ipc_print_table(void)
{
    printf("%-3s %-14s %-8s %-16s %10s %10s %10s\n", "ID", "NAME", "TYPE", "STATE", "A", "B", "C");
    printf("    (mutex/sem: A=takes B=contended | queue: A=sent B=received C=send-failed(full))\n");
    for (int i = 0; i < IPC_MAX; i++) {
        ipc_obj_t o;
        char st[24];
        if (ipc_get(i, &o, st, sizeof(st))) {
            printf("%-3d %-14s %-8s %-16s %10u %10u %10u\n", i, o.name, ipc_type_name(o.type), st,
                   (unsigned)o.ops_a, (unsigned)o.ops_b, (unsigned)o.ops_c);
        }
    }
}

void ipc_init(void)
{
    /* nothing to allocate: the table is static. Kept for symmetry with other modules. */
}
