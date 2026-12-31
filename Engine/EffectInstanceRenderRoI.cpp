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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "EffectInstance.h"
#include "EffectInstancePrivate.h"

#include <algorithm> // min, max
#include <cassert>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <sstream> // stringstream
#include <stdexcept>

#include <QThreadPool>
#include <QReadWriteLock>
#include <QCoreApplication>
#include <QtConcurrentMap> // QtCore on Qt4, QtConcurrent on Qt5
#include <QtConcurrentRun> // QtCore on Qt4, QtConcurrent on Qt5

#include "Global/QtCompat.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/BlockingBackgroundRender.h"
#include "Engine/Cache.h"
#include "Engine/CacheTier.h"
#include "Engine/DiskCacheNode.h"
#include "Engine/FrameArgsOverlay.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/GPUContextPool.h"
#include "Engine/Image.h"
#include "Engine/ImageParams.h"
#include "Engine/IsolatedJob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Log.h"
#include "Engine/Node.h"
#include "Engine/OSGLContext.h"
#include "Engine/OfxEffectInstance.h"
#include "Engine/OfxImageEffectInstance.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/PluginMemory.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"
#include "Engine/RenderStats.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/Settings.h"
#include "Engine/TLSHolder.h"
#include "Engine/ThreadPool.h"
#include "Engine/Timer.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

//#define NATRON_ALWAYS_ALLOCATE_FULL_IMAGE_BOUNDS

NATRON_NAMESPACE_ENTER

namespace {

// A bypassed render must not find the entry it replaces, nor leave one of its other levels to answer
// a later request of the layer. An image no wider than 32768 is a single pixel at the last level.
void
removeLayerFromCache(const ImageKey& key,
                     const ImageLayerDesc& layer)
{
    const unsigned int coarsestLevel = 15;

    key.forEachServingKey(coarsestLevel, 0, layer, eImageBitDepthByte, [](const ImageKey& candidate) {
        appPTR->removeFromNodeCache(candidate);

        return false;
    });
}

thread_local EffectInstance::RenderCacheStateEnum s_lastRenderCacheState = EffectInstance::eRenderCacheStateBypass;
thread_local bool s_lastRenderExecuted = false;

// Publishes its state when renderRoI returns, so that renders nested in the same call cannot overwrite it.
class RenderCacheStateRecorder {
public:
    RenderCacheStateRecorder()
        : _state(EffectInstance::eRenderCacheStateBypass)
        , _executed(false)
    {
    }

    ~RenderCacheStateRecorder()
    {
        s_lastRenderCacheState = _state;
        s_lastRenderExecuted = _executed;
    }

    void set(EffectInstance::RenderCacheStateEnum state)
    {
        _state = state;
    }

    void setExecuted()
    {
        _executed = true;
        _fresh.setFresh(true);
    }

    // The output holds pixels an upstream node computed for this render and this one passed through.
    void setPassedFreshPixels()
    {
        _fresh.setFresh(true);
    }

private:
    EffectInstance::RenderCacheStateEnum _state;
    bool _executed;
    PullFreshRecorder _fresh;
};

// Rerendering any plane of an action runs the whole action, so each image is charged all of it.
template <typename LayersToRender>
void
recordRecomputeCost(const LayersToRender& layersToRender,
                    double ownNs,
                    const CacheRetentionSignalsPtr& retention,
                    std::uint64_t renderSequence)
{
    double renderedPixels = 0.;
    for (const auto& rect : layersToRender.rectsToRender) {
        if (!rect.isIdentity) {
            renderedPixels += (double)rect.rect.area();
        }
    }
    if (renderedPixels <= 0.) {
        return;
    }

    // The rectangles are in the coordinates of the image the action wrote, which a downscaled output is not.
    const auto first = layersToRender.layers.begin();
    if ((first == layersToRender.layers.end()) || !first->second.renderMappedImage) {
        return;
    }
    // A private image covers only what was left to render: the cost is that of the whole entry it completes.
    RectI wholeBounds = first->second.renderMappedImage->getBounds();
    if (first->second.cacheEntry) {
        wholeBounds.merge(first->second.cacheEntry->getBounds());
    }
    const double wholePixels = (double)wholeBounds.area();

    std::set<ImagePtr> rendered;
    for (const auto& layer : layersToRender.layers) {
        rendered.insert(layer.second.cacheEntry ? layer.second.cacheEntry : layer.second.fullscaleImage);
        rendered.insert(layer.second.downscaleImage);
    }
    for (const ImagePtr& image : rendered) {
        if (image) {
            CacheEntryHeader& header = *image->getEntryHeader();
            const float cost = CacheEviction::costAfterRender(header.recomputeCostNs.load(), ownNs, wholePixels, renderedPixels);
            header.recomputeCostNs.store(cost);
            // Kept on an uncached private image too: it is the only measurement a node that admits nothing leaves behind.
            retention->rememberCost(cost);
            CacheRetention::noteStored(header, retention, renderSequence);
        }
    }
}

template <typename LayersToRender>
void
noteImagesServed(const LayersToRender& layersToRender,
                 const CacheRetentionSignalsPtr& retention,
                 std::uint64_t renderSequence)
{
    for (const auto& layer : layersToRender.layers) {
        if (layer.second.fullscaleImage) {
            CacheRetention::noteHit(*layer.second.fullscaleImage->getEntryHeader(), retention, renderSequence);
        }
        if (layer.second.downscaleImage && (layer.second.downscaleImage != layer.second.fullscaleImage)) {
            CacheRetention::noteHit(*layer.second.downscaleImage->getEntryHeader(), retention, renderSequence);
        }
    }
}

thread_local int tRenderRoIDepth = 0;

// Nested renderRoI() calls on the thread, such as an input pulled through getImage(), render with the context the
// outermost one took, so only the outermost hands it back.
class RenderGLContextLease {
public:
    RenderGLContextLease()
    {
        ++tRenderRoIDepth;
    }

    ~RenderGLContextLease()
    {
        if ((--tRenderRoIDepth == 0) && appPTR) {
            appPTR->getGPUContextPool()->releaseContextForCurrentThread();
        }
    }

    RenderGLContextLease(const RenderGLContextLease&) = delete;
    RenderGLContextLease& operator=(const RenderGLContextLease&) = delete;
};

} // namespace

EffectInstance::RenderCacheStateEnum
EffectInstance::takeLastRenderCacheState()
{
    const RenderCacheStateEnum state = s_lastRenderCacheState;

    s_lastRenderCacheState = eRenderCacheStateBypass;

    return state;
}

bool
EffectInstance::takeLastRenderExecuted()
{
    const bool executed = s_lastRenderExecuted;

    s_lastRenderExecuted = false;

    return executed;
}

/*
 * @brief Moves context one identity hop upstream: to the single context effect requests input
 * inputNb under when it renders under context, setting contextSet; context is left alone when
 * effect requests that input under its own context, or under several.
 */
static void
applyIdentityHopContext(const EffectInstance* effect,
                        int inputNb,
                        double time,
                        ViewIdx view,
                        RenderContextPtr* context,
                        bool* contextSet)
{
    std::vector<RenderContextPtr> inputContexts;
    if (effect->getInputContexts(inputNb, time, view, *context, &inputContexts) && (inputContexts.size() == 1)) {
        *context = inputContexts.front();
        *contextSet = true;
    }
}

/*
 * @brief Split all rects to render in smaller rects and check if each one of them is identity.
 * For identity rectangles, we just call renderRoI again on the identity input in the tiledRenderingFunctor.
 * For non-identity rectangles, compute the bounding box of them and render it
 */
static void
optimizeRectsToRender(EffectInstance* self,
                      const RectI & inputsRoDIntersection,
                      const std::list<RectI> & rectsToRender,
                      const double time,
                      const ViewIdx view,
                      const RenderScale & renderMappedScale,
                      std::list<EffectInstance::RectToRender>* finalRectsToRender)
{
    const ParallelRenderArgsPtr selfArgs = self->getFrameArgs();
    const RenderContextPtr consumerContext = selfArgs ? selfArgs->context : RenderContextPtr();
    for (std::list<RectI>::const_iterator it = rectsToRender.begin(); it != rectsToRender.end(); ++it) {
        std::vector<RectI> splits = it->splitIntoSmallerRects(0);
        EffectInstance::RectToRender nonIdentityRect;
        nonIdentityRect.isIdentity = false;
        nonIdentityRect.identityTime = 0;
        nonIdentityRect.identityView = view;
        nonIdentityRect.rect.x1 = std::numeric_limits<int>::max();
        nonIdentityRect.rect.x2 = std::numeric_limits<int>::min();
        nonIdentityRect.rect.y1 = std::numeric_limits<int>::max();
        nonIdentityRect.rect.y2 = std::numeric_limits<int>::min();

        bool nonIdentityRectSet = false;
        for (std::size_t i = 0; i < splits.size(); ++i) {
            double identityInputTime = 0.;
            int identityInputNb = -1;
            bool identity = false;
            ViewIdx inputIdentityView(view);
            if ( !splits[i].intersects(inputsRoDIntersection) ) {
                identity = self->isIdentity_public(false, 0, time, renderMappedScale, splits[i], view, &identityInputTime, &inputIdentityView, &identityInputNb);
            } else {
                identity = false;
            }

            if (identity) {
                EffectInstance::RectToRender r;
                r.isIdentity = true;

                // Walk along the identity branch until we find the non identity input, or NULL in we case we will
                // just render black and transparent. Each node on the way is asked at the time and view
                // the previous hop pulls it at, so a node shifting time or view before another
                // pass-through is followed to the doubly shifted source. Each hop is taken under the
                // context the node it leaves requests that input under, so a node on the way setting
                // context variables over its input is walked through with its variables applied, as
                // the main identity path pulls it.
                RenderContextPtr walkContext = consumerContext;
                bool walkContextSet = false;
                applyIdentityHopContext(self, identityInputNb, time, view, &walkContext, &walkContextSet);
                double hopTime = identityInputTime;
                ViewIdx hopView = inputIdentityView;
                EffectInstancePtr identityInput = self->getIdentitySource(identityInputNb);
                if (identityInput) {
                    for (;; ) {
                        double nextTime = hopTime;
                        ViewIdx nextView = hopView;
                        int nextInputNb = -1;
                        {
                            ActionContextScope acting(walkContextSet, walkContext);
                            identity = identityInput->isIdentity_public(false, 0, hopTime, renderMappedScale, splits[i], hopView, &nextTime, &nextView, &nextInputNb);
                        }
                        // A node identity of itself at another time or view is left for its own
                        // renderRoI to resolve, at the time and view it is pulled at.
                        if (!identity || (nextInputNb == -2)) {
                            break;
                        }
                        EffectInstancePtr subIdentityInput = identityInput->getIdentitySource(nextInputNb);
                        if (subIdentityInput == identityInput) {
                            break;
                        }
                        if (subIdentityInput) {
                            ActionContextScope acting(walkContextSet, walkContext);
                            applyIdentityHopContext(identityInput.get(), nextInputNb, hopTime, hopView, &walkContext, &walkContextSet);
                        }

                        identityInput = subIdentityInput;
                        hopTime = nextTime;
                        hopView = nextView;
                        if (!subIdentityInput) {
                            break;
                        }
                    }
                }
                r.identityInput = identityInput;
                r.identityContext = walkContext;
                r.identityContextSet = walkContextSet;
                r.identityTime = hopTime;
                r.identityView = hopView;
                r.rect = splits[i];
                finalRectsToRender->push_back(r);
            } else {
                nonIdentityRectSet = true;
                nonIdentityRect.rect.x1 = std::min(splits[i].x1, nonIdentityRect.rect.x1);
                nonIdentityRect.rect.x2 = std::max(splits[i].x2, nonIdentityRect.rect.x2);
                nonIdentityRect.rect.y1 = std::min(splits[i].y1, nonIdentityRect.rect.y1);
                nonIdentityRect.rect.y2 = std::max(splits[i].y2, nonIdentityRect.rect.y2);
            }
        }
        if (nonIdentityRectSet) {
            finalRectsToRender->push_back(nonIdentityRect);
        }
    }
} // optimizeRectsToRender

ImagePtr
EffectInstance::convertLayersFormatsIfNeeded(const ImagePtr& inputImage,
                                             const RectI& roi,
                                             const ImageLayerDesc& targetComponents,
                                             ImageBitDepthEnum targetDepth,
                                             int channelForAlpha)
{
    // Do not do any conversion for OpenGL textures, OpenGL is managing it for us.
    if (inputImage->getStorageMode() == eStorageModeGLTex) {
        return inputImage;
    }
    bool imageConversionNeeded = ( /*!targetIsMultiPlanar &&*/ targetComponents.getNumComponents() != inputImage->getComponents().getNumComponents() ) || targetDepth != inputImage->getBitDepth();

    if (!imageConversionNeeded) {
        return inputImage;
    } else {
        /**
         * Lock the downscaled image so it cannot be resized while creating the temp image and calling convertToFormat.
         **/
        Image::ReadAccess acc = inputImage->getReadRights();
        const RectI& bounds = inputImage->getBounds();
        // The copy is keyed like the source and carries no bitmap, so its bounds must be exactly what it holds.
        RectI convertedBounds = roi.intersect(bounds);
        if (convertedBounds.isNull()) {
            convertedBounds = bounds;
        }
        ImagePtr tmp = std::make_shared<Image>(targetComponents,
                                               inputImage->getRoD(),
                                               convertedBounds,
                                               inputImage->getMipmapLevel(),
                                               inputImage->getPixelAspectRatio(),
                                               targetDepth,
                                               inputImage->getFieldingOrder(),
                                               false);
        tmp->setKey(inputImage->getKey());
        inputImage->convertToFormat(convertedBounds, channelForAlpha, false, tmp.get());

        return tmp;
    }
}

// An image for the render alone, like entry over bounds: other renders keep reading entry while this one writes.
static ImagePtr
makeImageLike(const ImagePtr& entry,
              const RectI& bounds)
{
    const ImagePtr image = std::make_shared<Image>(entry->getComponents(),
                                                   entry->getRoD(),
                                                   bounds,
                                                   entry->getMipmapLevel(),
                                                   entry->getPixelAspectRatio(),
                                                   entry->getBitDepth(),
                                                   entry->getFieldingOrder(),
                                                   true);
    image->setKey(entry->getKey());

    return image;
}

// For a caller holding the Image::PublishLocker of *entry. Each rectangle's pixels and bitmap are copied under one
// write lock of the entry, so a reader of the entry sees the rectangle either unrendered or finished.
static void
pasteRenderedInto(ImagePtr* entry,
                  const Image& rendered,
                  const std::list<RectI>& rects,
                  const RectI& neededBounds)
{
    RectI bounds = neededBounds;
    bounds.merge(rendered.getBounds());
    if (!bounds.isNull() && ((*entry)->getStorageMode() != eStorageModeGLTex)) {
        Image::ensureBoundsByCopyLocked(entry, bounds);
    }
    for (const RectI& rect : rects) {
        if (!rect.isNull()) {
            (*entry)->pasteFrom(rendered, rect, true);
        }
    }
}

// Fills completed with the pixels of entry it covers and the rectangles rendered over them.
static void
pasteEntryAndRendered(Image* completed,
                      const Image& entry,
                      const Image& rendered,
                      const std::list<RectI>& rects)
{
    const RectI fromEntry = entry.getBounds().intersect(completed->getBounds());
    if (!fromEntry.isNull()) {
        completed->pasteFrom(entry, fromEntry, true);
    }
    for (const RectI& rect : rects) {
        if (!rect.isNull()) {
            completed->pasteFrom(rendered, rect, true);
        }
    }
}

static RectI
completedBounds(const Image& rendered,
                const RectI& neededBounds)
{
    RectI bounds = neededBounds;
    bounds.merge(rendered.getBounds());

    return bounds;
}

// The pixels the caller asked for, from an entry the cache no longer lets this render complete, and what it rendered.
// Only neededBounds is copied: the entry may span far beyond it, and the copy is outside the cache's accounting.
static ImagePtr
completeOutOfCache(const ImagePtr& entry,
                   const Image& rendered,
                   const std::list<RectI>& rects,
                   const RectI& neededBounds)
{
    const ImagePtr completed = makeImageLike(entry, completedBounds(rendered, neededBounds));
    pasteEntryAndRendered(completed.get(), *entry, rendered, rects);

    return completed;
}

// Caches rendered, an unpublished image, unless another render of the same image cached one first: rendered then
// completes that one. Returns the image holding roi: the cached one when it does, else rendered. Nothing is cached when
// the node's images were purged since stamp: the render may have read files rewritten since.
static ImagePtr
publishUnpublished(const ImagePtr& rendered,
                   const std::list<RectI>& rects,
                   const RectI& roi,
                   const RectI& neededBounds,
                   std::uint64_t renderSequence,
                   const CachePurgeStamp& stamp)
{
    Image::PublishLocker publishing(*rendered);
    bool published = false;
    ImagePtr existing = appPTR->publishImage(rendered, stamp, &published);
    if (!existing || !existing->getEntryHeader()->servesRequest(renderSequence)) {
        return rendered;
    }
    pasteRenderedInto(&existing, *rendered, rects, neededBounds);
    // The cost was measured on rendered, which leaves no trace in the cache.
    CacheEntryHeader& header = *existing->getEntryHeader();
    const float cost = rendered->getEntryHeader()->recomputeCostNs.load();
    if (cost > header.recomputeCostNs.load()) {
        header.recomputeCostNs.store(cost);
    }
    std::list<RectI> missing;
    existing->getRestToRender(roi, missing);

    return missing.empty() ? existing : rendered;
}

// Completes the entry the cache holds now for the key of lookedUp, which other renders may have grown and replaced
// since this one looked it up. Returns the image holding roi: that entry when it does, else a private image. Nothing is
// pasted or cached when the node's images were purged since stamp: the render may have read files rewritten since.
static ImagePtr
publishOverCachedEntry(const ImagePtr& lookedUp,
                       const Image& rendered,
                       const std::list<RectI>& rects,
                       const RectI& roi,
                       const RectI& neededBounds,
                       std::uint64_t renderSequence,
                       const CachePurgeStamp& stamp)
{
    bool entryGone = false;
    {
        Image::PublishLocker publishing(*lookedUp);
        ImagePtr current = Image::currentCachedImage(lookedUp, stamp);
        if (current && current->getEntryHeader()->servesRequest(renderSequence)) {
            const bool grownFromLookedUp = (current == lookedUp);
            pasteRenderedInto(&current, rendered, rects, neededBounds);
            if (grownFromLookedUp) {
                return current;
            }
            // An entry cached after the looked up one left may lack the part of roi this render found cached.
            std::list<RectI> missing;
            current->getRestToRender(roi, missing);
            if (missing.empty()) {
                return current;
            }
        }
        entryGone = !current;
    }

    if (!entryGone || Image::cachePurgedSince(lookedUp, stamp)) {
        return completeOutOfCache(lookedUp, rendered, rects, neededBounds);
    }

    // The entry was removed without a purge, as eviction does: the completed pixels are cached afresh, like a miss's,
    // so that the next request does not render them again.
    const ImageParamsPtr params = std::make_shared<ImageParams>(*lookedUp->getParams());
    params->setBounds(completedBounds(rendered, neededBounds));
    ImagePtr completed;
    appPTR->createUnpublishedImage(lookedUp->getKey(), params, &completed);
    if (!completed) {
        return completeOutOfCache(lookedUp, rendered, rects, neededBounds);
    }
    // The cache makes entries without their buffer.
    completed->allocateMemory();
    copyEntryState(*lookedUp->getEntryHeader(), completed->getEntryHeader().get());
    pasteEntryAndRendered(completed.get(), *lookedUp, rendered, rects);

    return publishUnpublished(completed, rects, roi, neededBounds, renderSequence, stamp);
}

EffectInstance::RenderRoIRetCode
EffectInstance::renderRoI(const RenderRoIArgs& args,
                          std::map<ImageLayerDesc, ImagePtr>* outputLayers)
{
    const RenderGLContextLease glContextLease;
    CacheRecomputeStopwatch wholeCall;

    //Do nothing if no components were requested
    if ( args.components.empty() ) {
        qDebug() << getScriptName_mt_safe().c_str() << "renderRoi: Early bail-out components requested empty";

        return eRenderRoIRetCodeOk;
    }
    if ( args.roi.isNull() ) {
        qDebug() << getScriptName_mt_safe().c_str() << "renderRoi: Early bail-out ROI requested empty ";

        return eRenderRoIRetCodeOk;
    }

    // Make sure this call is not made recursively from getImage on a render clone on which we are already calling renderRoI.
    // If so, forward the call to the main instance
    if (_imp->mainInstance) {
        return _imp->mainInstance->renderRoI(args, outputLayers);
    }

    RenderCacheStateRecorder cacheStateRecorder;

    // Taken before the cache lookup and before any input is read: a node purges its images under an unchanged hash
    // after rewriting the files it reads, and what this render made from the old files must then stay out of the cache.
    const CachePurgeStamp purgeStamp = appPTR->nodeCachePurgeStamp();

    {
        const AppInstancePtr app = getApp();
        const ProjectPtr project = app ? app->getProject() : ProjectPtr();
        std::string ocioError;
        if (project && project->getOCIOConfigError(&ocioError)) {
            setPersistentMessage(eMessageTypeError, ocioError);

            return eRenderRoIRetCodeFailed;
        }
    }

    //Create the TLS data for this node if it did not exist yet
    EffectTLSDataPtr tls = _imp->tlsData->getOrCreateTLSData();
    assert(tls);
    OSGLContextPtr glContext;
    AbortableRenderInfoPtr abortInfo;
    ParallelRenderArgsPtr frameArgs = getFrameArgs();
    if (!frameArgs) {
        qDebug() << QThread::currentThread() << "[BUG]:" << getScriptName_mt_safe().c_str() <<  "Thread-storage for the render of the frame was not set.";

        frameArgs = std::make_shared<ParallelRenderArgs>();
        {
            NodesWList outputs;
            getNode()->getOutputs_mt_safe(outputs);
            frameArgs->visitsCount = (int)outputs.size();
        }
        frameArgs->time = args.time;
        frameArgs->nodeHash = getHash();
        frameArgs->view = args.view;
        frameArgs->isSequentialRender = false;
        frameArgs->isRenderResponseToUserInteraction = true;
        FrameArgsToken(this, frameArgs).leaveInstalled();
    } else {
        // The hash must not have changed if we did a pre-pass.
        abortInfo = frameArgs->abortInfo.lock();
        assert(!frameArgs->request || frameArgs->nodeHash == frameArgs->request->nodeHash);
    }

    if (frameArgs->stats && frameArgs->stats->isTrackingRenderRoICalls()) {
        frameArgs->stats->noteRenderRoI(getNode(), args.time, args.view);
    }

    ///For writer we never want to cache otherwise the next time we want to render it will skip writing the image on disk!
    bool byPassCache = args.byPassCache;

    ///Use the hash at this time, and then copy it to the clips in the thread-local storage to use the same value
    ///through all the rendering of this frame.
    U64 nodeHash = frameArgs->nodeHash;
    const CleanHashSnapshot clean(getNode(), frameArgs->context);
    const NodeMetadataConstPtr renderMetadata = getRenderMetadata(frameArgs, args.time, args.view);
    const double par = renderMetadata->getPixelAspectRatio(-1);
    const ImageFieldingOrderEnum fieldingOrder = renderMetadata->getOutputFielding();
    const unsigned int mipmapLevel = args.mipmapLevel;
    SupportsEnum supportsRS = supportsRenderScaleMaybe();
    ///This flag is relevant only when the mipmapLevel is different than 0. We use it to determine
    ///whether the plug-in should render in the full scale image, and then we downscale afterwards or
    ///if the plug-in can just use the downscaled image to render.
    bool renderFullScaleThenDownscale = (supportsRS == eSupportsNo && mipmapLevel != 0);
    unsigned int renderMappedMipmapLevel;
    if (renderFullScaleThenDownscale) {
        renderMappedMipmapLevel = 0;
    } else {
        renderMappedMipmapLevel = args.mipmapLevel;
    }
    RenderScale renderMappedScale( RenderScale::fromMipmapLevel(renderMappedMipmapLevel) );
    assert(isSupportedRenderScale(supportsRS, renderMappedScale));


    const FrameViewRequest* requestPassData = 0;
    if (frameArgs->request) {
        requestPassData = frameArgs->request->getFrameViewRequest(args.time, args.view);
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Get the RoD ///////////////////////////////////////////////////////////////

    RectD rodNc; //!< rod is in canonical coordinates
    bool isProjectFormat = false;
    {
        ///if the rod is already passed as parameter, just use it and don't call getRegionOfDefinition
        if ( !args.preComputedRoD.isNull() ) {
            rodNc = args.preComputedRoD;
        } else {
            ///Check if the pre-pass already has the RoD
            if (requestPassData) {
                rodNc = requestPassData->globalData.rod;
                isProjectFormat = requestPassData->globalData.isProjectFormat;
            } else {
                assert(isSupportedRenderScale(supportsRS, renderMappedScale));
                StatusEnum stat = getRegionOfDefinition_public(nodeHash, args.time, renderMappedScale, args.view, &rodNc, &isProjectFormat);

                ///The rod might be NULL for a roto that has no beziers and no input
                if (stat == eStatusFailed) {
                    ///if getRoD fails, this might be because the RoD is null after all (e.g: an empty Roto node), we don't want the render to fail
                    return eRenderRoIRetCodeOk;
                } else if ( rodNc.isNull() ) {
                    //Nothing to render
                    return eRenderRoIRetCodeOk;
                }
                if ( (supportsRS == eSupportsMaybe) && (renderMappedMipmapLevel != 0) ) {
                    // supportsRenderScaleMaybe may have changed, update it
                    supportsRS = supportsRenderScaleMaybe();
                    renderFullScaleThenDownscale = (supportsRS == eSupportsNo && mipmapLevel != 0);
                    if (renderFullScaleThenDownscale) {
                        renderMappedScale = RenderScale::identity;
                        renderMappedMipmapLevel = 0;
                    }
                }
            }
        }
    }
    const RectD rod = rodNc;
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// End get RoD ///////////////////////////////////////////////////////////////

    /// Determine needed layers
    ComponentsNeededMapPtr neededComps = std::make_shared<ComponentsNeededMap>();
    ComponentsNeededMap::iterator foundOutputNeededComps;
    std::bitset<4> processChannels;
    ProcessChannelsPerPlaneMap processChannelsPerPlane;
    std::list<ImageLayerDesc> passThroughLayers;
    int ptInputNb;
    double ptTime;
    int ptView;
    {
        getComponentsNeededAndProduced_public(nodeHash, args.time, args.view, neededComps.get(), &passThroughLayers, &ptTime, &ptView, &processChannels, &processChannelsPerPlane, &ptInputNb);

        foundOutputNeededComps = neededComps->find(-1);
        if (foundOutputNeededComps == neededComps->end()) {
            return eRenderRoIRetCodeOk;
        }
    }
    const std::list<ImageLayerDesc>& outputComponents = foundOutputNeededComps->second;

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Handle pass-through for layers //////////////////////////////////////////////////////////
    std::list<ImageLayerDesc> requestedComponents;
    {
        {

            EffectInstancePtr passThroughInput = getInput(ptInputNb);
            /*
             * For all requested layers, check which components can be produced in output by this node.
             * If the components are from the color layer, if another set of components of the color layer is present
             * we try to render with those instead.
             */
            for (std::list<ImageLayerDesc>::const_iterator it = args.components.begin(); it != args.components.end(); ++it) {
                // We may not request paired layers
                assert(it->getNumComponents() > 0);

                std::list<ImageLayerDesc>::const_iterator foundInOutputComps = ImageLayerDesc::findEquivalentLayer(*it, outputComponents.begin(), outputComponents.end());
                if (foundInOutputComps != outputComponents.end()) {
                    requestedComponents.push_back(*foundInOutputComps);
                } else {
                    std::list<ImageLayerDesc>::iterator foundEquivalent = ImageLayerDesc::findEquivalentLayer(*it, passThroughLayers.begin(), passThroughLayers.end());

                    // If  the requested component is not present, then it will just return black and transparent to the plug-in.
                    if (foundEquivalent != passThroughLayers.end()) {
                        std::unique_ptr<RenderRoIArgs> inArgs ( new RenderRoIArgs(args) );
                        inArgs->preComputedRoD.clear();
                        inArgs->components.clear();
                        inArgs->components.push_back(*foundEquivalent);
                        inArgs->time = ptTime;
                        inArgs->view = ViewIdx(ptView);

                        if (!passThroughInput) {
                            return eRenderRoIRetCodeFailed;
                        }

                        std::map<ImageLayerDesc, ImagePtr> inputLayers;
                        // A pass-through plane is pulled under the context this node requests the
                        // input under, as the identity input is.
                        InputContextArgs passThroughContext(this, passThroughInput, ptInputNb, args.time, args.view);
                        bool freshInput = false;
                        RenderRoIRetCode inputRetCode = renderInputOrTakeFromStore(passThroughInput, ptInputNb, inArgs.get(), &inputLayers, this, &passThroughContext, &freshInput);
                        assert(inputLayers.size() == 1 || inputLayers.empty());
                        if ((inputRetCode == eRenderRoIRetCodeAborted) || (inputRetCode == eRenderRoIRetCodeFailed) || inputLayers.empty()) {
                            return inputRetCode;
                        }
                        if (freshInput) {
                            getNode()->noteInputExecution(ptInputNb);
                            cacheStateRecorder.setPassedFreshPixels();
                        }
                        outputLayers->insert(std::make_pair(*it, inputLayers.begin()->second));
                    }
                }
            }
        }

        /// There might be only layers to render that were fetched from upstream
        if ( requestedComponents.empty() ) {
            return eRenderRoIRetCodeOk;
        }
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// End pass-through for layers //////////////////////////////////////////////////////////

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Check if effect is identity ///////////////////////////////////////////////////////////////
    {
        double inputTimeIdentity = 0.;
        int inputNbIdentity;
        ViewIdx inputIdentityView(args.view);
        assert(isSupportedRenderScale(supportsRS, renderMappedScale));
        bool identity;
        const RectI pixelRod = rod.toPixelEnclosing(args.mipmapLevel, par);
        ViewInvarianceLevel viewInvariance = isViewInvariant();

        if ( (args.view != 0) && (viewInvariance == eViewInvarianceAllViewsInvariant) ) {
            identity = true;
            inputNbIdentity = -2;
            inputTimeIdentity = args.time;
        } else {
            try {
                if (requestPassData) {
                    inputTimeIdentity = requestPassData->globalData.inputIdentityTime;
                    inputNbIdentity = requestPassData->globalData.identityInputNb;
                    identity = requestPassData->globalData.isIdentity;
                    inputIdentityView = requestPassData->globalData.identityView;
                } else {
                    identity = isIdentity_public(true, nodeHash, args.time, renderMappedScale, pixelRod, args.view, &inputTimeIdentity, &inputIdentityView, &inputNbIdentity);
                }
            } catch (...) {
                return eRenderRoIRetCodeFailed;
            }
        }

        if ( (supportsRS == eSupportsMaybe) && (mipmapLevel != 0) ) {
            // supportsRenderScaleMaybe may have changed, update it
            renderFullScaleThenDownscale = true;
            renderMappedScale = RenderScale::identity;
            renderMappedMipmapLevel = 0;
        }

        if (identity) {
            ///The effect is an identity but it has no inputs
            if (inputNbIdentity == -1) {
                return eRenderRoIRetCodeOk;
            } else if (inputNbIdentity == -2) {
                // This special value of -2 indicates that the plugin is identity of itself at another
                // time or view: either differing is a valid hop, both equal would recurse forever.
                const ViewIdx selfIdentityView = (viewInvariance == eViewInvarianceAllViewsInvariant) ? ViewIdx(0) : inputIdentityView;
                assert(inputTimeIdentity != args.time || selfIdentityView != args.view);

                if ((inputTimeIdentity != args.time) || (selfIdentityView != args.view)) {
                    std::unique_ptr<RenderRoIArgs> argCpy ( new RenderRoIArgs(args) );
                    argCpy->time = inputTimeIdentity;
                    argCpy->view = selfIdentityView;

                    argCpy->preComputedRoD.clear(); //< clear as the RoD of the identity input might not be the same (reproducible with Blur)

                    takeLastRenderExecuted();
                    takeLastPullFresh();
                    const RenderRoIRetCode selfCode = renderRoI(*argCpy, outputLayers);
                    const bool selfFresh = takeLastPullFresh();
                    if (takeLastRenderExecuted()) {
                        cacheStateRecorder.setExecuted();
                    } else if (selfFresh) {
                        cacheStateRecorder.setPassedFreshPixels();
                    }

                    return selfCode;
                }
            }

            double firstFrame, lastFrame;
            getFrameRange_public(nodeHash, &firstFrame, &lastFrame);

            EffectInstancePtr inputEffectIdentity = getIdentitySource(inputNbIdentity);
            if (inputEffectIdentity) {
                if ( frameArgs->stats && frameArgs->stats->isInDepthProfilingEnabled() ) {
                    frameArgs->stats->setNodeIdentity( getNode(), inputEffectIdentity->getNode() );
                }


                std::unique_ptr<RenderRoIArgs> inputArgs ( new RenderRoIArgs(args) );
                inputArgs->time = inputTimeIdentity;
                inputArgs->view = inputIdentityView;

                // Make sure we do not hold the RoD for this effect
                inputArgs->preComputedRoD.clear();

                // An identity node is a pass-through for layers: it asks the identity input for
                // exactly the planes the caller asked for, whatever its own layer knob selects.
                inputArgs->components = requestedComponents;

                // The identity input is pulled under the context this node requests it under, as
                // the request pass planned it: a node setting context variables may pass its
                // input through.
                InputContextArgs identityContext(this, inputEffectIdentity, inputNbIdentity, args.time, args.view);
                std::map<ImageLayerDesc, ImagePtr> identityLayers;
                bool freshInput = false;
                RenderRoIRetCode ret = renderInputOrTakeFromStore(inputEffectIdentity, inputNbIdentity, inputArgs.get(), &identityLayers, this, &identityContext, &freshInput);
                if (ret != eRenderRoIRetCodeOk) {
                    return ret;
                }
                if (freshInput) {
                    cacheStateRecorder.setPassedFreshPixels();
                    const NodePtr thisNode = getNode();
                    thisNode->noteInputExecution(inputNbIdentity);
                    // What a consumer takes from this node then flows from the input that ran.
                    const FrameRenderContext* frameContext = AppTLS::currentFrameContext();
                    if (frameContext) {
                        frameContext->noteFreshOutput(thisNode.get(), args.time, args.view);
                    }
                }
                outputLayers->insert(identityLayers.begin(), identityLayers.end());
            } else {
                assert(outputLayers->empty());
            }

            return eRenderRoIRetCodeOk;
        } // if (identity)

        {
            const RectI forwardedRoI = args.roi.intersect(pixelRod);
            std::map<ImageLayerDesc, ImagePtr> forwarded;
            RenderRoIRetCode forwardCode = eRenderRoIRetCodeOk;
            if (!forwardedRoI.isNull() && forwardsOutput(args, requestedComponents, forwardedRoI, &forwarded, &forwardCode)) {
                if (forwardCode == eRenderRoIRetCodeOk) {
                    outputLayers->insert(forwarded.begin(), forwarded.end());
                }

                return forwardCode;
            }
        }

        ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
        ////////////////////////////// End identity check ///////////////////////////////////////////////////////////////

        // At this point, if only the pass through layers are view variant and the rendered view is different than 0,
        // just call renderRoI again for the components left to render on the view 0.
        if ((args.view != 0) && (viewInvariance == eViewInvarianceOnlyPassThroughLayersVariant)) {
            std::unique_ptr<RenderRoIArgs> argCpy( new RenderRoIArgs(args) );
            argCpy->view = ViewIdx(0);
            argCpy->preComputedRoD.clear();

            return renderRoI(*argCpy, outputLayers);
        }
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Transform concatenations ///////////////////////////////////////////////////////////////
    ///Try to concatenate transform effects
    bool useTransforms;

    if (requestPassData) {
        tls->currentRenderArgs.transformRedirections = requestPassData->globalData.transforms;
        useTransforms = tls->currentRenderArgs.transformRedirections && !tls->currentRenderArgs.transformRedirections->empty();
    } else {
        SettingsPtr settings = appPTR->getCurrentSettings();
        useTransforms = settings && settings->isTransformConcatenationEnabled();
        if (useTransforms) {
            tls->currentRenderArgs.transformRedirections = std::make_shared<InputMatrixMap>();
            tryConcatenateTransforms( args.time, frameArgs->draftMode, args.view, args.scale, tls->currentRenderArgs.transformRedirections.get() );
        }
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    /////////////////////////////////End transform concatenations//////////////////////////////////////////////////////////


    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Compute RoI depending on render scale ///////////////////////////////////////////////////

    RectI downscaledImageBoundsNc = rod.toPixelEnclosing(args.mipmapLevel, par);
    RectI upscaledImageBoundsNc = rod.toPixelEnclosing(0, par);
    RectI roi;

    if (renderFullScaleThenDownscale) {
        //We cache 'image', hence the RoI should be expressed in its coordinates
        //renderRoIInternal should check the bitmap of 'image' and not downscaledImage!
        roi = args.roi.toNewMipmapLevel(args.mipmapLevel, 0, par, rod);

        if (frameArgs->tilesSupported) {
            roi.clip(upscaledImageBoundsNc);
            if (roi.isNull()) {
                return eRenderRoIRetCodeOk;
            }
            assert(upscaledImageBoundsNc.contains(roi));
        }
    } else {
        roi = args.roi;

        if (frameArgs->tilesSupported) {
            roi.clip(downscaledImageBoundsNc);
            if (roi.isNull()) {
                return eRenderRoIRetCodeOk;
            }
            assert(downscaledImageBoundsNc.contains(roi));
        }
    }

    /*
     * Keep in memory what the user has requested, and change the roi to the full bounds if the effect doesn't support tiles
     */
    const RectI originalRoI = roi;
    // Store the mipmapLevel for originalRoI here because renderFullScaleThenDownscale may change later and we'll lose
    // the ability to recover this information when we potentially need it for a downscale operation later.
    const unsigned int originalRoIMipmapLevel = renderFullScaleThenDownscale ? 0 : args.mipmapLevel;

    if (frameArgs->tilesSupported) {
#ifndef NATRON_ALWAYS_ALLOCATE_FULL_IMAGE_BOUNDS
        ///just allocate the roi
        const RectI upscaledRoI = renderFullScaleThenDownscale ? roi : roi.toNewMipmapLevel(args.mipmapLevel, 0, par, rod);
        upscaledImageBoundsNc.clipIfOverlaps(upscaledRoI);
        downscaledImageBoundsNc.clipIfOverlaps(args.roi);
#endif
    } else {
        roi = renderFullScaleThenDownscale ? upscaledImageBoundsNc : downscaledImageBoundsNc;
    }

    const RectI & downscaledImageBounds = downscaledImageBoundsNc;
    const RectI & upscaledImageBounds = upscaledImageBoundsNc;
    const RectD canonicalRoI = roi.toCanonical(renderFullScaleThenDownscale ? 0 : args.mipmapLevel, par, rod);

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// End Compute RoI /////////////////////////////////////////////////////////////////////////
    const PluginOpenGLRenderSupport openGLSupport = frameArgs->currentOpenglSupport;
    StorageModeEnum storage = eStorageModeRAM;
    bool useOpenGL = false;
    OSGLContextAttacherPtr glContextLocker;

    bool wantsOpenGLRender = false;
    if (abortInfo && ((openGLSupport == ePluginOpenGLRenderSupportNeeded) || ((openGLSupport == ePluginOpenGLRenderSupportYes) && args.allowGPURendering))) {
        wantsOpenGLRender = true;
        // If the plug-in knows how to render on CPU, check if we actually should not render on CPU instead.
        if (openGLSupport == ePluginOpenGLRenderSupportYes) {
            // User want to force caching of this node but we cannot cache OpenGL renders, so fallback on CPU.
            // If a node has multiple outputs, do not render it on OpenGL since we do not use the cache. We could end-up with this render being executed multiple times.
            // Also, if the render time is different from the caller render time, don't render using OpenGL otherwise we could computed this render multiple times.
            if (getNode()->isForceCachingEnabled() || (frameArgs->visitsCount > 1) || (args.time != args.callerRenderTime)) {
                wantsOpenGLRender = false;
            }
        }
    }

    // A render takes its thread's context on first use, so only the renders that will use one may ask for it. Without
    // info to identify the render, the context cannot be managed properly, so such a render never uses OpenGL.
    if (abortInfo && (wantsOpenGLRender || (args.returnStorage == eStorageModeGLTex))) {
        glContext = getRenderGLContext();
    }

    // The limit is only known once a context exists.
    if (glContext && wantsOpenGLRender && (openGLSupport == ePluginOpenGLRenderSupportYes)) {
        int maxTextureSize = appPTR->getGPUContextPool()->getCurrentOpenGLRendererMaxTextureSize();
        if ((roi.width() >= maxTextureSize) || (roi.height() >= maxTextureSize)) {
            // Fallback on CPU rendering since the image is larger than the maximum allowed OpenGL texture size
            wantsOpenGLRender = false;
        }
    }

    if (glContext && wantsOpenGLRender) {
        // Enable GPU render if the plug-in cannot render another way or if all conditions are met

        if (openGLSupport == ePluginOpenGLRenderSupportNeeded && !getNode()->getPlugin()->isOpenGLEnabled()) {
            QString message = tr("OpenGL render is required for  %1 but was disabled in the Preferences for this plug-in, please enable it and restart %2").arg(QString::fromUtf8(getNode()->getLabel_mt_safe().c_str())).arg(QString::fromUtf8(NATRON_APPLICATION_NAME));
            setPersistentMessage(eMessageTypeError, message.toStdString());
            return eRenderRoIRetCodeFailed;
        }

        /*
           We only render using OpenGL if this effect is the preferred input of the calling node (to avoid recursions in the graph
           since we do not use the cache for textures)
         */
        // Make the OpenGL context current to this thread
        glContextLocker = std::make_shared<OSGLContextAttacher>(glContext, abortInfo
#ifdef DEBUG
                                                                  , frameArgs->time
#endif
                                                                  );
        useOpenGL = true;

        // OpenGL renders always support render scale...
        if (renderFullScaleThenDownscale) {
            renderFullScaleThenDownscale = false;
            renderMappedMipmapLevel = args.mipmapLevel;
            renderMappedScale = RenderScale::fromMipmapLevel(renderMappedMipmapLevel);
            if (frameArgs->tilesSupported) {
                roi = args.roi.intersect(downscaledImageBoundsNc);
                if (roi.isNull()) {
                    return eRenderRoIRetCodeOk;
                }
            } else {
                roi = downscaledImageBoundsNc;
            }
        }
    } else if (appPTR->isOpenGLLoaded() && !appPTR->getGPUContextPool()->isRenderingEnabled() && openGLSupport == ePluginOpenGLRenderSupportNeeded) {
        QString message = tr("OpenGL render is required for a plugin but it's currently disabled, please consider setting the GPU compute preference to Auto or setting NATRON_GPU to auto or force in the environment of %1").arg(QString::fromUtf8(NATRON_APPLICATION_NAME));
        setPersistentMessage(eMessageTypeError, message.toStdString());
        return eRenderRoIRetCodeFailed;
    } else if (wantsOpenGLRender && (openGLSupport == ePluginOpenGLRenderSupportNeeded)) {
        // The thread is beyond the OpenGL context limit or its context could not be created, and the plug-in has no
        // CPU path to fall back on.
        QString message = tr("OpenGL render is required for %1 but no OpenGL context is available").arg(QString::fromUtf8(getNode()->getLabel_mt_safe().c_str()));
        setPersistentMessage(eMessageTypeError, message.toStdString());
        return eRenderRoIRetCodeFailed;
    }

    {
        std::string channelMessage;
        if (!getNode()->checkSelectedChannelsPresent(args.time, args.view, &channelMessage)) {
            getNode()->setChannelSelectorMessageFromRender(channelMessage, abortInfo);
            return eRenderRoIRetCodeFailed;
        }
    }

    const bool draftModeSupported = getNode()->isDraftModeUsed();
    const bool isFrameVaryingOrAnimated = frameArgs->frameVaryingComputed ? frameArgs->isFrameVaryingOrAnimated : isFrameVaryingOrAnimated_Recursive();
    const CacheRetentionSignalsPtr retention = getNode()->getRetentionSignals();
    const std::uint64_t renderSequence = abortInfo ? abortInfo->getRenderSequence() : 0;
    retention->noteStaticOutput(!isFrameVaryingOrAnimated);
    // Do not use the cache for OpenGL rendering
    bool createInCache = !useOpenGL && admitsOutputToCache(frameArgs->context, *frameArgs, isFrameVaryingOrAnimated, args.time, args.view, args.caller);
    ///Do we want to render the graph upstream at scale 1 or at the requested render scale ? (user setting)
    const bool renderScaleOneUpstreamIfRenderScaleSupportDisabled = pullsInputsAtScaleOne();

    std::unique_ptr<ImageKey> key(new ImageKey(outputCacheKey(nodeHash, isFrameVaryingOrAnimated, args.time, args.view, draftModeSupported && frameArgs->draftMode, renderMappedMipmapLevel)));
    std::unique_ptr<ImageKey> nonDraftKey(new ImageKey(outputCacheKey(nodeHash, isFrameVaryingOrAnimated, args.time, args.view, false, renderMappedMipmapLevel)));

    // Overlay images only exist as a side effect of the render action, so a cached image can't
    // answer this render. byPassCache would reach the action too but deletes the entry, and an
    // overlay must leave the cache as it found it: render next to the entry instead. With no entry
    // the render fills the cache as usual, which spares the viewer's render the same work.
    bool renderBesideCachedImage = false;
    if (frameArgs->overlayImagePass) {
        const auto hasEntry = [](const ImageKey& candidate) {
            std::list<ImagePtr> entries;

            return appPTR->getImage(candidate, &entries);
        };
        for (const ImageLayerDesc& requested : requestedComponents) {
            const ImageLayerDesc* cachedLayer = ImageKey::cachedLayerForRequest(requested, outputComponents);
            if (cachedLayer && (key->forEachServingKey(mipmapLevel, 0, *cachedLayer, args.bitdepth, hasEntry) || nonDraftKey->forEachServingKey(mipmapLevel, 0, *cachedLayer, args.bitdepth, hasEntry))) {
                renderBesideCachedImage = true;
                break;
            }
        }
        if (renderBesideCachedImage) {
            createInCache = false;
        }
    }

    bool isDuringPaintStroke = isDuringPaintStrokeCreationThreadLocal();
    // A frame hash the node has already left would key the new image to a state the graph is
    // no longer in. A paint stroke keeps its image cached while its own knobs move: each stroke
    // render paints over the last one.
    if (createInCache && !isDuringPaintStroke && !clean.allowsStoreUnder(nodeHash)) {
        createInCache = false;
    }

    /*
     * Get the bitdepth and output components that the plug-in expects to render. The cached image does not necesserarily has the bitdepth
     * that the plug-in expects.
     */
    ImageBitDepthEnum outputDepth = renderMetadata->getBitDepth(-1);
    ImageLayerDesc outputClipPrefComps, outputClipPrefCompsPaired;
    getOutputClipLayersFromMetadata(*renderMetadata, &outputClipPrefComps, &outputClipPrefCompsPaired);
    ImageLayersToRenderPtr layersToRender = std::make_shared<ImageLayersToRender>();
    layersToRender->useOpenGL = useOpenGL;
    layersToRender->processChannelsPerPlane = processChannelsPerPlane;
    FramesNeededMapPtr framesNeeded = std::make_shared<FramesNeededMap>();
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Look-up the cache ///////////////////////////////////////////////////////////////

    {
        // If one layer is missing from cache, we will have to render it all. For all other layers, either they have nothing
        // left to render, otherwise we render them for all the roi again.
        bool missingLayer = false;

        for (std::list<ImageLayerDesc>::iterator it = requestedComponents.begin(); it != requestedComponents.end(); ++it) {
            EffectInstance::LayerToRender layer;

            /*
             * If the layer is the color layer, we might have to convert between components, hence we always
             * try to find in the cache the "preferred" components of this node for the color layer.
             * For all other layers, just consider this set of components, we do not allow conversion.
             */
            const ImageLayerDesc* components = ImageKey::cachedLayerForRequest(*it, outputComponents);
            assert(components);
            if (!components) {
                continue;
            }
            // A writer's render to disk must call the render action, which writes the file; a pull
            // through a writer, and every node upstream, may still use the cache.
            bool doCacheLookup = !renderBesideCachedImage && (!isWriter() || !isRenderingOwnSequence());
            if (doCacheLookup) {
                int nLookups = draftModeSupported && frameArgs->draftMode ? 2 : 1;

                // If the node doesn't support render scale, first lookup the cache with requested level, if not cached then lookup
                // with full scale
                unsigned int lookupMipmapLevel = (renderMappedMipmapLevel != mipmapLevel && !isDuringPaintStroke)? mipmapLevel : renderMappedMipmapLevel;
                for (int n = 0; n < nLookups; ++n) {
                    getImageFromCacheAndConvertIfNeeded(createInCache, storage, args.returnStorage, n == 0 ? *nonDraftKey : *key, lookupMipmapLevel,
                                                        &downscaledImageBounds,
                                                        &rod, args.roi,
                                                        args.bitdepth, *components,
                                                        args.inputImagesList,
                                                        frameArgs->stats,
                                                        glContextLocker,
                                                        &layer.fullscaleImage);
                    if (layer.fullscaleImage) {
                        if (byPassCache) {
                            if (layer.fullscaleImage) {
                                removeLayerFromCache(*key, *components);
                                layer.fullscaleImage.reset();
                            }
                        } else if (renderMappedMipmapLevel != mipmapLevel) {
                            // Only keep the cached image if it covers the roi
                            std::list<RectI> restToRender;
                            layer.fullscaleImage->getRestToRender(args.roi, restToRender);
                            if ( !restToRender.empty() ) {
                                layer.fullscaleImage.reset();
                            } else {
                                renderFullScaleThenDownscale = false;
                                renderMappedMipmapLevel = mipmapLevel;
                                roi = args.roi;
                            }
                        }
                        break;
                    }
                }
                if (!layer.fullscaleImage && renderMappedMipmapLevel != lookupMipmapLevel) {
                    // Not found at requested mipmap level, look at full scale
                    for (int n = 0; n < nLookups; ++n) {
                        getImageFromCacheAndConvertIfNeeded(createInCache, storage, args.returnStorage, n == 0 ? *nonDraftKey : *key, renderMappedMipmapLevel,
                                                            &upscaledImageBounds,
                                                            &rod, roi,
                                                            args.bitdepth, *components,
                                                            args.inputImagesList,
                                                            frameArgs->stats,
                                                            glContextLocker,
                                                            &layer.fullscaleImage);
                        if (layer.fullscaleImage) {
                            if (byPassCache) {
                                if (layer.fullscaleImage) {
                                    removeLayerFromCache(*key, *components);
                                    layer.fullscaleImage.reset();
                                }
                            }
                            break;
                        }
                    }
                }
            }

            if (layer.fullscaleImage) {
                if (missingLayer) {
                    std::list<RectI> restToRender;
                    layer.fullscaleImage->getRestToRender(roi, restToRender);
                    if ( !restToRender.empty() ) {
                        appPTR->removeFromNodeCache(layer.fullscaleImage);
                        layer.fullscaleImage.reset();
                    } else {
                        outputLayers->insert(std::make_pair(*it, layer.fullscaleImage));
                        continue;
                    }
                }
            } else {
                if (!missingLayer) {
                    missingLayer = true;
                    // Ensure that previous layers are either already rendered or otherwise render them  again
                    std::map<ImageLayerDesc, EffectInstance::LayerToRender> newLayers;
                    for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it2 = layersToRender->layers.begin();
                         it2 != layersToRender->layers.end(); ++it2) {
                        if (it2->second.fullscaleImage) {
                            std::list<RectI> restToRender;
                            it2->second.fullscaleImage->getRestToRender(roi, restToRender);
                            if ( !restToRender.empty() ) {
                                appPTR->removeFromNodeCache(it2->second.fullscaleImage);
                                it2->second.fullscaleImage.reset();
                                it2->second.downscaleImage.reset();
                                newLayers.insert(*it2);
                            } else {
                                outputLayers->insert(std::make_pair(it2->first, it2->second.fullscaleImage));
                            }
                        } else {
                            newLayers.insert(*it2);
                        }
                    }
                    layersToRender->layers = newLayers;
                }
            }

            layer.downscaleImage = layer.fullscaleImage;
            layer.isAllocatedOnTheFly = false;
            layersToRender->layers.insert(std::make_pair(*it, layer));
        }
    }

    assert(!layersToRender->layers.empty());

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    /////////////////////////////////End cache lookup//////////////////////////////////////////////////////////

    /// Release the context from this thread as it may have been used  when calling getImageFromCacheAndConvertIfNeeded
    /// This will enable all threads to be concurrent again to render input images
    if (glContextLocker) {
        glContextLocker->dettach();
    }

    if ( framesNeeded->empty() ) {
        if (requestPassData) {
            *framesNeeded = requestPassData->globalData.frameViewsNeeded;
        } else {
            *framesNeeded = getFramesNeeded_public(nodeHash, args.time, args.view, renderMappedMipmapLevel);
        }
    }

    bool partlyCachedBeforeWidening = false;
    const auto leftToRenderArea = [](const std::list<RectI>& rects) {
        U64 area = 0;
        for (std::list<RectI>::const_iterator it = rects.begin(); it != rects.end(); ++it) {
            area += static_cast<U64>(it->area());
        }

        return area;
    };

    ///In the event where we had the image from the cache, but it wasn't completely rendered over the RoI but the cache was almost full,
    ///we don't hold a pointer to it, allowing the cache to free it.
    ///Hence after rendering all the input images, we redo a cache look-up to check whether the image is still here
    ImagePtr isLayerCached;

    if (!layersToRender->layers.empty()) {
        isLayerCached = layersToRender->layers.begin()->second.fullscaleImage;
    }

    if (!isLayerCached && args.roi.isNull()) {
        /// Empty RoI and nothing in the cache with matching args, return empty layers.
        return eRenderRoIRetCodeFailed;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Determine rectangles left to render /////////////////////////////////////////////////////

    std::list<RectI> rectsLeftToRender;
    bool fillGrownBoundsWithZeroes = false;

    //While painting, clear only the needed portion of the bitmap
    RectI lastStrokePixelRoD;
    if ( isDuringPaintStroke && args.inputImagesList.empty() ) {
        RectD lastStrokeRoD;
        NodePtr node = getNode();
        if ( !node->isLastPaintStrokeBitmapCleared() ) {
            lastStrokeRoD = getApp()->getLastPaintStrokeBbox();
            node->clearLastPaintStrokeRoD();
            // qDebug() << getScriptName_mt_safe().c_str() << "last stroke RoD: " << lastStrokeRoD.x1 << lastStrokeRoD.y1 << lastStrokeRoD.x2 << lastStrokeRoD.y2;
            lastStrokePixelRoD = lastStrokeRoD.toPixelEnclosing(mipmapLevel, par);
        }
    }

    if (!isLayerCached) {
        if (frameArgs->tilesSupported) {
            rectsLeftToRender.push_back(roi);
        } else {
            rectsLeftToRender.push_back(renderFullScaleThenDownscale ? upscaledImageBounds : downscaledImageBounds);
        }
    } else {
        fillGrownBoundsWithZeroes = isDuringPaintStroke && !lastStrokePixelRoD.isNull();

        /*
         * Another thread might have allocated the same image in the cache but with another RoI, make sure
         * it is big enough for us, or resize it to our needs.
         * Growing in place would swap the buffer of an image other renders hold and read; a grown copy takes
         * its place in the cache instead. That also takes no write lock on it, which a caller of getImage()
         * holding it for read would deadlock on.
         * A RAM image is rendered into a private image and grown only when that is published, so it is not copied
         * here, unless a paint stroke needs the grown part zeroed and marked before it renders.
         */
        const RectI& cachedBoundsNeeded = renderFullScaleThenDownscale ? upscaledImageBounds : downscaledImageBounds;
        for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it2 = layersToRender->layers.begin();
             it2 != layersToRender->layers.end(); ++it2) {
            // A partial hit on an OpenGL render is dropped below, and textures cannot be grown.
            if (layersToRender->useOpenGL || !it2->second.fullscaleImage || (it2->second.fullscaleImage->getStorageMode() == eStorageModeGLTex) || it2->second.fullscaleImage->getBounds().contains(cachedBoundsNeeded)) {
                continue;
            }
            // The cached image's RoD may differ from this one even though the hash is the same (seen with Roto).
            RectD cachedRod = it2->second.fullscaleImage->getRoD();
            if (cachedRod != rod) {
                cachedRod.merge(rod);
                it2->second.fullscaleImage->setRoD(cachedRod);
            }
            if (!fillGrownBoundsWithZeroes && (it2->second.fullscaleImage->getStorageMode() == eStorageModeRAM)) {
                continue;
            }
            const ImagePtr cachedImage = it2->second.fullscaleImage;
            if (Image::ensureBoundsByCopy(&it2->second.fullscaleImage, cachedBoundsNeeded, fillGrownBoundsWithZeroes, fillGrownBoundsWithZeroes) && (it2->second.downscaleImage == cachedImage)) {
                it2->second.downscaleImage = it2->second.fullscaleImage;
            }
        }
        isLayerCached = layersToRender->layers.begin()->second.fullscaleImage;

        if (fillGrownBoundsWithZeroes) {
            //Clear the bitmap of the cached image in the portion of the last stroke to only recompute what's needed
            for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it2 = layersToRender->layers.begin();
                 it2 != layersToRender->layers.end(); ++it2) {
                it2->second.fullscaleImage->clearBitmap(lastStrokePixelRoD);

                /*
                 * This is useful to optimize the bitmap checking
                 * when we are sure multiple threads are not using the image and we have a very small RoI to render.
                 * For now it's only used for the rotopaint while painting.
                 */
                it2->second.fullscaleImage->setBitmapDirtyZone(lastStrokePixelRoD);
            }
        }

        // Every layer is rendered over the same rectangles, so they must cover what any layer lacks.
        {
            std::list<RectI> allRests;
            for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::const_iterator it2 = layersToRender->layers.begin();
                 it2 != layersToRender->layers.end(); ++it2) {
                std::list<RectI> layerRest;
                it2->second.fullscaleImage->getRestToRender(roi, layerRest);
                allRests.splice(allRests.end(), layerRest);
            }
            // The union splits rectangles into bands, which would only add render calls for a single layer.
            rectsLeftToRender = (layersToRender->layers.size() > 1) ? RectI::disjointUnion(allRests) : allRests;
        }

        if ( isDuringPaintStroke && !rectsLeftToRender.empty() && !lastStrokePixelRoD.isNull() ) {
            rectsLeftToRender.clear();
            const RectI intersection = downscaledImageBounds.intersect(lastStrokePixelRoD);
            if ( !intersection.isNull() ) {
                rectsLeftToRender.push_back(intersection);
            }
        }

        // If doing opengl renders, we don't allow retrieving partial images from the cache
        if (!rectsLeftToRender.empty() && (layersToRender->useOpenGL)) {
            ///The node cache is almost full and we need to render  something in the image, if we hold a pointer to this image here
            ///we might recursively end-up in this same situation at each level of the render tree, ending with all images of each level
            ///being held in memory.
            ///Our strategy here is to clear the pointer, hence allowing the cache to remove the image, and ask the inputs to render the full RoI
            ///instead of the rest to render. This way, even if the image is cleared from the cache we already have rendered the full RoI anyway.
            rectsLeftToRender.clear();
            rectsLeftToRender.push_back(roi);
            for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it2 = layersToRender->layers.begin(); it2 != layersToRender->layers.end(); ++it2) {
                //Keep track of the original cached image for the re-lookup afterward, if the pointer doesn't match the first look-up, don't consider
                //the image because the region to render might have changed and we might have to re-trigger a render on inputs again.

                ///Make sure to never dereference originalCachedImage! We only compare it (that's why it s a void*)
                it2->second.originalCachedImage = it2->second.fullscaleImage.get();
                it2->second.fullscaleImage.reset();
                it2->second.downscaleImage.reset();
            }
            isLayerCached.reset();
        }

        ///If the effect doesn't support tiles and it has something left to render, just render the bounds again
        ///Note that it should NEVER happen because if it doesn't support tiles in the first place, it would
        ///have rendered the rod already.
        if (!frameArgs->tilesSupported && !rectsLeftToRender.empty() && isLayerCached) {
            /// if the effect doesn't support tiles, just render the whole rod again even though
            // The widening below makes every partial hit cover the whole RoI, so the state has to be read before it.
            partlyCachedBeforeWidening = leftToRenderArea(rectsLeftToRender) < static_cast<U64>(roi.area());
            rectsLeftToRender.clear();
            rectsLeftToRender.push_back(renderFullScaleThenDownscale ? upscaledImageBounds : downscaledImageBounds);
        }
    } // isLayerCached

    /*
     * If the effect has multiple inputs (such as masks) try to call isIdentity if the RoDs do not intersect the RoI
     */
    bool tryIdentityOptim = false;
    RectI inputsRoDIntersectionPixel;
    if (frameArgs->tilesSupported && !rectsLeftToRender.empty() && isDuringPaintStroke) {
        RectD inputsIntersection;
        bool inputsIntersectionSet = false;
        bool hasDifferentRods = false;
        int maxInput = getNInputs();
        bool hasMask = false;
        RotoDrawableItemPtr attachedStroke = getNode()->getAttachedRotoItem();
        for (int i = 0; i < maxInput; ++i) {
            bool isMask = isInputMask(i) || isInputRotoBrush(i);
            RectD inputRod;
            if (attachedStroke && isMask) {
                getNode()->getPaintStrokeRoD(args.time, &inputRod);
                hasMask = true;
            } else {
                EffectInstancePtr input = getInput(i);
                if (!input) {
                    continue;
                }
                ParallelRenderArgsPtr inputFrameArgs = input->getFrameArgs();
                U64 inputHash = (inputFrameArgs) ? inputFrameArgs->nodeHash : input->getHash();
                StatusEnum stat = input->getRegionOfDefinition_public(inputHash, args.time, args.scale, args.view, &inputRod, nullptr);
                if ( (stat != eStatusOK) && !inputRod.isNull() ) {
                    break;
                }
                if (isMask) {
                    hasMask = true;
                }
            }
            if (!inputsIntersectionSet) {
                inputsIntersection = inputRod;
                inputsIntersectionSet = true;
            } else {
                if (!hasDifferentRods) {
                    if (inputRod != inputsIntersection) {
                        hasDifferentRods = true;
                    }
                }
                inputsIntersection.clipIfOverlaps(inputRod);
            }
        }

        /*
           If the effect has 1 or more inputs and:
           - An input is a mask OR
           - Several inputs have different region of definition
           Try to split the rectangles to render in smaller rectangles, we have great chances that these smaller rectangles
           are identity over one of the input effect, thus avoiding pixels to render.
         */
        if ( inputsIntersectionSet && (hasMask || hasDifferentRods) ) {
            inputsRoDIntersectionPixel = inputsIntersection.toPixelEnclosing(mipmapLevel, par);
            tryIdentityOptim = true;
        }
    }

    RenderSafetyEnum safety = frameArgs->currentThreadSafety;
    if (safety == eRenderSafetyFullySafeFrame) {
        int nbThreads = appPTR->getCurrentSettings()->getNumberOfThreads();
        const int budget = AppTLS::currentThreadBudget();
        // If the plug-in is eRenderSafetyFullySafeFrame that means it wants the host to perform SMP aka slice up the RoI into chunks
        // but if the effect doesn't support tiles it won't work.
        // Also check that the number of threads indicating by the settings are appropriate for this render mode.
        if (!frameArgs->tilesSupported || (nbThreads == -1) || (nbThreads == 1) || ((nbThreads == 0) && (appPTR->getHardwareIdealThreadCount() == 1)) || ((budget > 0) ? (budget <= 1) : (QThreadPool::globalInstance()->activeThreadCount() >= QThreadPool::globalInstance()->maxThreadCount()))) {
            safety = eRenderSafetyFullySafe;
        }
    }


    if (tryIdentityOptim) {
        optimizeRectsToRender(this, inputsRoDIntersectionPixel, rectsLeftToRender, args.time, args.view, renderMappedScale, &layersToRender->rectsToRender);
    } else {
        // If plug-in wants host frame threading and there is only 1 rect to render, split it
        /*if (safety == eRenderSafetyFullySafeFrame && rectsLeftToRender.size() == 1 && frameArgs->tilesSupported) {
            QThreadPool* tp = QThreadPool::globalInstance();
            int nThreads = (tp->maxThreadCount() - tp->activeThreadCount());

            std::vector<RectI> splits;
            if (nThreads > 1) {
                splits = rectsLeftToRender.front().splitIntoSmallerRects(nThreads);
            } else {
                splits.push_back(rectsLeftToRender.front());
            }
            for (std::vector<RectI>::iterator it = splits.begin(); it != splits.end(); ++it) {
                RectToRender r;
                r.rect = *it;
                r.isIdentity = false;
                layersToRender->rectsToRender.push_back(r);
            }
        }*/
        for (std::list<RectI>::iterator it = rectsLeftToRender.begin(); it != rectsLeftToRender.end(); ++it) {
            RectToRender r;
            r.rect = *it;
            r.isIdentity = false;
            layersToRender->rectsToRender.push_back(r);
        }
    }

    bool hasSomethingToRender = !layersToRender->rectsToRender.empty();
    bool allIdentity = hasSomethingToRender;
    for (std::list<RectToRender>::const_iterator it = layersToRender->rectsToRender.begin(); it != layersToRender->rectsToRender.end(); ++it) {
        allIdentity = allIdentity && it->isIdentity;
    }

    const bool cacheCanServe = !byPassCache && !allIdentity;
    // A miss allocates an image with an empty bitmap, so the image alone does not tell a partial hit from a miss.
    const bool partial = cacheCanServe && hasSomethingToRender && (partlyCachedBeforeWidening || leftToRenderArea(rectsLeftToRender) < static_cast<U64>(roi.area()));
    // A hit and a partial come before admission: a node that no longer admits can still be served an entry stored earlier.
    if (!cacheCanServe) {
        cacheStateRecorder.set(eRenderCacheStateBypass);
    } else if (!hasSomethingToRender) {
        cacheStateRecorder.set(eRenderCacheStateHit);
    } else if (partial) {
        cacheStateRecorder.set(eRenderCacheStatePartial);
    } else {
        cacheStateRecorder.set(createInCache ? eRenderCacheStateMiss : eRenderCacheStateBypass);
    }
    if (cacheCanServe && (!hasSomethingToRender || partial)) {
        noteImagesServed(*layersToRender, retention, renderSequence);
    }
    if (const FrameRenderContext* frameContext = AppTLS::currentFrameContext()) {
        for (const RectToRender& rect : layersToRender->rectsToRender) {
            if (!rect.isIdentity) {
                frameContext->noteNodeRendered(getNode().get());
                break;
            }
        }
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// End Determine rectangles left to render /////////////////////////////////////////////////


    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Pre-render input images ////////////////////////////////////////////////////////////////

    const bool probesContinuation = std::any_of(layersToRender->rectsToRender.begin(), layersToRender->rectsToRender.end(), [](const RectToRender& rect) { return !rect.isIdentity; })
        && probesRenderContinuationInline(args.time, args.view);
    // The probe runs after the pre-render, as a task's probe runs after its dependencies, and reads what the pre-render
    // pulled: an input rendered twice could differ, and the task graph renders it once.
    RenderContinuationHoldScope heldContinuationResults(probesContinuation ? this : 0);

    /// Pre-render input images before allocating the image if we need to render
    for (std::list<RectToRender>::iterator it = layersToRender->rectsToRender.begin(); it != layersToRender->rectsToRender.end(); ++it) {
        if (it->isIdentity) {
            continue;
        }
        RenderRoIRetCode inputCode;
        {
            const RectD canonicalRoI = it->rect.toCanonical(renderFullScaleThenDownscale ? 0 : args.mipmapLevel, par, rod);

            inputCode = renderInputImagesForRoI(requestPassData,
                                                useTransforms,
                                                storage,
                                                args.time,
                                                args.view,
                                                rod,
                                                canonicalRoI,
                                                tls->currentRenderArgs.transformRedirections,
                                                args.mipmapLevel,
                                                renderMappedScale,
                                                renderScaleOneUpstreamIfRenderScaleSupportDisabled,
                                                byPassCache,
                                                !it->rect.contains(roi),
                                                *framesNeeded,
                                                *neededComps,
                                                &it->imgs,
                                                &it->inputRois);
        }

        //Render was aborted
        if (inputCode != eRenderRoIRetCodeOk) {
            return inputCode;
        }
    }

    // Until the render ends, so that it uses what the probe read.
    std::optional<RenderContinuationHandledScope> continuationHandled;
    if (probesContinuation) {
        std::shared_ptr<const void> continuationState;
        const RenderRoIRetCode continuationCode = runRenderContinuationInline(args.time, args.view, args.mipmapLevel, args.roi, &continuationState);
        if (continuationCode != eRenderRoIRetCodeOk) {
            return continuationCode;
        }
        if (continuationState) {
            const ParallelRenderArgsPtr continuationFrameArgs = getFrameArgs();
            continuationHandled.emplace(getNode().get(), args.time, args.view, continuationFrameArgs ? continuationFrameArgs->contextKey : 0, RenderContinuationHandledScope::currentDepth(), std::move(continuationState));
        }
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// End Pre-render input images ////////////////////////////////////////////////////////////

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Allocate layers in the cache ////////////////////////////////////////////////////////////

    /// For all layers, if needed allocate the associated image
    if (hasSomethingToRender) {

        if (glContextLocker) {
            glContextLocker->attach();
        }
        for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = layersToRender->layers.begin();
             it != layersToRender->layers.end(); ++it) {
            const ImageLayerDesc* components = 0;

            if (!it->first.isColorLayer()) {
                // This layer is not color, there can only be a single set of components
                components = &(it->first);
            } else {
                // Find color layer from clip preferences
                for (std::list<ImageLayerDesc>::const_iterator it = outputComponents.begin(); it != outputComponents.end(); ++it) {
                    if (it->isColorLayer()) {
                        components = &(*it);
                        break;
                    }
                }
            }
            assert(components);
            if (!components) {
                continue;
            }

            if (!it->second.fullscaleImage) {
                ///The image is not cached
                allocateImageLayer(*key,
                                   rod,
                                   downscaledImageBounds,
                                   upscaledImageBounds,
                                   isProjectFormat,
                                   *components,
                                   args.bitdepth,
                                   fieldingOrder,
                                   par,
                                   args.mipmapLevel,
                                   renderFullScaleThenDownscale,
                                   storage,
                                   createInCache,
                                   &it->second.fullscaleImage,
                                   &it->second.downscaleImage,
                                   true);
                it->second.publishOnSuccess = createInCache;
            } else {
                /*
                 * There might be a situation  where the RoD of the cached image
                 * is not the same as this RoD even though the hash is the same.
                 * This seems to happen with the Roto node. This hack just updates the
                 * image's RoD.
                 */
                RectD oldRod = it->second.fullscaleImage->getRoD();
                if (oldRod != rod) {
                    oldRod.merge(rod);
                    it->second.fullscaleImage->setRoD(oldRod);
                }

                if ( renderFullScaleThenDownscale && (it->second.fullscaleImage->getMipmapLevel() == 0) ) {
                    const RectI bounds = rod.toPixelEnclosing(args.mipmapLevel, par);
                    it->second.downscaleImage = std::make_shared<Image>(*components,
                                                                        rod,
                                                                        downscaledImageBounds,
                                                                        args.mipmapLevel,
                                                                        it->second.fullscaleImage->getPixelAspectRatio(),
                                                                        outputDepth,
                                                                        fieldingOrder,
                                                                        true);

                    it->second.fullscaleImage->downscaleMipmap( rod, it->second.fullscaleImage->getBounds(), 0, args.mipmapLevel, true, it->second.downscaleImage.get() );
                }

                if (it->second.fullscaleImage->getStorageMode() == eStorageModeRAM) {
                    RectI renderedBounds;
                    for (std::list<RectToRender>::const_iterator itRect = layersToRender->rectsToRender.begin(); itRect != layersToRender->rectsToRender.end(); ++itRect) {
                        if (!itRect->rect.isNull()) {
                            renderedBounds.merge(itRect->rect);
                        }
                    }
                    it->second.cacheEntry = it->second.fullscaleImage;
                    it->second.fullscaleImage = makeImageLike(it->second.cacheEntry, renderedBounds);
                    // A paint stroke is drawn over the strokes already in the image.
                    if (isDuringPaintStroke && !renderedBounds.isNull()) {
                        it->second.fullscaleImage->pasteFrom(*it->second.cacheEntry, renderedBounds, false);
                    }
                    if (!renderFullScaleThenDownscale) {
                        it->second.downscaleImage = it->second.fullscaleImage;
                    }
                }
            }

            ///The image and downscaled image are pointing to the same image in 2 cases:
            ///1) Proxy mode is turned off
            ///2) Proxy mode is turned on but plug-in supports render scale
            ///Subsequently the image and downscaled image are different only if the plug-in
            ///does not support the render scale and the proxy mode is turned on.
            assert( (it->second.fullscaleImage == it->second.downscaleImage && !renderFullScaleThenDownscale) ||
                    ( ( it->second.fullscaleImage != it->second.downscaleImage || it->second.fullscaleImage->getMipmapLevel() == it->second.downscaleImage->getMipmapLevel() ) && renderFullScaleThenDownscale ) );
        } // for each layer

    } // hasSomethingToRender
      ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
      ////////////////////////////// End allocation of layers ///////////////////////////////////////////////////////////////

    // There should always be at least 1 layer to render (The color layer)
    assert(!layersToRender->layers.empty());

    /// If we reach here, it can be either because the layers are cached or not, either way
    /// the layers are NOT a total identity, and they may have some content left to render.
    EffectInstance::RenderRoIStatusEnum renderRetCode = hasSomethingToRender ? eRenderRoIStatusImageRendered : eRenderRoIStatusImageAlreadyRendered;
    bool renderAborted;

    renderAborted = aborted();
    if (!renderAborted && hasSomethingToRender) {

        // eRenderSafetyInstanceSafe means that there is at most one render per instance
        // NOTE: the per-instance lock should probably be shared between
        // all clones of the same instance, because an InstanceSafe plugin may assume it is the sole owner of the output image,
        // and read-write on it.
        // It is probably safer to assume that several clones may write to the same output image only in the eRenderSafetyFullySafe case.

        // eRenderSafetyFullySafe means that there is only one render per FRAME : the lock is by image and handled in Node.cpp
        ///locks belongs to an instance)


        std::unique_ptr<QMutexLocker<QMutex>> locker;
        std::unique_ptr<QMutexLocker<QRecursiveMutex>> recursiveLocker;


        EffectInstancePtr renderInstance;
        /**
         * Figure out If this node should use a render clone rather than execute renderRoIInternal on the main (this) instance.
         * Reasons to use a render clone is be because a plug-in is eRenderSafetyInstanceSafe or does not support
         * concurrent GL renders.
         **/
        bool useRenderClone = safety == eRenderSafetyInstanceSafe || (safety != eRenderSafetyUnsafe && useOpenGL && !supportsConcurrentOpenGLRenders());
        if (useRenderClone) {
            renderInstance = getOrCreateRenderInstance();
        } else {
            renderInstance = shared_from_this();
        }
        assert(renderInstance);

        if (safety == eRenderSafetyInstanceSafe) {
            locker.reset( new QMutexLocker<QMutex>( &getNode()->getRenderInstancesSharedMutex() ) );
        } else if (safety == eRenderSafetyUnsafe) {
            const Plugin* p = getNode()->getPlugin();
            assert(p);
            recursiveLocker.reset( new QMutexLocker<QRecursiveMutex>( p->getPluginLock() ) );
        } else {
            // no need to lock
            Q_UNUSED(locker);
        }

        // For eRenderSafetyFullySafe, no lock: each render writes its own private image, so no two threads write one.

        if ( frameArgs->stats && frameArgs->stats->isInDepthProfilingEnabled() ) {
            frameArgs->stats->setGlobalRenderInfosForNode(getNode(), rod, processChannels, frameArgs->tilesSupported, !renderFullScaleThenDownscale, renderMappedMipmapLevel);
        }

        bool attachGLOK = true;
        if (useOpenGL) {
            assert(glContext);
            Natron::StatusEnum stat = renderInstance->attachOpenGLContext_public(glContext, &layersToRender->glContextData);
            if (stat == eStatusOutOfMemory) {
                renderRetCode = eRenderRoIStatusRenderOutOfGPUMemory;
                attachGLOK = false;
            } else if (stat == eStatusFailed) {
                renderRetCode = eRenderRoIStatusRenderFailed;
                attachGLOK = false;
            }
        }
        if (attachGLOK) {
            CacheRecomputeStopwatch renderWatch;
            renderRetCode = renderRoIInternal(renderInstance.get(),
                                              args.time,
                                              frameArgs,
                                              safety,
                                              args.mipmapLevel,
                                              args.view,
                                              rod,
                                              par,
                                              layersToRender,
                                              frameArgs->isSequentialRender,
                                              frameArgs->isRenderResponseToUserInteraction,
                                              nodeHash,
                                              renderFullScaleThenDownscale,
                                              byPassCache,
                                              outputDepth,
                                              outputClipPrefComps,
                                              neededComps,
                                              processChannels);
            if ((renderRetCode == eRenderRoIStatusImageRendered) && !aborted()) {
                recordRecomputeCost(*layersToRender, renderWatch.ownNs(), retention, renderSequence);
                // Rectangles that are all identities only copy the input's pixels.
                if (!allIdentity) {
                    cacheStateRecorder.setExecuted();
                }
            }
            if (useOpenGL) {
                // If the plug-in doesn't support concurrent OpenGL renders, release the lock that was taken in the call to attachOpenGLContext_public() above.
                // For safe plug-ins, we call dettachOpenGLContext_public when the effect is destroyed in Node::deactivate() with the function EffectInstance::dettachAllOpenGLContexts().
                // If we were the last render to use this context, clear the data now
                const EffectInstance::OpenGLContextEffectDataPtr& glData = layersToRender->glContextData;
                if (glData && (glData->getHasTakenLock() || !supportsConcurrentOpenGLRenders() || glData.use_count() == 1)) {
                    renderInstance->dettachOpenGLContext_public(glContext, layersToRender->glContextData);
                }
            }
        }
        if (useRenderClone) {
            releaseRenderInstance(renderInstance);
        }


        renderAborted = aborted();

    } // if (!hasSomethingToRender) {

    const bool renderSucceeded = (renderRetCode == EffectInstance::eRenderRoIStatusImageRendered) || (renderRetCode == EffectInstance::eRenderRoIStatusImageAlreadyRendered);

    std::list<RectI> renderedRects;
    if (renderSucceeded && hasSomethingToRender) {
        for (std::list<RectToRender>::const_iterator it = layersToRender->rectsToRender.begin(); it != layersToRender->rectsToRender.end(); ++it) {
            renderedRects.push_back(it->rect);
        }
    }
    if (!renderAborted) {
        for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::const_iterator it = layersToRender->layers.begin(); it != layersToRender->layers.end(); ++it) {
            const ImagePtr& rendered = renderFullScaleThenDownscale ? it->second.fullscaleImage : it->second.downscaleImage;
            for (const RectI& rect : renderedRects) {
                if (rendered) {
                    rendered->markForRendered(rect);
                }
            }
        }
    }

    // An edit or a mark during the render means these images may hold another state's pixels, and
    // a refining pass is not the node's output for its hash: they do not go in the cache.
    const bool refiningOutput = renderSucceeded && hasSomethingToRender && abortInfo && abortInfo->isRefiningOutputOf(this);
    const bool staleOutput = !clean.allowsStoreUnder(nodeHash);
    const bool keepRenderedInCache = !renderSucceeded || !hasSomethingToRender || isDuringPaintStroke || (!staleOutput && !refiningOutput);
    const RectI& entryBoundsNeeded = renderFullScaleThenDownscale ? upscaledImageBounds : downscaledImageBounds;
    if (!keepRenderedInCache) {
        std::set<ImagePtr> outOfCache;
        std::set<ImagePtr> cached;
        for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = layersToRender->layers.begin(); it != layersToRender->layers.end(); ++it) {
            EffectInstance::LayerToRender& layer = it->second;
            if (layer.cacheEntry) {
                const ImagePtr completed = completeOutOfCache(layer.cacheEntry, *layer.fullscaleImage, renderedRects, entryBoundsNeeded);
                if (staleOutput) {
                    cached.insert(layer.cacheEntry);
                }
                layer.fullscaleImage = completed;
                if (!renderFullScaleThenDownscale) {
                    layer.downscaleImage = completed;
                }
                layer.cacheEntry.reset();
                outOfCache.insert(layer.fullscaleImage);
            } else if (layer.publishOnSuccess) {
                outOfCache.insert(layer.fullscaleImage);
            } else {
                cached.insert(layer.fullscaleImage);
            }
            layer.publishOnSuccess = false;
            if (layer.downscaleImage != layer.fullscaleImage) {
                outOfCache.insert(layer.downscaleImage);
            }
        }
        for (const ImagePtr& image : cached) {
            if (image) {
                appPTR->removeFromNodeCache(image);
            }
        }
        if (!staleOutput) {
            // Marked only once out of the cache, so the render again of a request that finds the mark misses it.
            outOfCache.insert(cached.begin(), cached.end());
            for (const ImagePtr& image : outOfCache) {
                if (image && image->getEntryHeader()) {
                    image->getEntryHeader()->refiningPassOf.store(renderSequence);
                }
            }
        }
    }

    if (renderSucceeded && keepRenderedInCache && !renderAborted) {
        // The refining pass of another request leaves the cache before it is marked, so a lookup may still have
        // found it, and its pixels are not this request's output.
        for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::const_iterator it = layersToRender->layers.begin(); it != layersToRender->layers.end(); ++it) {
            const ImagePtr& entry = it->second.cacheEntry ? it->second.cacheEntry : it->second.fullscaleImage;
            if (entry && entry->getEntryHeader() && !entry->getEntryHeader()->servesRequest(renderSequence)) {
                return renderRoI(args, outputLayers);
            }
        }

        for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = layersToRender->layers.begin(); it != layersToRender->layers.end(); ++it) {
            EffectInstance::LayerToRender& layer = it->second;
            if (layer.cacheEntry) {
                layer.fullscaleImage = publishOverCachedEntry(layer.cacheEntry, *layer.fullscaleImage, renderedRects, roi, entryBoundsNeeded, renderSequence, purgeStamp);
                if (!renderFullScaleThenDownscale) {
                    layer.downscaleImage = layer.fullscaleImage;
                }
                layer.cacheEntry.reset();
            } else if (layer.publishOnSuccess) {
                layer.fullscaleImage = publishUnpublished(layer.fullscaleImage, renderedRects, roi, entryBoundsNeeded, renderSequence, purgeStamp);
                if (!renderFullScaleThenDownscale) {
                    layer.downscaleImage = layer.fullscaleImage;
                }
                layer.publishOnSuccess = false;
            }
        }

        std::map<ImageLayerDesc, EffectInstance::OnTheFlyPlane> onTheFlyPlanes;
        {
            std::lock_guard<std::mutex> l(layersToRender->onTheFlyPlanes->lock);
            onTheFlyPlanes.swap(layersToRender->onTheFlyPlanes->planes);
        }
        for (std::map<ImageLayerDesc, EffectInstance::OnTheFlyPlane>::const_iterator it = onTheFlyPlanes.begin(); it != onTheFlyPlanes.end(); ++it) {
            const ImagePtr& rendered = it->second.image;
            if (!rendered || it->second.renderedRects.empty()) {
                continue;
            }
            for (const RectI& rect : it->second.renderedRects) {
                rendered->markForRendered(rect);
            }
            // No request is waiting on this plane, so which image ends up holding it does not matter here.
            (void)publishUnpublished(rendered, it->second.renderedRects, rendered->getBounds(), rendered->getBounds(), renderSequence, purgeStamp);
        }
    }

    if (renderSucceeded && keepRenderedInCache && !renderAborted && !isDuringPaintStroke && dynamic_cast<DiskCacheNode*>(this)) {
        const std::string holderID = getNode()->getCacheID();
        std::set<ImagePtr> rendered;
        for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::const_iterator it = layersToRender->layers.begin(); it != layersToRender->layers.end(); ++it) {
            rendered.insert(it->second.fullscaleImage);
            rendered.insert(it->second.downscaleImage);
        }
        for (const ImagePtr& image : rendered) {
            // Two nodes of equal content share a RAM entry, and each still needs its own pin.
            if (image && (hasSomethingToRender || !image->isPinnedBy(holderID))) {
                appPTR->pinRenderedImage(holderID, image);
            }
        }
    }

    if ( renderAborted && (renderRetCode != eRenderRoIStatusImageAlreadyRendered) ) {
        ///Return a NULL image

        if (isDuringPaintStroke) {
            //We know the image will never be used ever again
            getNode()->removeAllImagesFromCache(false);
        }

        return eRenderRoIRetCodeAborted;
    } else if (renderRetCode == eRenderRoIStatusRenderFailed) {
        ///Throwing this exception will ensure the render stops.
        ///This is slightly clumsy since we already have a render rect code indicating it, we should
        ///use the ret code instead.
        throw std::runtime_error("Rendering Failed");
    } else if (renderRetCode == eRenderRoIStatusRenderOutOfGPUMemory) {
        /// Recall renderRoI on this node, but don't use GPU this time if possible
        if (openGLSupport != ePluginOpenGLRenderSupportYes) {
            // The plug-in can only use GPU or doesn't support GPU
            throw std::runtime_error("Rendering Failed");
        }
        std::unique_ptr<RenderRoIArgs> newArgs( new RenderRoIArgs(args) );
        newArgs->allowGPURendering = false;

        return renderRoI(*newArgs, outputLayers);
    }


#if DEBUG
    if (hasSomethingToRender && (renderRetCode != eRenderRoIStatusRenderFailed) && !renderAborted) {
        // Kindly check that everything we asked for is rendered!

        for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = layersToRender->layers.begin(); it != layersToRender->layers.end(); ++it) {
            if (!frameArgs->tilesSupported) {
                //assert that bounds are consistent with the RoD if tiles are not supported
                const RectD & srcRodCanonical = renderFullScaleThenDownscale ? it->second.fullscaleImage->getRoD() : it->second.downscaleImage->getRoD();
                const RectI srcBounds = srcRodCanonical.toPixelEnclosing(renderFullScaleThenDownscale ? it->second.fullscaleImage->getMipmapLevel() : it->second.downscaleImage->getMipmapLevel(), par);
                const RectI srcRealBounds = renderFullScaleThenDownscale ? it->second.fullscaleImage->getBounds() : it->second.downscaleImage->getBounds();
                assert(srcRealBounds.x1 == srcBounds.x1);
                assert(srcRealBounds.x2 == srcBounds.x2);
                assert(srcRealBounds.y1 == srcBounds.y1);
                assert(srcRealBounds.y2 == srcBounds.y2);
            }

            std::list<RectI> restToRender;
            if (renderFullScaleThenDownscale) {
                it->second.fullscaleImage->getRestToRender(roi, restToRender);
            } else {
                it->second.downscaleImage->getRestToRender(roi, restToRender);
            }
            if (!restToRender.empty()) {
                it->second.downscaleImage->printUnrenderedPixels(roi);
            }
        }
    }
#endif

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////// Make sure all layers rendered have the requested  format ///////////////////////////

    // If the caller is not multiplanar, for the color layer we remap it to the components metadata obtained from the metadata pass, otherwise we stick to returning
    // bool callerIsMultiplanar = args.caller ? args.caller->isMultiPlanar() : false;

    //bool multiplanar = isMultiPlanar();
    for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = layersToRender->layers.begin(); it != layersToRender->layers.end(); ++it) {
        //We have to return the downscale image, so make sure it has been computed
        if ((renderRetCode != eRenderRoIStatusRenderFailed) && renderFullScaleThenDownscale && (it->second.fullscaleImage->getMipmapLevel() != mipmapLevel) && !hasSomethingToRender) {
            assert(it->second.fullscaleImage->getMipmapLevel() == 0);
            if (it->second.downscaleImage == it->second.fullscaleImage) {
                it->second.downscaleImage = std::make_shared<Image>(it->second.fullscaleImage->getComponents(),
                                                                    it->second.fullscaleImage->getRoD(),
                                                                    downscaledImageBounds,
                                                                    args.mipmapLevel,
                                                                    it->second.fullscaleImage->getPixelAspectRatio(),
                                                                    it->second.fullscaleImage->getBitDepth(),
                                                                    it->second.fullscaleImage->getFieldingOrder(),
                                                                    false);
                it->second.downscaleImage->setKey(it->second.fullscaleImage->getKey());
            }

            it->second.fullscaleImage->downscaleMipmap( it->second.fullscaleImage->getRoD(), originalRoI, 0, args.mipmapLevel, false, it->second.downscaleImage.get() );
        }

        const ImageLayerDesc* comp = 0;
        if (!it->first.isColorLayer()) {
            comp = &it->first;
        } else {
            // If we were requested the color layer, we rendered what the node's metadata is for the color layer. Map it to what was requested
            for (std::list<ImageLayerDesc>::const_iterator it2 = args.components.begin(); it2 != args.components.end(); ++it2) {
                if (it2->isColorLayer()) {
                    comp = &(*it2);
                    break;
                }
            }
        }
        assert(comp);
        ///The image might need to be converted to fit the original requested format
        if (comp) {
            const RectI downscaledOriginalRoI = originalRoI.toNewMipmapLevel(originalRoIMipmapLevel, args.mipmapLevel, par, rod);
            it->second.downscaleImage = convertLayersFormatsIfNeeded(it->second.downscaleImage, downscaledOriginalRoI, *comp, args.bitdepth, -1);
            assert(it->second.downscaleImage->getComponents() == *comp && it->second.downscaleImage->getBitDepth() == args.bitdepth);

            StorageModeEnum imageStorage = it->second.downscaleImage->getStorageMode();
            if ( args.returnStorage == eStorageModeGLTex && (imageStorage != eStorageModeGLTex) ) {
                if (!glContextLocker) {
                    // Make the OpenGL context current to this thread since we may use it for convertRAMImageToOpenGLTexture
                    glContextLocker = std::make_shared<OSGLContextAttacher>(glContext, abortInfo
#ifdef DEBUG
                                                                              , frameArgs->time
#endif
                                                                              );
                }
                glContextLocker->attach();
                it->second.downscaleImage = convertRAMImageToOpenGLTexture(it->second.downscaleImage);
            }

            outputLayers->insert(std::make_pair(*comp, it->second.downscaleImage));
        }

#ifdef DEBUG
        const RectI renderedImageBounds = rod.toPixelEnclosing(args.mipmapLevel, par);
        const RectI expectedContainedRoI = args.roi.intersect(renderedImageBounds);
        if ( !it->second.downscaleImage->getBounds().contains(expectedContainedRoI) ) {
            qDebug() << "[WARNING]:" << getScriptName_mt_safe().c_str() << "rendered an image with an RoI that fell outside its bounds.";
        }
#endif
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////// End requested format conversion ////////////////////////////////////////////////////////////////////


    ///// Termination
#ifdef DEBUG
    if (outputLayers->size() != args.components.size()) {
        qDebug() << "Requested:";
        for (std::list<ImageLayerDesc>::const_iterator it = args.components.begin(); it != args.components.end(); ++it) {
            qDebug() << it->getLayerID().c_str();
        }
        qDebug() << "But rendered:";
        for (std::map<ImageLayerDesc, ImagePtr>::iterator it = outputLayers->begin(); it != outputLayers->end(); ++it) {
            if (it->second) {
                qDebug() << it->first.getLayerID().c_str();
            }
        }
    }
#endif

    assert(!outputLayers->empty());

    // The channel check passed, but only a render that delivers its image retires the error: one
    // aborted or failed after the check leaves the error of the frame still displayed. A newer
    // delivering render retires it whatever time it failed at, since the user scrubbing back to
    // a frame that renders expects the error to go.
    getNode()->clearChannelSelectorMessageFromRender(abortInfo ? abortInfo->getRenderSequence() : 0, aborted());

    return eRenderRoIRetCodeOk;
} // renderRoI

EffectInstance::RenderRoIStatusEnum
EffectInstance::renderRoIInternal(EffectInstance* self,
                                  double time,
                                  const ParallelRenderArgsPtr& frameArgs,
                                  RenderSafetyEnum safety,
                                  unsigned int mipmapLevel,
                                  ViewIdx view,
                                  const RectD& rod, //!< effect rod in canonical coords
                                  const double par,
                                  const ImageLayersToRenderPtr& layersToRender,
                                  bool isSequentialRender,
                                  bool isRenderMadeInResponseToUserInteraction,
                                  U64 nodeHash,
                                  bool renderFullScaleThenDownscale,
                                  bool byPassCache,
                                  ImageBitDepthEnum outputClipPrefDepth,
                                  const ImageLayerDesc& outputClipPrefsComps,
                                  const ComponentsNeededMapPtr& compsNeeded,
                                  const std::bitset<4> processChannels)
{
    EffectInstance::RenderRoIStatusEnum retCode;

    assert(!layersToRender->layers.empty());

    /// Add the window to the project's available formats if the effect is a reader
    /// This is the only reliable place where I could put these lines...which don't seem to feel right here.
    /// Plus setOrAddProjectFormat will actually set the project format the first time we read an image in the project
    /// hence ask for a new render... which can be expensive!
    /// Any solution how to work around this ?
    /// Edit: do not do this if in the main-thread (=noRenderThread = -1) otherwise we will change the parallel render args TLS
    /// which will lead to asserts down the stream
    // A reader out of the project, such as a file dialog's preview, is no Read of the project.
    NodePtr readerNode = self->isReader() ? self->getNode() : NodePtr();
    if (readerNode && readerNode->setsProjectFormatFromReads() && (QThread::currentThread() != qApp->thread())) {
        Format frmt;
        RectI formatRect = self->getRenderMetadata(frameArgs, time, view)->getOutputFormat();
        frmt.set(formatRect);
        frmt.setPixelAspectRatio(par);
        self->getApp()->getProject()->setOrAddProjectFormat(frmt);
    }

    unsigned int renderMappedMipmapLevel = 0;

    for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = layersToRender->layers.begin(); it != layersToRender->layers.end(); ++it) {
        it->second.renderMappedImage = renderFullScaleThenDownscale ? it->second.fullscaleImage : it->second.downscaleImage;
        if (it == layersToRender->layers.begin()) {
            renderMappedMipmapLevel = it->second.renderMappedImage->getMipmapLevel();
        }
    }

    RenderScale renderMappedScale( RenderScale::fromMipmapLevel(renderMappedMipmapLevel) );
    RenderingFunctorRetEnum renderStatus = eRenderingFunctorRetOK;
    if (layersToRender->rectsToRender.empty()) {
        retCode = EffectInstance::eRenderRoIStatusImageAlreadyRendered;
    } else {
        retCode = EffectInstance::eRenderRoIStatusImageRendered;
    }

    ///Notify the gui we're rendering
    NotifyRenderingStarted_RAIIPtr renderingNotifier;
    if (!layersToRender->rectsToRender.empty()) {
        renderingNotifier = std::make_shared<NotifyRenderingStarted_RAII>( self->getNode().get() );
    }

    double firstFrame, lastFrame;
    self->getFrameRange_public(nodeHash, &firstFrame, &lastFrame);


    ///We only need to call begin if we've not already called it.
    bool callBegin = false;

    /// call beginsequenceRender here if the render is sequential
    SequentialPreferenceEnum pref = self->getNode()->getCurrentSequentialRenderSupport();
    if ( !self->isWriter() || (pref == eSequentialPreferenceNotSequential) ) {
        callBegin = true;
    }


    if (callBegin) {
        assert( self->isSupportedRenderScale(self->supportsRenderScaleMaybe(), renderMappedScale) );
        if (self->beginSequenceRender_public(time, time, 1, !appPTR->isBackground(), renderMappedScale, isSequentialRender,
                                             isRenderMadeInResponseToUserInteraction, frameArgs->draftMode, view, layersToRender->useOpenGL, layersToRender->glContextData)
            == eStatusFailed) {
            renderStatus = eRenderingFunctorRetFailed;
        }
    }


    /*
     * All channels will be taken from this input if some channels are marked to be not processed
     */
    int preferredInput = self->getNode()->getPreferredInput();
    if ( (preferredInput != -1) && self->isInputMask(preferredInput) ) {
        preferredInput = -1;
    }


    if (renderStatus != eRenderingFunctorRetFailed) {
        if ((safety == eRenderSafetyFullySafeFrame) && (layersToRender->rectsToRender.size() > 1) && !layersToRender->useOpenGL) {
            QThread* currentThread = QThread::currentThread();
            std::unique_ptr<Implementation::TiledRenderingFunctorArgs> tiledArgs(new Implementation::TiledRenderingFunctorArgs);
            tiledArgs->renderFullScaleThenDownscale = renderFullScaleThenDownscale;
            tiledArgs->isSequentialRender = isSequentialRender;
            tiledArgs->isRenderResponseToUserInteraction = isRenderMadeInResponseToUserInteraction;
            tiledArgs->firstFrame = firstFrame;
            tiledArgs->lastFrame = lastFrame;
            tiledArgs->preferredInput = preferredInput;
            tiledArgs->mipmapLevel = mipmapLevel;
            tiledArgs->renderMappedMipmapLevel = renderMappedMipmapLevel;
            tiledArgs->rod = rod;
            tiledArgs->time = time;
            tiledArgs->view = view;
            tiledArgs->par = par;
            tiledArgs->byPassCache = byPassCache;
            tiledArgs->outputClipPrefDepth = outputClipPrefDepth;
            tiledArgs->outputClipPrefsComps = outputClipPrefsComps;
            tiledArgs->processChannels = processChannels;
            tiledArgs->layers = layersToRender;
            tiledArgs->compsNeeded = compsNeeded;
            tiledArgs->frameContext = AppTLS::currentFrameContext();
            tiledArgs->frameArgsHead = FrameArgsOverlay::currentHead();
            tiledArgs->scheduledTask = AppTLS::isRunningScheduledTask();
            tiledArgs->isolatedJob = IsolatedJob::current();

#ifdef NATRON_HOSTFRAMETHREADING_SEQUENTIAL
            std::vector<EffectInstance::RenderingFunctorRetEnum> ret( tiledData.size() );
            int i = 0;
            for (std::list<RectToRender>::const_iterator it = layersToRender->rectsToRender.begin(); it != layersToRender->rectsToRender.end(); ++it, ++i) {
                ret[i] = self->_imp->tiledRenderingFunctor(tiledArgs,
                                               *it,
                                               currentThread);
            }
            std::vector<EffectInstance::RenderingFunctorRetEnum>::const_iterator it2;

#else

            std::vector<const RectToRender*> rects;
            for (std::list<RectToRender>::const_iterator it = layersToRender->rectsToRender.begin(); it != layersToRender->rectsToRender.end(); ++it) {
                rects.push_back(&*it);
            }
            std::vector<EffectInstance::RenderingFunctorRetEnum> ret(rects.size(), EffectInstance::eRenderingFunctorRetFailed);
            CacheRecomputeStopwatch* const renderWatch = CacheRecomputeStopwatch::current();
            const std::function<void(int)> render = [&](int i) {
                CacheRecomputeWorkerScope workerScope(renderWatch);
                ret[i] = self->_imp->tiledRenderingFunctor(*tiledArgs, *rects[i], currentThread);
            };
            parallelForOnGlobalPool((int)rects.size(), appPTR->getNCPUsAvailableForEffect(), render);
            std::vector<EffectInstance::RenderingFunctorRetEnum>::const_iterator it2;

#endif
            for (it2 = ret.begin(); it2 != ret.end(); ++it2) {
                if ( (*it2) == EffectInstance::eRenderingFunctorRetFailed ) {
                    renderStatus = eRenderingFunctorRetFailed;
                    break;
                } if ( (*it2) == EffectInstance::eRenderingFunctorRetAborted ) {
                    renderStatus = eRenderingFunctorRetFailed;
                    break;
                } else if ( (*it2) == EffectInstance::eRenderingFunctorRetOutOfGPUMemory ) {
                    renderStatus = eRenderingFunctorRetOutOfGPUMemory;
                    break;
                }
            }
        } else {
            for (std::list<RectToRender>::const_iterator it = layersToRender->rectsToRender.begin(); it != layersToRender->rectsToRender.end(); ++it) {
                RenderingFunctorRetEnum functorRet = self->_imp->tiledRenderingFunctor(*it, renderFullScaleThenDownscale, isSequentialRender, isRenderMadeInResponseToUserInteraction, firstFrame, lastFrame, preferredInput, mipmapLevel, renderMappedMipmapLevel, rod, time, view, par, byPassCache, outputClipPrefDepth, outputClipPrefsComps, compsNeeded, processChannels, layersToRender);

                if ( (functorRet == eRenderingFunctorRetFailed) || (functorRet == eRenderingFunctorRetAborted) || (functorRet == eRenderingFunctorRetOutOfGPUMemory) ) {
                    renderStatus = functorRet;
                    break;
                }

            } // for (std::list<RectI>::const_iterator it = rectsToRender.begin(); it != rectsToRender.end(); ++it) {
        }
    } // if (renderStatus != eRenderingFunctorRetFailed) {

    ///never call endsequence render here if the render is sequential
    if (callBegin) {
        assert( self->isSupportedRenderScale(self->supportsRenderScaleMaybe(), renderMappedScale) );
        if (self->endSequenceRender_public(time, time, time, false, renderMappedScale,
                                           isSequentialRender,
                                           isRenderMadeInResponseToUserInteraction,
                                           frameArgs->draftMode,
                                           view, layersToRender->useOpenGL, layersToRender->glContextData)
            == eStatusFailed) {
            renderStatus = eRenderingFunctorRetFailed;
        }
    }

    if (renderStatus != eRenderingFunctorRetOK) {
        if (renderStatus == eRenderingFunctorRetOutOfGPUMemory) {
            retCode = eRenderRoIStatusRenderOutOfGPUMemory;
        } else {
            retCode = eRenderRoIStatusRenderFailed;
        }
    }

    return retCode;
} // renderRoIInternal

NATRON_NAMESPACE_EXIT
