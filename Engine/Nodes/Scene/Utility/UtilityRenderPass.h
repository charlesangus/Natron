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

#ifndef Engine_Nodes_Scene_Utility_UtilityRenderPass_h
#define Engine_Nodes_Scene_Utility_UtilityRenderPass_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderPass.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityCryptomatte.h"
#include "Engine/Nodes/Scene/Utility/UtilityDeepBuffer.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"

NATRON_NAMESPACE_ENTER

class UtilityRenderParam;

/**
 * @brief Writes tiles to the Utility buffers bound under the names the registry of UtilityAovs.h knows: the
 * filtered AOVs take the weighted mean of a pixel's samples, the others its heaviest sample. aovs() is every such
 * AOV bound; one the executors do not produce keeps its clear value, and has no host pixels made or written.
 **/
class UtilityAovFilm : public WavefrontFilm {
public:
    UtilityAovFilm(const PXR_NS::HdRenderPassAovBindingVector& bindings,
                   bool progressive,
                   std::uint32_t cryptomatteDepth = kWavefrontDefaultCryptomatteDepth);
    virtual ~UtilityAovFilm();

    UtilityAovFilm(const UtilityAovFilm&) = delete;
    UtilityAovFilm& operator=(const UtilityAovFilm&) = delete;

    // A frame's first tiles would otherwise fill whole buffers, which can be hundreds of MB, before any stop is seen.
    virtual bool prepareTiles(const std::atomic<bool>& stop,
                              int threads) OVERRIDE;
    virtual void writeTile(const WavefrontTile& tile) OVERRIDE;
    virtual UtilityRenderBuffer* deviceColor() const OVERRIDE;
    // Null when the frame binds none of depth, prim ids and instance ids.
    virtual UtilityDeviceAovs* deviceAovs() const OVERRIDE;
    virtual bool showsNextPass() OVERRIDE;
    virtual void passDrawn() OVERRIDE;
    virtual void frameDrawn() OVERRIDE;
    virtual WavefrontAovs aovs() const OVERRIDE;

    /**
     * @brief The passes a reader may be shown of done drawn: those published, for a watched frame, whose reader
     * looks again each time the count changes.
     **/
    std::size_t shownPasses(std::size_t done) const;

    // Before the frame starts over on the host: what the device drew is not shown.
    void leaveDevice();

private:
    const std::vector<UtilityRenderBuffer*>& buffersOf(UtilityAov aov) const;
    void publish();

    UtilityAovMask _bound = 0;
    // Indexed by utilityAovIndex(); only the produced AOVs have buffers here.
    std::array<std::vector<UtilityRenderBuffer*>, kUtilityAovCount> _buffers;
    // The bound light groups, by name, and the buffers of each.
    std::vector<PXR_NS::TfToken> _lightGroups;
    std::vector<std::vector<UtilityRenderBuffer*>> _lightGroupBuffers;
    // The Cryptomatte levels' buffers are in _buffers too, but take their pixels from here rather than from samples.
    UtilityCryptomatte _cryptomatte;
    const bool _progressive;
    std::size_t _drawn = 0;
    std::size_t _published = 0;
    std::chrono::steady_clock::time_point _publishedAt;
    bool _showsNext = false;
    bool _showsNextLatched = false;
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<UtilityDeviceAovs> _deviceAovs;
#endif
};

/**
 * @brief The film of the deep AOV: it draws the frame's fragments into the bins of a UtilityDeepBuffer and no
 * pixels, in a pass of its own after the flat AOVs', so that binding deep never changes what they hold. It asks the
 * executor for the colour and the flat film's per-sample AOVs but the Cryptomatte ones, the colour being the
 * fragments' own.
 **/
class UtilityDeepFilm : public WavefrontFilm {
public:
    /**
     * @brief Sizes and zeroes buffer's bins for a frame of flatAovs and the deep AOV. primvarName is the full name the
     * bound primvar AOV was bound by, or empty. cancel, when not null, is the frame's cancel, which cuts short the
     * build of the samples once the frame is drawn.
     **/
    UtilityDeepFilm(UtilityDeepBuffer& buffer,
                    const WavefrontAovs& flatAovs,
                    const std::string& primvarName,
                    const UtilityDeepSettings& settings,
                    const std::atomic<bool>* cancel = nullptr);
    virtual ~UtilityDeepFilm();

    UtilityDeepFilm(const UtilityDeepFilm&) = delete;
    UtilityDeepFilm& operator=(const UtilityDeepFilm&) = delete;

    virtual void writeTile(const WavefrontTile& tile) OVERRIDE;
    virtual WavefrontAovs aovs() const OVERRIDE;
    virtual const WavefrontDeepBins* deepBins() const OVERRIDE;
    virtual void frameDrawn() OVERRIDE;

    // Before the frame starts over on another executor: what the first drew is not kept.
    void restart();

private:
    UtilityDeepBuffer& _buffer;
    WavefrontAovs _aovs;
    const WavefrontDeepBins* _bins;
    const std::atomic<bool>* _cancel;
};

/**
 * @brief Clears the bound AOVs and has the delegate's executor for the device setting draw the scene
 * into them, on the delegate's frame thread, returning at once. Auto draws on the GPU when it can trace
 * rays, and on the CPU when it cannot or when the GPU runs out of memory or is lost mid-frame. A frame is drawn one sample per pixel at a time,
 * each landing whole in the buffers, and only a frame that drew all its samples converges. A frame
 * already in the buffers is not drawn again. A change of what to draw cancels the running frame, and
 * a later Execute() starts the new one when the old has returned.
 **/
class UtilityRenderPass : public PXR_NS::HdRenderPass {
public:
    UtilityRenderPass(PXR_NS::HdRenderIndex* index,
                      const PXR_NS::HdRprimCollection& collection,
                      UtilityRenderParam* renderParam);
    virtual ~UtilityRenderPass();

    virtual bool IsConverged() const OVERRIDE;

private:
    enum class Device {
        Auto,
        Gpu,
        Cpu,
    };

    struct FrameKey {
        Device device = Device::Auto;
        std::uint32_t maxCutouts = 0;
        float volumeStepRate = 0.f;
        bool volumeDomeAmbient = true;
        std::uint32_t maxRayDepth = 0;
        std::uint32_t reflectionDepth = 0;
        std::uint32_t refractionDepth = 0;
        bool domeCameraVisibility = true;
        std::uint64_t version = 0;
        PXR_NS::GfMatrix4d worldToView;
        PXR_NS::GfMatrix4d projection;
        WavefrontRect window;
        WavefrontRect display;
        WavefrontMapping mapping = WavefrontMapping::Camera;
        bool raster = false;
        int rasterSamples = 0;
        WavefrontMotionVectors motionVectors = WavefrontMotionVectors::PixelsPerFrame;
        WavefrontPointShape pointShape = WavefrontPointShape::Disc;
        WavefrontPointBlend pointBlend = WavefrontPointBlend::Opaque;
        std::uint32_t cryptomatteDepth = 0;
        UtilityDeepSettings deep;
        UtilityUnwrapTarget unwrap;
        WavefrontSampling sampling;
        WavefrontMotion motion;
        PXR_NS::HdRenderPassAovBindingVector bindings;

        bool operator==(const FrameKey& other) const;
    };

    // What the subdivided meshes were last diced for.
    struct DicingKey {
        UtilitySubdivisionSettings settings;
        // No view projection for Object space.
        UtilityDicingCamera camera;

        bool operator==(const DicingKey& other) const;
    };

    virtual void _Execute(const PXR_NS::HdRenderPassStateSharedPtr& renderPassState,
                          const PXR_NS::TfTokenVector& renderTags) OVERRIDE;
    // Hydra syncs tasks before rprims, so a subdivision or UV unwrap setting changed here re-syncs the
    // meshes it concerns this frame, as it does the prims a stop cut short.
    virtual void _Sync() OVERRIDE;
    /**
     * @brief Dices the subdivided meshes for the frame about to start, at the rates its dicing camera
     * gives them, coarsened uniformly to fit the scene's triangle budget. Only meshes whose rates or
     * content changed are diced again. False when stopped first, each mesh not yet diced keeping its
     * previous dicing whole for the next call to redo. The dicing camera is framed as state frames
     * the render camera.
     **/
    bool diceMeshes(const PXR_NS::HdRenderPassState& state,
                    const WavefrontFrame& frame,
                    const WavefrontMotion& motion,
                    bool hasCamera,
                    const PXR_NS::HdRenderPassAovBindingVector& bindings);

    UtilityRenderParam* _renderParam;
    std::atomic<bool> _converged { false };
    // What the last frame started draws.
    bool _hasFrame = false;
    FrameKey _frameKey;
    // Guards the two below, and makes a frame's landing and Execute()'s cancelling it exclusive: a
    // frame cancelled as it ends must not report itself finished after the cancel.
    std::mutex _landingMutex;
    bool _frameFinished = false;
    std::string _frameFailure;
    bool _subdivisionSeen = false;
    bool _subdivisionEnabled = false;
    bool _hasDicingKey = false;
    DicingKey _dicingKey;
    UtilityUnwrapTarget _unwrapSeen;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityRenderPass_h
