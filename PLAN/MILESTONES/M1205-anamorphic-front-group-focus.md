# M1205 - Anamorphic Front-Group Focus

Stub. Goal: traced front-anamorphic lenses should keep their anamorphic bokeh shape at every focus distance, as real front anamorphics do.

Context: the lens table focuses by moving the sensor (`focusBuild`, `Engine/Nodes/Filter/LensTable.cpp` ~2580–2625). A front cylindrical group can't be refocused that way, so its x and y foci only coincide at the distance it was designed for. Off that distance the bokeh goes round or wider than tall. For `Tests/fixtures/optics/anamorphic_2x.zmx` (front Galilean set for 5 m), a highlight at 8 m comes out 0.79 tall:wide at 2 m focus, 3.09 at 5 m and 0.69 at 12 m. Database anamorphics such as `Atlas/orion-40mm-t2` rendered round discs (27x27 px) in M479 - Lens Bokeh Parity Audit's showcase. Real front anamorphics focus the front group (or a dedicated focus element) together with, or instead of, the spherical back. Found by M479 - Lens Bokeh Parity Audit's P2.T4 diagnosis, 2026-12-31.

Likely shape: model the focus group per lens (front cylinder group distance, or a focusing element given in the prescription/overlay metadata), build the table with that focus mechanism, and add a unit test at render settings (36 mm film back, f/2.8, focus away from the design distance) asserting the desqueezed disc stays taller than wide.

Feature: F13 - ZDefocus Rework. Work happens on `feature/f13-zdefocus-rework`.

## Decisions

- 2026-12-31 — **Part of F13 - ZDefocus Rework (user):** "yes, include m1205 in f13". The Feature ships only with anamorphic bokeh correct at every focus distance.
