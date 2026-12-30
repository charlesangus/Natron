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

#ifndef Engine_Nodes_Geometry_GeoAttribTransfer_h
#define Engine_Nodes_Geometry_GeoAttribTransfer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOATTRIBTRANSFER "GeoAttribTransfer"

#define kGeoAttribTransferParamDestinationGroup "destinationGroup"
#define kGeoAttribTransferParamSourceGroup "sourceGroup"
#define kGeoAttribTransferParamPointAttributes "pointAttributes"
#define kGeoAttribTransferParamVertexAttributes "vertexAttributes"
#define kGeoAttribTransferParamPrimitiveAttributes "primitiveAttributes"
#define kGeoAttribTransferParamDetailAttributes "detailAttributes"
#define kGeoAttribTransferParamUseDistanceThreshold "useDistanceThreshold"
#define kGeoAttribTransferParamDistanceThreshold "distanceThreshold"
#define kGeoAttribTransferParamBlendWidth "blendWidth"
#define kGeoAttribTransferParamKernel "kernel"
#define kGeoAttribTransferParamMaxSampleCount "maxSampleCount"
#define kGeoAttribTransferParamMatchP "matchP"

NATRON_NAMESPACE_ENTER

enum GeoAttribTransferKernelEnum {
    eGeoAttribTransferKernelInverseDistance = 0,
    eGeoAttribTransferKernelLinear,
    eGeoAttribTransferKernelUniform,
};

struct GeoAttribTransferParams {
    // Group patterns (see geoSelectGroupAs()). Read over points for point attributes and over
    // primitives for primitive and vertex attributes on the source; over each attribute's own
    // class on the destination. Empty selects every element.
    std::string destinationGroup;
    std::string sourceGroup;
    // Attribute name patterns (space-separated globs, ^ to leave out); empty transfers none.
    std::string pointAttributes = "Cd";
    std::string vertexAttributes;
    std::string primitiveAttributes;
    std::string detailAttributes;
    bool useDistanceThreshold = false;
    double distanceThreshold = 1.;
    // The fraction of the threshold, from its outer edge in, over which the transfer fades out.
    double blendWidth = 0.;
    GeoAttribTransferKernelEnum kernel = eGeoAttribTransferKernelInverseDistance;
    int maxSampleCount = 1;
    // Also moves each matched destination point to the position the source gives it.
    bool matchP = false;
};

/**
 * @brief Copies attributes of @p source onto @p destination by proximity. A destination point
 * takes the weighted blend of its nearest source points (at most maxSampleCount, within the
 * threshold when it is on). A destination primitive takes the value of the source primitive
 * closest to its centroid, and a destination vertex the source vertex values interpolated at the
 * closest surface point to its position. Elements with no source in reach are untouched. An
 * attribute the destination already has keeps its description; one it lacks is created like the
 * source's, holding the source's default where nothing was transferred.
 *
 * Primitive and vertex attributes are read from the source's polygons. A source without any
 * falls back to its nearest points' vertices and primitives and sets *infoMessage.
 *
 * Fails, with *errorMessage set, for a malformed group pattern or for an attribute whose
 * description cannot be reconciled with the destination's (text against numbers, array against
 * single value), naming the attribute.
 **/
bool geoAttribTransfer(GeoDetailBuilder& destination,
                       const GeoDetail& source,
                       const GeoAttribTransferParams& params,
                       std::string* errorMessage,
                       std::string* infoMessage);

/**
 * @brief Transfers attributes from the Source geometry onto the Destination geometry by proximity.
 **/
class GeoAttribTransfer
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Destination", .kind = eDataKindGeometry },
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOATTRIBTRANSFER,
        .label = "GeoAttribTransfer",
        .description = "Copy attributes from the Source geometry onto the Destination geometry by "
                       "proximity. Points take a blend of their nearest source points; primitives and "
                       "vertices take the values of the closest part of the Source's surface. A distance "
                       "threshold limits the reach, with an optional soft edge.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoAttribTransfer.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoAttribTransferParamDestinationGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
        // Source only lends its attributes; Destination is the geometry that gets them.
        .mainInput = 0,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoAttribTransfer(node);
    }

    explicit GeoAttribTransfer(NodePtr node);

    virtual ~GeoAttribTransfer();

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

    GeoAttribTransferParams readParams(double time,
                                       ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _destinationGroup;
    GeoGroupKnobs _sourceGroup;
    KnobStringWPtr _pointAttributes;
    KnobStringWPtr _vertexAttributes;
    KnobStringWPtr _primitiveAttributes;
    KnobStringWPtr _detailAttributes;
    KnobBoolWPtr _useDistanceThreshold;
    KnobDoubleWPtr _distanceThreshold;
    KnobDoubleWPtr _blendWidth;
    KnobChoiceWPtr _kernel;
    KnobIntWPtr _maxSampleCount;
    KnobBoolWPtr _matchP;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribTransfer_h
