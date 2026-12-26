/* Loads the plugin the way Double Commander does and exercises it on a
 * temporary directory which pretends to be two mounted shares. */
#include "wfx.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/xattr.h>
#endif

#define CONNECT "<Connect to server...>"
#define SMB "smb:/" "/"

static int checks, failures;
#define CHECK(x) \
    do { \
        checks++; \
        if (!(x)) { \
            failures++; \
            printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); \
        } \
    } while (0)

static WCHAR *W(const char *s) /* BMP UTF-8 only; rotates 8 buffers */
{
    static WCHAR ring[8][2048];
    static int k;
    WCHAR *out = ring[k++ % 8], *o = out;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        if (*p < 0x80) { *o++ = *p++; }
        else if (*p < 0xE0) { *o++ = (WCHAR)((p[0] & 0x1F) << 6 | (p[1] & 0x3F)); p += 2; }
        else if (*p < 0xF0) { *o++ = (WCHAR)((p[0] & 0xF) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F)); p += 3; }
        else { /* one astral character */
            uint32_t c = ((p[0] & 7u) << 18 | (p[1] & 0x3Fu) << 12 | (p[2] & 0x3Fu) << 6 | (p[3] & 0x3Fu)) - 0x10000;
            *o++ = (WCHAR)(0xD800 + (c >> 10)); *o++ = (WCHAR)(0xDC00 + (c & 0x3FF)); p += 4;
        }
    }
    *o = 0;
    return out;
}
static int weq(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static HANDLE (*FindFirst)(WCHAR *, WIN32_FIND_DATAW *);
static BOOL (*FindNext)(HANDLE, WIN32_FIND_DATAW *);
static int (*FindClose_)(HANDLE);

/* Finds an entry; returns the number of entries, -1 on error, 0 when empty. */
static int list(const char *path, const char *want, WIN32_FIND_DATAW *found)
{
    WIN32_FIND_DATAW fd;
    int n = 0;
    errno = 0;
    HANDLE h = FindFirst(W(path), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return errno == ERROR_NO_MORE_FILES ? 0 : -1;
    do {
        n++;
        if (want && weq(fd.cFileName, W(want)))
            *found = fd;
    } while (FindNext(h, &fd));
    FindClose_(h);
    return n;
}

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(1); }
    fputs(text, f);
    fclose(f);
}
static int has(const char *path, const char *text)
{
    char b[256] = "";
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f);
    b[n] = 0;
    fclose(f);
    return !strcmp(b, text);
}

static const char *answer; /* to the address prompt; NULL cancels */
static BOOL request(int nr, int type, WCHAR *title, WCHAR *text, WCHAR *ret, int maxlen)
{
    CHECK(nr == 7 && title && text && maxlen > 0);
    if (type != RT_URL || !answer) return 0;
    const WCHAR *a = W(answer);
    int i = 0;
    do ret[i] = a[i]; while (a[i++]);
    return 1;
}

static int abort_copy;
static int progress(int nr, WCHAR *s, WCHAR *t, int p)
{
    CHECK(nr == 7 && s && t && p >= 0 && p <= 100);
    return abort_copy;
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    char lib[4096];
    if (!realpath(argv[1], lib)) { perror(argv[1]); return 2; }
    void *so = dlopen(lib, RTLD_NOW);
    if (!so) { puts(dlerror()); return 1; }
#define SYM(type, name) type name = (type)dlsym(so, #name); if (!name) { puts("missing " #name); return 1; }
    FindFirst = (HANDLE(*)(WCHAR *, WIN32_FIND_DATAW *))dlsym(so, "FsFindFirstW");
    FindNext = (BOOL(*)(HANDLE, WIN32_FIND_DATAW *))dlsym(so, "FsFindNextW");
    FindClose_ = (int (*)(HANDLE))dlsym(so, "FsFindClose");
    typedef int (*init_t)(int, tProgressProcW, void *, tRequestProcW);
    typedef void (*params_t)(FsDefaultParamStruct *);
    typedef int (*copy_t)(WCHAR *, WCHAR *, int, void *);
    typedef int (*put_t)(WCHAR *, WCHAR *, int);
    typedef int (*ren_t)(WCHAR *, WCHAR *, BOOL, BOOL, void *);
    typedef BOOL (*path_t)(WCHAR *);
    typedef BOOL (*time_t_)(WCHAR *, FILETIME *, FILETIME *, FILETIME *);
    typedef int (*exec_t)(void *, WCHAR *, WCHAR *);
    typedef BOOL (*local_t)(WCHAR *, int);
    SYM(init_t, FsInitW) SYM(copy_t, FsGetFileW) SYM(put_t, FsPutFileW) SYM(ren_t, FsRenMovFileW)
    SYM(path_t, FsDeleteFileW) SYM(path_t, FsRemoveDirW) SYM(path_t, FsMkDirW)
    SYM(time_t_, FsSetTimeW) SYM(exec_t, FsExecuteFileW) SYM(local_t, FsGetLocalNameW)
    SYM(params_t, FsSetDefaultParams)
    FsInitW(7, progress, NULL, request);
    CHECK(sizeof(WIN32_FIND_DATAW) == 44 + 2 * (MAX_PATH + 14));

    char root[] = "/tmp/wfxsmbXXXXXX", p[4096], mounts[4096];
    if (!mkdtemp(root) || chdir(root)) return 1;
    mkdir("one", 0755); mkdir("two", 0755); mkdir("two/one", 0755); mkdir("local", 0755);
    WIN32_FIND_DATAW fd = {0};

    /* plugin root */
    setenv("WFX_TEST_MOUNTS", "", 1);
    CHECK(list("/", CONNECT, &fd) == 1);
    snprintf(mounts, sizeof mounts,
             "//me@nas._smb._tcp.local/one=%s/one\n//me@nas/one=%s/two/one\n//srv.lan/two=%s/two", root, root, root);
    setenv("WFX_TEST_MOUNTS", mounts, 1);
    CHECK(list("/", "one @ nas (2)", &fd) == 4);
    CHECK(weq(fd.cFileName, W("one @ nas (2)")));
    CHECK(!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)); /* not deletable recursively */
    CHECK(list("/two @ srv.lan", NULL, NULL) == 1);
    CHECK(list("/one @ nas", NULL, NULL) == 0); /* empty, not an error */
    CHECK(list("/nothing", NULL, NULL) == -1);
    CHECK(list("/one @ nas/nothing", NULL, NULL) == -1);
    CHECK(list("/one @ nas/../two", NULL, NULL) == -1);

    /* many entries: several batches, each exactly once */
    enum { MANY = 5000 };
    mkdir("one/many", 0755);
    for (int i = 0; i < MANY; i++) {
        snprintf(p, sizeof p, "one/many/file with a longer name %05d.txt", i);
        put(p, "");
    }
    {
        static char seen[MANY];
        WIN32_FIND_DATAW e;
        HANDLE h = FindFirst(W("/one @ nas/many/"), &e);
        CHECK(h != INVALID_HANDLE_VALUE);
        int more = h != INVALID_HANDLE_VALUE;
        while (more) {
            int i = 0;
            for (int k = 24; k < 29; k++) i = i * 10 + (e.cFileName[k] - '0');
            CHECK(i >= 0 && i < MANY && !seen[i]);
            if (i >= 0 && i < MANY) seen[i] = 1;
            more = FindNext(h, &e);
        }
        FindClose_(h);
        int total = 0;
        for (int i = 0; i < MANY; i++) total += seen[i];
        CHECK(total == MANY);
    }

    /* metadata */
    const char *odd = "za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 \xF0\x9F\x98\x80.txt";
    snprintf(p, sizeof p, "two/%s", odd);
    put(p, "hello");
    chmod(p, 0640);
    struct timespec t[2] = {{1000000000, 0}, {1600000000, 123456700}};
    utimensat(AT_FDCWD, p, t, 0);
    CHECK(list("/two @ srv.lan", odd, &fd) == 2);
    CHECK(weq(fd.cFileName, W(odd)));
    CHECK(fd.nFileSizeLow == 5 && fd.nFileSizeHigh == 0);
    CHECK(fd.dwFileAttributes == FILE_ATTRIBUTE_UNIX_MODE);
    CHECK(fd.dwReserved0 == (S_IFREG | 0640));
    uint64_t ft = (uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime;
    CHECK(ft == (1600000000ull + 11644473600ull) * 10000000 + 1234567);
    CHECK(truncate(p, 5000000000) == 0);
    CHECK(list("/two @ srv.lan", odd, &fd) == 2);
    CHECK(((uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow) == 5000000000ull);
    unlink(p);
    CHECK(list("/two @ srv.lan", "one", &fd) == 1);
    CHECK(fd.dwFileAttributes == (FILE_ATTRIBUTE_UNIX_MODE | FILE_ATTRIBUTE_DIRECTORY));
    CHECK((fd.dwReserved0 & S_IFMT) == S_IFDIR);

    /* symbolic links */
    CHECK(symlink("many", "one/link") == 0 && symlink("gone", "one/broken") == 0);
    CHECK(list("/one @ nas", "link", &fd) == 3);
    CHECK((fd.dwReserved0 & S_IFMT) == S_IFLNK && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY));
    CHECK(list("/one @ nas", "broken", &fd) == 3);
    CHECK((fd.dwReserved0 & S_IFMT) == S_IFLNK && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY));

    /* copying */
#define L(name) (snprintf(p, sizeof p, "%s/local/%s", root, name), W(p))
    put("one/a", "content A");
    utimensat(AT_FDCWD, "one/a", t, 0);
#ifdef __APPLE__
    CHECK(setxattr("one/a", "user.test", "x", 1, 0, 0) == 0);
#endif
    struct stat st;
    CHECK(FsGetFileW(W("/one @ nas/a"), L("a"), 0, NULL) == FS_FILE_OK);
    CHECK(has("local/a", "content A"));
    CHECK(stat("local/a", &st) == 0 && st.st_mtime == 1600000000);
#ifdef __APPLE__
    CHECK(getxattr("local/a", "user.test", NULL, 0, 0, 0) == 1);
#endif
    put("one/a", "newer");
    CHECK(FsGetFileW(W("/one @ nas/a"), L("a"), 0, NULL) == FS_FILE_EXISTS);
    CHECK(has("local/a", "content A"));
    abort_copy = 1; /* cancelled overwrite keeps the old file */
    CHECK(FsGetFileW(W("/one @ nas/a"), L("a"), FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_USERABORT);
    abort_copy = 0;
    CHECK(has("local/a", "content A"));
    chmod("local/a", 0600);
    CHECK(FsGetFileW(W("/one @ nas/a"), L("a"), FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK);
    CHECK(has("local/a", "newer") && stat("local/a", &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(FsGetFileW(W("/one @ nas/none"), L("b"), 0, NULL) == FS_FILE_NOTFOUND);
    CHECK(FsPutFileW(L("a"), W("/one @ nas/b"), FS_COPYFLAGS_MOVE) == FS_FILE_OK);
    CHECK(has("one/b", "newer") && access("local/a", F_OK) != 0);
    /* moving a file onto itself through its other path must not lose it */
    snprintf(p, sizeof p, "%s/one/b", root);
    CHECK(FsPutFileW(W(p), W("/one @ nas/b"), FS_COPYFLAGS_MOVE | FS_COPYFLAGS_OVERWRITE) != FS_FILE_OK);
    CHECK(has("one/b", "newer"));
    CHECK(FsPutFileW(W(p), W("/new share"), 0) == FS_FILE_WRITEERROR);

    /* renaming */
    CHECK(FsRenMovFileW(W("/one @ nas/b"), W("/one @ nas/a"), 1, 0, NULL) == FS_FILE_EXISTS);
    CHECK(FsRenMovFileW(W("/one @ nas/b"), W("/one @ nas/B"), 1, 0, NULL) == FS_FILE_OK);
    CHECK(list("/one @ nas", "B", &fd) == 5 && weq(fd.cFileName, W("B")));
    CHECK(FsRenMovFileW(W("/one @ nas/B"), W("/two @ srv.lan/c"), 1, 0, NULL) == FS_FILE_OK);
    CHECK(has("two/c", "newer") && access("one/B", F_OK) != 0);
    CHECK(FsRenMovFileW(W("/two @ srv.lan/c"), W("/one @ nas/c"), 0, 0, NULL) == FS_FILE_OK);
    CHECK(has("two/c", "newer") && has("one/c", "newer"));

    /* the rest */
    CHECK(FsMkDirW(W("/one @ nas/dir")) && FsMkDirW(W("/one @ nas/dir")) && !FsMkDirW(W("/one @ nas/a")));
    CHECK(FsRemoveDirW(W("/one @ nas/dir")) && access("one/dir", F_OK) != 0);
    CHECK(FsDeleteFileW(W("/one @ nas/c")) && access("one/c", F_OK) != 0);
    CHECK(!FsRemoveDirW(W("/one @ nas (2)")) && access("two/one", F_OK) == 0);
    CHECK(!FsDeleteFileW(W("/one @ nas")));
    ft = (1500000000ull + 11644473600ull) * 10000000;
    FILETIME when = {(DWORD)ft, (DWORD)(ft >> 32)};
    CHECK(FsSetTimeW(W("/one @ nas/a"), NULL, NULL, &when));
    CHECK(stat("one/a", &st) == 0 && st.st_mtime == 1500000000);
    CHECK(FsExecuteFileW(NULL, W("/one @ nas/a"), W("chmod 600")) == FS_EXEC_OK);
    CHECK(stat("one/a", &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(FsExecuteFileW(NULL, W("/one @ nas"), W("open")) == FS_EXEC_SYMLINK);
    CHECK(FsExecuteFileW(NULL, W("/one @ nas/many"), W("open")) == FS_EXEC_SYMLINK);
    WCHAR buf[MAX_PATH];
    memcpy(buf, W("/one @ nas/a"), 26);
    snprintf(p, sizeof p, "%s/one/a", root);
    CHECK(FsGetLocalNameW(buf, MAX_PATH) && weq(buf, W(p)));
    memcpy(buf, W("/one @ nas/a"), 26);
    CHECK(!FsGetLocalNameW(buf, 10));
    CHECK(system("ls -A one two local | grep -q dcsmb-") != 0); /* no temporary files left */

    /* connecting: the test build "mounts" what WFX_TEST_SERVER offers */
    FsDefaultParamStruct dps = {.size = sizeof dps};
    snprintf(dps.DefaultIniName, sizeof dps.DefaultIniName, "%s/wfx.ini", root);
    FsSetDefaultParams(&dps);
    setenv("WFX_TEST_MOUNTS", "", 1);
    snprintf(p, sizeof p, "smb://nas/my%%20docs|//me@nas/my%%20docs=%s/one", root);
    setenv("WFX_TEST_SERVER", p, 1);
    WCHAR name[MAX_PATH];
#define NAME(x) (memcpy(name, W(x), sizeof(WCHAR) * (strlen(x) + 1)), name)
    CHECK(FsExecuteFileW(NULL, NAME("/" CONNECT), W("open")) == FS_EXEC_OK); /* cancelled */
    answer = "wrong/share";
    CHECK(FsExecuteFileW(NULL, NAME("/" CONNECT), W("open")) == FS_EXEC_OK); /* a message was shown */
    CHECK(list("/", NULL, NULL) == 1);
    answer = "\\\\nas\\my docs";
    CHECK(FsExecuteFileW(NULL, NAME("/" CONNECT), W("open")) == FS_EXEC_SYMLINK);
    CHECK(weq(name, W("/one @ nas")) && list("/one @ nas", NULL, NULL) > 0);
    snprintf(p, sizeof p, "%s/smbfast.txt", root);
    CHECK(has(p, "smb://me@nas/my%20docs\n"));
    CHECK(list("/", NULL, NULL) == 2); /* mounted and remembered, but shown once */
    CHECK(!FsDeleteFileW(W("/one @ nas")));
    /* unmounted: still offered, and entering it connects again */
    setenv("WFX_TEST_MOUNTS", "", 1);
    CHECK(list("/", "my docs @ nas", &fd) == 2 && weq(fd.cFileName, W("my docs @ nas")));
    CHECK(FsExecuteFileW(NULL, NAME("/my docs @ nas"), W("open")) != FS_EXEC_SYMLINK); /* other URL than the server's */
    setenv("WFX_TEST_MOUNTS", "", 1);
    snprintf(p, sizeof p, "smb://me@nas/my%%20docs|//me@nas/my%%20docs=%s/one", root);
    setenv("WFX_TEST_SERVER", p, 1);
    CHECK(FsExecuteFileW(NULL, NAME("/my docs @ nas"), W("open")) == FS_EXEC_SYMLINK);
    CHECK(weq(name, W("/one @ nas")));
    setenv("WFX_TEST_MOUNTS", "", 1);
    CHECK(FsDeleteFileW(W("/my docs @ nas")) && list("/", NULL, NULL) == 1); /* forgotten */
    CHECK(!FsDeleteFileW(W("/" CONNECT)));

    if (chdir("/") == 0) {
        snprintf(p, sizeof p, "rm -rf '%s'", root);
        CHECK(system(p) == 0);
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
