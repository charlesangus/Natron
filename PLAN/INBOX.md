## Pending

### 2026-11-30 — change-request — Connector goldens for geometry kinds and the rendering-colour edge
- refs: M351
- from: bosley-executor (Codex review r1 on PR #421, deferred)

Tests/gui/graph_connector_goldens.py now has a `kind_geometry` case (GeoPrimitive → GeoSubdivide) but no recorded golden yet (record it in the published image with --record-goldens and commit it). The rendering-colour edge state is still uncovered: holding it still for a comparison needs a small C++ test hook on Edge/NodeGui. Small follow-up under F2 - Native Shader Networks or E9.
