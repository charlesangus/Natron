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

#ifndef Engine_Nodes_Pyro_PyroSourceNode_h
#define Engine_Nodes_Pyro_PyroSourceNode_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"

#define PLUGINID_NATRON_PYROSOURCE "PyroSource"

#define kPyroSourceParamGroup "group"
#define kPyroSourceParamGroupType "groupType"
#define kPyroSourceParamInitialize "initialize"
#define kPyroSourceParamMode "mode"
#define kPyroSourceParamParticleSeparation "particleSeparation"
#define kPyroSourceParamParticleScale "particleScale"
#define kPyroSourceParamUseDensityAttribute "useDensityAttribute"
#define kPyroSourceParamDensityAttribute "densityAttribute"
#define kPyroSourceParamPointAttributes "pointAttributes"
#define kPyroSourceParamVertexAttributes "vertexAttributes"
#define kPyroSourceParamPrimitiveAttributes "primitiveAttributes"
#define kPyroSourceParamDetailAttributes "detailAttributes"
#define kPyroSourceParamDeformRadius "deformRadius"
#define kPyroSourceParamMinimumPoints "minimumPoints"
#define kPyroSourceParamMaximumPoints "maximumPoints"
#define kPyroSourceParamSeed "seed"
#define kPyroSourceParamAttributes "attributes"

#define kPyroSourceEntryAttribute "attribute"
#define kPyroSourceEntryVectorAttribute "vectorAttribute"
#define kPyroSourceEntryName "name"
#define kPyroSourceEntryDefaultValue "defaultValue"
#define kPyroSourceEntryDefaultVector "defaultVector"
#define kPyroSourceEntryScale "scale"

NATRON_NAMESPACE_ENTER

enum PyroSourceModeEnum {
    ePyroSourceModeSurfaceScatter = 0,
    ePyroSourceModeKeepInput,
    ePyroSourceModeVolumeScatter,
};

enum PyroSourceGroupTypeEnum {
    ePyroSourceGroupGuess = 0,
    ePyroSourceGroupPoints,
    ePyroSourceGroupPrimitives,
};

enum PyroSourceInitializeEnum {
    ePyroSourceInitializeCustom = 0,
    ePyroSourceInitializeSmoke,
    ePyroSourceInitializeFire,
    ePyroSourceInitializeBurn,
    ePyroSourceInitializeFuel,
    ePyroSourceInitializeColor,
};

/** @brief One attribute the node adds to the points it exports. */
struct PyroSourceAttribute {
    std::string name;
    bool vector = false;
    std::array<double, 3> defaultValue = { 1., 1., 1. };
    double scale = 1.;
};

/** @brief An entry of the Attribute menu other than Custom. */
struct PyroSourceCommonAttribute {
    const char* id;
    const char* label;
    const char* name;
    bool vector;
};

struct PyroSourceParams {
    std::string group;
    PyroSourceGroupTypeEnum groupType = ePyroSourceGroupGuess;
    PyroSourceModeEnum mode = ePyroSourceModeSurfaceScatter;
    double particleSeparation = 0.1;
    double particleScale = 1.;
    bool useDensityAttribute = false;
    std::string densityAttribute = "density";
    std::string pointAttributes = "*";
    std::string vertexAttributes;
    std::string primitiveAttributes;
    std::string detailAttributes = "*";
    double deformRadius = 0.2;
    int minimumPoints = 5;
    int maximumPoints = 50;
    int seed = 0;
    std::vector<PyroSourceAttribute> attributes = { PyroSourceAttribute { "density", false, { 1., 1., 1. }, 1. } };
};

struct PyroSourceReport {
    long long pointCount = 0;
    std::vector<std::string> warnings;
};

/** @brief The Attribute menu's entries after Custom, in menu order. */
const std::vector<PyroSourceCommonAttribute>& pyroSourceCommonAttributes();

/** @brief The Attributes list an Initialize preset fills; empty for Custom. */
std::vector<PyroSourceAttribute> pyroSourcePresetAttributes(PyroSourceInitializeEnum preset);

/**
 * @brief Writes to @p output the points that source pyro: scattered over the polygons of
 * @p source (area-weighted, or weighted by the density attribute), scattered inside its closed
 * polygon surface on a jittered grid one Particle Separation across, or the points of @p source
 * themselves. Every point gets pscale (Particle Separation times Particle Scale, unless the
 * point already has one) and the attributes of params.attributes: an attribute the point already
 * has keeps its values and is multiplied by Scale, a new one starts at Default Value times Scale.
 * With @p rest, which must have the layout of @p source, points are placed on the rest geometry
 * and follow @p source: surface points by their place on the polygon, volume points by the
 * displacement of the rest points within Deform Radius (at least Minimum Points and at most
 * Maximum Points of them, the nearest first), which
 * also scales pscale by the neighbourhood's stretch. Points are made in the same order every
 * time, so the same inputs give the same points. @p aborted is asked on the calling thread
 * between batches of the scatter and the deformation and before the attributes are written; once
 * it says so, the call fails with *error "aborted". Returns false with *error set for a malformed
 * group, a missing density attribute, a separation that is not positive or a rest geometry
 * that does not match.
 **/
bool pyroSourceGeometry(const GeoDetail& source,
                        const GeoDetail* rest,
                        const PyroSourceParams& params,
                        GeoDetailBuilder& output,
                        PyroSourceReport* report,
                        std::string* error,
                        const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief Creates the points that source pyro and smoke simulations from the input geometry.
 **/
class PyroSource
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
        InputSpec { .label = "Rest", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PYROSOURCE,
        .label = "PyroSource",
        .description = "Create points for sourcing pyro and smoke from the input geometry: scattered over its surface "
                       "or through its inside at a particle separation, or the input's own points. The points carry "
                       "pscale and the attributes of the Attributes list (density, temperature, flame, colour, ...), "
                       "which VolumeRasterizeAttributes turns into volumes. Presets fill the list for smoke, fire, "
                       "burn, fuel and colour sources. A rest geometry on the second input places the points on it "
                       "and carries them with the deforming source.",
        .grouping = PLUGIN_GROUP_VDB_PYRO,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kPyroSourceParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
        .geoGroupTypeKnob = kPyroSourceParamGroupType,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroSource(node);
    }

    explicit PyroSource(NodePtr node);
    virtual ~PyroSource();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    static RepeatedBlockSpec entrySpec();
    PyroSourceParams readParams(double time,
                                ViewSpec view) const;
    void applyInitialize(PyroSourceInitializeEnum preset);
    void updateVisibility();
    void updateEntryVisibility(int block);

    NativeKnobRepeat _entries;
    KnobStringWPtr _group;
    KnobChoiceWPtr _groupType;
    KnobChoiceWPtr _initialize;
    KnobChoiceWPtr _mode;
    KnobDoubleWPtr _particleSeparation;
    KnobDoubleWPtr _particleScale;
    KnobBoolWPtr _useDensityAttribute;
    KnobStringWPtr _densityAttribute;
    KnobStringWPtr _pointAttributes;
    KnobStringWPtr _vertexAttributes;
    KnobStringWPtr _primitiveAttributes;
    KnobStringWPtr _detailAttributes;
    KnobDoubleWPtr _deformRadius;
    KnobIntWPtr _minimumPoints;
    KnobIntWPtr _maximumPoints;
    KnobIntWPtr _seed;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroSourceNode_h
