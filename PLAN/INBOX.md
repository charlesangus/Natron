## Pending

### 2026-11-30 — change-request — Knob::setValueAtTime must not crash on a null newKey (from M603)
- refs: M603
- from: bosley-executor

`Knob<T>::setValueAtTime(time, value, view, dimension, reason, KeyFrame* newKey)` only `assert(newKey)`s and then writes through it; debug builds define NDEBUG here, so a caller passing nullptr crashes in `makeKeyFrame`. M603 - Combined Transform Handle hit it twice (scene knob and camera knob setters, fixed locally). Make the parameter optional (write through a local KeyFrame when null), audit the other callers of the six-argument overload, and add a ctest. Small, engine-wide robustness fix.

### 2026-11-30 — change-request — Connected IOR in the Cycles and MoonRay preview-surface paths
- refs: M650
- from: bosley-executor (Codex review r1 on PR #417, deferred)

A UsdPreviewSurface whose `ior` input is connected (e.g. primvar-driven) is still handled wrongly by both pinned delegates: the Cycles fork decides whether to build its refracting graph from the parameter's fallback value rather than the connected value, and hdMoonray skips IOR relationships entirely, so a connected ior of 1 can keep the refractive path or default IOR instead of becoming plain transparency. Needs fork changes in Cycles and openmoonray/hdMoonray plus a refraction test with a connected ior. New small milestone under E9, after M650 - Delegate Preview Surface Refraction.
