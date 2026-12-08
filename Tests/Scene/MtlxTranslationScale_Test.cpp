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

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <MaterialXCore/Document.h>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXTRANSLATIONSCALE_TEST_RESTORE_EMIT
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
#ifdef NATRON_MTLXTRANSLATIONSCALE_TEST_RESTORE_EMIT
#undef NATRON_MTLXTRANSLATIONSCALE_TEST_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {
// Each material costs a full library import and teardown, well over 100 ms in a release build, so
// the gate's count keeps the suite to tens of seconds; NATRON_MTLX_SCALE_MATERIALS raises it for a
// measurement at scale. A debug build translates several times slower.
#ifdef DEBUG
const int kDefaultMaterials = 25;
#else
const int kDefaultMaterials = 100;
#endif

int
materialCount()
{
    const char* env = std::getenv("NATRON_MTLX_SCALE_MATERIALS");
    const int requested = env ? std::atoi(env) : 0;
    return requested > 0 ? requested : kDefaultMaterials;
}

// What the installed MoonRay shaders would contribute, without needing MoonRay: the geometric
// nodes the surface's default inputs connect to, and the multiply that turns MoonRay's texcoord
// right way up.
const std::set<std::string>&
shaderClasses()
{
    static const std::set<std::string> classes = {
        "ND_position_vector3", "ND_normal_vector3", "ND_tangent_vector3", "ND_bitangent_vector3", "ND_texcoord_vector2", "ND_multiply_vector2"
    };
    return classes;
}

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

std::string
surfacePath(const SdfPath& material)
{
    return material.AppendChild(TfToken("Surface")).GetString();
}

HdContainerDataSourceHandle
materialPrim(const SdfPath& material,
             const HdSampledDataSourceHandle& roughness)
{
    const HdDataSourceBaseHandle parameter = HdMaterialNodeParameterSchema::Builder().SetValue(roughness).Build();
    const TfToken surfaceName(surfacePath(material));
    const HdDataSourceBaseHandle surface = HdMaterialNodeSchema::Builder()
                                               .SetParameters(HdRetainedContainerDataSource::New(TfToken("specular_roughness"), parameter))
                                               .SetInputConnections(HdRetainedContainerDataSource::New())
                                               .SetNodeIdentifier(token("ND_standard_surface_surfaceshader"))
                                               .Build();
    const HdDataSourceBaseHandle terminal = HdMaterialConnectionSchema::Builder().SetUpstreamNodePath(token(surfaceName.GetString())).SetUpstreamNodeOutputName(token("out")).Build();
    const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                               .SetNodes(HdRetainedContainerDataSource::New(surfaceName, surface))
                                               .SetTerminals(HdRetainedContainerDataSource::New(TfToken("surface"), terminal))
                                               .Build();
    const TfToken context("mtlx");
    return HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->material, HdMaterialSchema::BuildRetained(1, &context, &network));
}

SdfPath
materialPath(int i)
{
    return SdfPath("/Looks/M" + std::to_string(i));
}

// The translated roughness of path's material, or an empty value when it did not translate.
VtValue
roughnessOf(const HdSceneIndexBaseRefPtr& index,
            const SdfPath& path)
{
    const HdSceneIndexPrim prim = index->GetPrim(path);
    if (!prim.dataSource) {
        return VtValue();
    }
    const HdContainerDataSourceHandle material = HdContainerDataSource::Cast(prim.dataSource->Get(HdMaterialSchemaTokens->material));
    const HdContainerDataSourceHandle network = material ? HdContainerDataSource::Cast(material->Get(TfToken(kMtlxMoonRayContext))) : HdContainerDataSourceHandle();
    if (!network) {
        return VtValue();
    }
    HdDataSourceMaterialNetworkInterface read(path, network, HdContainerDataSourceHandle());
    const HdMaterialNetworkInterface::InputConnectionResult terminal = read.GetTerminalConnection(TfToken("surface"));
    if (!terminal.first) {
        return VtValue();
    }
    return read.GetNodeParameterValue(terminal.second.upstreamNodeName, TfToken("roughness"));
}

double
millisecondsSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

float
roughnessFor(int i)
{
    return 0.125f + 0.5f * static_cast<float>(i % 7) / 7.f;
}
} // anon namespace

TEST(MtlxTranslationScale, ColdSyncAndOneParameterEdit)
{
    const int count = materialCount();
    const MaterialX::DocumentPtr& library = MtlxLibrary::standard().document();
    ASSERT_TRUE(library != nullptr);

    std::vector<std::shared_ptr<std::atomic<float>>> values;
    values.reserve(count);
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    HdRetainedSceneIndex::AddedPrimEntries added;
    added.reserve(count);
    for (int i = 0; i < count; ++i) {
        values.push_back(std::make_shared<std::atomic<float>>(roughnessFor(i)));
        added.push_back({ materialPath(i), HdPrimTypeTokens->material, materialPrim(materialPath(i), LiveFloat::New(values.back())) });
    }
    scene->AddPrims(added);
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(scene, mtlxMoonRayBackend(shaderClasses()), nullptr);

    // The first translation can pay one-off costs (registries, token tables) that are not per material.
    const SdfPath warm("/Warm/M");
    scene->AddPrims({ { warm, HdPrimTypeTokens->material, materialPrim(warm, LiveFloat::New(std::make_shared<std::atomic<float>>(0.5f))) } });
    ASSERT_TRUE(roughnessOf(index, warm).IsHolding<float>());
    const std::uint64_t before = index->translationCount();

    const std::chrono::steady_clock::time_point coldStart = std::chrono::steady_clock::now();
    int translated = 0;
    for (int i = 0; i < count; ++i) {
        const VtValue roughness = roughnessOf(index, materialPath(i));
        translated += roughness.IsHolding<float>() && roughness.UncheckedGet<float>() == roughnessFor(i) ? 1 : 0;
    }
    const double coldMs = millisecondsSince(coldStart);
    EXPECT_EQ(count, translated);
    EXPECT_EQ(static_cast<std::uint64_t>(count), index->translationCount() - before);

    const std::chrono::steady_clock::time_point cachedStart = std::chrono::steady_clock::now();
    for (int i = 0; i < count; ++i) {
        (void)roughnessOf(index, materialPath(i));
    }
    const double cachedMs = millisecondsSince(cachedStart);
    EXPECT_EQ(static_cast<std::uint64_t>(count), index->translationCount() - before);

    const int edited = count / 2;
    values[edited]->store(0.9375f);
    const HdDataSourceLocator locator = HdMaterialSchema::GetDefaultLocator()
                                            .Append(TfToken("mtlx"))
                                            .Append(TfToken("nodes"))
                                            .Append(TfToken(surfacePath(materialPath(edited))))
                                            .Append(TfToken("parameters"))
                                            .Append(TfToken("specular_roughness"));
    const std::chrono::steady_clock::time_point editStart = std::chrono::steady_clock::now();
    HdSceneIndexObserver::DirtiedPrimEntries dirtied;
    dirtied.emplace_back(materialPath(edited), HdDataSourceLocatorSet(locator));
    scene->DirtyPrims(dirtied);
    const VtValue editedRoughness = roughnessOf(index, materialPath(edited));
    const double editMs = millisecondsSince(editStart);
    ASSERT_TRUE(editedRoughness.IsHolding<float>());
    EXPECT_EQ(0.9375f, editedRoughness.UncheckedGet<float>());
    EXPECT_EQ(static_cast<std::uint64_t>(count) + 1u, index->translationCount() - before);

    // hdMtlx builds each terminal's document by importing the whole library into a fresh one; this
    // isolates that copy so its share of the cold sync can be read off the printed lines.
    const std::chrono::steady_clock::time_point copyStart = std::chrono::steady_clock::now();
    std::size_t copied = 0;
    for (int i = 0; i < count; ++i) {
        const MaterialX::DocumentPtr document = MaterialX::createDocument();
        document->importLibrary(library);
        copied += document->getChildren().size();
    }
    const double copyMs = millisecondsSince(copyStart);
    EXPECT_EQ(library->getChildren().size() * static_cast<std::size_t>(count), copied);

    std::printf("MTLX_SCALE materials=%d library_elements=%zu\n", count, library->getChildren().size());
    std::printf("MTLX_SCALE cold_sync_ms=%.1f per_material_ms=%.3f\n", coldMs, coldMs / count);
    std::printf("MTLX_SCALE cached_read_ms=%.1f\n", cachedMs);
    std::printf("MTLX_SCALE one_parameter_edit_ms=%.3f\n", editMs);
    std::printf("MTLX_SCALE library_copy_ms=%.1f per_material_ms=%.3f share_of_cold=%.0f%%\n",
                copyMs, copyMs / count, coldMs > 0. ? 100. * copyMs / coldMs : 0.);
    std::fflush(stdout);
}
