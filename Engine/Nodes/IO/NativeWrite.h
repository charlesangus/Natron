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

#ifndef Engine_Nodes_IO_NativeWrite_h
#define Engine_Nodes_IO_NativeWrite_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <OpenColorIO/OpenColorIO.h>

#include "Engine/EffectInstance.h" // for PLUGINID_NATRON_WRITE
#include "Engine/EngineFwd.h"
#include "Engine/Icc/IccProfile.h"
#include "Engine/Nodes/IO/OcioSpaceKnobs.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define kNatronWriteParamFrameStep "frameIncrement"
#define kNatronWriteParamFrameStepLabel "Frame Increment"
#define kNatronWriteParamFrameStepHint "The number of frames the timeline should step before rendering the new frame. " \
                                       "If 1, all frames will be rendered, if 2 only 1 frame out of 2, "                \
                                       "etc. This number cannot be less than 1."

#define kNatronWriteParamReadBack "readBack"
#define kNatronWriteParamReadBackLabel "Read Back"
#define kNatronWriteParamReadBackHint "When checked, the output of this node comes from reading the written file instead of the input node"

// The EXR header attribute holding the content hash of the Write when the file was written.
#define kNatronWriteOutputHashAttribute "natron:outputHash"

#define kNatronWriteParamReload "reload"

#define kNatronWriteParamStartRender "render"

#define kNatronWriteParamOverwrite "overwrite"
#define kNatronWriteParamClipToRoD "clipToROD"
#define kNatronWriteParamBitDepth "bitDepth"
#define kNatronWriteParamCompression "compression"
#define kNatronWriteParamQuality "quality"
#define kNatronWriteParamDWACompressionLevel "dwaCompressionLevel"
#define kNatronWriteParamZIPCompressionLevel "zipCompressionLevel"
#define kNatronWriteParamTileSize "tileSize"
#define kNatronWriteParamFrameRange "frameRange"
#define kNatronWriteParamPartSplitting "partSplitting"
#define kNatronWriteParamEmbedProfile "embedProfile"
#define kNatronWriteParamPixelsPerInch "pixelsPerInch"
#define kNatronWriteParamMetadata "metadata"
#define kNatronWriteMetadataNone "none"
#define kNatronWriteMetadataDefault "default"
#define kNatronWriteMetadataAllExceptInput "allExceptInput"
#define kNatronWriteMetadataAll "all"
#define kNatronWriteParamViews "views"
#define kNatronWriteParamFirstFrame "firstFrame"
#define kNatronWriteParamLastFrame "lastFrame"
#define kNatronWriteParamColorspace "colorspace"
#define kNatronWriteParamOutputTransform "outputTransform"
#define kNatronWriteOutputTransformColorspace "colorspace"
#define kNatronWriteOutputTransformDisplayView "displayView"
#define kNatronWriteParamOutputDisplay "outputDisplay"
#define kNatronWriteParamOutputView "outputView"
#define kNatronWriteParamOutputLook "outputLook"

#define kNatronWriteFrameRangeUnion "union"
#define kNatronWriteFrameRangeProject "project"
#define kNatronWriteFrameRangeManual "manual"

#define kNatronWritePartSplittingSingle "single"
#define kNatronWritePartSplittingViews "views"
#define kNatronWritePartSplittingViewsLayers "views_layers"

#define kNatronWriteViewsAll "All"

#define kNatronWriteBitDepthAuto "auto"
#define kNatronWriteCompressionDefault "default"

#define PLUGIN_MAJOR_NATRON_WRITE 1

NATRON_NAMESPACE_ENTER

/**
 * @brief The native image writer, registered under PLUGINID_NATRON_WRITE.
 *
 * Tests, tools and host code look its knobs up by name: filename, overwrite, clipToROD,
 * frameRange, firstFrame, lastFrame, frameIncrement, colorspace, outputTransform, outputDisplay,
 * outputView, outputLook, the ocioContext group contextKey1..4 and contextValue1..4, the hidden
 * ocioConfigFile and ocioWorkingSpace, bitDepth,
 * compression, quality, dwaCompressionLevel, zipCompressionLevel, tileSize, partSplitting,
 * views, embedProfile, pixelsPerInch, metadata, readBack, reload.
 *
 * The file always takes the input's format; a Reformat upstream changes it.
 **/
class NativeWrite
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new NativeWrite(node);
    }

    explicit NativeWrite(NodePtr node);

    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool isViewAware() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual SequentialPreferenceEnum getSequentialPreference() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eSequentialPreferenceNotSequential;
    }

    virtual LayerKnobSpec getLayerKnobSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return LayerKnobSpec(LayerKnobSpec::eKindChannelSet, LayerKnobSpec::eRoleInputBound, true);
    }

    // The output holds only what the file holds: neither the colour plane nor any other layer of
    // the input passes through around the planes written, so downstream layer menus list the
    // written layers alone.
    virtual bool producesMetadataLayerImplicitly() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual EffectInstance::PassThroughEnum isPassThroughForNonRenderedLayers() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return EffectInstance::ePassThroughBlockNonRenderedLayers;
    }

    // While reading back a frame whose file is current, the output is the file: the input is not
    // needed, so a Viewer shows the file with the input disconnected, and the channel set does
    // not gate the render.
    virtual bool isInputOptional(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool outputFollowsLayerKnob(double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Forgets what was read of the read-back files and the images cached for them.
    virtual void purgeCaches() OVERRIDE FINAL;

    // A render to disk keeps no image of the frame: only the file is wanted from it, and the
    // finished render purges this node's images anyway.
    virtual bool shouldCacheOutput(bool isFrameVaryingOrAnimated, double time, ViewIdx view, int visitsCount) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getFrameRange(double* first, double* last) OVERRIDE FINAL;

    virtual bool dependsOnProjectFrameRange() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    enum ReadBackStatusEnum {
        eReadBackStatusOff, //< read back is off or not offered for the file
        eReadBackStatusServing, //< the frame is the file
        eReadBackStatusNoFile, //< no file name
        eReadBackStatusFileMissing, //< no readable file for the frame
        eReadBackStatusFileStale, //< a file that is not what the input renders now
        eReadBackStatusRendering //< the sequence is being written
    };

    // What the frame of `time` and `view` outputs while Read Back is on; `path` is the file looked at.
    ReadBackStatusEnum readBackStatus(double time, ViewIdx view, std::string* path) const WARN_UNUSED_RETURN;

    // The text of the status label for the current frame.
    std::string readBackStatusText() const WARN_UNUSED_RETURN;

    // How an output content hash is stored in the file's header.
    static std::string outputHashText(U64 hash) WARN_UNUSED_RETURN;

    /**
     * @brief The hash a written EXR stores and read back compares: the node hash's content less
     * the readBack knob. The node hash keeps readBack, because the file and the input it stands
     * for are not the same pixels and metadata, while a file written with read back off must
     * still match once it is on. Takes the input's render hash, so inside a render it is the
     * hash of the frame being rendered.
     **/
    U64 getOutputContentHash() const WARN_UNUSED_RETURN;

    /**
     * @brief The colourspace the file is written in: the one chosen, or the one Project default
     * stands for now.
     **/
    std::string colorspace() const WARN_UNUSED_RETURN;

    /**
     * @brief Whether outputTransform is Display and View: the file is written through the
     * display and view transform the viewer applies, and the colorspace menu is not used.
     **/
    bool writesDisplayView() const WARN_UNUSED_RETURN;

    /**
     * @brief The display, view and look Display and View writes with. An empty display or view,
     * or a name the project's config lacks, falls back to the project's default display and
     * view, then to the config's, then to its first entry, as the viewer resolves its own; a
     * look the config lacks applies no look.
     **/
    void resolvedOutputDisplayView(std::string* display, std::string* view, std::string* look) const;

    /**
     * @brief Whether the file, at the bit depth it resolves to now, holds scene-referred data:
     * floating-point samples (half, float or double), or log samples (10-bit and deeper DPX or
     * Cineon). Integer samples of other formats are display-referred.
     **/
    bool writesSceneReferredSamples() const WARN_UNUSED_RETURN;

    struct EmbeddedProfile {
        IccProfile::Ptr profile; //< null when the file gets none
        bool sRGB = false; //< the profile is the built-in sRGB one
        std::string warning; //< why a file that should get a profile gets none, empty otherwise
    };

    /**
     * @brief The profile the colour of the file embeds with the current knobs, matched by the
     * colours of the colourspace the file is written in. None, without a warning, when
     * embedProfile is off, the format takes no profile, the samples are scene-referred or the
     * colourspace is data. Any thread; renders in another process get the same answer.
     **/
    EmbeddedProfile embeddedProfile() const WARN_UNUSED_RETURN;

private:
    /**
     * @brief What a frame writes: the data window, and the display window it sits in, both in the
     * file's pixels, and the file's pixel aspect ratio.
     **/
    struct Window {
        RectD rod;
        RectI display;
        double par;
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source" },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_WRITE,
        .label = "Write",
        .description = "Write an image or image sequence.",
        .grouping = PLUGIN_GROUP_IMAGE,
        .majorVersion = PLUGIN_MAJOR_NATRON_WRITE,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "writeImage.png",
        .isWriter = true,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void onCurrentFrameMetadataChanged(const NodeMetadata& metadata) OVERRIDE FINAL;

    virtual FramesNeededMap getFramesNeeded(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // A frame whose file can hold none of the selected channels declares no plane, so its render
    // action is never reached; this is where a render to disk learns it has nothing to write.
    virtual StatusEnum checkFrameToWrite(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The planes produced are those the file of the frame holds, so the output mirrors the file:
    // the planned file while writing or pulling the input, the file on disk while reading it back.
    virtual void getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb) OVERRIDE FINAL;

    // The input's planes the channel set selects, whole, before the file's format narrows them.
    std::vector<ImageLayerDesc> inputPlanes(double time, ViewIdx view) WARN_UNUSED_RETURN;

    // The colour plane, when the file has one, and every other layer of `header` as the native
    // Read groups them for `view`; read back declares these whatever the input offers.
    std::list<ImageLayerDesc> readBackLayers(const OiioReadSupport::Header& header, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    // The views a render of `view` puts in its file: several when one file takes every view of
    // the project (rendered under view 0), none when another view's render writes the file.
    std::vector<ViewIdx> viewsToWrite(ViewIdx view) const WARN_UNUSED_RETURN;

    void refreshViewsMenu();

    // The input's format in pixels, else its region of definition when the format is empty.
    void inputFormat(double time, ViewIdx view, RectI* display, double* par) const;

    bool clipToRoDActive() const;

    bool resolveWindow(double time, ViewIdx view, Window* window) const WARN_UNUSED_RETURN;

    // Whether read back is offered: only an EXR file can hold the hash it is gated on.
    bool readBackAvailable() const WARN_UNUSED_RETURN;

    // Whether the knob asks for the file and the file is not being written. The frame shows the
    // file only when readBackFrame() finds one.
    bool readBackActive() const WARN_UNUSED_RETURN;

    // A Write with Read Back on outputs the file, so nodes connect below it.
    virtual bool servesDownstream() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The headers of the file of `time` and `view` when read back is on and the hash stored in the
    // file is getOutputContentHash(), so the file is what the input would render; null otherwise,
    // and the frame passes the input through.
    std::shared_ptr<const OiioReadSupport::Header> readBackFrame(double time, ViewIdx view, std::string* path) const WARN_UNUSED_RETURN;

    struct ReadBackFile {
        std::shared_ptr<const OiioReadSupport::Header> header; //< null when no readable file is there
        std::string storedHash; //< the file's natron:outputHash, empty if it has none
    };

    // What readBackFrame() found at `path`, looked up on disk the first time only.
    ReadBackFile readBackFile(const std::string& path) const WARN_UNUSED_RETURN;

    // The disk part of readBackFile(): any thread, caching nothing.
    static ReadBackFile loadReadBackFile(const std::string& path) WARN_UNUSED_RETURN;

    // The file cached for `path`, false if none is; purges receives the purge count to pass on to
    // storeReadBackFile() either way.
    bool cachedReadBackFile(const std::string& path, ReadBackFile* file, std::uint64_t* purges) const WARN_UNUSED_RETURN;

    // Caches file for `path` unless a purge came after the one purges counted.
    void storeReadBackFile(const std::string& path, const ReadBackFile& file, std::uint64_t purges) const;

    // readBackStatus(); false, with path set, when the answer needs a file not read yet and
    // readsDisk is false.
    bool resolveReadBackStatus(double time, ViewIdx view, bool readsDisk, std::string* path, ReadBackStatusEnum* status) const;

    static std::string readBackStatusTextOf(ReadBackStatusEnum status, const std::string& path) WARN_UNUSED_RETURN;

    // Reads the file at `path` on a pool thread, then caches it and refreshes the status label on
    // the main thread. Main thread.
    void loadReadBackFileInBackground(const std::string& path);

    StatusEnum renderReadBack(const RenderActionArgs& args, const OiioReadSupport::Header& header, const std::string& path) WARN_UNUSED_RETURN;

    // Read Back and Reload show only for an EXR file, and Reload is on only while Read Back is.
    void refreshReadBackState();

    // Sets the status label from readBackStatusText(), and hides it while Read Back is off.
    void refreshReadBackStatus();

    // Refreshes the status label on the main thread once the hash or metadata settles.
    void scheduleReadBackStatusRefresh();

    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    // A finished sequence wrote files that the cached images, layers and headers do not reflect.
    void onSequenceRenderFinished();
    void markNodeHashDirty();

    // What Reload does: the written files are stamped and read again, by this node and by every
    // other node reading them.
    void reloadWrittenFiles();

    // A Write that starts serving its files downstream is a new reader of them: a file changed on
    // disk since a stamp was recorded for it is reloaded first, as Reload would. Main thread,
    // never during a render, a project load or an undo replay.
    void refreshStaleWrittenFiles();

    // Menus and visibility follow the format of the file name and the chosen compression.
    void refreshOptions();

    // The node graph shows the file name without its directory.
    void refreshSublabel();

    bool rejectUnsupportedFormat(const std::string& path);

    // The range a Manual first or last frame starts from: the input's, or the project's when the
    // input has none.
    void seedFrame(const KnobIntPtr& knob, bool isFirst, bool force);

    // The colourspace of the file: the config's file rules for its name, else the project default
    // for the kind of data it holds.
    std::optional<std::string> automaticOutputSpace() const WARN_UNUSED_RETURN;

    std::unique_ptr<OiioWriteSupport::WriteScratch> takeWriteScratch();
    void returnWriteScratch(std::unique_ptr<OiioWriteSupport::WriteScratch> scratch);

    // The processor that takes the working space to what the file holds, and the colourspace the
    // file is tagged with, empty for none. False with \p error set when it cannot be built.
    bool outputProcessor(double time, OCIO_NAMESPACE::ConstCPUProcessorRcPtr* processor, std::string* tag, std::string* error) const;

    // The config's colourspace the file holds: the one chosen, or the one the display and view
    // end in. Empty when there is none.
    std::string fileColourSpace(const OCIO_NAMESPACE::ConstConfigRcPtr& config) const WARN_UNUSED_RETURN;

    OcioSpaceKnobs _outputSpace;
    KnobChoiceWPtr _outputTransform;
    KnobStringWPtr _outputDisplay;
    KnobStringWPtr _outputView;
    KnobStringWPtr _outputLook;
    KnobOutputFileWPtr _filename;
    KnobBoolWPtr _overwrite;
    KnobBoolWPtr _clipToRoD;
    KnobChoiceWPtr _bitDepth;
    KnobChoiceWPtr _compression;
    KnobIntWPtr _quality;
    KnobDoubleWPtr _dwaCompressionLevel;
    KnobIntWPtr _zipCompressionLevel;
    KnobChoiceWPtr _tileSize;
    KnobChoiceWPtr _partSplitting;
    KnobChoiceWPtr _metadata;
    KnobBoolWPtr _embedProfile;
    KnobIntWPtr _pixelsPerInch;
    KnobBoolWPtr _readBack;
    KnobButtonWPtr _reload;
    KnobStringWPtr _readBackStatusKnob;
    std::atomic<bool> _readBackStatusPending { false };
    // The paths loadReadBackFileInBackground() is reading. Main thread.
    std::set<std::string> _readBackLoads;
    // The files read back, kept until purgeCaches() (Reload, a finished render) so that rendering
    // a frame does not look at the disk again.
    mutable std::mutex _readBackFilesMutex;
    mutable std::map<std::string, ReadBackFile> _readBackFiles;
    mutable std::uint64_t _readBackFilesPurges = 0;
    // The band memory of the frames written, one per frame written at once, kept until
    // purgeCaches() so that each frame of a render does not allocate and clear it again.
    std::mutex _writeScratchMutex;
    std::vector<std::unique_ptr<OiioWriteSupport::WriteScratch>> _writeScratch;
    KnobChoiceWPtr _views;
    std::string _viewToKeep;
    KnobChoiceWPtr _frameRange;
    KnobIntWPtr _firstFrame;
    KnobIntWPtr _lastFrame;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_IO_NativeWrite_h
