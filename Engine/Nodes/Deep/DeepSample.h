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

#ifndef Engine_Nodes_Deep_DeepSample_h
#define Engine_Nodes_Deep_DeepSample_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Deep/DeepReadWorker.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/ViewIdx.h"

#define PLUGINID_NATRON_DEEPSAMPLE "DeepSample"

#define kDeepSampleParamPosition "position"
#define kDeepSampleParamAccumulate "accumulate"
#define kDeepSampleParamChannels "channels"
#define kDeepSampleParamSamples "samples"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepSampleInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
};

/**
 * @brief Passes a deep image through unchanged and lists, in its Samples knob, every sample the
 * Source holds at the pixel under Position at the current frame, raw and untidied.
 *
 * The node is an identity of its Source and none of its knobs enter its hash, so moving the
 * position or changing what the table shows re-renders nothing. The samples are read on a worker
 * thread, and only while the settings panel is shown; each new read aborts the one it replaces,
 * hiding the panel aborts the one running, and the table text is only ever written on the main
 * thread.
 *
 * The Samples knob holds a status line, then, when the pixel has samples, a tab-separated header
 * line and one tab-separated row per sample.
 **/
class DeepSampleNode
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepSampleNode(node);
    }

    explicit DeepSampleNode(NodePtr node);

    virtual ~DeepSampleNode();

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Samples text for samples, whose channels are named by channelNames as
     * sampleNodeDeepInputAt() returns them. Only the channels in selected are listed, after Z
     * and ZBack, which always are: A, R, G and B first, then the others in channelNames' order.
     * Rows keep the samples' order unless accumulate is set, in which case they are sorted by
     * (Z, ZBack) and each row holds the front-to-back over of the samples up to it.
     **/
    static std::string formatSamples(const std::vector<std::string>& channelNames,
                                     const std::vector<DeepSample>& samples,
                                     const std::set<std::string>& selected,
                                     bool accumulate) WARN_UNUSED_RETURN;

    /**
     * @brief Reads the samples at the current Position for time and view on the calling thread
     * and shows them in the Samples knob. Main thread only.
     **/
    void buildTable(double time, ViewIdx view);

    /**
     * @brief Reads the samples at the current Position and frame on the worker thread, aborting
     * any read still running, and shows them in the Samples knob once read. Unlike the node's own
     * triggers it does not check that the settings panel is shown. Main thread only.
     **/
    void requestRefresh();

    /**
     * @brief Whether a read requested by requestRefresh() has not been shown yet.
     **/
    bool isRefreshPending() const WARN_UNUSED_RETURN;

    /**
     * @brief Aborts the read requestRefresh() started, if it is still running, and drops any read
     * not started yet. The table keeps the text it shows. Main thread only.
     **/
    void cancelRefresh();

    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPSAMPLE,
        .label = "DeepSample",
        .description = "Lists the deep samples of one pixel of the Source at the current frame, "
                       "exactly as the Source stores them: untidied, in stored order, with their "
                       "front and back depths and the selected channels. Set the pixel by typing "
                       "Position, by dragging its handle in the viewer, or with the picker button and "
                       "Ctrl+click in the viewer. Accumulate shows the front-to-back composite as it "
                       "builds up instead. The image is passed through unchanged, and the list is "
                       "only read while the settings panel is open.",
        .grouping = PLUGIN_GROUP_DEEP_UTILITY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-sample.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepSampleInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void refreshExtraStateAfterTimeChanged(bool isPlayback, double time) OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    struct SampleRequest {
        U64 serial = 0;
        NodeWPtr node;
        double time = 0.;
        ViewIdx view;
        double x = 0.;
        double y = 0.;
        bool accumulate = false;
    };

    /**
     * @brief Fills request from the knobs at time and view, or returns false with *status set to
     * the line the table shows when no Source is connected. Reads nothing upstream.
     **/
    bool makeRequest(double time, ViewIdx view, SampleRequest* request, std::string* status);

    /**
     * @brief The Samples text for request: the Source's layers and samples, read on the calling
     * thread. False when abortInfo was aborted, in which case there is no text to show.
     **/
    bool readTable(const SampleRequest& request,
                   const AbortableRenderInfoPtr& abortInfo,
                   std::string* text);

    void requestRefreshAt(double time);
    void requestSamplingIfShown(double time);
    void scheduleSamplingIfShown();
    void onSamplesRead(U64 serial, const std::string& text);
    void applySamplesText(const std::string& text);

    KnobDoubleWPtr _position;
    KnobBoolWPtr _accumulate;
    KnobChannelSetWPtr _channels;
    KnobStringWPtr _samples;

    std::unique_ptr<DeepReadWorker> _sampler;
    U64 _requestSerial;
    U64 _shownSerial;
    std::atomic<bool> _hashRefreshPending;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepSample_h
