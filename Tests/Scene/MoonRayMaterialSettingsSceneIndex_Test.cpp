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
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/MoonRayMaterialSettings.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MOONRAYMATERIALSETTINGS_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/dataSourceMaterialNetworkInterface.h>
#include <pxr/imaging/hd/materialConnectionSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/tokens.h>
#ifdef NATRON_MOONRAYMATERIALSETTINGS_TEST_RESTORE_EMIT
#undef NATRON_MOONRAYMATERIALSETTINGS_TEST_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const SdfPath kMaterial("/Looks/Glass");

std::string
nodePath(const std::string& name)
{
    return kMaterial.AppendChild(TfToken(name)).GetString();
}

HdTokenDataSourceHandle
token(const std::string& value)
{
    return HdRetainedTypedSampledDataSource<TfToken>::New(TfToken(value));
}

HdDataSourceBaseHandle
connection(const std::string& node)
{
    return HdMaterialConnectionSchema::Builder().SetUpstreamNodePath(token(nodePath(node))).SetUpstreamNodeOutputName(token("out")).Build();
}

// A config whose keys the test can change under a retained scene index, which has no way of its own
// to edit a prim without adding it again.
class LiveConfig
    : public HdContainerDataSource {
public:
    HD_DECLARE_DATASOURCE(LiveConfig);

    TfTokenVector GetNames() override
    {
        std::lock_guard<std::mutex> lock(_values->mutex);
        TfTokenVector names;
        for (const auto& entry : _values->values) {
            names.push_back(entry.first);
        }
        return names;
    }

    HdDataSourceBaseHandle Get(const TfToken& name) override
    {
        std::lock_guard<std::mutex> lock(_values->mutex);
        const auto it = _values->values.find(name);
        if (it == _values->values.end()) {
            return HdDataSourceBaseHandle();
        }
        return HdRetainedSampledDataSource::New(it->second);
    }

    struct Values {
        std::mutex mutex;
        std::map<TfToken, VtValue> values;

        void set(const std::string& key,
                 const VtValue& value)
        {
            std::lock_guard<std::mutex> lock(mutex);
            values[TfToken(key)] = value;
        }

        void erase(const std::string& key)
        {
            std::lock_guard<std::mutex> lock(mutex);
            values.erase(TfToken(key));
        }
    };

private:
    explicit LiveConfig(std::shared_ptr<Values> values)
        : _values(std::move(values))
    {
    }

    std::shared_ptr<Values> _values;
};

struct NodeSpec {
    std::string name;
    std::string type;
    std::map<std::string, VtValue> parameters;
    std::map<std::string, std::string> inputs;
};

HdContainerDataSourceHandle
network(const std::vector<NodeSpec>& specs,
        const std::string& surface,
        const HdContainerDataSourceHandle& config)
{
    std::vector<TfToken> names;
    std::vector<HdDataSourceBaseHandle> nodes;
    for (const NodeSpec& spec : specs) {
        std::vector<TfToken> parameterNames;
        std::vector<HdDataSourceBaseHandle> parameters;
        for (const auto& parameter : spec.parameters) {
            parameterNames.emplace_back(parameter.first);
            parameters.push_back(HdMaterialNodeParameterSchema::Builder().SetValue(HdRetainedSampledDataSource::New(parameter.second)).Build());
        }
        std::vector<TfToken> inputNames;
        std::vector<HdDataSourceBaseHandle> inputs;
        for (const auto& input : spec.inputs) {
            const HdDataSourceBaseHandle upstream = connection(input.second);
            inputNames.emplace_back(input.first);
            inputs.push_back(HdRetainedSmallVectorDataSource::New(1, &upstream));
        }
        names.emplace_back(nodePath(spec.name));
        nodes.push_back(HdMaterialNodeSchema::Builder()
                            .SetParameters(HdRetainedContainerDataSource::New(parameterNames.size(), parameterNames.data(), parameters.data()))
                            .SetInputConnections(HdRetainedContainerDataSource::New(inputNames.size(), inputNames.data(), inputs.data()))
                            .SetNodeIdentifier(token(spec.type))
                            .Build());
    }
    return HdMaterialNetworkSchema::Builder()
        .SetNodes(HdRetainedContainerDataSource::New(names.size(), names.data(), nodes.data()))
        .SetTerminals(HdRetainedContainerDataSource::New(TfToken("surface"), connection(surface)))
        .SetConfig(config)
        .Build();
}

HdContainerDataSourceHandle
config(const std::map<std::string, VtValue>& values)
{
    std::vector<TfToken> names;
    std::vector<HdDataSourceBaseHandle> sources;
    for (const auto& value : values) {
        names.emplace_back(value.first);
        sources.push_back(HdRetainedSampledDataSource::New(value.second));
    }
    return HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data());
}

void
addMaterial(const HdRetainedSceneIndexRefPtr& scene,
            const std::string& context,
            const HdContainerDataSourceHandle& materialNetwork)
{
    const TfToken name(context);
    const HdDataSourceBaseHandle value = materialNetwork;
    const HdContainerDataSourceHandle prim = HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->material,
                                                                                HdMaterialSchema::BuildRetained(1, &name, &value));
    scene->AddPrims({ { kMaterial, HdPrimTypeTokens->material, prim } });
}

HdContainerDataSourceHandle
networkOf(const HdSceneIndexBaseRefPtr& index,
          const std::string& context = "moonray")
{
    const HdSceneIndexPrim prim = index->GetPrim(kMaterial);
    if (!prim.dataSource) {
        return HdContainerDataSourceHandle();
    }
    const HdContainerDataSourceHandle material = HdContainerDataSource::Cast(prim.dataSource->Get(HdMaterialSchemaTokens->material));
    return material ? HdContainerDataSource::Cast(material->Get(TfToken(context))) : HdContainerDataSourceHandle();
}

// What the filtered network holds on one node, read back the way a render delegate reads it.
struct NodeRead {
    bool found = false;
    std::string type;
    std::set<std::string> parameters;
    std::map<std::string, VtValue> values;
};

NodeRead
readNode(const HdContainerDataSourceHandle& filtered,
         const std::string& nodeName)
{
    NodeRead result;
    if (!filtered) {
        return result;
    }
    HdDataSourceMaterialNetworkInterface read(kMaterial, filtered, HdContainerDataSourceHandle());
    const TfToken node(nodeName);
    const TfTokenVector nodes = read.GetNodeNames();
    if (std::find(nodes.begin(), nodes.end(), node) == nodes.end()) {
        return result;
    }
    result.found = true;
    result.type = read.GetNodeType(node).GetString();
    for (const TfToken& parameter : read.GetAuthoredNodeParameterNames(node)) {
        result.parameters.insert(parameter.GetString());
        result.values[parameter.GetString()] = read.GetNodeParameterValue(node, parameter);
    }
    return result;
}

VtValue
valueOf(const NodeRead& read,
        const std::string& parameter)
{
    const auto it = read.values.find(parameter);
    return it == read.values.end() ? VtValue() : it->second;
}

std::string
surfaceNodeOf(const HdContainerDataSourceHandle& filtered)
{
    if (!filtered) {
        return std::string();
    }
    HdDataSourceMaterialNetworkInterface read(kMaterial, filtered, HdContainerDataSourceHandle());
    const HdMaterialNetworkInterface::InputConnectionResult surface = read.GetTerminalConnection(TfToken("surface"));
    return surface.first ? surface.second.upstreamNodeName.GetString() : std::string();
}

class DirtyRecorder
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& /*entries*/) override
    {
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& /*entries*/) override
    {
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& entry : entries) {
            if (entry.primPath == kMaterial && entry.dirtyLocators.Intersects(HdMaterialSchema::GetDefaultLocator())) {
                ++materialDirties;
            }
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    int materialDirties = 0;
};

} // namespace

TEST(MoonRayMaterialSettings, NativeBaseMaterialTakesTheSettingOverItsOwnValue)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const NodeSpec base { "Base", "DwaBaseMaterial", { { "casts_caustics", VtValue(false) }, { "specular", VtValue(0.5f) } }, {} };
    addMaterial(scene, "moonray", network({ base }, "Base", config({ { "moonray:casts_caustics", VtValue(true) }, { "moonray:priority", VtValue(3) } })));
    const HdSceneIndexBaseRefPtr filter = MoonRayMaterialSettings::New(scene);

    const NodeRead read = readNode(networkOf(filter), nodePath("Base"));

    ASSERT_TRUE(read.found);
    ASSERT_EQ(1u, read.values.count("casts_caustics"));
    ASSERT_TRUE(read.values.at("casts_caustics").IsHolding<bool>());
    EXPECT_TRUE(read.values.at("casts_caustics").UncheckedGet<bool>());
    ASSERT_EQ(1u, read.values.count("priority"));
    ASSERT_TRUE(read.values.at("priority").IsHolding<int>());
    EXPECT_EQ(3, read.values.at("priority").UncheckedGet<int>());
    ASSERT_EQ(1u, read.values.count("specular"));
    EXPECT_EQ(VtValue(0.5f), read.values.at("specular"));
}

TEST(MoonRayMaterialSettings, TranslatedOpenPbrMaterialTakesTheSetting)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const NodeSpec surface { "Surface", "ND_open_pbr_surface_surfaceshader", { { "base_weight", VtValue(0.8f) } }, {} };
    addMaterial(scene, "mtlx", network({ surface }, "Surface", config({ { "moonray:casts_caustics", VtValue(true) } })));
    // The geometric nodes the surface's default inputs connect to, which a backend must map.
    const std::set<std::string> shaderClasses = { "ND_normal_vector3", "ND_tangent_vector3", "ND_bitangent_vector3", "ND_position_vector3", "ND_texcoord_vector2" };
    const MtlxSceneIndexRefPtr translated = MtlxSceneIndex::New(scene, mtlxMoonRayBackend(shaderClasses), nullptr);
    const HdSceneIndexBaseRefPtr filter = MoonRayMaterialSettings::New(translated);

    const HdContainerDataSourceHandle filtered = networkOf(filter, kMtlxMoonRayContext);
    const std::string material = surfaceNodeOf(filtered);
    ASSERT_FALSE(material.empty());
    const NodeRead read = readNode(filtered, material);

    const std::vector<MtlxMaterialReport> reports = translated->reports();
    ASSERT_EQ(1u, reports.size());
    EXPECT_TRUE(reports[0].untranslatable.empty());
    ASSERT_TRUE(read.found);
    EXPECT_EQ(std::string(kMtlxMoonRayMaterial), read.type);
    ASSERT_EQ(1u, read.values.count("casts_caustics"));
    ASSERT_TRUE(read.values.at("casts_caustics").IsHolding<bool>());
    EXPECT_TRUE(read.values.at("casts_caustics").UncheckedGet<bool>());
}

TEST(MoonRayMaterialSettings, OtherConfigKeysAreNotCopied)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const NodeSpec base { "Base", "DwaBaseMaterial", {}, {} };
    addMaterial(scene, "moonray", network({ base }, "Base", config({ { "cycles:displacement_method", VtValue(TfToken("true")) }, { "cycles:pass_id", VtValue(4) }, { "moonray:casts_caustics", VtValue(true) } })));
    const HdSceneIndexBaseRefPtr filter = MoonRayMaterialSettings::New(scene);

    const NodeRead read = readNode(networkOf(filter), nodePath("Base"));

    ASSERT_TRUE(read.found);
    EXPECT_EQ(std::set<std::string>({ "casts_caustics" }), read.parameters);
}

TEST(MoonRayMaterialSettings, RemovedConfigKeyRemovesTheParameter)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const std::shared_ptr<LiveConfig::Values> values = std::make_shared<LiveConfig::Values>();
    values->set("moonray:casts_caustics", VtValue(true));
    values->set("moonray:label", VtValue(std::string("glass")));
    const NodeSpec base { "Base", "DwaBaseMaterial", { { "label", VtValue(std::string("authored")) } }, {} };
    addMaterial(scene, "moonray", network({ base }, "Base", LiveConfig::New(values)));
    const HdSceneIndexBaseRefPtr filter = MoonRayMaterialSettings::New(scene);
    DirtyRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    NodeRead read = readNode(networkOf(filter), nodePath("Base"));
    ASSERT_TRUE(read.found);
    EXPECT_EQ(1u, read.parameters.count("casts_caustics"));
    EXPECT_EQ(VtValue(std::string("glass")), valueOf(read, "label"));

    values->erase("moonray:casts_caustics");
    values->erase("moonray:label");
    HdSceneIndexObserver::DirtiedPrimEntries entries;
    entries.emplace_back(kMaterial, HdDataSourceLocatorSet { HdMaterialSchema::GetDefaultLocator() });
    scene->DirtyPrims(entries);

    EXPECT_EQ(1, recorder.materialDirties);
    read = readNode(networkOf(filter), nodePath("Base"));
    ASSERT_TRUE(read.found);
    EXPECT_EQ(0u, read.parameters.count("casts_caustics"));
    EXPECT_EQ(VtValue(std::string("authored")), valueOf(read, "label"));

    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

TEST(MoonRayMaterialSettings, LayerMaterialPassesTheSettingToItsBases)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const NodeSpec layer { "Layer", "DwaLayerMaterial", {}, { { "material_A", "BaseA" }, { "material_B", "BaseB" } } };
    const NodeSpec baseA { "BaseA", "DwaBaseMaterial", {}, {} };
    const NodeSpec baseB { "BaseB", "DwaBaseMaterial", { { "casts_caustics", VtValue(false) } }, {} };
    addMaterial(scene, "moonray", network({ layer, baseA, baseB }, "Layer", config({ { "moonray:casts_caustics", VtValue(true) }, { "moonray:priority", VtValue(2) } })));
    const HdSceneIndexBaseRefPtr filter = MoonRayMaterialSettings::New(scene);
    const HdContainerDataSourceHandle filtered = networkOf(filter);

    const NodeRead readLayer = readNode(filtered, nodePath("Layer"));
    ASSERT_TRUE(readLayer.found);
    EXPECT_EQ(0u, readLayer.parameters.count("casts_caustics"));
    // The layer has priority itself, and the material bound to the hit is the one MoonRay reads it from.
    EXPECT_EQ(VtValue(2), valueOf(readLayer, "priority"));
    for (const char* name : { "BaseA", "BaseB" }) {
        const NodeRead readBase = readNode(filtered, nodePath(name));
        ASSERT_TRUE(readBase.found) << name;
        EXPECT_EQ(VtValue(true), valueOf(readBase, "casts_caustics")) << name;
        EXPECT_EQ(0u, readBase.parameters.count("priority")) << name;
    }
}

TEST(MoonRayMaterialSettings, NestedLayeringReachesEveryBase)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const NodeSpec twoSided { "TwoSided", "DwaTwoSidedMaterial", {}, { { "front_material", "Mix" }, { "back_material", "Back" } } };
    const NodeSpec mix { "Mix", "DwaMixMaterial", {}, { { "material0", "Metal" }, { "material1", "Base" } } };
    const NodeSpec metal { "Metal", "DwaMetalMaterial", {}, {} };
    const NodeSpec base { "Base", "DwaBaseMaterial", {}, {} };
    const NodeSpec back { "Back", "DwaBaseMaterial", {}, {} };
    addMaterial(scene, "moonray", network({ twoSided, mix, metal, base, back }, "TwoSided", config({ { "moonray:casts_caustics", VtValue(true) } })));
    const HdSceneIndexBaseRefPtr filter = MoonRayMaterialSettings::New(scene);
    const HdContainerDataSourceHandle filtered = networkOf(filter);

    for (const char* name : { "TwoSided", "Mix" }) {
        const NodeRead read = readNode(filtered, nodePath(name));
        ASSERT_TRUE(read.found) << name;
        EXPECT_EQ(0u, read.parameters.count("casts_caustics")) << name;
    }
    for (const char* name : { "Metal", "Base", "Back" }) {
        const NodeRead read = readNode(filtered, nodePath(name));
        ASSERT_TRUE(read.found) << name;
        EXPECT_EQ(VtValue(true), valueOf(read, "casts_caustics")) << name;
    }
}

TEST(MoonRayMaterialSettings, ClassWithoutTheAttributeOrMaterialInputsKeepsTheParameter)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const NodeSpec emissive { "Emissive", "DwaEmissiveMaterial", {}, {} };
    addMaterial(scene, "moonray", network({ emissive }, "Emissive", config({ { "moonray:casts_caustics", VtValue(true) } })));
    const HdSceneIndexBaseRefPtr filter = MoonRayMaterialSettings::New(scene);

    const NodeRead read = readNode(networkOf(filter), nodePath("Emissive"));

    ASSERT_TRUE(read.found);
    EXPECT_EQ(VtValue(true), valueOf(read, "casts_caustics"));
}

TEST(MoonRayMaterialSettings, HoldoutWrapsTheSurfaceInARaySwitch)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const NodeSpec base { "Base", "DwaBaseMaterial", {}, {} };
    addMaterial(scene, "moonray", network({ base }, "Base", config({ { "moonray:holdout", VtValue(true) }, { "moonray:casts_caustics", VtValue(true) }, { "moonray:priority", VtValue(3) } })));
    const HdSceneIndexBaseRefPtr filter = MoonRayMaterialSettings::New(scene);
    const HdContainerDataSourceHandle filtered = networkOf(filter);

    const std::string switchName = surfaceNodeOf(filtered);
    ASSERT_NE(nodePath("Base"), switchName);
    const NodeRead readSwitch = readNode(filtered, switchName);
    ASSERT_TRUE(readSwitch.found);
    EXPECT_EQ("RaySwitchMaterial", readSwitch.type);
    EXPECT_EQ(VtValue(true), valueOf(readSwitch, "cutout_camera_rays"));
    EXPECT_EQ(0u, readSwitch.parameters.count("holdout"));
    // The material bound to the hit is the switch, so it keeps priority; the rest reaches the original surface.
    EXPECT_EQ(VtValue(3), valueOf(readSwitch, "priority"));
    EXPECT_EQ(0u, readSwitch.parameters.count("casts_caustics"));

    HdDataSourceMaterialNetworkInterface read(kMaterial, filtered, HdContainerDataSourceHandle());
    const HdMaterialNetworkInterface::InputConnectionVector inputs = read.GetNodeInputConnection(TfToken(switchName), TfToken("default_material"));
    ASSERT_EQ(1u, inputs.size());
    EXPECT_EQ(nodePath("Base"), inputs[0].upstreamNodeName.GetString());

    const NodeRead readBase = readNode(filtered, nodePath("Base"));
    ASSERT_TRUE(readBase.found);
    EXPECT_EQ(0u, readBase.parameters.count("holdout"));
    EXPECT_EQ(VtValue(true), valueOf(readBase, "casts_caustics"));
}

TEST(MoonRayMaterialSettings, HoldoutOffLeavesTheSurface)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const NodeSpec base { "Base", "DwaBaseMaterial", {}, {} };
    addMaterial(scene, "moonray", network({ base }, "Base", config({ { "moonray:holdout", VtValue(false) } })));
    const HdSceneIndexBaseRefPtr filter = MoonRayMaterialSettings::New(scene);
    const HdContainerDataSourceHandle filtered = networkOf(filter);

    EXPECT_EQ(nodePath("Base"), surfaceNodeOf(filtered));
    const NodeRead readBase = readNode(filtered, nodePath("Base"));
    ASSERT_TRUE(readBase.found);
    EXPECT_EQ(0u, readBase.parameters.count("holdout"));
    HdDataSourceMaterialNetworkInterface read(kMaterial, filtered, HdContainerDataSourceHandle());
    EXPECT_EQ(1u, read.GetNodeNames().size());
}
