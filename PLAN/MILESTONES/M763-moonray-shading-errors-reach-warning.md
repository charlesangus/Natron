# M763 - MoonRay Shading Errors Reach Warning

MoonRay counts shading errors while it renders (for example `UsdUVTexture("..."): (3056 times) unknown oiio sample failure` for a texture file that exists but is not an image) and logs them only in `RenderContext::stopFrame()` through `reportShadingLogs()`. `mcrt_computation` calls `stopFrame()` after it has sent the FINISHED frame (`lib/engine/mcrt/RenderContextDriver_onIdle.cc` ~160-171), the log forwarder ships the line with a later heartbeat, and Natron has by then stopped reading (converged at `HydraRenderImpl.cpp` ~2780 and the warning built at ~2871). So the render node's warning never shows these errors. M729 - MoonRay Render Hang Fails Fast forwards the errors logged during render prep; this milestone makes the render-time ones arrive too. Origin: inbox new-milestone 2026-12-03T21:10 (split out of M729).

## Scope

**In:**
- `mcrt_computation` logs the frame's shading errors before it sends the final (FINISHED) frame, so they reach Natron's log capture (`MoonRayAovs::LogCapture`, `Engine/Nodes/Scene/MoonRayAovs.cpp` ~549) before Natron stops reading.
- The Natron side attributes such an error: a shading error from a texture shader with a file input is reported under "MoonRay could not read these texture files:" with the file path; any other shading error on a shader is reported in the materials form ("MoonRay could not render these materials as authored:") with the shader's prim path.
- The pin bump that carries the change.
- Tests: a USD scene with a texture pointing at a non-image file shows the warning on the render node.
- No warning for Natron's own `natronProjectionFrame*` projection primvars (inbox 2026-12-19, from M568 - USD Render Geometry Settings).

**Out:**
- Option B of the inbox entry (hdMoonray reporting when the post-finish message arrived, and Natron waiting for it after convergence): rejected, see Decisions.
- A moonray fork change to stop `stopFrame()` printing the errors a second time: rejected, see Decisions.
- The hdMoonray image counter: M755 - hdMoonray Image Counter (also moves the pin).
- Errors logged during render prep: already forwarded by M729.

**Edge cases:**
- The same error lines appear twice on the render process's stderr (once from the early call, once from MoonRay's own `stopFrame`); Natron's `appendName` (`MoonRayAovs.cpp`) already de-duplicates names, so the warning lists each file or shader once. Counts in the text (`(3056 times)`) differ between the two lines only if more errors land between them: the warning shows the name, never the count.
- A frame with no shading errors: no output, no warning.
- A frame aborted or restarted before FINISHED: no early report; the next complete frame reports.
- Several frames of one session (progressive passes, animation): `reportShadingLogs()` is also what resets the shaders' fatal flag per frame, so an early call must leave that behaviour to the later `stopFrame()` and must not reset it twice mid-frame (see T1).
- The same shader fails on every pixel: one name in the warning.

**Assumptions:**
- `RenderContext::reportShadingLogs()` is private (`moonray/lib/rendering/rndr/RenderContext.h` ~653, private from ~604), so `mcrt_computation` cannot call it as it stands. T1 decides the narrowest route: a one-line public accessor in the moonray fork, or reading the log-event registry (`scene_rdl2::rdl2::Shader::getLogEventRegistry().outputReports(formatter)`) directly from `mcrt_computation` with the same formatter. T1 also checks whether `outputReports` clears the registry (in which case no duplicate arises at all).
- Natron's log capture takes everything the render process logs on stderr through M729's forwarder before Natron stops reading, once the lines precede the final frame.

## Decisions

- 2026-12-04 — (user) Option A: `mcrt_computation` logs the frame's shading errors before the final frame is sent. Option B (waiting for a post-finish message) is not taken.
- 2026-12-04 — If MoonRay's own `stopFrame()` then prints the same errors a second time on stderr, accept the duplicate rather than pin a further fork: Natron de-duplicates names in the warning, and the extra stderr lines are harmless. Where the early call can only be made with a change to the moonray fork (private `reportShadingLogs`), prefer reading the registry from `mcrt_computation` so the moonray pin does not move; fall back to a one-line public accessor in the moonray fork only if the registry is not reachable.
- 2026-12-04 — Fork and pin state, as read from `origin/main` (executor: re-check before starting). `tools/ci/local/build-moonray.sh` fetches `moonray/moonray_arras/mcrt_computation` at the gitlink the pinned `charlesangus/openmoonray` commit records (`NATRON_MOONRAY_COMMIT` in `tools/ci/local/Dockerfile` ~70), and the super-repo's `.gitmodules` at the current pin points it at upstream `https://github.com/dreamworksanimation/mcrt_computation.git`, with no Natron change. A Natron fork `charlesangus/mcrt_computation` already exists with branches `natron/v2026.29.1`, `natron/m461-deepframe` (the deep-frame band sending, cited in the `onIdle` code above) and `natron/m729-watcher-lost-wakeup`; a local clone is at `.local/forks/mcrt_computation` (remote `fork`). So no new repository is needed: T1 commits on top of the fork's `natron/v2026.29.1` (or on whichever branch the super-repo's gitlink has moved to by then, checking `gh api repos/charlesangus/openmoonray/contents/.gitmodules`) and the super-repo `.gitmodules` url for this submodule is switched to the fork if it is still upstream. That is one extra pin move, not a third fork.
- 2026-12-04 — A shading error on a texture shader is reported under "could not read these texture files" with the file path when the shader has a file input; otherwise it goes in the materials form with the shader's path. Rationale: the texture line tells the artist which file to fix, which a shader path alone does not; shaders without a file have nothing better to name than themselves.

## Phase 763.1: The early report in mcrt_computation

- [ ] M763.P1.T1 — Log the frame's shading errors before the final frame is sent
  - files: `.local/forks/mcrt_computation/lib/engine/mcrt/RenderContextDriver_onIdle.cc` (~160-171, around `sendProgressiveFrameMessage` / `stopFrame`), possibly `lib/engine/mcrt/RenderContextDriver.h`; in the moonray fork only if forced: `lib/rendering/rndr/RenderContext.h` (~653) and `RenderContext.cc` (~2727)
  - approach: first read `outputReports` and the log-event registry in `scene_rdl2` (`Shader::getLogEventRegistry`) and settle the three questions in Assumptions; record the answers as a comment-free note in the commit message. Then make the FINISHED path report before the send: just before `sendProgressiveFrameMessage(...)` sends the last frame (the call whose true return currently triggers `stopFrame()`), emit the same lines `reportShadingLogs()` would, through the logger MoonRay's own call uses, without resetting the shaders' fatal flags (those stay with the later `stopFrame()`). The deep-frame path (`startDeepFrame()` / `sendDeepFrameBands`, `RenderContextDriver_deepFrame.cc` ~90) stops the frame itself later: the early report must happen once per frame on both paths. Work in a clone on the fork's `natron/v2026.29.1` branch; commit on top and push; never rebase or force-push. Comments in the code state what the code does and never mention other applications.
  - verify: with a built MoonRay (the container's `/opt/moonray` or a local build of the fork), render a small scene whose `UsdUVTexture` reads a text file renamed `.png` through `execComp`/`hd_moonray` and show the `unknown oiio sample failure` line on stderr BEFORE the frame's FINISHED message (compare the log order against the frame messages with MoonRay's debug logging), and that a scene with no errors prints nothing extra. The Natron-level proof is T3's test.
  - size: L

- [ ] M763.P1.T2 — Pin the fork commit
  - files: `tools/ci/local/Dockerfile` (`NATRON_MOONRAY_COMMIT`), `tools/ci/local/README.md` (the list of forks at ~118-125: add `charlesangus/mcrt_computation` with what it carries)
  - approach: per the README's "To move the pin": push T1's commit to the fork branch, then in `charlesangus/openmoonray` branch `natron/v2026.29.1` bump the `moonray/moonray_arras/mcrt_computation` gitlink to it and, if `.gitmodules` still names upstream, change that submodule's url to `../mcrt_computation` (the URL must stay under `github.com/charlesangus`, which `check_origin` in `tools/ci/local/build-moonray.sh` ~58-66 enforces); push (append only); set `NATRON_MOONRAY_COMMIT` to the new super-repo SHA (40 characters). Base the bump on the current super-repo tip: M755 may have moved it first. The `build-moonray.sh` submodule loop (~108) needs no change.
  - verify: `gh api repos/charlesangus/openmoonray/contents/moonray/moonray_arras/mcrt_computation?ref=<sha> --jq .sha` equals T1's commit; the remote image build's MoonRay layer completes (`build-moonray.sh` checks every fetched SHA).
  - size: M

## Phase 763.2: Natron reports them

- [ ] M763.P2.T1 — Attribute a shading error on a texture shader to its file, other shaders to their path
  - files: `Engine/Nodes/Scene/MoonRayAovs.cpp` (`failedTexture` ~331-359, `warningText` ~660-745, `kindOf`, `leadingPath`, `isBenignNotice`), `Engine/Nodes/Scene/MoonRayAovs.h` (~175-185 doc comments), `Tests/Scene/MoonRayAovs_Test.cpp` (~300-320 has the texture cases)
  - approach: add the shading-log form to the parser: a notice `UsdUVTexture("<shader path>"): (<n> times) <description>` (formatter in `reportShadingLogs`: class name, quoted shader path, `(count times)`, description; `leadingPath` already reads the leading class and path, check it copes with the `(N times)` rest). When the shader at that path is on the stage, a texture shader (class `UsdUVTexture`, or any shader prim with an `inputs:file` asset input) with a non-empty file input is reported through `appendName(&names[eKindTexture], ...)` with the file path (resolved asset path as authored, `LiveTextureStore` source name when it is a live texture, as the existing branch does at ~684); a texture shader without a file input, and every non-texture shader, goes through the existing materials path with the shader prim's path (the `kindOf` result, name plus message). Warning-level and error-level notices both count; the notice must still not repeat an error already listed (`appendName` de-duplicates). Keep `errorText` (~754) from echoing these lines as hard errors: they name a shader on the stage, so the existing `nearestPrim(stage, path)` skip applies, check it with the test.
  - verify: extend `MoonRayAovsTest` in `Tests/Scene/MoonRayAovs_Test.cpp`: a notice list with the `(3056 times) unknown oiio sample failure` line for a `UsdUVTexture` whose stage prim has `inputs:file = @/tex/a.png@` yields `MoonRay could not read these texture files: /tex/a.png`; the same line for a shader with no file input yields the materials line naming the shader path; a duplicate of the line yields one entry; a non-shading error still behaves as before. Bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - size: M

- [ ] M763.P2.T2 — A non-image texture file shows the warning on the render node
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (`USDRenderMoonRayTest`, near `WarnsOfAnUnsupportedLightAndStillRenders` ~524), a small fixture under `Tests/fixtures/` (a text file named `not-an-image.png` of a few bytes, and a USDA scene with one textured quad using it, or the test authors the scene into the build directory)
  - approach: render the scene through USDRender with MoonRay (the test returns early when MoonRay is unavailable, like its neighbours) and read the node's warning the way `WarnsOfAnUnsupportedLightAndStillRenders` does. Fixtures stay tiny (no new images; a text file is enough). Also add the negative: the same scene with a real small PNG gives no texture warning. The fix is only complete with T1's pin in the build: this task's gate runs after T1 and T2 of phase 1 have built.
  - verify: `USDRenderMoonRayTest.AFileThatIsNotAnImageWarnsOnTheNode` expects the warning to contain `MoonRay could not read these texture files:` and the file's path, on 20 consecutive runs (`--gtest_repeat=20`, grep for FAILED, never count PASSED), proving the lines arrive before Natron stops reading rather than by timing luck; also run `USDRenderMoonRayTest.*` and `MoonRayAovsTest.*`.
  - size: M

- [ ] M763.P2.T3 — No warning for Natron's own projection primvars
  - files: `Engine/Nodes/Scene/MoonRayAovs.cpp` (`isBenignNotice`), the camera-projection authoring that writes `natronProjectionFrame` and `natronProjectionFrameColumn0..2` (find it from those names under `Engine/Nodes/Scene/`), `Tests/Scene/MoonRayAovs_Test.cpp`
  - approach: MoonRay renders of camera projections warn "MoonRay could not render these prims as authored" for these Natron-internal primvars when there is no frame hold (seen in gate 50513242381, shard 1, in a passing projection test), because `isBenignNotice()` exempts only the frame-hold primvars. Prefer not authoring the primvars when they are unused (no frame hold); if MoonRay needs them authored, exempt them in `isBenignNotice()` by exact name. Either way, a genuinely unsupported primvar still warns.
  - verify: a `MoonRayAovsTest` case feeds the notice lines for these primvars and gets no warning, while an unknown primvar still warns; or, if the authoring changed, a projection render without a frame hold carries no warning.
  - size: M

**Verification gate:** build with the new pin in the image; ctest `MoonRayAovsTest.*`, `USDRenderMoonRayTest.*`, `ProgressiveRenderTest.*` (MoonRay cases); a GUI script is not needed (no knob or viewer change: the warning text is read from the node in the test); remote PR CI green on both the release and debug-assert legs.
