# M879 - Texture Painting UAT Round 2

Fixes the F11 - Texture Painting UAT feedback from 2026-12-18, given by the user on the round-8 AppImage built from 57755c7d32. Member of F11. It branches from `ship/f11-texture-painting`, the branch PR #502 ships, and merges back into it.

## Feedback (user, 2026-12-18, verbatim)

- geotexturepaint - "over base" renders the stroke unpremultiplied if there's no base (should be premultiplied)
- usdtexturepaint - animated mode, changing frames is very slow, long "scene updating", slow to update viewer, etc.
- control clashing - the new viewer select/transform etc controls are active at the same time as the paint, which is wrong; the idea is that a node with its own on-screen controls uses the "node handle" setting to show its own controls and hide the others, that's what this should do
- some kind of cache issue or similar with geotexturepaint, painted some solid strokes, then some clones, then the clones started looking corrupted (no longer affecting the solid strokes, patchy) and after that the node no longer seemed to update in the viewer (new strokes had no effect), just stuck on "updating scene"
- clone should still be able to paint _from_ other frames even in static texture mode
- 3d viewer becomes very slow to update once there are texture paint nodes involved, switching from viewing geotexturepaint on a one-poly card to a usdtexturepaint on a cube primitive takes doubledigit seconds+; deleting the viewer fixes it temporarily
- UV tools: they can't be tested without the UV viewer, so they are accepted as they are. Checking them is filed for F46 - UV Editor.

## Scope

**In:** the six defects above.

**Out:**
- UV tool checks, which belong to F46.
- New brushes or modes.

## Tasks

Elaborated after diagnosis. Each defect gets a consultant diagnosis first, then one fix task.

## Decisions
