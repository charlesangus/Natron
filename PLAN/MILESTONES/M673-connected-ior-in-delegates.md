# M673 - Connected IOR In Delegates

Deferred from the Codex review r1 on PR #417 (M650 - Delegate Preview Surface Refraction): a
UsdPreviewSurface whose `ior` input is connected (for example primvar-driven) is still handled
wrongly by both pinned delegates. The Cycles fork decides whether to build its refracting graph from
the parameter's fallback value rather than the connected value, and hdMoonray skips IOR
relationships entirely. A connected `ior` of 1 can therefore keep the refractive path or the default
IOR instead of becoming plain transparency.

## Scope

**In:**
- Cycles fork: resolve a connected `ior` (primvar reader or other upstream node) when choosing between the refracting and plain-transparency graphs, and feed the connected value to the shader.
- openmoonray/hdMoonray fork: translate a connected `ior` instead of skipping the relationship.
- Re-pin both forks in `tools/ci/local/Dockerfile` and add a connected-`ior` refraction test per delegate.

**Out:**
- MaterialX or native Cycles/MoonRay shading networks (none).
- Unconnected `ior` handling, already fixed by M650 - Delegate Preview Surface Refraction.

**Edge cases:**
- Connected `ior` that resolves to 1 with `opacity` < 1 → plain transparency, no refraction.
- Connected `ior` that varies per prim or per face (primvar) → each region refracts with its own value; when the delegate can only pick one graph per material, it builds the refracting graph whenever the connection exists and lets an IOR of 1 refract trivially.

## Phase 673.1: Fix and test

- [ ] M673.P1.T1 — Connected-ior refraction tests for Cycles and MoonRay
  - files: `Tests/Scene/` (new fixture beside M650 - Delegate Preview Surface Refraction's glass scene, and test)
  - approach: reuse M650's glass-sphere-over-textured-card scene; drive `ior` from a constant primvar via a UsdPrimvarReader_float. Two cases: primvar ior 1.5 (card behind is refracted, matching the unconnected ior 1.5 render) and primvar ior 1 (card is faded only, matching plain transparency). Mark the tests expected-to-fail until T2 lands only if the test framework supports it, otherwise land them with T2
  - verify: the tests build and run under ctest; with the current pins the ior-1 case shows refraction (reproduces the bug)
  - size: M
- [ ] M673.P1.T2 — Fix connected ior in both forks and re-pin
  - files: the Cycles fork `src/hydra/material.cpp` (UsdPreviewSurface conversion), the openmoonray/hdMoonray fork's material translation, `tools/ci/local/Dockerfile`
  - approach: branch each fork off its current pin. Cycles: when `ior` is connected, take the value from the connection (or always build the refracting graph and connect ior through) rather than from the parameter fallback. hdMoonray: follow IOR relationships like other connected inputs. Mind the MoonRay super-repo note in the board's Context (merge `natron/v2026.29.1-m496` into the line you pin, no force-push)
  - verify: T1's tests pass in both delegates on a remote gate
  - size: M

**Verification gate:** M673.P1.T1's connected-ior tests pass in Cycles and MoonRay on a remote gate, and M650 - Delegate Preview Surface Refraction's refraction tests still pass.
