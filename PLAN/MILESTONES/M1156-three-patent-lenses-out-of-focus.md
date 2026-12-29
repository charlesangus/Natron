# M1156 - Three Patent Lenses Out Of Focus

Three cinema lenses transcribed from patents do not focus. Correct the transcriptions so that they are sharp, or drop them.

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
