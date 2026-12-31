# M1203 - Shader Ball Geometry Settings UI Hang

**Blocked on:** main-thread stacks of the spin. Elaborate the tasks once a capture shows what the UI thread loops on.

On the ASWF shader ball, changing a `USDRenderGeometrySettings` parameter during a progressive Cycles render can leave Natron's UI thread spinning. It happened twice in a row on 2026-12-31, both times on main's release AppImage under `gui-local.sh`, with `GUI_TEST_TIMEOUT=900`, 32 samples, 640x360 and `NATRON_SHADER_BALL=.local/StandardShaderBall/standard_shader_ball_scene.usda`:

- **Run 1:** after Shadow was turned off on the shell (with Camera already off), the render restarted at 1/32 and froze at "31 / 32 samples".
- **Run 2:** the Shadow-off render converged. Then hiding `neutral_objects/sss_bars` from the camera through a second `USDRenderGeometrySettings` restarted the render at 1/32, and no new frame ever showed.

In both runs `Tests/gui/usd_rendergeometrysettings.py`'s own 300 s convergence wait never fired before the 900 s harness kill, so the script's event-loop driver stopped running. `Natron.bin`'s main thread was in state R with wchan 0. No native stacks exist, because eu-stack and gdb are missing on the natron-executor-8 host.

The default fixture mode of the same script passes. This breaks the rule that the UI stays responsive and renders cancel fast.

Evidence on natron-executor-8's host: `.local/tmp/m972-arc/t2-ball.log` (run 1), `.local/tmp/m972-arc/hang-retry.log` and `hang-retry-screen.png` (run 2). Repro: `GUI_TEST_TIMEOUT=900 NATRON_SHADER_BALL=<scene> .local/tmp/tools/gui-local.sh <worktree> Tests/gui/usd_rendergeometrysettings.py <release AppImage>` from M972 - Denoised MoonRay Grain And Cycles Dark Arc's branch (c6b3d01d58 or later). Capture main-thread stacks while it spins, for example in the published image with eu-stack, or with a `--debug-symbols` AppImage.

Goal: find what the UI thread spins on after a geometry-settings change on a heavy scene, and fix it so the render restarts and converges, or cancels, without blocking the UI.
