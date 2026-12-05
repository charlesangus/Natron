## Pending

### 2026-12-05T05:30:00Z — change-request — debug Tests link runs out of memory in PR CI
The PR CI debug leg's `Tests/Tests` link is killed by the OOM killer (`ld terminated with signal 9`) even with `NATRON_LINK_JOBS: 1` (ci.yml:275): seen on PR #540 (M238 follow-up) and PR #539 (M468) on 2026-12-05; a rerun usually passes, so it sits right at the 16 GB runner's limit. Options: link with `-Wl,--no-keep-memory` / `--reduce-memory-overheads`, use lld or mold, `-gsplit-dwarf` (debug info out of the link), or split the Tests executable by area. Small, E2. (natron-executor-6)
