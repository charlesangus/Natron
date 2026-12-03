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
- 2026-12-03 — **Root cause (implementer, confirmed by a stress harness):** a lost wakeup in upstream `mcrt_computation`'s `Watcher` (pinned ce2bd3d5): `threadMain` sets `mThreadState` and calls `notify_one` without holding `mMutexBoot`, so `boot()` can miss the notify and wait forever inside `ProgMcrtComputation::configure`; the session never comes ready and hdMoonray shows "Waiting for engine". All three stalled gate logs show the execComp main thread in `Watcher::boot`. `resume()`/`shutDown()` share the race. The texture-open FATAL was incidental. The unpatched Watcher hangs within 36–32181 boot/shutDown cycles; the patched one passed 300000.
- 2026-12-03 — **Fork (user OK):** created `charlesangus/mcrt_computation` (fork of OpenMoonRay/mcrt_computation); branch `natron/m729-watcher-lost-wakeup` (2a06ad43) fixes the Watcher and forwards MoonRay's logged errors to the client; `charlesangus/hdMoonray` `natron/m729-computation-errors` (43c9d242, on the M354 pin 9a53b430) logs them; `charlesangus/openmoonray` `natron/m729-moonray-hang` (d2d938e6, on 306f1ed) points the mcrt_computation submodule at `../mcrt_computation`. Pin bumped on F2 (user: in F2 now, with F2's MoonRay suite expectations updated there) as 173236e4f6. Natron-side bounded wait (60 s for an engine that never comes ready) and prim-named notices ship from M729's own branch on main (6f42985ced).
- 2026-12-03 — **Moved into F2 (PM, following the user's 'in F2 now'):** the Natron tests need the new MoonRay pin, which ships with F2, so M729 merges into feature/f2-native-shader-networks (PR #517 retargeted) and carries the pin bump to 66f5d028 (review fixes: indented-comment prefix match, a 'Loading scene' status so the 60 s engine bound only covers an engine that isn't ready, forwarder lifetime, suppression line and 1 KB cap, unit tests).
