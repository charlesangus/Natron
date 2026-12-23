# M984 - Paint Sources In Every Material Node

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

F11 - Texture Painting taught USDPreviewSurface and USDEmissiveMaterial to read a live paint source fully: UDIM tiles (one texture per tile), `premultiplied` set from `isPremultipliedPaintSource`, and failures reported through `getLiveTextureWarnings`. The other nodes that read live textures still use the older path, so a UDIM paint source becomes a single texture, alpha is not marked premultiplied, and only `getLiveTextureFailure` is reported: USDOpenPBR (added by F26 - MaterialX Rendering), USDProject3D, USDMaterialBuilder and USDShaderTweak.

Bring them in line with USDPreviewSurface. Open design point: whether a MaterialX image input should take premultiplied paint depends on how Storm, Cycles and MoonRay treat MaterialX image alpha; check each renderer before choosing.

Blocked on: F11 - Texture Painting landing (Deps M53, M311), and the check of how Storm, Cycles and MoonRay treat MaterialX image alpha.
