# M737 - UV Pins And Interactive Flatten

Third member of F46 - UV Editor. GeoUVFlatten gains pins: place and drag pinned UVs in the viewer's UV
mode, and the flatten re-solves live with the pins as constraints.

Code (2026-12-03, F11 - Texture Painting):
- `Engine/Nodes/Geometry/GeoUVFlatten.*` and `Engine/Geo/GeoUVFlattenSolver.*` (M428 - Native UV
  Operators). Check at claim which method the solver uses; LSCM and ABF-style solvers both take fixed
  vertices as constraints.
- UV mode, buffers and picking: M735 - UV View Display, M736 - GeoUVEdit Select And Transform.

## Scope

**In:**
- GeoUVFlatten pin list: each pin is a vertex (by offset, with the topology fingerprint as in M736) and a
  target UV. Pins are hard constraints in the solve.
- Interact in UV mode while GeoUVFlatten's panel is open: click a vertex to pin it, drag a pin to move it
  (live re-solve during the drag, throttled to stay responsive), delete or clear pins.
- Pins drawn in UV mode and on the mesh in 3D.

**Out:**
- Automatic pin placement heuristics.
- Pins in GeoUVLayout or GeoUVEdit.

**Edge cases:**
- One pin on an island: the island is translated only (a solve needs two pins to fix rotation/scale).
- Pins on several islands: each island solves with its own pins.
- Long solves: a drag cancels the previous solve and only the last one lands (UI stays responsive).

## Decisions

- 2026-12-25 — UV pin screenshots from gate 2 (before, after, 3D) approved (user: "Screenshots approved").
- 2026-12-24 — Review round 1 on PR #815 (Claude opus; codex exhausted): 6 findings fixed in 9cc52f5d0c, milestone/m737-uv-pins-and-interactive-flatten. Pins are inert while Enable Pins is off, a new pin is one undo step, and pins draw on cached results. The node's add/move/remove pin API was removed, so the viewer's pin-text helpers are the only edit path.
- 2026-12-24 — Gate 2 found a stale-pin warning that stays up when Clear Pins lands on a cached result. Fixed in 37951c1d6b, milestone/m737-uv-pins-and-interactive-flatten, by clearing the node's persistent message whenever the pins change. Known gaps: after an undo back to a cached pinned state the warning is missing, and a cache hit after a pin edit also drops the node's other warnings. Both need the framework fix in M1065 - Persistent Messages On Cached Results.
- 2026-12-24: claimed by natron-executor-1 ahead of M736 - GeoUVEdit Select And Transform merging (user's work-ahead rule); branch milestone/m737-uv-pins-and-interactive-flatten stacks on milestone/m736-geouvedit-select-and-transform and is rebased onto F46 once M736 lands.
- 2026-12-24 freshness check: the flatten solver already takes pins (GeoUVFlattenPin per chart; 2+ pins replace autoLock/spectral, 1 pin translates, or fits similarity when a reference UV is set; abort callback) and GeoUVFlatten already has Enable Pins and a Pins table keyed by (primitive, vertex-in-polygon). Kept: chart-vertex solver API, the single-pin reference option (a plain single pin still translates only), and the node's pin keys. Swapped pins give a 180° rotation about their midpoint (a conformal solve cannot mirror), so the test asserts that. P1.T1/T2 reduced to the missing tests and node gaps.
- 2026-12-24: pin API — addPin on an already pinned vertex moves that pin; movePin shifts a set Reference UV by the same offset so a lone pin keeps its turn and scale; findPinAtVertex matches the exact corner only.
- 2026-12-24: rebased onto M736's review fixes (8fc68ebc9a). Pins follow M736's rule (drawn and edited only when the flatten's own last cook matches what is shown); pin removal is the registry action uvRemovePin (Delete, Backspace).
- F46 UAT round 1 (user, 2026-12-26): seams follow the established UV Flatten workflow: Cut and Sew tools on GeoUVFlatten's toolbar; quick selection (right-click toggle, default on) cuts/sews on click, off = select then Enter; works in 3D and UV views; seams and island borders drawn as an overlay (borders bright green, new seams thicker); one undo step per action.

## Phase 737.1: Solver and node

- [x] M737.P1.T1 — Pinned-solve test gaps (28235892ce, milestone/m737-uv-pins-and-interactive-flatten)
  - files: `Tests/GeoUVFlattenSolver_Test.cpp`
  - approach: the solver already supports pins; add the missing cases.
  - verify: gtests: a single pin (no reference) matches the unpinned solve's shape, rotation and scale,
    translated onto the pin; pins on two islands each land; swapping two pins on a cylinder unwrap gives
    the 180° rotation about their midpoint.
  - size: M

- [x] M737.P1.T2 — GeoUVFlatten pin knob gaps (28235892ce, milestone/m737-uv-pins-and-interactive-flatten)
  - files: `Engine/Nodes/Geometry/GeoUVFlatten.{h,cpp}`, `Engine/Nodes/Geometry/docs/GeoUVFlatten.md`,
    `Tests/GeoUVFlatten_Test.cpp`
  - approach: on the existing Enable Pins + Pins table, add what is missing of: a Clear Pins button,
    stale pins (primitive/vertex no longer present) dropped with a warning, and an API the viewer
    interact can call to add, move and remove one pin as one undo step.
  - verify: gtests: pins round-trip through save/load and change the cooked `uv`; a stale pin warns.
  - size: M

## Phase 737.2: Interaction

- [x] M737.P2.T1 — Pin interact in UV mode (d8d9adc934, milestone/m737-uv-pins-and-interactive-flatten)
  - files: `Gui/SceneViewport.{h,cpp}`, `Engine/Nodes/Geometry/GeoUVFlatten.cpp`
  - approach: reuse M736's UV picking; click pins a vertex at its current UV, drag edits the pin target
    with a throttled cancelable re-cook, Delete removes; draw pins in UV mode and as markers in 3D.
  - verify: build passes; GUI script below.
  - size: L

- [x] M737.P2.T2 — Pin GUI script (d8d9adc934, milestone/m737-uv-pins-and-interactive-flatten)
  - files: `Tests/gui/m737_uv_pins.py`
  - approach: unwrap a cylinder, pin two vertices, drag one, check the pinned vertex's cooked `uv` equals
    the drop position and others moved; undo restores.
  - verify: passes under Xvfb.
  - size: M

**Verification gate:** release build, full ctest, GUI script under Xvfb; UAT collected at
F46 - UV Editor.
- F46 UAT round 1 screenshots (user, 2026-12-26): approved; node-specific tools (Tear Off, Cut/Sew) move from the side toolbar to the top toolbar (DECISIONS/2026-12-26-viewer-toolbar-placement.md).
- 2026-12-26 — (user) Round 2 top-toolbar screenshots approved (Tear Off; Cut/Sew).
