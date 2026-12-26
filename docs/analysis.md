# Why Double Commander is slower than Finder on SMB shares

Based on reading the sources of Double Commander (commit `e20eab3`) and of Apple's SMB
client (`apple-oss-distributions/smbclient`, SMBClient-538.100.12). Other versions differ.

## Measured

A Mac (macOS runner of GitHub Actions) and a Samba 4.25 share, with 5 ms of delay added in
each direction. 3000 files and 200 folders, not cached; two runs on separate directories,
using `tools/smbbench.c`:

| Step | Run 1 | Run 2 | Per item |
| --- | --- | --- | --- |
| `readdir()` | 6.5 s | 4.9 s | |
| `lstat()` for each entry | 33.2 s | 29.5 s | about 10 ms |
| tags and package check for each folder | 4.0 s | 2.4 s | 12 to 20 ms |
| **Double Commander, until the list appears** | **43.7 s** | **36.7 s** | |
| **`getattrlistbulk()`, all of it (the plugin)** | **4.3 s** | **4.4 s** | |
| later: tags and package check, per file shown | | | about 21 ms |
| later: Finder info for the icon, per entry shown | | | about 10 ms |

The Double Commander rows are its calls repeated in the benchmark, not the program itself.
The delay is larger than in a typical wired network, where the times are shorter. The number
of requests is the same.

## "Finder reads in bulk, Double Commander one by one"

True. Double Commander calls `readdir()`, then `lstat()` for each name
(`src/platform/ufindex.pas`), and each `lstat()` took one network round trip. macOS has
`getattrlistbulk()`, which returns names with metadata, hundreds per call; comments in smbfs
say most programs use it. That Finder does was not traced here.

smbfs has a directory cache which should answer many of those `lstat()` calls
(`smbfs_vnop_lookup`, `smb_dir_cache_find_entry`). In the measurement it did not help; the
reason was not investigated.

## What else Double Commander does per file

On macOS a panel with a local or mounted directory also asks for:

| What | For | When |
| --- | --- | --- |
| Finder tags, "is this a package" | each folder | before the list is shown (`udisplayfile.pas`, `ufilesorting.pas`) |
| Finder tags, "is this a package" | each visible file | while drawing (`udarwinfileview.pas`) |
| Finder info, for custom icons | each visible entry | after the list is shown (`udarwinfile.pas`, `getUniqueIcon`) |

Tags are extended attributes, which SMB stores as named streams. smbfs answers without the
server if it knows that a file has no streams at all; otherwise reading them takes requests.

## What the plugin avoids

It lists with `getattrlistbulk()`, and Double Commander does not ask for tags, packages or
custom icons in plugin panels.

## Without the plugin

*Options > Icons*: anything less than "all associated + EXE/LNK", or excluding the share's
path, turns off the Finder info lookups. The others cannot be turned off.
