#!/usr/bin/env bash
# Stage a relocatable Natron bundle from a CMake build directory.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
EXCLUDELIST="$SCRIPT_DIR/excludelist.txt"
CHECK_RELOCATABLE="$SCRIPT_DIR/check-relocatable.sh"
CHECK_STARTUP="$SCRIPT_DIR/check-startup.sh"
RELOCATABLE_STAMP="$SCRIPT_DIR/relocatable-stamp.sh"

SECTION_NAME=""
SECTION_START=$SECONDS
section_end() {
    if [[ -n "$SECTION_NAME" ]]; then
        echo "==> $SECTION_NAME done in $((SECONDS - SECTION_START))s"
    fi
    SECTION_NAME=""
}
section() {
    section_end
    SECTION_NAME="$1"
    SECTION_START=$SECONDS
    echo "==> $1"
}

if [[ $# -ne 2 ]]; then
    echo "Usage: stage-bundle.sh <build-dir> <staging-dir>" >&2
    exit 1
fi

BUILD_DIR="$(cd "$1" && pwd)"
STAGE_DIR="$2"

for tool in patchelf ldd file tar; do
    if ! command -v "$tool" &>/dev/null; then
        echo "error: $tool not found in PATH" >&2
        exit 1
    fi
done

STRIP=""
if [[ "${NATRON_STAGE_NO_STRIP:-0}" != "1" ]]; then
    STRIP="$(command -v strip || true)"
    if [[ -z "$STRIP" ]]; then
        echo "error: strip not found in PATH (set NATRON_STAGE_NO_STRIP=1 to stage unstripped)" >&2
        exit 1
    fi
fi

# NATRON_STAGE_SYMBOLS_DIR: where the symbol tables strip removes are kept, for
# stack samples of the shipped bundle. Nothing in the bundle changes.
SYMBOLS_DIR=""
if [[ -n "${NATRON_STAGE_SYMBOLS_DIR:-}" && -z "$STRIP" ]]; then
    echo "  NATRON_STAGE_SYMBOLS_DIR ignored: NATRON_STAGE_NO_STRIP=1 keeps the symbols in the bundle"
elif [[ -n "${NATRON_STAGE_SYMBOLS_DIR:-}" ]]; then
    for tool in objcopy nm readelf; do
        if ! command -v "$tool" &>/dev/null; then
            echo "error: $tool not found in PATH (needed by NATRON_STAGE_SYMBOLS_DIR)" >&2
            exit 1
        fi
    done
    mkdir -p "$NATRON_STAGE_SYMBOLS_DIR"
    SYMBOLS_DIR="$(cd "$NATRON_STAGE_SYMBOLS_DIR" && pwd)"
fi

# GCC 14 emits DWARF 5, whose split units GNU dwp (binutils) cannot package; it crashes or
# rejects them. llvm-dwp handles DWARF 5, and ships beside clang and ld.lld when it is not
# on PATH.
DWP=""
if [[ -n "$SYMBOLS_DIR" ]]; then
    DWP="$(command -v llvm-dwp || true)"
    for sibling in clang ld.lld; do
        [[ -z "$DWP" ]] || break
        sibling="$(command -v "$sibling" || true)"
        if [[ -n "$sibling" && -x "$(dirname "$(readlink -f "$sibling")")/llvm-dwp" ]]; then
            DWP="$(dirname "$(readlink -f "$sibling")")/llvm-dwp"
        fi
    done
    [[ -n "$DWP" ]] || DWP="$(command -v dwp || true)"
    echo "  split-DWARF packager: ${DWP:-none found (no llvm-dwp or dwp; .dwo debug info is not kept)}"
fi

if [[ ! -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    echo "error: $BUILD_DIR does not look like a CMake build directory (no CMakeCache.txt)" >&2
    exit 1
fi

cache_value() {
    awk -F= -v key="$1" '$1 == key { print $2; exit }' "$BUILD_DIR/CMakeCache.txt"
}

# The source tree and the interpreter both come from the CMake cache rather than
# from this script's own location or from PATH: the resources staged below have
# to be the ones this build was configured against, and the bundled stdlib has
# to belong to the very libpython the binaries are linked to. A second Python on
# PATH would produce a bundle whose stdlib and libpython disagree.
SOURCE_DIR="$(cache_value 'CMAKE_HOME_DIRECTORY:INTERNAL')"
if [[ -z "$SOURCE_DIR" || ! -d "$SOURCE_DIR" ]]; then
    echo "error: cannot determine the source tree of $BUILD_DIR from its CMakeCache.txt" >&2
    exit 1
fi

PYTHON_EXE="$(cache_value 'Python3_EXECUTABLE:FILEPATH')"
if [[ -z "$PYTHON_EXE" ]]; then
    PYTHON_EXE="$(cache_value '_Python3_EXECUTABLE:INTERNAL')"
fi
if [[ -z "$PYTHON_EXE" || ! -x "$PYTHON_EXE" ]]; then
    echo "error: cannot determine the Python interpreter $BUILD_DIR was configured against" >&2
    exit 1
fi

load_excludelist() {
    local -n _set=$1
    while IFS= read -r line; do
        line="${line%%#*}"
        line="${line// /}"
        [[ -z "$line" ]] && continue
        _set["$line"]=1
    done < "$EXCLUDELIST"
}

declare -A EXCLUDED
load_excludelist EXCLUDED

is_excluded() {
    local lib_basename="$1"
    [[ -v EXCLUDED["$lib_basename"] ]] && return 0
    for pattern in "${!EXCLUDED[@]}"; do
        if [[ "$pattern" == *'*'* ]]; then
            # shellcheck disable=SC2254
            case "$lib_basename" in $pattern) return 0 ;; esac
        fi
    done
    return 1
}

# Absolute, so that "did this dependency resolve to something already inside
# the bundle?" is answerable by prefix match no matter what the caller passed.
mkdir -p "$STAGE_DIR"
STAGE_DIR="$(cd "$STAGE_DIR" && pwd)"
"$RELOCATABLE_STAMP" clear "$STAGE_DIR"

is_elf() {
    file -b "$1" 2>/dev/null | grep -q "^ELF"
}

# The "../" sequence that walks from $dir back up to $base.
relative_up() {
    local dir="$1" base="$2"
    local rel depth up="" i

    rel="${dir#"$base"}"
    rel="${rel#/}"

    if [[ -n "$rel" ]]; then
        depth="$(awk -F/ '{ print NF }' <<< "$rel")"
        for (( i = 0; i < depth; i++ )); do
            up+="../"
        done
    fi

    printf '%s' "$up"
}

# An OFX bundle is a tree the host resolves by structure -- it loads
# <bundle>/Contents/<arch>/*.ofx, and the plugin's own libraries live in
# <bundle>/Libraries -- so nothing in it can be flattened into lib/, and a
# file inside one needs its bundle's Libraries as well as the bundle-wide
# lib/. Fails for anything outside an OFX bundle, which has no Libraries.
ofx_libraries_entry() {
    local dir="$1" root

    case "$dir" in
        *.ofx.bundle) root="$dir" ;;
        *.ofx.bundle/*) root="${dir%%.ofx.bundle/*}.ofx.bundle" ;;
        *) return 1 ;;
    esac

    printf '%s' "\$ORIGIN/$(relative_up "$dir" "$root")Libraries"
}

# DT_RUNPATH is not transitive: it governs only the DT_NEEDED entries of the
# file that carries it, not anything further down the chain. So every staged
# ELF needs its own way back to lib/, and the number of ".." depends on where
# in the tree that file landed -- plugins/platforms/libqxcb.so needs
# $ORIGIN/../../lib where bin/Natron needs $ORIGIN/../lib.
set_bundle_runpath() {
    local target="$1"
    local dir rpath libraries

    is_elf "$target" || return 0

    dir="$(cd "$(dirname "$target")" && pwd)"
    rpath="\$ORIGIN/$(relative_up "$dir" "$STAGE_DIR")lib"

    # lib/ first: where a soname exists in both, the shared copy is the one
    # the bundle keeps (see drop_shared_ofx_libraries), so it is also the one
    # the loader should find.
    if libraries="$(ofx_libraries_entry "$dir")"; then
        rpath="$rpath:$libraries"
    fi

    chmod u+w "$target"
    patchelf --set-rpath "$rpath" "$target"
}

STRIP_COUNT=0
STRIP_FAILED=0
SYMBOLS_COUNT=0
STRIP_BYTES_BEFORE=0
STRIP_BYTES_AFTER=0

# The .dwo path of each split unit: DW_AT_dwo_name, joined to DW_AT_comp_dir when relative.
# readelf prints a string attribute as "DW_AT_x : value" or "DW_AT_x : (form) (form): value".
DWO_PATHS_AWK='
function value(line) {
    sub(/^[^:]*: */, "", line)
    while (match(line, /^\([^)]*\):? */)) line = substr(line, RLENGTH + 1)
    return line
}
function flush() {
    if (name != "") print (name ~ /^\// ? name : dir "/" name)
    name = ""; dir = ""
}
/Compilation Unit @ offset/ || /^ *<0><[0-9a-f]+>: Abbrev Number:/ { flush(); next }
/^ *<[0-9a-f]+> +DW_AT_(GNU_)?dwo_name *:/ { name = value($0); next }
/^ *<[0-9a-f]+> +DW_AT_comp_dir *:/ { dir = value($0); next }
END { flush() }
'

# pack_dwp <target> <output.dwp> <newline-separated .dwo paths>
pack_dwp() {
    local target="$1" out="$2" list="$3" rel work dwo err rc=0 total=0 missing=0 first_missing=""
    local -a inputs=()
    rel="${target#"$STAGE_DIR"/}"
    work="$(mktemp -d "${TMPDIR:-/tmp}/natron-dwp.XXXXXX")"
    while IFS= read -r dwo; do
        [[ -n "$dwo" ]] || continue
        total=$((total + 1))
        if [[ ! -f "$dwo" ]]; then
            missing=$((missing + 1))
            [[ -n "$first_missing" ]] || first_missing="$dwo"
            continue
        fi
        # The image's llvm-dwp is built without zlib and cannot read the -gz sections, so it
        # gets decompressed copies.
        if ! err="$(objcopy --decompress-debug-sections "$dwo" "$work/${#inputs[@]}.dwo" 2>&1)"; then
            echo "  warning: no dwp for $rel (objcopy --decompress-debug-sections $dwo failed):" >&2
            head -20 <<< "$err" | sed 's/^/    /' >&2
            rm -rf -- "$work"
            return 0
        fi
        inputs+=("$work/${#inputs[@]}.dwo")
    done <<< "$list"
    if [[ "$missing" -gt 0 ]]; then
        echo "  warning: $rel: $missing of $total .dwo files are not on disk (first: $first_missing)" >&2
    fi
    if [[ ${#inputs[@]} -eq 0 ]]; then
        echo "  warning: no dwp for $rel (none of its $total .dwo files are on disk)" >&2
        rm -rf -- "$work"
        return 0
    fi
    err="$("$DWP" -o "$out" "${inputs[@]}" 2>&1)" || rc=$?
    rm -rf -- "$work"
    # llvm-dwp can exit 0 having written nothing, with only a warning on stderr.
    if [[ "$rc" -ne 0 || ! -s "$out" ]]; then
        rm -f -- "$out"
        [[ "$rc" -ne 0 ]] || rc="0 but wrote no file"
        echo "  warning: no dwp for $rel ($DWP exited $rc):" >&2
        head -20 <<< "${err:-(no output)}" | sed 's/^/    /' >&2
        return 0
    fi
    echo "  dwp: $rel <- ${#inputs[@]} .dwo files ($(du -h "$out" | cut -f1))"
    if [[ -n "$err" ]]; then
        head -5 <<< "$err" | sed 's/^/    /' >&2
    fi
}

# The bundle is what gets shipped, so it carries no debug info whatever the
# build type was; developers debug the build tree, which is never touched here.
# --strip-unneeded drops .symtab and the debug sections but keeps .dynsym, so
# everything the loader, dlopen and OfxGetPlugin lookups resolve by name still
# resolves. Stripping rewrites each file through a temporary and renames it
# over the original, so a file hardlinked into another tree is replaced rather
# than mutated.
#
# This must run before patchelf ever touches the file. When a longer RUNPATH
# does not fit, older patchelf grows a non-PIE executable by mapping a new
# page below its base address and leaves .dynsym straddling that page and the
# next PT_LOAD. ld.so copes, but strip cannot represent a section outside any
# segment: it moves .dynsym to a file offset nothing maps while DT_SYMTAB keeps
# the old address, and the executable segfaults in the loader. A stripped file
# fed to patchelf is just a smaller ELF, which every patchelf handles.
# A symtab-only file under SYMBOLS_DIR/.build-id, where eu-stack --debuginfo-path
# finds it; a -gsplit-dwarf binary's file also keeps its skeleton debug sections and
# gets a .dwp beside it. That lookup fails for a non-PIE executable once patchelf has
# mapped the page below its base (see strip_elf), so a top-level executable in bin/
# also gets SYMBOLS_DIR/<name>.bin.syms, nm's address-sorted listing, which
# heavy_scene_stack_window.py --symbols applies to frames by absolute address.
keep_symbols() {
    local target="$1" build_id name notes header debug_file dwos

    # Each reader gets the whole output before it looks at it: an awk that
    # exits, or a grep -q that stops, on the first match closes the pipe while
    # readelf is still writing, and pipefail turns that SIGPIPE (141) into a
    # fatal error under set -e.
    notes="$(LC_ALL=C readelf -n "$target" 2>/dev/null || true)"
    build_id="$(awk '/Build ID:/ { print $3; exit }' <<< "$notes")"
    if [[ ${#build_id} -gt 2 ]]; then
        mkdir -p "$SYMBOLS_DIR/.build-id/${build_id:0:2}"
        debug_file="$SYMBOLS_DIR/.build-id/${build_id:0:2}/${build_id:2}.debug"
        # -wN stops readelf from following each skeleton into its .dwo and dumping that too.
        dwos="$(LC_ALL=C readelf --debug-dump=info -wN --dwarf-depth=1 "$target" 2>/dev/null \
            | awk "$DWO_PATHS_AWK" | sort -u || true)"
        # A -gsplit-dwarf binary keeps its line tables, address tables and skeleton units in its
        # own debug sections, and the .dwo units resolve to source lines only through them.
        # They are small next to the .dwo files, so its symbol file keeps them.
        if [[ -n "$dwos" ]]; then
            objcopy --only-keep-debug "$target" "$debug_file" \
                || echo "  warning: no symbol file for ${target#"$STAGE_DIR"/}" >&2
        else
            objcopy --only-keep-debug --strip-debug "$target" "$debug_file" \
                || echo "  warning: no symbol file for ${target#"$STAGE_DIR"/}" >&2
        fi
        # The .dwo files hold the types and per-unit DWARF, and a tarball of the symbols dir
        # would not otherwise carry them. gdb reads <debug file>.dwp next to the debug file.
        if [[ -n "$dwos" && -n "$DWP" ]]; then
            pack_dwp "$target" "$debug_file.dwp" "$dwos"
        fi
    fi
    if [[ "$(dirname "$target")" == "$STAGE_DIR/bin" && "$target" != *.bin ]] \
        && header="$(LC_ALL=C readelf -h "$target" 2>/dev/null || true)" \
        && grep -q 'Type: *EXEC' <<< "$header"; then
        name="$(basename "$target").bin"
        nm -n -S -C --defined-only "$target" > "$SYMBOLS_DIR/$name.syms" \
            || echo "  warning: no symbol listing for ${target#"$STAGE_DIR"/}" >&2
    fi
    SYMBOLS_COUNT=$((SYMBOLS_COUNT + 1))
}

strip_elf() {
    local target="$1" size_before size_after

    [[ -n "$STRIP" ]] || return 0
    [[ -z "$SYMBOLS_DIR" ]] || keep_symbols "$target"

    size_before="$(stat -c %s "$target")"
    chmod u+w "$target"
    if ! "$STRIP" --strip-unneeded "$target"; then
        echo "  error: could not strip ${target#"$STAGE_DIR"/}" >&2
        STRIP_FAILED=$((STRIP_FAILED + 1))
        return 0
    fi
    size_after="$(stat -c %s "$target")"

    STRIP_COUNT=$((STRIP_COUNT + 1))
    STRIP_BYTES_BEFORE=$((STRIP_BYTES_BEFORE + size_before))
    STRIP_BYTES_AFTER=$((STRIP_BYTES_AFTER + size_after))
}

# For a file's first arrival in the tree. A file that has already been
# through here must go back through set_bundle_runpath alone, never strip_elf.
stage_elf() {
    local target="$1"

    is_elf "$target" || return 0
    strip_elf "$target"
    set_bundle_runpath "$target"
}

stage_library() {
    local src="$1" name="$2"
    cp -L "$src" "$STAGE_DIR/lib/$name"
    stage_elf "$STAGE_DIR/lib/$name"
}

section "Installing from CMake build to $STAGE_DIR"
cmake --install "$BUILD_DIR" --prefix "$STAGE_DIR"

mkdir -p "$STAGE_DIR/lib"

while IFS= read -r installed; do
    stage_elf "$installed"
done < <(find "$STAGE_DIR/bin" "$STAGE_DIR/lib" -type f 2>/dev/null)

QT_PLUGIN_DIR=""
QT_PLUGIN_DIR="$(qmake6 -query QT_INSTALL_PLUGINS 2>/dev/null || qtpaths6 --plugin-dir 2>/dev/null || true)"
if [[ -z "$QT_PLUGIN_DIR" || ! -d "$QT_PLUGIN_DIR" ]]; then
    echo "error: cannot determine Qt6 plugin directory" >&2
    exit 1
fi

section "Copying Qt6 plugins from $QT_PLUGIN_DIR"

# tls/ holds Qt's TLS backends. Without them every HTTPS request, model
# downloads included, fails with "TLS initialization failed".
# libqopensslbackend.so links libssl.so.3 and libcrypto.so.3, so stage_elf
# bundles OpenSSL 3 with it: hosts older than OpenSSL 3 have no libssl.so.3.
for subdir in platforms imageformats iconengines xcbglintegrations tls; do
    src="$QT_PLUGIN_DIR/$subdir"
    if [[ -d "$src" ]]; then
        mkdir -p "$STAGE_DIR/plugins/$subdir"
        cp -a "$src"/*.so "$STAGE_DIR/plugins/$subdir/" 2>/dev/null || true
        while IFS= read -r plugin; do
            stage_elf "$plugin"
        done < <(find "$STAGE_DIR/plugins/$subdir" -type f -name "*.so" 2>/dev/null)
    fi
done

if [[ ! -f "$STAGE_DIR/plugins/platforms/libqxcb.so" ]]; then
    echo "warning: libqxcb.so not found in Qt plugins — XCB platform may be missing" >&2
fi

if [[ ! -f "$STAGE_DIR/plugins/tls/libqopensslbackend.so" ]]; then
    echo "error: $QT_PLUGIN_DIR/tls/libqopensslbackend.so not found; the bundle could not make HTTPS requests" >&2
    exit 1
fi

section "Writing qt.conf"
cat > "$STAGE_DIR/bin/qt.conf" <<'QTCONF'
[Paths]
Prefix = ..
Plugins = plugins
QTCONF

# Copy a directory without the bytecode caches, and without needing to delete
# anything back out of the staging tree afterwards. Extra tar --exclude
# patterns may be passed after the destination.
copy_tree() {
    local src="$1" dest="$2"
    shift 2
    mkdir -p "$dest"
    tar -C "$src" --exclude='__pycache__' "$@" -cf - . | tar -C "$dest" -xf -
}

read -r PY_TAG PY_STDLIB PY_SITELIB < <(
    "$PYTHON_EXE" -c 'import sys, sysconfig
print("%d.%d" % sys.version_info[:2], sysconfig.get_path("stdlib"), sysconfig.get_path("purelib"))'
)

if [[ -z "$PY_TAG" || ! -d "$PY_STDLIB" ]]; then
    echo "error: $PYTHON_EXE reported no usable standard library location" >&2
    exit 1
fi

# Global/PythonUtils.cpp resolves the Python home as <bin>/.., and only accepts
# it once lib/python<X.Y> exists beside the binaries; it then puts that
# directory, its lib-dynload and its site-packages on PYTHONPATH. Staging into
# exactly that layout is what makes the shipped interpreter start from the
# bundle instead of dying on "No module named 'encodings'".
PY_DEST="$STAGE_DIR/lib/python$PY_TAG"

section "Staging the Python $PY_TAG standard library from $PY_STDLIB"

# config-* is the static libpython and Makefile fragments used to *build*
# extension modules, which a bundle never does and which alone outweighs
# everything else here. ensurepip installs packages into a tree that is
# read-only in an AppImage. tkinter and _tkinter would drag Tcl/Tk in for a
# toolkit Natron does not use, idlelib is its editor, and test/turtledemo are
# not shipped software. site-packages is staged selectively below.
copy_tree "$PY_STDLIB" "$PY_DEST" \
    --exclude='./config-*' \
    --exclude='./ensurepip' \
    --exclude='./idlelib' \
    --exclude='./site-packages' \
    --exclude='./test' \
    --exclude='./tkinter' \
    --exclude='./turtledemo' \
    --exclude='_tkinter*'

mkdir -p "$PY_DEST/site-packages"

# Natron's Python layer imports exactly these: AppManager::loadPythonGroups()
# runs "import PySide6" then "from PySide6 import QtCore" and, outside
# background mode, "from PySide6 import QtGui"; PyPlugs build their panels on
# QtWidgets. PySide6/__init__.py resolves shiboken6 as its sibling, so that
# comes too. The rest of PySide6 is left out deliberately -- each remaining
# binding pulls its own Qt module into the closure walk below, and the bundle
# ships neither Qt Quick nor Qt Multimedia nor Qt WebEngine.
PYSIDE_SRC="$PY_SITELIB/PySide6"
if [[ -d "$PYSIDE_SRC" ]]; then
    section "Staging PySide6 (QtCore, QtGui, QtWidgets) and shiboken6"
    mkdir -p "$PY_DEST/site-packages/PySide6"
    for pyside_item in __init__.py _config.py _git_pyside_version.py support \
                       QtCore.abi3.so QtGui.abi3.so QtWidgets.abi3.so; do
        if [[ -e "$PYSIDE_SRC/$pyside_item" ]]; then
            cp -a "$PYSIDE_SRC/$pyside_item" "$PY_DEST/site-packages/PySide6/"
        fi
    done
    if [[ -d "$PY_SITELIB/shiboken6" ]]; then
        copy_tree "$PY_SITELIB/shiboken6" "$PY_DEST/site-packages/shiboken6"
    fi
else
    echo "warning: no PySide6 in $PY_SITELIB — Natron's Python GUI layer will not load" >&2
fi

# OpenUSD finds its plug-ins relative to the directory libusd_plug.so is loaded
# from: <lib>/usd holds the plugInfo.json and resources of the libusd_* libraries
# themselves, <lib>/../plugin/usd the loadable file-format and Hydra plug-ins.
# Staging both at those places under the bundle's lib/ is all the bundle needs;
# no PXR_PLUGINPATH_NAME is set. Every libusd_* is staged, not only what the
# binaries link: a plugInfo.json names its library, and USD loads it the first
# time a type it declares is needed (a UsdLux light in a referenced file), so a
# library missing here is a stage that fails to compose later.
USD_PREFIX="$(cache_value 'NATRON_USD_PREFIX:PATH')"
if [[ -z "$USD_PREFIX" || ! -f "$USD_PREFIX/pxrConfig.cmake" ]]; then
    echo "error: cannot determine the OpenUSD install $BUILD_DIR was configured against" >&2
    exit 1
fi
for usd_dir in "$USD_PREFIX/lib/usd" "$USD_PREFIX/plugin/usd" "$PY_SITELIB/pxr"; do
    if [[ ! -d "$usd_dir" ]]; then
        echo "error: $usd_dir not found; the OpenUSD install at $USD_PREFIX is incomplete" >&2
        exit 1
    fi
done

section "Staging OpenUSD from $USD_PREFIX"
for usd_lib in "$USD_PREFIX"/lib/libusd_*.so; do
    stage_library "$usd_lib" "$(basename "$usd_lib")"
done
copy_tree "$USD_PREFIX/lib/usd" "$STAGE_DIR/lib/usd"
copy_tree "$USD_PREFIX/plugin/usd" "$STAGE_DIR/plugin/usd"
while IFS= read -r staged_usd_plugin; do
    stage_elf "$staged_usd_plugin"
done < <(find "$STAGE_DIR/plugin/usd" -type f -name "*.so" 2>/dev/null)

# OpenImageDenoise, linked by the Cycles delegate and by MoonRay's denoiser, dlopen()s its device
# modules from the directory its core library was loaded from, so the ldd walk below never reaches
# them. The source install is asked, because a staged copy may already resolve the core library
# inside the stage. The CPU module goes into lib/, where the walk puts the core library, once; the
# GPU modules stay out, as both delegates are CPU-only.
stage_oidn_cpu_modules() {
    local linker="$1" oidn_core oidn_module oidn_modules=0
    oidn_core="$(ldd "$linker" 2>/dev/null |
        sed -n 's/.*libOpenImageDenoise_core[^ ]* => \(\/[^ ]*\) .*/\1/p' | head -n 1 || true)"
    [[ -n "$oidn_core" ]] || return 0
    for oidn_module in "$(dirname "$oidn_core")"/libOpenImageDenoise_device_cpu.so*; do
        [[ -f "$oidn_module" && ! -L "$oidn_module" ]] || continue
        [[ -f "$STAGE_DIR/lib/$(basename "$oidn_module")" ]] ||
            stage_library "$oidn_module" "$(basename "$oidn_module")"
        oidn_modules=$((oidn_modules + 1))
    done
    if [[ "$oidn_modules" == 0 ]]; then
        echo "error: no OpenImageDenoise CPU device module next to $oidn_core" >&2
        exit 1
    fi
}
stage_oidn_cpu_modules "$USD_PREFIX/plugin/usd/hdCycles.so"

# "import pxr" from Natron's Python. usdview is left out: it is an application,
# and its GUI needs PySide6 modules the bundle does not ship.
copy_tree "$PY_SITELIB/pxr" "$PY_DEST/site-packages/pxr" --exclude='./Usdviewq'

while IFS= read -r staged_py_binary; do
    stage_elf "$staged_py_binary"
done < <(find "$PY_DEST" -type f -name "*.so" 2>/dev/null)

# A pxr extension module (pxr/UsdAbc/_usdAbc.so) links the plug-in library of the same
# name (plugin/usd/usdAbc.so), which no lib/ RUNPATH reaches. Add plugin/usd to the
# RUNPATH of every staged Python module that needs a library staged there.
while IFS= read -r staged_py_binary; do
    is_elf "$staged_py_binary" || continue
    needs_usd_plugin=0
    while IFS= read -r needed; do
        if [[ -n "$needed" && -f "$STAGE_DIR/plugin/usd/$needed" ]]; then
            needs_usd_plugin=1
            break
        fi
    done < <(patchelf --print-needed "$staged_py_binary" 2>/dev/null)
    if [[ "$needs_usd_plugin" == 1 ]]; then
        usd_plugin_dir="$(cd "$(dirname "$staged_py_binary")" && pwd)"
        usd_plugin_rpath="$(patchelf --print-rpath "$staged_py_binary"):\$ORIGIN/$(relative_up "$usd_plugin_dir" "$STAGE_DIR")plugin/usd"
        patchelf --set-rpath "$usd_plugin_rpath" "$staged_py_binary"
    fi
done < <(find "$PY_DEST" -type f -name "*.so" 2>/dev/null)

section "Staging bundle-relative resources"

# AppManager::loadInternal() points FONTCONFIG_PATH at <bin>/../Resources/etc/
# fonts. The template is stored with its quotes backslash-escaped, which is not
# well-formed XML: unescape as well as substitute, or fontconfig rejects the
# file it was finally given and falls back to the host's.
FONTS_DEST="$STAGE_DIR/Resources/etc/fonts"
FONTS_SRC="$SOURCE_DIR/Gui/Resources/etc/fonts"
if [[ ! -f "$FONTS_SRC/fonts.conf.in" ]]; then
    echo "error: $FONTS_SRC/fonts.conf.in not found" >&2
    exit 1
fi

mkdir -p "$FONTS_DEST"
sed -e 's/\\"/"/g' \
    -e "s/\\\\'/'/g" \
    -e 's|[$][$]FC_DEFAULT_FONTS|<dir>/usr/share/fonts</dir>\n\t<dir>/usr/local/share/fonts</dir>|' \
    -e 's|[$][$]FC_CACHEDIR|<cachedir>/var/cache/fontconfig</cachedir>|' \
    "$FONTS_SRC/fonts.conf.in" > "$FONTS_DEST/fonts.conf"

copy_tree "$FONTS_SRC/conf.d" "$FONTS_DEST/conf.d"

# AppManager::getAllNonOFXPluginsPaths() looks for PyPlugs under
# <bin>/../Plugins/PyPlugs, and OfxHost under <bin>/../Plugins/OFX/Natron.
copy_tree "$SOURCE_DIR/Gui/Resources/PyPlugs" "$STAGE_DIR/Plugins/PyPlugs"

# TabMenuBridge::bootstrap() looks for the vendored tabtabtab files at
# <bin>/../Resources/tabtabtab.
copy_tree "$SOURCE_DIR/Gui/Resources/TabTabTab" "$STAGE_DIR/Resources/tabtabtab" --exclude='./tests' --exclude='__pycache__'

# GlassCatalogue::defaultPath() looks for <bin>/../Resources/optics/glass.json.
copy_tree "$SOURCE_DIR/Gui/Resources/Optics" "$STAGE_DIR/Resources/optics"

# fetch-assets.sh writes what it downloads and builds to <repo>/build/assets
# regardless of where the build directory itself is, so a build tree
# configured anywhere else still has to be pointed back at that one place.
ASSETS_DIR="$BUILD_DIR/assets"
if [[ ! -d "$ASSETS_DIR" ]]; then
    ASSETS_DIR="$SOURCE_DIR/build/assets"
fi

OFX_ASSETS="$ASSETS_DIR/Plugins"
mkdir -p "$STAGE_DIR/Plugins/OFX/Natron"

if compgen -G "$OFX_ASSETS/*.ofx.bundle" > /dev/null; then
    section "Staging OFX plugins from $OFX_ASSETS"
    for ofx_bundle in "$OFX_ASSETS"/*.ofx.bundle; do
        echo "  $(basename "$ofx_bundle")"
        copy_tree "$ofx_bundle" "$STAGE_DIR/Plugins/OFX/Natron/$(basename "$ofx_bundle")"
    done
    while IFS= read -r staged_ofx_file; do
        stage_elf "$staged_ofx_file"
    done < <(find "$STAGE_DIR/Plugins/OFX/Natron" -type f 2>/dev/null)
else
    echo "warning: no *.ofx.bundle under $OFX_ASSETS — this bundle will ship no OFX" >&2
    echo "warning: plugins at all, so it has no Read, Write, Merge or Blur." >&2
    echo "warning: Run tools/ci/local/fetch-assets.sh and stage again." >&2
fi

# Engine/Ai dlopen()s ONNX Runtime from <bin>/../lib/onnxruntime by path, so
# nothing links it and the ldd walk alone would never stage it. It ships as
# published, like the GPU builds the loader accepts in its place.
ORT_ASSETS="$ASSETS_DIR/onnxruntime"
if ! compgen -G "$ORT_ASSETS/lib/libonnxruntime.so.*.*" > /dev/null; then
    echo "error: no ONNX Runtime library under $ORT_ASSETS/lib" >&2
    echo "error: Run tools/ci/local/fetch-assets.sh and stage again." >&2
    exit 1
fi
section "Staging ONNX Runtime from $ORT_ASSETS"
mkdir -p "$STAGE_DIR/lib/onnxruntime"
cp -a "$ORT_ASSETS"/lib/libonnxruntime.so* "$STAGE_DIR/lib/onnxruntime/"
cp "$ORT_ASSETS/LICENSE" "$ORT_ASSETS/ThirdPartyNotices.txt" "$STAGE_DIR/lib/onnxruntime/"

# MoonRay (tools/ci/local/build-moonray.sh) keeps its own prefix: its libraries are private to it,
# and it finds its scene DSOs, session definitions and render process by path, which
# AppManager points at <bin>/../moonray. Its ELFs see the bundle's lib/ first, then its lib64/.
# The debug delegate, headers, CMake files and the other command-line tools stay out.
MOONRAY_PREFIX="$(cache_value 'NATRON_MOONRAY_PREFIX:PATH')"
if [[ -n "$MOONRAY_PREFIX" && -f "$MOONRAY_PREFIX/plugin/pxr/plugInfo.json" ]]; then
    section "Staging MoonRay from $MOONRAY_PREFIX"
    MOONRAY_DEST="$STAGE_DIR/moonray"
    copy_tree "$MOONRAY_PREFIX" "$MOONRAY_DEST" \
        --exclude='./bin' --exclude='./include' --exclude='./lib64/cmake' --exclude='./lib64/pkgconfig' \
        --exclude='*.a' --exclude='./plugin/hd_moonray_debug.so' --exclude='./plugin/pxr/hd_moonray_debug' \
        --exclude='./SConscripts'
    mkdir -p "$MOONRAY_DEST/bin"
    cp -L "$MOONRAY_PREFIX/bin/execComp" "$MOONRAY_DEST/bin/execComp"
    while IFS= read -r staged_moonray_file; do
        is_elf "$staged_moonray_file" || continue
        strip_elf "$staged_moonray_file"
        moonray_up="$(relative_up "$(cd "$(dirname "$staged_moonray_file")" && pwd)" "$STAGE_DIR")"
        chmod u+w "$staged_moonray_file"
        patchelf --set-rpath "\$ORIGIN/${moonray_up}lib:\$ORIGIN/${moonray_up}moonray/lib64" "$staged_moonray_file"
    done < <(find "$MOONRAY_DEST" -type f 2>/dev/null)
    moonray_mtlx_prefix="$(find "$MOONRAY_PREFIX/rdl2dso" -maxdepth 1 -name 'ND_*.so' | wc -l)"
    moonray_mtlx_staged="$(find "$MOONRAY_DEST/rdl2dso" -maxdepth 1 -name 'ND_*.so' | wc -l)"
    if [[ "$moonray_mtlx_staged" -ne "$moonray_mtlx_prefix" ]]; then
        echo "error: staged $moonray_mtlx_staged of MoonRay's $moonray_mtlx_prefix MaterialX shader DSOs" >&2
        exit 1
    fi
    if [[ "$moonray_mtlx_prefix" -gt 0 && ! -f "$MOONRAY_DEST/lib64/libmoonray_mtlx_map.so" ]]; then
        echo "error: MoonRay's MaterialX shaders are staged without lib64/libmoonray_mtlx_map.so" >&2
        exit 1
    fi
    echo "Staged $moonray_mtlx_staged MoonRay MaterialX shader DSOs"

    stage_oidn_cpu_modules "$MOONRAY_PREFIX/lib64/libdenoiser.so"
elif [[ "${NATRON_RELEASE_WITHOUT_MOONRAY:-0}" == "1" ]]; then
    echo "warning: no MoonRay install in $BUILD_DIR's configuration; the bundle ships no MoonRay" >&2
else
    echo "error: no MoonRay install in $BUILD_DIR's configuration (set NATRON_RELEASE_WITHOUT_MOONRAY=1 to ship without it)" >&2
    exit 1
fi

# ldd's verdict on a file depends on what lib/ already holds, so a parallel ldd
# taken before a chunk's copies is only trusted for an item if none of the
# names it reports were copied into lib/ since: a new lib/<name> can change the
# lookup of <name> and nothing else. Otherwise the item is run again serially,
# which leaves every copy decision, and so which source wins a basename, as a
# one-at-a-time FIFO walk would make it.
LDD_JOBS="${NATRON_STAGE_JOBS:-$(nproc)}"
case "$LDD_JOBS" in
    ''|*[!0-9]*|0*) echo "error: NATRON_STAGE_JOBS must be a positive integer, got '$LDD_JOBS'" >&2; exit 1 ;;
esac
LDD_CHUNK=$((LDD_JOBS * 8))
LDD_DIR="$(mktemp -d)"
trap 'rm -rf "$LDD_DIR"' EXIT

LDD_RESOLVED_RE='^.* => (/[^ ]*) .*$'
LDD_DEPS=()
LDD_NAMES=()
parse_ldd() {
    local line first
    LDD_DEPS=()
    LDD_NAMES=()
    while read -r line; do
        if [[ "$line" == *"=>"* && "$line" =~ $LDD_RESOLVED_RE ]]; then
            LDD_DEPS+=("${BASH_REMATCH[1]}")
            LDD_NAMES+=("${BASH_REMATCH[1]##*/}")
        fi
        first="${line%%[[:space:]]*}"
        if [[ -n "$first" ]]; then
            LDD_NAMES+=("${first##*/}")
        fi
    done < "$1"
}

declare -A EXCLUDED_VERDICT
is_excluded_cached() {
    local verdict
    if [[ ! -v EXCLUDED_VERDICT["$1"] ]]; then
        verdict=1
        is_excluded "$1" && verdict=0
        EXCLUDED_VERDICT["$1"]=$verdict
    fi
    return "${EXCLUDED_VERDICT[$1]}"
}

section "Walking ldd closure"

# Seed from everything the bundle ships that the loader can be asked for:
# the executables, the libraries CMake installed, and the whole Qt, OpenUSD and
# MoonRay plugin trees -- plugins are dlopen'd, so nothing in bin/ lists them as a
# dependency and a walk seeded from bin/ alone never reaches what they need.
collect_binaries() {
    while IFS= read -r f; do
        if is_elf "$f"; then
            echo "$f"
        fi
    done < <(find "$STAGE_DIR/bin" "$STAGE_DIR/lib" "$STAGE_DIR/plugins" "$STAGE_DIR/plugin" "$STAGE_DIR/moonray" -type f 2>/dev/null
             find "$STAGE_DIR/Plugins" -type f \( -name "*.ofx" -o -name "*.so*" \) 2>/dev/null)
}

is_inside_ofx_libraries() {
    local path="$1"
    [[ "$path" == *.ofx.bundle/Libraries/* ]] && return 0
    return 1
}

# Everything staged goes back on the queue and gets walked in turn, so a
# library pulled in by a plugin contributes its own dependencies too. Each
# path string is queued once, which is what brings the walk to a fixed point.
walk_closure() {
    local -a queue=()
    local -A queued=()
    local -A copied_in_chunk=()
    local head=0 end i name stale bin dep dep_basename staged

    while IFS= read -r bin; do
        [[ -v queued["$bin"] ]] && continue
        queued["$bin"]=1
        queue+=("$bin")
    done < <(collect_binaries)

    while (( head < ${#queue[@]} )); do
        end=$((head + LDD_CHUNK))
        if (( end > ${#queue[@]} )); then
            end=${#queue[@]}
        fi

        for (( i = head; i < end; i++ )); do
            printf '%s\0%s\0' "$LDD_DIR/$i" "${queue[i]}"
        done | xargs -0 -n 2 -P "$LDD_JOBS" sh -c 'ldd "$2" > "$1" 2>/dev/null; exit 0' sh

        copied_in_chunk=()
        for (( i = head; i < end; i++ )); do
            parse_ldd "$LDD_DIR/$i"
            stale=0
            if [[ ${#copied_in_chunk[@]} -gt 0 ]]; then
                for name in "${LDD_NAMES[@]}"; do
                    if [[ -v copied_in_chunk["$name"] ]]; then
                        stale=1
                        break
                    fi
                done
            fi
            if [[ "$stale" == 1 ]]; then
                ldd "${queue[i]}" > "$LDD_DIR/$i" 2>/dev/null || true
                parse_ldd "$LDD_DIR/$i"
            fi
            rm -f "$LDD_DIR/$i"

            for dep in "${LDD_DEPS[@]}"; do
                dep_basename="${dep##*/}"

                if is_excluded_cached "$dep_basename"; then
                    continue
                fi

                if is_inside_ofx_libraries "$dep"; then
                    continue
                fi

                if [[ "$dep" == "$STAGE_DIR"/* ]]; then
                    staged="$dep"
                else
                    staged="$STAGE_DIR/lib/$dep_basename"
                    if [[ ! -f "$staged" ]]; then
                        stage_library "$dep" "$dep_basename"
                        copied_in_chunk["$dep_basename"]=1
                        echo "  copied: $dep_basename"
                    fi
                fi

                if [[ ! -v queued["$staged"] ]]; then
                    queued["$staged"]=1
                    queue+=("$staged")
                fi
            done
        done
        head=$end
    done
}

closure_start=$SECONDS
walk_closure
echo "==> ldd closure walk took $((SECONDS - closure_start))s"

if [[ ! -f "$STAGE_DIR/lib/libembree4.so.4" ]]; then
    echo "error: libembree4.so.4 was not staged; the Natron Utility render delegate could not load" >&2
    exit 1
fi

# A plugin's private Libraries and the shared lib/ can offer the same soname:
# the app and Arena's ImageMagick both link lcms2. Shipping both copies means
# two of one library in one process, free to drift apart as the host libraries
# are refreshed and the plugin pins are not, so the shared copy wins and the
# private one goes -- along with the symlinks that named it. What is left in
# Libraries is only what nothing else in the bundle provides.
drop_shared_ofx_libraries() {
    local lib soname

    while IFS= read -r lib; do
        soname="$(patchelf --print-soname "$lib" 2>/dev/null || true)"
        [[ -n "$soname" && -f "$STAGE_DIR/lib/$soname" ]] || continue
        rm -f "$lib"
        echo "  shared: $soname (dropped ${lib#"$STAGE_DIR"/})"
    done < <(find "$STAGE_DIR/Plugins" -path "*.ofx.bundle/Libraries/*" -type f 2>/dev/null)

    find "$STAGE_DIR/Plugins" -path "*.ofx.bundle/Libraries/*" -xtype l -delete 2>/dev/null || true
}

section "Resolving plugin libraries against the shared lib/"
drop_shared_ofx_libraries

# The GCC runtime is the one piece of the closure the bundle must not simply
# impose. A library reached through DT_RUNPATH is resident by SONAME for the
# whole process, so a bundled libstdc++.so.6 older than the host's also
# shadows it for whatever the host dlopen()s later -- the Mesa DRI driver
# links the host's LLVM, which then cannot find the symbol versions it was
# built against, and a GLX context that fails to create takes the GUI down
# with it. Move these two out of lib/, where nothing's RUNPATH reaches them,
# and let the launcher elect between them and the host's at startup.
OPTIONAL_RUNTIME_LIBS=(
    "libstdc++:libstdc++.so.6"
    "libgcc:libgcc_s.so.1"
)

split_optional_runtime_libs() {
    local entry subdir soname dest

    for entry in "${OPTIONAL_RUNTIME_LIBS[@]}"; do
        subdir="${entry%%:*}"
        soname="${entry#*:}"

        if [[ ! -f "$STAGE_DIR/lib/$soname" ]]; then
            echo "  not bundled: $soname (the host's will be the only one)"
            continue
        fi

        dest="$STAGE_DIR/lib/optional/$subdir"
        mkdir -p "$dest"
        mv -f "$STAGE_DIR/lib/$soname" "$dest/$soname"
        set_bundle_runpath "$dest/$soname"
        echo "  set aside: $soname -> ${dest#"$STAGE_DIR"/}"
    done
}

# The election has to happen for the tarball as much as for the AppImage, and
# the tarball has no AppRun. So it lives in the staged tree itself: each
# executable becomes a shim that sources the rule and execs the real binary
# beside it, and the AppImage's AppRun reaches the same shim.
install_launcher() {
    local binaries=() binary name

    cat > "$STAGE_DIR/bin/natron-runtime.sh" <<'RUNTIME'
# Elect between the bundle's copy of the GCC runtime and the host's, and name
# the winner on LD_LIBRARY_PATH for the binary about to be exec'd. Sourced by
# the shims beside it, which set NATRON_BUNDLE_BIN first.
#
# Both copies are present. The bundled ones sit under lib/optional, outside
# every DT_RUNPATH in the bundle, so neither is imposed: ld.so reads
# LD_LIBRARY_PATH before DT_RUNPATH and ld.so.cache after both, which makes
# naming a directory here the whole of the decision.
#
# Newer wins, because these libraries are backward compatible and not all of
# their consumers are inside the bundle -- the host's Mesa driver is dlopen'd
# into this process and links the host's LLVM, so an older bundled
# libstdc++.so.6 resident by SONAME denies it symbol versions it needs. Where
# the comparison cannot be made -- no host copy, no readable version symbols,
# no grep -- the bundled copy wins, which is the case the bundling exists for.

natron_max_version() {
    LC_ALL=C grep -a -o "$2[0-9][0-9.]*" "$1" 2>/dev/null |
        sed -e "s/^$2//" -e 's/\.*$//' |
        sort -t. -k1,1n -k2,2n -k3,3n |
        tail -n 1
}

natron_version_ge() {
    [ "$(printf '%s\n%s\n' "$1" "$2" |
         sort -t. -k1,1n -k2,2n -k3,3n | tail -n 1)" = "$1" ]
}

natron_host_paths() {
    PATH="$PATH:/sbin:/usr/sbin" ldconfig -p 2>/dev/null |
        sed -n "s|^[[:space:]]*$1 (libc6,x86-64[^)]*) => ||p"
    for natron_dir in /lib/x86_64-linux-gnu /usr/lib/x86_64-linux-gnu \
                      /lib64 /usr/lib64 /lib /usr/lib; do
        if [ -e "$natron_dir/$1" ]; then
            printf '%s\n' "$natron_dir/$1"
        fi
    done
    return 0
}

natron_host_version() {
    natron_best=
    for natron_path in $(natron_host_paths "$1"); do
        [ -r "$natron_path" ] || continue
        natron_found=$(natron_max_version "$natron_path" "$2")
        [ -n "$natron_found" ] || continue
        if [ -z "$natron_best" ] || natron_version_ge "$natron_found" "$natron_best"; then
            natron_best=$natron_found
        fi
    done
    printf '%s' "$natron_best"
}

natron_prefer_bundled() {
    natron_lib="$NATRON_BUNDLE_BIN/../lib/optional/$1/$2"
    [ -r "$natron_lib" ] || return 1

    natron_bundled=$(natron_max_version "$natron_lib" "$3")
    [ -n "$natron_bundled" ] || return 0

    natron_host=$(natron_host_version "$2" "$3")
    [ -n "$natron_host" ] || return 0

    natron_version_ge "$natron_bundled" "$natron_host"
}

natron_elect_runtime_lib() {
    natron_prefer_bundled "$@" || return 0
    natron_dir=$(cd "$NATRON_BUNDLE_BIN/../lib/optional/$1" 2>/dev/null && pwd) || return 0
    [ -n "$natron_dir" ] || return 0
    LD_LIBRARY_PATH="$natron_dir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    export LD_LIBRARY_PATH
}

natron_elect_runtime_lib libstdc++ libstdc++.so.6 GLIBCXX_
natron_elect_runtime_lib libgcc libgcc_s.so.1 GCC_
RUNTIME

    while IFS= read -r binary; do
        [[ "$binary" == *.bin ]] && continue
        is_elf "$binary" || continue
        binaries+=("$binary")
    done < <(find "$STAGE_DIR/bin" -maxdepth 1 -type f 2>/dev/null | sort)

    for binary in "${binaries[@]}"; do
        name="$(basename "$binary")"
        mv -f "$binary" "$binary.bin"
        cat > "$binary" <<LAUNCHER
#!/bin/sh
NATRON_BUNDLE_BIN="\$(dirname "\$(readlink -f "\$0")")"
. "\$NATRON_BUNDLE_BIN/natron-runtime.sh"
exec "\$NATRON_BUNDLE_BIN/$name.bin" "\$@"
LAUNCHER
        chmod +x "$binary"
        echo "  launcher: bin/$name -> bin/$name.bin"
    done
}

section "Setting the GCC runtime aside for launch-time election"
split_optional_runtime_libs

section "Installing the launcher shims"
install_launcher

section "Debug info stripped from staged ELF files"
if [[ -n "$STRIP" ]]; then
    echo "  stripped $STRIP_COUNT files ($STRIP_FAILED failed): $STRIP_BYTES_BEFORE -> $STRIP_BYTES_AFTER bytes"
    if [[ "$STRIP_FAILED" -gt 0 ]]; then
        echo "error: $STRIP_FAILED staged ELF files could not be stripped (set NATRON_STAGE_NO_STRIP=1 to stage unstripped)" >&2
        exit 1
    fi
else
    echo "  skipped: NATRON_STAGE_NO_STRIP=1"
fi
if [[ -n "$SYMBOLS_DIR" ]]; then
    echo "  symbols of $SYMBOLS_COUNT files kept in $SYMBOLS_DIR ($(du -sh "$SYMBOLS_DIR" | cut -f1))"
fi

# ldd is the right tool above -- finding host libraries to bundle is exactly
# its job -- and the wrong one here, because it would answer using this
# machine's ld.so.cache. Hand the finished tree to the checker instead.
section "Verifying the staged tree resolves against itself"
"$CHECK_RELOCATABLE" "$STAGE_DIR"
"$RELOCATABLE_STAMP" write "$STAGE_DIR"

# The check above reads ELF headers, so a bundle missing a data dependency --
# the Python standard library, the fontconfig configuration -- passes it and
# still cannot start. Actually start the binaries.
section "Verifying the staged binaries start"
"$CHECK_STARTUP" "$STAGE_DIR"

section "Staging complete: $STAGE_DIR"
section_end
echo "==> Total staging time ${SECONDS}s"
