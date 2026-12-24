# M1040 - Nucleon Utility Light Filters

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Make the in-tree Nucleon Utility renderer honour USD light filters, on CPU and GPU, by evaluating them in its light sampling. M779 - USD Light Filters' probe (gate run 51472111798, table in its `## Decisions`) found that this renderer ignores every USD light-filter case, while MoonRay honours `LightFilter` prims with `moonray:class`. The USDLightFilter node warns that filters are ignored here.

Blocked on: M779 - USD Light Filters landing with F38 - Scene Authoring And Lighting (the USDLightFilter node, its attributes and the probe test this extends).

Acceptance sketch:
- M779's probe test shows this renderer honouring each supported filter class and `filterLink`, next to the unfiltered light.
- Classes it cannot express are listed in `## Decisions` with the reason.
- The USDLightFilter node's warning and docs no longer name this renderer for the supported classes.

## Scope

**Out:**
- The other renderers' light filters: each has its own milestone.
