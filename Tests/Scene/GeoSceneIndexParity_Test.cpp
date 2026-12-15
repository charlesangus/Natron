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
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoSceneIndex.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Tests/Scene/GeoSceneIndexFixtures.h"
#include "Tests/Scene/GeoSceneIndexParity.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/basisCurvesSchema.h>
#include <pxr/imaging/hd/basisCurvesTopologySchema.h>
#include <pxr/imaging/hd/containerDataSourceEditor.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/meshTopologySchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/xformSchema.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/tokens.h>
#include <pxr/usdImaging/usdImaging/sceneIndex.h>

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING
using namespace GeoSceneIndexFixtures;

namespace {

// UsdImaging's scene index over @p detail served through a natrongeo layer on a stage. A
// non-empty @p inputScene (usda text) is composed underneath the natrongeo layer, which stays
// the stronger sublayer.
class Reference {
public:
    Reference(const std::string& key,
              const GeoDetailConstPtr& detail,
              const std::string& packedMode = std::string(),
              const std::string& inputScene = std::string())
        : _key(key)
    {
        std::string error;
        EXPECT_TRUE(GeoLayers::registerPlugin(&error)) << error;
        GeoLayers::setProvider(_key, [detail]() { return detail; });
        const SdfLayerRefPtr layer = SdfLayer::FindOrOpen(GeoLayers::identifier(_key, std::string(), packedMode));
        EXPECT_NE(layer, nullptr) << key;
        if (layer && inputScene.empty()) {
            _stage = UsdStage::Open(layer);
        } else if (layer) {
            _input = SdfLayer::CreateAnonymous("input.usda");
            EXPECT_TRUE(_input->ImportFromString(inputScene)) << key;
            const SdfLayerRefPtr root = SdfLayer::CreateAnonymous("root.usda");
            root->SetSubLayerPaths({ layer->GetIdentifier(), _input->GetIdentifier() });
            _stage = UsdStage::Open(root);
        }
        EXPECT_NE(_stage, nullptr) << key;
        _index = UsdImagingSceneIndex::New(HdRetainedContainerDataSource::New(),
                                           [](const HdSceneIndexBaseRefPtr& input) { return input; });
        _index->SetStage(_stage);
    }

    ~Reference()
    {
        _index->SetStage(UsdStageRefPtr());
        GeoLayers::removeProvider(_key);
    }

    const HdSceneIndexBase& index() const
    {
        return *_index;
    }

    const UsdStageRefPtr& stage() const
    {
        return _stage;
    }

private:
    std::string _key;
    SdfLayerRefPtr _input;
    UsdStageRefPtr _stage;
    UsdImagingSceneIndexRefPtr _index;
};

std::string
joined(const std::vector<std::string>& lines)
{
    std::string s;
    for (const std::string& line : lines) {
        s += line + "\n";
    }

    return s;
}

void
expectParity(const char* key,
             const GeoDetailConstPtr& detail,
             const SdfPath& prefix = SdfPath::AbsoluteRootPath(),
             const std::set<TfToken>& moreTypes = std::set<TfToken>(),
             const std::string& inputScene = std::string())
{
    const Reference reference(key, detail, std::string(), inputScene);
    const GeoSceneIndexRefPtr ours = GeoSceneIndex::New(prefix);
    ours->update(std::make_shared<GeoUsdConvert>(detail, GeoUsdConvertOptions()));
    GeoSceneIndexParity::Options options;
    options.prefix = prefix;
    options.types.insert(moreTypes.begin(), moreTypes.end());
    const std::vector<std::string> mismatches = GeoSceneIndexParity::compare(*ours, reference.index(), options);
    EXPECT_TRUE(mismatches.empty()) << key << ":\n"
                                    << joined(mismatches);
    EXPECT_FALSE(ours->GetChildPrimPaths(prefix).empty()) << key;
}

// Every prim of @p source, with @p locator set to @p value on the prim at @p edited.
HdRetainedSceneIndexRefPtr
copyWithEdit(const HdSceneIndexBase& source,
             const SdfPath& edited,
             const HdDataSourceLocator& locator,
             const HdDataSourceBaseHandle& value)
{
    HdRetainedSceneIndex::AddedPrimEntries entries;
    std::vector<SdfPath> stack { SdfPath::AbsoluteRootPath() };
    while (!stack.empty()) {
        const SdfPath path = stack.back();
        stack.pop_back();
        for (const SdfPath& child : source.GetChildPrimPaths(path)) {
            HdSceneIndexPrim prim = source.GetPrim(child);
            if (child == edited) {
                prim.dataSource = HdContainerDataSourceEditor(prim.dataSource).Set(locator, value).Finish();
            }
            entries.push_back({ child, prim.primType, prim.dataSource });
            stack.push_back(child);
        }
    }
    const HdRetainedSceneIndexRefPtr copy = HdRetainedSceneIndex::New();
    copy->AddPrims(entries);

    return copy;
}

GeoDetailConstPtr
makeCopies()
{
    const GeoDetailConstPtr prototypes[] = { makeQuads(0.), makeCurve() };
    const int uses[] = { 0, 1, 0 };
    GeoDetailBuilder b;
    for (int i = 0; i < 3; ++i) {
        const double x = 2. * double(i);
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, x, 0., 0.);
        geoAppendPackedGeometry(b, pivot, prototypes[uses[i]], translation(x, 0., 0.));
    }

    return finish(b);
}

GeoDetailConstPtr
makeQuadCopies()
{
    const GeoDetailConstPtr quad = makeQuads(0.);
    GeoDetailBuilder b;
    for (int i = 0; i < 3; ++i) {
        const double x = 2. * double(i);
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, x, 0., 0.);
        geoAppendPackedGeometry(b, pivot, quad, translation(x, 0., 0.));
    }

    return finish(b);
}

template <typename T, typename Handle>
T
valueOr(const Handle& source,
        const T& fallback)
{
    return source ? source->GetTypedValue(0.f) : fallback;
}

VtValue
flattenedPrimvar(const HdSceneIndexPrim& prim,
                 const TfToken& name)
{
    const HdSampledDataSourceHandle value = HdPrimvarsSchema::GetFromParent(prim.dataSource).GetPrimvar(name).GetFlattenedPrimvarValue();

    return value ? value->GetValue(0.f) : VtValue();
}

GfMatrix4d
localMatrix(const HdSceneIndexBase& index,
            const SdfPath& path)
{
    return valueOr(HdXformSchema::GetFromParent(index.GetPrim(path).dataSource).GetMatrix(), GfMatrix4d(1.0));
}

GfMatrix4d
worldMatrix(const HdSceneIndexBase& index,
            const SdfPath& path)
{
    GfMatrix4d world(1.0);
    for (SdfPath p = path; !p.IsAbsoluteRootPath() && !p.IsEmpty(); p = p.GetParentPath()) {
        world = world * localMatrix(index, p);
    }

    return world;
}

// Instance i of an instancer as Hydra composes it: scale, rotate, translate, then the full transform.
GfMatrix4d
instanceMatrix(const HdSceneIndexPrim& instancer,
               int i)
{
    GfMatrix4d m(1.0);
    const VtValue scales = flattenedPrimvar(instancer, HdInstancerTokens->instanceScales);
    if (scales.IsHolding<VtVec3fArray>()) {
        GfMatrix4d s(1.0);
        s.SetScale(GfVec3d(scales.UncheckedGet<VtVec3fArray>()[i]));
        m = m * s;
    }
    const VtValue rotations = flattenedPrimvar(instancer, HdInstancerTokens->instanceRotations);
    if (rotations.IsHolding<VtQuathArray>()) {
        const GfQuath q = rotations.UncheckedGet<VtQuathArray>()[i];
        GfMatrix4d r(1.0);
        r.SetRotate(GfQuatd(q.GetReal(), GfVec3d(q.GetImaginary())));
        m = m * r;
    }
    const VtValue translations = flattenedPrimvar(instancer, HdInstancerTokens->instanceTranslations);
    if (translations.IsHolding<VtVec3fArray>()) {
        GfMatrix4d t(1.0);
        t.SetTranslate(GfVec3d(translations.UncheckedGet<VtVec3fArray>()[i]));
        m = m * t;
    }
    const VtValue transforms = flattenedPrimvar(instancer, HdInstancerTokens->instanceTransforms);
    if (transforms.IsHolding<VtMatrix4dArray>()) {
        m = m * transforms.UncheckedGet<VtMatrix4dArray>()[i];
    }

    return m;
}

std::string
numbers(const VtIntArray& values)
{
    std::string s;
    for (const int v : values) {
        s += std::to_string(v) + ",";
    }

    return s;
}

std::string
pointsIn(const GfMatrix4d& matrix,
         const VtVec3fArray& points)
{
    std::string s;
    for (const GfVec3f& p : points) {
        const GfVec3d w = matrix.Transform(GfVec3d(p));
        char buffer[96];
        std::snprintf(buffer, sizeof buffer, "(%.4f %.4f %.4f)", w[0] + 0., w[1] + 0., w[2] + 0.);
        s += buffer;
    }

    return s;
}

// One line per geometry prim at or under @p root: type, topology and points in instancer space.
std::vector<std::string>
prototypeGeometry(const HdSceneIndexBase& index,
                  const SdfPath& root,
                  const GfMatrix4d& instance)
{
    std::vector<std::string> lines;
    std::vector<std::pair<SdfPath, GfMatrix4d>> stack { { root, localMatrix(index, root) } };
    while (!stack.empty()) {
        const std::pair<SdfPath, GfMatrix4d> entry = stack.back();
        stack.pop_back();
        const HdSceneIndexPrim prim = index.GetPrim(entry.first);
        std::string topology;
        if (prim.primType == HdPrimTypeTokens->mesh) {
            const HdMeshTopologySchema t = HdMeshSchema::GetFromParent(prim.dataSource).GetTopology();
            topology = numbers(valueOr(t.GetFaceVertexCounts(), VtIntArray())) + "/" + numbers(valueOr(t.GetFaceVertexIndices(), VtIntArray()));
        } else if (prim.primType == HdPrimTypeTokens->basisCurves) {
            const HdBasisCurvesTopologySchema t = HdBasisCurvesSchema::GetFromParent(prim.dataSource).GetTopology();
            topology = numbers(valueOr(t.GetCurveVertexCounts(), VtIntArray())) + "/" + numbers(valueOr(t.GetCurveIndices(), VtIntArray()));
        }
        if (prim.primType == HdPrimTypeTokens->mesh || prim.primType == HdPrimTypeTokens->basisCurves || prim.primType == HdPrimTypeTokens->points) {
            const VtValue points = flattenedPrimvar(prim, HdPrimvarsSchemaTokens->points);
            lines.push_back(prim.primType.GetString() + " " + topology + " " + (points.IsHolding<VtVec3fArray>() ? pointsIn(entry.second * instance, points.UncheckedGet<VtVec3fArray>()) : std::string("no points")));
        }
        for (const SdfPath& child : index.GetChildPrimPaths(entry.first)) {
            stack.push_back({ child, localMatrix(index, child) * entry.second });
        }
    }

    return lines;
}

// Every instance of every instancer as geometry in world space, sorted: paths and the split between
// prototype transforms and instance transforms differ between the two scene indices, the result does not.
std::vector<std::string>
flattenedInstances(const HdSceneIndexBase& index)
{
    std::vector<std::string> lines;
    std::vector<SdfPath> stack { SdfPath::AbsoluteRootPath() };
    while (!stack.empty()) {
        const SdfPath path = stack.back();
        stack.pop_back();
        for (const SdfPath& child : index.GetChildPrimPaths(path)) {
            stack.push_back(child);
            const HdSceneIndexPrim instancer = index.GetPrim(child);
            if (instancer.primType != HdPrimTypeTokens->instancer) {
                continue;
            }
            const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(instancer.dataSource);
            const VtArray<SdfPath> prototypes = valueOr(topology.GetPrototypes(), VtArray<SdfPath>());
            const GfMatrix4d instancerWorld = worldMatrix(index, child);
            for (const SdfPath& prototype : prototypes) {
                for (const int i : topology.ComputeInstanceIndicesForProto(prototype)) {
                    const std::vector<std::string> geometry = prototypeGeometry(index, prototype, instanceMatrix(instancer, i) * instancerWorld);
                    lines.insert(lines.end(), geometry.begin(), geometry.end());
                }
            }
        }
    }
    std::sort(lines.begin(), lines.end());

    return lines;
}

void
expectSameInstances(const char* key,
                    const GeoDetailConstPtr& detail,
                    const GeoUsdConvertOptions& options,
                    const std::string& packedMode)
{
    const Reference reference(key, detail, packedMode);
    const GeoSceneIndexRefPtr ours = GeoSceneIndex::New();
    ours->update(std::make_shared<GeoUsdConvert>(detail, options));
    const std::vector<std::string> mine = flattenedInstances(*ours);
    const std::vector<std::string> theirs = flattenedInstances(reference.index());
    EXPECT_EQ(mine.size(), 3u) << key << ":\n"
                               << joined(mine);
    EXPECT_EQ(mine, theirs) << key << " ours:\n"
                            << joined(mine) << "UsdImaging:\n"
                            << joined(theirs);
}

} // anonymous namespace

TEST(GeoSceneIndexParity, ABoxMatchesUsdImaging)
{
    expectParity("parity-box", makeCube());
}

TEST(GeoSceneIndexParity, PointsMatchUsdImaging)
{
    expectParity("parity-points", makePoints());
}

TEST(GeoSceneIndexParity, CurvesMatchUsdImaging)
{
    expectParity("parity-curves", makeCurves());
}

TEST(GeoSceneIndexParity, ASingleCurveMatchesUsdImaging)
{
    expectParity("parity-curve", makeCurve());
}

TEST(GeoSceneIndexParity, PathsAndSubsetsMatchUsdImagingUnderAPrefix)
{
    expectParity("parity-grouped", makeGrouped(), SdfPath("/viewer/geo"));
    expectParity("parity-nested", makeNested(), SdfPath("/viewer/geo"));
}

// The overs SceneDisplayBinding authors for a face group, against the subset and bindings the
// native index serves for the same assignment.
TEST(GeoSceneIndexParity, ABoundSubsetMatchesUsdImagingOfTheOvers)
{
    const char* const overs = R"usda(#usda 1.0
over "geo"
{
    over "mesh_0"
    {
        def GeomSubset "NatronViewerPreview" (
            prepend apiSchemas = ["MaterialBindingAPI"]
        )
        {
            uniform token elementType = "face"
            uniform token familyName = "materialBind"
            int[] indices = [0, 1]
            rel material:binding = </Looks/viewerPreview>
        }
    }
}

def Scope "Looks"
{
    def Material "viewerPreview"
    {
    }
}
)usda";
    const GeoDetailConstPtr detail = makeQuads(0., true);
    const Reference reference("parity-bound-subset", detail, std::string(), overs);
    const SdfPath prefix("/viewer/geo");
    const GeoSceneIndexRefPtr ours = GeoSceneIndex::New(prefix);
    ours->update(std::make_shared<GeoUsdConvert>(detail, GeoUsdConvertOptions()));
    auto assignment = std::make_shared<GeoMaterialAssignment>();
    assignment->material = "/Looks/viewerPreview";
    assignment->subsetName = "NatronViewerPreview";
    assignment->subsets.push_back({ "/geo/mesh_0", { 0, 1 } });
    ours->setMaterialBindings(assignment);

    GeoSceneIndexParity::Options options;
    options.prefix = prefix;
    const std::vector<std::string> mismatches = GeoSceneIndexParity::compare(*ours, reference.index(), options);
    EXPECT_TRUE(mismatches.empty()) << joined(mismatches);

    const SdfPath subset("/geo/mesh_0/NatronViewerPreview");
    ASSERT_EQ(reference.index().GetPrim(subset).primType, HdPrimTypeTokens->geomSubset);
    const HdMaterialBindingsSchema myBindings = HdMaterialBindingsSchema::GetFromParent(ours->GetPrim(subset.ReplacePrefix(SdfPath::AbsoluteRootPath(), prefix)).dataSource);
    ASSERT_TRUE(bool(myBindings));
    // A bare UsdImagingSceneIndex resolves no bindings, so the composed stage resolves them.
    ASSERT_NE(reference.stage(), nullptr);
    const UsdPrim theirs = reference.stage()->GetPrimAtPath(subset);
    ASSERT_TRUE(bool(theirs));
    const std::pair<TfToken, TfToken> purposes[] = {
        { HdMaterialBindingsSchemaTokens->allPurpose, UsdShadeTokens->allPurpose },
        { HdTokens->preview, UsdShadeTokens->preview },
    };
    for (const auto& purpose : purposes) {
        const HdPathDataSourceHandle mySource = myBindings.GetMaterialBinding(purpose.first).GetPath();
        ASSERT_NE(mySource, nullptr) << purpose.first;
        const SdfPath theirMaterial = UsdShadeMaterialBindingAPI(theirs).ComputeBoundMaterial(purpose.second).GetPath();
        EXPECT_EQ(theirMaterial, SdfPath("/Looks/viewerPreview")) << purpose.second;
        EXPECT_EQ(mySource->GetTypedValue(0.f), theirMaterial) << purpose.first;
    }
}

TEST(GeoSceneIndexParity, AnAncestorTransformMatchesUsdImaging)
{
    // A packed USD primitive authors an over of a prim the input scene already defines, so the
    // reference composes the converted layer over a stage that defines /geo/xf.
    expectParity("parity-xformed",
                 makeTransformedParent(1., 2., 3.),
                 SdfPath::AbsoluteRootPath(),
                 std::set<TfToken>(),
                 "#usda 1.0\ndef Xform \"geo\"\n{\n    def Xform \"xf\"\n    {\n    }\n}\n");
}

TEST(GeoSceneIndexParity, AFogVolumeAndItsFieldsMatchUsdImaging)
{
    // Both sides write the grids to the default volume directory, so their files are the same.
    const std::set<TfToken> volumes = { HdPrimTypeTokens->volume, TfToken("openvdbAsset") };
    expectParity("parity-volume", makeVolume({ { fogCube(), "density" }, { fogCube(0.5f, 1.), "temperature" } }), SdfPath::AbsoluteRootPath(), volumes);
    expectParity("parity-volume-prefixed", makeVolume({ { fogCube(), "density" } }), SdfPath("/viewer/geo"), volumes);
}

TEST(GeoSceneIndexParity, PointInstancerCopiesMatchUsdImaging)
{
    expectSameInstances("parity-instancer", makeCopies(), GeoUsdConvertOptions(), "instancer");
}

TEST(GeoSceneIndexParity, NativeInstancesMatchUsdImaging)
{
    GeoUsdConvertOptions options;
    options.packedMode = eGeoUsdPackedNativeInstances;
    expectSameInstances("parity-native", makeQuadCopies(), options, "native");
}

TEST(GeoSceneIndexParity, AMismatchNamesThePrimAndTheField)
{
    const GeoDetailConstPtr detail = makeGrouped();
    const Reference reference("parity-mismatch", detail);
    const GeoSceneIndexRefPtr ours = GeoSceneIndex::New();
    ours->update(std::make_shared<GeoUsdConvert>(makePoints(), GeoUsdConvertOptions()));
    const std::vector<std::string> mismatches = GeoSceneIndexParity::compare(*ours, reference.index());
    bool named = false;
    for (const std::string& m : mismatches) {
        named = named || m == "/geo/b: prim missing from ours";
    }
    EXPECT_TRUE(named) << joined(mismatches);
}

TEST(GeoSceneIndexParity, AMismatchedPrimvarNamesThePrimAndThePrimvar)
{
    const GeoDetailConstPtr detail = makePoints();
    const Reference reference("parity-primvar-mismatch", detail);
    const GeoSceneIndexRefPtr ours = GeoSceneIndex::New();
    ours->update(std::make_shared<GeoUsdConvert>(detail, GeoUsdConvertOptions()));
    ASSERT_TRUE(GeoSceneIndexParity::compare(*ours, reference.index()).empty());

    const SdfPath path("/geo/points_0");
    const TfToken displayColor("displayColor");
    const HdDataSourceLocator locator = HdPrimvarsSchema::GetDefaultLocator().Append(displayColor).Append(HdPrimvarSchemaTokens->primvarValue);
    const HdRetainedSceneIndexRefPtr edited = copyWithEdit(*ours, path, locator, HdRetainedTypedSampledDataSource<VtVec3fArray>::New(VtVec3fArray(3, GfVec3f(9.f))));
    const std::vector<std::string> mismatches = GeoSceneIndexParity::compare(*edited, reference.index());
    ASSERT_EQ(mismatches.size(), 1u) << joined(mismatches);
    const std::string expected = "/geo/points_0: primvars/displayColor value differs";
    EXPECT_EQ(mismatches[0].compare(0, expected.size(), expected), 0) << mismatches[0];
}
