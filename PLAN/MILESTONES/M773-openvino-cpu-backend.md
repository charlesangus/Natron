# M773 - OpenVINO CPU Backend

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

An optional second backend for CPU inference, if M770 - Inference Engine Spike shows ncnn's CPU path is too slow on models users run. OpenVINO would back the CPU device (ncnn keeps Vulkan), reading the same ONNX-derived models via OpenVINO IR packages converted on our side, built or fetched by pinned version with sha256, and bundled in the AppImage. Member of F49 - ncnn Inference Switch; cancelled if the user decides against it.

Blocked on: M772 - ncnn Inference Backend's backend selection code, which this extends. (The user chose OpenVINO on 2026-12-05, recorded in M770 - Inference Engine Spike's `## Decisions`.)

Spike notes for elaboration: OpenVINO 2026.5 read every manifest `.onnx` directly, 1.1–3× faster than ORT CPU at ≤4e-5 parity, so IR conversion may be unnecessary — decide at elaboration. The 'matches ncnn CPU' acceptance line should read 'matches ORT CPU' for models ncnn can't run.

Acceptance sketch:
- With OpenVINO chosen, the CPU device runs through OpenVINO and matches ncnn CPU within the node tests' tolerance; the spike's slow models get faster by the margin the report showed.
- OpenVINO libraries (and their plugins) are bundled and relocatable; licences staged.
- Model packages for OpenVINO (IR `.xml`/`.bin`) are converted by a tools/ai script and hosted beside the ncnn ones, sha256-pinned.

## Scope

**Out:**
- GPU inference through OpenVINO: ncnn Vulkan owns GPU (M772 - ncnn Inference Backend).
