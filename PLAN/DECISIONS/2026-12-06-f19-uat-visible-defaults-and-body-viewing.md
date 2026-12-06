# F19 - Particles: visible defaults and viewing solver body nodes (user, 2026-12-06)

UAT round 1 saw no particles: PopSource's defaults (100 births/s, zero initial velocity, no pscale → 0.01-wide points) drew 1-pixel specks, and a node viewed inside a solver body showed only the current frame's births because Begin passes an empty stream through outside a solve.

Decision: PopSource gains a Pscale knob (default 0.05) written to newborns, Birth Rate defaults to 5000/s and Initial Velocity to a small upward value. Viewing a body node evaluates it in the block's preview context with End's cached frame t-1 as the previous state when cached; the viewer never triggers a solve (chosen over solving up to the frame, and over documenting the limitation). Applies to every GeoSolver loop. A GUI check follows the user's path on defaults with the viewer on End.
