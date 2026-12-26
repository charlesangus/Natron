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

// Rule for anyone adding a knob: the label is the readable form of the script name
// (matrixSize -> "Matrix Size", base_color -> "Base Color"); a group or page prefix of the name may be
// dropped from the label. Acronyms are read from upper case only (UVScale -> "UV Scale"), so a
// lowercase acronym in a name such as specular_ior reads "Specular Ior".
// A knob that cannot follow the rule needs an entry in KnobLabelExemptions.txt of the form
// "<pluginId|preferences> <knobName> reason: <text>" with a written reason. An exemption that no
// longer mismatches, or that is not a "reason: <text>" line, fails the test.

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDLensDistortion.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Serialization/NodeSerialization.h"

#define NATRON_NATIVE_REGISTRY_HEADERS
#include "NativeRegistryAll.inc"
#undef NATRON_NATIVE_REGISTRY_HEADERS

NATRON_NAMESPACE_USING

namespace {

const char* const kPreferencesId = "preferences";
const char* const kReasonPrefix = "reason:";
const char* const kForbiddenLabelWords[] = { "nuke", "houdini", "higx" };

struct Mismatch {
    std::string owner;
    std::string name;
    std::string label;
    std::string expected;
};

struct Exemption {
    std::string owner;
    std::string name;
    std::string note;
    bool used;
};

// True when name[i] is the 'D' of a dimension suffix such as the one in "viewer3DSnap".
bool
isDimensionD(const std::string& name, std::size_t i)
{
    if (name[i] != 'D' || i == 0 || !std::isdigit((unsigned char)name[i - 1])) {
        return false;
    }

    return (i + 1 == name.size()) || std::isupper((unsigned char)name[i + 1]) || (name[i + 1] == '_');
}

std::string
readableName(const std::string& name)
{
    std::string out;
    const std::size_t n = name.size();
    bool startOfWord = true;
    bool underscoreBreak = false;

    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char c = (unsigned char)name[i];
        if (c == '_') {
            underscoreBreak = true;
            continue;
        }
        if (underscoreBreak) {
            underscoreBreak = false;
            if (!out.empty()) {
                out += ' ';
            }
            startOfWord = true;
        } else if (i > 0) {
            const unsigned char prev = (unsigned char)name[i - 1];
            bool split = false;
            if (std::isdigit(c) && std::isalpha(prev)) {
                std::size_t j = i;
                while (j < n && std::isdigit((unsigned char)name[j])) {
                    ++j;
                }
                split = (j < n) && isDimensionD(name, j);
            } else if (isDimensionD(name, i)) {
                split = false;
            } else if (std::isupper(c)) {
                if (std::islower(prev) || std::isdigit(prev)) {
                    split = true;
                } else if (std::isupper(prev) && (i + 1 < n) && std::islower((unsigned char)name[i + 1])) {
                    const bool pluralAcronym = (name[i + 1] == 's') && ((i + 2 == n) || std::isupper((unsigned char)name[i + 2]) || std::isdigit((unsigned char)name[i + 2]));
                    split = !pluralAcronym;
                }
            }
            if (split) {
                out += ' ';
                startOfWord = true;
            }
        }
        out += (char)(startOfWord ? std::toupper(c) : c);
        startOfWord = false;
    }

    return out;
}

std::string
squashed(const std::string& s)
{
    std::string out;
    for (const char c : s) {
        if (c != ' ') {
            out += (char)std::tolower((unsigned char)c);
        }
    }

    return out;
}

// A knob in a group or page may drop a leading prefix that repeats the group's or page's name.
bool
labelMatchesName(const std::string& label, const std::string& name, const std::vector<std::pair<std::string, std::string>>& ancestors)
{
    if (label == readableName(name)) {
        return true;
    }
    const std::string lowerName = squashed(name);
    for (const std::pair<std::string, std::string>& a : ancestors) {
        const std::string candidates[2] = { a.first, a.second };
        for (const std::string& c : candidates) {
            const std::string prefix = squashed(c);
            if (prefix.empty() || prefix.size() >= lowerName.size() || lowerName.compare(0, prefix.size(), prefix) != 0) {
                continue;
            }
            // Strip the same number of name characters the prefix spans, ignoring spaces in the prefix.
            std::size_t cut = 0;
            std::size_t matched = 0;
            while (cut < name.size() && matched < prefix.size()) {
                if (name[cut] != ' ') {
                    ++matched;
                }
                ++cut;
            }
            const std::string rest = name.substr(cut);
            if (rest.empty() || !(std::isupper((unsigned char)rest[0]) || std::isdigit((unsigned char)rest[0]))) {
                continue;
            }
            if (label == readableName(rest)) {
                return true;
            }
        }
    }

    return false;
}

void
collectMismatches(const std::string& owner, const std::vector<KnobIPtr>& knobs, std::vector<Mismatch>* out)
{
    for (const KnobIPtr& knob : knobs) {
        if (!knob || dynamic_cast<KnobSeparator*>(knob.get())) {
            continue;
        }
        const std::string name = knob->getName();
        const std::string label = knob->getLabel();
        if (name.empty() || label.empty()) {
            continue;
        }
        const std::string expected = readableName(name);
        std::vector<std::pair<std::string, std::string>> ancestors;
        KnobIPtr parent = knob->getParentKnob();
        for (int depth = 0; parent && depth < 32; ++depth) {
            ancestors.push_back(std::make_pair(parent->getName(), parent->getLabel()));
            parent = parent->getParentKnob();
        }
        if (!labelMatchesName(label, name, ancestors)) {
            Mismatch m;
            m.owner = owner;
            m.name = name;
            m.label = label;
            m.expected = expected;
            out->push_back(m);
        }
    }
}

// Labels never name other applications.
std::string
forbiddenWordIn(const std::string& label)
{
    std::string lower;
    for (const char c : label) {
        lower += (char)std::tolower((unsigned char)c);
    }
    for (const char* const word : kForbiddenLabelWords) {
        if (lower.find(word) != std::string::npos) {
            return word;
        }
    }

    return std::string();
}

void
collectForbiddenLabels(const std::string& owner, const std::vector<KnobIPtr>& knobs, std::vector<Mismatch>* out)
{
    for (const KnobIPtr& knob : knobs) {
        if (!knob) {
            continue;
        }
        const std::string word = forbiddenWordIn(knob->getLabel());
        if (!word.empty()) {
            Mismatch m;
            m.owner = owner;
            m.name = knob->getName();
            m.label = knob->getLabel();
            m.expected = word;
            out->push_back(m);
        }
    }
}

std::string
exemptionKey(const std::string& owner, const std::string& name)
{
    return owner + " " + name;
}

std::string
trim(const std::string& s)
{
    const std::size_t b = s.find_first_not_of(" \t\r");
    if (b == std::string::npos) {
        return std::string();
    }
    const std::size_t e = s.find_last_not_of(" \t\r");

    return s.substr(b, e - b + 1);
}

std::vector<Exemption>
readExemptions()
{
    std::vector<Exemption> list;
    std::ifstream in(NATRON_TESTS_FIXTURES_DIR "/../Native/KnobLabelExemptions.txt");
    std::string line;

    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        std::istringstream ss(line);
        Exemption e;
        e.used = false;
        ss >> e.owner >> e.name;
        std::getline(ss, e.note);
        e.note = trim(e.note);
        list.push_back(e);
    }

    return list;
}

// USDCamera and USDLensDistortion build the lens model knobs from the same table as
// LensDistortion and must keep its names and labels, so they share its exemptions.
std::string
exemptionOwner(const std::string& owner, const std::string& name)
{
    if (owner != PLUGINID_NATRON_USDCAMERA && owner != PLUGINID_NATRON_USDLENSDISTORTION) {
        return owner;
    }
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        if (name == def.name) {
            return "LensDistortion";
        }
    }

    return owner;
}

std::string
quoted(const std::string& s)
{
    return "\"" + s + "\"";
}

} // namespace

class KnobLabelsTest
    : public BaseTest {
};

TEST(KnobLabelsReadableName, FollowsTheRule)
{
    EXPECT_EQ("Matrix Size", readableName("matrixSize"));
    EXPECT_EQ("Blur RGB", readableName("blurRGB"));
    EXPECT_EQ("Size2", readableName("size2"));
    EXPECT_EQ("X", readableName("x"));
    EXPECT_EQ("Uv Scale", readableName("uvScale"));
    EXPECT_EQ("UV Scale", readableName("UVScale"));
    EXPECT_EQ("Mix", readableName("mix"));
    EXPECT_EQ("Size2 Value", readableName("size2Value"));
    EXPECT_EQ("AOVs", readableName("AOVs"));
    EXPECT_EQ("Custom AOVs", readableName("customAOVs"));
    EXPECT_EQ("Num AOVs Max", readableName("numAOVsMax"));
    EXPECT_EQ("Num AOVs2", readableName("numAOVs2"));
    EXPECT_EQ("Viewer 3D Snap", readableName("viewer3DSnap"));
    EXPECT_EQ("Native 3D Nodes Color", readableName("native3DNodesColor"));
    EXPECT_EQ("Usd 3D Nodes Color", readableName("usd3DNodesColor"));
    EXPECT_EQ("USD 3D Nodes Color", readableName("USD3DNodesColor"));
    EXPECT_EQ("Show 3D", readableName("show3D"));
    EXPECT_EQ("Show 3D View", readableName("show3DView"));
    EXPECT_EQ("Size2 X", readableName("size2X"));
    EXPECT_EQ("Base Color", readableName("base_color"));
    EXPECT_EQ("Transmission Dispersion Abbe Number", readableName("transmission_dispersion_abbe_number"));
    EXPECT_EQ("Specular Ior", readableName("specular_ior"));
    EXPECT_EQ("Tde4 Curvature X", readableName("tde4_Curvature_X"));
    EXPECT_EQ("Enable Mask Mask", readableName("enableMask_Mask"));
    EXPECT_EQ("Coat 3D Normal", readableName("coat_3D_normal"));
    EXPECT_EQ("Pt A", readableName("_pt__a_"));
}

TEST(KnobLabelsForbiddenWords, NamesNoOtherApplication)
{
    EXPECT_EQ("nuke", forbiddenWordIn("Nuke Compatible"));
    EXPECT_EQ("houdini", forbiddenWordIn("Like HOUDINI"));
    EXPECT_EQ("higx", forbiddenWordIn("higx point render"));
    EXPECT_EQ("", forbiddenWordIn("Matrix Size"));
}

TEST(KnobLabelsGroupPrefix, MatchesAncestorPrefix)
{
    std::vector<std::pair<std::string, std::string>> groups;
    groups.push_back(std::make_pair(std::string("shadows"), std::string("Shadows")));

    EXPECT_TRUE(labelMatchesName("Gamma", "shadowsGamma", groups));
    EXPECT_TRUE(labelMatchesName("Shadows Gamma", "shadowsGamma", groups));
    EXPECT_FALSE(labelMatchesName("Gamma", "midtonesGamma", groups));
    EXPECT_FALSE(labelMatchesName("Gamma", "shadowsGamma", std::vector<std::pair<std::string, std::string>>()));
    EXPECT_FALSE(labelMatchesName("", "shadows", groups));

    std::vector<std::pair<std::string, std::string>> spaced;
    spaced.push_back(std::make_pair(std::string("tone"), std::string("Tone Mapping")));
    EXPECT_TRUE(labelMatchesName("Curve", "toneMappingCurve", spaced));
    EXPECT_TRUE(labelMatchesName("Curve", "toneCurve", spaced));
}

TEST_F(KnobLabelsTest, LabelsMatchScriptNames)
{
    std::vector<std::string> ids;

#define NATRON_NATIVE_NODE(CLASS, HEADER)                                                     \
    {                                                                                         \
        EffectInstancePtr effect(CLASS::BuildEffect(NodePtr()));                              \
        const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(effect.get()); \
        if (native) {                                                                         \
            ids.push_back(std::string(native->nodeSpec()->id));                               \
        }                                                                                     \
    }
#include "NativeRegistryAll.inc"
#undef NATRON_NATIVE_NODE

    ids.push_back(PLUGINID_NATRON_ROTO);
    ids.push_back(PLUGINID_NATRON_ROTOPAINT);
    // Of the shader network nodes only Parameter is audited: the others' knobs are named after
    // their renderer's shader input tokens, which are not camelCase script names.
    ids.push_back(PLUGINID_NATRON_SHADERPARAMETER);

    std::vector<Mismatch> mismatches;
    std::vector<Mismatch> forbidden;

    for (const std::string& id : ids) {
        CreateNodeArgs args(id, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        if (id == PLUGINID_NATRON_MISSING_PLUGIN) {
            Serialization::NodeSerializationPtr missing = std::make_shared<Serialization::NodeSerialization>();
            missing->scriptName = "Missing1";
            missing->pluginID = "com.example.NotInstalled";
            args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, missing);
        }
        NodePtr node = getApp()->createNode(args);
        EXPECT_TRUE(bool(node)) << id;
        if (!node) {
            continue;
        }
        collectMismatches(id, node->getEffectInstance()->getKnobs_mt_safe(), &mismatches);
        collectForbiddenLabels(id, node->getEffectInstance()->getKnobs_mt_safe(), &forbidden);
    }

    const SettingsPtr settings = appPTR->getCurrentSettings();
    EXPECT_TRUE(bool(settings));
    if (settings) {
        collectMismatches(kPreferencesId, settings->getKnobs_mt_safe(), &mismatches);
        collectForbiddenLabels(kPreferencesId, settings->getKnobs_mt_safe(), &forbidden);
    }

    for (const Mismatch& m : forbidden) {
        ADD_FAILURE() << "KNOBLABELAPP " << m.owner << " " << m.name << " " << quoted(m.label) << " names " << m.expected;
    }

    const char* const auditPath = std::getenv("NATRON_KNOB_LABEL_AUDIT");
    if (auditPath && *auditPath) {
        std::ofstream audit(auditPath);
        for (const Mismatch& m : mismatches) {
            audit << m.owner << " " << m.name << " " << quoted(m.label) << " " << quoted(m.expected) << "\n";
        }

        return;
    }

    std::vector<Exemption> exemptions = readExemptions();
    std::map<std::string, std::size_t> index;
    for (std::size_t i = 0; i < exemptions.size(); ++i) {
        index[exemptionKey(exemptions[i].owner, exemptions[i].name)] = i;
        const std::string& note = exemptions[i].note;
        if (note.rfind(kReasonPrefix, 0) != 0 || trim(note.substr(std::string(kReasonPrefix).size())).empty()) {
            ADD_FAILURE() << "exemption " << exemptions[i].owner << " " << exemptions[i].name << " must be written as \"reason: <text>\" with a non-empty reason";
        }
    }

    std::ostringstream report;
    std::size_t unexempted = 0;
    for (const Mismatch& m : mismatches) {
        const std::map<std::string, std::size_t>::const_iterator it = index.find(exemptionKey(exemptionOwner(m.owner, m.name), m.name));
        if (it != index.end()) {
            exemptions[it->second].used = true;
            continue;
        }
        ++unexempted;
        report << "KNOBLABEL " << m.owner << " " << m.name << " " << quoted(m.label) << " " << quoted(m.expected) << "\n";
    }

    std::size_t stale = 0;
    for (const Exemption& e : exemptions) {
        if (!e.used) {
            ++stale;
            report << "KNOBLABELSTALE " << e.owner << " " << e.name << "\n";
        }
    }

    if (unexempted || stale) {
        std::cout << report.str() << std::flush;
    }
    EXPECT_EQ(std::size_t(0), unexempted) << "knobs whose label is not the readable form of their script name";
    EXPECT_EQ(std::size_t(0), stale) << "exemptions that no longer match a mismatching knob";
}
