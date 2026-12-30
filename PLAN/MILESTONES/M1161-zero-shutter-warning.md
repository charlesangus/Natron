# M1161 - Zero Shutter Warning

USDCamera and USDRenderSettings warn "Shutter Close is not after Shutter Open: the camera renders without motion blur." even when the shutter is zero on purpose. They should warn only when the shutter is reversed.

## Scope

**In:**
- Close equal to open is silent on both nodes; close before open still warns.

**Out:**
- USDCamera's default 0.5-frame centred shutter, and how renderers treat a zero or reversed shutter.

**Edge cases:**
- Equality tolerates rounding: a zero Shutter with a Shutter Position offset may give open and close that differ by an ulp.
- A camera read from a file whose knobs still hold the file's own shutter stays silent, as now.

## Phase 1161.1: Warn on reversed only

- [ ] M1161.P1.T1 — Both nodes warn only when close is before open
  - files: `Engine/Nodes/Scene/USDCamera.cpp` (1532, 1585), `Engine/Nodes/Scene/USDRenderSettings.cpp` (~868), `Engine/Nodes/Scene/docs/USDCamera.md` (33), `Engine/Nodes/Scene/docs/USDRenderSettings.md` (60), `Tests/Scene/USDCamera_Test.cpp` (`AShutterCloseNotAfterOpenWarns`, ~962), `Tests/Scene/USDRenderSettings_Test.cpp` (~1479-1491)
  - approach: test for close before open beyond a small tolerance (`nearlyEqual` in USDCamera.cpp); reword the message to "Shutter Close is before Shutter Open: the camera renders without motion blur." and update both docs. Both tests assert the warning with close equal to open: make that case silent and add a reversed case that warns.
  - verify: both tests pass, including USDCamera with Shutter 0 at each Shutter Position.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests` green; PR CI green. No UAT.

## Decisions
- 2026-12-29: warn only when the shutter is reversed, on both nodes; a zero shutter is silent (user).
