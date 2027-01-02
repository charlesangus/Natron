# M1231 - PyroSolver Spill Writes Outside Commit Lock

**Goal:** PyroSolver's `commitOutput` calls `_simCache->insert` while holding `_commitMutex`. An insert that evicts frames writes them to disk under the lock, so a reset or knob edit on the main thread waits for disk I/O.

**Context:** found in the review of M920 - GeoSolverEnd Commit Race (PR #964). That PR fixed the same problem in GeoSolverEnd by adding `GeoSimCache::insertDeferringSpills` / `writeDeferredSpills`: insert and bookkeeping under the lock, spill writes after it is released. `writeSpills` already tolerates a cache cleared in between. Reuse those calls in `Engine/Nodes/Pyro/PyroSolver.cpp` once M920 has merged.

**Verification gate:** remote build.sh `--tests`, covering `ctest -R PyroSolver`.
