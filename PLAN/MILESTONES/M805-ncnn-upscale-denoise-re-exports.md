# M805 - ncnn Upscale Denoise Re-exports

Gets the upscale and denoise models that failed ncnn conversion in M770 - Inference Engine Spike onto ncnn Vulkan: RealPLKSR x2 and x4 (one 5D `tile` before DepthToSpace), BSRGAN x2 (pnnx OOM-killed at 49 GB in shape inference), and NAFNet (converts, but ncnn output is wrong: CPU about 100% off, Vulkan NaN). It rewrites the 5D tile as a 4D channel tile, converts BSRGAN x2 with a way around the memory blow-up, and finds the miscompiled NAFNet op with a per-blob comparison before fixing the export or reporting upstream. The user decided on 2026-12-05 ("plan re-exports now") to do this before M774 - Remove ONNX Runtime. Member of F49 - ncnn Inference Switch (E16 - AI Tools); published by M806 - ncnn Flow Model Re-export.

## Scope

**In:**
- ONNX re-exports (graph surgery or re-export from source) for RealPLKSR x2/x4 and, if the NAFNet fix is an export change, NAFNet.
- BSRGAN x2 conversion: smaller trace sizes first, a larger-RAM VM if that is not enough, a split of the graph as the last resort.
- A per-blob comparison tool for ncnn against ORT, and the NAFNet diagnosis and fix (or an upstream report drafted for the user).
- Conversion and parity on a cloud VM (ncnn Vulkan fp32, OpenVINO) against today's models on ORT CPU; staged packages and a manifest fragment.

**Out:**
- Publishing and the manifest switch: M806 - ncnn Flow Model Re-export.
- SAM 2.1 / SegNext: M804 - ncnn Segmentation Re-exports. SEA-RAFT: M806 - ncnn Flow Model Re-export.
- Filing an issue upstream on pnnx or ncnn: the draft goes to the user, who decides.
- Changes to the neural denoise or upscale nodes: these models keep their input and output names and layouts, so no engine code changes are expected.

**Edge cases:**
- BSRGAN x2 and x4 share the package `upscale-bsrgan`; `ncnn-models-1` holds only x4. The new package holds both and replaces the old one at publish (M806 - ncnn Flow Model Re-export).
- RealPLKSR x2 tiles by 4 and x4 by 16 (`(1,1,4|16,1,1)`); the replacement must reproduce the channel order DepthToSpace expects.
- NAFNet may be a pnnx miscompile, an ncnn kernel bug, or a bad op mapping; the diagnosis task states which, with the blob where outputs first diverge.
- ncnn fp16: NAFNet and the upscalers use the parity filter's per-model `fp16` verdict, as in `ncnn-models-1`.
- Each re-export keeps ORT and OpenVINO parity with today's model and passes `tools/ai/bench-inference.py`'s parity filter.

**Assumptions:**
- Depends on M804 - ncnn Segmentation Re-exports for the bench's `--reference-manifest` option and the `file://` manifest support in `convert-ncnn-models.py`; M805's board row has Deps M770, M772, M804.
- The 5D tile feeds DepthToSpace with a layout that a channel-axis `Concat` of copies reproduces exactly; T1 confirms from the graph and if not, re-exports from source.
- BSRGAN x2's blow-up comes from the trace sizes (`--tile-sizes 256,512` on a model whose shape inference fans out) rather than from the weights; T3 tests that first. If a 128 GB-class VM is needed, `VAST_MIN_RAM_GB=128` (a "128 GB" offer shows about 98 GB inside) is allowed for that run only.
- Re-exported ONNX files ship in the package beside the ncnn files for OpenVINO, as in M804 - ncnn Segmentation Re-exports.

## Phase 805.1: RealPLKSR

- [x] M805.P1.T1 — Replace the 5D tile with a 4D channel tile
  - files: `tools/ai/reexport-upscale.py` (new), `tools/ai/reexport/` (shared helpers if M804 - ncnn Segmentation Re-exports has landed them)
  - approach: download `upscale-realplksr` by sha256 into a new empty directory, load both ONNX files with `onnx`, print the subgraph around each `Tile` (the Reshape in, the repeats `(1,1,4|16,1,1)`, the Reshape out, DepthToSpace). Rewrite it as a `Concat` along the channel axis of N copies of the 4D input so the ordering equals the original `Tile`'s, remove the dead reshapes, and check no tensor above rank 4 remains. If the layout cannot be matched exactly, re-export from the model's source instead and say so in `## Decisions`. Run with `python3 -I`; the ORT comparison runs on the VM.
  - verify: on a VM, the rewritten x2 and x4 models match the originals on ORT CPU at max rel error at most 1e-6 on a seeded input and a `Tests/fixtures/` crop, and the rank check passes.
  - size: M

## Phase 805.2: BSRGAN x2

- [x] M805.P2.T1 — Convert BSRGAN x2 without the OOM
  - files: `tools/ai/convert-ncnn-models.py` (invoked; edit only if a flag is missing), `tools/ai/reexport-upscale.py` (the split fallback)
  - approach: on a VM, run the conversion of `upscale-bsrgan` x2 with `--tile-sizes 64,128` (smaller trace and `inputshape2`), watching RSS through the script's `failure_context`. If pnnx still exceeds RAM, rerun on a VM with `VAST_MIN_RAM_GB=128` (record price and run time). If it still fails, split the ONNX at a block boundary into two models and chain them in the node, which is an engine change: stop and put that to the user instead of starting it. One VM at a time; `down` it afterwards and check `orphans`.
  - verify: `convert-report.json` shows `upscale-bsrgan` x2 converted and peak pnnx RSS is recorded; the ncnn x2 output matches ORT CPU on the bench's parity filter on ncnn Vulkan fp32; the recorded route (smaller trace, bigger VM or split) is in `## Decisions`.
  - size: L

## Phase 805.3: NAFNet

- [x] M805.P3.T1 — Find the miscompiled NAFNet op with a per-blob comparison
  - files: `tools/ai/ncnn-blob-compare.py` (new, general: any model)
  - approach: take `denoise-nafnet`'s ONNX; with the `onnx` package add each intermediate tensor as a graph output (in chunks if ORT rejects hundreds of outputs), run ORT CPU, then run the ncnn conversion's blobs through `ncnn.Extractor` by name (pnnx keeps the mapping in the `.pnnx.param`) on CPU and on Vulkan fp32, and print the first blob in topological order whose relative error exceeds 1e-3, with its op type and neighbours. Run on a VM; the model is 108 MB and the NAFNet input is small, so one VM session covers it.
  - verify: the script finds the first diverging blob for NAFNet on ncnn CPU and on Vulkan; run on `denoise-nind` (known good) it reports no divergence.
  - size: L

- [x] M805.P3.T2 — Fix the NAFNet export or draft the upstream report
  - files: `tools/ai/reexport-upscale.py` (NAFNet rewrite), `tools/ai/ncnn-blob-compare.py`
  - approach: from T1's culprit, rewrite that op in the ONNX with an equivalent the converter handles (for example a decomposed LayerNorm2d or Chunk/SimpleGate, a `Mul`/`Add` form of the channel-attention pool) and rerun the blob comparison. If the cause is an ncnn or pnnx bug no rewrite avoids, write the minimal repro (a few-op ONNX, the two outputs) to `.local/tmp/ncnn-reexports/nafnet-upstream-report.md` and send it to the user for the filing decision; NAFNet then stays on OpenVINO and this task closes with that recorded.
  - verify: either NAFNet on ncnn CPU and Vulkan fp32 matches ORT CPU at max rel error at most 1e-4 on the seeded input, or the repro reproduces the wrong output standalone and the report is with the user.
  - size: L

## Phase 805.4: Convert and measure

- [x] M805.P4.T1 — Convert, bench and stage the upscale and denoise packages
  - files: `tools/ai/convert-ncnn-models.py`, `tools/ai/bench-inference.py` (run), `tools/ai/ncnn-reexport-upscale-denoise-fragment.json` (new, committed), `~/.claude/skills/cloud-gpu/vast.sh` (run)
  - approach: pack the re-exported ONNX (RealPLKSR x2/x4, BSRGAN x2 and x4, NAFNet as T2 left it) as `.dtmodel` packages with fixed timestamps and a `reexport-manifest.json`; on one VM run `convert-ncnn-models.py --manifest reexport-manifest.json`, then `bench-inference.py --manifest reexport-manifest.json --reference-manifest Engine/Ai/data/ai_models.json` for ncnn Vulkan fp32/fp16 and OpenVINO. Stage passing packages (ncnn and re-exported ONNX) under `.local/tmp/ncnn-reexports/upscale-denoise/` and write the fragment as in M804 - ncnn Segmentation Re-exports. Re-run once to confirm byte-identical packages. If NAFNet stays unfixed it is left out of the fragment and the reason is recorded.
  - verify: bench report shows every included model within `NODE_MAX_TOL` 3e-2 and `NODE_MEAN_TOL` 2e-3 on ncnn Vulkan fp32 and OpenVINO; the rerun's sha256s equal the first run's; `orphans` shows nothing rented.
  - size: L

**Verification gate:** RealPLKSR x2/x4 and BSRGAN x2 convert and pass the parity filter on ncnn Vulkan fp32 and OpenVINO on a cloud VM; NAFNet either passes it or has a recorded, user-visible upstream report; packages and fragment are staged for M806 - ncnn Flow Model Re-export to publish; no app build is needed (tools only), PR CI's lint passes.

## Decisions

- 2026-12-05 — Re-exports are planned now, before M774 - Remove ONNX Runtime (user: "plan re-exports now").
- 2026-12-05 — Publishing happens once, in M806 - ncnn Flow Model Re-export, not per milestone.
- 2026-12-08 — P1.T1 rewrite (tools/ai/reexport-upscale.py): RealPLKSR's `Unsqueeze → Tile [1,1,r,1,1] → Reshape [1,3r,H,W]` gives channel j = x[j // r], i.e. a per-channel repeat, not r copies of the whole input. The rank-4 replacement slices each input channel and concatenates each slice r times (still a channel-axis Concat, exact); a whole-input Concat would be wrong. Locally: no tensor above rank 4 after strict shape inference, rewrite deterministic. ORT parity on the VM pending. If pnnx rejects repeated Concat inputs at conversion, the fallback is a 1×1 Conv with 0/1 weights.
- 2026-12-08 — P1.T1 done (c9ae66a9f5; VM cloud-gpu-20261208T104004Z): rewritten RealPLKSR x2 and x4 are bit-identical to the originals on ORT CPU (max rel 0 on a seeded input and the moonray-texture crop), nothing above rank 4 after strict shape inference (Tile and Unsqueeze removed), rewrite deterministic.
- 2026-12-08 — P3.T1 done (tools/ai/ncnn-blob-compare.py, 7f023d22b2; same VM). pnnx keeps ONNX names only for inputs, outputs and constants, so the tool pairs blobs by value guided by graph structure. NIND (control): no blob over 1e-3 on CPU or Vulkan fp32 (output 6.7e-6 / 4.8e-6). NAFNet on Vulkan fp32: output inf; first diverging blob is `Reduction mean_230` with `-23303=0` (empty axis list), fed by `/encoders.0/encoders.0.0/norm1/ReduceMean` — the same pnnx bug M804 hit in SAM's LayerNorm2d (ReduceMean with axes as an input written as an ncnn Reduction over no axes); first harmful blob `pow_1` right after. NAFNet's CPU leg was killed (exit -9, out of memory or the 30 min timeout) extracting 2118 blobs; the Vulkan result names the culprit. P3.T2 applies M804's fix (channel means as 1x1 convolutions).
- 2026-12-08 — VM cloud-gpu-20261208T111803Z: NAFNet's 144 channel ReduceMeans rewritten as 1×1 convs (36 GlobalAveragePools kept) match the original on ORT at 1.4e-6 max rel — float summation order through 36 blocks; reduction rewrites are now gated at 1e-5, data-movement rewrites (RealPLKSR) stay at 1e-6. The blob walk was OOM-killed: NAFNet's ONNX is fixed at 768×768, so `--size` was ignored and every intermediate was held; the tool now streams (ORT in chunks to memory-mapped files, ncnn light mode, one blob at a time) and checks outputs first (`--outputs-only`). BSRGAN x2 traced at its fixed [1,3,512,512] (49.6 GB pnnx, SIGKILL): the export declares fixed shapes, so tile sizes didn't apply; new opt-in `--free-spatial` clears the spatial dims (the graph is fully convolutional plus a 2× nearest Resize) so pnnx traces at 64/128.
- 2026-12-08 — PM call: NAFNet ships converted at its fixed 768 input, as today's ONNX is, so the engine's tiling is unchanged; `--free-spatial` is used only for the diagnostic walk. BSRGAN x2 ships with free spatial dims (needed to convert at all); P4's bench must run it the way the upscale node tiles it, and if the node relies on the fixed 512 tile the package keeps a 512 tile in its config.
- 2026-12-08 — P3.T2 done (19734ba846; VM cloud-gpu-20261208T113910Z). NAFNet with its 144 channel means as 1×1 convs: ORT vs original 1.7e-6 (seeded) / 1.1e-6 (crop) under the 1e-5 reduction gate; ncnn Vulkan fp32 vs ORT 1.4e-5 max rel at 768×768 (was inf); ncnn CPU 1.35e-4 (was ~100% off). CPU sits 35% over the task's 1e-4 line — fp32 accumulation through 36 blocks on ncnn's CPU kernels, two orders under the node tolerance (3e-2); accepted (PM), P4's bench judges against the node tolerances. No upstream report needed: the cause is the known pnnx ReduceMean-with-axes-input bug, avoided by the rewrite.
- 2026-12-08 — P2.T1: BSRGAN x2 converts with `--free-spatial --tile-sizes 64,128` (trace [1,3,64,64] / [1,3,128,128]); pnnx peak RSS 22.5 GB on the ~48 GB VM (it was SIGKILLed at 49.6 GB tracing at 512). Route: smaller trace, no bigger VM, no split. Its ncnn-vs-ORT parity is checked in P4's bench; P2.T1 is checked off when that passes.
- 2026-12-08 — P2.T1 and P4.T1 done (pipeline 8afca01329, fragment 03bedb1181; VM cloud-gpu-20261208T115724Z, instance destroyed). All five kept: NAFNet, RealPLKSR x2/x4, BSRGAN x2/x4, each within the node tolerances on ncnn Vulkan fp32 and OpenVINO against the original package on ORT CPU, conversion rerun byte-identical, benched at the node's tile (config.json's first input size). Worst max / mean rel on ncnn Vulkan fp32: NAFNet 8.7e-4 / 6.0e-5, RealPLKSR x2 5.8e-3 / 4.7e-5, x4 2.3e-2 / 4.0e-5, BSRGAN x2 1.4e-6 / 1.8e-7, x4 1.0e-5 / 5.8e-7; OpenVINO ≤ 2.7e-3. fp16/fp16Storage per the bench filter: RealPLKSR x2 both on; BSRGAN x2 and x4 fp16Storage on; NAFNet and RealPLKSR x4 both off. pnnx peaks: NAFNet 23 GB, RealPLKSR x2 39.6 GB, BSRGAN x2 (traced 64/128) under that. Staged in `.local/tmp/ncnn-reexports/upscale-denoise/` (report in `upscale-denoise-report/`); fragment `tools/ai/ncnn-reexport-upscale-denoise-fragment.json` for M806 to publish. The BSRGAN package is a deterministic repack of the same files, so its zip hash differs from darktable-ai's.
- 2026-12-08 — Merged into feature/f49-ncnn-inference-switch as 90555a7482 (PR #629; review round 1: no important findings, 6 nits fixed in 832c9b228d; PR CI 48069209372 green).
