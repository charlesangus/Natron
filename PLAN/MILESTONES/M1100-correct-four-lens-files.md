# M1100 - Correct Four Lens Files

Four bundled lenses render badly wrong because 13 aspheric surfaces have their terms stored at the wrong powers. Fix the data so that they render as designed.

Blocked on: M1057 (its aspheric solver fix and the re-recorded goldens)

Found during M1057 - Faster Anamorphic Lens Tables (consultant, 2026-12-26). Stub: elaborate at pickup.

- **Lenses** (`Gui/Resources/Optics/lenses.zmx.gz`, all `TYPE XASPHERE`; the patents are named in the files):
  - Sigma 12-24 F4 DG HSM A: S5, S6, S27, S28 (JP 2018-045097 ex. 2)
  - Sigma 14-24 F2.8 DG HSM Art: S5, S6, S28, S29 (JP 2018-189733 ex. 1)
  - Sigma 14-24 F2.8 DG DN A: S5, S6, S31, S32 (JP 2020-042221 ex. 1); S1 is right as filed
  - Zeiss Touit 2.8 50M: S7 (JP 2015-161792 ex. 1)
- **Fault:** consecutive terms r^3, r^4, r^5 were stored as even terms r^4, r^6, r^8, so r^(2i) should be r^(i+1). The parser reads the files as documented.
- **Proof:** on-axis RMS spot with the powers corrected: 2.69 to 0.006 mm, 13.2 to 0.008, 2.49 to 0.010, 1.17 to 0.006. The other 20 lenses with extended aspheres are sharp as filed: do not remap them.
- **Fix:** on those 13 surfaces set `TYPE XOSPHERE`, move every `XDAT` n >= 3 to n+1 and add 1 to the count in `XDAT 1`, as a named correction in `tools/optics/convert_lenses.py`, then regenerate the archive. Test on-axis spot size or rim sag.
- **Effect today:** 60 to 155 of 180 table entries fail, the Touit passes about 18% of its on-axis light, and the Sigma halos reach the 2048 px clamp and run on the CPU.
- **Open:** check individual digits against the patents. Reporting it to the upstream lens database is the user's call.
- **Also:** once corrected, these four are the last bundled lenses the single-precision tracer refuses. Lower the refused limit in `EveryBundledLensTracesAsInDoublePrecision` from 4 to 0.

## Decisions

- 2026-12-26 — **Order (user):** natron-executor-networked-1 picks this up right after M1057 - Faster Anamorphic Lens Tables. Member of F13 - ZDefocus Rework (PM), whose branch holds the aspheric fix it needs.
