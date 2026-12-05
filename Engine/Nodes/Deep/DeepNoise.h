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

#ifndef Engine_Nodes_Deep_DeepNoise_h
#define Engine_Nodes_Deep_DeepNoise_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Deep/DeepGrade.h"
#include "Engine/Nodes/Deep/DeepMatteOpBase.h"

#define PLUGINID_NATRON_DEEPNOISE "DeepNoise"

#define kDeepNoiseParamPositionData "positionData"
#define kDeepNoiseParamUnpremultPositionData "unpremultPositionData"
#define kDeepNoiseParamNoise "noise"
#define kDeepNoiseParamNoiseType "noiseType"
#define kDeepNoiseParamNoiseEvolution "noiseEvolution"
#define kDeepNoiseParamFractal "fractal"
#define kDeepNoiseParamFractalType "fractalType"
#define kDeepNoiseParamFrequency "frequency"
#define kDeepNoiseParamFractalOctaves "fractalOctaves"
#define kDeepNoiseParamLacunarity "lacunarity"
#define kDeepNoiseParamFractalGain "fractalGain"
#define kDeepNoiseParamCellular "cellular"
#define kDeepNoiseParamDistanceFunction "distanceFunction"
#define kDeepNoiseParamCellularType "cellularType"
#define kDeepNoiseParamCellularDistanceIndex0 "cellularDistanceIndex0"
#define kDeepNoiseParamCellularDistanceIndex1 "cellularDistanceIndex1"
#define kDeepNoiseParamNoiseGrade "noiseGrade"

NATRON_NAMESPACE_ENTER

enum DeepNoiseTypeEnum {
    eDeepNoiseTypeSimplex = 0,
    eDeepNoiseTypeCellular,
    eDeepNoiseTypeCubic,
    eDeepNoiseTypePerlin,
    eDeepNoiseTypeValue,
};

enum DeepNoiseFractalTypeEnum {
    eDeepNoiseFractalTypeFBM = 0,
    eDeepNoiseFractalTypeBillow,
    eDeepNoiseFractalTypeRigidMulti,
};

enum DeepNoiseDistanceFunctionEnum {
    eDeepNoiseDistanceFunctionNatural = 0,
    eDeepNoiseDistanceFunctionEuclidean,
    eDeepNoiseDistanceFunctionManhattan,
};

enum DeepNoiseCellularTypeEnum {
    eDeepNoiseCellularTypeCellValue = 0,
    eDeepNoiseCellularTypeDistance,
    eDeepNoiseCellularTypeDistance2,
    eDeepNoiseCellularTypeDistance2Add,
    eDeepNoiseCellularTypeDistance2Sub,
    eDeepNoiseCellularTypeDistance2Mul,
    eDeepNoiseCellularTypeDistance2Div,
};

namespace DeepNoiseMath {
/**
 * @brief The controls of the noise field.
 **/
struct Settings {
    DeepNoiseTypeEnum noiseType = eDeepNoiseTypeSimplex;
    double evolution = 0.;
    DeepNoiseFractalTypeEnum fractalType = eDeepNoiseFractalTypeFBM;
    double frequency = 0.5;
    int octaves = 5;
    double lacunarity = 2.;
    double gain = 0.5;
    DeepNoiseDistanceFunctionEnum distanceFunction = eDeepNoiseDistanceFunctionNatural;
    DeepNoiseCellularTypeEnum cellularType = eDeepNoiseCellularTypeCellValue;
    int cellularDistanceIndex0 = 0;
    int cellularDistanceIndex1 = 1;
};

/**
 * @brief A noise field built once from its settings and sampled from many threads.
 **/
class Field {
public:
    explicit Field(const Settings& settings);

    ~Field();

    Field(const Field&) = delete;
    Field& operator=(const Field&) = delete;

    /**
     * @brief The noise at p, a position in the selection's own space, mapped from -1..1 to
     * 0..1. A position or evolution that is not finite once scaled by Frequency reads as 0.5.
     **/
    double value(const double p[3]) const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};
} // namespace DeepNoiseMath

/**
 * @brief A matte of 3D noise sampled at each sample's position through the Selection transform,
 * graded per channel by the Noise Grade controls before it is combined with the Output channels.
 **/
class DeepNoise
    : public DeepMatteOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepNoise(node);
    }

    explicit DeepNoise(NodePtr node);

    virtual ~DeepNoise();

protected:
    virtual DeepMatteDataSpec matteDataSpec() const OVERRIDE FINAL;

    virtual void initializeMatteKnobs(const KnobPagePtr& page) OVERRIDE FINAL;

    virtual DeepMatteSourcePtr makeMatteSource(double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPNOISE,
        .label = "DeepNoise",
        .description = "Make a matte of 3D noise from the position of every deep sample, placed by the Selection transform and graded by the Noise Grade controls, written to the Output channels or combined with them by Operation.",
        .grouping = PLUGIN_GROUP_DEEP_MATTE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-noise.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    SelectionKnobs _selection;
    KnobChoiceWPtr _noiseType;
    KnobDoubleWPtr _noiseEvolution;
    KnobChoiceWPtr _fractalType;
    KnobDoubleWPtr _frequency;
    KnobIntWPtr _fractalOctaves;
    KnobDoubleWPtr _lacunarity;
    KnobDoubleWPtr _fractalGain;
    KnobChoiceWPtr _distanceFunction;
    KnobChoiceWPtr _cellularType;
    KnobIntWPtr _cellularDistanceIndex0;
    KnobIntWPtr _cellularDistanceIndex1;
    KnobColorWPtr _blackPoint;
    KnobColorWPtr _whitePoint;
    KnobColorWPtr _lift;
    KnobColorWPtr _gain;
    KnobColorWPtr _multiply;
    KnobColorWPtr _offset;
    KnobColorWPtr _gamma;
    KnobBoolWPtr _reverse;
    KnobBoolWPtr _blackClamp;
    KnobBoolWPtr _whiteClamp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepNoise_h
