# M1038 - Storm Light Filters

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Make Storm honour USD light filters where it can, starting with the inbox's suggestion of approximating barn doors and distance decay in the light shading. M779 - USD Light Filters' probe (gate run 51472111798, table in its `## Decisions`) found that this renderer ignores every USD light-filter case, while MoonRay honours `LightFilter` prims with `moonray:class`. The USDLightFilter node warns that filters are ignored here.

Blocked on: M779 - USD Light Filters landing with F38 - Scene Authoring And Lighting (the USDLightFilter node, its attributes and the probe test this extends).

Acceptance sketch:
- M779's probe test shows this renderer honouring each supported filter class and `filterLink`, next to the unfiltered light.
- Classes it cannot express are listed in `## Decisions` with the reason.
- The USDLightFilter node's warning and docs no longer name this renderer for the supported classes.

## Scope

**Out:**
- The other renderers' light filters: each has its own milestone.
