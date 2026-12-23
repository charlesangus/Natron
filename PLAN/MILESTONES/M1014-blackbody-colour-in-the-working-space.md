# M1014 - Blackbody Colour In The Working Space

Stub. Follow-up from M893 - Volume Look In USDVolumeMaterial (review finding, PR #777).

**Goal:** USDVolumeMaterial's Blackbody emission produces the same colour in every renderer whatever the project working space is. Today Storm (natronVolume.glslfx) and MoonRay (RampMap Planck stops) author `getBlackbodyEmission`'s linear Rec.709 values unchanged, while Cycles' `blackbody` node converts into the scene's own working space; every other colour knob on the node is documented as "in the project working space". The tooltip currently documents the mismatch.

**Approach to elaborate:** get the project working-space matrix (OCIO) into the material authoring, convert the Planck colour into it for Storm and MoonRay, and make Cycles' scene working space match; add a render test in a non-Rec.709 working space (e.g. ACEScg).

Blocked on: nothing.
