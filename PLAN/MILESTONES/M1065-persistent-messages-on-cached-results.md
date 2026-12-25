# M1065 - Persistent Messages On Cached Results

Stub. Goal: a node's persistent warning or error always matches the result being shown, including when that result comes from the cache.

Context (from M737 - UV Pins And Interactive Flatten, 2026-12-24):
- Nodes set and clear persistent messages inside their cook (`renderGeometry`, render).
- When an edit returns a node's hash to a previously cooked state, the cache serves the old result without cooking. The message from the most recent cook then stays, even though it belongs to a different state.
- M737 fixed GeoUVFlatten locally by clearing its stale-pin message when the pins change.
- A framework fix would store the message with the cached result and replay it, or clear it, on a cache hit.

To elaborate: audit which nodes set persistent messages in their cook, then choose between storing messages per cache entry and clearing them on every hash change.
