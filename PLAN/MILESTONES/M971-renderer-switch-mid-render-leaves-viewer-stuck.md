# M971 - Renderer Switch Mid-Render Leaves Viewer Stuck

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task). It starts with a reproduction, since the freeze was seen once.

Raised by natron-executor-7, 2026-12-20 (refs F26 - MaterialX Rendering). On the F26 build (f947f95435), running the GUI under local Xvfb with the shader ball, switching the 3D viewer's renderer from Cycles to MoonRay while Cycles was at 30/64 samples left the viewer stuck on "30 / 64 samples" for 240 s. The MoonRay result never appeared, and the frame still showed the Cycles image. It has not been reproduced since: later runs let each render finish before switching. This breaks "UI stays responsive, renders cancel fast". Reproduction scripts: `.local/tmp/f26-shots/` (`run.sh`, `scripts/ball.py`) on natron-executor-7's host. M907 - Main GUI Script Failures' P1.T4 covers sub-second switch stalls, not this freeze.

Acceptance sketch:
- A GUI script that switches the renderer mid-render several times reproduces the freeze, or rules it out on main and on F26.
- After the fix, every switch shows the new renderer's result promptly, and the old render is cancelled.
