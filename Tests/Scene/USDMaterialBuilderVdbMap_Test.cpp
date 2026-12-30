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

#include <pxr/base/gf/vec3f.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>

#include "Global/Macros.h"

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "Engine/Geo/GeoOpenVDB.h"

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/VDBRead.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/LiveTextureSceneIndex.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Nodes/Scene/VdbMapStore.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kDwaBaseMaterial = "DwaBaseMaterial";
const char* const kOpenVdbMap = "OpenVdbMap";
const char* const kMapNode = "/Material/Map";
const char* const kSurfaceNode = "/Material/Surface";

// One fog grid named name whose voxel at the origin holds value.
void
writeDensity(const std::string& path,
             const std::string& name,
             float value)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setName(name);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    grid->tree().setValue(openvdb::Coord(0, 0, 0), value);
    openvdb::GridPtrVec grids { grid };
    openvdb::io::File file(path);
    file.write(grids);
    file.close();
}

// Fog grids named names, in order, whose voxel at the origin holds 1.
void
writeGrids(const std::string& path,
           const std::vector<std::string>& names)
{
    geoInitializeOpenVDB();
    openvdb::GridPtrVec grids;
    for (const std::string& name : names) {
        openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
        grid->setName(name);
        grid->setGridClass(openvdb::GRID_FOG_VOLUME);
        grid->tree().setValue(openvdb::Coord(0, 0, 0), 1.f);
        grids.push_back(grid);
    }
    openvdb::io::File file(path);
    file.write(grids);
    file.close();
}

// An OpenVdbMap reading uri, feeding the input of a surface, its albedo unless named otherwise, as
// a renderer's material filter sees it.
PXR_NS::HdMaterialNetwork2
makeMapNetwork(const std::string& uri,
               const char* fed = "albedo")
{
    PXR_NS::HdMaterialNode2 map;
    map.nodeTypeId = PXR_NS::TfToken(kOpenVdbMap);
    map.parameters[PXR_NS::TfToken("texture")] = PXR_NS::VtValue(PXR_NS::SdfAssetPath(uri));
    map.parameters[PXR_NS::TfToken("default_value")] = PXR_NS::VtValue(PXR_NS::GfVec3f(0.25f, 0.5f, 0.75f));

    PXR_NS::HdMaterialNode2 surface;
    surface.nodeTypeId = PXR_NS::TfToken(kDwaBaseMaterial);
    PXR_NS::HdMaterialConnection2 connection;
    connection.upstreamNode = PXR_NS::SdfPath(kMapNode);
    connection.upstreamOutputName = PXR_NS::TfToken("out");
    surface.inputConnections[PXR_NS::TfToken(fed)] = { connection };

    PXR_NS::HdMaterialConnection2 terminal;
    terminal.upstreamNode = PXR_NS::SdfPath(kSurfaceNode);
    terminal.upstreamOutputName = PXR_NS::TfToken("surface");

    PXR_NS::HdMaterialNetwork2 network;
    network.nodes[PXR_NS::SdfPath(kMapNode)] = map;
    network.nodes[PXR_NS::SdfPath(kSurfaceNode)] = surface;
    network.terminals[PXR_NS::TfToken("surface")] = terminal;

    return network;
}

// The texture of the map once filtered, empty when the filter removed the map.
PXR_NS::SdfAssetPath
filteredTexture(const LiveTextureSceneIndex::MaterialFilter& filter,
                PXR_NS::HdMaterialNetwork2* network)
{
    PXR_NS::HdMaterialNetwork2Interface interface(PXR_NS::SdfPath("/Material"), network);

    filter(&interface);
    const std::map<PXR_NS::SdfPath, PXR_NS::HdMaterialNode2>::const_iterator map = network->nodes.find(PXR_NS::SdfPath(kMapNode));
    if (map == network->nodes.end()) {
        return PXR_NS::SdfAssetPath();
    }
    const std::map<PXR_NS::TfToken, PXR_NS::VtValue>::const_iterator texture = map->second.parameters.find(PXR_NS::TfToken("texture"));

    return ((texture == map->second.parameters.end()) || !texture->second.IsHolding<PXR_NS::SdfAssetPath>()) ? PXR_NS::SdfAssetPath() : texture->second.UncheckedGet<PXR_NS::SdfAssetPath>();
}

class USDMaterialBuilderVdbMapTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ASSERT_TRUE(_tmp.isValid());
        getApp()->getProject()->reset(false, true);
        VdbMapStore::instance().clear();
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
        KnobStringBase* primPath = _builder ? dynamic_cast<KnobStringBase*>(_builder->getKnobByName(kSceneParamPrimPath).get()) : nullptr;
        if (primPath) {
            primPath->setValue(std::string("/Smoke"));
        }
        _read = createNode(QString::fromUtf8(PLUGINID_NATRON_VDBREAD));
    }

    virtual void TearDown() OVERRIDE
    {
        _map.reset();
        _read.reset();
        _output.reset();
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        VdbMapStore::instance().clear();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    std::string path(const char* name) const
    {
        return _tmp.filePath(QString::fromUtf8(name)).toStdString();
    }

    void readFile(const std::string& file)
    {
        const KnobFilePtr knob = std::dynamic_pointer_cast<KnobFile>(_read->getKnobByName(kVDBReadParamFile));
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(file);
    }

    // OpenVdbMap → DwaBaseMaterial albedo → the MoonRay surface, its texture fed geometry by VDBRead.
    void buildNetwork()
    {
        NodePtr dwa = createShaderNode(getApp(), kDwaBaseMaterial, _graph);
        _map = createShaderNode(getApp(), kOpenVdbMap, _graph);
        NodePtr input = createShaderNode(getApp(), PLUGINID_NATRON_INPUT, _graph);
        ASSERT_TRUE(_output != nullptr);
        ASSERT_TRUE(dwa != nullptr);
        ASSERT_TRUE(_map != nullptr);
        ASSERT_TRUE(input != nullptr);
        ASSERT_TRUE(_read != nullptr);
        ASSERT_TRUE(shaderEffect(_map)->showPort("texture"));
        EXPECT_EQ(eDataKindGeometry, _map->getEffectInstance()->getInputDataKind(shaderInputIndex("texture")));
        ASSERT_TRUE(connectShaderPort(_map, dwa, "albedo"));
        ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
        ASSERT_TRUE(connectShaderPort(input, _map, "texture"));
        ASSERT_TRUE(_builder->connectInput(_read, 0));
    }

    int shaderInputIndex(const std::string& port) const
    {
        const std::vector<std::string> ports = shaderEffect(_map)->getPorts();
        const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), port);

        return (it == ports.end()) ? -1 : (int)(it - ports.begin());
    }

    void setGridName(const std::string& name)
    {
        const KnobStringBasePtr knob = std::dynamic_pointer_cast<KnobStringBase>(shaderEffect(_map)->getAttributeKnob("grid_name"));
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(name);
    }

    PXR_NS::UsdShadeShader evaluateMap(ScenePayload* payload)
    {
        std::string error;
        const bool ok = _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error) == EffectInstance::eRenderRoIRetCodeOk;
        EXPECT_TRUE(ok) << error;
        if (!ok) {
            return PXR_NS::UsdShadeShader();
        }
        _stage = SceneOps::compose(*payload);
        if (!_stage) {
            return PXR_NS::UsdShadeShader();
        }

        return PXR_NS::UsdShadeShader(_stage->GetPrimAtPath(PXR_NS::SdfPath("/Smoke/moonray/" + _map->getScriptName())));
    }

    static std::string input(const PXR_NS::UsdShadeShader& shader,
                             const std::string& name)
    {
        PXR_NS::VtValue value;

        if (!shader || !shader.GetInput(PXR_NS::TfToken(name)).Get(&value)) {
            return std::string();
        }
        if (value.IsHolding<std::string>()) {
            return value.UncheckedGet<std::string>();
        }
        if (value.IsHolding<PXR_NS::TfToken>()) {
            return value.UncheckedGet<PXR_NS::TfToken>().GetString();
        }
        if (value.IsHolding<PXR_NS::SdfAssetPath>()) {
            return value.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath();
        }

        return std::string();
    }

    // The grid the builder's layer holds, the one the store serves, once the payload is dropped.
    GeoVDBGridConstPtr evaluateHeldGrid()
    {
        ScenePayload payload;
        std::string error;
        const bool ok = _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error) == EffectInstance::eRenderRoIRetCodeOk;
        EXPECT_TRUE(ok) << error;
        const std::shared_ptr<const ScenePayloadImpl>& impl = payload.getImpl();
        if (!ok || !impl || !impl->top.vdbGrids || (impl->top.vdbGrids->size() != 1)) {
            ADD_FAILURE() << "The builder's layer holds no single grid.";

            return GeoVDBGridConstPtr();
        }
        const GeoVDBGridConstPtr grid = impl->top.vdbGrids->front();
        const std::vector<std::string> uris = VdbMapStore::instance().heldUris();
        EXPECT_EQ(1u, uris.size());
        GeoVDBGridConstPtr served;
        std::string name;
        EXPECT_TRUE(!uris.empty() && VdbMapStore::instance().find(uris.front(), &served, &name));
        EXPECT_TRUE(served == grid);

        return grid;
    }

    std::string warning() const
    {
        QString message;
        int type = 0;

        if (!_builder->hasPersistentMessage()) {
            return std::string();
        }
        _builder->getPersistentMessage(&message, &type, false);

        return (type == (int)eMessageTypeWarning) ? message.toStdString() : std::string();
    }

    std::string uriPrefix(const std::string& grid) const
    {
        return std::string(kVdbMapScheme) + "://" + _read->getFullyQualifiedName() + "/" + grid + "?v=";
    }

    QTemporaryDir _tmp;
    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
    NodePtr _read;
    NodePtr _map;
    PXR_NS::UsdStageRefPtr _stage;
};

} // namespace

TEST_F(USDMaterialBuilderVdbMapTest, AVdbInputAuthorsTheGridsUriAsAnAsset)
{
    writeDensity(path("smoke.vdb"), "density", 1.f);
    readFile(path("smoke.vdb"));
    buildNetwork();

    ScenePayload payload;
    const PXR_NS::UsdShadeShader shader = evaluateMap(&payload);
    ASSERT_TRUE(bool(shader));
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Asset, shader.GetInput(PXR_NS::TfToken("texture")).GetTypeName());
    const std::string uri = input(shader, "texture");
    EXPECT_EQ(0u, uri.find(uriPrefix("density"))) << uri;
    EXPECT_EQ(uriPrefix("density").size() + 16, uri.size()) << uri;
    EXPECT_EQ("density", input(shader, "grid_name"));
    EXPECT_TRUE(SceneOps::getLiveTextures(payload).empty());
    EXPECT_EQ(std::string(), warning());
}

TEST_F(USDMaterialBuilderVdbMapTest, TheFilterGivesTheMapACachedFileHoldingTheGrid)
{
    writeDensity(path("smoke.vdb"), "density", 1.f);
    readFile(path("smoke.vdb"));
    buildNetwork();

    ScenePayload payload;
    const std::string uri = input(evaluateMap(&payload), "texture");
    ASSERT_EQ(0u, uri.find(uriPrefix("density"))) << uri;

    PXR_NS::HdMaterialNetwork2 network = makeMapNetwork(uri);
    const LiveTextureSceneIndex::MaterialFilter filter = LiveTextureSceneIndex::makeMaterialFilter();
    const PXR_NS::SdfAssetPath texture = filteredTexture(filter, &network);
    EXPECT_EQ(uri, texture.GetAssetPath());
    const std::string file = texture.GetResolvedPath();
    ASSERT_FALSE(file.empty());
    EXPECT_EQ(0u, file.find(geoVDBCacheDirectory())) << file;
    std::vector<std::string> names;
    std::string error;
    ASSERT_TRUE(geoVDBFileGridNames(file, &names, &error)) << error;
    EXPECT_EQ(std::vector<std::string> { "density" }, names);
    GeoVDBGridBaseConstPtr grid;
    ASSERT_TRUE(geoReadVDBGrid(file, "density", &grid, &error)) << error;
    const openvdb::FloatGrid::ConstPtr density = openvdb::GridBase::constGrid<openvdb::FloatGrid>(grid);
    ASSERT_TRUE(density != nullptr);
    EXPECT_EQ(1.f, density->tree().getValue(openvdb::Coord(0, 0, 0)));

    // The store letting the grid go leaves the file the filter handed out.
    VdbMapStore::instance().clear();
    PXR_NS::HdMaterialNetwork2 again = makeMapNetwork(uri);
    EXPECT_EQ(file, filteredTexture(filter, &again).GetResolvedPath());
}

TEST_F(USDMaterialBuilderVdbMapTest, AnUpstreamEditGivesANewUriAndFile)
{
    writeDensity(path("first.vdb"), "density", 1.f);
    writeDensity(path("second.vdb"), "density", 2.f);
    readFile(path("first.vdb"));
    buildNetwork();
    const LiveTextureSceneIndex::MaterialFilter filter = LiveTextureSceneIndex::makeMaterialFilter();

    ScenePayload first;
    const std::string firstUri = input(evaluateMap(&first), "texture");
    PXR_NS::HdMaterialNetwork2 firstNetwork = makeMapNetwork(firstUri);
    const std::string firstFile = filteredTexture(filter, &firstNetwork).GetResolvedPath();
    ASSERT_FALSE(firstFile.empty());

    readFile(path("second.vdb"));
    ScenePayload second;
    const std::string secondUri = input(evaluateMap(&second), "texture");
    EXPECT_EQ(0u, secondUri.find(uriPrefix("density"))) << secondUri;
    EXPECT_NE(firstUri, secondUri);
    PXR_NS::HdMaterialNetwork2 secondNetwork = makeMapNetwork(secondUri);
    const std::string secondFile = filteredTexture(filter, &secondNetwork).GetResolvedPath();
    ASSERT_FALSE(secondFile.empty());
    EXPECT_NE(firstFile, secondFile);

    GeoVDBGridBaseConstPtr grid;
    std::string error;
    ASSERT_TRUE(geoReadVDBGrid(secondFile, "density", &grid, &error)) << error;
    const openvdb::FloatGrid::ConstPtr density = openvdb::GridBase::constGrid<openvdb::FloatGrid>(grid);
    ASSERT_TRUE(density != nullptr);
    EXPECT_EQ(2.f, density->tree().getValue(openvdb::Coord(0, 0, 0)));
}

TEST_F(USDMaterialBuilderVdbMapTest, AGridTheGeometryLacksWarnsAndTheMapReadsItsDefault)
{
    writeDensity(path("smoke.vdb"), "density", 1.f);
    readFile(path("smoke.vdb"));
    buildNetwork();
    setGridName("temperature");

    ScenePayload payload;
    const PXR_NS::UsdShadeShader shader = evaluateMap(&payload);
    const std::string uri = input(shader, "texture");
    EXPECT_EQ(uriPrefix("temperature") + "0000000000000000", uri);
    EXPECT_EQ("temperature", input(shader, "grid_name"));
    EXPECT_NE(std::string::npos, warning().find("no grid named temperature")) << warning();

    PXR_NS::HdMaterialNetwork2 network = makeMapNetwork(uri);
    const LiveTextureSceneIndex::MaterialFilter filter = LiveTextureSceneIndex::makeMaterialFilter();
    PXR_NS::HdMaterialNetwork2Interface interface(PXR_NS::SdfPath("/Material"), &network);
    filter(&interface);
    EXPECT_TRUE(network.nodes.find(PXR_NS::SdfPath(kMapNode)) == network.nodes.end());
    const PXR_NS::HdMaterialNode2& surface = network.nodes.at(PXR_NS::SdfPath(kSurfaceNode));
    EXPECT_TRUE(surface.inputConnections.find(PXR_NS::TfToken("albedo")) == surface.inputConnections.end());
    const std::map<PXR_NS::TfToken, PXR_NS::VtValue>::const_iterator albedo = surface.parameters.find(PXR_NS::TfToken("albedo"));
    ASSERT_TRUE(albedo != surface.parameters.end());
    ASSERT_TRUE(albedo->second.IsHolding<PXR_NS::GfVec3f>());
    EXPECT_EQ(PXR_NS::GfVec3f(0.25f, 0.5f, 0.75f), albedo->second.UncheckedGet<PXR_NS::GfVec3f>());
}

// A float input left at its default reads the first channel of the map's default.
TEST_F(USDMaterialBuilderVdbMapTest, AMissingMapFeedingAScalarInputGivesItTheDefaultsFirstChannel)
{
    writeDensity(path("smoke.vdb"), "density", 1.f);
    readFile(path("smoke.vdb"));
    buildNetwork();

    const std::string uri = uriPrefix("temperature") + "0000000000000000";
    PXR_NS::HdMaterialNetwork2 network = makeMapNetwork(uri, "roughness");
    const LiveTextureSceneIndex::MaterialFilter filter = LiveTextureSceneIndex::makeMaterialFilter();
    PXR_NS::HdMaterialNetwork2Interface interface(PXR_NS::SdfPath("/Material"), &network);
    filter(&interface);
    EXPECT_TRUE(network.nodes.find(PXR_NS::SdfPath(kMapNode)) == network.nodes.end());
    const PXR_NS::HdMaterialNode2& surface = network.nodes.at(PXR_NS::SdfPath(kSurfaceNode));
    const std::map<PXR_NS::TfToken, PXR_NS::VtValue>::const_iterator roughness = surface.parameters.find(PXR_NS::TfToken("roughness"));
    ASSERT_TRUE(roughness != surface.parameters.end());
    ASSERT_TRUE(roughness->second.IsHolding<float>()) << roughness->second.GetTypeName();
    EXPECT_EQ(0.25f, roughness->second.UncheckedGet<float>());
}

// Hashing a grid reads every voxel and the store's grids can be large: only the grid a port names
// is versioned and stored.
TEST_F(USDMaterialBuilderVdbMapTest, OnlyTheGridAPortNamesIsStored)
{
    writeGrids(path("fire.vdb"), { "density", "temperature", "velocity" });
    readFile(path("fire.vdb"));
    buildNetwork();
    setGridName("temperature");

    ScenePayload payload;
    const std::string uri = input(evaluateMap(&payload), "texture");
    ASSERT_EQ(0u, uri.find(uriPrefix("temperature"))) << uri;
    EXPECT_NE(uriPrefix("temperature") + "0000000000000000", uri);
    EXPECT_EQ(std::vector<std::string> { uri }, VdbMapStore::instance().heldUris());
}

// A grid the store holds goes once nothing that names it keeps it.
TEST_F(USDMaterialBuilderVdbMapTest, AGridNothingKeepsLeavesTheStore)
{
    const std::string uri = VdbMapStore::makeUri("Read1", "density", 1);
    {
        geoInitializeOpenVDB();
        openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
        const GeoVDBGridConstPtr held = std::make_shared<const GeoVDBGrid>(grid);
        VdbMapStore::instance().insert(uri, held, "density");
        GeoVDBGridConstPtr found;
        std::string name;
        EXPECT_TRUE(VdbMapStore::instance().find(uri, &found, &name));
        EXPECT_EQ("density", name);
    }
    GeoVDBGridConstPtr found;
    std::string name;
    EXPECT_FALSE(VdbMapStore::instance().find(uri, &found, &name));
    EXPECT_TRUE(VdbMapStore::instance().heldUris().empty());
}

// The upstream node's own caches may keep the grid, so what is checked is that the builder lets
// go of its reference.
TEST_F(USDMaterialBuilderVdbMapTest, ABuilderReleasesItsGridsOnDisconnectDisableAndDelete)
{
    writeDensity(path("smoke.vdb"), "density", 1.f);
    readFile(path("smoke.vdb"));
    buildNetwork();

    GeoVDBGridConstPtr grid = evaluateHeldGrid();
    ASSERT_TRUE(grid != nullptr);
    long held = grid.use_count();
    EXPECT_EQ(0, _builder->disconnectInput(0));
    EXPECT_EQ(held - 1, grid.use_count());

    ASSERT_TRUE(_builder->connectInput(_read, 0));
    grid = evaluateHeldGrid();
    ASSERT_TRUE(grid != nullptr);
    held = grid.use_count();
    _builder->setNodeDisabled(true);
    EXPECT_EQ(held - 1, grid.use_count());

    _builder->setNodeDisabled(false);
    grid = evaluateHeldGrid();
    ASSERT_TRUE(grid != nullptr);
    held = grid.use_count();
    _builder->deactivate(NodesList(), true, false, true, false);
    EXPECT_EQ(held - 1, grid.use_count());
}

// An entry still held keeps serving the grid first stored under its URI.
TEST_F(USDMaterialBuilderVdbMapTest, InsertingUnderAHeldUriKeepsTheHeldGrid)
{
    const std::string uri = VdbMapStore::makeUri("Read1", "density", 1);
    geoInitializeOpenVDB();
    const GeoVDBGridConstPtr first = std::make_shared<const GeoVDBGrid>(openvdb::FloatGrid::create(0.f));
    const GeoVDBGridConstPtr second = std::make_shared<const GeoVDBGrid>(openvdb::FloatGrid::create(0.f));
    EXPECT_TRUE(VdbMapStore::instance().insert(uri, first, "density") == first);
    EXPECT_TRUE(VdbMapStore::instance().insert(uri, second, "density") == first);
    GeoVDBGridConstPtr found;
    std::string name;
    ASSERT_TRUE(VdbMapStore::instance().find(uri, &found, &name));
    EXPECT_TRUE(found == first);
}

// A '/' or a "?v=" in a node or grid name is no separator.
TEST(VdbMapStoreUri, NamesWithSeparatorsRoundTrip)
{
    const std::string uri = VdbMapStore::makeUri("Group1.Read 1", "a/b?v=1%", 0x1234);
    const std::string path = uri.substr(std::string(kVdbMapScheme "://").size());
    EXPECT_EQ(1, std::count(path.begin(), path.end(), '/')) << uri;
    EXPECT_EQ(uri.rfind("?v="), uri.find("?v=")) << uri;
    std::string node;
    std::string grid;
    U64 version = 0;
    ASSERT_TRUE(VdbMapStore::parseUri(uri, &node, &grid, &version)) << uri;
    EXPECT_EQ("Group1.Read 1", node);
    EXPECT_EQ("a/b?v=1%", grid);
    EXPECT_EQ(0x1234u, version);
    EXPECT_NE(VdbMapStore::makeUri("a", "b/c", 1), VdbMapStore::makeUri("a/b", "c", 1));
    EXPECT_FALSE(VdbMapStore::parseUri("natron://Read1/rgba", &node, &grid, &version));
}
