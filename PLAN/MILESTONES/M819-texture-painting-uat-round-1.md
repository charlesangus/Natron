# M819 - Texture Painting UAT Round 1

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Fixes the F11 - Texture Painting UAT round 1 feedback (user, 2026-12-05). The painting works but isn't usable: after every stroke the viewer sits on "updating scene..." for seconds to tens of seconds, and memory grows until the kernel kills Natron, even with one UDIM and fewer than 20 strokes. Also: Ctrl for the clone offset clashes with camera orbit; paint-only mode draws strokes unpremultiplied (they must be premultiplied); "BG<x> Mode" should become "BG<x> Projection" with modes Camera and Viewport. The user asked for a careful performance pass over the whole paint path, and a look at Blender's texture painting code for anything worth learning.

Blocked on: a profiling and code-reading pass over the paint path (stroke → texture update → scene update → viewer), with Blender's texture paint (`source/blender/editors/sculpt_paint/paint_image_proj.cc` and the partial-update / tiled undo machinery) as a reference, to name where the time and memory go before tasks can be written.

Acceptance sketch:
- A stroke on a one-UDIM 4K texture updates the viewer interactively (well under a frame budget per dab batch), with no multi-second "updating scene..." stall.
- Memory stays flat across 100+ strokes in a simple scene (bounded undo/history, no per-stroke full-texture copies or scene rebuild leaks).
- Clone offset uses a modifier that doesn't clash with camera navigation.
- Paint-only strokes are premultiplied.
- "BG<x> Projection" knobs with Camera / Viewport modes; labels match script names.
