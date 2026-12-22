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

#include "TexelSplat.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>

#include "Engine/AppManager.h"
#include "Engine/GpuContext.h"
#include "Engine/Nodes/Merge/MergeOps.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/PoolParallelFor.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Nodes/Scene/TexelSplatDevice.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace TexelSplat {
bool
PaintView::init(const SceneRaster::ExplicitCamera& camera,
                std::string* error)
{
    const RectD bounds = USDTexturePaintView::paintSpaceBounds(camera.aspect);
    width = bounds.width();
    height = bounds.height();
    SceneRaster::CameraArgs args;
    args.explicitCamera = camera;
    args.width = (int)width;
    args.height = (int)height;
    if (!SceneRaster::cameraFrustum(UsdStageRefPtr(), args, &frustum, error)) {
        return false;
    }
    worldToCamera = frustum.ComputeViewMatrix();
    viewProjection = worldToCamera * frustum.ComputeProjectionMatrix();
    perspective = frustum.GetProjectionType() == GfFrustum::Perspective;
    viewHeight = camera.viewHeight;

    return true;
}

double
PaintView::worldPerUnit(const GfVec3d& p) const
{
    if (!perspective) {
        return viewHeight / height;
    }
    const double depth = -(GfVec4d(p[0], p[1], p[2], 1.) * worldToCamera)[2];

    return (depth > 0.) ? viewHeight * depth / height : 0.;
}

bool
PaintView::project(const GfVec3d& p,
                   double* x,
                   double* y) const
{
    const GfVec4d clip = GfVec4d(p[0], p[1], p[2], 1.) * viewProjection;
    if (!(clip[3] > 0.)) {
        return false;
    }
    *x = (clip[0] / clip[3] + 1.) * 0.5 * width;
    *y = (clip[1] / clip[3] + 1.) * 0.5 * height;

    return std::isfinite(*x) && std::isfinite(*y);
}

GfRay
PaintView::ray(double x,
               double y) const
{
    return frustum.ComputeRay(GfVec2d(2. * x / width - 1., 2. * y / height - 1.));
}

bool
surfaceCentre(const PaintMeshIndex& index,
              const PaintView& view,
              double x,
              double y,
              GfVec3d* centre,
              double* worldPerUnit)
{
    PaintMeshIndex::Hit hit;
    if (!index.raycast(view.frustum, x / view.width, y / view.height, &hit)) {
        return false;
    }
    *centre = GfVec3d(hit.position);
    *worldPerUnit = view.worldPerUnit(*centre);

    return *worldPerUnit > 0.;
}

namespace {

    typedef TexelPages::PageKey PageKey;
    typedef TexelPages::PageData PageData;
    typedef RotoStrokeDabs::Dab Dab;
    typedef RotoStrokeDabs::Smear SmearDab;
    typedef PaintMeshIndex::TriangleRef TriangleRef;

    constexpr int kPage = TexelPages::kPageSize;
    // The last row of the UDIM grid, tile 9991 to 10000.
    constexpr int kLastTileRow = 899;

    int
    threadCount(int threads)
    {
        if (threads > 0) {
            return threads;
        }

        return appPTR ? std::max(1, appPTR->getNCPUsAvailableForEffect()) : 1;
    }

    int
    localIndex(int x,
               int y)
    {
        return (x % kPage) + (y % kPage) * kPage;
    }

    struct UvBox {
        double u0 = 0.;
        double v0 = 0.;
        double u1 = 0.;
        double v1 = 0.;
        bool empty = true;

        void add(double u,
                 double v)
        {
            if (empty) {
                u0 = u1 = u;
                v0 = v1 = v;
                empty = false;

                return;
            }
            u0 = std::min(u0, u);
            u1 = std::max(u1, u);
            v0 = std::min(v0, v);
            v1 = std::max(v1, v);
        }

        UvBox intersect(const UvBox& other) const
        {
            UvBox box;
            if (empty || other.empty) {
                return box;
            }
            box.u0 = std::max(u0, other.u0);
            box.v0 = std::max(v0, other.v0);
            box.u1 = std::min(u1, other.u1);
            box.v1 = std::min(v1, other.v1);
            box.empty = !(box.u1 >= box.u0) || !(box.v1 >= box.v0);

            return box;
        }
    };

    int
    clampTexel(double t,
               int size)
    {
        if (!(t > 0.)) {
            return 0;
        }

        return (t >= (double)size) ? size : (int)t;
    }

    // Calls fn(tile, x1, y1, x2, y2) with the texels of each tile whose centres box may hold, a margin of one texel included.
    template <typename F>
    void
    forEachTile(const UvBox& box,
                int size,
                F&& fn)
    {
        if (box.empty || !std::isfinite(box.u0) || !std::isfinite(box.u1) || !std::isfinite(box.v0) || !std::isfinite(box.v1)) {
            return;
        }
        const int tu0 = std::max(0, (int)std::floor(std::max(box.u0, -1.)));
        const int tu1 = std::min(9, (int)std::floor(std::min(box.u1, 10.)));
        const int tv0 = std::max(0, (int)std::floor(std::max(box.v0, -1.)));
        const int tv1 = std::min(kLastTileRow, (int)std::floor(std::min(box.v1, (double)kLastTileRow + 1.)));
        for (int tv = tv0; tv <= tv1; ++tv) {
            for (int tu = tu0; tu <= tu1; ++tu) {
                const int x1 = clampTexel(std::floor((box.u0 - tu) * size - 0.5), size);
                const int x2 = clampTexel(std::ceil((box.u1 - tu) * size - 0.5) + 1., size);
                const int y1 = clampTexel(std::floor((box.v0 - tv) * size - 0.5), size);
                const int y2 = clampTexel(std::ceil((box.v1 - tv) * size - 0.5) + 1., size);
                if ((x1 < x2) && (y1 < y2)) {
                    fn(1001 + tu + 10 * tv, x1, y1, x2, y2);
                }
            }
        }
    }

    // A target triangle with st, and the affine map from its plane to st.
    struct Triangle {
        GfVec3d corner[3];
        GfVec3d e1;
        GfVec3d e2;
        GfVec3d normal;
        GfVec2d st[3];
        const GfVec2f* stf = nullptr;
        double g11 = 0.;
        double g12 = 0.;
        double g22 = 0.;
        double det = 0.;

        bool init(const SceneRaster::TriangulatedMesh& mesh,
                  int t)
        {
            if ((t < 0) || ((std::size_t)t >= mesh.triangles.size()) || ((std::size_t)t >= mesh.hasSt.size()) || !mesh.hasSt[t] || ((std::size_t)(3 * t + 2) >= mesh.st.size()) || ((std::size_t)t >= mesh.normals.size())) {
                return false;
            }
            const GfVec3i& indices = mesh.triangles[t];
            for (int k = 0; k < 3; ++k) {
                if ((indices[k] < 0) || ((std::size_t)indices[k] >= mesh.worldPoints.size())) {
                    return false;
                }
                corner[k] = GfVec3d(mesh.worldPoints[indices[k]]);
                st[k] = GfVec2d(mesh.st[3 * t + k]);
            }
            stf = &mesh.st[3 * t];
            normal = GfVec3d(mesh.normals[t]);
            e1 = corner[1] - corner[0];
            e2 = corner[2] - corner[0];
            g11 = GfDot(e1, e1);
            g12 = GfDot(e1, e2);
            g22 = GfDot(e2, e2);
            det = g11 * g22 - g12 * g12;

            return (det > 1e-12 * g11 * g22) && (GfDot(normal, normal) > 0.);
        }

        // X's projection onto the plane, as corner[0] + s * e1 + t * e2.
        void coordinates(const GfVec3d& x,
                         double* s,
                         double* t) const
        {
            const GfVec3d d = x - corner[0];
            const double r1 = GfDot(e1, d);
            const double r2 = GfDot(e2, d);
            *s = (g22 * r1 - g12 * r2) / det;
            *t = (g11 * r2 - g12 * r1) / det;
        }

        GfVec2d stAt(double s,
                     double t) const
        {
            return st[0] + s * (st[1] - st[0]) + t * (st[2] - st[0]);
        }

        // How fast st component k changes along the plane, per world unit, at most.
        double stGradient(int k) const
        {
            const double d1 = st[1][k] - st[0][k];
            const double d2 = st[2][k] - st[0][k];

            return std::sqrt(std::max(0., (g22 * d1 * d1 - 2. * g12 * d1 * d2 + g11 * d2 * d2) / det));
        }

        GfVec3d point(const float* weights) const
        {
            return (double)weights[0] * corner[0] + (double)weights[1] * corner[1] + (double)weights[2] * corner[2];
        }

        UvBox stBox() const
        {
            UvBox box;
            for (int k = 0; k < 3; ++k) {
                box.add(st[k][0], st[k][1]);
            }

            return box;
        }
    };

    class VisibilityCache;

    struct Setup {
        const Context* context = nullptr;
        const PaintMeshIndex* index = nullptr;
        PaintView view;
        int size = 0;
        int threads = 1;
        // Null for footprints() to test every texel it finds.
        VisibilityCache* visibility = nullptr;

        bool cancelled() const
        {
            return context->cancelled && context->cancelled();
        }

        bool raycast(double x,
                     double y,
                     PaintMeshIndex::Hit* hit) const
        {
            return index->raycast(view.frustum, x / view.width, y / view.height, hit) && hit->hasSt && (hit->udimTile >= 1001);
        }
    };

    // The dab's opacity at r from its centre, as renderDot() draws its radial gradient.
    double
    dabAlpha(const Dab& dab,
             double r)
    {
        if (!(r <= dab.externalRadius)) {
            return 0.;
        }
        const std::vector<std::pair<double, double>>& stops = dab.opacityStops;
        if (stops.empty()) {
            return dab.opacity;
        }
        const double span = dab.externalRadius - dab.internalRadius;
        double t = (span > 0.) ? (r - dab.internalRadius) / span : ((r < dab.internalRadius) ? 0. : 1.);
        t = std::max(0., std::min(1., t));
        if (t <= stops.front().first) {
            return stops.front().second;
        }
        for (std::size_t i = 1; i < stops.size(); ++i) {
            if (t <= stops[i].first) {
                const std::pair<double, double>& a = stops[i - 1];
                const std::pair<double, double>& b = stops[i];
                const double w = (b.first > a.first) ? (t - a.first) / (b.first - a.first) : 1.;

                return a.second + (b.second - a.second) * w;
            }
        }

        return stops.back().second;
    }

    struct TexelHit {
        int tile = 0;
        int x = 0;
        int y = 0;
        float alpha = 0.f;
        int mesh = -1;
        int triangle = -1;
        GfVec3f position = GfVec3f(0.f);
        GfVec3f normal = GfVec3f(0.f);
    };

    bool
    texelBefore(const TexelHit& a,
                const TexelHit& b)
    {
        if (a.tile != b.tile) {
            return a.tile < b.tile;
        }
        if (a.y != b.y) {
            return a.y < b.y;
        }

        return a.x < b.x;
    }

    // The target triangles whose view bounds meet a rectangle of paint space.
    class ScreenBins {
    public:
        void build(const Setup& s,
                   const RectD& area)
        {
            _area = area;
            _cellWidth = std::max(1e-9, area.width() / kCells);
            _cellHeight = std::max(1e-9, area.height() / kCells);
            _cells.assign((std::size_t)kCells * kCells, std::vector<TriangleRef>());
            const std::vector<SceneRaster::TriangulatedMesh>& targets = s.index->targets();
            for (int m = 0; m < (int)targets.size(); ++m) {
                for (int t = 0; t < (int)targets[m].triangles.size(); ++t) {
                    Triangle tri;
                    if (!tri.init(targets[m], t)) {
                        continue;
                    }
                    TriangleRef ref;
                    ref.mesh = m;
                    ref.triangle = t;
                    double x0 = 0., y0 = 0., x1 = 0., y1 = 0.;
                    int projected = 0;
                    for (int k = 0; k < 3; ++k) {
                        double x, y;
                        if (!s.view.project(tri.corner[k], &x, &y)) {
                            continue;
                        }
                        x0 = projected ? std::min(x0, x) : x;
                        x1 = projected ? std::max(x1, x) : x;
                        y0 = projected ? std::min(y0, y) : y;
                        y1 = projected ? std::max(y1, y) : y;
                        ++projected;
                    }
                    if (projected == 0) {
                        continue;
                    }
                    if (projected < 3) {
                        _everywhere.push_back(ref);
                        continue;
                    }
                    if ((x1 < area.x1) || (x0 > area.x2) || (y1 < area.y1) || (y0 > area.y2)) {
                        continue;
                    }
                    int cx0, cy0, cx1, cy1;
                    cells(x0, y0, x1, y1, &cx0, &cy0, &cx1, &cy1);
                    for (int cy = cy0; cy <= cy1; ++cy) {
                        for (int cx = cx0; cx <= cx1; ++cx) {
                            _cells[(std::size_t)cy * kCells + cx].push_back(ref);
                        }
                    }
                }
            }
        }

        void query(double x0,
                   double y0,
                   double x1,
                   double y1,
                   std::vector<TriangleRef>* refs) const
        {
            refs->assign(_everywhere.begin(), _everywhere.end());
            if ((x1 >= _area.x1) && (x0 <= _area.x2) && (y1 >= _area.y1) && (y0 <= _area.y2)) {
                int cx0, cy0, cx1, cy1;
                cells(x0, y0, x1, y1, &cx0, &cy0, &cx1, &cy1);
                for (int cy = cy0; cy <= cy1; ++cy) {
                    for (int cx = cx0; cx <= cx1; ++cx) {
                        const std::vector<TriangleRef>& cell = _cells[(std::size_t)cy * kCells + cx];
                        refs->insert(refs->end(), cell.begin(), cell.end());
                    }
                }
            }
            std::sort(refs->begin(), refs->end());
            refs->erase(std::unique(refs->begin(), refs->end()), refs->end());
        }

    private:
        static constexpr int kCells = 64;

        void cells(double x0,
                   double y0,
                   double x1,
                   double y1,
                   int* cx0,
                   int* cy0,
                   int* cx1,
                   int* cy1) const
        {
            const auto cell = [](double t, double origin, double extent) {
                const double c = std::floor((t - origin) / extent);

                return (int)std::max(0., std::min((double)(kCells - 1), c));
            };
            *cx0 = cell(x0, _area.x1, _cellWidth);
            *cx1 = cell(x1, _area.x1, _cellWidth);
            *cy0 = cell(y0, _area.y1, _cellHeight);
            *cy1 = cell(y1, _area.y1, _cellHeight);
        }

        RectD _area;
        double _cellWidth = 1.;
        double _cellHeight = 1.;
        std::vector<std::vector<TriangleRef>> _cells;
        std::vector<TriangleRef> _everywhere;
    };

    struct DabPlan {
        bool valid = false;
        GfVec3d centre = GfVec3d(0.);
        double worldPerUnit = 0.;
        std::vector<TriangleRef> triangles;
    };

    // The st bounds, on tri's plane, of what the dab's disc covers in the view.
    UvBox
    viewClip(const Setup& s,
             const Dab& dab,
             const Triangle& tri,
             const UvBox& triBox)
    {
        // The polygon's corners lie outside the disc, so its preimage on the plane holds the disc's.
        const int kSides = 8;
        const double reach = dab.externalRadius / std::cos(M_PI / kSides);
        UvBox box;
        for (int i = 0; i < kSides; ++i) {
            const double angle = 2. * M_PI * i / kSides;
            const GfRay ray = s.view.ray(dab.center.x + reach * std::cos(angle), dab.center.y + reach * std::sin(angle));
            const GfVec3d direction = ray.GetDirection();
            const double denominator = GfDot(direction, tri.normal);
            if (!(std::abs(denominator) > 1e-12 * direction.GetLength())) {
                return triBox;
            }
            const double t = GfDot(tri.corner[0] - ray.GetStartPoint(), tri.normal) / denominator;
            if (!(t > 0.)) {
                return triBox;
            }
            double a, b;
            tri.coordinates(ray.GetStartPoint() + t * direction, &a, &b);
            const GfVec2d st = tri.stAt(a, b);
            box.add(st[0], st[1]);
        }

        return box.intersect(triBox);
    }

    // The st bounds of what the dab may lay on tri; false when it lays nothing there.
    bool
    dabClip(const Setup& s,
            const Dab& dab,
            const DabPlan& plan,
            const Triangle& tri,
            UvBox* clip)
    {
        const UvBox triBox = tri.stBox();
        if (s.context->footprint != eFootprintSurface) {
            *clip = viewClip(s, dab, tri, triBox);

            return true;
        }
        const double radius = dab.externalRadius * plan.worldPerUnit;
        const double distance = GfDot(plan.centre - tri.corner[0], tri.normal);
        const double rho2 = radius * radius - distance * distance;
        if (rho2 < 0.) {
            return false;
        }
        const double rho = std::sqrt(rho2);
        double a, b;
        tri.coordinates(plan.centre - distance * tri.normal, &a, &b);
        const GfVec2d st = tri.stAt(a, b);
        const double halfU = rho * tri.stGradient(0);
        const double halfV = rho * tri.stGradient(1);
        UvBox box;
        box.add(st[0] - halfU, st[1] - halfV);
        box.add(st[0] + halfU, st[1] + halfV);
        *clip = box.intersect(triBox);

        return true;
    }

    void
    splatTriangle(const Setup& s,
                  const Dab& dab,
                  const DabPlan& plan,
                  const TriangleRef& ref,
                  std::vector<TexelHit>* hits)
    {
        Triangle tri;
        if (!tri.init(s.index->targets()[ref.mesh], ref.triangle)) {
            return;
        }
        const bool surface = s.context->footprint == eFootprintSurface;
        const double radius = dab.externalRadius * plan.worldPerUnit;
        UvBox clip;
        if (!dabClip(s, dab, plan, tri, &clip)) {
            return;
        }
        const GfVec3f normal(tri.normal);
        forEachTile(clip, s.size, [&](int tile, int x1, int y1, int x2, int y2) {
            SceneRaster::rasterizeTexels(tri.stf, tile, s.size, x1, y1, x2, y2, [&](int x, int y, const float* weights) {
                const GfVec3d p = tri.point(weights);
                double alpha;
                if (surface) {
                    const double r = (p - plan.centre).GetLength();
                    if (!(r <= radius)) {
                        return;
                    }
                    alpha = dabAlpha(dab, r / plan.worldPerUnit);
                } else {
                    double px, py;
                    if (!s.view.project(p, &px, &py)) {
                        return;
                    }
                    alpha = dabAlpha(dab, std::hypot(px - dab.center.x, py - dab.center.y));
                }
                if (!(alpha > 0.)) {
                    return;
                }
                TexelHit hit;
                hit.tile = tile;
                hit.x = x;
                hit.y = y;
                hit.alpha = (float)alpha;
                hit.mesh = ref.mesh;
                hit.triangle = ref.triangle;
                hit.position = GfVec3f(p);
                hit.normal = normal;
                hits->push_back(hit);
            });
        });
    }

    /**
     * Whether the camera sees each texel a triangle covers, as PaintMeshIndex::visible() found it. A
     * texel's point and normal on a triangle are the same whichever dab covers it, so under one
     * camera a single test serves every dab of a stroke over that texel. Each texel has one slot,
     * held by the first triangle tested there; another triangle's texel is tested every time.
     **/
    class VisibilityCache {
    public:
        static constexpr std::int32_t kUnknown = -3;
        static constexpr std::int32_t kHidden = -2;
        static constexpr std::int32_t kVisible = -1;

        // state is kHidden or kVisible, or while footprints() runs, the index of a test pending.
        struct Slot {
            std::int32_t mesh = -1;
            std::int32_t triangle = -1;
            std::int32_t state = kUnknown;
        };

        // Reads under no lock, so only while nothing adds to the cache.
        class Reader {
        public:
            explicit Reader(const VisibilityCache& cache)
                : _cache(cache)
            {
            }

            std::int32_t state(const TexelHit& hit)
            {
                const PageKey key = TexelPages::pageOf(hit.tile, 0, hit.x, hit.y);
                if (!_page || (key != _key)) {
                    const std::map<PageKey, std::vector<Slot>>::const_iterator it = _cache._pages.find(key);
                    _key = key;
                    _page = (it != _cache._pages.end()) ? &it->second : &_none;
                }
                if (_page->empty()) {
                    return kUnknown;
                }
                const Slot& slot = (*_page)[localIndex(hit.x, hit.y)];

                return ((slot.mesh == hit.mesh) && (slot.triangle == hit.triangle) && (slot.state < 0)) ? slot.state : kUnknown;
            }

        private:
            const VisibilityCache& _cache;
            const std::vector<Slot> _none;
            PageKey _key;
            const std::vector<Slot>* _page = nullptr;
        };

        // The slot of hit's texel, made when missing; the caller adds to the cache alone.
        Slot& slot(const TexelHit& hit)
        {
            const PageKey key = TexelPages::pageOf(hit.tile, 0, hit.x, hit.y);
            if (!_last || (key != _lastKey)) {
                std::vector<Slot>& page = _pages[key];
                if (page.empty()) {
                    page.resize(TexelPages::kPageTexels);
                }
                _lastKey = key;
                _last = &page;
            }

            return (*_last)[localIndex(hit.x, hit.y)];
        }

        void clear()
        {
            _pages.clear();
            _last = nullptr;
        }

        std::size_t pageCount() const
        {
            return _pages.size();
        }

        std::uint64_t tests = 0;
        std::uint64_t reused = 0;

    private:
        std::map<PageKey, std::vector<Slot>> _pages;
        PageKey _lastKey;
        std::vector<Slot>* _last = nullptr;
    };

    /**
     * Orders hits by texelBefore as std::stable_sort() does, merging the runs between bounds pairwise
     * in place, each run being already in order as splatTriangle() finds it; any run out of order
     * falls back to std::stable_sort().
     **/
    void
    sortRuns(std::vector<TexelHit>* hits,
             std::vector<std::size_t> bounds)
    {
        const std::vector<TexelHit>::iterator begin = hits->begin();
        for (std::size_t r = 0; r + 1 < bounds.size(); ++r) {
            if (!std::is_sorted(begin + (std::ptrdiff_t)bounds[r], begin + (std::ptrdiff_t)bounds[r + 1], texelBefore)) {
                std::stable_sort(hits->begin(), hits->end(), texelBefore);

                return;
            }
        }
        while (bounds.size() > 2) {
            std::vector<std::size_t> merged;
            merged.reserve(bounds.size() / 2 + 2);
            std::size_t r = 0;
            for (; r + 2 < bounds.size(); r += 2) {
                std::inplace_merge(begin + (std::ptrdiff_t)bounds[r], begin + (std::ptrdiff_t)bounds[r + 1], begin + (std::ptrdiff_t)bounds[r + 2], texelBefore);
                merged.push_back(bounds[r]);
            }
            for (; r < bounds.size(); ++r) {
                merged.push_back(bounds[r]);
            }
            bounds.swap(merged);
        }
    }

    // The target triangles the dab may lay on; bins is needed by the View footprint only.
    void
    planDab(const Setup& s,
            const Dab& dab,
            const ScreenBins* bins,
            DabPlan* plan)
    {
        if (s.context->footprint == eFootprintSurface) {
            if (!surfaceCentre(*s.index, s.view, dab.center.x, dab.center.y, &plan->centre, &plan->worldPerUnit)) {
                return;
            }
            plan->triangles = s.index->trianglesInSphere(GfVec3f(plan->centre), (float)(dab.externalRadius * plan->worldPerUnit));
        } else {
            const double r = dab.externalRadius;
            bins->query(dab.center.x - r, dab.center.y - r, dab.center.x + r, dab.center.y + r, &plan->triangles);
        }
        plan->valid = !plan->triangles.empty();
    }

    /**
     * The texels each dab covers, visible from the camera: per dab ordered by tile, row and column,
     * each texel once, with the greatest opacity any of its triangles gives it.
     **/
    std::vector<std::vector<TexelHit>>
    footprints(const Setup& s,
               const std::vector<Dab>& dabs,
               const ScreenBins* bins)
    {
        const int count = (int)dabs.size();
        std::vector<DabPlan> plans(count);
        parallelForOnGlobalPool(count, s.threads, [&](int i) {
            planDab(s, dabs[i], bins, &plans[i]);
        });

        std::vector<std::pair<int, int>> pairs;
        for (int i = 0; i < count; ++i) {
            if (plans[i].valid) {
                for (int t = 0; t < (int)plans[i].triangles.size(); ++t) {
                    pairs.push_back(std::make_pair(i, t));
                }
            }
        }
        std::vector<std::vector<TexelHit>> pairHits(pairs.size());
        parallelForOnGlobalPool((int)pairs.size(), s.threads, [&](int p) {
            const int i = pairs[p].first;
            splatTriangle(s, dabs[i], plans[i], plans[i].triangles[pairs[p].second], &pairHits[p]);
        });

        std::vector<std::size_t> firstPair(count, pairs.size());
        for (std::size_t p = pairs.size(); p-- > 0;) {
            firstPair[pairs[p].first] = p;
        }

        VisibilityCache local;
        VisibilityCache& cache = s.visibility ? *s.visibility : local;
        const bool reuse = s.context->reuseVisibility;

        // Sorting before the hidden hits are dropped leaves the visible ones as sorting after would.
        std::vector<std::vector<TexelHit>> all(count);
        std::vector<std::vector<std::int32_t>> states(count);
        parallelForOnGlobalPool(count, s.threads, [&](int i) {
            if (!plans[i].valid) {
                return;
            }
            std::vector<TexelHit>& hits = all[i];
            std::vector<std::size_t> bounds(1, 0);
            std::size_t total = 0;
            for (std::size_t p = firstPair[i]; (p < pairs.size()) && (pairs[p].first == i); ++p) {
                total += pairHits[p].size();
            }
            hits.reserve(total);
            for (std::size_t p = firstPair[i]; (p < pairs.size()) && (pairs[p].first == i); ++p) {
                if (pairHits[p].empty()) {
                    continue;
                }
                hits.insert(hits.end(), pairHits[p].begin(), pairHits[p].end());
                bounds.push_back(hits.size());
                std::vector<TexelHit>().swap(pairHits[p]);
            }
            std::vector<std::int32_t>& state = states[i];
            state.assign(hits.size(), VisibilityCache::kUnknown);
            if (!reuse) {
                std::stable_sort(hits.begin(), hits.end(), texelBefore);

                return;
            }
            sortRuns(&hits, bounds);
            VisibilityCache::Reader reader(cache);
            for (std::size_t h = 0; h < hits.size(); ++h) {
                state[h] = reader.state(hits[h]);
            }
        });

        // One test per texel and triangle not seen before, however many dabs cover it.
        std::vector<GfVec3f> points;
        std::vector<GfVec3f> normals;
        std::vector<VisibilityCache::Slot*> slots;
        std::uint64_t hitCount = 0;
        for (int i = 0; i < count; ++i) {
            hitCount += all[i].size();
            for (std::size_t h = 0; h < all[i].size(); ++h) {
                std::int32_t& state = states[i][h];
                if (state != VisibilityCache::kUnknown) {
                    continue;
                }
                const TexelHit& hit = all[i][h];
                if (!reuse) {
                    state = (std::int32_t)points.size();
                    points.push_back(hit.position);
                    normals.push_back(hit.normal);
                    slots.push_back(nullptr);
                    continue;
                }
                VisibilityCache::Slot& slot = cache.slot(hit);
                const bool empty = slot.mesh < 0;
                if (!empty && (slot.mesh == hit.mesh) && (slot.triangle == hit.triangle)) {
                    state = slot.state;
                    continue;
                }
                state = (std::int32_t)points.size();
                points.push_back(hit.position);
                normals.push_back(hit.normal);
                slots.push_back(empty ? &slot : nullptr);
                if (empty) {
                    slot.mesh = hit.mesh;
                    slot.triangle = hit.triangle;
                    slot.state = state;
                }
            }
        }
        const std::size_t tests = points.size();
        std::vector<std::uint8_t> seen(tests, 0);
        const std::size_t kChunk = 4096;
        parallelForOnGlobalPool((int)((tests + kChunk - 1) / kChunk), s.threads, [&](int c) {
            const std::size_t start = (std::size_t)c * kChunk;
            s.index->visible(points.data() + start, normals.data() + start, std::min(kChunk, tests - start), s.view.frustum, s.context->depthBias, seen.data() + start);
        });
        for (std::size_t t = 0; t < tests; ++t) {
            if (slots[t]) {
                slots[t]->state = seen[t] ? VisibilityCache::kVisible : VisibilityCache::kHidden;
            }
        }
        cache.tests += tests;
        cache.reused += hitCount - tests;

        std::vector<std::vector<TexelHit>> result(count);
        parallelForOnGlobalPool(count, s.threads, [&](int i) {
            std::vector<TexelHit>& out = result[i];
            for (std::size_t h = 0; h < all[i].size(); ++h) {
                const std::int32_t state = states[i][h];
                if (!((state >= 0) ? (seen[state] != 0) : (state == VisibilityCache::kVisible))) {
                    continue;
                }
                const TexelHit& hit = all[i][h];
                if (!out.empty() && !texelBefore(out.back(), hit)) {
                    if (hit.alpha > out.back().alpha) {
                        out.back() = hit;
                    }
                    continue;
                }
                out.push_back(hit);
            }
        });

        return result;
    }

    RectD
    dabArea(const std::vector<Dab>& dabs)
    {
        RectD area;
        bool first = true;
        for (const Dab& dab : dabs) {
            const double r = dab.externalRadius;
            const RectD disc(dab.center.x - r, dab.center.y - r, dab.center.x + r, dab.center.y + r);
            if (first) {
                area = disc;
                first = false;
            } else {
                area.merge(disc);
            }
        }

        return area;
    }

    const PageData&
    zeroPage()
    {
        static const PageData page;

        return page;
    }

    // A page the stroke wrote, as the pages held it before; base holds what the stroke found when
    // the page held only its base.
    struct Written {
        TexelPages::Snapshot journal;
        std::vector<GfHalf> base;
    };

    /*
     * The journal of the pages a pen-up's PageSync writes that the stroke had not written yet, taken
     * when the sync lands rather than when it starts, so that the base pages it reads are read off the
     * pen-up's path. Landing is what writes those pages, and whatever else writes them lands the sync
     * before it, so they still hold what the stroke found when the journal is taken.
     */
    struct DeferredJournal {
        std::mutex mutex;
        TexelPages* pages = nullptr;
        std::vector<PageKey> keys;
        // Under mutex: whether entries hold the journal.
        bool taken = false;
        std::map<PageKey, Written> entries;

        // Under mutex: journals keys as the pages hold them now, once.
        bool take(std::string* error)
        {
            if (taken) {
                return true;
            }
            std::vector<TexelPages::Snapshot> snapshots;
            if (!pages->snapshot(keys, &snapshots, error)) {
                return false;
            }
            for (std::size_t i = 0; i < keys.size(); ++i) {
                Written& entry = entries[keys[i]];
                entry.journal = std::move(snapshots[i]);
                if (!entry.journal.page) {
                    PageData pre;
                    if (!pages->read(keys[i], &pre, error)) {
                        entries.clear();

                        return false;
                    }
                    TexelPages::pack(pre, &entry.base);
                }
            }
            taken = true;

            return true;
        }
    };

    // Pages as they were before the stroke, though it may have written some of them since; zero when null.
    class PageSource {
    public:
        explicit PageSource(TexelPages* pages,
                            const std::map<PageKey, Written>* written = nullptr)
            : _pages(pages)
            , _written(written)
        {
        }

        bool empty() const
        {
            return !_pages;
        }

        bool read(const PageKey& key,
                  PageData* page,
                  std::string* error) const
        {
            if (_written) {
                const std::map<PageKey, Written>::const_iterator it = _written->find(key);
                if (it != _written->end()) {
                    if (it->second.journal.page) {
                        return TexelPages::readPage(it->second.journal.page, page, error);
                    }
                    TexelPages::unpack(it->second.base.data(), page);

                    return true;
                }
            }
            if (!_pages) {
                *page = PageData();

                return true;
            }

            return _pages->read(key, page, error);
        }

    private:
        TexelPages* _pages;
        const std::map<PageKey, Written>* _written;
    };

    struct PageWork {
        PageKey key;
        // This update's hits on the page in dab order: (dab, index in its footprint).
        std::vector<std::pair<int, int>> entries;
        std::vector<float> mask;
        // Per texel, the index in hits of the first hit over it, or -1; 0 when the brush needs no geometry.
        std::vector<int> first;
        std::vector<TexelHit> hits;
        // Texels the brush changed.
        std::vector<std::uint8_t> laid;
        PageData data;
        std::string error;
    };
    typedef std::map<PageKey, PageWork> Works;

    // Reads texels of some pages, through a cache of its own, so that each thread needs one.
    class Sampler {
    public:
        // Reads overlay's pages, then under's, then source's.
        Sampler(const PageSource& source,
                int plane,
                int size,
                const Works* overlay = nullptr,
                const Works* under = nullptr)
            : _source(source)
            , _plane(plane)
            , _size(size)
            , _overlay(overlay)
            , _under(under)
        {
        }

        const PageData* page(const PageKey& key,
                             std::string* error)
        {
            if (_last && (key == _lastKey)) {
                return _last;
            }
            const PageData* found = nullptr;
            for (const Works* works : { _overlay, _under }) {
                if (!found && works) {
                    const Works::const_iterator it = works->find(key);
                    if (it != works->end()) {
                        found = &it->second.data;
                    }
                }
            }
            if (!found && _source.empty()) {
                found = &zeroPage();
            }
            if (!found) {
                std::unique_ptr<PageData>& cached = _cache[key];
                if (!cached) {
                    std::unique_ptr<PageData> read(new PageData);
                    if (!_source.read(key, read.get(), error)) {
                        _cache.erase(key);

                        return nullptr;
                    }
                    cached = std::move(read);
                }
                found = cached.get();
            }
            _lastKey = key;
            _last = found;

            return found;
        }

        bool texel(int tile,
                   int x,
                   int y,
                   float* rgba,
                   float* touched,
                   std::string* error)
        {
            const PageData* data = page(TexelPages::pageOf(tile, _plane, x, y), error);
            if (!data) {
                return false;
            }
            const int i = localIndex(x, y);
            std::copy_n(data->rgba.data() + (std::size_t)i * 4, 4, rgba);
            if (touched) {
                *touched = data->touched[i];
            }

            return true;
        }

        // Bilinearly at st within tile, the tile's edges clamped.
        bool bilinear(int tile,
                      const GfVec2f& st,
                      float* rgba,
                      std::string* error)
        {
            const double fx = (st[0] - (double)((tile - 1001) % 10)) * _size - 0.5;
            const double fy = (st[1] - (double)((tile - 1001) / 10)) * _size - 0.5;
            const double x0 = std::floor(fx);
            const double y0 = std::floor(fy);
            const float wx = (float)(fx - x0);
            const float wy = (float)(fy - y0);
            const auto clampIndex = [this](double t) {
                return (int)std::max(0., std::min((double)(_size - 1), t));
            };
            const int xs[2] = { clampIndex(x0), clampIndex(x0 + 1.) };
            const int ys[2] = { clampIndex(y0), clampIndex(y0 + 1.) };
            const float weights[4] = { (1.f - wx) * (1.f - wy), wx * (1.f - wy), (1.f - wx) * wy, wx * wy };
            std::fill_n(rgba, 4, 0.f);
            for (int k = 0; k < 4; ++k) {
                float value[4];
                if (!texel(tile, xs[k & 1], ys[k >> 1], value, nullptr, error)) {
                    return false;
                }
                for (int c = 0; c < 4; ++c) {
                    rgba[c] += weights[k] * value[c];
                }
            }

            return true;
        }

    private:
        PageSource _source;
        int _plane;
        int _size;
        const Works* _overlay;
        const Works* _under;
        std::map<PageKey, std::unique_ptr<PageData>> _cache;
        PageKey _lastKey;
        const PageData* _last = nullptr;
    };

    // out = from + (to - from) * m on the stroke's channels, from elsewhere.
    void
    blendTowards(const Stroke& stroke,
                 const float* from,
                 const float* to,
                 float m,
                 float* out)
    {
        for (int c = 0; c < 4; ++c) {
            out[c] = stroke.channels[c] ? from[c] + (to[c] - from[c]) * m : from[c];
        }
    }

    // source over below.
    void
    over(const float* source,
         const float* below,
         float* out)
    {
        for (int c = 0; c < 4; ++c) {
            out[c] = source[c] + below[c] * (1.f - source[3]);
        }
    }

    // The paint at the point of the view that (x, y) copies from through the 3x3 transform.
    bool
    transformPoint(const double* transform,
                   double x,
                   double y,
                   double* sx,
                   double* sy)
    {
        const double w = transform[6] * x + transform[7] * y + transform[8];
        if (!(std::abs(w) > 0.)) {
            return false;
        }
        *sx = (transform[0] * x + transform[1] * y + transform[2]) / w;
        *sy = (transform[3] * x + transform[4] * y + transform[5]) / w;

        return std::isfinite(*sx) && std::isfinite(*sy);
    }

    // Samples the surface at paint-space (x, y) of the view; false with *error empty on a miss.
    bool
    sampleView(const Setup& s,
               Sampler& sampler,
               double x,
               double y,
               float* rgba,
               std::string* error)
    {
        PaintMeshIndex::Hit hit;
        if (!s.raycast(x, y, &hit)) {
            return false;
        }

        return sampler.bilinear(hit.udimTile, hit.st, rgba, error);
    }

    bool
    sampleRay(const Setup& s,
              Sampler& sampler,
              const GfVec3d& origin,
              const GfVec3d& toward,
              float* rgba,
              bool* found,
              std::string* error)
    {
        GfVec3d direction = toward - origin;
        const double length = direction.Normalize();
        if (!(length > 0.)) {
            return true;
        }
        PaintMeshIndex::Hit hit;
        if (!s.index->raycast(GfVec3f(origin), GfVec3f(direction), 0.f, (float)length, &hit) || !hit.hasSt || (hit.udimTile < 1001)) {
            return true;
        }
        if (!sampler.bilinear(hit.udimTile, hit.st, rgba, error)) {
            return false;
        }
        *found = true;

        return true;
    }

    /**
     * The surface's paint at offset from geometry's position along its tangent plane. Off its triangle,
     * the surface is found by short rays: along the plane, for a surface rising in front of it; down
     * onto the point, for one carrying on flat or curving gently; from the point back under the texel,
     * for one folding away.
     **/
    bool
    sampleSurface(const Setup& s,
                  Sampler& sampler,
                  const Triangle& tri,
                  const GfVec3d& position,
                  const GfVec3d& offset,
                  float* rgba,
                  bool* found,
                  std::string* error)
    {
        *found = false;
        const GfVec3d target = position + offset;
        double a, b;
        tri.coordinates(target, &a, &b);
        const double kInside = -1e-6;
        if ((a >= kInside) && (b >= kInside) && (1. - a - b >= kInside)) {
            const GfVec2d st = tri.stAt(a, b);
            const int tile = SceneRaster::udimTileOf((float)st[0], (float)st[1]);
            if (tile < 1001) {
                return true;
            }
            if (!sampler.bilinear(tile, GfVec2f(st), rgba, error)) {
                return false;
            }
            *found = true;

            return true;
        }
        const double reach = offset.GetLength();
        const GfVec3d lift = tri.normal * reach;
        if (!sampleRay(s, sampler, position + tri.normal * (reach * 1e-3), target, rgba, found, error)) {
            return false;
        }
        if (!*found && !sampleRay(s, sampler, target + lift, target - lift, rgba, found, error)) {
            return false;
        }
        if (!*found && !sampleRay(s, sampler, target, position - lift, rgba, found, error)) {
            return false;
        }

        return true;
    }

    // A Gaussian of the paint around a texel over the surface, as RotoPaint blurs by the brush's effect.
    bool
    blurAt(const Setup& s,
           const Stroke& stroke,
           Sampler& sampler,
           const TexelHit& hit,
           const float* centre,
           float* rgba,
           std::string* error)
    {
        Triangle tri;
        const GfVec3d position(hit.position);
        const double worldPerUnit = s.view.worldPerUnit(position);
        if (!tri.init(s.index->targets()[hit.mesh], hit.triangle) || !(worldPerUnit > 0.)) {
            std::copy_n(centre, 4, rgba);

            return true;
        }
        const double sigma = stroke.effectStrength / 2.4 * worldPerUnit;
        if (!(sigma > 0.)) {
            std::copy_n(centre, 4, rgba);

            return true;
        }
        GfVec3d tangent = GfCross(tri.normal, (std::abs(tri.normal[0]) < 0.9) ? GfVec3d(1., 0., 0.) : GfVec3d(0., 1., 0.));
        tangent.Normalize();
        const GfVec3d bitangent = GfCross(tri.normal, tangent);
        const int kSteps = 6;
        const double step = sigma * 0.5;
        double sum[4] = { 0., 0., 0., 0. };
        double total = 0.;
        for (int j = -kSteps; j <= kSteps; ++j) {
            for (int i = -kSteps; i <= kSteps; ++i) {
                const double r2 = (double)(i * i + j * j) * step * step;
                if (r2 > 9. * sigma * sigma) {
                    continue;
                }
                const double weight = std::exp(-r2 / (2. * sigma * sigma));
                float value[4];
                bool found = true;
                if ((i == 0) && (j == 0)) {
                    std::copy_n(centre, 4, value);
                } else if (!sampleSurface(s, sampler, tri, position, (i * step) * tangent + (j * step) * bitangent, value, &found, error)) {
                    return false;
                }
                if (!found) {
                    continue;
                }
                for (int c = 0; c < 4; ++c) {
                    sum[c] += weight * value[c];
                }
                total += weight;
            }
        }
        for (int c = 0; c < 4; ++c) {
            rgba[c] = (float)(sum[c] / total);
        }

        return true;
    }

    // What the brush makes of one texel under mask m, into out; false with *error empty to leave it.
    bool
    brushTexel(const Setup& s,
               const Stroke& stroke,
               Sampler& source,
               const TexelHit& hit,
               const float* below,
               const float* base,
               float m,
               float* out,
               std::string* error)
    {
        float target[4];
        switch (stroke.type) {
        case eRotoStrokeTypeSolid:
            for (int c = 0; c < 3; ++c) {
                target[c] = (float)stroke.color[c];
            }
            target[3] = 1.f;
            break;
        case eRotoStrokeTypeEraser:
            std::copy_n(base, 4, target);
            break;
        case eRotoStrokeTypeDodge:
        case eRotoStrokeTypeBurn: {
            const MergeOps::AlphaSpan alpha = { below + 3, 4, 0 };
            MergeOps::mergeRow((stroke.type == eRotoStrokeTypeDodge) ? MergeOps::eColorDodge : MergeOps::eColorBurn, 4, below, alpha, below, alpha, 1, target);
            break;
        }
        case eRotoStrokeTypeReveal:
            if (stroke.through) {
                float revealed[4];
                bool found;
                if (stroke.throughScreen) {
                    double x, y, sx, sy;
                    found = s.view.project(GfVec3d(hit.position), &x, &y) && transformPoint(stroke.sourceTransform, x, y, &sx, &sy) && stroke.through->samplePaint(sx, sy, revealed);
                } else {
                    const double position[3] = { hit.position[0], hit.position[1], hit.position[2] };
                    found = stroke.through->sampleWorld(position, revealed);
                }
                if (!found) {
                    return false;
                }
                over(revealed, below, target);
            } else {
                over(base, below, target);
            }
            break;
        case eRotoStrokeTypeClone: {
            double x, y, sx, sy;
            float copied[4];
            if (stroke.through) {
                if (!s.view.project(GfVec3d(hit.position), &x, &y) || !transformPoint(stroke.sourceTransform, x, y, &sx, &sy) || !stroke.through->samplePaint(sx, sy, copied)) {
                    return false;
                }
                over(copied, below, target);
                break;
            }
            if (!s.view.project(GfVec3d(hit.position), &x, &y) || !transformPoint(stroke.sourceTransform, x, y, &sx, &sy) || !sampleView(s, source, sx, sy, copied, error)) {
                return false;
            }
            over(copied, below, target);
            break;
        }
        case eRotoStrokeTypeBlur:
        case eRotoStrokeTypeSharpen: {
            float blurred[4];
            if (!blurAt(s, stroke, source, hit, below, blurred, error)) {
                return false;
            }
            for (int c = 0; c < 4; ++c) {
                target[c] = (stroke.type == eRotoStrokeTypeBlur) ? blurred[c] : below[c] + (below[c] - blurred[c]);
            }
            break;
        }
        default:
            return false;
        }
        blendTowards(stroke, below, target, m, out);

        return true;
    }

    // Clone, Blur and Sharpen read the surface around a texel; the other brushes only the texel.
    bool
    needsGeometry(const Stroke& stroke)
    {
        const RotoStrokeType type = stroke.type;
        return (type == eRotoStrokeTypeClone) || ((type == eRotoStrokeTypeReveal) && stroke.through) || (type == eRotoStrokeTypeBlur) || (type == eRotoStrokeTypeSharpen);
    }

    // The brushes the GPU lays: those that read the texel, its base, the paint around it on the
    // surface, the paint or base the view shows elsewhere, the paint as the stroke's earlier dabs
    // left it, or a through image the device can sample.
    bool
    layableOnDevice(const Stroke& stroke)
    {
        ThroughImage image;
        switch (stroke.type) {
        case eRotoStrokeTypeSolid:
        case eRotoStrokeTypeEraser:
        case eRotoStrokeTypeDodge:
        case eRotoStrokeTypeBurn:
        case eRotoStrokeTypeBlur:
        case eRotoStrokeTypeSharpen:
        case eRotoStrokeTypeSmear:
            return true;
        case eRotoStrokeTypeReveal:
        case eRotoStrokeTypeClone:
            // The device keeps the base pages it read for the strokes after, by page alone.
            if (stroke.cloneFromBase && stroke.cloneBase) {
                return false;
            }

            return !stroke.through || stroke.through->deviceImage(&image);
        default:
            return false;
        }
    }

    /**
     * Adds dabs to the masks of the pages under them, each page copied into changed from works when
     * there, and lays the brush again from before on the texels whose mask they changed. Laying a
     * stroke's dabs in any number of runs ends with the same pages as laying them in one.
     **/
    bool
    layMasked(const Setup& s,
              const Stroke& stroke,
              const PageSource& before,
              const Works& works,
              const std::vector<Dab>& dabs,
              Works* changed,
              std::string* error)
    {
        const int plane = s.context->plane;
        std::unique_ptr<ScreenBins> bins;
        if (s.context->footprint == eFootprintView) {
            bins.reset(new ScreenBins);
            bins->build(s, dabArea(dabs));
        }
        const std::vector<std::vector<TexelHit>> hits = footprints(s, dabs, bins.get());
        if (s.cancelled()) {
            return false;
        }
        for (int d = 0; d < (int)dabs.size(); ++d) {
            // A footprint runs along rows, so most hits fall on the page before them.
            Works::iterator it = changed->end();
            for (int h = 0; h < (int)hits[d].size(); ++h) {
                const TexelHit& hit = hits[d][h];
                const PageKey key = TexelPages::pageOf(hit.tile, plane, hit.x, hit.y);
                if ((it == changed->end()) || (it->first != key)) {
                    it = changed->find(key);
                }
                if (it == changed->end()) {
                    const Works::const_iterator old = works.find(key);
                    it = changed->insert(std::make_pair(key, (old != works.end()) ? old->second : PageWork())).first;
                    it->second.key = key;
                }
                it->second.entries.push_back(std::make_pair(d, h));
            }
        }
        std::vector<PageWork*> list;
        for (Works::iterator it = changed->begin(); it != changed->end(); ++it) {
            list.push_back(&it->second);
        }

        const bool geometry = needsGeometry(stroke);
        const PageSource source = (stroke.type == eRotoStrokeTypeClone) && stroke.cloneFromBase ? PageSource(stroke.cloneBase ? stroke.cloneBase : s.context->base) : before;
        const PageSource base(s.context->base);
        const bool needsBase = (stroke.type == eRotoStrokeTypeEraser) || ((stroke.type == eRotoStrokeTypeReveal) && !stroke.through);
        parallelForOnGlobalPool((int)list.size(), s.threads, [&](int p) {
            PageWork& work = *list[p];
            PageData pre;
            if (!before.read(work.key, &pre, &work.error)) {
                return;
            }
            if (work.mask.empty()) {
                work.mask.assign(TexelPages::kPageTexels, 0.f);
                work.first.assign(TexelPages::kPageTexels, -1);
                work.laid.assign(TexelPages::kPageTexels, 0);
                work.data = pre;
            }
            std::vector<std::uint8_t> hit((std::size_t)TexelPages::kPageTexels, 0);
            for (const std::pair<int, int>& entry : work.entries) {
                const TexelHit& texel = hits[entry.first][entry.second];
                const int i = localIndex(texel.x, texel.y);
                const float m = texel.alpha;
                float& mask = work.mask[i];
                if (work.first[i] < 0) {
                    if (geometry) {
                        work.first[i] = (int)work.hits.size();
                        work.hits.push_back(texel);
                    } else {
                        work.first[i] = 0;
                    }
                    mask = m;
                } else {
                    mask = stroke.buildUp ? m + mask * (1.f - m) : std::max(mask, m);
                }
                hit[i] = 1;
            }
            work.entries.clear();
            work.entries.shrink_to_fit();
            if (s.cancelled()) {
                return;
            }
            PageData basePage;
            if (needsBase && !base.read(work.key, &basePage, &work.error)) {
                return;
            }
            static const TexelHit noGeometry;
            Sampler sampler(source, plane, s.size);
            for (int i = 0; i < TexelPages::kPageTexels; ++i) {
                const float m = work.mask[i];
                if (!hit[i] || !(m > 0.f)) {
                    continue;
                }
                const float* below = pre.rgba.data() + (std::size_t)i * 4;
                float* rgba = work.data.rgba.data() + (std::size_t)i * 4;
                float out[4];
                if (!brushTexel(s, stroke, sampler, geometry ? work.hits[work.first[i]] : noGeometry, below, basePage.rgba.data() + (std::size_t)i * 4, m, out, &work.error)) {
                    if (!work.error.empty()) {
                        return;
                    }
                    std::copy_n(below, 4, rgba);
                    work.data.touched[i] = pre.touched[i];
                    work.laid[i] = 0;
                    continue;
                }
                std::copy_n(out, 4, rgba);
                const float touched = pre.touched[i];
                work.data.touched[i] = (stroke.type == eRotoStrokeTypeEraser) ? touched * (1.f - m) : m + touched * (1.f - m);
                work.laid[i] = 1;
            }
        });
        for (PageWork* work : list) {
            if (!work->error.empty()) {
                *error = work->error;

                return false;
            }
        }

        return !s.cancelled();
    }

    /**
     * Smear's dabs one after the other, each reading what the ones before it laid: the pages they
     * change are copied into changed from works when there, else read from before.
     **/
    bool
    laySmear(const Setup& s,
             const Stroke& stroke,
             const PageSource& before,
             const Works& works,
             const std::vector<SmearDab>& smears,
             Works* changed,
             std::string* error)
    {
        const int plane = s.context->plane;
        const std::vector<Dab> dabs = RotoStrokeDabs::smearDabs(smears, stroke.brush, stroke.opacity);
        std::unique_ptr<ScreenBins> bins;
        if ((s.context->footprint == eFootprintView) && !dabs.empty()) {
            bins.reset(new ScreenBins);
            bins->build(s, dabArea(dabs));
        }

        for (std::size_t d = 0; d < dabs.size(); ++d) {
            if (s.cancelled()) {
                return false;
            }
            const std::vector<std::vector<TexelHit>> found = footprints(s, std::vector<Dab>(1, dabs[d]), bins.get());
            const std::vector<TexelHit>& hits = found[0];
            if (hits.empty()) {
                continue;
            }
            const double shiftX = smears[d].from.x - smears[d].to.x;
            const double shiftY = smears[d].from.y - smears[d].to.y;
            const int kChunk = 256;
            const int chunks = ((int)hits.size() + kChunk - 1) / kChunk;
            std::vector<float> values(hits.size() * 5, 0.f);
            std::vector<std::uint8_t> laid(hits.size(), 0);
            std::vector<std::string> errors(chunks);
            parallelForOnGlobalPool(chunks, s.threads, [&](int c) {
                Sampler sampler(before, plane, s.size, changed, &works);
                for (int h = c * kChunk; h < std::min((int)hits.size(), (c + 1) * kChunk); ++h) {
                    const TexelHit& hit = hits[h];
                    float below[4];
                    float touched;
                    if (!sampler.texel(hit.tile, hit.x, hit.y, below, &touched, &errors[c])) {
                        return;
                    }
                    double x, y;
                    float copied[4];
                    if (!s.view.project(GfVec3d(hit.position), &x, &y) || !sampleView(s, sampler, x + shiftX, y + shiftY, copied, &errors[c])) {
                        if (!errors[c].empty()) {
                            return;
                        }
                        continue;
                    }
                    blendTowards(stroke, below, copied, hit.alpha, &values[(std::size_t)h * 5]);
                    values[(std::size_t)h * 5 + 4] = hit.alpha + touched * (1.f - hit.alpha);
                    laid[h] = 1;
                }
            });
            for (const std::string& message : errors) {
                if (!message.empty()) {
                    *error = message;

                    return false;
                }
            }
            for (std::size_t h = 0; h < hits.size(); ++h) {
                if (!laid[h]) {
                    continue;
                }
                const TexelHit& hit = hits[h];
                const PageKey key = TexelPages::pageOf(hit.tile, plane, hit.x, hit.y);
                Works::iterator it = changed->find(key);
                if (it == changed->end()) {
                    const Works::const_iterator old = works.find(key);
                    if (old != works.end()) {
                        it = changed->insert(*old).first;
                    } else {
                        PageWork work;
                        work.key = key;
                        if (!before.read(key, &work.data, error)) {
                            return false;
                        }
                        work.laid.assign(TexelPages::kPageTexels, 0);
                        it = changed->insert(std::make_pair(key, std::move(work))).first;
                    }
                }
                const int i = localIndex(hit.x, hit.y);
                std::copy_n(&values[h * 5], 4, it->second.data.rgba.data() + (std::size_t)i * 4);
                it->second.data.touched[i] = values[h * 5 + 4];
                it->second.laid[i] = 1;
            }
        }

        return !s.cancelled();
    }

    enum GutterState : std::uint8_t {
        eGutterFree,
        eGutterCovered,
        eGutterLaid
    };

    // What growing the seam gutter puts on a page: (texel, rgba and touched) of each texel it fills.
    typedef std::vector<std::pair<int, std::array<float, 5>>> Grown;

    // The pages whose gutter the paint on keys feeds: theirs and their neighbours'.
    std::vector<PageKey>
    gutterTargets(const TexelPages& pages,
                  const std::set<PageKey>& keys)
    {
        const int pagesPerSide = pages.pagesPerSide();
        std::set<PageKey> targets;
        for (const PageKey& page : keys) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    PageKey key = page;
                    key.px += dx;
                    key.py += dy;
                    if ((key.px >= 0) && (key.py >= 0) && (key.px < pagesPerSide) && (key.py < pagesPerSide)) {
                        targets.insert(key);
                    }
                }
            }
        }

        return std::vector<PageKey>(targets.begin(), targets.end());
    }

    /**
     * Grows the paint laidOn gives kSeamGutter texels into the texels no target covers, each taking
     * the mean of its laid neighbours, so that filtering across an island's edge reads the paint.
     * What each of targets takes depends only on the paint of it and its neighbours.
     **/
    std::vector<Grown>
    gutterOf(const Setup& s,
             const std::function<const PageWork*(const PageKey&)>& laidOn,
             const std::vector<PageKey>& targets)
    {
        const Coverage* coverage = s.context->coverage;
        TexelPages* pages = s.context->pages;
        const int g = TexelPages::kSeamGutter;
        // Per target page: (texel, rgba and touched) of each texel the gutter fills.
        std::vector<std::vector<std::pair<int, std::array<float, 5>>>> grown(targets.size());
        parallelForOnGlobalPool((int)targets.size(), s.threads, [&](int t) {
            const PageKey& key = targets[t];
            const RectI page = pages->texelsOf(key);
            const RectI window = RectI(page.x1 - g, page.y1 - g, page.x2 + g, page.y2 + g).intersect(RectI(0, 0, s.size, s.size));
            const int w = window.width();
            const int h = window.height();
            std::vector<int> owner((std::size_t)w * h, -1);
            coverage->owners(key.tile, window, owner.data());
            std::vector<std::uint8_t> state((std::size_t)w * h, eGutterFree);
            std::vector<std::array<float, 5>> value((std::size_t)w * h);
            bool anyLaid = false;
            PageKey workKey;
            const PageWork* work = nullptr;
            bool haveWork = false;
            for (int y = window.y1; y < window.y2; ++y) {
                for (int x = window.x1; x < window.x2; ++x) {
                    const std::size_t i = (std::size_t)(x - window.x1) + (std::size_t)(y - window.y1) * w;
                    const PageKey at = TexelPages::pageOf(key.tile, key.plane, x, y);
                    if (!haveWork || (at != workKey)) {
                        workKey = at;
                        work = laidOn(at);
                        haveWork = true;
                    }
                    const int local = localIndex(x, y);
                    if (work && !work->laid.empty() && work->laid[local]) {
                        state[i] = eGutterLaid;
                        std::copy_n(work->data.rgba.data() + (std::size_t)local * 4, 4, value[i].data());
                        value[i][4] = work->data.touched[local];
                        anyLaid = true;
                    } else if (owner[i] >= 0) {
                        state[i] = eGutterCovered;
                    }
                }
            }
            if (!anyLaid) {
                return;
            }
            for (int pass = 0; pass < g; ++pass) {
                const int margin = g - 1 - pass;
                const RectI region = RectI(page.x1 - margin, page.y1 - margin, page.x2 + margin, page.y2 + margin).intersect(window);
                std::vector<std::pair<std::size_t, std::array<float, 5>>> filled;
                for (int y = region.y1; y < region.y2; ++y) {
                    for (int x = region.x1; x < region.x2; ++x) {
                        const std::size_t i = (std::size_t)(x - window.x1) + (std::size_t)(y - window.y1) * w;
                        if (state[i] != eGutterFree) {
                            continue;
                        }
                        std::array<float, 5> sum = { 0.f, 0.f, 0.f, 0.f, 0.f };
                        int n = 0;
                        for (int dy = -1; dy <= 1; ++dy) {
                            for (int dx = -1; dx <= 1; ++dx) {
                                const int nx = x + dx;
                                const int ny = y + dy;
                                if ((nx < window.x1) || (ny < window.y1) || (nx >= window.x2) || (ny >= window.y2)) {
                                    continue;
                                }
                                const std::size_t j = (std::size_t)(nx - window.x1) + (std::size_t)(ny - window.y1) * w;
                                if (state[j] == eGutterLaid) {
                                    for (int c = 0; c < 5; ++c) {
                                        sum[c] += value[j][c];
                                    }
                                    ++n;
                                }
                            }
                        }
                        if (n > 0) {
                            for (int c = 0; c < 5; ++c) {
                                sum[c] /= (float)n;
                            }
                            filled.push_back(std::make_pair(i, sum));
                        }
                    }
                }
                for (const std::pair<std::size_t, std::array<float, 5>>& f : filled) {
                    state[f.first] = eGutterLaid;
                    value[f.first] = f.second;
                    const int x = window.x1 + (int)(f.first % w);
                    const int y = window.y1 + (int)(f.first / w);
                    if ((x >= page.x1) && (x < page.x2) && (y >= page.y1) && (y < page.y2)) {
                        grown[t].push_back(std::make_pair(localIndex(x, y), f.second));
                    }
                }
            }
        });
        return grown;
    }
} // namespace

struct Coverage::Implementation {
    const PaintMeshIndex* index = nullptr;
    int size = 0;
    // The triangles over each page, (tile, (py, px)), by mesh then triangle.
    std::map<std::pair<int, std::pair<int, int>>, std::vector<TriangleRef>> bins;
    std::vector<int> tiles;
};

Coverage::Coverage(const PaintMeshIndex& index,
                   int tileSize)
    : _imp(new Implementation)
{
    _imp->index = &index;
    _imp->size = std::max(0, tileSize);
    std::set<int> tiles;
    const std::vector<SceneRaster::TriangulatedMesh>& targets = index.targets();
    for (int m = 0; m < (int)targets.size(); ++m) {
        for (int t = 0; t < (int)targets[m].triangles.size(); ++t) {
            if (((std::size_t)t >= targets[m].hasSt.size()) || !targets[m].hasSt[t] || ((std::size_t)(3 * t + 2) >= targets[m].st.size())) {
                continue;
            }
            UvBox box;
            for (int k = 0; k < 3; ++k) {
                box.add(targets[m].st[3 * t + k][0], targets[m].st[3 * t + k][1]);
            }
            TriangleRef ref;
            ref.mesh = m;
            ref.triangle = t;
            forEachTile(box, _imp->size, [&](int tile, int x1, int y1, int x2, int y2) {
                tiles.insert(tile);
                for (int py = y1 / kPage; py <= (y2 - 1) / kPage; ++py) {
                    for (int px = x1 / kPage; px <= (x2 - 1) / kPage; ++px) {
                        _imp->bins[std::make_pair(tile, std::make_pair(py, px))].push_back(ref);
                    }
                }
            });
        }
    }
    _imp->tiles.assign(tiles.begin(), tiles.end());
}

Coverage::~Coverage()
{
}

int
Coverage::tileSize() const
{
    return _imp->size;
}

void
Coverage::owners(int tile,
                 const RectI& rect,
                 int* owner) const
{
    const int width = rect.width();
    std::fill_n(owner, (std::size_t)width * (std::size_t)rect.height(), -1);
    const RectI clipped = rect.intersect(RectI(0, 0, _imp->size, _imp->size));
    if (clipped.isNull()) {
        return;
    }
    const std::vector<SceneRaster::TriangulatedMesh>& targets = _imp->index->targets();
    for (int py = clipped.y1 / kPage; py <= (clipped.y2 - 1) / kPage; ++py) {
        for (int px = clipped.x1 / kPage; px <= (clipped.x2 - 1) / kPage; ++px) {
            const std::map<std::pair<int, std::pair<int, int>>, std::vector<TriangleRef>>::const_iterator bin = _imp->bins.find(std::make_pair(tile, std::make_pair(py, px)));
            if (bin == _imp->bins.end()) {
                continue;
            }
            const RectI area = clipped.intersect(RectI(px * kPage, py * kPage, (px + 1) * kPage, (py + 1) * kPage));
            for (const TriangleRef& ref : bin->second) {
                SceneRaster::rasterizeTexels(&targets[ref.mesh].st[3 * ref.triangle], tile, _imp->size, area.x1, area.y1, area.x2, area.y2,
                                             [&](int x, int y, const float*) {
                                                 owner[(std::size_t)(x - rect.x1) + (std::size_t)(y - rect.y1) * width] = ref.mesh;
                                             });
            }
        }
    }
}

std::vector<int>
Coverage::tiles() const
{
    return _imp->tiles;
}

std::size_t
Coverage::byteSize() const
{
    // A map node holds its key, value and about three pointers and a colour of overhead.
    const std::size_t nodeBytes = sizeof(std::pair<const std::pair<int, std::pair<int, int>>, std::vector<TriangleRef>>) + 4 * sizeof(void*);
    std::size_t bytes = sizeof(Implementation) + _imp->tiles.capacity() * sizeof(int);

    for (const std::pair<const std::pair<int, std::pair<int, int>>, std::vector<TriangleRef>>& bin : _imp->bins) {
        bytes += nodeBytes + bin.second.capacity() * sizeof(TriangleRef);
    }

    return bytes;
}

TexelPages::BaseFill
meshColourBase(const std::shared_ptr<const Coverage>& coverage,
               const std::vector<GfVec3f>& colours)
{
    return [coverage, colours](int tile, int, const RectI& texels, float* rgba, std::string*) {
        const std::size_t count = (std::size_t)texels.width() * (std::size_t)texels.height();
        std::vector<int> owner(count, -1);
        coverage->owners(tile, texels, owner.data());
        for (std::size_t i = 0; i < count; ++i) {
            const int m = owner[i];
            float* texel = rgba + i * 4;
            if ((m >= 0) && ((std::size_t)m < colours.size())) {
                texel[0] = colours[m][0];
                texel[1] = colours[m][1];
                texel[2] = colours[m][2];
                texel[3] = 1.f;
            } else {
                std::fill_n(texel, 4, 0.f);
            }
        }

        return true;
    };
}

namespace {
    bool
    sameDab(const Dab& a,
            const Dab& b)
    {
        return (a.center.x == b.center.x) && (a.center.y == b.center.y) && (a.internalRadius == b.internalRadius) && (a.externalRadius == b.externalRadius) && (a.pressure == b.pressure) && (a.opacityStops == b.opacityStops) && (a.buildUp == b.buildUp) && (a.opacity == b.opacity);
    }

    bool
    sameSmear(const SmearDab& a,
              const SmearDab& b)
    {
        return (a.from.x == b.from.x) && (a.from.y == b.from.y) && (a.to.x == b.to.x) && (a.to.y == b.to.y);
    }

    bool
    sameBrush(const RotoStrokeDabs::BrushParams& p,
              const RotoStrokeDabs::BrushParams& q)
    {
        return (p.brushSizePixel == q.brushSizePixel) && (p.brushSpacing == q.brushSpacing) && (p.brushHardness == q.brushHardness) && (p.writeOnStart == q.writeOnStart) && (p.writeOnEnd == q.writeOnEnd) && (p.pressureAffectsOpacity == q.pressureAffectsOpacity) && (p.pressureAffectsSize == q.pressureAffectsSize) && (p.pressureAffectsHardness == q.pressureAffectsHardness);
    }

    bool
    samePoint(const std::pair<Point, double>& a,
              const std::pair<Point, double>& b)
    {
        return (a.first.x == b.first.x) && (a.first.y == b.first.y) && (a.second == b.second);
    }

    // Whether a and b paint alike but for their points.
    bool
    sameSettings(const Stroke& a,
                 const Stroke& b)
    {
        return (a.type == b.type) && sameBrush(a.brush, b.brush) && (a.buildUp == b.buildUp) && (a.opacity == b.opacity) && std::equal(a.color, a.color + 3, b.color) && std::equal(a.channels, a.channels + 4, b.channels) && (a.effectStrength == b.effectStrength) && std::equal(a.sourceTransform, a.sourceTransform + 9, b.sourceTransform) && (a.cloneFromBase == b.cloneFromBase) && (a.cloneBase == b.cloneBase) && (a.through == b.through) && (a.throughScreen == b.throughScreen);
    }

    bool
    sameContext(const Context& a,
                const Context& b)
    {
        const SceneRaster::ExplicitCamera& p = a.camera;
        const SceneRaster::ExplicitCamera& q = b.camera;

        return (a.index == b.index) && (a.coverage == b.coverage) && (a.footprint == b.footprint) && (a.pages == b.pages) && (a.plane == b.plane) && (a.base == b.base) && (a.depthBias == b.depthBias) && std::equal(p.cameraToWorld, p.cameraToWorld + 16, q.cameraToWorld) && (p.viewHeight == q.viewHeight) && (p.aspect == q.aspect) && (p.orthographic == q.orthographic) && (p.nearClip == q.nearClip) && (p.farClip == q.farClip);
    }

    bool
    fail(std::string* error,
         const char* message)
    {
        *error = message;

        return false;
    }

    // A page an update may change, as the stroke now leaves it; one laid nowhere is put back.
    struct Out {
        PageKey key;
        bool laid = false;
        // Null when the page is what the brush laid on it, which is written from the stroke's works.
        std::unique_ptr<PageData> data;
    };

    // The latest PageSync of each pages, which lands those before it.
    std::mutex gSyncsMutex;
    std::map<const TexelPages*, std::weak_ptr<PageSync>> gLatestSyncs;
    // PageSyncs holding a download, which the runtime's teardown waits for.
    std::atomic<int> gSyncDownloads { 0 };
    // Set while the runtime's teardown waits: a sync's wait stops and the sync fails.
    std::atomic<bool> gSyncsStopping { false };
    thread_local PageSyncBuffers* gLentSyncBuffers = nullptr;

#ifdef NATRON_HAVE_GPU
    typedef gpu::GpuTexelPaint DevicePaint;

    const std::uint32_t kDepthMapSize = 2048;
    // Dabs laid per device call: a cancel is seen between calls, never inside one, so the device
    // always holds every dab it was given.
    const std::size_t kDeviceBatch = 256;
    // What layDevice() fails with for a through sampler the device cannot follow.
    const VkResult kDeviceBrushResult = VK_ERROR_FEATURE_NOT_PRESENT;

    // Past this many pages a shared painter's surface map is drawn again for the next stroke rather than kept.
    const std::size_t kKeptSurfacePages = 2048;

    std::atomic<bool> gHoldPenUpReadback { false };

    /**
     * The copy of a PageSync's pages off the device, which its painter starts before anything else
     * changes those pages there. started is set once the rest is final, and nothing writes it after.
     **/
    struct SyncStart {
        std::vector<DevicePaint::PageKey> keys;
        std::atomic<bool> started { false };
        bool failed = false;
        std::shared_ptr<DevicePaint::Download> download;
        // Read at once instead, when the device had no room for a download.
        bool readBack = false;
        std::vector<float> data;
        std::vector<std::uint8_t> laid;

        ~SyncStart()
        {
            if (download) {
                download.reset();
                --gSyncDownloads;
            }
        }
    };

    /**
     * A painter on the application's device, a stroke's own or shared by a DeviceCache's. A stroke
     * stays alive between updates, so the runtime's loss and teardown let go of its painter rather
     * than wait for the stroke to settle.
     **/
    struct DevicePainter {
        std::timed_mutex mutex;
        // Set while the runtime's teardown waits for mutex: the holder's device work stops at its next
        // check and the stroke goes on the CPU.
        std::atomic<bool> yielding { false };
        const gpu::GpuRuntime* runtime = nullptr;
        std::shared_ptr<void> hold;
        std::unique_ptr<DevicePaint> paint;
        // The index and build the meshes came from; null when the device holds none.
        const PaintMeshIndex* meshIndex = nullptr;
        std::uint64_t meshBuild = 0;
        // The stroke whose pages the device holds, 0 for none.
        std::uint64_t pagesOwner = 0;
        // Pages a settled stroke left on the device that newerPages has not taken yet. A stroke on
        // newerPages takes them over with the device and journals each before it lays on it; any other
        // reads them back into newerPages first.
        std::set<TexelPages::PageKey> newer;
        // Those of newer a PageSync takes to newerPages, which need no reading back.
        std::set<TexelPages::PageKey> newerSynced;
        TexelPages* newerPages = nullptr;
        // Context::releasingDevice of the last stroke that handed its paint on.
        std::function<void()> releasing;
        // Strokes waiting for mutex, which a resident upload lets go of the device to between slices.
        std::atomic<int> strokesWaiting { 0 };
        // Called once release() drops resident tiles, as the device is lost or torn down.
        std::function<void()> residentsDropped;
        // The syncs whose copy has yet to start, oldest first.
        std::vector<std::weak_ptr<SyncStart>> unstarted;

        ~DevicePainter()
        {
            release();
        }

        /*
         * Under mutex, before anything that may change the pages on the device: a pen-up's copy is
         * recorded off the paint that hands the stroke over, but must read the pages as it left them.
         */
        void startSyncs()
        {
            std::vector<std::weak_ptr<SyncStart>> owed;
            owed.swap(unstarted);
            for (const std::weak_ptr<SyncStart>& weak : owed) {
                const std::shared_ptr<SyncStart> start = weak.lock();
                if (!start) {
                    continue;
                }
                if (!paint || !runtime || runtime->isLost()) {
                    start->failed = true;
                } else if (paint->startDownload(start->keys, start->download).ok()) {
                    if (start->download) {
                        ++gSyncDownloads;
                    }
                } else {
                    start->download.reset();
                    start->readBack = paint->readPages(start->keys, start->data, start->laid).ok();
                    start->failed = !start->readBack;
                }
                start->started.store(true);
            }
        }

        // Under mutex.
        void release()
        {
            startSyncs();
            if (paint && releasing) {
                releasing();
            }
            releasing = nullptr;
            if (paint && (paint->residentBytes() > 0) && residentsDropped) {
                residentsDropped();
            }
            paint.reset();
            hold.reset();
            runtime = nullptr;
            meshIndex = nullptr;
            meshBuild = 0;
            pagesOwner = 0;
            newer.clear();
            newerSynced.clear();
            newerPages = nullptr;
        }

        // Under mutex. Reads newer back into newerPages, unless the paint is gone or a teardown stops it,
        // and leaves the paint without a stop.
        void syncNewer()
        {
            std::vector<TexelPages::PageKey> keys;
            for (const TexelPages::PageKey& key : newer) {
                if (!newerSynced.count(key)) {
                    keys.push_back(key);
                }
            }
            if (paint && newerPages && !keys.empty()) {
                // Landed first, so that what was read back last is what the pages keep.
                std::string landError;
                (void)landSyncs(newerPages, [this]() { return yielding.load(); }, &landError);
                paint->setStop([this]() { return yielding.load(); });
                std::vector<gpu::GpuTexelPaint::PageKey> deviceKeys;
                for (const TexelPages::PageKey& key : keys) {
                    deviceKeys.push_back(TexelSplatDevice::pageKey(key));
                }
                std::vector<float> data;
                std::vector<std::uint8_t> laid;
                if (paint->readPages(deviceKeys, data, laid).ok()) {
                    for (std::size_t i = 0; i < keys.size(); ++i) {
                        if (!laid[i]) {
                            continue;
                        }
                        TexelPages::PageData page;
                        TexelSplatDevice::fromFloats(data.data() + i * (std::size_t)gpu::GpuTexelPaint::kPageFloats, &page);
                        std::string error;
                        (void)newerPages->write(keys[i], page, &error);
                    }
                }
                paint->setStop(nullptr);
            }
            newer.clear();
            newerSynced.clear();
            newerPages = nullptr;
        }
    };

    std::mutex gPaintersMutex;
    std::vector<std::weak_ptr<DevicePainter>> gPainters;

    std::vector<std::shared_ptr<DevicePainter>>
    livePainters()
    {
        std::lock_guard<std::mutex> lock(gPaintersMutex);
        std::vector<std::shared_ptr<DevicePainter>> live;
        std::vector<std::weak_ptr<DevicePainter>> kept;

        for (const std::weak_ptr<DevicePainter>& weak : gPainters) {
            if (std::shared_ptr<DevicePainter> painter = weak.lock()) {
                live.push_back(painter);
                kept.push_back(weak);
            }
        }
        gPainters.swap(kept);

        return live;
    }

    void
    addPainter(const std::shared_ptr<DevicePainter>& painter)
    {
        static std::once_flag hooks;

        std::call_once(hooks, [] {
            // It must not wait: a painter busy laying lets go when its next device call fails.
            GpuContext::addLossReleaser([] {
                for (const std::shared_ptr<DevicePainter>& live : livePainters()) {
                    std::unique_lock<std::timed_mutex> lock(live->mutex, std::try_to_lock);
                    if (lock.owns_lock() && live->runtime && live->runtime->isLost()) {
                        live->release();
                    }
                }
            });
            GpuContext::addTeardownWaiter([](const gpu::GpuRuntime& runtime) {
                const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                bool released = true;
                const std::vector<std::shared_ptr<DevicePainter>> live = livePainters();
                for (const std::shared_ptr<DevicePainter>& painter : live) {
                    painter->yielding = true;
                }
                for (const std::shared_ptr<DevicePainter>& painter : live) {
                    std::unique_lock<std::timed_mutex> lock(painter->mutex, std::defer_lock);
                    if (!lock.try_lock_until(deadline)) {
                        released = false;
                        continue;
                    }
                    if (painter->runtime == &runtime) {
                        painter->release();
                    }
                }
                for (const std::shared_ptr<DevicePainter>& painter : live) {
                    painter->yielding = false;
                }
                gSyncsStopping = true;
                while ((gSyncDownloads.load() > 0) && (std::chrono::steady_clock::now() < deadline)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                released = released && (gSyncDownloads.load() == 0);
                gSyncsStopping = false;

                return released;
            });
        });
        std::lock_guard<std::mutex> lock(gPaintersMutex);
        gPainters.push_back(painter);
    }

    // Adds what the painter's counters gained over its scope to a stroke's stats.
    class DeviceTally {
    public:
        DeviceTally(const DevicePaint& paint,
                    DeviceStats* stats,
                    bool held)
            : _paint(paint)
            , _start(paint.counters())
            , _stats(stats)
            , _held(held)
        {
        }

        ~DeviceTally()
        {
            const DevicePaint::Counters& now = _paint.counters();
            _stats->submits += now.submits - _start.submits;
            _stats->submitWaitNs += now.submitWaitNs - _start.submitWaitNs;
            _stats->meshUploads += now.meshUploads - _start.meshUploads;
            _stats->depthMaps += now.depthMaps - _start.depthMaps;
            _stats->surfaceChunks += now.surfaceChunks - _start.surfaceChunks;
            _stats->pagesRead += now.pagesRead - _start.pagesRead;
            _stats->pagesUploaded += now.pagesUploaded - _start.pagesUploaded;
            _stats->pagesReadBack += now.pagesReadBack - _start.pagesReadBack;
            _stats->composeAroundPagesRead += now.belowPagesRead - _start.belowPagesRead;
            _stats->pagesFromResident += now.pagesFromResident - _start.pagesFromResident;
            _stats->readBacks += now.readBacks - _start.readBacks;
            if (_held) {
                _stats->heldReadBacks += now.readBacks - _start.readBacks;
            }
            _stats->pagesJournalled += now.pagesJournalled - _start.pagesJournalled;
            _stats->probedLays += now.probedLays - _start.probedLays;
            _stats->probedLayMisses += now.probedLayMisses - _start.probedLayMisses;
        }

    private:
        const DevicePaint& _paint;
        const DevicePaint::Counters _start;
        DeviceStats* _stats;
        bool _held;
    };

    // Under painter.mutex. Puts index's meshes on the device unless it holds them already.
    gpu::GpuStatus
    uploadMeshes(DevicePainter& painter,
                 const PaintMeshIndex* index)
    {
        if ((painter.meshIndex == index) && (painter.meshBuild == index->buildId())) {
            return {};
        }
        std::vector<TexelSplatDevice::Mesh> targets;
        std::vector<TexelSplatDevice::Mesh> occluders;
        for (const SceneRaster::TriangulatedMesh& mesh : index->targets()) {
            targets.emplace_back(mesh);
        }
        for (const SceneRaster::TriangulatedMesh& mesh : index->occluders()) {
            occluders.emplace_back(mesh);
        }
        std::vector<DevicePaint::Mesh> targetViews;
        std::vector<DevicePaint::Mesh> occluderViews;
        for (const TexelSplatDevice::Mesh& mesh : targets) {
            targetViews.push_back(mesh.view());
        }
        for (const TexelSplatDevice::Mesh& mesh : occluders) {
            occluderViews.push_back(mesh.view());
        }
        painter.meshIndex = nullptr;
        const gpu::GpuStatus status = painter.paint->setMeshes(targetViews, occluderViews);
        if (status.ok()) {
            painter.meshIndex = index;
            painter.meshBuild = index->buildId();
        }

        return status;
    }

    enum DeviceOutcomeEnum {
        eDeviceLaid,
        // Cancelled, or a page could not be read or written: as on the CPU.
        eDeviceStopped,
        eDeviceFailed
    };

    /**
     * Clone's painted source pages, read on a thread of its own ahead of the paint()s that copy from
     * them. The paint never waits for it: a page not read yet is read by the paint as before, and one
     * written since it was read is dropped. Its pages are found by raycasts into a mesh index that
     * only lives through the paint() that hands it over, so finding them stops with that paint();
     * reading them carries on between paint()s. Asked to fill, it reads the base pages ahead of the
     * Eraser and Reveal dabs that read them, so their file decodes leave the paint().
     **/
    class SourcePrefetch {
    public:
        struct Request {
            TexelPages* pages = nullptr;
            int plane = 0;
            int size = 0;
            PaintView view;
            std::array<double, 9> transform {};
            // Paint-space discs (x, y, radius) whose source is read, the first first.
            std::vector<std::array<double, 3>> discs;
            // The pages are only read, into pages themselves, which keep them: a base page costs
            // a file decode the first time it is read and next to nothing after.
            bool fill = false;
            // Tiles whose base pages the device expands from its resident uploads, never reading them.
            std::set<int> skipTiles;
        };

        SourcePrefetch() = default;
        SourcePrefetch(const SourcePrefetch&) = delete;
        SourcePrefetch& operator=(const SourcePrefetch&) = delete;

        ~SourcePrefetch()
        {
            stop();
        }

        void open(const PaintMeshIndex* index)
        {
            std::lock_guard<std::mutex> lock(_indexMutex);
            _index = index;
        }

        // Waits for at most one row of raycasts.
        void close()
        {
            std::lock_guard<std::mutex> lock(_indexMutex);
            _index = nullptr;
        }

        // Replaces whatever the worker was asked before.
        void post(Request request)
        {
            {
                std::lock_guard<std::mutex> lock(_mutex);
                if (_stopping) {
                    return;
                }
                _request = std::move(request);
                _requested = true;
                ++_generation;
                if (!_worker.joinable()) {
                    _worker = std::thread([this]() { run(); });
                }
            }
            _changed.notify_all();
        }

        void abandon()
        {
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _requested = false;
                ++_generation;
            }
            _changed.notify_all();
        }

        void stop()
        {
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _stopping = true;
                _requested = false;
                ++_generation;
            }
            _changed.notify_all();
            if (_worker.joinable()) {
                _worker.join();
            }
        }

        bool awaitIdle(int timeoutMs)
        {
            std::unique_lock<std::mutex> lock(_mutex);

            return _changed.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this]() { return !_requested && !_busy; });
        }

        // The pages the device holds now, which it never asks for again until they are dropped.
        void onDevice(std::span<const DevicePaint::PageKey> keys)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            for (const DevicePaint::PageKey& key : keys) {
                _onDevice.insert(TexelSplatDevice::pageKey(key));
            }
        }

        void dropDevice()
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _onDevice.clear();
        }

        std::uint64_t prefetched() const
        {
            return _prefetched.load();
        }

        /**
         * Copies the pages it holds of keys, as pages hold them now and where usable(), into data at
         * their place in keys, setting taken for each. Every page of keys it held leaves it.
         **/
        std::size_t take(TexelPages* pages,
                         std::span<const DevicePaint::PageKey> keys,
                         const std::function<bool(const PageKey&)>& usable,
                         float* data,
                         std::vector<std::uint8_t>* taken,
                         int threads)
        {
            taken->assign(keys.size(), 0);
            std::vector<std::size_t> at;
            std::vector<PageKey> found;
            std::vector<Entry> entries;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                for (std::size_t i = 0; i < keys.size(); ++i) {
                    const PageKey key = TexelSplatDevice::pageKey(keys[i]);
                    const std::map<PageKey, Entry>::iterator it = _cache.find(key);
                    if (it == _cache.end()) {
                        continue;
                    }
                    Entry entry = std::move(it->second);
                    _cache.erase(it);
                    _bytes -= kEntryBytes;
                    if ((entry.pages != pages) || !usable(key)) {
                        continue;
                    }
                    at.push_back(i);
                    found.push_back(key);
                    entries.push_back(std::move(entry));
                }
            }
            if (entries.empty()) {
                return 0;
            }
            std::vector<TexelPages::Snapshot> current;
            std::string error;
            if (!pages->snapshot(found, &current, &error) || (current.size() != found.size())) {
                return 0;
            }
            std::size_t hits = 0;
            for (std::size_t j = 0; j < entries.size(); ++j) {
                if (current[j].page && (current[j].page == entries[j].page)) {
                    (*taken)[at[j]] = 1;
                    ++hits;
                }
            }
            parallelForOnGlobalPool((int)entries.size(), threads, [&](int j) {
                if ((*taken)[at[j]]) {
                    std::copy(entries[j].data.begin(), entries[j].data.end(), data + at[j] * (std::size_t)DevicePaint::kPageFloats);
                }
            });

            return hits;
        }

    private:
        struct Entry {
            TexelPages* pages = nullptr;
            // The page as it was read: a page written since is another one.
            TexelPages::PagePtr page;
            std::vector<float> data;
            std::uint64_t stamp = 0;
        };

        static constexpr std::size_t kEntryBytes = (std::size_t)DevicePaint::kPageFloats * sizeof(float);
        // A stroke's fresh source seldom reaches more pages than this between two paint()s.
        static constexpr std::size_t kMaxEntries = 512;
        // Raycasts per side of the grid laid over each disc.
        static constexpr int kCells = 12;

        bool stale(std::uint64_t ticket) const
        {
            return _generation.load() != ticket;
        }

        void run()
        {
            std::unique_lock<std::mutex> lock(_mutex);
            for (;;) {
                _changed.wait(lock, [this]() { return _stopping || _requested; });
                if (_stopping) {
                    return;
                }
                const Request request = std::move(_request);
                _requested = false;
                const std::uint64_t ticket = _generation.load();
                _busy = true;
                lock.unlock();
                read(request, find(request, ticket), ticket);
                lock.lock();
                _busy = false;
                _changed.notify_all();
            }
        }

        // The pages, nearest disc first, whose texels Sampler::bilinear() reads for the discs' source.
        std::vector<PageKey> find(const Request& request,
                                  std::uint64_t ticket)
        {
            std::vector<PageKey> keys;
            std::set<PageKey> seen;
            const auto add = [&](int tile, double x1, double y1, double x2, double y2) {
                const auto clampTexel = [&request](double t) {
                    return (int)std::max(0., std::min((double)(request.size - 1), t));
                };
                const int px1 = clampTexel(std::floor(x1)) / kPage;
                const int py1 = clampTexel(std::floor(y1)) / kPage;
                const int px2 = clampTexel(std::floor(x2) + 1.) / kPage;
                const int py2 = clampTexel(std::floor(y2) + 1.) / kPage;
                for (int py = py1; py <= py2; ++py) {
                    for (int px = px1; px <= px2; ++px) {
                        PageKey key;
                        key.tile = tile;
                        key.plane = request.plane;
                        key.px = px;
                        key.py = py;
                        if (seen.insert(key).second) {
                            keys.push_back(key);
                        }
                    }
                }
            };
            const int n = kCells + 1;
            std::vector<int> tiles(n * n);
            std::vector<std::array<double, 2>> texels(n * n);
            for (const std::array<double, 3>& disc : request.discs) {
                std::fill(tiles.begin(), tiles.end(), 0);
                for (int j = 0; j < n; ++j) {
                    if (stale(ticket)) {
                        return keys;
                    }
                    std::lock_guard<std::mutex> lock(_indexMutex);
                    if (!_index) {
                        return keys;
                    }
                    for (int i = 0; i < n; ++i) {
                        const double x = disc[0] + disc[2] * (2. * i / kCells - 1.);
                        const double y = disc[1] + disc[2] * (2. * j / kCells - 1.);
                        double sx = 0.;
                        double sy = 0.;
                        PaintMeshIndex::Hit hit;
                        if (!transformPoint(request.transform.data(), x, y, &sx, &sy)
                            || !_index->raycast(request.view.frustum, sx / request.view.width, sy / request.view.height, &hit)
                            || !hit.hasSt || (hit.udimTile < 1001)) {
                            continue;
                        }
                        tiles[j * n + i] = hit.udimTile;
                        texels[j * n + i] = { (hit.st[0] - (double)((hit.udimTile - 1001) % 10)) * request.size - 0.5,
                                              (hit.st[1] - (double)((hit.udimTile - 1001) / 10)) * request.size - 0.5 };
                    }
                }
                // A cell whose corners land close together on one tile reads what lies between them;
                // one across a seam reads around its corners alone.
                for (int j = 0; j < kCells; ++j) {
                    for (int i = 0; i < kCells; ++i) {
                        const int corners[4] = { j * n + i, j * n + i + 1, (j + 1) * n + i, (j + 1) * n + i + 1 };
                        const int tile = tiles[corners[0]];
                        bool joined = tile != 0;
                        double x1 = texels[corners[0]][0];
                        double y1 = texels[corners[0]][1];
                        double x2 = x1;
                        double y2 = y1;
                        for (int c = 1; c < 4; ++c) {
                            joined = joined && (tiles[corners[c]] == tile);
                            x1 = std::min(x1, texels[corners[c]][0]);
                            y1 = std::min(y1, texels[corners[c]][1]);
                            x2 = std::max(x2, texels[corners[c]][0]);
                            y2 = std::max(y2, texels[corners[c]][1]);
                        }
                        if (joined && (x2 - x1 <= 2. * kPage) && (y2 - y1 <= 2. * kPage)) {
                            add(tile, x1, y1, x2, y2);
                            continue;
                        }
                        for (int c = 0; c < 4; ++c) {
                            if (tiles[corners[c]]) {
                                const std::array<double, 2>& t = texels[corners[c]];
                                add(tiles[corners[c]], t[0], t[1], t[0], t[1]);
                            }
                        }
                    }
                }
            }

            return keys;
        } // find

        void read(const Request& request,
                  const std::vector<PageKey>& keys,
                  std::uint64_t ticket)
        {
            const std::size_t kChunk = 16;
            const std::uint64_t first = _stamps + 1;
            for (std::size_t begin = 0; begin < keys.size(); begin += kChunk) {
                if (stale(ticket)) {
                    return;
                }
                std::vector<PageKey> chunk;
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    for (std::size_t i = begin; i < std::min(keys.size(), begin + kChunk); ++i) {
                        if (!_onDevice.count(keys[i])) {
                            chunk.push_back(keys[i]);
                        }
                    }
                }
                if (chunk.empty()) {
                    continue;
                }
                std::string error;
                if (request.fill) {
                    for (const PageKey& key : chunk) {
                        if (stale(ticket)) {
                            return;
                        }
                        PageData page;
                        if (!request.skipTiles.count(key.tile) && !request.pages->holds(key) && request.pages->read(key, &page, &error)) {
                            ++_prefetched;
                        }
                    }
                    continue;
                }
                std::vector<TexelPages::Snapshot> current;
                if (!request.pages->snapshot(chunk, &current, &error) || (current.size() != chunk.size())) {
                    return;
                }
                // Held like the resident pages, so only within what the paint budget leaves.
                const std::size_t limit = PaintMemory::limitBytes();
                const std::size_t resident = PaintMemory::residentBytes();
                const std::size_t room = (limit > resident) ? (limit - resident) : 0;
                std::vector<TexelPages::Snapshot> wanted;
                bool full = false;
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    for (TexelPages::Snapshot& snap : current) {
                        if (!snap.page) {
                            continue;
                        }
                        const std::map<PageKey, Entry>::iterator it = _cache.find(snap.key);
                        if ((it != _cache.end()) && (it->second.pages == request.pages) && (it->second.page == snap.page)) {
                            it->second.stamp = ++_stamps;
                            continue;
                        }
                        wanted.push_back(std::move(snap));
                    }
                    const std::size_t allowed = std::min(kMaxEntries * kEntryBytes, _bytes + room);
                    bool evicted = true;
                    while (evicted && !wanted.empty() && (_bytes + wanted.size() * kEntryBytes > allowed)) {
                        evicted = evictOlder(first);
                    }
                    const std::size_t fits = (allowed > _bytes) ? (allowed - _bytes) / kEntryBytes : 0;
                    full = wanted.size() > fits;
                    if (full) {
                        wanted.resize(fits);
                    }
                }
                for (const TexelPages::Snapshot& snap : wanted) {
                    if (stale(ticket)) {
                        return;
                    }
                    PageData page;
                    if (!TexelPages::readPage(snap.page, &page, &error)) {
                        continue;
                    }
                    Entry entry;
                    entry.pages = request.pages;
                    entry.page = snap.page;
                    entry.data.resize(DevicePaint::kPageFloats);
                    TexelSplatDevice::toFloats(page, entry.data.data());
                    std::lock_guard<std::mutex> lock(_mutex);
                    entry.stamp = ++_stamps;
                    const std::map<PageKey, Entry>::iterator it = _cache.find(snap.key);
                    if (it == _cache.end()) {
                        _bytes += kEntryBytes;
                        _cache.emplace(snap.key, std::move(entry));
                    } else {
                        it->second = std::move(entry);
                    }
                    ++_prefetched;
                }
                if (full) {
                    return;
                }
            }
        } // read

        // Under _mutex. Lets go of the coldest page read for an earlier request than the one from first.
        bool evictOlder(std::uint64_t first)
        {
            std::map<PageKey, Entry>::iterator coldest = _cache.end();
            for (std::map<PageKey, Entry>::iterator it = _cache.begin(); it != _cache.end(); ++it) {
                if ((it->second.stamp < first) && ((coldest == _cache.end()) || (it->second.stamp < coldest->second.stamp))) {
                    coldest = it;
                }
            }
            if (coldest == _cache.end()) {
                return false;
            }
            _cache.erase(coldest);
            _bytes -= kEntryBytes;

            return true;
        }

        std::mutex _mutex;
        std::condition_variable _changed;
        std::thread _worker;
        bool _stopping = false;
        bool _requested = false;
        bool _busy = false;
        Request _request;
        std::atomic<std::uint64_t> _generation { 0 };
        std::uint64_t _stamps = 0;
        std::map<PageKey, Entry> _cache;
        std::size_t _bytes = 0;
        std::set<PageKey> _onDevice;
        std::atomic<std::uint64_t> _prefetched { 0 };
        std::mutex _indexMutex;
        const PaintMeshIndex* _index = nullptr;
    };
#endif // NATRON_HAVE_GPU
} // namespace

struct DeviceCache::Implementation {
#ifdef NATRON_HAVE_GPU
    std::mutex mutex;
    std::shared_ptr<DevicePainter> painter;
#endif
};

DeviceCache::DeviceCache()
    : _imp(new Implementation)
{
}

DeviceCache::~DeviceCache()
{
}

#ifdef NATRON_HAVE_GPU
namespace {
    std::shared_ptr<DevicePainter>
    sharedPainter(const Context& context)
    {
        if (!context.device) {
            return std::shared_ptr<DevicePainter>();
        }
        DeviceCache::Implementation& cache = context.device->implementation();
        std::lock_guard<std::mutex> lock(cache.mutex);

        return cache.painter;
    }

    // cache's painter on runtime, made when it has none there; one of its own without a cache.
    std::shared_ptr<DevicePainter>
    cachePainter(DeviceCache::Implementation* cache,
                 gpu::GpuRuntime* runtime,
                 const std::shared_ptr<void>& hold)
    {
        std::shared_ptr<DevicePainter> painter;
        if (cache) {
            std::lock_guard<std::mutex> lock(cache->mutex);
            painter = cache->painter;
        }
        if (painter) {
            std::lock_guard<std::timed_mutex> lock(painter->mutex);
            if (!painter->paint || (painter->runtime != runtime)) {
                painter.reset();
            }
        }
        if (!painter) {
            painter = std::make_shared<DevicePainter>();
            painter->runtime = runtime;
            painter->hold = hold;
            painter->paint.reset(new DevicePaint(runtime->registry(), &runtime->pipelines()));
            addPainter(painter);
            if (cache) {
                std::lock_guard<std::mutex> lock(cache->mutex);
                cache->painter = painter;
            }
        }

        return painter;
    }
} // namespace
#endif

bool
restoreOnDevice(const Context& context,
                const std::vector<TexelPages::PageKey>& keys,
                std::string* error)
{
#ifdef NATRON_HAVE_GPU
    const std::shared_ptr<DevicePainter> painter = sharedPainter(context);
    if (!painter || !context.pages || keys.empty()) {
        return false;
    }
    {
        std::string landError;
        if (!landSyncs(context.pages, context.cancelled, &landError)) {
            return false;
        }
    }
    std::lock_guard<std::timed_mutex> lock(painter->mutex);
    painter->startSyncs();
    DevicePainter& device = *painter;
    if (device.newerPages == context.pages) {
        for (const PageKey& key : keys) {
            device.newer.erase(key);
            device.newerSynced.erase(key);
        }
    }
    if (!device.paint || (device.pagesOwner != 0)) {
        return false;
    }
    /*
     * The device's pages may hold what was undone: the next stroke must start from the pages, not
     * take them up. What was not undone of them is still newer there than in the pages it goes to.
     */
    device.syncNewer();
    device.paint->dropPages();
    if (!context.laidOnDevice || !device.runtime || device.runtime->isLost()) {
        return false;
    }
    const std::set<PageKey> sorted(keys.begin(), keys.end());
    std::vector<DevicePaint::PageKey> deviceKeys;
    deviceKeys.reserve(sorted.size());
    for (const PageKey& key : sorted) {
        deviceKeys.push_back(TexelSplatDevice::pageKey(key));
    }
    std::vector<float> data(deviceKeys.size() * (std::size_t)DevicePaint::kPageFloats);
    const int threads = (context.threads > 0) ? context.threads : (appPTR ? std::max(1, appPTR->getNCPUsAvailableForEffect()) : 1);
    TexelPages* const pages = context.pages;
    const TexelSplatDevice::ReadPage read = [pages](const PageKey& key, PageData* page, std::string* why) {
        return pages->read(key, page, why);
    };
    if (!TexelSplatDevice::readRows(deviceKeys, data.data(), threads, context.cancelled, read, error)) {
        return false;
    }
    device.paint->setTileSize(pages->tileSize());
    device.paint->setStop([painter]() { return painter->yielding.load(); });
    const gpu::GpuStatus status = device.paint->uploadPages(deviceKeys, data);
    if (status.ok()) {
        device.releasing = context.releasingDevice;
        context.laidOnDevice(*device.paint);
    } else {
        *error = status.message;
    }
    device.paint->setStop(nullptr);
    device.paint->dropPages();

    return status.ok();
#else
    (void)context;
    (void)keys;
    (void)error;

    return false;
#endif
} // restoreOnDevice

void
forgetDevicePages(const Context& context)
{
#ifdef NATRON_HAVE_GPU
    forgetSyncs(context.pages);
    const std::shared_ptr<DevicePainter> painter = sharedPainter(context);
    if (!painter || !context.pages) {
        return;
    }
    std::lock_guard<std::timed_mutex> lock(painter->mutex);
    painter->startSyncs();
    if (painter->newerPages != context.pages) {
        return;
    }
    painter->newer.clear();
    painter->newerSynced.clear();
    painter->newerPages = nullptr;
    if (painter->paint && (painter->pagesOwner == 0)) {
        painter->paint->dropPages();
    }
#else
    (void)context;
#endif
}

#ifdef NATRON_HAVE_GPU
namespace {
    // context.device's painter on the application's GPU, made when it has none; null without a GPU that paints.
    std::shared_ptr<DevicePainter>
    preparedPainter(const Context& context)
    {
        if (!context.device) {
            return std::shared_ptr<DevicePainter>();
        }
        GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
        std::shared_ptr<void> hold = (gpu && gpu->isAvailable()) ? gpu->holdRuntime() : std::shared_ptr<void>();
        gpu::GpuRuntime* runtime = hold ? gpu->runtime() : nullptr;
        if (!runtime || runtime->isLost() || !DevicePaint::supported(runtime->device())) {
            return std::shared_ptr<DevicePainter>();
        }

        return cachePainter(&context.device->implementation(), runtime, hold);
    }

    // Stops a preparation's device call as soon as a stroke waits for the painter or the device goes.
    class PrepareStop {
    public:
        PrepareStop(DevicePainter& painter,
                    const std::function<bool()>& stop)
            : _paint(*painter.paint)
        {
            DevicePainter* const device = &painter;
            _paint.setStop([device, stop]() { return device->yielding.load() || (device->strokesWaiting.load() > 0) || (stop && stop()); });
        }

        ~PrepareStop() { _paint.setStop(nullptr); }

    private:
        DevicePaint& _paint;
    };
} // namespace
#endif

bool
prepareDevice(const Context& context,
              const std::function<bool()>& stop,
              std::string* error)
{
#ifdef NATRON_HAVE_GPU
    if (!context.index) {
        return false;
    }
    PaintView view;
    if (!view.init(context.camera, error)) {
        return false;
    }
    const std::shared_ptr<DevicePainter> painter = preparedPainter(context);
    if (!painter) {
        return false;
    }
    std::lock_guard<std::timed_mutex> lock(painter->mutex);
    painter->startSyncs();
    if (!painter->paint) {
        return false;
    }
    const PrepareStop prepareStop(*painter, stop);
    gpu::GpuStatus status = uploadMeshes(*painter, context.index);
    if (status.ok()) {
        status = painter->paint->setCamera(TexelSplatDevice::camera(view, kDepthMapSize));
    }
    if (status.ok()) {
        status = painter->paint->buildDepthMap();
    }
    // Only the first preparation of a process builds them.
    if (status.ok()) {
        status = painter->paint->warmPipelines();
    }
    if (!status.ok() && (status.result != VK_INCOMPLETE)) {
        *error = status.message;
    }

    return status.ok();
#else
    (void)context;
    (void)stop;
    (void)error;

    return false;
#endif
}

std::uint64_t
residentSliceBytes(const Context& context)
{
#ifdef NATRON_HAVE_GPU
    const std::shared_ptr<DevicePainter> painter = sharedPainter(context);
    if (!painter || !painter->runtime) {
        return 0;
    }
    // A device sharing the host's memory copies through the same bus the paint reads from.
    const std::uint64_t mib = 1024 * 1024;

    return painter->runtime->device().info().unifiedMemory ? 4 * mib : 16 * mib;
#else
    (void)context;

    return 0;
#endif
}

std::uint64_t
residentBaseBytes(int size)
{
#ifdef NATRON_HAVE_GPU
    return DevicePaint::residentTileBytes(size);
#else
    return std::uint64_t(size) * std::uint64_t(size) * 8u;
#endif
}

bool
uploadResidentBase(const Context& context,
                   int tile,
                   int plane,
                   std::uint64_t identity,
                   int size,
                   int firstRow,
                   int rows,
                   const std::uint16_t* halves,
                   const std::function<bool()>& stop,
                   std::string* error)
{
#ifdef NATRON_HAVE_GPU
    const std::shared_ptr<DevicePainter> painter = sharedPainter(context);
    if (!painter) {
        return false;
    }
    while ((painter->strokesWaiting.load() > 0) && !(stop && stop())) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::lock_guard<std::timed_mutex> lock(painter->mutex);
    painter->startSyncs();
    if (!painter->paint) {
        return false;
    }
    const PrepareStop prepareStop(*painter, stop);
    const std::size_t count = std::size_t(rows) * std::size_t(size) * 4u;
    const gpu::GpuStatus status = painter->paint->uploadResident(tile, plane, identity, size, firstRow, rows,
                                                                 std::span<const std::uint16_t>(halves, count));
    if (!status.ok() && (status.result != VK_INCOMPLETE)) {
        *error = status.message;
    }

    return status.ok();
#else
    (void)context;
    (void)tile;
    (void)plane;
    (void)identity;
    (void)size;
    (void)firstRow;
    (void)rows;
    (void)halves;
    (void)stop;
    (void)error;

    return false;
#endif
} // uploadResidentBase

void
dropResidentBases(const Context& context,
                  const std::vector<std::pair<int, int>>& tiles)
{
#ifdef NATRON_HAVE_GPU
    const std::shared_ptr<DevicePainter> painter = sharedPainter(context);
    if (!painter) {
        return;
    }
    std::lock_guard<std::timed_mutex> lock(painter->mutex);
    painter->startSyncs();
    if (!painter->paint) {
        return;
    }
    for (const std::pair<int, int>& tile : tiles) {
        painter->paint->dropResident(tile.first, tile.second);
    }
#else
    (void)context;
    (void)tiles;
#endif
}

void
setResidentBasesDropped(const Context& context,
                        std::function<void()> dropped)
{
#ifdef NATRON_HAVE_GPU
    const std::shared_ptr<DevicePainter> painter = sharedPainter(context);
    if (!painter) {
        return;
    }
    std::lock_guard<std::timed_mutex> lock(painter->mutex);
    painter->residentsDropped = std::move(dropped);
#else
    (void)context;
    (void)dropped;
#endif
}

const char* const kFallbackNoGpu = "no GPU";
const char* const kFallbackUnsupportedDevice = "GPU unsupported";
const char* const kFallbackBrush = "brush not on the GPU";
const char* const kFallbackDeviceError = "GPU error";
const char* const kFallbackOutOfMemory = "out of device memory";
const char* const kFallbackTooLarge = "too large for the GPU";

#ifdef NATRON_HAVE_GPU
const std::chrono::milliseconds kGonePainterStartWait(1000);
#endif

struct PageSync::Implementation {
    std::timed_mutex mutex;
    // 0 while owed, 1 once landed, 2 once failed.
    std::atomic<int> state { 0 };
    std::vector<PageKey> keys;
    TexelPages* pages = nullptr;
    PageSyncPtr before;
    // What the stroke journalled of keys: a page it no longer lays on goes back to it.
    std::map<PageKey, TexelPages::Snapshot> journals;
    // The rest of the journal of keys, taken as this lands.
    std::shared_ptr<DeferredJournal> deferred;
    /*
     * The deferred journals of the stroke's earlier syncs that hold some of keys, which those syncs
     * take as they land: before lands them first, so they hold what the stroke found.
     */
    std::vector<std::shared_ptr<DeferredJournal>> earlier;

    // Takes earlier and deferred, adding them to journals; the pages they cover have yet to take this sync.
    bool takeDeferred()
    {
        std::string error;
        const std::set<PageKey> held(keys.begin(), keys.end());
        for (const std::shared_ptr<DeferredJournal>& journal : earlier) {
            std::lock_guard<std::mutex> lock(journal->mutex);
            if (!journal->take(&error)) {
                return false;
            }
            for (const std::pair<const PageKey, Written>& entry : journal->entries) {
                if (held.count(entry.first)) {
                    journals[entry.first] = entry.second.journal;
                }
            }
        }
        earlier.clear();
        if (!deferred) {
            return true;
        }
        std::lock_guard<std::mutex> lock(deferred->mutex);
        if (!deferred->take(&error)) {
            return false;
        }
        for (const std::pair<const PageKey, Written>& entry : deferred->entries) {
            journals[entry.first] = entry.second.journal;
        }

        return true;
    }
#ifdef NATRON_HAVE_GPU
    std::shared_ptr<SyncStart> start;
    std::weak_ptr<DevicePainter> painter;
    std::shared_ptr<void> hold;

    /*
     * Has the painter start the copy, unless something on it did already. False when stopped
     * returned true first. Another thread holding the painter's mutex starts it as it takes the
     * mutex, so waiting here while holding another painter's mutex cannot deadlock. True with the
     * copy unstarted when the painter went without starting it, which fails the sync.
     */
    bool started(const std::function<bool()>& stopped)
    {
        std::optional<std::chrono::steady_clock::time_point> goneAt;
        while (!start->started.load()) {
            if (stopped()) {
                return false;
            }
            const std::shared_ptr<DevicePainter> owner = painter.lock();
            if (!owner) {
                // A painter being destroyed starts its syncs as it is released, which this gives
                // that long to do; one that left this sync off its list never will.
                const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
                if (!goneAt) {
                    goneAt = now;
                } else if (now - *goneAt > kGonePainterStartWait) {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            std::unique_lock<std::timed_mutex> lock(owner->mutex, std::defer_lock);
            if (lock.try_lock_for(std::chrono::milliseconds(10))) {
                owner->startSyncs();

                return true;
            }
        }

        return true;
    }
#endif

    void release()
    {
#ifdef NATRON_HAVE_GPU
        start.reset();
        painter.reset();
        hold.reset();
#endif
        before.reset();
        journals.clear();
        earlier.clear();
    }

    bool fail()
    {
        state = 2;
        release();

        return false;
    }

    // Under mutex, once the download is done.
    bool write()
    {
#ifdef NATRON_HAVE_GPU
        if (!start) {
            return true;
        }
        PageSyncBuffers own;
        PageSyncBuffers& buffers = gLentSyncBuffers ? *gLentSyncBuffers : own;
        if (start->download) {
            start->download->unpack(buffers.texels, buffers.laid);
        }
        const std::vector<float>& data = start->download ? buffers.texels : start->data;
        const std::vector<std::uint8_t>& laid = start->download ? buffers.laid : start->laid;
        const int threads = appPTR ? std::max(1, appPTR->getNCPUsAvailableForEffect()) : 1;
        std::vector<std::uint8_t> failed(keys.size(), 0);
        parallelForOnGlobalPool((int)keys.size(), threads, [&](int i) {
            std::string error;
            if (laid[i]) {
                PageData page;
                TexelSplatDevice::fromFloats(data.data() + std::size_t(i) * (std::size_t)gpu::GpuTexelPaint::kPageFloats, &page);
                failed[i] = pages->write(keys[i], page, &error) ? 0 : 1;
            } else {
                const std::map<PageKey, TexelPages::Snapshot>::const_iterator journal = journals.find(keys[i]);
                if (journal != journals.end()) {
                    failed[i] = pages->restore(std::vector<TexelPages::Snapshot>(1, journal->second), &error) ? 0 : 1;
                }
            }
        });

        return std::find(failed.begin(), failed.end(), 1) == failed.end();
#else
        return true;
#endif
    }
};

PageSyncBuffersLent::PageSyncBuffersLent(PageSyncBuffers& buffers)
    : _before(gLentSyncBuffers)
{
    gLentSyncBuffers = &buffers;
}

PageSyncBuffersLent::~PageSyncBuffersLent()
{
    gLentSyncBuffers = _before;
}

PageSync::PageSync()
    : _imp(new Implementation)
{
}

PageSync::~PageSync()
{
    _imp->release();
}

bool
PageSync::land(const std::function<bool()>& cancelled)
{
    Implementation& st = *_imp;
    const auto stopped = [&cancelled]() { return (cancelled && cancelled()) || gSyncsStopping.load(); };
    std::unique_lock<std::timed_mutex> lock(st.mutex, std::defer_lock);
    while (!lock.try_lock_for(std::chrono::milliseconds(10))) {
        if (st.state.load() != 0) {
            return st.state.load() == 1;
        }
        if (stopped()) {
            return false;
        }
    }
    if (st.state.load() != 0) {
        return st.state.load() == 1;
    }
#ifdef NATRON_HAVE_GPU
    // Started first, so that the device copies while the earlier syncs land.
    if (st.start) {
        if (!st.started(stopped)) {
            return false;
        }
        if (!st.start->started.load() || st.start->failed) {
            (void)st.takeDeferred();

            return st.fail();
        }
    }
#endif
    if (st.before) {
        if (!st.before->land(cancelled)) {
            if (!st.before->failed()) {
                return false;
            }
            (void)st.takeDeferred();

            return st.fail();
        }
        st.before.reset();
    }
    // While the device copies, so that the pages give the journal what the earlier syncs left.
    if (!st.takeDeferred()) {
        return st.fail();
    }
#ifdef NATRON_HAVE_GPU
    if (st.start && st.start->download) {
        const gpu::GpuStatus status = st.start->download->wait(30'000'000'000ull, stopped);
        if (status.aborted && !gSyncsStopping.load()) {
            return false;
        }
        if (!status.ok()) {
            return st.fail();
        }
    }
#endif
    if (!st.write()) {
        return st.fail();
    }
    st.state = 1;
    st.release();

    return true;
}

bool
PageSync::landed() const
{
    return _imp->state.load() == 1;
}

bool
PageSync::failed() const
{
    return _imp->state.load() == 2;
}

bool
PageSync::copyStarted() const
{
#ifdef NATRON_HAVE_GPU
    const std::shared_ptr<SyncStart>& start = _imp->start;

    return (_imp->state.load() != 0) || !start || start->started.load();
#else
    return true;
#endif
}

const std::vector<TexelPages::PageKey>&
PageSync::keys() const
{
    return _imp->keys;
}

bool
landSyncs(TexelPages* pages,
          const std::function<bool()>& cancelled,
          std::string* error)
{
    PageSyncPtr latest;
    {
        std::lock_guard<std::mutex> lock(gSyncsMutex);
        const std::map<const TexelPages*, std::weak_ptr<PageSync>>::iterator found = gLatestSyncs.find(pages);
        if (found == gLatestSyncs.end()) {
            return true;
        }
        latest = found->second.lock();
        if (!latest) {
            gLatestSyncs.erase(found);

            return true;
        }
    }
    if (latest->land(cancelled)) {
        std::lock_guard<std::mutex> lock(gSyncsMutex);
        const std::map<const TexelPages*, std::weak_ptr<PageSync>>::iterator found = gLatestSyncs.find(pages);
        if ((found != gLatestSyncs.end()) && (found->second.lock() == latest)) {
            gLatestSyncs.erase(found);
        }

        return true;
    }
    if (latest->failed()) {
        *error = "The device was lost before the paint held there reached the pages.";
    } else {
        error->clear();
    }

    return false;
}

void
forgetSyncs(const TexelPages* pages)
{
    std::lock_guard<std::mutex> lock(gSyncsMutex);
    gLatestSyncs.erase(pages);
}

struct LiveStroke::Implementation {
    explicit Implementation(bool journal)
        : keepsJournal(journal)
        , id(nextId())
    {
    }

    static std::uint64_t nextId()
    {
        static std::atomic<std::uint64_t> ids(0);

        return ++ids;
    }

    ~Implementation()
    {
#ifdef NATRON_HAVE_GPU
        prefetch.reset();
        basePrefetch.reset();
#endif
        releaseDevice();
    }

    /*
     * Fills written from the journals pen-up syncs took, landing each sync first so that the pages
     * hold what came before it. False when cancelled stopped a land, which leaves it to a later call.
     */
    bool resolveJournals(const std::function<bool()>& cancelled,
                         std::string* error)
    {
        while (!deferred.empty()) {
            const std::shared_ptr<DeferredJournal> journal = deferred.front().first;
            if (const PageSyncPtr sync = deferred.front().second.lock()) {
                if (!sync->land(cancelled) && !sync->failed()) {
                    error->clear();

                    return false;
                }
            }
            std::lock_guard<std::mutex> lock(journal->mutex);
            if (!journal->take(error)) {
                // Not journalled, they leave the undo step rather than going back to nothing.
                for (const PageKey& key : journal->keys) {
                    written.erase(key);
                }
                deferred.erase(deferred.begin());

                return false;
            }
            for (const std::pair<const PageKey, Written>& entry : journal->entries) {
                written[entry.first] = entry.second;
            }
            deferred.erase(deferred.begin());
        }

        return true;
    }

    // Puts back the pages the stroke wrote.
    bool putBack(std::string* error)
    {
        if (!resolveJournals(nullptr, error)) {
            return false;
        }
        if (written.empty()) {
            return true;
        }
        if (!keepsJournal) {
            return fail(error, "A stroke laid without a journal cannot be laid again.");
        }
        // A sync landing later would lay the stroke over the pages again.
        if (!landSyncs(context.pages, nullptr, error)) {
            return false;
        }
        std::vector<TexelPages::Snapshot> journal;
        for (const std::pair<const PageKey, Written>& entry : written) {
            journal.push_back(entry.second.journal);
        }

        return context.pages->restore(journal, error);
    }

    void clear()
    {
        started = false;
        broken = false;
        laid = 0;
        laidStale = false;
        works.clear();
        grown.clear();
        written.clear();
        deferred.clear();
        visibility.clear();
        subStrokes = 0;
#ifdef NATRON_HAVE_GPU
        if (device) {
            std::lock_guard<std::timed_mutex> lock(device->mutex);
            device->startSyncs();
            dropOwnPages();
        }
        deviceLaid = 0;
        deviceStale = false;
        pending.clear();
        synced.clear();
#endif
    }

    void start(const Context& now,
               const Stroke& stroke)
    {
        context = now;
        context.beforeWrite = nullptr;
        context.cancelled = nullptr;
        context.laidOnDevice = nullptr;
        context.releasingDevice = nullptr;
        settings = stroke;
        settings.points.clear();
        settings.sharedPoints.clear();
    }

    /*
     * Brings walked to the dabs of the whole stroke, working out those of the sub-strokes that changed
     * since the last call and of what the last one gained only. Dabs already laid that came out
     * otherwise set laidStale and deviceStale.
     */
    void walk(const Stroke& stroke)
    {
        const bool smear = stroke.type == eRotoStrokeTypeSmear;
        std::size_t kept = walked.size();
        if ((walkType != stroke.type) || (walkBuildUp != stroke.buildUp) || (walkOpacity != stroke.opacity) || !sameBrush(walkBrush, stroke.brush)) {
            subWalks.clear();
            walkType = stroke.type;
            walkBuildUp = stroke.buildUp;
            walkOpacity = stroke.opacity;
            walkBrush = stroke.brush;
        }
        const std::size_t count = stroke.subStrokeCount();
        std::size_t unchanged = 0;
        RotoStrokeDabs::Strokes::const_iterator own = stroke.points.begin();
        for (std::size_t i = 0; i < count; ++i) {
            const bool shared = i < stroke.sharedPoints.size();
            const RotoStrokeDabs::StrokePoints& points = shared ? *stroke.sharedPoints[i] : *own;
            if (!shared) {
                ++own;
            }
            if ((i >= subWalks.size()) || (shared ? (subWalks[i].points != stroke.sharedPoints[i]) : !std::equal(points.begin(), points.end(), subWalks[i].points->begin(), subWalks[i].points->end(), samePoint))) {
                break;
            }
            ++unchanged;
        }
        const std::size_t tail = unchanged ? subWalks[unchanged - 1].dabEnd : 0;
        if ((unchanged == count) && (unchanged == subWalks.size()) && (walked.size() == tail)) {
            return;
        }
        // The dabs past the unchanged sub-strokes, told against those worked out in their place.
        std::vector<Dab> oldDabs;
        std::vector<SmearDab> oldSmears;
        const auto resume = [&](const RotoStrokeDabs::StrokePoints& points) {
            // Smears carry more than a distance, and a partly written stroke's dabs move as it grows.
            if (smear || (unchanged + 1 != subWalks.size()) || (stroke.brush.writeOnStart != 0.) || (stroke.brush.writeOnEnd != 1.)) {
                return false;
            }
            SubWalk& sub = subWalks.back();
            if (sub.points->empty() || (sub.points->size() > points.size())) {
                return false;
            }
            RotoStrokeDabs::StrokePoints::const_iterator from = points.begin();
            RotoStrokeDabs::StrokePoints::const_iterator last = from;
            for (const std::pair<Point, double>& point : *sub.points) {
                if (!samePoint(point, *from)) {
                    return false;
                }
                last = from++;
            }
            if (from != points.end()) {
                RotoStrokeDabs::Strokes gained(1);
                gained.front().assign(last, points.end());
                sub.carry = RotoStrokeDabs::walk(gained, sub.carry, stroke.brush, stroke.buildUp, stroke.opacity, [this](const Dab& dab) {
                    walked.push_back(dab);
                    ++dabsWalked;
                });
            }
            sub.dabEnd = walked.size();

            return true;
        };
        own = stroke.points.begin();
        if (unchanged > stroke.sharedPoints.size()) {
            std::advance(own, (std::ptrdiff_t)(unchanged - stroke.sharedPoints.size()));
        }
        bool first = true;
        for (std::size_t i = unchanged; i < count; ++i) {
            std::shared_ptr<const RotoStrokeDabs::StrokePoints> points;
            if (i < stroke.sharedPoints.size()) {
                points = stroke.sharedPoints[i];
            } else {
                points = std::make_shared<RotoStrokeDabs::StrokePoints>(*own++);
            }
            if (first) {
                first = false;
                if (resume(*points)) {
                    subWalks.back().points = points;
                    continue;
                }
                cutWalk(unchanged, tail, &oldDabs, &oldSmears);
            }
            SubWalk sub;
            sub.points = points;
            if (!points->empty()) {
                const RotoStrokeDabs::Strokes alone(1, *points);
                if (smear) {
                    const std::vector<SmearDab> gained = RotoStrokeDabs::smears(alone, stroke.brush);
                    const std::vector<Dab> gainedDabs = RotoStrokeDabs::smearDabs(gained, stroke.brush, stroke.opacity);
                    walkedSmears.insert(walkedSmears.end(), gained.begin(), gained.end());
                    walked.insert(walked.end(), gainedDabs.begin(), gainedDabs.end());
                    dabsWalked += gained.size();
                } else {
                    sub.carry = RotoStrokeDabs::walk(alone, 0., stroke.brush, stroke.buildUp, stroke.opacity, [this](const Dab& dab) {
                        walked.push_back(dab);
                        ++dabsWalked;
                    });
                }
            }
            sub.dabEnd = walked.size();
            subWalks.push_back(std::move(sub));
        }
        if (first) {
            cutWalk(unchanged, tail, &oldDabs, &oldSmears);
        }
        if (walked.size() < tail + oldDabs.size()) {
            kept = walked.size();
        }
        for (std::size_t i = 0; (i < oldDabs.size()) && (tail + i < kept); ++i) {
            const bool smeared = i < oldSmears.size();
            if (!sameDab(oldDabs[i], walked[tail + i]) || (smear != smeared) || (smear && !sameSmear(oldSmears[i], walkedSmears[tail + i]))) {
                kept = tail + i;
            }
        }
        laidStale |= kept < laid;
#ifdef NATRON_HAVE_GPU
        deviceStale |= kept < deviceLaid;
#endif
    }

    // Takes the walk back to its first count sub-strokes, dabEnd dabs, the rest into dabs and smears.
    void cutWalk(std::size_t count,
                 std::size_t dabEnd,
                 std::vector<Dab>* dabs,
                 std::vector<SmearDab>* smears)
    {
        subWalks.resize(count);
        dabs->assign(std::make_move_iterator(walked.begin() + (std::ptrdiff_t)dabEnd), std::make_move_iterator(walked.end()));
        walked.resize(dabEnd);
        if (walkedSmears.size() > dabEnd) {
            smears->assign(walkedSmears.begin() + (std::ptrdiff_t)dabEnd, walkedSmears.end());
        }
        walkedSmears.resize(std::min(walkedSmears.size(), dabEnd));
    }

    void chooseBackend(const Context& now,
                       const Stroke& stroke)
    {
        backend = eBackendCpu;
        fallback.clear();
        if (!now.gpu) {
            return;
        }
        if (!layableOnDevice(stroke)) {
            fallback = kFallbackBrush;

            return;
        }
#ifdef NATRON_HAVE_GPU
        GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
        std::shared_ptr<void> hold = (gpu && gpu->isAvailable()) ? gpu->holdRuntime() : std::shared_ptr<void>();
        gpu::GpuRuntime* runtime = hold ? gpu->runtime() : nullptr;
        if (!runtime || runtime->isLost()) {
            fallback = kFallbackNoGpu;

            return;
        }
        if (!DevicePaint::supported(runtime->device())) {
            fallback = kFallbackUnsupportedDevice;

            return;
        }
        DeviceCache::Implementation* cache = now.device ? &now.device->implementation() : nullptr;
        device = cachePainter(cache, runtime, hold);
        sharedDevice = cache != nullptr;
        backend = eBackendGpu;
#else
        fallback = kFallbackNoGpu;
#endif
    }

#ifdef NATRON_HAVE_GPU
    // Under device->mutex.
    void dropOwnPages()
    {
        if (device->paint && (device->pagesOwner == id)) {
            device->syncNewer();
            device->paint->dropPages();
            device->pagesOwner = 0;
        }
        if (prefetch) {
            prefetch->dropDevice();
        }
        if (basePrefetch) {
            basePrefetch->dropDevice();
        }
    }

    static bool clonesPaint(const Context& now,
                            const Stroke& stroke)
    {
        return now.gpu && now.prefetchSources && (stroke.type == eRotoStrokeTypeClone) && !stroke.through && !stroke.cloneFromBase;
    }

    static bool readsBase(const Context& now,
                          const Stroke& stroke)
    {
        return now.gpu && now.prefetchSources && now.base && ((stroke.type == eRotoStrokeTypeEraser) || ((stroke.type == eRotoStrokeTypeReveal) && !stroke.through));
    }

    /**
     * Asks the prefetch for the source of the stroke ahead of its last dab, and with alongPath of
     * its dabs from laidFrom on as well. How far ahead follows how far the stroke went since
     * laidFrom, so a fast stroke reads further. The base prefetch reads the base of the same discs.
     **/
    void postPrefetch(const Setup& s,
                      const Context& now,
                      const Stroke& stroke,
                      std::size_t laidFrom,
                      bool alongPath)
    {
        if ((!prefetch && !basePrefetch) || walked.empty()) {
            return;
        }
        laidFrom = std::min(laidFrom, walked.size() - 1);
        double radius = 0.;
        for (std::size_t i = laidFrom; i < walked.size(); ++i) {
            radius = std::max(radius, walked[i].externalRadius);
        }
        // Past the dab, for the texels around it that project a little outside it.
        radius = radius * 1.25 + 2.;
        SourcePrefetch::Request request;
        request.pages = now.pages;
        request.plane = now.plane;
        request.size = s.size;
        request.view = s.view;
        std::copy_n(stroke.sourceTransform, 9, request.transform.begin());
        if (alongPath) {
            for (std::size_t i = laidFrom; i < walked.size(); ++i) {
                const Point& c = walked[i].center;
                if (request.discs.empty() || (std::hypot(c.x - request.discs.back()[0], c.y - request.discs.back()[1]) > 0.5 * radius)) {
                    request.discs.push_back({ c.x, c.y, radius });
                }
            }
        }
        const Point& last = walked.back().center;
        std::size_t back = walked.size() - 1;
        while ((back > 0) && (std::hypot(last.x - walked[back].center.x, last.y - walked[back].center.y) < radius)) {
            --back;
        }
        const double dx = last.x - walked[back].center.x;
        const double dy = last.y - walked[back].center.y;
        const double length = std::hypot(dx, dy);
        if (length > 0.) {
            const double moved = std::hypot(last.x - walked[laidFrom].center.x, last.y - walked[laidFrom].center.y);
            const double ahead = std::min(16. * radius, std::max(4. * radius, 3. * moved));
            for (double d = radius; d <= ahead; d += radius) {
                request.discs.push_back({ last.x + dx / length * d, last.y + dy / length * d, radius });
            }
        } else {
            // No way yet: all round the pen.
            request.discs.push_back({ last.x, last.y, 2.5 * radius });
        }
        if (basePrefetch) {
            SourcePrefetch::Request base = request;
            base.pages = now.base;
            base.transform = { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
            base.fill = true;
            bool reads = !now.residentBaseOfBase;
            if (now.residentBaseOfBase && now.coverage) {
                for (int tile : now.coverage->tiles()) {
                    std::uint64_t identity = 0;
                    if (now.residentBaseOfBase(tile, now.plane, &identity)) {
                        base.skipTiles.insert(tile);
                    } else {
                        reads = true;
                    }
                }
            }
            if (reads) {
                basePrefetch->post(std::move(base));
            }
        }
        if (prefetch) {
            prefetch->post(std::move(request));
        }
    }
#endif

    // Lets go of the stroke's painter; a shared one keeps all but the stroke's pages for the next.
    void releaseDevice()
    {
#ifdef NATRON_HAVE_GPU
        if (device) {
            std::lock_guard<std::timed_mutex> lock(device->mutex);
            device->startSyncs();
            if (sharedDevice) {
                dropOwnPages();
            } else {
                device->release();
            }
        }
        device.reset();
        if (prefetch) {
            prefetch->dropDevice();
        }
        if (basePrefetch) {
            basePrefetch->dropDevice();
        }
        sharedDevice = false;
        deviceLaid = 0;
        deviceStale = false;
        pending.clear();
        synced.clear();
#endif
    }

    // Journals the pages outs write for the first time and passes them to beforeWrite.
    bool journalFirst(const Context& now,
                      const PageSource& before,
                      const std::vector<Out>& outs,
                      std::map<PageKey, Written>* added,
                      std::string* error)
    {
        std::vector<PageKey> first;
        for (const Out& out : outs) {
            if (out.laid && !written.count(out.key) && !carriedOuts.count(out.key)) {
                first.push_back(out.key);
            }
        }
        if (keepsJournal && !first.empty()) {
            std::vector<TexelPages::Snapshot> snapshots;
            if (!now.pages->snapshot(first, &snapshots, error)) {
                return false;
            }
            for (std::size_t i = 0; i < first.size(); ++i) {
                Written& entry = (*added)[first[i]];
                entry.journal = std::move(snapshots[i]);
                if (!entry.journal.page) {
                    PageData pre;
                    if (!before.read(first[i], &pre, error)) {
                        return false;
                    }
                    TexelPages::pack(pre, &entry.base);
                }
            }
        }

        return !now.beforeWrite || first.empty() || now.beforeWrite(first, error);
    }

    // From here the pages change, and a failure leaves the stroke to be laid again from its start.
    bool writeOuts(const Context& now,
                   int threads,
                   std::map<PageKey, Written>& added,
                   const std::vector<Out>& outs,
                   std::string* error)
    {
        broken = true;
        for (std::pair<const PageKey, Written>& entry : added) {
            written[entry.first] = std::move(entry.second);
        }
        std::vector<const Out*> toWrite;
        for (const Out& out : outs) {
            if (out.laid) {
                toWrite.push_back(&out);
            }
        }
        // Each write packs its page to halves, which is most of its cost.
        std::vector<std::string> writeErrors(toWrite.size());
        std::vector<std::uint8_t> writeFailed(toWrite.size(), 0);
        parallelForOnGlobalPool((int)toWrite.size(), threads, [&](int w) {
            const Out& out = *toWrite[w];
            const PageData& data = out.data ? *out.data : works.find(out.key)->second.data;
            if (!now.pages->write(out.key, data, &writeErrors[w])) {
                writeFailed[w] = 1;
            }
        });
        for (std::size_t w = 0; w < toWrite.size(); ++w) {
            if (writeFailed[w]) {
                *error = writeErrors[w];

                return false;
            }
        }
        std::vector<TexelPages::Snapshot> putBack;
        for (const Out& out : outs) {
            if (out.laid) {
                continue;
            }
            const std::map<PageKey, Written>::iterator it = written.find(out.key);
            putBack.push_back(std::move(it->second.journal));
            written.erase(it);
        }

        return putBack.empty() || now.pages->restore(putBack, error);
    }

    void finish(const Stroke& stroke,
                const std::vector<Out>& outs)
    {
        laid = walked.size();
        started = true;
        subStrokes = stroke.subStrokeCount();
        broken = false;
        if (!keepsJournal && !outs.empty()) {
            settled = true;
        }
    }

#ifdef NATRON_HAVE_GPU
    void deviceFailed(const gpu::GpuStatus& status)
    {
        backend = eBackendCpu;
        // A stroke the device cannot hold, or a sampler it cannot follow, leaves the painter sound.
        if ((status.result == DevicePaint::kTooLarge) || (status.result == kDeviceBrushResult)) {
            fallback = (status.result == DevicePaint::kTooLarge) ? kFallbackTooLarge : kFallbackBrush;
            releaseDevice();

            return;
        }
        const bool memory = (status.result == VK_ERROR_OUT_OF_DEVICE_MEMORY) || (status.result == VK_ERROR_OUT_OF_HOST_MEMORY) || status.budgetContention;
        fallback = memory ? kFallbackOutOfMemory : kFallbackDeviceError;
        // A shared painter goes too: the next stroke starts on a painter of its own.
        if (device) {
            std::lock_guard<std::timed_mutex> lock(device->mutex);
            device->release();
        }
        releaseDevice();
    }

    bool held(const Context& now) const
    {
        return now.holdOnDevice || gHoldPenUpReadback.load();
    }

    // Under device->mutex. Journals the pages another stroke left on the device, keys, from their copies
    // there: one that stroke laid on as it left it, any other as the pages hold it.
    bool journalCarried(const Context& now,
                        const PageSource& before,
                        const std::vector<PageKey>& keys,
                        const std::vector<float>& data,
                        const std::vector<std::uint8_t>& laid,
                        std::string* error)
    {
        for (std::size_t i = 0; i < keys.size(); ++i) {
            device->newer.erase(keys[i]);
            device->newerSynced.erase(keys[i]);
        }
        std::map<PageKey, Written> added;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            Written& entry = added[keys[i]];
            if (laid[i]) {
                PageData page;
                TexelSplatDevice::fromFloats(data.data() + i * (std::size_t)DevicePaint::kPageFloats, &page);
                if (!now.pages->snapshotOf(keys[i], page, &entry.journal, error)) {
                    return false;
                }
                continue;
            }
            std::vector<TexelPages::Snapshot> snapshot;
            if (!now.pages->snapshot(std::vector<PageKey>(1, keys[i]), &snapshot, error)) {
                return false;
            }
            entry.journal = std::move(snapshot[0]);
            if (!entry.journal.page) {
                PageData pre;
                if (!before.read(keys[i], &pre, error)) {
                    return false;
                }
                TexelPages::pack(pre, &entry.base);
            }
        }
        for (std::pair<const PageKey, Written>& entry : added) {
            written[entry.first] = std::move(entry.second);
        }

        return !now.beforeWrite || now.beforeWrite(keys, error);
    }

    // Lays the dabs the device does not hold yet and, unless the context holds them there, reads back
    // the pages the stroke changed, as outs.
    DeviceOutcomeEnum layDevice(const Setup& s,
                                const Context& now,
                                const Stroke& stroke,
                                std::vector<Out>* outs,
                                gpu::GpuStatus* status,
                                std::string* error)
    {
        ++device->strokesWaiting;
        std::unique_lock<std::timed_mutex> lock(device->mutex);
        device->startSyncs();
        --device->strokesWaiting;
        DevicePaint* paint = device->paint.get();
        if (!paint) {
            status->result = VK_ERROR_DEVICE_LOST;
            status->message = "the device was lost";

            return eDeviceFailed;
        }
        const bool hold = held(now);
        const DeviceTally tally(*paint, &deviceStats, hold);
        DevicePainter* const painter = device.get();
        if (now.laidOnDevice) {
            device->releasing = now.releasingDevice;
        }
        carriedOuts.clear();
        // A fresh stroke on the pages the last one left on the device starts from them as they are there.
        // Any other start reads them back first.
        const bool smear = stroke.type == eRotoStrokeTypeSmear;
        const bool resized = paint->tileSize() != s.size;
        const bool restart = resized || (device->pagesOwner != id) || deviceStale;
        bool inherit = false;
        if (restart && !device->newer.empty()) {
            inherit = !resized && (device->pagesOwner == 0) && (deviceLaid == 0) && written.empty() && (device->newerPages == now.pages);
            if (!inherit) {
                device->syncNewer();
            }
        }
        const std::function<bool()> stop = [&s, painter]() { return painter->yielding.load() || s.cancelled(); };
        paint->setStop(stop);
        struct StopGuard {
            DevicePaint* paint;
            ~StopGuard()
            {
                paint->setStop(nullptr);
                paint->setResidentRead(nullptr);
            }
        } const stopGuard { paint };
        if (now.residentBase) {
            // A page another stroke left on the device, or one this stroke wrote, no longer holds the base.
            paint->setResidentRead([this, &now, painter](const DevicePaint::PageKey& key, std::uint64_t* identity) {
                const PageKey page = TexelSplatDevice::pageKey(key);

                return !written.count(page) && !painter->newer.count(page) && now.pages->isUnwritten(page)
                    && now.residentBase(key.tile, key.plane, identity);
            });
        }
        // A failed device call that was told to stop: a cancel keeps the pages as they were, and a
        // teardown sends the stroke to the CPU. Either way the device's pages no longer follow
        // deviceLaid, so the next call lays the stroke on it afresh.
        const auto failed = [&]() {
            // The pages left by another stroke hold none of this one's dabs, as the batches that lay on
            // them are never stopped, so they are read back before the restart drops them.
            if (device->pagesOwner == id) {
                device->syncNewer();
            }
            device->pagesOwner = 0;
            if ((status->result == VK_INCOMPLETE) && s.cancelled()) {
                return eDeviceStopped;
            }
            if ((status->result == VK_INCOMPLETE) && painter->yielding.load()) {
                status->result = VK_ERROR_DEVICE_LOST;
                status->message = "the device is being shut down";
            }

            return eDeviceFailed;
        };
        *status = uploadMeshes(*device, s.index);
        if (!status->ok()) {
            return failed();
        }
        *status = paint->setCamera(TexelSplatDevice::camera(s.view, kDepthMapSize));
        if (!status->ok()) {
            return failed();
        }
        paint->setTileSize(s.size);
        if (inherit) {
            device->pagesOwner = id;
            device->newerPages = now.pages;
            pending.insert(device->newer.begin(), device->newer.end());
        } else if (restart) {
            // The pages the device drops are uploaded again from the pages, which must hold every sync.
            if (!landSyncs(now.pages, [&s]() { return s.cancelled(); }, error)) {
                device->pagesOwner = 0;
                if (!error->empty()) {
                    status->result = VK_ERROR_DEVICE_LOST;
                    status->message = *error;
                    error->clear();

                    return eDeviceFailed;
                }

                return eDeviceStopped;
            }
            paint->dropPages();
            if (prefetch) {
                prefetch->dropDevice();
            }
            if (basePrefetch) {
                basePrefetch->dropDevice();
            }
            if (device->pagesOwner != id) {
                // Another stroke's surface map may hold far more pages than this one reaches.
                if (paint->surfacePages() > kKeptSurfacePages) {
                    paint->dropSurface();
                }
            }
            device->pagesOwner = id;
            deviceLaid = 0;
            deviceStale = false;
            for (const std::pair<const PageKey, Written>& entry : written) {
                pending.insert(entry.first);
            }
        }

        const bool surface = now.footprint == eFootprintSurface;
        DevicePaint::Brush brush;
        switch (stroke.type) {
        case eRotoStrokeTypeEraser:
            brush.mode = DevicePaint::Mode::eraser;
            break;
        case eRotoStrokeTypeDodge:
            brush.mode = DevicePaint::Mode::dodge;
            break;
        case eRotoStrokeTypeBurn:
            brush.mode = DevicePaint::Mode::burn;
            break;
        case eRotoStrokeTypeReveal:
            brush.mode = !stroke.through ? DevicePaint::Mode::reveal : (stroke.throughScreen ? DevicePaint::Mode::throughPaint : DevicePaint::Mode::throughWorld);
            break;
        case eRotoStrokeTypeClone:
            brush.mode = stroke.through ? DevicePaint::Mode::throughPaint : (stroke.cloneFromBase ? DevicePaint::Mode::cloneBase : DevicePaint::Mode::clone);
            break;
        case eRotoStrokeTypeBlur:
            brush.mode = DevicePaint::Mode::blur;
            break;
        case eRotoStrokeTypeSharpen:
            brush.mode = DevicePaint::Mode::sharpen;
            break;
        case eRotoStrokeTypeSmear:
            brush.mode = DevicePaint::Mode::smear;
            break;
        default:
            brush.mode = DevicePaint::Mode::solid;
            break;
        }
        std::copy_n(stroke.sourceTransform, 9, brush.sourceTransform.begin());
        if (stroke.through) {
            ThroughImage image;
            const bool sampled = stroke.through->deviceImage(&image);
            // A projected image finds a paint-space point's surface in the device's view of the
            // stroke's own meshes and camera; it can stand in for no other.
            const bool sameView = (image.kind != ThroughImage::eKindProjected)
                || ((image.index == s.index) && (image.view == s.view.frustum) && (image.viewWidth == s.view.width) && (image.viewHeight == s.view.height));
            if (!sampled || !sameView) {
                status->result = kDeviceBrushResult;
                status->message = "the through sampler cannot be sampled on the device";

                return failed();
            }
            brush.image = TexelSplatDevice::image(image);
        }
        brush.surfaceFootprint = surface;
        brush.buildUp = stroke.buildUp;
        brush.color = { (float)stroke.color[0], (float)stroke.color[1], (float)stroke.color[2] };
        brush.channels = { stroke.channels[0], stroke.channels[1], stroke.channels[2], stroke.channels[3] };
        brush.depthBias = now.depthBias;
        brush.gutter = now.coverage != nullptr;
        brush.effectStrength = stroke.effectStrength;

        const PageSource before(now.pages, &written);
        std::string readError;
        bool readStopped = false;
        const auto readFrom = [&](const PageSource& source,
                                  std::span<const DevicePaint::PageKey> keys,
                                  float* data,
                                  std::string* message) {
            const TexelSplatDevice::ReadPage read = [&source](const PageKey& key, PageData* page, std::string* why) {
                return source.read(key, page, why);
            };
            std::string failure;
            if (TexelSplatDevice::readRows(keys, data, s.threads, [&s]() { return s.cancelled(); }, read, &failure)) {
                return true;
            }
            if (failure.empty()) {
                readStopped = true;
            } else {
                readError = failure;
                *message = failure;
            }

            return false;
        };
        const DevicePaint::ReadPages readPages = [&](std::span<const DevicePaint::PageKey> keys,
                                                     float* data,
                                                     std::string* message) {
            if (!readFrom(before, keys, data, message)) {
                return false;
            }
            if (prefetch) {
                prefetch->onDevice(keys);
            }

            return true;
        };
        if (brush.mode == DevicePaint::Mode::clone) {
            // The stroke's own pages read as they were before it, so the prefetch serves no other.
            brush.readSources = [&](std::span<const DevicePaint::PageKey> keys,
                                    float* data,
                                    std::string* message) {
                std::vector<std::uint8_t> taken;
                const std::size_t hits = prefetch ? prefetch->take(now.pages, keys, [this](const PageKey& key) { return !written.count(key); }, data, &taken, s.threads) : 0;
                std::vector<DevicePaint::PageKey> rest;
                std::vector<std::size_t> at;
                for (std::size_t i = 0; i < keys.size(); ++i) {
                    if (!hits || !taken[i]) {
                        rest.push_back(keys[i]);
                        at.push_back(i);
                    }
                }
                deviceStats.sourcePrefetchHits += hits;
                deviceStats.sourcePagesRead += rest.size();
                if (!hits) {
                    return readPages(keys, data, message);
                }
                if (!rest.empty()) {
                    std::vector<float> read(rest.size() * (std::size_t)DevicePaint::kPageFloats);
                    if (!readPages(rest, read.data(), message)) {
                        return false;
                    }
                    for (std::size_t j = 0; j < rest.size(); ++j) {
                        std::copy_n(read.data() + j * (std::size_t)DevicePaint::kPageFloats, DevicePaint::kPageFloats, data + at[j] * (std::size_t)DevicePaint::kPageFloats);
                    }
                }
                prefetch->onDevice(keys);

                return true;
            };
        }
        const PageSource base(now.base);
        brush.readBase = [&](std::span<const DevicePaint::PageKey> keys,
                             float* data,
                             std::string* message) {
            if (!readFrom(base, keys, data, message)) {
                return false;
            }
            if (basePrefetch) {
                basePrefetch->onDevice(keys);
            }

            return true;
        };
        if (now.residentBaseOfBase) {
            brush.baseResident = [&now](const DevicePaint::PageKey& key, std::uint64_t* identity) {
                return now.residentBaseOfBase(key.tile, key.plane, identity);
            };
        }

        std::vector<PageKey> readKeys;
        std::vector<DevicePaint::PageKey> readDeviceKeys;
        std::vector<float> data;
        std::vector<std::uint8_t> laid;
        DevicePaint::ReadBack readBack;
        bool readDone = false;
        std::size_t next = deviceLaid;
        ScreenBins bins;
        if (!surface && (next < walked.size())) {
            bins.build(s, dabArea(std::vector<Dab>(walked.begin() + (std::ptrdiff_t)next, walked.end())));
        }
        const int pageSize = TexelPages::kPageSize;
        while (next < walked.size()) {
            if (s.cancelled()) {
                *status = paint->flush();

                return status->ok() ? eDeviceStopped : failed();
            }
            const std::size_t end = std::min(walked.size(), next + kDeviceBatch);
            const int count = (int)(end - next);
            std::vector<DabPlan> plans(count);
            std::vector<std::vector<PageKey>> reached(count);
            parallelForOnGlobalPool(count, s.threads, [&](int i) {
                const Dab& dab = walked[next + i];
                planDab(s, dab, &bins, &plans[i]);
                for (const TriangleRef& ref : plans[i].triangles) {
                    Triangle tri;
                    UvBox clip;
                    if (!tri.init(s.index->targets()[ref.mesh], ref.triangle) || !dabClip(s, dab, plans[i], tri, &clip)) {
                        continue;
                    }
                    forEachTile(clip, s.size, [&](int tile, int x1, int y1, int x2, int y2) {
                        for (int py = y1 / pageSize; py <= (y2 - 1) / pageSize; ++py) {
                            for (int px = x1 / pageSize; px <= (x2 - 1) / pageSize; ++px) {
                                PageKey key;
                                key.tile = tile;
                                key.plane = now.plane;
                                key.px = px;
                                key.py = py;
                                reached[i].push_back(key);
                            }
                        }
                    });
                }
            });
            std::set<PageKey> pages;
            for (const std::vector<PageKey>& keys : reached) {
                pages.insert(keys.begin(), keys.end());
            }
            deviceStats.dabs += (std::uint64_t)count;
            for (int i = 0; i < count; ++i) {
                if (!plans[i].valid) {
                    ++deviceStats.dabMisses;
                } else if (reached[i].empty()) {
                    ++deviceStats.dabsWithoutPages;
                }
            }
            if (pages.empty()) {
                ++deviceStats.emptyBatches;
            }
            std::vector<DevicePaint::Dab> batch;
            batch.reserve(count);
            for (int i = 0; i < count; ++i) {
                const DabPlan& plan = plans[i];
                batch.push_back(TexelSplatDevice::dab(walked[next + i], surface, (plan.worldPerUnit > 0.) ? &plan.centre : nullptr, plan.worldPerUnit));
                if (smear) {
                    const SmearDab& smeared = walkedSmears[next + i];
                    batch.back().shift = { smeared.from.x - smeared.to.x, smeared.from.y - smeared.to.y };
                }
            }
            std::vector<DevicePaint::PageKey> keys;
            keys.reserve(pages.size());
            for (const PageKey& key : pages) {
                keys.push_back(TexelSplatDevice::pageKey(key));
            }
            std::vector<std::vector<DevicePaint::PageKey>> dabPages(count);
            for (int i = 0; i < count; ++i) {
                dabPages[i].reserve(reached[i].size());
                for (const PageKey& key : reached[i]) {
                    dabPages[i].push_back(TexelSplatDevice::pageKey(key));
                }
            }
            // Unless held, the last batch reads back every page the stroke changed in its own submit.
            std::set<PageKey> changed = pending;
            changed.insert(pages.begin(), pages.end());
            std::set<PageKey> gutterPages;
            if (brush.gutter) {
                for (const DevicePaint::PageKey& key : paint->gutterTargets(keys)) {
                    changed.insert(TexelSplatDevice::pageKey(key));
                    gutterPages.insert(TexelSplatDevice::pageKey(key));
                }
            }
            // The pages another stroke left that this batch lays on first are journalled on the device, as
            // they are there, in the batch's own submit.
            std::vector<PageKey> carriedFirst;
            for (const PageKey& key : device->newer) {
                if ((pages.count(key) || gutterPages.count(key)) && !written.count(key)) {
                    carriedFirst.push_back(key);
                }
            }
            std::vector<DevicePaint::PageKey> journalKeys;
            for (const PageKey& key : carriedFirst) {
                journalKeys.push_back(TexelSplatDevice::pageKey(key));
            }
            std::vector<float> journalData;
            std::vector<std::uint8_t> journalLaid;
            DevicePaint::Journal journal;
            journal.keys = journalKeys;
            journal.data = &journalData;
            journal.laid = &journalLaid;
            // The pages compose() reads around those painted, less those this stroke wrote, which it reads as
            // they are now rather than as they were before the stroke.
            std::vector<DevicePaint::PageKey> around;
            if (hold && now.composeAround) {
                for (const DevicePaint::PageKey& key : paint->gutterTargets(brush.gutter ? paint->gutterTargets(keys) : keys)) {
                    if (written.count(TexelSplatDevice::pageKey(key))) {
                        continue;
                    }
                    const auto windowed = now.composeWindows.find(std::make_pair(key.tile, key.plane));
                    if (windowed != now.composeWindows.end()) {
                        const std::array<int, 4>& window = windowed->second;
                        const int x = key.px * DevicePaint::kPageSize;
                        const int y = key.py * DevicePaint::kPageSize;
                        if ((x >= window[2]) || (x + DevicePaint::kPageSize <= window[0]) || (y >= window[3])
                            || (y + DevicePaint::kPageSize <= window[1])) {
                            continue;
                        }
                    }
                    around.push_back(key);
                }
            }
            const bool last = (end == walked.size()) && !hold;
            if (last) {
                readKeys.assign(changed.begin(), changed.end());
                readDeviceKeys.clear();
                for (const PageKey& key : readKeys) {
                    readDeviceKeys.push_back(TexelSplatDevice::pageKey(key));
                }
                readBack.keys = readDeviceKeys;
                readBack.data = &data;
                readBack.laid = &laid;
            }
            // Once submitted, a stopped batch's dabs still land on the pages it journals, which then hold
            // neither stroke's paint as it was; only a teardown, which loses them anyway, stops it.
            if (!carriedFirst.empty()) {
                paint->setStop([painter]() { return painter->yielding.load(); });
            }
            // Deferred, a held batch goes in the submit of laidOnDevice's compose, or of the next batch.
            *status = paint->layDabs(brush, batch, keys, readPages, dabPages, last ? &readBack : nullptr, around,
                                     carriedFirst.empty() ? nullptr : &journal, bool(now.laidOnDevice));
            paint->setStop(stop);
            if (!readError.empty() || readStopped) {
                if (gpu::GpuStatus flushed = paint->flush(); !flushed.ok()) {
                    *status = flushed;

                    return failed();
                }
                if (!readError.empty()) {
                    *error = readError;
                }

                return eDeviceStopped;
            }
            if (!status->ok()) {
                return failed();
            }
            if (!carriedFirst.empty() && !journalCarried(now, before, carriedFirst, journalData, journalLaid, error)) {
                device->syncNewer();
                device->pagesOwner = 0;

                return eDeviceStopped;
            }
            pending.swap(changed);
            deviceLaid = end;
            next = end;
            readDone = last;
        }
        // No batch is left deferred past the lock, so that its failure comes back to this stroke.
        if (s.cancelled()) {
            *status = paint->flush();

            return status->ok() ? eDeviceStopped : failed();
        }
        if (now.laidOnDevice) {
            now.laidOnDevice(*paint);
            *status = paint->flush();
            if (!status->ok()) {
                return failed();
            }
        }
        if (hold) {
            return eDeviceLaid;
        }
        // The pages left by another stroke that this one never laid on are written without a journal.
        carriedOuts.swap(device->newer);
        device->newer.clear();
        device->newerPages = nullptr;

        if (!readDone) {
            readKeys.assign(pending.begin(), pending.end());
            readDeviceKeys.clear();
            for (const PageKey& key : readKeys) {
                readDeviceKeys.push_back(TexelSplatDevice::pageKey(key));
            }
            *status = paint->readPages(readDeviceKeys, data, laid);
            if (!status->ok()) {
                return failed();
            }
        }
        const std::vector<PageKey>& keys = readKeys;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            Out out;
            out.key = keys[i];
            if (laid[i]) {
                out.laid = true;
                out.data.reset(new PageData);
                TexelSplatDevice::fromFloats(data.data() + i * (std::size_t)DevicePaint::kPageFloats, out.data.get());
            } else if (!written.count(keys[i])) {
                continue;
            }
            outs->push_back(std::move(out));
        }

        return eDeviceLaid;
    } // layDevice

    DeviceOutcomeEnum layOnDevice(const Setup& s,
                                  const Context& now,
                                  const Stroke& stroke,
                                  gpu::GpuStatus* status,
                                  std::string* error)
    {
        const std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
        const std::uint64_t waitedBefore = deviceStats.submitWaitNs;
        const std::uint64_t decodesBefore = TexelPages::bandDecodeCount();
        // Ahead of this paint()'s dabs, which read their own sources before the prefetch could.
        postPrefetch(s, now, stroke, deviceLaid, false);
        std::vector<Out> outs;
        const DeviceOutcomeEnum outcome = layDevice(s, now, stroke, &outs, status, error);
        if (prefetch) {
            if (outcome != eDeviceLaid) {
                prefetch->abandon();
            }
            deviceStats.sourcePagesPrefetched = prefetch->prefetched();
        }
        if (basePrefetch && (outcome != eDeviceLaid)) {
            basePrefetch->abandon();
        }
        const std::uint64_t elapsed = (std::uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count();
        const std::uint64_t waited = deviceStats.submitWaitNs - waitedBefore;
        deviceNs += elapsed;
        deviceStats.hostNs += (elapsed > waited) ? (elapsed - waited) : 0;
        deviceStats.bandDecodes += TexelPages::bandDecodeCount() - decodesBefore;
        if (outcome != eDeviceLaid) {
            return outcome;
        }
        ++deviceStats.lays;
        if (!held(now)) {
            if (!landSyncs(now.pages, [&s]() { return s.cancelled(); }, error)) {
                return eDeviceStopped;
            }
            const PageSource before(now.pages, &written);
            std::map<PageKey, Written> added;
            if (!journalFirst(now, before, outs, &added, error) || !writeOuts(now, s.threads, added, outs, error)) {
                return eDeviceStopped;
            }
            pending.clear();
            carriedOuts.clear();
        }
        finish(stroke, outs);
        if (settled) {
            releaseDevice();
        }

        return eDeviceLaid;
    }
#endif // NATRON_HAVE_GPU

    bool keepsJournal;
    // Whether context and settings hold what the stroke was laid with.
    bool started = false;
    // Whether a failure left the pages between two updates, so that the stroke must be laid again.
    bool broken = false;
    // How many sub-strokes the stroke had when it was last laid.
    std::size_t subStrokes = 0;
    // Whether takeJournal() has been called, or a stroke with no journal was written.
    bool settled = false;
    int restarts = 0;
    Context context;
    Stroke settings;
    // One sub-stroke of walked, whose dabs end at dabEnd, and the distance to its next one.
    struct SubWalk {
        std::shared_ptr<const RotoStrokeDabs::StrokePoints> points;
        std::size_t dabEnd = 0;
        double carry = 0.;
    };
    std::vector<SubWalk> subWalks;
    // The brush subWalks were worked out with.
    RotoStrokeType walkType = eRotoStrokeTypeSolid;
    RotoStrokeDabs::BrushParams walkBrush;
    bool walkBuildUp = false;
    double walkOpacity = 0.;
    // The dabs of the whole stroke as paint() was last given it, kept through clear(); for a smear,
    // also the smears they are laid for.
    std::vector<Dab> walked;
    std::vector<SmearDab> walkedSmears;
    std::uint64_t dabsWalked = 0;
    // How many of walked are laid, and whether one of those is no longer what was laid.
    std::size_t laid = 0;
    bool laidStale = false;
    // What the brush laid on each page it touched, the gutter aside.
    Works works;
    std::map<PageKey, Grown> grown;
    /*
     * written holds an empty entry for each page whose journal one of these takes, so that nothing
     * journals it again, until resolveJournals() fills it. Each with the sync that takes it.
     */
    std::vector<std::pair<std::shared_ptr<DeferredJournal>, std::weak_ptr<PageSync>>> deferred;
    std::map<PageKey, Written> written;
    // The pages another stroke left on the device that this one reads back without having laid on them.
    std::set<PageKey> carriedOuts;
    VisibilityCache visibility;
    BackendEnum backend = eBackendNone;
    std::string fallback;
    // Tells the stroke's pages on a shared painter from another stroke's.
    const std::uint64_t id;
    std::uint64_t deviceNs = 0;
    DeviceStats deviceStats;
#ifdef NATRON_HAVE_GPU
    std::shared_ptr<DevicePainter> device;
    // Whether device is a DeviceCache's, which outlives the stroke.
    bool sharedDevice = false;
    // How many of walked the device laid since its pages were last dropped, ahead of laid after a cancel,
    // and whether one of those is no longer what it laid.
    std::size_t deviceLaid = 0;
    bool deviceStale = false;
    // The pages the device changed that the pages have not taken yet.
    std::set<PageKey> pending;
    // The pages syncHeld() handed to a PageSync since the device's pages were last dropped.
    std::set<PageKey> synced;
    // Set while a Clone stroke on the GPU copies from the paint.
    std::unique_ptr<SourcePrefetch> prefetch;
    // Set while a stroke on the GPU reads the base.
    std::unique_ptr<SourcePrefetch> basePrefetch;
#endif
};

LiveStroke::LiveStroke(bool keepsJournal)
    : _imp(new Implementation(keepsJournal))
{
}

LiveStroke::~LiveStroke()
{
}

bool
LiveStroke::paint(const Context& context,
                  const Stroke& stroke,
                  std::string* error)
{
    error->clear();
    Implementation& st = *_imp;
    if (st.settled) {
        return fail(error, "A settled stroke cannot be laid again.");
    }
    if (!context.index || !context.pages) {
        return fail(error, "Texel painting needs a mesh index and pages to paint.");
    }
    Setup s;
    s.context = &context;
    s.index = context.index;
    s.size = context.pages->tileSize();
    s.threads = threadCount(context.threads);
    if (!s.view.init(context.camera, error)) {
        return false;
    }
    if (context.coverage && (context.coverage->tileSize() != s.size)) {
        return fail(error, "The texel coverage is not at the painted tiles' resolution.");
    }
#ifdef NATRON_HAVE_GPU
    if (!st.prefetch && Implementation::clonesPaint(context, stroke)) {
        st.prefetch.reset(new SourcePrefetch);
    }
    if (!st.basePrefetch && Implementation::readsBase(context, stroke)) {
        st.basePrefetch.reset(new SourcePrefetch);
    }
    // context.index may change or go once this returns.
    struct IndexWindow {
        SourcePrefetch* prefetch;
        ~IndexWindow()
        {
            if (prefetch) {
                prefetch->close();
            }
        }
    } const window { st.prefetch.get() }, baseWindow { st.basePrefetch.get() };
    if (st.prefetch) {
        st.prefetch->open(context.index);
    }
    if (st.basePrefetch) {
        st.basePrefetch->open(context.index);
    }
#endif

    const bool smear = stroke.type == eRotoStrokeTypeSmear;
    st.walk(stroke);
    bool restart = st.broken;
    if (st.started && !restart) {
        restart = !sameContext(st.context, context) || !sameSettings(st.settings, stroke) || st.laidStale;
    }
    if (restart) {
        if (!st.putBack(error)) {
            st.broken = true;

            return false;
        }
        st.clear();
        ++st.restarts;
    }
    if (st.backend == eBackendNone) {
        st.chooseBackend(context, stroke);
    } else if ((st.backend == eBackendGpu) && !layableOnDevice(stroke)) {
        st.releaseDevice();
        st.backend = eBackendCpu;
        st.fallback = kFallbackBrush;
    }
    // A carried stroke keeps no visibility from its earlier sub-strokes: the cache would otherwise
    // grow by every page ever touched, and a later sub-stroke seldom revisits those texels.
    if (!st.started || (stroke.subStrokeCount() != st.subStrokes)) {
        st.visibility.clear();
    }
    if (!st.started) {
        st.start(context, stroke);
    }

#ifdef NATRON_HAVE_GPU
    if (st.backend == eBackendGpu) {
        gpu::GpuStatus status;
        const DeviceOutcomeEnum outcome = st.layOnDevice(s, context, stroke, &status, error);
        if (outcome != eDeviceFailed) {
            return outcome == eDeviceLaid;
        }
        // The CPU lays the whole stroke again over the pages as they were before it.
        st.deviceFailed(status);
        if (!st.putBack(error)) {
            st.broken = true;

            return false;
        }
        st.clear();
        st.start(context, stroke);
    }
#endif

    if (!landSyncs(context.pages, context.cancelled, error) || !st.resolveJournals(context.cancelled, error)) {
        return false;
    }
    s.visibility = &st.visibility;
    const PageSource before(context.pages, &st.written);
    Works changed;
    if (smear && (st.walkedSmears.size() > st.laid)) {
        if (!laySmear(s, stroke, before, st.works, std::vector<SmearDab>(st.walkedSmears.begin() + (std::ptrdiff_t)st.laid, st.walkedSmears.end()), &changed, error)) {
            return false;
        }
    } else if (!smear && (st.walked.size() > st.laid)) {
        if (!layMasked(s, stroke, before, st.works, std::vector<Dab>(st.walked.begin() + (std::ptrdiff_t)st.laid, st.walked.end()), &changed, error)) {
            return false;
        }
    }
    std::set<PageKey> dirty;
    for (const std::pair<const PageKey, PageWork>& entry : changed) {
        dirty.insert(entry.first);
    }
    const std::function<const PageWork*(const PageKey&)> laidOn = [&changed, &st](const PageKey& key) -> const PageWork* {
        Works::const_iterator it = changed.find(key);
        if (it != changed.end()) {
            return &it->second;
        }
        it = st.works.find(key);

        return (it != st.works.end()) ? &it->second : nullptr;
    };
    std::map<PageKey, Grown> grown;
    std::set<PageKey> keys = dirty;
    if (context.coverage && !dirty.empty()) {
        const std::vector<PageKey> targets = gutterTargets(*context.pages, dirty);
        std::vector<Grown> found = gutterOf(s, laidOn, targets);
        for (std::size_t t = 0; t < targets.size(); ++t) {
            grown[targets[t]] = std::move(found[t]);
            keys.insert(targets[t]);
        }
    }
    if (s.cancelled()) {
        return false;
    }

    std::vector<Out> outs;
    for (const PageKey& key : keys) {
        const PageWork* work = laidOn(key);
        std::map<PageKey, Grown>::const_iterator fresh = grown.find(key);
        const Grown* g = nullptr;
        if (fresh != grown.end()) {
            g = &fresh->second;
        } else {
            const std::map<PageKey, Grown>::const_iterator kept = st.grown.find(key);
            g = (kept != st.grown.end()) ? &kept->second : nullptr;
        }
        const bool brushed = work && (std::find(work->laid.begin(), work->laid.end(), 1) != work->laid.end());
        const bool gutter = g && !g->empty();
        Out out;
        out.key = key;
        if (!brushed && !gutter) {
            if (st.written.count(key)) {
                outs.push_back(std::move(out));
            }
            continue;
        }
        out.laid = true;
        if (work && !gutter) {
            outs.push_back(std::move(out));
            continue;
        }
        out.data.reset(new PageData);
        if (work) {
            *out.data = work->data;
        } else if (!before.read(key, out.data.get(), error)) {
            return false;
        }
        for (const std::pair<int, std::array<float, 5>>& texel : *g) {
            std::copy_n(texel.second.data(), 4, out.data->rgba.data() + (std::size_t)texel.first * 4);
            out.data->touched[texel.first] = texel.second[4];
        }
        outs.push_back(std::move(out));
    }

    // The pages written for the first time are journalled, and kept as they were for what reads under the stroke.
    std::map<PageKey, Written> added;
    if (!st.journalFirst(context, before, outs, &added, error)) {
        return false;
    }
    st.broken = true;
    for (std::pair<const PageKey, PageWork>& entry : changed) {
        st.works[entry.first] = std::move(entry.second);
    }
    for (std::pair<const PageKey, Grown>& entry : grown) {
        if (entry.second.empty()) {
            st.grown.erase(entry.first);
        } else {
            st.grown[entry.first] = std::move(entry.second);
        }
    }
    if (!st.writeOuts(context, s.threads, added, outs, error)) {
        return false;
    }
    st.finish(stroke, outs);

    return true;
} // LiveStroke::paint

std::vector<TexelPages::Snapshot>
LiveStroke::takeJournal(std::string* incomplete)
{
    Implementation& st = *_imp;
#ifdef NATRON_HAVE_GPU
    st.prefetch.reset();
    st.basePrefetch.reset();
#endif
    std::vector<TexelPages::Snapshot> journal;
    std::string resolveError;
    const bool resolved = st.resolveJournals(nullptr, &resolveError);
    if (incomplete) {
        *incomplete = resolved ? std::string() : (resolveError.empty() ? std::string("unknown error") : resolveError);
    }

    for (std::pair<const PageKey, Written>& entry : st.written) {
        journal.push_back(std::move(entry.second.journal));
    }
#ifdef NATRON_HAVE_GPU
    // A stroke still held on the device: the pages hold every page it changed as it was before it, but
    // those another stroke left there, and a DeviceCache's device keeps what it laid for the next stroke.
    if (st.device && (!st.pending.empty() || !st.synced.empty())) {
        std::lock_guard<std::timed_mutex> lock(st.device->mutex);
        st.device->startSyncs();
        DevicePainter& painter = *st.device;
        if (painter.paint && (painter.pagesOwner == st.id)) {
            std::vector<PageKey> unwritten;
            for (const PageKey& key : st.pending) {
                if (!st.written.count(key) && !painter.newer.count(key)) {
                    unwritten.push_back(key);
                }
            }
            std::vector<TexelPages::Snapshot> snapshots;
            std::string error;
            if (st.keepsJournal && st.context.pages->snapshot(unwritten, &snapshots, &error)) {
                for (TexelPages::Snapshot& snapshot : snapshots) {
                    journal.push_back(std::move(snapshot));
                }
            }
            painter.newer.insert(st.pending.begin(), st.pending.end());
            painter.newer.insert(st.synced.begin(), st.synced.end());
            for (const PageKey& key : st.synced) {
                if (!st.pending.count(key)) {
                    painter.newerSynced.insert(key);
                }
            }
            for (const PageKey& key : st.pending) {
                painter.newerSynced.erase(key);
            }
            painter.newerPages = st.context.pages;
            if (!st.sharedDevice || !painter.paint->carryPages().ok()) {
                painter.syncNewer();
            }
            painter.pagesOwner = 0;
        }
        st.pending.clear();
        st.synced.clear();
    }
#endif
    st.clear();
    st.subWalks.clear();
    st.walked.clear();
    st.walkedSmears.clear();
    st.releaseDevice();
    st.settled = true;

    return journal;
}

PageSyncPtr
LiveStroke::syncHeld()
{
    PageSyncPtr nothing(new PageSync);
    nothing->_imp->state = 1;
#ifdef NATRON_HAVE_GPU
    Implementation& st = *_imp;
    if (!st.device || st.pending.empty() || !st.context.pages) {
        return nothing;
    }
    std::lock_guard<std::timed_mutex> lock(st.device->mutex);
    st.device->startSyncs();
    DevicePainter& painter = *st.device;
    if (!painter.paint || (painter.pagesOwner != st.id)) {
        return PageSyncPtr();
    }
    std::string error;
    // The earlier syncs' journals are left to them rather than landed here, which would wait on the
    // pen-up's path for their copy off the device.
    // Those another stroke left on the device are not this one's to journal, as takeJournal() leaves them.
    std::shared_ptr<DeferredJournal> deferred;
    if (st.keepsJournal) {
        deferred = std::make_shared<DeferredJournal>();
        deferred->pages = st.context.pages;
        for (const PageKey& key : st.pending) {
            if (!st.written.count(key) && !painter.newer.count(key) && !st.carriedOuts.count(key)) {
                deferred->keys.push_back(key);
            }
        }
        if (deferred->keys.empty()) {
            deferred.reset();
        }
    }
    if (deferred && st.context.beforeWrite && !st.context.beforeWrite(deferred->keys, &error)) {
        return PageSyncPtr();
    }
    PageSyncPtr sync(new PageSync);
    PageSync::Implementation& out = *sync->_imp;
    out.keys.assign(st.pending.begin(), st.pending.end());
    out.pages = st.context.pages;
    out.deferred = deferred;
    std::vector<DevicePaint::PageKey> deviceKeys;
    deviceKeys.reserve(out.keys.size());
    for (const PageKey& key : out.keys) {
        deviceKeys.push_back(TexelSplatDevice::pageKey(key));
    }
    std::set<PageKey> unresolved;
    for (const std::pair<std::shared_ptr<DeferredJournal>, std::weak_ptr<PageSync>>& entry : st.deferred) {
        bool holds = false;
        for (const PageKey& key : entry.first->keys) {
            if (st.pending.count(key)) {
                unresolved.insert(key);
                holds = true;
            }
        }
        if (holds) {
            out.earlier.push_back(entry.first);
        }
    }
    for (const PageKey& key : out.keys) {
        const std::map<PageKey, Written>::const_iterator written = st.written.find(key);
        if ((written != st.written.end()) && !unresolved.count(key)) {
            out.journals[key] = written->second.journal;
        }
    }
    if (deferred) {
        // Held empty, so that the stroke going on journals none of them again.
        for (const PageKey& key : deferred->keys) {
            st.written[key] = Written();
        }
        st.deferred.emplace_back(deferred, sync);
    }
    // The painter starts the copy as the sync lands, or before anything changes the pages on it.
    out.start = std::make_shared<SyncStart>();
    out.start->keys.swap(deviceKeys);
    out.painter = st.device;
    painter.unstarted.push_back(out.start);
    out.hold = painter.hold;
    {
        std::lock_guard<std::mutex> syncs(gSyncsMutex);
        std::weak_ptr<PageSync>& latest = gLatestSyncs[out.pages];
        out.before = latest.lock();
        latest = sync;
    }
    st.synced.insert(st.pending.begin(), st.pending.end());
    st.pending.clear();

    return sync;
#else
    return nothing;
#endif
}

void
LiveStroke::prefetch(const Context& context,
                     const Stroke& stroke)
{
#ifdef NATRON_HAVE_GPU
    Implementation& st = *_imp;
    const bool clones = Implementation::clonesPaint(context, stroke);
    const bool fillsBase = Implementation::readsBase(context, stroke);
    if (st.settled || !context.index || !context.pages || (!clones && !fillsBase)) {
        return;
    }
    Setup s;
    s.context = &context;
    s.index = context.index;
    s.size = context.pages->tileSize();
    std::string error;
    if (!s.view.init(context.camera, &error)) {
        return;
    }
    st.walk(stroke);
    if (clones && !st.prefetch) {
        st.prefetch.reset(new SourcePrefetch);
    }
    if (fillsBase && !st.basePrefetch) {
        st.basePrefetch.reset(new SourcePrefetch);
    }
    for (SourcePrefetch* prefetch : { st.prefetch.get(), st.basePrefetch.get() }) {
        if (prefetch) {
            prefetch->open(context.index);
        }
    }
    st.postPrefetch(s, context, stroke, st.laid, true);
#else
    (void)context;
    (void)stroke;
#endif
}

bool
LiveStroke::awaitPrefetchForTests(int timeoutMs)
{
#ifdef NATRON_HAVE_GPU
    return (!_imp->prefetch || _imp->prefetch->awaitIdle(timeoutMs)) && (!_imp->basePrefetch || _imp->basePrefetch->awaitIdle(timeoutMs));
#else
    (void)timeoutMs;

    return true;
#endif
}

void
LiveStroke::holdPenUpReadbackForTests(bool hold)
{
#ifdef NATRON_HAVE_GPU
    gHoldPenUpReadback.store(hold);
#else
    (void)hold;
#endif
}

int
LiveStroke::restarts() const
{
    return _imp->restarts;
}

std::size_t
LiveStroke::dabCount() const
{
    return _imp->laid;
}

std::uint64_t
LiveStroke::dabsWalked() const
{
    return _imp->dabsWalked;
}

std::uint64_t
LiveStroke::visibilityTests() const
{
    return _imp->visibility.tests;
}

std::uint64_t
LiveStroke::visibilityReused() const
{
    return _imp->visibility.reused;
}

std::size_t
LiveStroke::visibilityPages() const
{
    return _imp->visibility.pageCount();
}

BackendEnum
LiveStroke::backend() const
{
    return _imp->backend;
}

const std::string&
LiveStroke::fallbackReason() const
{
    return _imp->fallback;
}

std::uint64_t
LiveStroke::deviceNs() const
{
    return _imp->deviceNs;
}

const DeviceStats&
LiveStroke::deviceStats() const
{
    return _imp->deviceStats;
}

bool
paint(const Context& context,
      const Stroke& stroke,
      std::string* error)
{
    LiveStroke live(false);

    return live.paint(context, stroke, error);
}
} // namespace TexelSplat

NATRON_NAMESPACE_EXIT
