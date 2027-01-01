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

#include "Global/Macros.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "Engine/AppInstance.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Project.h"
#include "MtlxParity.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::map<std::string, std::string> Exceptions;

const double kTolerance = 1e-3;
const int kGridSize = 32;
const char* const kFullEnvironment = "NATRON_MTLX_PARITY_FULL";

MtlxParity::ReferenceEvaluator&
evaluator()
{
    static MtlxParity::ReferenceEvaluator instance;

    return instance;
}

// True when the test must stop: MaterialX could make no GL context, which fails the test only
// under NATRON_TEST_REQUIRE_GL=1.
bool
skipWithoutGL()
{
    std::string error;
    if (evaluator().available(&error)) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::cout << "[  SKIPPED ] MtlxParityCycles: " << error << std::endl;

    return true;
}

bool
fullSweep()
{
    const char* full = std::getenv(kFullEnvironment);

    return full && (std::strcmp(full, "1") == 0);
}

// Streams, geometry and texture reads need a mesh, UV set or file the card does not vary, and
// frame and time are constants per frame.
bool
isContextNode(const std::string& category)
{
    static const std::set<std::string> categories = {
        "position", "normal", "tangent", "bitangent", "texcoord", "geompropvalue", "geomcolor", "image", "normalmap", "bump", "frame", "time"
    };

    return categories.count(category) != 0;
}

bool
isValueType(const std::string& type)
{
    static const std::set<std::string> types = { "float", "integer", "boolean", "vector2", "vector3", "vector4", "color3", "color4" };

    return types.count(type) != 0;
}

bool
isVaryingType(const std::string& type)
{
    return isValueType(type) && type != "integer" && type != "boolean";
}

int
componentCount(const std::string& type)
{
    if (type == "vector2") {
        return 2;
    }
    if (type == "vector3" || type == "color3") {
        return 3;
    }
    if (type == "vector4" || type == "color4") {
        return 4;
    }

    return 1;
}

// Distinct per input and component, all inside (0.2, 0.8) so that no operation leaves its domain.
std::string
nonDefaultValue(const std::string& type,
                int input)
{
    if (type == "integer") {
        return std::to_string(1 + input % 2);
    }
    if (type == "boolean") {
        return (input % 2) ? "false" : "true";
    }
    if (type == "matrix33") {
        return "0, -1, 0, 1, 0, 0, 0.25, 0.5, 1";
    }
    if (type == "matrix44") {
        return "0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0.25, 0.5, 0.75, 1";
    }
    std::ostringstream text;
    for (int c = 0; c < componentCount(type); ++c) {
        text << (c ? ", " : "") << (0.2 + 0.13 * ((input * 3 + c) % 5));
    }

    return text.str();
}

struct ParityVariant {
    std::string nodeDef;
    std::string category;
    std::string type;
    std::vector<std::string> outputs;
};

// Atomic nodes the backend maps itself, whose every input and output a card can carry. A node
// with several outputs is run once per output. A node restricted to readers is left out: the card
// reads it from a terminal, which never translates, so its pairing is checked by the render tests.
std::vector<ParityVariant>
translatedAtomics(const MtlxBackend& backend)
{
    std::vector<ParityVariant> variants;
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string name = nodeDef->getQualifiedName(nodeDef->getName());
        const std::string category = nodeDef->getNodeString();
        if (isContextNode(category) || !(backend.isAtomic(name) || backend.mapsDirectly(name))) {
            continue;
        }
        const MtlxNodeMapping* mapping = backend.mapping(name);
        if (mapping && !mapping->readers.empty()) {
            continue;
        }
        ParityVariant variant;
        variant.nodeDef = name;
        variant.category = category;
        variant.type = nodeDef->getType();
        bool carried = true;
        for (const MaterialX::OutputPtr& output : nodeDef->getActiveOutputs()) {
            carried = carried && isValueType(output->getType());
            variant.outputs.push_back(nodeDef->getType() == "multioutput" ? output->getName() : std::string());
        }
        for (const MaterialX::InputPtr& input : nodeDef->getActiveInputs()) {
            const std::string& type = input->getType();
            carried = carried && (isValueType(type) || (category == "transformmatrix" && (type == "matrix33" || type == "matrix44")));
        }
        if (carried && !variant.outputs.empty()) {
            variants.push_back(std::move(variant));
        }
    }
    std::sort(variants.begin(), variants.end(), [](const ParityVariant& a, const ParityVariant& b) { return a.nodeDef < b.nodeDef; });

    return variants;
}

// The curated sweep: per family, the first variant of each of float, vector3, color3 and color4
// that it has, or its first variant when it has none of them.
std::vector<ParityVariant>
curated(const std::vector<ParityVariant>& all)
{
    std::map<std::string, std::map<std::string, const ParityVariant*>> byFamily;
    for (const ParityVariant& variant : all) {
        byFamily[variant.category].emplace(variant.type, &variant);
    }
    std::vector<ParityVariant> chosen;
    for (const auto& family : byFamily) {
        bool any = false;
        for (const char* type : { "float", "vector3", "color3", "color4" }) {
            const auto found = family.second.find(type);
            if (found != family.second.end()) {
                chosen.push_back(*found->second);
                any = true;
            }
        }
        if (!any) {
            chosen.push_back(*family.second.begin()->second);
        }
    }

    return chosen;
}

// The first value input varies over the card as a texcoord; the others are fixed.
void
nonDefaultCase(const ParityVariant& variant,
               const std::string& output,
               MtlxParity::Case* parityCase)
{
    const MaterialX::NodeDefPtr nodeDef = MtlxLibrary::standard().nodeDef(variant.nodeDef);
    parityCase->nodeDef = variant.nodeDef;
    parityCase->output = output;
    parityCase->grid.width = kGridSize;
    parityCase->grid.height = kGridSize;
    bool varied = false;
    int index = 0;
    for (const MaterialX::InputPtr& input : nodeDef->getActiveInputs()) {
        const std::string& type = input->getType();
        if (input->getDefaultGeomPropString() == "UV0") {
            // The reference reads the geometry's UV for such an input whatever value it is given, so
            // both sides are handed the same stream explicitly.
            parityCase->inputs[input->getName()] = MtlxParity::Binding::texcoord();
            varied = true;
        } else if (!varied && isVaryingType(type)) {
            // Kept inside (0.2, 0.8) like the constants: a pixel averages several samples, so an input
            // that reaches 0 or 1 makes ln, burn and dodge average a pole.
            parityCase->inputs[input->getName()] = MtlxParity::Binding::texcoord(0.6f, 0.2f);
            varied = true;
        } else {
            parityCase->inputs[input->getName()] = MtlxParity::Binding::constant(nonDefaultValue(type, index));
        }
        ++index;
    }
}

MtlxParity::Case
defaultCase(const ParityVariant& variant,
            const std::string& output)
{
    MtlxParity::Case parityCase;
    parityCase.nodeDef = variant.nodeDef;
    parityCase.output = output;
    parityCase.grid.width = kGridSize;
    parityCase.grid.height = kGridSize;
    const MaterialX::NodeDefPtr nodeDef = MtlxLibrary::standard().document()->getNodeDef(variant.nodeDef);
    for (const MaterialX::InputPtr& input : nodeDef ? nodeDef->getActiveInputs() : std::vector<MaterialX::InputPtr>()) {
        if (input->hasColorSpace()) {
            // The reference reads a default as written, while the translator converts one tagged with a space into
            // the working space, so a nonlinear node such as artistic_ior would differ before any mapping runs.
            parityCase.inputs[input->getName()] = MtlxParity::Binding::constant(input->getValueString());
        }
    }
    if (variant.category == "normalize") {
        // The default is the zero vector, which has no direction to normalize.
        parityCase.inputs["in"] = MtlxParity::Binding::constant(nonDefaultValue(variant.type, 0));
    }

    return parityCase;
}

std::string
exceptionsPath()
{
    return std::string(NATRON_TESTS_FIXTURES_DIR) + "/mtlx/parity-exceptions-cycles.json";
}

bool
loadExceptions(Exceptions* list)
{
    std::ifstream in(exceptionsPath(), std::ios::binary);
    if (!in) {
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(text.data(), static_cast<int>(text.size())));
    const QJsonObject entries = document.object().value(QStringLiteral("exceptions")).toObject();
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        (*list)[it.key().toStdString()] = it.value().toString().toStdString();
    }

    return document.isObject();
}

std::string
jsonString(const std::string& text)
{
    std::string quoted = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            quoted += '\\';
        } else if (c == '\n') {
            quoted += ' ';
            continue;
        }
        quoted += c;
    }

    return quoted + '"';
}

class MtlxParityCyclesTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(1);
        // The reference evaluates at pixel centres, so the film filter must not spread or jitter the sample.
        settings["cycles:film:filter_width"] = PXR_NS::VtValue(1e-3f);
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, settings);
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    // Empty on a match, otherwise what differs. The cards' nodes are dropped after each case so that
    // a sweep does not grow the project by three nodes per render.
    std::string run(const MtlxParity::Case& parityCase)
    {
        MtlxParity::Tolerances tolerances;
        tolerances.fallback = kTolerance;
        const MtlxParity::Comparison comparison = MtlxParity::compareThroughUSDRender(evaluator(), getApp(), parityCase, kRenderDelegateCyclesId, tolerances);
        std::string result = comparison.ok ? std::string() : MtlxParity::describe(comparison);
        if (!comparison.ok) {
            result += "; inputs:";
            for (const auto& input : parityCase.inputs) {
                const MtlxParity::Binding& binding = input.second;
                result += " " + input.first + "=" + (binding.kind == MtlxParity::Binding::eConstant ? binding.value : std::string(binding.kind == MtlxParity::Binding::ePosition ? "position" : "texcoord") + " * " + std::to_string(binding.scale) + " + " + std::to_string(binding.offset));
            }
        }
        HydraRender::releaseAllCpuEngines();
        getApp()->getProject()->reset(false, true);

        return result;
    }
};
} // namespace

TEST_F(MtlxParityCyclesTest, AConstantCardMatchesItsReference)
{
    if (skipWithoutGL() || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    MtlxParity::Case parityCase;
    parityCase.nodeDef = "ND_constant_color3";
    parityCase.inputs["value"] = MtlxParity::Binding::constant("0.25, 0.5, 0.75");
    parityCase.grid.width = kGridSize;
    parityCase.grid.height = kGridSize;
    const std::string difference = run(parityCase);
    EXPECT_TRUE(difference.empty()) << "the card's unlit surface and a translated constant do not reach Cycles unchanged, so no other case can pass: " << difference;
}

TEST_F(MtlxParityCyclesTest, EveryTranslatedAtomicNodeMatchesItsReferenceOrIsAnAcceptedException)
{
    if (skipWithoutGL() || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::shared_ptr<const MtlxBackend> backend = MtlxSceneIndex::makeBackend(kMtlxCyclesRenderer);
    ASSERT_TRUE(backend != nullptr);
    Exceptions accepted;
    ASSERT_TRUE(loadExceptions(&accepted)) << "cannot read " << exceptionsPath();

    const std::vector<ParityVariant> all = translatedAtomics(*backend);
    ASSERT_FALSE(all.empty());
    const std::vector<ParityVariant> variants = fullSweep() ? all : curated(all);

    std::map<std::string, std::string> failures;
    std::set<std::string> ran;
    int cases = 0;
    for (const ParityVariant& variant : variants) {
        ran.insert(variant.nodeDef);
        for (const std::string& output : variant.outputs) {
            MtlxParity::Case nonDefault;
            nonDefaultCase(variant, output, &nonDefault);
            const std::pair<const char*, MtlxParity::Case> sets[] = { { "defaults", defaultCase(variant, output) }, { "non-default inputs", nonDefault } };
            for (const auto& set : sets) {
                ++cases;
                const std::string difference = run(set.second);
                if (!difference.empty() && failures.count(variant.nodeDef) == 0) {
                    failures[variant.nodeDef] = std::string(set.first) + (output.empty() ? "" : ", output " + output) + ": " + difference;
                }
            }
        }
    }

    const std::filesystem::path reportPath = std::filesystem::current_path() / "mtlx-parity-cycles.txt";
    std::ofstream report(reportPath);
    report << cases << " cases over " << variants.size() << " nodedefs (" << (fullSweep() ? "full" : "curated") << " sweep)\n";
    for (const std::string& name : ran) {
        const auto failed = failures.find(name);
        const bool listed = accepted.count(name) != 0;
        report << (failed == failures.end() ? "match " : (listed ? "excepted " : "MISMATCH ")) << name;
        if (failed != failures.end()) {
            report << ": " << failed->second;
        }
        report << '\n';
    }

    std::string unexpected;
    std::string stale;
    for (const auto& failure : failures) {
        if (accepted.count(failure.first) == 0) {
            unexpected += "    " + jsonString(failure.first) + ": " + jsonString(failure.second) + ",\n";
        }
    }
    for (const auto& entry : accepted) {
        if (ran.count(entry.first) != 0 && failures.count(entry.first) == 0) {
            stale += "    " + jsonString(entry.first) + '\n';
        }
    }
    EXPECT_TRUE(unexpected.empty()) << "nodedefs that differ from the MaterialX reference and are not in " << exceptionsPath()
                                    << "; entries to add to \"exceptions\" once accepted:\n"
                                    << unexpected;
    EXPECT_TRUE(stale.empty()) << "nodedefs listed in " << exceptionsPath() << " that now match; entries to remove:\n"
                               << stale;
}

// Every type variant of the noise family, which the curated sweep above covers only by its first
// variants. The hex-tiled nodes take a file, which a card cannot carry, so they are not in it.
TEST_F(MtlxParityCyclesTest, EveryNoiseVariantMatchesItsReference)
{
    if (skipWithoutGL() || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::shared_ptr<const MtlxBackend> backend = MtlxSceneIndex::makeBackend(kMtlxCyclesRenderer);
    ASSERT_TRUE(backend != nullptr);
    static const std::set<std::string> categories = {
        "noise2d", "noise3d", "fractal2d", "fractal3d", "cellnoise2d", "cellnoise3d", "worleynoise2d", "worleynoise3d", "unifiednoise2d", "unifiednoise3d"
    };

    std::string failures;
    int cases = 0;
    for (const ParityVariant& variant : translatedAtomics(*backend)) {
        if (categories.count(variant.category) == 0) {
            continue;
        }
        for (const std::string& output : variant.outputs) {
            MtlxParity::Case nonDefault;
            nonDefaultCase(variant, output, &nonDefault);
            const std::pair<const char*, MtlxParity::Case> sets[] = { { "defaults", defaultCase(variant, output) }, { "non-default inputs", nonDefault } };
            for (const auto& set : sets) {
                ++cases;
                const std::string difference = run(set.second);
                if (!difference.empty()) {
                    failures += "    " + variant.nodeDef + " (" + set.first + "): " + difference + "\n";
                }
            }
        }
    }
    EXPECT_GT(cases, 0);
    EXPECT_TRUE(failures.empty()) << "noise variants that differ from the MaterialX reference:\n"
                                  << failures;
}

// The random nodes are nodegraphs over cell noise, so the atomic sweeps miss them. Their input is
// scaled by 4096 before the cell lookup, so a varying input is a new cell every few samples and a
// pixel's average depends on where the samples fall; only constant inputs compare.
TEST_F(MtlxParityCyclesTest, RandomNodesMatchTheirReferenceForConstantInputs)
{
    if (skipWithoutGL() || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::string failures;
    for (const char* name : { "ND_randomfloat_float", "ND_randomfloat_integer", "ND_randomcolor_float", "ND_randomcolor_integer" }) {
        const MaterialX::NodeDefPtr nodeDef = MtlxLibrary::standard().nodeDef(name);
        ASSERT_TRUE(nodeDef != nullptr) << name;
        ParityVariant variant;
        variant.nodeDef = name;
        variant.category = nodeDef->getNodeString();
        variant.type = nodeDef->getType();
        MtlxParity::Case constant = defaultCase(variant, std::string());
        int index = 0;
        for (const MaterialX::InputPtr& input : nodeDef->getActiveInputs()) {
            constant.inputs[input->getName()] = MtlxParity::Binding::constant(nonDefaultValue(input->getType(), index++));
        }
        const std::pair<const char*, MtlxParity::Case> sets[] = { { "defaults", defaultCase(variant, std::string()) }, { "non-default inputs", constant } };
        for (const auto& set : sets) {
            const std::string difference = run(set.second);
            if (!difference.empty()) {
                failures += std::string("    ") + name + " (" + set.first + "): " + difference + "\n";
            }
        }
    }
    EXPECT_TRUE(failures.empty()) << "random nodes that differ from the MaterialX reference:\n"
                                  << failures;
}

// Noise, cell noise and worley noise of an object-space position over a flat card, against MaterialX's
// own GLSL at the tolerance of the kernels' float arithmetic.
TEST_F(MtlxParityCyclesTest, PositionNoisesOnAFlatCardMatchTheReferenceAt1e4)
{
    if (skipWithoutGL() || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    for (const char* nodeDef : { "ND_noise3d_float", "ND_cellnoise3d_float", "ND_worleynoise3d_float" }) {
        MtlxParity::Case parityCase;
        parityCase.nodeDef = nodeDef;
        parityCase.inputs["position"] = MtlxParity::Binding::position(3.f);
        parityCase.grid.width = kGridSize;
        parityCase.grid.height = kGridSize;
        MtlxParity::Tolerances tolerances;
        tolerances.fallback = 1e-4;
        const MtlxParity::Comparison comparison = MtlxParity::compareThroughUSDRender(evaluator(), getApp(), parityCase, kRenderDelegateCyclesId, tolerances);
        EXPECT_TRUE(comparison.ok) << nodeDef << ": " << MtlxParity::describe(comparison);
        HydraRender::releaseAllCpuEngines();
        getApp()->getProject()->reset(false, true);
    }
}

// The unified noise's type and style pick its branch, and an out-of-range value selects what the
// MaterialX switch and worley functions do with it rather than the nearest valid one.
TEST_F(MtlxParityCyclesTest, UnifiedNoiseTypesAndStylesMatchTheReference)
{
    if (skipWithoutGL() || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const struct {
        const char* type;
        const char* style;
    } selections[] = { { "2", "0" }, { "3", "0" }, { "2", "1" }, { "2", "3" }, { "5", "0" } };

    std::string failures;
    for (const char* nodeDef : { "ND_unifiednoise2d_float", "ND_unifiednoise3d_float" }) {
        ParityVariant variant;
        variant.nodeDef = nodeDef;
        variant.type = "float";
        for (const auto& selection : selections) {
            MtlxParity::Case parityCase;
            nonDefaultCase(variant, std::string(), &parityCase);
            parityCase.inputs["type"] = MtlxParity::Binding::constant(selection.type);
            parityCase.inputs["style"] = MtlxParity::Binding::constant(selection.style);
            const std::string difference = run(parityCase);
            if (!difference.empty()) {
                failures += std::string("    ") + nodeDef + " type " + selection.type + " style " + selection.style + ": " + difference + "\n";
            }
        }
    }
    EXPECT_TRUE(failures.empty()) << "unified noise selections that differ from the MaterialX reference:\n"
                                  << failures;
}
