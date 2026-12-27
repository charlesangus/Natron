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

#ifndef Engine_Nodes_Geometry_GeoAttribRandomize_h
#define Engine_Nodes_Geometry_GeoAttribRandomize_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOATTRIBRANDOMIZE "GeoAttribRandomize"

#define kGeoAttribRandomizeParamGroup "group"
#define kGeoAttribRandomizeParamAttributeClass "attributeClass"
#define kGeoAttribRandomizeParamAttribute "attribute"
#define kGeoAttribRandomizeParamDimensions "dimensions"
#define kGeoAttribRandomizeParamDistribution "distribution"
#define kGeoAttribRandomizeParamMinimum "minimum"
#define kGeoAttribRandomizeParamMaximum "maximum"
#define kGeoAttribRandomizeParamMean "mean"
#define kGeoAttribRandomizeParamDeviation "deviation"
#define kGeoAttribRandomizeParamSeed "seed"
#define kGeoAttribRandomizeParamIdAttribute "IDAttribute"

NATRON_NAMESPACE_ENTER

enum GeoAttribRandomizeDistributionEnum {
    eGeoAttribRandomizeUniform = 0,
    eGeoAttribRandomizeGaussian,
    eGeoAttribRandomizeDirection,
    eGeoAttribRandomizeOrientation,
};

struct GeoAttribRandomizeParams {
    // Read over the elements of attributeClass (see geoSelectGroupAs()); empty selects all.
    std::string group;
    GeoAttribClassEnum attributeClass = eGeoAttribClassPoint;
    // A missing attribute is created as float32: `dimensions` components for Uniform and
    // Gaussian, three for Direction and four for Orientation. An existing one keeps its own
    // description and receives as many components as it and the distribution share.
    std::string attribute = "random";
    int dimensions = 1;
    GeoAttribRandomizeDistributionEnum distribution = eGeoAttribRandomizeUniform;
    double minimum = 0.;
    double maximum = 1.;
    double mean = 0.;
    double deviation = 1.;
    int seed = 0;
    // The numeric attribute of the class whose value (its first component) stands for an
    // element: elements with the same id get the same random values. Without one by that name
    // an element is identified by its element number.
    std::string idAttribute = "id";
};

/**
 * @brief A hash of (seed, id, stream) with well-mixed bits; the source of every random value,
 * so a value depends on those three and nothing else.
 **/
std::uint64_t geoRandomBits(std::uint64_t seed,
                            std::int64_t id,
                            std::uint32_t stream);

/**
 * @brief Writes random values into an attribute of the selected elements. Uniform draws each
 * component from [minimum, maximum), Gaussian from a normal distribution, Direction makes a unit
 * vector uniformly over the sphere and Orientation a unit quaternion (x, y, z, w) uniformly over
 * rotations. An integer attribute rounds Uniform and Gaussian values and cannot take Direction
 * or Orientation. Values depend only on the seed and each element's id, so they do not depend
 * on the thread count or on the other elements present.
 *
 * Fails, with *errorMessage set, for a malformed group pattern, for a text or array attribute,
 * or for Direction or Orientation on an integer attribute, naming the attribute.
 **/
bool geoAttribRandomize(GeoDetailBuilder& detail,
                        const GeoAttribRandomizeParams& params,
                        std::string* errorMessage);

/**
 * @brief Fills an attribute with random numbers, uniform, normal, unit directions or rotations.
 **/
class GeoAttribRandomize
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOATTRIBRANDOMIZE,
        .label = "GeoAttribRandomize",
        .description = "Fill an attribute with random values: uniform or normal numbers, unit "
                       "directions, or unit quaternions. Elements with an id attribute keep their "
                       "values when other elements are added or removed.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoAttribRandomize.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoAttribRandomizeParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoAttribRandomize(node);
    }

    explicit GeoAttribRandomize(NodePtr node);

    virtual ~GeoAttribRandomize();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoAttribRandomizeParams readParams(double time,
                                        ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _attributeClass;
    KnobStringWPtr _attribute;
    KnobIntWPtr _dimensions;
    KnobChoiceWPtr _distribution;
    KnobDoubleWPtr _minimum;
    KnobDoubleWPtr _maximum;
    KnobDoubleWPtr _mean;
    KnobDoubleWPtr _deviation;
    KnobIntWPtr _seed;
    KnobStringWPtr _idAttribute;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribRandomize_h
