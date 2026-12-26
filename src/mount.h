/* Mounting a share through the system: same dialogs and Keychain as in Finder. */
#ifndef MOUNT_H
#define MOUNT_H

#include <stddef.h>

/* Blocks. Returns 0 and the mount point, or an errno value / OSStatus.
 * EEXIST: already mounted, path may be empty then. */
int mount_url(const char *url, char *path, size_t cap);

#endif
