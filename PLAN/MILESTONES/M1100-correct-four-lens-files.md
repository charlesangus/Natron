# M1100 - Correct Four Lens Files

Four bundled lenses render as designed, because 13 aspheric surfaces get their terms back at the right powers.

- **Fault:** consecutive terms r^3, r^4, r^5 were filed as even terms r^4, r^6, r^8, so r^(2i) should be r^(i+1). The parser reads the files as documented.
- **Patents named in the files:** Sigma 12-24 F4 DG HSM A (JP 2018-045097 ex. 2), Sigma 14-24 F2.8 DG HSM Art (JP 2018-189733 ex. 1), Sigma 14-24 F2.8 DG DN A (JP 2020-042221 ex. 1), Zeiss Touit 2.8 50M (JP 2015-161792 ex. 1).
- **Evidence (independent tracer, RMS spot in mm at the filed image plane):** on axis 2.4-3.3 to 0.006, 13.7-17.2 to 0.009, 2.1-2.2 to 0.009, 1.40-1.43 to 0.005; at 10 degrees after correction 0.006, 0.009, 0.010, 0.020. Leaving any one of a Sigma's four surfaces as filed gives 0.07 mm or more on axis.

## Scope

**In:**
- A named correction in `tools/optics/convert_lenses.py` for Sigma 12-24mm F4 DG HSM A (S5, S6, S27, S28), Sigma 14-24mm F2.8 DG HSM Art (S5, S6, S28, S29), Sigma 14-24mm F2.8 DG DN A (S5, S6, S31, S32) and Zeiss Touit 2.8 50M (S7), and the regenerated archive.
- A spot-size test over every lens with extended aspheres, and a refused limit of 0.

**Out:**
- Any other lens or surface, including S1 of the 14-24mm DG DN A.
- Changes to the parser, tracers, GPU code or `check_lenses.cpp`.
- Correcting individual digits. Reporting the fault upstream (user's call).

**Edge cases:**
- `XDAT 3` (r^1) is left out and reads as 0; the tracer refuses a non-zero r^1.
- `XDAT 1` must rise by 1, or the parser drops the last term.
- `XDAT 2` (normalisation radius) is 1 on all 13 surfaces; stop if it is not.
- A corrected lens that also has an alias stops the converter, since the alias would keep the fault.

## Phase 1100.1: Correct the data and guard it

- [x] M1100.P1.T1 — Correct the 13 surfaces in the converter and regenerate the lens archive
  - files: `tools/optics/convert_lenses.py`, `Gui/Resources/Optics/lenses.zmx.gz`, `Gui/Resources/Optics/README.md`, `Gui/Resources/Optics/LICENSE-OpticsDatabase.txt`
  - approach: Add a table of lens id to surface numbers, with a comment giving the fault. For each surface set `TYPE XOSPHERE`, renumber every `XDAT` n >= 3 to n+1 and add 1 to the count in `XDAT 1`; leave all other text alone. Stop with an error if a lens or surface is missing, is not `XASPHERE`, has `XDAT 2` other than 1, or if another id shares its `#SOURCE`. In `main()` keep the first `check()` on the uncorrected lenses, so the faithful-copy check still covers them. Apply the corrections after exclusions and before the final `archive()`. The final `check()` must then report exactly the four corrected ids, each with a reason starting "parses differently from the original: surface"; anything more or fewer is an error. A clean upstream checkout at the pinned commit is in the main checkout at `build/optics-db/src`. Put `check_lenses` and scratch files in `.local/tmp`. Add a "Corrections" section to the README, amend its "parse differently ... left out" sentence, and add one line to the licence note saying four lenses are corrected.
  - verify: Before editing, the converter reproduces the committed archive byte for byte. After it, two runs are byte-identical and still report 987 of 1,041 lenses. A diff of the decompressed archives touches only the 13 surfaces: 13 `TYPE` lines, 13 counts, and renumbered `XDAT` lines with unchanged coefficients.
  - size: M
- [x] M1100.P1.T2 — Test that bundled lenses with extended aspheres focus, and allow no refusals
  - files: `Tests/Native/OpticsTrace_Test.cpp`
  - approach: Add `TEST(OpticsTrace, BundledExtendedAspheresFocus)`. For every archive lens with an `ExtendedAsphere` or `ExtendedOddAsphere` surface (expect at least 70), trace 1000 on-axis parallel rays at heights spread evenly over the front semi-diameter. Keep rays that are valid, inside the stop and have `rrel <= 1`; require at least 20. Weight by height, refocus by least squares, and expect an RMS spot below 0.05 mm, naming the lens on failure. For the four corrected lenses also expect a refocused spot below 0.05 mm at 10 degrees, aimed with `aimAtStopCentre()`: on axis alone, a wrong remap of S1 on the 14-24mm DG DN A passes. In `EveryBundledLensTracesAsInDoublePrecision` change `EXPECT_LE(refused, 4)` to `EXPECT_EQ(refused, 0)` and remove its comment; do not loosen its other limits.
  - verify: a standalone build of the CPU optics tests passes both tests, then the gate does, with 0 refused.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --ctest-regex '^(OpticsTrace|OpticsTraceDelta|OpticsZemax|OpticsDatabase|OpticsParaxial|OpticsPatentLenses|LensTable|LensTrace)$'` passes with 0 refused lenses, then the PR's full CI is green.

## Decisions

- 2026-12-26 — **Order (user):** natron-executor-networked-1 picks this up right after M1057 - Faster Anamorphic Lens Tables. Member of F13 - ZDefocus Rework (PM), whose branch holds the aspheric fix it needs.
- 2026-12-29 — **Trace evidence is enough:** sharpness on and off axis supports the powers and rules out gross digit errors. The patent texts are not available here, so a small slip in a high-order digit stays unchecked.
- 2026-12-29 — **Branch:** starts from b56c32c009, the merge of main (with M1150 - Cinema And Anamorphic Lenses On Main) into the Feature branch.
- 2026-12-29 — **Implemented in 4efa3b4eba** (`milestone/m1100-correct-four-lens-files`). 45 of 45 tests in `OpticsTrace_Test.cpp` pass in a standalone build, 0 of 1,058 lenses refused. The worst landing error in `EveryBundledLensTracesAsInDoublePrecision` is 8.4e-5 mm against a limit of 1e-4 (`Zeiss/super-speed-mk1-35mm-t1.4`).
- 2026-12-29 — **Gate:** one filtered remote gate on 1f7bf95031 covers the merge of main (b56c32c009) and this milestone; the full PR CI follows. The first gate (run 52628176761) lost its runner and proved nothing.
- 2026-12-29 — **Review round 1** (Claude; the Codex sandbox does not work on this host): 1 major, 1 minor, 1 nit, all fixed in 1f7bf95031. The oblique check runs at 20 degrees with a 0.01 mm limit for the Sigmas, and the converter pins a hash of the corrected surfaces.
- 2026-12-30 — **Merged** as abdd22719e (PR #880) into `feature/f13-zdefocus-rework`; gate run 52639557563 passed 324 of 324 and PR CI run 52662825529 is green. Main (afbce13281) was then merged into the Feature branch as 9c40a4bc77, cleanly; no build has run on that merge.
