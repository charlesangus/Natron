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
      { "name": "ptnum", "type": "int", "description": "Point number." },
      { "name": "Frame", "type": "float", "description": "Current frame." } ] }
  ],
  "types": [ { "name": "float", "description": "A float." }, { "name": "vector", "description": "Three floats." } ],
  "keywords": [ { "name": "return", "description": "Returns." }, { "name": "if", "description": "Branches." } ],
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
                                       { "name": "lo", "type": "float", "default": "0" } ] } ] },
    { "name": "clamp", "contexts": ["*"], "overloads": [
      { "result": "float", "params": [ { "name": "value", "type": "float" },
                                       { "name": "min", "type": "float" },
                                       { "name": "max", "type": "float" } ] } ] },
    { "name": "atan", "contexts": ["*"], "overloads": [
      { "result": "float", "params": [ { "name": "value", "type": "float" } ] },
      { "result": "float", "params": [ { "name": "y", "type": "float" }, { "name": "x", "type": "float" } ] } ] },
    { "name": "sprintf", "contexts": ["*"], "overloads": [
      { "result": "string", "variadic": true, "params": [ { "name": "format", "type": "string" } ] } ] }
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
    { "@|", false, KernelCompletionSite::eAttribute, { "Cd", "count", "Frame", "N", "name", "P", "ptnum" } },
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

TEST(KernelCompletion, BuiltinsOnlyAfterAt)
{
    const std::string plain = "ptn";
    const KernelCompletionResult p = kernelComplete(plain, plain.size(), sources(), true);
    for (const KernelCompletionCandidate& c : p.candidates) {
        EXPECT_NE(std::string("ptnum"), c.name);
    }
    const std::string text = "x = @ptn";
    const KernelCompletionResult r = kernelComplete(text, text.size(), sources(), false);
    ASSERT_EQ(std::size_t(1), r.candidates.size());
    EXPECT_EQ(std::string("ptnum"), r.candidates[0].name);
    EXPECT_EQ(static_cast<int>(KernelCompletionKind::eAttribute), static_cast<int>(r.candidates[0].kind));
    EXPECT_EQ(std::string("int, built-in"), r.candidates[0].detail);

    const std::string frame = "x = @Fr";
    const KernelCompletionResult f = kernelComplete(frame, frame.size(), sources(), false);
    ASSERT_EQ(std::size_t(1), f.candidates.size());
    EXPECT_EQ(std::string("Frame"), f.candidates[0].name);
    EXPECT_EQ(std::string("float, built-in"), f.candidates[0].detail);
}

namespace {

struct CallCase {
    const char* text; // '|' marks the cursor
    const char* name;
    std::size_t argIndex;
    std::size_t argCount;
};

std::ostream&
operator<<(std::ostream& os, const CallCase& c)
{
    return os << c.text;
}

class KernelCallSiteTable : public ::testing::TestWithParam<CallCase> { };

TEST_P(KernelCallSiteTable, FindsCall)
{
    const CallCase& c = GetParam();
    std::string text = c.text;
    const std::size_t cursor = text.find('|');
    text.erase(cursor, 1);
    const KernelCallSite site = findCallSite(text, cursor);
    EXPECT_EQ(std::string(c.name), site.name);
    if (c.name[0] != '\0') {
        EXPECT_EQ(c.argIndex, site.argIndex);
        EXPECT_EQ(c.argCount, site.argCount);
        EXPECT_EQ('(', text[site.openParen]);
    }
}

const CallCase kCallCases[] = {
    { "removepoint(|", "removepoint", 0, 0 },
    { "removepoint(0|", "removepoint", 0, 1 },
    { "removepoint(0, |", "removepoint", 1, 1 },
    { "removepoint(0, 1|", "removepoint", 1, 2 },
    { "clamp(fit(x, |", "fit", 1, 1 },
    { "clamp(fit(x, 0, 1, 2, 3), |", "clamp", 1, 1 },
    { "clamp(fit(x, 0), 1, |", "clamp", 2, 2 },
    { "f(\"a,b\", |", "f", 1, 1 },
    { "f(\"a,b|", "f", 0, 1 },
    { "sprintf(\"|", "sprintf", 0, 1 },
    { "sprintf(\"|\")", "sprintf", 0, 1 },
    { "sprintf(\"(, \"|)", "sprintf", 0, 1 },
    { "f(1, \"x\"|", "f", 1, 2 },
    { "f(1, // no|te\n", "f", 1, 1 },
    { "f(1,\n  /* a, b|", "f", 1, 1 },
    { "f(1, /* a */|", "f", 1, 1 },
    { "f('a)', |", "f", 1, 1 },
    { "f(\"a\\\",b\", |", "f", 1, 1 },
    { "f(/* , */ 1, |", "f", 1, 1 },
    { "f(1, // , (\n 2, |", "f", 2, 2 },
    { "f(a,\n  b,\n  |", "f", 2, 2 },
    { "f(a,\n  g(b),\n  c|", "f", 2, 3 },
    { "removepoint(0);\n|", "", 0, 0 },
    { "x = (1 + |", "", 0, 0 },
    { "if (a) { f(1, |", "f", 1, 1 },
    { "f((a + b), |", "f", 1, 1 },
    { "f((a, |", "f", 0, 1 },
    { "f({1, 2}, |", "f", 1, 1 },
    { "f(a[1, 2], |", "f", 1, 1 },
    { "if (|", "", 0, 0 },
    { "v@f(|", "", 0, 0 },
    { "// removepoint(|", "", 0, 0 },
    { "/* removepoint(|", "", 0, 0 },
    { "removepoint(1) // , |", "", 0, 0 },
    { "removepoint(0, |)", "removepoint", 1, 1 },
};

INSTANTIATE_TEST_CASE_P(Calls, KernelCallSiteTable, ::testing::ValuesIn(kCallCases));

std::vector<std::vector<std::string>>
paramNames(const std::vector<const KernelCatalogueOverload*>& overloads)
{
    std::vector<std::vector<std::string>> out;
    for (const KernelCatalogueOverload* o : overloads) {
        std::vector<std::string> names;
        for (const KernelCatalogueParameter& p : o->params) {
            names.push_back(p.name);
        }
        out.push_back(names);
    }
    return out;
}

} // namespace

TEST(KernelSignatureHelp, MatchingOverloadComesFirst)
{
    const KernelCatalogueFunction* atan = catalogue().function("atan");
    ASSERT_NE(nullptr, atan);
    const std::vector<std::string> one = { "value" };
    const std::vector<std::string> two = { "y", "x" };
    EXPECT_EQ(std::vector<std::vector<std::string>>({ one, two }), paramNames(rankOverloads(*atan, 1)));
    EXPECT_EQ(std::vector<std::vector<std::string>>({ two, one }), paramNames(rankOverloads(*atan, 2)));
}

TEST(KernelSignatureHelp, EmptyArgumentAfterCommaCountsForRanking)
{
    const KernelCatalogueFunction* atan = catalogue().function("atan");
    ASSERT_NE(nullptr, atan);
    const std::vector<std::string> one = { "value" };
    const std::vector<std::string> two = { "y", "x" };
    const auto rankedAt = [&](const std::string& text) {
        return paramNames(rankOverloads(*atan, callArity(findCallSite(text, text.size()))));
    };
    EXPECT_EQ(std::vector<std::vector<std::string>>({ one, two }), rankedAt("atan("));
    EXPECT_EQ(std::vector<std::vector<std::string>>({ one, two }), rankedAt("atan(0"));
    EXPECT_EQ(std::vector<std::vector<std::string>>({ two, one }), rankedAt("atan(0, "));
    EXPECT_EQ(std::vector<std::vector<std::string>>({ two, one }), rankedAt("atan(0,"));
}

TEST(KernelSignatureHelp, InnermostUnknownCallShowsNothing)
{
    const auto shownAt = [](const std::string& text) {
        return signatureCallSite(text, text.size(), catalogue(), "geometry").name;
    };
    EXPECT_EQ(std::string(), shownAt("clamp(custom("));
    EXPECT_EQ(std::string(), shownAt("clamp(custom(1, "));
    EXPECT_EQ(std::string("fit"), shownAt("clamp(fit(0, "));
    EXPECT_EQ(std::string("clamp"), shownAt("clamp(custom(1), "));
    EXPECT_EQ(std::string("clamp"), shownAt("clamp((1 + 2"));
    EXPECT_EQ(std::string(), shownAt("unknown("));
}

TEST(KernelSignatureHelp, NoMatchKeepsCatalogueOrder)
{
    const KernelCatalogueFunction* atan = catalogue().function("atan");
    ASSERT_NE(nullptr, atan);
    const std::vector<std::string> one = { "value" };
    const std::vector<std::string> two = { "y", "x" };
    EXPECT_EQ(std::vector<std::vector<std::string>>({ one, two }), paramNames(rankOverloads(*atan, 0)));
    EXPECT_EQ(std::vector<std::vector<std::string>>({ one, two }), paramNames(rankOverloads(*atan, 3)));
}

TEST(KernelSignatureHelp, VariadicOverloadAcceptsAnyCount)
{
    const KernelCatalogueFunction* sprintf = catalogue().function("sprintf");
    ASSERT_NE(nullptr, sprintf);
    for (std::size_t n : { 1, 2, 7 }) {
        const std::vector<const KernelCatalogueOverload*> ranked = rankOverloads(*sprintf, n);
        ASSERT_EQ(std::size_t(1), ranked.size());
        EXPECT_TRUE(ranked[0]->variadic);
    }
}

namespace {

struct HoverCase {
    const char* text; // '|' marks the position
    KernelHoverKind kind;
    const char* word;
    const char* prefix;
};

std::ostream&
operator<<(std::ostream& os, const HoverCase& c)
{
    return os << c.text;
}

class KernelHoverTable : public ::testing::TestWithParam<HoverCase> { };

TEST_P(KernelHoverTable, Classifies)
{
    const HoverCase& c = GetParam();
    std::string text = c.text;
    const std::size_t position = text.find('|');
    text.erase(position, 1);
    const KernelHoverTarget t = hoverTarget(text, position, sources());
    EXPECT_EQ(static_cast<int>(c.kind), static_cast<int>(t.kind));
    if (c.kind != KernelHoverKind::eNone) {
        EXPECT_EQ(std::string(c.word), t.word);
        EXPECT_EQ(std::string(c.prefix), t.prefix);
        EXPECT_EQ(c.word, text.substr(t.begin, t.end - t.begin));
    }
}

const HoverCase kHoverCases[] = {
    { "x = remo|vepoint(1);", KernelHoverKind::eFunction, "removepoint", "" },
    { "x = |removepoint (1);", KernelHoverKind::eFunction, "removepoint", "" },
    { "x = removepoint|(1);", KernelHoverKind::eNone, "", "" },
    { "x = removepoint(1)|;", KernelHoverKind::eNone, "", "" },
    { "x = @|P;", KernelHoverKind::eAttribute, "P", "@" },
    { "x = @P|;", KernelHoverKind::eNone, "", "" },
    { "x = v@fo|o;", KernelHoverKind::eAttribute, "foo", "v@" },
    { "x = |v@foo;", KernelHoverKind::eAttribute, "foo", "v@" },
    { "x = @opinput1_m|ass;", KernelHoverKind::eAttribute, "mass", "@opinput1_" },
    { "x = f@opinput1_m|ass;", KernelHoverKind::eAttribute, "mass", "f@opinput1_" },
    { "x = v[]@fo|o;", KernelHoverKind::eAttribute, "foo", "v[]@" },
    { "x = |v[]@foo;", KernelHoverKind::eAttribute, "foo", "v[]@" },
    { "x = i[]@opinput1_m|ass;", KernelHoverKind::eAttribute, "mass", "i[]@opinput1_" },
    { "x = |2@foo;", KernelHoverKind::eAttribute, "foo", "2@" },
    { "x = y@fo|o;", KernelHoverKind::eAttribute, "foo", "@" },
    { "x = av@fo|o;", KernelHoverKind::eAttribute, "foo", "@" },
    { "x = pt|num;", KernelHoverKind::eNone, "", "" },
    { "x = @pt|num;", KernelHoverKind::eAttribute, "ptnum", "@" },
    { "re|turn x;", KernelHoverKind::eKeyword, "return", "" },
    { "ve|ctor v;", KernelHoverKind::eType, "vector", "" },
    { "x = v.re|movepoint;", KernelHoverKind::eNone, "", "" },
    { "x = 12|3;", KernelHoverKind::eNone, "", "" },
    { "x = unkn|own(1);", KernelHoverKind::eNone, "", "" },
    { "// removepoin|t(1)", KernelHoverKind::eNone, "", "" },
    { "/* @|P */", KernelHoverKind::eNone, "", "" },
    { "s = \"removepoin|t\";", KernelHoverKind::eNone, "", "" },
    { "x = 1; // note\nremovepoin|t(1);", KernelHoverKind::eFunction, "removepoint", "" },
};

INSTANTIATE_TEST_CASE_P(Words, KernelHoverTable, ::testing::ValuesIn(kHoverCases));

} // namespace
