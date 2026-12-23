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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "ProjectBundleTestHelpers.h"
#include "SyntheticProjectGraphs.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Project.h"

#include "Serialization/NodeSerialization.h"
#include "Serialization/ProjectSerialization.h"
#include "Serialization/Yaml/BlobSink.h"
#include "Serialization/Yaml/ProjectYaml.h"

NATRON_NAMESPACE_USING

class ProjectBundleRoundTripTest
    : public SyntheticProjectGraphTest {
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

    enum ReloadExpectationEnum {
        // Saving the loaded project writes the project.yaml written from the graph as it was built.
        eReloadExpectationSameYaml,
        // Loading settles some session state into saved state, so only a second load of the
        // first reload's save is expected to write the same project.yaml again.
        eReloadExpectationFixedPoint
    };

    // Writes the graph built in the current project as a bundle in tmp, checks that decoding its
    // project.yaml and encoding it again changes nothing, then loads the bundle into a fresh
    // project and checks what saving that project writes, as reloadExpectation says.
    void expectRoundTrip(const QTemporaryDir& tmp,
                         Serialization::ProjectSerialization* loaded,
                         ReloadExpectationEnum reloadExpectation = eReloadExpectationSameYaml)
    {
        ProjectPtr project = getApp()->getProject();

        // Loading the file from tmp points the [Project] variable at tmp: point it there first
        // so the project knobs saved before and after loading agree.
        ASSERT_TRUE(setProjectPathVariable(tmp.path()));

        // Saving syncs the private data of OpenFX effects into their knobs, which may change
        // them on the first save only.
        Serialization::ProjectSerialization saved;
        project->toSerialization(&saved);
        project->toSerialization(&saved);

        Serialization::MemoryBlobStore blobs;
        const std::string savedYaml = Serialization::encodeProjectYaml(saved, blobs);
        *loaded = Serialization::decodeProjectYaml(savedYaml, blobs);
        Serialization::MemoryBlobStore reencodedBlobs;
        EXPECT_EQ(savedYaml, Serialization::encodeProjectYaml(*loaded, reencodedBlobs));
        EXPECT_EQ(NATRON_VERSION_MAJOR, loaded->savedByVersion.versionMajor);
        ASSERT_EQ(saved.nodes.nodes.size(), loaded->nodes.nodes.size());

        project->reset(false, true);
        std::string writtenYaml;
        ASSERT_TRUE(loadProjectBundle(project, tmp, QString::fromUtf8("round-trip.ntpz"), saved, &writtenYaml));
        EXPECT_EQ(savedYaml, writtenYaml);

        std::string resavedYaml;
        ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("round-trip-resaved.ntpz"), &resavedYaml));
        if (reloadExpectation == eReloadExpectationSameYaml) {
            EXPECT_EQ(savedYaml, resavedYaml);
        } else {
            project->reset(false, true);
            ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("round-trip-resaved.ntpz")));
            std::string resavedAgainYaml;
            ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("round-trip-resaved-again.ntpz"), &resavedAgainYaml));
            EXPECT_EQ(resavedYaml, resavedAgainYaml);
        }
    }
};

namespace {

// An Int, Double, Color, String and Parametric user knob, the types with properties beyond the
// user-knob form, each property at a value other than its default, on a Group node.
bool
buildUserKnobPropertiesGraph(AppInstancePtr app,
                             std::string* nodeName)
{
    CreateNodeArgs args(PLUGINID_NATRON_GROUP, app->getProject());
    NodePtr node = app->createNode(args);
    if (!node) {
        return false;
    }
    *nodeName = node->getScriptName();
    EffectInstancePtr effect = node->getEffectInstance();
    KnobPagePtr userPage = effect->getOrCreateUserPageKnob();
    if (!userPage) {
        return false;
    }

    KnobIntPtr count = AppManager::createKnob<KnobInt>(effect.get(), std::string("count"), 2, false);
    count->setName("count");
    count->setAsUserKnob(true);
    count->setIncrement(5, 0);
    count->setIncrement(10, 1);
    count->setMinimum(0, 0);
    count->setMaximum(100, 0);
    count->setDisplayMinimum(0, 0);
    count->setDisplayMaximum(50, 0);
    count->setMinimum(-20, 1);
    count->setMaximum(20, 1);
    count->setDisplayMinimum(-10, 1);
    count->setDisplayMaximum(10, 1);
    userPage->addKnob(count);

    KnobDoublePtr grid = AppManager::createKnob<KnobDouble>(effect.get(), std::string("grid"), 4, false);
    grid->setName("grid");
    grid->setAsUserKnob(true);
    for (int i = 0; i < 4; ++i) {
        grid->setIncrement(0.25 * (i + 1), i);
        grid->setDecimals(3 + i, i);
        grid->setMinimum(-1. - i, i);
        grid->setMaximum(1. + i, i);
        grid->setDisplayMinimum(-0.5 - i, i);
        grid->setDisplayMaximum(0.5 + i, i);
    }
    grid->setMatrixDisplay(2, 2, { "top", "bottom" }, { "left", "right" });
    userPage->addKnob(grid);

    KnobColorPtr tint = AppManager::createKnob<KnobColor>(effect.get(), std::string("tint"), 3, false);
    tint->setName("tint");
    tint->setAsUserKnob(true);
    tint->setMaximum(1., 0);
    tint->setMaximum(2., 1);
    tint->setMaximum(4., 2);
    userPage->addKnob(tint);

    KnobStringPtr prims = AppManager::createKnob<KnobString>(effect.get(), std::string("prims"), 1, false);
    prims->setName("prims");
    prims->setAsUserKnob(true);
    prims->setAsMultiLine();
    prims->setPrimPathHint(KnobString::ePrimPathHintPattern);
    prims->setAsCustomHTMLText(true);
    userPage->addKnob(prims);

    KnobParametricPtr curves = AppManager::createKnob<KnobParametric>(effect.get(), std::string("curves"), 2, false);
    curves->setName("curves");
    curves->setAsUserKnob(true);
    curves->setMinimum(0., 0);
    curves->setMaximum(1., 0);
    curves->setMinimum(-2., 1);
    curves->setMaximum(2., 1);
    curves->setDisplayMaximum(1.5, 1);
    userPage->addKnob(curves);

    return true;
}

template <typename K>
std::shared_ptr<K>
userKnobOf(const ProjectPtr& project,
           const std::string& nodeName,
           const std::string& knobName)
{
    NodePtr node = project->getNodeByName(nodeName);
    if (!node) {
        return std::shared_ptr<K>();
    }

    return std::dynamic_pointer_cast<K>(node->getKnobByName(knobName));
}

} // anon namespace

TEST_F(ProjectBundleRoundTripTest, UserKnobProperties)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string nodeName;
    ASSERT_TRUE(buildUserKnobPropertiesGraph(getApp(), &nodeName));

    Serialization::ProjectSerialization loaded;
    expectRoundTrip(tmp, &loaded);

    ProjectPtr project = getApp()->getProject();
    KnobIntPtr count = userKnobOf<KnobInt>(project, nodeName, "count");
    ASSERT_TRUE(bool(count));
    EXPECT_EQ(std::vector<int>({ 5, 10 }), count->getIncrements());
    EXPECT_EQ(0, count->getMinimum(0));
    EXPECT_EQ(100, count->getMaximum(0));
    EXPECT_EQ(50, count->getDisplayMaximum(0));
    EXPECT_EQ(-20, count->getMinimum(1));
    EXPECT_EQ(20, count->getMaximum(1));
    EXPECT_EQ(-10, count->getDisplayMinimum(1));
    EXPECT_EQ(10, count->getDisplayMaximum(1));

    KnobDoublePtr grid = userKnobOf<KnobDouble>(project, nodeName, "grid");
    ASSERT_TRUE(bool(grid));
    EXPECT_EQ(std::vector<double>({ 0.25, 0.5, 0.75, 1. }), grid->getIncrements());
    EXPECT_EQ(std::vector<int>({ 3, 4, 5, 6 }), grid->getDecimals());
    EXPECT_TRUE(grid->isMatrixDisplay());
    EXPECT_EQ(2, grid->getMatrixRows());
    EXPECT_EQ(2, grid->getMatrixColumns());
    EXPECT_EQ(std::vector<std::string>({ "top", "bottom" }), grid->getMatrixRowLabels());
    EXPECT_EQ(std::vector<std::string>({ "left", "right" }), grid->getMatrixColumnLabels());
    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(-1. - i, grid->getMinimum(i)) << i;
        EXPECT_EQ(1. + i, grid->getMaximum(i)) << i;
        EXPECT_EQ(-0.5 - i, grid->getDisplayMinimum(i)) << i;
        EXPECT_EQ(0.5 + i, grid->getDisplayMaximum(i)) << i;
    }

    KnobColorPtr tint = userKnobOf<KnobColor>(project, nodeName, "tint");
    ASSERT_TRUE(bool(tint));
    EXPECT_EQ(1., tint->getMaximum(0));
    EXPECT_EQ(2., tint->getMaximum(1));
    EXPECT_EQ(4., tint->getMaximum(2));

    KnobStringPtr prims = userKnobOf<KnobString>(project, nodeName, "prims");
    ASSERT_TRUE(bool(prims));
    EXPECT_EQ(KnobString::ePrimPathHintPattern, prims->getPrimPathHint());
    EXPECT_TRUE(prims->isCustomHTMLText());

    KnobParametricPtr curves = userKnobOf<KnobParametric>(project, nodeName, "curves");
    ASSERT_TRUE(bool(curves));
    EXPECT_EQ(0., curves->getMinimum(0));
    EXPECT_EQ(1., curves->getMaximum(0));
    EXPECT_EQ(-2., curves->getMinimum(1));
    EXPECT_EQ(2., curves->getMaximum(1));
    EXPECT_EQ(1.5, curves->getDisplayMaximum(1));
}

TEST_F(ProjectBundleRoundTripTest, GeneratorGradeWrite)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(buildGeneratorGradeWriteGraph(tmp));

    Serialization::ProjectSerialization loaded;
    expectRoundTrip(tmp, &loaded);

    ASSERT_EQ(3u, loaded.nodes.nodes.size());
    Serialization::NodeSerializationPtr grade = findSerializedNode(loaded.nodes.nodes, PLUGINID_NATRON_GRADE);
    ASSERT_TRUE(bool(grade));
    EXPECT_FALSE(grade->inputs.empty());
    EXPECT_FALSE(grade->knobs.empty());
    EXPECT_FALSE(grade->hasRotoContext);
    EXPECT_FALSE(grade->hasTrackerContext);
}

TEST_F(ProjectBundleRoundTripTest, GroupWithUserKnobAndNestedGroup)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(buildGroupWithUserKnobAndNestedGroupGraph());

    Serialization::ProjectSerialization loaded;
    expectRoundTrip(tmp, &loaded);

    ASSERT_EQ(1u, loaded.nodes.nodes.size());
    const Serialization::NodeSerialization& outerGroup = *loaded.nodes.nodes.front();
    EXPECT_EQ(std::string(PLUGINID_NATRON_GROUP), outerGroup.pluginID);
    ASSERT_EQ(1u, outerGroup.userPages.size());
    ASSERT_EQ(1u, outerGroup.userPages.front().children.size());
    EXPECT_EQ(std::string("myUserValue"), outerGroup.userPages.front().children.front().knob.name);
    EXPECT_FALSE(outerGroup.pagesOrder.empty());

    Serialization::NodeSerializationPtr nestedGroup = findSerializedNode(outerGroup.children, PLUGINID_NATRON_GROUP);
    ASSERT_TRUE(bool(nestedGroup));
    EXPECT_FALSE(nestedGroup->children.empty());
    EXPECT_TRUE(bool(findSerializedNode(outerGroup.children, PLUGINID_NATRON_DOT)));
}

TEST_F(ProjectBundleRoundTripTest, RotoPaintAndTracker)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(buildRotoPaintAndTrackerGraph());

    // Loading a RotoPaint leaves it in a state the built graph is not in: the context makes its
    // knobs' default state disabled and then enables the transform knobs again by restoring the
    // selection, RotoPaint::onKnobsLoaded switches to the select tool while the paint role is
    // still current (setting the blending mode to copy), and a loaded stroke is finished, which
    // resets its transform center to the middle of its points.
    Serialization::ProjectSerialization loaded;
    expectRoundTrip(tmp, &loaded, eReloadExpectationFixedPoint);

    Serialization::NodeSerializationPtr rotoPaint = findSerializedNode(loaded.nodes.nodes, PLUGINID_NATRON_ROTOPAINT);
    ASSERT_TRUE(bool(rotoPaint));
    EXPECT_TRUE(rotoPaint->hasRotoContext);
    EXPECT_EQ(2u, rotoPaint->rotoContext.baseLayer.children.size());

    Serialization::NodeSerializationPtr tracker = findSerializedNode(loaded.nodes.nodes, PLUGINID_NATRON_TRACKER);
    ASSERT_TRUE(bool(tracker));
    EXPECT_TRUE(tracker->hasTrackerContext);
    EXPECT_EQ(2u, tracker->trackerContext.tracks.size());
}

TEST_F(ProjectBundleRoundTripTest, TemplateEntryKeepsItsIdentityVersionAndExclusions)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ProjectPtr project = getApp()->getProject();

    Serialization::ProjectSerialization base;
    Serialization::NodeSerializationPtr baseNode = std::make_shared<Serialization::NodeSerialization>();
    baseNode->scriptName = "Grade1";
    baseNode->pluginID = "Grade";
    baseNode->id = "0123456789abcdef0123456789abcdef";
    base.nodes.nodes.push_back(baseNode);

    Serialization::TemplateImportSerialization entry;
    entry.key = "comp_tpl";
    entry.templateId = "00112233445566778899aabbccddeeff";
    entry.name = "comp";
    entry.version = 7;
    entry.publishDir = "/shows/templates/comp";
    entry.path = "/shows/templates/comp/comp_v007.ntpz";
    entry.contentHash = "abc123";
    entry.importedAt = "2026-11-27T10:00:00Z";
    entry.excluded = { "fedcba9876543210fedcba9876543210", "aaaabbbbccccddddeeeeffff00001111" };
    entry.renamed[baseNode->id] = std::make_pair(std::string("Grade1"), std::string("Grade3"));
    entry.base = std::make_shared<Serialization::ProjectSerialization>(base);
    project->setTemplateImport(entry);

    QString saved;
    ASSERT_TRUE(project->saveProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("template-entry.ntpz"), &saved));
    project->reset(false, true);
    ASSERT_TRUE(project->getTemplateImports().empty());
    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("template-entry.ntpz")));

    const std::list<Serialization::TemplateImportSerialization> imports = project->getTemplateImports();
    ASSERT_EQ(1u, imports.size());
    const Serialization::TemplateImportSerialization& read = imports.front();
    EXPECT_EQ(entry.key, read.key);
    EXPECT_EQ(entry.templateId, read.templateId);
    EXPECT_EQ(entry.name, read.name);
    EXPECT_EQ(entry.version, read.version);
    EXPECT_EQ(entry.publishDir, read.publishDir);
    EXPECT_EQ(entry.path, read.path);
    EXPECT_EQ(entry.contentHash, read.contentHash);
    EXPECT_EQ(entry.importedAt, read.importedAt);
    EXPECT_TRUE(entry.excluded == read.excluded);
    EXPECT_TRUE(entry.renamed == read.renamed);
    ASSERT_TRUE(read.base != nullptr);
    ASSERT_EQ(1u, read.base->nodes.nodes.size());
    EXPECT_EQ(baseNode->id, read.base->nodes.nodes.front()->id);
}

TEST_F(ProjectBundleRoundTripTest, ATemplateEntryWithoutATemplateIdIsNotLoaded)
{
    Serialization::ProjectSerialization project;
    Serialization::TemplateImportSerialization entry;
    entry.key = "comp_tpl";
    entry.templateId = "00112233445566778899aabbccddeeff";
    entry.name = "comp";
    project.templates.push_back(entry);

    Serialization::MemoryBlobStore blobs;
    std::string text = Serialization::encodeProjectYaml(project, blobs);
    const std::string idLine = "id: \"00112233445566778899aabbccddeeff\"";
    const std::size_t at = text.find(idLine);
    ASSERT_NE(std::string::npos, at) << text;
    text.erase(at, idLine.size());

    Serialization::YamlWarnings warnings;
    const Serialization::ProjectSerialization decoded = Serialization::decodeProjectYaml(text, blobs, &warnings);
    EXPECT_TRUE(decoded.templates.empty());
    EXPECT_FALSE(warnings.empty());
}
