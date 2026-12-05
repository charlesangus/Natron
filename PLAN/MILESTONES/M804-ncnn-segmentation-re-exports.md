# M804 - ncnn Segmentation Re-exports

Re-exports the SAM 2.1 (tiny, small, base+) and SegNext object-select models so ncnn Vulkan can run them. M770 - Inference Engine Spike found two blockers in all four: the encoders use 5D/6D reshapes (Hiera window partition, 24/36/60 ops in the three SAM 2.1 encoders; SegNext's `unbind` on a 5D qkv, 20 ops), and the decoders use `eq`/`where`/`logical_not`/`arange`/`to` to mask point labels over a dynamic point count, none of which ncnn has. This milestone rewrites the encoder windowing and qkv split at rank 4 or below, moves prompt encoding out of the decoder into the host with a fixed point count, converts the four packages on a cloud VM, and changes the Natron object-select code to feed the new decoder. The user decided on 2026-12-05 ("plan re-exports now") to do this before M774 - Remove ONNX Runtime. Member of F49 - ncnn Inference Switch (E16 - AI Tools); the converted packages are published by M806 - ncnn Flow Model Re-export.

## Scope

**In:**
- Export scripts under `tools/ai/` that produce re-exported encoders and decoders for the four models, from the same upstream weights as the darktable-ai `release-5.6.0` packages.
- The host-side prompt encoder in `Engine/Ai/Segmentation.cpp`, the fixed point count, and the new decoder input contract (`Segmenter` constructor validation, `decodeLocked`).
- Updated test fixtures and tests for the new decoder signature.
- Conversion with pnnx and the parity bench on a cloud VM, ncnn Vulkan fp32 and OpenVINO, against today's models on ORT CPU.
- Staging the converted packages and a manifest fragment for M806 - ncnn Flow Model Re-export to publish.

**Out:**
- Publishing the `ncnn-models-N` tag and pointing `Engine/Ai/data/ai_models.json` at it: M806 - ncnn Flow Model Re-export, once for all three re-export milestones.
- RealPLKSR, BSRGAN, NAFNet: M805 - ncnn Upscale Denoise Re-exports. SEA-RAFT: M806 - ncnn Flow Model Re-export.
- The OpenVINO backend wiring itself: M773 - OpenVINO CPU Backend (this milestone only checks that the re-exported ONNX runs on OpenVINO at parity).
- Any change to mask refinement or tracing logic (`findPeakPoint`, `cropResizeMask`, `MaskTrace`).

**Edge cases:**
- Box prompts (SAM 2.1 only) are two corner points with their own labels; they take the same fixed slots as clicks.
- More prompts than the fixed count: the host must not silently drop clicks. Either refuse with a clear `AiError` the node shows, or keep the most recent N and say so; T1 records which.
- Padding slots must not change the mask: a decode with k points and N-k padding slots equals the same decode with the original dynamic-count model.
- Mask feedback (`_prevMask`, `has_mask_input`) keeps working across decodes.
- The Segmenter decoder runs on CPU today; the re-exported decoder must still run on whichever backend M772 - ncnn Inference Backend selects for it.
- SegNext returns probabilities and SAM logits; that distinction is unchanged.
- Windowing needs padded sizes in Hiera for non-multiple-of-window feature maps; the rewrite must handle the same pad/crop the original does at 1024 input.
- Each re-export must keep ORT and OpenVINO parity with today's model (it is the new ONNX that OpenVINO reads for these models) and pass `tools/ai/bench-inference.py`'s parity filter.

**Assumptions:**
- darktable-ai's `release-5.6.0` exported these ONNX files from public upstream code (SAM 2.1 and SegNext) with a script we can reproduce; T1 confirms where and pins the commit. If the export cannot be reproduced from source, the encoders are rewritten by ONNX graph surgery on the shipped files instead and T3 says so.
- The fixed point count is 16 (clicks plus box corners plus one padding slot, more than the node's refinement loop adds). T1 may change it after reading how many prompts `Segmenter::segment` can accumulate.
- Re-exported packages carry the re-exported `.onnx` files (for OpenVINO) as well as the ncnn files, plus a small `prompt_encoder` weights file the host reads. M806 - ncnn Flow Model Re-export publishes both forms.
- M805 - ncnn Upscale Denoise Re-exports and M806 - ncnn Flow Model Re-export depend on this milestone's `--reference-manifest` bench option (T7); one cloud VM runs at a time, so the three re-export milestones run in sequence in any case. M804's board row has Deps M770, M771, M772.
- The test fixtures for the ncnn path come from M772 - ncnn Inference Backend; this milestone edits whatever `tools/ai/make-test-models.py` generates for the segmentation decoders there.

## Phase 804.1: Research and probe

- [ ] M804.P1.T1 — Read the four models' graphs and the upstream export, and fix the prompt contract
  - files: `Tests/fixtures/ai/seg-sam-decoder.onnx` and `seg-segnext-decoder.onnx` (synthetic stand-ins, for structure only), the real packages from `Engine/Ai/data/ai_models.json` (`mask-object-sam21-*`, `mask-object-segnext-b2hq`), darktable-ai `release-5.6.0` (`models/mask-object-*` export sources, read through `gh api`), `Engine/Ai/Segmentation.cpp` (~574-650 constructor, ~869-950 `decodeLocked`, ~960-1000 `segment`)
  - approach: download each real package into a new empty directory and inspect the ONNX graphs with the `onnx` package (run with `python3 -I`): list every op of rank above 4 and every `eq/where/logical_not/arange/to` in the decoders with its place in the graph. Locate and pin the upstream export script and checkout commit. Decide and write into this file's `## Decisions`: (1) which decoder tensors the host now supplies (SAM: sparse prompt embeddings from the random-Fourier positional encoding of the points plus the four label embeddings, the not-a-point embedding for padding slots; SegNext: whatever its decoder's point-masking consumes, from the graph), (2) the fixed point count N and the over-N behaviour, (3) the file holding the prompt-encoder weights, (4) the new decoder input names and shapes. No model files or fixtures are committed.
  - verify: the Decisions entry lists, per model, the count of >4D ops (matching the spike's 24/36/60/20 reshapes) and the masking ops, names the pinned upstream commit, and states contract items 1-4 with shapes.
  - size: L

- [ ] M804.P1.T2 — Probe a rank-4 Hiera window block through pnnx on a VM
  - files: `tools/ai/reexport/probe_window_block.py` (new), `tools/ai/convert-ncnn-models.py` (read-only)
  - approach: build one Hiera-style window-attention block in PyTorch at the encoder's real feature size with the window partition and un-partition rewritten at rank 4 or below (for example split the H axis, then the W axis, using only reshape/permute steps whose intermediate tensors stay at four dimensions, with the window count folded into a spatial axis if ncnn's batch of 1 forbids a batch axis), plus the attention's qkv split by `slice` rather than `unbind`. Export to ONNX with fixed shapes, convert with the pinned pnnx, and compare ORT CPU, ncnn Vulkan fp32 and OpenVINO on random input. Run on a cloud VM (cloud-gpu skill; `up`, `setup`, `run --on`, `down`), never the dev host. Record which layout converts and the tolerances reached; if no rank-4 form converts, say which op blocks and stop for the user's decision rather than guessing.
  - verify: the VM run prints max relative error against the unrewritten block for all three engines (target 1e-5 on ncnn Vulkan fp32 and OpenVINO); the layout that worked is recorded in `## Decisions`.
  - size: L

## Phase 804.2: Re-export scripts

- [ ] M804.P2.T1 — Re-export the four encoders at rank 4 or below
  - files: `tools/ai/reexport-segmentation.py` (new, encoder half), `tools/ai/reexport/` (new, shared helpers such as the window rewrite from M804.P1.T2)
  - approach: reproduce the upstream encoder export from the pinned source (T1) with the window partition, un-partition and qkv split patched to the layout T2 proved; keep input/output names and the 1024 input size unchanged so `Segmenter`'s routing by name still matches. Load the same weights the manifest packages were built from (sha256-checked download). Pin torch/onnx versions at the top of the script and write the ONNX with fixed metadata so a second run is byte-identical. Run with `python3 -I`; the export itself runs on the VM (1024 encoders are too heavy for the dev host).
  - verify: on a VM, for each of the four encoders: no tensor above rank 4 in the new graph (`onnx.shape_inference` check in the script), and ORT CPU output matches the original encoder's on a seeded random image and on one `Tests/fixtures/` crop at max rel error at most 1e-4.
  - size: L

- [ ] M804.P2.T2 — Re-export the four decoders with host-supplied prompts
  - files: `tools/ai/reexport-segmentation.py` (decoder half), `tools/ai/reexport/`
  - approach: export each decoder without the label-masking subgraph: it takes the prompt tensors the contract (T1) lists at the fixed N, plus the encoder outputs and the mask-feedback inputs as today. Also write the prompt-encoder weights file and `golden-prompts.json` (for a few point/box sets: the points, labels and the embeddings a reference PyTorch prompt encoder produces) which the host test in M804.P3.T2 reads. Add `prompt_points` and the weights file name to the package's `config.json` attributes (read by `attributeInt` in `Segmentation.cpp`). No `eq/where/logical_not/arange/to` may remain.
  - verify: on a VM, the new decoder with golden-prompt inputs matches the original decoder (dynamic point count) at max rel error at most 1e-4 for 1, 3 and N-1 points and one box; the graph contains none of the five op types.
  - size: L

- [ ] M804.P2.T3 — Pack the re-exported packages deterministically
  - files: `tools/ai/reexport-segmentation.py` (packaging half)
  - approach: write each package as a darktable-ai-style `.dtmodel` zip (re-exported `encoder.onnx`, `decoder.onnx`, the prompt-encoder weights file, `config.json`, upstream licence and README) with fixed timestamps, and a `reexport-manifest.json` in `ai_models.json`'s schema whose `url` is a `file://` path so `convert-ncnn-models.py --manifest` and `bench-inference.py --manifest` accept it. If `download()` in `convert-ncnn-models.py` does not take `file://`, add that as the smallest additive change there.
  - verify: running the script twice on a VM gives byte-identical zips; `python3 -I tools/ai/convert-ncnn-models.py --manifest reexport-manifest.json --models mask-object-sam21-tiny --out <dir>` on the VM reads the package and starts converting.
  - size: M

## Phase 804.3: Host prompt encoding

- [ ] M804.P3.T1 — Encode prompts on the host and feed a fixed point count
  - files: `Engine/Ai/Segmentation.cpp` (constructor ~574-650, `decodeLocked` ~869-950, `segment` ~960-1000, `warmUpDecoder` ~1010), `Engine/Ai/Segmentation.h`, `Engine/Ai/ModelPackage.cpp` if the new file needs registering as a package file
  - approach: add a small prompt-encoder class in `Segmentation.cpp` that loads the weights file named in `config.json` and, for the arch, produces the decoder's prompt tensors from the points (scaled by `enc.scale`) and labels; pad to the fixed `prompt_points` with the contract's padding value and apply the over-N rule from T1. Replace the `nPrompt` input-count check and the `-1` padding point in `decodeLocked` with the new contract; derive input names from the decoder as today. Throw `AiError` with a message for a missing or short weights file. Keep `_mutex` locking and the abort behaviour as they are; the encoder work is O(N) per decode and runs on the calling thread.
  - verify: syntax-check of the touched files in `natron-dev` (`tools/ci/local/syntax-check.py`); a temporary check of the prompt-encoder class against `golden-prompts.json` (M804.P2.T2) in the syntax-checked TU's scratch harness shows embeddings within 1e-6 of the golden ones; the permanent gtest cases come in M804.P3.T2.
  - size: L

- [ ] M804.P3.T2 — Update the segmentation fixtures and tests
  - files: `tools/ai/make-test-models.py` (segmentation decoder generators), `Tests/Ai/Segmentation_Test.cpp`, `Tests/Ai/AiTestSupport.h`, `Tests/fixtures/ai/` (the golden prompts file, kept small)
  - approach: change the synthetic SAM and SegNext decoder fixtures to the new input signature; add gtest cases for (a) host embeddings equal the golden ones, (b) k points with padding give the same mask as the fixture decoder's reference for k points, (c) more than N prompts follows the T1 rule, (d) mask feedback still carries between two decodes. Old signature tests are deleted, not kept (no backward compatibility). Bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, `ASSERT_TRUE(ptr != nullptr)`.
  - verify: syntax-check the test TU; the new cases run in the phase's batch build at the gate; `Tests/gui/m205_object_select.py` is run unchanged at the gate.
  - size: M

## Phase 804.4: Convert and measure

- [ ] M804.P4.T1 — Let the bench compare a re-export against today's model
  - files: `tools/ai/bench-inference.py` (`make_cases` ~189, main ~659, `--manifest`)
  - approach: add `--reference-manifest` (default `Engine/Ai/data/ai_models.json`): the ORT CPU reference for a model id is read from that manifest's original package, while the candidates (ncnn, OpenVINO, ORT on the re-export) come from `--manifest`. For models whose decoder input signature changed, build the reference inputs with the original dynamic point layout and the candidate inputs with the host-encoded layout from `golden-prompts.json`-style encoding, so both see the same prompts. Keep the NaN-visible compare and the parity filter unchanged. M805 - ncnn Upscale Denoise Re-exports and M806 - ncnn Flow Model Re-export use this option unchanged.
  - verify: `bench-inference.py --models denoise-nind --reference-manifest Engine/Ai/data/ai_models.json` on a VM prints the usual table with ORT-vs-ORT error 0; `python3 -I -m py_compile tools/ai/bench-inference.py` locally.
  - size: M

- [ ] M804.P4.T2 — Convert, bench and stage the four re-exported packages on a VM
  - files: `tools/ai/convert-ncnn-models.py`, `tools/ai/bench-inference.py` (run, not edited), `tools/ai/ncnn-reexport-segmentation-fragment.json` (new, committed), `~/.claude/skills/cloud-gpu/vast.sh` (run)
  - approach: one VM (`$V up`, `wait`, `setup`; probe first with the smallest model, then `run --on` the rest; `down` at the end; one VM at a time, check `orphans`). Run T2's export scripts for all four models, `convert-ncnn-models.py --manifest reexport-manifest.json`, then `bench-inference.py --manifest reexport-manifest.json --reference-manifest Engine/Ai/data/ai_models.json` with ncnn Vulkan fp32/fp16 and OpenVINO. Keep only models that pass the parity filter; for SAM, also run the full host path once (encode, decode with a click and a box) through ORT on the original package and through ncnn on the new one, and report mask IoU. Write the converted packages and the re-exported ONNX packages under `.local/tmp/ncnn-reexports/segmentation/`, and the manifest fragment (ids, urls pointing at the future release, sha256, size, licences, per-model `fp16` flags as the filter decides) beside the other fragment. Re-run the conversion once and confirm byte-identical packages.
  - verify: `bench-report.md` shows all four models with ncnn Vulkan fp32 and OpenVINO within the node tolerances (`NODE_MAX_TOL` 3e-2, `NODE_MEAN_TOL` 2e-3) and end-to-end mask IoU at least 0.99 against the original pipeline on the test crop; the rerun's sha256s equal the first run's; `orphans` shows nothing rented.
  - size: L

**Verification gate:** the four re-exported segmentation packages convert and pass `bench-inference.py`'s parity filter on ncnn Vulkan fp32 and OpenVINO on a cloud VM; the host prompt-encoder tests and the updated `Segmentation_Test` cases pass in one batch build on `natron-dev`, with `Tests/gui/m205_object_select.py` unchanged at the remote gate; the staged packages and the committed fragment exist for M806 - ncnn Flow Model Re-export to publish.

## Decisions

- 2026-12-05 — Re-exports are planned now, before M774 - Remove ONNX Runtime, so SAM 2.1 and SegNext reach ncnn Vulkan (user: "plan re-exports now").
- 2026-12-05 — One publish for all three re-export milestones, in M806 - ncnn Flow Model Re-export, to avoid three release tags racing on the same manifest.
