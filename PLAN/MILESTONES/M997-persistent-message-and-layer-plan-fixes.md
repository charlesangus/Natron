# M997 - Persistent Message And Layer Plan Fixes

Two engine bugs, each fixed behind a test that fails first. (1) `Node::clearPersistentMessageInternal()` empties a message's text but keeps its old type, so code that checks only the type sees an error that is gone. (2) `EffectInstance::getComponentsNeededDefault()` adds every layer a node produces to every input's plan, so a node that writes a layer its input lacks pulls that input a second time per frame, outside the plan. From natron-executor-5's inbox entry of 2026-12-21, found in M484 - Image Kernel Binding And Wrangle (gate run 50867171585); read from code, not tested.

## Scope

**In:**
- Reset the stored type with the text at every clear site in `Engine/Node.cpp`: `clearPersistentMessageInternal` (~7886), `clearChannelSelectorMessage` (~7917), the render-sequence clear (~7941) and the clear at ~8016. Check readers that use the type: `Engine/Project.cpp:595`, `Engine/EffectInstance.cpp:3490`, `Engine/Node.cpp:3618`, `Engine/PyNode.cpp:1061/1075`.
- Fix the default `getComponentsNeededDefault` (`Engine/EffectInstance.cpp` ~6950-7103) so a produced plane is added to an input's plan only when that input can supply it.

**Out:**
- Removing `ImageWrangle::addInputLayersNeeded`'s own trimming of the Source plan (M484 owns it); it may become redundant, list that in the PR but leave it.
- Rewriting how nodes declare produced layers.

**Edge cases:**
- Confirmed by reading `origin/main` (93424c738d): the loop at the end of `getComponentsNeededDefault` (~7070) pushes every `producedPlanes` entry onto each input's plan, with `upstreamAvailableLayers` already in hand for the input; `SplineWarp::addProducedPlanes` (`Engine/Nodes/Transform/SplineWarp/SplineWarp.cpp` ~1457) declares its output mask layer and the node has no `getInputLayersRead` override for the source input (only the map input, ~2324), so it very probably pulls the source twice. Not yet measured.
- A node that really edits a layer the input has (a shuffle-like node writing an existing layer) must still plan it on that input.
- The stored type's neutral value is the constructor's `persistentMessageType(0)` (`Engine/NodePrivate.h` ~267); `getPersistentMessage` documents `eMessageTypeInfo` for "no message" (`Engine/typesystem_engine.xml` ~1405), so check 0 equals that value before relying on it.

**Assumptions:**
- The plan walk is the pass `getComponentsNeededAndProduced_public` drives (see `Tests/AddLayers_Test.cpp` ~168-176 for how a test calls it).

## Phase 997.1: Message type resets with the text

- [x] M997.P1.T1 — Failing test: a cleared message reports no type
  - files: `Tests/PersistentMessage_Test.cpp`
  - approach: post an error with `setPersistentMessage(eMessageTypeError, ...)`, call `clearPersistentMessage(false)` (and, in separate cases, the channel-selector clears), then `getPersistentMessage(&text, &type, false)`; assert text is empty and type equals the no-message value (not error). Also check `Effect.getPersistentMessage` type via the same node if cheap.
  - verify: the test fails on current main.
  - size: M
- [x] M997.P1.T2 — Reset the type at every clear site
  - files: `Engine/Node.cpp` (the four sites above), `Engine/Project.cpp` and `Engine/EffectInstance.cpp` only if a caller needs a change
  - approach: add one private helper that clears text, type and render sequence together under `persistentMessageMutex`, and call it from each site; `changed` still means the text was non-empty. Review each caller of `getPersistentMessage` that branches on type alone.
  - verify: T1's test passes; `PersistentMessage_Test` and the Roto/Viewer message tests green.
  - size: M

## Phase 997.2: Default layer plan only asks inputs for layers they have

- [x] M997.P2.T1 — Failing test: a produced layer an input lacks is not planned on that input
  - files: `Tests/SplineWarpFollowVectors_Test.cpp` or a new test beside `Tests/AddLayers_Test.cpp`, using `Tests/SplineWarpHostTestEffect.h`
  - approach: build a SplineWarp (or a test effect whose `addProducedPlanes` returns a layer) over a source with only colour; call `getComponentsNeededAndProduced_public` and assert the output plan lists the produced layer while the source input's plan does not. Add a second case where the source has the layer: it must still be planned.
  - verify: the first case fails on current main (if SplineWarp turns out not to be affected, say so in Decisions and use the test effect).
  - size: M
- [x] M997.P2.T2 — Plan produced layers only on inputs whose available layers contain them
  - files: `Engine/EffectInstance.cpp` (`getComponentsNeededDefault` ~7070-7078)
  - approach: in the final per-input loop, skip a produced plane when `findEquivalentLayer` over `upstreamAvailableLayers` finds no match. Keep behaviour for nodes that override `getInputLayersRead` or `addInputLayersNeeded`.
  - verify: T1 passes; `AddLayers_Test`, `LayerKnobsRender_Test`, `MultiplanarTestEffect` users, and the Native merge/shuffle tests green; no golden re-recorded.
  - size: L

**Verification gate:** remote gate `tools/ci/remote/build.sh fast --tests` green, PR CI green. Not applicable: GUI bench (no `Gui/NodeGraph*`, `Engine/Knob*` or `Engine/NodeGroup*` change), screenshots.

## Decisions

- 2026-12-31 — All tasks landed as ebbb2f70e8 on milestone/m997-persistent-message-and-layer-plan-fixes. SplineWarp is affected (default plan, `addProducedPlanes` declares `SplineWarpMask`, `getInputLayersRead` false on Source), so the test uses it, not a test effect. There were five clear sites, not four (`clearPersistentMessageForPreview` too). Inputs whose `getInputLayersRead` returns true keep the old behaviour.
- 2026-12-31 — Review round 1 on PR #938 (Claude; Codex exec failed): 1 medium, 2 low, all fixed in c0453c7523. Deviation from P2.T2: the `getInputLayersRead` exemption is dropped, so a produced plane is skipped on every input that lacks it (SplineWarp Map input too); an input that has the layer still gets it planned.

- 2027-01-01: PR #938 squash-merged into main as 3e4c017564. PR CI 53097577937 green on d747e3eb14 after re-running jobs lost to a runner disconnect.
