#!/usr/bin/env bash
# Usage: Tests/gui/run-gui-test.sh <script.py> [natron-binary]
#
# Runs a Natron GUI test script under a GLX-capable Xvfb and exits with the script's status
# (124 on timeout). Meant for the natron-dev container, e.g.
#   docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && Tests/gui/run-gui-test.sh Tests/gui/viewer_error_scrub.py'
#
# Plain xvfb-run aborts there with "Could not initialize GLX": /etc/ld.so.preload forces a glvnd
# libGL without a mesa vendor, which Xvfb and Natron would both pick up. Xvfb therefore runs
# against /usr/lib64, and Natron gets only the system GL libraries through a directory of
# symlinks (all of /usr/lib64 first would shadow the ASWF freetype, harfbuzz, zlib...).
#
# An AppImage binary (name ending in .AppImage) is extracted once into a temp directory and its
# AppRun is launched, so no FUSE is needed. Its bundled plugins and libraries are used as shipped,
# with two test-only additions: PySide6.QtTest from the container's matching PySide6, only for a
# script that names QtTest or QTest (the bundle leaves QtTest out, and a host without PySide6 has to
# be able to run the scripts that don't need it), and an oiiotool shim that keeps the
# container's library path. It runs under a throwaway HOME seeded only with
# checkForUpdates=false, so it neither depends on nor rewrites the container's Natron settings
# and caches, and the first-run "check for updates?" question cannot block the script.
#
# Startup scripts a test needs live in <script>.natronpath/, which is put on NATRON_PLUGIN_PATH.
#
# GUI_TEST_HOST_DISPLAY=:0 skips Xvfb, the GL symlinks and the mesa software-GL settings and runs
# against an existing display with the host's own glvnd (the caller's XAUTHORITY applies). It
# refuses a software renderer unless GUI_TEST_ALLOW_SOFTWARE_GL=1.
#
# A run still going DUMP_LEAD seconds before the timeout gets its Natron process's native stacks
# (native-stacks.sh) in native-stacks.txt and a grab of the display in screen.png, while guitest.py
# writes the active modal widget and the Python stacks to modal.txt a little earlier; a failed run
# names those files and prints the top of the native stacks.
#
# Environment: NATRON_GUI_TEST_OUT (screenshots, results.txt and natron.log, default build/gui-test-out),
# GUI_TEST_TIMEOUT (seconds, default 300), GUI_TEST_DISPLAY (default 79).
#
# Crash diagnosis, both off by default since they change timing: NATRON_GUI_GDB=1 runs Natron under
# gdb and leaves an all-threads backtrace in natron.log; NATRON_GUI_MALLOC_CHECK=1 sets MALLOC_CHECK_=3.
set -u

if [ $# -lt 1 ]; then
    echo "usage: $0 <script.py> [natron-binary]" >&2
    exit 2
fi

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SCRIPT="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
NATRON="${2:-$ROOT/build/release/App/Natron}"
TIMEOUT="${GUI_TEST_TIMEOUT:-300}"
DISPLAY_NUM="${GUI_TEST_DISPLAY:-79}"
OUT="${NATRON_GUI_TEST_OUT:-$ROOT/build/gui-test-out}"
SCREEN_SIZE=1920x1080

if [ ! -f "$SCRIPT" ]; then
    echo "no such script: $1" >&2
    exit 2
fi
APPIMAGE=0
case "$NATRON" in
    *.AppImage) APPIMAGE=1 ;;
esac
if [ "$APPIMAGE" -eq 1 ] && [ -f "$NATRON" ]; then
    NATRON="$(cd "$(dirname "$NATRON")" && pwd)/$(basename "$NATRON")"
    chmod +x "$NATRON"
fi
if [ ! -x "$NATRON" ]; then
    echo "no Natron binary at $NATRON" >&2
    exit 2
fi
mkdir -p "$OUT"

GLDIR="$(mktemp -d)"
XPID=""
EXTRACT_DIR=""
WATCH_PID=""
cleanup() {
    if [ -n "$WATCH_PID" ]; then
        kill "$WATCH_PID" 2>/dev/null
        wait "$WATCH_PID" 2>/dev/null
    fi
    if [ -n "$XPID" ]; then
        kill "$XPID" 2>/dev/null
        wait "$XPID" 2>/dev/null
    fi
    rm -rf "$GLDIR"
    if [ -n "$EXTRACT_DIR" ]; then
        rm -rf "$EXTRACT_DIR"
    fi
}
trap cleanup EXIT

if [ "$APPIMAGE" -eq 1 ]; then
    EXTRACT_DIR="$(mktemp -d)"
    if ! (cd "$EXTRACT_DIR" && "$NATRON" --appimage-extract > /dev/null 2>&1) \
        || [ ! -x "$EXTRACT_DIR/squashfs-root/AppRun" ]; then
        echo "could not extract $NATRON" >&2
        exit 2
    fi
    NATRON="$EXTRACT_DIR/squashfs-root/AppRun"

    # A helper module beside the script that uses QtTest needs it as much as the script does.
    QTTEST_SOURCES=("$SCRIPT")
    for module in $(sed -n 's/^[[:space:]]*\(from\|import\)[[:space:]]\+\([A-Za-z0-9_]\+\).*/\2/p' "$SCRIPT" | sort -u); do
        if [ -f "$(dirname "$SCRIPT")/$module.py" ]; then
            QTTEST_SOURCES+=("$(dirname "$SCRIPT")/$module.py")
        fi
    done
    if grep -Eq 'QtTest|QTest' "${QTTEST_SOURCES[@]}"; then
        BUNDLE_PYSIDE="$(ls -d "$EXTRACT_DIR"/squashfs-root/lib/python3*/site-packages/PySide6 2>/dev/null | head -n 1)"
        HOST_PYSIDE="$(python3 -c 'import os, PySide6; print(os.path.dirname(PySide6.__file__))' 2>/dev/null)"
        if [ -z "$BUNDLE_PYSIDE" ] || [ -z "$HOST_PYSIDE" ]; then
            echo "no PySide6 in the bundle or in the container's python3" >&2
            exit 2
        fi
        if [ ! -e "$BUNDLE_PYSIDE/QtTest.abi3.so" ]; then
            if ! cmp -s "$BUNDLE_PYSIDE/_git_pyside_version.py" "$HOST_PYSIDE/_git_pyside_version.py"; then
                echo "the container's PySide6 ($HOST_PYSIDE) is not the bundle's version; cannot add QtTest" >&2
                exit 2
            fi
            QTTEST_LIB="$(ldd "$HOST_PYSIDE/QtTest.abi3.so" 2>/dev/null | sed -n 's/^[[:space:]]*libQt6Test\.so\.6 => \([^ ]*\).*/\1/p')"
            if [ -z "$QTTEST_LIB" ]; then
                echo "cannot find PySide6.QtTest or libQt6Test.so.6 in the container" >&2
                exit 2
            fi
            # QtTest.abi3.so's RUNPATH starts with $ORIGIN, so libQt6Test goes beside it.
            cp "$HOST_PYSIDE/QtTest.abi3.so" "$BUNDLE_PYSIDE/"
            cp -L "$QTTEST_LIB" "$BUNDLE_PYSIDE/libQt6Test.so.6"
        fi
    fi

    TEST_HOME="$EXTRACT_DIR/home"
    mkdir -p "$TEST_HOME/.config/INRIA" "$TEST_HOME/.cache"
    printf '[General]\ncheckForUpdates=false\n' > "$TEST_HOME/.config/INRIA/Natron.conf"

    # Scripts write fixtures with the container's oiiotool, which needs the library path that
    # Natron itself must not see.
    TOOL_DIR="$EXTRACT_DIR/tools"
    mkdir -p "$TOOL_DIR"
    if OIIOTOOL="$(command -v oiiotool)"; then
        printf '#!/bin/bash\nLD_LIBRARY_PATH=%q exec %q "$@"\n' "${LD_LIBRARY_PATH:-}" "$OIIOTOOL" > "$TOOL_DIR/oiiotool"
        chmod +x "$TOOL_DIR/oiiotool"
    fi
fi

HOST_DISPLAY="${GUI_TEST_HOST_DISPLAY:-}"
if [ -n "$HOST_DISPLAY" ]; then
    # The library path Natron gets in host mode, which the GL probe must see too.
    if [ "$APPIMAGE" -eq 1 ]; then
        HOST_LD_ENV=(-u LD_LIBRARY_PATH)
    else
        HOST_LD_ENV=(LD_LIBRARY_PATH=/usr/local/lib:/usr/local/lib64)
    fi
    if command -v xset > /dev/null 2>&1; then
        display_ok() { env -u LD_LIBRARY_PATH xset -display "$HOST_DISPLAY" q > /dev/null 2>&1; }
    elif command -v xdpyinfo > /dev/null 2>&1; then
        display_ok() { env -u LD_LIBRARY_PATH xdpyinfo -display "$HOST_DISPLAY" > /dev/null 2>&1; }
    elif command -v glxinfo > /dev/null 2>&1; then
        display_ok() { env -u LD_LIBRARY_PATH glxinfo -display "$HOST_DISPLAY" -B > /dev/null 2>&1; }
    else
        echo "none of xset, xdpyinfo or glxinfo found; cannot probe display $HOST_DISPLAY" >&2
        exit 2
    fi
    if ! display_ok; then
        echo "cannot open host display $HOST_DISPLAY (check DISPLAY value and XAUTHORITY)" >&2
        exit 2
    fi
    if command -v glxinfo > /dev/null 2>&1; then
        GL_RENDERER="$(DISPLAY="$HOST_DISPLAY" env "${HOST_LD_ENV[@]}" glxinfo -B 2>/dev/null | sed -n 's/^OpenGL renderer string: //p')"
        if [ -z "$GL_RENDERER" ]; then
            echo "glxinfo reported no GL renderer on $HOST_DISPLAY" >&2
            exit 2
        fi
        echo "host display $HOST_DISPLAY GL renderer: $GL_RENDERER"
        case "$GL_RENDERER" in
            *llvmpipe*|*softpipe*|*swrast*)
                if [ "${GUI_TEST_ALLOW_SOFTWARE_GL:-0}" != "1" ]; then
                    echo "host display $HOST_DISPLAY uses a software GL renderer; set GUI_TEST_ALLOW_SOFTWARE_GL=1 to run anyway" >&2
                    exit 2
                fi
                ;;
        esac
    else
        echo "glxinfo not found; GL renderer of $HOST_DISPLAY not checked" >&2
    fi
else
    for lib in libGLX.so.0 libGL.so.1 libOpenGL.so.0 libGLdispatch.so.0 libEGL.so.1 libGLX_mesa.so.0 libLLVM.so.21.1; do
        if [ ! -e "/usr/lib64/$lib" ]; then
            echo "missing /usr/lib64/$lib" >&2
            exit 2
        fi
        ln -s "/usr/lib64/$lib" "$GLDIR/$lib"
    done

    if [ -e "/tmp/.X11-unix/X$DISPLAY_NUM" ] || [ -e "/tmp/.X$DISPLAY_NUM-lock" ]; then
        echo "display :$DISPLAY_NUM is already in use (set GUI_TEST_DISPLAY or stop the old Xvfb)" >&2
        exit 2
    fi
    LD_LIBRARY_PATH=/usr/lib64 Xvfb ":$DISPLAY_NUM" -screen 0 "${SCREEN_SIZE}x24" +extension GLX > /dev/null 2>&1 &
    XPID=$!
    # /tmp/.X11-unix is root-owned in the container, so Xvfb listens on an abstract socket only and
    # no socket file ever appears; ask the server itself whether it is up.
    ready=0
    for _ in $(seq 1 100); do
        if xset -display ":$DISPLAY_NUM" q > /dev/null 2>&1; then
            ready=1
            break
        fi
        if ! kill -0 "$XPID" 2>/dev/null; then
            break
        fi
        sleep 0.1
    done
    if [ "$ready" -ne 1 ]; then
        echo "Xvfb failed to start on :$DISPLAY_NUM" >&2
        exit 2
    fi
fi

cd "$ROOT" || exit 2
if [ "$APPIMAGE" -eq 1 ]; then
    # The bundle carries its own plugins and libraries; /usr/local would shadow them.
    if [ -n "$HOST_DISPLAY" ]; then
        unset LD_LIBRARY_PATH
    else
        export LD_LIBRARY_PATH="$GLDIR"
    fi
    export HOME="$TEST_HOME" XDG_CONFIG_HOME="$TEST_HOME/.config" XDG_CACHE_HOME="$TEST_HOME/.cache"
    export PATH="$TOOL_DIR:$PATH"
else
    export OFX_PLUGIN_PATH="$ROOT/build/assets/Plugins"
    if [ -n "$HOST_DISPLAY" ]; then
        export LD_LIBRARY_PATH="/usr/local/lib:/usr/local/lib64"
    else
        export LD_LIBRARY_PATH="$GLDIR:/usr/local/lib:/usr/local/lib64"
    fi
fi
if [ -n "$HOST_DISPLAY" ]; then
    export DISPLAY="$HOST_DISPLAY"
    unset WAYLAND_DISPLAY
    export QT_QPA_PLATFORM=xcb
else
    export DISPLAY=":$DISPLAY_NUM" LIBGL_ALWAYS_SOFTWARE=1 __GLX_VENDOR_LIBRARY_NAME=mesa
fi
export NATRON_GUI_TEST_ROOT="$ROOT" NATRON_GUI_TEST_OUT="$OUT" GUI_TEST_SCREEN_SIZE="$SCREEN_SIZE"
# Registers the test-only nodes (Engine/Nodes/Test/) that GUI scripts create; a normal session never has them.
export NATRON_GUI_TEST_NODES=1
# A script that starts a second Natron (a live session's client) runs the same binary on the same display.
NATRON_GUI_TEST_BINARY="$(cd "$(dirname "$NATRON")" && pwd)/$(basename "$NATRON")"
NATRON_GUI_TEST_SCRIPT="$(cd "$(dirname "$SCRIPT")" && pwd)/$(basename "$SCRIPT")"
export NATRON_GUI_TEST_BINARY NATRON_GUI_TEST_SCRIPT

# A script that needs startup scripts (init.py, initGui.py) keeps them in <script>.natronpath/
# beside it: they must be on the search path before Natron starts, long before the script runs.
SEARCH_DIR="${SCRIPT%.py}.natronpath"
if [ -d "$SEARCH_DIR" ]; then
    export NATRON_PLUGIN_PATH="$SEARCH_DIR${NATRON_PLUGIN_PATH:+:$NATRON_PLUGIN_PATH}"
fi
# USD plugins a script needs (kinds, for one) go in <script>.pxrplugins/: USD reads its plugin
# path once, when its plugin library loads, so they too must be known before Natron starts.
PXR_PLUGINS_DIR="${SCRIPT%.py}.pxrplugins"
if [ -d "$PXR_PLUGINS_DIR" ]; then
    export PXR_PLUGINPATH_NAME="$PXR_PLUGINS_DIR${PXR_PLUGINPATH_NAME:+:$PXR_PLUGINPATH_NAME}"
fi
# Environment a script needs from launch (the GPU context reads NATRON_GPU and NATRON_GPU_DEVICE
# before any script runs) goes in <script>.environment: one NATRON_*=value per line, taken
# literally, with blank lines and # comments skipped. Only NATRON_ names are taken, so that a
# script cannot change what the runner itself relies on, such as PATH or LD_LIBRARY_PATH.
ENV_FILE="${SCRIPT%.py}.environment"
if [ -f "$ENV_FILE" ]; then
    while IFS= read -r line || [ -n "$line" ]; do
        line="${line%$'\r'}"
        case "$line" in
            '' | '#'*) continue ;;
        esac
        name="${line%%=*}"
        if [ "$name" = "$line" ] || ! [[ "$name" =~ ^NATRON_[A-Z0-9_]+$ ]]; then
            echo "$ENV_FILE: not a NATRON_NAME=value line: $line" >&2
            exit 2
        fi
        export "$name=${line#*=}"
    done < "$ENV_FILE"
fi

if [ "$APPIMAGE" -eq 0 ] && [ ! -d "$OFX_PLUGIN_PATH" ]; then
    echo "OFX_PLUGIN_PATH $OFX_PLUGIN_PATH does not exist" >&2
    exit 2
fi

# Natron's output goes to a file: a caller that stops draining our stdout would otherwise block
# Natron on a write and turn any failure into a timeout.
rm -f "${OUT:?}/results.txt" "${OUT:?}/bench_progress.oom" "${OUT:?}/native-stacks.txt" "${OUT:?}/modal.txt" \
    "${OUT:?}/screen.png" "${OUT:?}/watchdog.txt"

# NATRON_GUI_MALLOC_CHECK=1 makes glibc abort at the first bad free instead of a later, unrelated
# allocation. Off by default: the checking allocator changes the timing stall budgets and benches measure.
if [ "${NATRON_GUI_MALLOC_CHECK:-0}" = 1 ]; then
    export MALLOC_CHECK_=3
fi
# NATRON_GUI_GDB=1 runs Natron under gdb so a crash leaves an all-threads backtrace in natron.log.
# Off by default: ptrace slows startup and changes timing. SIGTERM must reach Natron untouched so
# the timeout still stops it; -return-child-result keeps Natron's exit status as ours.
# AppRun and bin/Natron are shell scripts that end in exec, so gdb starts bash on the script and
# follows each exec down to Natron.bin, keeping the environment the launchers set up.
GDB_PREFIX=()
GDB_LAUNCH=()
if [ "${NATRON_GUI_GDB:-0}" = 1 ]; then
    if command -v gdb > /dev/null 2>&1; then
        GDB_PREFIX=(gdb -q -batch -return-child-result
            -ex 'set pagination off'
            -ex 'handle SIGPIPE nostop noprint pass'
            -ex 'handle SIGTERM nostop noprint pass'
            -ex run
            -ex 'thread apply all bt 40'
            --args)
        if [ "$(head -c 4 "$NATRON" 2> /dev/null | od -An -c | tr -d ' ')" != '177ELF' ]; then
            GDB_LAUNCH=(/bin/bash)
        fi
    else
        echo "NATRON_GUI_GDB=1 but gdb is not installed; running without it" >&2
    fi
fi

# The dump's budget plus time for its output to land before the kill. A timeout too short for the
# full budget gets a proportionally shorter one; below 40 s there is no room for a dump at all.
DUMP_BUDGET=60
DUMP_LEAD=75
if [ "$TIMEOUT" -le $((DUMP_LEAD + 30)) ]; then
    DUMP_LEAD=$((TIMEOUT / 2))
    DUMP_BUDGET=$((DUMP_LEAD - 10))
    if [ "$DUMP_BUDGET" -lt 10 ]; then
        DUMP_LEAD=0
    fi
fi
export GUI_TEST_TIMEOUT="$TIMEOUT" NATRON_GUI_TEST_DUMP_LEAD_S="$DUMP_LEAD"

# The process to dump is the first descendant of timeout that is neither a shell, a launcher nor gdb:
# an AppImage's AppRun and the bundle's shims are shell scripts that exec Natron.
natron_process() {
    local queue=("$1") pid child exe
    while [ "${#queue[@]}" -gt 0 ]; do
        pid="${queue[0]}"
        queue=("${queue[@]:1}")
        for child in $(cat /proc/"$pid"/task/*/children 2>/dev/null); do
            exe="$(readlink /proc/"$child"/exe 2>/dev/null)"
            case "${exe##*/}" in
                ''|bash|sh|dash|timeout|AppRun|gdb) queue+=("$child") ;;
                *) echo "$child"; return 0 ;;
            esac
        done
    done
    return 1
}

# Seconds left before the deadline in $1, at most 20 for one grab tool.
grab_time() {
    local left=$(($1 - SECONDS))
    [ "$left" -gt 20 ] && left=20
    echo "$left"
}

grab_screen() {
    local deadline=$1 t
    if command -v import > /dev/null 2>&1; then
        t="$(grab_time "$deadline")"
        [ "$t" -gt 0 ] || return 1
        env -u LD_LIBRARY_PATH timeout "$t" import -display "$DISPLAY" -window root "$OUT/screen.png" > /dev/null 2>&1 \
            && return 0
    fi
    if command -v xwd > /dev/null 2>&1 && command -v convert > /dev/null 2>&1; then
        t="$(grab_time "$deadline")"
        [ "$t" -gt 0 ] || return 1
        env -u LD_LIBRARY_PATH timeout "$t" xwd -display "$DISPLAY" -root -silent 2>/dev/null \
            | env -u LD_LIBRARY_PATH timeout "$t" convert xwd:- "$OUT/screen.png" > /dev/null 2>&1 && return 0
    fi
    return 1
}

# Natron's SIGTERM handler only asks the main thread to quit, so a hung one needs the SIGKILL too.
timeout -k 30 "$TIMEOUT" "${GDB_PREFIX[@]}" "${GDB_LAUNCH[@]}" "$NATRON" "$SCRIPT" > "$OUT/natron.log" 2>&1 < /dev/null &
TIMEOUT_PID=$!
if [ "$DUMP_LEAD" -gt 0 ]; then
    (
        # The trap goes in before the sleep starts so that no TERM can orphan the sleep; the sleep runs
        # in the background so that a TERM ends it at once.
        trap 'kill $(jobs -p) 2>/dev/null; exit 0' TERM
        sleep "$((TIMEOUT - DUMP_LEAD))" &
        wait "$!"
        # Once dumping, the main shell waits for the dump to finish rather than orphan it.
        trap '' TERM
        # The grab comes first, while Natron is still on screen, and takes at most half the budget.
        deadline=$((SECONDS + DUMP_BUDGET))
        grabbed=1
        grab_screen "$((SECONDS + DUMP_BUDGET / 2))" || grabbed=0
        left=$((deadline - SECONDS))
        [ "$left" -gt 0 ] || left=0
        if target="$(natron_process "$TIMEOUT_PID")"; then
            "$ROOT/Tests/gui/native-stacks.sh" "$target" "$OUT/native-stacks.txt" "$left"
        else
            echo "no Natron process found below timeout pid $TIMEOUT_PID" > "$OUT/native-stacks.txt"
        fi
        if [ "$grabbed" -eq 0 ]; then
            echo "--- no screen grab: neither import nor xwd with convert worked on $DISPLAY in time" >> "$OUT/native-stacks.txt"
        fi
    ) &
    WATCH_PID=$!
fi
wait "$TIMEOUT_PID"
rc=$?
if [ -n "$WATCH_PID" ]; then
    kill "$WATCH_PID" 2>/dev/null
    wait "$WATCH_PID" 2>/dev/null
    WATCH_PID=""
fi
# A run that passed after the dump began keeps no hang report.
if [ "$rc" -eq 0 ]; then
    rm -f "${OUT:?}/native-stacks.txt" "${OUT:?}/modal.txt" "${OUT:?}/screen.png"
fi
if [ -f "$OUT/results.txt" ]; then
    cat "$OUT/results.txt"
else
    echo "no results.txt was written"
fi
if [ "$rc" -ne 0 ]; then
    echo "--- last lines of $OUT/natron.log"
    tail -n 30 "$OUT/natron.log"
    for f in modal.txt native-stacks.txt screen.png watchdog.txt; do
        if [ -s "$OUT/$f" ]; then
            echo "--- hang report: $OUT/$f"
        fi
    done
    if [ -f "$OUT/native-stacks.txt" ]; then
        stacks="$OUT/native-stacks.txt"
        main_pid="$(sed -n 's/^native stacks of pid \([0-9]*\) .*/\1/p' "$stacks" | head -n 1)"
        # The main thread's block: eu-stack's "TID <pid>:", gdb's "Thread 1 " (which gdb prints last)
        # or the fallback's "TID <pid> (", up to the next thread or section.
        main_thread="$(awk -v tid="TID ${main_pid:-none}" '
            $0 == tid ":" || index($0, tid " (") == 1 || /^Thread 1 / { inside = 1; print; next }
            inside && (/^TID [0-9]+/ || /^Thread [0-9]+ / || /^--- /) { inside = 0 }
            inside { print }' "$stacks")"
        if [ -n "$main_thread" ]; then
            echo "--- header and main thread of $stacks"
            awk '/^--- / { exit } { print }' "$stacks"
            printf '%s\n' "$main_thread" | head -n 40
        else
            echo "--- first lines of $stacks"
            head -n 40 "$stacks"
        fi
    fi
fi
if [ -f "$OUT/bench_progress.oom" ]; then
    echo "FAIL out of memory: killed by the memory watchdog or the kernel (see out_of_memory in the results, and bench_progress.rss)"
elif [ "$rc" -eq 124 ]; then
    echo "FAIL timed out after ${TIMEOUT}s"
elif [ "$rc" -eq 137 ]; then
    echo "FAIL killed with SIGKILL (exit 137), not necessarily a timeout; no memory watchdog record, check dmesg for the OOM killer"
fi
echo "natron exit=$rc (results in $OUT)"
exit "$rc"
