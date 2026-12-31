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

#ifndef Engine_Nodes_Geometry_GeoFrustumCull_h
#define Engine_Nodes_Geometry_GeoFrustumCull_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <optional>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/FrustumCullTest.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOFRUSTUMCULL "GeoFrustumCull"

#define kGeoFrustumCullParamGroup "group"
#define kGeoFrustumCullParamGroupType "groupType"
#define kGeoFrustumCullParamMethod "method"
#define kGeoFrustumCullParamCameraPath "cameraPath"
#define kGeoFrustumCullParamPadding "padding"
#define kGeoFrustumCullParamBackOffset "backOffset"
#define kGeoFrustumCullParamLimitDistance "limitDistance"
#define kGeoFrustumCullParamMinDistance "minDistance"
#define kGeoFrustumCullParamMaxDistance "maxDistance"

NATRON_NAMESPACE_ENTER

enum GeoFrustumCullMethodEnum {
    eGeoFrustumCullMethodPoints = 0,
    eGeoFrustumCullMethodPrimitives,
};

/** @brief What GeoFrustumCull culls; the defaults are the knobs' defaults. */
struct GeoFrustumCullParams {
    std::string group;
    // The class the group is read in; nullopt guesses it from the group.
    std::optional<GeoSelectionClassEnum> groupType;
    GeoFrustumCullMethodEnum method = eGeoFrustumCullMethodPoints;
    std::string cameraPath;
    double padding = 0.;
    double backOffset = 1.;
    FrustumCullLimitEnum limit = eFrustumCullLimitNone;
    double minDistance = 100.;
    double maxDistance = 1000.;
};

/**
 * @brief Removes or hides what a camera does not see.
 *
 * Points deletes the points of the group outside the camera's frustum, and every primitive
 * using one. Primitives sets kGeoViewportLodAttr to "hidden" on the packed primitives of the
 * group whose anchor point is outside, keeping them in the geometry; the other primitives keep
 * whatever value they had. Other primitive types cannot be hidden and are left as they are.
 * Motion blur is not accounted for: Padding widens the frame to keep what moves into it.
 **/
class GeoFrustumCull
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Points", .kind = eDataKindGeometry, .optional = false },
        InputSpec { .label = "Camera", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOFRUSTUMCULL,
        .label = "GeoFrustumCull",
        .description = "Delete the points a camera on the Camera input does not see, or hide the packed primitives "
                       "outside its view, optionally also culling by distance from the camera.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoFrustumCull.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoFrustumCullParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
        .geoGroupTypeKnob = kGeoFrustumCullParamGroupType,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoFrustumCull(node);
    }

    explicit GeoFrustumCull(NodePtr node);
    virtual ~GeoFrustumCull();

    /**
     * @brief Culls @p builder per @p params through @p test. *info, when given, gets a note for
     * the user, such as that the selection holds primitives Primitives cannot hide. False with
     * @p error set for a malformed pattern.
     **/
    static bool cull(GeoDetailBuilder& builder,
                     const GeoFrustumCullParams& params,
                     const FrustumCullTest& test,
                     std::string* info,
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
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoFrustumCullParams readParams(double time,
                                    ViewSpec view) const;
    double getFormatAspect() const;
    void updateVisibility();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _method;
    KnobStringWPtr _cameraPath;
    KnobDoubleWPtr _padding;
    KnobDoubleWPtr _backOffset;
    KnobChoiceWPtr _limitDistance;
    KnobDoubleWPtr _minDistance;
    KnobDoubleWPtr _maxDistance;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoFrustumCull_h
