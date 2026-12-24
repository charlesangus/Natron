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
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <MaterialXCore/Document.h>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslationTimings.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXTRANSLATIONSCALE_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec3f.h>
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
#include <pxr/usd/sdf/assetPath.h>
#ifdef NATRON_MTLXTRANSLATIONSCALE_TEST_RESTORE_EMIT
#undef NATRON_MTLXTRANSLATIONSCALE_TEST_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {
// Release runs the scale the timing bounds are stated for. A debug build translates several times
// slower and asserts no timing, so it keeps a small count. NATRON_MTLX_SCALE_MATERIALS overrides
// either for a local measurement.
#ifdef DEBUG
const int kDefaultMaterials = 25;
#else
const int kDefaultMaterials = 2000;
const double kColdSyncBudgetMs = 30000.;
const double kMedianEditBudgetMs = 33.;
#endif
const int kEditCount = 9;

int
materialCount()
{
    const char* env = std::getenv("NATRON_MTLX_SCALE_MATERIALS");
    const int requested = env ? std::atoi(env) : 0;
    return requested > 0 ? requested : kDefaultMaterials;
}

// What the installed MoonRay shaders would contribute, without needing MoonRay: the geometric
// nodes the surface's default inputs connect to, the multiply that turns MoonRay's texcoord right
// way up, and the textured network's image and multiply, which the standard library implements
// only per shading language, so without their classes the textured materials fall back.
const std::set<std::string>&
shaderClasses()
{
    static const std::set<std::string> classes = {
        "ND_position_vector3", "ND_normal_vector3", "ND_tangent_vector3", "ND_bitangent_vector3", "ND_texcoord_vector2", "ND_multiply_vector2",
        "ND_image_color3", "ND_multiply_color3"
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

HdDataSourceBaseHandle
connectionTo(const std::string& node)
{
    return HdMaterialConnectionSchema::Builder().SetUpstreamNodePath(token(node)).SetUpstreamNodeOutputName(token("out")).Build();
}

template <typename T>
HdDataSourceBaseHandle
parameterOf(const T& value)
{
    return HdMaterialNodeParameterSchema::Builder().SetValue(HdRetainedTypedSampledDataSource<T>::New(value)).Build();
}

// A standard_surface whose base_color comes from an image multiplied by a constant: the shape of
// a textured material, with a three-node nodegraph for the translator to walk.
HdContainerDataSourceHandle
texturedMaterialPrim(const SdfPath& material)
{
    const std::string image = material.AppendChild(TfToken("Image")).GetString();
    const std::string multiply = material.AppendChild(TfToken("Multiply")).GetString();
    const std::string surface = surfacePath(material);

    const HdDataSourceBaseHandle toImage = connectionTo(image);
    const HdDataSourceBaseHandle toMultiply = connectionTo(multiply);

    const TfToken names[] = { TfToken(image), TfToken(multiply), TfToken(surface) };
    const HdDataSourceBaseHandle nodes[] = {
        HdMaterialNodeSchema::Builder()
            .SetParameters(HdRetainedContainerDataSource::New(TfToken("file"), parameterOf(SdfAssetPath("tex/grid.exr"))))
            .SetInputConnections(HdRetainedContainerDataSource::New())
            .SetNodeIdentifier(token("ND_image_color3"))
            .Build(),
        HdMaterialNodeSchema::Builder()
            .SetParameters(HdRetainedContainerDataSource::New(TfToken("in2"), parameterOf(GfVec3f(0.5f, 0.25f, 0.75f))))
            .SetInputConnections(HdRetainedContainerDataSource::New(TfToken("in1"), HdRetainedSmallVectorDataSource::New(1, &toImage)))
            .SetNodeIdentifier(token("ND_multiply_color3"))
            .Build(),
        HdMaterialNodeSchema::Builder()
            .SetParameters(HdRetainedContainerDataSource::New())
            .SetInputConnections(HdRetainedContainerDataSource::New(TfToken("base_color"), HdRetainedSmallVectorDataSource::New(1, &toMultiply)))
            .SetNodeIdentifier(token("ND_standard_surface_surfaceshader"))
            .Build()
    };
    const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                               .SetNodes(HdRetainedContainerDataSource::New(3, names, nodes))
                                               .SetTerminals(HdRetainedContainerDataSource::New(TfToken("surface"), connectionTo(surface)))
                                               .Build();
    const TfToken context("mtlx");
    return HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->material, HdMaterialSchema::BuildRetained(1, &context, &network));
}

bool
hasTranslatedNetwork(const HdSceneIndexBaseRefPtr& index,
                     const SdfPath& path)
{
    const HdSceneIndexPrim prim = index->GetPrim(path);
    if (!prim.dataSource) {
        return false;
    }
    const HdContainerDataSourceHandle material = HdContainerDataSource::Cast(prim.dataSource->Get(HdMaterialSchemaTokens->material));
    const HdContainerDataSourceHandle network = material ? HdContainerDataSource::Cast(material->Get(TfToken(kMtlxMoonRayContext))) : HdContainerDataSourceHandle();
    if (!network) {
        return false;
    }
    // An untranslatable material gets the single-node fallback network under the same context.
    HdDataSourceMaterialNetworkInterface read(path, network, HdContainerDataSourceHandle());
    return read.GetNodeNames().size() > 1;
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

    MtlxTranslationTimings::reset();
    const std::chrono::steady_clock::time_point coldStart = std::chrono::steady_clock::now();
    int translated = 0;
    for (int i = 0; i < count; ++i) {
        const VtValue roughness = roughnessOf(index, materialPath(i));
        translated += roughness.IsHolding<float>() && roughness.UncheckedGet<float>() == roughnessFor(i) ? 1 : 0;
    }
    const double coldMs = millisecondsSince(coldStart);
    const MtlxTranslationTimings::Snapshot stages = MtlxTranslationTimings::snapshot();
    EXPECT_EQ(count, translated);
    EXPECT_EQ(static_cast<std::uint64_t>(count), index->translationCount() - before);

    std::string stageLines;
    double attributedMs = 0.;
    for (std::size_t i = 0; i < stages.size(); ++i) {
        const double ms = static_cast<double>(stages[i].nanoseconds) / 1e6;
        attributedMs += ms;
        char line[256];
        std::snprintf(line, sizeof(line), "MTLX_SCALE stage_%s_ms=%.1f per_material_ms=%.3f\n",
                      MtlxTranslationTimings::name(static_cast<MtlxTranslationStage>(i)), ms, ms / count);
        stageLines += line;
    }
    char unattributed[256];
    std::snprintf(unattributed, sizeof(unattributed), "MTLX_SCALE stage_unattributed_ms=%.1f per_material_ms=%.3f\n", coldMs - attributedMs,
                  (coldMs - attributedMs) / count);
    stageLines += unattributed;

    const std::chrono::steady_clock::time_point cachedStart = std::chrono::steady_clock::now();
    for (int i = 0; i < count; ++i) {
        (void)roughnessOf(index, materialPath(i));
    }
    const double cachedMs = millisecondsSince(cachedStart);
    EXPECT_EQ(static_cast<std::uint64_t>(count), index->translationCount() - before);

    std::vector<double> editMs;
    for (int k = 0; k < kEditCount; ++k) {
        const int edited = (2 * k + 1) * count / (2 * kEditCount);
        const float value = 0.9375f - 0.03125f * static_cast<float>(k);
        const std::uint64_t translationsBefore = index->translationCount();
        values[edited]->store(value);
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
        editMs.push_back(millisecondsSince(editStart));
        ASSERT_TRUE(editedRoughness.IsHolding<float>());
        EXPECT_EQ(value, editedRoughness.UncheckedGet<float>());
        EXPECT_EQ(translationsBefore + 1u, index->translationCount());
    }
    std::vector<double> sortedEditMs = editMs;
    std::sort(sortedEditMs.begin(), sortedEditMs.end());
    const double medianEditMs = sortedEditMs[sortedEditMs.size() / 2];
    const double maxEditMs = sortedEditMs.back();

    // hdMtlx builds each terminal's document by importing the whole library into a fresh one, then
    // upgrades and validates it. Its call cannot be timed from inside, so the same steps run here on
    // a fresh document each, one stage at a time. Each pass costs tens of milliseconds and a hundred
    // settle the per-material figure, so a count raised for a measurement at scale stops there.
    const int splitCount = std::min(count, 100);
    double importMs = 0.;
    double upgradeMs = 0.;
    double validateMs = 0.;
    double lookupMs = 0.;
    double destroyMs = 0.;
    std::size_t copied = 0;
    for (int i = 0; i < splitCount; ++i) {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        MaterialX::DocumentPtr document = MaterialX::createDocument();
        document->importLibrary(library);
        importMs += millisecondsSince(start);
        copied += document->getChildren().size();

        start = std::chrono::steady_clock::now();
        document->setVersionString("1.38");
        document->upgradeVersion();
        upgradeMs += millisecondsSince(start);

        start = std::chrono::steady_clock::now();
        document->validate();
        validateMs += millisecondsSince(start);

        start = std::chrono::steady_clock::now();
        const std::size_t matching = document->getMatchingNodeDefs("standard_surface").size();
        lookupMs += millisecondsSince(start);
        EXPECT_NE(std::size_t(0), matching);

        start = std::chrono::steady_clock::now();
        document.reset();
        destroyMs += millisecondsSince(start);
    }
    EXPECT_EQ(library->getChildren().size() * static_cast<std::size_t>(splitCount), copied);

    // A textured network costs more than the bare surface above; its cold cost is printed, not
    // asserted. A fallback is far cheaper than a translation, so only translated materials are timed.
    const int texturedCount = 100;
    HdRetainedSceneIndexRefPtr texturedScene = HdRetainedSceneIndex::New();
    HdRetainedSceneIndex::AddedPrimEntries texturedAdded;
    texturedAdded.reserve(texturedCount);
    for (int i = 0; i < texturedCount; ++i) {
        texturedAdded.push_back({ materialPath(i), HdPrimTypeTokens->material, texturedMaterialPrim(materialPath(i)) });
    }
    texturedScene->AddPrims(texturedAdded);
    const MtlxSceneIndexRefPtr texturedIndex = MtlxSceneIndex::New(texturedScene, mtlxMoonRayBackend(shaderClasses()), nullptr);
    int texturedTranslated = 0;
    double texturedMs = 0.;
    for (int i = 0; i < texturedCount; ++i) {
        const std::chrono::steady_clock::time_point materialStart = std::chrono::steady_clock::now();
        const bool translated = hasTranslatedNetwork(texturedIndex, materialPath(i));
        const double materialMs = millisecondsSince(materialStart);
        if (translated) {
            ++texturedTranslated;
            texturedMs += materialMs;
        }
    }
    EXPECT_EQ(texturedCount, texturedTranslated);

    std::printf("MTLX_SCALE materials=%d library_elements=%zu\n", count, library->getChildren().size());
    std::printf("MTLX_SCALE cold_sync_ms=%.1f per_material_ms=%.3f\n", coldMs, coldMs / count);
    std::printf("MTLX_SCALE cached_read_ms=%.1f\n", cachedMs);
    for (std::size_t k = 0; k < editMs.size(); ++k) {
        std::printf("MTLX_SCALE one_parameter_edit_%zu_ms=%.3f\n", k, editMs[k]);
    }
    std::printf("MTLX_SCALE one_parameter_edit_median_ms=%.3f max_ms=%.3f\n", medianEditMs, maxEditMs);
    std::fputs(stageLines.c_str(), stdout);
    const struct {
        const char* name;
        double ms;
    } builder[] = {
        { "hdmtlx_create_and_import", importMs },
        { "hdmtlx_upgrade_version", upgradeMs },
        { "hdmtlx_validate", validateMs },
        { "hdmtlx_first_nodedef_lookup", lookupMs },
        { "hdmtlx_document_destroy", destroyMs }
    };
    const double coldPerMaterialMs = coldMs / count;
    std::printf("MTLX_SCALE hdmtlx_split_materials=%d\n", splitCount);
    for (const auto& entry : builder) {
        const double perMaterialMs = entry.ms / splitCount;
        std::printf("MTLX_SCALE builder_%s_ms=%.1f per_material_ms=%.3f share_of_cold=%.0f%%\n", entry.name, entry.ms,
                    perMaterialMs, coldPerMaterialMs > 0. ? 100. * perMaterialMs / coldPerMaterialMs : 0.);
    }
    const double importPerMaterialMs = importMs / splitCount;
    std::printf("MTLX_SCALE library_copy_ms=%.1f per_material_ms=%.3f share_of_cold=%.0f%%\n", importMs, importPerMaterialMs,
                coldPerMaterialMs > 0. ? 100. * importPerMaterialMs / coldPerMaterialMs : 0.);
    if (texturedTranslated > 0) {
        std::printf("MTLX_SCALE textured_materials=%d translated=%d cold_sync_ms=%.1f per_material_ms=%.3f\n",
                    texturedCount, texturedTranslated, texturedMs, texturedMs / texturedTranslated);
    } else {
        std::printf("MTLX_SCALE textured_materials=%d translated=0\n", texturedCount);
    }
    std::fflush(stdout);

#ifndef DEBUG
    EXPECT_LE(coldMs, kColdSyncBudgetMs) << "cold sync of " << count << " materials; stages:\n"
                                         << stageLines;
    EXPECT_LE(medianEditMs, kMedianEditBudgetMs) << "median of " << kEditCount << " one-parameter edits (max " << maxEditMs << " ms); cold stages:\n"
                                                 << stageLines;
#endif
}
