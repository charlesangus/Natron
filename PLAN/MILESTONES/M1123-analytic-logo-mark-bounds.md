# M1123 - Analytic Logo Mark Bounds

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

`tools/branding/logo/brand.py`'s `bbox()` finds a mark's bounds by rasterising it at 2048 px with CairoSVG and reading the image's bounding box. The translate and scale numbers in every master and splash SVG come from that, so `gen.py` plus `brand.py` reproduce the committed SVGs byte for byte only on the same CairoSVG and cairo build. Compute the bounds from the geometry instead (the marks are exact lines and circular arcs in `clean.py`), so the generator's output no longer depends on a rasteriser. This shifts those numbers slightly, so every master, splash SVG and PNG under `Gui/Resources/Branding/` is rewritten and must be checked to be visually identical. Found in the review of M382 - Nucleon Logo And Artwork (PR #856), where it was deferred because the approved art could not change.

Blocked on: the next time the user allows the Nucleon art to be regenerated (a deliberate art revision, or M386 - Nucleon Branding And Packaging if the user agrees to fold it in).

Acceptance sketch:
- `bbox()` uses no raster; `gen.py` then `brand.py` write the same bytes on two hosts with different cairo builds.
- A pixel diff of every regenerated PNG against the previous one shows at most anti-aliasing-level differences, and the user accepts the regenerated set.
- The README's note that byte-for-byte output depends on the cairo build is removed.
