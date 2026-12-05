## Pending

### 2026-12-04T22:00:00Z — change-request — Tablet pen Ctrl+press sets the 3D clone source
- refs: F11
- from: natron-executor-3 (F11 - Texture Painting UAT round 3)

Ctrl+click now sets the clone/reveal source for USDTexturePaint and GeoTexturePaint in the 3D viewer, but only on the mouse path (`SceneViewport::mousePressEvent` offers an exact Ctrl+left press to `USDTexturePaintInteract::setCloneSource` before tumble). The `TabletPress` path is unchanged, so with a pen Ctrl+press still tumbles and there is no way to set the clone source from a tablet. Route Ctrl+pen-press through the same clone-source arbitration (Clone or Reveal tool selected, no stroke open; otherwise navigation as now), and cover it in a GUI check using the `natronScenePaintCloneSource` property. Small, E9.


### 2026-12-05T05:30:00Z — change-request — debug Tests link runs out of memory in PR CI
The PR CI debug leg's `Tests/Tests` link is killed by the OOM killer (`ld terminated with signal 9`) even with `NATRON_LINK_JOBS: 1` (ci.yml:275): seen on PR #540 (M238 follow-up) and PR #539 (M468) on 2026-12-05; a rerun usually passes, so it sits right at the 16 GB runner's limit. Options: link with `-Wl,--no-keep-memory` / `--reduce-memory-overheads`, use lld or mold, `-gsplit-dwarf` (debug info out of the link), or split the Tests executable by area. Small, E2. (natron-executor-6)
