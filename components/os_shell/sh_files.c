/*
 * sh_files.c - Linux-style file commands on top of os_fs (our virtual file system).
 * Every command turns what you typed into an absolute path (fs_abspath) and calls the VFS.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "os_fs.h"
#include "sh_internal.h"

static void ferr(const char *cmd, const char *arg, esp_err_t e)
{
    printf("%s: %s: %s\n", cmd, arg, fs_strerror(e));
}

/* ---------------------------------------------------------------- pwd, cd */

static int cmd_pwd(int argc, char **argv) { (void)argc; (void)argv; printf("%s\n", fs_cwd()); return 0; }

static int cmd_cd(int argc, char **argv)
{
    char abs[160];
    fs_abspath(argc > 1 ? argv[1] : "/home", abs, sizeof(abs));
    esp_err_t e = fs_chdir(abs);
    if (e != ESP_OK) {
        ferr("cd", argc > 1 ? argv[1] : "/home", e);
        return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- ls */

typedef struct { fs_dirent_t *v; int n, cap; } list_t;

static bool collect(const fs_dirent_t *e, void *ctx)
{
    list_t *l = (list_t *)ctx;
    if (l->n < l->cap) {
        l->v[l->n++] = *e;
    }
    return true;
}

static int cmp_ent(const void *a, const void *b)
{
    const fs_dirent_t *x = a, *y = b;
    if (x->is_dir != y->is_dir) {
        return x->is_dir ? -1 : 1;                 /* directories first */
    }
    return strcmp(x->name, y->name);
}

static int cmd_ls(int argc, char **argv)
{
    bool longfmt = false;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-l") == 0) {
            longfmt = true;
        } else {
            path = argv[i];
        }
    }
    char abs[160];
    fs_abspath(path ? path : ".", abs, sizeof(abs));
    fs_dirent_t st;
    esp_err_t e = fs_stat(abs, &st);
    if (e != ESP_OK) {
        ferr("ls", path ? path : abs, e);
        return 1;
    }
    if (!st.is_dir) {
        printf("%s\n", st.name);
        return 0;
    }
    list_t l = { .cap = 200 };
    l.v = heap_caps_malloc(sizeof(fs_dirent_t) * (size_t)l.cap, MALLOC_CAP_8BIT);
    if (!l.v) {
        printf("ls: out of memory\n");
        return 1;
    }
    e = fs_list(abs, collect, &l);
    if (e != ESP_OK) {
        ferr("ls", path ? path : abs, e);
        heap_caps_free(l.v);
        return 1;
    }
    qsort(l.v, (size_t)l.n, sizeof(fs_dirent_t), cmp_ent);
    for (int i = 0; i < l.n; i++) {
        if (longfmt) {
            printf("%c %-6s %8u  %s%s\n", l.v[i].is_dir ? 'd' : '-', l.v[i].where, (unsigned)l.v[i].size, l.v[i].name,
                   l.v[i].is_dir ? "/" : "");
        } else {
            printf("%s%s  ", l.v[i].name, l.v[i].is_dir ? "/" : "");
        }
    }
    if (!longfmt) {
        printf("\n");
    }
    heap_caps_free(l.v);
    return 0;
}

/* ---------------------------------------------------------------- echo, touch */
static int cmd_echo(int argc, char **argv)
{
    /* echo text...            prints the text
     * echo text... > file     writes it to a file (overwrite)
     * echo text... >> file    appends it to a file                         (put spaces around > and >>) */
    int redir = -1;
    bool append = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], ">") == 0 || strcmp(argv[i], ">>") == 0) {
            redir = i;
            append = argv[i][1] == '>';
            break;
        }
    }
    char text[200];
    size_t n = 0;
    int last = redir > 0 ? redir : argc;
    for (int i = 1; i < last; i++) {
        n += (size_t)snprintf(text + n, sizeof(text) - n, "%s%s", i > 1 ? " " : "", argv[i]);
        if (n >= sizeof(text) - 2) {
            break;
        }
    }
    if (redir < 0) {
        printf("%s\n", text);
        return 0;
    }
    if (redir + 1 >= argc) {
        printf("echo: missing file name after %s\n", argv[redir]);
        return 1;
    }
    char abs[160];
    fs_abspath(argv[redir + 1], abs, sizeof(abs));
    if (n < sizeof(text) - 1) {
        text[n++] = '\n';
    }
    esp_err_t e = fs_write(abs, text, n, append);
    if (e != ESP_OK) {
        ferr("echo", argv[redir + 1], e);
        return 1;
    }
    return 0;
}

static int cmd_touch(int argc, char **argv)
{
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        char abs[160];
        fs_abspath(argv[i], abs, sizeof(abs));
        fs_dirent_t st;
        if (fs_stat(abs, &st) == ESP_OK) {
            continue;                                   /* exists: nothing to do */
        }
        esp_err_t e = fs_write(abs, "", 0, false);
        if (e != ESP_OK) {
            ferr("touch", argv[i], e);
            rc = 1;
        }
    }
    if (argc < 2) {
        printf("usage: touch <file> [file...]\n");
        return 1;
    }
    return rc;
}

/* ---------------------------------------------------------------- mkdir, rm, cp, mv */

static int cmd_mkdir(int argc, char **argv)
{
    bool parents = false;
    int rc = 0, count = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0) {
            parents = true;
            continue;
        }
        count++;
        char abs[160];
        fs_abspath(argv[i], abs, sizeof(abs));
        if (parents) {                                  /* create every missing directory on the way */
            for (char *p = abs + 1; *p; p++) {
                if (*p == '/') {
                    *p = '\0';
                    fs_mkdir(abs);
                    *p = '/';
                }
            }
        }
        esp_err_t e = fs_mkdir(abs);
        if (e != ESP_OK && !(parents && e == FS_ERR_EXISTS)) {
            ferr("mkdir", argv[i], e);
            rc = 1;
        }
    }
    if (!count) {
        printf("usage: mkdir [-p] <dir> [dir...]\n");
        return 1;
    }
    return rc;
}

static int cmd_rm(int argc, char **argv)
{
    bool rec = false;
    int rc = 0, count = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-r") == 0 || strcmp(argv[i], "-rf") == 0) {
            rec = true;
            continue;
        }
        count++;
        char abs[160];
        fs_abspath(argv[i], abs, sizeof(abs));
        fs_dirent_t st;
        esp_err_t e = fs_stat(abs, &st);
        if (e == ESP_OK && st.is_dir && !rec) {
            printf("rm: %s: Is a directory (use rm -r)\n", argv[i]);
            rc = 1;
            continue;
        }
        if (e == ESP_OK) {
            e = fs_remove(abs, rec);
        }
        if (e != ESP_OK) {
            ferr("rm", argv[i], e);
            rc = 1;
        }
    }
    if (!count) {
        printf("usage: rm [-r] <path> [path...]\n");
        return 1;
    }
    return rc;
}

static void join_name(char *out, size_t cap, const char *dir_abs, const char *src_abs)
{
    const char *base = strrchr(src_abs, '/');
    base = base ? base + 1 : src_abs;
    snprintf(out, cap, "%s%s%s", dir_abs, strcmp(dir_abs, "/") == 0 ? "" : "/", base);
}

static esp_err_t copy_file(const char *src, const char *dst)
{
    char *buf = heap_caps_malloc(1024, MALLOC_CAP_8BIT);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    size_t off = 0, got = 0;
    esp_err_t e = ESP_OK;
    bool first = true;
    do {
        e = fs_read_at(src, off, buf, 1024, &got);
        if (e != ESP_OK) {
            break;
        }
        if (got || first) {
            e = fs_write(dst, buf, got, !first);
            first = false;
            if (e != ESP_OK) {
                break;
            }
        }
        off += got;
    } while (got == 1024);
    heap_caps_free(buf);
    return e;
}

static int cmd_cp(int argc, char **argv)
{
    if (argc != 3) {
        printf("usage: cp <source-file> <destination>\n");
        return 1;
    }
    char src[160], dst[160], full[160];
    fs_abspath(argv[1], src, sizeof(src));
    fs_abspath(argv[2], dst, sizeof(dst));
    fs_dirent_t st;
    esp_err_t e = fs_stat(src, &st);
    if (e != ESP_OK) {
        ferr("cp", argv[1], e);
        return 1;
    }
    if (st.is_dir) {
        printf("cp: %s: is a directory (only single files can be copied)\n", argv[1]);
        return 1;
    }
    if (fs_stat(dst, &st) == ESP_OK && st.is_dir) {
        join_name(full, sizeof(full), dst, src);
        snprintf(dst, sizeof(dst), "%s", full);
    }
    e = copy_file(src, dst);
    if (e != ESP_OK) {
        ferr("cp", argv[2], e);
        return 1;
    }
    return 0;
}

static int cmd_mv(int argc, char **argv)
{
    if (argc != 3) {
        printf("usage: mv <source> <destination>\n");
        return 1;
    }
    char src[160], dst[160], full[160];
    fs_abspath(argv[1], src, sizeof(src));
    fs_abspath(argv[2], dst, sizeof(dst));
    fs_dirent_t st;
    if (fs_stat(src, &st) != ESP_OK) {
        ferr("mv", argv[1], ESP_ERR_NOT_FOUND);
        return 1;
    }
    bool src_dir = st.is_dir;
    if (fs_stat(dst, &st) == ESP_OK && st.is_dir) {
        join_name(full, sizeof(full), dst, src);
        snprintf(dst, sizeof(dst), "%s", full);
    }
    esp_err_t e = fs_rename(src, dst);
    if (e == FS_ERR_XDEV && !src_dir) {              /* different file systems: copy, then delete the original */
        e = copy_file(src, dst);
        if (e == ESP_OK) {
            e = fs_remove(src, false);
        }
    }
    if (e != ESP_OK) {
        ferr("mv", argv[1], e);
        return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- grep, df, mount */

static int cmd_grep(int argc, char **argv)
{
    bool number = false;
    int a = 1;
    if (argc > 1 && strcmp(argv[1], "-n") == 0) {
        number = true;
        a = 2;
    }
    if (argc - a < 2) {
        printf("usage: grep [-n] <text> <file> [file...]\n");
        return 1;
    }
    const char *pat = argv[a];
    int files = argc - a - 1;
    char *buf = heap_caps_malloc(8193, MALLOC_CAP_8BIT);
    if (!buf) {
        return 1;
    }
    int rc = 1;
    for (int f = a + 1; f < argc; f++) {
        char abs[160];
        fs_abspath(argv[f], abs, sizeof(abs));
        size_t got = 0, total = 0;
        esp_err_t e = ESP_OK;
        while (total < 8192 && (e = fs_read_at(abs, total, buf + total, 8192 - total, &got)) == ESP_OK && got) {
            total += got;
        }
        if (e != ESP_OK) {
            ferr("grep", argv[f], e);
            continue;
        }
        buf[total] = '\0';
        int ln = 0;
        for (char *line = buf, *next; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next) {
                *next++ = '\0';
            }
            ln++;
            if (strstr(line, pat)) {
                if (files > 1) printf("%s:", argv[f]);
                if (number) printf("%d:", ln);
                printf("%s\n", line);
                rc = 0;
            }
        }
    }
    heap_caps_free(buf);
    return rc;
}

static int cmd_df(int argc, char **argv)    { (void)argc; (void)argv; fs_print_df(); return 0; }
static int cmd_mount(int argc, char **argv) { (void)argc; (void)argv; fs_print_mounts(); return 0; }

void sh_register_files(void)
{
    sh_register("pwd", "print the current directory", NULL, cmd_pwd,
                MAN("pwd", "every process has a current working directory; relative paths start there", "pwd"));
    sh_register("cd", "change directory", "[dir]", cmd_cd,
                MAN("cd [dir]   (no argument = /home)", "paths: / is the root, .. is the parent, . is here",
                    "cd /proc   then   ls"));
    sh_register("ls", "list directory contents", "[-l] [path]", cmd_ls,
                MAN("ls [-l] [path]", "the VFS (virtual file system) hides four different storage back-ends behind one tree",
                    "ls /   |   ls -l /proc   |   ls /bin   |   ls /flash"));
    sh_register("cat", "show, join, number and WRITE files", "[-nbsETvA] [file...] [> out | >> out]", sh_cmd_cat,
                MAN("cat [-nbsETvA] [file...] [> out | >> out]   |   cat > file   (type text, Ctrl+D saves, Ctrl+C cancels)",
                    "stdin/stdout and redirection: > replaces a file, >> appends; no file name = read the keyboard",
                    "cat -n /etc/motd   |   cat a.txt b.txt > both.txt   |   cat >> notes.txt"));
    sh_register("echo", "print text, or write it to a file", "<text> [> file]", cmd_echo,
                MAN("echo <text>   |   echo <text> > <file>   |   echo <text> >> <file>   (spaces around > are required)",
                    "redirection: sending a command's output into a file instead of the screen",
                    "echo hello > /tmp/a.txt   then   cat /tmp/a.txt"));
    sh_register("touch", "create an empty file", "<file>...", cmd_touch,
                MAN("touch <file> [file...]", "creating a directory entry (a node) in the file system", "touch /tmp/new.txt"));
    sh_register("mkdir", "create a directory", "[-p] <dir>...", cmd_mkdir,
                MAN("mkdir [-p] <dir> [dir...]", "directories form a tree; -p creates missing parents", "mkdir -p /tmp/a/b/c"));
    sh_register("rm", "remove files or directories", "[-r] <path>...", cmd_rm,
                MAN("rm [-r] <path> [path...]", "deleting a file frees its memory back to the heap", "rm /tmp/a.txt   |   rm -r /tmp/a"));
    sh_register("cp", "copy a file", "<src> <dst>", cmd_cp,
                MAN("cp <source-file> <destination>", "copying between file systems (RAM -> flash) goes through the VFS layer",
                    "cp /etc/motd /flash/motd.txt"));
    sh_register("mv", "move or rename", "<src> <dst>", cmd_mv,
                MAN("mv <source> <destination>", "a rename inside one file system only changes the directory entry", "mv /tmp/a.txt /tmp/b.txt"));
    sh_register("grep", "find lines containing text", "[-n] <text> <file>...", cmd_grep,
                MAN("grep [-n] <text> <file> [file...]", "searching the live system files in /proc", "grep Free /proc/meminfo"));
    sh_register("df", "disk space of each file system", NULL, cmd_df,
                MAN("df", "each mounted file system has its own size and usage", "df"));
    sh_register("mount", "list mounted file systems", NULL, cmd_mount,
                MAN("mount", "mount points attach different storage back-ends to one directory tree", "mount"));
}
