# M800 - Shader Network File Knobs

File-path shader parameters become proper file knobs, with a file picker and a Reload button, instead of free-text strings. MoonRay `asset` parameters, preview `asset` parameters and USDShaderTweak rows on `asset` inputs already become `KnobFile`; the gap is Cycles, whose `string` parameters map to `KnobString`, so `image_texture` and `environment_texture` `filename` (and tweak rows on them, a USD `string`) are text fields. The milestone adds a way to author a File knob that writes a plain string, flags image-path attributes in the manifest layout, gives each file knob picker filters and a Reload button like USDRead and USDVolume, and makes Reload actually refresh Hydra's path-keyed texture cache. It also folds in two follow-ups from the F2 - Native Shader Networks review (PR #568): a dedicated USDMaterialBuilder icon, and marking the MoonRay Dwa glitter textures as image inputs. Source: user UAT feedback on F2 (2026-12-05). Epic E9 - USD And 3D; ships standalone after F2 - Native Shader Networks lands (code on `feature/f2-native-shader-networks`).

## Scope

**In:**
- A File knob that authors as a USD `string` (Cycles) as well as `asset`, in the shader network authoring layer.
- A manifest attribute flag (`image=true` in the layout JSON) that turns a string parameter into a File knob; set for Cycles `image_texture` and `environment_texture` `filename`.
- Picker filters (`setFileExtensions`, `setOpensSequences`) on shader file knobs, and a Reload button per file knob.
- Reload makes Hydra re-read a changed file despite the path-keyed texture cache.
- USDShaderTweak rows on file-like string inputs become file knobs.
- A dedicated USDMaterialBuilder icon in the NativeNodes icon style.
- MoonRay Dwa glitter textures (`glitter_texture_A/B`, `fallback_glitter_texture_A/B`) marked as `image_inputs`, with a render test.
- Optional: an Asset type on `ShaderParameter`.
- UAT-ready GUI checks in the gate.

**Out:**
- OCIO colour-space menus for texture colour spaces: M801 - Shader Network OCIO Colour Knobs.
- Live-image (`natron://`) wiring for other shader parameters: unchanged.
- Backward compatibility with projects that hold the old string knobs: none (clean break).

**Edge cases:**
- Empty path: no texture authored, as today; Reload on an empty path is a no-op.
- Sequence paths (`%04d`, `####`): the picker opens sequences only where the renderer reads them; elsewhere a single file.
- Relative and project-variable paths (`[Project]`): expand as KnobFile does elsewhere before the path reaches the renderer.
- The same file used by several nodes: Reload on one refreshes every user of the path.
- A `string` parameter that is not a file (names, spaces) stays a String knob.
- A file that changed on disk with the same path and no Reload: not detected (a change needs Reload or a project reload).

**Assumptions:**
- This touches the same NetworkNode knob-kind code (`NetworkKnobKind`, `createAttributeKnob`) as M801 - Shader Network OCIO Colour Knobs; the two are sequenced by whoever lands second rebasing, and neither depends on the other's result.
- Reload cache-busting is the risky part: Hydra's Storm texture cache is keyed by path. The first task researches the mechanism (a path-keyed hash or mtime suffix like the `natron://` URIs' hash, or an explicit texture registry invalidation) before any code is written; the design below the T1 may change with its answer.
- MoonRay's glitter loader may not resolve `natron://` URIs through the live texture resolver; P4.T1 confirms this first, and if it does not, the marking is dropped and the finding reported (the phase becomes a note, not a code change).

## Phase 800.1: Reload mechanism research

- [ ] M800.P1.T1 — Settle how Reload forces Hydra to re-read a changed file
  - files: `Engine/Nodes/Scene/LiveTextureStore.*`, `LiveTextureResolver.h`, `Engine/Nodes/Scene/USDRead.cpp` (Reload bracket ~537-550), `USDVolume.cpp`, `Engine/KnobFile.cpp` (`createReloadButton` ~88, `reloadFile` ~102), the Hydra scene-index/render-delegate code that authors texture paths for Cycles, MoonRay and Storm; USD docs in `~/git/Natron/.local/docs`
  - approach: read how each delegate caches textures (Storm by asset path, Cycles `ImageManager`, MoonRay texture cache) and decide one mechanism that works for all three: an mtime/size hash appended to the authored path as the `natron://` URIs do, a texture-resource invalidation call, or a scene-index dirty of the material. Record the choice and why in a Decisions bullet; do not write code.
  - verify: a short written finding in the milestone's Decisions naming the mechanism and its per-delegate cost; the choice is exercised by a throwaway probe against a Cycles render of a texture changed on disk (the probe is not committed).
  - size: L

## Phase 800.2: File knobs in the authoring layer

- [ ] M800.P2.T1 — Author a File knob as a string or an asset
  - files: `Engine/Nodes/Scene/Shaders/ShaderAuthoring.cpp` (`inputValueType` ~1245, File mapping), `Engine/Nodes/Network/NetworkNode.h` (`NetworkAttribute`), `Engine/Nodes/Network/NetworkNode.cpp` (File case ~204)
  - approach: add an authored-as-string field to the attribute so a File knob maps to `SdfValueTypeNames->String` for a `string` port type and stays `Asset` for `asset`; the value path (`ShaderAuthoring` ~635 and ~835 knob reads) writes an `std::string` either way. Use a File knob's stored path unmodified except for the existing variable expansion.
  - verify: extend `Tests/Scene/ShaderNode_Test.cpp` with a case that a File knob on a string port authors a `string`-typed input holding the path, and one on an asset port authors an `asset`.
  - size: M
- [ ] M800.P2.T2 — Flag image-path attributes in the manifest layout and map them to File
  - files: `Engine/Nodes/Scene/Shaders/ShaderManifest.cpp` (`string` mapping ~396, `readImageInputs` ~797, layout parse), `ShaderManifest.h`, `Engine/Nodes/Scene/Shaders/manifest/cycles_layout.json` (`image_texture` ~221, `environment_texture` ~380)
  - approach: a per-attribute `"image": true` flag in the layout; when set on a `string` attribute, the knob kind becomes File with the authored-as-string field from T1. Flag by attribute in JSON, never by name in code. Set it on the Cycles `filename` attributes.
  - verify: `ShaderNode_Test` (ShaderManifest layout) asserts that Cycles `image_texture` `filename` and `environment_texture` `filename` have knob kind File and that a plain `string` attribute stays String.
  - size: M
- [ ] M800.P2.T3 — File knobs for USDShaderTweak rows on image-path string inputs
  - files: `Engine/Nodes/Scene/USDShaderTweak.cpp` (row building), `Tests/Scene/USDShaderTweak_Test.cpp`, `Tests/Scene/USDShaderTweakRenderers_Test.cpp`
  - approach: when a tweak row targets an input whose manifest attribute is flagged `image`, build the row with a File knob (authored as the input's own value type); other `string` rows stay String.
  - verify: the USDShaderTweak test adds a Cycles `image_texture` `filename` row and checks its knob is a KnobFile and its authored opinion is a USD string.
  - size: M

## Phase 800.3: Picker filters and Reload

- [ ] M800.P3.T1 — Picker filters and sequence behaviour on shader file knobs
  - files: `Engine/Nodes/Network/NetworkNode.cpp` (File case ~204), `Engine/KnobFile.h/.cpp` (`setFileExtensions`, `setOpensSequences`), the image-format extension list used by NativeRead
  - approach: for image-flagged attributes call `setFileExtensions` with the image extensions the renderer reads (the list NativeRead exposes, trimmed to what Cycles/MoonRay/Storm decode) and `setOpensSequences(false)` unless the renderer reads sequences; for generic `asset` knobs leave the filter open.
  - verify: `ShaderNode_Test` asserts the extension list and `getOpensSequences()` on a Cycles `filename` knob and on a MoonRay `texture` knob.
  - size: M
- [ ] M800.P3.T2 — A Reload button per shader file knob
  - files: `Engine/Nodes/Network/NetworkNode.cpp`/`.h`, `Engine/KnobFile.cpp` (`createReloadButton` ~88), `Engine/Nodes/Scene/USDRead.cpp` and `Engine/Nodes/Geometry/GeoFile.cpp` (~573) as the model
  - approach: create a Reload button next to each file knob following USDRead, USDVolume and GeoFile (`createReloadButton`, `reloadFile`), with a deterministic knob script name derived from the file knob's; the button runs the T1 mechanism's invalidation. Buttons are not serialised as values.
  - verify: `ShaderNode_Test` asserts each file knob of an image_texture node has a Reload button knob and that pressing it bumps the node's hash.
  - size: M
- [ ] M800.P3.T3 — Reload re-reads a changed file in Hydra
  - files: the files P1.T1 names; `Tests/Scene/USDRenderCyclesShaders_Test.cpp`, a new `Tests/Scene/ShaderFileReload_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: implement the P1.T1 mechanism so Reload on a file knob leads Cycles, MoonRay and Storm to read the new bytes; no change when the file did not change. Cancel-friendly: the invalidation must not block the UI or a running render.
  - verify: the new reload test renders a Cycles image_texture of a file, rewrites the file with a different colour at the same path, renders without Reload (unchanged is acceptable), presses Reload, renders again and asserts the output now shows the new colour; `ctest -R "ShaderFileReload|USDRenderCyclesShaders"` green.
  - size: L

## Phase 800.4: USDMaterialBuilder icon

- [ ] M800.P4.T1 — Draw a dedicated USDMaterialBuilder icon
  - files: `Gui/Resources/Images/NativeNodes/` (existing icons as the style reference), the icon resource list (`Gui/Resources` qrc or CMake image install), `Engine/AppManager.cpp` (~2284)
  - approach: look at how existing NativeNodes icons are made (size, stroke, palette; any generator script in `tools/` or `Gui/Resources`) and produce `NativeNodes/USDMaterialBuilder.png` the same way; M352 - USDMaterialBuilder Node's scope asked for a dedicated icon. Register the node with the new path instead of `USDPreviewSurface.png`; docs do not depend on the icon name.
  - verify: the file exists at the same pixel size as its neighbours and is installed by the resource list; Natron starts under Xvfb with the node's menu entry showing the new icon (screenshot via the GUI harness).
  - size: M

## Phase 800.5: MoonRay glitter textures as image inputs

- [ ] M800.P5.T1 — Confirm MoonRay's glitter loader resolves `natron://`
  - files: charlesangus/moonray (the Dwa glitter texture loader and its shader code), `Engine/Nodes/Scene/LiveTextureSceneIndex.h`, `LiveTextureResolver.h`, `Engine/Nodes/Scene/Shaders/manifest/moonray.json` (`glitter_texture_A` ~4172, `_B` ~4239 and the fallback pair; 9 occurrences)
  - approach: read how ImageMap's texture reaches MoonRay's texture system for `natron://` and whether the glitter loader goes through the same path or reads a file path directly. If it does not, report and stop P5 (this phase becomes a note); do not patch the fork here.
  - verify: written finding in Decisions with the code reference; if positive, a one-material MoonRay render with a `natron://` glitter texture shows the pattern.
  - size: M
- [ ] M800.P5.T2 — Mark the glitter textures as image inputs and add a render test
  - files: `Engine/Nodes/Scene/Shaders/manifest/moonray_layout.json` (~10 Dwa*Material nodes), `Tests/Scene/USDRenderMoonRay_Test.cpp` (or the Dwa shader test), `Tests/Scene/ShaderNode_Test.cpp`
  - approach: add `image_inputs` entries for `glitter_texture_A/B` and `fallback_glitter_texture_A/B` on every Dwa*Material that has them; each adds a port to those materials. Only when P5.T1 is positive.
  - verify: `ShaderNode_Test` asserts the new ports on a Dwa material; a MoonRay render with a live image on the glitter port differs from the same render without it.
  - size: M

## Phase 800.6: UAT GUI checks

- [ ] M800.P6.T1 — GUI script for file knobs, Reload and the icon
  - files: `Tests/gui/shader_file_knobs.py` (new; model on `Tests/gui/shader_tweak_list.py`)
  - approach: under Xvfb, create a Cycles image_texture, check its filename knob is a file knob with a Reload button, set a path, press Reload, create a USDMaterialBuilder and check its menu icon path; take screenshots at 1920x1080 scale 1 for sign-off. 2D knobs use `.set(x, y)`.
  - verify: the script exits 0 under `build.sh --gui Tests/gui/shader_file_knobs.py`; screenshots saved.
  - size: M

**Verification gate:** `ctest -R "ShaderNode|ShaderFileReload|USDRenderCyclesShaders|USDRenderMoonRay|USDShaderTweak"` green; `build.sh --tests --gui Tests/gui/shader_file_knobs.py --appimage` passes, with screenshots of a file knob, its Reload button and the new icon shared for user sign-off, and a UAT steps file beside the AppImage.
