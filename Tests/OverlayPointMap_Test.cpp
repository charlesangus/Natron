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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QStringList>
#include <QThreadPool>

#include "BaseTest.h"
#include "NativeParity.h"
#include "RenderBothWays.h"
#include "Tests/Native/SplineWarpTestCurves.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/MapInput.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Transform/CardProject25D.h"
#include "Engine/Nodes/Transform/CornerPin.h"
#include "Engine/Nodes/Transform/CornerPinKnobs.h"
#include "Engine/Nodes/Transform/Crop.h"
#include "Engine/Nodes/Transform/ICornerPin.h"
#include "Engine/Nodes/Transform/IDistort.h"
#include "Engine/Nodes/Transform/ITransform.h"
#include "Engine/Nodes/Transform/IWarp.h"
#include "Engine/Nodes/Transform/LensCorrect.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/Nodes/Transform/Mirror.h"
#include "Engine/Nodes/Transform/Position.h"
#include "Engine/Nodes/Transform/Reformat.h"
#include "Engine/Nodes/Transform/STMap.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/OverlayDrawListMap.h"
#include "Engine/OverlayMapFetch.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/OverlayTextureGrid.h"
#include "Engine/Plugin.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;
const int kWidth = 128;
const int kHeight = 96;
// Every fetch here renders a small image; a stuck one fails the test instead of hanging it.
const int kFetchTimeoutMs = 30000;

#define kTestPluginIDOverlayUV "net.natron.test.OverlayPointMapUV"
#define kTestPluginIDOverlayUVMasked "net.natron.test.OverlayPointMapUVMasked"
#define kTestPluginIDOverlayDot "net.natron.test.OverlayPointMapDot"
#define kTestPluginIDOverlayBlocking "net.natron.test.OverlayPointMapBlocking"

// The masked UV map has alpha 0 at canonical x below this, 1 from it on.
const double kUVMaskEdge = 40.;

// The STMap shift the UV test source encodes, in pixels.
const double kUVShift = 10.;

Point
pt(double x,
   double y)
{
    Point p;

    p.x = x;
    p.y = y;

    return p;
}

double
dist(const Point& a,
     const Point& b)
{
    return std::hypot(a.x - b.x, a.y - b.y);
}

// The pixel the format-wide dot source lights.
const int kFormatDotX = 40;
const int kFormatDotY = 30;

enum OverlayTestPattern {
    eOverlayTestPatternUV,
    eOverlayTestPatternUVMasked,
    eOverlayTestPatternDot,
    eOverlayTestPatternBlocking,
};

// The blocking pattern renders until its render is aborted, or for at most this long.
const std::chrono::seconds kBlockingRenderLimit(10);
std::atomic<bool> blockingRenderStarted(false);
std::atomic<bool> blockingRenderAborted(false);

constexpr const char*
overlayTestPluginID(OverlayTestPattern pattern)
{
    return (pattern == eOverlayTestPatternDot)     ? kTestPluginIDOverlayDot
        : (pattern == eOverlayTestPatternUVMasked) ? kTestPluginIDOverlayUVMasked
        : (pattern == eOverlayTestPatternBlocking) ? kTestPluginIDOverlayBlocking
                                                   : kTestPluginIDOverlayUV;
}

constexpr const char*
overlayTestPluginLabel(OverlayTestPattern pattern)
{
    return (pattern == eOverlayTestPatternDot)     ? "Test Overlay Dot"
        : (pattern == eOverlayTestPatternUVMasked) ? "Test Overlay UV Masked"
        : (pattern == eOverlayTestPatternBlocking) ? "Test Overlay Blocking"
                                                   : "Test Overlay UV";
}

/**
 * @brief An RGBA image over the 128 x 96 format, which is also its region of definition. The UV
 * pattern has U = (x - 10) / 128 and V = y / 96 at every canonical pixel centre (x, y): an STMap
 * reading it moves the Source 10 pixels right. The masked UV pattern has alpha 0 left of
 * kUVMaskEdge. The dot pattern is white at pixel (kFormatDotX, kFormatDotY) and transparent
 * black elsewhere, for nodes whose output follows the source's region rather than its format.
 **/
template <OverlayTestPattern Pattern>
class OverlayUVTestEffectT
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new OverlayUVTestEffectT(n);
    }

    explicit OverlayUVTestEffectT(NodePtr n)
        : NativeEffectBase(n)
    {
        setSupportsRenderScaleMaybe(eSupportsYes);
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL
    {
        depths->push_back(eImageBitDepthFloat);
    }

    virtual StatusEnum getRegionOfDefinition(U64 /*hash*/,
                                             double /*time*/,
                                             const RenderScale& /*scale*/,
                                             ViewIdx /*view*/,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        *rod = RectD(0., 0., kWidth, kHeight);

        return eStatusOK;
    }

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = overlayTestPluginID(Pattern),
        .label = overlayTestPluginLabel(Pattern),
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL
    {
    }

    virtual StatusEnum getPreferredMetadataAt(double /*time*/,
                                              ViewIdx /*view*/,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        metadata.setNComps(-1, 4);
        metadata.setBitDepth(-1, eImageBitDepthFloat);

        return eStatusOK;
    }

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if (Pattern == eOverlayTestPatternBlocking) {
            blockingRenderStarted = true;
            const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + kBlockingRenderLimit;
            while (!aborted() && (std::chrono::steady_clock::now() < deadline)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (aborted()) {
                blockingRenderAborted = true;
            }

            return eStatusOK;
        }
        const int step = 1 << args.mappedScale.toMipmapLevel();

        for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
            const ImagePtr& image = it->second;
            if (!image) {
                continue;
            }
            if (image->getBitDepth() != eImageBitDepthFloat) {
                return eStatusFailed;
            }
            const int nComps = (int)image->getComponentsCount();
            Image::WriteAccess access(image.get());
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                const float v = (float)((y * step + 0.5 * step) / kHeight);
                const bool dotRow = (y * step <= kFormatDotY) && (kFormatDotY < (y + 1) * step);
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    float values[4] = { 0.f, 0.f, 0.f, 0.f };
                    if (Pattern == eOverlayTestPatternDot) {
                        const bool dotColumn = (x * step <= kFormatDotX) && (kFormatDotX < (x + 1) * step);
                        const float lit = (dotRow && dotColumn) ? 1.f : 0.f;
                        values[0] = values[1] = values[2] = values[3] = lit;
                    } else {
                        const float u = (float)((x * step + 0.5 * step - kUVShift) / kWidth);
                        const bool masked = (Pattern == eOverlayTestPatternUVMasked) && ((x * step + 0.5 * step) < kUVMaskEdge);
                        values[0] = u;
                        values[1] = v;
                        values[3] = masked ? 0.f : 1.f;
                    }
                    float* pixel = reinterpret_cast<float*>(access.pixelAt(x, y));
                    if (!pixel) {
                        return eStatusFailed;
                    }
                    for (int c = 0; c < nComps; ++c) {
                        pixel[c] = values[c];
                    }
                }
            }
        }

        return eStatusOK;
    }
};

typedef OverlayUVTestEffectT<eOverlayTestPatternUV> OverlayUVTestEffect;
typedef OverlayUVTestEffectT<eOverlayTestPatternUVMasked> OverlayUVMaskedTestEffect;
typedef OverlayUVTestEffectT<eOverlayTestPatternDot> OverlayDotTestEffect;
typedef OverlayUVTestEffectT<eOverlayTestPatternBlocking> OverlayBlockingTestEffect;

template <typename NODE>
void
registerNode()
{
    EffectInstancePtr node(NODE::BuildEffect(NodePtr()));
    std::map<std::string, void (*)()> functions;

    functions.insert(std::make_pair("BuildEffect", (void (*)())&NODE::BuildEffect));
    LibraryBinary* binary = new LibraryBinary(functions);

    std::list<std::string> grouping;
    node->getPluginGrouping(&grouping);
    QStringList qgrouping;
    for (std::list<std::string>::iterator it = grouping.begin(); it != grouping.end(); ++it) {
        qgrouping.push_back(QString::fromUtf8(it->c_str()));
    }

    Plugin* p = appPTR->registerPlugin(QString(), qgrouping, QString::fromUtf8(node->getPluginID().c_str()), QString::fromUtf8(node->getPluginLabel().c_str()),
                                       QString::fromUtf8(""), QStringList(), node->isReader(), node->isWriter(), binary, node->renderThreadSafety() == eRenderSafetyUnsafe, node->getMajorVersion(), node->getMinorVersion(), false);
    // Registered after AppManager::load(), so the label-without-suffix the script name is made
    // from was never assigned.
    p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(p->getPluginLabel()));
    p->setOpenGLRenderSupport(node->supportsOpenGLRender());
}

void
registerTestNodes()
{
    static std::once_flag once;

    std::call_once(once, []() {
        registerNode<OverlayUVTestEffect>();
        registerNode<OverlayUVMaskedTestEffect>();
        registerNode<OverlayDotTestEffect>();
        registerNode<OverlayBlockingTestEffect>();
    });
}

bool
setChannelSelect(const NodePtr& node,
                 const std::string& name,
                 const std::string& value)
{
    KnobChannelSelect* select = node ? dynamic_cast<KnobChannelSelect*>(node->getKnobByName(name).get()) : NULL;

    EXPECT_TRUE(select != NULL) << name;
    if (!select) {
        return false;
    }
    select->set(value);

    return true;
}

// The barrel the numeric tests invert: radial about (64, 48) by 1 + k r^2, r in units of 64 pixels.
const double kBarrelK = 0.2;

Point
barrel(const Point& p)
{
    const double dx = (p.x - 64.) / 64.;
    const double dy = (p.y - 48.) / 64.;
    const double f = 1. + kBarrelK * (dx * dx + dy * dy);

    return pt(64. + 64. * dx * f, 48. + 64. * dy * f);
}

// The distance from p to the segment ab.
double
segmentDistance(const Point& p,
                const Point& a,
                const Point& b)
{
    const double vx = b.x - a.x;
    const double vy = b.y - a.y;
    const double len2 = vx * vx + vy * vy;
    double t = (len2 > 0.) ? ((p.x - a.x) * vx + (p.y - a.y) * vy) / len2 : 0.;

    t = std::max(0., std::min(1., t));

    return dist(p, pt(a.x + t * vx, a.y + t * vy));
}
} // namespace

class OverlayPointMapTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        registerTestNodes();
        EXPECT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
        OverlayMapFetch::clearCache();
        resetProject();
    }

    virtual void TearDown() OVERRIDE
    {
        EXPECT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
        OverlayMapFetch::clearCache();
        BaseTest::TearDown();
    }

    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "overlayPointMap128x96", 1.));
    }

    NodePtr node(const char* pluginID,
                 int major,
                 const NodePtr& input = NodePtr(),
                 int inputNb = 0)
    {
        NodePtr n = createNode(QString::fromUtf8(pluginID), major);

        EXPECT_TRUE(bool(n)) << pluginID;
        if (n && input) {
            connectNodes(input, n, inputNb, true);
        }

        return n;
    }

    // A Constant of the given colour over the project format.
    NodePtr constant(double r,
                     double g,
                     double b,
                     double a)
    {
        NodePtr c = node(PLUGINID_NATRON_CONSTANT, PLUGIN_MAJOR_NATRON_CONSTANT);

        if (c) {
            EXPECT_TRUE(setKnobValue(c, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentProject)));
            EXPECT_TRUE(setKnobValues(c, kConstantParamColor, { r, g, b, a }));
        }

        return c;
    }

    // A white one-pixel dot at pixel (x, y), black outside.
    NodePtr dot(int x,
                int y)
    {
        NodePtr c = node(PLUGINID_NATRON_CONSTANT, PLUGIN_MAJOR_NATRON_CONSTANT);

        if (c) {
            EXPECT_TRUE(setKnobValue(c, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
            EXPECT_TRUE(setKnobValues(c, kNativeGeneratorParamBottomLeft, { (double)x, (double)y }));
            EXPECT_TRUE(setKnobValues(c, kNativeGeneratorParamSize, { 1., 1. }));
            EXPECT_TRUE(setKnobValues(c, kConstantParamColor, { 1., 1., 1., 1. }));
            setBlackOutside(c, true);
        }

        return c;
    }

    // The one-pixel white dot dot(40, 30) draws, from a source whose region of definition is the format.
    NodePtr formatDot()
    {
        NodePtr d = createNodeAtMajor(getApp(), kTestPluginIDOverlayDot, -1);

        EXPECT_TRUE(bool(d)) << kTestPluginIDOverlayDot;

        return d;
    }

    // Bilinear where the node has a filter, so a dot's centroid follows the map.
    void bilinear(const NodePtr& n)
    {
        if (n && n->getKnobByName(kResamplerParamFilterType)) {
            EXPECT_TRUE(setKnobValue(n, kResamplerParamFilterType, std::string("bilinear")));
        }
    }

    // The alpha-weighted centroid of the node's output over the format, canonical.
    bool centroid(const NodePtr& n,
                  Point* c)
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        const RectI window(0, 0, kWidth, kHeight);
        const bool ok = renderNodePlanesDirect(n, kTime, ViewIdx(0), 0, window, layers, &planes, &error);
        EXPECT_TRUE(ok) << n->getScriptName() << ": " << error;
        if (!ok || (planes.size() != 1) || (planes[0].channels.size() != 4)) {
            return false;
        }
        const RenderedPlane& plane = planes[0];
        double sum = 0.;
        double sx = 0.;
        double sy = 0.;
        for (int y = plane.window.y1; y < plane.window.y2; ++y) {
            for (int x = plane.window.x1; x < plane.window.x2; ++x) {
                const float a = plane.pixels[((std::size_t)(y - plane.window.y1) * plane.window.width() + (x - plane.window.x1)) * 4 + 3];
                sum += a;
                sx += a * (x + 0.5);
                sy += a * (y + 0.5);
            }
        }
        EXPECT_GT(sum, 0.) << n->getScriptName() << ": the dot left the frame";
        if (!(sum > 0.)) {
            return false;
        }
        *c = pt(sx / sum, sy / sum);

        return true;
    }

    static OverlayPointMap::Result map(const NodePtr& n,
                                       OverlayPointMap::Direction direction,
                                       const Point& in,
                                       Point* out,
                                       int inputNb = 0)
    {
        return n->getEffectInstance()->mapOverlayPoint_public(kTime, ViewIdx(0), inputNb, direction, in, out);
    }

    // Maps once, and again after the fetches the first call started have finished.
    static OverlayPointMap::Result mapSettled(const NodePtr& n,
                                              OverlayPointMap::Direction direction,
                                              const Point& in,
                                              Point* out,
                                              int inputNb = 0)
    {
        OverlayPointMap::Result r = map(n, direction, in, out, inputNb);

        for (int i = 0; (i < 4) && (r == OverlayPointMap::ePending); ++i) {
            EXPECT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
            r = map(n, direction, in, out, inputNb);
        }

        return r;
    }

    static OverlayPointMap::Kind kind(const NodePtr& n)
    {
        return n->getEffectInstance()->overlayMapKind_public(kTime, ViewIdx(0));
    }

    // Forward then inverse returns to p within tolerance.
    static void expectRoundTrip(const NodePtr& n,
                                const Point& p,
                                double tolerance,
                                int inputNb = 0)
    {
        Point q = p;
        Point back = p;

        ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(n, OverlayPointMap::eDirectionForward, p, &q, inputNb)) << n->getScriptName();
        ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(n, OverlayPointMap::eDirectionInverse, q, &back, inputNb)) << n->getScriptName();
        EXPECT_LE(dist(back, p), tolerance) << n->getScriptName() << " at " << p.x << "," << p.y;
    }

    // The dot rendered through n lands where its centre maps forward.
    void expectDotFollowsMap(const NodePtr& n,
                             const Point& centre,
                             double tolerance,
                             int inputNb = 0)
    {
        Point mapped = centre;
        Point rendered;

        ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(n, OverlayPointMap::eDirectionForward, centre, &mapped, inputNb)) << n->getScriptName();
        ASSERT_TRUE(centroid(n, &rendered));
        EXPECT_LE(dist(mapped, rendered), tolerance) << n->getScriptName() << ": mapped " << mapped.x << "," << mapped.y << " rendered " << rendered.x << "," << rendered.y;
    }

    void setCorners(const NodePtr& n,
                    const Point from[4],
                    const Point to[4])
    {
        const char* fromNames[4] = { kCornerPinNodeParamFrom1, kCornerPinNodeParamFrom2, kCornerPinNodeParamFrom3, kCornerPinNodeParamFrom4 };
        const char* toNames[4] = { kCornerPinNodeParamTo1, kCornerPinNodeParamTo2, kCornerPinNodeParamTo3, kCornerPinNodeParamTo4 };

        for (int i = 0; i < 4; ++i) {
            EXPECT_TRUE(setKnobValues(n, fromNames[i], { from[i].x, from[i].y }));
            EXPECT_TRUE(setKnobValues(n, toNames[i], { to[i].x, to[i].y }));
        }
    }
};

namespace {
const Point kDotCentre = { 40.5, 30.5 };
const Point kCornersFrom[4] = { { 0., 0. }, { 128., 0. }, { 128., 96. }, { 0., 96. } };
const Point kCornersTo[4] = { { 8., 4. }, { 120., 10. }, { 124., 90. }, { 2., 92. } };
} // namespace

TEST_F(OverlayPointMapTest, TransformTranslateMapsBothWays)
{
    NodePtr source = dot(40, 30);
    NodePtr transform = node(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, source);
    ASSERT_TRUE(source && transform);
    ASSERT_TRUE(setKnobValues(transform, kTransformNodeParamTranslate, { 7.25, -3.5 }));

    Point q;
    ASSERT_EQ(OverlayPointMap::eMapped, map(transform, OverlayPointMap::eDirectionForward, pt(10., 20.), &q));
    EXPECT_NEAR(17.25, q.x, 1e-9);
    EXPECT_NEAR(16.5, q.y, 1e-9);
    Point back;
    ASSERT_EQ(OverlayPointMap::eMapped, map(transform, OverlayPointMap::eDirectionInverse, q, &back));
    EXPECT_NEAR(10., back.x, 1e-9);
    EXPECT_NEAR(20., back.y, 1e-9);
    EXPECT_EQ(OverlayPointMap::eKindMatrix, kind(transform));
}

TEST_F(OverlayPointMapTest, TransformRotateKeepsTheDistanceToTheCentre)
{
    NodePtr source = dot(40, 30);
    NodePtr transform = node(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, source);
    ASSERT_TRUE(source && transform);
    ASSERT_TRUE(setKnobValues(transform, kTransformNodeParamCenter, { 64., 48. }));
    ASSERT_TRUE(setKnobValues(transform, kTransformNodeParamRotate, { 30. }));

    const Point centre = pt(64., 48.);
    const Point p = pt(90., 60.);
    Point q;
    ASSERT_EQ(OverlayPointMap::eMapped, map(transform, OverlayPointMap::eDirectionForward, p, &q));
    EXPECT_NEAR(dist(p, centre), dist(q, centre), 1e-9);
    const double ax = p.x - centre.x, ay = p.y - centre.y, bx = q.x - centre.x, by = q.y - centre.y;
    const double angle = std::acos((ax * bx + ay * by) / (std::hypot(ax, ay) * std::hypot(bx, by)));
    EXPECT_NEAR(M_PI / 6., angle, 1e-9);
    expectRoundTrip(transform, p, 1e-9);
    bilinear(transform);
    expectDotFollowsMap(transform, kDotCentre, 0.5);
}

TEST_F(OverlayPointMapTest, TransformScaleMapsBothWays)
{
    NodePtr source = dot(40, 30);
    NodePtr transform = node(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, source);
    ASSERT_TRUE(source && transform);
    ASSERT_TRUE(setKnobValues(transform, kTransformNodeParamCenter, { 64., 48. }));
    ASSERT_TRUE(setKnobValues(transform, kTransformNodeParamScale, { 1.5, 0.75 }));

    Point q;
    ASSERT_EQ(OverlayPointMap::eMapped, map(transform, OverlayPointMap::eDirectionForward, pt(74., 58.), &q));
    EXPECT_NEAR(64. + 15., q.x, 1e-9);
    EXPECT_NEAR(48. + 7.5, q.y, 1e-9);
    expectRoundTrip(transform, pt(74., 58.), 1e-9);
}

TEST_F(OverlayPointMapTest, CornerPinTakesEachCornerToItsTarget)
{
    NodePtr source = dot(40, 30);
    NodePtr pin = node(PLUGINID_NATRON_CORNERPIN, PLUGIN_MAJOR_NATRON_CORNERPIN, source);
    ASSERT_TRUE(source && pin);
    setCorners(pin, kCornersFrom, kCornersTo);

    for (int i = 0; i < 4; ++i) {
        Point q;
        ASSERT_EQ(OverlayPointMap::eMapped, map(pin, OverlayPointMap::eDirectionForward, kCornersFrom[i], &q)) << i;
        EXPECT_NEAR(kCornersTo[i].x, q.x, 1e-9) << i;
        EXPECT_NEAR(kCornersTo[i].y, q.y, 1e-9) << i;
        Point back;
        ASSERT_EQ(OverlayPointMap::eMapped, map(pin, OverlayPointMap::eDirectionInverse, kCornersTo[i], &back)) << i;
        EXPECT_NEAR(kCornersFrom[i].x, back.x, 1e-9) << i;
        EXPECT_NEAR(kCornersFrom[i].y, back.y, 1e-9) << i;
    }
}

TEST_F(OverlayPointMapTest, ReformatMapsBothWays)
{
    NodePtr source = dot(40, 30);
    NodePtr reformat = node(PLUGINID_NATRON_REFORMAT, PLUGIN_MAJOR_NATRON_REFORMAT, source);
    ASSERT_TRUE(source && reformat);
    ASSERT_TRUE(setKnobValue(reformat, kReformatParamType, std::string(kReformatParamTypeOptionScale)));
    ASSERT_TRUE(setKnobValues(reformat, kReformatParamScale, { 0.75, 0.75 }));

    expectRoundTrip(reformat, pt(10., 20.), 1e-9);
    expectRoundTrip(reformat, pt(100., 70.), 1e-9);
    EXPECT_EQ(OverlayPointMap::eKindMatrix, kind(reformat));
}

TEST_F(OverlayPointMapTest, GradeIsIdentity)
{
    NodePtr source = dot(40, 30);
    NodePtr grade = node(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE, source);
    ASSERT_TRUE(source && grade);

    Point q = pt(-1., -1.);
    EXPECT_EQ(OverlayPointMap::eIdentity, map(grade, OverlayPointMap::eDirectionForward, pt(10., 20.), &q));
    EXPECT_EQ(10., q.x);
    EXPECT_EQ(20., q.y);
    EXPECT_EQ(OverlayPointMap::eIdentity, map(grade, OverlayPointMap::eDirectionInverse, pt(10., 20.), &q));
    EXPECT_EQ(OverlayPointMap::eKindNone, kind(grade));
}

TEST_F(OverlayPointMapTest, PartlyMixedTransformMapsFully)
{
    NodePtr source = dot(40, 30);
    NodePtr transform = node(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, source);
    ASSERT_TRUE(source && transform);
    ASSERT_TRUE(setKnobValues(transform, kTransformNodeParamTranslate, { 10., 0. }));
    ASSERT_TRUE(setKnobValues(transform, kOfxMixParamName, { 0.5 }));

    Point q;
    ASSERT_EQ(OverlayPointMap::eMapped, map(transform, OverlayPointMap::eDirectionForward, pt(10., 20.), &q));
    EXPECT_NEAR(20., q.x, 1e-9);
    EXPECT_NEAR(20., q.y, 1e-9);
    Point back;
    ASSERT_EQ(OverlayPointMap::eMapped, map(transform, OverlayPointMap::eDirectionInverse, q, &back));
    EXPECT_NEAR(10., back.x, 1e-9);
    EXPECT_NEAR(20., back.y, 1e-9);
    EXPECT_EQ(OverlayPointMap::eKindMatrix, kind(transform));

    ASSERT_TRUE(setKnobValues(transform, kOfxMixParamName, { 0. }));
    Point still;
    EXPECT_EQ(OverlayPointMap::eIdentity, map(transform, OverlayPointMap::eDirectionForward, pt(10., 20.), &still));
    EXPECT_EQ(10., still.x);
    EXPECT_EQ(20., still.y);
    EXPECT_EQ(OverlayPointMap::eKindNone, kind(transform));
}

TEST_F(OverlayPointMapTest, DisabledTransformIsIdentity)
{
    NodePtr source = dot(40, 30);
    NodePtr transform = node(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, source);
    ASSERT_TRUE(source && transform);
    ASSERT_TRUE(setKnobValues(transform, kTransformNodeParamTranslate, { 7., 3. }));
    transform->setNodeDisabled(true);

    Point q;
    EXPECT_EQ(OverlayPointMap::eIdentity, map(transform, OverlayPointMap::eDirectionForward, pt(10., 20.), &q));
    EXPECT_EQ(10., q.x);
    EXPECT_EQ(20., q.y);
    EXPECT_EQ(OverlayPointMap::eKindNone, kind(transform));
}

TEST_F(OverlayPointMapTest, NumericInverseOfABarrel)
{
    const OverlayPointMap::PointFn fn = [](const Point& p, Point* out) {
        *out = barrel(p);

        return OverlayPointMap::eMapped;
    };
    OverlayPointMap::InvertOptions options;
    options.tolerance = 1e-10;
    for (const Point& p : { pt(0., 0.), pt(128., 96.), pt(20., 80.), pt(64., 48.), pt(100., 10.) }) {
        const Point target = barrel(p);
        Point found;
        ASSERT_EQ(OverlayPointMap::eMapped, OverlayPointMap::invertNumerically(fn, target, target, &found, options)) << p.x << "," << p.y;
        EXPECT_LE(dist(found, p), 1e-6) << p.x << "," << p.y;
    }
}

TEST_F(OverlayPointMapTest, NumericInverseFallsBackToTheSeedGrid)
{
    // Newton cannot start at the seed, whose difference stencil leaves the domain, so only the grid
    // fallback reaches the root.
    const OverlayPointMap::PointFn fn = [](const Point& p, Point* out) {
        if (p.x < 0.) {
            return OverlayPointMap::eUnmappable;
        }
        *out = pt(p.x * p.x, p.y);

        return OverlayPointMap::eMapped;
    };
    OverlayPointMap::InvertOptions options;
    options.seedRegion = RectD(0., 0., 10., 10.);
    options.seedStep = 1.;
    Point found;
    ASSERT_EQ(OverlayPointMap::eMapped, OverlayPointMap::invertNumerically(fn, pt(49., 3.), pt(0., 3.), &found, options));
    EXPECT_NEAR(7., found.x, 1e-6);
    EXPECT_NEAR(3., found.y, 1e-6);
}

TEST_F(OverlayPointMapTest, SampleGridCoversTheRegion)
{
    const std::vector<Point> grid = OverlayPointMap::sampleGrid(RectD(0., 0., 10., 5.), 4.);
    ASSERT_EQ((std::size_t)(4 * 3), grid.size());
    EXPECT_EQ(0., grid.front().x);
    EXPECT_EQ(0., grid.front().y);
    EXPECT_EQ(10., grid.back().x);
    EXPECT_EQ(5., grid.back().y);
}

TEST_F(OverlayPointMapTest, ChainThroughAWarpRoundTrips)
{
    NodePtr source = dot(40, 30);
    NodePtr first = node(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, source);
    NodePtr lens = node(PLUGINID_NATRON_LENSDISTORTION, PLUGIN_MAJOR_NATRON_LENSDISTORTION, first);
    NodePtr second = node(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, lens);
    ASSERT_TRUE(source && first && lens && second);
    ASSERT_TRUE(setKnobValues(first, kTransformNodeParamTranslate, { 5., 3. }));
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamModel, std::string(kLensDistortionModelPFBarrel)));
    ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.1 }));
    ASSERT_TRUE(setKnobValues(second, kTransformNodeParamCenter, { 64., 48. }));
    ASSERT_TRUE(setKnobValues(second, kTransformNodeParamRotate, { 10. }));

    OverlayPointMap::OverlayMapChain chain;
    chain.append(first->getEffectInstance(), 0, OverlayPointMap::eDirectionForward);
    chain.append(lens->getEffectInstance(), 0, OverlayPointMap::eDirectionForward);
    chain.append(second->getEffectInstance(), 0, OverlayPointMap::eDirectionForward);
    const OverlayPointMap::OverlayMapChain back = chain.inverted();
    ASSERT_EQ((std::size_t)3, back.legs().size());
    EXPECT_EQ(OverlayPointMap::eDirectionInverse, back.legs().front().direction);

    for (const Point& p : { pt(20., 20.), pt(64., 48.), pt(110., 80.) }) {
        Point q;
        ASSERT_EQ(OverlayPointMap::eMapped, chain.mapPoint(kTime, ViewIdx(0), p, &q));
        EXPECT_GT(dist(p, q), 1.);
        Point r;
        ASSERT_EQ(OverlayPointMap::eMapped, back.mapPoint(kTime, ViewIdx(0), q, &r));
        EXPECT_LE(dist(p, r), 1e-6) << p.x << "," << p.y;
    }
}

TEST_F(OverlayPointMapTest, BarrelLineSubdividesWithinTolerance)
{
    const OverlayPointMap::SeededPointFn fn = [](const Point& p, const Point& /*seed*/, Point* out) {
        *out = barrel(p);

        return OverlayPointMap::eMapped;
    };
    const std::vector<Point> line = { pt(0., 90.), pt(128., 90.) };
    const double tolerancePx = 0.25;
    const double viewportScale = 4.;
    std::vector<std::vector<Point>> runs;
    ASSERT_EQ(OverlayPointMap::eMapped, OverlayPointMap::mapPolyline(fn, line, false, tolerancePx, viewportScale, &runs));
    ASSERT_EQ((std::size_t)1, runs.size());
    const std::vector<Point>& run = runs[0];
    EXPECT_GT(run.size(), (std::size_t)2);
    // Each chord was accepted at its midpoint, so a point between samples may sit a little further.
    double worst = 0.;
    for (int i = 0; i <= 512; ++i) {
        const Point mapped = barrel(pt(128. * i / 512., 90.));
        double nearest = 1e300;
        for (std::size_t k = 0; k + 1 < run.size(); ++k) {
            nearest = std::min(nearest, segmentDistance(mapped, run[k], run[k + 1]));
        }
        worst = std::max(worst, nearest);
    }
    EXPECT_LE(worst * viewportScale, 2. * tolerancePx);
}

TEST_F(OverlayPointMapTest, UnmappableMidpointSplitsThePolyline)
{
    const OverlayPointMap::SeededPointFn fn = [](const Point& p, const Point& /*seed*/, Point* out) {
        if (std::fabs(p.x - 50.) < 5.) {
            return OverlayPointMap::eUnmappable;
        }
        *out = pt(p.x * 2., p.y);

        return OverlayPointMap::eMapped;
    };
    std::vector<std::vector<Point>> runs;
    OverlayPointMap::mapPolyline(fn, { pt(0., 0.), pt(100., 0.) }, false, 0.5, 1., &runs);
    ASSERT_EQ((std::size_t)2, runs.size());
    EXPECT_EQ(0., runs[0].front().x);
    EXPECT_LT(runs[0].back().x, 2. * 45. + 1e-9);
    EXPECT_GT(runs[1].front().x, 2. * 55. - 1e-9);
    EXPECT_EQ(200., runs[1].back().x);
}

TEST_F(OverlayPointMapTest, DenseCurveIsSampledOnlyAsFinelyAsItsShapeNeeds)
{
    int calls = 0;
    const OverlayPointMap::SeededPointFn fn = [&calls](const Point& p, const Point& /*seed*/, Point* out) {
        ++calls;
        *out = barrel(p);

        return OverlayPointMap::eMapped;
    };
    const int kVertices = 2000;
    const double kPi = std::acos(-1.);
    std::vector<Point> circle;
    for (int i = 0; i < kVertices; ++i) {
        const double a = 2. * kPi * i / kVertices;
        circle.push_back(pt(64. + 40. * std::cos(a), 48. + 40. * std::sin(a)));
    }
    const double tolerancePx = 0.5;
    const double viewportScale = 4.;
    std::vector<std::vector<Point>> runs;
    ASSERT_EQ(OverlayPointMap::eMapped, OverlayPointMap::mapPolyline(fn, circle, true, tolerancePx, viewportScale, &runs));
    ASSERT_EQ((std::size_t)1, runs.size());
    EXPECT_LT(calls, kVertices / 2);
    const std::vector<Point>& run = runs[0];
    double worst = 0.;
    for (const Point& p : circle) {
        const Point mapped = barrel(p);
        double nearest = 1e300;
        for (std::size_t k = 0; k + 1 < run.size(); ++k) {
            nearest = std::min(nearest, segmentDistance(mapped, run[k], run[k + 1]));
        }
        worst = std::max(worst, nearest);
    }
    EXPECT_LE(worst * viewportScale, 2. * tolerancePx);

    // A closed curve far below the tolerance still draws as an outline, not a segment.
    const std::vector<Point> speck = { pt(10., 10.), pt(10.01, 10.), pt(10.01, 10.01), pt(10., 10.01) };
    ASSERT_EQ(OverlayPointMap::eMapped, OverlayPointMap::mapPolyline(fn, speck, true, 4., 1., &runs));
    ASSERT_EQ((std::size_t)1, runs.size());
    EXPECT_GE(runs[0].size(), (std::size_t)4);
}

TEST_F(OverlayPointMapTest, LensDistortionDotAndRoundTrip)
{
    NodePtr source = dot(40, 30);
    NodePtr lens = node(PLUGINID_NATRON_LENSDISTORTION, PLUGIN_MAJOR_NATRON_LENSDISTORTION, source);
    ASSERT_TRUE(source && lens);
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamModel, std::string(kLensDistortionModelPFBarrel)));
    ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.1 }));
    bilinear(lens);
    EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(lens));

    for (const char* direction : { kLensDistortionDirectionDistort, kLensDistortionDirectionUndistort }) {
        ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamDirection, std::string(direction)));
        Point q;
        ASSERT_EQ(OverlayPointMap::eMapped, map(lens, OverlayPointMap::eDirectionForward, kDotCentre, &q)) << direction;
        EXPECT_GT(dist(q, kDotCentre), 0.1) << direction;
        expectDotFollowsMap(lens, kDotCentre, 0.5);
        expectRoundTrip(lens, pt(20., 20.), 1e-6);
        expectRoundTrip(lens, pt(100., 70.), 1e-6);
    }
}

TEST_F(OverlayPointMapTest, LensCorrectDotAndRoundTrip)
{
    NodePtr source = dot(40, 30);
    NodePtr lens = node(PLUGINID_NATRON_LENSCORRECT, PLUGIN_MAJOR_NATRON_LENSCORRECT, source, kLensCorrectInputSource);
    ASSERT_TRUE(source && lens);
    ASSERT_TRUE(setKnobValue(lens, kLensCorrectParamCamera, std::string("Canon EOS 5D Mark III")));
    ASSERT_TRUE(setKnobValue(lens, kLensCorrectParamLens, std::string("Canon EF 70-200mm f/2.8L IS II USM")));
    ASSERT_TRUE(setKnobValues(lens, kLensCorrectParamFocalLength, { 100. }));
    ASSERT_TRUE(setKnobValues(lens, kLensCorrectParamAperture, { 2.8 }));
    bilinear(lens);
    EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(lens));

    expectDotFollowsMap(lens, kDotCentre, 0.5);
    for (const Point& p : { pt(20., 20.), pt(64., 48.), pt(100., 70.) }) {
        Point q;
        ASSERT_EQ(OverlayPointMap::eMapped, map(lens, OverlayPointMap::eDirectionInverse, p, &q));
        Point back;
        ASSERT_EQ(OverlayPointMap::eMapped, map(lens, OverlayPointMap::eDirectionForward, q, &back));
        // lensfun computes in single precision, which bounds the forward solve.
        EXPECT_LE(dist(back, p), 1e-3) << p.x << "," << p.y;
    }
}

TEST_F(OverlayPointMapTest, SplineWarpOnePairMovesThirtyPixels)
{
    NodePtr source = dot(48, 38);
    NodePtr warp = node(PLUGINID_NATRON_SPLINEWARP, PLUGIN_MAJOR_NATRON_SPLINEWARP, source, kSplineWarpInputSource);
    ASSERT_TRUE(source && warp);
    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamBoundaryBBox, { 0. }));
    ASSERT_TRUE(bool(SplineWarpTestCurves::linkQuad(SplineWarpTestCurves::contextOf(warp), 40., 30., 16., 30., 0.)));
    EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(warp));

    const Point p = pt(48.5, 38.5);
    Point q;
    ASSERT_EQ(OverlayPointMap::eMapped, map(warp, OverlayPointMap::eDirectionForward, p, &q));
    EXPECT_LE(dist(q, pt(p.x + 30., p.y)), 1.);
    Point back;
    ASSERT_EQ(OverlayPointMap::eMapped, map(warp, OverlayPointMap::eDirectionInverse, q, &back));
    EXPECT_LE(dist(back, p), 1e-6);

    ASSERT_TRUE(setKnobValues(warp, kOfxMixParamName, { 0.5 }));
    Point mixed;
    ASSERT_EQ(OverlayPointMap::eMapped, map(warp, OverlayPointMap::eDirectionForward, p, &mixed));
    EXPECT_LE(dist(mixed, q), 1e-6);
    EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(warp));

    ASSERT_TRUE(setKnobValues(warp, kOfxMixParamName, { 0. }));
    Point still;
    EXPECT_EQ(OverlayPointMap::eIdentity, map(warp, OverlayPointMap::eDirectionForward, p, &still));
    EXPECT_EQ(p.x, still.x);
    EXPECT_EQ(p.y, still.y);
    EXPECT_EQ(OverlayPointMap::eKindNone, kind(warp));
}

TEST_F(OverlayPointMapTest, STMapShiftMapsAfterTheFetch)
{
    NodePtr source = dot(40, 30);
    NodePtr uv = createNodeAtMajor(getApp(), kTestPluginIDOverlayUV, -1);
    NodePtr stmap = node(PLUGINID_NATRON_STMAP, PLUGIN_MAJOR_NATRON_STMAP);
    ASSERT_TRUE(source && uv && stmap);
    connectNodes(uv, stmap, kSTMapInputUV, true);
    connectNodes(source, stmap, kSTMapInputSource, true);
    ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelU, "rgba.R"));
    ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelV, "rgba.G"));
    bilinear(stmap);
    EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(stmap));

    std::atomic<int> notified(0);
    const QMetaObject::Connection connection = QObject::connect(stmap.get(), &Node::overlayMapChanged, [&notified]() { ++notified; });

    const Point p = pt(70.5, 50.5);
    Point q = p;
    EXPECT_EQ(OverlayPointMap::ePending, map(stmap, OverlayPointMap::eDirectionInverse, p, &q, kSTMapInputSource));
    ASSERT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
    EXPECT_GE(notified.load(), 1);
    QObject::disconnect(connection);
    ASSERT_EQ(OverlayPointMap::eMapped, map(stmap, OverlayPointMap::eDirectionInverse, p, &q, kSTMapInputSource));
    EXPECT_LE(dist(q, pt(p.x - kUVShift, p.y)), 0.5);

    Point f = p;
    ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(stmap, OverlayPointMap::eDirectionForward, p, &f, kSTMapInputSource));
    EXPECT_LE(dist(f, pt(p.x + kUVShift, p.y)), 0.5);
    expectDotFollowsMap(stmap, kDotCentre, 0.5, kSTMapInputSource);
}

// The shifted UV map reads U < 0 at x < 10, so its inverse lands left of the Source format.
TEST_F(OverlayPointMapTest, STMapWrapFoldsUVsOutsideTheFormat)
{
    struct Case {
        const char* mode;
        double sourceX;
    };
    // The inverse at x = 5.5 reads U = -4.5 / 128, a source x of -4.5 before wrapping.
    const Case cases[] = {
        { "clamp", 0.5 },
        { "repeat", 123.5 },
        { "mirror", 4.5 },
    };
    for (const Case& c : cases) {
        NodePtr source = dot(40, 30);
        NodePtr uv = createNodeAtMajor(getApp(), kTestPluginIDOverlayUV, -1);
        NodePtr stmap = node(PLUGINID_NATRON_STMAP, PLUGIN_MAJOR_NATRON_STMAP);
        ASSERT_TRUE(source && uv && stmap) << c.mode;
        connectNodes(uv, stmap, kSTMapInputUV, true);
        connectNodes(source, stmap, kSTMapInputSource, true);
        ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelU, "rgba.R"));
        ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelV, "rgba.G"));
        ASSERT_TRUE(setKnobValue(stmap, kSTMapParamWrapU, std::string(c.mode))) << c.mode;
        bilinear(stmap);

        const Point p = pt(5.5, 38.5);
        Point q = p;
        ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(stmap, OverlayPointMap::eDirectionInverse, p, &q, kSTMapInputSource)) << c.mode;
        EXPECT_LE(dist(q, pt(c.sourceX, p.y)), 0.5) << c.mode;

        // A source point that only the wrap lands on maps forward to the sample it wraps from.
        if (std::string(c.mode) == "repeat") {
            Point f = pt(123.5, 38.5);
            ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(stmap, OverlayPointMap::eDirectionForward, pt(123.5, 38.5), &f, kSTMapInputSource));
            EXPECT_LE(dist(f, p), 1.);
        }
    }
}

TEST_F(OverlayPointMapTest, STMapZeroUVAlphaHasNoSource)
{
    NodePtr source = dot(40, 30);
    NodePtr uv = createNodeAtMajor(getApp(), kTestPluginIDOverlayUVMasked, -1);
    NodePtr stmap = node(PLUGINID_NATRON_STMAP, PLUGIN_MAJOR_NATRON_STMAP);
    ASSERT_TRUE(source && uv && stmap);
    connectNodes(uv, stmap, kSTMapInputUV, true);
    connectNodes(source, stmap, kSTMapInputSource, true);
    ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelU, "rgba.R"));
    ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelV, "rgba.G"));
    bilinear(stmap);

    // Inside the opaque part the inverse maps; inside the alpha 0 part it has no source.
    const Point opaque = pt(70.5, 50.5);
    const Point masked = pt(20.5, 50.5);
    Point q = opaque;
    ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(stmap, OverlayPointMap::eDirectionInverse, opaque, &q, kSTMapInputSource));
    EXPECT_LE(dist(q, pt(opaque.x - kUVShift, opaque.y)), 0.5);
    Point none = masked;
    EXPECT_EQ(OverlayPointMap::eUnmappable, mapSettled(stmap, OverlayPointMap::eDirectionInverse, masked, &none, kSTMapInputSource));

    // The masked samples scatter nothing: source x 20.5, which only they reach, has no
    // destination, while a point they do not reach still maps forward.
    Point f = pt(60.5, 50.5);
    ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(stmap, OverlayPointMap::eDirectionForward, pt(60.5, 50.5), &f, kSTMapInputSource));
    EXPECT_LE(dist(f, pt(70.5, 50.5)), 0.5);
    Point g = pt(20.5, 50.5);
    EXPECT_NE(OverlayPointMap::eMapped, mapSettled(stmap, OverlayPointMap::eDirectionForward, pt(20.5, 50.5), &g, kSTMapInputSource));

    // With UV Alpha off the same point maps.
    ASSERT_TRUE(setKnobValues(stmap, kSTMapParamUVAlpha, { 0. }));
    Point open = masked;
    ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(stmap, OverlayPointMap::eDirectionInverse, masked, &open, kSTMapInputSource));
    EXPECT_LE(dist(open, pt(masked.x - kUVShift, masked.y)), 0.5);
}

// A black Map pins every pixel to its own Source pixel; inverted, it applies the full shift.
TEST_F(OverlayPointMapTest, STMapMapInvertChangesTheForwardMapping)
{
    NodePtr source = dot(40, 30);
    NodePtr uv = createNodeAtMajor(getApp(), kTestPluginIDOverlayUV, -1);
    NodePtr black = constant(0., 0., 0., 0.);
    NodePtr stmap = node(PLUGINID_NATRON_STMAP, PLUGIN_MAJOR_NATRON_STMAP);
    ASSERT_TRUE(source && uv && black && stmap);
    connectNodes(uv, stmap, kSTMapInputUV, true);
    connectNodes(source, stmap, kSTMapInputSource, true);
    connectNodes(black, stmap, kSTMapInputMap, true);
    ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelU, "rgba.R"));
    ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelV, "rgba.G"));
    bilinear(stmap);

    const Point p = pt(60.5, 50.5);
    Point pinned = p;
    ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(stmap, OverlayPointMap::eDirectionForward, p, &pinned, kSTMapInputSource));
    EXPECT_LE(dist(pinned, p), 0.5);

    ASSERT_TRUE(setKnobValues(stmap, kMapInputParamInvert, { 1. }));
    Point shifted = p;
    ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(stmap, OverlayPointMap::eDirectionForward, p, &shifted, kSTMapInputSource));
    EXPECT_LE(dist(shifted, pt(p.x + kUVShift, p.y)), 0.5);
}

TEST_F(OverlayPointMapTest, IDistortConstantFieldMapsExactly)
{
    // IDistort's output region is its Source's, so the moved dot needs a format-wide Source.
    NodePtr source = formatDot();
    NodePtr field = constant(10., 0., 0., 1.);
    NodePtr idistort = node(PLUGINID_NATRON_IDISTORT, PLUGIN_MAJOR_NATRON_IDISTORT, source, kIDistortInputSource);
    ASSERT_TRUE(source && field && idistort);
    connectNodes(field, idistort, kIDistortInputUV, true);
    ASSERT_TRUE(setChannelSelect(idistort, kIDistortParamChannelU, "rgba.R"));
    ASSERT_TRUE(setChannelSelect(idistort, kIDistortParamChannelV, "rgba.G"));
    bilinear(idistort);
    EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(idistort));

    const Point p = pt(70.5, 50.5);
    Point q = p;
    EXPECT_EQ(OverlayPointMap::ePending, map(idistort, OverlayPointMap::eDirectionInverse, p, &q));
    ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(idistort, OverlayPointMap::eDirectionInverse, p, &q));
    EXPECT_EQ(p.x + 10., q.x);
    EXPECT_EQ(p.y, q.y);
    Point f = p;
    ASSERT_EQ(OverlayPointMap::eMapped, map(idistort, OverlayPointMap::eDirectionForward, p, &f));
    EXPECT_NEAR(p.x - 10., f.x, 1e-9);
    EXPECT_NEAR(p.y, f.y, 1e-9);
    expectDotFollowsMap(idistort, kDotCentre, 0.5);
}

TEST_F(OverlayPointMapTest, WarpNodesMapAPointToItselfAtMixZero)
{
    const auto expectStill = [](const NodePtr& n, int inputNb) {
        ASSERT_TRUE(setKnobValues(n, kOfxMixParamName, { 0. }));
        EXPECT_EQ(OverlayPointMap::eKindNone, kind(n));
        for (const OverlayPointMap::Direction direction : { OverlayPointMap::eDirectionForward, OverlayPointMap::eDirectionInverse }) {
            Point q = pt(-1., -1.);
            EXPECT_EQ(OverlayPointMap::eIdentity, map(n, direction, pt(70.5, 50.5), &q, inputNb));
            EXPECT_EQ(70.5, q.x);
            EXPECT_EQ(50.5, q.y);
        }
    };

    {
        SCOPED_TRACE("LensDistortion");
        NodePtr source = dot(40, 30);
        NodePtr lens = node(PLUGINID_NATRON_LENSDISTORTION, PLUGIN_MAJOR_NATRON_LENSDISTORTION, source);
        ASSERT_TRUE(source && lens);
        ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamModel, std::string(kLensDistortionModelPFBarrel)));
        ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.1 }));
        EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(lens));
        expectStill(lens, 0);
    }
    {
        SCOPED_TRACE("LensCorrect");
        resetProject();
        NodePtr source = dot(40, 30);
        NodePtr lens = node(PLUGINID_NATRON_LENSCORRECT, PLUGIN_MAJOR_NATRON_LENSCORRECT, source, kLensCorrectInputSource);
        ASSERT_TRUE(source && lens);
        ASSERT_TRUE(setKnobValue(lens, kLensCorrectParamCamera, std::string("Canon EOS 5D Mark III")));
        ASSERT_TRUE(setKnobValue(lens, kLensCorrectParamLens, std::string("Canon EF 70-200mm f/2.8L IS II USM")));
        ASSERT_TRUE(setKnobValues(lens, kLensCorrectParamFocalLength, { 100. }));
        ASSERT_TRUE(setKnobValues(lens, kLensCorrectParamAperture, { 2.8 }));
        EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(lens));
        expectStill(lens, kLensCorrectInputSource);
    }
    {
        SCOPED_TRACE("IWarp");
        resetProject();
        NodePtr source = dot(40, 30);
        NodePtr itransform = node(PLUGINID_NATRON_ITRANSFORM, PLUGIN_MAJOR_NATRON_ITRANSFORM, source, kIWarpInputSource);
        ASSERT_TRUE(source && itransform);
        ASSERT_TRUE(setKnobValues(itransform, kTransformNodeParamTranslate, { 10., 0. }));
        EXPECT_EQ(OverlayPointMap::eKindMatrix, kind(itransform));
        expectStill(itransform, kIWarpInputSource);
    }
    {
        SCOPED_TRACE("IDistort");
        resetProject();
        NodePtr source = formatDot();
        NodePtr field = constant(10., 0., 0., 1.);
        NodePtr idistort = node(PLUGINID_NATRON_IDISTORT, PLUGIN_MAJOR_NATRON_IDISTORT, source, kIDistortInputSource);
        ASSERT_TRUE(source && field && idistort);
        connectNodes(field, idistort, kIDistortInputUV, true);
        ASSERT_TRUE(setChannelSelect(idistort, kIDistortParamChannelU, "rgba.R"));
        ASSERT_TRUE(setChannelSelect(idistort, kIDistortParamChannelV, "rgba.G"));
        EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(idistort));
        expectStill(idistort, kIDistortInputSource);
    }
    {
        SCOPED_TRACE("STMap");
        resetProject();
        NodePtr source = dot(40, 30);
        NodePtr uv = createNodeAtMajor(getApp(), kTestPluginIDOverlayUV, -1);
        NodePtr stmap = node(PLUGINID_NATRON_STMAP, PLUGIN_MAJOR_NATRON_STMAP);
        ASSERT_TRUE(source && uv && stmap);
        connectNodes(uv, stmap, kSTMapInputUV, true);
        connectNodes(source, stmap, kSTMapInputSource, true);
        ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelU, "rgba.R"));
        ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelV, "rgba.G"));
        EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(stmap));
        expectStill(stmap, kSTMapInputSource);
    }
}

TEST_F(OverlayPointMapTest, FetchRunsOffTheCallingThread)
{
    NodePtr field = constant(0.25, 0.5, 0., 1.);
    NodePtr source = dot(40, 30);
    NodePtr idistort = node(PLUGINID_NATRON_IDISTORT, PLUGIN_MAJOR_NATRON_IDISTORT, source, kIDistortInputSource);
    ASSERT_TRUE(field && source && idistort);
    connectNodes(field, idistort, kIDistortInputUV, true);

    OverlayMapFetch::Channel channel;
    channel.layer = ImageLayerDesc::getRGBAComponents();
    channel.index = 1;
    const std::vector<OverlayMapFetch::Channel> channels(1, channel);
    OverlayPointMap::Result result = OverlayPointMap::eMapped;
    EXPECT_FALSE(bool(OverlayMapFetch::fetch(idistort->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), channels, &result)));
    EXPECT_EQ(OverlayPointMap::ePending, result);
    ASSERT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
    const OverlayMapFetch::MapImageConstPtr image = OverlayMapFetch::fetch(idistort->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), channels, &result);
    ASSERT_TRUE(bool(image));
    EXPECT_EQ(OverlayPointMap::eMapped, result);
    EXPECT_NE(std::this_thread::get_id(), image->workerThread);
    EXPECT_EQ(1, image->nChannels);
    float value = 0.f;
    ASSERT_TRUE(image->sample(64., 48., &value));
    EXPECT_EQ(0.5f, value);
}

TEST_F(OverlayPointMapTest, ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain)
{
    NodePtr owner = constant(0.25, 0.5, 0., 1.);
    ASSERT_TRUE(bool(owner));
    std::atomic<int> notified(0);
    const QMetaObject::Connection connection = QObject::connect(owner.get(), &Node::overlayMapChanged, [&notified]() { ++notified; });

    for (bool succeeds : { true, false }) {
        SCOPED_TRACE(succeeds ? "loaded" : "failed");
        notified = 0;
        std::atomic<int> runs(0);
        std::atomic<bool> offThread(false);
        const std::thread::id caller = std::this_thread::get_id();
        const OverlayMapFetch::Work work = [&, succeeds](const std::function<bool()>&) -> std::shared_ptr<const void> {
            ++runs;
            offThread = std::this_thread::get_id() != caller;

            return succeeds ? std::make_shared<const int>(7) : std::shared_ptr<const int>();
        };
        const std::string key = succeeds ? "good" : "bad";
        std::shared_ptr<const void> loaded;
        EXPECT_EQ(OverlayPointMap::ePending, OverlayMapFetch::load(owner->getEffectInstance(), 0, key, work, &loaded));
        EXPECT_TRUE(loaded == nullptr);
        ASSERT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
        EXPECT_EQ(1, notified.load());
        EXPECT_TRUE(offThread.load());
        const OverlayPointMap::Result expected = succeeds ? OverlayPointMap::eMapped : OverlayPointMap::eUnmappable;
        EXPECT_EQ(expected, OverlayMapFetch::load(owner->getEffectInstance(), 0, key, work, &loaded));
        EXPECT_EQ(succeeds, loaded != nullptr);
        if (loaded) {
            EXPECT_EQ(7, *static_cast<const int*>(loaded.get()));
        }
        // Another viewer's overlay finds it while the first holds it.
        std::shared_ptr<const void> again;
        EXPECT_EQ(expected, OverlayMapFetch::load(owner->getEffectInstance(), 0, key, work, &again));
        EXPECT_TRUE(loaded == again);
        ASSERT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
        EXPECT_EQ(1, runs.load());

        const std::weak_ptr<const void> released = loaded;
        loaded.reset();
        again.reset();
        EXPECT_TRUE(released.expired());
    }
    QObject::disconnect(connection);
}

TEST_F(OverlayPointMapTest, ProjectResetAbortsAFetchInFlight)
{
    NodePtr field = createNodeAtMajor(getApp(), kTestPluginIDOverlayBlocking, -1);
    NodePtr source = dot(40, 30);
    NodePtr idistort = node(PLUGINID_NATRON_IDISTORT, PLUGIN_MAJOR_NATRON_IDISTORT, source, kIDistortInputSource);
    ASSERT_TRUE(field && source && idistort);
    connectNodes(field, idistort, kIDistortInputUV, true);

    blockingRenderStarted = false;
    blockingRenderAborted = false;
    std::atomic<int> notified(0);
    const QMetaObject::Connection connection = QObject::connect(idistort.get(), &Node::overlayMapChanged, [&notified]() { ++notified; });

    OverlayMapFetch::Channel channel;
    channel.layer = ImageLayerDesc::getRGBAComponents();
    channel.index = 0;
    OverlayPointMap::Result result = OverlayPointMap::eMapped;
    EXPECT_FALSE(bool(OverlayMapFetch::fetch(idistort->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), std::vector<OverlayMapFetch::Channel>(1, channel), &result)));
    EXPECT_EQ(OverlayPointMap::ePending, result);
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kFetchTimeoutMs);
    while (!blockingRenderStarted && (std::chrono::steady_clock::now() < deadline)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(blockingRenderStarted.load());

    const std::chrono::steady_clock::time_point resetStart = std::chrono::steady_clock::now();
    field.reset();
    source.reset();
    idistort.reset();
    resetProject();
    EXPECT_LT(std::chrono::steady_clock::now() - resetStart, kBlockingRenderLimit);
    EXPECT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
    EXPECT_TRUE(blockingRenderAborted.load());
    EXPECT_EQ(0, notified.load());
    QObject::disconnect(connection);
}

TEST_F(OverlayPointMapTest, DestroyingAnUpstreamNodeAbortsAFetchRenderingThroughIt)
{
    NodePtr field = createNodeAtMajor(getApp(), kTestPluginIDOverlayBlocking, -1);
    NodePtr source = dot(40, 30);
    NodePtr idistort = node(PLUGINID_NATRON_IDISTORT, PLUGIN_MAJOR_NATRON_IDISTORT, source, kIDistortInputSource);
    NodePtr relay = node(PLUGINID_NATRON_IDISTORT, PLUGIN_MAJOR_NATRON_IDISTORT, field, kIDistortInputSource);
    ASSERT_TRUE(field && source && idistort && relay);
    connectNodes(relay, idistort, kIDistortInputUV, true);

    blockingRenderStarted = false;
    blockingRenderAborted = false;
    OverlayMapFetch::Channel channel;
    channel.layer = ImageLayerDesc::getRGBAComponents();
    channel.index = 0;
    OverlayPointMap::Result result = OverlayPointMap::eMapped;
    const std::vector<OverlayMapFetch::Channel> channels(1, channel);
    EXPECT_FALSE(bool(OverlayMapFetch::fetch(idistort->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), channels, &result)));
    EXPECT_EQ(OverlayPointMap::ePending, result);
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kFetchTimeoutMs);
    while (!blockingRenderStarted && (std::chrono::steady_clock::now() < deadline)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(blockingRenderStarted.load());
    EXPECT_TRUE(OverlayMapFetch::hasAppFetches(getApp().get()));

    // The fetch renders the field through the relay, so the field is neither its owner nor its direct input.
    const std::chrono::steady_clock::time_point destroyStart = std::chrono::steady_clock::now();
    field->destroyNode(true, false);
    EXPECT_LT(std::chrono::steady_clock::now() - destroyStart, kBlockingRenderLimit);
    EXPECT_TRUE(blockingRenderAborted.load());
    EXPECT_FALSE(OverlayMapFetch::hasAppFetches(getApp().get()));
    EXPECT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
}

TEST_F(OverlayPointMapTest, DestroyingAnUpstreamNodeKeepsOtherMapsAndTellsTheAbortedOwner)
{
    NodePtr field = constant(0.25, 0.5, 0., 1.);
    NodePtr source = dot(40, 30);
    NodePtr kept = node(PLUGINID_NATRON_IDISTORT, PLUGIN_MAJOR_NATRON_IDISTORT, source, kIDistortInputSource);
    NodePtr blocking = createNodeAtMajor(getApp(), kTestPluginIDOverlayBlocking, -1);
    NodePtr relay = node(PLUGINID_NATRON_IDISTORT, PLUGIN_MAJOR_NATRON_IDISTORT, blocking, kIDistortInputSource);
    NodePtr aborted = node(PLUGINID_NATRON_IDISTORT, PLUGIN_MAJOR_NATRON_IDISTORT, source, kIDistortInputSource);
    ASSERT_TRUE(field && source && kept && blocking && relay && aborted);
    connectNodes(field, kept, kIDistortInputUV, true);
    connectNodes(relay, aborted, kIDistortInputUV, true);

    OverlayMapFetch::Channel channel;
    channel.layer = ImageLayerDesc::getRGBAComponents();
    channel.index = 0;
    const std::vector<OverlayMapFetch::Channel> channels(1, channel);
    OverlayPointMap::Result result = OverlayPointMap::eMapped;
    EXPECT_FALSE(bool(OverlayMapFetch::fetch(kept->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), channels, &result)));
    ASSERT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
    ASSERT_TRUE(bool(OverlayMapFetch::fetch(kept->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), channels, &result)));
    ASSERT_EQ(OverlayPointMap::eMapped, result);

    blockingRenderStarted = false;
    blockingRenderAborted = false;
    std::atomic<int> notified(0);
    const QMetaObject::Connection connection = QObject::connect(aborted.get(), &Node::overlayMapChanged, [&notified]() { ++notified; });
    EXPECT_FALSE(bool(OverlayMapFetch::fetch(aborted->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), channels, &result)));
    EXPECT_EQ(OverlayPointMap::ePending, result);
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kFetchTimeoutMs);
    while (!blockingRenderStarted && (std::chrono::steady_clock::now() < deadline)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(blockingRenderStarted.load());

    blocking->destroyNode(true, false);
    EXPECT_TRUE(blockingRenderAborted.load());
    EXPECT_GE(notified.load(), 1);
    QObject::disconnect(connection);

    // The map read nothing of the destroyed node, so it is still served without a fetch.
    result = OverlayPointMap::ePending;
    EXPECT_TRUE(bool(OverlayMapFetch::fetch(kept->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), channels, &result)));
    EXPECT_EQ(OverlayPointMap::eMapped, result);
    EXPECT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
}

TEST_F(OverlayPointMapTest, FetchDuringATeardownIsPendingAndTellsTheOwnerWhenItEnds)
{
    NodePtr field = constant(0.25, 0.5, 0., 1.);
    NodePtr source = dot(40, 30);
    NodePtr idistort = node(PLUGINID_NATRON_IDISTORT, PLUGIN_MAJOR_NATRON_IDISTORT, source, kIDistortInputSource);
    ASSERT_TRUE(field && source && idistort);
    connectNodes(field, idistort, kIDistortInputUV, true);

    OverlayMapFetch::Channel red;
    red.layer = ImageLayerDesc::getRGBAComponents();
    red.index = 0;
    OverlayMapFetch::Channel green = red;
    green.index = 1;
    const std::vector<OverlayMapFetch::Channel> cached(1, red);
    const std::vector<OverlayMapFetch::Channel> uncached(1, green);
    OverlayPointMap::Result result = OverlayPointMap::eMapped;
    EXPECT_FALSE(bool(OverlayMapFetch::fetch(idistort->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), cached, &result)));
    ASSERT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));

    std::atomic<int> notified(0);
    const QMetaObject::Connection connection = QObject::connect(idistort.get(), &Node::overlayMapChanged, [&notified]() { ++notified; });
    const AppInstance* app = getApp().get();
    OverlayMapFetch::beginAppTeardown(app);
    result = OverlayPointMap::ePending;
    EXPECT_TRUE(bool(OverlayMapFetch::fetch(idistort->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), cached, &result)));
    EXPECT_EQ(OverlayPointMap::eMapped, result);
    EXPECT_FALSE(bool(OverlayMapFetch::fetch(idistort->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), uncached, &result)));
    EXPECT_EQ(OverlayPointMap::ePending, result);
    EXPECT_FALSE(OverlayMapFetch::hasAppFetches(app));
    EXPECT_EQ(0, notified.load());
    OverlayMapFetch::endAppTeardown(app);
    EXPECT_GE(notified.load(), 1);
    QObject::disconnect(connection);

    EXPECT_FALSE(bool(OverlayMapFetch::fetch(idistort->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), uncached, &result)));
    ASSERT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
    EXPECT_TRUE(bool(OverlayMapFetch::fetch(idistort->getEffectInstance(), kIDistortInputUV, kTime, ViewIdx(0), uncached, &result)));
    EXPECT_EQ(OverlayPointMap::eMapped, result);
}

TEST_F(OverlayPointMapTest, ITransformIsAMatrixUntilAMapIsConnected)
{
    NodePtr source = dot(40, 30);
    NodePtr itransform = node(PLUGINID_NATRON_ITRANSFORM, PLUGIN_MAJOR_NATRON_ITRANSFORM, source, kIWarpInputSource);
    ASSERT_TRUE(source && itransform);
    ASSERT_TRUE(setKnobValues(itransform, kTransformNodeParamTranslate, { 10., 0. }));

    EXPECT_EQ(OverlayPointMap::eKindMatrix, kind(itransform));
    Point q;
    ASSERT_EQ(OverlayPointMap::eMapped, map(itransform, OverlayPointMap::eDirectionForward, pt(20., 20.), &q));
    EXPECT_NEAR(30., q.x, 1e-9);
    EXPECT_NEAR(20., q.y, 1e-9);
    expectRoundTrip(itransform, pt(20., 20.), 1e-9);

    NodePtr half = constant(1., 1., 1., 0.5);
    ASSERT_TRUE(bool(half));
    connectNodes(half, itransform, kIWarpInputMap, true);
    EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(itransform));
    Point back = pt(70., 50.);
    ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(itransform, OverlayPointMap::eDirectionInverse, pt(70., 50.), &back));
    EXPECT_NEAR(65., back.x, 1e-6);
    EXPECT_NEAR(50., back.y, 1e-6);
    expectRoundTrip(itransform, pt(40., 30.), 1e-4);
}

TEST_F(OverlayPointMapTest, ICornerPinWithoutAMapIsItsMatrix)
{
    NodePtr source = dot(40, 30);
    NodePtr pin = node(PLUGINID_NATRON_ICORNERPIN, PLUGIN_MAJOR_NATRON_ICORNERPIN, source, kIWarpInputSource);
    ASSERT_TRUE(source && pin);
    setCorners(pin, kCornersFrom, kCornersTo);

    EXPECT_EQ(OverlayPointMap::eKindMatrix, kind(pin));
    for (int i = 0; i < 4; ++i) {
        Point q;
        ASSERT_EQ(OverlayPointMap::eMapped, map(pin, OverlayPointMap::eDirectionForward, kCornersFrom[i], &q)) << i;
        EXPECT_NEAR(kCornersTo[i].x, q.x, 1e-6) << i;
        EXPECT_NEAR(kCornersTo[i].y, q.y, 1e-6) << i;
    }
}

TEST_F(OverlayPointMapTest, MatrixNodesDotsFollowTheirMaps)
{
    struct MatrixCase {
        const char* id;
        int major;
        std::function<void(const NodePtr&)> setup;
    };
    const std::vector<MatrixCase> cases = {
        { PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, [](const NodePtr& n) {
             EXPECT_TRUE(setKnobValues(n, kTransformNodeParamCenter, { 64., 48. }));
             EXPECT_TRUE(setKnobValues(n, kTransformNodeParamTranslate, { 6.5, -4. }));
             EXPECT_TRUE(setKnobValues(n, kTransformNodeParamRotate, { 20. }));
             EXPECT_TRUE(setKnobValues(n, kTransformNodeParamScale, { 1.3, 1.3 }));
         } },
        { PLUGINID_NATRON_CORNERPIN, PLUGIN_MAJOR_NATRON_CORNERPIN, [this](const NodePtr& n) {
             setCorners(n, kCornersFrom, kCornersTo);
         } },
        { PLUGINID_NATRON_REFORMAT, PLUGIN_MAJOR_NATRON_REFORMAT, [](const NodePtr& n) {
             EXPECT_TRUE(setKnobValue(n, kReformatParamType, std::string(kReformatParamTypeOptionScale)));
             EXPECT_TRUE(setKnobValues(n, kReformatParamScale, { 0.75, 0.75 }));
         } },
        { PLUGINID_NATRON_CROP, PLUGIN_MAJOR_NATRON_CROP, [](const NodePtr& n) {
             EXPECT_TRUE(setKnobValue(n, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
             EXPECT_TRUE(setKnobValues(n, kNativeGeneratorParamBottomLeft, { 16., 12. }));
             EXPECT_TRUE(setKnobValues(n, kNativeGeneratorParamSize, { 96., 72. }));
             EXPECT_TRUE(setKnobValues(n, kCropParamSoftness, { 0. }));
             EXPECT_TRUE(setKnobValues(n, kCropParamReformat, { 1. }));
         } },
        { PLUGINID_NATRON_MIRROR, PLUGIN_MAJOR_NATRON_MIRROR, [](const NodePtr& n) {
             EXPECT_TRUE(setKnobValues(n, kMirrorParamFlip, { 1. }));
         } },
        { PLUGINID_NATRON_POSITION, PLUGIN_MAJOR_NATRON_POSITION, [](const NodePtr& n) {
             EXPECT_TRUE(setKnobValues(n, kPositionParamTranslate, { 7., -5. }));
         } },
        { PLUGINID_NATRON_ICORNERPIN, PLUGIN_MAJOR_NATRON_ICORNERPIN, [this](const NodePtr& n) {
             setCorners(n, kCornersFrom, kCornersTo);
         } },
    };
    for (const MatrixCase& c : cases) {
        SCOPED_TRACE(c.id);
        resetProject();
        // Reformat's Scale sizes its output from the source's region, so the dot spans the format.
        NodePtr source = formatDot();
        NodePtr n = node(c.id, c.major, source);
        ASSERT_TRUE(source && n);
        c.setup(n);
        bilinear(n);
        EXPECT_EQ(OverlayPointMap::eKindMatrix, kind(n));
        Point q;
        EXPECT_EQ(OverlayPointMap::eMapped, map(n, OverlayPointMap::eDirectionForward, kDotCentre, &q));
        expectDotFollowsMap(n, kDotCentre, 0.5);
        expectRoundTrip(n, pt(30., 25.), 1e-9);
    }
}

namespace {
// The chain folded leg by leg through each node's mapOverlayPoint_public, one point at a time.
OverlayPointMap::Result
foldPerPoint(const OverlayPointMap::OverlayMapChain& chain,
             const Point& in,
             Point* out)
{
    Point p = in;
    bool mapped = false;

    for (const OverlayPointMap::Leg& leg : chain.legs()) {
        const EffectInstancePtr effect = leg.effect.lock();
        if (!effect) {
            return OverlayPointMap::eUnmappable;
        }
        Point next = p;
        const OverlayPointMap::Result result = effect->mapOverlayPoint_public(kTime, ViewIdx(0), leg.inputNb, leg.direction, p, &next);
        if ((result == OverlayPointMap::eUnmappable) || (result == OverlayPointMap::ePending)) {
            return result;
        }
        if (result == OverlayPointMap::eMapped) {
            mapped = true;
            p = next;
        }
    }
    *out = p;

    return mapped ? OverlayPointMap::eMapped : OverlayPointMap::eIdentity;
}

// Points around the warped region of the dot fixtures, inside the 128x96 format both ways.
const Point kPreparedPoints[] = { { 35., 25. }, { 40.5, 30.5 }, { 48.25, 38.75 }, { 64., 48. }, { 80., 60. } };
} // namespace

class PreparedOverlayMapTest
    : public OverlayPointMapTest {
protected:
    // dot -> LensDistortion -> SplineWarp -> STMap, with the STMap's UV copy fetched.
    void build()
    {
        source = dot(40, 30);
        lens = node(PLUGINID_NATRON_LENSDISTORTION, PLUGIN_MAJOR_NATRON_LENSDISTORTION, source, kLensDistortionInputSource);
        warp = node(PLUGINID_NATRON_SPLINEWARP, PLUGIN_MAJOR_NATRON_SPLINEWARP, lens, kSplineWarpInputSource);
        NodePtr uv = createNodeAtMajor(getApp(), kTestPluginIDOverlayUV, -1);
        stmap = node(PLUGINID_NATRON_STMAP, PLUGIN_MAJOR_NATRON_STMAP);
        ASSERT_TRUE(source && lens && warp && uv && stmap);
        ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamModel, std::string(kLensDistortionModelPFBarrel)));
        ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.1 }));
        ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamBoundaryBBox, { 0. }));
        ASSERT_TRUE(bool(SplineWarpTestCurves::linkQuad(SplineWarpTestCurves::contextOf(warp), 40., 30., 16., 30., 0.)));
        connectNodes(uv, stmap, kSTMapInputUV, true);
        connectNodes(warp, stmap, kSTMapInputSource, true);
        ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelU, "rgba.R"));
        ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelV, "rgba.G"));
        Point q = kDotCentre;
        ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(stmap, OverlayPointMap::eDirectionForward, kDotCentre, &q, kSTMapInputSource));
    }

    static OverlayPointMap::OverlayMapChain chainOf(const std::vector<std::pair<NodePtr, int>>& legs)
    {
        OverlayPointMap::OverlayMapChain chain;

        for (const std::pair<NodePtr, int>& leg : legs) {
            chain.append(leg.first->getEffectInstance(), leg.second, OverlayPointMap::eDirectionForward);
        }

        return chain;
    }

    OverlayPointMap::OverlayMapChain threeLegs() const
    {
        return chainOf({ { lens, kLensDistortionInputSource }, { warp, kSplineWarpInputSource }, { stmap, kSTMapInputSource } });
    }

    // The chain and its inverse map every point as the per-point fold does, within tolerance.
    static void expectPreparedMatchesPerPoint(const OverlayPointMap::OverlayMapChain& chain,
                                              const char* what)
    {
        const OverlayPointMap::OverlayMapChain back = chain.inverted();
        int mapped = 0;

        for (const Point& p : kPreparedPoints) {
            Point expected = p;
            const OverlayPointMap::Result perPoint = foldPerPoint(chain, p, &expected);
            Point prepared = p;
            ASSERT_EQ(perPoint, chain.mapPoint(kTime, ViewIdx(0), p, &prepared)) << what << " at " << p.x << "," << p.y;
            if (perPoint != OverlayPointMap::eMapped) {
                continue;
            }
            ++mapped;
            EXPECT_LE(dist(expected, prepared), 1e-6) << what << " at " << p.x << "," << p.y;

            Point expectedBack = prepared;
            const OverlayPointMap::Result perPointBack = foldPerPoint(back, prepared, &expectedBack);
            Point preparedBack = prepared;
            ASSERT_EQ(perPointBack, back.mapPoint(kTime, ViewIdx(0), prepared, &preparedBack)) << what << " back from " << prepared.x << "," << prepared.y;
            if (perPointBack == OverlayPointMap::eMapped) {
                EXPECT_LE(dist(expectedBack, preparedBack), 1e-6) << what << " back from " << prepared.x << "," << prepared.y;
            }
        }
        EXPECT_GT(mapped, 0) << what;
    }

    NodePtr source;
    NodePtr lens;
    NodePtr warp;
    NodePtr stmap;
};

TEST_F(PreparedOverlayMapTest, PreparedLegsMatchThePerPointMaps)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    expectPreparedMatchesPerPoint(chainOf({ { lens, kLensDistortionInputSource } }), "lens");
    expectPreparedMatchesPerPoint(chainOf({ { warp, kSplineWarpInputSource } }), "spline warp");
    expectPreparedMatchesPerPoint(chainOf({ { stmap, kSTMapInputSource } }), "stmap");
    expectPreparedMatchesPerPoint(threeLegs(), "lens, spline warp and stmap");
}

TEST_F(PreparedOverlayMapTest, KnobChangeReplacesThePreparedMap)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    const OverlayPointMap::OverlayMapChain chain = chainOf({ { lens, kLensDistortionInputSource } });
    const U64 before = chain.hash();
    const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = chain.prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(prepared));
    EXPECT_EQ(prepared.get(), chain.prepare(kTime, ViewIdx(0)).get());
    const Point p = pt(20., 20.);
    Point first = p;
    ASSERT_EQ(OverlayPointMap::eMapped, chain.mapPoint(kTime, ViewIdx(0), p, &first));

    ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.2 }));
    EXPECT_NE(before, chain.hash());
    EXPECT_NE(prepared.get(), chain.prepare(kTime, ViewIdx(0)).get());
    Point second = p;
    ASSERT_EQ(OverlayPointMap::eMapped, chain.mapPoint(kTime, ViewIdx(0), p, &second));
    EXPECT_GT(dist(first, second), 1e-3);
    Point expected = p;
    ASSERT_EQ(OverlayPointMap::eMapped, foldPerPoint(chain, p, &expected));
    EXPECT_LE(dist(expected, second), 1e-6);
}

TEST_F(PreparedOverlayMapTest, ConcurrentMappingAgrees)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    const OverlayPointMap::OverlayMapChain chain = threeLegs();
    const OverlayPointMap::OverlayMapChain back = chain.inverted();
    const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = chain.prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(prepared));
    ASSERT_TRUE(prepared->settled());
    const OverlayPointMap::PreparedOverlayMapChainConstPtr preparedBack = back.prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(preparedBack));

    const std::size_t n = sizeof(kPreparedPoints) / sizeof(kPreparedPoints[0]);
    std::vector<Point> expected(2 * n);
    std::vector<OverlayPointMap::Result> expectedResults(2 * n);
    for (std::size_t i = 0; i < n; ++i) {
        expected[i] = kPreparedPoints[i];
        expectedResults[i] = prepared->mapPoint(kPreparedPoints[i], &expected[i]);
        expected[n + i] = expected[i];
        expectedResults[n + i] = preparedBack->mapPoint(expected[i], &expected[n + i]);
    }

    const int kThreads = 8;
    std::vector<std::vector<Point>> got(kThreads, std::vector<Point>(2 * n));
    std::vector<std::vector<OverlayPointMap::Result>> results(kThreads, std::vector<OverlayPointMap::Result>(2 * n, OverlayPointMap::eUnmappable));
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.push_back(std::thread([&, t]() {
            for (int round = 0; round < 20; ++round) {
                for (std::size_t i = 0; i < n; ++i) {
                    Point q = kPreparedPoints[i];
                    // Half the threads go through the chain, which finds the prepared legs kept.
                    results[t][i] = (t % 2) ? chain.mapPoint(kTime, ViewIdx(0), kPreparedPoints[i], &q) : prepared->mapPoint(kPreparedPoints[i], &q);
                    got[t][i] = q;
                    Point r = expected[i];
                    results[t][n + i] = (t % 2) ? back.mapPoint(kTime, ViewIdx(0), expected[i], &r) : preparedBack->mapPoint(expected[i], &r);
                    got[t][n + i] = r;
                }
            }
        }));
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    int mapped = 0;
    for (std::size_t i = 0; i < 2 * n; ++i) {
        mapped += (expectedResults[i] == OverlayPointMap::eMapped) ? 1 : 0;
    }
    EXPECT_GT(mapped, 0);
    for (int t = 0; t < kThreads; ++t) {
        for (std::size_t i = 0; i < 2 * n; ++i) {
            EXPECT_EQ(expectedResults[i], results[t][i]) << "thread " << t << " point " << i;
            if (expectedResults[i] == OverlayPointMap::eMapped) {
                EXPECT_EQ(expected[i].x, got[t][i].x) << "thread " << t << " point " << i;
                EXPECT_EQ(expected[i].y, got[t][i].y) << "thread " << t << " point " << i;
            }
        }
    }
    EXPECT_EQ(prepared.get(), chain.prepare(kTime, ViewIdx(0)).get());
}

TEST_F(PreparedOverlayMapTest, ConcurrentPrepareBuildsEachLegOnce)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    const OverlayPointMap::OverlayMapChain chain = threeLegs();
    ASSERT_TRUE(bool(chain.prepare(kTime, ViewIdx(0))));
    ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.2 }));

    const int kThreads = 8;
    std::vector<OverlayPointMap::PreparedOverlayMapChainConstPtr> got(kThreads);
    std::atomic<bool> go { false };
    const unsigned long long before = OverlayPointMap::preparedLegCount();
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.push_back(std::thread([&, t]() {
            while (!go.load()) {
                std::this_thread::yield();
            }
            got[t] = chain.prepare(kTime, ViewIdx(0));
        }));
    }
    go = true;
    for (std::thread& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(chain.legs().size(), (std::size_t)(OverlayPointMap::preparedLegCount() - before));
    ASSERT_TRUE(bool(got[0]));
    EXPECT_TRUE(got[0]->settled());
    for (int t = 1; t < kThreads; ++t) {
        EXPECT_EQ(got[0].get(), got[t].get()) << "thread " << t;
    }
}

// A caller that finds the chain being prepared is called with it when it is ready instead of
// waiting for it, and the legs are still prepared once.
TEST_F(PreparedOverlayMapTest, PrepareOrDeferCallsEveryWaiterWithThePreparedChain)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    const OverlayPointMap::OverlayMapChain chain = threeLegs();
    ASSERT_TRUE(bool(chain.prepare(kTime, ViewIdx(0))));
    ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.2 }));

    const int kThreads = 8;
    std::mutex mutex;
    std::condition_variable doneCondition;
    int finished = 0;
    std::vector<OverlayPointMap::PreparedOverlayMapChainConstPtr> got(kThreads);
    const auto finish = [&](int t,
                            const OverlayPointMap::PreparedOverlayMapChainConstPtr& ready) {
        std::lock_guard<std::mutex> lock(mutex);
        got[t] = ready;
        ++finished;
        doneCondition.notify_all();
    };
    std::function<void(int)> attempt = [&](int t) {
        bool deferred = false;
        const OverlayPointMap::OverlayMapChain::PreparedFn then = [&, t](const OverlayPointMap::PreparedOverlayMapChainConstPtr& prepared,
                                                                         bool retry) {
            if (retry) {
                attempt(t);
            } else {
                finish(t, prepared);
            }
        };
        const OverlayPointMap::PreparedOverlayMapChainConstPtr ready = chain.prepareOrDefer(kTime, ViewIdx(0), 0, then, &deferred);
        if (!deferred) {
            finish(t, ready);
        }
    };
    std::atomic<bool> go { false };
    const unsigned long long before = OverlayPointMap::preparedLegCount();
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.push_back(std::thread([&, t]() {
            while (!go.load()) {
                std::this_thread::yield();
            }
            attempt(t);
        }));
    }
    go = true;
    for (std::thread& thread : threads) {
        thread.join();
    }
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(doneCondition.wait_for(lock, std::chrono::milliseconds(kFetchTimeoutMs), [&]() { return finished == kThreads; }));
    }

    EXPECT_EQ(chain.legs().size(), (std::size_t)(OverlayPointMap::preparedLegCount() - before));
    ASSERT_TRUE(bool(got[0]));
    EXPECT_TRUE(got[0]->settled());
    for (int t = 1; t < kThreads; ++t) {
        EXPECT_EQ(got[0].get(), got[t].get()) << "thread " << t;
    }
    EXPECT_EQ(got[0].get(), chain.prepare(kTime, ViewIdx(0)).get());
}

TEST_F(PreparedOverlayMapTest, PreparedIfReadyNeverPreparesAndABackgroundPrepareFillsIt)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    const OverlayPointMap::OverlayMapChain chain = threeLegs();
    const unsigned long long before = OverlayPointMap::preparedLegCount();
    EXPECT_FALSE(bool(chain.preparedIfReady(kTime, ViewIdx(0))));
    EXPECT_FALSE(bool(chain.preparedIfReady(kTime, ViewIdx(0), true)));
    EXPECT_EQ(before, OverlayPointMap::preparedLegCount());
    EXPECT_TRUE(chain.sameLegs(threeLegs()));
    EXPECT_FALSE(chain.sameLegs(chainOf({ { lens, kLensDistortionInputSource } })));

    chain.prepareInBackground(kTime, ViewIdx(0));
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kFetchTimeoutMs);
    OverlayPointMap::PreparedOverlayMapChainConstPtr ready;
    while (!(ready = chain.preparedIfReady(kTime, ViewIdx(0))) && (std::chrono::steady_clock::now() < deadline)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(bool(ready));
    ASSERT_TRUE(ready->settled());
    while (chain.isPreparing() && (std::chrono::steady_clock::now() < deadline)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_FALSE(chain.isPreparing());
    EXPECT_EQ(ready.get(), chain.prepare(kTime, ViewIdx(0)).get());
}

TEST_F(PreparedOverlayMapTest, DeferredWaiterRunsOffThePreparingThread)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    const OverlayPointMap::OverlayMapChain chain = threeLegs();
    std::atomic<bool> workerDone(false);
    std::thread::id workerId;
    std::thread worker([&]() {
        (void)chain.prepare(kTime, ViewIdx(0));
        workerDone = true;
    });
    workerId = worker.get_id();
    while (!chain.isPreparing() && !workerDone.load()) {
        std::this_thread::yield();
    }

    std::mutex mutex;
    std::condition_variable doneCondition;
    bool called = false;
    std::thread::id calledOn;
    bool deferred = false;
    const OverlayPointMap::OverlayMapChain::PreparedFn then = [&](const OverlayPointMap::PreparedOverlayMapChainConstPtr& /*prepared*/,
                                                                  bool /*retry*/) {
        std::lock_guard<std::mutex> lock(mutex);
        calledOn = std::this_thread::get_id();
        called = true;
        doneCondition.notify_all();
    };
    (void)chain.prepareOrDefer(kTime, ViewIdx(0), 0, then, &deferred);
    if (deferred) {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(doneCondition.wait_for(lock, std::chrono::milliseconds(kFetchTimeoutMs), [&]() { return called; }));
        EXPECT_NE(workerId, calledOn);
        EXPECT_NE(std::this_thread::get_id(), calledOn);
    }
    worker.join();
}

// The warp leg keeps its field across an upstream edit, so it must still follow its own warp.
TEST_F(PreparedOverlayMapTest, SplineWarpLegFollowsItsWarpAcrossUpstreamEdits)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    const OverlayPointMap::OverlayMapChain chain = chainOf({ { warp, kSplineWarpInputSource } });
    const Point p = pt(36., 26.);
    const auto mapped = [&](const char* what) {
        Point prepared = p;
        EXPECT_EQ(OverlayPointMap::eMapped, chain.mapPoint(kTime, ViewIdx(0), p, &prepared)) << what;
        Point expected = p;
        EXPECT_EQ(OverlayPointMap::eMapped, foldPerPoint(chain, p, &expected)) << what;
        EXPECT_LE(dist(expected, prepared), 1e-6) << what;

        return prepared;
    };
    const Point first = mapped("first");
    EXPECT_GT(dist(first, p), 1.);

    const U64 hash = chain.hash();
    ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.2 }));
    EXPECT_NE(hash, chain.hash());
    const Point upstream = mapped("after the upstream edit");
    EXPECT_LE(dist(first, upstream), 1e-6);

    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamAmount, { 0.5 }));
    const Point halved = mapped("at half the amount");
    EXPECT_GT(dist(first, halved), 1e-3);
}

// Every point of a chain mapped on the global pool, some far outside the warp's field.
static std::vector<Point>
mapOnPool(const OverlayPointMap::PreparedOverlayMapChainConstPtr& prepared,
          const std::vector<Point>& points,
          std::vector<int>* usable)
{
    std::vector<Point> out(points.size());

    usable->assign(points.size(), 0);
    parallelForOnGlobalPool((int)points.size(), QThreadPool::globalInstance()->maxThreadCount(), [&](int i) {
        Point q = points[i];
        std::vector<Point> seeds;
        const OverlayPointMap::Result r = prepared->mapPoint(points[i], &q, &seeds);

        out[i] = q;
        (*usable)[i] = OverlayPointMap::isUsable(r) ? 1 : 0;
    });

    return out;
}

// The pool threads keep a solved tile of a warp's out-of-field inverse between calls; a graph
// torn down and built again must not meet a tile of the old one.
TEST_F(OverlayPointMapTest, PoolMappingSurvivesTheWarpBeingRebuilt)
{
    std::vector<Point> points;
    for (int i = 0; i < 400; ++i) {
        points.push_back(pt(-300. + 3. * (i % 40), -200. + 4. * (i / 40)));
    }
    points.push_back(pt(48.5, 38.5));

    std::vector<std::vector<Point>> results;
    for (int round = 0; round < 3; ++round) {
        NodePtr source = dot(48, 38);
        NodePtr warp = node(PLUGINID_NATRON_SPLINEWARP, PLUGIN_MAJOR_NATRON_SPLINEWARP, source, kSplineWarpInputSource);
        ASSERT_TRUE(source && warp);
        ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamBoundaryBBox, { 0. }));
        ASSERT_TRUE(bool(SplineWarpTestCurves::linkQuad(SplineWarpTestCurves::contextOf(warp), 40., 30., 16., 30., 0.)));
        OverlayPointMap::OverlayMapChain chain;
        chain.append(warp->getEffectInstance(), kSplineWarpInputSource, OverlayPointMap::eDirectionForward);
        const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = chain.prepare(kTime, ViewIdx(0));
        ASSERT_TRUE(bool(prepared));

        std::vector<int> usable;
        results.push_back(mapOnPool(prepared, points, &usable));
        const std::vector<Point>& first = results.front();
        for (std::size_t i = 0; i < points.size(); ++i) {
            EXPECT_LE(dist(first[i], results.back()[i]), 1e-9) << "round " << round << " point " << i;
        }

        warp->destroyNode(false, false);
        source->destroyNode(false, false);
    }
}

namespace {
OverlayDrawList::Point
listPoint(double x,
          double y)
{
    OverlayDrawList::Point p;

    p.x = x;
    p.y = y;

    return p;
}

std::vector<OverlayDrawList::Point>
primitivePointsOf(const OverlayDrawList& list,
                  std::size_t index)
{
    const OverlayDrawList::Primitive& p = list.primitives()[index];

    return std::vector<OverlayDrawList::Point>(list.points().begin() + p.first, list.points().begin() + p.first + p.count);
}

void
expectSamePoints(const std::vector<OverlayDrawList::Point>& expected,
                 const std::vector<OverlayDrawList::Point>& got,
                 const char* what)
{
    ASSERT_EQ(expected.size(), got.size()) << what;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(expected[i].x, got[i].x) << what << " point " << i;
        EXPECT_EQ(expected[i].y, got[i].y) << what << " point " << i;
    }
}

// Three deformable curves, the middle one at offset, in the warped region of the dot fixtures.
void
buildCurves(OverlayDrawList* list,
            double offset)
{
    list->clear();
    list->addPolyline({ listPoint(30., 20.), listPoint(50., 22.), listPoint(60., 40.) }, false);
    list->addPolyline({ listPoint(35. + offset, 45.), listPoint(55. + offset, 50.), listPoint(70. + offset, 30.) }, false);
    list->addPolyline({ listPoint(25., 60.), listPoint(45., 62.), listPoint(65., 70.) }, true);
}
} // namespace

TEST_F(PreparedOverlayMapTest, MappedCopyMatchesPerPointMapping)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    const OverlayPointMap::OverlayMapChain chain = chainOf({ { lens, kLensDistortionInputSource } });
    const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = chain.prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(prepared));

    OverlayDrawList list;
    list.addPoints({ listPoint(35., 25.), listPoint(64., 48.) });
    list.addHandle(3, 48.25, 38.75);
    list.addText(80., 60., "label");
    OverlayDrawList::AnchoredShape cross;
    list.addAnchoredShape(40.5, 30.5, 1., 0., cross);
    const std::vector<OverlayDrawList::Point> curve = { listPoint(30., 20.), listPoint(50., 22.), listPoint(60., 40.) };
    list.addPolyline(curve, false);

    const double kPixelsPerUnit = 2.;
    OverlayDrawList mapped;
    bool pending = false;
    OverlayDrawListMap::mapList(*prepared, list, OverlayDrawListMap::kDefaultTolerancePx, kPixelsPerUnit, &mapped, &pending);
    EXPECT_FALSE(pending);
    ASSERT_EQ(list.primitives().size(), mapped.primitives().size());

    // Anchors land where the chain maps them one by one, and keep their handle id and text.
    for (std::size_t i = 0; i < 4; ++i) {
        const std::vector<OverlayDrawList::Point> sourcePoints = primitivePointsOf(list, i);
        const std::vector<OverlayDrawList::Point> mappedPoints = primitivePointsOf(mapped, i);
        ASSERT_EQ(sourcePoints.size(), mappedPoints.size()) << "primitive " << i;
        for (std::size_t j = 0; j < sourcePoints.size(); ++j) {
            Point expected = pt(sourcePoints[j].x, sourcePoints[j].y);
            ASSERT_EQ(OverlayPointMap::eMapped, foldPerPoint(chain, expected, &expected));
            EXPECT_LE(dist(expected, pt(mappedPoints[j].x, mappedPoints[j].y)), 1e-6) << "primitive " << i << " point " << j;
        }
    }
    EXPECT_EQ(3, mapped.primitives()[1].handleId);
    EXPECT_EQ(std::string("label"), mapped.primitives()[2].text);

    // The anchored shape turns as the chain turns a step of one screen pixel along its direction.
    Point lo = pt(40.5 - 1. / kPixelsPerUnit, 30.5), hi = pt(40.5 + 1. / kPixelsPerUnit, 30.5);
    ASSERT_EQ(OverlayPointMap::eMapped, foldPerPoint(chain, lo, &lo));
    ASSERT_EQ(OverlayPointMap::eMapped, foldPerPoint(chain, hi, &hi));
    const OverlayDrawList::Primitive& shape = mapped.primitives()[3];
    EXPECT_NEAR(std::atan2(hi.y - lo.y, hi.x - lo.x), std::atan2(shape.directionY, shape.directionX), 1e-4);
    EXPECT_GT(std::abs(shape.directionY), 0.);

    // The curve is the chain's own subdivided mapping of it, so it bends with the image.
    std::vector<Point> curvePoints;
    for (const OverlayDrawList::Point& p : curve) {
        curvePoints.push_back(pt(p.x, p.y));
    }
    std::vector<std::vector<Point>> runs;
    prepared->mapPolyline(curvePoints, false, OverlayDrawListMap::kDefaultTolerancePx, kPixelsPerUnit, &runs);
    ASSERT_EQ((std::size_t)1, runs.size());
    const std::vector<OverlayDrawList::Point> mappedCurve = primitivePointsOf(mapped, 4);
    ASSERT_EQ(runs[0].size(), mappedCurve.size());
    EXPECT_GE(mappedCurve.size(), curve.size());
    for (std::size_t j = 0; j < mappedCurve.size(); ++j) {
        EXPECT_EQ(runs[0][j].x, mappedCurve[j].x) << "curve point " << j;
        EXPECT_EQ(runs[0][j].y, mappedCurve[j].y) << "curve point " << j;
    }
    Point end = pt(curve.back().x, curve.back().y);
    ASSERT_EQ(OverlayPointMap::eMapped, foldPerPoint(chain, end, &end));
    EXPECT_LE(dist(end, pt(mappedCurve.back().x, mappedCurve.back().y)), 1e-6);
}

TEST_F(PreparedOverlayMapTest, MapperCachesAndRemapsOnlyTheEditedPrimitive)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    OverlayDrawListMap::Mapper::Request request;
    request.chain = chainOf({ { lens, kLensDistortionInputSource } });
    request.time = kTime;
    request.view = ViewIdx(0);
    request.pixelsPerUnit = 1.;
    const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = request.chain.prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(prepared));

    OverlayDrawListMap::Mapper mapper;
    OverlayDrawList list;
    buildCurves(&list, 0.);
    mapper.update(list, request);
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    EXPECT_EQ(3ULL, mapper.mappingCount());
    const OverlayDrawList& first = mapper.update(list, request);
    EXPECT_TRUE(mapper.complete());
    OverlayDrawList expected;
    OverlayDrawListMap::mapList(*prepared, list, request.tolerancePx, request.pixelsPerUnit, &expected, 0);
    ASSERT_EQ(expected.primitives().size(), first.primitives().size());
    for (std::size_t i = 0; i < expected.primitives().size(); ++i) {
        expectSamePoints(primitivePointsOf(expected, i), primitivePointsOf(first, i), "first mapping");
    }

    // An unchanged key maps nothing again, even for a list rebuilt with the same geometry.
    const unsigned long long firstBuild = first.buildId();
    EXPECT_EQ(firstBuild, mapper.update(list, request).buildId());
    buildCurves(&list, 0.);
    mapper.update(list, request);
    EXPECT_TRUE(mapper.complete());
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    EXPECT_EQ(3ULL, mapper.mappingCount());

    // Moving one curve maps that curve only; until it lands the copy keeps the curve's last mapping.
    const std::vector<OverlayDrawList::Point> before = primitivePointsOf(mapper.mapped(), 1);
    buildCurves(&list, 5.);
    const OverlayDrawList& interim = mapper.update(list, request);
    ASSERT_EQ((std::size_t)3, interim.primitives().size());
    if (!mapper.complete()) {
        expectSamePoints(before, primitivePointsOf(interim, 1), "held mapping");
    }
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    EXPECT_EQ(4ULL, mapper.mappingCount());
    const OverlayDrawList& edited = mapper.update(list, request);
    EXPECT_TRUE(mapper.complete());
    OverlayDrawListMap::mapList(*prepared, list, request.tolerancePx, request.pixelsPerUnit, &expected, 0);
    ASSERT_EQ(expected.primitives().size(), edited.primitives().size());
    for (std::size_t i = 0; i < expected.primitives().size(); ++i) {
        expectSamePoints(primitivePointsOf(expected, i), primitivePointsOf(edited, i), "after the edit");
    }
    EXPECT_GT(std::abs(primitivePointsOf(edited, 1)[0].x - before[0].x), 1.);
}

TEST_F(PreparedOverlayMapTest, MapperTakesLandedCopiesWithoutAssemblingThem)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    OverlayDrawListMap::Mapper::Request request;
    request.chain = chainOf({ { lens, kLensDistortionInputSource } });
    request.chainHash = request.chain.hash();
    request.time = kTime;
    request.view = ViewIdx(0);
    request.pixelsPerUnit = 1.;

    const int kLists = 8;
    std::vector<std::unique_ptr<OverlayDrawListMap::Mapper>> mappers;
    std::vector<OverlayDrawList> lists(kLists);
    for (int m = 0; m < kLists; ++m) {
        buildCurves(&lists[m], 2. * m);
        mappers.emplace_back(new OverlayDrawListMap::Mapper());
        mappers[m]->update(lists[m], request);
    }
    for (int m = 0; m < kLists; ++m) {
        ASSERT_TRUE(mappers[m]->waitForIdle(kFetchTimeoutMs));
        mappers[m]->update(lists[m], request);
        ASSERT_TRUE(mappers[m]->complete());
    }

    // A new key leaves every copy as it was until its mappings land, then one update each takes
    // the copy its job assembled.
    request.time = kTime + 1.;
    std::vector<unsigned long long> assemblies(kLists);
    std::vector<unsigned long long> builds(kLists);
    for (int m = 0; m < kLists; ++m) {
        assemblies[m] = mappers[m]->assemblyCount();
        builds[m] = mappers[m]->update(lists[m], request).buildId();
        EXPECT_FALSE(mappers[m]->complete());
    }
    for (int m = 0; m < kLists; ++m) {
        ASSERT_TRUE(mappers[m]->waitForIdle(kFetchTimeoutMs));
    }
    const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = request.chain.prepare(request.time, ViewIdx(0));
    ASSERT_TRUE(bool(prepared));
    for (int m = 0; m < kLists; ++m) {
        const unsigned long long taken = mappers[m]->takenCount();
        const OverlayDrawList& mapped = mappers[m]->update(lists[m], request);
        EXPECT_TRUE(mappers[m]->complete());
        EXPECT_EQ(assemblies[m], mappers[m]->assemblyCount());
        EXPECT_EQ(taken + 1, mappers[m]->takenCount());
        EXPECT_NE(builds[m], mapped.buildId());
        EXPECT_EQ(6ULL, mappers[m]->mappingCount());
        OverlayDrawList expected;
        OverlayDrawListMap::mapList(*prepared, lists[m], request.tolerancePx, request.pixelsPerUnit, &expected, 0);
        ASSERT_EQ(expected.primitives().size(), mapped.primitives().size());
        for (std::size_t i = 0; i < expected.primitives().size(); ++i) {
            expectSamePoints(primitivePointsOf(expected, i), primitivePointsOf(mapped, i), "taken copy");
        }
    }

    // The hash the request carries is the one the cache is keyed by.
    request.chainHash = request.chain.hash() + 1;
    mappers[0]->update(lists[0], request);
    EXPECT_FALSE(mappers[0]->complete());
    ASSERT_TRUE(mappers[0]->waitForIdle(kFetchTimeoutMs));
    mappers[0]->update(lists[0], request);
    EXPECT_TRUE(mappers[0]->complete());
    EXPECT_EQ(9ULL, mappers[0]->mappingCount());
}

// Each landed copy replaces the one before it whole, whatever it was made from.
TEST_F(PreparedOverlayMapTest, MapperTakesOneLandedCopyAfterAnother)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    OverlayDrawListMap::Mapper::Request request;
    request.chain = chainOf({ { lens, kLensDistortionInputSource } });
    request.chainHash = request.chain.hash();
    request.time = kTime;
    request.view = ViewIdx(0);
    request.pixelsPerUnit = 1.;

    OverlayDrawList list;
    buildCurves(&list, 0.);
    OverlayDrawListMap::Mapper mapper;
    mapper.update(list, request);
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    mapper.update(list, request);
    ASSERT_TRUE(mapper.complete());

    const double strengths[] = { 0.2, 0.05, 0.15 };
    for (double c3 : strengths) {
        ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { c3 }));
        request.chainHash = request.chain.hash();
        mapper.update(list, request);
        ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
        const unsigned long long taken = mapper.takenCount();
        const OverlayDrawList& mapped = mapper.update(list, request);
        ASSERT_TRUE(mapper.complete()) << c3;
        EXPECT_EQ(taken + 1, mapper.takenCount()) << c3;
        const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = request.chain.prepare(request.time, ViewIdx(0));
        ASSERT_TRUE(bool(prepared));
        OverlayDrawList expected;
        OverlayDrawListMap::mapList(*prepared, list, request.tolerancePx, request.pixelsPerUnit, &expected, 0);
        ASSERT_EQ(expected.primitives().size(), mapped.primitives().size()) << c3;
        for (std::size_t i = 0; i < expected.primitives().size(); ++i) {
            expectSamePoints(primitivePointsOf(expected, i), primitivePointsOf(mapped, i), "taken copy");
        }
    }
}

TEST_F(PreparedOverlayMapTest, MapperKeepsAJobAcrossInvalidations)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    OverlayDrawListMap::Mapper::Request request;
    request.chain = chainOf({ { lens, kLensDistortionInputSource } });
    request.time = kTime;
    request.view = ViewIdx(0);
    request.pixelsPerUnit = 1.;

    OverlayDrawListMap::Mapper mapper;
    OverlayDrawList list;
    buildCurves(&list, 0.);
    mapper.update(list, request);
    for (int i = 0; i < 20; ++i) {
        mapper.invalidatePending();
        mapper.update(list, request);
    }
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    EXPECT_EQ(3ULL, mapper.mappingCount());
    mapper.update(list, request);
    EXPECT_TRUE(mapper.complete());
}

TEST_F(OverlayPointMapTest, PendingLegsActAsIdentity)
{
    NodePtr source = dot(40, 30);
    NodePtr lens = node(PLUGINID_NATRON_LENSDISTORTION, PLUGIN_MAJOR_NATRON_LENSDISTORTION, source, kLensDistortionInputSource);
    NodePtr uv = createNodeAtMajor(getApp(), kTestPluginIDOverlayUV, -1);
    NodePtr stmap = node(PLUGINID_NATRON_STMAP, PLUGIN_MAJOR_NATRON_STMAP);
    ASSERT_TRUE(source && lens && uv && stmap);
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamModel, std::string(kLensDistortionModelPFBarrel)));
    ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.1 }));
    connectNodes(uv, stmap, kSTMapInputUV, true);
    connectNodes(lens, stmap, kSTMapInputSource, true);
    ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelU, "rgba.R"));
    ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelV, "rgba.G"));

    OverlayPointMap::OverlayMapChain lensOnly;
    lensOnly.append(lens->getEffectInstance(), kLensDistortionInputSource, OverlayPointMap::eDirectionForward);
    OverlayPointMap::OverlayMapChain chain = lensOnly;
    chain.append(stmap->getEffectInstance(), kSTMapInputSource, OverlayPointMap::eDirectionForward);

    // Prepared before the UV copy is fetched, the STMap leg stays pending in this prepared chain.
    const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = chain.prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(prepared));
    ASSERT_FALSE(prepared->settled());
    const Point p = pt(35., 25.);
    Point strict = p;
    EXPECT_EQ(OverlayPointMap::ePending, prepared->mapPoint(p, &strict));

    Point expected = p;
    ASSERT_EQ(OverlayPointMap::eMapped, foldPerPoint(lensOnly, p, &expected));
    Point lenient = p;
    bool pendingLegs = false;
    EXPECT_EQ(OverlayPointMap::eMapped, prepared->mapPoint(p, &lenient, 0, &pendingLegs));
    EXPECT_TRUE(pendingLegs);
    EXPECT_LE(dist(expected, lenient), 1e-6);

    // A draw list maps through the legs that are ready and reports the pending one.
    OverlayDrawList list;
    list.addPoint(p.x, p.y);
    list.addPolyline({ listPoint(30., 20.), listPoint(50., 22.), listPoint(60., 40.) }, false);
    OverlayDrawList mapped;
    bool pending = false;
    OverlayDrawListMap::mapList(*prepared, list, OverlayDrawListMap::kDefaultTolerancePx, 1., &mapped, &pending);
    EXPECT_TRUE(pending);
    ASSERT_EQ((std::size_t)2, mapped.primitives().size());
    const std::vector<OverlayDrawList::Point> point = primitivePointsOf(mapped, 0);
    ASSERT_EQ((std::size_t)1, point.size());
    EXPECT_LE(dist(expected, pt(point[0].x, point[0].y)), 1e-6);

    // The pen maps back through the ready legs too.
    const OverlayPointMap::PreparedOverlayMapChainConstPtr inverse = chain.inverted().prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(inverse));
    Point back = expected;
    std::vector<Point> seeds;
    bool inversePending = false;
    if (!inverse->settled()) {
        EXPECT_TRUE(OverlayPointMap::isUsable(OverlayPointMap::invertPoint(*inverse, expected, std::vector<std::vector<Point>>(), 0, &back, &seeds, &inversePending)));
        EXPECT_TRUE(inversePending);
        EXPECT_LE(dist(back, p), 1e-3);
    }
    EXPECT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
}

TEST_F(PreparedOverlayMapTest, MapperRemapsAfterTheChainHashChanges)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    OverlayDrawListMap::Mapper::Request request;
    request.chain = chainOf({ { lens, kLensDistortionInputSource } });
    request.time = kTime;
    request.view = ViewIdx(0);
    request.pixelsPerUnit = 1.;

    std::atomic<int> landed(0);
    OverlayDrawListMap::Mapper mapper;
    mapper.setLandedCallback([&landed]() { landed.fetch_add(1); });
    OverlayDrawList list;
    buildCurves(&list, 0.);
    mapper.update(list, request);
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    mapper.update(list, request);
    ASSERT_TRUE(mapper.complete());
    ASSERT_EQ(3ULL, mapper.mappingCount());
    const std::vector<OverlayDrawList::Point> before = primitivePointsOf(mapper.mapped(), 1);

    const U64 hashBefore = request.chain.hash();
    ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.2 }));
    ASSERT_NE(hashBefore, request.chain.hash());

    // The same list under the new hash is mapped again, and the copy follows without any other change.
    mapper.update(list, request);
    EXPECT_FALSE(mapper.complete());
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    const OverlayDrawList& remapped = mapper.update(list, request);
    EXPECT_TRUE(mapper.complete());
    EXPECT_EQ(6ULL, mapper.mappingCount());

    const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = request.chain.prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(prepared));
    OverlayDrawList expected;
    OverlayDrawListMap::mapList(*prepared, list, request.tolerancePx, request.pixelsPerUnit, &expected, 0);
    ASSERT_EQ(expected.primitives().size(), remapped.primitives().size());
    for (std::size_t i = 0; i < expected.primitives().size(); ++i) {
        expectSamePoints(primitivePointsOf(expected, i), primitivePointsOf(remapped, i), "after the knob change");
    }
    const std::vector<OverlayDrawList::Point> after = primitivePointsOf(remapped, 1);
    ASSERT_FALSE(after.empty());
    EXPECT_GT(std::abs(after[0].x - before[0].x) + std::abs(after[0].y - before[0].y), 1e-6);

    // Every landing asks the viewer for a redraw.
    for (int i = 0; (i < 500) && (landed.load() < 2); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_GE(landed.load(), 2);
}

TEST_F(PreparedOverlayMapTest, MapperDoesNotAssembleAgainWhenNothingChanged)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    OverlayDrawListMap::Mapper::Request request;
    request.chain = chainOf({ { lens, kLensDistortionInputSource } });
    request.time = kTime;
    request.view = ViewIdx(0);
    request.pixelsPerUnit = 1.;

    OverlayDrawListMap::Mapper mapper;
    OverlayDrawList list;
    buildCurves(&list, 0.);
    mapper.update(list, request);
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    const unsigned long long buildId = mapper.update(list, request).buildId();
    ASSERT_TRUE(mapper.complete());
    const unsigned long long assembled = mapper.assemblyCount();
    const unsigned long long mappings = mapper.mappingCount();
    ASSERT_GT(assembled, 0ULL);

    for (int i = 0; i < 50; ++i) {
        EXPECT_EQ(buildId, mapper.update(list, request).buildId());
    }
    EXPECT_EQ(assembled, mapper.assemblyCount());

    // A list rebuilt with the same content keeps the copy that was assembled from it.
    buildCurves(&list, 0.);
    EXPECT_EQ(buildId, mapper.update(list, request).buildId());
    EXPECT_EQ(assembled, mapper.assemblyCount());
    EXPECT_EQ(mappings, mapper.mappingCount());
    EXPECT_TRUE(mapper.complete());

    // An edit assembles once its mapping lands, and no more after that.
    buildCurves(&list, 5.);
    mapper.update(list, request);
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    mapper.update(list, request);
    EXPECT_TRUE(mapper.complete());
    const unsigned long long edited = mapper.assemblyCount();
    EXPECT_GT(edited, assembled);
    for (int i = 0; i < 20; ++i) {
        mapper.update(list, request);
    }
    EXPECT_EQ(edited, mapper.assemblyCount());
}

TEST_F(OverlayPointMapTest, MapperDrawsThroughAnUnsettledLegAndMapsAgainWhenItSettles)
{
    NodePtr source = dot(40, 30);
    NodePtr lens = node(PLUGINID_NATRON_LENSDISTORTION, PLUGIN_MAJOR_NATRON_LENSDISTORTION, source, kLensDistortionInputSource);
    NodePtr uv = createNodeAtMajor(getApp(), kTestPluginIDOverlayUV, -1);
    NodePtr stmap = node(PLUGINID_NATRON_STMAP, PLUGIN_MAJOR_NATRON_STMAP);
    ASSERT_TRUE(source && lens && uv && stmap);
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamModel, std::string(kLensDistortionModelPFBarrel)));
    ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { 0.1 }));
    connectNodes(uv, stmap, kSTMapInputUV, true);
    connectNodes(lens, stmap, kSTMapInputSource, true);
    ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelU, "rgba.R"));
    ASSERT_TRUE(setChannelSelect(stmap, kSTMapParamChannelV, "rgba.G"));

    OverlayDrawListMap::Mapper::Request request;
    request.chain.append(lens->getEffectInstance(), kLensDistortionInputSource, OverlayPointMap::eDirectionForward);
    request.chain.append(stmap->getEffectInstance(), kSTMapInputSource, OverlayPointMap::eDirectionForward);
    request.time = kTime;
    request.view = ViewIdx(0);
    request.pixelsPerUnit = 1.;

    OverlayDrawList list;
    list.addPoint(35., 25.);
    list.addPolyline({ listPoint(30., 20.), listPoint(50., 22.), listPoint(60., 40.) }, false);

    OverlayDrawListMap::Mapper mapper;
    mapper.update(list, request);
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    const OverlayDrawList& provisional = mapper.update(list, request);

    // Whatever the legs that are ready map is drawn, not held back until the last leg is ready.
    EXPECT_EQ((std::size_t)2, provisional.primitives().size());
    const bool wasPending = mapper.pending();
    const unsigned long long mappings = mapper.mappingCount();

    // Asking again before the node says its map arrived neither maps nor loops.
    for (int i = 0; i < 10; ++i) {
        mapper.update(list, request);
    }
    EXPECT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    EXPECT_EQ(mappings, mapper.mappingCount());

    ASSERT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
    mapper.invalidatePending();
    mapper.update(list, request);
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    const OverlayDrawList& settled = mapper.update(list, request);
    EXPECT_EQ((std::size_t)2, settled.primitives().size());
    EXPECT_FALSE(mapper.pending());
    EXPECT_TRUE(mapper.complete());
    if (wasPending) {
        EXPECT_GT(mapper.mappingCount(), mappings);
    }
    const unsigned long long after = mapper.mappingCount();
    for (int i = 0; i < 10; ++i) {
        mapper.update(list, request);
    }
    EXPECT_EQ(after, mapper.mappingCount());
}

TEST_F(PreparedOverlayMapTest, PenMapsBackLegByLeg)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    const OverlayPointMap::OverlayMapChain chain = chainOf({ { lens, kLensDistortionInputSource }, { warp, kSplineWarpInputSource } });
    const OverlayPointMap::PreparedOverlayMapChainConstPtr forward = chain.prepare(kTime, ViewIdx(0));
    const OverlayPointMap::PreparedOverlayMapChainConstPtr inverse = chain.inverted().prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(forward && inverse);

    int mapped = 0;
    for (const Point& p : kPreparedPoints) {
        Point pen = p;
        if (forward->mapPoint(p, &pen) != OverlayPointMap::eMapped) {
            continue;
        }
        ++mapped;

        // Seeded from the handle the pen is over.
        std::vector<Point> handleSeeds;
        ASSERT_TRUE(OverlayPointMap::inverseSeedsFrom(*forward, p, &handleSeeds));
        ASSERT_EQ((std::size_t)2, handleSeeds.size());
        Point back = pen;
        std::vector<Point> seeds;
        bool pending = false;
        ASSERT_TRUE(OverlayPointMap::isUsable(OverlayPointMap::invertPoint(*inverse, pen, { handleSeeds }, &p, &back, &seeds, &pending))) << p.x << "," << p.y;
        EXPECT_FALSE(pending);
        EXPECT_LE(dist(back, p), 1e-2) << p.x << "," << p.y;
        ASSERT_EQ((std::size_t)2, seeds.size());

        // Then from the last preimage, as the pen moves on by a pixel.
        Point next = pt(pen.x + 1., pen.y);
        Point nextBack = next;
        std::vector<Point> nextSeeds;
        ASSERT_TRUE(OverlayPointMap::isUsable(OverlayPointMap::invertPoint(*inverse, next, { seeds }, &back, &nextBack, &nextSeeds, &pending)));
        Point again = nextBack;
        ASSERT_EQ(OverlayPointMap::eMapped, forward->mapPoint(nextBack, &again));
        EXPECT_LE(dist(again, next), 1e-2) << p.x << "," << p.y;
    }
    EXPECT_GT(mapped, 0);
}

TEST_F(PreparedOverlayMapTest, PenPixelScaleFollowsTheLensJacobian)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    const OverlayPointMap::OverlayMapChain chain = chainOf({ { lens, kLensDistortionInputSource } });
    const OverlayPointMap::PreparedOverlayMapChainConstPtr forward = chain.prepare(kTime, ViewIdx(0));
    const OverlayPointMap::PreparedOverlayMapChainConstPtr inverse = chain.inverted().prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(forward && inverse);

    const double kPixel = 0.5;
    int checked = 0;
    for (const Point& p : { pt(10., 10.), pt(64., 48.), pt(110., 80.) }) {
        Point pen = p;
        if (forward->mapPoint(p, &pen) != OverlayPointMap::eMapped) {
            continue;
        }
        // The forward Jacobian at p, inverted, is the inverse's Jacobian at the pen.
        const double h = 1e-3;
        Point xl = pt(p.x - h, p.y), xh = pt(p.x + h, p.y), yl = pt(p.x, p.y - h), yh = pt(p.x, p.y + h);
        ASSERT_EQ(OverlayPointMap::eMapped, forward->mapPoint(xl, &xl));
        ASSERT_EQ(OverlayPointMap::eMapped, forward->mapPoint(xh, &xh));
        ASSERT_EQ(OverlayPointMap::eMapped, forward->mapPoint(yl, &yl));
        ASSERT_EQ(OverlayPointMap::eMapped, forward->mapPoint(yh, &yh));
        const double a = (xh.x - xl.x) / (2. * h), b = (yh.x - yl.x) / (2. * h);
        const double c = (xh.y - xl.y) / (2. * h), d = (yh.y - yl.y) / (2. * h);
        const double det = a * d - b * c;
        ASSERT_GT(std::abs(det), 1e-9);
        const double i00 = d / det, i01 = -b / det, i10 = -c / det, i11 = a / det;
        const double expectedX = std::hypot(i00 * kPixel, i01 * kPixel);
        const double expectedY = std::hypot(i10 * kPixel, i11 * kPixel);

        std::vector<Point> seeds;
        ASSERT_TRUE(OverlayPointMap::inverseSeedsFrom(*forward, p, &seeds));
        double scaleX = 0., scaleY = 0.;
        ASSERT_TRUE(OverlayPointMap::inversePixelScale(*inverse, pen, seeds, kPixel, kPixel, &scaleX, &scaleY));
        EXPECT_NEAR(expectedX, scaleX, 1e-2 * expectedX) << p.x << "," << p.y;
        EXPECT_NEAR(expectedY, scaleY, 1e-2 * expectedY) << p.x << "," << p.y;
        ++checked;
    }
    EXPECT_GT(checked, 0);

    // Unlike the global zoom, the scale differs across the lens.
    double centreX = 0., centreY = 0., edgeX = 0., edgeY = 0.;
    Point centre = pt(64., 48.), edge = pt(110., 80.);
    ASSERT_TRUE(OverlayPointMap::isUsable(forward->mapPoint(centre, &centre)));
    ASSERT_TRUE(OverlayPointMap::isUsable(forward->mapPoint(edge, &edge)));
    ASSERT_TRUE(OverlayPointMap::inversePixelScale(*inverse, centre, std::vector<Point>(), 1., 1., &centreX, &centreY));
    ASSERT_TRUE(OverlayPointMap::inversePixelScale(*inverse, edge, std::vector<Point>(), 1., 1., &edgeX, &edgeY));
    EXPECT_NE(centreX, edgeX);
}

namespace {
OverlayPointMap::Result
scaledTexel(const Point& uv,
            Point* position)
{
    position->x = 100. * uv.x;
    position->y = 80. * uv.y;

    return OverlayPointMap::eMapped;
}

// Pulls the middle of the grid toward its centre, as a lens does.
OverlayPointMap::Result
pinchedTexel(const Point& uv,
             Point* position)
{
    const double dx = uv.x - 0.5, dy = uv.y - 0.5;
    const double r2 = dx * dx + dy * dy;
    const double k = 1. + 6. * r2;

    position->x = 100. * (0.5 + dx * k);
    position->y = 100. * (0.5 + dy * k);

    return OverlayPointMap::eMapped;
}
}

TEST(OverlayTextureGridTest, LinearMapMakesOneQuadPerCell)
{
    OverlayTextureGrid::BuildOptions options;
    options.pixelsPerUnit = 1.;
    const std::shared_ptr<OverlayTextureGrid::Grid> grid = OverlayTextureGrid::buildGrid(&scaledTexel, options);

    ASSERT_TRUE(bool(grid));
    EXPECT_EQ((std::size_t)(32 * 32), grid->quads.size());
    for (const OverlayTextureGrid::Quad& q : grid->quads) {
        for (int k = 0; k < 4; ++k) {
            EXPECT_NEAR(100. * q.texel[k].x, q.position[k].x, 1e-9);
            EXPECT_NEAR(80. * q.texel[k].y, q.position[k].y, 1e-9);
        }
    }
}

TEST(OverlayTextureGridTest, CurvedMapRefinesWhereTheCentreLeavesTheCorners)
{
    OverlayTextureGrid::BuildOptions options;
    options.cells = 4;
    options.pixelsPerUnit = 4.;
    options.tolerancePx = 0.1;
    const std::shared_ptr<OverlayTextureGrid::Grid> grid = OverlayTextureGrid::buildGrid(&pinchedTexel, options);

    ASSERT_TRUE(bool(grid));
    EXPECT_GT(grid->quads.size(), (std::size_t)16);
    EXPECT_LE(grid->quads.size(), (std::size_t)(16 * 16));
    for (const OverlayTextureGrid::Quad& q : grid->quads) {
        for (int k = 0; k < 4; ++k) {
            Point expected;
            ASSERT_EQ(OverlayPointMap::eMapped, pinchedTexel(q.texel[k], &expected));
            EXPECT_NEAR(expected.x, q.position[k].x, 1e-9);
            EXPECT_NEAR(expected.y, q.position[k].y, 1e-9);
        }
    }
}

TEST(OverlayTextureGridTest, CellsWithoutAnImageAreLeftOut)
{
    // The right half has no image.
    const OverlayTextureGrid::TexelMapFn half = [](const Point& uv, Point* position) {
        if (uv.x > 0.5) {
            return OverlayPointMap::eUnmappable;
        }

        return scaledTexel(uv, position);
    };
    OverlayTextureGrid::BuildOptions options;
    options.cells = 8;
    const std::shared_ptr<OverlayTextureGrid::Grid> grid = OverlayTextureGrid::buildGrid(half, options);

    ASSERT_TRUE(bool(grid));
    EXPECT_EQ((std::size_t)(4 * 8), grid->quads.size());
    for (const OverlayTextureGrid::Quad& q : grid->quads) {
        for (int k = 0; k < 4; ++k) {
            EXPECT_LE(q.texel[k].x, 0.5 + 1e-12);
        }
    }
}

TEST(OverlayTextureGridTest, CancelledBuildReturnsNothing)
{
    const std::shared_ptr<OverlayTextureGrid::Grid> grid = OverlayTextureGrid::buildGrid(&scaledTexel, OverlayTextureGrid::BuildOptions(), []() { return true; });

    EXPECT_FALSE(bool(grid));
}

TEST(OverlayTextureGridTest, SourceFromTexelInvertsTheClipTransform)
{
    // Source to clip: scale 2/100 and shift, as an ortho over x in [0, 100] makes it.
    const Transform::Matrix3x3 sourceToClip(0.02, 0., -1.,
                                            0., 0.025, -1.,
                                            0., 0., 1.);
    Transform::Matrix3x3 m;

    ASSERT_TRUE(OverlayTextureGrid::sourceFromTexel(sourceToClip, &m));
    // Texel (0, 0) is the clip corner (-1, -1), source (0, 0); (1, 1) is source (100, 80).
    EXPECT_NEAR(0., m.c, 1e-9);
    EXPECT_NEAR(0., m.f, 1e-9);
    EXPECT_NEAR(100., m.a + m.c, 1e-9);
    EXPECT_NEAR(80., m.e + m.f, 1e-9);
    EXPECT_FALSE(OverlayTextureGrid::sourceFromTexel(Transform::Matrix3x3(1., 2., 0., 2., 4., 0., 0., 0., 1.), &m));
}

TEST_F(PreparedOverlayMapTest, GridMapperBuildsOnceAndKeepsTheLastGridForALayout)
{
    build();
    ASSERT_TRUE(source && lens && warp && stmap);

    OverlayTextureGrid::GridMapper::Request request;
    request.chain = chainOf({ { lens, kLensDistortionInputSource } });
    request.time = kTime;
    request.view = ViewIdx(0);
    request.width = 640;
    request.height = 480;
    request.pixelsPerUnit = 1.;
    request.sourceFromTexel = Transform::Matrix3x3(128., 0., 0., 0., 96., 0., 0., 0., 1.);
    const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = request.chain.prepare(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(prepared));

    OverlayTextureGrid::GridMapper mapper;
    // Nothing is built for this layout yet.
    EXPECT_FALSE(bool(mapper.update(request)));
    EXPECT_FALSE(mapper.complete());
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    EXPECT_EQ(1ULL, mapper.buildCount());

    const OverlayTextureGrid::GridConstPtr grid = mapper.update(request);
    ASSERT_TRUE(bool(grid));
    EXPECT_TRUE(mapper.complete());
    ASSERT_FALSE(grid->quads.empty());
    for (std::size_t i = 0; i < grid->quads.size(); i += 97) {
        const OverlayTextureGrid::Quad& q = grid->quads[i];
        Point expected;
        expected.x = 128. * q.texel[0].x;
        expected.y = 96. * q.texel[0].y;
        ASSERT_TRUE(OverlayPointMap::isUsable(prepared->mapPoint(expected, &expected)));
        EXPECT_NEAR(expected.x, q.position[0].x, 1e-6);
        EXPECT_NEAR(expected.y, q.position[0].y, 1e-6);
    }
    EXPECT_EQ(grid.get(), mapper.update(request).get());
    EXPECT_EQ(1ULL, mapper.buildCount());

    // A zoom change builds again and meanwhile shows the last grid, which has the same layout.
    request.pixelsPerUnit = 4.;
    EXPECT_EQ(grid.get(), mapper.update(request).get());
    EXPECT_FALSE(mapper.complete());
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    EXPECT_EQ(2ULL, mapper.buildCount());
    EXPECT_TRUE(bool(mapper.update(request)));
    EXPECT_TRUE(mapper.complete());

    // A pan changes the layout: the last grid no longer fits.
    request.sourceFromTexel.c = 10.;
    EXPECT_FALSE(bool(mapper.update(request)));
    ASSERT_TRUE(mapper.waitForIdle(kFetchTimeoutMs));
    EXPECT_EQ(3ULL, mapper.buildCount());
}

// A second camera projects, so the card's homography is not the identity.
TEST_F(OverlayPointMapTest, CardProjectDotFollowsTheCard)
{
    NodePtr source = dot(40, 30);
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    NodePtr projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    NodePtr card = node(PLUGINID_NATRON_CARDPROJECT25D, PLUGIN_MAJOR_NATRON_CARDPROJECT25D);
    ASSERT_TRUE(source && camera && projector && card);
    connectNodes(source, card, kCardProject25DInputSource, true);
    connectNodes(camera, card, kCardProject25DInputRender, true);
    connectNodes(projector, card, kCardProject25DInputProjection, true);
    EXPECT_TRUE(setKnobValues(projector, kSceneParamRotate, { 2., 3., 0. }));
    EXPECT_TRUE(setKnobValues(card, kCardProject25DParamProjectionFrame, { kTime }));
    EXPECT_TRUE(setKnobValues(card, kCardProject25DParamFitMode, { 1. }));
    // Black outside is opaque, so the uncovered border would weigh in the dot's centroid.
    EXPECT_TRUE(setKnobValue(card, kCardProject25DParamOutside, std::string(kCardProject25DOutsideTransparent)));
    bilinear(card);
    CardProject25D* effect = dynamic_cast<CardProject25D*>(card->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    std::string error;
    ASSERT_TRUE(effect->placeInFrontOfCamera(&error)) << error;

    EXPECT_EQ(OverlayPointMap::eKindMatrix, kind(card));
    Point moved;
    ASSERT_EQ(OverlayPointMap::eMapped, map(card, OverlayPointMap::eDirectionForward, kDotCentre, &moved));
    EXPECT_GT(dist(moved, kDotCentre), 1.);
    expectDotFollowsMap(card, kDotCentre, 0.5);
    expectRoundTrip(card, pt(30., 25.), 1e-6);
    // The render shows nothing off the card, with or without the lens maps.
    const Point offCard = pt(-1e4, -1e4);
    Point unused;
    EXPECT_EQ(OverlayPointMap::eUnmappable, map(card, OverlayPointMap::eDirectionForward, offCard, &unused));
    EXPECT_EQ(OverlayPointMap::eUnmappable, map(card, OverlayPointMap::eDirectionInverse, offCard, &unused));

    // Both maps shift by kUVShift, so the dot moves twice over on top of the homography.
    NodePtr undistort = createNodeAtMajor(getApp(), kTestPluginIDOverlayUV, -1);
    NodePtr redistort = createNodeAtMajor(getApp(), kTestPluginIDOverlayUV, -1);
    ASSERT_TRUE(undistort && redistort);
    EXPECT_TRUE(setKnobValue(card, kCardProject25DParamUndistortMode, std::string(kCardProject25DMapModeSTMap)));
    EXPECT_TRUE(setKnobValue(card, kCardProject25DParamRedistortMode, std::string(kCardProject25DMapModeSTMap)));
    connectNodes(undistort, card, kCardProject25DInputUndistort, true);
    connectNodes(redistort, card, kCardProject25DInputRedistort, true);
    ASSERT_TRUE(setChannelSelect(card, kCardProject25DParamUndistortChannelU, "rgba.R"));
    ASSERT_TRUE(setChannelSelect(card, kCardProject25DParamUndistortChannelV, "rgba.G"));
    ASSERT_TRUE(setChannelSelect(card, kCardProject25DParamRedistortChannelU, "rgba.R"));
    ASSERT_TRUE(setChannelSelect(card, kCardProject25DParamRedistortChannelV, "rgba.G"));
    EXPECT_EQ(OverlayPointMap::eKindNonLinear, kind(card));
    Point warped;
    ASSERT_EQ(OverlayPointMap::eMapped, mapSettled(card, OverlayPointMap::eDirectionForward, kDotCentre, &warped));
    EXPECT_GT(dist(warped, moved), 2. * kUVShift - 2.);
    expectDotFollowsMap(card, kDotCentre, 0.5);
    expectRoundTrip(card, pt(60., 45.), 1e-2);
    EXPECT_EQ(OverlayPointMap::eUnmappable, mapSettled(card, OverlayPointMap::eDirectionForward, offCard, &unused));
    EXPECT_EQ(OverlayPointMap::eUnmappable, mapSettled(card, OverlayPointMap::eDirectionInverse, offCard, &unused));

    // A lone Undistort stands in for Redistort through its inverse, as in the render.
    disconnectNodes(redistort, card, true);
    expectDotFollowsMap(card, kDotCentre, 0.5);

    // CardProject25D refreshes its camera menus in the background; a blocking destroy ends that.
    card->destroyNode(true, false);
}
