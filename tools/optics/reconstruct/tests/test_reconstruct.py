import json
import math
import os
import signal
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
STARTS = HERE.parent / "seeds" / "starts"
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


@pytest.mark.parametrize("curve, slack, want", [
    ([0.0, 0.01, 0.03, 0.06], 0.03, 0.0),
    ([0.0, 0.02, 0.01, 0.05], 0.03, 0.0),
    ([0.0, 0.02, -0.05, -0.1], 0.03, 0.0),
    ([0.0, 0.05, 0.0, 0.08], 0.03, 0.02),
    ([0.0, -0.06, 0.04, math.nan, -0.02], 0.03, 0.03),
])
def test_turn_back_is_zero_exactly_when_the_check_calls_the_curve_monotonic(curve, slack, want):
    assert C.turn_back(curve, slack) == pytest.approx(want, abs=1e-12)
    assert C.monotonic(curve, slack) == (want == 0.0)


def _seed_lens(spec):
    lens = T.load(spec.data["seed"])
    lens = lens.scaled(spec.efl / T.paraxial(lens, "y")["efl"])
    R.solve_stop(lens, spec.fnum)
    return lens


@pytest.mark.parametrize("slack", [None, 0.005])
def test_curvature_residual_hinges_at_the_check_slack(slack):
    data = json.loads((DATA / "optimise-speed-panchro-40mm.json").read_text())
    if slack is not None:
        data["check"] = {"curvatureSlack": slack}
    spec = R.Spec(data)
    lens = _seed_lens(spec)
    r, report = R.evaluate(lens.copy(), spec)
    start = 8 + len(spec.coverage_targets()) + 5 + 5 + 2 * len(R.ASTIG_FIELDS)
    turn = report["curvatureTurnBack"]
    assert list(r[start:start + 4]) == pytest.approx([spec.weights["curvature"] * x / 0.01 for m in "yx" for x in turn[m]])
    probe = C.Probe(lens, spec.gate)
    used = R.criteria(spec)["curvatureSlack"]
    for m in "yx":
        curve = [probe.foci(m, f) for f in C.CURVE_FIELDS]
        for i in (0, 1):
            assert turn[m][i] == pytest.approx(C.turn_back([c[i] for c in curve], used), abs=1e-9)
            assert C.monotonic([c[i] for c in curve], used) == (turn[m][i] == 0.0)
    if slack is None:
        assert not r[start:start + 4].any()
        assert "curvature" not in R.violations(report, spec)
    else:
        assert r[start:start + 4].max() > 0
        assert "curvature" in R.violations(report, spec)


def _measured(spots):
    """calibrate.measure()'s report of a lens that meets every criterion but, perhaps, the spots'."""
    flat = [(0.0, 0.0)] * len(C.CURVE_FIELDS)
    return {
        "efl": {"y": 40.0}, "squeeze": 1.0, "fnum": {"y": 2.0}, "bfd": 1e3, "length": 1.0, "frontDiameter": 1.0,
        "spot": {"y": list(spots), "x": list(spots)}, "curvature": {"y": flat, "x": flat},
        "bokeh": {m: [{"passed": 1.0, "rim": 1.0}] for m in "yx"}, "catsEyeOnset": {"y": 1.0, "x": 1.0},
    }


def _spot_problems(spots, squeeze=1.0, check=None, seed=(0.01, 0.01, 0.01)):
    data = json.loads((DATA / "optimise-speed-panchro-40mm.json").read_text())
    data["targets"]["squeeze"] = squeeze
    data["check"] = check or {}
    spec = R.Spec(data)
    return [p for p in R.quality(_seed_lens(spec), spec, _measured(spots), _measured(seed)) if p.startswith("y RMS spot")]


@pytest.mark.parametrize("spot, seed, fails", [(0.045, 0.01, False), (0.046, 0.01, True), (0.046, 0.02, False)])
def test_spot_ratio_applies_only_above_its_floor(spot, seed, fails):
    problems = _spot_problems((0.01, spot, 0.01), seed=(0.01, seed, 0.01))
    assert ["x the seed's" in p for p in problems] == [True] * fails


REASON = "a fast vintage design"


@pytest.mark.parametrize("squeeze, check, centre, edge", [
    (1.0, {}, 0.06, 0.06),
    (2.0, {}, 0.06, 0.075),
    (1.0, {"spotMaxEdge": 0.075, "reason": REASON}, 0.06, 0.075),
    (1.0, {"spotMax": 0.08, "reason": REASON}, 0.08, 0.08),
    (2.0, {"spotMax": 0.05}, 0.05, 0.05),
])
def test_spot_limits_by_field(squeeze, check, centre, edge):
    seed = (1.0, 1.0, 1.0)
    assert not _spot_problems((centre, centre, edge), squeeze, check, seed)
    over = _spot_problems((centre + 1e-3, centre + 1e-3, edge + 1e-3), squeeze, check, seed)
    assert [float(p.split(" is over ")[1].split()[0]) for p in over] == [centre, centre, edge]


def _coverage(path):
    lens = T.load(path)
    return lens, C.measure_coverage(lens, *C.stated_coverage(lens))


def test_coverage_fails_a_lens_whose_image_has_no_light_at_the_image_circle():
    lens, reach = _coverage(DATA / "short-coverage-c40-40mm.zmx")
    assert 0.5 < reach["shortfall"] < 2.0
    assert reach["at"] == pytest.approx((14.4, 0.0), abs=0.05)
    frame, circle = C.stated_coverage(lens)
    inside = C.measure_coverage(lens, [0.6 * v for v in frame], 0.6 * circle)
    assert inside["shortfall"] == 0
    assert inside["cornerLight"] > R.DEFAULT_CRITERIA["cornerLight"]


@pytest.mark.parametrize("name", ["Technovision/technovision-50mm-f2", "Zeiss/digiprime-7mm-t1.6", "Leitz/prime-50mm-t1.8"])
def test_coverage_passes_lenses_that_cover_in_full(name):
    """The last two need a pupil that grows off axis and a stop plane printed inside an element."""
    _, reach = _coverage(HERE.parent.parent / "patent-lenses" / (name + ".zmx"))
    assert reach["shortfall"] == 0
    assert reach["cornerLight"] > R.DEFAULT_CRITERIA["cornerLight"]


def test_coverage_shortfall_grows_steadily_with_the_image_asked_for():
    lens = T.load(DATA / "short-coverage-c40-40mm.zmx")
    frame, circle = C.stated_coverage(lens)
    gaps = [C.measure_coverage(lens, [k * v for v in frame], k * circle)["shortfall"] for k in np.linspace(0.9, 1.1, 9)]
    assert gaps[0] == 0 and gaps[-1] > 2
    steps = np.diff(gaps)
    assert (steps >= 0).all()
    assert steps.max() < 0.6


def _furthest_landing(lens):
    """The furthest image position (mm) along x that any chief ray reaches, by scanning the field
    tangent finely without coverage()'s search."""
    probe = C.Probe(lens, C.stated_coverage(lens)[0])
    image_z = T.focus_to(lens, C.COVERAGE_FOCUS, "y")
    far, x, step = 0.0, 0.0, 0.0
    with np.errstate(all="ignore"):
        for tangent in np.arange(0.01, 4.0, 0.01):
            before = x
            x += step
            for _ in range(20):
                q = np.array([[x, 0.0, tangent, 0.0], [x + 1e-4, 0.0, tangent, 0.0]])
                F, valid, _ = C.chief_miss(probe.tracer, q, np.zeros((2, 2)), image_z)
                if not valid.all():
                    return far
                if abs(F[0, 0]) < 1e-8:
                    break
                x -= F[0, 0] * 1e-4 / (F[1, 0] - F[0, 0])
            else:
                return far
            step = x - before
            far = max(far, F[0, 2])
    return far


FLAT_EDGE = [DATA / "flat-edge-c40-40mm.zmx", STARTS / "Kowa__prominar-40mm-t2.3.zmx"]


@pytest.mark.parametrize("path", FLAT_EDGE, ids=lambda p: p.stem)
def test_coverage_finds_an_edge_where_the_image_position_flattens_out(path):
    """The ray to the last 5% of the image is far from the one before it, but it exists."""
    lens, reach = _coverage(path)
    assert reach["shortfall"] == 0
    assert _furthest_landing(lens) >= C.COVERAGE_MARGIN * C.stated_coverage(lens)[1] / 2


@pytest.mark.parametrize("path", [DATA / "short-coverage-c40-40mm.zmx", STARTS / "Technovision__technovision-32mm-2x.zmx", STARTS / "LOMO__35bas10-1-35mm-t3.zmx"], ids=lambda p: p.stem)
def test_coverage_finds_no_edge_that_no_ray_reaches(path):
    lens, reach = _coverage(path)
    assert reach["shortfall"] > 0.5
    assert _furthest_landing(lens) < C.stated_coverage(lens)[1] / 2 - 0.5


def test_coverage_shortfall_starts_from_nothing_where_the_image_ends():
    """The optimiser would see a cliff there if the walk only told covered from not covered."""
    lens = T.load(FLAT_EDGE[0])
    frame, circle = C.stated_coverage(lens)
    end = _furthest_landing(lens) / (C.COVERAGE_MARGIN * circle / 2)
    gaps = [C.measure_coverage(lens, [k * v for v in frame], k * circle)["shortfall"] for k in (end - 5e-4, end + 5e-4, end + 5e-3)]
    assert gaps[0] == 0 < gaps[1] < gaps[2] < 0.1


def test_coverage_distance_is_how_far_the_image_really_ends_short():
    lens, reach = _coverage(DATA / "short-coverage-c40-40mm.zmx")
    end = _furthest_landing(lens)
    want = C.COVERAGE_MARGIN * math.hypot(*reach["at"]) - end
    assert reach["distance"] == pytest.approx(want, abs=0.05)
    assert reach["shortfall"] < reach["distance"]
    assert _coverage(FLAT_EDGE[0])[1]["distance"] == 0


@pytest.mark.parametrize("path, covers", [(FLAT_EDGE[0], True), (DATA / "short-coverage-c40-40mm.zmx", False)], ids=["covers", "short"])
def test_coverage_counts_only_rays_that_land_on_the_target(path, covers):
    lens = T.load(path)
    frame, circle = C.stated_coverage(lens)
    probe = C.Probe(lens, frame)
    image_z = T.focus_to(lens, C.COVERAGE_FOCUS, "y")
    targets = C.coverage_targets(frame, circle, False)
    with np.errstate(all="ignore"):
        gap, rays = C.coverage(probe.tracer, targets, image_z, probe.py, probe.px)
        miss, valid, _ = C.chief_miss(probe.tracer, rays, targets, image_z)
    landed = valid & (np.abs(miss).max(axis=1) < 1e-4)
    assert (landed == (gap == 0)).all()
    assert landed.all() == covers


@pytest.mark.parametrize("stated, want", [(31.1, 28.8), (28.8, 28.8), (28.0, 28.0), (None, 28.8)])
def test_image_circle_is_no_larger_than_the_frame_needs(stated, want):
    data = json.loads((DATA / "optimise-speed-panchro-40mm.json").read_text())
    data["meta"]["frame"] = "21.95x18.6"
    if stated:
        data["meta"]["imageCircle"] = stated
    spec = R.Spec(data)
    assert spec.image_circle() == want
    meta = dict(R.output_meta(None, spec, "facts"))
    assert meta.get("imageCircle") == (None if stated is None else "%g" % want)
    assert ("published 31.1 mm" in meta["notes"]) == (stated == 31.1)


def test_sigterm_saves_the_best_lens_marked_partial(tmp_path, monkeypatch, capsys):
    out = tmp_path / "killed.zmx"
    record = R.Progress.record

    def record_then_kill(self, *args):
        record(self, *args)
        if self.evaluations == 5:
            os.kill(os.getpid(), signal.SIGTERM)

    monkeypatch.setattr(R.Progress, "record", record_then_kill)
    before = signal.getsignal(signal.SIGTERM)
    with pytest.raises(SystemExit) as stopped:
        R.main([str(DATA / "optimise-speed-panchro-40mm.json"), "--out", str(out), "--quiet"])
    assert stopped.value.code == 143
    assert signal.getsignal(signal.SIGTERM) == before
    assert "NAME PARTIAL" in out.read_text()
    assert "#META notes: PARTIAL: " in out.read_text()
    assert T.paraxial(T.load(out), "y")["efl"] > 0
    assert [p.name for p in tmp_path.iterdir()] == ["killed.zmx"]


def test_saving_does_not_change_the_result(tmp_path, monkeypatch):
    data = json.loads((DATA / "optimise-speed-panchro-40mm.json").read_text())
    data["maxEvaluations"] = 3
    data["variables"] = {"curv": [1, 2], "thick": [1]}
    want = R.reconstruct(R.Spec(data))[0]
    saves = []
    save = R.Progress.save
    monkeypatch.setattr(R, "SAVE_INTERVAL", 0.0)
    monkeypatch.setattr(R.Progress, "save", lambda self: saves.append(save(self)))
    got = R.reconstruct_saving(R.Spec(data), tmp_path / "saved.zmx")[0]
    assert saves and all(saves)
    assert T.write_zmx(got) == T.write_zmx(want)
