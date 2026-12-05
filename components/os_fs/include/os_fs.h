/*
 * os_fs - a tiny VIRTUAL FILE SYSTEM (VFS) with Linux-style paths.
 *
 *   /          RAM file system ("ramfs") written by us: directories + files stored in PSRAM.
 *              Data is lost at reboot (like /tmp). Protected by a mutex (shared resource!).
 *   /proc      virtual files generated on demand (see os_procfs.h): live system information.
 *   /bin       read-only list of the programs that `run` can start.
 *   /flash     persistent FAT file system in the flash chip (ESP-IDF's FATFS + wear levelling).
 *
 * Every shell command (ls, cat, mkdir, ...) goes through the functions below. Callers always
 * pass ABSOLUTE paths (use fs_abspath() to turn what the user typed into one).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Error codes (esp_err_t values) used by the file system, translated by fs_strerror(). */
#define FS_ERR_ISDIR        0x7F01   /* Is a directory */
#define FS_ERR_NOTDIR       0x7F02   /* Not a directory */
#define FS_ERR_EXISTS       0x7F03   /* File exists */
#define FS_ERR_NOTEMPTY     0x7F04   /* Directory not empty */
#define FS_ERR_RDONLY       0x7F05   /* Read-only file system (/proc, /bin) */
#define FS_ERR_NOSPC        0x7F06   /* No space left on device */
#define FS_ERR_XDEV         0x7F07   /* Cannot move between different file systems */
#define FS_ERR_NAMETOOLONG  0x7F08   /* File name too long */
#define FS_ERR_TOOBIG       0x7F09   /* File too large */

typedef struct {
    char   name[40];
    bool   is_dir;
    size_t size;
    char   where[8];     /* "ramfs", "proc", "bin", "flash" */
} fs_dirent_t;

typedef bool (*fs_iter_cb)(const fs_dirent_t *e, void *ctx);   /* return false to stop */

/* Programs shown in /bin (provided by os_apps so os_fs does not depend on it). */
typedef struct {
    int         (*count)(void);
    const char *(*name)(int index);
    const char *(*desc)(int index);
} fs_bin_provider_t;

esp_err_t   fs_init(void);
void        fs_set_bin_provider(const fs_bin_provider_t *p);
bool        fs_flash_mounted(void);

const char *fs_cwd(void);
esp_err_t   fs_chdir(const char *abs);
void        fs_abspath(const char *in, char *out, size_t cap);

esp_err_t   fs_stat(const char *abs, fs_dirent_t *e);
esp_err_t   fs_list(const char *abs, fs_iter_cb cb, void *ctx);
esp_err_t   fs_read_at(const char *abs, size_t offset, char *buf, size_t cap, size_t *got);
esp_err_t   fs_write(const char *abs, const void *data, size_t len, bool append);
esp_err_t   fs_mkdir(const char *abs);
esp_err_t   fs_remove(const char *abs, bool recursive);
esp_err_t   fs_rename(const char *from, const char *to);

const char *fs_strerror(esp_err_t e);                    /* "No such file or directory", ... */
void        fs_usage(size_t *ram_used, size_t *ram_cap, uint64_t *flash_total, uint64_t *flash_free);
void        fs_print_mounts(void);
void        fs_print_df(void);

#ifdef __cplusplus
}
#endif
