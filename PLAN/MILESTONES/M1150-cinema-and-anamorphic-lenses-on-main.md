# M1150 - Cinema And Anamorphic Lenses On Main

Bring M478 - Cinema And Vintage Lens Prescriptions' lens data and biconic-surface optics from `feature/f13-zdefocus-rework` (commit ade5b7e941, #794) to main on their own, ahead of F13 - ZDefocus Rework and F31 - Lens Flares (user, 2026-12-28), so main's traced consumers can use the cinema and anamorphic lenses.

Deps: none (M478's own deps, M462 and M463, are on main through F30 - Lens Optics Base).

## Scope

**In:**
- From ade5b7e941: the 98 transcribed `.zmx` files under `tools/optics/patent-lenses/`, the converter and regenerated `Gui/Resources/Optics/lenses.zmx.gz` (986 → 1084 lenses), biconic/toroidal surfaces in `Engine/Optics` (prescription, parser, paraxial, trace) and `opticsTrace.slang`/`opticsIntersect.slang`, `LensDatabase`/lens browser changes, the optics tests (`OpticsZemax`, `OpticsTrace`, `OpticsTraceGpu`, `OpticsPatentLenses`, `OpticsDatabase`), the reconstruction tools.
- Biconic support in main's own traced-lens consumers (the traced lens tables behind Defocus and ZDefocus: `LensTable`, `GpuLensTable`/`lenstable.slang`, `BokehKernel`) adapted to main's versions of those files, so no consumer on main lists a lens it cannot trace.
- Traced Defocus/ZDefocus goldens on main re-recorded where the change moves them, with a reason.

**Out:**
- LensFlare (not on main yet): M1151 - LensFlare Biconic Surfaces, inside F31.
- F13-only behaviour that ade5b7e941's conflicting hunks carry (anything depending on F13 members not on main).

**Edge cases:**
- F13 already holds ade5b7e941: the next main-into-F13 merge should resolve these files to F13's side unless main's adaptation is the newer one; record the expected resolution in the PR body.
- M1100 - Correct Four Lens Files (todo, F13) edits lens files from M478; it must apply on top of main's copy once this lands.

## Decisions

- 2026-12-28 (user): land M478's lens data and optics on main before F31, with biconic support in each consumer rather than hiding the lenses; F31 gains M1151 for LensFlare.
