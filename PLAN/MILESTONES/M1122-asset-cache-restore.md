# M1122 - Asset Cache Restore

**Goal:** every remote gate and PR CI job restores the built test assets from the Actions cache instead of rebuilding them, so "Fetch test assets" takes minutes again.

Found 2026-12-27 while elaborating M962 - Fast Ctest Leg Within Its Step Cap. Since cd500e4239 (F45 - Stills Library, 12-25 23:47) changed the asset recipe key, "Fetch test assets" takes 49-85 min in every Build, Package and Test job of remote gates and PR CI (about 200+ extra runner-min per gate; on 12-26 16:24 it took 5 min). Logs show `Cache not found for input keys: assets-linux-b52dda…`, and on save `Failed to save: Unable to reserve cache with key assets-linux-b52dda…, another job may be creating this cache` (job 161095980352, a main run). The repo's Actions cache holds 11.5 GB against the 10 GB limit; the two assets-linux- entries left are 0.02 GB (12-24/12-26). Prior art: M776 - Asset Cache Resilience (done).

Elaborate at claim: find why no job saves the full assets (concurrent reservation by parallel jobs of the same run, eviction under the size cap, the save path or size changed by F45/F49 additions such as exiv2/ncnn/OpenVINO), make one job per key build-and-save while the others wait or restore, and keep the cache under the limit (evict stale keys; see what fills the 11.5 GB).
