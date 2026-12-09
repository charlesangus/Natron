# M806 - ncnn Flow Model Re-export

Re-exports SEA-RAFT M so ncnn Vulkan can run it, then publishes every re-exported package from M804 - ncnn Segmentation Re-exports, M805 - ncnn Upscale Denoise Re-exports and this milestone as one `ncnn-models-N` release. M770 - Inference Engine Spike found pnnx segfaults on the ONNX `Loop` that `tools/ai/export-flow-model.py` wraps around the refinement step. This milestone exports the step unrolled at fixed iteration counts instead, and changes the optical-flow node to pick the variant that matches its Quality setting. A fixed count trades the run-time `iterations` input for model size and file count, so the cost is measured against ORT. The user decided on 2026-12-05 ("plan re-exports now") to do this before M774 - Remove ONNX Runtime. Member of F49 - ncnn Inference Switch (E16 - AI Tools).

## Scope

**In:**
- `tools/ai/export-flow-model.py`: an unrolled export at fixed counts (the node uses 2, 4 and 8 for Fast, Medium and Fine, `neuralIterationsForQuality` in `Engine/Flow/FlowEstimate.cpp`).
- The host change that opens the model file matching the Quality knob (`Engine/Nodes/Time/VectorGenerator.cpp`, the `OpticalFlow` caller path).
- Conversion on a cloud VM; parity against today's looped model at the same count on ORT CPU; speed and size measured; the trade-off reported.
- Publishing: one `ncnn-models-N` release on `charlesangus/natron-models` with every staged re-exported package from the three milestones (manifest schema 3: `packages.onnx` and `packages.ncnn` for each re-exported model), and pointing `Engine/Ai/data/ai_models.json` at it.

**Out:**
- Anything about the Loop-based model on ORT: it goes with M774 - Remove ONNX Runtime.
- A host-driven refinement loop (encoder, step and upsampler as three ncnn models with the loop in C++): not built; named as the alternative if the measurements say unrolling is too big or slow.
- The OpenVINO backend: M773 - OpenVINO CPU Backend (it reads the unrolled ONNX published here).

**Edge cases:**
- Unrolling copies the step's weights per iteration unless the converter shares them; T1 measures the `.ncnn.bin` size per count. If three variants exceed a size the user would accept in the download (the Loop model is 74 MB), the choices are fewer variants (4 and 8, mapping Fast to 4) or the host loop; that goes to the user, not decided here.
- Parity at the same count must hold: an unrolled count-K model is mathematically the K-iteration Loop model.
- Odd iteration counts (the node only uses 2, 4, 8) are unsupported by the new model; the host maps Quality to a variant and never passes a free count.
- The `iterations` input disappears from the new model; `checkSession` in `Engine/Ai/OpticalFlow.cpp` already allows a model without it.
- Frame size stays dynamic (multiples of 8); the unrolled model is converted with two trace sizes as the other dynamic-shape models are.

**Assumptions:**
- Depends on M804 - ncnn Segmentation Re-exports (bench `--reference-manifest`, `file://` manifests, the packaging helpers) and M805 - ncnn Upscale Denoise Re-exports (its staged packages are published here); board row Deps M770, M772, M804, M805. Publishing is done once, here, so the three milestones do not race over a release tag or the manifest. The other two say so in their Assumptions.
- The next free tag is `ncnn-models-2` unless someone published since; T3 checks the existing releases first.
- `Engine/Ai/data/ai_models.json` is switched to ncnn packages by M772 - ncnn Inference Backend with a manifest fragment (`sourceId`, `fp16` flags); this milestone merges its fragments the same way, whatever mechanism M772 landed.
- Re-exported ONNX files are published beside the ncnn packages for OpenVINO (M773 - OpenVINO CPU Backend wires them). M773 moved the manifest to schema 3 with per-format packages (`packages.onnx` required, `packages.ncnn` optional), so every re-exported model gets both entries, never an ncnn-only one.

## Phase 806.1: Unrolled export

- [x] M806.P1.T1 — Export SEA-RAFT with the refinement step unrolled
  - files: `tools/ai/export-flow-model.py` (`join` ~260-315, `main` ~393, `config_json` ~76)
  - approach: add `--unroll <K>` which, instead of the ONNX `Loop`, emits K copies of the step subgraph chained from the encoder output (use the existing `rename_graph` to give each copy its own prefix; keep initializer names shared where onnx allows, so the ONNX file does not grow K-fold), drops the `iterations` input, and writes `config.json` with the supported counts. The default (no flag) output stays the Loop model until M774 - Remove ONNX Runtime. Package the 2, 4 and 8 variants as `model_i2.onnx`, `model_i4.onnx`, `model_i8.onnx` in one package with fixed timestamps (byte-identical rerun). The export runs on a VM (it needs the SEA-RAFT checkout and torch).
  - verify: on a VM, each variant under ORT CPU matches the Loop model run with `iterations=K` at max rel error at most 1e-5 on a seeded pair and the 1024x576 shifted pair `--verify` already builds; the script's byte-identical rerun check passes.
  - size: L

- [ ] M806.P1.T2 — Convert and measure the trade-off against ORT
  - files: `tools/ai/convert-ncnn-models.py`, `tools/ai/bench-inference.py` (run), `tools/ai/ncnn-reexport-flow-fragment.json` (new, committed)
  - approach: on one VM convert the three variants (SEA-RAFT is the model pnnx segfaulted on, so first try the smallest variant, K=2) and run the bench with `--reference-manifest` pointing at the Loop model; for the reference runs feed `iterations=K`. For each K record: pnnx peak RSS, `.ncnn.bin` and `.onnx` sizes, ncnn Vulkan fp32/fp16 and OpenVINO parity against the Loop model, and median runtime against ORT CPU running the Loop model at the same K. Also measure end-flow-point error of K=2 and K=4 against K=8 on the shifted pair so the quality step between settings is visible. Write the table into `## Decisions` and send it to the user (SendUserFile) with the recommendation; set `Needs: response` if variants must be dropped.
  - verify: all three variants convert and pass the parity filter (or a failing variant is named with its op); the table is in this file; the fragment lists the passing variants.
  - size: L

- [x] M806.P1.T3 — Check the exported SEA-RAFT has no ONNX Loop node
  - files: `tools/ai/export-flow-model.py` (`--verify`), `tools/ai/ncnn-reexport-flow-fragment.json` (from P1.T2, read only)
  - approach: add a check to `--verify` that walks every graph and subgraph of each exported `model_i<K>.onnx` and fails if any node has `op_type == "Loop"` (or `If`/`Scan`, which also hide a body inside one node), naming the node. The reason: OpenVINO and ncnn cancel a run only between graph nodes, and a `Loop` runs its whole body as one node, so an abort would wait for every iteration on the current tile (seconds on large tiles), against the rule that renders cancel fast. With the unrolled export abort latency stays at one graph node. Also run the check on the ONNX the fragment lists.
  - verify: on the VM, `--verify` passes for the 2, 4 and 8 variants; run against the old Loop model (`--unroll` omitted) it fails and names the Loop node.
  - size: M

## Phase 806.2: Host

- [x] M806.P2.T1 — Open the model file that matches the Quality knob
  - files: `Engine/Nodes/Time/VectorGenerator.cpp` (~615-628 resolve, ~771 quality read, ~1069-1090 session open, `neuralSession` ~643), `Engine/Flow/FlowEstimate.cpp` (`neuralIterationsForQuality` ~273, `solveNeuralBothWays` ~187), `Engine/Ai/OpticalFlow.h` (the `iterations` doc), `Tests/Ai/OpticalFlow_Test.cpp`, `tools/ai/make-test-models.py` (flow fixture)
  - approach: the package lists its variant files in order; pick the file for the count `neuralIterationsForQuality(quality)` returns (the manifest/`config.json` carries the counts), open that session (the session cache keys on path, so switching Quality swaps sessions without reloading the same one twice). Models that still have the `iterations` input keep working as today, so an unrolled model is the only caller of the new selection. The session open stays off the render thread's critical path and aborts as now. Update the flow test fixture to a two-variant fixture and add a test that Fast and Fine open different files.
  - verify: syntax-check the touched TUs; the new `OpticalFlow_Test` case runs in the phase's batch build.
  - size: M

## Phase 806.3: Publish all re-exports

- [ ] M806.P3.T1 — Publish the re-exported packages as one release
  - files: release `ncnn-models-N` on `charlesangus/natron-models` (assets only); the staged packages under `.local/tmp/ncnn-reexports/` from M804 - ncnn Segmentation Re-exports, M805 - ncnn Upscale Denoise Re-exports and this milestone; the three `tools/ai/ncnn-reexport-*-fragment.json` files
  - approach: list existing releases (`gh release list -R charlesangus/natron-models`) to pick N and `git fetch` the plan branch first (another host may have published). If a staged package is missing, reconvert it on a VM (conversion is byte-identical); do not publish anything not in a fragment. `gh release create` then `gh release upload` the ncnn `.dtmodel` and re-exported ONNX `.dtmodel` assets, `upscale-bsrgan.ncnn` replacing `ncnn-models-1`'s x4-only package in the manifest (the old tag stays in place). Rewrite each fragment's `url` to the new tag; the sha256 and size come from the uploaded files.
  - verify: `curl -sIL` of every asset URL returns 200; `sha256sum` of each downloaded asset equals the fragment's value; `gh release view` lists exactly the staged files; the downloaded SEA-RAFT `.onnx` variants contain no `Loop` node (the P1.T3 check run on them).
  - size: M

- [ ] M806.P3.T2 — Point the model manifest at the new packages
  - files: `Engine/Ai/data/ai_models.json`, `tools/ai/update-manifest.py` (the `NATRON_MODELS` list and ncnn fragment handling as M772 - ncnn Inference Backend left them), `Tests/Ai/ModelRegistry_Test.cpp`
  - approach: merge the three fragments the way M772 merged `ncnn-manifest-fragment.json`: add entries for SAM 2.1 tiny/small/base+, SegNext, RealPLKSR x2/x4, BSRGAN x2, NAFNet (if it passed), SEA-RAFT, in schema 3: each carries `packages.onnx` (the re-exported ONNX) and `packages.ncnn`, with the fragment's `fp16`/`fp16Storage` values and the unrolled flow's variant files. Each SAM 2.1 package lists `prompt_encoder.bin` in its manifest `files`, and the package `config.json` attributes stay: `prompt_encoder` (naming that file) and `prompt_points: 32` for SAM, `click_radius: 5` for SegNext. Add the required manifest check that every entry's package has a resolvable ncnn file set. Regenerate rather than hand-edit if `update-manifest.py` supports it.
  - verify: `python3 -I tools/ai/update-manifest.py` reproduces the committed manifest; the `ModelRegistry_Test` case listing models by task shows each re-exported model with both an onnx and an ncnn package; a SAM entry's `files` contains `prompt_encoder.bin`; syntax-check of the test TU.
  - size: M

- [x] M806.P3.T3 — Run the Segmentation decoder on the same engine as its encoder
  - files: `Engine/Ai/Segmentation.cpp` (`Segmenter::Segmenter` ~574-590, `openSession` ~91), `Engine/Ai/Segmentation.h`, `Engine/RotoObjectSelect.cpp` (~925, the `Segmenter` construction), `Tests/Ai/Segmentation_Test.cpp`
  - approach: today the decoder opens with plain CPU options (`decoderOptions`, graph optimisation off) and the encoder's backend, with no ONNX counterpart path; once P3.T2 publishes both `packages.onnx` and `packages.ncnn` for the mask models, an encoder that falls back to ONNX/OpenVINO would pair with an ncnn CPU decoder, which the routing table does not describe. Resolve the decoder's file and options through the same per-model routing the encoder uses (`AiSessionOptions::forModel` / `InferenceBackend::forModel` and the format choice M773 - OpenVINO CPU Backend added), so both halves come from one package format and one engine; keep the decoder on CPU and keep graph optimisation off for it. `RotoObjectSelect` passes the resolved pair instead of `files[0]`/`files[1]` taken blind.
  - verify: syntax-check the touched TUs; a new `Segmentation_Test` case with a two-format fixture shows that forcing the ONNX route opens both halves as ONNX and the ncnn route opens both as ncnn; it runs in the phase's batch build.
  - size: M

**Verification gate:** the published SEA-RAFT ONNX variants contain no `Loop` node; the unrolled SEA-RAFT variants convert and pass the parity filter on a cloud VM with the speed/size/quality table delivered to the user; the optical-flow, registry and Segmentation tests pass in one batch build; all three milestones' packages download from the new release with matching sha256, and `ai_models.json` points at them; PR CI green.

## Decisions

- 2026-12-05 — Re-exports are planned now, before M774 - Remove ONNX Runtime (user: "plan re-exports now").
- 2026-12-05 — The publish step for M804 - ncnn Segmentation Re-exports, M805 - ncnn Upscale Denoise Re-exports and this milestone lives here, once, so one release tag and one manifest edit cover all three.
- 2026-12-05 — The Loop becomes fixed unrolled counts (2, 4, 8, matching Fast, Medium, Fine); the quality/speed cost is measured against ORT in M806.P1.T2 before the choice is final.
- 2026-12-07 — Publish both formats per model in manifest schema 3 (`packages.onnx` and `packages.ncnn`): M773 - OpenVINO CPU Backend made OpenVINO the CPU engine reading `.onnx` directly, so an ncnn-only entry would leave CPU without a model (inbox, /cat-plan drain).
- 2026-12-07 — SAM `prompt_encoder.bin` goes in each SAM package's manifest `files`, and the config attributes `prompt_encoder`, `prompt_points: 32` (SAM) and `click_radius: 5` (SegNext) are kept: M804 - ncnn Segmentation Re-exports' decoders take the host prompt-encoder weights, and until M806 publishes, Object Select is broken on the F49 Feature branch because Segmenter refuses the old-signature decoders, so this follows M804 promptly (inbox, /cat-plan drain).
- 2026-12-07 — The SEA-RAFT export is checked for a `Loop` node (M806.P1.T3 and the P3.T1 verify) rather than re-planned: P1.T1 already unrolls the refinement, and abort latency must stay at one graph node because OpenVINO and ncnn cancel only between nodes (inbox, /cat-plan drain).
- 2026-12-07 — The Segmentation decoder follows its encoder's engine and package format (M806.P3.T3): with both formats published, an ONNX/OpenVINO encoder beside an ncnn CPU decoder is a pair the routing table does not describe; from M773 - OpenVINO CPU Backend's review, finding 5 (inbox, /cat-plan drain).
- 2026-12-08 — Outside the refinement step SEA-RAFT had two patterns ncnn/pnnx can't take: the correlation volume went through a rank-6 reshape/transpose that only moved a size-1 axis (now a single rank-4 reshape), and the convex upsampler ran at rank 7 with a Softmax on the 9-neighbour axis and a `ReduceSum` with axes as an input (now Softmax over channels, 9 Slice·Mul products summed with Add in neighbour order, then DepthToSpace(8, CRD)). The step itself is rank ≤ 4 with no reductions. Graph surgery in the unrolled export only (c3636ec8cc); the Loop export is unchanged.
- 2026-12-08 — P1.T1 and P1.T3 done (2c95229339, c3636ec8cc; VM cloud-gpu-20261208T175216Z, CPU). Unrolled variants vs the Loop model at iterations=K on ORT CPU, max rel: K=2 5.8e-7 / 5.4e-7 (seeded 384x256 / shifted 1024x576), K=4 6.1e-7 / 4.7e-7, K=8 4.8e-7 / 5.4e-7; ORT CPU time unrolled vs Loop on the shifted pair: 1.67 vs 2.10 s (K=2), 2.16 vs 2.12 s (K=4), 3.02 vs 2.96 s (K=8). No Loop/If/Scan node and no tensor above rank 4 in any variant; `--verify` on the Loop model fails naming `loop`. Package (model_i2/i4/i8.onnx, each ~80 MB because each carries the full weights) is 223 MB, byte-identical across two processes. P1.T2 measures the ncnn sizes; if three variants are too big for the download, the variant choice goes to the user.
- 2026-12-08 — P2.T1 and P3.T3 done (dfc40ca67f, fix 7c77d2f3e8; gate 48153331113: Ai ctest 19/19 incl. FastAndFineOpenTheUnrolledModelsOfTheirIterationCounts and TheDecoderRunsInItsEncodersFormatOnTheCpu; m205 97/97, m773 175/175). The flow node picks the variant file whose count matches neuralIterationsForQuality (next count up if missing, largest past the end; models with an iterations input keep their single file). The segmentation decoder now follows its encoder's engine and package format and stays on CPU; one behaviour change: an ONNX encoder on CUDA gets an ONNX Runtime CPU decoder, not OpenVINO.
- 2026-12-08 — P1.T2 so far: the unrolled export needed, beyond the refinement step, a rank-4 correlation and upsampler, an exact rewrite of the coordinate grid (no Expand/Range/ConstantOfShape — the ramp is built from constant slices of an existing tensor), and the correlation lookup restructured as alternate correlation (pool f2 via the model's own Resize pyramid, 81 GridSamples per level at batch 1, dot over channels by a 1×1 ones conv) because RAFT's batch = H·W lookup can't exist in ncnn. Alternate correlation runs ~4.5× slower on ORT CPU, so the shipped ONNX keeps the standard lookup (OpenVINO on CPU: K=8 4.4 s vs the Loop model on ORT 6.6 s at 1024x576) and ncnn converts from a separate alternate-correlation source. Bench cloud-gpu-20261208T205854Z: all three variants convert (pnnx 3.7/6.2/11.2 GB; ncnn package 403 MB vs Loop 74 MB; ONNX package 223 MB); OpenVINO/ORT parity ≤ 2.4e-5; EPE vs K=8: K=2 0.022 px, K=4 0.011 px mean. ncnn didn't run on that host (Vulkan lost mid-run, CPU segfault) — a diagnosis run is out.
- 2026-12-08 — ncnn diagnosis (cloud-gpu-20261208T214151Z, healthy RTX GPU): ncnn Vulkan runs the converted alternate-correlation graph at 256x192, 384x256 and 1024x576 but its output is inf at every size; ncnn CPU aborts with heap corruption (`free(): invalid size` inside the ncnn wheel) at every size. A layer is executed wrongly by ncnn; finding it is open-ended.
- 2026-12-08 — **User decision: ONNX now, ncnn later.** Publish SEA-RAFT as the unrolled ONNX package only (standard lookup; OpenVINO on CPU), alongside M804's and M805's ONNX + ncnn packages, and point the manifest at them; the flow manifest entry carries `packages.onnx` only. GPU (ncnn) flow becomes a follow-up milestone (inbox). M774 - Remove ONNX Runtime can proceed since OpenVINO covers flow. P1.T2's verify is met for ORT/OpenVINO; the ncnn half moves to the follow-up.
