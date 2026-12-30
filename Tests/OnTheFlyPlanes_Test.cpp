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

#include "Global/Macros.h"

#include <atomic>
#include <exception>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QElapsedTimer>
#include <QString>
#include <QStringList>
#include <QThread>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "RenderBothWays.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageKey.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#define kTestPluginIDOnTheFlyPlanes "test.natron.built-in.OnTheFlyPlanes"

NATRON_NAMESPACE_USING

namespace {

const int kSize = 128;

// Every value the effect writes is >= 0, so this marks a pixel a render left before writing it.
const float kUnwritten = -1.f;

// Far beyond any render here, so it only ends a test that would otherwise hang.
const qint64 kLatchTimeoutMs = 60000;

ImageLayerDesc
makeUVLayer(const std::string& layerID)
{
    std::vector<std::string> channels;
    channels.push_back("U");
    channels.push_back("V");

    return ImageLayerDesc(layerID, channels);
}

const ImageLayerDesc&
requestedPlane()
{
    static const ImageLayerDesc layer = makeUVLayer("aOnTheFlyRequested");

    return layer;
}

const ImageLayerDesc&
extraPlane()
{
    static const ImageLayerDesc layer = makeUVLayer("zOnTheFlyExtra");

    return layer;
}

int
planeIndex(const ImageLayerDesc& layer)
{
    if (layer.getLayerID() == requestedPlane().getLayerID()) {
        return 0;
    }
    if (layer.getLayerID() == extraPlane().getLayerID()) {
        return 1;
    }

    return -1;
}

// Distinct per pixel, plane and channel, and exact in float, so a pixel from the wrong place, plane or render shows.
float
expectedValue(int x,
              int y,
              int plane,
              int channel)
{
    return (float)(x + kSize * y) + 0.25f * (float)plane + 0.5f * (float)channel;
}

struct RenderControl {
    // Render calls wait in render() until this many are in it at once; 0 lets them run straight away.
    std::atomic<int> latchTarget { 0 };
    std::atomic<int> inFlight { 0 };
    std::atomic<int> entered { 0 };
    std::atomic<bool> released { false };
    std::atomic<bool> latchTimedOut { false };
    std::atomic<int> rowDelayUs { 0 };
    std::atomic<int> rowsWritten { 0 };
    std::atomic<int> extraAllocationFailures { 0 };

    void reset()
    {
        latchTarget = 0;
        entered = 0;
        released = false;
        latchTimedOut = false;
        rowDelayUs = 0;
        rowsWritten = 0;
        extraAllocationFailures = 0;
    }
};

RenderControl&
control()
{
    static RenderControl c;

    return c;
}

bool
waitUntil(const std::function<bool()>& condition,
          qint64 timeoutMs)
{
    QElapsedTimer timer;

    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QThread::usleep(200);
    }

    return true;
}

/**
 * @brief A tiled source that produces two planes but, when a render asks for the first one only, also writes the second
 * through allocateImageLayerAndSetInThreadLocalStorage(), as a plug-in that can only render both at once does. Each
 * render call fills its tile with kUnwritten, then writes it row by row, stopping as soon as its render is aborted.
 **/
class OnTheFlyPlanesTestEffect
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new OnTheFlyPlanesTestEffect(n);
    }

    explicit OnTheFlyPlanesTestEffect(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool producesMetadataLayerImplicitly() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool supportsTiles() const OVERRIDE FINAL
    {
        return true;
    }

    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        // Not eRenderSafetyFullySafeFrame: host frame threading would run one request's rectangles at once, and the
        // latch would count them as two requests.
        return eRenderSafetyFullySafe;
    }

    virtual bool shouldCacheOutput(bool /*isFrameVaryingOrAnimated*/,
                                   double /*time*/,
                                   ViewIdx /*view*/,
                                   int /*visitsCount*/) const OVERRIDE FINAL
    {
        return true;
    }

    virtual StatusEnum getRegionOfDefinition(U64 /*hash*/,
                                             double /*time*/,
                                             const RenderScale& /*scale*/,
                                             ViewIdx /*view*/,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        rod->x1 = 0.;
        rod->y1 = 0.;
        rod->x2 = kSize;
        rod->y2 = kSize;

        return eStatusOK;
    }

    virtual void addAcceptedComponents(int /*inputNb*/,
                                       std::list<ImageLayerDesc>* comps) OVERRIDE FINAL
    {
        comps->push_back(ImageLayerDesc::getRGBAComponents());
        // A two-channel plane maps to the closest accepted layout; without this one it becomes a four-channel image.
        comps->push_back(ImageLayerDesc::getXYComponents());
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL
    {
        depths->push_back(eImageBitDepthFloat);
    }

private:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindImage, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDOnTheFlyPlanes,
        .label = "Test On The Fly Planes",
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb) OVERRIDE FINAL
    {
        // Both are produced, so that the extra plane can be requested later and served from the cache.
        std::list<ImageLayerDesc>& produced = (*comps)[-1];
        produced.push_back(requestedPlane());
        produced.push_back(extraPlane());
        (*comps)[0];

        *passThroughTime = time;
        *passThroughView = view;
        *passThroughInputNb = -1;
    }

    void waitAtLatch()
    {
        RenderControl& ctl = control();
        const int target = ctl.latchTarget.load();

        if ((target <= 0) || ctl.released.load()) {
            return;
        }
        QElapsedTimer timer;
        timer.start();
        while (!ctl.released.load() && !aborted()) {
            if (ctl.inFlight.load() >= target) {
                ctl.released = true;
                break;
            }
            if (timer.elapsed() > kLatchTimeoutMs) {
                ctl.latchTimedOut = true;
                ctl.released = true;
                break;
            }
            QThread::usleep(100);
        }
    }

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        struct InFlight {
            InFlight()
            {
                ++control().inFlight;
                ++control().entered;
            }

            ~InFlight() { --control().inFlight; }
        } inFlight;

        waitAtLatch();

        std::vector<std::pair<int, ImagePtr>> planes;
        bool hasExtra = false;
        for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
            const int plane = planeIndex(it->first);
            if (plane < 0) {
                return eStatusFailed;
            }
            hasExtra = hasExtra || (plane == 1);
            planes.push_back(std::make_pair(plane, it->second));
        }
        if (!hasExtra) {
            const ImagePtr extra = allocateImageLayerAndSetInThreadLocalStorage(extraPlane());
            if (!extra) {
                ++control().extraAllocationFailures;

                return eStatusFailed;
            }
            planes.push_back(std::make_pair(1, extra));
        }
        for (std::size_t i = 0; i < planes.size(); ++i) {
            const ImagePtr& image = planes[i].second;
            if (!image || (image->getBitDepth() != eImageBitDepthFloat) || (image->getComponentsCount() != 2) || !image->getBounds().contains(args.roi)) {
                return eStatusFailed;
            }
        }

        for (std::size_t i = 0; i < planes.size(); ++i) {
            Image::WriteAccess access(planes[i].second.get());
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    float* pixel = (float*)access.pixelAt(x, y);
                    if (!pixel) {
                        return eStatusFailed;
                    }
                    pixel[0] = kUnwritten;
                    pixel[1] = kUnwritten;
                }
            }
        }

        for (int y = args.roi.y1; y < args.roi.y2; ++y) {
            if (aborted()) {
                return eStatusOK;
            }
            for (std::size_t i = 0; i < planes.size(); ++i) {
                Image::WriteAccess access(planes[i].second.get());
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    float* pixel = (float*)access.pixelAt(x, y);
                    pixel[0] = expectedValue(x, y, planes[i].first, 0);
                    pixel[1] = expectedValue(x, y, planes[i].first, 1);
                }
            }
            ++control().rowsWritten;
            const int delayUs = control().rowDelayUs.load();
            if (delayUs > 0) {
                QThread::usleep(delayUs);
            }
        }

        return eStatusOK;
    }
};

template <typename Effect>
void
registerTestEffect()
{
    EffectInstancePtr node(Effect::BuildEffect(NodePtr()));
    std::map<std::string, void (*)()> functions;

    functions.insert(std::make_pair("BuildEffect", (void (*)())&Effect::BuildEffect));
    LibraryBinary* binary = new LibraryBinary(functions);

    std::list<std::string> grouping;
    node->getPluginGrouping(&grouping);
    QStringList qgrouping;
    for (std::list<std::string>::iterator it = grouping.begin(); it != grouping.end(); ++it) {
        qgrouping.push_back(QString::fromUtf8(it->c_str()));
    }

    Plugin* p = appPTR->registerPlugin(QString(), qgrouping, QString::fromUtf8(node->getPluginID().c_str()), QString::fromUtf8(node->getPluginLabel().c_str()),
                                       QString::fromUtf8(""), QStringList(), node->isReader(), node->isWriter(), binary, node->renderThreadSafety() == eRenderSafetyUnsafe, node->getMajorVersion(), node->getMinorVersion(), false);
    p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(p->getPluginLabel()));
    p->setOpenGLRenderSupport(node->supportsOpenGLRender());
}

void
registerOnTheFlyPlanesOnce()
{
    static std::once_flag once;

    std::call_once(once, []() { registerTestEffect<OnTheFlyPlanesTestEffect>(); });
}

std::string
rectText(const RectI& r)
{
    std::ostringstream s;

    s << "(" << r.x1 << "," << r.y1 << ")-(" << r.x2 << "," << r.y2 << ")";

    return s.str();
}

// One renderRoI() of the requested plane alone, on the calling thread, as a direct pull through the cache.
struct DirectRender {
    NodePtr node;
    RectI roi;
    AbortableRenderInfoPtr abortInfo;
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
    std::string error;
    std::map<ImageLayerDesc, ImagePtr> planes;
    U64 nodeHash = 0;
    bool hashKnown = false;

    DirectRender(const NodePtr& node_,
                 const RectI& roi_,
                 bool canAbort)
        : node(node_)
        , roi(roi_)
        , abortInfo(AbortableRenderInfo::create(canAbort, 0))
    {
    }

    void run()
    {
        const double time = 1.;
        ParallelRenderArgsSetter frameArgs(time,
                                           ViewIdx(0),
                                           true /*isRenderUserInteraction*/,
                                           false /*isSequential*/,
                                           abortInfo,
                                           node,
                                           0 /*textureIndex*/,
                                           node->getApp()->getTimeLine().get(),
                                           NodePtr(),
                                           false /*isAnalysis*/,
                                           false /*draftMode*/,
                                           RenderStatsPtr());
        const EffectInstancePtr effect = node->getEffectInstance();
        const RectD window = roi.toCanonical_noClipping(0, effect->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
        std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
        if (EffectInstance::computeRequestPass(time, ViewIdx(0), 0 /*mipmapLevel*/, window, node, *request) == eStatusFailed) {
            error = "request pass failed";

            return;
        }
        frameArgs.updateNodesRequest(*request);
        const FrameRequestMap::const_iterator found = request->find(NodeCtxKey(node, 0));
        if (found != request->end()) {
            nodeHash = found->second->nodeHash;
            hashKnown = true;
        }

        EffectInstance::RenderRoIArgs args(time,
                                           RenderScale::fromMipmapLevel(0),
                                           0 /*mipmapLevel*/,
                                           ViewIdx(0),
                                           false /*byPassCache*/,
                                           roi,
                                           RectD(),
                                           std::list<ImageLayerDesc>(1, requestedPlane()),
                                           eImageBitDepthFloat,
                                           false /*calledFromGetImage*/,
                                           0 /*caller*/,
                                           eStorageModeRAM,
                                           time);
        try {
            code = effect->renderRoI(args, &planes);
        } catch (const std::exception& e) {
            error = std::string("renderRoI threw: ") + e.what();
        }
    }
};

} // namespace

class OnTheFlyPlanesTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        registerOnTheFlyPlanesOnce();
        getApp()->getProject()->reset(false, true);
        control().reset();
        appPTR->clearAllCaches();
    }

    virtual void TearDown() OVERRIDE
    {
        control().reset();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
        BaseTest::TearDown();
    }

    NodePtr createSource()
    {
        return createNode(QString::fromUtf8(kTestPluginIDOnTheFlyPlanes));
    }

    // A cache clear keeps every entry something still holds; removing the node's images takes them out whoever holds them.
    void clearCaches(const NodePtr& node)
    {
        appPTR->clearAllCaches();
        node->removeAllImagesFromCache(true);
    }

    // Every entry the node cache holds for layer under the key render cached its output under.
    std::list<ImagePtr> cachedEntries(const DirectRender& render,
                                      const ImageLayerDesc& layer)
    {
        std::list<ImagePtr> found;

        if (!render.hashKnown) {
            ADD_FAILURE() << "the request pass does not reach the node";

            return found;
        }
        const EffectInstancePtr effect = render.node->getEffectInstance();
        const ImageKey key = effect->outputCacheKey(render.nodeHash, effect->isFrameVaryingOrAnimated_Recursive(), 1., ViewIdx(0), false /*draft*/, 0);
        key.forEachServingKey(0, 0, layer, eImageBitDepthFloat, [&found](const ImageKey& candidate) {
            std::list<ImagePtr> images;
            if (!appPTR->peekImage(candidate, &images) || images.empty()) {
                return false;
            }
            found = images;

            return true;
        });

        return found;
    }

    void expectNothingCached(const DirectRender& render)
    {
        ASSERT_TRUE(cachedEntries(render, requestedPlane()).empty()) << "the requested plane is still cached after the clear";
        ASSERT_TRUE(cachedEntries(render, extraPlane()).empty()) << "the extra plane is still cached after the clear";
    }

    void expectPlanePixels(const ImagePtr& image,
                           int plane,
                           const RectI& rect,
                           const std::string& what)
    {
        ASSERT_TRUE(bool(image)) << what;
        ASSERT_TRUE(image->getBounds().contains(rect)) << what << ": bounds " << rectText(image->getBounds()) << " miss " << rectText(rect);
        Image::ReadAccess access = image->getReadRights();
        int mismatches = 0;
        std::string first;
        for (int y = rect.y1; y < rect.y2; ++y) {
            for (int x = rect.x1; x < rect.x2; ++x) {
                const float* pixel = (const float*)access.pixelAt(x, y);
                for (int c = 0; c < 2; ++c) {
                    if (!pixel || (pixel[c] != expectedValue(x, y, plane, c))) {
                        if (mismatches == 0) {
                            std::ostringstream s;
                            s << "(" << x << "," << y << ") channel " << c << ": " << (pixel ? pixel[c] : kUnwritten);
                            first = s.str();
                        }
                        ++mismatches;
                    }
                }
            }
        }
        EXPECT_EQ(0, mismatches) << what << ", first at " << first;
    }

    void expectReturnedPlane(const DirectRender& render,
                             const std::string& what)
    {
        ASSERT_EQ(1u, render.planes.size()) << what;
        EXPECT_EQ(0, planeIndex(render.planes.begin()->first)) << what;
        expectPlanePixels(render.planes.begin()->second, 0, render.roi, what);
    }

    void expectRendered(const ImagePtr& entry,
                        const RectI& rect,
                        const std::string& what)
    {
        ASSERT_TRUE(bool(entry)) << what;
        ASSERT_TRUE(entry->usesBitMap()) << what;
        ASSERT_TRUE(entry->getBounds().contains(rect)) << what << ": bounds " << rectText(entry->getBounds()) << " miss " << rectText(rect);
        std::list<RectI> rest;
        entry->getRestToRender(rect, rest);
        EXPECT_TRUE(rest.empty()) << what << ": " << rectText(rest.empty() ? RectI() : rest.front()) << " of " << rectText(rect)
                                  << " is not marked rendered";
    }

    // Each pixel the entry marks rendered holds what the effect writes there; with unmarked, no pixel of it is marked.
    void expectMarksHoldRenderedPixels(const ImagePtr& entry,
                                       int plane,
                                       const RectI* unmarked,
                                       const std::string& what)
    {
        ASSERT_TRUE(bool(entry)) << what;
        ASSERT_TRUE(entry->usesBitMap()) << what;
        const RectI bounds = entry->getBounds();
        Image::ReadAccess access = entry->getReadRights();
        int wrong = 0;
        int markedOutside = 0;
        std::string firstWrong;
        std::string firstMarked;
        for (int y = bounds.y1; y < bounds.y2; ++y) {
            for (int x = bounds.x1; x < bounds.x2; ++x) {
                const char* mark = access.bitmapAt(x, y);
                if (!mark || !*mark) {
                    continue;
                }
                if (unmarked && unmarked->contains(x, y)) {
                    if (markedOutside == 0) {
                        firstMarked = "(" + std::to_string(x) + "," + std::to_string(y) + ")";
                    }
                    ++markedOutside;
                }
                const float* pixel = (const float*)access.pixelAt(x, y);
                for (int c = 0; c < 2; ++c) {
                    if (!pixel || (pixel[c] != expectedValue(x, y, plane, c))) {
                        if (wrong == 0) {
                            std::ostringstream s;
                            s << "(" << x << "," << y << ") channel " << c << ": " << (pixel ? pixel[c] : kUnwritten);
                            firstWrong = s.str();
                        }
                        ++wrong;
                    }
                }
            }
        }
        EXPECT_EQ(0, wrong) << what << ": marked rendered with wrong pixels, first at " << firstWrong;
        EXPECT_EQ(0, markedOutside) << what << ": marked rendered where no render finished, first at " << firstMarked;
    }

    ImagePtr extraEntry(const DirectRender& render,
                        const std::string& what)
    {
        const std::list<ImagePtr> entries = cachedEntries(render, extraPlane());

        if (entries.empty()) {
            ADD_FAILURE() << what << ": the extra plane is not cached";

            return ImagePtr();
        }
        EXPECT_EQ(1u, entries.size()) << what;

        return entries.front();
    }

    std::string renderState() const
    {
        std::ostringstream s;

        s << "render() entered " << control().entered.load() << " times, " << control().inFlight.load() << " in it now, "
          << control().rowsWritten.load() << " rows written, latch " << (control().latchTimedOut.load() ? "timed out" : "did not time out");

        return s.str();
    }
};

// Two requests render overlapping parts of one image at once, both missing the cache when they start: the plane each
// writes on the fly ends up cached whole, with the pixels a single render writes.
TEST_F(OnTheFlyPlanesTest, OverlappingRendersCacheTheExtraPlaneWhole)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;

    const NodePtr source = createSource();
    ASSERT_TRUE(bool(source));
    const RectI roiA(0, 0, 80, 100);
    const RectI roiB(48, 24, kSize, kSize);

    for (int iteration = 0; iteration < 4; ++iteration) {
        SCOPED_TRACE("iteration " + std::to_string(iteration));
        clearCaches(source);
        control().reset();
        control().latchTarget = 2;

        DirectRender a(source, roiA, false);
        DirectRender b(source, roiB, false);
        std::thread threadA([&a]() { a.run(); });
        std::thread threadB([&b]() { b.run(); });
        threadA.join();
        threadB.join();
        ASSERT_EQ("", a.error);
        ASSERT_EQ("", b.error);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, a.code);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, b.code);
        EXPECT_EQ(0, control().extraAllocationFailures.load());
        EXPECT_FALSE(control().latchTimedOut.load()) << "the two requests never rendered at once: " << renderState();

        expectReturnedPlane(a, "request A");
        expectReturnedPlane(b, "request B");
        const ImagePtr extra = extraEntry(a, "after both");
        if (!extra) {
            continue;
        }
        expectRendered(extra, roiA, "extra plane over A");
        expectRendered(extra, roiB, "extra plane over B");
        expectMarksHoldRenderedPixels(extra, 1, NULL, "extra plane");
    }
}

// The request aborted partway caches nothing of the extra plane: what is cached of it is what the other request
// finished, and a later render of the aborted region completes it.
TEST_F(OnTheFlyPlanesTest, AnAbortedRenderCachesNoPartOfTheExtraPlane)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;

    const NodePtr source = createSource();
    ASSERT_TRUE(bool(source));
    const RectI roiA(0, 0, 80, kSize);
    const RectI roiB(48, 0, kSize, kSize);
    const RectI onlyB(roiA.x2, 0, kSize, kSize);
    const int rowsBoth = roiA.height() + roiB.height();

    for (int iteration = 0; iteration < 3; ++iteration) {
        SCOPED_TRACE("iteration " + std::to_string(iteration));
        clearCaches(source);
        control().reset();
        control().latchTarget = 2;
        control().rowDelayUs = 500;

        DirectRender a(source, roiA, true);
        DirectRender b(source, roiB, true);
        std::thread threadA([&a]() { a.run(); });
        std::thread threadB([&b]() { b.run(); });

        const bool latchOpened = waitUntil([]() { return control().released.load(); }, 2 * kLatchTimeoutMs);
        const bool together = latchOpened && !control().latchTimedOut.load();
        const bool writing = together && waitUntil([]() { return control().rowsWritten.load() >= 16; }, kLatchTimeoutMs);
        const std::string state = renderState();
        control().released = true;
        b.abortInfo->setAborted();
        threadA.join();
        threadB.join();
        ASSERT_TRUE(together) << "the two requests never rendered at once: " << state;
        ASSERT_TRUE(writing) << "the renders never got going: " << state;
        ASSERT_EQ("", a.error);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, a.code);
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, b.code);
        EXPECT_LT(control().rowsWritten.load(), rowsBoth) << "the aborted render finished its tile";

        expectReturnedPlane(a, "request A");
        const ImagePtr extra = extraEntry(a, "after the abort");
        if (extra) {
            expectRendered(extra, roiA, "extra plane over A");
            expectMarksHoldRenderedPixels(extra, 1, &onlyB, "extra plane after the abort");
        }

        control().reset();
        DirectRender again(source, roiB, false);
        again.run();
        ASSERT_EQ("", again.error);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, again.code);
        expectReturnedPlane(again, "B rendered again");
        const ImagePtr completed = extraEntry(again, "after B rendered again");
        if (completed) {
            expectRendered(completed, RectI(0, 0, kSize, kSize), "extra plane after B rendered again");
            expectMarksHoldRenderedPixels(completed, 1, NULL, "extra plane after B rendered again");
        }
    }
}

// The plane written on the fly is the one a later request for it gets, without another render call.
TEST_F(OnTheFlyPlanesTest, TheExtraPlaneIsServedFromTheCacheLater)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;

    const NodePtr source = createSource();
    ASSERT_TRUE(bool(source));
    const RectI window(0, 0, kSize, kSize);
    clearCaches(source);

    DirectRender first(source, window, false);
    first.run();
    ASSERT_EQ("", first.error);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, first.code);
    ASSERT_EQ(1, control().entered.load());
    EXPECT_EQ(0, control().extraAllocationFailures.load());
    expectReturnedPlane(first, "the requested plane");

    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(source, 1., ViewIdx(0), 0, window, std::list<ImageLayerDesc>(1, extraPlane()), &planes, &error, false /*byPassCache*/)) << error;
    EXPECT_EQ(1, control().entered.load()) << "the extra plane was rendered again";
    ASSERT_EQ(1u, planes.size());
    ASSERT_EQ((std::size_t)(2 * kSize * kSize), planes[0].pixels.size());
    int mismatches = 0;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            for (int c = 0; c < 2; ++c) {
                if (planes[0].pixels[2 * (x + kSize * y) + c] != expectedValue(x, y, 1, c)) {
                    ++mismatches;
                }
            }
        }
    }
    EXPECT_EQ(0, mismatches);
}
