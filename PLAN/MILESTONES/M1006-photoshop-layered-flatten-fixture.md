# M1006 - Photoshop Layered Flatten Fixture

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Add a PSD saved by Photoshop to the layered flatten checks, so the base-clipping and group rules of M635 - Layered Flatten Clipping And Groups are tested against the composite Photoshop itself stores. M635 merged without it at the user's request. The file is described in `build/m635/p4-photoshop-fixture.md`: a 64x64 RGB 8-bit document, Maximize PSD Compatibility Always, raster layers only in Normal mode at Fill 100%; bottom to top a background, an isolated group "iso" at 50% (two 50% squares and a base with two clipped stripes), a 70% base with two clipped layers, a hidden base with a visible clipped layer, a Pass Through group at 50% and a layer clipped to that group; saved as `p4-photoshop.psd`. When it arrives, add it under `Tests/fixtures/layered/app-saved/` with its stripped copy (`Tests/fixtures/layered/app-saved/make-stripped-fixtures.py`, which clears the "has real merged data" byte of the version-info resource), a README row there (source, licence, coverage), and raise the minimum file count in `LayeredDocsFlatten.EveryAppSavedCompositeMatchesTheFlattenedLayers` (`Tests/Native/NativeReadLayeredDocs_Test.cpp:536`, `EXPECT_LE(2, names.size())`) from 2 to 3. That test picks the file up with no other code change; any mismatch it reveals is a flatten-rule bug to fix with a unit test.

Blocked on: the user supplying the Photoshop file (for example at `.local/tmp/m635/p4-photoshop.psd`) and telling the agent.

Acceptance sketch:
- `Tests/fixtures/layered/app-saved/p4-photoshop.psd` and `stripped/p4-photoshop.psd` are checked in (at most 256 px, LFS-friendly size).
- `LayeredDocsFlatten.EveryAppSavedCompositeMatchesTheFlattenedLayers` passes with a minimum of 3 files.
- A mismatch, if any, is fixed in `Engine/Nodes/IO/LayeredDocs/PsdInput.cpp` or `LayeredDocument.cpp`.

## Scope

**Out:**
- Krita (KRA) references: M1003 - Krita Flatten References.
