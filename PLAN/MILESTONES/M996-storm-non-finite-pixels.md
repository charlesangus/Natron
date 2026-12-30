# M996 - Storm Non-Finite Pixels

Finds where the non-finite pixels in Storm renders of the Lobby come from, whether they reach USDRender's output, and fixes it if they do. From natron-executor-5's inbox entry of 2026-12-21, seen while measuring the Lobby for M367 - USD Camera Exposure: a 320x180 Storm render of the Lobby through USDRender holds 410 non-finite pixels, with or without the dome light. Not traced. The question is whether Storm's shading or Natron's readback makes them. Investigation first; the fix task depends on what it finds.

## Scope

**In:**
- A reproduction that counts NaN and Inf per stage: the delegate's raw AOV buffer, Natron's readback and half conversion, and the plane USDRender hands out.
- A fix at the stage that makes them, or a guard at the readback if Storm's shading makes them and they reach the output.

**Out:**
- Cycles, MoonRay and Natron Utility (not reported).
- Changing Storm's shaders in OpenUSD.

**Edge cases:**
- Infinite values are deliberate in places: `exposed()` in `Engine/Nodes/Scene/HydraRenderImpl.cpp` (~3365) keeps an infinite light finite after exposure and `saturatedHalf` (~3308) clamps to half range; a guard must not change values that are finite.
- The viewer shows data exactly: no display-only masking of non-finite pixels.

**Assumptions:**
- The Lobby is `.local/World_Lobby.usd` in the main checkout (not in git). Unverified: that the count reproduces on main; the figure 410 is from natron-executor-5's host.

## Phase 996.1: Find the source

- [x] M996.P1.T1 — Count non-finite pixels per stage
  - files: `tools/` script in `tools/bench/` style or a scratch test, no product change; reads `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`componentToFloat` ~3300, the AOV readback ~3678, `exposeColor` ~4832)
  - approach: render the Lobby at 320x180 through a USDRender with Storm in natron-dev under Xvfb (recipe `build/deeprepro/run-gui.sh`), with and without the dome. Count NaN/Inf in the colour plane the node outputs and, with a temporary local counter at the readback, in the raw buffer before conversion; also in the depth and id planes. Find the pixels' location (are they on one material or at the frame edge) and bisect the scene by prim visibility. Write the finding as a short note in this milestone's Decisions (stage, cause, whether they reach the output).
  - verify: the note states which stage first holds a non-finite value and how many reach the output.
  - size: M
- [ ] M996.P1.T2 — Checkpoint: report the finding to the user
  - files: none
  - approach: send the user the T1 note with the proposed fix (readback guard, a scene-side fix, or "does not reach the output: close"). If no non-finite pixel reaches the output, close the milestone with the note and skip Phase 996.2.
  - verify: the user has the finding.
  - size: S

## Phase 996.2: Fix (only if non-finite values reach the output)

- [ ] M996.P2.T1 — Failing test that reproduces the non-finite pixels
  - files: `Tests/Scene/USDRenderStorm_Test.cpp` (a new case beside ~1696), a small fixture scene under `Tests/` if the Lobby itself cannot be used (LFS: no large scenes)
  - approach: reduce the Lobby's cause from T1 to a minimal scene (a few prims) and assert every float of the rendered RGBA and depth planes is finite.
  - verify: the test fails on main for the reason T1 found.
  - size: M
- [ ] M996.P2.T2 — Fix at the stage T1 names
  - files: per T1; likely `Engine/Nodes/Scene/HydraRenderImpl.cpp` (readback) or the Storm scene setup in `Engine/Nodes/Scene/USDRender.cpp`
  - approach: fix the cause where it arises; add a readback guard only if Storm's own shading makes them, mapping NaN to 0 and leaving finite and infinite light as is.
  - verify: the P2.T1 test passes; Storm goldens unchanged.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests`, PR CI green; the Lobby re-render at 320x180 holds no non-finite pixel in the output. Not applicable: GUI bench.
- 2026-12-29 (natron-executor-7) — P1.T1 finding (probe `.local/tmp/m996-probe`, F67 AppImage = main plus F67, llvmpipe, Lobby at 320x180, CamLobbyWide). As shipped, with or without the dome: no NaN or Inf in R, G, B, A or primId; depth.Z has 5989 +Inf, all on pixels with alpha below 1 — intended, `HydraRenderImpl.cpp` ~5013 maps "nothing hit" to +Inf. Colour max 63.97, nothing at the 65504 clamp. The reported 410 did not reproduce. With `assembly_BaseBuildingL0` deactivated, NaN appear in R, G and B together (never alpha, never Inf) and the count changes with render order: 21555 (after another case), 688 (fresh session; on `FixtureBloomFrame`/`ArrayBloomWood` around the LightBloomDisc disk lights, no bound material), 0 (after the dome case). That order dependence points at stale or uninitialised state rather than a deterministic shading NaN. Not yet known whether they are in Storm's raw AOV or appear in conversion; that needs the readback counter.
