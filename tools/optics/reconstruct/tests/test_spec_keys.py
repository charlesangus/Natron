"""Spec validation, meta pass-through, per-surface glass, asphere variables, sag holds and the
distortion residual. Each test builds on the Speed Panchro fixture's seed and runs in seconds."""

import copy
import json
import sys
from pathlib import Path

import numpy as np
import pytest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import calibrate as C  # noqa: E402
import reconstruct as R  # noqa: E402
import trace as T  # noqa: E402

FIXTURE = json.loads((HERE / "data" / "optimise-speed-panchro-40mm.json").read_text())
SPECS = HERE.parent / "specs"


def fixture(**changes):
    data = copy.deepcopy(FIXTURE)
    data.update(changes)
    return data


def working_lens(spec):
    """The optimise mode's working system before any solve: the seed scaled to the target efl,
    with the spec's glass applied and its variables prepared."""
    seed = T.load(spec.data["seed"])
    lens = seed.scaled(spec.efl / T.paraxial(seed, "y")["efl"])
    lens.fnum = spec.fnum
    R.apply_glass(lens, spec)
    variables, glass = R.spec_variables(lens, spec)
    spec.holds = R.make_holds(lens, spec)
    return lens, variables, glass


def manifest_specs():
    out = []
    for manifest in sorted(SPECS.glob("*.txt")):
        for line in manifest.read_text().splitlines():
            line = line.strip()
            if line and not line.startswith("#"):
                out.append(line)
    return out


# Validation


@pytest.mark.parametrize("change, key", [
    ({"tagets": {}}, "'tagets'"),
    ({"targets": dict(FIXTURE["targets"], bfdMax=3)}, "'targets.bfdMax'"),
    ({"variables": {"curv": [1], "radius": [2]}}, "'variables.radius'"),
    ({"meta": dict(FIXTURE["meta"], lensMaker="x")}, "'meta.lensMaker'"),
    ({"glass": {"1": {"nd": 1.6, "vd": 50, "grade": "TK8"}}}, "'glass.1.grade'"),
    ({"holdSag": {"surface": 3, "rMax": 5, "tol": 0.01, "rMin": 1}}, "'holdSag.rMin'"),
    ({"distortion": {"target": 0, "meridian": "x"}}, "'distortion.meridian'"),
    ({"check": {"spotMin": 0.01}}, "'check.spotMin'"),
])
def test_unknown_spec_key_is_named(change, key):
    with pytest.raises(SystemExit, match=key):
        R.Spec(fixture(**change), "x.json")


@pytest.mark.parametrize("meta, text", [
    ({"frame": "36 x 24 mm (full frame)"}, "meta.frame"),
    ({"imageCircle": 0}, "meta.imageCircle"),
    ({"blades": 6.5}, "meta.blades"),
    ({"confidence": "likely"}, "meta.confidence"),
    ({"method": "composed"}, "meta.method"),
])
def test_meta_values_the_converter_rejects_fail_to_load(meta, text):
    with pytest.raises(SystemExit, match=text):
        R.Spec(fixture(meta=dict(FIXTURE["meta"], **meta)))


@pytest.mark.parametrize("check", [{"spotMax": 0.08}, {"spotMaxEdge": 0.075}, {"spotMax": 0.08, "reason": " "}])
def test_a_larger_spot_limit_needs_a_reason(check):
    with pytest.raises(SystemExit, match="check.reason"):
        R.Spec(fixture(check=check))
    R.Spec(fixture(check=dict(check, reason="a fast vintage design")))


@pytest.mark.parametrize("path", manifest_specs())
def test_manifest_specs_load(path):
    R.Spec(json.loads((T.REPO / path).read_text(encoding="utf-8")), path)


# Meta


def test_output_meta_passes_every_converter_key_in_order():
    meta = dict(FIXTURE["meta"], imageCircle=43.3, frame="36x24", blades=9, efl=40, fnum=2.0, patent="US 1,955,591", example="Example 1")
    spec = R.Spec(fixture(meta=meta))
    out = R.output_meta(None, spec, "traced facts")
    keys = [k for k, _ in out]
    assert keys == [k for k in R.META_KEYS if k in keys]
    values = dict(out)
    assert values["imageCircle"] == "43.3"
    assert values["frame"] == "36x24"
    assert values["blades"] == "9"
    assert values["patent"] == "US 1,955,591"
    assert values["confidence"] == "reconstructed" and values["method"] == "optimised"
    assert "traced facts" in values["notes"] and FIXTURE["meta"]["notes"] in values["notes"]


# Per-surface glass


def test_per_surface_glass_by_name_and_by_index():
    glass = {"1": "N-SK16", "3": "Ohara:S-BSL7", "4": {"nd": 1.6126, "vd": 58.3, "label": "ТК8"}}
    spec = R.Spec(fixture(glass=glass, variables={"curv": [1], "glass": [1, 4]}))
    lens, _, glass_vars = working_lens(spec)
    sk16 = T.catalogue().find_any("N-SK16")
    assert (lens.surfaces[0].nd, lens.surfaces[0].vd, lens.surfaces[0].glass) == (sk16["nd"], sk16["vd"], "N-SK16")
    assert lens.surfaces[2].glass == "S-BSL7"
    assert (lens.surfaces[3].nd, lens.surfaces[3].vd) == (1.6126, 58.3)
    assert glass_vars == [0]
    assert spec.fixed_glass == {3}
    notes = dict(R.output_meta(lens, spec, ""))["notes"]
    assert "ТК8" in notes and "1.6126" in notes


def test_explicit_glass_is_not_snapped(tmp_path):
    spec = R.Spec(fixture(glass={"10": {"nd": 1.6126, "vd": 58.3, "label": "ТК8"}}, variables={"curv": [11], "glass": [10]}, maxEvaluations=2))
    out = tmp_path / "glass.zmx"
    lens, meta, _ = R.reconstruct(spec)
    out.write_text(T.write_zmx(lens, meta))
    s = T.load(out).surfaces[9]
    assert (s.nd, s.vd) == (1.6126, 58.3)
    assert "ТК8" in dict(meta)["notes"]


def test_glass_errors():
    with pytest.raises(SystemExit, match="not in the catalogue"):
        working_lens(R.Spec(fixture(glass={"1": "NO-SUCH-GLASS"})))
    with pytest.raises(SystemExit, match="not followed by glass"):
        working_lens(R.Spec(fixture(glass={"2": "N-BK7"})))
    with pytest.raises(SystemExit, match="vd"):
        R.Spec(fixture(glass={"1": {"nd": 1.6}}))


# Asphere variables


def test_conic_and_asphere_variables_make_an_even_asphere():
    spec = R.Spec(fixture(variables={"conic": [3], "asphere": {"3": [8, 4]}}, bounds={"asphereDeparture": 0.5, "conic": [-3, 1]}))
    lens, variables, _ = working_lens(spec)
    assert variables == [("conic", 2), ("a4", 2), ("a8", 2)]
    assert lens.surfaces[2].kind == "EVENASPH"
    assert R.bounds_for(lens, ("conic", 2), spec) == (-3, 1)
    h = lens.surfaces[2].sd
    lo, hi = R.bounds_for(lens, ("a8", 2), spec)
    assert hi == pytest.approx(0.5 / h ** 8) and lo == -hi
    R.put(lens, ("a8", 2), 1e-12)
    assert lens.surfaces[2].coef == [0.0, 0.0, 0.0, 1e-12]
    assert R.get(lens, ("a8", 2)) == 1e-12 and R.get(lens, ("a4", 2)) == 0.0


def test_asphere_variable_errors():
    with pytest.raises(SystemExit, match="orders"):
        R.Spec(fixture(variables={"asphere": {"3": [5]}}))
    with pytest.raises(SystemExit, match="STOP"):
        working_lens(R.Spec(fixture(variables={"conic": [6]})))


def test_written_asphere_traces_as_the_engine_does(tmp_path):
    spec = R.Spec(fixture(variables={"conic": [3], "asphere": {"3": [4, 6]}}))
    lens, _, _ = working_lens(spec)
    R.solve_stop(lens, spec.fnum)
    R.put(lens, ("conic", 2), -0.8)
    R.put(lens, ("a4", 2), 2e-6)
    R.put(lens, ("a6", 2), -3e-9)
    lens.image_distance = T.paraxial(lens, "y")["bfd"]
    path = tmp_path / "asphere.zmx"
    path.write_text(T.write_zmx(lens))
    lens = T.load(path)
    assert lens.surfaces[2].kind == "EVENASPH" and lens.surfaces[2].k == -0.8
    tracer = T.Tracer(lens)
    P, D = T.field_rays(lens, 0.0, 0.15, T.pupil_grid(3) * 0.9)
    W = np.full(len(P), 1)
    position, _, valid, _ = tracer.trace(P, D, W)
    engine = T.run_trace_lens(path, rays=(P, D, tracer.wavelengths[W]))
    rays = np.array([r[1:] for r in engine["rays"]], dtype=float)
    assert valid.all() and all(r[0] for r in engine["rays"])
    assert np.abs(position - rays[:, :3]).max() < 1e-6 * max(1.0, float(np.abs(rays[:, :3]).max()))


# Sag hold


def test_hold_sag_is_free_within_tol_and_a_violation_past_it():
    spec = R.Spec(fixture(variables={"asphere": {"3": [6]}}, holdSag={"surface": 3, "rMax": 5.0, "tol": 0.002}))
    lens, _, _ = working_lens(spec)
    assert np.abs(R.sag_departures(lens, spec.holds)[0]).max() == 0.0
    base, report = R.evaluate(lens.copy(), spec)
    assert report["sagDeparture"] == [0.0] and "sag" not in R.violations(report, spec)

    inside = lens.copy()
    R.put(inside, ("a6", 2), 0.001 / 5.0 ** 6)
    assert R.sag_departures(inside, spec.holds)[0].max() == pytest.approx(0.001)
    r, report = R.evaluate(inside, spec)
    hold = slice(len(r) - 2 * R.HOLD_SAMPLES, len(r))
    assert np.all(r[hold] == 0.0) and "sag" not in R.violations(report, spec)

    outside = lens.copy()
    R.put(outside, ("a6", 2), 0.004 / 5.0 ** 6)
    r, report = R.evaluate(outside, spec)
    assert r[hold].max() > 0 and "sag" in R.violations(report, spec)


def test_hold_sag_keeps_the_inner_zone_through_a_solve():
    hold = {"surface": 3, "rMax": 6.0, "tol": 0.001}
    spec = R.Spec(fixture(variables={"curv": [1], "asphere": {"3": [4, 6, 8]}}, holdSag=hold, maxEvaluations=6))
    lens, variables, glass = working_lens(spec)
    out = R.run_phases(lens, spec, variables, glass)
    assert np.abs(R.sag_departures(out, spec.holds)[0]).max() <= hold["tol"] * (1 + R.BAND_SLACK)


def test_hold_sag_list_and_surface_range():
    spec = R.Spec(fixture(holdSag=[{"surface": 1, "rMax": 4, "tol": 0.01}, {"surface": 3, "rMax": 5, "tol": 0.02, "weight": 2}]))
    lens, _, _ = working_lens(spec)
    assert [h[:4] for h in spec.holds] == [(0, 4.0, 0.01, 1.0), (2, 5.0, 0.02, 2.0)]
    with pytest.raises(SystemExit, match="surface 40"):
        working_lens(R.Spec(fixture(holdSag={"surface": 40, "rMax": 4, "tol": 0.01})))


# Distortion


def test_distortion_residual_and_check():
    spec = R.Spec(fixture(distortion={"target": 0.0, "field": 0.8, "weight": 2}, check={"distortion": 0.001}))
    lens, _, _ = working_lens(spec)
    plain, _ = R.evaluate(lens.copy(), R.Spec(fixture()))
    r, report = R.evaluate(lens, spec)
    assert len(r) == len(plain) + 1
    assert set(report["distortion"]) == {"y"}
    assert r[-1] == pytest.approx(2 * report["distortion"]["y"] / 0.1)
    assert R.measure_distortion(lens, spec)["y"] == pytest.approx(report["distortion"]["y"], abs=1e-9)
    m = C.measure(lens, spec.gate, spec.close_focus, spec.vendor)
    problems = R.quality(lens, spec, measured=m, seed=m)
    assert any("y distortion" in p for p in problems)
    spec.data["check"]["distortion"] = abs(report["distortion"]["y"]) + 0.01
    assert not any("distortion" in p for p in R.quality(lens, spec, measured=m, seed=m))


def test_distortion_without_a_threshold_is_not_checked():
    spec = R.Spec(fixture(distortion={"target": -40}))
    lens, _, _ = working_lens(spec)
    R.solve_stop(lens, spec.fnum)
    m = C.measure(lens, spec.gate, spec.close_focus, spec.vendor)
    assert not any("distortion" in p for p in R.quality(lens, spec, measured=m, seed=m))


def test_distortion_per_meridian_for_an_anamorphic():
    targets = dict(FIXTURE["targets"], squeeze=1.5)
    spec = R.Spec(fixture(targets=targets, distortion={"target": {"x": 1.0}}))
    assert spec.meridians() == "yx"
    assert spec.distortion_terms() == [("x", 1.0)]
    spec = R.Spec(fixture(targets=targets, distortion={"target": {"x": 1.0, "y": -2.0}}))
    assert spec.distortion_terms() == [("y", -2.0), ("x", 1.0)]
