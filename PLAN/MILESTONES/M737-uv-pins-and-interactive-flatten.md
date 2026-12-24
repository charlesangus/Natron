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

- 2026-12-24: claimed by natron-executor-1 ahead of M736 - GeoUVEdit Select And Transform merging (user's work-ahead rule); branch milestone/m737-uv-pins-and-interactive-flatten stacks on milestone/m736-geouvedit-select-and-transform and is rebased onto F46 once M736 lands.

## Phase 737.1: Solver and node

- [ ] M737.P1.T1 — Pinned constraints in the flatten solver
  - files: `Engine/Geo/GeoUVFlattenSolver.{h,cpp}`, `Tests/GeoUVFlatten_Test.cpp`
  - approach: accept a list of (vertex, uv) fixed constraints per island; with ≥2 pins on an island use
    them in place of the solver's default two fixed vertices; with one pin, solve unpinned and translate.
  - verify: gtests: pinned vertices land exactly on their targets; a cylinder unwrap with two pins swapped
    mirrors the result; one pin translates only.
  - size: L

- [ ] M737.P1.T2 — GeoUVFlatten pin knobs
  - files: `Engine/Nodes/Geometry/GeoUVFlatten.{h,cpp}`, `Engine/Nodes/Geometry/docs/GeoUVFlatten.md`,
    `Tests/GeoUVFlatten_Test.cpp`
  - approach: a serialized pin list knob (vertex, target uv, fingerprint) passed to the solver; Clear Pins
    button; stale pins dropped with a warning.
  - verify: gtests: pins round-trip through save/load and change the cooked `uv`.
  - size: M

## Phase 737.2: Interaction

- [ ] M737.P2.T1 — Pin interact in UV mode
  - files: `Gui/SceneViewport.{h,cpp}`, `Engine/Nodes/Geometry/GeoUVFlatten.cpp`
  - approach: reuse M736's UV picking; click pins a vertex at its current UV, drag edits the pin target
    with a throttled cancelable re-cook, Delete removes; draw pins in UV mode and as markers in 3D.
  - verify: build passes; GUI script below.
  - size: L

- [ ] M737.P2.T2 — Pin GUI script
  - files: `Tests/gui/m737_uv_pins.py`
  - approach: unwrap a cylinder, pin two vertices, drag one, check the pinned vertex's cooked `uv` equals
    the drop position and others moved; undo restores.
  - verify: passes under Xvfb.
  - size: M

**Verification gate:** release build, full ctest, GUI script under Xvfb; UAT collected at
F46 - UV Editor.
