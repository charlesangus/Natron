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
