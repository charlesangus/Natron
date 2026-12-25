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
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include <QByteArray>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/GeoVolumeKernelBinding.h"
#include "Engine/Kernel/KernelCatalogue.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelBinding.h"

NATRON_NAMESPACE_USING

namespace {

bool
listed(const std::vector<const KernelCatalogueFunction*>& fns, const std::string& name)
{
    return std::any_of(fns.begin(), fns.end(), [&](const KernelCatalogueFunction* f) { return f->name == name; });
}

std::string
joinLines(const std::vector<std::string>& lines)
{
    std::string out;
    for (const std::string& l : lines) {
        out += "\n  " + l;
    }
    return out;
}

// The parameters the generated ch* calls name: one per kind, so each reader finds one it can read.
GeoKernelParameters
snippetParameters()
{
    GeoKernelParameters parameters;
    GeoKernelParameter number;
    number.components = 3;
    parameters["num"] = number;
    GeoKernelParameter text;
    text.kind = GeoKernelParameterKind::eString;
    parameters["str"] = text;
    GeoKernelParameter ramp;
    ramp.kind = GeoKernelParameterKind::eRamp;
    ramp.ramp = [](double x) { return x; };
    parameters["ramp"] = ramp;
    return parameters;
}

// Compiles source against the binding of a catalogue context. Returns an empty string on success.
std::string
compileIn(const std::string& contextId, const std::string& source)
{
    const GeoKernelParameters parameters = snippetParameters();
    KernelProgram program;
    KernelCompileError error;
    bool ok = false;
    if (contextId == "geometry") {
        const GeoKernelBinding binding(eGeoAttribClassPoint, &parameters);
        ok = kernelCompile(source, binding, program, error);
    } else if (contextId == "volume") {
        const GeoVolumeKernelLayout layout {};
        const GeoVolumeKernelBinding binding(layout, &parameters);
        ok = kernelCompile(source, binding, program, error);
    } else if (contextId == "curve") {
        const CurveKernelParameters curveParameters = curveKernelParametersFrom(parameters);
        const CurveKernelBinding binding(&curveParameters);
        ok = kernelCompile(source, binding, program, error);
    } else {
        return "no binding is known for the context '" + contextId + "'";
    }
    return ok ? std::string() : std::to_string(error.line) + ":" + std::to_string(error.column) + " " + error.message;
}

std::string
declarator(KernelType type, const std::string& name)
{
    return kernelBaseTypeName(type.base) + std::string(" ") + name + (type.array ? "[]" : "");
}

// One statement calling the overload with an argument of each declared type for its first count
// parameters: a literal for a constant parameter, a variable otherwise. The result is assigned so the
// overload is the one chosen.
std::string
callSnippet(const std::string& name, const KernelCatalogueOverload& overload, std::size_t count)
{
    std::string declarations;
    std::string args;
    for (std::size_t i = 0; i < count; ++i) {
        const KernelCatalogueParameter& p = overload.params[i];
        std::string arg = "p" + std::to_string(i);
        if (p.constant && p.type.is(KernelBaseType::eInt)) {
            arg = "0";
        } else if (p.constant && p.type.is(KernelBaseType::eFloat)) {
            arg = "0.0";
        } else if (p.constant && p.type.is(KernelBaseType::eString)) {
            const bool text = name == "chs";
            const bool ramp = name == "chramp";
            const bool number = name == "ch" || name == "chf" || name == "chi" || name == "chv";
            arg = std::string("\"") + (text ? "str" : ramp ? "ramp"
                                           : number        ? "num"
                                                           : "x")
                + "\"";
        } else {
            declarations += declarator(p.type, arg) + ";\n";
        }
        args += (i ? ", " : "") + arg;
    }
    const std::string call = name + "(" + args + ")";
    if (overload.result.isVoid()) {
        return declarations + call + ";";
    }
    return declarations + declarator(overload.result, "result") + " = " + call + ";";
}

} // namespace

TEST(KernelCatalogue, LoadsCleanly)
{
    const KernelCatalogue& cat = KernelCatalogue::instance();
    EXPECT_TRUE(cat.errors().empty()) << (cat.errors().empty() ? "" : cat.errors().front());
    EXPECT_FALSE(cat.functions().empty());
}

TEST(KernelCatalogue, RemovePointSignature)
{
    const KernelCatalogueFunction* f = KernelCatalogue::instance().function("removepoint");
    ASSERT_NE(f, nullptr);
    ASSERT_EQ(f->overloads.size(), std::size_t(1));
    const KernelCatalogueOverload& o = f->overloads[0];
    EXPECT_EQ(o.result, KernelType(KernelBaseType::eInt));
    EXPECT_FALSE(o.variadic);
    ASSERT_EQ(o.params.size(), std::size_t(2));
    EXPECT_EQ(o.params[0].name, "geometry");
    EXPECT_EQ(o.params[0].type, KernelType(KernelBaseType::eInt));
    EXPECT_TRUE(o.params[0].constant);
    EXPECT_EQ(o.params[1].name, "point");
    EXPECT_EQ(o.params[1].type, KernelType(KernelBaseType::eInt));
    EXPECT_FALSE(o.params[1].output);
}

TEST(KernelCatalogue, ClampOverloads)
{
    const KernelCatalogueFunction* f = KernelCatalogue::instance().function("clamp");
    ASSERT_NE(f, nullptr);
    const KernelBaseType expected[] = { KernelBaseType::eInt, KernelBaseType::eFloat, KernelBaseType::eVector,
                                        KernelBaseType::eVector2, KernelBaseType::eVector4, KernelBaseType::eMatrix3,
                                        KernelBaseType::eMatrix };
    const std::size_t count = sizeof(expected) / sizeof(expected[0]);
    ASSERT_EQ(f->overloads.size(), count);
    for (std::size_t i = 0; i < count; ++i) {
        const KernelCatalogueOverload& o = f->overloads[i];
        EXPECT_EQ(o.result, KernelType(expected[i]));
        ASSERT_EQ(o.params.size(), std::size_t(3));
        EXPECT_EQ(o.params[0].name, "value");
        EXPECT_EQ(o.params[1].name, "min");
        EXPECT_EQ(o.params[2].name, "max");
        for (const KernelCatalogueParameter& p : o.params) {
            EXPECT_EQ(p.type, KernelType(expected[i]));
        }
    }
}

TEST(KernelCatalogue, VolumeSampleSignature)
{
    const KernelCatalogueFunction* f = KernelCatalogue::instance().function("volumesample");
    ASSERT_NE(f, nullptr);
    ASSERT_EQ(f->overloads.size(), std::size_t(4));
    for (const KernelCatalogueOverload& o : f->overloads) {
        ASSERT_EQ(o.params.size(), std::size_t(3));
        EXPECT_EQ(o.params[0].name, "volume");
        EXPECT_EQ(o.params[2].name, "position");
        EXPECT_EQ(o.params[2].type, KernelType(KernelBaseType::eVector));
    }
    EXPECT_EQ(f->overloads[0].result, KernelType(KernelBaseType::eFloat));
    EXPECT_EQ(f->overloads[1].result, KernelType(KernelBaseType::eVector));
    EXPECT_EQ(f->overloads[0].params[1].type, KernelType(KernelBaseType::eString));
    EXPECT_EQ(f->overloads[2].params[1].type, KernelType(KernelBaseType::eInt));
}

TEST(KernelCatalogue, FunctionsByContext)
{
    const KernelCatalogue& cat = KernelCatalogue::instance();
    const std::vector<const KernelCatalogueFunction*> volume = cat.functionsFor("volume");
    EXPECT_TRUE(listed(volume, "volumesample"));
    EXPECT_TRUE(listed(volume, "clamp"));
    EXPECT_FALSE(listed(volume, "removepoint"));

    const std::vector<const KernelCatalogueFunction*> particles = cat.functionsFor("particles");
    EXPECT_TRUE(listed(particles, "removepoint"));
    EXPECT_TRUE(listed(particles, "clamp"));
    EXPECT_FALSE(listed(particles, "volumesample"));

    EXPECT_EQ(cat.functionsFor("geometry").size(), particles.size());
    EXPECT_TRUE(cat.functionsFor("nonexistent").empty());
}

TEST(KernelCatalogue, VariablesResolveAliases)
{
    const KernelCatalogue& cat = KernelCatalogue::instance();
    EXPECT_FALSE(cat.variablesFor("geometry").empty());
    EXPECT_EQ(cat.variablesFor("particles").size(), cat.variablesFor("geometry").size());
    EXPECT_TRUE(cat.variablesFor("nonexistent").empty());
}

TEST(KernelCatalogue, ParsesTypeSpellings)
{
    const QByteArray json = R"({"functions":[{"name":"f","contexts":["*"],"overloads":[
        {"result":"int[]","variadic":true,"params":[{"name":"out","type":"vector","output":true}]},
        {"result":"nosuchtype","params":[]}]}]})";
    const KernelCatalogue cat(json);
    EXPECT_EQ(cat.errors().size(), std::size_t(1));
    EXPECT_EQ(cat.function("f"), nullptr);

    const QByteArray good = R"({"functions":[{"name":"f","contexts":["*"],"overloads":[
        {"result":"int[]","variadic":true,"params":[{"name":"out","type":"vector","output":true}]}]}]})";
    const KernelCatalogue ok(good);
    ASSERT_TRUE(ok.errors().empty());
    const KernelCatalogueFunction* f = ok.function("f");
    ASSERT_NE(f, nullptr);
    EXPECT_EQ(f->overloads[0].result, KernelType(KernelBaseType::eInt, true));
    EXPECT_TRUE(f->overloads[0].variadic);
    EXPECT_TRUE(f->overloads[0].params[0].output);
}

TEST(KernelCatalogue, ParsesOptionalParameters)
{
    const QByteArray json = R"({"functions":[{"name":"f","contexts":["*"],"overloads":[
        {"result":"float","params":[{"name":"a","type":"float"},{"name":"b","type":"int","default":"4"}]}]}]})";
    const KernelCatalogue cat(json);
    ASSERT_TRUE(cat.errors().empty());
    const KernelCatalogueFunction* f = cat.function("f");
    ASSERT_NE(f, nullptr);
    EXPECT_FALSE(f->overloads[0].params[0].optional());
    EXPECT_TRUE(f->overloads[0].params[1].optional());
    EXPECT_EQ(f->overloads[0].params[1].defaultValue, "4");

    const QByteArray misordered = R"({"functions":[{"name":"f","contexts":["*"],"overloads":[
        {"result":"float","params":[{"name":"a","type":"float","default":"0"},{"name":"b","type":"int"}]}]}]})";
    const KernelCatalogue bad(misordered);
    EXPECT_EQ(bad.errors().size(), std::size_t(1));
    EXPECT_EQ(bad.function("f"), nullptr);
}

TEST(KernelCatalogue, ReportsDuplicatesAndUnknownContexts)
{
    const QByteArray json = R"({"contexts":[{"id":"geometry","aliases":["particles"],"variables":[]}],
      "functions":[
        {"name":"f","contexts":["*"],"overloads":[{"result":"int","params":[]}]},
        {"name":"f","contexts":["geometry"],"overloads":[{"result":"float","params":[]}]},
        {"name":"g","contexts":["particles","geometery"],"overloads":[{"result":"int","params":[]}]},
        {"name":"h","contexts":["*"],"overloads":[{"result":"int","contexts":["volume"],"params":[]}]}]})";
    const KernelCatalogue cat(json);
    ASSERT_EQ(cat.errors().size(), std::size_t(3));
    EXPECT_NE(cat.errors()[0].find("'f'"), std::string::npos);
    EXPECT_NE(cat.errors()[1].find("'geometery'"), std::string::npos);
    EXPECT_NE(cat.errors()[2].find("'volume'"), std::string::npos);
}

TEST(KernelCatalogue, OverloadsNarrowedByContext)
{
    const QByteArray json = R"({"contexts":[
        {"id":"geometry","aliases":["particles"],"variables":[]},
        {"id":"volume","aliases":[],"variables":[]},
        {"id":"other","aliases":[],"variables":[]}],
      "functions":[
        {"name":"ch","contexts":["geometry","volume"],"overloads":[
          {"result":"float","params":[]},
          {"result":"int","contexts":["geometry"],"params":[]},
          {"result":"vector","contexts":["volume"],"params":[]}]},
        {"name":"only","contexts":["*"],"overloads":[
          {"result":"int","contexts":["volume"],"params":[]}]}]})";
    const KernelCatalogue cat(json);
    ASSERT_TRUE(cat.errors().empty());

    const std::vector<const KernelCatalogueOverload*> geometry = cat.overloadsFor("ch", "geometry");
    ASSERT_EQ(geometry.size(), std::size_t(2));
    EXPECT_EQ(geometry[0]->result, KernelType(KernelBaseType::eFloat));
    EXPECT_EQ(geometry[1]->result, KernelType(KernelBaseType::eInt));

    const std::vector<const KernelCatalogueOverload*> volume = cat.overloadsFor("ch", "volume");
    ASSERT_EQ(volume.size(), std::size_t(2));
    EXPECT_EQ(volume[1]->result, KernelType(KernelBaseType::eVector));

    EXPECT_EQ(cat.overloadsFor("ch", "particles").size(), std::size_t(2));
    EXPECT_TRUE(cat.overloadsFor("ch", "other").empty());
    EXPECT_TRUE(cat.overloadsFor("missing", "geometry").empty());

    EXPECT_FALSE(listed(cat.functionsFor("geometry"), "only"));
    EXPECT_TRUE(listed(cat.functionsFor("volume"), "only"));
}

TEST(KernelCatalogue, EveryEntryCompilesInEachContext)
{
    const KernelCatalogue& cat = KernelCatalogue::instance();
    std::vector<std::string> failures;
    for (const KernelCatalogueContext& context : cat.contexts()) {
        for (const KernelCatalogueFunction* f : cat.functionsFor(context.id)) {
            for (const KernelCatalogueOverload* o : cat.overloadsFor(f->name, context.id)) {
                std::size_t required = 0;
                while (required < o->params.size() && !o->params[required].optional()) {
                    ++required;
                }
                for (std::size_t count = required; count <= o->params.size(); ++count) {
                    const std::string source = callSnippet(f->name, *o, count);
                    const std::string error = compileIn(context.id, source);
                    if (!error.empty()) {
                        failures.push_back(context.id + ": " + f->name + ": " + error + "\n    " + source);
                    }
                }
            }
        }
    }
    EXPECT_TRUE(failures.empty()) << failures.size() << " catalogued call(s) do not compile:" << joinLines(failures);
}

namespace {

std::string
signatureText(const std::string& name, KernelType result, const std::vector<KernelParameter>& params, bool variadic)
{
    std::string out = kernelTypeName(result) + " " + name + "(";
    for (std::size_t i = 0; i < params.size(); ++i) {
        out += (i ? ", " : "");
        out += params[i].constant ? "const " : "";
        out += params[i].output ? "out " : "";
        out += kernelTypeName(params[i].type);
    }
    return out + (variadic ? ", ..." : "") + ")";
}

std::string
signatureText(const std::string& name, const KernelCatalogueOverload& o)
{
    std::vector<KernelParameter> params;
    for (const KernelCatalogueParameter& p : o.params) {
        KernelParameter k;
        k.type = p.type;
        k.constant = p.constant;
        k.output = p.output;
        params.push_back(k);
    }
    return signatureText(name, o.result, params, o.variadic);
}

// A binding parameter has no default, so a catalogued default never matches one.
bool
sameSignature(const KernelFunctionSignature& sig, const KernelCatalogueOverload& o)
{
    if (sig.result != o.result || sig.variadic != o.variadic || sig.params.size() != o.params.size()) {
        return false;
    }
    for (std::size_t i = 0; i < sig.params.size(); ++i) {
        if (sig.params[i].type != o.params[i].type || sig.params[i].output != o.params[i].output
            || sig.params[i].constant != o.params[i].constant || o.params[i].optional()) {
            return false;
        }
    }
    return true;
}

void
expectSignaturesCatalogued(const std::string& contextId, const std::vector<KernelFunctionSignature>& signatures)
{
    const KernelCatalogue& cat = KernelCatalogue::instance();
    std::vector<std::string> missing;
    for (const KernelFunctionSignature& sig : signatures) {
        const std::vector<const KernelCatalogueOverload*> overloads = cat.overloadsFor(sig.name, contextId);
        const bool found = std::any_of(overloads.begin(), overloads.end(), [&](const KernelCatalogueOverload* o) {
            return sameSignature(sig, *o);
        });
        if (!found) {
            missing.push_back(signatureText(sig.name, sig.result, sig.params, sig.variadic));
        }
    }
    EXPECT_TRUE(missing.empty()) << missing.size() << " of " << signatures.size() << " " << contextId
                                 << " overload(s) are not catalogued with the binding's signature:" << joinLines(missing);
}

// The reverse direction: every function catalogued for the context is a core builtin or one the
// binding provides, and every catalogued overload of a binding function is one of its signatures.
void
expectNoStaleCatalogueEntries(const std::string& contextId, const std::vector<KernelFunctionSignature>& signatures)
{
    const KernelCatalogue& cat = KernelCatalogue::instance();
    const std::vector<std::string> core = kernelCoreFunctionNames();
    std::vector<std::string> stale;
    for (const KernelCatalogueFunction* f : cat.functionsFor(contextId)) {
        std::vector<KernelFunctionSignature> provided;
        for (const KernelFunctionSignature& sig : signatures) {
            if (sig.name == f->name) {
                provided.push_back(sig);
            }
        }
        if (provided.empty()) {
            if (std::find(core.begin(), core.end(), f->name) == core.end()) {
                stale.push_back(f->name + ": neither a core builtin nor provided by the binding");
            }
            continue;
        }
        for (const KernelCatalogueOverload* o : cat.overloadsFor(f->name, contextId)) {
            const bool found = std::any_of(provided.begin(), provided.end(), [&](const KernelFunctionSignature& sig) {
                return sameSignature(sig, *o);
            });
            if (!found) {
                stale.push_back(signatureText(f->name, *o));
            }
        }
    }
    EXPECT_TRUE(stale.empty()) << stale.size() << " " << contextId
                               << " catalogue overload(s) match no builtin:" << joinLines(stale);
}

void
expectSameNames(const char* what, std::vector<std::string> code, std::vector<std::string> catalogued)
{
    std::sort(code.begin(), code.end());
    std::sort(catalogued.begin(), catalogued.end());
    std::vector<std::string> missing;
    std::set_difference(code.begin(), code.end(), catalogued.begin(), catalogued.end(), std::back_inserter(missing));
    std::vector<std::string> extra;
    std::set_difference(catalogued.begin(), catalogued.end(), code.begin(), code.end(), std::back_inserter(extra));
    EXPECT_TRUE(missing.empty()) << missing.size() << " " << what << " not catalogued:" << joinLines(missing);
    EXPECT_TRUE(extra.empty()) << extra.size() << " catalogued " << what << " unknown to the parser:" << joinLines(extra);
}

void
expectVariablesCatalogued(const std::string& contextId, const std::vector<std::pair<std::string, KernelType>>& variables)
{
    const std::vector<KernelCatalogueVariable>& catalogued = KernelCatalogue::instance().variablesFor(contextId);
    std::vector<std::string> missing;
    for (const auto& variable : variables) {
        const bool found = std::any_of(catalogued.begin(), catalogued.end(), [&](const KernelCatalogueVariable& v) {
            return v.name == variable.first && v.type == variable.second;
        });
        if (!found) {
            missing.push_back(kernelTypeName(variable.second) + " " + variable.first);
        }
    }
    EXPECT_TRUE(missing.empty()) << missing.size() << " " << contextId
                                 << " builtin variable(s) are not catalogued with the binding's type:" << joinLines(missing);
}

} // namespace

TEST(KernelCatalogue, CoversGeometryBindingFunctions)
{
    expectSignaturesCatalogued("geometry", GeoKernelBinding::functionSignatures());
}

TEST(KernelCatalogue, CoversVolumeBindingFunctions)
{
    expectSignaturesCatalogued("volume", GeoVolumeKernelBinding::functionSignatures());
}

TEST(KernelCatalogue, NoStaleGeometryEntries)
{
    expectNoStaleCatalogueEntries("geometry", GeoKernelBinding::functionSignatures());
}

TEST(KernelCatalogue, NoStaleVolumeEntries)
{
    expectNoStaleCatalogueEntries("volume", GeoVolumeKernelBinding::functionSignatures());
}

TEST(KernelCatalogue, CoversCurveBindingFunctions)
{
    expectSignaturesCatalogued("curve", CurveKernelBinding::functionSignatures());
}

TEST(KernelCatalogue, NoStaleCurveEntries)
{
    expectNoStaleCatalogueEntries("curve", CurveKernelBinding::functionSignatures());
}

TEST(KernelCatalogue, CoversCoreFunctionsInEveryContext)
{
    const KernelCatalogue& cat = KernelCatalogue::instance();
    std::vector<std::string> missing;
    for (const std::string& name : kernelCoreFunctionNames()) {
        for (const KernelCatalogueContext& context : cat.contexts()) {
            if (cat.overloadsFor(name, context.id).empty()) {
                missing.push_back(context.id + ": " + name);
            }
        }
    }
    EXPECT_TRUE(missing.empty()) << missing.size() << " core function(s) are not catalogued:" << joinLines(missing);
}

TEST(KernelCatalogue, CoversGeometryBindingVariables)
{
    expectVariablesCatalogued("geometry", GeoKernelBinding::builtinVariables());
}

TEST(KernelCatalogue, CoversVolumeBindingVariables)
{
    expectVariablesCatalogued("volume", GeoVolumeKernelBinding::builtinVariables());
}

TEST(KernelCatalogue, CoversCurveBindingVariables)
{
    expectVariablesCatalogued("curve", CurveKernelBinding::builtinVariables());
}

TEST(KernelCatalogue, CoversTypeKeywords)
{
    std::vector<std::string> catalogued;
    for (const KernelCatalogueWord& w : KernelCatalogue::instance().types()) {
        catalogued.push_back(w.name);
    }
    expectSameNames("type keyword(s)", kernelTypeKeywords(), catalogued);
}

TEST(KernelCatalogue, CoversReservedKeywords)
{
    std::vector<std::string> catalogued;
    for (const KernelCatalogueWord& w : KernelCatalogue::instance().keywords()) {
        catalogued.push_back(w.name);
    }
    expectSameNames("keyword(s)", kernelReservedKeywords(), catalogued);
}

TEST(KernelCatalogue, CoversStandardAttributes)
{
    std::vector<std::string> code;
    for (const auto& attribute : kernelStandardAttributes()) {
        code.push_back(kernelTypeName(attribute.second) + " " + attribute.first);
    }
    std::vector<std::string> catalogued;
    for (const KernelCatalogueAttribute& a : KernelCatalogue::instance().attributes()) {
        catalogued.push_back(kernelTypeName(a.type) + " " + a.name);
    }
    expectSameNames("standard attribute(s)", code, catalogued);
}
