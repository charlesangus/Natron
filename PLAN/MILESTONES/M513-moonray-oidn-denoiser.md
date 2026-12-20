# M513 - MoonRay OIDN Denoiser

MoonRay's denoiser does not work in our build. The knob tooltips say so (`Engine/Nodes/Scene/MoonRaySettings.cpp:122`, `:158-171`): Enable Denoise asks for the OptiX denoiser, which this CPU-only build lacks. `enableOIDN` only turns denoising on again, and no render output is marked as the albedo or normal input. MoonRay is built from Natron's fork (`github.com/charlesangus/openmoonray`, branch `natron/v2026.29.1`, pinned by `NATRON_MOONRAY_COMMIT` at `tools/ci/local/Dockerfile:70`) by `tools/ci/local/build-moonray.sh`. Natron's changes are commits on the forks of moonray, hdMoonray and the other submodules, and the build applies no patches. Make OIDN the denoiser and mark the guides, so the existing controls work.

## Scope

**In:**
- Fork commits: select OIDN; have hdMoonray mark albedo/normal guide outputs when guiding is on.
- A pin bump.
- Natron tooltips that describe the working controls.
- A render test showing the noise is reduced.

**Out:**
- Cycles path guiding.
- OptiX/XPU.
- New denoiser knobs. Labels and script names stay as they are.

**Edge cases:**
- Guiding on with no albedo/normal AOV requested: hdMoonray adds the guide outputs itself, and they are not shown as AOVs.
- OIDN missing at runtime: the render still succeeds and the log line says so.

**Assumptions:**
- The image's OpenImageDenoise (`build-moonray.sh` header line 16) is found by MoonRay's `mcrt_denoise` at configure time. P1 checks this.

## Phase 513.1: Trace

- [x] M513.P1.T1 — Trace denoiser selection and guide inputs in the fork
  - files: read-only: a clone of the fork at the pinned commit under `build/` (moonray `mcrt_denoise`, the render driver's denoiser selection, scene variables, RenderOutput's denoiser-input attribute, hdMoonray's render settings and AOV handling), `tools/ci/local/build-moonray.sh`
  - approach: consultant (opus) names the code that picks OptiX over OIDN, where `enableOIDN` is read, whether OIDN is compiled in, and how a RenderOutput is marked as the albedo or normal guide and where hdMoonray creates outputs. It records the patch points per repository as a decision.
  - verify: a decision naming file:line for each patch point and the repositories touched
  - size: L

## Phase 513.2: Fork changes

- [x] M513.P2.T1 — Select OIDN in MoonRay
  - files: fork repositories named by P1.T1 (moonray and/or hdMoonray), branch `natron/v2026.29.1`
  - approach: when denoising is on and OptiX is unavailable, or `enableOIDN` is set, use the OIDN denoiser on the CPU. Commit on the fork with an explanatory message.
  - verify: the fork builds with `build-moonray.sh` (PM runs the image build at the phase end)
  - size: L
- [x] M513.P2.T2 — Mark albedo and normal guide outputs from hdMoonray
  - files: the fork's hdMoonray (per P1.T1)
  - approach: when `denoiseAlbedoGuiding` or `denoiseNormalGuiding` is on, create or flag the matching render outputs as denoiser inputs, without exposing them as user AOVs
  - verify: the same image build as P2.T1
  - size: M
- [x] M513.P2.T3 — Bump the MoonRay pin
  - files: the fork super-repository (submodule pins), `tools/ci/local/Dockerfile:70`, `tools/ci/local/README.md` (pin note)
  - approach: point the super-repository at the P2 commits and set `NATRON_MOONRAY_COMMIT` to its new SHA, as README.md:130 describes
  - verify: the published image builds; `build-moonray.sh`'s closing library checks pass
  - size: S

## Phase 513.3: Natron

- [x] M513.P3.T1 — Tooltips for working denoise controls
  - files: `Engine/Nodes/Scene/MoonRaySettings.cpp` (:122, :158-171)
  - approach: rewrite the group and knob tooltips to say what each control does now, and drop the "expect no effect" and "stays noisy" text. Keep `enableOIDN` following Enable Denoise, with a reason that matches the new behaviour. Never name other products.
  - verify: phase build; `ctest -R USDRenderMoonRay` (the settings audit, ~:1209) passes
  - size: M
- [x] M513.P3.T2 — Test that denoising reduces the noise
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (the denoise test, ~:1180)
  - approach: render a flat-lit card at 2 samples a pixel with and without Enable Denoise, plus once with both guides on. Assert each render succeeds, the variance in a flat region drops by a clear factor with denoise on, and the log has no OptiX notice. Bundled gtest is old: no `GTEST_SKIP`, `INSTANTIATE_TEST_CASE_P` only, no `ASSERT_TRUE(ptr)`.
  - verify: `ctest -R USDRenderMoonRay` passes on the new image
  - size: M

**Verification gate:** the image is rebuilt on the new pin; `ctest -R "USDRenderMoonRay|MoonRayAovs"` green; full debug PR CI green on the new image.

## Decisions

- 2026-12-20 — P1.T1 trace: only the **hdMoonray** fork changes; mcrt_denoise (OIDN built unconditionally, `find_package(OpenImageDenoise REQUIRED)`), mcrt_dataio, scene_rdl2 and moonray are untouched. Denoising runs client side (mcrt_dataio `ClientReceiverDenoiser::setupDenoiser`), driven by hdMoonray's Hydra settings, not an rdl2 variable. OptiX wins because `ArrasSettings::applySettings` (ArrasSettings.cc:304-317) never calls `setDenoiseEngine` (default OPTIX, ArrasSettings.h:57), `ArrasRenderer::mCurrentDenoiseEngine` is uninitialised (ArrasRenderer.h:111), and `connect()` recreates the receiver (default OPTIX) re-sending only the mode (ArrasRenderer.cc:137-145). Patch points: (a) applySettings sets engine OIDN, default OIDN; (b) initialise and re-send the engine on reconnect; (c) `RenderDelegate::getRendererApplySettings` (RenderDelegate.cc:397-406) syncs hidden `/_denoise/albedo` (material aov albedo) and `/_denoise/normal` (state variable N) RenderOutputs flagged `denoiser_input`, active when denoise and the guide flag are on — never RenderBuffers, so never AOVs. Super-repo bumps only the hdMoonray gitlink; Natron pins: Dockerfile `NATRON_MOONRAY_COMMIT`, README note, `tools/ci/deps/pins-image.json`. A missing OIDN core lib fails hd_moonray load (hard link dep, bundled by stage-bundle); a missing device module logs a receiver error and returns the undenoised image. The first image of a frame is never denoised — the test reads the finished frame.
- 2026-12-20 — The real pin is `tools/ci/local/deps/pins-image.json` (`openmoonray` entry: commit, submodule_commits, version, asset, sha256); the Dockerfile has no `NATRON_MOONRAY_COMMIT` any more, so P2.T3 edits only pins-image.json. Fork work branches off the current pin (openmoonray 13cc6efb, hdMoonray 31aa9cb), not `natron/v2026.29.1`: hdMoonray `natron/m513-oidn-denoise` eac9448 (OIDN engine, sent to every new receiver) + 832ec6c (hidden `/_denoise/albedo|normal` guides with their own channel names, off when a user output already carries that guide); openmoonray `natron/m513-oidn-denoise` e17877f391. Snapshot `openmoonray-e17877f391f5.tar.gz` uploaded to the mirror.
- 2026-12-20 — Phases 513.2–513.3 done: cb2952d747 (pin), 5016147a61 (tooltips, test), 31b9fc4109 (shader manifest names the new pin — dev-image's manifest drift check failed on the commit field). Image rebuilt (dev-image 50606883626). Gate 1 (run 50609811310) 1508/1508 (GeoWrangleGpuTest retry). Denoise test at 2 spp: variance 5.76e-5 off, 6.23e-6 on (9×), 1.13e-5 with guides (5×). Draft PR #739.
