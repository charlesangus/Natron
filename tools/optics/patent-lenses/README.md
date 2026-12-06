# Patent lenses

Prescriptions transcribed from patent examples, as `.zmx` files under `tools/optics/patent-lenses/<vendor>/<name>.zmx`. `convert_lenses.py` adds them to `Gui/Resources/Optics/lenses.zmx.gz` after the OpticsDatabase lenses, with the id `<vendor>/<name>` (the file stem), sorted by id. An id already used by an OpticsDatabase lens is an error, and so is a patent lens that fails to parse or has no paraxial focus. The candidate research is in `CANDIDATES.md`.

## Header

Metadata goes in `#META <key>: <value>` lines at the top of the file, one key per line. The converter writes them into the archive after the `#LENSID` line in the order below, whatever order the file has them in, and the rest of the file is cut down to the lines the `.zmx` parser reads, as for OpticsDatabase lenses.

| Key | Required | Meaning |
| --- | --- | --- |
| `product` | yes | The product the design stands for, for example `Master Prime 50mm T1.3`. The browser lists it as `<product> (patent)`. |
| `patent` | yes | The patent number, for example `US 2007/0236805`. |
| `example` | yes | The example within the patent, for example `Example 4`. |
| `confidence` | yes | `confirmed` or `likely`. `likely` needs a `source` that ties the patent to the product. |
| `source` | yes | A URL for the patent and the product link. |
| `blades` | no | The recommended aperture blade count, a positive integer. The browser shows it; the node's `blades` knob is not set from it. |
| `character` | no | A one-line note on the lens's rendering character. |
| `efl` | no | The focal length the source states, in mm, scaled with the prescription. The tests trace the lens and expect its paraxial focal length within 2% of this; for an anamorphic lens, the focal length in Y. |
| `fnum` | no | The f-number the stop is sized for. The tests expect the paraxial f-number from the stop's semi-diameter within 5% of this, in Y for an anamorphic lens. |
| `squeeze` | no | The anamorphic squeeze, focal length in Y over focal length in X. The tests expect the paraxial ratio within 2% of this. |
| `notes` | no | Transcription notes: where the stop came from (`stop: from patent`, `stop: from F#` or `stop: from T-stop`), inferred signs or Abbe numbers, misprints and how they were resolved. |

An unknown key, a repeated key, a missing required key, a `confidence` other than the two above, a `blades` that is not a positive integer, or an `efl`, `fnum` or `squeeze` that is not a positive number, stops the converter with a message naming the file.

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
