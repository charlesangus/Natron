# M794 - Attribute From Map

A port of Houdini's Attribute from Map SOP. It samples an image into a point (or primitive) attribute on native geometry, so masks painted or comped in Natron drive scatter density, prototype choice or any other attribute. The image comes from a file or, a Natron addition, from a live node-graph image input. Points without UVs can also be looked up through a camera projection (user, 2026-12-05). Every Houdini control is ported.

References and code (2026-12-05):
- `.local/docs/houdini/nodes/sop/attribfrommap.md`:
  - Point Group, Map Source, UDIM Filename Expansion, Texture Channel, Volume Name, Export Attribute.
  - Color Settings: Color Channel, Color Influence, Visualize, Do Remap, Scale, Contrast, Contrast Rolloff, Remap Influence.
  - Filter Settings: Type, Filter Width, Wrap (Repeat / Streak / Decal), Border Color.
  - Image Settings: Invert U/V, Scale, Rotate, Translate.
  - No UVs → orthographic mapping.
- Image input pattern: `GeoDisplace::fetchImage` (`Engine/Nodes/Geometry/GeoDisplace.cpp` ~:699, `getInput(1)` + `renderImageChannel`) and `GeoDisplaceImage::sample` (~:242).
- Camera input for projection: the Scene-input camera pattern of `Engine/Nodes/Scene/USDProject3D.cpp`.

## Scope

**In:**
- GeoAttribFromMap geometry node. Inputs: Geometry (0), optional Image (1), optional Camera Scene (2). Every parameter above, with labels matching script names.
  - Map Source: a file path (with UDIM expansion), or "Image Input" to use input 1. The image input renders at the image's own format, and only the channels used are read.
  - Lookup (`lookup`, a Natron addition): UV (point or vertex `uv`), Orthographic (Houdini's fallback, with axis), Camera (project through Camera Prim `cameraPrim` on input 2 at the current frame, with Outside Value for points off-frame or behind the camera).
  - Export Attribute name and type (float or vector) per Houdini.
- Docs `Engine/Nodes/Geometry/docs/GeoAttribFromMap.md`, gtests and a GUI script.

**Out:**
- Writing volumes (Houdini's Volume Name for fluid sourcing): ported as a knob that targets a VDB volume field when the input has one. Field creation beyond that has no milestone.

**Edge cases:**
- UV Lookup with no UVs: falls back to Orthographic, as Houdini does, with a node warning.
- An image input with an infinite region of definition: node error (project rule: infinite RoD is an error).
- Camera behind points: Outside Value.

## Phase 794.1: Node

- [x] M794.P1.T1 — GeoAttribFromMap core (file and UV)
  - files: `Engine/Nodes/Geometry/GeoAttribFromMap.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoAttribFromMap.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoAttribFromMap_Test.cpp` (new)
  - approach: Every Houdini knob. Load the file through the existing image reader path used by texture nodes, plus UDIM expansion. Filtering (box, Gaussian and the rest of Houdini's Type list, as available), wrap modes, image transform, colour remap and contrast, and Export Attribute. Orthographic fallback.
  - verify: gtests. A 2×1 black/white image on a UV-mapped plane writes 0 on the left points and 1 on the right. Invert U flips them. Contrast and remap change values as documented. With no UVs, orthographic still maps.
  - size: L
- [x] M794.P1.T2 — Image input and camera lookup
  - files: `Engine/Nodes/Geometry/GeoAttribFromMap.{h,cpp}`, `Tests/GeoAttribFromMap_Test.cpp`, `Tests/gui/m794_attrib_from_map.py` (new)
  - approach: Input 1 rendered via the GeoDisplace `fetchImage` pattern. Camera lookup projects world positions through the camera's view-projection at the current frame (reading the camera from input 2's stage). Outside Value.
  - verify: gtests. A Constant image input writes its value everywhere. Camera lookup on a plane facing the camera matches UV lookup within 1e-3. Xvfb script: a Roto mask drives GeoScatter density through the node. Screenshot.
  - size: M
- [x] M794.P1.T3 — Parameter audit
  - files: report only (PR body), `.local/docs/houdini/nodes/sop/attribfrommap.md`, `Engine/Nodes/Geometry/GeoAttribFromMap.h`
  - approach: Tabulate every parameter against its knob and default.
  - verify: Every parameter heading is covered.
  - size: S

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m794_attrib_from_map.py`. `GeoAttribFromMap_Test` passes. The audit table is in the PR body. A screenshot is shared.

## Decisions
- 2026-12-05 — UV, orthographic and camera-projection lookups, plus a node-graph image input (user, grill).
- 2026-12-31 — All tasks implemented in 325232db8d on milestone/m794-attribute-from-map (unbuilt; verified in the combined F48 gate). Reads files through OIIO (no shared texture reader exists). Volume Map Source samples a VDB on the Geometry input; Texture Channel picks an EXR layer prefix; Filter Width in pixels; Wrap defaults to Streak; extra knobs: Attribute Class, Export Type, Lookup, Orthographic Axis, Camera Prim, Fit Mode, Outside Value, Reload, Image Input source. UDIM tile edits need Reload. Volume reading, Filter Width units and the extra knobs are being checked against .local/docs.
- 2026-12-31 — Gate 2 fix (15a9188415): UV/UDIM knobs renamed to UVAttribute, UVScale, UVRotate, UVTranslate, UDIMFilenameExpansion (labels match script names) (PM).
- 2026-12-31 — Gate 3 fix (3b4f8e5c89): the volume lookup limits its sample index to the edge voxels' centres, so points on a volume's edge no longer read half the background (the orthographic lookup puts edge points at u or v = 1, the volume bounds' outer face) (PM).
- 2027-01-01 — Merged into feature/f48-scatter-toolkit with F48 batch 1: PR #912 as 4b74be6445 (gate 4 53002427493 and PR CI 53016868866 green) (PM).
