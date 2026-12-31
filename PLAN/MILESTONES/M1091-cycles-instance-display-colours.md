# M1091 - Cycles Instance Display Colours

Cycles colours only the first instance of a point instancer from a constant `displayColor`; the others stay the default 0.8 grey. In the Cycles fork (`charlesangus/cycles`, pin 9d7eccb94ea5), the constant colour is applied with `_instances[0]->set_color(...)` in `src/hydra/mesh.cpp` (~370), `curves.cpp` (~161) and `pointcloud.cpp` (~161), while each further instance created in `geometry.inl` starts at grey. Found by M791 - Retime Instances: six cubes with a yellow displayColor render as one yellow and five grey.

## Scope

**In:**
- A constant `displayColor` reaches every instance, for meshes, curves and points, also when the instance count changes later.

**Out:**
- A separate colour per instance (instance-rate `displayColor`).
- The heap corruption of coloured points: M914 - Cycles Coloured Points Heap Corruption. Both touch `pointcloud.cpp`; whichever starts second rebases its fork branch.

**Edge cases:**
- The instance count grows with no change to the colour: new instances take the current colour.
- The colour is removed or stops being constant: every instance goes back to the default grey, not only the first.
- A prim with a material bound: the object colour is unused by the material and nothing changes.

**Assumptions:**
- Cycles object colour is per object, so setting it on every instance suffices.
- The pin may have moved by the time this starts (F38 - Scene Authoring And Lighting carries its own): branch the fork from the commit pinned on F56's branch.

## Phase 1091.1: Fix

- [x] M1091.P1.T1 — Apply the constant colour to every instance in the fork
  - files: the Cycles fork: `src/hydra/geometry.{h,inl}`, `mesh.cpp`, `curves.cpp`, `pointcloud.cpp`; here `tools/ci/local/deps/pins-image.json` and the pin's other places per `tools/ci/local/README.md`
  - approach: keep the constant colour as a member of the geometry base, defaulting to 0.8 grey. The three primvar paths set the member and mark it changed; `geometry.inl` applies it to all `_instances` when it changed or the list was resized, and tags the objects for update. Commit to a new `natron/` branch of the fork, then bump the pin.
  - verify: the fork builds in the image. Behaviour is proven by this task's gtest in `Tests/Scene/USDRenderCyclesInstancer_Test.cpp`: six instanced cubes with a yellow `displayColor` all render yellow; adding two instances live gives eight yellow; removing the colour turns all grey; the same first check for curves and points. It fails on the old pin.
  - size: L

**Verification gate:** the image with the new pin builds; `tools/ci/remote/build.sh fast --tests` green, with `USDRenderCyclesInstancer`, `USDRenderCycles` and `CyclesDelegate` passing and no Cycles golden moved except where instances gain their colour; PR CI green.

## Decisions

- 2026-12-30 (natron-executor-7) — Fork branch natron/m1091-instance-display-colours at dd55c4b41d (from the 9d7eccb94ea5 pin; M914's points fix kept); tarball mirrored. The geometry base holds the constant colour and Sync applies it to every instance on a colour or count change. Natron ee0ba121fe bumps pins-image.json and the Cycles shader manifest commit. tools/ci/local/README.md still describes Dockerfile ARG pins that no longer exist; left alone.
- 2026-12-31 (natron-executor-7) — PR #914 review round 1 (Claude; Codex exec failed): 3 low. Two restating test comments removed (0abccd1e7c); the fork's redundant force-after-resize path declined (no behaviour change, would need a new pin and dev-image rebuild).
- 2026-12-31 (natron-executor-7) — F56 batch 3 gate g2 (run 52971020575) green, 1905/1905 (CacheStressTest retry only); merged into feature/f56-delegate-render-fixes: #914 as 43f4160bd2.
