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

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppManager.h"
#include "Engine/Nodes/Filter/ImageKernel.h"
#include "Engine/Nodes/Geometry/GeoKernel.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Geometry/VolumeKernel.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKernel.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Particles/ParticleKernel.h"
#include "Engine/Nodes/Particles/ParticleKernelGraph.h"
#include "Engine/Nodes/Pyro/PyroFieldKernel.h"
#include "Engine/Plugin.h"

NATRON_NAMESPACE_USING

namespace {
struct AliasCase {
    const char* pluginId;
    std::vector<std::string> aliases;
};

const std::vector<AliasCase>&
aliasCases()
{
    static const std::vector<AliasCase> cases = {
        { PLUGINID_NATRON_GEOKERNEL, { "geowrangle", "wrangle" } },
        { PLUGINID_NATRON_IMAGEKERNEL, { "imagewrangle", "wrangle" } },
        { PLUGINID_NATRON_VOLUMEKERNEL, { "volumewrangle", "wrangle" } },
        { PLUGINID_NATRON_PARTICLEKERNEL, { "particlewrangle", "wrangle" } },
        { PLUGINID_NATRON_PYROFIELDKERNEL, { "pyrofieldwrangle", "wrangle" } },
        { PLUGINID_NATRON_GEOKERNELGRAPH, { "geovop", "vop" } },
        { PLUGINID_NATRON_PARTICLEKERNELGRAPH, { "particlevop", "vop" } },
    };

    return cases;
}

const Plugin*
highestPlugin(const std::string& pluginId)
{
    const PluginsMap& plugins = appPTR->getPluginsList();
    const PluginsMap::const_iterator found = plugins.find(pluginId);

    if ((found == plugins.end()) || found->second.empty()) {
        return 0;
    }

    return *found->second.rbegin();
}

std::string
lowered(const std::string& text)
{
    return QString::fromStdString(text).toLower().toStdString();
}
} // namespace

class PluginSearchAliasesTest
    : public BaseTest {
};

TEST_F(PluginSearchAliasesTest, KernelPluginsCarryTheirOldNamesAsSearchAliases)
{
    for (const AliasCase& entry : aliasCases()) {
        const Plugin* plugin = highestPlugin(entry.pluginId);
        EXPECT_TRUE(plugin != 0) << entry.pluginId;
        if (plugin) {
            EXPECT_EQ(plugin->getSearchAliases(), entry.aliases) << entry.pluginId;
        }
    }
}

TEST_F(PluginSearchAliasesTest, AnAliasIsNoPluginOfItsOwn)
{
    const PluginsMap& plugins = appPTR->getPluginsList();

    for (const AliasCase& entry : aliasCases()) {
        for (const std::string& alias : entry.aliases) {
            for (const auto& registered : plugins) {
                EXPECT_NE(lowered(registered.first), alias) << entry.pluginId;
            }
        }
    }
}

TEST_F(PluginSearchAliasesTest, OnlyTheKernelPluginsAnswerToWrangleAndVop)
{
    const PluginsMap& plugins = appPTR->getPluginsList();

    for (const auto& registered : plugins) {
        bool declared = false;
        for (const AliasCase& entry : aliasCases()) {
            declared = declared || (registered.first == entry.pluginId);
        }
        if (declared) {
            continue;
        }
        for (const Plugin* version : registered.second) {
            const std::vector<std::string>& aliases = version->getSearchAliases();
            EXPECT_TRUE(std::find(aliases.begin(), aliases.end(), "wrangle") == aliases.end()) << registered.first;
            EXPECT_TRUE(std::find(aliases.begin(), aliases.end(), "vop") == aliases.end()) << registered.first;
        }
    }
}

// A curve network node keeps its aliases on its layout, which the curve network's Tab menu reads.
TEST_F(PluginSearchAliasesTest, CurveKernelCarriesItsOldNamesAsSearchAliases)
{
    ASSERT_TRUE(highestPlugin(PLUGINID_CURVE_KERNEL) != 0);
    const NetworkNodeLayout* layout = NetworkNode::findLayout(PLUGINID_CURVE_KERNEL);
    ASSERT_TRUE(layout != 0);
    EXPECT_EQ(layout->label, "Curve Kernel");

    const PluginsMap& plugins = appPTR->getPluginsList();
    const std::vector<std::string>& aliases = layout->searchAliases;
    for (const std::string oldName : { "curvewrangle", "wrangle" }) {
        EXPECT_TRUE(std::find(aliases.begin(), aliases.end(), oldName) != aliases.end()) << oldName;
        for (const auto& registered : plugins) {
            EXPECT_NE(lowered(registered.first), oldName) << registered.first;
        }
    }
}

TEST_F(PluginSearchAliasesTest, OnlyTheCurveKernelAnswersToWrangleInACurveNetwork)
{
    const PluginsMap& plugins = appPTR->getPluginsList();

    for (const auto& registered : plugins) {
        if ((registered.first.rfind("curve_", 0) != 0) || (registered.first == PLUGINID_CURVE_KERNEL)) {
            continue;
        }
        const NetworkNodeLayout* layout = NetworkNode::findLayout(registered.first);
        if (!layout) {
            continue;
        }
        const std::vector<std::string>& aliases = layout->searchAliases;
        EXPECT_TRUE(std::find(aliases.begin(), aliases.end(), "wrangle") == aliases.end()) << registered.first;
        EXPECT_TRUE(std::find(aliases.begin(), aliases.end(), "curvewrangle") == aliases.end()) << registered.first;
    }
}
