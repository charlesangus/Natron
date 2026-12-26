# M1078 - TexturePaint Incremental Compose

**Status:** stub (follow-up from F46 - UV Editor UAT round 1, user decision 2026-12-26)

## Goal

Keep TexturePaint responsive however many strokes and sessions a texture collects. Today the viewer slows with every stroke until it stalls.

## Context

Reproduced against the F46 gate 6 AppImage with `Tests/gui/f46_uvedit_texturepaint_roundtrip.py` (`F46_SCENARIO=udim`; `F46_MAX_VIEW_S=5` fails reliably; runner in the F46 worktree's `build/f46-repro/run.sh`). Mesh over UDIMs 1001/1002/1011/1012, Buffer paint model, switching the viewer between GeoUVEdit and GeoTexturePaint and toggling 2D/3D with the toolbar button:

- View of GeoTexturePaint grows from ~0.3 s to 4–14 s by stroke 10 and 11–25 s by stroke 20; one view timed out at stroke 31 with `natronSceneFrameHolds` showing `frameRunning` / stale `scene`. Re-viewing with nothing changed is 0.05 s, so the cost is the texture rebuild.
- Live texture versions climbed 4 → 82 (up to 21 per tile).
- Recreating the viewer doesn't help: the cost is in the node.

Likely cause (unproven): in the Buffer model a stroke after a viewer switch or reframe no longer matches the open session's camera and starts a new session (`USDTexturePaintInteract::wouldReuseSession`, Engine/Nodes/Scene/USDTexturePaintInteract.cpp ~209-224). Every tile rebuild re-renders and recomposes the base plus every laid session for every covered tile (`TexturePaintBase::buildTiles` ~3965-4184, `getLaidSessions` ~1639 in Engine/Nodes/Scene/TexturePaintBase.cpp; `composeTile` in Engine/Nodes/Scene/USDTexturePaintCache.cpp ~225+). Bake doesn't flatten sessions. Only Direct sessions reuse the tiles below them. Run the Direct-model comparison (`F46_PAINT_MODEL=1`) first to confirm.

## Design notes for elaboration

- Compose incrementally on the previous result, and/or flatten laid sessions on bake, while erasers still reveal the base and stale tiles are still pruned.
- Rebuild only tiles a change touches.
- Renders must cancel quickly; no viewer stall is acceptable as a known limitation.
- Gate: a stroke-count timing check (e.g. 50 strokes across several UDIMs keeps every view under a few seconds) in the round-trip GUI script.
