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
#include <cstdio>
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
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#ifdef emit
#define NATRON_MTLXPARITYMOONRAY_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXPARITYMOONRAY_TEST_RESTORE_EMIT
#undef NATRON_MTLXPARITYMOONRAY_TEST_RESTORE_EMIT
#define emit
#endif

#include "BaseTest.h"
#include "Engine/AppInstance.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Project.h"
#include "MtlxParity.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::map<std::string, std::string> Exceptions;

// A nodedef accepted to differ in some cases only, so the others are still held to the reference.
struct CaseException {
    std::set<std::string> cases;
    std::string reason;
};
typedef std::map<std::string, CaseException> CaseExceptions;

const double kTolerance = 1e-3;
// Set to 1 to run every type variant instead of the curated ones.
const char* const kFullEnvironment = "NATRON_MTLX_PARITY_FULL";
// Each case is a whole render, two per variant, so the card is kept small.
const int kGridSize = 16;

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
    std::cout << "[  SKIPPED ] MtlxParityMoonRay: " << error << std::endl;

    return true;
}

bool
moonRayOrSkip()
{
    if (PXR_NS::PlugRegistry::GetInstance().GetPluginWithName("hd_moonray") && !mtlxMoonRayInstalledShaderClasses().empty()) {
        return true;
    }
    const char* reason = "OpenUSD has no hd_moonray plug-in registered or RDL2_DSO_PATH holds no MoonRay ND_* shader; "
                         "this build image predates MoonRay (tools/ci/local/build-moonray.sh), or the CPU lacks AVX2";
    const char* require = std::getenv("NATRON_TEST_REQUIRE_MOONRAY");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << "NATRON_TEST_REQUIRE_MOONRAY=1 but " << reason;
    } else {
        std::printf("[  SKIPPED ] %s\n", reason);
    }

    return false;
}

bool
ready()
{
    return !skipWithoutGL() && moonRayOrSkip();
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

// The first listed value other than the default: any other integer is out of the enum's range,
// where each implementation falls back its own way.
std::string
nonDefaultEnumValue(const MaterialX::InputPtr& input)
{
    std::istringstream values(input->getAttribute("enumvalues"));
    std::string value;
    while (std::getline(values, value, ',')) {
        if (std::atoi(value.c_str()) != std::atoi(input->getValueString().c_str())) {
            return value;
        }
    }

    return input->getValueString();
}

struct ParityVariant {
    std::string nodeDef;
    std::string category;
    std::string type;
    std::vector<std::string> outputs;
};

// Atomic nodes the backend maps itself, and the nodes whose MoonRay shader is set aside for their
// nodegraph, whose every input and output a card can carry. A node with several outputs is run
// once per output.
std::vector<ParityVariant>
translatedAtomics(const MtlxBackend& backend)
{
    const std::set<std::string> inlined = mtlxMoonRayUnusableClasses();
    const MtlxTranslator translator(backend);
    std::vector<ParityVariant> variants;
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string name = nodeDef->getQualifiedName(nodeDef->getName());
        const std::string category = nodeDef->getNodeString();
        const bool inlinedInstead = inlined.count(name) != 0 && translator.supports(nodeDef).supported;
        if (isContextNode(category) || !(backend.isAtomic(name) || backend.mapsDirectly(name) || inlinedInstead)) {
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

bool
fullSweep()
{
    const char* full = std::getenv(kFullEnvironment);

    return full && (std::strcmp(full, "1") == 0);
}

// One variant per node family: every case is a whole MoonRay render of close to a second, and the
// type variants of a family run the same shader code. color3 goes first because it carries three
// independent channels; a family without it falls back to vector3, then float, then its first. A
// variant the backend expands while the family's pick maps straight to its shader, such as
// texcoord_vector2 beside texcoord_vector3, runs too, as its translation is code of its own.
bool
expanded(const MtlxBackend& backend,
         const std::string& nodeDef)
{
    const MtlxNodeMapping* mapping = backend.mapping(nodeDef);

    return mapping && bool(mapping->expand);
}

std::vector<ParityVariant>
curated(const std::vector<ParityVariant>& all,
        const MtlxBackend& backend)
{
    std::map<std::string, std::map<std::string, const ParityVariant*>> byFamily;
    for (const ParityVariant& variant : all) {
        byFamily[variant.category].emplace(variant.type, &variant);
    }
    std::vector<ParityVariant> chosen;
    for (const auto& family : byFamily) {
        const ParityVariant* pick = family.second.begin()->second;
        for (const char* type : { "float", "vector3", "color3" }) {
            const auto found = family.second.find(type);
            if (found != family.second.end()) {
                pick = found->second;
            }
        }
        chosen.push_back(*pick);
        if (expanded(backend, pick->nodeDef)) {
            continue;
        }
        for (const ParityVariant& variant : all) {
            if (variant.category == family.first && variant.nodeDef != pick->nodeDef && expanded(backend, variant.nodeDef)) {
                chosen.push_back(variant);
            }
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
        } else if (type == "integer" && input->hasAttribute("enumvalues")) {
            parityCase->inputs[input->getName()] = MtlxParity::Binding::constant(nonDefaultEnumValue(input));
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
parityListPath()
{
    return std::string(NATRON_TESTS_FIXTURES_DIR) + "/mtlx/parity-exceptions-moonray.json";
}

// "exceptions" names the nodedefs accepted to differ and why; "tolerances" widens the tolerance of
// a nodedef whose MoonRay shader computes in a different but equivalent way; "strayPixels" lets a
// nodedef differ on that many pixels, with the reason, where only an edge is computed otherwise;
// "caseExceptions" accepts a nodedef to differ in the named cases ("defaults", "non-default inputs") only.
bool
loadParityList(Exceptions* exceptions,
               CaseExceptions* caseExceptions,
               MtlxParity::Tolerances* tolerances)
{
    std::ifstream in(parityListPath(), std::ios::binary);
    if (!in) {
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(text.data(), static_cast<int>(text.size())));
    const QJsonObject entries = document.object().value(QStringLiteral("exceptions")).toObject();
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        (*exceptions)[it.key().toStdString()] = it.value().toString().toStdString();
    }
    const QJsonObject partial = document.object().value(QStringLiteral("caseExceptions")).toObject();
    for (auto it = partial.begin(); it != partial.end(); ++it) {
        const QJsonObject entry = it.value().toObject();
        CaseException& exception = (*caseExceptions)[it.key().toStdString()];
        exception.reason = entry.value(QStringLiteral("reason")).toString().toStdString();
        const QJsonArray names = entry.value(QStringLiteral("cases")).toArray();
        for (const QJsonValue& name : names) {
            exception.cases.insert(name.toString().toStdString());
        }
    }
    const QJsonObject widened = document.object().value(QStringLiteral("tolerances")).toObject();
    for (auto it = widened.begin(); it != widened.end(); ++it) {
        tolerances->perNode[it.key().toStdString()] = it.value().toDouble(kTolerance);
    }
    const QJsonObject stray = document.object().value(QStringLiteral("strayPixels")).toObject();
    for (auto it = stray.begin(); it != stray.end(); ++it) {
        tolerances->strayPixels[it.key().toStdString()] = it.value().toObject().value(QStringLiteral("pixels")).toInt();
    }

    return document.isObject();
}

// Excepted as a whole, or failing only in cases its caseExceptions entry names.
bool
isAccepted(const std::string& nodeDef,
           const Exceptions& accepted,
           const CaseExceptions& acceptedCases,
           const std::map<std::string, std::set<std::string>>& failingCases)
{
    if (accepted.count(nodeDef) != 0) {
        return true;
    }
    const CaseExceptions::const_iterator partial = acceptedCases.find(nodeDef);
    const std::map<std::string, std::set<std::string>>::const_iterator failed = failingCases.find(nodeDef);
    if (partial == acceptedCases.end() || failed == failingCases.end()) {
        return false;
    }
    for (const std::string& name : failed->second) {
        if (partial->second.cases.count(name) == 0) {
            return false;
        }
    }

    return true;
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

class MtlxParityMoonRayTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        _tolerances.fallback = kTolerance;
        // The card's DwaBaseMaterial emits nothing for a negative emission value.
        _tolerances.negativeShownAsZero = true;
        std::map<std::string, PXR_NS::VtValue> settings;
        settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(1);
        // The reference evaluates at pixel centres, so the pixel filter must not spread or jitter the sample.
        settings["moonray:sceneVariable:pixel_filter"] = PXR_NS::VtValue(PXR_NS::TfToken("box"));
        settings["moonray:sceneVariable:pixel_filter_width"] = PXR_NS::VtValue(1e-3f);
        HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    // Empty on a match, otherwise what differs. The cards' nodes are dropped after each case so that
    // a sweep does not grow the project by three nodes per render.
    std::string run(const MtlxParity::Case& parityCase)
    {
        const MtlxParity::Comparison comparison = MtlxParity::compareThroughUSDRender(evaluator(), getApp(), parityCase, kMoonRayRendererId, _tolerances);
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

    MtlxParity::Tolerances _tolerances;
};
} // namespace

TEST_F(MtlxParityMoonRayTest, AConstantCardMatchesItsReference)
{
    if (!ready()) {
        return;
    }
    MtlxParity::Case parityCase;
    parityCase.nodeDef = "ND_constant_color3";
    parityCase.inputs["value"] = MtlxParity::Binding::constant("0.25, 0.5, 0.75");
    parityCase.grid.width = kGridSize;
    parityCase.grid.height = kGridSize;
    const std::string difference = run(parityCase);
    EXPECT_TRUE(difference.empty()) << "the card's unlit surface and a translated constant do not reach MoonRay unchanged, so no other case can pass: " << difference;
}

// The curated variants, or every type variant with NATRON_MTLX_PARITY_FULL=1, each at its defaults
// and at one set of non-default inputs.
TEST_F(MtlxParityMoonRayTest, EveryTranslatedAtomicNodeMatchesItsReferenceOrIsAnAcceptedException)
{
    if (!ready()) {
        return;
    }
    const std::shared_ptr<const MtlxBackend> backend = MtlxSceneIndex::makeBackend(kMtlxMoonRayRenderer);
    ASSERT_TRUE(backend != nullptr);
    Exceptions accepted;
    CaseExceptions acceptedCases;
    ASSERT_TRUE(loadParityList(&accepted, &acceptedCases, &_tolerances)) << "cannot read " << parityListPath();

    const std::vector<ParityVariant> all = translatedAtomics(*backend);
    ASSERT_FALSE(all.empty());
    const std::vector<ParityVariant> variants = fullSweep() ? all : curated(all, *backend);

    std::map<std::string, std::string> failures;
    std::map<std::string, std::set<std::string>> failingCases;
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
                if (!difference.empty()) {
                    failingCases[variant.nodeDef].insert(set.first);
                }
                if (!difference.empty() && failures.count(variant.nodeDef) == 0) {
                    failures[variant.nodeDef] = std::string(set.first) + (output.empty() ? "" : ", output " + output) + ": " + difference;
                }
            }
        }
    }

    const std::filesystem::path reportPath = std::filesystem::current_path() / "mtlx-parity-moonray.txt";
    std::ofstream report(reportPath);
    report << cases << " cases over " << variants.size() << " nodedefs (" << (fullSweep() ? "full" : "curated") << " sweep)\n";
    for (const std::string& name : ran) {
        const auto failed = failures.find(name);
        const bool listed = isAccepted(name, accepted, acceptedCases, failingCases);
        report << (failed == failures.end() ? "match " : (listed ? "excepted " : "MISMATCH ")) << name << " (tolerance " << _tolerances.of(name) << ")";
        if (failed != failures.end()) {
            report << ": " << failed->second;
        }
        report << '\n';
    }

    std::string unexpected;
    std::string stale;
    for (const auto& failure : failures) {
        if (!isAccepted(failure.first, accepted, acceptedCases, failingCases)) {
            unexpected += "    " + jsonString(failure.first) + ": " + jsonString(failure.second) + ",\n";
        }
    }
    for (const auto& entry : accepted) {
        if (ran.count(entry.first) != 0 && failures.count(entry.first) == 0) {
            stale += "    " + jsonString(entry.first) + '\n';
        }
    }
    for (const auto& entry : acceptedCases) {
        if (ran.count(entry.first) == 0) {
            continue;
        }
        const std::set<std::string>& failed = failingCases[entry.first];
        for (const std::string& name : entry.second.cases) {
            if (failed.count(name) == 0) {
                stale += "    " + jsonString(entry.first) + " case " + jsonString(name) + '\n';
            }
        }
    }
    EXPECT_TRUE(unexpected.empty()) << "nodedefs that differ from the MaterialX reference and are not in " << parityListPath()
                                    << "; entries to add to \"exceptions\" once accepted, or a wider entry in \"tolerances\":\n"
                                    << unexpected;
    EXPECT_TRUE(stale.empty()) << "nodedefs listed in " << parityListPath() << " that now match; entries to remove:\n"
                               << stale;
}
