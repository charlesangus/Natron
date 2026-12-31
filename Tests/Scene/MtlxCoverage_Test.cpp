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

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayExpansions.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRaySurfaces.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXCOVERAGE_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#include <pxr/usd/sdf/path.h>
#ifdef NATRON_MTLXCOVERAGE_TEST_RESTORE_EMIT
#undef NATRON_MTLXCOVERAGE_TEST_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

typedef std::map<std::string, std::string> Unsupported;

// A nodedef the backend translates only under a condition the per-nodedef question cannot see.
// readBy, when not empty, names the only nodedefs whose nodes may read it, and is checked against
// the backend's mapping; a condition with no readBy is checked only for translating at all.
struct Conditional {
    std::string condition;
    std::set<std::string> readBy;
};

typedef std::map<std::string, Conditional> ConditionalList;

const char* const kTestBackendContext = "natron_test_coverage";

// Display names the production backends register under; one of these registered without a list is
// a failure, where any other registered renderer is a test's own stand-in.
const char* const kProductionRenderers[] = { "Cycles", "Moonray" };

bool
isProductionRenderer(const std::string& renderer)
{
    for (const char* name : kProductionRenderers) {
        if (renderer == name) {
            return true;
        }
    }
    return false;
}

// Takes every nodedef as atomic except the blur family, which it rejects as a category the way the
// production backends must: blur's nodegraph reduces to a pass-through that would translate silently.
class CoverageTestBackend : public MtlxBackend {
public:
    CoverageTestBackend()
        : MtlxBackend(kTestBackendContext)
    {
        reject("blur");
    }

    bool isAtomic(const std::string& nodeDef) const override
    {
        return nodeDef.compare(0, 8, "ND_blur_") != 0;
    }
};

std::string
listPath(const std::string& context)
{
    return std::string(NATRON_TESTS_FIXTURES_DIR) + "/mtlx/coverage-" + context + ".json";
}

// The MoonRay backend maps these directly with an expansion that always fails, so that a material
// using one falls back with the reason in its warning. supports() only sees the mapping, so they
// are moved to the unsupported side here. ND_surface is not among them: it fails only when nothing
// upstream is a lama lobe or emission, and translates otherwise.
void
addAlwaysFailing(const MtlxBackend& backend,
                 Unsupported* unsupported,
                 std::vector<std::string>* supported)
{
    if (backend.context() != kMtlxMoonRayContext) {
        return;
    }
    Unsupported failing;
    for (const MtlxMoonRayUnsupportedSurface& surface : mtlxMoonRayUnsupportedSurfaces()) {
        failing[surface.nodeDef] = surface.reason;
    }
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string type = nodeDef->getType();
        if (type == "string" || type == "filename") {
            failing[nodeDef->getQualifiedName(nodeDef->getName())] = kMtlxMoonRayNoStringBinding;
        }
    }
    std::vector<std::string> remaining;
    for (const std::string& name : *supported) {
        const auto entry = failing.find(name);
        if (entry == failing.end()) {
            remaining.push_back(name);
        } else {
            (*unsupported)[name] = entry->second;
        }
    }
    supported->swap(remaining);
}

// With no DSO on RDL2_DSO_PATH the backend translates almost nothing, which says nothing about its
// list.
bool
moonRayClassesOrSkip()
{
    if (!mtlxMoonRayInstalledShaderClasses().empty()) {
        return true;
    }
    const char* reason = "RDL2_DSO_PATH holds no MoonRay ND_* shader, so the MoonRay backend is not checked";
    const char* require = std::getenv("NATRON_TEST_REQUIRE_MOONRAY");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << "NATRON_TEST_REQUIRE_MOONRAY=1 but " << reason;
    } else {
        std::printf("[  SKIPPED ] %s\n", reason);
    }
    return false;
}

bool
loadList(const std::string& path,
         Unsupported* list,
         ConditionalList* conditional = nullptr)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(text.data(), static_cast<int>(text.size())));
    const QJsonObject entries = document.object().value(QStringLiteral("unsupported")).toObject();
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        (*list)[it.key().toStdString()] = it.value().toString().toStdString();
    }
    if (conditional) {
        const QJsonObject conditions = document.object().value(QStringLiteral("conditional")).toObject();
        for (auto it = conditions.begin(); it != conditions.end(); ++it) {
            Conditional entry;
            entry.condition = it.value().toObject().value(QStringLiteral("condition")).toString().toStdString();
            const QJsonArray readers = it.value().toObject().value(QStringLiteral("readBy")).toArray();
            for (const QJsonValue& reader : readers) {
                entry.readBy.insert(reader.toString().toStdString());
            }
            (*conditional)[it.key().toStdString()] = std::move(entry);
        }
    }
    return document.isObject();
}

Unsupported
unsupportedNodeDefs(const MtlxBackend& backend,
                    std::vector<std::string>* supported)
{
    const MtlxLibrary& library = MtlxLibrary::standard();
    const MtlxTranslator translator(backend, library);
    Unsupported result;
    for (const MaterialX::NodeDefPtr& nodeDef : library.document()->getNodeDefs()) {
        const std::string name = nodeDef->getQualifiedName(nodeDef->getName());
        const MtlxSupport support = translator.supports(nodeDef);
        if (support.supported) {
            supported->push_back(name);
        } else {
            result[name] = support.reason;
        }
    }
    addAlwaysFailing(backend, &result, supported);
    return result;
}

std::vector<std::string>
compare(const Unsupported& known,
        const Unsupported& actual)
{
    std::vector<std::string> failures;
    for (const auto& entry : actual) {
        if (known.count(entry.first) == 0) {
            failures.push_back("nodedef " + entry.first + " does not translate (" + entry.second + ") and is not in the known-unsupported list");
        }
    }
    for (const auto& entry : known) {
        if (actual.count(entry.first) == 0) {
            failures.push_back("nodedef " + entry.first + " is in the known-unsupported list but now translates");
        }
    }
    return failures;
}

// The translating nodedefs the backend maps to a native form that its readers alone may consume.
ConditionalList
readerRestricted(const MtlxBackend& backend,
                 const std::vector<std::string>& supported)
{
    ConditionalList restricted;
    for (const std::string& name : supported) {
        const MtlxNodeMapping* mapping = backend.mapping(name);
        if (mapping && !mapping->readers.empty()) {
            restricted[name].readBy = mapping->readers;
        }
    }
    return restricted;
}

// Every nodedef the backend restricts to readers needs an entry naming those readers, and every
// entry must translate, so an entry can be neither dropped nor left stale.
std::vector<std::string>
compareConditional(const ConditionalList& known,
                   const ConditionalList& restricted,
                   const std::vector<std::string>& supported)
{
    const std::set<std::string> translating(supported.begin(), supported.end());
    std::vector<std::string> failures;
    for (const auto& entry : restricted) {
        const auto listed = known.find(entry.first);
        if (listed == known.end()) {
            failures.push_back("nodedef " + entry.first + " translates only when read by a listed nodedef and is not in the conditional list");
        } else if (listed->second.readBy != entry.second.readBy) {
            failures.push_back("nodedef " + entry.first + " is listed as read by other nodedefs than the backend maps");
        }
    }
    for (const auto& entry : known) {
        if (translating.count(entry.first) == 0) {
            failures.push_back("nodedef " + entry.first + " is in the conditional list but does not translate");
        } else if (entry.second.condition.empty()) {
            failures.push_back("nodedef " + entry.first + " is in the conditional list without a condition");
        } else if (!entry.second.readBy.empty() && restricted.count(entry.first) == 0) {
            failures.push_back("nodedef " + entry.first + " is in the conditional list with readers but the backend does not restrict it");
        }
    }
    return failures;
}

void
writeReport(const std::string& context,
            const Unsupported& unsupported,
            const std::vector<std::string>& supported)
{
    const std::filesystem::path path = std::filesystem::current_path() / ("mtlx-coverage-" + context + ".txt");
    std::ofstream out(path);
    out << "backend " << context << ": " << supported.size() << " nodedefs translate, " << unsupported.size() << " do not\n";
    for (const auto& entry : unsupported) {
        out << "unsupported " << entry.first << ": " << entry.second << '\n';
    }
    for (const std::string& name : supported) {
        out << "supported " << name << '\n';
    }
}

std::string
join(const std::vector<std::string>& lines)
{
    std::string text;
    for (const std::string& line : lines) {
        text += line + '\n';
    }
    return text;
}

std::string
jsonString(const std::string& text)
{
    std::string quoted = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            quoted += '\\';
        }
        quoted += c;
    }

    return quoted + '"';
}

// What to paste into the list's "unsupported" object and which names to delete from it, so a run
// that fails on a stale list says the whole fix at once.
std::string
listFix(const Unsupported& known,
        const Unsupported& actual)
{
    std::string add;
    std::string remove;
    for (const auto& entry : actual) {
        if (known.count(entry.first) == 0) {
            add += "    " + jsonString(entry.first) + ": " + jsonString(entry.second) + ",\n";
        }
    }
    for (const auto& entry : known) {
        if (actual.count(entry.first) == 0) {
            remove += "    " + jsonString(entry.first) + '\n';
        }
    }
    std::string fix;
    if (!add.empty()) {
        fix += "entries to add to \"unsupported\":\n" + add;
    }
    if (!remove.empty()) {
        fix += "entries to remove from \"unsupported\":\n" + remove;
    }

    return fix;
}

void
checkBackend(const MtlxBackend& backend,
             const std::string& list)
{
    Unsupported known;
    ConditionalList conditional;
    ASSERT_TRUE(loadList(list, &known, &conditional)) << "cannot read the known-unsupported list " << list;
    std::vector<std::string> supported;
    const Unsupported actual = unsupportedNodeDefs(backend, &supported);
    writeReport(backend.context(), actual, supported);
    EXPECT_FALSE(supported.empty());
    std::vector<std::string> failures = compare(known, actual);
    const std::vector<std::string> conditionFailures = compareConditional(conditional, readerRestricted(backend, supported), supported);
    failures.insert(failures.end(), conditionFailures.begin(), conditionFailures.end());
    // MoonRay's mapping carries no reader restriction for this nodedef, so only the list can say it
    // translates conditionally.
    if (backend.context() == kMtlxMoonRayContext && conditional.count("ND_heighttonormal_vector3") == 0) {
        failures.push_back("nodedef ND_heighttonormal_vector3 translates only from a height that comes from UVs and is not in the conditional list");
    }
    EXPECT_TRUE(failures.empty()) << "backend " << backend.context() << " (" << list << "):\n"
                                  << join(failures) << listFix(known, actual);
}

} // namespace

TEST(MtlxCoverage, TestBackendMatchesItsKnownUnsupportedList)
{
    const CoverageTestBackend backend;
    checkBackend(backend, listPath(kTestBackendContext));
}

TEST(MtlxCoverage, RegisteredBackendsMatchTheirKnownUnsupportedLists)
{
    for (const std::string& renderer : MtlxSceneIndex::registeredRenderers()) {
        const std::shared_ptr<const MtlxBackend> backend = MtlxSceneIndex::makeBackend(renderer);
        if (!backend) {
            continue;
        }
        if ((backend->context() == kMtlxMoonRayContext) && !moonRayClassesOrSkip()) {
            continue;
        }
        const std::string list = listPath(backend->context());
        Unsupported probe;
        if (!loadList(list, &probe) && !isProductionRenderer(renderer)) {
            continue;
        }
        checkBackend(*backend, list);
    }
}

TEST(MtlxCoverage, DroppingAListedNodeDefFailsNamingIt)
{
    const CoverageTestBackend backend;
    Unsupported known;
    ASSERT_TRUE(loadList(listPath(kTestBackendContext), &known));
    ASSERT_FALSE(known.empty());
    const std::string dropped = known.begin()->first;
    known.erase(dropped);

    std::vector<std::string> supported;
    const std::vector<std::string> failures = compare(known, unsupportedNodeDefs(backend, &supported));
    ASSERT_FALSE(failures.empty());
    EXPECT_NE(std::string::npos, join(failures).find(dropped));
}

TEST(MtlxCoverage, ListingATranslatingNodeDefFails)
{
    const CoverageTestBackend backend;
    Unsupported known;
    ASSERT_TRUE(loadList(listPath(kTestBackendContext), &known));
    known["ND_add_float"] = "stale entry";

    std::vector<std::string> supported;
    const std::vector<std::string> failures = compare(known, unsupportedNodeDefs(backend, &supported));
    ASSERT_FALSE(failures.empty());
    EXPECT_NE(std::string::npos, join(failures).find("ND_add_float"));
}

namespace {
// Reads ND_heighttonormal_vector3 only in a normalmap, as the Cycles backend does.
class ReaderRestrictedTestBackend : public CoverageTestBackend {
public:
    ReaderRestrictedTestBackend()
    {
        MtlxNodeMapping restricted;
        restricted.readers = { "ND_normalmap_float" };
        map("ND_heighttonormal_vector3", std::move(restricted));
    }
};

ConditionalList
heightToNormalEntry()
{
    ConditionalList list;
    list["ND_heighttonormal_vector3"].condition = "read by a normalmap";
    list["ND_heighttonormal_vector3"].readBy = { "ND_normalmap_float" };
    return list;
}
} // namespace

TEST(MtlxCoverage, ReaderRestrictedNodeDefTranslatesAndMatchesItsConditionalEntry)
{
    const ReaderRestrictedTestBackend backend;
    std::vector<std::string> supported;
    unsupportedNodeDefs(backend, &supported);
    const ConditionalList restricted = readerRestricted(backend, supported);
    ASSERT_EQ(1u, restricted.count("ND_heighttonormal_vector3"));
    EXPECT_TRUE(compareConditional(heightToNormalEntry(), restricted, supported).empty());
}

TEST(MtlxCoverage, DroppingTheConditionalEntryFailsNamingIt)
{
    const ReaderRestrictedTestBackend backend;
    std::vector<std::string> supported;
    unsupportedNodeDefs(backend, &supported);
    const std::vector<std::string> failures = compareConditional(ConditionalList(), readerRestricted(backend, supported), supported);
    ASSERT_FALSE(failures.empty());
    EXPECT_NE(std::string::npos, join(failures).find("ND_heighttonormal_vector3"));
}

TEST(MtlxCoverage, ConditionalEntryWithOtherReadersFails)
{
    const ReaderRestrictedTestBackend backend;
    std::vector<std::string> supported;
    unsupportedNodeDefs(backend, &supported);
    ConditionalList list = heightToNormalEntry();
    list["ND_heighttonormal_vector3"].readBy = { "ND_mix_vector3" };
    EXPECT_FALSE(compareConditional(list, readerRestricted(backend, supported), supported).empty());
}

TEST(MtlxCoverage, ConditionalEntryForAPlainSupportedNodeDefFails)
{
    const ReaderRestrictedTestBackend backend;
    std::vector<std::string> supported;
    unsupportedNodeDefs(backend, &supported);
    ConditionalList list = heightToNormalEntry();
    list["ND_add_float"].condition = "stale";
    list["ND_add_float"].readBy = { "ND_normalmap_float" };
    const std::vector<std::string> failures = compareConditional(list, readerRestricted(backend, supported), supported);
    ASSERT_FALSE(failures.empty());
    EXPECT_NE(std::string::npos, join(failures).find("ND_add_float"));
}

TEST(MtlxCoverage, ConditionalEntryForAnUnsupportedNodeDefFails)
{
    const CoverageTestBackend backend;
    std::vector<std::string> supported;
    unsupportedNodeDefs(backend, &supported);
    ConditionalList list;
    list["ND_blur_float"].condition = "stale";
    const std::vector<std::string> failures = compareConditional(list, ConditionalList(), supported);
    ASSERT_FALSE(failures.empty());
    EXPECT_NE(std::string::npos, join(failures).find("ND_blur_float"));
}

namespace {
// The per-nodedef question cannot see an EDF or VDF that translates alone and fails under its root:
// the root's expansion is what carries the closure on. These networks put each one under ND_surface
// or ND_volume, with a uniform EDF or an absorption VDF behind every closure input, so a root that
// stops taking one shows up here, not as a material that falls back at render time.
std::set<std::string>
rootClasses()
{
    return { "ND_surface", "ND_mix_color3", "ND_add_color3", "ND_multiply_color3FA", "ND_multiply_color3" };
}

bool
closureTranslatesUnder(const MaterialX::NodeDefPtr& closure,
                       const std::string& closureType,
                       const std::string& leaf,
                       const std::string& root,
                       const std::string& rootInput,
                       const std::string& terminal)
{
    const std::string name = closure->getQualifiedName(closure->getName());
    HdMaterialNetwork2 network;
    HdMaterialNode2 rootNode;
    rootNode.nodeTypeId = TfToken(root);
    network.nodes[SdfPath("/Mat/Root")] = rootNode;
    HdMaterialNode2 node;
    node.nodeTypeId = TfToken(name);
    network.nodes[SdfPath("/Mat/Closure")] = node;
    // A weight or mix left at a default of 0 or 1 folds the probed combiner away before the backend
    // sees it, so every weight is authored at a value that keeps it in the graph.
    for (const MaterialX::InputPtr& input : closure->getActiveInputs()) {
        if (input->getType() == "float") {
            network.nodes[SdfPath("/Mat/Closure")].parameters[TfToken(input->getName())] = VtValue(0.5f);
        } else if (input->getType() == "color3") {
            network.nodes[SdfPath("/Mat/Closure")].parameters[TfToken(input->getName())] = VtValue(GfVec3f(0.5f, 0.5f, 0.5f));
        }
    }
    int index = 0;
    for (const MaterialX::InputPtr& input : closure->getActiveInputs()) {
        if (input->getType() != closureType) {
            continue;
        }
        const std::string source = "/Mat/Leaf" + std::to_string(index++);
        HdMaterialNode2 leafNode;
        leafNode.nodeTypeId = TfToken(leaf);
        network.nodes[SdfPath(source)] = leafNode;
        network.nodes[SdfPath("/Mat/Closure")].inputConnections[TfToken(input->getName())] = { HdMaterialConnection2 { SdfPath(source), TfToken("out") } };
    }
    network.nodes[SdfPath("/Mat/Root")].inputConnections[TfToken(rootInput)] = { HdMaterialConnection2 { SdfPath("/Mat/Closure"), TfToken("out") } };
    network.terminals[TfToken(terminal)] = HdMaterialConnection2 { SdfPath("/Mat/Root"), TfToken("out") };
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    return MtlxTranslator(*mtlxMoonRayBackend(rootClasses()), MtlxLibrary::standard()).translate(&networkInterface).translated();
}
} // namespace

TEST(MtlxCoverage, MoonRayEdfsTranslateUnderASurfaceAndVdfsUnderAVolume)
{
    Unsupported known;
    ASSERT_TRUE(loadList(listPath(kMtlxMoonRayContext), &known));
    int checked = 0;
    for (const MaterialX::NodeDefPtr& closure : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string type = closure->getType();
        const std::string name = closure->getQualifiedName(closure->getName());
        const bool listed = known.count(name) != 0;
        bool translates = false;
        if (type == "EDF") {
            translates = closureTranslatesUnder(closure, "EDF", "ND_uniform_edf", "ND_surface", "edf", "surface");
        } else if (type == "VDF") {
            translates = closureTranslatesUnder(closure, "VDF", "ND_absorption_vdf", "ND_volume", "vdf", "volume");
        } else {
            continue;
        }
        ++checked;
        EXPECT_EQ(!listed, translates) << name << (listed ? " is listed unsupported but translates under its root" : " does not translate under its root and is not listed unsupported");
    }
    EXPECT_GT(checked, 0);
}
