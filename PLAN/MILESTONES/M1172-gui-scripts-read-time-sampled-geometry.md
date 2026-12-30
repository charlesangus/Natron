# M1172 - GUI Scripts Read Time-Sampled Geometry

Since F68 - Geometry USD Bridge Fixes (ee7fac2d3d, member M1105 - Layered Export Keeps Geometry), USDWrite writes GeoToUSD geometry as time samples over the written range instead of one default value. A GUI script that reads a written stage's points with `GetPointsAttr().Get()` (no time code) now gets nothing. F68's gate ran no geometry GUI scripts, so this surfaced in m404_geo_solver (fixed in fae355167f on milestone/m1096-gate-flakes-round-4 by reading `Get(Usd.TimeCode(frame))`).

Goal: every GUI script that reads mesh/points data from a USDWrite-produced stage reads it at the frame it wrote, and each such script passes in one combined remote GUI gate.

Candidates (untimed `GetPointsAttr().Get()`; check which read written stages vs live ones): m402_geo_foreach, m405_particles, m405_user_path, m406_particle_forces, m407_particle_collide, m412_image_particles, m419_vdb_sdf_ops, m586_component_builder, m609_geotousd_paths, m847_particle_noise, and any other `Tests/gui/*.py` reading attributes of a probe-written stage without a time code.

## Phase 1172.1 - Scripts

- [x] M1172.P1.T1 Read written-stage geometry at its frame
  - files: Tests/gui/*.py listed above (and any others found)
  - approach: find every read of points/attributes from a USDWrite-written stage without a time code; read at the written frame (`Get(Usd.TimeCode(frame))`, or the stage's start time for single-frame writes). Live-stage reads stay. Run each changed script locally with gui-local.sh against an AppImage that has F68.
  - verify: each changed script passes its non-timing checks locally.
  - size: M

**Verification gate:** one remote GUI gate of every changed script, `build.sh fast --from-run <a run with F68> --gui-ref <full sha> --gui "<scripts>"`, all pass.

## Decisions
- Claimed 2026-12-30 by natron-executor-4 (test reliability; user rule that flake and test-reliability milestones are this PM's).
- M1172.P1.T1 in 34cb10d74e: timed reads in m402, m405_particles, m405_user_path, m406, m407, m412, m847, particle_kernel_graph_workflow; m402 and m412 confirmed failing before. m419, m609, m586, scene_primitives pass unchanged; m417's 'Storm draws the volume at the centre' fails locally unchanged (render check, not a read). Gate 52740881519 on gate 4's build (52726344477).
