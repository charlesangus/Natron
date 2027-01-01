# M479 - Lens Bokeh Parity Audit

Prove that the traced defocus work matches or exceeds Higx Optics (`https://higx.net/optics/`, guide at `https://higx.net/optics/guide/`; user, 2026-11-16). This is a control-by-control and feature-by-feature audit plus a showcase render of each feature. **Higx is never named in the repo** (user, 2026-11-16: the same rule as Nuke): the audit goes to the user and into the F13 - ZDefocus Rework PR body only. Docs, tooltips, comments and committed files use neutral wording.

Deps: M292 - Traced Lens Bokeh, M294 - ZDefocus Engine Revisit, M473 - Lens Camera And Focus Controls, M474 - Traced Lens Creative Aberrations, M475 - Aperture Maps And Front Filter, M476 - Traced Anamorphic Bokeh, M477 - Lens Cross-Section Panel, M478 - Cinema And Vintage Lens Prescriptions.

## Reference inventory (read 2026-11-16 from the guide pages)

The audit must have a row for each, re-checked against the live guide at audit time:

- **Camera:** Lens (19 spherical designs), Format (Custom, Full Frame 3:2, Full Frame 16:9 4K, Super 35 16:9, Super 35 4-perf 3:2, APS-C 3:2, Micro Four Thirds 4:3, Medium Format 4:3, Alexa 65), Iris Radius (mm), Filmback Offset (mm), Sensor Size, Edge Field Angle, Lens Coverage.
- **Focus:** Focus (0 in focus, ±0.5), Focus Distance (m, log slider), Depth in Meters, Source Distance; depth Channel, Gain, Bias.
- **General:** General Size, Input Encoding (13 curves), Blend Back, Boost Highlights, Boost Gamma, Boost Rolloff, Vignetting (compensated, relative, absolute), Vignette Softness, Edges (repeat frame edge, transparent, repeat content edge).
- **Quality:** Quality (Draft to Extreme), Soften Internal Cutoff, Sample Softness, Dither and Dither Amount, Highlight Detail, Highlight Quality, Highlight Threshold, Highlight View (Final, Highlights Only, Base Only, Coverage).
- **Creative:** Impression and Impression Power, Coma, Astigmatism, Field Curvature, Zonal Ripple and Ripple Rings, Lobes, Lobe Count, Lobe Power, Lobe Angle, Lobes Face Center, Squeeze Factor, CA Green/Magenta, CA Red/Blue, Flip Internals, Breathing X and Y, the "Deakinizer" look.
- **Aperture and filter:** Iris Blades, Blade Rotation, Iris Size, Iris Softness, Aperture Map input, Map Fit, Aperture Rotation, Opening, Front Filter input, Filter Shape (round filter, square mattebox), Filter Size, Front Filter at Stop, Filter Parallax, Filter Shading, Front Map is Pupil Phase, Phase Strength.
- **Layers and depth:** Layers A, B and C with their own depth and depth maps, Is Glitter, Glitter Matte, Normalize Glitter, Layer C is Distortion and Distortion, occlusion (eclipsed bokeh), Depth Slicing and Slices (0 = auto), Depth Cut (Cut, Grow, Feather).
- **Other:** the lens cross-section in the panel (blocked rays red), interactive GPU previews, per-pixel coma, astigmatism and field curvature, overlapping highlights adding up, licence-free rendering (theirs stamps a banner when unlicensed).

## Scope

**In:**
- The audit table: their control or feature → our knob or feature, node, default → verdict (Matched, Exceeded, Not applicable, or Ruled out), and for each Ruled out, the decision that ruled it out.
- A showcase: one render per feature, as separate screenshots.

**Out:**
- Running Higx itself: closed source, no licence; the audit is against its documentation.
- Any committed file naming Higx.

**Edge cases:**
- A guide page that changed since 2026-11-16: audit the live version, and list new controls as new rows.
- A control with no counterpart and no ruling decision: a MISSING row, which fails the gate. The fix is a new milestone through /cat-plan, or a user decision to rule it out.

**Assumptions:**
- Unconfirmed: the expected rulings are Not applicable for Input Encoding and Blend Back (Natron is scene-linear), for the Quality, Soften, Sample Softness, Dither and Highlight Detail/Quality/View controls (rasterised kernels have no sampling noise), and for the normalised Focus slider and Source Distance (M473 - Lens Camera And Focus Controls decisions); and Ruled out for Layers, Glitter and the Distortion layer (user, 2026-11-16).

## Phase 479.1: Audit

- [x] M479.P1.T1 — Control and feature audit
  - files: `build/parity/lens-bokeh-audit.md` (not committed)
  - approach: Re-read the guide pages (index, optical, workflow, lenses, creative, aperture, layers, hosts) and this file's inventory. For each item, find our counterpart in the merged F13 - ZDefocus Rework code and docs (knob script names, defaults), and write the verdict with evidence: a knob name, a test name or a decision. Lens library: list their 19 against our database ids. Share the file with the user (SendUserFile) and paste the table into the F13 PR body.
  - verify: every inventory item and every live-guide control has a row; there are no MISSING rows; every Ruled out row cites a decision.
  - size: M

- [x] M479.P1.T2 — Feature showcase renders
  - files: `Tests/gui/m479_showcase.py` (new; neutral names, no product mentions)
  - approach: Under Xvfb, render a point-highlight scene with a depth ramp and a foreground card through ZDefocus with: a vintage swirl lens (Petzval or Helios-44), cat-eye at the corners, each creative term, each look, an RGB aperture map, a dirt filter, a square mattebox, Pupil Phase, a true anamorphic lens desqueezed, eclipsed bokeh behind a defocused card, and the cross-section panel. Save each as its own screenshot.
  - verify: the script passes; the screenshots are shared with the user one file each and collected for F13 - ZDefocus Rework's UAT.
  - size: M

## Phase 479.2: Close the MISSING rows

- [x] M479.P2.T1 — "Deakinizer"-style creative look
  - files: `Engine/Nodes/Filter/LensCreativeKnobs.cpp`, its tests (the existing creative-look tests), `Documentation/` page listing the looks
  - approach: Add one entry to the `creativeLook` table beside `soapBubble`, `creamy` and the others, with a neutral id and label (no person or product name): a clean, modern, low-character cinematic bokeh (soft even discs, minimal fringing and rim, gentle cat-eye). Find the reference look's description first (WebSearch; the reference site is unreachable from this host) and match its intent from that description. Add a test that selecting it sets the expected creative knob values, as the existing looks' tests do.
  - verify: the creative-look tests pass on the remote gate; the look appears in the showcase (`Tests/gui/m479_showcase.py` looks section).
  - size: M

- [x] M479.P2.T2 — NS-R9 Kino-Plasmat-style reconstruction
  - files: `tools/optics/patent-lenses/Meyer/` (new prescription), `tools/optics/patent-lenses/CANDIDATES.md`, the bundled lens database build inputs
  - approach: Build the reconstruction per `tools/optics/patent-lenses/README.md` and the M478 - Cinema And Vintage Lens Prescriptions reconstruction method (seeded, optimised to f and F#), and add it to the bundled database like the other NS-R reconstructions. It must meet M478's 2026-12-24 quality limits; a reconstruction that still fails after round 3 is dropped and the audit row becomes Ruled out citing that decision.
  - verify: the lens-database tests pass and the lens traces within M478's limits.
  - size: L

- [x] M479.P2.T3 — NS-R10 Primoplan-style 58mm f/1.9 reconstruction
  - files: `tools/optics/patent-lenses/Meyer/` (new prescription), `tools/optics/patent-lenses/CANDIDATES.md`, the bundled lens database build inputs
  - approach: As M479.P2.T2, for NS-R10.
  - verify: as M479.P2.T2.
  - size: L

- [x] M479.P2.T4 — Traced anamorphic bokeh renders round
  - files: `Engine/Nodes/Filter/` traced lens/kernel path, `Tests/Native/NativeZDefocus_Test.cpp`
  - approach: The release render of `anamorphic_2x.zmx` gives round (or wider-than-tall) bokeh at every f-stop, and m476's isolated desqueezed GUI check now fails on F13, while the unit test that calls `tracedKernelRuns` directly at f/32 over a 4 mm field passes. Find the render-path difference or regression, fix it, and add a unit test on the render's own path.
  - verify: the new unit test passes on the remote gate; `m476_anamorphic.py` and `m479_showcase.py` pass locally (gui-local.sh) and then remotely.
  - size: L

**Verification gate:** the audit has no MISSING rows and every Ruled out row cites a decision; the audit and showcase are shared with the user, who OKs parity before F13 - ZDefocus Rework's UAT; no committed file names Higx (`git grep -i higx` on the Feature branch is empty).

## Decisions

- 2026-11-16 — **Match or exceed Higx Optics (user, /cat-plan grill):** "the traced defocus work needs parity with this closed-source project … ensure we're matching at least what they're delivering or that we exceed it."
- 2026-11-16 — **The audit is a report, never in the repo (user):** the same rule as Nuke.
- 2026-11-16 — **Layers, glitter and the rain-on-glass layer are out (user).**
- 2026-12-31 — **Audit rulings (user):** Not applicable: Input Encoding, Blend Back, Soften Internal Cutoff, Sample Softness, Dither, Dither Amount, Highlight Detail, Highlight Quality (scene-linear pipeline, exactly rasterised kernels). Ruled out: Highlight View, Opening, Depth Cut. Build the "Deakinizer" look (M479.P2.T1). Kino-Plasmat 100/2 and Goerz Primoplan: accept the NS-R9 and NS-R10 reconstructions instead of the patent scans (M479.P2.T2, P2.T3).
- 2026-12-31 — P1.T2 showcase script de45454586, P2.T1 look 383e51e2ea (milestone/m479-lens-bokeh-parity-audit): the reference look is described only secondhand (clear centre, smeared periphery), so it shipped as "Smeared Edges" (astigmatism 0.5, field curvature 0.4), distinct from Swirl Edges' coma.
- 2026-12-31 — P2.T2/T3 34c68e0aef: NS-R9 shipped as `Meyer/kino-plasmat-100mm-f2` (Biotar seed, round 1, RMS spots 0.012–0.024 mm vs 0.06). NS-R10 Primoplan-style 58/1.9 dropped after three rounds (x-edge spot 0.095 mm vs the 0.08 fast-vintage limit) under M478's 2026-12-24 quality-limits decision, so the audit's Goerz Primoplan row becomes Ruled out citing it. Reconstruct pytest 292 passed.
- 2026-12-31 — P2.T4 diagnosis (opus): no engine bug. `anamorphic_2x.zmx`'s front Galilean is set for 5 m and the table focuses by moving the sensor, so off 5 m the bokeh is round or wide (2 m focus, light at 8 m: 0.79; 5 m: 3.09); m476's isolated case (2 m focus) was marginal at ~1.27 vs 1.3. The m476 and m479 anamorphic GUI cases move to 5 m focus with a nearer light; front-group focus is follow-up M1205 - Anamorphic Front-Group Focus.
- 2026-12-31 — Audit final (sent to user): 72 Matched, 7 Exceeded, 8 Not applicable, 12 Ruled out, 0 MISSING; live re-check of the reference site pending (unreachable from the build host). Showcase 1678 passed and m476 186 passed on fe3dc0c1d0 (run 53007548132, against gate 52977582423). Draft PR #924 into feature/f13-zdefocus-rework; review round 1 by Codex.
- 2026-12-31 — Merged into feature/f13-zdefocus-rework as 247cd1bf4b (PR #924). Gate2 release run green (1967/1967; showcase, m474, m476 GUI). PR CI 53030849729 green. Review round 1: 8 findings, all fixed. The audit report (72 Matched, 7 Exceeded, 8 Not applicable, 12 Ruled out, 0 missing) is kept at .local/tmp/m479-keep/lens-bokeh-audit.md for the F13 PR body.
