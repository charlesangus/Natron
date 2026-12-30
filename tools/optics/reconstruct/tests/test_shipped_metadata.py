"""The shipped lenses' metadata reads as plain English and the README's lens tables match the files."""

import re
import sys
from pathlib import Path

import pytest

HERE = Path(__file__).resolve().parent
OPTICS = HERE.parents[1]
sys.path.insert(0, str(OPTICS))
import convert_lenses  # noqa: E402
import patent_lens_table  # noqa: E402

# Words of the reconstruction tool that mean nothing to someone reading a lens's details.
JARGON = re.compile(r"\b(seed\w*|passing|spec file)\b", re.IGNORECASE)
URL = re.compile(r"https?://\S+")
LENSES = sorted(Path(convert_lenses.PATENT_DIR).rglob("*.zmx"))


@pytest.mark.parametrize("path", LENSES, ids=lambda p: p.parent.name + "/" + p.stem)
def test_metadata_has_no_tool_jargon(path):
    lines = convert_lenses.decode(path.read_bytes()).decode("utf-8", "replace").splitlines()
    shown = [URL.sub("", line) for line in lines if line.startswith(("#META ", "NAME"))]
    assert shown
    assert [line for line in shown if JARGON.search(line)] == []


def test_the_readme_tables_match_the_files():
    readme = patent_lens_table.README.read_text(encoding="utf-8")
    assert patent_lens_table.with_tables(readme, patent_lens_table.read_lenses(Path(convert_lenses.PATENT_DIR))) == readme


def test_the_tables_list_every_lens_once():
    readme = patent_lens_table.README.read_text(encoding="utf-8")
    for path in LENSES:
        assert readme.count("| `%s/%s` |" % (path.parent.name, path.stem)) == 1
