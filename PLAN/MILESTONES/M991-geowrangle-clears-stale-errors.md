# M991 - GeoWrangle Clears Stale Errors

GeoWrangle keeps a stale error on the node, as ImageWrangle did before M484 - Image Kernel Binding And Wrangle. With a non-blank snippet only `renderGeometry` clears its message, and the geometry cache skips that call on a hit, so repairing a snippet back to an earlier state leaves the red error on the node. Its "Ran on the CPU" message is posted with `setPersistentMessage(eMessageTypeInfo, ...)`, which opens a dialog or goes to the log instead of staying on the node. From natron-executor-5's inbox entry of 2026-12-21, found while fixing M484; read from code, not reproduced. M484 is merged on main (93424c738d).

## Scope

**In:**
- `GeoWrangle` overrides `EffectInstance::refreshStateMessage(double)` (confirmed on main: `Engine/EffectInstance.h` ~1541, called at the end of `refreshCurrentFrameMetadata`, `Engine/EffectInstance.cpp` ~9658/9672; `ImageWrangle::refreshStateMessage`, `Engine/Nodes/Filter/ImageWrangle.cpp` ~1038, is the model) to bring the node's message up to date without a cook.
- The CPU-fallback info message goes through `Node::setQuietInfoMessage` (as `ImageWrangle::postMessage` does, ~960).
- A check of the other nodes whose errors come only from a cook, listed in the PR description (no fixes beyond GeoWrangle here).

**Out:**
- Changing `GeoKernelCook` or the geometry cache.
- Fixing other nodes found by the check; file each as an inbox entry.
- `GeoKernelGraph` (M1007 - GeoKernelGraph Refreshes Uncooked).

**Edge cases:**
- Compile errors are known without a cook (`setup.compileError` from `setupKernel`, `GeoWrangle.cpp` ~400-420): refresh posts or clears them directly.
- Run errors and the CPU fallback are known only after a cook: keep the last outcome (hash, kind, text) in the effect and re-post it while the node hash is unchanged; drop it when the hash moves (ImageWrangle's `onNodeHashChanged` pattern, ~989).
- Blank snippet: `route()` (~438) already clears; refresh clears too.
- A message from another source (a channel selector error, a user-set message) must not be cleared: clear only text this node posted (ImageWrangle's `takeBackMessage` compares type and text).

**Assumptions:**
- `GeoWrangle` can reach the main thread in `refreshStateMessage` as ImageWrangle does; its state is guarded by a mutex like ImageWrangle's `_messageLock`.

## Phase 991.1: Stale errors

- [ ] M991.P1.T1 — Failing tests: a repaired snippet clears the error, a cached cook keeps its info message
  - files: `Tests/GeoWrangle_Test.cpp` (fixture `GeoWrangleTest`, tests from ~213)
  - approach: (a) render a good snippet (cache filled), set a bad snippet and render (error posted), set the good snippet back and refresh/render (cache hit) and assert `getPersistentMessage` is empty with the no-message type. (b) For a snippet that falls back to the CPU, assert the message is present after the first cook and after a cache-hit render, and that no dialog path is taken (assert via the quiet info API, not by capturing UI). Follow `ImageWrangle`'s equivalent tests from M484 for the harness.
  - verify: both fail on current main.
  - size: M
- [ ] M991.P1.T2 — GeoWrangle::refreshStateMessage and quiet info message
  - files: `Engine/Nodes/Geometry/GeoWrangle.h`, `Engine/Nodes/Geometry/GeoWrangle.cpp` (`renderGeometry` ~467, `route` ~432)
  - approach: add `refreshStateMessage` override and a small state record (last posted message, node hash it belongs to) with a mutex; compile errors post/clear directly from `setupKernel`; `renderGeometry` records its outcome and posts info through `setQuietInfoMessage`; refresh re-posts the record while the hash matches and takes it back otherwise, comparing type and text before clearing.
  - verify: T1's tests pass; the rest of `GeoWrangle_Test` and `GeoWrangleParams_Test` green.
  - size: L
- [ ] M991.P1.T3 — Survey other cook-only error nodes
  - files: `Engine/Nodes/Geometry/*.cpp` (read-only survey)
  - approach: grep the nodes that call `setPersistentMessage` from a render action and clear it only there (`setPersistentMessage` plus `clearPersistentMessage` in render functions); list them with file and line in the PR description and file one inbox entry per node needing a fix.
  - verify: the list is in the PR description.
  - size: S

**Verification gate:** remote gate `tools/ci/remote/build.sh fast --tests` green, PR CI green. Not applicable: GUI bench, screenshots (a message on the node changes, no layout change).
