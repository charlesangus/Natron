# M942 - Knob YAML Rejects Unknown Keys

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Proposed by natron-executor-3, 2026-12-18 (refs M866 - Project User Pages In Graph Ops).

The knob YAML decoder (`Serialization/Yaml/KnobYaml.cpp`, `readKnob`/`isKnobLevelMap`) silently drops keys it doesn't recognise. Once a knob map has a `user` key, per-dimension data must go under `value:`. A shorthand such as `{expr: ..., user: {...}}` therefore loses the expression without any error. `decodeKnobsYaml`'s warnings never reach callers such as the test helpers. This came up in a new test in M866: it passed its equality check on input that had already been emptied, and failed only on an explicit field check. Goal: an unknown knob key is an error, or at least a warning that callers and tests can see.

Acceptance sketch:
- An unknown key in a knob map is an error, or a warning that `decodeKnobsYaml`'s callers and the test helpers receive.
- `{expr: ..., user: {...}}` no longer silently loses the expression.

## Scope

**In:**
- Rejecting or reporting unknown keys in `readKnob`/`isKnobLevelMap`.
- Surfacing `decodeKnobsYaml`'s warnings to callers and test helpers.
- Tests for the shorthand case.

**Assumptions:**
- Unconfirmed: existing project files and fixtures use no unknown keys; check with a full-tree decode.
