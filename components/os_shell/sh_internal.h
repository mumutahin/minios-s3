#pragma once
/* Internal shared declarations for the shell component. */
#include <stdbool.h>
#include <stdio.h>
#include "esp_console.h"

/* Build the text shown by `man <command>`. */
#define MAN(usage, concept, example) \
    "USAGE    " usage "\nCONCEPT  " concept "\nTRY      " example "\n"

void sh_register(const char *name, const char *help, const char *hint, esp_console_cmd_func_t fn, const char *man);
void sh_man_print(const char *name);
void sh_man_list(void);

void sh_register_core(void);     /* man, status, uname, hostname, whoami, clear, uptime, reboot */
void sh_register_diag(void);     /* info, heap, free, tasks, stacks, parts, logs, dmesg, events, svc, app, settings, ota, safemode, pins, memtest, crash, memwatch */
void sh_register_files(void);    /* pwd, cd, ls, cat, echo, touch, mkdir, rm, cp, mv, grep, df, mount */
void sh_register_proc(void);     /* ps, kill, renice, run, top, sched, ipcs, liveness */
void sh_register_labs(void);     /* lab, jobq, jobd, event, stall */
void os_telemetry_register(void);
void sh_register_nano(void);     /* nano  (file editor)  */
void sh_register_htop(void);     /* htop  (live monitor) */
int  sh_cmd_cat(int argc, char **argv);   /* new cat, registered from sh_files.c */
esp_err_t sh_line_start(const char *prompt);
int  sh_cmd_count(void);
const char *sh_cmd_name(int i);

int  sh_cmd_reboot(int argc, char **argv);
