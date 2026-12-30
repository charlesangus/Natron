# M1172 - GUI Scripts Read Time-Sampled Geometry

Since F68 - Geometry USD Bridge Fixes (ee7fac2d3d, member M1105 - Layered Export Keeps Geometry), USDWrite writes GeoToUSD geometry as time samples over the written range instead of one default value. A GUI script that reads a written stage's points with `GetPointsAttr().Get()` (no time code) now gets nothing. F68's gate ran no geometry GUI scripts, so this surfaced in m404_geo_solver (fixed in fae355167f on milestone/m1096-gate-flakes-round-4 by reading `Get(Usd.TimeCode(frame))`).

Goal: every GUI script that reads mesh/points data from a USDWrite-produced stage reads it at the frame it wrote, and each such script passes in one combined remote GUI gate.

Candidates (untimed `GetPointsAttr().Get()`; check which read written stages vs live ones): m402_geo_foreach, m405_particles, m405_user_path, m406_particle_forces, m407_particle_collide, m412_image_particles, m419_vdb_sdf_ops, m586_component_builder, m609_geotousd_paths, m847_particle_noise, and any other `Tests/gui/*.py` reading attributes of a probe-written stage without a time code.
