# M801 - Shader Network OCIO Colour Knobs

Colour-space shader parameters become real OCIO colour-space knobs, the `OcioSpaceKnobs` menu that NativeRead, NativeWrite and OCIOColorSpace use (`Engine/Nodes/IO/OcioSpaceKnobs.h`, built through `OcioNodeKnobs::addSpace`), not free-text strings. Only Cycles is affected: its image and environment texture `colorspace` is `type: string` (`manifest/cycles.json` ~1650 and ~3354) so it becomes a `KnobString`, while MoonRay ImageMap has only a `gamma` enum and UsdUVTexture `sourceColorSpace` is a raw/sRGB/auto token Choice that stays as is. The milestone flags colour-space parameters in the layout JSON, builds the menu through a NetworkNode hook, and maps project OCIO names to what Cycles' colour manager accepts. Source: user request following UAT feedback on F2 - Native Shader Networks (2026-12-05). Epic E9 - USD And 3D; ships standalone after F2 lands (code on `feature/f2-native-shader-networks`).

## Scope

**In:**
- Research first: which OCIO config the bundled hdCycles loads, and whether project colour-space names resolve there.
- A layout-JSON flag for colour-space parameters (not matched by name) and a knob kind or NetworkNode hook that builds an OcioSpaceKnobs menu.
- A mapping from project OCIO names to Cycles-acceptable names, covering Cycles builtins (`raw`, `sRGB`).
- Cycles `image_texture` and `environment_texture` `colorspace` as OCIO menus; USDShaderTweak rows on them likewise.
- Tests for the mapping and a Cycles render; UAT-ready GUI checks in the gate.

**Out:**
- File-path knobs, pickers, Reload: M800 - Shader Network File Knobs.
- MoonRay ImageMap `gamma` and UsdUVTexture `sourceColorSpace`: unchanged, they are not OCIO names.
- Changing which OCIO config Natron or Cycles loads: only if the research proves the mapping impossible, and then as a reported finding, not in this milestone.
- Backward compatibility with the old string knobs: none.

**Edge cases:**
- Project name Cycles does not know: falls back per the mapping rule settled in P1.T1 (nearest role, or authored as `raw` with a visible warning), never silently wrong.
- The `image_inputs` forced `raw` colour space for live `natron://` textures (`cycles_layout.json` ~221 and ~380) keeps working: the knob is hidden or locked for a wired live image, and the authored value stays `raw`.
- Project OCIO config changes or no config: the menu rebuilds as OcioSpaceKnobs does for other nodes.
- Menu value no longer present in a reloaded project's config: kept as a missing entry, as the OCIO nodes do.

**Assumptions:**
- This touches the same NetworkNode knob-kind code (`NetworkKnobKind`, `createAttributeKnob` ~118-260 in `Engine/Nodes/Network/NetworkNode.cpp`) as M800 - Shader Network File Knobs; whichever lands second rebases onto the other, and the design here uses its own flag and hook, not M800's.
- The mapping design depends on P1.T1's answer: if Cycles loads the same OCIO config as the project, names pass through; if it loads its own built-in config, a name table is needed.
- Menu value stored is the project OCIO name; the Cycles name is computed only when authoring the USD input.

## Phase 801.1: Cycles colour-management research

- [ ] M801.P1.T1 — Find which OCIO config hdCycles loads and how names resolve
  - files: charlesangus/hdcycles and Cycles sources in the bundled build (colour manager, `OCIO` environment handling), `Engine/Nodes/Scene/Shaders/manifest/cycles.json` (`colorspace` ~1650, ~3354), `Engine/Nodes/IO/OcioSpaceKnobs.h/.cpp`, the render delegate setup code that starts Cycles
  - approach: read how Cycles/hdCycles picks its OCIO config (env var `OCIO`, a bundled default, none), and what it does with an unknown colour-space string (error, fallback to raw, or silent). Check `raw` and `sRGB` as builtins. Record the mapping rule (pass-through, name table, or role-based) in Decisions. Run a probe render with an ACES colour-space name if a config can be set; the probe is not committed.
  - verify: written finding in Decisions with code references and the probe's outcome for three names (a project-only name, `sRGB`, `raw`).
  - size: L

## Phase 801.2: Colour-space knob kind

- [ ] M801.P2.T1 — Flag colour-space parameters in the layout JSON
  - files: `Engine/Nodes/Scene/Shaders/ShaderManifest.cpp` (layout parse, ~797), `ShaderManifest.h`, `Engine/Nodes/Scene/Shaders/manifest/cycles_layout.json`
  - approach: a per-attribute `"colorspace": true` flag in the layout JSON, set on Cycles `image_texture` and `environment_texture` `colorspace`. The attribute carries a new field (a colour-space kind) in `NetworkAttribute`. No name matching in code.
  - verify: `Tests/Scene/ShaderNode_Test.cpp` asserts the two attributes carry the flag and an unflagged string attribute does not.
  - size: M
- [ ] M801.P2.T2 — Build an OcioSpaceKnobs menu for flagged attributes
  - files: `Engine/Nodes/Network/NetworkNode.h` (`NetworkKnobKind`), `Engine/Nodes/Network/NetworkNode.cpp` (`createAttributeKnob`, String case ~193), `Engine/Nodes/IO/OcioSpaceKnobs.h/.cpp`, `OcioNodeKnobs::addSpace`, `Engine/Nodes/Scene/Shaders/ShaderAuthoring.cpp` (knob value reads ~635, ~835)
  - approach: add a NetworkKnobKind value (or a hook in the String case) that calls `OcioNodeKnobs::addSpace` for a flagged attribute and wires the knob into network serialisation; the value is a project colour-space name. Check how OCIO nodes keep the menu in sync with the project config and reuse that. Do not duplicate menu code.
  - verify: `ShaderNode_Test` asserts that a Cycles `image_texture` node's `colorspace` knob is the OCIO menu, lists the project config's spaces, and round-trips a saved value through project save/load.
  - size: L

## Phase 801.3: Name mapping and authoring

- [ ] M801.P3.T1 — Map project OCIO names to Cycles names when authoring
  - files: `Engine/Nodes/Scene/Shaders/ShaderAuthoring.cpp` (input authoring), a new small helper beside it (for example `CyclesColorSpace.h/.cpp`), `Engine/CMakeLists.txt`, `Tests/Scene/ShaderNode_Test.cpp` or a new `Tests/Scene/CyclesColorSpace_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: implement the P1.T1 rule as a pure function from project name to Cycles name (plus a warning flag for unmapped names); call it only when authoring the USD input, so the knob value stays the project name. Keep the `image_inputs` forced `raw` path for live textures: a wired live image authors `raw` regardless of the knob.
  - verify: the unit test checks `raw`, `sRGB`, a project-only name, an unknown name and the live-image override; all fixed expectations from P1.T1's findings.
  - size: M
- [ ] M801.P3.T2 — USDShaderTweak rows on colour-space inputs use the menu
  - files: `Engine/Nodes/Scene/USDShaderTweak.cpp`, `Tests/Scene/USDShaderTweak_Test.cpp`
  - approach: a tweak row targeting an attribute flagged colour-space builds the same OCIO menu and authors through the P3.T1 mapping; other string rows stay String.
  - verify: the tweak test adds a Cycles `image_texture` `colorspace` row, checks its knob is the OCIO menu and the authored USD value is the mapped name.
  - size: M

## Phase 801.4: Cycles render test and UAT checks

- [ ] M801.P4.T1 — Cycles render test with a non-default colour space
  - files: `Tests/Scene/USDRenderCyclesShaders_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: render an `image_texture` of a known-value file with `colorspace` sRGB and with raw via the new knob, and a project-only space if P1.T1 allows; assert the two outputs differ by the expected transfer curve within tolerance, and that a live `natron://` image still renders as raw.
  - verify: `ctest -R USDRenderCyclesShaders` green.
  - size: M
- [ ] M801.P4.T2 — GUI script for the colour-space menu
  - files: `Tests/gui/shader_ocio_colour_knobs.py` (new; model on `Tests/gui/shader_tweak_list.py`)
  - approach: under Xvfb create a Cycles image_texture and an environment_texture, check the `colorspace` knob is a menu holding the project's spaces, change it, and screenshot at 1920x1080 scale 1 for sign-off; 2D knobs use `.set(x, y)`.
  - verify: exits 0 under `build.sh --gui Tests/gui/shader_ocio_colour_knobs.py`; screenshots saved.
  - size: M

**Verification gate:** `ctest -R "ShaderNode|CyclesColorSpace|USDRenderCyclesShaders|USDShaderTweak"` green; `build.sh --tests --gui Tests/gui/shader_ocio_colour_knobs.py --appimage` passes, with a screenshot of the colour-space menu shared for user sign-off and a UAT steps file beside the AppImage.
