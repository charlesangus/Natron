# M962 - Fast Ctest Leg Within Its Step Cap

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Raised by natron-executor-4, 2026-12-18 (refs M477 - Lens Cross-Section Panel). The fast remote gate's "Run ctest suite" step has a 45-minute cap, and the suite has grown to fill it:
- Gate run 50426875492 (d92050f004) hit the cap at 1348/1352 with no failing test. The last tests running were NativeDenoiseProfiledReferenceTest and NativeDenoiseProfiledGpuTest (86 s).

Options to weigh: a higher step cap, a third shard (M851 - Gate Ctest Sharding added the shards), or rebalancing the longest suites across shards.

Acceptance sketch:
- Fast gates finish their ctest legs with clear headroom under the step cap, on slow runners too.
- The longest suites are known, with their times recorded.
