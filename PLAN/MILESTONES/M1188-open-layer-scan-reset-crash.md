# M1188 - Open Layer Scan Reset Crash

Fix the SIGSEGV in `Project::reset` while it lists the open file layers to keep. Follow-up of M1168 - Gate Flakes Round 5.

## Sightings
- M1168 gate 4 (remote run 52838723972, fast, shard 1, 2026-12-30, branch on main 3270b962b5): `MtlxParityCyclesTest.EveryTranslatedAtomicNodeMatchesItsReferenceOrIsAnAcceptedException` SIGSEGV in phase start, passed on retry. Symbolized stack: `__strncmp_evex` <- `pxr::Sdf_IsAnonLayerIdentifier` <- `Natron::SceneCaches::appendOpenFileLayerPaths` (Engine/Nodes/Scene/SceneQueryPool.cpp ~621) <- `Project::doResetEnd` (Engine/Project.cpp ~4404) <- `Project::reset` <- `MtlxParityCyclesTest::run`. Watchdog log copied to `.local/tmp/flake-evidence/mtlxparitycycles-segv-m1168-gate4-2026-12-30.log` on the natron-executor-4 host.
- natron-executor-8, fast gate shard 1 for M1182 - Dev Loop Remote Tier (2026-12-30): `MtlxParityCyclesTest.RandomNodesMatchTheirReferenceForConstantInputs` SIGSEGV (phase start, after 111 s), passed on retry. Stacks in `.local/tmp/flake-evidence/mtlxparitycycles-segv-2026-12-30.txt` on that host.
- Possibly the same bug: PerFrameMetadataTest SIGSEGV in `KeyedSwitchRendersEachFramesLayout` right after `Project::reset` (job log 163253967945; jump through a dangling pointer; recorded in M1168).

`appendOpenFileLayerPaths` arrived with F58 - Cache Key Correctness (208dbaa36b). It walks `SdfLayer::GetLoadedLayers()`, a set of weak handles, and calls `IsAnonymous()`/`GetRealPath()` on each. A layer another thread (render, query-pool build or idle release) drops between the set's snapshot and the call leaves a dangling identifier.

## Phase 1188.1: Safe layer scan

- [x] M1188.P1.T1 List open file layers without touching layers that are being destroyed
  - files: Engine/Nodes/Scene/SceneQueryPool.cpp (`SceneCaches::appendOpenFileLayerPaths`), Engine/Project.cpp (~4404 caller), a regression test under Tests/Scene/ (SceneCaches or Project reset tests)
  - approach: Confirm the race first (who can release a layer concurrently with `doResetEnd`: SceneQueryPool idle release, renders still winding down, async stage loads). Fix by holding a strong reference while reading each layer (promote each handle to `SdfLayerRefPtr` and skip expired ones; compare via `get_pointer()`, never TfWeakPtr against TfRefPtr, which hangs under C++20), or by taking the scan after `stopQueryBuilds()` and render teardown, or both. Add a test that releases layers from another thread while the scan runs (a stress loop is fine if bounded) and fails or crashes before the fix. No sleeps standing in for synchronisation.
  - verify: the new test passes repeatedly (gate `--repeat-test` on it); gate normal pass with no MtlxParityCyclesTest or PerFrameMetadataTest retry; debug PR CI green first try.
  - size: L

**Verification gate:** `tools/ci/remote/build.sh fast --tests --repeat-test <new test suite>:20` — ctest green with no retry of MtlxParityCyclesTest or PerFrameMetadataTest, repeat clean; then PR CI (debug + release GPU-off) green first try.

## Decisions
- 2026-12-30: Design (opus consultant, after the implementer found no safe listing): GetLoadedLayers() drops the registry lock on return while ~SdfLayer frees _assetInfo before the weak handle expires, and handle promotion outside the file-static registry mutex is unsafe, so no listing of loaded layers is safe. The scan instead checks FileStampRegistry's recorded paths with SdfLayer::Find (promotes under the registry read lock), filtered by SdfFileFormat::FindByExtension, with every Find after FileStampRegistry's mutex is released. clearExcept/coversSameFiles stay as they are (deliberate; FileStamp_Test.cpp:648-671). Changed keep input: an open but unstamped layer no longer keeps same-directory pattern stamps; no test covered that. A Natron-side registry of opened layers was rejected: sublayers, references and payloads open inside USD composition. Layers opened with SDF_FORMAT_ARGS aren't matched (not stamped file paths). Without ASan in CI the stress test can't reliably fail before the fix; deterministic keep/clear tests are the guaranteed coverage. Technical fix, no user call.
- 2026-12-30: T1 in 19128a9c3e. New suite OpenLayerStampsTest (Tests/Scene/OpenLayerStamps_Test.cpp; Tests/Scene picks up the pxr flags FileStamp_Test.cpp lacks): held stamped .usda keeps its stamp across reset, a held sequence member keeps its pattern, bounded 20000-scan stress. Stamp paths are absolute except a relative file-knob path in an unsaved project, which Find resolves against the CWD (wrong keep at worst, no crash). Gate 1 = fast --tests --repeat-test OpenLayerStampsTest:20.
