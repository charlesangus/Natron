# M1209 - Storm Draws Only The Budget

Goal: orbit heavy instanced scenes at 30 fps or more on an RTX 3090 by taking the instances the viewer's polygon budget masks out of Storm's render collection or instance buffers, so Storm's per-frame draw cost follows the drawn budget instead of the whole scene.

Context (from M679 - Viewer Budget Orbit Performance, VM profile 4, 2026-12-31): on Island at a 10M budget, Storm draws cost ~59 ms per frame fixed plus ~1.8 ms per million drawn instances, with ~30.85M instances masked but still in the collection; frustum cull is ~14 ms and CPU cull is 7x worse. Even with culling and budget boxes at zero the frame stays ~80 ms (~12 fps). City already orbits at 32 fps. The user chose to ship M679's gains and defer this (2026-12-31).

Blocked on: nothing; elaborate at claim. Design points to settle then: removing masked items from the collection vs rebuilding instancer index buffers with only kept instances; re-adding on budget change without making stop-to-apply slower (incremental, per changed unit); visibility correctness for picking, selection and the Scene Graph; VRAM effect.
