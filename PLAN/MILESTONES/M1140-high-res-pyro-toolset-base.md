# M1140 - High-Res Pyro Toolset Base

Member of F70 - High-Res Pyro Looks: branches off and merges into `feature/f70-high-res-pyro-looks` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

Prepares the ground for the four high-res looks: menu places for them, a builder that can express richer networks, and a rig that solves and renders a look on a rented GPU so it can be tuned from pictures. The four existing toolsets stay as they are, as getting-started scenes (user, 2026-12-27).

## Scope
**In:**
- Pyro toolbar submenus **Getting Started** (Smoke, Fire, Explosion, Color Smoke) and **High Res** (filled by the four looks). Collision and Cache stay where they are.
- Builder support for props, several sources, animated values and particle layers.
- A tuning rig: solve, cache, render chosen frames in MoonRay (and Cycles and Storm on request), and return a contact sheet with solve time, voxel count and peak memory.

**Out:**
- Any change to what the existing four toolsets build.
- The looks: M1141 - Chimney Smoke Toolset, M1142 - Campfire Toolset, M1143 - Gasoline Explosion Toolset, M1144 - Coloured Dust Burst Toolset.
- Solver changes. A gap found while tuning becomes its own milestone in this Feature.

**Edge cases:**
- A high-res toolset does not start solving by itself when created.

## Phase 1140.1: Base
- [ ] M1140.P1.T1 — Getting Started and High Res submenus
  - files: `Gui/Resources/PyPlugs/{PyroSmoke,PyroFire,PyroExplosion,PyroColorSmoke}.py` (`getGrouping`), `Tests/gui/m881_pyro_toolbar.py`
  - approach: grouping `Pyro/Getting Started` for the four. Check submenu icons come out right (`findPluginToolButtonInternal` takes them from the grouping icons). Extend the script to expect the submenu.
  - verify: `m881_pyro_toolbar.py` and `m895_pyro_toolsets.py` pass.
  - size: M
- [ ] M1140.P1.T2 — Builder support for richer networks
  - files: `Gui/Resources/PyPlugs/pyroToolsets.py`, `Gui/Resources/PyPlugs/pyroHighRes.py` (new)
  - approach: move the shared helpers to where both can import them and leave the existing specs untouched. A high-res look is a function using small pieces (emitter, source, solver, force chain, cache, volume to USD, prop with material, particle layer), not one large table. It ends in one USDMerge ready to wire into the Lookdev Stage. Each network gets a Backdrop note giving frame range, voxel count, memory and cache size.
  - verify: the four existing toolsets build networks identical to before, compared by a script that dumps nodes, links and values.
  - size: L
- [ ] M1140.P1.T3 — Tuning rig
  - files: `tools/pyro/lookrig.py` (new), `tools/pyro/README.md` (new)
  - approach: given a toolset, the rig builds it with a Lookdev Stage, sets the voxel size, renders the GeoFileCache range, then renders chosen frames at 960 x 540, headless. It records per-frame solve time, active voxels, peak GPU and host memory and cache size as JSON, and writes a contact sheet. Values can be overridden from the command line, so a sweep needs no code edit. It runs on a cloud VM through the cloud-gpu skill, caches staged via R2, one VM at a time.
  - verify: a run on the existing Explosion toolset returns a contact sheet and the JSON from a 12 GB card.
  - size: L
- [ ] M1140.P1.T4 — Baseline sheet of the existing toolsets
  - files: `.local/tmp/pyro-looks/baseline/` (not committed)
  - approach: run the rig on the four existing toolsets in MoonRay. Note in this file what each lacks against a real reference and which control should supply it; name any that no control supplies.
  - verify: four sheets and a short gap list under `## Decisions`.
  - size: M

**Verification gate:** full ctest green; `m881_pyro_toolbar.py`, `m895_pyro_toolsets.py` and `m896_pyro_explosion.py` pass; the baseline sheets exist.

## Decisions
- 2026-12-27 — existing toolsets stay as getting-started scenes and the high-res looks are added beside them (user): chosen over a Quality control on one set and over replacing them.
