# M710 - Stale Cue Clears The HUD

In a narrow 3D viewer pane (~200 px), the top-right "Updating scene" stale cue (`SceneStaleCueOverlay`, placed by `SceneViewport::placeStaleCue`, from M481 - Viewer Polygon Budgets) draws over the left-aligned HUD mode line. Found in M430 - Viewer 2D/3D Switch; predates it. Inbox 2026-12-01T16:05.

## Scope

**In:**
- The cue never overlaps the HUD text: when the free width to the right of the HUD's widest line can't fit the cue, place it below the HUD block (still right-aligned); in wide panes it stays where it is.
- A GUI check: a narrow 3D viewer with the cue showing — the cue's rect doesn't intersect the HUD's text rect; a wide viewer keeps the cue top-right. Screenshots of both for the user.

**Out:**
- Restyling the cue or the HUD.

## Phase 710.1: Fix

- [x] M710.P1.T1 — Place the stale cue clear of the HUD
  - files: `Gui/SceneViewport.cpp` (`placeStaleCue`, the HUD drawing and its text metrics), `Gui/SceneStaleCueOverlay*`, an existing 3D viewer GUI script under `Tests/gui/` that shows the cue (`grep -rl -i "stale" Tests/gui`)
  - approach: Compute the HUD's text block rect (or expose it from where the HUD is drawn) and place the cue right-aligned at the top if it fits beside it, otherwise just below the block. Re-place on resize and when the HUD text changes.
  - verify: GUI script asserts no intersection in a ~200 px pane and top-right placement in a wide one; saves two screenshots.
  - size: M

## Decisions
- 2026-12-02 (PM, review round 1) — The HUD block is measured from the last drawn lines with the widget's current font and width (`sceneHudRect`), so resize/move place the cue without waiting for a paint; overlap is tested on the cue's visible rect. When the cue would not fit below the HUD inside the view, it is hidden until there is room rather than drawn over the HUD text. The view exposes `natronSceneHudRect` for the GUI script.
- 2026-12-02 (user) — Approved the placement from the screenshots (viewer pane split to ~200 px, cue right-aligned below the HUD): merge once PR CI is green twice. The first narrow screenshot forced the view to 200 px inside a wide pane, which the user flagged as misleading; the script now narrows the pane itself.
- 2026-12-02 (PM) — Merged as PR #487 (5877f9d794) after the user's OK and two green PR CI attempts on run 46983828368.
