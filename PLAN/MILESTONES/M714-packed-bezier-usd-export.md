# M714 - Packed Bezier USD Export

When `Engine/Nodes/Geometry/GeoUsdConvert.cpp` unpacks packed geometry for export, Bezier primitives inside the packed detail are dropped with the "Packed USD primitives ... dropped" warning, which also names the wrong primitive type. Found while merging F21 - Geometry Operators into M362 - Geometry Operators II. M413 - Geometry Modeling Ops is in F21, so this waits for F21's landing.

## Scope

**In:**
- Bezier curves inside packed geometry export as bezier `BasisCurves`, like top-level ones.

**Out:**
- Other primitive types inside packed geometry.

## Phase 714.1: Export packed Beziers

- [x] M714.P1.T1 — Export packed Bezier primitives as bezier BasisCurves
  - files: Engine/Nodes/Geometry/GeoUsdConvert.cpp, Tests for geometry-to-USD conversion
  - approach: Reuse the top-level Bezier-to-BasisCurves path in the packed-unpack branch instead of dropping the primitive; if some packed primitive kinds still cannot convert, make the warning name the actual kind.
  - verify: gtest: a packed detail holding a Bezier exports a bezier BasisCurves prim with the same points; a packed detail with an unsupported kind warns naming that kind.
  - size: M

**Verification gate:** the new conversion gtest passes and the existing GeoUsdConvert tests pass; PR CI green.
- **Shipped (2026-12-16):** PR #677 squash-merged to main as 0cdb556c93. Gate 49696100594 passed 1405/1405, gate 2 49708750391 passed `^Geo`-family 122/122, and PR CI 49713560115 is green.
