# M1156 - Patent Lens Corrections

Three cinema lenses transcribed from patents do not focus, and a fourth, reconstructed one does not cover its rated frame. Correct them, or drop those that can't be corrected. Also fix a ray start bug found in the same checks.

Found during M1100 - Correct Four Lens Files (2026-12-29), confirmed with Natron's own tracer: on axis, d line, refocused, area-weighted RMS spot.

| Lens (`tools/optics/patent-lenses`) | Full aperture | Two stops down | Healthy neighbour |
|---|---|---|---|
| `Leica/summilux-c-18mm-t1.4` | 4.98 mm | 6.77 mm | summilux-c-100mm 0.0009 |
| `Zeiss/master-prime-65mm-t1.3` | 1.46 mm | 0.037 mm | master-prime-50mm 0.0036 |
| `Zeiss/master-prime-75mm-t1.3` | 0.85 mm | 0.092 mm | |

- **75mm:** negating the asphere terms on SURF 14 gives 0.020 mm (0.0013 two stops down): their sign is very likely wrong.
- **18mm:** the front asphere (SURF 6) is at fault. Zeroing its terms gives 0.175 mm, negating them 0.187 mm. Sign or individual terms; no variant tried cures it.
- **65mm:** unexplained. Terms as filed, off and negated give 1.46, 0.76 and 3.12 mm. The radius fix suggested in the file's note (-43.755) gives 1.38 mm.
- **Sources:** US 8,508,864 (18mm), US 2007/0236805 (65mm and 75mm). Change a file only when both the patent and a trace support it.
- **Guard:** M478 - Cinema And Vintage Lens Prescriptions checked coverage and focal length, not focus. Add an on-axis spot check over all patent and reconstructed lenses to `OpticsPatentLenses_Test.cpp`, with a limit that allows for real designs that are soft on purpose.
- **Reach:** the files are on main (M1150 - Cinema And Anamorphic Lenses On Main) and on `feature/f13-zdefocus-rework`.

**Cooke 40mm coverage** (natron-executor-6, 2026-12-28): `Cooke/anamorphic-i-ff-40mm-t2.3`, reconstructed in M478 - Cinema And Vintage Lens Prescriptions, covers only about 17.2 mm of its 18 mm full-frame half-width along x (0.956), at 5 m and near infinity (801² ray grid). Redo the reconstruction or correct its data so that it reaches its rated frame, then drop its `kCoverageShortfalls` entry (x 0.95) in `OpticsPatentLenses_Test.cpp`.

**Rays starting behind a concave front surface:** `TraceSystem::rayAtFrontSurface` (`Engine/Optics/Trace.cpp` ~489) probes from z = -1. On a lens whose concave front surface sags more than 1 mm (such as Atlas Mercury 138), rays near the pupil edge start behind the surface and come out invalid. Start the probe ahead of the surface's largest sag, test it on such a lens, and check whether the flare grids that use it change.

## Scope

**In:**
- The four lens files above, the regenerated lens archive, an on-axis focus check over every patent and reconstructed lens, and the ray start fix.

**Out:**
- The four bundled lenses with misfiled asphere powers: M1100 - Correct Four Lens Files.
- LensFlare's biconic surfaces: M1151 - LensFlare Biconic Surfaces.

**Edge cases:**
- A lens whose patent can't be read or doesn't settle the fault is dropped, not guessed at. Say so in its place in `CANDIDATES.md` and the PR body.
- M1100 regenerates the same binary archive on F13 - ZDefocus Rework's branch. Resolve that conflict by running the converter again, never by picking a side.

## Phase 1156.1: Lens data

- [ ] M1156.P1.T1 — Correct or drop the three unfocused transcriptions
  - files: `tools/optics/patent-lenses/Leica/summilux-c-18mm-t1.4.zmx`, `tools/optics/patent-lenses/Zeiss/master-prime-65mm-t1.3.zmx`, `tools/optics/patent-lenses/Zeiss/master-prime-75mm-t1.3.zmx`, `tools/optics/patent-lenses/CANDIDATES.md`, `Gui/Resources/Optics/lenses.zmx.gz` (by `tools/optics/convert_lenses.py`)
  - approach: compare each file with its patent table (US 8,508,864; US 2007/0236805), starting with the asphere signs and exponents named above. Change a value only where the patent and a trace agree.
  - verify: on-axis refocused RMS spot in line with the healthy neighbours above; the converter's own checks pass, and two runs give the same archive.
  - size: L
- [ ] M1156.P1.T2 — Cooke 40mm reaches its rated frame
  - files: `tools/optics/reconstruct/` (its spec under `specs/Cooke/`, `reconstruct.py` only if needed), `tools/optics/patent-lenses/Cooke/anamorphic-i-ff-40mm-t2.3.zmx`, `Gui/Resources/Optics/lenses.zmx.gz`, `Tests/Native/OpticsPatentLenses_Test.cpp` (`kCoverageShortfalls`, 51)
  - approach: find the surface that clips along x and rerun the reconstruction with full-frame coverage as a constraint, keeping focal length, squeeze and T-stop within the test's limits. Remove the shortfall entry.
  - verify: `OpticsPatentLenses` passes without the entry.
  - size: L
  - depends: M1156.P1.T1 (same archive)

## Phase 1156.2: Checks and ray start

- [ ] M1156.P2.T1 — On-axis focus check for every patent and reconstructed lens
  - files: `Tests/Native/OpticsPatentLenses_Test.cpp`
  - approach: add a `TEST_P` beside `FocusesAtFiveMetres` (248) that measures the d-line, refocused, area-weighted RMS spot at full aperture and two stops down. Set the limits from the measured spread, with a named exception for any design that is soft on purpose.
  - verify: passes on the corrected archive and fails on each of the three old files.
  - size: M
  - depends: M1156.P1.T1
- [ ] M1156.P2.T2 — Rays start ahead of a deeply curved front surface
  - files: `Engine/Optics/Trace.cpp` (`rayAtFrontSurface`, 489), `Tests/Native/OpticsTrace_Test.cpp`
  - approach: start the probe ahead of the front surface's largest sag over its semi-diameter instead of z = -1, and make sure the returned ray also starts ahead of the surface. Check the callers in the lens browser and flare code, and any GPU copy of this logic.
  - verify: a new test traces rays near the pupil edge of `mercury-style-138mm-t2.6` as valid; the flare tests pass, and any changed golden is explained in the PR.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests` green, including OpticsPatentLenses, OpticsTrace and the lens flare tests; PR CI green. No UAT.
