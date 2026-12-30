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

#include <algorithm>
#include <cctype>
#include <exception>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QObject>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "OfxTestPlugins/natronTest/NatronTestPluginIDs.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Knob.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Channel/Shuffle.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/OfxLayerMapping.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Project.h"
#include "Engine/RFV.h"
#include "Engine/ViewIdx.h"

#include "Serialization/Bundle/ProjectBundle.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/ProjectBundleTestHelpers.h"
#include "Serialization/ProjectSerialization.h"
#include "Serialization/Yaml/BlobSink.h"
#include "Serialization/Yaml/ProjectYaml.h"

#include <ofxImageEffect.h>
#include <ofxNatron.h>

NATRON_NAMESPACE_USING

namespace {

std::string
lowerCase(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return (char)std::tolower(c); });

    return text;
}

Serialization::ProjectSerialization
readSavedProject(const QString& savedFilePath)
{
    try {
        return Serialization::ProjectBundleReader(savedFilePath.toStdString()).readProject();
    } catch (const std::exception& e) {
        ADD_FAILURE() << "Cannot read back " << savedFilePath.toStdString() << ": " << e.what();

        return Serialization::ProjectSerialization();
    }
}

void
collectKnobNames(const std::list<Serialization::NodeSerializationPtr>& nodes,
                 std::set<std::string>* names)
{
    for (const Serialization::NodeSerializationPtr& node : nodes) {
        for (const Serialization::KnobSerialization& knob : node->knobs) {
            names->insert(knob.name);
        }
        collectKnobNames(node->children, names);
    }
}

bool
writeBytes(const QString& path,
           const std::string& bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    return file.write(bytes.data(), (qint64)bytes.size()) == (qint64)bytes.size();
}

} // namespace

TEST(ProjectUserPagesYaml, RoundTripsPagesAndNestedGroup)
{
    Serialization::ProjectSerialization project;

    Serialization::GroupKnobSerialization page;
    page.name = "userPage";
    page.label = "Shot";

    Serialization::GroupKnobChildSerialization count;
    count.knob.name = "count";
    count.knob.typeName = "Int";
    count.knob.label = "Count";
    count.knob.isUserKnob = true;
    count.knob.isPersistent = true;
    count.knob.dimension = 1;
    Serialization::KnobDimensionSerialization countDimension;
    countDimension.value = Serialization::KnobValueSerialization(std::in_place_type<int>, 7);
    countDimension.defaultValue = Serialization::KnobValueSerialization(std::in_place_type<int>, 7);
    count.knob.dimensions.push_back(countDimension);
    page.children.push_back(count);

    Serialization::GroupKnobChildSerialization nested;
    nested.isGroup = true;
    nested.group.name = "details";
    nested.group.label = "Details";
    nested.group.isOpened = true;
    Serialization::GroupKnobChildSerialization note;
    note.knob.name = "note";
    note.knob.typeName = "String";
    note.knob.label = "Note";
    note.knob.isUserKnob = true;
    note.knob.isPersistent = true;
    note.knob.dimension = 1;
    Serialization::KnobDimensionSerialization noteDimension;
    noteDimension.value = Serialization::KnobValueSerialization(std::in_place_type<std::string>, std::string("hello"));
    noteDimension.defaultValue = Serialization::KnobValueSerialization(std::in_place_type<std::string>, std::string());
    note.knob.dimensions.push_back(noteDimension);
    // The decoder gives every String knob a string animation, empty when it has no keys.
    note.knob.stringAnimation.emplace();
    nested.group.children.push_back(note);
    page.children.push_back(nested);

    project.userPages.push_back(page);
    project.pagesOrder = { "userPage", "Node" };

    Serialization::MemoryBlobStore blobs;
    const std::string text = Serialization::encodeProjectYaml(project, blobs);
    EXPECT_NE(std::string::npos, text.find("userPages"));

    const Serialization::ProjectSerialization read = Serialization::decodeProjectYaml(text, blobs);
    EXPECT_EQ(project.pagesOrder, read.pagesOrder);
    ASSERT_EQ(1u, read.userPages.size());
    EXPECT_TRUE(project.userPages.front() == read.userPages.front());
    ASSERT_EQ(2u, read.userPages.front().children.size());
    EXPECT_TRUE(read.userPages.front().children.back().isGroup);
    EXPECT_EQ(std::string("note"), read.userPages.front().children.back().group.children.front().knob.name);
}

TEST(ProjectUserPagesYaml, EmptyPagesWriteNoKeys)
{
    Serialization::ProjectSerialization project;
    Serialization::MemoryBlobStore blobs;
    const std::string text = Serialization::encodeProjectYaml(project, blobs);
    EXPECT_EQ(std::string::npos, text.find("userPages"));
    EXPECT_EQ(std::string::npos, text.find("pages"));

    const Serialization::ProjectSerialization read = Serialization::decodeProjectYaml(text, blobs);
    EXPECT_TRUE(read.userPages.empty());
    EXPECT_TRUE(read.pagesOrder.empty());
}

TEST(ProjectOpenTarget, ClassifiesBundlesFoldersAndRefusals)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir = QDir::cleanPath(tmp.path()) + QLatin1Char('/');
    const QDir tmpDir(tmp.path());
    ASSERT_TRUE(tmpDir.mkpath(QString::fromUtf8("test")));
    ASSERT_TRUE(tmpDir.mkpath(QString::fromUtf8("empty")));
    ASSERT_TRUE(writeBytes(dir + QString::fromUtf8("test/project.yaml"), "format: natron-project\n"));
    ASSERT_TRUE(writeBytes(dir + QString::fromUtf8("renamed.bin"), std::string("PK\x03\x04", 4) + std::string(60, '\0')));
    ASSERT_TRUE(writeBytes(dir + QString::fromUtf8("old.ntp"), "<?xml version=\"1.0\"?>\n<!DOCTYPE boost_serialization>\n"));
    ASSERT_TRUE(writeBytes(dir + QString::fromUtf8("plain.ntp"), "not xml at all\n"));
    ASSERT_TRUE(writeBytes(dir + QString::fromUtf8("xml.ntpz"), "<?xml version=\"1.0\"?>\n"));
    ASSERT_TRUE(writeBytes(dir + QString::fromUtf8("image.png"), std::string("\x89PNG\r\n\x1a\n", 8) + std::string(56, '\0')));

    for (const char* folderPath : { "test", "test/", "test/project.yaml" }) {
        SCOPED_TRACE(folderPath);
        Project::OpenTarget target;
        QString error;
        ASSERT_TRUE(Project::classifyOpenTarget(dir + QString::fromUtf8(folderPath), &target, &error)) << error.toStdString();
        EXPECT_TRUE(target.isFolder);
        EXPECT_EQ((dir + QString::fromUtf8("test")).toStdString(), target.source.toStdString());
        EXPECT_EQ(dir.toStdString(), target.path.toStdString());
        EXPECT_EQ(std::string("test." NATRON_PROJECT_FILE_EXT), target.name.toStdString());
    }

    {
        Project::OpenTarget target;
        QString error;
        ASSERT_TRUE(Project::classifyOpenTarget(dir + QString::fromUtf8("renamed.bin"), &target, &error)) << error.toStdString();
        EXPECT_FALSE(target.isFolder);
        EXPECT_EQ((dir + QString::fromUtf8("renamed.bin")).toStdString(), target.source.toStdString());
        EXPECT_EQ(dir.toStdString(), target.path.toStdString());
        EXPECT_EQ(std::string("renamed.bin"), target.name.toStdString());
    }

    const struct {
        const char* fileName;
        const char* expected;
    } refused[] = {
        { "old.ntp", "Legacy .ntp projects are not supported." },
        { "plain.ntp", "Legacy .ntp projects are not supported." },
        { "xml.ntpz", "Legacy .ntp projects are not supported." },
        { "image.png", "image.png is not a " NATRON_APPLICATION_NAME " project" },
        { "empty", "empty is not a " NATRON_APPLICATION_NAME " project" },
        { "missing.ntpz", "no such file" },
    };
    for (const auto& refusal : refused) {
        SCOPED_TRACE(refusal.fileName);
        Project::OpenTarget target;
        QString error;
        EXPECT_FALSE(Project::classifyOpenTarget(dir + QString::fromUtf8(refusal.fileName), &target, &error));
        EXPECT_NE(std::string::npos, error.toStdString().find(refusal.expected)) << error.toStdString();
    }
}

// Exercises Project::saveProject()/loadProject() end to end: builds a generator -> writer graph,
// sets a distinctive value on one knob of each kind that Engine/*Serialization.h treats
// differently (Int, Double, Choice, String, File), then checks that node identity, the
// connection between the two nodes, and every one of those values survive a save/reset/load
// cycle.
TEST_F(BaseTest, RoundTripsNodesConnectionsAndKnobValues)
{
    ProjectPtr project = getApp()->getProject();

    NodePtr generator = createNode(_generatorPluginID);
    NodePtr writer = createNativeWriter();
    ASSERT_TRUE(bool(generator) && bool(writer));

    connectNodes(generator, writer, 0, true);

    const std::string generatorName = generator->getScriptName();
    const std::string writerName = writer->getScriptName();

    KnobInt* octaves = dynamic_cast<KnobInt*>(generator->getKnobByName("fbmOctaves").get());
    ASSERT_TRUE(octaves != NULL);
    octaves->setValue(11);

    KnobDouble* zSlope = dynamic_cast<KnobDouble*>(generator->getKnobByName("noiseZSlope").get());
    ASSERT_TRUE(zSlope != NULL);
    zSlope->setValue(0.6125);

    KnobChoice* noiseType = dynamic_cast<KnobChoice*>(generator->getKnobByName("noiseType").get());
    ASSERT_TRUE(noiseType != NULL);
    noiseType->setValueFromID("voronoi", 0);
    const std::string noiseTypeId = noiseType->getActiveEntry().id;
    ASSERT_EQ(std::string("voronoi"), noiseTypeId);

    KnobOutputFile* filename = dynamic_cast<KnobOutputFile*>(writer->getKnobByName("filename").get());
    ASSERT_TRUE(filename != NULL);
    const std::string outputPath("/tmp/natron-roundtrip-test.####.exr");
    filename->setValue(outputPath);

    KnobString* key1 = dynamic_cast<KnobString*>(writer->getKnobByName("contextKey1").get());
    ASSERT_TRUE(key1 != NULL);
    const std::string key1Value("roundtrip-marker");
    key1->setValue(key1Value);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("roundtrip.ntpz");

    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    ASSERT_TRUE(QFile::exists(savedFilePath));

    project->reset(false, true);
    ASSERT_TRUE(project->getNodeByName(generatorName).get() == NULL);
    ASSERT_TRUE(project->getNodeByName(writerName).get() == NULL);

    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr generator2 = project->getNodeByName(generatorName);
    NodePtr writer2 = project->getNodeByName(writerName);
    ASSERT_TRUE(bool(generator2));
    ASSERT_TRUE(bool(writer2));
    EXPECT_EQ(generatorName, generator2->getScriptName());
    EXPECT_EQ(writerName, writer2->getScriptName());
    EXPECT_EQ(generator2, writer2->getInput(0));

    KnobInt* octaves2 = dynamic_cast<KnobInt*>(generator2->getKnobByName("fbmOctaves").get());
    ASSERT_TRUE(octaves2 != NULL);
    EXPECT_EQ(11, octaves2->getValue());

    KnobDouble* zSlope2 = dynamic_cast<KnobDouble*>(generator2->getKnobByName("noiseZSlope").get());
    ASSERT_TRUE(zSlope2 != NULL);
    EXPECT_DOUBLE_EQ(0.6125, zSlope2->getValue());

    KnobChoice* noiseType2 = dynamic_cast<KnobChoice*>(generator2->getKnobByName("noiseType").get());
    ASSERT_TRUE(noiseType2 != NULL);
    EXPECT_EQ(noiseTypeId, noiseType2->getActiveEntry().id);

    KnobOutputFile* filename2 = dynamic_cast<KnobOutputFile*>(writer2->getKnobByName("filename").get());
    ASSERT_TRUE(filename2 != NULL);
    EXPECT_EQ(outputPath, filename2->getValue());

    KnobString* key1_2 = dynamic_cast<KnobString*>(writer2->getKnobByName("contextKey1").get());
    ASSERT_TRUE(key1_2 != NULL);
    EXPECT_EQ(key1Value, key1_2->getValue());
}

// The node hash is derived from content, so a node saved and reloaded must hash identically, and
// the saved file must not carry a knobs age.
TEST_F(BaseTest, RoundTripKeepsNodeHashAndWritesNoKnobsAge)
{
    ProjectPtr project = getApp()->getProject();

    NodePtr generator = createNode(_generatorPluginID);
    NodePtr writer = createNativeWriter();
    ASSERT_TRUE(bool(generator) && bool(writer));
    connectNodes(generator, writer, 0, true);

    KnobInt* octaves = dynamic_cast<KnobInt*>(generator->getKnobByName("fbmOctaves").get());
    ASSERT_TRUE(octaves != NULL);
    octaves->setValue(7);
    octaves->setValue(9);

    const std::string generatorName = generator->getScriptName();
    const std::string writerName = writer->getScriptName();
    const U64 generatorHash = generator->getHashValue();
    const U64 writerHash = writer->getHashValue();
    ASSERT_NE(U64(0), generatorHash);
    ASSERT_NE(U64(0), writerHash);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("hash-roundtrip.ntpz");

    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    const std::string projectYaml = readBundleMember(savedFilePath, Serialization::kBundleProjectMember);
    ASSERT_NE(std::string::npos, projectYaml.find(generatorName + ":")) << projectYaml;
    EXPECT_EQ(std::string::npos, lowerCase(projectYaml).find("knobsage")) << projectYaml;

    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr generator2 = project->getNodeByName(generatorName);
    NodePtr writer2 = project->getNodeByName(writerName);
    ASSERT_TRUE(bool(generator2) && bool(writer2));
    EXPECT_EQ(generatorHash, generator2->getHashValue());
    EXPECT_EQ(writerHash, writer2->getHashValue());
}

// An autosave thread can hold a node whose effect is gone: torn down, or not yet created.
TEST_F(BaseTest, NodeWithoutEffectSerializesEmpty)
{
    NodePtr generator = createNode(_generatorPluginID);
    ASSERT_TRUE(generator != nullptr);
    generator->destroyNode(true, false);
    ASSERT_TRUE(generator->getEffectInstance() == nullptr);

    Serialization::NodeSerialization serialization;
    generator->toSerialization(&serialization);
    EXPECT_TRUE(serialization.pluginID.empty());
    EXPECT_TRUE(serialization.knobs.empty());
}

static ImageLayerDesc
makeThreeChannelLayer(const std::string& id)
{
    std::vector<std::string> channels;

    channels.push_back("R");
    channels.push_back("G");
    channels.push_back("B");
    return ImageLayerDesc(id, channels);
}

// Exercises the project-level LayerRegistry (Project::addLayer/removeLayer/findLayer/
// getLayerRegistrySnapshot) through a save/reset/load cycle: built-ins are never written
// to the .ntpz, non-built-in layers (both user- and file-origin) are, project reset drops
// everything back to built-ins + depth, and loading restores exactly what was saved while
// emitting projectLayersChanged() exactly once.
TEST_F(BaseTest, RoundTripsLayerRegistry)
{
    ProjectPtr project = getApp()->getProject();

    project->reset(false, true);

    std::string error;
    ASSERT_EQ(LayerRegistry::eAddResultAdded,
              project->addLayer(makeThreeChannelLayer("diffuse"), LayerRegistryEntry::eOriginUser, &error))
        << error;
    ASSERT_EQ(LayerRegistry::eAddResultAdded,
              project->addLayer(makeThreeChannelLayer("specular"), LayerRegistryEntry::eOriginFile, &error))
        << error;

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("layers-roundtrip.ntpz");

    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    ASSERT_TRUE(QFile::exists(savedFilePath));

    {
        const Serialization::ProjectSerialization saved = readSavedProject(savedFilePath);
        std::set<std::string> savedLayerIDs;
        for (const Serialization::LayerRegistryEntrySerialization& entry : saved.layers) {
            savedLayerIDs.insert(entry.layer.layerID);
        }
        EXPECT_EQ(1u, savedLayerIDs.count("diffuse"));
        EXPECT_EQ(1u, savedLayerIDs.count("specular"));
        std::shared_ptr<const std::vector<LayerRegistryEntry>> snapshot = project->getLayerRegistrySnapshot();
        int builtins = 0;
        for (const LayerRegistryEntry& entry : *snapshot) {
            if (entry.origin == LayerRegistryEntry::eOriginBuiltin) {
                ++builtins;
                EXPECT_EQ(0u, savedLayerIDs.count(entry.desc.getLayerID())) << entry.desc.getLayerID();
            }
        }
        EXPECT_GT(builtins, 0);
        EXPECT_EQ(0u, savedLayerIDs.count(kNatronColorLayerID));
    }

    project->reset(false, true);

    {
        std::shared_ptr<const std::vector<LayerRegistryEntry>> snapshot = project->getLayerRegistrySnapshot();
        EXPECT_EQ((std::size_t)13, snapshot->size()); // rgba, rgb, alpha, xy, DisparityLeft, DisparityRight, Backward, Forward + depth, primId, normal, P, deepMatte
        ImageLayerDesc unused;
        EXPECT_FALSE(project->findLayer("diffuse", &unused));
        EXPECT_FALSE(project->findLayer("specular", &unused));
    }

    int layersChangedCount = 0;
    // The project outlives this test in a single-process run; the scoped receiver drops the
    // connection before layersChangedCount goes out of scope.
    QObject connectionScope;
    QObject::connect(project.get(), &Project::projectLayersChanged, &connectionScope, [&layersChangedCount]() { ++layersChangedCount; }, Qt::DirectConnection);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    EXPECT_EQ(1, layersChangedCount);

    {
        std::shared_ptr<const std::vector<LayerRegistryEntry>> snapshot = project->getLayerRegistrySnapshot();
        int diffuseIdx = -1, specularIdx = -1;
        for (std::size_t i = 0; i < snapshot->size(); ++i) {
            if ((*snapshot)[i].desc.getLayerID() == "diffuse") {
                diffuseIdx = (int)i;
            }
            if ((*snapshot)[i].desc.getLayerID() == "specular") {
                specularIdx = (int)i;
            }
        }
        ASSERT_GE(diffuseIdx, 0);
        ASSERT_GE(specularIdx, 0);
        EXPECT_LT(diffuseIdx, specularIdx);
        EXPECT_EQ(LayerRegistryEntry::eOriginUser, (*snapshot)[diffuseIdx].origin);
        EXPECT_EQ(LayerRegistryEntry::eOriginFile, (*snapshot)[specularIdx].origin);
    }

    project->reset(false, true);
}

// Removal is refused for built-ins regardless of references, and allowed for a
// non-built-in layer with no users.
TEST_F(BaseTest, RemoveLayerRefusesBuiltinsAllowsUnused)
{
    ProjectPtr project = getApp()->getProject();

    project->reset(false, true);

    std::string error;
    EXPECT_FALSE(project->removeLayer(kNatronColorViewRGBA, &error));
    EXPECT_FALSE(error.empty());

    error.clear();
    ASSERT_EQ(LayerRegistry::eAddResultAdded,
              project->addLayer(makeThreeChannelLayer("diffuse"), LayerRegistryEntry::eOriginUser, &error))
        << error;

    error.clear();
    EXPECT_TRUE(project->removeLayer("diffuse", &error));
    EXPECT_TRUE(error.empty());

    ImageLayerDesc unused;
    EXPECT_FALSE(project->findLayer("diffuse", &unused));

    project->reset(false, true);
}

TEST_F(BaseTest, SavedProjectContainsNoUserComponents)
{
    ProjectPtr project = getApp()->getProject();

    NodePtr generator = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(generator));

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("no-usercomponents.ntpz");

    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    ASSERT_TRUE(QFile::exists(savedFilePath));

    const std::string projectYaml = readBundleMember(savedFilePath, Serialization::kBundleProjectMember);
    ASSERT_NE(std::string::npos, projectYaml.find(generator->getScriptName() + ":")) << projectYaml;
    EXPECT_EQ(std::string::npos, lowerCase(projectYaml).find("usercomponents"))
        << "Saved project should not contain user components:\n"
        << projectYaml;
}

namespace {

std::string
activeOptionID(const NodePtr& node,
               const char* pluginKnob)
{
    KnobChoice* choice = dynamic_cast<KnobChoice*>(node->getKnobByName(pluginKnob).get());

    return choice ? choice->getActiveEntry().id : std::string("<missing>");
}

bool
boolValue(const NodePtr& node,
          const char* name)
{
    KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());

    return knob && knob->getValue();
}

} // namespace

class MultiplaneTwinProjectTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }
};

// The plugin choices a twin replaces are not saved, so without the twins being pushed into them
// on load the plugins would come back at their defaults. Each value set here differs from its
// plugin default: channelU from the colour R, channelA from the colour A, the Premult quad,
// which defaults to R, G and B only, and Unpremult's all-planes checkbox, which defaults off.
TEST_F(MultiplaneTwinProjectTest, TwinsRoundTripAndArePushedIntoThePluginChoicesOnLoad)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr premult = createNode(QString::fromUtf8(kNatronTestMultiPlanePluginID), kNatronTestMultiPlaneMajor);
    NodePtr idistort = createNode(QString::fromUtf8(kNatronTestMatrixWarpPluginID), kNatronTestMatrixWarpMajor);
    NodePtr unpremult = createNode(QString::fromUtf8(kNatronTestMultiPlanePluginID), kNatronTestMultiPlaneMajor);
    ASSERT_TRUE(bool(premult) && bool(idistort) && bool(unpremult));
    const std::string premultName = premult->getScriptName();
    const std::string idistortName = idistort->getScriptName();
    const std::string unpremultName = unpremult->getScriptName();

    {
        KnobLayerSelectPtr inputPlane = std::dynamic_pointer_cast<KnobLayerSelect>(premult->getKnobByName("hostInputLayer"));
        KnobChannelSelectPtr unPremultBy = std::dynamic_pointer_cast<KnobChannelSelect>(premult->getKnobByName("hostUnPremultByChannel"));
        KnobChannelSelectPtr channelU = std::dynamic_pointer_cast<KnobChannelSelect>(idistort->getKnobByName("hostChannelU"));
        KnobChannelSelectPtr channelA = std::dynamic_pointer_cast<KnobChannelSelect>(idistort->getKnobByName("hostChannelA"));
        ASSERT_TRUE(bool(inputPlane) && bool(unPremultBy) && bool(channelU) && bool(channelA));
        ASSERT_FALSE(inputPlane->getChannels().empty());
        ASSERT_FALSE(boolValue(premult, kNatronOfxParamProcessA));

        inputPlane->setChannels(std::vector<std::string>());
        unPremultBy->set(kNatronColorViewRGBA ".R");
        channelU->set("diffuse.R");
        channelA->setNone();

        KnobLayerSelectPtr unpremultLayer = std::dynamic_pointer_cast<KnobLayerSelect>(unpremult->getKnobByName("hostInputLayer"));
        ASSERT_TRUE(bool(unpremultLayer));
        ASSERT_FALSE(boolValue(unpremult, "processAllPlanes"));
        unpremultLayer->setLayer(kNatronLayerSelectAll);
    }

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("multiplane-twins.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    {
        std::set<std::string> savedKnobs;
        collectKnobNames(readSavedProject(savedFilePath).nodes.nodes, &savedKnobs);
        EXPECT_EQ(1u, savedKnobs.count("hostChannelU"));
        EXPECT_EQ(0u, savedKnobs.count("channelU"));
        EXPECT_EQ(0u, savedKnobs.count(kNatronOfxParamProcessA));
        EXPECT_EQ(0u, savedKnobs.count("processAllPlanes"));
    }

    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    premult = project->getNodeByName(premultName);
    idistort = project->getNodeByName(idistortName);
    unpremult = project->getNodeByName(unpremultName);
    ASSERT_TRUE(bool(premult) && bool(idistort) && bool(unpremult));

    KnobLayerSelectPtr inputPlane = std::dynamic_pointer_cast<KnobLayerSelect>(premult->getKnobByName("hostInputLayer"));
    KnobChannelSelectPtr unPremultBy = std::dynamic_pointer_cast<KnobChannelSelect>(premult->getKnobByName("hostUnPremultByChannel"));
    KnobChannelSelectPtr channelU = std::dynamic_pointer_cast<KnobChannelSelect>(idistort->getKnobByName("hostChannelU"));
    KnobChannelSelectPtr channelA = std::dynamic_pointer_cast<KnobChannelSelect>(idistort->getKnobByName("hostChannelA"));
    ASSERT_TRUE(bool(inputPlane) && bool(unPremultBy) && bool(channelU) && bool(channelA));

    EXPECT_EQ(std::string(kNatronColorViewRGBA), inputPlane->getLayer());
    EXPECT_TRUE(inputPlane->getChannels().empty());
    EXPECT_EQ(std::string(kNatronColorViewRGBA ".R"), unPremultBy->get());
    EXPECT_EQ(std::string("diffuse.R"), channelU->get());
    EXPECT_TRUE(channelA->isNone());

    EXPECT_EQ(OfxLayerMapping::colourPlane(), activeOptionID(premult, "inputPlane"));
    EXPECT_EQ(OfxLayerMapping::colourPlane() + ".R", activeOptionID(premult, "unPremultByChannel"));
    EXPECT_EQ(std::string("diffuse.R"), activeOptionID(idistort, "channelU"));
    EXPECT_EQ(std::string("1"), activeOptionID(idistort, "channelA"));

    KnobLayerSelectPtr unpremultLayer = std::dynamic_pointer_cast<KnobLayerSelect>(unpremult->getKnobByName("hostInputLayer"));
    ASSERT_TRUE(bool(unpremultLayer));
    EXPECT_EQ(std::string(kNatronLayerSelectAll), unpremultLayer->getLayer());
    EXPECT_TRUE(boolValue(unpremult, "processAllPlanes"));
    EXPECT_TRUE(boolValue(premult, kNatronOfxParamProcessR));
    EXPECT_TRUE(boolValue(premult, kNatronOfxParamProcessG));
    EXPECT_TRUE(boolValue(premult, kNatronOfxParamProcessB));
    EXPECT_TRUE(boolValue(premult, kNatronOfxParamProcessA));
}

class DimensionsFoldStateProjectTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    KnobDoublePtr createBlurSize(std::string* blurName)
    {
        NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR));
        if (!blur) {
            return KnobDoublePtr();
        }
        *blurName = blur->getScriptName();

        return std::dynamic_pointer_cast<KnobDouble>(blur->getKnobByName(kBlurParamSize));
    }

    static std::size_t savedDimensionCount(const KnobDoublePtr& knob)
    {
        Serialization::KnobSerialization serialization;
        knob->toSerialization(&serialization);

        return serialization.dimensions.size();
    }

    // Saves the project, resets it and loads it back, then returns the reloaded Blur's size.
    KnobDoublePtr saveResetAndReload(const std::string& blurName)
    {
        ProjectPtr project = getApp()->getProject();
        QTemporaryDir tmp;
        if (!tmp.isValid()) {
            ADD_FAILURE() << "no temporary directory";

            return KnobDoublePtr();
        }
        const QString dirPath = tmp.path() + QLatin1Char('/');
        const QString fileName = QString::fromUtf8("fold-state.ntpz");
        QString savedFilePath;
        if (!project->saveProject(dirPath, fileName, &savedFilePath)) {
            ADD_FAILURE() << "saveProject() failed";

            return KnobDoublePtr();
        }
        project->reset(false, true);
        if (!project->loadProject(dirPath, fileName)) {
            ADD_FAILURE() << "loadProject() failed";

            return KnobDoublePtr();
        }
        NodePtr blur = project->getNodeByName(blurName);
        if (!blur) {
            ADD_FAILURE() << "the reloaded project has no " << blurName;

            return KnobDoublePtr();
        }

        return std::dynamic_pointer_cast<KnobDouble>(blur->getKnobByName(kBlurParamSize));
    }
};

TEST_F(DimensionsFoldStateProjectTest, FoldedKnobSavesOneValueAndLoadsFolded)
{
    std::string blurName;
    KnobDoublePtr size = createBlurSize(&blurName);
    ASSERT_TRUE(bool(size));
    ASSERT_EQ(2, size->getDimension());
    size->setValue(5., ViewSpec::all(), 0);
    size->setValue(5., ViewSpec::all(), 1);
    size->setDimensionsUnfoldedInGui(false);
    EXPECT_EQ(1u, savedDimensionCount(size));

    KnobDoublePtr reloaded = saveResetAndReload(blurName);
    ASSERT_TRUE(bool(reloaded));
    EXPECT_TRUE(reloaded->hasDimensionsFoldState());
    EXPECT_FALSE(reloaded->getDimensionsUnfoldedInGui());
    EXPECT_DOUBLE_EQ(5., reloaded->getValue(0));
    EXPECT_DOUBLE_EQ(5., reloaded->getValue(1));
    EXPECT_EQ(1u, savedDimensionCount(reloaded));
}

TEST_F(DimensionsFoldStateProjectTest, ExpandedKnobWithEqualValuesSavesEveryValueAndLoadsExpanded)
{
    std::string blurName;
    KnobDoublePtr size = createBlurSize(&blurName);
    ASSERT_TRUE(bool(size));
    size->setValue(5., ViewSpec::all(), 0);
    size->setValue(5., ViewSpec::all(), 1);
    size->setDimensionsUnfoldedInGui(true);
    EXPECT_EQ(2u, savedDimensionCount(size));

    KnobDoublePtr reloaded = saveResetAndReload(blurName);
    ASSERT_TRUE(bool(reloaded));
    EXPECT_TRUE(reloaded->hasDimensionsFoldState());
    EXPECT_TRUE(reloaded->getDimensionsUnfoldedInGui());
    EXPECT_DOUBLE_EQ(5., reloaded->getValue(0));
    EXPECT_DOUBLE_EQ(5., reloaded->getValue(1));
    EXPECT_EQ(2u, savedDimensionCount(reloaded));
}

TEST_F(DimensionsFoldStateProjectTest, KnobInRowsAtDefaultIsSavedAndLoadsInRows)
{
    std::string blurName;
    KnobDoublePtr size = createBlurSize(&blurName);
    ASSERT_TRUE(bool(size));
    size->setDimensionsInRowsInGui(true);
    EXPECT_TRUE(size->getDimensionsUnfoldedInGui());

    KnobDoublePtr reloaded = saveResetAndReload(blurName);
    ASSERT_TRUE(bool(reloaded));
    EXPECT_TRUE(reloaded->getDimensionsUnfoldedInGui());
    EXPECT_TRUE(reloaded->getDimensionsInRowsInGui());
    EXPECT_EQ(2u, savedDimensionCount(reloaded));
}

TEST_F(DimensionsFoldStateProjectTest, FoldingClearsRows)
{
    std::string blurName;
    KnobDoublePtr size = createBlurSize(&blurName);
    ASSERT_TRUE(bool(size));
    size->setDimensionsInRowsInGui(true);
    size->setDimensionsUnfoldedInGui(false);
    EXPECT_FALSE(size->getDimensionsInRowsInGui());

    KnobDoublePtr reloaded = saveResetAndReload(blurName);
    ASSERT_TRUE(bool(reloaded));
    EXPECT_FALSE(reloaded->getDimensionsUnfoldedInGui());
    EXPECT_FALSE(reloaded->getDimensionsInRowsInGui());
}

TEST_F(DimensionsFoldStateProjectTest, ExpandedKnobWithDifferentValuesLoadsExpanded)
{
    std::string blurName;
    KnobDoublePtr size = createBlurSize(&blurName);
    ASSERT_TRUE(bool(size));
    size->setValue(3., ViewSpec::all(), 0);
    size->setValue(7., ViewSpec::all(), 1);
    size->setDimensionsUnfoldedInGui(true);
    EXPECT_EQ(2u, savedDimensionCount(size));

    KnobDoublePtr reloaded = saveResetAndReload(blurName);
    ASSERT_TRUE(bool(reloaded));
    EXPECT_TRUE(reloaded->hasDimensionsFoldState());
    EXPECT_TRUE(reloaded->getDimensionsUnfoldedInGui());
    EXPECT_DOUBLE_EQ(3., reloaded->getValue(0));
    EXPECT_DOUBLE_EQ(7., reloaded->getValue(1));
}

// Values that differ say nothing about what the user folded: they are saved per dimension
// whatever the fold state, so loading never hides one.
TEST_F(DimensionsFoldStateProjectTest, FoldedKnobWithDifferentValuesSavesEveryValue)
{
    std::string blurName;
    KnobDoublePtr size = createBlurSize(&blurName);
    ASSERT_TRUE(bool(size));
    size->setValue(3., ViewSpec::all(), 0);
    size->setValue(7., ViewSpec::all(), 1);
    size->setDimensionsUnfoldedInGui(false);
    EXPECT_EQ(2u, savedDimensionCount(size));

    KnobDoublePtr reloaded = saveResetAndReload(blurName);
    ASSERT_TRUE(bool(reloaded));
    EXPECT_TRUE(reloaded->getDimensionsUnfoldedInGui());
    EXPECT_DOUBLE_EQ(3., reloaded->getValue(0));
    EXPECT_DOUBLE_EQ(7., reloaded->getValue(1));
}

TEST_F(DimensionsFoldStateProjectTest, AnimatedFoldedKnobSavesOneCurveForEveryDimension)
{
    std::string blurName;
    KnobDoublePtr size = createBlurSize(&blurName);
    ASSERT_TRUE(bool(size));
    for (int d = 0; d < 2; ++d) {
        size->setValueAtTime(1, 2., ViewSpec::all(), d);
        size->setValueAtTime(11, 8., ViewSpec::all(), d);
    }
    size->setDimensionsUnfoldedInGui(false);
    EXPECT_EQ(1u, savedDimensionCount(size));

    KnobDoublePtr reloaded = saveResetAndReload(blurName);
    ASSERT_TRUE(bool(reloaded));
    EXPECT_TRUE(reloaded->hasDimensionsFoldState());
    EXPECT_FALSE(reloaded->getDimensionsUnfoldedInGui());
    for (int d = 0; d < 2; ++d) {
        SCOPED_TRACE(d);
        CurvePtr curve = reloaded->getCurve(ViewIdx(0), d);
        ASSERT_TRUE(bool(curve));
        EXPECT_EQ(2, curve->getKeyFramesCount());
        EXPECT_DOUBLE_EQ(2., reloaded->getValueAtTime(1, d));
        EXPECT_DOUBLE_EQ(8., reloaded->getValueAtTime(11, d));
    }
    EXPECT_DOUBLE_EQ(reloaded->getValueAtTime(6, 0), reloaded->getValueAtTime(6, 1));
    EXPECT_EQ(1u, savedDimensionCount(reloaded));
}

TEST_F(DimensionsFoldStateProjectTest, ExpandedKnobAtItsDefaultIsSavedAndLoadsExpanded)
{
    std::string blurName;
    KnobDoublePtr size = createBlurSize(&blurName);
    ASSERT_TRUE(bool(size));
    size->setDimensionsUnfoldedInGui(true);
    Serialization::KnobSerialization serialization;
    EXPECT_TRUE(size->toSerialization(&serialization));
    EXPECT_EQ(2u, serialization.dimensions.size());

    KnobDoublePtr reloaded = saveResetAndReload(blurName);
    ASSERT_TRUE(bool(reloaded));
    EXPECT_TRUE(reloaded->hasDimensionsFoldState());
    EXPECT_TRUE(reloaded->getDimensionsUnfoldedInGui());
}

// The project's variables are user knobs of its RFV group: the file carries their definitions,
// a reset deletes them, and loading recreates them in their saved order.
TEST_F(BaseTest, ProjectRFVVariablesSurviveSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    KnobGroupPtr group = project->getRFVGroup();
    ASSERT_TRUE(group != nullptr);
    EXPECT_TRUE(group->isRFVGroup());
    EXPECT_TRUE(group->isUserKnob());
    EXPECT_TRUE(group->getChildren().empty());
    EXPECT_TRUE(project->getKnobByName(kProjectParamRFVVariables) == group);

    KnobDoublePtr gain = project->createDoubleKnob("rfvGain", "Gain", 1);
    KnobStringPtr shot = project->createStringKnob("rfvShot", "Shot");
    KnobDoublePtr ramp = project->createDoubleKnob("rfvRamp", "Ramp", 1);
    ASSERT_TRUE(gain && shot && ramp);
    ASSERT_TRUE(group->addKnob(gain));
    ASSERT_TRUE(group->addKnob(shot));
    ASSERT_TRUE(group->addKnob(ramp));

    gain->setValue(0.25);
    // The string stays at its default: the variable must still be saved.
    ramp->setValueAtTime(1., 0.5, ViewSpec::all(), 0);
    ramp->setValueAtTime(10., 2., ViewSpec::all(), 0);
    ramp->setValueAtTime(20., -1., ViewSpec::all(), 0);
    const double rampMid = ramp->getValueAtTime(5., 0);

    std::vector<std::string> savedNames;
    {
        const std::vector<RFV::VariableDeclaration> declarations = RFV::getDeclaredVariables(project.get());
        for (std::size_t i = 0; i < declarations.size(); ++i) {
            savedNames.push_back(declarations[i].name);
        }
    }
    const std::vector<std::string> expectedNames = { "rfvGain", "rfvShot", "rfvRamp" };
    ASSERT_EQ(expectedNames, savedNames);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("project-rfv.ntpz");

    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    ASSERT_TRUE(QFile::exists(savedFilePath));

    // The variables are written in their group on the Variables page, with their definitions, in
    // the group's order.
    {
        const Serialization::ProjectSerialization saved = readSavedProject(savedFilePath);
        std::vector<std::string> savedVariables;
        for (const Serialization::GroupKnobSerialization& page : saved.userPages) {
            for (const Serialization::GroupKnobChildSerialization& child : page.children) {
                if (child.isGroup && (child.group.name == kProjectParamRFVVariables)) {
                    EXPECT_EQ(std::string(kProjectParamRFVPage), page.name);
                    for (const Serialization::GroupKnobChildSerialization& variable : child.group.children) {
                        savedVariables.push_back(variable.knob.name);
                    }
                }
            }
        }
        EXPECT_EQ(expectedNames, savedVariables);
        for (const Serialization::KnobSerialization& knob : saved.projectKnobs) {
            EXPECT_FALSE(knob.isUserKnob) << knob.name;
        }
    }

    project->reset(false, true);
    EXPECT_TRUE(group->getChildren().empty());
    EXPECT_FALSE(project->getKnobByName("rfvGain"));
    EXPECT_FALSE(project->getKnobByName("rfvShot"));
    EXPECT_FALSE(project->getKnobByName("rfvRamp"));

    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    // The group is the one the project creates, not a copy next to it.
    KnobGroupPtr group2 = project->getRFVGroup();
    EXPECT_TRUE(group2 == group);
    EXPECT_FALSE(project->getKnobByName(std::string(kProjectParamRFVVariables) + "2"));

    const std::vector<RFV::VariableDeclaration> declarations = RFV::getDeclaredVariables(project.get());
    std::vector<std::string> loadedNames;
    for (std::size_t i = 0; i < declarations.size(); ++i) {
        loadedNames.push_back(declarations[i].name);
        EXPECT_TRUE(declarations[i].knob->isUserKnob()) << declarations[i].name;
        EXPECT_TRUE(declarations[i].knob->getParentKnob() == group2) << declarations[i].name;
    }
    EXPECT_EQ(savedNames, loadedNames);

    KnobDouble* gain2 = dynamic_cast<KnobDouble*>(project->getKnobByName("rfvGain").get());
    ASSERT_TRUE(gain2 != NULL);
    EXPECT_DOUBLE_EQ(0.25, gain2->getValue());

    KnobString* shot2 = dynamic_cast<KnobString*>(project->getKnobByName("rfvShot").get());
    ASSERT_TRUE(shot2 != NULL);
    EXPECT_EQ(std::string(), shot2->getValue());

    KnobDouble* ramp2 = dynamic_cast<KnobDouble*>(project->getKnobByName("rfvRamp").get());
    ASSERT_TRUE(ramp2 != NULL);
    CurvePtr curve = ramp2->getCurve(ViewIdx(0), 0);
    ASSERT_TRUE(curve != nullptr);
    ASSERT_EQ(3, curve->getKeyFramesCount());
    const double times[3] = { 1., 10., 20. };
    const double values[3] = { 0.5, 2., -1. };
    for (int i = 0; i < 3; ++i) {
        KeyFrame key;
        ASSERT_TRUE(curve->getKeyFrameWithIndex(i, &key));
        EXPECT_DOUBLE_EQ(times[i], key.getTime());
        EXPECT_DOUBLE_EQ(values[i], key.getValue());
    }
    EXPECT_DOUBLE_EQ(rampMid, ramp2->getValueAtTime(5., 0));
}

// A project variable's expression is restored once the nodes are, so it is still there after a
// save and load.
TEST_F(BaseTest, ProjectRFVVariableExpressionSurvivesSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    KnobGroupPtr group = project->getRFVGroup();
    ASSERT_TRUE(group != nullptr);

    KnobDoublePtr doubled = project->createDoubleKnob("rfvDoubled", "Doubled", 1);
    ASSERT_TRUE(doubled != nullptr);
    ASSERT_TRUE(group->addKnob(doubled));
    doubled->setExpression(0, "frame*2", false, false);
    ASSERT_EQ(std::string("frame*2"), doubled->getExpression(0));

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("rfvexpression.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    project->reset(false, true);
    EXPECT_FALSE(bool(project->getKnobByName("rfvDoubled")));

    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    KnobIPtr doubled2 = project->getKnobByName("rfvDoubled");
    ASSERT_TRUE(doubled2 != nullptr);
    EXPECT_TRUE(doubled2->getParentKnob() == project->getRFVGroup());
    EXPECT_EQ(std::string("frame*2"), doubled2->getExpression(0));
}

namespace {

// The first one-dimensional double knob the generator plug-in declares and shows, on node.
KnobDoublePtr
firstPluginDoubleKnob(const NodePtr& node)
{
    const KnobsVec& knobs = node->getEffectInstance()->getKnobs();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(*it);
        if (knob && knob->isDeclaredByPlugin() && !knob->getIsSecret() && (knob->getDimension() == 1)) {
            return knob;
        }
    }

    return KnobDoublePtr();
}

// The link group id the knob's first dimension saves, or an empty string.
std::string
savedLinkGroupId(const KnobIPtr& knob)
{
    Serialization::KnobSerialization serialization;
    knob->toSerialization(&serialization);
    if (serialization.dimensions.empty() || !serialization.dimensions[0].linkGroup) {
        return std::string();
    }

    return serialization.dimensions[0].linkGroup->id;
}

} // namespace

// A project variable linked with a node knob saves the link on both and is linked to it again,
// two-way, after a save and load.
TEST_F(BaseTest, ProjectRFVVariableLinkedToANodeKnobSurvivesSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    KnobGroupPtr group = project->getRFVGroup();
    ASSERT_TRUE(group != nullptr);

    KnobDoublePtr gain = project->createDoubleKnob("rfvGain", "Gain", 1);
    ASSERT_TRUE(gain != nullptr);
    ASSERT_TRUE(group->addKnob(gain));

    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(node != nullptr);
    KnobDoublePtr nodeKnob = firstPluginDoubleKnob(node);
    ASSERT_TRUE(nodeKnob != nullptr);
    const std::string nodeName = node->getScriptName();
    const std::string nodeKnobName = nodeKnob->getName();

    gain->setValue(0.25, ViewSpec::all(), 0);
    ASSERT_TRUE(nodeKnob->linkTo(-1, gain, -1));
    ASSERT_DOUBLE_EQ(0.25, nodeKnob->getValue(0));

    // Both members save the id the project knob names.
    EXPECT_EQ(std::string("@project.rfvGain.0"), savedLinkGroupId(gain));
    EXPECT_EQ(std::string("@project.rfvGain.0"), savedLinkGroupId(nodeKnob));

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("rfvlinked.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    gain.reset();
    nodeKnob.reset();
    node.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    KnobDoublePtr gain2 = std::dynamic_pointer_cast<KnobDouble>(project->getKnobByName("rfvGain"));
    ASSERT_TRUE(gain2 != nullptr);
    NodePtr node2 = project->getNodeByName(nodeName);
    ASSERT_TRUE(node2 != nullptr);
    KnobDoublePtr nodeKnob2 = std::dynamic_pointer_cast<KnobDouble>(node2->getEffectInstance()->getKnobByName(nodeKnobName));
    ASSERT_TRUE(nodeKnob2 != nullptr);

    ASSERT_TRUE(bool(gain2->getLinkGroup(0)));
    EXPECT_TRUE(gain2->getLinkGroup(0) == nodeKnob2->getLinkGroup(0));
    EXPECT_TRUE(gain2->isLinked(0));
    EXPECT_TRUE(nodeKnob2->isLinked(0));
    EXPECT_DOUBLE_EQ(0.25, gain2->getValue(0));
    EXPECT_DOUBLE_EQ(0.25, nodeKnob2->getValue(0));

    gain2->setValue(0.5, ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(0.5, nodeKnob2->getValue(0));
    nodeKnob2->setValue(0.75, ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(0.75, gain2->getValue(0));
}

// Two project variables linked to each other, with no node in their group, are linked again after a
// save and load.
TEST_F(BaseTest, ProjectRFVVariablesLinkedToEachOtherSurviveSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    KnobGroupPtr group = project->getRFVGroup();
    ASSERT_TRUE(group != nullptr);

    KnobDoublePtr gain = project->createDoubleKnob("rfvGain", "Gain", 1);
    KnobDoublePtr mix = project->createDoubleKnob("rfvMix", "Mix", 1);
    ASSERT_TRUE(gain && mix);
    ASSERT_TRUE(group->addKnob(gain));
    ASSERT_TRUE(group->addKnob(mix));
    gain->setValue(2., ViewSpec::all(), 0);
    ASSERT_TRUE(mix->linkTo(-1, gain, -1));
    EXPECT_EQ(std::string("@project.rfvGain.0"), savedLinkGroupId(mix));

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("rfvlinkedvariables.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    gain.reset();
    mix.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    KnobDoublePtr gain2 = std::dynamic_pointer_cast<KnobDouble>(project->getKnobByName("rfvGain"));
    KnobDoublePtr mix2 = std::dynamic_pointer_cast<KnobDouble>(project->getKnobByName("rfvMix"));
    ASSERT_TRUE(gain2 && mix2);
    ASSERT_TRUE(bool(gain2->getLinkGroup(0)));
    EXPECT_TRUE(gain2->getLinkGroup(0) == mix2->getLinkGroup(0));
    EXPECT_DOUBLE_EQ(2., mix2->getValue(0));
    mix2->setValue(3., ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(3., gain2->getValue(0));
}

// A pasted copy of a node knob linked with a project variable joins the variable's group, which the
// saved id names.
TEST_F(BaseTest, PastedCopyOfANodeLinkedToAProjectVariableJoinsItsGroup)
{
    ProjectPtr project = getApp()->getProject();
    KnobGroupPtr group = project->getRFVGroup();
    ASSERT_TRUE(group != nullptr);

    KnobDoublePtr gain = project->createDoubleKnob("rfvGain", "Gain", 1);
    ASSERT_TRUE(gain != nullptr);
    ASSERT_TRUE(group->addKnob(gain));

    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(node != nullptr);
    KnobDoublePtr nodeKnob = firstPluginDoubleKnob(node);
    ASSERT_TRUE(nodeKnob != nullptr);
    gain->setValue(0.25, ViewSpec::all(), 0);
    ASSERT_TRUE(nodeKnob->linkTo(-1, gain, -1));

    Serialization::NodeSerialization serialization;
    node->toSerialization(&serialization, false);

    // What a paste does before it restores links.
    NodePtr pasted = createNode(_generatorPluginID);
    ASSERT_TRUE(pasted != nullptr);
    pasted->fromSerialization(serialization);
    pasted->storeKnobsLinks(serialization, std::map<std::string, std::string>());
    KnobHelper::restoreLinkGroups(NodesList(1, pasted), true);

    KnobDoublePtr pastedKnob = std::dynamic_pointer_cast<KnobDouble>(pasted->getEffectInstance()->getKnobByName(nodeKnob->getName()));
    ASSERT_TRUE(pastedKnob != nullptr);
    ASSERT_TRUE(bool(gain->getLinkGroup(0)));
    EXPECT_TRUE(gain->getLinkGroup(0) == pastedKnob->getLinkGroup(0));
    gain->setValue(0.5, ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(0.5, pastedKnob->getValue(0));
    EXPECT_DOUBLE_EQ(0.5, nodeKnob->getValue(0));
    pastedKnob->setValue(0.75, ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(0.75, gain->getValue(0));
}

namespace {

// Every user knob of the project but the variables page and its group, by name.
std::vector<std::string>
projectUserKnobNamesBesidesVariables(const ProjectPtr& project)
{
    std::vector<std::string> names;
    const KnobsVec& knobs = project->getKnobs();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if ((*it)->isUserKnob() && !project->isVariablesPageOrGroup(*it)) {
            names.push_back((*it)->getName());
        }
    }

    return names;
}

} // namespace

// Project user pages keep their knobs' definitions, values, an expression and the page order
// through a save and load, and a reset removes them and the variables while the variables page
// and its group stay.
TEST_F(BaseTest, ProjectUserPagesSurviveSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    KnobGroupPtr group = project->getRFVGroup();
    ASSERT_TRUE(group != nullptr);

    KnobStringPtr shotVariable = project->createStringKnob("rfvShot", "Shot Variable");
    ASSERT_TRUE(shotVariable != nullptr);
    ASSERT_TRUE(group->addKnob(shotVariable));
    shotVariable->setValue(std::string("sh020"));

    KnobPagePtr shotPage = project->createPageKnob("shotPage", "Shot Page");
    KnobPagePtr lookPage = project->createPageKnob("lookPage", "Look Page");
    ASSERT_TRUE(shotPage && lookPage);

    KnobIntPtr count = project->createIntKnob("projCount", "Proj Count", 1);
    KnobDoublePtr scale = project->createDoubleKnob("projScale", "Proj Scale", 1);
    KnobDoublePtr doubled = project->createDoubleKnob("projDoubled", "Proj Doubled", 1);
    KnobStringPtr shot = project->createStringKnob("projShot", "Proj Shot");
    KnobChoicePtr mode = project->createChoiceKnob("projMode", "Proj Mode");
    KnobBoolPtr enabled = project->createBoolKnob("projEnabled", "Proj Enabled");
    ASSERT_TRUE(count && scale && doubled && shot && mode && enabled);
    shotPage->addKnob(count);
    shotPage->addKnob(scale);
    shotPage->addKnob(doubled);
    shotPage->addKnob(shot);
    lookPage->addKnob(mode);
    lookPage->addKnob(enabled);

    count->setValue(7);
    // Left at its default, so only the user page carries it.
    scale->setDefaultValue(1.5);
    shot->setValue(std::string("sh010"));
    std::vector<ChoiceOption> modes;
    modes.push_back(ChoiceOption("low"));
    modes.push_back(ChoiceOption("medium"));
    modes.push_back(ChoiceOption("high"));
    mode->populateChoices(modes);
    mode->setValueFromID("medium", 0);
    ASSERT_EQ(std::string("medium"), mode->getActiveEntry().id);
    enabled->setValue(true);
    const std::string doubledExpression("app.getProjectParam('projCount').getValue() * 2");
    doubled->setExpression(0, doubledExpression, false, false);
    ASSERT_EQ(doubledExpression, doubled->getExpression(0));

    setKnobPagesOrder(*project, std::list<std::string>(1, "lookPage"));
    const std::list<std::string> pagesOrder = getKnobPagesOrder(*project);
    ASSERT_EQ(std::string("lookPage"), pagesOrder.front());

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("project-user-pages.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    {
        const Serialization::ProjectSerialization saved = readSavedProject(savedFilePath);
        std::set<std::string> savedPages;
        for (const Serialization::GroupKnobSerialization& page : saved.userPages) {
            savedPages.insert(page.name);
        }
        EXPECT_EQ(std::set<std::string>({ kProjectParamRFVPage, "shotPage", "lookPage" }), savedPages);
        EXPECT_EQ(pagesOrder, saved.pagesOrder);
        bool scaleSaved = false;
        for (const Serialization::GroupKnobSerialization& page : saved.userPages) {
            for (const Serialization::GroupKnobChildSerialization& child : page.children) {
                scaleSaved = scaleSaved || (!child.isGroup && (child.knob.name == "projScale"));
            }
        }
        EXPECT_TRUE(scaleSaved);
        const std::set<std::string> pageKnobs = { "projCount", "projScale", "projDoubled", "projShot", "projMode", "projEnabled" };
        for (const Serialization::KnobSerialization& knob : saved.projectKnobs) {
            EXPECT_TRUE(pageKnobs.find(knob.name) == pageKnobs.end()) << knob.name;
        }
    }

    count.reset();
    scale.reset();
    doubled.reset();
    shot.reset();
    mode.reset();
    enabled.reset();
    shotPage.reset();
    lookPage.reset();
    shotVariable.reset();
    project->reset(false, true);

    EXPECT_TRUE(projectUserKnobNamesBesidesVariables(project).empty());
    EXPECT_FALSE(project->getKnobByName("shotPage"));
    EXPECT_FALSE(project->getKnobByName("projCount"));
    EXPECT_FALSE(project->getKnobByName("rfvShot"));
    EXPECT_TRUE(project->getKnobByName(kProjectParamRFVPage) != nullptr);
    EXPECT_TRUE(project->getRFVGroup() == group);

    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    EXPECT_EQ(pagesOrder, getKnobPagesOrder(*project));

    KnobPagePtr shotPage2 = std::dynamic_pointer_cast<KnobPage>(project->getKnobByName("shotPage"));
    KnobPagePtr lookPage2 = std::dynamic_pointer_cast<KnobPage>(project->getKnobByName("lookPage"));
    ASSERT_TRUE(shotPage2 && lookPage2);
    EXPECT_TRUE(shotPage2->isUserKnob());
    EXPECT_EQ(std::string("Shot Page"), shotPage2->getLabel());
    EXPECT_EQ(std::string("Look Page"), lookPage2->getLabel());

    KnobIntPtr count2 = std::dynamic_pointer_cast<KnobInt>(project->getKnobByName("projCount"));
    KnobDoublePtr scale2 = std::dynamic_pointer_cast<KnobDouble>(project->getKnobByName("projScale"));
    KnobDoublePtr doubled2 = std::dynamic_pointer_cast<KnobDouble>(project->getKnobByName("projDoubled"));
    KnobStringPtr shot2 = std::dynamic_pointer_cast<KnobString>(project->getKnobByName("projShot"));
    KnobChoicePtr mode2 = std::dynamic_pointer_cast<KnobChoice>(project->getKnobByName("projMode"));
    KnobBoolPtr enabled2 = std::dynamic_pointer_cast<KnobBool>(project->getKnobByName("projEnabled"));
    ASSERT_TRUE(count2 && scale2 && doubled2 && shot2 && mode2 && enabled2);

    const KnobIPtr loaded[] = { count2, scale2, doubled2, shot2, mode2, enabled2 };
    const char* const labels[] = { "Proj Count", "Proj Scale", "Proj Doubled", "Proj Shot", "Proj Mode", "Proj Enabled" };
    for (std::size_t i = 0; i < 6; ++i) {
        EXPECT_TRUE(loaded[i]->isUserKnob()) << loaded[i]->getName();
        EXPECT_EQ(std::string(labels[i]), loaded[i]->getLabel());
    }
    EXPECT_TRUE(count2->getParentKnob() == shotPage2);
    EXPECT_TRUE(mode2->getParentKnob() == lookPage2);

    EXPECT_EQ(7, count2->getValue());
    EXPECT_DOUBLE_EQ(1.5, scale2->getValue());
    EXPECT_DOUBLE_EQ(1.5, scale2->getDefaultValue(0));
    EXPECT_EQ(std::string("sh010"), shot2->getValue());
    EXPECT_EQ(std::string("medium"), mode2->getActiveEntry().id);
    EXPECT_EQ((std::size_t)3, mode2->getEntries_mt_safe().size());
    EXPECT_TRUE(enabled2->getValue());
    EXPECT_EQ(doubledExpression, doubled2->getExpression(0));

    KnobString* shotVariable2 = dynamic_cast<KnobString*>(project->getKnobByName("rfvShot").get());
    ASSERT_TRUE(shotVariable2 != NULL);
    EXPECT_TRUE(shotVariable2->getParentKnob() == project->getRFVGroup());
    EXPECT_EQ(std::string("sh020"), shotVariable2->getValue());

    project->reset(false, true);
    EXPECT_TRUE(projectUserKnobNamesBesidesVariables(project).empty());
}

// The variables page is saved as a user page holding only the RFV group, and a load keeps it.
TEST_F(BaseTest, VariablesPageSavesOnlyItsVariables)
{
    ProjectPtr project = getApp()->getProject();
    KnobGroupPtr group = project->getRFVGroup();
    ASSERT_TRUE(group != nullptr);
    KnobPagePtr variablesPage = std::dynamic_pointer_cast<KnobPage>(project->getKnobByName(kProjectParamRFVPage));
    ASSERT_TRUE(variablesPage != nullptr);

    KnobDoublePtr gain = project->createDoubleKnob("rfvGain", "Gain", 1);
    ASSERT_TRUE(gain != nullptr);
    ASSERT_TRUE(group->addKnob(gain));
    gain->setValue(0.25);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("project-variables-page.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    {
        const Serialization::ProjectSerialization saved = readSavedProject(savedFilePath);
        ASSERT_EQ((std::size_t)1, saved.userPages.size());
        const Serialization::GroupKnobSerialization& page = saved.userPages.front();
        EXPECT_EQ(std::string(kProjectParamRFVPage), page.name);
        ASSERT_EQ((std::size_t)1, page.children.size());
        const Serialization::GroupKnobChildSerialization& first = page.children.front();
        ASSERT_TRUE(first.isGroup);
        EXPECT_EQ(std::string(kProjectParamRFVVariables), first.group.name);
        EXPECT_TRUE(first.group.isRFVGroup);
        ASSERT_EQ((std::size_t)1, first.group.children.size());
        EXPECT_EQ(std::string("rfvGain"), first.group.children.front().knob.name);
        for (const Serialization::KnobSerialization& knob : saved.projectKnobs) {
            EXPECT_NE(std::string("rfvGain"), knob.name);
        }
    }

    gain.reset();
    project->reset(false, true);
    EXPECT_TRUE(projectUserKnobNamesBesidesVariables(project).empty());
    EXPECT_TRUE(project->getRFVGroup() == group);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    EXPECT_TRUE(project->getRFVGroup() == group);
    EXPECT_TRUE(project->getKnobByName(kProjectParamRFVPage) == variablesPage);
    KnobDouble* gain2 = dynamic_cast<KnobDouble*>(project->getKnobByName("rfvGain").get());
    ASSERT_TRUE(gain2 != NULL);
    EXPECT_TRUE(gain2->getParentKnob() == group);
    EXPECT_DOUBLE_EQ(0.25, gain2->getValue());
    const KnobsVec pageChildren = variablesPage->getChildren();
    ASSERT_EQ((std::size_t)1, pageChildren.size());
    EXPECT_TRUE(pageChildren[0] == group);

    project->reset(false, true);
    EXPECT_TRUE(projectUserKnobNamesBesidesVariables(project).empty());
}

TEST_F(BaseTest, EmptyVariablesPageIsLeftOutOfTheSave)
{
    ProjectPtr project = getApp()->getProject();
    KnobGroupPtr group = project->getRFVGroup();
    ASSERT_TRUE(group != nullptr);
    KnobPagePtr variablesPage = std::dynamic_pointer_cast<KnobPage>(project->getKnobByName(kProjectParamRFVPage));
    ASSERT_TRUE(variablesPage != nullptr);
    ASSERT_TRUE(group->getChildren().empty());

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString emptyName = QString::fromUtf8("project-no-variables.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, emptyName, &savedFilePath));
    {
        const Serialization::ProjectSerialization saved = readSavedProject(savedFilePath);
        EXPECT_TRUE(saved.userPages.empty());
        EXPECT_TRUE(saved.pagesOrder.empty());
    }

    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, emptyName));
    EXPECT_TRUE(project->getRFVGroup() == group);
    EXPECT_TRUE(project->getKnobByName(kProjectParamRFVPage) == variablesPage);
    EXPECT_TRUE(group->getParentKnob() == variablesPage);
    EXPECT_TRUE(group->getChildren().empty());

    KnobStringPtr shot = project->createStringKnob("rfvShot", "Shot");
    ASSERT_TRUE(shot != nullptr);
    ASSERT_TRUE(group->addKnob(shot));
    shot->setValue("sh010");
    shot.reset();

    const QString oneName = QString::fromUtf8("project-one-variable.ntpz");
    ASSERT_TRUE(project->saveProject(dirPath, oneName, &savedFilePath));
    {
        const Serialization::ProjectSerialization saved = readSavedProject(savedFilePath);
        ASSERT_EQ((std::size_t)1, saved.userPages.size());
        EXPECT_EQ(std::string(kProjectParamRFVPage), saved.userPages.front().name);
        EXPECT_TRUE(saved.pagesOrder.empty());
    }

    project->reset(false, true);
    EXPECT_FALSE(project->getKnobByName("rfvShot"));
    ASSERT_TRUE(project->loadProject(dirPath, oneName));
    EXPECT_TRUE(project->getRFVGroup() == group);
    KnobString* shot2 = dynamic_cast<KnobString*>(project->getKnobByName("rfvShot").get());
    ASSERT_TRUE(shot2 != NULL);
    EXPECT_TRUE(shot2->getParentKnob() == group);
    EXPECT_EQ(std::string("sh010"), shot2->getValue());

    project->reset(false, true);
    EXPECT_TRUE(group->getChildren().empty());
}

// A user page made after the Variables page keeps its place without a saved page order, and a
// load puts back pages moved before it. A page moved ahead of the Variables page saves its order.
TEST_F(BaseTest, UserPageAfterTheVariablesPageKeepsItsPlace)
{
    ProjectPtr project = getApp()->getProject();
    KnobGroupPtr group = project->getRFVGroup();
    ASSERT_TRUE(group != nullptr);
    KnobStringPtr shotVariable = project->createStringKnob("rfvShot", "Shot");
    ASSERT_TRUE(shotVariable != nullptr);
    ASSERT_TRUE(group->addKnob(shotVariable));
    shotVariable->setValue(std::string("sh010"));
    KnobPagePtr extraPage = project->createPageKnob("extraPage", "Extra Page");
    ASSERT_TRUE(extraPage != nullptr);
    KnobIntPtr count = project->createIntKnob("projCount", "Proj Count", 1);
    ASSERT_TRUE(count != nullptr);
    extraPage->addKnob(count);
    count->setValue(3);

    const std::list<std::string> pagesOrder = getKnobPagesOrder(*project);
    const std::vector<std::string> pages(pagesOrder.begin(), pagesOrder.end());
    ASSERT_GE(pages.size(), (std::size_t)2);
    ASSERT_EQ(std::string(kProjectParamRFVPage), pages[pages.size() - 2]);
    ASSERT_EQ(std::string("extraPage"), pages.back());

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("project-page-after-variables.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    {
        const Serialization::ProjectSerialization saved = readSavedProject(savedFilePath);
        std::vector<std::string> savedPages;
        for (const Serialization::GroupKnobSerialization& page : saved.userPages) {
            savedPages.push_back(page.name);
        }
        EXPECT_EQ(std::vector<std::string>({ kProjectParamRFVPage, "extraPage" }), savedPages);
        EXPECT_TRUE(saved.pagesOrder.empty());
    }

    shotVariable.reset();
    extraPage.reset();
    count.reset();
    project->reset(false, true);
    setKnobPagesOrder(*project, std::list<std::string>(1, kProjectParamRFVPage));
    ASSERT_EQ(std::string(kProjectParamRFVPage), getKnobPagesOrder(*project).front());
    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    EXPECT_EQ(pagesOrder, getKnobPagesOrder(*project));

    std::list<std::string> movedOrder(pagesOrder.begin(), pagesOrder.end());
    movedOrder.pop_back();
    movedOrder.insert(std::prev(movedOrder.end()), "extraPage");
    setKnobPagesOrder(*project, movedOrder);
    ASSERT_EQ(movedOrder, getKnobPagesOrder(*project));
    const QString movedName = QString::fromUtf8("project-page-before-variables.ntpz");
    ASSERT_TRUE(project->saveProject(dirPath, movedName, &savedFilePath));
    {
        const Serialization::ProjectSerialization saved = readSavedProject(savedFilePath);
        std::vector<std::string> savedPages;
        for (const Serialization::GroupKnobSerialization& page : saved.userPages) {
            savedPages.push_back(page.name);
        }
        EXPECT_EQ(std::vector<std::string>({ "extraPage", kProjectParamRFVPage }), savedPages);
        EXPECT_EQ(movedOrder, saved.pagesOrder);
    }

    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, movedName));
    EXPECT_EQ(movedOrder, getKnobPagesOrder(*project));

    project->reset(false, true);
    EXPECT_TRUE(projectUserKnobNamesBesidesVariables(project).empty());
}
