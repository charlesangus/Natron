# M1169 - Node Load Failure Crash

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time; needs a symbolized backtrace or a local repro first.

Found in M1166 - Material Graph Names And Layout (gate run 52697841842, 2026-12-30). When `Node::load` throws, for example because `Node::setNameInternal` refuses a Python keyword as a script name (`Engine/NodeName.cpp` ~457-459, thrown even on the no-error-check path via `initNodeScriptName` ~70), `AppInstance::createNode` removes the half-built node and returns null (`Engine/AppInstance.cpp` ~1826-1840). In that gate the test process then segfaulted, apparently while tearing down the half-built node; the loader itself guards every missing connector. M1166 stopped its own trigger (keyword names get a trailing underscore), but any other throw inside `Node::load` would still crash the app instead of reporting the error.

## Scope

**In:**
- Reproduce with a node whose creation throws in `Node::load` (a keyword script name is one way), find the crash in the teardown path, and make creation fail cleanly with the error reported.
- A gtest that creates such a node and checks createNode returns null and the app keeps working.
