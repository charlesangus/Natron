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

#ifndef Engine_Nodes_Geometry_GeoDivide_h
#define Engine_Nodes_Geometry_GeoDivide_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEODIVIDE "GeoDivide"

#define kGeoDivideParamGroup "group"
#define kGeoDivideParamConvexPolygons "convexPolygons"
#define kGeoDivideParamMaxEdges "maxEdges"
#define kGeoDivideParamTriangulate "triangulate"
#define kGeoDivideParamBricker "bricker"
#define kGeoDivideParamBrickSize "brickSize"
#define kGeoDivideParamBrickOffset "brickOffset"

NATRON_NAMESPACE_ENTER

/** @brief How GeoDivide cuts polygons; the defaults are the knobs' defaults. */
struct GeoDivideParams {
    std::string group;
    bool convexPolygons = true;
    int maxEdges = 100;
    bool triangulate = false;
    bool bricker = false;
    std::array<double, 3> brickSize = { 1., 1., 1. };
    std::array<double, 3> brickOffset = { 0., 0., 0. };
};

/**
 * @brief Divides polygons into convex pieces, triangles, or bricks cut by axis-aligned planes.
 *
 * The stages run in that order on each polygon: convex pieces first, then the bricker cuts each
 * piece (a concave piece is made convex first), then triangulation. Pieces are appended at the
 * end of the primitive numbering and the divided polygons are tombstoned; polygons that need no
 * cutting, and every other primitive type, stay where they are. Pieces reuse the polygon's
 * points and add points only where a brick plane crosses an edge; an edge two polygons share is
 * cut at one point. Vertex and point attributes of added corners are blended from the corners
 * they lie between, primitive attributes and groups are copied to every piece.
 **/
class GeoDivide
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEODIVIDE,
        .label = "GeoDivide",
        .description = "Divide polygons into convex pieces, triangles or bricks cut by axis-aligned planes.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoDivide.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoDivideParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoDivide(node);
    }

    explicit GeoDivide(NodePtr node);
    virtual ~GeoDivide();

    /** @brief False with @p error set for a malformed group pattern. */
    static bool divide(GeoDetailBuilder& builder,
                       const GeoDivideParams& params,
                       std::string* error);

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

    void updateEnabled();

    GeoGroupKnobs _group;
    KnobBoolWPtr _convexPolygons;
    KnobIntWPtr _maxEdges;
    KnobBoolWPtr _triangulate;
    KnobBoolWPtr _bricker;
    KnobDoubleWPtr _brickSize;
    KnobDoubleWPtr _brickOffset;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoDivide_h
