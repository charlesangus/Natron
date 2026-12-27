# M1139 - Lookdev Stage Toolset

Member of F70 - High-Res Pyro Looks: branches off and merges into `feature/f70-high-res-pyro-looks` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

A toolset that builds a ready-lit stage to look at an asset or an effect on: a round floor with scale markers, HDRI lighting with optional key and rim lights, an orbit camera with a turntable, and a render node. It works for asset development as well as for the Pyro looks. The Pyro toolsets themselves still create no lights, cameras or render nodes (user, 2026-12-18 and 2026-12-27).

## Scope
**In:**
- A **Lookdev Stage** group node with every control on its panel and one open scene input, followed by a USDRender. The user wires the asset in; nothing is taken from the selection.
- **Floor:** a disk, with smaller disks near its edge carrying scale markers. **Floor Scale** picks 1 m (prop), 5 m (vehicle), 10 m (tree or building) or 50 m (terrain piece); **Floor Color** picks grey or white.
- **Lighting:** an HDRI dome with rotation and brightness, a choice of three shipped HDRIs or your own file, and a soft key and a rim light, each on its own switch and off by default.
- **References:** a grey ball, a chrome ball and a colour chart near the edge of the disk, on one switch, off by default.
- **Camera:** angle, height, distance and focal length, framed for the chosen scale, and a turntable switch that spins it once over a chosen number of frames.
- Floor Scale moves and resizes everything: floor, markers, references, lights and camera.

**Out:**
- Textured real-world grounds, a curved backdrop, and further light rigs. No milestone owns these.
- Any change to the Pyro toolsets: M1140 - High-Res Pyro Toolset Base.

**Edge cases:**
- Nothing connected: the empty stage renders without an error.
- Scene units: sizes are metres converted through the project's Meters Per Unit, and the stage stands up in a Z-up project as well as a Y-up one.
- A missing HDRI file leaves the dome lit without a texture, with the light node's own warning.
- Two stages in one project use different prim paths and do not clash.

**Assumptions:**
- "A nice hydro" in the request means a nice HDRI (asked back; the user chose the shipped HDRIs).
- Three 1K HDRIs as half-float compressed EXR come to a few MB in total. If they pass 6 MB together, ask before committing them.

## Phase 1139.1: Assets
- [ ] M1139.P1.T1 — Ship three CC0 HDRIs
  - files: `Gui/Resources/Lookdev/` (new; or where the lens database is installed from, follow that pattern), the install rules in CMake and the AppImage packaging script, a `SOURCES.txt` beside the files, `.gitattributes` if LFS needs the pattern
  - approach: one studio, one overcast and one dusk image, 1024 x 512, CC0 only, recording source URL, author and licence. Store as DWA-compressed half-float EXR. They must be real files on disk at run time, because renderers open the dome texture by path, so a Qt resource is not enough. Give Python a way to find the folder if none exists.
  - verify: an installed build and an AppImage both resolve all three paths, and `oiiotool --info` reads them; report the total size.
  - size: M
- [ ] M1139.P1.T2 — Floor, marker and chart geometry
  - files: `Gui/Resources/Lookdev/stage.usda` (new), `tools/lookdev/make_stage.py` (new; writes it)
  - approach: generate plain text USD at unit size: the main disk, the smaller edge disks, one set of marker labels per scale as flat digit meshes ("10 cm", "1 m" and so on, no texture and no font at run time), a 24-patch chart with linear colour values, and grey and chrome balls. Labels lie flat on the disks and read from the default camera.
  - verify: `usdchecker` passes, and regenerating the file gives identical bytes.
  - size: L

## Phase 1139.2: The stage
- [ ] M1139.P2.T1 — Lookdev Stage group: floor and scale
  - files: `Gui/Resources/PyPlugs/LookdevStage.py` (new), `Gui/Resources/PyPlugs/LookdevStage.svg` (new), `Gui/GuiResources.qrc`
  - approach: a group PyPlug (see `ZRemap.py` for a group with user knobs) in the USD toolbar category, with one scene input merged with the stage. Knobs Floor Scale, Floor Color, Show References. Every size is an expression on Floor Scale divided by the project's Meters Per Unit. Labels match script names.
  - verify: a headless script switches through the four scales, and the composed stage's floor diameter in metres is right in a project at 1 and one at 0.01 metres per unit, Y-up and Z-up.
  - size: L
- [ ] M1139.P2.T2 — Lighting controls
  - files: `Gui/Resources/PyPlugs/LookdevStage.py`
  - approach: a USDLight dome with Environment (Studio, Overcast, Dusk, Custom), Environment File, Rotation and Exposure; a rectangle key and a rectangle rim light, each with a switch, exposure and angle. Balance exposures so the grey ball reads about 0.18 under each HDRI. Light size and distance follow Floor Scale and brightness does not change with it.
  - verify: a grey-ball render at 1 m and at 50 m agree within 5% in Cycles, MoonRay and Storm; switching key and rim changes the picture.
  - size: M
- [ ] M1139.P2.T3 — Camera and turntable
  - files: `Gui/Resources/PyPlugs/LookdevStage.py`
  - approach: orbit controls (Angle, Height, Distance, Focal Length) driving a USDCamera aimed at the stage centre, distance scaled by Floor Scale. Turntable adds a full turn over Turntable Frames from Turntable Start; the last frame must not repeat the first.
  - verify: at every scale the floor fits the frame at defaults, and a one-turn turntable of N frames steps by 360/N degrees.
  - size: M
- [ ] M1139.P2.T4 — Toolset entry and docs
  - files: `Gui/Resources/PyPlugs/LookdevStageToolset.py` (new), the documentation folder PyPlugs use (find with `git grep -l ZRemap`), `Tests/gui/m1139_lookdev_stage.py` (new)
  - approach: the toolset creates the group and a USDRender after it as one undo step, following `pyroToolsets.py`. The GUI script builds it, wires in a sphere, renders each scale in Storm, toggles every control and undoes.
  - verify: the script passes, and one undo removes everything.
  - size: M

**Verification gate:** full ctest green; `Tests/gui/m1139_lookdev_stage.py` passes; the stage renders with the Standard Shader Ball at all four scales in Cycles, MoonRay and Storm, and those pictures go to the user before the looks milestones build on it.

## Decisions
- 2026-12-27 — the stage is its own toolset, not part of the Pyro ones (user): it is useful for asset work too, and keeps lights and cameras out of the Pyro networks.
- 2026-12-27 — one group node holds the controls (user): chosen over loose nodes set at creation and over a separate control node.
- 2026-12-27 — the scene input starts empty (user): the user wires the asset in.
- 2026-12-27 — disk floor with edge scale markers, four scales, grey or white (user).
- 2026-12-27 — HDRI plus optional key and rim, off by default; references on a switch, off by default; orbit controls plus a turntable switch (user).
