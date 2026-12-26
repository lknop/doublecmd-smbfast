/* Directory enumeration that gets names and metadata together. */
#ifndef DIRLIST_H
#define DIRLIST_H

#include <stdint.h>
#include <time.h>

typedef struct {
    char name[1024];
    uint32_t mode; /* like st_mode, including the file type */
    uint64_t size;
    struct timespec btime, mtime, atime;
} dl_entry;

typedef struct dirlist dirlist;

/* NULL and errno on failure. */
dirlist *dl_open(const char *path);
/* 1: entry filled in, 0: end of directory, -1: error (errno). Skips "." and "..". */
int dl_next(dirlist *dl, dl_entry *e);
/* Descriptor of the directory, for *at() calls. */
int dl_fd(const dirlist *dl);
/* Whether getattrlistbulk() is being used, not the readdir()+fstatat() fallback. */
int dl_is_bulk(const dirlist *dl);
void dl_close(dirlist *dl);

#endif
