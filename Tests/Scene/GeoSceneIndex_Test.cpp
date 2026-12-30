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
#include <array>
#include <atomic>
#include <initializer_list>
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoSceneIndex.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Tests/Scene/GeoSceneIndexFixtures.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/hd/basisCurvesSchema.h>
#include <pxr/imaging/hd/basisCurvesTopologySchema.h>
#include <pxr/imaging/hd/extentSchema.h>
#include <pxr/imaging/hd/geomSubsetSchema.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/meshTopologySchema.h>
#include <pxr/imaging/hd/primOriginSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/purposeSchema.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/imaging/hd/volumeFieldBindingSchema.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>
#include <pxr/imaging/hd/xformSchema.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdVol/tokens.h>

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING
using namespace GeoSceneIndexFixtures;

namespace {

std::shared_ptr<GeoUsdConvert>
convertOf(const GeoDetailConstPtr& detail,
          const GeoUsdConvertOptions& options = GeoUsdConvertOptions())
{
    return std::make_shared<GeoUsdConvert>(detail, options);
}

GeoUsdConvertOptions
nativeOptions()
{
    GeoUsdConvertOptions options;
    options.packedMode = eGeoUsdPackedNativeInstances;

    return options;
}

GeoSceneIndexRefPtr
serve(const GeoDetailConstPtr& detail,
      const SdfPath& prefix = SdfPath::AbsoluteRootPath(),
      const GeoUsdConvertOptions& options = GeoUsdConvertOptions())
{
    GeoSceneIndexRefPtr index = GeoSceneIndex::New(prefix);
    index->update(convertOf(detail, options));

    return index;
}

template <typename T>
T
typed(const typename HdTypedSampledDataSource<T>::Handle& source)
{
    return source ? source->GetTypedValue(0.f) : T();
}

VtValue
primvarValue(const HdSceneIndexPrim& prim,
             const TfToken& name)
{
    const HdPrimvarSchema primvar = HdPrimvarsSchema::GetFromParent(prim.dataSource).GetPrimvar(name);
    const HdSampledDataSourceHandle value = primvar.GetPrimvarValue();

    return value ? value->GetValue(0.f) : VtValue();
}

TfToken
interpolationOf(const HdSceneIndexPrim& prim,
                const TfToken& name)
{
    return typed<TfToken>(HdPrimvarsSchema::GetFromParent(prim.dataSource).GetPrimvar(name).GetInterpolation());
}

TfToken
roleOf(const HdSceneIndexPrim& prim,
       const TfToken& name)
{
    return typed<TfToken>(HdPrimvarsSchema::GetFromParent(prim.dataSource).GetPrimvar(name).GetRole());
}

VtValue
convertValue(const GeoUsdConvert& convert,
             const SdfPath& attrPath)
{
    VtValue v;
    convert.field(attrPath, SdfFieldKeys->Default, &v);

    return v;
}

SdfPath
originOf(const HdSceneIndexPrim& prim)
{
    return HdPrimOriginSchema::GetFromParent(prim.dataSource).GetOriginPath(HdPrimOriginSchemaTokens->scenePath);
}

void
expectIdentityWorld(const HdSceneIndexPrim& prim,
                    const std::string& path)
{
    const HdXformSchema xform = HdXformSchema::GetFromParent(prim.dataSource);
    EXPECT_EQ(typed<GfMatrix4d>(xform.GetMatrix()), GfMatrix4d(1.0)) << path;
    EXPECT_TRUE(typed<bool>(xform.GetResetXformStack())) << path;
}

void
expectExtent(const HdSceneIndexPrim& prim,
             const GfVec3d& lo,
             const GfVec3d& hi,
             const std::string& path)
{
    const HdExtentSchema extent = HdExtentSchema::GetFromParent(prim.dataSource);
    EXPECT_EQ(typed<GfVec3d>(extent.GetMin()), lo) << path;
    EXPECT_EQ(typed<GfVec3d>(extent.GetMax()), hi) << path;
}

// A points prim bounds each position padded by its own half width when it has one width per
// point, as UsdGeomPoints computes extent; curves, and points with one width, pad every position
// by half the widest, as UsdGeomCurves does. The sums stay in float as the export's do.
void
expectWidthPaddedExtent(const HdSceneIndexPrim& prim,
                        const VtVec3fArray& points,
                        const std::string& path)
{
    ASSERT_FALSE(points.empty()) << path;
    const VtValue widths = primvarValue(prim, HdPrimvarsSchemaTokens->widths);
    ASSERT_TRUE(widths.IsHolding<VtFloatArray>()) << path;
    const VtFloatArray& w = widths.UncheckedGet<VtFloatArray>();
    float widest = 0.f;
    for (const float width : w) {
        widest = std::max(widest, width);
    }
    ASSERT_GT(widest, 0.f) << path;
    const bool perPoint = (prim.primType == HdPrimTypeTokens->points) && (w.size() == points.size());
    GfVec3f lo, hi;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const GfVec3f pad(0.5f * (perPoint ? w[i] : widest));
        const GfVec3f a = points[i] - pad;
        const GfVec3f b = points[i] + pad;
        for (int k = 0; k < 3; ++k) {
            lo[k] = i ? std::min(lo[k], a[k]) : a[k];
            hi[k] = i ? std::max(hi[k], b[k]) : b[k];
        }
    }
    expectExtent(prim, GfVec3d(lo), GfVec3d(hi), path);
}

void
boundsOf(const GeoDetail& detail,
         GfVec3d* lo,
         GfVec3d* hi)
{
    for (std::size_t i = 0; i < detail.pointCount(); ++i) {
        const auto p = detail.pointPosition(GeoOffset(i));
        const GfVec3d v { GfVec3f(float(p[0]), float(p[1]), float(p[2])) };
        for (int k = 0; k < 3; ++k) {
            (*lo)[k] = i ? std::min((*lo)[k], v[k]) : v[k];
            (*hi)[k] = i ? std::max((*hi)[k], v[k]) : v[k];
        }
    }
}

// Every prim reachable from the root, the way Hydra pulls them after the adds.
std::map<SdfPath, TfToken>
pullAll(const HdSceneIndexBase& index)
{
    std::map<SdfPath, TfToken> prims;
    std::vector<SdfPath> stack { SdfPath::AbsoluteRootPath() };
    while (!stack.empty()) {
        const SdfPath path = stack.back();
        stack.pop_back();
        for (const SdfPath& child : index.GetChildPrimPaths(path)) {
            EXPECT_EQ(child.GetParentPath(), path);
            prims[child] = index.GetPrim(child).primType;
            stack.push_back(child);
        }
    }

    return prims;
}

class Recorder
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& e : entries) {
            added.push_back(e.primPath.GetString());
        }
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& entries) override
    {
        for (const RemovedPrimEntry& e : entries) {
            removed.push_back(e.primPath.GetString());
        }
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& e : entries) {
            dirtied[e.primPath.GetString()].insert(e.dirtyLocators);
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    void clear()
    {
        added.clear();
        removed.clear();
        dirtied.clear();
    }

    bool silent() const
    {
        return added.empty() && removed.empty() && dirtied.empty();
    }

    std::vector<std::string> added;
    std::vector<std::string> removed;
    std::map<std::string, HdDataSourceLocatorSet> dirtied;
};

// Serves @p first, pulls every prim, then serves @p second and records what it sends.
struct Transition {
    Transition(const GeoDetailConstPtr& first,
               const GeoDetailConstPtr& second,
               const GeoUsdConvertOptions& options = GeoUsdConvertOptions())
        : index(GeoSceneIndex::New())
    {
        index->AddObserver(HdSceneIndexObserverPtr(&recorder));
        index->update(convertOf(first, options));
        pullAll(*index);
        recorder.clear();
        index->update(convertOf(second, options));
    }

    ~Transition()
    {
        index->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
    }

    Recorder recorder;
    GeoSceneIndexRefPtr index;
};

HdDataSourceLocatorSet
locators(std::initializer_list<HdDataSourceLocator> list)
{
    HdDataSourceLocatorSet set;
    for (const HdDataSourceLocator& l : list) {
        set.insert(l);
    }

    return set;
}

std::string
describe(const HdDataSourceLocatorSet& set)
{
    std::string s;
    for (const HdDataSourceLocator& l : set) {
        s += l.GetString() + " ";
    }

    return s;
}

GeoDetailConstPtr
makeCopies(double shift,
           int lastPrototype = 0)
{
    const GeoDetailConstPtr prototypes[] = { makeQuads(0.), makeCurve() };
    const int uses[] = { 0, 1, lastPrototype };
    GeoDetailBuilder b;
    for (int i = 0; i < 3; ++i) {
        const double x = 2. * double(i) + shift;
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, x, 0., 0.);
        geoAppendPackedGeometry(b, pivot, prototypes[uses[i]], translation(x, 0., 0.));
    }

    return finish(b);
}

SdfPath
instancerPath()
{
    return SdfPath("/geo/instancer_0");
}

SdfPath
quadRoot()
{
    return SdfPath("/geo/instancer_0/Prototypes/proto_0");
}

SdfPath
curveRoot()
{
    return SdfPath("/geo/instancer_0/Prototypes/proto_1");
}

GeoDetailConstPtr
makeQuadCopies(double lastShift)
{
    const GeoDetailConstPtr quad = makeQuads(0.);
    GeoDetailBuilder b;
    for (int i = 0; i < 3; ++i) {
        const double x = 2. * double(i) + (i == 2 ? lastShift : 0.);
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, x, 0., 0.);
        geoAppendPackedGeometry(b, pivot, quad, translation(x, 0., 0.));
    }

    return finish(b);
}

SdfPath
nativeInstancerPath()
{
    return SdfPath("/geo/instances_0");
}

SdfPath
nativeRoot()
{
    return SdfPath("/geo/instances_0/Prototypes/proto_0");
}

std::vector<double>
instanceXs(const HdSceneIndexPrim& instancer)
{
    std::vector<double> xs;
    const VtValue transforms = primvarValue(instancer, HdInstancerTokens->instanceTransforms);
    if (transforms.IsHolding<VtMatrix4dArray>()) {
        for (const GfMatrix4d& m : transforms.UncheckedGet<VtMatrix4dArray>()) {
            xs.push_back(m.ExtractTranslation()[0]);
        }
    }

    return xs;
}

GeoDetailConstPtr
makeLodCopies(const std::vector<std::string>& lods,
              const GeoDetailConstPtr& prototype = makeQuads(0.))
{
    GeoDetailBuilder b;
    std::vector<GeoOffset> packed;
    for (std::size_t i = 0; i < lods.size(); ++i) {
        const double x = 2. * double(i);
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, x, 0., 0.);
        packed.push_back(geoAppendPackedGeometry(b, pivot, prototype, translation(x, 0., 0.)));
    }
    GeoAttributeDesc desc;
    desc.name = "viewportlod";
    desc.storage = eGeoStorageString;
    GeoAttribute& lod = b.addAttribute(eGeoAttribClassPrimitive, desc);
    for (std::size_t i = 0; i < lods.size(); ++i) {
        if (!lods[i].empty()) {
            lod.setString(std::size_t(packed[i]), lods[i]);
        }
    }

    return finish(b);
}

GeoDetailConstPtr
makeScaledQuadPair()
{
    const GeoDetailConstPtr quad = makeQuads(0.);
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(1);
    b.setPointPosition(first, 0., 0., 0.);
    geoAppendPackedGeometry(b, first, quad, translation(0., 0., 0.));
    GeoMatrix4 scaled = translation(3., 0., 0.);
    scaled[0] = scaled[5] = scaled[10] = 2.;
    const GeoOffset second = b.appendPoints(1);
    b.setPointPosition(second, 3., 0., 0.);
    geoAppendPackedGeometry(b, second, quad, scaled);

    return finish(b);
}

SdfPath
lodRoot()
{
    return SdfPath("/geo/instancer_0/Prototypes/proto_0");
}

const std::vector<std::string>&
everyLod()
{
    static const std::vector<std::string> lods = { "full", "points", "box", "centroid", "hidden" };

    return lods;
}

SdfPath
standInOf(const SdfPath& prototypeRoot,
          const char* lod)
{
    return prototypeRoot.GetParentPath().AppendChild(TfToken(prototypeRoot.GetName() + "_" + lod));
}

template <typename T>
T
valueAt(const GeoUsdValueMap& values,
        const SdfPath& path)
{
    const auto it = values.find(path);

    return (it != values.end() && it->second.IsHolding<T>()) ? it->second.UncheckedGet<T>() : T();
}

// @p detail with every point moved by @p dx along x; its other columns share @p detail's pages.
GeoDetailConstPtr
movedBy(const GeoDetailConstPtr& detail,
        double dx)
{
    GeoDetailBuilder b(*detail);
    for (GeoOffset p = 0; p < GeoOffset(detail->pointCount()); ++p) {
        const std::array<double, 3> q = detail->pointPosition(p);
        b.setPointPosition(p, q[0] + dx, q[1], q[2]);
    }

    return finish(b);
}

// @p detail with the primitive group "sel" and the point group "flag" holding @p primitives and
// @p points; positions and topology stay @p detail's.
GeoDetailConstPtr
withGroups(const GeoDetailConstPtr& detail,
           const std::vector<GeoOffset>& primitives,
           const std::vector<GeoOffset>& points)
{
    GeoDetailBuilder b(*detail);
    GeoElementGroup& sel = b.addGroup(eGeoAttribClassPrimitive, "sel");
    for (const GeoOffset offset : primitives) {
        sel.add(offset);
    }
    GeoElementGroup& flag = b.addGroup(eGeoAttribClassPoint, "flag");
    for (const GeoOffset offset : points) {
        flag.add(offset);
    }

    return finish(b);
}

// @p detail with @p du added to every vertex's u.
GeoDetailConstPtr
uvShiftedBy(const GeoDetailConstPtr& detail,
            float du)
{
    GeoDetailBuilder b(*detail);
    GeoAttribute* uv = b.attributeForWriting(eGeoAttribClassVertex, "uv");
    if (uv) {
        for (GeoOffset v = 0; v < GeoOffset(detail->vertexCount()); ++v) {
            uv->set<float>(std::size_t(v), uv->get<float>(std::size_t(v)) + du);
        }
    }

    return finish(b);
}

// What a convert of @p detail builds from scratch, against @p values.
void
expectAsBuiltFromScratch(const GeoUsdValueMap& values,
                         const GeoDetailConstPtr& detail,
                         const GeoUsdConvertOptions& options = GeoUsdConvertOptions())
{
    const std::shared_ptr<const GeoUsdValueMap> fresh = convertOf(detail, options)->partitionValues(0);
    ASSERT_NE(fresh, nullptr);
    EXPECT_EQ(values.size(), fresh->size());
    for (const auto& [path, value] : *fresh) {
        const auto it = values.find(path);
        ASSERT_NE(it, values.end()) << path.GetString();
        EXPECT_EQ(it->second, value) << path.GetString();
    }
}

// Serves @p first, pulls every prim, then serves @p second, keeping both converts.
struct KeptTransition {
    KeptTransition(const GeoDetailConstPtr& first,
                   const GeoDetailConstPtr& second,
                   const GeoUsdConvertOptions& options = GeoUsdConvertOptions())
        : index(GeoSceneIndex::New())
        , before(convertOf(first, options))
        , after(convertOf(second, options))
    {
        index->AddObserver(HdSceneIndexObserverPtr(&recorder));
        index->update(before);
        pullAll(*index);
        recorder.clear();
        index->update(after);
    }

    ~KeptTransition()
    {
        index->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
    }

    Recorder recorder;
    GeoSceneIndexRefPtr index;
    std::shared_ptr<GeoUsdConvert> before;
    std::shared_ptr<GeoUsdConvert> after;
};

VtVec3fArray
pointsOf(const HdSceneIndexPrim& prim)
{
    const VtValue points = primvarValue(prim, HdPrimvarsSchemaTokens->points);

    return points.IsHolding<VtVec3fArray>() ? points.UncheckedGet<VtVec3fArray>() : VtVec3fArray();
}

void
expectOnePrototypePerLod(const HdSceneIndexBase& index,
                         const SdfPath& instancer,
                         const SdfPath& root)
{
    const SdfPath points = standInOf(root, "points"), box = standInOf(root, "box"), centroid = standInOf(root, "centroid");
    const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(index.GetPrim(instancer).dataSource);
    ASSERT_TRUE(topology.IsDefined());
    EXPECT_EQ(typed<VtArray<SdfPath>>(topology.GetPrototypes()), VtArray<SdfPath>({ root, points, box, centroid }));
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(root), VtIntArray({ 0 }));
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(points), VtIntArray({ 1 }));
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(box), VtIntArray({ 2 }));
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(centroid), VtIntArray({ 3 }));
    EXPECT_EQ(index.GetPrim(standInOf(root, "hidden")).dataSource, nullptr);
    EXPECT_EQ(index.GetPrim(standInOf(root, "full")).dataSource, nullptr);

    EXPECT_EQ(index.GetPrim(root.AppendChild(TfToken("mesh_0"))).primType, HdPrimTypeTokens->mesh);
    for (const SdfPath& path : { points, box, centroid }) {
        const HdSceneIndexPrim prim = index.GetPrim(path);
        const HdInstancedBySchema instancedBy = HdInstancedBySchema::GetFromParent(prim.dataSource);
        EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPaths()), VtArray<SdfPath>({ instancer })) << path;
        EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPrototypeRoots()), VtArray<SdfPath>({ path })) << path;
        expectIdentityWorld(prim, path.GetString());
        expectExtent(prim, GfVec3d(0.), GfVec3d(1., 1., 0.), path.GetString());
    }

    const HdSceneIndexPrim pointsPrim = index.GetPrim(points);
    EXPECT_EQ(pointsPrim.primType, HdPrimTypeTokens->points);
    const VtVec3fArray quadPoints = pointsOf(pointsPrim);
    EXPECT_EQ(quadPoints.size(), 4u);
    for (const GfVec3f& corner : { GfVec3f(0.f, 0.f, 0.f), GfVec3f(1.f, 0.f, 0.f), GfVec3f(1.f, 1.f, 0.f), GfVec3f(0.f, 1.f, 0.f) }) {
        EXPECT_NE(std::find(quadPoints.begin(), quadPoints.end(), corner), quadPoints.end()) << corner;
    }
    EXPECT_EQ(interpolationOf(pointsPrim, HdPrimvarsSchemaTokens->points), HdPrimvarSchemaTokens->vertex);
    EXPECT_FALSE(primvarValue(pointsPrim, HdPrimvarsSchemaTokens->widths).IsEmpty());

    const HdSceneIndexPrim boxPrim = index.GetPrim(box);
    EXPECT_EQ(boxPrim.primType, HdPrimTypeTokens->basisCurves);
    const VtVec3fArray corners = pointsOf(boxPrim);
    ASSERT_EQ(corners.size(), 8u);
    EXPECT_EQ(corners[0], GfVec3f(0.f, 0.f, 0.f));
    EXPECT_EQ(corners[3], GfVec3f(1.f, 1.f, 0.f));
    const HdBasisCurvesTopologySchema curves = HdBasisCurvesSchema::GetFromParent(boxPrim.dataSource).GetTopology();
    EXPECT_EQ(typed<VtIntArray>(curves.GetCurveVertexCounts()), VtIntArray(12, 2));
    EXPECT_EQ(typed<VtIntArray>(curves.GetCurveIndices()).size(), 24u);
    EXPECT_EQ(typed<TfToken>(curves.GetType()), UsdGeomTokens->linear);

    const HdSceneIndexPrim centroidPrim = index.GetPrim(centroid);
    EXPECT_EQ(centroidPrim.primType, HdPrimTypeTokens->points);
    EXPECT_EQ(pointsOf(centroidPrim), VtVec3fArray({ GfVec3f(0.5f, 0.5f, 0.f) }));
}

} // anonymous namespace

TEST(GeoSceneIndex, ABoxIsAMeshWithFaceVaryingNormalsAndSt)
{
    const GeoDetailConstPtr detail = makeCube();
    const GeoSceneIndexRefPtr index = serve(detail);
    const std::shared_ptr<const GeoUsdConvert> convert = index->convert();
    ASSERT_NE(convert, nullptr);

    const std::map<SdfPath, TfToken> prims = pullAll(*index);
    ASSERT_EQ(prims.size(), 2u);
    EXPECT_EQ(prims.at(SdfPath("/geo")), TfToken());
    EXPECT_EQ(prims.at(SdfPath("/geo/mesh_0")), HdPrimTypeTokens->mesh);

    const SdfPath meshPath("/geo/mesh_0");
    const HdSceneIndexPrim mesh = index->GetPrim(meshPath);
    ASSERT_NE(mesh.dataSource, nullptr);
    const HdMeshTopologySchema topology = HdMeshSchema::GetFromParent(mesh.dataSource).GetTopology();
    const VtIntArray counts = typed<VtIntArray>(topology.GetFaceVertexCounts());
    EXPECT_EQ(counts.size(), 24u);
    for (int c : counts) {
        EXPECT_EQ(c, 4);
    }
    EXPECT_EQ(typed<VtIntArray>(topology.GetFaceVertexIndices()), convertValue(*convert, meshPath.AppendProperty(UsdGeomTokens->faceVertexIndices)).Get<VtIntArray>());
    EXPECT_EQ(typed<TfToken>(topology.GetOrientation()), HdMeshTopologySchemaTokens->rightHanded);
    EXPECT_EQ(typed<TfToken>(HdMeshSchema::GetFromParent(mesh.dataSource).GetSubdivisionScheme()), TfToken("none"));

    const VtValue points = primvarValue(mesh, HdPrimvarsSchemaTokens->points);
    ASSERT_TRUE(points.IsHolding<VtVec3fArray>());
    EXPECT_EQ(points.UncheckedGet<VtVec3fArray>().size(), detail->pointCount());
    // Served copy-free: the primvar is the convert's own array.
    const std::shared_ptr<const GeoUsdValueMap> values = convert->partitionValues(0);
    EXPECT_EQ(points.UncheckedGet<VtVec3fArray>().cdata(), values->at(meshPath.AppendProperty(UsdGeomTokens->points)).Get<VtVec3fArray>().cdata());
    EXPECT_EQ(interpolationOf(mesh, HdPrimvarsSchemaTokens->points), HdPrimvarSchemaTokens->vertex);
    EXPECT_EQ(roleOf(mesh, HdPrimvarsSchemaTokens->points), HdPrimvarSchemaTokens->point);

    const VtValue normals = primvarValue(mesh, HdPrimvarsSchemaTokens->normals);
    ASSERT_TRUE(normals.IsHolding<VtVec3fArray>());
    EXPECT_EQ(normals.UncheckedGet<VtVec3fArray>().size(), 96u);
    EXPECT_EQ(interpolationOf(mesh, HdPrimvarsSchemaTokens->normals), HdPrimvarSchemaTokens->faceVarying);
    EXPECT_EQ(roleOf(mesh, HdPrimvarsSchemaTokens->normals), HdPrimvarSchemaTokens->normal);

    const TfToken st("st");
    const VtValue uv = primvarValue(mesh, st);
    ASSERT_TRUE(uv.IsHolding<VtVec2fArray>());
    EXPECT_EQ(uv.UncheckedGet<VtVec2fArray>().size(), 96u);
    EXPECT_EQ(interpolationOf(mesh, st), HdPrimvarSchemaTokens->faceVarying);
    EXPECT_EQ(roleOf(mesh, st), HdPrimvarSchemaTokens->textureCoordinate);

    GfVec3d lo, hi;
    boundsOf(*detail, &lo, &hi);
    expectExtent(mesh, lo, hi, meshPath.GetString());
    expectIdentityWorld(mesh, meshPath.GetString());
    EXPECT_EQ(originOf(mesh), meshPath);
}

TEST(GeoSceneIndex, LoosePointsCarryWidthsAndDisplayColor)
{
    const GeoDetailConstPtr detail = makePoints(0.5f);
    const GeoSceneIndexRefPtr index = serve(detail);
    const std::map<SdfPath, TfToken> prims = pullAll(*index);
    const SdfPath path("/geo/points_0");
    ASSERT_EQ(prims.count(path), 1u);
    EXPECT_EQ(prims.at(path), HdPrimTypeTokens->points);

    const HdSceneIndexPrim prim = index->GetPrim(path);
    const VtValue points = primvarValue(prim, HdPrimvarsSchemaTokens->points);
    ASSERT_TRUE(points.IsHolding<VtVec3fArray>());
    EXPECT_EQ(points.UncheckedGet<VtVec3fArray>(), VtVec3fArray({ GfVec3f(0.f, 0.f, 1.f), GfVec3f(1.f, 0.f, 1.f), GfVec3f(2.f, 0.f, 1.f) }));

    const VtValue widths = primvarValue(prim, HdPrimvarsSchemaTokens->widths);
    ASSERT_TRUE(widths.IsHolding<VtFloatArray>());
    EXPECT_EQ(widths, convertValue(*index->convert(), path.AppendProperty(UsdGeomTokens->widths)));
    EXPECT_EQ(widths.UncheckedGet<VtFloatArray>().size(), 3u);
    EXPECT_EQ(interpolationOf(prim, HdPrimvarsSchemaTokens->widths), HdPrimvarSchemaTokens->vertex);

    const TfToken displayColor("displayColor");
    const VtValue colour = primvarValue(prim, displayColor);
    ASSERT_TRUE(colour.IsHolding<VtVec3fArray>());
    EXPECT_EQ(colour.UncheckedGet<VtVec3fArray>()[2], GfVec3f(0.5f, 0.5f, 0.75f));
    EXPECT_EQ(interpolationOf(prim, displayColor), HdPrimvarSchemaTokens->vertex);
    EXPECT_EQ(roleOf(prim, displayColor), HdPrimvarSchemaTokens->color);

    expectWidthPaddedExtent(prim, points.UncheckedGet<VtVec3fArray>(), path.GetString());
    expectIdentityWorld(prim, path.GetString());
    EXPECT_EQ(originOf(prim), path);
}

TEST(GeoSceneIndex, APolylineIsALinearBasisCurve)
{
    const GeoSceneIndexRefPtr index = serve(makeCurve());
    const SdfPath path("/geo/curves_0");
    const HdSceneIndexPrim prim = index->GetPrim(path);
    EXPECT_EQ(prim.primType, HdPrimTypeTokens->basisCurves);
    const HdBasisCurvesTopologySchema topology = HdBasisCurvesSchema::GetFromParent(prim.dataSource).GetTopology();
    EXPECT_EQ(typed<VtIntArray>(topology.GetCurveVertexCounts()), VtIntArray({ 3 }));
    EXPECT_EQ(typed<TfToken>(topology.GetType()), HdTokens->linear);
    EXPECT_EQ(typed<TfToken>(topology.GetWrap()), HdTokens->nonperiodic);

    const VtValue points = primvarValue(prim, HdPrimvarsSchemaTokens->points);
    ASSERT_TRUE(points.IsHolding<VtVec3fArray>());
    EXPECT_EQ(points.UncheckedGet<VtVec3fArray>(), VtVec3fArray({ GfVec3f(0.f, 0.f, -1.f), GfVec3f(1.f, 1.f, -1.f), GfVec3f(2.f, 4.f, -1.f) }));
    EXPECT_EQ(interpolationOf(prim, HdPrimvarsSchemaTokens->points), HdPrimvarSchemaTokens->vertex);
    expectWidthPaddedExtent(prim, points.UncheckedGet<VtVec3fArray>(), path.GetString());
    expectIdentityWorld(prim, path.GetString());
    EXPECT_EQ(originOf(prim), path);
}

TEST(GeoSceneIndex, PrimitiveGroupsAreGeomSubsetsUnderThePrefix)
{
    const SdfPath prefix("/viewer/geo0");
    const GeoSceneIndexRefPtr index = serve(makeGrouped(), prefix);
    const std::map<SdfPath, TfToken> prims = pullAll(*index);
    const std::map<SdfPath, TfToken> expected {
        { SdfPath("/viewer"), TfToken() },
        { SdfPath("/viewer/geo0"), TfToken() },
        { SdfPath("/viewer/geo0/geo"), TfToken() },
        { SdfPath("/viewer/geo0/geo/a"), HdPrimTypeTokens->mesh },
        { SdfPath("/viewer/geo0/geo/a/sel"), HdPrimTypeTokens->geomSubset },
        { SdfPath("/viewer/geo0/geo/b"), HdPrimTypeTokens->mesh },
    };
    EXPECT_EQ(prims, expected);
    EXPECT_EQ(index->indexPath(SdfPath("/geo/a")), SdfPath("/viewer/geo0/geo/a"));

    const HdSceneIndexPrim subset = index->GetPrim(SdfPath("/viewer/geo0/geo/a/sel"));
    const HdGeomSubsetSchema schema = HdGeomSubsetSchema::GetFromParent(subset.dataSource);
    EXPECT_EQ(typed<TfToken>(schema.GetType()), HdGeomSubsetSchemaTokens->typeFaceSet);
    EXPECT_EQ(typed<VtIntArray>(schema.GetIndices()), VtIntArray({ 0 }));
    EXPECT_EQ(originOf(subset), SdfPath("/geo/a/sel"));

    const HdSceneIndexPrim b = index->GetPrim(SdfPath("/viewer/geo0/geo/b"));
    EXPECT_EQ(originOf(b), SdfPath("/geo/b"));
    const VtValue points = primvarValue(b, HdPrimvarsSchemaTokens->points);
    ASSERT_TRUE(points.IsHolding<VtVec3fArray>());
    EXPECT_EQ(points.UncheckedGet<VtVec3fArray>()[0], GfVec3f(5.f, 0.f, 0.f));
    EXPECT_EQ(typed<VtIntArray>(HdMeshSchema::GetFromParent(b.dataSource).GetTopology().GetFaceVertexCounts()), VtIntArray({ 4 }));
    expectExtent(b, GfVec3d(5., 0., 0.), GfVec3d(6., 1., 0.), "/geo/b");
    expectIdentityWorld(b, "/geo/b");
    EXPECT_EQ(interpolationOf(b, TfToken("displayColor")), HdPrimvarSchemaTokens->vertex);

    EXPECT_EQ(index->GetPrim(SdfPath("/geo/a")).dataSource, nullptr);
    EXPECT_EQ(index->GetPrim(SdfPath("/viewer/geo0/geo/missing")).dataSource, nullptr);
}

TEST(GeoSceneIndex, AnEmptyDetailServesNothing)
{
    GeoDetailBuilder b;
    const GeoSceneIndexRefPtr index = serve(finish(b), SdfPath("/viewer"));
    EXPECT_TRUE(index->GetChildPrimPaths(SdfPath::AbsoluteRootPath()).empty());
    EXPECT_EQ(index->GetPrim(SdfPath("/viewer")).dataSource, nullptr);
}

TEST(GeoSceneIndex, AMoveDirtiesPointsAndExtent)
{
    const Transition t(makeQuads(0.), makeQuads(3.));
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
    ASSERT_EQ(t.recorder.dirtied.size(), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at("/geo/mesh_0");
    EXPECT_EQ(dirty, locators({ HdPrimvarsSchema::GetPointsLocator(), HdExtentSchema::GetDefaultLocator() })) << describe(dirty);

    const VtValue points = primvarValue(t.index->GetPrim(SdfPath("/geo/mesh_0")), HdPrimvarsSchemaTokens->points);
    ASSERT_TRUE(points.IsHolding<VtVec3fArray>());
    EXPECT_EQ(points.UncheckedGet<VtVec3fArray>()[0], GfVec3f(3.f, 0.f, 0.f));
}

TEST(GeoSceneIndex, AMoveInsideTheBoundsDirtiesOnlyPoints)
{
    const Transition t(makeQuads(0.), makeQuads(0., false, 0.5));
    ASSERT_EQ(t.recorder.dirtied.size(), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at("/geo/mesh_0");
    EXPECT_EQ(dirty, locators({ HdPrimvarsSchema::GetPointsLocator() })) << describe(dirty);
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
}

TEST(GeoSceneIndex, APointsOnlyUpdateCountsAsPointsOnlyDirties)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    Recorder recorder;
    index->AddObserver(HdSceneIndexObserverPtr(&recorder));
    index->update(convertOf(makeQuads(0.), GeoUsdConvertOptions()));
    pullAll(*index);
    const GeoSceneIndex::DirtyCounts before = index->dirtyCounts();
    const std::size_t added = index->addedNoticeCount();
    const std::size_t removed = index->removedNoticeCount();
    index->update(convertOf(makeQuads(0., false, 0.5), GeoUsdConvertOptions()));
    const GeoSceneIndex::DirtyCounts after = index->dirtyCounts();
    index->RemoveObserver(HdSceneIndexObserverPtr(&recorder));

    EXPECT_EQ(after.pointsOnly - before.pointsOnly, 1u);
    EXPECT_EQ(after.pointsAndExtent, before.pointsAndExtent);
    EXPECT_EQ(after.xform, before.xform);
    EXPECT_EQ(after.topology, before.topology);
    EXPECT_EQ(after.other, before.other);
    EXPECT_EQ(index->addedNoticeCount(), added);
    EXPECT_EQ(index->removedNoticeCount(), removed);
}

TEST(GeoSceneIndex, AMovePastTheBoundsCountsAsPointsAndExtentDirties)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    Recorder recorder;
    index->AddObserver(HdSceneIndexObserverPtr(&recorder));
    index->update(convertOf(makeQuads(0.), GeoUsdConvertOptions()));
    pullAll(*index);
    const GeoSceneIndex::DirtyCounts before = index->dirtyCounts();
    index->update(convertOf(makeQuads(3.), GeoUsdConvertOptions()));
    const GeoSceneIndex::DirtyCounts after = index->dirtyCounts();
    index->RemoveObserver(HdSceneIndexObserverPtr(&recorder));

    EXPECT_EQ(after.pointsAndExtent - before.pointsAndExtent, 1u);
    EXPECT_EQ(after.pointsOnly, before.pointsOnly);
    EXPECT_EQ(after.other, before.other);
}

TEST(GeoSceneIndex, APscaleChangeDirtiesWidthsAndTheirExtent)
{
    const Transition t(makePoints(0.5f), makePoints(0.25f));
    ASSERT_EQ(t.recorder.dirtied.size(), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at("/geo/points_0");
    EXPECT_EQ(dirty, locators({ HdPrimvarsSchema::GetWidthsLocator(), HdExtentSchema::GetDefaultLocator() })) << describe(dirty);
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
}

TEST(GeoSceneIndex, APointCountChangeDirtiesTheTopology)
{
    const Transition t(makeQuads(0.), makeQuads(0., true));
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
    ASSERT_EQ(t.recorder.dirtied.size(), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at("/geo/mesh_0");
    EXPECT_TRUE(dirty.Contains(HdMeshSchema::GetTopologyLocator())) << describe(dirty);
    EXPECT_TRUE(dirty.Contains(HdPrimvarsSchema::GetPointsLocator())) << describe(dirty);
    EXPECT_FALSE(dirty.Contains(HdMeshSchema::GetDefaultLocator())) << describe(dirty);
}

TEST(GeoSceneIndex, APathChangeRemovesAndAddsOnly)
{
    const Transition t(makeGrouped("b"), makeGrouped("c"));
    EXPECT_EQ(t.recorder.removed, std::vector<std::string>({ "/geo/b" }));
    EXPECT_EQ(t.recorder.added, std::vector<std::string>({ "/geo/c" }));
    EXPECT_TRUE(t.recorder.dirtied.empty()) << t.recorder.dirtied.begin()->first;
    EXPECT_EQ(t.index->GetPrim(SdfPath("/geo/b")).dataSource, nullptr);
    EXPECT_EQ(t.index->GetPrim(SdfPath("/geo/c")).primType, HdPrimTypeTokens->mesh);
}

TEST(GeoSceneIndex, AnIdenticalDetailSendsNothing)
{
    const GeoDetailConstPtr detail = makeGrouped();
    const Transition same(detail, detail);
    EXPECT_TRUE(same.recorder.silent());
    const Transition rebuilt(makeCube(), makeCube());
    EXPECT_TRUE(rebuilt.recorder.silent());
}

TEST(GeoSceneIndex, APointsOnlyUpdateReusesTheUnchangedArrays)
{
    const GeoDetailConstPtr cube = makeCube();
    const GeoDetailConstPtr moved = movedBy(cube, 2.);
    const KeptTransition t(cube, moved);
    const SdfPath meshPath("/geo/mesh_0");
    const HdSceneIndexPrim mesh = t.index->GetPrim(meshPath);
    ASSERT_NE(mesh.dataSource, nullptr);
    const std::shared_ptr<const GeoUsdValueMap> before = t.before->partitionValues(0);
    const std::shared_ptr<const GeoUsdValueMap> after = t.after->partitionValues(0);
    ASSERT_NE(before, nullptr);
    ASSERT_NE(after, nullptr);
    EXPECT_NE(before, after);

    for (const TfToken& name : { UsdGeomTokens->faceVertexIndices, UsdGeomTokens->faceVertexCounts }) {
        const SdfPath path = meshPath.AppendProperty(name);
        const VtIntArray old = valueAt<VtIntArray>(*before, path);
        EXPECT_FALSE(old.empty()) << path.GetString();
        EXPECT_EQ(valueAt<VtIntArray>(*after, path).cdata(), old.cdata()) << path.GetString();
    }
    const SdfPath normalsPath = meshPath.AppendProperty(UsdGeomTokens->normals);
    EXPECT_EQ(valueAt<VtVec3fArray>(*after, normalsPath).size(), 96u);
    EXPECT_EQ(valueAt<VtVec3fArray>(*after, normalsPath).cdata(), valueAt<VtVec3fArray>(*before, normalsPath).cdata());
    const SdfPath stPath = meshPath.AppendProperty(TfToken("primvars:st"));
    EXPECT_EQ(valueAt<VtVec2fArray>(*after, stPath).size(), 96u);
    EXPECT_EQ(valueAt<VtVec2fArray>(*after, stPath).cdata(), valueAt<VtVec2fArray>(*before, stPath).cdata());

    const SdfPath pointsPath = meshPath.AppendProperty(UsdGeomTokens->points);
    const VtVec3fArray oldPoints = valueAt<VtVec3fArray>(*before, pointsPath);
    const VtVec3fArray newPoints = valueAt<VtVec3fArray>(*after, pointsPath);
    ASSERT_EQ(newPoints.size(), oldPoints.size());
    ASSERT_FALSE(newPoints.empty());
    EXPECT_NE(newPoints.cdata(), oldPoints.cdata());
    for (std::size_t i = 0; i < newPoints.size(); ++i) {
        EXPECT_FLOAT_EQ(newPoints[i][0], oldPoints[i][0] + 2.f) << i;
        EXPECT_EQ(newPoints[i][1], oldPoints[i][1]) << i;
        EXPECT_EQ(newPoints[i][2], oldPoints[i][2]) << i;
    }
    EXPECT_EQ(pointsOf(mesh), newPoints);
    EXPECT_EQ(pointsOf(mesh).cdata(), newPoints.cdata());
    expectAsBuiltFromScratch(*after, moved);

    ASSERT_EQ(t.recorder.dirtied.size(), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at(meshPath.GetString());
    EXPECT_EQ(dirty, locators({ HdPrimvarsSchema::GetPointsLocator(), HdExtentSchema::GetDefaultLocator() })) << describe(dirty);
}

TEST(GeoSceneIndex, APscaleChangeRebuildsOnlyWidths)
{
    const GeoDetailConstPtr second = makePoints(0.25f);
    const KeptTransition t(makePoints(0.5f), second);
    const SdfPath path("/geo/points_0");
    const HdSceneIndexPrim prim = t.index->GetPrim(path);
    ASSERT_NE(prim.dataSource, nullptr);
    const std::shared_ptr<const GeoUsdValueMap> before = t.before->partitionValues(0);
    const std::shared_ptr<const GeoUsdValueMap> after = t.after->partitionValues(0);
    ASSERT_NE(before, nullptr);
    ASSERT_NE(after, nullptr);

    const SdfPath widthsPath = path.AppendProperty(UsdGeomTokens->widths);
    const VtFloatArray oldWidths = valueAt<VtFloatArray>(*before, widthsPath);
    const VtFloatArray newWidths = valueAt<VtFloatArray>(*after, widthsPath);
    ASSERT_EQ(newWidths.size(), 3u);
    EXPECT_NE(newWidths.cdata(), oldWidths.cdata());
    EXPECT_NE(newWidths, oldWidths);
    const VtValue served = primvarValue(prim, HdPrimvarsSchemaTokens->widths);
    ASSERT_TRUE(served.IsHolding<VtFloatArray>());
    EXPECT_EQ(served.UncheckedGet<VtFloatArray>(), newWidths);

    const SdfPath pointsPath = path.AppendProperty(UsdGeomTokens->points);
    EXPECT_EQ(valueAt<VtVec3fArray>(*after, pointsPath).size(), 3u);
    EXPECT_EQ(valueAt<VtVec3fArray>(*after, pointsPath).cdata(), valueAt<VtVec3fArray>(*before, pointsPath).cdata());
    expectAsBuiltFromScratch(*after, second);
}

TEST(GeoSceneIndex, AGroupChangeWithUnmovedPointsRebuildsTheSubsetAndFlags)
{
    const GeoDetailConstPtr cube = makeCube();
    const GeoDetailConstPtr second = withGroups(cube, { 1, 2 }, { 3 });
    const KeptTransition t(withGroups(cube, { 0 }, { 0 }), second);
    const SdfPath meshPath("/geo/mesh_0");
    ASSERT_NE(t.index->GetPrim(meshPath).dataSource, nullptr);
    const std::shared_ptr<const GeoUsdValueMap> before = t.before->partitionValues(0);
    const std::shared_ptr<const GeoUsdValueMap> after = t.after->partitionValues(0);
    ASSERT_NE(before, nullptr);
    ASSERT_NE(after, nullptr);

    const SdfPath subsetPath = meshPath.AppendChild(TfToken("sel")).AppendProperty(UsdGeomTokens->indices);
    EXPECT_EQ(valueAt<VtIntArray>(*before, subsetPath), VtIntArray({ 0 }));
    EXPECT_EQ(valueAt<VtIntArray>(*after, subsetPath), VtIntArray({ 1, 2 }));
    const SdfPath flagPath = meshPath.AppendProperty(TfToken("primvars:flag"));
    ASSERT_EQ(before->count(flagPath), 1u);
    ASSERT_EQ(after->count(flagPath), 1u);
    EXPECT_NE(after->at(flagPath), before->at(flagPath));

    const SdfPath pointsPath = meshPath.AppendProperty(UsdGeomTokens->points);
    EXPECT_FALSE(valueAt<VtVec3fArray>(*after, pointsPath).empty());
    EXPECT_EQ(valueAt<VtVec3fArray>(*after, pointsPath).cdata(), valueAt<VtVec3fArray>(*before, pointsPath).cdata());
    expectAsBuiltFromScratch(*after, second);
}

TEST(GeoSceneIndex, AVertexAttributeChangeWithUnmovedPointsRebuildsItOverTheKeptPointOrder)
{
    const GeoDetailConstPtr cube = makeCube();
    const GeoDetailConstPtr second = uvShiftedBy(cube, 0.5f);
    const KeptTransition t(cube, second);
    const SdfPath meshPath("/geo/mesh_0");
    ASSERT_NE(t.index->GetPrim(meshPath).dataSource, nullptr);
    const std::shared_ptr<const GeoUsdValueMap> before = t.before->partitionValues(0);
    const std::shared_ptr<const GeoUsdValueMap> after = t.after->partitionValues(0);
    ASSERT_NE(before, nullptr);
    ASSERT_NE(after, nullptr);

    const SdfPath stPath = meshPath.AppendProperty(TfToken("primvars:st"));
    const VtVec2fArray oldSt = valueAt<VtVec2fArray>(*before, stPath);
    const VtVec2fArray newSt = valueAt<VtVec2fArray>(*after, stPath);
    ASSERT_EQ(newSt.size(), oldSt.size());
    ASSERT_FALSE(newSt.empty());
    for (std::size_t i = 0; i < newSt.size(); ++i) {
        EXPECT_FLOAT_EQ(newSt[i][0], oldSt[i][0] + 0.5f) << i;
        EXPECT_EQ(newSt[i][1], oldSt[i][1]) << i;
    }
    for (const TfToken& name : { UsdGeomTokens->faceVertexIndices, UsdGeomTokens->faceVertexCounts }) {
        const SdfPath path = meshPath.AppendProperty(name);
        EXPECT_EQ(valueAt<VtIntArray>(*after, path).cdata(), valueAt<VtIntArray>(*before, path).cdata()) << path.GetString();
    }
    const SdfPath pointsPath = meshPath.AppendProperty(UsdGeomTokens->points);
    EXPECT_EQ(valueAt<VtVec3fArray>(*after, pointsPath).cdata(), valueAt<VtVec3fArray>(*before, pointsPath).cdata());
    expectAsBuiltFromScratch(*after, second);
}

TEST(GeoSceneIndex, PlacingAtTheSourceCarriesNothingOver)
{
    GeoUsdConvertOptions options;
    options.placeAtSource = true;
    const GeoDetailConstPtr cube = makeCube();
    const GeoDetailConstPtr moved = movedBy(cube, 2.);
    const KeptTransition t(cube, moved, options);
    const SdfPath meshPath("/geo/mesh_0");
    ASSERT_NE(t.index->GetPrim(meshPath).dataSource, nullptr);
    const std::shared_ptr<const GeoUsdValueMap> before = t.before->partitionValues(0);
    const std::shared_ptr<const GeoUsdValueMap> after = t.after->partitionValues(0);
    ASSERT_NE(before, nullptr);
    ASSERT_NE(after, nullptr);

    for (const TfToken& name : { UsdGeomTokens->faceVertexIndices, UsdGeomTokens->faceVertexCounts }) {
        const SdfPath path = meshPath.AppendProperty(name);
        const VtIntArray old = valueAt<VtIntArray>(*before, path);
        ASSERT_FALSE(old.empty()) << path.GetString();
        EXPECT_EQ(valueAt<VtIntArray>(*after, path), old) << path.GetString();
        EXPECT_NE(valueAt<VtIntArray>(*after, path).cdata(), old.cdata()) << path.GetString();
    }
    const SdfPath stPath = meshPath.AppendProperty(TfToken("primvars:st"));
    EXPECT_NE(valueAt<VtVec2fArray>(*after, stPath).cdata(), valueAt<VtVec2fArray>(*before, stPath).cdata());
    expectAsBuiltFromScratch(*after, moved, options);
}

TEST(GeoSceneIndex, ATopologyChangeServesTheNewTopology)
{
    const GeoDetailConstPtr second = makeQuads(0., true);
    const KeptTransition t(makeQuads(0.), second);
    const SdfPath meshPath("/geo/mesh_0");
    const HdSceneIndexPrim mesh = t.index->GetPrim(meshPath);
    ASSERT_NE(mesh.dataSource, nullptr);
    const std::shared_ptr<const GeoUsdValueMap> after = t.after->partitionValues(0);
    ASSERT_NE(after, nullptr);

    const HdMeshTopologySchema topology = HdMeshSchema::GetFromParent(mesh.dataSource).GetTopology();
    EXPECT_EQ(typed<VtIntArray>(topology.GetFaceVertexCounts()), VtIntArray({ 4, 4 }));
    EXPECT_EQ(typed<VtIntArray>(topology.GetFaceVertexIndices()), valueAt<VtIntArray>(*after, meshPath.AppendProperty(UsdGeomTokens->faceVertexIndices)));
    EXPECT_EQ(typed<VtIntArray>(topology.GetFaceVertexIndices()).size(), 8u);
    EXPECT_EQ(pointsOf(mesh).size(), 8u);
    expectAsBuiltFromScratch(*after, second);
}

TEST(GeoSceneIndex, PathsComeFromTheConvertNotThePrimitiveOrder)
{
    const Transition t(makeGrouped("b", false), makeGrouped("b", true));
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
    EXPECT_TRUE(t.recorder.dirtied.empty()) << t.recorder.dirtied.begin()->first << ": " << describe(t.recorder.dirtied.begin()->second);
    const VtValue points = primvarValue(t.index->GetPrim(SdfPath("/geo/a")), HdPrimvarsSchemaTokens->points);
    ASSERT_TRUE(points.IsHolding<VtVec3fArray>());
    EXPECT_EQ(points.UncheckedGet<VtVec3fArray>()[0], GfVec3f(0.f, 0.f, 0.f));
}

TEST(GeoSceneIndex, EmptyingTheDetailRemovesEverything)
{
    GeoDetailBuilder empty;
    const Transition t(makeGrouped(), finish(empty));
    EXPECT_EQ(t.recorder.removed, std::vector<std::string>({ "/geo" }));
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.index->GetChildPrimPaths(SdfPath::AbsoluteRootPath()).empty());
}

TEST(GeoSceneIndex, AnAncestorTransformIsFlattenedIntoItsDescendants)
{
    const GeoSceneIndexRefPtr index = serve(makeTransformedParent(1., 2., 3.));
    const std::map<SdfPath, TfToken> prims = pullAll(*index);
    ASSERT_EQ(prims.count(SdfPath("/geo/xf")), 1u);
    EXPECT_EQ(prims.at(SdfPath("/geo/xf")), TfToken());
    ASSERT_EQ(prims.count(SdfPath("/geo/xf/m")), 1u);
    EXPECT_EQ(prims.at(SdfPath("/geo/xf/m")), HdPrimTypeTokens->mesh);

    GfMatrix4d expected(1.0);
    expected.SetTranslate(GfVec3d(1., 2., 3.));
    for (const char* path : { "/geo/xf", "/geo/xf/m" }) {
        const HdSceneIndexPrim prim = index->GetPrim(SdfPath(path));
        const HdXformSchema xform = HdXformSchema::GetFromParent(prim.dataSource);
        EXPECT_EQ(typed<GfMatrix4d>(xform.GetMatrix()), expected) << path;
        EXPECT_TRUE(typed<bool>(xform.GetResetXformStack())) << path;
        EXPECT_TRUE(typed<bool>(HdVisibilitySchema::GetFromParent(prim.dataSource).GetVisibility())) << path;
        EXPECT_EQ(typed<TfToken>(HdPurposeSchema::GetFromParent(prim.dataSource).GetPurpose()), HdRenderTagTokens->geometry) << path;
    }
    expectIdentityWorld(index->GetPrim(SdfPath("/geo")), "/geo");
}

TEST(GeoSceneIndex, AnAncestorTransformChangeDirtiesOnlyXforms)
{
    const Transition t(makeTransformedParent(1., 2., 3.), makeTransformedParent(4., 2., 3.));
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
    ASSERT_EQ(t.recorder.dirtied.size(), 2u);
    for (const char* path : { "/geo/xf", "/geo/xf/m" }) {
        ASSERT_EQ(t.recorder.dirtied.count(path), 1u) << path;
        const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at(path);
        EXPECT_EQ(dirty, locators({ HdXformSchema::GetDefaultLocator() })) << path << ": " << describe(dirty);
    }
    GfMatrix4d expected(1.0);
    expected.SetTranslate(GfVec3d(4., 2., 3.));
    EXPECT_EQ(typed<GfMatrix4d>(HdXformSchema::GetFromParent(t.index->GetPrim(SdfPath("/geo/xf/m")).dataSource).GetMatrix()), expected);
}

TEST(GeoSceneIndex, ATypeChangeOnTheSamePathRemovesAndAdds)
{
    const Transition toCurves(makeRetyped(false), makeRetyped(true));
    EXPECT_EQ(toCurves.recorder.removed, std::vector<std::string>({ "/geo/a" }));
    EXPECT_EQ(toCurves.recorder.added, std::vector<std::string>({ "/geo/a" }));
    EXPECT_TRUE(toCurves.recorder.dirtied.empty()) << toCurves.recorder.dirtied.begin()->first;
    EXPECT_EQ(toCurves.index->GetPrim(SdfPath("/geo/a")).primType, HdPrimTypeTokens->basisCurves);
    EXPECT_EQ(toCurves.index->GetPrim(SdfPath("/geo/a/sel")).dataSource, nullptr);

    const Transition toMesh(makeRetyped(true), makeRetyped(false));
    EXPECT_EQ(toMesh.recorder.removed, std::vector<std::string>({ "/geo/a" }));
    EXPECT_EQ(toMesh.recorder.added, std::vector<std::string>({ "/geo/a", "/geo/a/sel" }));
    EXPECT_TRUE(toMesh.recorder.dirtied.empty()) << toMesh.recorder.dirtied.begin()->first;
    EXPECT_EQ(toMesh.index->GetPrim(SdfPath("/geo/a/sel")).primType, HdPrimTypeTokens->geomSubset);
}

TEST(GeoSceneIndex, ARetypedPrimAddsItsSurvivingChildrenAgain)
{
    const Transition t(makeRetyped(false, true), makeRetyped(true, true));
    EXPECT_EQ(t.recorder.removed, std::vector<std::string>({ "/geo/a" }));
    EXPECT_EQ(t.recorder.added, std::vector<std::string>({ "/geo/a", "/geo/a/m" }));
    EXPECT_TRUE(t.recorder.dirtied.empty()) << t.recorder.dirtied.begin()->first;
    EXPECT_EQ(t.index->GetPrim(SdfPath("/geo/a/m")).primType, HdPrimTypeTokens->mesh);
}

TEST(GeoSceneIndex, NewOptionsOverTheSameDetailDirtyWhatTheyChange)
{
    const GeoDetailConstPtr detail = makePoints(0.f);
    const SdfPath path("/geo/points_0");
    Recorder recorder;
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    index->AddObserver(HdSceneIndexObserverPtr(&recorder));
    index->update(convertOf(detail));
    pullAll(*index);
    EXPECT_EQ(primvarValue(index->GetPrim(path), HdPrimvarsSchemaTokens->widths), VtValue(VtFloatArray(1, 0.01f)));
    recorder.clear();

    GeoUsdConvertOptions wider;
    wider.defaultPointWidth = 0.05;
    index->update(std::make_shared<GeoUsdConvert>(detail, wider));
    EXPECT_TRUE(recorder.added.empty());
    EXPECT_TRUE(recorder.removed.empty());
    ASSERT_EQ(recorder.dirtied.size(), 1u);
    const HdDataSourceLocatorSet& dirty = recorder.dirtied.at(path.GetString());
    EXPECT_EQ(dirty, locators({ HdPrimvarsSchema::GetWidthsLocator(), HdExtentSchema::GetDefaultLocator() })) << describe(dirty);
    EXPECT_EQ(primvarValue(index->GetPrim(path), HdPrimvarsSchemaTokens->widths), VtValue(VtFloatArray(1, 0.05f)));
    expectWidthPaddedExtent(index->GetPrim(path), pointsOf(index->GetPrim(path)), path.GetString());
    index->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

TEST(GeoSceneIndex, AConvertOverAnInputSceneServesNothing)
{
    GeoUsdConvertOptions options;
    options.inputScene = std::make_shared<const GeoUsdInputScene>();
    const GeoSceneIndexRefPtr index = serve(makeCube());
    TfErrorMark mark;
    index->update(std::make_shared<GeoUsdConvert>(makeCube(), options));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();
    EXPECT_EQ(index->convert(), nullptr);
    EXPECT_TRUE(index->GetChildPrimPaths(SdfPath::AbsoluteRootPath()).empty());
}

TEST(GeoSceneIndex, CopiesAreAnInstancerOverTheirPrototypes)
{
    const GeoSceneIndexRefPtr index = serve(makeCopies(0.));
    const std::map<SdfPath, TfToken> prims = pullAll(*index);
    ASSERT_EQ(prims.count(instancerPath()), 1u);
    EXPECT_EQ(prims.at(instancerPath()), HdPrimTypeTokens->instancer);

    const HdSceneIndexPrim instancer = index->GetPrim(instancerPath());
    const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(instancer.dataSource);
    ASSERT_TRUE(topology.IsDefined());
    EXPECT_EQ(typed<VtArray<SdfPath>>(topology.GetPrototypes()), VtArray<SdfPath>({ quadRoot(), curveRoot() }));
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(quadRoot()), VtIntArray({ 0, 2 }));
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(curveRoot()), VtIntArray({ 1 }));
    expectIdentityWorld(instancer, instancerPath().GetString());
    EXPECT_EQ(originOf(instancer), instancerPath());
}

TEST(GeoSceneIndex, InstanceTransformsAreInstanceRatePrimvars)
{
    const GeoSceneIndexRefPtr index = serve(makeCopies(0.));
    const HdSceneIndexPrim instancer = index->GetPrim(instancerPath());

    const VtValue translations = primvarValue(instancer, HdInstancerTokens->instanceTranslations);
    ASSERT_TRUE(translations.IsHolding<VtVec3fArray>());
    EXPECT_EQ(translations.UncheckedGet<VtVec3fArray>(), VtVec3fArray({ GfVec3f(0.f, 0.f, 0.f), GfVec3f(2.f, 0.f, 0.f), GfVec3f(4.f, 0.f, 0.f) }));
    const VtValue rotations = primvarValue(instancer, HdInstancerTokens->instanceRotations);
    ASSERT_TRUE(rotations.IsHolding<VtQuathArray>());
    EXPECT_EQ(rotations.UncheckedGet<VtQuathArray>().size(), 3u);
    const VtValue scales = primvarValue(instancer, HdInstancerTokens->instanceScales);
    ASSERT_TRUE(scales.IsHolding<VtVec3fArray>());
    EXPECT_EQ(scales.UncheckedGet<VtVec3fArray>(), VtVec3fArray(3, GfVec3f(1.f)));
    for (const TfToken& name : { HdInstancerTokens->instanceTranslations, HdInstancerTokens->instanceRotations, HdInstancerTokens->instanceScales }) {
        EXPECT_EQ(interpolationOf(instancer, name), HdPrimvarSchemaTokens->instance) << name;
    }
    EXPECT_TRUE(primvarValue(instancer, UsdGeomTokens->protoIndices).IsEmpty());
}

TEST(GeoSceneIndex, PrototypePrimsAreInstancedByTheInstancer)
{
    const GeoSceneIndexRefPtr index = serve(makeCopies(0.));
    const std::map<SdfPath, TfToken> prims = pullAll(*index);
    const SdfPath quad = quadRoot().AppendChild(TfToken("mesh_0"));
    const SdfPath curve = curveRoot().AppendChild(TfToken("curves_0"));
    ASSERT_EQ(prims.count(quad), 1u);
    ASSERT_EQ(prims.count(curve), 1u);
    EXPECT_EQ(prims.at(quad), HdPrimTypeTokens->mesh);
    EXPECT_EQ(prims.at(curve), HdPrimTypeTokens->basisCurves);

    const std::pair<SdfPath, SdfPath> expected[] = { { quadRoot(), quadRoot() }, { quad, quadRoot() }, { curveRoot(), curveRoot() }, { curve, curveRoot() } };
    for (const auto& e : expected) {
        const HdSceneIndexPrim prim = index->GetPrim(e.first);
        const HdInstancedBySchema instancedBy = HdInstancedBySchema::GetFromParent(prim.dataSource);
        EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPaths()), VtArray<SdfPath>({ instancerPath() })) << e.first;
        EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPrototypeRoots()), VtArray<SdfPath>({ e.second })) << e.first;
        expectIdentityWorld(prim, e.first.GetString());
    }
    EXPECT_FALSE(HdInstancedBySchema::GetFromParent(index->GetPrim(instancerPath()).dataSource).IsDefined());

    const VtValue points = primvarValue(index->GetPrim(quad), HdPrimvarsSchemaTokens->points);
    ASSERT_TRUE(points.IsHolding<VtVec3fArray>());
    EXPECT_EQ(points.UncheckedGet<VtVec3fArray>().size(), 4u);
}

TEST(GeoSceneIndex, AnInstanceMoveDirtiesOnlyTheInstancerPrimvars)
{
    const Transition t(makeCopies(0.), makeCopies(1.));
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
    ASSERT_EQ(t.recorder.dirtied.size(), 1u);
    ASSERT_EQ(t.recorder.dirtied.count(instancerPath().GetString()), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at(instancerPath().GetString());
    EXPECT_EQ(dirty, locators({ HdPrimvarsSchema::GetDefaultLocator().Append(HdInstancerTokens->instanceTranslations) })) << describe(dirty);

    const VtValue translations = primvarValue(t.index->GetPrim(instancerPath()), HdInstancerTokens->instanceTranslations);
    ASSERT_TRUE(translations.IsHolding<VtVec3fArray>());
    EXPECT_EQ(translations.UncheckedGet<VtVec3fArray>()[2], GfVec3f(5.f, 0.f, 0.f));
}

TEST(GeoSceneIndex, AProtoIndicesChangeDirtiesOnlyTheInstanceIndices)
{
    const Transition t(makeCopies(0., 0), makeCopies(0., 1));
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
    ASSERT_EQ(t.recorder.dirtied.size(), 1u);
    ASSERT_EQ(t.recorder.dirtied.count(instancerPath().GetString()), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at(instancerPath().GetString());
    EXPECT_EQ(dirty, locators({ HdInstancerTopologySchema::GetDefaultLocator().Append(HdInstancerTopologySchemaTokens->instanceIndices) })) << describe(dirty);

    const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(t.index->GetPrim(instancerPath()).dataSource);
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(quadRoot()), VtIntArray({ 0 }));
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(curveRoot()), VtIntArray({ 1, 2 }));
}

TEST(GeoSceneIndex, IdenticalCopiesSendNothing)
{
    const Transition t(makeCopies(0.), makeCopies(0.));
    EXPECT_TRUE(t.recorder.silent()) << (t.recorder.dirtied.empty() ? std::string() : t.recorder.dirtied.begin()->first);
}

TEST(GeoSceneIndex, NativeInstancesAreOneInstancerOverOnePrototype)
{
    const GeoSceneIndexRefPtr index = serve(makeQuadCopies(0.), SdfPath::AbsoluteRootPath(), nativeOptions());
    const std::map<SdfPath, TfToken> prims = pullAll(*index);
    std::vector<SdfPath> instancers, meshes;
    for (const auto& [path, type] : prims) {
        if (type == HdPrimTypeTokens->instancer) {
            instancers.push_back(path);
        } else if (type == HdPrimTypeTokens->mesh) {
            meshes.push_back(path);
        }
    }
    EXPECT_EQ(instancers, std::vector<SdfPath>({ nativeInstancerPath() }));
    const SdfPath quad = nativeRoot().AppendChild(TfToken("mesh_0"));
    EXPECT_EQ(meshes, std::vector<SdfPath>({ quad }));
    EXPECT_EQ(index->GetChildPrimPaths(nativeRoot().GetParentPath()), SdfPathVector({ nativeRoot() }));
    EXPECT_EQ(index->GetChildPrimPaths(nativeInstancerPath()), SdfPathVector({ nativeRoot().GetParentPath() }));

    const HdSceneIndexPrim instancer = index->GetPrim(nativeInstancerPath());
    const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(instancer.dataSource);
    ASSERT_TRUE(topology.IsDefined());
    EXPECT_EQ(typed<VtArray<SdfPath>>(topology.GetPrototypes()), VtArray<SdfPath>({ nativeRoot() }));
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(nativeRoot()), VtIntArray({ 0, 1, 2 }));
    EXPECT_EQ(instanceXs(instancer), std::vector<double>({ 0., 2., 4. }));
    EXPECT_EQ(interpolationOf(instancer, HdInstancerTokens->instanceTransforms), HdPrimvarSchemaTokens->instance);
    expectIdentityWorld(instancer, nativeInstancerPath().GetString());
    EXPECT_EQ(originOf(instancer), nativeInstancerPath());

    for (const SdfPath& path : { nativeRoot(), quad }) {
        const HdInstancedBySchema instancedBy = HdInstancedBySchema::GetFromParent(index->GetPrim(path).dataSource);
        EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPaths()), VtArray<SdfPath>({ nativeInstancerPath() })) << path;
        EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPrototypeRoots()), VtArray<SdfPath>({ nativeRoot() })) << path;
        expectIdentityWorld(index->GetPrim(path), path.GetString());
    }
    const VtValue points = primvarValue(index->GetPrim(quad), HdPrimvarsSchemaTokens->points);
    ASSERT_TRUE(points.IsHolding<VtVec3fArray>());
    EXPECT_EQ(points.UncheckedGet<VtVec3fArray>().size(), 4u);
}

TEST(GeoSceneIndex, APackedUsdPrimEmitsNoGeometry)
{
    GeoDetailBuilder b;
    const GeoOffset pivot = b.appendPoints(1);
    geoAppendPackedUSD(b, pivot, "/geo/packed", geoMatrixIdentity(), translation(1., 0., 0.), GeoBounds { { 0., 0., 0. }, { 1., 1., 0. } });
    const GeoOffset quad = addQuad(b, 3., 0., nullptr);
    addPathAttribute(b).setString(std::size_t(quad), "/geo/q");
    const GeoDetailConstPtr detail = finish(b);

    for (const GeoUsdConvertOptions& options : { GeoUsdConvertOptions(), nativeOptions() }) {
        const std::map<SdfPath, TfToken> prims = pullAll(*serve(detail, SdfPath::AbsoluteRootPath(), options));
        EXPECT_EQ(prims.count(SdfPath("/geo/packed")), 0u);
        for (const auto& [path, type] : prims) {
            if (!type.IsEmpty()) {
                EXPECT_EQ(path, SdfPath("/geo/q"));
            }
        }
        ASSERT_EQ(prims.count(SdfPath("/geo/q")), 1u);
        EXPECT_EQ(prims.at(SdfPath("/geo/q")), HdPrimTypeTokens->mesh);
    }
}

namespace {

// The warnings of the prototypes of @p convert.
std::vector<std::string>
prototypeWarningsOf(const GeoUsdConvert& convert)
{
    std::vector<std::string> warnings;
    for (std::size_t i = 0; i < convert.partitionCount(); ++i) {
        for (const std::shared_ptr<const GeoUsdConvert>& prototype : convert.partitionPrototypes(i)) {
            warnings.insert(warnings.end(), prototype->warnings().begin(), prototype->warnings().end());
        }
    }

    return warnings;
}

} // namespace

TEST(GeoSceneIndex, AbsolutePathsInsidePackedGeometryLieUnderThePrototype)
{
    GeoDetailBuilder inner;
    const GeoOffset quad = addQuad(inner, 0., 0., nullptr);
    const GeoOffset pivot = inner.appendPoints(1);
    geoAppendPackedUSD(inner, pivot, "/geo/packed", geoMatrixIdentity(), translation(1., 0., 0.), GeoBounds { { 0., 0., 0. }, { 1., 1., 0. } });
    addPathAttribute(inner).setString(std::size_t(quad), "/a/b");
    const GeoDetailConstPtr prototype = finish(inner);
    GeoDetailBuilder outer;
    for (int i = 0; i < 2; ++i) {
        const double x = 2. * double(i);
        const GeoOffset copy = outer.appendPoints(1);
        outer.setPointPosition(copy, x, 0., 0.);
        geoAppendPackedGeometry(outer, copy, prototype, translation(x, 0., 0.));
    }
    const GeoDetailConstPtr detail = finish(outer);

    for (const GeoUsdConvertOptions& options : { GeoUsdConvertOptions(), nativeOptions() }) {
        const bool native = options.packedMode == eGeoUsdPackedNativeInstances;
        const std::string mode = native ? "native" : "point instancer";
        const SdfPath root = native ? nativeRoot() : quadRoot();
        const GeoSceneIndexRefPtr index = serve(detail, SdfPath::AbsoluteRootPath(), options);
        const std::shared_ptr<const GeoUsdConvert> convert = index->convert();
        ASSERT_TRUE(convert != nullptr) << mode;

        const SdfPath mesh = root.AppendPath(SdfPath("a/b"));
        EXPECT_TRUE(convert->hasSpec(mesh)) << mode;
        EXPECT_FALSE(convert->hasSpec(SdfPath("/a"))) << mode;
        const std::map<SdfPath, TfToken> prims = pullAll(*index);
        EXPECT_EQ(prims.count(SdfPath("/a")), 0u) << mode;
        EXPECT_EQ(prims.count(SdfPath("/geo/packed")), 0u) << mode;
        ASSERT_EQ(prims.count(mesh), 1u) << mode;
        EXPECT_EQ(prims.at(mesh), HdPrimTypeTokens->mesh) << mode;
        for (const auto& [path, type] : prims) {
            if (type == HdPrimTypeTokens->mesh) {
                EXPECT_EQ(path, mesh) << mode;
            }
        }

        const std::vector<std::string> warnings = prototypeWarningsOf(*convert);
        EXPECT_EQ(std::count(warnings.begin(), warnings.end(), std::string("A packed USD primitive inside packed geometry is not exported")), 1) << mode;
    }
}

TEST(GeoSceneIndex, ANativeInstanceMoveDirtiesOnlyTheInstancerPrimvars)
{
    const Transition t(makeQuadCopies(0.), makeQuadCopies(1.), nativeOptions());
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
    ASSERT_EQ(t.recorder.dirtied.size(), 1u);
    ASSERT_EQ(t.recorder.dirtied.count(nativeInstancerPath().GetString()), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at(nativeInstancerPath().GetString());
    EXPECT_EQ(dirty, locators({ HdPrimvarsSchema::GetDefaultLocator().Append(HdInstancerTokens->instanceTransforms) })) << describe(dirty);

    EXPECT_EQ(instanceXs(t.index->GetPrim(nativeInstancerPath())), std::vector<double>({ 0., 2., 5. }));
}

TEST(GeoSceneIndex, IdenticalNativeInstancesSendNothing)
{
    const Transition t(makeQuadCopies(0.), makeQuadCopies(0.), nativeOptions());
    EXPECT_TRUE(t.recorder.silent()) << (t.recorder.dirtied.empty() ? std::string() : t.recorder.dirtied.begin()->first);
}

TEST(GeoSceneIndex, EachViewportLodDrawsThroughItsOwnPrototype)
{
    const GeoSceneIndexRefPtr index = serve(makeLodCopies(everyLod()));
    pullAll(*index);
    expectOnePrototypePerLod(*index, instancerPath(), lodRoot());

    const VtValue translations = primvarValue(index->GetPrim(instancerPath()), HdInstancerTokens->instanceTranslations);
    ASSERT_TRUE(translations.IsHolding<VtVec3fArray>());
    EXPECT_EQ(translations.UncheckedGet<VtVec3fArray>().size(), 5u);
}

TEST(GeoSceneIndex, EachViewportLodDrawsThroughItsOwnNativePrototype)
{
    const GeoSceneIndexRefPtr index = serve(makeLodCopies(everyLod()), SdfPath::AbsoluteRootPath(), nativeOptions());
    pullAll(*index);
    expectOnePrototypePerLod(*index, nativeInstancerPath(), nativeRoot());
    EXPECT_EQ(instanceXs(index->GetPrim(nativeInstancerPath())), std::vector<double>({ 0., 2., 4., 6., 8. }));
}

TEST(GeoSceneIndex, AStandInFlattensInstancersNestedInItsPrototype)
{
    for (const GeoUsdConvertOptions& options : { GeoUsdConvertOptions(), nativeOptions() }) {
        const bool native = options.packedMode == eGeoUsdPackedNativeInstances;
        const GeoSceneIndexRefPtr index = serve(makeLodCopies({ "full", "points", "box", "centroid" }, makeScaledQuadPair()), SdfPath::AbsoluteRootPath(), options);
        pullAll(*index);
        const SdfPath root = native ? nativeRoot() : lodRoot();
        const std::string mode = native ? "native" : "point instancer";

        const HdSceneIndexPrim points = index->GetPrim(standInOf(root, "points"));
        expectExtent(points, GfVec3d(0.), GfVec3d(5., 2., 0.), mode);
        const VtVec3fArray scatter = pointsOf(points);
        EXPECT_EQ(scatter.size(), 8u) << mode;
        for (const GfVec3f& corner : { GfVec3f(1.f, 1.f, 0.f), GfVec3f(3.f, 0.f, 0.f), GfVec3f(5.f, 2.f, 0.f) }) {
            EXPECT_NE(std::find(scatter.begin(), scatter.end(), corner), scatter.end()) << mode << " " << corner;
        }

        const VtVec3fArray corners = pointsOf(index->GetPrim(standInOf(root, "box")));
        ASSERT_EQ(corners.size(), 8u) << mode;
        EXPECT_EQ(corners[0], GfVec3f(0.f, 0.f, 0.f)) << mode;
        EXPECT_EQ(corners[7], GfVec3f(5.f, 2.f, 0.f)) << mode;

        EXPECT_EQ(pointsOf(index->GetPrim(standInOf(root, "centroid"))), VtVec3fArray({ GfVec3f(2.5f, 1.f, 0.f) })) << mode;
    }
}

namespace {

void
expectNear(const GfVec3d& actual,
           const GfVec3d& expected,
           const std::string& what)
{
    for (int k = 0; k < 3; ++k) {
        EXPECT_NEAR(actual[k], expected[k], 1e-5) << what << " axis " << k;
    }
}

} // namespace

TEST(GeoSceneIndex, NativeBoundsMatchTheServedExtentOfWidePointsAndCurves)
{
    const std::vector<std::pair<std::string, GeoDetailConstPtr>> details = {
        { "points with pscale", makePoints(0.25f) },
        { "points with default widths", makePoints(0.f) },
        { "one curve", makeCurve() },
        { "two curves", makeCurves() },
    };
    for (const auto& [name, detail] : details) {
        const GeoSceneIndexRefPtr index = serve(detail);
        const std::shared_ptr<const GeoUsdConvert> convert = index->convert();
        ASSERT_TRUE(convert != nullptr) << name;
        std::size_t checked = 0;
        for (std::size_t partition = 0; partition < convert->partitionCount(); ++partition) {
            const GeoUsdPrimKindEnum kind = convert->partitionKind(partition);
            if ((kind != eGeoUsdPrimPoints) && (kind != eGeoUsdPrimCurves)) {
                continue;
            }
            ++checked;
            const SdfPath path = convert->partitionPath(partition);
            const std::string what = name + " " + path.GetString();
            EXPECT_GT(convert->partitionWidthPadding(partition), 0.f) << what;
            const HdExtentSchema extent = HdExtentSchema::GetFromParent(index->GetPrim(index->indexPath(path)).dataSource);
            const GfVec3d lo = typed<GfVec3d>(extent.GetMin());
            const GfVec3d hi = typed<GfVec3d>(extent.GetMax());

            GeoBounds byPartition, byPrim;
            ASSERT_TRUE(GeoViewerLayer::partitionBounds(*convert, partition, &byPartition)) << what;
            expectNear(GfVec3d(byPartition.min[0], byPartition.min[1], byPartition.min[2]), lo, what + " partition min");
            expectNear(GfVec3d(byPartition.max[0], byPartition.max[1], byPartition.max[2]), hi, what + " partition max");
            ASSERT_TRUE(GeoViewerLayer::primBounds(*convert, path.GetString(), &byPrim)) << what;
            expectNear(GfVec3d(byPrim.min[0], byPrim.min[1], byPrim.min[2]), lo, what + " prim min");
            expectNear(GfVec3d(byPrim.max[0], byPrim.max[1], byPrim.max[2]), hi, what + " prim max");
        }
        EXPECT_GT(checked, 0u) << name;
    }
}

TEST(GeoSceneIndex, AStandInCoversTheServedExtentOfWidePoints)
{
    for (const GeoUsdConvertOptions& options : { GeoUsdConvertOptions(), nativeOptions() }) {
        const bool native = options.packedMode == eGeoUsdPackedNativeInstances;
        const std::string mode = native ? "native" : "point instancer";
        const GeoSceneIndexRefPtr index = serve(makeLodCopies({ "full", "box", "centroid" }, makePoints(0.25f)), SdfPath::AbsoluteRootPath(), options);
        const std::map<SdfPath, TfToken> prims = pullAll(*index);
        const SdfPath root = native ? nativeRoot() : lodRoot();

        SdfPath gprim;
        for (const auto& [path, type] : prims) {
            if (path.HasPrefix(root) && (type == HdPrimTypeTokens->points)) {
                gprim = path;
            }
        }
        ASSERT_FALSE(gprim.IsEmpty()) << mode;
        const HdExtentSchema extent = HdExtentSchema::GetFromParent(index->GetPrim(gprim).dataSource);
        const GfVec3d lo = typed<GfVec3d>(extent.GetMin());
        const GfVec3d hi = typed<GfVec3d>(extent.GetMax());
        const VtVec3fArray positions = pointsOf(index->GetPrim(gprim));
        ASSERT_FALSE(positions.empty()) << mode;
        EXPECT_LT(lo[0], double(positions[0][0])) << mode;

        const VtVec3fArray corners = pointsOf(index->GetPrim(standInOf(root, "box")));
        ASSERT_EQ(corners.size(), 8u) << mode;
        expectNear(GfVec3d(corners[0]), lo, mode + " box min");
        expectNear(GfVec3d(corners[7]), hi, mode + " box max");

        const VtVec3fArray centroid = pointsOf(index->GetPrim(standInOf(root, "centroid")));
        ASSERT_EQ(centroid.size(), 1u) << mode;
        expectNear(GfVec3d(centroid[0]), (lo + hi) * 0.5, mode + " centroid");
    }
}

TEST(GeoSceneIndex, UnsetOrUnknownViewportLodDrawsInFull)
{
    const GeoSceneIndexRefPtr index = serve(makeLodCopies({ "", "full", "sideways" }));
    pullAll(*index);
    const SdfPath root = lodRoot();
    const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(index->GetPrim(instancerPath()).dataSource);
    EXPECT_EQ(typed<VtArray<SdfPath>>(topology.GetPrototypes()), VtArray<SdfPath>({ root }));
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(root), VtIntArray({ 0, 1, 2 }));
    EXPECT_EQ(index->GetChildPrimPaths(root.GetParentPath()), SdfPathVector({ root }));
}

TEST(GeoSceneIndex, AllHiddenCopiesKeepAnInstancerWithNoInstances)
{
    const GeoSceneIndexRefPtr index = serve(makeLodCopies({ "hidden", "hidden" }));
    pullAll(*index);
    const SdfPath root = lodRoot();
    const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(index->GetPrim(instancerPath()).dataSource);
    ASSERT_TRUE(topology.IsDefined());
    EXPECT_EQ(typed<VtArray<SdfPath>>(topology.GetPrototypes()), VtArray<SdfPath>({ root }));
    EXPECT_TRUE(topology.ComputeInstanceIndicesForProto(root).empty());
}

TEST(GeoSceneIndex, MovingAViewportLodBetweenCopiesDirtiesOnlyTheInstanceIndices)
{
    const Transition t(makeLodCopies({ "full", "box", "full" }), makeLodCopies({ "box", "full", "full" }));
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
    ASSERT_EQ(t.recorder.dirtied.size(), 1u);
    ASSERT_EQ(t.recorder.dirtied.count(instancerPath().GetString()), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at(instancerPath().GetString());
    EXPECT_EQ(dirty, locators({ HdInstancerTopologySchema::GetDefaultLocator().Append(HdInstancerTopologySchemaTokens->instanceIndices) })) << describe(dirty);

    const SdfPath root = lodRoot();
    const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(t.index->GetPrim(instancerPath()).dataSource);
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(root), VtIntArray({ 1, 2 }));
    EXPECT_EQ(topology.ComputeInstanceIndicesForProto(standInOf(root, "box")), VtIntArray({ 0 }));
}

TEST(GeoSceneIndex, ANewViewportLodAddsOnlyItsStandIn)
{
    const Transition t(makeLodCopies({ "full", "full", "full" }), makeLodCopies({ "full", "points", "hidden" }));
    const SdfPath root = lodRoot();
    EXPECT_EQ(t.recorder.added, std::vector<std::string>({ standInOf(root, "points").GetString() }));
    EXPECT_TRUE(t.recorder.removed.empty());
    ASSERT_EQ(t.recorder.dirtied.size(), 1u);
    ASSERT_EQ(t.recorder.dirtied.count(instancerPath().GetString()), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at(instancerPath().GetString());
    EXPECT_EQ(dirty, locators({ HdInstancerTopologySchema::GetDefaultLocator() })) << describe(dirty);

    const Transition back(makeLodCopies({ "full", "points", "hidden" }), makeLodCopies({ "full", "full", "full" }));
    EXPECT_EQ(back.recorder.removed, std::vector<std::string>({ standInOf(root, "points").GetString() }));
    EXPECT_TRUE(back.recorder.added.empty());
    ASSERT_EQ(back.recorder.dirtied.size(), 1u);
    EXPECT_EQ(back.recorder.dirtied.count(instancerPath().GetString()), 1u);
}

TEST(GeoSceneIndex, IdenticalViewportLodsSendNothing)
{
    const Transition t(makeLodCopies(everyLod()), makeLodCopies(everyLod()));
    EXPECT_TRUE(t.recorder.silent()) << (t.recorder.dirtied.empty() ? std::string() : t.recorder.dirtied.begin()->first);
}

namespace {

GeoUsdConvertOptions
volumeOptions(const QTemporaryDir& dir)
{
    GeoUsdConvertOptions options;
    options.volumeDirectory = dir.path().toStdString();

    return options;
}

SdfPath
volumePathOf(const GeoUsdConvert& convert)
{
    for (std::size_t i = 0; i < convert.partitionCount(); ++i) {
        if (convert.partitionKind(i) == eGeoUsdPrimVolume) {
            return convert.partitionPath(i);
        }
    }

    return SdfPath();
}

// The field prims the convert's field:<name> relationships on @p volume target, by name.
std::map<TfToken, SdfPath>
stagedFields(const GeoUsdConvert& convert,
             const SdfPath& volume)
{
    std::map<TfToken, SdfPath> fields;
    VtValue properties;
    convert.field(volume, SdfChildrenKeys->PropertyChildren, &properties);
    for (const TfToken& property : properties.GetWithDefault<TfTokenVector>()) {
        const std::string& name = property.GetString();
        VtValue targets;
        if (name.rfind("field:", 0) == 0 && convert.field(volume.AppendProperty(property), SdfFieldKeys->TargetPaths, &targets) && targets.IsHolding<SdfPathListOp>()) {
            const SdfPathVector& items = targets.UncheckedGet<SdfPathListOp>().GetExplicitItems();
            if (items.size() == 1) {
                fields[TfToken(name.substr(6))] = items.front();
            }
        }
    }

    return fields;
}

std::map<TfToken, SdfPath>
servedBinding(const HdSceneIndexPrim& prim)
{
    std::map<TfToken, SdfPath> binding;
    const HdVolumeFieldBindingSchema schema = HdVolumeFieldBindingSchema::GetFromParent(prim.dataSource);
    for (const TfToken& name : schema.GetVolumeFieldBindingNames()) {
        binding[name] = typed<SdfPath>(schema.GetVolumeFieldBinding(name));
    }

    return binding;
}

} // namespace

TEST(GeoSceneIndex, AFogVolumeIsAVolumeBoundToAnOpenVDBFieldPerGrid)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const GeoSceneIndexRefPtr index = serve(makeVolume({ { fogCube(), "density" }, { fogCube(0.5f), "temperature" } }), SdfPath::AbsoluteRootPath(), volumeOptions(dir));
    const std::shared_ptr<const GeoUsdConvert> convert = index->convert();
    ASSERT_TRUE(convert != nullptr);
    const SdfPath volume = volumePathOf(*convert);
    ASSERT_FALSE(volume.IsEmpty());

    const HdSceneIndexPrim prim = index->GetPrim(volume);
    EXPECT_EQ(prim.primType, HdPrimTypeTokens->volume);
    EXPECT_EQ(originOf(prim), volume);
    const HdXformSchema xform = HdXformSchema::GetFromParent(prim.dataSource);
    EXPECT_EQ(typed<GfMatrix4d>(xform.GetMatrix()), GeoSceneIndex::convertWorld(*convert, volume));
    EXPECT_TRUE(typed<bool>(xform.GetResetXformStack()));
    const VtValue extent = convertValue(*convert, volume.AppendProperty(UsdGeomTokens->extent));
    ASSERT_TRUE(extent.IsHolding<VtVec3fArray>());
    expectExtent(prim, GfVec3d(extent.UncheckedGet<VtVec3fArray>()[0]), GfVec3d(extent.UncheckedGet<VtVec3fArray>()[1]), volume.GetString());

    const std::map<TfToken, SdfPath> staged = stagedFields(*convert, volume);
    EXPECT_EQ(staged.size(), 2u);
    EXPECT_EQ(servedBinding(prim), staged);
    for (const auto& [name, field] : staged) {
        const HdSceneIndexPrim fieldPrim = index->GetPrim(field);
        EXPECT_EQ(fieldPrim.primType, TfToken("openvdbAsset")) << field;
        EXPECT_EQ(originOf(fieldPrim), field);
        const HdVolumeFieldSchema schema = HdVolumeFieldSchema::GetFromParent(fieldPrim.dataSource);
        const VtValue file = convertValue(*convert, field.AppendProperty(UsdVolTokens->filePath));
        ASSERT_TRUE(file.IsHolding<SdfAssetPath>()) << field;
        const SdfAssetPath served = typed<SdfAssetPath>(schema.GetFilePath());
        EXPECT_EQ(served.GetAssetPath(), file.UncheckedGet<SdfAssetPath>().GetAssetPath()) << field;
        EXPECT_FALSE(served.GetResolvedPath().empty()) << field;
        EXPECT_EQ(VtValue(typed<TfToken>(schema.GetFieldName())), convertValue(*convert, field.AppendProperty(UsdVolTokens->fieldName))) << field;
        EXPECT_EQ(VtValue(typed<int>(schema.GetFieldIndex())), convertValue(*convert, field.AppendProperty(UsdVolTokens->fieldIndex))) << field;
        EXPECT_EQ(VtValue(typed<TfToken>(schema.GetFieldDataType())), convertValue(*convert, field.AppendProperty(UsdVolTokens->fieldDataType))) << field;
        const HdTokenDataSourceHandle fieldClass = HdTokenDataSource::Cast(schema.GetContainer()->Get(UsdVolTokens->fieldClass));
        EXPECT_EQ(typed<TfToken>(fieldClass), TfToken("fogVolume")) << field;
    }
    EXPECT_EQ(staged.count(TfToken("density")), 1u);
    EXPECT_EQ(staged.count(TfToken("temperature")), 1u);
}

TEST(GeoSceneIndex, AVolumeDrawnAsAnIsosurfaceIsNotServed)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const GeoSceneIndexRefPtr index = serve(makeVolume({ { levelSetSphere(), "surface" } }), SdfPath::AbsoluteRootPath(), volumeOptions(dir));
    EXPECT_TRUE(pullAll(*index).empty());
}

TEST(GeoSceneIndex, AFogGridKeepsAVolumeWithALevelSetServed)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const GeoSceneIndexRefPtr index = serve(makeVolume({ { levelSetSphere(), "surface" }, { fogCube(), "density" } }), SdfPath::AbsoluteRootPath(), volumeOptions(dir));
    const SdfPath volume = volumePathOf(*index->convert());
    EXPECT_EQ(index->GetPrim(volume).primType, HdPrimTypeTokens->volume);
    EXPECT_EQ(servedBinding(index->GetPrim(volume)).size(), 2u);
}

TEST(GeoSceneIndex, AFieldWithNoFileIsNeitherServedNorBound)
{
    GeoUsdConvertOptions options;
    // Under a file, so the volume's grids cannot be written.
    options.volumeDirectory = "/dev/null/vdb";
    const GeoSceneIndexRefPtr index = serve(makeVolume({ { fogCube(), "density" } }), SdfPath::AbsoluteRootPath(), options);
    const std::shared_ptr<const GeoUsdConvert> convert = index->convert();
    const SdfPath volume = volumePathOf(*convert);
    ASSERT_FALSE(volume.IsEmpty());
    EXPECT_FALSE(convert->volumeWriteFailures().empty());
    const HdSceneIndexPrim prim = index->GetPrim(volume);
    EXPECT_EQ(prim.primType, HdPrimTypeTokens->volume);
    EXPECT_TRUE(servedBinding(prim).empty());
    for (const auto& entry : pullAll(*index)) {
        EXPECT_NE(entry.second, TfToken("openvdbAsset")) << entry.first;
    }
}

TEST(GeoSceneIndex, ANewDensityDirtiesOnlyTheField)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const Transition t(makeVolume({ { fogCube(1.f), "density" } }), makeVolume({ { fogCube(0.5f), "density" } }), volumeOptions(dir));
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
    const SdfPath volume = volumePathOf(*t.index->convert());
    const SdfPath field = stagedFields(*t.index->convert(), volume).at(TfToken("density"));
    EXPECT_EQ(t.recorder.dirtied.count(volume.GetString()), 0u);
    ASSERT_EQ(t.recorder.dirtied.count(field.GetString()), 1u);
    const HdDataSourceLocatorSet& dirty = t.recorder.dirtied.at(field.GetString());
    EXPECT_EQ(dirty, locators({ HdVolumeFieldSchema::GetDefaultLocator() })) << describe(dirty);
}

TEST(GeoSceneIndex, AMovedGridDirtiesTheExtentAndTheField)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const Transition t(makeVolume({ { fogCube(1.f, 0.), "density" } }), makeVolume({ { fogCube(1.f, 2.), "density" } }), volumeOptions(dir));
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_TRUE(t.recorder.removed.empty());
    const SdfPath volume = volumePathOf(*t.index->convert());
    const SdfPath field = stagedFields(*t.index->convert(), volume).at(TfToken("density"));
    ASSERT_EQ(t.recorder.dirtied.count(volume.GetString()), 1u);
    EXPECT_EQ(t.recorder.dirtied.at(volume.GetString()), locators({ HdExtentSchema::GetDefaultLocator() })) << describe(t.recorder.dirtied.at(volume.GetString()));
    ASSERT_EQ(t.recorder.dirtied.count(field.GetString()), 1u);
    EXPECT_EQ(t.recorder.dirtied.at(field.GetString()), locators({ HdVolumeFieldSchema::GetDefaultLocator() }));
}

TEST(GeoSceneIndex, ARenamedGridRebindsTheVolume)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const Transition t(makeVolume({ { fogCube(), "density" } }), makeVolume({ { fogCube(), "smoke" } }), volumeOptions(dir));
    const SdfPath volume = volumePathOf(*t.index->convert());
    EXPECT_EQ(t.recorder.removed, std::vector<std::string>({ volume.AppendChild(TfToken("density")).GetString() }));
    EXPECT_EQ(t.recorder.added, std::vector<std::string>({ volume.AppendChild(TfToken("smoke")).GetString() }));
    ASSERT_EQ(t.recorder.dirtied.count(volume.GetString()), 1u);
    EXPECT_TRUE(t.recorder.dirtied.at(volume.GetString()).Contains(HdVolumeFieldBindingSchema::GetDefaultLocator())) << describe(t.recorder.dirtied.at(volume.GetString()));
    EXPECT_EQ(servedBinding(t.index->GetPrim(volume)), (std::map<TfToken, SdfPath> { { TfToken("smoke"), volume.AppendChild(TfToken("smoke")) } }));
}

TEST(GeoSceneIndex, AFogVolumeTurnedLevelSetIsRemoved)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const Transition t(makeVolume({ { fogCube(), "density" } }), makeVolume({ { levelSetSphere(), "density" } }), volumeOptions(dir));
    const SdfPath volume = volumePathOf(*t.index->convert());
    EXPECT_FALSE(t.recorder.removed.empty());
    EXPECT_TRUE(t.recorder.added.empty());
    EXPECT_EQ(t.index->GetPrim(volume).dataSource, nullptr);
}

namespace {

std::vector<std::array<double, 3>>
threeVolumeOffsets()
{
    return { { -1.5, 0., 0. }, { 0.5, 0., 0. }, { 2.5, 0., 0. } };
}

// The paths of the prims of @p type that @p index serves, in path order.
SdfPathVector
servedOfType(const HdSceneIndexBase& index,
             const TfToken& type)
{
    SdfPathVector paths;
    for (const auto& [path, primType] : pullAll(index)) {
        if (primType == type) {
            paths.push_back(path);
        }
    }

    return paths;
}

} // namespace

TEST(GeoSceneIndex, APackedFogVolumeIsServedOnceUnderItsPrototype)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const GeoSceneIndexRefPtr index = serve(makeVolumeCopies(fogCube(), threeVolumeOffsets()), SdfPath::AbsoluteRootPath(), volumeOptions(dir));
    const std::shared_ptr<const GeoUsdConvert> convert = index->convert();
    ASSERT_TRUE(convert != nullptr);

    const SdfPathVector volumes = servedOfType(*index, HdPrimTypeTokens->volume);
    ASSERT_EQ(volumes.size(), 1u);
    const SdfPath volume = volumes.front();
    EXPECT_TRUE(volume.HasPrefix(quadRoot())) << volume;
    EXPECT_EQ(index->volumePaths(), volumes);
    EXPECT_TRUE(convert->hasSpec(volume));

    const HdSceneIndexPrim prim = index->GetPrim(volume);
    EXPECT_EQ(originOf(prim), volume);
    const HdInstancedBySchema instancedBy = HdInstancedBySchema::GetFromParent(prim.dataSource);
    EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPaths()), VtArray<SdfPath>({ instancerPath() }));
    EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPrototypeRoots()), VtArray<SdfPath>({ quadRoot() }));
    expectIdentityWorld(prim, volume.GetString());

    const HdSceneIndexPrim instancer = index->GetPrim(instancerPath());
    EXPECT_EQ(HdInstancerTopologySchema::GetFromParent(instancer.dataSource).ComputeInstanceIndicesForProto(volume), VtIntArray({ 0, 1, 2 }));
    const VtValue translations = primvarValue(instancer, HdInstancerTokens->instanceTranslations);
    ASSERT_TRUE(translations.IsHolding<VtVec3fArray>());
    EXPECT_EQ(translations.UncheckedGet<VtVec3fArray>(), VtVec3fArray({ GfVec3f(-1.5f, 0.f, 0.f), GfVec3f(0.5f, 0.f, 0.f), GfVec3f(2.5f, 0.f, 0.f) }));

    const std::map<TfToken, SdfPath> staged = stagedFields(*convert, volume);
    ASSERT_EQ(staged.size(), 1u);
    EXPECT_EQ(staged.count(TfToken("density")), 1u);
    EXPECT_EQ(servedBinding(prim), staged);
    EXPECT_EQ(servedOfType(*index, TfToken("openvdbAsset")), SdfPathVector({ staged.begin()->second }));
    for (const auto& [name, field] : staged) {
        EXPECT_TRUE(field.HasPrefix(quadRoot())) << field;
        const HdSceneIndexPrim fieldPrim = index->GetPrim(field);
        EXPECT_EQ(originOf(fieldPrim), field);
        const HdVolumeFieldSchema schema = HdVolumeFieldSchema::GetFromParent(fieldPrim.dataSource);
        const VtValue file = convertValue(*convert, field.AppendProperty(UsdVolTokens->filePath));
        ASSERT_TRUE(file.IsHolding<SdfAssetPath>()) << field;
        const SdfAssetPath served = typed<SdfAssetPath>(schema.GetFilePath());
        EXPECT_EQ(served.GetAssetPath(), file.UncheckedGet<SdfAssetPath>().GetAssetPath()) << field;
        EXPECT_FALSE(served.GetResolvedPath().empty()) << field;
        EXPECT_EQ(VtValue(typed<TfToken>(schema.GetFieldName())), convertValue(*convert, field.AppendProperty(UsdVolTokens->fieldName))) << field;
    }
}

TEST(GeoSceneIndex, ANativeInstancedFogVolumeIsServedOnceUnderItsPrototype)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    GeoUsdConvertOptions options = volumeOptions(dir);
    options.packedMode = eGeoUsdPackedNativeInstances;
    const GeoSceneIndexRefPtr index = serve(makeVolumeCopies(fogCube(), threeVolumeOffsets()), SdfPath::AbsoluteRootPath(), options);
    const std::shared_ptr<const GeoUsdConvert> convert = index->convert();
    ASSERT_TRUE(convert != nullptr);

    const SdfPathVector volumes = servedOfType(*index, HdPrimTypeTokens->volume);
    ASSERT_EQ(volumes.size(), 1u);
    const SdfPath volume = volumes.front();
    EXPECT_TRUE(volume.HasPrefix(nativeRoot())) << volume;
    EXPECT_EQ(index->volumePaths(), volumes);
    EXPECT_TRUE(convert->hasSpec(volume));

    const HdSceneIndexPrim prim = index->GetPrim(volume);
    EXPECT_EQ(originOf(prim), volume);
    const HdInstancedBySchema instancedBy = HdInstancedBySchema::GetFromParent(prim.dataSource);
    EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPaths()), VtArray<SdfPath>({ nativeInstancerPath() }));
    EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPrototypeRoots()), VtArray<SdfPath>({ nativeRoot() }));
    expectIdentityWorld(prim, volume.GetString());

    const HdSceneIndexPrim instancer = index->GetPrim(nativeInstancerPath());
    EXPECT_EQ(HdInstancerTopologySchema::GetFromParent(instancer.dataSource).ComputeInstanceIndicesForProto(volume), VtIntArray({ 0, 1, 2 }));
    EXPECT_EQ(instanceXs(instancer), std::vector<double>({ -1.5, 0.5, 2.5 }));

    const std::map<TfToken, SdfPath> staged = stagedFields(*convert, volume);
    ASSERT_EQ(staged.size(), 1u);
    EXPECT_EQ(staged.count(TfToken("density")), 1u);
    EXPECT_EQ(servedBinding(prim), staged);
    EXPECT_EQ(servedOfType(*index, TfToken("openvdbAsset")), SdfPathVector({ staged.begin()->second }));
    for (const auto& [name, field] : staged) {
        EXPECT_TRUE(field.HasPrefix(nativeRoot())) << field;
        const HdSceneIndexPrim fieldPrim = index->GetPrim(field);
        EXPECT_EQ(originOf(fieldPrim), field);
        const HdVolumeFieldSchema schema = HdVolumeFieldSchema::GetFromParent(fieldPrim.dataSource);
        const VtValue file = convertValue(*convert, field.AppendProperty(UsdVolTokens->filePath));
        ASSERT_TRUE(file.IsHolding<SdfAssetPath>()) << field;
        const SdfAssetPath served = typed<SdfAssetPath>(schema.GetFilePath());
        EXPECT_EQ(served.GetAssetPath(), file.UncheckedGet<SdfAssetPath>().GetAssetPath()) << field;
        EXPECT_FALSE(served.GetResolvedPath().empty()) << field;
    }
}

TEST(GeoSceneIndex, AFogVolumePackedTwiceIsServedOnceUnderBothInstancers)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const GeoDetailConstPtr copies = makeVolumeCopies(fogCube(), threeVolumeOffsets());
    GeoDetailBuilder b;
    for (const double y : { 0., 3. }) {
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, 0., y, 0.);
        geoAppendPackedGeometry(b, pivot, copies, translation(0., y, 0.));
    }
    const GeoSceneIndexRefPtr index = serve(finish(b), SdfPath::AbsoluteRootPath(), volumeOptions(dir));
    const std::shared_ptr<const GeoUsdConvert> convert = index->convert();
    ASSERT_TRUE(convert != nullptr);

    const SdfPathVector instancers = servedOfType(*index, HdPrimTypeTokens->instancer);
    ASSERT_EQ(instancers.size(), 2u);
    EXPECT_EQ(instancers.front(), instancerPath());
    const SdfPath innerInstancer = instancers.back();
    EXPECT_TRUE(innerInstancer.HasPrefix(quadRoot())) << innerInstancer;
    const HdSceneIndexPrim inner = index->GetPrim(innerInstancer);
    const VtArray<SdfPath> innerRoots = typed<VtArray<SdfPath>>(HdInstancerTopologySchema::GetFromParent(inner.dataSource).GetPrototypes());
    ASSERT_EQ(innerRoots.size(), 1u);
    const SdfPath innerRoot = innerRoots.front();
    EXPECT_TRUE(innerRoot.HasPrefix(innerInstancer)) << innerRoot;

    const SdfPathVector volumes = servedOfType(*index, HdPrimTypeTokens->volume);
    ASSERT_EQ(volumes.size(), 1u);
    const SdfPath volume = volumes.front();
    EXPECT_TRUE(volume.HasPrefix(innerRoot)) << volume;
    EXPECT_EQ(index->volumePaths(), volumes);
    EXPECT_TRUE(convert->hasSpec(volume));
    const HdSceneIndexPrim prim = index->GetPrim(volume);
    EXPECT_EQ(originOf(prim), volume);

    // The volume is instanced by the inner instancer, which the outer one instances in turn.
    const HdInstancedBySchema volumeBy = HdInstancedBySchema::GetFromParent(prim.dataSource);
    EXPECT_EQ(typed<VtArray<SdfPath>>(volumeBy.GetPaths()), VtArray<SdfPath>({ innerInstancer }));
    EXPECT_EQ(typed<VtArray<SdfPath>>(volumeBy.GetPrototypeRoots()), VtArray<SdfPath>({ innerRoot }));
    const HdInstancedBySchema innerBy = HdInstancedBySchema::GetFromParent(inner.dataSource);
    EXPECT_EQ(typed<VtArray<SdfPath>>(innerBy.GetPaths()), VtArray<SdfPath>({ instancerPath() }));
    EXPECT_EQ(typed<VtArray<SdfPath>>(innerBy.GetPrototypeRoots()), VtArray<SdfPath>({ quadRoot() }));

    EXPECT_EQ(HdInstancerTopologySchema::GetFromParent(inner.dataSource).ComputeInstanceIndicesForProto(volume), VtIntArray({ 0, 1, 2 }));
    const HdSceneIndexPrim outer = index->GetPrim(instancerPath());
    EXPECT_EQ(HdInstancerTopologySchema::GetFromParent(outer.dataSource).ComputeInstanceIndicesForProto(innerInstancer), VtIntArray({ 0, 1 }));

    const std::map<TfToken, SdfPath> staged = stagedFields(*convert, volume);
    ASSERT_EQ(staged.size(), 1u);
    EXPECT_EQ(servedBinding(prim), staged);
    EXPECT_EQ(servedOfType(*index, TfToken("openvdbAsset")), SdfPathVector({ staged.begin()->second }));
    for (const auto& [name, field] : staged) {
        EXPECT_TRUE(field.HasPrefix(innerRoot)) << field;
        const SdfAssetPath served = typed<SdfAssetPath>(HdVolumeFieldSchema::GetFromParent(index->GetPrim(field).dataSource).GetFilePath());
        EXPECT_FALSE(served.GetResolvedPath().empty()) << field;
    }
}

namespace {

// The path of the first volume inside a prototype of @p convert, or empty.
SdfPath
prototypeVolumePathOf(const GeoUsdConvert& convert)
{
    for (std::size_t i = 0; i < convert.partitionCount(); ++i) {
        for (const std::shared_ptr<const GeoUsdConvert>& prototype : convert.partitionPrototypes(i)) {
            const SdfPath volume = volumePathOf(*prototype);
            if (!volume.IsEmpty()) {
                return volume;
            }
        }
    }

    return SdfPath();
}

} // namespace

TEST(GeoSceneIndex, APackedIsosurfaceVolumeIsATypelessPrimPlacedByItsInstancer)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const GeoSceneIndexRefPtr index = serve(makeVolumeCopies(levelSetSphere(), threeVolumeOffsets()), SdfPath::AbsoluteRootPath(), volumeOptions(dir));
    EXPECT_TRUE(servedOfType(*index, HdPrimTypeTokens->volume).empty());
    EXPECT_TRUE(servedOfType(*index, TfToken("openvdbAsset")).empty());
    EXPECT_TRUE(index->volumePaths().empty());

    const std::shared_ptr<const GeoUsdConvert> convert = index->convert();
    ASSERT_TRUE(convert != nullptr);
    const SdfPath volume = prototypeVolumePathOf(*convert);
    ASSERT_FALSE(volume.IsEmpty());
    EXPECT_TRUE(volume.HasPrefix(quadRoot())) << volume;

    // The isosurface mesh merged at this path draws through the instancer, picked as the volume.
    const std::map<SdfPath, TfToken> prims = pullAll(*index);
    ASSERT_EQ(prims.count(volume), 1u);
    EXPECT_TRUE(prims.at(volume).IsEmpty()) << prims.at(volume);
    const HdSceneIndexPrim prim = index->GetPrim(volume);
    EXPECT_EQ(originOf(prim), volume);
    const HdInstancedBySchema instancedBy = HdInstancedBySchema::GetFromParent(prim.dataSource);
    EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPaths()), VtArray<SdfPath>({ instancerPath() }));
    EXPECT_EQ(typed<VtArray<SdfPath>>(instancedBy.GetPrototypeRoots()), VtArray<SdfPath>({ quadRoot() }));
    expectIdentityWorld(prim, volume.GetString());

    const HdSceneIndexPrim instancer = index->GetPrim(instancerPath());
    EXPECT_EQ(HdInstancerTopologySchema::GetFromParent(instancer.dataSource).ComputeInstanceIndicesForProto(volume), VtIntArray({ 0, 1, 2 }));
    const VtValue translations = primvarValue(instancer, HdInstancerTokens->instanceTranslations);
    ASSERT_TRUE(translations.IsHolding<VtVec3fArray>());
    EXPECT_EQ(translations.UncheckedGet<VtVec3fArray>(), VtVec3fArray({ GfVec3f(-1.5f, 0.f, 0.f), GfVec3f(0.5f, 0.f, 0.f), GfVec3f(2.5f, 0.f, 0.f) }));
}

TEST(GeoSceneIndex, AVolumeOnlyStandInBoxesTheGridBounds)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::pair<const char*, openvdb::FloatGrid::Ptr> grids[] = { { "fog", fogCube() }, { "level set", levelSetSphere() } };
    for (const auto& [kind, grid] : grids) {
        const GeoDetailConstPtr volume = makeVolume({ { grid, "density" } });
        const GeoBounds bounds = geoVDBBounds(*volume, GeoOffset(0));
        ASSERT_FALSE(bounds == GeoBounds()) << kind;
        const GeoSceneIndexRefPtr index = serve(makeLodCopies({ "full", "box", "centroid" }, volume), SdfPath::AbsoluteRootPath(), volumeOptions(dir));
        pullAll(*index);

        const GfVec3d lo(bounds.min[0], bounds.min[1], bounds.min[2]);
        const GfVec3d hi(bounds.max[0], bounds.max[1], bounds.max[2]);
        const HdSceneIndexPrim box = index->GetPrim(standInOf(lodRoot(), "box"));
        const VtVec3fArray corners = pointsOf(box);
        ASSERT_EQ(corners.size(), 8u) << kind;
        EXPECT_EQ(corners[0], GfVec3f(lo)) << kind;
        EXPECT_EQ(corners[7], GfVec3f(hi)) << kind;
        expectExtent(box, GfVec3d(GfVec3f(lo)), GfVec3d(GfVec3f(hi)), kind);

        EXPECT_EQ(pointsOf(index->GetPrim(standInOf(lodRoot(), "centroid"))), VtVec3fArray({ (GfVec3f(lo) + GfVec3f(hi)) * 0.5f })) << kind;
    }
}

namespace {

const char* const kLook = "/Looks/viewerPreview";
const char* const kSubset = "NatronViewerPreview";

std::shared_ptr<const GeoMaterialAssignment>
subsetAssignment(const std::string& mesh,
                 const std::vector<int>& faces,
                 const std::string& material = kLook)
{
    auto assignment = std::make_shared<GeoMaterialAssignment>();
    assignment->material = material;
    assignment->subsetName = kSubset;
    assignment->subsets.push_back({ mesh, faces });

    return assignment;
}

std::shared_ptr<const GeoMaterialAssignment>
meshAssignment(const std::vector<std::string>& meshes,
               const std::string& material = kLook)
{
    auto assignment = std::make_shared<GeoMaterialAssignment>();
    assignment->material = material;
    assignment->subsetName = kSubset;
    assignment->meshes = meshes;

    return assignment;
}

SdfPath
boundTo(const HdSceneIndexPrim& prim,
        const TfToken& purpose)
{
    const HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(prim.dataSource);
    if (!bindings) {
        return SdfPath();
    }

    return typed<SdfPath>(bindings.GetMaterialBinding(purpose).GetPath());
}

bool
hasChild(const HdSceneIndexBase& index,
         const SdfPath& parent,
         const SdfPath& child)
{
    const SdfPathVector children = index.GetChildPrimPaths(parent);

    return std::find(children.begin(), children.end(), child) != children.end();
}

// Observes @p index from construction, after pulling every prim it serves, as Hydra would.
struct Observed {
    explicit Observed(const GeoSceneIndexRefPtr& sceneIndex)
        : index(sceneIndex)
    {
        index->AddObserver(HdSceneIndexObserverPtr(&recorder));
        pullAll(*index);
    }

    ~Observed()
    {
        index->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
    }

    Recorder recorder;
    GeoSceneIndexRefPtr index;
};

} // namespace

TEST(GeoSceneIndex, ASubsetAssignmentServesABoundGeomSubset)
{
    const SdfPath prefix("/viewer/geo0");
    const GeoSceneIndexRefPtr index = serve(makeQuads(0., true), prefix);
    index->setMaterialBindings(subsetAssignment("/geo/mesh_0", { 0, 1 }));

    const SdfPath mesh("/viewer/geo0/geo/mesh_0");
    const SdfPath subsetPath = mesh.AppendChild(TfToken(kSubset));
    EXPECT_TRUE(hasChild(*index, mesh, subsetPath));
    const std::map<SdfPath, TfToken> prims = pullAll(*index);
    ASSERT_EQ(prims.count(subsetPath), 1u);
    EXPECT_EQ(prims.at(subsetPath), HdPrimTypeTokens->geomSubset);

    const HdSceneIndexPrim subset = index->GetPrim(subsetPath);
    EXPECT_EQ(subset.primType, HdPrimTypeTokens->geomSubset);
    const HdGeomSubsetSchema schema = HdGeomSubsetSchema::GetFromParent(subset.dataSource);
    EXPECT_EQ(typed<TfToken>(schema.GetType()), HdGeomSubsetSchemaTokens->typeFaceSet);
    EXPECT_EQ(typed<VtIntArray>(schema.GetIndices()), VtIntArray({ 0, 1 }));
    EXPECT_EQ(boundTo(subset, HdMaterialBindingsSchemaTokens->allPurpose), SdfPath(kLook));
    EXPECT_EQ(boundTo(subset, HdTokens->preview), SdfPath(kLook));
    EXPECT_EQ(originOf(subset), SdfPath("/geo/mesh_0").AppendChild(TfToken(kSubset)));

    const HdSceneIndexPrim grid = index->GetPrim(mesh);
    EXPECT_EQ(grid.primType, HdPrimTypeTokens->mesh);
    EXPECT_FALSE(HdMaterialBindingsSchema::GetFromParent(grid.dataSource));
    EXPECT_EQ(typed<VtIntArray>(HdMeshSchema::GetFromParent(grid.dataSource).GetTopology().GetFaceVertexCounts()), VtIntArray({ 4, 4 }));

    index->setMaterialBindings(nullptr);
    EXPECT_FALSE(hasChild(*index, mesh, subsetPath));
    EXPECT_EQ(index->GetPrim(subsetPath).dataSource, nullptr);
}

TEST(GeoSceneIndex, AWholeMeshAssignmentBindsTheMeshItself)
{
    const GeoSceneIndexRefPtr index = serve(makeGrouped());
    index->setMaterialBindings(meshAssignment({ "/geo/b" }));

    const HdSceneIndexPrim b = index->GetPrim(SdfPath("/geo/b"));
    EXPECT_EQ(boundTo(b, HdMaterialBindingsSchemaTokens->allPurpose), SdfPath(kLook));
    EXPECT_EQ(boundTo(b, HdTokens->preview), SdfPath(kLook));
    EXPECT_EQ(originOf(b), SdfPath("/geo/b"));
    EXPECT_TRUE(primvarValue(b, HdPrimvarsSchemaTokens->points).IsHolding<VtVec3fArray>());
    EXPECT_EQ(index->GetChildPrimPaths(SdfPath("/geo/b")), SdfPathVector());

    EXPECT_FALSE(HdMaterialBindingsSchema::GetFromParent(index->GetPrim(SdfPath("/geo/a")).dataSource));
}

TEST(GeoSceneIndex, ABindingChangeNeverRemovesOrAddsTheMesh)
{
    Observed o(serve(makeQuads(0., true)));
    const std::size_t added = o.index->addedNoticeCount();
    const std::size_t removed = o.index->removedNoticeCount();
    const std::string mesh = "/geo/mesh_0";
    const std::string subset = mesh + "/" + kSubset;
    Recorder& r = o.recorder;

    o.index->setMaterialBindings(subsetAssignment(mesh, { 0, 1 }));
    EXPECT_EQ(r.added, std::vector<std::string>({ subset }));
    EXPECT_TRUE(r.removed.empty());
    EXPECT_EQ(r.dirtied.count(mesh), 0u);
    r.clear();

    o.index->setMaterialBindings(subsetAssignment(mesh, { 1 }));
    EXPECT_TRUE(r.added.empty());
    EXPECT_TRUE(r.removed.empty());
    ASSERT_EQ(r.dirtied.size(), 1u);
    ASSERT_EQ(r.dirtied.count(subset), 1u);
    EXPECT_EQ(r.dirtied.at(subset), locators({ HdGeomSubsetSchema::GetDefaultLocator() })) << describe(r.dirtied.at(subset));
    r.clear();

    o.index->setMaterialBindings(subsetAssignment(mesh, { 1 }, "/Looks/other"));
    EXPECT_TRUE(r.added.empty());
    EXPECT_TRUE(r.removed.empty());
    ASSERT_EQ(r.dirtied.size(), 1u);
    ASSERT_EQ(r.dirtied.count(subset), 1u);
    EXPECT_EQ(r.dirtied.at(subset), locators({ HdMaterialBindingsSchema::GetDefaultLocator() })) << describe(r.dirtied.at(subset));
    EXPECT_EQ(boundTo(o.index->GetPrim(SdfPath(subset)), HdTokens->preview), SdfPath("/Looks/other"));
    r.clear();

    o.index->setMaterialBindings(subsetAssignment(mesh, { 0 }));
    ASSERT_EQ(r.dirtied.count(subset), 1u);
    EXPECT_EQ(r.dirtied.at(subset), locators({ HdGeomSubsetSchema::GetDefaultLocator(), HdMaterialBindingsSchema::GetDefaultLocator() })) << describe(r.dirtied.at(subset));
    r.clear();

    o.index->setMaterialBindings(meshAssignment({ mesh }));
    EXPECT_TRUE(r.added.empty());
    EXPECT_EQ(r.removed, std::vector<std::string>({ subset }));
    ASSERT_EQ(r.dirtied.size(), 1u);
    EXPECT_EQ(r.dirtied.at(mesh), locators({ HdMaterialBindingsSchema::GetDefaultLocator() })) << describe(r.dirtied.at(mesh));
    r.clear();

    o.index->setMaterialBindings(meshAssignment({ mesh }, "/Looks/other"));
    EXPECT_TRUE(r.added.empty());
    EXPECT_TRUE(r.removed.empty());
    ASSERT_EQ(r.dirtied.size(), 1u);
    EXPECT_EQ(r.dirtied.at(mesh), locators({ HdMaterialBindingsSchema::GetDefaultLocator() })) << describe(r.dirtied.at(mesh));
    EXPECT_EQ(boundTo(o.index->GetPrim(SdfPath(mesh)), HdTokens->preview), SdfPath("/Looks/other"));
    r.clear();

    o.index->setMaterialBindings(meshAssignment({ mesh }, "/Looks/other"));
    EXPECT_TRUE(r.silent());

    o.index->setMaterialBindings(nullptr);
    EXPECT_TRUE(r.added.empty());
    EXPECT_TRUE(r.removed.empty());
    EXPECT_EQ(r.dirtied.size(), 1u);
    EXPECT_FALSE(HdMaterialBindingsSchema::GetFromParent(o.index->GetPrim(SdfPath(mesh)).dataSource));

    EXPECT_EQ(o.index->addedNoticeCount(), added);
    EXPECT_EQ(o.index->removedNoticeCount(), removed);
}

TEST(GeoSceneIndex, AMoveKeepsTheSubsetServed)
{
    Observed o(serve(makeQuads(0., true)));
    o.index->setMaterialBindings(subsetAssignment("/geo/mesh_0", { 0 }));
    Recorder& r = o.recorder;
    r.clear();

    o.index->update(convertOf(makeQuads(3., true)));
    EXPECT_TRUE(r.added.empty());
    EXPECT_TRUE(r.removed.empty());
    EXPECT_EQ(r.dirtied.count("/geo/mesh_0/" + std::string(kSubset)), 0u);
    const HdSceneIndexPrim subset = o.index->GetPrim(SdfPath("/geo/mesh_0").AppendChild(TfToken(kSubset)));
    EXPECT_EQ(typed<VtIntArray>(HdGeomSubsetSchema::GetFromParent(subset.dataSource).GetIndices()), VtIntArray({ 0 }));
}

TEST(GeoSceneIndex, OnlyMeshesInTheSnapshotAreBound)
{
    Observed o(serve(makeGrouped("c")));
    auto assignment = std::make_shared<GeoMaterialAssignment>(*subsetAssignment("/geo/b", { 0 }));
    assignment->meshes = { "/geo/b", "/geo/missing" };
    o.index->setMaterialBindings(assignment);
    Recorder& r = o.recorder;
    EXPECT_TRUE(r.silent());
    EXPECT_EQ(o.index->GetPrim(SdfPath("/geo/b").AppendChild(TfToken(kSubset))).dataSource, nullptr);

    o.index->update(convertOf(makeGrouped("b")));
    const std::string subset = "/geo/b/" + std::string(kSubset);
    EXPECT_EQ(std::count(r.added.begin(), r.added.end(), "/geo/b"), 1);
    EXPECT_EQ(std::count(r.added.begin(), r.added.end(), subset), 1);
    EXPECT_EQ(r.dirtied.count("/geo/b"), 0u);
    EXPECT_EQ(boundTo(o.index->GetPrim(SdfPath("/geo/b")), HdTokens->preview), SdfPath(kLook));
    EXPECT_EQ(o.index->GetPrim(SdfPath(subset)).primType, HdPrimTypeTokens->geomSubset);
    r.clear();

    o.index->update(convertOf(makeGrouped("c")));
    EXPECT_EQ(std::count(r.removed.begin(), r.removed.end(), "/geo/b"), 1);
    EXPECT_EQ(std::count(r.removed.begin(), r.removed.end(), subset), 0);
    EXPECT_EQ(r.dirtied.count("/geo/b"), 0u);
    EXPECT_EQ(o.index->GetPrim(SdfPath(subset)).dataSource, nullptr);
}

TEST(GeoSceneIndex, FacesOutsideTheMeshServeNoSubset)
{
    const GeoSceneIndexRefPtr index = serve(makeQuads(0., true));
    index->setMaterialBindings(subsetAssignment("/geo/mesh_0", { 0, 2 }));
    EXPECT_EQ(index->GetPrim(SdfPath("/geo/mesh_0").AppendChild(TfToken(kSubset))).dataSource, nullptr);
    EXPECT_EQ(index->GetChildPrimPaths(SdfPath("/geo/mesh_0")), SdfPathVector());
}

TEST(GeoSceneIndex, ABoundMeshKeepsItsAncestorsWorldTransform)
{
    const GeoSceneIndexRefPtr index = serve(makeTransformedParent(1., 2., 3.));
    GfMatrix4d expected(1.0);
    expected.SetTranslate(GfVec3d(1., 2., 3.));
    const SdfPath mesh("/geo/xf/m");
    const SdfPath subsetPath = mesh.AppendChild(TfToken(kSubset));

    const auto expectWorld = [&](const char* when) {
        for (const SdfPath& path : { SdfPath("/geo/xf"), mesh }) {
            const HdXformSchema xform = HdXformSchema::GetFromParent(index->GetPrim(path).dataSource);
            EXPECT_EQ(typed<GfMatrix4d>(xform.GetMatrix()), expected) << path.GetString() << " " << when;
            EXPECT_TRUE(typed<bool>(xform.GetResetXformStack())) << path.GetString() << " " << when;
        }
    };

    index->setMaterialBindings(subsetAssignment(mesh.GetString(), { 0 }));
    const std::map<SdfPath, TfToken> prims = pullAll(*index);
    ASSERT_EQ(prims.count(subsetPath), 1u);
    EXPECT_EQ(prims.at(subsetPath), HdPrimTypeTokens->geomSubset);
    EXPECT_EQ(boundTo(index->GetPrim(subsetPath), HdMaterialBindingsSchemaTokens->allPurpose), SdfPath(kLook));
    expectWorld("with a subset bound");

    index->setMaterialBindings(meshAssignment({ mesh.GetString() }));
    EXPECT_EQ(boundTo(index->GetPrim(mesh), HdTokens->preview), SdfPath(kLook));
    expectWorld("with the whole mesh bound");
}

namespace {

// As USD composes an Xform's translate (1.5, 0, -0.5), 30 degree turn about Y and scale by 1.5.
GfMatrix4d
turnedParentWorld()
{
    GfMatrix4d scale, turn, move;
    scale.SetScale(1.5);
    turn.SetRotate(GfRotation(GfVec3d(0., 1., 0.), 30.));
    move.SetTranslate(GfVec3d(1.5, 0., -0.5));

    return scale * turn * move;
}

GeoOffset
addParentOverride(GeoDetailBuilder& b,
                  const GfMatrix4d& world)
{
    const GeoOffset pivot = b.appendPoints(1);
    const GfVec3d at = world.ExtractTranslation();
    b.setPointPosition(pivot, at[0], at[1], at[2]);

    return geoAppendPackedUSD(b, pivot, "/geo/xf", geoMatrixIdentity(), geoMatrixFromUsd(world), GeoBounds { { 0., 0., 0. }, { 2., 1., 0. } });
}

// Two quads at /geo/xf/m, read in their own space, group "left" holding the first.
GeoDetailConstPtr
makeChildMesh()
{
    GeoDetailBuilder b;
    addQuad(b, 0., 0., nullptr);
    addQuad(b, 1., 0., nullptr);
    GeoAttribute& path = addPathAttribute(b);
    path.setString(0, "/geo/xf/m");
    path.setString(1, "/geo/xf/m");
    b.addGroup(eGeoAttribClassPrimitive, "left").add(GeoOffset(0));

    return finish(b);
}

// makeChildMesh() followed, in the same detail, by a packed USD primitive overriding /geo/xf
// with @p world.
GeoDetailConstPtr
makeChildThenOverride(const GfMatrix4d& world)
{
    GeoDetailBuilder b;
    addQuad(b, 0., 0., nullptr);
    addQuad(b, 1., 0., nullptr);
    const GeoOffset packed = addParentOverride(b, world);
    GeoAttribute& path = addPathAttribute(b);
    path.setString(0, "/geo/xf/m");
    path.setString(1, "/geo/xf/m");
    path.setString(std::size_t(packed), "/geo/xf");
    b.addGroup(eGeoAttribClassPrimitive, "left").add(GeoOffset(0));

    return finish(b);
}

// makeChildMesh() merged with a detail holding only the override of /geo/xf, the mesh first.
GeoDetailConstPtr
mergedChildThenOverride(const GfMatrix4d& world)
{
    GeoDetailBuilder b;
    const GeoOffset packed = addParentOverride(b, world);
    addPathAttribute(b).setString(std::size_t(packed), "/geo/xf");
    const GeoDetailConstPtr inputs[] = { makeChildMesh(), finish(b) };

    return std::make_shared<const GeoDetail>(GeoMerge::merge(std::span<const GeoDetailConstPtr>(inputs, 2), nullptr));
}

void
expectServedWorld(const HdSceneIndexBase& index,
                  const SdfPath& path,
                  const GfMatrix4d& expected,
                  const std::string& when)
{
    const HdXformSchema xform = HdXformSchema::GetFromParent(index.GetPrim(path).dataSource);
    const GfMatrix4d served = typed<GfMatrix4d>(xform.GetMatrix());
    EXPECT_TRUE(GfIsClose(served, expected, 1e-9)) << path.GetString() << " " << when << ": served " << served << ", expected " << expected;
    EXPECT_TRUE(typed<bool>(xform.GetResetXformStack())) << path.GetString() << " " << when;
}

// Whether Hydra was told to read the xform of @p path again: dirtied there, or added anew.
bool
xformSent(const Recorder& r,
          const std::string& path)
{
    if (std::find(r.added.begin(), r.added.end(), path) != r.added.end()) {
        return true;
    }
    const auto it = r.dirtied.find(path);

    return it != r.dirtied.end() && it->second.Intersects(HdXformSchema::GetDefaultLocator());
}

const char* const kChild = "/geo/xf/m";
const char* const kChildGroup = "/geo/xf/m/left";

} // namespace

TEST(GeoSceneIndex, AnOverrideAfterItsChildPlacesTheChildFromScratch)
{
    const GfMatrix4d world = turnedParentWorld();
    const std::pair<const char*, GeoDetailConstPtr> details[] = { { "one detail", makeChildThenOverride(world) }, { "merged", mergedChildThenOverride(world) } };
    for (const auto& [name, detail] : details) {
        const GeoSceneIndexRefPtr index = serve(detail);
        const std::map<SdfPath, TfToken> prims = pullAll(*index);
        ASSERT_EQ(prims.count(SdfPath("/geo/xf")), 1u) << name;
        EXPECT_EQ(prims.at(SdfPath("/geo/xf")), TfToken()) << name;
        ASSERT_EQ(prims.count(SdfPath(kChild)), 1u) << name;
        EXPECT_EQ(prims.at(SdfPath(kChild)), HdPrimTypeTokens->mesh) << name;
        ASSERT_EQ(prims.count(SdfPath(kChildGroup)), 1u) << name;
        EXPECT_EQ(prims.at(SdfPath(kChildGroup)), HdPrimTypeTokens->geomSubset) << name;
        expectServedWorld(*index, SdfPath("/geo/xf"), world, name);
        expectServedWorld(*index, SdfPath(kChild), world, name);
    }
}

TEST(GeoSceneIndex, AnOverrideAddedAfterItsChildPlacesTheChild)
{
    const GfMatrix4d world = turnedParentWorld();
    const std::pair<const char*, GeoDetailConstPtr> details[] = { { "one detail", makeChildThenOverride(world) }, { "merged", mergedChildThenOverride(world) } };
    for (const auto& [name, detail] : details) {
        const Transition t(makeChildMesh(), detail);
        EXPECT_TRUE(xformSent(t.recorder, "/geo/xf")) << name;
        EXPECT_TRUE(xformSent(t.recorder, kChild)) << name;
        expectServedWorld(*t.index, SdfPath("/geo/xf"), world, name);
        expectServedWorld(*t.index, SdfPath(kChild), world, name);
        EXPECT_EQ(t.index->GetPrim(SdfPath(kChild)).primType, HdPrimTypeTokens->mesh) << name;
        EXPECT_EQ(t.index->GetPrim(SdfPath(kChildGroup)).primType, HdPrimTypeTokens->geomSubset) << name;
    }
}

TEST(GeoSceneIndex, ASubsetBoundAroundAnAddedOverrideKeepsItsBindingAndPlace)
{
    const GfMatrix4d world = turnedParentWorld();
    const SdfPath mesh(kChild);
    const SdfPath subsetPath = mesh.AppendChild(TfToken(kSubset));
    const auto expectBound = [&](const GeoSceneIndex& index, const std::string& when) {
        const HdSceneIndexPrim subset = index.GetPrim(subsetPath);
        EXPECT_EQ(subset.primType, HdPrimTypeTokens->geomSubset) << when;
        EXPECT_EQ(typed<VtIntArray>(HdGeomSubsetSchema::GetFromParent(subset.dataSource).GetIndices()), VtIntArray({ 0 })) << when;
        EXPECT_EQ(boundTo(subset, HdMaterialBindingsSchemaTokens->allPurpose), SdfPath(kLook)) << when;
        EXPECT_TRUE(hasChild(index, mesh, subsetPath)) << when;
        EXPECT_EQ(index.GetPrim(mesh).primType, HdPrimTypeTokens->mesh) << when;
        expectServedWorld(index, SdfPath("/geo/xf"), world, when);
        expectServedWorld(index, mesh, world, when);
    };

    {
        Observed o(serve(makeChildMesh()));
        o.index->setMaterialBindings(subsetAssignment(kChild, { 0 }));
        pullAll(*o.index);
        o.recorder.clear();
        o.index->update(convertOf(mergedChildThenOverride(world)));
        EXPECT_TRUE(xformSent(o.recorder, kChild));
        expectBound(*o.index, "bound before the override");
    }
    {
        Observed o(serve(makeChildMesh()));
        o.index->update(convertOf(mergedChildThenOverride(world)));
        pullAll(*o.index);
        o.index->setMaterialBindings(subsetAssignment(kChild, { 0 }));
        expectBound(*o.index, "bound after the override");
    }
}

namespace {

using DetailMaker = GeoDetailConstPtr (*)();

struct ParityCase {
    const char* name;
    DetailMaker first;
    DetailMaker second;
    bool native;
    bool volume;
};

void
PrintTo(const ParityCase& c,
        std::ostream* os)
{
    *os << c.name;
}

GeoDetailConstPtr
emptyDetail()
{
    GeoDetailBuilder b;

    return finish(b);
}

const ParityCase kParityCases[] = {
    { "move", [] { return makeQuads(0.); }, [] { return makeQuads(3.); }, false, false },
    { "move inside the bounds", [] { return makeQuads(0.); }, [] { return makeQuads(0., false, 0.5); }, false, false },
    { "pscale", [] { return makePoints(0.5f); }, [] { return makePoints(0.25f); }, false, false },
    { "topology", [] { return makeQuads(0.); }, [] { return makeQuads(0., true); }, false, false },
    { "path change", [] { return makeGrouped("b"); }, [] { return makeGrouped("c"); }, false, false },
    { "retype", [] { return makeRetyped(false, true); }, [] { return makeRetyped(true, true); }, false, false },
    { "identical", [] { return makeCube(); }, [] { return makeCube(); }, false, false },
    { "emptied", [] { return makeGrouped(); }, [] { return emptyDetail(); }, false, false },
    { "instance move", [] { return makeCopies(0.); }, [] { return makeCopies(1.); }, false, false },
    { "proto indices", [] { return makeCopies(0., 0); }, [] { return makeCopies(0., 1); }, false, false },
    { "native instance move", [] { return makeQuadCopies(0.); }, [] { return makeQuadCopies(1.); }, true, false },
    { "volume density", [] { return makeVolume({ { fogCube(1.f), "density" } }); }, [] { return makeVolume({ { fogCube(0.5f), "density" } }); }, false, true },
    { "volume move", [] { return makeVolume({ { fogCube(1.f, 0.), "density" } }); }, [] { return makeVolume({ { fogCube(1.f, 2.), "density" } }); }, false, true },
    { "volume rename", [] { return makeVolume({ { fogCube(), "density" } }); }, [] { return makeVolume({ { fogCube(), "smoke" } }); }, false, true },
};

// When the recorder observes the index: from the start, never, or from just before the second
// convert is served, which for a split index is between prepare() and commit().
enum class Watch {
    always,
    never,
    fromServing,
};

// Serves @p first, pulls every prim, then serves @p second through update(), or through
// prepare() and commit() when @p split, recording what it sends.
struct DrivenIndex {
    DrivenIndex(const GeoDetailConstPtr& first,
                const GeoDetailConstPtr& second,
                const GeoUsdConvertOptions& options,
                bool split,
                Watch watch)
        : index(GeoSceneIndex::New())
    {
        if (watch == Watch::always) {
            observe();
        }
        index->update(convertOf(first, options));
        pullAll(*index);
        recorder.clear();
        if (split) {
            const std::shared_ptr<const GeoSceneIndex::Prepared> prepared = index->prepare(convertOf(second, options));
            if (watch == Watch::fromServing) {
                observe();
            }
            index->commit(*prepared);
        } else {
            if (watch == Watch::fromServing) {
                observe();
            }
            index->update(convertOf(second, options));
        }
    }

    ~DrivenIndex()
    {
        if (observed) {
            index->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
        }
    }

    void observe()
    {
        index->AddObserver(HdSceneIndexObserverPtr(&recorder));
        observed = true;
    }

    Recorder recorder;
    GeoSceneIndexRefPtr index;
    bool observed = false;
};

void
expectSameCounts(const GeoSceneIndex& a,
                 const GeoSceneIndex& b)
{
    EXPECT_EQ(a.removedNoticeCount(), b.removedNoticeCount());
    EXPECT_EQ(a.addedNoticeCount(), b.addedNoticeCount());
    EXPECT_EQ(a.generation(), b.generation());
    const GeoSceneIndex::DirtyCounts da = a.dirtyCounts(), db = b.dirtyCounts();
    EXPECT_EQ(da.pointsOnly, db.pointsOnly);
    EXPECT_EQ(da.pointsAndExtent, db.pointsAndExtent);
    EXPECT_EQ(da.xform, db.xform);
    EXPECT_EQ(da.topology, db.topology);
    EXPECT_EQ(da.other, db.other);
}

void
expectSameNotices(const Recorder& a,
                  const Recorder& b)
{
    EXPECT_EQ(a.removed, b.removed);
    EXPECT_EQ(a.added, b.added);
    ASSERT_EQ(a.dirtied.size(), b.dirtied.size());
    for (const auto& entry : a.dirtied) {
        ASSERT_EQ(b.dirtied.count(entry.first), 1u) << entry.first;
        EXPECT_EQ(entry.second, b.dirtied.at(entry.first)) << entry.first << ": " << describe(entry.second) << "vs " << describe(b.dirtied.at(entry.first));
    }
}

class GeoSceneIndexSplit
    : public ::testing::TestWithParam<ParityCase> {
};

} // anonymous namespace

TEST_P(GeoSceneIndexSplit, PrepareThenCommitSendsWhatUpdateSends)
{
    const ParityCase& c = GetParam();
    const std::pair<Watch, const char*> watches[] = {
        { Watch::always, "observed" },
        { Watch::never, "unobserved" },
        { Watch::fromServing, "observed from the commit" },
    };
    for (const std::pair<Watch, const char*>& watch : watches) {
        SCOPED_TRACE(watch.second);
        QTemporaryDir updateDir, splitDir;
        ASSERT_TRUE(updateDir.isValid());
        ASSERT_TRUE(splitDir.isValid());
        GeoUsdConvertOptions updateOptions = c.native ? nativeOptions() : GeoUsdConvertOptions();
        GeoUsdConvertOptions splitOptions = updateOptions;
        if (c.volume) {
            updateOptions.volumeDirectory = updateDir.path().toStdString();
            splitOptions.volumeDirectory = splitDir.path().toStdString();
        }
        const GeoDetailConstPtr first = c.first();
        const GeoDetailConstPtr second = c.second();
        const DrivenIndex updated(first, second, updateOptions, false, watch.first);
        const DrivenIndex split(first, second, splitOptions, true, watch.first);

        if (watch.first == Watch::never) {
            EXPECT_TRUE(updated.recorder.silent());
            EXPECT_TRUE(split.recorder.silent());
        }
        expectSameNotices(updated.recorder, split.recorder);
        expectSameCounts(*updated.index, *split.index);
        EXPECT_EQ(pullAll(*updated.index), pullAll(*split.index));
        EXPECT_EQ(split.index->staleCommitCount(), 0u);
        EXPECT_EQ(updated.index->staleCommitCount(), 0u);
    }
}

INSTANTIATE_TEST_CASE_P(Transitions, GeoSceneIndexSplit, ::testing::ValuesIn(kParityCases));

TEST(GeoSceneIndex, PreparingTheServedConvertCommitsNothing)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    const std::shared_ptr<GeoUsdConvert> convert = convertOf(makeQuads(0.));
    index->update(convert);
    const std::size_t generation = index->generation();
    const std::shared_ptr<const GeoSceneIndex::Prepared> prepared = index->prepare(convert);
    index->commit(*prepared);
    EXPECT_EQ(index->generation(), generation);
    EXPECT_EQ(index->staleCommitCount(), 0u);
    EXPECT_EQ(index->convert(), convert);
}

TEST(GeoSceneIndex, AStalePreparationIsWorkedOutAgainAtCommit)
{
    const GeoDetailConstPtr a = makeQuads(0.), b = makeQuads(3.), c = makeQuads(1.);

    Recorder recorder;
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    index->AddObserver(HdSceneIndexObserverPtr(&recorder));
    index->update(convertOf(a));
    pullAll(*index);
    const std::shared_ptr<GeoUsdConvert> next = convertOf(b);
    const std::shared_ptr<const GeoSceneIndex::Prepared> prepared = index->prepare(next);
    index->update(convertOf(c));
    pullAll(*index);
    recorder.clear();
    index->commit(*prepared);
    index->RemoveObserver(HdSceneIndexObserverPtr(&recorder));

    // What serving b straight after c sends.
    Recorder expected;
    const GeoSceneIndexRefPtr reference = GeoSceneIndex::New();
    reference->AddObserver(HdSceneIndexObserverPtr(&expected));
    reference->update(convertOf(c));
    pullAll(*reference);
    expected.clear();
    reference->update(convertOf(b));
    reference->RemoveObserver(HdSceneIndexObserverPtr(&expected));

    EXPECT_EQ(index->staleCommitCount(), 1u);
    EXPECT_EQ(index->convert(), next);
    EXPECT_FALSE(recorder.silent());
    expectSameNotices(expected, recorder);
    const std::map<SdfPath, TfToken> served = pullAll(*index);
    EXPECT_EQ(served, pullAll(*reference));
    for (const auto& entry : served) {
        EXPECT_EQ(pointsOf(index->GetPrim(entry.first)), pointsOf(reference->GetPrim(entry.first))) << entry.first;
    }
}

namespace {

#ifdef DEBUG
constexpr int kConcurrentGridSide = 448;
#else
constexpr int kConcurrentGridSide = 1000;
#endif

// One pass over every path: the grid's points and the copies' translations must all sit at @p y.
void
readServed(const GeoSceneIndex& index,
           const SdfPathVector& paths,
           double y,
           std::atomic<int>* mismatches)
{
    const std::size_t gridPoints = std::size_t(kConcurrentGridSide) * std::size_t(kConcurrentGridSide);
    for (const SdfPath& path : paths) {
        index.GetChildPrimPaths(path);
        const HdSceneIndexPrim prim = index.GetPrim(path);
        if (!prim.dataSource) {
            continue;
        }
        if (prim.primType == HdPrimTypeTokens->mesh) {
            const VtVec3fArray points = pointsOf(prim);
            if (points.size() == gridPoints) {
                for (const std::size_t i : { std::size_t(0), gridPoints / 2, gridPoints - 1 }) {
                    if (double(points[i][1]) != y) {
                        ++*mismatches;
                    }
                }
            }
        } else if (prim.primType == HdPrimTypeTokens->instancer) {
            const VtValue translations = primvarValue(prim, HdInstancerTokens->instanceTranslations);
            if (!translations.IsHolding<VtVec3fArray>() || translations.UncheckedGet<VtVec3fArray>().size() != 3u) {
                ++*mismatches;
                continue;
            }
            for (const GfVec3f& t : translations.UncheckedGet<VtVec3fArray>()) {
                if (double(t[1]) != y) {
                    ++*mismatches;
                }
            }
        }
    }
}

} // anonymous namespace

TEST(GeoSceneIndex, ReadersSeeOnlyTheServedPrimsWhilePreparing)
{
    const GeoDetailConstPtr base = makeGridWithCopies(kConcurrentGridSide, 0.);
    const GeoDetailConstPtr moved = makeGridWithCopies(kConcurrentGridSide, 1.);

    Recorder recorder;
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    index->AddObserver(HdSceneIndexObserverPtr(&recorder));
    index->update(convertOf(base));
    SdfPathVector paths;
    for (const auto& entry : pullAll(*index)) {
        paths.push_back(entry.first);
    }
    ASSERT_FALSE(paths.empty());
    recorder.clear();

    std::atomic<bool> go { false };
    std::atomic<bool> done { false };
    std::atomic<int> mismatches { 0 };
    std::atomic<int> failures { 0 };
    std::atomic<int> passes { 0 };
    std::shared_ptr<const GeoSceneIndex::Prepared> prepared;
    std::thread preparer([&] {
        while (!go) {
            std::this_thread::yield();
        }
        try {
            for (int i = 0; i < 20; ++i) {
                prepared = index->prepare(convertOf(moved));
            }
        } catch (...) {
            ++failures;
        }
        done = true;
    });
    std::vector<std::thread> readers;
    for (int r = 0; r < 4; ++r) {
        readers.emplace_back([&] {
            while (!go) {
                std::this_thread::yield();
            }
            try {
                do {
                    readServed(*index, paths, 0., &mismatches);
                    ++passes;
                } while (!done);
            } catch (...) {
                ++failures;
            }
        });
    }
    go = true;
    preparer.join();
    for (std::thread& reader : readers) {
        reader.join();
    }
    EXPECT_EQ(failures.load(), 0);
    EXPECT_EQ(mismatches.load(), 0);
    EXPECT_GE(passes.load(), 4);
    EXPECT_TRUE(recorder.silent());
    ASSERT_TRUE(prepared != nullptr);

    index->commit(*prepared);
    index->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
    EXPECT_EQ(index->staleCommitCount(), 0u);
    EXPECT_TRUE(recorder.added.empty());
    EXPECT_TRUE(recorder.removed.empty());
    EXPECT_FALSE(recorder.dirtied.empty());

    std::vector<std::thread> after;
    for (int r = 0; r < 4; ++r) {
        after.emplace_back([&] {
            try {
                readServed(*index, paths, 1., &mismatches);
            } catch (...) {
                ++failures;
            }
        });
    }
    for (std::thread& reader : after) {
        reader.join();
    }
    EXPECT_EQ(failures.load(), 0);
    EXPECT_EQ(mismatches.load(), 0);
}

namespace {

GfMatrix4d
xformOf(const GeoSceneIndex& index,
        const SdfPath& path)
{
    return typed<GfMatrix4d>(HdXformSchema::GetFromParent(index.GetPrim(path).dataSource).GetMatrix());
}

GfMatrix4d
previewDelta()
{
    GfMatrix4d rotate(1.0);
    rotate.SetRotate(GfRotation(GfVec3d(0., 0., 1.), 30.));
    GfMatrix4d scale(1.0);
    scale.SetScale(GfVec3d(2., 1., 0.5));
    GfMatrix4d move(1.0);
    move.SetTranslate(GfVec3d(5., -1., 2.));

    return scale * rotate * move;
}

// The prims a preview transform moves: typed, outside any prototype, and neither a subset nor a field.
std::set<std::string>
movedPrims(const GeoSceneIndex& index)
{
    std::set<std::string> moved;
    for (const auto& entry : pullAll(index)) {
        const TfToken& type = entry.second;
        if (type.IsEmpty() || (type == HdPrimTypeTokens->geomSubset) || (type == TfToken("openvdbAsset"))) {
            continue;
        }
        if (HdInstancedBySchema::GetFromParent(index.GetPrim(entry.first).dataSource).IsDefined()) {
            continue;
        }
        moved.insert(entry.first.GetString());
    }

    return moved;
}

void
expectXformOnlyDirties(const Recorder& recorder,
                       const std::set<std::string>& paths)
{
    EXPECT_TRUE(recorder.added.empty());
    EXPECT_TRUE(recorder.removed.empty());
    std::set<std::string> dirtied;
    for (const auto& entry : recorder.dirtied) {
        dirtied.insert(entry.first);
        EXPECT_EQ(entry.second, locators({ HdXformSchema::GetDefaultLocator() })) << entry.first << ": " << describe(entry.second);
    }
    EXPECT_EQ(dirtied, paths);
}

} // namespace

TEST(GeoSceneIndex, APreviewTransformMovesThePrimsOutsidePrototypes)
{
    const GfMatrix4d delta = previewDelta();
    GfMatrix4d placed(1.0);
    placed.SetTranslate(GfVec3d(1., 2., 3.));

    const GeoSceneIndexRefPtr parent = serve(makeTransformedParent(1., 2., 3.));
    pullAll(*parent);
    EXPECT_FALSE(parent->hasPreviewTransform());
    parent->setPreviewTransform(delta);
    EXPECT_TRUE(parent->hasPreviewTransform());
    EXPECT_EQ(parent->previewTransform(), delta);
    const SdfPath mesh("/geo/xf/m");
    const HdXformSchema xform = HdXformSchema::GetFromParent(parent->GetPrim(mesh).dataSource);
    EXPECT_EQ(typed<GfMatrix4d>(xform.GetMatrix()), placed * delta);
    EXPECT_TRUE(typed<bool>(xform.GetResetXformStack()));
    EXPECT_TRUE(primvarValue(parent->GetPrim(mesh), HdPrimvarsSchemaTokens->points).IsHolding<VtVec3fArray>());
    EXPECT_EQ(xformOf(*parent, SdfPath("/geo/xf")), placed);
    parent->clearPreviewTransform();
    EXPECT_FALSE(parent->hasPreviewTransform());
    EXPECT_EQ(xformOf(*parent, mesh), placed);

    const GeoSceneIndexRefPtr copies = serve(makeCopies(0.));
    pullAll(*copies);
    copies->setPreviewTransform(delta);
    EXPECT_EQ(xformOf(*copies, instancerPath()), delta);
    const SdfPath quad = quadRoot().AppendChild(TfToken("mesh_0"));
    EXPECT_EQ(xformOf(*copies, quadRoot()), GfMatrix4d(1.0));
    EXPECT_EQ(xformOf(*copies, quad), GfMatrix4d(1.0));
}

TEST(GeoSceneIndex, SettingChangingAndClearingAPreviewDirtiesOnlyMovedXforms)
{
    for (const GeoDetailConstPtr& detail : { makeTransformedParent(1., 2., 3.), makeCopies(0.) }) {
        Observed o(serve(detail));
        const std::set<std::string> moved = movedPrims(*o.index);
        ASSERT_FALSE(moved.empty());
        for (const std::string& path : moved) {
            EXPECT_EQ(path.find("/Prototypes/"), std::string::npos) << path;
        }
        EXPECT_EQ(moved.count("/geo/xf"), 0u);

        const std::size_t xformsBefore = o.index->dirtyCounts().xform;
        o.index->setPreviewTransform(previewDelta());
        expectXformOnlyDirties(o.recorder, moved);
        EXPECT_EQ(o.index->dirtyCounts().xform, xformsBefore + moved.size());

        o.recorder.clear();
        o.index->setPreviewTransform(previewDelta());
        EXPECT_TRUE(o.recorder.silent());

        GfMatrix4d changed(1.0);
        changed.SetTranslate(GfVec3d(0., 3., 0.));
        o.index->setPreviewTransform(changed);
        expectXformOnlyDirties(o.recorder, moved);

        o.recorder.clear();
        o.index->clearPreviewTransform();
        expectXformOnlyDirties(o.recorder, moved);
        EXPECT_EQ(o.index->dirtyCounts().xform, xformsBefore + 3 * moved.size());
        EXPECT_EQ(o.index->dirtyCounts().pointsOnly, 0u);

        o.recorder.clear();
        o.index->clearPreviewTransform();
        EXPECT_TRUE(o.recorder.silent());
    }
    EXPECT_EQ(movedPrims(*serve(makeTransformedParent(1., 2., 3.))), std::set<std::string>({ "/geo/xf/m" }));
    EXPECT_EQ(movedPrims(*serve(makeCopies(0.))).count(instancerPath().GetString()), 1u);
}

TEST(GeoSceneIndex, AnUpdateKeepsThePreviewAndSendsItsUsualNotices)
{
    const GfMatrix4d delta = previewDelta();
    const std::pair<GeoDetailConstPtr, GeoDetailConstPtr> cases[] = {
        { makeTransformedParent(1., 2., 3.), makeTransformedParent(4., 2., 3.) },
        { makeGrouped("b"), makeGrouped("c") },
        { makeQuads(0.), makeQuads(3.) },
    };
    for (const auto& c : cases) {
        const Transition plain(c.first, c.second);

        Observed o(serve(c.first));
        o.index->setPreviewTransform(delta);
        pullAll(*o.index);
        o.recorder.clear();
        o.index->update(convertOf(c.second));
        EXPECT_TRUE(o.index->hasPreviewTransform());
        EXPECT_EQ(o.recorder.added, plain.recorder.added);
        EXPECT_EQ(o.recorder.removed, plain.recorder.removed);
        EXPECT_EQ(o.recorder.dirtied, plain.recorder.dirtied);

        const std::set<std::string> moved = movedPrims(*o.index);
        ASSERT_FALSE(moved.empty());
        for (const std::string& path : moved) {
            EXPECT_EQ(xformOf(*o.index, SdfPath(path)), xformOf(*plain.index, SdfPath(path)) * delta) << path;
        }
    }
}
