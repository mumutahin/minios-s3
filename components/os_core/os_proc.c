#include "os_proc.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "os_diag.h"
#include "os_events.h"
#include "os_ipc.h"

static const char *TAG = "proc";

static os_proc_t     s_tab[PROC_MAX];
static SemaphoreHandle_t s_lock;
static int           s_lock_ipc = -1;
static int           s_next_pid = 1;
static portMUX_TYPE  s_mux = portMUX_INITIALIZER_UNLOCKED;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void lock(void)   { ipc_take(s_lock_ipc, UINT32_MAX); }
static void unlock(void) { ipc_give(s_lock_ipc); }

void os_proc_init(void)
{
    if (s_lock) {
        return;
    }
    s_lock = xSemaphoreCreateMutex();
    s_lock_ipc = ipc_register("proc_table", IPC_MUTEX, s_lock);
}

const char *os_signal_name(int sig)
{
    switch (sig) {
    case OS_SIGKILL: return "SIGKILL";
    case OS_SIGTERM: return "SIGTERM";
    case OS_SIGCONT: return "SIGCONT";
    case OS_SIGSTOP: return "SIGSTOP";
    }
    return "?";
}

void os_proc_reap_zombies(void)
{
    for (int i = 0; i < PROC_MAX; i++) {
        if (s_tab[i].state == PROC_ZOMBIE) {
            s_tab[i].state = PROC_FREE;
        }
    }
}

static os_proc_t *alloc_slot(void)
{
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < PROC_MAX; i++) {
            if (s_tab[i].state == PROC_FREE) {
                return &s_tab[i];
            }
        }
        os_proc_reap_zombies();                 /* table full: reclaim finished processes and retry */
    }
    return NULL;
}

/* Every process starts here. It runs the user function, then marks itself finished. */
static void proc_trampoline(void *arg)
{
    os_proc_t *p = (os_proc_t *)arg;
    p->task = xTaskGetCurrentTaskHandle();
    if (p->fn) {
        p->fn(p, p->args);
    }
    p->exit_code = 0;
    os_events_publish(OS_EVT_PROC_STATE, (uint32_t)p->pid, PROC_ZOMBIE);
    portENTER_CRITICAL(&s_mux);
    p->task = NULL;
    p->state = PROC_ZOMBIE;
    portEXIT_CRITICAL(&s_mux);
    vTaskDelete(NULL);
}

int os_proc_spawn(const char *name, os_proc_fn_t fn, const char *args, int prio,
                  uint32_t stack_bytes, int core, bool kernel)
{
    if (!s_lock || !name || !fn) {
        return -1;
    }
    lock();
    os_proc_t *p = alloc_slot();
    if (!p) {
        unlock();
        return -2;                                  /* process table full */
    }
    memset(p, 0, sizeof(*p));
    p->pid = s_next_pid++;
    snprintf(p->name, sizeof(p->name), "%s", name);
    snprintf(p->args, sizeof(p->args), "%s", args ? args : "");
    p->fn = fn;
    p->prio = prio;
    p->core = core;
    p->stack_bytes = stack_bytes;
    p->kernel = kernel;
    p->start_ms = now_ms();
    p->state = PROC_RUNNING;
    int pid = p->pid;
    unlock();

    BaseType_t ok;
    if (core >= 0) {
        ok = xTaskCreatePinnedToCore(proc_trampoline, p->name, stack_bytes, p, prio, &p->task, core);
    } else {
        ok = xTaskCreate(proc_trampoline, p->name, stack_bytes, p, prio, &p->task);
    }
    if (ok != pdPASS) {
        p->state = PROC_FREE;
        ESP_LOGE(TAG, "cannot create task for '%s' (out of memory?)", name);
        return -3;
    }
    os_events_publish(OS_EVT_PROC_STATE, (uint32_t)pid, PROC_RUNNING);
    return pid;
}

os_proc_t *os_proc_adopt_self(const char *name, int prio, uint32_t stack_bytes, int core)
{
    if (!s_lock) {
        return NULL;
    }
    lock();
    os_proc_t *p = alloc_slot();
    if (p) {
        memset(p, 0, sizeof(*p));
        p->pid = s_next_pid++;
        snprintf(p->name, sizeof(p->name), "%s", name);
        p->task = xTaskGetCurrentTaskHandle();
        p->prio = prio;
        p->core = core;
        p->stack_bytes = stack_bytes;
        p->kernel = true;
        p->start_ms = now_ms();
        p->state = PROC_RUNNING;
    }
    unlock();
    return p;
}

os_proc_t *os_proc_by_pid(int pid)
{
    for (int i = 0; i < PROC_MAX; i++) {
        if (s_tab[i].state != PROC_FREE && s_tab[i].pid == pid) {
            return &s_tab[i];
        }
    }
    return NULL;
}

int os_proc_find(const char *name)
{
    for (int i = 0; i < PROC_MAX; i++) {
        if ((s_tab[i].state == PROC_RUNNING || s_tab[i].state == PROC_STOPPED) &&
            strcmp(s_tab[i].name, name) == 0) {
            return s_tab[i].pid;
        }
    }
    return -1;
}

bool os_proc_should_exit(const os_proc_t *self) { return self->term_req; }

bool os_proc_sleep(os_proc_t *self, uint32_t ms)
{
    if (self->term_req) {
        return true;
    }
    /* A notification (sent by SIGTERM) wakes us early; otherwise we sleep the full time. */
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ms));
    return self->term_req;
}

esp_err_t os_proc_signal(int pid, int sig)
{
    os_proc_t *p = os_proc_by_pid(pid);
    if (!p) {
        return ESP_ERR_NOT_FOUND;
    }
    if (p->kernel) {
        return ESP_ERR_NOT_ALLOWED;                 /* like EPERM: you cannot kill the kernel */
    }
    if (p->state == PROC_ZOMBIE) {
        return ESP_ERR_INVALID_STATE;
    }
    switch (sig) {
    case OS_SIGSTOP:
        if (p->task) {
            vTaskSuspend(p->task);
            p->state = PROC_STOPPED;
            os_events_publish(OS_EVT_PROC_STATE, (uint32_t)pid, PROC_STOPPED);
        }
        return ESP_OK;
    case OS_SIGCONT:
        if (p->task && p->state == PROC_STOPPED) {
            vTaskResume(p->task);
            p->state = PROC_RUNNING;
            os_events_publish(OS_EVT_PROC_STATE, (uint32_t)pid, PROC_RUNNING);
        }
        return ESP_OK;
    case OS_SIGTERM:
    case OS_SIGKILL:
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }

    /* TERM and KILL both start by asking politely: the process should clean up and exit. */
    p->term_req = true;
    if (p->state == PROC_STOPPED && p->task) {
        vTaskResume(p->task);
        p->state = PROC_RUNNING;
    }
    if (p->task) {
        xTaskNotifyGive(p->task);
    }
    if (sig == OS_SIGTERM) {
        return ESP_OK;                              /* polite: the process exits on its own time */
    }

    /* KILL: wait a little, then delete the task by force. Forcing is risky because the task
     * cannot release locks or free memory it was holding. That is why TERM comes first. */
    for (int i = 0; i < 30 && p->state != PROC_ZOMBIE; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (p->state != PROC_ZOMBIE) {
        TaskHandle_t t;
        portENTER_CRITICAL(&s_mux);
        t = p->task;
        p->task = NULL;
        p->state = PROC_ZOMBIE;
        p->exit_code = 137;                         /* 128 + 9, the shell convention for SIGKILL */
        portEXIT_CRITICAL(&s_mux);
        if (t) {
            vTaskDelete(t);
        }
        os_events_publish(OS_EVT_PROC_STATE, (uint32_t)pid, PROC_ZOMBIE);
    }
    return ESP_OK;
}

esp_err_t os_proc_renice(int pid, int prio)
{
    os_proc_t *p = os_proc_by_pid(pid);
    if (!p) {
        return ESP_ERR_NOT_FOUND;
    }
    if (p->kernel) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (prio < 1 || prio > OS_NICE_MAX_PRIO) {   /* user processes must stay below the kernel daemons */
        return ESP_ERR_INVALID_ARG;
    }
    if (!p->task || p->state == PROC_ZOMBIE) {
        return ESP_ERR_INVALID_STATE;
    }
    vTaskPrioritySet(p->task, (UBaseType_t)prio);
    p->prio = prio;
    return ESP_OK;
}

int os_proc_restart(int pid)
{
    os_proc_t *p = os_proc_by_pid(pid);
    if (!p || p->kernel) {
        return -1;
    }
    /* Copy what we need BEFORE the slot is reused. */
    char name[PROC_NAME_LEN], args[PROC_ARG_LEN];
    os_proc_fn_t fn = p->fn;
    int prio = p->prio, core = p->core;
    uint32_t stack = p->stack_bytes;
    snprintf(name, sizeof(name), "%s", p->name);
    snprintf(args, sizeof(args), "%s", p->args);

    os_proc_signal(pid, OS_SIGKILL);
    lock();
    p = os_proc_by_pid(pid);
    if (p && p->state == PROC_ZOMBIE) {
        p->state = PROC_FREE;                       /* reap it ourselves */
    }
    unlock();
    return os_proc_spawn(name, fn, args, prio, stack, core, false);
}

int os_proc_count_alive(void)
{
    int n = 0;
    for (int i = 0; i < PROC_MAX; i++) {
        if (s_tab[i].state == PROC_RUNNING || s_tab[i].state == PROC_STOPPED) {
            n++;
        }
    }
    return n;
}

int os_proc_snapshot(os_proc_info_t *out, int max, bool reap_zombies)
{
    int n = 0;
    uint32_t t = now_ms();
    for (int i = 0; i < PROC_MAX && n < max; i++) {
        os_proc_t *p = &s_tab[i];
        if (p->state == PROC_FREE) {
            continue;
        }
        os_proc_info_t *o = &out[n++];
        memset(o, 0, sizeof(*o));
        o->pid = p->pid;
        snprintf(o->name, sizeof(o->name), "%s", p->name);
        snprintf(o->args, sizeof(o->args), "%s", p->args);
        o->prio = p->prio;
        o->core = p->core;
        o->stack_bytes = p->stack_bytes;
        o->progress = p->progress;
        o->age_s = (t - p->start_ms) / 1000;
        o->kernel = p->kernel;
        o->exit_code = p->exit_code;
        TaskHandle_t h = p->task;
        if (p->state == PROC_ZOMBIE || !h) {
            o->state = 'Z';
        } else if (p->state == PROC_STOPPED) {
            o->state = 'T';
            o->prio = (int)uxTaskPriorityGet(h);
            o->stack_free = (uint32_t)uxTaskGetStackHighWaterMark(h);
        } else {
            eTaskState es = eTaskGetState(h);
            o->state = (es == eBlocked || es == eSuspended) ? 'S' : 'R';
            o->prio = (int)uxTaskPriorityGet(h);
            o->stack_free = (uint32_t)uxTaskGetStackHighWaterMark(h);
            o->cpu_pct = os_diag_cpu_pct_for(p->name);
        }
        if (p->state == PROC_ZOMBIE && reap_zombies) {
            p->state = PROC_FREE;
        }
    }
    return n;
}
