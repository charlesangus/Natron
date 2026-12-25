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

#include <string>
#include <vector>

#include <QByteArray>

#include <gtest/gtest.h>

#include "Gui/KernelCompletion.h"

NATRON_NAMESPACE_USING

namespace {

const char kCatalogueJson[] = R"({
  "contexts": [
    { "id": "geometry", "label": "Geometry", "variables": [
      { "name": "ptnum", "type": "int", "description": "Point number." } ] }
  ],
  "types": [ { "name": "float", "description": "A float." } ],
  "keywords": [ { "name": "return", "description": "Returns." } ],
  "attributes": [
    { "name": "P", "type": "vector", "description": "Position." },
    { "name": "Cd", "type": "vector", "description": "Colour." },
    { "name": "N", "type": "vector", "description": "Normal." }
  ],
  "functions": [
    { "name": "removepoint", "contexts": ["geometry"], "overloads": [
      { "result": "int", "params": [ { "name": "point", "type": "int" } ] } ] },
    { "name": "removeprim", "contexts": ["geometry"], "overloads": [
      { "result": "int", "params": [ { "name": "prim", "type": "int" } ] } ] },
    { "name": "fit", "contexts": ["*"], "overloads": [
      { "result": "float", "params": [ { "name": "v", "type": "float" },
                                       { "name": "lo", "type": "float", "default": "0" } ] } ] }
  ]
})";

KernelInputAttribute
attr(const std::string& name, KernelBaseType base, KernelAttributeClass c)
{
    KernelInputAttribute a;
    a.name = name;
    a.type.base = base;
    a.attributeClass = c;
    return a;
}

const KernelCatalogue&
catalogue()
{
    static const KernelCatalogue cat { QByteArray(kCatalogueJson) };
    return cat;
}

KernelCompletionSources
sources()
{
    KernelCompletionSources s;
    s.catalogue = &catalogue();
    s.contextId = "geometry";
    s.input0 = { attr("Cd", KernelBaseType::eVector, KernelAttributeClass::ePoint),
                 attr("name", KernelBaseType::eString, KernelAttributeClass::ePrimitive),
                 attr("count", KernelBaseType::eInt, KernelAttributeClass::eDetail) };
    s.input1 = { attr("mass", KernelBaseType::eFloat, KernelAttributeClass::ePoint),
                 attr("tag", KernelBaseType::eInt, KernelAttributeClass::ePrimitive) };
    s.parameters = { "amp", "gain", "scale" };
    return s;
}

struct Case {
    const char* text; // '|' marks the cursor
    bool explicitRequest;
    KernelCompletionSite site;
    std::vector<std::string> first; // the leading candidate names
};

std::ostream&
operator<<(std::ostream& os, const Case& c)
{
    return os << c.text << (c.explicitRequest ? " (explicit)" : "");
}

class KernelCompletionTable : public ::testing::TestWithParam<Case> { };

TEST_P(KernelCompletionTable, Completes)
{
    const Case& c = GetParam();
    std::string text = c.text;
    const std::size_t cursor = text.find('|');
    ASSERT_NE(cursor, std::string::npos);
    text.erase(cursor, 1);

    const KernelCompletionResult r = kernelComplete(text, cursor, sources(), c.explicitRequest);
    EXPECT_EQ(static_cast<int>(c.site), static_cast<int>(r.site));
    ASSERT_GE(r.candidates.size(), c.first.size());
    for (std::size_t i = 0; i < c.first.size(); ++i) {
        EXPECT_EQ(c.first[i], r.candidates[i].name) << "candidate " << i;
    }
    if (c.first.empty()) {
        EXPECT_TRUE(r.candidates.empty());
    }
}

const Case kCases[] = {
    { "rem|", false, KernelCompletionSite::eIdentifier, { "removepoint", "removeprim" } },
    { "r|", false, KernelCompletionSite::eIdentifier, {} },
    { "r|", true, KernelCompletionSite::eIdentifier, { "removepoint", "removeprim", "return" } },
    { "v@C|", false, KernelCompletionSite::eAttribute, { "Cd" } },
    { "@|", false, KernelCompletionSite::eAttribute, { "Cd", "count", "N", "name", "P" } },
    { "ch(\"a|", false, KernelCompletionSite::eParameterName, { "amp" } },
    { "chramp( \"|", false, KernelCompletionSite::eParameterName, { "amp", "gain", "scale" } },
    { "ch(\"a|\")", false, KernelCompletionSite::eParameterName, { "amp" } },
    { "// rem|", false, KernelCompletionSite::eComment, {} },
    { "// rem|", true, KernelCompletionSite::eComment, { "removepoint", "removeprim" } },
    { "/* rem|", false, KernelCompletionSite::eComment, {} },
    { "x = 1; // note\nrem|", false, KernelCompletionSite::eIdentifier, { "removepoint" } },
    { "s = \"rem|", false, KernelCompletionSite::eString, {} },
    { "s = \"rem|", true, KernelCompletionSite::eString, { "removepoint" } },
    { "foo(\"a|", false, KernelCompletionSite::eString, {} },
    { "@opinput1_|", false, KernelCompletionSite::eSecondInputAttribute, { "Cd", "mass", "N", "P", "tag" } },
    { "@opinput1_P|", false, KernelCompletionSite::eSecondInputAttribute, { "P" } },
    { "f@opinput1_ma|", false, KernelCompletionSite::eSecondInputAttribute, { "mass" } },
    { "v.rem|", false, KernelCompletionSite::eNone, {} },
};

INSTANTIATE_TEST_CASE_P(Sites, KernelCompletionTable, ::testing::ValuesIn(kCases));

const KernelCompletionCandidate*
find(const KernelCompletionResult& r, const std::string& name)
{
    for (const KernelCompletionCandidate& c : r.candidates) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

} // namespace

TEST(KernelCompletion, FunctionInsertEndsWithParenthesis)
{
    const std::string text = "rem";
    const KernelCompletionResult r = kernelComplete(text, text.size(), sources(), false);
    ASSERT_FALSE(r.candidates.empty());
    EXPECT_EQ(std::string("removepoint("), r.candidates[0].insertText);
    EXPECT_EQ(static_cast<int>(KernelCompletionKind::eFunction), static_cast<int>(r.candidates[0].kind));
    EXPECT_EQ(std::string("int removepoint(int point)"), r.candidates[0].detail);
    EXPECT_EQ(std::size_t(0), r.prefixBegin);
    EXPECT_EQ(std::size_t(3), r.prefixEnd);
}

TEST(KernelCompletion, OptionalParameterShowsItsDefault)
{
    const std::string text = "fit";
    const KernelCompletionResult r = kernelComplete(text, text.size(), sources(), false);
    ASSERT_FALSE(r.candidates.empty());
    EXPECT_EQ(std::string("float fit(float v, float lo = 0)"), r.candidates[0].detail);
}

TEST(KernelCompletion, AttributeKeepsTypePrefixAndShowsInputClass)
{
    const std::string text = "v@C";
    const KernelCompletionResult r = kernelComplete(text, text.size(), sources(), false);
    ASSERT_FALSE(r.candidates.empty());
    EXPECT_EQ(std::string("Cd"), r.candidates[0].name);
    EXPECT_EQ(std::string("Cd"), r.candidates[0].insertText);
    EXPECT_EQ(std::string("vector, point"), r.candidates[0].detail);
    EXPECT_EQ(std::size_t(2), r.prefixBegin);
    EXPECT_EQ(std::size_t(3), r.prefixEnd);
    int cdRows = 0;
    for (const KernelCompletionCandidate& c : r.candidates) {
        cdRows += c.name == "Cd" ? 1 : 0;
    }
    EXPECT_EQ(1, cdRows);
}

TEST(KernelCompletion, StandardAttributesOfferedWithoutInput)
{
    KernelCompletionSources s = sources();
    s.input0.clear();
    const std::string text = "@";
    const KernelCompletionResult r = kernelComplete(text, 1, s, false);
    ASSERT_NE(find(r, "P"), nullptr);
    ASSERT_NE(find(r, "Cd"), nullptr);
    EXPECT_EQ(std::string("vector, standard"), find(r, "Cd")->detail);
}

TEST(KernelCompletion, SubstringMatchesFollowPrefixMatches)
{
    KernelCompletionSources s = sources();
    s.input0.clear();
    s.input0.push_back(attr("mypoint", KernelBaseType::eFloat, KernelAttributeClass::ePoint));
    s.input0.push_back(attr("pointer", KernelBaseType::eFloat, KernelAttributeClass::ePoint));
    const std::string text = "@point";
    const KernelCompletionResult r = kernelComplete(text, text.size(), s, false);
    ASSERT_EQ(std::size_t(2), r.candidates.size());
    EXPECT_EQ(std::string("pointer"), r.candidates[0].name);
    EXPECT_EQ(std::string("mypoint"), r.candidates[1].name);
}

TEST(KernelCompletion, ParameterInsertIsTheName)
{
    const std::string text = "ch(\"ga";
    const KernelCompletionResult r = kernelComplete(text, text.size(), sources(), false);
    ASSERT_EQ(std::size_t(1), r.candidates.size());
    EXPECT_EQ(std::string("gain"), r.candidates[0].insertText);
    EXPECT_EQ(std::size_t(4), r.prefixBegin);
}

TEST(KernelCompletion, CodeNodeVariablesAreIdentifiers)
{
    KernelCompletionSources s = sources();
    s.input0 = { attr("src", KernelBaseType::eFloat, KernelAttributeClass::eVariable) };
    const std::string text = "sr";
    const KernelCompletionResult r = kernelComplete(text, text.size(), s, false);
    ASSERT_EQ(std::size_t(1), r.candidates.size());
    EXPECT_EQ(std::string("src"), r.candidates[0].name);
    EXPECT_EQ(static_cast<int>(KernelCompletionKind::eVariable), static_cast<int>(r.candidates[0].kind));
}
