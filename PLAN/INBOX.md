## Pending

### 2026-11-29 — change-request — Tangent-space normal maps decode in the MikkTSpace frame (from M313)
- refs: M313
- from: bosley-executor

New milestone, **MikkTSpace Normal Map Decoding**: Natron's renderer decodes tangent-space normal maps with a per-triangle frame (`Engine/Nodes/Scene/Utility/Kernels/PreviewSurface.slang:249-281`, called at `ShadeSurface.slang:533`), not vertex tangents in the MikkTSpace convention that M313 - USDBakeTextures Node bakes in (and that other tools use). A baked or imported tangent-space map can seam on smooth meshes with skewed UVs in Natron's own renders. Switch the decoder (CPU and GPU kernels, and the Storm/delegate paths if they differ) to per-vertex MikkTSpace tangents (M313 vendors mikktspace into `libs/mikktspace`). Acceptance: a MikkTSpace map baked from a smooth sphere renders seam-free and matches a reference render in another delegate.

### 2026-11-30 — change-request — Knob::setValueAtTime must not crash on a null newKey (from M603)
- refs: M603
- from: bosley-executor

`Knob<T>::setValueAtTime(time, value, view, dimension, reason, KeyFrame* newKey)` only `assert(newKey)`s and then writes through it; debug builds define NDEBUG here, so a caller passing nullptr crashes in `makeKeyFrame`. M603 - Combined Transform Handle hit it twice (scene knob and camera knob setters, fixed locally). Make the parameter optional (write through a local KeyFrame when null), audit the other callers of the six-argument overload, and add a ctest. Small, engine-wide robustness fix.

### 2026-11-30 — change-request — Connected IOR in the Cycles and MoonRay preview-surface paths
- refs: M650
- from: bosley-executor (Codex review r1 on PR #417, deferred)

A UsdPreviewSurface whose `ior` input is connected (e.g. primvar-driven) is still handled wrongly by both pinned delegates: the Cycles fork decides whether to build its refracting graph from the parameter's fallback value rather than the connected value, and hdMoonray skips IOR relationships entirely, so a connected ior of 1 can keep the refractive path or default IOR instead of becoming plain transparency. Needs fork changes in Cycles and openmoonray/hdMoonray plus a refraction test with a connected ior. New small milestone under E9, after M650 - Delegate Preview Surface Refraction.
