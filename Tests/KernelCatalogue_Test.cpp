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
#include <string>
#include <utility>
#include <vector>

#include <QByteArray>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/GeoVolumeKernelBinding.h"
#include "Engine/Kernel/KernelCatalogue.h"
#include "Engine/Kernel/KernelParser.h"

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

// One statement calling the overload with an argument of each declared type: a literal for a
// constant parameter, a variable otherwise. The result is assigned so the overload is the one chosen.
std::string
callSnippet(const std::string& name, const KernelCatalogueOverload& overload)
{
    std::string declarations;
    std::string args;
    for (std::size_t i = 0; i < overload.params.size(); ++i) {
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
    ASSERT_EQ(f->overloads.size(), std::size_t(5));
    const KernelBaseType expected[] = { KernelBaseType::eInt, KernelBaseType::eFloat, KernelBaseType::eVector,
                                        KernelBaseType::eVector2, KernelBaseType::eVector4 };
    for (std::size_t i = 0; i < 5; ++i) {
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
            const std::vector<const KernelCatalogueOverload*> overloads = cat.overloadsFor(f->name, context.id);
            if (overloads.empty()) {
                continue;
            }
            const std::string source = callSnippet(f->name, *overloads.front());
            const std::string error = compileIn(context.id, source);
            if (!error.empty()) {
                failures.push_back(context.id + ": " + f->name + ": " + error + "\n    " + source);
            }
        }
    }
    EXPECT_TRUE(failures.empty()) << failures.size() << " catalogued function(s) do not compile:" << joinLines(failures);
}

#ifdef KERNEL_CATALOGUE_COMPLETE

namespace {

std::string
signatureText(const std::string& name, KernelType result, const std::vector<KernelParameter>& params, bool variadic)
{
    std::string out = kernelTypeName(result) + " " + name + "(";
    for (std::size_t i = 0; i < params.size(); ++i) {
        out += (i ? ", " : "");
        out += params[i].output ? "out " : "";
        out += kernelTypeName(params[i].type);
    }
    return out + (variadic ? ", ..." : "") + ")";
}

bool
sameSignature(const KernelFunctionSignature& sig, const KernelCatalogueOverload& o)
{
    if (sig.result != o.result || sig.variadic != o.variadic || sig.params.size() != o.params.size()) {
        return false;
    }
    for (std::size_t i = 0; i < sig.params.size(); ++i) {
        if (sig.params[i].type != o.params[i].type || sig.params[i].output != o.params[i].output) {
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

#endif // KERNEL_CATALOGUE_COMPLETE
