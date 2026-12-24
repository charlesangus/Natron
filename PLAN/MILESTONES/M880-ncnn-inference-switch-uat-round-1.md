# M880 - ncnn Inference Switch UAT Round 1

Fixes the F49 - ncnn Inference Switch UAT feedback from 2026-12-18, given by the user on the AppImage in build/appimages (Natron-f49-ncnn-inference-switch). Member of F49. It branches from `feature/f49-ncnn-inference-switch` (PR #649) and merges back into it.

## Feedback (user, 2026-12-18, verbatim)

- abort is slow/doesn't work (tested bsrgan 2x on cpu)
- download model should be greyed out/hidden if it's downloaded already
- rawnind utnet2 linear gave junk data (huge negative values), tested on vulkan (too slow to use cpu)
- nind unet worked but gave junk data around frame edges
- nafnet sidd worked (no action)

## Feedback round 2 (user, 2026-12-22, verbatim)

- ncnn uat - the upscalers create junk data/really weird images

## Scope

**In:** the four defects above.

**Out:** new models or backends.

## Tasks

- [x] M880.P1.T1 — Pause and Stop abort a lone frame render
  - files: `Gui/ViewerTab10.cpp`, `Gui/ViewerTab40.cpp`, `Gui/Gui.cpp`, `Gui/Gui20.cpp`, `Engine/ViewerInstance.cpp`, `Tests/gui/m773_openvino_nodes.py`
  - approach: an explicit user abort passes `keepOldestRender=false`. Scrubbing and drafts keep the oldest render.
  - verify: a GUI section starts a BSRGAN render, presses Pause or Stop, and finds the cores idle within 2 s.
  - size: M
- [x] M880.P1.T2 — Download Model is disabled when installed
  - files: `Engine/Ai/ModelKnob.cpp`, `Tests/Ai/ModelKnob_Test.cpp`
  - approach: `updateDownloadKnob()` enables the button only when the model is not installed and not downloading. It runs on refresh, on a models change, on a model choice and on download start.
  - verify: the button is disabled for an installed model and enabled for a missing one, and it flips on the downloader signals.
  - size: S
- [x] M880.P1.T3 — Tiles at the frame border get mirrored context
  - files: `Engine/Ai/TiledInference.cpp`, `Engine/Nodes/Filter/NeuralDenoise.cpp`, `Engine/Nodes/Transform/NeuralUpscale.cpp`, tests
  - approach: tiles extend `overlap` past the frame, `pack` mirrors coordinates outside the frame without repeating the edge pixel, and unpack crops to the target.
  - verify: a TiledInference unit test with an edge-sensitive fixture. The NIND edge band's RMS is no more than 1.5 times the interior's.
  - size: M
- [x] M880.P1.T4 — RawNIND UtNet2 Linear on Vulkan
  - files: `Engine/Ai/NcnnBackend.cpp`, `Engine/Nodes/Filter/NeuralDenoise.cpp`, tests
  - approach:
    - Turn the bf16 options off whenever the manifest says fp32.
    - Check the package's `output_scale`. If it is not absolute, port the gain match as an `AiTileFinish` for linear denoise models.
  - verify: a unit test on the session options. The real-model test runs on OpenVINO and on lavapipe Vulkan with finite output within ±2 times the input range.
  - size: M

- [x] M880.P2.T1 — Upscalers give junk images
  - files: `Engine/Nodes/Transform/NeuralUpscale.cpp`, `Engine/Ai/TiledInference.cpp`, `Engine/Ai/NcnnBackend.cpp`, tests
  - approach: diagnose first. Prime suspect: P1.T3's mirrored frame-border context, which extends tiles past the frame and crops on unpack; for an upscaler the output tile is scaled, so the crop, offsets or blend weights may not be scaled. Also check each upscaler model's input/output range and channel order on ncnn against its manifest.
  - verify: a real-model test per bundled upscaler (CPU, and lavapipe Vulkan where it fits) compares the output with a bicubic upscale of the input: finite, in range, and close in low frequencies (no tiling seams, no shifted or garbled tiles); and a TiledInference unit test with scale 2 and 4 on an edge-sensitive fixture.
  - size: L

- [x] M880.P2.T2 — Upscalers feed the model a tone-mapped, gamut-compressed, clamped image
  - files: `Engine/Nodes/Transform/NeuralUpscale.{h,cpp}`, the Model Colourspace knobs it uses, `Engine/Nodes/Transform/docs/NeuralUpscale.md`, `Tests/Native/NativeNeuralUpscale_Test.cpp`
  - approach: (user, 2026-12-22) convert the source into a tone-mapped and gamut-compressed space that handles the worst out-of-range values, clamp to 0–1, run the model, and invert back. Upscalers only; NeuralDenoise keeps its current conversion. Supersedes M207's "no automatic clamp" decision for NeuralUpscale.
  - verify: a test with a saturated ACEScg green and values above 1, upscaled with the default settings, gives finite output within a tolerance of a cubic upscale; the user's EXR repro (`.local/tmp/m880-p4/run.sh`) gives a clean image; NativeNeuralUpscaleTest passes.
  - size: L

- [x] M880.P2.T3 — Download button state follows the selected model (0e1d51289e, m880 branch)
  - files: the model knob / download button code (`Engine/Ai/ModelKnob.cpp` and its GUI side), a GUI script under `Tests/gui/`
  - approach: (user, 2026-12-24 UAT round 3) with no models downloaded, download one, then switch to a model that is not downloaded: the download button stays greyed out. Recompute the button's enabled state whenever the selected model changes and when a download finishes, from whether the selected model is present.
  - verify: a GUI script that downloads (or fakes the presence of) one model, switches to an absent one, and asserts the button is enabled, then back to the present one and asserts it is disabled. No further UAT (user): verified mechanically.
  - size: M

## Decisions
- 2026-12-24 — UAT round 3 accepted (user): only the download button greying is wrong; fix it as P2.T3, verified mechanically, no further UAT.
- 2026-12-18 — Diagnosis (opus consultant), recorded as tasks above.
  - **Abort:** the viewer's Pause and Stop never abort the oldest render, because `keepOldestRender` defaults to true.
  - **Download button:** nothing ever disables it.
  - **Edge junk:** tiles clipped at the frame get zero padding inside the network.
  - **UtNet2 Linear on Vulkan:** two hypotheses. Either the bf16 options are left at ncnn's defaults, or the RawNIND gain match is missing from NeuralDenoise's linear path.
- 2026-12-18 — All four fixes are at 22a6b6e349. Gate 50362544627: ctest 1371/1371, m642 111/0. m773_openvino_nodes failed in its abort section on a script bug (`app.getViewer` exists only on GuiApp), fixed at ebe4975d36; GUI re-run 50409567052 gave 209/0. PR #716 is a draft into feature/f49-ncnn-inference-switch, and a Claude review is running (Codex quota spent). The UAT AppImage and its round-2 steps are staged at build/appimages/Natron-f49-ncnn-inference-switch.{AppImage,md}.
- 2026-12-18 — Review round 1 (Claude opus, Codex quota spent): 1 major, 2 minor, 2 nit. The major one was that P2.T4's Vulkan junk was never shown fixed. Root cause: RawNIND UtNet2 Linear outputs the image times about -3.2e9 on every backend, and the package's `output_scale: match_gain` was not applied. The match_gain fix was already in 22a6b6e349, so the staged UAT AppImage has it. The bf16 lines change nothing, because ncnn defaults them off. At e13dc016af: real-model finite/range checks on OpenVINO and Vulkan (they skip in CI, which has no rawdenoise-nind-linear model), Download Model follows downloads started by other nodes, and the reflected-row buffer is reused. The 'dead updateDownloadKnob call' finding is declined: on the non-deferred path it is the only first update. Gate re-run.
- 2026-12-18 — Gate 50412957316 at e13dc016af: ctest 1371/1371, m642 111/0, m773 209/0. Review round 1 closed with replies on PR #716. The UAT AppImage was restaged from this gate.
- 2026-12-22 — P2.T1 investigation (opus): no repro. The UAT AppImage's CPU upscales were clean from the command line (RealPLKSR 2x single and multi-tile, BSRGAN 2x; mean error about 0.006 against a box-filtered reference, no seams) and in the GUI under Xvfb (RealPLKSR 2x, viewer at 75%, Auto Proxy). Tiling code review and a numpy simulation agree at 2x and 4x. Model packages match their manifest sha256. Not exercised: 4x models in the GUI, Vulkan, inputs outside 0–1 (Model Colourspace sRGB with no clamp), proxy below 1, large frames. Tests added at ba5e9ccd5c (scaled tiling at 2x/4x; real-model checks against a cubic upscale, which skip without installed models). Asked the user for a screenshot, input format and range, scale and settings.
- 2026-12-22 — P2.T1 root cause (opus, from the user's screenshot): a zoomed-out viewer renders below scale 1 (ViewerInstance mipmapLevelForZoom, Auto Proxy or not), and NeuralUpscale ran the model on the downscaled source, so BSRGAN saw a 256–512 px image and smeared it. Fix 9724dd1c40 (milestone/m880 branch): NeuralUpscale declares no render-scale support and pulls inputs at scale 1, so the engine renders full resolution and box-downscales, as RawNeuralDenoise does. Reverses M208's documented render-scale behaviour (no user decision behind it); a zoomed-out viewer now costs 4x/16x model work. Test ProxyIsTheFullResolutionRenderDownscaled replaces ProxyRendersAtTheRenderScaleTimesTheFactor. NeuralDenoise has the same render-scale behaviour; asked the user.
- 2026-12-22 — User: Auto Proxy off and viewer at 100% make no difference, and NeuralDenoise does not show the problem. Render scale is not the cause; 9724dd1c40 reverted in 47fd24f5b8, M208's render-scale behaviour stays.
- 2026-12-22 — P2.T1 root cause (opus, user's EXR `.local/03_2a_00201.exr`): scene-linear ACEScg footage (-0.6 to 15.3) converted to the default Model Colourspace sRGB reaches the model as -48 to 3 (wide-gamut green goes strongly negative); the models need 0–1. A clamp in model space fixes the repro (error vs cubic 0.078 → 0.015). (user) Use a tone-mapped, gamut-compressed space for the worst out-of-range values, then clamp; upscalers only, not NeuralDenoise. Task P2.T2.
- 2026-12-22 — P2.T2 (opus) e2d2beac43: model input = working space → ACES2065-1 → ACES 2.0 SDR 100-nit Rec.709 output transform (inverted after the model), clamped 0–1; new Tone Map knob (toneMap, default on); clamp also applies with Tone Map off; built-in ACES config as fallback without the aces_interchange role; NeuralDenoise unchanged. On the user's EXR the green screen and midtones are clean, but scene values 8–15 come back blotchy (the inverse of the near-flat shoulder magnifies model error; RealPLKSR highlights 23% off where the old path kept them). (user) Accept as is; offered cubic-in-highlights, gentler curve or residue and declined.
