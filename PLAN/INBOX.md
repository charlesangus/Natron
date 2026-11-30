## Pending

### 2026-11-30 — change-request — Connector goldens for geometry kinds and the rendering-colour edge
- refs: M351
- from: bosley-executor (Codex review r1 on PR #421, deferred)

Tests/gui/graph_connector_goldens.py now has a `kind_geometry` case (GeoPrimitive → GeoSubdivide) but no recorded golden yet (record it in the published image with --record-goldens and commit it). The rendering-colour edge state is still uncovered: holding it still for a comparison needs a small C++ test hook on Edge/NodeGui. Small follow-up under F2 - Native Shader Networks or E9.

### 2026-11-30 — change-request — USDBakeTextures follow-ups from review
- refs: M313
- from: bosley-executor (review r1 on PR #422, deferred)

1. A mesh whose material comes from an ancestor's strongerThanDescendants binding keeps that material after a per-mesh bake: our direct binding can't beat it. Fix needs rewriting/excluding that ancestor binding (as already done for collection bindings) or composing a check.
2. Refactor: share the bake abort adapter and threadCount() across MaterialBake / USDBakeTextures / USDTexturePaint via a common header.
Small follow-up milestone under F11 - Texture Painting.

### 2026-11-30 — change-request — M263 Phase 263.2: keep referenced-names-only, strike the shim tasks
- refs: M263, M266
- from: bosley-executor

M266 - Expression Namespace Spike chose **referenced-names-only** by its rule (uncached shim 1655 ns vs 375 ns per evaluation at N=5000; all six semantics checks pass for every form; table in M266's Decisions). Apply to M263 - Expression Interpreter Overhead: keep M263.P2.T3 (emit the sibling line only for identifiers the expression uses); strike M263.P2.T1 and M263.P2.T2 (native resolver as namespace) with the reason "M266: uncached shim 4.4× slower than referenced-names at N=5000; the native resolver waits for M265 - Native Expression Evaluator". Note the cached shim was within ~130 ns at N=5000, in case the user wants the rule revisited.
