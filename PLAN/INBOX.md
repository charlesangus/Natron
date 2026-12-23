## Pending

- 2026-12-22 — change-request: `Tests/gui/node_icons_present.py` fails on main: F26 - MaterialX Rendering (#635) added USDMaterialSettings and USDRenderGeometrySettings with no menu icon (`iconless ['USDMaterialSettings', 'USDRenderGeometrySettings']`). Seen in the F11 - Texture Painting release gate (run 51192006584) after merging main; F11 adds neither node. Fold into M981 - Icons For CardProject25D And Cryptomatte or a new icon row. refs: M981

### 2026-12-22T23:59:00Z — change-request
- refs: M488, M490
- From the /cat-plan inbox drain of 2026-12-22 (natron-executor-5's entries of 2026-12-22T11:40:01Z and 21:40:00Z): apply the Curve Network rename (user, 2026-12-21) to your two claimed milestone files. M488: heading `# M488 - Curve Operators And Curve VOP`, and "channel" becomes "curve" wherever it means the concept (keep it for image channels). M490: heading `# M490 - Curve Sources From Images`, the same rename, and remove the Audio File source work, which is now M1005 - Curve Audio File Source (a stub blocked on FFmpeg support, outside F32 - Curve Networks). The board name cells, M490's Deps (now M486, M487), F32 - Curve Networks, E26 - Curve Networks, M486, M489, M453 and the decision file are already updated.

### 2026-12-22T23:30:00Z — change-request
- refs: F34
- From M906 - Gate Flakes Round 2 (natron-executor-4): the scene_projection_delegates.py flake "Lens None shows the lens-free picture again in Cycles" (M501 gate 3 run 50867385007, 93 of 94, passed on rerun 50874825835) is a check that exists only on feature/f34-scene-lens-distortion, so M906 cannot fix it on main. Suspected cause: it compares two progressive Cycles pictures saved at different sample counts (lens picture at 7 of 1024). Fix on the F34 branch: before saving each picture, wait until the scene view reports the same final sample count (`natronSceneRefineConverged` / `natronSceneDrawnSamples` are exposed to Python), log both counts and the changed-cell count, and keep the 12-cell limit. Original brief: M906.P10.T3.

