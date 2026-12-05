/*
 * os_prog - the PROGRAM TABLE: things the `run` command can start (like executables in /bin).
 * A program is just a function compiled into the firmware (this is a microcontroller: there is
 * no loader and no MMU), but starting one creates a real process (PID, `ps`, `kill`, `renice`).
 */
#pragma once
#include <stdint.h>
#include "os_proc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char  *name;
    const char  *desc;
    const char  *usage;
    os_proc_fn_t fn;
    int          prio;
    uint32_t     stack;
    int          core;   /* -1 = any */
} os_prog_t;

void             os_prog_init(void);                     /* publishes /bin */
int              os_prog_count(void);
const os_prog_t *os_prog_at(int index);
const os_prog_t *os_prog_find(const char *name);
/* Returns the PID, or a negative number. stack_override = 0 uses the program's default. */
int              os_prog_run(const char *name, const char *args, uint32_t stack_override);

#ifdef __cplusplus
}
#endif
