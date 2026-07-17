# Build and install the patched libinput on Ubuntu 26.04

This builds the fork and replaces only Ubuntu's `libinput.so.10` shared-library
target. It deliberately leaves Ubuntu's libinput tools, headers, quirks, and
udev rules untouched. A broken libinput can prevent mouse/touchpad input at the
login screen, so keep another way to access the machine available if possible
(a keyboard, TTY, or SSH session).

## Important version warning

After the rebase, this source tree reports version **1.31.0**, while this Ubuntu
26.04 installation currently packages **1.31.1-1**. The gap is now one upstream
patch release rather than several releases. libinput maintains ABI compatibility
across its 1.x releases, but the replacement still lacks any 1.31.1 fixes not
present on `origin/main`. The script checks the live versions every time and
stops before a downgrade unless you explicitly allow it.

## 1. Build dependencies

From the repository root, let the script install the minimal dependencies and
perform the build:

```fish
./install-patched-libinput.fish --install-deps
```

The script configures a mouse-focused build with tests, documentation, the GTK
debug GUI, and libwacom integration disabled. Disabling libwacom does not affect
mouse acceleration, but some graphics-tablet features may be missing.

If the source version is older than Ubuntu's version, the command builds
successfully and then stops before installation. Review the warning and proceed
only if that downgrade is intentional:

```fish
./install-patched-libinput.fish --allow-version-downgrade
```

The script asks you to type `INSTALL` before it uses `sudo` to copy anything
into `/usr`. You can combine dependency installation with the downgrade flag:

```fish
./install-patched-libinput.fish --install-deps --allow-version-downgrade
```

Build artifacts are kept in `build-patched/`. Before the first replacement, the
script saves the original library and its package metadata under
`build-patched/ubuntu-original/`. It never overwrites that backup on later runs.

## 2. Activate and verify

Save your work and **log out of the graphical session and back in**, or reboot.
Compositors and X servers load libinput at startup, so the patched curve cannot
affect the already-running session.

After logging back in, check the command and dynamic-library lookup:

```fish
libinput --version
ldconfig -p | string match '*libinput.so.10*'
```

Then test the mouse in a fresh graphical session. The version output identifies
the source release, not your acceleration patch, so behavior is the meaningful
test unless your fork also changes the version string.

For GNOME on Wayland, the script can also check that the installed library is
byte-for-byte the same as this build, that your `gnome-shell` process maps it,
and that GNOME started after the library installation:

```fish
./install-patched-libinput.fish --check-running
```

It exits successfully only when all of those checks pass. Run it from a terminal
inside the GNOME Wayland session, after logging out and back in.

## Roll back to Ubuntu's libinput

Do this from a working TTY/SSH session if graphical input is impaired. You do
not need to uninstall the source build first. Reinstalling the one Ubuntu
runtime package overwrites the modified library:

```fish
set arch (dpkg --print-architecture)
sudo apt-get update
sudo apt-get install --reinstall libinput10:$arch
sudo ldconfig
```

Then log out and back in or reboot. This package reinstall is preferred over the
local backup because it restores the version currently supplied by Ubuntu,
including any updates installed since the backup was created.

If package repositories are temporarily unavailable, the initial backup can be
restored instead. The script verifies the backup checksum and its intended
library target before it copies anything:

```fish
./install-patched-libinput.fish --restore-backup
```

It asks you to type `RESTORE`; add `--yes` only when running non-interactively.
The backup must match the current ABI filename and library target. Use package
reinstallation if a later libinput release changes either one.

Ubuntu package upgrades may overwrite the patched files later. If that happens,
rerun the installer after reviewing/rebasing the fork against the newer libinput
source.

## Notes

- The script must be run as your normal user; it invokes `sudo` only for package
  dependencies and the final system install.
- `--yes` skips only the final `INSTALL` prompt. An actual version downgrade
  still requires `--allow-version-downgrade`.
- The build uses `--prefix=/usr`, but the script does not run a full
  `meson install`. It resolves Ubuntu's multiarch library path, confirms that
  `libinput10` owns it, confirms the built and installed ABI filenames match,
  and replaces only that file.

Upstream references: [libinput build and activation instructions](https://wayland.freedesktop.org/libinput/doc/latest/contributing.html),
[conditional build options](https://wayland.freedesktop.org/libinput/doc/1.30.1/building.html), and
[Ubuntu package-management guidance](https://documentation.ubuntu.com/server/how-to/software/package-management/).
