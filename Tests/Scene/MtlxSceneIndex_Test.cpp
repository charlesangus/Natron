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
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxColour.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxDiagnostics.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXSCENEINDEX_TEST_RESTORE_EMIT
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
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#ifdef NATRON_MTLXSCENEINDEX_TEST_RESTORE_EMIT
#undef NATRON_MTLXSCENEINDEX_TEST_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const char* const kContext = "natron_test";

const SdfPath kA("/Looks/A");
const SdfPath kB("/Looks/B");
const SdfPath kOther("/Other/C");

std::shared_ptr<const MtlxBackend>
testBackend()
{
    std::shared_ptr<MtlxBackend> backend = std::make_shared<MtlxBackend>(kContext);
    MtlxNodeMapping surface;
    surface.target = "test_surface";
    surface.direct = true;
    backend->map("ND_standard_surface_surfaceshader", surface);
    // The surface's default geometric properties are read through these nodes, which a backend must map.
    for (const char* geometry : { "ND_normal_vector3", "ND_tangent_vector3" }) {
        MtlxNodeMapping node;
        node.target = geometry;
        backend->map(geometry, node);
    }
    backend->setTerminal(MtlxTerminal::Surface, "surface");

    MtlxNetwork fallback;
    MtlxNode flat;
    flat.nodeDef = "test_flat";
    flat.parameters["colour"] = MtlxParameter { VtValue(MtlxBackend::fallbackColour()), "color3", std::string() };
    fallback.nodes["Fallback"] = flat;
    fallback.terminals["surface"] = MtlxConnection { "Fallback", "out" };
    backend->setFallback(fallback);
    return backend;
}

// A parameter value the test can change under a retained scene index, which has no way of its own
// to edit a prim without adding it again.
class LiveFloat
    : public HdSampledDataSource {
public:
    HD_DECLARE_DATASOURCE(LiveFloat);

    VtValue GetValue(Time /*shutterOffset*/) override
    {
        return VtValue(_value->load());
    }

    bool GetContributingSampleTimesForInterval(Time /*startTime*/, Time /*endTime*/, std::vector<Time>* /*outSampleTimes*/) override
    {
        return false;
    }

private:
    explicit LiveFloat(std::shared_ptr<std::atomic<float>> value)
        : _value(std::move(value))
    {
    }

    std::shared_ptr<std::atomic<float>> _value;
};

HdTokenDataSourceHandle
token(const std::string& value)
{
    return HdRetainedTypedSampledDataSource<TfToken>::New(TfToken(value));
}

HdSampledDataSourceHandle
constant(float value)
{
    return HdRetainedTypedSampledDataSource<float>::New(value);
}

HdDataSourceBaseHandle
connection(const std::string& node)
{
    return HdMaterialConnectionSchema::Builder().SetUpstreamNodePath(token(node)).SetUpstreamNodeOutputName(token("out")).Build();
}

std::string
surfacePath(const SdfPath& material)
{
    return material.AppendChild(TfToken("Surface")).GetString();
}

// A standard_surface with base authored, and optionally an upstream node no library defines
// connected to its specular_roughness.
HdContainerDataSourceHandle
mtlxNetwork(const SdfPath& material,
            const HdSampledDataSourceHandle& base,
            bool missingUpstream = false,
            const char* upstreamNodeDef = "ND_natron_missing_float")
{
    std::vector<TfToken> names;
    std::vector<HdDataSourceBaseHandle> nodes;

    HdContainerDataSourceHandle connections = HdRetainedContainerDataSource::New();
    if (missingUpstream) {
        const std::string missing = material.AppendChild(TfToken("Missing")).GetString();
        const HdDataSourceBaseHandle upstream = connection(missing);
        connections = HdRetainedContainerDataSource::New(TfToken("specular_roughness"), HdRetainedSmallVectorDataSource::New(1, &upstream));
        names.push_back(TfToken(missing));
        nodes.push_back(HdMaterialNodeSchema::Builder()
                            .SetParameters(HdRetainedContainerDataSource::New())
                            .SetInputConnections(HdRetainedContainerDataSource::New())
                            .SetNodeIdentifier(token(upstreamNodeDef))
                            .Build());
    }
    const HdDataSourceBaseHandle baseParameter = HdMaterialNodeParameterSchema::Builder().SetValue(base).Build();
    names.push_back(TfToken(surfacePath(material)));
    nodes.push_back(HdMaterialNodeSchema::Builder()
                        .SetParameters(HdRetainedContainerDataSource::New(TfToken("base"), baseParameter))
                        .SetInputConnections(connections)
                        .SetNodeIdentifier(token("ND_standard_surface_surfaceshader"))
                        .Build());

    return HdMaterialNetworkSchema::Builder()
        .SetNodes(HdRetainedContainerDataSource::New(names.size(), names.data(), nodes.data()))
        .SetTerminals(HdRetainedContainerDataSource::New(TfToken("surface"), connection(surfacePath(material))))
        .Build();
}

HdContainerDataSourceHandle
materialPrim(const std::vector<std::pair<TfToken, HdContainerDataSourceHandle>>& contexts)
{
    std::vector<TfToken> names;
    std::vector<HdDataSourceBaseHandle> values;
    for (const auto& context : contexts) {
        names.push_back(context.first);
        values.push_back(context.second);
    }
    return HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->material,
                                              HdMaterialSchema::BuildRetained(names.size(), names.data(), values.data()));
}

HdContainerDataSourceHandle
mtlxMaterial(const SdfPath& material,
             const HdSampledDataSourceHandle& base,
             bool missingUpstream = false)
{
    return materialPrim({ { TfToken("mtlx"), mtlxNetwork(material, base, missingUpstream) } });
}

void
addMaterial(const HdRetainedSceneIndexRefPtr& scene,
            const SdfPath& path,
            const HdContainerDataSourceHandle& prim)
{
    scene->AddPrims({ { path, HdPrimTypeTokens->material, prim } });
}

HdContainerDataSourceHandle
materialOf(const HdSceneIndexBaseRefPtr& index,
           const SdfPath& path)
{
    const HdSceneIndexPrim prim = index->GetPrim(path);
    if (!prim.dataSource) {
        return HdContainerDataSourceHandle();
    }
    return HdContainerDataSource::Cast(prim.dataSource->Get(HdMaterialSchemaTokens->material));
}

HdContainerDataSourceHandle
networkOf(const HdSceneIndexBaseRefPtr& index,
          const SdfPath& path,
          const std::string& context = kContext)
{
    const HdContainerDataSourceHandle material = materialOf(index, path);
    return material ? HdContainerDataSource::Cast(material->Get(TfToken(context))) : HdContainerDataSourceHandle();
}

bool
namesHave(const HdContainerDataSourceHandle& container,
          const std::string& name)
{
    const TfTokenVector names = container->GetNames();
    return std::count(names.begin(), names.end(), TfToken(name)) == 1;
}

std::string
describe(const SdfPath& path,
         const HdContainerDataSourceHandle& network)
{
    if (!network) {
        return "<none>";
    }
    HdDataSourceMaterialNetworkInterface read(path, network, HdContainerDataSourceHandle());
    std::ostringstream out;
    for (const TfToken& terminal : read.GetTerminalNames()) {
        const HdMaterialNetworkInterface::InputConnectionResult upstream = read.GetTerminalConnection(terminal);
        out << "terminal " << terminal << " <- " << upstream.second.upstreamNodeName << '.' << upstream.second.upstreamOutputName << '\n';
    }
    TfTokenVector nodes = read.GetNodeNames();
    std::sort(nodes.begin(), nodes.end());
    for (const TfToken& node : nodes) {
        out << node << ' ' << read.GetNodeType(node) << '\n';
        TfTokenVector parameters = read.GetAuthoredNodeParameterNames(node);
        std::sort(parameters.begin(), parameters.end());
        for (const TfToken& parameter : parameters) {
            out << "  " << parameter << " = " << read.GetNodeParameterValue(node, parameter) << '\n';
        }
        TfTokenVector inputs = read.GetNodeInputConnectionNames(node);
        std::sort(inputs.begin(), inputs.end());
        for (const TfToken& input : inputs) {
            for (const HdMaterialNetworkInterface::InputConnection& c : read.GetNodeInputConnection(node, input)) {
                out << "  " << input << " <- " << c.upstreamNodeName << '.' << c.upstreamOutputName << '\n';
            }
        }
    }
    return out.str();
}

// The node the surface terminal reads, its type and its base parameter.
struct Surface {
    std::string type;
    VtValue base;
};

Surface
surfaceOf(const SdfPath& path,
          const HdContainerDataSourceHandle& network)
{
    Surface result;
    if (!network) {
        return result;
    }
    HdDataSourceMaterialNetworkInterface read(path, network, HdContainerDataSourceHandle());
    const HdMaterialNetworkInterface::InputConnectionResult terminal = read.GetTerminalConnection(TfToken("surface"));
    if (!terminal.first) {
        return result;
    }
    result.type = read.GetNodeType(terminal.second.upstreamNodeName).GetString();
    result.base = read.GetNodeParameterValue(terminal.second.upstreamNodeName, TfToken("base"));
    return result;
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
            dirtied.emplace_back(entry.primPath, entry.dirtyLocators);
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    bool dirtiedOn(const SdfPath& path,
                   const HdDataSourceLocator& locator) const
    {
        for (const auto& entry : dirtied) {
            if (entry.first == path && entry.second.Contains(locator)) {
                return true;
            }
        }
        return false;
    }

    std::vector<std::pair<SdfPath, HdDataSourceLocatorSet>> dirtied;
};

class RecordingSink
    : public MtlxDiagnosticsSink {
public:
    void translated(const MtlxMaterialReport& report) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        reports[report.material] = report;
    }

    void removed(const SdfPath& material) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        removedMaterials.push_back(material);
    }

    std::mutex mutex;
    std::map<SdfPath, MtlxMaterialReport> reports;
    std::vector<SdfPath> removedMaterials;
};

HdDataSourceLocator
contextLocator()
{
    return HdMaterialSchema::GetDefaultLocator().Append(TfToken(kContext));
}

HdDataSourceLocator
baseLocator(const SdfPath& material)
{
    return HdMaterialSchema::GetDefaultLocator()
        .Append(TfToken("mtlx"))
        .Append(TfToken("nodes"))
        .Append(TfToken(surfacePath(material)))
        .Append(TfToken("parameters"))
        .Append(TfToken("base"));
}

void
dirty(const HdRetainedSceneIndexRefPtr& scene,
      const SdfPath& path,
      const HdDataSourceLocatorSet& locators)
{
    HdSceneIndexObserver::DirtiedPrimEntries entries;
    entries.emplace_back(path, locators);
    scene->DirtyPrims(entries);
}

void
remove(const HdRetainedSceneIndexRefPtr& scene,
       const SdfPath& path)
{
    HdSceneIndexObserver::RemovedPrimEntries entries;
    entries.emplace_back(path);
    scene->RemovePrims(entries);
}

OCIO_NAMESPACE::ConstConfigRcPtr
builtinConfig()
{
    return OCIO_NAMESPACE::Config::CreateFromFile("ocio://cg-config-latest");
}

} // namespace

TEST(MtlxSceneIndex, TranslatesMtlxIntoBackendContext)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const HdContainerDataSourceHandle prim = mtlxMaterial(kA, constant(0.25f));
    addMaterial(scene, kA, prim);
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);

    const HdContainerDataSourceHandle material = materialOf(index, kA);
    ASSERT_TRUE(material != nullptr);
    EXPECT_TRUE(namesHave(material, kContext));
    EXPECT_TRUE(namesHave(material, "mtlx"));

    const HdContainerDataSourceHandle network = networkOf(index, kA);
    const Surface surface = surfaceOf(kA, network);
    EXPECT_EQ("test_surface", surface.type) << describe(kA, network);
    ASSERT_TRUE(surface.base.IsHolding<float>()) << describe(kA, network);
    EXPECT_EQ(0.25f, surface.base.UncheckedGet<float>());
    EXPECT_EQ(1u, index->translationCount());

    const HdContainerDataSourceHandle inputMaterial = HdContainerDataSource::Cast(prim->Get(HdMaterialSchemaTokens->material));
    EXPECT_TRUE(material->Get(TfToken("mtlx")) == inputMaterial->Get(TfToken("mtlx")));

    const std::vector<MtlxMaterialReport> reports = index->reports();
    ASSERT_EQ(1u, reports.size());
    EXPECT_EQ(kA, reports.front().material);
    EXPECT_TRUE(reports.front().untranslatable.empty());
}

namespace {

// Names the way usdImaging authors them: relative to the material, nested ones with a slash.
HdContainerDataSourceHandle
relativeNetwork(bool missingUpstream)
{
    const auto node = [](const char* type, const HdContainerDataSourceHandle& connections) {
        return HdMaterialNodeSchema::Builder()
            .SetParameters(HdRetainedContainerDataSource::New())
            .SetInputConnections(connections)
            .SetNodeIdentifier(token(type))
            .Build();
    };
    const HdDataSourceBaseHandle upstream = connection("NodeGraphs/Missing");
    const HdContainerDataSourceHandle connections = missingUpstream
        ? HdRetainedContainerDataSource::New(TfToken("specular_roughness"), HdRetainedSmallVectorDataSource::New(1, &upstream))
        : HdRetainedContainerDataSource::New();
    const TfToken names[] = { TfToken("Surface"), TfToken("NodeGraphs/Missing"), TfToken("NodeGraphs/Unused") };
    const HdDataSourceBaseHandle nodes[] = {
        node("ND_standard_surface_surfaceshader", connections),
        node(missingUpstream ? "ND_natron_missing_float" : "ND_normal_vector3", HdRetainedContainerDataSource::New()),
        node("ND_normal_vector3", HdRetainedContainerDataSource::New()),
    };
    return HdMaterialNetworkSchema::Builder()
        .SetNodes(HdRetainedContainerDataSource::New(3, names, nodes))
        .SetTerminals(HdRetainedContainerDataSource::New(TfToken("surface"), connection("Surface")))
        .Build();
}

// What the scene delegate emulation hands a renderer: a node per name, keyed by an absolute path,
// connections and terminals naming nodes that exist.
void
expectResolvesAsAbsoluteNodePaths(const HdContainerDataSourceHandle& network)
{
    ASSERT_TRUE(network != nullptr);
    const HdMaterialNetworkSchema schema(network);
    std::set<SdfPath> paths;
    const auto asPath = [](const TfToken& name) { return SdfPath::AbsoluteRootPath().AppendChild(name); };
    const HdMaterialNodeContainerSchema nodes = schema.GetNodes();
    ASSERT_TRUE(nodes.IsDefined());
    for (const TfToken& name : nodes.GetNames()) {
        const SdfPath path = asPath(name);
        EXPECT_TRUE(!path.IsEmpty() && path.IsAbsolutePath() && path.IsPrimPath()) << "node '" << name << "'";
        EXPECT_TRUE(paths.insert(path).second) << "duplicate node " << path;
    }
    for (const TfToken& name : nodes.GetNames()) {
        const HdMaterialNodeSchema node = nodes.Get(name);
        ASSERT_TRUE(node.IsDefined()) << "node '" << name << "' has no data";
        ASSERT_TRUE(node.GetNodeIdentifier() != nullptr) << "node '" << name << "' has no type";
        EXPECT_FALSE(node.GetNodeIdentifier()->GetTypedValue(0.f).IsEmpty()) << name;
        const HdMaterialConnectionVectorContainerSchema inputs = node.GetInputConnections();
        for (const TfToken& input : inputs.GetNames()) {
            const HdMaterialConnectionVectorSchema vector = inputs.Get(input);
            ASSERT_TRUE(vector.IsDefined()) << name << '.' << input;
            for (std::size_t i = 0; i < vector.GetNumElements(); ++i) {
                const HdMaterialConnectionSchema c = vector.GetElement(i);
                ASSERT_TRUE(c.IsDefined() && c.GetUpstreamNodePath() != nullptr);
                const SdfPath upstream = asPath(c.GetUpstreamNodePath()->GetTypedValue(0.f));
                EXPECT_EQ(1u, paths.count(upstream)) << name << '.' << input << " <- " << upstream;
            }
        }
        const HdContainerDataSourceHandle parameters = node.GetParameters().GetContainer();
        if (parameters) {
            for (const TfToken& parameter : parameters->GetNames()) {
                EXPECT_TRUE(parameters->Get(parameter) != nullptr) << name << '.' << parameter;
            }
        }
    }
    const HdMaterialConnectionContainerSchema terminals = schema.GetTerminals();
    ASSERT_TRUE(terminals.IsDefined());
    EXPECT_FALSE(terminals.GetNames().empty());
    for (const TfToken& terminal : terminals.GetNames()) {
        const HdMaterialConnectionSchema c = terminals.Get(terminal);
        ASSERT_TRUE(c.IsDefined() && c.GetUpstreamNodePath() != nullptr) << terminal;
        const SdfPath upstream = asPath(c.GetUpstreamNodePath()->GetTypedValue(0.f));
        EXPECT_EQ(1u, paths.count(upstream)) << "terminal " << terminal << " <- " << upstream;
    }
}

} // namespace

TEST(MtlxSceneIndex, TranslatedNetworkResolvesAsAbsoluteNodePaths)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, materialPrim({ { TfToken("mtlx"), relativeNetwork(false) } }));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);

    const HdContainerDataSourceHandle network = networkOf(index, kA);
    EXPECT_EQ("test_surface", surfaceOf(kA, network).type);
    expectResolvesAsAbsoluteNodePaths(network);
}

TEST(MtlxSceneIndex, FallbackNetworkResolvesAsAbsoluteNodePaths)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kB, materialPrim({ { TfToken("mtlx"), relativeNetwork(true) } }));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);

    const HdContainerDataSourceHandle network = networkOf(index, kB);
    EXPECT_EQ("test_flat", surfaceOf(kB, network).type);
    expectResolvesAsAbsoluteNodePaths(network);
}

TEST(MtlxSceneIndex, MaterialWithoutMtlxIsUntouched)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, materialPrim({ { HdMaterialSchemaTokens->universalRenderContext, mtlxNetwork(kA, constant(0.5f)) } }));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);

    const HdContainerDataSourceHandle material = materialOf(index, kA);
    ASSERT_TRUE(material != nullptr);
    EXPECT_FALSE(namesHave(material, kContext));
    EXPECT_TRUE(networkOf(index, kA) == nullptr);
    EXPECT_EQ(0u, index->translationCount());
}

TEST(MtlxSceneIndex, NativeNetworkWins)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const HdContainerDataSourceHandle native = mtlxNetwork(kA, constant(0.75f));
    addMaterial(scene, kA, materialPrim({ { TfToken(kContext), native }, { TfToken("mtlx"), mtlxNetwork(kA, constant(0.25f)) } }));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);

    const HdContainerDataSourceHandle material = materialOf(index, kA);
    ASSERT_TRUE(material != nullptr);
    EXPECT_TRUE(namesHave(material, kContext));
    EXPECT_TRUE(networkOf(index, kA) == native);
    EXPECT_EQ(0u, index->translationCount());
}

TEST(MtlxSceneIndex, UniversalContextDoesNotBlockTranslation)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, materialPrim({ { HdMaterialSchemaTokens->universalRenderContext, mtlxNetwork(kA, constant(0.75f)) }, { TfToken("mtlx"), mtlxNetwork(kA, constant(0.25f)) } }));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);

    const HdContainerDataSourceHandle network = networkOf(index, kA);
    const Surface surface = surfaceOf(kA, network);
    EXPECT_EQ("test_surface", surface.type) << describe(kA, network);
    ASSERT_TRUE(surface.base.IsHolding<float>());
    EXPECT_EQ(0.25f, surface.base.UncheckedGet<float>());
    EXPECT_EQ(1u, index->translationCount());
}

TEST(MtlxSceneIndex, UntranslatableMaterialServesFallbackAndReports)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kB, mtlxMaterial(kB, constant(0.25f), true));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);
    const std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();
    index->setDiagnosticsSink(sink);

    const HdContainerDataSourceHandle network = networkOf(index, kB);
    EXPECT_EQ("test_flat", surfaceOf(kB, network).type) << describe(kB, network);

    const std::string missing = kB.AppendChild(TfToken("Missing")).GetString();
    ASSERT_EQ(1u, sink->reports.count(kB));
    bool named = false;
    for (const MtlxUntranslatable& u : sink->reports.at(kB).untranslatable) {
        named = named || (u.node == missing && u.nodeDef == "ND_natron_missing_float");
    }
    EXPECT_TRUE(named);

    const std::vector<MtlxMaterialReport> reports = index->reports();
    ASSERT_EQ(1u, reports.size());
    EXPECT_FALSE(reports.front().untranslatable.empty());
}

namespace {

class ThrowingFallbackBackend
    : public MtlxBackend {
public:
    ThrowingFallbackBackend()
        : MtlxBackend(kContext)
    {
        setTerminal(MtlxTerminal::Surface, "surface");
    }

    MtlxNetwork fallback() const override
    {
        throw std::runtime_error("no fallback");
    }
};

} // namespace

TEST(MtlxSceneIndex, ThrowingFallbackServesNoNetworkAndReports)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kB, mtlxMaterial(kB, constant(0.25f), true));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, std::make_shared<ThrowingFallbackBackend>(), nullptr);
    const std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();
    index->setDiagnosticsSink(sink);

    EXPECT_TRUE(networkOf(index, kB) == nullptr);
    ASSERT_EQ(1u, sink->reports.count(kB));
    EXPECT_FALSE(sink->reports.at(kB).untranslatable.empty());
}

namespace {

// The test backend, with the surface's base input marked as one it only approximates.
std::shared_ptr<const MtlxBackend>
approximatingBackend()
{
    std::shared_ptr<MtlxBackend> backend = std::const_pointer_cast<MtlxBackend>(testBackend());
    MtlxNodeMapping surface;
    surface.target = "test_surface";
    surface.direct = true;
    surface.inputs["base"].approximate = true;
    backend->map("ND_standard_surface_surfaceshader", surface);
    return backend;
}

} // namespace

TEST(MtlxDiagnostics, UntranslatableMaterialGivesOneWarningLine)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, mtlxMaterial(kA, constant(0.25f)));
    addMaterial(scene, kB, mtlxMaterial(kB, constant(0.25f), true));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);
    const std::shared_ptr<MtlxDiagnostics> diagnostics = std::make_shared<MtlxDiagnostics>();
    index->setDiagnosticsSink(diagnostics);

    (void)networkOf(index, kA);
    (void)networkOf(index, kB);

    const std::vector<MtlxMaterialReport> reports = diagnostics->reports();
    ASSERT_EQ(1u, reports.size());
    EXPECT_EQ(kB, reports.front().material);
    const std::string warning = DelegateSupport::mtlxWarningText(reports, "Test");
    EXPECT_EQ(std::string::npos, warning.find('\n')) << warning;
    EXPECT_EQ(0u, warning.find("Test cannot translate MaterialX node ND_natron_missing_float")) << warning;
    EXPECT_NE(std::string::npos, warning.find("in materials: " + kB.GetString())) << warning;
    EXPECT_EQ(std::string::npos, warning.find(kA.GetString())) << warning;
    EXPECT_TRUE(DelegateSupport::mtlxInfoText(reports, "Test").empty());
}

TEST(MtlxDiagnostics, FixedMaterialClearsItsLine)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kB, mtlxMaterial(kB, constant(0.25f), true));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);
    const std::shared_ptr<MtlxDiagnostics> diagnostics = std::make_shared<MtlxDiagnostics>();
    index->setDiagnosticsSink(diagnostics);

    (void)networkOf(index, kB);
    EXPECT_FALSE(DelegateSupport::mtlxWarningText(diagnostics->reports(), "Test").empty());
    const std::uint64_t reported = diagnostics->version();

    addMaterial(scene, kB, mtlxMaterial(kB, constant(0.25f)));
    (void)networkOf(index, kB);

    EXPECT_NE(reported, diagnostics->version());
    EXPECT_TRUE(diagnostics->reports().empty());
    EXPECT_TRUE(DelegateSupport::mtlxWarningText(diagnostics->reports(), "Test").empty());
}

TEST(MtlxDiagnostics, RemovedMaterialClearsItsLine)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kB, mtlxMaterial(kB, constant(0.25f), true));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);
    const std::shared_ptr<MtlxDiagnostics> diagnostics = std::make_shared<MtlxDiagnostics>();
    index->setDiagnosticsSink(diagnostics);

    (void)networkOf(index, kB);
    ASSERT_EQ(1u, diagnostics->reports().size());

    remove(scene, kB);
    EXPECT_TRUE(diagnostics->reports().empty());
}

TEST(MtlxDiagnostics, RecolouredThenRemovedMaterialLeavesNoLine)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kB, mtlxMaterial(kB, constant(0.25f), true));
    const OCIO_NAMESPACE::ConstConfigRcPtr config = builtinConfig();
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), std::make_shared<const MtlxColour>(config, "ACEScg"));
    const std::shared_ptr<MtlxDiagnostics> diagnostics = std::make_shared<MtlxDiagnostics>();
    index->setDiagnosticsSink(diagnostics);

    (void)networkOf(index, kB);
    ASSERT_EQ(1u, diagnostics->reports().size());

    index->setColour(std::make_shared<const MtlxColour>(config, "Linear Rec.709 (sRGB)"));
    EXPECT_TRUE(diagnostics->reports().empty());

    remove(scene, kB);
    EXPECT_TRUE(diagnostics->reports().empty());
}

TEST(MtlxDiagnostics, DirtyMaterialDropsItsLineUntilItIsTranslatedAgain)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kB, mtlxMaterial(kB, constant(0.25f), true));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);
    const std::shared_ptr<MtlxDiagnostics> diagnostics = std::make_shared<MtlxDiagnostics>();
    index->setDiagnosticsSink(diagnostics);

    (void)networkOf(index, kB);
    ASSERT_EQ(1u, diagnostics->reports().size());

    dirty(scene, kB, HdDataSourceLocatorSet(baseLocator(kB)));
    EXPECT_TRUE(diagnostics->reports().empty());
    (void)networkOf(index, kB);
    EXPECT_EQ(1u, diagnostics->reports().size());
}

TEST(MtlxDiagnostics, ApproximationGivesAnInfoLineOnly)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, mtlxMaterial(kA, constant(0.25f)));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, approximatingBackend(), nullptr);
    const std::shared_ptr<MtlxDiagnostics> diagnostics = std::make_shared<MtlxDiagnostics>();
    index->setDiagnosticsSink(diagnostics);

    const HdContainerDataSourceHandle network = networkOf(index, kA);
    EXPECT_EQ("test_surface", surfaceOf(kA, network).type) << describe(kA, network);

    const std::vector<MtlxMaterialReport> reports = diagnostics->reports();
    ASSERT_EQ(1u, reports.size());
    EXPECT_TRUE(DelegateSupport::mtlxWarningText(reports, "Test").empty());
    const std::string info = DelegateSupport::mtlxInfoText(reports, "Test");
    EXPECT_EQ(std::string::npos, info.find('\n')) << info;
    EXPECT_EQ("Test only approximates input base of MaterialX node ND_standard_surface_surfaceshader in materials: " + kA.GetString(), info);
}

TEST(MtlxSceneIndex, EditingOneParameterRetranslatesThatMaterialOnly)
{
    const std::shared_ptr<std::atomic<float>> aBase = std::make_shared<std::atomic<float>>(0.25f);
    const std::shared_ptr<std::atomic<float>> bBase = std::make_shared<std::atomic<float>>(0.5f);
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, mtlxMaterial(kA, LiveFloat::New(aBase)));
    addMaterial(scene, kB, mtlxMaterial(kB, LiveFloat::New(bBase)));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);
    DirtyRecorder recorder;
    index->AddObserver(HdSceneIndexObserverPtr(&recorder));

    const HdContainerDataSourceHandle bBefore = networkOf(index, kB);
    (void)networkOf(index, kA);
    EXPECT_EQ(2u, index->translationCount());
    EXPECT_TRUE(networkOf(index, kB) == bBefore);
    EXPECT_EQ(2u, index->translationCount());

    aBase->store(0.875f);
    const Surface cached = surfaceOf(kA, networkOf(index, kA));
    ASSERT_TRUE(cached.base.IsHolding<float>());
    EXPECT_EQ(0.25f, cached.base.UncheckedGet<float>());
    EXPECT_EQ(2u, index->translationCount());

    dirty(scene, kA, HdDataSourceLocatorSet(baseLocator(kA)));
    EXPECT_TRUE(recorder.dirtiedOn(kA, contextLocator()));
    EXPECT_TRUE(recorder.dirtiedOn(kA, baseLocator(kA)));

    const Surface edited = surfaceOf(kA, networkOf(index, kA));
    ASSERT_TRUE(edited.base.IsHolding<float>());
    EXPECT_EQ(0.875f, edited.base.UncheckedGet<float>());
    EXPECT_EQ(3u, index->translationCount());
    EXPECT_TRUE(networkOf(index, kB) == bBefore);
    EXPECT_EQ(3u, index->translationCount());
}

TEST(MtlxSceneIndex, WholePrimAndMaterialDirtiesEvict)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, mtlxMaterial(kA, constant(0.25f)));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);
    DirtyRecorder recorder;
    index->AddObserver(HdSceneIndexObserverPtr(&recorder));

    (void)networkOf(index, kA);
    EXPECT_EQ(1u, index->translationCount());

    dirty(scene, kA, HdDataSourceLocatorSet(HdDataSourceLocator(TfToken("xform"))));
    (void)networkOf(index, kA);
    EXPECT_EQ(1u, index->translationCount());
    EXPECT_FALSE(recorder.dirtiedOn(kA, contextLocator()));

    dirty(scene, kA, HdDataSourceLocatorSet::UniversalSet());
    (void)networkOf(index, kA);
    EXPECT_EQ(2u, index->translationCount());

    dirty(scene, kA, HdDataSourceLocatorSet(HdMaterialSchema::GetDefaultLocator()));
    (void)networkOf(index, kA);
    EXPECT_EQ(3u, index->translationCount());

    addMaterial(scene, kA, mtlxMaterial(kA, constant(0.5f)));
    const Surface readded = surfaceOf(kA, networkOf(index, kA));
    EXPECT_EQ(4u, index->translationCount());
    ASSERT_TRUE(readded.base.IsHolding<float>());
    EXPECT_EQ(0.5f, readded.base.UncheckedGet<float>());
}

TEST(MtlxSceneIndex, RemovingParentEvictsDescendants)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, mtlxMaterial(kA, constant(0.25f)));
    addMaterial(scene, kB, mtlxMaterial(kB, constant(0.5f)));
    addMaterial(scene, kOther, mtlxMaterial(kOther, constant(0.75f)));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);
    const std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();
    index->setDiagnosticsSink(sink);

    (void)networkOf(index, kA);
    (void)networkOf(index, kB);
    (void)networkOf(index, kOther);
    EXPECT_EQ(3u, index->reports().size());

    remove(scene, SdfPath("/Looks"));

    const std::vector<MtlxMaterialReport> reports = index->reports();
    ASSERT_EQ(1u, reports.size());
    EXPECT_EQ(kOther, reports.front().material);
    std::vector<SdfPath> removed = sink->removedMaterials;
    std::sort(removed.begin(), removed.end());
    ASSERT_EQ(2u, removed.size());
    EXPECT_EQ(kA, removed[0]);
    EXPECT_EQ(kB, removed[1]);

    addMaterial(scene, kA, mtlxMaterial(kA, constant(0.25f)));
    (void)networkOf(index, kA);
    EXPECT_EQ(4u, index->translationCount());
}

TEST(MtlxSceneIndex, ThreadsTranslatingDifferentMaterialsAgreeWithSerial)
{
    const int count = 8;
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    std::vector<SdfPath> paths;
    for (int i = 0; i < count; ++i) {
        paths.push_back(SdfPath("/Looks/M" + std::to_string(i)));
        addMaterial(scene, paths.back(), mtlxMaterial(paths.back(), constant(0.1f * static_cast<float>(i + 1))));
    }

    const MtlxSceneIndexRefPtr serial = MtlxSceneIndex::New(scene, testBackend(), nullptr);
    std::vector<std::string> expected;
    for (const SdfPath& path : paths) {
        expected.push_back(describe(path, networkOf(serial, path)));
    }

    const MtlxSceneIndexRefPtr threaded = MtlxSceneIndex::New(scene, testBackend(), nullptr);
    std::vector<std::string> actual(count);
    std::vector<std::thread> threads;
    for (int t = 0; t < 2; ++t) {
        threads.emplace_back([&, t]() {
            for (int i = t; i < count; i += 2) {
                actual[i] = describe(paths[i], networkOf(threaded, paths[i]));
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    for (int i = 0; i < count; ++i) {
        EXPECT_EQ(expected[i], actual[i]) << paths[i];
        EXPECT_NE(std::string("<none>"), actual[i]);
    }
    EXPECT_EQ(static_cast<std::uint64_t>(count), threaded->translationCount());
}

TEST(MtlxSceneIndex, ConcurrentRequestsForOneMaterialTranslateOnce)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, mtlxMaterial(kA, constant(0.25f)));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), nullptr);

    std::vector<HdContainerDataSourceHandle> networks(4);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t]() { networks[t] = networkOf(index, kA); });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(1u, index->translationCount());
    for (const HdContainerDataSourceHandle& network : networks) {
        EXPECT_TRUE(network == networks.front());
    }
}

TEST(MtlxSceneIndex, ColourChangeMissesTheCache)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, mtlxMaterial(kA, constant(0.25f)));
    const OCIO_NAMESPACE::ConstConfigRcPtr config = builtinConfig();
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, testBackend(), std::make_shared<const MtlxColour>(config, "ACEScg"));
    DirtyRecorder recorder;
    index->AddObserver(HdSceneIndexObserverPtr(&recorder));

    (void)networkOf(index, kA);
    EXPECT_EQ(1u, index->translationCount());

    index->setColour(std::make_shared<const MtlxColour>(config, "ACEScg"));
    EXPECT_TRUE(recorder.dirtied.empty());
    (void)networkOf(index, kA);
    EXPECT_EQ(1u, index->translationCount());

    index->setColour(std::make_shared<const MtlxColour>(config, "Linear Rec.709 (sRGB)"));
    EXPECT_TRUE(recorder.dirtiedOn(kA, contextLocator()));
    (void)networkOf(index, kA);
    EXPECT_EQ(2u, index->translationCount());
}

std::shared_ptr<const MtlxBackend>
frameBackend()
{
    std::shared_ptr<MtlxBackend> backend = std::make_shared<MtlxBackend>(kContext);
    std::shared_ptr<const MtlxBackend> base = testBackend();
    MtlxNodeMapping surface;
    surface.target = "test_surface";
    surface.direct = true;
    backend->map("ND_standard_surface_surfaceshader", surface);
    for (const char* geometry : { "ND_normal_vector3", "ND_tangent_vector3" }) {
        MtlxNodeMapping node;
        node.target = geometry;
        backend->map(geometry, node);
    }
    MtlxNodeMapping frame;
    frame.expand = [](MtlxExpansion& e) {
        MtlxNode node;
        node.nodeDef = "test_frame";
        node.parameters["value"] = MtlxParameter { VtValue(static_cast<float>(MtlxFrameScope::current())), "float", std::string() };
        const std::string name = e.addNode("", std::move(node));
        e.setOutput("out", MtlxConnection { name, "out" });
        return true;
    };
    backend->map("ND_frame_float", frame);
    backend->setTerminal(MtlxTerminal::Surface, "surface");
    backend->setFallback(base->fallback());
    return backend;
}

// The value of the test_frame node a material's translation holds, NaN when it has none.
float
frameValueOf(const SdfPath& path,
             const HdContainerDataSourceHandle& network)
{
    HdDataSourceMaterialNetworkInterface read(path, network, HdContainerDataSourceHandle());
    for (const TfToken& node : read.GetNodeNames()) {
        if (read.GetNodeType(node) == TfToken("test_frame")) {
            const VtValue value = read.GetNodeParameterValue(node, TfToken("value"));
            if (value.IsHolding<float>()) {
                return value.UncheckedGet<float>();
            }
        }
    }
    return std::numeric_limits<float>::quiet_NaN();
}

TEST(MtlxSceneIndex, FrameChangeRetranslatesOnlyMaterialsThatReadTheFrame)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, materialPrim({ { TfToken("mtlx"), mtlxNetwork(kA, constant(0.25f), true, "ND_frame_float") } }));
    addMaterial(scene, kB, mtlxMaterial(kB, constant(0.5f)));
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, frameBackend(), nullptr);
    DirtyRecorder recorder;
    index->AddObserver(HdSceneIndexObserverPtr(&recorder));

    EXPECT_EQ(1.f, frameValueOf(kA, networkOf(index, kA)));
    const HdContainerDataSourceHandle bBefore = networkOf(index, kB);
    EXPECT_EQ(2u, index->translationCount());

    index->setFrame(1.0);
    EXPECT_TRUE(recorder.dirtied.empty());

    index->setFrame(12.0);
    EXPECT_TRUE(recorder.dirtiedOn(kA, contextLocator()));
    EXPECT_FALSE(recorder.dirtiedOn(kB, contextLocator()));
    EXPECT_EQ(12.f, frameValueOf(kA, networkOf(index, kA)));
    EXPECT_TRUE(networkOf(index, kB) == bBefore);
    EXPECT_EQ(3u, index->translationCount());

    EXPECT_EQ(12.f, frameValueOf(kA, networkOf(index, kA)));
    EXPECT_EQ(3u, index->translationCount());
}

TEST(MtlxSceneIndex, RegistryBuildsAnIndexPerRenderInstance)
{
    const std::string renderer = "NatronMtlxSceneIndexTest";
    const std::string instance = "NatronMtlxSceneIndexTest_instance";
    EXPECT_TRUE(MtlxSceneIndex::makeBackend(renderer) == nullptr);
    MtlxSceneIndex::registerBackend(renderer, []() { return testBackend(); });
    ASSERT_TRUE(MtlxSceneIndex::makeBackend(renderer) != nullptr);
    EXPECT_EQ(std::string(kContext), MtlxSceneIndex::makeBackend(renderer)->context());
    MtlxSceneIndex::registerForRenderers();
    MtlxSceneIndex::registerForRenderers();

    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addMaterial(scene, kA, mtlxMaterial(kA, constant(0.25f)));
    const OCIO_NAMESPACE::ConstConfigRcPtr config = builtinConfig();
    const std::shared_ptr<const MtlxColour> colour = std::make_shared<const MtlxColour>(config, "ACEScg");

    HdSceneIndexBaseRefPtr chain;
    {
        const MtlxSceneIndex::EngineScope scope(colour);
        chain = HdSceneIndexPluginRegistry::GetInstance().AppendSceneIndicesForRenderer(renderer, scene, instance);
        ASSERT_EQ(1u, scope.instanceIds().size());
        EXPECT_EQ(instance, scope.instanceIds().front());
    }

    const MtlxSceneIndexPtr found = MtlxSceneIndex::find(instance);
    ASSERT_TRUE(get_pointer(found) != nullptr);
    EXPECT_EQ(instance, found->renderInstanceId());
    EXPECT_TRUE(found->colour() == colour);
    const MtlxSceneIndexRefPtr index(found);
    const Surface surface = surfaceOf(kA, networkOf(index, kA));
    EXPECT_EQ("test_surface", surface.type);
    EXPECT_EQ(1u, found->translationCount());

    EXPECT_TRUE(MtlxSceneIndex::makeBackend("NatronMtlxSceneIndexTest_unregistered") == nullptr);
}
