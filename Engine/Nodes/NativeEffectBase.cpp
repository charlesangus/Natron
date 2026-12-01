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

#include "NativeEffectBase.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <QMutexLocker>
#include <QThread>
#include <QThreadPool>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/DeepImage.h"
#include "Engine/FrameArgsOverlay.h"
#include "Engine/GeoDetail.h"
#include "Engine/IsolatedJob.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Metadata/EffectMetadata.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_ENTER

namespace {
// How long the calling thread of parallelForCancellable() waits for the helpers before it asks
// the effect again whether the render was aborted.
const unsigned long kCancelPollMilliseconds = 10;

// Set by markOutputMetadataProvisional() during the deriveOutputMetadata() call the thread is in;
// one per thread because a derivation asks the nodes upstream for theirs on the same thread.
thread_local bool derivingProvisionalMetadata = false;
} // anonymous namespace

RenderCancellation::RenderCancellation(const EffectInstance* effect)
    : _effect(effect)
    , _asked()
    , _owner(std::this_thread::get_id())
    , _cancelled(false)
{
}

RenderCancellation::RenderCancellation(std::function<bool()> cancelled)
    : _effect(nullptr)
    , _asked(std::move(cancelled))
    , _owner(std::this_thread::get_id())
    , _cancelled(false)
{
}

bool
RenderCancellation::check()
{
    if (_cancelled.load(std::memory_order_relaxed)) {
        return true;
    }
    if ((std::this_thread::get_id() == _owner) && ((_effect && _effect->aborted()) || (_asked && _asked()))) {
        _cancelled.store(true, std::memory_order_relaxed);

        return true;
    }

    return false;
}

// The fork-join of parallelForOnGlobalPool(), whose caller wait cannot be interrupted, with a
// timed caller wait instead.
void
parallelForCancellable(int count,
                       int maxThreads,
                       RenderCancellation& cancel,
                       const std::function<void(int)>& body)
{
    if ((count <= 0) || cancel.check()) {
        return;
    }
    const std::function<void(int)> guarded = [&](int index) {
        if (!cancel.check()) {
            body(index);
        }
    };
    std::shared_ptr<PoolParallelForDetail::State> state = std::make_shared<PoolParallelForDetail::State>();
    state->body = &guarded;
    state->count = count;

    const int helperPriority = AppTLS::currentRunnablePriority() + 1;
    const int numHelpers = std::min(count, std::max(1, maxThreads)) - 1;
    QThreadPool* pool = QThreadPool::globalInstance();
    const std::function<void()> helper = [state]() {
        OpenMPThreadsScope openMPThreads(1);
        PoolParallelForDetail::drain(*state);
    };
    for (int i = 0; i < numHelpers; ++i) {
        pool->start(helper, helperPriority);
    }

    if (numHelpers > 0) {
        // The caller is one of the threads this split was sized for, so what it runs must not
        // split again.
        AppTLS::ThreadBudgetScope budget(1);
        OpenMPThreadsScope openMPThreads(1);
        PoolParallelForDetail::drain(*state);
    } else {
        PoolParallelForDetail::drain(*state);
    }

    {
        QMutexLocker locker(&state->mutex);
        while (state->done < state->count) {
            if (!state->allDone.wait(&state->mutex, kCancelPollMilliseconds)) {
                // aborted() may take locks of its own, so it is not asked under the state's mutex.
                locker.unlock();
                cancel.check();
                locker.relock();
            }
        }
    }
    if (state->error) {
        std::rethrow_exception(state->error);
    }
} // parallelForCancellable

namespace {
float*
allocateDeepChannel(const DeepImagePtr& image,
                    const std::string& name,
                    std::size_t sampleCount)
{
    DeepChannelBuffer& buf = image->getChannelForWriting(name);

    if (buf.size() != sampleCount) {
        buf.allocate(sampleCount);
    }

    return buf.dataForWriting();
}

bool
isDepthChannelName(const std::string& name)
{
    return (name == "Z") || (name == "ZBack");
}

// Calls pixel(x, y, pixelIndex) for every pixel of chunk, pixelIndex being its index into the
// sample table of a DeepImage over bounds.
template <typename PixelFunc>
void
forEachPixelOfChunk(const RectI& bounds,
                    const RectI& chunk,
                    const PixelFunc& pixel)
{
    const std::size_t rowWidth = (std::size_t)bounds.width();

    for (int y = chunk.y1; y < chunk.y2; ++y) {
        const std::size_t rowIndex = (std::size_t)(y - bounds.y1) * rowWidth;
        for (int x = chunk.x1; x < chunk.x2; ++x) {
            pixel(x, y, rowIndex + (std::size_t)(x - bounds.x1));
        }
    }
}
} // anonymous namespace

NativeEffectBase::NativeEffectBase(NodePtr node)
    : OutputEffectInstance(node)
    , _metadataCacheMutex()
    , _metadataCache()
    , _metadataGeneration(0)
    , _metadataCacheHash(0)
    , _sceneLayerMemo()
    , _sublabelMutex()
    , _sublabel()
{
    // Left unresolved, render-scale support is settled only by the probe in
    // Node::refreshAllInputRelatedData(), which runs when inputs change and needs
    // getRegionOfDefinition() to succeed right then. A source node whose RoD depends on a knob
    // (DeepRead before its file is set) fails that probe, has no inputs to trigger another, and
    // is then rejected by every request pass without a word. The per-plugin preference that
    // EffectInstance's constructor honours takes precedence.
    if (supportsRenderScaleMaybe() == eSupportsMaybe) {
        setSupportsRenderScaleMaybe(eSupportsYes);
    }
}

NativeEffectBase::~NativeEffectBase()
{
}

namespace {
void
splitGrouping(std::string_view path,
              std::list<std::string>* grouping)
{
    std::size_t start = 0;

    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end = (slash == std::string_view::npos) ? path.size() : slash;
        if (end > start) {
            grouping->push_back(std::string(path.substr(start, end - start)));
        }
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
}
} // anonymous namespace

std::string
NativeEffectBase::getPluginID() const
{
    return std::string(nodeSpec()->id);
}

std::string
NativeEffectBase::getPluginLabel() const
{
    return std::string(nodeSpec()->label);
}

std::string
NativeEffectBase::getPluginDescription() const
{
    return std::string(nodeSpec()->description);
}

void
NativeEffectBase::getPluginGrouping(std::list<std::string>* grouping) const
{
    splitGrouping(nodeSpec()->grouping, grouping);
}

int
NativeEffectBase::getMajorVersion() const
{
    return nodeSpec()->majorVersion;
}

int
NativeEffectBase::getMinorVersion() const
{
    return nodeSpec()->minorVersion;
}

std::string
NativeEffectBase::getSublabel() const
{
    std::lock_guard<std::mutex> lock(_sublabelMutex);

    return _sublabel;
}

void
NativeEffectBase::setSublabel(const std::string& sublabel)
{
    {
        std::lock_guard<std::mutex> lock(_sublabelMutex);
        if (sublabel == _sublabel) {
            return;
        }
        _sublabel = sublabel;
    }
    NodePtr node = getNode();
    if (node) {
        node->refreshSublabel();
    }
}

bool
NativeEffectBase::isWriter() const
{
    return nodeSpec()->isWriter;
}

bool
NativeEffectBase::isOutput() const
{
    return isWriter();
}

int
NativeEffectBase::getNInputs() const
{
    return nodeSpec()->inputCount();
}

std::string
NativeEffectBase::getInputLabel(int inputNb) const
{
    const NodeSpec::ResolvedInput input = nodeSpec()->resolveInput(inputNb);
    if (!input.spec) {
        return EffectInstance::getInputLabel(inputNb);
    }
    if (input.spec->role == InputRole::Variadic) {
        return std::string(input.spec->label) + std::to_string(input.spec->firstNumber + input.indexInRun);
    }

    return std::string(input.spec->label);
}

bool
NativeEffectBase::isInputOptional(int inputNb) const
{
    const NodeSpec::ResolvedInput input = nodeSpec()->resolveInput(inputNb);

    return input.spec && input.spec->optional;
}

bool
NativeEffectBase::isInputMask(int inputNb) const
{
    const NodeSpec::ResolvedInput input = nodeSpec()->resolveInput(inputNb);

    return input.spec && (input.spec->role == InputRole::Mask);
}

DataKindEnum
NativeEffectBase::getOutputDataKind() const
{
    return nodeSpec()->outputKind;
}

DataKindEnum
NativeEffectBase::getInputDataKind(int inputNb) const
{
    const NodeSpec::ResolvedInput input = nodeSpec()->resolveInput(inputNb);

    return input.spec ? input.spec->kind : eDataKindImage;
}

bool
NativeEffectBase::isIdentity(double time,
                             const RenderScale& scale,
                             const RectI& roi,
                             ViewIdx view,
                             double* inputTime,
                             ViewIdx* inputView,
                             int* inputNb)
{
    const Route answer = route(time, view);

    *inputView = view;
    switch (answer.kind) {
    case Route::Kind::Input:
        *inputNb = answer.inputNb;
        *inputTime = answer.time;

        return true;
    case Route::Kind::Black:
        *inputNb = -1;
        *inputTime = time;

        return true;
    case Route::Kind::None:
        break;
    }

    return false;
}

bool
NativeEffectBase::declaresInputTime(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    double needed)
{
    const FramesNeededMap frames = getFramesNeeded(time, view);
    const FramesNeededMap::const_iterator input = frames.find(inputNb);

    if (input == frames.end()) {
        return false;
    }
    const FrameRangesMap::const_iterator ranges = input->second.find(view);
    if (ranges == input->second.end()) {
        return false;
    }
    // The scheduler plans a range frame by frame from its min, so only those frames are declared.
    const double kEpsilon = 1e-6;
    for (const RangeD& range : ranges->second) {
        if ((needed < range.min - kEpsilon) || (needed > range.max + kEpsilon)) {
            continue;
        }
        const double steps = needed - range.min;
        if (std::fabs(steps - std::round(steps)) <= kEpsilon) {
            return true;
        }
    }

    return false;
}

ImagePtr
NativeEffectBase::fetchInputAt(int inputNb,
                               double time,
                               const RenderActionArgs& args,
                               const ImageLayerDesc* layer,
                               bool mapToClipPrefs,
                               RectI* roiPixel)
{
    if (!declaresInputTime(inputNb, args.time, args.view, time)) {
        std::ostringstream message;
        message << "Input " << inputNb << " was read at frame " << time << ", which the node does not declare it needs at frame " << args.time << ".";
        setPersistentMessage(eMessageTypeError, message.str());

        return ImagePtr();
    }
    RectI roi;

    return getImage(inputNb, time, args.mappedScale, args.view, NULL, layer, mapToClipPrefs, false /*dontUpscale*/, eStorageModeRAM, NULL, roiPixel ? roiPixel : &roi);
}

namespace {
// Bounds the memory held for a node scrubbed across a long sequence; the entries are cheap
// to rebuild.
const std::size_t kMaxCachedMetadataFrames = 256;
// How many render contexts' answers a node keeps at once, least recently used dropped first.
const std::size_t kMaxCachedMetadataContexts = 8;
} // anonymous namespace

ImageMetadata
NativeEffectBase::getInputEffectMetadata(const EffectInstancePtr& connected,
                                         double time,
                                         ViewIdx view)
{
    return getEffectOutputMetadata(connected, time, view);
}

ImageMetadata
NativeEffectBase::getUpstreamMetadata(double time,
                                      ViewIdx view) const
{
    const int nInputs = getNInputs();

    for (int i = 0; i < nInputs; ++i) {
        if (isInputMask(i)) {
            continue;
        }
        EffectInstancePtr input = getInput(i);
        if (input) {
            return getInputEffectMetadata(input, time, view);
        }
    }

    return ImageMetadata();
}

ImageMetadata
NativeEffectBase::getOutputMetadata(double time,
                                    ViewIdx view)
{
    const MetadataKey key(time, view.value());
    // The hash covers this node's knobs and everything upstream of it, and an edit only marks it
    // dirty: reading it recomputes it, so a cache filled under another hash is stale. Under a
    // render context the node reads, the context's key is folded in, so an answer derived under one
    // context is never served under another.
    const NodePtr node = getNode();
    const RenderContextPtr context = node ? getCurrentRestrictedRenderContext() : RenderContextPtr();
    const U64 contextKey = context ? context->hash() : 0;
    const U64 nodeHash = node ? node->getHashValue() : 0;
    const U64 hash = node ? mixRenderContextKey(nodeHash, contextKey) : 0;
    U64 generation;
    std::list<MetadataCacheEntry> dropped;

    {
        std::lock_guard<std::mutex> locker(_metadataCacheMutex);
        if (nodeHash != _metadataCacheHash) {
            dropped.swap(_metadataCache);
            ++_metadataGeneration;
            _metadataCacheHash = nodeHash;
        } else {
            for (std::list<MetadataCacheEntry>::iterator entry = _metadataCache.begin(); entry != _metadataCache.end(); ++entry) {
                if (entry->mixedHash != hash) {
                    continue;
                }
                _metadataCache.splice(_metadataCache.begin(), _metadataCache, entry);
                std::map<MetadataKey, ImageMetadata>::const_iterator it = entry->frames.find(key);
                if (it != entry->frames.end()) {
                    return it->second;
                }
                break;
            }
        }
        generation = _metadataGeneration;
    }

    // Derived with the lock released: it asks upstream nodes, which take their own locks.
    const CleanHashSnapshot clean(node, context);
    const bool outerProvisional = derivingProvisionalMetadata;
    derivingProvisionalMetadata = false;
    ImageMetadata derived = deriveOutputMetadata(time, view);
    const bool provisional = derivingProvisionalMetadata;
    // A provisional answer upstream makes the caller's answer, derived from it, provisional too.
    derivingProvisionalMetadata = outerProvisional || provisional;
    const bool storable = !provisional && clean.allowsStoreUnder(hash);

    {
        std::lock_guard<std::mutex> locker(_metadataCacheMutex);
        // An invalidation that raced the derivation above must not be undone by storing a
        // result that may predate it.
        if (storable && (generation == _metadataGeneration)) {
            if (_metadataCache.empty() || (_metadataCache.front().mixedHash != hash)) {
                std::list<MetadataCacheEntry>::iterator found = _metadataCache.begin();
                while ((found != _metadataCache.end()) && (found->mixedHash != hash)) {
                    ++found;
                }
                if (found != _metadataCache.end()) {
                    _metadataCache.splice(_metadataCache.begin(), _metadataCache, found);
                } else {
                    MetadataCacheEntry fresh;
                    fresh.mixedHash = hash;
                    _metadataCache.push_front(fresh);
                    if (_metadataCache.size() > kMaxCachedMetadataContexts) {
                        dropped.splice(dropped.end(), _metadataCache, --_metadataCache.end());
                    }
                }
            }
            std::map<MetadataKey, ImageMetadata>& frames = _metadataCache.front().frames;
            if (frames.size() >= kMaxCachedMetadataFrames) {
                frames.clear();
            }
            frames[key] = derived;
        }
    }

    return derived;
}

ImageMetadata
NativeEffectBase::deriveOutputMetadata(double time,
                                       ViewIdx view)
{
    return getUpstreamMetadata(time, view);
}

void
NativeEffectBase::markOutputMetadataProvisional()
{
    derivingProvisionalMetadata = true;
}

void
NativeEffectBase::invalidateOutputMetadata()
{
    dropCachedOutputMetadata();

    // The metadata can change here under an unchanged hash, which is all the readers and the
    // caches downstream otherwise follow.
    NodePtr node = getNode();
    if (node) {
        node->onMetadataChangedUnderSameHash();
    }
}

void
NativeEffectBase::dropCachedOutputMetadata()
{
    std::list<MetadataCacheEntry> dropped;

    {
        std::lock_guard<std::mutex> locker(_metadataCacheMutex);
        dropped.swap(_metadataCache);
        ++_metadataGeneration;
    }
}

void
NativeEffectBase::onNodeHashChanged(U64 hash)
{
    OutputEffectInstance::onNodeHashChanged(hash);

    // getOutputMetadata() already turns away a cache filled under another hash; this releases it
    // early. Taking no lock but the cache's keeps this safe against a render thread deriving
    // metadata downstream to upstream. The readers were told by the call above.
    dropCachedOutputMetadata();
}

void
NativeEffectBase::onCurrentFrameMetadataChanged(const NodeMetadata& metadata)
{
    OutputEffectInstance::onCurrentFrameMetadataChanged(metadata);

    // Project-level changes (format, frame rate) reach a node here. They move the node's hash too,
    // through the project digest, so a revision move would only keep a restored state from
    // finding its renders again.
    dropCachedOutputMetadata();
    NodePtr node = getNode();
    if (node) {
        node->onMetadataMayHaveChanged();
    }
}

DataKindEnum
NativeEffectBase::resolveOutputDataKind(bool* isAmbiguous) const
{
    NodePtr node = getNode();

    if (!node) {
        if (isAmbiguous) {
            *isAmbiguous = false;
        }

        return eDataKindPolymorphic;
    }

    return node->resolveStructuralOutputDataKind(isAmbiguous);
}

void
NativeEffectBase::addAcceptedComponents(int /*inputNb*/,
                                        std::list<ImageLayerDesc>* comps)
{
    comps->push_back(ImageLayerDesc::getRGBComponents());
    comps->push_back(ImageLayerDesc::getRGBAComponents());
    comps->push_back(ImageLayerDesc::getAlphaComponents());
}

void
NativeEffectBase::addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const
{
    depths->push_back(eImageBitDepthByte);
    depths->push_back(eImageBitDepthShort);
    depths->push_back(eImageBitDepthFloat);
}

void
NativeEffectBase::makeDeepScanlineChunks(const RectI& bounds,
                                         std::vector<RectI>* chunks)
{
    chunks->clear();

    if (bounds.isNull()) {
        return;
    }

    const int height = bounds.height();
    // More chunks than threads so that pixels whose sample counts differ wildly (a volumetric
    // patch in one corner) do not leave most threads idle waiting on one long chunk.
    const int maxChunks = std::max(1, QThreadPool::globalInstance()->maxThreadCount()) * 4;
    const int numChunks = std::min(height, maxChunks);
    const int rowsPerChunk = (height + numChunks - 1) / numChunks;

    for (int y = bounds.y1; y < bounds.y2; y += rowsPerChunk) {
        chunks->push_back(RectI(bounds.x1, y, bounds.x2, std::min(y + rowsPerChunk, bounds.y2)));
    }
}

bool
NativeEffectBase::forEachDeepChunk(const std::vector<RectI>& chunks,
                                   const DeepChunkFunc& body)
{
    QThread* const callingThread = QThread::currentThread();
    const FrameRenderContext* const frameContext = AppTLS::currentFrameContext();
    const FrameArgsOverlayPtr frameArgsHead = FrameArgsOverlay::currentHead();
    const IsolatedJob* const job = IsolatedJob::current();
    const bool scheduledTask = AppTLS::isRunningScheduledTask();
    RenderCancellation cancel(this);
    std::atomic<int> chunksRun(0);

    const std::function<void(int)> runChunk = [&](int i) {
        AppTLS::SpawnedThreadScope spawnedThreadTLS(callingThread, frameContext, frameArgsHead, job, AppTLS::eSpawnKindHostFrameThreading, scheduledTask);

        if (!aborted()) {
            body(chunks[i]);
            ++chunksRun;
        }
    };
    parallelForCancellable((int)chunks.size(), appPTR->getNCPUsAvailableForEffect(), cancel, runChunk);

    return chunksRun.load() == (int)chunks.size();
}

StatusEnum
NativeEffectBase::renderDeepTwoPass(const DeepRenderActionArgs& args,
                                    const std::vector<std::string>& channelNames,
                                    int alphaChannelIndex,
                                    const DeepSampleCountFunc& countSamples,
                                    const DeepFillSamplesFunc& fillSamples,
                                    bool resultIsTidy)
{
    const DeepImagePtr& out = args.outputDeepImage;

    if (!out || !countSamples || !fillSamples) {
        return eStatusFailed;
    }
    if (channelNames.empty() || (alphaChannelIndex < 0) || (alphaChannelIndex >= (int)channelNames.size())) {
        return eStatusFailed;
    }

    const RectI bounds = out->getBounds();
    if (bounds.isNull()) {
        return eStatusOK;
    }

    std::vector<RectI> chunks;
    makeDeepScanlineChunks(bounds, &chunks);

    SampleTable& table = out->getSampleTableForWriting();

    // Pass 1: per-pixel sample counts. Distinct pixels are distinct elements of the count
    // vector, so threads never collide, and nothing is allocated.
    const bool counted = forEachDeepChunk(chunks, [&](const RectI& chunk) {
        forEachPixelOfChunk(bounds, chunk, [&](int x, int y, std::size_t pixelIndex) {
            table.setCount(pixelIndex, countSamples(x, y));
        });
    });
    if (!counted) {
        return eStatusFailed;
    }

    // The single allocation the whole render gets: offsets first, then one contiguous buffer per
    // channel sized to the total the offsets add up to.
    table.recomputeOffsets();

    const std::size_t totalSampleCount = (std::size_t)table.getTotalSampleCount();
    float* const zData = allocateDeepChannel(out, "Z", totalSampleCount);
    float* const zBackData = allocateDeepChannel(out, "ZBack", totalSampleCount);
    std::vector<float*> channelData(channelNames.size());
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        channelData[c] = allocateDeepChannel(out, channelNames[c], totalSampleCount);
    }

    // Pass 2: fill. Every view points straight into the buffers allocated just above, at the
    // offset the prefix sum gave that pixel, so no sample is ever copied or reallocated.
    const bool filled = forEachDeepChunk(chunks, [&](const RectI& chunk) {
        std::vector<float*> pixelChannels(channelNames.size());

        forEachPixelOfChunk(bounds, chunk, [&](int x, int y, std::size_t pixelIndex) {
            const U32 count = table.getCount(pixelIndex);

            if (count == 0) {
                return;
            }

            const U64 offset = table.getOffset(pixelIndex);
            for (std::size_t c = 0; c < pixelChannels.size(); ++c) {
                pixelChannels[c] = channelData[c] + offset;
            }

            MutableDeepPixelView view;
            view.z = zData + offset;
            view.zback = zBackData + offset;
            view.channels = pixelChannels.data();
            view.numChannels = (int)pixelChannels.size();
            view.alphaChannelIndex = alphaChannelIndex;
            view.numSamples = (int)count;

            fillSamples(x, y, view);
        });
    });
    if (!filled) {
        return eStatusFailed;
    }

    out->setTidy(resultIsTidy);

    return eStatusOK;
} // NativeEffectBase::renderDeepTwoPass

StatusEnum
NativeEffectBase::copyDeepInputOverOutputBounds(const DeepRenderActionArgs& args,
                                                const DeepImagePtr& input,
                                                const std::vector<std::string>& dropNames,
                                                const std::vector<std::string>& extraNames)
{
    std::vector<std::string> copyNames;
    std::vector<const float*> inputChannels;
    int alphaChannelIndex = -1;
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = input->getChannels().begin(); it != input->getChannels().end(); ++it) {
        if (isDepthChannelName(it->first) || (std::find(dropNames.begin(), dropNames.end(), it->first) != dropNames.end())) {
            continue;
        }
        if (it->first == "A") {
            alphaChannelIndex = (int)copyNames.size();
        }
        copyNames.push_back(it->first);
        inputChannels.push_back(it->second.data());
    }
    for (std::size_t c = 0; c < extraNames.size(); ++c) {
        if (!isDepthChannelName(extraNames[c]) && (std::find(copyNames.begin(), copyNames.end(), extraNames[c]) == copyNames.end())) {
            copyNames.push_back(extraNames[c]);
        }
    }
    // Only the views handed to the fill pass carry this, and the copy reads nothing through
    // it, so an input with no alpha at all still has a well-formed index to report.
    const int copyAlphaChannelIndex = std::max(0, alphaChannelIndex);

    const DeepChannelBuffer* const inputZ = input->getChannel("Z");
    const DeepChannelBuffer* const inputZBack = input->getChannel("ZBack");
    const float* const inputZData = inputZ ? inputZ->data() : nullptr;
    const float* const inputZBackData = inputZBack ? inputZBack->data() : nullptr;
    const RectI& inputBounds = input->getBounds();
    const SampleTable& inputTable = input->getSampleTable();
    const std::size_t inputRowWidth = (std::size_t)inputBounds.width();
    const auto inputPixelIndex = [&inputBounds, inputRowWidth](int x, int y) -> std::size_t {
        return ((std::size_t)(y - inputBounds.y1) * inputRowWidth) + (std::size_t)(x - inputBounds.x1);
    };

    return renderDeepTwoPass(args, copyNames, copyAlphaChannelIndex, [&](int x, int y) -> U32 {
        if (!inputZData || !inputBounds.contains(x, y)) {
            return 0;
        }

        return inputTable.getCount(inputPixelIndex(x, y)); }, [&](int x, int y, const MutableDeepPixelView& dst) {
        const U64 offset = inputTable.getOffset(inputPixelIndex(x, y));

        for (int s = 0; s < dst.numSamples; ++s) {
            dst.z[s] = inputZData[offset + s];
            dst.zback[s] = inputZBackData ? inputZBackData[offset + s] : dst.z[s];
        }
        for (std::size_t c = 0; c < inputChannels.size(); ++c) {
            for (int s = 0; s < dst.numSamples; ++s) {
                dst.channels[c][s] = inputChannels[c][offset + s];
            }
        } }, input->isTidy());
}

StatusEnum
NativeEffectBase::renderDeepFromInput(const DeepRenderActionArgs& args,
                                      const DeepImagePtr& input,
                                      const std::vector<std::string>& channelsToWrite,
                                      int alphaChannelIndex,
                                      const DeepRewriteSamplesFunc& rewrite)
{
    const DeepImagePtr& out = args.outputDeepImage;

    if (!out || !input || !rewrite || channelsToWrite.empty()) {
        return eStatusFailed;
    }
    if ((alphaChannelIndex < -1) || (alphaChannelIndex >= (int)channelsToWrite.size())) {
        return eStatusFailed;
    }

    std::vector<std::string> inputChannelNames;
    std::vector<const float*> inputChannels;
    int inputAlphaChannelIndex = -1;
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = input->getChannels().begin(); it != input->getChannels().end(); ++it) {
        if (isDepthChannelName(it->first)) {
            continue;
        }
        if (it->first == "A") {
            inputAlphaChannelIndex = (int)inputChannelNames.size();
        }
        inputChannelNames.push_back(it->first);
        inputChannels.push_back(it->second.data());
    }
    const DeepChannelBuffer* const inputZ = input->getChannel("Z");
    const DeepChannelBuffer* const inputZBack = input->getChannel("ZBack");
    const float* const inputZData = inputZ ? inputZ->data() : nullptr;
    const float* const inputZBackData = inputZBack ? inputZBack->data() : nullptr;
    const RectI& inputBounds = input->getBounds();
    const SampleTable& inputTable = input->getSampleTable();
    const std::size_t inputRowWidth = (std::size_t)inputBounds.width();
    const auto inputPixelIndex = [&inputBounds, inputRowWidth](int x, int y) -> std::size_t {
        return ((std::size_t)(y - inputBounds.y1) * inputRowWidth) + (std::size_t)(x - inputBounds.x1);
    };

    if (!out->aliasContentsOf(*input)) {
        const StatusEnum copied = copyDeepInputOverOutputBounds(args, input, std::vector<std::string>(), channelsToWrite);
        if (copied != eStatusOK) {
            return copied;
        }
    }

    std::vector<float*> writeChannels(channelsToWrite.size());
    int zWriteIndex = -1;
    int zbackWriteIndex = -1;
    for (std::size_t c = 0; c < channelsToWrite.size(); ++c) {
        writeChannels[c] = out->getChannelForWriting(channelsToWrite[c]).dataForWriting();
        if (channelsToWrite[c] == "Z") {
            zWriteIndex = (int)c;
        } else if (channelsToWrite[c] == "ZBack") {
            zbackWriteIndex = (int)c;
        }
    }

    const RectI bounds = out->getBounds();
    if (bounds.isNull() || !inputZData) {
        return eStatusOK;
    }

    std::vector<RectI> chunks;
    makeDeepScanlineChunks(bounds, &chunks);

    const SampleTable& table = out->getSampleTable();

    const bool rewritten = forEachDeepChunk(chunks, [&](const RectI& chunk) {
        std::vector<const float*> inPixelChannels(inputChannels.size());
        std::vector<float*> outPixelChannels(writeChannels.size());

        forEachPixelOfChunk(bounds, chunk, [&](int x, int y, std::size_t pixelIndex) {
            const U32 count = table.getCount(pixelIndex);

            if (count == 0) {
                return;
            }

            // Either path gives a pixel samples only where the input has them, so (x, y) lies
            // within the input's bounds here; the two tables only differ on the copy path.
            const U64 offset = table.getOffset(pixelIndex);
            const U64 inputOffset = inputTable.getOffset(inputPixelIndex(x, y));
            for (std::size_t c = 0; c < inPixelChannels.size(); ++c) {
                inPixelChannels[c] = inputChannels[c] + inputOffset;
            }
            for (std::size_t c = 0; c < outPixelChannels.size(); ++c) {
                outPixelChannels[c] = writeChannels[c] + offset;
            }

            DeepPixelView in;
            in.z = inputZData + inputOffset;
            in.zback = inputZBackData ? (inputZBackData + inputOffset) : nullptr;
            in.channels = inPixelChannels.data();
            in.numChannels = (int)inPixelChannels.size();
            in.alphaChannelIndex = inputAlphaChannelIndex;
            in.numSamples = (int)count;

            MutableDeepPixelView outView;
            outView.z = (zWriteIndex >= 0) ? outPixelChannels[zWriteIndex] : nullptr;
            outView.zback = (zbackWriteIndex >= 0) ? outPixelChannels[zbackWriteIndex] : nullptr;
            outView.channels = outPixelChannels.data();
            outView.numChannels = (int)outPixelChannels.size();
            outView.alphaChannelIndex = alphaChannelIndex;
            outView.numSamples = (int)count;

            rewrite(x, y, in, outView);
        });
    });

    return rewritten ? eStatusOK : eStatusFailed;
} // NativeEffectBase::renderDeepFromInput

StatusEnum
NativeEffectBase::renderDeepReshapingChannels(const DeepRenderActionArgs& args,
                                              const DeepImagePtr& input,
                                              const std::vector<std::string>& drop,
                                              const std::vector<std::string>& addZero)
{
    const DeepImagePtr& out = args.outputDeepImage;

    if (!out || !input) {
        return eStatusFailed;
    }

    if (out->aliasContentsOf(*input)) {
        for (std::size_t c = 0; c < drop.size(); ++c) {
            if (!isDepthChannelName(drop[c])) {
                out->removeChannel(drop[c]);
            }
        }
    } else {
        const StatusEnum copied = copyDeepInputOverOutputBounds(args, input, drop, addZero);
        if (copied != eStatusOK) {
            return copied;
        }
    }

    for (std::size_t c = 0; c < addZero.size(); ++c) {
        if (!isDepthChannelName(addZero[c]) && !out->hasChannel(addZero[c])) {
            out->getChannelForWriting(addZero[c]);
        }
    }

    return eStatusOK;
}

namespace {
StatusEnum
finishGeometry(GeoDetailBuilder& builder,
               const std::function<StatusEnum(GeoDetailBuilder&, std::string*)>& build,
               GeoDetailConstPtr* outputDetail,
               std::string* errorMessage)
{
    std::string buildError;
    const StatusEnum st = build(builder, &buildError);

    if (st != eStatusOK) {
        if (errorMessage) {
            *errorMessage = buildError;
        }

        return st;
    }
    *outputDetail = std::make_shared<const GeoDetail>(builder.finish());

    return eStatusOK;
}
} // anonymous namespace

StatusEnum
NativeEffectBase::renderGeometryFromInput(const GeoRenderActionArgs& args,
                                          int inputNb,
                                          const GeoBuildFunc& mutate,
                                          GeoDetailConstPtr* outputDetail,
                                          std::string* errorMessage)
{
    assert(outputDetail);
    const GeoDetailConstPtr input = args.getInputDetail(inputNb);

    if (!input) {
        if (errorMessage) {
            *errorMessage = getScriptName_mt_safe() + ": no geometry on input " + getInputLabel(inputNb);
        }

        return eStatusFailed;
    }

    GeoDetailBuilder builder(*input);

    return finishGeometry(builder, mutate, outputDetail, errorMessage);
}

StatusEnum
NativeEffectBase::renderGeometryGenerator(const GeoBuildFunc& generate,
                                          GeoDetailConstPtr* outputDetail,
                                          std::string* errorMessage)
{
    assert(outputDetail);
    GeoDetailBuilder builder;

    return finishGeometry(builder, generate, outputDetail, errorMessage);
}

bool
NativeEffectBase::emitSceneLayer(const ScenePayload& upstream,
                                 const SceneLayerMemo::AuthorFunc& author,
                                 ScenePayload* output,
                                 std::string* errorMessage)
{
    return emitSceneLayer(upstream, SceneLayerReads(), author, output, errorMessage);
}

bool
NativeEffectBase::getSceneLayerKey(const SceneLayerReads& reads,
                                   SceneLayerMemo::Key* key,
                                   std::string* errorMessage)
{
    NodePtr node = getNode();
    AppInstancePtr app = getApp();

    if (!node || node->isBeingDestroyed() || !app || !app->getProject()) {
        if (errorMessage) {
            *errorMessage = "The node is being destroyed";
        }

        return false;
    }

    // The node's content hash would serve, but it also folds in the inputs' hashes, so an edit
    // upstream would re-author every layer below it instead of only where the stack changed.
    ContentHasher h;
    h.appendString(getPluginID());
    h.appendI64(getMajorVersion());
    h.appendI64(getMinorVersion());
    bool hasExpression = false;
    h.appendU64(node->getKnobsContentDigest(&hasExpression));
    // The knobs the content hash leaves to a namespace author the layer all the same.
    const std::map<std::string, U64> namespaces = node->getKnobsNamespaceDigests();
    h.appendU64(namespaces.size());
    for (std::map<std::string, U64>::const_iterator it = namespaces.begin(); it != namespaces.end(); ++it) {
        h.appendString(it->first);
        h.appendU64(it->second);
    }
    appendNodeContentHash(h);
    // Same reason as Node::computeContentHash(): an expression resolves names relative to the
    // node, so the same expression under another name can author something else.
    h.appendBool(hasExpression);
    if (hasExpression) {
        h.appendString(node->getFullyQualifiedName());
    }

    key->nodeDigest = h.finalize();
    app->getProject()->getFrameRange(&key->firstFrame, &key->lastFrame);
    key->framesPerSecond = app->getProject()->getProjectFrameRate();
    key->upAxis = app->getProject()->isProjectUpAxisZ() ? SceneMetadata::eUpAxisZ : SceneMetadata::eUpAxisY;
    key->metersPerUnit = app->getProject()->getProjectMetersPerUnit();
    key->materialsScope = app->getProject()->getProjectMaterialsScope();
    key->upstreamRead = reads.upstream;
    key->factsDigest = reads.factsDigest;
    key->readsFrameRange = reads.frameRange;

    return true;
} // NativeEffectBase::getSceneLayerKey

bool
NativeEffectBase::emitSceneLayer(const ScenePayload& upstream,
                                 const SceneLayerReads& reads,
                                 const SceneLayerMemo::AuthorFunc& author,
                                 ScenePayload* output,
                                 std::string* errorMessage)
{
    SceneLayerMemo::Key key;

    if (!getSceneLayerKey(reads, &key, errorMessage)) {
        return false;
    }

    // Values read before an edit that landed ahead of key would be memoized under the edit's key.
    // The fields reads sets are the caller's own and need not match the pre-read key's.
    bool valuesPredateKey = false;
    if (reads.valuesRead) {
        SceneLayerMemo::Key readUnder = reads.valuesReadUnder;
        readUnder.upstreamRead = key.upstreamRead;
        readUnder.factsDigest = key.factsDigest;
        readUnder.readsFrameRange = key.readsFrameRange;
        valuesPredateKey = (readUnder != key);
    }
    const SceneLayerMemo::KeyCheckFunc keyStillValid = [this, reads, valuesPredateKey](const SceneLayerMemo::Key& authoredUnder) {
        SceneLayerMemo::Key now;

        return !valuesPredateKey && getSceneLayerKey(reads, &now, 0) && (now == authoredUnder);
    };

    _sceneLayerMemo.setOwner(getNode());
    _sceneLayerMemo.setLineage(reads.lineage);

    return _sceneLayerMemo.produce(key, upstream, getScriptName_mt_safe(), author, output, errorMessage, keyStillValid);
}

void
NativeEffectBase::invalidateSceneLayer()
{
    _sceneLayerMemo.invalidate();
}

U64
NativeEffectBase::getSceneLayerAuthorCount() const
{
    return _sceneLayerMemo.getAuthorCount();
}

NATRON_NAMESPACE_EXIT
