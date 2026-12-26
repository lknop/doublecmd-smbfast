"""macOS only: connects the real plugin to a real server and compares what it
lists with the file system. usage: live.py PLUGIN URL, or live.py PLUGIN MOUNTPOINT
for a share which is mounted already."""
import ctypes as C, os, sys, tempfile, time

MAX_PATH = 260
u16 = C.c_uint16

def w(s, size=0):
    data = s.encode("utf-16-le")
    n = max(len(data) // 2 + 1, size)
    return (u16 * n).from_buffer_copy(data + b"\0" * (n * 2 - len(data)))

def s(buf):
    return bytes(buf).decode("utf-16-le", "replace").split("\0")[0]

class FindData(C.Structure):
    _pack_ = 1
    _fields_ = [("attr", C.c_uint32), ("times", C.c_uint32 * 6), ("hi", C.c_uint32),
                ("lo", C.c_uint32), ("r0", C.c_uint32), ("r1", C.c_uint32),
                ("name", u16 * MAX_PATH), ("alt", u16 * 14)]

class Params(C.Structure):
    _fields_ = [("size", C.c_int), ("lo", C.c_uint32), ("hi", C.c_uint32), ("ini", C.c_char * MAX_PATH)]

lib = C.CDLL(os.path.abspath(sys.argv[1]))
url = sys.argv[2]
lib.FsFindFirstW.restype = C.c_void_p
lib.FsFindNextW.argtypes = [C.c_void_p, C.c_void_p]
lib.FsFindClose.argtypes = [C.c_void_p]
INVALID = C.c_void_p(-1).value

@C.CFUNCTYPE(C.c_int, C.c_int, C.c_int, C.c_void_p, C.c_void_p, C.c_void_p, C.c_int)
def request(nr, kind, title, text, answer, maxlen):
    print("request", kind)
    if kind != 7:
        return 0
    data = url.encode("utf-16-le") + b"\0\0"
    C.memmove(answer, data, len(data))
    return 1

def listing(path):
    fd, out = FindData(), {}
    h = lib.FsFindFirstW(w(path), C.byref(fd))
    if h == INVALID:
        return out
    while True:
        out[s(fd.name)] = (fd.hi << 32 | fd.lo, bool(fd.attr & 16))
        if not lib.FsFindNextW(h, C.byref(fd)):
            break
    lib.FsFindClose(h)
    return out

config = tempfile.mkdtemp()
lib.FsInitW(1, None, None, request)
lib.FsSetDefaultParams(C.byref(Params(C.sizeof(Params), 0, 2, (config + "/wfx.ini").encode())))
print("root:", list(listing("/")))
if "://" in url:
    name = w("/<Connect to server...>", MAX_PATH)
    result = lib.FsExecuteFileW(None, name, w("open"))
    print("connect:", result, s(name))
    assert result == -2, "did not connect"
    share = s(name)
else:
    for entry in listing("/"):
        local = w("/" + entry, MAX_PATH)
        if lib.FsGetLocalNameW(local, MAX_PATH) and os.path.realpath(s(local)) == os.path.realpath(url):
            share = "/" + entry
    name = w(share, MAX_PATH)
    assert lib.FsExecuteFileW(None, name, w("open")) == -2
print("root:", list(listing("/")))
local = w(share, MAX_PATH)
assert lib.FsGetLocalNameW(local, MAX_PATH)
mountpoint = s(local)
start = time.time()
got = listing(share)
print("%d entries in %.0f ms from %s" % (len(got), (time.time() - start) * 1000, mountpoint))
start = time.time()
want = {e.name: (0 if e.is_dir() else e.stat().st_size, e.is_dir()) for e in os.scandir(mountpoint)}
print("scandir + stat right after it: %.0f ms" % ((time.time() - start) * 1000))
assert got == want, "listings differ"

src = w(share + "/file 00001.txt")
dst = os.path.join(config, "copy.txt")
assert lib.FsGetFileW(src, w(dst), 0, None) == 0
assert lib.FsPutFileW(w(dst), w(share + "/uploaded.txt"), 0) == 0
assert lib.FsPutFileW(w(dst), w(share + "/uploaded.txt"), 0) == 1
assert lib.FsPutFileW(w(dst), w(share + "/uploaded.txt"), 1) == 0
assert open(mountpoint + "/uploaded.txt").read() == open(dst).read() != ""
def names():
    server = os.environ.get("SERVER_DIR", mountpoint)
    return [sorted(n for n in os.listdir(d) if n.lower().startswith(("uploaded", "renamed", "plain")))
            for d in (mountpoint, server)]

assert lib.FsRenMovFileW(w(share + "/uploaded.txt"), w(share + "/renamed.txt"), 1, 0, None) == 0
print("renamed (client, server):", names())
assert "renamed.txt" in os.listdir(mountpoint) and "uploaded.txt" not in os.listdir(mountpoint)
# Only the case changes: the result has to be the same as of a plain rename()
open(mountpoint + "/plain.txt", "w").close()
os.rename(mountpoint + "/plain.txt", mountpoint + "/PLAIN.txt")
assert lib.FsRenMovFileW(w(share + "/renamed.txt"), w(share + "/RENAMED.txt"), 1, 0, None) == 0
after = names()
print("case changed (client, server):", after)
for found in after:
    assert ("RENAMED.txt" in found) == ("PLAIN.txt" in found)
assert lib.FsDeleteFileW(w(share + "/RENAMED.txt"))
os.unlink(mountpoint + "/PLAIN.txt")
print("deleted (client, server):", names())
assert names()[1] == []
if "://" in url:
    print("saved:", open(config + "/smbfast.txt").read().strip())
print("OK")
