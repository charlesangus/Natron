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

#ifndef Engine_Nodes_Geometry_GeoSort_h
#define Engine_Nodes_Geometry_GeoSort_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOSORT "GeoSort"

#define kGeoSortParamPointSort "pointSort"
#define kGeoSortParamPointAttribute "pointAttribute"
#define kGeoSortParamPointComponent "pointComponent"
#define kGeoSortParamPointOffset "pointOffset"
#define kGeoSortParamReversePoints "reversePoints"
#define kGeoSortParamPrimitiveSort "primitiveSort"
#define kGeoSortParamPrimitiveAttribute "primitiveAttribute"
#define kGeoSortParamPrimitiveComponent "primitiveComponent"
#define kGeoSortParamPrimitiveOffset "primitiveOffset"
#define kGeoSortParamReversePrimitives "reversePrimitives"
#define kGeoSortParamSeed "seed"
#define kGeoSortParamVector "vector"
#define kGeoSortParamPoint "point"

NATRON_NAMESPACE_ENTER

enum GeoSortModeEnum {
    eGeoSortNoChange = 0,
    eGeoSortByVertexOrder,
    eGeoSortRandom,
    eGeoSortAlongVector,
    eGeoSortNearPoint,
    eGeoSortByAttribute,
    eGeoSortReverse,
    eGeoSortShift,
};

struct GeoSortParams {
    GeoSortModeEnum pointSort = eGeoSortNoChange;
    // The point attribute By Attribute sorts on, and which of its components.
    std::string pointAttribute = "P";
    int pointComponent = 0;
    // Shift moves the point at number i + offset to number i, wrapping around.
    int pointOffset = 0;
    // Applied after the sort.
    bool reversePoints = false;

    GeoSortModeEnum primitiveSort = eGeoSortNoChange;
    std::string primitiveAttribute;
    int primitiveComponent = 0;
    int primitiveOffset = 0;
    bool reversePrimitives = false;

    int seed = 0;
    // Along Vector sorts by the dot product of the position with this.
    std::array<double, 3> vector = { 0., 1., 0. };
    // Near to Point sorts by the distance of the position from this.
    std::array<double, 3> point = { 0., 0., 0. };
};

/**
 * @brief Renumbers the points and the primitives of @p in into a new detail, nothing else
 * changing: every attribute, group and vertex follows its element, and each primitive keeps its
 * points in the same order. Dead offsets are closed up.
 *
 * A primitive's position is the mean of its points'. Sorting is ascending and stable, so
 * equal keys keep their order. By Vertex Order numbers points by first use in the primitives'
 * vertex order (unused points last), and primitives by their lowest point offset. Random orders
 * by a hash of the seed and the element's number, independent of the thread count. Reverse
 * flips the order; Shift rotates it.
 *
 * Fails, with *errorMessage set, when By Attribute names a missing, text or array attribute, or
 * a component it does not have.
 **/
bool geoSort(const GeoDetail& in,
             const GeoSortParams& params,
             GeoDetail* out,
             std::string* errorMessage);

/**
 * @brief Reorders the points and primitives of the geometry.
 **/
class GeoSort
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOSORT,
        .label = "GeoSort",
        .description = "Reorder the points and primitives of the geometry: by vertex order, "
                       "randomly, along a vector, by distance to a point, by an attribute, "
                       "reversed or shifted. Attributes and groups move with their elements.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoSort.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoSort(node);
    }

    explicit GeoSort(NodePtr node);

    virtual ~GeoSort();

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

    GeoSortParams readParams(double time,
                             ViewSpec view) const;
    void updateEnabled();

    KnobChoiceWPtr _pointSort;
    KnobStringWPtr _pointAttribute;
    KnobIntWPtr _pointComponent;
    KnobIntWPtr _pointOffset;
    KnobBoolWPtr _reversePoints;
    KnobChoiceWPtr _primitiveSort;
    KnobStringWPtr _primitiveAttribute;
    KnobIntWPtr _primitiveComponent;
    KnobIntWPtr _primitiveOffset;
    KnobBoolWPtr _reversePrimitives;
    KnobIntWPtr _seed;
    KnobDoubleWPtr _vector;
    KnobDoubleWPtr _point;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoSort_h
