# M1101 - Tighter Traced Lens Halo Limits

Traced lenses reserve a far larger halo than the default Lens Character needs, which costs source area, scratch memory and sometimes the GPU path. Reserve what the chosen character needs.

**Blocked on:** M1057, M294 (they edit the same files)

Found during M1057 - Faster Anamorphic Lens Tables (consultant, 2026-12-26; not timed). Stub: elaborate at pickup.

- **Cause:** `meshEnergyReach` in `Engine/Nodes/Filter/LensTable.cpp` stores one `absMax`/`relEnd` over Lens Character 1.0 to 0.1. Low characters relax the rim cut and expose far vertices. EF-M11-22 at its own image circle: about 280 thin-lens radii over all characters, against about 4 to 10 at character 1 (estimated).
- **Feeds:** `reach()`, `tracedKernelCaps` (TracedLens.cpp), the halo in Defocus.cpp and ZDefocus.cpp: source region, scratch memory, GPU weight, and CPU fallback past 256 px.
- **Fix:** store both per sampled character and pass `settings.character` to `reach()`; the exact value at 1, and between samples the lower character's landing radius with the upper one's scale. The same in the lobe path and `widenReachForPhase`.
- **Risk:** up to 1e-4 of the light may be trimmed, so goldens can shift slightly. The visible halo should not change.
- **Files:** overlaps M1057 - Faster Anamorphic Lens Tables and M294 - ZDefocus Engine Revisit; start after both.
