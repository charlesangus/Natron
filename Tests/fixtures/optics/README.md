# Optics fixtures

`nikon-1-nikkor-10mm-f2.8.zmx` is a verbatim copy of `Optics/Photography/Nikon/Nikon 1/Nikon 1 Nikkor 10mm f2.8.zmx` from OpticsDatabase (https://github.com/amegahed/OpticsDatabase), pinned at commit 1b007269eda014b9e4d23670d5d5d7dd2dfe6de5. OpticsDatabase is MIT licensed; its notice and the contributor credits are in `Gui/Resources/Optics/LICENSE-OpticsDatabase.txt`.

`patent-lenses/` holds two small fixture patent lenses (a Cooke triplet body under made-up metadata, not real patent data) and `patent-archive.zmx.gz` is the archive `tools/optics/convert_lenses.py` writes for them with no OpticsDatabase lenses: `convert_lenses.collect_patents("Tests/fixtures/optics/patent-lenses", {})` and `convert_lenses.archive({}, PINNED_COMMIT, patents)`. Regenerate it when the archive format changes.
