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

#ifndef Engine_Nodes_Geometry_GeoMaskByGeometry_h
#define Engine_Nodes_Geometry_GeoMaskByGeometry_h

#include <Python.h>

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOMASKBYGEOMETRY "GeoMaskByGeometry"
#define kGeoMaskByGeometryParamMethod "method"
#define kGeoMaskByGeometryParamTreatAs "treatAs"
#define kGeoMaskByGeometryParamRadius "radius"
#define kGeoMaskByGeometryParamShowGeometry "showGeometry"

NATRON_NAMESPACE_ENTER

class GeoBVH;

enum GeoMaskGeometryMethodEnum {
    eGeoMaskGeometryFromSurface = 0,
    eGeoMaskGeometryInside,
    eGeoMaskGeometryOutside,
};

enum GeoMaskGeometryTreatAsEnum {
    eGeoMaskGeometrySolid = 0,
    eGeoMaskGeometrySurface,
};

struct GeoMaskGeometryParams {
    GeoMaskGeometryMethodEnum method = eGeoMaskGeometryOutside;
    GeoMaskGeometryTreatAsEnum treatAs = eGeoMaskGeometrySolid;
    double radius = 0.;
};

/**
 * @brief The polygons of a detail, packed geometry expanded, ready for distance and inside
 * queries from any thread.
 **/
class GeoMaskGeometryTarget {
public:
    /** @brief Packed USD primitives inside packed geometry are dropped with a line in @p warnings. */
    GeoMaskGeometryTarget(const GeoDetail& maskBy,
                          std::vector<std::string>* warnings);

    bool empty() const
    {
        return _triangles.empty();
    }

    // The distance to the nearest point on the polygons; infinite when there are none.
    double distance(const std::array<double, 3>& position) const;

    // The generalized winding number of the polygons at position.
    double winding(const std::array<double, 3>& position) const;

    /**
     * @brief Solid: the rounded winding number is odd. Surface: the winding number is positive,
     * which is the side the polygons' counter-clockwise normals point away from.
     **/
    bool inside(GeoMaskGeometryTreatAsEnum treatAs,
                const std::array<double, 3>& position) const;

private:
    std::shared_ptr<const GeoBVH> _bvh;
    std::vector<std::array<double, 3>> _points;
    std::vector<std::array<std::int32_t, 3>> _triangles;
};

/**
 * @brief The mask at @p position, falling from 1 to 0 over the radius: by distance from the
 * surface; by depth inside, 1 everywhere outside; or by distance outside, 1 everywhere inside.
 * A radius of 0 is a hard step.
 **/
double geoMaskGeometryValue(const GeoMaskGeometryTarget& target,
                            const GeoMaskGeometryParams& params,
                            const std::array<double, 3>& position);

class GeoMaskByGeometry
    : public NativeEffectBase,
      public GeoMaskDisplayNode {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Geometry", .kind = eDataKindGeometry },
        InputSpec { .label = "Geometry to Mask By", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOMASKBYGEOMETRY,
        .label = "GeoMaskByGeometry",
        .description = "Writes a 0 to 1 point mask from other geometry: by distance from its surface, "
                       "or by how far a point is inside or outside it.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoMaskByGeometry.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoMaskParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoMaskByGeometry(node);
    }

    explicit GeoMaskByGeometry(NodePtr node);

    virtual ~GeoMaskByGeometry();

    virtual void setMaskDisplayActive(bool active) OVERRIDE FINAL;
    virtual bool isMaskDisplayActive() const OVERRIDE FINAL WARN_UNUSED_RETURN;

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
    virtual GeoDetailConstPtr getViewerDisplayDetail(const GeoDetailConstPtr& output) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual U64 getViewerDisplayRevision() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateGuide();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _method;
    KnobChoiceWPtr _treatAs;
    KnobDoubleWPtr _radius;
    KnobBoolWPtr _showGeometry;
    GeoMaskOutputKnobs _output;
    GeoMaskDisplayState _display;
    GeoMaskGuideState _guide;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoMaskByGeometry_h
