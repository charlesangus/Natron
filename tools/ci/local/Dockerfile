# The Natron build image, used by local builds, PR CI and remote builds alike.
# It is published to GHCR under a tag hashed from this file, the scripts it runs
# and the pinned-download helper and pins in deps/
# (tools/ci/local/dev-image-tag.sh), by .github/workflows/dev-image.yml.
#
# Do not bump the base image tag without checking the package notes below.
#
# Everything the build needs (bar one documented exception below) is already
# present in aswf/ci-vfxall:2027-clang21.1. This file adds the Cycles Hydra
# render delegate, MoonRay and its Hydra render delegate, the Mesa relink,
# the Slang toolchain, ccache's HTTPS storage helper and the mold
# linker, so no build downloads them.
#
# Why ci-vfxall and not ci-baseqt (which this used through M7): ci-baseqt
# ships Qt/PySide and the base libraries but no OpenColorIO, OpenImageIO, or
# OpenFX, which M3's OCIO work and M11's plugin integration test both need.
# ci-vfxall is the same ci-common:7-clang21 base with builds of every ASWF
# package deployed into /usr/local instead of just the Qt/PySide subset. The
# RPM layer is therefore byte-identical between the two images (both are
# FROM ci-common:7-clang21 and neither adds distro packages of its own), and
# every Conan package version is shared, because both read the same "2027"
# package_versions block in aswf-docker's versions.yaml.
#
# OpenUSD comes from this base too (0.26.08 in 2027-clang21.1): shared
# libusd_*.so under /usr/local/lib, Python bindings built against the image's
# Python 3.13 (/usr/local/lib/python3.13/site-packages/pxr), the Alembic
# file-format plug-in (/usr/local/plugin/usd/usdAbc), Storm and HgiGL. Its
# pxrConfig.cmake still names Conan build directories for its dependencies;
# cmake/NatronUsd.cmake redirects them and checks the Python version. Re-check
# all of that when bumping the base tag.
FROM ghcr.io/charlesangus/ci-vfxall:2027-clang21.1@sha256:91594dc821d790d870ceee16bd841761b88f31d32db9e789bb5b5a13b34285c8

# --- Pinned downloads -------------------------------------------------------
# pins-assets.json stays out of the image so a non-image pin change keeps every
# layer cached; that is why each RUN points NATRON_DEPS_PINS at pins-image.json.
ARG NATRON_DEPS_MIRROR_ONLY=
COPY deps/fetch.py deps/pins-image.json /opt/natron-deps/

# --- Cycles: the Hydra render delegate, CPU devices only ------------------
# Built from the project's Cycles fork (charlesangus/cycles natron/deep-5.2:
# upstream v5.2.0 plus the deep EXR commits from Niik-l/cycles) against this
# image's USD,
# OpenImageIO, OpenEXR, TBB, Embree and OpenImageDenoise, and installed into
# USD's plug-in directory as /usr/local/plugin/usd/hdCycles.so, where USD
# finds it with no PXR_PLUGINPATH_NAME and tools/release/stage-bundle.sh
# bundles it with the rest of plugin/usd. First after FROM because it is one
# of the two slowest layers (the CPU kernels) and the least often changed.
# NATRON_CYCLES_OIDN=OFF drops the OpenImageDenoise denoiser and the ~45 MB
# compressed it adds to the AppImage.
# The Cycles commit and the NanoVDB release are the cycles and
# openvdb-nanovdb pins.
ARG NATRON_CYCLES_OIDN=ON
COPY build-cycles.sh /tmp/build-cycles.sh
RUN NATRON_DEPS_FETCH=/opt/natron-deps/fetch.py \
    NATRON_DEPS_PINS=/opt/natron-deps/pins-image.json \
    NATRON_DEPS_MIRROR_ONLY="$NATRON_DEPS_MIRROR_ONLY" \
    NATRON_CYCLES_OIDN="$NATRON_CYCLES_OIDN" \
    bash /tmp/build-cycles.sh && rm -f /tmp/build-cycles.sh

# --- MoonRay: renderer and Hydra render delegate, CPU only ----------------
# Built from Natron's fork of DreamWorks' openmoonray super-repository
# (charlesangus/openmoonray, branch natron/f24-uat-fix1) against this image's
# USD, TBB, Boost, Embree, OpenVDB, OpenImageIO, OpenEXR and OpenImageDenoise,
# and installed relocatably into /opt/moonray: hdMoonray's plug-ins under
# plugin/, the rdl2 scene-object DSOs in rdl2dso/, MoonRay's own libraries in
# lib64/ and the execComp render process in bin/. Natron finds it there at
# start-up (Engine/AppManager.cpp) and tools/release/stage-bundle.sh copies it
# into the bundle as moonray/. The fork is pinned by commit, and that commit
# pins every submodule; the forks carry Natron's changes, so the build applies
# no source patches. ISPC (the upstream-pinned release binary, checksummed)
# is fetched for the build only. The super-repository commit, its submodules
# and ISPC are the openmoonray and ispc pins. Right after Cycles: the other slow layer,
# changed more often than Cycles, so its rebuilds leave the Cycles layer cached.
COPY build-moonray.sh /tmp/build-moonray.sh
RUN NATRON_DEPS_FETCH=/opt/natron-deps/fetch.py \
    NATRON_DEPS_PINS=/opt/natron-deps/pins-image.json \
    NATRON_DEPS_MIRROR_ONLY="$NATRON_DEPS_MIRROR_ONLY" \
    NATRON_MOONRAY_PREFIX=/opt/moonray \
    bash /tmp/build-moonray.sh && rm -f /tmp/build-moonray.sh

# --- CI package list, for drift-checking against ci.yml -------------------
#
# IMPORTANT: this environment has no reachable distro package repository
# (mirrors.rockylinux.org, mirrors.fedoraproject.org, dl.fedoraproject.org,
# and every EPEL mirror probed are all unreachable; only github.com,
# registry-1.docker.io, auth.docker.io, mirror.gcr.io, ghcr.io, and
# quay.io are reachable). `dnf install` therefore CANNOT be run here in any
# form -- not with retries, not against alternate mirrors. This section is
# NOT executable; it exists purely so a future reader diffing this file
# against ci.yml can tell whether the two have drifted.
#
# ci.yml's "Install Linux system packages" step currently installs (union of
# the two branches that carry slightly different lists -- RB-2.6 includes
# wayland-devel, ci-smoke-test-m2p3t1a does not; the aswf base image
# already satisfies both variants, see below):
#
#   dnf install -y cairo-devel epel-release wayland-devel wget unzip \
#                   clang xorg-x11-server-Xvfb
#
# Status of each against this base image (aswf/ci-vfxall:2027-clang21.1).
# Every RPM below comes from the shared ci-common:7-clang21 layer, so these
# statuses carried over unchanged from ci-baseqt:2027.0:
#   cairo-devel              -- already installed as an RPM.
#   epel-release             -- not needed here.
#   wayland-devel            -- already installed as an RPM (only present on
#                                the RB-2.6-style package list; harmless
#                                either way since it's already there). Not
#                                consumed by the build: Natron does not
#                                detect or link against Wayland.
#   wget                     -- already installed as an RPM.
#   unzip                    -- already installed as an RPM.
#   clang                    -- present at /usr/local/bin via Conan, so
#                                `rpm -q clang` would report it missing even
#                                though the binary is on PATH.
#   xorg-x11-server-Xvfb     -- already installed as an RPM.
#
# If ci.yml's package list changes, re-check this table -- most items are
# almost certainly already covered by the base image, but confirm before
# assuming so.

# --- Additions on top of the base image ------------------
# ccache, ninja, and gdb are already present in this base image (ccache and
# ninja via Conan at /usr/local/bin, gdb as an RPM).
#
# ccache's built-in remote storage client speaks plain HTTP only. An https://
# remote_storage URL makes ccache run a helper named ccache-storage-https from
# PATH, so the HTTP(S) storage helper is installed under that name alone.
# Installing it as ccache-storage-http too would replace the built-in client
# for plain-HTTP URLs.
RUN set -eu; \
    unpacked=/tmp/ccache-storage-http; \
    NATRON_DEPS_PINS=/opt/natron-deps/pins-image.json \
    NATRON_DEPS_MIRROR_ONLY="$NATRON_DEPS_MIRROR_ONLY" \
    python3 -I /opt/natron-deps/fetch.py ccache-storage-http "$unpacked" --extract; \
    install -m 0755 "$unpacked/ccache-storage-http" /usr/local/bin/ccache-storage-https; \
    rm -rf "$unpacked"; \
    test ! -e /usr/local/bin/ccache-storage-http; \
    test -x /usr/local/bin/ccache-storage-https

# --- Mesa: bind its drivers to the system LLVM -----------------------------
# Mesa's RPMs were built against the system /usr/lib64/libLLVM.so.21.1, but
# both ld.so.conf and LD_LIBRARY_PATH put /usr/local/lib first, where the
# Conan clang toolchain ships its own libLLVM.so.21.1 under the same soname
# without the AMDGPU target. RADV and radeonsi then fail to load
# (`undefined symbol: LLVMInitializeAMDGPUTargetInfo`), leaving only the
# software rasterisers. Neither the search order nor LD_PRELOAD can fix
# that globally: clang itself links the /usr/local copy, and Qt needs
# /usr/local ahead of /usr/lib64 for FreeType.
#
# A NEEDED entry containing a slash is opened by that exact path, bypassing
# every search path, so rewriting it in each Mesa library that links LLVM
# pins only Mesa to the system copy and leaves the toolchain untouched. All
# such libraries are rewritten, llvmpipe and lavapipe included, so a process
# that loads several Mesa drivers maps one LLVM rather than two copies that
# export identically versioned symbols. The build fails if nothing matched,
# so a base image bump that renames these libraries cannot silently undo it.
RUN set -eu; \
    sys_llvm=/usr/lib64/libLLVM.so.21.1; \
    patched=0; \
    for lib in $(rpm -ql $(rpm -qa 'mesa-*') | grep '\.so' | sort -u); do \
        if [ -f "$lib" ] && [ ! -L "$lib" ] \
            && readelf -d "$lib" 2>/dev/null | grep -q 'NEEDED.*\[libLLVM\.so\.21\.1\]'; then \
            patchelf --replace-needed libLLVM.so.21.1 "$sys_llvm" "$lib"; \
            echo "relinked $lib -> $sys_llvm"; \
            patched=$((patched + 1)); \
        fi; \
    done; \
    test "$patched" -gt 0; \
    ldd /usr/lib64/libvulkan_radeon.so | grep -q "$sys_llvm"; \
    ! ldd /usr/lib64/libvulkan_radeon.so | grep -q /usr/local/lib/libLLVM

# --- Slang: bake the shader compiler so configure never downloads it -------
# The slang pin; it must match the release cmake/FetchSlang.cmake pins, and
# tools/ci/local/check-image-pins.sh fails CI when the two drift. SLANG_ROOT
# makes FetchSlang.cmake use this copy instead of fetching into .natron-deps. Only slangc and the prelude header
# are consumed, so the build fails if a release layout change drops either.
RUN set -eu; \
    NATRON_DEPS_PINS=/opt/natron-deps/pins-image.json \
    NATRON_DEPS_MIRROR_ONLY="$NATRON_DEPS_MIRROR_ONLY" \
    python3 -I /opt/natron-deps/fetch.py slang /opt/slang --extract; \
    test -x /opt/slang/bin/slangc; \
    test -f /opt/slang/include/slang-cpp-prelude.h
ENV SLANG_ROOT=/opt/slang

# --- git-lfs: the raw test fixtures are LFS objects -----------------------
# The base image's git has no LFS support. The release is the git-lfs pin.
COPY install-git-lfs.sh /tmp/install-git-lfs.sh
RUN NATRON_DEPS_FETCH=/opt/natron-deps/fetch.py \
    NATRON_DEPS_PINS=/opt/natron-deps/pins-image.json \
    NATRON_DEPS_MIRROR_ONLY="$NATRON_DEPS_MIRROR_ONLY" \
    /tmp/install-git-lfs.sh && rm -f /tmp/install-git-lfs.sh

# --- mold: the debug build's linker ---------------------------------------
# CMakeLists.txt links Debug builds with mold and -gsplit-dwarf when ld.mold is
# on PATH (NATRON_DEBUG_LINK_LOW_MEMORY); without it they fall back to lld or
# GNU ld, whose debug Tests link peaks near the 16 GB runner's limit. The mold
# pin is shared with tools/ci/local/measure-link-memory.sh so both measure and
# build with the same release. GCC's -fuse-ld=mold runs ld.mold from PATH.
RUN set -eu; \
    export NATRON_DEPS_PINS=/opt/natron-deps/pins-image.json; \
    NATRON_DEPS_MIRROR_ONLY="$NATRON_DEPS_MIRROR_ONLY" \
    python3 -I /opt/natron-deps/fetch.py mold /opt/mold --extract; \
    ln -sfn /opt/mold/bin/mold /usr/local/bin/mold; \
    ln -sfn /opt/mold/bin/ld.mold /usr/local/bin/ld.mold; \
    version="$(python3 -I /opt/natron-deps/fetch.py --list | awk -F'\t' '$1 == "mold" { print $2 }')"; \
    test -n "$version"; \
    test "$(ld.mold --version | cut -d' ' -f2)" = "$version"

# --- clang-format: the pin the pre-commit hook and CI format job use --------
# .git-hooks/pre-commit looks clang-format up through the clang_format Python
# module, and the checks.yml format job installs the same wheel, so baking it
# means a container commit formats exactly like CI with nothing to install.
# This is the last layer so a pin bump rebuilds only this one and
# --cache-from :latest keeps the Cycles and MoonRay layers above. The wheel
# goes into the image's own Python, not --user: the container HOME is a volume.
RUN set -eu; \
    export NATRON_DEPS_PINS=/opt/natron-deps/pins-image.json; \
    tmp="$(mktemp -d)"; \
    url="$(python3 -I /opt/natron-deps/fetch.py --list | awk -F'\t' '$1 == "clang-format" { print $4 }')"; \
    test -n "$url"; \
    wheel="${url##*/}"; \
    NATRON_DEPS_MIRROR_ONLY="$NATRON_DEPS_MIRROR_ONLY" \
    python3 -I /opt/natron-deps/fetch.py clang-format "$tmp/$wheel"; \
    PIP_BREAK_SYSTEM_PACKAGES=1 python3 -m pip install --no-cache-dir --no-index "$tmp/$wheel"; \
    rm -rf "$tmp"; \
    version="$(python3 -I /opt/natron-deps/fetch.py --list | awk -F'\t' '$1 == "clang-format" { print $2 }')"; \
    test -n "$version"; \
    cf="$(python3 -c 'import clang_format, os; print(os.path.join(os.path.dirname(clang_format.__file__), "data", "bin", "clang-format"))')"; \
    test -x "$cf"; \
    "$cf" --version | grep -F "$version"; \
    command -v git-clang-format
