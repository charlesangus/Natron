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

#ifndef Engine_Nodes_Scene_Utility_UtilityDeepBuffer_h
#define Engine_Nodes_Scene_Utility_UtilityDeepBuffer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderBuffer.h>

#include "Global/Macros.h"

#include "Engine/DeepCompaction.h"
#include "Engine/Nodes/Scene/HydraDeepBuffer.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What a deep frame is compacted with, and how many fragments each pixel keeps while it renders.
 **/
struct UtilityDeepSettings {
    DeepCompaction::Settings compaction;
    // The Working Samples: the bins of each pixel while the frame renders, before compaction.
    std::uint32_t workingSamples = kWavefrontDefaultDeepSlots;
    // Whether the samples are only Z, ZBack and A (HydraDeepBuffer::opacityChannelNames()), set by the deep AOV's
    // binding rather than by a render setting.
    bool opacityOnly = false;
    // Whether the host reads none of the flat AOVs bound beside the deep AOV, so that their pass is not drawn; set by
    // the deep AOV's binding.
    bool flatUnread = false;
    // Whether the frame has volumes, whose fragments span depths; set from the scene rather than by a render setting.
    bool volumes = false;

    bool operator==(const UtilityDeepSettings& other) const
    {
        return opacityOnly == other.opacityOnly && flatUnread == other.flatUnread && volumes == other.volumes && compaction.mergeDistance == other.compaction.mergeDistance && compaction.maxSamples == other.compaction.maxSamples
            && compaction.alphaCull == other.compaction.alphaCull && compaction.occlusionCutoff == other.compaction.occlusionCutoff
            && workingSamples == other.workingSamples;
    }
};

/**
 * @brief One per-sample AOV of a deep frame: its channels, "<layer>.<channel>", read from the floats of a bin
 * that follow its base floats.
 **/
struct UtilityDeepAovChannels {
    std::vector<std::string> names;
    // Where the first of its floats lies among a bin's AOV floats.
    std::size_t firstFloat = 0;
    // How its values reach a sample: a sum weighted and premultiplied by alpha, scaled as the sample's colour is (Mean), the value of the heavier
    // contributor (Closest), a colour added over the pixel's samples (Colour), or such an id kept as its int32 bits (Id).
    enum KindEnum {
        eMean,
        eClosest,
        eColour,
        eId
    } kind
        = eMean;
};

/**
 * @brief The per-sample AOVs of the bins a frame with deep holds, in the order of their floats: the data and lighting
 * AOVs of aovs, then its light groups. primvarName is the full name the bound primvar AOV was bound by, or empty.
 **/
std::vector<UtilityDeepAovChannels> utilityDeepAovChannels(const WavefrontAovs& aovs,
                                                           const std::string& primvarName);

/**
 * @brief Sets settings' opacityOnly and flatUnread from the aovSettings of the deep AOV's binding: kHydraDeepAovSettingContent
 * as a string or a token, and kHydraDeepAovSettingFlatUnread as a bool. A key that is missing or holds anything else
 * leaves its field false.
 **/
void utilityDeepBindingSettings(const PXR_NS::HdAovSettingsMap& aovSettings,
                                UtilityDeepSettings* settings);

/**
 * @brief The render buffer of the `deep` AOV: it keeps no pixels, but the fragments of its frame, which Resolve() turns
 * into the samples of each pixel front to back, compacted, and GetResource() hands out as a HydraDeepBuffer in a VtValue.
 **/
class UtilityDeepBuffer : public PXR_NS::HdRenderBuffer {
public:
    explicit UtilityDeepBuffer(const PXR_NS::SdfPath& id);
    virtual ~UtilityDeepBuffer();

    virtual void Sync(PXR_NS::HdSceneDelegate* sceneDelegate,
                      PXR_NS::HdRenderParam* renderParam,
                      PXR_NS::HdDirtyBits* dirtyBits) OVERRIDE;
    virtual void Finalize(PXR_NS::HdRenderParam* renderParam) OVERRIDE;

    virtual bool Allocate(const PXR_NS::GfVec3i& dimensions,
                          PXR_NS::HdFormat format,
                          bool multiSampled) OVERRIDE;
    virtual unsigned int GetWidth() const OVERRIDE;
    virtual unsigned int GetHeight() const OVERRIDE;
    virtual unsigned int GetDepth() const OVERRIDE;
    virtual PXR_NS::HdFormat GetFormat() const OVERRIDE;
    virtual bool IsMultiSampled() const OVERRIDE;
    // Null: the samples are not an image; GetResource() has them.
    virtual void* Map() OVERRIDE;
    virtual void Unmap() OVERRIDE;
    virtual bool IsMapped() const OVERRIDE;
    // Nothing to do: frameDrawn() builds the samples, on the frame's thread.
    virtual void Resolve() OVERRIDE;
    virtual bool IsConverged() const OVERRIDE;
    // A HydraDeepBuffer in a VtValue once frameDrawn() has built the samples, and until then why there are none, as a
    // std::string.
    virtual PXR_NS::VtValue GetResource(bool multiSampled) const OVERRIDE;

    void setConverged(bool converged);

    /**
     * @brief Drops the last frame's samples. Called with no frame running.
     **/
    void clear();

    /**
     * @brief Sizes the bins to the buffer and zeroes them for a frame of aovs, which hold the deep AOV, and returns
     * them for a film to give the executor. Null when the buffer has no size. Called with no frame running.
     **/
    const WavefrontDeepBins* beginFrame(const WavefrontAovs& aovs,
                                        const std::string& primvarName,
                                        const UtilityDeepSettings& settings);

    // Zeroes the bins for a frame that starts over, as on the CPU after the GPU gave up part way.
    void restartFrame();

    /**
     * @brief The frame has drawn all its fragments: builds the samples GetResource() hands out, on the caller's
     * thread, so that the host's cancel, which sets cancel, cuts it short. A build cut short leaves no samples. cancel
     * may be null.
     **/
    void frameDrawn(const std::atomic<bool>* cancel = nullptr);

    // Why GetResource() has nothing, or "" when it has the samples; for the error of a deep frame that gave none.
    std::string describeState() const;

    // The floats of each pixel of the bins: what a reader that counts the bins' memory has to know.
    std::size_t binFloatsPerPixel() const;

private:
    mutable std::mutex _mutex;
    unsigned int _width = 0;
    unsigned int _height = 0;
    PXR_NS::HdFormat _format = PXR_NS::HdFormatInvalid;
    bool _converged = false;
    bool _ready = false;
    bool _resolveCancelled = false;
    WavefrontDeepBins _bins;
    std::vector<float> _storage;
    std::vector<UtilityDeepAovChannels> _aovChannels;
    UtilityDeepSettings _settings;
    std::shared_ptr<HydraDeepBuffer> _resolved;

    // False when cancel was set before every row was built.
    bool resolveLocked(const std::atomic<bool>* cancel);
    std::string describeStateLocked() const;

    virtual void _Deallocate() OVERRIDE;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityDeepBuffer_h
