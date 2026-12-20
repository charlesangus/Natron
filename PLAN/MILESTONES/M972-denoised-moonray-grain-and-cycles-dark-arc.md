# M972 - Denoised MoonRay Grain And Cycles Dark Arc

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Raised by natron-executor-7, 2026-12-20 (refs F26 - MaterialX Rendering), from the F26 shader-ball screenshots in `.local/tmp/f26-shots/` on natron-executor-7's host:
- The MoonRay render with denoise on still looks grainy at 3 pixel samples. Check that the denoiser is actually applied (M513 - MoonRay OIDN Denoiser is the denoiser work).
- The Cycles shader-ball render with camera visibility off has an unexplained dark arc at the top right (`.local/tmp/f26-shots/out/geomset/f26_geomsettings_cycles_camera_off_render.png`).

Acceptance sketch:
- A denoised MoonRay render at low samples is visibly denoised, and a test checks that the denoise pass ran.
- The dark arc is explained, and fixed if it is a bug.
