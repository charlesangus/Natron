# M879 - Texture Painting UAT Round 2

Fixes the F11 - Texture Painting UAT feedback from 2026-12-18, given by the user on the round-8 AppImage built from 57755c7d32. Member of F11. It branches from `ship/f11-texture-painting`, the branch PR #502 ships, and merges back into it.

## Feedback (user, 2026-12-18, verbatim)

- geotexturepaint - "over base" renders the stroke unpremultiplied if there's no base (should be premultiplied)
- usdtexturepaint - animated mode, changing frames is very slow, long "scene updating", slow to update viewer, etc.
- control clashing - the new viewer select/transform etc controls are active at the same time as the paint, which is wrong; the idea is that a node with its own on-screen controls uses the "node handle" setting to show its own controls and hide the others, that's what this should do
- some kind of cache issue or similar with geotexturepaint, painted some solid strokes, then some clones, then the clones started looking corrupted (no longer affecting the solid strokes, patchy) and after that the node no longer seemed to update in the viewer (new strokes had no effect), just stuck on "updating scene"
- clone should still be able to paint _from_ other frames even in static texture mode
- 3d viewer becomes very slow to update once there are texture paint nodes involved, switching from viewing geotexturepaint on a one-poly card to a usdtexturepaint on a cube primitive takes doubledigit seconds+; deleting the viewer fixes it temporarily
- UV tools: they can't be tested without the UV viewer, so they are accepted as they are. Checking them is filed for F46 - UV Editor.

## Scope

**In:** the six defects above.

**Out:**
- UV tool checks, which belong to F46.
- New brushes or modes.

## Tasks

## Phase 879.1: Behaviour fixes

- [x] M879.P1.T1 — Over Base serves premultiplied
  - files: `Engine/Nodes/Scene/SceneNodeAuthoring.{h,cpp}`, `Tests/Scene/USDTexturePaint_Test.cpp`, `Tests/Scene/GeoTexturePaint_Test.cpp`
  - approach: `isPremultipliedPaintSource` returns true for any paint node, in both output modes. Consumers that read opacity already opt out.
  - verify: the flipped assertion passes, and a GeoTexturePaint case with Over Base, no base and a soft brush has no stored texel whose colour exceeds its alpha.
  - size: S
- [x] M879.P1.T2 — Painting is the paint node's Node Handle
  - files: `Gui/NodeViewerContext.cpp`, `Gui/SceneViewport.cpp`, `Gui/ViewerTab.cpp`, `Tests/SceneGizmo_Test.cpp`, `Tests/gui/` (a new script plus the existing paint scripts)
  - approach:
    - Register both paint plug-ins as handle tools. `drawsHandleOf` accepts a TexturePaintBase.
    - Painting, the clone-source press, the tablet path and the brush overlay act only when the tool is Node Handle and the handle node is the paint node.
    - Opening a paint panel switches the tool to Node Handle (user, 2026-12-18).
  - verify: in Translate a gizmo drag adds no stroke. In Node Handle no gizmo is drawn and a drag paints. The existing paint GUI scripts still pass.
  - size: M
- [x] M879.P1.T3 — Clone from other frames in Static mode, Base included
  - files: `Engine/Nodes/Scene/USDTexturePaintInteract.cpp`, `Engine/Nodes/Scene/TexturePaintBase.cpp`, `Engine/Nodes/Scene/GeoTexturePaint.cpp`, `Engine/Nodes/Scene/TexelSplat.cpp`, `Tests/Scene/USDTexturePaintInteract_Test.cpp`, `Tests/Scene/USDTexturePaint_Test.cpp`
  - approach:
    - The paint-through source keeps the user's Time Offset. Static mode converts it to an absolute frame, and Animated mode leaves it relative.
    - Clone from Base reads base pages built at the source frame, keyed per source frame (user, 2026-12-18: Base too).
  - verify: frame 5 with relative offset 3 clones from frame 2 for both the paint-through source and Base. A pixel test confirms it.
  - size: L

## Phase 879.2: Viewer and sync performance

- [x] M879.P2.T1 — Counters for live identifiers, prepare pin waits and lost syncs
  - files: `Engine/Nodes/Scene/StormTextureBudget.cpp`, `Engine/Nodes/Scene/StormPtexBudget.cpp`, `Engine/Nodes/Scene/LiveTextureStore.cpp`, `Engine/Nodes/Scene/TexturePaintBase.cpp`, `Gui/SceneViewport.cpp`
  - approach: publish the per-scope identifier count, the Storm texture objects allocated by lookups, `syncLost` and `syncIncomplete`, the prepare pin-wait time and the running pen-up sync count.
  - verify: a GUI script reads them.
  - size: M
- [x] M879.P2.T2 — Viewer stops growing per node switch
  - files: `Engine/Nodes/Scene/StormTextureBudget.cpp`, `Engine/Nodes/Scene/StormPtexBudget.cpp`
  - approach: drop live identifiers whose prim is removed or renamed, and look textures up without allocating ones that no current material uses. Check the pxr texture-registry source before relying on load-on-allocate.
  - verify: switching between a card and a cube N times keeps the identifier count and Storm texture bytes flat.
  - size: M
- [x] M879.P2.T3 — The sync thread cannot wedge on a pinned prepare
  - files: `Gui/SceneViewport.cpp`, `Engine/Nodes/Scene/LiveTextureStore.cpp`, `Engine/Nodes/Scene/TexturePaintBase.cpp`, `Engine/Nodes/Scene/TexelSplat.cpp`
  - approach:
    - The viewer's `prepare` gets an abort that fires on a newer request or on quit.
    - The pin wait ends per sync.
    - `PageSync::started` fails once its painter is gone.
    - Then fix any clone corruption the P2.T1 counters show.
  - verify: back-to-back solid and clone strokes in a GUI script keep updating, with `syncLost` at 0 and the cloned pixels correct.
  - size: M
- [x] M879.P2.T4 — Animated frame changes reuse unchanged versions
  - files: `Engine/Nodes/Scene/LiveTextureStore.cpp`, `Engine/Nodes/Scene/TexturePaintBase.cpp`, `Gui/SceneViewport.cpp`, `Tests/gui/m819_paint_perf.py`
  - approach:
    - Frames with identical content share a version, so stepping does not prepare.
    - In-place commits work in Animated mode, keyed on the frames each stroke covers.
  - verify: stepping across unchanged frames gives no prepare and no new version. Timings come from the GPU VM.
  - size: L

## Decisions
- 2026-12-18 — Diagnoses (two opus consultants), recorded as tasks above.
  - **Over Base unpremultiplied:** `isPremultipliedPaintSource` covers Paint Only only. M819 had left this as a known latent issue.
  - **Control clash:** the paint nodes are not handle tools.
  - **Clone in Static mode:** `paintThroughSourceFor` overwrites the user's offset with the current frame.
  - **Viewer slowdown:** each viewer's live-identifier list never drops a removed material, and lookups allocate Storm textures.
  - **Stuck "updating scene":** the sync thread's `prepare` waits with no limit on a pin that, since M819, always matches.
  - **Animated mode:** it skips every M819 fast path, so each frame is a new version plus a full prepare.
- 2026-12-18 — User decisions:
  - Opening a paint panel switches the viewer to Node Handle (Auto-switch).
  - Clone from other frames covers Base too: base pages are built per source frame.
- 2026-12-18 — Gate 50365870366 (2e4c3d70a0) failed to compile: `SceneGizmo_Test.cpp:888` called the private `SceneViewport::offersTransformTool`. Made public at 1c1bfc5b71 on milestone/m879-texture-painting-uat-round-2; gate re-run with the same 12 paint GUI scripts.
- 2026-12-18 — Gate 50381729662 (1c1bfc5b71): 9/12 GUI scripts green, ctest 1463/1464 (USDRenderViewerRefine flake, filed). The three m879 scripts failed on script bugs: an earlier Owner-target gizmo drag inserted a USDEditTransform that took over Node Handle; the viewer reconnect hit an occupied input; the clone colour check assumed grey-axis blends under the ACES config. Fixed at e2bd94cbc0; GUI-only re-gate from 50381729662.
- 2026-12-18 — GUI re-gate 50390063198: node_handle 29/0 and clone_after_solid 49/0. viewer_switch failed 6× with "Used expired 'Mesh' prim </Cube>" on every switch to GeoTexturePaint1. Cause: stage edits reach Hydra only inside Render(), but texture streaming reads the scene first. Fixed at 6469752fc6: SelectionEngine::applyStageEdits runs before the draw filter and texture streaming. Test: SceneViewportStorm.TheStageEditsReachHydraBeforeTheTextureStreamingReadsTheRows. Full gate re-run.
- 2026-12-18 — Gate 50397170596 at 6469752fc6: all 12 paint GUI scripts green (viewer_switch 87/0, node_handle 29/0, clone 49/0). ctest 1463/1464; the one failure is USDRenderMoonRayDeepTest, the known flake M678 is fixing. P1.T1–P2.T3 are done (49ddd93eb6, 2e4c3d70a0, 1c1bfc5b71, e2bd94cbc0, 6469752fc6). P2.T4 is next. Its GPU-VM timing line is dropped: no GPU-host timing gates.
- 2026-12-18 — P2.T4 at bf7ec9c495, not compiled yet. In Animated mode each frame gets a key covering the node settings, the layer tree and the strokes drawn on it, and frames with equal keys share a texture version. Frame keying switches off when anything varies per frame: expressions, links, animated knobs or lifetimes, a frame-varying input, baked records, or shape animation. In-place commits freeze the current frame's version at pen-down; at commit the new key adopts the patched version, and other frames that shared it get a fresh version. Known limits, for the review: other frames sharing the frozen version briefly show the patch mid-stroke, and a frame first rendered mid-stroke may miss the patch. Gate re-run with m819_paint_perf added.
- 2026-12-18 — Gate 50412574912 at bf7ec9c495: ctest all green, and all 13 paint GUI scripts pass, including m819_paint_perf 188/0. P2.T4 done.
- 2026-12-18 — Codex review round 1: 3 major, all valid and fixed with tests at 40734357a4. (0) Overlapping strokes' syncs shared one freeze; each freeze now has a generation, and pins, rewrites and unpins carry it. (1) A dab rewrite during a render of the frozen version left a stale texture to be adopted; an overlapping rewrite now marks the freeze incomplete, or re-renders. (2) The cross-frame Base reused the target frame's UVs; it is now built at its source frame. Gate re-run.
- 2026-12-18 — Gate 50427125454 at 40734357a4: ctest all green, 13 paint GUI scripts pass. Review round 1 closed with replies on PR #718. The UAT AppImage for F11 round 9 is staged at build/appimages/Natron-f11-texture-painting.{AppImage,md}, with checks under "Round 9".
- 2026-12-21 — Merge note (inbox, 2026-12-20): M500 - USDProject3D Lens Maps, merged into F34 - Scene Lens Distortion, also edits `LiveTextureStore.{h,cpp}` (a lens-map source kind baked in `prepare()`) and `SceneViewport.cpp` (prepares lens-map sources in the sync worker). Whichever of F34 and F11 - Texture Painting lands second resolves the textual conflicts.
- 2026-12-22 — **F11 round 9 UAT approved (user):** "f11 approved". Merging PR #718 into ship/f11-texture-painting, then shipping F11 - Texture Painting.
- 2026-12-22 — Merged into ship/f11-texture-painting as 2fb0763a93 (PR #718); no PR CI runs into the ship branch, so gate 50427125454 (green on the approved head 40734357a4) stands in.
