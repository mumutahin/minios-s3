/*
 * sh_labs.c - experiment commands: lab, jobq, jobd, event, stall.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "os_app.h"
#include "os_evtd.h"
#include "os_jobs.h"
#include "os_labs.h"
#include "os_liveness.h"
#include "sh_internal.h"

static void lab_list(void)
{
    printf("%-10s %s\n", "LAB", "WHAT IT SHOWS");
    printf("%-10s %s\n", "race", "data race: lost updates without a mutex, exact result with one      lab race [iterations] [unsafe|safe|both]");
    printf("%-10s %s\n", "sched", "priority scheduling vs equal priority: latency, deadline misses       lab sched [seconds]");
    printf("%-10s %s\n", "inversion", "priority inversion: binary semaphore vs mutex (priority inheritance)  lab inversion");
    printf("%-10s %s\n", "phil", "dining philosophers: deadlock detected & recovered vs prevented      lab phil [seconds]");
    printf("%-10s %s\n", "prodcons", "bounded buffer with counting semaphores                               lab prodcons [items] [buffer]");
    printf("%-10s %s\n", "events", "event-driven (task notification) vs polling: response time           lab events [count]");
    printf("%-10s %s\n", "watchdog", "software watchdog: injected stall detected and recovered              lab watchdog");
    printf("%-10s %s\n", "mem", "heap and stack warning limits                                         lab mem");
    printf("%-10s %s\n", "all", "run everything and save a report (about 40 s)                         lab all");
}

static int cmd_lab(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "list") == 0) {
        lab_list();
        return 0;
    }
    const char *w = argv[1];
    if (!strcmp(w, "race")) {
        lab_race(argc > 2 ? atoi(argv[2]) : 50000, argc > 3 ? argv[3] : "both");
    } else if (!strcmp(w, "sched")) {
        lab_sched(argc > 2 ? atoi(argv[2]) : 4);
    } else if (!strcmp(w, "inversion")) {
        lab_inversion();
    } else if (!strcmp(w, "phil")) {
        lab_phil(argc > 2 ? atoi(argv[2]) : 3);
    } else if (!strcmp(w, "prodcons")) {
        lab_prodcons(argc > 2 ? atoi(argv[2]) : 40, argc > 3 ? atoi(argv[3]) : 4);
    } else if (!strcmp(w, "events")) {
        lab_events(argc > 2 ? atoi(argv[2]) : 40);
    } else if (!strcmp(w, "watchdog")) {
        lab_watchdog();
    } else if (!strcmp(w, "mem")) {
        lab_mem();
    } else if (!strcmp(w, "all")) {
        lab_all();
    } else {
        printf("lab: unknown experiment '%s'\n", w);
        lab_list();
        return 1;
    }
    return 0;
}

static int cmd_jobq(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        jobs_print_status();
        return 0;
    }
    if (strcmp(argv[1], "history") == 0 || strcmp(argv[1], "list") == 0) {
        jobs_print_history();
        return 0;
    }
    if (strcmp(argv[1], "add") == 0 && argc >= 3) {
        job_type_t t;
        if (!jobs_parse_type(argv[2], &t)) {
            printf("jobq: job types are compute, sleep, echo\n");
            return 1;
        }
        uint32_t arg = argc > 3 ? (uint32_t)atoi(argv[3]) : 1000;
        esp_err_t e = jobs_submit(t, arg, argc > 3 ? argv[3] : "");
        printf("%s\n", e == ESP_OK ? "job queued (the worker will run it)"
                                    : "QUEUE FULL: job rejected (backpressure) - start the worker or wait");
        return e == ESP_OK ? 0 : 1;
    }
    if (strcmp(argv[1], "flood") == 0) {
        int n = argc > 2 ? atoi(argv[2]) : 20;
        int ok = 0, rej = 0;
        for (int i = 0; i < n; i++) {                 /* produce as fast as possible, never waiting */
            if (jobs_submit(JOB_COMPUTE, 20000, "") == ESP_OK) ok++; else rej++;
        }
        printf("flood: %d jobs offered -> %d accepted, %d rejected because the %d-slot queue was full\n", n, ok, rej, JOBQ_LEN);
        return 0;
    }
    printf("usage: jobq [status] | history | add <compute|sleep|echo> [arg] | flood [n]\n");
    return 1;
}

static int cmd_jobd(int argc, char **argv)
{
    if (argc >= 2 && (!strcmp(argv[1], "start") || !strcmp(argv[1], "stop"))) {
        esp_err_t e = argv[1][2] == 'a' ? os_app_start("jobd") : os_app_stop("jobd");
        printf("%s\n", e == ESP_OK ? "ok" : esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    }
    jobs_print_status();
    return 0;
}

static int cmd_event(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "fire") == 0) {
        int n = argc > 3 ? atoi(argv[3]) : 1;
        if (n < 1) n = 1;
        if (n > 100) n = 100;
        char which = (char)(argv[2][0] & ~0x20);
        for (int i = 0; i < n; i++) {
            if (evtd_fire(which) != ESP_OK) {
                printf("event: use A, B or C\n");
                return 1;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(60));
        printf("fired event %c x%d\n", which, n);
        evtd_print_stats();
        return 0;
    }
    evtd_print_stats();
    return 0;
}

static int cmd_stall(int argc, char **argv)
{
    if (argc != 2) {
        printf("usage: stall <name>      (name of a watched worker, e.g. one started with `run beater w1`)\n");
        return 1;
    }
    if (!live_inject_stall(argv[1])) {
        printf("stall: no watched task named '%s' (see `liveness`; start one with `run beater %s`)\n", argv[1], argv[1]);
        return 1;
    }
    printf("fault injected: '%s' will stop sending heartbeats. Watch `liveness` for the detection and recovery.\n", argv[1]);
    return 0;
}

void sh_register_labs(void)
{
    sh_register("lab", "run an OS experiment", "<race|sched|inversion|phil|prodcons|events|watchdog|mem|all>", cmd_lab,
                MAN("lab [list] | lab <name> [options]",
                    "each lab demonstrates one OS idea with measurements: race conditions, scheduling, deadlock, ...",
                    "lab list   |   lab race   |   lab all"));
    sh_register("jobq", "job queue (producer side)", "[status|history|add <type> [arg]|flood [n]]", cmd_jobq,
                MAN("jobq [status | history | add <compute|sleep|echo> [arg] | flood [n]]",
                    "PRODUCER/CONSUMER: the shell puts jobs into a bounded queue; the jobd worker takes them out",
                    "jobq add compute 20000 ; jobq history   |   app stop jobd ; jobq flood 20"));
    sh_register("jobd", "job worker daemon (consumer side)", "[start|stop]", cmd_jobd,
                MAN("jobd [start | stop]", "the consumer process: BLOCKED on the queue until a job arrives",
                    "jobd stop ; jobq add compute ; jobq status ; jobd start"));
    sh_register("event", "fire events / show event statistics", "[fire <A|B|C> [n]]", cmd_event,
                MAN("event [fire <A|B|C> [count]]",
                    "EVENT-DRIVEN design: the evtd daemon sleeps on an event group; firing an event wakes it",
                    "event fire A   |   event fire B 5   |   event"));
    sh_register("stall", "simulate a hung task (for the watchdog)", "<name>", cmd_stall,
                MAN("stall <name>", "controlled fault injection: the named worker stops sending heartbeats; the monitor must notice",
                    "run beater w1 ; stall w1 ; liveness"));
}
