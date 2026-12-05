/*
 * os_fs.c - virtual file system: ramfs ("/"), procfs ("/proc"), binfs ("/bin"), FAT ("/flash").
 *
 * OS concepts shown here:
 *   - a VFS layer that hides different storage back-ends behind one path namespace;
 *   - a shared data structure (the ramfs tree) protected by a MUTEX;
 *   - virtual files whose content is computed on demand (procfs).
 * Written by us; the FAT driver and wear levelling underneath /flash are ESP-IDF's.
 */
#include "os_fs.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"
#include "os_ipc.h"
#include "os_procfs.h"

static const char *TAG = "fs";

#define NAME_MAX_LEN   31
#define MAX_NODES      160
#define MAX_FILE_BYTES (64 * 1024)
#define PROC_BUF       4096

typedef struct fsn {
    char        name[NAME_MAX_LEN + 1];
    bool        dir;
    struct fsn *parent, *kids, *next;
    uint8_t    *data;
    size_t      size, cap;
} fsn_t;

static fsn_t            *s_root;
static size_t            s_bytes, s_cap_bytes;
static int               s_nodes;
static SemaphoreHandle_t s_lock;
static int               s_lock_ipc = -1;
static char              s_cwd[96] = "/";
static bool              s_flash;
static wl_handle_t       s_wl = WL_INVALID_HANDLE;
static const fs_bin_provider_t *s_bin;

static char s_pcache[PROC_BUF];
static int  s_pcache_len;
static char s_pcache_name[32];

static void lock(void)   { ipc_take(s_lock_ipc, UINT32_MAX); }
static void unlock(void) { ipc_give(s_lock_ipc); }

/* ------------------------------------------------------------------ helpers */

static void *fs_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
}

static void *fs_realloc(void *old, size_t n)
{
    void *p = heap_caps_realloc(old, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_realloc(old, n, MALLOC_CAP_8BIT);
}

const char *fs_strerror(esp_err_t e)
{
    switch ((int)e) {
    case ESP_OK:                return "OK";
    case ESP_ERR_NOT_FOUND:     return "No such file or directory";
    case FS_ERR_ISDIR:          return "Is a directory";
    case FS_ERR_NOTDIR:         return "Not a directory";
    case FS_ERR_EXISTS:         return "File exists";
    case FS_ERR_NOTEMPTY:       return "Directory not empty";
    case FS_ERR_RDONLY:         return "Read-only file system";
    case FS_ERR_NOSPC:          return "No space left on device";
    case FS_ERR_XDEV:           return "Cannot move between different file systems";
    case FS_ERR_NAMETOOLONG:    return "File name too long";
    case FS_ERR_TOOBIG:         return "File too large";
    case ESP_ERR_NO_MEM:        return "Out of memory";
    default:                    return "Input/output error";
    }
}

static esp_err_t errno_to_err(void)
{
    switch (errno) {
    case ENOENT:       return ESP_ERR_NOT_FOUND;
    case EEXIST:       return FS_ERR_EXISTS;
    case ENOTEMPTY:    return FS_ERR_NOTEMPTY;
    case ENOTDIR:      return FS_ERR_NOTDIR;
    case EISDIR:       return FS_ERR_ISDIR;
    case ENOSPC:       return FS_ERR_NOSPC;
    case ENAMETOOLONG: return FS_ERR_NAMETOOLONG;
    default:           return ESP_FAIL;
    }
}

void fs_abspath(const char *in, char *out, size_t cap)
{
    char tmp[200];
    if (in[0] == '/') {
        snprintf(tmp, sizeof(tmp), "%s", in);
    } else {
        snprintf(tmp, sizeof(tmp), "%s/%s", s_cwd, in);
    }
    char *segs[24];
    int n = 0;
    char *save = NULL;
    for (char *t = strtok_r(tmp, "/", &save); t; t = strtok_r(NULL, "/", &save)) {
        if (strcmp(t, ".") == 0) {
            continue;
        }
        if (strcmp(t, "..") == 0) {
            if (n) {
                n--;
            }
            continue;
        }
        if (n < 24) {
            segs[n++] = t;
        }
    }
    if (n == 0) {
        snprintf(out, cap, "/");
        return;
    }
    size_t o = 0;
    out[0] = '\0';
    for (int i = 0; i < n && o < cap; i++) {
        o += (size_t)snprintf(out + o, cap - o, "/%s", segs[i]);
    }
}

typedef enum { B_RAM, B_PROC, B_BIN, B_FLASH } backend_t;

static backend_t classify(const char *abs, const char **rest)
{
    if (strcmp(abs, "/proc") == 0)             { *rest = "";        return B_PROC; }
    if (strncmp(abs, "/proc/", 6) == 0)        { *rest = abs + 6;   return B_PROC; }
    if (strcmp(abs, "/bin") == 0)              { *rest = "";        return B_BIN; }
    if (strncmp(abs, "/bin/", 5) == 0)         { *rest = abs + 5;   return B_BIN; }
    if (strcmp(abs, "/flash") == 0 || strncmp(abs, "/flash/", 7) == 0) { *rest = abs; return B_FLASH; }
    *rest = abs;
    return B_RAM;
}

/* Persistent home: when /flash is mounted, everything under /home is stored on the flash FAT as /flash/home/...
 * so it survives reboots and power loss. /tmp and /etc stay in RAM (like on Linux, /tmp is temporary). */
static const char *home_alias(const char *abs, char *buf, size_t cap)
{
    if (!s_flash) {
        return abs;
    }
    if (strcmp(abs, "/home") != 0 && strncmp(abs, "/home/", 6) != 0) {
        return abs;
    }
    snprintf(buf, cap, "/flash%s", abs);
    return buf;
}

/* ------------------------------------------------------------------ ramfs */

static fsn_t *node_new(const char *name, bool dir)
{
    if (s_nodes >= MAX_NODES) {
        return NULL;
    }
    fsn_t *n = fs_alloc(sizeof(fsn_t));
    if (!n) {
        return NULL;
    }
    memset(n, 0, sizeof(*n));
    snprintf(n->name, sizeof(n->name), "%s", name);
    n->dir = dir;
    s_nodes++;
    return n;
}

static void node_attach(fsn_t *parent, fsn_t *n)
{
    n->parent = parent;
    n->next = parent->kids;
    parent->kids = n;
}

static void node_detach(fsn_t *n)
{
    fsn_t **pp = &n->parent->kids;
    while (*pp && *pp != n) {
        pp = &(*pp)->next;
    }
    if (*pp) {
        *pp = n->next;
    }
    n->parent = NULL;
    n->next = NULL;
}

static void node_free_tree(fsn_t *n)
{
    fsn_t *k = n->kids;
    while (k) {
        fsn_t *nx = k->next;
        node_free_tree(k);
        k = nx;
    }
    if (n->data) {
        s_bytes -= n->cap;
        heap_caps_free(n->data);
    }
    s_nodes--;
    heap_caps_free(n);
}

static fsn_t *child_of(fsn_t *dir, const char *name)
{
    for (fsn_t *k = dir->kids; k; k = k->next) {
        if (strcmp(k->name, name) == 0) {
            return k;
        }
    }
    return NULL;
}

static fsn_t *ram_walk(const char *abs)
{
    fsn_t *n = s_root;
    char tmp[200];
    snprintf(tmp, sizeof(tmp), "%s", abs);
    char *save = NULL;
    for (char *t = strtok_r(tmp, "/", &save); t && n; t = strtok_r(NULL, "/", &save)) {
        if (!n->dir) {
            return NULL;
        }
        n = child_of(n, t);
    }
    return n;
}

/* Splits "/a/b/c" into parent node "/a/b" and leaf "c". */
static esp_err_t ram_parent(const char *abs, fsn_t **parent, char *leaf, size_t leaf_cap)
{
    const char *slash = strrchr(abs, '/');
    if (!slash || slash[1] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(slash + 1) > NAME_MAX_LEN || strlen(slash + 1) >= leaf_cap) {
        return FS_ERR_NAMETOOLONG;
    }
    snprintf(leaf, leaf_cap, "%s", slash + 1);
    char pp[200];
    size_t plen = (size_t)(slash - abs);
    if (plen == 0) {
        snprintf(pp, sizeof(pp), "/");
    } else {
        snprintf(pp, sizeof(pp), "%.*s", (int)plen, abs);
    }
    fsn_t *p = ram_walk(pp);
    if (!p) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!p->dir) {
        return FS_ERR_NOTDIR;
    }
    *parent = p;
    return ESP_OK;
}

static void fill_ent(fs_dirent_t *e, const fsn_t *n, const char *where)
{
    snprintf(e->name, sizeof(e->name), "%s", n->name[0] ? n->name : "/");
    e->is_dir = n->dir;
    e->size = n->size;
    snprintf(e->where, sizeof(e->where), "%s", where);
}

static esp_err_t ram_write(const char *abs, const void *data, size_t len, bool append)
{
    fsn_t *parent;
    char leaf[NAME_MAX_LEN + 1];
    esp_err_t e = ram_parent(abs, &parent, leaf, sizeof(leaf));
    if (e != ESP_OK) {
        return e;
    }
    fsn_t *f = child_of(parent, leaf);
    if (f && f->dir) {
        return FS_ERR_ISDIR;
    }
    if (!f) {
        f = node_new(leaf, false);
        if (!f) {
            return FS_ERR_NOSPC;
        }
        node_attach(parent, f);
    }
    size_t base = append ? f->size : 0;
    size_t need = base + len;
    if (need > MAX_FILE_BYTES) {
        return FS_ERR_TOOBIG;
    }
    if (need > f->cap) {
        size_t newcap = f->cap ? f->cap : 64;
        while (newcap < need) {
            newcap *= 2;
        }
        if (s_bytes + (newcap - f->cap) > s_cap_bytes) {
            return FS_ERR_NOSPC;
        }
        uint8_t *nd = fs_realloc(f->data, newcap);
        if (!nd) {
            return ESP_ERR_NO_MEM;
        }
        s_bytes += newcap - f->cap;
        f->data = nd;
        f->cap = newcap;
    }
    if (len) {
        memcpy(f->data + base, data, len);
    }
    f->size = need;
    return ESP_OK;
}

static esp_err_t ram_mkdir(const char *abs)
{
    fsn_t *parent;
    char leaf[NAME_MAX_LEN + 1];
    esp_err_t e = ram_parent(abs, &parent, leaf, sizeof(leaf));
    if (e != ESP_OK) {
        return e;
    }
    if (child_of(parent, leaf)) {
        return FS_ERR_EXISTS;
    }
    fsn_t *d = node_new(leaf, true);
    if (!d) {
        return FS_ERR_NOSPC;
    }
    node_attach(parent, d);
    return ESP_OK;
}

static esp_err_t ram_remove(const char *abs, bool recursive)
{
    fsn_t *n = ram_walk(abs);
    if (!n) {
        return ESP_ERR_NOT_FOUND;
    }
    if (n == s_root) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (n->dir && n->kids && !recursive) {
        return FS_ERR_NOTEMPTY;
    }
    node_detach(n);
    node_free_tree(n);
    return ESP_OK;
}

static esp_err_t ram_rename(const char *from, const char *to)
{
    fsn_t *n = ram_walk(from);
    if (!n || n == s_root) {
        return ESP_ERR_NOT_FOUND;
    }
    fsn_t *parent;
    char leaf[NAME_MAX_LEN + 1];
    esp_err_t e = ram_parent(to, &parent, leaf, sizeof(leaf));
    if (e != ESP_OK) {
        return e;
    }
    if (child_of(parent, leaf)) {
        return FS_ERR_EXISTS;
    }
    for (fsn_t *a = parent; a; a = a->parent) {       /* do not move a directory into itself */
        if (a == n) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    node_detach(n);
    snprintf(n->name, sizeof(n->name), "%s", leaf);
    node_attach(parent, n);
    return ESP_OK;
}

/* ------------------------------------------------------------------ flash (POSIX) back-end */

static esp_err_t fl_stat(const char *abs, fs_dirent_t *e)
{
    if (!s_flash) {
        return ESP_ERR_NOT_FOUND;
    }
    struct stat st;
    if (stat(abs, &st) != 0) {
        return errno_to_err();
    }
    const char *leaf = strrchr(abs, '/');
    snprintf(e->name, sizeof(e->name), "%s", leaf && leaf[1] ? leaf + 1 : "flash");
    e->is_dir = S_ISDIR(st.st_mode);
    e->size = (size_t)st.st_size;
    snprintf(e->where, sizeof(e->where), "flash");
    return ESP_OK;
}

static esp_err_t fl_list(const char *abs, fs_iter_cb cb, void *ctx)
{
    if (!s_flash) {
        return ESP_ERR_NOT_FOUND;
    }
    DIR *d = opendir(abs);
    if (!d) {
        return errno_to_err();
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        fs_dirent_t e;
        memset(&e, 0, sizeof(e));
        snprintf(e.name, sizeof(e.name), "%.39s", de->d_name);   /* long names are shortened for display */
        e.is_dir = (de->d_type == DT_DIR);
        char full[330];
        snprintf(full, sizeof(full), "%s/%s", abs, de->d_name);
        struct stat st;
        if (stat(full, &st) == 0) {
            e.size = (size_t)st.st_size;
            e.is_dir = S_ISDIR(st.st_mode);
        }
        snprintf(e.where, sizeof(e.where), "flash");
        if (!cb(&e, ctx)) {
            break;
        }
    }
    closedir(d);
    return ESP_OK;
}

static esp_err_t fl_remove(const char *abs, bool recursive)
{
    if (!s_flash) {
        return ESP_ERR_NOT_FOUND;
    }
    struct stat st;
    if (stat(abs, &st) != 0) {
        return errno_to_err();
    }
    if (S_ISDIR(st.st_mode)) {
        if (recursive) {
            DIR *d = opendir(abs);
            if (d) {
                struct dirent *de;
                char names[16][40];
                int n = 0;
                while ((de = readdir(d)) != NULL && n < 16) {
                    snprintf(names[n++], sizeof(names[0]), "%.39s", de->d_name);
                }
                closedir(d);
                for (int i = 0; i < n; i++) {
                    char full[260];
                    snprintf(full, sizeof(full), "%s/%s", abs, names[i]);
                    fl_remove(full, true);
                }
            }
        }
        return rmdir(abs) == 0 ? ESP_OK : errno_to_err();
    }
    return unlink(abs) == 0 ? ESP_OK : errno_to_err();
}

/* ------------------------------------------------------------------ public API */

bool fs_flash_mounted(void) { return s_flash; }
void fs_set_bin_provider(const fs_bin_provider_t *p) { s_bin = p; }
const char *fs_cwd(void) { return s_cwd; }

esp_err_t fs_stat(const char *abs, fs_dirent_t *e)
{
    const char *rest;
    memset(e, 0, sizeof(*e));
    char tr[210];
    abs = home_alias(abs, tr, sizeof(tr));       /* /home -> /flash/home */
    switch (classify(abs, &rest)) {
    case B_PROC:
        if (rest[0] == '\0') {
            snprintf(e->name, sizeof(e->name), "proc");
            e->is_dir = true;
            snprintf(e->where, sizeof(e->where), "proc");
            return ESP_OK;
        }
        for (int i = 0; i < procfs_count(); i++) {
            if (strcmp(procfs_name(i), rest) == 0) {
                snprintf(e->name, sizeof(e->name), "%s", rest);
                snprintf(e->where, sizeof(e->where), "proc");
                return ESP_OK;
            }
        }
        return ESP_ERR_NOT_FOUND;
    case B_BIN:
        if (rest[0] == '\0') {
            snprintf(e->name, sizeof(e->name), "bin");
            e->is_dir = true;
            snprintf(e->where, sizeof(e->where), "bin");
            return ESP_OK;
        }
        if (s_bin) {
            for (int i = 0; i < s_bin->count(); i++) {
                if (strcmp(s_bin->name(i), rest) == 0) {
                    snprintf(e->name, sizeof(e->name), "%s", rest);
                    snprintf(e->where, sizeof(e->where), "bin");
                    return ESP_OK;
                }
            }
        }
        return ESP_ERR_NOT_FOUND;
    case B_FLASH:
        return fl_stat(abs, e);
    case B_RAM:
    default: {
        lock();
        fsn_t *n = ram_walk(abs);
        esp_err_t r = ESP_ERR_NOT_FOUND;
        if (n) {
            fill_ent(e, n, "ramfs");
            r = ESP_OK;
        }
        unlock();
        return r;
    }
    }
}

esp_err_t fs_chdir(const char *abs)
{
    fs_dirent_t e;
    esp_err_t r = fs_stat(abs, &e);
    if (r != ESP_OK) {
        return r;
    }
    if (!e.is_dir) {
        return FS_ERR_NOTDIR;
    }
    snprintf(s_cwd, sizeof(s_cwd), "%s", abs);
    return ESP_OK;
}

esp_err_t fs_list(const char *abs, fs_iter_cb cb, void *ctx)
{
    const char *rest;
    char tr[210];
    abs = home_alias(abs, tr, sizeof(tr));       /* /home -> /flash/home */
    backend_t b = classify(abs, &rest);
    if (b == B_PROC) {
        if (rest[0]) {
            return FS_ERR_NOTDIR;
        }
        for (int i = 0; i < procfs_count(); i++) {
            fs_dirent_t e;
            memset(&e, 0, sizeof(e));
            snprintf(e.name, sizeof(e.name), "%s", procfs_name(i));
            snprintf(e.where, sizeof(e.where), "proc");
            if (!cb(&e, ctx)) {
                break;
            }
        }
        return ESP_OK;
    }
    if (b == B_BIN) {
        if (rest[0]) {
            return FS_ERR_NOTDIR;
        }
        for (int i = 0; s_bin && i < s_bin->count(); i++) {
            fs_dirent_t e;
            memset(&e, 0, sizeof(e));
            snprintf(e.name, sizeof(e.name), "%s", s_bin->name(i));
            snprintf(e.where, sizeof(e.where), "bin");
            if (!cb(&e, ctx)) {
                break;
            }
        }
        return ESP_OK;
    }
    if (b == B_FLASH) {
        return fl_list(abs, cb, ctx);
    }

    /* ramfs: copy the entries first so the callback (which prints) runs without the lock. */
    fs_dirent_t *tmp = fs_alloc(sizeof(fs_dirent_t) * (MAX_NODES + 3));
    if (!tmp) {
        return ESP_ERR_NO_MEM;
    }
    int n = 0;
    lock();
    fsn_t *d = ram_walk(abs);
    esp_err_t r = ESP_OK;
    if (!d) {
        r = ESP_ERR_NOT_FOUND;
    } else if (!d->dir) {
        r = FS_ERR_NOTDIR;
    } else {
        for (fsn_t *k = d->kids; k && n < MAX_NODES; k = k->next) {
            fill_ent(&tmp[n++], k, "ramfs");
        }
    }
    unlock();
    if (r == ESP_OK) {
        if (strcmp(abs, "/") == 0) {                         /* mount points show up in "/" */
            const char *mp[3] = { "proc", "bin", "flash" };
            for (int i = 0; i < 3; i++) {
                if (i == 2 && !s_flash) {
                    continue;
                }
                memset(&tmp[n], 0, sizeof(tmp[n]));
                snprintf(tmp[n].name, sizeof(tmp[n].name), "%s", mp[i]);
                tmp[n].is_dir = true;
                snprintf(tmp[n].where, sizeof(tmp[n].where), "%s", mp[i]);
                n++;
            }
        }
        for (int i = 0; i < n; i++) {
            if (!cb(&tmp[i], ctx)) {
                break;
            }
        }
    }
    heap_caps_free(tmp);
    return r;
}

esp_err_t fs_read_at(const char *abs, size_t offset, char *buf, size_t cap, size_t *got)
{
    const char *rest;
    char tr[210];
    abs = home_alias(abs, tr, sizeof(tr));       /* /home -> /flash/home */
    *got = 0;
    switch (classify(abs, &rest)) {
    case B_PROC: {
        if (rest[0] == '\0') {
            return FS_ERR_ISDIR;
        }
        lock();
        if (offset == 0 || strcmp(s_pcache_name, rest) != 0) {      /* regenerate at the start of a read */
            int len = procfs_read(rest, s_pcache, sizeof(s_pcache));
            if (len < 0) {
                unlock();
                return ESP_ERR_NOT_FOUND;
            }
            s_pcache_len = len;
            snprintf(s_pcache_name, sizeof(s_pcache_name), "%s", rest);
        }
        size_t avail = offset < (size_t)s_pcache_len ? (size_t)s_pcache_len - offset : 0;
        size_t take = avail < cap ? avail : cap;
        memcpy(buf, s_pcache + offset, take);
        *got = take;
        unlock();
        return ESP_OK;
    }
    case B_BIN: {
        if (rest[0] == '\0') {
            return FS_ERR_ISDIR;
        }
        if (s_bin) {
            for (int i = 0; i < s_bin->count(); i++) {
                if (strcmp(s_bin->name(i), rest) == 0) {
                    char tmp[160];
                    int len = snprintf(tmp, sizeof(tmp), "program %s: %s\nstart it with:  run %s\n", rest,
                                       s_bin->desc(i), rest);
                    size_t avail = offset < (size_t)len ? (size_t)len - offset : 0;
                    size_t take = avail < cap ? avail : cap;
                    memcpy(buf, tmp + offset, take);
                    *got = take;
                    return ESP_OK;
                }
            }
        }
        return ESP_ERR_NOT_FOUND;
    }
    case B_FLASH: {
        if (!s_flash) {
            return ESP_ERR_NOT_FOUND;
        }
        struct stat st;
        if (stat(abs, &st) != 0) {
            return errno_to_err();
        }
        if (S_ISDIR(st.st_mode)) {
            return FS_ERR_ISDIR;
        }
        FILE *f = fopen(abs, "rb");
        if (!f) {
            return errno_to_err();
        }
        fseek(f, (long)offset, SEEK_SET);
        *got = fread(buf, 1, cap, f);
        fclose(f);
        return ESP_OK;
    }
    case B_RAM:
    default: {
        lock();
        fsn_t *n = ram_walk(abs);
        esp_err_t r = ESP_OK;
        if (!n) {
            r = ESP_ERR_NOT_FOUND;
        } else if (n->dir) {
            r = FS_ERR_ISDIR;
        } else {
            size_t avail = offset < n->size ? n->size - offset : 0;
            size_t take = avail < cap ? avail : cap;
            if (take) {
                memcpy(buf, n->data + offset, take);
            }
            *got = take;
        }
        unlock();
        return r;
    }
    }
}

esp_err_t fs_write(const char *abs, const void *data, size_t len, bool append)
{
    const char *rest;
    char tr[210];
    abs = home_alias(abs, tr, sizeof(tr));       /* /home -> /flash/home */
    switch (classify(abs, &rest)) {
    case B_PROC:
    case B_BIN:
        return FS_ERR_RDONLY;
    case B_FLASH: {
        if (!s_flash) {
            return ESP_ERR_NOT_FOUND;
        }
        FILE *f = fopen(abs, append ? "ab" : "wb");
        if (!f) {
            return errno_to_err();
        }
        size_t w = len ? fwrite(data, 1, len, f) : 0;
        fclose(f);
        return w == len ? ESP_OK : FS_ERR_NOSPC;
    }
    case B_RAM:
    default: {
        lock();
        esp_err_t r = ram_write(abs, data, len, append);
        unlock();
        return r;
    }
    }
}

esp_err_t fs_mkdir(const char *abs)
{
    const char *rest;
    char tr[210];
    abs = home_alias(abs, tr, sizeof(tr));       /* /home -> /flash/home */
    switch (classify(abs, &rest)) {
    case B_PROC:
    case B_BIN:
        return FS_ERR_RDONLY;
    case B_FLASH:
        if (!s_flash) {
            return ESP_ERR_NOT_FOUND;
        }
        return mkdir(abs, 0777) == 0 ? ESP_OK : errno_to_err();
    case B_RAM:
    default: {
        lock();
        esp_err_t r = ram_mkdir(abs);
        unlock();
        return r;
    }
    }
}

esp_err_t fs_remove(const char *abs, bool recursive)
{
    const char *rest;
    char tr[210];
    abs = home_alias(abs, tr, sizeof(tr));       /* /home -> /flash/home */
    switch (classify(abs, &rest)) {
    case B_PROC:
    case B_BIN:
        return FS_ERR_RDONLY;
    case B_FLASH:
        if (strcmp(abs, "/flash") == 0 || strcmp(abs, "/flash/home") == 0) {
            return ESP_ERR_NOT_ALLOWED;
        }
        return fl_remove(abs, recursive);
    case B_RAM:
    default: {
        lock();
        esp_err_t r = ram_remove(abs, recursive);
        unlock();
        return r;
    }
    }
}

esp_err_t fs_rename(const char *from, const char *to)
{
    const char *r1, *r2;
    char t1[210], t2[210];
    from = home_alias(from, t1, sizeof(t1));
    to = home_alias(to, t2, sizeof(t2));
    backend_t b1 = classify(from, &r1), b2 = classify(to, &r2);
    if (b1 == B_PROC || b1 == B_BIN || b2 == B_PROC || b2 == B_BIN) {
        return FS_ERR_RDONLY;
    }
    if (b1 != b2) {
        return FS_ERR_XDEV;
    }
    if (b1 == B_FLASH) {
        if (!s_flash) {
            return ESP_ERR_NOT_FOUND;
        }
        return rename(from, to) == 0 ? ESP_OK : errno_to_err();
    }
    lock();
    esp_err_t r = ram_rename(from, to);
    unlock();
    return r;
}

void fs_usage(size_t *ram_used, size_t *ram_cap, uint64_t *flash_total, uint64_t *flash_free)
{
    if (ram_used) *ram_used = s_bytes;
    if (ram_cap)  *ram_cap = s_cap_bytes;
    uint64_t t = 0, f = 0;
    if (s_flash) {
        esp_vfs_fat_info("/flash", &t, &f);
    }
    if (flash_total) *flash_total = t;
    if (flash_free)  *flash_free = f;
}

void fs_print_mounts(void)
{
    printf("ramfs  on /       type ramfs  (rw)   [our code, stored in %s]\n",
           heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? "PSRAM" : "internal RAM");
    printf("proc   on /proc   type procfs (ro)   [our code, generated on demand]\n");
    printf("bin    on /bin    type binfs  (ro)   [our code, lists runnable programs]\n");
    if (s_flash) {
        printf("storage on /flash type fatfs  (rw)   [ESP-IDF FATFS + wear levelling, persistent]\n");
        printf("/home is stored in /flash/home (persistent); /tmp and /etc are RAM only\n");
    } else {
        printf("(no /flash: the storage partition is not mounted)\n");
    }
}

void fs_print_df(void)
{
    size_t ru, rc;
    uint64_t ft, ff;
    fs_usage(&ru, &rc, &ft, &ff);
    printf("%-10s %9s %9s %9s %5s  %s\n", "Filesystem", "Size", "Used", "Avail", "Use%", "Mounted on");
    printf("%-10s %8uK %8uK %8uK %4u%%  /\n", "ramfs", (unsigned)(rc / 1024), (unsigned)(ru / 1024),
           (unsigned)((rc - ru) / 1024), (unsigned)(rc ? (ru * 100 / rc) : 0));
    printf("%-10s %9s %9s %9s %5s  /proc\n", "procfs", "-", "-", "-", "-");
    printf("%-10s %9s %9s %9s %5s  /bin\n", "binfs", "-", "-", "-", "-");
    if (s_flash) {
        printf("%-10s %8uK %8uK %8uK %4u%%  /flash\n", "fatfs", (unsigned)(ft / 1024), (unsigned)((ft - ff) / 1024),
               (unsigned)(ff / 1024), (unsigned)(ft ? ((ft - ff) * 100 / ft) : 0));
    }
}

static size_t gen_mounts(char *buf, size_t cap)
{
    size_t n = 0;
    n += (size_t)snprintf(buf + n, cap - n, "ramfs / ramfs rw 0 0\nproc /proc procfs ro 0 0\nbin /bin binfs ro 0 0\n");
    if (s_flash && n < cap) {
        n += (size_t)snprintf(buf + n, cap - n, "storage /flash fatfs rw 0 0\n");
    }
    return n < cap ? n : cap - 1;
}

esp_err_t fs_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    s_lock_ipc = ipc_register("ramfs_lock", IPC_MUTEX, s_lock);

    bool have_psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
    s_cap_bytes = have_psram ? (size_t)CONFIG_MINIOS_RAMFS_MAX_KB * 1024 : 48 * 1024;

    s_root = node_new("", true);
    if (!s_root) {
        return ESP_ERR_NO_MEM;
    }
    lock();
    ram_mkdir("/home");
    ram_mkdir("/tmp");
    ram_mkdir("/etc");
    const char *host = "minios\n";
    ram_write("/etc/hostname", host, strlen(host), false);
    const char *osr = "NAME=\"MiniOS-S3\"\nVERSION=\"1.0\"\nKERNEL=\"FreeRTOS (ESP-IDF)\"\nHOME_URL=\"IIUC Operating Systems Lab\"\n";
    ram_write("/etc/os-release", osr, strlen(osr), false);
    const char *motd = "Welcome to MiniOS-S3, a Linux-style teaching OS on the ESP32-S3.\n"
                       "Try:  help | man | status | ps | ls /proc | cat /proc/meminfo | lab all\n";
    ram_write("/etc/motd", motd, strlen(motd), false);
    const char *rd = "This directory is in RAM (ramfs). Files here vanish at reboot.\n"
                     "Use /flash for files that must survive a reboot:  echo hi > /flash/note.txt\n";
    ram_write("/home/README.txt", rd, strlen(rd), false);
    unlock();

    procfs_register("mounts", gen_mounts, "mounted file systems");

#if CONFIG_MINIOS_FLASHFS
    const esp_vfs_fat_mount_config_t mc = {
        .format_if_mount_failed = true,
        .max_files = 6,
        .allocation_unit_size = 0,
    };
    esp_err_t e = esp_vfs_fat_spiflash_mount_rw_wl("/flash", "storage", &mc, &s_wl);
    if (e == ESP_OK) {
        s_flash = true;
        ESP_LOGI(TAG, "/flash mounted (FAT on wear-levelled flash)");
    } else {
        ESP_LOGW(TAG, "/flash not mounted: %s (continuing with RAM file system only)", esp_err_to_name(e));
    }
#endif

    /* Persistent home directory (see home_alias): /home is /flash/home when flash is mounted. */
    if (s_flash) {
        mkdir("/flash/home", 0777);                            /* fine if it already exists */
        struct stat hst;
        if (stat("/flash/home/README.txt", &hst) != 0) {
            const char *prd = "/home is stored on the flash chip: files here SURVIVE reboots and power loss.\n"
                              "/tmp and /etc are in RAM and are empty again after every reboot.\n";
            fs_write("/flash/home/README.txt", prd, strlen(prd), false);
        }
    }
    snprintf(s_cwd, sizeof(s_cwd), "/home");                   /* every new session starts in /home */
    return ESP_OK;
}