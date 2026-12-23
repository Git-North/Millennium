#!/bin/bash
# Runs the Linux installer as a dry run on several made-up systems. It downloads nothing and changes only a
# temporary folder: uname, curl and sudo are replaced.
set -eu

installer=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/bin" "$work/package/usr/lib/millennium"
touch "$work/package/usr/lib/millennium/libmillennium_x86.so"
tar czf "$work/package.tar.gz" -C "$work/package" usr
export WORK="$work"

cat > "$work/bin/uname" <<'EOS'
#!/bin/bash
case "$1" in -m) echo "${SYSTEM#* }" ;; *) echo "$SYSTEM" ;; esac
EOS
cat > "$work/bin/sudo" <<'EOS'
#!/bin/bash
echo "sudo $*" >> "$WORK/sudo.log"
EOS
# Answers like GitHub does, for a release with an x86_64 build only.
cat > "$work/bin/curl" <<'EOS'
#!/bin/bash
url="${!#}" output=
while [ $# -gt 0 ]; do [ "$1" = --output ] && output=$2; shift; done
echo "$url" >> "$WORK/curl.log"
case "$url" in
    */releases\?*) echo '[{"tag_name":"v9.9.9","prerelease":false,"assets":[{"name":"millennium-v9.9.9-linux-x86_64.tar.gz","size":1000}]}]' ;;
    */millennium-v9.9.9-linux-x86_64.installsize) echo 2000 ;;
    */millennium-v9.9.9-linux-x86_64.sha256)
        if command -v sha256sum > /dev/null; then sum=$(sha256sum < "$WORK/package.tar.gz"); else sum=$(shasum -a 256 < "$WORK/package.tar.gz"); fi
        echo "${sum%% *}  millennium-v9.9.9-linux-x86_64.tar.gz" ;;
    */millennium-v9.9.9-linux-x86_64.tar.gz) cp "$WORK/package.tar.gz" "$output" ;;
    *) exit 22 ;;
esac
EOS
chmod +x "$work"/bin/*

# Runs the installer on the system in $1, with an empty home folder.
run() {
    rm -rf "${work:?}/home" "$work/curl.log"
    mkdir -p "$work/home"
    (cd "$work/home" && SYSTEM="$1" HOME="$work/home" USER=test PATH="$work/bin:$PATH" bash "$installer" --dry-run --yes) > "$work/out" 2>&1
}

fail() {
    echo "$1" >&2
    cat "$work/out" >&2
    exit 1
}

# Steam is an x86 program on both, so both get that build and the same links in Steam's folder.
systems=("Linux aarch64")
# The x86_64 installer also checks for a 32-bit library on Debian and Ubuntu, which this system may lack.
[ -e /etc/debian_version ] || systems+=("Linux x86_64")
for system in "${systems[@]}"; do
    run "$system" || fail "$system: the installer failed"
    grep -q '/millennium-v9.9.9-linux-x86_64.tar.gz$' "$work/curl.log" || fail "$system: the build wasn't downloaded"
    test "$(readlink "$work/home/.steam/steam/ubuntu12_32/libXtst.so.6")" = /usr/lib/millennium/libmillennium_bootstrap_x86.so || fail "$system: Steam's folder has no link"
done

# Any other system is refused with a message, before anything is downloaded.
if run "Linux riscv64"; then fail "Linux riscv64: the installer went on"; fi
grep -q "Unsupported platform Linux riscv64" "$work/out" || fail "Linux riscv64: no message"
test ! -e "$work/curl.log" || fail "Linux riscv64: something was downloaded"
