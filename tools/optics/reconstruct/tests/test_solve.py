"""The rims' corner bundle, restarts from an earlier output, and optimise()'s constraint stages,
rejection and log. The solver is replaced where a test is about what surrounds it."""

import copy
import json
import math
import sys
from pathlib import Path
from types import SimpleNamespace

import numpy as np
import pytest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import reconstruct as R  # noqa: E402
import trace as T  # noqa: E402

DATA = HERE / "data"
FIXTURE = json.loads((DATA / "optimise-speed-panchro-40mm.json").read_text())
FINISHED = DATA / "optimise-speed-panchro-40mm.expected.zmx"
SHORT = DATA / "short-coverage-c40-40mm.zmx"


def fixture(base=FIXTURE, **changes):
    data = copy.deepcopy(base)
    data.pop("start", None)
    data.update(changes)
    return data


def assert_same_surfaces(lens, want):
    assert [(s.kind, s.glass) for s in lens.surfaces] == [(s.kind, s.glass) for s in want.surfaces]
    for a, b in zip(lens.surfaces, want.surfaces):
        assert (a.c, a.cx, a.t, a.k, a.nd, a.vd) == pytest.approx((b.c, b.cx, b.t, b.k, b.nd, b.vd), rel=1e-6)


class Solver:
    """Stands in for least_squares: returns each of steps(x) in turn and records the weights."""

    def __init__(self, spec, *steps, status=2):
        self.spec, self.steps, self.status = spec, steps, status
        self.weights, self.budgets, self.starts = [], [], []

    def __call__(self, residuals, x, max_nfev=None, **kwargs):
        self.weights.append(dict(self.spec.weights))
        self.budgets.append(max_nfev)
        self.starts.append(np.array(x))
        step = self.steps[min(len(self.weights), len(self.steps)) - 1] if self.steps else (lambda x: x)
        y = step(np.array(x))
        return SimpleNamespace(x=y, nfev=1, status=self.status, message="stood in for.", cost=0.5 * float((residuals(y) ** 2).sum()))


def panchro():
    lens = T.load(FINISHED)
    return lens, [("curv", 0), ("thick", 7)]


# Rims


def test_corner_bundle_follows_the_check():
    spec = R.Spec(fixture())
    assert spec.pupil > R.corner_pupil(spec) > math.sqrt(R.DEFAULT_CRITERIA["cornerLight"])
    brighter = R.Spec(fixture(check={"cornerLight": 0.08}))
    assert R.corner_pupil(brighter) == pytest.approx(2 * R.corner_pupil(spec))
    assert R.corner_pupil(R.Spec(fixture(check={"cornerLight": 0.9}))) == spec.pupil


@pytest.mark.parametrize("light", [0.02, 0.2])
def test_rims_sized_by_the_corner_bundle_alone_pass_the_light_the_check_asks_for(light):
    """The gate's bundles stay well inside the frame here, so nothing else opens the corner."""
    targets = dict(FIXTURE["targets"], gate=[2.0, 1.5])
    spec = R.Spec(fixture(targets=targets, meta=dict(FIXTURE["meta"], frame="24.89x18.66"), check={"cornerLight": light}))
    reach = R.measure_coverage(R.finish(T.load(FINISHED), spec), spec)
    assert reach["shortfall"] == 0
    assert reach["cornerLight"] >= light


# Restarts


def test_start_is_taken_as_it_is():
    """The seed, its glass and the glass phase would each change the lens."""
    spec = R.Spec(fixture(start=str(FINISHED), glass={"1": "N-BK7"}, maxEvaluations=0))
    lens, _, _ = R.reconstruct(spec)
    assert_same_surfaces(lens, T.load(FINISHED))


def test_start_skips_the_glass_phase_and_holds_the_seeds_sag(monkeypatch):
    calls = []
    monkeypatch.setattr(R, "optimise", lambda lens, spec, variables, cauchy=(): calls.append((variables, cauchy)) or lens)
    spec = R.Spec(fixture(start=str(FINISHED), holdSag={"surface": 1, "rMax": 5.0, "tol": 0.01}))
    R.optimise_mode(spec)
    assert len(calls) == 1
    variables, cauchy = calls[0]
    assert not cauchy
    assert not {k for k, _ in variables} & {"nd", "vd"}
    seed = T.load(FIXTURE["seed"])
    assert spec.holds[0][4].c == pytest.approx(seed.surfaces[0].c * T.paraxial(seed, "y")["efl"] / spec.efl)


def test_start_errors():
    with pytest.raises(SystemExit, match="seed's surfaces"):
        R.reconstruct(R.Spec(fixture(start=str(SHORT))))
    compose = json.loads((DATA / "compose-hypergonar-speed-panchro.json").read_text())
    with pytest.raises(SystemExit, match="needs mode optimise"):
        R.Spec(dict(compose, start=str(FINISHED)))


# Constraint stages


def test_targets_grow_with_the_most_grown_constraint_up_to_the_limit():
    one = R.grow({}, ["bfd"])
    assert one == dict({k: 10.0 for k in R.TARGET_TERMS}, bfd=10.0)
    two = R.grow(one, ["bfd", "coverage"])
    assert (two["bfd"], two["coverage"], two["efl"]) == (100.0, 10.0, 100.0)
    three = R.grow(two, ["bfd"])
    assert three == two
    assert R.grow({}, []) == {}


def test_a_missed_constraint_raises_its_weight_and_the_targets(monkeypatch):
    lens, variables = panchro()
    spec = R.Spec(fixture(targets=dict(FIXTURE["targets"], bfdMin=60)))
    before = dict(spec.weights)
    solver = Solver(spec)
    monkeypatch.setattr(R, "least_squares", solver)
    R.optimise(lens, spec, variables)
    assert [w["bfd"] / before["bfd"] for w in solver.weights] == [1, 10, 100]
    assert [w["efl"] / before["efl"] for w in solver.weights] == [1, 10, 100]
    assert {w["spot"] for w in solver.weights} == {before["spot"]}
    assert spec.weights == before


def bend(x):
    return x * [1.5, 1.0]


def test_a_stage_that_loses_the_targets_is_undone(monkeypatch, capsys):
    lens, variables = panchro()
    spec = R.Spec(fixture(targets=dict(FIXTURE["targets"], bfdMin=60)))
    solver = Solver(spec, lambda x: x, bend)
    monkeypatch.setattr(R, "least_squares", solver)
    out = R.optimise(lens, spec, variables)
    assert len(solver.weights) == 2
    assert [R.get(out, v) for v in variables] == pytest.approx([R.get(lens, v) for v in variables])
    assert "stage 1: rejected, as it lost the targets" in capsys.readouterr().err


def test_the_first_solve_may_pass_through_worse_targets(monkeypatch):
    lens, variables = panchro()
    spec = R.Spec(fixture())
    monkeypatch.setattr(R, "least_squares", Solver(spec, bend))
    out = R.optimise(lens, spec, variables)
    assert R.get(out, variables[0]) == pytest.approx(1.5 * R.get(lens, variables[0]))


def report(efl=40.0, spot=0.02):
    return {"efl": efl, "squeeze": 1.0, "fnum": 2.0, "focusSplit": 0.0, "spots": [0.01, spot]}


@pytest.mark.parametrize("before, after, want", [
    (report(), report(), []),
    (report(), report(efl=40.1), []),
    (report(), report(efl=41.0), ["targets"]),
    (report(efl=42.0), report(efl=41.0), []),
    (report(spot=0.02), report(spot=0.05), []),
    (report(spot=0.05), report(spot=0.07), []),
    (report(spot=0.03), report(spot=0.07), ["spots"]),
    (report(), None, ["targets", "spots"]),
    (None, report(efl=50.0), []),
])
def test_losses(before, after, want):
    assert R.losses(before, after, R.Spec(fixture())) == want


@pytest.mark.parametrize("squeeze, spots, want", [
    (2.0, [0.01, 0.01, 0.07, 0.01, 0.07], []),
    (2.0, [0.01, 0.07, 0.01, 0.01, 0.01], ["spots"]),
    (2.0, [0.01, 0.01, 0.01, 0.01, 0.08], ["spots"]),
    (1.0, [0.01, 0.01, 0.07, 0.01, 0.01], ["spots"]),
])
def test_losses_hold_each_spot_to_the_limit_at_its_field(squeeze, spots, want):
    spec = R.Spec(fixture())
    spec.squeeze = squeeze
    before = dict(report(), squeeze=squeeze, spots=[0.01] * 5)
    assert R.losses(before, dict(before, spots=spots), spec) == want


def test_every_solve_logs_its_evaluations_stop_reason_and_terms(capsys):
    lens, variables = panchro()
    spec = R.Spec(fixture(maxEvaluations=2))
    R.optimise(lens, spec, variables)
    line = capsys.readouterr().err.splitlines()[0]
    assert line.startswith("shape phase, stage 0: ")
    for text in (" of 2 evaluations", "stopped: ", "cost ", "spot "):
        assert text in line


def test_term_costs_add_up():
    spec = R.Spec(fixture())
    r, facts = R.evaluate(T.load(FINISHED), spec)
    assert sum(facts["costs"].values()) == pytest.approx(0.5 * float((r ** 2).sum()))
    assert set(facts["costs"]) == set(R.DEFAULT_WEIGHTS)
