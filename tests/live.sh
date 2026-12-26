#!/bin/sh
# For a throwaway macOS machine (CI): Samba on port 1445 with 5 ms of added delay.
# Changes the packet filter and installs Samba; do not run it on your own Mac.
set -eu
[ "${CI:-}" = true ] || { echo "only meant for CI"; exit 1; }
FILES=${FILES:-1000}
brew install -q samba >/dev/null
SMBD=$(ls "$(brew --prefix samba)"/sbin/*smbd | head -1)
T=$(mktemp -d /tmp/live.XXXXXX)
chmod 755 "$T"
mkdir "$T/share" "$T/state"
python3 - "$T/share" "$FILES" <<'PY'
import os, subprocess, sys
tagged = []
root, n = sys.argv[1], int(sys.argv[2])
for i in range(n):
    p = "%s/file %05d.txt" % (root, i)
    open(p, "w").write("x" * (i % 100 + 1))
for i in range(200):
    os.mkdir("%s/folder %03d" % (root, i))
# Identical directories, one per measurement, so that none is in the smbfs cache
for d in ("dc1", "bulk1"):
    for i in range(200):
        os.makedirs("%s/bench/%s/folder %03d" % (root, d, i))
    for i in range(n):
        p = "%s/bench/%s/file %05d.txt" % (root, d, i)
        open(p, "w").close()
        if i % 2:  # half of the files with metadata, as left by many Mac programs
            tagged.append(p)
for i in range(0, len(tagged), 500):
    subprocess.check_call(["xattr", "-w", "user.note", "x"] + tagged[i:i + 500])
PY
cat > "$T/smb.conf" <<CONF
[global]
  smb ports = 1445
  server role = standalone server
  security = user
  passdb backend = tdbsam:$T/state/passdb.tdb
  private dir = $T/state
  lock directory = $T/state
  state directory = $T/state
  cache directory = $T/state
  pid directory = $T/state
  ncalrpc dir = $T/state/rpc
  log file = $T/state/log
  disable spoolss = yes
  vfs objects = fruit streams_xattr
[live]
  path = $T/share
  read only = no
CONF
ME=$(id -un)
sudo sh -c "printf 'pw12345\npw12345\n' | '$(brew --prefix samba)/bin/smbpasswd' -c '$T/smb.conf' -s -a '$ME'"
sudo "$SMBD" -D -s "$T/smb.conf"
sleep 2
export SERVER_DIR="$T/share"
URL="//$ME:pw12345@127.0.0.1:1445/live"
MOUNT="$T/mnt"
mkdir "$MOUNT"

# Runs a command for at most the given number of seconds
limit() { perl -e 'alarm shift; exec @ARGV or die "$!"' "$@"; }

echo "== mount_smbfs"
if ! limit 30 mount_smbfs -N "$URL" "$MOUNT"; then
  sudo lsof -nP -iTCP:1445 || true
  sudo tail -40 "$T/state/log"
  exit 1
fi
sudo dnctl pipe 1 config delay 5
printf 'dummynet in quick proto tcp from any to any port 1445 pipe 1\n' | sudo pfctl -f - 2>/dev/null
sudo pfctl -e 2>/dev/null || true
smbutil statshares -m "$MOUNT" || true
sysctl hw.memsize
for d in dc1 bulk1; do
  echo "== $d"
  build/smbbench "${d%?}" "$MOUNT/bench/$d"
done
echo "== plugin on a mounted share"
limit 150 python3 -W ignore tests/live.py build/smbfast.wfx "$MOUNT"
umount "$MOUNT"
echo "== plugin connecting by itself, without dialogs"
make B=build/noui CFLAGS="-O2 -DWFX_NO_UI" build/noui/smbfast.wfx
if ! limit 90 python3 -W ignore tests/live.py build/noui/smbfast.wfx "smb:$URL"; then
  ps ax | grep -i -E "netauth|smbfs" | grep -v grep || true
  sudo tail -20 "$T/state/log"
  exit 1
fi
