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
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <gtest/gtest.h>

#include "Global/GLIncludes.h" // must precede qopengl.h

#include <QCoreApplication>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentMap>

#include "BaseTest.h"
#include "NativeParity.h"
#include "Tests/Native/SplineWarpTestCurves.h"

#include "Global/FloatingPointExceptions.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/GPUContextPool.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/Nodes/Transform/STMap.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/OSGLContext.h"
#include "Engine/OverlayMapFetch.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TLSHolder.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

// Measures ways to draw overlays through non-linear warps (LensDistortion, SplineWarp, STMap and
// all three chained), over Roto-like overlays of 1, 100 and 500 shapes laid out as the GUI roto
// bench lays them out:
//   a            exact per-vertex OverlayMapChain::mapPolyline at 4 px tolerance
//   b            an adaptive displacement grid sampled once, bilinear per vertex
//   c            the grid as an RG32F texture, displaced in a vertex shader read back through
//                transform feedback; c_emulated runs the shader's arithmetic on the CPU when no
//                OpenGL context is available
//   d            a, with the polylines spread over the global thread pool
// and the pen's inverse mapping three ways (Newton through the forward chain, the inverted chain
// leg by leg, and an inverse grid). Every measurement prints one line
//   OVERLAY_WARP_BENCH approach=<a> chain=<c> shapes=<n> metric=<m> value=<v>
// Without NATRON_OVERLAY_WARP_BENCH=1 each case maps a single shape once as a correctness check.

namespace fp = boost_adaptbx::floating_point;

namespace {

const double kTime = 1.;
const int kWidth = 2048;
const int kHeight = 1080;
const int kFetchTimeoutMs = 30000;

#define kTestPluginIDOverlayWarpBenchUV "net.natron.test.OverlayWarpBenchUV"

const int kShapePoints = 24;
const double kFlatnessPx = 1.;
const double kTolerancePx = 4.;
// The viewer shows the format at one screen pixel per canonical unit.
const double kViewportScale = 1.;

const double kGridRootStep = 64.;
const double kGridMinStep = 4.;
const double kGridTolerancePx = 0.5;
// Overlays may sit a little outside the format; the grid covers that band too.
const double kGridMargin = 64.;
// The sentinel a lattice texel holds where the map has no image, kept finite so no NaN reaches
// either side under trapping floating-point exceptions.
const float kLatticeInvalid = 1e30f;
const float kLatticeInvalidBelow = 1e29f;

const double kGpuSegmentPx = 8.;

const double kLensC3 = 0.1;
const double kLensC3Nudge = 0.002;

const int kAccuracyShapes = 26;
const int kReferenceSamplesPerEdge = 8;
const int kPenEvents = 200;

const double kBudgetSeconds = 2.;
const int kMaxReps = 20;

typedef std::chrono::steady_clock Clock;
typedef std::vector<std::vector<Point>> Runs;

bool
fullBench()
{
    const char* v = std::getenv("NATRON_OVERLAY_WARP_BENCH");

    return v && *v && (std::strcmp(v, "0") != 0);
}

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

double
msSince(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

double
median(std::vector<double> v)
{
    if (v.empty()) {
        return 0.;
    }
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();

    return (n % 2) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

double
percentile(std::vector<double> v,
           double q)
{
    if (v.empty()) {
        return 0.;
    }
    std::sort(v.begin(), v.end());
    const std::size_t rank = (std::size_t)std::ceil(q * v.size());

    return v[std::min(v.size() - 1, (rank > 0) ? rank - 1 : 0)];
}

// The median wall time of fn: once without the bench variable, otherwise repeated within the budget.
double
medianMs(bool full,
         const std::function<void()>& fn)
{
    std::vector<double> samples;
    const Clock::time_point start = Clock::now();

    do {
        const Clock::time_point t0 = Clock::now();
        fn();
        samples.push_back(msSince(t0));
    } while (full && ((int)samples.size() < kMaxReps) && (msSince(start) < 1000. * kBudgetSeconds));

    return median(samples);
}

void
report(const char* approach,
       const std::string& chain,
       int shapes,
       const char* metric,
       double value)
{
    const std::string count = (shapes < 0) ? std::string("-") : std::to_string(shapes);

    std::printf("OVERLAY_WARP_BENCH approach=%s chain=%s shapes=%s metric=%s value=%.6g\n",
                approach, chain.c_str(), count.c_str(), metric, value);
    std::fflush(stdout);
}

void
reportErrors(const char* approach,
             const std::string& chain,
             int shapes,
             const char* prefix,
             const std::vector<double>& errors)
{
    const std::string maxName = std::string(prefix) + "_max_px";
    const std::string p99Name = std::string(prefix) + "_p99_px";
    const double worst = errors.empty() ? 0. : *std::max_element(errors.begin(), errors.end());

    report(approach, chain, shapes, maxName.c_str(), worst);
    report(approach, chain, shapes, p99Name.c_str(), percentile(errors, 0.99));
}

// Runs fn(i) for i in [0, count) on the global pool, which also runs the engine's frame work.
void
forEachParallel(int count,
                const std::function<void(int)>& fn)
{
    QThreadPool* pool = QThreadPool::globalInstance();
    const int chunks = std::max(1, std::min(count, 4 * std::max(1, pool->maxThreadCount())));
    std::vector<int> ids(chunks);
    std::iota(ids.begin(), ids.end(), 0);
    QThread* mainThread = QCoreApplication::instance()->thread();

    QtConcurrent::blockingMap(pool, ids, [&](int& chunk) {
        for (int i = chunk; i < count; i += chunks) {
            fn(i);
        }
        // The waiting thread may run a chunk itself; its thread-local data outlives this call.
        if (QThread::currentThread() != mainThread) {
            appPTR->getAppTLS()->cleanupTLSForThread();
        }
    });
}

/**
 * @brief A smooth, invertible UV map over the format: U = (x + 12 sin(2 pi y / 540)) / W and
 * V = (y + 8 sin(2 pi x / 700)) / H at every canonical pixel centre, alpha 1.
 **/
class OverlayWarpBenchUVEffect
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new OverlayWarpBenchUVEffect(n);
    }

    explicit OverlayWarpBenchUVEffect(NodePtr n)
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
        .id = kTestPluginIDOverlayWarpBenchUV,
        .label = "Test Overlay Warp Bench UV",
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
                const double cy = y * step + 0.5 * step;
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    const double cx = x * step + 0.5 * step;
                    const float values[4] = {
                        (float)((cx + 12. * std::sin(2. * M_PI * cy / 540.)) / kWidth),
                        (float)((cy + 8. * std::sin(2. * M_PI * cx / 700.)) / kHeight),
                        0.f,
                        1.f,
                    };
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
        registerNode<OverlayWarpBenchUVEffect>();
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

struct BezierShape {
    std::vector<Point> points;
    std::vector<Point> left;
    std::vector<Point> right;
};

BezierShape
makeShape(double cx,
          double cy,
          double r,
          double tangent)
{
    BezierShape s;

    for (int i = 0; i < kShapePoints; ++i) {
        const double a = M_PI / 2. - 2. * M_PI * i / kShapePoints;
        const Point p = pt(cx + r * std::cos(a), cy + r * std::sin(a));
        const double tx = std::sin(a);
        const double ty = -std::cos(a);
        s.points.push_back(p);
        s.left.push_back(pt(p.x - tx * tangent, p.y - ty * tangent));
        s.right.push_back(pt(p.x + tx * tangent, p.y + ty * tangent));
    }

    return s;
}

double
lineDistance(const Point& p,
             const Point& a,
             const Point& b)
{
    const double vx = b.x - a.x;
    const double vy = b.y - a.y;
    const double len = std::hypot(vx, vy);

    if (!(len > 0.)) {
        return dist(p, a);
    }

    return std::fabs((p.x - a.x) * vy - (p.y - a.y) * vx) / len;
}

void
flatten(const Point& p0,
        const Point& p1,
        const Point& p2,
        const Point& p3,
        int depth,
        std::vector<Point>* out)
{
    if ((depth >= 10) || (std::max(lineDistance(p1, p0, p3), lineDistance(p2, p0, p3)) <= kFlatnessPx)) {
        out->push_back(p3);

        return;
    }
    const Point a = pt(0.5 * (p0.x + p1.x), 0.5 * (p0.y + p1.y));
    const Point b = pt(0.5 * (p1.x + p2.x), 0.5 * (p1.y + p2.y));
    const Point c = pt(0.5 * (p2.x + p3.x), 0.5 * (p2.y + p3.y));
    const Point ab = pt(0.5 * (a.x + b.x), 0.5 * (a.y + b.y));
    const Point bc = pt(0.5 * (b.x + c.x), 0.5 * (b.y + c.y));
    const Point m = pt(0.5 * (ab.x + bc.x), 0.5 * (ab.y + bc.y));
    flatten(p0, a, ab, m, depth + 1, out);
    flatten(m, bc, c, p3, depth + 1, out);
}

// The closed polyline the Roto overlay draws for a shape, without the repeated first point.
std::vector<Point>
tessellate(const BezierShape& s)
{
    std::vector<Point> out;

    out.push_back(s.points[0]);
    for (int i = 0; i < kShapePoints; ++i) {
        const int j = (i + 1) % kShapePoints;
        flatten(s.points[i], s.right[i], s.left[j], s.points[j], 0, &out);
    }
    out.pop_back();

    return out;
}

/**
 * @brief The overlay of count shapes: the large target at the format's centre, then small shapes
 * on a 32 x 24 grid of cells clear of it, row by row. Each shape is drawn twice, as the curve and
 * as the feather that coincides with it, and the target's points and tangent ends are the anchors.
 **/
struct Scene {
    int shapes = 0;
    std::vector<std::vector<Point>> polylines;
    std::vector<Point> anchors;
};

Scene
makeScene(int count)
{
    Scene scene;
    const double w = kWidth;
    const double h = kHeight;
    const Point centre = pt(w / 2., h / 2.);
    const double radius = 0.22 * std::min(w, h);
    const double tangent = 0.33 * (2. * M_PI * radius / kShapePoints);
    const int cols = 32;
    const int rows = 24;
    const double cw = w / cols;
    const double ch = h / rows;
    const double r = 0.35 * std::min(cw, ch);
    const double keepOut = radius + tangent + 30.;

    std::vector<Point> cells;
    for (int j = 0; j < rows; ++j) {
        for (int i = 0; i < cols; ++i) {
            const Point c = pt((i + 0.5) * cw, (j + 0.5) * ch);
            if ((std::fabs(c.x - centre.x) < keepOut + r) && (std::fabs(c.y - centre.y) < keepOut + r)) {
                continue;
            }
            cells.push_back(c);
        }
    }
    EXPECT_LE(count - 1, (int)cells.size());

    std::vector<BezierShape> shapes;
    shapes.push_back(makeShape(centre.x, centre.y, radius, tangent));
    for (int k = 0; (k + 1 < count) && (k < (int)cells.size()); ++k) {
        shapes.push_back(makeShape(cells[k].x, cells[k].y, r, 0.25 * r));
    }
    scene.shapes = (int)shapes.size();
    for (const BezierShape& s : shapes) {
        const std::vector<Point> line = tessellate(s);
        scene.polylines.push_back(line);
        scene.polylines.push_back(line);
    }
    const BezierShape& target = shapes.front();
    for (int i = 0; i < kShapePoints; ++i) {
        scene.anchors.push_back(target.points[i]);
        scene.anchors.push_back(target.left[i]);
        scene.anchors.push_back(target.right[i]);
    }

    return scene;
}

/**
 * @brief Displacements (mapped - source) of a map sampled on a quadtree over a region: square
 * root cells are split while the exact map at a cell's centre or edge midpoints is further than
 * the tolerance from the bilinear blend of its corners, down to a minimum step. A leaf with any
 * corner unmappable is unmappable.
 **/
class DisplacementGrid {
public:
    bool build(const OverlayPointMap::PointFn& exact,
               const RectD& area,
               bool parallel)
    {
        _exact = exact;
        _nx = std::max(1, (int)std::ceil((area.width() + 2. * kGridMargin) / kGridRootStep));
        _ny = std::max(1, (int)std::ceil((area.height() + 2. * kGridMargin) / kGridRootStep));
        _region = RectD(area.x1 - kGridMargin, area.y1 - kGridMargin,
                        area.x1 - kGridMargin + _nx * kGridRootStep, area.y1 - kGridMargin + _ny * kGridRootStep);
        _roots.assign((std::size_t)_nx * _ny, Root());
        _samples = 0;
        _pending = false;
        const int count = _nx * _ny;
        if (parallel) {
            forEachParallel(count, [this](int i) { buildRoot(i); });
        } else {
            for (int i = 0; i < count; ++i) {
                buildRoot(i);
            }
        }

        return !_pending;
    }

    bool lookup(const Point& p,
                Point* out) const
    {
        if (_roots.empty() || !std::isfinite(p.x) || !std::isfinite(p.y)) {
            return false;
        }
        const double fx = (p.x - _region.x1) / kGridRootStep;
        const double fy = (p.y - _region.y1) / kGridRootStep;
        if ((fx < 0.) || (fy < 0.) || (fx > _nx) || (fy > _ny)) {
            return false;
        }
        const int i = std::min(_nx - 1, (int)fx);
        const int j = std::min(_ny - 1, (int)fy);
        const std::vector<Node>& nodes = _roots[(std::size_t)j * _nx + i].nodes;
        double x0 = _region.x1 + i * kGridRootStep;
        double y0 = _region.y1 + j * kGridRootStep;
        double size = kGridRootStep;
        int index = 0;
        while (nodes[index].firstChild >= 0) {
            const double h = 0.5 * size;
            int q = 0;
            if (p.x >= x0 + h) {
                q |= 1;
                x0 += h;
            }
            if (p.y >= y0 + h) {
                q |= 2;
                y0 += h;
            }
            size = h;
            index = nodes[index].firstChild + q;
        }
        const Node& n = nodes[index];
        if (n.valid != 0xF) {
            return false;
        }
        const double tx = std::max(0., std::min(1., (p.x - x0) / size));
        const double ty = std::max(0., std::min(1., (p.y - y0) / size));
        const Point d = bilerp(n.d, tx, ty);
        *out = pt(p.x + d.x, p.y + d.y);

        return true;
    }

    const RectD& region() const
    {
        return _region;
    }

    double finestStep() const
    {
        double finest = kGridRootStep;

        for (const Root& r : _roots) {
            finest = std::min(finest, r.finest);
        }

        return finest;
    }

    std::size_t leaves() const
    {
        std::size_t n = 0;

        for (const Root& r : _roots) {
            for (const Node& node : r.nodes) {
                n += (node.firstChild < 0) ? 1 : 0;
            }
        }

        return n;
    }

    long long samples() const
    {
        return _samples.load();
    }

    bool pending() const
    {
        return _pending.load();
    }

private:
    struct Node {
        int firstChild = -1;
        unsigned char valid = 0;
        // Corners (x0, y0), (x1, y0), (x0, y1), (x1, y1).
        Point d[4];
    };

    struct Root {
        std::vector<Node> nodes;
        double finest = kGridRootStep;
    };

    struct Sample {
        Point d;
        bool valid = false;
    };

    typedef std::unordered_map<std::uint64_t, Sample> Cache;

    static Point bilerp(const Point* d,
                        double tx,
                        double ty)
    {
        const double bx = d[0].x + (d[1].x - d[0].x) * tx;
        const double by = d[0].y + (d[1].y - d[0].y) * tx;
        const double tx2 = d[2].x + (d[3].x - d[2].x) * tx;
        const double ty2 = d[2].y + (d[3].y - d[2].y) * tx;

        return pt(bx + (tx2 - bx) * ty, by + (ty2 - by) * ty);
    }

    Sample sample(Cache& cache,
                  double x,
                  double y)
    {
        const std::uint64_t ix = (std::uint64_t)std::llround((x - _region.x1) / kGridMinStep);
        const std::uint64_t iy = (std::uint64_t)std::llround((y - _region.y1) / kGridMinStep);
        const std::uint64_t key = (ix << 32) | iy;
        Cache::const_iterator found = cache.find(key);
        if (found != cache.end()) {
            return found->second;
        }
        const Point in = pt(x, y);
        Point out = in;
        const OverlayPointMap::Result r = _exact(in, &out);
        ++_samples;
        Sample s;
        s.d = pt(0., 0.);
        if ((r == OverlayPointMap::eMapped) && std::isfinite(out.x) && std::isfinite(out.y)) {
            s.d = pt(out.x - x, out.y - y);
            s.valid = true;
        } else if (r == OverlayPointMap::eIdentity) {
            s.valid = true;
        } else if (r == OverlayPointMap::ePending) {
            _pending = true;
        }
        cache.insert(std::make_pair(key, s));

        return s;
    }

    void buildRoot(int index)
    {
        Root& root = _roots[index];
        const int i = index % _nx;
        const int j = index / _nx;
        Cache cache;

        root.nodes.assign(1, Node());
        refine(root, cache, 0, _region.x1 + i * kGridRootStep, _region.y1 + j * kGridRootStep, kGridRootStep);
    }

    void refine(Root& root,
                Cache& cache,
                int index,
                double x0,
                double y0,
                double size)
    {
        const double x1 = x0 + size;
        const double y1 = y0 + size;
        const double h = 0.5 * size;
        const Sample c[4] = { sample(cache, x0, y0), sample(cache, x1, y0), sample(cache, x0, y1), sample(cache, x1, y1) };
        unsigned char valid = 0;

        for (int k = 0; k < 4; ++k) {
            root.nodes[index].d[k] = c[k].d;
            valid |= c[k].valid ? (1 << k) : 0;
        }
        root.nodes[index].valid = valid;
        root.finest = std::min(root.finest, size);
        if ((valid == 0) || (h < kGridMinStep * 0.999)) {
            return;
        }
        bool split = (valid != 0xF);
        if (!split) {
            const Point corners[4] = { c[0].d, c[1].d, c[2].d, c[3].d };
            const double mx[5] = { x0 + h, x0 + h, x0 + h, x0, x1 };
            const double my[5] = { y0 + h, y0, y1, y0 + h, y0 + h };
            const double tx[5] = { 0.5, 0.5, 0.5, 0., 1. };
            const double ty[5] = { 0.5, 0., 1., 0.5, 0.5 };
            for (int m = 0; (m < 5) && !split; ++m) {
                const Sample s = sample(cache, mx[m], my[m]);
                if (!s.valid) {
                    split = true;
                    break;
                }
                const Point predicted = bilerp(corners, tx[m], ty[m]);
                split = dist(predicted, s.d) * kViewportScale > kGridTolerancePx;
            }
        }
        if (!split) {
            return;
        }
        const int first = (int)root.nodes.size();
        root.nodes[index].firstChild = first;
        root.nodes.resize(first + 4);
        for (int q = 0; q < 4; ++q) {
            refine(root, cache, first + q, x0 + ((q & 1) ? h : 0.), y0 + ((q & 2) ? h : 0.), h);
        }
    }

    OverlayPointMap::PointFn _exact;
    RectD _region;
    int _nx = 0;
    int _ny = 0;
    std::vector<Root> _roots;
    std::atomic<long long> _samples { 0 };
    std::atomic<bool> _pending { false };
};

struct Lattice {
    double x1 = 0.;
    double y1 = 0.;
    double step = 1.;
    int nx = 0;
    int ny = 0;
    std::vector<float> rg;
};

Lattice
makeLattice(const DisplacementGrid& grid)
{
    Lattice l;

    l.x1 = grid.region().x1;
    l.y1 = grid.region().y1;
    l.step = grid.finestStep();
    l.nx = (int)std::lround(grid.region().width() / l.step) + 1;
    l.ny = (int)std::lround(grid.region().height() / l.step) + 1;
    l.rg.resize((std::size_t)l.nx * l.ny * 2);
    for (int j = 0; j < l.ny; ++j) {
        for (int i = 0; i < l.nx; ++i) {
            const Point p = pt(l.x1 + i * l.step, l.y1 + j * l.step);
            Point q;
            float* texel = &l.rg[((std::size_t)j * l.nx + i) * 2];
            if (grid.lookup(p, &q)) {
                texel[0] = (float)(q.x - p.x);
                texel[1] = (float)(q.y - p.y);
            } else {
                texel[0] = texel[1] = kLatticeInvalid;
            }
        }
    }

    return l;
}

// The vertex shader's arithmetic, in single precision.
void
emulateLookup(const Lattice& l,
              float x,
              float y,
              float* out)
{
    const float gx = (x - (float)l.x1) / (float)l.step;
    const float gy = (y - (float)l.y1) / (float)l.step;
    const float fx = std::floor(gx);
    const float fy = std::floor(gy);
    const int i = (int)fx;
    const int j = (int)fy;
    const float tx = gx - fx;
    const float ty = gy - fy;

    out[0] = x;
    out[1] = y;
    out[2] = 0.f;
    if ((i < 0) || (j < 0) || (i + 1 >= l.nx) || (j + 1 >= l.ny)) {
        return;
    }
    const float* a = &l.rg[((std::size_t)j * l.nx + i) * 2];
    const float* b = a + 2;
    const float* c = &l.rg[((std::size_t)(j + 1) * l.nx + i) * 2];
    const float* d = c + 2;
    float m = 0.f;
    for (int k = 0; k < 2; ++k) {
        m = std::max(m, std::max(std::max(std::fabs(a[k]), std::fabs(b[k])), std::max(std::fabs(c[k]), std::fabs(d[k]))));
    }
    if (!(m < kLatticeInvalidBelow)) {
        return;
    }
    for (int k = 0; k < 2; ++k) {
        const float bottom = a[k] + (b[k] - a[k]) * tx;
        const float top = c[k] + (d[k] - c[k]) * tx;
        out[k] += bottom + (top - bottom) * ty;
    }
    out[2] = 1.f;
}

/**
 * @brief Each polyline cut into segments of at most kGpuSegmentPx, closed by repeating its first
 * point, as one array of vertices; a vertex shader cannot subdivide adaptively.
 **/
struct GpuScene {
    std::vector<float> xy;
    std::vector<std::size_t> start;
    std::vector<std::size_t> count;

    std::size_t vertices() const
    {
        return xy.size() / 2;
    }
};

GpuScene
presubdivide(const Scene& scene)
{
    GpuScene g;

    for (const std::vector<Point>& line : scene.polylines) {
        g.start.push_back(g.vertices());
        for (std::size_t k = 0; k < line.size(); ++k) {
            const Point& a = line[k];
            const Point& b = line[(k + 1) % line.size()];
            const int n = std::max(1, (int)std::ceil(dist(a, b) / kGpuSegmentPx));
            for (int s = 0; s < n; ++s) {
                g.xy.push_back((float)(a.x + (b.x - a.x) * s / n));
                g.xy.push_back((float)(a.y + (b.y - a.y) * s / n));
            }
        }
        g.xy.push_back((float)line[0].x);
        g.xy.push_back((float)line[0].y);
        g.count.push_back(g.vertices() - g.start.back());
    }

    return g;
}

// Runs from the mapped vertices (x, y, valid) of each polyline, broken at invalid ones.
void
gpuRuns(const GpuScene& g,
        const std::vector<float>& mapped,
        std::vector<Runs>* runs)
{
    runs->assign(g.start.size(), Runs());
    for (std::size_t p = 0; p < g.start.size(); ++p) {
        Runs& r = (*runs)[p];
        bool open = false;
        for (std::size_t v = g.start[p]; v < g.start[p] + g.count[p]; ++v) {
            const float* m = &mapped[v * 3];
            if (m[2] < 0.5f) {
                open = false;
                continue;
            }
            if (!open) {
                r.push_back(std::vector<Point>());
                open = true;
            }
            r.back().push_back(pt(m[0], m[1]));
        }
    }
}

const char* const kVertexShader = "#version 130\n"
                                  "in vec2 position;\n"
                                  "uniform sampler2D displacement;\n"
                                  "uniform vec2 origin;\n"
                                  "uniform float latticeStep;\n"
                                  "uniform ivec2 latticeSize;\n"
                                  "out vec2 mappedPosition;\n"
                                  "out float mappedValid;\n"
                                  "void main()\n"
                                  "{\n"
                                  "    vec2 g = (position - origin) / latticeStep;\n"
                                  "    vec2 f = floor(g);\n"
                                  "    ivec2 i = ivec2(f);\n"
                                  "    vec2 t = g - f;\n"
                                  "    mappedPosition = position;\n"
                                  "    mappedValid = 0.0;\n"
                                  "    if (i.x >= 0 && i.y >= 0 && i.x + 1 < latticeSize.x && i.y + 1 < latticeSize.y) {\n"
                                  "        vec2 a = texelFetch(displacement, i, 0).rg;\n"
                                  "        vec2 b = texelFetch(displacement, i + ivec2(1, 0), 0).rg;\n"
                                  "        vec2 c = texelFetch(displacement, i + ivec2(0, 1), 0).rg;\n"
                                  "        vec2 d = texelFetch(displacement, i + ivec2(1, 1), 0).rg;\n"
                                  "        vec2 m = max(max(abs(a), abs(b)), max(abs(c), abs(d)));\n"
                                  "        if (max(m.x, m.y) < 1e29) {\n"
                                  "            mappedPosition = position + mix(mix(a, b, t.x), mix(c, d, t.x), t.y);\n"
                                  "            mappedValid = 1.0;\n"
                                  "        }\n"
                                  "    }\n"
                                  "    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);\n"
                                  "}\n";

const char* const kFragmentShader = "#version 130\n"
                                    "out vec4 colour;\n"
                                    "void main()\n"
                                    "{\n"
                                    "    colour = vec4(0.0);\n"
                                    "}\n";

/**
 * @brief The grid displacement as a vertex shader whose output is captured by transform feedback
 * with rasterization off, so the mapped vertices can be read back and checked. Needs a current
 * context of OpenGL 3.0 or later.
 **/
class GpuDisplacer {
public:
    ~GpuDisplacer()
    {
        if (_texture) {
            glDeleteTextures(1, &_texture);
        }
        if (_vbo) {
            glDeleteBuffers(1, &_vbo);
        }
        if (_tfbo) {
            glDeleteBuffers(1, &_tfbo);
        }
        if (_vao) {
            glBindVertexArray(0);
            glDeleteVertexArrays(1, &_vao);
        }
        if (_program) {
            glUseProgram(0);
            glDeleteProgram(_program);
        }
    }

    bool init(std::string* why)
    {
        const GLuint vs = compile(GL_VERTEX_SHADER, kVertexShader, why);
        const GLuint fs = vs ? compile(GL_FRAGMENT_SHADER, kFragmentShader, why) : 0;
        if (!vs || !fs) {
            if (vs) {
                glDeleteShader(vs);
            }

            return false;
        }
        _program = glCreateProgram();
        glAttachShader(_program, vs);
        glAttachShader(_program, fs);
        glBindAttribLocation(_program, 0, "position");
        const GLchar* varyings[] = { "mappedPosition", "mappedValid" };
        glTransformFeedbackVaryings(_program, 2, varyings, GL_INTERLEAVED_ATTRIBS);
        glLinkProgram(_program);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint linked = 0;
        glGetProgramiv(_program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[2048] = { 0 };
            GLsizei n = 0;
            glGetProgramInfoLog(_program, (GLsizei)sizeof(log) - 1, &n, log);
            *why = std::string("linking failed: ") + log;

            return false;
        }
        _uTexture = glGetUniformLocation(_program, "displacement");
        _uOrigin = glGetUniformLocation(_program, "origin");
        _uStep = glGetUniformLocation(_program, "latticeStep");
        _uSize = glGetUniformLocation(_program, "latticeSize");
        glGenVertexArrays(1, &_vao);
        glGenBuffers(1, &_vbo);
        glGenBuffers(1, &_tfbo);
        glGenTextures(1, &_texture);
        glBindTexture(GL_TEXTURE_2D, _texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);

        return checkError("init", why);
    }

    void uploadLattice(const Lattice& l)
    {
        glBindTexture(GL_TEXTURE_2D, _texture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32F, l.nx, l.ny, 0, GL_RG, GL_FLOAT, l.rg.data());
        glBindTexture(GL_TEXTURE_2D, 0);
        glUseProgram(_program);
        glUniform1i(_uTexture, 0);
        glUniform2f(_uOrigin, (GLfloat)l.x1, (GLfloat)l.y1);
        glUniform1f(_uStep, (GLfloat)l.step);
        glUniform2i(_uSize, l.nx, l.ny);
        glUseProgram(0);
        glFinish();
    }

    void uploadVertices(const std::vector<float>& xy)
    {
        _count = (GLsizei)(xy.size() / 2);
        glBindVertexArray(_vao);
        glBindBuffer(GL_ARRAY_BUFFER, _vbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(xy.size() * sizeof(float)), xy.data(), GL_STATIC_DRAW);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
        glEnableVertexAttribArray(0);
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, _tfbo);
        glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, (GLsizeiptr)((std::size_t)_count * 3 * sizeof(float)), NULL, GL_DYNAMIC_READ);
        glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, 0);
        glFinish();
    }

    void draw()
    {
        glUseProgram(_program);
        glBindVertexArray(_vao);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, _texture);
        glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, _tfbo);
        glEnable(GL_RASTERIZER_DISCARD);
        glBeginTransformFeedback(GL_POINTS);
        glDrawArrays(GL_POINTS, 0, _count);
        glEndTransformFeedback();
        glDisable(GL_RASTERIZER_DISCARD);
        glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindVertexArray(0);
        glUseProgram(0);
        glFinish();
    }

    void readback(std::vector<float>* out)
    {
        out->assign((std::size_t)_count * 3, 0.f);
        glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, _tfbo);
        glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, (GLsizeiptr)(out->size() * sizeof(float)), out->data());
        glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, 0);
    }

    bool checkError(const char* where,
                    std::string* why)
    {
        const GLenum e = glGetError();
        if (e == GL_NO_ERROR) {
            return true;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "GL error 0x%x in %s", (unsigned)e, where);
        *why = buf;

        return false;
    }

private:
    static GLuint compile(GLenum type,
                          const char* source,
                          std::string* why)
    {
        const GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &source, NULL);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048] = { 0 };
            GLsizei n = 0;
            glGetShaderInfoLog(s, (GLsizei)sizeof(log) - 1, &n, log);
            *why = std::string("compiling failed: ") + log;
            glDeleteShader(s);

            return 0;
        }

        return s;
    }

    GLuint _program = 0;
    GLuint _vao = 0;
    GLuint _vbo = 0;
    GLuint _tfbo = 0;
    GLuint _texture = 0;
    GLint _uTexture = -1;
    GLint _uOrigin = -1;
    GLint _uStep = -1;
    GLint _uSize = -1;
    GLsizei _count = 0;
};

/**
 * @brief A render context of the app's pool made current on this thread, with GL rendering forced
 * on: llvmpipe otherwise reports it disabled.
 **/
class GlSession {
public:
    GlSession()
    {
        if (!appPTR->isOpenGLLoaded()) {
            _why = "OpenGL did not load";

            return;
        }
        appPTR->getGPUContextPool()->setRenderingEnabledForTests(true);
        _forced = true;
        if (!appPTR->getGPUContextPool()->isRenderingEnabled()) {
            _why = "OpenGL rendering stayed disabled in the GPU context pool";

            return;
        }
        try {
            _context = appPTR->getGPUContextPool()->attachGLContextToRender();
        } catch (const std::exception& e) {
            _why = std::string("no render context: ") + e.what();

            return;
        }
        if (!_context) {
            _why = "no render context";

            return;
        }
        _context->setContextCurrentNoRender();
        if (!GLAD_GL_VERSION_3_0) {
            _why = "the context is older than OpenGL 3.0";

            return;
        }
        _ok = true;
    }

    ~GlSession()
    {
        if (_context) {
            OSGLContext::unsetCurrentContextNoRender();
            appPTR->getGPUContextPool()->releaseGLContextFromRender(_context);
        }
        if (_forced) {
            appPTR->getGPUContextPool()->setRenderingEnabledForTests(std::nullopt);
        }
    }

    GlSession(const GlSession&) = delete;
    GlSession& operator=(const GlSession&) = delete;

    bool ok() const
    {
        return _ok;
    }

    const std::string& why() const
    {
        return _why;
    }

private:
    OSGLContextPtr _context;
    std::string _why;
    bool _forced = false;
    bool _ok = false;
};

struct Drawn {
    std::vector<Runs> runs;
    std::vector<OverlayPointMap::Result> results;
    std::vector<Point> anchors;

    std::size_t vertices() const
    {
        std::size_t n = 0;

        for (const Runs& r : runs) {
            for (const std::vector<Point>& run : r) {
                n += run.size();
            }
        }

        return n;
    }

    int count(OverlayPointMap::Result which) const
    {
        return (int)std::count(results.begin(), results.end(), which);
    }
};

void
resize(const Scene& scene,
       Drawn* d)
{
    d->runs.resize(scene.polylines.size());
    d->results.resize(scene.polylines.size());
    d->anchors.resize(scene.anchors.size());
}

void
drawExact(const OverlayPointMap::OverlayMapChain& chain,
          const Scene& scene,
          Drawn* d)
{
    resize(scene, d);
    for (std::size_t i = 0; i < scene.polylines.size(); ++i) {
        d->results[i] = chain.mapPolyline(kTime, ViewIdx(0), scene.polylines[i], true, kTolerancePx, kViewportScale, &d->runs[i]);
    }
    for (std::size_t i = 0; i < scene.anchors.size(); ++i) {
        chain.mapPoint(kTime, ViewIdx(0), scene.anchors[i], &d->anchors[i]);
    }
}

void
drawExactParallel(const OverlayPointMap::OverlayMapChain& chain,
                  const Scene& scene,
                  Drawn* d)
{
    resize(scene, d);
    const int polylines = (int)scene.polylines.size();
    forEachParallel(polylines + (int)scene.anchors.size(), [&](int i) {
        if (i < polylines) {
            d->results[i] = chain.mapPolyline(kTime, ViewIdx(0), scene.polylines[i], true, kTolerancePx, kViewportScale, &d->runs[i]);
        } else {
            chain.mapPoint(kTime, ViewIdx(0), scene.anchors[i - polylines], &d->anchors[i - polylines]);
        }
    });
}

void
drawGrid(const DisplacementGrid& grid,
         const Scene& scene,
         Drawn* d)
{
    const OverlayPointMap::SeededPointFn fn = [&grid](const Point& in, const Point& /*seed*/, Point* out) {
        return grid.lookup(in, out) ? OverlayPointMap::eMapped : OverlayPointMap::eUnmappable;
    };

    resize(scene, d);
    for (std::size_t i = 0; i < scene.polylines.size(); ++i) {
        d->results[i] = OverlayPointMap::mapPolyline(fn, scene.polylines[i], true, kTolerancePx, kViewportScale, &d->runs[i]);
    }
    for (std::size_t i = 0; i < scene.anchors.size(); ++i) {
        grid.lookup(scene.anchors[i], &d->anchors[i]);
    }
}

/**
 * @brief Exactly mapped points densely along the curves of the first kAccuracyShapes shapes, each
 * with the polyline it lies on; points the chain cannot map are left out.
 **/
struct Reference {
    std::vector<std::size_t> polyline;
    std::vector<Point> source;
    std::vector<Point> mapped;
};

Reference
makeReference(const OverlayPointMap::OverlayMapChain& chain,
              const Scene& scene)
{
    Reference ref;
    const std::size_t shapes = std::min((std::size_t)kAccuracyShapes, (std::size_t)scene.shapes);

    for (std::size_t s = 0; s < shapes; ++s) {
        const std::size_t index = 2 * s;
        const std::vector<Point>& line = scene.polylines[index];
        std::vector<Point> seeds;
        for (std::size_t k = 0; k < line.size(); ++k) {
            const Point& a = line[k];
            const Point& b = line[(k + 1) % line.size()];
            for (int j = 0; j < kReferenceSamplesPerEdge; ++j) {
                const double t = (double)j / kReferenceSamplesPerEdge;
                const Point p = pt(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
                Point q;
                if (OverlayPointMap::isUsable(chain.mapPoint(kTime, ViewIdx(0), p, &q, &seeds))) {
                    ref.polyline.push_back(index);
                    ref.source.push_back(p);
                    ref.mapped.push_back(q);
                }
            }
        }
    }

    return ref;
}

// How far each reference point lies from the runs drawn for its polyline.
std::vector<double>
curveErrors(const Reference& ref,
            const std::vector<Runs>& runs)
{
    std::vector<double> errors;

    for (std::size_t k = 0; k < ref.mapped.size(); ++k) {
        const Runs& r = runs[ref.polyline[k]];
        double nearest = std::numeric_limits<double>::max();
        for (const std::vector<Point>& run : r) {
            if (run.size() == 1) {
                nearest = std::min(nearest, dist(ref.mapped[k], run[0]));
            }
            for (std::size_t i = 0; i + 1 < run.size(); ++i) {
                nearest = std::min(nearest, segmentDistance(ref.mapped[k], run[i], run[i + 1]));
            }
        }
        if (nearest < std::numeric_limits<double>::max()) {
            errors.push_back(nearest * kViewportScale);
        }
    }

    return errors;
}

int
mismatches(const Drawn& a,
           const Drawn& b)
{
    int n = 0;

    for (std::size_t i = 0; i < a.runs.size(); ++i) {
        if ((a.results[i] != b.results[i]) || (a.runs[i].size() != b.runs[i].size())) {
            ++n;
            continue;
        }
        for (std::size_t r = 0; r < a.runs[i].size(); ++r) {
            const std::vector<Point>& x = a.runs[i][r];
            const std::vector<Point>& y = b.runs[i][r];
            bool same = x.size() == y.size();
            for (std::size_t k = 0; same && (k < x.size()); ++k) {
                same = (x[k].x == y[k].x) && (x[k].y == y[k].y);
            }
            n += same ? 0 : 1;
        }
    }

    return n;
}

struct BenchChain {
    std::string name;
    NodePtr lens;
    OverlayPointMap::OverlayMapChain chain;
    bool nudged = false;

    bool nudge()
    {
        nudged = !nudged;

        return setKnobValues(lens, kLensDistortionParamPFC3, { kLensC3 + (nudged ? kLensC3Nudge : 0.) });
    }

    void restore()
    {
        if (nudged) {
            nudge();
        }
    }
};

// Maps probes over the area until no leg is waiting for an image.
bool
settle(const OverlayPointMap::OverlayMapChain& chain,
       const RectD& area)
{
    const std::vector<Point> probes = OverlayPointMap::sampleGrid(area, 256.);

    for (int attempt = 0; attempt < 8; ++attempt) {
        bool pending = false;
        for (const Point& p : probes) {
            Point q;
            pending |= (chain.mapPoint(kTime, ViewIdx(0), p, &q) == OverlayPointMap::ePending);
        }
        if (!pending) {
            return true;
        }
        if (!OverlayMapFetch::waitForFetches(kFetchTimeoutMs)) {
            return false;
        }
    }

    return false;
}

bool
skipWithoutOpenGL(const std::string& why)
{
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");

    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << why;
    } else {
        std::cout << "[  SKIPPED ] OverlayWarpBench GPU approach: " << why
                  << "; approach c runs emulated on the CPU (c_emulated)" << std::endl;
    }

    return true;
}
} // namespace

class OverlayWarpBench
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        registerTestNodes();
        EXPECT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
        OverlayMapFetch::clearCache();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "overlayWarpBench2048x1080", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        EXPECT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
        OverlayMapFetch::clearCache();
        BaseTest::TearDown();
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

    bool makeChain(const std::string& name,
                   BenchChain* bc)
    {
        const bool all = (name == "all");
        NodePtr up = node(PLUGINID_NATRON_CONSTANT, PLUGIN_MAJOR_NATRON_CONSTANT);

        if (!up) {
            return false;
        }
        EXPECT_TRUE(setKnobValue(up, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentProject)));
        EXPECT_TRUE(setKnobValues(up, kConstantParamColor, { 0.5, 0.5, 0.5, 1. }));
        bc->name = name;
        if (all || (name == "lens")) {
            NodePtr lens = node(PLUGINID_NATRON_LENSDISTORTION, PLUGIN_MAJOR_NATRON_LENSDISTORTION, up, kLensDistortionInputSource);
            if (!lens) {
                return false;
            }
            EXPECT_TRUE(setKnobValue(lens, kLensDistortionParamModel, std::string(kLensDistortionModelPFBarrel)));
            EXPECT_TRUE(setKnobValues(lens, kLensDistortionParamPFC3, { kLensC3 }));
            bc->chain.append(lens->getEffectInstance(), kLensDistortionInputSource, OverlayPointMap::eDirectionForward);
            bc->lens = lens;
            up = lens;
        }
        if (all || (name == "spline")) {
            NodePtr warp = node(PLUGINID_NATRON_SPLINEWARP, PLUGIN_MAJOR_NATRON_SPLINEWARP, up, kSplineWarpInputSource);
            if (!warp) {
                return false;
            }
            EXPECT_TRUE(setKnobValues(warp, kSplineWarpParamBoundaryBBox, { 0. }));
            const SplineWarpContextPtr ctx = SplineWarpTestCurves::contextOf(warp);
            EXPECT_TRUE(bool(SplineWarpTestCurves::linkQuad(ctx, 500., 300., 200., 40., 20., 1.2)));
            EXPECT_TRUE(bool(SplineWarpTestCurves::linkQuad(ctx, 1400., 600., 200., -30., 25., 0.85)));
            bc->chain.append(warp->getEffectInstance(), kSplineWarpInputSource, OverlayPointMap::eDirectionForward);
            up = warp;
        }
        if (all || (name == "stmap")) {
            NodePtr uv = createNodeAtMajor(getApp(), kTestPluginIDOverlayWarpBenchUV, -1);
            NodePtr stmap = node(PLUGINID_NATRON_STMAP, PLUGIN_MAJOR_NATRON_STMAP);
            if (!uv || !stmap) {
                return false;
            }
            connectNodes(uv, stmap, kSTMapInputUV, true);
            connectNodes(up, stmap, kSTMapInputSource, true);
            EXPECT_TRUE(setChannelSelect(stmap, kSTMapParamChannelU, "rgba.R"));
            EXPECT_TRUE(setChannelSelect(stmap, kSTMapParamChannelV, "rgba.G"));
            bc->chain.append(stmap->getEffectInstance(), kSTMapInputSource, OverlayPointMap::eDirectionForward);
        }

        return !bc->chain.empty();
    }

    void runPen(BenchChain& bc,
                bool full);
    void runGpu(BenchChain& bc,
                const std::vector<Scene>& scenes,
                const std::vector<Reference>& references,
                bool full);
    void runCase(const std::string& chainName);
};

void
OverlayWarpBench::runPen(BenchChain& bc,
                         bool full)
{
    const OverlayPointMap::OverlayMapChain& chain = bc.chain;
    const OverlayPointMap::OverlayMapChain back = chain.inverted();
    const OverlayPointMap::PointFn forward = [&chain](const Point& in, Point* out) {
        return chain.mapPoint(kTime, ViewIdx(0), in, out);
    };
    const RectD format(0., 0., kWidth, kHeight);
    std::vector<Point> path;
    for (int i = 0; i < kPenEvents; ++i) {
        const double f = (double)i / (kPenEvents - 1);
        path.push_back(pt(0.05 * kWidth + 0.9 * kWidth * f, 0.5 * kHeight + 0.4 * kHeight * std::sin(2. * M_PI * f)));
    }
    std::vector<Point> estimates(path.size());
    std::vector<bool> found(path.size());

    const auto check = [&](const char* approach) {
        std::vector<double> errors;
        int failures = 0;
        for (std::size_t i = 0; i < path.size(); ++i) {
            Point q;
            if (!found[i] || !OverlayPointMap::isUsable(forward(estimates[i], &q))) {
                ++failures;
                continue;
            }
            errors.push_back(dist(q, path[i]) * kViewportScale);
        }
        reportErrors(approach, bc.name, -1, "pen_err", errors);
        report(approach, bc.name, -1, "pen_failures", failures);
        EXPECT_LE(failures, kPenEvents / 10) << approach << " " << bc.name;

        return percentile(errors, 0.99);
    };

    OverlayPointMap::InvertOptions options;
    options.seedRegion = format;
    options.seedStep = kGridRootStep;
    const double newtonMs = medianMs(full, [&]() {
        Point seed = path[0];
        for (std::size_t i = 0; i < path.size(); ++i) {
            found[i] = OverlayPointMap::invertNumerically(forward, path[i], seed, &estimates[i], options) == OverlayPointMap::eMapped;
            seed = found[i] ? estimates[i] : path[i];
        }
    });
    report("pen_newton", bc.name, -1, "pen_us", 1000. * newtonMs / kPenEvents);
    EXPECT_LE(check("pen_newton"), 0.5) << bc.name;

    const double legwiseMs = medianMs(full, [&]() {
        std::vector<Point> seeds;
        for (std::size_t i = 0; i < path.size(); ++i) {
            found[i] = OverlayPointMap::isUsable(back.mapPoint(kTime, ViewIdx(0), path[i], &estimates[i], &seeds));
        }
    });
    report("pen_legwise", bc.name, -1, "pen_us", 1000. * legwiseMs / kPenEvents);
    EXPECT_LE(check("pen_legwise"), 0.5) << bc.name;

    DisplacementGrid inverse;
    const OverlayPointMap::PointFn backward = [&back](const Point& in, Point* out) {
        return back.mapPoint(kTime, ViewIdx(0), in, out);
    };
    const double buildMs = medianMs(full, [&]() { inverse.build(backward, format, true); });
    EXPECT_FALSE(inverse.pending()) << bc.name;
    report("pen_inverse_grid", bc.name, -1, "grid_build_mt_ms", buildMs);
    report("pen_inverse_grid", bc.name, -1, "grid_samples", (double)inverse.samples());
    const double gridMs = medianMs(full, [&]() {
        for (std::size_t i = 0; i < path.size(); ++i) {
            found[i] = inverse.lookup(path[i], &estimates[i]);
        }
    });
    report("pen_inverse_grid", bc.name, -1, "pen_us", 1000. * gridMs / kPenEvents);
    EXPECT_LE(check("pen_inverse_grid"), 2.) << bc.name;
}

void
OverlayWarpBench::runGpu(BenchChain& bc,
                         const std::vector<Scene>& scenes,
                         const std::vector<Reference>& references,
                         bool full)
{
    const OverlayPointMap::OverlayMapChain& chain = bc.chain;
    const OverlayPointMap::PointFn exact = [&chain](const Point& in, Point* out) {
        return chain.mapPoint(kTime, ViewIdx(0), in, out);
    };
    const RectD format(0., 0., kWidth, kHeight);
    DisplacementGrid grid;
    EXPECT_TRUE(grid.build(exact, format, true)) << bc.name;

    // llvmpipe raises floating-point exceptions a debug build would trap.
    const fp::FpTrapGuard noTraps;
    GlSession session;
    std::unique_ptr<GpuDisplacer> gpu;
    if (session.ok()) {
        gpu.reset(new GpuDisplacer);
        std::string why;
        if (!gpu->init(&why)) {
            ADD_FAILURE() << "the displacement shader failed: " << why;
            gpu.reset();
        }
    } else {
        skipWithoutOpenGL(session.why());
    }
    const char* approach = gpu ? "c" : "c_emulated";

    Lattice lattice;
    const double uploadMs = medianMs(full, [&]() {
        lattice = makeLattice(grid);
        if (gpu) {
            gpu->uploadLattice(lattice);
        }
    });
    report(approach, bc.name, -1, "grid_upload_ms", uploadMs);
    report(approach, bc.name, -1, "lattice_texels", (double)lattice.nx * lattice.ny);
    report(approach, bc.name, -1, "lattice_step_px", lattice.step);

    for (std::size_t s = 0; s < scenes.size(); ++s) {
        const Scene& scene = scenes[s];
        GpuScene g;
        const double vboMs = medianMs(full, [&]() {
            g = presubdivide(scene);
            if (gpu) {
                gpu->uploadVertices(g.xy);
            }
        });
        report(approach, bc.name, scene.shapes, "vbo_upload_ms", vboMs);
        report(approach, bc.name, scene.shapes, "gpu_vertices", (double)g.vertices());

        std::vector<float> mapped(g.vertices() * 3);
        const auto drawOnce = [&]() {
            if (gpu) {
                gpu->draw();
            } else {
                for (std::size_t v = 0; v < g.vertices(); ++v) {
                    emulateLookup(lattice, g.xy[2 * v], g.xy[2 * v + 1], &mapped[3 * v]);
                }
            }
        };
        report(approach, bc.name, scene.shapes, "redraw_ms", medianMs(full, drawOnce));
        if (gpu) {
            gpu->readback(&mapped);
            std::string why;
            EXPECT_TRUE(gpu->checkError("draw", &why)) << why;
        }

        std::vector<Runs> runs;
        gpuRuns(g, mapped, &runs);
        const std::vector<double> curve = curveErrors(references[s], runs);
        reportErrors(approach, bc.name, scene.shapes, "curve_err", curve);

        std::vector<double> vertex;
        const std::size_t shapes = std::min((std::size_t)kAccuracyShapes, (std::size_t)scene.shapes);
        for (std::size_t p = 0; p < shapes; ++p) {
            const std::size_t index = 2 * p;
            std::vector<Point> seeds;
            for (std::size_t v = g.start[index]; v < g.start[index] + g.count[index]; ++v) {
                Point q;
                const Point in = pt(g.xy[2 * v], g.xy[2 * v + 1]);
                if ((mapped[3 * v + 2] > 0.5f) && OverlayPointMap::isUsable(chain.mapPoint(kTime, ViewIdx(0), in, &q, &seeds))) {
                    vertex.push_back(dist(q, pt(mapped[3 * v], mapped[3 * v + 1])) * kViewportScale);
                }
            }
        }
        reportErrors(approach, bc.name, scene.shapes, "vertex_err", vertex);
        EXPECT_FALSE(vertex.empty()) << bc.name;
        EXPECT_LE(percentile(vertex, 0.99), 2.) << approach << " " << bc.name;

        if (bc.lens) {
            const double changeMs = medianMs(full, [&]() {
                EXPECT_TRUE(bc.nudge());
                grid.build(exact, format, true);
                lattice = makeLattice(grid);
                if (gpu) {
                    gpu->uploadLattice(lattice);
                }
                drawOnce();
            });
            bc.restore();
            report(approach, bc.name, scene.shapes, "change_ms", changeMs);
        }
    }
}

void
OverlayWarpBench::runCase(const std::string& chainName)
{
    const bool full = fullBench();
    static bool headerPrinted = false;

    if (!headerPrinted) {
        headerPrinted = true;
        report("host", "-", -1, "hardware_threads", (double)std::thread::hardware_concurrency());
        report("host", "-", -1, "pool_threads", (double)QThreadPool::globalInstance()->maxThreadCount());
        report("host", "-", -1, "full_bench", full ? 1. : 0.);
    }

    BenchChain bc;
    ASSERT_TRUE(makeChain(chainName, &bc));
    const RectD format(0., 0., kWidth, kHeight);
    ASSERT_TRUE(settle(bc.chain, format)) << chainName;
    ASSERT_TRUE(settle(bc.chain.inverted(), format)) << chainName;
    const OverlayPointMap::OverlayMapChain& chain = bc.chain;
    const OverlayPointMap::PointFn exact = [&chain](const Point& in, Point* out) {
        return chain.mapPoint(kTime, ViewIdx(0), in, out);
    };

    std::vector<Scene> scenes;
    std::vector<Reference> references;
    for (int count : full ? std::vector<int> { 1, 100, 500 } : std::vector<int> { 1 }) {
        scenes.push_back(makeScene(count));
        references.push_back(makeReference(chain, scenes.back()));
        EXPECT_FALSE(references.back().mapped.empty()) << chainName;
    }

    DisplacementGrid grid;
    report("b", chainName, -1, "grid_build_ms", medianMs(full, [&]() { grid.build(exact, format, false); }));
    report("b", chainName, -1, "grid_build_mt_ms", medianMs(full, [&]() { grid.build(exact, format, true); }));
    ASSERT_FALSE(grid.pending()) << chainName;
    report("b", chainName, -1, "grid_samples", (double)grid.samples());
    report("b", chainName, -1, "grid_leaves", (double)grid.leaves());
    report("b", chainName, -1, "grid_min_step_px", grid.finestStep());

    for (std::size_t s = 0; s < scenes.size(); ++s) {
        const Scene& scene = scenes[s];
        const Reference& ref = references[s];
        const int n = scene.shapes;

        Drawn a;
        report("a", chainName, n, "redraw_ms", medianMs(full, [&]() { drawExact(chain, scene, &a); }));
        report("a", chainName, n, "anchors_ms", medianMs(full, [&]() {
                   for (std::size_t i = 0; i < scene.anchors.size(); ++i) {
                       chain.mapPoint(kTime, ViewIdx(0), scene.anchors[i], &a.anchors[i]);
                   }
               }));
        report("a", chainName, n, "out_vertices", (double)a.vertices());
        EXPECT_EQ(0, a.count(OverlayPointMap::ePending)) << chainName;
        report("a", chainName, n, "unmappable_polylines", a.count(OverlayPointMap::eUnmappable));
        const std::vector<double> curveA = curveErrors(ref, a.runs);
        reportErrors("a", chainName, n, "curve_err", curveA);
        EXPECT_LE(percentile(curveA, 0.99), 2. * kTolerancePx) << chainName;

        Drawn b;
        report("b", chainName, n, "redraw_ms", medianMs(full, [&]() { drawGrid(grid, scene, &b); }));
        report("b", chainName, n, "out_vertices", (double)b.vertices());
        report("b", chainName, n, "unmappable_polylines", b.count(OverlayPointMap::eUnmappable));
        const std::vector<double> curveB = curveErrors(ref, b.runs);
        reportErrors("b", chainName, n, "curve_err", curveB);
        EXPECT_LE(percentile(curveB, 0.99), 2. * kTolerancePx) << chainName;
        std::vector<double> vertexB;
        for (std::size_t k = 0; k < ref.source.size(); ++k) {
            Point q;
            if (grid.lookup(ref.source[k], &q)) {
                vertexB.push_back(dist(q, ref.mapped[k]) * kViewportScale);
            }
        }
        reportErrors("b", chainName, n, "vertex_err", vertexB);
        EXPECT_LE(percentile(vertexB, 0.99), 2.) << chainName;

        Drawn d;
        report("d", chainName, n, "redraw_ms", medianMs(full, [&]() { drawExactParallel(chain, scene, &d); }));
        const int differing = mismatches(a, d);
        report("d", chainName, n, "mismatch_vs_a", differing);
        EXPECT_EQ(0, differing) << chainName;

        if (bc.lens) {
            report("a", chainName, n, "change_ms", medianMs(full, [&]() {
                       EXPECT_TRUE(bc.nudge());
                       drawExact(chain, scene, &a);
                   }));
            report("b", chainName, n, "change_ms", medianMs(full, [&]() {
                       EXPECT_TRUE(bc.nudge());
                       grid.build(exact, format, true);
                       drawGrid(grid, scene, &b);
                   }));
            report("d", chainName, n, "change_ms", medianMs(full, [&]() {
                       EXPECT_TRUE(bc.nudge());
                       drawExactParallel(chain, scene, &d);
                   }));
            bc.restore();
            grid.build(exact, format, true);
        }
    }

    runGpu(bc, scenes, references, full);
    runPen(bc, full);
}

TEST_F(OverlayWarpBench, LensDistortion)
{
    runCase("lens");
}

TEST_F(OverlayWarpBench, SplineWarp)
{
    runCase("spline");
}

TEST_F(OverlayWarpBench, STMap)
{
    runCase("stmap");
}

TEST_F(OverlayWarpBench, AllThreeChained)
{
    runCase("all");
}
