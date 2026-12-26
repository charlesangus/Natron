# M896 - Pyro Redesign Audit, Proof And UAT

Size M. Deps: M885, M886, M887, M889, M890, M891, M892, M893, M894, M895. T3's UAT doc also covers M960 and M1068.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

## Scope
**In:**
- A params→knob audit against the M882 knob map, the reference solver and the reference microsolver control lists used.
- An end-to-end headless/interactive equivalence check.
- A chain-overhead profile (informational, not a gate).
- A docs pass.
- A fresh rewrite of the UAT steps.

**Out:**
- New features found by the audit (new members via /cat-plan).

## Phase 896.1: Audit and proof
- [x] M896.P1.T1 — Control audit
  - files: all Pyro node sources (read), `.local/docs/houdini/nodes/dop/{pyrosolver_sparse,gasbuoyancy,gaswind,gasdissipate,gasdiffuse,gasdisturb,gasturbulence,gasshred,gasvortexconfinement,gaslimit,gasfieldwrangle,fieldforce}.md` (read), `.local/tmp/f35/redesign-audit.md` (PR body only, never committed)
  - approach: Mark each control present, missing, or dropped with a reason. Check that every label equals the readable script name.
  - verify: every knob-map row is resolved, and nothing is missing without a reason.
  - size: M
- [x] M896.P1.T2 — End-to-end explosion check
  - files: `Tests/gui/m896_pyro_explosion.py` (new)
  - approach: Explosion toolset → GeoFileCache headless for 48 frames → GeoToUSD + USDVolumeMaterial Blackbody → Storm frame 24.
  - verify: the headless cache equals the interactive result hash for hash; renders go to the user.
  - size: M
- [x] M896.P1.T4 — Guide survives undo
  - files: `Tests/gui/m896_pyro_explosion.py`
  - approach: With Export Guide Field on, solve a few frames, change a solver knob, undo, and check the exported `<scriptName>_guide` field is drawn again without Reset Simulation. This replaces M928 - Pyro Guides After Undo, cancelled once M884 removes the old guide path.
  - verify: the guide field is present and drawn after the undo, and the GUI script check passes.
  - size: M
- [x] M896.P1.T3 — UAT steps rewrite
  - files: `build/appimages/Natron-f35-pyro.md`
  - approach: Rewrite fresh for the input-chain shape. Sections:
    - The toolbar and each toolset.
    - Microsolver reorder, bypass and PyroMerge reset the cache.
    - Sharpen visible on density.
    - A wrangle edit.
    - VolumeVisualize on a guide field.
    - Volume ops replacing post-process.
    - Material Blackbody and second emission per renderer.
    - The viewer shows no glow from temperature on smoke.
    - **Checkpoints, explicitly:**
      1. Enable with interval 5 and solve to 20.
      2. Read the status line (frame, path, count) and check the files on disk.
      3. Check the status line lists the checkpoint frames on disk (Show Checkpoints and its toast were removed by user decision, 2026-12-25).
      4. Purge the cache and request frame 22.
      5. Read the resume note and the cache-line marker.
      6. Edit a microsolver knob: the checkpoints are listed as stale and not resumed.
    - Each toolset's network is checked by eye here (user, 2026-12-25: no screenshot gate for M895 - Pyro Toolsets).
    - Cache and Collision toolsets on a PyroSolver inside a Group build inside that Group (M1068 - Pyro Cache Toolset Inside Groups).
    - VolumeBlur/VolumeSharpen Use Gpu Auto/On/Off give the same result (M960 - Volume Filter Memory And GPU Path).
    - A "Round 2+" section.
  - verify: every round-1 defect in the 2026-12-18 decision has a step that would catch it.
  - size: M
- [x] M896.P1.T5 — VolumeRasterizeAttributes uses the shared group knobs
  - files: `Engine/Nodes/Pyro/VolumeRasterizeAttributes.{h,cpp}`, `Engine/Nodes/Pyro/docs/VolumeRasterizeAttributes.md`, its gtest file under `Tests/` (find with `grep -rl VolumeRasterizeAttributes Tests`)
  - approach: replace the points-only `Group` string knob (`kVolumeRasterizeParamGroup`, made with `geoOpsAddStringKnob`, resolved through `geoSelectElements`) with a `GeoGroupKnobs` member (`Engine/Nodes/Geometry/GeoGroupKnobs.h`, M633 - Shared Geometry Group Selection), as `PyroSourceNode` already does since M884 - PyroSolver Core With Forces Input. A primitive group then converts to its points, as on the other points-only geometry nodes. Keep the script name `group`; update the doc page.
  - verify: a gtest splats a primitive group of a two-primitive mesh and gets only that primitive's points into the volume; the existing VolumeRasterizeAttributes tests still pass.
  - size: M

- [x] M896.P1.T6 — GUI renders surface the writer's failure message
  - files: the VDBWrite / GeoFileCache message path (find where a headless render shows "is corrupt in the content" but the GUI render leaves the node message empty), `Tests/gui/m896_pyro_explosion.py`
  - approach: when a GeoFileCache Load fails inside a GUI render, the error reaches the downstream writer's and the cache node's message, as it does headless.
  - verify: a GUI check loading a deliberately corrupt cache file sees the corruption message on the node.
  - size: M

**Verification gate:** full ctest green; `Tests/gui/m896_pyro_explosion.py` plus every n*_pyro/volume GUI script passes under Xvfb; the audit has no unexplained gaps; UAT doc reviewed.

## Decisions
- 2026-12-25: T5 in 1feb415497 (milestone/m896-pyro-redesign-audit-proof-and-uat): group resolved as points in PyroRasterize.cpp via geoSelectGroupAs; unbuilt, gated with T2/T4.
- 2026-12-25: T1 audit (.local/tmp/f35/redesign-audit.md): 315 present, 102 dropped with reason, 10 gaps without reason, 0 label mismatches. User: add all gaps to F35 → M1070-M1075; restore VolumeVisualize Compute Range and divisions (M1074); the other planner-only look drops (Enable Smoke, Enable Scatter, fire/scatter masks, Hot Core Scale, scatter ramp set) await a detailed description for the user. M896 now depends on M1070-M1075.
- 2026-12-25: planner-only look drops accepted as dropped (user: "We're ok without those"): Enable Smoke, Enable Scatter, the fire/second/scatter mask sets, Hot Core Scale, Scatter Color Mode / Source Range / Compute / Color Ramp. Record them as user decisions in the audit; no UAT step needed.
- 2026-12-25: frame-24 cache failure was a product bug: inactive -0.0 voxels hashed by raw bytes but stored as +0 (GeoVDB.cpp hash normalises them), new GeoFileFormat test. Cache rejection message was invisible in the GUI render path → task added.
- 2026-12-26: T2/T4 verified on gate 3 (08384fcc97, milestone/m896-pyro-redesign-audit-proof-and-uat): ctest 1766/1766, m896_pyro_explosion 215/215, m884 97/97; headless cache equals the session solve on every compared frame; Storm and guide renders sent to the user. UAT steps also cover M1070–M1075.
- 2026-12-26: T3 rewritten (build/appimages/Natron-f35-pyro.md, untracked): 20 sections, each 2026-12-18 round-1 defect mapped to a step, plus M960, M1068, M1070–M1075 and the corrupt-cache check. The header gets its commit and gate run when the Feature AppImage is staged.
