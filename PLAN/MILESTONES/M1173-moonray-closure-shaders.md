# M1173 - MoonRay Closure Shaders

Give our MoonRay fork one material shader per MaterialX closure, so a tree of BSDFs renders lobe by lobe in MoonRay. Each shader is a `Material` DSO named after its nodedef (`ND_oren_nayar_diffuse_bsdf`, `ND_mix_bsdf`, `ND_surface`), as `materialx_shaders` names its maps. A leaf adds its lobes to MoonRay's `BsdfBuilder`; a combiner shades its child materials into the same builder. MoonRay's builder stacks lobes in one line and can't mix two complete stacks, so it gains nested branches. That and subsurface are the open technical questions, and Phase 1 settles them before the bulk of the shaders is written. Natron's translator starts using the shaders in M1174 - MoonRay Closure Translation. Fork references are to the pinned commits of 2026-12-30 (moonray `d9dd91a`); re-check them at claim. Member of F71 - MaterialX Closures And Bumps.

## Scope

**In:**
- Nested branches in `BsdfBuilder`, C++ and ISPC, with no change to any existing material's render.
- Leaf shaders: `ND_oren_nayar_diffuse_bsdf`, `ND_burley_diffuse_bsdf`, `ND_translucent_bsdf`, `ND_dielectric_bsdf`, `ND_conductor_bsdf`, `ND_generalized_schlick_bsdf`, `ND_sheen_bsdf`, `ND_subsurface_bsdf`.
- Combiners: `ND_layer_bsdf`, `ND_mix_bsdf`, `ND_add_bsdf`, `ND_multiply_bsdfF`, `ND_multiply_bsdfC`.
- The root `ND_surface`, with BSDF, emission colour, opacity and thin-walled inputs, and `ND_mix_surfaceshader`.
- An `ND_artistic_ior` map shader.
- The pin bump and the image build.

**Out:**
- Hair closures, and conical, measured and generalized Schlick EDFs: none.
- Volume closures: they stay on `BaseVolume`.
- Existing direct surface mappings (OpenPBR, standard_surface and the rest) stay on `DwaBaseMaterial`: none.
- Thin film on the closures beyond what MoonRay's lobes take: approximate, noted by M1174 - MoonRay Closure Translation.
- MoonRay's GPU (XPU) path, which our build leaves out.

**Edge cases:**
- A child input with nothing connected: adds no lobes, as MaterialX defines a missing closure.
- One closure read by two parents: shaded once for each.
- A mix of 0 or 1 at a shading point: the unseen side isn't shaded.
- More than 16 lobes at one hit (`Bsdf::maxLobes`): MoonRay drops the later ones and logs it, as it does today. Never a crash. The two-label adds skip that check today and must gain it.
- A child that is a `DwaBaseMaterial`, such as OpenPBR under `ND_mix_surfaceshader`: works, since combiners only call the child's shade function.
- Opacity 0: the hit is skipped through the material's presence.

**Assumptions:**
- Unverified: a subsurface lobe added by a child material samples correctly. MoonRay stores the material on the lobe and compares it with the hit's material (`PathIntegratorSubsurface.cc` ~730, ~924), so it probably needs the root. P1.T2 settles it.
- hdMoonray binds a material to a material-typed input: true today for `DwaLayerMaterial` (`Tests/Scene/USDRenderMoonRayBindings_Test.cpp` ~75).

## Phase 1173.1: Builder

- [x] M1173.P1.T1 — Nested branches in the C++ builder
  - files: moonray fork `lib/rendering/shading/BsdfBuilder.{h,cc}`, `lib/rendering/shading/LobeAttenuator.h`
  - approach: add calls to begin a weighted branch, move to its sibling and end the group. A branch starts from the state saved at the group's start: transmittance, active attenuators and the adjacent-block flag. Its colour weight multiplies every lobe, subsurface and emission added inside it; the `add##Type` macros (~2280) can apply it to what each call added. Ending the group leaves lower layers attenuated by the weighted average of the branches. The scalar transmittance averages directly; the Fresnel attenuators need a weighted form. Branches nest. Without a branch, the code path must stay exactly as it is.
  - verify: a unit test or small harness in the fork — a mix of two one-lobe branches at 0.25 gives lobe scales 0.75 and 0.25; a nested mix gives the products; a layer over a mix attenuates both sides; a sequence with no branches gives the same lobes as before.
  - size: L

- [x] M1173.P1.T2 — Settle subsurface and energy in nested stacks
  - files: moonray fork `lib/rendering/pbr/integrator/PathIntegratorSubsurface.cc` and its ISPC counterpart, `lib/rendering/shading/BsdfComponent.h`; findings only
  - approach: trace how a subsurface lobe's material and normal function are used, scalar and vector, and decide what a child passes: the root, itself, or a change to the builder that substitutes the root. Check what happens with two subsurface lobes at one hit. Write down how each MaterialX closure maps to a MoonRay component, with the inputs that only approximate, and how `layer` maps onto over/under for dielectric, sheen and other tops. No code.
  - verify: the Decisions entry has the subsurface rule for both paths and a table covering every closure in Scope **In**.
  - size: L

- [x] M1173.P1.T3 — Nested branches in the ISPC builder
  - files: moonray fork `lib/rendering/shading/ispc/BsdfBuilder.ispc` and `.isph`
  - approach: mirror M1173.P1.T1 in the vector builder. Branch weights and visibility are varying, so a lane whose weight is 0 is masked off. Honour the per-lane lobe limit (~266).
  - verify: the same cases as M1173.P1.T1 agree with the C++ builder; with no branches the output is unchanged.
  - size: L

## Phase 1173.2: Shaders

- [x] M1173.P2.T1 — Combiners and the surface root
  - files: moonray fork `dso/material/CMakeLists.txt` and one new directory per class (`.json`, `.cc`, `.ispc`), following `dso/material/RaySwitch`
  - approach: clamp `mix` and `multiply` weights to [0, 1] (`openBranch` only clamps to ≥ 0). Input names match the nodedefs. Children are material-typed scene objects and are shaded through `moonray::shading::shade`. `mix` uses branches weighted 1−m and m; `layer` shades `top`, then `base` under it; `add` uses sibling branches of weight 1; `multiply` is one weighted branch. `ND_surface` takes an emission colour in place of an EDF, implements presence from opacity and sets thin geometry. `ND_mix_surfaceshader` also mixes its children's presence. Declare label and required attributes as the existing materials do.
  - verify: the fork builds; each class loads and lists its attributes; in the fork's harness a mix, a layer and a multiply of plain lobes give the expected scales.
  - size: L

- [x] M1173.P2.T2 — Diffuse, translucent and sheen shaders
  - files: moonray fork `dso/material/` new directories for `ND_oren_nayar_diffuse_bsdf`, `ND_burley_diffuse_bsdf`, `ND_translucent_bsdf`, `ND_sheen_bsdf`
  - approach: map each onto the component M1173.P1.T2's table gives (Oren-Nayar, Lambertian transmission, velvet), scalar and ISPC. `weight` and `color` are bindable. `normal` is a NormalMap input like `DwaBaseMaterial`'s `input_normal`, and unset means the shading normal.
  - verify: the fork builds, each class loads, and its lobes match the task's mapping in a one-hit check in the fork's harness.
  - size: L

- [x] M1173.P2.T3 — Dielectric, conductor and Schlick shaders
  - files: moonray fork `dso/material/` new directories for `ND_dielectric_bsdf`, `ND_conductor_bsdf`, `ND_generalized_schlick_bsdf`
  - approach: map onto the microfacet BRDF, BTDF and BSDF components, choosing by `scatter_mode` (R, T, RT) and using the isotropic form when both roughnesses match. `roughness` is a vector2 as in MaterialX, `ior` and `extinction` are bindable colours on the conductor, and `tangent` sets the shading tangent. A top dielectric must attenuate what lies under it by its Fresnel. Square or don't square roughness to match MaterialX's alpha.
  - verify: the fork builds, each class loads, and its lobes match the task's mapping in a one-hit check in the fork's harness.
  - size: L

- [x] M1173.P2.T4 — Subsurface shader and artistic IOR map
  - files: moonray fork `dso/material/` new directory for `ND_subsurface_bsdf`; a new map DSO `ND_artistic_ior` beside it under `dso/`
  - approach: subsurface maps to `NormalizedDiffusion` (user, 2026-12-30), radius as the diffuse mean free path, and uses the material rule from M1173.P1.T2, with `color`, `radius` and `weight` bindable. `ND_artistic_ior` computes MaterialX's formula for ior and extinction; MoonRay maps have one output, so an integer attribute picks which one.
  - verify: the fork builds and both classes load; the map's two results match MaterialX's formula at three input pairs.
  - size: M

## Phase 1173.3: Pin and proof

- [x] M1173.P3.T1 — Move the pin and prove the shaders
  - files: the openmoonray fork's gitlink, `tools/ci/local/deps/pins-image.json`, `Tests/Scene/USDRenderMoonRayClosures_Test.cpp`, `Tests/CMakeLists.txt`, reference crops (≤256 px, half-float, zip)
  - approach: follow the README's "To move the pin" steps, starting from whatever commit main pins at the time. The test authors `moonray`-context networks by hand, so it needs no translator. Where an answer is known, test against it instead of a reference image: a white-furnace render for energy, a mix at 0.5 against the average of its two sides rendered alone, a layer under a zero-weight top against its base. Run in scalar and vectorized execution modes.
  - verify: gtest — every class in Scope **In** renders without a delegate warning; the mix equals the average within noise; no closure exceeds 1 in the furnace beyond a stated tolerance; scalar and vectorized agree.
  - size: L

- [x] M1173.P3.T2 — Keep the shaders out of the node menus
  - files: `tools/shaders/generate_moonray_manifest.py`, `Engine/Nodes/Scene/Shaders/manifest/moonray.json`, `tools/release/stage-bundle.sh`
  - approach: the manifest generator skips classes starting with `ND_`; confirm that covers materials as well as maps and regenerate for the new pin. The bundle check compares `ND_*` counts, so confirm the new files are copied.
  - verify: `check_manifest_drift.sh` passes; no `ND_*` class appears in the manifest; the staged bundle holds the new DSOs.
  - size: M

**Verification gate:** the dev image builds on the new pin; the release gate is green; `USDRenderMoonRayClosures_Test` passes in scalar and vectorized modes; every existing `USDRenderMoonRay*` golden passes without re-recording, which shows the builder change leaves other materials alone.

## Decisions

- 2026-12-30 — **A full closure shader in the fork (user):** chosen over mapping BSDF stacks onto `DwaBaseMaterial` and `DwaLayerMaterial`, which needs no fork change but blends parameters instead of lobes. See `DECISIONS/2026-12-30-moonray-closure-shaders.md`.
- 2026-12-30 — **One DSO per closure, not one shader that decodes a tree (cat-plan):** the network maps to shaders one to one, textures bind to ordinary attributes, and the installed `ND_*` files tell the translator what it can use.
- 2026-12-30 — **The shaders live in the moonray fork (cat-plan):** they depend on the builder change there, and `materialx_shaders` stays unforked.
- 2026-12-30 — **Batch fork changes (cat-plan):** every pin move rebuilds MoonRay in the image, so finish each phase in the fork before moving the pin. F55 - MoonRay Fixes may move the same pin; whoever is second merges the other's fork commits first.
- 2026-12-30 — **Subsurface in nested stacks (M1173.P1.T2, consultant):** a leaf that adds subsurface passes itself as the component's material and its own normal function, as `DwaBaseLayerable.cc` ~597 already does. The integrator never compares the lobe's material: local, global and random-walk subsurface (`PathIntegratorSubsurface.cc` ~776, ~1001, ~1435) compare the hit's root material with the re-hit's and use the lobe's material only as `self` for the normal function. The root's attribute table already includes the child's, through `getBindingTransitiveClosure`. The vector path runs the same scalar code (`PathIntegratorBundled.ispc` ~518 → `CPP_computeRadianceSubsurface`), so the rule holds for both, and every subsurface DSO needs a C++ normal function even when it shades in ISPC. Several diffusion BSSRDFs at one hit integrate correctly; there is one random-walk slot, and any BSSRDF disables it.
- 2026-12-30 — **Closure → MoonRay component map (M1173.P1.T2, consultant):** oren_nayar and burley → `OrenNayarBRDF` (Burley's retro-reflection lost; check the sigma convention in P2.T2); translucent → `LambertianBTDF`; dielectric R/T/RT → microfacet BRDF/BTDF/BSDF (anisotropic when roughnesses differ), MoonRay roughness = √alpha, tint lost in R mode, thin film and retroreflective ignored; conductor → microfacet conductor (eta, k); generalized_schlick → dielectric microfacet with a `SchlickFresnel(color0)` attenuator, a small new component form in P2.T3, with `color82` and exponent ≠ 5 dropped and `color90` white; sheen → `VelvetBRDF`; subsurface → `NormalizedDiffusion` (user's choice, below); layer → shade top then base in one branch; mix → branches 1−m, m; add → two weight-1 branches; multiply → one branch of weight in2; surface → root branch, emission colour, presence from opacity, thin geometry; mix_surfaceshader → two branches with emission and presence mixed; artistic_ior → map with a mode switch (Gulbrandsen). Under `layer`, a dielectric R or Schlick top attenuates by 1−F, sheen by its velvet attenuator, and a non-top kind by 1−w as OSL does. A dielectric T/RT top with a base connected must be set to R mode by the translator, or light counts twice.
- 2026-12-30 — **T1's group transmittance stands (M1173.P1.T2, consultant):** T = max(0, 1 − Σ w_i(1 − s_i·ΠT_ik)) matches GLSL `mix` (Σw = 1) and `add` (max(T1+T2−1, 0)), and makes multiply(x, w) behave like a leaf with weight w, as OSL's `w*closure` does. The merged attenuator's approximations (one normal, clearcoat and hair reduced to Fresnel or a multiply, 16-term cap) cannot be reached by any MaterialX closure. P1.T3 needs a vector `BranchMixFresnel` and a case in `createFresnel`, since one can end up inside a BSSRDF's `MultipleTransmissionFresnel`.
- 2026-12-30 — **Two guards added to T1 (cat-pm):** BSSRDF adds log and stop at `Bsdf::maxLobes` (today only an assert, inert under NDEBUG), and inside a branch a second random-walk subsurface or a random walk beside a BSSRDF falls back to Lambertian rather than silently dropping energy. Outside branches nothing changes, so existing goldens stay bit-exact.
- 2026-12-30 — **`ND_subsurface_bsdf` uses NormalizedDiffusion (user):** chosen over RandomWalk because several subsurface closures at one hit (a mix of two skins) each keep their weight; MoonRay has one random-walk slot per hit and any BSSRDF disables it. The cost is a softer approximation on thin or backlit parts: radius is read as the diffuse mean free path and anisotropy is ignored.
- 2026-12-30 — **Fork unit tests run locally (cat-pm):** `.local/tmp/m1173-fork-test/build-test.sh <fork-dir>` builds only the fork's moonray in a throwaway dev-image container against `/opt/moonray`'s installed scene_rdl2 and runs `moonray_rendering_shading_ispc_tests` (incremental after the first build). P1.T1's nine `TestBsdfBuilderBranches` cases pass on fork 881dd3f; `TestEvalAttribute` and `TestDisplace` error only because the harness can't find the `TestMap` DSO, which is unrelated to the builder.
- 2026-12-30 — **Approximate and flag (user):** asked whether to support only exact mappings, the user chose to keep the approximations and report each one. The shaders here implement the closure map as planned, and M1174 - MoonRay Closure Translation raises an approximation note for every input the map approximates or drops. See `DECISIONS/2026-12-30-materialx-closures-approximate-and-flag.md`.
- 2026-12-30 — **Vector builder lane limits (M1173.P1.T3):** lobe and BSSRDF counts and the volume-subsurface slot are shared by all lanes, so the limits apply across lanes, and inside a branch a random walk falls back on every lane once any lane holds the slot. Branch flags in the ISPC frames are `varying int`: `varying bool` members 8 bytes apart were merged into one aligned 16-byte store under `--opt=force-aligned-memory` and faulted. `TestBsdfBuilderBranchesv` (10 cases, lane by lane against the scalar builder) passes on fork 9e0a010.
- 2026-12-30 — **Combiner shading in the fork harness (M1173.P2.T1):** `ND_mix_surfaceshader` weights each side by its share of presence, (1−m)·p_bg/p and m·p_fg/p, because the renderer applies only the root's presence; vector presence goes through a C++ helper that rebuilds each lane's `Intersection` from `Statev`. Every combiner also forwards `ior` to one child (mix: fg when m ≥ 0.5; layer: base). `TestClosureCombiners` (15 cases, scalar and vector) passes on fork 08a1fea once the test attaches per-thread shader state the way `RenderContext` does; a debug build would still trip `MNRY_ASSERT(material.hasExtension())` in the test's vector path.
- 2026-12-30 — **Leaf conventions (M1173.P2.T2):** MoonRay's Oren-Nayar reads roughness as sigma in units of 90° (`BsdfOrenNayar.h` ~72) and MaterialX as sigma in radians (`mx_microfacet_diffuse.glsl` ~13), so the DSOs pass roughness·2/π; burley takes the same conversion. Sheen roughness needs none (both raise sin to 1/roughness); velvet uses absorbing fibers so layers beneath see 1 − w·albedo. Leaf `weight` is clamped to [0, 1], unlike MaterialX, so a weight above 1 can't make transmittance negative. `energy_compensation` and sheen `mode` are accepted and ignored (approximation notes in M1174 - MoonRay Closure Translation). `TestClosureLeaves` (9 cases) passes on fork 4e4a8ef.
- 2026-12-30 — **Microfacet conventions (M1173.P2.T3):** MoonRay's Cook-Torrance squares its input roughness (`BsdfCookTorrance.cc` ~74), so the DSOs pass √alpha and the lobe's alpha equals MaterialX's. Approximations beyond the accepted ones, for M1174 - MoonRay Closure Translation to flag: the anisotropic BRDF is always Beckmann; the anisotropic BTDF averages its two roughnesses; dielectric T mode puts no 1 − F on its own lobe; Schlick T mode derives an ior from mean `color0` (F0 capped at 0.99). Schlick RT places its BTDF under the reflection (an `UnderBsdfLobe` with the weight inside), not the coupled BSDF form the dielectric uses, so the energy matches but the storage differs. Two existing ISPC fixes: `SchlickFresnel_eval` now applies its weight like C++, and the isotropic conductor init sets `mFavg` white; the milestone gate's MoonRay goldens catch any shift. The scalar half-vector uses an approximate rsqrt (`Util.h` ~425), so scalar/vector comparisons evaluate off the mirror peak. `TestClosureMicrofacet` (10 cases) passes on fork 6c342ec.
- 2026-12-30 — **Subsurface and artistic_ior (M1173.P2.T4):** MoonRay stores the radius as the diffuse mean free path directly (`NormalizedDiffusion.cc` ~128-139), so MaterialX `radius` passes unchanged; `anisotropy` is accepted and ignored. `ND_artistic_ior` is a colour map under `dso/map/` with an int enum attribute `output` (ior = 0, extinction = 1) choosing the result, since MoonRay maps have one output; M1174 - MoonRay Closure Translation must bind it by that name. `TestClosureSubsurface` (5 cases) passes on fork 4a3564c.
- 2026-12-30 — **Pin route (M1173.P3.T1):** main's MoonRay pin lives in `tools/ci/local/deps/pins-image.json` (openmoonray `ab7c4c7`, moonray gitlink `d9dd91a`), not the Dockerfile ARG. The fork branch `natron/m1173-closure-shaders` sits exactly on `d9dd91a`, so it lands without rebasing; openmoonray `natron/m1173-closure-shaders` at `8942d65` is `ab7c4c7` plus one gitlink bump to moonray `4a3564c`. If another PM moves the openmoonray pin first, the bump goes again on the new pin as a new commit.
- 2026-12-30 — **Menus and bundle need no change (M1173.P3.T2):** `generate_moonray_manifest.py` skips every class named `ND_*` by name (`BACKEND_CLASS_PREFIX`, ~257), materials included, and the moonray diff `d9dd91a..4a3564c` under `dso/` touches only `ND_*` dirs and their CMakeLists, so `moonray.json` should not drift. `stage-bundle.sh` (~637-649) compares the installed and staged `ND_*.so` counts rather than a fixed list, so the new DSOs are copied and counted. The task's verify runs in the dev-image build (`check_manifest_drift.sh`) and the gate's staged bundle.
- 2026-12-30 — **Pin committed (M1173.P3.T1):** `pins-image.json` now pins openmoonray `8942d65` (asset `openmoonray-8942d65beeac.tar.gz`, sha256 `9cc9dc20…b6fc`, uploaded and size-verified on the mirror) with moonray `4a3564c`; `USDRenderMoonRayClosuresTest` (furnace energy ≤ 1.05, even mix = mean of sides ± 0.03, weightless-top layer = base ± 0.03, scalar vs vectorized ± 0.03) is code `051a9b67be` on `milestone/m1173-moonray-closure-shaders`. The 0.03 noise tolerance and 600 s timeout are estimates the first gate will check. `mirror.py upload --from-dir` only takes archive pins, so the git snapshot is rebuilt on upload; snapshots are byte-identical.
- 2026-12-31 — **Closure classes stay out of pass-through until M1174 (gate 2):** the backend passed every installed `ND_*` DSO through, so the new closure and `ND_artistic_ior` classes were half-translated early; `needsOwnTranslation()` keeps BSDF/EDF/VDF/surfaceshader classes and `ND_artistic_ior` out until M1174 - MoonRay Closure Translation adds their translation (which also binds `ND_artistic_ior`'s `output` per connected output — parity read ior for extinction otherwise). Code 1c4ebdf067.
- 2026-12-31 — **Cook-Torrance energy compensation scales with the lobe (user: fix everywhere):** upstream MoonRay added `compen` after `computeScaleAndFresnel()` at full strength (C++ `BsdfCookTorrance.cc` and ISPC), so a weighted or mixed metal came out ~0.07 too bright; the fork now scales it by the lobe's scale and Fresnel weight for every material. This overrides the Scope's no-render-change rule for that case; existing MoonRay goldens with partially weighted metals are re-recorded.
- 2026-12-31 — **Energy-compensation fix pinned:** moonray 9c68dac (scale × Fresnel weight in `evalEnergyCompensation` and transmission `evalT`, C++ and ISPC; tests `testEnergyCompensationScalesLobes`/`…Closures`), openmoonray 3087bf6, mirror sha256 49aef11a…; Natron pin + manifest 636331fc61.
- 2026-12-31: gate 3 (run 52916753085, 636331fc61) green, 1882/1882; `USDRenderMoonRayClosuresTest` passes; no existing `USDRenderMoonRay*` golden needed re-recording after the energy-compensation fix. P3.T2 needed no code change: the regenerated manifest from the gate bundle matches the committed one, holds no `ND_*` class, and the bundle carries the 39 `ND_*` closure classes.
