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

#include "GeoPaintMeshSource.h"

#include <algorithm>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <QString>

#ifdef emit
#define NATRON_GEOPAINTMESHSOURCE_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/meshTopology.h>
#include <pxr/imaging/hd/meshUtil.h>
#include <pxr/imaging/hd/types.h>
#ifdef NATRON_GEOPAINTMESHSOURCE_RESTORE_EMIT
#undef NATRON_GEOPAINTMESHSOURCE_RESTORE_EMIT
#define emit
#endif

#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDTexturePaintCache.h"
#include "Engine/SceneLoadSet.h"

NATRON_NAMESPACE_ENTER

PXR_NAMESPACE_USING_DIRECTIVE

struct GeoPaintMeshSource::Data {
    // A mesh prim GeoUsdConvert makes.
    struct Partition {
        SdfPath path;
        // Its polygons' offsets, in face order.
        std::vector<GeoOffset> primitives;
        // Per face, whether the group selects it.
        std::vector<char> selected;
        std::size_t selectedCount = 0;
    };

    GeoDetailConstPtr detail;
    // In the converted stage's traversal order.
    std::vector<Partition> partitions;
    std::unordered_map<SdfPath, std::size_t, SdfPath::Hash> partitionByPath;
    // `uv` when it gives st, that is of a class other than detail.
    const GeoAttribute* uv = nullptr;
    GeoAttribClassEnum uvClass = eGeoAttribClassPoint;
    const GeoAttribute* cd = nullptr;
    GeoAttribClassEnum cdClass = eGeoAttribClassPoint;
    std::shared_ptr<UsdPaintMeshSource::Scene> camera;
    U64 sceneHash = 0;

    const Partition* find(const SdfPath& path) const
    {
        const auto it = partitionByPath.find(path);

        return (it == partitionByPath.end()) ? nullptr : &partitions[it->second];
    }
};

namespace {
// GeoUsdConvert's order: the first class holding a usable attribute of the name is what it exports.
const GeoAttribute*
findExported(const GeoDetail& detail,
             const char* name,
             int minTuple,
             int maxTuple,
             GeoAttribClassEnum* cls)
{
    const GeoAttribClassEnum order[] = { eGeoAttribClassDetail, eGeoAttribClassPrimitive, eGeoAttribClassPoint, eGeoAttribClassVertex };
    for (GeoAttribClassEnum c : order) {
        const GeoAttribute* a = detail.findAttribute(c, name);
        if (a && geoIsNumeric(*a) && (a->tupleSize() >= minTuple) && (a->tupleSize() <= maxTuple)) {
            *cls = c;

            return a;
        }
    }

    return nullptr;
}

GfVec2f
readUv(const GeoAttribute& uv,
       std::size_t offset)
{
    double values[GeoAttribute::kMaxTupleSize];
    geoReadNumeric(uv, offset, std::span<double>(values, (std::size_t)uv.tupleSize()));

    return GfVec2f((float)values[0], (float)values[1]);
}

GfVec3f
readVec3(const GeoAttribute& attribute,
         std::size_t offset)
{
    double values[GeoAttribute::kMaxTupleSize];
    geoReadNumeric(attribute, offset, std::span<double>(values, (std::size_t)attribute.tupleSize()));

    return GfVec3f((float)values[0], (float)values[1], (float)values[2]);
}

const char*
primitiveTypeName(GeoPrimitiveTypeEnum type)
{
    switch (type) {
    case eGeoPrimitivePolygon:
        return "polygon";
    case eGeoPrimitivePolyline:
        return "polyline";
    case eGeoPrimitivePackedGeometry:
        return "packed geometry";
    case eGeoPrimitivePackedUSD:
        return "packed USD";
    }

    return "unknown";
}

/**
 * Fills *mesh with the polygons of partition, only its selected ones when selectedOnly, as
 * SceneRaster::triangulateMesh() reads the prim GeoUsdConvert writes for it, with st from uv
 * when given. *corners, when given, gets each triangle's corner vertex offsets.
 **/
void
buildMesh(const GeoDetail& d,
          const GeoPaintMeshSource::Data::Partition& partition,
          bool selectedOnly,
          const GeoAttribute* uv,
          GeoAttribClassEnum uvClass,
          SceneRaster::TriangulatedMesh* mesh,
          std::vector<std::array<GeoOffset, 3>>* corners)
{
    VtIntArray counts;
    std::vector<GeoOffset> vertices;
    std::vector<std::size_t> faceStarts;
    counts.reserve(partition.primitives.size());
    faceStarts.reserve(partition.primitives.size());
    for (GeoOffset primitive : partition.primitives) {
        const GeoVertexRange range = d.primitiveVertices(primitive);
        faceStarts.push_back(vertices.size());
        counts.push_back(int(range.count));
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            vertices.push_back(v);
        }
    }

    // GeoUsdConvert's points: those the partition uses, by ascending offset.
    std::vector<GeoOffset> pointElems;
    pointElems.reserve(vertices.size());
    for (GeoOffset v : vertices) {
        pointElems.push_back(d.vertexPoint(v));
    }
    std::sort(pointElems.begin(), pointElems.end());
    pointElems.erase(std::unique(pointElems.begin(), pointElems.end()), pointElems.end());
    VtIntArray indices(vertices.size());
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        indices[i] = int(std::lower_bound(pointElems.begin(), pointElems.end(), d.vertexPoint(vertices[i])) - pointElems.begin());
    }

    const HdMeshTopology topology(UsdGeomTokens->none, UsdGeomTokens->rightHanded, counts, indices, VtIntArray());
    HdMeshUtil util(&topology, partition.path);
    VtVec3iArray triangles;
    VtIntArray primitiveParams;
    util.ComputeTriangleIndices(&triangles, &primitiveParams);

    // Through the identity world transform the scene reader applies, so that values match it bit
    // for bit (it turns -0 into +0).
    const GfMatrix4d toWorld(1.);
    const GeoAttribute& position = d.position();
    std::vector<GfVec3f> worldPoints(pointElems.size());
    for (std::size_t i = 0; i < pointElems.size(); ++i) {
        const GfVec3f local = readVec3(position, (std::size_t)pointElems[i]);
        worldPoints[i] = GfVec3f(toWorld.Transform(GfVec3d(local)));
    }

    VtVec2fArray faceVaryingSt;
    bool haveSt = uv != nullptr;
    if (haveSt && (uvClass == eGeoAttribClassVertex)) {
        VtVec2fArray st(vertices.size());
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            st[i] = readUv(*uv, (std::size_t)vertices[i]);
        }
        VtValue triangulated;
        const HdMeshComputationResult result = util.ComputeTriangulatedFaceVaryingPrimvar(st.cdata(), (int)st.size(), HdTypeFloatVec2, &triangulated);
        if (result == HdMeshComputationResult::Success) {
            faceVaryingSt = triangulated.Get<VtVec2fArray>();
        } else if (result == HdMeshComputationResult::Unchanged) {
            faceVaryingSt = st;
        }
        haveSt = faceVaryingSt.size() == triangles.size() * 3;
    }

    mesh->path = partition.path;
    mesh->worldPoints = worldPoints;
    mesh->triangles.clear();
    mesh->faceIndices.clear();
    mesh->normals.clear();
    mesh->st.clear();
    mesh->hasSt.clear();
    if (corners) {
        corners->clear();
    }

    int lastFace = -1;
    int fanIndex = 0;
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        const int face = HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(primitiveParams[t]);
        fanIndex = (face == lastFace) ? (fanIndex + 1) : 0;
        lastFace = face;
        if ((face < 0) || ((std::size_t)face >= partition.primitives.size())) {
            continue;
        }
        if (selectedOnly && !partition.selected[(std::size_t)face]) {
            continue;
        }
        const GfVec3i& tri = triangles[t];
        bool valid = true;
        for (int k = 0; k < 3; ++k) {
            valid = valid && (tri[k] >= 0) && ((std::size_t)tri[k] < worldPoints.size());
        }
        if (!valid) {
            continue;
        }
        const GfVec3f world[3] = { worldPoints[tri[0]], worldPoints[tri[1]], worldPoints[tri[2]] };
        const GfVec3f normal = GfCross(world[1] - world[0], world[2] - world[0]);
        const float length = normal.GetLength();
        mesh->triangles.push_back(tri);
        mesh->faceIndices.push_back(face);
        mesh->normals.push_back((length > 0.f) ? normal / length : GfVec3f(0.f));
        if (haveSt) {
            for (int k = 0; k < 3; ++k) {
                switch (uvClass) {
                case eGeoAttribClassVertex:
                    mesh->st.push_back(faceVaryingSt[t * 3 + k]);
                    break;
                case eGeoAttribClassPoint:
                    mesh->st.push_back(readUv(*uv, (std::size_t)pointElems[(std::size_t)tri[k]]));
                    break;
                case eGeoAttribClassPrimitive:
                    mesh->st.push_back(readUv(*uv, (std::size_t)partition.primitives[(std::size_t)face]));
                    break;
                case eGeoAttribClassDetail:
                    mesh->st.push_back(readUv(*uv, 0));
                    break;
                }
            }
            mesh->hasSt.push_back(1);
        }
        if (corners) {
            const std::size_t start = faceStarts[(std::size_t)face];
            const std::size_t count = (std::size_t)counts[(std::size_t)face];
            const std::size_t fan[3] = { 0, (std::size_t)fanIndex + 1, (std::size_t)fanIndex + 2 };
            std::array<GeoOffset, 3> triangleCorners;
            for (int k = 0; k < 3; ++k) {
                std::size_t local = fan[k];
                // A triangulation other than the fan this expects still names its corners by point.
                if ((local >= count) || (indices[start + local] != tri[k])) {
                    for (local = 0; (local < count) && (indices[start + local] != tri[k]); ++local) {
                    }
                    local = std::min(local, count - 1);
                }
                triangleCorners[(std::size_t)k] = vertices[start + local];
            }
            corners->push_back(triangleCorners);
        }
    }
} // buildMesh
} // anonymous namespace

bool
GeoPaintMeshSource::create(const GeoDetailConstPtr& detail,
                           const std::string& group,
                           const ScenePayload& cameraScene,
                           double frame,
                           double fps,
                           const TfToken& stName,
                           std::shared_ptr<const GeoPaintMeshSource>* source,
                           std::string* error)
{
    source->reset();
    if (!detail) {
        return true;
    }
    const GeoDetail& d = *detail;

    GeoElementMask mask;
    if (!geoSelectGroupAs(d, group, eGeoSelectionClassPrimitives, &mask, error)) {
        return false;
    }
    auto isSelected = [&mask](std::size_t offset) {
        return (offset < mask.size()) && mask[offset];
    };

    ContentHasher hasher;
    hasher.appendU64(d.contentHash());
    hasher.appendString(group);
    std::size_t notPolygons = 0;
    std::vector<GeoPrimitiveTypeEnum> otherTypes;
    std::vector<std::size_t> selection;
    for (std::size_t offset : geoLiveOffsets(d.primitiveMap())) {
        if (!isSelected(offset)) {
            continue;
        }
        selection.push_back(offset);
        const GeoPrimitiveTypeEnum type = d.primitiveType(GeoOffset(offset));
        if (type != eGeoPrimitivePolygon) {
            ++notPolygons;
            if (std::find(otherTypes.begin(), otherTypes.end(), type) == otherTypes.end()) {
                otherTypes.push_back(type);
            }
        }
    }
    if (notPolygons > 0) {
        std::string types;
        for (GeoPrimitiveTypeEnum type : otherTypes) {
            types += (types.empty() ? "" : ", ") + std::string(primitiveTypeName(type));
        }
        const QString typeList = QString::fromStdString(types);
        const QString message = (notPolygons == 1) ? EffectInstance::tr("1 selected primitive is not a polygon (%1)").arg(typeList)
                                                   : EffectInstance::tr("%1 selected primitives are not polygons (%2)").arg(notPolygons).arg(typeList);
        *error = message.toStdString();

        return false;
    }
    hasher.appendU64((U64)selection.size());
    for (std::size_t offset : selection) {
        hasher.appendU64((U64)offset);
    }

    std::shared_ptr<Data> data = std::make_shared<Data>();
    data->detail = detail;
    {
        const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
        std::unordered_set<std::size_t> seen;
        convert.visitSpecs([&](const SdfPath& path) {
            const int index = convert.specPartition(path);
            if ((index < 0) || (convert.partitionKind((std::size_t)index) != eGeoUsdPrimMesh) || (convert.partitionPath((std::size_t)index) != path)) {
                return true;
            }
            if (!seen.insert((std::size_t)index).second) {
                return true;
            }
            Data::Partition partition;
            partition.path = path;
            for (std::size_t offset : convert.partitionPrimitives((std::size_t)index)) {
                partition.primitives.push_back(GeoOffset(offset));
                const bool selected = isSelected(offset);
                partition.selected.push_back(selected ? 1 : 0);
                partition.selectedCount += selected ? 1 : 0;
            }
            data->partitionByPath[path] = data->partitions.size();
            data->partitions.push_back(std::move(partition));

            return true;
        });
    }
    std::size_t selectedPolygons = 0;
    for (const Data::Partition& partition : data->partitions) {
        selectedPolygons += partition.selectedCount;
    }

    GeoAttribClassEnum uvClass = eGeoAttribClassPoint;
    const GeoAttribute* uv = findExported(d, "uv", 2, 3, &uvClass);
    if (!stName.IsEmpty() && (selectedPolygons > 0)) {
        if (!uv) {
            const QString message = (selectedPolygons == 1) ? EffectInstance::tr("1 selected polygon has no uv attribute: add one with GeoUVProject or GeoUVFlatten")
                                                            : EffectInstance::tr("%1 selected polygons have no uv attribute: add one with GeoUVProject or GeoUVFlatten").arg(selectedPolygons);
            *error = message.toStdString();

            return false;
        }
        // The scene reader rejects a constant st, which is what a detail uv becomes.
        if (uvClass == eGeoAttribClassDetail) {
            const QString message = (selectedPolygons == 1) ? EffectInstance::tr("1 selected polygon has no uv attribute (uv is a detail attribute): add one with GeoUVProject or GeoUVFlatten")
                                                            : EffectInstance::tr("%1 selected polygons have no uv attribute (uv is a detail attribute): add one with GeoUVProject or GeoUVFlatten").arg(selectedPolygons);
            *error = message.toStdString();

            return false;
        }
    }
    if (uv && (uvClass != eGeoAttribClassDetail)) {
        data->uv = uv;
        data->uvClass = uvClass;
    }
    data->cd = findExported(d, "Cd", 3, 3, &data->cdClass);

    UsdTimeCode timeCode(frame);
    if (!cameraScene.isEmpty()) {
        data->camera = std::make_shared<UsdPaintMeshSource::Scene>();
        data->camera->payload = cameraScene;
        data->camera->lease = SceneQueryPool::instance().borrow(cameraScene, SceneLoadSet::everything(), error);
        if (!data->camera->lease.getStage()) {
            if (error->empty()) {
                *error = EffectInstance::tr("USD could not compose the camera scene.").toStdString();
            }

            return false;
        }
        timeCode = UsdTimeCode(SceneOps::frameToTimeCode(cameraScene, frame, fps));
    }
    hasher.appendU64(cameraScene.isEmpty() ? 0 : cameraScene.getStackHash());
    data->sceneHash = hasher.finalize();

    std::vector<SdfPath> targets;
    if (!stName.IsEmpty()) {
        for (const Data::Partition& partition : data->partitions) {
            if (partition.selectedCount > 0) {
                targets.push_back(partition.path);
            }
        }
    }
    *source = std::make_shared<GeoPaintMeshSource>(data, targets, stName, timeCode);

    return true;
} // GeoPaintMeshSource::create

GeoPaintMeshSource::GeoPaintMeshSource(const std::shared_ptr<const Data>& data,
                                       const std::vector<SdfPath>& targets,
                                       const TfToken& stName,
                                       UsdTimeCode time)
    : PaintMeshSource(targets, stName, time, data->sceneHash)
    , _data(data)
    , _corners(targets.size())
{
}

GeoPaintMeshSource::~GeoPaintMeshSource()
{
}

const GeoDetailConstPtr&
GeoPaintMeshSource::detail() const
{
    return _data->detail;
}

bool
GeoPaintMeshSource::hasCd() const
{
    return _data->cd != nullptr;
}

GfVec3f
GeoPaintMeshSource::cornerBase(std::size_t i,
                               std::size_t triangle,
                               const float* weights) const
{
    const GeoAttribute* cd = _data->cd;
    if (!cd) {
        return GfVec3f(0.f);
    }
    std::shared_ptr<const SceneRaster::TriangulatedMesh> mesh;
    std::string readError;
    if (!triangulate(i, &mesh, &readError) || (triangle >= mesh->faceIndices.size())) {
        return GfVec3f(0.f);
    }
    std::shared_ptr<const std::vector<std::array<GeoOffset, 3>>> corners;
    {
        std::lock_guard<std::mutex> lock(_cornersMutex);
        corners = _corners[i];
    }
    if (!corners || (triangle >= corners->size())) {
        return GfVec3f(0.f);
    }
    const GeoDetail& d = *_data->detail;
    const std::array<GeoOffset, 3>& vertices = (*corners)[triangle];
    switch (_data->cdClass) {
    case eGeoAttribClassDetail:
        return readVec3(*cd, 0);
    case eGeoAttribClassPrimitive:
        return readVec3(*cd, (std::size_t)d.vertexPrimitive(vertices[0]));
    case eGeoAttribClassPoint:
    case eGeoAttribClassVertex: {
        GfVec3f sum(0.f);
        for (int k = 0; k < 3; ++k) {
            const GeoOffset element = (_data->cdClass == eGeoAttribClassPoint) ? d.vertexPoint(vertices[(std::size_t)k]) : vertices[(std::size_t)k];
            sum += weights[k] * readVec3(*cd, (std::size_t)element);
        }

        return sum;
    }
    }

    return GfVec3f(0.f);
} // GeoPaintMeshSource::cornerBase

GfVec3f
GeoPaintMeshSource::constantBaseOf(const SdfPath& /*path*/) const
{
    return USDTexturePaintCache::meshBaseColor(UsdPrim(), time());
}

bool
GeoPaintMeshSource::resolveCamera(const SceneRaster::CameraArgs& args,
                                  GfFrustum* frustum,
                                  std::string* error) const
{
    const UsdStageRefPtr stage = cameraStage();
    if (!args.frustum && !args.explicitCamera && !stage) {
        *error = EffectInstance::tr("There is no camera scene to find the camera %1 in.").arg(QString::fromStdString(args.cameraPath.GetString())).toStdString();

        return false;
    }

    return SceneRaster::cameraFrustum(stage, args, frustum, error);
}

UsdStageRefPtr
GeoPaintMeshSource::cameraStage() const
{
    return _data->camera ? _data->camera->lease.getStage() : UsdStageRefPtr();
}

std::shared_ptr<const PaintMeshSource>
GeoPaintMeshSource::withTargets(const std::vector<SdfPath>& targets,
                                const TfToken& stName) const
{
    return std::make_shared<GeoPaintMeshSource>(_data, targets, stName, time());
}

bool
GeoPaintMeshSource::readTarget(std::size_t i,
                               SceneRaster::TriangulatedMesh* mesh,
                               std::string* error) const
{
    const SdfPath& path = targets()[i];
    const Data::Partition* partition = _data->find(path);
    if (!partition) {
        *error = EffectInstance::tr("%1 is not a mesh of the input geometry.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }
    std::shared_ptr<std::vector<std::array<GeoOffset, 3>>> corners = std::make_shared<std::vector<std::array<GeoOffset, 3>>>();
    buildMesh(*_data->detail, *partition, true, stName().IsEmpty() ? nullptr : _data->uv, _data->uvClass, mesh, corners.get());
    std::lock_guard<std::mutex> lock(_cornersMutex);
    _corners[i] = corners;

    return true;
}

bool
GeoPaintMeshSource::readOccluders(std::vector<SceneRaster::TriangulatedMesh>* meshes,
                                  std::string* /*error*/) const
{
    meshes->clear();
    meshes->resize(_data->partitions.size());
    for (std::size_t p = 0; p < _data->partitions.size(); ++p) {
        buildMesh(*_data->detail, _data->partitions[p], false, nullptr, _data->uvClass, &(*meshes)[p], nullptr);
    }

    return true;
}

bool
GeoPaintMeshSource::readViewMeshes(std::vector<SceneRaster::TriangulatedMesh>* meshes,
                                   std::string* /*error*/) const
{
    meshes->clear();
    for (const Data::Partition& partition : _data->partitions) {
        if (partition.selectedCount == 0) {
            continue;
        }
        meshes->emplace_back();
        buildMesh(*_data->detail, partition, true, stName().IsEmpty() ? nullptr : _data->uv, _data->uvClass, &meshes->back(), nullptr);
    }

    return true;
}

NATRON_NAMESPACE_EXIT
