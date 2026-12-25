# M796 - USDConstraint Point On Surface

This is Clarisse 4.0's surface constraint: attach props to a possibly deforming mesh. It adds a Point On Surface type to the USDConstraint node from M577 - USDConstraint Node. At a Reference Frame the node finds the closest point on the target mesh and stores the face and barycentric coordinates. Every frame it then follows that face's position and tangent frame (user, 2026-12-05). A UV mode attaches at a given (u, v) instead.

Code (2026-12-05):
- USDConstraint after M577 (`Engine/Nodes/Scene/USDConstraint.{h,cpp}`, Type choice, shared knobs Maintain Offset, Reference Frame, Up Vector, Look At / Look Up Axis, Twist, per-frame evaluation and facts-digest memo).
- Closest point: M783 - Scene Ray Cast (`SceneRayCaster::closestPoint`, face index and barycentrics).

## Scope

**In:**
- Type gains Point On Surface. Its knobs:
  - Target Prim (`targetPrim`, a `UsdGeomMesh`, from either input as M577 allows).
  - Attach Mode (`attachMode`: Closest Point (default), UV), with U (`u`), V (`v`) and UV Primvar (`uvPrimvar`, default `st`).
  - Orient To Surface (`orientToSurface`, on): the frame is the face normal and the tangent along the face's first edge, or along the UV U direction when UVs exist.
  - Up Axis and Twist reuse M577's knobs. Maintain Offset and Reference Frame are shared too.
- Binding: at Reference Frame, the closest point (or the UV point) is found. Face index and barycentrics are cached in the layer memo key, so they are stable while the reference geometry is unchanged.
- Each sample frame: world position from the bound face's current points and the stored barycentrics, with the frame from the current normal and tangent. Time samples whenever the mesh points or its transform vary.
- Docs update to `USDConstraint.md` and gtests.

**Out:**
- Attaching to point instances: M577's own Out item (extract them first).
- Curves and NURBS targets: no milestone.

**Edge cases:**
- Topology changes over time (the face count differs from the reference): node error naming the frame.
- UV mode with a UV outside every face: node error.
- A degenerate face (zero area): the closest-point search skips it.

## Phase 796.1: Point On Surface

- [ ] M796.P1.T1 — Surface binding and frame evaluation
  - files: `Engine/Nodes/Scene/USDConstraint.{h,cpp}`, `Engine/Scene/SurfaceAttach.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/SurfaceAttach_Test.cpp` (new)
  - approach: `SurfaceAttach` binds (closest point via `SceneRayCaster::closestPoint`, or a UV search over faces) to (face, barycentrics). It evaluates position, normal and tangent from the mesh at a time. USDConstraint gains the type, knobs and visibility rules, and authors the matrix as the other types do.
  - verify: gtests. A cube constrained to a plane that translates +Y per frame follows it. On a bending mesh (an animated sine wave) the cube stays on the surface within 1e-4 and its up axis stays within 1° of the face normal. UV (0.5, 0.5) on a unit quad attaches at its centre.
  - size: L
- [ ] M796.P1.T2 — GUI check
  - files: `Tests/gui/m796_point_on_surface.py` (new), `Engine/Nodes/Scene/docs/USDConstraint.md`
  - approach: A script that attaches a prop to a deforming flag and renders two frames.
  - verify: Panel screenshot with the new type's knobs. The prop sits on the flag in both frames.
  - size: M

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m796_point_on_surface.py`. `SurfaceAttach_Test` passes.

## Decisions
- 2026-12-05 — Closest point at the reference frame, plus a UV mode (user, grill).
- 2026-12-24 — Waiting: its Dep M577 - USDConstraint Node is merged into F38's branch (8a583e98f5), not main, so F50 lacks USDConstraint. Resumes once F38 lands on main and F50 syncs from main. Claimed by natron-executor-5; no code written.
