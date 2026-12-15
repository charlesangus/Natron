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

#ifndef Engine_Nodes_Geometry_GeoConnectivityNode_h
#define Engine_Nodes_Geometry_GeoConnectivityNode_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOCONNECTIVITY "GeoConnectivity"

#define kGeoConnectivityParamConnectivityType "connectivityType"
#define kGeoConnectivityParamAttribute "attribute"
#define kGeoConnectivityParamAttributeType "attributeType"
#define kGeoConnectivityParamPrefix "prefix"
#define kGeoConnectivityParamUseUVConnectivity "useUVConnectivity"
#define kGeoConnectivityParamUVAttribute "uvAttribute"
#define kGeoConnectivityParamPrimitiveConnection "primitiveConnection"

NATRON_NAMESPACE_ENTER

enum GeoConnectivityTypeEnum {
    eGeoConnectivityTypePoint = 0,
    eGeoConnectivityTypePrimitive,
};

enum GeoConnectivityAttributeTypeEnum {
    eGeoConnectivityAttributeInteger = 0,
    eGeoConnectivityAttributeString,
};

enum GeoConnectivityConnectionEnum {
    eGeoConnectivitySharedPoints = 0,
    eGeoConnectivitySharedEdges,
};

struct GeoConnectivityNodeParams {
    GeoConnectivityTypeEnum type = eGeoConnectivityTypePrimitive;
    std::string attribute = "class";
    GeoConnectivityAttributeTypeEnum attributeType = eGeoConnectivityAttributeInteger;
    // Put before the piece number in a string attribute.
    std::string prefix = "piece";
    bool useUVConnectivity = false;
    // The vertex attribute whose first two components say which vertices are the same on a
    // texture map.
    std::string uvAttribute = "uv";
    GeoConnectivityConnectionEnum primitiveConnection = eGeoConnectivitySharedPoints;
};

/**
 * @brief Numbers the connected pieces of the geometry and writes the number to an attribute of
 * the points or primitives. Pieces are numbered from 0 in the order of their lowest element, so
 * the same topology always gets the same numbers.
 *
 * Points are connected when a primitive uses both. Primitives are connected when they share a
 * point, or with Shared Edges, an edge. With UV connectivity two vertices are the same only when
 * they use the same point and have equal uv, so the pieces are the islands of the texture map:
 * a point on the border between islands takes the piece of its first vertex.
 *
 * Fails, with *errorMessage set, for an empty or P output name or a uv attribute that is
 * missing, not numeric or has fewer than two components.
 **/
bool geoComputeConnectivity(GeoDetailBuilder& detail,
                            const GeoConnectivityNodeParams& params,
                            std::string* errorMessage);

/**
 * @brief Numbers the connected pieces of the geometry in an attribute.
 **/
class GeoConnectivityNode
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOCONNECTIVITY,
        .label = "Connectivity",
        .description = "Number the connected pieces of the geometry and store the number on each "
                       "point or primitive, as an integer or as text.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoConnectivity.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoConnectivityNode(node);
    }

    explicit GeoConnectivityNode(NodePtr node);

    virtual ~GeoConnectivityNode();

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

    GeoConnectivityNodeParams readParams(double time,
                                         ViewSpec view) const;
    void updateEnabled();

    KnobChoiceWPtr _connectivityType;
    KnobStringWPtr _attribute;
    KnobChoiceWPtr _attributeType;
    KnobStringWPtr _prefix;
    KnobBoolWPtr _useUVConnectivity;
    KnobStringWPtr _uvAttribute;
    KnobChoiceWPtr _primitiveConnection;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoConnectivityNode_h
