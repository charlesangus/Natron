# M929 - Pyro Volume Material Shadows

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Epic E22 - Simulation And Solvers, Feature F35 - Pyro. Filed 2026-12-14 from M547 - Pyro Look And Post-Process (change-request), as "Pyro Volume Material Shadows And Create Material".

Boundary with M893 - Volume Look In USDVolumeMaterial: M893 owns the look controls on `USDVolumeMaterial` (viewer default shading, Emission Mode grid/ramp/blackbody, second emission, scatter grid) and deletes `PyroBakeVolume`. This milestone owns only the shadow controls and the Create Material button. M893 does not mention shadows or Create Material, so the two touch `Engine/Nodes/Scene/USDVolumeMaterial.cpp` and the viewer volume glslfx and need ordering: Deps on M893 is likely, and it also means PyroBakeVolume is gone, so the button only goes on PyroSolver's Look tab.

Until this lands, the pyro shadow knobs are inert. The milestone gives `USDVolumeMaterial` shadow controls with a mapping per renderer, and a Create Material button that wires a pyro node to a material.

Acceptance sketch:
- A shadowed smoke column renders with the shadow colour, density and ambient scale in Cycles and Storm.
- Create Material makes a `USDVolumeMaterial`, fills Material Path and links the pyro shadow knobs to the material's by expression.

## Scope

**In:**
- Shadow Color, Shadow Density and Ambient Shadow Scale controls on `USDVolumeMaterial` (`Engine/Nodes/Scene/USDVolumeMaterial.cpp`).
- A mapping per renderer: Cycles (a light-path "is shadow ray" mix on density and colour), Storm (`natronVolume.glslfx`), MoonRay (check whether BaseVolume has a shadow-only input; unverified).
- A Create Material button on PyroSolver's Look tab (and on PyroBakeVolume while it exists) that creates a `USDVolumeMaterial`, fills Material Path (added in M547.P1.T3) and links the pyro shadow knobs to the material's by expression.
- Verification with Cycles and Storm renders of a shadowed smoke column.

**Out:**
- Emission modes, blackbody and the scatter grid: M893 - Volume Look In USDVolumeMaterial.

**Assumptions:**
- Unverified: MoonRay's BaseVolume may have no shadow-only input; if not, document the gap instead of faking it.

## Decisions

- 2026-12-25: Cancelled as superseded (user, 2026-12-25). Shadow colour, shadow density and ambient shadow scale are non-physical (shadow rays seeing different extinction than camera rays); USDVolumeMaterial already has the physical controls (Density, Color as scattering, Absorption Color, Anisotropy), which behave the same in every renderer. The PyroSolver shadow knobs and Material Path were removed with the Look tab (M881, M893), and M895 - Pyro Toolsets creates and binds the material, so no Create Material button either.
