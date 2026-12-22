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

#ifndef Engine_Nodes_Geometry_GeoCurve_h
#define Engine_Nodes_Geometry_GeoCurve_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOCURVE "GeoCurve"

#define kGeoCurveParamType "type"
#define kGeoCurveParamOrder "order"
#define kGeoCurveParamClose "close"
#define kGeoCurveParamCoordinates "coordinates"

NATRON_NAMESPACE_ENTER

enum GeoCurveTypeEnum {
    eGeoCurveTypePolygon = 0,
    eGeoCurveTypePolyline,
    // Not in the Type menu; build() still makes Bezier curves for callers that ask.
    eGeoCurveTypeBezier,
};

/** @brief What GeoCurve builds; the defaults are the knobs' defaults. */
struct GeoCurveParams {
    GeoCurveTypeEnum type = eGeoCurveTypePolyline;
    std::int32_t order = kGeoBezierDefaultOrder;
    // Closes a polyline or Bezier curve; a polygon is always closed.
    bool close = false;
};

/**
 * @brief Builds one primitive through a list of points: from a coordinate string, or from the
 * points of the input geometry in point order when it is connected.
 *
 * A polygon needs three points and a polyline two. A Bezier curve needs a point count that
 * makes whole spans: order + k * (order - 1) points when open, k * (order - 1) when closed.
 **/
class GeoCurve
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Points", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOCURVE,
        .label = "GeoCurve",
        .description = "Build a polygon or polyline through a list of points, typed as "
                       "\"x,y,z x,y,z ...\" or taken in order from the points of the input geometry.",
        .grouping = PLUGIN_GROUP_GEOMETRY_CREATE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoCurve.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoCurve(node);
    }

    explicit GeoCurve(NodePtr node);
    virtual ~GeoCurve();

    /**
     * @brief Parses whitespace-separated "x,y" or "x,y,z" terms (z is 0 for two numbers). False
     * with @p error set for a term that is anything else.
     **/
    static bool parseCoordinates(const std::string& text,
                                 std::vector<std::array<double, 3>>* points,
                                 std::string* error);

    /** @brief Appends the primitive through @p points to @p builder; false with @p error set when they do not make one. */
    static bool build(GeoDetailBuilder& builder,
                      const GeoCurveParams& params,
                      const std::vector<std::array<double, 3>>& points,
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

    void updateVisibility();

    KnobChoiceWPtr _type;
    KnobIntWPtr _order;
    KnobBoolWPtr _close;
    KnobStringWPtr _coordinates;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoCurve_h
