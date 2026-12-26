# M478 - Cinema And Vintage Lens Prescriptions

Grow the bundled lens database beyond OpticsDatabase and Niik-l's 9 with cinema and vintage designs transcribed from patents and published sources (user, 2026-11-16). It must cover the reference product's whole library at least: Double-Gauss 50/2, Speed Panchro 50/2, Petzval 100/3.4, Helios-44 58/2, Aero-Ektar 178/2.5, Sonnar 50/1.5, Canon 50/1.2 (1956), Tessar 50/2.8, Trioplan-type triplet 100/2.8, wide 22/2.8, telephoto 250/5.6, Kino-Plasmat 100/2, Kapella 100/1.0, Tair-11 135/2.8, Jupiter-9 85/2, Heliar 100/4.5, Biotar 50/1.4, Orestor 135/2.8, Goerz 100/1.9 Primoplan type. Then it searches widely for cinema lenses: Zeiss Super Speed, Standard Speed, Ultra Prime, Master Prime and Supreme; Cooke Speed Panchro, S4, S5 and S7; Leica Summilux-C; Canon K35; Panavision Primo; and anamorphics (Cooke, Panavision C/E/G, Kowa, Hawk, LOMO, Atlas and others). Anamorphic designs need biconic and toroidal surfaces, which this milestone adds to M462 - Shared Optics Library.

Deps: M462 - Shared Optics Library, M463 - Bundled Lens Database.

## Scope

**In:**
- A researched candidate list with a source and a confidence for each lens, approved by the user before transcription (a `response` checkpoint).
- Biconic and toroidal surfaces in `Engine/Optics` (prescription, intersection, the `.zmx` `BICONICX` and `TOROIDAL` types), CPU and GPU (`opticsTrace.slang`).
- Transcribed prescriptions as `.zmx` with metadata lines: product, patent number and example, confidence (`confirmed` or `likely`), a source URL, blade count where known, and a one-line character note. M463's converter ingests them into the bundled archive.
- Naming (user, 2026-11-16): the product name with a "(patent)" tag, e.g. "Master Prime 50mm T1.3 (patent)", with the patent and example in the details. `likely` needs a cited source tying the patent to the product. The browser shows the tag, the confidence, the character note and the recommended blade count.
- Every design on the approved list, in batches of about ten.

**Out:**
- Auto-setting a node's blade count from the lens: the browser shows it, and the user sets `blades`.
- Zoom lenses (multi-configuration): M462's scope excludes them.
- Lenses whose only sources are paywalled or under a non-redistributable licence: listed in the research file as excluded, with the reason.

**Edge cases:**
- A lens already in OpticsDatabase: not duplicated, unless the patent version adds a distinct design (then both, with distinct names).
- A patent example whose paraxial EFL or f-number misses the patent's stated values by more than 2% (EFL) or 5% (f-number): a transcription error to fix, never shipped.
- A design that needs a surface type beyond biconic and toroidal (e.g. a freeform): excluded with a note.
- A glass given only by name: its nd and Vd come from the catalogue (M462), and the vendor goes in the metadata.

**Assumptions:**
- Unconfirmed: patent prescriptions are factual data that may be redistributed with a citation.
- Unconfirmed: most cinema primes have findable patent examples. Anamorphic front groups are mostly cylinders, with biconic or toroidal elements in some designs.

## Phase 478.1: Research and format

- [x] M478.P1.T1 — Research the candidate list (re-run 2026-12-05 from a networked host: patent full text, published sources and reconstruction inputs; code c1989be879)
  - files: `tools/optics/patent-lenses/CANDIDATES.md` (new)
  - approach: For every lens in the intro, and every other cinema or vintage design found, search Google Patents and Espacenet (US, DE, GB, JP, FR, SU), the classic texts (Kingslake's "A History of the Photographic Lens", Smith's "Modern Lens Design", Laikin's "Lens Design") and lens-history sites. Check the pinned OpticsDatabase commit for existing copies. One row per lens: product, patent and example, confidence with its supporting source, focal length, f-number, surface types needed, source URLs and notes. Never name other products' lens libraries. When done, the PM sets the row's `Needs` to `response` for the user's approval of the list.
  - verify: the file lists all 19 intro designs (or why one is excluded) and at least the Zeiss and Cooke cine families and five anamorphic designs; every row has a source and a confidence; OpticsDatabase duplicates are flagged.
  - size: M

- [x] M478.P1.T2 — Biconic and toroidal surfaces
  - files: `Engine/Optics/Prescription.{h,cpp}`, `Engine/Optics/Trace.{h,cpp}`, `Engine/Optics/ZemaxParser.{h,cpp}`, `Engine/Gpu/Kernels/opticsTrace.slang`, `Tests/Native/OpticsTrace_Test.cpp`, `Tests/Native/OpticsZemax_Test.cpp`, `Tests/fixtures/optics/biconic.zmx` (new, small)
  - approach: Add Biconic (separate x and y curvature and conic) and Toroidal (a rotated circle's radius plus a y-polynomial) surface types, with Newton intersection like the asphere's (12 steps, a miss on no convergence). Parse `BICONICX` and `TOROIDAL` with their `PARM` layout. Mirror the intersection in the Slang include.
  - verify: gtest: a biconic with equal curvatures matches a sphere's intersections within 1e-9; a biconic with zero y-curvature matches Cylinder X; the fixture parses; CPU and GPU intersections agree within 1e-6.
  - size: L

- [x] M478.P1.T3 — Patent lens metadata through the converter, database and browser
  - files: `tools/optics/convert_lenses.py`, `tools/optics/patent-lenses/README.md` (new: the `.zmx` header format), `Engine/Optics/LensDatabase.{h,cpp}`, `Gui/LensBrowser.{h,cpp}`, `Tests/Native/OpticsDatabase_Test.cpp`
  - approach: Patent lenses are `.zmx` files under `tools/optics/patent-lenses/<vendor>/`, with `#META key: value` header lines (product, patent, example, confidence, source, blades, character). The converter adds them to the archive after OpticsDatabase, keeping the meta lines. `LensDatabase` exposes them as metadata. The browser adds a "(patent)" tag to names, plus confidence, character and recommended blades in the details, and a filter for patent designs.
  - verify: gtest with two fixture patent lenses: the metadata loads; ids are `<vendor>/<stem>`; the converter output is still byte-identical on rerun; `Tests/gui/m463_lens_browser.py` still passes.
  - size: M

## Phase 478.2: Transcription

Each batch transcribes about ten approved designs into `tools/optics/patent-lenses/<vendor>/*.zmx` from the approved list's sources, then regenerates the archive. Each batch's verify is the same: every new lens parses; its paraxial EFL is within 2% and its f-number within 5% of the source's stated values (`Tests/Native/OpticsPatentLenses_Test.cpp`, new in batch 1, reads the expected values from `#META efl:`/`fnum:` lines); it focuses at 5 m and bakes a bokeh table (M292). If the approved list runs past four batches, further batches are added as trailing tasks.

- [x] M478.P2.T1 — Batch 1: the vintage designs
  - files: `tools/optics/patent-lenses/` (new `.zmx` files), `Gui/Resources/Optics/lenses.zmx.gz`, `Tests/Native/OpticsPatentLenses_Test.cpp` (new)
  - approach: Every intro design not already in the database (Speed Panchro, Helios-44, Biotar, Aero-Ektar, Canon 50/1.2, the Trioplan-type triplet, Kino-Plasmat, Kapella, Tair-11, Jupiter-9, Heliar, Orestor, Goerz Primoplan type, and any of the generic designs missing), using the list's sources. Set the Tair-11's blades to 20 and the Orestor's to 15.
  - verify: as the phase intro says.
  - size: M

- [x] M478.P2.T2 — Batch 2: Zeiss cine primes
  - files: `tools/optics/patent-lenses/Zeiss/`, `Gui/Resources/Optics/lenses.zmx.gz`, `Tests/Native/OpticsPatentLenses_Test.cpp`
  - approach: The approved Super Speed, Standard Speed, Ultra Prime, Master Prime and Supreme examples.
  - verify: as the phase intro says.
  - size: M

- [x] M478.P2.T3 — Batch 3: Cooke and other spherical cine primes
  - files: `tools/optics/patent-lenses/` (Cooke, Leica, Canon, Panavision and others), `Gui/Resources/Optics/lenses.zmx.gz`, `Tests/Native/OpticsPatentLenses_Test.cpp`
  - approach: The approved Cooke (Speed Panchro, S4, S5, S7), Summilux-C, K35, Primo and other spherical cine examples.
  - verify: as the phase intro says.
  - size: M

- [x] M478.P2.T4 — Batch 4: anamorphics
  - files: `tools/optics/patent-lenses/` (anamorphic vendors), `Gui/Resources/Optics/lenses.zmx.gz`, `Tests/Native/OpticsPatentLenses_Test.cpp`
  - approach: The approved cine anamorphic patent examples (CANDIDATES.md section 2.4: Master Anamorphic, Cooke Anamorphic/i, Atlas A28, Scorpiolens A32, Isco A23), using cylinder, biconic and toroidal surfaces. Stops sized from the product T-stop where the patent gives none. The Cooke Anamorphic/i example keeps the product name (40mm) with the patent's 42.47 mm in the details. Afocal attachments are not shipped standalone (seeds for P2.T8 only). Record the squeeze in `#META squeeze:` and check it against `Paraxial`'s per-meridian focal lengths.
  - verify: as the phase intro says, plus each lens's paraxial squeeze within 2% of its `#META squeeze:`.
  - size: M

- [x] M478.P2.T5 — Reconstructed-lens metadata
  - files: `tools/optics/convert_lenses.py`, `tools/optics/patent-lenses/README.md`, `Engine/Optics/LensDatabase.{h,cpp}`, `Gui/LensBrowser.{h,cpp}`, `Tests/Native/OpticsDatabase_Test.cpp`
  - approach: Also a metadata overlay for OpticsDatabase lenses (`tools/optics/patent-lenses/overlay.txt`: DB id → keys such as `blades: 15` for the Orestor, and `alias:`/`product:` entries that list K35 24mm and K35 50mm as renamed entries of the existing FD 24/1.4 S.S.C. Aspherical and `JP 1981-075613 Example 1` designs), with `patent` set only when `product`/`patent` is present; fix the ZemaxParser header comment that claims asphere terms beyond the eighth are errors (nothing enforces it). Add the `reconstructed` confidence; `patent`/`example` become optional only for it; add `#META basis:` (seed designs) and `method:` (`composed` or `optimised`). The browser shows the reconstruction tag (wording per the user's list approval) and the patent filter also covers reconstructions. `character` for a reconstruction opens with "Plausible design matching published specs; not the manufacturer's prescription."
  - verify: gtest: a fixture reconstructed lens loads with its metadata; a reconstruction without `basis` is rejected; converter output byte-identical on rerun; `Tests/gui/m463_lens_browser.py` passes.
  - size: M

- [x] M478.P2.T6 — Reconstruction tool
  - files: `tools/optics/reconstruct/{trace.py,reconstruct.py,README.md}`, `tools/optics/reconstruct/tests/`, `tools/optics/trace_lens.cpp` (new, built like `tools/optics/check_lenses.cpp`)
  - approach: numpy real-ray tracer (sphere, even asphere, CylinderX/Y, biconic, toroidal) and `scipy.optimize.least_squares` driven by `specs/<vendor>/<lens>.json` (targets, seed, topology, variables, bounds, weights, sources). Modes: `compose` (afocal cylinder attachment scaled and re-solved in front of a frozen prime; optimise cylinder radii and gaps for squeeze and coincident X/Y focus at infinity) and `optimise` (seeded from the nearest patent design with the diagram's topology). Merit: per-meridian paraxial EFL and squeeze, Y F# (T-stop to F# ratio stated in the spec), BFD clears the PL flange, length and front diameter within ~10%, RMS spot at 0/0.7/1.0 field at three wavelengths; hard bounds on centre/edge thickness and air gaps. Glass optimised continuous, snapped to `GlassCatalogue::nearest`, frozen, radii re-optimised. Output `.zmx` rounded to 5 significant figures. `trace_lens` prints EFL, F#, squeeze and focus as JSON from the C++ engine; `reconstruct.py --check` fails if Python and C++ disagree by more than 0.5%.
  - verify: pytest: numpy trace matches `trace_lens` within 1e-6 on the biconic fixture and two patent lenses; composing a 2x attachment with a DB 50 mm reaches squeeze within 2%; rerunning a spec reproduces the committed `.zmx` within tolerance.
  - size: L

- [x] M478.P2.T7 — Calibration: blind reconstruction of known anamorphics
  - files: `tools/optics/reconstruct/specs/calibration/` (nothing ships)
  - approach: Rebuild two transcribed anamorphics (Cooke Anamorphic/i 40 and Master Anamorphic 50) from their published specs and diagrams with a different seed, then compare bokeh tables, cat's-eye and field curvature with the transcriptions to set the "plausible" thresholds (RMS spot vs seed, bokeh shape metrics).
  - verify: a report (PR body and `.local`) with the thresholds and side-by-side bokeh bakes.
  - size: M

- [x] M478.P2.T14 — Anamorphic lens-table chief-ray aim
  - files: `Engine/Nodes/Filter/LensTable.{h,cpp}`, `Engine/Optics/Trace.{h,cpp}`, `Engine/Gpu/GpuLensTable.cpp`, `Engine/Gpu/Kernels/opticsTrace.slang` (if the GPU solve mirrors it), `Tests/Native/OpticsPatentLenses_Test.cpp`
  - approach: LensTable's chief-ray solve fails on anamorphic lenses (1081 failed entries for the Cooke Anamorphic/i 40, 136 for the Master Anamorphic 50; `tracePoint` fails beyond rho 0.25 along x) although the Python tracer traces the same bundles; the entrance pupils differ 16-53 mm between meridians, so a single-pupil chief-ray aim is the likely cause. Diagnose, then aim per meridian (or solve the chief ray robustly) on CPU and GPU alike.
  - verify: the patent-lens test fails a bake with any failed table entry, and every bundled anamorphic patent lens bakes with none; CPU/GPU table parity as in the existing lens-table tests; `ctest -R 'Optics|LensTable|ZDefocus'` passes.
  - size: L

- [x] M478.P2.T15 — Reconstruction merit and compose fixes from calibration
  - files: `tools/optics/reconstruct/{trace.py,reconstruct.py,calibrate.py,README.md}`, `tools/optics/reconstruct/tests/`, `tools/optics/reconstruct/specs/calibration/`
  - approach: From P2.T7's calibration: add a tangential-minus-sagittal (astigmatism) residual per meridian at 0.7 and 1.0 field; replace the flat lost-ray penalty with a continuous one (vignetted-height overshoot) so the optimiser keeps a gradient; check attachment field coverage before scaling in compose and scale for the full field; let compose re-optimise the prime's rear group (or its last gap) so BFD and length can meet the spec; make length and front diameter hard bounds rather than weighted residuals; prefer seeds whose aberration character fits the spec (document seed choice). Re-run the calibration.
  - verify: pytest passes; the calibration rebuilds of the Cooke Anamorphic/i 40 and Master Anamorphic 50 pass `--check` with P2.T7's default thresholds, including T-S ≤ 0.25 mm and spot ≤ 0.06 mm.
  - size: L

- [x] M478.P2.T8 — Batch 5: composed front-anamorphic reconstructions
  - files: `tools/optics/reconstruct/specs/`, `tools/optics/patent-lenses/<vendor>/`, `Gui/Resources/Optics/lenses.zmx.gz`, `Tests/Native/OpticsPatentLenses_Test.cpp`
  - approach: The approved front-anamorphic reconstructions (e.g. LOMO, Kowa, Panavision C, B&L, Technovision, Isco), composed per T6 within T7's thresholds.
  - verify: as the phase intro says, plus squeeze within 2% and X/Y focus coincident at infinity within the depth of focus.
  - size: M

- [x] M478.P2.T9 — Batch 6: optimised anamorphic reconstructions
  - files: as T8
  - approach: The approved optimised anamorphic reconstructions calibrated on Z8/A1/A28 families (CANDIDATES.md section 6, T9a), optimised from the nearest patent seed.
  - verify: as T8.
  - size: M

- [x] M478.P2.T10 — Batch 7: spherical cine reconstructions
  - files: as T8
  - approach: The approved vintage and Soviet spherical reconstructions (CANDIDATES.md section 6, T10a: Helios, Jupiter, Tair, Mir, OKS), optimised from the nearest patent seed with catalogue first-order data.
  - verify: as the phase intro says.
  - size: M

- [x] M478.P2.T11 — Batch 4b: Sirui anamorphic transcriptions
  - files: `tools/optics/patent-lenses/Sirui/`, `Gui/Resources/Optics/lenses.zmx.gz`, `Tests/Native/OpticsPatentLenses_Test.cpp`
  - approach: The approved Sirui 1.33x examples (A16-A19), as P2.T4.
  - verify: as P2.T4.
  - size: M

- [x] M478.P2.T12 — Batch 6b: remaining optimised anamorphic reconstructions
  - files: as P2.T8
  - approach: CANDIDATES.md section 6, T9b, as P2.T9.
  - verify: as P2.T8.
  - size: M

- [x] M478.P2.T13 — Batch 7b: cine spherical reconstructions
  - files: as P2.T8
  - approach: CANDIDATES.md section 6, T10b (cine primes with specs only, e.g. Cooke S4/i-style, Ultra Prime-style), as P2.T10.
  - verify: as the phase intro says.
  - size: M

## Phase 478.3: Docs

- [x] M478.P3.T1 — Lens list docs and browser screenshots
  - files: `Gui/Resources/Optics/README.md`, `Engine/Nodes/Filter/docs/ZDefocus.md` (the lens section), `Tests/gui/m478_patent_lenses.py` (new)
  - approach: Document every patent lens with its citation, confidence and character, and how to add one. Never name other products. The GUI script filters the browser to patent designs, opens a vintage, a Zeiss and an anamorphic lens, and screenshots each.
  - verify: the GUI script passes, and its screenshots are collected for F13 - ZDefocus Rework's UAT; `ctest -R Optics` passes.
  - size: M

**Verification gate:** the full build and `ctest -R Optics` pass, with biconic/toroidal GPU parity on RADV; every approved lens is in the archive and passes the EFL, f-number and focus checks, except reconstructions dropped after round 3 (see `## Decisions

- **2026-12-26 · Merged without the AMD re-run (user).** "Carry on without the AMD test. We can fix as a follow-up if necessary." PR #794 squash-merged as ade5b7e941. PR CI passed at b62662fbe2; the last commit changes test timeouts only and its CI was cancelled after both builds passed. The RADV fix is therefore unconfirmed on AMD; M1057 - Anamorphic Chief Ray Search On The GPU carries the check.

- **2026-12-25 · Cause of the RADV mismatch, fixed in e59385b9f0.** Not the GPU kernel: `aimAtStop` (CPU, used after either tracer) compared a halved step's residual with exactly half the last one, a tie that rounding decided. It now judges against the step taken. No tolerance changed. New test `LensTableFieldGrid.RoundingOnlyDifferenceInFieldRadiusBakesTheSameAnamorphicTable` fails on the old code (2273 mesh and 415 footprint values apart) and passes on the new, in a standalone build. That AMD follows this path is inferred until the re-run.

- **2026-12-25 · GPU parity on real AMD hardware failed.** Run by the user at 0aab21746b (fast) on a Radeon AI PRO R9700 (RADV GFX1201, driver 25.2.7), log `.local/m478-gpu.log`. Three of five `LensTableGpu` tests pass. The anamorphic lens fails in the other two: outlines, rings and shift agree (IoU 1, shift ~1e-12), but front footprints differ by up to several hundredths, the lobe tables' offsets by 0.92 of the offset, and mixed lobe meshes by up to 0.2 of the extent. Spherical lenses agree. The merge is held until this is fixed.`); the user approved the candidate list (recorded in `## Decisions`); the GUI screenshots are collected at F13 - ZDefocus Rework's UAT.
- **2026-12-24** — The full gate (run 51618405183, 52ddf5a20a) passed all three GUI scripts and failed three goldens. The two dgauss50Stages goldens moved by up to 2e-4 because chief rays are now solved to 1e-6 mm; checked against an independent long-double tracer, the new chief rays are the accurate ones. The anamorphic golden moved by up to 0.014 because of an older defect (M292): `aimAtStop` accepted a rim crossing within 1e-3 stop radii of its inside neighbour, which collapsed mesh vertices just outside the rim. The recorded golden had the same error at other entries. The tolerance is fixed in d8f4fadba9.
- **2026-12-24** — Correction: that collapse did not cause the 0.014. A replica that reproduces both the old and new images exactly shows a weight-rounding flip moving one kernel by a whole pixel; the renderer has worked this way since M292. Old and new are equally rough (rms 0.0243 and 0.0242 against a finer reference). The Petzval blue change (0.0097) has the same cause. All 15 traced and anamorphic references were re-recorded; the 8e-4 change in the half-size dgauss50 image and the other small ones were not traced individually. Follow-up: M1064 - Sub-Pixel Traced Lens Kernel Placement.
- **2026-12-24** — Instead of a third full remote gate, the PR's own CI runs the full suite on the final code, beside a remote GUI run of the two lens browser scripts. Both passed on 0aab21746b (PR CI 51679707947, GUI 51679748837). Only the RADV parity run is left of the gate; it needs the GPU host.
- **2026-12-24** — The lens browser's alternate rows were unreadable (dark text on dark grey); fixed here because the new lenses fill that table.

## Decisions

- 2026-11-16 — **Every missing vintage design plus a wide cinema search (user, /cat-plan grill):** "also search for any lenses that we can find that aren't in the database or that list, focusing especially on cinema lenses, Zeiss super speed, standard, ultra and Master prime, cooke s, anamorphics, etc".
- 2026-11-16 — **Product name plus a "(patent)" tag, with a confidence (user).**
- 2026-11-16 — **Research all, transcribe in batches, after the user approves the list (user).**
- 2026-12-03 — **BICONICX PARM layout unconfirmed (PM):** PARM 1 = x radius, PARM 2 = x conic, CURV/CONI = y section, from memory; TOROIDAL follows optiland's converter. Verify against a real biconic file before transcribing anamorphics. Lens tables reject anamorphic lenses, as they already did for cylinders.
- 2026-12-05 — **Non-patent sources and reconstructions (user):** "Check non patent sources for lens designs as well, could we create some plausible designs from public descriptions, diagrams, etc? Especially anamorphic lenses". Research now also covers published prescriptions (books, articles, manufacturer and archive material) and, where no prescription exists, public specs and element diagrams from which a plausible design is reconstructed. Reconstructed designs get their own confidence value and name tag (proposed: `reconstructed`, "(reconstruction)"), confirmed with the user at list approval.
- 2026-12-05 — **Reconstruction naming (user):** "both, add style and reconstruction" — the name keeps the product name with a style marker and the reconstruction tag, e.g. "Kowa-style Prominar 50mm T2.3 (reconstruction)"; confidence `reconstructed`.
- 2026-12-05 — **Patent-only designs as reconstruction seeds (user):** allowed, including attachments not tied to a product (Taylor Hobson, Bell & Howell, CinemaScope, Isco).
- 2026-12-05 — **Focus breathing (user):** reconstructions focus by image-plane shift only (X/Y focus split at close focus recorded in `character`); moving focus groups are a follow-up milestone, filed to the inbox.
- 2026-12-05 — **Specs only (user):** reconstructions match published specs; no tuning toward reviewed character.
- 2026-12-05 — **Candidate list approved (user):** CANDIDATES.md (c1989be879) approved with every section 5 default. Afocal attachments ship only inside composed lenses; patent examples keep the product focal length in their name (Cooke Anamorphic/i "40mm"), the patent value in the details. Batches T4, T9 and T10 split (new P2.T11-T13).
- 2026-12-05 — **Batch 1 deviations (PM):** 8 of the vintage rows shipped in f3988e9f94. I12 and I19 wait on clean DRP scans (DEPATISnet blocks scripted downloads; the user may fetch them by hand). I20 Tair-3 is held: with r4 = −1578 and Ф-1 glass it traces EFL +2.97% and BFL 146.1 vs Fig. 3's 142.2; the Ф-1 index is being checked before deciding whether the patent is inconsistent (excluded) or a glass value was wrong. I18 Orestor blades: the format has no way to put metadata on OpticsDatabase lenses (any META marks a lens as patent); folded into P2.T5 as a metadata overlay (`tools/optics/patent-lenses/overlay.txt` mapping DB ids to keys such as `blades: 15`, with `patent` set only when `product`/`patent` is present). The bundled DB grows to 987 lenses because 9edbc48274 now keeps a zmx with no image surface.
- 2026-12-05 — **I20 Tair-3 excluded (PM):** GOST 3514-94 table 1 (https://dnaop.com/html/68560_2.html) gives Ф1 ne 1.6169 / νe 36.70, i.e. nd ≈ 1.6128 / Vd ≈ 36.9, the value the transcription used. So the patent example as printed traces +2.97% EFL; substituting a different glass (ТФ3) to make it pass would not be the patent's design. Excluded per the edge-case rule; it can return later as a reconstruction seed.
- 2026-12-05 — **Batch 2 (PM):** all 8 Zeiss rows shipped in a57e273bf0. Stops sized from T-stops with the DB's existing ratios (Master Prime T/F 1.05, DigiPrime 1.10). Master Prime 65 (Ex 2) traces +1.20% EFL as printed (within 2%); a likely misprint at patent S19 is noted in the file, not corrected. DigiPrime examples keep the HDTV prism block.
- 2026-12-05 — **Batch 3 (PM):** 7 of 8 rows shipped in 6fc695b8d2 (Speed Panchro 25, Summilux-C 18/100, Leitz Prime 25/35/50, Primo 700). C1 Ultra Speed Panchro held: traces +2.46% EFL with radii printed to two decimals (within the patent's rounding, outside the 2% rule) — kept as a reconstruction seed. K35 aliases need an alias mechanism; folded into P2.T5 with the Orestor blades overlay.
- 2026-12-05 — **Batch 4a (PM):** all 5 cine anamorphic rows shipped in 9b97c51f18 (Master Anamorphic 50, Cooke Anamorphic/i 40, Atlas Mercury 42, Scorpiolens 130, Isco 1.5x 50), cylinders as BICONICX, plus a `squeeze` META key and squeeze checks. Scorpiolens keeps the patent's stop (Y f/3.94, X f/2.01; the T2.8 product stop can't pass the patent's openings) and states the traced squeeze 1.96 ("2x or less" in the patent). Isco is the patent's 1.414x, noted as sold as 1.5x.
- 2026-12-05 — **Batch 4b (PM):** only A18 Sirui 24mm 1.33x shipped. A16 (50mm, traces 44.98), A17 (35mm, traces 36.01, 12/8 elements vs the product's 13/9) and A19 (75mm, traces 82.85, cylinder group not afocal) match their printed tables but miss the stated focal lengths, so they are not the products; held as seeds for the Sirui reconstructions in P2.T12 rather than shipped under traced focal lengths.
- 2026-12-05 — **P2.T5 (PM):** done in 56225c0249. Overlay `tools/optics/patent-lenses/overlay.txt` (`lens <db id>` blocks add META; `alias <id>` blocks add a renamed entry sharing a DB prescription). Aliases show the bare product name (no tag) and sit in the "Patents and Reconstructions" filter. A lens counts as patent only with `product` or `patent`.
- 2026-12-05 — **P2.T6 (PM):** done in 9c1a650ce5; pytest 6/6 (Python trace matches trace_lens to 1e-6 on three lenses; Hypergonar + Speed Panchro compose reaches squeeze 2.000). BFD minimum is measured from the last vertex (a 52 mm flange-relative minimum doesn't fit real PL designs); `flange` only feeds the length target. Patent-only seeds live in `tools/optics/reconstruct/seeds/`.
- 2026-12-05 — **P2.T7 calibration (PM):** done in 2d6bb28430. No blind rebuild passed: astigmatism 5-20x the real lens's (no T-S term in the merit), a flat lost-ray penalty stalled the optimiser, compose couldn't fix BFD/length with a frozen prime, weighted length traded away image quality. Also found that LensTable fails chief-ray solves on the shipped anamorphic patent lenses. New P2.T14 (engine fix) and P2.T15 (method fixes) come before the reconstruction batches. Report: `.local/tmp/m478/calibration/REPORT.md` on the networked host.
- 2026-12-06 — **P2.T14 findings (PM):** root cause confirmed — chief rays aimed at the Y-Z entrance pupil only, with an X object height from the Y focal length; now aimed per meridian (CPU + GPU header 24 words). Remaining failures were field points outside each lens's image circle (the test baked everything at a full-frame radius) and the square field grid's corners. Decided: add `#META imageCircle:` per lens and count only in-circle failures; fix stop planes placed by a negative gap (Leitz Prime 50 failed every entry); investigate the Primo 700; warm-start the 2D chief solve.
- 2026-12-06 — **Dark entries and rims (PM, from a consultant):** a field point where every ray is blocked by a rim is a valid dark entry (zero transmission), not a solver failure; the test requires zero failed and zero dark entries inside each lens's image circle. Estimated rims (Atlas, Sirui) are re-derived with `reconstruct.py::rims()` (axial bundle + ~0.4 pupil fraction at the image-circle corners, front rim capped at the product's front diameter). Summilux-C 18 rims are replaced with the patent's half-diameter column.
- 2026-12-06 — **Summilux-C 18 (user):** its printed S6 asphere is non-physical (TIR past ~32°, nothing traces past ~10 mm image height). Refit S6's outer zone with the reconstruction tool (hold the patent sag for r ≤ 20 mm; target a 28 mm circle at f/1.4 with near-zero distortion) and ship it as `confidence: reconstructed`, basis US 8,508,864 Ex 1. Done after P2.T15 lands.
- 2026-12-06 — **P2.T14 (PM):** committed 8fbd921222, gate pending. Dark entries are excluded from lookup blends and render as no light on every path (BokehKernel::fromTraced). `#META frame: WxH` added; the test checks failed entries over the image circle and dark entries inside the rated frame (circle when no frame). Cooke's circle set to its patent format (27.8 mm). Atlas/Sirui rims re-derived and cut back to pass edge thickness. Frames for Sirui's width, Scorpiolens and Isco come from standard formats and need a source check.
- 2026-12-06 — **P2.T15 (PM):** done in c4e491430c; pytest 10 passed + calibration skipped by default. Calibration: both optimise rebuilds pass `--check` (Cooke 40, Master Anamorphic 50); both compose rebuilds fail (Cooke: a two-group Hypergonar can't hold a 62.8° horizontal field; Master Anamorphic misses by one spot, 0.0635 vs 0.06 mm). Accepted as is: compose is a starting topology, not a finished method — P2.T8 composes then frees the whole lens in optimise mode, and nothing ships unless `--check` passes. Bokeh rim does not follow the seed (the full-pupil spot merit rebalances spherical); consistent with the user's specs-only decision. One spec run takes 35-75 min on this host's 4 cores.
- 2026-12-06 — **P2.T14 gate green (PM):** 8fbd921222, build + Optics/LensTable/ZDefocus/Bokeh tests + lens-browser GUI check.
- 2026-12-06 — **Reconstruction compute (user):** run the reconstruction specs in parallel on one rented many-core CPU cloud VM rather than serially on this host. Specs are written and smoke-tested locally (short evaluation caps), then the full runs go to the VM; outputs come back as `.zmx` and must pass `--check` before they ship.
- 2026-12-06 — **Summilux-C 18 S32 (user):** the patent prints S32's 12th-order term +0.1305e-16 (transcription verified digit for digit), giving 1.15 mm marginal error at f/1.4; flipping its sign gives a ±0.02 mm fan. Correct it as a presumed misprint alongside the S6 outer-zone refit; basis "US 8,508,864 Ex 1 (S32 E sign corrected, S6 outer zone refitted)", shipped as a reconstruction.
- 2026-12-06 — **Reconstruction VM round 1 (PM):** 91 specs on an 80-core VM (instance destroyed after the run); 47 pass `--check`, 44 fail; longest spec 16.5 min. Results in `.local/vast/runs/cloud-gpu-m478-20261206T123450Z/` on the networked host.
- 2026-12-06 — **Round-1 bake holds (PM):** five round-1 reconstructions passed `--check` but failed the engine bake inside imageCircle/2. Engine fix f951adc0d9 (chief solve continues outward from the last solved object point; a fit with too few grid rays re-grids over the lit rays' box); all 71 bundled lenses unchanged and round-lens hashes identical. Orion-style 40mm now passes and shipped in 0bcc7023d1 (72 checked lenses). Kowa Prominar 40, LOMO 35BAS10-1, Panavision C40 and Technovision 32 stay held: a brute-force probe finds no light at the failing x fields (x coverage ends at about 0.82–0.95 of the stated circle radius), so they need a re-run that requires coverage to the image circle; Technovision also has 20 dark entries just inside the frame corner.
- 2026-12-23 — **Round 2 re-run (PM):** the first round-2 VM run lost every result when its connection dropped on 2026-12-06. The feature branch was merged in (7b2e54e89e, a merge rather than a rebase because the 21 commits conflicted repeatedly). 100b18c07a makes the merit and `--check` require light to the edge of the image circle and the frame corner, which reproduces the four held failures; a stated circle larger than the frame diagonal ships as the diagonal. Round 2 is now 49 specs, run detached with results copied back every few minutes.
- 2026-12-24 — **Reconstruction round 2 (PM):** 7 of 48 finished specs pass (Proteus 45 and 60, Nanomorph 35, K35 85, Remus 65, Cooke 100, Venus 75); the VM was stopped with one spec left. Main cause: the corner rims were sized for 0.7 of the pupil when the check needs about 0.14, which forced negative edge thickness. Fix, then round 3 restarts from the better earlier outputs instead of from seeds. Results in `.local/tmp/m478/vm/round2-final`, diagnosis in `.local/tmp/m478/vm/round2-diagnosis.md` on the networked host.
- 2026-12-24 — **Merge gate (PM):** run 51496740466 on 7b2e54e89e: one real failure, `LensTraceSweepWideOpen` (fisheye10, iou 0.893 against 0.9), and `Bundled/OpticsPatentLens` timed out before passing on retry. Both being fixed.
- 2026-12-24 — **Sweep reference (PM):** fisheye10 at half field used to fail its chief rays, so the sweep test skipped it; per-meridian aiming (8fbd921222) traces it. The test's 283² reference was too coarse for it (0.859 against an 800² trace, where the table scores 0.959), so the reference is now 400² with the 0.9 floor unchanged. The patent lens bakes are split into eight ctest shards (30c5d884ea).
- 2026-12-24 — **Tool fixes before round 3 (PM):** c001c4aca1 sizes corner rims for the bundle `--check` needs, makes the coverage search robust (it had called round-2 Panavision C40 short when it is not; C40 now passes), and lets a spec restart from an earlier output. Round 3 is 11 specs started from the better earlier outputs.
- 2026-12-24 — **Seven round-2 lenses shipped (PM):** ff9de1445b adds Proteus 45 and 60, Nanomorph 35, K35 85, Remus 65, Cooke 100 and Venus 75 (79 patent and reconstructed lenses). Laowa reconstructions go under the existing "Venus Laowa" vendor. Panavision C40 is held: 20 failed chief-ray entries exactly on the image-circle edge in the engine bake.
- 2026-12-24 — **Reconstruction round 3 (PM):** 2 of 11 pass (Kowa Prominar 40, Venus 50), engine bake pending; VM destroyed, results in `.local/tmp/m478/vm/round3` on the networked host. LOMO 35BAS10-1 misses only by 0.012 mm of coverage. Mercury 36, Saturn 35, Venus 35 and Technovision 32 end 2.1 to 2.6 mm short of the image-circle edge, so no blur limit admits them. No round 4 planned.
- 2026-12-24 — **Venus 50 shipped, Kowa 40 and C40 held (PM):** fd004fbca9 (80 patent and reconstructed lenses). Both held lenses reach the image-circle edge, but the engine's x-axis object-height search in LensTable.cpp gives up after 20 iterations at about 13.7 of 14.4 mm. Fix: walk the symmetric chief ray out from the last solved one, as chief2 already does.
- 2026-12-24 — **Quality limits (user: yes to all):** (1) the 2.5x-the-seed blur limit applies only above 0.045 mm; (2) fast vintage spherical lenses may have 0.08 mm of blur instead of 0.06 mm; (3) anamorphics and the Panchro Classic may have 0.075 mm at the edge of the field; (4) a reconstruction that still fails after round 3 is dropped, although the approved list has it. This replaces "every approved lens ships" in the gate.
- 2026-12-24 — **LOMO 35BAS10-1 (PM):** passes `--check` with no limit loosened after a restart that scored the real image end; engine bake pending. The coverage figure the tool prints is a softened score, not millimetres (this lens was 0.25 mm short when it read 0.012).
- 2026-12-24 — **Chief-ray walk-out (PM):** c0eb3a53ca fixes the CPU search in LensTable.cpp and ships Kowa Prominar 40 and Panavision C40 (82 patent and reconstructed lenses). Across 31 other lenses nothing newly fails; entries move within the search's stopping tolerance. fisheye10 now solves 0.7 of the field (87.7 degrees), which is fully vignetted, so its outer field goes dark instead of repeating the 0.6 bokeh. lenstable.slang has its own search and still needs the same change.
- 2026-12-24 — **Limits applied (PM):** 048658f28d. 13 more reconstructions pass: Cooke Anamorphic/i 32 and 50 and full-frame 40 and 50, Speed Panchro 32, Panchro Classic 32, Helios 40, K35 35 and 55, Super Speed Mk1 35, Remus 100, LOMO 35NAS4 75 and 35BAS10-1; engine bakes pending. Dropped (25): Mercury 36 and 95, Great Joy 50, Cooke Anamorphic/i 75 and full-frame 75 and 100, Panchro Classic 25, K35 18, Tair-11 133, OKS Tair 150, 200 and 300, Nanomorph 50 and 65, Proteus 35, LOMO 35BAS13-1 300 and 35BAS36 35, Saturn 35, Venus 35, Technovision 32, Master Anamorphic 35, 60, 75 and 100, Super Speed Mk2 18. The Summilux-C 18 keeps its patent design; the refit is dropped.
- 2026-12-24 — **Reconstruction batches closed (PM):** c07500254a ships all 13; 95 patent and reconstructed lenses, every CPU bake clean. The `Bundled2` bake shard could exceed its 1200 s limit in debug, mostly because Nanomorph 35 takes 175 s to bake against a median near 36 s; going to 12 shards, and that lens is being looked at.
- 2026-12-24 — **GPU bake matches (PM):** 26f4d18b36 ports the walk-out to lenstable.slang; on lavapipe, chief-ray object points are bit-identical to the CPU for both 40mm lenses, digiprime-5 and fisheye10. The aim tolerance goes from 1e-4 to 1e-6 mm in both, because stopping points inside the old one broke parity limits. fisheye10 at 87.7 degrees: 0 of 52,284 rays clear the rims, light ends at 76 degrees, so its dark outer field is right.
- 2026-12-24 — **Docs, GUI script and Feature merge (PM):** 21a5e51909 adds the generated lens table, `Tests/gui/m478_patent_lenses.py` (syntax-checked only so far) and twelve bake shards; 2a0e9bafc7 merges F13 - ZDefocus Rework's branch in. The RADV parity check needs an AMD GPU; the networked host has only Intel, so it goes to the user's GPU host.
- 2026-12-24 — **PR and gate (PM):** draft PR #794 into `feature/f13-zdefocus-rework`; gate run 51599969592 on d0b3c049fb (fast, tests, AppImage, three lens GUI scripts). Review by Claude opus, Codex being out of quota until 2026-12-26.
- 2026-12-24 — **Slow Nanomorph bake (PM):** 210 of 248 CPU-seconds go to 120 field entries outside the image circle that can never be solved. A user would feel it: about 85 s on two cores at ZDefocus defaults, again after each focus, f-stop, focal length or film-back change, and the GPU path likely doesn't avoid it. Fix in progress: stop a chief-ray walk once its step is under 1/256, on CPU and GPU; kernels stay bit-identical for that lens.
- 2026-12-24 — **Review round 1 (PM):** 12 findings (1 major, 9 minor, 2 nits) on PR #794. Seven fixed in c941d1e4f5: the GUI check, curved image surfaces in user files, the sources of every reconstruction (about 40 shipped ones now also name their starting design), and the browser label. The five in LensTable.cpp and its GPU tests follow the walk-out speed fix. Gate run 51599969592 cancelled while queued.
- 2026-12-24 — **Bake speed (PM):** fc96f0292a stops a chief-ray walk once its step is under 1/256, on CPU and GPU. Draft bakes at two cores: Nanomorph 35 from 256 to 94 CPU-seconds, all 38 anamorphics from 2085 to 1816, the next slowest about 58. No entry inside an image circle changed status; GPU parity holds on lavapipe.
- 2026-12-24 — **Review round closed (PM):** 52ddf5a20a. Eleven of 12 findings fixed. Declined: fading the light between lit and dark field entries. Traced light really does stop almost at once (0.006 at 0.62 of the field radius on fisheye10, where the fade would give 0.14), and no renderer reads that energy. Parity tests now fail if the GPU did not solve the points itself. Full gate: run 51618405183.
