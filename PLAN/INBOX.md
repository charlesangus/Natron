## Pending

### 2026-11-30 — change-request — Connected IOR in the Cycles and MoonRay preview-surface paths
- refs: M650
- from: bosley-executor (Codex review r1 on PR #417, deferred)

A UsdPreviewSurface whose `ior` input is connected (e.g. primvar-driven) is still handled wrongly by both pinned delegates: the Cycles fork decides whether to build its refracting graph from the parameter's fallback value rather than the connected value, and hdMoonray skips IOR relationships entirely, so a connected ior of 1 can keep the refractive path or default IOR instead of becoming plain transparency. Needs fork changes in Cycles and openmoonray/hdMoonray plus a refraction test with a connected ior. New small milestone under E9, after M650 - Delegate Preview Surface Refraction.
