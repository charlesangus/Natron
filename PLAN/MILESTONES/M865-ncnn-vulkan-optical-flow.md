# M865 - ncnn Vulkan Optical Flow

Runs the unrolled SEA-RAFT M on ncnn Vulkan, so the Vector Generator's Neural method computes its flow on the GPU, with OpenVINO on the CPU kept as the fallback. M806 - ncnn Flow Model Re-export got as far as conversion. `tools/ai/export-flow-model.py --unroll` writes a separate alternate-correlation ncnn source (`model_i<K>.ncnn-source.onnx`: batch 1, rank ≤ 4, no Tile/Range/ConstantOfShape/computed sizes), and pnnx converts it cleanly at 2, 4 and 8 iterations (ncnn package ~403 MB). ncnn runs it wrongly, though: Vulkan outputs inf at every size and the CPU path corrupts its heap (cloud-gpu-20261208T214151Z). The user decided in M806 to ship flow as ONNX only for now (OpenVINO on CPU) and to add GPU flow on ncnn later; this is that milestone (inbox). It runs in three steps. Phase 1 finds the failing layer on a cloud VM. Phase 2 rewrites the export so ncnn no longer meets that layer; if the rewrite fails, the work stops so the user can choose between the host-driven three-model loop and other options. Phase 3 publishes the ncnn package and wires it into the node, with parity checked against ORT and the node's OpenVINO path. E16 - AI Tools; not a member of F49 - ncnn Inference Switch, but built on its code.

## Scope

**In:**
- Diagnosing which ncnn layer turns the alternate-correlation graph's output into inf on Vulkan, and which one corrupts the heap on the CPU, layer by layer against ORT (`tools/ai/ncnn-blob-compare.py`), on a cloud GPU VM.
- A minimal reproducer of each ncnn defect found, and the text of an upstream report.
- Rewriting the ncnn source (`converter_rewrite` and its helpers in `tools/ai/export-flow-model.py`) so it avoids the failing layers, while staying within `UNROLL_MAX_REL` of the Loop model on ORT.
- Abort points inside the flow model's ncnn run (between refinement steps), because ncnn checks abort only between output extractions.
- Converting, measuring and staging the 2/4/8 ncnn package, publishing it in a new `ncnn-models-N` release, and adding `packages.ncnn` to the flow manifest entry. `packages.onnx` stays and is the OpenVINO CPU fallback.
- Host tests showing that the node opens the ncnn variant matching its Quality setting on Vulkan, and the ONNX counterpart on OpenVINO when Vulkan is missing or runs out of memory.
- Parity on a cloud VM, for the model and for the node, against ORT and OpenVINO within the tolerances stated under Edge cases.

**Out:**
- Building the host-driven refinement loop (encoder, step and upsampler as three models with the loop in C++). It is the named fallback in M865.P2.T2: if it is chosen, the user decides first and the phase is re-planned.
- Changing the ONNX package that OpenVINO runs (`model_i<K>.onnx` with the standard lookup): it stays as M806 - ncnn Flow Model Re-export published it.
- Running flow on ncnn's CPU path. The CPU engine stays OpenVINO; `InferenceSession::formatFor` picks ncnn only when it runs on the GPU.
- Other flow models, and any other node using the GPU flow. Today only the Vector Generator (`Engine/Nodes/Time/VectorGenerator.cpp`) calls the neural flow.
- Fixing ncnn upstream ourselves. We report the defect and work around it in the export.

**Edge cases:**
- Parity tolerances. Comparisons use the same K, on the seeded 384x256 pair and on the shifted 1024x576 pair from `export-flow-model.py`'s `shifted_pair`, with a 32-pixel margin excluded.
  - ncnn Vulkan fp32 vs ORT CPU running the packaged `model_i<K>.onnx`: mean end-point error ≤ 0.005 px and max ≤ 0.1 px. M806 measured the step from K=4 to K=8 at 0.011 px mean, so 0.005 px is under half of one quality step.
  - fp16 or fp16Storage is enabled in the manifest only if it meets the same bound; otherwise the flags stay off.
  - The node's Vulkan output vs its OpenVINO CPU output, in full-resolution vector pixels: mean ≤ 0.01 px.
- The inf may come from more than one layer, or from a layer that is only wrong at some sizes. Phase 1 walks the blobs at all three diagnosis sizes, not just the first that fails.
- The CPU heap corruption may have a different cause than the Vulkan inf. The Vulkan inf is the one that blocks shipping. The CPU crash still matters: `NcnnBackend` falls back to ncnn CPU after a Vulkan out-of-memory when no ONNX counterpart (`AiSessionOptions::cpuModelPath`) is installed. That crash would take Natron down with it. So Phase 2 must either remove the CPU crash too, or make sure the flow model never opens on ncnn CPU. Which one was done is reported, never left silent.
- Abort. `NcnnInferenceSession::run` (`Engine/Ai/NcnnBackend.cpp` ~752) checks abort only between output extractions. One whole-frame K=8 run on a modest GPU could take seconds, which breaks the rule that renders cancel fast, so Phase 3 adds checkpoints between steps. A three-model host loop (the fallback) would get these naturally.
- Package size. M806 measured the ncnn package at ~403 MB: three variants, each carrying the full weights. If that is too big next to the 223 MB ONNX package, M865.P3.T3 takes it to the user. One option to name then: a single ncnn model unrolled to 8 steps, with upsampler outputs after steps 2, 4 and 8, extracting only the one the Quality asks for. ncnn computes only what an extraction needs, so this needs one copy of the weights. It is not decided here.
- VRAM. Before the alternate rewrite, the correlation volume at 1024x576 was ~340 MB at level 0. Phase 3 measures peak VRAM at the node's default Max Inference Size and at 1920x1080. A Vulkan out-of-memory falls back to the ONNX counterpart on OpenVINO, as `VulkanOutOfMemoryRunsTheOnnxCounterpartWithOpenvino` already tests for other models.

**Assumptions:**
- This starts after F49 - ncnn Inference Switch has shipped to main. Its code (manifest schema 3 with per-format packages, `InferenceSession::formatFor`, `aiOnnxCounterpart`, per-Quality file selection by `opticalFlowModelFile`, ORT removed from the app) is on `origin/feature/f49-ncnn-inference-switch` today. Board row Deps: M772, M773, M774, M804, M805, M806 (the F49 members; M774 - Remove ONNX Runtime is still `doing`).
- ORT stays in the Python tooling on the VM (`ncnn-blob-compare.py`, `export-flow-model.py --verify`, `stage-flow.py epe`), as M774 - Remove ONNX Runtime keeps it. Only the app loses it, so in the app the parity reference is OpenVINO.
- The diagnosis run's artifacts are under `.local/vast/runs/cloud-gpu-20261208T214151Z/out/flowdiag/` in the main checkout: `summary.txt`, `logs/sweep.log` (vk32 `out0 inf` at 256x192, 384x256 and 1024x576), and `gdb/i2__256x192__cpu/blob-compare-gdb.txt` (`free(): invalid size` in the ncnn wheel, reached from a Python `slot_tp_init`, so possibly at net load or Mat construction rather than in a forward pass). That run used an RTX 3060 12 GB, driver 580.95.05.
- The suspects named in the hand-off are the GridSamples fed by the 81-way Slice/Concat grid (`rewrite_correlation_lookup` ~1233) and the ones-MatMul size trick (`Lines.length` ~720). Neither is confirmed.
- When the ncnn format is chosen, the ONNX counterpart is installed next to it, so `cpuModelPath` is set. M865.P3.T5 checks this rather than assuming it.

## Phase 865.1: Find the failing layer

- [ ] M865.P1.T1 — Walk the converted flow graph blob by blob against ORT on Vulkan and CPU
  - files: `tools/ai/reexport/flowdiag-vm.sh` (add a `blobs` step after `sweep`), `tools/ai/reexport/flowdiag.py` (the summary), `tools/ai/ncnn-blob-compare.py` (run with `--onnx <model_i2.ncnn-source.onnx> --param/--bin` from the existing conversion, `--shape image1=1,3,192,256 --shape image2=...`, `--modes vk32` and then `cpu`), `tools/ai/export-flow-model.py` (read only: `converter_rewrite` ~1395, `rewrite_correlation_lookup` ~1233, `Lines` ~648, `rewrite_coords_grid` ~939, `drop_unit_fill` ~1035, `rewrite_shape_divisors` ~1076)
  - approach: everything runs on one cloud VM through the `cloud-gpu` skill. Only one VM may run at a time, so queue through `build/vast-logs/vm-queue.sh` under `.local/tmp/vast-rent.lock`. Nothing runs on the dev host.
    1. Rerun `flowdiag-vm.sh` with a new step that runs the full blob walk (not `--outputs-only`) for K=2 at 256x192 on vk32, then at the other two sizes.
    2. Record the first blob that goes non-finite and the first blob over the threshold. Map each back to its ONNX node through the `.pnnx.param` and the rewrite helper that emitted it.
    3. For the CPU crash, walk with `--modes cpu` and note the last blob extracted before the abort. If the crash comes before any forward pass (the gdb stack shows `slot_tp_init`), load the param/bin in a minimal script to see whether the load alone crashes.
    4. If the stripped ncnn wheel does not name the frame, build ncnn at the pinned version with `-g` on the VM.
    5. Check whether the newest ncnn release still has each defect.
    6. Write the layer type, the ONNX pattern that produced it, the sizes it fails at and the evidence paths into `## Decisions`.
  - verify: a Decisions entry names the failing layer, or layers, for vk32 and for cpu, with the run label and the blob-compare report paths. The `blobs` step's summary lists the first non-finite blob at all three sizes.
  - size: L

- [ ] M865.P1.T2 — Reduce each ncnn defect to a minimal reproducer and draft the upstream report
  - files: `tools/ai/reexport/ncnn-flow-repro.py` (new: builds the minimal ONNX in the style of `synthetic_model` ~1546, converts it with the pinned pnnx and runs it on ncnn vk32 and cpu against onnx's reference evaluator)
  - approach:
    1. From T1's finding, build the smallest graph that still shows each defect: one GridSample with its grid, or the MatMul of a ones row by a ones column, at the failing sizes.
    2. Confirm on the VM that it fails on the pinned ncnn and, if T1 checked it, on the newest release.
    3. Write the upstream issue text: ncnn and pnnx versions, GPU and driver, the ONNX, and expected against actual output. Put it under the T1 Decisions entry. The PM files it, since posting is outward-facing. Do not post it from the task.
  - verify: the reproducer fails on the VM as described, and passes under onnx's reference evaluator. The issue text is in Decisions.
  - size: M

**Phase 865.1 gate:** the failing layer for Vulkan, and the cause of the CPU crash, are named in Decisions with VM evidence, and a reproducer exists for each.

## Phase 865.2: Rewrite the ncnn source

- [ ] M865.P2.T1 — Rewrite the failing pattern in the ncnn source
  - files: `tools/ai/export-flow-model.py` (the rewrite helper T1 names, `converter_rewrite` ~1395, `converter_problems` ~1430, `self_test` ~1701 and `synthetic_model` ~1546, `matches_loop` ~1921)
  - approach:
    1. Replace the pattern T1 found with an equivalent that ncnn runs correctly. For example, if GridSample is at fault: sample with fewer, larger grids, or bilinear taps built from Slice/Mul/Add at the window's integer offsets. If the ones-MatMul size trick is at fault: take the size from a Reshape or Slice of an existing tensor instead.
    2. Change only the ncnn source. `model_i<K>.onnx` stays byte-identical to the published package.
    3. Extend `converter_problems` so the pattern is refused if it ever comes back, and `--self-test` so the new rewrite matches the old one under onnx's reference evaluator.
    4. If the CPU crash has a different cause, fix it in the same way, or, as a last resort, make sure the flow model never opens on ncnn CPU (see Edge cases). Record which.
  - verify: `--self-test` passes. On the VM, `--verify --unroll 2,4,8` keeps each ncnn source within `UNROLL_MAX_REL` of the Loop model, and `model_i<K>.onnx` stays byte-identical to the published package. `ncnn-blob-compare.py --outputs-only` on vk32 gives finite outputs that meet the fp32 tolerance from Edge cases at 256x192, 384x256 and 1024x576 for K=2, 4 and 8. The cpu mode either passes or is refused by design, as recorded.
  - size: L

- [ ] M865.P2.T2 — If the rewrite fails, lay out the fallback and stop for the user
  - files: this file (`## Decisions`, and the board row's `Needs` column in `.plan/PLAN.md`)
  - approach: this task runs only if T1 cannot find an equivalent that ncnn runs correctly (or one that fits the tolerances). Write the trade-off for the user. Do not pick.
    - (a) The host-driven refinement loop. Encoder, step and upsampler become three ncnn models, and the loop moves into `Engine/Ai/OpticalFlow.cpp`. That needs one copy of the weights and gives abort between steps for free. The cost: the correlation pyramid and hidden state cross the `Tensor` interface on every step (a GPU→CPU→GPU copy through `NcnnInferenceSession::run`), and the host gains a second flow code path beside the unrolled ONNX that OpenVINO keeps.
    - (b) Wait for the upstream fix reported in P1.T2.
    - (c) Leave GPU flow on ncnn unsolved, and close this milestone with the diagnosis only.
    Give the estimated package size and the per-step transfer cost of (a), measured where possible (step tensor sizes at 1024x576), and send the write-up to the user. Set `Needs: response` and stop. Phase 865.3 is re-planned once the user answers.
  - verify: the Decisions entry holds the three options with their numbers; the board row shows `Needs: response`.
  - size: M

**Phase 865.2 gate:** either T1's VM verify passes for all three counts at all three sizes, or T2's stop point is reached and the user has answered.

## Phase 865.3: Ship ncnn Vulkan flow

- [ ] M865.P3.T1 — Expose each refinement step as an abort checkpoint in the ncnn source
  - files: `tools/ai/export-flow-model.py` (`join_unrolled` ~379, `config_json` ~143, `converter_rewrite` ~1395)
  - approach:
    1. In the ncnn source only, add each step's low-resolution flow as an extra graph output after `flow`. pnnx keeps graph outputs as `out1..out<K>`, while internal names do not survive conversion.
    2. Write `attributes.model_i<K>.abortCheckpoints: <K>` into `config.json` so the host knows how many trailing outputs are checkpoints.
    3. `model_i<K>.onnx` gets no extra outputs.
    4. `--verify` still checks that `flow` matches. Extend `converter_problems`' output check to allow the checkpoint outputs.
  - verify: `--self-test` passes; on the VM `--verify --unroll 2,4,8` passes, and each ncnn source lists 1 + K outputs.
  - size: M

- [ ] M865.P3.T2 — Extract abort checkpoints in order in the ncnn session
  - files: `Engine/Ai/NcnnBackend.cpp` (`NcnnInferenceSession::run` ~719-770, the session's output list ~660-715), `Engine/Ai/NcnnBackend.h`, `Engine/Ai/InferenceSession.h` (`AiSessionOptions`, if the count travels there), `Engine/Ai/OpticalFlow.cpp` (where the flow session is opened), `tools/ai/ncnn_fixtures.py` (a fixture whose trailing outputs are checkpoints), `tools/ai/make-test-models.py` (the fixture list ~463), `Tests/Ai/NcnnBackend_Test.cpp`
  - approach:
    1. When a model declares N checkpoint outputs, the session extracts them first, in step order, and checks abort between them. ncnn's light mode frees each blob once its consumer has run, and an extracted Mat stays referenced, so the final `flow` extraction reuses the work already done.
    2. Drop the checkpoint outputs from the results and from the output info the host sees, so `estimateOpticalFlowPair` is unchanged.
    3. Read the count from the package's `config.json` stem attribute, as `opticalFlowFileIterations` reads `iterations`.
    4. The fixture is a chain of K pointwise layers with an output after each. The test aborts after the second checkpoint and expects `AiAborted`, with fewer layers run than a whole pass.
    5. Use the bundled gtest only: `TEST_F`, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: syntax-check the touched TUs. The new `NcnnBackend_Test` case, plus a case showing that the results of a checkpointed fixture equal those of its plain twin, run in the phase's batch build.
  - size: L

- [ ] M865.P3.T3 — Convert, measure and stage the ncnn flow package
  - files: `tools/ai/reexport/flow-convert-bench-vm.sh` (full mode, without `--onnx-only`), `tools/ai/reexport/stage-flow.py` (`epe`, `stage`, `PARITY_ENGINES` ~100), `tools/ai/convert-ncnn-models.py` (`ncnnConvert` per-file sources ~52-60), `tools/ai/ncnn-reexport-flow-fragment.json`
  - approach:
    1. On one VM, convert K=2, 4 and 8 from the rewritten ncnn sources and check that a second conversion is byte-identical.
    2. Run `stage-flow.py epe` and the bench. For each K, record:
       - vk32, vk16s and vk16 parity against ORT on `model_i<K>.onnx` (mean and max EPE, against the Edge-case tolerances), and the fp16/fp16Storage choice that follows from it;
       - median Vulkan time against OpenVINO CPU at 1024x576 and at 1920x1080;
       - peak VRAM at both sizes;
       - abort latency at 1920x1080 for K=8 (time from abort to return, which should be at most one step);
       - package size.
    3. Write the table into Decisions and send it to the user. If the ncnn package is much larger than the ~403 MB M806 measured, or the user finds it too big, set `Needs: response` with the single-model option from Edge cases. Do not drop variants unasked.
    4. Write the fragment with `packages.ncnn` (files `model_i2/i4/i8.ncnn.param` and `.bin` in K order, matching the ONNX files' order, which `aiOnnxCounterpart` relies on) alongside the existing `packages.onnx`.
  - verify: all three variants convert and pass the fp32 tolerance on vk32. The conversion is byte-identical across two runs. The table is in Decisions. The fragment validates with `convert-ncnn-models.py --self-test` and lists both formats.
  - size: M

- [ ] M865.P3.T4 — Publish the ncnn flow package and point the manifest at it
  - files: release `ncnn-models-N` on `charlesangus/natron-models` (assets only), `tools/ai/ncnn-reexport-flow-fragment.json`, `tools/ai/update-manifest.py`, `Engine/Ai/data/ai_models.json` (the `optical-flow-searaft-m` entry), `Tests/Ai/ModelRegistry_Test.cpp`
  - approach:
    1. Run `gh release list -R charlesangus/natron-models` to pick the next free N; `ncnn-models-2` is taken.
    2. Fetch the plan branch first, because another host may have published since.
    3. Create the release and upload only the ncnn flow `.dtmodel`. The ONNX package stays at `ncnn-models-2`.
    4. Rewrite the fragment's ncnn `url` to the new tag, taking sha256 and size from the uploaded file.
    5. Regenerate the manifest with `update-manifest.py`, so the flow entry carries `packages.onnx` (unchanged) and `packages.ncnn` with the fp16 flags T3 chose.
    6. Add a `ModelRegistry_Test` case: the flow entry has both formats, with three files each in the same K order.
  - verify: `curl -sIL` on the asset URL returns 200. The downloaded sha256 equals the fragment's. `python3 -I tools/ai/update-manifest.py` reproduces the committed manifest. Syntax-check the test TU; the case runs in the phase's batch build.
  - size: M

- [ ] M865.P3.T5 — Test that the node opens the ncnn variant on Vulkan and the ONNX one on OpenVINO otherwise
  - files: `Engine/Nodes/Time/VectorGenerator.cpp` (`neuralSession` ~641, the model-file pick ~1098-1113), `Engine/Ai/OpticalFlow.cpp` (`opticalFlowModelFile`, `opticalFlowFileIterations`), `Engine/Ai/ModelRegistry.cpp` (`aiOnnxCounterpart` ~302), `Engine/Ai/InferenceSession.cpp` (`AiSessionOptions::forModel` ~165, `formatFor` ~208), `tools/ai/ncnn_fixtures.py` (a two-input flow fixture: `image1` and `image2` in, `flow` out, a fixed count per variant like `flow_fixed` in `make-test-models.py` ~463), `Tests/Ai/OpticalFlow_Test.cpp` (beside `FastAndFineOpenTheUnrolledModelsOfTheirIterationCounts` ~341), `Tests/Ai/NcnnBackend_Test.cpp` (beside `VulkanOutOfMemoryRunsTheOnnxCounterpartWithOpenvino` ~545)
  - approach:
    1. The host should already handle `.ncnn.param` variants: `opticalFlowFileIterations` keys counts by stem, and `aiOnnxCounterpart` maps by position. Change host code only where a test shows a gap.
    2. Add tests for a two-format flow package fixture:
       - Fast and Fine resolve to `model_i2.ncnn.param` and `model_i8.ncnn.param` when the ncnn format is chosen;
       - the ncnn inputs map to `image1` then `image2` in order;
       - each variant's ONNX counterpart is its own count's `model_i<K>.onnx`, not the first file;
       - with the Vulkan open failing (`gpuOpenFails`) or a Vulkan out-of-memory injected, the flow runs on OpenVINO with the counterpart of the same K.
    3. Check that installing the ncnn format also installs the ONNX package, so `cpuModelPath` is set (see Assumptions). If it does not, report it and do not widen the scope silently.
    4. Use the old-gtest rules.
  - verify: syntax-check the touched TUs; the new cases run in the phase's batch build together with `OpticalFlow_Test`, `NcnnBackend_Test`, `ModelRegistry_Test` and `NativeVectorGeneratorNeural_Test`, with zero FAILED lines.
  - size: M

- [ ] M865.P3.T6 — Check the node's Vulkan flow against its OpenVINO flow on a cloud VM
  - files: `tools/ai/reexport/flow-node-parity.py` (new: a NatronRenderer script that builds Read pair → Vector Generator (Neural, Fast/Medium/Fine) → Write of forward/backward as float EXR), `tools/ai/reexport/flow-node-parity-vm.sh` (new: runs it twice on the VM, `NATRON_AI_DEVICE=vulkan` and `cpu`, and compares)
  - approach:
    1. Use the release AppImage from this milestone's gate (`build.sh release --appimage`) and the shifted 1024x576 pair, plus one real plate crop of at most 256 px kept under `.local`. No new LFS fixture.
    2. On one VM, render each Quality on Vulkan and on CPU (OpenVINO).
    3. Compare forward and backward vectors in full-resolution pixels against the node tolerance from Edge cases, and confirm from the log that Vulkan actually ran ncnn (no silent fallback).
    4. Time each run, and time an abort issued mid-render at 1920x1080 Fine.
    5. Write the numbers into Decisions.
  - verify: Vulkan against OpenVINO is within the node tolerance for all three Qualities. The log shows ncnn on the GPU for the Vulkan runs. The abort returns within one step's time, as measured in P3.T3.
  - size: M

**Phase 865.3 gate:** one batch build (`tools/ci/remote/build.sh release --tests --appimage`) runs the new and existing Ai and Native neural flow tests with zero FAILED lines, and P3.T6's VM parity passes.

**Verification gate:**
- Decisions names the failing ncnn layer(s), with VM evidence and a reproducer.
- The rewritten ncnn source, or the fallback the user chose, passes fp32 parity with ORT on Vulkan for K=2, 4 and 8.
- The ncnn package is published and `ai_models.json` carries `packages.ncnn` and `packages.onnx` for SEA-RAFT.
- In the batch build, the flow, ncnn backend, registry and Vector Generator neural tests pass with zero FAILED lines.
- The node's Vulkan flow matches its OpenVINO flow on a cloud VM, and an abort returns within one refinement step.
- PR CI is green.
- UAT: the user runs the release AppImage (with its steps `.md`) on a Vulkan machine. With AI Device set to Vulkan, the Vector Generator's Neural method gives the same vectors as with CPU, faster, and cancels promptly when a knob changes mid-render.

## Decisions

- 2026-12-09 — The flow model ships as ONNX only for now (OpenVINO on CPU), and GPU flow on ncnn is this follow-up milestone: user decision in M806 - ncnn Flow Model Re-export (inbox).
- 2026-12-09 — If the export rewrite cannot avoid the failing layer, the host-driven three-model loop is the fallback, and only after a stop-and-ask: it is a design fork with its own host code path and transfer costs (brief).
