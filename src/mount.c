#include "mount.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef WFX_TESTING

/* WFX_TEST_SERVER is "url|from=mountpoint": the only URL that can be mounted. */
int mount_url(const char *url, char *path, size_t cap)
{
    const char *srv = getenv("WFX_TEST_SERVER");
    size_t n = strlen(url);
    if (!srv || strncmp(srv, url, n) || srv[n] != '|')
        return EHOSTUNREACH;
    setenv("WFX_TEST_MOUNTS", srv + n + 1, 1);
    snprintf(path, cap, "%s", strchr(srv + n, '=') + 1);
    return 0;
}

#elif defined(__APPLE__)

#include <NetFS/NetFS.h>

int mount_url(const char *url, char *path, size_t cap)
{
    path[0] = 0;
    CFURLRef u = CFURLCreateWithBytes(NULL, (const UInt8 *)url, (CFIndex)strlen(url),
                                      kCFStringEncodingUTF8, NULL);
    if (!u)
        return EINVAL;
    CFArrayRef points = NULL;
    CFMutableDictionaryRef options = NULL;
#ifdef WFX_NO_UI /* for CI, where nobody can answer the dialogs */
    options = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                        &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(options, kNAUIOptionKey, kNAUIOptionNoUI);
#endif
    int err = NetFSMountURLSync(u, NULL, NULL, NULL, options, NULL, &points);
    if (options)
        CFRelease(options);
    CFRelease(u);
    if (points) {
        if (CFArrayGetCount(points) > 0)
            CFStringGetFileSystemRepresentation(CFArrayGetValueAtIndex(points, 0), path,
                                                (CFIndex)cap);
        CFRelease(points);
    }
    return err;
}

#else

int mount_url(const char *url, char *path, size_t cap)
{
    (void)url, (void)cap;
    path[0] = 0;
    return ENOTSUP;
}

#endif
