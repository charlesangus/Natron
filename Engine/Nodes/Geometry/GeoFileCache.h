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

#ifndef Engine_Nodes_Geometry_GeoFileCache_h
#define Engine_Nodes_Geometry_GeoFileCache_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOFILECACHE "GeoFileCache"
#define kGeoFileCacheParamMode "mode"
// The same name as Write's file knob, which `NatronRenderer -w <node> <file>` overrides.
#define kGeoFileCacheParamFile "filename"
#define kGeoFileCacheParamVersion "version"
#define kGeoFileCacheParamMissingFrames "missingFrames"
#define kGeoFileCacheParamFrameRange "frameRange"
#define kGeoFileCacheParamFirstFrame "firstFrame"
#define kGeoFileCacheParamLastFrame "lastFrame"

NATRON_NAMESPACE_ENTER

/**
 * @brief Caches its input geometry in native geometry files (.ngeo), one per frame.
 *
 * In Save To Disk mode the node passes its input through, and rendering it (Render, the render
 * queue or `NatronRenderer -w`) writes each frame of its frame range to the file its Filename
 * names at that frame, frames in parallel unless a node upstream needs them in order. Each file
 * is written beside its final name and renamed over it, so a cancelled render leaves every frame
 * written before it whole. In Load From Disk mode it outputs the files, read as GeoFile reads
 * them, without evaluating its input; in Pass Through mode it outputs its input and writes
 * nothing.
 *
 * The Filename takes GeoFile's frame tokens and project variables, and $VER or $VERN for the
 * Version, padded to N digits. A render over more than one frame needs a frame token.
 *
 * Once a render ends, the files it wrote are stamped again (FileStampRegistry), and this node and
 * every GeoFile or GeoFileCache reading them drop what they cached of the old files.
 **/
class GeoFileCache
    : public NativeEffectBase {
public:
    enum ModeEnum {
        eModeSave = 0,
        eModeLoad,
        eModePassThrough,
    };

    enum FrameRangeEnum {
        eFrameRangeProject = 0,
        eFrameRangeManual,
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOFILECACHE,
        .label = "GeoFileCache",
        .description = "Cache geometry in native geometry files (.ngeo), one per frame. Save To Disk passes the "
                       "input through and writes the frame range when the node is rendered; Load From Disk reads "
                       "the files back exactly instead of evaluating the input; Pass Through does neither.",
        .grouping = PLUGIN_GROUP_GEOMETRY_IO,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoFileCache.svg",
        .isWriter = true,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoFileCache(node);
    }

    explicit GeoFileCache(NodePtr node);
    virtual ~GeoFileCache();

    /** @brief @p value with every $VER or $VERN token replaced by @p version, padded to N digits. */
    static std::string substituteVersion(const std::string& value,
                                         int version);

    /** @brief The file pattern the node's knobs name, as GeoFile::expandPattern() returns it. */
    std::string currentPattern() const;

    ModeEnum mode() const;

    /**
     * @brief Whether a node upstream of @p node needs its frames in order, so that a writer below
     * it must render its frames one at a time. A cache loading from disk hides what is above it.
     **/
    static bool inputsNeedOrderedFrames(const NodePtr& node);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void getFrameRange(double* first,
                               double* last) OVERRIDE FINAL;
    virtual bool dependsOnProjectFrameRange() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool servesDownstream() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum writeGeometryFrame(double time,
                                          ViewIdx view,
                                          const GeoDetailConstPtr& detail,
                                          std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool rendersFramesInOrder() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string outputFilePattern() OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual bool refreshFileDependencies(const std::vector<std::string>& paths) OVERRIDE FINAL;

    void refreshKnobVisibility();
    void onRenderFinished();
    void onRenderFinishedOnItsThread(int retCode);
    U64 loadErrorGeneration();
    void postLoadError(const std::string& error, U64 generation);
    void retireLoadError();

    KnobChoiceWPtr _mode;
    KnobOutputFileWPtr _file;
    KnobIntWPtr _version;
    KnobChoiceWPtr _missingFrames;
    KnobChoiceWPtr _frameRange;
    KnobIntWPtr _firstFrame;
    KnobIntWPtr _lastFrame;

    std::mutex _writtenPathsMutex;
    std::vector<std::string> _writtenPaths;

    // Serializes every post and clear of the load error, so the node message and _loadError
    // change together. A load whose generation predates the latest knob change posts nothing.
    std::mutex _loadErrorMutex;
    std::string _loadError;
    U64 _loadErrorGeneration = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoFileCache_h
