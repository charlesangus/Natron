import json
import math
import sys
from pathlib import Path

import numpy as np
import pytest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import calibrate as C  # noqa: E402
import reconstruct as R  # noqa: E402
import trace as T  # noqa: E402

DATA = HERE / "data"
SEEDS = HERE.parent / "seeds"
LENSES = [
    "Tests/fixtures/optics/biconic.zmx",
    "tools/optics/patent-lenses/Cooke/speed-panchro-50mm-f2.zmx",
    "tools/optics/patent-lenses/Atlas/mercury-42mm-t2.2.zmx",
]
RELATIVE = 1e-6


def relative(a, b):
    return abs(a - b) / max(abs(b), 1e-9)


@pytest.mark.parametrize("path", LENSES)
def test_python_tracer_matches_trace_lens(path):
    full = T.REPO / path
    lens = T.load(full)
    tracer = T.Tracer(lens)
    grid = T.pupil_grid(3) * 0.9
    P, D, W = [], [], []
    for tan_x, tan_y in ((0, 0), (0, 0.2), (0.15, 0), (0.1, 0.12)):
        p, d = T.field_rays(lens, tan_x, tan_y, grid)
        for w in range(len(tracer.wavelengths)):
            P.append(p)
            D.append(d)
            W.append(np.full(len(p), w))
    P, D, W = np.concatenate(P), np.concatenate(D), np.concatenate(W)
    position, direction, valid, _ = tracer.trace(P, D, W)
    engine = T.run_trace_lens(full, rays=(P, D, tracer.wavelengths[W]))

    python = T.facts(lens)
    for meridian in "yx":
        for key in ("efl", "bfd", "entrancePupilZ", "fNumber", "focusShift"):
            assert relative(python[meridian][key], engine[meridian][key]) < RELATIVE, (meridian, key)
    assert relative(python["squeeze"], engine["squeeze"]) < RELATIVE
    assert relative(tracer.image_z, engine["imagePlaneZ"]) < RELATIVE

    rays = np.array([r[1:] for r in engine["rays"]], dtype=float)
    engine_valid = np.array([r[0] for r in engine["rays"]])
    assert valid.sum() > 0.9 * len(valid)
    assert (valid == engine_valid).all()
    scale = max(1.0, float(np.abs(rays[valid, :3]).max()))
    assert np.abs(position[valid] - rays[valid, :3]).max() < RELATIVE * scale
    assert np.abs(direction[valid] - rays[valid, 3:]).max() < RELATIVE


def test_compose_reaches_squeeze(tmp_path):
    spec_path = DATA / "compose-hypergonar-speed-panchro.json"
    out = tmp_path / "composed.zmx"
    assert R.main([str(spec_path), "--out", str(out), "--check", "--quiet"]) == 0
    lens = T.load(out)
    facts = T.facts(lens)
    assert relative(facts["squeeze"], 2.0) < 0.02
    assert relative(facts["y"]["efl"], 50.0) < 0.02
    text = out.read_text()
    assert "#META method: composed" in text
    assert "#META confidence: reconstructed" in text


def surfaces_of(path):
    lens = T.load(path)
    return lens, [(s.kind, s.c, s.cx, s.t, s.nd, s.vd, s.glass) for s in lens.surfaces]


def test_rerun_reproduces_expected_output(tmp_path):
    spec_path = DATA / "optimise-speed-panchro-40mm.json"
    out = tmp_path / "rerun.zmx"
    assert R.main([str(spec_path), "--out", str(out), "--quiet"]) == 0
    expected, want = surfaces_of(DATA / "optimise-speed-panchro-40mm.expected.zmx")
    actual, got = surfaces_of(out)
    assert len(got) == len(want)
    for a, b in zip(got, want):
        assert a[0] == b[0] and a[6] == b[6]
        for x, y in zip(a[1:6], b[1:6]):
            assert x == pytest.approx(y, rel=1e-3, abs=1e-6)
    assert T.paraxial(actual)["efl"] == pytest.approx(T.paraxial(expected)["efl"], rel=1e-4)


def test_hypergonar_seed_transcribed():
    lens = T.load(SEEDS / "hypergonar-us1962892-table1.zmx")
    assert len(lens.surfaces) == 7
    assert all(s.kind == "BICONICX" and s.c == 0 for s in lens.surfaces)
    assert [round(1 / s.cx, 3) if s.cx else 0 for s in lens.surfaces] == [-90, 50, -50, 90, 0, 50, -90]
    assert [s.t for s in lens.surfaces[:6]] == pytest.approx([3, 14, 3, 61.3, 3, 7])
    assert T.afocal_power(lens, "x") == pytest.approx(0.0, abs=1e-3)
    assert T.angular_magnification(lens, "x") == pytest.approx(0.506, rel=0.01)
    assert T.angular_magnification(lens, "y") == pytest.approx(1.0, rel=1e-9)
    assert 1 / T.angular_magnification(lens, "x") == pytest.approx(1.974, rel=0.01)


def calibration_spec(name):
    return R.Spec(json.loads((HERE.parent / "specs" / "calibration" / name).read_text()))


def test_aim_reaches_the_stop_at_the_edge_of_an_anamorphic_field():
    spec = calibration_spec("cooke-anamorphic-i-40mm-compose.json")
    c = spec.data["compose"]
    prime = T.load(c["prime"])
    prime = prime.scaled(spec.efl / T.paraxial(prime, "y")["efl"])
    lens, _ = R.assemble(T.load(c["attachment"]), prime, 2.0, 3, spec)
    R.solve_stop(lens, spec.fnum)
    py, px = T.paraxial(lens, "y"), T.paraxial(lens, "x")
    tracer = T.Tracer(lens)
    P, D = T.field_rays(lens, spec.gate[0] / 2 / px["efl"], 0.0, np.zeros((1, 2)), py, px)
    assert not tracer.trace(P, D, [1], upto=lens.stop)[2][0]
    hit, _, ok, _ = tracer.trace(T.aim(tracer, [(P, D)])[0], D, [1], upto=lens.stop)
    assert ok[0] and np.hypot(*hit[0, :2]) < 1e-3 * lens.surfaces[lens.stop].sd


def test_lost_ray_overshoot_grows_smoothly_past_the_edge():
    lens = T.Lens([T.Surface(c=0.1, t=12.0), T.Surface(kind="STOP", t=20.0)], image_distance=20.0)
    tracer = T.Tracer(lens)
    heights = np.array([9.0, 10.5, 11.0, 12.0])
    P = np.stack([np.zeros(4), heights, np.full(4, -5.0)], 1)
    D = np.tile([0.0, 0.0, 1.0], (4, 1))
    _, _, valid, _, over = tracer.trace(P, D, np.ones(4, int), overshoot=True)
    assert valid.tolist() == [True, False, False, False]
    assert over[0] == 0.0
    assert over[1:] - T.MISS_FLOOR == pytest.approx(heights[1:] - 10.0)


def test_astigmatism_matches_calibrate():
    spec = R.Spec(json.loads((DATA / "optimise-speed-panchro-40mm.json").read_text()))
    lens = T.load(spec.data["seed"])
    lens = lens.scaled(spec.efl / T.paraxial(lens, "y")["efl"])
    R.solve_stop(lens, spec.fnum)
    py, px = T.paraxial(lens, "y"), T.paraxial(lens, "x")
    astig = R.astigmatism(lens, T.Tracer(lens), spec, py, px)
    probe = C.Probe(lens, spec.gate)
    want = [a - b for a, b in (probe.foci(m, f) for m in "yx" for f in R.ASTIG_FIELDS)]
    assert astig == pytest.approx(want, abs=1e-6)
