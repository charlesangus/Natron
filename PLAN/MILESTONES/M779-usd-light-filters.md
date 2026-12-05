# M779 - USD Light Filters

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Author UsdLux light filters and attach them to lights. A `USDLightFilter` scene source defines a `UsdLuxLightFilter` prim, or a renderer-specific filter type a bundled delegate translates (MoonRay's decay, barn door, rod and cookie filters, if hdMoonray reads them). USDLight gains a Filters prim pattern authoring the light's `filters` relationship, and the filter's `filterLink` collection is authored from Includes and Excludes patterns, as M567 - USD Light Linking does for light links. Phase 1 probes which of Storm, Cycles, MoonRay and Nucleon Utility honour filters at all, and the docs record the table. Light filters are a gap in the 2026-12-05 UsdLux coverage review: M573 - USDLightMixer Node, M567 - USD Light Linking and M664 - Delegate Light Unit Parity all exclude them with no milestone.

Blocked on: M778 - USDLight Full Schema, which reworks USDLight's knob layout and shaping groups that the Filters pattern and the filter node's knobs follow.

Acceptance sketch:
- A USDLightFilter attached to a USDLight through its Filters pattern changes the render on every delegate the probe found to support it, and the node warns naming the delegates that ignore it.
- `filterLink` includes and excludes limit a filter to the matched geometry where the delegate supports it.
- Docs carry the per-delegate support table.

## Scope

**Out:**
- Delegate fork changes to make an unsupported delegate honour filters: recorded as follow-ups from the probe, not done here.
- Filter rows or columns in M573 - USDLightMixer Node.
