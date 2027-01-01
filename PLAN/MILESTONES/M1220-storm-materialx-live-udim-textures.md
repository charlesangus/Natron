# M1220 - Storm MaterialX Live UDIM Textures

Goal: a live (`natron://`) UDIM texture read by a MaterialX `image`/`tiledimage` node renders every tile in Storm, as UsdPreviewSurface live UDIM textures already do.

Follow-up from M925 - UDIM Files In Every Delegate (PR #951 review, deferred finding; natron-executor-7, 2027-01-01). Storm's MaterialX shader gen samples a UDIM texture as `sampler2D` while hdSt binds it as `sampler2DArray`, so the shader fails to compile. M925 works around it for files on disk by expanding the node into one image per tile in the Storm material filter (`Engine/Nodes/Scene/LiveTextureSceneIndex.cpp`), but leaves `natron://` sets untouched, so a live UDIM set through MaterialX still draws Storm's fallback. The fix likely reuses that expansion with the tile list the live-texture store already knows (M426 - UDIM Textures In Delegates).

Blocked on: M925 - UDIM Files In Every Delegate landing (the expansion it reuses lives there).

**Verification gate:** `tools/ci/remote/build.sh release --tests` green, with a Storm render test of a live UDIM texture through OpenPBR.
