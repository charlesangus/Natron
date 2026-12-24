# M1039 - Cycles Light Filters

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Make Cycles honour USD light filters by translating them in the Cycles delegate fork, starting with the inbox's suggestion of light falloff nodes in the light's shader and light groups. M779 - USD Light Filters' probe (gate run 51472111798, table in its `## Decisions`) found that this renderer ignores every USD light-filter case, while MoonRay honours `LightFilter` prims with `moonray:class`. The USDLightFilter node warns that filters are ignored here.

The filters to honour are the neutral types from M1051 - Lights Through Integrations (Decay, Barn Door, Rod, Cookie), read through its `LightFilterFormat`. `moonray:class` stays MoonRay-only (user, 2026-12-24).

Blocked on: M1051 - Lights Through Integrations landing with F66 - Renderer Integrations (the neutral filter format and its parameters, and the probe test this extends).

Acceptance sketch:
- M779's probe test shows this renderer honouring each supported neutral filter type and `filterLink`, next to the unfiltered light.
- Types and parameters it cannot express are listed in `## Decisions` with the reason.
- The USDLightFilter node's warning and docs no longer name this renderer for the supported types.

## Scope

**Out:**
- The other renderers' light filters: each has its own milestone.
