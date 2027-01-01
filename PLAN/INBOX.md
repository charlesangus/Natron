## Pending

### 2027-01-01T06:30:00Z — info
- refs: M1191
- New flake for M1191 - Gate Flakes Round 6: `USDRenderCyclesLiveTextureTest.AFailedUdimTileShowsMagentaAndWarns` (`Tests/Scene/USDRenderCycles_Test.cpp`) fails `graph.material->hasPersistentMessage()` on release gates: the "UDIM tile 1002 ... shows magenta" message is posted, then gone when checked. Seen on run 53112688240 (M925, first run and rerun) and on the F56 release gate at 9a37ff5db5 (`ctest-shard2.log`, before any M925 code); passes on the fast preset at the same commit. Suspected race: `LiveTextureStore::prepare` posts via `flushWarnings()`, while `USDEmissiveMaterial::renderScene` (~line 289) rebuilds it from `getLiveTextureWarnings()` → `getFailure(setUri)` and clears it when the set failure isn't recorded yet (`setFailureLocked` runs at the end of `prepare()`, skipped when `gaveUp`). Found by natron-executor-7 gating M925 - UDIM Files In Every Delegate.

