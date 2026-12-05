# M770 - Inference Engine Spike

Measures whether ncnn can replace ONNX Runtime (ORT) for every E16 - AI Tools model, and whether OpenVINO is needed as well. Each of the 13 models in `Engine/Ai/data/ai_models.json` is converted from its pinned upstream `.onnx` to ncnn `.param`/`.bin` with pnnx. Each conversion is checked for parity against today's ORT CPU output, and timed on ncnn CPU, ncnn Vulkan, OpenVINO CPU and ORT CPU. The deliverables are a report to the user, the conversion script M772 - ncnn Inference Backend reuses, and the converted packages published to `charlesangus/natron-models`. No engine code changes.

## Scope

**In:**
- `tools/ai/convert-ncnn-models.py`: downloads each manifest package by sha256 into a new empty directory, converts every `.onnx` in it with a pinned pnnx release, and writes one `.dtmodel`-style zip per package holding the `.param`/`.bin` files plus the upstream licence/README.
- `tools/ai/bench-inference.py` (or a small C++ bench under `tools/ai/`): parity and timing for each model across the four engines on the same inputs.
- A report (markdown, sent to the user and kept in this file's `## Decisions` summary): per model, whether it converted, max abs/rel error vs ORT CPU, and median runtimes per engine on the dev host (N100) and, if available, the GPU host.
- Publishing the converted packages as release assets on `charlesangus/natron-models`, tag `ncnn-models-1`, with sha256 and size recorded for M772 - ncnn Inference Backend's manifest.

**Out:**
- Any change under `Engine/`, `Gui/` or `CMakeLists.txt`: M771 - Inference Backend Interface and M772 - ncnn Inference Backend.
- Building ncnn into the app or into `fetch-assets.sh`: M772 - ncnn Inference Backend. The spike uses pip wheels (`ncnn`, `pnnx`, `openvino`, `onnxruntime`) in a throwaway venv.
- Deciding on OpenVINO: the user decides from the report (M773 - OpenVINO CPU Backend stays a stub until then).

**Edge cases:**
- A model pnnx cannot convert, or that converts with an op ncnn lacks: listed in the report with the failing op, for the user's call before M774 - Remove ONNX Runtime. It is not worked around here.
- fp16: ncnn Vulkan defaults to fp16 storage/arithmetic; parity is measured both with fp16 on and with `opt.use_fp16_* = false`, and the report says which each model needs.
- Dynamic input sizes: the tiler feeds varying tile sizes; each model is run at two tile sizes (e.g. 256 and 512, or the model's fixed 1024 long edge for SAM/SegNext encoders) to show ncnn handles shape changes without re-conversion.
- SEA-RAFT is exported by `tools/ai/export-flow-model.py` and hosted on `natron-models` already; convert from that `.onnx`.

**Assumptions:**
- pnnx accepts ONNX input directly (`pnnx model.onnx inputshape=...`) for these models; if not, the report says which needed a TorchScript re-export and where its source lives.
- Vulkan timings on the dev host run on lavapipe or the N100 iGPU; real GPU numbers come from the GPU host or a cloud VM if the user wants them (no timing gate).

## Decisions

- 2026-12-05 — Conversion happens on our side and the converted packages are hosted in `charlesangus/natron-models` (user, grill): users never run pnnx.
- 2026-12-05 — OpenVINO is decided by the user from this report, not by a fixed threshold (user, grill).

- 2026-12-05 — Conversion and benches run on a cloud VM only, never the dev host (user): the N100 can't handle them. The report's numbers come from the VM; no dev-host column.
- 2026-12-05 — First VM run (RTX 3060, Xeon E5-2650 v4): bench compare() hid NaN outputs as 0 error and the converter rejected SEA-RAFT's zip modes; script fixes and a rerun precede the report.

- 2026-12-05 — Spike result (VM run cloud-gpu-20261205T172815Z): ncnn usable for 4 of 13 models (denoise-nind, both rawdenoise fp32-only, upscale-bsrgan-x4). NAFNet converts wrong; SAM/SegNext encoders (5D/6D reshape), SAM/SegNext decoders (eq/where/arange), RealPLKSR (5D tile), SEA-RAFT (pnnx segfault on Loop) don't convert; BSRGAN x2 OOM at 49 GB. ncnn CPU 1.5–3.7× slower than ORT CPU; ncnn Vulkan fp32 6–16× faster; OpenVINO CPU 1.1–3× faster than ORT on all 13 at ≤4e-5. Recommendation sent: OpenVINO yes.

- 2026-12-05 — OpenVINO: yes (user). OpenVINO is the CPU engine, ncnn Vulkan the GPU engine; M773 - OpenVINO CPU Backend goes ahead.
- 2026-12-05 — The 9 models ncnn can't run correctly get re-exports planned now, before M774 - Remove ONNX Runtime (user); filed to the inbox.

- 2026-12-05 — Published ncnn-models-1 on natron-models: denoise-nind, rawdenoise-nind (bayer+linear, fp32 only), upscale-bsrgan (x4 only). Reconversion was byte-identical to the bench run; sha256s in tools/ai/ncnn-manifest-fragment.json (57dfcebf1a).

- 2026-12-05 — PR review round 1 (Claude Opus; Codex quota spent): 15 findings, all fixed in 6f7bd0ab26 — ncnn verdict judged on Vulkan fp32 only, fp16/fp16-storage verdicts per model against the node-test tolerances, outlier-robust mean check, offline `--refilter`, converter error paths and version pins. VM re-bench (cloud-gpu-20261205T202430Z): all four published models kept, fp32-only; packages byte-identical.

## Phase 770.1: Convert

- [x] M770.P1.T1 — Write the ncnn conversion script
  - files: `tools/ai/convert-ncnn-models.py` (new), `tools/ai/README` or `Engine/Ai/README.md` (one short section on running it)
  - approach: read `Engine/Ai/data/ai_models.json`; for each package download its `url` into a fresh empty temp dir, verify `sha256`, unzip with Python's `zipfile` (never execute anything from it), run a pinned pnnx (record version and sha256 of the pnnx binary/wheel at the top of the script) on each `.onnx` with the input shapes the node feeds (read from the model's ONNX graph inputs with the `onnx` package; dynamic axes get a representative shape and pnnx's dynamic `inputshape2` where supported). Package `<package>.ncnn.dtmodel` = zip of `*.ncnn.param`, `*.ncnn.bin`, upstream `LICENSE*`/`README*`. Write `convert-report.json` with per-file status and the pnnx log tail on failure. Run scripts with `python3 -I`.
  - verify: run it in the natron-dev container (or the sandbox if pip works) over the full manifest; every package either produces a zip or a failure entry in `convert-report.json`; re-running on the same pins produces byte-identical `.param` files.
  - size: M

## Phase 770.2: Measure

- [x] M770.P2.T1 — Write the parity and timing bench
  - files: `tools/ai/bench-inference.py` (new)
  - approach: for each converted model, build deterministic inputs (seeded random in the model's expected range, plus one real image crop from `Tests/fixtures/` where the model is image-to-image), run ORT CPU on the original `.onnx` as reference, then ncnn CPU (threads = cores), ncnn Vulkan (fp16 on and off), OpenVINO CPU (`CPU` device, default precision hint and `f32`). Record max abs and max rel error vs reference and the median of N runs after warm-up. Two tile sizes per image model. Emit `bench-report.json` and a markdown table. Keep total runtime inside the bench budget (~30 min on the N100): trim reps and the large SAM variants first.
  - verify: running it on one small model (`denoise-nind`) prints a table with all four engines and a non-zero ORT-vs-ORT self-check error of 0.
  - size: M

- [x] M770.P2.T2 — Run the bench and write the report
  - files: this milestone's `## Decisions` (summary), report markdown under `build/ai-spike/` (not committed)
  - approach: run P2.T1 on the dev host; on the GPU host too if the user offers it (one sitting, one command). Summarise: models that failed to convert (op names), models whose ncnn parity exceeds the tolerance the existing node tests use, ncnn CPU vs ORT CPU vs OpenVINO CPU ratios, ncnn Vulkan speed-up. Send the report to the user with SendUserFile and set `Needs: response` for the OpenVINO decision and any non-converting model.
  - verify: the report covers all 13 manifest models and names a recommendation for OpenVINO yes/no; the user's answer is recorded in `## Decisions`.
  - size: M

## Phase 770.3: Publish

- [x] M770.P3.T1 — Publish the converted packages
  - files: release `ncnn-models-1` on `charlesangus/natron-models` (assets only); `tools/ai/convert-ncnn-models.py` (writes a manifest fragment)
  - approach: after the user's answer, upload every successfully converted `.ncnn.dtmodel` with `gh release upload`; have the script emit `ncnn-manifest-fragment.json` (id, package, files, url, sha256, size, licences copied from the source entry) that M772 - ncnn Inference Backend merges into the manifest. Commit the fragment beside the script.
  - verify: `curl -sIL` each uploaded URL returns 200; `sha256sum` of each downloaded asset equals the fragment's value.
  - size: M

**Verification gate:** every manifest model has a conversion outcome and parity/timing numbers in the report; the user has answered the OpenVINO question (recorded under `## Decisions`); converted packages are downloadable from `natron-models` with sha256s matching the committed fragment. No app build is needed — the diff is tools only — but PR CI's lint must pass.
