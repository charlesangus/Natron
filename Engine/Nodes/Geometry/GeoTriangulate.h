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

#ifndef Engine_Nodes_Geometry_GeoTriangulate_h
#define Engine_Nodes_Geometry_GeoTriangulate_h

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

#define PLUGINID_NATRON_GEOTRIANGULATE "GeoTriangulate"

#define kGeoTriangulateParamGroup "group"
#define kGeoTriangulateParamMode "mode"
#define kGeoTriangulateParamHoleGroup "holeGroup"
#define kGeoTriangulateParamPlane "plane"
#define kGeoTriangulateParamConstrainEdges "constrainEdges"
#define kGeoTriangulateParamRemoveOutside "removeOutside"
#define kGeoTriangulateParamKeepInput "keepInput"

NATRON_NAMESPACE_ENTER

enum GeoTriangulateModeEnum {
    eGeoTriangulateModePolygons = 0,
    eGeoTriangulateModePointSet,
};

enum GeoTriangulatePlaneEnum {
    eGeoTriangulatePlaneBestFit = 0,
    eGeoTriangulatePlaneXY,
    eGeoTriangulatePlaneYZ,
    eGeoTriangulatePlaneZX,
};

/** @brief What GeoTriangulate does; the defaults are the knobs' defaults. */
struct GeoTriangulateParams {
    // Polygons mode: a primitive group pattern (see geoSelectGroupAs()); point set mode: a point
    // group pattern. Empty selects everything.
    std::string group;
    GeoTriangulateModeEnum mode = eGeoTriangulateModePolygons;
    // Polygons mode: a primitive group pattern naming the hole polygons; empty finds holes by nesting.
    std::string holeGroup;
    // Point set mode only.
    GeoTriangulatePlaneEnum plane = eGeoTriangulatePlaneBestFit;
    bool constrainEdges = true;
    bool removeOutside = true;
    bool keepInput = false;
};

/**
 * @brief Constrained Delaunay triangulation, computed in a plane and applied to the 3D points.
 *
 * Polygons mode triangulates each selected polygon that no other selected polygon encloses. The
 * polygons nested inside it, in the same plane, are holes, or islands inside a hole, to any depth;
 * a hole group names the holes instead. The plane is the one the polygon's Newell normal
 * defines, so a non-planar polygon is projected onto its best-fit plane, and the triangles face
 * the way the polygon does. A hole belongs to the smallest polygon around it.
 *
 * Point set mode triangulates the selected points in the best-fit plane of the points or in
 * XY, YZ or ZX. Polygons and polylines whose points are all selected give the constraint edges.
 * Triangles face the positive side of the plane, or the side the first polygon winds
 * counter-clockwise toward when there is one.
 *
 * Constraining makes the edges of the polygons edges of the triangulation; edges that cross
 * each other are an error. Removing outside triangles drops those whose centre is outside the
 * polygons (an even-odd test, so holes drop out too); with no closed polygon it removes nothing.
 *
 * No points are created: every triangle corner is an input point and takes the vertex attributes
 * of a vertex that used it. Triangles take the attributes and groups of the polygon they came
 * from. Keeping the input leaves the polygons in place; otherwise the triangulated polygons are
 * replaced.
 **/
class GeoTriangulate
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOTRIANGULATE,
        .label = "GeoTriangulate",
        .description = "Triangulate polygons with holes, or a set of points, with a constrained Delaunay "
                       "triangulation.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoTriangulate.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoTriangulateParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoTriangulate(node);
    }

    explicit GeoTriangulate(NodePtr node);
    virtual ~GeoTriangulate();

    /** @brief False with @p error set for a malformed group pattern or crossing constraint edges. */
    static bool triangulate(GeoDetailBuilder& builder,
                            const GeoTriangulateParams& params,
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
    KnobChoiceWPtr _mode;
    KnobStringWPtr _holeGroup;
    KnobChoiceWPtr _plane;
    KnobBoolWPtr _constrainEdges;
    KnobBoolWPtr _removeOutside;
    KnobBoolWPtr _keepInput;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoTriangulate_h
