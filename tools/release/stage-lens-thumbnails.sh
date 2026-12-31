#!/usr/bin/env bash
# Render the lens database's flare thumbnails with the staged NatronRenderer and install
# Resources/optics/thumbnails.zip into the staged bundle. Never fails the package: a render problem
# prints a WARNING and the bundle ships without the archive (or with placeholder thumbnails).
#
# The archive is cached in <build-dir>/lens-thumbnails/ under a header of the database archive's
# sha256 and a renderer version, and rendered again only when either changes.
set -uo pipefail

if [[ $# -ne 3 ]]; then
    echo "Usage: stage-lens-thumbnails.sh <build-dir> <staging-dir> <source-dir>" >&2
    exit 1
fi

BUILD_DIR="$1"
STAGE_DIR="$2"
SOURCE_DIR="$3"

SCRIPT="$SOURCE_DIR/tools/optics/render_thumbnails.py"
DATABASE="$STAGE_DIR/Resources/optics/lenses.zmx.gz"
DEST="$STAGE_DIR/Resources/optics/thumbnails.zip"
CACHE_DIR="$BUILD_DIR/lens-thumbnails"
CACHE="$CACHE_DIR/thumbnails.zip"

warn() {
    echo "WARNING: lens thumbnails: $*" >&2
}

PYTHON="$(command -v python3 || true)"
if [[ -z "$PYTHON" ]]; then
    warn "python3 not found, the bundle ships without thumbnails.zip"
    exit 0
fi
if [[ ! -f "$DATABASE" || ! -f "$SCRIPT" ]]; then
    warn "no lens database or render script, the bundle ships without thumbnails.zip"
    exit 0
fi

# The renderer version is a digest of everything a thumbnail depends on, so it changes exactly when
# a source of the flare's CPU or GPU render or this preset does, and not on every commit.
DATABASE_HASH="$(sha256sum "$DATABASE" | cut -d' ' -f1)"
RENDERER_VERSION="$(
    cd "$SOURCE_DIR" &&
        { find Engine/Nodes/Generator -name 'LensFlare*' -type f
          find Engine/Optics Engine/Fft -type f
          find Engine/Gpu -maxdepth 1 \( -name 'GpuLensFlare.*' -o -name 'GpuFft.*' -o -name 'GpuAperture.*' \) -type f
          find Engine/Gpu/Kernels \( -name 'lensflare_*' -o -name 'fft.*' -o -name 'aperture.*' \) -type f
          echo Engine/Nodes/Image/NativeGenerator.h
          echo Engine/Nodes/Image/NativeGenerator.cpp
          echo tools/optics/render_thumbnails.py; } |
        LC_ALL=C sort -u | xargs sha256sum | sha256sum | cut -d' ' -f1
)"

START=$SECONDS
mkdir -p "$CACHE_DIR"
# The staging directory may be reused, and an archive left from an earlier package would otherwise ship
# for a database it was not rendered from.
rm -f "$DEST" "$DEST.part"

if "$PYTHON" -I "$SCRIPT" --check "$CACHE" --database "$DATABASE_HASH" --renderer "$RENDERER_VERSION"; then
    echo "thumbnails up to date, skipped"
else
    # The ids hold spaces, so the list crosses the environment newline-separated.
    BUILTIN_IDS="$(grep -oP '^\s*\{ "\K[a-z0-9]+(?=", ")' "$SOURCE_DIR/Engine/Optics/BuiltinLenses.cpp" |
        sed 's|^|Classic Designs/|')"

    WORK_DIR="$(mktemp -d)"
    HOME_DIR="$WORK_DIR/home"
    mkdir -p "$HOME_DIR/.config/INRIA" "$HOME_DIR/.cache"
    printf '[General]\ncheckForUpdates=false\n' > "$HOME_DIR/.config/INRIA/Natron.conf"

    echo "==> Rendering lens thumbnails"
    rm -f "$CACHE"
    env -u LD_LIBRARY_PATH -u LD_PRELOAD -u PYTHONHOME -u PYTHONPATH -u PYTHONSTARTUP \
        -u FONTCONFIG_FILE -u FONTCONFIG_PATH -u OCIO -u QT_PLUGIN_PATH -u QT_QPA_PLATFORM \
        -u QT_QPA_PLATFORM_PLUGIN_PATH -u NATRON_PLUGIN_PATH -u PXR_PLUGINPATH_NAME \
        PYTHONDONTWRITEBYTECODE=1 \
        "HOME=$HOME_DIR" "XDG_CONFIG_HOME=$HOME_DIR/.config" "XDG_CACHE_HOME=$HOME_DIR/.cache" \
        "THUMBS_OUT=$CACHE" "THUMBS_ARCHIVE=$DATABASE" "THUMBS_DATABASE_HASH=$DATABASE_HASH" \
        "THUMBS_RENDERER=$RENDERER_VERSION" "THUMBS_BUILTIN_IDS=$BUILTIN_IDS" \
        "THUMBS_WORK=$WORK_DIR/render" \
        "$STAGE_DIR/bin/NatronRenderer" -b "$SCRIPT"
    status=$?
    rm -rf "${WORK_DIR:?}/render" "${WORK_DIR:?}/home"
    rmdir "$WORK_DIR" 2>/dev/null || true
    if [[ $status -ne 0 ]]; then
        warn "NatronRenderer exited with status $status"
    fi
fi

if "$PYTHON" -I "$SCRIPT" --check "$CACHE" --database "$DATABASE_HASH" --renderer "$RENDERER_VERSION" &&
    cp "$CACHE" "$DEST.part" && mv -f "$DEST.part" "$DEST"; then
    COUNT="$("$PYTHON" -I -c 'import json,sys,zipfile; print(json.loads(zipfile.ZipFile(sys.argv[1]).read("header.json"))["count"])' "$CACHE" 2>/dev/null || echo '?')"
    echo "==> lens thumbnails: $COUNT lenses installed in $((SECONDS - START))s"
else
    rm -f "$DEST.part"
    warn "no complete thumbnails.zip was produced, the bundle ships without it"
fi
exit 0
