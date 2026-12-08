# M773 - OpenVINO CPU Backend

Makes OpenVINO the CPU inference engine behind M771 - Inference Backend Interface, beside ncnn Vulkan from M772 - ncnn Inference Backend, as the user chose on 2026-12-05 (M770 - Inference Engine Spike). OpenVINO 2026.5 reads each model's `.onnx` directly, as the spike measured: 1.1–3× faster than ORT CPU at ≤ 4e-5 parity on all 13 manifest models. So no IR conversion and no new hosting. The manifest moves to schema 3: each model has an `onnx` package (required, run by OpenVINO on the CPU) and optionally an `ncnn` package (run by ncnn on Vulkan). OpenVINO is built from a pinned source tag by `fetch-assets.sh`. It is shared, holds only the CPU plugin and the ONNX/IR frontends, and is linked against the image's oneTBB so the process carries one TBB. It is bundled and relocatable in the AppImage, with licences staged. The AI Device choice "CPU" means OpenVINO. The ORT-era "OpenVINO" entry is removed. ORT stays reachable only for explicit CUDA/MIGraphX/ROCm on models without an ncnn package, until M774 - Remove ONNX Runtime. Member of F49 - ncnn Inference Switch.

## Scope

**In:**
- OpenVINO built from source at the 2026.5.0 tag commit by `tools/ci/local/fetch-assets.sh`, installed to `build/assets/openvino`, pinned and stamped, in `--check-pins` and in every workflow asset-cache `path:` list.
- CMake: `NATRON_OPENVINO_ROOT`, `find_package(OpenVINO CONFIG COMPONENTS Runtime ONNX)`, Engine links `openvino::runtime`.
- Bundle: `libopenvino.so*`, `libopenvino_intel_cpu_plugin.so`, `libopenvino_onnx_frontend.so*` and `libopenvino_ir_frontend.so*` staged so the core finds its plugin and frontends next to itself. Apache-2.0 `LICENSE` plus OpenVINO's third-party notices staged.
- `OpenVinoBackend` implementing `InferenceBackend`: CPU device, reads `.onnx`, f32 inference precision, AI Threads, mid-run cancel via `InferRequest::cancel()`, `std::bad_alloc` → `AiOutOfMemory`.
- Manifest schema 3 (`packages: {onnx, ncnn}` per model) in `ModelRegistry`/`ModelPackage`/`ModelDownloader`/`ModelKnob`, `tools/ai/update-manifest.py`, `ai_models.json`, `test-model-cli.sh`.
- Engine selection per model and device; Preferences device list, tooltips and "AI Detected Providers" text.
- gtests, a GUI check `Tests/gui/m773_openvino_nodes.py`, `Engine/Ai/README.md`.
- One informational cloud-VM A/B (ORT CPU on main vs OpenVINO on this branch) through NatronRenderer.

**Out:**
- GPU inference through OpenVINO: ncnn Vulkan owns GPU (M772 - ncnn Inference Backend).
- OpenVINO IR packages and a conversion script: not needed (Decisions 2026-12-07).
- Removing ORT, CUDA/MIGraphX/ROCm choices, the ORT loader: M774 - Remove ONNX Runtime.
- Publishing re-exported ONNX packages and filling their `packages.onnx`/`packages.ncnn`: M806 - ncnn Flow Model Re-export (M804/M805 produce them).
- OpenVINO's on-disk model cache (`ov::cache_dir`): not enabled; the in-process session cache keeps compiled models.

**Edge cases:**
- **bf16/AMX CPUs:** OpenVINO's CPU default precision is bf16 on AVX512-BF16/AMX. Always set `ov::hint::inference_precision(ov::element::f32)` so results match ORT on every machine.
- **Dynamic shapes:** the tiler's padded edge tiles vary in size. Compile once with the model's declared (dynamic) shapes, never reshape per tile.
- **Concurrency:** `run()` may be called from several threads. A session owns one `ov::CompiledModel` and a pool of `ov::InferRequest`s (taken per run, created on demand). CPU runs share the `"cpu"` gate key, cost = threads (0 → all cores) as today.
- **Cancel:** `start_async()`, then `wait_for(5 ms)` polling the abort predicate. On abort, `cancel()`, wait, throw `AiAborted`. Granularity is one graph node, bounded by the tile size.
- **Many-core vs N100:** `performance_mode=LATENCY`, `num_streams=1`, `enable_cpu_pinning=false` (Natron's render threads share the cores). `inference_num_threads` only when AI Threads > 0.
- **Missing format:** a model is installed only when all its formats are; a partial install reports `eMissing` and the Download button fetches what is missing. A model with no `onnx` package is a manifest error (CPU must always work).
- **Vulkan failure fallback:** both formats are installed together, so a Vulkan open failure or minimum-tile OOM reopens the session on OpenVINO with the onnx package, with the existing once-per-model warning; ncnn CPU is used only if the onnx package is somehow missing.
- **Old stored `openvino` device:** no backward compat; reads as Auto.

**Assumptions:**
- The image's oneTBB (`/usr/local`, aswf ci-vfxall 2027) is ≥ the oneTBB OpenVINO 2026.5 supports. If not, P1.T1 records that and the fallback is `THREADING=OMP` (pending user call, see Open below).
- The original darktable ONNX packages of denoise-nind, rawdenoise-nind and upscale-bsrgan (manifest at 9e73c7d496) are still downloadable at their recorded sha256.
- OpenVINO's ONNX frontend reads `Tests/fixtures/ai/*.onnx`, including `slow-loop.onnx` (ONNX `Loop`) and the fp16 fixtures.

## Phase 773.1: Build and bundle OpenVINO

- [x] M773.P1.T1 — Build OpenVINO from source in fetch-assets.sh
  - files: `tools/ci/local/fetch-assets.sh` (pins beside `NCNN_REF` ~283-300, prefix/stamp/WANT ~325-331, `--check-pins` ~359-370, build block after ncnn ~1010-1060), `.github/workflows/{ci,nightly,release,remote-build}.yml` (add `build/assets/openvino` to each asset cache `path:`)
  - approach: `OPENVINO_REPO=https://github.com/openvinotoolkit/openvino.git`, `OPENVINO_REF=<commit of tag 2026.5.0>`; `clone_at_ref` (inits submodules: oneDNN, onnx, protobuf, pugixml, xbyak). Configure Release, shared, using the pinned tag's `cmake/features.cmake` names: `ENABLE_INTEL_CPU=ON`, `ENABLE_INTEL_GPU/NPU=OFF`, `ENABLE_OV_ONNX_FRONTEND=ON`, `ENABLE_OV_IR_FRONTEND=ON`, Paddle/TF/TFLite/PyTorch/JAX frontends OFF, `ENABLE_AUTO/HETERO/MULTI/AUTO_BATCH=OFF`, `ENABLE_PYTHON/SAMPLES/TESTS=OFF`, `THREADING=TBB` with `ENABLE_SYSTEM_TBB=ON` against the image's oneTBB, `ENABLE_TBBBIND_2_5=OFF`, `ENABLE_PLUGINS_XML=OFF`. Install to `${OPENVINO_PREFIX}.partial`, then move into place. Copy `LICENSE` and the `licensing/` third-party notices beside the install. Stamp `.natron-openvino-pin` (`openvino=<ref> recipe=1 tbb=<image tbb version>`). Header comment records the source URL and Apache-2.0. A cache bust from this edit is expected.
  - verify: remote gate (no Docker here). The asset step log shows `[openvino] building`, then `ldd build/assets/openvino/runtime/lib/intel64/libopenvino.so` resolves `libtbb.so.12` to `/usr/local/lib`. `--check-pins` exits 0. Locally `bash -n tools/ci/local/fetch-assets.sh`.
  - size: L

- [x] M773.P1.T2 — Wire OpenVINO into CMake and stage it in the bundle
  - files: `CMakeLists.txt` (beside the ncnn block ~233-246), `Engine/CMakeLists.txt` (~328-335), `Tests/CMakeLists.txt` (test env ~437), `tools/release/stage-bundle.sh` (beside the ORT/ncnn blocks ~535-558)
  - approach: `NATRON_OPENVINO_ROOT` defaulting to `build/assets/openvino` with a FATAL_ERROR pointing at fetch-assets.sh; `find_package(OpenVINO CONFIG REQUIRED COMPONENTS Runtime ONNX PATHS ... NO_DEFAULT_PATH)`; link `openvino::runtime` into the Engine library. In `stage-bundle.sh`, copy `libopenvino.so*` and the dlopened `libopenvino_intel_cpu_plugin.so`, `libopenvino_onnx_frontend.so*` and `libopenvino_ir_frontend.so*` into the same bundle directory. The core looks for plugins and frontends next to `libopenvino.so`. Run them through `set_bundle_runpath`, never stage OpenVINO's own TBB, and copy the licences into `lib/openvino/`. Fail staging when any of them is missing.
  - verify: `bash -n tools/release/stage-bundle.sh`. At the remote gate: the build configures and links; the extracted AppImage holds all four libraries in one directory and exactly one `libtbb.so.12`, and `ldd` of the plugin shows no "not found" with `LD_LIBRARY_PATH` unset.
  - size: M

## Phase 773.2: Manifest schema 3

- [x] M773.P2.T1 — Per-format packages in the registry, downloader and model knob
  - files: `Engine/Ai/ModelRegistry.h`/`.cpp` (`AiModelEntry`, parse ~129-245, `resolve`), `Engine/Ai/ModelPackage.h`/`.cpp`, `Engine/Ai/ModelDownloader.cpp`, `Engine/Ai/ModelKnob.cpp` (~332), `Engine/AppManager.cpp` (~1146, ~1170), `Gui/AiModelsPage.cpp`, `Tests/Ai/ModelRegistry_Test.cpp`, `Tests/Ai/ModelDownloader_Test.cpp`, `Tests/Ai/ModelKnob_Test.cpp`
  - approach: `kSchemaVersion = 3`. An entry holds `std::map<AiModelFormat, AiModelPackageRef>` (`eOnnx`, `eNcnn`; each has package, files, url, sha256, size, and fp16/fp16Storage for ncnn). `onnx` is required and `ncnn` optional, and packages are shared between models per format as today. `resolve(id, format)` returns that format's files and status, and `resolve(id)` resolves the format `InferenceSession::formatFor()` (P3.T2) picks. Until P3.T2 lands it picks ncnn when present. Downloading a model fetches all of its formats together (user, 2026-12-07); install and status stay per package. The models page shows which formats are installed. No schema-2 reading (no backward compat).
  - verify: new/updated ModelRegistry cases (missing `onnx` rejected, shared packages per format, `resolve` per format, schema 2 rejected) and a downloader case installing one format pass at the remote gate.
  - size: L

- [x] M773.P2.T2 — Write the schema-3 manifest and its generator
  - files: `tools/ai/update-manifest.py`, `Engine/Ai/data/ai_models.json`, `tools/ai/test-model-cli.sh`, `tools/ai/make-test-dtmodel.py` (if it writes manifests), `Engine/Ai/README.md` (manifest section)
  - approach: teach `update-manifest.py` to emit schema 3. `packages.onnx` comes from the darktable-ai entries, and for denoise-nind, rawdenoise-nind and upscale-bsrgan x4 that means the original packages, with url/sha256/size as at 9e73c7d496. `packages.ncnn` comes from `ncnn-manifest-fragment.json`. Regenerate the manifest rather than hand-edit it, and update the CLI test's inline manifest. Run with `python3 -I`.
  - verify: `python3 -I tools/ai/update-manifest.py` reproduces the committed manifest. `curl -sIL` on the three restored ONNX urls returns 200, and their sha256 matches (download into a fresh empty dir). The gate runs `test-model-cli.sh`.
  - size: M

## Phase 773.3: Backend and selection

- [x] M773.P3.T1 — Implement OpenVinoBackend on the CPU
  - files: `Engine/Ai/OpenVinoBackend.h`/`.cpp` (new), `Engine/Ai/InferenceBackend.h`/`.cpp` (`openvino()` accessor, `shutdown()` releases the core), `Engine/CMakeLists.txt`
  - approach: one lazily created `ov::Core` (never destroyed before `shutdown()`). `openSession` does `read_model(.onnx)` and `compile_model("CPU", {performance_mode LATENCY, num_streams 1, inference_precision f32, enable_cpu_pinning false, inference_num_threads if > 0})`. Tensor info comes from the model's inputs and outputs; f32 and f16 are accepted, anything else is refused as `AiError`. `run()` takes an `InferRequest` from the session pool, wraps the input `Tensor`s without copying where the layout allows, and does async start + abort polling + `cancel()` as in Edge cases. Outputs are copied back. `ov::Exception`/`std::bad_alloc` go through `throwFailure` (out-of-memory text → `AiOutOfMemory`). `deviceGateKey` returns `"cpu"` and `devices()` returns {CPU}. `detectedProviders()` gives `"OpenVINO <ov::get_openvino_version()> CPU (<ov::device::full_name>)"`. Obeys "AI Enabled" like `ncnn()`.
  - verify: the Engine compiles and links at the remote gate; a minimal open-and-run gtest on `identity.onnx` in `Tests/Ai/OpenVinoBackend_Test.cpp` passes there (P4.T1 extends it).
  - size: L

- [x] M773.P3.T2 — Route models and devices to OpenVINO
  - files: `Engine/Ai/InferenceSession.h`/`.cpp` (`formatFor`, `AiSessionOptions::forModel`), `Engine/Ai/InferenceBackend.cpp` (`forModel` ~225), `Engine/Ai/NcnnBackend.cpp` (`deviceLabel`/`vendorOf`/`wantsGpu` ~98-160), `Engine/Ai/OrtBackend.cpp`/`OrtLoader.cpp` (drop the OpenVINO EP), `Global/Enums.h` (drop `eAiDeviceOpenvino`), `Engine/Settings.cpp`/`.h` (`kAiDeviceIDs` ~538, entries and tooltips ~553-621, `refreshAiDetectedProviders` ~631, `resolveAiDevice` ~4332), `Engine/RotoObjectSelect.cpp`, `Engine/Ai/README.md`
  - approach: `formatFor(entry, options)` picks ncnn when the entry has an ncnn package and ncnn's `runGpu(options)` finds a GPU. Otherwise it picks onnx. `forModel(path, options)` sends `.ncnn.param` to ncnn. It sends `.onnx` to OpenVINO, except under CUDA/MIGraphX/ROCm, where it goes to ORT as an interim until M774. Remove the `openvino` id: unknown stored values and `NATRON_AI_DEVICE=openvino` read as Auto. Rewrite the CPU, Auto, AI Threads and Detected Providers tooltips so CPU says OpenVINO. The providers label lists ORT, ncnn and OpenVINO.
  - verify: updated `AiSettings_Test` (device ids, `openvino` → Auto) and `InferenceSession_Test` (formatFor and backend choice per device) pass at the remote gate. `grep -rn eAiDeviceOpenvino Engine Gui Global Tests` is empty.
  - size: L

## Phase 773.4: Tests and measurement

- [x] M773.P4.T1 — OpenVINO backend gtests
  - files: `Tests/Ai/OpenVinoBackend_Test.cpp`, `Tests/CMakeLists.txt` (~255), `Tests/Ai/AiTestSupport.h`
  - approach: on `Tests/fixtures/ai/` ONNX fixtures, check that identity and scale2 match exactly or within 1e-6, and that identity-fp16 accepts f16. Two tile sizes through `TiledInference` on one session (dynamic shapes, no reopen). Concurrent `run()` from 4 threads on one session gives the same results. `slow-loop.onnx` aborted after 50 ms returns `AiAborted` in < 1 s. A model on the `"cpu"` gate under DeviceLock. "AI Enabled" off makes it unavailable. Old gtest only: `INSTANTIATE_TEST_CASE_P`, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: the gate's ctest lists OpenVinoBackend_Test passing. Count FAILED lines, not PASSED.
  - size: M

- [x] M773.P4.T2 — GUI check of the AI nodes on OpenVINO
  - files: `Tests/gui/m773_openvino_nodes.py` (new, modelled on `Tests/gui/m772_ncnn_nodes.py`)
  - approach: with AI Device = CPU, run NeuralDenoise, NeuralUpscale, RawNeuralDenoise, VectorGenerator (neural) and Roto Object Select with downloaded models. Each must render non-trivial output (no NaN/Inf, not all zero, not flat). Check that the Preferences menu has no OpenVINO entry, that "AI Detected Providers" names OpenVINO, and that the error log has no ORT/OpenVINO failures. Cancel a render mid-inference and confirm the node goes idle within 2 s.
  - verify: remote `build.sh ... --gui "Tests/gui/m773_openvino_nodes.py Tests/gui/m772_ncnn_nodes.py"`: both pass.
  - size: M

- [x] M773.P4.T3 — VM A/B of ORT CPU against OpenVINO in the app
  - files: `tools/bench/ai/ai-cpu-ab.sh`, `tools/bench/ai/ai_cpu_bench.py`, `tools/bench/ai/ai_cpu_report.py` (kept as reusable tooling, review finding 16); numbers into `## Decisions`
  - approach: one cloud VM (cloud-gpu skill, `--stage` the two AppImages and a small project per node, one VM at a time, queued through `build/vast-logs/vm-queue.sh` under the host rent lock). NatronRenderer renders each AI node with AI Device = CPU, comparing the main AppImage (ORT) with the gate AppImage (OpenVINO), in one sitting with medians of 3. Trim to the ~30 min budget. Informational, no timing gate; a ratio well below the spike's 1.1–3× points at a session-option mismatch to fix.
  - verify: the table is recorded in Decisions and sent to the user; the VM is down (`orphans` empty).
  - size: M

**Verification gate:** remote `tools/ci/remote/build.sh fast --tests --appimage --gui "Tests/gui/m773_openvino_nodes.py Tests/gui/m772_ncnn_nodes.py"` is green. Ai tests pass, including OpenVinoBackend_Test, ModelRegistry_Test, AiSettings_Test and InferenceSession_Test, and `test-model-cli.sh` passes. The extracted AppImage holds libopenvino, the CPU plugin and the ONNX/IR frontends in one directory, one `libtbb.so.12`, and OpenVINO's LICENSE and notices, and runs CPU inference with `LD_LIBRARY_PATH` unset. The P4.T3 table is recorded. PR CI is green. UAT happens at F49 - ncnn Inference Switch's ship.

## Decisions

- 2026-12-07 — Elaborated by an opus consultant after the claim (stub was blocked only on M772 - ncnn Inference Backend, merged into the Feature branch as 4de0ae9f1e).
- 2026-12-07 — Read `.onnx` directly, no IR packages: the spike ran every manifest `.onnx` on OpenVINO 2026.5 at ≤ 4e-5 parity. IR would add a conversion script, a second hosted copy and a sha256 set per model for a load-time gain only. The IR frontend is still built (small) in case caching is wanted later.
- 2026-12-07 — Build from source at the pinned tag rather than the official archive: the archive ships its own `libtbb.so.12`, which collides with the image's oneTBB that USD, OpenVDB and MoonRay load (one soname, one file). The source build also drops GPU/NPU plugins and unused frontends and matches the image toolchain. Shared, not static: the plugins are dlopened by design, and a static OpenVINO would pull oneDNN, protobuf and pugixml symbols into the Engine. Apache-2.0 is compatible with GPLv3; source URL and licence are recorded in fetch-assets.sh.
- 2026-12-07 — CPU means OpenVINO, and the ORT-era `openvino` choice (ORT's OpenVINO EP for Intel CPU/GPU) is removed: ncnn Vulkan covers Intel GPUs, and two menu entries for one engine would only confuse. Auto picks ncnn Vulkan when the model has an ncnn package and Natron computes on a hardware GPU, and OpenVINO otherwise. ncnn CPU survives only as the Vulkan-failure fallback.
- 2026-12-07 — Manifest schema 3 with per-format packages, `onnx` required: CPU must always work, and after M804–M806 every model will have both forms. Schema 2 is not read (no backward compat).
- 2026-12-07 — f32 inference precision always, LATENCY with 1 stream and no pinning, mid-run cancel through `InferRequest::cancel()`: accuracy first (bf16 default on AMX/AVX512-BF16 CPUs would break parity), cores stay shared with render threads, and OpenVINO, unlike ncnn, can stop a running request.
- 2026-12-07 — Sibling boundaries (filed to the inbox for M774 - Remove ONNX Runtime and M806 - ncnn Flow Model Re-export): M774 keeps the `.onnx` test fixtures and `make-test-models.py`'s ONNX output that OpenVINO tests use, reduces devices to Auto/CPU/Vulkan and only removes the ORT interim branch in `forModel`; M806 writes both `packages.onnx` and `packages.ncnn` per re-exported model in schema 3.
- 2026-12-07 — Verify steps reworded to the remote gate: this session has no Docker, so syntax-check verifies become gate builds; P3.T1 gets a minimal gtest so its verify doesn't wait on P4.T1.
- 2026-12-07 — Model download fetches both formats (user): ONNX and ncnn together, about 2× disk (SegNext ~0.85 GB), so switching AI Device never needs a download and a Vulkan failure falls back to the faster OpenVINO CPU path.
- 2026-12-07 — OpenVINO honours `cancel()` only between graph nodes; a `Loop` node (its whole body) runs to completion, so abort latency is the longest node on one tile. The OpenVINO abort test uses `slow-chain.onnx` (1000 chained MatMuls, cancels within ~15 ms); `slow-loop.onnx` stays for the ONNX Runtime tests until M774 - Remove ONNX Runtime. A run is not abandoned on abort (inputs alias the caller's memory and a dropped request would keep the cores busy). SEA-RAFT's `iterations` input may be a Loop: raised for M806 - ncnn Flow Model Re-export via the inbox.
- 2026-12-07 — First full build (f1bd7d0676): compiles, links and packages with OpenVINO; m772/m204/m205 GUI pass. Fixed: the abort test hang (above), the ncnn OOM fallback test (AI must be enabled for the Preferences ncnn backend), the downloader test (format now follows formatFor), and the GUI cancel check (its CPU window never refreshed after the change).
- 2026-12-07 — Gate run 47903975590 (782d589d9c) green: ctest 1321/1321 (OpenVinoBackend_Test, AiSettings, InferenceSession, ModelRegistry, ModelDownloader included), GUI m773_openvino_nodes 180/180, m772 237/237, m204, m205; AppImage with OpenVINO packaged. Cancel: an invalidating edit used to let the oldest viewer render run AI inference to completion (5.6 s on the runner) because AI nodes never learned of the held edit; NeuralUpscale, NeuralDenoise, RawNeuralDenoise and VectorGenerator now use LoopEndCooks (as loop ends do), so OpenVINO sees the abort within 5 ms — idle 0.95 s after the edit on the runner. This affected ncnn and ORT too.
- 2026-12-07 — Review round 1 on PR #616 (Claude opus; Codex out of quota): 18 findings (3 medium): format probing moved off the GUI thread and cached, the resolved engine/format joined the AI nodes' cache hashes, the edit-abort check now fires only on a real edit since the render started (LoopEndCooks also stops aborting loop ends on a no-op dirty mark), a CMake TBB version check; 16 fixed by amending P4.T3 (bench scripts kept); 5 deferred to M806 via the inbox (route the Segmentation decoder with its encoder once mask models gain ncnn packages).
- 2026-12-07 — P4.T3 A/B (9f71aa4515; VM cloud-gpu-20261207T205915Z, 9-core Xeon E5-2673 v4, AI Threads 0; before = F11 ship AppImage 17c4628b74 on ONNX Runtime CPU, after = 782d589d9c on OpenVINO; medians of 3 after a warm-up): NeuralDenoise 1.63 → 1.31 s (1.24x), NeuralUpscale bsrgan-x4 96 px 6.72 → 5.88 s (1.14x), bsrgan-x2 26.0 → 20.4 s (1.28x), RawNeuralDenoise 0.38 → 0.36 s (1.07x), VectorGenerator SEA-RAFT 384x256 1.22 → 1.10 s (1.11x). Within the spike's 1.1-3x at its low end, so no session-option mismatch. Posted on PR #616.
- 2026-12-08 — Merged into feature/f49-ncnn-inference-switch as ae0ba69881 (PR #616, PR CI 47929344371 green); main merged into the Feature branch after (1b3aeba2de).
