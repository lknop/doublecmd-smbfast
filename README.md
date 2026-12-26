# SMB Fast

A Double Commander file system plugin (WFX) for **macOS** which browses network shares without
the per-file lookups that make them slow in a normal panel.

Listing 3000 files and 200 folders on a Samba share, with 5 ms of delay added in each direction:

| | Run 1 | Run 2 |
| --- | --- | --- |
| The calls Double Commander makes for a mounted share | 43.7 s | 36.7 s |
| **SMB Fast** | **4.3 s** | **4.4 s** |

Both were measured with a benchmark, not in Double Commander itself, and a typical wired
network has less delay. [How it was measured, and why it is slow](docs/analysis.md).

- Connects to servers itself, with the macOS login window and Keychain. Finder is not needed.
- Remembers the shares and reconnects when you enter one.
- Also shows shares already mounted by Finder (SMB, AFP, NFS, WebDAV).

Double Commander's own sources include another plugin for this, `samba`, which uses the
`libsmbclient` library. SMB Fast needs no extra library: it uses the SMB client of macOS.

## Install

In Terminal:

    mkdir -p ~/Library/Application\ Support/doublecmd-plugins
    curl -fL -o ~/Library/Application\ Support/doublecmd-plugins/smbfast.wfx \
      https://github.com/lknop/doublecmd-smbfast/releases/latest/download/smbfast-$(uname -m).wfx

This gets the file for your Mac: `arm64` for Apple silicon, `x86_64` for Intel. If you run the
Intel version of Double Commander on Apple silicon, use `x86_64` there too, instead of `$(uname -m)`.

If you download it with a browser from the
[latest release](https://github.com/lknop/doublecmd-smbfast/releases/latest) instead, macOS has to be told
to trust it, because it is not notarized:

    xattr -d com.apple.quarantine smbfast-*.wfx

Or build it, with the Xcode command line tools (`xcode-select --install`):

    make
    mkdir -p ~/Library/Application\ Support/doublecmd-plugins
    cp build/smbfast.wfx ~/Library/Application\ Support/doublecmd-plugins/

In Double Commander: *Configuration > Options > Plugins > File system plugins > Add*, choose the file.
Then open the plugin list (*Network > Network Connect...*), enter
**SMB Fast**, then `<Connect to server...>` and type for example `nas/documents`. With only
a server name macOS asks which share to use.

A directory inside a share can be added to the directory hotlist. The share has to be
connected by the time it is used.

## Good to know

- **Deleting is permanent**, there is no Trash in plugin panels.
- `F8` on a remembered share that is not connected forgets it. On a connected share it does
  nothing: neither the share nor its content is deleted.
- The panel does not refresh itself when somebody else changes the directory. Use `Ctrl+R`.
- Finder tags and custom icons are not shown. Looking them up is a large part of what is slow.
- Double Commander waits while a connection is being made.
- Copies go to a temporary file which replaces the target when complete.
- The remembered addresses are in `smbfast.txt` in Double Commander's configuration
  directory. Passwords are not.

## Measuring your own server

Build the plugin, then on a large directory of a mounted share:

    build/smbbench --wait /Volumes/share/some/directory

## Development

`make test` runs the tests on a temporary directory (macOS or Linux). The *build* workflow
additionally mounts a real Samba share on a Mac (`tests/live.sh`). Pushing a tag such as
`v0.1.0` makes a release.

## License

[MIT](LICENSE)
