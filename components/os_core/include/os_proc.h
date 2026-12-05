/*
 * os_proc - the PROCESS TABLE (our own code, built on top of FreeRTOS tasks).
 *
 * FreeRTOS only knows "tasks". A real OS like Linux also has "processes" with an ID (PID), a
 * name, a state, a parent, an exit code, and commands like `ps`, `kill` and `nice` to manage
 * them. This module adds that layer:
 *
 *      FreeRTOS task  +  PID  +  name/args  +  state  +  progress counter  +  signals
 *      = our "process"  (struct os_proc, one row of the process table)
 *
 *   os_proc_spawn()   create a process (starts a FreeRTOS task underneath)     ~ fork/exec
 *   os_proc_signal()  send TERM / KILL / STOP / CONT                           ~ kill(2)
 *   os_proc_renice()  change priority                                          ~ renice
 *   os_proc_sleep()   interruptible sleep: wakes early when TERM arrives
 *
 * Important honesty note: all processes share ONE address space (the ESP32-S3 has no MMU), so
 * these are really threads with process-like bookkeeping. Memory is not protected between them.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PROC_MAX       24
#define PROC_NAME_LEN  16
#define PROC_ARG_LEN   48
#define OS_NICE_MAX_PRIO 4   /* `renice` accepts 1..4: kernel daemons run at 4..6 and must never be starved */

typedef enum {
    PROC_FREE = 0,
    PROC_RUNNING,    /* running, ready or sleeping (FreeRTOS decides which) */
    PROC_STOPPED,    /* suspended by SIGSTOP */
    PROC_ZOMBIE,     /* finished; waiting to be reaped by `ps` */
} os_proc_state_t;

typedef enum {
    OS_SIGKILL = 9,
    OS_SIGTERM = 15,
    OS_SIGCONT = 18,
    OS_SIGSTOP = 19,
} os_signal_t;

typedef struct os_proc os_proc_t;
typedef void (*os_proc_fn_t)(os_proc_t *self, const char *args);

struct os_proc {
    int             pid;
    char            name[PROC_NAME_LEN];
    char            args[PROC_ARG_LEN];
    os_proc_state_t state;
    os_proc_fn_t    fn;
    TaskHandle_t    task;
    int             prio;
    int             core;            /* -1 = any core */
    uint32_t        stack_bytes;
    bool            kernel;          /* kernel/system process: cannot be signalled */
    volatile bool   term_req;        /* set by SIGTERM; the process must exit when it sees it */
    volatile uint32_t progress;      /* the process increments this => visible, independent progress */
    uint32_t        start_ms;
    int             exit_code;
};

typedef struct {
    int      pid;
    char     name[PROC_NAME_LEN];
    char     args[PROC_ARG_LEN];
    char     state;        /* R running/ready, S sleeping, T stopped, Z zombie */
    int      prio;
    int      core;
    uint32_t stack_bytes;
    uint32_t stack_free;
    uint32_t progress;
    uint32_t age_s;
    int      cpu_pct;
    bool     kernel;
    int      exit_code;
} os_proc_info_t;

void        os_proc_init(void);

/* Returns the new PID (>0) or a negative value on failure. */
int         os_proc_spawn(const char *name, os_proc_fn_t fn, const char *args, int prio,
                          uint32_t stack_bytes, int core, bool kernel);
/* Registers an ALREADY running kernel task (events, supervisor...) so it shows up in `ps`. */
os_proc_t  *os_proc_adopt_self(const char *name, int prio, uint32_t stack_bytes, int core);

esp_err_t   os_proc_signal(int pid, int sig);
esp_err_t   os_proc_renice(int pid, int prio);
int         os_proc_restart(int pid);          /* kill + start again; returns the new PID */

os_proc_t  *os_proc_by_pid(int pid);
int         os_proc_find(const char *name);    /* first live PID with that name, or -1 */

bool        os_proc_sleep(os_proc_t *self, uint32_t ms);   /* true => "you were asked to exit" */
bool        os_proc_should_exit(const os_proc_t *self);

int         os_proc_snapshot(os_proc_info_t *out, int max, bool reap_zombies);
int         os_proc_count_alive(void);
void        os_proc_reap_zombies(void);        /* free the slots of finished processes */
const char *os_signal_name(int sig);

#ifdef __cplusplus
}
#endif
