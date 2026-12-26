/* Shows where the time goes when a directory is listed.
 *
 *   smbbench bulk DIR   what the plugin does: getattrlistbulk()
 *   smbbench dc DIR     what Double Commander does on a mounted share
 *
 * smbfs caches listings for up to a minute, so that a second run on the same
 * directory measures the cache. Wait 65 seconds in between, or use --wait. */
#include "dirlist.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <sys/xattr.h>
#endif

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void line(const char *what, double ms, size_t calls)
{
    printf("  %-44s %9.1f ms %7zu x %8.3f ms\n", what, ms, calls, calls ? ms / calls : 0);
}

static int bench_bulk(const char *path)
{
    double t = now();
    dirlist *dl = dl_open(path);
    if (!dl) {
        perror(path);
        return 1;
    }
    dl_entry e;
    size_t n = 0;
    int r;
    while ((r = dl_next(dl, &e)) == 1)
        n++;
    int bulk = dl_is_bulk(dl);
    dl_close(dl);
    if (r < 0) {
        perror(path);
        return 1;
    }
    line(bulk ? "getattrlistbulk, everything" : "readdir+lstat (no bulk support)", now() - t, n);
    return 0;
}

typedef struct {
    char *name;
    int is_dir;
} item;

static int bench_dc(const char *path)
{
    double t0 = now(), t = t0;
    DIR *d = opendir(path);
    if (!d) {
        perror(path);
        return 1;
    }
    item *items = NULL;
    size_t n = 0, cap = 0, dirs = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (n == cap && !(items = realloc(items, (cap = cap ? cap * 2 : 256) * sizeof *items)))
            abort();
        items[n].is_dir = 0;
        items[n++].name = strdup(de->d_name);
    }
    line("readdir", now() - t, n);

    char full[4096];
    t = now();
    for (size_t i = 0; i < n; i++) {
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", path, items[i].name);
        if (lstat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            items[i].is_dir = 1;
            dirs++;
        }
    }
    line("lstat, each entry", now() - t, n);
    (void)dirs;

#ifdef __APPLE__
    /* TDarwinFilePropertyUtil.getSpecificProperty: for each folder before the
     * list appears (to sort packages as files), for a file when it is drawn */
    for (int pass = 1; pass >= 0; pass--) {
        t = now();
        for (size_t i = 0; i < n; i++) {
            if (items[i].is_dir != pass)
                continue;
            snprintf(full, sizeof full, "%s/%s", path, items[i].name);
            CFURLRef url = CFURLCreateFromFileSystemRepresentation(
                NULL, (const UInt8 *)full, (CFIndex)strlen(full), pass);
            if (!url)
                continue;
            CFTypeRef v = NULL;
            if (CFURLCopyResourcePropertyForKey(url, kCFURLTagNamesKey, &v, NULL) && v)
                CFRelease(v);
            v = NULL;
            if (CFURLCopyResourcePropertyForKey(url, kCFURLIsPackageKey, &v, NULL) && v)
                CFRelease(v);
            CFRelease(url);
        }
        line(pass ? "Finder tags + is package, each folder" : "Finder tags + is package, each file",
             now() - t, pass ? dirs : n - dirs);
    }
    /* TDarwinFileUtil.getUniqueIcon */
    t = now();
    for (size_t i = 0; i < n; i++) {
        char info[32];
        snprintf(full, sizeof full, "%s/%s", path, items[i].name);
        (void)getxattr(full, XATTR_FINDERINFO_NAME, info, sizeof info, 0, 0);
    }
    line("Finder info for icons, each entry", now() - t, n);
#endif
    line("total", now() - t0, n);
    closedir(d);
    for (size_t i = 0; i < n; i++)
        free(items[i].name);
    free(items);
    return 0;
}

int main(int argc, char **argv)
{
    int wait = argc > 1 && !strcmp(argv[1], "--wait");
    if (argc == 3 && (wait || !strcmp(argv[1], "bulk") || !strcmp(argv[1], "dc"))) {
        setvbuf(stdout, NULL, _IOLBF, 0);
        if (!wait)
            return argv[1][0] == 'b' ? bench_bulk(argv[2]) : bench_dc(argv[2]);
        for (int i = 0; i < 2; i++) { /* twice, to see how much it varies */
            puts("waiting 65 s for the smbfs cache to expire...");
            sleep(65);
            puts("Double Commander, mounted share:");
            if (bench_dc(argv[2]))
                return 1;
            puts("waiting 65 s for the smbfs cache to expire...");
            sleep(65);
            puts("plugin:");
            if (bench_bulk(argv[2]))
                return 1;
        }
        return 0;
    }
    fprintf(stderr, "usage: smbbench --wait DIR   compare both, about 4.5 minutes\n"
                    "       smbbench bulk|dc DIR  run one of them now\n");
    return 2;
}
