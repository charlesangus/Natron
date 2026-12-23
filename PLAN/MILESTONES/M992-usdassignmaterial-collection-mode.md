# M992 - USDAssignMaterial Collection Mode

`SceneNodeAuthoring::authorCollectionBinding`, used by USDAssignMaterial, never overrides the input collection's `mode`. If the input already has a collection with the node's own binding name in `expression` mode, USD ignores the paths the node writes. Rare. M567 - USD Light Linking fixes the same bug for USDLightLink and USDCollection with `overrideCollectionMode()`; USDAssignMaterial needs a field on the binding spec, an entry in its cache facts and a test. From natron-executor-5's inbox entry of 2026-12-21; read from code, not reproduced.

## Scope

**In:**
- Call M567's `overrideCollectionMode()` for the node's own collection before authoring the binding.
- A field on `SceneCollectionBinding` (or the `mode` handed to the helper) and an entry in USDAssignMaterial's cache facts (`Engine/Nodes/Scene/USDAssignMaterial.cpp` ~1204-1234).
- A test with an input collection in `expression` mode.

**Out:**
- USDLightLink and USDCollection (M567).
- `USDRenderGeometrySettings`' holdout binding (`USDRenderGeometrySettings.cpp` ~799) also calls `authorCollectionBinding`; it gets the fix for free if the override lives in `authorCollectionBinding`, but its tests are not this milestone's.

**Edge cases:**
- Dependency: `overrideCollectionMode` is not on main (93424c738d). It is on `origin/feature/f38-scene-authoring-and-lighting` (`Engine/Nodes/Scene/SceneNodeAuthoring.cpp` ~2361, declared `SceneNodeAuthoring.h` ~567-578, used at `USDLightLink.cpp` ~1203/1312 and `USDCollection.cpp` ~284). Needs M567 merged.
- Confirmed on main: `authorCollectionBinding` (`SceneNodeAuthoring.cpp` ~2363) applies `UsdCollectionAPI::Apply(root, name)`, authors expansion rule, includes and excludes, and never touches the `mode` attribute.
- A collection that exists with another name is untouched.

**Assumptions:**
- The collection's pre-existing mode can be read from the prim in the author callback, as M567's call sites do; if M567 passes it in through the binding spec instead, follow its shape.

## Phase 992.1: Override the mode

- [ ] M992.P1.T1 — Failing test: a pre-existing expression-mode collection is overridden
  - files: `Tests/USDAssignMaterial_Test.cpp` if present, else the file holding USDAssignMaterial tests (grep `USDAssignMaterial` under `Tests/`), `Tests/SceneTestEffect.h`
  - approach: author an input layer with a collection named like the node's binding (`getBindingName(getFullyQualifiedName())`) in `expression` mode, bind a material to a prim path, compose and assert `UsdShadeMaterialBindingAPI::ComputeBoundMaterial` on the target prim returns the material. Cases: with the pre-existing collection, and without.
  - verify: fails on current main for the first case.
  - size: M
- [ ] M992.P1.T2 — Author the override and fold it into the cache facts
  - files: `Engine/Nodes/Scene/SceneNodeAuthoring.h/.cpp` (`SceneCollectionBinding`, `authorCollectionBinding`), `Engine/Nodes/Scene/USDAssignMaterial.cpp` (author lambda ~1165-1180, facts ~1204-1234)
  - approach: read the input collection's mode for `roots` in the same pass that fills `existingBindings`, store it on the binding spec, call `overrideCollectionMode(prim, &spec)` in `authorCollectionBinding`, and `facts.appendString` the mode so the layer memo keys on it.
  - verify: T1 passes; existing USDAssignMaterial tests green.
  - size: M

**Verification gate:** merge M567 into the branch first, then remote gate `tools/ci/remote/build.sh fast --tests`, PR CI green. Not applicable: GUI bench, screenshots.
