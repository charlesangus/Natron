# M1148 - Volume Scatter Colour Field

Member of F70 - High-Res Pyro Looks: branches off and merges into `feature/f70-high-res-pyro-looks` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

USDVolumeMaterial can colour a volume's emission from a field (Emission Color Field), but its scattering colour is one constant (`kUSDVolumeMaterialParamColor`). So smoke that carries `Cd`, the existing Color Smoke toolset's included, renders in a single colour. Found while planning M1144 - Coloured Dust Burst Toolset, which needs it.

## Scope
**In:**
- A **Color Field** control naming an RGB field that multiplies Color, in Cycles, MoonRay and Storm.
- The existing Color Smoke toolset sets it to `Cd`.

**Out:**
- Absorption colour from a field. No milestone owns this.
- Other changes to the getting-started toolsets.

**Edge cases:**
- Empty (the default): the authored material is identical to today's.
- A field the volume does not have: Color is used alone, and the node or renderer warns as it does for Emission Color Field.
- `Cd` is zero outside the coloured voxels, so interpolation at a cloud's edge must not darken the rim.

**Assumptions:**
- MoonRay's `BaseVolume` scattering colour accepts a map input, as its emission colour does. T2 checks this first; if it does not, report before going on.

## Phase 1148.1: Material
- [ ] M1148.P1.T1 — Color Field control, Cycles
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.{h,cpp}` (Emission Color Field at about lines 618 and 930 is the pattern), `Engine/Nodes/Scene/docs/USDVolumeMaterial.md`, its gtest (find with `grep -rl USDVolumeMaterial Tests`)
  - approach: add the grid-name knob, label "Color Field", script name `colorField`. Author a `cycles_attribute` multiplied by Color into the volume's colour input when it is set.
  - verify: gtests check the network with and without the field, and a Cycles render of a two-colour volume shows both colours.
  - size: M
- [ ] M1148.P1.T2 — MoonRay
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.cpp`, `Engine/Nodes/Scene/MoonRayVolumeFields.{h,cpp}`
  - approach: bind the field through the same map route the emission grid uses, multiplied by Color, into the scattering colour.
  - verify: a MoonRay render of the two-colour volume shows both colours.
  - size: L
- [ ] M1148.P1.T3 — Storm
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.cpp`, the `natronVolume.glslfx` shader
  - approach: read the field with an `HwFieldReader_float3`, as Emission Color Field does, and multiply Color by it.
  - verify: a Storm render of the two-colour volume shows both colours, and goldens without the field are unchanged.
  - size: M
- [ ] M1148.P1.T4 — Color Smoke uses it
  - files: `Gui/Resources/PyPlugs/pyroToolsets.py` (`COLOR_SMOKE`), `Tests/gui/m895_pyro_toolsets.py`
  - approach: set `colorField` to `Cd` in that toolset's material.
  - verify: the script finds the smoke orange in the Storm render, not grey.
  - size: M

**Verification gate:** full ctest green; `m895_pyro_toolsets.py` passes; the two-colour volume renders with both colours and no dark rim in Cycles, MoonRay and Storm.
