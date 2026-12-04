# M705 - Packed-Detail Reference Validation

The GeoFileFormat reader validates `vdbGrid` references (M634 - VDB Grids In Geometry Cache, `checkGridRefs`), but packed-detail references (`kGeoPackedDetailAttr`) are unchecked. A corrupt file with an out-of-range or wrong-typed packed-detail index loads into a detail that later fails or misbehaves. Inbox 2026-12-01T05:00.

## Scope

**In:**
- On read, validate packed-detail references the way `checkGridRefs` does: missing target, wrong attribute type, or out-of-range index raises `GeoFileError` naming the record.
- Corruption tests alongside the existing grid-reference corruption tests.

**Out:**
- Changing the file format.

## Phase 705.1: Fix

- [x] M705.P1.T1 — Validate packed-detail references on read
  - files: the GeoFileFormat reader (`grep -rn checkGridRefs Engine`), `kGeoPackedDetailAttr` definition and users, the M634 corruption tests (`grep -rln checkGridRefs\|GeoFileError Tests`)
  - approach: Mirror `checkGridRefs` for packed-detail references, called at the same point in the read. Error text names the record and what's wrong.
  - verify: new tests write a valid file with packed details, corrupt the reference (out of range, wrong type, missing table) and expect `GeoFileError`; the valid file still round-trips.
  - size: M

## Decisions
- 2026-12-02 (PM) — Depends on F22 - Native VDB landing on main: `checkGridRefs` and its corruption tests (M634) exist only on `feature/f22-native-vdb`, which is shipping under another PM. Branch from main once F22 merges. Today the reader indexes `records[pd.sharedIds[i]]` (`Engine/Geo/GeoFileFormat.cpp` ~1285) and never checks `kGeoPackedDetailAttr` (primitive int32, table index + 1, 0 = none).
