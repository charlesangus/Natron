#!/usr/bin/env python3
"""Writes the lens tables of Gui/Resources/Optics/README.md from the #META lines of the .zmx files
under tools/optics/patent-lenses.

Usage, from the repository root:

    python3 tools/optics/patent_lens_table.py [--check]

--check changes nothing and exits with 1 when the README's tables differ from the files.
"""

import argparse
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import convert_lenses  # noqa: E402

README = HERE.parents[1] / "Gui" / "Resources" / "Optics" / "README.md"
BEGIN = "<!-- patent-lens-table:begin -->"
END = "<!-- patent-lens-table:end -->"

# Every reconstruction's character text carries these two sentences, and the README says them once.
DISCLAIMER = "Plausible design matching published specs; not the manufacturer's prescription."
FOCUS_NOTE = re.compile(r"(Focus is|Natron focuses) by image-plane shift only.*?\.(?=\s|$)")
STARTING_DESIGN = re.compile(r"starting design: (.+?)(?=[;.] (?:Chosen|chosen|Composed|Published)|\.;|$)")


def read_lenses(directory):
    lenses = []
    for path in sorted(directory.rglob("*.zmx")):
        lines, _ = convert_lenses.parse_meta(path, convert_lenses.decode(path.read_bytes()))
        meta = {}
        for line in lines:
            key, _, value = line[len(convert_lenses.META_PREFIX):].decode("utf-8").partition(": ")
            meta[key] = value
        meta["id"] = path.parent.name + "/" + path.stem
        lenses.append(meta)
    return lenses


def character(meta):
    text = meta["character"]
    if meta["confidence"] != "reconstructed":
        return text
    text = FOCUS_NOTE.sub("", text.replace(DISCLAIMER, ""))
    text = " ".join(text.split())
    if text:
        return text
    found = STARTING_DESIGN.search(meta["notes"])
    return "Starting design: " + found.group(1).rstrip(".") + "." if found else ""


def cell(text):
    return text.replace("|", "\\|")


def sources(meta):
    # Some of the links have commas in them, so only a comma and a space ends a source.
    items = re.split(r",\s+", meta["source"])
    return ", ".join("[%d](%s)" % (i, item) if item.startswith("http") else item for i, item in enumerate(items, 1))


def table(head, rows):
    out = ["| " + " | ".join(head) + " |", "|" + "---|" * len(head)]
    out += ["| " + " | ".join(cell(c) for c in row) + " |" for row in rows]
    return "\n".join(out)


def tables(lenses):
    patents = [m for m in lenses if m["confidence"] != "reconstructed"]
    rebuilt = [m for m in lenses if m["confidence"] == "reconstructed"]
    return "\n\n".join([
        "### Patent lenses (%d)" % len(patents),
        table(["Id", "Lens", "Citation", "Sources", "Confidence", "Character"],
              [["`%s`" % m["id"], m["product"], m["patent"] + ", " + m["example"], sources(m),
                m["confidence"], character(m)] for m in patents]),
        "### Reconstructed lenses (%d)" % len(rebuilt),
        table(["Id", "Lens", "Based on", "Sources", "Confidence", "Character"],
              [["`%s`" % m["id"], m["product"], m["basis"], sources(m),
                m["confidence"], character(m)] for m in rebuilt]),
    ])


def with_tables(readme, lenses):
    if readme.count(BEGIN) != 1 or readme.count(END) != 1:
        raise SystemExit("%s needs one %s and one %s line" % (README, BEGIN, END))
    head, rest = readme.split(BEGIN)
    _, tail = rest.split(END)
    return head + BEGIN + "\n\n" + tables(lenses) + "\n\n" + END + tail


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="exit with 1 when the tables are out of date")
    args = parser.parse_args()
    before = README.read_text(encoding="utf-8")
    after = with_tables(before, read_lenses(Path(convert_lenses.PATENT_DIR)))
    if args.check:
        if after != before:
            sys.exit("%s is out of date: run tools/optics/patent_lens_table.py" % README)
        return
    README.write_text(after, encoding="utf-8")


if __name__ == "__main__":
    main()
