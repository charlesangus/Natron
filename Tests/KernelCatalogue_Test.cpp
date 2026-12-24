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
#include <vector>

#include <QByteArray>

#include <gtest/gtest.h>

#include "Engine/Kernel/KernelCatalogue.h"

NATRON_NAMESPACE_USING

namespace {

bool
listed(const std::vector<const KernelCatalogueFunction*>& fns, const std::string& name)
{
    return std::any_of(fns.begin(), fns.end(), [&](const KernelCatalogueFunction* f) { return f->name == name; });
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
    ASSERT_EQ(f->overloads.size(), std::size_t(3));
    const KernelBaseType expected[] = { KernelBaseType::eInt, KernelBaseType::eFloat, KernelBaseType::eVector };
    for (std::size_t i = 0; i < 3; ++i) {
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
