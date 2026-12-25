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

#include <exception>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/ImageKernel.h"
#include "Engine/Nodes/Geometry/GeoKernel.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Geometry/VolumeKernel.h"
#include "Engine/Nodes/Particles/ParticleKernel.h"
#include "Engine/Nodes/Particles/ParticleKernelGraph.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {
struct AliasCase {
    const char* alias;
    const char* pluginId;
};

const std::vector<AliasCase>&
aliasCases()
{
    static const std::vector<AliasCase> cases = {
        { "GeoWrangle", PLUGINID_NATRON_GEOKERNEL },
        { "geowrangle", PLUGINID_NATRON_GEOKERNEL },
        { "ImageWrangle", PLUGINID_NATRON_IMAGEKERNEL },
        { "imagewrangle", PLUGINID_NATRON_IMAGEKERNEL },
        { "VolumeWrangle", PLUGINID_NATRON_VOLUMEKERNEL },
        { "volumewrangle", PLUGINID_NATRON_VOLUMEKERNEL },
        { "ParticleWrangle", PLUGINID_NATRON_PARTICLEKERNEL },
        { "particlewrangle", PLUGINID_NATRON_PARTICLEKERNEL },
        { "geovop", PLUGINID_NATRON_GEOKERNELGRAPH },
        { "particlevop", PLUGINID_NATRON_PARTICLEKERNELGRAPH },
    };

    return cases;
}

std::string
lowered(const std::string& text)
{
    return QString::fromStdString(text).toLower().toStdString();
}
} // namespace

class PluginAliasTest
    : public BaseTest {
protected:
    NodePtr createByName(const std::string& name)
    {
        CreateNodeArgs args(name, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropSilent, true);

        return getApp()->createNode(args);
    }
};

TEST_F(PluginAliasTest, EachAliasCreatesItsKernelNode)
{
    for (const AliasCase& entry : aliasCases()) {
        EXPECT_EQ(appPTR->getPluginIDForAlias(entry.alias), std::string(entry.pluginId)) << entry.alias;
        const NodePtr node = createByName(entry.alias);
        EXPECT_TRUE(node != NULL) << entry.alias;
        if (node) {
            EXPECT_EQ(node->getPluginID(), std::string(entry.pluginId)) << entry.alias;
            node->destroyNode(false, false);
        }
    }
}

TEST_F(PluginAliasTest, AliasesAreNoPluginsSoNoMenuListsThem)
{
    const PluginsMap& plugins = appPTR->getPluginsList();
    for (const AliasCase& entry : aliasCases()) {
        EXPECT_TRUE(plugins.find(entry.pluginId) != plugins.end()) << entry.pluginId;
        for (const auto& registered : plugins) {
            EXPECT_NE(lowered(registered.first), lowered(entry.alias)) << entry.alias;
        }
        bool found = true;
        try {
            found = appPTR->getPluginBinary(QString::fromUtf8(entry.alias), -1, -1, false) != NULL;
        } catch (const std::exception&) {
            found = false;
        }
        EXPECT_FALSE(found) << entry.alias;
    }
}

TEST_F(PluginAliasTest, APluginIdIsNoAlias)
{
    for (const AliasCase& entry : aliasCases()) {
        EXPECT_TRUE(appPTR->getPluginIDForAlias(entry.pluginId).empty()) << entry.pluginId;
    }
    EXPECT_TRUE(appPTR->getPluginIDForAlias("wrangle").empty());
}
