"""Calibration of the plausibility criteria against a lens whose real prescription is known.

A full calibration rebuild takes about half an hour, so it is run by hand (see the README). The
test here assembles the Cooke Anamorphic/i 40mm compose from its seeds without optimising, and
checks the properties the full rebuild relies on: the chosen scale covers the whole gate, the
merit's spots agree with --check's, and the seed's on-axis bokeh already matches the real lens's.
It takes about 20 s; set NATRON_SKIP_CALIBRATION=1 to skip it.
"""

import json
import os
import sys
from pathlib import Path

import pytest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import calibrate as C  # noqa: E402
import reconstruct as R  # noqa: E402
import trace as T  # noqa: E402

SPECS = HERE.parent / "specs" / "calibration"


def load_spec(name):
    return R.Spec(json.loads((SPECS / name).read_text()))


def test_real_lens_meets_its_own_shape_criteria():
    spec = load_spec("master-anamorphic-50mm-optimise.json")
    real = T.load(spec.data["calibration"]["reference"])
    m = C.measure(real, spec.gate)
    assert m["squeeze"] == pytest.approx(2.0, rel=0.01)
    for k in "yx":
        assert all(s < spec.efl * 1e-3 for s in m["spot"][k])
        t = [c[0] for c in m["curvature"][k]]
        s = [c[1] for c in m["curvature"][k]]
        assert C.monotonic(t, R.DEFAULT_CRITERIA["curvatureSlack"]) and C.monotonic(s, R.DEFAULT_CRITERIA["curvatureSlack"])
        assert max(abs(a - b) for a, b in zip(t, s)) <= R.DEFAULT_CRITERIA["astigmatism"]
        assert m["bokeh"][k][-1]["passed"] >= R.DEFAULT_CRITERIA["edgeLight"]
    same = C.compare(m, m)
    assert all(abs(same[k]) < 1e-12 for k in ("bokehAspectX", "bokehRimY", "catsEyeOnsetX", "edgeLightY"))


@pytest.mark.skipif(os.environ.get("NATRON_SKIP_CALIBRATION") == "1", reason="NATRON_SKIP_CALIBRATION=1")
def test_cooke_calibration(tmp_path):
    spec = load_spec("cooke-anamorphic-i-40mm-compose.json")
    spec.max_nfev = 0
    lens, _, _ = R.reconstruct(spec)
    out = tmp_path / "cooke.zmx"
    out.write_text(T.write_zmx(lens))
    lens = T.load(out)
    assert R.coverage(lens, spec) == (1.0, 1.0)
    rebuilt = C.measure(lens, spec.gate)
    _, report = R.evaluate(lens, spec)
    check = [rebuilt["spot"]["y"][0], rebuilt["spot"]["y"][1], rebuilt["spot"]["y"][2], rebuilt["spot"]["x"][1], rebuilt["spot"]["x"][2]]
    for merit, measured in zip(report["spots"], check):
        assert merit == pytest.approx(measured, rel=0.25), (report["spots"], check)
    # The seed sets the on-axis bokeh, and the Speed Panchro's matches the Cooke's before any
    # optimising. Cat's-eye onset and edge light follow the rims, which the optimiser sizes.
    real = C.measure(T.load(spec.data["calibration"]["reference"]), spec.gate)
    d = C.compare(rebuilt, real)
    crit = R.DEFAULT_CRITERIA
    for k in "XY":
        assert abs(d["bokehAspect" + k]) <= crit["refAspect"], (k, d)
        assert abs(d["bokehRim" + k]) <= crit["refRim"], (k, d)
