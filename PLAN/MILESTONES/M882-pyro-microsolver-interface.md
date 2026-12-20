# M882 - Pyro Microsolver Interface

Size L. Deps: M881.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Builds the connection, the engine interface, the chain walk and the stepper slot that every microsolver uses. It is proven with test microsolvers. Round-1 PyroSolver keeps working: the old hooks stay until M884 removes them.

## Scope
**In:**
- The knob destination map.
- The `refusesInputNode` hook (design call 2).
- The `PyroMicrosolver.h` engine interface and `PyroMicrosolverGpu`.
- A new `PyroStepHooks::microsolvers` slot run after advection and collision correction, and before projection (design call 5). It sits alongside the old hooks.
- The `PyroMicrosolverNode` base class.
- The chain walk (`PyroMicrosolverChain`), including Groups and `PyroMerge`.
- The side-input tile cache.

**Out:**
- Wiring the slot into PyroSolver and deleting the old hooks (M884).
- Real microsolvers (M885–M890).

**Edge cases:**
- An empty chain: the slot is a no-op, and results are bit-identical to no slot.
- A step adds a field mid-series: it is ensured at its default before the first substep that has the step.
- Abort is polled between steps.
- A step whose `gpuRuns` is false makes the caller solve the frame on the CPU (the slot reports it; M884 posts the note).
- A Dot, or a bypassed microsolver, is skipped. A bypassed PyroMerge runs input 1 only.
- A Group in the chain is entered through its Output; a Group with no Output fails, naming it.
- A node reached twice (a diamond): fails, naming it.

**Assumptions:**
- A grand-input (a microsolver's geometry side input) evaluates correctly through `evaluateGeometry` under the solver's render context, as direct inputs do (`PyroSolver.cpp:3799`). M882.P2.T3 proves it.

## Phase 882.1: Connection and interface
- [x] M882.P1.T1 — Knob destination map
  - files: `Engine/Nodes/Pyro/PyroSolver.cpp`, `PyroSourceNode.cpp`, `PyroBakeVolume.cpp`, `PyroPostProcess.cpp` (all read), `.local/tmp/f35/knob-map.md` (report only, never committed)
  - approach: List every `createKnob`/`geoAdd*Knob` by page (`PyroSolver.cpp:338-411` and the initializers `:464-2213`), each with one destination: PyroSolver page, microsolver node and knob, general node and knob, USDVolumeMaterial knob, or dropped with a reason. Give new script names and labels (label = readable script name). This is the checklist for M884–M893 and M896.
  - verify: every knob created in the four files appears exactly once (grep count equals row count).
  - size: M
- [x] M882.P1.T2 — Input-node refusal hook
  - files: `Engine/EffectInstance.h`, `Engine/NodeInputs.cpp:1085`, `Engine/Nodes/Network/NetworkNode.{h,cpp}`, `Engine/PyNode.cpp:481`, `Tests/Native/NetworkKind_Test.cpp`
  - approach:
    - Add `virtual bool refusesInputNode(int inputNb, const Node& upstream, std::string* reason) const` (default false), called in `Node::canConnectInput` after the port check with the upstream seen through Dots, and returning a new `eCanConnectInput_refusedNode`.
    - `NetworkNode` refuses a network-kind upstream that is not a `NetworkNode` and not a GroupInput.
    - `PyNode` reports the reason, as it does for ports.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: new `NetworkKind_Test` cases:
    - A test network node whose input refuses another test network node class returns `eCanConnectInput_refusedNode`, also through a Dot.
    - The existing cases still pass.
    - A `NetworkNode` refuses a non-`NetworkNode` network upstream.
  - size: M
- [x] M882.P1.T3 — Engine microsolver interface and stepper slot
  - files: `Engine/Geo/Pyro/PyroMicrosolver.h` (new), `Engine/Geo/Pyro/PyroStep.{h,cpp}`, `Tests/Native/PyroMicrosolverStep_Test.cpp` (new), Tests CMake
  - approach:
    - Declare `PyroMicrosolverStep` and `PyroMicrosolverGpu` per design call 6.
    - Add `std::vector<std::shared_ptr<const PyroMicrosolverStep>> microsolvers` to `PyroStepHooks`. Run it after collision correction (host path), and record it after `pyroCorrectCollisionsGpu` and before `_projectGpu.step` (device path, `PyroStep.cpp:418-430`). Ensure resident fields before the first substep.
    - Test steps: add-constant to a scalar, a read-neighbour blur (uses `flush()`), add-to-velocity, and an ensure-new-field step.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroMicrosolverStep_Test`:
    - Step order changes results as expected.
    - CPU and GPU agree within 1e-5 per test step (lavapipe leg).
    - An empty list is bit-identical to no slot.
    - The new field exists at its default.
    - An abort between steps leaves `stats.substeps` consistent.
    - The velocity step's divergence is removed by the projection.
  - size: L

## Phase 882.2: Node side
- [x] M882.P2.T1 — PyroMicrosolverNode base and PyroMerge
  - files: `Engine/Nodes/Pyro/PyroMicrosolverNode.{h,cpp}` (new), `Engine/Nodes/Pyro/PyroMerge.{h,cpp,reg.inc}` (new), plugin registry, CMake, `Engine/Nodes/Pyro/docs/PyroMerge.md`
  - approach:
    - The base class has a `NodeSpec` with `outputKind = eDataKindNetwork`, input 0 "Input" (network, optional), `mainInput = 0` and grouping `PLUGIN_GROUP_PYRO`.
    - It overrides `refusesInputNode` so network inputs accept pyro microsolvers only, and declares `makeStep` and `sideInputs()`.
    - PyroMerge has variadic network inputs "Input 1…" and no knobs.
    - Nodes have no settings-free shortcuts: every microsolver gets the standard bypass.
  - verify: the build compiles; PyroMerge shows in the Pyro toolbar group; a small test in `Tests/Native/PyroMicrosolverChain_Test.cpp` (created here) checks a PyroMerge input accepts a test microsolver and refuses a non-microsolver network node.
  - size: M
- [x] M882.P2.T2 — Chain walk
  - files: `Engine/Nodes/Pyro/PyroMicrosolverChain.{h,cpp}` (new), `Tests/Native/PyroMicrosolverChain_Test.cpp` (new)
  - approach:
    - `pyroCollectMicrosolvers(const NodePtr& head, double time, std::vector<const PyroMicrosolverNode*>*, std::string* reason)` follows the walk rules in design call 4. It is modelled on `planBody` (`ParticleSolverEnd.cpp:309-382`): it skips Dots and disabled nodes, enters a Group through its Output node, and leaves through the matching GroupInput.
    - Test microsolver classes are registered in the test.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroMicrosolverChain_Test`:
    - A→B→C gives order A,B,C.
    - A Dot and a bypassed B are skipped.
    - A merge of (A→B, C) gives A,B,C, and with the merge bypassed gives A,B.
    - A Group around B gives the same order.
    - A diamond fails with "reached twice" naming the node.
    - Connecting a non-microsolver network test node is refused at connect time. Injected while loading, it fails the walk with its name.
  - size: M
- [x] M882.P2.T3 — Side-input tile cache
  - files: `Engine/Geo/Pyro/PyroSideInputCache.{h,cpp}` (new), `Engine/Geo/Sparse/SparseTileVDB.{h,cpp}` (read), `Tests/Native/PyroSideInputCache_Test.cpp` (new)
  - approach:
    - A cache keyed by (input content hash, frame when the input is time-varying, voxel size, topology identity) holds converted tiles and, on GPU, the uploaded buffers.
    - It evaluates a microsolver's side input through `evaluateGeometry` with the solver's render context (design call 8).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - A static VDB side input of a test microsolver converts once over 10 frames × 4 substeps.
    - An animated one converts once per frame.
    - A grand-input evaluated under the solver's context returns the same detail as a direct evaluation.
  - size: M

**Verification gate:** full ctest green including `NetworkKind_Test`, `PyroMicrosolverStep_Test`, `PyroMicrosolverChain_Test` and `PyroSideInputCache_Test`, on CPU and on the lavapipe GPU leg. All round-1 Pyro tests stay green.

## Decisions
- 2026-12-19 — P1.T1 knob map written to `.local/tmp/f35/knob-map.md` (not committed; counts PyroSolver 229, PyroSourceNode 21, PyroBakeVolume 73, PyroPostProcess 17). Open items it raised, routed to the milestones that place those knobs: Hourglass (4 knobs, projection not a force) stays on PyroSolver's Simulation page (M884/M887); the Create Cd And Alpha toggle is dropped, Cd arrives through sourcing (M884); Scaled/Absolute Forces lists map to the force microsolver's Force Volumes side input (M885, confirm there); Time Scale moves to Simulation, substeps/CFL/cache stay on Setup (M884); PyroBakeVolume look knobs that M893 places nowhere (smoke colour ramp, shadow, scatter modes and ramps, fire intensity mode, tone mapping, masks) need a user call at M893 start — a port keeps every control unless the user drops it.
- 2026-12-19 — P1.T3 (4e2c31f116): a step without a GPU form makes the stepper solve that frame on the CPU itself, with the reason in `stats.cpuReason` (M884 only posts the note). The speed field is still computed after projection, so a microsolver reading speed sees last substep's value; design call 5 wants speed before the chain — M884 moves it (it changes round-1 results, so it belongs with the solver rework). Extra files: `Engine/Geo/Pyro/PyroMicrosolver.cpp` and the test-only kernel `Engine/Gpu/Kernels/pyro_microsolver_test.slang`.
- 2026-12-19 — P2.T1: microsolver inputs also accept Group nodes (so a Group can wrap part of a chain); a Group holding a non-microsolver network is caught by the chain walk, not at connect time.
- 2026-12-19 — P2.T3 (78e67b5367): the grand-input assumption holds by code reading (context reads are gathered over all inputs; an off-input evaluateGeometry builds its own frame state); PyroSideInputCache_Test checks it. The cache trims unused entries each trim() plus a 64-entry LRU cap.
- 2026-12-19 — Codex review (PR #734): 9 findings, 8 fixed (side-input cache: single conversion per key, host and device byte budgets, uploads per GPU runtime; shared refusal helper; test kernel moved under Tests/; GPU divergence test), 1 declined (fixed-output bit-identity test). Gate 5 on 597dabb150 green, side-input cache tests 20/20 repeats.
- 2026-12-20 — PR CI 50579065716 green (after merging F35 with M897 and main; NetworkNode conflict resolved so the refusal hook judges only network-kind ports); squash-merged #734 into feature/f35-pyro as df781bf616.
