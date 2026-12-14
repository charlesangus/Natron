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

#ifndef Engine_Nodes_Pyro_PyroPostProcess_h
#define Engine_Nodes_Pyro_PyroPostProcess_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <unordered_set>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroPost.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_PYROPOSTPROCESS "PyroPostProcess"

#define kPyroPostParamAddWindToVelocityField "addWindToVelocityField"
#define kPyroPostParamWindDirection "windDirection"
#define kPyroPostParamWindSpeed "windSpeed"
#define kPyroPostParamVelocityVolume "velocityVolume"
#define kPyroPostParamComputeMinMaxValues "computeMinMaxValues"
#define kPyroPostParamCombineVolumes "combineVolumes"
#define kPyroPostParamUse16bitFloat "use16bitFloat"
#define kPyroPostParamCullVolume "cullVolume"
#define kPyroPostParamCullThreshold "cullThreshold"
#define kPyroPostParamCullMaskVolume "cullMaskVolume"
#define kPyroPostParamResampleVolumes "resampleVolumes"
#define kPyroPostParamVoxelSizeScale "voxelSizeScale"
#define kPyroPostParamFlameDensity "flameDensity"
#define kPyroPostParamVectorVdbs "vectorVdbs"
#define kPyroPostParamDensityVolume "densityVolume"
#define kPyroPostParamFlameVolume "flameVolume"

NATRON_NAMESPACE_ENTER

/**
 * @brief The post-process controls, built on any knob holder's page or group with the same
 * script names, labels and defaults wherever they appear, and read into PyroPostParams.
 **/
class PyroPostKnobs {
public:
    /**
     * @brief Creates the knobs. With @p ownWind false it creates no wind knobs, and the wind is
     * read from the knobs given to setWindSource() instead, so a holder that has wind knobs of
     * its own does not get a second pair with the same script names.
     **/
    void create(KnobHolder* holder,
                const GeoAttribOps::GeoOpsKnobParent& parent,
                bool ownWind = true);

    void setWindSource(const KnobDoublePtr& speed,
                       const KnobDoublePtr& direction);

    /** @brief The post-process parameters the knobs give at @p time. */
    PyroPostParams readParams(double time,
                              ViewSpec view) const;

    /** @brief Whether @p knob was created by create(), or was added with addOwned(). */
    bool owns(const KnobI* knob) const;
    void addOwned(const KnobIPtr& knob);

private:
    std::unordered_set<const KnobI*> _owned;

    KnobBoolWPtr _addWind;
    KnobDoubleWPtr _windDirection;
    KnobDoubleWPtr _windSpeed;
    KnobStringWPtr _velocityVolume;
    KnobBoolWPtr _computeMinMax;
    KnobBoolWPtr _combineVolumes;
    KnobBoolWPtr _use16bitFloat;
    KnobBoolWPtr _cullVolume;
    KnobDoubleWPtr _cullThreshold;
    KnobStringWPtr _cullMaskVolume;
    KnobStringWPtr _resampleVolumes;
    KnobDoubleWPtr _voxelSizeScale;
    KnobDoubleWPtr _flameDensity;
    KnobStringWPtr _vectorVdbs;
    KnobStringWPtr _densityVolume;
    KnobStringWPtr _flameVolume;
};

inline constexpr InputSpec kPyroPostProcessInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source, .optional = false },
};

class PyroPostProcess
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PYROPOSTPROCESS,
        .label = "PyroPostProcess",
        .description = "Prepares a pyro simulation's volumes for storage and rendering: merges component volumes "
                       "into vector volumes, adds wind to the velocity, raises the density where there is flame, "
                       "culls voxels by a mask volume or a threshold, resamples to larger voxels, rounds values to "
                       "half precision and records each volume's minimum and maximum. The output is always VDB.",
        .grouping = PLUGIN_GROUP_VDB_PYRO,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kPyroPostProcessInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroPostProcess(node);
    }

    explicit PyroPostProcess(NodePtr node);

    virtual ~PyroPostProcess();

    /** @brief The post-process parameters the knobs give at @p time. */
    PyroPostParams readParams(double time,
                              ViewSpec view) const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    PyroPostKnobs _post;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroPostProcess_h
