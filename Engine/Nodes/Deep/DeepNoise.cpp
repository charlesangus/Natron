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

#include "DeepNoise.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Generator/NoiseCore.h"
#include "Engine/Nodes/NonTrappingMath.h"

NATRON_NAMESPACE_ENTER

namespace DeepNoiseMath {
namespace {
    int
    coreNoiseType(DeepNoiseTypeEnum type)
    {
        switch (type) {
        case eDeepNoiseTypeCellular:
            return NoiseCore::kNoiseTypeCellular;
        case eDeepNoiseTypeCubic:
            return NoiseCore::kNoiseTypeCubic;
        case eDeepNoiseTypePerlin:
            return NoiseCore::kNoiseTypePerlin;
        case eDeepNoiseTypeValue:
            return NoiseCore::kNoiseTypeValue;
        case eDeepNoiseTypeSimplex:
        default:
            return NoiseCore::kNoiseTypeSimplex;
        }
    }

    int
    coreFractal(DeepNoiseFractalTypeEnum type)
    {
        switch (type) {
        case eDeepNoiseFractalTypeBillow:
            return NoiseCore::kNoiseFractalBillow;
        case eDeepNoiseFractalTypeRigidMulti:
            return NoiseCore::kNoiseFractalRidged;
        case eDeepNoiseFractalTypeFBM:
        default:
            return NoiseCore::kNoiseFractalFBm;
        }
    }

    int
    coreMetric(DeepNoiseDistanceFunctionEnum function)
    {
        switch (function) {
        case eDeepNoiseDistanceFunctionEuclidean:
            return NoiseCore::kNoiseMetricEuclidean;
        case eDeepNoiseDistanceFunctionManhattan:
            return NoiseCore::kNoiseMetricManhattan;
        case eDeepNoiseDistanceFunctionNatural:
        default:
            return NoiseCore::kNoiseMetricNatural;
        }
    }

    int
    coreCellularOutput(DeepNoiseCellularTypeEnum type)
    {
        switch (type) {
        case eDeepNoiseCellularTypeDistance:
            return NoiseCore::kNoiseCellularF1;
        case eDeepNoiseCellularTypeDistance2:
            return NoiseCore::kNoiseCellularRanked;
        case eDeepNoiseCellularTypeDistance2Add:
            return NoiseCore::kNoiseCellularRankedAdd;
        case eDeepNoiseCellularTypeDistance2Sub:
            return NoiseCore::kNoiseCellularRankedSub;
        case eDeepNoiseCellularTypeDistance2Mul:
            return NoiseCore::kNoiseCellularRankedMul;
        case eDeepNoiseCellularTypeDistance2Div:
            return NoiseCore::kNoiseCellularRankedDiv;
        case eDeepNoiseCellularTypeCellValue:
        default:
            return NoiseCore::kNoiseCellularCellValue;
        }
    }

    // v (fallback when not finite) clamped to [-limit, limit], as a float. Narrowing a double past
    // the float range would overflow, which debug builds trap.
    float
    boundedFloat(double v,
                 double fallback,
                 double limit)
    {
        if (!std::isfinite(v)) {
            v = fallback;
        }

        return (float)(std::max)(-limit, (std::min)(limit, v));
    }

    // v as a lattice cell, modulo 2^32 as the core wraps its cells, and a fraction in [0, 1).
    // Splitting in double keeps the fraction exact far from the origin, where a float position
    // would have none left. False when v is not finite.
    bool
    splitAxis(double v,
              noise4d::NoiseAxis* axis)
    {
        if (!std::isfinite(v)) {
            return false;
        }
        const double k = std::floor(v);
        double cell = std::fmod(k, 4294967296.);
        float f = (float)(v - k);
        // A fraction just under 1 rounds up to it in float.
        if (f >= 1.f) {
            f = 0.f;
            cell += 1.;
        }
        axis->c = (noise4d::uint)(std::int64_t)cell;
        axis->f = f;

        return true;
    }
} // anonymous namespace

struct Field::Implementation {
    NoiseCore::NoiseParams params;
    NoiseCore::NoiseRanks ranks;
    double frequency;
    double evolution;

    Implementation()
        : params(NoiseCore::defaultNoiseParams())
        , ranks(NoiseCore::defaultNoiseRanks())
        , frequency(1.)
        , evolution(0.)
    {
    }
};

Field::Field(const Settings& settings)
    : _imp(new Implementation)
{
    NoiseCore::NoiseParams& prm = _imp->params;
    const bool fractal = (settings.noiseType == eDeepNoiseTypeSimplex) || (settings.noiseType == eDeepNoiseTypePerlin);

    prm.type = coreNoiseType(settings.noiseType);
    prm.fractal = fractal ? coreFractal(settings.fractalType) : NoiseCore::kNoiseFractalNone;
    prm.octaves = (std::max)(1, (std::min)(NoiseCore::kNoiseMaxOctaves, settings.octaves));
    prm.lacunarity = boundedFloat(settings.lacunarity, 2., NoiseCore::kNoiseMaxFrequency);
    prm.gain = boundedFloat(settings.gain, 0.5, NoiseCore::kNoiseMaxAmplitude);
    prm.cellularMetric = coreMetric(settings.distanceFunction);
    prm.cellularOutput = coreCellularOutput(settings.cellularType);
    _imp->ranks.index0 = settings.cellularDistanceIndex0;
    _imp->ranks.index1 = settings.cellularDistanceIndex1;
    _imp->frequency = settings.frequency;
    _imp->evolution = settings.evolution;
}

Field::~Field()
{
}

double
Field::value(const double p[3]) const
{
    const double f = _imp->frequency;
    const double coordinates[4] = { productOrInfinity(p[0], f), productOrInfinity(p[1], f), productOrInfinity(p[2], f), productOrInfinity(_imp->evolution, f) };
    noise4d::NoiseAxis axes[4];

    for (int i = 0; i < 4; ++i) {
        if (!splitAxis(coordinates[i], &axes[i])) {
            return 0.5;
        }
    }
    const float n = NoiseCore::noise4(_imp->params, _imp->ranks, noise4d::coordFromAxes(axes[0], axes[1], axes[2], axes[3]));

    return ((double)n * 0.5) + 0.5;
}
} // namespace DeepNoiseMath

namespace {
class NoiseMatte
    : public DeepMatteSource {
public:
    std::optional<GeoMatrix4> inverse;
    std::unique_ptr<DeepNoiseMath::Field> field;
    DeepGradeMath::Coefficients grade[3];

    NoiseMatte()
        : inverse()
        , field()
    {
    }

    virtual double matte(const double data[3]) const OVERRIDE FINAL
    {
        // A singular selection collapses the field onto a plane or line it cannot be sampled through.
        if (!inverse || !field) {
            return 0.5;
        }
        const std::array<double, 3> local = geoTransformPoint(*inverse, { data[0], data[1], data[2] });
        const double p[3] = { local[0], local[1], local[2] };

        return field->value(p);
    }

    virtual double channelMatte(double matte,
                                int colorIndex) const OVERRIDE FINAL
    {
        const int i = (colorIndex < 0) ? 0 : ((colorIndex > 2) ? 2 : colorIndex);

        return DeepGradeMath::apply(grade[i], matte);
    }
};

KnobChoicePtr
createNoiseChoice(const KnobChoicePtr& knob,
                  const KnobGroupPtr& group,
                  const char* name,
                  const QString& hint,
                  const std::vector<ChoiceOption>& options,
                  int defaultIndex)
{
    knob->setName(name);
    knob->populateChoices(options);
    knob->setDefaultValue(defaultIndex);
    knob->setHintToolTip(hint);
    group->addKnob(knob);

    return knob;
}

KnobDoublePtr
createNoiseDouble(const KnobDoublePtr& knob,
                  const KnobGroupPtr& group,
                  const char* name,
                  const QString& hint,
                  double defaultValue,
                  double displayMin,
                  double displayMax)
{
    knob->setName(name);
    knob->setDefaultValue(defaultValue);
    knob->setDisplayMinimum(displayMin);
    knob->setDisplayMaximum(displayMax);
    knob->setHintToolTip(hint);
    group->addKnob(knob);

    return knob;
}

KnobIntPtr
createNoiseInt(const KnobIntPtr& knob,
               const KnobGroupPtr& group,
               const char* name,
               const QString& hint,
               int defaultValue,
               int minimum,
               int displayMax)
{
    knob->setName(name);
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(minimum);
    knob->setDisplayMinimum(minimum);
    knob->setDisplayMaximum(displayMax);
    knob->setHintToolTip(hint);
    group->addKnob(knob);

    return knob;
}

KnobBoolPtr
createNoiseGradeBool(const KnobBoolPtr& knob,
                     const KnobGroupPtr& group,
                     const char* name,
                     const QString& hint,
                     bool nextOnSameLine)
{
    knob->setName(name);
    knob->setAddNewLine(!nextOnSameLine);
    knob->setDefaultValue(false);
    knob->setHintToolTip(hint);
    group->addKnob(knob);

    return knob;
}

KnobGroupPtr
createNoiseGroup(const KnobGroupPtr& knob,
                 const char* name,
                 const QString& hint)
{
    knob->setName(name);
    knob->setDefaultValue(false);
    knob->setHintToolTip(hint);

    return knob;
}

int
choiceIndexAt(const KnobChoiceWPtr& knob,
              double time,
              int count)
{
    KnobChoicePtr k = knob.lock();
    const int index = k ? k->getValueAtTime(time) : 0;

    return ((index < 0) || (index >= count)) ? 0 : index;
}

double
doubleAt(const KnobDoubleWPtr& knob,
         double time,
         double fallback)
{
    KnobDoublePtr k = knob.lock();

    return k ? k->getValueAtTime(time) : fallback;
}

int
intAt(const KnobIntWPtr& knob,
      double time,
      int fallback)
{
    KnobIntPtr k = knob.lock();

    return k ? k->getValueAtTime(time) : fallback;
}
} // anonymous namespace

DeepNoise::DeepNoise(NodePtr node)
    : DeepMatteOpBase(node)
    , _selection()
    , _noiseType()
    , _noiseEvolution()
    , _fractalType()
    , _frequency()
    , _fractalOctaves()
    , _lacunarity()
    , _fractalGain()
    , _distanceFunction()
    , _cellularType()
    , _cellularDistanceIndex0()
    , _cellularDistanceIndex1()
    , _blackPoint()
    , _whitePoint()
    , _lift()
    , _gain()
    , _multiply()
    , _offset()
    , _gamma()
    , _reverse()
    , _blackClamp()
    , _whiteClamp()
{
}

DeepNoise::~DeepNoise()
{
}

DeepMatteDataSpec
DeepNoise::matteDataSpec() const
{
    DeepMatteDataSpec spec;

    spec.name = kDeepNoiseParamPositionData;
    spec.label = tr("Position Data");
    spec.hint = tr("The layer holding each sample's position: its first three channels are read as X, Y and Z. "
                   "P by default, the layer DeepWorldPosition writes.");
    spec.unpremultName = kDeepNoiseParamUnpremultPositionData;
    spec.unpremultLabel = tr("Unpremult Position Data");
    spec.unpremultHint = tr("Divide the position by each sample's alpha before using it. Deep data stores every channel "
                            "premultiplied, so leave this on unless the renderer wrote its position unpremultiplied.");
    spec.singleChannel = false;
    spec.defaultLayer = "P";
    spec.missingLayerHint = tr("Add a DeepWorldPosition upstream to write each sample's world position into it.");

    return spec;
}

void
DeepNoise::initializeMatteKnobs(const KnobPagePtr& page)
{
    createSelectionKnobs(page, &_selection);

    KnobGroupPtr noise = createNoiseGroup(createKnob<KnobGroup>(tr("Noise")), kDeepNoiseParamNoise,
                                          tr("The kind of noise and its evolution."));
    page->addKnob(noise);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("simplex", tr("Simplex").toStdString(), tr("Smooth gradient noise, layered as a fractal.").toStdString()));
        options.push_back(ChoiceOption("cellular", tr("Cellular").toStdString(), tr("Cell-based pattern noise, shaped by the Cellular controls.").toStdString()));
        options.push_back(ChoiceOption("cubic", tr("Cubic").toStdString(), tr("Interpolated lattice noise, more random than Perlin.").toStdString()));
        options.push_back(ChoiceOption("perlin", tr("Perlin").toStdString(), tr("Classic gradient noise, layered as a fractal.").toStdString()));
        options.push_back(ChoiceOption("value", tr("Value").toStdString(), tr("Smooth blocky noise interpolated from lattice values.").toStdString()));
        _noiseType = createNoiseChoice(createKnob<KnobChoice>(tr("Noise Type")), noise, kDeepNoiseParamNoiseType,
                                       tr("The noise generated. Simplex and Perlin are layered by the Fractal controls; "
                                          "every type evolves through Noise Evolution."),
                                       options, (int)eDeepNoiseTypeSimplex);
    }
    _noiseEvolution = createNoiseDouble(createKnob<KnobDouble>(tr("Noise Evolution")), noise, kDeepNoiseParamNoiseEvolution,
                                        tr("A fourth noise dimension: animate it to evolve the noise over time. At 0 the noise "
                                           "is the plain 3D noise of the position."),
                                        0., 0., 10.);

    KnobGroupPtr fractal = createNoiseGroup(createKnob<KnobGroup>(tr("Fractal")), kDeepNoiseParamFractal,
                                            tr("How the noise is scaled and layered."));
    noise->addKnob(fractal);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("fbm", tr("FBM").toStdString(), tr("Layers summed as they are.").toStdString()));
        options.push_back(ChoiceOption("billow", tr("Billow").toStdString(), tr("Layers folded about zero, giving puffy shapes.").toStdString()));
        options.push_back(ChoiceOption("rigidMulti", tr("Rigid Multi").toStdString(), tr("Layers folded and inverted, giving sharp ridges.").toStdString()));
        _fractalType = createNoiseChoice(createKnob<KnobChoice>(tr("Fractal Type")), fractal, kDeepNoiseParamFractalType,
                                         tr("How the noise layers of Simplex and Perlin noise are combined."),
                                         options, (int)eDeepNoiseFractalTypeFBM);
    }
    _frequency = createNoiseDouble(createKnob<KnobDouble>(tr("Frequency")), fractal, kDeepNoiseParamFrequency,
                                   tr("How fine the noise is: positions and Noise Evolution are multiplied by this. Used by "
                                      "every noise type."),
                                   0.5, 0., 1.);
    _fractalOctaves = createNoiseInt(createKnob<KnobInt>(tr("Fractal Octaves")), fractal, kDeepNoiseParamFractalOctaves,
                                     tr("The number of noise layers in the fractal."),
                                     5, 1, 10);
    _lacunarity = createNoiseDouble(createKnob<KnobDouble>(tr("Lacunarity")), fractal, kDeepNoiseParamLacunarity,
                                    tr("The frequency multiplier from one layer to the next."),
                                    2., 0., 4.);
    _fractalGain = createNoiseDouble(createKnob<KnobDouble>(tr("Fractal Gain")), fractal, kDeepNoiseParamFractalGain,
                                     tr("The strength of each layer relative to the one before."),
                                     0.5, 0., 1.);

    KnobGroupPtr cellular = createNoiseGroup(createKnob<KnobGroup>(tr("Cellular")), kDeepNoiseParamCellular,
                                             tr("The shape of Cellular noise."));
    noise->addKnob(cellular);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("natural", tr("Natural").toStdString(), tr("A blend of Euclidean and Manhattan distance.").toStdString()));
        options.push_back(ChoiceOption("euclidean", tr("Euclidean").toStdString(), tr("Straight-line distance.").toStdString()));
        options.push_back(ChoiceOption("manhattan", tr("Manhattan").toStdString(), tr("The sum of the distances along each axis.").toStdString()));
        _distanceFunction = createNoiseChoice(createKnob<KnobChoice>(tr("Distance Function")), cellular, kDeepNoiseParamDistanceFunction,
                                              tr("The distance used to find the cell a point lies in."),
                                              options, (int)eDeepNoiseDistanceFunctionNatural);
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("cellValue", tr("Cell Value").toStdString(), tr("A random value per cell.").toStdString()));
        options.push_back(ChoiceOption("distance", tr("Distance").toStdString(), tr("The distance to the nearest cell centre.").toStdString()));
        options.push_back(ChoiceOption("distance2", tr("Distance 2").toStdString(), tr("The distance to the cell centre picked by Cellular Distance Index 1.").toStdString()));
        options.push_back(ChoiceOption("distance2Add", tr("Distance 2 Add").toStdString(), tr("The sum of the two indexed distances.").toStdString()));
        options.push_back(ChoiceOption("distance2Sub", tr("Distance 2 Sub").toStdString(), tr("The second indexed distance minus the first.").toStdString()));
        options.push_back(ChoiceOption("distance2Mul", tr("Distance 2 Mul").toStdString(), tr("The product of the two indexed distances.").toStdString()));
        options.push_back(ChoiceOption("distance2Div", tr("Distance 2 Div").toStdString(), tr("The first indexed distance over the second.").toStdString()));
        _cellularType = createNoiseChoice(createKnob<KnobChoice>(tr("Cellular Type")), cellular, kDeepNoiseParamCellularType,
                                          tr("The value Cellular noise returns."),
                                          options, (int)eDeepNoiseCellularTypeCellValue);
    }
    _cellularDistanceIndex0 = createNoiseInt(createKnob<KnobInt>(tr("Cellular Distance Index 0")), cellular, kDeepNoiseParamCellularDistanceIndex0,
                                             tr("Which nearest cell centre, 0 being the nearest, gives the first distance of the "
                                                "Distance 2 types. Held to 0..3."),
                                             0, 0, 3);
    _cellularDistanceIndex1 = createNoiseInt(createKnob<KnobInt>(tr("Cellular Distance Index 1")), cellular, kDeepNoiseParamCellularDistanceIndex1,
                                             tr("Which nearest cell centre gives the second distance of the Distance 2 types. "
                                                "Held to 0..3."),
                                             1, 0, 3);

    KnobGroupPtr grade = createNoiseGroup(createKnob<KnobGroup>(tr("Noise Grade")), kDeepNoiseParamNoiseGrade,
                                          tr("A grade applied to the noise, per output channel, before Operation combines it."));
    page->addKnob(grade);
    _blackPoint = createDeepColorKnob(page, kDeepGradeParamBlackPoint, tr("Black Point"),
                                      tr("The noise value turned into Lift."),
                                      0., -1., 1., eColorKnobRoleOffset);
    _whitePoint = createDeepColorKnob(page, kDeepGradeParamWhitePoint, tr("White Point"),
                                      tr("The noise value turned into Gain."),
                                      1., 0., 4., eColorKnobRoleGain);
    _lift = createDeepColorKnob(page, kDeepGradeParamLift, tr("Lift"),
                                tr("The value Black Point is turned into."),
                                0., -1., 1., eColorKnobRoleOffset);
    _gain = createDeepColorKnob(page, kDeepGradeParamGain, tr("Gain"),
                                tr("The value White Point is turned into."),
                                1., 0., 4., eColorKnobRoleGain);
    _multiply = createDeepColorKnob(page, kDeepGradeParamMultiply, tr("Multiply"),
                                    tr("A constant the result is multiplied by."),
                                    1., 0., 4., eColorKnobRoleGain);
    _offset = createDeepColorKnob(page, kDeepGradeParamOffset, tr("Offset"),
                                  tr("A constant added after Multiply. Unlike Lift it raises black and white alike."),
                                  0., -1., 1., eColorKnobRoleOffset);
    _gamma = createDeepColorKnob(page, kDeepGradeParamGamma, tr("Gamma"),
                                 tr("The result is raised to the power of one over this, last. Values that are not "
                                    "positive are left unchanged."),
                                 1., 0.2, 5., eColorKnobRolePower);
    for (const KnobColorWPtr& k : { _blackPoint, _whitePoint, _lift, _gain, _multiply, _offset, _gamma }) {
        grade->addKnob(k.lock());
    }
    _reverse = createNoiseGradeBool(createKnob<KnobBool>(tr("Reverse")), grade, kDeepGradeParamReverse,
                                    tr("Apply the inverse grade."), true);
    _blackClamp = createNoiseGradeBool(createKnob<KnobBool>(tr("Black Clamp")), grade, kDeepGradeParamBlackClamp,
                                       tr("Set graded values below 0 to 0."), true);
    _whiteClamp = createNoiseGradeBool(createKnob<KnobBool>(tr("White Clamp")), grade, kDeepGradeParamWhiteClamp,
                                       tr("Set graded values above 1 to 1."), false);
} // DeepNoise::initializeMatteKnobs

DeepMatteSourcePtr
DeepNoise::makeMatteSource(double time,
                           ViewIdx /*view*/) const
{
    DeepNoiseMath::Settings settings;

    settings.noiseType = (DeepNoiseTypeEnum)choiceIndexAt(_noiseType, time, 5);
    settings.evolution = doubleAt(_noiseEvolution, time, 0.);
    settings.fractalType = (DeepNoiseFractalTypeEnum)choiceIndexAt(_fractalType, time, 3);
    settings.frequency = doubleAt(_frequency, time, 0.5);
    settings.octaves = intAt(_fractalOctaves, time, 5);
    settings.lacunarity = doubleAt(_lacunarity, time, 2.);
    settings.gain = doubleAt(_fractalGain, time, 0.5);
    settings.distanceFunction = (DeepNoiseDistanceFunctionEnum)choiceIndexAt(_distanceFunction, time, 3);
    settings.cellularType = (DeepNoiseCellularTypeEnum)choiceIndexAt(_cellularType, time, 7);
    settings.cellularDistanceIndex0 = intAt(_cellularDistanceIndex0, time, 0);
    settings.cellularDistanceIndex1 = intAt(_cellularDistanceIndex1, time, 1);

    std::unique_ptr<NoiseMatte> matte(new NoiseMatte);
    matte->inverse = selectionInverseAt(_selection, time);
    matte->field.reset(new DeepNoiseMath::Field(settings));

    double blackPoint[3];
    double whitePoint[3];
    double lift[3];
    double gain[3];
    double multiply[3];
    double offset[3];
    double gamma[3];
    readDeepColorKnob(_blackPoint, time, 0., blackPoint);
    readDeepColorKnob(_whitePoint, time, 1., whitePoint);
    readDeepColorKnob(_lift, time, 0., lift);
    readDeepColorKnob(_gain, time, 1., gain);
    readDeepColorKnob(_multiply, time, 1., multiply);
    readDeepColorKnob(_offset, time, 0., offset);
    readDeepColorKnob(_gamma, time, 1., gamma);
    const bool reverse = readBoolKnob(_reverse, time, false);
    const bool blackClamp = readBoolKnob(_blackClamp, time, false);
    const bool whiteClamp = readBoolKnob(_whiteClamp, time, false);
    for (int i = 0; i < 3; ++i) {
        DeepGradeMath::Params params;
        params.blackPoint = blackPoint[i];
        params.whitePoint = whitePoint[i];
        params.lift = lift[i];
        params.gain = gain[i];
        params.multiply = multiply[i];
        params.offset = offset[i];
        params.gamma = gamma[i];
        params.reverse = reverse;
        params.blackClamp = blackClamp;
        params.whiteClamp = whiteClamp;
        matte->grade[i] = DeepGradeMath::prepare(params);
    }

    return DeepMatteSourcePtr(matte.release());
} // DeepNoise::makeMatteSource

NATRON_NAMESPACE_EXIT
