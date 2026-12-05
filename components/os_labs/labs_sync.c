/*
 * labs_sync.c - labs about SYNCHRONIZATION: race condition, priority inversion, deadlock
 * (dining philosophers) and the bounded buffer.
 *
 * Why synchronization exists: several tasks share data. If two tasks change the same variable
 * "at the same time", updates can be lost (a RACE CONDITION). A MUTEX lets only one task at a time
 * into the critical section; a SEMAPHORE counts available resources / signals events.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "os_ipc.h"
#include "os_proc.h"
#include "labs_common.h"

/* =============================================================== lab race */

#define RACE_SPIN 24            /* widens the read-modify-write window so the race is easy to see */

static struct {
    volatile uint32_t shared;   /* THE shared variable */
    uint32_t          n;
    bool              safe;
    bool              yield;    /* true: hand the CPU to the other task INSIDE the update (single-core demo) */
    SemaphoreHandle_t mtx;
    int               ipc;
    EventGroupHandle_t done;
} R;

static void race_main(os_proc_t *self, const char *args)
{
    int id = atoi(args);
    for (uint32_t i = 0; i < R.n; i++) {
        if (R.safe) {
            ipc_take(R.ipc, UINT32_MAX);                 /* enter the critical section */
        }
        uint32_t t = R.shared;                           /* 1. read   */
        if (R.yield && (i & 3) == 0) {
            taskYIELD();                                 /* the scheduler switches tasks right here (like a timer interrupt would) */
        }
        for (volatile int k = 0; k < RACE_SPIN; k++) {   /* (a little "thinking" time) */
        }
        R.shared = t + 1;                                /* 2. write back t+1: the other task may have changed it meanwhile! */
        if (R.safe) {
            ipc_give(R.ipc);                             /* leave the critical section */
        }
        if ((i & 0x1FF) == 0x1FF) {
            self->progress = i;
            vTaskDelay(1);                               /* let other tasks run now and then */
        }
    }
    self->progress = R.n;
    xEventGroupSetBits(R.done, 1u << id);
}

static bool race_once(uint32_t n, bool safe, bool one_core, uint32_t *actual, uint32_t *contended)
{
    memset(&R, 0, sizeof(R));
    R.n = n;
    R.safe = safe;
    R.yield = one_core;
    R.mtx = xSemaphoreCreateMutex();
    R.done = xEventGroupCreate();
    if (!R.mtx || !R.done) {
        return false;
    }
    R.ipc = ipc_register("race_mutex", IPC_MUTEX, R.mtx);
    int a = lab_spawn("race-A", race_main, "0", 5, 2560, one_core ? 1 : 0);
    int b = lab_spawn("race-B", race_main, "1", 5, 2560, 1);
    bool ok = a > 0 && b > 0 && lab_wait_bits(R.done, 3, 30000);
    *actual = R.shared;
    ipc_obj_t o;
    char st[24];
    *contended = ipc_get(R.ipc, &o, st, sizeof(st)) ? o.ops_b : 0;
    ipc_unregister(R.ipc);
    vEventGroupDelete(R.done);
    vSemaphoreDelete(R.mtx);
    return ok;
}

lab_result_t lab_race(int iterations, const char *mode)
{
    if (!lab_begin()) {
        return lab_finish("race", LAB_INFO, "busy");
    }
    uint32_t n = (uint32_t)(iterations < 1000 ? 1000 : (iterations > 200000 ? 200000 : iterations));
    bool do_unsafe = !mode || strcmp(mode, "safe") != 0;
    bool do_safe = !mode || strcmp(mode, "unsafe") != 0;
    uint32_t expected = 2 * n;
    uint32_t a1u = 0, c1u = 0, a1s = 0, c1s = 0, a2u = 0, c2u = 0, a2s = 0, c2s = 0;
    bool ok = true;

    printf("LAB RACE: two tasks each add 1 to ONE shared counter %u times. Correct final value = 2 x %u = %u\n\n",
           (unsigned)n, (unsigned)n, (unsigned)expected);
    printf("  Case 1 - ONE core: the tasks take turns; a task switch happens in the middle of the update\n");
    if (do_unsafe) {
        ok &= race_once(n, false, true, &a1u, &c1u);
        printf("    without mutex: final = %u   lost updates = %u   %s\n", (unsigned)a1u, (unsigned)(expected - a1u),
               a1u == expected ? "(no race seen)" : "<-- RACE CONDITION");
    }
    if (do_safe) {
        ok &= race_once(n, true, true, &a1s, &c1s);
        printf("    with mutex   : final = %u   lost updates = %u   (the mutex made a task wait %u times)\n", (unsigned)a1s,
               (unsigned)(expected - a1s), (unsigned)c1s);
    }
    printf("\n  Case 2 - TWO cores: both tasks really run at the same time\n");
    if (do_unsafe) {
        ok &= race_once(n, false, false, &a2u, &c2u);
        printf("    without mutex: final = %u   lost updates = %u   %s\n", (unsigned)a2u, (unsigned)(expected - a2u),
               a2u == expected ? "(no race seen this time; on real hardware it usually appears - try more iterations)" : "<-- RACE CONDITION");
    }
    if (do_safe) {
        ok &= race_once(n, true, false, &a2s, &c2s);
        printf("    with mutex   : final = %u   lost updates = %u   (the mutex made a task wait %u times)\n", (unsigned)a2s,
               (unsigned)(expected - a2s), (unsigned)c2s);
    }
    printf("\nWhy: `shared = shared + 1` is THREE steps (read, add, write). If a task switch (case 1) or the other core\n"
           "(case 2) changes the variable between your read and your write, one increment is LOST. The mutex turns\n"
           "the three steps into one indivisible critical section, so nothing is lost. (The mutex is FreeRTOS; the\n"
           "experiment is ours.)\n");
    lab_end();
    if (!ok) {
        return lab_finish("race", LAB_FAIL, "tasks did not finish in time");
    }
    if (do_safe && (a1s != expected || a2s != expected)) {
        return lab_finish("race", LAB_FAIL, "mutex-protected counter wrong: %u and %u instead of %u", (unsigned)a1s,
                          (unsigned)a2s, (unsigned)expected);
    }
    if (do_unsafe && a1u == expected) {
        return lab_finish("race", LAB_FAIL, "no lost update in the forced-interleaving case: race not reproduced");
    }
    if (do_unsafe && do_safe) {
        return lab_finish("race", LAB_PASS, "1 core: lost %u/%u without mutex, 0 with; 2 cores: lost %u without, 0 with",
                          (unsigned)(expected - a1u), (unsigned)expected, (unsigned)(expected - a2u));
    }
    return lab_finish("race", LAB_PASS, "completed (%s)", do_safe ? "safe" : "unsafe");
}

/* =============================================================== lab inversion */

#define INV_SAMPLES 12

static struct {
    bool               use_mutex;
    SemaphoreHandle_t  res;
    EventGroupHandle_t done;
    volatile TaskHandle_t l_task;
    volatile int64_t   h_req_us, h_got_us;
    uint32_t           ipms;
    /* priority of L over time, recorded by a watcher on the OTHER core: only changes are stored */
    int                prio_log[INV_SAMPLES];
    uint32_t           prio_at_ms[INV_SAMPLES];
    int                nlog;
    int                l_max_prio;
} V;

static void inv_low(os_proc_t *self, const char *args)
{
    (void)args;
    V.l_task = xTaskGetCurrentTaskHandle();
    xSemaphoreTake(V.res, portMAX_DELAY);                /* L grabs the shared resource first */
    lab_burn(V.ipms * 300);                              /* ... and needs 300 ms of CPU while holding it */
    xSemaphoreGive(V.res);
    self->progress = 1;
    xEventGroupSetBits(V.done, 1);
}

static void inv_high(os_proc_t *self, const char *args)
{
    (void)args;
    vTaskDelay(5);                                       /* arrives 50 ms later */
    V.h_req_us = esp_timer_get_time();
    xSemaphoreTake(V.res, portMAX_DELAY);                /* H needs the resource L holds: it BLOCKS */
    V.h_got_us = esp_timer_get_time();
    lab_burn(V.ipms * 10);
    xSemaphoreGive(V.res);
    self->progress = 1;
    xEventGroupSetBits(V.done, 2);
}

static void inv_med(os_proc_t *self, const char *args)
{
    (void)args;
    vTaskDelay(10);                                      /* arrives 100 ms in */
    lab_burn(V.ipms * 400);                              /* a long job that does not need the resource */
    self->progress = 1;
    xEventGroupSetBits(V.done, 4);
}

/* Watches the priority of L every 10 ms from core 0 (the three competing tasks run on core 1). */
static void inv_watch(os_proc_t *self, const char *args)
{
    (void)args;
    int64_t t0 = esp_timer_get_time();
    int last = -1;
    while (!(xEventGroupGetBits(V.done) & 1)) {
        TaskHandle_t l = V.l_task;
        if (l) {
            int p = (int)uxTaskPriorityGet(l);
            if (p != last && V.nlog < INV_SAMPLES) {
                V.prio_log[V.nlog] = p;
                V.prio_at_ms[V.nlog] = (uint32_t)((esp_timer_get_time() - t0) / 1000);
                V.nlog++;
                last = p;
            }
            if (p > V.l_max_prio) {
                V.l_max_prio = p;
            }
        }
        vTaskDelay(1);
    }
    self->progress = (uint32_t)V.nlog;
    xEventGroupSetBits(V.done, 8);
}

static bool inv_once(bool use_mutex, uint32_t ipms, uint32_t *h_wait_ms, int *l_max_prio, char *timeline, size_t tl_cap)
{
    memset((void *)&V, 0, sizeof(V));
    V.use_mutex = use_mutex;
    V.ipms = ipms;
    V.done = xEventGroupCreate();
    if (use_mutex) {
        V.res = xSemaphoreCreateMutex();                 /* mutex: HAS priority inheritance */
    } else {
        V.res = xSemaphoreCreateBinary();                /* binary semaphore: NO priority inheritance */
        xSemaphoreGive(V.res);
    }
    int ipc = ipc_register(use_mutex ? "inv_mutex" : "inv_binsem", use_mutex ? IPC_MUTEX : IPC_SEM_BINARY, V.res);
    int w = lab_spawn("inv-watch", inv_watch, "", 12, 2560, 0);
    /* H and M are started first: they immediately go to sleep (their "arrival delay"). L is started
     * last because it starts working at once and, being on the same core, would delay the creation
     * of the others if it went first. */
    int h = lab_spawn("inv-H", inv_high, "", 10, 3072, 1);
    int m = lab_spawn("inv-M", inv_med, "", 8, 3072, 1);
    int l = lab_spawn("inv-L", inv_low, "", 6, 3072, 1);
    bool ok = w > 0 && l > 0 && m > 0 && h > 0 && lab_wait_bits(V.done, 15, 5000);
    *h_wait_ms = (uint32_t)((V.h_got_us - V.h_req_us) / 1000);
    *l_max_prio = V.l_max_prio;
    size_t o = 0;
    timeline[0] = '\0';
    for (int i = 0; i < V.nlog; i++) {
        o += (size_t)snprintf(timeline + o, tl_cap - o, "%s%dms:%d", i ? " -> " : "", (int)V.prio_at_ms[i], V.prio_log[i]);
    }
    ipc_unregister(ipc);
    vEventGroupDelete(V.done);
    vSemaphoreDelete(V.res);
    return ok;
}

lab_result_t lab_inversion(void)
{
    if (!lab_begin()) {
        return lab_finish("inversion", LAB_INFO, "busy");
    }
    uint32_t ipms = lab_calibrate_iters_per_ms();
    uint32_t w_sem = 0, w_mtx = 0;
    int p_sem = 0, p_mtx = 0;
    char tl_sem[120], tl_mtx[120];
    printf("LAB PRIORITY INVERSION: three tasks on ONE core: L (low prio 6), M (medium 8), H (high 10).\n");
    printf("L takes a shared resource and needs 300 ms. H arrives at 50 ms and wants the resource.\n");
    printf("M arrives at 100 ms, needs no resource but 400 ms of CPU. A watcher on the other core records L's priority.\n\n");
    bool ok1 = inv_once(false, ipms, &w_sem, &p_sem, tl_sem, sizeof(tl_sem));
    bool ok2 = inv_once(true, ipms, &w_mtx, &p_mtx, tl_mtx, sizeof(tl_mtx));
    printf("  binary semaphore : H waited %4u ms   L's priority over time: %s\n", (unsigned)w_sem, tl_sem);
    printf("  mutex            : H waited %4u ms   L's priority over time: %s\n", (unsigned)w_mtx, tl_mtx);
    printf("\nWhy: with a plain semaphore M (medium) keeps preempting L (low), so L cannot finish and H (HIGH)\n"
           "is stuck behind M: this is PRIORITY INVERSION (it nearly lost the Mars Pathfinder mission in 1997).\n"
           "A FreeRTOS mutex uses PRIORITY INHERITANCE: while H waits, L temporarily runs at H's priority\n"
           "(see the 10 in the timeline), finishes quickly and releases the resource.\n"
           "(Mechanism = FreeRTOS; the experiment is ours.)\n");
    lab_end();
    if (!ok1 || !ok2) {
        return lab_finish("inversion", LAB_FAIL, "tasks did not finish in time");
    }
    if (w_mtx + 100 < w_sem) {
        return lab_finish("inversion", LAB_PASS, "H waited %u ms with semaphore vs %u ms with mutex (L's priority peaked at %d vs %d)",
                          (unsigned)w_sem, (unsigned)w_mtx, p_sem, p_mtx);
    }
    return lab_finish("inversion", LAB_FAIL, "no inheritance effect measured (sem %u ms, mutex %u ms)", (unsigned)w_sem,
                      (unsigned)w_mtx);
}

/* =============================================================== lab phil */

#define NPHIL 5

static struct {
    volatile bool      run;
    bool               ordered;
    int                fork_ipc[NPHIL];
    SemaphoreHandle_t  fork[NPHIL];
    volatile uint32_t  meals[NPHIL];
    volatile uint32_t  timeouts;
    EventGroupHandle_t done;
} P;

static void phil_main(os_proc_t *self, const char *args)
{
    int id = atoi(args);
    int first = id, second = (id + 1) % NPHIL;           /* left fork, then right fork */
    if (P.ordered && first > second) {                   /* RESOURCE ORDERING: always take the lower-numbered fork first */
        int t = first;
        first = second;
        second = t;
    }
    while (P.run) {
        lab_sleep_ms(lab_rand(10, 20));                  /* think */
        if (!ipc_take(P.fork_ipc[first], 300)) {
            __atomic_fetch_add(&P.timeouts, 1, __ATOMIC_RELAXED);
            continue;
        }
        lab_sleep_ms(15);                                /* reach for the second fork while holding the first */
        if (!ipc_take(P.fork_ipc[second], 300)) {        /* waited 300 ms: everybody is stuck => DEADLOCK detected */
            __atomic_fetch_add(&P.timeouts, 1, __ATOMIC_RELAXED);
            ipc_give(P.fork_ipc[first]);                 /* recovery: put the first fork back and retry */
            continue;
        }
        lab_sleep_ms(20);                                /* eat */
        P.meals[id]++;
        self->progress = P.meals[id];
        ipc_give(P.fork_ipc[second]);
        ipc_give(P.fork_ipc[first]);
    }
    xEventGroupSetBits(P.done, 1u << id);
}

static bool phil_once(bool ordered, int seconds, uint32_t *meals_total, uint32_t *timeouts)
{
    memset((void *)&P, 0, sizeof(P));
    P.ordered = ordered;
    P.done = xEventGroupCreate();
    for (int i = 0; i < NPHIL; i++) {
        char nm[16];
        snprintf(nm, sizeof(nm), "fork%d", i);
        P.fork[i] = xSemaphoreCreateMutex();
        P.fork_ipc[i] = ipc_register(nm, IPC_MUTEX, P.fork[i]);
    }
    P.run = true;
    for (int i = 0; i < NPHIL; i++) {
        char nm[16], ar[4];
        snprintf(nm, sizeof(nm), "phil-%d", i);
        snprintf(ar, sizeof(ar), "%d", i);
        lab_spawn(nm, phil_main, ar, 5, 2560, -1);
    }
    vTaskDelay(pdMS_TO_TICKS((uint32_t)seconds * 1000));
    P.run = false;
    bool ok = lab_wait_bits(P.done, (1u << NPHIL) - 1, 3000);
    *meals_total = 0;
    printf("    meals per philosopher:");
    for (int i = 0; i < NPHIL; i++) {
        printf(" %u", (unsigned)P.meals[i]);
        *meals_total += P.meals[i];
    }
    printf("\n");
    *timeouts = P.timeouts;
    for (int i = 0; i < NPHIL; i++) {
        ipc_unregister(P.fork_ipc[i]);
        vSemaphoreDelete(P.fork[i]);
    }
    vEventGroupDelete(P.done);
    return ok;
}

lab_result_t lab_phil(int seconds)
{
    if (!lab_begin()) {
        return lab_finish("phil", LAB_INFO, "busy");
    }
    if (seconds < 1) seconds = 1;
    if (seconds > 20) seconds = 20;
    uint32_t m_n = 0, t_n = 0, m_o = 0, t_o = 0;
    printf("LAB DINING PHILOSOPHERS: 5 philosophers, 5 forks (mutexes). Each needs BOTH neighbouring forks to eat.\n\n");
    printf("  NAIVE (everyone takes the left fork first), %d s:\n", seconds);
    bool ok1 = phil_once(false, seconds, &m_n, &t_n);
    printf("    total meals %u, deadlock timeouts detected & recovered: %u\n\n", (unsigned)m_n, (unsigned)t_n);
    printf("  ORDERED (always take the lower-numbered fork first), %d s:\n", seconds);
    bool ok2 = phil_once(true, seconds, &m_o, &t_o);
    printf("    total meals %u, deadlock timeouts: %u\n", (unsigned)m_o, (unsigned)t_o);
    printf("\nWhy: if all five grab their left fork at once, each waits for a fork held by the next one: a CIRCULAR\n"
           "WAIT = DEADLOCK. We detect it with a timeout on the second fork and recover by putting the first fork\n"
           "back. The ordered version removes the circular wait, so deadlock is impossible (prevention).\n");
    lab_end();
    if (!ok1 || !ok2) {
        return lab_finish("phil", LAB_FAIL, "philosophers did not stop in time");
    }
    if (t_o == 0 && m_o > 0) {
        return lab_finish("phil", LAB_PASS, "ordered: %u meals, 0 deadlocks; naive: %u meals, %u deadlock timeouts",
                          (unsigned)m_o, (unsigned)m_n, (unsigned)t_n);
    }
    return lab_finish("phil", LAB_FAIL, "ordered version had %u timeouts and %u meals", (unsigned)t_o, (unsigned)m_o);
}

/* =============================================================== lab prodcons */

#define PC_MAX_BUF 16

static struct {
    int                buf[PC_MAX_BUF];
    int                head, tail, size;
    uint32_t           per_task;
    SemaphoreHandle_t  mtx, empty, full;
    int                i_mtx, i_empty, i_full;
    volatile uint32_t  prod_waits, cons_waits, in_cnt, out_cnt, sum_in, sum_out;
    EventGroupHandle_t done;
} Q;

static void producer_main(os_proc_t *self, const char *args)
{
    int id = atoi(args);
    for (uint32_t i = 1; i <= Q.per_task; i++) {
        int value = id * 1000 + (int)i;
        if (!ipc_take(Q.i_empty, 0)) {                   /* buffer full? count it, then BLOCK until a slot frees up */
            __atomic_fetch_add(&Q.prod_waits, 1, __ATOMIC_RELAXED);
            ipc_take(Q.i_empty, UINT32_MAX);
        }
        ipc_take(Q.i_mtx, UINT32_MAX);
        Q.buf[Q.tail] = value;
        Q.tail = (Q.tail + 1) % Q.size;
        ipc_give(Q.i_mtx);
        ipc_give(Q.i_full);                              /* announce: one more item available */
        __atomic_fetch_add(&Q.sum_in, (uint32_t)value, __ATOMIC_RELAXED);
        __atomic_fetch_add(&Q.in_cnt, 1, __ATOMIC_RELAXED);
        self->progress = i;
        if (i % 3 == 0) {
            lab_sleep_ms(10);
        }
    }
    xEventGroupSetBits(Q.done, 1u << id);
}

static void consumer_main(os_proc_t *self, const char *args)
{
    int id = atoi(args);
    for (uint32_t i = 1; i <= Q.per_task; i++) {
        if (!ipc_take(Q.i_full, 0)) {                    /* buffer empty? count it, then BLOCK until an item arrives */
            __atomic_fetch_add(&Q.cons_waits, 1, __ATOMIC_RELAXED);
            ipc_take(Q.i_full, UINT32_MAX);
        }
        ipc_take(Q.i_mtx, UINT32_MAX);
        int value = Q.buf[Q.head];
        Q.head = (Q.head + 1) % Q.size;
        ipc_give(Q.i_mtx);
        ipc_give(Q.i_empty);                             /* announce: one more free slot */
        __atomic_fetch_add(&Q.sum_out, (uint32_t)value, __ATOMIC_RELAXED);
        __atomic_fetch_add(&Q.out_cnt, 1, __ATOMIC_RELAXED);
        self->progress = i;
        lab_sleep_ms(lab_rand(10, 20));                  /* consumers are slower => the buffer fills up */
    }
    xEventGroupSetBits(Q.done, 1u << id);
}

lab_result_t lab_prodcons(int items, int bufsz)
{
    if (!lab_begin()) {
        return lab_finish("prodcons", LAB_INFO, "busy");
    }
    if (items < 5) items = 5;
    if (items > 500) items = 500;
    if (bufsz < 1) bufsz = 1;
    if (bufsz > PC_MAX_BUF) bufsz = PC_MAX_BUF;
    memset((void *)&Q, 0, sizeof(Q));
    Q.size = bufsz;
    Q.per_task = (uint32_t)items;
    Q.mtx = xSemaphoreCreateMutex();
    Q.empty = xSemaphoreCreateCounting((UBaseType_t)bufsz, (UBaseType_t)bufsz);   /* counts FREE slots */
    Q.full = xSemaphoreCreateCounting((UBaseType_t)bufsz, 0);                     /* counts FILLED slots */
    Q.done = xEventGroupCreate();
    Q.i_mtx = ipc_register("pc_mutex", IPC_MUTEX, Q.mtx);
    Q.i_empty = ipc_register("pc_empty", IPC_SEM_COUNTING, Q.empty);
    Q.i_full = ipc_register("pc_full", IPC_SEM_COUNTING, Q.full);

    printf("LAB BOUNDED BUFFER: 2 producers and 2 consumers share a buffer of %d slots; each task handles %d items.\n",
           bufsz, items);
    int64_t t0 = esp_timer_get_time();
    lab_spawn("prod-0", producer_main, "0", 5, 2560, -1);
    lab_spawn("prod-1", producer_main, "1", 5, 2560, -1);
    lab_spawn("cons-2", consumer_main, "2", 5, 2560, -1);
    lab_spawn("cons-3", consumer_main, "3", 5, 2560, -1);
    bool ok = lab_wait_bits(Q.done, 0xF, 30000);
    double secs = (double)(esp_timer_get_time() - t0) / 1e6;
    printf("  produced %u items (sum %u), consumed %u items (sum %u) in %.2f s\n", (unsigned)Q.in_cnt, (unsigned)Q.sum_in,
           (unsigned)Q.out_cnt, (unsigned)Q.sum_out, secs);
    printf("  producers had to wait for a free slot %u times; consumers waited for an item %u times\n",
           (unsigned)Q.prod_waits, (unsigned)Q.cons_waits);
    printf("\nWhy: `empty` counts free slots and `full` counts filled slots. A producer must take `empty` (blocks when\n"
           "the buffer is full), a consumer must take `full` (blocks when it is empty), and a mutex protects the\n"
           "buffer indexes. Nothing is lost or duplicated: produced sum == consumed sum.\n");
    uint32_t in = Q.in_cnt, out = Q.out_cnt, si = Q.sum_in, so = Q.sum_out, pw = Q.prod_waits, cw = Q.cons_waits;
    ipc_unregister(Q.i_mtx);
    ipc_unregister(Q.i_empty);
    ipc_unregister(Q.i_full);
    vSemaphoreDelete(Q.mtx);
    vSemaphoreDelete(Q.empty);
    vSemaphoreDelete(Q.full);
    vEventGroupDelete(Q.done);
    lab_end();
    if (!ok) {
        return lab_finish("prodcons", LAB_FAIL, "timeout: tasks did not finish");
    }
    if (in == out && in == (uint32_t)(2 * items) && si == so) {
        return lab_finish("prodcons", LAB_PASS, "%u items in = out, checksum equal; producers waited %u, consumers waited %u",
                          (unsigned)in, (unsigned)pw, (unsigned)cw);
    }
    return lab_finish("prodcons", LAB_FAIL, "mismatch: in=%u out=%u sum_in=%u sum_out=%u", (unsigned)in, (unsigned)out,
                      (unsigned)si, (unsigned)so);
}
