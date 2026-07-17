#!/usr/bin/env fish

# Build this libinput fork and replace only Ubuntu's libinput shared library.
# Run from any directory; the build directory is kept beside this script.

function usage
    echo "Usage: ./install-patched-libinput.fish [OPTIONS]"
    echo
    echo "Options:"
    echo "  --install-deps             Install the Ubuntu build dependencies first"
    echo "  --restore-backup           Restore the saved Ubuntu library; do not build"
    echo "  --check-running            Report whether GNOME Wayland uses the patched library"
    echo "  --allow-version-downgrade  Permit an older source version than Ubuntu's package"
    echo "  --yes                      Skip the final install confirmation"
    echo "  --help                     Show this help"
end

function fail
    echo "error: $argv" >&2
    exit 1
end

set -l install_deps false
set -l restore_backup false
set -l check_running false
set -l allow_downgrade false
set -l assume_yes false

for arg in $argv
    switch $arg
        case --install-deps
            set install_deps true
        case --restore-backup
            set restore_backup true
        case --check-running
            set check_running true
        case --allow-version-downgrade
            set allow_downgrade true
        case --yes
            set assume_yes true
        case --help -h
            usage
            exit 0
        case '*'
            usage >&2
            fail "unknown option: $arg"
    end
end

set -l script_dir (path resolve (path dirname (status filename)))
set -l build_dir "$script_dir/build-patched"
cd "$script_dir"; or fail "cannot enter $script_dir"

if not string match -rq '^ID=("?ubuntu"?)$' </etc/os-release
    fail "this installer is intentionally limited to Ubuntu"
end

if test "$check_running" = true
    test "$install_deps" != true; or fail "--check-running cannot be combined with --install-deps"
    test "$restore_backup" != true; or fail "--check-running cannot be combined with --restore-backup"
    test "$allow_downgrade" != true; or fail "--check-running cannot be combined with --allow-version-downgrade"

    if test "$XDG_SESSION_TYPE" != wayland
        echo "PATCHED VERSION IS NOT ACTIVE: this terminal is not in a Wayland session."
        exit 1
    end

    for command_name in cmp dpkg-architecture grep head pgrep readlink stat
        command -q $command_name; or fail "missing '$command_name'"
    end

    set -l multiarch (dpkg-architecture -qDEB_HOST_MULTIARCH)
    set -l system_link "/usr/lib/$multiarch/libinput.so.10"
    set -l built_link "$build_dir/libinput.so.10"
    test -L "$system_link"; or fail "Ubuntu's $system_link symlink was not found"
    test -L "$built_link"; or fail "build output not found; run the installer build first"

    set -l system_library (readlink -f "$system_link")
    set -l built_library (readlink -f "$built_link")
    if not cmp --silent "$system_library" "$built_library"
        echo "PATCHED VERSION IS NOT ACTIVE: the installed library differs from this build."
        exit 1
    end

    set -l gnome_pid (pgrep -u "$USER" -xo gnome-shell)
    if test -z "$gnome_pid"
        echo "PATCHED VERSION IS NOT ACTIVE: no GNOME Shell process was found for $USER."
        exit 1
    end

    set -l map_line (grep -F (path basename "$system_library") "/proc/$gnome_pid/maps" | head -n 1)
    if test -z "$map_line"
        echo "PATCHED VERSION IS NOT ACTIVE: GNOME Shell does not map libinput."
        exit 1
    end
    if string match -q '* (deleted)' -- "$map_line"
        echo "PATCHED VERSION IS NOT ACTIVE: GNOME Shell maps a deleted, older library copy."
        exit 1
    end

    set -l library_time (stat -Lc '%Y' "$system_library")
    set -l gnome_time (stat -Lc '%Y' "/proc/$gnome_pid")
    if test "$gnome_time" -lt "$library_time"
        echo "PATCHED VERSION IS NOT ACTIVE: GNOME Shell started before the patched library was installed."
        echo "Log out and back in, then run this command again."
        exit 1
    end

    echo "PATCHED VERSION IS ACTIVE: GNOME Wayland is using $system_library."
    exit 0
end

if test "$restore_backup" = true
    test "$install_deps" != true; or fail "--restore-backup cannot be combined with --install-deps"
    test "$allow_downgrade" != true; or fail "--restore-backup cannot be combined with --allow-version-downgrade"

    for command_name in sudo dpkg-architecture readlink sha256sum ldconfig
        command -q $command_name; or fail "missing '$command_name'"
    end

    set -l multiarch (dpkg-architecture -qDEB_HOST_MULTIARCH)
    set -l system_link "/usr/lib/$multiarch/libinput.so.10"
    test -L "$system_link"; or fail "Ubuntu's $system_link symlink was not found"
    set -l system_library (readlink -f "$system_link")

    set -l backup_dir "$build_dir/ubuntu-original"
    set -l rollback_file "$backup_dir/README.txt"
    set -l backup_library "$backup_dir/"(path basename "$system_library")
    test -f "$rollback_file"; or fail "backup metadata not found: $rollback_file"
    test -f "$backup_library"; or fail "backup library not found: $backup_library"

    set -l original_path (string replace -r '^Original path: ' '' \
        (string match -r '^Original path: .*' <"$rollback_file"))
    set -l expected_sha256 (string replace -r '^SHA256: ' '' \
        (string match -r '^SHA256: .*' <"$rollback_file"))
    set -l actual_sha256 (sha256sum "$backup_library" | string split ' ')[1]
    test "$original_path" = "$system_library"; or \
        fail "backup target does not match the current Ubuntu library path"
    test "$expected_sha256" = "$actual_sha256"; or fail "backup checksum does not match its metadata"

    if test "$assume_yes" != true
        echo "This will restore $backup_library to $system_library."
        read --prompt-str "Type RESTORE to continue: " confirmation
        test "$confirmation" = RESTORE; or fail "restore cancelled; the installed library is unchanged"
    end

    echo "Restoring the saved Ubuntu libinput library..."
    sudo install -m 0644 "$backup_library" "$system_library"; or fail "restore failed"
    sudo ldconfig; or fail "restore completed, but ldconfig failed"
    echo "Backup restored. Log out and back in (or reboot) before testing input."
    exit 0
end

if test "$install_deps" = true
    echo "Installing build dependencies..."
    sudo apt-get update; or fail "apt-get update failed"
    sudo apt-get install -y \
        build-essential \
        meson \
        ninja-build \
        pkg-config \
        libudev-dev \
        libevdev-dev \
        libmtdev-dev; or fail "dependency installation failed"
end

for command_name in meson ninja gcc pkg-config sudo dpkg dpkg-query dpkg-architecture ldconfig readlink sha256sum
    command -q $command_name; or fail "missing '$command_name'; rerun with --install-deps"
end

echo "Configuring a minimal mouse-focused build in $build_dir..."
if test -f "$build_dir/meson-private/coredata.dat"
    meson setup --reconfigure "$build_dir" \
        --prefix=/usr \
        -Ddocumentation=false \
        -Dtests=false \
        -Ddebug-gui=false \
        -Dlibwacom=false; or fail "Meson reconfiguration failed"
else
    meson setup "$build_dir" \
        --prefix=/usr \
        -Ddocumentation=false \
        -Dtests=false \
        -Ddebug-gui=false \
        -Dlibwacom=false; or fail "Meson configuration failed"
end

echo "Building patched libinput..."
meson compile -C "$build_dir"; or fail "build failed; nothing was installed"

set -l source_version (meson introspect --projectinfo "$build_dir" \
    | string match -r '"version": "[^"]+"' \
    | string replace -r '^"version": "([^"]+)"$' '$1')
set -l architecture (dpkg --print-architecture)
set -l multiarch (dpkg-architecture -qDEB_HOST_MULTIARCH)
set -l runtime_package "libinput10:$architecture"
set -l packaged_version (dpkg-query -W -f='${Version}' "$runtime_package" 2>/dev/null)

test -n "$source_version"; or fail "could not determine the source version"
test -n "$packaged_version"; or fail "$runtime_package is not installed"

if test -n "$source_version" -a -n "$packaged_version"
    echo "Source version:  $source_version"
    echo "Ubuntu version:  $packaged_version"

    if dpkg --compare-versions "$source_version" lt "$packaged_version"
        echo >&2
        echo "WARNING: this replaces Ubuntu's newer libinput $packaged_version" >&2
        echo "with source version $source_version. The ABI is stable across libinput 1.x," >&2
        echo "but newer bug fixes and hardware support will be absent." >&2
        if test "$allow_downgrade" != true
            echo >&2
            echo "The build succeeded, but installation was stopped." >&2
            echo "Review INSTALL_PATCHED_LIBINPUT.md, then rerun with:" >&2
            echo "  ./install-patched-libinput.fish --allow-version-downgrade" >&2
            exit 2
        end
    end
end

set -l built_link "$build_dir/libinput.so.10"
set -l system_link "/usr/lib/$multiarch/libinput.so.10"
test -L "$built_link"; or fail "the build did not produce $built_link"
test -L "$system_link"; or fail "Ubuntu's $system_link symlink was not found"

set -l built_library (readlink -f "$built_link")
set -l system_library (readlink -f "$system_link")
test -f "$built_library"; or fail "built library target is missing"
test -f "$system_library"; or fail "installed library target is missing"

if test (path basename "$built_library") != (path basename "$system_library")
    fail "ABI library filenames differ: built "(path basename "$built_library")", installed "(path basename "$system_library")
end

set -l library_owner (dpkg-query -S "$system_library" 2>/dev/null \
    | string replace -r ': /.*$' '')
test "$library_owner" = "$runtime_package"; or \
    fail "$system_library is not owned by the expected package $runtime_package"

# Preserve the original package library once. Package reinstall remains the
# preferred rollback because this backup can become stale after Ubuntu updates.
set -l backup_dir "$build_dir/ubuntu-original"
set -l backup_library "$backup_dir/"(path basename "$system_library")
set -l rollback_file "$backup_dir/README.txt"
mkdir -p "$backup_dir"; or fail "could not create $backup_dir"
if not test -f "$backup_library"
    cp --preserve=mode,timestamps "$system_library" "$backup_library"; or \
        fail "could not back up Ubuntu's library"
    printf "Package: %s\nVersion: %s\nOriginal path: %s\nSHA256: %s\n" \
        "$runtime_package" "$packaged_version" "$system_library" \
        (sha256sum "$backup_library" | string split ' ')[1] >"$rollback_file"
end
echo "Original library backup: $backup_library"

if test "$assume_yes" != true
    echo
    echo "This will overwrite $system_library, owned by $runtime_package."
    read --prompt-str "Type INSTALL to continue: " confirmation
    test "$confirmation" = INSTALL; or fail "installation cancelled; the build is unchanged"
end

echo "Installing patched libinput..."
sudo install -m 0644 "$built_library" "$system_library"; or fail "installation failed"
sudo ldconfig; or fail "installation completed, but ldconfig failed"

echo
echo "Patched libinput is installed. The active graphical session still has the old"
echo "library loaded: save your work, then log out and back in (or reboot)."
echo
echo "To verify after logging back in:"
echo "  libinput --version"
echo "  ldconfig -p | string match '*libinput.so.10*'"
echo
echo "Rollback instructions are in INSTALL_PATCHED_LIBINPUT.md."
