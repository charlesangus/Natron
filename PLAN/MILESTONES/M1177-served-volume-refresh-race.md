# M1177 - Served Volume Refresh Race

Blocked on: M941 - Geometry Labels Only When Shown (doing, natron-executor-2) edits Gui/GeoDisplay.cpp and Tests/GeoDisplayMarkers_Test.cpp.

Fix the GeoDisplayMarkersTest flake: served fog volumes sometimes never show (empty `served->size()` after `waitServedVolumeBoxes()`, GeoDisplayMarkers_Test.cpp ~1573; empty `staged` guides, ~1472). Fails and passes on retry on main (52440953668, 52445135088) and branches (52664799593, 52728517549, 52652184987).

Follow-up of M1168 - Gate Flakes Round 5 (its former task T2).

Hypothesis (unconfirmed): the served-volume refresh returns early when the converted geometry is unchanged (Gui/GeoDisplay.cpp ~3594); if its first collection ran before the index saw the volume, the empty list (~3627) is never collected again, and `waitServedVolumeBoxes()` (~5650) waits on an idle reader. The ~1472 case may be a served VDB file read before it is complete.

Candidate task, as written in M1168:

- [ ] M1177.P1.T1 Collect served volumes again until the index has them
  - size: M
  - files: Gui/GeoDisplay.cpp, Tests/GeoDisplayMarkers_Test.cpp
  - approach: The served-volume refresh returns early when the converted geometry is unchanged (GeoDisplay.cpp ~3594); a first collection that ran before the index saw the volume leaves an empty list forever, and `waitServedVolumeBoxes()` (~5650) waits on an idle reader. Confirm by forcing the order in a test, then key the refresh on the index's volume state too and make the wait cover a pending collection. Check whether the served VDB file can be read before it is complete (:1472 case) and publish only finished files.
  - verify: gate `--repeat-test GeoDisplayMarkersTest:40` with zero failing iterations.

**Verification gate:** `tools/ci/remote/build.sh fast --tests --repeat-test GeoDisplayMarkersTest:40` with zero failing iterations.
