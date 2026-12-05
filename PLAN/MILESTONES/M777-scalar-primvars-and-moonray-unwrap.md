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

- [ ] M777.P1.T1 — Author a new primvar as a scalar; keep an existing primvar's array-ness
  - files: `Engine/Nodes/Scene/USDSetAttribute.cpp` (Primvar tooltip, `authoredType`, `valueAt`/`toOneElementArray` use), `Engine/Nodes/Scene/USDSetAttributeLookup.{h,cpp}` (report whether the existing or schema-defined attribute is array-typed, if `Result` does not already), `Tests/Scene/SetAttribute3D_Test.cpp`
  - approach: `renderScene` already looks up the existing attribute (`USDSetAttributeLookup::lookup`) and the schema-defined one (`target.custom = false` path). Decide per target: array if the existing/schema type is an array type, otherwise scalar; only wrap with `toOneElementArray` for arrays. A new primvar is created with `UsdGeomPrimvarsAPI::CreatePrimvar(name, scalarType, constant)`. Keep the lookup off the main thread as it is now. Rename `APrimvarIsAConstantOneElementArray` to say it covers `displayColor` (schema array) and keep its assertions; add tests: a new `moonray:visible_in_camera` bool primvar is a scalar `bool` with constant interpolation; a pre-authored scalar `float` primvar stays scalar; a pre-authored `float[]` primvar stays `float[]` with one element. Bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: `SetAttribute3D*` and `USDSetAttributeLookup*` ctest pass, including the three new tests.
  - size: M

## Phase 777.2: hdMoonray

- [ ] M777.P2.T1 — Unwrap one-element arrays for scalar RDL attributes, re-pin, and prove a camera-invisible card
  - files: the openmoonray fork's hdMoonray sources (`lib/hydramoonray/ValueConverter.cc`, `lib/hydramoonray/GeometryMixin.cc` `restoreVisibility`), `tools/ci/local/Dockerfile` (`NATRON_MOONRAY_COMMIT` and checksum), `Tests/Scene/USDRenderMoonRay_Test.cpp`
  - approach: in `ValueConverter::setAttribute`, for scalar RDL types, when the value is a one-element `VtArray` of a host type that case accepts, set it from the element (one small helper beside `_setAttributeRef`, not a rewrite of the switch). In `restoreVisibility`, accept `VtArray<bool>`/`VtArray<int>` of size 1. Branch the fork off the current pin; first read the board's "MoonRay super-repo branches diverged" context bullet and merge as it says if the pin line has moved. Re-pin. Test: a camera, a light, a ground plane and a card between camera and ground; the card has `primvars:moonray:visible_in_camera` set three ways (scalar `bool` false, scalar `int` 0, `bool[]` `[false]`); in each, the beauty pixels where the card is are the ground's colour (not the card's) and the card's shadow is still on the ground.
  - verify: the new `USDRenderMoonRay` test passes for all three forms; all `USDRenderMoonRay*`, `MoonRayDelegate*` and `MoonRayAovs*` tests stay green on the new pin.
  - size: M

**Verification gate:** remote gate (`build.sh --tests`) with the new MoonRay pin, full ctest green; PR CI green. UAT AppImage with a steps .md: a USDSetAttribute with Primvar on authors `moonray:visible_in_camera` = false on a card, and in a MoonRay render the card is invisible to camera and still blocks light.

## Decisions

- 2026-12-05 — Primvars are scalar unless the existing or schema attribute is an array, and hdMoonray also unwraps one-element arrays (user): the always-array rule from M52 - USD Layer-Stack Completion only matched schema primvars like `displayColor`; renderer control primvars are scalar, and other tools write one-element arrays, so both sides are fixed.
