# M1207 - Lazy Texture Channel Range Scan

**Blocked on:** elaboration at claim time.

M287 - Utility Renderer Displacement made every Natron Utility texture load compute per-channel min/max (`channelMin`/`channelMax`, used to bound displacement) with an extra full parallel pass over the pixels. Only displacement textures need it. Make the scan lazy: compute it on the first bound query, cache it, and make it stop-aware. From PR #927's round-1 review (finding 6, deferred).

Code: `Engine/Nodes/Scene/Utility/UtilityTextures.{h,cpp}` (the load path and the range scan), plus the bound functions in `UtilityDisplacement.cpp` and `UtilityMaterial.cpp` that read the range.
