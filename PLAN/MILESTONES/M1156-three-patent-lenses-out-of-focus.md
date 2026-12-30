# M1156 - Patent Lens Corrections

Three cinema lenses transcribed from patents do not focus, and a fourth, reconstructed one does not cover its rated frame. Correct them, or drop those that can't be corrected. Also fix a ray start bug found in the same checks.

Stub: elaborate at pickup. Found during M1100 - Correct Four Lens Files (2026-12-29), confirmed with Natron's own tracer: on axis, d line, refocused, area-weighted RMS spot.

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
