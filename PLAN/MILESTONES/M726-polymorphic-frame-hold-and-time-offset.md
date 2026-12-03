# M726 - Polymorphic FrameHold And TimeOffset

F21 - Geometry Operators UAT round 1 (user, 2026-12-03): drop GeoTimeShift's parity target and use our native frame nodes instead. User chose the hybrid path: FrameHold and TimeOffset accept image, deep, geometry and VDB; GeoTimeShift is removed. TimeWarp/Retime on geometry and USD time remapping are separate follow-ups (see Decisions).

Feasibility (consultant, read-only): FrameHold (`Engine/Nodes/Time/FrameHold.cpp` ~57–118) and TimeOffset (`TimeOffset.cpp` ~56–148) are pure `Route` ops; the geometry pull already follows an identity at a different time (`EffectInstanceRenderGeometry.cpp` ~355–403) and VDB travels as geometry. `eDataKindPolymorphic` inputs/outputs exist and are not saved in projects (`Engine/Nodes/README.md` ~630–745; `TypedPassthrough.h` is a route-only example). The scene path ignores time on identities (`EffectInstanceRenderScene.cpp` ~256–300), so these nodes must refuse scene inputs until USD time offsets exist.

## Scope

**In:**
- FrameHold and TimeOffset declare polymorphic input/output (image, deep, geometry incl. VDB); every control works the same on each kind. Reverse Input / Clip To Input Range use the input's frame range where it is bounded (GeoFile/GeoFileCache provide one) and are skipped where it is unbounded, as for images.
- A scene (USD) input is refused with a clear message (not passed through unshifted).
- Remove GeoTimeShift (no backward compatibility); update `Tests/GeoTrail_Test.cpp`, `Tests/gui/m416_deformers_time.py`, `Tests/gui/geometry_toolbar_menu.py`, the toolbar/menus and docs; move `Tests/GeoTrailGraph_Test.cpp` (UAT round 1 repro: animated transform → GeoTrail → time shift) to TimeOffset.
- Hardening found in the UAT investigation: `EffectInstanceRenderGeometry.cpp` ~415 sets `cacheRequest.timeVaries` from `isFrameVaryingOrAnimated` without checking `frameVaryingComputed`, unlike the image path (`EffectInstanceRenderRoI.cpp` ~1045); copy the image path's guard.
- Deep: confirm the deep pull honours an identity at another time; if not, fix or exclude deep with a recorded reason.

**Out:**
- TimeWarp, Retime and the other time nodes on geometry (follow-up Feature).
- USD time offsets / value clips (follow-up Feature).

## Phase 726.1: Polymorphic time routing

- [x] M726.P1.T1 — FrameHold and TimeOffset on geometry, VDB and deep; refuse scenes
  - files: `Engine/Nodes/Time/FrameHold.{h,cpp}`, `Engine/Nodes/Time/TimeOffset.{h,cpp}`, data-kind declarations (`Engine/Nodes/README.md` polymorphic section), `EffectInstanceRenderGeometry.cpp` (~415 hardening), the deep render path's identity handling
  - approach: Declare polymorphic kinds; rely on the existing identity-at-time hop; geometry frame range for Reverse/Clip; scene input refused with a message.
  - verify: gtests — geometry through FrameHold (held frame, increment) and TimeOffset (offset sign, reverse/clip with a bounded GeoFileCache source); VDB (if available on this branch) or geometry stands in; deep routing; scene input refused; the moved GeoTrailGraph test passes through TimeOffset; existing image time-node tests unchanged.
  - size: M
- [x] M726.P1.T2 — Remove GeoTimeShift
  - files: `Engine/Nodes/Geometry/GeoTimeShift.{h,cpp}`, registration, toolbar/menus, `Tests/GeoTrail_Test.cpp`, `Tests/gui/m416_deformers_time.py`, `Tests/gui/geometry_toolbar_menu.py`, `Tests/GeoTrailGraph_Test.cpp`, docs, the UAT demo script `build/appimages/Natron-f21-geometry-operators-demo.py` (switch its time-shift node to TimeOffset)
  - approach: Delete the node and its references; tests and scripts use TimeOffset/FrameHold.
  - verify: grep finds no GeoTimeShift; ctest and the listed GUI scripts pass.
  - size: M

## Decisions
- 2026-12-03 (user) — Hybrid: FrameHold and TimeOffset become polymorphic in F21 and GeoTimeShift is removed; TimeWarp/Retime on geometry (geometry frame interpolation for matching topology, Nearest otherwise) and USD time remapping (author `SdfLayerOffset`/value clips into the scene, not evaluate at a remapped time) become follow-up Features. Behaviour changes from GeoTimeShift: the offset sign follows TimeOffset (input read at t − offset); "By Time (seconds)" and Clamp have no equivalent (Clip To Input Range covers bounded sources).
- 2026-12-03 (PM) — UAT round 1 "GeoTrail → GeoTimeShift loses the trail" did not reproduce in render, direct-call or GUI viewer paths; in the demo graph the transform only moves from frame 1, so with a −10 shift a length-10 trail is degenerate until about frame 21. The repro test is kept (moved to TimeOffset).
- 2026-12-03 (user) — The GeoTrail → GeoTimeShift report no longer reproduces for the user either ("possibly stale cache or something, no issue now"). Keep the regression test; the `timeVaries` hardening covers one way a stale geometry cache entry could be served.
- 2026-12-03 (PM) — Merged into feature/f21-geometry-operators as PR #515 (578f315c6f) after two green PR CI attempts on run 47180793769.
