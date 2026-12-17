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

#ifndef Engine_Nodes_Keyer_Cryptomatte_h
#define Engine_Nodes_Keyer_Cryptomatte_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Deep/DeepReadWorker.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Keyer/CryptomatteSupport.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"

#define PLUGINID_NATRON_CRYPTOMATTE "Cryptomatte"
#define PLUGIN_MAJOR_NATRON_CRYPTOMATTE 1

#define kCryptomatteParamLayer "layer"
#define kCryptomatteParamMatteList "matteList"
#define kCryptomatteParamPick "pick"
#define kCryptomatteParamRemove "remove"
#define kCryptomatteParamMatteOnly "matteOnly"
#define kCryptomatteParamSingleSelection "singleSelection"
#define kCryptomatteParamOutputChannel "outputChannel"
#define kCryptomatteParamPreviewMode "previewMode"

#define kCryptomatteOutputChannelRed "red"
#define kCryptomatteOutputChannelGreen "green"
#define kCryptomatteOutputChannelBlue "blue"
#define kCryptomatteOutputChannelAlpha "alpha"

#define kCryptomatteInputSource 0
#define kCryptomatteInputMask 1

// The rank layers the GPU kernel binds; a layer set with more renders on the CPU.
#define kCryptomatteGpuMaxRankLayers 4

NATRON_NAMESPACE_ENTER

/**
 * @brief Keys objects out of Cryptomatte ID layers. The matte of a pixel is the sum of the
 * coverages of its ranks whose ID is in the Matte List, written to the Output To channel of the
 * colour plane.
 **/
class Cryptomatte
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new Cryptomatte(node);
    }

    explicit Cryptomatte(NodePtr node);

    virtual ~Cryptomatte();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;
    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void addInputLayersNeeded(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& producedPlanes,
                                      EffectInstance::ComponentsNeededMap* comps) OVERRIDE FINAL;
    virtual bool getGpuExtraInputLayers(int inputNb,
                                        const ImageLayerDesc& plane,
                                        double time,
                                        ViewIdx view,
                                        std::vector<ImageLayerDesc>* layers) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Edits the Matte List for an ID picked in the viewer: adds the ID's manifest name, or
     * its "<0x...>" entry when the manifest has no name for it, or with remove takes out the
     * entries naming it. With Single Selection on, an added ID replaces the list. ID 0, the
     * background, changes nothing.
     **/
    void applyPickedId(std::uint32_t id, bool remove);

    /**
     * @brief The ID a pick takes from one pixel of the first rank layer, whose nComps channels
     * hold (ID, coverage) pairs: the ID of highest coverage, skipping the background, ID 0, and
     * pairs of no coverage. 0 when no pair qualifies.
     **/
    static std::uint32_t pickedRankId(const float* channels, int nComps) WARN_UNUSED_RETURN;

    /**
     * @brief Whether the last pick a change of Pick or Remove started has not been applied or
     * dropped yet. A pick reads the Source's first rank layer at the picked pixel on a worker
     * thread, aborting the pick still running, and applies the ID it finds with applyPickedId()
     * on the main thread, in one undo step. A pick superseded by a newer one, or finding its
     * layer set changed, changes nothing.
     **/
    bool isPickPending() const WARN_UNUSED_RETURN;

    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

    /**
     * @brief The Matte List text after applyPickedId(), for set (null when there is none).
     **/
    static std::string editMatteList(const std::string& list,
                                     const CryptomatteSupport::LayerSet* set,
                                     std::uint32_t id,
                                     bool remove,
                                     bool single) WARN_UNUSED_RETURN;

    /**
     * @brief The entries of a Matte List: comma separated, surrounding spaces trimmed, empty
     * ones dropped.
     **/
    static std::vector<std::string> splitMatteList(const std::string& list) WARN_UNUSED_RETURN;

    /**
     * @brief The sorted, unique IDs a Matte List selects in set: "<0x...>" entries directly,
     * names and wildcard patterns through its manifest.
     **/
    static std::vector<std::uint32_t> resolveMatteList(const std::string& list,
                                                       const CryptomatteSupport::LayerSet* set) WARN_UNUSED_RETURN;

    /**
     * @brief The preview colour one rank adds, per unit of coverage, for channel scale 1 (red),
     * 16 (green) or 64 (blue): the mantissa of the ID's float, times scale, modulo 0.25.
     **/
    static float previewComponent(std::uint32_t id, float scale) WARN_UNUSED_RETURN;

    struct Resolved;

private:
    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;
    // A float plane whose stages the GPU runs, the colour plane in RGBA, with at most
    // kCryptomatteGpuMaxRankLayers rank layers and an ID list that fits the parameter block.
    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    // canRenderOpOnGpu(), with what a colour plane resolves to left in resolved for the render.
    bool resolveForGpu(const GpuQuery& query, Resolved* resolved) const WARN_UNUSED_RETURN;
    virtual bool getOpGpuInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onCurrentFrameMetadataChanged(const NodeMetadata& metadata) OVERRIDE FINAL;

    // The Source's layer sets, parsed once per distinct metadata. Sidecar manifests are statted
    // only when the metadata comes in storage not seen before, as a reloaded Read's does: the
    // lookups of a render stay off the file system, which may be network storage.
    std::shared_ptr<const std::vector<CryptomatteSupport::LayerSet>> layerSetsAt(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    // The layer set, rank layers, IDs and messages a render at time and view keys with.
    void resolve(double time, ViewIdx view, Resolved* resolved) const;

    // Lists the Source's layer sets in the Layer menu and posts or takes back the node's message.
    void refreshLayers();

    // Posts text as the node's message of the given type, or with an empty text takes back the
    // one this node posted, leaving any other message alone.
    void postMessage(MessageTypeEnum type, const std::string& text);

    struct PickRequest {
        U64 serial = 0;
        double x = 0.;
        double y = 0.;
        double time = 0.;
        ViewIdx view;
        bool remove = false;
        std::string setName;
        ImageLayerDesc rankLayer;
    };

    // Whether a change of Pick or Remove for reason is a pick, not a load, an undo or redo, or a
    // value set by a script or a link.
    bool isPickChange(ValueChangedReasonEnum reason, bool originatedFromMainThread) const WARN_UNUSED_RETURN;

    void requestPick(double x, double y, double time, bool remove);

    // The ID under request's position, read on the calling thread. False when there is none to
    // read there or abortInfo was aborted.
    bool readPickedId(const PickRequest& request,
                      const AbortableRenderInfoPtr& abortInfo,
                      std::uint32_t* id);

    void onPickRead(const PickRequest& request, bool found, std::uint32_t id);

    // Takes the set rather than resolving one, so that a pick is named through the manifest of
    // the frame it was read at, not the current frame's.
    void applyPickedIdIn(const CryptomatteSupport::LayerSet* set, std::uint32_t id, bool remove);

    KnobChoiceWPtr _layer;
    KnobStringWPtr _matteList;
    KnobDoubleWPtr _pick;
    KnobDoubleWPtr _remove;
    KnobBoolWPtr _matteOnly;
    KnobBoolWPtr _singleSelection;
    KnobChoiceWPtr _outputChannel;
    KnobBoolWPtr _previewMode;

    struct SetsMemo {
        // Every storage seen with these contents, most recent first, so that each one is found
        // without hashing: the views and frames of a Source often carry equal metadata in
        // separate storage, and replacing one with the other would make them hash in turn.
        std::vector<ImageMetadata> storages;
        U64 hash = 0;
        std::shared_ptr<const std::vector<CryptomatteSupport::LayerSet>> sets;
    };

    // Most recently used first. Several entries, as render threads work on frames whose metadata differ.
    mutable std::mutex _setsMutex;
    mutable std::vector<SetsMemo> _setsMemo;

    std::mutex _messageMutex;
    std::string _postedMessage;

    std::unique_ptr<DeepReadWorker> _picker;
    U64 _pickSerial;
    U64 _shownPickSerial;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Keyer_Cryptomatte_h
