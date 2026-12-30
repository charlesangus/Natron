# M1178 - Projection Sample Keys Wait For Knob Writes

Blocked on: nothing; found while merging F58 - Cache Key Correctness into F34 - Scene Lens Distortion (2026-12-30).

F58 made `SceneLayerEmitter` wait for in-flight knob writes (`KnobContentWrite::awaitNoneInFlight`) before re-checking a layer key. The same recompute-the-key, compare, then store check runs without that wait in `Engine/Nodes/Scene/USDProject3D.cpp` (`keepSamples`, ~1261) and `Engine/Nodes/Scene/USDProjectUV.cpp` (~1498). Both were already on main before F34. Without the wait, undoing an edit made during a render can store samples under the wrong state's key.

Goal: apply F58's guard at both sites, with a test that edits and undoes a projection knob mid-render and checks that the stored samples match the final knob state.
