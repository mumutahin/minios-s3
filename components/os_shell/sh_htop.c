/*
 * sh_htop.c - `htop`: a live, full-screen system monitor in the style of htop.
 *
 *   htop            refresh every second            htop -d 5      refresh every 0.5 s (-d is in tenths of a second)
 *   htop -n 3       show 3 refreshes, then exit
 *
 * Header : one bar per CPU core, an "Avg" bar split into kernel (red) / user (green) / system (cyan) work,
 *          internal RAM, PSRAM, the RAM file system and the flash file system, plus tasks, uptime, mode,
 *          event-bus, job-queue and watchdog numbers and a 60-second CPU graph.
 * Screens: 1 Main (OS processes)   2 Tasks (every FreeRTOS task)   3 IPC (queues, mutexes, semaphores)
 *          4 Memory (heap + file systems)   5 Watchdog (liveness monitor, job queue, event daemon, event bus)
 * Keys   : Tab / Shift+Tab / 1-5 change screen    arrows, PgUp/PgDn, Home/End select / scroll
 *          F9 or k  send a signal (TERM, KILL, STOP, CONT)      F7 or ]  raise priority    F8 or [  lower priority
 *          F3 or /  search by name    F4 or \  filter by name    F6 or > and <  change sort column    I  invert sort
 *          P M N T  sort by CPU / stack use / name / age         K  hide kernel processes    d  change refresh delay
 *          F5 or Z  pause / resume    F1 or h  help             F10 or q  quit
 *
 * OS concepts: all numbers come from the same kernel tables `ps`, `ipcs` and `top` read (process table, FreeRTOS
 * run-time statistics, IPC registry, liveness monitor); htop only reads them, it never changes anything except when
 * you press a key to send a signal or change a priority.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "os_diag.h"
#include "os_events.h"
#include "os_evtd.h"
#include "os_fs.h"
#include "os_ipc.h"
#include "os_jobs.h"
#include "os_labs.h"
#include "os_liveness.h"
#include "os_proc.h"
#include "os_safemode.h"
#include "os_supervisor.h"
#include "sh_internal.h"
#include "sh_term.h"

#define NTAB      5
#define HIST_MAX  160
#define C_RED     "\x1b[31m"
#define C_GREEN   "\x1b[32m"
#define C_YELLOW  "\x1b[33m"
#define C_CYAN    "\x1b[36m"
#define C_BOLD    "\x1b[1m"
#define C_RESET   "\x1b[0m"
#define C_HEAD    "\x1b[30;42m"        /* table header: black on green        */
#define C_SORT    "\x1b[30;46m"        /* sorted column / selected row: black on cyan */

typedef struct { char name[16], type[12], state[24]; uint32_t a, b, c; } ipc_row_t;

typedef struct {
    os_proc_info_t   pi[PROC_MAX];
    int              np;
    os_cpu_row_t     rows[48];
    int              nrows, busy;
    int              core_busy[2], ncores;
    int              kern_pct, user_pct, sys_pct, runnable;
    uint32_t         i_free, i_tot, i_min, i_big, p_free, p_tot;      /* KB */
    size_t           ru, rc;
    uint64_t         ft, ff;
    ipc_row_t        ipc[IPC_MAX];
    int              nipc;
    live_info_t      live[LIVE_MAX];
    int              nlive;
    job_stats_t      js;
    evtd_stats_t     es;
    os_events_stats_t bus;
    uint32_t         up_s, warn;
    bool             safe, stable, lab;
} snap_t;

enum { SORT_CPU, SORT_STK, SORT_PID, SORT_AGE, SORT_NAME, SORT_N };

typedef struct {
    snap_t *s;
    int     tab, sort, delay_ms, sel_pid, scroll, tscroll;
    bool    inv, hide_kernel, paused;
    char    filter[24], msg[110];
    uint8_t hist[HIST_MAX];
    int     hn, rows, cols;
    int     vis[PROC_MAX], nvis;
    term_screen_t *scr;
} ht_t;

static int g_sort, g_inv;

/* ------------------------------------------------------------------ taking a snapshot of the system */

static bool is_idle(const char *n) { return strncmp(n, "IDLE", 4) == 0; }

static void take(snap_t *s)
{
    s->np = os_proc_snapshot(s->pi, PROC_MAX, false);
    s->nrows = os_diag_cpu_rows(s->rows, 48, &s->busy);
    s->ncores = 0;
    int idle[2] = { -1, -1 };
    s->kern_pct = s->user_pct = s->sys_pct = s->runnable = 0;
    for (int i = 0; i < s->nrows; i++) {
        const os_cpu_row_t *r = &s->rows[i];
        if (r->state == 0 || r->state == 1) {
            s->runnable++;
        }
        if (is_idle(r->name)) {
            int c = r->name[4] == '1' ? 1 : 0;
            idle[c] = r->cpu_pct;
            s->ncores = s->ncores < c + 1 ? c + 1 : s->ncores;
            continue;
        }
        int *bucket = &s->sys_pct;
        for (int k = 0; k < s->np; k++) {
            if (strcmp(s->pi[k].name, r->name) == 0) {
                bucket = s->pi[k].kernel ? &s->kern_pct : &s->user_pct;
                break;
            }
        }
        *bucket += r->cpu_pct;
    }
    if (s->ncores == 0) s->ncores = 1;
    for (int c = 0; c < 2; c++) {                        /* one core's idle task can use at most 100/cores % of the chip */
        s->core_busy[c] = idle[c] < 0 ? -1 : 100 - idle[c] * s->ncores;
        if (s->core_busy[c] < -1) s->core_busy[c] = 0;
        if (idle[c] >= 0 && s->core_busy[c] < 0) s->core_busy[c] = 0;
    }
    uint32_t ic = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    s->i_free = (uint32_t)(heap_caps_get_free_size(ic) / 1024);
    s->i_tot = (uint32_t)(heap_caps_get_total_size(ic) / 1024);
    s->i_min = (uint32_t)(heap_caps_get_minimum_free_size(ic) / 1024);
    s->i_big = (uint32_t)(heap_caps_get_largest_free_block(ic) / 1024);
    s->p_free = (uint32_t)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
    s->p_tot = (uint32_t)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024);
    fs_usage(&s->ru, &s->rc, &s->ft, &s->ff);
    s->nipc = 0;
    for (int i = 0; i < IPC_MAX; i++) {
        ipc_obj_t o;
        char st[24];
        if (ipc_get(i, &o, st, sizeof(st))) {
            ipc_row_t *r = &s->ipc[s->nipc++];
            snprintf(r->name, sizeof(r->name), "%s", o.name);
            snprintf(r->type, sizeof(r->type), "%s", ipc_type_name(o.type));
            snprintf(r->state, sizeof(r->state), "%s", st);
            r->a = o.ops_a; r->b = o.ops_b; r->c = o.ops_c;
        }
    }
    s->nlive = 0;
    for (int i = 0; i < LIVE_MAX; i++) {
        if (live_get(i, &s->live[s->nlive])) {
            s->nlive++;
        }
    }
    jobs_get_stats(&s->js);
    evtd_get_stats(&s->es);
    os_events_get_stats(&s->bus);
    s->up_s = os_diag_uptime_s();
    s->warn = os_supervisor_warning_count();
    s->safe = os_safemode_active();
    s->stable = os_supervisor_is_stable();
    s->lab = lab_is_running();
}

/* ------------------------------------------------------------------ small helpers */

static void say(ht_t *h, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(ht_t *h, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(h->msg, sizeof(h->msg), fmt, ap);
    va_end(ap);
}

static void fmt_k(char *b, size_t n, uint32_t kb)
{
    if (kb >= 10240) snprintf(b, n, "%u.%uM", (unsigned)(kb / 1024), (unsigned)(kb % 1024 * 10 / 1024));
    else snprintf(b, n, "%uK", (unsigned)kb);
}

static void fmt_age(char *b, size_t n, uint32_t s)
{
    if (s >= 3600) snprintf(b, n, "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
    else snprintf(b, n, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

static bool has_ci(const char *hay, const char *nd)
{
    size_t nl = strlen(nd);
    if (!nl) return true;
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i]) {
            char a = p[i], b = nd[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) break;
            i++;
        }
        if (i == nl) return true;
    }
    return false;
}

static int stk_pct(const os_proc_info_t *p)
{
    if (!p->stack_bytes) return 0;
    uint32_t used = p->stack_bytes > p->stack_free ? p->stack_bytes - p->stack_free : 0;
    return (int)(used * 100 / p->stack_bytes);
}

static int cmp_proc(const void *x, const void *y)
{
    const os_proc_info_t *p = *(const os_proc_info_t *const *)x, *q = *(const os_proc_info_t *const *)y;
    int r = 0;
    switch (g_sort) {
    case SORT_CPU:  r = q->cpu_pct - p->cpu_pct; break;
    case SORT_STK:  r = stk_pct(q) - stk_pct(p); break;
    case SORT_PID:  r = p->pid - q->pid; break;
    case SORT_AGE:  r = (int)q->age_s - (int)p->age_s; break;
    default:        r = strcmp(p->name, q->name); break;
    }
    if (r == 0) r = p->pid - q->pid;
    return g_inv ? -r : r;
}

static const os_proc_info_t *vis_proc(const ht_t *h, int i) { return &h->s->pi[h->vis[i]]; }

/* Build the list of rows the Main screen shows: filtered and sorted. The selection follows the PID. */
static void build_vis(ht_t *h)
{
    const os_proc_info_t *tmp[PROC_MAX];
    int n = 0;
    for (int i = 0; i < h->s->np; i++) {
        const os_proc_info_t *p = &h->s->pi[i];
        if ((h->hide_kernel && p->kernel) || (h->filter[0] && !has_ci(p->name, h->filter))) {
            continue;
        }
        tmp[n++] = p;
    }
    g_sort = h->sort;
    g_inv = h->inv;
    qsort(tmp, (size_t)n, sizeof(tmp[0]), cmp_proc);
    for (int i = 0; i < n; i++) {
        h->vis[i] = (int)(tmp[i] - h->s->pi);
    }
    h->nvis = n;
}

static int sel_index(const ht_t *h)
{
    for (int i = 0; i < h->nvis; i++) {
        if (vis_proc(h, i)->pid == h->sel_pid) return i;
    }
    return -1;
}

static void select_index(ht_t *h, int i)
{
    if (h->nvis == 0) { h->sel_pid = -1; return; }
    if (i < 0) i = 0;
    if (i >= h->nvis) i = h->nvis - 1;
    h->sel_pid = vis_proc(h, i)->pid;
}

/* ------------------------------------------------------------------ drawing: bars and header */

typedef struct { int pct; const char *color; } seg_t;

static void bar(lb_t *lb, const char *label, int width, const seg_t *sg, int nsg, const char *text)
{
    int inner = width - (int)strlen(label) - 2;
    if (inner < 4 || inner > 160) {
        return;
    }
    char ch[170];
    const char *cl[170];
    for (int i = 0; i < inner; i++) { ch[i] = ' '; cl[i] = NULL; }
    int cum = 0, start = 0;
    for (int k = 0; k < nsg; k++) {
        cum += sg[k].pct < 0 ? 0 : sg[k].pct;
        int end = (cum * inner + 50) / 100;
        if (end > inner) end = inner;
        for (int i = start; i < end; i++) { ch[i] = '|'; cl[i] = sg[k].color; }
        if (end > start) start = end;
    }
    int tl = (int)strlen(text);
    for (int i = 0; tl < inner && i < tl; i++) {
        ch[inner - tl + i] = text[i];
        cl[inner - tl + i] = C_BOLD;
    }
    lb_attr(lb, C_CYAN C_BOLD);
    lb_puts(lb, label);
    lb_attr(lb, C_RESET C_BOLD);
    lb_putn(lb, "[", 1);
    const char *cur = NULL;
    lb_attr(lb, C_RESET);
    for (int i = 0; i < inner; i++) {
        if (cl[i] != cur) {
            lb_attr(lb, C_RESET);
            if (cl[i]) lb_attr(lb, cl[i]);
            cur = cl[i];
        }
        lb_putn(lb, &ch[i], 1);
    }
    lb_attr(lb, C_RESET C_BOLD);
    lb_putn(lb, "]", 1);
    lb_attr(lb, C_RESET);
}

static int pct_of(uint32_t used, uint32_t total) { return total ? (int)((uint64_t)used * 100 / total) : 0; }

static void left_item(ht_t *h, lb_t *lb, int idx, int w)
{
    const snap_t *s = h->s;
    char t[40], a[12], b[12];
    seg_t sg[3];
    switch (idx) {
    case 0: case 1: {
        int c = idx;
        if (s->ncores < 2 && c == 1) return;
        int v = s->core_busy[c] < 0 ? s->busy : s->core_busy[c];
        snprintf(t, sizeof(t), "%d%%", v);
        sg[0] = (seg_t){ v, v > 90 ? C_RED : C_GREEN };
        bar(lb, c ? "  1" : (s->ncores < 2 ? "CPU" : "  0"), w, sg, 1, t);
        break;
    }
    case 2:
        snprintf(t, sizeof(t), "%d%%", s->busy);
        sg[0] = (seg_t){ s->kern_pct, C_RED };
        sg[1] = (seg_t){ s->user_pct, C_GREEN };
        sg[2] = (seg_t){ s->sys_pct, C_CYAN };
        bar(lb, "Avg", w, sg, 3, t);
        break;
    case 3:
        fmt_k(a, sizeof(a), s->i_tot - s->i_free); fmt_k(b, sizeof(b), s->i_tot);
        snprintf(t, sizeof(t), "%s/%s", a, b);
        sg[0] = (seg_t){ pct_of(s->i_tot - s->i_free, s->i_tot), C_GREEN };
        bar(lb, "Mem", w, sg, 1, t);
        break;
    case 4:
        if (!s->p_tot) { snprintf(t, sizeof(t), "none"); sg[0] = (seg_t){ 0, C_GREEN }; }
        else {
            fmt_k(a, sizeof(a), s->p_tot - s->p_free); fmt_k(b, sizeof(b), s->p_tot);
            snprintf(t, sizeof(t), "%s/%s", a, b);
            sg[0] = (seg_t){ pct_of(s->p_tot - s->p_free, s->p_tot), C_GREEN };
        }
        bar(lb, "Psm", w, sg, 1, t);
        break;
    case 5:
        fmt_k(a, sizeof(a), (uint32_t)(s->ru / 1024)); fmt_k(b, sizeof(b), (uint32_t)(s->rc / 1024));
        snprintf(t, sizeof(t), "%s/%s", a, b);
        sg[0] = (seg_t){ pct_of((uint32_t)(s->ru / 1024), (uint32_t)(s->rc / 1024)), C_YELLOW };
        bar(lb, "Rfs", w, sg, 1, t);
        break;
    default:
        if (!s->ft) { snprintf(t, sizeof(t), "not mounted"); sg[0] = (seg_t){ 0, C_YELLOW }; }
        else {
            uint32_t tot = (uint32_t)(s->ft / 1024), used = (uint32_t)((s->ft - s->ff) / 1024);
            fmt_k(a, sizeof(a), used); fmt_k(b, sizeof(b), tot);
            snprintf(t, sizeof(t), "%s/%s", a, b);
            sg[0] = (seg_t){ pct_of(used, tot), C_YELLOW };
        }
        bar(lb, "Fls", w, sg, 1, t);
        break;
    }
}

static int avg_busy(const ht_t *h, int seconds)
{
    int n = seconds * 1000 / h->delay_ms;
    if (n < 1) n = 1;
    if (n > h->hn) n = h->hn;
    if (n == 0) return 0;
    int sum = 0;
    for (int i = h->hn - n; i < h->hn; i++) sum += h->hist[i];
    return sum / n;
}

static void right_item(ht_t *h, lb_t *lb, int idx, int w)
{
    const snap_t *s = h->s;
    char up[16];
    int kern = 0, running = 0;
    for (int i = 0; i < s->np; i++) kern += s->pi[i].kernel ? 1 : 0;
    switch (idx) {
    case 0:
        running = s->runnable;
        lb_attr(lb, C_BOLD); lb_puts(lb, "Tasks: "); lb_attr(lb, C_RESET);
        lb_printf(lb, "%d, %d procs (%d kernel); %d runnable", s->nrows, s->np, kern, running);
        break;
    case 1:
        fmt_age(up, sizeof(up), s->up_s);
        lb_attr(lb, C_BOLD); lb_puts(lb, "Uptime: "); lb_attr(lb, C_RESET);
        lb_printf(lb, "%s   ", up);
        lb_attr(lb, C_BOLD); lb_puts(lb, "Mode: "); lb_attr(lb, C_RESET);
        if (s->safe) { lb_attr(lb, C_RED); lb_puts(lb, "SAFE"); lb_attr(lb, C_RESET); } else lb_puts(lb, "normal");
        lb_printf(lb, ", boot %s%s", s->stable ? "stable" : "proving", s->lab ? "  [LAB RUNNING]" : "");
        break;
    case 2:
        lb_attr(lb, C_BOLD); lb_puts(lb, "CPU avg: "); lb_attr(lb, C_RESET);
        lb_printf(lb, "1s %d%%  10s %d%%  60s %d%%", avg_busy(h, 1), avg_busy(h, 10), avg_busy(h, 60));
        break;
    case 3:
        lb_attr(lb, C_BOLD); lb_puts(lb, "Heap: "); lb_attr(lb, C_RESET);
        lb_printf(lb, "lowest free %uK, largest block %uK", (unsigned)s->i_min, (unsigned)s->i_big);
        break;
    case 4:
        lb_attr(lb, C_BOLD); lb_puts(lb, "Events: "); lb_attr(lb, C_RESET);
        lb_printf(lb, "%u published, %u dropped | jobs %u/%u queued", (unsigned)s->bus.published, (unsigned)s->bus.dropped,
                  (unsigned)s->js.pending, (unsigned)s->js.capacity);
        break;
    case 5: {
        int st = 0;
        for (int i = 0; i < s->nlive; i++) st += s->live[i].stalled ? 1 : 0;
        lb_attr(lb, C_BOLD); lb_puts(lb, "Watchdog: "); lb_attr(lb, C_RESET);
        lb_printf(lb, "%d monitored, ", s->nlive);
        if (st) { lb_attr(lb, C_RED); lb_printf(lb, "%d STALLED", st); lb_attr(lb, C_RESET); } else lb_puts(lb, "0 stalled");
        lb_printf(lb, " | warnings %u", (unsigned)s->warn);
        break;
    }
    default: {
        static const char ramp[] = " .:-=+*#%@";
        lb_attr(lb, C_BOLD); lb_puts(lb, "CPU% "); lb_attr(lb, C_RESET);
        int n = w - 5 < h->hn ? w - 5 : h->hn;
        lb_attr(lb, C_GREEN);
        for (int i = h->hn - n; i < h->hn; i++) {
            char c = ramp[h->hist[i] * 9 / 100];
            lb_putn(lb, &c, 1);
        }
        lb_attr(lb, C_RESET);
        break;
    }
    }
}

static int header_lines(const ht_t *h) { return h->rows >= 24 ? 7 : (h->rows >= 17 ? 5 : 3); }

static void draw_header(ht_t *h, int *row)
{
    int hl = header_lines(h);
    int lw = h->cols >= 70 ? h->cols * 55 / 100 : h->cols;
    static const int order3[3] = { 0, 2, 3 }, order5[5] = { 0, 1, 2, 3, 4 };
    for (int i = 0; i < hl; i++) {
        int li = hl == 7 ? i : (hl == 5 ? order5[i] : order3[i]);
        lb_t lb;
        scr_row(h->scr, (*row)++, &lb);
        if (h->s->ncores < 2 && li == 1) {                   /* single core: no second bar; show the Avg bar instead */
            li = 2;
        }
        left_item(h, &lb, li, lw - 1);
        if (h->cols >= 70) {
            lb_pad(&lb, lw);
            right_item(h, &lb, hl == 7 ? i : (hl == 5 ? order5[i] : order3[i]), h->cols - lw - 1);
        }
    }
}

static void draw_tabs(ht_t *h, int *row)
{
    static const char *const names[NTAB] = { "Main", "Tasks", "IPC", "Memory", "Watchdog" };
    lb_t lb;
    scr_row(h->scr, (*row)++, &lb);
    for (int i = 0; i < NTAB; i++) {
        lb_attr(&lb, i == h->tab ? C_SORT : C_RESET);
        lb_printf(&lb, " %d:%s ", i + 1, names[i]);
        lb_attr(&lb, C_RESET);
        lb_putn(&lb, " ", 1);
    }
    if (h->paused) { lb_attr(&lb, C_RED C_BOLD); lb_puts(&lb, " PAUSED"); lb_attr(&lb, C_RESET); }
    if (h->filter[0]) { lb_attr(&lb, C_YELLOW); lb_printf(&lb, " filter: %s", h->filter); lb_attr(&lb, C_RESET); }
}

/* ------------------------------------------------------------------ the tables */

static void table_head(lb_t *lb, int cols, const char *const *titles, const int *widths, const int *sortkeys, int n, int sort)
{
    for (int i = 0; i < n; i++) {
        lb_attr(lb, (sortkeys && sortkeys[i] == sort && sort >= 0) ? C_SORT : C_HEAD);
        if (widths[i] > 0) lb_printf(lb, "%*s ", widths[i], titles[i]);
        else lb_printf(lb, "%s", titles[i]);
    }
    lb_attr(lb, C_HEAD);
    lb_pad(lb, cols);
    lb_attr(lb, C_RESET);
}

static void draw_main(ht_t *h, int *row, int body)
{
    static const char *const T[] = { "PID", "PRI", "CORE", "S", "CPU%", "STK%", "FREE", "PROGRESS", "AGE", "Command" };
    static const int W[] = { 4, 3, 4, 1, 5, 5, 6, 9, 8, 0 };
    static const int K[] = { SORT_PID, -1, -1, -1, SORT_CPU, SORT_STK, -1, -1, SORT_AGE, SORT_NAME };
    lb_t lb;
    scr_row(h->scr, (*row)++, &lb);
    table_head(&lb, h->cols, T, W, K, 10, h->sort);
    int si = sel_index(h);
    if (si >= 0) {
        if (si < h->scroll) h->scroll = si;
        if (si >= h->scroll + body) h->scroll = si - body + 1;
    }
    if (h->scroll > h->nvis - 1) h->scroll = h->nvis > 0 ? h->nvis - 1 : 0;
    if (h->scroll < 0) h->scroll = 0;
    for (int r = 0; r < body; r++) {
        int i = h->scroll + r;
        scr_row(h->scr, *row + r, &lb);
        if (i >= h->nvis) continue;
        const os_proc_info_t *p = vis_proc(h, i);
        bool sel = i == si;
        char core[16], cpu[16], stk[16], age[24];
        if (p->core < 0) snprintf(core, sizeof(core), "any"); else snprintf(core, sizeof(core), "%d", p->core);
        snprintf(cpu, sizeof(cpu), "%d%%", p->cpu_pct);
        snprintf(stk, sizeof(stk), "%d%%", stk_pct(p));
        fmt_age(age, sizeof(age), p->age_s);
        if (sel) lb_attr(&lb, C_SORT);
        lb_printf(&lb, "%4d %3d %4s ", p->pid, p->prio, core);
        if (!sel) lb_attr(&lb, p->state == 'R' ? C_GREEN : (p->state == 'Z' ? C_RED : (p->state == 'T' ? C_YELLOW : C_RESET)));
        lb_printf(&lb, "%c", p->state);
        if (!sel) lb_attr(&lb, p->cpu_pct >= 50 ? C_RED : (p->cpu_pct >= 10 ? C_YELLOW : C_RESET));
        lb_printf(&lb, " %5s", cpu);
        if (!sel) lb_attr(&lb, stk_pct(p) >= 85 ? C_RED : C_RESET);
        lb_printf(&lb, " %5s", stk);
        if (!sel) lb_attr(&lb, C_RESET);
        lb_printf(&lb, " %6u %9u %8s ", (unsigned)p->stack_free, (unsigned)p->progress, age);
        if (!sel && p->kernel) lb_attr(&lb, C_CYAN);
        lb_puts(&lb, p->name);
        if (p->args[0]) lb_printf(&lb, " %s", p->args);
        if (p->state == 'Z') lb_printf(&lb, "  (exit %d)", p->exit_code);
        if (sel) lb_pad(&lb, h->cols);
        lb_attr(&lb, C_RESET);
    }
    *row += body;
}

static int cmp_task(const void *x, const void *y)
{
    const os_cpu_row_t *a = x, *b = y;
    return b->cpu_pct != a->cpu_pct ? b->cpu_pct - a->cpu_pct : strcmp(a->name, b->name);
}

static void draw_tasks(ht_t *h, int *row, int body)
{
    static const char *const T[] = { "Task", "PRI", "CORE", "State", "CPU%", "Stack free", "Kind" };
    static const int W[] = { -16, 3, 4, 9, 5, 10, 0 };
    lb_t lb;
    scr_row(h->scr, (*row)++, &lb);
    lb_attr(&lb, C_HEAD);
    lb_printf(&lb, "%-16s %3s %4s %-9s %5s %10s %s", T[0], T[1], T[2], T[3], T[4], T[5], T[6]);
    lb_pad(&lb, h->cols);
    lb_attr(&lb, C_RESET);
    (void)W;
    os_cpu_row_t *rows = malloc(sizeof(h->s->rows));
    if (!rows) return;
    memcpy(rows, h->s->rows, sizeof(h->s->rows));
    qsort(rows, (size_t)h->s->nrows, sizeof(rows[0]), cmp_task);
    if (h->tscroll > h->s->nrows - 1) h->tscroll = h->s->nrows > 0 ? h->s->nrows - 1 : 0;
    for (int r = 0; r < body; r++) {
        int i = h->tscroll + r;
        scr_row(h->scr, *row + r, &lb);
        if (i >= h->s->nrows) continue;
        const os_cpu_row_t *t = &rows[i];
        const char *kind = "system";
        bool kern = false;
        for (int k = 0; k < h->s->np; k++) {
            if (strcmp(h->s->pi[k].name, t->name) == 0) { kind = h->s->pi[k].kernel ? "kernel proc" : "user proc"; kern = h->s->pi[k].kernel; break; }
        }
        if (is_idle(t->name)) kind = "idle";
        char core[16];
        if (t->core < 0) snprintf(core, sizeof(core), "any"); else snprintf(core, sizeof(core), "%d", t->core);
        lb_attr(&lb, kern ? C_CYAN : (t->cpu_pct >= 50 ? C_RED : C_RESET));
        lb_printf(&lb, "%-16s %3d %4s %-9s %4d%% %10u %s", t->name, t->prio, core, os_diag_task_state_name(t->state), t->cpu_pct,
                  (unsigned)t->stack_free, kind);
        lb_attr(&lb, C_RESET);
    }
    free(rows);
    *row += body;
}

static void draw_ipc(ht_t *h, int *row, int body)
{
    lb_t lb;
    scr_row(h->scr, (*row)++, &lb);
    lb_attr(&lb, C_HEAD);
    lb_printf(&lb, "%-16s %-12s %-22s %8s %8s %8s", "Name", "Type", "State", "A", "B", "C");
    lb_pad(&lb, h->cols);
    lb_attr(&lb, C_RESET);
    if (h->tscroll > h->s->nipc - 1) h->tscroll = h->s->nipc > 0 ? h->s->nipc - 1 : 0;
    for (int r = 0; r < body - 1; r++) {
        int i = h->tscroll + r;
        scr_row(h->scr, *row + r, &lb);
        if (i >= h->s->nipc) continue;
        const ipc_row_t *o = &h->s->ipc[i];
        lb_printf(&lb, "%-16s %-12s %-22s %8u %8u %8u", o->name, o->type, o->state, (unsigned)o->a, (unsigned)o->b, (unsigned)o->c);
    }
    scr_row(h->scr, *row + body - 1, &lb);
    lb_attr(&lb, C_CYAN);
    lb_puts(&lb, "A/B/C  mutex, semaphore: takes, contended, -   queue: sent, received, failed (full)");
    lb_attr(&lb, C_RESET);
    *row += body;
}

static void text_row(ht_t *h, int *row, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void text_row(ht_t *h, int *row, const char *fmt, ...)
{
    char t[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    lb_t lb;
    scr_row(h->scr, (*row)++, &lb);
    lb_puts(&lb, t);
}

static void draw_mem(ht_t *h, int *row, int body)
{
    const snap_t *s = h->s;
    int end = *row + body;
    lb_t lb;
    seg_t sg[1];
    char t[40], a[12], b[12];
    int w = h->cols > 70 ? 70 : h->cols - 1;
    uint32_t fl_used = (uint32_t)((s->ft - s->ff) / 1024), fl_tot = (uint32_t)(s->ft / 1024);
    struct { const char *label; uint32_t used, tot; const char *col; } m[4] = {
        { "Int", s->i_tot - s->i_free, s->i_tot, C_GREEN }, { "Psm", s->p_tot - s->p_free, s->p_tot, C_GREEN },
        { "Rfs", (uint32_t)(s->ru / 1024), (uint32_t)(s->rc / 1024), C_YELLOW }, { "Fls", fl_used, fl_tot, C_YELLOW } };
    for (int i = 0; i < 4 && *row < end; i++) {
        fmt_k(a, sizeof(a), m[i].used); fmt_k(b, sizeof(b), m[i].tot);
        snprintf(t, sizeof(t), "%s/%s", a, b);
        sg[0] = (seg_t){ pct_of(m[i].used, m[i].tot), m[i].col };
        scr_row(h->scr, (*row)++, &lb);
        bar(&lb, m[i].label, w, sg, 1, t);
    }
    if (*row < end) (*row)++;
    if (*row < end) text_row(h, row, "Internal RAM : %uK free of %uK  (lowest ever %uK, largest free block %uK = %d%% of free)", (unsigned)s->i_free,
                              (unsigned)s->i_tot, (unsigned)s->i_min, (unsigned)s->i_big, pct_of(s->i_big, s->i_free ? s->i_free : 1));
    if (*row < end) text_row(h, row, "PSRAM        : %uK free of %uK", (unsigned)s->p_free, (unsigned)s->p_tot);
    if (*row < end) text_row(h, row, "ramfs  (/)   : %uK used of %uK   - lost at reboot (except /home, which is stored in flash)", (unsigned)(s->ru / 1024), (unsigned)(s->rc / 1024));
    if (*row < end) text_row(h, row, "fatfs  /flash: %uK used of %uK   - survives reboot and power loss (/home lives here)", (unsigned)fl_used, (unsigned)fl_tot);
    if (*row < end) (*row)++;
    if (*row < end) text_row(h, row, "A big gap between 'free' and 'largest free block' means the heap is fragmented.");
    *row = end;
}

static void draw_wd(ht_t *h, int *row, int body)
{
    const snap_t *s = h->s;
    int end = *row + body;
    lb_t lb;
    scr_row(h->scr, (*row)++, &lb);
    lb_attr(&lb, C_HEAD);
    lb_printf(&lb, "%-16s %8s %8s %-8s %6s %10s", "Monitored task", "Age ms", "Limit ms", "State", "Stalls", "Recoveries");
    lb_pad(&lb, h->cols);
    lb_attr(&lb, C_RESET);
    for (int i = 0; i < s->nlive && *row < end - 6; i++) {
        const live_info_t *l = &s->live[i];
        scr_row(h->scr, (*row)++, &lb);
        lb_attr(&lb, l->stalled ? C_RED : C_RESET);
        lb_printf(&lb, "%-16s %8u %8u %-8s %6u %10u", l->name, (unsigned)l->age_ms, (unsigned)l->timeout_ms, l->stalled ? "STALLED" : "alive",
                  (unsigned)l->stalls, (unsigned)l->recoveries);
        lb_attr(&lb, C_RESET);
    }
    if (*row < end) (*row)++;
    if (*row < end) text_row(h, row, "Job queue    : %u/%u pending, %u submitted, %u rejected, %u done, deepest %u, worker %s", (unsigned)s->js.pending,
                              (unsigned)s->js.capacity, (unsigned)s->js.submitted, (unsigned)s->js.rejected, (unsigned)s->js.done,
                              (unsigned)s->js.max_depth, s->js.worker_alive ? "alive" : "DEAD");
    for (int i = 0; i < 3 && *row < end; i++) {
        text_row(h, row, "Event %c       : fired %u, handled %u, merged %u, last %u us, avg %u us, max %u us", 'A' + i, (unsigned)s->es.fired[i],
                 (unsigned)s->es.handled[i], (unsigned)s->es.merged[i], (unsigned)s->es.last_us[i], (unsigned)s->es.avg_us[i], (unsigned)s->es.max_us[i]);
    }
    if (*row < end) text_row(h, row, "Event bus    : %u published, %u dispatched, %u dropped, %u subscribers", (unsigned)s->bus.published,
                              (unsigned)s->bus.dispatched, (unsigned)s->bus.dropped, (unsigned)s->bus.subscribers);
    *row = end;
}

static void draw_footer(ht_t *h, int row)
{
    lb_t lb;
    scr_row(h->scr, row, &lb);
    if (h->msg[0]) {
        lb_attr(&lb, C_SORT);
        lb_printf(&lb, " %s", h->msg);
        lb_pad(&lb, h->cols);
        lb_attr(&lb, C_RESET);
        return;
    }
    static const char *const keys[] = { "F1", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10" };
    static const char *const lab[] = { "Help  ", "Search", "Filter", "Pause ", "SortBy", "Pri+  ", "Pri-  ", "Kill  ", "Quit  " };
    static const char *const cmp_keys[] = { "F1", "F3", "F4", "F6", "F9", "F10" };         /* narrow terminals */
    static const char *const cmp_lab[] = { "Help ", "Find ", "Filt ", "Sort ", "Kill ", "Quit" };
    bool narrow = h->cols < 75;
    for (int i = 0; i < (narrow ? 6 : 9); i++) {
        lb_attr(&lb, C_RESET);
        lb_puts(&lb, narrow ? cmp_keys[i] : keys[i]);
        lb_attr(&lb, C_SORT);
        lb_puts(&lb, narrow ? cmp_lab[i] : lab[i]);
    }
    lb_attr(&lb, C_SORT);
    lb_pad(&lb, h->cols);
    lb_attr(&lb, C_RESET);
}

static void draw(ht_t *h)
{
    scr_begin(h->scr);
    int row = 0;
    draw_header(h, &row);
    draw_tabs(h, &row);
    int body = h->rows - row - 2;                          /* table header + footer */
    if (body < 1) body = 1;
    if (h->tab == 0) { build_vis(h); draw_main(h, &row, body); }
    else if (h->tab == 1) draw_tasks(h, &row, body);
    else if (h->tab == 2) draw_ipc(h, &row, body);
    else if (h->tab == 3) draw_mem(h, &row, body + 1);
    else draw_wd(h, &row, body + 1);
    draw_footer(h, h->rows - 1);
    scr_flush(h->scr, -1, 0);
}

/* ------------------------------------------------------------------ prompts and actions */

static bool prompt(ht_t *h, const char *label, char *buf, int cap)       /* true = Enter */
{
    int len = (int)strlen(buf);
    for (;;) {
        lb_t lb;
        scr_row(h->scr, h->rows - 1, &lb);
        lb_attr(&lb, C_SORT);
        lb_printf(&lb, " %s%s", label, buf);
        lb_pad(&lb, h->cols);
        lb_attr(&lb, C_RESET);
        scr_flush(h->scr, -1, 0);
        int k = term_getkey(-1);
        if (k == '\n' || k == '\r') return true;
        if (k == 0x1b || k == CTRL('C')) return false;
        if ((k == 0x7f || k == 0x08) && len > 0) buf[--len] = '\0';
        else if (k == CTRL('U')) { len = 0; buf[0] = '\0'; }
        else if (k >= 0x20 && k < 0x7f && len < cap - 1) { buf[len++] = (char)k; buf[len] = '\0'; }
    }
}

static void do_kill(ht_t *h)
{
    int si = sel_index(h);
    if (h->tab != 0 || si < 0) { say(h, "Select a process on the Main screen first"); return; }
    const os_proc_info_t *p = vis_proc(h, si);
    int pid = p->pid;
    char name[PROC_NAME_LEN];
    snprintf(name, sizeof(name), "%s", p->name);
    lb_t lb;
    scr_row(h->scr, h->rows - 1, &lb);
    lb_attr(&lb, C_SORT);
    lb_printf(&lb, " Send signal to PID %d (%s):  1 TERM   2 KILL   3 STOP   4 CONT   Esc cancel", pid, name);
    lb_pad(&lb, h->cols);
    lb_attr(&lb, C_RESET);
    scr_flush(h->scr, -1, 0);
    int k = term_getkey(-1), sig = 0;
    const char *sn = "";
    if (k == '1' || k == 't' || k == 'T') { sig = OS_SIGTERM; sn = "TERM"; }
    else if (k == '2' || k == 'k' || k == 'K') { sig = OS_SIGKILL; sn = "KILL"; }
    else if (k == '3' || k == 's' || k == 'S') { sig = OS_SIGSTOP; sn = "STOP"; }
    else if (k == '4' || k == 'c' || k == 'C') { sig = OS_SIGCONT; sn = "CONT"; }
    else { say(h, "Cancelled"); return; }
    esp_err_t r = os_proc_signal(pid, sig);
    if (r == ESP_OK) say(h, "Sent SIG%s to PID %d (%s)", sn, pid, name);
    else if (r == ESP_ERR_NOT_ALLOWED) say(h, "PID %d (%s) is a kernel process: signals are not allowed", pid, name);
    else say(h, "Could not signal PID %d: %s", pid, esp_err_to_name(r));
}

static void do_prio(ht_t *h, int delta)
{
    int si = sel_index(h);
    if (h->tab != 0 || si < 0) { say(h, "Select a process on the Main screen first"); return; }
    const os_proc_info_t *p = vis_proc(h, si);
    esp_err_t r = os_proc_renice(p->pid, p->prio + delta);
    if (r == ESP_OK) say(h, "PID %d (%s): priority %d -> %d", p->pid, p->name, p->prio, p->prio + delta);
    else say(h, "Priority change refused (user processes only, allowed range 1-4)");
}

static void do_search(ht_t *h)
{
    char buf[24] = "";
    if (!prompt(h, "Search: ", buf, sizeof(buf)) || !buf[0]) return;
    int si = sel_index(h);
    for (int step = 1; step <= h->nvis; step++) {
        int i = (si + step + h->nvis) % (h->nvis ? h->nvis : 1);
        if (has_ci(vis_proc(h, i)->name, buf)) { select_index(h, i); return; }
    }
    say(h, "\"%s\" not found", buf);
}

static void help(ht_t *h)
{
    static const char *const t[] = {
        "htop for MiniOS-S3 - help                                         (any key returns)",
        "",
        "Screens : 1 Main (OS processes)  2 Tasks (all FreeRTOS tasks)  3 IPC  4 Memory  5 Watchdog",
        "          Tab / Shift+Tab switch screens",
        "Move    : Up Down PgUp PgDn Home End",
        "Signals : F9 or k  send TERM / KILL / STOP / CONT to the selected process (kernel processes refuse)",
        "Priority: F7 or ]  raise     F8 or [  lower     (user processes only, range 1-4)",
        "Find    : F3 or /  search name     F4 or \\  filter by name (empty = clear)",
        "Sort    : F6 or > < cycle column   P cpu  M stack  N name  T age   I invert",
        "View    : K hide kernel processes  d refresh delay (0.5 / 1 / 2 / 5 s)  F5 or Z pause",
        "Quit    : F10 or q",
        "",
        "Header  : CPU bars = busy share of each core. Avg bar colours: red = kernel processes, green = user",
        "          processes, cyan = system tasks (console, timers, ...). Mem/Psm = internal RAM / PSRAM,",
        "          Rfs = RAM file system, Fls = flash file system.",
        "Columns : STK% = how much of the process's stack has been used at most (red above 85%: risk of overflow),",
        "          PROGRESS = the counter every process increments, AGE = time since it started.",
    };
    scr_begin(h->scr);
    for (int i = 0; i < (int)(sizeof(t) / sizeof(t[0])) && i < h->rows; i++) {
        lb_t lb;
        scr_row(h->scr, i, &lb);
        if (i == 0) lb_attr(&lb, C_HEAD);
        lb_puts(&lb, t[i]);
        if (i == 0) { lb_pad(&lb, h->cols); lb_attr(&lb, C_RESET); }
    }
    scr_flush(h->scr, -1, 0);
    term_getkey(-1);
    scr_invalidate(h->scr);
}

static void sample(ht_t *h)
{
    take(h->s);
    if (h->hn >= HIST_MAX) {
        memmove(h->hist, h->hist + 1, HIST_MAX - 1);
        h->hn = HIST_MAX - 1;
    }
    h->hist[h->hn++] = (uint8_t)(h->s->busy < 0 ? 0 : (h->s->busy > 100 ? 100 : h->s->busy));
    build_vis(h);
    if (h->sel_pid < 0 || sel_index(h) < 0) {
        select_index(h, h->scroll);                          /* the selected process ended: keep the cursor about there */
    }
}

static void move(ht_t *h, int delta, bool absolute)
{
    if (h->tab == 0) {
        int si = sel_index(h);
        select_index(h, absolute ? (delta < 0 ? 0 : h->nvis - 1) : (si < 0 ? 0 : si + delta));
    } else {
        h->tscroll = absolute ? (delta < 0 ? 0 : 1000) : h->tscroll + delta;
        if (h->tscroll < 0) h->tscroll = 0;
    }
}

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static int cmd_htop(int argc, char **argv)
{
    int delay = 1000, iterations = -1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("usage: htop [-d tenths_of_a_second] [-n refreshes]\n"
                   "  live system monitor. Press h inside for all keys, q to quit.\n"
                   "  Use a real terminal (PuTTY, idf.py monitor, or the dashboard's terminal), not the Arduino serial monitor.\n");
            return 0;
        } else if (!strcmp(argv[i], "-d") && i + 1 < argc) {
            int t = atoi(argv[++i]);
            delay = t < 5 ? 500 : (t > 100 ? 10000 : t * 100);
        } else if (!strcmp(argv[i], "-n") && i + 1 < argc) {
            iterations = atoi(argv[++i]);
        } else {
            printf("htop: unknown option %s  (try: htop --help)\n", argv[i]);
            return 1;
        }
    }
    ht_t *h = heap_caps_calloc(1, sizeof(ht_t), MALLOC_CAP_8BIT);
    snap_t *s = heap_caps_calloc(1, sizeof(snap_t), MALLOC_CAP_8BIT);
    if (!h || !s) {
        printf("htop: out of memory\n");
        heap_caps_free(h);
        heap_caps_free(s);
        return 1;
    }
    h->s = s;
    h->delay_ms = delay;
    h->sel_pid = -1;
    h->sort = SORT_CPU;

    term_fullscreen_begin(true);
    term_size(&h->rows, &h->cols);
    if (h->rows < 10) h->rows = 10;
    if (h->cols < 40) h->cols = 40;
    h->scr = scr_open(h->rows, h->cols);
    int rc = 0;
    if (!h->scr) {
        rc = 1;
    } else {
        fputs("\x1b[2J", stdout);
        sample(h);
        uint32_t last = now_ms();
        int shown = 0;
        bool quit = false;
        while (!quit) {
            draw(h);
            if (iterations > 0 && ++shown >= iterations) break;
            uint32_t el = now_ms() - last;
            int wait = el >= (uint32_t)h->delay_ms ? 0 : h->delay_ms - (int)el;
            int k = h->paused ? term_getkey(-1) : term_getkey(wait);
            if (k < 0) {                                       /* time for the next refresh */
                h->msg[0] = '\0';
                sample(h);
                last = now_ms();
                continue;
            }
            h->msg[0] = '\0';
            switch (k) {
            case 'q': case 'Q': case KEY_F10: case CTRL('C'): quit = true; break;
            case KEY_F1: case 'h': case '?': help(h); break;
            case '\t': h->tab = (h->tab + 1) % NTAB; h->tscroll = 0; break;
            case KEY_BTAB: h->tab = (h->tab + NTAB - 1) % NTAB; h->tscroll = 0; break;
            case '1': case '2': case '3': case '4': case '5': h->tab = k - '1'; h->tscroll = 0; break;
            case KEY_UP: move(h, -1, false); break;
            case KEY_DOWN: move(h, 1, false); break;
            case KEY_PGUP: move(h, -(h->rows - 12), false); break;
            case KEY_PGDN: move(h, h->rows - 12, false); break;
            case KEY_HOME: move(h, -1, true); break;
            case KEY_END: move(h, 1, true); break;
            case KEY_F9: case 'k': do_kill(h); sample(h); last = now_ms(); break;
            case KEY_F7: case ']': do_prio(h, 1); sample(h); last = now_ms(); break;
            case KEY_F8: case '[': do_prio(h, -1); sample(h); last = now_ms(); break;
            case KEY_F3: case '/': if (h->tab == 0) do_search(h); break;
            case KEY_F4: case '\\': {
                char buf[24];
                snprintf(buf, sizeof(buf), "%s", h->filter);
                if (prompt(h, "Filter: ", buf, sizeof(buf))) snprintf(h->filter, sizeof(h->filter), "%s", buf);
                break;
            }
            case KEY_F5: case 'Z': case 'z':
                h->paused = !h->paused;
                if (!h->paused) { sample(h); last = now_ms(); }
                break;
            case KEY_F6: case '>': h->sort = (h->sort + 1) % SORT_N; break;
            case '<': h->sort = (h->sort + SORT_N - 1) % SORT_N; break;
            case 'P': h->sort = SORT_CPU; break;
            case 'M': h->sort = SORT_STK; break;
            case 'N': h->sort = SORT_NAME; break;
            case 'T': h->sort = SORT_AGE; break;
            case 'I': h->inv = !h->inv; break;
            case 'K': h->hide_kernel = !h->hide_kernel; break;
            case 'd': {
                static const int steps[4] = { 500, 1000, 2000, 5000 };
                int idx = 0;
                for (int i = 0; i < 4; i++) if (steps[i] == h->delay_ms) idx = i;
                h->delay_ms = steps[(idx + 1) % 4];
                say(h, "Refresh every %d.%d s", h->delay_ms / 1000, h->delay_ms % 1000 / 100);
                break;
            }
            default: break;
            }
        }
    }
    term_fullscreen_end();
    scr_close(h->scr);
    heap_caps_free(s);
    heap_caps_free(h);
    return rc;
}

void sh_register_htop(void)
{
    sh_register("htop", "live full-screen system monitor", "[-d tenths] [-n count]", cmd_htop,
                MAN("htop [-d tenths_of_a_second] [-n refreshes]   (h inside = all keys, q = quit)",
                    "monitoring: CPU load per core, memory, every process and task, IPC objects and the watchdog, refreshed live",
                    "htop   |   htop -d 5   then press 2 3 4 5 to change screens"));
}
