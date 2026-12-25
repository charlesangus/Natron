# M1066 - Scene Lens Consumer Helpers

Goal: one shared helper layer for the four scene-lens consumers (USDProject3D, USDProjectUV, CardProject25D, LensDistortion), replacing code each of them copies. Deferred from the F34 - Scene Lens Distortion review on PR #819 (findings 3–5).

Blocked on: F34 - Scene Lens Distortion landing on main.

- Per-frame lens resolve, dedupe and collapse are duplicated between USDProject3D and `SceneProjectionCameras::resolveLensMaps`. Share them, with a choice of loading the map or only looking it up.
- The camera and lens menus are built separately in each node. Make one helper (a list-only variant of `SceneLensSource::menuWork`) and use it in all four.
- The four nodes each build the Lens knob by hand. Add a `SceneLensSource::createLensKnob`.

No behaviour change. Every knob label and default stays the same, and the existing lens GUI scripts and Scene ctests are the gate.
