# M924 - Dicing Camera Motion Samples

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Follow-up from M289 - Utility Adaptive Subdivision, review finding #10 (natron-executor-5, 2026-12-17, change-request).

A named Dicing Camera dices from its current-frame transform only, because Hydra's `HdCamera` keeps no transform samples. The render camera already takes the maximum rate over the shutter. This milestone gives the Utility delegate its own camera sprim that records transform samples (as `UtilityMesh` does for points), so a moving dicing camera also dices at the maximum over the shutter.

Acceptance sketch:
- A Dicing Camera that moves across the shutter interval dices at the maximum subdivision rate over the shutter, like the render camera does.
- A static Dicing Camera renders exactly as before.

## Scope

**In:**
- A Utility-delegate camera sprim that records transform samples, following the way `UtilityMesh` records point samples.
- Dicing from the maximum rate over the shutter samples.

**Out:**
- Changing the render camera's existing shutter handling.

**Assumptions:**
- Unconfirmed: the Utility delegate can register its own camera sprim type without breaking named-camera lookup.
