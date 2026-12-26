/* The part of the WFX (file system plugin) ABI this plugin uses.
 * Mirrors sdk/wfxplugin.h and sdk/common.h of Double Commander, Unix flavour. */
#ifndef WFX_H
#define WFX_H

#include <errno.h>
#include <stdint.h>

#define MAX_PATH 260

typedef uint32_t DWORD;
typedef uint16_t WCHAR; /* UTF-16 even though wchar_t is 32-bit here */
typedef int BOOL;
typedef void *HWND;

typedef void *HANDLE; /* pointer-sized on Double Commander's side too */
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)

#pragma pack(push, 1)
typedef struct {
    DWORD dwLowDateTime;
    DWORD dwHighDateTime;
} FILETIME;

typedef struct {
    DWORD dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    DWORD nFileSizeHigh;
    DWORD nFileSizeLow;
    DWORD dwReserved0; /* st_mode when FILE_ATTRIBUTE_UNIX_MODE is set */
    DWORD dwReserved1;
    WCHAR cFileName[MAX_PATH];
    WCHAR cAlternateFileName[14];
} WIN32_FIND_DATAW;

typedef struct {
    int size;
    DWORD PluginInterfaceVersionLow;
    DWORD PluginInterfaceVersionHi;
    char DefaultIniName[MAX_PATH];
} FsDefaultParamStruct;
#pragma pack(pop)

#define FILE_ATTRIBUTE_DIRECTORY 0x00000010u
#define FILE_ATTRIBUTE_NORMAL    0x00000080u
#define FILE_ATTRIBUTE_VIRTUAL   0x00010000u
#define FILE_ATTRIBUTE_UNIX_MODE 0x80000000u

/* errno value which tells FsFindFirst's caller "exists, but is empty" */
#define ERROR_NO_MORE_FILES EISDIR

enum {
    FS_FILE_OK = 0,
    FS_FILE_EXISTS = 1,
    FS_FILE_NOTFOUND = 2,
    FS_FILE_READERROR = 3,
    FS_FILE_WRITEERROR = 4,
    FS_FILE_USERABORT = 5,
    FS_FILE_NOTSUPPORTED = 6
};

enum { RT_URL = 7, RT_MsgOK = 8 };

enum { FS_EXEC_OK = 0, FS_EXEC_ERROR = 1, FS_EXEC_SYMLINK = -2 };

#define FS_COPYFLAGS_OVERWRITE 1
#define FS_COPYFLAGS_RESUME    2
#define FS_COPYFLAGS_MOVE      4

#define BG_DOWNLOAD 1
#define BG_UPLOAD   2
#define BG_LIST     0x10000000
#define BG_EXECUTE  0x20000000

typedef int (*tProgressProcW)(int PluginNr, WCHAR *Source, WCHAR *Target, int Percent);
typedef void (*tLogProcW)(int PluginNr, int MsgType, WCHAR *LogString);
typedef BOOL (*tRequestProcW)(int PluginNr, int RequestType, WCHAR *Title, WCHAR *Text,
                              WCHAR *ReturnedText, int maxlen);

#endif
