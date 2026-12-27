# M1120 - Time-Varying Removed Attribute Blocks

> Stub — elaborate at claim.

Blocked on: F68 - Geometry USD Bridge Fixes landing (M1106's removed-attribute blocking).

**Goal:** a geometry attribute removed on only some frames is blocked only on those frames when GeoToUSD output is written over a range.

**Context (deferred from F68's Feature review, 2026-12-27):** `planRemovedAttributeBlocks()` authors each block as a static default, but frames are converted one at a time (`convertFrames()`, USDWrite's per-frame sampling). An attribute deleted on frame 10 only ends up blocked for every frame, or the block and per-frame values disagree. Needs a range rule for blocks across frames (time-sampled blocks vs static), covering convertFrames, USDWrite sampling and the GeoToUSD.md docs.

**Verify:** an attribute removed on a subset of frames reads back blocked on those frames and with its source values on the others, in Layered, Flatten Layers and Flattened writes.
