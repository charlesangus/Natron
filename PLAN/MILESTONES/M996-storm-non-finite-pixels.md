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
- [x] M996.P1.T2 — Checkpoint: report the finding to the user
  - files: none
  - approach: send the user the T1 note with the proposed fix (readback guard, a scene-side fix, or "does not reach the output: close"). If no non-finite pixel reaches the output, close the milestone with the note and skip Phase 996.2.
  - verify: the user has the finding.
  - size: S

- [x] M996.P1.T3 — Locate the stale GPU-side state
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (AOV render buffers, readback ~3678, `componentToFloat` ~3300), Storm render-buffer setup and reuse in `Engine/Nodes/Scene/USDRender.cpp`; a temporary diagnostic on the milestone branch only
  - approach: read how Storm's AOV render buffers are allocated, resized, cleared and reused between renders and between stage edits (e.g. a buffer allocated without a clear, a resolve from a stale MSAA buffer, a reused buffer after a prim set change, a depth/colour attachment not cleared when the camera or scene changes). Add an env-gated diagnostic that counts non-finite values in the raw AOV buffer before conversion and after, per render. Build an AppImage through a remote gate and run the probe's `nobase` case several times in fresh and warmed sessions to see where the NaN first appear.
  - verify: a Decisions note names the stage that first holds the NaN and the state that is stale.
  - size: L

## Phase 996.2: Fix the stale state

- [x] M996.P2.T1 — Failing test that reproduces the non-finite pixels
  - files: `Tests/Scene/USDRenderStorm_Test.cpp` (a new case beside ~1696), a small fixture scene under `Tests/` if the Lobby itself cannot be used (LFS: no large scenes)
  - approach: reduce the Lobby's cause from T1 to a minimal scene (a few prims) and assert every float of the rendered RGBA and depth planes is finite.
  - verify: the test fails on main for the reason T1 found.
  - size: M
- [x] M996.P2.T2 — Fix at the stage T1 names
  - files: per T1; likely `Engine/Nodes/Scene/HydraRenderImpl.cpp` (readback) or the Storm scene setup in `Engine/Nodes/Scene/USDRender.cpp`
  - approach: fix the cause where it arises; add a readback guard only if Storm's own shading makes them, mapping NaN to 0 and leaving finite and infinite light as is.
  - verify: the P2.T1 test passes; Storm goldens unchanged.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests`, PR CI green; the Lobby re-render at 320x180 holds no non-finite pixel in the output. Not applicable: GUI bench.
- 2026-12-29 (natron-executor-7) — P1.T1 finding (probe `.local/tmp/m996-probe`, F67 AppImage = main plus F67, llvmpipe, Lobby at 320x180, CamLobbyWide). As shipped, with or without the dome: no NaN or Inf in R, G, B, A or primId; depth.Z has 5989 +Inf, all on pixels with alpha below 1 — intended, `HydraRenderImpl.cpp` ~5013 maps "nothing hit" to +Inf. Colour max 63.97, nothing at the 65504 clamp. The reported 410 did not reproduce. With `assembly_BaseBuildingL0` deactivated, NaN appear in R, G and B together (never alpha, never Inf) and the count changes with render order: 21555 (after another case), 688 (fresh session; on `FixtureBloomFrame`/`ArrayBloomWood` around the LightBloomDisc disk lights, no bound material), 0 (after the dome case). That order dependence points at stale or uninitialised state rather than a deterministic shading NaN. Not yet known whether they are in Storm's raw AOV or appear in conversion; that needs the readback counter.
- 2026-12-29 (user) — Find and fix the GPU-side state issue (not a readback guard, not close). Added P1.T3 to locate it; Phase 996.2's test reproduces it with the pruned Lobby case reduced to a small scene, and the fix goes where the state goes stale.
- 2026-12-30 (natron-executor-7) — P1.T3 probe on the diagnostic AppImage (49c2194590 on F56/main, llvmpipe, Lobby 320x180; data `.local/tmp/m996-probe/out-{warm,nobase-fresh,forceclear,freshengine}/`, log `.local/tmp/cat-pm/m996-probe-variants.log`). On this build the shipped Lobby itself reproduces: 410 NaN in R,G,B (alpha clean), already in Storm's raw MSAA colour AOV before conversion. Zero-clearing the AOV textures before each pass changes nothing, so the NaN are written by the render, not left in reused memory. A fresh Storm engine per render cleans the full-scene cases (0) but nobase still gives 688; nobase alone in a fresh session gives 401; the first render of a fresh session gave 410 in one run and 0 in another. So: shading-produced NaN on some geometry, modulated by engine-held state (lighting/shadow/texture resources), not a buffer-reuse bug.
- 2026-12-30 (opus implementer, natron-executor-7) — Root cause: Storm asks for 16x anisotropic filtering (`hgiGL/sampler.cpp` ~66-81, `HGI_MAX_ANISOTROPY` default 16) and llvmpipe returns NaN from an anisotropic read whose coordinate is constant across the pixel. Lobby's `FixtureBloomFrame` (`Looks/RustedMetalFrame`) has textures but no `st`, so every pixel reads one coordinate; the NaN normal sample goes through PerturbNormal and the lights. Run-to-run variation is the software texture budget admitting or refusing that normal map depending on claim order. Not stale GPU state. Fix (af41b25432): `StormTextureBudget::limitAnisotropyForSoftwareGL()` sets `HGI_MAX_ANISOTROPY=1` (unless the user set it) when only software GL is found, at startup and on first software context; hardware GPUs unchanged. Test `USDRenderStormTest.TexturesReadAtOneCoordinateShadeFinitePixels`. Diagnostics reverted (3c9834f4ba). Expect llvmpipe goldens to shift; `kProjectedEdgeTolerance` may no longer be needed.

## Decisions

- 2026-12-30 — Review r1 on #898 (1 medium, 2 low): fixed in 231563d25a. HGI_MAX_ANISOTROPY is set only at single-threaded startup (AppManager::loadInternal, and GuiApplicationManager::checkGLContextRequirements for GUI runs); USD has no runtime setter. Remaining gap: a headless run whose startup probe finds no renderer or a hardware one, but whose Storm context lands on llvmpipe, keeps 16x anisotropy; set HGI_MAX_ANISOTROPY=1 by hand there.
