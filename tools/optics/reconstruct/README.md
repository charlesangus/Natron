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
python3 tools/optics/reconstruct/reconstruct.py <spec.json> [--out <file.zmx>] [--check] [--quiet]
```

Without `--out`, the result goes to `tools/optics/patent-lenses/<vendor>/<name>.zmx`. The tool
prints the traced focal lengths, squeeze, F#, BFD, the X/Y focus split, RMS spot sizes, length and
front clear diameter. `--check` loads the written file with `trace_lens` and fails (exit 1) if
either focal length, the squeeze or the f-number differs from the Python figures by more than 0.5%,
or if the lens fails a plausibility criterion (see [Plausibility checks](#plausibility-checks)).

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
  "compose": {"attachment": "<attachment.zmx>", "prime": "<prime.zmx>", "gap": 3},
  "variables": {"curv": [], "curvx": [], "thick": [], "glass": []},
  "weights": {},
  "bounds": {"minRadius": 12.5, "maxThickness": 50, "nd": [1.45, 2.0], "vd": [18, 95]},
  "glassVendor": "Schott",
  "maxEvaluations": 200,
  "sources": ["<patent URL>", "<spec sheet URL>"],
  "meta": {
    "product": "...", "basis": "US x,xxx,xxx", "blades": 9,
    "character": "Plausible design matching published specs; not the manufacturer's prescription. ...",
    "notes": "..."
  }
}
```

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
- `length`, `frontDiameter`: the target length and front *clear* diameter in mm. Each is matched
  within ±10%. The front diameter is that of the traced beam plus 2% rim, not of the barrel.
- `gate`: the image width and height in mm used for the field (default Super 35, 24.89 × 18.66).
  For an anamorphic lens, give the gate the lens covers, for example 21.95 × 18.6.
- `closeFocus`: the distance in mm at which the X/Y focus split is reported (default 5000).
- `offAxisPupil`: the fraction of the pupil diameter that off-axis bundles fill. This is the
  vignetting the rims are sized for (default 0.7).

The merit also keeps every element at least 1 mm thick at the centre and 0.8 mm at the edge, and
every air gap at least 0.1 mm. It rejects surfaces that are too steep for their rim, and penalises
lost rays and the polychromatic RMS spot at 0, 0.7 and 1.0 of the gate along y and along x.
`weights` scale the terms: `efl`, `squeeze`, `fnum`, `focus`, `bfd`, `length`, `front`, `spot`,
`edge`, `rays` and `glass`.

### Compose mode

`compose` puts an anamorphic attachment in front of a prime. The prime is scaled to `efl` and
frozen. The attachment is scaled so its traced front beam fills `frontDiameter`, unless
`attachmentScale` is given. One of its air gaps (`afocalGap`, a surface number; by default the
longest) is solved so the attachment is afocal. `gap` is the air between the attachment and the
prime. If `variables` is empty, the optimiser varies the attachment's curvatures, its air gaps and
the gap to the prime.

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

## Plausibility checks

`--check` measures the written lens with `calibrate.py` and lists every criterion it misses. A spec
overrides any default under `"check"`, for example `"check": {"length": 0.25, "spotMax": 0.08}`.

| Key | Default | Fails when |
| --- | --- | --- |
| `efl`, `squeeze`, `fnum` | 0.005, 0.01, 0.01 | fY, the squeeze or F# (y) is off its target by more than this fraction |
| `focusSplit` | 0.02 | the X/Y focus split at infinity exceeds this (mm) |
| `length`, `front` | 0.15, 0.1 | length less `flange`, or the front clear diameter, is off its target by more than this fraction |
| `spotRatio` | 2.5 | an RMS spot at field 0, 0.7 or 1.0 of the gate, either meridian, exceeds this multiple of the seed's at the same efl and F# |
| `spotMax` | 0.06 | an RMS spot exceeds this (mm) |
| `curvatureSlack` | 0.03 | the tangential or sagittal focus-against-field curve turns back by more than this (mm) |
| `astigmatism` | 0.25 | the tangential and sagittal foci part by more than this (mm) anywhere in the field |
| `edgeLight` | 0.5 | the bokeh at the gate edge passes less than this share of the on-axis light |
| `catsEyeOnset` | 0.2 | the bokeh loses 5% of its light before this field fraction |
| `rimDelta` | off | the on-axis bokeh rim index differs from the seed's by more than this, or sits on the other side of 1 |

The bokeh is that of a point at infinity with the lens focused at 5 m. Its rim index is the share
of its light past 0.8 of its radius over that of a uniform disc: above 1 is a bright rim
(undercorrected spherical aberration), below 1 a soft one. The seed for `spotRatio` and `rimDelta`
is `"check": {"seed": "<path>"}` if set, else the optimise seed or the compose prime, scaled to the
target efl and stopped to the target F#.

`rimDelta` is off because a seed from another family sets the rim, and its rim is not evidence of
the target's. Set it when the seed is a close relative of the lens being rebuilt.

### Calibration

The defaults come from rebuilding two anamorphics with published prescriptions from their product
specs alone. The specs are in `specs/calibration/`, each naming its `reference` (the real
prescription) and its seed. Setting `"check": {"reference": "<path>"}` adds four comparisons with
the real lens: on-axis bokeh aspect (`refAspect`, 0.2 as a fraction), rim index (`refRim`, 0.2),
cat's-eye onset (`refOnset`, 0.2 of the field) and edge light (`refEdgeLight`, 0.15).

```
python3 tools/optics/reconstruct/calibrate.py <rebuilt.zmx> <real.zmx> --gate W H [--json out.json]
```

prints both lenses' measures and their differences. `tests/test_calibration.py` rebuilds the Cooke
case (about 35 s). Set `NATRON_SKIP_CALIBRATION=1` to skip it.

The calibration found that a blind rebuild can match the paraxial targets and the on-axis bokeh
shape, but not the field. Its astigmatism runs 5 to 20 times the real lens's. Its cat's-eye
onset is set by the seed's rims, not the target's.

## What the output says

Every reconstruction is marked `#META confidence: reconstructed`, with `method: composed` or
`method: optimised`, the `basis` and the `source` URLs. Its `character:` text must start with:

> Plausible design matching published specs; not the manufacturer's prescription.

The `notes` record how the stop was derived and the traced first-order facts.

**Front anamorphics focus by image-plane shift only.** Natron focuses a lens by moving the image
plane. It does not move a focus group inside the attachment. A front anamorphic set afocal at
infinity has different object-space focal lengths in x and y, so at a close distance the two
meridians come to focus at different image planes. The tool reports that X/Y split at infinity and
at `closeFocus`. A split at close focus is expected for front anamorphics, not an error in the
reconstruction. The real lenses correct it with a focus mechanism that this model does not have.

## Seeds

`seeds/` holds patent transcriptions that are not lenses in their own right, such as afocal
attachments. `hypergonar-us1962892-table1.zmx` is the cylindrical attachment of US 1,962,892,
Table I. It is afocal, with an angular magnification of 0.506 in x (a squeeze of 1.97), and is
written as BICONICX surfaces with a flat y section.
