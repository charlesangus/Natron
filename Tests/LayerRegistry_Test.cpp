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

#include <list>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QLatin1Char>
#include <QObject>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

#include <ofxImageEffect.h>

NATRON_NAMESPACE_USING

TEST(LayerRegistry, BuiltinOrder)
{
    LayerRegistry registry;
    std::shared_ptr<const std::vector<LayerRegistryEntry>> snap = registry.snapshot();

    ASSERT_EQ(18u, snap->size());
    EXPECT_EQ(std::string(kNatronColorViewRGBA), (*snap)[0].desc.getLayerID());
    EXPECT_EQ(LayerRegistryEntry::eOriginBuiltin, (*snap)[0].origin);
    EXPECT_EQ(std::string(kNatronColorViewRGB), (*snap)[1].desc.getLayerID());
    EXPECT_EQ(std::string(kNatronColorViewAlpha), (*snap)[2].desc.getLayerID());
    EXPECT_EQ(std::string(kNatronColorViewXY), (*snap)[3].desc.getLayerID());
    EXPECT_EQ(std::string(kNatronDisparityLeftLayerID), (*snap)[4].desc.getLayerID());
    EXPECT_EQ(std::string(kNatronDisparityRightLayerID), (*snap)[5].desc.getLayerID());
    EXPECT_EQ(std::string(kNatronBackwardMotionVectorsLayerID), (*snap)[6].desc.getLayerID());
    EXPECT_EQ(std::string(kNatronForwardMotionVectorsLayerID), (*snap)[7].desc.getLayerID());
    EXPECT_EQ("depth", (*snap)[8].desc.getLayerID());
    EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snap)[8].origin);
    EXPECT_EQ("primId", (*snap)[9].desc.getLayerID());
    EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snap)[9].origin);
    EXPECT_EQ("normal", (*snap)[10].desc.getLayerID());
    EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snap)[10].origin);
    EXPECT_EQ("P", (*snap)[11].desc.getLayerID());
    EXPECT_EQ(3, (*snap)[11].desc.getNumComponents());
    EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snap)[11].origin);
    EXPECT_EQ("deepMatte", (*snap)[12].desc.getLayerID());
    EXPECT_EQ(1, (*snap)[12].desc.getNumComponents());
    EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snap)[12].origin);
    EXPECT_EQ("density", (*snap)[13].desc.getLayerID());
    EXPECT_EQ(1, (*snap)[13].desc.getNumComponents());
    EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snap)[13].origin);
    EXPECT_EQ("temperature", (*snap)[14].desc.getLayerID());
    EXPECT_EQ(1, (*snap)[14].desc.getNumComponents());
    EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snap)[14].origin);
    EXPECT_EQ("vel", (*snap)[15].desc.getLayerID());
    EXPECT_EQ(std::vector<std::string>({ "x", "y" }), (*snap)[15].desc.getChannels());
    EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snap)[15].origin);
    EXPECT_EQ("fuel", (*snap)[16].desc.getLayerID());
    EXPECT_EQ(1, (*snap)[16].desc.getNumComponents());
    EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snap)[16].origin);
    EXPECT_EQ("flame", (*snap)[17].desc.getLayerID());
    EXPECT_EQ(1, (*snap)[17].desc.getNumComponents());
    EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snap)[17].origin);
}

TEST(LayerRegistry, ColorViewExactReaddIsUnchangedNoOp)
{
    LayerRegistry registry;
    std::string error;
    ImageLayerDesc rgba = ImageLayerDesc::getColorView(kNatronColorViewRGBA);

    EXPECT_EQ(LayerRegistry::eAddResultUnchanged, registry.add(rgba, LayerRegistryEntry::eOriginUser, &error));

    ImageLayerDesc found;
    ASSERT_TRUE(registry.find(kNatronColorViewRGBA, &found));
    ASSERT_EQ(4, found.getNumComponents());
    EXPECT_EQ("A", found.getChannels()[3]);
}

TEST(LayerRegistry, ReservedNamesRefused)
{
    LayerRegistry registry;
    std::string error;
    std::vector<std::string> ch(1, "A");

    ImageLayerDesc none("none", ch);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(none, LayerRegistryEntry::eOriginUser, &error));

    ImageLayerDesc all("all", ch);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(all, LayerRegistryEntry::eOriginUser, &error));

    ImageLayerDesc alphaChannelName("a", ch);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(alphaChannelName, LayerRegistryEntry::eOriginUser, &error));

    ImageLayerDesc backward("Backward", ch);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(backward, LayerRegistryEntry::eOriginUser, &error));

    ImageLayerDesc forwardUpper("FORWARD", ch);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(forwardUpper, LayerRegistryEntry::eOriginUser, &error));

    ImageLayerDesc disparityLower("disparityl", ch);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(disparityLower, LayerRegistryEntry::eOriginUser, &error));

    // The colour storage ID is the rgba view's name, so a one-channel "rgba" conflicts with the built-in.
    ImageLayerDesc storageId(kNatronColorLayerID, ch);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(storageId, LayerRegistryEntry::eOriginUser, &error));

    ImageLayerDesc rgbaUpper("RGBA", ch);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(rgbaUpper, LayerRegistryEntry::eOriginUser, &error));

    ImageLayerDesc xyUpper("XY", ch);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(xyUpper, LayerRegistryEntry::eOriginUser, &error));

    // "rgba" is a built-in with channels {R,G,B,A}: re-adding it with different channels hits
    // the built-in-conflict path in add(), not isRefusedReservedName, but is refused all the same.
    std::vector<std::string> xOnly(1, "X");
    ImageLayerDesc rgbaWithX(kNatronColorViewRGBA, xOnly);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(rgbaWithX, LayerRegistryEntry::eOriginUser, &error));
}

TEST(LayerRegistry, FormerLabelsAreOrdinaryNames)
{
    LayerRegistry registry;
    std::string error;
    std::vector<std::string> ch(1, "R");

    EXPECT_EQ(LayerRegistry::eAddResultAdded, registry.add(ImageLayerDesc("Color", ch), LayerRegistryEntry::eOriginUser, &error)) << error;
    EXPECT_EQ(LayerRegistry::eAddResultAdded, registry.add(ImageLayerDesc("Motion", ch), LayerRegistryEntry::eOriginUser, &error)) << error;
    EXPECT_TRUE(registry.contains("Color"));
    EXPECT_TRUE(registry.contains("Motion"));
}

TEST(LayerRegistry, BuiltinChannelNames)
{
    LayerRegistry registry;
    ImageLayerDesc found;

    ASSERT_TRUE(registry.find(kNatronForwardMotionVectorsLayerID, &found));
    EXPECT_EQ(std::vector<std::string>({ "u", "v" }), found.getChannels());
    ASSERT_TRUE(registry.find(kNatronBackwardMotionVectorsLayerID, &found));
    EXPECT_EQ(std::vector<std::string>({ "u", "v" }), found.getChannels());
    ASSERT_TRUE(registry.find(kNatronDisparityLeftLayerID, &found));
    EXPECT_EQ(std::vector<std::string>({ "x", "y" }), found.getChannels());
    ASSERT_TRUE(registry.find(kNatronDisparityRightLayerID, &found));
    EXPECT_EQ(std::vector<std::string>({ "x", "y" }), found.getChannels());
    ASSERT_TRUE(registry.find("normal", &found));
    EXPECT_EQ(std::vector<std::string>({ "x", "y", "z" }), found.getChannels());
    ASSERT_TRUE(registry.find("depth", &found));
    EXPECT_EQ(std::vector<std::string>({ "Z" }), found.getChannels());
}

TEST(LayerRegistry, DottedIdRefusedUnlessFromFile)
{
    LayerRegistry registry;
    std::string error;
    std::vector<std::string> ch(1, "R");
    ImageLayerDesc dotted("light1.diffuse", ch);

    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(dotted, LayerRegistryEntry::eOriginUser, &error));
    EXPECT_EQ(LayerRegistry::eAddResultAdded, registry.add(dotted, LayerRegistryEntry::eOriginFile, &error));
    EXPECT_TRUE(registry.contains("light1.diffuse"));
}

TEST(LayerRegistry, FiveChannelsRefused)
{
    LayerRegistry registry;
    std::string error;
    std::vector<std::string> ch;
    ch.push_back("R");
    ch.push_back("G");
    ch.push_back("B");
    ch.push_back("A");
    ch.push_back("Z");
    ImageLayerDesc five("five", ch);

    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(five, LayerRegistryEntry::eOriginUser, &error));
    EXPECT_FALSE(error.empty());
}

TEST(LayerRegistry, DuplicateIdenticalIsUnchanged)
{
    LayerRegistry registry;
    std::string error;
    std::vector<std::string> ch;
    ch.push_back("R");
    ch.push_back("G");
    ch.push_back("B");
    ImageLayerDesc diffuse("diffuse", ch);

    ASSERT_EQ(LayerRegistry::eAddResultAdded, registry.add(diffuse, LayerRegistryEntry::eOriginFile, &error));
    EXPECT_EQ(LayerRegistry::eAddResultUnchanged, registry.add(diffuse, LayerRegistryEntry::eOriginFile, &error));
}

TEST(LayerRegistry, FileUnionGrowsChannels)
{
    LayerRegistry registry;
    std::string error;
    std::vector<std::string> rgb;
    rgb.push_back("R");
    rgb.push_back("G");
    rgb.push_back("B");
    ImageLayerDesc diffuseRgb("diffuse", rgb);
    ASSERT_EQ(LayerRegistry::eAddResultAdded, registry.add(diffuseRgb, LayerRegistryEntry::eOriginFile, &error));

    std::vector<std::string> rgba;
    rgba.push_back("R");
    rgba.push_back("G");
    rgba.push_back("B");
    rgba.push_back("A");
    ImageLayerDesc diffuseRgba("diffuse", rgba);
    EXPECT_EQ(LayerRegistry::eAddResultGrown, registry.add(diffuseRgba, LayerRegistryEntry::eOriginFile, &error));

    ImageLayerDesc found;
    ASSERT_TRUE(registry.find("diffuse", &found));
    ASSERT_EQ(4, found.getNumComponents());
    EXPECT_EQ("R", found.getChannels()[0]);
    EXPECT_EQ("G", found.getChannels()[1]);
    EXPECT_EQ("B", found.getChannels()[2]);
    EXPECT_EQ("A", found.getChannels()[3]);
}

TEST(LayerRegistry, FileReorderedIdenticalSetIsUnchanged)
{
    LayerRegistry registry;
    std::string error;
    std::vector<std::string> rgb;
    rgb.push_back("R");
    rgb.push_back("G");
    rgb.push_back("B");
    ImageLayerDesc diffuseRgb("diffuse", rgb);
    ASSERT_EQ(LayerRegistry::eAddResultAdded, registry.add(diffuseRgb, LayerRegistryEntry::eOriginFile, &error));

    std::vector<std::string> bgr;
    bgr.push_back("B");
    bgr.push_back("G");
    bgr.push_back("R");
    ImageLayerDesc diffuseBgr("diffuse", bgr);
    EXPECT_EQ(LayerRegistry::eAddResultUnchanged, registry.add(diffuseBgr, LayerRegistryEntry::eOriginFile, &error));

    std::vector<std::string> gr;
    gr.push_back("G");
    gr.push_back("R");
    ImageLayerDesc diffuseGr("diffuse", gr);
    EXPECT_EQ(LayerRegistry::eAddResultUnchanged, registry.add(diffuseGr, LayerRegistryEntry::eOriginFile, &error));

    ImageLayerDesc found;
    ASSERT_TRUE(registry.find("diffuse", &found));
    ASSERT_EQ(3, found.getNumComponents());
    EXPECT_EQ("R", found.getChannels()[0]);
    EXPECT_EQ("G", found.getChannels()[1]);
    EXPECT_EQ("B", found.getChannels()[2]);
}

TEST(LayerRegistry, UserConflictRefused)
{
    LayerRegistry registry;
    std::string error;
    std::vector<std::string> rgb;
    rgb.push_back("R");
    rgb.push_back("G");
    rgb.push_back("B");
    ImageLayerDesc diffuseRgb("diffuse", rgb);
    ASSERT_EQ(LayerRegistry::eAddResultAdded, registry.add(diffuseRgb, LayerRegistryEntry::eOriginUser, &error));

    std::vector<std::string> rgba;
    rgba.push_back("R");
    rgba.push_back("G");
    rgba.push_back("B");
    rgba.push_back("A");
    ImageLayerDesc diffuseRgba("diffuse", rgba);
    EXPECT_EQ(LayerRegistry::eAddResultRefused, registry.add(diffuseRgba, LayerRegistryEntry::eOriginUser, &error));
    EXPECT_FALSE(error.empty());
}

TEST(LayerRegistry, RemoveBuiltinRefused)
{
    LayerRegistry registry;
    std::string error;

    EXPECT_FALSE(registry.remove(kNatronColorViewRGB, &error));
    EXPECT_FALSE(error.empty());
}

TEST(LayerRegistry, ToStoragePlanesFoldsColorViewsToOneRGBAEntry)
{
    LayerRegistry registry;
    std::shared_ptr<const std::vector<LayerRegistryEntry>> snap = registry.snapshot();

    std::list<ImageLayerDesc> storagePlanes;
    LayerRegistry::toStoragePlanes(snap, &storagePlanes);

    int colorCount = 0;
    bool colorIsRgba = false;
    for (std::list<ImageLayerDesc>::const_iterator it = storagePlanes.begin(); it != storagePlanes.end(); ++it) {
        if (it->isColorLayer()) {
            ++colorCount;
            colorIsRgba = (it->getLayerID() == kNatronColorLayerID && it->getNumComponents() == 4);
        }
    }
    EXPECT_EQ(1, colorCount);
    EXPECT_TRUE(colorIsRgba);

    // Non-colour entries survive untouched: disparityL, disparityR, backward, forward, depth, primId, normal, P, deepMatte, density, temperature, vel, fuel, flame.
    EXPECT_EQ(std::size_t(18 - 4 + 1), storagePlanes.size());
}

TEST(LayerRegistry, RemoveDepthSucceeds)
{
    LayerRegistry registry;
    std::string error;

    EXPECT_TRUE(registry.remove("depth", &error));
    EXPECT_FALSE(registry.contains("depth"));
}

TEST(LayerRegistry, GroupChannelNames)
{
    std::vector<std::string> flat;
    flat.push_back("R");
    flat.push_back("G");
    flat.push_back("B");
    flat.push_back("A");
    flat.push_back("Z");
    flat.push_back("diffuse.R");
    flat.push_back("diffuse.G");

    std::vector<ImageLayerDesc> layers;
    LayerRegistry::groupChannelNames(flat, &layers);

    ASSERT_EQ(3u, layers.size());

    EXPECT_EQ(std::string(kNatronColorLayerID), layers[0].getLayerID());
    ASSERT_EQ(4, layers[0].getNumComponents());
    EXPECT_EQ("R", layers[0].getChannels()[0]);
    EXPECT_EQ("G", layers[0].getChannels()[1]);
    EXPECT_EQ("B", layers[0].getChannels()[2]);
    EXPECT_EQ("A", layers[0].getChannels()[3]);

    EXPECT_EQ("depth", layers[1].getLayerID());
    ASSERT_EQ(1, layers[1].getNumComponents());
    EXPECT_EQ("Z", layers[1].getChannels()[0]);

    EXPECT_EQ("diffuse", layers[2].getLayerID());
    ASSERT_EQ(2, layers[2].getNumComponents());
    EXPECT_EQ("R", layers[2].getChannels()[0]);
    EXPECT_EQ("G", layers[2].getChannels()[1]);
}

TEST(LayerRegistry, SnapshotIsStableAcrossAdd)
{
    LayerRegistry registry;
    std::shared_ptr<const std::vector<LayerRegistryEntry>> before = registry.snapshot();
    std::size_t sizeBefore = before->size();

    std::string error;
    std::vector<std::string> ch(1, "R");
    ImageLayerDesc newLayer("extra", ch);
    registry.add(newLayer, LayerRegistryEntry::eOriginUser, &error);

    EXPECT_EQ(sizeBefore, before->size());

    std::shared_ptr<const std::vector<LayerRegistryEntry>> after = registry.snapshot();
    EXPECT_EQ(sizeBefore + 1, after->size());
}

namespace {

bool
findOrigin(const ProjectPtr& project,
           const std::string& id,
           LayerRegistryEntry::OriginEnum* origin)
{
    std::shared_ptr<const std::vector<LayerRegistryEntry>> snapshot = project->getLayerRegistrySnapshot();

    for (std::vector<LayerRegistryEntry>::const_iterator it = snapshot->begin(); it != snapshot->end(); ++it) {
        if (it->desc.getLayerID() == id) {
            *origin = it->origin;

            return true;
        }
    }

    return false;
}

} // namespace

// A Read node's produced (non-Color) planes are registered at the project level as soon as the
// node exists, with origin eOriginFile; pointing the same Read at a file that no longer carries
// those planes must not unregister them (Nuke behaviour: a channel, once known, stays known).
TEST_F(BaseTest, ReadRegistersFileLayers)
{
    ProjectPtr project = getApp()->getProject();

    project->reset(false, true);

    CreateNodeArgs readerArgs(_readPluginID.toStdString(), getApp()->getProject());
    readerArgs.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, std::string(NATRON_TESTS_FIXTURES_DIR "/flat-three-layers.exr"));
    NodePtr reader = getApp()->createNode(readerArgs);
    ASSERT_TRUE(bool(reader)) << "node creation failed for " << _readPluginID.toStdString();

    LayerRegistryEntry::OriginEnum origin;
    ASSERT_TRUE(findOrigin(project, "diffuse", &origin));
    EXPECT_EQ(LayerRegistryEntry::eOriginFile, origin);
    ASSERT_TRUE(findOrigin(project, "specular", &origin));
    EXPECT_EQ(LayerRegistryEntry::eOriginFile, origin);

    KnobFilePtr fileKnob = std::dynamic_pointer_cast<KnobFile>(reader->getKnobByName(kOfxImageEffectFileParamName));
    ASSERT_TRUE(bool(fileKnob));
    fileKnob->setValue(std::string(NATRON_TESTS_FIXTURES_DIR "/flat-rgba-only.exr"));
    reader->forceRefreshAllInputRelatedData();

    EXPECT_TRUE(findOrigin(project, "diffuse", &origin));
    EXPECT_TRUE(findOrigin(project, "specular", &origin));

    project->reset(false, true);
} // TEST_F(BaseTest, ReadRegistersFileLayers)

// Loading a project whose Read nodes' files have not changed must restore the exact same
// registry that was saved, and emit projectLayersChanged() exactly once (not once per node whose
// produced layers get re-registered during the load).
TEST_F(BaseTest, LoadWithUnchangedFilesDoesNotChangeRegistry)
{
    ProjectPtr project = getApp()->getProject();

    project->reset(false, true);

    CreateNodeArgs readerArgs(_readPluginID.toStdString(), getApp()->getProject());
    readerArgs.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, std::string(NATRON_TESTS_FIXTURES_DIR "/flat-three-layers.exr"));
    NodePtr reader = getApp()->createNode(readerArgs);
    ASSERT_TRUE(bool(reader)) << "node creation failed for " << _readPluginID.toStdString();

    LayerRegistryEntry::OriginEnum origin;
    ASSERT_TRUE(findOrigin(project, "diffuse", &origin));
    ASSERT_TRUE(findOrigin(project, "specular", &origin));

    std::shared_ptr<const std::vector<LayerRegistryEntry>> beforeSnapshot = project->getLayerRegistrySnapshot();
    const std::vector<LayerRegistryEntry> before(*beforeSnapshot);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("unchanged-files.ntpz");

    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    project->reset(false, true);

    int layersChangedCount = 0;
    // The project outlives this test in a single-process run; the scoped receiver drops the
    // connection before layersChangedCount goes out of scope.
    QObject connectionScope;
    QObject::connect(project.get(), &Project::projectLayersChanged, &connectionScope, [&layersChangedCount]() { ++layersChangedCount; }, Qt::DirectConnection);

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    EXPECT_EQ(1, layersChangedCount);

    std::shared_ptr<const std::vector<LayerRegistryEntry>> afterSnapshot = project->getLayerRegistrySnapshot();
    ASSERT_EQ(before.size(), afterSnapshot->size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_EQ(before[i].desc.getLayerID(), (*afterSnapshot)[i].desc.getLayerID());
        EXPECT_EQ(before[i].origin, (*afterSnapshot)[i].origin);
        EXPECT_EQ(before[i].desc.getNumComponents(), (*afterSnapshot)[i].desc.getNumComponents());
    }

    project->reset(false, true);
} // TEST_F(BaseTest, LoadWithUnchangedFilesDoesNotChangeRegistry)

// Selecting a registered layer on a downstream node's channel set makes that node a
// "user" of the layer (Node::getReferencedLayerIDs()); Project::removeLayer() must then refuse
// and name the referencing node.
TEST_F(BaseTest, ReferencedLayerCannotBeRemoved)
{
    ProjectPtr project = getApp()->getProject();

    project->reset(false, true);

    CreateNodeArgs readerArgs(_readPluginID.toStdString(), getApp()->getProject());
    readerArgs.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, std::string(NATRON_TESTS_FIXTURES_DIR "/flat-three-layers.exr"));
    NodePtr reader = getApp()->createNode(readerArgs);
    ASSERT_TRUE(bool(reader)) << "node creation failed for " << _readPluginID.toStdString();

    NodePtr blur = createNode(QString::fromUtf8("Blur"));
    ASSERT_TRUE(bool(blur));

    connectNodes(reader, blur, 0, true);

    KnobChannelSetPtr channelsKnob = std::dynamic_pointer_cast<KnobChannelSet>(blur->getKnobByName(kNodeParamChannelSet));
    ASSERT_TRUE(bool(channelsKnob));
    channelsKnob->addLayer("diffuse", 0);

    std::string error;
    EXPECT_FALSE(project->removeLayer("diffuse", &error));
    EXPECT_NE(std::string::npos, error.find(blur->getScriptName_mt_safe()));

    std::list<NodePtr> users;
    project->getLayerUsers("diffuse", &users);
    bool foundBlur = false;
    for (std::list<NodePtr>::const_iterator it = users.begin(); it != users.end(); ++it) {
        if (*it == blur) {
            foundBlur = true;
        }
    }
    EXPECT_TRUE(foundBlur);

    project->reset(false, true);
} // TEST_F(BaseTest, ReferencedLayerCannotBeRemoved)

static bool
findLayersKnobRow(const KnobTablePtr& knob, const std::string& label, std::vector<std::string>* row)
{
    std::list<std::vector<std::string>> table;

    knob->getTable(&table);
    for (std::list<std::vector<std::string>>::const_iterator it = table.begin(); it != table.end(); ++it) {
        if ((*it)[0] == label) {
            *row = *it;

            return true;
        }
    }

    return false;
}

// The project "Layers" page knob is a read-only view of the registry: one row per
// registered layer with its channels and the number of referencing nodes, kept in sync
// with registry mutations and with layer selections on nodes.
TEST_F(BaseTest, LayersKnobMirrorsRegistryAndUsers)
{
    ProjectPtr project = getApp()->getProject();

    project->reset(false, true);

    KnobTablePtr layersKnob = std::dynamic_pointer_cast<KnobTable>(project->getKnobByName("defaultLayers"));
    ASSERT_TRUE(bool(layersKnob));
    EXPECT_EQ(3, layersKnob->getColumnsCount());

    std::vector<std::string> row;
    EXPECT_TRUE(findLayersKnobRow(layersKnob, "rgba", &row));
    EXPECT_EQ(std::string("R G B A"), row[1]);
    EXPECT_EQ(std::string("0"), row[2]);
    EXPECT_FALSE(findLayersKnobRow(layersKnob, "diffuse", &row));

    {
        std::list<std::vector<std::string>> table;
        layersKnob->getTable(&table);
        ASSERT_GE(table.size(), std::size_t(4));
        std::list<std::vector<std::string>>::const_iterator rowIt = table.begin();
        EXPECT_EQ(std::string("rgba"), (*rowIt)[0]);
        ++rowIt;
        EXPECT_EQ(std::string("rgb"), (*rowIt)[0]);
        ++rowIt;
        EXPECT_EQ(std::string("alpha"), (*rowIt)[0]);
        ++rowIt;
        EXPECT_EQ(std::string("xy"), (*rowIt)[0]);
    }

    CreateNodeArgs readerArgs(_readPluginID.toStdString(), getApp()->getProject());
    readerArgs.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, std::string(NATRON_TESTS_FIXTURES_DIR "/flat-three-layers.exr"));
    NodePtr reader = getApp()->createNode(readerArgs);
    ASSERT_TRUE(bool(reader));

    EXPECT_TRUE(findLayersKnobRow(layersKnob, "diffuse", &row));
    EXPECT_EQ(std::string("0"), row[2]);
    EXPECT_TRUE(findLayersKnobRow(layersKnob, "specular", &row));

    NodePtr blur = createNode(QString::fromUtf8("Blur"));
    ASSERT_TRUE(bool(blur));
    connectNodes(reader, blur, 0, true);

    KnobChannelSetPtr channelsKnob = std::dynamic_pointer_cast<KnobChannelSet>(blur->getKnobByName(kNodeParamChannelSet));
    ASSERT_TRUE(bool(channelsKnob));
    channelsKnob->addLayer("diffuse", 0);

    EXPECT_TRUE(findLayersKnobRow(layersKnob, "diffuse", &row));
    EXPECT_EQ(std::string("1"), row[2]);

    std::string error;
    EXPECT_FALSE(project->removeLayer("diffuse", &error));
    EXPECT_TRUE(findLayersKnobRow(layersKnob, "diffuse", &row));

    EXPECT_TRUE(project->removeLayer("specular", &error)) << error;
    EXPECT_FALSE(findLayersKnobRow(layersKnob, "specular", &row));

    project->reset(false, true);
    EXPECT_FALSE(findLayersKnobRow(layersKnob, "diffuse", &row));
    EXPECT_TRUE(findLayersKnobRow(layersKnob, "rgba", &row));
} // TEST_F(BaseTest, LayersKnobMirrorsRegistryAndUsers)

static bool
containsLayerID(const std::list<ImageLayerDesc>& layers, const std::string& id)
{
    for (std::list<ImageLayerDesc>::const_iterator it = layers.begin(); it != layers.end(); ++it) {
        if (it->getLayerID() == id) {
            return true;
        }
    }

    return false;
}

// getPresentLayers()/getAvailableLayers() must key the input's components-needed query on the
// input's own hash, not the caller's: otherwise the answer is cached under the caller's hash in
// the input's ActionsCache, and the input's plane list can go stale (or pollute the input's cache)
// with entries the input's own hash never indexes.
//
// A connected node's hash folds in every upstream hash (Node::computeHashInternal()), so a real
// file change on the reader necessarily changes the Blur's hash too: that part isn't the
// regression to catch here. What this exercises is that querying the input through a downstream
// node (inputNb >= 0) still tracks the input's current metadata, the same way querying it directly
// (inputNb == -1) already did before this fix.
TEST_F(BaseTest, PresentLayersFollowInputMetadataChange)
{
    ProjectPtr project = getApp()->getProject();

    project->reset(false, true);

    CreateNodeArgs readerArgs(_readPluginID.toStdString(), getApp()->getProject());
    readerArgs.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, std::string(NATRON_TESTS_FIXTURES_DIR "/flat-three-layers.exr"));
    NodePtr reader = getApp()->createNode(readerArgs);
    ASSERT_TRUE(bool(reader)) << "node creation failed for " << _readPluginID.toStdString();

    NodePtr blur = createNode(QString::fromUtf8("Blur"));
    ASSERT_TRUE(bool(blur));

    connectNodes(reader, blur, 0, true);

    std::list<ImageLayerDesc> layersBefore;
    blur->getEffectInstance()->getPresentLayers(0, ViewIdx(0), 0, &layersBefore);
    EXPECT_TRUE(containsLayerID(layersBefore, "diffuse"));

    std::list<ImageLayerDesc> readerOwnLayersBefore;
    reader->getEffectInstance()->getPresentLayers(0, ViewIdx(0), -1, &readerOwnLayersBefore);
    EXPECT_TRUE(containsLayerID(readerOwnLayersBefore, "diffuse"));

    KnobFilePtr fileKnob = std::dynamic_pointer_cast<KnobFile>(reader->getKnobByName(kOfxImageEffectFileParamName));
    ASSERT_TRUE(bool(fileKnob));
    fileKnob->setValue(std::string(NATRON_TESTS_FIXTURES_DIR "/flat-rgba-only.exr"));
    reader->forceRefreshAllInputRelatedData();

    std::list<ImageLayerDesc> readerOwnLayersAfter;
    reader->getEffectInstance()->getPresentLayers(0, ViewIdx(0), -1, &readerOwnLayersAfter);
    EXPECT_FALSE(containsLayerID(readerOwnLayersAfter, "diffuse"));
    EXPECT_FALSE(containsLayerID(readerOwnLayersAfter, "specular"));

    std::list<ImageLayerDesc> layersAfter;
    blur->getEffectInstance()->getPresentLayers(0, ViewIdx(0), 0, &layersAfter);
    EXPECT_FALSE(containsLayerID(layersAfter, "diffuse"));
    EXPECT_FALSE(containsLayerID(layersAfter, "specular"));

    project->reset(false, true);
} // TEST_F(BaseTest, PresentLayersFollowInputMetadataChange)

// A file with an R/G/B/A layer plus named layers reports Color at the file's own RGBA channel
// count alongside every named layer.
TEST_F(BaseTest, ReadPresentLayersReportsColorRgbaPlusNamedLayers)
{
    CreateNodeArgs readerArgs(_readPluginID.toStdString(), getApp()->getProject());
    readerArgs.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, std::string(NATRON_TESTS_FIXTURES_DIR "/flat-three-layers.exr"));
    NodePtr reader = getApp()->createNode(readerArgs);
    ASSERT_TRUE(bool(reader)) << "node creation failed for " << _readPluginID.toStdString();

    std::list<ImageLayerDesc> present;
    reader->getEffectInstance()->getPresentLayers(0, ViewIdx(0), -1, &present);

    static const std::set<std::string> expected = { kNatronColorLayerID, "diffuse", "specular" };
    std::set<std::string> ids;
    for (std::list<ImageLayerDesc>::const_iterator it = present.begin(); it != present.end(); ++it) {
        ids.insert(it->getLayerID());
        if (it->isColorLayer()) {
            EXPECT_EQ(4, it->getNumComponents());
        } else {
            EXPECT_EQ(3, it->getNumComponents());
        }
    }
    EXPECT_EQ(expected, ids);
} // TEST_F(BaseTest, ReadPresentLayersReportsColorRgbaPlusNamedLayers)

// A plain RGBA file with no named layers reports Color only.
TEST_F(BaseTest, ReadPresentLayersRgbaOnlyFileReportsColorOnly)
{
    CreateNodeArgs readerArgs(_readPluginID.toStdString(), getApp()->getProject());
    readerArgs.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, std::string(NATRON_TESTS_FIXTURES_DIR "/flat-rgba-only.exr"));
    NodePtr reader = getApp()->createNode(readerArgs);
    ASSERT_TRUE(bool(reader)) << "node creation failed for " << _readPluginID.toStdString();

    std::list<ImageLayerDesc> present;
    reader->getEffectInstance()->getPresentLayers(0, ViewIdx(0), -1, &present);

    ASSERT_EQ(std::size_t(1), present.size());
    EXPECT_EQ(std::string(kNatronColorLayerID), present.front().getLayerID());
    EXPECT_EQ(4, present.front().getNumComponents());
} // TEST_F(BaseTest, ReadPresentLayersRgbaOnlyFileReportsColorOnly)

// A file with no R/G/B/A layer at all still reports Color (rendered black) beside its named
// layers; no file layer is copied into it.
TEST_F(BaseTest, ReadPresentLayersNoColorFileStillReportsColor)
{
    CreateNodeArgs readerArgs(_readPluginID.toStdString(), getApp()->getProject());
    readerArgs.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, std::string(NATRON_TESTS_FIXTURES_DIR "/flat-no-color-layers.exr"));
    NodePtr reader = getApp()->createNode(readerArgs);
    ASSERT_TRUE(bool(reader)) << "node creation failed for " << _readPluginID.toStdString();

    std::list<ImageLayerDesc> present;
    reader->getEffectInstance()->getPresentLayers(0, ViewIdx(0), -1, &present);

    static const std::set<std::string> expected = { kNatronColorLayerID, "diffuse", "specular" };
    std::set<std::string> ids;
    bool foundColor = false;
    for (std::list<ImageLayerDesc>::const_iterator it = present.begin(); it != present.end(); ++it) {
        ids.insert(it->getLayerID());
        if (it->isColorLayer()) {
            foundColor = true;
        } else {
            EXPECT_EQ(3, it->getNumComponents());
        }
    }
    EXPECT_TRUE(foundColor);
    EXPECT_EQ(expected, ids);
} // TEST_F(BaseTest, ReadPresentLayersNoColorFileStillReportsColor)

static int
layerUsersInTable(const KnobTablePtr& knob, const std::string& label)
{
    std::vector<std::string> row;

    if (!findLayersKnobRow(knob, label, &row) || (row.size() < 3)) {
        return -1;
    }

    return std::stoi(row[2]);
}

static void
expectTableMatchesAFullRecount(const ProjectPtr& project, const KnobTablePtr& knob)
{
    std::list<std::vector<std::string>> counted;

    knob->getTable(&counted);
    project->emitProjectLayersChangedSignal();
    std::list<std::vector<std::string>> recounted;
    knob->getTable(&recounted);
    EXPECT_EQ(recounted, counted);
}

// "Used by" is kept by counting each node's change rather than by walking every node, so after
// each kind of change it must equal what a walk of the whole project counts.
TEST_F(BaseTest, LayerUsersFollowEachNodeChange)
{
    ProjectPtr project = getApp()->getProject();

    project->reset(false, true);

    KnobTablePtr layersKnob = std::dynamic_pointer_cast<KnobTable>(project->getKnobByName("defaultLayers"));
    ASSERT_TRUE(bool(layersKnob));
    const int initial = layerUsersInTable(layersKnob, "xy");
    ASSERT_GE(initial, 0);

    NodePtr blur = createNode(QString::fromUtf8("Blur"));
    ASSERT_TRUE(bool(blur));
    KnobChannelSetPtr channels = std::dynamic_pointer_cast<KnobChannelSet>(blur->getKnobByName(kNodeParamChannelSet));
    ASSERT_TRUE(bool(channels));
    channels->addLayer("xy", 0);
    EXPECT_EQ(initial + 1, layerUsersInTable(layersKnob, "xy"));
    expectTableMatchesAFullRecount(project, layersKnob);

    blur->deactivate();
    EXPECT_EQ(initial, layerUsersInTable(layersKnob, "xy"));
    expectTableMatchesAFullRecount(project, layersKnob);
    blur->activate();
    EXPECT_EQ(initial + 1, layerUsersInTable(layersKnob, "xy"));
    expectTableMatchesAFullRecount(project, layersKnob);

    CreateNodeArgs groupArgs(PLUGINID_NATRON_GROUP, project);
    groupArgs.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
    groupArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr group = getApp()->createNode(groupArgs);
    ASSERT_TRUE(bool(group));
    NodeCollectionPtr inside = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    ASSERT_TRUE(bool(inside));
    CreateNodeArgs innerArgs("Blur", inside);
    innerArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr innerBlur = getApp()->createNode(innerArgs);
    ASSERT_TRUE(bool(innerBlur));
    KnobChannelSetPtr innerChannels = std::dynamic_pointer_cast<KnobChannelSet>(innerBlur->getKnobByName(kNodeParamChannelSet));
    ASSERT_TRUE(bool(innerChannels));
    innerChannels->addLayer("xy", 0);
    EXPECT_EQ(initial + 2, layerUsersInTable(layersKnob, "xy"));
    expectTableMatchesAFullRecount(project, layersKnob);

    group->deactivate();
    EXPECT_EQ(initial + 1, layerUsersInTable(layersKnob, "xy"));
    expectTableMatchesAFullRecount(project, layersKnob);
    group->activate();
    EXPECT_EQ(initial + 2, layerUsersInTable(layersKnob, "xy"));
    expectTableMatchesAFullRecount(project, layersKnob);

    innerBlur->destroyNode(true, false);
    innerBlur.reset();
    EXPECT_EQ(initial + 1, layerUsersInTable(layersKnob, "xy"));
    expectTableMatchesAFullRecount(project, layersKnob);

    blur->destroyNode(true, false);
    blur.reset();
    EXPECT_EQ(initial, layerUsersInTable(layersKnob, "xy"));
    expectTableMatchesAFullRecount(project, layersKnob);

    project->reset(false, true);
} // TEST_F(BaseTest, LayerUsersFollowEachNodeChange)
