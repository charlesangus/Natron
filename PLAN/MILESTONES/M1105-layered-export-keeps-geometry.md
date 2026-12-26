# M1105 - Layered Export Keeps Geometry

Make `USDWrite`'s default Layered mode write the geometry that `GeoToUSD` made. Today the file only points at it, with a link that works nowhere else.

Found on 2026-12-26 while reproducing the Tantive IV report. `USDRead` → `USDToGeo` → `GeoToUSD` → `USDWrite`, all defaults, writes a file whose sublayers start with `@natrongeo:geotousd2-24822e29f223065f.natrongeo:SDF_FORMAT_ARGS:packed=instancer&root=/GeoToUSD1@`. That names geometry in the running session. Any other program, or Natron after a restart, can't open it, so the edits are lost without a warning. Flattened mode is right.

The cause is in `USDWriteExportPlan.cpp`: `appendLayerStack()` copies a sublayer into the file only when `IsAnonymous()` says so. A `natrongeo:` layer isn't anonymous to USD, so it is taken for a file on disk.

## Scope

**In:**
- Geometry layers written into the file in Layered and Flatten Layers modes, wherever they appear: as sublayers, and as references or payloads (`GeoToUSD`'s Load As Reference, `USDReference`, `USDXformPrim`, component nodes).
- Every frame of animated geometry in the written range.
- A failed write, naming the layer, if a session-only layer would still end up in a file.

**Out:**
- Where VDB volume files go: `GeoToUSD` already writes those, and their paths are kept.
- Writing geometry to a separate file of its own. A USDConfigureLayer save path already does that.
- Reopening files that were written broken: their geometry isn't in them.

**Edge cases:**
- The same geometry layer reached twice, through a sublayer and a reference: written right in both places.
- A geometry layer inside a region with a Save Path: goes to that region's file.
- A geometry layer above or below a layer break: kept or stripped as an anonymous layer would be.
- A layer break, sidecar files and time code scaling: unchanged.

**Assumptions:**
- `GeoToUSD`'s layer holds one frame for Sublayer and Load As Reference styles; USDWrite samples time-keyed geometry layers over its own range at write time (M1105.P1.T3).

## Phase 1105.1: The export

- [x] M1105.P1.T1 — Treat geometry layers as the session's own when writing
  - files: `Engine/Nodes/Scene/USDWriteExportPlan.cpp` (`appendLayerStack` ~162-195, `anonymousArcs` ~248-275, ~305-345), `Engine/Nodes/Scene/USDWriteFiles.cpp` (~81), `Engine/Nodes/Scene/SceneOps.{h,cpp}` (`IsAnonymous` uses ~632, ~1648, ~1699, ~1765), `Engine/Nodes/Geometry/GeoSdfFileFormat.{h,cpp}` (`GeoLayers`), `Tests/Scene/USDWrite_Test.cpp`, `Tests/Scene/USDWriteExportPlan_Test.cpp`
  - approach:
    - Add one predicate for "this layer lives only in this session": anonymous, or a `GeoLayers` identifier. Give it a layer form and an identifier form, and don't match on the string in more than one place.
    - Use it at every place in the export that asks whether a layer or asset path is anonymous. Check each `IsAnonymous` in `SceneOps.cpp` too, and change only those the export goes through; note in the commit message why any other is left.
    - `TransferContent` from a geometry layer into an anonymous copy must give ordinary specs, since `GeoSdfData` is read-only and made on demand.
  - verify: gtests that write `GeoToUSD` output in Layered and Flatten Layers modes, drop the nodes, reopen the file and find the mesh's points, normals and primvars. Cover: over a `USDRead`, on its own, Load As Reference, under `USDXformPrim`, with a Save Path region, and geometry animated over three frames.
  - size: L

- [x] M1105.P1.T2 — Fail a write that would leave a session-only link
  - files: `Engine/Nodes/Scene/USDWriteFiles.cpp` (before the files are saved, ~1550-1800), `Tests/Scene/USDWrite_Test.cpp`
  - approach: before saving, check each output layer's sublayers, references and payloads with M1105.P1.T1's predicate. On a hit, fail the render with a message naming the layer and the prim, and leave an existing file on disk untouched. Live texture URIs are asset values rather than layers and keep their own handling.
  - verify: a gtest that plants an anonymous sublayer in an output layer gets the error, and the old file is unchanged; every existing `USDWrite` test passes.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests` is green. Then a Layered write of `.local/tmp/tiv-repro/mini.usdc` through `USDToGeo` → `GeoNormals` → `GeoToUSD` on the gate's AppImage opens in `.local/tmp/usdinspect/venv` with the new normals and no `natrongeo:` or `anon:` text in any written file.

- [x] M1105.P1.T3 — Sample animated geometry layers over the written range
  - size: L
  - files: `Engine/Nodes/Geometry/GeoSdfFileFormat.{h,cpp}`, `Engine/Nodes/Geometry/GeoToUSD.cpp`, `Engine/Nodes/Scene/USDWrite.cpp`, `Engine/Nodes/Scene/USDWriteExportPlan.cpp`, `Engine/Nodes/Scene/USDWriteFiles.cpp`, `Tests/Scene/USDWriteGeometry_Test.cpp`
  - approach: a GeoToUSD serving a time-keyed layer registers a sampler with `GeoLayers` (factored from its Copy path's gather/convert/author); USDWrite, after evaluating the scene and outside the read barrier, asks for an anonymous layer sampled over its own first..last frame for each `natrongeo` identifier and the export copies that in place of the one-frame layer, in Layered, Flatten Layers and Flattened. Cancellable; no GIL/barrier deadlock.
  - verify: gtests — animated geometry in Sublayer, Copy and Load As Reference styles keeps every frame in each mode; a Manual range past the project end keeps its last frame; static geometry writes no samples; one layer reached by sublayer and reference has samples in both; an abort leaves the old file.

## Decisions
- 2026-12-26 — T1/T2 (bfeac67ee8, uncompiled): one session-layer check (`SceneOps::isSessionLayer`) used across the export; tests in new USDWriteGeometry_Test.cpp; the session-layer refusal is tested with a released anonymous reference, since missing sublayers are dropped by the planner. Found: the "layer already holds the range" assumption is false for Sublayer and Load As Reference styles (one layer per frame, no samples), so animated geometry keeps frame 1 only; design call sent to a consultant.
- 2026-12-26 — Animated geometry design (consultant): write-time sampling via a GeoLayers sampler (option c), not per-frame scene re-evaluation (cost on big scenes) nor serving the range live (slows every edit). Flattened mode gets the same fix rather than a follow-up.
- 2026-12-26 — T3 at 7b2dd6fa6e (uncompiled). Two gaps sent to a fixer before the gate: a pruned sampler made the write silently keep one frame, and Copy mode sampled over the project range rather than the written range.
- 2026-12-26 — Sampler gaps fixed (c261a8354a, uncompiled): one sampler per GeoToUSD node keyed by node id (time-keyed layer keys now `<node id>+<settings hash>-f<frame>`), living until the node is destroyed; a reached time-keyed layer with no sampler fails the write; Copy mode registers a sampler for its copied layer so the written range wins.
- 2026-12-26 — Gated together with the other F68 members on a combined f68-integration branch (user: save runner time); each member still merges into the Feature branch by its own PR.
