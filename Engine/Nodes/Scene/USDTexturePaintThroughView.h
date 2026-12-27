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

#ifndef Engine_Nodes_Scene_USDTexturePaintThroughView_h
#define Engine_Nodes_Scene_USDTexturePaintThroughView_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PaintThrough.h"
#include "Engine/RectD.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDTEXTUREPAINTTHROUGHVIEW "USDTexturePaintThroughView"
#define PLUGINID_NATRON_GEOTEXTUREPAINTTHROUGHVIEW "GeoTexturePaintThroughView"

#define kUSDTexturePaintThroughViewInputScene 0
#define kUSDTexturePaintThroughViewInputImage 1
// Only GeoTexturePaintThroughView has it: the scene its Camera mode finds the camera in.
#define kUSDTexturePaintThroughViewInputCamera 2

#define kUSDTexturePaintThroughViewParamCameraToWorld "cameraToWorld"
#define kUSDTexturePaintThroughViewParamViewHeight "viewHeight"
#define kUSDTexturePaintThroughViewParamAspect "aspect"
#define kUSDTexturePaintThroughViewParamOrthographic "orthographic"
#define kUSDTexturePaintThroughViewParamNearClip "nearClip"
#define kUSDTexturePaintThroughViewParamFarClip "farClip"
#define kUSDTexturePaintThroughViewParamPrimPattern "primPattern"
#define kUSDTexturePaintThroughViewParamProjection "projection"
#define kUSDTexturePaintThroughViewParamCameraPath "cameraPath"
#define kUSDTexturePaintThroughViewParamFitMode "fitMode"
#define kUSDTexturePaintThroughViewParamTranslate "translate"
#define kUSDTexturePaintThroughViewParamRotate "rotate"
#define kUSDTexturePaintThroughViewParamScale "scale"

NATRON_NAMESPACE_ENTER

namespace SceneRaster {
struct ExplicitCamera;
}

/**
 * @brief A paint-through input of a texture paint node's session, as its Reveal and Clone strokes read
 * it: an image over the session's paint space (USDTexturePaintView::paintSpaceBounds of the
 * session camera's aspect).
 *
 * In Viewport projection the Image input is fitted to the paint space's height and centred, unplaced: a
 * stroke's own Transform carries the placement it was painted with. In Camera projection each pixel
 * holds the Image input as the scene camera at Camera Path projects it onto the meshes Prim
 * Pattern selects, seen through the session camera; pixels with no mesh, or whose surface point is
 * behind that camera or outside its frame, are transparent black. An empty Camera Path stands for
 * the first camera of the scene. With no scene, or no camera at the path, the view is transparent
 * black and the node posts a warning naming the path.
 *
 * The Image input is read whole, over its region of definition, or over the project format when
 * that region is infinite.
 *
 * Internal: the texture paint node creates one per session and input, outside the project, and keeps its
 * knobs in step with the session and the input's knobs.
 **/
class USDTexturePaintThroughView
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
        InputSpec { .label = "Image" },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDTEXTUREPAINTTHROUGHVIEW,
        .label = "USDTexturePaintThroughView",
        .description = "A paint-through input of a USDTexturePaint session, placed on the session's view or projected "
                       "through a scene camera onto its meshes, which the session's Reveal and Clone strokes read.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .internal = true,
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDTexturePaintThroughView(node);
    }

    explicit USDTexturePaintThroughView(NodePtr node);

    virtual ~USDTexturePaintThroughView();

    virtual LayerKnobSpec getLayerKnobSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return LayerKnobSpec();
    }

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The scene input is read by the node itself, not pulled as an image.
    virtual FramesNeededMap getFramesNeeded(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    // Main thread. Only the values that differ are set, so an unchanged view keeps its cached image.
    void setCamera(const SceneRaster::ExplicitCamera& camera);
    void setPrimPattern(const std::string& pattern);
    void setProjection(PaintThrough::ProjectionEnum projection);
    void setCameraPath(const std::string& path);
    void setFitMode(PaintThrough::FitModeEnum fit);

    /**
     * @brief Places the Image input in Viewport projection. A session's view is never placed: its strokes
     * carry their own Transform. Only a preview sets this.
     **/
    void setPlacement(const PaintThrough::Placement& placement);

    // The session camera's aspect, width over height.
    double getAspect() const WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;

    /**
     * @brief The canonical region of the Image input that is read: its region of definition, or
     * the project format when that is infinite. False with *error set when there is neither.
     **/
    bool inputRegion(double time, ViewIdx view, RectD* region, std::string* error) WARN_UNUSED_RETURN;

    /**
     * @brief The view over window, a part of pixels, the paint space at mipmapLevel, as 4
     * floats per pixel, row-major and bottom-up. image is the Image input over imageRegion, its
     * canonical region, w by h, 4 floats per pixel and bottom-up. False with *error set when the
     * scene cannot be used, and with *error empty when cancelled. *warning is set when the view is
     * transparent for want of a scene or a camera.
     **/
    bool renderView(double time,
                    ViewIdx view,
                    unsigned int mipmapLevel,
                    const RectI& pixels,
                    const RectI& window,
                    const std::vector<float>& image,
                    int w,
                    int h,
                    const RectD& imageRegion,
                    const std::function<bool()>& cancelled,
                    std::vector<float>* rgba,
                    std::string* warning,
                    std::string* error);

    KnobDoubleWPtr _cameraToWorld;
    KnobDoubleWPtr _viewHeight;
    KnobDoubleWPtr _aspect;
    KnobBoolWPtr _orthographic;
    KnobDoubleWPtr _nearClip;
    KnobDoubleWPtr _farClip;
    KnobStringWPtr _primPattern;
    KnobChoiceWPtr _projection;
    KnobStringWPtr _cameraPath;
    KnobChoiceWPtr _fitMode;
    KnobDoubleWPtr _translate;
    KnobDoubleWPtr _rotate;
    KnobDoubleWPtr _scale;
};

// The paint-through view of GeoTexturePaint: its geometry, and the scene its Camera mode finds the camera in.
class GeoTexturePaintThroughView
    : public USDTexturePaintThroughView {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Geometry", .kind = eDataKindGeometry, .optional = true },
        InputSpec { .label = "Image" },
        InputSpec { .label = "Camera", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOTEXTUREPAINTTHROUGHVIEW,
        .label = "GeoTexturePaintThroughView",
        .description = "A paint-through input of a GeoTexturePaint session, placed on the session's view or projected "
                       "through a camera of the Camera scene onto its polygons, which the session's Reveal and Clone "
                       "strokes read.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .internal = true,
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoTexturePaintThroughView(node);
    }

    explicit GeoTexturePaintThroughView(NodePtr node)
        : USDTexturePaintThroughView(node)
    {
    }

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDTexturePaintThroughView_h
