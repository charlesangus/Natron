# M1061 - Lens Maps In Mesh Texture Bake

Stub.

**Goal:** a camera projection with lens distortion (F34 - Scene Lens Distortion) bakes the distorted projection when USDWrite bakes textures onto meshes that have their own UVs.

**Context:** main's texture bake (`Engine/Nodes/Scene/MaterialBake.cpp`, CPU projection used by `USDWriteFiles.cpp` `bakeProjections` for meshes with their own UVs) does not read the lens maps that F34 added to `LiveTextureStore` (`getLensMap()`, `prepareWithLensMaps`). Found while merging main into `feature/f34-scene-lens-distortion` (a8a2fe67de): the two features met in the merge and the bake path ignores distortion. The projection shader path (`natronProject3D.glslfx`) and the UV-less export path already honour it.

**Blocked on:** F34 - Scene Lens Distortion landing on main.
