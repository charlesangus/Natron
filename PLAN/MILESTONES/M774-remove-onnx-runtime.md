# M774 - Remove ONNX Runtime

Deletes ONNX Runtime from the tree once M772 - ncnn Inference Backend runs every model: the ORT backend, `OrtLoader`, its Preferences knobs, the asset fetch, the bundle staging, `tools/ai/install-ort-gpu.sh`, the ORT-only tests. The `.onnx` test fixtures stay, because OpenVINO (M773 - OpenVINO CPU Backend) reads `.onnx` directly. No backward compatibility. Member of F49 - ncnn Inference Switch, so main never carries ORT and ncnn side by side.

## Scope

**In:**
- Engine: `Engine/Ai/OrtLoader.*`, `Engine/Ai/OrtBackend.cpp`, ORT EP code and ORT-only `AiDeviceEnum` values (CUDA, MIGraphX, ROCm). `eAiDeviceOpenvino` is not deleted here: M773 - OpenVINO CPU Backend removes it.
- Settings: `aiOrtLibraryPath` and ORT provider detection text; device choices reduce to Auto, CPU, Vulkan (CPU is OpenVINO once M773 - OpenVINO CPU Backend lands).
- Build: the ORT block and pins in `fetch-assets.sh`, `NATRON_ONNXRUNTIME_ROOT` and `onnxruntime::headers` in `CMakeLists.txt`, `NATRON_TESTS_ONNXRUNTIME_DIR`, `build/assets/onnxruntime` in every workflow cache path, the ORT block in `stage-bundle.sh`.
- Tools/tests/docs: `tools/ai/install-ort-gpu.sh`, `OrtLoader_Test`, `OrtTelemetry_Test` (replaced by an equivalent no-network check for ncnn only if ncnn makes network calls — it does not, so delete), the ORT-only code paths of `make-test-models.py` (its ONNX output stays), ORT sections of `Engine/Ai/README.md` and user docs.

**Out:**
- The `.onnx` test fixtures under `Tests/fixtures/ai/` and `tools/ai/make-test-models.py`'s ONNX output: OpenVINO tests use them.
- Deleting `eAiDeviceOpenvino`: M773 - OpenVINO CPU Backend owns it.
- `tools/ai/export-flow-model.py` and `convert-ncnn-models.py` keep using the `onnx`/ORT Python packages for conversion: that is tooling, not the app.
- Projects saved with an ORT device preference: no backward compat; an unknown stored device reads as Auto.

## Phase 774.1: Remove

- [x] M774.P1.T1 — Remove ORT from the engine and Preferences
  - files: `Engine/Ai/OrtLoader.h`/`.cpp`, `Engine/Ai/OrtBackend.cpp`, `Engine/Ai/InferenceBackend.cpp`, `Engine/Ai/InferenceSession.cpp`, `Global/Enums.h`, `Engine/Settings.cpp`/`.h`, `Gui/AiModelsPage.cpp`, `Engine/CMakeLists.txt`
  - approach: delete the ORT backend and loader (OpenVINO has no ORT dependency). In `InferenceBackend.cpp`'s `forModel`, remove only the ORT interim branch; keep the `InferenceBackend` interface and whatever M773 - OpenVINO CPU Backend routes through it. Remove ORT-only enum values (CUDA, MIGraphX, ROCm) and their knob entries, but leave `eAiDeviceOpenvino` to M773, so the AI Device choices end as Auto, CPU, Vulkan; `resolveAiDevice` maps any unknown stored value to Auto. Remove `aiOrtLibraryPath`. `grep -rn -i "onnx\|\bort\b\|OrtLoader" Engine Gui Global` must then list nothing but comments that are wrong and get fixed.
  - verify: the grep; syntax-check on touched TUs.
  - size: M

- [x] M774.P1.T2 — Remove ORT from the build, bundle and CI caches
  - files: `tools/ci/local/fetch-assets.sh`, `CMakeLists.txt` (~143-152), `Tests/CMakeLists.txt` (~430), `tools/release/stage-bundle.sh` (~535-547), `.github/workflows/{ci,nightly,release,remote-build}.yml`, `tools/ai/install-ort-gpu.sh` (delete)
  - approach: delete the ORT pins, stamp, unpack block and `--check-pins` entry; delete the CMake root/target and test dir variable; delete the staging block; drop `build/assets/onnxruntime` from every cache `path:` list. If M775 - Build Download Mirror is on main, drop ORT's entry from its pins file too.
  - verify: `grep -rn -i onnxruntime tools CMakeLists.txt Tests/CMakeLists.txt .github` lists only `tools/ai/` conversion scripts; `bash -n` on the edited scripts.
  - size: M

- [x] M774.P1.T3 — Remove ORT tests, fixtures and docs
  - files: `Tests/OrtLoader_Test.cpp`, `Tests/OrtTelemetry_Test.cpp`, `Tests/CMakeLists.txt` (test list ~249-259), `Tests/AiTestSupport.h`, ORT-only `.dtmodel` fixtures, `tools/ai/make-test-models.py`, `Engine/Ai/README.md`, user docs mentioning ONNX Runtime (grep `Documentation/`)
  - approach: delete ORT-only tests and fixtures, but keep every `.onnx` fixture and `make-test-models.py`'s ONNX output (OpenVINO tests read them); drop only ORT-specific branches of `make-test-models.py`; rewrite README/doc sections to describe ncnn (devices, model packages), no history narration.
  - verify: `git ls-files Tests | grep -i -e ortloader -e orttelemetry` is empty and the `.onnx` fixtures are still tracked; doc build (if the docs CI job exists) passes at the gate.
  - size: M

**Verification gate:** remote `build.sh fast --tests --appimage` green; the AppImage contains no `libonnxruntime*` (`find` in the extracted squashfs); every Ai and Native neural test passes on ncnn; PR CI green. UAT happens at F49 - ncnn Inference Switch's ship.

## Decisions

- 2026-12-07 — Keep the `.onnx` fixtures and `make-test-models.py`'s ONNX output, leave `eAiDeviceOpenvino` to M773, reduce devices to Auto/CPU/Vulkan, and remove only the ORT interim branch in `forModel`: OpenVINO becomes the CPU engine reading `.onnx` directly and has no ORT dependency (inbox, /cat-plan drain).
- 2026-12-09 — Implemented in ed4b73ad61 (verify greps pass; build pending). ONNX packages (SEA-RAFT flow, the segmentation decoder fallback) run on OpenVINO whatever the AI Device; AI Device = Auto, CPU, Vulkan, unknown → Auto. Tests retargeted to OpenVINO/ncnn; deleted: OrtLoader/OrtTelemetry tests, the CUDA-provider fallback test, and the two ORT mid-run abort / thread-share tests (OpenVINO tests already cover abort and CPU queueing). The no-network check now expects OpenVINO loaded (`check-no-network.sh --expect-ai`). Leftovers being removed: the unread AiGraphOptimization setting and the unused slow-loop.onnx fixture; ncnn and OpenVINO licence entries added.
- 2026-12-09 — Merged into feature/f49-ncnn-inference-switch as e19c5e9f94 (PR #643; PR CI green). Also fixed: ncnn SegNext/SAM decoders whose inputs declare no sizes (the published SegNext) threw on Vulkan; SAM's undeclared prev-mask grid now comes from input_size / 4. Review: two important (lost CPU core-sharing coverage, SAM grid), two nits, one pre-existing — all fixed.
