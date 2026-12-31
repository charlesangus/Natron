# M1196 - Python Input Reads Match Connect Checks

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).
Blocked on: elaboration at claim time (the claiming PM elaborates it before its first task).

Found by M663 - Roto Still Frame And Edit Speed (2026-12-31). In Python, `Effect.getInput(i)` returns the node's committed input, while `Effect.connectInput(i, node)` is checked against the GUI input, which can still be queued behind a running render. A script can see `None` from `getInput` and still have `connectInput` refused silently ("input already connected", no warning in the log). The roto GUI bench works around it by always disconnecting and retrying the connect (`tools/bench/gui/roto_bench.py`, `view()`).

Goal: a script sees one consistent input state — either `getInput` reports the pending GUI input, or `connectInput` applies against the same state `getInput` reads — and a refused connect raises or warns instead of failing silently. Remove the bench's retry workaround once fixed.
