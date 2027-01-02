# ODT OpenDRT

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| Stickshift reference against preset mode, at the defaults | exact | bit for bit | both DCTL programs on `openDrtSamples()` (`Tests/Dctl/OpenDRTReference_Test.cpp`) |
| Presets, applied Settings against preset mode | exact | bit for bit | every look × tonescale (0–13) × display encoding × `_cwp` (0–6), through the stickshift program (`Tests/Dctl/OpenDRTPresets_Test.cpp`) |
| Input matrices against OpenDRT's in→P3D65 | arithmetic, scaled | `kGamutTolerance` (`ParityTolerance::make(1e-6, 2e-6)`) | the 15 input gamuts (`Tests/Dctl/OpenDRTInput_Test.cpp`) |
| Input curves against OpenDRT's `linearize` | arithmetic | `kCurveTolerance` (`ParityTolerance::arithmetic()`) | the 10 input transfer functions (`Tests/Dctl/OpenDRTInput_Test.cpp`) |
| Core against the stickshift DCTL, power and HLG encodings | arithmetic, display light | `kOpenDRTCpuTolerance` (`ParityTolerance::make(0., 3e-6)`) | worst measured 2.5e-6; the port converts the input with one double matrix where the DCTL multiplies two float matrices (`Tests/Dctl/OpenDRTCore_Test.cpp`, `OpenDRTModules_Test.cpp`, `OpenDRTOverlay_Test.cpp`) |
| Core against the DCTL, PQ | arithmetic, display light | `kOpenDRTCpuPqTolerance` (`ParityTolerance::make(0., 2e-5)`) | worst measured 1.2e-5, where 1.0 is 10000 nits |
| Core against the DCTL, log-encoded inputs | arithmetic, display light | `kOpenDRTCpuLogInputTolerance` (`ParityTolerance::make(0., 1e-5)`) | codes near the top decode to hundreds or more, and the look's modules carry the input matrix's rounding; worst measured 5.3e-6 with the Standard look (`Tests/Dctl/NativeODTOpenDRTParity_Test.cpp`) |
| Core against the DCTL, Clamp off | arithmetic, display light | `kOpenDRTUnclampedTolerance` (`ParityTolerance::make(0., 1e-4)`) | negative achromatic inputs have no hue, so input rounding moves the hue windows; worst measured 5.6e-5 |
| Core against the DCTL, overlay under PQ | arithmetic, display light | `kOpenDRTOverlayPqTolerance` (`ParityTolerance::make(0., 1e-4)`) | the overlay blends towards white, where PQ decodes most steeply; worst measured 6.6e-5 |
| ODT OpenDRT (ODTOpenDRT), node against the DCTL | as the core | `openDrtCpuTolerance(settings)` | every look × display encoding, tonescale, creative white, input gamut × transfer, the Lp, grey boost and HDR purity sweeps, and the overlay (`Tests/Dctl/NativeODTOpenDRTParity_Test.cpp`) |
| ODT OpenDRT, render against the core | arithmetic | `ParityTolerance::arithmetic()` | `Tests/Native/NativeODTOpenDRT_Test.cpp` |
| ODT OpenDRT as the Viewer Process, Display Encoded, against the core | arithmetic | `ParityTolerance::arithmetic()` | red on a grid of pixels, each pulled through the process on its own (`Tests/Native/ODTOpenDRTViewerProcess_Test.cpp`) |
| `cameracolour` Slang module, display encodings against the CPU | transcendental | `ParityTolerance::transcendental()`; PQ `kPqGpuTolerance` (`ParityTolerance::make(0., 3e-5).flushing()`) | float PQ is ill-conditioned near the top (`Tests/Native/CameraColourGpu_Test.cpp`) |
| `opendrt` Slang module and the node's GPU path, against the CPU and the DCTL | transcendental, display light | `kOpenDRTGpuTolerance` (`ParityTolerance::make(0., 1e-5).flushing()`) | the device's pow, exp2, exp and log are a few ulp out; worst measured on lavapipe 5.2e-6 (`Tests/Native/OpenDRTGpu_Test.cpp`, `Tests/Native/NativeODTOpenDRTGpu_Test.cpp`) |
| GPU, PQ | transcendental, display light | `kOpenDRTGpuPqTolerance` (`ParityTolerance::make(0., 3e-5).flushing()`) | worst measured 1.1e-5 |
| GPU, log-encoded inputs | transcendental, display light | `kOpenDRTGpuLogInputTolerance` (`ParityTolerance::make(0., 1e-4).flushing()`) | codes near the top decode to tens of thousands; worst measured 5.2e-5 |
| GPU, overlay | transcendental, display light | `kOpenDRTGpuOverlayTolerance` (`ParityTolerance::make(0., 1e-3).flushing()`) | the line is a Gaussian of the distance in rows, so the curve's ulps scale with the frame height; worst measured 5.1e-4 on 36 rows; the node test uses a 200×100 format |

The display-light tolerances are relative to max(1, |reference|) and apply after both sides are
decoded by the display EOTF. The constants are in `Tests/Dctl/OpenDRTParity.h`, except
`kGamutTolerance` and `kCurveTolerance` (`Tests/Dctl/CameraColourParity.h`) and `kPqGpuTolerance`
(`Tests/Native/CameraColourGpu_Test.cpp`). References are computed live from the vendored DCTL;
no goldens are stored.

## Source

A port of `display-transforms/opendrt/OpenDRT.dctl` (OpenDRT v1.1.0) from open-display-transform
by Jed Smith, <https://github.com/jedypod/open-display-transform>, at
`d6e81ea69be2bea68ad93fc08bf4b711d1460395`, GPL-3.0. The vendored copies and their record are in
`Tests/Dctl/upstream/open-display-transform/` (`SOURCE.md`). The DCTL is the parity reference in
both of its modes: preset mode, its default, and the full control set that `#define INIT_PARAMS`
turns on (stickshift). The vendored `OpenDRT.nk` is used for the control audit only.

The Qt-free core is `Engine/Nodes/Color/OpenDRT.{h,cpp}`: `Settings` (one field per control),
the preset tables, `bake` (every per-frame constant) and `render`. The GPU path is
`Engine/Gpu/Kernels/opendrt.slang`, wrapped by `odtopendrt.slang`; it reads the baked constants and
never recomputes them. Input matrices and curves come from `CameraColour`
(`Engine/Nodes/Color/CameraColour.h`), except Arri LogC4, which uses OpenDRT's own
`oetf_arri_logc4`.

## Modules

In render order:

- **Input.** Input Gamut and Input Transfer Function decode the footage to linear and convert it
  to P3-D65.
- **Render space.** Render Space Strength, Weight R and Weight B desaturate from P3 before the
  RGB ratios are taken.
- **Brilliance.** Scales the intensity of purer stimuli per hue before the tonescale.
- **Tonescale.** Offset, Contrast Low, Contrast High, then the hyperbolic compression set by
  Display Peak Luminance, Display Grey Luminance, HDR Grey Boost, Contrast, Shoulder Clip and the
  Surround, and the final Toe.
- **Hue Shift.** Hue Contrast R, Hueshift RGB and Hueshift CMY, each behind its enable.
- **Purity.** Purity Compress High with the Purity Limit Low and High controls, Purity Softclip,
  Mid Purity, and HDR Purity as the peak rises.
- **Post Brilliance.** Scales the intensity of pure stimuli after purity compression.
- **Display.** Creative White with its limit, the display gamut (Rec.2020 is limited to P3), the
  Clamp, and the inverse EOTF.
- **Tonescale Overlay.** Draws the tonescale curve into the pixels, as upstream does; it is a
  knob, not a viewer tool.

## Presets

Look Preset, Tonescale Preset and Display Encoding Preset write their values into the controls
when picked, as one undo step; the controls alone define the render, so no state is hidden. A
project load never re-applies a preset, and picking the entry that is already selected does
nothing. Picking a look leaves the Tonescale Preset menu as it is. Current Look is a read-only
label: the look picked last, followed by " (edited)" once a control the look sets holds another
value. The defaults are the DCTL's default preset state, Standard and Rec.1886, with the input
set to Filmlight E-Gamut and Linear.

## Viewer Process use

On the Viewer node, New Viewer Process makes a group; place ODT OpenDRT between its
ViewerProcessInput and its Output, and set the Viewer's Process Output to Display Encoded. The
viewer then shows the node's display code values as they are, with no display transform of its
own. Set Display Encoding Preset to the monitor. The pixel picker keeps reading the image before
the Viewer Process.

## Deviations and edge cases

- **Every control is shown,** as stickshift does. The DCTL's preset mode shows 12 controls
  (`OpenDRT.dctl:13-21`, `:123-128`); its stickshift set is commented out (`:43-111`).
- **No USE LOOK PRESET entries.** Preset mode's Tonescale Preset and Creative White menus start
  with USE LOOK PRESET (`:125-126`); here the look writes the tonescale and both creative white
  knobs instead. The Tonescale Preset default is Medium Contrast, the Standard look's tonescale.
- **Creative White in preset mode.** Any entry other than USE LOOK PRESET takes `_cwp_lm`, and
  the entries are shifted by one against stickshift's (`:831-838`). Stickshift's own `_cwp`
  defaults to D65 (`:54`); preset mode's defaults to 0, which stickshift reads as D93 (`:126`). The
  stickshift reference resets `_cwp` to D65.
- **Preset mode forces Clamp on** (`:828`). The display encoding presets write Clamp on as well.
- **HDR display encodings** (Rec.2100 PQ, Rec.2100 HLG, Dolby PQ) also set Display Peak Luminance
  to 1000, and the SDR ones to 100, as the `.nk` presets do; the DCTL leaves the peak alone.
- **Enable Purity Compress High** is never read by the DCTL's transform. Off reproduces the
  `.nk`, where a Fill of 1.0 replaces the purity factor (`OpenDRT.nk:908-913`): only Mid Purity
  then changes purity, and the Purity Limit controls do nothing. It is checked against the DCTL
  with Purity Limit Low at 1e30, which gives the same factor.
- **Contrast High and Contrast Low enables default off,** as the Standard look; stickshift's
  defaults are on (`:47`, `:51`).
- **Input defaults** are Filmlight E-Gamut and Linear, as the `.nk`. The DCTL defaults to DaVinci
  Wide Gamut and DaVinci Intermediate (`:13-14`). The parity tests set the input explicitly.
- **XYZ input is D65-relative,** with no chromatic adaptation (`:963-964`); its tooltip says so.
- **Rec.2020 (P3 Limited)** clamps negative P3 values before converting (`:1177-1180`).
- **PQ's display scale is 0.01** (`:953`), and the overlay's curve is scaled by 10 under PQ
  (`:1167`).
- **Overlay coordinates.** Resolve's `p_Y` runs top-down, so the port flips y. The resolution is
  the output format in pixels at render scale 1, measured from the format's origin. At other
  render scales the positions and the line width `crv_w0` (`:1201`) are scaled, so a proxy render
  draws the same curve. Pixels outside the format use the same formula. The GPU path adds the
  tile offset to the pixel position.
- **The Medium and High Contrast tonescale presets** each start a new `if` chain (`:790`, `:793`).
  The entries are exclusive, so the chains select the same values as one chain would.
- **The Creative White Range tooltip** has no control upstream and is dropped.
- **RGB only.** Alpha, and 1- and 2-channel images, pass through. NaN and infinity are not
  sanitised; the DCTL's `sdivf` guards (`:328`) are kept. Mid Purity keeps its zero guards.
- **Ranges are display ranges only.** A value typed outside a slider's range renders as the DCTL's
  formulas give it.
- **GPU.** The kernel uses its own polynomial atan, because lavapipe's `atan2` is off by up to
  8e-4 on pure primaries.

## Params to knobs

Every `DEFINE_UI_PARAMS` line of `OpenDRT.dctl`, active and commented. Ranges are min–max, step.

### Active (preset mode)

| Upstream | Param "label" | Upstream default | Range | Knob | Node default | Notes |
|---|---|---|---|---|---|---|
| `:13` | `in_gamut` "Input Gamut" | 14 (DaVinci Wide Gamut) | 15 entries | `inputGamut` "Input Gamut" | Filmlight E-Gamut | default as the `.nk` (user) |
| `:14` | `in_oetf` "Input Transfer Function" | 1 (Davinci Intermediate) | 10 entries | `inputTransferFunction` "Input Transfer Function" | Linear | default as the `.nk` (user) |
| `:17` | `tn_Lp` "Display Peak Luminance" | 100 | 100–1000, 1 | `displayPeakLuminance` "Display Peak Luminance" | 100 | |
| `:18` | `tn_gb` "HDR Grey Boost" | 0.13 | 0–1, 0.001 | `HDRGreyBoost` "HDR Grey Boost" | 0.13 | acronym kept upper-case |
| `:19` | `pt_hdr` "HDR Purity" | 0.5 | 0–1, 0.01 | `HDRPurity` "HDR Purity" | 0.5 | |
| `:20` | `tn_Lg` "Display Grey Luminance" | 10 | 3–25, 0.1 | `displayGreyLuminance` "Display Grey Luminance" | 10 | |
| `:21` | `crv_enable` "Tonescale Overlay" | off | check box | `tonescaleOverlay` "Tonescale Overlay" | off | |
| `:123` | `look_preset` "Look Preset" | 0 (Standard) | 7 entries | `lookPreset` "Look Preset" | Standard | the 8-entry menu of `:122`, with Base |
| `:125` | `tonescale_preset` "Tonescale Preset" | 0 (USE LOOK PRESET) | 14 entries | `tonescalePreset` "Tonescale Preset" | Medium Contrast | no USE LOOK PRESET entry |
| `:126` | `_cwp` "Creative White" | 0 (USE LOOK PRESET) | 7 entries | `creativeWhite` "Creative White" | D65 | the 6-entry menu of `:54` |
| `:127` | `_cwp_lm` "Creative White Limit" | 0.25 | 0–1, 0 | `creativeWhiteLimit` "Creative White Limit" | 0.25 | slider step 0.01, as `:55` |
| `:128` | `display_encoding_preset` "Display Encoding Preset" | 0 (Rec.1886) | 9 entries | `displayEncodingPreset` "Display Encoding Preset" | Rec.1886 - 2.4 Power / Rec.709 | |

### Commented (stickshift)

| Upstream | Param "label" | Upstream default | Range | Knob | Node default | Notes |
|---|---|---|---|---|---|---|
| `:43` | `_tn_con` "Contrast" | 1.66 | 1–2, 0.01 | `contrast` "Contrast" | 1.66 | Tonescale tab |
| `:44` | `_tn_sh` "Shoulder Clip" | 0.5 | 0–1, 0.01 | `shoulderClip` "Shoulder Clip" | 0.5 | |
| `:45` | `_tn_toe` "Toe" | 0.003 | 0–0.1, 0.001 | `toe` "Toe" | 0.003 | |
| `:46` | `_tn_off` "Offset" | 0.005 | 0–0.02, 0.0002 | `offset` "Offset" | 0.005 | |
| `:47` | `_tn_hcon_enable` "Enable Contrast High" | on | check box | `enableContrastHigh` "Enable Contrast High" | off | the Standard look's value |
| `:48` | `_tn_hcon` "Contrast High" | 0 | −1–1, 0.02 | `contrastHigh` "Contrast High" | 0 | |
| `:49` | `_tn_hcon_pv` "Contrast High Pivot" | 1 | 0–4, 0.04 | `contrastHighPivot` "Contrast High Pivot" | 1 | |
| `:50` | `_tn_hcon_st` "Contrast High Strength" | 4 | 0–4, 0.04 | `contrastHighStrength` "Contrast High Strength" | 4 | |
| `:51` | `_tn_lcon_enable` "Enable Contrast Low" | on | check box | `enableContrastLow` "Enable Contrast Low" | off | the Standard look's value |
| `:52` | `_tn_lcon` "Contrast Low" | 0 | 0–3, 0.03 | `contrastLow` "Contrast Low" | 0 | |
| `:53` | `_tn_lcon_w` "Contrast Low Width" | 0.5 | 0–2, 0.02 | `contrastLowWidth` "Contrast Low Width" | 0.5 | |
| `:54` | `_cwp` "Creative White" | 2 (D65) | 6 entries | `creativeWhite` "Creative White" | D65 | |
| `:55` | `_cwp_lm` "Creative White Limit" | 0.25 | 0–1, 0.01 | `creativeWhiteLimit` "Creative White Limit" | 0.25 | |
| `:56` | `_rs_sa` "Render Space Strength" | 0.35 | 0–0.6, 0.006 | `renderSpaceStrength` "Render Space Strength" | 0.35 | Purity tab |
| `:57` | `_rs_rw` "Render Space Weight R" | 0.25 | 0–0.8, 0.008 | `renderSpaceWeightR` "Render Space Weight R" | 0.25 | |
| `:58` | `_rs_bw` "Render Space Weight B" | 0.55 | 0–0.8, 0.008 | `renderSpaceWeightB` "Render Space Weight B" | 0.55 | |
| `:59` | `_pt_enable` "Enable Purity Compress High" | on | check box | `enablePurityCompressHigh` "Enable Purity Compress High" | on | unread by the DCTL; off as the `.nk` (user) |
| `:60` | `_pt_lml` "Purity Limit Low" | 0.25 | 0–1, 0.01 | `purityLimitLow` "Purity Limit Low" | 0.25 | |
| `:61` | `_pt_lml_r` "Purity Limit Low R" | 0.5 | 0–1, 0.01 | `purityLimitLowR` "Purity Limit Low R" | 0.5 | |
| `:62` | `_pt_lml_g` "Purity Limit Low G" | 0 | 0–1, 0.01 | `purityLimitLowG` "Purity Limit Low G" | 0 | |
| `:63` | `_pt_lml_b` "Purity Limit Low B" | 0.1 | 0–1, 0.01 | `purityLimitLowB` "Purity Limit Low B" | 0.1 | |
| `:64` | `_pt_lmh` "Purity Limit High" | 0.25 | 0–1, 0.01 | `purityLimitHigh` "Purity Limit High" | 0.25 | |
| `:65` | `_pt_lmh_r` "Purity Limit High R" | 0.5 | 0–1, 0.01 | `purityLimitHighR` "Purity Limit High R" | 0.5 | |
| `:66` | `_pt_lmh_b` "Purity Limit High B" | 0 | 0–1, 0.01 | `purityLimitHighB` "Purity Limit High B" | 0 | |
| `:67` | `_ptl_enable` "Enable Purity Softclip" | on | check box | `enablePuritySoftclip` "Enable Purity Softclip" | on | |
| `:68` | `_ptl_c` "Purity Softclip C" | 0.06 | 0–0.25, 0.0025 | `puritySoftclipC` "Purity Softclip C" | 0.06 | |
| `:69` | `_ptl_m` "Purity Softclip M" | 0.08 | 0–0.25, 0.0025 | `puritySoftclipM` "Purity Softclip M" | 0.08 | |
| `:70` | `_ptl_y` "Purity Softclip Y" | 0.06 | 0–0.25, 0.0025 | `puritySoftclipY` "Purity Softclip Y" | 0.06 | |
| `:71` | `_ptm_enable` "Enable Mid Purity" | on | check box | `enableMidPurity` "Enable Mid Purity" | on | |
| `:72` | `_ptm_low` "Mid Purity Low" | 0.4 | 0–2, 0.02 | `midPurityLow` "Mid Purity Low" | 0.4 | |
| `:73` | `_ptm_low_rng` "Mid Purity Low Range" | 0.25 | 0–1, 0.01 | `midPurityLowRange` "Mid Purity Low Range" | 0.25 | |
| `:74` | `_ptm_low_st` "Mid Purity Low Strength" | 0.5 | 0.1–1, 0.01 | `midPurityLowStrength` "Mid Purity Low Strength" | 0.5 | |
| `:75` | `_ptm_high` "Mid Purity High" | −0.8 | −0.9–0, 0.01 | `midPurityHigh` "Mid Purity High" | −0.8 | |
| `:76` | `_ptm_high_rng` "Mid Purity High Range" | 0.35 | 0–1, 0.01 | `midPurityHighRange` "Mid Purity High Range" | 0.35 | |
| `:77` | `_ptm_high_st` "Mid Purity High Strength" | 0.4 | 0.1–1, 0.01 | `midPurityHighStrength` "Mid Purity High Strength" | 0.4 | |
| `:78` | `_brl_enable` "Enable Brilliance" | on | check box | `enableBrilliance` "Enable Brilliance" | on | Brilliance tab |
| `:79` | `_brl` "Brilliance" | 0 | −6–2, 0.08 | `brilliance` "Brilliance" | 0 | |
| `:80` | `_brl_r` "Brilliance R" | −2.5 | −6–2, 0.08 | `brillianceR` "Brilliance R" | −2.5 | |
| `:81` | `_brl_g` "Brilliance G" | −1.5 | −6–2, 0.08 | `brillianceG` "Brilliance G" | −1.5 | |
| `:82` | `_brl_b` "Brilliance B" | −1.5 | −6–2, 0.08 | `brillianceB` "Brilliance B" | −1.5 | |
| `:83` | `_brl_rng` "Brilliance Range" | 0.5 | 0–1, 0.01 | `brillianceRange` "Brilliance Range" | 0.5 | |
| `:84` | `_brl_st` "Brilliance Strength" | 0.35 | 0–1, 0.01 | `brillianceStrength` "Brilliance Strength" | 0.35 | |
| `:85` | `_brlp_enable` "Enable Post Brilliance" | on | check box | `enablePostBrilliance` "Enable Post Brilliance" | on | |
| `:86` | `_brlp` "Brilliance Post" | −0.5 | −1–0, 0.01 | `brilliancePost` "Brilliance Post" | −0.5 | |
| `:87` | `_brlp_r` "Post Brilliance R" | −1.25 | −3–0, 0.03 | `postBrillianceR` "Post Brilliance R" | −1.25 | |
| `:88` | `_brlp_g` "Post Brilliance G" | −1.25 | −3–0, 0.03 | `postBrillianceG` "Post Brilliance G" | −1.25 | |
| `:89` | `_brlp_b` "Post Brilliance B" | −0.25 | −3–0, 0.03 | `postBrillianceB` "Post Brilliance B" | −0.25 | |
| `:90` | `_hc_enable` "Enable Hue Contrast" | on | check box | `enableHueContrast` "Enable Hue Contrast" | on | Hue Shift tab |
| `:91` | `_hc_r` "Hue Contrast R" | 1 | 0–2, 0.02 | `hueContrastR` "Hue Contrast R" | 1 | |
| `:92` | `_hc_r_rng` "Hue Contrast R Range" | 0.3 | 0–1, 0.01 | `hueContrastRRange` "Hue Contrast R Range" | 0.3 | |
| `:93` | `_hs_rgb_enable` "Enable Hueshift RGB" | on | check box | `enableHueshiftRGB` "Enable Hueshift RGB" | on | acronym kept upper-case |
| `:94` | `_hs_r` "Hueshift R" | 0.6 | 0–1, 0.01 | `hueshiftR` "Hueshift R" | 0.6 | |
| `:95` | `_hs_r_rng` "Hueshift R Range" | 0.6 | 0–2, 0.02 | `hueshiftRRange` "Hueshift R Range" | 0.6 | |
| `:96` | `_hs_g` "Hueshift G" | 0.35 | 0–1, 0.01 | `hueshiftG` "Hueshift G" | 0.35 | |
| `:97` | `_hs_g_rng` "Hueshift G Range" | 1 | 0–2, 0.02 | `hueshiftGRange` "Hueshift G Range" | 1 | |
| `:98` | `_hs_b` "Hueshift B" | 0.66 | 0–1, 0.01 | `hueshiftB` "Hueshift B" | 0.66 | |
| `:99` | `_hs_b_rng` "Hueshift B Range" | 1 | 0–4, 0.02 | `hueshiftBRange` "Hueshift B Range" | 1 | |
| `:100` | `_hs_cmy_enable` "Enable Hueshift CMY" | on | check box | `enableHueshiftCMY` "Enable Hueshift CMY" | on | acronym kept upper-case |
| `:101` | `_hs_c` "Hueshift C" | 0.25 | 0–1, 0.01 | `hueshiftC` "Hueshift C" | 0.25 | |
| `:102` | `_hs_c_rng` "Hueshift C Range" | 1 | 0–1, 0.01 | `hueshiftCRange` "Hueshift C Range" | 1 | |
| `:103` | `_hs_m` "Hueshift M" | 0 | 0–1, 0.01 | `hueshiftM` "Hueshift M" | 0 | |
| `:104` | `_hs_m_rng` "Hueshift M Range" | 1 | 0–1, 0.01 | `hueshiftMRange` "Hueshift M Range" | 1 | |
| `:105` | `_hs_y` "Hueshift Y" | 0 | 0–1, 0.01 | `hueshiftY` "Hueshift Y" | 0 | |
| `:106` | `_hs_y_rng` "Hueshift Y Range" | 1 | 0–1, 0.01 | `hueshiftYRange` "Hueshift Y Range" | 1 | |
| `:108` | `_clamp` "Clamp" | on | check box | `clamp` "Clamp" | on | main page, Display |
| `:109` | `_tn_su` "Surround" | 1 (Dim) | 3 entries | `surround` "Surround" | Dim | Tonescale tab |
| `:110` | `_display_gamut` "Display Gamut" | 0 (Rec.709) | 6 entries | `displayGamut` "Display Gamut" | Rec.709 | main page, Display |
| `:111` | `_eotf` "Display EOTF" | 2 (2.4 Power Rec.1886) | 6 entries | `displayEOTF` "Display EOTF" | 2.4 Power Rec.1886 | acronym kept upper-case |
| `:122` | `look_preset` "Look Preset" | 0 (Standard) | 8 entries | `lookPreset` "Look Preset" | Standard | the menu the node uses |

### Menu entries

Every combo entry of every `DEFINE_UI_PARAMS` above. The option id is the DCTL's enumerator.

`:13` `in_gamut` → `inputGamut`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `i_xyz` | XYZ | XYZ (`i_xyz`) |
| `i_ap0` | ACES 2065-1 | ACES 2065-1 (`i_ap0`) |
| `i_ap1` | ACEScg | ACEScg (`i_ap1`) |
| `i_p3d65` | P3D65 | P3D65 (`i_p3d65`) |
| `i_rec2020` | Rec.2020 | Rec.2020 (`i_rec2020`) |
| `i_rec709` | Rec.709 | Rec.709 (`i_rec709`) |
| `i_awg3` | Arri Wide Gamut 3 | Arri Wide Gamut 3 (`i_awg3`) |
| `i_awg4` | Arri Wide Gamut 4 | Arri Wide Gamut 4 (`i_awg4`) |
| `i_rwg` | Red Wide Gamut RGB | Red Wide Gamut RGB (`i_rwg`) |
| `i_sgamut3` | Sony SGamut3 | Sony SGamut3 (`i_sgamut3`) |
| `i_sgamut3cine` | Sony SGamut3Cine | Sony SGamut3Cine (`i_sgamut3cine`) |
| `i_vgamut` | Panasonic V-Gamut | Panasonic V-Gamut (`i_vgamut`) |
| `i_egamut` | Filmlight E-Gamut | Filmlight E-Gamut (`i_egamut`), the default |
| `i_egamut2` | Filmlight E-Gamut2 | Filmlight E-Gamut2 (`i_egamut2`) |
| `i_davinciwg` | DaVinci Wide Gamut | DaVinci Wide Gamut (`i_davinciwg`) |

`:14` `in_oetf` → `inputTransferFunction`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `ioetf_linear` | Linear | Linear (`ioetf_linear`), the default |
| `ioetf_davinci_intermediate` | Davinci Intermediate | Davinci Intermediate (`ioetf_davinci_intermediate`) |
| `ioetf_filmlight_tlog` | Filmlight T-Log | Filmlight T-Log (`ioetf_filmlight_tlog`) |
| `ioetf_acescct` | ACEScct | ACEScct (`ioetf_acescct`) |
| `ioetf_arri_logc3` | Arri LogC3 | Arri LogC3 (`ioetf_arri_logc3`) |
| `ioetf_arri_logc4` | Arri LogC4 | Arri LogC4 (`ioetf_arri_logc4`) |
| `ioetf_redlog3g10` | RedLog3G10 | RedLog3G10 (`ioetf_redlog3g10`) |
| `ioetf_panasonic_vlog` | Panasonic V-Log | Panasonic V-Log (`ioetf_panasonic_vlog`) |
| `ioetf_sony_slog3` | Sony S-Log3 | Sony S-Log3 (`ioetf_sony_slog3`) |
| `ioetf_fuji_flog` | Fuji F-Log2 | Fuji F-Log2 (`ioetf_fuji_flog`) |

`:54` `_cwp` (stickshift) → `creativeWhite`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `_cwp0` | D93 | D93 (`_cwp0`) |
| `_cwp1` | D75 | D75 (`_cwp1`) |
| `_cwp2` | D65 | D65 (`_cwp2`), the default |
| `_cwp3` | D60 | D60 (`_cwp3`) |
| `_cwp4` | D55 | D55 (`_cwp4`) |
| `_cwp5` | D50 | D50 (`_cwp5`) |

`:109` `_tn_su` → `surround`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `_Dark` | Dark | Dark (`_Dark`) |
| `_Dim` | Dim | Dim (`_Dim`), the default |
| `_Bright` | Bright | Bright (`_Bright`) |

`:110` `_display_gamut` → `displayGamut`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `Rec709` | Rec.709 | Rec.709 (`Rec709`), the default |
| `P3D65` | P3-D65 | P3-D65 (`P3D65`) |
| `Rec2020` | Rec.2020 (P3 Limited) | Rec.2020 (P3 Limited) (`Rec2020`) |
| `P3D60` | P3-D60 | P3-D60 (`P3D60`) |
| `P3DCI` | P3-DCI | P3-DCI (`P3DCI`) |
| `XYZ` | XYZ | XYZ (`XYZ`) |

`:111` `_eotf` → `displayEOTF`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `eotf0` | Linear | Linear (`eotf0`) |
| `eotf1` | 2.2 Power sRGB Display | 2.2 Power sRGB Display (`eotf1`) |
| `eotf2` | 2.4 Power Rec.1886 | 2.4 Power Rec.1886 (`eotf2`), the default |
| `eotf3` | 2.6 Power DCI | 2.6 Power DCI (`eotf3`) |
| `eotf4` | ST 2084 PQ | ST 2084 PQ (`eotf4`) |
| `eotf5` | HLG | HLG (`eotf5`) |

`:122` `look_preset` (commented, with Base) → `lookPreset`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `look0` | Standard | Standard (`look0`), the default |
| `look1` | Arriba | Arriba (`look1`) |
| `look2` | Sylvan | Sylvan (`look2`) |
| `look3` | Colorful | Colorful (`look3`) |
| `look4` | Aery | Aery (`look4`) |
| `look5` | Dystopic | Dystopic (`look5`) |
| `look6` | Umbra | Umbra (`look6`) |
| `look7` | Base | Base (`look7`) |

`:123` `look_preset` (active) → `lookPreset`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `look0` | Standard | Standard (`look0`), the default |
| `look1` | Arriba | Arriba (`look1`) |
| `look2` | Sylvan | Sylvan (`look2`) |
| `look3` | Colorful | Colorful (`look3`) |
| `look4` | Aery | Aery (`look4`) |
| `look5` | Dystopic | Dystopic (`look5`) |
| `look6` | Umbra | Umbra (`look6`) |

`:125` `tonescale_preset` → `tonescalePreset`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `tsprst0` | USE LOOK PRESET | none: the look writes the tonescale controls |
| `tsprst1` | Low Contrast | Low Contrast (`tsprst1`) |
| `tsprst2` | Medium Contrast | Medium Contrast (`tsprst2`), the default |
| `tsprst3` | High Contrast | High Contrast (`tsprst3`) |
| `tsprst4` | Arriba Tonescale | Arriba Tonescale (`tsprst4`) |
| `tsprst5` | Sylvan Tonescale | Sylvan Tonescale (`tsprst5`) |
| `tsprst6` | Colorful Tonescale | Colorful Tonescale (`tsprst6`) |
| `tsprst7` | Aery Tonescale | Aery Tonescale (`tsprst7`) |
| `tsprst8` | Dystopic Tonescale | Dystopic Tonescale (`tsprst8`) |
| `tsprst9` | Umbra Tonescale | Umbra Tonescale (`tsprst9`) |
| `tsprst10` | ACES-1.x | ACES-1.x (`tsprst10`) |
| `tsprst11` | ACES-2.0 | ACES-2.0 (`tsprst11`) |
| `tsprst12` | Marvelous Tonescape | Marvelous Tonescape (`tsprst12`) |
| `tsprst13` | DaGrinchi ToneGroan | DaGrinchi ToneGroan (`tsprst13`) |

`:126` `_cwp` (preset mode) → `creativeWhite`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `_cwp0` | USE LOOK PRESET | none: the look writes Creative White and its limit |
| `_cwp1` | D93 | D93 (`_cwp0`) |
| `_cwp2` | D75 | D75 (`_cwp1`) |
| `_cwp3` | D65 | D65 (`_cwp2`) |
| `_cwp4` | D60 | D60 (`_cwp3`) |
| `_cwp5` | D55 | D55 (`_cwp4`) |
| `_cwp6` | D50 | D50 (`_cwp5`) |

`:128` `display_encoding_preset` → `displayEncodingPreset`:

| Entry | Upstream label | Option (id) |
|---|---|---|
| `rec1886` | Rec.1886 - 2.4 Power / Rec.709 | Rec.1886 - 2.4 Power / Rec.709 (`rec1886`), the default |
| `srgb` | sRGB Display - 2.2 Power / Rec.709 | sRGB Display - 2.2 Power / Rec.709 (`srgb`) |
| `displayp3` | Display P3 - 2.2 Power / P3-D65 | Display P3 - 2.2 Power / P3-D65 (`displayp3`) |
| `p3d60` | DCI - 2.6 Power / P3-D60 | DCI - 2.6 Power / P3-D60 (`p3d60`) |
| `p3dci` | DCI - 2.6 Power / P3-DCI | DCI - 2.6 Power / P3-DCI (`p3dci`) |
| `xyz` | DCI - 2.6 Power / XYZ | DCI - 2.6 Power / XYZ (`xyz`) |
| `rec2100pq` | Rec.2100 - PQ / Rec.2020 (P3 Limited) | Rec.2100 - PQ / Rec.2020 (P3 Limited) (`rec2100pq`) |
| `rec2100hlg` | Rec.2100 - HLG / Rec.2020 (P3 Limited) | Rec.2100 - HLG / Rec.2020 (P3 Limited) (`rec2100hlg`) |
| `dolbypq` | Dolby - PQ / P3-D65 | Dolby - PQ / P3-D65 (`dolbypq`) |

### Presets

What each preset writes. The values are transcribed into `Engine/Nodes/Color/OpenDRT.cpp` and
checked bit for bit against preset mode by `Tests/Dctl/OpenDRTPresets_Test.cpp`.

| Preset | Upstream | Option (id) | Writes |
|---|---|---|---|
| Look Standard | `OpenDRT.dctl:758-760`, `.nk` Look Presets/Standard | `look0` | every Tonescale, Purity, Brilliance and Hue Shift control, Creative White D65 and its limit |
| Look Arriba | `:761-763`, `.nk` | `look1` | as Standard; Creative White D65 |
| Look Sylvan | `:764-766`, `.nk` | `look2` | as Standard; Creative White D65 |
| Look Colorful | `:767-769`, `.nk` | `look3` | as Standard; Creative White D65 |
| Look Aery | `:770-772`, `.nk` | `look4` | as Standard; Creative White D75 |
| Look Dystopic | `:773-775`, `.nk` | `look5` | as Standard; Creative White D60 |
| Look Umbra | `:776-778`, `.nk` | `look6` | as Standard; Creative White D50 |
| Look Base | `:779-781`, `.nk` | `look7` | as Standard; Creative White D65; not in the active DCTL menu |
| Tonescale Low Contrast | `:787-789`, `.nk` Tonescale Presets | `tsprst1` | Contrast 1.4, Shoulder Clip 0.5, Toe 0.003, Offset 0.005; Contrast High off, 0, 1, 4; Contrast Low off, 0, 0.5 |
| Tonescale Medium Contrast | `:790-792` | `tsprst2` | 1.66, 0.5, 0.003, 0.005; off, 0, 1, 4; off, 0, 0.5 |
| Tonescale High Contrast | `:793-795` | `tsprst3` | 1.4, 0.5, 0.003, 0.005; off, 0, 1, 4; on, 1, 0.5 |
| Tonescale Arriba Tonescale | `:796-798` | `tsprst4` | 1.05, 0.5, 0.1, 0.01; off, 0, 1, 4; on, 1.5, 0.2 |
| Tonescale Sylvan Tonescale | `:799-801` | `tsprst5` | 1.6, 0.5, 0.01, 0.01; off, 0, 1, 4; on, 0.25, 0.75 |
| Tonescale Colorful Tonescale | `:802-804` | `tsprst6` | 1.5, 0.5, 0.003, 0.003; off, 0, 1, 4; on, 0.4, 0.5 |
| Tonescale Aery Tonescale | `:805-807` | `tsprst7` | 1.15, 0.5, 0.04, 0.006; off, 0, 0, 0.5; on, 0.5, 2 |
| Tonescale Dystopic Tonescale | `:808-810` | `tsprst8` | 1.6, 0.5, 0.01, 0.008; on, 0.25, 0, 1; on, 1, 0.75 |
| Tonescale Umbra Tonescale | `:811-813` | `tsprst9` | 1.8, 0.5, 0.001, 0.015; off, 0, 1, 4; on, 1, 1 |
| Tonescale ACES-1.x | `:814-816` | `tsprst10` | 1, 0.35, 0.02, 0; on, 0.55, 0, 2; on, 1.13, 1 |
| Tonescale ACES-2.0 | `:817-819` | `tsprst11` | 1.15, 0.5, 0.04, 0; off, 1, 1, 1; off, 1, 0.6 |
| Tonescale Marvelous Tonescape | `:820-822` | `tsprst12` | 1.5, 0.5, 0.003, 0.01; on, 0.25, 0, 4; on, 1, 1 |
| Tonescale DaGrinchi ToneGroan | `:823-825` | `tsprst13` | 1.2, 0.5, 0.02, 0; off, 0, 1, 1; off, 0, 0.6 |
| Display Rec.1886 | `:858-862`, `.nk` Presets | `rec1886` | Surround Dim, Display Gamut Rec.709, EOTF 2.4 Power, Peak 100, Clamp on |
| Display sRGB Display | `:863-867` | `srgb` | Bright, Rec.709, 2.2 Power, 100, on |
| Display Display P3 | `:868-872` | `displayp3` | Bright, P3-D65, 2.2 Power, 100, on |
| Display DCI P3-D60 | `:873-877` | `p3d60` | Dark, P3-D60, 2.6 Power, 100, on |
| Display DCI P3-DCI | `:878-882` | `p3dci` | Dark, P3-DCI, 2.6 Power, 100, on |
| Display DCI XYZ | `:883-887` | `xyz` | Dark, XYZ, 2.6 Power, 100, on |
| Display Rec.2100 PQ | `:888-892` | `rec2100pq` | Dark, Rec.2020 (P3 Limited), ST 2084 PQ, 1000, on |
| Display Rec.2100 HLG | `:893-897` | `rec2100hlg` | Dark, Rec.2020 (P3 Limited), HLG, 1000, on |
| Display Dolby PQ | `:898-902` | `dolbypq` | Dark, P3-D65, ST 2084 PQ, 1000, on |

The tonescale columns are Contrast, Shoulder Clip, Toe, Offset; Enable Contrast High, Contrast
High, Pivot, Strength; Enable Contrast Low, Contrast Low, Width. The look values are the DCTL's
and match the `.nk` presets entry for entry.

### `OpenDRT.nk` user knobs

The top-level group's `addUserKnob` lines (`OpenDRT.nk:6-128`). Items that exist only in the
`.nk` carry a disposition.

| `.nk` line | Knob | Disposition |
|---|---|---|
| `:6` | `OpenDRT` tab | the node's main page |
| `:7` | `about_label` | Out: layout; the version is in the node description |
| `:8` | `in_gamut` "in gamut" | `inputGamut`. The `.nk` menu has 12 entries, without XYZ, Sony SGamut3Cine and Panasonic V-Gamut; the node has the DCTL's 15. Default Filmlight E-Gamut, as the `.nk` (user) |
| `:9`, `:22`, `:31` | `spacer01`, `spacer02`, `spacer04` | Out: layout |
| `:10` | `look_presets` | `lookPreset`, applied on pick (user); its 8 entries include Base |
| `:11` | `look_preset_knobs` | Out: the list of knobs the authoring helpers store |
| `:13` | `look_name` | `currentLook` "Current Look", read-only, with " (edited)" (user) |
| `:15` | `add_preset` "Add Preset" | Out: authoring helper; node presets cover it (`Gui/NodeSettingsPanel.cpp`) |
| `:16` | `remove_preset` "Remove Preset" | Out: authoring helper; node presets cover it |
| `:17`, `:21` | `dctl_grp` "DCTL Helpers", `endGroup_1` | Out: holds the Show DCTL helpers |
| `:19` | `show_dctl` "Show DCTL (Preset)" | Out (user) |
| `:20` | `show_dctl_params` "Show DCTL (Params and tooltips)" | Out (user) |
| `:23`, `:121` | `grp_outer`, `endGroup` | the tab bar holding the four tabs |
| `:24` | `grp_tone` "Tonescale" | `tonescale` tab |
| `:25` | `tn_presets` | `tonescalePreset`, applied on pick; 13 entries |
| `:26` | `tn_preset_knobs` | Out: the list of knobs the authoring helpers store |
| `:28` | `tn_add_preset` "Add Preset" | Out: authoring helper; node presets cover it |
| `:29` | `tn_remove_preset` "Remove Preset" | Out: authoring helper; node presets cover it |
| `:30` | `tn_show_dctl` "Show DCTL" | Out (user) |
| `:32` | `lbl_ts` "Tonescale Parameters" | Out: layout |
| `:33` | `tn_Lp` "Display Peak Luminance" | `displayPeakLuminance` |
| `:34` | `tn_gb` "HDR Grey Boost" | `HDRGreyBoost` |
| `:35` | `pt_hdr` "HDR Purity" | `HDRPurity` |
| `:36` | `tn_Lg` "Display Grey Luminance" | `displayGreyLuminance` |
| `:37` | `tn_con` "Contrast" | `contrast` |
| `:38` | `tn_sh` "Shoulder Clip" | `shoulderClip` |
| `:39` | `tn_toe` "Toe" | `toe` |
| `:40` | `tn_off` "Offset" | `offset` |
| `:41`, `:49`, `:67`, `:73`, `:91`, `:98`, `:112` | unnamed dividers | Out: layout |
| `:42` | `tn_hcon_enable` "Enable Contrast High" | `enableContrastHigh`, default off |
| `:43` | `tn_hcon` "Contrast High" | `contrastHigh` |
| `:44` | `tn_hcon_pv` "Contrast High Pivot" | `contrastHighPivot` |
| `:45` | `tn_hcon_st` "Contrast High Strength" | `contrastHighStrength` |
| `:46` | `tn_lcon_enable` "Enable Contrast Low" | `enableContrastLow`, default off |
| `:47` | `tn_lcon` "Contrast Low" | `contrastLow` |
| `:48` | `tn_lcon_w` "Contrast Low Width" | `contrastLowWidth` |
| `:50` | `cwp` "Creative White" | `creativeWhite` |
| `:51` | `cwp_lm` "Creative White Limit" | `creativeWhiteLimit` |
| `:52` | `tn_su` "Surround" | `surround` |
| `:53` | `grp_purity` "Purity" | `purity` tab |
| `:54` | `lbl_rs` "Render Space" | Out: layout |
| `:55` | `rs_sa` "Render Space Strength" | `renderSpaceStrength` |
| `:56` | `rs_rw` "Render Space Weight R" | `renderSpaceWeightR` |
| `:57` | `rs_bw` "Render Space Weight B" | `renderSpaceWeightB` |
| `:58` | `pt_enable` "Enable Purity Compress High" | `enablePurityCompressHigh`; off swaps in the Fill of 1.0 (`:908-913`), as the `.nk` (user) |
| `:60` | `pt_lml` "Purity Limit Low" | `purityLimitLow` |
| `:61` | `pt_lml_r` "Purity Limit Low R" | `purityLimitLowR` |
| `:62` | `pt_lml_g` "Purity Limit Low G" | `purityLimitLowG` |
| `:63` | `pt_lml_b` "Purity Limit Low B" | `purityLimitLowB` |
| `:64` | `pt_lmh` "Purity Limit High" | `purityLimitHigh` |
| `:65` | `pt_lmh_r` "Purity Limit High R" | `purityLimitHighR` |
| `:66` | `pt_lmh_b` "Purity Limit High B" | `purityLimitHighB` |
| `:68` | `ptl_enable` "Enable Purity Softclip" | `enablePuritySoftclip` |
| `:70` | `ptl_c` "Purity Softclip C" | `puritySoftclipC` |
| `:71` | `ptl_m` "Purity Softclip M" | `puritySoftclipM` |
| `:72` | `ptl_y` "Purity Softclip Y" | `puritySoftclipY` |
| `:74` | `ptm_enable` "Enable Mid Purity" | `enableMidPurity` |
| `:76` | `ptm_low` "Mid Purity Low" | `midPurityLow` |
| `:77` | `ptm_low_rng` "Mid Purity Low Range" | `midPurityLowRange` |
| `:78` | `ptm_low_st` "Mid Purity Low Strength" | `midPurityLowStrength` |
| `:79` | `ptm_high` "Mid Purity High" | `midPurityHigh` |
| `:80` | `ptm_high_rng` "Mid Purity High Range" | `midPurityHighRange` |
| `:81` | `ptm_high_st` "Mid Purity High Strength" | `midPurityHighStrength` |
| `:82` | `grp_br` "Brilliance" | `brillianceTab` tab |
| `:83` | `brl_enable` "Enable Brilliance" | `enableBrilliance` |
| `:85` | `brl` "Brilliance" | `brilliance` |
| `:86` | `brl_r` "Brilliance R" | `brillianceR` |
| `:87` | `brl_g` "Brilliance G" | `brillianceG` |
| `:88` | `brl_b` "Brilliance B" | `brillianceB` |
| `:89` | `brl_rng` "Brilliance Range" | `brillianceRange` |
| `:90` | `brl_st` "Brilliance Strength" | `brillianceStrength` |
| `:92` | `brlp_enable` "Enable Post Brilliance" | `enablePostBrilliance` |
| `:94` | `brlp` "Brilliance Post" | `brilliancePost` |
| `:95` | `brlp_r` "Post Brilliance R" | `postBrillianceR` |
| `:96` | `brlp_g` "Post Brilliance G" | `postBrillianceG` |
| `:97` | `brlp_b` "Post Brilliance B" | `postBrillianceB` |
| `:99` | `grp_hueshift` "Hue Shift" | `hueShift` tab |
| `:100` | `hc_enable` "Enable Hue Contrast" | `enableHueContrast` |
| `:102` | `hc_r` "Hue Contrast R" | `hueContrastR` |
| `:103` | `hc_r_rng` "Hue Contrast R Range" | `hueContrastRRange` |
| `:104` | `hs_rgb_enable` "Enable Hueshift RGB" | `enableHueshiftRGB` |
| `:106` | `hs_r` "Hueshift R" | `hueshiftR` |
| `:107` | `hs_r_rng` "Hueshift R Range" | `hueshiftRRange` |
| `:108` | `hs_g` "Hueshift G" | `hueshiftG` |
| `:109` | `hs_g_rng` "Hueshift G Range" | `hueshiftGRange` |
| `:110` | `hs_b` "Hueshift B" | `hueshiftB` |
| `:111` | `hs_b_rng` "Hueshift B Range" | `hueshiftBRange` |
| `:113` | `hs_cmy_enable` "Enable Hueshift CMY" | `enableHueshiftCMY` |
| `:115` | `hs_c` "Hueshift C" | `hueshiftC` |
| `:116` | `hs_c_rng` "Hueshift C Range" | `hueshiftCRange` |
| `:117` | `hs_m` "Hueshift M" | `hueshiftM` |
| `:118` | `hs_m_rng` "Hueshift M Range" | `hueshiftMRange` |
| `:119` | `hs_y` "Hueshift Y" | `hueshiftY` |
| `:120` | `hs_y_rng` "Hueshift Y Range" | `hueshiftYRange` |
| `:122` | `display_encoding_label` "Display Encoding" | Out: layout; the node's Display separator |
| `:123` | `display_presets` | `displayEncodingPreset`, applied on pick; the node uses the DCTL's entry labels; the `.nk` names four of them differently: "DCDM - 2.6 Power / X'Y'Z'", "Rec.2100 - PQ Rec.2020 (P3 Limited)", "Rec.2100 - HLG Rec.2020 (P3 Limited)" and "Dolby - PQ 1000nits / P3-D65" |
| `:124` | `display_name` | Out: the Display Encoding Preset menu shows the pick |
| `:126` | `eotf` | `displayEOTF` |
| `:127` | `display_gamut` "gamut" | `displayGamut` |
| `:128` | `clamp` | `clamp` |

The `.nk` has no Input Transfer Function and no Tonescale Overlay; both come from the DCTL.
