# M1121 - Deleted Attributes Across Merged Reads

> Stub — elaborate at claim.

Blocked on: F68 - Geometry USD Bridge Fixes landing (M1106 blocking, M1107 default-fill skipping).

**Goal:** deleting an attribute after merging two USDToGeo reads blocks it on every prim that authored it, without mistaking a deliberate edit to the default for a merge fill.

**Context (deferred from F68's Feature review, 2026-12-27):** GeoToUSD skips default-filled primvars on prims whose input had no value of its own (M1107). A prim that authors the property itself and now holds only the default looks the same as a deliberate edit to the default (e.g. Cd set to black), so with two merged reads, one prim's deletion vs another's fill can't be told apart. Choosing between blocking and skipping needs a design call (e.g. GeoMerge recording which elements it filled).

**Verify:** two merged reads, attribute deleted → blocked on both authoring prims; attribute set to the default on purpose → authored; untouched merge → nothing authored.
