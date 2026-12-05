# M771 - Inference Backend Interface

Today ORT is hidden behind `InferenceSession` except for `OrtLoader`, which leaks: nodes call `OrtLoader::process()` to probe availability (`NeuralDenoise.cpp:814`, `NeuralUpscale.cpp:778`, `VectorGenerator.cpp:659`), `Segmentation.h:154` takes a `shared_ptr<const OrtLoader>`, and `Settings.cpp:55` includes `OrtLoader.h` for the Preferences page. This milestone puts an engine-neutral backend interface between callers and ORT, so M772 - ncnn Inference Backend adds a backend and M774 - Remove ONNX Runtime deletes one without touching any node. Behaviour stays identical: ORT remains the only backend.

## Scope

**In:**
- An `InferenceBackend` abstraction in `Engine/Ai/` (availability + reason, available devices, open a session for a model path and options) with an ORT implementation wrapping today's `OrtLoader` + `InferenceSession` code.
- `InferenceSession` becomes engine-neutral in its header (no `OrtSession`, no `OrtLoader`), with the ORT details moved into an ORT-specific implementation file.
- Every caller outside `Engine/Ai` (the nodes, `Segmentation`, `Settings`, `Gui/AiModelsPage.cpp`, `Engine/Flow/FlowEstimate.h`) goes through the neutral API.
- Tests updated to the new API, same coverage.

**Out:**
- Any second backend: M772 - ncnn Inference Backend.
- Changing Preferences knobs or their names: M772/M774 own the device-list change.
- Model format or manifest changes: M772 - ncnn Inference Backend.

**Edge cases:**
- `AiDeviceEnum` and `providerOrder()` are ORT-EP-shaped (CUDA, MIGraphX, ROCm, OpenVINO); keep the enum as is here and let the backend report which devices it offers, so M772 can add a Vulkan entry without another interface change.
- `deviceGateKey()` serialises runs per physical device; it stays a static on the neutral API, computed by the backend.
- The session cache key currently includes the loader pointer; key it on the backend instance instead.

## Decisions

- 2026-12-05 — PR review round 1 (Claude Opus; Codex quota spent): 6 findings, all fixed in 74143057fa — Preferences provider list restored via `detectedProviders()`, `deviceGateKey` computed by the backend, backend swap under one lock, single AI-disabled check.

## Phase 771.1: Neutral API

- [x] M771.P1.T1 — Introduce the backend interface with an ORT implementation
  - files: `Engine/Ai/InferenceBackend.h`/`.cpp` (new), `Engine/Ai/InferenceSession.h`/`.cpp`, `Engine/Ai/OrtBackend.cpp` (new, ORT parts moved from `InferenceSession.cpp`), `Engine/Ai/OrtLoader.h`/`.cpp`, `Engine/CMakeLists.txt`
  - approach: define `class InferenceBackend` with `static std::shared_ptr<const InferenceBackend> process()` (the configured backend, today always ORT), `bool available() const`, `std::string unavailableReason() const`, `std::vector<AiDeviceEnum> devices() const`, and session creation used by `InferenceSession::open`. Make `InferenceSession` a thin engine-neutral class (pimpl or abstract base with an ORT subclass); `InferenceSession.h` must no longer mention any `Ort*` type. Keep `open()`'s two overloads, replacing the `OrtLoader` parameter with `InferenceBackend`. Keep cache semantics (`kCacheCapacity`, key = path + mtime + options + backend). No behaviour change.
  - verify: `tools/ci/local/syntax-check.py` on the touched TUs; `grep -n "Ort" Engine/Ai/InferenceSession.h` is empty; the existing `InferenceSession`, `TiledInference` and `OrtLoader` tests compile against the new API (updated in P1.T3) at the gate.
  - size: L

- [x] M771.P1.T2 — Move every caller onto the neutral API
  - files: `Engine/Nodes/Filter/NeuralDenoise.cpp`, `Engine/Nodes/Transform/NeuralUpscale.cpp`, `Engine/Nodes/Time/VectorGenerator.cpp`, `Engine/Nodes/Raw/RawNeuralDenoise.cpp`, `Engine/Nodes/Raw/RawDevelop.cpp`, `Engine/Ai/Segmentation.h`/`.cpp`, `Engine/RotoObjectSelect.h`/`.cpp`, `Engine/Flow/FlowEstimate.h`, `Engine/Settings.cpp`, `Gui/AiModelsPage.cpp`
  - approach: replace `OrtLoader::process()` with `InferenceBackend::process()` and its `available()`/`unavailableReason()`; `Segmentation` takes `shared_ptr<const InferenceBackend>`. `Settings.cpp`'s detected-providers text comes from `devices()`; the `aiOrtLibraryPath` knob stays (ORT-specific, removed by M774 - Remove ONNX Runtime) and is passed to the ORT backend only. After this, `grep -rln OrtLoader Engine Gui` lists only `Engine/Ai/OrtLoader.*`, `Engine/Ai/OrtBackend.cpp` and `Engine/Ai/InferenceBackend.cpp`.
  - verify: the grep above; syntax-check on every touched TU.
  - size: M

- [x] M771.P1.T3 — Update the AI tests to the neutral API
  - files: `Tests/AiTestSupport.h`, `Tests/InferenceSession_Test.cpp`, `Tests/TiledInference_Test.cpp`, `Tests/Segmentation_Test.cpp`, `Tests/OpticalFlow_Test.cpp`, `Tests/OrtLoader_Test.cpp`, `Tests/Native/NativeNeuralDenoise_Test.cpp`, `Tests/Native/NativeNeuralUpscale_Test.cpp`, `Tests/Native/NativeRawNeuralDenoise_Test.cpp`, `Tests/Native/NativeVectorGeneratorNeural_Test.cpp` (check exact names with `git ls-files Tests | grep -i -e ai -e neural -e ort -e segment -e flow`)
  - approach: mechanical API update only; `OrtLoader_Test` keeps testing the loader directly. Add one test that `InferenceBackend::process()` reports unavailable with the disabled reason when AI is off in Preferences. Bundled gtest is old: `INSTANTIATE_TEST_CASE_P`, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: syntax-check of the test TUs; the gate's ctest run.
  - size: M

**Verification gate:** remote `build.sh fast --tests` green, including every Ai and Native neural test; `grep -rn "OrtLoader\|onnxruntime_c_api" Engine Gui --include=*.h` lists only `Engine/Ai/OrtLoader.h`; PR CI green.