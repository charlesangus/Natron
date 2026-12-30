#!/usr/bin/env bash
# Usage: tools/docs/screenshots/capture.sh <AppImage> <outdir> [scene ...]
#
# Captures the docs screenshots: runs each scene script (scenes/<scene>.py; by default every one
# whose name does not start with "_") in the AppImage under a GLX-capable Xvfb at 1920x1080, with
# a fresh HOME per scene, and writes <outdir>/<scene>.png. Exits nonzero if any scene fails, or
# if any PNG is missing, a single colour, or over 300 KB.
#
# Environment: DOCS_SHOTS_LOG_DIR (per-scene natron.log and results.txt, default
# build/docs-shots-logs), DOCS_SHOTS_TIMEOUT (seconds per scene, default 300).
set -u

if [ $# -lt 2 ]; then
    echo "usage: $0 <AppImage> <outdir> [scene ...]" >&2
    exit 2
fi

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
SCENES_DIR="$HERE/scenes"
APPIMAGE="$1"
OUTDIR="$2"
shift 2
TIMEOUT="${DOCS_SHOTS_TIMEOUT:-300}"
# The scene's own watchdog fires well before timeout(1), so a stuck scene says what it waited on.
WATCHDOG=$((TIMEOUT * 3 / 4))
LOG_DIR="${DOCS_SHOTS_LOG_DIR:-$ROOT/build/docs-shots-logs}"
SCREEN_SIZE=1920x1080
MAX_BYTES=$((300 * 1024))

if [ ! -f "$APPIMAGE" ]; then
    echo "no AppImage at $APPIMAGE" >&2
    exit 2
fi
APPIMAGE="$(cd "$(dirname "$APPIMAGE")" && pwd)/$(basename "$APPIMAGE")"
mkdir -p "$OUTDIR" "$LOG_DIR" || exit 2
OUTDIR="$(cd "$OUTDIR" && pwd)"
LOG_DIR="$(cd "$LOG_DIR" && pwd)"

SCENES=()
if [ $# -gt 0 ]; then
    SCENES=("$@")
else
    for path in "$SCENES_DIR"/*.py; do
        name="$(basename "$path" .py)"
        case "$name" in
            _*) ;;
            *) SCENES+=("$name") ;;
        esac
    done
fi
for name in "${SCENES[@]}"; do
    if [ ! -f "$SCENES_DIR/$name.py" ]; then
        echo "no such scene: $SCENES_DIR/$name.py" >&2
        exit 2
    fi
done

for tool in Xvfb timeout python3; do
    if ! command -v "$tool" > /dev/null 2>&1; then
        echo "$tool is required" >&2
        exit 2
    fi
done

WORK="$(mktemp -d)"
XPID=""
cleanup() {
    if [ -n "$XPID" ]; then
        kill "$XPID" 2>/dev/null
        wait "$XPID" 2>/dev/null
    fi
    rm -rf "${WORK:?}"
}
trap cleanup EXIT

chmod +x "$APPIMAGE" 2>/dev/null
if ! (cd "$WORK" && env -u LD_LIBRARY_PATH "$APPIMAGE" --appimage-extract > /dev/null 2>&1) \
    || [ ! -x "$WORK/squashfs-root/AppRun" ]; then
    echo "could not extract $APPIMAGE" >&2
    exit 2
fi
APPRUN="$WORK/squashfs-root/AppRun"

# In the natron-dev/CI image /etc/ld.so.preload forces a glvnd libGL with no mesa vendor, which
# makes plain Xvfb abort on GLX: Xvfb gets /usr/lib64 and Natron only the system GL libraries
# through a directory of symlinks, as all of /usr/lib64 would shadow the bundle's own libraries.
XVFB_ENV=()
NATRON_ENV=()
if [ -e /etc/ld.so.preload ] && [ -e /usr/lib64/libGLX_mesa.so.0 ]; then
    GLDIR="$WORK/gl"
    mkdir -p "$GLDIR"
    for lib in /usr/lib64/libGLX.so.0 /usr/lib64/libGL.so.1 /usr/lib64/libOpenGL.so.0 \
        /usr/lib64/libGLdispatch.so.0 /usr/lib64/libEGL.so.1 /usr/lib64/libGLX_mesa.so.0 \
        /usr/lib64/libLLVM*.so*; do
        if [ -e "$lib" ]; then
            ln -s "$lib" "$GLDIR/$(basename "$lib")"
        fi
    done
    XVFB_ENV=(LD_LIBRARY_PATH=/usr/lib64)
    NATRON_ENV=(LD_LIBRARY_PATH="$GLDIR")
fi

# -displayfd picks a free display and reports it once the server accepts connections, so
# neither a guessed number nor the socket file (absent in the container) is needed.
env -u LD_LIBRARY_PATH ${XVFB_ENV[@]+"${XVFB_ENV[@]}"} Xvfb -displayfd 3 -screen 0 "${SCREEN_SIZE}x24" +extension GLX -nolisten tcp \
    3> "$WORK/display" > "$LOG_DIR/xvfb.log" 2>&1 &
XPID=$!
DISPLAY_NUM=""
for _ in $(seq 1 100); do
    DISPLAY_NUM="$(tr -dc '0-9' < "$WORK/display")"
    if [ -n "$DISPLAY_NUM" ] || ! kill -0 "$XPID" 2>/dev/null; then
        break
    fi
    sleep 0.1
done
if [ -z "$DISPLAY_NUM" ]; then
    echo "Xvfb failed to start (see $LOG_DIR/xvfb.log)" >&2
    exit 2
fi

# Prints why the PNG is unusable and exits nonzero, or exits 0 if it has at least two colours.
check_png() {
    python3 -I - "$1" <<'EOF'
import struct
import sys
import zlib

path = sys.argv[1]
with open(path, "rb") as f:
    data = f.read()
if data[:8] != b"\x89PNG\r\n\x1a\n":
    sys.exit("not a PNG")
pos, ihdr, plte, idat = 8, None, None, []
while pos + 8 <= len(data):
    size, kind = struct.unpack(">I4s", data[pos:pos + 8])
    body = data[pos + 8:pos + 8 + size]
    pos += 12 + size
    if kind == b"IHDR":
        ihdr = struct.unpack(">IIBBBBB", body)
    elif kind == b"PLTE":
        plte = body
    elif kind == b"IDAT":
        idat.append(body)
    elif kind == b"IEND":
        break
if ihdr is None or not idat:
    sys.exit("truncated PNG")
width, height, depth, ctype, _, _, interlace = ihdr
channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(ctype)
if channels is None or interlace or depth == 16 or (depth < 8 and ctype not in (0, 3)):
    sys.exit("unsupported PNG layout (depth %d, colour type %d, interlace %d)" % (depth, ctype, interlace))
raw = zlib.decompress(b"".join(idat))
bpp = max(1, channels * depth // 8)
stride = (width * channels * depth + 7) // 8
prev = bytearray(stride)
colours = set()
for y in range(height):
    start = y * (stride + 1)
    kind = raw[start]
    line = bytearray(raw[start + 1:start + 1 + stride])
    if kind == 1:
        for i in range(bpp, stride):
            line[i] = (line[i] + line[i - bpp]) & 0xFF
    elif kind == 2:
        line = bytearray((a + b) & 0xFF for a, b in zip(line, prev))
    elif kind == 3:
        for i in range(stride):
            left = line[i - bpp] if i >= bpp else 0
            line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
    elif kind == 4:
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            p = a + b - c
            pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
            line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 0xFF
    if depth < 8:
        mask = (1 << depth) - 1
        samples = [(line[(x * depth) // 8] >> (8 - depth - (x * depth) % 8)) & mask for x in range(width)]
        values = set(samples)
    elif channels == 1:
        values = set(line)
    else:
        values = set(bytes(line[i:i + channels]) for i in range(0, stride, channels))
    if ctype == 3:
        if plte is None:
            sys.exit("indexed PNG without a palette")
        values = set(plte[3 * v:3 * v + 3] for v in values)
    colours |= values
    if len(colours) > 1:
        sys.exit(0)
    prev = line
sys.exit("a single colour")
EOF
}

failures=()
for name in "${SCENES[@]}"; do
    png="$OUTDIR/$name.png"
    scene_log="$LOG_DIR/$name"
    scene_home="$WORK/home-$name"
    mkdir -p "$scene_log" "$scene_home/.config/INRIA" "$scene_home/.cache"
    rm -f "$png" "$scene_log/results.txt"
    # Settings are read before any script runs; without this a fresh HOME stops at a modal
    # "check for updates?" question.
    printf '[General]\ncheckForUpdates=false\n' > "$scene_home/.config/INRIA/Natron.conf"

    echo "== $name"
    (
        cd "$ROOT" || exit 2
        env -u LD_LIBRARY_PATH -u WAYLAND_DISPLAY -u OFX_PLUGIN_PATH -u NATRON_PLUGIN_PATH \
            -u PYTHONPATH -u PYTHONHOME ${NATRON_ENV[@]+"${NATRON_ENV[@]}"} \
            HOME="$scene_home" XDG_CONFIG_HOME="$scene_home/.config" XDG_CACHE_HOME="$scene_home/.cache" \
            DISPLAY=":$DISPLAY_NUM" QT_QPA_PLATFORM=xcb LIBGL_ALWAYS_SOFTWARE=1 __GLX_VENDOR_LIBRARY_NAME=mesa \
            NATRON_GUI_TEST_ROOT="$ROOT" NATRON_GUI_TEST_OUT="$scene_log" GUI_TEST_SCREEN_SIZE="$SCREEN_SIZE" \
            DOCS_SHOT_PATH="$png" DOCS_SHOT_MAX_BYTES="$MAX_BYTES" DOCS_SHOT_WATCHDOG_S="$WATCHDOG" \
            timeout -k 30 "$TIMEOUT" "$APPRUN" "$SCENES_DIR/$name.py" > "$scene_log/natron.log" 2>&1 < /dev/null
    )
    rc=$?

    problem=""
    if [ "$rc" -eq 124 ]; then
        problem="timed out after ${TIMEOUT}s"
    elif [ "$rc" -ne 0 ]; then
        problem="Natron exited with $rc"
    elif [ ! -s "$png" ]; then
        problem="no PNG written"
    elif [ "$(wc -c < "$png")" -gt "$MAX_BYTES" ]; then
        problem="$(wc -c < "$png") bytes, over $MAX_BYTES"
    elif ! why="$(check_png "$png" 2>&1)"; then
        problem="unusable PNG: $why"
    fi

    if [ -n "$problem" ]; then
        echo "FAIL $name: $problem"
        if [ -f "$scene_log/results.txt" ]; then
            grep -E '^(FAIL|NOTE)' "$scene_log/results.txt"
        fi
        echo "--- last lines of $scene_log/natron.log"
        tail -n 20 "$scene_log/natron.log"
        failures+=("$name")
    else
        echo "ok   $name: $png ($(wc -c < "$png") bytes)"
    fi
done

if [ "${#failures[@]}" -gt 0 ]; then
    echo "${#failures[@]} of ${#SCENES[@]} scene(s) failed: ${failures[*]} (logs in $LOG_DIR)"
    exit 1
fi
echo "all ${#SCENES[@]} scene(s) captured in $OUTDIR"
