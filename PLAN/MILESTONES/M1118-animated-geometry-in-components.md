# M1118 - Animated Geometry In Components And Empty Frames

> Stub — elaborate at claim.

Blocked on: M1105 - Layered Export Keeps Geometry landing (it adds the write-time geometry samplers this builds on).

**Goal:** every frame of animated GeoToUSD geometry survives a component export, and geometry that is empty on the first written frame is still exported.

**Context (deferred from M1105's review, 2026-12-27):**
- `flattenEntries()` bakes a time-keyed `natrongeo` sublayer into a component's anonymous part layer at the evaluated frame, so USDWrite's write-time sampling (M1105) can't find or replace it; component outputs keep one frame. Fix needs per-entry resampling, re-flatten and the part copy per part and per geometry variant, with a sampler per part (`GeoLayers::setLayerSampler` allows one layer per owner today).
- In Sublayer or Load As Reference style, geometry that is empty on the first written frame serves no layer, so the export writes none of it; needs serving an empty detail and handling a reference to an empty layer.

**Verify:** animated component exports keep every frame in Layered, Flatten Layers and Flattened; geometry empty on the first frame then present is exported with visibility samples.
