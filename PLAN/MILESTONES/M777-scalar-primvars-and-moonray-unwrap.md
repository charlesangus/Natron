# M777 - Scalar Primvars And MoonRay Unwrap

A "light blocker" card with `primvars:moonray:visible_in_camera = false` still shows in the MoonRay camera when authored through USDSetAttribute. There are two causes, and this milestone fixes both:

1. **USDSetAttribute.** With Primvar on, the node always authors `primvars:<name>` as a constant one-element array (`toOneElementArray`, `Engine/Nodes/Scene/USDSetAttribute.cpp`). M52 - USD Layer-Stack Completion chose that to match schema primvars such as `displayColor` (`color3f[]`), and its only test is that case (`SetAttribute3DTest.APrimvarIsAConstantOneElementArray`). USD does not require primvars to be arrays, and renderer control primvars (`primvars:moonray:*`, `primvars:arnold:*`, `primvars:ri:attributes:*`) are scalar by convention.
2. **hdMoonray.** `GeometryMixin::primvarAttributeOverride` (`lib/hydramoonray/Primvars.cc`) passes a `moonray:*` primvar's value to `ValueConverter::setAttribute`, which accepts only scalar host types for a scalar RDL attribute (`bool`, `int`, `long` for Bool). A one-element `VtArray<bool>` falls through to "cannot convert VtArray<bool> to Bool". Houdini and other tools also write constant primvars as one-element arrays, so the delegate should accept them. `GeometryMixin::restoreVisibility` (`lib/hydramoonray/GeometryMixin.cc`) reads the `moonray:visible_*` primvars with the same scalar-only check and needs the same treatment.

## Scope

**In:**
- USDSetAttribute, Primvar on: when the prim already has `primvars:<name>` (authored, or defined by an applied schema), author with that attribute's type: an array type stays a one-element array (so `displayColor` is unchanged), a scalar type stays scalar. When nothing exists, author a scalar of `valueType` with constant interpolation.
- The Primvar knob's tooltip says this rule instead of "holding the value as a one-element array".
- hdMoonray: any `moonray:*` primvar override for a scalar RDL attribute accepts a one-element array of each host type the scalar case already accepts, using its element. The same unwrap applies in `restoreVisibility`.
- Re-pin hdMoonray (`NATRON_MOONRAY_COMMIT` and its checksum in `tools/ci/local/Dockerfile`).

**Out:**
- An "Array" toggle on USDSetAttribute to force a new primvar to be an array: not asked for; no milestone.
- Reading a plain `moonray:visible_in_camera` attribute (without `primvars:`): hdMoonray reads these only as primvars, as upstream does; no milestone.
- Add/Multiply/Remove on primvars: M563 - USDSetAttribute Tweak Modes.

**Edge cases:**
- Existing primvar with more than one element (vertex/faceVarying): Replace authors a one-element constant array of its type, as today.
- Existing primvar whose type differs from `valueType`: the existing M523 mismatch warning stands; array-ness follows the existing attribute.
- Animated Value knob: every time sample is scalar or array by the same rule.
- hdMoonray, empty arrays or arrays longer than one element on a scalar RDL attribute: still the "cannot convert" error.
- Saved projects that wrote a one-element array for a new primvar: they still load and render (the delegate now accepts them). No migration (no backward compat in this fork).

**Assumptions:**
- UsdImaging hands constant primvars to the delegate without unwrapping one-element arrays. Not verified; P2's test covers the array case either way.

## Phase 777.1: USDSetAttribute

- [x] M777.P1.T1 — Author a new primvar as a scalar; keep an existing primvar's array-ness
  - files: `Engine/Nodes/Scene/USDSetAttribute.cpp` (doc comment ~71, Primvar tooltip ~151, `authoredType` ~385, target loop ~405-430, mismatch warning ~438, `facts` hash ~485, author lambda ~473-494), `Engine/Nodes/Scene/USDSetAttributeLookup.{h,cpp}` (`Result` ~50 gains whether the existing attribute is array-typed), `Tests/Scene/SetAttribute3D_Test.cpp` (~154)
  - approach: `authoredType` is one node-wide value today; make array-ness per target. Add `bool array` to `Target` (~83) and to the lookup's `Result`. In the target loop set `target.array` per prim: from `defined.GetTypeName().IsArray()` for a schema primvar, else from the existing authored primvar's type, else false (scalar). The schema check (~418) compares against `scalarType` or `scalarType.GetArrayType()` by `target.array`; the mismatch warning (~438) compares `existing.typeName` with array-ness stripped. In the author lambda `valueAt` takes the target and wraps with `toOneElementArray` only for arrays; a new primvar is `UsdGeomPrimvarsAPI::CreatePrimvar(name, scalarType, constant)`. Add `target.array` to the `facts` hash so the memo invalidates. Keep the lookup off the main thread. Tooltip and doc comment state the rule. Rename `APrimvarIsAConstantOneElementArray` to say it covers `displayColor` (schema array) and keep its assertions; add tests: a new `moonray:visible_in_camera` bool primvar is a scalar `bool` with constant interpolation; a pre-authored scalar `float` primvar stays scalar; a pre-authored `float[]` primvar stays `float[]` with one element. Bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: syntax-check the changed TUs; remote gate: `SetAttribute3D*` and `USDSetAttributeLookup*` ctest pass, including the three new tests.
  - size: M

## Phase 777.2: hdMoonray

- [x] M777.P2.T1 — Unwrap one-element arrays for scalar RDL attributes in hdMoonray and re-pin
  - files: hdMoonray fork (`charlesangus/hdMoonray`, submodule `moonray/hydra/hdMoonray` of `charlesangus/openmoonray`): `lib/hydramoonray/ValueConverter.cc`, `lib/hydramoonray/Primvars.cc` (`primvarAttributeOverride`), `lib/hydramoonray/GeometryMixin.cc` (`restoreVisibility`); `tools/ci/local/deps/pins-image.json` (`openmoonray`: `commit`, `version`, `asset`, `sha256`, `submodule_commits["moonray/hydra/hdMoonray"]`); `tools/ci/local/README.md` (~100-135, stale `NATRON_MOONRAY_*` ARG text and branch name)
  - approach: in `ValueConverter::setAttribute`, for scalar RDL types, when the value is a one-element `VtArray` of a host type that case accepts, set it from the element (one small helper beside `_setAttributeRef`, not a rewrite of the switch); empty or longer arrays keep the "cannot convert" error. In `restoreVisibility`, accept `VtArray<bool>`/`VtArray<int>` of size 1. Branch both forks off the current pin (head of `natron/f24-uat-fix1`: openmoonray `6a7279ce49`, hdMoonray `21359c5b07`) as `natron/m777-primvar-unwrap`; the PM commits and pushes the fork changes, bumps the openmoonray gitlink, then sets the pin. The pin's `sha256` comes from `mirror.py --snapshot-only openmoonray`.
  - verify: the hdMoonray sources compile in the dev image's MoonRay build (dev-image.yml run green); README no longer names `NATRON_MOONRAY_COMMIT`.
  - size: M

- [x] M777.P2.T2 — Prove a camera-invisible card in MoonRay for all three primvar forms
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp`
  - approach: a camera, a light, a ground plane and a card between camera and ground; the card has `primvars:moonray:visible_in_camera` set three ways (scalar `bool` false, scalar `int` 0, `bool[]` `[false]`); in each, the beauty pixels where the card is are the ground's colour (not the card's) and the card's shadow is still on the ground. Follow the file's existing scene-building and pixel-sampling helpers.
  - verify: remote gate on the new dev image: the new test passes for all three forms; all `USDRenderMoonRay*`, `MoonRayDelegate*` and `MoonRayAovs*` tests stay green.
  - size: M

**Verification gate:** mirror upload of the new openmoonray snapshot (`mirror.py upload openmoonray`), `dev-image.yml` run for the new pins-image tag, then remote gate (`build.sh --tests --appimage`) with the new MoonRay pin, full ctest green; PR CI green. UAT AppImage with a steps .md: a USDSetAttribute with Primvar on authors `moonray:visible_in_camera` = false on a card, and in a MoonRay render the card is invisible to camera and still blocks light.

## Decisions

- 2026-12-05 — Primvars are scalar unless the existing or schema attribute is an array, and hdMoonray also unwraps one-element arrays (user): the always-array rule from M52 - USD Layer-Stack Completion only matched schema primvars like `displayColor`; renderer control primvars are scalar, and other tools write one-element arrays, so both sides are fixed.
- 2026-12-14 — Freshness check at claim (natron-executor-4): since M775 - Build Download Mirror the MoonRay pin is the `openmoonray` entry in `tools/ci/local/deps/pins-image.json`, mirrored first, not Dockerfile ARGs; P1.T1's approach rewritten for the node-wide `authoredType` (array-ness per target, schema check, mismatch warning, memo hash); `primvarAttributeOverride` is in `Primvars.cc`; P2.T1 split into the hdMoonray change + re-pin (T1) and the render test (T2). The board's diverged-branches bullet concerns `natron/v2026.29.1`, not the current pin line (`natron/f24-uat-fix1`), so both forks branch off the pin. M664 - Delegate Light Unit Parity (another PM) also bumps the openmoonray pin: whichever merges second rebases its hdMoonray commit onto the other's and re-pins.
- 2026-12-14 — Gate (PM): g1 (run 49358375591) failed only on the shader-manifest drift check (moonray.json's source commit field), fixed in 171e510dfe; g2 cancelled for the M776 - Asset Cache Resilience main merge; g3 (run 49367538927, release, new dev image) green apart from the new visibility tests, whose scene was unlit (a DistantLight's `inputs:intensity` is radiance over its disc; 48000 as in the deep tests, c7b0ce1daf), and the known `USDRenderMoonRayDeepTest` flake (passed on retry). Re-run 49386978031: 19/19 MoonRay and SetAttribute tests pass. UAT AppImage from g3 (app code unchanged since) with steps and a scene file in build/appimages. PR #664 opened; Codex review round 1.
- 2026-12-14 — Review round 1 (Codex, PR #664): 2 minor, 1 nit, all fixed in daedff453d. Scalar vs array of the same element type on different prims is no longer a lookup conflict; hdMoonray also unwraps one-element SdfAssetPath arrays (hdMoonray 81e0333, openmoonray a0327b80ce, mirrored). Re-gate run 49395001745: 1403/1403 (MoonRay deep flake passed on retry), AppImage replaced in build/appimages. Needs: uat.
- 2026-12-15 — UAT approved (user, build daedff453d).
