# M1174 - MoonRay Closure Translation

Translate MaterialX closure networks for MoonRay onto the shaders of M1173 - MoonRay Closure Shaders, so materials built from BSDFs render instead of falling back to magenta. It happens at render time, inside the existing translator, and the USD is left as it was. Two gaps are closed here: BSDF trees, which stop 10 of the 12 materials in `.local/tantive-iv`, and emission-only surfaces, which stop `glow`. Blender writes about 9 closures for every Principled BSDF and switches most off with a constant 0, so the translator drops dead branches first. Code references are to origin/main on 2026-12-30; re-check them at claim. Member of F71 - MaterialX Closures And Bumps.

## Scope

**In:**
- Dropping closure branches that a constant weight or mix turns off, before the backend maps anything.
- Every closure shader M1173 - MoonRay Closure Shaders ships, passed through from the installed `ND_*` files.
- EDFs as colours: uniform, mix, add and multiply, feeding `ND_surface`'s emission or a volume's.
- `artistic_ior` expanded into one map per output.
- `ND_mix_surfaceshader`, and lama combiners where their nodegraphs reduce to supported closures.
- The coverage list, parity cases, docs and a Blender-shaped fixture.

**Out:**
- `heighttonormal`: M1175 - MoonRay Height To Normal.
- Moving OpenPBR, standard_surface or the other mapped surfaces off `DwaBaseMaterial`: none.
- Changing the opacity an asset is authored with: none.
- Using a material's preview surface when translation fails: none.

**Edge cases:**
- An unsupported node inside a dead branch: the material still renders, since the branch is gone.
- Everything folds away: the surface has no BSDF and renders black, as MaterialX defines it.
- A mix or weight driven by a texture: never folded.
- A network that can still exceed 16 lobes at one hit: it renders, with an info note naming the material.
- A MoonRay install without the closure shaders: today's magenta and warning.
- The same EDF feeding a surface and a volume: both work, since it is only a colour.

**Assumptions:**
- Folding is safe for Cycles too, where it drops approximation notes for lobes that are switched off. P1.T1 checks its goldens.

## Phase 1174.1: Translation

- [x] M1174.P1.T1 — Drop dead closure branches
  - files: `Engine/Nodes/Scene/Mtlx/MtlxTranslator.cpp` (before `mapNetwork`), `Tests/Scene/MtlxTranslator_Test.cpp`
  - approach: after inlining, walk each closure-typed input. A `mix` at constant 0 or 1 becomes its live side; `multiply` by constant 0, a leaf of constant `weight` 0 and a black uniform EDF become nothing; `multiply` by 1 becomes its input; `layer` with one side gone becomes the other. Repeat until nothing changes, then drop nodes nothing reaches. Treat a connected constant node as a constant. Run it for every backend.
  - verify: gtest — the Blender-shaped network reduces to one dielectric over one diffuse; a textured mix keeps both sides; an unsupported closure behind a zero weight no longer makes the material untranslatable; Cycles' existing MaterialX tests pass unchanged.
  - size: L

- [x] M1174.P1.T2 — Map closures and surfaces
  - files: `Engine/Nodes/Scene/Mtlx/MtlxMoonRaySurfaces.cpp` (`bindNormalMap` ~585, `expandSurfaceConstructor` ~1328), `Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.cpp`, `Tests/Scene/MtlxMoonRayBackend_Test.cpp`
  - approach: closures pass through as the atomic `ND_*` classes do. Each leaf's `normal` goes through the existing normal map binding, made reusable outside the surface builder. `ND_surface` maps to the new root when installed. It keeps today's `DwaBaseMaterial` route for a single lama lobe, so those goldens don't move. Record inputs that only approximate, from the table in M1173 - MoonRay Closure Shaders' Decisions, as approximation notes. Count the most lobes a hit can produce and add the note above 16. Remove the `needsOwnTranslation` filter in `MtlxMoonRayBackend.cpp`, which keeps the closure classes out until this translation exists.
  - verify: gtest on translated networks — a mix of two layered stacks keeps its shape with children bound by material; a bump on one side reaches only that side's leaves; opacity reaches the root; without the closure classes the old warning is given.
  - size: L

- [x] M1174.P1.T3 — Carry emission as colour
  - files: `Engine/Nodes/Scene/Mtlx/MtlxMoonRayTerminals.cpp` (`expandUniformEdf`, `expandWeight`, `expandVolume`), `Engine/Nodes/Scene/Mtlx/MtlxMoonRaySurfaces.cpp`, `Tests/Scene/MtlxMoonRayBackend_Test.cpp`
  - approach: today `uniform_edf` always becomes a `BaseVolume`, so a surface can't read it. Follow the Cycles backend (`MtlxCyclesClosures.cpp` ~785): an EDF translates to the colour it emits, with mix, add and multiply as colour nodes. `ND_volume` and `ND_surface` each put that colour on their own emission input.
  - verify: gtest — a surface with only a uniform EDF translates; a mix of two EDFs drives emission; the existing volume emission tests and goldens pass unchanged.
  - size: M

- [x] M1174.P1.T4 — Artistic IOR, surface mix and lama combiners
  - files: `Engine/Nodes/Scene/Mtlx/MtlxMoonRayExpansions.cpp`, `Engine/Nodes/Scene/Mtlx/MtlxMoonRaySurfaces.cpp` (`mtlxMoonRayUnsupportedSurfaces` ~1430), `Tests/Scene/MtlxMoonRayBackend_Test.cpp`
  - approach: `artistic_ior` becomes one map for each connected output, as `separate3` becomes extracts. Bind each output by name: `ior` and `extinction` must not be swapped, as the M1173 test once read ior where extinction was meant. `ND_mix_surfaceshader` passes through. Remove the lama combiners and `lama_generalized_schlick` from the unsupported table and let them inline, if everything inside is supported. Keep any that isn't, with its real reason.
  - verify: gtest — a conductor fed by both outputs gets two maps; a mix of OpenPBR and a closure surface translates; each lama combiner translates or is listed with a reason that names the missing node.
  - size: M

## Phase 1174.2: Proof

- [x] M1174.P2.T1 — Blender-shaped fixture and renders
  - files: a small `.usda` and textures (≤64 px) under `Tests/fixtures/mtlx/`, `Tests/Scene/USDRenderMoonRayMtlx_Test.cpp`, reference crops (≤256 px, half-float, zip)
  - approach: write the fixture by hand in the shape Blender exports: two Principled stacks mixed by a texture, a metal, a bump input left flat, and an emission-only material. Never copy from the Tantive file. Compare with Cycles on the same scene as a sanity check on brightness and colour, not as a pixel match.
  - verify: gtest — no fallback warning; each material matches its reference crop; mean brightness is within a stated tolerance of Cycles.
  - size: L

- [x] M1174.P2.T2 — Coverage, parity and docs
  - files: `Tests/fixtures/mtlx/coverage-moonray.json`, `Tests/fixtures/mtlx/parity-exceptions-moonray.json`, `Tests/Scene/MtlxCoverage_Test.cpp`, `Engine/Nodes/Scene/docs/MaterialX.md` (MoonRay section)
  - approach: take the closures off the unsupported list and correct the reasons of those that stay. The list missed `glow` because it asks about nodes one at a time, so add a check that each EDF works under `ND_surface`, and each VDF under `ND_volume`. Rewrite the doc's "no closure-level shaders" passages, list the approximated inputs per closure and describe the lobe limit.
  - verify: `MtlxCoverage_Test` passes, and fails if a surface can no longer take a uniform EDF; the doc's list matches the JSON.
  - size: M

- [x] M1174.P2.T3 — Render the Tantive asset in MoonRay
  - files: none committed; images under `.local/tmp/`
  - approach: render `.local/tantive-iv/Star Wars Tantive IV Model - cleaned.usdc` and the 12-sphere sheet with the rig in `.local/tmp/tiv-gap/`, from the gate's AppImage. Until M1175 - MoonRay Height To Normal is in the build, use the rig's flat-normal variant. Render Cycles beside it. Record translation and render times against Cycles.
  - verify: no material falls back; `glow` is lit; both images go to the user, one file each. Hull parts with an authored opacity of 0 are missing in both renderers and are reported, not worked around.
  - size: M

**Verification gate:** the release gate is green with an AppImage; `Mtlx*_Test`, `USDRenderMoonRayMtlx*_Test` and `USDRenderCyclesMtlx_Test` pass; no Tantive material falls back in MoonRay with flat normals. The user's acceptance of the renders is collected at the UAT of F71 - MaterialX Closures And Bumps.

## Decisions

- 2026-12-31: P2.T3 renders (gate-3 AppImage, c176ca525c; rig .local/tmp/m1174-tiv): Tantive and 12-sphere sheet render in MoonRay with no fallback; glow lit. MoonRay 342 s vs Cycles 15 s for the ship (translation not separable). Only notes: glass tangent/thin film. main_body, main_body_middle, grills, main_body_front_inside have texture-driven opacity that evaluates to 0 and vanish in both renderers (reported, not worked around). MoonRay glass reads less transparent than Cycles; MoonRay background black/white where Cycles shows the dome grey. Images sent to the user; acceptance at F71 UAT.

- 2026-12-30 — **What MoonRay rejects in the Tantive (cat-plan, rendered from a release AppImage):** 10 materials for `ND_mix_bsdf` and `ND_mix_edf`, and `glow` for `ND_surface` over a bare `ND_uniform_edf`, which the coverage list calls supported. `glass`, an OpenPBR surface, renders. Behind those, the coverage list also rejects `ND_layer_bsdf`, the leaf BSDFs, `ND_artistic_ior` and `ND_heighttonormal_vector3`.
- 2026-12-30 — **After folding, little is left (cat-plan):** each BSDF material in the Tantive keeps between 2 and 8 leaf closures out of 18 to 37: diffuse, dielectric reflection and, in `engines`, one conductor. That is well under the 16-lobe limit.
- 2026-12-30 — **Translated at render time, no conversion action (user asked):** the material keeps its MaterialX network, so Storm and Cycles are unaffected and edits stay live.
- 2026-12-30 — **Dielectric over a connected base is translated in R scatter mode (from M1173.P1.T2, natron-executor-5):** a `dielectric_bsdf` on top of a `layer` whose base is connected must be translated with scatter mode R, or its T lobe and the base count the same light twice.
- 2026-12-30 — **Known approximations (from M1173.P1.T2):** M1173's closure map drops Burley retro-reflection, dielectric tint in R mode, thin film, the Schlick `color82` and exponent inputs, and the sheen mode. Note these as approximations in the translator and the docs rather than as bugs.
- 2026-12-31 — **Dielectric tint is approximate in both scatter modes (from the review of M1173 - MoonRay Closure Shaders, PR #918, natron-executor-5):** MoonRay's reflection lobes take no colour, so `ND_dielectric_bsdf`'s `tint` reaches only transmitted light and reflection stays untinted in R and RT modes alike. A non-white `tint` therefore raises an approximation note in either scatter mode, which corrects the "dielectric tint in R mode" item above. `ND_mix_surfaceshader` with an unconnected input renders that side black and opaque, as MaterialX defines it, and needs no note.
- 2026-12-31 — **Lobe-limit note rides the approximation mechanism (M1174.P1.T2, natron-executor-5):** there is no info-note type, so a network that can pass 16 lobes at one hit is reported as an approximation on `ND_surface`'s `bsdf`. Lobes counted: dielectric and Schlick 2 in RT mode, else 1; subsurface 0 (outside MoonRay's lobe limit); a lama child 2. `ND_artistic_ior` stays filtered until P1.T4 binds its outputs by name.
