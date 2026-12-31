# M1201 - Parallel EXR Write For Renders

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).
Blocked on: elaboration at claim time (the claiming PM elaborates it before its first task).

Found by M663 - Roto Still Frame And Edit Speed's profile (2026-12-31, `tools/bench/BASELINE.md` "Profile 2026-12-31" in the Roto render section; run `.local/vast/runs/m663-20261231T074958Z`). On a 38-vCPU VM rendering a UHD frame through Read → Grade → RotoPaint → Write, the EXR Write plus the render call with everything cached took ~20% of a later frame (0.24-0.31 s for an unchanged re-render) and 18-36% of colour/grade edit frames, running on 1-5 threads; the EXR Read decode took a further ~19% of later frames on 32-34 threads.

Goal: make the Write node's EXR encode (compression per chunk/line block) use the available threads, and check whether the "everything cached" re-render path does avoidable work. Measure with `tools/bench/roto_render_bench.sh` and the before/after script `tools/bench/roto_before_after.sh`.
