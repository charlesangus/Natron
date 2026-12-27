# M382 - Nucleon Logo And Artwork

Design the Nucleon logo and produce every piece of art the app ships with: the app icon set, the project-file icon, the startup and project-loading splashes, and the About-dialog logo. Start with four agent-drafted SVG concepts. The user picks one and refines it over a couple of rounds, and the chosen mark is then rendered into every size the app needs from one script. This is the one F17 - OpenNucleon Flag Day member that may start before the switchover. It merges into the Feature branch only, as files nothing references yet. M386 - Nucleon Branding And Packaging wires it in.

Context:
- **Art being replaced** (all in `Gui/Resources/Images/`, registered in `Gui/GuiResources.qrc`):
  - `splashscreen.png`, 767x465 grayscale, with its source `splashscreen.svg`
  - `loadProjectSplashscreen.png`, 768x301
  - `natronIcon256_linux.png`, the app and window icon, which `Gui/AboutWindow.cpp` also shows at 128 px
  - `natronProjectIcon_linux.png`, the MIME icon
  - the `natronIcon.svg` master, plus `natronIcon.pdf`, `natronIcon.icns` (dead) and `natronIcon-README.txt`
  - `Images/Other/natron_picto_{tools,viewer}.svg`, which nothing references
- **Text overlays are drawn by code.** `Gui/SplashScreen.cpp` scales the pixmap and draws the status text at (120, 100) and the version at (20, height − 15). The project splash draws at (250, height − 51) and (300, height/2). Each new splash must keep a clear, dark band where M386 - Nucleon Branding And Packaging will place that text. Record the band rectangles in `Gui/Resources/Branding/README.md`.
- **Renderer:** no `rsvg-convert` or Inkscape on the host. Use CairoSVG (`pip install --user --break-system-packages cairosvg`), the same inside or outside natron-dev, so renders are reproducible.
- **Screenshots go to the user one file each** via SendUserFile, never as a contact sheet.

## Scope

**In:**
- Four logo concepts, each a distinct direction:
  1. an abstract nucleus of clustered spheres
  2. an orbital ring
  3. a geometric N monogram
  4. a node-graph motif
- Each concept is a flat mark plus a "Nucleon" wordmark.
- Up to two refinement rounds on the chosen concept.
- The final set:
  - mark and wordmark SVG masters
  - app icon PNGs at 16, 24, 32, 48, 64, 128, 256 and 512 px
  - a project-file icon at the same sizes
  - startup splash at 1x (768x464) and 2x
  - loading-project splash at 1x (768x300) and 2x
  - About logo at 128 and 256 px
  - a render script and a README
- Splash direction (user): the mark plus the wordmark on a dark background with a subtle accent gradient, and a reserved text band.

**Out:**
- Wiring the art into qrc, code, the desktop file or the AppImage: M386 - Nucleon Branding And Packaging.
- Deleting the old Natron images: M386 - Nucleon Branding And Packaging.
- Replacing the UI icon set in `Gui/Resources/Icons/natron/`, which is product-neutral. The directory rename belongs to M385 - OpenNucleon Code Rename.
- A website or social-media art.

**Edge cases:**
- **Small sizes.** The mark must stay legible at 16 px. Concepts that turn to mush at 16 px are flagged in the concept round rather than dropped silently. A simplified small-size variant SVG is allowed.
- **Fonts.** Convert the wordmark to outlined paths so no font is needed at runtime. If it starts from a font, that font must be OFL or similarly GPLv3-compatible; record it in the README and in `tools/license/components/`.
- **Light and dark.** Every concept render shows the mark on both a dark (#1e1e1e) and a light (#f0f0f0) background, because desktop icon themes vary.

**Assumptions:**
- Unconfirmed: two refinement rounds are enough; a third goes back to the user as a `response` question rather than continuing.
- CairoSVG renders the SVG features the concepts use (gradients, clip paths). Concepts avoid filters such as blur, which CairoSVG handles poorly.

## Phase 382.1: Concepts

- [x] M382.P1.T1 — Draft four logo concepts as SVG
  - files: `Gui/Resources/Branding/concepts/{nucleus,orbital,monogram,graph}.svg` (new)
  - approach: Hand-write four SVGs, one per direction in `## Scope`. Each file holds the mark alone (square viewBox 0 0 512 512) and a horizontal lockup with the "Nucleon" wordmark as outlined paths. Use flat shapes and at most three colours, with a palette that works on both dark and light backgrounds. Keep geometry simple enough to read at 16 px. No filters or embedded bitmaps.
  - verify: `python3 -c "import cairosvg"` renders each file without error, and `xmllint --noout` passes on all four.
  - size: L

- [x] M382.P1.T2 — Render the concept sheets and send them for a pick
  - files: `tools/branding/render.py` (new), output under `build/branding/concepts/` (untracked)
  - approach: `render.py` uses CairoSVG to render any SVG to PNG at a list of sizes, over a given background colour. For each concept, render the mark at 16, 32 and 256 px on dark and on light, plus the lockup at 1024 px wide on dark. Send one PNG per concept-and-background via SendUserFile, then put the pick to the user as a `response` question under `# Open questions`.
  - verify: `render.py` exits 0 and produces the expected files. The pick is recorded in this milestone's `## Decisions`.
  - size: M

## Phase 382.2: Refinement

- [x] M382.P2.T1 — Refine the chosen concept per the user's feedback
  - files: `Gui/Resources/Branding/nucleon-mark.svg`, `Gui/Resources/Branding/nucleon-lockup.svg`, `Gui/Resources/Branding/nucleon-mark-small.svg` (optional), all new
  - approach: Promote the picked concept to the masters, applying the user's notes. Add a small-size variant only if the 16 px render loses detail. Re-render with `render.py`, send the renders, and ask again. Repeat for at most two rounds. Record each round's notes in `## Decisions`.
  - verify: The user approves the mark and the lockup; the approval is recorded in `## Decisions`.
  - size: M

## Phase 382.3: Final Art Set

- [x] M382.P3.T1 — Build the icon set and the project-file icon
  - files: `Gui/Resources/Branding/nucleon-project.svg` (new), `Gui/Resources/Branding/icons/` (new PNGs), `tools/branding/render.py`
  - approach: Draw the project-file icon as a document glyph carrying the mark. Extend `render.py` with a `--set` mode that renders the app icon and the project icon at 16, 24, 32, 48, 64, 128, 256 and 512 px, using the small-size variant for 16 to 32 px when it exists. Name the files `nucleon-<size>.png` and `nucleon-project-<size>.png`. Commit the PNGs, which are small, so the build doesn't need CairoSVG.
  - verify: `render.py --set` regenerates byte-identical PNGs from the committed SVGs (run it twice and compare the `sha256sum`s). `file` reports the expected dimensions for every PNG.
  - size: M

- [x] M382.P3.T2 — Build the two splashes and the About logo
  - files: `Gui/Resources/Branding/splash.svg`, `Gui/Resources/Branding/splash-loading.svg`, `Gui/Resources/Branding/splash{,@2x}.png`, `Gui/Resources/Branding/splash-loading{,@2x}.png`, `Gui/Resources/Branding/about-{128,256}.png` (all new), `tools/branding/render.py`
  - approach:
    - Startup splash: 768x464 viewBox, with the lockup on a dark background with a subtle accent gradient.
    - Loading splash: the same design at 768x300.
    - Keep a clear band for the code-drawn text in each, sized to hold the existing strings at the existing font size. Record each band's rectangle in px.
    - Render both at 1x and 2x, and the About logo from the mark at 128 and 256 px.
    - Send the two 1x splashes to the user for approval.
  - verify: `render.py` reproduces the PNGs byte for byte. The user approves both splashes (recorded in `## Decisions`).
  - size: M

- [x] M382.P3.T3 — Document the art set and record the licences
  - files: `Gui/Resources/Branding/README.md` (new), `tools/license/components/README.md`
  - approach: The README lists every file, what it is for and which current Natron asset it will replace. It gives each splash's text-band rectangles, the palette hex values, the render command (`python3 tools/branding/render.py --set`) and the font provenance. Add the wordmark font to the component list if one was used. The art itself is GPL-3.0-or-later with the project.
  - verify: Every file under `Gui/Resources/Branding/` is named in the README, checked with a short `ls` and grep loop in the PR description.
  - size: M

**Verification gate:**
- `python3 tools/branding/render.py --set` run twice yields identical `sha256sum`s for every committed PNG.
- `xmllint --noout Gui/Resources/Branding/*.svg` passes.
- No file outside `Gui/Resources/Branding/`, `tools/branding/` and `tools/license/components/` changed.
- The user has approved the mark, the lockup and both splashes (recorded in `## Decisions`).
- The PR targets `feature/f17-opennucleon-flag-day`, never `main`.

## Decisions

- 2026-11-10 — First concept round rejected (user): none of nucleus, orbital, monogram or node graph worked. Second round: four new clean-sheet designs drawn from socialist-realist art, retro-futurist/atompunk, existing and past DCC logos, eighties aesthetics and Bauhaus; interesting and unique but obeying design principles; a greyscale palette, optionally with one or two colours from the default theme (highlight orange, keyframe blue). Drafted by a Fable agent (user). The first concepts are removed from the branch and are not shown to the new drafter.
- 2026-11-10 — Round 2 feedback (user):
  - Favourites are quarks and wedge.
  - Wordmarks: likes the strata and quarks lettering, not wedge's.
  - Quarks: reads poorly on dark. Explore other arrangements of the three dots and other enclosing shapes instead of the right-facing triangle, e.g. the orange dot at the bottom with the two above as if merging into it, or a round enclosure.
  - Wedge: too busy, drop the square tile, poor at small sizes. Keep the Bauhaus/Kandinsky feel with simpler variations.
  - Also try Bauhaus/Kandinsky meets Feynman diagram.
  - Round 3 is variations on these directions, drafted by a Fable agent.
- 2026-11-10 — Round 3 feedback (user):
  - Quarks: keep all three dots the same size. Try orange at bottom-left with one dot directly above and one to its right, plus the mirror image. The user likes the triangle, so try these inside a triangle.
  - Wedge-split variations: the wedge going right through, a more extreme split, the wedge passing through the split.
  - Feynman: liked but too simplistic and unbalanced. Revisit as more Bauhaus, more exaggerated and stylised, less literally a Feynman diagram.
  - Round 4 goes to the Fable agent.
- 2026-11-11 — Round 4 feedback (user):
  - Bauhaus/Feynman: a few more stylised variations.
  - Quarks: a few more blue-sky "three quarks" ideas, at least one Bauhaus-inspired. The triangle and same-size-quarks constraints from round 3 are lifted for this round.
  - Round 5 goes to a Fable agent. Round 5 concepts at f53ff17f4 on milestone/m382-nucleon-logo-and-artwork: feynman-fork, -loop, -bolt, -exchange; quarks-bauhaus, -bound, -slice, -knot.
- 2026-11-11 — Round 5 feedback (user):
  - Interlocking rings (quarks-knot): cool, but the motif is common. Try variations, and check they are not too similar to an existing design.
  - Circle/square/triangle (quarks-bauhaus): worth pursuing, but as a baryon with two quark flavours, so only two shapes (two of one, one of the other). Try some kind of connection between them. The arrangement need not be L-shaped. Try variations.
  - Round 6 goes to a Fable agent; the user also asked for Bauhaus design references. Round 6 concepts at 2f2a63ddf: rings-heavy, -squares, -trefoil, -bars; baryon-string, -hub, -bridge, -pyramid, -loop. Reference images could not be downloaded (no network to Wikimedia from this host); build/branding/round6/refs/REFERENCES.md lists them with unverified URLs.
- 2026-11-12 — Round 6 feedback (user). The user downloaded the references to build/branding/round6/refs/, with alternates where the listed item was unavailable.
  - Trefoil (rings-trefoil): good. Try alternatives that make it less generic and more Bauhaus. Also try its inverse, three U shapes meeting in the middle.
  - Pyramid (baryon-pyramid): promising conceptually, weak visually. Keep working on it.
  - Refer to the references, and generate a few new ideas from them.
  - Round 7 goes to a Fable agent. Round 7 concepts at 627243479: trefoil-weights, -ruler, -square; utrefoil-fan, -link, -staple; pyramid-lens, -step, -key; ref-crescents, -bars, -planes.
- 2026-11-12 — Round 7 feedback (user):
  - trefoil-square and pyramid-key are promising; a couple more versions of each.
  - None of the reference-led ideas (ref-crescents, -bars, -planes) work. The user asked for Codex to study the references and draft a few Bauhaus-style designs inspired by a three-quark baryon/nucleon; Codex was at 98% of its weekly quota, so a fresh Opus agent that never sees earlier rounds does it instead (user).
  - From round 8 on, sheets show the mark only, no wordmark or lockup.
  - Round 8 variations go to a Fable agent; mark-only variants at f0948bb6e: trefoil-square-chamfer, -compass, -tilt, -bracket; pyramid-key-sunk, -stack, -diagonal, -offset. Opus fresh-eye marks at c3a896e85: nucleon-albers, -quadrants, -slabs, -balance, -lozenge.
- 2026-11-12 — Round 8 feedback (user):
  - Short list: pyramid-key-sunk, pyramid-key-stack.
  - nucleon-quadrants (Opus) is promising; variations of it.
  - A vertically mirrored pyramid-key-stack, and a few variations of pyramid-key-diagonal.
  - Trefoil: a few variations with one complete rectangular orange piece and oval/elliptical grey pieces interlocked with it.
  - Round 9: quadrants variations to an Opus agent; pyramid and trefoil work to a Fable agent. Quadrants variations at 2649bec28: equal, gap, pinwheel, inward, triangle, tilt, counter. Pyramid and trefoil variants at 3db200607: pyramid-key-stack-mirror (stack is symmetric top to bottom, so no flip), pyramid-key-diagonal-heavy, -tight, -deep, -shear; trefoil-rect-chain, -knot, -round, -square.
- 2026-11-12 — Round 9 quadrants feedback (user): pinwheel and inward have potential but aren't quite right; try variations. Suggestions: pinwheel with the orange piece as a circle centred on the intersection point; inward likewise, with the orange as a circle in the middle, maybe keyed into the grey pieces. Round 10 quadrants work goes to an Opus agent. Variants at 1eefe8d58: nucleon-pinwheel-orb, -key, -hub, -nucleus, -kiss; nucleon-inward-orb, -key, -balance, -socket.
- 2026-11-12 — Round 10 feedback (user):
  - Short list now: pyramid-key-sunk, pyramid-key-stack, nucleon-pinwheel-key, nucleon-pinwheel-nucleus, nucleon-inward-key, nucleon-inward-socket.
  - Back to the original trefoil (rings-trefoil, round 6): go maximum Bauhaus, simplify and exaggerate the basic visual idea; it may stray far from the trefoil-knot look. A few of those. Round 11 goes to an Opus agent. Marks at cb462ba8f: trefoil-bauhaus-clamps, -jhooks, -grip, -frame.
- 2026-11-17 — Round 12 request (user): add a blue electron to each of the six short-listed marks, like the electron of a helium atom. Ring treatments to try: flat, in depth (passing behind and in front of the mark), constant thickness, and with a bulge. Also try other electron representations, such as a small circle. Drafted by a Fable agent in `Gui/Resources/Branding/concepts/electron-*.svg`; sheets under `build/branding/round12/`. Dark background only for this round; no light renders (user).
- 2026-11-17 — Short list (user): rings-trefoil (round 6, the trefoil knot) is added to the short list and to round 12.
- 2026-11-17 — Round 12 delivered at 1f389c342: eight treatments (ring-flat, ring-flat-bulge, ring-depth, ring-depth-bulge, dot, dot-orbit, crescent, pair) on the seven short-listed marks, 56 dark-only sheets. Awaiting feedback.
- 2026-11-17 — Round 12 feedback (user):
  - electron-ring-depth-bulge-rings-trefoil is interesting, but the ring's alignment with the knot isn't quite right. Try variations of it.
  - For the six non-trefoil marks, try a blue ring or outline around the orange circle that passes behind the grey pieces. On the pyramid marks it shows only on the orange circle's side.
  - Round 13 goes to a Fable agent. Dark-only sheets under `build/branding/round13/`. Delivered at e5aef65be: trefoil depth-bulge low, holes, tight, tilt, orange-up, wide, threaded; electron-halo outline, ring, bulge, tilt on the six other marks. The round 12 orbit was already on the knot's three-fold centre; `low` uses the bounding-box centre instead.
- 2026-11-17 — Round 13 feedback (user):
  - Halo ring (bold) and halo outline: try each with its radius centred in the grey pieces' band, once passing behind the grey and once in front of it.
  - Grey squares: try rounding only each piece's outside corner, as if clipped by a circle of that radius.
  - Trefoil orange-up (fifth trefoil sheet sent) has promise: try it with a fatter ring at the front that tapers to nothing at the back.
  - Round 14 goes to a Fable agent. Dark-only sheets under `build/branding/round14/`. Delivered at 0e4c22e86: electron-halo-{ring,outline}-mid-{behind,front}, the same with -round (grey clipped by a radius-230 circle on the nucleus), electron-halo-round-ring, and electron-ring-taper-rings-trefoil-orange-up-{even,bold,slim-sides,full-sides}.
- 2026-11-17 — Round 14 feedback (user): set the electron work aside and go back to the plain grey and orange trefoil knot (rings-trefoil). Round 15: an Opus agent drafts a few more Bauhaus-style trefoil knot designs (marks in `concepts/trefoil-b15-*.svg`, dark-only sheets under `build/branding/round15/`). A second agent searches for similar logos used by existing products and companies. The user also asked for Bauhaus-style ideas based on the valknut and the Snoldelev Stone's three interlocked horns, drafted by a separate Opus agent (`concepts/valknut-b15-*.svg`).
- 2026-11-17 — Round 15 delivered. Trefoils at 78486cd68: trefoil-b15-compass, -stencil, -triangle, -square, -weight, -disc. Valknut and Snoldelev marks: valknut-b15-borromean, -unicursal, -solids, -asym; snoldelev-b15-taper, -rim. The similarity search (`build/branding/round15/similar-logos.md`) could search but not fetch pages: Treyarch's trinity knot is the closest match, and no VFX or 3D software logo uses a knot. The Borromean valknut is listed by the ADL as a symbol in white-supremacist use; the unicursal and asym marks carry some of that.
- 2026-11-17 — Round 16 request (user): an Opus agent draws (1) a triquetra like the one on the Funbo runestone and (2) a triquetra interlaced with a circle, in the house palette with the circle blue; then a couple of versions of each as if designed at the Bauhaus in the 1930s. Marks in `concepts/triquetra-b16-*.svg`, dark-only sheets under `build/branding/round16/`. Delivered: triquetra-b16-funbo, -funbo-alt, -circle, -funbo-bauhaus-circles, -funbo-bauhaus-negative, -circle-bauhaus-negative, -circle-bauhaus-poster.
- 2026-11-17 — Round 16 follow-up (user): the user supplied a reference drawing of the Funbo triquetra (`build/branding/round17/refs/funbo-triquetra.png`). It is a rotational pinwheel rather than a mirror-symmetric vesica triquetra: three broad, swept, sail-like blades with hooked, curving points and a band whose width varies, around small elliptical eyes. Round 17: an Opus agent redraws the Funbo designs from this reference — the plain version, the version with the blue ring, and 1930s Bauhaus versions of each. Delivered: triquetra-b17-funbo, -funbo-alt, -funbo-circle, -funbo-bauhaus-arcs, -funbo-bauhaus-crescents, -funbo-circle-bauhaus-arcs, -funbo-circle-bauhaus-poster.
- 2026-11-17 — Round 15/16/17 feedback (user), round 18 request:
  - valknut-b15-unicursal: a couple of variations rotated clockwise a little so the two right-hand points face down; draw on the Bauhaus references; optionally bring back some of the Feynman-diagram feel. A couple more Bauhaus-style ones too.
  - snoldelev-b15-taper: a couple of variations rotated right with a flat side down that read better at small sizes, plus a couple more Bauhaus-style ones.
  - Each sheet carries an inset of the Bauhaus references that inspired the design.
  - Two Opus agents, one per motif. Marks in `concepts/valknut-b18-*.svg` and `concepts/snoldelev-b18-*.svg`; sheets under `build/branding/round18-valknut/` and `build/branding/round18-snoldelev/`. Delivered: valknut-b18-tilt15, -tilt20-heavy, -tilt12-light, -gluon, -proton, -kandinsky, -moholy; snoldelev-b18-upright, -compact, -tucked, -crescent, -planes, -bars. A level base for the valknut would need a 60° turn, which lands back on the grid, so the tilts are 12–20°.
- 2026-12-24 — Round 18 feedback (user), round 19 request:
  - The user edited valknut-b18-tilt15 by hand (turned so the triangles point down, a blue bar woven through; two screenshots in `.local/Nucleon Logo Design`) and likes both, and likes snoldelev-b15-taper. The hand-edited SVGs are rough, so both need clean redraws: true triangles, true arcs, few nodes.
  - Horns: variations on snoldelev-b15-taper with a blue accent (a line or anything else), standing on a flat side so the mark feels stable. Fit the horns cleanly in the imaginary triangle that bounds them, or break it on purpose; b15-taper met those invisible lines at random. Also explore the arrangement where the horns swing round the outside as three crescents ("circle").
  - Round 19 is drawn by a generator, `tools/branding/logo/gen.py`, that builds every outline from exact lines and circular arcs. Marks in `concepts/*-b19-*.svg`: valknut-b19-bar-left, -bar-right, -plain; snoldelev-b19-tri and its blue variations; snoldelev-b19-circle and its blue variations.
  - Shortlist (user): snoldelev-b19-circle, -circle-dot, -tri, valknut-b19-bar-right and valknut-b19-plain, each shown as an icon sheet and as a brand package with "nucleon" in a Bauhaus lowercase after Herbert Bayer's Universal alphabet (`tools/branding/logo/brand.py`).
- 2026-12-26 — Horn refinement (user), in order:
  - snoldelev-b19-tri does not sit quite straight and does not obey the triangle, the small tails least of all. Cause: its triangle was about 4° off the one the horns' outer circles are tangent to.
  - Nothing should be cut by the triangle; it should bound the shapes and the curves should touch it, implied rather than explicit (snoldelev-b19-kiss).
  - Keep the flats of the fat ends on the triangle's edge, with the outer curve tangent to the next side (snoldelev-b19-kiss-flush).
  - Put the outermost corner of each fat end on a point of the triangle (snoldelev-b19-kiss-apex). A single arc cannot do this without closing the centre, so the outer edge runs straight along the side from the point and then joins the curve at a tangent.
  - Also tried and not picked: the outer curve swelling past the triangle (snoldelev-b19-kiss-swell) and a concave trumpet-bell flare (snoldelev-b19-kiss-bell).
- 2026-12-26 — Pick and approval (user): the mark is snoldelev-b19-kiss-apex, grey and orange only, no blue.
  - Wordmark (user): the text takes the logo's grey, never white or black. The e was redrawn as one outline after the Universal reference (the old one had an overhang where the bar met the ring). n and u are a plain arch and a plain bowl on the same radius as c, e and o. An n with a stem was tried twice, flush and notched, and rejected; the user approved the round n with no stem.
  - The user approved the mark and the lockup (M382.P2.T1). Masters at dc26b00fb8 on `milestone/m382-nucleon-logo-and-artwork`: `nucleon-mark.svg`, `nucleon-lockup.svg` and `nucleon-mark-small.svg`.
  - `nucleon-mark-small.svg` drops the tails and widens the gaps; the full mark turns to mush at 16 px. It is proposed for 32 px and below. It was shown on the icon sheet and drew no objection, but it was not approved by name.
  - Palette: grey `#999999`, orange `#f28a00`, ground `#1e1e1e`. On light grounds the brand board darkens the grey to `#5a5a5a`; the masters carry only the dark-ground grey, so a light-ground variant is still to be decided in Phase 382.3.
  - The splash on the brand board is a mock, not the Phase 382.3 splash, and is not approved.
- 2026-12-26 — Preserved (user request), 235ae0b39e on `milestone/m382-nucleon-logo-and-artwork`:
  - Every round 19 concept mark and lockup, and the generator under `tools/branding/logo/`: `gen.py` (marks), `word.py` (wordmark), `brand.py` (lockups, the three masters, icon sheets and brand boards), `sheet.py` (review sheets), `overlay.py` (a mark with its implied triangle drawn in), `clean.py` (the geometry library), and `refs/` (the user's two hand-edited valknut screenshots).
  - Running `gen.py` then `brand.py` from that folder rewrites every round 19 mark and the three masters byte for byte. Boards and sheets go to `build/branding/logo/` and are not tracked.
  - The scratch copies under the main checkout's `build/branding/round19/` are superseded.
- 2026-12-26 — Takeover: `natron-art-design` took the milestone over from `bosley-nucleon-art-design` (user, `--claim`). The branch was rebased onto `feature/f17-opennucleon-flag-day` (no PR was open).
- 2026-12-26 — Concepts (user): only round 19 ships. The 343 concept SVGs from rounds 2 to 18 are removed from the tree at f5ffc7d27d on `milestone/m382-nucleon-logo-and-artwork`; the tag `archive/m382-concepts` (e58f5a094c) keeps every round reachable after the squash merge. The 50 round 19 files and `tools/branding/logo/` stay.
- 2026-12-26 — App icon form (user): undecided; the user asked to see the options rendered (dark rounded tile, bare mark on transparent, bare mark in a darker compromise grey). M382.P3.T2 runs first, so M382.P3.T1 waits on the pick.
- 2026-12-26 — App icon options shown (user): after seeing the tile, bare `#999999` and bare `#777777` sheets, the user leans to the darker grey ("decent"), asked to see the brand board in the darker grey before signing off, and thinks the orange may need darkening too so it stays in balance. Brand boards in `#777777` with orange `#f28a00`, `#d87b00` and `#bd6c00` are rendered under `build/branding/palette-options/` (untracked). A palette change would apply to the masters, the wordmark and the splashes, all written by `brand.py`.
- 2026-12-26 — M382.P3.T2 built at a6fad2e5f0 on `milestone/m382-nucleon-logo-and-artwork`, in the approved `#999999`/`#f28a00` palette; `render.py --set` reproduces the six PNGs byte for byte. Both 1x splashes were sent; approval is pending, so the box stays unchecked. `brand.py` now writes `splash.svg` and `splash-loading.svg`. Ground: vertical gradient `#242424` to `#1a1a1a`, plus a radial `#f28a00` glow on the mark at 10% opacity falling to 0. Text bands (x, y, w, h in px at 1x; baseline about y+h−6): startup status (120, 304, 576, 24), startup version (120, 412, 576, 24), loading "Loading <project>" (184, 184, 560, 24), loading status (184, 236, 560, 24). The code draws in the app font at about 15 px; the loading line prints the full project path, so a very long path runs off the right edge.
- 2026-12-27 — Palette and app icon (user): after seeing brand boards in `#777777` with orange `#f28a00`, `#d87b00` and `#bd6c00`, the user keeps the original palette (`#999999`, `#f28a00`, ground `#1e1e1e`) and picks the dark rounded tile for the app icon. The tile settles the light-ground question for icons: the masters keep only the dark-ground grey, and `#5a5a5a` stays a brand-board convention for a bare lockup on light grounds. M382.P3.T1 adds tile SVG masters for the icon (full and small-size) beside `nucleon-project.svg`, so `render.py --set` renders from committed SVGs.
- 2026-12-27 — Splashes (user): both splashes approved on condition that the radial orange glow is dropped; the ground is the plain vertical gradient `#242424` to `#1a1a1a`. The text bands recorded above stand.
- 2026-12-27 — M382.P3.T1 built at a1381cb67f on `milestone/m382-nucleon-logo-and-artwork`. Beyond the task's file list, `brand.py` writes four more masters: `nucleon-icon.svg` and `nucleon-icon-small.svg` (the tile), and `nucleon-project-small.svg`. Sizes 16 to 32 px render from the small SVGs. Full tile: `#1e1e1e`, radius 112 in a 512 box, mark 70% of the box. Small tile: radius 96, mark from y 64 to 448 so its edges land on whole pixels at 16, 24 and 32 px. Project icon: a portrait `#1e1e1e` page (x 72–440, y 24–488, radius 48) with a `#999999` folded corner 128 deep and the mark below the fold; the small page is x 64–448, full height. The tile and page are low in contrast on dark panels, which comes with the tile the user picked; no border was added.
- 2026-12-27 — M382.P3.T3 at 50884c3a81: the wordmark is drawn from lines and arcs in `word.py` with no font file, so `tools/license/components/` is unchanged.
- 2026-12-27 — Review round 1 on PR #856, by a Claude Opus reviewer (Codex had quota, but its sandbox is unusable on this host and the script refuses to run unsandboxed). 9 findings, 0 high, 2 medium, 7 low, all in the generator scripts. 8 fixed at 9fc55738dc on `milestone/m382-nucleon-logo-and-artwork`: `brand.py` writes every tracked SVG before any board and no longer needs DejaVu, `overlay.py` no longer rewrites tracked concepts, and dead code is gone. A full regeneration leaves the approved art byte-identical. 1 deferred: `bbox()` reads bounds from a raster, so byte-for-byte SVG output depends on the cairo build; fixing it would change the approved masters, so it is the follow-up row M1123 - Analytic Logo Mark Bounds, and the README states the dependency.
- 2026-12-27 — Shipped: PR #856 squash-merged into `feature/f17-opennucleon-flag-day` at 700744a486 after its CI run passed on 9fc55738dc (format, lint, code rules, debug and release builds, tests). The milestone branch's history, including every concept round, stays reachable through the tag `archive/m382-concepts` for rounds 2 to 18 and the squash for the rest.
