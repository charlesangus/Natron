# M1216 - Release Build Runner OOM


## Goal

The hosted runner is never killed for memory during the release build's compile, in PR CI, the remote gates and Nightly.

## Context

- Reported by natron-executor-2 (inbox 2027-01-01T12:20Z). The release build's Engine compile runs `ninja -j4` (`NATRON_BUILD_JOBS: 4` in `.github/workflows/remote-build.yml` and `ci.yml`). Three kills on 2027-01-01, each at a different file:
  - PR CI 53097577937 attempt 1 (job 164423114588): "The hosted runner lost communication with the server" at [1153/3850].
  - Remote gate 53127779323 attempt 1 (job 164517341640): the same message at [1156/3853], on the VectorFollow*/TrackerContextPrivate TUs.
  - Attempt 2 (job 164541438938): exit 137 at [1382/3853], on the Nodes/Geometry/VDB*.cpp TUs.
- The re-run of PR CI 53097577937 passed.
- Options: a lower `NATRON_BUILD_JOBS` for the release preset only, or a ninja job pool (CMake `JOB_POOL_COMPILE`) for the OpenVDB- and Eigen-heavy TUs. Weigh the build-time cost; runner slots are the bottleneck.
- Keep Nightly and release builds in step with PR CI: any ci.yml release-job change is mirrored in the same PR.
- Measured (opus consultant, 2027-01-02): release builds are RelWithDebInfo `-O2 -g -gsplit-dwarf`, mold, no LTO/unity/PCH; debug is `-O0`. Links are already pooled to 1; compiles are not. The runner has ~14.7 GB available and 3 GB swap already. Single-TU peaks in natron-dev: VDBSmoothSDF 2.70 GB (146 s), VDBVectorMerge 3.35 GB (240 s); four cold VDB TUs together reach 11-13.5 GB. Cold heavy TUs cluster because they sort together in the Engine target. Every build job runs under `container:`, so a swap step can't run; CMake 4.3.3 supports per-source `JOB_POOL_COMPILE`.


## Phase 1216.1 — Memory visibility

- [x] M1216.P1.T1 — Log memory during CI builds and record per-TU peak RSS
  - files: tools/ci/local/build.sh, tools/ci/tu-memory-launcher.sh (new), tools/ci/summary.sh
  - approach: when `CI` is set, build.sh starts a background sampler before ninja that prints every 30 s `== mem: avail <MiB> swap-used <MiB> top: <3 largest cc1plus RSS + source>` (so the last lines survive a lost runner), and at exit `== build.sh: peak memory used <MiB>, peak swap <MiB> ==`; stop it with a trap, never pgrep. Under CI, put a launcher in front of ccache (`-DCMAKE_CXX_COMPILER_LAUNCHER=<launcher>;ccache`) that runs `/usr/bin/time -f '%M %e'` and appends `<KB>\t<s>\t<source>` to `build/<preset>/tu-memory.tsv`, falling back to plain ccache if `/usr/bin/time` is missing. summary.sh prints the top 25 rows. Reconfigure when the launcher setting changes, as `NATRON_LINK_JOBS` does (build.sh:448-455). Lives in build.sh only, so every workflow gets it.
  - verify: `bash -n`; a local `build.sh fast --target <one VDB .o>` in natron-dev (no full build) writes one TSV row and the peak line; the P2.T2 gate prints the table.
  - size: M

## Phase 1216.2 — Heavy compile pool

- [x] M1216.P2.T1 — Cap OpenVDB/openMVG compiles with a `natron_heavy` ninja pool
  - files: CMakeLists.txt, Engine/CMakeLists.txt, Tests/CMakeLists.txt, tools/ci/local/build.sh, .github/workflows/{ci,remote-build,nightly,release}.yml
  - approach: a `NATRON_HEAVY_COMPILE_JOBS` cache variable next to `NATRON_LINK_JOBS`; when set, `JOB_POOLS natron_heavy=<n>` and `set_property(SOURCE <list> PROPERTY JOB_POOL_COMPILE natron_heavy)` in the directory creating each target (NatronEngine, and Tests targets including GeoSceneIndexFixtures.h). The list comes from explicit globs (`Nodes/Geometry/VDB*.cpp`, `Geo/GeoVDB*.cpp`, `Geo/Pyro/*.cpp`, `Nodes/Pyro/*.cpp`, `Geo/Sparse/SparseTileVDB.cpp`, `Geo/VolumeGuides.cpp`, `Geo/NanoVdbUpload.cpp`, `Geo/GeoSdfCollide.cpp`, `Geo/GeoFileFormat.cpp`, `Nodes/Scene/VolumeFields.cpp`, `Tracker*.cpp`, `Geo/GeoPinSolve.cpp`) so new VDB nodes join on their own. Below CMake 4.2, a STATUS message and nothing else. build.sh defaults the value to memory limit / 6 GiB clamped to [1, jobs] (2 on the runner), with an env override, reconfiguring on change. Set `NATRON_HEAVY_COMPILE_JOBS: 2` beside every `NATRON_LINK_JOBS: 1` (ci.yml debug and release, remote-build.yml, nightly.yml, release.yml).
  - verify: on a configured tree, `grep 'pool = natron_heavy' build.ninja` shows the VDB objects in the pool and a light TU outside it; the build.sh banner prints the heavy job count.
  - size: M
- [ ] M1216.P2.T2 — Cold-ccache release gate; tune the list from the TSV
  - files: Engine/CMakeLists.txt (list only)
  - approach: one remote gate, `tools/ci/remote/build.sh release --no-remote-ccache`. Every TU above 2 GB in the TSV must be in the pool; add any that aren't (e.g. VectorFollow*, USD or shiboken TUs) and fold the change into the same PR before the final PR CI, without a second gate just for that. If a Tracker TU exceeds ~5 GB, add a second pool of depth 1.
  - verify: the gate line above.
  - size: M

**Verification gate:** a `release --no-remote-ccache` remote gate builds to completion at `-j4`; its log shows `peak memory used` at or below 12 GiB with peak swap near 0; every TU in `tu-memory.tsv` above 2 GB is in the `natron_heavy` pool; the compile takes no more than about 10% longer than the last cold release build; the final PR CI's release and debug jobs are green, and the change is mirrored in nightly.yml, remote-build.yml and release.yml.

## Decisions
- 2027-01-02 — P1.T1 and P2.T1 landed together in 1a30131f80 (milestone/m1216-release-build-runner-oom): sampler + per-TU TSV under CI; natron_heavy pool (85 pooled objects in a natron-dev configure, incl. 12 test objects listed by hand in Tests/CMakeLists.txt). Gate run 53253314913 (release, cold local ccache).
- 2027-01-02 — Cold gate run 53253745971 built but peaked at 13872 MiB (swap 225). Three TUs exceed 5 GB (GeoVDBConvert >=8.6, VDBAnalysis 6.7, SceneViewport 5.9 GB), all already pooled; ninja pools can't keep a huge TU off a 4.4 GB one, and a second depth-1 pool would raise the worst case. Chosen: every >2.5 GB TU into natron_heavy, a weighted 2-token lock in tu-memory-launcher.sh (huge takes both), and -fno-var-tracking-assignments on the huge TUs. -j3 rejected (misses the ~10% compile-time bound).
