#!/usr/bin/env bash
# Builds the Cycles Hydra render delegate (hdCycles) against the image's own OpenUSD and installs it
# into USD's plug-in directory, next to hdStorm. Run by tools/ci/local/Dockerfile.
#
# Cycles comes from the project's fork, https://github.com/charlesangus/cycles, branch
# natron/deep-5.2: the upstream standalone repository (https://projects.blender.org/blender/cycles,
# mirrored at github.com/blender/cycles) at v5.2.0 plus the deep EXR output and traced-lens camera
# commits first published at https://github.com/Niik-l/cycles (feature/cycles-deep). Cycles is
# Apache-2.0; the two deep-sample headers taken from Blender (src/session/IMB_deep_sample*.hh) are
# GPL-2.0-or-later. Only the hdCycles target is built: no standalone app, no tests. CPU devices
# only; every GPU backend is off.
#
# Cycles' FindUSDPixar.cmake takes TBB, OpenSubdiv, OpenVDB, OpenColorIO, OpenEXR and OpenImageIO
# from the directory USD's libraries live in, which here is /usr/local/lib, and Embree,
# OpenImageDenoise, pugixml and zstd come from the same prefix. So the delegate links the very
# copies Natron and USD already load; the checks at the end fail the image if it does not. The
# blender/lib-* precompiled library submodules are never fetched (the archive does not carry them),
# which is what puts Cycles on that system-library path.
#
# Required environment: NATRON_CYCLES_REPO (the GitHub repository's https URL, no trailing slash),
# NATRON_CYCLES_COMMIT (a full commit SHA), NATRON_CYCLES_SHA256 (of the GitHub commit archive).
# Optional: NATRON_CYCLES_OIDN (ON/OFF, default ON) for the OpenImageDenoise denoiser.
#
# The headers of src/ stay in the image at /usr/local/share/cycles-src, so Natron's shader manifest
# dump tool (tools/shaders/dump_cycles_manifest.cpp) can be built against the same Cycles commit as
# hdCycles; tools/shaders/check_manifest_drift.sh uses them.
#
# NanoVDB is header-only and the image's OpenVDB install leaves its headers out, so they come from
# the OpenVDB release the image's libopenvdb.so.13.0 was built from (Apache-2.0, like OpenVDB) and
# are used for this build only. Cycles converts every volume grid to NanoVDB before it builds the
# volume's bounding mesh, so without them a volume never renders.

set -euo pipefail

repo="${NATRON_CYCLES_REPO:?}"
commit="${NATRON_CYCLES_COMMIT:?}"
sha256="${NATRON_CYCLES_SHA256:?}"
oidn="${NATRON_CYCLES_OIDN:-ON}"
url="${repo}/archive/${commit}.tar.gz"
openvdb_version=13.0.0
openvdb_url="https://github.com/AcademySoftwareFoundation/openvdb/archive/refs/tags/v${openvdb_version}.tar.gz"
openvdb_sha256=4d6a91df5f347017496fe8d22c3dbb7c4b5d7289499d4eb4d53dd2c75bb454e1

usd_prefix=/usr/local
plugin_dir="${usd_prefix}/plugin/usd"
test -f "${usd_prefix}/pxrConfig.cmake"
test -f "${plugin_dir}/plugInfo.json"

work="$(mktemp -d /tmp/cycles-build.XXXXXX)"
src="${work}/src"
build="${work}/build"
helpers="${work}/cmake"
mkdir -p "$src" "$build" "${helpers}/ocio" "${helpers}/no-epoxy" "${helpers}/nanovdb/include"

wget -q -O "${work}/cycles.tar.gz" "$url"
echo "${sha256}  ${work}/cycles.tar.gz" | sha256sum -c -
tar -xzf "${work}/cycles.tar.gz" -C "$src" --strip-components=1
test -f "${src}/src/hydra/plugInfo.json"

# NanoVDB's grid layout must match the libopenvdb the delegate links, so a base image with another
# OpenVDB fails here rather than building against mismatched headers.
openvdb_version_h=/usr/local/include/openvdb/version.h
for part in MAJOR:${openvdb_version%%.*} MINOR:$(cut -d. -f2 <<<"$openvdb_version") PATCH:${openvdb_version##*.}; do
    if ! grep -Eq "^#define OPENVDB_LIBRARY_${part%%:*}_VERSION_NUMBER ${part##*:}\b" "$openvdb_version_h"; then
        echo "build-cycles: the image's OpenVDB is not ${openvdb_version}" >&2
        exit 1
    fi
done
wget -q -O "${work}/openvdb.tar.gz" "$openvdb_url"
echo "${openvdb_sha256}  ${work}/openvdb.tar.gz" | sha256sum -c -
tar -xzf "${work}/openvdb.tar.gz" -C "${helpers}/nanovdb/include" --strip-components=2 \
    "openvdb-${openvdb_version}/nanovdb/nanovdb"
test -f "${helpers}/nanovdb/include/nanovdb/NanoVDB.h"
test -f "${helpers}/nanovdb/include/nanovdb/tools/CreateNanoGrid.h"

# OpenUSD 26.08 (hd API 103, pxr/imaging/hd/version.h) dropped HdRendererPlugin::IsSupported(bool),
# which Cycles v5.2.0 still marks override; the method is never called, so it just loses the
# keyword. Applied only when present, so a source that has caught up builds unpatched.
plugin_h="${src}/src/hydra/plugin.h"
if grep -q 'bool IsSupported(bool gpuEnabled) const override;' "$plugin_h" &&
    grep -q '102 -> 103' "${usd_prefix}/include/pxr/imaging/hd/version.h"; then
    sed -i 's/bool IsSupported(bool gpuEnabled) const override;/bool IsSupported(bool gpuEnabled) const;/' "$plugin_h"
fi

# hdCycles declares priority 0, Storm's. USD sorts render delegates by ascending priority, ties by
# type name, and takes the first that loads as its default
# (HdRendererPluginRegistry::GetDefaultPluginId), so HdCyclesPlugin would win over
# HdStormRendererPlugin for every engine made without an explicit id. 99, as hdEmbree declares,
# puts it after Storm: used only when asked for by id.
cycles_plug_info="${src}/src/hydra/resources/plugInfo.json"
grep -q '"priority": 0' "$cycles_plug_info"
sed -i 's/"priority": 0/"priority": 99/' "$cycles_plug_info"

# The image's pxrConfig.cmake still names the Conan build tree for each dependency's <Pkg>_DIR;
# point them at the image's installs, as cmake/NatronUsd.cmake does for Natron's own configure.
dep_dirs=()
for dep in Imath MaterialX OpenSubdiv; do
    if [ -d "${usd_prefix}/lib/cmake/${dep}" ]; then
        dep_dirs+=("-D${dep}_DIR=${usd_prefix}/lib/cmake/${dep}")
    fi
done
if [ -d "${usd_prefix}/lib/cmake/Ptex" ]; then
    dep_dirs+=("-DPTex_DIR=${usd_prefix}/lib/cmake/Ptex")
fi

# OpenColorIO is the exception: FindUSDPixar.cmake imports OpenColorIO::OpenColorIO itself, from
# the same /usr/local/lib library, and fails if pxrConfig.cmake has already done so. None of the USD
# targets the delegate links reaches OpenColorIO, so a config that only reports success is enough.
echo 'set(OpenColorIO_FOUND TRUE)' >"${helpers}/ocio/OpenColorIOConfig.cmake"

# Epoxy: Cycles requires it whenever the delegate is on, but only its GL display driver includes
# it, and that file is compiled only when USD_INCLUDE_DIR is set, which FindUSDPixar.cmake never
# does. The image has the runtime library but no headers, so an empty include directory satisfies
# the find, and --as-needed keeps the unused library out of the delegate's NEEDED list.
#
# WITH_CYCLES_NATIVE_ONLY stays off: the CPU kernels are built for every x86-64 level Cycles
# supports and picked at run time, so the image's build host does not decide what users can run.
#
# The standalone build finds NanoVDB but never adds NANOVDB_INCLUDE_DIRS to any target, since
# Blender's library bundle puts the headers on the OpenVDB include path, hence the -isystem.
cmake -S "$src" -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS="-isystem ${helpers}/nanovdb/include" \
    -DCMAKE_SHARED_LINKER_FLAGS=-Wl,--as-needed \
    -DPXR_ROOT="$usd_prefix" \
    "${dep_dirs[@]}" \
    -DOpenColorIO_DIR="${helpers}/ocio" \
    -DEpoxy_INCLUDE_DIR="${helpers}/no-epoxy" \
    -DEpoxy_LIBRARY=/usr/lib64/libepoxy.so.0 \
    -DWITH_LIBS_PRECOMPILED=OFF \
    -DWITH_STRICT_BUILD_OPTIONS=ON \
    -DWITH_CYCLES_HYDRA_RENDER_DELEGATE=ON \
    -DWITH_CYCLES_USD=OFF \
    -DWITH_CYCLES_STANDALONE_GUI=OFF \
    -DWITH_CYCLES_NATIVE_ONLY=OFF \
    -DWITH_CYCLES_EMBREE=ON \
    -DWITH_CYCLES_OPENIMAGEDENOISE="$oidn" \
    -DWITH_CYCLES_OPENSUBDIV=ON \
    -DWITH_CYCLES_OPENVDB=ON \
    -DWITH_CYCLES_NANOVDB=ON \
    -DNANOVDB_ROOT_DIR="${helpers}/nanovdb" \
    -DWITH_CYCLES_OSL=OFF \
    -DWITH_CYCLES_ALEMBIC=OFF \
    -DWITH_CYCLES_PUGIXML=OFF \
    -DWITH_CYCLES_LOGGING=OFF \
    -DWITH_CYCLES_DEVICE_CUDA=OFF \
    -DWITH_CYCLES_DEVICE_OPTIX=OFF \
    -DWITH_CYCLES_DEVICE_HIP=OFF \
    -DWITH_CYCLES_DEVICE_HIPRT=OFF \
    -DWITH_CYCLES_DEVICE_ONEAPI=OFF \
    -DWITH_CYCLES_DEVICE_METAL=OFF \
    -DWITH_CYCLES_CUDA_BINARIES=OFF \
    -DWITH_CYCLES_HIP_BINARIES=OFF \
    -DWITH_GTESTS=OFF

# The CPU kernel translation units each take several GB to compile; one job per 3 GB of RAM keeps
# a 16 GB CI runner out of the OOM killer.
mem_kb="$(awk '/^MemTotal:/ { print $2 }' /proc/meminfo)"
jobs=$((mem_kb / (3 * 1024 * 1024)))
if [ "$jobs" -gt "$(nproc)" ]; then jobs="$(nproc)"; fi
if [ "$jobs" -lt 1 ]; then jobs=1; fi
cmake --build "$build" --target hdCycles -j "$jobs"

# Cycles' own install puts the delegate at <prefix>/hydra/hdCycles.so with its plugInfo.json at
# <prefix>/hydra/hdCycles/resources/; USD's plugin/usd has the same */resources/ layout, so the
# generated plugInfo.json (LibraryPath ../hdCycles.so, relative to its Root ..) is valid there
# unchanged. Its ResourcePath, the Cycles data root, then resolves to <prefix>/plugin; the CPU
# device reads nothing from it.
delegate="${plugin_dir}/hdCycles.so"
install -m 0755 "${build}/src/hydra/hdCycles.so" "$delegate"
if ! nm -C "$delegate" | grep -c 'openvdb_to_nanovdb' >/dev/null; then
    echo "build-cycles: hdCycles.so was built without NanoVDB" >&2
    exit 1
fi
install -d "${plugin_dir}/hdCycles/resources"
install -m 0644 "${build}/src/hydra/resources/plugInfo.json" "${plugin_dir}/hdCycles/resources/plugInfo.json"
install -m 0644 "${src}/LICENSE" "${plugin_dir}/hdCycles/LICENSE"
cat >"${plugin_dir}/hdCycles/SOURCE" <<EOF
hdCycles is built from ${repo}, commit ${commit}
(${url}, SHA-256 ${sha256}), with the build-time patches in Natron's tools/ci/local/build-cycles.sh.
It compiles in the NanoVDB headers of OpenVDB ${openvdb_version} (${openvdb_url},
SHA-256 ${openvdb_sha256}), licensed under the Apache License 2.0.
Cycles is licensed under the Apache License 2.0 (LICENSE). src/session/IMB_deep_sample.hh and
src/session/IMB_deep_sample_merge.hh are Blender code under the GNU GPL version 2 or later.
EOF
chmod 0644 "${plugin_dir}/hdCycles/SOURCE"

headers=/usr/local/share/cycles-src
install -d "$headers"
(cd "$src" && find src -type f \( -name '*.h' -o -name '*.hh' \) -print0 |
    xargs -0 -I{} install -D -m 0644 {} "${headers}/{}")
install -m 0644 "${src}/LICENSE" "${headers}/LICENSE"
install -m 0644 "${plugin_dir}/hdCycles/SOURCE" "${headers}/SOURCE"
test -f "${headers}/src/graph/node_type.h"
du -sh "$headers"
grep -q '"LibraryPath": "../hdCycles.so"' "${plugin_dir}/hdCycles/resources/plugInfo.json"
grep -q '"HdCyclesPlugin"' "${plugin_dir}/hdCycles/resources/plugInfo.json"
grep -q '"priority": 99' "${plugin_dir}/hdCycles/resources/plugInfo.json"

# Every dependency resolves, none from outside the image's prefixes, epoxy is not linked, and no
# library appears in two versions (libOpenEXR-3_3 next to libOpenEXR-3_4, say).
deps="$(ldd "$delegate")"
echo "$deps"
if grep -q 'not found' <<<"$deps"; then
    echo "build-cycles: unresolved dependency" >&2
    exit 1
fi
if readelf -d "$delegate" | grep -q 'NEEDED.*libepoxy'; then
    echo "build-cycles: hdCycles.so links libepoxy" >&2
    exit 1
fi
for lib in libusd_hd libtbb libOpenImageIO libOpenEXR libembree4 libopenvdb; do
    if ! grep -q "${lib}[.-].* => /usr/local/lib/" <<<"$deps"; then
        echo "build-cycles: ${lib} does not resolve to /usr/local/lib" >&2
        exit 1
    fi
done
# libjpeg is exempt: the image's libjpeg-turbo (libjpeg.so.8, /usr/local) sits next to the system
# libjpeg.so.62 that the system libtiff.so.5 (/lib64) needs. Natron.bin carries the same pair, the
# sonames differ so they do not clash at runtime, and the image has no /usr/local libtiff to
# replace the system one.
dupes="$(awk '/=>/ { print $1 }' <<<"$deps" | sed -e 's/\.so.*$//' -e 's/-[0-9_]*$//' | sort | uniq -d | grep -vx 'libjpeg' || true)"
if [ -n "$dupes" ]; then
    echo "build-cycles: more than one version of: ${dupes}" >&2
    exit 1
fi

du -h "$delegate"
rm -rf "${work:?}"
