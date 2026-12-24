# M1058 - Leaner CI

Cuts redundant load on the 20 hosted runner slots (user, 2026-12-24). On 2026-12-24, 124 runs were created between 12:00 and 16:00 UTC against 0-68 in the same window of the week before, and about 38 jobs were queued.

## Scope

**In:**
- No `Build and test`, `Lint` or fast cache-warm run on a push to `main` (user, 2026-12-24). `Build and test` and the cache-warm build run once a day on `main` instead (planner's addition): the nightly has no debug build, and main's caches need refreshing.
- Only `main` saves `actions/cache` ccache entries. Per-branch entries filled the 60 GB budget, so the cache was read-only from 2026-12-20 to 2026-12-24; 33 dead entries (55 GB) were deleted on 2026-12-24.
- The nightly GPU-off compile error: `HydraRenderImpl.h` forward-declared `MtlxColour` and `Project` only inside `NATRON_HAVE_GPU`.

**Out:**
- Test failures the GPU-off nightly may show once it compiles again.

## Phase 1058.1: CI triggers, cache saves and the GPU-off build

- [x] M1058.P1.T1 — Workflow triggers and cache saves
- [x] M1058.P1.T2 — Forward declarations in `HydraRenderImpl.h`

**Verification gate:** remote `tools/ci/remote/build.sh release --cmake-arg -DNATRON_GPU=OFF` and PR CI green.
