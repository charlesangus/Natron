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

#ifndef Natron_Engine_ViewerInstancePrivate_h
#define Natron_Engine_ViewerInstancePrivate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "ViewerInstance.h"

#include <algorithm> // min, max
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QMutex>
#include <QReadWriteLock>
#include <QThread>
#include <QTimer>
#include <QWaitCondition>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/EngineFwd.h"
#include "Engine/FrameEntry.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Scene/SceneDisplayBinding.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/ScenePayload.h"
#include "Engine/Settings.h"
#include "Engine/TextureRect.h"
#include "Engine/UpdateViewerParams.h"

NATRON_NAMESPACE_ENTER

class GpuPlacementPlanner;
class GeoViewerLayer;

struct AbortableRenderInfo_CompareAge
{
    bool operator() (const AbortableRenderInfoPtr & lhs,
                     const AbortableRenderInfoPtr & rhs) const
    {
        return lhs->getRenderAge() < rhs->getRenderAge();
    }
};

typedef std::set<AbortableRenderInfoPtr, AbortableRenderInfo_CompareAge> OnGoingRenders;


struct RenderViewerArgs
{
    RenderViewerArgs(const ImageConstPtr& inputImage_,
                     const ImageConstPtr& matteImage_,
                     DisplayChannelsEnum channels_,
                     int bitDepth_,
                     double gain_,
                     double gamma_,
                     double offset_,
                     const ProjectColorManagement::DisplayProcessorPtr& displayProcessor_,
                     int alphaChannelIndex_,
                     bool renderOnlyRoI_,
                     std::size_t tileRowElements_)
        : inputImage(inputImage_)
        , matteImage(matteImage_)
        , channels(channels_)
        , bitDepth(bitDepth_)
        , gain(gain_)
        , gamma(gamma_)
        , offset(offset_)
        , displayProcessor(displayProcessor_)
        , alphaChannelIndex(alphaChannelIndex_)
        , renderOnlyRoI(renderOnlyRoI_)
        , tileRowElements(tileRowElements_)
    {
    }

    ImageConstPtr inputImage;
    ImageConstPtr matteImage;
    DisplayChannelsEnum channels;
    int bitDepth;
    double gain;
    double gamma;
    double offset;
    ProjectColorManagement::DisplayProcessorPtr displayProcessor;
    int alphaChannelIndex;
    bool renderOnlyRoI;
    std::size_t tileRowElements;
};

struct ViewerInstance::ViewerInstancePrivate
    : public QObject, public LockManagerI<FrameEntry>
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    // clang-format off
    ViewerInstancePrivate(const ViewerInstance* parent)
        : instance(parent)
        , uiContext(NULL)
        , forceRenderMutex()
        , forceRender()
        , isViewerPausedMutex()
        , isViewerPaused()
        , viewerParamsMutex()
        , viewerParamsLayerID()
        , viewerParamsLayer( ImageLayerDesc::getRGBAComponents() )
        , viewerParamsAlphaID()
        , viewerParamsAlphaLayer( ImageLayerDesc::getRGBAComponents() )
        , viewerParamsAlphaChannelName("a")
        , knobWritesFromSetter(0)
        , lockColourApplied(false)
        , colourBeforeLock(false)
        , savedColour{0., 0., 0.}
        , knobRenderRequests(0)
        , knobEditDepth(0)
        , knobEditRenderPending(false)
        , knobs()
        , lastRenderParamsMutex()
        , lastRenderParams()
        , lastLookupMutex()
        , lastLookup()
        , hasLastLookup(false)
        , partialUpdateRects()
        , viewportCenter()
        , viewportCenterSet(false)
        , isDoingPartialUpdates(false)
        , renderAgeMutex()
        , renderAge()
        , displayAge()
    {
        for (int i = 0; i < 2; ++i) {
            forceRender[i] = false;
            renderAge[i] = 1;
            displayAge[i] = 0;
            lastRequestSequential[i] = false;
            isViewerPaused[i] = false;
            lastSceneOk[i] = false;
        }
    }
    // clang-format on

#ifdef NATRON_HAVE_GPU
    // Lets the cache fills running on the pool finish before the viewer they fill for is destroyed, and keeps those
    // that have not started from starting after it is.
    class CacheFillGate {
    public:
        void runIfOpen(const std::function<void()>& work)
        {
            {
                QMutexLocker k(&_mutex);
                if (_closed) {
                    return;
                }
                ++_active;
            }
            struct Leave {
                CacheFillGate* gate;

                ~Leave()
                {
                    QMutexLocker k(&gate->_mutex);
                    if (--gate->_active == 0) {
                        gate->_idle.wakeAll();
                    }
                }
            } leave { this };
            work();
        }

        void close()
        {
            QMutexLocker k(&_mutex);
            _closed = true;
            while (_active > 0) {
                _idle.wait(&_mutex);
            }
        }

    private:
        QMutex _mutex;
        QWaitCondition _idle;
        int _active = 0;
        bool _closed = false;
    };

    // A device frame whose display buffer is being copied to host memory, to become cache tiles.
    struct PendingCacheFill {
        std::uint64_t token = 0;
        std::vector<UpdateViewerParams::DeviceCacheTile> tiles;
        RectI roi;
        RectI bounds;
        int tileSize = 0;
        int bytesPerPixel = 4;
        int polls = 0;
    };

    // Starts writing the tiles of every readback that has completed into the viewer cache on the pool and drops the
    // ones that never will. Main thread, with the GL context current.
    void pollCacheReadbacks();

    void scheduleCachePoll();

    // Any thread: allocates the tiles of fill in the cache and copies them from the readback.
    void insertCacheTiles(const PendingCacheFill& fill,
                          const ViewerHandoffReadback& readback);

    // A playback frame whose viewer process the device runs while the main thread shows the frame before it.
    struct StagedDeviceFrame {
        UpdateViewerParamsPtr params;
        TextureRect texRect;
        std::uint64_t id = 0;
    };

    // Sets the cache-fill readback token of params, 0 when it wants none, and returns it.
    std::uint64_t assignReadbackToken(UpdateViewerParams& params);

    void addCacheFill(const UpdateViewerParams& params);

    // Uploads the device root of params into its texture now, or draws it on the CPU if the hand-off refuses it.
    void presentDeviceFrame(const UpdateViewerParamsPtr& params,
                            TexturePtr* texture,
                            ImagePtr* deviceDownload);

    // Starts the viewer process of the device root of params and keeps the frame in stagedFrames; false, with nothing
    // staged, if the hand-off refuses.
    bool stageDeviceFrame(const UpdateViewerParamsPtr& params);

    void showStagedFrame(const StagedDeviceFrame& staged);

    void discardStagedFrame(int textureIndex);

    // Shows each staged frame once the device has finished it, for the frame that no other follows.
    void scheduleStagedFlush();
#endif

    // After a refining frame is shown, asks for the current frame again so the render takes its next pass; the requests
    // of both textures share one, and one a newer request superseded asks for nothing.
    void requestRefinement(const UpdateViewerParamsPtr& params);

    // The input texture textureIndex shows now. Main thread only.
    EffectInstancePtr currentRefinementInput(int textureIndex) const;

    // After the request of age droppedAge was dropped because the hash of input moved from
    // droppedHash, asks for the current frame again on the main thread, unless a newer request
    // exists, input is gone, the hash moved back, a request asked for here is still queued, or the
    // dropped request was made for the last one asked for here.
    void requestAfterStaleHash(int textureIndex, U64 droppedAge, U64 droppedHash, U64 contextKey, const EffectInstancePtr& input);

    // Writes the sample counter of params over its texture, none for a pass of what the texture no longer shows.
    void showRefinementOverlay(const UpdateViewerParams& params);

    // Removes the counter of each texture whose input no longer has the counted node upstream. Main thread only.
    void clearStaleRefinementOverlays();

    // Writes over each texture where the render of the refining USDRender upstream of it is, while one is in
    // flight, and the memory its delegate reports, kept between the requests of a refinement. Main thread only.
    void pollLiveRenderStatus();

    /**
     * @brief Once playback has stopped, asks for the current frame again when playback showed a partial pass, so
     * that frame refines. Retries up to attempts times while the playback scheduler is still winding down.
     **/
    void refineAfterPlayback(int attempts);

    // Everything updateViewer() does once the texture holds the frame of params, or before the tiles of a CPU frame.
    void showFrame(const UpdateViewerParamsPtr& params,
                   TexturePtr texture,
                   const ImagePtr& deviceDownload,
                   bool deviceFrame);

    void redrawViewer()
    {
        Q_EMIT mustRedrawViewer();
    }

    // Main thread only. Releases the GIL while it waits for uiContextMutex: a call made under it can read a knob,
    // which can need the GIL.
    void writeUiContext(OpenGLViewerI* viewer);

    // Calls fn with the UI context and returns true, or returns false without calling it once the context is cleared.
    // Off the main thread fn runs under uiContextMutex and must not take it again. The main thread, the only writer,
    // never takes it here: it would wait for a render thread holding it, and deadlock if that thread waits for the GIL
    // the main thread holds.
    template <typename Fn>
    bool withUiContext(Fn&& fn) const
    {
        std::unique_lock<std::mutex> k(uiContextMutex, std::defer_lock);
        if (!qApp || (QThread::currentThread() != qApp->thread())) {
            k.lock();
        }
        OpenGLViewerI* const viewer = uiContext.load();
        if (!viewer) {
            return false;
        }
        fn(viewer);

        return true;
    }

    // False, leaving op as it was, once the context is cleared.
    bool readCompositingOperator(ViewerCompositingOperatorEnum* op) const;

    // True once the context is cleared.
    bool takesCpuFramesOnly() const;

    // Unlike ViewerInstance::markAllOnGoingRendersAsAborted(), keeps the oldest render only when told to.
    void abortOngoingRenders(bool keepOldest);

    // Which state of the overlay and of the graph a plan was started against.
    struct GpuPlacementStamp {
        U64 overlayGeneration = 0;
        U64 graphEdits = 0;

        bool operator==(const GpuPlacementStamp&) const = default;
    };

    GpuPlacementStamp currentGpuPlacementStamp() const;

    // Whether a dry run already planned the current state of the graph.
    bool hasDryRunGpuPlacement() const;

    /**
     * @brief Returns whether this changed what getGpuPlacementSnapshot() returns, by more than the identity of the
     * snapshot.
     *
     * The regions shown come from the dry run of the current state, which plans the whole displayed frame. A real
     * render only adds what it alone can know, which nodes computed pixels and which regions fell back, because what
     * it placed may cover only the tiles it had to render. It stands in for the regions until the dry run publishes.
     **/
    bool publishGpuPlacement(const GpuPlacementSnapshotBuilder& builder,
                             const GpuPlacementStamp& stamp,
                             bool isDryRun);

public:

    virtual void lock(const FrameEntryPtr& entry) OVERRIDE FINAL
    {
        QMutexLocker l(&textureBeingRenderedMutex);
        std::list<FrameEntryPtr>::iterator it =
            std::find(textureBeingRendered.begin(), textureBeingRendered.end(), entry);

        while ( it != textureBeingRendered.end() ) {
            textureBeingRenderedCond.wait(l.mutex());
            it = std::find(textureBeingRendered.begin(), textureBeingRendered.end(), entry);
        }
        ///Okay the image is not used by any other thread, claim that we want to use it
        assert( it == textureBeingRendered.end() );
        textureBeingRendered.push_back(entry);
    }

    virtual bool tryLock(const FrameEntryPtr& entry) OVERRIDE FINAL
    {
        QMutexLocker l(&textureBeingRenderedMutex);
        std::list<FrameEntryPtr>::iterator it =
            std::find(textureBeingRendered.begin(), textureBeingRendered.end(), entry);

        if ( it != textureBeingRendered.end() ) {
            return false;
        }
        ///Okay the image is not used by any other thread, claim that we want to use it
        assert( it == textureBeingRendered.end() );
        textureBeingRendered.push_back(entry);

        return true;
    }

    virtual void unlock(const FrameEntryPtr& entry) OVERRIDE FINAL
    {
        QMutexLocker l(&textureBeingRenderedMutex);
        std::list<FrameEntryPtr>::iterator it =
            std::find(textureBeingRendered.begin(), textureBeingRendered.end(), entry);

        ///The image must exist, otherwise this is a bug
        assert( it != textureBeingRendered.end() );
        textureBeingRendered.erase(it);
        ///Notify all waiting threads that we're finished
        textureBeingRenderedCond.wakeAll();
    }

    /**
     * @brief Returns the current render age of the viewer (a simple counter incrementing at each request).
     * The age is then incremented so the next call to getRenderAge will return the current value plus one.
     **/
    AbortableRenderInfoPtr createNewRenderRequest(int texIndex,
                                                  bool canAbort,
                                                  bool isSequential)
    {
        QMutexLocker k(&renderAgeMutex);
        U64 ret = renderAge[texIndex];

        if ( renderAge[texIndex] == std::numeric_limits<U64>::max() ) {
            renderAge[texIndex] = 0;
        } else {
            ++renderAge[texIndex];
        }

        AbortableRenderInfoPtr info = AbortableRenderInfo::create(canAbort, ret);
        // A current-frame request may show a frame still refining and ask for the next pass; a playback frame may be
        // one partial pass, which the frame playback stops on refines from once it is asked for again.
        info->setAcceptsRefinement();
        if (isSequential) {
            info->setPlaybackFrame();
        }

        // Playback renders several frames at once, each still wanted: only a current-frame
        // request replaces what came before it, and a playback frame replaces a current-frame one.
        AbortableRenderInfoPtr previous = lastRequest[texIndex].lock();
        if (previous && (!isSequential || !lastRequestSequential[texIndex])) {
            previous->setSuperseded();
        }
        lastRequest[texIndex] = info;
        lastRequestSequential[texIndex] = isSequential;
        updateStaleLocked();

        return info;
    }

    /**
     * @brief We keep track of ongoing renders internally. This function is called only by non
     * abortable renders to determine if we should abort anyway because the render is no longer interesting.
     **/
    bool isLatestRender(int texIndex,
                        U64 age) const
    {
        QMutexLocker k(&renderAgeMutex);

        return !currentRenderAges[texIndex].empty() && ( *currentRenderAges[texIndex].rbegin() )->getRenderAge() == age;
    }

    /**
     * @brief To be called to check if there we are the last requested render (true) or if there were
     * more recent requests (false).
     **/
    bool checkAgeNoUpdate(int texIndex,
                          U64 age)
    {
        QMutexLocker k(&renderAgeMutex);

        assert(age <= renderAge[texIndex]);
        if (age >= displayAge[texIndex]) {
            return true;
        } else {
            return false;
        }
    }

    /**
     * @brief To be called when a render is about to end (either because of a failure or of success).
     * If there was already a more recent render that had finished rendering, we return false meaning
     * it should not continue further for the current render and not redraw the viewer.
     * On the other hand, if we're the most recent render request, we return true and update the last
     * render age, meaning we should redraw the viewer.
     **/
    bool checkAndUpdateDisplayAge(int texIndex,
                                  U64 age)
    {
        QMutexLocker k(&renderAgeMutex);

        assert(age <= renderAge[texIndex]);
        if (age <= displayAge[texIndex]) {
            return false;
        }
        displayAge[texIndex] = age;
        updateStaleLocked();
        if (notifiedStale && progressNotifier) {
            progressNotifier();
        }

        return true;
    }

    /**
     * @brief Same as checkAndUpdateDisplayAge() for a render that ended without an image and was
     * not failed or black, but only when no newer request exists: a newer one is still on its way
     * to the display, and raising the display age past an older render that is still running would
     * make the display drop it.
     **/
    bool checkAndUpdateDisplayAgeIfNewest(int texIndex,
                                          U64 age)
    {
        QMutexLocker k(&renderAgeMutex);

        const U64 next = (age == std::numeric_limits<U64>::max()) ? 0 : age + 1;
        if ((next != renderAge[texIndex]) || (age <= displayAge[texIndex])) {
            return false;
        }
        displayAge[texIndex] = age;
        updateStaleLocked();

        return true;
    }

    /**
     * @brief True while either input has a request newer than the last one it displayed or
     * failed. renderAge is the age the next request will get, so the newest request is renderAge - 1.
     **/
    bool isStale() const
    {
        QMutexLocker k(&renderAgeMutex);

        return computeStaleLocked();
    }

    // Called with renderAgeMutex held. The notifier only posts a queued event, so it never
    // runs a receiver under the lock, and posting under it keeps transitions in order.
    void updateStaleLocked()
    {
        const bool stale = computeStaleLocked();

        if (stale == notifiedStale) {
            return;
        }
        notifiedStale = stale;
        if (staleNotifier) {
            staleNotifier(stale);
        }
    }

    bool computeStaleLocked() const
    {
        for (int i = 0; i < 2; ++i) {
            if (renderAge[i] > 1 && renderAge[i] - 1 > displayAge[i]) {
                return true;
            }
        }

        return false;
    }

    bool addOngoingRender(int texIndex,
                          const AbortableRenderInfoPtr& abortInfo)
    {
        QMutexLocker k(&renderAgeMutex);

        if ( !currentRenderAges[texIndex].empty() && ( ( *currentRenderAges[texIndex].rbegin() )->getRenderAge() >= abortInfo->getRenderAge() ) ) {
            return false;
        }
        currentRenderAges[texIndex].insert(abortInfo);

        return true;
    }

    bool removeOngoingRender(int texIndex,
                             U64 age)
    {
        QMutexLocker k(&renderAgeMutex);

        for (OnGoingRenders::iterator it = currentRenderAges[texIndex].begin(); it != currentRenderAges[texIndex].end(); ++it) {
            if ( (*it)->getRenderAge() == age ) {
                currentRenderAges[texIndex].erase(it);

                return true;
            }
        }

        return false;
    }

public Q_SLOTS:

    /**
     * @brief Slot called internally by the renderViewer() function when it wants to refresh the OpenGL viewer.
     * Do not call this yourself.
     **/
    void updateViewer(UpdateViewerParamsPtr params);

Q_SIGNALS:

    void mustRedrawViewer();

public:
    const ViewerInstance* const instance;
    // Written on the main thread only, under uiContextMutex. The main thread reads it without the lock, directly or
    // through withUiContext(); any other thread reads it through withUiContext(), or only tests it for null.
    std::atomic<OpenGLViewerI*> uiContext;
    mutable QMutex forceRenderMutex;
    bool forceRender[2]; /*!< true when we want to by-pass the cache*/
    // Only accessed from MT
    RefinementFollowUp refinement;
    // The request requestAfterStaleHash() last asked for: the ages, per texture, of the requests
    // made for it, from firstAge to before endAge. Main thread only.
    struct StaleHashFollowUp {
        bool made = false;
        // Set from the request until the queue it went to has been drained; endAge is unset meanwhile.
        bool asking = false;
        U64 firstAge[2] = { 0, 0 };
        U64 endAge[2] = { 0, 0 };
    };
    StaleHashFollowUp staleHashFollowUp;
    // Main thread only: whether playback showed a partial pass since it last stopped.
    bool playbackShowedPartial = false;
    // Main thread only: whether each texture shows a sample counter, and the node it counts.
    bool refinementCounterShown[2] = { false, false };
    NodeWPtr refinementCounterSource[2];
    // Main thread only: the status and memory pollLiveRenderStatus() last wrote over each texture, and the node
    // they are of.
    std::string liveRenderStatus[2];
    std::int64_t liveRenderMemory[2] = { -1, -1 };
    bool liveRenderPaused[2] = { false, false };
    NodeWPtr liveRenderSource[2];
    // Main thread only: whether each texture's status is of a render that has shown no counted or final image yet,
    // which the gaps between its requests must not blank.
    bool liveRenderAwaitingImage[2] = { false, false };
    // Main thread only: whether each texture shows a final image of the render renderStartSerial() gave
    // liveRenderFinalSerial for. Until another render starts for it, no status of the delegate is written over it.
    bool liveRenderFinalShown[2] = { false, false };
    U64 liveRenderFinalSerial[2] = { 0, 0 };
    QTimer* liveRenderStatusTimer = nullptr;
    mutable QMutex adaptiveDraftMutex;
    AdaptiveDraft adaptiveDraft;
    mutable QMutex isViewerPausedMutex;
    bool isViewerPaused[2]; /*!< When true we should no longer refresh the viewer */

    // updateViewer: stuff for handling the execution of updateViewer() in the main thread, @see UpdateViewerParams
    //is always called on the main thread, but the thread running renderViewer MUST
    //wait the entire time. This flag is here to make the renderViewer() thread wait
    //until the texture upload is finished by the main thread.

    // The layer and alpha knobs store IDs; rendering needs the descriptions they resolved to. Each
    // description is kept with the knob value it came from, and a value that resolves to nothing
    // keeps the previous description, so a missing layer renders as before without the saved ID
    // being overwritten.
    mutable QMutex viewerParamsMutex; //< protects the resolved layer fields and the partial-update fields
    std::string viewerParamsLayerID;
    ImageLayerDesc viewerParamsLayer;
    std::string viewerParamsAlphaID;
    ImageLayerDesc viewerParamsAlphaLayer;
    std::string viewerParamsAlphaChannelName;

    std::mutex gpuPlacementPublishMutex;
    mutable std::mutex gpuPlacementSnapshotMutex;
    GpuPlacementSnapshotPtr gpuPlacementSnapshot;
    GpuPlacementStamp gpuPlacementSnapshotStamp;
    GpuPlacementSnapshotPtr gpuPlacementRegions;
    GpuPlacementStamp gpuPlacementRegionsStamp;
    bool gpuPlacementRegionsFromDryRun = false;
    bool gpuPlacementRegionsPlaced = false;
    GpuPlacementSnapshotPtr gpuPlacementRun;
    GpuPlacementStamp gpuPlacementRunStamp;
    std::atomic<U64> gpuPlacementGraphEdits { 0 };
    std::shared_ptr<GpuPlacementPlanner> gpuPlacementPlanner;

    // Held by a thread other than the main thread while it calls the UI context, and by the main thread while it
    // writes it: the context is destroyed right after it is cleared, so a call must finish before the clear returns.
    // Only short calls are made under it, so clearing waits for one of them rather than for a render.
    mutable std::mutex uiContextMutex;

    // Main thread only. Non-zero while a ViewerInstance setter writes knobs: the setter applies the
    // change itself, so knobChanged() must not apply it a second time.
    int knobWritesFromSetter;
    bool lockColourApplied; // the grey lock colour was set by refreshLockDecoration
    bool colourBeforeLock; // the node had a user colour before the first lock
    double savedColour[3];
    unsigned int knobRenderRequests; // main thread only
    // Main thread only. Non-zero inside beginKnobEdits()/endKnobEdits(), which hold the knobs'
    // render requests back to one at the outermost end.
    int knobEditDepth;
    bool knobEditRenderPending;

    struct Knobs {
        KnobBoolWPtr enableGain;
        KnobDoubleWPtr gain; // f-stops
        KnobBoolWPtr enableGamma;
        KnobDoubleWPtr gamma;
        KnobBoolWPtr checkerboard;
        // First entries: Project default for the display and view, None for the look.
        KnobChoiceWPtr display;
        KnobChoiceWPtr view;
        KnobChoiceWPtr look;
        // Entry ids: kViewerProcessChoiceProjectDefault, kViewerProcessChoiceNone or a group's full name.
        KnobBoolWPtr enableViewerProcess;
        KnobChoiceWPtr viewerProcess;
        KnobChoiceWPtr processOutput;
        KnobChoiceWPtr gainOrder;

        KnobChoiceWPtr displayChannels[2];
        KnobLayerSelectWPtr layer;
        KnobChannelSelectWPtr alphaChannel;
        KnobIntWPtr inputs[2]; // input numbers, -1 for none
        KnobStringWPtr lockedInputs[10]; // script names in this viewer's collection, empty for none
        KnobStringWPtr owner;
        KnobChoiceWPtr operation;
        KnobDoubleWPtr wipeCenter;
        KnobDoubleWPtr wipeAmount;
        KnobDoubleWPtr wipeAngle; // radians
        KnobIntWPtr activeView;

        KnobBoolWPtr enableFps;
        KnobDoubleWPtr fps;
        KnobIntWPtr inPoint;
        KnobIntWPtr outPoint;
        KnobBoolWPtr enableUserRoI;
        KnobDoubleWPtr userRoIBottomLeft;
        KnobDoubleWPtr userRoISize;
        KnobBoolWPtr clipToFormat;
        KnobBoolWPtr fullFrame;
        KnobBoolWPtr enableDownscale;
        KnobChoiceWPtr downscaleLevel;
        KnobBoolWPtr renderEverything;
        KnobIntWPtr maxSamples; // 0: the render delegate's own count
        KnobBoolWPtr refinementPaused;
        KnobBoolWPtr polygonBudget;
        KnobDoubleWPtr polygonLimit;
        KnobBoolWPtr loadBudget;
        KnobDoubleWPtr loadLimit;
        KnobBoolWPtr countWholeScene;
        KnobDoubleWPtr cullDistance; // 0: off
        KnobDoubleWPtr fractionDistance; // 0: off
        KnobDoubleWPtr fractionPercent;
        KnobChoiceWPtr budgetBoxes;
        KnobBoolWPtr applyCameraExposure;
        KnobBoolWPtr view3D;
        KnobBoolWPtr plateEnabled;
        KnobChoiceWPtr plateInput;
        KnobDoubleWPtr plateOpacity;
    };
    Knobs knobs;

    // Main thread only.
    struct PlateOverride {
        NodeWPtr owner;
        NodeWPtr source;
        std::vector<QMetaObject::Connection> connections;
    };
    PlateOverride plateOverride;

    mutable QMutex textureBeingRenderedMutex;
    QWaitCondition textureBeingRenderedCond;
    std::list<FrameEntryPtr> textureBeingRendered; ///< a list of all the texture being rendered simultaneously

    //When painting, this is the last texture we've drawn onto so that we can update only the specific portion needed
    mutable QMutex lastRenderParamsMutex;
    UpdateViewerParamsPtr lastRenderParams[2];

    // The last full-quality cache lookup of input A, which the timeline's cached line follows.
    mutable QMutex lastLookupMutex;
    ViewerFrameFilter lastLookup;
    bool hasLastLookup;

    /*
     * @brief If this list is not empty, this is the list of canonical rectangles we should update on the viewer, completely
     * disregarding the RoI. This is protected by viewerParamsMutex
     */
    std::list<RectD> partialUpdateRects;

    /*
     * @brief If set, the viewport center will be updated to this point upon the next update of the texture, this is protected by
     * viewerParamsMutex
     */
    Point viewportCenter;
    bool viewportCenterSet;

    //True if during tracking
    bool isDoingPartialUpdates;
    mutable QMutex renderAgeMutex; // protects renderAge lastRenderAge currentRenderAges
    U64 renderAge[2];
    U64 displayAge[2];
    bool notifiedStale = false; // protected by renderAgeMutex
    std::function<void(bool)> staleNotifier; // set once at construction, before any request
    // Called, under renderAgeMutex, when a newer render is let through to the display while newer
    // requests keep the viewer stale. Set once at construction, before any request.
    std::function<void()> progressNotifier;

    //A priority list recording the ongoing renders. This is used for abortable renders (i.e: when moving a slider or scrubbing the timeline)
    //The purpose of this is to always at least keep 1 active render (non abortable) and abort more recent renders that do no longer make sense
    OnGoingRenders currentRenderAges[2];

    // The request createNewRenderRequest() last made per texture, so that the next one can mark
    // it superseded. Protected by renderAgeMutex.
    std::weak_ptr<AbortableRenderInfo> lastRequest[2];

    // What a texture's render is of. Requests for the same one come with no edit between them: a
    // redraw, a resize, a refinement pass queued before a cancel.
    struct RenderKey {
        bool set = false;
        U64 hash = 0;
        U64 contextKey = 0;
        int time = 0;
        int view = 0;

        bool operator==(const RenderKey& other) const
        {
            return (set == other.set) && (hash == other.hash) && (contextKey == other.contextKey) && (time == other.time) && (view == other.view);
        }
    };
    // Per texture, the last render let through and the one cancelViewerRenders() holds back: every
    // request for the held one renders nothing until a request for another clears it. Protected by
    // cancelledRenderMutex.
    mutable QMutex cancelledRenderMutex;
    RenderKey lastRenderKey[2];
    RenderKey cancelledRenderKey[2];

    // Whether a request for key is one a cancel holds back. Any thread.
    bool heldByCancel(int textureIndex, const RenderKey& key)
    {
        if ((textureIndex < 0) || (textureIndex > 1)) {
            return false;
        }
        QMutexLocker k(&cancelledRenderMutex);
        if (cancelledRenderKey[textureIndex].set && (cancelledRenderKey[textureIndex] == key)) {
            return true;
        }
        cancelledRenderKey[textureIndex] = RenderKey();
        lastRenderKey[textureIndex] = key;

        return false;
    }

    void holdCancelledRender(int textureIndex)
    {
        if ((textureIndex < 0) || (textureIndex > 1)) {
            return;
        }
        QMutexLocker k(&cancelledRenderMutex);
        cancelledRenderKey[textureIndex] = lastRenderKey[textureIndex];
    }

    void releaseCancelledRenders()
    {
        QMutexLocker k(&cancelledRenderMutex);
        cancelledRenderKey[0] = RenderKey();
        cancelledRenderKey[1] = RenderKey();
    }

    // Per texture, the render the newest request to start rendering is of, how many times that changed or a
    // Refresh rendered it again, and the age of the request it changed at. Protected by cancelledRenderMutex.
    RenderKey startedRenderKey[2];
    U64 startedRenderSerial[2] = { 0, 0 };
    U64 startedRenderAge[2] = { 0, 0 };

    // Any thread.
    void noteRenderStarted(int textureIndex, const RenderKey& key, U64 age, bool forced)
    {
        if ((textureIndex < 0) || (textureIndex > 1)) {
            return;
        }
        QMutexLocker k(&cancelledRenderMutex);
        if (forced || !(startedRenderKey[textureIndex] == key)) {
            startedRenderKey[textureIndex] = key;
            ++startedRenderSerial[textureIndex];
            // Only the first request of a render bounds which images are of it: a later request for the same
            // render, as the viewer redraws, may start before the final image of an earlier one is shown.
            startedRenderAge[textureIndex] = age;
        }
    }

    U64 renderStartSerial(int textureIndex, U64* age = nullptr) const
    {
        QMutexLocker k(&cancelledRenderMutex);
        if (age) {
            *age = startedRenderAge[textureIndex];
        }

        return startedRenderSerial[textureIndex];
    }
    bool lastRequestSequential[2];

    // What activeInputDataKindChanged() last announced. Only accessed from MT
    DataKindEnum notifiedInputDataKind = eDataKindImage;
    bool notifiedWipeDisabled = false;
    // An empty input reads as an image, yet the viewer may keep showing a scene through it.
    bool notifiedHasInputA = false;
    ViewerInstance::ActiveDisplayEnum notifiedDisplay = ViewerInstance::eActiveDisplayImage;
    bool notifiedCanSwitchTo3D = false;

    // Held from the age check of a scene or geometry evaluation to its publish, so a slower,
    // older evaluation never replaces the detail or scene of a newer one.
    std::mutex scenePublishMutex;
    mutable std::mutex lastSceneMutex; // protects lastScene, lastSceneError, lastSceneOk, lastSceneLoadSet, lastSceneReach, lastSceneDisplay*, geometryLayers
    ScenePayload lastScene[2];
    // Made on the first geometry the input of each texture shows.
    std::shared_ptr<GeoViewerLayer> geometryLayers[2];
    std::string lastSceneError[2];
    bool lastSceneOk[2];
    SceneLoadSetPtr lastSceneLoadSet[2];
    SceneLoadReachPtr lastSceneReach[2];
    // The image node whose display source lastScene was evaluated from, and the camera it renders
    // through. Unset for a scene evaluated from the input itself.
    NodeWPtr lastSceneDisplaySource[2];
    std::string lastSceneDisplayCamera[2];
    std::vector<std::string> lastSceneMessages[2];
    // One per texture, so each keeps its own memoized binding layers.
    mutable SceneDisplayBinding displayBinding[2];
    mutable std::mutex geometryPaintPreviewMutex; // protects geometryPaintPreview and geometryPaintPreviewApplied
    NodeWPtr geometryPaintPreview;
    // geometryPaintPreview while it applies; the node this viewer is registered with.
    NodeWPtr geometryPaintPreviewApplied;
    mutable std::mutex viewerProcessMutex; // protects viewerProcessRegistered
    // The Output of the Viewer Process group this viewer is registered with.
    NodeWPtr viewerProcessRegistered;
    // Per texture, the image of the input the Viewer Process read for the frame shown. Main thread.
    ImagePtr preProcessImages[2];

    // Keeps the nodes' memoized layers for this viewer's evaluations apart from other evaluators'.
    const U64 sceneContextId = SceneEvaluationContext::makeId();
    mutable std::mutex sceneLoadSetMutex; // protects sceneLoadSet
    SceneLoadSetPtr sceneLoadSet = std::make_shared<const SceneLoadSet>(SceneLoadSet::none());

#ifdef NATRON_HAVE_GPU
    // Only accessed from MT
    std::list<PendingCacheFill> pendingCacheFills;
    std::shared_ptr<CacheFillGate> cacheFillGate = std::make_shared<CacheFillGate>();
    std::uint64_t nextReadbackToken = 1;
    bool cachePollScheduled = false;
    std::optional<StagedDeviceFrame> stagedFrames[2];
    bool stagedFlushScheduled = false;
#endif
};

NATRON_NAMESPACE_EXIT


#endif // ifndef Natron_Engine_ViewerInstancePrivate_h
