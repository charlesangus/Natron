NanoVDB headers from the OpenVDB 13.0.0 release, unmodified, under the Apache License 2.0
(LICENSE, the release's own).

- upstream: https://github.com/AcademySoftwareFoundation/openvdb
- archive: https://github.com/AcademySoftwareFoundation/openvdb/archive/refs/tags/v13.0.0.tar.gz
- sha256(archive): 4d6a91df5f347017496fe8d22c3dbb7c4b5d7289499d4eb4d53dd2c75bb454e1
- taken from: openvdb-13.0.0/nanovdb/nanovdb/ (into nanovdb/ here) and openvdb-13.0.0/LICENSE

The image's OpenVDB is a library install without NanoVDB, and its libopenvdb is 13.0.0, so the
OpenVDB-to-NanoVDB conversion here compiles against the matching headers. Only the host-side
closure of NanoVDB.h, tools/CreateNanoGrid.h and PNanoVDB.h is kept; the CUDA headers they pull in
only under __CUDACC__ are left out.

PNanoVDB.h is also read by the Slang kernels (Engine/Gpu/Kernels/nanovdbgrid.slang) as HLSL.

To update: fetch the archive of the OpenVDB release matching the image's libopenvdb, check its
sha256, copy the same files over, and update the version and sha256 above and in
tools/ci/local/build-cycles.sh.
