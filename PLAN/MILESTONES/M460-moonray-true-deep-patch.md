# M460 - MoonRay True Deep Patch

Make MoonRay's deep output true deep in our MoonRay fork. Upstream MoonRay records only the first surface each camera ray hits for presence ("first hit only for now", `ShadeBundleHandler.cc:211`), so flattened deep differs from beauty wherever surfaces overlap (RMSE 0.106). M255 - Delegate Output Spikes' +76/−12 patch (`spike/m255/moonray/moonray-true-deep.patch`, c8e1892ee, branch `spike/m255-delegate-output`) records every presence layer and brings the flatten to RMSE 0.0001 in vector, scalar and Hydra-over-Arras renders. This milestone lands it, adds deep AOVs and volume segments behind presence, and lowers the deep Z tolerance default. Fork-only: no Natron engine code changes.

## Scope

**In:**
- The true-deep presence patch in charlesangus/moonray, with the openmoonray pin bumped and the image republished.
- Deep AOVs on behind-surface samples, and volume segments (colour + alpha, z..zback) accumulated across progressive passes and recorded behind presence.

**Out:**
- The DeepFrame Arras message and hdMoonray assembly: M461 - MoonRay DeepFrame Over Arras.
- USDRender wiring: M258 - MoonRay Deep Output.
- MoonRay's DCX writer: not fixed (user, 2026-11-16).

**Edge cases:**
- Opaque and glass scenes: deep output unchanged from upstream.
- Batch and progressive (Arras) renders: sample counts agree within noise.

## Phase 460.1: True deep in the MoonRay fork

- [x] M460.P1.T1 — Every presence layer gets a deep record (fork 799d47e pinned in a4bb52fe3; presence probes RMSE 1e-4)
  - files: charlesangus/moonray (`lib/rendering/pbr/integrator/PathIntegrator.{h,cc}`, `lib/rendering/pbr/handlers/ShadeBundleHandler.cc`), the openmoonray pin, `tools/ci/local/Dockerfile`, `tools/ci/local/build-moonray.sh`
  - approach: land `spike/m255/moonray/moonray-true-deep.patch` on the fork's Natron branch; bump the pin; publish the image and recreate natron-dev.
  - verify: `spike/m255/moonray/variants.sh` on the new image: presence vector and scalar flattened RMSE ≤ 1e-3; opaque and glass outputs unchanged.
  - size: M

- [x] M460.P1.T2 — Deep AOVs and volumes behind presence
  - files: charlesangus/moonray (`lib/rendering/pbr/integrator/PathIntegrator.cc` near :1486; volume deep near `lib/rendering/rndr/RenderContext.cc` :3465)
  - approach: behind-surface scalar samples carry deep AOVs; volume segments (colour and alpha, z..zback) accumulate across progressive passes and record behind presence.
  - verify: batch and Arras renders of a fog box behind a 50% presence card give segments with zback > z, flattened RMSE ≤ 1e-3, and batch and progressive counts that agree within noise.
  - size: L

- [x] M460.P1.T3 — Deep Z Tolerance sent by Natron
  - files: `Engine/Nodes/Scene/MoonRaySettings.cpp`, the hdMoonray scene-variable pass-through if needed (fork), `Tests/Scene/USDRenderMoonRay_Test.cpp`, `Engine/Nodes/Scene/docs/USDRenderSettings.md`
  - approach: a `deepZTolerance` "Deep Z Tolerance" setting on the MoonRay render settings with a smaller default than MoonRay's scene variable (pick it from the variants/fog probe so overlapping presence layers aren't merged), sent as the `deep_z_tolerance` scene variable; MoonRay's own default stays untouched in the fork (user, 2026-11-30).
  - verify: a ctest asserts the setting reaches the render's scene variables; the fog probe's presence-layer count is unchanged at the new default.
  - size: M

**Verification gate:** `variants.sh` and the fog probe pass on the published image; existing MoonRay ctest (`ctest -R MoonRay`) green on that image.

## Decisions

- 2026-11-16 — **Split from M258 - MoonRay Deep Output (user, inbox and grill):** fork-only work with no dependency on M286 - Utility Renderer Deep Output, so it can run now.
- 2026-11-16 — **Volume deep segments carry colour and alpha (user, M255 P2.T3 decision 7).**
- 2026-11-22 — T1 landed on the forks (moonray 799d47e4, openmoonray c4edab6) and pinned in a4bb52fe3; the remote fast gate with the rebuilt image is green (full ctest). Still to run: `variants.sh` in the image (presence flattened RMSE ≤ 1e-3; opaque and glass unchanged) before checking T1 off.
- 2026-11-24 — T2 AOV rule (PM default, consultant; reversible): each deep sample carries its own surface's AOVs. Additive (light/LPE, AVG, SUM) per layer so layers sum to flat; per-surface values (depth, P, N, motion, attributes, CLOSEST) as that surface's value weighted by its layer weight; MIN/MAX get a per-channel min/max merge in DeepBuffer (finite values, no weight divide); IDs per layer as today. Split in computeRadiancePresence with a per-layer AOV array merged upward by filter (DeepParams::mPresenceAovs); flat AOV output must stay bit-identical.
- 2026-11-24 — T2 follow-ups (PM, consultant): progressive volume deep averages each pass into the stored per-pixel list weighted by sample count in transmittance space (using the pass's own per-pixel count for the vacuum term), no raw-input retention; MIN/MAX deep channels are written premultiplied by alpha in the Natron output and stay out of the flatten RMSE; a ray crossing a volume in pieces is one pixel sample (per-segment origin); a ray that passes presence then misses leaves no deep sample, as upstream. MIN/MAX in opaque deep output now come out min/max instead of a weighted average of ±inf starting values — beauty and every other channel unchanged.
- 2026-11-24 — T2 forks pushed: moonray natron/m460-deep-aovs b395e85; openmoonray natron/m460-deep-aovs-v2 a8cf5f8 = main's pin ee4955e with moonray bumped (keeps M494's hdMoonray). Pinned in the lane after merging main. M345 - VDB Rendering Fixes restacks hdMoonray on openmoonray natron/m345-volumes-v2 (55a3a69): whichever merges second rebuilds the openmoonray commit with both gitlinks. Next: gate, then the spike variants and flat-AOV parity on the published image.
- 2026-11-27 (PM) — MoonRay pin is openmoonray natron/m460-deep-m496 = a5d246c08e (the deep patch a8cf5f8 merged with main's d169038bc95a: arras orphaned-process fix, hdMoonray Waiting for engine). It does not contain F1's natron/f1-volumes-m496 (bf947d3ef4, M345's volume fixes): whichever of F1 and F24 reaches main second must merge the other's openmoonray line, with a real hdMoonray merge first. variants.sh lives on spike/m255-delegate-output (spike/m255/moonray/); no fog-probe script exists yet.
- 2026-11-30 (user) — Confirms the T2 defaults: each presence layer's deep sample keeps its own surface's min/max/closest values; fog behind a 50% presence card keeps its own segments (not clipped); progressive volume deep merges across passes by depth. The deep Z tolerance default is lowered by Natron sending the value (new T3), not by changing MoonRay's default in the fork.
- 2026-11-30 (PM) — Fog probe run on e46426658da14f08: two probe bugs fixed in cf7e907e57 (unnormalised sun rendered black; a presence-0 fog surface dropped fog from flat alpha). Deep Z Tolerance 0.1 confirmed: MoonRay merges by ray distance from the first sample, so 0.0001 splits every pixel sample; at 0.1 each card is exactly one layer and 2 merges the cards. Remaining: progressive deep fog 1.69× bright (DeepBuffer mergeSegments adds the next segment's channels twice); flat with a presence-0 shell differs with deep on. Fork fix in progress.
- 2026-11-30 (PM) — Fork fix: moonray natron/m460-deep-aovs 8fd3cb2 (mergeSegments added the next segment's channels twice when folding passes), openmoonray natron/m460-deep-m496 7d524a9, pinned in 0b46100689; image 7e8e365cc3685d20. On it: fog probe all OK (progressive flatten RMSE 0.00036, batch 0.00056; Deep Z Tolerance 0.1 = one layer per card), spike run.sh MOONRAY DEEP PROBE OK, variants.sh: presence flattened RMSE ≤ 1.1e-4 (vec/scalar/ztol/maxdepth0), opaque and glass unchanged; presence_vec_dcx off (MoonRay's DCX writer, out of scope per 2026-11-16). The presence-0 volume shell's flat difference is scalar vs vector mode (deep+volume forces scalar), not the patch: deep on/off bit-identical within a mode. Remaining: gate5 MoonRay ctest.
- 2026-11-30 (PM) — gate5 on 0b46100689 (image 7e8e365cc3685d20): MoonRay/RenderSettings ctest 9/9, m253 GUI 60/60. All tasks done; PR next.
- 2026-11-30 (PM) — Merged into feature/f24-deep-rendering via PR #423 (review r1 3 fixed; gate7 + PR CI green after one unrelated MoonRay hang rerun).
