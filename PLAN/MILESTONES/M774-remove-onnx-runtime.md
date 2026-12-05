# M774 - Remove ONNX Runtime

Deletes ONNX Runtime from the tree once M772 - ncnn Inference Backend runs every model: the ORT backend, `OrtLoader`, its Preferences knobs, the asset fetch, the bundle staging, `tools/ai/install-ort-gpu.sh`, the ORT-only tests and the `.onnx` test fixtures. No backward compatibility. Member of F49 - ncnn Inference Switch, so main never carries ORT and ncnn side by side.

## Scope

**In:**
- Engine: `Engine/Ai/OrtLoader.*`, `Engine/Ai/OrtBackend.cpp`, ORT EP code and ORT-only `AiDeviceEnum` values (CUDA, MIGraphX, ROCm, and OpenVINO unless M773 - OpenVINO CPU Backend reuses the value).
- Settings: `aiOrtLibraryPath` and ORT provider detection text; device choices reduce to Auto, CPU, Vulkan (+ OpenVINO CPU if M773 lands).
- Build: the ORT block and pins in `fetch-assets.sh`, `NATRON_ONNXRUNTIME_ROOT` and `onnxruntime::headers` in `CMakeLists.txt`, `NATRON_TESTS_ONNXRUNTIME_DIR`, `build/assets/onnxruntime` in every workflow cache path, the ORT block in `stage-bundle.sh`.
- Tools/tests/docs: `tools/ai/install-ort-gpu.sh`, `OrtLoader_Test`, `OrtTelemetry_Test` (replaced by an equivalent no-network check for ncnn only if ncnn makes network calls — it does not, so delete), the `.onnx` fixtures and the ORT branches of `make-test-models.py`, ORT sections of `Engine/Ai/README.md` and user docs.

**Out:**
- `tools/ai/export-flow-model.py` and `convert-ncnn-models.py` keep using the `onnx`/ORT Python packages for conversion: that is tooling, not the app.
- Projects saved with an ORT device preference: no backward compat; an unknown stored device reads as Auto.

## Phase 774.1: Remove

- [ ] M774.P1.T1 — Remove ORT from the engine and Preferences
  - files: `Engine/Ai/OrtLoader.h`/`.cpp`, `Engine/Ai/OrtBackend.cpp`, `Engine/Ai/InferenceBackend.cpp`, `Engine/Ai/InferenceSession.cpp`, `Global/Enums.h`, `Engine/Settings.cpp`/`.h`, `Gui/AiModelsPage.cpp`, `Engine/CMakeLists.txt`
  - approach: delete the ORT backend and loader; ncnn becomes the only backend (keep the `InferenceBackend` interface — M773 may add OpenVINO). Remove ORT-only enum values and their knob entries; `resolveAiDevice` maps any unknown stored value to Auto. Remove `aiOrtLibraryPath`. `grep -rn -i "onnx\|\bort\b\|OrtLoader" Engine Gui Global` must then list nothing but comments that are wrong and get fixed.
  - verify: the grep; syntax-check on touched TUs.
  - size: M

- [ ] M774.P1.T2 — Remove ORT from the build, bundle and CI caches
  - files: `tools/ci/local/fetch-assets.sh`, `CMakeLists.txt` (~143-152), `Tests/CMakeLists.txt` (~430), `tools/release/stage-bundle.sh` (~535-547), `.github/workflows/{ci,nightly,release,remote-build}.yml`, `tools/ai/install-ort-gpu.sh` (delete)
  - approach: delete the ORT pins, stamp, unpack block and `--check-pins` entry; delete the CMake root/target and test dir variable; delete the staging block; drop `build/assets/onnxruntime` from every cache `path:` list. If M775 - Build Download Mirror is on main, drop ORT's entry from its pins file too.
  - verify: `grep -rn -i onnxruntime tools CMakeLists.txt Tests/CMakeLists.txt .github` lists only `tools/ai/` conversion scripts; `bash -n` on the edited scripts.
  - size: M

- [ ] M774.P1.T3 — Remove ORT tests, fixtures and docs
  - files: `Tests/OrtLoader_Test.cpp`, `Tests/OrtTelemetry_Test.cpp`, `Tests/CMakeLists.txt` (test list ~249-259), `Tests/AiTestSupport.h`, `Tests/fixtures/ai/*.onnx` and ORT `.dtmodel` fixtures, `tools/ai/make-test-models.py`, `Engine/Ai/README.md`, user docs mentioning ONNX Runtime (grep `Documentation/`)
  - approach: delete ORT-only tests and fixtures; drop the ORT-generating branches of `make-test-models.py`; rewrite README/doc sections to describe ncnn (devices, model packages), no history narration.
  - verify: `git ls-files Tests | grep -i -e '\.onnx$' -e ortloader -e orttelemetry` is empty; doc build (if the docs CI job exists) passes at the gate.
  - size: M

**Verification gate:** remote `build.sh fast --tests --appimage` green; the AppImage contains no `libonnxruntime*` (`find` in the extracted squashfs); every Ai and Native neural test passes on ncnn; PR CI green. UAT happens at F49 - ncnn Inference Switch's ship.
