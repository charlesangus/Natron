# M1127 - Release Ccache Hit Rate

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

CI builds lean on two ccache layers: a per-branch `actions/cache` entry restored into the local cache, and the shared remote storage (M493 - Shared Ccache Remote Storage). The first no longer works and the second only helps code that was built recently. Make caching reliable: drop or repair the `actions/cache` layer, and make sure the remote keeps what active branches need.

Diagnosis (2026-12-27, from job logs):

- **The `actions/cache` layer gives no hits.** Local hits per build job: 3 of 2874 (release, push to main, restoring main's own entry), 131 of 2743 (debug, push to main), 3 and 47 on a PR from F46 - UV Editor, 3 and 36 on PR #856. Every job ends with the local cache full at its 3 GB cap after 850 to 1540 cleanups, so one build writes more than the cap holds and evicts what it restored. The cap was set when a build was 1784 compiles and 1.7 to 2.1 GB; a build is now about 2900 compiles.
- **Its saves are refused.** `actions/cache/save` logs "Cache reservation failed: You have reached your configured budget, your cache is now read only". Main's release entry dates from the Nightly of 2026-12-20 and its debug entry from 2026-12-24; pushes to main and the Nightly have failed to replace them since. Usage is 9.6 GB of 10 GB: three ccache entries of 2.86 GB each (release main, debug main, and a per-PR debug entry that only that PR can read) plus the fast entry and the asset and LFS caches. The asset cache's saves fail the same way.
- **The remote storage supplies almost every hit.** Pushes to main on 2026-12-24: 99% remote hits, 9 to 17 real compiles. A PR from F46 - UV Editor on a current base: 75%, 710 real compiles, 62 min debug and 91 min release. No remote errors; 0 to 8 timeouts per job.
- **A stale base gets nothing from it.** PR #856 (M382 - Nucleon Logo And Artwork) changed no C++, but its base, F17 - OpenNucleon Flag Day, had not merged main since 2026-12-16 and its own commits touch only `tools/`. Remote hits were 9% on both presets, with 2273 and 2256 real compiles, 3 h 16 min release and 1 h 44 min debug. Either the server's LRU cap had evicted objects that old, or the dev image's dependency headers changed after that date; the job logs cannot tell these apart.
- **Unexplained:** the push to main of 2026-12-24 21:02 got 99.7% remote hits on debug but 56.8% on release (1241 real compiles, 2 h) in the same run.

Proposed work:
- Remove the ccache `actions/cache` restore and save steps from `ci.yml`, `nightly.yml`, `remote-build.yml` and `release.yml`, keeping the asset and LFS caches. Run ccache against the remote with a local cap that holds one whole build, so nothing is evicted mid-build. This frees about 8.6 GB of the Actions cache, which also unblocks the asset cache saves.
- Have the job summary flag a build whose remote hit rate is low, with the base's age, so a stale base is visible at once.
- Sync a Feature branch with main before a member PR is opened when it has fallen behind.
- Server side (the user's infrastructure): confirm the LRU cap and current usage, and size it for every preset (debug, release, release GPU off, fast) across main and the active branches. Check whether release objects are evicted or time out on upload, which would explain the 56.8% above.

Blocked on: the user's decisions on dropping the `actions/cache` layer, on the remote server's size cap, and on the Actions cache budget.

Acceptance sketch:
- A PR that changes no C++ source, on a base no more than a few days behind main, gets debug and release builds that are almost all cache hits, with hit rates and job times stated before and after.
- No job ends with ccache cleanups, and no cache save is refused for budget.
- The Nightly and release workflows keep the same ccache settings as PR CI.
