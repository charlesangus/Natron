/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Pyro/PyroDissipate.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kDefaultRowCount = 2;
constexpr double kDefaultRate = 0.1;
constexpr double kDefaultCoolingRate = 0.5;
constexpr double kDefaultColorDissipation = 0.;
constexpr double kDefaultAlpha = 0.;
constexpr bool kDefaultOnlyDissipateAlpha = true;
constexpr double kDefaultSubtractionRate = 0.1;
constexpr double kDefaultLifespan = 10.;
constexpr double kDefaultHalfLife = 5.;
constexpr double kDefaultGoalValue = 0.;
constexpr double kDefaultGoalTolerance = 0.001;
constexpr double kDefaultMaximumLimit = 1.;

// Indexed by the Mode choice.
constexpr PyroDissipateMode kModes[] = {
    PyroDissipateMode::eDissipationRate,
    PyroDissipateMode::eSubtractionRate,
    PyroDissipateMode::eLifespan,
    PyroDissipateMode::eHalfLife,
};
constexpr const char* kModeStems[] = {
    kPyroDissipateFieldDissipationRate,
    kPyroDissipateFieldSubtractionRate,
    kPyroDissipateFieldLifespan,
    kPyroDissipateFieldHalfLife,
};
constexpr int kModeCount = 4;

std::string
rowDefaultField(int block)
{
    switch (block) {
    case 1:
        return kPyroDensityField;
    case 2:
        return kPyroTemperatureField;
    default:
        return std::string();
    }
}

double
rowDefaultRate(int block)
{
    return (block == 2) ? kDefaultCoolingRate : kDefaultRate;
}

std::string
firstName(const std::string& names)
{
    const std::vector<std::string> split = pyroSplitNames(names);

    return split.empty() ? std::string() : split.front();
}

void
addIdentityRamp(KnobParametric& ramp)
{
    ramp.setParametricRange(0., 1.);
    ramp.setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
    for (const double key : { 0., 1. }) {
        StatusEnum stat = ramp.addControlPoint(eValueChangedReasonPluginEdited, 0, key, key, eKeyframeTypeLinear);
        Q_UNUSED(stat);
    }
    ramp.setDefaultCurvesFromCurves();
}

PyroRemapSettings
readRemap(const KnobDoublePtr& range,
          const KnobBoolPtr& remap,
          const KnobParametricPtr& ramp,
          double time,
          ViewSpec view)
{
    PyroRemapSettings s;
    if (range) {
        s.range[0] = range->getValueAtTime(time, 0, view);
        s.range[1] = range->getValueAtTime(time, 1, view);
    }
    s.remap = remap && remap->getValueAtTime(time, 0, view);
    if (ramp) {
        const CurveSnapshot curve(ramp->getParametricCurve(0));
        s.ramp.resize(kPyroControlRampSamples);
        for (int i = 0; i < kPyroControlRampSamples; ++i) {
            s.ramp[static_cast<std::size_t>(i)] = (float)curve.valueAt((double)i / (double)(kPyroControlRampSamples - 1));
        }
    }

    return s;
}

void
appendNote(std::string& note,
           const std::string& part)
{
    if (part.empty()) {
        return;
    }
    if (!note.empty()) {
        note += "; ";
    }
    note += part;
}

/*
 * The listed fields the solve holds, each typed as it holds it. The engine pass adds a field it
 * lacks, but a dissipation must never create what it was only asked to fade, so missing ones are
 * dropped here and named in @p missing. A row's goal follows the type too: entry i of @p vectorGoals
 * replaces the target of listed field i when the solve holds it as a vector.
 */
PyroDissipateSettings
heldFields(const SparseTileField& field,
           const PyroDissipateSettings& listed,
           const std::vector<SparseTileVec3f>& vectorGoals,
           std::vector<std::string>* missing)
{
    PyroDissipateSettings held = listed;
    held.fields.clear();
    for (std::size_t i = 0; i < listed.fields.size(); ++i) {
        PyroDissipateField f = listed.fields[i];
        if (field.scalarFieldIndex(f.name) >= 0) {
            f.type = PyroResidentField::Type::eScalar;
        } else if (field.vectorFieldIndex(f.name) >= 0) {
            f.type = PyroResidentField::Type::eVector;
            if (i < vectorGoals.size()) {
                f.target = vectorGoals[i];
            }
        } else {
            if (missing && (std::find(missing->begin(), missing->end(), f.name) == missing->end())) {
                missing->push_back(f.name);
            }
            continue;
        }
        held.fields.push_back(std::move(f));
    }

    return held;
}

class DissipateFieldsStep
    : public PyroMicrosolverStep {
public:
    explicit DissipateFieldsStep(PyroDissipateNodeSettings settings)
        : _settings(std::move(settings))
    {
        pyroValidateDissipate(_settings.fields);
        pyroValidateDissipate(_settings.color);
    }

    std::string note(const SparseTileField& field) const override
    {
        std::vector<std::string> missing;
        std::string note;
        for (const PyroDissipateSettings* listed : { &_settings.fields, &_settings.color }) {
            appendNote(note, pyroDissipateNote(field, heldFields(field, *listed, goalsOf(listed), &missing)));
        }
        for (const std::string& name : missing) {
            appendNote(note, "there is no " + name + " field, so it is left alone");
        }

        return note;
    }

    bool gpuRuns(std::string* /*why*/) const override
    {
        return true;
    }

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& sub) const override
    {
        for (const PyroDissipateSettings* listed : { &_settings.fields, &_settings.color }) {
            const PyroDissipateSettings held = heldFields(field, *listed, goalsOf(listed), nullptr);
            if (!held.fields.empty()) {
                (void)pyroApplyDissipate(field, sub.dt, held);
            }
        }
    }

#ifdef NATRON_HAVE_GPU
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& sub) const override
    {
        for (const PyroDissipateSettings* listed : { &_settings.fields, &_settings.color }) {
            const PyroDissipateSettings held = heldFields(field, *listed, goalsOf(listed), nullptr);
            if (held.fields.empty()) {
                continue;
            }
            const gpu::GpuStatus status = pyroApplyDissipateGpu(recorder.context(), field, device, sub.dt, held);
            if (!status) {
                return status;
            }
        }

        return gpu::GpuStatus();
    }
#endif

private:
    const std::vector<SparseTileVec3f>& goalsOf(const PyroDissipateSettings* listed) const
    {
        static const std::vector<SparseTileVec3f> none;

        return (listed == &_settings.fields) ? _settings.vectorGoals : none;
    }

    PyroDissipateNodeSettings _settings;
};

} // anonymous namespace

PyroDissipate::PyroDissipate(NodePtr node)
    : PyroMicrosolverNode(node)
    , _rows(rowSpec())
{
}

PyroDissipate::~PyroDissipate()
{
}

const NodeSpec*
PyroDissipate::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

RepeatedBlockSpec
PyroDissipate::rowSpec()
{
    using Type = RepeatedKnobSpec::Type;
    const PyroControlSettings control;

    RepeatedBlockSpec spec;
    spec.countName = kPyroDissipateParamFieldsToDissipate;
    spec.countLabel = tr("Fields To Dissipate").toStdString();
    spec.countHint = tr("How many fields this node dissipates, each with its own mode, goal, limits and control fields.").toStdString();
    spec.countDefault = kDefaultRowCount;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = kPyroDissipateFieldGroup;
    spec.groupLabel = tr("Dissipate").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec field;
    field.type = Type::String;
    field.stem = kPyroDissipateFieldName;
    field.label = tr("Field").toStdString();
    field.hint = tr("The scalar or vector field to dissipate; a vector field dissipates each component. Several names, "
                    "separated by spaces, dissipate each of them with the row's settings. A field the solve does not hold "
                    "is left alone, never created, and named in the PyroSolver's message. An empty name skips the row.")
                     .toStdString();
    field.animates = false;
    field.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobStringPtr k = std::dynamic_pointer_cast<KnobString>(knob)) {
            k->setDefaultValue(rowDefaultField(block));
        }
    };
    spec.knobs.push_back(field);

    RepeatedKnobSpec mode;
    mode.type = Type::Choice;
    mode.stem = kPyroDissipateFieldMode;
    mode.label = tr("Mode").toStdString();
    mode.hint = tr("How the field moves toward Goal Value. Dissipation Rate closes a share of the gap per second, Subtraction "
                   "Rate moves a fixed amount per second, Lifespan moves 1 per Lifespan seconds and Half-Life halves the gap "
                   "every Half-Life seconds. Each mode shows its own control.")
                    .toStdString();
    mode.choices = {
        ChoiceOption("dissipationRate", tr("Dissipation Rate").toStdString(),
                     tr("Closes Dissipation Rate of the gap to the goal per second.").toStdString()),
        ChoiceOption("subtractionRate", tr("Subtraction Rate").toStdString(),
                     tr("Moves Subtraction Rate toward the goal per second, stopping at it.").toStdString()),
        ChoiceOption("lifespan", tr("Lifespan").toStdString(),
                     tr("Moves 1 / Lifespan toward the goal per second, so a value of 1 reaches it in Lifespan seconds.")
                         .toStdString()),
        ChoiceOption("halfLife", tr("Half-Life").toStdString(),
                     tr("Halves the gap to the goal every Half-Life seconds.").toStdString()),
    };
    mode.defaults = { 0. };
    mode.animates = false;
    spec.knobs.push_back(mode);

    RepeatedKnobSpec rate;
    rate.type = Type::Double;
    rate.stem = kPyroDissipateFieldDissipationRate;
    rate.label = tr("Dissipation Rate").toStdString();
    rate.hint = tr("The share of the gap to Goal Value closed per second: 0.1 leaves 90% of it after one second, whatever "
                   "the substeps. 1 or more reaches the goal at once.")
                    .toStdString();
    rate.defaults = { kDefaultRate };
    rate.minimum = 0.;
    rate.displayMinimum = 0.;
    rate.displayMaximum = 1.;
    rate.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobDoublePtr k = std::dynamic_pointer_cast<KnobDouble>(knob)) {
            k->setDefaultValue(rowDefaultRate(block));
        }
    };
    spec.knobs.push_back(rate);

    RepeatedKnobSpec subtract;
    subtract.type = Type::Double;
    subtract.stem = kPyroDissipateFieldSubtractionRate;
    subtract.label = tr("Subtraction Rate").toStdString();
    subtract.hint = tr("How far the field moves toward Goal Value per second, from above or below; it stops at the goal.")
                        .toStdString();
    subtract.defaults = { kDefaultSubtractionRate };
    subtract.minimum = 0.;
    subtract.displayMinimum = 0.;
    subtract.displayMaximum = 1.;
    spec.knobs.push_back(subtract);

    RepeatedKnobSpec lifespan;
    lifespan.type = Type::Double;
    lifespan.stem = kPyroDissipateFieldLifespan;
    lifespan.label = tr("Lifespan").toStdString();
    lifespan.hint = tr("The seconds a value 1 away from Goal Value takes to reach it, moving at a constant speed. 0 reaches "
                       "the goal at once.")
                        .toStdString();
    lifespan.defaults = { kDefaultLifespan };
    lifespan.minimum = 0.;
    lifespan.displayMinimum = 0.;
    lifespan.displayMaximum = 20.;
    spec.knobs.push_back(lifespan);

    RepeatedKnobSpec halfLife;
    halfLife.type = Type::Double;
    halfLife.stem = kPyroDissipateFieldHalfLife;
    halfLife.label = tr("Half Life").toStdString();
    halfLife.hint = tr("The seconds in which the gap to Goal Value halves, whatever the substeps. 0 reaches the goal at once.")
                        .toStdString();
    halfLife.defaults = { kDefaultHalfLife };
    halfLife.minimum = 0.;
    halfLife.displayMinimum = 0.;
    halfLife.displayMaximum = 20.;
    spec.knobs.push_back(halfLife);

    RepeatedKnobSpec goal;
    goal.type = Type::Double;
    goal.stem = kPyroDissipateFieldGoalValue;
    goal.label = tr("Goal Value").toStdString();
    goal.hint = tr("The value a scalar field moves toward.").toStdString();
    goal.defaults = { kDefaultGoalValue };
    goal.displayMinimum = 0.;
    goal.displayMaximum = 1.;
    spec.knobs.push_back(goal);

    RepeatedKnobSpec goalColor;
    goalColor.type = Type::Color;
    goalColor.stem = kPyroDissipateFieldGoalColor;
    goalColor.label = tr("Goal Color").toStdString();
    goalColor.hint = tr("The value a vector field, such as Cd, moves toward, one component each. Goal Value applies to "
                        "scalar fields only.")
                         .toStdString();
    goalColor.dimension = 3;
    goalColor.defaults = { 0., 0., 0. };
    spec.knobs.push_back(goalColor);

    RepeatedKnobSpec useTolerance;
    useTolerance.type = Type::Bool;
    useTolerance.stem = kPyroDissipateFieldUseGoalTolerance;
    useTolerance.label = tr("Use Goal Tolerance").toStdString();
    useTolerance.hint = tr("Snaps a value to the goal once it is within Goal Tolerance of it, so the field ends instead of "
                           "approaching the goal forever.")
                            .toStdString();
    useTolerance.defaults = { 0. };
    useTolerance.animates = false;
    spec.knobs.push_back(useTolerance);

    RepeatedKnobSpec tolerance;
    tolerance.type = Type::Double;
    tolerance.stem = kPyroDissipateFieldGoalTolerance;
    tolerance.label = tr("Goal Tolerance").toStdString();
    tolerance.hint = tr("How close to the goal, after dissipating, a value snaps to it.").toStdString();
    tolerance.defaults = { kDefaultGoalTolerance };
    tolerance.minimum = 0.;
    tolerance.displayMinimum = 0.;
    tolerance.displayMaximum = 0.1;
    spec.knobs.push_back(tolerance);

    RepeatedKnobSpec useMax;
    useMax.type = Type::Bool;
    useMax.stem = kPyroDissipateFieldUseMaximumLimit;
    useMax.label = tr("Use Maximum Limit").toStdString();
    useMax.hint = tr("Caps each value, and each component of a vector field, at Maximum Limit after dissipating, even where "
                     "the rate is 0.")
                      .toStdString();
    useMax.defaults = { 0. };
    useMax.animates = false;
    spec.knobs.push_back(useMax);

    RepeatedKnobSpec max;
    max.type = Type::Double;
    max.stem = kPyroDissipateFieldMaximumLimit;
    max.label = tr("Maximum Limit").toStdString();
    max.hint = tr("The largest value the field keeps.").toStdString();
    max.defaults = { kDefaultMaximumLimit };
    max.displayMinimum = 0.;
    max.displayMaximum = 10.;
    spec.knobs.push_back(max);

    RepeatedKnobSpec use;
    use.type = Type::Bool;
    use.stem = kPyroDissipateFieldUseControlField;
    use.label = tr("Use Control Field").toStdString();
    use.hint = tr("Scales the mode's rate in each voxel by Control Field, mapped from Control Range and, when Remap Control Field "
                  "is on, passed through Control Ramp.")
                   .toStdString();
    use.defaults = { control.use ? 1. : 0. };
    use.animates = false;
    spec.knobs.push_back(use);

    RepeatedKnobSpec controlField;
    controlField.type = Type::String;
    controlField.stem = kPyroDissipateFieldControlField;
    controlField.label = tr("Control Field").toStdString();
    controlField.hint = tr("The scalar field that scales the mode's rate. A field the solve does not hold leaves the rate at full "
                           "strength, and the PyroSolver's message says so.")
                            .toStdString();
    controlField.defaultString = control.field;
    controlField.animates = false;
    spec.knobs.push_back(controlField);

    RepeatedKnobSpec range;
    range.type = Type::Double;
    range.stem = kPyroDissipateFieldControlRange;
    range.label = tr("Control Range").toStdString();
    range.hint = tr("The values of Control Field mapped to 0 and 1; values outside are clamped. With both equal, values "
                    "from the first one up map to 1 and the rest to 0.")
                     .toStdString();
    range.dimension = 2;
    range.defaults = { control.remap.range[0], control.remap.range[1] };
    spec.knobs.push_back(range);

    RepeatedKnobSpec compute;
    compute.type = Type::Button;
    compute.stem = kPyroDissipateFieldComputeControlRange;
    compute.label = tr("Compute Control Range").toStdString();
    compute.hint = tr("Sets Control Range to the smallest and largest value of Control Field in the last frame solved and "
                      "held in memory by the PyroSolver this node's chain feeds.")
                       .toStdString();
    spec.knobs.push_back(compute);

    RepeatedKnobSpec remap;
    remap.type = Type::Bool;
    remap.stem = kPyroDissipateFieldRemapControlField;
    remap.label = tr("Remap Control Field").toStdString();
    remap.hint = tr("Passes Control Field, once mapped from Control Range, through Control Ramp. Off uses the mapped "
                    "value as it is.")
                     .toStdString();
    remap.defaults = { control.remap.remap ? 1. : 0. };
    remap.animates = false;
    spec.knobs.push_back(remap);

    RepeatedKnobSpec ramp;
    ramp.type = Type::Parametric;
    ramp.stem = kPyroDissipateFieldControlRamp;
    ramp.label = tr("Control Ramp").toStdString();
    ramp.hint = tr("The share of the mode's rate a voxel gets, by its Control Field value mapped from Control Range.").toStdString();
    ramp.configure = [](const KnobIPtr& knob, int /*block*/) {
        if (const KnobParametricPtr k = std::dynamic_pointer_cast<KnobParametric>(knob)) {
            addIdentityRamp(*k);
        }
    };
    spec.knobs.push_back(ramp);

    for (const RepeatedKnobSpec& bound : pyroBoundKnobSpecs(tr("the mode's rate").toStdString())) {
        spec.knobs.push_back(bound);
    }

    return spec;
} // PyroDissipate::rowSpec

void
PyroDissipate::initializeKnobs()
{
    const PyroDissipateSettings defaults;
    const PyroControlSettings control;
    const KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    (void)_rows.create(this, page);

    _clampBelow = geoAddBoolKnob(this, page, tr("Clamp Below").toStdString(), kPyroDissipateParamClampBelow,
                                 tr("After dissipating, zeroes density wherever it is below Clamp Threshold, so thin "
                                    "wisps end instead of lingering. Other fields, such as temperature, which may be "
                                    "negative, are never clamped.")
                                     .toStdString(),
                                 defaults.clampBelow);
    _clampThreshold = geoAddDoubleKnob(this, page, tr("Clamp Threshold").toStdString(), kPyroDissipateParamClampThreshold,
                                       tr("The value below which Clamp Below zeroes density.").toStdString(),
                                       defaults.clampThreshold, 0., 0.1);

    KnobColorPtr color = AppManager::createKnob<KnobColor>(this, tr("Default Color").toStdString(), 3);
    color->setName(kPyroDissipateParamDefaultColor);
    color->setHintToolTip(tr("The colour Cd fades toward while Only Dissipate Alpha is off.").toStdString());
    for (int d = 0; d < 3; ++d) {
        color->setDefaultValue(1., d);
    }
    page->addKnob(color);
    _defaultColor = color;
    _defaultAlpha = geoAddDoubleKnob(this, page, tr("Default Alpha").toStdString(), kPyroDissipateParamDefaultAlpha,
                                     tr("The value alpha fades toward.").toStdString(), kDefaultAlpha, 0., 1.);
    _colorDissipation = geoAddDoubleKnob(this, page, tr("Color Dissipation").toStdString(), kPyroDissipateParamColorDissipation,
                                         tr("The share of the gap to Default Alpha, and to Default Color, closed per second. "
                                            "0 leaves Cd and alpha as they are. A Cd or alpha field the solve does not "
                                            "hold is left alone.")
                                             .toStdString(),
                                         kDefaultColorDissipation, 0., 1.);
    _onlyDissipateAlpha = geoAddBoolKnob(this, page, tr("Only Dissipate Alpha").toStdString(), kPyroDissipateParamOnlyDissipateAlpha,
                                         tr("Fades alpha only, leaving Cd as it is.").toStdString(), kDefaultOnlyDissipateAlpha);
    _colorControlField = geoAddStringKnob(this, page, tr("Color Control Field").toStdString(), kPyroDissipateParamColorControlField,
                                          tr("The scalar field that scales Color Dissipation while Remap Color Control Field is "
                                             "on. A field the solve does not hold leaves the rate at full strength.")
                                              .toStdString(),
                                          control.field);

    KnobDoublePtr range = AppManager::createKnob<KnobDouble>(this, tr("Color Control Range").toStdString(), 2);
    range->setName(kPyroDissipateParamColorControlRange);
    for (int d = 0; d < 2; ++d) {
        range->setDisplayMinimum(0., d);
        range->setDisplayMaximum(10., d);
    }
    range->setHintToolTip(tr("The values of Color Control Field mapped to 0 and 1; values outside are clamped.").toStdString());
    range->setDefaultValue(control.remap.range[0], 0);
    range->setDefaultValue(control.remap.range[1], 1);
    page->addKnob(range);
    _colorControlRange = range;

    KnobButtonPtr compute = createKnob<KnobButton>(tr("Compute Color Control Range").toStdString());
    compute->setName(kPyroDissipateParamComputeColorControlRange);
    compute->setHashExempt(true);
    compute->setHintToolTip(tr("Sets Color Control Range to the smallest and largest value of Color Control Field in the "
                               "last frame solved and held in memory by the PyroSolver this node's chain feeds.")
                                .toStdString());
    page->addKnob(compute);
    _computeColorControlRange = compute;

    _remapColorControlField = geoAddBoolKnob(this, page, tr("Remap Color Control Field").toStdString(),
                                             kPyroDissipateParamRemapColorControlField,
                                             tr("Scales Color Dissipation by Color Control Field mapped through Color Control "
                                                "Range and Color Control Field Ramp. Off fades everywhere at the full rate.")
                                                 .toStdString(),
                                             control.remap.remap);

    KnobParametricPtr ramp = createKnob<KnobParametric>(tr("Color Control Field Ramp").toStdString(), 1);
    ramp->setName(kPyroDissipateParamColorControlFieldRamp);
    ramp->setHintToolTip(tr("The share of Color Dissipation a voxel gets, by its Color Control Field value mapped from "
                            "Color Control Range.")
                             .toStdString());
    addIdentityRamp(*ramp);
    page->addKnob(ramp);
    _colorControlFieldRamp = ramp;
} // PyroDissipate::initializeKnobs

PyroDissipateNodeSettings
PyroDissipate::readSettings(double time,
                            ViewIdx view) const
{
    PyroDissipateNodeSettings s;
    const int rows = _rows.getBlockCount();
    for (int block = 1; block <= rows; ++block) {
        const KnobStringPtr name = _rows.getKnob<KnobString>(block, kPyroDissipateFieldName);
        const std::vector<std::string> names = pyroSplitNames(name ? name->getValueAtTime(time, 0, view) : std::string());
        if (names.empty()) {
            continue;
        }
        PyroDissipateField f;
        const int mode = rowMode(block, time, view);
        const KnobDoublePtr amount = _rows.getKnob<KnobDouble>(block, kModeStems[mode]);
        pyroResolveDissipateMode(f, kModes[mode], amount ? amount->getValueAtTime(time, 0, view) : 0.);
        if (const KnobDoublePtr goal = _rows.getKnob<KnobDouble>(block, kPyroDissipateFieldGoalValue)) {
            const float g = (float)goal->getValueAtTime(time, 0, view);
            f.target = { g, g, g };
        }
        SparseTileVec3f goalColor = { 0.f, 0.f, 0.f };
        if (const KnobColorPtr color = _rows.getKnob<KnobColor>(block, kPyroDissipateFieldGoalColor)) {
            for (int d = 0; d < 3; ++d) {
                goalColor[static_cast<std::size_t>(d)] = (float)color->getValueAtTime(time, d, view);
            }
        }
        const KnobBoolPtr useTolerance = _rows.getKnob<KnobBool>(block, kPyroDissipateFieldUseGoalTolerance);
        f.useTolerance = useTolerance && useTolerance->getValueAtTime(time, 0, view);
        if (const KnobDoublePtr tolerance = _rows.getKnob<KnobDouble>(block, kPyroDissipateFieldGoalTolerance)) {
            f.tolerance = tolerance->getValueAtTime(time, 0, view);
        }
        const KnobBoolPtr useMax = _rows.getKnob<KnobBool>(block, kPyroDissipateFieldUseMaximumLimit);
        f.useMax = useMax && useMax->getValueAtTime(time, 0, view);
        if (const KnobDoublePtr max = _rows.getKnob<KnobDouble>(block, kPyroDissipateFieldMaximumLimit)) {
            f.max = max->getValueAtTime(time, 0, view);
        }
        f.bound = pyroReadBound([this, block](const char* stem) { return _rows.getKnob(block, stem); }, time, view);
        const KnobBoolPtr use = _rows.getKnob<KnobBool>(block, kPyroDissipateFieldUseControlField);
        if (use && use->getValueAtTime(time, 0, view)) {
            const KnobStringPtr control = _rows.getKnob<KnobString>(block, kPyroDissipateFieldControlField);
            f.control = firstName(control ? control->getValueAtTime(time, 0, view) : std::string());
            f.controlRemap = readRemap(_rows.getKnob<KnobDouble>(block, kPyroDissipateFieldControlRange),
                                       _rows.getKnob<KnobBool>(block, kPyroDissipateFieldRemapControlField),
                                       _rows.getKnob<KnobParametric>(block, kPyroDissipateFieldControlRamp), time, view);
        }
        for (const std::string& n : names) {
            f.name = n;
            f.clamp = (n == kPyroDensityField);
            s.fields.fields.push_back(f);
            s.vectorGoals.push_back(goalColor);
        }
    }
    s.fields.clampBelow = geoKnobValueAt<bool>(_clampBelow, s.fields.clampBelow, time, view);
    s.fields.clampThreshold = geoKnobValueAt<double>(_clampThreshold, s.fields.clampThreshold, time, view);

    const double colorRate = geoKnobValueAt<double>(_colorDissipation, kDefaultColorDissipation, time, view);
    if (colorRate != 0.) {
        std::string control;
        PyroRemapSettings remap;
        if (geoKnobValueAt<bool>(_remapColorControlField, false, time, view)) {
            control = firstName(geoKnobValueAt<std::string>(_colorControlField, std::string(), time, view));
            remap = readRemap(_colorControlRange.lock(), _remapColorControlField.lock(), _colorControlFieldRamp.lock(), time, view);
        }
        const float alpha = (float)geoKnobValueAt<double>(_defaultAlpha, kDefaultAlpha, time, view);
        PyroDissipateField a;
        a.name = kPyroDissipateAlphaField;
        a.amount = colorRate;
        a.target = { alpha, alpha, alpha };
        a.control = control;
        a.controlRemap = remap;
        s.color.fields.push_back(a);
        if (!geoKnobValueAt<bool>(_onlyDissipateAlpha, kDefaultOnlyDissipateAlpha, time, view)) {
            PyroDissipateField cd;
            cd.name = kPyroDissipateColorField;
            cd.type = PyroResidentField::Type::eVector;
            cd.amount = colorRate;
            for (int d = 0; d < 3; ++d) {
                cd.target[static_cast<std::size_t>(d)] = (float)geoKnobValueAt<double>(_defaultColor, 1., time, view, d);
            }
            cd.control = control;
            cd.controlRemap = remap;
            s.color.fields.push_back(cd);
        }
    }

    return s;
} // PyroDissipate::readSettings

PyroMicrosolverStepConstPtr
PyroDissipate::makeDissipateStep(const PyroDissipateNodeSettings& settings)
{
    if (settings.fields.fields.empty() && settings.color.fields.empty()) {
        return PyroMicrosolverStepConstPtr();
    }

    return std::make_shared<DissipateFieldsStep>(settings);
}

PyroMicrosolverStepConstPtr
PyroDissipate::makeStep(double substepTime,
                        ViewIdx view,
                        const PyroMicrosolverInputs& /*inputs*/) const
{
    return makeDissipateStep(readSettings(substepTime, view));
}

void
PyroDissipate::refreshRowKnobs(int block)
{
    const KnobBoolPtr use = _rows.getKnob<KnobBool>(block, kPyroDissipateFieldUseControlField);
    const KnobBoolPtr remap = _rows.getKnob<KnobBool>(block, kPyroDissipateFieldRemapControlField);
    const bool controlled = use && use->getValue();
    const bool remapped = controlled && remap && remap->getValue();
    for (const char* stem : { kPyroDissipateFieldControlField, kPyroDissipateFieldControlRange,
                              kPyroDissipateFieldComputeControlRange, kPyroDissipateFieldRemapControlField }) {
        if (const KnobIPtr knob = _rows.getKnob(block, stem)) {
            knob->setAllDimensionsEnabled(controlled);
        }
    }
    if (const KnobIPtr ramp = _rows.getKnob(block, kPyroDissipateFieldControlRamp)) {
        ramp->setAllDimensionsEnabled(remapped);
    }

    const int mode = rowMode(block, 0., ViewIdx(0));
    for (int m = 0; m < kModeCount; ++m) {
        if (const KnobIPtr knob = _rows.getKnob(block, kModeStems[m])) {
            knob->setSecret(m != mode);
        }
    }
    const std::pair<const char*, const char*> toggles[] = {
        { kPyroDissipateFieldUseGoalTolerance, kPyroDissipateFieldGoalTolerance },
        { kPyroDissipateFieldUseMaximumLimit, kPyroDissipateFieldMaximumLimit },
    };
    for (const std::pair<const char*, const char*>& t : toggles) {
        const KnobBoolPtr on = _rows.getKnob<KnobBool>(block, t.first);
        if (const KnobIPtr knob = _rows.getKnob(block, t.second)) {
            knob->setAllDimensionsEnabled(on && on->getValue());
        }
    }
    pyroRefreshBoundKnobs([this, block](const char* stem) { return _rows.getKnob(block, stem); });
}

int
PyroDissipate::rowMode(int block,
                       double time,
                       ViewIdx view) const
{
    const KnobChoicePtr mode = _rows.getKnob<KnobChoice>(block, kPyroDissipateFieldMode);

    return mode ? std::clamp(mode->getValueAtTime(time, 0, view), 0, kModeCount - 1) : 0;
}

void
PyroDissipate::refreshEnabledKnobs()
{
    for (int block = 1; block <= _rows.getBlockCount(); ++block) {
        refreshRowKnobs(block);
    }
    const KnobBoolPtr clamp = _clampBelow.lock();
    setKnobEnabled(_clampThreshold, clamp && clamp->getValue());
    const KnobBoolPtr onlyAlpha = _onlyDissipateAlpha.lock();
    setKnobEnabled(_defaultColor, !(onlyAlpha && onlyAlpha->getValue()));
    const KnobBoolPtr remap = _remapColorControlField.lock();
    const bool controlled = remap && remap->getValue();
    setKnobEnabled(_colorControlField, controlled);
    setKnobEnabled(_colorControlRange, controlled);
    setKnobEnabled(_computeColorControlRange, controlled);
    setKnobEnabled(_colorControlFieldRamp, controlled);
}

bool
PyroDissipate::knobChanged(KnobI* k,
                           ValueChangedReasonEnum /*reason*/,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    if (_rows.onKnobChanged(k)) {
        refreshEnabledKnobs();

        return true;
    }
    const std::string noSolver = tr("Compute Control Range needs a PyroSolver downstream of this node, on whose solved frame "
                                    "held in memory it reads the control field: connect the chain to a Forces input and solve "
                                    "a frame first.")
                                     .toStdString();
    if (const int block = _rows.blockOfKnob(k)) {
        const KnobButtonPtr button = _rows.getKnob<KnobButton>(block, kPyroDissipateFieldComputeControlRange);
        if (button && (k == button.get())) {
            computeRangeOnDownstreamSolver(_rows.getKnob<KnobString>(block, kPyroDissipateFieldControlField),
                                           _rows.getKnob<KnobDouble>(block, kPyroDissipateFieldControlRange), button, noSolver);

            return true;
        }
        for (const char* stem : { kPyroDissipateFieldUseControlField, kPyroDissipateFieldRemapControlField, kPyroDissipateFieldMode,
                                  kPyroDissipateFieldUseGoalTolerance, kPyroDissipateFieldUseMaximumLimit,
                                  kPyroBoundParamUseBoundControl }) {
            const KnobIPtr toggle = _rows.getKnob(block, stem);
            if (toggle && (k == toggle.get())) {
                refreshRowKnobs(block);

                return true;
            }
        }

        return false;
    }
    const KnobButtonPtr colorButton = _computeColorControlRange.lock();
    if (colorButton && (k == colorButton.get())) {
        computeRangeOnDownstreamSolver(_colorControlField, _colorControlRange, _computeColorControlRange, noSolver);

        return true;
    }
    const KnobIPtr refreshing[] = { _clampBelow.lock(), _onlyDissipateAlpha.lock(), _remapColorControlField.lock() };
    for (const KnobIPtr& knob : refreshing) {
        if (knob && (k == knob.get())) {
            refreshEnabledKnobs();

            return true;
        }
    }

    return false;
} // PyroDissipate::knobChanged

void
PyroDissipate::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _rows.onKnobsAboutToBeLoaded(serialization);
}

void
PyroDissipate::onKnobsLoaded()
{
    _rows.onKnobsLoaded();
    refreshEnabledKnobs();
}

// A new node loads no knobs, so its enabled states come from the defaults here.
void
PyroDissipate::onEffectCreated(bool /*mayCreateFileDialog*/,
                               const CreateNodeArgs& /*args*/)
{
    refreshEnabledKnobs();
}

NATRON_NAMESPACE_EXIT
