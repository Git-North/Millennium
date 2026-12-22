#!/bin/bash
# Checks how the bootstrap ends the runtime when steam_osx calls exit(): before any atexit handler,
# exactly once, and within the deadline when something in the exit hangs.
set -eu

bootstrap=$1
cc=("$2")
shift 2
for arch in "$@"; do
    cc+=(-arch "$arch")
done
work=$(mktemp -d)
work=$(cd "$work" && pwd -P)
host=
trap 'if [ -n "$host" ]; then kill -9 "$host" 2>/dev/null || true; fi; rm -rf "$work"' EXIT
export HOME="$work"

release="$work/release"
steam="$work/steam_osx"
mkdir "$release"
cp "$bootstrap" "$release/libmillennium_bootstrap.dylib"
"${cc[@]}" -framework CoreFoundation -o "$steam" "$(dirname "$0")/exit_fixture.c"
"${cc[@]}" -x c -o "$release/plugin_host" - <<'EOC'
#include <unistd.h>
int main(void) { alarm(20); for (;;) pause(); }
EOC
"${cc[@]}" -dynamiclib -x c -o "$release/libmillennium_hhx64.dylib" - <<< "int unused;"
cp "$release/libmillennium_hhx64.dylib" "$release/libmillennium_child_hook.dylib"
"${cc[@]}" -dynamiclib -x c -o "$release/libmillennium.dylib" - <<'EOC'
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int StartMillennium(void) { return 0; }
int StopMillennium(void)
{
    puts("stop");
    fflush(stdout);
    while (getenv("STOP_HANGS")) pause();
    return 0;
}
EOC

fail() {
    echo "$1" >&2
    cat "$work/out" >&2
    exit 1
}

# Runs one exit and leaves what the process printed, without the host line, in $printed.
run() {
    "$steam" "$release/libmillennium_bootstrap.dylib" "$release/plugin_host" "$1" > "$work/out" &
    local pid=$! waited=0
    while kill -0 "$pid" 2>/dev/null; do
        sleep 0.1
        waited=$((waited + 1))
        if [ "$waited" -gt 80 ]; then
            kill -9 "$pid"
            fail "$1: the exit was not bounded"
        fi
    done
    wait "$pid" || fail "$1: exited with an error"
    host=$(sed -n 's/^host //p' "$work/out")
    test -n "$host" || fail "$1: no plugin host started"
    printed=$(grep -v '^host ' "$work/out" | tr '\n' ' ')
}

host_is_gone() {
    for _ in 1 2 3 4 5 6 7 8 9 10; do
        kill -0 "$host" 2>/dev/null || { host=; return 0; }
        sleep 0.1
    done
    return 1
}

# A normal exit: the runtime stops first and only once, and the watchdog kills nothing.
run main
test "$printed" = "stop atexit " || fail "main: the runtime must stop once, before the atexit handlers"
kill -0 "$host" 2>/dev/null || fail "main: a normal exit must not kill the plugin hosts"
kill -9 "$host"
host=

# exit() on another thread doesn't run the main thread's guard, so the destructor stops the runtime.
run thread
test "$printed" = "atexit stop " || fail "thread: the runtime must still stop once"
kill -9 "$host"
host=

# An exit handler that never returns, as Steam's chromehtml.dylib can have.
run hang
test "$printed" = "stop atexit " || fail "hang: unexpected order"
host_is_gone || fail "hang: the plugin host outlived Steam"

# The runtime's own shutdown hangs.
STOP_HANGS=1 run main
test "$printed" = "stop " || fail "stop hangs: unexpected order"
host_is_gone || fail "stop hangs: the plugin host outlived Steam"
