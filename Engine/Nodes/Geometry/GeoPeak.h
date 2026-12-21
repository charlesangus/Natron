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

#ifndef Engine_Nodes_Geometry_GeoPeak_h
#define Engine_Nodes_Geometry_GeoPeak_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOPEAK "GeoPeak"

#define kGeoPeakParamGroup "group"
#define kGeoPeakParamDistance "distance"
#define kGeoPeakParamUsePointNormals "usePointNormals"
#define kGeoPeakParamUpdateNormals "updateNormals"

NATRON_NAMESPACE_ENTER

/** @brief What GeoPeak does; the defaults are the knobs' defaults. */
struct GeoPeakParams {
    // A point group pattern (see geoSelectGroupAs()); empty for every point.
    std::string group;
    double distance = 0.1;
    bool usePointNormals = true;
    bool updateNormals = true;
};

/**
 * @brief Moves the selected points along their normals by a distance, negative to move inward.
 *
 * With usePointNormals the point attribute N is used when the geometry has it. Otherwise the
 * normals are computed from the polygons, area weighted, for the move only: N is not added to
 * the output. Points without a normal (no polygon uses them, or the polygons cancel out) stay.
 * With updateNormals and a point N on the geometry, N is recomputed from the moved polygons.
 **/
class GeoPeak
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPEAK,
        .label = "GeoPeak",
        .description = "Push points out or in along their normals.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoPeak.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoPeakParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPeak(node);
    }

    explicit GeoPeak(NodePtr node);
    virtual ~GeoPeak();

    /** @brief False with @p error set for a malformed group pattern. */
    static bool peak(GeoDetailBuilder& builder,
                     const GeoPeakParams& params,
                     std::string* error);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoGroupKnobs _group;
    KnobDoubleWPtr _distance;
    KnobBoolWPtr _usePointNormals;
    KnobBoolWPtr _updateNormals;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPeak_h
