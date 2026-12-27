# M1127 - Release Ccache Hit Rate

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

PR CI's release build gets almost nothing from ccache, so every PR pays a near-full release compile. Measured on run 52111671654 (PR #856, M382 - Nucleon Logo And Artwork, an art-only change, 2026-12-27): the release job took 3 h 16 min; of 2524 cacheable compiles, the restored actions/cache entry gave 3 hits (0.12%), the shared remote storage gave 248 (9.84%), and 2273 were real compiles. The debug job took 1 h 44 min. Find out why and raise the hit rate.

What the run showed:
- The only release cache in the repository is `ccache-linux-release-main-50606404037`, saved by the Nightly run of 2026-12-20 at main 72d3367cd3. Main had moved 37 commits since, and the PR's base differed from that commit in 274 headers, 61 of them in `Engine/`.
- `ci.yml`'s release job saves its ccache only on `push` events, so PR builds never refresh it, and no push build had left a newer release entry.
- The local cache sat at its 3 GB cap (`CCACHE_MAXSIZE: 3G`, 99.99% full) and ran 890 cleanups during the one build, so entries were being evicted as the build wrote new ones.
- The repository's Actions cache usage was 9.6 GB of GitHub's 10 GB, in 16 entries, so GitHub's own eviction may be removing newer ccache entries.
- A local hit rate of 0.12% is lower than header drift alone would suggest. Whether the Nightly's release compile differs from PR CI's in flags, defines or paths, so that its entries can never hit, is not established.

Blocked on: a diagnosis of which of the causes above dominates (compare the Nightly's and PR CI's release compile commands and ccache input hashes for one translation unit; read a main push run's release job and its save step).

Acceptance sketch:
- A PR that changes no C++ source gets a release build that is mostly cache hits, with the hit rate and job time stated before and after.
- The release ccache on main is refreshed at least as often as main's headers move, and fits its size cap without cleanups during a build.
- The Nightly and release workflows keep the same ccache settings as PR CI's release job.
