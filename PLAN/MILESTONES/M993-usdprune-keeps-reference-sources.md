# M993 - USDPrune Keeps Reference Sources

USDPrune's Prune Unselected should keep the sources of internal references held by the kept prims. Today isolating a prim that references another prim on the same stage can prune its source, so the kept prim loses its geometry. From natron-executor-5's inbox entry of 2026-12-21 (freshness check of M576 - Point Instance Extract And Prune); found by reasoning and a USD probe, not reproduced in Natron. M576's extracted instances make this common; M576 is not on main (93424c738d).

## Scope

**In:**
- `findIsolateRoots` (`Engine/Nodes/Scene/USDPrune.cpp` ~153-235) keeps, besides the matched prims, their ancestors and the existing keep sets (lights, cameras, materials, render settings), the prims that internal references and inherits held under the kept prims point at.
- A test isolating a prim that references another prim on the same stage.

**Out:**
- References to other layers or files (not pruned stage content).
- M576's own extract behaviour.

**Edge cases:**
- Transitive: the kept source may itself reference another prim; follow to a fixed point, with a visited set so reference cycles end.
- The source's ancestors are kept (as for matches) and its subtree, so the referenced content is whole.
- Instance proxies and prototypes: a point instancer's `prototypes` relationship also names sources; check whether the same pass should keep them (if kept prims are instancers, their prototype targets are the same class of loss).
- The isolate cache (`_isolateCache`, ~470-540) already notes pruning depends on every loaded prim; the new dependency is within that.
- Unloaded payloads: a source under an unloaded payload is not loaded and so not followed (viewer rule: never load payloads without a user action).

**Assumptions:**
- The reference arcs can be read from the composed stage through `UsdPrim::GetPrimIndex()` / `GetPrimStack` or a `UsdPrimCompositionQuery` filtered to internal references; the USD probe the entry mentions found this workable. Confirm the cheapest API against the pxr headers before writing the task.
- M576 is not required to reproduce: a hand-authored stage with `prepend references = </Src>` is enough.

## Phase 993.1: Keep referenced sources

- [ ] M993.P1.T1 — Failing test: isolating a referencing prim keeps its source
  - files: `Tests/USDPrune_Test.cpp` if present, else the file holding USDPrune tests (grep `USDPrune` under `Tests/`), `Tests/SceneTestEffect.h`
  - approach: author `/World/Src` (a mesh) and `/World/Inst` with an internal reference to `/World/Src`; isolate `/World/Inst` with Prune Unselected on; assert `/World/Src` and its mesh still exist in the output and the instance still composes its geometry. Add a transitive case and a reference-cycle case.
  - verify: the first and transitive cases fail on current main.
  - size: M
- [ ] M993.P1.T2 — Keep internal reference sources in findIsolateRoots
  - files: `Engine/Nodes/Scene/USDPrune.cpp` (`findIsolateRoots` ~153; settings hash `isolateSettings` ~460 needs no change unless a knob is added)
  - approach: after computing the kept set, walk the kept prims' composition arcs for internal references (and inherits/specializes if the probe shows them equally lost), add each source path (prim and ancestors) and repeat to a fixed point with a visited set; honour `abortedFunc`.
  - verify: T1 passes; existing isolate tests (M423) green; a timing check on a heavy scene stays within noise (`tools/bench` scene benches if one covers USDPrune).
  - size: L

**Verification gate:** remote gate `tools/ci/remote/build.sh fast --tests` green, PR CI green. Not applicable: GUI bench, screenshots.
