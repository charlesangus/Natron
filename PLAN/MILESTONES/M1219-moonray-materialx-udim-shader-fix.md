# M1219 - MoonRay MaterialX UDIM Shader Fix

Goal: MoonRay's MaterialX `image` and `tiledimage` shaders read `<UDIM>` files themselves in vectorized mode, so Natron can drop its MoonRay per-tile expansion.

Blocked on: M925 - UDIM Files In Every Delegate landing (the expansion it removes lives there).

Follow-up from M925 - UDIM Files In Every Delegate (natron-executor-7, 2027-01-01). The pinned materialx_shaders (9b83c0051418, pinned in pins-image.json under openmoonray ab7c4c7e9b96) has `if (!me->mTexture) return me->mFatalColor;` in `dso/map/texture/image/image.ispc` and `tiledimage/tiledimage.ispc`. For a UDIM file `update()` leaves `mTexture` null and fills `mUdimTexture`, so vectorized rendering (what "auto" picks) shows the fatal colour on every tile; scalar mode (`image.cc:227-256`) works. M925 works around it in `Engine/Nodes/Scene/LiveTextureSceneIndex.cpp`: the MoonRay filter expands a UDIM `image`/`tiledimage` node into one image per tile (as for Storm), with a v flip and gaps ending in the missing colour. Side effect: an authored `default` no longer applies to gap tiles.

Approach sketch: change the check to `if (!me->mTexture && !me->mUdimTexture)` in both ISPC files in the openmoonray materialx_shaders fork, bump the pin (asset rebuild), then remove the MoonRay branch of the expansion and set `default` to the missing colour on gaps instead. The M925 tests in `Tests/Scene/USDRenderUdimFiles_Test.cpp` (MoonRay suite and the cross-delegate test) must still pass.

**Verification gate:** `tools/ci/remote/build.sh release --tests` green, including `USDRenderUdimFilesMoonRayTest` and `USDRenderUdimFilesTest`.
