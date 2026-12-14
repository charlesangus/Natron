# The Natron build image, used by local builds, PR CI and remote builds alike.
# It is published to GHCR under a tag hashed from this file and the Slang and
# glslang fetch files (tools/ci/local/dev-image-tag.sh), by
# .github/workflows/dev-image.yml.
#
# Do not bump the base image tag without checking the package notes below.
#
# Everything the build needs (bar one documented exception below) is already
# present in aswf/ci-vfxall:2027-clang21.1. This file adds the Cycles Hydra
# render delegate, MoonRay and its Hydra render delegate, the Mesa relink,
# the Slang and glslang toolchains, ccache's HTTPS storage helper and the mold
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
# NATRON_CYCLES_SHA256 is of <NATRON_CYCLES_REPO>/archive/<commit>.tar.gz.
ARG NATRON_CYCLES_REPO=https://github.com/charlesangus/cycles
ARG NATRON_CYCLES_COMMIT=975b70ebc910fe1f3c1591e45e2de245cd9b5fb6
ARG NATRON_CYCLES_SHA256=79f1421a803ded4af12bb1acbd844af3854ee9bdf98a057ec6f660a1802bf4d6
ARG NATRON_CYCLES_OIDN=ON
COPY build-cycles.sh /tmp/build-cycles.sh
RUN NATRON_CYCLES_REPO="$NATRON_CYCLES_REPO" \
    NATRON_CYCLES_COMMIT="$NATRON_CYCLES_COMMIT" \
    NATRON_CYCLES_SHA256="$NATRON_CYCLES_SHA256" \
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
# is fetched for the build only. Right after Cycles: the other slow layer,
# changed more often than Cycles, so its rebuilds leave the Cycles layer cached.
ARG NATRON_MOONRAY_REPO=https://github.com/charlesangus/openmoonray.git
ARG NATRON_MOONRAY_COMMIT=6a7279ce491294d32c18c9122ca1f01282c834eb
ARG NATRON_MOONRAY_ISPC_VERSION=v1.21.0
ARG NATRON_MOONRAY_ISPC_SHA256=fe658893799af46c9cac0153f0bdc9a2ff93541fff9b17cf6b09ffc7576cfdcc
COPY build-moonray.sh /tmp/build-moonray.sh
RUN NATRON_MOONRAY_REPO="$NATRON_MOONRAY_REPO" \
    NATRON_MOONRAY_COMMIT="$NATRON_MOONRAY_COMMIT" \
    NATRON_MOONRAY_ISPC_VERSION="$NATRON_MOONRAY_ISPC_VERSION" \
    NATRON_MOONRAY_ISPC_SHA256="$NATRON_MOONRAY_ISPC_SHA256" \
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
ARG NATRON_CCACHE_HTTPS_HELPER_VERSION=0.10.1
ARG NATRON_CCACHE_HTTPS_HELPER_SHA256=679a8337cdc32a8bc670a2a91a2c11624d174b41881f0fa14d3c6bd06addf3fe
ARG NATRON_CCACHE_HTTPS_HELPER_URL=https://github.com/ccache/ccache-storage-http-go/releases/download/v${NATRON_CCACHE_HTTPS_HELPER_VERSION}/ccache-storage-http-go-${NATRON_CCACHE_HTTPS_HELPER_VERSION}-linux-amd64.tar.gz
RUN set -eu; \
    tarball=/tmp/ccache-storage-http.tar.gz; \
    unpacked=/tmp/ccache-storage-http; \
    wget -q -O "$tarball" "$NATRON_CCACHE_HTTPS_HELPER_URL"; \
    echo "${NATRON_CCACHE_HTTPS_HELPER_SHA256}  ${tarball}" | sha256sum -c -; \
    mkdir -p "$unpacked"; \
    tar -xzf "$tarball" -C "$unpacked" --strip-components=1; \
    install -m 0755 "$unpacked/ccache-storage-http" /usr/local/bin/ccache-storage-https; \
    rm -rf "$tarball" "$unpacked"; \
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
# Same release cmake/FetchSlang.cmake pins; tools/ci/local/check-image-pins.sh
# fails CI when the two drift. SLANG_ROOT makes FetchSlang.cmake use this copy
# instead of fetching into .natron-deps. Only slangc and the prelude header
# are consumed, so the build fails if a release layout change drops either.
ARG NATRON_SLANG_VERSION=2026.19
ARG NATRON_SLANG_SHA256=bd6cfc47b7353b2cffa36a866b1584749f76f4b2dbebf6dda26bc3fb40dc3c0e
ARG NATRON_SLANG_URL=https://github.com/shader-slang/slang/releases/download/v${NATRON_SLANG_VERSION}/slang-${NATRON_SLANG_VERSION}-linux-x86_64.tar.gz
RUN set -eu; \
    tarball=/tmp/slang.tar.gz; \
    wget -q -O "$tarball" "$NATRON_SLANG_URL"; \
    echo "${NATRON_SLANG_SHA256}  ${tarball}" | sha256sum -c -; \
    mkdir -p /opt/slang; \
    tar -xzf "$tarball" -C /opt/slang; \
    rm -f "$tarball"; \
    test -x /opt/slang/bin/slangc; \
    test -f /opt/slang/include/slang-cpp-prelude.h
ENV SLANG_ROOT=/opt/slang

# --- glslang: bake the source tree so configure never downloads it ---------
# Same release cmake/FetchGlslang.cmake pins; check-image-pins.sh fails CI when
# the two drift. FetchGlslang.cmake compiles glslang as part of the Natron
# build, so this is the source tree, not a prebuilt toolchain. GLSLANG_ROOT
# makes it use this copy instead of fetching into .natron-deps. The build fails
# if the archive layout drops the two files FetchGlslang.cmake validates.
ARG NATRON_GLSLANG_VERSION=16.6.0
ARG NATRON_GLSLANG_SHA256=9c09b901149c729df745057dafa815278aaa101b84d2b6e14f16a42de52f97f2
ARG NATRON_GLSLANG_URL=https://github.com/KhronosGroup/glslang/archive/refs/tags/${NATRON_GLSLANG_VERSION}.tar.gz
RUN set -eu; \
    tarball=/tmp/glslang.tar.gz; \
    wget -q -O "$tarball" "$NATRON_GLSLANG_URL"; \
    echo "${NATRON_GLSLANG_SHA256}  ${tarball}" | sha256sum -c -; \
    mkdir -p /opt/glslang; \
    tar -xzf "$tarball" -C /opt/glslang --strip-components=1; \
    rm -f "$tarball"; \
    test -f /opt/glslang/CMakeLists.txt; \
    test -f /opt/glslang/glslang/Public/ShaderLang.h
ENV GLSLANG_ROOT=/opt/glslang

# --- git-lfs: the raw test fixtures are LFS objects -----------------------
# The base image's git has no LFS support. The pin lives in the script, which
# the jobs on the bare ASWF image also run, and dev-image-tag.sh hashes it.
COPY install-git-lfs.sh /tmp/install-git-lfs.sh
RUN /tmp/install-git-lfs.sh && rm -f /tmp/install-git-lfs.sh

# --- mold: the debug build's linker ---------------------------------------
# CMakeLists.txt links Debug builds with mold and -gsplit-dwarf when ld.mold is
# on PATH (NATRON_DEBUG_LINK_LOW_MEMORY); without it they fall back to lld or
# GNU ld, whose debug Tests link peaks near the 16 GB runner's limit. The same
# release tools/ci/local/measure-link-memory.sh fetches. GCC's -fuse-ld=mold
# runs ld.mold from PATH.
ARG NATRON_MOLD_VERSION=3.0.0
ARG NATRON_MOLD_SHA256=6c90d4a474c7c0409dfb575be03a5345878ac14fdba18de8b40fa58c60121189
ARG NATRON_MOLD_URL=https://github.com/rui314/mold/releases/download/v${NATRON_MOLD_VERSION}/mold-${NATRON_MOLD_VERSION}-x86_64-linux.tar.gz
RUN set -eu; \
    tarball=/tmp/mold.tar.gz; \
    wget -q -O "$tarball" "$NATRON_MOLD_URL"; \
    echo "${NATRON_MOLD_SHA256}  ${tarball}" | sha256sum -c -; \
    mkdir -p /opt/mold; \
    tar -xzf "$tarball" -C /opt/mold --strip-components=1; \
    rm -f "$tarball"; \
    ln -sfn /opt/mold/bin/mold /usr/local/bin/mold; \
    ln -sfn /opt/mold/bin/ld.mold /usr/local/bin/ld.mold; \
    test "$(ld.mold --version | cut -d' ' -f2)" = "$NATRON_MOLD_VERSION"
