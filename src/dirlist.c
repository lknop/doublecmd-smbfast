#include "dirlist.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <sys/attr.h>
#endif

#define BULK_BUFFER (256 * 1024)

struct dirlist {
    int fd;
    DIR *dir; /* only in fallback mode */
    int bulk;
    int started; /* at least one bulk call succeeded */
    char *buf, *pos;
    int left; /* entries not yet consumed in buf */
};

static void fill_from_stat(dl_entry *e, const struct stat *st)
{
    e->mode = st->st_mode;
    e->size = S_ISDIR(st->st_mode) ? 0 : (uint64_t)st->st_size;
#ifdef __APPLE__
    e->btime = st->st_birthtimespec;
    e->mtime = st->st_mtimespec;
    e->atime = st->st_atimespec;
#else
    e->btime = st->st_mtim;
    e->mtime = st->st_mtim;
    e->atime = st->st_atim;
#endif
}

/* The slow way for one entry. An entry that cannot be examined is still listed. */
static void stat_entry(int fd, dl_entry *e)
{
    struct stat st;
    if (fstatat(fd, e->name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        fill_from_stat(e, &st);
    } else {
        e->mode = S_IFREG;
        e->size = 0;
        memset(&e->btime, 0, sizeof e->btime);
        e->mtime = e->atime = e->btime;
    }
}

dirlist *dl_open(const char *path)
{
    dirlist *dl = calloc(1, sizeof *dl);
    if (!dl)
        return NULL;
    dl->fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dl->fd < 0) {
        int err = errno;
        free(dl);
        errno = err;
        return NULL;
    }
#ifdef __APPLE__
    dl->buf = malloc(BULK_BUFFER);
    dl->bulk = dl->buf != NULL;
#endif
    return dl;
}

int dl_fd(const dirlist *dl) { return dl->fd; }
int dl_is_bulk(const dirlist *dl) { return dl->bulk; }

void dl_close(dirlist *dl)
{
    if (!dl)
        return;
    if (dl->dir)
        closedir(dl->dir); /* closes its own duplicate */
    close(dl->fd);
    free(dl->buf);
    free(dl);
}

static int next_readdir(dirlist *dl, dl_entry *e)
{
    if (!dl->dir) {
        int fd = dup(dl->fd);
        if (fd < 0)
            return -1;
        dl->dir = fdopendir(fd);
        if (!dl->dir) {
            int err = errno;
            close(fd);
            errno = err;
            return -1;
        }
    }
    for (;;) {
        errno = 0;
        struct dirent *d = readdir(dl->dir);
        if (!d)
            return errno ? -1 : 0;
        if (!strcmp(d->d_name, ".") || !strcmp(d->d_name, ".."))
            continue;
        size_t n = strlen(d->d_name);
        if (n >= sizeof e->name)
            continue;
        memcpy(e->name, d->d_name, n + 1);
        stat_entry(dl->fd, e);
        return 1;
    }
}

#ifdef __APPLE__
/* enum vtype of <sys/vnode.h>, which is what ATTR_CMN_OBJTYPE returns */
static uint32_t type_bits(fsobj_type_t type)
{
    static const uint32_t bits[] = {0,       S_IFREG,  S_IFDIR, S_IFBLK,
                                    S_IFCHR, S_IFLNK, S_IFSOCK, S_IFIFO};
    return type < sizeof bits / sizeof *bits ? bits[type] : 0;
}

/* Fields are packed in the order of their bits, without padding beyond 4 bytes. */
#define TAKE(var)                       \
    do {                                \
        memcpy(&(var), p, sizeof(var)); \
        p += sizeof(var);               \
    } while (0)

static int next_bulk(dirlist *dl, dl_entry *e)
{
    while (dl->left == 0) {
        /* No ACL, UUID or extended security attributes here: for those smbfs
         * would have to ask the server about every single file. */
        struct attrlist al = {
            .bitmapcount = ATTR_BIT_MAP_COUNT,
            .commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_ERROR | ATTR_CMN_NAME |
                          ATTR_CMN_OBJTYPE | ATTR_CMN_CRTIME | ATTR_CMN_MODTIME |
                          ATTR_CMN_ACCTIME | ATTR_CMN_ACCESSMASK,
            .fileattr = ATTR_FILE_DATALENGTH,
        };
        int n;
        do
            n = getattrlistbulk(dl->fd, &al, dl->buf, BULK_BUFFER, 0);
        while (n < 0 && errno == EINTR);
        if (n < 0) {
            if (!dl->started && (errno == ENOTSUP || errno == EINVAL || errno == ENOSYS)) {
                dl->bulk = 0;
                return next_readdir(dl, e);
            }
            return -1;
        }
        dl->started = 1;
        if (n == 0)
            return 0;
        dl->left = n;
        dl->pos = dl->buf;
    }

    const char *start = dl->pos, *p = start;
    uint32_t length, error = 0, mask = 0;
    attribute_set_t got;
    fsobj_type_t type = 0;
    off_t size = 0;

    memset(e, 0, sizeof *e);
    TAKE(length);
    TAKE(got);
    if (got.commonattr & ATTR_CMN_ERROR)
        TAKE(error);
    if (got.commonattr & ATTR_CMN_NAME) {
        attrreference_t ref;
        const char *base = p;
        TAKE(ref);
        strlcpy(e->name, base + ref.attr_dataoffset, sizeof e->name);
    }
    if (got.commonattr & ATTR_CMN_OBJTYPE)
        TAKE(type);
    if (got.commonattr & ATTR_CMN_CRTIME)
        TAKE(e->btime);
    if (got.commonattr & ATTR_CMN_MODTIME)
        TAKE(e->mtime);
    if (got.commonattr & ATTR_CMN_ACCTIME)
        TAKE(e->atime);
    if (got.commonattr & ATTR_CMN_ACCESSMASK)
        TAKE(mask);
    if (got.fileattr & ATTR_FILE_DATALENGTH)
        TAKE(size);

    dl->pos += length;
    dl->left--;

    if (e->name[0] == '\0')
        return next_bulk(dl, e);
    if (error || !type_bits(type)) {
        stat_entry(dl->fd, e);
        return 1;
    }
    e->mode = (mask & 07777) | type_bits(type);
    e->size = (uint64_t)size;
    return 1;
}
#endif

int dl_next(dirlist *dl, dl_entry *e)
{
#ifdef __APPLE__
    if (dl->bulk)
        return next_bulk(dl, e);
#endif
    return next_readdir(dl, e);
}
