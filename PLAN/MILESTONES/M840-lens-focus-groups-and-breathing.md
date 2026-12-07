# M840 - Lens Focus Groups And Breathing

Traced lenses focus by shifting the image plane only: `LensTable.cpp` (~1633) calls `Optics::focusTo`, which returns the paraxial image plane for the focus distance, and every surface gap stays where the infinity design put it. Real lenses focus by moving inner or floating groups (and, for front-anamorphic designs, focusing cylinders that keep X and Y focus together), so focus breathing and close-focus aberrations are not modelled, and M478 - Cinema And Vintage Lens Prescriptions' anamorphic reconstructions show an X/Y focus split at close focus as a result (their `#META notes` say so). This milestone supports multi-position focus in prescriptions, as the patent tables give it (variable gaps per focus distance, as in the Leitz Prime and Master Prime examples) and as Zemax multi-configuration files give it, in `Engine/Optics`, the bundled lens format and converter, the lens tables, and the focus control of Defocus and ZDefocus, so breathing and close-focus aberrations follow the real design. Origin: inbox entry 2026-12-06T02:19:38Z, from natron-executor-networked-1 after M478 - Cinema And Vintage Lens Prescriptions; the user asked for this follow-up on 2026-12-05. The M478 work is on `milestone/m478-cinema-and-vintage-lens-prescriptions`.

## Scope

**In:**
- A prescription model with focus positions: per focus distance, the surface gaps that change.
- Parsing them from Zemax multi-configuration `.zmx` files where the file has them, and from a header line in the patent `.zmx` files under `tools/optics/patent-lenses/`.
- Applying them in the lens table: the gaps at the requested focus distance, then the image plane for that configuration, on CPU and GPU (both read the same scaled prescription).
- Focus breathing: the effective focal length at the focus distance, so the field of view changes with focus as the design does.
- X/Y focus: an anamorphic lens with a moving front cylinder group focuses both meridians together at every position.
- Lens database and browser: a lens with focus positions is listed with its closest focus distance.
- Focus data for the M478 lenses whose source tables give gaps per focus distance.

**Out:**
- Zoom lenses (a configuration per focal length): M478 - Cinema And Vintage Lens Prescriptions excludes them, and the focus-position model here is per focus distance only.
- Redesigning reconstructed lenses to add moving groups: a reconstruction gains positions only where its source states the motion.
- Changing the bokeh table baking or the GPU kernels (M292 and `opticsTrace.slang` read a prescription, so they see the focused one unchanged).
- Auto-setting the node's focal length from the lens.

**Edge cases:**
- A lens with no focus positions behaves exactly as today (image-plane shift only): its tables are unchanged, checked by a test.
- A focus distance between listed positions interpolates the gaps; one beyond the closest listed position is held at the closest position with a message from the node (the design data does not cover nearer focus). Open question for the user: clamp, or extrapolate the gaps.
- A focus distance at infinity (or past the farthest listed position) uses the infinity gaps.
- A lens whose positions disagree about which surfaces move (a gap listed in one position only): the missing gap keeps its infinity value, and the converter warns.
- The node's focal length knob scales the prescription at the infinity position; the focused effective focal length then differs from the knob. That difference is the breathing, and the knob's value stays the infinity focal length.
- Distances are measured from the entrance pupil at infinity focus as the existing code does (`focusTo`); the patent tables give object distances from the first vertex or from the image plane, so each transcribed position records which and the converter converts.

**Assumptions:**
- Unverified: interpolating the moving gaps linearly in reciprocal focus distance matches the real lens between the 2-3 positions a patent lists; a consultant may choose a better scheme in P1.T2 (cubic through three positions) and records it in Decisions.
- Unverified: the pinned OpticsDatabase has few or no multi-configuration lens files; P1.T1 counts them first, and the patent tables are the main data source.

## Phase 840.1: Model and parser

- [ ] M840.P1.T1 — Focus positions in the prescription and the file formats
  - files: `Engine/Optics/Prescription.h` (`Prescription` ~100), `Engine/Optics/Prescription.cpp`, `Engine/Optics/ZemaxParser.cpp` (surface loop ~345-480), `Engine/Optics/ZemaxParser.h`, `Tests/Native/OpticsZemax_Test.cpp`, `Tests/fixtures/optics/` (new small fixtures)
  - approach: add `struct FocusPosition { double distanceMm; std::vector<std::pair<int, double>> spacings; }` and `std::vector<FocusPosition> focusPositions` on `Prescription` (sorted far to near; the surface gaps as `{surface index, spacing}`). First count the multi-configuration files in the pinned OpticsDatabase checkout (`tools/optics/convert_lenses.py` knows its location) and read how Zemax writes a configuration's per-surface thickness operands, then teach `ZemaxParser` to read that into positions, with the per-configuration object distance. Also parse the patent header line `#FOCUS <distanceMm> <surface>=<gap> ...` (one per position; the infinity position is the surfaces' own `DISZ`). Unknown or inconsistent lines fail with the line number, as the parser does now.
  - verify: gtest: a fixture with two configurations parses to two positions with the right gaps; a fixture with a `#FOCUS` line does the same; a file with none leaves `focusPositions` empty and parses as before; bad lines fail with a line number.
  - size: M

- [ ] M840.P1.T2 — Apply a focus position and focus the lens
  - files: `Engine/Optics/Paraxial.h`, `Engine/Optics/Paraxial.cpp` (`focusTo` ~166), `Tests/Native/OpticsTrace_Test.cpp` (or a new `Tests/Native/OpticsFocus_Test.cpp`)
  - approach: add `Prescription focusedPrescription(const Prescription& lens, double distanceMm, FocusNote* note)` returning the lens with the interpolated gaps for that distance (reciprocal-distance interpolation between the listed positions, the infinity gaps past the far end, the closest position held beyond the near end with `note->clampedToClosest` set and the closest distance given). `focusTo` then works on that prescription, unchanged for a lens with no positions. Add `paraxialFactsFocused(lens, distanceMm, ...)` returning the facts of the focused lens (its effective focal length is the breathing). An anamorphic lens is focused in both meridians: `focusTo` is asked in YZ and XZ and the function reports the difference of the two image planes.
  - verify: gtest on a synthetic two-group lens with a moving group: at each listed position the focused image plane equals the one computed by hand from that position's gaps within 1e-6 mm; between positions the gaps are the interpolation; a lens with no positions returns the same prescription bit for bit; the X and Y image planes of a lens with a moving front cylinder agree within 0.01 mm at a close position, and differ by the known amount when the cylinder is fixed.
  - size: L

## Phase 840.2: Nodes

- [ ] M840.P2.T1 — The lens table uses the focused prescription
  - files: `Engine/Nodes/Filter/LensTable.cpp` (design scaling ~1558, `focusTo` ~1633, best-focus search ~1640-1680), `Engine/Nodes/Filter/LensTable.h` (`LensTableParams` ~233, the result's closest-focus note), `Engine/Gpu/GpuLensTable.cpp` (~82, reads the same scaled `work`), `Tests/Native/NativeDefocus_Test.cpp` (~1460)
  - approach: keep scaling the design at the infinity position (`scaled(design, focal / unitFacts.effectiveFocalLength)`), then replace `work` by `focusedPrescription(work, S)` before the stop sizing, the pupil facts, the squeeze and `focusTo`, so every later read (entrance pupil, X meridian, trace system, `lastZ`) sees the moved groups. The table records the breathing (focused effective focal length over the knob's) and the clamp note for the node. The table's cache key already holds the focus distance; confirm that, and add the lens id's positions to it only if the key is built from the prescription's gaps rather than its id. A lens with no positions must produce a byte-identical table to the one before this task.
  - verify: tests in the phase's batch build: for a lens with positions, a table at 0.5 m differs from the shift-only table and its entrance pupil and focal length match `paraxialFactsFocused`; for a lens without, the table equals the previous result (golden or direct field comparison); the CPU and GPU tables for the moving-group lens agree as the existing GPU parity test requires.
  - size: L

- [ ] M840.P2.T2 — Focus control feedback in Defocus and ZDefocus
  - files: `Engine/Nodes/Filter/Defocus.cpp` (focus knob ~939, `offsetFocusDistanceMm` ~1061, table params ~1092), `Engine/Nodes/Filter/ZDefocus.cpp`, `Engine/Nodes/Filter/docs/Defocus.md`, `Engine/Nodes/Filter/docs/ZDefocus.md`, `Gui/LensBrowser.cpp` (details rows ~909)
  - approach: when the lens table reports the closest-focus clamp, the node shows an info message ("This lens focuses no nearer than <distance> m; the focus is held there.") and clears it otherwise. A read-only figure for the focused focal length shows the breathing. The browser lists "Closest Focus" for a lens with positions. Docs describe floating focus in two sentences each, with no vendor or competitor product names and no history narration.
  - verify: a GUI script `Tests/gui/m840_lens_focus.py` (new) sets a lens with positions, sets a focus nearer than its closest, and checks the message is present and clears when the focus moves out; syntax-check of the touched TUs.
  - size: M

## Phase 840.3: Data

- [ ] M840.P3.T1 — Carry focus positions through the converter, archive and database
  - files: `tools/optics/convert_lenses.py` (`SURFACE_KEYS` ~52, `collect_patents` ~267, `archive` ~293), `tools/optics/patent-lenses/README.md` (the `.zmx` header format), `Engine/Optics/LensDatabase.h` (`LensInfo` ~44), `Engine/Optics/LensDatabase.cpp`, `Tests/Native/OpticsDatabase_Test.cpp`
  - approach: the converter keeps the `#FOCUS` lines (and the multi-configuration lines of an OpticsDatabase file) in the archive entry, validates that every named surface exists and the distances strictly decrease, and warns for a gap named in one position only. `LensInfo` gains `closestFocusMm` (0 when the lens has no positions). The README documents `#FOCUS` and the distance reference (entrance pupil at infinity focus, first vertex, or image plane) with one worked example.
  - verify: gtest with two fixture lenses (one with positions): `LensInfo::closestFocusMm` loads; the archive built twice is byte-identical; the existing `Tests/gui/m463_lens_browser.py` still passes.
  - size: M

- [ ] M840.P3.T2 — Add focus positions to the M478 lenses whose sources give them
  - files: `tools/optics/patent-lenses/Leitz/` and `tools/optics/patent-lenses/Atlas/` `.zmx` files (and any other vendor directory whose `CANDIDATES.md` row says floating groups or focus positions), `Gui/Resources/Optics/lenses.zmx.gz`, `Tests/Native/OpticsPatentLenses_Test.cpp`
  - approach: list the rows in `tools/optics/patent-lenses/CANDIDATES.md` whose notes mention floating groups, focus positions or "gaps ... for close focus" (the Leitz Prime rows C24 to C27 with three positions each, the Atlas Mercury rows with close-focus gaps, and the Master Prime examples if their tables list per-distance gaps), and transcribe each position from the cited table into `#FOCUS` lines, converting the object distance to the reference the README names. Their infinity position stays the surfaces' own gaps, as shipped by M478. A lens whose table gives only one position gets none. Regenerate the archive.
  - verify: `OpticsPatentLenses_Test` still passes its EFL and f-number bounds at the infinity position, and a new case checks each added position: the focused image plane at that position's stated object distance is within 0.2 mm of the plane the table's back focal gap gives, and the focused effective focal length is within 3% of the table's stated value where it gives one.
  - size: M

## Phase 840.4: Check

- [ ] M840.P4.T1 — Close-focus behaviour check
  - files: `Tests/Native/OpticsFocus_Test.cpp`, `Tests/Native/NativeZDefocus_Test.cpp` (~1448)
  - approach: for one Leitz Prime with positions and one anamorphic lens from M478 that gained a focusing front group, trace a point at 0.6 m through the lens table at the infinity gaps (shift-only) and at the focused gaps: the focused spot RMS is no larger than the shift-only one (the design's close-focus correction), the X/Y image planes of the anamorphic lens are closer together than the shift-only split recorded in its notes, and the breathing is reported. Print the numbers into the test log.
  - verify: the new cases pass in the phase's batch build.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --appimage --gui "Tests/gui/m840_lens_focus.py Tests/gui/m463_lens_browser.py"` is green: the Optics, lens-table, Defocus and ZDefocus tests pass, a lens with no focus positions yields tables unchanged from before, and the Leitz and anamorphic close-focus checks pass; PR CI green. No GPU timing gate.

## Decisions

- 2026-12-07 — Focus positions are per focus distance only, interpolated in reciprocal distance and clamped at the closest position with a node message, as the default pending the user's answer on extrapolation (inbox, /cat-plan drain).
