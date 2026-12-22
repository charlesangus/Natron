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

#ifndef Engine_Nodes_Geometry_GeoUVProject_h
#define Engine_Nodes_Geometry_GeoUVProject_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOUVPROJECT "GeoUVProject"

#define kGeoUVProjectParamGroup "group"
#define kGeoUVProjectParamGroupType "groupType"
#define kGeoUVProjectParamProjection "projection"
#define kGeoUVProjectParamAxis "axis"
#define kGeoUVProjectParamTranslate "translate"
#define kGeoUVProjectParamRotate "rotate"
#define kGeoUVProjectParamScale "scale"
#define kGeoUVProjectParamFitToBounds "fitToBounds"
#define kGeoUVProjectParamCameraPath "cameraPath"
#define kGeoUVProjectParamFitMode "fitMode"
#define kGeoUVProjectParamUseFrameHold "useFrameHold"
#define kGeoUVProjectParamFrameHold "frameHold"
#define kGeoUVProjectParamInvertU "invertU"
#define kGeoUVProjectParamInvertV "invertV"
#define kGeoUVProjectParamUVAttribute "UVAttribute"
#define kGeoUVProjectParamAttributeClass "attributeClass"

NATRON_NAMESPACE_ENTER

enum GeoUVProjectionEnum {
    eGeoUVProjectionPlanar = 0,
    eGeoUVProjectionCamera,
};

enum GeoUVAxisEnum {
    eGeoUVAxisX = 0,
    eGeoUVAxisY,
    eGeoUVAxisZ,
};

struct GeoUVProjectParams {
    // A group pattern (see geoResolveGroupSelection()); empty selects every element of attributeClass.
    std::string group;
    // Points or primitives; nullopt guesses the class from the group.
    std::optional<GeoSelectionClassEnum> groupType;
    GeoUVProjectionEnum projection = eGeoUVProjectionPlanar;
    GeoUVAxisEnum axis = eGeoUVAxisZ;
    std::array<double, 3> translate = { 0., 0., 0. };
    // Degrees about X, then Y, then Z.
    std::array<double, 3> rotate = { 0., 0., 0. };
    std::array<double, 3> scale = { 1., 1., 1. };
    bool fitToBounds = false;
    bool invertU = false;
    bool invertV = false;
    std::string uvAttribute = "uv";
    // eGeoAttribClassVertex or eGeoAttribClassPoint.
    GeoAttribClassEnum attributeClass = eGeoAttribClassVertex;
    // For the camera projection: world points as row vectors [x y z 1] to the camera's frame,
    // 0 to 1 across it after dividing by w.
    std::array<double, 16> cameraWorldToFrame = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };
};

/**
 * @brief Writes the attribute params.uvAttribute (float32 x3, w = 0, unless one with two or more
 * numeric components exists, whose first two are overwritten) of class params.attributeClass on the
 * elements params.group selects (see geoResolveGroupSelection(), read as points or primitives).
 * An empty group selects every element of the attribute class: every live point, including those
 * no primitive uses, or every live vertex. Point group: the selected points, or for the vertex
 * class the vertices on them. Primitive group: the points those primitives use, or their
 * vertices; points no primitive uses are never selected.
 * Elements outside the selection keep their uv.
 *
 * Both projections map a position to one uv, so every vertex of a point gets the same uv and the
 * point class loses nothing: a point shared by several selected vertices is written once, with the
 * uv of its position, and a point shared with primitives outside the group is written too, which
 * changes the uv those primitives see. Writing vertices, a point attribute of the name is removed,
 * its values seeding the vertices not written; writing points, a vertex attribute of the name,
 * which would shadow the point one, is removed, and when the point attribute is made, a point not
 * written takes the value its lowest-numbered vertex had.
 *
 * Planar: the plane is the unit square centred on translate, rotated and scaled, seen down the
 * axis from its positive side, so a point at its centre gets (0.5, 0.5). Looking down Z, u runs
 * along X and v along Y; down X, along -Z and Y; down Y, along X and -Z. Fit To Bounds then
 * stretches the projected vertices' bounding box to fill 0 to 1. Camera: the frame position
 * through cameraWorldToFrame. Fails, with *errorMessage set, for a malformed group pattern or
 * an empty attribute name.
 **/
bool projectGeoUVs(GeoDetailBuilder& detail,
                   const GeoUVProjectParams& params,
                   std::string* errorMessage);

/**
 * @brief Writes texture coordinates by projecting points onto a plane or through a camera.
 **/
class GeoUVProject
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
        InputSpec { .label = "Camera", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOUVPROJECT,
        .label = "GeoUVProject",
        .description = "Write texture coordinates (uv) on the vertices of the input geometry, or on its points, by "
                       "projecting its points onto a plane, placed by an axis, translate, rotate and scale, or "
                       "through a camera taken from the scene on the Camera input. The camera projection maps its "
                       "frame to 0 to 1, so an image the camera sees lands where it saw it. The uv depends only on "
                       "a point's position, so writing points gives the same texture coordinates as writing "
                       "vertices; a point shared with elements outside the group changes their uv too.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoUVProject.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoUVProjectParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
        .geoGroupTypeKnob = kGeoUVProjectParamGroupType,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoUVProject(node);
    }

    explicit GeoUVProject(NodePtr node);

    virtual ~GeoUVProject();

    /**
     * @brief For the planar projection, one handle on translate, rotate and scale at the plane's
     * centre, with the projected square as its outline; none for the camera projection, which the
     * camera places.
     **/
    virtual bool getGeoNodeHandles(double time,
                                   std::vector<GeoNodeHandle>* handles) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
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

    GeoUVProjectParams readParams(double time,
                                  ViewSpec view) const;
    double getFormatAspect() const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _projection;
    KnobChoiceWPtr _axis;
    KnobDoubleWPtr _translate;
    KnobDoubleWPtr _rotate;
    KnobDoubleWPtr _scale;
    KnobBoolWPtr _fitToBounds;
    KnobStringWPtr _cameraPath;
    KnobChoiceWPtr _format;
    KnobIntWPtr _formatSize;
    KnobDoubleWPtr _formatPar;
    KnobChoiceWPtr _fitMode;
    KnobBoolWPtr _useFrameHold;
    KnobDoubleWPtr _frameHold;
    KnobBoolWPtr _invertU;
    KnobBoolWPtr _invertV;
    KnobStringWPtr _uvAttribute;
    KnobChoiceWPtr _attributeClass;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoUVProject_h
