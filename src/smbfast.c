/* SMB Fast: a Double Commander file system plugin for network volumes. macOS
 * mounts them; the plugin lists them with getattrlistbulk() instead of one
 * lookup per file, and can connect to servers and remember the shares.
 *
 * Plugin paths look like "/share @ server/dir/file" and map to
 * "/Volumes/share/dir/file". */
#include "dirlist.h"
#include "mount.h"
#include "wfx.h"

#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <copyfile.h>
#include <sys/attr.h>
#include <sys/mount.h>
#endif

#define EXPORT __attribute__((visibility("default")))
#define PATH_BUF 4096
#define COPY_BUFFER (1024 * 1024)

extern char **environ;

static int plugin_nr;
static tProgressProcW progress_proc;
static tRequestProcW request_proc;

#define CONNECT_ENTRY "<Connect to server...>"

/* ---------- UTF-8 <-> UTF-16 ---------- */

/* Both return 0, or -1 if the result does not fit. Bad input becomes U+FFFD. */
static int to_utf8(const WCHAR *in, char *out, size_t cap)
{
    size_t n = 0;
    while (*in) {
        uint32_t c = *in++;
        if (c >= 0xD800 && c < 0xDC00 && *in >= 0xDC00 && *in < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (*in++ - 0xDC00u);
        else if (c >= 0xD800 && c < 0xE000)
            c = 0xFFFD;
        size_t len = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (n + len >= cap)
            return -1;
        if (len == 1) {
            out[n++] = (char)c;
        } else {
            static const unsigned char lead[] = {0, 0, 0xC0, 0xE0, 0xF0};
            out[n++] = (char)(lead[len] | (c >> (6 * (len - 1))));
            for (size_t i = len - 1; i-- > 0;)
                out[n++] = (char)(0x80 | ((c >> (6 * i)) & 0x3F));
        }
    }
    out[n] = 0;
    return 0;
}

static int to_utf16(const char *str, WCHAR *out, size_t cap)
{
    const unsigned char *in = (const unsigned char *)str;
    size_t n = 0;
    while (*in) {
        uint32_t c = *in++;
        int more = c < 0x80 ? 0 : c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
        if (more < 0) {
            c = 0xFFFD;
        } else if (more) {
            c &= 0x3Fu >> more;
            for (; more; more--) {
                if ((*in & 0xC0) != 0x80) {
                    c = 0xFFFD;
                    break;
                }
                c = (c << 6) | (*in++ & 0x3F);
            }
        }
        if (n + (c >= 0x10000 ? 2 : 1) >= cap)
            return -1;
        if (c >= 0x10000) {
            c -= 0x10000;
            out[n++] = (WCHAR)(0xD800 + ((c >> 10) & 0x3FF));
            out[n++] = (WCHAR)(0xDC00 + (c & 0x3FF));
        } else {
            out[n++] = (WCHAR)c;
        }
    }
    out[n] = 0;
    return 0;
}

/* ---------- time ---------- */

#define EPOCH_DIFF 11644473600LL /* seconds between 1601 and 1970 */

static FILETIME to_filetime(struct timespec ts)
{
    int64_t t = ((int64_t)ts.tv_sec + EPOCH_DIFF) * 10000000 + ts.tv_nsec / 100;
    if (t < 0)
        t = 0;
    return (FILETIME){(DWORD)t, (DWORD)((uint64_t)t >> 32)};
}

/* 0 if there is no time to set. */
static int from_filetime(const FILETIME *ft, struct timespec *ts)
{
    if (!ft || ft->dwHighDateTime == 0xFFFFFFFFu)
        return 0;
    int64_t t = (int64_t)(((uint64_t)ft->dwHighDateTime << 32) | ft->dwLowDateTime);
    ts->tv_sec = (time_t)(t / 10000000 - EPOCH_DIFF);
    ts->tv_nsec = (long)(t % 10000000 * 100);
    return 1;
}

/* ---------- mounted shares ---------- */

typedef struct {
    char name[MAX_PATH]; /* shown in the plugin root */
    char path[1024];     /* mount point; empty if remembered, but not mounted now */
    char from[1024];     /* "//user@server/share", percent-encoded */
} share;

/* "//user@nas._smb._tcp.local/share" -> "nas" */
static void server_name(const char *from, char *out, size_t cap)
{
    while (*from == '/')
        from++;
    size_t len = strcspn(from, "/");
    for (size_t i = len; i-- > 0;)
        if (from[i] == '@') {
            from += i + 1;
            len -= i + 1;
            break;
        }
    static const char *const suffix[] = {"._smb._tcp.local", ".local"};
    for (size_t i = 0; i < 2; i++) {
        size_t s = strlen(suffix[i]);
        if (len > s && !memcmp(from + len - s, suffix[i], s)) {
            len -= s;
            break;
        }
    }
    snprintf(out, cap, "%.*s", (int)len, from);
    for (char *p = out; *p; p++) /* a slash cannot be part of a name */
        if (*p == '/')
            *p = '_';
}

static void percent_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        unsigned v;
        char hex[3] = {s[1], s[1] ? s[2] : 0, 0};
        if (*s == '%' && strspn(hex, "0123456789abcdefABCDEF") == 2 &&
            sscanf(hex, "%2x", &v) == 1 && v && v != '/') {
            *o++ = (char)v;
            s += 2;
        } else {
            *o++ = *s;
        }
    }
    *o = 0;
}

/* mountpoint is NULL for a share which is not mounted. */
static void add_share(share **list, int *count, const char *from, const char *mountpoint)
{
    share *grown = realloc(*list, (size_t)(*count + 1) * sizeof **list);
    if (!grown)
        return;
    *list = grown;
    share *s = &grown[*count];
    const char *base = strrchr(mountpoint ? mountpoint : from, '/');
    char server[128], label[1024];
    server_name(from, server, sizeof server);
    snprintf(label, sizeof label, "%.1000s", base ? base + 1 : from);
    if (!mountpoint)
        percent_decode(label);
    snprintf(s->path, sizeof s->path, "%s", mountpoint ? mountpoint : "");
    snprintf(s->from, sizeof s->from, "%s", from);
    /* The server is not only informative. Double Commander goes to the local
     * directory if a path returned by the plugin happens to exist on the disk, which
     * a plain "/Users" would. */
    snprintf(s->name, sizeof s->name, "%.120s @ %.100s", label, server);
    size_t len = strlen(s->name);
    for (int i = 0, n = 2; i < *count; i++)
        if (!strcmp(grown[i].name, s->name)) {
            snprintf(s->name + len, 16, " (%d)", n++);
            i = -1; /* check the new name against all of them */
        }
    ++*count;
}

/* What is mounted now. Never blocks on a server that does not answer.
 * Caller frees *list. */
static int get_mounted(share **list)
{
    int count = 0;
    *list = NULL;
#ifdef WFX_TESTING
    /* "from=mountpoint" lines, instead of the real mounts */
    const char *fake = getenv("WFX_TEST_MOUNTS");
    if (fake) {
        char *copy = strdup(fake), *save = NULL;
        for (char *l = strtok_r(copy, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
            char *eq = strchr(l, '=');
            *eq = 0;
            add_share(list, &count, l, eq + 1);
        }
        free(copy);
        return count;
    }
#endif
#ifdef __APPLE__
    int n = getfsstat(NULL, 0, MNT_NOWAIT);
    if (n <= 0)
        return 0;
    n += 8; /* something may get mounted in between */
    struct statfs *fs = calloc((size_t)n, sizeof *fs);
    if (!fs)
        return 0;
    n = getfsstat(fs, n * (int)sizeof *fs, MNT_NOWAIT);
    for (int i = 0; i < n; i++) {
        const char *t = fs[i].f_fstypename;
        if (!strcmp(t, "smbfs") || !strcmp(t, "afpfs") || !strcmp(t, "nfs") ||
            !strcmp(t, "webdav"))
            add_share(list, &count, fs[i].f_mntfromname, fs[i].f_mntonname);
    }
    free(fs);
#endif
    return count;
}

/* ---------- remembered shares ---------- */

/* One "smb://user@server/share" per line, next to Double Commander's wfx.ini.
 * Passwords are not here: macOS keeps them in the Keychain. */
static char saved_file[MAX_PATH + 16];
static pthread_mutex_t saved_lock = PTHREAD_MUTEX_INITIALIZER;

EXPORT void FsSetDefaultParams(FsDefaultParamStruct *dps)
{
    const char *slash = strrchr(dps->DefaultIniName, '/');
    if (slash)
        snprintf(saved_file, sizeof saved_file, "%.*s/smbfast.txt",
                 (int)(slash - dps->DefaultIniName), dps->DefaultIniName);
}

static int is_same_share(const char *a, const char *b) { return !strcasecmp(a, b); }

/* Appends the remembered shares which are not in the list yet. */
static void add_saved(share **list, int *count)
{
    char line[1100];
    pthread_mutex_lock(&saved_lock);
    FILE *f = saved_file[0] ? fopen(saved_file, "re") : NULL;
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (strncmp(line, "smb://", 6))
            continue;
        int known = 0;
        for (int i = 0; i < *count; i++)
            known |= is_same_share((*list)[i].from, line + 4);
        if (!known)
            add_share(list, count, line + 4, NULL);
    }
    if (f)
        fclose(f);
    pthread_mutex_unlock(&saved_lock);
}

/* Adds a share to the file, or removes it. Returns whether it worked. */
static int save_share(const char *from, int keep)
{
    char line[1100], tmp[sizeof saved_file + 8];
    if (!saved_file[0])
        return 0;
    snprintf(tmp, sizeof tmp, "%s.new", saved_file);
    pthread_mutex_lock(&saved_lock);
    FILE *in = fopen(saved_file, "re"), *out = fopen(tmp, "we");
    int found = 0, ok = out != NULL;
    while (ok && in && fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        int same = !strncmp(line, "smb:", 4) && is_same_share(line + 4, from);
        found |= same;
        if (line[0] && (keep || !same))
            fprintf(out, "%s\n", line);
    }
    if (ok && keep && !found)
        fprintf(out, "smb:%s\n", from);
    if (in)
        fclose(in);
    if (out)
        {
        ok = !ferror(out);
        ok = fclose(out) == 0 && ok;
    }
    ok = ok && (keep || found) && rename(tmp, saved_file) == 0;
    if (!ok)
        unlink(tmp);
    pthread_mutex_unlock(&saved_lock);
    return ok;
}

static int get_shares(share **list)
{
    int count = get_mounted(list);
    add_saved(list, &count);
    return count;
}

/* P_OFFLINE: a remembered share which is not mounted; out gets its "from". */
typedef enum { P_BAD = -1, P_ROOT, P_SHARE, P_INSIDE, P_OFFLINE } path_kind;

/* Plugin path -> real path. */
static path_kind resolve(const WCHAR *remote, char *out, size_t cap)
{
    char p[PATH_BUF];
    if (to_utf8(remote, p, sizeof p) != 0 || p[0] != '/') {
        errno = ENAMETOOLONG;
        return P_BAD;
    }
    size_t len = strlen(p);
    while (len > 1 && p[len - 1] == '/')
        p[--len] = 0;
    if (len == 1)
        return P_ROOT;
    for (const char *c = p; (c = strstr(c, "/..")); c += 3)
        if (c[3] == '/' || c[3] == 0) {
            errno = EINVAL;
            return P_BAD;
        }

    size_t n = strcspn(p + 1, "/");
    const char *rest = p + 1 + n;
    share *list;
    int count = get_shares(&list);
    path_kind kind = P_BAD;
    errno = ENOENT;
    for (int i = 0; i < count; i++) {
        if (strlen(list[i].name) != n || memcmp(list[i].name, p + 1, n))
            continue;
        if (!list[i].path[0]) {
            errno = ENOTCONN;
            if (!*rest && (size_t)snprintf(out, cap, "%s", list[i].from) < cap)
                kind = P_OFFLINE;
        } else if ((size_t)snprintf(out, cap, "%s%s", list[i].path, rest) >= cap)
            errno = ENAMETOOLONG;
        else
            kind = *rest ? P_INSIDE : P_SHARE;
        break;
    }
    int err = errno;
    free(list);
    errno = err;
    return kind;
}

/* For operations that must never touch a share itself, only its content. */
static int resolve_inside(const WCHAR *remote, char *out, size_t cap)
{
    return resolve(remote, out, cap) == P_INSIDE;
}

/* ---------- listing ---------- */

typedef struct {
    dirlist *dir;  /* a directory... */
    share *shares; /* ...or the plugin root */
    int count, next;
} find;

static int find_entry(find *f, WIN32_FIND_DATAW *fd)
{
    memset(fd, 0, sizeof *fd);
    if (!f->dir) {
        if (f->next > f->count)
            return 0;
        /* Not marked as directories, the same as connections of the FTP plugin:
         * otherwise "Delete" in the plugin root would empty the whole share. */
        fd->dwFileAttributes = FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_VIRTUAL;
        fd->ftCreationTime = fd->ftLastAccessTime = fd->ftLastWriteTime =
            (FILETIME){0xFFFFFFFEu, 0xFFFFFFFFu};
        to_utf16(f->next ? f->shares[f->next - 1].name : CONNECT_ENTRY, fd->cFileName, MAX_PATH);
        f->next++;
        return 1;
    }

    dl_entry e;
    int r;
    do {
        r = dl_next(f->dir, &e);
        if (r <= 0)
            return r;
    } while (to_utf16(e.name, fd->cFileName, MAX_PATH) != 0);

    int is_dir = S_ISDIR(e.mode);
    if (S_ISLNK(e.mode)) {
        struct stat st;
        is_dir = fstatat(dl_fd(f->dir), e.name, &st, 0) == 0 && S_ISDIR(st.st_mode);
    }
    fd->dwFileAttributes = FILE_ATTRIBUTE_UNIX_MODE | (is_dir ? FILE_ATTRIBUTE_DIRECTORY : 0);
    fd->dwReserved0 = e.mode;
    if (!is_dir) {
        fd->nFileSizeLow = (DWORD)e.size;
        fd->nFileSizeHigh = (DWORD)(e.size >> 32);
    }
    fd->ftCreationTime = to_filetime(e.btime);
    fd->ftLastAccessTime = to_filetime(e.atime);
    fd->ftLastWriteTime = to_filetime(e.mtime);
    return 1;
}

static void find_free(find *f)
{
    dl_close(f->dir);
    free(f->shares);
    free(f);
}

EXPORT HANDLE FsFindFirstW(WCHAR *Path, WIN32_FIND_DATAW *FindData)
{
    char path[PATH_BUF];
    path_kind kind = resolve(Path, path, sizeof path);
    if (kind == P_BAD || kind == P_OFFLINE)
        return INVALID_HANDLE_VALUE;
    find *f = calloc(1, sizeof *f);
    if (!f)
        return INVALID_HANDLE_VALUE;
    int r = -1;
    if (kind == P_ROOT)
        f->count = get_shares(&f->shares);
    else
        f->dir = dl_open(path);
    if (kind == P_ROOT || f->dir)
        r = find_entry(f, FindData);
    if (r == 1)
        return f;
    int err = r == 0 ? ERROR_NO_MORE_FILES : errno;
    find_free(f);
    errno = err;
    return INVALID_HANDLE_VALUE;
}

EXPORT BOOL FsFindNextW(HANDLE Hdl, WIN32_FIND_DATAW *FindData)
{
    return find_entry(Hdl, FindData) == 1;
}

EXPORT int FsFindClose(HANDLE Hdl)
{
    if (Hdl && Hdl != INVALID_HANDLE_VALUE)
        find_free(Hdl);
    return 0;
}

/* ---------- copying ---------- */

static int same_file(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int report_progress(const WCHAR *src, const WCHAR *dst, int percent)
{
    return progress_proc ? progress_proc(plugin_nr, (WCHAR *)src, (WCHAR *)dst, percent) : 0;
}

static int copy_data(int in, int out, uint64_t total, const WCHAR *wsrc, const WCHAR *wdst)
{
    char *buf = malloc(COPY_BUFFER);
    if (!buf)
        return FS_FILE_READERROR;
    int res = FS_FILE_OK;
    uint64_t done = 0;
    if (report_progress(wsrc, wdst, 0))
        res = FS_FILE_USERABORT;
    while (res == FS_FILE_OK) {
        ssize_t n = read(in, buf, COPY_BUFFER);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            res = FS_FILE_READERROR;
        if (n <= 0)
            break;
        for (ssize_t off = 0; off < n;) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0) {
                res = FS_FILE_WRITEERROR;
                break;
            }
            off += w;
        }
        done += (uint64_t)n;
        int percent = total && done < total ? (int)(done * 100 / total) : 100;
        if (res == FS_FILE_OK && report_progress(wsrc, wdst, percent))
            res = FS_FILE_USERABORT;
    }
    free(buf);
    return res;
}

/* Writes to a temporary file next to the target and renames it at the end, so
 * a failed or cancelled copy leaves an existing target as it was. */
static int copy_file(const char *src, const char *dst, int flags, const WCHAR *wsrc,
                     const WCHAR *wdst)
{
    if (flags & FS_COPYFLAGS_RESUME)
        return FS_FILE_NOTSUPPORTED;

    int in = open(src, O_RDONLY | O_NONBLOCK | O_CLOEXEC); /* do not hang on a FIFO */
    if (in < 0)
        return errno == ENOENT ? FS_FILE_NOTFOUND : FS_FILE_READERROR;
    struct stat ss, ds;
    int res = FS_FILE_OK;
    int exists = stat(dst, &ds) == 0;
    if (fstat(in, &ss) != 0)
        res = FS_FILE_READERROR;
    else if (!S_ISREG(ss.st_mode))
        res = FS_FILE_NOTSUPPORTED;
    else if (exists && (same_file(&ss, &ds) || !S_ISREG(ds.st_mode)))
        res = FS_FILE_WRITEERROR; /* the same file through /Volumes, or a directory */
    else if (exists && !(flags & FS_COPYFLAGS_OVERWRITE))
        res = FS_FILE_EXISTS;

    char tmp[PATH_BUF + 64];
    int out = -1;
    if (res == FS_FILE_OK) {
        static atomic_uint serial;
        const char *slash = strrchr(dst, '/');
        int dir_len = slash ? (int)(slash - dst) + 1 : 0;
        snprintf(tmp, sizeof tmp, "%.*s.dcsmb-%ld-%u.part", dir_len, dst, (long)getpid(),
                 atomic_fetch_add(&serial, 1));
        out = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
        if (out < 0)
            res = FS_FILE_WRITEERROR;
    }
    if (out < 0) {
        close(in);
        return res;
    }

    res = copy_data(in, out, (uint64_t)ss.st_size, wsrc, wdst);
#ifdef __APPLE__
    /* Finder tags, resource fork... Not every server can store them. That is
     * no reason to fail a copy, but it is one not to delete the original. */
    if (res == FS_FILE_OK && fcopyfile(in, out, NULL, COPYFILE_XATTR) != 0 &&
        (flags & FS_COPYFLAGS_MOVE))
        res = FS_FILE_WRITEERROR;
#endif
    if (exists)
        (void)fchmod(out, ds.st_mode & 07777);
    close(in);
    if (close(out) != 0 && res == FS_FILE_OK) /* late errors of network writes */
        res = FS_FILE_WRITEERROR;

    if (res == FS_FILE_OK) {
        struct stat ts;
        struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}};
#ifdef __APPLE__
        times[1] = ss.st_mtimespec;
#else
        times[1] = ss.st_mtim;
#endif
        (void)utimensat(AT_FDCWD, tmp, times, 0);
        if (!exists && lstat(dst, &ts) == 0)
            res = FS_FILE_EXISTS; /* appeared in the meantime */
        else if (rename(tmp, dst) != 0)
            res = FS_FILE_WRITEERROR;
    }
    if (res != FS_FILE_OK)
        unlink(tmp);
    else if ((flags & FS_COPYFLAGS_MOVE) && unlink(src) != 0)
        res = FS_FILE_WRITEERROR;
    return res;
}

EXPORT int FsGetFileW(WCHAR *RemoteName, WCHAR *LocalName, int CopyFlags, void *ri)
{
    (void)ri;
    char src[PATH_BUF], dst[PATH_BUF];
    if (!resolve_inside(RemoteName, src, sizeof src))
        return FS_FILE_NOTFOUND;
    if (to_utf8(LocalName, dst, sizeof dst) != 0)
        return FS_FILE_WRITEERROR;
    return copy_file(src, dst, CopyFlags, RemoteName, LocalName);
}

EXPORT int FsPutFileW(WCHAR *LocalName, WCHAR *RemoteName, int CopyFlags)
{
    char src[PATH_BUF], dst[PATH_BUF];
    if (to_utf8(LocalName, src, sizeof src) != 0)
        return FS_FILE_NOTFOUND;
    if (!resolve_inside(RemoteName, dst, sizeof dst))
        return FS_FILE_WRITEERROR;
    return copy_file(src, dst, CopyFlags, LocalName, RemoteName);
}

EXPORT int FsRenMovFileW(WCHAR *OldName, WCHAR *NewName, BOOL Move, BOOL OverWrite, void *ri)
{
    (void)ri;
    char src[PATH_BUF], dst[PATH_BUF];
    if (!resolve_inside(OldName, src, sizeof src))
        return FS_FILE_NOTFOUND;
    if (!resolve_inside(NewName, dst, sizeof dst))
        return FS_FILE_WRITEERROR;
    int flags = OverWrite ? FS_COPYFLAGS_OVERWRITE : 0;
    if (!Move)
        return copy_file(src, dst, flags, OldName, NewName);

    struct stat ss, ds;
    if (lstat(src, &ss) != 0)
        return FS_FILE_NOTFOUND;
    /* The same file is not a conflict: "readme" -> "README" */
    if (!OverWrite && lstat(dst, &ds) == 0 && !same_file(&ss, &ds))
        return FS_FILE_EXISTS;
    if (report_progress(OldName, NewName, 0))
        return FS_FILE_USERABORT;
    if (rename(src, dst) == 0) {
        report_progress(OldName, NewName, 100);
        return FS_FILE_OK;
    }
    if (errno != EXDEV)
        return FS_FILE_WRITEERROR;
    if (!S_ISREG(ss.st_mode)) /* Double Commander walks through directories itself */
        return FS_FILE_NOTSUPPORTED;
    return copy_file(src, dst, flags | FS_COPYFLAGS_MOVE, OldName, NewName);
}

/* ---------- other operations ---------- */

EXPORT BOOL FsDeleteFileW(WCHAR *RemoteName)
{
    char path[PATH_BUF];
    path_kind kind = resolve(RemoteName, path, sizeof path);
    if (kind == P_OFFLINE) /* forget it */
        return save_share(path, 0);
    return kind == P_INSIDE && unlink(path) == 0;
}

EXPORT BOOL FsRemoveDirW(WCHAR *RemoteName)
{
    char path[PATH_BUF];
    return resolve_inside(RemoteName, path, sizeof path) && rmdir(path) == 0;
}

EXPORT BOOL FsMkDirW(WCHAR *RemoteDir)
{
    char path[PATH_BUF];
    struct stat st;
    if (!resolve_inside(RemoteDir, path, sizeof path))
        return 0;
    /* Copying a directory over an existing one has to succeed here */
    return mkdir(path, 0777) == 0 ||
           (errno == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

EXPORT BOOL FsSetTimeW(WCHAR *RemoteName, FILETIME *Creation, FILETIME *Access, FILETIME *Write)
{
    char path[PATH_BUF];
    if (!resolve_inside(RemoteName, path, sizeof path))
        return 0;
    struct timespec t[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_nsec = UTIME_OMIT}}, created;
    int any = from_filetime(Access, &t[0]) | from_filetime(Write, &t[1]);
    if (any && utimensat(AT_FDCWD, path, t, 0) != 0)
        return 0;
    if (from_filetime(Creation, &created)) {
#ifdef __APPLE__
        struct attrlist al = {.bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_CRTIME};
        return setattrlist(path, &al, &created, sizeof created, 0) == 0;
#else
        return 0;
#endif
    }
    return 1;
}

static int open_with_default_app(char *path)
{
    char *argv[] = {"open", path, NULL};
    pid_t pid;
    int status;
    if (posix_spawn(&pid, "/usr/bin/open", NULL, NULL, argv, environ) != 0)
        return FS_EXEC_ERROR;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            return FS_EXEC_OK; /* the host reaped it */
    return status == 0 ? FS_EXEC_OK : FS_EXEC_ERROR;
}

/* ---------- connecting ---------- */

static void message(const char *text)
{
    WCHAR title[32], body[1024], none[2] = {0};
    if (request_proc && !to_utf16("SMB Fast", title, 32) && !to_utf16(text, body, 1024))
        request_proc(plugin_nr, RT_MsgOK, title, body, none, 1);
}

/* "nas/my docs", "\\\\nas\\my docs" -> "smb://nas/my%20docs". Percent signs are kept,
 * so an address copied from elsewhere stays correct. */
static int make_url(const char *in, char *out, size_t cap)
{
    while (*in == ' ')
        in++;
    size_t len = strlen(in), n = 0;
    while (len && in[len - 1] == ' ')
        len--;
    if (!strstr(in, "://")) {
        while (len && (*in == '/' || *in == '\\'))
            in++, len--;
        n = (size_t)snprintf(out, cap, "smb://");
    }
    if (!len)
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)(in[i] == '\\' ? '/' : in[i]);
        if (n + 4 > cap)
            return 0;
        if (c <= ' ' || c >= 0x7F || strchr("\"<>^`{|}#?", c))
            n += (size_t)snprintf(out + n, cap - n, "%%%02X", c);
        else
            out[n++] = (char)c;
    }
    out[n] = 0;
    return 1;
}

/* Mounts url and points RemoteName at the share. */
static int connect_to(const char *url, WCHAR *RemoteName)
{
    char mountpoint[1024], text[512];
    int err = mount_url(url, mountpoint, sizeof mountpoint);
    if (err == ECANCELED || err == -128) /* userCanceledErr */
        return FS_EXEC_OK;
    if (err == 0 || err == EEXIST) {
        share *list;
        int count = get_mounted(&list), res = FS_EXEC_OK;
        for (int i = 0; i < count; i++) {
            if (mountpoint[0] ? strcmp(list[i].path, mountpoint)
                              : strncmp(url, "smb:", 4) || !is_same_share(list[i].from, url + 4))
                continue;
            char name[MAX_PATH + 1];
            snprintf(name, sizeof name, "/%s", list[i].name);
            if (!strncmp(url, "smb:", 4))
                save_share(list[i].from, 1);
            if (to_utf16(name, RemoteName, MAX_PATH) == 0)
                res = FS_EXEC_SYMLINK;
            break;
        }
        free(list);
        return res; /* not found: the list of shares gets refreshed anyway */
    }
    snprintf(text, sizeof text, "Cannot connect to %.300s\n%s (%d)", url,
             err > 0 ? strerror(err) : "The system refused the connection", err);
    message(text);
    return FS_EXEC_OK; /* already reported */
}

static int ask_and_connect(WCHAR *RemoteName)
{
    WCHAR title[32], text[128], answer[MAX_PATH] = {0};
    char in[MAX_PATH * 3], url[MAX_PATH * 9 + 16];
    if (!request_proc)
        return FS_EXEC_ERROR;
    to_utf16("SMB Fast", title, 32);
    to_utf16("Server address, for example nas/documents:", text, 128);
    if (!request_proc(plugin_nr, RT_URL, title, text, answer, MAX_PATH - 1) ||
        to_utf8(answer, in, sizeof in) != 0 || !make_url(in, url, sizeof url))
        return FS_EXEC_OK;
    return connect_to(url, RemoteName);
}

/* RemoteName has room for MAX_PATH characters. */
EXPORT int FsExecuteFileW(HWND MainWin, WCHAR *RemoteName, WCHAR *Verb)
{
    (void)MainWin;
    char path[PATH_BUF], verb[256];
    if (to_utf8(Verb, verb, sizeof verb) != 0)
        return FS_EXEC_ERROR;
    if (!strcmp(verb, "open") && to_utf8(RemoteName, path, sizeof path) == 0 &&
        !strcmp(path, "/" CONNECT_ENTRY))
        return ask_and_connect(RemoteName);
    path_kind kind = resolve(RemoteName, path, sizeof path);
    if (kind == P_OFFLINE && !strcmp(verb, "open")) {
        char url[PATH_BUF + 8];
        snprintf(url, sizeof url, "smb:%s", path);
        return connect_to(url, RemoteName);
    }
    if (kind != P_SHARE && kind != P_INSIDE)
        return FS_EXEC_ERROR;
    if (!strcmp(verb, "open")) {
        struct stat st;
        if (kind == P_SHARE)
            return FS_EXEC_SYMLINK; /* enter RemoteName */
        if (stat(path, &st) != 0)
            return FS_EXEC_ERROR;
        return S_ISDIR(st.st_mode) ? FS_EXEC_SYMLINK : open_with_default_app(path);
    }
    if (!strncmp(verb, "chmod ", 6) && kind == P_INSIDE) {
        char *end;
        unsigned long mode = strtoul(verb + 6, &end, 8);
        if (end == verb + 6 || *end || mode > 07777)
            return FS_EXEC_ERROR;
        return chmod(path, (mode_t)mode) == 0 ? FS_EXEC_OK : FS_EXEC_ERROR;
    }
    return FS_EXEC_ERROR;
}

/* The files are reachable as local ones, so that viewing, editing and external
 * tools work on them directly, without a temporary copy. */
EXPORT BOOL FsLinksToLocalFiles(void) { return 1; }

EXPORT BOOL FsGetLocalNameW(WCHAR *RemoteName, int maxlen)
{
    char path[PATH_BUF];
    WCHAR local[MAX_PATH];
    path_kind kind = resolve(RemoteName, path, sizeof path);
    if ((kind != P_SHARE && kind != P_INSIDE) || to_utf16(path, local, MAX_PATH) != 0)
        return 0;
    size_t n = 0;
    while (local[n])
        n++;
    if (maxlen <= 0 || n >= (size_t)maxlen)
        return 0;
    memcpy(RemoteName, local, (n + 1) * sizeof *local);
    return 1;
}

EXPORT int FsInitW(int PluginNr, tProgressProcW pProgress, tLogProcW pLog, tRequestProcW pRequest)
{
    (void)pLog;
    plugin_nr = PluginNr;
    progress_proc = pProgress;
    request_proc = pRequest;
    return 0;
}

EXPORT void FsGetDefRootName(char *DefRootName, int maxlen)
{
    snprintf(DefRootName, (size_t)maxlen, "SMB Fast");
}

EXPORT int FsGetBackgroundFlags(void)
{
    return BG_DOWNLOAD | BG_UPLOAD | BG_LIST | BG_EXECUTE;
}
