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

#ifndef Engine_Nodes_Geometry_GeoBend_h
#define Engine_Nodes_Geometry_GeoBend_h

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
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOBEND "GeoBend"

#define kGeoBendParamGroup "group"
#define kGeoBendParamCaptureOrigin "captureOrigin"
#define kGeoBendParamCaptureDirection "captureDirection"
#define kGeoBendParamCaptureLength "captureLength"
#define kGeoBendParamLimitToRegion "limitDeformationToCaptureRegion"
#define kGeoBendParamBend "bend"
#define kGeoBendParamUseUpVector "useUpVector"
#define kGeoBendParamUpVector "upVector"
#define kGeoBendParamTwist "twist"
#define kGeoBendParamTaper "taper"
#define kGeoBendParamSquashStretch "squashStretch"
#define kGeoBendParamVolumePreservation "volumePreservation"
#define kGeoBendParamModifyVectors "modifyVectors"

NATRON_NAMESPACE_ENTER

struct GeoBendParams {
    // A point group pattern (see geoSelectGroupAs()); empty selects every point.
    std::string group;
    std::array<double, 3> captureOrigin = { 0., 0., 0. };
    std::array<double, 3> captureDirection = { 0., 1., 0. };
    double captureLength = 1.;
    bool limitToRegion = true;
    double bendDegrees = 45.;
    bool useUpVector = false;
    std::array<double, 3> upVector = { 0., 0., 1. };
    double twistDegrees = 0.;
    // Scale across the axis at the far end of the capture region; 1 at its start.
    double taper = 1.;
    // Scale along the axis.
    double squashStretch = 1.;
    // 0 leaves the cross-section alone, 1 scales it by 1/sqrt(squashStretch) so the volume stays constant.
    double volumePreservation = 0.;
    // Rotate the vector and normal typed point attributes with the local frame.
    bool modifyVectors = true;
};

/**
 * @brief Bends, twists, tapers and stretches the selected points about a capture axis.
 *
 * The capture frame runs along captureDirection from captureOrigin for captureLength. The axis
 * curves toward the up vector (the component of upVector across the direction; any
 * perpendicular when it is not used or is parallel to the direction) in an arc whose length is
 * the stretched capture length and whose total angle is the bend. Taper and twist grow
 * linearly along the region. With limitToRegion, points before the start or past the end
 * follow the frame at that end rigidly.
 *
 * Fails, with *errorMessage set, for a malformed group pattern, a zero direction or a
 * non-positive length or squashStretch.
 **/
bool geoBend(GeoDetailBuilder& detail,
             const GeoBendParams& params,
             std::string* errorMessage);

/**
 * @brief Bends, twists and tapers the selected points about a capture axis.
 **/
class GeoBend
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOBEND,
        .label = "GeoBend",
        .description = "Bend, twist, taper and stretch points about a capture axis, optionally "
                       "limited to the capture region, rotating normals and other vectors with them.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoBend.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoBendParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoBend(node);
    }

    explicit GeoBend(NodePtr node);

    virtual ~GeoBend();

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

    GeoBendParams readParams(double time,
                             ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobDoubleWPtr _captureOrigin;
    KnobDoubleWPtr _captureDirection;
    KnobDoubleWPtr _captureLength;
    KnobBoolWPtr _limitToRegion;
    KnobDoubleWPtr _bend;
    KnobBoolWPtr _useUpVector;
    KnobDoubleWPtr _upVector;
    KnobDoubleWPtr _twist;
    KnobDoubleWPtr _taper;
    KnobDoubleWPtr _squashStretch;
    KnobDoubleWPtr _volumePreservation;
    KnobBoolWPtr _modifyVectors;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoBend_h
