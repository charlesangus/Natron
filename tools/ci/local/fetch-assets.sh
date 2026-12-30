#!/usr/bin/env bash
#
# Prepare the external assets the test suite and Natron's shipped plugin set
# need: the openfx-io OFX plugin bundle that Tests/BaseTest.cpp loads
# through OFX_PLUGIN_PATH, the openfx-misc/openfx-arena OFX plugin bundles
# that ship with Natron -- built here so CI proves they still build against
# the pinned toolchain, the same way the rest of Natron is proven to build.
#
# Result (idempotent, safe to re-run):
#   build/assets/Plugins/IO.ofx.bundle/
#   build/assets/Plugins/Misc.ofx.bundle/
#   build/assets/Plugins/CImg.ofx.bundle/
#   build/assets/Plugins/Arena.ofx.bundle/
#   build/assets/plugin-src/deps-install/  (lcms2, libzip, ImageMagick --
#                                           for openfx-arena)
#   build/assets/rawspeed/                 (rawspeed, linked statically into
#                                           Natron itself, with cameras.xml)
#   build/assets/lensfun/                  (lensfun, linked statically into
#                                           Natron itself, with its lens
#                                           database)
#   build/assets/exiv2/                    (exiv2, linked statically into
#                                           Natron itself, for photo metadata)
#   build/assets/glslang/                  (glslang 16.6.0, static: the one
#                                           copy Natron's GPU code and ncnn
#                                           both link; LICENSE.txt alongside)
#   build/assets/ncnn/                     (ncnn with its Vulkan backend, linked
#                                           statically; LICENSE.txt alongside)
#   build/assets/openvino/                 (OpenVINO, shared: the CPU plugin and
#                                           the ONNX and IR frontends, linked
#                                           against the image's oneTBB; LICENSE
#                                           and third-party notices alongside)
#
# A second run does no network or compile work if the plugin bundles already look
# complete and the plugin stamp matches the pins below, and rawspeed's,
# lensfun's, exiv2's, glslang's, ncnn's and OpenVINO's installs are complete and
# their own stamps match their pins.
#
# --- Why the plugins are BUILT here, not downloaded -----------------------
#
# A prebuilt bundle can't load here: it needs GLIBCXX_3.4.30 (Rocky 9 ships
# at most 3.4.29) and an OCIO/OpenImageIO/OpenEXR ABI generation behind
# this image's own libraries, and no EL9 build is published upstream.
# Building against the container's own libraries (aswf/ci-vfxall ships
# OpenColorIO, OpenImageIO, OpenEXR, OpenFX and LibRaw) is the fix.
# See PLAN/DECISIONS/2026-08-31-restore-vendored-ofx-plugin-tests.md.
#
# SeExpr is built too (ASWF ships none) and linked statically into IO.ofx so
# nothing downstream has to manage an LD_LIBRARY_PATH for it.
#
# openfx-misc needs no source changes to build here, but has one build
# prerequisite its own CMakeLists.txt doesn't handle -- see the comment
# above the openfx-misc build step below.
#
# This script does compile work, which is why it (like build.sh/test.sh)
# runs INSIDE the dev container, re-execing itself through devshell.sh once
# when invoked from the host, so the local loop (fetch-assets -> build ->
# test) needs nothing on the host but Docker. See build.sh's comment block
# for in_container()'s two checks. Under CI (CI=true) this is a no-op.

set -euo pipefail

# Bump only when an asset's build logic changes in a way the recipe digests
# below do not capture: a new or reordered build step, a different set of files
# copied into an install. Flags, build environment, generated package configs,
# fetch.py and the dev image are digested already. It is in every stamp and in
# the cache key that --print-recipe-key prints.
ASSET_RECIPE_VERSION=1

# Resolve repo root from this script's own location, not $PWD.
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../../.." >/dev/null 2>&1 && pwd)"

# Returns success if we're already running inside a dev/CI container -- see
# build.sh's identical helper for why each of these checks exists.
in_container() {
    if [[ "${NATRON_IN_CONTAINER:-}" == "1" ]]; then
        return 0
    fi
    local ci_lower
    ci_lower="$(printf '%s' "${CI:-}" | tr '[:upper:]' '[:lower:]')"
    if [[ "${ci_lower}" == "true" ]]; then
        return 0
    fi
    return 1
}

# --check-pins only compares the installed plugins' stamp with the pins below, so test.sh can refuse to run
# against plugins built at older refs: those load and run, but with the bugs later refs fixed.
# --write-stamps-only writes the stamps for the current pins without building
# anything, so the stamp and prune logic can be exercised without the container.
# --print-recipe-key prints a short digest of every stamp's non-pin part for the
# Actions cache key: a stamp input missing from the key would make an exact hit
# rebuild on every run, since an exact hit is never saved again.
CHECK_PINS=0
WRITE_STAMPS_ONLY=0
PRINT_RECIPE_KEY=0
if [[ "${1:-}" == "--check-pins" ]]; then
    CHECK_PINS=1
elif [[ "${1:-}" == "--write-stamps-only" ]]; then
    WRITE_STAMPS_ONLY=1
elif [[ "${1:-}" == "--print-recipe-key" ]]; then
    PRINT_RECIPE_KEY=1
fi
STAMPS_ONLY=$(( CHECK_PINS || WRITE_STAMPS_ONLY || PRINT_RECIPE_KEY ))

if [[ "${STAMPS_ONLY}" -eq 0 ]] && ! in_container; then
    echo "== fetch-assets.sh: entering dev container via devshell.sh =="
    exec "${SCRIPT_DIR}/devshell.sh" "${REPO_ROOT}/tools/ci/local/fetch-assets.sh" "$@"
fi

# --- from here on, we are inside the dev container (or CI's container) -----

ASSETS_DIR="${NATRON_ASSETS_DIR:-${REPO_ROOT}/build/assets}"

# Every download is pinned in pins-assets.json and fetched through fetch.py
# (project mirror first, then upstream, sha256 enforced); the values below that
# name a ref or version are read from those pins.
FETCH_PY="${REPO_ROOT}/tools/ci/local/deps/fetch.py"
PINS_ASSETS="${NATRON_DEPS_PINS:-${REPO_ROOT}/tools/ci/local/deps/pins-assets.json}"

pin_field() {
    python3 -I -c 'import json, sys
for entry in json.load(open(sys.argv[1])):
    if entry["name"] == sys.argv[2]:
        print(entry[sys.argv[3]])
        sys.exit(0)
sys.exit("fetch-assets.sh: no pin named " + sys.argv[2])' "${PINS_ASSETS}" "$1" "$2"
}

fetch_pin() {
    python3 -I "${FETCH_PY}" "$@"
}

if [[ "${STAMPS_ONLY}" -eq 0 ]]; then
    mkdir -p "${ASSETS_DIR}"

    echo "== fetch-assets.sh =="
    echo "Repo root:   ${REPO_ROOT}"
    echo "Assets dir:  ${ASSETS_DIR}"
fi

# ---------------------------------------------------------------------------
# Plugins (openfx-io and openfx-misc, built from source against this
# container's libraries)
# ---------------------------------------------------------------------------
#
# All pins are exact commit SHAs, not branches or tags: this bundle is a
# test fixture (openfx-io) or a build-health check (openfx-misc), and either
# one silently changing under you turns an unrelated upstream commit into a
# mystery CI failure on your PR. Bump them deliberately, and re-run this
# script (it rebuilds when the stamp below no longer matches).
#
# OPENFX_IO_REF: charlesangus/openfx-io -- our fork, ahead of
# NatronGitHub/openfx-io. Fork-and-fix is the standing pattern for small
# changes to NatronGitHub repos. Deltas are recorded at charlesangus/
# openfx-io PRs #2-#9 (an earlier SEEXPR2_INCLUDES/LIBRARIES CMakeLists.txt
# fix and an OCIO default-colorspace fallback predate PR tracking); the
# Write node's layer-naming delta also needed
# charlesangus/openfx-supportext#1.
#
# This revision also has getClipComponents report each frame's layers,
# SeGrain/OIIOText/ReadPNG/WritePNG accept alpha-only (1-component) images,
# and its SupportExt read a missing colour channel as zero, not one.
#
# ReadEXR also decodes alpha-only files into 1-component buffers.
#
# Its reader and writer targets (ReadOIIO, ReadEXR, ReadPNG, ReadPFM,
# ReadFFmpeg and WriteOIIO, WriteEXR, WritePNG, WritePFM, WriteFFmpeg) are
# disabled because the native Read and Write handle those files, so the EXR,
# FFmpeg and PNG libraries are not linked. OIIOText, OIIOResize, SeExpr and
# RunScript are built.
#
# It also takes the OCIO config from the host's instance property and
# the working space and per-file-type colourspaces (8-bit, 16-bit, log,
# float) as defaults for new Reads and Writes, rebuilding the colourspace
# menus when the config changes. ReadPNG/ReadOIIO/WritePNG/WriteOIIO
# classify files by bit depth for those defaults.
#
# SEEXPR_REF: wdas/SeExpr, branch v1-2.11, not v2/v3 -- openfx-io's
# SeNoise.cpp targets the v1-2.11 header layout. Not forked.
OPENFX_IO_REF="$(pin_field openfx-io commit)"
SEEXPR_REF="$(pin_field SeExpr commit)"

# OPENFX_MISC_REF: charlesangus/openfx-misc -- our fork, ahead of
# NatronGitHub/openfx-misc. Fork-and-fix is the standing pattern for small
# changes to NatronGitHub repos (see OPENFX_IO_REF above). Deltas are
# recorded at charlesangus/openfx-misc PRs #1-#7; the per-channel
# "(Un)premult by" rename also needed charlesangus/openfx-supportext PRs
# #2-#3.
#
# This revision excludes the OFX Shuffle plugin, so Natron does not ship it
# alongside the native Shuffle and ShuffleCopy.
#
# It also has Grade, ColorCorrect, ContactSheet and LayerContactSheet accept
# alpha-only (1-component) images, and its SupportExt read a missing channel,
# alpha included, as zero rather than one.
#
# TimeBufferRead/Write accept alpha-only images too (they build only under
# DEBUG).
#
# This revision excludes the OFX Grade, ColorCorrect, Saturation, Clamp,
# Invert, Add, Multiply and Gamma plugins; the native nodes in Engine/Nodes/Color
# take their IDs. It also excludes Merge (with its presets, MergeRoto and the
# Merge 1.0 compat factories), Dissolve, Constant, Solid and CheckerBoard,
# which the native nodes in Engine/Nodes/Merge and Engine/Nodes/Generator take over.
# It also excludes Transform, TransformMasked, Crop, Position,
# Reformat (with its 1.1 compat factory) and CImgBlur, which the native nodes in
# Engine/Nodes/Transform and Engine/Nodes/Filter take over.
# It also excludes Keyer, ChromaKeyer, ColorLookup, CImgErode, CImgDilate and
# EdgeDetect, which the native nodes in Engine/Nodes/Keyer, Engine/Nodes/Color and Engine/Nodes/Filter take over.
#
# CImg/CImg.h.patch initialises the expression parser's variable name even when
# cimg_mp_operator_dollar is undefined.
#
# The plugins that stay OFX hold no premult state: premultChanged, the
# clip-premult auto-toggle and NoOp's output premult params are removed.
#
# Unlike openfx-io, its CMakeLists.txt has no variable-name bug and nothing in
# it depends on OIIO/OCIO/SeExpr, so it configures and links clean against
# this container with no other source changes needed.
OPENFX_MISC_REF="$(pin_field openfx-misc commit)"

# LCMS2_REF: mm2/Little-CMS at the lcms2.16 tag. Built from source even
# though the image already ships /usr/local/lib/liblcms2.so.2.0.19 with a
# header, because it ships no lcms2.pc -- and openfx-arena (a later plugin
# in this set) resolves it via pkg_search_module(LCMS2 REQUIRED lcms2).
# Hand-writing a .pc for a library this repo doesn't build would drift
# silently against the real image; building the pinned tag is cheaper to
# keep honest.
#
# LIBZIP_REF: nih-at/libzip at the v1.11.4 tag. Absent from the image
# entirely (no header, no library, no package) -- also needed by
# openfx-arena.
LCMS2_REF="$(pin_field Little-CMS commit)"
LIBZIP_REF="$(pin_field libzip commit)"

# IMAGEMAGICK_REF: ImageMagick/ImageMagick at the 7.1.1-6 tag, also needed by
# openfx-arena. Built Q32/HDRI: every Magick-based OFX plugin round-trips
# float buffers through Magick::FloatPixel, and a non-HDRI (integer) quantum
# would silently clip linear values on the way through. Flags are upstream
# Natron's own (tools/jenkins/include/scripts/pkg/imagemagick7.sh as of
# 576c2078^, before that tree was deleted), minus its CentOS-6 conditionals,
# plus two deltas this container forces -- see the comments on the build step
# below.
IMAGEMAGICK_REF="$(pin_field ImageMagick commit)"

# OPENFX_ARENA_REF: charlesangus/openfx-arena -- our fork. It fetches
# SupportExt from our fork, since the NatronGitHub mirror lacks the fix that
# reads a missing colour channel as zero.
#
# Its nine ImageMagick effects (Arc, Charcoal, Edges, Implode, Oilpaint,
# Polar, Reflection, Sketch, Tile) also accept alpha-only images, and the
# deprecated ImageMagick Text 5.7 is registered as
# net.fxarena.openfx.MagickText so only the pango Text owns
# net.fxarena.openfx.Text.
#
# Its reader targets (ReadPSD, ReadMisc, ReadKrita, OpenRaster, ReadSVG,
# ReadPDF, ReadCDR) are disabled because the native Read decodes those files,
# so the librsvg, poppler-glib and libcdr/librevenge dependencies are not
# needed. Its OpenFX-IO submodule is an openfx-io revision whose reader and
# writer targets are disabled too.
#
# Sketch seeds ImageMagick's random generator with a fixed value under a lock,
# so its noise is identical across renders and threads. Texture also seeds and
# draws under the same lock as Sketch, so both are deterministic under
# concurrent renders. The effects also hold ImageMagick's process-global
# thread limit fixed while they run, so renders with different OpenMP
# settings cannot change it under one another's per-thread arrays.
OPENFX_ARENA_REF="$(pin_field openfx-arena commit)"

# RAWSPEED_REF: darktable-org/rawspeed at the commit darktable's release
# below pins as its src/external/rawspeed submodule, so the decoder and the
# modules ported from that release agree. Not a plugin: Natron's own Engine
# links it (statically), so it is installed apart from the plugin deps, with
# its own stamp, into a directory CI caches alongside Plugins/. rawspeed has no
# install rule for its library or headers, only for cameras.xml, so the
# install below lays out lib/, include/ and a CMake package config itself.
#
# DARKTABLE_REF: darktable-org/darktable at the release-5.6.2 tag, the latest
# release. Nothing here builds darktable; this is the source revision the raw
# nodes are ported from and the reference renders are made with.
RAWSPEED_REF="$(pin_field rawspeed commit)"
DARKTABLE_REPO="https://github.com/darktable-org/darktable.git"
DARKTABLE_REF="20891f6c6fa7be995e5bf9dff9d1ee5062051773"
#
# DARKTABLE_MASTER_REF: a darktable-org/darktable master commit, for the modules that exist only
# on master (contrast & texture, src/iop/contrastntexture.c). Bumping DARKTABLE_REF would
# invalidate every reference made at it, so those modules are ported from, and their references
# rendered at, this second revision. Its EIGF (src/common/eigf.h, gaussian.c) is the release's.
DARKTABLE_MASTER_REF="fee19b421fdbf1bddd74307b68499943394993b6"

# LENSFUN_REF: lensfun/lensfun master, the 0.3.99 development line, which
# darktable's lens module supports through its LF_0395 API path. Not the image's
# own lensfun: aswf/ci-vfxall ships the 0.3.4 release, whose bundled database
# (format version 1, timestamped 2022-02) predates every recent camera body,
# while master carries the maintained format-version-2 database. Linked
# statically like rawspeed, with its own stamp, into a directory CI caches.
LENSFUN_REF="$(pin_field lensfun commit)"

# EXIV2_REF: Exiv2/exiv2 at the v0.28.9 tag (peeled commit), the latest 0.28
# release. Linked statically like rawspeed, with its own stamp, into a directory
# CI caches. Its dependencies, expat and zlib, are the image's shared libraries.
EXIV2_REF="$(pin_field exiv2 commit)"

# GLSLANG_VERSION: KhronosGroup/glslang, built and installed statically as the
# only glslang in the process. ncnn is configured against this install instead
# of its bundled fork: two different static glslangs in one binary would mix
# SpvOptions layouts.
GLSLANG_VERSION="$(pin_field glslang version)"

# NCNN_REF: Tencent/ncnn at the commit of release tag 20261020. Built
# statically with its Vulkan backend against the glslang above, with its own
# stamp, into a directory CI caches.
NCNN_REF="$(pin_field ncnn commit)"

# OPENVINO_REF: openvinotoolkit/openvino (Apache-2.0) at the commit of release
# tag 2026.5.0. Built from source rather than taken from the official archive
# because that archive ships its own libtbb.so.12, which would collide with the
# image's oneTBB that USD, OpenVDB and MoonRay already load. Shared, because
# the core dlopens its device plugin and frontends from beside itself.
#
# OPENVINO_TBB_VERSION: the oneTBB aswf/ci-vfxall 2027 installs in /usr/local.
# The build refuses any other, so an image bump that changes oneTBB has to
# bump this pin too, and that rebuilds OpenVINO against it.
OPENVINO_REF="$(pin_field openvino commit)"
OPENVINO_TBB_VERSION="2023.1.0"
# Every option, environment value and edit a build is given lives below and is
# hashed into that asset's stamp. Only paths into the assets directory are
# passed at the call sites, unhashed, so a stamp does not depend on where the
# checkout lives.
PLUGINS_CMAKE_FLAGS=(-DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/usr/local -DCMAKE_POLICY_VERSION_MINIMUM=3.5)
SEEXPR_CMAKE_FLAGS=(-DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_CXX_STANDARD=11 -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_POLICY_VERSION_MINIMUM=3.5)
SEEXPR_CMAKELISTS_SED=(-e "/SeExprEditor/d" -e "/demos/d" -e "/tests/d" -e "/doc/d")
LCMS2_CONFIGURE_FLAGS=(--disable-static)
LIBZIP_CMAKE_FLAGS=(
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_LIBDIR=lib
    -DBUILD_TOOLS=OFF
    -DBUILD_REGRESS=OFF
    -DBUILD_EXAMPLES=OFF
    -DBUILD_DOC=OFF
    -DENABLE_BZIP2=OFF
    -DENABLE_LZMA=OFF
    -DENABLE_ZSTD=OFF
)
IMAGEMAGICK_BUILD_ENV=(
    CFLAGS="-DMAGICKCORE_EXCLUDE_DEPRECATED=1"
    CXXFLAGS="-DMAGICKCORE_EXCLUDE_DEPRECATED=1"
    CPPFLAGS="-I/usr/local/include/freetype2"
    LDFLAGS="-L/usr/local/lib -Wl,-rpath,/usr/local/lib"
)
IMAGEMAGICK_CONFIGURE_FLAGS=(
    --with-magick-plus-plus=yes
    --with-quantum-depth=32
    --enable-hdri
    --disable-static
    --enable-shared
    --without-modules
    --enable-zero-configuration
    --without-x
    --with-lcms
    --with-png
    --with-zlib
    --with-freetype
    --with-fontconfig
    --with-libheif
    --without-jxl
    --without-dps
    --without-djvu
    --without-fftw
    --without-fpx
    --without-gslib
    --without-gvc
    --without-jbig
    --without-jpeg
    --without-openjp2
    --without-lqr
    --without-lzma
    --without-openexr
    --without-pango
    --without-rsvg
    --without-tiff
    --without-webp
    --without-xml
    --without-bzlib
)
RAWSPEED_DEP_INCLUDE_DIR="/usr/local/include"
RAWSPEED_DEP_PUGIXML="/usr/local/lib/libpugixml.so"
RAWSPEED_DEP_JPEG="/usr/local/lib/libjpeg.so"
RAWSPEED_DEP_ZLIB="/usr/local/lib/libz.so"
RAWSPEED_CMAKE_FLAGS=(
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_PREFIX_PATH=/usr/local
    -DCMAKE_INSTALL_DATAROOTDIR=share
    -DBINARY_PACKAGE_BUILD=ON
    -DRAWSPEED_ENABLE_WERROR=OFF
    -DRAWSPEED_ENABLE_DEBUG_INFO=OFF
    -DWITH_OPENMP=OFF
    -DWITH_PUGIXML=ON
    -DUSE_BUNDLED_PUGIXML=OFF
    -DWITH_JPEG=ON
    -DWITH_ZLIB=ON
    -DUSE_BUNDLED_ZLIB=OFF
    -DUSE_XMLLINT=OFF
    -DBUILD_TESTING=OFF
    -DBUILD_TOOLS=OFF
    -DBUILD_BENCHMARKING=OFF
    -DBUILD_FUZZERS=OFF
    -DBUILD_DOCS=OFF
    -DPugixml_INCLUDE_DIR="${RAWSPEED_DEP_INCLUDE_DIR}"
    -DPugixml_LIBRARY="${RAWSPEED_DEP_PUGIXML}"
    -DJPEG_INCLUDE_DIR="${RAWSPEED_DEP_INCLUDE_DIR}"
    -DJPEG_LIBRARY="${RAWSPEED_DEP_JPEG}"
    -DZLIB_INCLUDE_DIR="${RAWSPEED_DEP_INCLUDE_DIR}"
    -DZLIB_LIBRARY="${RAWSPEED_DEP_ZLIB}"
)
LENSFUN_CMAKE_FLAGS=(
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_LIBDIR=lib
    -DCMAKE_INSTALL_DATAROOTDIR=share
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    -DBUILD_STATIC=ON
    -DBUILD_TESTS=OFF
    -DBUILD_LENSTOOL=OFF
    -DBUILD_DOC=OFF
    -DINSTALL_PYTHON_MODULE=OFF
    -DINSTALL_HELPER_SCRIPTS=OFF
)
LENSFUN_DEP_GLIB="/usr/lib64/libglib-2.0.so"
EXIV2_DEP_INCLUDE_DIR="/usr/local/include"
EXIV2_DEP_ZLIB="/usr/local/lib/libz.so"
EXIV2_CMAKE_FLAGS=(
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_PREFIX_PATH=/usr/local
    -DCMAKE_INSTALL_LIBDIR=lib
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    -DBUILD_SHARED_LIBS=OFF
    -DEXIV2_ENABLE_BMFF=ON
    -DEXIV2_ENABLE_XMP=ON
    -DEXIV2_ENABLE_EXTERNAL_XMP=OFF
    -DEXIV2_ENABLE_PNG=ON
    -DEXIV2_ENABLE_VIDEO=ON
    -DEXIV2_ENABLE_INIH=OFF
    -DEXIV2_ENABLE_BROTLI=OFF
    -DEXIV2_ENABLE_NLS=OFF
    -DEXIV2_ENABLE_WEBREADY=OFF
    -DEXIV2_ENABLE_CURL=OFF
    -DEXIV2_ENABLE_SSH=OFF
    -DEXIV2_BUILD_EXIV2_COMMAND=OFF
    -DEXIV2_BUILD_SAMPLES=OFF
    -DEXIV2_BUILD_UNIT_TESTS=OFF
    -DEXIV2_BUILD_DOC=OFF
    -DEXIV2_TEAM_WARNINGS_AS_ERRORS=OFF
    -DZLIB_INCLUDE_DIR="${EXIV2_DEP_INCLUDE_DIR}"
    -DZLIB_LIBRARY="${EXIV2_DEP_ZLIB}"
)
GLSLANG_CMAKE_FLAGS=(
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_LIBDIR=lib
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    -DBUILD_SHARED_LIBS=OFF
    -DENABLE_OPT=OFF
    -DENABLE_HLSL=OFF
    -DENABLE_GLSLANG_BINARIES=OFF
    -DGLSLANG_TESTS=OFF
    -DBUILD_EXTERNAL=OFF
    -DGLSLANG_ENABLE_INSTALL=ON
)
NCNN_CMAKE_FLAGS=(
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_LIBDIR=lib
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    -DNCNN_VULKAN=ON
    -DNCNN_SIMPLEVK=ON
    -DNCNN_SHARED_LIB=OFF
    -DNCNN_SYSTEM_GLSLANG=ON
    -DNCNN_BUILD_TOOLS=OFF
    -DNCNN_BUILD_EXAMPLES=OFF
    -DNCNN_BUILD_BENCHMARK=OFF
    -DNCNN_BUILD_TESTS=OFF
)
OPENVINO_CMAKE_FLAGS=(
    -DCMAKE_BUILD_TYPE=Release
    -DBUILD_SHARED_LIBS=ON
    -DENABLE_INTEL_CPU=ON
    -DENABLE_INTEL_GPU=OFF
    -DENABLE_INTEL_NPU=OFF
    -DENABLE_TEMPLATE=OFF
    -DENABLE_PROXY=OFF
    -DENABLE_AUTO=OFF
    -DENABLE_HETERO=OFF
    -DENABLE_MULTI=OFF
    -DENABLE_AUTO_BATCH=OFF
    -DENABLE_OV_ONNX_FRONTEND=ON
    -DENABLE_OV_IR_FRONTEND=ON
    -DENABLE_OV_PADDLE_FRONTEND=OFF
    -DENABLE_OV_TF_FRONTEND=OFF
    -DENABLE_OV_TF_LITE_FRONTEND=OFF
    -DENABLE_OV_PYTORCH_FRONTEND=OFF
    -DENABLE_OV_JAX_FRONTEND=OFF
    -DENABLE_OV_GGUF_FRONTEND=OFF
    -DTHREADING=TBB
    -DENABLE_SYSTEM_TBB=ON
    -DENABLE_TBBBIND_2_5=OFF
    -DENABLE_PLUGINS_XML=OFF
    -DENABLE_PYTHON=OFF
    -DENABLE_JS=OFF
    -DENABLE_SAMPLES=OFF
    -DENABLE_TESTS=OFF
    -DENABLE_CLANG_FORMAT=OFF
    -DENABLE_NCC_STYLE=OFF
    -DCMAKE_COMPILE_WARNING_AS_ERROR=OFF
)

rawspeed_config_cmake() {
    cat <<CONFIG
# Generated by tools/ci/local/fetch-assets.sh. Do not edit.
get_filename_component(_rawspeed_prefix "\${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(rawspeed_REF "${RAWSPEED_REF}")
set(rawspeed_CAMERAS_XML "\${_rawspeed_prefix}/share/rawspeed/cameras.xml")
if(NOT TARGET rawspeed::rawspeed)
    add_library(rawspeed::rawspeed STATIC IMPORTED)
    set_target_properties(rawspeed::rawspeed PROPERTIES
        IMPORTED_LOCATION "\${_rawspeed_prefix}/lib/librawspeed.a"
        INTERFACE_INCLUDE_DIRECTORIES "\${_rawspeed_prefix}/include/rawspeed"
        INTERFACE_COMPILE_FEATURES cxx_std_20
        INTERFACE_LINK_LIBRARIES "${RAWSPEED_DEP_PUGIXML};${RAWSPEED_DEP_JPEG};${RAWSPEED_DEP_ZLIB}")
endif()
unset(_rawspeed_prefix)
CONFIG
}

lensfun_config_cmake() {
    cat <<CONFIG
# Generated by tools/ci/local/fetch-assets.sh. Do not edit.
get_filename_component(_lensfun_prefix "\${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(lensfun_REF "${LENSFUN_REF}")
set(lensfun_DATABASE_DIR "\${_lensfun_prefix}/share/lensfun/version_2")
if(NOT TARGET lensfun::lensfun)
    add_library(lensfun::lensfun STATIC IMPORTED)
    set_target_properties(lensfun::lensfun PROPERTIES
        IMPORTED_LOCATION "\${_lensfun_prefix}/lib/liblensfun.a"
        INTERFACE_INCLUDE_DIRECTORIES "\${_lensfun_prefix}/include/lensfun"
        INTERFACE_COMPILE_DEFINITIONS CONF_LENSFUN_STATIC
        INTERFACE_LINK_LIBRARIES "${LENSFUN_DEP_GLIB}")
endif()
unset(_lensfun_prefix)
CONFIG
}

flags_digest() {
    printf '%s\n' "$@" | sha256sum | cut -c1-12
}

# The compiled assets link against the dev image's compiler and libraries, so
# their stamps name the image.
# devshell.sh passes the image a container was created from as NATRON_DEV_IMAGE,
# since a long-lived container can predate the checkout's image. CI's job image
# is the one dev-image-tag.sh names for the same checkout.
DEV_IMAGE="${NATRON_DEV_IMAGE:-$("${SCRIPT_DIR}/dev-image-tag.sh" "${REPO_ROOT}")}"
DEV_IMAGE_TAG="${DEV_IMAGE##*:}"
FETCH_PY_DIGEST="$(sha256sum < "${FETCH_PY}" | cut -c1-12)"

PLUGINS_TARGET="${ASSETS_DIR}/Plugins"
PLUGINS_SRC_DIR="${ASSETS_DIR}/plugin-src"
DEPS_PREFIX="${PLUGINS_SRC_DIR}/deps-install"
PLUGINS_STAMP="${PLUGINS_TARGET}/.natron-plugin-pins"
# Both CImg pins name one dtschump/CImg commit; the build step checks it against
# openfx-misc's CImg/Makefile.
CIMG_PIN_URL="$(pin_field CImg.h url)"
CIMG_PIN_COMMIT="${CIMG_PIN_URL#*/dtschump/CImg/}"
CIMG_PIN_COMMIT="${CIMG_PIN_COMMIT%%/*}"
CIMG_PIN_SHA256="$(pin_field CImg.h sha256)-$(pin_field inpaint.h sha256)"
# CImg.h outlives plugin-src/ (which CI does not cache) because the native
# kernel tests compare against it; Tests/CMakeLists.txt reads this path.
CIMG_HEADER_KEPT="${ASSETS_DIR}/CImg/CImg.h"
# The plugin build's own dependencies are not cached, but a local plugin-src/
# outlives a stamp change, so they carry a stamp of their own.
DEPS_PREFIX_STAMP="${PLUGINS_SRC_DIR}/.natron-plugin-deps-pin"
SEEXPR_PREFIX="${PLUGINS_SRC_DIR}/SeExpr-install"
DEPS_RECIPE="recipe=${ASSET_RECIPE_VERSION} image=${DEV_IMAGE_TAG} fetch=${FETCH_PY_DIGEST} flags=$(flags_digest "${SEEXPR_CMAKE_FLAGS[@]}" "${SEEXPR_CMAKELISTS_SED[@]}" "${LCMS2_CONFIGURE_FLAGS[@]}" "${LIBZIP_CMAKE_FLAGS[@]}" "${IMAGEMAGICK_BUILD_ENV[@]}" "${IMAGEMAGICK_CONFIGURE_FLAGS[@]}")"
DEPS_WANT="seexpr=${SEEXPR_REF} lcms2=${LCMS2_REF} libzip=${LIBZIP_REF} imagemagick=${IMAGEMAGICK_REF} ${DEPS_RECIPE}"
PLUGINS_RECIPE="recipe=${ASSET_RECIPE_VERSION} image=${DEV_IMAGE_TAG} fetch=${FETCH_PY_DIGEST} flags=$(flags_digest "${PLUGINS_CMAKE_FLAGS[@]}" "${DEPS_RECIPE}")"
PLUGINS_WANT="openfx-io=${OPENFX_IO_REF} seexpr=${SEEXPR_REF} openfx-misc=${OPENFX_MISC_REF} lcms2=${LCMS2_REF} libzip=${LIBZIP_REF} imagemagick=${IMAGEMAGICK_REF} openfx-arena=${OPENFX_ARENA_REF} cimg=${CIMG_PIN_COMMIT} cimg-sha256=${CIMG_PIN_SHA256} ${PLUGINS_RECIPE}"

RAWSPEED_PREFIX="${ASSETS_DIR}/rawspeed"
RAWSPEED_STAMP="${RAWSPEED_PREFIX}/.natron-rawspeed-pin"
RAWSPEED_RECIPE="recipe=${ASSET_RECIPE_VERSION} image=${DEV_IMAGE_TAG} fetch=${FETCH_PY_DIGEST} flags=$(flags_digest "${RAWSPEED_CMAKE_FLAGS[@]}" "$(RAWSPEED_REF='' rawspeed_config_cmake)")"
RAWSPEED_WANT="rawspeed=${RAWSPEED_REF} ${RAWSPEED_RECIPE}"

LENSFUN_PREFIX="${ASSETS_DIR}/lensfun"
LENSFUN_STAMP="${LENSFUN_PREFIX}/.natron-lensfun-pin"
LENSFUN_RECIPE="recipe=${ASSET_RECIPE_VERSION} image=${DEV_IMAGE_TAG} fetch=${FETCH_PY_DIGEST} flags=$(flags_digest "${LENSFUN_CMAKE_FLAGS[@]}" "$(LENSFUN_REF='' lensfun_config_cmake)")"
LENSFUN_WANT="lensfun=${LENSFUN_REF} ${LENSFUN_RECIPE}"

EXIV2_PREFIX="${ASSETS_DIR}/exiv2"
EXIV2_STAMP="${EXIV2_PREFIX}/.natron-exiv2-pin"
EXIV2_RECIPE="recipe=${ASSET_RECIPE_VERSION} image=${DEV_IMAGE_TAG} fetch=${FETCH_PY_DIGEST} flags=$(flags_digest "${EXIV2_CMAKE_FLAGS[@]}")"
EXIV2_WANT="exiv2=${EXIV2_REF} ${EXIV2_RECIPE}"

GLSLANG_PREFIX="${ASSETS_DIR}/glslang"
GLSLANG_STAMP="${GLSLANG_PREFIX}/.natron-glslang-pin"
GLSLANG_RECIPE="recipe=${ASSET_RECIPE_VERSION} image=${DEV_IMAGE_TAG} fetch=${FETCH_PY_DIGEST} flags=$(flags_digest "${GLSLANG_CMAKE_FLAGS[@]}")"
GLSLANG_WANT="glslang=${GLSLANG_VERSION} ${GLSLANG_RECIPE}"

NCNN_PREFIX="${ASSETS_DIR}/ncnn"
NCNN_STAMP="${NCNN_PREFIX}/.natron-ncnn-pin"
NCNN_RECIPE="recipe=${ASSET_RECIPE_VERSION} image=${DEV_IMAGE_TAG} fetch=${FETCH_PY_DIGEST} flags=$(flags_digest "${NCNN_CMAKE_FLAGS[@]}" "${GLSLANG_RECIPE}")"
NCNN_WANT="ncnn=${NCNN_REF} glslang=${GLSLANG_VERSION} ${NCNN_RECIPE}"

OPENVINO_PREFIX="${ASSETS_DIR}/openvino"
OPENVINO_STAMP="${OPENVINO_PREFIX}/.natron-openvino-pin"
OPENVINO_RECIPE="recipe=${ASSET_RECIPE_VERSION} image=${DEV_IMAGE_TAG} fetch=${FETCH_PY_DIGEST} flags=$(flags_digest "${OPENVINO_CMAKE_FLAGS[@]}")"
OPENVINO_WANT="openvino=${OPENVINO_REF} tbb=${OPENVINO_TBB_VERSION} ${OPENVINO_RECIPE}"

if [[ "${PRINT_RECIPE_KEY}" -eq 1 ]]; then
    flags_digest "${PLUGINS_RECIPE}" "${RAWSPEED_RECIPE}" "${LENSFUN_RECIPE}" "${EXIV2_RECIPE}" "${GLSLANG_RECIPE}" "${NCNN_RECIPE}" "${OPENVINO_RECIPE}"
    exit 0
fi

if [[ "${CHECK_PINS}" -eq 1 ]]; then
    pins_ok=1
    if [ ! -f "${PLUGINS_STAMP}" ] || [ "$(cat "${PLUGINS_STAMP}")" != "${PLUGINS_WANT}" ]; then
        echo "fetch-assets.sh: ${PLUGINS_TARGET} was not built at the pinned refs." >&2
        echo "  built:  $(cat "${PLUGINS_STAMP}" 2>/dev/null || echo "<no stamp>")" >&2
        echo "  pinned: ${PLUGINS_WANT}" >&2
        pins_ok=0
    fi
    if [ ! -f "${RAWSPEED_STAMP}" ] || [ "$(cat "${RAWSPEED_STAMP}")" != "${RAWSPEED_WANT}" ]; then
        echo "fetch-assets.sh: ${RAWSPEED_PREFIX} was not built at the pinned ref." >&2
        echo "  built:  $(cat "${RAWSPEED_STAMP}" 2>/dev/null || echo "<no stamp>")" >&2
        echo "  pinned: ${RAWSPEED_WANT}" >&2
        pins_ok=0
    fi
    if [ ! -f "${LENSFUN_STAMP}" ] || [ "$(cat "${LENSFUN_STAMP}")" != "${LENSFUN_WANT}" ]; then
        echo "fetch-assets.sh: ${LENSFUN_PREFIX} was not built at the pinned ref." >&2
        echo "  built:  $(cat "${LENSFUN_STAMP}" 2>/dev/null || echo "<no stamp>")" >&2
        echo "  pinned: ${LENSFUN_WANT}" >&2
        pins_ok=0
    fi
    if [ ! -f "${EXIV2_STAMP}" ] || [ "$(cat "${EXIV2_STAMP}")" != "${EXIV2_WANT}" ]; then
        echo "fetch-assets.sh: ${EXIV2_PREFIX} was not built at the pinned ref." >&2
        echo "  built:  $(cat "${EXIV2_STAMP}" 2>/dev/null || echo "<no stamp>")" >&2
        echo "  pinned: ${EXIV2_WANT}" >&2
        pins_ok=0
    fi
    if [ ! -f "${GLSLANG_STAMP}" ] || [ "$(cat "${GLSLANG_STAMP}")" != "${GLSLANG_WANT}" ]; then
        echo "fetch-assets.sh: ${GLSLANG_PREFIX} was not built at the pinned version." >&2
        echo "  built:  $(cat "${GLSLANG_STAMP}" 2>/dev/null || echo "<no stamp>")" >&2
        echo "  pinned: ${GLSLANG_WANT}" >&2
        pins_ok=0
    fi
    if [ ! -f "${NCNN_STAMP}" ] || [ "$(cat "${NCNN_STAMP}")" != "${NCNN_WANT}" ]; then
        echo "fetch-assets.sh: ${NCNN_PREFIX} was not built at the pinned ref." >&2
        echo "  built:  $(cat "${NCNN_STAMP}" 2>/dev/null || echo "<no stamp>")" >&2
        echo "  pinned: ${NCNN_WANT}" >&2
        pins_ok=0
    fi
    if [ ! -f "${OPENVINO_STAMP}" ] || [ "$(cat "${OPENVINO_STAMP}")" != "${OPENVINO_WANT}" ]; then
        echo "fetch-assets.sh: ${OPENVINO_PREFIX} was not built at the pinned ref." >&2
        echo "  built:  $(cat "${OPENVINO_STAMP}" 2>/dev/null || echo "<no stamp>")" >&2
        echo "  pinned: ${OPENVINO_WANT}" >&2
        pins_ok=0
    fi
    if [[ "${pins_ok}" -eq 1 ]]; then
        exit 0
    fi
    echo "Run tools/ci/local/fetch-assets.sh to rebuild them." >&2
    exit 1
fi

if [[ "${WRITE_STAMPS_ONLY}" -eq 1 ]]; then
    mkdir -p "${PLUGINS_TARGET}" "${RAWSPEED_PREFIX}" "${LENSFUN_PREFIX}" "${EXIV2_PREFIX}" "${GLSLANG_PREFIX}" "${NCNN_PREFIX}" "${OPENVINO_PREFIX}"
    echo "${PLUGINS_WANT}" > "${PLUGINS_STAMP}"
    echo "${RAWSPEED_WANT}" > "${RAWSPEED_STAMP}"
    echo "${LENSFUN_WANT}" > "${LENSFUN_STAMP}"
    echo "${EXIV2_WANT}" > "${EXIV2_STAMP}"
    echo "${GLSLANG_WANT}" > "${GLSLANG_STAMP}"
    echo "${NCNN_WANT}" > "${NCNN_STAMP}"
    echo "${OPENVINO_WANT}" > "${OPENVINO_STAMP}"
    exit 0
fi

# Removes a managed asset directory whose stamp is missing or differs from the
# stamp this script would write now, so a partially restored cache never keeps
# an output the rebuild below would only half replace.
prune_stale_asset() {
    local dir="$1" stamp="$2" want="$3"
    if [ -d "${dir}" ] && { [ ! -f "${stamp}" ] || [ "$(cat "${stamp}")" != "${want}" ]; }; then
        echo "[prune] removing stale ${dir} (stamp: $(cat "${stamp}" 2>/dev/null || echo "<none>"))"
        rm -rf "${dir:?}"
        return 0
    fi
    return 1
}

# Only this script's own outputs; plugin-src/ and anything else under the
# assets directory is left alone. CImg/ holds just the header the plugin build
# keeps, so it goes with the plugin bundles.
if prune_stale_asset "${PLUGINS_TARGET}" "${PLUGINS_STAMP}" "${PLUGINS_WANT}"; then
    if [ -d "${ASSETS_DIR}/CImg" ]; then
        echo "[prune] removing ${ASSETS_DIR}/CImg with the plugin bundles"
        rm -rf "${ASSETS_DIR:?}/CImg"
    fi
fi
prune_stale_asset "${RAWSPEED_PREFIX}" "${RAWSPEED_STAMP}" "${RAWSPEED_WANT}" || true
prune_stale_asset "${LENSFUN_PREFIX}" "${LENSFUN_STAMP}" "${LENSFUN_WANT}" || true
prune_stale_asset "${EXIV2_PREFIX}" "${EXIV2_STAMP}" "${EXIV2_WANT}" || true
prune_stale_asset "${GLSLANG_PREFIX}" "${GLSLANG_STAMP}" "${GLSLANG_WANT}" || true
prune_stale_asset "${NCNN_PREFIX}" "${NCNN_STAMP}" "${NCNN_WANT}" || true
prune_stale_asset "${OPENVINO_PREFIX}" "${OPENVINO_STAMP}" "${OPENVINO_WANT}" || true

# Defined unconditionally (not just in the build branch below) so both the
# "already built -- skipping" and the "building..." paths can probe these
# bundles with verify_plugin_loads afterwards.
IO_OFX="${PLUGINS_TARGET}/IO.ofx.bundle/Contents/Linux-x86-64/IO.ofx"
MISC_OFX="${PLUGINS_TARGET}/Misc.ofx.bundle/Contents/Linux-x86-64/Misc.ofx"
CIMG_OFX="${PLUGINS_TARGET}/CImg.ofx.bundle/Contents/Linux-x86-64/CImg.ofx"
ARENA_OFX="${PLUGINS_TARGET}/Arena.ofx.bundle/Contents/Linux-x86-64/Arena.ofx"

# A cached assets directory can still hold any OpenFX metadata example bundle
# (Compare, Contribute, TimeCode, Print, Copy, Modify, View, ...) and the
# TestPlugins directory that used to hold them. The native metadata nodes
# replace them, and a leftover bundle would load beside them and ship. This runs
# before the stamp check so the fast path cleans too.
rm -rf "${PLUGINS_TARGET:?}"/metadata*.ofx.bundle \
       "${ASSETS_DIR:?}/TestPlugins" \
       "${PLUGINS_SRC_DIR:?}/openfx-metadata"

if [ -f "${PLUGINS_STAMP}" ] && [ "$(cat "${PLUGINS_STAMP}")" = "${PLUGINS_WANT}" ] && [ -f "${CIMG_HEADER_KEPT}" ]; then
    echo "[Plugins] already built at the pinned refs -- skipping."
    echo "[Plugins]   ${PLUGINS_WANT}"
else
    echo "[Plugins] building openfx-io and openfx-misc from source..."
    echo "[Plugins]   ${PLUGINS_WANT}"

    mkdir -p "${PLUGINS_SRC_DIR}"
    if [ ! -f "${DEPS_PREFIX_STAMP}" ] || [ "$(cat "${DEPS_PREFIX_STAMP}")" != "${DEPS_WANT}" ]; then
        rm -rf "${DEPS_PREFIX:?}" "${SEEXPR_PREFIX:?}"
    fi

    fetch_pin openfx-io "${PLUGINS_SRC_DIR}/openfx-io"
    fetch_pin SeExpr "${PLUGINS_SRC_DIR}/SeExpr"
    fetch_pin openfx-misc "${PLUGINS_SRC_DIR}/openfx-misc"
    fetch_pin Little-CMS "${PLUGINS_SRC_DIR}/Little-CMS"
    fetch_pin libzip "${PLUGINS_SRC_DIR}/libzip"
    fetch_pin ImageMagick "${PLUGINS_SRC_DIR}/ImageMagick"
    fetch_pin openfx-arena "${PLUGINS_SRC_DIR}/openfx-arena"

    # --- lcms2 ---------------------------------------------------------
    # `configure` is checked into the tag (not generated at release time
    # only), so no autoreconf/autogen.sh step is needed here.
    # --disable-static: only the shared lib + .pc are needed downstream.
    if [ ! -f "${DEPS_PREFIX}/lib/pkgconfig/lcms2.pc" ]; then
        echo "[Plugins] building lcms2..."
        (
            cd "${PLUGINS_SRC_DIR}/Little-CMS"
            ./configure --prefix="${DEPS_PREFIX}" "${LCMS2_CONFIGURE_FLAGS[@]}" > /dev/null
            make -j "$(nproc)" > /dev/null
            make install > /dev/null
        )
    fi

    # --- libzip ----------------------------------------------------------
    # All optional compression backends turned off: this bundle only needs
    # plain zip read/write, and each extra codec is another image library
    # this build would otherwise have to trust find_package() to locate
    # correctly.
    if [ ! -f "${DEPS_PREFIX}/lib/pkgconfig/libzip.pc" ]; then
        echo "[Plugins] building libzip..."
        LIBZIP_BUILD="${PLUGINS_SRC_DIR}/libzip/build"
        rm -rf "${LIBZIP_BUILD}"
        cmake -S "${PLUGINS_SRC_DIR}/libzip" -B "${LIBZIP_BUILD}" \
            -DCMAKE_INSTALL_PREFIX="${DEPS_PREFIX}" "${LIBZIP_CMAKE_FLAGS[@]}" \
            > /dev/null
        cmake --build "${LIBZIP_BUILD}" -j "$(nproc)" > /dev/null
        cmake --install "${LIBZIP_BUILD}" > /dev/null
    fi

    # --- ImageMagick -----------------------------------------------------
    # PKG_CONFIG_PATH points at DEPS_PREFIX first so --with-lcms resolves the
    # lcms2 built above (the image's own liblcms2 ships no .pc, so without
    # this configure would not find lcms2 at all rather than finding the
    # wrong one).
    #
    # --without-jxl: this image's libjxl (0.12 under /usr/local) changed
    # JxlDecoderGetColorAsICCProfile's signature and ImageMagick's
    # coders/jxl.c does not compile against it.
    #
    # LDFLAGS/CPPFLAGS: the image carries FreeType 2.10.4 at /usr/lib64 and
    # 2.13.x at /usr/local; `pkg-config freetype2` resolves the former, but
    # /usr/local/lib/libharfbuzz.so.0 needs the latter's FT_Get_Paint*
    # symbols. Forcing the /usr/local headers and an rpath back to
    # /usr/local/lib is what makes the two agree. This FreeType split is an
    # image-level property, not specific to ImageMagick -- expect it to bite
    # any future font-touching dependency built in this container.
    if [ ! -f "${DEPS_PREFIX}/lib/pkgconfig/Magick++.pc" ]; then
        echo "[Plugins] building ImageMagick (Q32 HDRI)..."
        (
            cd "${PLUGINS_SRC_DIR}/ImageMagick"
            env PKG_CONFIG_PATH="${DEPS_PREFIX}/lib/pkgconfig:${PKG_CONFIG_PATH:-}" \
                "${IMAGEMAGICK_BUILD_ENV[@]}" \
                ./configure --prefix="${DEPS_PREFIX}" "${IMAGEMAGICK_CONFIGURE_FLAGS[@]}" \
                > /dev/null
            make -j "$(nproc)" > /dev/null
            make install > /dev/null
        )
    fi

    # --- SeExpr ------------------------------------------------------------
    # The sed is openfx-io's own CI recipe: drop the editor/demos/tests/doc
    # subdirectories, which pull in a Qt4/Qt5 dependency this image cannot
    # satisfy (its qmake is Qt 6.8.3, which SeExpr's find_package rejects as
    # "unsuitable") and which we have no use for.
    #
    # POSITION_INDEPENDENT_CODE is what makes the static archive linkable
    # into IO.ofx (a shared object); without it the link fails on
    # relocations. CMAKE_POLICY_VERSION_MINIMUM is needed because both
    # projects declare cmake_minimum_required(VERSION 3.1) and the image
    # ships CMake 4.x, which refuses <3.5 compatibility outright.
    if [ ! -f "${SEEXPR_PREFIX}/lib/libSeExpr.a" ]; then
        echo "[Plugins] building SeExpr (static)..."
        sed -i "${SEEXPR_CMAKELISTS_SED[@]}" "${PLUGINS_SRC_DIR}/SeExpr/CMakeLists.txt"
        cmake -S "${PLUGINS_SRC_DIR}/SeExpr" -B "${PLUGINS_SRC_DIR}/SeExpr/build" \
            -DCMAKE_INSTALL_PREFIX="${SEEXPR_PREFIX}" "${SEEXPR_CMAKE_FLAGS[@]}" \
            > /dev/null
        cmake --build "${PLUGINS_SRC_DIR}/SeExpr/build" -j "$(nproc)" > /dev/null
        cmake --install "${PLUGINS_SRC_DIR}/SeExpr/build" > /dev/null
    fi
    echo "${DEPS_WANT}" > "${DEPS_PREFIX_STAMP}"

    # --- openfx-io ---------------------------------------------------------
    # SEEXPR2_LIBRARY/SEEXPR2_INCLUDE_DIR tell FindSeExpr2.cmake where our
    # locally-built SeExpr landed; it searches default paths only, and our
    # prefix is deliberately not one. The plural spellings that used to be
    # passed here too are gone -- the fork's CMakeLists.txt now reads these
    # singular names, which is the whole point of pinning the fork.
    #
    # FFmpeg is deliberately absent (ASWF ships none), and the bundle has no
    # FFmpeg plugins.
    echo "[Plugins] building openfx-io..."
    IO_BUILD="${PLUGINS_SRC_DIR}/openfx-io/build"
    rm -rf "${IO_BUILD}"
    cmake -S "${PLUGINS_SRC_DIR}/openfx-io" -B "${IO_BUILD}" \
        "${PLUGINS_CMAKE_FLAGS[@]}" \
        -DSEEXPR2_LIBRARY="${SEEXPR_PREFIX}/lib/libSeExpr.a" \
        -DSEEXPR2_INCLUDE_DIR="${SEEXPR_PREFIX}/include"
    cmake --build "${IO_BUILD}" -j "$(nproc)"

    # --- openfx-misc ---------------------------------------------------------
    # openfx-misc's CMakeLists.txt globs CImg/CImg.h and
    # CImg/Inpaint/inpaint.h as sources for the CImg.ofx target, but never
    # fetches them -- it assumes they're already there. Upstream's own
    # Makefile build (not the CMake build CI uses) fetches both files from
    # dtschump/CImg and patches them; CMake has no equivalent, so a plain
    # `cmake --build` links Misc.ofx (it doesn't need CImg.h) and then fails
    # partway through CImg.ofx with a "no such file" on Inpaint/inpaint.h.
    # The CImg pins hold the commit openfx-misc's own CImg/Makefile expects at
    # OPENFX_MISC_REF; a bump of one without the other fails here.
    echo "[Plugins] building openfx-misc..."
    MISC_SRC="${PLUGINS_SRC_DIR}/openfx-misc"
    MISC_BUILD="${MISC_SRC}/build"

    CIMG_VERSION="$(sed -n 's/^CIMGVERSION=//p' "${MISC_SRC}/CImg/Makefile")"
    if [ -z "${CIMG_VERSION}" ]; then
        echo "[Plugins] ERROR: could not read CIMGVERSION from ${MISC_SRC}/CImg/Makefile" >&2
        exit 1
    fi
    if [ "${CIMG_PIN_COMMIT}" != "${CIMG_VERSION}" ]; then
        echo "[Plugins] ERROR: openfx-misc's CImg/Makefile wants CImg ${CIMG_VERSION}, but the CImg.h and inpaint.h pins are at ${CIMG_PIN_COMMIT}" >&2
        exit 1
    fi
    fetch_pin CImg.h "${MISC_SRC}/CImg/CImg.h"
    fetch_pin inpaint.h "${MISC_SRC}/CImg/Inpaint/inpaint.h"
    patch -p0 -d "${MISC_SRC}/CImg" < "${MISC_SRC}/CImg/Inpaint/inpaint.h.patch" > /dev/null
    patch -p0 -d "${MISC_SRC}/CImg" < "${MISC_SRC}/CImg/CImg.h.patch" > /dev/null
    mkdir -p "${ASSETS_DIR}/CImg"
    cp "${MISC_SRC}/CImg/CImg.h" "${CIMG_HEADER_KEPT}"

    rm -rf "${MISC_BUILD}"
    cmake -S "${MISC_SRC}" -B "${MISC_BUILD}" \
        "${PLUGINS_CMAKE_FLAGS[@]}"
    cmake --build "${MISC_BUILD}" -j "$(nproc)"

    # --- openfx-arena ---------------------------------------------------------
    # The CMake build, not Makefile.master: the latter runs `pkg-config
    # OpenColorIO` unconditionally, and this image ships OCIO as a CMake
    # config package (libs/OpenColorIOConfig.cmake under /usr/local) with no
    # .pc file at all -- Makefile.master would fail before touching any of
    # openfx-arena's actual sources. The CMake build never needs OCIO in the
    # first place: GenericOCIO.cpp is only compiled under #ifdef
    # OFX_IO_USING_OCIO, which nothing here defines.
    #
    # PKG_CONFIG_PATH resolves Magick++/lcms2/libzip to the pinned builds
    # above; fontconfig, pangocairo, libxml-2.0, glib-2.0 and cairo all
    # resolve fine against the image's own packages, so nothing else needs
    # steering here.
    echo "[Plugins] building openfx-arena..."
    ARENA_SRC="${PLUGINS_SRC_DIR}/openfx-arena"
    ARENA_BUILD="${ARENA_SRC}/build"
    rm -rf "${ARENA_BUILD}"
    env PKG_CONFIG_PATH="${DEPS_PREFIX}/lib/pkgconfig:${PKG_CONFIG_PATH:-}" \
        cmake -S "${ARENA_SRC}" -B "${ARENA_BUILD}" \
        "${PLUGINS_CMAKE_FLAGS[@]}"
    cmake --build "${ARENA_BUILD}" -j "$(nproc)"

    # All three projects' install targets already emit the OFX bundle layout
    # (<Name>.ofx.bundle/Contents/{Linux-x86-64,Resources,Info.plist}), which
    # is exactly what OFX_PLUGIN_PATH expects -- no hand-assembly needed.
    # openfx-misc's CMakeLists.txt installs two bundles (Misc.ofx.bundle and
    # CImg.ofx.bundle) into the same prefix as IO.ofx.bundle; the rm -rf
    # happens once, before any --install, so a run interrupted partway never
    # leaves PLUGINS_TARGET in a mixed old/new state.
    rm -rf "${PLUGINS_TARGET}"
    mkdir -p "${PLUGINS_TARGET}"
    cmake --install "${IO_BUILD}" --prefix "${PLUGINS_TARGET}" > /dev/null
    cmake --install "${MISC_BUILD}" --prefix "${PLUGINS_TARGET}" > /dev/null
    cmake --install "${ARENA_BUILD}" --prefix "${PLUGINS_TARGET}" > /dev/null

    for ofx in "${IO_OFX}" "${MISC_OFX}" "${CIMG_OFX}" "${ARENA_OFX}"; do
        if [ ! -f "${ofx}" ]; then
            echo "[Plugins] ERROR: build produced no ${ofx}" >&2
            exit 1
        fi
    done

    # Stage Arena.ofx's private libraries. `readelf -d` shows
    # RUNPATH=$ORIGIN/../../Libraries, and $ORIGIN is
    # Arena.ofx.bundle/Contents/Linux-x86-64 -- two levels up from there is
    # the bundle root, so the target is Arena.ofx.bundle/Libraries, *not*
    # Contents/Libraries (verified with LD_DEBUG=libs; the search path glibc
    # actually tries is .../Arena.ofx.bundle/Contents/Linux-x86-64/../../Libraries,
    # which collapses to .../Arena.ofx.bundle/Libraries). Only Magick++/
    # MagickWand/MagickCore, lcms2 and libzip need staging -- the same reason
    # IO.ofx's SeExpr is linked statically: this makes the bundle
    # self-contained with no LD_LIBRARY_PATH needed anywhere. Everything else
    # Arena.ofx links against (fontconfig, freetype, pango, cairo, glib,
    # libxml2, OpenGL) is already resolvable through the image's own library
    # set.
    ARENA_LIBRARIES="${PLUGINS_TARGET}/Arena.ofx.bundle/Libraries"
    mkdir -p "${ARENA_LIBRARIES}"
    cp -P "${DEPS_PREFIX}"/lib/libMagickCore-7.Q32HDRI.so.* "${ARENA_LIBRARIES}/"
    cp -P "${DEPS_PREFIX}"/lib/libMagickWand-7.Q32HDRI.so.* "${ARENA_LIBRARIES}/"
    cp -P "${DEPS_PREFIX}"/lib/libMagick++-7.Q32HDRI.so.* "${ARENA_LIBRARIES}/"
    cp -P "${DEPS_PREFIX}"/lib/liblcms2.so.2* "${ARENA_LIBRARIES}/"
    cp -P "${DEPS_PREFIX}"/lib/libzip.so.5* "${ARENA_LIBRARIES}/"

    # Fail loudly here rather than let BaseTest fail with the far less
    # informative "Couldn't find a plugin attached to the ID ...". These are
    # exactly the three IDs Tests/BaseTest.cpp asserts.
    #
    # Deliberately NOT `strings ... | grep -q`: this script runs under
    # `set -o pipefail`, and `grep -q` exits the moment it matches, which
    # kills the writer upstream of it with SIGPIPE (exit 141). pipefail then
    # reports the whole pipeline as failed *because* the id was found -- a
    # false negative that reads exactly like a real build failure. Dumping
    # the symbols to a file once and grepping the file keeps `grep -q` out
    # of a pipeline entirely.
    IO_SYMBOLS="${IO_BUILD}/io-symbols.txt"
    strings "${IO_OFX}" > "${IO_SYMBOLS}"
    for id in fr.inria.openfx.OIIOText net.sf.openfx.SeNoise; do
        if ! grep -Fxq -- "${id}" "${IO_SYMBOLS}"; then
            echo "[Plugins] ERROR: built bundle does not export ${id}" >&2
            exit 1
        fi
    done

    # Same check for openfx-arena, for the two Magick-backed IDs. (The pango
    # Text ID, net.fxarena.openfx.Text, is asserted further down instead --
    # see the comment by ARENA_PROBE_OUT.)
    ARENA_SYMBOLS="${ARENA_BUILD}/arena-symbols.txt"
    strings "${ARENA_OFX}" > "${ARENA_SYMBOLS}"
    for id in net.fxarena.openfx.MagickText net.fxarena.openfx.Charcoal; do
        if ! grep -Fxq -- "${id}" "${ARENA_SYMBOLS}"; then
            echo "[Plugins] ERROR: built bundle does not export ${id}" >&2
            exit 1
        fi
    done

    echo "${PLUGINS_WANT}" > "${PLUGINS_STAMP}"
    echo "[Plugins] done -> ${PLUGINS_TARGET}"
fi

# ---------------------------------------------------------------------------
# rawspeed (built from source, linked statically into Natron's Engine)
# ---------------------------------------------------------------------------
#
# Static, so neither the AppImage nor the ctest job (which only downloads the
# build tree) needs a librawspeed.so. Its own dependencies are shared
# libraries the image already has and Natron's bundle already collects through
# its ldd walk: pugixml (cameras.xml), libjpeg (lossy DNG) and zlib (deflate
# DNG). They are named by path, the /usr/local copies, because the image also
# carries an older libjpeg (62) at /usr/lib64 whose header must never be paired
# with the other's library; the generated package config hands Natron's link
# exactly the libraries rawspeed was compiled against.
#
# Flags:
#   BINARY_PACKAGE_BUILD=ON    -- -mtune=generic instead of -march=native: the
#                                 install is cached and reused on other machines.
#   WITH_OPENMP=OFF            -- Natron parallelises across tiles and nodes
#                                 itself, and an OpenMP runtime would be one
#                                 more library to bundle for no gain.
#   RAWSPEED_ENABLE_WERROR=OFF -- a new compiler warning in a pinned upstream
#                                 must not fail this build.
#   BUILD_TESTING/TOOLS/BENCHMARKING/FUZZERS/DOCS=OFF, USE_XMLLINT=OFF -- only
#                                 the library and cameras.xml are needed.
#
# The finished install is assembled beside its final directory and renamed
# into place, so an interrupted run never leaves a partial install that a
# later run (or CMake) takes for a complete one.
RAWSPEED_LIB="${RAWSPEED_PREFIX}/lib/librawspeed.a"
RAWSPEED_CAMERAS_XML="${RAWSPEED_PREFIX}/share/rawspeed/cameras.xml"
RAWSPEED_CONFIG="${RAWSPEED_PREFIX}/lib/cmake/rawspeed/rawspeedConfig.cmake"

echo "[darktable] raw nodes are ported from ${DARKTABLE_REPO} at ${DARKTABLE_REF}"
echo "[darktable] master-only modules are ported from ${DARKTABLE_REPO} at ${DARKTABLE_MASTER_REF}"
if [ -f "${RAWSPEED_STAMP}" ] && [ "$(cat "${RAWSPEED_STAMP}")" = "${RAWSPEED_WANT}" ] \
    && [ -f "${RAWSPEED_LIB}" ] && [ -f "${RAWSPEED_CAMERAS_XML}" ] && [ -f "${RAWSPEED_CONFIG}" ]; then
    echo "[rawspeed] already built at the pinned ref -- skipping."
    echo "[rawspeed]   ${RAWSPEED_WANT}"
else
    echo "[rawspeed] building rawspeed from source..."
    echo "[rawspeed]   ${RAWSPEED_WANT}"

    for dep in "${RAWSPEED_DEP_PUGIXML}" "${RAWSPEED_DEP_JPEG}" "${RAWSPEED_DEP_ZLIB}" \
        "${RAWSPEED_DEP_INCLUDE_DIR}/pugixml.hpp" "${RAWSPEED_DEP_INCLUDE_DIR}/jpeglib.h" "${RAWSPEED_DEP_INCLUDE_DIR}/zlib.h"; do
        if [ ! -f "${dep}" ]; then
            echo "[rawspeed] ERROR: ${dep} is missing from this image; rawspeed needs it." >&2
            exit 1
        fi
    done

    mkdir -p "${PLUGINS_SRC_DIR}"
    RAWSPEED_SRC="${PLUGINS_SRC_DIR}/rawspeed"
    # A sibling of the source tree, not inside it: rawspeed sets
    # CMAKE_DISABLE_SOURCE_CHANGES.
    RAWSPEED_BUILD="${PLUGINS_SRC_DIR}/rawspeed-build"
    RAWSPEED_STAGE="${RAWSPEED_PREFIX}.partial"
    fetch_pin rawspeed "${RAWSPEED_SRC}"

    rm -rf "${RAWSPEED_BUILD}"
    cmake -S "${RAWSPEED_SRC}" -B "${RAWSPEED_BUILD}" "${RAWSPEED_CMAKE_FLAGS[@]}" \
        > /dev/null
    cmake --build "${RAWSPEED_BUILD}" --target rawspeed -j "$(nproc)"

    rm -rf "${RAWSPEED_STAGE}"
    # With the options above, cameras.xml (and its stylesheet) is all rawspeed
    # installs.
    cmake --install "${RAWSPEED_BUILD}" --prefix "${RAWSPEED_STAGE}" > /dev/null

    mkdir -p "${RAWSPEED_STAGE}/lib/cmake/rawspeed" "${RAWSPEED_STAGE}/include/rawspeed"
    mapfile -t built_libs < <(find "${RAWSPEED_BUILD}" -name librawspeed.a -type f)
    if [ "${#built_libs[@]}" -ne 1 ]; then
        echo "[rawspeed] ERROR: expected exactly one librawspeed.a under ${RAWSPEED_BUILD}, found ${#built_libs[@]}" >&2
        exit 1
    fi
    cp "${built_libs[0]}" "${RAWSPEED_STAGE}/lib/librawspeed.a"
    # The include roots rawspeed's own target exports -- src/librawspeed
    # (headers named "adt/...", "decoders/..."), src/external and the
    # generated rawspeedconfig.h -- merged into one directory.
    (cd "${RAWSPEED_SRC}/src/librawspeed" && find . -name '*.h' -exec cp --parents {} "${RAWSPEED_STAGE}/include/rawspeed/" \;)
    cp "${RAWSPEED_SRC}"/src/external/*.h "${RAWSPEED_STAGE}/include/rawspeed/"
    cp "${RAWSPEED_BUILD}/src/rawspeedconfig.h" "${RAWSPEED_STAGE}/include/rawspeed/"
    if [ ! -f "${RAWSPEED_STAGE}/share/rawspeed/cameras.xml" ]; then
        echo "[rawspeed] ERROR: the install produced no share/rawspeed/cameras.xml" >&2
        exit 1
    fi

    rawspeed_config_cmake > "${RAWSPEED_STAGE}/lib/cmake/rawspeed/rawspeedConfig.cmake"

    echo "${RAWSPEED_WANT}" > "${RAWSPEED_STAGE}/.natron-rawspeed-pin"
    rm -rf "${RAWSPEED_PREFIX}"
    mv "${RAWSPEED_STAGE}" "${RAWSPEED_PREFIX}"
    echo "[rawspeed] done -> ${RAWSPEED_PREFIX}"
fi

# ---------------------------------------------------------------------------
# lensfun (built from source, linked statically into Natron's Engine)
# ---------------------------------------------------------------------------
#
# Static for the same reason as rawspeed. Its one dependency, glib-2.0, is the
# image's system library, which Qt already links and the bundle's excludelist
# leaves to the host. The headers are installed under include/lensfun and that
# directory is the include root, so `#include <lensfun.h>` can never pick up the
# image's older /usr/local/include/lensfun/lensfun.h.
#
# Flags:
#   BUILD_STATIC=ON                  -- liblensfun.a, compiled with
#                                       CONF_LENSFUN_STATIC, which consumers
#                                       must define too.
#   CMAKE_POSITION_INDEPENDENT_CODE  -- linkable into any Natron target.
#   BUILD_TESTS/LENSTOOL/DOC=OFF,
#   INSTALL_PYTHON_MODULE/HELPER_SCRIPTS=OFF -- only the library, its header
#                                       and the database are needed.
#   CMAKE_INSTALL_LIBDIR=lib         -- not lib64, so the config below can name
#                                       one fixed path.
#
# The database lands in share/lensfun/version_2; Engine/CMakeLists.txt copies
# it to Resources/lensfun beside every executable.
LENSFUN_LIB="${LENSFUN_PREFIX}/lib/liblensfun.a"
LENSFUN_HEADER="${LENSFUN_PREFIX}/include/lensfun/lensfun.h"
LENSFUN_DB_DIR="${LENSFUN_PREFIX}/share/lensfun/version_2"
LENSFUN_CONFIG="${LENSFUN_PREFIX}/lib/cmake/lensfun/lensfunConfig.cmake"

if [ -f "${LENSFUN_STAMP}" ] && [ "$(cat "${LENSFUN_STAMP}")" = "${LENSFUN_WANT}" ] \
    && [ -f "${LENSFUN_LIB}" ] && [ -f "${LENSFUN_HEADER}" ] && [ -d "${LENSFUN_DB_DIR}" ] && [ -f "${LENSFUN_CONFIG}" ]; then
    echo "[lensfun] already built at the pinned ref -- skipping."
    echo "[lensfun]   ${LENSFUN_WANT}"
else
    echo "[lensfun] building lensfun from source..."
    echo "[lensfun]   ${LENSFUN_WANT}"

    if [ ! -f "${LENSFUN_DEP_GLIB}" ] || ! pkg-config --exists glib-2.0; then
        echo "[lensfun] ERROR: glib-2.0 (${LENSFUN_DEP_GLIB} and its pkg-config file) is missing from this image; lensfun needs it." >&2
        exit 1
    fi

    mkdir -p "${PLUGINS_SRC_DIR}"
    LENSFUN_SRC="${PLUGINS_SRC_DIR}/lensfun"
    LENSFUN_BUILD="${PLUGINS_SRC_DIR}/lensfun-build"
    LENSFUN_STAGE="${LENSFUN_PREFIX}.partial"
    fetch_pin lensfun "${LENSFUN_SRC}"

    rm -rf "${LENSFUN_BUILD}"
    cmake -S "${LENSFUN_SRC}" -B "${LENSFUN_BUILD}" "${LENSFUN_CMAKE_FLAGS[@]}" \
        > /dev/null
    cmake --build "${LENSFUN_BUILD}" --target lensfun -j "$(nproc)"

    rm -rf "${LENSFUN_STAGE}"
    cmake --install "${LENSFUN_BUILD}" --prefix "${LENSFUN_STAGE}" > /dev/null
    for installed in lib/liblensfun.a include/lensfun/lensfun.h share/lensfun/version_2/timestamp.txt; do
        if [ ! -f "${LENSFUN_STAGE}/${installed}" ]; then
            echo "[lensfun] ERROR: the install produced no ${installed}" >&2
            exit 1
        fi
    done
    if ! compgen -G "${LENSFUN_STAGE}/share/lensfun/version_2/*.xml" > /dev/null; then
        echo "[lensfun] ERROR: the install produced no database XML under share/lensfun/version_2" >&2
        exit 1
    fi
    mkdir -p "${LENSFUN_STAGE}/lib/cmake/lensfun"

    lensfun_config_cmake > "${LENSFUN_STAGE}/lib/cmake/lensfun/lensfunConfig.cmake"

    echo "${LENSFUN_WANT}" > "${LENSFUN_STAGE}/.natron-lensfun-pin"
    rm -rf "${LENSFUN_PREFIX}"
    mv "${LENSFUN_STAGE}" "${LENSFUN_PREFIX}"
    echo "[lensfun] done -> ${LENSFUN_PREFIX}"
fi

# ---------------------------------------------------------------------------
# exiv2 (built from source, linked statically into Natron's Engine)
# ---------------------------------------------------------------------------
#
# Static for the same reason as rawspeed. Its dependencies, expat (XMP) and
# zlib (PNG), are shared libraries the image has and Natron already links.
#
# Flags:
#   BUILD_SHARED_LIBS=OFF            -- libexiv2.a plus the bundled XMP SDK
#                                       static library it needs.
#   EXIV2_ENABLE_BMFF=ON             -- HEIF/AVIF/CR3 containers.
#   EXIV2_ENABLE_XMP=ON,
#   EXIV2_ENABLE_EXTERNAL_XMP=OFF    -- the bundled xmpsdk, not Adobe's.
#   EXIV2_ENABLE_INIH/BROTLI/NLS/
#   WEBREADY/CURL/SSH=OFF            -- no optional libraries the image may lack,
#                                       and nothing that reaches the network.
#   EXIV2_BUILD_EXIV2_COMMAND/SAMPLES/
#   UNIT_TESTS/DOC=OFF               -- only the library is needed.
#   CMAKE_INSTALL_LIBDIR=lib         -- not lib64, so the install layout is fixed.
EXIV2_LIB="${EXIV2_PREFIX}/lib/libexiv2.a"
EXIV2_CONFIG="${EXIV2_PREFIX}/lib/cmake/exiv2/exiv2Config.cmake"

if [ -f "${EXIV2_STAMP}" ] && [ "$(cat "${EXIV2_STAMP}")" = "${EXIV2_WANT}" ] \
    && [ -f "${EXIV2_LIB}" ] && [ -f "${EXIV2_CONFIG}" ]; then
    echo "[exiv2] already built at the pinned ref -- skipping."
    echo "[exiv2]   ${EXIV2_WANT}"
else
    echo "[exiv2] building exiv2 from source..."
    echo "[exiv2]   ${EXIV2_WANT}"

    EXIV2_SRC="${PLUGINS_SRC_DIR}/exiv2"
    EXIV2_BUILD="${PLUGINS_SRC_DIR}/exiv2-build"
    EXIV2_STAGE="${EXIV2_PREFIX}.partial"
    mkdir -p "${PLUGINS_SRC_DIR}"
    fetch_pin exiv2 "${EXIV2_SRC}"

    rm -rf "${EXIV2_BUILD}"
    cmake -S "${EXIV2_SRC}" -B "${EXIV2_BUILD}" "${EXIV2_CMAKE_FLAGS[@]}" > /dev/null
    cmake --build "${EXIV2_BUILD}" -j "$(nproc)"

    rm -rf "${EXIV2_STAGE}"
    cmake --install "${EXIV2_BUILD}" --prefix "${EXIV2_STAGE}" > /dev/null
    for installed in lib/libexiv2.a lib/cmake/exiv2/exiv2Config.cmake include/exiv2/exiv2.hpp; do
        if [ ! -f "${EXIV2_STAGE}/${installed}" ]; then
            echo "[exiv2] ERROR: the install produced no ${installed}" >&2
            exit 1
        fi
    done

    echo "${EXIV2_WANT}" > "${EXIV2_STAGE}/.natron-exiv2-pin"
    rm -rf "${EXIV2_PREFIX}"
    mv "${EXIV2_STAGE}" "${EXIV2_PREFIX}"
    echo "[exiv2] done -> ${EXIV2_PREFIX}"
fi

# ---------------------------------------------------------------------------
# glslang (built from source, linked statically)
# ---------------------------------------------------------------------------
#
# Flags:
#   ENABLE_OPT=OFF                   -- no SPIRV-Tools: the driver optimizes, and
#                                       it would add roughly 10 MB.
#   ENABLE_HLSL=OFF, ENABLE_GLSLANG_BINARIES=OFF, GLSLANG_TESTS=OFF,
#   BUILD_EXTERNAL=OFF               -- only the libraries are needed.
#   GLSLANG_ENABLE_INSTALL=ON        -- installs the glslang::* targets that
#                                       ncnn and Natron import.
#   CMAKE_INSTALL_LIBDIR=lib         -- not lib64, so the paths below are fixed.
GLSLANG_LIB="${GLSLANG_PREFIX}/lib/libglslang.a"
GLSLANG_CONFIG="${GLSLANG_PREFIX}/lib/cmake/glslang/glslang-config.cmake"
GLSLANG_LICENSE="${GLSLANG_PREFIX}/LICENSE.txt"

if [ -f "${GLSLANG_STAMP}" ] && [ "$(cat "${GLSLANG_STAMP}")" = "${GLSLANG_WANT}" ] \
    && [ -f "${GLSLANG_LIB}" ] && [ -f "${GLSLANG_CONFIG}" ] && [ -f "${GLSLANG_LICENSE}" ]; then
    echo "[glslang] already built at the pinned version -- skipping."
    echo "[glslang]   ${GLSLANG_WANT}"
else
    echo "[glslang] building glslang from source..."
    echo "[glslang]   ${GLSLANG_WANT}"

    mkdir -p "${PLUGINS_SRC_DIR}"
    GLSLANG_SRC="${PLUGINS_SRC_DIR}/glslang"
    GLSLANG_BUILD="${PLUGINS_SRC_DIR}/glslang-build"
    GLSLANG_STAGE="${GLSLANG_PREFIX}.partial"
    fetch_pin glslang "${GLSLANG_SRC}" --extract

    rm -rf "${GLSLANG_BUILD}"
    cmake -S "${GLSLANG_SRC}" -B "${GLSLANG_BUILD}" "${GLSLANG_CMAKE_FLAGS[@]}" \
        > /dev/null
    cmake --build "${GLSLANG_BUILD}" -j "$(nproc)"

    rm -rf "${GLSLANG_STAGE}"
    cmake --install "${GLSLANG_BUILD}" --prefix "${GLSLANG_STAGE}" > /dev/null
    cp "${GLSLANG_SRC}/LICENSE.txt" "${GLSLANG_STAGE}/LICENSE.txt"
    for installed in lib/libglslang.a lib/libglslang-default-resource-limits.a lib/cmake/glslang/glslang-config.cmake include/glslang/Public/ShaderLang.h LICENSE.txt; do
        if [ ! -f "${GLSLANG_STAGE}/${installed}" ]; then
            echo "[glslang] ERROR: the install produced no ${installed}" >&2
            exit 1
        fi
    done

    echo "${GLSLANG_WANT}" > "${GLSLANG_STAGE}/.natron-glslang-pin"
    rm -rf "${GLSLANG_PREFIX}"
    mv "${GLSLANG_STAGE}" "${GLSLANG_PREFIX}"
    echo "[glslang] done -> ${GLSLANG_PREFIX}"
fi

# ---------------------------------------------------------------------------
# ncnn (built from source, linked statically)
# ---------------------------------------------------------------------------
#
# Flags:
#   NCNN_VULKAN=ON, NCNN_SIMPLEVK=ON -- the Vulkan backend, loading the Vulkan
#                                       loader at run time instead of linking it.
#   NCNN_SHARED_LIB=OFF              -- libncnn.a; CMAKE_POSITION_INDEPENDENT_CODE
#                                       makes it linkable into any Natron target.
#   NCNN_BUILD_TOOLS/EXAMPLES/BENCHMARK/TESTS=OFF -- only the library is needed.
#   CMAKE_INSTALL_LIBDIR=lib         -- not lib64, so the paths below are fixed.
#
# ncnn installs no licence file, so LICENSE.txt is copied beside the install.
NCNN_LIB="${NCNN_PREFIX}/lib/libncnn.a"
NCNN_CONFIG="${NCNN_PREFIX}/lib/cmake/ncnn/ncnnConfig.cmake"
NCNN_LICENSE="${NCNN_PREFIX}/LICENSE.txt"

if [ -f "${NCNN_STAMP}" ] && [ "$(cat "${NCNN_STAMP}")" = "${NCNN_WANT}" ] \
    && [ -f "${NCNN_LIB}" ] && [ -f "${NCNN_CONFIG}" ] && [ -f "${NCNN_LICENSE}" ]; then
    echo "[ncnn] already built at the pinned ref -- skipping."
    echo "[ncnn]   ${NCNN_WANT}"
else
    echo "[ncnn] building ncnn from source..."
    echo "[ncnn]   ${NCNN_WANT}"

    mkdir -p "${PLUGINS_SRC_DIR}"
    NCNN_SRC="${PLUGINS_SRC_DIR}/ncnn"
    NCNN_BUILD="${PLUGINS_SRC_DIR}/ncnn-build"
    NCNN_STAGE="${NCNN_PREFIX}.partial"
    # The pin fetches no submodules: with ncnn's bundled glslang fork present, its
    # source-root include path would find the fork's headers before the installed
    # glslang's.
    fetch_pin ncnn "${NCNN_SRC}"

    rm -rf "${NCNN_BUILD}"
    cmake -S "${NCNN_SRC}" -B "${NCNN_BUILD}" "${NCNN_CMAKE_FLAGS[@]}" \
        -Dglslang_DIR="${GLSLANG_PREFIX}/lib/cmake/glslang" \
        > /dev/null
    cmake --build "${NCNN_BUILD}" -j "$(nproc)"

    rm -rf "${NCNN_STAGE}"
    cmake --install "${NCNN_BUILD}" --prefix "${NCNN_STAGE}" > /dev/null
    cp "${NCNN_SRC}/LICENSE.txt" "${NCNN_STAGE}/LICENSE.txt"
    for installed in lib/libncnn.a lib/cmake/ncnn/ncnnConfig.cmake include/ncnn/net.h LICENSE.txt; do
        if [ ! -f "${NCNN_STAGE}/${installed}" ]; then
            echo "[ncnn] ERROR: the install produced no ${installed}" >&2
            exit 1
        fi
    done

    echo "${NCNN_WANT}" > "${NCNN_STAGE}/.natron-ncnn-pin"
    rm -rf "${NCNN_PREFIX}"
    mv "${NCNN_STAGE}" "${NCNN_PREFIX}"
    echo "[ncnn] done -> ${NCNN_PREFIX}"
fi

# ---------------------------------------------------------------------------
# OpenVINO (built from source, shared, against the image's oneTBB)
# ---------------------------------------------------------------------------
#
# Flags:
#   ENABLE_INTEL_CPU=ON, ENABLE_INTEL_GPU/NPU=OFF, ENABLE_TEMPLATE/PROXY=OFF,
#   ENABLE_AUTO/HETERO/MULTI/AUTO_BATCH=OFF
#                                    -- the CPU plugin is the only device;
#                                       ncnn's Vulkan backend owns the GPU.
#   ENABLE_OV_ONNX_FRONTEND=ON, ENABLE_OV_IR_FRONTEND=ON, every other
#   ENABLE_OV_*_FRONTEND=OFF         -- models are read as .onnx; IR is small
#                                       and keeps compiled-model caching open.
#   THREADING=TBB, ENABLE_SYSTEM_TBB=ON, TBB_DIR=<image oneTBB>
#                                    -- one libtbb.so.12 in the process. When
#                                       TBB_DIR does not resolve, OpenVINO's
#                                       CMake silently downloads its own TBB, so
#                                       the install is checked for that below.
#   ENABLE_TBBBIND_2_5=OFF           -- also a prebuilt download; oneTBB loads
#                                       its own tbbbind when it is present.
#   ENABLE_PLUGINS_XML=OFF           -- the plugin list is compiled in, and the
#                                       core finds the plugin beside itself.
#   ENABLE_PYTHON/JS/SAMPLES/TESTS=OFF -- only the C++ runtime is needed.
#   ENABLE_CLANG_FORMAT/NCC_STYLE=OFF, CMAKE_COMPILE_WARNING_AS_ERROR=OFF
#                                    -- upstream's style checks and -Werror
#                                       target its own CI, not this toolchain.
OPENVINO_LIBDIR="${OPENVINO_PREFIX}/runtime/lib/intel64"
OPENVINO_LIB="${OPENVINO_LIBDIR}/libopenvino.so"
OPENVINO_CONFIG="${OPENVINO_PREFIX}/runtime/cmake/OpenVINOConfig.cmake"
OPENVINO_LICENSE="${OPENVINO_PREFIX}/LICENSE"

if [ -f "${OPENVINO_STAMP}" ] && [ "$(cat "${OPENVINO_STAMP}")" = "${OPENVINO_WANT}" ] \
    && [ -f "${OPENVINO_LIB}" ] && [ -f "${OPENVINO_CONFIG}" ] && [ -f "${OPENVINO_LICENSE}" ]; then
    echo "[openvino] already built at the pinned ref -- skipping."
    echo "[openvino]   ${OPENVINO_WANT}"
else
    echo "[openvino] building OpenVINO from source..."
    echo "[openvino]   ${OPENVINO_WANT}"

    OPENVINO_TBB_DIR=""
    for candidate in /usr/local/lib64/cmake/TBB /usr/local/lib/cmake/TBB; do
        if [ -f "${candidate}/TBBConfig.cmake" ]; then
            OPENVINO_TBB_DIR="${candidate}"
            break
        fi
    done
    if [ -z "${OPENVINO_TBB_DIR}" ]; then
        echo "[openvino] ERROR: no oneTBB CMake package under /usr/local/lib{64,}/cmake/TBB" >&2
        exit 1
    fi
    OPENVINO_TBB_FOUND="$(sed -n 's/^set(PACKAGE_VERSION "\([^"]*\)").*/\1/p' "${OPENVINO_TBB_DIR}/TBBConfigVersion.cmake" 2>/dev/null)"
    if [ "${OPENVINO_TBB_FOUND}" != "${OPENVINO_TBB_VERSION}" ]; then
        echo "[openvino] ERROR: the image has oneTBB ${OPENVINO_TBB_FOUND:-<unknown>} at ${OPENVINO_TBB_DIR}," >&2
        echo "[openvino]   but OPENVINO_TBB_VERSION pins ${OPENVINO_TBB_VERSION}." >&2
        exit 1
    fi
    OPENVINO_TBB_LIBDIR="${OPENVINO_TBB_DIR%/cmake/TBB}"

    mkdir -p "${PLUGINS_SRC_DIR}"
    OPENVINO_SRC="${PLUGINS_SRC_DIR}/openvino"
    OPENVINO_BUILD="${PLUGINS_SRC_DIR}/openvino-build"
    OPENVINO_STAGE="${OPENVINO_PREFIX}.partial"
    fetch_pin openvino "${OPENVINO_SRC}"

    rm -rf "${OPENVINO_BUILD}"
    cmake -S "${OPENVINO_SRC}" -B "${OPENVINO_BUILD}" "${OPENVINO_CMAKE_FLAGS[@]}" \
        -DTBB_DIR="${OPENVINO_TBB_DIR}" \
        > /dev/null
    cmake --build "${OPENVINO_BUILD}" -j "$(nproc)"

    rm -rf "${OPENVINO_STAGE}"
    cmake --install "${OPENVINO_BUILD}" --prefix "${OPENVINO_STAGE}" > /dev/null
    cp "${OPENVINO_SRC}/LICENSE" "${OPENVINO_STAGE}/LICENSE"
    mkdir -p "${OPENVINO_STAGE}/licenses"
    cp "${OPENVINO_SRC}"/licensing/*.txt "${OPENVINO_STAGE}/licenses/"
    # With library versioning on, a frontend that is not linkable (IR) installs only as
    # libopenvino_ir_frontend.so.<soversion>; the bare .so name exists for linkable targets only.
    for installed in runtime/lib/intel64/libopenvino.so \
                     runtime/lib/intel64/libopenvino_intel_cpu_plugin.so \
                     runtime/lib/intel64/libopenvino_onnx_frontend.so \
                     'runtime/lib/intel64/libopenvino_ir_frontend.so*' \
                     runtime/cmake/OpenVINOConfig.cmake \
                     runtime/include/openvino/openvino.hpp \
                     LICENSE licenses/third-party-programs.txt; do
        if ! compgen -G "${OPENVINO_STAGE}/${installed}" > /dev/null; then
            echo "[openvino] ERROR: the install produced no ${installed}" >&2
            ls -la "${OPENVINO_STAGE}/runtime/lib/intel64" >&2 || true
            exit 1
        fi
    done
    if [ -n "$(find "${OPENVINO_STAGE}" -name 'libtbb*' -print -quit)" ]; then
        echo "[openvino] ERROR: the install carries its own TBB; it must use ${OPENVINO_TBB_DIR}" >&2
        exit 1
    fi
    OPENVINO_TBB_RESOLVED="$(ldd "${OPENVINO_STAGE}/runtime/lib/intel64/libopenvino.so" | awk '$1 == "libtbb.so.12" { print $3 }')"
    if [ -z "${OPENVINO_TBB_RESOLVED}" ] || [ ! -f "${OPENVINO_TBB_RESOLVED}" ] \
        || [ "$(realpath "$(dirname "${OPENVINO_TBB_RESOLVED}")")" != "$(realpath "${OPENVINO_TBB_LIBDIR}")" ]; then
        echo "[openvino] ERROR: libopenvino.so resolves libtbb.so.12 to '${OPENVINO_TBB_RESOLVED:-not found}', not ${OPENVINO_TBB_LIBDIR}" >&2
        exit 1
    fi

    echo "${OPENVINO_WANT}" > "${OPENVINO_STAGE}/.natron-openvino-pin"
    rm -rf "${OPENVINO_PREFIX}"
    mv "${OPENVINO_STAGE}" "${OPENVINO_PREFIX}"
    # The build tree and submodule checkouts run to several GB on a runner
    # whose disk is already tight, and nothing reads them after the install.
    rm -rf "${OPENVINO_BUILD}" "${OPENVINO_SRC}"
    echo "[openvino] done -> ${OPENVINO_PREFIX}"
fi

# ---------------------------------------------------------------------------
# verify_plugin_loads: dlopen() each built bundle for real and confirm it
# exports a working OfxGetNumberOfPlugins/OfxGetPlugin pair. This catches
# what the strings/symbol check above cannot: a bundle whose identifiers are
# present in the binary but that fails to dlopen (missing SONAME, unresolved
# symbol, etc).
# ---------------------------------------------------------------------------
VERIFY_LOADER_SRC="${REPO_ROOT}/tools/ci/verify_plugin_loads.cpp"
VERIFY_LOADER_BIN="${PLUGINS_SRC_DIR}/verify_plugin_loads"
HOSTSUPPORT_SRC_DIR="${REPO_ROOT}/libs/OpenFX/HostSupport/src"
HOSTSUPPORT_INC_DIR="${REPO_ROOT}/libs/OpenFX/HostSupport/include"
OFX_INC_DIR="${REPO_ROOT}/libs/OpenFX/include"
OFX_EXT_DIR="${REPO_ROOT}/libs/OpenFX_extensions"

mkdir -p "${PLUGINS_SRC_DIR}"

# The -D list mirrors HostSupport/CMakeLists.txt's add_library(HostSupport
# ...) PUBLIC compile definitions -- keep the two in sync if that target's
# definitions change.
if [ ! -x "${VERIFY_LOADER_BIN}" ] || [ "${VERIFY_LOADER_SRC}" -nt "${VERIFY_LOADER_BIN}" ]; then
    echo "[verify_plugin_loads] building probe..."
    g++ -std=c++20 -O2 \
        -I "${HOSTSUPPORT_INC_DIR}" -I "${OFX_INC_DIR}" -I "${OFX_EXT_DIR}" \
        -DOFX_EXTENSIONS_NUKE -DOFX_EXTENSIONS_TUTTLE -DOFX_EXTENSIONS_VEGAS \
        -DOFX_SUPPORTS_PARAMETRIC -DOFX_EXTENSIONS_NATRON -DOFX_EXTENSIONS_RESOLVE \
        -DOFX_SUPPORTS_OPENGLRENDER -DOFX_SUPPORTS_MULTITHREAD -DOFX_SUPPORTS_DIALOG \
        -DOFX_SUPPORTS_METADATA \
        "${VERIFY_LOADER_SRC}" \
        "${HOSTSUPPORT_SRC_DIR}"/ofxh*.cpp \
        "${OFX_EXT_DIR}/ofxhParametricParam.cpp" \
        -lexpat -ldl \
        -o "${VERIFY_LOADER_BIN}"
fi

# Misc.ofx, CImg.ofx and Arena.ofx are all self-contained (see the
# "openfx-misc is built the same way" note above, and the library-staging
# comment in the openfx-arena build step), so a failed dlopen() here is
# always a real regression -- fail loudly.
for ofx in "${MISC_OFX}" "${CIMG_OFX}" "${ARENA_OFX}"; do
    echo "[verify_plugin_loads] probing ${ofx##*/}..."
    "${VERIFY_LOADER_BIN}" "${ofx}"
done

# net.fxarena.openfx.Text, the pango Text that only this plugin owns (the
# ImageMagick one is MagickText), is asserted from the probe's own output
# rather than via `strings`: at -Ofast, GCC can fold the tail of a short
# std::string constant into a `movabs` immediate, so the full identifier need
# not exist as one contiguous run in the file, while the probe reports exactly
# what a real host sees. Same anti-pipefail discipline as the `strings`
# checks: capture to a file first, `grep -Fq` the file, never `| grep -q`
# directly.
ARENA_PROBE_OUT="${PLUGINS_SRC_DIR}/arena-probe-out.txt"
"${VERIFY_LOADER_BIN}" "${ARENA_OFX}" > "${ARENA_PROBE_OUT}"
if ! grep -Fq -- "net.fxarena.openfx.Text " "${ARENA_PROBE_OUT}"; then
    echo "[verify_plugin_loads] ERROR: ${ARENA_OFX##*/} does not report plugin net.fxarena.openfx.Text" >&2
    exit 1
fi

# IO.ofx is not: `readelf -d` shows RUNPATH=$ORIGIN/../../Libraries, but
# neither this script nor openfx-io's own install target populates
# Contents/Libraries/ with libOpenColorIO/libOpenImageIO/libOpenEXR/etc, so
# a bare dlopen() only succeeds if the container's dynamic linker already
# resolves those SONAMEs some other way (e.g. ldconfig having indexed
# /usr/local/lib). That is true or false depending on the container, not on
# this script, so treat the result as informational rather than gating on
# it here.
echo "[verify_plugin_loads] probing ${IO_OFX##*/} (informational -- see comment above)..."
if ! "${VERIFY_LOADER_BIN}" "${IO_OFX}"; then
    echo "[verify_plugin_loads] WARNING: ${IO_OFX##*/} did not dlopen cleanly; not failing the build for it (see comment above)." >&2
fi

echo "== fetch-assets.sh: all assets present =="
