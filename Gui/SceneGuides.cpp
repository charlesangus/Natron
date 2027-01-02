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

#include "SceneGuides.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/boundable.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <pxr/usd/usdLux/cylinderLight.h>
#include <pxr/usd/usdLux/diskLight.h>
#include <pxr/usd/usdLux/domeLight_1.h>
#include <pxr/usd/usdLux/portalLight.h>
#include <pxr/usd/usdLux/shapingAPI.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/volume.h>

#include "Engine/Nodes/Scene/VolumeFields.h"

#ifdef emit
#define NATRON_SCENEGUIDES_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/primOriginSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/imaging/hd/volumeFieldBindingSchema.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>
#include <pxr/imaging/hd/xformSchema.h>
#ifdef NATRON_SCENEGUIDES_RESTORE_EMIT
#undef NATRON_SCENEGUIDES_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace SceneGuides {
namespace {
    const int kCircleSegments = 32;
    // Keeps a zero-sized light from collapsing its guide to a point nothing can hit.
    const double kMinLightSize = 1e-4;

    void
    addSegment(const GfMatrix4d& m,
               const GfVec3d& a,
               const GfVec3d& b,
               std::vector<GfVec3d>* segments)
    {
        segments->push_back(m.Transform(a));
        segments->push_back(m.Transform(b));
    }

    // An arc about centre in the plane of the unit vectors u and v, from angle a0 to a1.
    void
    addArc(const GfMatrix4d& m,
           const GfVec3d& centre,
           const GfVec3d& u,
           const GfVec3d& v,
           double radius,
           double a0,
           double a1,
           std::vector<GfVec3d>* segments)
    {
        const int n = std::max(4, (int)std::ceil(kCircleSegments * std::abs(a1 - a0) / (2. * M_PI)));
        GfVec3d previous = centre + (u * std::cos(a0) + v * std::sin(a0)) * radius;

        for (int i = 1; i <= n; ++i) {
            const double a = a0 + (a1 - a0) * i / n;
            const GfVec3d p = centre + (u * std::cos(a) + v * std::sin(a)) * radius;
            addSegment(m, previous, p, segments);
            previous = p;
        }
    }

    void
    addCircle(const GfMatrix4d& m,
              const GfVec3d& centre,
              const GfVec3d& u,
              const GfVec3d& v,
              double radius,
              std::vector<GfVec3d>* segments)
    {
        addArc(m, centre, u, v, radius, 0., 2. * M_PI, segments);
    }

    // A circle drawn as dashes, each covering half of its step.
    void
    addDashedCircle(const GfMatrix4d& m,
                    const GfVec3d& centre,
                    const GfVec3d& u,
                    const GfVec3d& v,
                    double radius,
                    std::vector<GfVec3d>* segments)
    {
        const int dashes = 8;
        const double step = 2. * M_PI / dashes;

        for (int i = 0; i < dashes; ++i) {
            addArc(m, centre, u, v, radius, i * step, i * step + step * 0.5, segments);
        }
    }

    // An arrow from start along the unit vector direction, with a four-sided head.
    void
    addArrow(const GfMatrix4d& m,
             const GfVec3d& start,
             const GfVec3d& direction,
             double length,
             std::vector<GfVec3d>* segments)
    {
        const GfVec3d tip = start + direction * length;
        const GfVec3d helper = (std::abs(direction[0]) < 0.9) ? GfVec3d(1., 0., 0.) : GfVec3d(0., 1., 0.);
        const GfVec3d u = GfCross(direction, helper).GetNormalized();
        const GfVec3d v = GfCross(direction, u);
        const double head = length * 0.15;
        const GfVec3d base = tip - direction * head;

        addSegment(m, start, tip, segments);
        addSegment(m, tip, base + u * head * 0.4, segments);
        addSegment(m, tip, base - u * head * 0.4, segments);
        addSegment(m, tip, base + v * head * 0.4, segments);
        addSegment(m, tip, base - v * head * 0.4, segments);
    }

    template <typename T>
    double
    attributeValue(const UsdAttribute& attribute,
                   UsdTimeCode time,
                   double fallback)
    {
        T value;

        if (attribute && attribute.Get(&value, time)) {
            return (double)value;
        }

        return fallback;
    }

    double
    distanceToSegment(const GfVec2d& p,
                      const GfVec2d& a,
                      const GfVec2d& b,
                      double* t)
    {
        const GfVec2d ab = b - a;
        const double lengthSquared = ab.GetLengthSq();

        *t = (lengthSquared > 0.) ? GfDot(p - a, ab) / lengthSquared : 0.;
        *t = std::min(std::max(*t, 0.), 1.);

        return (p - (a + ab * *t)).GetLength();
    }

    double
    clipW(const SceneGizmo::View& view,
          const GfVec3d& world)
    {
        return (GfVec4d(world[0], world[1], world[2], 1.) * view.viewProjection)[3];
    }

    bool
    segmentMeetsRect(GfVec2d a,
                     GfVec2d b,
                     const GfVec2d& lo,
                     const GfVec2d& hi)
    {
        // Liang-Barsky: clip the segment's parameter range to each side of the rectangle.
        const GfVec2d d = b - a;
        double t0 = 0., t1 = 1.;
        const double p[4] = { -d[0], d[0], -d[1], d[1] };
        const double q[4] = { a[0] - lo[0], hi[0] - a[0], a[1] - lo[1], hi[1] - a[1] };

        for (int i = 0; i < 4; ++i) {
            if (p[i] == 0.) {
                if (q[i] < 0.) {
                    return false;
                }
                continue;
            }
            const double r = q[i] / p[i];
            if (p[i] < 0.) {
                t0 = std::max(t0, r);
            } else {
                t1 = std::min(t1, r);
            }
            if (t0 > t1) {
                return false;
            }
        }

        return true;
    }
} // anonymous namespace

const char*
getGuideKindName(GuideKindEnum kind)
{
    switch (kind) {
    case eGuideKindCamera:
        return "camera";
    case eGuideKindDistantLight:
        return "distantLight";
    case eGuideKindSphereLight:
        return "sphereLight";
    case eGuideKindRectLight:
        return "rectLight";
    case eGuideKindPortalLight:
        return "portalLight";
    case eGuideKindDiskLight:
        return "diskLight";
    case eGuideKindCylinderLight:
        return "cylinderLight";
    case eGuideKindDomeLight:
        return "domeLight";
    case eGuideKindOtherLight:
        return "light";
    case eGuideKindVolume:
        return "volume";
    }

    return "";
}

bool
getGuideKind(const UsdPrim& prim,
             GuideKindEnum* kind)
{
    if (prim.IsA<UsdGeomCamera>()) {
        *kind = eGuideKindCamera;

        return true;
    }
    if (prim.IsA<UsdVolVolume>()) {
        *kind = eGuideKindVolume;

        return true;
    }
    if (!prim.HasAPI<UsdLuxLightAPI>() || prim.IsA<UsdGeomGprim>()) {
        return false;
    }
    if (prim.IsA<UsdLuxDistantLight>()) {
        *kind = eGuideKindDistantLight;
    } else if (prim.IsA<UsdLuxSphereLight>()) {
        *kind = eGuideKindSphereLight;
    } else if (prim.IsA<UsdLuxRectLight>()) {
        *kind = eGuideKindRectLight;
    } else if (prim.IsA<UsdLuxPortalLight>()) {
        *kind = eGuideKindPortalLight;
    } else if (prim.IsA<UsdLuxDiskLight>()) {
        *kind = eGuideKindDiskLight;
    } else if (prim.IsA<UsdLuxCylinderLight>()) {
        *kind = eGuideKindCylinderLight;
    } else if (prim.IsA<UsdLuxDomeLight>() || prim.IsA<UsdLuxDomeLight_1>()) {
        *kind = eGuideKindDomeLight;
    } else {
        *kind = eGuideKindOtherLight;
    }

    return true;
}

std::vector<GuidePrim>
findGuidePrims(const UsdStageRefPtr& stage,
               bool* hasLights)
{
    std::vector<GuidePrim> prims;

    if (hasLights) {
        *hasLights = false;
    }
    if (!stage) {
        return prims;
    }
    for (const UsdPrim& prim : stage->Traverse(UsdTraverseInstanceProxies())) {
        if (hasLights && !*hasLights && prim.HasAPI<UsdLuxLightAPI>()) {
            *hasLights = true;
        }
        GuidePrim guide;
        if (getGuideKind(prim, &guide.kind)) {
            guide.path = prim.GetPath();
            prims.push_back(guide);
        }
    }

    return prims;
}

namespace {
    // The files volume's fields name at time, resolved; a field whose file resolves to nothing
    // has none.
    std::vector<FieldFile>
    fieldFiles(const UsdPrim& volumePrim,
               UsdTimeCode time)
    {
        std::vector<FieldFile> files;
        const UsdVolVolume volume(volumePrim);

        if (!volume) {
            return files;
        }
        const UsdStagePtr stage = volumePrim.GetStage();
        for (const std::pair<const TfToken, SdfPath>& field : volume.GetFieldPaths()) {
            const UsdVolOpenVDBAsset asset(stage->GetPrimAtPath(field.second));
            if (!asset) {
                continue;
            }
            SdfAssetPath filePath;
            asset.GetFilePathAttr().Get(&filePath, time);
            FieldFile file;
            file.path = filePath.GetResolvedPath();
            if (file.path.empty()) {
                continue;
            }
            TfToken gridName;
            asset.GetFieldNameAttr().Get(&gridName, time);
            file.gridName = gridName.GetString();
            const UsdAttribute indexAttr = asset.GetFieldIndexAttr();
            if (!indexAttr.HasAuthoredValue() || !indexAttr.Get(&file.gridIndex, time)) {
                file.gridIndex = -1;
            }
            files.push_back(file);
        }

        return files;
    }

    void
    uniteGridBounds(const std::vector<VolumeFields::Grid>& grids,
                    const FieldFile& file,
                    GfRange3d* bounds)
    {
        for (const VolumeFields::Grid* grid : VolumeFields::boundGrids(grids, file.gridName, file.gridIndex)) {
            if (grid->hasBounds) {
                bounds->UnionWith(GfRange3d(GfVec3d(grid->boundsMin[0], grid->boundsMin[1], grid->boundsMin[2]),
                                            GfVec3d(grid->boundsMax[0], grid->boundsMax[1], grid->boundsMax[2])));
            }
        }
    }

    // The cap only bounds a session that scrubs many volumes through very long sequences.
    const std::size_t kMaxCachedBoxes = 16384;
} // anon namespace

GfRange3d
readFieldFilesBounds(const std::vector<FieldFile>& files)
{
    GfRange3d bounds;

    for (const FieldFile& file : files) {
        std::vector<VolumeFields::Grid> grids;
        std::string error;
        if (VolumeFields::readGridsCached(file.path, &grids, &error)) {
            uniteGridBounds(grids, file, &bounds);
        }
    }

    return bounds;
}

GfRange3d
computeVolumeFileBounds(const UsdPrim& volume,
                        UsdTimeCode time)
{
    return readFieldFilesBounds(fieldFiles(volume, time));
}

struct VolumeFileBounds::Implementation {
    // UsdTimeCode orders Default() before every number, which a double's NaN would not.
    typedef std::pair<SdfPath, UsdTimeCode> Key;
    struct Box {
        GfRange3d bounds;
        std::uint64_t epoch = 0;
    };

    StageReader reader;
    std::function<void()> onRead;

    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable idle;
    std::deque<Key> queue;
    std::set<Key> queued;
    bool reading = false;
    bool stopping = false;
    // Boxes per volume and time, and the latest per volume whatever its time.
    std::map<Key, Box> boxes;
    std::map<SdfPath, GfRange3d> latest;
    std::atomic<std::uint64_t> epoch { 1 };
    std::atomic<std::uint64_t> generation { 0 };
    std::thread worker;

    // Needs mutex.
    void request(const Key& key)
    {
        if (queued.insert(key).second) {
            queue.push_back(key);
            wake.notify_one();
        }
    }

    void run()
    {
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            wake.wait(lock, [this]() { return stopping || !queue.empty(); });
            if (stopping) {
                break;
            }
            std::vector<Key> batch(queue.begin(), queue.end());
            queue.clear();
            reading = true;
            const std::uint64_t readEpoch = epoch;
            lock.unlock();

            // The stage is read for the field files only, and let go before any file is opened.
            std::vector<std::vector<FieldFile>> files(batch.size());
            reader([&batch, &files](const UsdStageRefPtr& stage) {
                if (!stage) {
                    return;
                }
                for (std::size_t i = 0; i < batch.size(); ++i) {
                    const UsdPrim prim = stage->GetPrimAtPath(batch[i].first);
                    if (prim) {
                        files[i] = fieldFiles(prim, batch[i].second);
                    }
                }
            });
            std::vector<GfRange3d> read(batch.size());
            std::map<std::string, std::vector<VolumeFields::Grid>> grids;
            for (std::size_t i = 0; i < batch.size(); ++i) {
                for (const FieldFile& file : files[i]) {
                    std::map<std::string, std::vector<VolumeFields::Grid>>::iterator found = grids.find(file.path);
                    if (found == grids.end()) {
                        std::vector<VolumeFields::Grid> fileGrids;
                        std::string error;
                        if (!VolumeFields::readGridsCached(file.path, &fileGrids, &error)) {
                            fileGrids.clear();
                        }
                        found = grids.insert(std::make_pair(file.path, std::move(fileGrids))).first;
                    }
                    uniteGridBounds(found->second, file, &read[i]);
                }
            }

            lock.lock();
            if (boxes.size() + batch.size() > kMaxCachedBoxes) {
                boxes.clear();
            }
            for (std::size_t i = 0; i < batch.size(); ++i) {
                Box& box = boxes[batch[i]];
                box.bounds = read[i];
                box.epoch = readEpoch;
                latest[batch[i].first] = read[i];
                queued.erase(batch[i]);
            }
            reading = false;
            ++generation;
            idle.notify_all();
            if (onRead) {
                lock.unlock();
                onRead();
                lock.lock();
            }
        }
    }
};

VolumeFileBounds::VolumeFileBounds(const StageReader& reader,
                                   const std::function<void()>& onRead)
    : _imp(new Implementation)
{
    _imp->reader = reader;
    _imp->onRead = onRead;
    _imp->worker = std::thread([this]() { _imp->run(); });
}

VolumeFileBounds::~VolumeFileBounds()
{
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        _imp->stopping = true;
    }
    _imp->wake.notify_all();
    _imp->worker.join();
}

GfRange3d
VolumeFileBounds::bounds(const UsdPrim& volume,
                         UsdTimeCode time)
{
    const Implementation::Key key(volume.GetPath(), time);
    std::lock_guard<std::mutex> lock(_imp->mutex);

    const std::map<Implementation::Key, Implementation::Box>::const_iterator box = _imp->boxes.find(key);
    if (box != _imp->boxes.end()) {
        if (box->second.epoch != _imp->epoch) {
            _imp->request(key);
        }

        return box->second.bounds;
    }
    _imp->request(key);
    const std::map<SdfPath, GfRange3d>::const_iterator latest = _imp->latest.find(key.first);

    return (latest == _imp->latest.end()) ? GfRange3d() : latest->second;
}

void
VolumeFileBounds::invalidate()
{
    ++_imp->epoch;
}

std::uint64_t
VolumeFileBounds::generation() const
{
    return _imp->generation;
}

void
VolumeFileBounds::waitIdle()
{
    std::unique_lock<std::mutex> lock(_imp->mutex);

    _imp->idle.wait(lock, [this]() { return _imp->queue.empty() && !_imp->reading; });
}

GfRange3d
computeVolumeLocalBounds(const UsdPrim& volume,
                         UsdTimeCode time,
                         VolumeFileBounds* files)
{
    VtVec3fArray extent;

    if (UsdGeomBoundable(volume).GetExtentAttr().Get(&extent, time) && (extent.size() == 2)) {
        const GfRange3d authored { GfVec3d(extent[0]), GfVec3d(extent[1]) };
        if (!authored.IsEmpty()) {
            return authored;
        }
    }

    return files ? files->bounds(volume, time) : computeVolumeFileBounds(volume, time);
}

void
buildBoxLines(const GfRange3d& box,
              const GfMatrix4d& localToWorld,
              std::vector<GfVec3d>* segments)
{
    if (box.IsEmpty()) {
        return;
    }
    // Corner i has bit 0 for x, bit 1 for y and bit 2 for z at the box's max.
    GfVec3d corners[8];
    for (int i = 0; i < 8; ++i) {
        corners[i] = localToWorld.Transform(box.GetCorner(i));
    }
    for (int i = 0; i < 8; ++i) {
        for (int bit = 1; bit < 8; bit <<= 1) {
            if (!(i & bit)) {
                segments->push_back(corners[i]);
                segments->push_back(corners[i | bit]);
            }
        }
    }
}

GuideScan
scanGuidesUnder(const UsdPrim& root)
{
    GuideScan scan;

    if (!root) {
        return scan;
    }
    const Usd_PrimFlagsPredicate predicate = UsdTraverseInstanceProxies();
    for (UsdPrim at = root; at && !at.IsPseudoRoot(); at = at.GetParent()) {
        if (!predicate(at)) {
            return scan;
        }
    }
    const UsdPrimRange range(root, predicate);
    for (UsdPrimRange::const_iterator it = range.begin(); it != range.end(); ++it) {
        const UsdPrim& prim = *it;
        if (prim.IsPseudoRoot()) {
            continue;
        }
        if (prim.HasAPI<UsdLuxLightAPI>()) {
            scan.lights.push_back(prim.GetPath());
        }
        GuidePrim guide;
        if (getGuideKind(prim, &guide.kind)) {
            guide.path = prim.GetPath();
            scan.guidePrims.push_back(guide);
        }
    }
    std::sort(scan.guidePrims.begin(), scan.guidePrims.end(), [](const GuidePrim& a, const GuidePrim& b) { return a.path < b.path; });
    std::sort(scan.lights.begin(), scan.lights.end());

    return scan;
}

namespace {
    template <typename T, typename PathOf>
    void
    replaceRangeUnder(const SdfPath& path,
                      const std::vector<T>& found,
                      std::vector<T>* sorted,
                      PathOf pathOf)
    {
        // SdfPath order puts a path's descendants right after it.
        const typename std::vector<T>::iterator first = std::lower_bound(sorted->begin(), sorted->end(), path, [&pathOf](const T& entry, const SdfPath& at) { return pathOf(entry) < at; });
        typename std::vector<T>::iterator last = first;
        while ((last != sorted->end()) && pathOf(*last).HasPrefix(path)) {
            ++last;
        }
        const typename std::vector<T>::iterator at = sorted->erase(first, last);
        sorted->insert(at, found.begin(), found.end());
    }
} // anonymous namespace

void
replaceGuidesUnder(const SdfPath& path,
                   const GuideScan& found,
                   GuideScan* scan)
{
    replaceRangeUnder(path, found.guidePrims, &scan->guidePrims, [](const GuidePrim& guide) -> const SdfPath& { return guide.path; });
    replaceRangeUnder(path, found.lights, &scan->lights, [](const SdfPath& light) -> const SdfPath& { return light; });
}

std::vector<SdfPath>
sortInTraversalOrder(const UsdStageRefPtr& stage,
                     std::vector<SdfPath> paths)
{
    if (!stage || (paths.size() < 2)) {
        return paths;
    }
    const Usd_PrimFlagsPredicate predicate = UsdTraverseInstanceProxies();
    // By parent, where each child that a traversal reaches comes among its siblings.
    std::map<SdfPath, std::map<TfToken, std::size_t>> positions;
    const auto positionOf = [&](const UsdPrim& prim, std::size_t* position) {
        const UsdPrim parent = prim.GetParent();
        std::map<SdfPath, std::map<TfToken, std::size_t>>::iterator found = positions.find(parent.GetPath());
        if (found == positions.end()) {
            std::map<TfToken, std::size_t>& children = positions[parent.GetPath()];
            std::size_t index = 0;
            for (const UsdPrim& child : parent.GetFilteredChildren(predicate)) {
                children[child.GetName()] = index++;
            }
            found = positions.find(parent.GetPath());
        }
        const std::map<TfToken, std::size_t>::const_iterator child = found->second.find(prim.GetName());
        if (child == found->second.end()) {
            return false;
        }
        *position = child->second;

        return true;
    };
    // A traversal meets a prim after its ancestors and the subtrees of their earlier siblings, so
    // its positions from the root down order it as the traversal does.
    std::vector<std::pair<std::vector<std::size_t>, SdfPath>> keyed;
    std::vector<SdfPath> unreached;
    for (const SdfPath& path : paths) {
        std::vector<std::size_t> key;
        bool reached = true;
        for (UsdPrim at = stage->GetPrimAtPath(path); reached; at = at.GetParent()) {
            if (!at) {
                reached = false;
                break;
            }
            if (at.IsPseudoRoot()) {
                break;
            }
            std::size_t position = 0;
            reached = predicate(at) && positionOf(at, &position);
            key.push_back(position);
        }
        if (reached) {
            std::reverse(key.begin(), key.end());
            keyed.emplace_back(std::move(key), path);
        } else {
            unreached.push_back(path);
        }
    }
    std::sort(keyed.begin(), keyed.end());
    std::sort(unreached.begin(), unreached.end());
    paths.clear();
    for (const std::pair<std::vector<std::size_t>, SdfPath>& entry : keyed) {
        paths.push_back(entry.second);
    }
    paths.insert(paths.end(), unreached.begin(), unreached.end());

    return paths;
}

void
buildCameraLines(const GfCamera& camera,
                 double length,
                 std::vector<GfVec3d>* segments)
{
    GfFrustum frustum = camera.GetFrustum();
    const bool orthographic = camera.GetProjection() == GfCamera::Orthographic;

    length = std::max(length, 1e-6);
    // The authored far clip ends the frustum early when it is closer than the display depth.
    const double farClip = camera.GetClippingRange().GetMax();
    if (farClip > 0. && farClip < length) {
        length = farClip;
    }
    // A perspective frustum's near plane only sets where its sides start; the sides are drawn from
    // the apex, so any small near gives the same far rectangle.
    frustum.SetNearFar(GfRange1d(orthographic ? 0. : length * 1e-3, length));
    const std::vector<GfVec3d> c = frustum.ComputeCorners();
    if (c.size() != 8) {
        return;
    }
    const GfMatrix4d identity(1.);
    const GfVec3d apex = frustum.GetPosition();

    // The far rectangle: left bottom, right bottom, left top, right top.
    addSegment(identity, c[4], c[5], segments);
    addSegment(identity, c[5], c[7], segments);
    addSegment(identity, c[7], c[6], segments);
    addSegment(identity, c[6], c[4], segments);
    for (int i = 0; i < 4; ++i) {
        if (orthographic) {
            addSegment(identity, c[i], c[i + 4], segments);
        } else {
            addSegment(identity, apex, c[i + 4], segments);
        }
    }
    if (orthographic) {
        addSegment(identity, c[0], c[1], segments);
        addSegment(identity, c[1], c[3], segments);
        addSegment(identity, c[3], c[2], segments);
        addSegment(identity, c[2], c[0], segments);
    }
    // The up marker: a triangle on the far rectangle's top edge.
    const GfVec3d topLeft = c[6];
    const GfVec3d topRight = c[7];
    const GfVec3d up = (c[6] - c[4]) * 0.25;
    const GfVec3d topMid = (topLeft + topRight) * 0.5;
    const GfVec3d half = (topRight - topLeft) * 0.2;
    addSegment(identity, topMid - half, topMid + up, segments);
    addSegment(identity, topMid + up, topMid + half, segments);
    addSegment(identity, topMid + half, topMid - half, segments);
} // buildCameraLines

void
buildLightLines(const UsdPrim& prim,
                GuideKindEnum kind,
                const GfMatrix4d& localToWorld,
                UsdTimeCode time,
                double length,
                std::vector<GfVec3d>* segments)
{
    const GfMatrix4d& m = localToWorld;
    const GfVec3d o(0., 0., 0.);
    const GfVec3d x(1., 0., 0.), y(0., 1., 0.), z(0., 0., 1.);
    const double minSize = kMinLightSize;

    switch (kind) {
    case eGuideKindCamera:
    case eGuideKindVolume:
        break;
    case eGuideKindDistantLight: {
        // A disc of parallel rays shining down -Z.
        const double r = length * 0.15;
        addCircle(m, o, x, y, r, segments);
        addArrow(m, o, -z, length * 0.6, segments);
        for (int i = 0; i < 4; ++i) {
            const double a = i * M_PI * 0.5;
            const GfVec3d start = (x * std::cos(a) + y * std::sin(a)) * r;
            addSegment(m, start, start - z * length * 0.4, segments);
        }
        break;
    }
    case eGuideKindSphereLight: {
        const double r = std::max(attributeValue<float>(UsdLuxSphereLight(prim).GetRadiusAttr(), time, 0.5), minSize);
        addCircle(m, o, x, y, r, segments);
        addCircle(m, o, y, z, r, segments);
        addCircle(m, o, z, x, r, segments);
        break;
    }
    case eGuideKindRectLight: {
        const UsdLuxRectLight light(prim);
        const double w = std::max(attributeValue<float>(light.GetWidthAttr(), time, 1.), minSize) * 0.5;
        const double h = std::max(attributeValue<float>(light.GetHeightAttr(), time, 1.), minSize) * 0.5;
        const GfVec3d lb(-w, -h, 0.), rb(w, -h, 0.), rt(w, h, 0.), lt(-w, h, 0.);
        addSegment(m, lb, rb, segments);
        addSegment(m, rb, rt, segments);
        addSegment(m, rt, lt, segments);
        addSegment(m, lt, lb, segments);
        addSegment(m, lb, rt, segments);
        addSegment(m, rb, lt, segments);
        addArrow(m, o, -z, std::max(std::min(w, h), length * 0.25), segments);
        break;
    }
    case eGuideKindPortalLight: {
        const UsdLuxPortalLight light(prim);
        const double w = std::max(attributeValue<float>(light.GetWidthAttr(), time, 1.), minSize) * 0.5;
        const double h = std::max(attributeValue<float>(light.GetHeightAttr(), time, 1.), minSize) * 0.5;
        const GfVec3d lb(-w, -h, 0.), rb(w, -h, 0.), rt(w, h, 0.), lt(-w, h, 0.);
        addSegment(m, lb, rb, segments);
        addSegment(m, rb, rt, segments);
        addSegment(m, rt, lt, segments);
        addSegment(m, lt, lb, segments);
        const double tick = std::min(w, h) * 0.4;
        addSegment(m, GfVec3d(0., -h, 0.), GfVec3d(0., -h + tick, 0.), segments);
        addSegment(m, GfVec3d(0., h, 0.), GfVec3d(0., h - tick, 0.), segments);
        addSegment(m, GfVec3d(-w, 0., 0.), GfVec3d(-w + tick, 0., 0.), segments);
        addSegment(m, GfVec3d(w, 0., 0.), GfVec3d(w - tick, 0., 0.), segments);
        break;
    }
    case eGuideKindDiskLight: {
        const double r = std::max(attributeValue<float>(UsdLuxDiskLight(prim).GetRadiusAttr(), time, 0.5), minSize);
        addCircle(m, o, x, y, r, segments);
        addArrow(m, o, -z, std::max(r, length * 0.25), segments);
        break;
    }
    case eGuideKindCylinderLight: {
        const UsdLuxCylinderLight light(prim);
        const double r = std::max(attributeValue<float>(light.GetRadiusAttr(), time, 0.5), minSize);
        const double half = std::max(attributeValue<float>(light.GetLengthAttr(), time, 1.), minSize) * 0.5;
        addCircle(m, x * half, y, z, r, segments);
        addCircle(m, -x * half, y, z, r, segments);
        for (int i = 0; i < 4; ++i) {
            const double a = i * M_PI * 0.5;
            const GfVec3d rim = (y * std::cos(a) + z * std::sin(a)) * r;
            addSegment(m, rim - x * half, rim + x * half, segments);
        }
        break;
    }
    case eGuideKindDomeLight: {
        // A dome icon at the origin: the horizon and two arcs over the +Y pole.
        const double r = length * 0.25;
        addCircle(m, o, x, z, r, segments);
        addArc(m, o, x, y, r, 0., M_PI, segments);
        addArc(m, o, z, y, r, 0., M_PI, segments);
        break;
    }
    case eGuideKindOtherLight: {
        const double r = length * 0.1;
        addSegment(m, -x * r, x * r, segments);
        addSegment(m, -y * r, y * r, segments);
        addSegment(m, -z * r, z * r, segments);
        break;
    }
    } // switch

    if (prim.HasAPI<UsdLuxShapingAPI>()) {
        const UsdLuxShapingAPI shaping(prim);
        const double angle = attributeValue<float>(shaping.GetShapingConeAngleAttr(), time, 90.);
        if ((angle >= 0.) && (angle < 90.)) {
            const double softness = std::min(std::max(attributeValue<float>(shaping.GetShapingConeSoftnessAttr(), time, 0.), 0.), 1.);
            const GfVec3d centre = -z * length;
            const double radius = length * std::tan(angle * M_PI / 180.);
            addCircle(m, centre, x, y, radius, segments);
            for (int i = 0; i < 4; ++i) {
                const double a = i * M_PI * 0.5;
                addSegment(m, o, centre + (x * std::cos(a) + y * std::sin(a)) * radius, segments);
            }
            // The light falls off between the cone angle scaled by one less the softness, and the angle.
            const double inner = length * std::tan(angle * (1. - softness) * M_PI / 180.);
            if ((softness > 0.) && (inner > 0.)) {
                addDashedCircle(m, centre, x, y, inner, segments);
            }
        }
    }
} // buildLightLines

std::vector<Guide>
buildGuides(const UsdStageRefPtr& stage,
            const std::vector<GuidePrim>& prims,
            UsdTimeCode time,
            double length,
            VolumeFileBounds* volumeFiles)
{
    std::vector<Guide> guides;

    if (!stage) {
        return guides;
    }
    UsdGeomXformCache xformCache(time);
    guides.reserve(prims.size());
    for (const GuidePrim& source : prims) {
        const UsdPrim prim = stage->GetPrimAtPath(source.path);
        if (!prim) {
            continue;
        }
        const UsdGeomImageable imageable(prim);
        if (imageable && imageable.ComputeVisibility(time) == UsdGeomTokens->invisible) {
            continue;
        }
        Guide guide;
        guide.path = source.path.GetString();
        guide.kind = source.kind;
        const GfMatrix4d localToWorld = xformCache.GetLocalToWorldTransform(prim);
        if (source.kind == eGuideKindVolume) {
            const GfRange3d box = computeVolumeLocalBounds(prim, time, volumeFiles);
            buildBoxLines(box, localToWorld, &guide.segments);
            if (!box.IsEmpty()) {
                guide.bounds = GfBBox3d(box, localToWorld);
            }
        } else if (source.kind == eGuideKindCamera) {
            GfCamera camera = UsdGeomCamera(prim).GetCamera(time);
            camera.SetTransform(localToWorld);
            buildCameraLines(camera, length, &guide.segments);
        } else {
            buildLightLines(prim, source.kind, localToWorld, time, length, &guide.segments);
        }
        if (!guide.segments.empty()) {
            guides.push_back(std::move(guide));
        }
    }

    return guides;
} // buildGuides

int
hitTest(const SceneGizmo::View& view,
        const std::vector<Guide>& guides,
        const GfVec2d& pixel,
        const std::string& skipPath,
        GfVec3d* world,
        double maxDepth)
{
    int best = -1;
    double bestDistance = kHitTolerancePixels;

    for (std::size_t g = 0; g < guides.size(); ++g) {
        const Guide& guide = guides[g];
        if ((guide.path == skipPath) || (guide.kind == eGuideKindVolume)) {
            continue;
        }
        for (std::size_t k = 0; k + 1 < guide.segments.size(); k += 2) {
            const GfVec3d& wa = guide.segments[k];
            const GfVec3d& wb = guide.segments[k + 1];
            GfVec2d a, b;
            if (!SceneGizmo::project(view, wa, &a) || !SceneGizmo::project(view, wb, &b)) {
                continue;
            }
            double t;
            const double distance = distanceToSegment(pixel, a, b, &t);
            if (distance > bestDistance) {
                continue;
            }
            // t runs evenly on screen; undo the perspective divide to find it along the line.
            const double inverseA = 1. / clipW(view, wa);
            const double inverseB = 1. / clipW(view, wb);
            const double s = t * inverseB / ((1. - t) * inverseA + t * inverseB);
            const GfVec3d at = wa + (wb - wa) * s;
            if (view.viewProjection.Transform(at)[2] > maxDepth) {
                continue;
            }
            bestDistance = distance;
            best = (int)g;
            if (world) {
                *world = at;
            }
        }
    }

    return best;
} // hitTest

std::vector<int>
guidesInRect(const SceneGizmo::View& view,
             const std::vector<Guide>& guides,
             const GfVec2d& lo,
             const GfVec2d& hi,
             const std::string& skipPath)
{
    std::vector<int> hits;

    for (std::size_t g = 0; g < guides.size(); ++g) {
        const Guide& guide = guides[g];
        if (guide.path == skipPath) {
            continue;
        }
        for (std::size_t k = 0; k + 1 < guide.segments.size(); k += 2) {
            GfVec2d a, b;
            if (SceneGizmo::project(view, guide.segments[k], &a) && SceneGizmo::project(view, guide.segments[k + 1], &b)
                && segmentMeetsRect(a, b, lo, hi)) {
                hits.push_back((int)g);
                break;
            }
        }
    }

    return hits;
}

std::vector<int>
servedVolumesInRect(const SceneGizmo::View& view,
                    const std::vector<ServedVolume>& volumes,
                    const std::vector<int>& shown,
                    const GfVec2d& lo,
                    const GfVec2d& hi)
{
    std::vector<int> hits;
    std::vector<GfVec3d> segments;

    for (const int v : shown) {
        const ServedVolume& volume = volumes[std::size_t(v)];
        if (volume.box.IsEmpty() || !volume.instances) {
            continue;
        }
        bool hit = false;
        for (const GfMatrix4d& localToWorld : *volume.instances) {
            segments.clear();
            buildBoxLines(volume.box, localToWorld, &segments);
            for (std::size_t k = 0; k + 1 < segments.size(); k += 2) {
                GfVec2d a, b;
                if (SceneGizmo::project(view, segments[k], &a) && SceneGizmo::project(view, segments[k + 1], &b) && segmentMeetsRect(a, b, lo, hi)) {
                    hit = true;
                    break;
                }
            }
            if (hit) {
                hits.push_back(v);
                break;
            }
        }
    }

    return hits;
}

namespace {
    // Whether ray meets bounds ahead of its origin nearer than *best, which it then becomes, with
    // the points where it enters and leaves.
    bool
    enterNearer(const GfRay& ray,
                const GfBBox3d& bounds,
                double* best,
                GfVec3d* enter,
                GfVec3d* exit)
    {
        double near = 0., far = 0.;
        if (!ray.Intersect(bounds, &near, &far) || (far < 0.)) {
            return false;
        }
        near = std::max(near, 0.);
        if (near >= *best) {
            return false;
        }
        *best = near;
        *enter = ray.GetPoint(near);
        *exit = ray.GetPoint(far);

        return true;
    }
} // anonymous namespace

int
hitVolume(const GfRay& ray,
          const std::vector<ServedVolume>& volumes,
          const std::vector<int>& shown,
          GfVec3d* enter,
          GfVec3d* exit,
          double* distance)
{
    int best = -1;
    double bestEnter = std::numeric_limits<double>::infinity();

    for (const int v : shown) {
        const ServedVolume& volume = volumes[std::size_t(v)];
        if (volume.box.IsEmpty() || !volume.instances) {
            continue;
        }
        for (const GfMatrix4d& localToWorld : *volume.instances) {
            if (enterNearer(ray, GfBBox3d(volume.box, localToWorld), &bestEnter, enter, exit)) {
                best = v;
            }
        }
    }
    if (distance) {
        *distance = bestEnter;
    }

    return best;
}

int
hitVolume(const GfRay& ray,
          const std::vector<Guide>& guides,
          GfVec3d* enter,
          GfVec3d* exit,
          double* distance)
{
    int best = -1;
    double bestEnter = std::numeric_limits<double>::infinity();

    for (std::size_t g = 0; g < guides.size(); ++g) {
        const Guide& guide = guides[g];
        if ((guide.kind != eGuideKindVolume) || guide.bounds.GetRange().IsEmpty()) {
            continue;
        }
        if (enterNearer(ray, guide.bounds, &bestEnter, enter, exit)) {
            best = (int)g;
        }
    }
    if (distance) {
        *distance = bestEnter;
    }

    return best;
}

namespace {

    // Sets *out to @p value's elements as T when it holds an array of From.
    template <typename T, typename From>
    bool
    convertedArray(const VtValue& value,
                   VtArray<T>* out)
    {
        if (!value.IsHolding<VtArray<From>>()) {
            return false;
        }
        const VtArray<From>& from = value.UncheckedGet<VtArray<From>>();
        out->clear();
        out->reserve(from.size());
        for (const From& f : from) {
            out->push_back(T(f));
        }

        return true;
    }

    // The flattened value of the instance-rate primvar @p name of @p instancer as an array of T, from
    // whichever element type Hydra holds it in; empty when it is absent.
    template <typename T, typename... From>
    VtArray<T>
    instancePrimvar(const HdContainerDataSourceHandle& instancer,
                    const TfToken& name)
    {
        VtArray<T> out;
        const HdSampledDataSourceHandle source = HdPrimvarsSchema::GetFromParent(instancer).GetPrimvar(name).GetFlattenedPrimvarValue();
        if (source) {
            const VtValue value = source->GetValue(0.f);
            (void)(convertedArray<T, T>(value, &out) || ... || convertedArray<T, From>(value, &out));
        }

        return out;
    }

    // The world transforms Storm draws the prim at @p path with, one per instance, given @p local, the
    // prim's own xform. Each instancer it is instanced by applies, after @p local, the transform of an
    // instance (instanceTransforms, then scale, rotation and translation) and then its own xform, and
    // is itself drawn through the instancers it is instanced by (hdSt/shaders/instancing.glslfx). Storm
    // takes the first instancer of instancedBy only.
    std::vector<GfMatrix4d>
    drawnTransforms(const HdSceneIndexBase& index,
                    const SdfPath& path,
                    const HdContainerDataSourceHandle& dataSource,
                    const GfMatrix4d& local)
    {
        VtArray<SdfPath> instancers;
        if (const HdPathArrayDataSourceHandle paths = HdInstancedBySchema::GetFromParent(dataSource).GetPaths()) {
            instancers = paths->GetTypedValue(0.f);
        }
        if (instancers.empty()) {
            return std::vector<GfMatrix4d>(1, local);
        }
        const SdfPath instancerPath = instancers.cfront();
        const HdSceneIndexPrim instancer = index.GetPrim(instancerPath);
        if (!instancer.dataSource) {
            return std::vector<GfMatrix4d>();
        }
        HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(instancer.dataSource);
        const VtIntArray instances = topology.ComputeInstanceIndicesForProto(path);
        const VtMatrix4dArray transforms = instancePrimvar<GfMatrix4d, GfMatrix4f>(instancer.dataSource, HdInstancerTokens->instanceTransforms);
        const VtVec3dArray scales = instancePrimvar<GfVec3d, GfVec3f, GfVec3h>(instancer.dataSource, HdInstancerTokens->instanceScales);
        const VtQuatdArray rotations = instancePrimvar<GfQuatd, GfQuatf, GfQuath>(instancer.dataSource, HdInstancerTokens->instanceRotations);
        const VtVec3dArray translations = instancePrimvar<GfVec3d, GfVec3f, GfVec3h>(instancer.dataSource, HdInstancerTokens->instanceTranslations);
        GfMatrix4d instancerXform(1.);
        if (const HdMatrixDataSourceHandle matrix = HdXformSchema::GetFromParent(instancer.dataSource).GetMatrix()) {
            instancerXform = matrix->GetTypedValue(0.f);
        }
        const std::vector<GfMatrix4d> outer = drawnTransforms(index, instancerPath, instancer.dataSource, instancerXform);

        std::vector<GfMatrix4d> drawn;
        drawn.reserve(instances.size() * outer.size());
        for (const int i : instances) {
            if (i < 0) {
                continue;
            }
            const std::size_t k = std::size_t(i);
            GfMatrix4d m = local;
            if (k < transforms.size()) {
                m *= transforms[k];
            }
            if (k < scales.size()) {
                m *= GfMatrix4d(1.).SetScale(scales[k]);
            }
            if (k < rotations.size()) {
                m *= GfMatrix4d(1.).SetRotate(rotations[k]);
            }
            if (k < translations.size()) {
                m *= GfMatrix4d(1.).SetTranslate(translations[k]);
            }
            for (const GfMatrix4d& o : outer) {
                drawn.push_back(m * o);
            }
        }

        return drawn;
    }

} // namespace

std::vector<GfMatrix4d>
drawnTransforms(const HdSceneIndexBase& index,
                const SdfPath& path)
{
    const HdSceneIndexPrim prim = index.GetPrim(path);
    if (!prim.dataSource) {
        return std::vector<GfMatrix4d>();
    }
    GfMatrix4d local(1.);
    if (const HdMatrixDataSourceHandle matrix = HdXformSchema::GetFromParent(prim.dataSource).GetMatrix()) {
        local = matrix->GetTypedValue(0.f);
    }

    return drawnTransforms(index, path, prim.dataSource, local);
}

bool
collectServedVolume(const HdSceneIndexBase& index,
                    const SdfPath& path,
                    ServedVolume* volume)
{
    const HdSceneIndexPrim prim = index.GetPrim(path);
    if ((prim.primType != HdPrimTypeTokens->volume) || !prim.dataSource) {
        return false;
    }
    if (const HdBoolDataSourceHandle visibility = HdVisibilitySchema::GetFromParent(prim.dataSource).GetVisibility()) {
        if (!visibility->GetTypedValue(0.f)) {
            return false;
        }
    }
    std::vector<FieldFile> files;
    const HdVolumeFieldBindingSchema binding = HdVolumeFieldBindingSchema::GetFromParent(prim.dataSource);
    for (const TfToken& name : binding.GetVolumeFieldBindingNames()) {
        const HdPathDataSourceHandle target = binding.GetVolumeFieldBinding(name);
        if (!target) {
            continue;
        }
        const HdSceneIndexPrim field = index.GetPrim(target->GetTypedValue(0.f));
        const HdVolumeFieldSchema schema = HdVolumeFieldSchema::GetFromParent(field.dataSource);
        const HdAssetPathDataSourceHandle filePath = schema.GetFilePath();
        if (!filePath) {
            continue;
        }
        FieldFile file;
        file.path = filePath->GetTypedValue(0.f).GetResolvedPath();
        if (file.path.empty()) {
            continue;
        }
        if (const HdTokenDataSourceHandle fieldName = schema.GetFieldName()) {
            file.gridName = fieldName->GetTypedValue(0.f).GetString();
        }
        if (const HdIntDataSourceHandle fieldIndex = schema.GetFieldIndex()) {
            file.gridIndex = fieldIndex->GetTypedValue(0.f);
        }
        files.push_back(std::move(file));
    }
    if (files.empty()) {
        return false;
    }
    GfMatrix4d local(1.);
    if (const HdMatrixDataSourceHandle matrix = HdXformSchema::GetFromParent(prim.dataSource).GetMatrix()) {
        local = matrix->GetTypedValue(0.f);
    }
    std::vector<GfMatrix4d> instances = drawnTransforms(index, path, prim.dataSource, local);
    if (instances.empty()) {
        return false;
    }
    const SdfPath origin = HdPrimOriginSchema::GetFromParent(prim.dataSource).GetOriginPath(HdPrimOriginSchemaTokens->scenePath);
    volume->path = origin.IsEmpty() ? path.GetString() : origin.GetString();
    volume->box = GfRange3d();
    volume->files = std::move(files);
    volume->instances = std::make_shared<const std::vector<GfMatrix4d>>(std::move(instances));

    return true;
}

void
appendServedVolumeGuides(const ServedVolume& volume,
                         std::vector<Guide>* guides)
{
    if (volume.box.IsEmpty() || !volume.instances) {
        return;
    }
    for (const GfMatrix4d& localToWorld : *volume.instances) {
        Guide guide;
        guide.path = volume.path;
        guide.kind = eGuideKindVolume;
        buildBoxLines(volume.box, localToWorld, &guide.segments);
        guide.bounds = GfBBox3d(volume.box, localToWorld);
        guides->push_back(std::move(guide));
    }
}
} // namespace SceneGuides

NATRON_NAMESPACE_EXIT
