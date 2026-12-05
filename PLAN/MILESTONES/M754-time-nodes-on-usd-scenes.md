# M754 - Time Nodes On USD Scenes

FrameHold, TimeOffset, TimeWarp and Retime accept a USD scene input and author their time change
into the scene. The 3D viewer, every Hydra render (USDRender, the viewport) and USDWrite then all
see the same retimed animation. Today the scene path cannot express time at all. A
`ScenePayload` is time-independent: consumers pick the time when they query it
(`Engine/ScenePayload.h` ~127-131). Its layers are composed as plain sublayers of one root, with
no offsets (`SceneOps::getSubLayerPaths` ~1413, `SceneOps::compose` ~1494,
`SceneStage::sync` ~551-660). An identity at another time therefore returns the same layers
(`EffectInstanceRenderScene.cpp` ~256-300). For that reason M726 - Polymorphic FrameHold And
TimeOffset made the time route nodes refuse scenes (`Engine/Nodes/Time/TimeRouteNode.h` ~49-117,
`sceneRefusal()`). This milestone adds time remapping to the payload. A constant offset or speed
becomes an `SdfLayerOffset` on every upstream layer, which is exactly what USD's sublayer arc
does and what USDRead's frame offset already authors (`USDRead.cpp` ~690-697). Holds and curves
become a piecewise time map, authored as value clips or baked samples (P3.T1 decides). USDWrite
writes both out. User decision 2026-12-03 (F21 - Geometry Operators UAT, hybrid time nodes;
inbox 2026-12-03T14:00:01Z, refs M726).

## Scope

**In:**
- Payload plumbing: each layer entry composes with a time offset (offset, scale) that a time node applies to everything below it, folded into the stack and content hashes. `SceneOps::compose`, `SceneStage`, `SceneQueryPool` and every Sdf-level reader of time samples honour it.
- TimeOffset on scenes: Time Offset as `SdfLayerOffset(offset)`, Reverse Input as scale −1 about the input's range.
- Retime on scenes with a constant Speed and Continue before and after: one `SdfLayerOffset` (scale = 1/speed, offset from Original In / New In).
- FrameHold (First Frame, Increment), TimeWarp (Lookup curve), Retime with an animated Speed or Hold / Loop / Bounce / Black outside the range, an animated TimeOffset, and Clip To Input Range: a piecewise time map from stage time to source time, authored by the mechanism P3.T1 picks.
- Black outside a range (Retime Before/After Black, TimeOffset Clip To Input Range): the scene's root prims are invisible (time-sampled `visibility`) over those times.
- Filters on TimeWarp and Retime: Nearest maps to whole source frames (a stepped map). Fractional, Blend and Box read the fractional source time, which USD interpolates. Frame blending has no scene equivalent, and the node docs say so.
- Frames ↔ time codes go through the scene's `timeCodesPerSecond` and the project frame rate (`SceneOps::frameToTimeCode`), as USDRead does.
- Live textures in retimed layers are prepared at the source frame their URI names, not the render frame.
- USDWrite writes the offsets (layered: `SetSubLayerOffset` on the written sublayers; flattened: applied to the samples) and the holds and curves (clip layers written as sidecars with rewritten asset paths, or baked samples).
- Docs and tooltips of the four nodes; the TimeRouteNode refusal is removed for FrameHold and TimeOffset.
- Unit tests per phase and a GUI check in the 3D viewer and through USDRender.

**Out:**
- TimeWarp and Retime on native geometry and VDB: M753 - Time Nodes On Geometry.
- The other time nodes (FrameRange, AppendClip, FrameBlend, TimeBlur, NoTimeBlur, SlitScan, VectorGenerator) on scenes: they keep refusing scene inputs.
- Rescaling `velocities` / `accelerations` attributes by the speed: USD's own layer offsets do not rescale them, and the result matches that.
- Per-prim retiming (a prim pattern on the time node): the whole input scene is retimed.
- Re-evaluating upstream scene nodes at another time: payloads are time-independent (animation is authored as time samples), so only USD time remapping is needed. P1.T3 audits this.

**Edge cases:**
- Chained time nodes: offsets compose (`SdfLayerOffset::operator*`). A curve over an offset composes the map with the offset. A layer appended downstream of a time node is not retimed.
- A merge whose inputs are retimed differently: each input's entries keep their own offsets.
- Scale must be finite and non-zero: an `SdfLayerOffset` with scale 0 has no valid inverse (`PcpErrorInvalidSublayerOffset`). So FrameHold never uses a layer offset; it uses the time map. Speed 0 on Retime takes the same path.
- A negative scale (Reverse, negative speed) is a valid offset.
- Default values (non-sampled attributes) are unaffected by any remapping. Only time-sampled values and time-dependent arcs move.
- Upstream layers that already carry sublayer offsets (USDRead's frame offset, file sublayers) compose with the new offset; USDWrite's existing `authoredOffset` (`USDWriteExportPlan.cpp` ~102-107) composes them.
- Different `timeCodesPerSecond` between layers: USD's rate conversion across the sublayer arc still applies on top of the offset.
- An animated TimeOffset or Speed is not linear: it takes the time-map path.
- Motion blur: Hydra samples sub-frame times. The time map must have knots dense enough for curved lookups (P3.T2) so the shutter interval maps correctly.
- Retime / TimeOffset Reverse / Clip To Input Range on a scene with no known range (no start/end time codes): those controls are skipped, as for unbounded image inputs.
- Edits on the time node move only the time node's entry hash, so upstream layers are not re-authored; the viewer stage updates offsets without reopening (`SceneStage`).
- Renders cancel fast: building a time map or a clip layer checks abort.

**Assumptions:**
- Scene payloads are time-independent: every scene node authors its animation as time samples, never only the evaluated frame (`ScenePayload.h` ~127-131). P1.T3 confirms this for every `renderScene` implementation and lists any exceptions.
- M753 - Time Nodes On Geometry changes TimeWarp/Retime's data-kind declarations (`TimeSampledEffect.h` ~84-140) too. Whichever lands second merges the other's declarations; neither may drop the other's kinds.
- Behaviour follows the USD sublayer time offset/scale for linear retimes. For holds, it follows "evaluate the attributes at the held time" (values as authored at the source time). See Decisions.

## Decisions

- 2026-12-03 — Author into the scene (user): the time change is authored into the USD scene (layer offsets, value clips or baked samples), not applied by evaluating the input at a remapped time, so the viewer, Hydra and USDWrite all agree.
- 2026-12-04 — FrameHold cannot be a scale-0 layer offset: USD requires an invertible offset for a sublayer (a scale-0 offset's inverse is invalid, `PcpErrorInvalidSublayerOffset`), so holds and every non-linear map go through the time-map path (P3).
- 2026-12-04 — Frame-blend filters read the fractional time: Blend and Box average images, which has no meaning for a USD scene. On a scene they read the fractional source time and USD interpolates the samples. Nearest rounds to whole source frames.
- 2026-12-04 — Black on a scene hides it: an empty image's scene counterpart is a scene that draws nothing over those times. Time-sampled invisibility on the root prims does that without removing prims that downstream nodes may target. Planner: confirm with the user.
- 2026-12-04 — The offset lives on the payload link, not copied into each entry: a time node adds one link that applies its offset to the whole base stack, so a chain of N nodes still holds N entries (no N² copies). The per-entry offsets are composed when the sublayer list is built.

## Phase 754.1: Payload time offsets

- [ ] M754.P1.T1 — Time offsets on payload links, hashes and compose
  - files: `Engine/Nodes/Scene/ScenePayloadImpl.h` (`SceneLayerEntry` ~122, `ScenePayloadImpl` ~170), `Engine/Nodes/Scene/SceneOps.h` / `SceneOps.cpp` (`appendLayer`, `getSubLayerPaths` ~1413, `compose` ~1494-1520, the wrapper at ~4026), `Engine/ScenePayload.h` (doc comment), new `Tests/Scene/SceneTimeOffset_Test.cpp` registered in `Tests/CMakeLists.txt`
  - approach: add `SceneOps::retimeStack(const ScenePayload& base, const PXR_NS::SdfLayerOffset& offset)`. It returns a payload whose new link carries the offset for every entry below it, with no layer of its own; check how `ScenePayloadImpl` links handle an empty `top` and keep `numLayers` right. Add `SceneOps::getSubLayerOffsets(payload)`, parallel to `getSubLayerPaths`, composing the offsets of every retime link above each entry (outer offset × inner). Fold each link's offset into `stackHash` and `contentHash` (identity offsets hash as before, so unchanged graphs keep their hashes). `compose()` and the ~4026 wrapper set `SetSubLayerOffset` for each sublayer. Reject (return an error) a non-finite or zero scale. No pxr types in `Engine/ScenePayload.h`.
  - verify: `SceneTimeOffsetTest`: a layer with `xformOp:translate` samples at frames 1..10 composed through `retimeStack(offset 5)` reads frame 1's value at stage time 6; chained offsets compose (offset 5 then scale 2); a layer appended after the retime is not offset; the stack hash differs from the un-retimed one and is equal for equal offsets; an identity offset keeps the original hash; scale 0 is refused.
  - size: L

- [ ] M754.P1.T2 — SceneStage, the query pool and live textures honour offsets
  - files: `Engine/Nodes/Scene/SceneStage.cpp` / `.h` (`isSyncedTo` ~545, `sync` ~551-660: `_subLayerPaths`, lineage layers, `_root->SetSubLayerPaths`), `Engine/Nodes/Scene/SceneQueryPool.cpp` / `.h` (`borrow` ~119 and its stage key), the live-texture preparation path (`LiveTextureStore::prepare` callers, `SceneOps::getLiveTextures`), `Tests/Scene/SceneTimeOffset_Test.cpp`
  - approach: `SceneStage` keeps the composed offsets beside `_composedSubLayerPaths`. When only offsets change, it sets `SetSubLayerOffset` inside the existing `SdfChangeBlock` without replacing the paths, and `isSyncedTo` (~545) compares offsets too. The query pool keys stages on the stack hash, which now holds offsets; check that, and that a lease never serves a stage composed with other offsets. Live textures authored in a retimed layer: the frame a URI names is the source frame. Make whatever prepares textures for a render or viewport frame map the frame through the entry's composed offset before `prepare(sources, frame)`.
  - verify: tests: a `SceneStage` updated from an un-retimed to a retimed payload of the same layers reads the shifted value without reopening the stage (count opens with `SceneOps::getStageOpenCount()`); two borrows of the same layers with different offsets get stages reading different values; a retimed live texture prepares the source frame (a varying Constant/ramp source whose URI frame is checked).
  - size: L

- [ ] M754.P1.T3 — Audit Sdf-level time reads and time-dependent payloads
  - files: `Engine/Nodes/Scene/*.cpp` (every `ListTimeSamplesForPath`, `QueryTimeSample`, `GetTimeSamples` on layers rather than on the composed stage: about 10 sites), every `renderScene` implementation under `Engine/Nodes/Scene/`, `Tests/Scene/SceneTimeOffset_Test.cpp`
  - approach: for each site reading samples from a layer directly, decide whether it must map times through the entry's composed offset (e.g. digests over sample times, projection bakes) and fix those. Also check every `renderScene` that reads `args.time`: does it author content that exists only at the evaluated time? List the exceptions in the PR. For each one, either make it author samples over its range or make the time nodes refuse that input with a message naming the node. Comments follow the comment policy.
  - verify: a test per fixed site showing its result follows a retime; the PR lists every audited site with its verdict; `git grep -n "QueryTimeSample\|ListTimeSamplesForPath" Engine/Nodes/Scene` matches the list.
  - size: M

**Verification gate:** build + `SceneTimeOffset_Test`, the whole `Tests/Scene` ctest set (stack hashes moved only for retimed payloads), PR CI green.

## Phase 754.2: Linear offset and speed

- [ ] M754.P2.T1 — TimeOffset on scenes
  - files: `Engine/Nodes/Time/TimeOffset.cpp` / `.h`, `Engine/Nodes/Time/TimeRouteNode.h` (~49-117: refusal, `renderScene`), `Engine/Nodes/Time/FrameHold.cpp` (keeps refusing until P3.T3), `Tests/Scene/SceneTimeNodes_Test.cpp` (new, registered in `Tests/CMakeLists.txt`)
  - approach: let `TimeRouteNode` subclasses opt in to scene inputs (a virtual `acceptsScenes()`, false by default). TimeOffset opts in. Its `renderScene` evaluates input 0 at the same time and returns `SceneOps::retimeStack(input, offset)`. The offset is Time Offset frames converted to time codes (`frameToTimeCode` and `timeCodesPerSecond`, as `USDRead.cpp` ~690-697 does). With Reverse Input, the scale is −1 about the input scene's range (stage start/end time codes), skipped when it has none. An animated Time Offset or Clip To Input Range is not linear: until P3.T3, those settings refuse the scene with a message saying so. Scene identity hops (`isIdentity` at another time) must not apply to scene inputs; the node authors instead.
  - verify: tests through a USDRead of an animated fixture: TimeOffset +10 shows frame 1's transform at frame 11 in a composed stage query; Reverse Input mirrors the range; downstream USDSetAttribute samples are not shifted; image/geometry behaviour of TimeOffset is unchanged (existing TimeOffset tests pass).
  - size: M

- [ ] M754.P2.T2 — Constant-speed Retime and TimeWarp scene inputs
  - files: `Engine/Nodes/Time/Retime.cpp` / `.h`, `Engine/Nodes/Time/TimeWarp.cpp` / `.h`, `Engine/Nodes/Time/TimeSampledEffect.cpp` / `.h` (~84-140: data kinds, a `renderScene` for scene inputs), `Tests/Scene/SceneTimeNodes_Test.cpp`
  - approach: TimeSampledEffect gains a scene input kind and a `renderScene` that asks the subclass for its time map over the stage range. Retime with a non-animated Speed and Continue before and after returns one `SdfLayerOffset`: source = Original In + (stage − New In) × speed, so scale = 1/speed and offset = New In − Original In / speed, in time codes. Reverse makes the speed negative. Speed 0, an animated Speed, Hold/Loop/Bounce/Black outside, and TimeWarp refuse the scene with a "needs a time map" message until P3.T3. Coordinate the data-kind declarations with M753 - Time Nodes On Geometry (see Assumptions).
  - verify: tests: Retime speed 2 from New In 1 shows source frame 9 at stage frame 5; speed 0.5 interpolates half frames; Reverse runs backwards; the refusal message for a non-linear setting; existing Retime/TimeWarp image tests pass.
  - size: M

**Verification gate:** build + `SceneTimeNodes_Test`, `SceneTimeOffset_Test`, existing `Tests/*Time*` and `Tests/GeoTrailGraph_Test`, PR CI green.

## Phase 754.3: Holds and curves

- [ ] M754.P3.T1 — Decide value clips or baked samples for time maps
  - files: a prototype test `Tests/Scene/SceneTimeMapSpike_Test.cpp` (kept only if it becomes a real test), the milestone's Decisions (recorded by the PM from the report)
  - approach: read `.local/docs/usd/api/_usd__page__value_clips.html` and `class_usd_clips_a_p_i.html` first. Prototype both on a heavy animated scene (a deforming mesh of about 1M points over 100 frames, and a 500-prim transform rig). (a) Value clips: one anonymous clip layer holding the upstream's time-sampled attributes, authored on each root prim with explicit `active`/`times` from the map, anchored in the time node's layer. Check the anchor-strength rule (clip data is just weaker than the anchor layer's local opinions, stronger than the layers below). (b) Baked samples: the composed upstream evaluated at the mapped time for every animated attribute at each knot, written into the time node's layer. Measure author time, memory, the viewer's per-frame query time, Storm and Cycles render correctness (including motion-blur sub-frames), and how USDWrite would save each. Recommend one with numbers; never pick on a hunch.
  - verify: a report in the PR with the measurements and the recommendation; the prototype shows the retimed value at three stage times matching the map for both mechanisms.
  - size: L

- [ ] M754.P3.T2 — Piecewise time maps in the payload
  - files: `Engine/Nodes/Scene/SceneOps.h` / `.cpp` (a `SceneTimeMap` of (stage time, source time) knots with jump discontinuities, and `SceneOps::remapStackTime(payload, map, abort)`), `Engine/Nodes/Scene/SceneStage.cpp`, `Engine/Nodes/Scene/SceneQueryPool.cpp`, `Tests/Scene/SceneTimeOffset_Test.cpp`
  - approach: implement the mechanism P3.T1 chose. The map hashes into the stack hash. Knots: every frame of the input's range, every key of the driving curve, and sub-frame knots where the curve deviates from the chord by more than a small tolerance, so motion-blur shutter times map correctly. A stepped map (Nearest) uses jump discontinuities at half frames. Black spans author time-sampled `visibility = invisible` on root imageable prims, with `inherited` restored at the span's end. Building the map and any clip or baked layer checks abort, and the result is cached by the upstream content hash plus the map hash.
  - verify: tests: a constant map (hold) reads the held frame at every stage time; a curved map matches the curve at sub-frames within tolerance; a stepped map reads whole frames; a Black span hides the root prims and restores them; a cancelled build returns promptly.
  - size: L

- [ ] M754.P3.T3 — FrameHold, TimeWarp and non-linear Retime / TimeOffset on scenes
  - files: `Engine/Nodes/Time/FrameHold.cpp` / `.h`, `Engine/Nodes/Time/TimeWarp.cpp`, `Engine/Nodes/Time/Retime.cpp`, `Engine/Nodes/Time/TimeOffset.cpp`, `Engine/Nodes/Time/TimeSampledEffect.cpp`, `Engine/Nodes/Time/TimeRouteNode.h`, `Tests/Scene/SceneTimeNodes_Test.cpp`
  - approach: FrameHold opts in to scenes. First Frame with Increment 0 is a constant map; Increment n holds each block of n frames (a stepped map). TimeWarp builds the map from its Lookup curve. Retime builds it from the integrated Speed and Before/After (Hold flat, Loop/Bounce repeated, Black hidden). TimeOffset uses the map for an animated offset and for Clip To Input Range (Black outside the input's range). Filters: Nearest makes a stepped map; Fractional, Blend and Box make an interpolated one. Remove every interim "needs a time map" refusal from P2.
  - verify: tests per node and setting against a composed-stage query at chosen frames (FrameHold 5 shows frame 5 at frames 1 and 50; Increment 3 steps; TimeWarp with a keyed lookup; Retime Hold / Loop / Bounce / Black; TimeOffset Clip To Input Range hides outside); a Hydra Storm render of the retimed scene matches the composed value (bounding box of a moving cube).
  - size: L

**Verification gate:** build + `SceneTimeNodes_Test`, `SceneTimeOffset_Test`, the USDRender Storm suite; PR CI green.

## Phase 754.4: USDWrite and user-facing checks

- [ ] M754.P4.T1 — Write retimed scenes
  - files: `Engine/Nodes/Scene/USDWrite.cpp` (sublayer offsets ~2150-2183, flatten ~2068-2150, `clipTimeSamples`), `Engine/Nodes/Scene/USDWriteExportPlan.cpp` (`authoredOffset` ~102-107, the stack copy ~166-207), `Tests/Scene/USDWrite_Test.cpp`
  - approach: layered mode: each written sublayer gets its composed payload offset multiplied into the offset it already writes (`authoredOffset`). Flattened mode: samples are mapped through the offset when copied. Time maps: write what P3.T1 chose. Clip layers are saved as sidecar files beside the other sidecars, and the clip asset paths are rewritten with Path Mode the way sidecars are (`stackOfLayer` in the asset-path visitor ~2043). Baked samples need nothing extra. The written frame range (`clipTimeSamples`) is in stage time. Old project values are never imported.
  - verify: round-trip tests: write TimeOffset, Retime (speed 2), FrameHold and TimeWarp scenes in layered and flattened modes; reopen with plain `UsdStage::Open`; attribute values at five stage frames equal Natron's composed stage; sidecar clip files exist and resolve relatively.
  - size: L

- [ ] M754.P4.T2 — Docs and tooltips for the four nodes on scenes
  - files: `Engine/Nodes/Time/docs/FrameHold.md`, `TimeOffset.md`, `TimeWarp.md`, `Retime.md`, the nodes' tooltips, `Engine/Nodes/Time/TimeRouteNode.h` (class comment ~49-55, `sceneRefusal`)
  - approach: each doc gets a "On USD scenes" section: what is authored (offset or time map), that default values do not move, the filter mapping (Nearest whole frames; Fractional/Blend/Box read fractional time), Black hides the scene, and that downstream nodes are not retimed. Update the TimeRouteNode comment and refusal text for the nodes that still refuse. Mention no other application. Leave the "Port audit" table in `FrameHold.md` to its own inbox fix unless it is already gone.
  - verify: `git grep -n "On USD scenes" Engine/Nodes/Time/docs` lists all four; `git grep -n -i "nuke\|houdini\|solaris" Engine/Nodes/Time/docs/{FrameHold,TimeOffset,TimeWarp,Retime}.md` adds no new match.
  - size: M

- [ ] M754.P4.T3 — GUI check in the 3D viewer and through USDRender
  - files: `Tests/gui/m754_time_nodes_on_scenes.py`, a small animated `.usda` fixture under `Tests/fixtures/` (a cube translating over 1-48; reuse one if it exists)
  - approach: under the Xvfb harness (`Tests/gui/guitest.py`): USDRead → TimeOffset (+10) → viewer in 3D; step to frames 11 and 20 and check the cube's drawn position equals the source at 1 and 10 (read through the scene query API the GUI tests already use, and a screenshot). Repeat for FrameHold (held), TimeWarp (keyed lookup), and Retime (speed 2, Hold after). Then USDRender (Storm) on the TimeOffset chain at frame 11 matches the source frame 1 render (pixel compare). Wait on real render completion, never fixed sleeps. Save one screenshot per node.
  - verify: the script passes in a remote gate's `--gui` run; screenshots sent one file each.
  - size: M

**Verification gate:** PR CI green; a remote gate with `--gui` running `m754_time_nodes_on_scenes.py` passes along with the full ctest; the four screenshots are sent to the user one file each and approved; a UAT AppImage with its steps `.md` is accepted by the user.
