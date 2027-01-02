# Patent lenses

Prescriptions transcribed from patent examples, as `.zmx` files under `tools/optics/patent-lenses/<vendor>/<name>.zmx`. `convert_lenses.py` adds them to `Gui/Resources/Optics/lenses.zmx.gz` after the OpticsDatabase lenses, with the id `<vendor>/<name>` (the file stem), sorted by id. An id already used by an OpticsDatabase lens is an error, and so is a patent lens that fails to parse or has no paraxial focus. The candidate research is in `CANDIDATES.md`. The tables in `Gui/Resources/Optics/README.md` are generated from these files: run `python3 tools/optics/patent_lens_table.py` after changing one.

## Header

Metadata goes in `#META <key>: <value>` lines at the top of the file, one key per line. The converter writes them into the archive after the `#LENSID` line in the order below, whatever order the file has them in, and the rest of the file is cut down to the lines the `.zmx` parser reads, as for OpticsDatabase lenses.

| Key | Required | Meaning |
| --- | --- | --- |
| `product` | yes | The product the design stands for, for example `Master Prime 50mm T1.3`. The browser lists it as `<product> (patent)`, or `<product> (reconstruction)` for a reconstruction, so a reconstruction's `product` carries the style marker, for example `Kowa-style Prominar 50mm T2.3`. |
| `patent` | yes, not for `reconstructed` | The patent number, for example `US 2007/0236805`. |
| `example` | yes, not for `reconstructed` | The example within the patent, for example `Example 4`. |
| `confidence` | yes | `confirmed`, `likely` or `reconstructed`. `likely` needs a `source` that ties the patent to the product. `reconstructed` marks a design assembled from published starting designs rather than transcribed from one patent example. |
| `basis` | reconstructed only | The starting designs, for example `US 2,821,110 Ex. I + US 2,532,751 Ex. 1`. |
| `method` | reconstructed only | How the starting designs became the prescription: `composed` or `optimised`. |
| `source` | yes | A link to the patent and the product link, separated by a comma and a space. A reconstruction names every design it started from, by link or, where no link is recorded, by number and example (`US 4,143,944 Example 1`), and the pages its published figures come from. |
| `blades` | no | The recommended aperture blade count, a positive integer. The browser shows it; the node's `blades` knob is not set from it. |
| `character` | no | A one-line note on the lens's rendering character. |
| `efl` | no | The focal length the source states, in mm, scaled with the prescription. The tests trace the lens and expect its paraxial focal length within 2% of this; for an anamorphic lens, the focal length in Y. |
| `fnum` | no | The f-number the stop is sized for. The tests expect the paraxial f-number from the stop's semi-diameter within 5% of this, in Y for an anamorphic lens. |
| `squeeze` | no | The anamorphic squeeze, focal length in Y over focal length in X. The tests expect the paraxial ratio within 2% of this. |
| `imageCircle` | no | The diameter in mm of the image circle the product is rated for: the maker's figure, else the diagonal of the format it was made for (2/3-inch video 11, Super 35 31.1, full frame 43.3). Say where it came from in `notes` when that is not obvious. Without a `frame`, the tests trace the lens focused at 5 m along x and along y and expect light that no element or the stop blocks to reach 0.7 and 0.95 of this radius. The tests also bake the lens at this circle and expect every field position inside it to trace. |
| `frame` | no | `<width>x<height>` in mm: the rectangular frame the product is rated for, when that is smaller than its image circle. The tests expect light that no element or the stop blocks to reach 0.7 and 1.0 of its half-width along x and of its half-height along y, each capped at the image circle's radius. Anamorphic lenses give it, as the circle's ring outside the frame vignettes for real. No field position inside it may be dark in the bake; without a frame that covers the image circle. |
| `notes` | no | Transcription notes: where the stop came from (`stop: from patent`, `stop: from F#` or `stop: from T-stop`), inferred signs or Abbe numbers, misprints and how they were resolved. |

An unknown key, a repeated key, a missing required key, a `confidence` other than the three above, a reconstruction without `basis` or with a `method` other than the two above, a `blades` that is not a positive integer, an `efl`, `fnum`, `squeeze` or `imageCircle` that is not a positive number, or a `frame` that is not two positive numbers joined by `x`, stops the converter with a message naming the file.

```
#META product: Example Prime 50mm T2
#META patent: US 0000000
#META example: Example 1
#META confidence: confirmed
#META source: https://patents.example/US0000000
#META blades: 9
#META character: Clean centre, mild field curvature wide open.
VERS 161019 507 33785
NAME US 0000000 Example 1
...
```

The `NAME` line should hold the patent and example. A glass given only by name takes its index and Abbe number from the glass catalogue; name the vendor in `source`.

## Overlay

`overlay.txt` adds metadata to OpticsDatabase lenses and lists renamed aliases of them. Blocks are separated by blank lines, `#` lines are comments, and the lines after a block's header are `key: value` with the keys above.

```
lens Meyer/Meyer Optik Gorlitz 135mm F2.8 Orestor
blades: 15

alias Canon/Canon K35 24mm T1.5
from: Canon/Canon FD24mm f1.4 SSC Aspherical
product: Canon K35 24mm T1.5
notes: ...
```

A `lens <id>` block names an OpticsDatabase lens, which gets the keys as `#META` lines. An `alias <new id>` block needs `from:` (an OpticsDatabase lens id) and `product`; the archive gets a second entry under the new id with the same prescription and `#SOURCE` and the block's keys. A lens counts as a patent lens only when it has `product` or `patent`, so a `blades`-only block leaves the lens as it was. An alias with `product` but no `patent` is listed under its product name with no tag. An unknown id, a repeated key, an alias id that is already taken or a bad value stops the converter with a message naming the line.
