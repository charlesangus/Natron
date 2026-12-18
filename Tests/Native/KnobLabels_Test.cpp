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

// Checks that every knob with a script name and a label shows the readable form of that name
// (matrixSize -> "Matrix Size") on every native node and in the preferences. Mismatches must be
// listed in KnobLabelExemptions.txt; an exemption that no longer mismatches, or that is neither
// "baseline" nor a "reason: ..." line, fails the test.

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
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Settings.h"

#define NATRON_NATIVE_REGISTRY_HEADERS
#include "NativeRegistryAll.inc"
#undef NATRON_NATIVE_REGISTRY_HEADERS

NATRON_NAMESPACE_USING

namespace {

const char* const kPreferencesId = "preferences";
const char* const kBaselineTag = "baseline";
const char* const kReasonPrefix = "reason:";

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

    return (i + 1 == name.size()) || std::isupper((unsigned char)name[i + 1]);
}

std::string
readableName(const std::string& name)
{
    std::string out;
    const std::size_t n = name.size();
    bool startOfWord = true;

    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char c = (unsigned char)name[i];
        if (i > 0) {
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
    EXPECT_EQ("Size2", readableName("size2"));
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
        if (native && !native->nodeSpec()->internal) {                                        \
            ids.push_back(std::string(native->nodeSpec()->id));                               \
        }                                                                                     \
    }
#include "NativeRegistryAll.inc"
#undef NATRON_NATIVE_NODE

    ids.push_back(PLUGINID_NATRON_ROTO);
    ids.push_back(PLUGINID_NATRON_ROTOPAINT);

    std::vector<Mismatch> mismatches;

    for (const std::string& id : ids) {
        NodePtr node = createNode(QString::fromStdString(id));
        EXPECT_TRUE(bool(node)) << id;
        if (!node) {
            continue;
        }
        collectMismatches(id, node->getEffectInstance()->getKnobs_mt_safe(), &mismatches);
    }

    const SettingsPtr settings = appPTR->getCurrentSettings();
    EXPECT_TRUE(bool(settings));
    if (settings) {
        collectMismatches(kPreferencesId, settings->getKnobs_mt_safe(), &mismatches);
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
    bool hasBaseline = false;
    for (const Exemption& e : exemptions) {
        if (e.note == kBaselineTag) {
            hasBaseline = true;
        }
    }

    const char* const baselinePath = std::getenv("NATRON_KNOB_LABEL_BASELINE");
    if (baselinePath && *baselinePath && !hasBaseline) {
        std::map<std::string, std::string> reasons;
        for (const Exemption& e : exemptions) {
            reasons[exemptionKey(e.owner, e.name)] = e.note;
        }
        std::ofstream baseline(baselinePath);
        baseline << "# <pluginId|preferences> <knobName> <baseline|reason: text>\n";
        baseline << "# baseline: a mismatch awaiting a fix; the entry is deleted with the fix.\n";
        baseline << "# reason: a permanent exemption, with the reason written after the colon.\n";
        for (const Mismatch& m : mismatches) {
            const std::map<std::string, std::string>::const_iterator it = reasons.find(exemptionKey(m.owner, m.name));
            baseline << m.owner << " " << m.name << " " << ((it != reasons.end()) ? it->second : std::string(kBaselineTag)) << "\n";
        }

        return;
    }

    std::map<std::string, std::size_t> index;
    for (std::size_t i = 0; i < exemptions.size(); ++i) {
        index[exemptionKey(exemptions[i].owner, exemptions[i].name)] = i;
        const std::string& note = exemptions[i].note;
        if ((note != kBaselineTag) && (note.rfind(kReasonPrefix, 0) != 0 || trim(note.substr(std::string(kReasonPrefix).size())).empty())) {
            ADD_FAILURE() << "exemption " << exemptions[i].owner << " " << exemptions[i].name << " is neither \"baseline\" nor \"reason: <text>\"";
        }
    }

    std::ostringstream report;
    std::size_t unexempted = 0;
    for (const Mismatch& m : mismatches) {
        const std::map<std::string, std::size_t>::const_iterator it = index.find(exemptionKey(m.owner, m.name));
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
