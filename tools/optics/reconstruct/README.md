# Lens reconstruction

`reconstruct.py` builds a plausible prescription for a lens whose real prescription is not
published. It starts from a patent seed or from a composition of patent seeds, then optimises it
against the published specs: focal length, squeeze, T-stop, back focus, length and front diameter.
It writes a `.zmx` in the same format as `tools/optics/patent-lenses/`, which Natron loads.

`trace.py` is a numpy paraxial and real-ray tracer. Its intersections, refraction, glass matching
and dispersion are the same as `Engine/Optics`, so what the optimiser sees is what Natron renders.
`tools/optics/trace_lens.cpp` loads a `.zmx` through the engine itself and prints the paraxial facts
(and, optionally, traced rays) as JSON. `--check` and the tests compare the two.

## Running

```
python3 tools/optics/reconstruct/reconstruct.py <spec.json> [--out <file.zmx>] [--check] [--quiet] [--verbose]
```

Without `--out`, the result goes to `tools/optics/patent-lenses/<vendor>/<name>.zmx`. The tool
prints the traced focal lengths, squeeze, F#, BFD, the X/Y focus split, RMS spot sizes, length and
front clear diameter. `--check` loads the written file with `trace_lens` and fails (exit 1) if
either focal length, the squeeze or the f-number differs from the Python figures by more than 0.5%,
or if the lens fails a plausibility criterion (see [Plausibility checks](#plausibility-checks)).

With `--out`, the best lens so far is written to that path about every two minutes, and again when
the tool gets SIGTERM (as `timeout` sends), which then exits with 143. A partial file is a valid
lens, with glass snapped and rims sized, but its `NAME` starts with `PARTIAL` and its notes with
`PARTIAL:`, followed by the evaluations done, the phase, the stage and the cost. To go on from
one, use it as the `start` of an `optimise` spec (see [Restarting](#restarting)). Every write replaces the file in one step, so a kill
never leaves half a file. Without `--out` nothing partial is written, as the default path is a
shipped lens. Saving does not change the final result.

The output is deterministic. Geometry is written to 5 significant figures, nd to 6 and Vd to 4.
Rerunning a spec reproduces its file.

Needs numpy and scipy. The tests also need pytest:

```
python3 -m pytest -q tools/optics/reconstruct/tests
```

### Building trace_lens

`trace.py` builds `build/trace_lens/trace_lens` automatically when it is missing or older than its
sources. Set `NATRON_TRACE_LENS` to use a different binary. To build it by hand, run this from the
repository root (it needs no Qt or Natron libraries):

```
g++ -std=c++20 -O1 -I. tools/optics/trace_lens.cpp Engine/Optics/ZemaxParser.cpp \
    Engine/Optics/DatParser.cpp Engine/Optics/Prescription.cpp Engine/Optics/BuiltinLenses.cpp \
    Engine/Optics/Paraxial.cpp Engine/Optics/Glass.cpp Engine/Optics/Trace.cpp \
    Engine/Optics/Coating.cpp Engine/Optics/PupilTerms.cpp -o build/trace_lens/trace_lens
```

## Writing a spec

A spec is JSON. Lens paths are relative to the current directory or to the repository root;
`archive:<id>` names a lens in the bundled `lenses.zmx.gz`. Surface numbers are the `.zmx`'s
surface numbers, counted from 1 and excluding the object surface, in the system being optimised.
For compose mode, that is the attachment followed by the prime.

```json
{
  "vendor": "Example",
  "name": "example-50mm-t2.8",
  "mode": "compose",
  "targets": {
    "efl": 50, "squeeze": 2.0, "tstop": 3.1, "tfRatio": 1.1,
    "bfdMin": 30, "flange": 0, "length": 210, "frontDiameter": 100,
    "gate": [21.95, 18.6], "closeFocus": 5000, "offAxisPupil": 0.7
  },
  "compose": {"attachment": "<attachment.zmx>", "prime": "<prime.zmx>", "gap": 3, "free": []},
  "seedCharacter": "<why this seed: its aberration character, see Choosing a seed>",
  "variables": {"curv": [], "curvx": [], "thick": [], "glass": [], "conic": [], "asphere": {}},
  "glass": {"3": "N-SK16", "5": {"nd": 1.6126, "vd": 58.3, "label": "TK8"}},
  "holdSag": {"surface": 4, "rMax": 8, "tol": 0.005},
  "distortion": {"target": -1.5, "field": 1.0, "weight": 1},
  "weights": {},
  "bounds": {"minRadius": 12.5, "maxThickness": 50, "nd": [1.45, 2.0], "vd": [18, 95], "conic": [-10, 10], "asphereDeparture": 1.0},
  "glassVendor": "Schott",
  "maxEvaluations": 200,
  "sources": ["<spec sheet URL>", "<URL or number of each starting design>"],
  "meta": {
    "product": "...", "basis": "US x,xxx,xxx", "blades": 9, "imageCircle": 31.1, "frame": "21.95x18.6",
    "character": "Plausible design matching published specs; not the manufacturer's prescription. ...",
    "notes": "..."
  }
}
```

Every key is checked when the spec loads: a key the format does not have, at any level, stops
the tool with a message naming it (for example `unknown spec key 'targets.bfdMax'`). The other
top-level keys are `seed`, `start` and `topology` (optimise mode), `check` (see
[Plausibility checks](#plausibility-checks)), `calibration` (`reference` and `seed`, read by the
calibration test) and `wavelengths` (nm, default F, d and C).

### Targets

- `efl`: focal length in the y (vertical, unsqueezed) meridian, in mm.
- `squeeze`: fY / fX. Leave it out for spherical lenses.
- `tstop` with `tfRatio`, or `fnum`: the stop is sized so the paraxial F# in y is
  `tstop / tfRatio`. Typical T/F ratios are 1.05 to 1.15.
- `bfdMin`: the shortest allowed back focal distance, measured from the **last lens vertex** to
  the image. It is not the flange focal distance. Rear elements of PL cine primes sit well inside
  the 52 mm flange: the Master Prime 50 in `patent-lenses` has about 36 mm. Set it from the patent
  or from a comparable lens.
- `flange`: subtracted from the length, so that `length` can be a body length measured from the
  mount (track + BFD − flange). Leave it at 0 to use the full front-vertex-to-image length.
- `length`, `frontDiameter`: the target length and front *clear* diameter in mm. They are
  constraints, matched within 10% and 7% (see below). The front diameter is that of the traced beam plus 2% rim, not of the barrel.
- `gate`: the image width and height in mm used for the field (default Super 35, 24.89 × 18.66).
  For an anamorphic lens, give the gate the lens covers, for example 21.95 × 18.6.
- `closeFocus`: the distance in mm at which the X/Y focus split is reported (default 5000).
- `offAxisPupil`: the fraction of the pupil diameter that off-axis bundles fill. This is the
  vignetting the rims are sized for (default 0.7).

The merit also keeps every element at least 1 mm thick at the centre and 0.8 mm at the edge, and
every air gap at least 0.1 mm. It rejects surfaces that are too steep for their rim. It penalises
the polychromatic RMS spot at 0, 0.7 and 1.0 of the gate along y and along x, and the gap between
the tangential and sagittal foci (astigmatism) of a narrow bundle at 0.5, 0.7, 0.85 and 1.0 of the
gate in each meridian. A spot alone lets a lens trade astigmatism for a small average blur; the
calibration rebuilds without this term had 5 to 20 times the real lenses' T-S.

The same narrow bundles, traced also at 0 and 0.25 of the gate, give the tangential and sagittal
focus-against-field curves that `--check` judges for `curvatureSlack`. Per meridian and per curve,
the merit penalises how far the curve turns back past that slack (the spec's `check` override, if
any): the largest step against the curve's sense, in whichever sense makes it smaller, less the
slack. It is zero for a curve `--check` passes, and like `bfdMin` and the bands, its weight grows
when a solve ends with it non-zero. Without it, rebuilds that failed on curvature could not be
cured by more evaluations.

The spot is taken as `--check` takes it: over the whole pupil on a square grid, less the rays that
the written rims (traced heights plus 2%) cut. The rims are sized for `offAxisPupil`, but a wider
ray that happens to clear every rim still reaches the image. A spot over the `offAxisPupil` bundle
alone let the optimiser leave those rays badly aberrated, and the calibration rebuilds then failed
`--check` on spots that the merit put at half the measured size. A ray's weight ramps up over its
first 0.05 mm inside the tightest rim, so a ray crossing a rim does not make the merit jump.

A ray that does not get through costs its distance from getting through: how far it passes beyond
the edge of the surface it misses, or how far behind that surface it starts (a negative edge
thickness at its height), or how far past the critical angle it is. That cost shrinks smoothly as
the ray comes back, so the optimiser can follow it. A flat cost per lost ray left it nothing to
follow, and a whole lost bundle stalled it.

#### Coverage

The merit asks for an image out to the edge of the image circle the lens ships with, along x, along y
and between, and out to the corner of the frame. A lens table is baked over that whole circle, and a
gate field tangent does not show whether it can be: under barrel distortion the ray at the gate's
paraxial tangent lands short of the gate's edge. An image position bakes when a ray through the centre
of the stop lands on it, so with the lens focused at 5 m the merit solves for that ray at each of
these positions, 1% further out for safety. Where there is none, it solves for it at fractions of the
way out and charges the shortfall in mm of image (`coverage` weight × shortfall / 0.1 mm).

Under strong barrel distortion the last step between fractions can fail although the lens covers. The
image position hardly moves with the field angle there: on one 40 mm 2x lens the last 5% of the image
takes the ray from 53 to 67 degrees. So from the last fraction that images, the search goes on in steps
of the field tangent, halving a step that fails, and reads off the image position each reaches. A target
still counts as covered only when a ray solved for at the target itself gets through and lands on it.
The search gives up early when the rate of its last step puts the target past 76 degrees.

Past the end of the image, each further fraction counts by how far its extrapolated ray is from
getting through, so the shortfall falls as the lens opens up and is zero only when it covers. It can
be far less than the distance itself, which is what `--check` prints when a lens fails. Like
`bfdMin` and the bands, its weight grows when a solve ends with a shortfall.

The rims are sized for a bundle around the ray that lands in the frame corner as well as for the
gate's own bundles, so that they do not leave the corner dark. That bundle is only as wide as
`--check` needs. Light goes with a bundle's area, so its pupil fraction is the square root of the
`cornerLight` criterion with a 12.5% margin: 0.15 for the default 0.02. A bundle as wide as the
gate's (`offAxisPupil`) grew the rims until the elements' edges turned negative. On a full-frame
Cooke-style 40mm that alone put 2e7 of edge cost on a lens whose other terms came to about 20, and
the optimiser gave up its spots to remove it.

The term adds about 20% to an evaluation of a lens that covers, and makes one that does not take five
to ten times as long.

The image circle a lens ships with is the spec's `meta.imageCircle` if that is no larger than its
frame's diagonal (`meta.frame`, else `gate`; 0.5% is allowed for rounding). A larger one is replaced
by the diagonal, rounded up to 0.1 mm, and the notes record both. A published circle often belongs to
a larger format than the frame the spec is fitted to, and every other term and check looks at the
lens over that frame only, so the larger figure would promise an image nothing has checked. Without a
stated circle, the diagonal is used for the merit and the check, and none is written.

#### Aiming

Every bundle is aimed with real rays so that its chief ray crosses the centre of the stop. When the
paraxial guess misses the stop, as it does at the edge of a wide anamorphic field, the aim walks out
from a small field.

`weights` scale the terms: `efl`, `squeeze`, `fnum`, `focus`, `bfd`, `length`, `front`, `spot`,
`astig`, `edge`, `rays`, `glass`, `sag` (default 10), `distortion` (default 1), `curvature`
(default 10) and `coverage` (default 10).

#### Distortion

`"distortion": {"target": <percent>, "field": <fraction>, "weight": <w>}` adds a residual on the
chief ray's distortion at `field` (default 1.0) of the gate's half height and, for an anamorphic,
half width: the real image height on that meridian's paraxial image plane over
efl × tan(field angle), less one, in percent (negative is barrel). `target` is one number or, per
meridian, `{"y": .., "x": ..}`; a meridian left out has no residual. A 0.1% miss costs as much as
`weight` (default the `distortion` weight, 1). `--check` prints the traced distortion and fails only
when the spec sets `"check": {"distortion": <percent>}`, the largest allowed miss of the target.

#### Holding a surface's inner zone

`"holdSag": {"surface": <n>, "rMax": <mm>, "tol": <mm>}`, or a list of them, keeps surface `n`'s
sag within `tol` of the working system's before any solve (the seed as scaled, with its topology and
glass applied), at eight radii out to `rMax` along y and along x. Inside `tol` it costs nothing; past
it, each sample costs `sag` weight × (departure − tol) / (0.1 × tol), times the entry's optional
`weight`. A refit can then keep a surface's inner zone and change only its outer zone, for example
with asphere terms. It is a constraint like the bands below: a solve that ends with a hold missed by
over 1% of `tol` goes on with the `sag` weight grown. The tool prints each hold's largest departure.

#### Length, front diameter and back focus are constraints

`length` and `frontDiameter` cost nothing within 10% and 7% of their targets, and `bfdMin` nothing
above it. These bands sit inside `--check`'s tolerances. When a solve ends outside one, that term's
weight is multiplied by 10 and the solve continues from where it stopped, up to three times, each
time with half the evaluations. The image terms shape the design first, and the constraint is then
pushed only as hard as it has to be. A heavy weight from the start traded image quality for the
band: in the calibration, a length weight of 10 brought length in and made every spot five times
larger.

No weight grows past 100 times its spec value. The `efl`, `squeeze`, `fnum` and `focus` weights grow
with the most grown constraint: when they stayed behind, a solve could meet its coverage by
drifting from 35 mm to 53 mm. A stage is undone, and the solve ends with the lens the stage began
with, when it ends with

- a first-order target outside `--check`'s tolerance and further off than it began, or
- its worst spot over 1.5 times what it began with and any spot over its limit
  (`spotMax`, or `spotMaxEdge` at the edge).

#### The solve log

Each solve prints one line to stderr: its evaluations and their cap, the lenses it traced (the
derivatives take one per variable), the time, why it stopped, its cost, what each term contributes
to that under the stage's weights, and the constraints it ended outside. A solve stops when neither
the cost nor the variables change by more than 1e-7 of themselves. `--verbose` adds a line per
iteration, on stdout.

### Compose mode

`compose` puts an anamorphic attachment in front of a prime. The prime is scaled to `efl` and
frozen. One of the attachment's air gaps (`afocalGap`, a surface number; by default the longest) is
solved so the attachment is afocal. `gap` is the air between the attachment and the prime.

Before it scales the attachment, compose checks its field coverage: at scales from 0.5 to 8, how far
out into the gate every ray of the vignetted bundles gets through. Of the scales that pass the whole
gate, it picks the one whose traced front beam fills `frontDiameter`. If none passes the whole
gate, it says how much of the gate the best one covers and leaves the rest to the optimiser. If
filling the gate takes a beam larger than `frontDiameter`, it says so and uses the smallest scale
that covers it. `attachmentScale` skips the search.

A frozen prime sets the back focus and much of the length. `"free": [n, ...]`, numbered in the
prime's own `.zmx`, lets those prime surfaces' curvatures and the spacings after them vary, for
example the rear group or the last air gaps, so that `bfdMin` and `length` can be met.

If `variables` is empty, the optimiser varies the attachment's curvatures, its air gaps, its glass
thicknesses, the gap to the prime and the free prime surfaces.

`"maxEvaluations": 0` skips the optimiser and writes the lens as assembled, which shows what the
seeds and the chosen scale give before any optimising.

### Optimise mode

`optimise` takes one seed (`"seed": "<lens.zmx>"`) and scales it to `efl`.
`"topology": {"cylinders": [n, ...], "meridian": "x"}` turns the listed surfaces into cylinders
with power in that meridian. Only the surfaces and kinds listed in `variables` change:

- `curv`: the y curvature.
- `curvx`: the x curvature of a cylinder or biconic.
- `thick`: the spacing after a surface. The last surface's spacing is the solved back focus, so it
  cannot be a variable.
- `glass`: a glass element's medium. It is first optimised as a continuous (nd, Vd) pulled towards
  real glasses of `glassVendor`. Then it snaps to the nearest catalogue glass and the other
  variables are re-optimised.
- `conic`: the conic constant, within `bounds.conic` (default −10 to 10).
- `asphere`: even-asphere terms, as `{"<surface>": [4, 6, 8]}`, the orders 4 to 16 of the r^n
  coefficients to vary. Each is bounded so that its term alone departs at most
  `bounds.asphereDeparture` mm (default 1) at the surface's clear semi-diameter (a quarter of the
  focal length if the seed gives none).

A surface with a `conic` or `asphere` variable becomes `EVENASPH`, as a `STANDARD` surface traces as
a sphere whatever its conic; it must be `STANDARD` or `EVENASPH` to begin with. These variables work
in compose mode too, numbered in the working system.

### Restarting

`"start": "<lens.zmx>"` makes an `optimise` spec go on from an earlier output of the same spec, or
from a partial file. The lens is taken as it is: it is not scaled, and neither `topology` nor `glass`
is applied to it. There is no glass phase, even if `variables.glass` is given. It must have the
seed's surfaces, as the spec's surface numbers apply to it. `seed` stays required: `--check` compares
spots with it, and `holdSag` holds the start to its sag.

With `"maxEvaluations": 0` a restart only sizes the rims and the stop again.

### Per-surface glass

`"glass": {"<surface>": ...}` sets the medium after a surface before any solve, numbered in the
working system, in either mode. The surface must already be followed by glass.

- A catalogue name, from any vendor in the engine's catalogue: `"N-SK16"`. A name several vendors
  use resolves to `glassVendor`'s, or name the vendor: `"Ohara:S-BSL7"`. Listed under
  `variables.glass`, it is the starting point of that glass's optimisation.
- Explicit indices, `{"nd": 1.6126, "vd": 58.3, "label": "TK8"}`, for glass no catalogue has, such
  as a Soviet catalogue grade. The output records the surface, label, nd and Vd in its notes. These
  stay fixed: a surface given this way is left out of the glass phase and never snaps, even if it is
  listed under `variables.glass`. The engine matches them to `glassVendor`'s nearest glass for its
  dispersion, as for any glass given by index.

## Plausibility checks

`--check` measures the written lens with `calibrate.py` and lists every criterion it misses. A spec
overrides any default under `"check"`, for example `"check": {"length": 0.25, "astigmatism": 0.3}`.
It also prints the traced distortion (see [Distortion](#distortion)).

| Key | Default | Fails when |
| --- | --- | --- |
| `efl`, `squeeze`, `fnum` | 0.005, 0.01, 0.01 | fY, the squeeze or F# (y) is off its target by more than this fraction |
| `focusSplit` | 0.02 | the X/Y focus split at infinity exceeds this (mm) |
| `length`, `front` | 0.15, 0.1 | length less `flange`, or the front clear diameter, is off its target by more than this fraction |
| `coverage` | 0 | the merit's coverage shortfall for the image circle or the frame corner exceeds this (see [Coverage](#coverage)); the message gives the real distance (mm) the image ends short |
| `cornerLight` | 0.02 | the rims pass less than this share of the on-axis light at the frame corner |
| `spotRatio` | 2.5 | an RMS spot at field 0, 0.7 or 1.0 of the gate, either meridian, exceeds both this multiple of the seed's at the same efl and F#, and `spotRatioAbove` |
| `spotRatioAbove` | 0.045 | sets the RMS spot (mm) up to which `spotRatio` does not apply |
| `spotMax` | 0.06 | an RMS spot exceeds this (mm) at field 0 or 0.7, or at the edge when `spotMaxEdge` does not say otherwise |
| `spotMaxEdge` | 0.075 for an anamorphic, else `spotMax` | an RMS spot at field 1.0 exceeds this (mm) |
| `curvatureSlack` | 0.03 | the tangential or sagittal focus-against-field curve turns back by more than this (mm) |
| `astigmatism` | 0.25 | the tangential and sagittal foci part by more than this (mm) anywhere in the field |
| `edgeLight` | 0.5 | the bokeh at the gate edge passes less than this share of the on-axis light |
| `catsEyeOnset` | 0.2 | the bokeh loses 5% of its light before this field fraction |
| `rimDelta` | off | the on-axis bokeh rim index differs from the seed's by more than this, or sits on the other side of 1 |
| `distortion` | off | the traced distortion misses the spec's `distortion` target by more than this (percent), on a meridian it has a target for |

An anamorphic is a spec whose `targets.squeeze` is not 1. One that sets `spotMax` without
`spotMaxEdge` is held to that `spotMax` at the edge too.

A spec that sets `spotMax` or `spotMaxEdge` over 0.06 must say why in `"reason"`, or it does not
load:

```json
"check": {"spotMax": 0.08, "reason": "A fast vintage design used wide open: ..."}
```

Four fast vintage sphericals have a `spotMax` of 0.08 (Helios 40 85mm, K35 35mm and 55mm, Super
Speed Mk1 35mm), and the Panchro/i Classics a `spotMaxEdge` of 0.075.

`calibrate.py --coverage <lens.zmx>...` runs the two coverage checks on finished lenses, over the
image circle and frame their `#META` lines state, and exits with 1 if any fails. Every lens in
`tools/optics/patent-lenses/` passes except the Leica Summilux-C 18mm, whose asphere, kept as its
patent prints it, turns chief rays away near the image circle's edge.

The bokeh is that of a point at infinity with the lens focused at 5 m. Its rim index is the share
of its light past 0.8 of its radius over that of a uniform disc: above 1 is a bright rim
(undercorrected spherical aberration), below 1 a soft one. The seed for `spotRatio` and `rimDelta`
is `"check": {"seed": "<path>"}` if set, else the optimise seed or the compose prime, scaled to the
target efl and stopped to the target F#.

`rimDelta` is off because a seed from another family is no evidence of the target's rim. Set it
when the seed is a close relative of the lens being rebuilt, or when its rim is why it was chosen.

### Calibration

The defaults come from rebuilding two anamorphics with published prescriptions from their product
specs alone. The specs are in `specs/calibration/`, each naming its `reference` (the real
prescription) and its seed. Setting `"check": {"reference": "<path>"}` adds four comparisons with
the real lens: on-axis bokeh aspect (`refAspect`, 0.2 as a fraction), rim index (`refRim`, 0.2),
cat's-eye onset (`refOnset`, 0.2 of the field) and edge light (`refEdgeLight`, 0.15).

```
python3 tools/optics/reconstruct/calibrate.py <rebuilt.zmx> <real.zmx> --gate W H [--json out.json]
```

prints both lenses' measures and their differences. Each calibration spec takes 20 to 60 minutes
on the dev host, so they are run by hand:

```
python3 tools/optics/reconstruct/reconstruct.py tools/optics/reconstruct/specs/calibration/<spec>.json --out /tmp/<spec>.zmx --check
```

`tests/test_calibration.py` assembles the Cooke compose from its seeds without optimising (about
20 s) and checks what the full rebuilds rely on: the chosen scale covers the whole gate, the merit's
spots agree with `--check`'s, and the seed's on-axis bokeh matches the real lens's. Set
`NATRON_SKIP_CALIBRATION=1` to skip it.

With the merit above (astigmatism term, continuous lost-ray cost, spots as `--check` takes them,
length and front as constraints), three of the four calibration rebuilds come within the defaults:

| Rebuild | Seed | `--check` |
| --- | --- | --- |
| Cooke 40mm, optimise | Sirui 1.33x 24mm | passes; T-S under 0.03 mm, spots 0.023 to 0.045 mm |
| Master Anamorphic 50mm, optimise | Atlas Mercury 42mm | passes; T-S under 0.02 mm, spots 0.048 to 0.054 mm |
| Master Anamorphic 50mm, compose | Hypergonar + Biotar 50mm | passes; its largest spot is 0.0635 mm, at the x edge, where an anamorphic may have 0.075 |
| Cooke 40mm, compose | Hypergonar + Speed Panchro 50mm | fails: field spots 0.20 to 0.29 mm, T-S 0.43 mm |

The Cooke compose fails because its seeds cannot fill the package. The Hypergonar on the Speed
Panchro assembles to 122 mm against a 205 mm length, and the attachment scale that fills the 88 mm
front leaves the gap. The optimiser can only reach the length band by thickening glass and opening
spacings, which widens the beam through the rear group and wrecks the field. Without the length
target, it still ends with 0.10 to 0.14 mm field spots and 0.23 mm T-S, because the two-group
Hypergonar does not hold the Cooke's 62.8° horizontal field at that front diameter. A rebuild of
this lens needs an attachment seed with more groups, or the optimise mode, which passes.

The Master Anamorphic compose uses a Biotar 50mm as its prime. The Master Prime 50 alone is 200 mm
of track and back focus, so with the attachment in front it ran 280 mm against 183.

All four rebuilds miss some of the reference-only comparisons (rim, onset, edge light or aspect):
they match the specs, not the real lens's character. See Choosing a seed.

## Choosing a seed

The seed sets the layout and the starting aberration balance, and with them the bokeh character
before optimising: the Hypergonar on the Speed Panchro, as assembled, has the Speed Panchro's
bright rim (index 1.30, the Cooke's is 1.39) and the Cooke's bokeh aspect. The optimiser then
moves the rim as it corrects the field. In the calibration the rim index went from 0.74 to 1.72
(Sirui seed), 0.85 to 0.39 (Mercury), 1.12 to 1.70 (Biotar compose) and 1.30 to 0.58 (Speed
Panchro compose). Cat's-eye onset follows the rims the optimiser sizes, so it moves too.

So choose the seed for the target's layout and aberration character: a vintage-looking lens wants
a seed with undercorrected spherical aberration (bright-rimmed bokeh, rim index above 1), a modern,
clean one a corrected seed (soft rim). Write the reason in the spec's `seedCharacter`; it goes into
the output's notes. When the rim matters, set `rimDelta` so that `--check` fails a rebuild whose
rim has left the seed's.

Bokeh aspect does not tell seeds apart. The tool measures it with the image plane moved to focus,
so a front anamorphic's out-of-focus aspect at 5 m is dominated by its X/Y focus split there, which
an afocal front attachment of a given squeeze largely fixes: the four calibration rebuilds landed at
1.00 to 1.11 whatever their seed. It is reported, not used to choose a seed. None of them reached the real
Master Anamorphic's 0.79.

## What the output says

Every reconstruction is marked `#META confidence: reconstructed`, with `method: composed` or
`method: optimised`, the `basis` and the `source` links. Every key of the spec's `meta` goes to the
output, in the converter's order: those `tools/optics/patent-lenses/README.md` lists, and no others.
`product`, `basis` and `character` are required. `source`, `efl`, `fnum` and `squeeze` default to the
spec's `sources` and targets. `confidence` can only be `reconstructed` and `method` must match
`mode`. A value the converter would reject, such as a `frame` that is not `<width>x<height>` in mm,
stops the tool when the spec loads. Its `character:` text must start with:

> Plausible design matching published specs; not the manufacturer's prescription.

The `notes` record how the stop was derived, the traced first-order facts, the starting design, any
glass given by index, an image circle cut to the frame's diagonal, and the spec's own `notes`.

**The tool focuses by the image plane; Natron focuses front anamorphics by their front group.**
A front anamorphic set afocal at infinity has different object-space focal lengths in x and y, so
with the image plane moved alone, the two meridians come to focus at different image planes at a
close distance. The tool reports that X/Y split at infinity and at `closeFocus`; a split at close
focus is expected, not an error in the reconstruction. The notes do not record it, as Natron
focuses a front anamorphic by moving the air gap in its cylinder group until the x and y foci meet,
as the real lenses do. Where that gap cannot travel far enough, the lens focuses as near as it
allows and the node's status says so.

## Seeds

`seeds/` holds patent transcriptions that are not lenses in their own right, such as afocal
attachments. `hypergonar-us1962892-table1.zmx` is the cylindrical attachment of US 1,962,892,
Table I. It is afocal, with an angular magnification of 0.506 in x (a squeeze of 1.97), and is
written as BICONICX surfaces with a flat y section.
