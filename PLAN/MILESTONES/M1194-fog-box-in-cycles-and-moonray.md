# M1194 - Fog Box In Cycles And MoonRay

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Render the USDFogBox node from M760 - Utility Renderer Volumes in Cycles and MoonRay, so a comp can switch renderers without losing its haze. Each delegate maps the field-less, box-bounded volume and its `natron:fog:*` attributes (density, noise amplitude, frequency, octaves, offset) to its own homogeneous or procedural volume shading, for example a box with a volume shader, matching Utility's look within each renderer's own integrator.

Blocked on: M760 - Utility Renderer Volumes settling how USDFogBox authors its prim (M760.P6.T1: whether UsdImaging serves a field-less volume, or a schema tag is needed) and the exact noise function.

Acceptance sketch:
- A USDFogBox lit by a spot light through a card renders a shaft in Cycles and in MoonRay as in Natron Utility.
- Noise amplitude, frequency and offset change the look the same way in all three renderers.
- Neither delegate warns that the Fog Box is skipped.
