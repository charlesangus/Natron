# M729 - MoonRay Render Hang Fails Fast

MoonRay render tests time out at 300 s now and then on the remote gates while the same suites usually pass in about 60 s: USDRenderMoonRayEveryShader4Test (m355-gate1, run 47020071146), USDRenderMoonRayProjectionTest (m355-gate2, run 47027578722) and USDRenderMoonRayEveryShader2Test (m716-gate1, run 47027368174), each passing on ctest's retry. The stack dumps show Natron's render thread polling in `HydraRender::renderEngine` with an arras `SocketPeer::receive` blocked, and the out-of-process MoonRay idle (RenderDriver idle, `ImageWriteDriver` idle, ProcKeeper waiting); in the EveryShader4 case it follows a texture-open FATAL from `ProjectTriplanarMap`. Users hit the same thing as a render that never finishes and never reports why.

## Scope

**In:**
- Find why the session stalls: a lost or unsent render-complete/progress message, a MoonRay-side error that never reaches Natron, or a wait in our arras client that has no end condition. Fix the cause where it is ours or in our MoonRay fork.
- A MoonRay render that stops making progress fails with a message naming the stall (and any error MoonRay logged) instead of hanging; the viewer and USDRender stay cancellable throughout.
- A regression test that reproduces the stall (e.g. the texture-open failure case, or an injected dropped message) and checks the render fails fast with the message.

**Out:**
- Retries or longer test timeouts.
- Other renderers.

## Phase 729.1: Diagnose and fix

- [ ] M729.P1.T1 — Find the stall and make it fail fast
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (render engine loop for MoonRay), the arras client/session code Natron drives, the MoonRay fork under `.local/tmp/m460-forks/moonray` if the cause is there, `Tests/Scene/USDRenderMoonRay*_Test.cpp`
  - approach: Read the saved stack dumps (gate logs build/m355-gate1/Tes.log ~4158, build/m716-gate1/Tes.log) and trace how Natron learns a MoonRay render finished or failed. Reproduce by rendering the shard-4 shader set (or `ProjectTriplanarMap` with a missing texture) in a loop. Fix the lost-message cause; add a progress watchdog that ends a stalled session with a persistent message.
  - verify: the new regression test passes; `ctest -R "USDRenderMoonRay" --repeat until-fail:10` green in the gate plus the full suite.
  - size: L

**Verification gate:** release gate green with the MoonRay suites repeated; PR CI green.

## Decisions
- 2026-12-03 — Promoted from the inbox entry "MoonRay render tests hang intermittently on CI" at the user's request to pick up unowned flakes (user).
