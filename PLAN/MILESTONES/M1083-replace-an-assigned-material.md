# M1083 - Replace An Assigned Material

Swap a material on an asset that already has its assignments, without naming any geometry. `USDAssignMaterial` gains a Replace mode: pick the material to replace, connect or name the new one, and everything using the old one is pointed at the new one. `.local/tantive-iv` is the example: 92 direct bindings, 51 on meshes and 41 on face subsets, share 12 materials, so today the user must find each part to assign to. Code references are to origin/main on 2026-12-26; re-check them at claim. Member of F67 - Material Editing.

## Scope

**In:**
- A Mode choice on `USDAssignMaterial`: Assign (default, as today) and Replace.
- In Replace, a Replace Material pattern with the prim picker, which can match several old materials at once.
- Retargeting every direct and collection binding of a matched material, for every purpose, keeping each binding's purpose, strength, collection and face subset.
- The new material from the Material input or from Material Path, as in Assign.
- A Replace Material entry in the Scene Graph panel's row menu.
- Docs.

**Out:**
- Changing the old material's own shaders: M1080 - USDEditMaterial Node.
- Removing the old material from the scene: `USDPrune` does it.
- Limiting a replacement to part of the scene: Assign mode does that.
- Several old and new pairs in one node: chain nodes.
- Where an assigned material lands: unchanged, under the project's Materials Scope (user, 2026-12-26).

**Edge cases:**
- Old material not in the scene, or used by nothing: the scene passes through with a warning saying which.
- No new material given: the scene passes through with a warning, as in Assign.
- New material that also matches the pattern: its own bindings are left alone.
- A Material inside a matched prim path: only Material prims count as matches.
- Binding inherited from a parent prim: the parent's binding is retargeted, so its children follow.
- Binding inside a native instance: it can't be authored there, so the node warns with the instance's path and leaves it. It never binds the whole instance, which could recolour parts that used other materials.
- Bindings on point instancer prototypes that aren't inside a native instance: retargeted like any other, so every instance changes.
- Bindings in an unloaded payload: not seen, as everywhere else. Renders load them and replace them.
- Two Replace nodes in a chain, A to B then B to C: everything ends on C.
- Replacing with a `USDProject3D` material in Geometry space: each replaced prim takes its placement, as in Assign.

**Assumptions:**
- A binding relationship can be retargeted by an explicit target list in the node's layer without restating its strength metadata, which composes from below. M1083.P1.T1 proves it.

## Phase 1083.1: Replace mode

- [ ] M1083.P1.T1 — Find and retarget the bindings
  - files: `Engine/Nodes/Scene/SceneNodeAuthoring.{h,cpp}`, `Tests/Scene/USDAssignMaterial_Test.cpp`
  - approach: two helpers. One walks a stage once and returns every binding relationship targeting any of a set of materials, on prims of any type, including `GeomSubset`, skipping instance proxies but reporting them. The other authors a new explicit target list for each, replacing only the material target of a collection binding. Use USD's binding API to parse names, not string matching.
  - verify: gtest — on a stage with direct, collection, full, preview and weaker-than-descendants bindings on meshes and subsets, `ComputeBoundMaterial` gives the new material for each purpose, and strength metadata and collections are unchanged; a prim bound to a third material is untouched.
  - size: L

- [ ] M1083.P1.T2 — Add the mode to USDAssignMaterial
  - files: `Engine/Nodes/Scene/USDAssignMaterial.{h,cpp}`, `Tests/Scene/USDAssignMaterial_Test.cpp`
  - approach: add the Mode and Replace Material knobs. Replace hides Prim Pattern, Purpose and Strength; Assign hides Replace Material. Branch in `renderScene()` where matches are gathered, and share the material graft and its messages. Add the mode, pattern and found bindings to the layer's cache facts, and keep the walk in a memo keyed by the scene's structure as `WalkMemo` is, noting that a retargeted binding upstream must invalidate it. Pass replaced prims to the volume-grid check.
  - verify: gtest — each edge case in Scope has a test, except the projection one; a transform edit upstream doesn't repeat the walk, and an upstream rebind does; every existing test passes unchanged.
  - size: L

- [ ] M1083.P1.T3 — Place geometry-space projections on replaced prims
  - files: `Engine/Nodes/Scene/USDAssignMaterial.cpp` (`readProjectionPlacement` ~400), `Tests/Scene/USDAssignMaterial_Test.cpp`
  - approach: feed the prims whose resolved material changed into the placement code Assign uses. For a retargeted parent binding, that is the children that inherit it and not those with a stronger one.
  - verify: gtest — two meshes at different places that used the old material each get their own placement; a sibling with its own binding gets none.
  - size: M

## Phase 1083.2: Reaching it

- [ ] M1083.P2.T1 — Replace Material in the Scene Graph panel
  - files: `Gui/SceneGraphPanel.cpp` (`showRowMenu` ~3055), `Gui/SceneSelectionActions.{h,cpp}`, new `Tests/gui/scene_replace_material.py`
  - approach: an entry for selected Material prims, or prims with a bound material, which it names. It creates a `USDAssignMaterial` after the viewed node in Replace mode with the pattern filled in, and opens its panel, as one undo step. Keep it beside the Edit Material entry of M1080 - USDEditMaterial Node if that has landed; share the lookup of a prim's bound material. When disabled, its tooltip says why.
  - verify: a new GUI script triggers the entry on a material, a mesh and a face subset and finds the node, its mode and its pattern; one undo removes it.
  - size: M

- [ ] M1083.P2.T2 — Check it in the UI, and document it
  - files: `Tests/gui/scene_replace_material.py`, `Engine/Nodes/Scene/docs/USDAssignMaterial.md`
  - approach: extend the script to the whole workflow at 1920x1080 under Xvfb, with a small asset written by the script as `scene_assign_material.py` does: use the menu entry on a mesh, connect a new material, and check the viewer and the flattened scene. Save and reload.
  - verify: the script passes; screenshots of the panel in Replace mode and of the viewer before and after go to the user, one file each.
  - size: M

**Verification gate:** the release gate is green; `USDAssignMaterial_Test` and `USDEditMaterial*_Test` pass; `scene_assign_material.py` and `scene_replace_material.py` pass under Xvfb; the user OKs the screenshots. The UAT of F67 - Material Editing includes replacing one Tantive material.

## Decisions

- 2026-12-26 — **A mode on USDAssignMaterial, not a new node (user):** nothing new to learn. The assignments are retargeted and the old material stays in the scene unused.
- 2026-12-26 — **Instances are reported, not bound whole (cat-plan):** Assign may bind a whole instance because the user named it. Replace must not change parts the user didn't ask about.
