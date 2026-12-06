"""Calibration of the plausibility criteria against a lens whose real prescription is known.

The Cooke case rebuilds the Anamorphic/i 40mm from its product specs alone (a Hypergonar seed on a
Speed Panchro prime) and compares it with the patent prescription. The run takes about 40 s; set
NATRON_SKIP_CALIBRATION=1 to skip it.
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
    lens, _, _ = R.reconstruct(spec)
    out = tmp_path / "cooke.zmx"
    out.write_text(T.write_zmx(lens))
    lens = T.load(out)
    real = C.measure(T.load(spec.data["calibration"]["reference"]), spec.gate)
    rebuilt = C.measure(lens, spec.gate)
    d = C.compare(rebuilt, real)
    crit = R.DEFAULT_CRITERIA
    # What the blind rebuild gets right: the bokeh's on-axis shape and rim, and where cat's eye starts.
    for k in "XY":
        assert abs(d["bokehAspect" + k]) <= crit["refAspect"], (k, d)
        assert abs(d["bokehRim" + k]) <= crit["refRim"], (k, d)
        assert abs(d["catsEyeOnset" + k]) <= crit["refOnset"], (k, d)
        assert abs(d["edgeLight" + k]) <= crit["refEdgeLight"], (k, d)
    # What it gets wrong, and --check must catch: the Hypergonar seed cannot reach the 2x squeeze
    # or the gate's 31 degree horizontal half-field, and its field is far more astigmatic.
    problems = R.quality(lens, spec, measured=rebuilt, reference=real)
    assert any(p.startswith("squeeze") for p in problems), problems
    assert any("astigmatism" in p for p in problems), problems
    assert not any("bokeh" in p for p in problems), problems
