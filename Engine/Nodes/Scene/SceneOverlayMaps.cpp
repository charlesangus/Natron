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

#include "SceneOverlayMaps.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>

#include <QThreadPool>

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Hash64.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace SceneOverlayMaps {
namespace {
    using OverlayPointMap::PreparedSurfaceLeg;
    using OverlayPointMap::PreparedSurfacePath;
    using OverlayPointMap::PreparedViewLeg;
    using OverlayPointMap::Result;
    using OverlayPointMap::SurfacePoint;
    using OverlayPointMap::SurfaceRay;

    const double kInfinity = std::numeric_limits<double>::infinity();

    PXR_NS::GfVec3d
    positionOf(const SurfacePoint& p)
    {
        return PXR_NS::GfVec3d(p.x, p.y, p.z);
    }

    SurfacePoint
    surfacePointOf(const PXR_NS::GfVec3d& position,
                   int triangle,
                   const PXR_NS::GfVec2d& barycentrics)
    {
        SurfacePoint p;
        p.x = position[0];
        p.y = position[1];
        p.z = position[2];
        p.triangle = triangle;
        p.u = barycentrics[0];
        p.v = barycentrics[1];

        return p;
    }

    PXR_NS::GfVec4d
    homogeneous(const PXR_NS::GfMatrix4d& m,
                const PXR_NS::GfVec3d& p)
    {
        return PXR_NS::GfVec4d(p[0], p[1], p[2], 1.) * m;
    }

    // The world point at frame position f and depth z of the projection m, which inverse undoes.
    bool
    unproject(const PXR_NS::GfMatrix4d& inverse,
              const PXR_NS::GfVec2d& f,
              double z,
              PXR_NS::GfVec3d* out)
    {
        const PXR_NS::GfVec4d h = PXR_NS::GfVec4d(f[0], f[1], z, 1.) * inverse;
        if (!std::isfinite(h[3]) || (std::fabs(h[3]) < 1e-300)) {
            return false;
        }
        *out = PXR_NS::GfVec3d(h[0] / h[3], h[1] / h[3], h[2] / h[3]);

        return std::isfinite((*out)[0]) && std::isfinite((*out)[1]) && std::isfinite((*out)[2]);
    }

    /**
     * A camera's origin as SceneProjectionCameras gives it (w 1 for a perspective camera's
     * position, 0 for an orthographic one's back direction), with a perspective position taken
     * again from inverse, the inverse of its world-to-frame projection. The given one is single
     * precision, and a ray from it through a point on an edge of the frame misses the surface the
     * frame exactly covers.
     **/
    PXR_NS::GfVec4d
    preciseOrigin(const PXR_NS::GfMatrix4d& inverse,
                  const PXR_NS::GfVec4f& origin)
    {
        const PXR_NS::GfVec4d given(origin[0], origin[1], origin[2], origin[3]);
        if (origin[3] == 0.f) {
            return given;
        }
        // The camera's position is the one point its projection sends to w = 0 with x = y = 0.
        const PXR_NS::GfVec4d h = PXR_NS::GfVec4d(0., 0., 1., 0.) * inverse;
        if (!std::isfinite(h[3]) || (std::fabs(h[3]) < 1e-300)) {
            return given;
        }
        const PXR_NS::GfVec4d eye(h[0] / h[3], h[1] / h[3], h[2] / h[3], 1.);
        const PXR_NS::GfVec3d delta(eye[0] - given[0], eye[1] - given[1], eye[2] - given[2]);
        const double scale = 1. + PXR_NS::GfVec3d(given[0], given[1], given[2]).GetLength();
        if (!std::isfinite(eye[0]) || !std::isfinite(eye[1]) || !std::isfinite(eye[2]) || (delta.GetLength() > 1e-4 * scale)) {
            return given;
        }

        return eye;
    }

    PXR_NS::GfVec2d
    frameOf(const RectD& format,
            const Point& p)
    {
        return PXR_NS::GfVec2d((p.x - format.x1) / format.width(), (p.y - format.y1) / format.height());
    }

    Point
    canonicalOf(const RectD& format,
                const PXR_NS::GfVec2d& f)
    {
        Point p;
        p.x = format.x1 + f[0] * format.width();
        p.y = format.y1 + f[1] * format.height();

        return p;
    }

    bool
    inUnitSquare(const PXR_NS::GfVec2d& f)
    {
        return (f[0] >= 0.) && (f[0] <= 1.) && (f[1] >= 0.) && (f[1] <= 1.);
    }

    // Hits at one point, as on an edge two triangles share, count once.
    bool
    samePoint(const PXR_NS::GfVec3d& a,
              const PXR_NS::GfVec3d& b)
    {
        return (a - b).GetLength() <= 1e-9 * (1. + a.GetLength());
    }

    struct LineHit {
        SceneTriangleBvh::Hit hit;
        double t;
        bool facing;
    };

    // Every hit along dir from origin, or along the whole line with the hits behind origin first,
    // in order along dir. facing is a hit's side relative to dir.
    std::vector<LineHit>
    hitsAlong(const SceneTriangleBvh& bvh,
              const PXR_NS::GfVec3d& origin,
              const PXR_NS::GfVec3d& dir,
              bool line)
    {
        std::vector<LineHit> hits;
        if (line) {
            const std::vector<SceneTriangleBvh::Hit> behind = bvh.intersect(origin, -dir, kInfinity, SceneTriangleBvh::eCullNone);
            for (std::vector<SceneTriangleBvh::Hit>::const_reverse_iterator it = behind.rbegin(); it != behind.rend(); ++it) {
                hits.push_back(LineHit { *it, -it->t, !it->frontFacing });
            }
        }
        for (const SceneTriangleBvh::Hit& hit : bvh.intersect(origin, dir, kInfinity, SceneTriangleBvh::eCullNone)) {
            hits.push_back(LineHit { hit, hit.t, hit.frontFacing });
        }

        return hits;
    }

    class ProjectionLeg
        : public PreparedSurfaceLeg {
    public:
        ProjectionLeg(const SceneOverlayBinding& binding,
                      const PXR_NS::GfMatrix4d& inverse,
                      const RectD& format,
                      const SceneTriangleBvhConstPtr& bvh)
            : _worldToProjector(binding.worldToProjector)
            , _inverse(inverse)
            , _origin(preciseOrigin(inverse, binding.projectorOrigin))
            , _format(format)
            , _crop(binding.crop)
            , _clip(binding.clipNearFar)
            , _projectOn(binding.projectOn)
            , _bvh(bvh)
        {
        }

        virtual Result toSurface(const Point& in,
                                 std::vector<SurfacePoint>* out) const OVERRIDE FINAL
        {
            out->clear();
            const PXR_NS::GfVec2d f = frameOf(_format, in);
            if (!std::isfinite(f[0]) || !std::isfinite(f[1]) || (_crop && !inUnitSquare(f))) {
                return OverlayPointMap::eUnmappable;
            }
            PXR_NS::GfVec3d origin;
            PXR_NS::GfVec3d dir;
            if (!rayThrough(f, &origin, &dir)) {
                return OverlayPointMap::eUnmappable;
            }
            for (const LineHit& hit : hitsAlong(*_bvh, origin, dir, !perspective())) {
                if (!shows(hit.hit.position, hit.facing)) {
                    continue;
                }
                if (!out->empty() && samePoint(positionOf(out->back()), hit.hit.position)) {
                    continue;
                }
                out->push_back(surfacePointOf(hit.hit.position, hit.hit.triangle, hit.hit.barycentrics));
            }

            return out->empty() ? OverlayPointMap::eUnmappable : OverlayPointMap::eMapped;
        }

        virtual Result fromSurface(const SurfacePoint& in,
                                   Point* out) const OVERRIDE FINAL
        {
            PXR_NS::GfVec2d f;
            if (!frameAt(positionOf(in), &f) || (_crop && !inUnitSquare(f))) {
                return OverlayPointMap::eUnmappable;
            }
            *out = canonicalOf(_format, f);

            return OverlayPointMap::eMapped;
        }

        virtual Result pick(const SurfaceRay& ray,
                            SurfacePoint* out) const OVERRIDE FINAL
        {
            const PXR_NS::GfVec3d origin(ray.origin[0], ray.origin[1], ray.origin[2]);
            const PXR_NS::GfVec3d dir(ray.dir[0], ray.dir[1], ray.dir[2]);
            for (const LineHit& hit : hitsAlong(*_bvh, origin, dir, ray.line)) {
                const SurfacePoint candidate = surfacePointOf(hit.hit.position, hit.hit.triangle, hit.hit.barycentrics);
                Point image;
                if (!OverlayPointMap::isUsable(fromSurface(candidate, &image))) {
                    continue;
                }
                // Shown there only when the projector's ray through it reaches it on a side the
                // projection takes.
                std::vector<SurfacePoint> shown;
                (void)toSurface(image, &shown);
                for (const SurfacePoint& s : shown) {
                    if ((s.triangle == candidate.triangle) || samePoint(positionOf(s), hit.hit.position)) {
                        *out = candidate;

                        return OverlayPointMap::eMapped;
                    }
                }
            }

            return OverlayPointMap::eUnmappable;
        }

    private:
        bool perspective() const
        {
            return _origin[3] != 0.;
        }

        bool frameAt(const PXR_NS::GfVec3d& p,
                     PXR_NS::GfVec2d* f) const
        {
            const PXR_NS::GfVec4d c = homogeneous(_worldToProjector, p);
            if (!(c[3] > 0.)) {
                return false;
            }
            if (_clip && ((c[2] / c[3] < -1.) || (c[2] / c[3] > 1.))) {
                return false;
            }
            *f = PXR_NS::GfVec2d(c[0] / c[3], c[1] / c[3]);

            return std::isfinite((*f)[0]) && std::isfinite((*f)[1]);
        }

        // The projector's ray through frame position f, pointing away from the projector.
        bool rayThrough(const PXR_NS::GfVec2d& f,
                        PXR_NS::GfVec3d* origin,
                        PXR_NS::GfVec3d* dir) const
        {
            PXR_NS::GfVec3d a;
            if (!unproject(_inverse, f, 0., &a)) {
                return false;
            }
            const PXR_NS::GfVec3d back(_origin[0], _origin[1], _origin[2]);
            if (perspective()) {
                *origin = back / _origin[3];
                *dir = a - *origin;
            } else {
                *origin = a;
                *dir = -back;
            }

            return dir->GetLength() > 0.;
        }

        bool shows(const PXR_NS::GfVec3d& p,
                   bool facing) const
        {
            PXR_NS::GfVec2d f;
            if (!frameAt(p, &f)) {
                return false;
            }
            if ((_projectOn == 1) && !facing) {
                return false;
            }

            return (_projectOn != 2) || !facing;
        }

        const PXR_NS::GfMatrix4d _worldToProjector;
        const PXR_NS::GfMatrix4d _inverse;
        const PXR_NS::GfVec4d _origin;
        const RectD _format;
        const bool _crop;
        const bool _clip;
        const int _projectOn;
        const SceneTriangleBvhConstPtr _bvh;
    };

    class UvLeg
        : public PreparedSurfaceLeg {
    public:
        UvLeg(const RectD& format,
              const SceneTriangleBvhConstPtr& bvh)
            : _format(format)
            , _bvh(bvh)
        {
        }

        virtual Result toSurface(const Point& in,
                                 std::vector<SurfacePoint>* out) const OVERRIDE FINAL
        {
            out->clear();
            const PXR_NS::GfVec2d uv = frameOf(_format, in);
            if (!std::isfinite(uv[0]) || !std::isfinite(uv[1])) {
                return OverlayPointMap::eUnmappable;
            }
            for (const SceneTriangleBvh::UvHit& hit : _bvh->pointInUv(uv)) {
                bool seen = false;
                for (const SurfacePoint& p : *out) {
                    seen = seen || samePoint(positionOf(p), hit.position);
                }
                if (!seen) {
                    out->push_back(surfacePointOf(hit.position, hit.triangle, hit.barycentrics));
                }
            }

            return out->empty() ? OverlayPointMap::eUnmappable : OverlayPointMap::eMapped;
        }

        virtual Result fromSurface(const SurfacePoint& in,
                                   Point* out) const OVERRIDE FINAL
        {
            if (in.triangle < 0) {
                return OverlayPointMap::eUnmappable;
            }
            *out = canonicalOf(_format, _bvh->getUv(in.triangle, PXR_NS::GfVec2d(in.u, in.v)));

            return (std::isfinite(out->x) && std::isfinite(out->y)) ? OverlayPointMap::eMapped : OverlayPointMap::eUnmappable;
        }

        virtual Result pick(const SurfaceRay& ray,
                            SurfacePoint* out) const OVERRIDE FINAL
        {
            const PXR_NS::GfVec3d origin(ray.origin[0], ray.origin[1], ray.origin[2]);
            const PXR_NS::GfVec3d dir(ray.dir[0], ray.dir[1], ray.dir[2]);
            const std::vector<LineHit> hits = hitsAlong(*_bvh, origin, dir, ray.line);
            if (hits.empty()) {
                return OverlayPointMap::eUnmappable;
            }
            *out = surfacePointOf(hits.front().hit.position, hits.front().hit.triangle, hits.front().hit.barycentrics);

            return OverlayPointMap::eMapped;
        }

        virtual bool firstIsNearest() const OVERRIDE FINAL
        {
            return false;
        }

    private:
        const RectD _format;
        const SceneTriangleBvhConstPtr _bvh;
    };

    class RenderLeg
        : public PreparedViewLeg {
    public:
        RenderLeg(const SceneRenderCamera& camera,
                  const PXR_NS::GfMatrix4d& inverse,
                  const SceneTriangleBvhConstPtr& occluders)
            : _worldToFrame(camera.worldToFrame)
            , _inverse(inverse)
            , _origin(preciseOrigin(inverse, camera.origin))
            , _format(camera.format)
            , _occluders(occluders)
        {
        }

        virtual Result project(const SurfacePoint& in,
                               Point* out,
                               bool* hidden) const OVERRIDE FINAL
        {
            const PXR_NS::GfVec3d p = positionOf(in);
            const PXR_NS::GfVec4d c = homogeneous(_worldToFrame, p);
            if (!(c[3] > 0.)) {
                return OverlayPointMap::eUnmappable;
            }
            *out = canonicalOf(_format, PXR_NS::GfVec2d(c[0] / c[3], c[1] / c[3]));
            if (!std::isfinite(out->x) || !std::isfinite(out->y)) {
                return OverlayPointMap::eUnmappable;
            }
            *hidden = false;
            if (_occluders) {
                const PXR_NS::GfVec3d back(_origin[0], _origin[1], _origin[2]);
                if (_origin[3] != 0.) {
                    *hidden = _occluders->occluded(p, back / _origin[3]);
                } else {
                    const double epsilon = 1e-6 * (1. + p.GetLength());
                    for (const SceneTriangleBvh::Hit& hit : _occluders->intersect(p, back, kInfinity, SceneTriangleBvh::eCullNone)) {
                        if (hit.t * back.GetLength() > epsilon) {
                            *hidden = true;
                            break;
                        }
                    }
                }
            }

            return OverlayPointMap::eMapped;
        }

        virtual Result ray(const Point& in,
                           SurfaceRay* out) const OVERRIDE FINAL
        {
            PXR_NS::GfVec3d a;
            if (!unproject(_inverse, frameOf(_format, in), 0., &a)) {
                return OverlayPointMap::eUnmappable;
            }
            const PXR_NS::GfVec3d back(_origin[0], _origin[1], _origin[2]);
            PXR_NS::GfVec3d origin = a;
            PXR_NS::GfVec3d dir = -back;
            out->line = (_origin[3] == 0.);
            if (!out->line) {
                origin = back / _origin[3];
                dir = a - origin;
            }
            for (int i = 0; i < 3; ++i) {
                out->origin[i] = origin[i];
                out->dir[i] = dir[i];
            }

            return (dir.GetLength() > 0.) ? OverlayPointMap::eMapped : OverlayPointMap::eUnmappable;
        }

    private:
        const PXR_NS::GfMatrix4d _worldToFrame;
        const PXR_NS::GfMatrix4d _inverse;
        const PXR_NS::GfVec4d _origin;
        const RectD _format;
        const SceneTriangleBvhConstPtr _occluders;
    };

    bool
    invertible(const PXR_NS::GfMatrix4d& m,
               PXR_NS::GfMatrix4d* inverse)
    {
        double det = 0.;
        *inverse = m.GetInverse(&det, 1e-12);

        return std::isfinite(det) && (std::fabs(det) > 1e-12);
    }

    bool
    usableFormat(const RectD& format)
    {
        return (format.width() > 0.) && (format.height() > 0.);
    }

    // Whether p was ever set, though what it pointed to may be gone.
    bool
    wasSet(const EffectInstanceWPtr& p)
    {
        return p.owner_before(EffectInstanceWPtr()) || EffectInstanceWPtr().owner_before(p);
    }

    void
    notifyChanged(const EffectInstanceWPtr& consumer,
                  const EffectInstanceWPtr& render)
    {
        for (const EffectInstanceWPtr& weak : { consumer, render }) {
            const EffectInstancePtr effect = weak.lock();
            const NodePtr node = effect ? effect->getNode() : NodePtr();
            if (node) {
                node->notifyOverlayMapChanged();
            }
        }
    }

    // Identifies route and view by every node on it and what their maps are made from; 0 when a
    // node is gone.
    U64
    routeKey(const OverlaySurfaceRoute& route,
             ViewIdx view)
    {
        const EffectInstancePtr consumer = route.consumer.lock();
        const EffectInstancePtr scene = route.scene.lock();
        const EffectInstancePtr render = route.render.lock();
        if (!consumer || !scene || (wasSet(route.render) && !render)) {
            return 0;
        }
        const U64 before = route.before.hash();
        const U64 after = route.after.hash();
        if ((!route.before.empty() && !before) || (!route.after.empty() && !after)) {
            return 0;
        }
        Hash64 h;
        for (const EffectInstancePtr& effect : { consumer, scene, render }) {
            h.append((U64)(std::uintptr_t)effect.get());
            h.append(effect ? effect->getHash() : (U64)0);
        }
        h.append(route.inputNb);
        h.append(route.consumerTime);
        h.append(route.sceneTime);
        h.append(route.renderTime);
        h.append((int)view);
        h.append(before);
        h.append(after);
        for (const Transform::Matrix3x3* m : { &route.beforeMatrix, &route.afterMatrix }) {
            for (double v : { m->a, m->b, m->c, m->d, m->e, m->f, m->g, m->h, m->i }) {
                h.append(v);
            }
        }
        h.computeHash();

        return h.value() ? h.value() : 1;
    }

    const std::size_t kCacheCapacity = 64;

    struct Entry {
        OverlayPointMap::PreparedSurfacePathConstPtr path;
        bool queued = false;
        U64 lastUse = 0;
    };

    struct Cache {
        std::mutex mutex;
        std::map<U64, Entry> entries;
        U64 clock = 0;
    };

    Cache&
    cache()
    {
        static Cache instance;

        return instance;
    }

    // Called with the mutex held.
    void
    evict(Cache& c)
    {
        while (c.entries.size() > kCacheCapacity) {
            std::map<U64, Entry>::iterator oldest = c.entries.end();
            for (std::map<U64, Entry>::iterator it = c.entries.begin(); it != c.entries.end(); ++it) {
                if (!it->second.queued && ((oldest == c.entries.end()) || (it->second.lastUse < oldest->second.lastUse))) {
                    oldest = it;
                }
            }
            if (oldest == c.entries.end()) {
                return;
            }
            c.entries.erase(oldest);
        }
    }

    void
    keep(U64 key,
         const OverlayPointMap::PreparedSurfacePathConstPtr& path)
    {
        if (!key || !path || !path->settled()) {
            return;
        }
        Cache& c = cache();
        std::lock_guard<std::mutex> lock(c.mutex);
        Entry& entry = c.entries[key];
        entry.path = path;
        entry.lastUse = ++c.clock;
        evict(c);
    }

    // A path that maps nothing, kept so that a route that cannot map is not prepared again.
    OverlayPointMap::PreparedSurfacePathConstPtr
    failedPath(const OverlaySurfaceRoute& route)
    {
        const OverlayPointMap::PreparedViewLegConstPtr view = wasSet(route.render) ? OverlayPointMap::resultViewLeg(OverlayPointMap::eUnmappable, true) : OverlayPointMap::PreparedViewLegConstPtr();

        return std::make_shared<PreparedSurfacePath>(PreparedSurfacePath::Part(), OverlayPointMap::resultSurfaceLeg(OverlayPointMap::eUnmappable, true), view, PreparedSurfacePath::Part());
    }

    /**
     * A 2D part of route at time. With then set, as in a pool job, null with *deferred set where
     * another thread prepares a chain, and then is called once it is done.
     **/
    bool
    preparePart(const Transform::Matrix3x3& matrix,
                const OverlayPointMap::OverlayMapChain& chain,
                double time,
                ViewIdx view,
                const std::function<void()>& then,
                PreparedSurfacePath::Part* part,
                bool* deferred)
    {
        part->matrix = matrix;
        if (chain.empty()) {
            return true;
        }
        const OverlayPointMap::OverlayMapChain inverse = chain.inverted();
        for (int i = 0; i < 2; ++i) {
            const OverlayPointMap::OverlayMapChain& c = (i == 0) ? chain : inverse;
            OverlayPointMap::PreparedOverlayMapChainConstPtr prepared;
            if (then) {
                prepared = c.prepareOrDefer(time, view, 0, [then](const OverlayPointMap::PreparedOverlayMapChainConstPtr&, bool) { then(); }, deferred);
                if (*deferred) {
                    return false;
                }
            } else {
                prepared = c.prepare(time, view);
            }
            if (!prepared) {
                return false;
            }
            ((i == 0) ? part->chain : part->inverse) = prepared;
        }

        return true;
    }

    OverlayPointMap::PreparedSurfacePathConstPtr
    prepareRoute(const OverlaySurfaceRoute& route,
                 ViewIdx view,
                 const std::function<void()>& then,
                 bool* deferred,
                 std::string* error)
    {
        *deferred = false;
        const EffectInstancePtr consumer = route.consumer.lock();
        const EffectInstancePtr scene = route.scene.lock();
        const EffectInstancePtr render = route.render.lock();
        if (!consumer || !scene || (wasSet(route.render) && !render)) {
            *error = "A node the overlay maps through is gone.";

            return OverlayPointMap::PreparedSurfacePathConstPtr();
        }
        PreparedSurfacePath::Part before;
        PreparedSurfacePath::Part after;
        if (!preparePart(route.beforeMatrix, route.before, route.consumerTime, view, then, &before, deferred) || !preparePart(route.afterMatrix, route.after, route.renderTime, view, then, &after, deferred)) {
            if (!*deferred) {
                *error = "A node the overlay maps through is gone.";
            }

            return OverlayPointMap::PreparedSurfacePathConstPtr();
        }

        SceneRenderCamera camera;
        ScenePayload payload;
        SceneLoadSetPtr loadSet = SceneLoadSet::everything();
        PXR_NS::UsdTimeCode time;
        if (render) {
            USDRender* renderNode = dynamic_cast<USDRender*>(render.get());
            if (!renderNode || !renderNode->getOverlayCamera(route.renderTime, view, &camera, error)) {
                return OverlayPointMap::PreparedSurfacePathConstPtr();
            }
            payload = camera.scene;
            loadSet = camera.loadSet;
            time = camera.time;
        } else {
            if (scene->evaluateScene(EffectInstance::EvaluateSceneArgs(route.sceneTime, view), &payload, error) != EffectInstance::eRenderRoIRetCodeOk) {
                return OverlayPointMap::PreparedSurfacePathConstPtr();
            }
            AppInstancePtr app = scene->getApp();
            const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
            time = PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(payload, route.sceneTime, fps));
        }

        const SceneOverlayBindingList bindings = SceneOverlayBindings::list(payload, loadSet, time, error);
        const NodePtr consumerNode = consumer->getNode();
        const SceneOverlayBinding* binding = nullptr;
        for (const SceneOverlayBinding& b : bindings) {
            if ((b.consumer.lock() == consumerNode) && ((b.inputNb == route.inputNb) || (b.inputNb < 0))) {
                binding = &b;
                break;
            }
        }
        if (!binding) {
            if (error->empty()) {
                *error = "The scene shows the overlay's image on no surface.";
            }

            return OverlayPointMap::PreparedSurfacePathConstPtr();
        }
        error->clear();

        const EffectInstanceWPtr consumerWeak = route.consumer;
        const EffectInstanceWPtr renderWeak = route.render;
        const std::function<void()> onReady = [consumerWeak, renderWeak]() { notifyChanged(consumerWeak, renderWeak); };
        const bool uv = binding->kind == SceneOverlayBinding::eKindUv;
        bool building = false;
        const SceneTriangleBvhConstPtr bvh = SceneTriangleBvhCache::get(payload, loadSet, time, binding->prims, uv ? binding->primvar : std::string(), onReady, &building);
        const RectD format = imageFormat(consumer, route.inputNb, route.consumerTime);
        OverlayPointMap::PreparedSurfaceLegConstPtr surface;
        if (!bvh) {
            surface = OverlayPointMap::resultSurfaceLeg(building ? OverlayPointMap::ePending : OverlayPointMap::eUnmappable, !building);
        } else {
            surface = uv ? uvLeg(*binding, format, bvh) : projectionLeg(*binding, format, bvh);
        }

        OverlayPointMap::PreparedViewLegConstPtr viewLeg;
        if (render) {
            bool occludersBuilding = false;
            const SceneTriangleBvhConstPtr occluders = SceneTriangleBvhCache::get(payload, loadSet, time, camera.meshes, std::string(), onReady, &occludersBuilding);
            viewLeg = (!occluders && occludersBuilding) ? OverlayPointMap::resultViewLeg(OverlayPointMap::ePending, false) : renderLeg(camera, occluders);
        }

        return std::make_shared<PreparedSurfacePath>(before, surface, viewLeg, after);
    } // prepareRoute

    void
    runInBackground(const OverlaySurfaceRoute& route,
                    ViewIdx view,
                    U64 key)
    {
        const std::function<void()> retry = [route, view, key]() {
            QThreadPool::globalInstance()->start([route, view, key]() { runInBackground(route, view, key); });
        };
        bool deferred = false;
        std::string error;
        OverlayPointMap::PreparedSurfacePathConstPtr path = prepareRoute(route, view, retry, &deferred, &error);
        if (deferred) {
            return;
        }
        if (!path) {
            path = failedPath(route);
        }
        keep(key, path);
        {
            Cache& c = cache();
            std::lock_guard<std::mutex> lock(c.mutex);
            std::map<U64, Entry>::iterator found = c.entries.find(key);
            if (found != c.entries.end()) {
                found->second.queued = false;
                if (!found->second.path) {
                    c.entries.erase(found);
                }
            }
        }
        // An unsettled path is asked for again when what it waits for is ready, which says so.
        if (path->settled()) {
            notifyChanged(route.consumer, route.render);
        }
    }
} // anonymous namespace

OverlayPointMap::PreparedSurfaceLegConstPtr
projectionLeg(const SceneOverlayBinding& binding,
              const RectD& format,
              const SceneTriangleBvhConstPtr& bvh)
{
    PXR_NS::GfMatrix4d inverse;
    if ((binding.kind != SceneOverlayBinding::eKindProjection) || (binding.projectionSpace != 0) || !binding.projectorResolved || !usableFormat(format) || !invertible(binding.worldToProjector, &inverse)) {
        return OverlayPointMap::resultSurfaceLeg(OverlayPointMap::eUnmappable, true);
    }
    if (!bvh) {
        return OverlayPointMap::resultSurfaceLeg(OverlayPointMap::ePending, false);
    }

    return std::make_shared<ProjectionLeg>(binding, inverse, format, bvh);
}

OverlayPointMap::PreparedSurfaceLegConstPtr
uvLeg(const SceneOverlayBinding& binding,
      const RectD& format,
      const SceneTriangleBvhConstPtr& bvh)
{
    if ((binding.kind != SceneOverlayBinding::eKindUv) || !usableFormat(format)) {
        return OverlayPointMap::resultSurfaceLeg(OverlayPointMap::eUnmappable, true);
    }
    if (!bvh) {
        return OverlayPointMap::resultSurfaceLeg(OverlayPointMap::ePending, false);
    }
    if (!bvh->hasUvs()) {
        return OverlayPointMap::resultSurfaceLeg(OverlayPointMap::eUnmappable, true);
    }

    return std::make_shared<UvLeg>(format, bvh);
}

OverlayPointMap::PreparedViewLegConstPtr
renderLeg(const SceneRenderCamera& camera,
          const SceneTriangleBvhConstPtr& occluders)
{
    PXR_NS::GfMatrix4d inverse;
    if (!usableFormat(camera.format) || !invertible(camera.worldToFrame, &inverse)) {
        return OverlayPointMap::resultViewLeg(OverlayPointMap::eUnmappable, true);
    }

    return std::make_shared<RenderLeg>(camera, inverse, occluders);
}

RectD
imageFormat(const EffectInstancePtr& consumer,
            int inputNb,
            double time)
{
    EffectInstancePtr input = consumer ? consumer->getInput(inputNb) : EffectInstancePtr();
    if (input) {
        input = input->getNearestNonIdentity(time);
    }
    const NodeMetadataConstPtr metadata = input ? input->getMetadata(time, ViewIdx(0)) : NodeMetadataConstPtr();
    if (metadata) {
        const RectI& format = metadata->getOutputFormat();
        const double par = metadata->getPixelAspectRatio(-1);
        if ((format.width() > 0) && (format.height() > 0) && (par > 0.)) {
            return Format(format, par).toCanonicalFormat();
        }
    }
    Format format;
    AppInstancePtr app = consumer ? consumer->getApp() : AppInstancePtr();
    if (app && app->getProject()) {
        app->getProject()->getProjectDefaultFormat(&format);
    }

    return format.toCanonicalFormat();
}

OverlayPointMap::PreparedSurfacePathConstPtr
prepare(const OverlaySurfaceRoute& route,
        ViewIdx view,
        std::string* error)
{
    bool deferred = false;
    const OverlayPointMap::PreparedSurfacePathConstPtr path = prepareRoute(route, view, std::function<void()>(), &deferred, error);
    keep(routeKey(route, view), path ? path : failedPath(route));

    return path;
}

OverlayPointMap::PreparedSurfacePathConstPtr
preparedIfReady(const OverlaySurfaceRoute& route,
                ViewIdx view)
{
    const U64 key = routeKey(route, view);
    if (!key) {
        return OverlayPointMap::PreparedSurfacePathConstPtr();
    }
    Cache& c = cache();
    std::lock_guard<std::mutex> lock(c.mutex);
    std::map<U64, Entry>::iterator found = c.entries.find(key);
    if (found == c.entries.end()) {
        return OverlayPointMap::PreparedSurfacePathConstPtr();
    }
    found->second.lastUse = ++c.clock;

    return found->second.path;
}

void
prepareInBackground(const OverlaySurfaceRoute& route,
                    ViewIdx view)
{
    const U64 key = routeKey(route, view);
    if (!key) {
        return;
    }
    {
        Cache& c = cache();
        std::lock_guard<std::mutex> lock(c.mutex);
        Entry& entry = c.entries[key];
        if (entry.path || entry.queued) {
            return;
        }
        entry.queued = true;
        entry.lastUse = ++c.clock;
    }
    QThreadPool::globalInstance()->start([route, view, key]() { runInBackground(route, view, key); });
}

void
clear()
{
    Cache& c = cache();
    std::lock_guard<std::mutex> lock(c.mutex);

    for (std::map<U64, Entry>::iterator it = c.entries.begin(); it != c.entries.end();) {
        if (it->second.queued) {
            it->second.path.reset();
            ++it;
        } else {
            it = c.entries.erase(it);
        }
    }
}
} // namespace SceneOverlayMaps

namespace SceneCaches {
bool
releaseOverlayMaps(int waitMs)
{
    SceneTriangleBvhCache::clear();
    SceneOverlayMaps::clear();

    return SceneTriangleBvhCache::waitForBuilds(waitMs);
}
} // namespace SceneCaches

NATRON_NAMESPACE_EXIT
