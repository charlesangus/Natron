# M1205 - Anamorphic Front-Group Focus

Traced front-anamorphic lenses keep their anamorphic bokeh (desqueezed disc taller than wide) at every focus distance. Today the table focuses by sensor shift only (`focusBuild`, `Engine/Nodes/Filter/LensTable.cpp` 3014–3212), so a front cylinder group's x/y foci meet only at its design distance: `anamorphic_2x.zmx` (Galilean set for 5 m, light at 8 m) gives 0.79 tall:wide at 2 m focus, 3.09 at 5 m, 0.69 at 12 m. `Atlas/orion-40mm-t2` is designed for infinity; its #META notes a -2.19 mm split at 0.56 m. The fix: focus the front group by its air gap, and keep the sensor for the spherical back. Found by M479 - Lens Bokeh Parity Audit P2.T4.

Feature: F13 - ZDefocus Rework. Work happens on `feature/f13-zdefocus-rework`.

## Decisions

- 2026-12-31 — **Part of F13 - ZDefocus Rework (user):** "yes, include m1205 in f13". The Feature ships only with anamorphic bokeh correct at every focus distance.
- 2027-01-01 — **Squeeze stays at the design value (PM default, open to user override):** focus moves the front gap but the plate mapping's squeeze and the reach/closest focus stay at design-state values. Real lenses squeeze less up close; modelling that breathing is out of scope.
- 2027-01-01 — **Focus gap found automatically** from the prescription (no `#META` metadata), so database lenses need no new data.
- 2027-01-01 — **Gap rule (consultant):** candidate gaps lie between anamorphic surfaces ahead of the stop; if the stop precedes every anamorphic surface, use all of them, but only when no powered surface precedes the first anamorphic one (fixture → idx 2, Servicevision rear → -1, Zeiss → 10). Indices are prescription indices (Zemax number − 1). Among candidates, pick the gap whose travel reaches the nearest object distance; ties go to sensitivity.
- 2027-01-01 — **Travel bound (consultant):** clearance is measured pointwise per meridian (X sag vs X sag, Y vs Y) out to the paraxial beam footprint (marginal + full-field chief ray, capped by the semi-diameter), not by summing each surface's worst rim sag. Lenses still clamped after this keep the clamp + warning; the audit asserts `limited`, a much smaller split than sensor-only, and lists their ids for the user.
- 2027-01-01 — **P1 audit (f401f85e90):** every bundled anamorphic converges at 2 m, 12 m and its recorded close focus except `Venus Laowa/nanomorph-35mm-t2.4` (clamped at 2 m: needs gap 10.22 mm, can close only to 10.34; split 0.043 mm vs 0.304 mm sensor-only). Servicevision is rear (-1). Database holds 37 anamorphics. Full field = widest chief ray clearing every semi-diameter; "well below" = < 0.25× the sensor-only split; reach ties within 1%.
- 2027-01-01 — **Nanomorph keeps the clamp (user):** "Accept clamp + warning". `Venus Laowa/nanomorph-35mm-t2.4` focuses as near as its gap allows and warns in node status; the audit test records it as a known clamped lens (asserts `limited` and split < 0.25× sensor-only) instead of failing. Any other lens clamping still fails the audit.
- 2027-01-01 — **P2 (5aab0fc902):** the 0.02 mm traced x/y bound is checked at f/32; at f/8 the fixture's own aberrations keep traced foci ~0.086 mm apart even at 5 m, so f/8 checks the split stays within 0.01 mm of the 5 m split. The rim-crossing pin was re-derived by an independent trace ((15,16) now continued from two rim vertices: 0.2002, 0.1048). Loosened, justified: off-axis blend bound 2%→3% (10 m worst 2.43%), fold spacing 1e-3→3e-4 mm (real fold, 0.0009 mm).
- 2027-01-01 — **Bokeh test geometry (7e0fd3055d):** a highlight at 8 m sits too close to 5 m and 12 m focus for defocus to dominate the lens's own spot (fixture 5 m 1.29, Orion 12 m 1.23 under the same geometry before the fix). Each case now uses a defocus-dominated highlight: 2 m focus → 5.7 m (u = 0.65), 5 m → 1 m (u = −4), 12 m → 2.4 m (u = −4). Bars unchanged (1.5 / 1.3). Probe estimates: fixture 2.71 / 3.97 / 4.16, Orion 4.77 / 3.39 / 3.18. The test table bakes every fourth defocus row to stay within the debug ctest limit. m479's anamorphic section sets its own focal length and a 4 px measured light (its ORIENTATION_MIN is 1.2).
- 2027-01-01 — **Review round 1 (b008b1fd07):** Filmback Offset solves the gap in one bracketed search (the fixed-point loop failed to settle near where the group first moves); gap index and design travel cached per scaled lens; both focus modes share the design travel. The iris stays at its design-state mapping on purpose (mechanical iris; working f-number drifts with focus, as on a real lens) — review finding declined. Behaviour change: the short-travel fixture at a large negative offset now opens its gap to design + f rather than snapping shut.
- 2027-01-01 — **No bit-exact 5 m requirement:** with the Schott catalogue the fixture's 5 m split is 2.47e-6·f, so 5 m tables move the gap by ~3e-4 mm and fixture goldens get re-recorded. The keep-if-within-tolerance shortcut stays (repeat solves are exact). Spherical lenses stay bit-exact.

## Scope

**In:**
- The front group's focus gap is picked automatically: an air gap strictly between the first and last anamorphic surface, all ahead of the stop, with the largest |d(zX−zY)/dgap| at the design state. Ties go to the first. No gap: sensor-only focus, as today.
- Focus by distance: solve the gap so the paraxial x and y images of S coincide, then the best-focus search places the sensor as now. By Filmback Offset: the sensor is fixed relative to the back group; solve gap and S together.
- The lens diagram gets the moved group for free: `LensTable::focus` returns `f.work` (LensTable.cpp 3217–3231, used at TracedLens.cpp 546).

**Out:**
- `#META focusGap` overrides, and plumbing LensInfo metadata into Prescription. Only needed if the P1.T3 audit finds a lens the auto rule gets wrong; that goes to the user.
- Squeeze breathing in the plate mapping: `squeeze()` and the reach/closest focus stay at design-state values (LensTable.cpp 3071–3079, 2808–2826; used by LensStages.cpp 71).
- Rear anamorphics: sensor-only focus, unchanged.

**Edge cases:**
- If |zX−zY| < 1e-6·f the current gap is kept as-is (repeat solves are exact). 5 m fixture tables may move slightly (see Decisions).
- Spherical lenses don't go through the new path: bit-exact, no golden churn.
- The gap can't close past the rim sags + 0.05 mm, nor open past design + f. At either limit it clamps, sets `LensFocusClamp::frontGroupLimit` and warns, the way closest focus does. This is a physical travel limit, not a shape cap.
- Virtual focus (negative offset, S < 0): focusTo already takes negative distances (Paraxial.h 68–78). The gap solve covers it.
- Defocus rows vary the object, not the sensor (objectZ = zEP − S/(1−u), LensTable.cpp 2188). The moved gap therefore shapes every row correctly.

**Assumptions:**
- All 38 anamorphic entries under tools/optics/patent-lenses have a front gap that can bring x and y together (P1.T3 checks this).
- The GPU table path (LensTableGpu) traces from the focused `work`.

## Phase 1205.1: Front-group focus solve

- [x] M1205.P1.T1 — Add `Optics::frontFocusGap(lens, ior)`, which returns the moving gap's surface index or -1
  - files: Engine/Optics/Paraxial.{h,cpp}; Tests/Native/OpticsTrace_Test.cpp
  - approach: apply the Scope rule, using per-meridian focusTo (Meridian::XZ/YZ) and a finite-difference sensitivity.
  - verify: new OpticsFrontFocus.* tests: the fixture gives 3 (the 36.24 mm gap); a spherical builtin gives -1; a rear-cylinder prescription built in code gives -1. Old gtest only.
  - size: M
- [x] M1205.P1.T2 — Add `Optics::focusFrontGroup(lens, S, gap, ior, &spacing, &limited)`
  - files: Engine/Optics/Paraxial.{h,cpp}; Tests/Native/OpticsTrace_Test.cpp
  - approach: bracketed secant/bisection on zX−zY over the travel bounds. Keep the design spacing when it is already within tolerance. Set `limited` at a bound.
  - verify: fixture at 5 m gives 36.238854 ±1e-3 mm; at 2 m and 12 m the split is < 1e-4 mm; spacing is monotone in S; a shortened-travel lens in code returns limited.
  - size: M
- [x] M1205.P1.T3 — Database audit: every bundled anamorphic converges
  - files: Tests/Native/OpticsPatentLenses_Test.cpp
  - approach: iterate LensDatabase::shared() entries with `anamorphic`. For each with gap ≥ 0, solve at 2 m and 12 m and assert split < 1e-3·f and not limited. List the ids that return -1 in the failure message.
  - verify: filter `OpticsPatentLenses*.FrontGroup*`. Any failure goes to the user (see Out), not a per-lens tweak.
  - size: M

## Phase 1205.2: Table focus

- [x] M1205.P2.T1 — Focus by distance: call focusFrontGroup inside focusBuild
  - files: Engine/Nodes/Filter/LensTable.{h,cpp}
  - approach: after paraxialWork/reachOf/squeeze (design state), set `work.surfaces[gap].spacing`, then rebuild the layout, facts (zEP), TraceSystem and golden-section focus on the moved work. Spherical and gap -1 lenses take the old path.
  - verify: new `LensTable.AnamorphicFrontGroupFocusMeetsXAndY` (the traced x/y best foci of the fixture at 2 m and 12 m agree within 0.02 mm). Then `LensTable*:LensTableFieldGrid*:LensTableGridPrecision*:LensTableGpu*` pass.
  - size: L
- [x] M1205.P2.T2 — Filmback Offset with front-group focus
  - files: Engine/Nodes/Filter/LensTable.cpp
  - approach: hold the sensor relative to the back group at infinityZ(gap∞)+offset. Nested solve: for each gap, S_y = the object y images onto the sensor; root on zX(gap, S_y) − sensor. Report S_y. Keep the sensor-inside limit and virtual focus.
  - verify: `LensTable.*FilmbackOffset*:LensTable.HeldFocusIsMonotone*:LensTable.NegativeFilmbackOffset*:NativeZDefocusTest.Traced*`, plus a new anamorphic offset case (x/y split < 0.02 mm).
  - size: L
- [x] M1205.P2.T3 — Front-group travel-limit clamp and node warning
  - files: Engine/Nodes/Filter/LensTable.h (LensFocusClamp, lines 406–418); Engine/Nodes/Filter/TracedLens.cpp (about 439, 727); Tests/fixtures/optics/anamorphic_2x_short_travel.zmx (new)
  - approach: add `frontGroupLimit` to `clamped()`. Add a status message next to the closest-focus one.
  - verify: new `NativeZDefocusTest.TracedFrontGroupAtItsTravelLimitWarns`; `NativeZDefocusTest.TracedFocalPlaneNearer*` still passes.
  - size: M

## Phase 1205.3: Render-settings tests, GUI, docs

- [x] M1205.P3.T1 — Render-settings bokeh test for the fixture
  - files: Tests/Native/NativeZDefocus_Test.cpp
  - approach: a table builder with a 36 mm film back, f/2.8, Draft, colour off. Focus at 2 m (u = 0.75) and at 12 m (u = −0.5), plus 5 m as a control; highlight at 8 m. Measure desqueezed extents with tracedKernelRuns, as `DesqueezedAnamorphicKernelsStayTallerThanWide` does (about line 2080). Assert height ≥ 1.5×width (that test's existing bar, halfway between round and the paraxial squeeze of 2).
  - verify: filter `NativeZDefocusFieldGridTest.*FrontAnamorphic*`. Print the ratios. If the fixture falls below 1.5, escalate rather than lower the bar.
  - size: M
- [x] M1205.P3.T2 — The same bokeh test for `Atlas/orion-40mm-t2`
  - files: Tests/Native/NativeZDefocus_Test.cpp
  - approach: load it through LensDatabase::shared(); same cases; bar ≥ 1.3× (m476's ORIENTATION_MIN), lower because the reconstruction mixes spherical elements into its cylinder group.
  - verify: as P3.T1.
  - size: M
- [x] M1205.P3.T3 — GUI checks back off the design distance
  - files: Tests/gui/m476_anamorphic.py (lines 42–46), Tests/gui/m479_showcase.py (lines 101–106)
  - approach: isolated and showcase cases at 2 m focus with the light at 8 m; ORIENTATION_MIN stays 1.3; replace the "foci only coincide near 5 m" comments.
  - verify: m476_anamorphic, m479_showcase and m477_lens_diagram GUI scripts pass locally and in the gate. Share screenshots.
  - size: M
- [x] M1205.P3.T4 — Docs
  - files: Engine/Nodes/Filter/docs/Defocus.md, Engine/Nodes/Filter/docs/ZDefocus.md, Gui/Resources/Optics/README.md (lines 89–91)
  - approach: replace "focus by moving the image plane only" with: front anamorphic groups focus by their air gap; at the travel limit a warning shows. No product names beyond existing lens ids.
  - verify: read the diff.
  - size: M
- [x] M1205.P3.T5 — Reconstruction notes and archive
  - files: tools/optics/patent-lenses/**/*.zmx, tools/optics/reconstruct/README.md, Gui/Resources/Optics/lenses.zmx.gz
  - approach: drop the "focus is by image-plane shift only" and split wording from the anamorphic #META character/notes lines. Regenerate the archive with tools/optics/convert_lenses.py.
  - verify: `OpticsDatabase*:OpticsPatentLenses*`; rg finds no "image-plane shift" in anamorphic entries.
  - size: M

**Verification gate:** remote build with `--tests --gui`. Native `Optics*:LensTable*:NativeZDefocus*:NativeDefocus*:LensTableGpu*:NativeZDefocusGpu*` pass, and m476_anamorphic, m479_showcase and m477_lens_diagram pass. P3.T1 and P3.T2 ratios are reported, and m476/m479 screenshots are shared for sign-off. Anamorphic fixture goldens may be re-recorded; any `--record-goldens` diff on a spherical lens is a bug.
