# M825 - Icons For Remaining Native Nodes

M655 - Geometry Submenus And Node Icons gave every geometry node an icon and added `Tests/gui/node_icons_present.py`, which scans the native NodeSpecs and fails when a node's menu entry has a null icon, except for the nodes in its `KNOWN_MISSING` set. 33 native nodes are still listed there (inbox entry 2026-12-07T10:30:00Z said 37; the set read from the script has 33): the Metadata nodes, the OCIO nodes, the VDB nodes with VolumeWrangle, the channel nodes Shuffle, ShuffleCopy, AddLayers and RemoveLayers, Read, AppendClip, LoopBegin, LoopEnd and TypedPassthrough. This milestone draws a centred icon for each, empties `KNOWN_MISSING` and makes the script fail on any native node without one. Origin: user, 2026-12-07.

Read on 2026-12-07: M655's code (the script, `tools/icons/`, the `NativeNodes/` PNGs and the submenu work) is on `origin/feature/f44-ui-polish-batch-iii` and not yet on main. This milestone starts from that branch, so it follows F44's merge to main (or branches from the Feature branch).

## Scope

**In:**
- An SVG source in `tools/icons/src/` for each of the 33 nodes in `KNOWN_MISSING`, rendered by `tools/icons/render_node_icons.py` to `Gui/Resources/Images/NativeNodes/<Node>.png` (128x128, content centred).
- An `.icon = NATRON_IMAGES_PATH "NativeNodes/<Node>.png"` line in each node's `kNodeSpec`.
- Credit lines in `tools/icons/src/SOURCES.txt` for glyphs taken or adapted from Lucide (ISC), as M655 did; icons drawn for Natron fall under its "all other" line.
- Emptying `KNOWN_MISSING` in `Tests/gui/node_icons_present.py` and dropping the stale-entry check that only exists for the set, so any native node without an icon fails.
- Cryptomatte, added by M290 - Native Cryptomatte Keyer after this milestone was planned (inbox 2026-12-19).

**Out:**
- Icons for the Deep, geometry and USD nodes that already have one, and re-centring existing icons (M654 - Centred Node Icons).
- Submenu or grouping changes (M655 - Geometry Submenus And Node Icons, M656 - Toolbar Context Modes).
- Node documentation and tooltips.

**Edge cases:**
- The two Shuffle-header nodes (Shuffle, ShuffleCopy) share `Engine/Nodes/Channel/Shuffle.h` with two `NodeSpec` literals: each gets its own `.icon` line, and its own glyph (ShuffleCopy reads as a Shuffle with a copy mark).
- Nodes of a family are told apart by a shared base shape plus one small mark, so a column of Metadata or VDB icons is not a column of identical squares at 24 px.
- `Read` is a native node with its spec in `Engine/Nodes/IO/NativeRead.h`; its id macro is in `Engine/EffectInstance.h`.
- A node that has a menu entry only in some builds (VDB with OpenVDB off) still gets its PNG and `.icon` line; the script already tolerates IDs not registered in a build.

**Assumptions:**
- Drawing is by hand-written SVG on a 24x24 viewBox with `stroke="currentColor"`, 2 px round stroke, as the existing sources in `tools/icons/src/`, using vendored Lucide glyphs (`Gui/Resources/Icons/lucide/`, for example `repeat.svg`, `file-play.svg`, `layers.svg`, `tags.svg`, `blend.svg`) as bases where one fits.
- `tools/icons/render_node_icons.py` runs in the natron-dev image with one of its rasterisers (cairosvg, rsvg-convert or PySide6 QtSvg); the PNGs are checked in. The `NodeIconCentring` ctest checks them.

## Phase 825.1: Draw the icons

- [x] M825.P1.T1 — Metadata family icons (c73cabcd77)
  - files: new `tools/icons/src/Metadata{Compare,Contribute,Copy,Modify,Remove,TimeCode,View}.svg`; `Gui/Resources/Images/NativeNodes/Metadata*.png` (rendered); `Engine/Nodes/Metadata/Metadata{Compare,Contribute,Copy,Modify,Remove,TimeCode,View}.h` (each `kNodeSpec`: add `.icon`); `tools/icons/src/SOURCES.txt`
  - approach: a shared tag glyph (after Lucide `tags`/`tag`) as the base, with one mark each: compare (two arrows or an equals/not-equals), contribute (an arrow into the tag), copy (a second tag behind), modify (a pencil stroke), remove (a cross), TimeCode (a clock face or `00:00` ticks), View (an eye). Add the `.icon` line after `.grouping` in each spec, in the field order of `Engine/Nodes/Geometry/GeoDelete.h`'s spec. Render with `tools/icons/render_node_icons.py MetadataCompare MetadataContribute ...`. Add SOURCES.txt lines for each Lucide-derived glyph.
  - verify: the seven PNGs exist, are 128x128 and pass `python3 tools/icons/recentre_icons.py --check Gui/Resources/Images/NativeNodes`; a montage of the seven at 24 px and at 64 px is opened and looked at (kept out of the repo) and the marks are distinguishable. The nodes compile (syntax check, since the edit is one field per spec).
  - size: M

- [x] M825.P1.T2 — OCIO family icons (d81acef849)
  - files: new `tools/icons/src/OCIO{CDLTransform,ColorSpace,Display,FileTransform,LookTransform}.svg`; `Gui/Resources/Images/NativeNodes/OCIO*.png`; `Engine/Nodes/OCIO/OCIO{CDLTransform,ColorSpace,Display,FileTransform,LookTransform}.h` (`kNodeSpec`); `tools/icons/src/SOURCES.txt`
  - approach: a colour-wheel or swatch base (after Lucide `palette`/`swatch-book`) with one mark each: CDL (three slope/offset/power sliders), ColorSpace (two arrows swapping between two swatches), Display (a monitor with a swatch, after Lucide `monitor`), FileTransform (a page with a swatch, after `file`), LookTransform (an eye over a swatch, after `eye`). Same spec edit and render steps as M825.P1.T1.
  - verify: the five PNGs exist, are 128x128 and pass the `recentre_icons.py --check` run; the 24 px montage is looked at; the specs compile.
  - size: M

- [x] M825.P1.T3 — Channel, Time, Loop, IO and passthrough icons (81f265361e)
  - files: new `tools/icons/src/{AddLayers,RemoveLayers,Shuffle,ShuffleCopy,Read,AppendClip,LoopBegin,LoopEnd,TypedPassthrough}.svg`; matching PNGs in `Gui/Resources/Images/NativeNodes/`; `Engine/Nodes/Channel/AddLayers.h`, `Engine/Nodes/Channel/RemoveLayers.h`, `Engine/Nodes/Channel/Shuffle.h` (two specs), `Engine/Nodes/IO/NativeRead.h`, `Engine/Nodes/Time/AppendClip.h`, `Engine/Nodes/Loop/LoopBegin.h`, `Engine/Nodes/Loop/LoopEnd.h`, `Engine/Nodes/TypedPassthrough.h`; `tools/icons/src/SOURCES.txt`
  - approach: AddLayers and RemoveLayers share a stacked-layers base (Lucide `layers`) with a plus and a minus; Shuffle is two crossing arrows over three channel bars, ShuffleCopy the same with a copy corner; Read is a film frame with an arrow into the node (after Lucide `file-play` or `log-in`); AppendClip is two clips end to end with an arrow; LoopBegin and LoopEnd are the circular arrow already used by GeoSolverBegin/GeoSolverEnd (after Lucide `repeat`) with an opening or closing bracket, so the pair reads as a pair and not as the geometry solver; TypedPassthrough is a straight arrow through a bracket. Spec edit and render as in M825.P1.T1; both `Shuffle.h` specs get their own line.
  - verify: nine PNGs exist, 128x128, pass the centring check; the 24 px montage is looked at, with the pair icons clearly related and not identical to GeoSolverBegin/End; the specs compile.
  - size: M

- [x] M825.P1.T4 — VDB and VolumeWrangle icons (8be32d3ec6)
  - files: new `tools/icons/src/VDB{Analysis,Combine,Convert,FromParticles,FromPolygons,Read,Rename,Resample,ReshapeSDF,SmoothSDF,Write}.svg` and `VolumeWrangle.svg`; matching PNGs in `Gui/Resources/Images/NativeNodes/`; `Engine/Nodes/Geometry/VDB{Analysis,Combine,Convert,FromParticles,FromPolygons,Read,Rename,Resample,ReshapeSDF,SmoothSDF,Write}.h`, `Engine/Nodes/Geometry/VolumeWrangle.h`; `tools/icons/src/SOURCES.txt`
  - approach: reuse the voxel-cloud motif of the existing `natron/vdb.svg` glyph in `Gui/Resources/Icons/` (a solid cloud breaking into voxel squares) as the base, with one mark each: Analysis (a magnifier or a chart tick), Combine (two overlapping clouds), Convert (an arrow between a cloud and a mesh triangle), FromParticles (dots feeding the cloud), FromPolygons (a triangle feeding the cloud), Read and Write (the arrow in and out, as the Read icon of M825.P1.T3), Rename (a text caret), Resample (a grid of different density), ReshapeSDF (a morphing outline), SmoothSDF (a soft wave edge), VolumeWrangle (the prompt of `GeoWrangle`'s icon over the cloud). Spec edit and render as in M825.P1.T1.
  - verify: twelve PNGs exist, 128x128, pass the centring check; the 24 px montage is looked at, the VDB family reads as a family and each member is distinguishable; the specs compile.
  - size: M

- [x] M825.P1.T5 — Cryptomatte icon (d0c4ead83d)
  - files: new `tools/icons/src/Cryptomatte.svg`; `Gui/Resources/Images/NativeNodes/Cryptomatte.png` (rendered); `Engine/Nodes/Keyer/Cryptomatte.h` (`kNodeSpec`: add `.icon`); `tools/icons/src/SOURCES.txt`; `Tests/gui/node_icons_present.py` (drop Cryptomatte from `KNOWN_MISSING`, where M907 - Main GUI Script Failures put it)
  - approach: M290 - Native Cryptomatte Keyer added the node after this milestone was planned. Draw a glyph in the keyer icons' style (M949 - Keyer Node Icons, if it has landed), for example a matte of coloured ID patches with a picker mark, and render it like the others.
  - verify: the PNG exists, is 128x128 and passes `recentre_icons.py --check`; the 24 px montage is looked at; the spec compiles.
  - size: M

- [x] M825.P1.T6 — CardProject25D and texture-paint icons (69c0481e2f)
  - files: new `tools/icons/src/{CardProject25D,USDTexturePaint,USDLayerTexturePaint}.svg`; matching PNGs in `Gui/Resources/Images/NativeNodes/`; each node's `kNodeSpec` (`git grep -ln '"CardProject25D"\|"USDTexturePaint"\|"USDLayerTexturePaint"' Engine` for the spec headers); `tools/icons/src/SOURCES.txt`
  - approach: these three joined `KNOWN_MISSING` after planning: CardProject25D from F25, and the two texture-paint nodes from F11 - Texture Painting. CardProject25D is a card or plane with a projection frustum. USDTexturePaint is a brush over a UV-checker square. USDLayerTexturePaint is the same brush over stacked layers, so the pair reads as related. Match the style of the existing Scene/USD node icons. Spec edit and render as in M825.P1.T1.
  - verify: three PNGs exist, 128x128, and pass the centring check; the 24 px montage is looked at; the specs compile.
  - size: M

## Phase 825.2: Make the check strict

- [x] M825.P2.T1 — Empty KNOWN_MISSING and fail on any missing icon (9bd07a946b)
  - files: `Tests/gui/node_icons_present.py` (the `KNOWN_MISSING` set and its three uses: the unexpected/known split, the `KNOWN_MISSING <= native` check, the stale check, and the docstring that describes the list)
  - approach: delete the set and the checks that exist only for it, so `iconless` must be empty: `check(not iconless, "every native node's menu entry has an icon (iconless %r)" % iconless)`. Rewrite the docstring sentence about `KNOWN_MISSING` to say that a native node without an icon fails. Do not add an allowlist for nodes with no menu entry: the script already reports those and only checks entries that exist.
  - verify: the script run on an AppImage built with phase 1 passes with no iconless entry; run against the pre-phase build it fails and names the missing nodes (done once, as a control, from the previous gate's AppImage, not a separate build).
  - size: M

**Verification gate:** a remote `build.sh --gui` run with `Tests/gui/node_icons_present.py` green with an empty `KNOWN_MISSING`, the `NodeIconCentring` ctest green, and the full ctest suite green. The 24 px and 64 px montages of the 33 new icons (one file per family) go to the user for approval before sign-off.

## Decisions

- 2026-12-24 — Freshness check at claim: `KNOWN_MISSING` on the F51 branch holds 37 nodes: the 33 planned, plus Cryptomatte (P1.T5), CardProject25D, USDTexturePaint and USDLayerTexturePaint. P2.T1's strict check needs every one, so P1.T6 covers the last three. M981 - Icons For CardProject25D And Cryptomatte is then fully covered: its two USD settings nodes already have icons, since they are not in `KNOWN_MISSING`. A change-request to cancel it is filed.
- 2026-12-24 — Gate1 (run 51686470478) showed seven native nodes that had no icon and were never on the allowed-without-icon list: EdgeClamp, EdgeDetail, EdgeDistort, EdgePushVector, EdgeSmear, USDMaterialSettings and USDRenderGeometrySettings. Icons drawn in dcc3475fde in the same monochrome stroked style. Their montages were added to the pending approval question.
- 2026-12-25 — The user reviewed the labelled montages and asked for two redraws: VDBAnalysis ("looks like rain"), and the texture paint nodes, which need a paintbrush (USDTexturePaint, USDLayerTexturePaint). The other icons are accepted.
- 2026-12-25 — The user approved redraw 3 (b9a7086de0). VDBAnalysis is the cloud, broken around a magnifier. The texture paint icons are the Roto brush over the Geo cube (lucide box), the USD grouping icon and the lucide layers icon, and GeoTexturePaint was redrawn the same way. Draft PR #824 is open against F51 and under review; the gate runs after the review fixes.
- 2026-12-25 — Gate3 green on df5778b4fd (ctest 1706, node_icons_present 14/14). PR #824 is marked ready, and PR CI is running.
