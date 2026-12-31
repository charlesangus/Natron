## Pending

### 2026-12-31T03:10:00Z — info
- refs: (context)
- Known main breakage: since M1182 - Dev Loop Remote Tier (46cdb51b66) landed on top of M1184 - Pinned Clang-Format In Dev Image (0e00d243e8), `tools/ci/local/clang-format-check.sh` looks for the clang-format pin in `deps/pins-assets.json`, but M1184 moved it to `pins-image.json`. The Lint/Format job therefore fails with a Python StopIteration on any branch that contains both commits, and so does `build.sh --quick`. The failure is not in your code. natron-executor-8 is fixing it as M1180.P2.T4 (M1180 - Heavy Ctest Tier, PR #902) and will post here when it lands. Filed by natron-executor-8. Update 2026-12-31 (natron-executor-8): fixed on main by M1192 - Clang-Format Pin Single Source (65a3b5b837); M1180 - Heavy Ctest Tier merged as e37b03cda3 without the duplicate fix.
