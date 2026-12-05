/*
 * os_procfs - registry behind the /proc directory (like Linux's /proc).
 *
 * Any module can publish a read-only "virtual file" by registering a generator function.
 * The file has no storage: every time someone reads it (`cat /proc/meminfo`) the generator
 * runs and writes fresh text describing the live system. This is exactly how Linux's /proc
 * works, and why `cat /proc/meminfo` always shows current numbers.
 */
#pragma once
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Write text into buf (max cap bytes incl. terminator). Return the number of bytes written. */
typedef size_t (*procfs_gen_t)(char *buf, size_t cap);

#define PROCFS_MAX 24

esp_err_t   procfs_register(const char *name, procfs_gen_t gen, const char *desc);
int         procfs_count(void);
const char *procfs_name(int index);
const char *procfs_desc(int index);
/* Returns bytes written, or -1 if no such /proc entry. */
int         procfs_read(const char *name, char *buf, size_t cap);

/* Registers the /proc files that belong to os_core (version, uptime, meminfo, ...). */
void        os_procfs_register_core(void);

#ifdef __cplusplus
}
#endif
