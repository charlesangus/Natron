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

#ifndef Engine_Nodes_Deep_DeepRead_h
#define Engine_Nodes_Deep_DeepRead_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <mutex>
#include <set>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/IO/ReadTimeDomain.h"
#include "Engine/Nodes/IO/ReadTimeDomainKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPREAD "DeepRead"

NATRON_NAMESPACE_ENTER

/**
 * @brief Reads a deep EXR file -- scanline or tiled part -- into a DeepImage.
 *
 * The file's per-pixel sample lists are transported verbatim: samples keep the order the
 * file stores them in, and every channel the file carries becomes a channel of the same
 * name on the output, so deep AOVs need nothing of their own here. The output is therefore
 * never declared tidy, whatever the file happens to contain.
 *
 * A sequence has the time domain of the image reader: its first and last frame, what comes
 * before and after them, and what stands in for a missing frame.
 **/
class DeepRead
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPREAD,
        .label = "DeepRead",
        .description = "Read a deep EXR file, scanline or tiled, as deep data: every pixel's "
                       "sample list and every channel the file carries, including deep AOVs, "
                       "in the order the file stores them.",
        .grouping = PLUGIN_GROUP_DEEP_UTILITY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-read.svg",
        .isWriter = false,
        .outputKind = eDataKindDeep,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepRead(node);
    }

    explicit DeepRead(NodePtr node)
        : NativeEffectBase(node)
        , _filename()
        , _timeDomain()
    {
    }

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
     * @brief Forgets the layers read from the file, so that Reload reads them again.
     **/
    virtual void purgeCaches() OVERRIDE FINAL;

    virtual void getFrameRange(double* first, double* last) OVERRIDE FINAL;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getDeepLayers(double time, ViewIdx view, std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    struct FrameListing {
        std::string pattern;
        bool singleImage = true;
        std::set<int> frames;
    };

    /**
     * @brief The file to read at \p time. A black or failing time still names a file of the
     * sequence, whose format and channels it takes.
     **/
    struct Source {
        ReadTimeDomain::Result::Kind kind = ReadTimeDomain::Result::eFile;
        std::string path;
        std::string message; // set when kind == eError
    };

    std::shared_ptr<const FrameListing> frameListing(double time) const WARN_UNUSED_RETURN;
    void invalidateFrameListing();
    Source sourceAt(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    KnobFileWPtr _filename;
    ReadTimeDomainKnobs _timeDomain;

    mutable std::mutex _listingMutex;
    mutable std::shared_ptr<const FrameListing> _listing;

    // The header of the last file asked about, so scrubbing between uncached queries of one
    // frame does not reopen it each time. Kept until Reload, like the file's stamp, so a file
    // rewritten in place shows its new channels only once the node re-keys on it.
    std::mutex _layersMemoMutex;
    bool _layersMemoValid = false;
    std::string _layersMemoFilename;
    std::list<ImageLayerDesc> _layersMemo;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepRead_h
