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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usdGeom/subset.h>

#include "Global/Macros.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "UdimTilesTestEffect.h"

#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Invert.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneDisplayBinding.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/SceneDisplaySource.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kPlainFixture = "texture-paint-quad.usda";
const char* const kBoundFixture = "texture-paint-quad-bound.usda";

ScenePayload
loadFixture(const char* name,
            U64 hash)
{
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(std::string(NATRON_TESTS_FIXTURES_DIR) + "/" + name);

    EXPECT_TRUE(bool(layer)) << name;

    return layer ? SceneOps::appendLayer(ScenePayload(), layer, hash) : ScenePayload();
}

OutputBinding
makeBinding(const std::string& pattern)
{
    OutputBinding binding;

    binding.primPattern = pattern;
    binding.uvPrimvar = "st";
    OutputBinding::Texture texture;
    texture.imageLayer = "rgba";
    texture.surfaceInput = "diffuseColor";
    binding.textures.push_back(texture);

    return binding;
}

SceneEvaluationContext
loadingEverything()
{
    return SceneEvaluationContext(1, SceneLoadSet::everything(), std::make_shared<SceneLoadReach>());
}

SceneEvaluationContext
loadingNothing()
{
    return SceneEvaluationContext(1, std::make_shared<const SceneLoadSet>(SceneLoadSet::none()), std::make_shared<SceneLoadReach>());
}

std::string
getBoundMaterial(const PXR_NS::UsdStageRefPtr& stage,
                 const std::string& path,
                 const PXR_NS::TfToken& purpose = PXR_NS::UsdShadeTokens->allPurpose)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
    if (!prim) {
        return "<no prim at " + path + ">";
    }

    return PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(purpose).GetPath().GetString();
}

bool
mentions(const std::vector<std::string>& messages,
         const std::string& text)
{
    return std::any_of(messages.begin(), messages.end(), [&text](const std::string& message) {
        return message.find(text) != std::string::npos;
    });
}

/**
 * Five quads in z = 0, each with point uv: four side by side in /geo/grid, the first two in the
 * primitive group "half", and one more in /geo/card.
 **/
GeoDetailConstPtr
makeGeoGrid(bool withUv)
{
    GeoDetailBuilder b;
    std::vector<GeoOffset> quads;
    for (int q = 0; q < 5; ++q) {
        const GeoOffset first = b.appendPoints(4);
        const double x = q;
        b.setPointPosition(first, x, 0., 0.);
        b.setPointPosition(first + 1, x + 1., 0., 0.);
        b.setPointPosition(first + 2, x + 1., 1., 0.);
        b.setPointPosition(first + 3, x, 1., 0.);
        const GeoOffset corners[4] = { first, first + 1, first + 2, first + 3 };
        quads.push_back(b.appendPrimitive(eGeoPrimitivePolygon, corners));
    }
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    for (int q = 0; q < 5; ++q) {
        path.setString((std::size_t)quads[q], (q < 4) ? "/geo/grid" : "/geo/card");
    }
    b.addGroup(eGeoAttribClassPrimitive, "half").add(std::span<const GeoOffset>(quads.data(), 2));
    if (withUv) {
        GeoAttributeDesc uvDesc;
        uvDesc.name = "uv";
        uvDesc.storage = eGeoStorageFloat32;
        uvDesc.tupleSize = 2;
        GeoAttribute& uv = b.addAttribute(eGeoAttribClassPoint, uvDesc);
        for (std::size_t p = 0; p < 20; ++p) {
            const float value[2] = { (float)((p / 4) + ((p % 4 == 1) || (p % 4 == 2) ? 1 : 0)) / 5.f, (p % 4 >= 2) ? 1.f : 0.f };
            uv.setTuple<float>(p, std::span<const float>(value, 2));
        }
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

OutputBinding
makeGeoBinding(const std::string& group)
{
    OutputBinding binding = makeBinding("/Ignored");

    binding.uvPrimvar = "ignored";
    binding.primitiveGroup = group;

    return binding;
}

std::vector<int>
getSubsetFaces(const PXR_NS::UsdGeomSubset& subset)
{
    PXR_NS::VtIntArray indices;
    subset.GetIndicesAttr().Get(&indices);

    return std::vector<int>(indices.begin(), indices.end());
}

std::string
joined(const std::vector<std::string>& messages)
{
    std::string all;
    for (const std::string& message : messages) {
        all += message + "\n";
    }

    return all;
}
} // anonymous namespace

class SceneDisplayBindingTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        registerUdimTilesTestEffectOnce();
        _tiles = createNode(QString::fromUtf8(kUdimTilesTestPluginID));
        _consumer = createNode(QString::fromUtf8(PLUGINID_NATRON_INVERT));
    }

    virtual void TearDown() OVERRIDE
    {
        _tiles.reset();
        _consumer.reset();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    SceneDisplayBinding::ResultEnum apply(SceneDisplayBinding& binding,
                                          const ScenePayload& base,
                                          const OutputBinding& outputBinding,
                                          const SceneEvaluationContext& context,
                                          ScenePayload* payload,
                                          std::vector<std::string>* messages,
                                          const std::function<bool()>& aborted = std::function<bool()>())
    {
        return binding.apply(base, *_tiles->getEffectInstance(), *_consumer->getEffectInstance(), outputBinding, context, 1., aborted, payload, messages);
    }

    std::string getMaterialPath() const
    {
        return SceneDisplayBinding::getMaterialPath(*_tiles->getEffectInstance());
    }

    std::string getTextureFile(const PXR_NS::UsdStageRefPtr& stage) const
    {
        const PXR_NS::UsdPrim texture = stage->GetPrimAtPath(PXR_NS::SdfPath(getMaterialPath() + "/diffuseColorTexture"));
        if (!texture) {
            return std::string();
        }
        PXR_NS::SdfAssetPath file;
        PXR_NS::UsdShadeShader(texture).GetInput(PXR_NS::TfToken("file")).Get(&file, PXR_NS::UsdTimeCode(1.));

        return file.GetAssetPath();
    }

    NodePtr _tiles;
    NodePtr _consumer;
};

TEST_F(SceneDisplayBindingTest, TheBoundMeshAndItsSubsetResolveToThePreviewMaterial)
{
    ASSERT_TRUE(_tiles && _consumer);

    const char* const fixtures[] = { kPlainFixture, kBoundFixture };
    for (std::size_t i = 0; i < 2; ++i) {
        SCOPED_TRACE(fixtures[i]);
        const ScenePayload base = loadFixture(fixtures[i], 0x5ceb1d00u + i);
        ASSERT_FALSE(base.isEmpty());
        SceneDisplayBinding binding;
        ScenePayload payload;
        std::vector<std::string> messages;

        ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, makeBinding("/World/Quad"), loadingEverything(), &payload, &messages)) << joined(messages);
        EXPECT_FALSE(payload.isSameStack(base));
        EXPECT_FALSE(SceneOps::getLiveTextures(payload).empty());

        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(getMaterialPath(), getBoundMaterial(stage, "/World/Quad"));
        EXPECT_EQ(getMaterialPath(), getBoundMaterial(stage, "/World/Quad", PXR_NS::UsdShadeTokens->preview));
        EXPECT_EQ(getMaterialPath(), getBoundMaterial(stage, "/World/Quad", PXR_NS::UsdShadeTokens->full));
        if (i == 1) {
            EXPECT_EQ(getMaterialPath(), getBoundMaterial(stage, "/World/Quad/Left"));
        }
        const std::string file = getTextureFile(stage);
        EXPECT_NE(std::string::npos, file.find("<UDIM>")) << file;

        const PXR_NS::UsdPrim root = stage->GetPrimAtPath(PXR_NS::SdfPath(kSceneDisplayBindingRootPath));
        ASSERT_TRUE(bool(root));
        EXPECT_TRUE(root.IsHidden());
    }
}

TEST_F(SceneDisplayBindingTest, AnAncestorBindingStrongerThanDescendantsWinsAndIsReported)
{
    ASSERT_TRUE(_tiles && _consumer);

    const ScenePayload base = loadFixture(kBoundFixture, 0x5ceb1d10u);
    SceneDisplayBinding binding;
    ScenePayload payload;
    std::vector<std::string> messages;

    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, makeBinding("/World/Quad /World/Locked/Card"), loadingEverything(), &payload, &messages)) << joined(messages);

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(getMaterialPath(), getBoundMaterial(stage, "/World/Quad"));
    EXPECT_EQ("/World/Looks/Locked", getBoundMaterial(stage, "/World/Locked/Card"));
    EXPECT_TRUE(mentions(messages, "/World/Locked/Card")) << joined(messages);
    EXPECT_TRUE(mentions(messages, "/World/Looks/Locked")) << joined(messages);
}

TEST_F(SceneDisplayBindingTest, NoMatchReturnsBaseUnchangedAndNamesThePattern)
{
    ASSERT_TRUE(_tiles && _consumer);

    const char* const fixtures[] = { kPlainFixture, kBoundFixture };
    for (std::size_t i = 0; i < 2; ++i) {
        SCOPED_TRACE(fixtures[i]);
        const ScenePayload base = loadFixture(fixtures[i], 0x5ceb1d20u + i);
        SceneDisplayBinding binding;
        ScenePayload payload;
        std::vector<std::string> messages;

        EXPECT_EQ(SceneDisplayBinding::eResultUnbound, apply(binding, base, makeBinding("/World/Nothing*"), loadingEverything(), &payload, &messages));
        EXPECT_TRUE(payload.isSameStack(base));
        EXPECT_TRUE(mentions(messages, "/World/Nothing*")) << joined(messages);
        EXPECT_EQ(0u, binding.getAuthorCount());
    }
}

TEST_F(SceneDisplayBindingTest, AnUnloadedPayloadsMeshesAreNotMatched)
{
    ASSERT_TRUE(_tiles && _consumer);

    const ScenePayload base = loadFixture(kBoundFixture, 0x5ceb1d30u);
    const OutputBinding outputBinding = makeBinding("/World//*");
    SceneDisplayBinding binding;
    std::string error;

    ScenePayload unloaded;
    std::vector<std::string> messages;
    const SceneEvaluationContext nothing = loadingNothing();
    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, outputBinding, nothing, &unloaded, &messages)) << joined(messages);
    EXPECT_FALSE(nothing.reach->getPrefixes().empty());
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(unloaded, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(getMaterialPath(), getBoundMaterial(lease.getStage(), "/World/Quad"));
        EXPECT_NE(getMaterialPath(), getBoundMaterial(lease.getStage(), "/World/Deferred/Quad"));
    }

    ScenePayload loaded;
    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, outputBinding, loadingEverything(), &loaded, &messages)) << joined(messages);
    EXPECT_FALSE(loaded.isSameStack(unloaded));
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(loaded, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(getMaterialPath(), getBoundMaterial(lease.getStage(), "/World/Deferred/Quad"));
    }
}

TEST_F(SceneDisplayBindingTest, AnAbortedApplyReturnsAtOnce)
{
    ASSERT_TRUE(_tiles && _consumer);

    const ScenePayload base = loadFixture(kBoundFixture, 0x5ceb1d40u);
    SceneDisplayBinding binding;
    ScenePayload payload;
    std::vector<std::string> messages;
    int polls = 0;

    EXPECT_EQ(SceneDisplayBinding::eResultAborted, apply(binding, base, makeBinding("/World/Quad"), loadingEverything(), &payload, &messages, [&polls]() {
                  ++polls;

                  return true;
              }));
    EXPECT_EQ(1, polls);
    EXPECT_TRUE(payload.isSameStack(base));
    EXPECT_EQ(0u, binding.getAuthorCount());
}

TEST_F(SceneDisplayBindingTest, AnUnchangedSceneIsNotAuthoredAgain)
{
    ASSERT_TRUE(_tiles && _consumer);

    const ScenePayload base = loadFixture(kBoundFixture, 0x5ceb1d50u);
    SceneDisplayBinding binding;
    ScenePayload first;
    ScenePayload second;
    std::vector<std::string> messages;

    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, makeBinding("/World/Quad /World/Locked/Card"), loadingEverything(), &first, &messages)) << joined(messages);
    const std::vector<std::string> firstMessages = messages;
    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, makeBinding("/World/Quad /World/Locked/Card"), loadingEverything(), &second, &messages)) << joined(messages);
    EXPECT_EQ(1u, binding.getAuthorCount());
    EXPECT_TRUE(second.isSameStack(first));
    EXPECT_EQ(nullptr, first.getGeometryBinding().get());
    EXPECT_EQ(firstMessages, messages);
}

TEST_F(SceneDisplayBindingTest, GeoGroupBindsSubset)
{
    ASSERT_TRUE(_tiles && _consumer);

    const std::shared_ptr<GeoViewerLayer> layer = std::make_shared<GeoViewerLayer>("binding-test-subset");
    layer->serve(makeGeoGrid(true));
    const ScenePayload base = ScenePayload().withGeometry(layer);
    std::string error;
    SceneDisplayBinding binding;
    ScenePayload payload;
    std::vector<std::string> messages;

    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, makeGeoBinding("half"), loadingEverything(), &payload, &messages)) << joined(messages);
    EXPECT_FALSE(payload.isSameStack(base));
    EXPECT_TRUE(payload.getGeometry() == layer);
    const std::shared_ptr<const GeoMaterialAssignment> assignment = payload.getGeometryBinding();
    ASSERT_NE(nullptr, assignment.get());
    EXPECT_EQ(getMaterialPath(), assignment->material);
    EXPECT_TRUE(assignment->meshes.empty());
    ASSERT_EQ(1u, assignment->subsets.size());
    EXPECT_EQ("/geo/grid", assignment->subsets[0].mesh);
    EXPECT_EQ(std::vector<int>({ 0, 1 }), assignment->subsets[0].faces);
    EXPECT_FALSE(assignment->subsetName.empty());
    EXPECT_NE(nullptr, assignment->overs.get());

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(SceneOps::withGeometryLayer(payload, true, NULL, &error));
    ASSERT_TRUE(bool(stage)) << error;
    const PXR_NS::UsdPrim grid = stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/grid"));
    ASSERT_TRUE(bool(grid));
    const std::vector<PXR_NS::UsdGeomSubset> subsets = PXR_NS::UsdShadeMaterialBindingAPI(grid).GetMaterialBindSubsets();
    ASSERT_EQ(1u, subsets.size());
    EXPECT_EQ(std::vector<int>({ 0, 1 }), getSubsetFaces(subsets[0]));
    EXPECT_EQ(getMaterialPath(), getBoundMaterial(stage, subsets[0].GetPath().GetString()));
    EXPECT_EQ(getMaterialPath(), getBoundMaterial(stage, subsets[0].GetPath().GetString(), PXR_NS::UsdShadeTokens->preview));
    EXPECT_EQ(std::string(), getBoundMaterial(stage, "/geo/grid"));
    EXPECT_EQ(std::string(), getBoundMaterial(stage, "/geo/card"));

    // The UV reader reads st, as GeoToUSD exports uv, whatever the binding's UV primvar says.
    const PXR_NS::UsdPrim reader = stage->GetPrimAtPath(PXR_NS::SdfPath(getMaterialPath() + "/UvReader"));
    ASSERT_TRUE(bool(reader));
    std::string varname;
    PXR_NS::UsdShadeShader(reader).GetInput(PXR_NS::TfToken("varname")).Get(&varname);
    EXPECT_EQ("st", varname);
    EXPECT_EQ(subsets[0].GetPath().GetName(), assignment->subsetName);

    // A scene index serves the geometry and its bindings, so the stack it is staged with holds the
    // material and no over on the geometry.
    const ScenePayload indexed = SceneOps::withGeometryLayer(payload, false, NULL, &error);
    EXPECT_EQ(nullptr, indexed.getGeometryBinding().get());
    const PXR_NS::UsdStageRefPtr indexedStage = SceneOps::compose(indexed);
    ASSERT_TRUE(bool(indexedStage)) << error;
    EXPECT_TRUE(bool(indexedStage->GetPrimAtPath(PXR_NS::SdfPath(getMaterialPath()))));
    EXPECT_FALSE(bool(indexedStage->GetPrimAtPath(PXR_NS::SdfPath("/geo/grid"))));
}

TEST_F(SceneDisplayBindingTest, GeoAllSelectedBindsPrim)
{
    ASSERT_TRUE(_tiles && _consumer);

    const std::shared_ptr<GeoViewerLayer> layer = std::make_shared<GeoViewerLayer>("binding-test-all");
    layer->serve(makeGeoGrid(true));
    const ScenePayload base = ScenePayload().withGeometry(layer);
    std::string error;
    SceneDisplayBinding binding;
    ScenePayload payload;
    std::vector<std::string> messages;

    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, makeGeoBinding(""), loadingEverything(), &payload, &messages)) << joined(messages);
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(SceneOps::withGeometryLayer(payload, true, NULL, &error));
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_EQ(getMaterialPath(), getBoundMaterial(stage, "/geo/grid"));
    EXPECT_EQ(getMaterialPath(), getBoundMaterial(stage, "/geo/card"));
    EXPECT_TRUE(PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/grid"))).GetMaterialBindSubsets().empty());
    const std::shared_ptr<const GeoMaterialAssignment> assignment = payload.getGeometryBinding();
    ASSERT_NE(nullptr, assignment.get());
    std::vector<std::string> meshes = assignment->meshes;
    std::sort(meshes.begin(), meshes.end());
    EXPECT_EQ(std::vector<std::string>({ "/geo/card", "/geo/grid" }), meshes);
    EXPECT_TRUE(assignment->subsets.empty());

    // Re-evaluating the same detail authors nothing.
    ScenePayload again;
    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, makeGeoBinding(""), loadingEverything(), &again, &messages)) << joined(messages);
    EXPECT_EQ(1u, binding.getAuthorCount());
    EXPECT_TRUE(again.isSameStack(payload));
    EXPECT_TRUE(again.getGeometryBinding() == assignment);

    // A detail served but not yet refreshed into the layer is bound on as given.
    const GeoDetailConstPtr next = makeGeoGrid(true);
    layer->serveFrame(next, 1, false);
    const ScenePayload nextBase = base;
    ScenePayload nextPayload;
    ASSERT_EQ(SceneDisplayBinding::eResultBound,
              binding.apply(nextBase, *_tiles->getEffectInstance(), *_consumer->getEffectInstance(), makeGeoBinding("half"), loadingEverything(), 1., std::function<bool()>(), &nextPayload, &messages, next))
        << joined(messages);
    EXPECT_EQ(2u, binding.getAuthorCount());
    EXPECT_EQ(2u, binding.getAssignmentAuthorCount());
    const PXR_NS::UsdStageRefPtr nextStage = SceneOps::compose(SceneOps::withGeometryLayer(nextPayload, true, NULL, &error));
    ASSERT_TRUE(bool(nextStage)) << error;
    EXPECT_EQ(1u, PXR_NS::UsdShadeMaterialBindingAPI(nextStage->GetPrimAtPath(PXR_NS::SdfPath("/geo/grid"))).GetMaterialBindSubsets().size());
    ASSERT_NE(nullptr, nextPayload.getGeometryBinding().get());
    EXPECT_NE(assignment->hash, nextPayload.getGeometryBinding()->hash);
    EXPECT_FALSE(nextPayload.isSameStack(payload));
}

TEST_F(SceneDisplayBindingTest, AnUnchangedDetailIsConvertedOnce)
{
    ASSERT_TRUE(_tiles && _consumer);

    const std::shared_ptr<GeoViewerLayer> layer = std::make_shared<GeoViewerLayer>("binding-test-convert-once");
    layer->serve(makeGeoGrid(true));
    const ScenePayload base = ScenePayload().withGeometry(layer);
    SceneDisplayBinding binding;
    ScenePayload first;
    ScenePayload second;
    std::vector<std::string> messages;

    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, makeGeoBinding("half"), loadingEverything(), &first, &messages)) << joined(messages);
    EXPECT_EQ(1u, binding.getGeometryConvertCount());
    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, makeGeoBinding("half"), loadingEverything(), &second, &messages)) << joined(messages);
    EXPECT_EQ(1u, binding.getGeometryConvertCount());
    EXPECT_TRUE(second.isSameStack(first));

    const GeoDetailConstPtr changed = makeGeoGrid(false);
    ScenePayload third;
    (void)binding.apply(base, *_tiles->getEffectInstance(), *_consumer->getEffectInstance(), makeGeoBinding("half"), loadingEverything(), 1., std::function<bool()>(), &third, &messages, changed);
    EXPECT_EQ(2u, binding.getGeometryConvertCount());
}

TEST_F(SceneDisplayBindingTest, NewTextureContentKeepsTheGeoAssignment)
{
    ASSERT_TRUE(_tiles && _consumer);

    const std::shared_ptr<GeoViewerLayer> layer = std::make_shared<GeoViewerLayer>("binding-test-bake");
    layer->serve(makeGeoGrid(true));
    const ScenePayload base = ScenePayload().withGeometry(layer);
    SceneDisplayBinding binding;
    ScenePayload first;
    std::vector<std::string> messages;

    ASSERT_EQ(SceneDisplayBinding::eResultBound, apply(binding, base, makeGeoBinding("half"), loadingEverything(), &first, &messages)) << joined(messages);
    const std::shared_ptr<const GeoMaterialAssignment> assignment = first.getGeometryBinding();
    ASSERT_NE(nullptr, assignment.get());
    EXPECT_EQ(1u, binding.getAuthorCount());
    EXPECT_EQ(1u, binding.getAssignmentAuthorCount());

    LiveTextureStore& store = LiveTextureStore::instance();
    store.freeze(_tiles.get(), 0x5eedf00dULL);
    ScenePayload baked;
    const SceneDisplayBinding::ResultEnum result = apply(binding, base, makeGeoBinding("half"), loadingEverything(), &baked, &messages);
    (void)store.thaw(_tiles.get());
    ASSERT_EQ(SceneDisplayBinding::eResultBound, result) << joined(messages);
    EXPECT_EQ(2u, binding.getAuthorCount());
    EXPECT_EQ(1u, binding.getAssignmentAuthorCount());
    EXPECT_FALSE(baked.isSameStack(first));
    EXPECT_TRUE(baked.getGeometryBinding() == assignment);
}

TEST_F(SceneDisplayBindingTest, GeoNoMatchMessage)
{
    ASSERT_TRUE(_tiles && _consumer);

    const std::shared_ptr<GeoViewerLayer> layer = std::make_shared<GeoViewerLayer>("binding-test-none");
    layer->serve(makeGeoGrid(true));
    const ScenePayload base = ScenePayload().withGeometry(layer);
    std::string error;
    SceneDisplayBinding binding;
    ScenePayload payload;
    std::vector<std::string> messages;

    EXPECT_EQ(SceneDisplayBinding::eResultUnbound, apply(binding, base, makeGeoBinding("nothing"), loadingEverything(), &payload, &messages));
    EXPECT_TRUE(payload.isSameStack(base));
    EXPECT_TRUE(mentions(messages, "nothing")) << joined(messages);
    EXPECT_EQ(0u, binding.getAuthorCount());
    EXPECT_EQ(nullptr, payload.getGeometryBinding().get());

    const std::shared_ptr<GeoViewerLayer> bare = std::make_shared<GeoViewerLayer>("binding-test-no-uv");
    bare->serve(makeGeoGrid(false));
    const ScenePayload bareBase = ScenePayload().withGeometry(bare);
    EXPECT_EQ(SceneDisplayBinding::eResultUnbound, apply(binding, bareBase, makeGeoBinding("half"), loadingEverything(), &payload, &messages));
    EXPECT_TRUE(payload.isSameStack(bareBase));
    EXPECT_TRUE(mentions(messages, "2 polygons")) << joined(messages);
    EXPECT_TRUE(mentions(messages, "no uv attribute")) << joined(messages);

    EXPECT_EQ(SceneDisplayBinding::eResultFailed, apply(binding, base, makeGeoBinding("@"), loadingEverything(), &payload, &messages));
    EXPECT_TRUE(payload.isSameStack(base));
    EXPECT_EQ(0u, binding.getAuthorCount());
}
