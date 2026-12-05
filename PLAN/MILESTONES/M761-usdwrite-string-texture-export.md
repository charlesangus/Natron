# M761 - USDWrite String Texture Export

USDWrite exports live textures by rewriting `natron://` URIs through `UsdUtilsModifyAssetPaths`
(`Engine/Nodes/Scene/USDWrite.cpp` ~2043-2066 on `origin/feature/f2-native-shader-networks`).
That call only visits `asset`-typed values. The native Cycles `image_texture` `filename` is a
`string` input (`Shaders/manifest/cycles.json`, `"type": "string"`). When a scene authors it as a
string, a written stage keeps the `natron://` string, which nothing outside Natron can read and
no texture file backs. Hand-authored or imported Cycles materials do this, and so do
builder-authored ones whose filename knob holds a path; M355's USDShaderTweak then swaps an image
into them and keeps the string type (`USDShaderTweak.cpp` ~1643). This milestone makes USDWrite
export and rewrite string-typed inputs that the shader manifests mark as image files. It uses the
same `ShaderAuthoring::findImageSettings` lookup M355 uses (`Shaders/ShaderAuthoring.cpp` ~1365),
and adds a round-trip test. It also confirms whether builder-authored Cycles image textures with a
live source have the same gap. From the code they do not: `authorImage` (`ShaderAuthoring.cpp`
~604) always authors the live URI as `SdfValueTypeNames->Asset`. Requested in the 2026-12-03T09:00
inbox entry (refs M355 - Shader Tweak Node, M343 - Live Textures In Delegates, F2 - Native Shader
Networks). The code it touches exists only on the F2 branch, so it ships with F2.

## Scope

**In:**
- In every layer USDWrite writes (layered sidecars and the flattened file), find each `inputs:<name>` property holding a `string` value (default and time samples) whose shader's `info:id` and `<name>` make `ShaderAuthoring::findImageSettings` return true. Treat a `natron://` value there exactly as the asset path visitor does: export and rewrite to the exported file (relative or absolute by Path Mode) when Export Live Textures is on, warn as unexported when it is off, and warn as stale when no live texture of the scene authors it.
- The rewritten value stays a `string`, so the input keeps the type its shader reads.
- Deleted-source handling: a string image input naming a deleted source's URI is reported in the same "materials without deleted sources" warning. The input is cleared to its manifest default, because a native image node, unlike `UsdUVTexture`, has no fallback colour to fall back on.
- A round-trip test: export, reopen the written file with plain USD (no Natron resolver), and check that the string points at an existing EXR whose pixels match the source.
- A test confirming that a builder-authored Cycles `image_texture` with a live source is asset-typed and already rewritten.
- Update the `USDWrite.h` comment (~83) and `Engine/Nodes/Scene/docs/USDWrite.md` to say native image inputs are exported too.

**Out:**
- String inputs the manifests do not mark as image files (any other `string` holding `natron://` by accident): left alone.
- MaterialX or OSL file inputs: not on the manifests' image list today; a manifest entry would bring them in automatically.
- Changing the builder to author string-typed URIs, or the tweak to change types: unchanged.
- Non-`natron://` string file paths (plain files on disk): not rewritten for Path Mode in this milestone (see Decisions).

**Edge cases:**
- An `over` in a layered sidecar that authors only `inputs:filename`, with `info:id` in a weaker layer or the referenced file: resolve the shader id from the composed scene at that prim path (`SceneOps::compose(scene)`), not from the written layer alone.
- Flatten mode inlines referenced stacks under class prefixes (`inlinedStackPrefix`): look the id up on the inlined layer itself, where the whole definition is present after flattening.
- Animated live sources: each time sample's URI maps to its own per-frame file (`planLiveTextureExports` ~336), exactly as for assets.
- The same URI in an asset input and a string input: exported once (`needed` flag), both rewritten.
- A MoonRay or other manifest's string image input: covered by the same lookup without per-renderer code.
- `findImageSettings` is "any thread" and cached; call it from the write thread.

**Assumptions:**
- The shader manifests' `image_inputs` entries (e.g. `cycles_layout.json` ~361-390, `"filename"`) are the full list of image-file inputs to treat this way.
- Work and PRs target `feature/f2-native-shader-networks` (F2 is in UAT); read and write code there, not on `main`.

## Decisions

- 2026-12-04 — Only `natron://` strings are rewritten, not plain string file paths: the request is about URIs no one outside Natron can read. Rewriting plain string paths for Path Mode would change files that work today. That can be a follow-up if wanted.
- 2026-12-04 — No builder change: builder-authored live images are already `asset`-typed (`authorImage` ~604), so the gap is confined to string-typed inputs. P1.T2's test pins that.

## Phase 761.1: Export string image inputs

- [ ] M761.P1.T1 — Export and rewrite natron:// URIs in string image inputs
  - files: `Engine/Nodes/Scene/USDWrite.cpp` (`finish` lambda ~2032-2067, `removeTexturesReading` ~414, `namesOneOf` ~395, write loop ~2190), `Engine/Nodes/Scene/USDWrite.h` (~83), `Engine/Nodes/Scene/docs/USDWrite.md`, `Tests/Scene/USDWrite_Test.cpp`
  - approach: (branch `origin/feature/f2-native-shader-networks`) factor the `natron://` branch of the `UsdUtilsModifyAssetPaths` callback into a helper that returns the rewritten path and records `needed`, `staleLiveTextures` or `unexportedLiveTextures`. After that call in `finish`, traverse the layer's property specs: for each `inputs:<name>` attribute whose type is `string` (default and every time sample) and whose value starts with `kLiveTextureScheme "://"`, find the prim's shader id. Read `info:id` from the layer first, else from a map of prim path → `info:id` built once per write from `SceneOps::compose(scene)` before the layers are released. If `ShaderAuthoring::findImageSettings(id, name, &settings)` is true, set the rewritten string with `SetField` / `SetTimeSample`. Extend `removeTexturesReading` / `namesOneOf` so a string image input naming a deleted source is reported. For such an input, clear the authored value instead of removing the shader. Keep everything inside the existing `SceneWriteBarrier::ReadScope`. Follow the comment policy and mention no other application.
  - verify: new tests in `Tests/Scene/USDWrite_Test.cpp` under `USDWriteLiveTextureTest`: (a) `AStringImageInputIsExportedAndRewritten`: a hand-authored Cycles `image_texture` with a string `inputs:filename` (reuse the fixture pattern of `USDShaderTweakImageCyclesTest::buildHandAuthoredGraph`, `Tests/Scene/USDShaderTweakImage_Test.cpp` ~460), USDShaderTweak swapping a Constant into it, and USDWrite with Export Live Textures on, in both layered and flattened modes. Reopen the written file with `UsdStage::Open`. The input is still `string`, does not start with `natron://`, resolves to an existing `.exr` in `<name>_textures/`, and its pixel at the centre is the Constant's colour (read with OIIO). (b) With Export off, the string stays `natron://` and the write warns as for assets. (c) An animated source writes one file per frame and per-frame string samples. (d) A string `natron://` in a non-image string input is untouched.
  - size: L

- [ ] M761.P1.T2 — Pin that builder-authored Cycles image textures are already exported
  - files: `Tests/Scene/USDMaterialBuilderExport_Test.cpp`
  - approach: (branch `origin/feature/f2-native-shader-networks`) add a test beside `AFlattenedExportHoldsBothRenderersNetworksTheInterfaceAndTheLiveTexture` (~297) that exports the builder's Cycles `image_texture` (`kImageTexture` ~66) fed by a live Constant, with Export Live Textures on. Check that the written `inputs:filename` is `asset`-typed, that its path is not `natron://`, and that the file exists. If the test shows a gap, report it in the PR and fix it under P1.T1's helper, not with a builder change.
  - verify: `USDMaterialBuilderExportTest.ABuilderImageTextureIsExportedAsAnAsset` passes in layered and flattened modes.
  - size: M

**Verification gate:** F2 branch CI green; a remote gate on the F2 branch passes the full ctest including the new `USDWriteLiveTextureTest.*String*` tests, `USDMaterialBuilderExportTest.*` and `USDShaderTweakImage*`; the change is included in F2's UAT AppImage with a steps line (write a swapped Cycles image to USD, quit, open the written file with USDRead in a new session and see the texture render in Cycles).
