# M1206 - MoonRay Instance Memory


Blocked on: elaboration into tasks. It needs the N/K/P memory measurement first, to size the hdMoonray change.
Island (`.local/usd/island.usda`) cannot reach a first MoonRay frame even on a 198 GB VM. MoonRay's render process `execComp` grew about 8 GB a minute, reaching 76 GB within 5 minutes. An investigation on 2026-12-31 during M810 - MoonRay Startup Stall Bound found that Natron's path keeps instancing intact: the stage is rendered as composed, and no scene index filter expands instances. The memory goes on per-instance overhead in hdMoonray and MoonRay.

- **Instance counts:** Island has about 31M PointInstancer instances: isBeach 23.0M, isCoral 3.5M, isCoastline 2.5M, isMountainB 1.1M. hdMoonray turns them into about 44M MoonRay instances.
- **One instancer per prototype gprim:** hdMoonray (charlesangus/hdMoonray at 5f37882) makes one `RdlInstancerGeometry` per prototype *gprim*, not per prototype (`Instancer.cc:120`, `:157`). A K-mesh prototype therefore copies the whole transform list K times. isDunesB alone is 55k instances times 64k-mesh prototypes, which gives 11.1M entries.
- **Per-instance UserData:** every instancer carries `instanceId`/`prim_id` UserData per instance (`Instancer.cc:168-196`), which forces an `InstanceAttributes` table on every MoonRay instance.
- **MoonRay's per-instance objects:** MoonRay gives each instance its own `geom::Instance` and Embree user geometry, roughly 1-2 KB each by estimate (`EmbreeAccelerator.cc:217`, `:478-481`; `prim/Instance.h:109-111`).

The evidence and scripts are in `.local/tmp/island-inspect/` (`stats3.py`, `out3.txt`) and `.local/tmp/hdmr-src-inspect/`.

Goal: an instanced production scene should cost memory in proportion to its prototypes plus a small per-instance figure, so that Island renders on a machine of reasonable size.

Starting points:
- Measure execComp's peak RSS against instance count N, prototype mesh count K and points per mesh P, using small PointInstancer fixtures through the release AppImage on this host (`.local/tmp/tools/gui-local.sh`). This confirms the per-instance cost and the K multiplier.
- In the hdMoonray fork: group a prototype's gprims under one instancer, or share one `xform_list` across them. Emit `instanceId`/`prim_id` UserData only when an AOV or a shader reads it.
- Then re-time a cold Island start.

Related findings from 2026-12-31, local probe on this host (4-core N100, 15 GB), in `.local/tmp/cat-pm-ne8/m810/asset/out-isCoral/`:
- **One element renders fine.** isCoral on its own (3.5M instances, 13.8k meshes) renders completely through Natron's MoonRay path in 71 s: render prep 26 s, shading 45 s, peak execComp RSS 4.4 GB. So the hang or slowness is about scene scale, not a broken asset.
- **No samples counter for this scene.** The viewer's "N / M samples" refinement overlay never appeared during that render, although `Tests/gui/usdrender_moonray_refine.py` requires it on its small scene. Check whether Natron publishes a refinement count for heavy MoonRay scenes.
- **Default material only.** Island's materials have RenderMan and Storm outputs only, so hdMoonray renders every prim with its default material. The 13,300 "surfaceMap: SdfAssetPath not translated" warnings come from hdMoonray's `Primvars.cc`, which has no case for asset-path primvars. They are harmless.
