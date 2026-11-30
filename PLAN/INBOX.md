## Pending

### 2026-11-29 — change-request — Tangent-space normal maps decode in the MikkTSpace frame (from M313)
- refs: M313
- from: bosley-executor

New milestone, **MikkTSpace Normal Map Decoding**: Natron's renderer decodes tangent-space normal maps with a per-triangle frame (`Engine/Nodes/Scene/Utility/Kernels/PreviewSurface.slang:249-281`, called at `ShadeSurface.slang:533`), not vertex tangents in the MikkTSpace convention that M313 - USDBakeTextures Node bakes in (and that other tools use). A baked or imported tangent-space map can seam on smooth meshes with skewed UVs in Natron's own renders. Switch the decoder (CPU and GPU kernels, and the Storm/delegate paths if they differ) to per-vertex MikkTSpace tangents (M313 vendors mikktspace into `libs/mikktspace`). Acceptance: a MikkTSpace map baked from a smooth sphere renders seam-free and matches a reference render in another delegate.
