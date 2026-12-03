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

#ifndef Engine_Nodes_Deep_DeepWorldPosition_h
#define Engine_Nodes_Deep_DeepWorldPosition_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <list>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPWORLDPOSITION "DeepWorldPosition"

#define kDeepWorldPositionParamOutputLayer "outputLayer"
#define kDeepWorldPositionParamDepthSample "depthSample"
#define kDeepWorldPositionParamPremultipliedOutput "premultipliedOutput"
#define kDeepWorldPositionParamCameraPath "cameraPath"
#define kDeepWorldPositionParamFitMode "fitMode"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepWorldPositionInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
    InputSpec { .label = "Camera", .kind = eDataKindScene, .optional = true },
};

/**
 * @brief Writes every deep sample's world-space position into a layer: the sample's depth,
 * taken along the camera's view axis, is unprojected through the camera on the Camera input
 * at the sample's pixel centre. The first three channels of Output Layer, P by default, get x, y
 * and z and any further channel gets 0, the layer being added when the Source lacks it; a colour
 * layer gets R, G and B, alpha being left alone. Every other channel passes through.
 *
 * With nothing on Camera the node shows an error and passes its input through unchanged. When
 * a connected camera does not resolve, it shows an error and passes the input through with the
 * Output Layer channels it lacks added as zeros, since getDeepLayers() advertises them.
 **/
class DeepWorldPosition
    : public NativeEffectBase {
public:
    enum DepthSampleEnum {
        eDepthSampleFront = 0,
        eDepthSampleBack,
        eDepthSampleAverage
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepWorldPosition(node);
    }

    explicit DeepWorldPosition(NodePtr node)
        : NativeEffectBase(node)
        , _outputLayer()
        , _registrySignatureMutex()
        , _registrySignature()
        , _depthSample()
        , _premultipliedOutput()
        , _cameraPath()
        , _fitMode()
    {
    }

    virtual void onChannelsSelectorRefreshed() OVERRIDE FINAL;

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getDeepLayers(double time, ViewIdx view, std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

    /**
     * @brief The depth a sample is placed at: its front, its back, or halfway between.
     **/
    static float sampleDepth(DepthSampleEnum mode, float zFront, float zBack) WARN_UNUSED_RETURN;

    /**
     * @brief The world position of the point at @p depth along the camera's view axis that
     * the camera sees at frame coordinates (@p u, @p v), 0 to 1 across the frame with v up.
     * The matrices are GeoCameraProjection::cameraMatrices()'s, row-major. Works for
     * perspective and orthographic cameras alike, by solving for the camera-space x and y that
     * project to (u, v) at z = -depth. False, leaving @p world alone, for a degenerate camera.
     **/
    static bool unproject(const std::array<double, 16>& cameraToWorld,
                          const std::array<double, 16>& cameraToFrame,
                          double u,
                          double v,
                          double depth,
                          double world[3]) WARN_UNUSED_RETURN;

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPWORLDPOSITION,
        .label = "DeepWorldPosition",
        .description = "Write every deep sample's world-space position into Output Layer, "
                       "unprojecting its depth through the camera on the Camera input at the "
                       "sample's pixel. The first three channels of the layer get x, y and z; "
                       "the default P layer is added when the input lacks it. "
                       "Depth Sample picks the depth used for samples with a thickness, and "
                       "Premultiplied Output multiplies the position by the sample's alpha.",
        .grouping = PLUGIN_GROUP_DEEP_UTILITY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-world-position.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepWorldPositionInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The deep channels Output Layer names, in the layer's channel order; empty for None.
     **/
    std::vector<std::string> outputChannels(double time, ViewIdx view) WARN_UNUSED_RETURN;

    KnobLayerSelectWPtr _outputLayer;
    mutable std::mutex _registrySignatureMutex;
    std::string _registrySignature;
    KnobChoiceWPtr _depthSample;
    KnobBoolWPtr _premultipliedOutput;
    KnobStringWPtr _cameraPath;
    KnobChoiceWPtr _fitMode;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepWorldPosition_h
