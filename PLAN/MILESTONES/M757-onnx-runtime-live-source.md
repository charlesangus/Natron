# M757 - ONNX Runtime Live Source

`tools/ci/local/fetch-assets.sh` pins ONNX Runtime 1.31.1 to a GitHub release URL (`https://github.com/microsoft/onnxruntime/releases/download/v1.31.1/onnxruntime-linux-x64-1.31.1.tgz`) that returns HTTP 404: the whole `microsoft/onnxruntime` repository answers 404 from the web and the API, from the sandbox and from Actions (remote runs 47060707678 and 47065215504). CI only passes because the assets cache holds a copy, and M681 - Photo Metadata Via Exiv2 added `restore-keys: assets-linux-` to the asset caches, which hides the outage until the ONNX pin changes or the cache is evicted. This milestone moves the pin to NuGet's official `Microsoft.ML.OnnxRuntime` package (user, 2026-12-05) with a new SHA256, keeps the unpacked layout that the CMake build, the test suite and the bundle stager read, and proves it with a cold asset build. Origin: inbox entries 2026-12-03T08:20 and 2026-12-03T08:40.

## Scope

**In:**
- Replace `ONNXRUNTIME_URL` and `ONNXRUNTIME_SHA256` in `tools/ci/local/fetch-assets.sh` (~270-278) with a source that exists today, and unpack it to the layout `build/assets/onnxruntime/` already has: `include/onnxruntime_c_api.h` (and the other headers beside it), `lib/libonnxruntime.so.<version>` plus its `libonnxruntime.so.1` and `libonnxruntime.so` names, `LICENSE`, `ThirdPartyNotices.txt`.
- Pick the version from what NuGet publishes (see Assumptions); the `ONNXRUNTIME_WANT` stamp (`onnxruntime=<version> sha256=<sha>`, ~301) and the stamp check (`--check-pins`, ~323) keep working.
- Check every place that names the version, the path or the old URL, and update what the new layout changes: `CMakeLists.txt` (~143-152, `NATRON_ONNXRUNTIME_ROOT` and the `onnxruntime::headers` target), `Tests/CMakeLists.txt` (~430, `NATRON_TESTS_ONNXRUNTIME_DIR`), `tools/release/stage-bundle.sh` (~535-547, copies `libonnxruntime.so*`, `LICENSE`, `ThirdPartyNotices.txt`), the `.github/workflows/*.yml` cache paths (`build/assets/onnxruntime`), `tools/ai/install-ort-gpu.sh`.
- A cold asset build as the proof: editing `fetch-assets.sh` changes its hash and busts the asset cache, so the milestone's gate runs `fetch-assets.sh` from nothing, builds, runs the Engine/Ai tests and packages the bundle.

**Out:**
- Moving to a newer ONNX Runtime API than `Engine/Ai/OrtLoader.cpp` already accepts (`kMinimumApiVersion` to `ORT_API_VERSION`); a version bump only within what the loader accepts.
- `tools/ai/install-ort-gpu.sh --rocm`, which builds ORT from the dead GitHub source: left as is with a one-line "source unavailable" note in its header; M774 - Remove ONNX Runtime deletes the script.
- Mirroring the archive in project-owned storage: M775 - Build Download Mirror covers it along with every other download.
- Replacing ONNX Runtime: M770 - Inference Engine Spike through M774 - Remove ONNX Runtime. This milestone only keeps today's builds alive until then.

**Edge cases:**
- The live archive may name the library differently from the GitHub tarball (the NuGet package carries `runtimes/linux-x64/native/libonnxruntime.so` and headers under `build/native/include/`, without the `.so.1` soname link or `ThirdPartyNotices.txt` at the top level; a PyPI wheel carries the library but no headers). `fetch-assets.sh` must create `libonnxruntime.so.<version>`, `libonnxruntime.so.1` and `libonnxruntime.so`, because `OrtLoader.cpp` looks for `libonnxruntime.so.1` (~47) and `stage-bundle.sh` globs `libonnxruntime.so.*.*`.
- A `.nupkg` is a zip: the script must extract it with a tool present in the dev container (`unzip` or `python3 -m zipfile`); check which exists and do not add a new image dependency.
- A re-run with a matching stamp still skips the unpack; a stamp from the old pin triggers the unpack once.
- The sha256 check must fail loudly on mismatch and delete the download, as today (~910-916).

**Assumptions:**
- Checked from the sandbox on 2026-12-05: `api.nuget.org` still fails to connect from the sandbox; `github.com/microsoft/onnxruntime` still 404s.
- Checked from the sandbox on 2026-12-04: `https://pypi.org/pypi/onnxruntime/json` is reachable and lists 1.31.0, 1.31.1 and 1.32.0 (the 1.31.1 `cp312 manylinux_2_28_x86_64` wheel has sha256 `1f3dea47f2f0e5117c2404cea7d21fd253ae7836a3bf167a501cdfbb2600d536`); `github.com/microsoft/onnxruntime` and every release asset URL tried (1.23.2, 1.30.0, 1.31.0, 1.31.1, 1.32.0) answer 404; `api.nuget.org` and `globalcdn.nuget.org` were not reachable from the sandbox (connection failure), so NuGet's availability must be confirmed from the dev container or an Actions runner, not assumed.
- The PyPI wheel has no headers, so a PyPI-only source does not satisfy `onnxruntime_c_api.h`; the headers must then come from the NuGet package or another live official source. P1.T1 settles which.

## Decisions

- 2026-12-04 — Version follows the live source, not the old pin: 1.31.1 is kept if its archive exists at the new source, otherwise the nearest version the source carries that `OrtLoader.cpp` accepts. The API version check (`kMinimumApiVersion` ~233) is the compatibility gate, not the version string.

- 2026-12-05 — Source is NuGet (user): `Microsoft.ML.OnnxRuntime` for the bundled CPU build, `Microsoft.ML.OnnxRuntime.Gpu.Linux` for `install-ort-gpu.sh --cuda`. PyPI wheels lack headers.
- 2026-12-05 — `install-ort-gpu.sh --cuda` is repointed to NuGet here; `--rocm` is left with a note (user, grill).
- 2026-12-05 — No mirror in this milestone (user): M775 - Build Download Mirror mirrors the nupkg with everything else.

- 2026-12-05 — P1.T1 (probe on runner, run 47598326438; NuGet unreachable from the sandbox): `Microsoft.ML.OnnxRuntime` 1.31.1 nupkg sha256 6871ccbc97f3d5bdb4095a1dcec33aa78d56f6ed8de5980ef5fa1d9f2e7c679a (159626394 B), headers in `build/native/include`, `runtimes/linux-x64/native/libonnxruntime.so` needs GLIBC_2.28/GLIBCXX_3.4.22 (EL9 OK), licence file is `LICENSE`. GPU `Microsoft.ML.OnnxRuntime.Gpu.Linux` 1.31.1 sha256 cfb5315b87f812d8d91194075eb4aab3cbfd97a932f2b56c9bfa41e36087c4a2 (244926281 B) with cuda, shared and tensorrt providers. Probe code: db8a23e34a, removed in the pinning commit.

- 2026-12-05 — `install-ort-gpu.sh --cuda` now accepts only CUDA 12, NuGet's one GPU build per version; the package listing doesn't state its CUDA major, so 12 is assumed from NuGet's documented default (unverified; the script is deleted in M774 - Remove ONNX Runtime). The CPU package's `libonnxruntime_providers_shared.so` stays unbundled, as before.

- 2026-12-05 — Gate 1 green (run 47599709072): the cold fetch ran, 1265/1265 tests passed, the AppImage staged ORT. PR #577 review round 1 (Claude Opus; Codex quota spent): 8 findings, 7 fixed and 1 declined (shared extract helper: the scripts share no library) in f4b091876a. `install-ort-gpu.sh` now reads the CUDA major from the provider's `libcudart.so.N` NEEDED entry instead of assuming 12, and warns on driver/runtime/cuDNN mismatches. Rebased on main; gate 2 rebuilds the assets cold again.

- 2026-12-06 — Gate 2 green (run 47609762072, cold assets again). Rebased onto main fd8982b928 (M764, test timing only) as ba3826a327; PR #577 is out of draft, and its PR CI is the check on current main.

- 2026-12-06 — PR CI green (run 47619466008, debug and release). Merged as df45251849 (#577).

## Phase 757.1: Move the pin

- [x] M757.P1.T1 — Confirm the NuGet package and record its URL and sha256
  - files: `tools/ci/local/fetch-assets.sh` (comment above ~270 records the choice), no behaviour change yet
  - approach: from the natron-dev container (and from an Actions runner by a throwaway workflow_dispatch step if the container cannot reach it), `curl -sIL` the candidates: `https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/index.json` (version list), `https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/<ver>/microsoft.ml.onnxruntime.<ver>.nupkg`, and PyPI's JSON API for the wheel. Download the chosen archive into a new empty directory, list its contents (`unzip -l`), confirm it holds the linux-x64 `libonnxruntime.so` and `onnxruntime_c_api.h`, record the sha256 of the archive, and `strings`/`readelf --version-info` the library for its newest GLIBC and GLIBCXX symbols against the EL9 baseline stated in the comment (~270-275: GLIBC_2.28, GLIBCXX_3.4.22). The source is NuGet (Decisions); fall back to another candidate only if NuGet lacks a linux-x64 CPU build or its headers, and report that as a deviation. Also record the version, URL and sha256 of `microsoft.ml.onnxruntime.gpu.linux` at the same version for P1.T3, and the CUDA major it targets. Report the version, URL, sha256 and archive layout in the task's commit message and as a short comment above `ONNXRUNTIME_VERSION`. Untrusted download: extract into its own directory, run nothing from it.
  - verify: `curl -sI` of the chosen URL returns 200 from the container; the recorded sha256 equals `sha256sum` of the file downloaded twice, once through each of two different runs.
  - size: M

- [x] M757.P1.T2 — Unpack the live archive into the existing layout
  - files: `tools/ci/local/fetch-assets.sh` (~270-301 pins and stamp, ~899-935 download and unpack block)
  - approach: set `ONNXRUNTIME_VERSION`, `ONNXRUNTIME_SHA256`, `ONNXRUNTIME_URL` to P1.T1's values. Rework the unpack step for the new archive: extract into `${ONNXRUNTIME_STAGE}`, then arrange `include/` (all `*.h` from the package's include directory), `lib/libonnxruntime.so.<version>` (the real file), `lib/libonnxruntime.so.1` and `lib/libonnxruntime.so` as symlinks, `LICENSE` and `ThirdPartyNotices.txt` (from the package's `LICENSE.txt` / `ThirdPartyNotices.txt`; fail if either is missing). Keep the existing checks (~920-927) over the arranged tree, and keep the stamp, the skip-when-stamped logic and the `.partial` staging. The `lib/` must not contain GPU provider libraries the NuGet package may carry beyond `libonnxruntime.so` and `libonnxruntime_providers_shared.so`; copy `libonnxruntime_providers_shared.so` only if `stage-bundle.sh` or `OrtLoader.cpp` needs it (grep both; the CPU build loads without it).
  - verify: in the natron-dev container, `rm -rf build/assets/onnxruntime` is not needed: run the unpack against a scratch `ASSETS_DIR` if the script supports one, otherwise move `build/assets/onnxruntime` aside, run `tools/ci/local/fetch-assets.sh`, and check `ls -l build/assets/onnxruntime/lib` shows the three names resolving to one file, `build/assets/onnxruntime/include/onnxruntime_c_api.h` exists, `.natron-onnxruntime-pin` holds the new `ONNXRUNTIME_WANT`, and a second run prints "already unpacked at the pinned version -- skipping." Then `fetch-assets.sh --check-pins` exits 0.
  - size: M

- [x] M757.P1.T3 — Update every other reference to the old URL, layout or version
  - files: `tools/release/stage-bundle.sh` (~535-547), `tools/ai/install-ort-gpu.sh` (~10-31, `ORT_RELEASES`), `Engine/Ai/README.md`, `CMakeLists.txt` (~143-152), `Tests/CMakeLists.txt` (~430), comments in `.github/workflows/ci.yml` (~182) that describe the asset
  - approach: grep `origin/main` for `onnxruntime`, `ONNXRUNTIME` and `github.com/microsoft/onnxruntime` and change only what the new source changes (comment text naming the GitHub release, the unpacked file list). Repoint `install-ort-gpu.sh --cuda` to the NuGet `Microsoft.ML.OnnxRuntime.Gpu.Linux` package from P1.T1, with its own sha256, extracting the `.nupkg` and arranging the same `lib/` names the CPU path uses; if NuGet only publishes one CUDA major, `--cuda 12|13` accepts only that one and says so. Leave `--rocm` with a one-line header note that its source is unavailable. No behaviour change in `OrtLoader.cpp`.
  - verify: `grep -rn "github.com/microsoft/onnxruntime" tools Engine CMakeLists.txt Tests .github` lists only the `install-ort-gpu.sh --rocm` entry; `bash -n tools/ci/local/fetch-assets.sh tools/release/stage-bundle.sh tools/ai/install-ort-gpu.sh` passes.
  - size: M

**Verification gate:** a cold asset build, which this change forces because editing `fetch-assets.sh` busts the cache: a remote `build.sh` gate (with `--appimage`) that starts from an empty assets cache must fetch the new archive, build, and package; ctest runs the Engine/Ai tests (the ONNX-backed ones, e.g. the `InferenceSession` and `OrtLoader` tests under `Tests/`) green; `stage-bundle.sh` finds `libonnxruntime.so.*.*` and the AppImage holds `lib/onnxruntime/libonnxruntime.so.1`; a second run on the warm cache skips the unpack. Plan the gate to run with the asset cache key changed (a changed `fetch-assets.sh` hash does this), and read the build log for "[onnxruntime] done" to confirm the cold path was taken.
