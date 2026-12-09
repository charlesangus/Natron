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

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/GraphOpApply.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Project.h"
#include "Engine/ProjectMerge.h"
#include "Engine/ProjectTemplate.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoContextPrivate.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPoint.h"
#include "Engine/RotoStrokeItem.h"

#include "Serialization/Merge/MergeConflict.h"
#include "Serialization/Ops/GraphOp.h"
#include "Serialization/Ops/SnapshotDiff.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_USING

class ProjectMergeTest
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

    ProjectPtr project() const
    {
        return getApp()->getProject();
    }

    NodePtr createBlur(const std::string& name)
    {
        CreateNodeArgs args(PLUGINID_NATRON_BLUR, project());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
        NodePtr node = getApp()->createNode(args);
        if (node && (node->getScriptName() != name)) {
            node->setScriptName(name);
        }

        return node;
    }

    static KnobDoublePtr blurSize(const NodePtr& blur)
    {
        return std::dynamic_pointer_cast<KnobDouble>(blur->getKnobByName(kBlurParamSize));
    }

    static void setSize(const NodePtr& blur,
                        double value)
    {
        KnobDoublePtr size = blurSize(blur);
        ASSERT_NE(size, nullptr);
        size->setValue(value, ViewSpec::all(), 0);
        size->setValue(value, ViewSpec::all(), 1);
    }

    NodePtr nodeNamed(const std::string& name) const
    {
        return project()->getNodeByFullySpecifiedName(name);
    }

    // Both versions a helper writes carry the same template node, so they are one template.
    void defineTemplate(const NodesList& members)
    {
        TemplateEdit edit;
        ASSERT_TRUE(project()->defineTemplate(members, "tpl", NodeCollectionPtr(), &edit)) << edit.error.toStdString();
    }

    // Writes template version 1 (Blur1 -> Blur2) as tpl.ntpz and version 2, where the supervisor
    // set Blur1's size to 4, as tpl_v2.ntpz.
    void saveTemplateVersions(const QTemporaryDir& dir,
                              QString* v1,
                              QString* v2)
    {
        NodePtr first = createBlur("Blur1");
        NodePtr second = createBlur("Blur2");
        ASSERT_NE(first, nullptr);
        ASSERT_NE(second, nullptr);
        ASSERT_TRUE(NodeCollection::connectNodes(0, first, second, false));
        defineTemplate({ first, second });
        ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl.ntpz"), v1));
        setSize(first, 4.);
        ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl_v2.ntpz"), v2));
        project()->reset(false, true);
    }

    // Writes template version 1 (Blur1 -> Blur2) as tpl.ntpz, then edit's result as tpl_v2.ntpz.
    void saveTemplateVersions(const QTemporaryDir& dir,
                              const std::function<void()>& edit,
                              QString* v1,
                              QString* v2)
    {
        NodePtr first = createBlur("Blur1");
        NodePtr second = createBlur("Blur2");
        ASSERT_NE(first, nullptr);
        ASSERT_NE(second, nullptr);
        ASSERT_TRUE(NodeCollection::connectNodes(0, first, second, false));
        defineTemplate({ first, second });
        ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl.ntpz"), v1));
        edit();
        ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl_v2.ntpz"), v2));
        project()->reset(false, true);
    }

    Serialization::ProjectSerialization state() const
    {
        Serialization::ProjectSerialization live;
        project()->toSerialization(&live);

        return Serialization::editableState(live);
    }

    // Applies the side's (or, with option set, the option's) operations, runs check, then applies
    // the reverse diff, as undo does, and expects the project as it was.
    void choose(const Serialization::MergeConflict& conflict,
                ProjectMerge::ConflictSide side,
                const std::function<void()>& check,
                const std::string& option = std::string())
    {
        const Serialization::ProjectSerialization before = state();
        std::vector<Serialization::GraphOp> ops;
        QString error;
        if (option.empty()) {
            ASSERT_TRUE(ProjectMerge::canChooseSide(project(), conflict, side));
            ASSERT_TRUE(ProjectMerge::sideOperations(project(), conflict, side, &ops, &error)) << error.toStdString();
        } else {
            ASSERT_TRUE(ProjectMerge::canChooseOption(project(), conflict, option));
            ASSERT_TRUE(ProjectMerge::optionOperations(project(), conflict, option, &ops, &error)) << error.toStdString();
        }
        for (const Serialization::OpResult& result : applyGraphOps(project(), ops)) {
            EXPECT_TRUE(result.applied()) << result.message;
        }
        check();
        const Serialization::ProjectSerialization after = state();
        for (const Serialization::OpResult& result : applyGraphOps(project(), Serialization::diffSnapshots(after, before))) {
            EXPECT_TRUE(result.applied()) << result.message;
        }
        EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
    }

    // Applies ops as one batch, runs check, then applies the reverse diff, as undo does, and
    // expects the project as it was.
    void applyAndUndo(const std::vector<Serialization::GraphOp>& ops,
                      const std::function<void()>& check)
    {
        const Serialization::ProjectSerialization before = state();
        bool restored = false;
        for (const Serialization::OpResult& result : ProjectMerge::applyAllOrNothing(project(), ops, &restored)) {
            EXPECT_TRUE(result.applied()) << result.message;
        }
        check();
        const Serialization::ProjectSerialization after = state();
        for (const Serialization::OpResult& result : applyGraphOps(project(), Serialization::diffSnapshots(after, before))) {
            EXPECT_TRUE(result.applied()) << result.message;
        }
        EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
    }

    // Blur1 -> Blur2 -> ... -> Blur<count>, 100 units apart down the graph.
    std::vector<NodePtr> createChain(int count)
    {
        std::vector<NodePtr> chain;
        for (int i = 1; i <= count; ++i) {
            NodePtr blur = createBlur("Blur" + std::to_string(i));
            EXPECT_NE(blur, nullptr);
            if (!blur) {
                return std::vector<NodePtr>();
            }
            blur->setPosition(0., 100. * (i - 1));
            if (!chain.empty()) {
                EXPECT_TRUE(NodeCollection::connectNodes(0, chain.back(), blur, false));
            }
            chain.push_back(blur);
        }

        return chain;
    }

    Serialization::ProjectSerialization snapshot() const
    {
        Serialization::ProjectSerialization saved;
        project()->toSerialization(&saved);

        return saved;
    }

    // How node differs from the project file at path, or null when it does not.
    const ProjectMerge::NodeChange* changeAgainstFile(const QString& path,
                                                      const NodePtr& node,
                                                      ProjectMerge::ChangeSummary* summary)
    {
        QString error;
        EXPECT_TRUE(ProjectMerge::compareWithFile(project(), path, summary, &error)) << error.toStdString();

        return summary->find(node->getNodeId());
    }

    const Serialization::MergeConflict* conflictOf(const ProjectMerge::UpdateResult& result,
                                                   Serialization::MergeConflictKind kind,
                                                   int dimension = -1) const
    {
        for (const Serialization::MergeConflict& conflict : result.conflicts) {
            if ((conflict.kind == kind) && ((dimension < 0) || (conflict.dimension == dimension))) {
                return &conflict;
            }
        }

        return nullptr;
    }

    NodePtr createIn(const char* pluginID,
                     const NodeCollectionPtr& parent,
                     const std::string& name)
    {
        CreateNodeArgs args(pluginID, parent);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
        NodePtr node = getApp()->createNode(args);
        if (node && (node->getScriptName() != name)) {
            node->setScriptName(name);
        }

        return node;
    }

    // Writes the template Blur1 -> Blur2 -> Blur3, 100 units apart down the graph, as tpl.ntpz,
    // then edit's result as tpl_v2.ntpz.
    void saveChainTemplate(const QTemporaryDir& dir,
                           const std::function<void()>& edit,
                           QString* v1,
                           QString* v2)
    {
        NodesList chain;
        for (int i = 1; i <= 3; ++i) {
            NodePtr blur = createBlur("Blur" + std::to_string(i));
            ASSERT_NE(blur, nullptr);
            blur->setPosition(0., 100. * (i - 1));
            if (!chain.empty()) {
                ASSERT_TRUE(NodeCollection::connectNodes(0, chain.back(), blur, false));
            }
            chain.push_back(blur);
        }
        defineTemplate(chain);
        chain.clear();
        ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl.ntpz"), v1));
        edit();
        ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl_v2.ntpz"), v2));
        project()->reset(false, true);
    }

    void importChain(const QString& v1)
    {
        QString error;
        ASSERT_EQ(project()->importTemplate(v1, NodeCollectionPtr(), &error).size(), 3u) << error.toStdString();
        ASSERT_EQ(project()->getTemplateImports().size(), 1u);
    }

    static void moveBy(const NodePtr& node,
                       double dx,
                       double dy)
    {
        double x = 0.;
        double y = 0.;
        node->getPosition(&x, &y);
        node->setPosition(x + dx, y + dy);
    }

    static void expectAt(const NodePtr& node,
                         double x,
                         double y)
    {
        double atX = 0.;
        double atY = 0.;
        node->getPosition(&atX, &atY);
        EXPECT_DOUBLE_EQ(atX, x);
        EXPECT_DOUBLE_EQ(atY, y);
    }

    ProjectMerge::ChangeSummary compareWithBase()
    {
        ProjectMerge::ChangeSummary summary;
        QString error;
        EXPECT_TRUE(ProjectMerge::compareWithTemplateBase(project(), project()->getTemplateImports().front().key, &summary, &error)) << error.toStdString();

        return summary;
    }

    // The shot: the artist's own Artist node and the imported template.
    void importShot(const QString& v1)
    {
        ASSERT_NE(createBlur("Artist"), nullptr);
        QString error;
        const NodesList imported = project()->importTemplate(v1, NodeCollectionPtr(), &error);
        ASSERT_EQ(imported.size(), 2u) << error.toStdString();
        ASSERT_EQ(project()->getTemplateImports().size(), 1u);
        ASSERT_NE(nodeNamed("Blur1"), nullptr);
        ASSERT_NE(nodeNamed("Blur2"), nullptr);
    }

    // The chain template, then a version that inserts count nodes, Insert1 onwards, between Blur1
    // and Blur2, 100 units apart, and moves Blur2 and Blur3 down to make room for them.
    void saveInsertTemplate(const QTemporaryDir& dir,
                            int count,
                            QString* v1,
                            QString* v2)
    {
        const std::function<void()> insert = [this, count] {
            NodePtr previous = nodeNamed("Blur1");
            for (int i = 1; i <= count; ++i) {
                NodePtr inserted = createBlur("Insert" + std::to_string(i));
                ASSERT_NE(inserted, nullptr);
                inserted->setPosition(0., 100. * i);
                ASSERT_TRUE(NodeCollection::connectNodes(0, previous, inserted, false));
                previous = inserted;
            }
            ASSERT_TRUE(nodeNamed("Blur2")->replaceInput(previous, 0));
            moveBy(nodeNamed("Blur2"), 0., 100. * count);
            moveBy(nodeNamed("Blur3"), 0., 100. * count);
        };
        saveChainTemplate(dir, insert, v1, v2);
    }

    static double yOf(const NodePtr& node)
    {
        double x = 0.;
        double y = 0.;
        node->getPosition(&x, &y);

        return y;
    }

    // A node without a size, as every node is here without a GUI, takes the GUI's default size.
    static void boxOf(const NodePtr& node,
                      double* x,
                      double* y,
                      double* w,
                      double* h)
    {
        node->getPosition(x, y);
        node->getSize(w, h);
        if ((*w <= 0.) || (*h <= 0.)) {
            *w = 80.;
            *h = 30.;
        }
    }

    void expectNoOverlaps() const
    {
        std::vector<NodePtr> nodes;
        for (const NodePtr& node : project()->getNodes()) {
            if (node->getPluginID() != PLUGINID_NATRON_BACKDROP) {
                nodes.push_back(node);
            }
        }
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            double ax, ay, aw, ah;
            boxOf(nodes[i], &ax, &ay, &aw, &ah);
            for (std::size_t j = i + 1; j < nodes.size(); ++j) {
                double bx, by, bw, bh;
                boxOf(nodes[j], &bx, &by, &bw, &bh);
                const bool overlap = (ax < bx + bw) && (bx < ax + aw) && (ay < by + bh) && (by < ay + ah);
                EXPECT_FALSE(overlap) << nodes[i]->getScriptName() << " at " << ax << "," << ay << " overlaps " << nodes[j]->getScriptName() << " at " << bx << "," << by;
            }
        }
    }

    static bool holds(const NodePtr& backdrop,
                      const NodePtr& node)
    {
        double bx, by, bw, bh;
        double x, y, w, h;
        boxOf(backdrop, &bx, &by, &bw, &bh);
        boxOf(node, &x, &y, &w, &h);

        return (x >= bx) && (y >= by) && (x + w <= bx + bw) && (y + h <= by + bh);
    }

    // The shot's own insert between Blur1 and Blur2, where the template's inserts go, with Blur2
    // and Blur3 moved down to make room for it. A Grade, since a default Blur fed by Blur1 would
    // be taken for the template's own Insert1.
    void insertLocal()
    {
        NodePtr local = createIn(PLUGINID_NATRON_GRADE, project(), "Local");
        ASSERT_NE(local, nullptr);
        local->setPosition(0., 100.);
        moveBy(nodeNamed("Blur2"), 0., 100.);
        moveBy(nodeNamed("Blur3"), 0., 100.);
        ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur1"), local, false));
        ASSERT_TRUE(nodeNamed("Blur2")->replaceInput(local, 0));
    }
};

TEST_F(ProjectMergeTest, ACleanUpdateChangesTheTemplateNodesAndKeepsTheArtistsOverrides)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    importShot(v1);
    const std::string key = project()->getTemplateImports().front().key;
    const std::string oldHash = project()->getTemplateImports().front().contentHash;
    NodePtr blur1 = nodeNamed("Blur1");
    NodePtr blur2 = nodeNamed("Blur2");
    NodePtr artist = nodeNamed("Artist");
    const double blur1Before = blurSize(blur1)->getValue(0);
    setSize(blur2, 7.);
    setSize(artist, 9.);
    ASSERT_NE(blur1Before, 4.);

    std::vector<Serialization::GraphOp> applied;
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2, [&](const std::vector<Serialization::GraphOp>& ops) {
        applied = ops;

        return applyGraphOps(project(), ops);
    });
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_TRUE(result.conflicts.empty());
    EXPECT_TRUE(project()->getMergeConflicts().empty());

    EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(0), 4.);
    EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(1), 4.);
    EXPECT_DOUBLE_EQ(blurSize(blur2)->getValue(0), 7.);
    EXPECT_DOUBLE_EQ(blurSize(artist)->getValue(0), 9.);

    ASSERT_FALSE(applied.empty());
    for (const Serialization::GraphOp& op : applied) {
        const Serialization::SetKnobOp* knob = std::get_if<Serialization::SetKnobOp>(&op);
        ASSERT_NE(knob, nullptr);
        ASSERT_TRUE(knob->nodeId.has_value());
        EXPECT_EQ(*knob->nodeId, blur1->getNodeId());
        EXPECT_EQ(knob->knobName, kBlurParamSize);
    }

    const Serialization::TemplateImportSerialization entry = project()->getTemplateImports().front();
    EXPECT_NE(entry.contentHash, oldHash);
    ASSERT_NE(entry.base, nullptr);

    const ProjectMerge::UpdateResult again = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_TRUE(again.ops.empty());
    EXPECT_TRUE(again.conflicts.empty());
}

TEST_F(ProjectMergeTest, AMemberImportedUnderAnotherNameIsNoRenameInCompareOrUpdate)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    NodePtr local = createBlur("Blur1");
    ASSERT_NE(local, nullptr);
    QString error;
    ASSERT_EQ(project()->importTemplate(v1, NodeCollectionPtr(), &error).size(), 2u) << error.toStdString();
    ASSERT_EQ(project()->getTemplateImports().size(), 1u);
    const Serialization::TemplateImportSerialization entry = project()->getTemplateImports().front();
    std::string importedName;
    for (const std::pair<const std::string, std::pair<std::string, std::string>>& rename : entry.renamed) {
        if (rename.second.first == "Blur1") {
            importedName = rename.second.second;
        }
    }
    ASSERT_FALSE(importedName.empty());
    ASSERT_NE(importedName, "Blur1");
    NodePtr imported = nodeNamed(importedName);
    ASSERT_NE(imported, nullptr);
    ASSERT_NE(imported, local);

    const ProjectMerge::ChangeSummary base = compareWithBase();
    for (const ProjectMerge::NodeChange& change : base.nodes) {
        EXPECT_FALSE(change.renamed) << change.scriptName;
    }
    EXPECT_EQ(base.find(imported->getNodeId()), nullptr);

    ProjectMerge::ChangeSummary version;
    const ProjectMerge::NodeChange* change = changeAgainstFile(v2, imported, &version);
    ASSERT_NE(change, nullptr);
    EXPECT_FALSE(change->renamed);
    for (const ProjectMerge::NodeChange& other : version.nodes) {
        EXPECT_FALSE(other.renamed) << other.scriptName;
    }

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), entry.key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_TRUE(result.conflicts.empty());
    EXPECT_TRUE(result.nameClashes.empty());
    for (const Serialization::GraphOp& op : result.ops) {
        EXPECT_EQ(std::get_if<Serialization::RenameOp>(&op), nullptr);
    }
    EXPECT_EQ(local->getScriptName(), "Blur1");
    EXPECT_EQ(imported->getScriptName(), importedName);
    EXPECT_DOUBLE_EQ(blurSize(imported)->getValue(0), 4.);
    EXPECT_EQ(project()->getTemplateImports().front().renamed, entry.renamed);

    const ProjectMerge::ChangeSummary updated = compareWithBase();
    for (const ProjectMerge::NodeChange& other : updated.nodes) {
        EXPECT_FALSE(other.renamed) << other.scriptName;
    }
    EXPECT_EQ(updated.find(imported->getNodeId()), nullptr);
}

TEST_F(ProjectMergeTest, AnUpdateTagsTheNodeThatStandsInForADeletedTemplateNode)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    QString error;
    ASSERT_EQ(project()->importTemplate(v1, NodeCollectionPtr(), &error).size(), 2u) << error.toStdString();
    const std::string key = project()->getTemplateImports().front().key;
    NodePtr original = nodeNamed("Blur1");
    NodePtr blur2 = nodeNamed("Blur2");
    ASSERT_NE(original, nullptr);
    ASSERT_NE(blur2, nullptr);
    const std::string templateNode = original->getOriginNode();
    ASSERT_FALSE(templateNode.empty());

    NodePtr copy = createBlur("Blur1_copy");
    ASSERT_NE(copy, nullptr);
    EXPECT_TRUE(copy->getOriginTemplate().empty());
    const std::vector<Serialization::GraphOp> deletion = { Serialization::DeleteNodeOp { original->getNodeId() } };
    for (const Serialization::OpResult& result : applyGraphOps(project(), deletion)) {
        ASSERT_TRUE(result.applied()) << result.message;
    }
    original.reset();
    ASSERT_TRUE(NodeCollection::connectNodes(0, copy, blur2, false));

    const Serialization::ProjectSerialization before = state();
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    bool tagged = false;
    for (const Serialization::GraphOp& op : result.ops) {
        if (const Serialization::SetOriginOp* origin = std::get_if<Serialization::SetOriginOp>(&op)) {
            EXPECT_EQ(origin->nodeId, copy->getNodeId());
            tagged = true;
        }
    }
    EXPECT_TRUE(tagged);
    EXPECT_EQ(copy->getOriginTemplate(), key);
    EXPECT_EQ(copy->getOriginNode(), templateNode);
    EXPECT_DOUBLE_EQ(blurSize(copy)->getValue(0), 4.);

    const Serialization::ProjectSerialization after = state();
    for (const Serialization::OpResult& undone : applyGraphOps(project(), Serialization::diffSnapshots(after, before))) {
        EXPECT_TRUE(undone.applied()) << undone.message;
    }
    EXPECT_TRUE(copy->getOriginTemplate().empty());
    EXPECT_TRUE(copy->getOriginNode().empty());
}

TEST_F(ProjectMergeTest, AConflictedUpdateReturnsItsConflictsAndKeepsMine)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    importShot(v1);
    const std::string key = project()->getTemplateImports().front().key;
    NodePtr blur1 = nodeNamed("Blur1");
    setSize(blur1, 7.);

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    ASSERT_EQ(result.conflicts.size(), 1u);
    const Serialization::MergeConflict& conflict = result.conflicts.front();
    EXPECT_EQ(conflict.kind, Serialization::MergeConflictKind::eValue);
    EXPECT_EQ(conflict.knob, kBlurParamSize);
    EXPECT_EQ(conflict.dimension, Serialization::kMergeConflictAllDimensions);
    EXPECT_EQ(conflict.nodeId, blur1->getNodeId());
    EXPECT_EQ(conflict.templateKey, key);

    EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(0), 7.);
    EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(1), 7.);
    EXPECT_FALSE(project()->getMergeConflicts().empty());
    for (const Serialization::MergeConflict& saved : project()->getMergeConflicts()) {
        EXPECT_EQ(saved.nodeId, blur1->getNodeId());
    }
}

TEST_F(ProjectMergeTest, AnUnknownKeyOrMissingFileFailsWithoutChangingTheProject)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    importShot(v1);
    const std::string key = project()->getTemplateImports().front().key;
    const std::string hash = project()->getTemplateImports().front().contentHash;

    EXPECT_FALSE(ProjectMerge::updateFromTemplate(project(), "no_such_template", v2).ok);
    const ProjectMerge::UpdateResult missing = ProjectMerge::updateFromTemplate(project(), key, dir.path() + QString::fromUtf8("/gone.ntpz"));
    EXPECT_FALSE(missing.ok);
    EXPECT_FALSE(missing.error.isEmpty());
    EXPECT_EQ(project()->getTemplateImports().front().contentHash, hash);
    EXPECT_DOUBLE_EQ(blurSize(nodeNamed("Blur1"))->getValue(0), blurSize(nodeNamed("Blur1"))->getValue(1));
}

TEST_F(ProjectMergeTest, AnUpdateWhoseOperationFailsLeavesTheGraphAsItWas)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    importShot(v1);
    const std::string key = project()->getTemplateImports().front().key;
    const std::string hash = project()->getTemplateImports().front().contentHash;
    const Serialization::ProjectSerialization before = state();

    // Every operation applies, but the applier reports the last one as failed, as one that stops
    // partway would.
    bool appliedSome = false;
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2, [&](const std::vector<Serialization::GraphOp>& ops) {
        std::vector<Serialization::OpResult> results = applyGraphOps(project(), ops);
        appliedSome = !Serialization::diffSnapshots(before, state()).empty();
        if (!results.empty()) {
            results.back() = Serialization::OpResult::invalid("refused");
        }

        return results;
    });
    EXPECT_TRUE(appliedSome);
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.error.isEmpty());
    EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
    EXPECT_EQ(project()->getTemplateImports().front().contentHash, hash);
    EXPECT_TRUE(project()->getMergeConflicts().empty());
}

TEST_F(ProjectMergeTest, ABatchWithAFailingOperationAppliesNoneOfIt)
{
    NodePtr blur = createBlur("Blur1");
    ASSERT_NE(blur, nullptr);
    setSize(blur, 3.);
    const Serialization::ProjectSerialization before = state();

    bool restored = false;
    const std::vector<Serialization::GraphOp> ops = { Serialization::SetKnobOp { blur->getNodeId(), kBlurParamSize, std::nullopt },
                                                      Serialization::SetKnobOp { blur->getNodeId(), "noSuchKnob", std::nullopt } };
    const std::vector<Serialization::OpResult> results = ProjectMerge::applyAllOrNothing(project(), ops, &restored);
    ASSERT_EQ(results.size(), 2u);
    EXPECT_TRUE(results[0].applied());
    EXPECT_FALSE(results[1].applied());
    EXPECT_TRUE(restored);
    EXPECT_DOUBLE_EQ(blurSize(blur)->getValue(0), 3.);
    EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
}

TEST_F(ProjectMergeTest, CompareSummarisesAddedChangedAndRemovedNodes)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    importShot(v1);
    Serialization::ProjectSerialization before;
    project()->toSerialization(&before);

    NodePtr blur1 = nodeNamed("Blur1");
    NodePtr blur2 = nodeNamed("Blur2");
    const std::string blur1Id = blur1->getNodeId();
    const std::string blur2Id = blur2->getNodeId();
    const std::string artistId = nodeNamed("Artist")->getNodeId();
    setSize(blur1, 5.);
    blur2->destroyNode(true, false);
    NodePtr extra = createBlur("Extra");
    ASSERT_NE(extra, nullptr);

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    EXPECT_EQ(summary.find(artistId), nullptr);
    ASSERT_EQ(summary.nodes.size(), 3u);
    const ProjectMerge::NodeChange* changed = summary.find(blur1Id);
    ASSERT_NE(changed, nullptr);
    EXPECT_EQ(changed->kind, ProjectMerge::NodeChange::eChanged);
    EXPECT_EQ(changed->knobs, std::vector<std::string>(1, kBlurParamSize));
    EXPECT_TRUE(changed->inputs.empty());
    ASSERT_EQ(changed->knobChanges.size(), 1u);
    EXPECT_EQ(changed->knobChanges[0].name, kBlurParamSize);
    EXPECT_TRUE(changed->knobChanges[0].after.has_value());
    const ProjectMerge::NodeChange* removed = summary.find(blur2Id);
    ASSERT_NE(removed, nullptr);
    EXPECT_EQ(removed->kind, ProjectMerge::NodeChange::eRemoved);
    EXPECT_EQ(removed->scriptName, "Blur2");
    const ProjectMerge::NodeChange* added = summary.find(extra->getNodeId());
    ASSERT_NE(added, nullptr);
    EXPECT_EQ(added->kind, ProjectMerge::NodeChange::eAdded);
    EXPECT_EQ(added->scriptName, "Extra");
}

TEST_F(ProjectMergeTest, AValueConflictResolvesToEachSideAndUndoes)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    importShot(v1);
    const std::string key = project()->getTemplateImports().front().key;
    NodePtr blur1 = nodeNamed("Blur1");
    const double base = blurSize(blur1)->getValue(0);
    setSize(blur1, 7.);
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    ASSERT_EQ(result.conflicts.size(), 1u);
    const Serialization::MergeConflict* conflict = conflictOf(result, Serialization::MergeConflictKind::eValue);
    ASSERT_NE(conflict, nullptr);
    EXPECT_EQ(conflict->dimension, Serialization::kMergeConflictAllDimensions);

    choose(*conflict, ProjectMerge::ConflictSide::eMine, [&] {
        EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(0), 7.);
        EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(1), 7.);
    });
    choose(*conflict, ProjectMerge::ConflictSide::eTheirs, [&] {
        EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(0), 4.);
        EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(1), 4.);
    });
    choose(*conflict, ProjectMerge::ConflictSide::eBase, [&] {
        EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(0), base);
        EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(1), base);
    });
    EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(0), 7.);
    EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(1), 7.);
}

TEST_F(ProjectMergeTest, AnUnfoldedSideConflictsDimensionByDimensionWithAFoldedOne)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    importShot(v1);
    const std::string key = project()->getTemplateImports().front().key;
    NodePtr blur1 = nodeNamed("Blur1");
    KnobDoublePtr size = blurSize(blur1);
    ASSERT_NE(size, nullptr);
    size->setValue(7., ViewSpec::all(), 0);
    size->setValue(8., ViewSpec::all(), 1);
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    ASSERT_EQ(result.conflicts.size(), 2u);
    const Serialization::MergeConflict* first = conflictOf(result, Serialization::MergeConflictKind::eValue, 0);
    const Serialization::MergeConflict* second = conflictOf(result, Serialization::MergeConflictKind::eValue, 1);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    EXPECT_DOUBLE_EQ(size->getValue(0), 7.);
    EXPECT_DOUBLE_EQ(size->getValue(1), 8.);

    choose(*first, ProjectMerge::ConflictSide::eTheirs, [&] {
        EXPECT_DOUBLE_EQ(size->getValue(0), 4.);
        EXPECT_DOUBLE_EQ(size->getValue(1), 8.);
    });
    choose(*second, ProjectMerge::ConflictSide::eTheirs, [&] {
        EXPECT_DOUBLE_EQ(size->getValue(0), 7.);
        EXPECT_DOUBLE_EQ(size->getValue(1), 4.);
    });
    EXPECT_DOUBLE_EQ(size->getValue(0), 7.);
    EXPECT_DOUBLE_EQ(size->getValue(1), 8.);
}

TEST_F(ProjectMergeTest, AnInputConflictResolvesToEachSidesSourceAndUndoes)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, [this] {
        NodePtr feed = createBlur("Blur3");
        NodePtr second = nodeNamed("Blur2");
        ASSERT_NE(feed, nullptr);
        ASSERT_NE(second, nullptr);
        second->disconnectInput(0);
        ASSERT_TRUE(NodeCollection::connectNodes(0, feed, second, false)); }, &v1, &v2);
    importShot(v1);
    const std::string key = project()->getTemplateImports().front().key;
    NodePtr blur2 = nodeNamed("Blur2");
    blur2->disconnectInput(0);
    ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Artist"), blur2, false));
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2, [this](const std::vector<Serialization::GraphOp>& ops) {
        return applyGraphOps(project(), ops);
    });
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    const Serialization::MergeConflict* conflict = conflictOf(result, Serialization::MergeConflictKind::eInput);
    ASSERT_NE(conflict, nullptr);
    EXPECT_EQ(conflict->nodeId, blur2->getNodeId());
    ASSERT_NE(nodeNamed("Blur3"), nullptr);

    const auto sourceIs = [&](const std::string& name) {
        NodePtr source = blur2->getInput(0);
        ASSERT_NE(source, nullptr);
        EXPECT_EQ(source->getScriptName(), name);
    };
    choose(*conflict, ProjectMerge::ConflictSide::eMine, [&] { sourceIs("Artist"); });
    choose(*conflict, ProjectMerge::ConflictSide::eTheirs, [&] { sourceIs("Blur3"); });
    choose(*conflict, ProjectMerge::ConflictSide::eBase, [&] { sourceIs("Blur1"); });
    sourceIs("Artist");
}

TEST_F(ProjectMergeTest, ADeleteModifyConflictDeletesOnlyForTheDeletingSideAndUndoes)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, [this] {
        NodePtr second = nodeNamed("Blur2");
        ASSERT_NE(second, nullptr);
        second->destroyNode(true, false); }, &v1, &v2);
    importShot(v1);
    const std::string key = project()->getTemplateImports().front().key;
    const double base = blurSize(nodeNamed("Blur2"))->getValue(0);
    setSize(nodeNamed("Blur2"), 7.);
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2, [this](const std::vector<Serialization::GraphOp>& ops) {
        return applyGraphOps(project(), ops);
    });
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    const Serialization::MergeConflict* conflict = conflictOf(result, Serialization::MergeConflictKind::eDeleteModify);
    ASSERT_NE(conflict, nullptr);
    EXPECT_EQ(conflict->side, Serialization::MergeSide::eTheirs);
    ASSERT_NE(nodeNamed("Blur2"), nullptr);

    choose(*conflict, ProjectMerge::ConflictSide::eMine, [&] { EXPECT_DOUBLE_EQ(blurSize(nodeNamed("Blur2"))->getValue(0), 7.); });
    choose(*conflict, ProjectMerge::ConflictSide::eTheirs, [&] { EXPECT_EQ(nodeNamed("Blur2"), nullptr); });
    choose(*conflict, ProjectMerge::ConflictSide::eBase, [&] {
        NodePtr blur2 = nodeNamed("Blur2");
        ASSERT_NE(blur2, nullptr);
        EXPECT_DOUBLE_EQ(blurSize(blur2)->getValue(0), base);
    });
    ASSERT_NE(nodeNamed("Blur2"), nullptr);
    EXPECT_DOUBLE_EQ(blurSize(nodeNamed("Blur2"))->getValue(0), 7.);
}

TEST_F(ProjectMergeTest, AKeyAddedInTheTemplateOnlyMergesAsTheTemplatesWholeCurve)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, [this] {
        NodePtr first = nodeNamed("Blur1");
        ASSERT_NE(first, nullptr);
        blurSize(first)->setValueAtTime(10, 4., ViewSpec::all(), 0); }, &v1, &v2);
    importShot(v1);
    const std::string key = project()->getTemplateImports().front().key;
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_TRUE(result.conflicts.empty());
    NodePtr blur1 = nodeNamed("Blur1");
    ASSERT_NE(blur1, nullptr);
    EXPECT_EQ(blurSize(blur1)->getKeyFramesCount(ViewSpec::all(), 0), 1);
    EXPECT_DOUBLE_EQ(blurSize(blur1)->getValueAtTime(10, 0), 4.);
}

TEST_F(ProjectMergeTest, KeysAddedAtDifferentFramesOnBothSidesGiveOneKnobConflictAndUndo)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, [this] {
        NodePtr first = nodeNamed("Blur1");
        ASSERT_NE(first, nullptr);
        blurSize(first)->setValueAtTime(10, 4., ViewSpec::all(), 0); }, &v1, &v2);
    importShot(v1);
    const std::string key = project()->getTemplateImports().front().key;
    NodePtr blur1 = nodeNamed("Blur1");
    blurSize(blur1)->setValueAtTime(5, 7., ViewSpec::all(), 0);
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    ASSERT_EQ(result.conflicts.size(), 1u);
    const Serialization::MergeConflict* conflict = &result.conflicts.front();
    EXPECT_EQ(conflict->kind, Serialization::MergeConflictKind::eValue);
    EXPECT_EQ(conflict->knob, "size");
    EXPECT_EQ(conflict->dimension, -1);
    EXPECT_TRUE(conflict->options.empty());
    const std::vector<ProjectMerge::ConflictChoice> choices = ProjectMerge::availableChoices(project(), *conflict);
    ASSERT_EQ(choices.size(), 3u);
    EXPECT_TRUE(choices[0].option.empty() && (choices[0].side == ProjectMerge::ConflictSide::eMine));
    EXPECT_TRUE(choices[1].option.empty() && (choices[1].side == ProjectMerge::ConflictSide::eTheirs));
    EXPECT_TRUE(choices[2].option.empty() && (choices[2].side == ProjectMerge::ConflictSide::eBase));

    const auto keys = [&] {
        return blurSize(blur1)->getKeyFramesCount(ViewSpec::all(), 0);
    };
    // The merge kept mine's whole curve: the key at 5, and not the template's key at 10.
    EXPECT_EQ(keys(), 1);
    EXPECT_DOUBLE_EQ(blurSize(blur1)->getValueAtTime(5, 0), 7.);
    choose(*conflict, ProjectMerge::ConflictSide::eMine, [&] {
        EXPECT_EQ(keys(), 1);
        EXPECT_DOUBLE_EQ(blurSize(blur1)->getValueAtTime(5, 0), 7.);
    });
    choose(*conflict, ProjectMerge::ConflictSide::eTheirs, [&] {
        EXPECT_EQ(keys(), 1);
        EXPECT_DOUBLE_EQ(blurSize(blur1)->getValueAtTime(10, 0), 4.);
    });
    choose(*conflict, ProjectMerge::ConflictSide::eBase, [&] { EXPECT_EQ(keys(), 0); });
    EXPECT_EQ(keys(), 1);
    EXPECT_FALSE(ProjectMerge::canChooseOption(project(), *conflict, "keep-both-keys"));
}

TEST_F(ProjectMergeTest, AShotUpdatesToTheLatestPublishedVersionThenIsUpToDate)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr first = createBlur("Blur1");
    NodePtr second = createBlur("Blur2");
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_TRUE(NodeCollection::connectNodes(0, first, second, false));
    TemplateEdit edit;
    ASSERT_TRUE(project()->defineTemplate({ first, second }, "tpl", NodeCollectionPtr(), &edit)) << edit.error.toStdString();
    Serialization::TemplateImportSerialization defined = project()->getTemplateImports().front();
    defined.publishDir = dir.path().toStdString();
    project()->setTemplateImport(defined);
    const std::string templateId = defined.templateId;
    QString error;
    ASSERT_TRUE(project()->publishTemplate(edit.key, &error)) << error.toStdString();
    const QString v1 = QString::fromStdString(project()->getTemplateImports().front().path);
    setSize(first, 4.);
    ASSERT_TRUE(project()->publishTemplate(edit.key, &error)) << error.toStdString();
    const QString v2 = QString::fromStdString(project()->getTemplateImports().front().path);
    ASSERT_NE(v1, v2);
    project()->reset(false, true);

    importShot(v1);
    const Serialization::TemplateImportSerialization imported = project()->getTemplateImports().front();
    EXPECT_EQ(imported.templateId, templateId);
    EXPECT_EQ(imported.version, 1);
    const std::optional<ProjectMerge::TemplateVersion> latest = ProjectMerge::findLatestVersion(dir.path(), templateId);
    ASSERT_TRUE(latest.has_value());
    EXPECT_EQ(latest->version, 2);
    EXPECT_EQ(QFileInfo(latest->path).canonicalFilePath(), QFileInfo(v2).canonicalFilePath());
    EXPECT_FALSE(ProjectMerge::findLatestVersion(dir.path(), "no_such_template").has_value());

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), imported.key, latest->path);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_EQ(result.status, ProjectMerge::UpdateStatus::eUpdated);
    EXPECT_DOUBLE_EQ(blurSize(nodeNamed("Blur1"))->getValue(0), 4.);
    EXPECT_EQ(project()->getTemplateImports().front().version, 2);

    const ProjectMerge::UpdateResult again = ProjectMerge::updateFromTemplate(project(), imported.key, latest->path);
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(again.status, ProjectMerge::UpdateStatus::eUpToDate);
    EXPECT_TRUE(again.ops.empty());
}

TEST_F(ProjectMergeTest, AFileOfAnotherTemplateIsRefusedUnlessAllowedThenFailsOnLowMatch)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    QString other;
    ASSERT_NE(createBlur("Blur1"), nullptr);
    ASSERT_NE(createBlur("Blur2"), nullptr);
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("other.ntpz"), &other));
    project()->reset(false, true);
    importShot(v1);
    const Serialization::TemplateImportSerialization entry = project()->getTemplateImports().front();
    const Serialization::ProjectSerialization before = state();

    const ProjectMerge::UpdateResult refused = ProjectMerge::updateFromTemplate(project(), entry.key, other);
    EXPECT_FALSE(refused.ok);
    EXPECT_EQ(refused.status, ProjectMerge::UpdateStatus::eTemplateMismatch);
    EXPECT_FALSE(refused.error.isEmpty());
    EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());

    const ProjectMerge::UpdateResult forced = ProjectMerge::updateFromTemplate(project(), entry.key, other, ProjectMerge::OpApplier(), true);
    EXPECT_FALSE(forced.ok);
    EXPECT_EQ(forced.status, ProjectMerge::UpdateStatus::eLowMatch);
    EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
    EXPECT_EQ(project()->getTemplateImports().front().contentHash, entry.contentHash);

    EXPECT_FALSE(ProjectMerge::updateFromTemplate(project(), entry.key, QString()).ok);
}

TEST_F(ProjectMergeTest, MovingTheWholeTemplateIsNoChange)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveChainTemplate(dir, [] { }, &v1, &v2);
    importChain(v1);
    for (int i = 1; i <= 3; ++i) {
        moveBy(nodeNamed("Blur" + std::to_string(i)), 500., 300.);
    }

    const ProjectMerge::ChangeSummary summary = compareWithBase();
    for (const ProjectMerge::NodeChange& change : summary.nodes) {
        EXPECT_FALSE(change.appearance) << change.scriptName;
    }
    for (int i = 1; i <= 3; ++i) {
        EXPECT_EQ(summary.find(nodeNamed("Blur" + std::to_string(i))->getNodeId()), nullptr);
    }
}

TEST_F(ProjectMergeTest, MovingANodeWithinTheTemplateIsNoChange)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveChainTemplate(dir, [] { }, &v1, &v2);
    importChain(v1);
    moveBy(nodeNamed("Blur2"), 150., 0.);
    moveBy(nodeNamed("Blur3"), 4., -3.);

    EXPECT_TRUE(compareWithBase().nodes.empty());
}

TEST_F(ProjectMergeTest, ARemovedNodeIsPlacedByItsNeighboursOffset)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveChainTemplate(dir, [] { }, &v1, &v2);
    importChain(v1);
    moveBy(nodeNamed("Blur1"), 500., 300.);
    moveBy(nodeNamed("Blur2"), 650., 300.);
    NodePtr blur3 = nodeNamed("Blur3");
    // A removed node has no live ID left to match, so the compare names it by its template ID.
    const std::string blur3TemplateId = blur3->getOriginNode();
    ASSERT_FALSE(blur3TemplateId.empty());
    blur3->destroyNode(true, false);
    blur3.reset();

    const ProjectMerge::ChangeSummary summary = compareWithBase();
    const ProjectMerge::NodeChange* removed = summary.find(blur3TemplateId);
    ASSERT_NE(removed, nullptr);
    EXPECT_EQ(removed->kind, ProjectMerge::NodeChange::eRemoved);
    EXPECT_DOUBLE_EQ(removed->x, 0.);
    EXPECT_DOUBLE_EQ(removed->y, 200.);
    EXPECT_DOUBLE_EQ(removed->placedX, 650.);
    EXPECT_DOUBLE_EQ(removed->placedY, 500.);
}

TEST_F(ProjectMergeTest, NodesInAGroupUseTheGroupsOwnOffset)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr group = createIn(PLUGINID_NATRON_GROUP, project(), "Look");
    ASSERT_NE(group, nullptr);
    NodeGroupPtr collection = std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance());
    ASSERT_NE(collection, nullptr);
    group->setPosition(0., 0.);
    NodePtr outside = createBlur("Outside");
    ASSERT_NE(outside, nullptr);
    outside->setPosition(0., 100.);
    // Inner1 -> Inner2 -> Inner3, with Inner4 and Inner5 unwired.
    NodePtr previous;
    for (int i = 1; i <= 5; ++i) {
        NodePtr inner = createIn(PLUGINID_NATRON_BLUR, collection, "Inner" + std::to_string(i));
        ASSERT_NE(inner, nullptr);
        inner->setPosition(100. * i, 0.);
        if (previous && (i <= 3)) {
            ASSERT_TRUE(NodeCollection::connectNodes(0, previous, inner, false));
        }
        previous = inner;
    }
    QString path;
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl.ntpz"), &path));
    project()->reset(false, true);
    QString error;
    ASSERT_FALSE(project()->importTemplate(path, NodeCollectionPtr(), &error).empty()) << error.toStdString();

    moveBy(nodeNamed("Look"), 500., 300.);
    moveBy(nodeNamed("Outside"), 500., 300.);
    for (int i = 1; i <= 5; ++i) {
        moveBy(nodeNamed("Look.Inner" + std::to_string(i)), -50., 20.);
    }
    NodePtr inner2 = nodeNamed("Look.Inner2");
    ASSERT_NE(inner2, nullptr);
    moveBy(inner2, -30., 20.);
    const std::string inner2Id = inner2->getNodeId();
    std::string removedIds[2];
    const char* removedNames[2] = { "Look.Inner3", "Look.Inner5" };
    for (int i = 0; i < 2; ++i) {
        NodePtr inner = nodeNamed(removedNames[i]);
        ASSERT_NE(inner, nullptr);
        removedIds[i] = inner->getOriginNode();
        ASSERT_FALSE(removedIds[i].empty());
        inner->destroyNode(true, false);
    }

    const ProjectMerge::ChangeSummary summary = compareWithBase();
    for (const ProjectMerge::NodeChange& change : summary.nodes) {
        EXPECT_NE(change.nodeId, inner2Id) << change.scriptName;
        EXPECT_FALSE(change.appearance) << change.scriptName;
    }
    const ProjectMerge::NodeChange* wired = summary.find(removedIds[0]);
    ASSERT_NE(wired, nullptr);
    EXPECT_EQ(wired->kind, ProjectMerge::NodeChange::eRemoved);
    EXPECT_DOUBLE_EQ(wired->placedX, 300. - 80.);
    EXPECT_DOUBLE_EQ(wired->placedY, 40.);
    const ProjectMerge::NodeChange* unwired = summary.find(removedIds[1]);
    ASSERT_NE(unwired, nullptr);
    EXPECT_EQ(unwired->kind, ProjectMerge::NodeChange::eRemoved);
    EXPECT_DOUBLE_EQ(unwired->placedX, 500. - 50.);
    EXPECT_DOUBLE_EQ(unwired->placedY, 20.);
}

TEST_F(ProjectMergeTest, ARemovedNodeFollowsTheNearestMatchedNodeThroughRemovedNeighbours)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    for (int i = 1; i <= 2; ++i) {
        NodePtr other = createBlur("Other" + std::to_string(i));
        ASSERT_NE(other, nullptr);
        other->setPosition(300., 100. * i);
    }
    QString v1;
    QString v2;
    saveChainTemplate(dir, [] { }, &v1, &v2);
    QString error;
    ASSERT_EQ(project()->importTemplate(v1, NodeCollectionPtr(), &error).size(), 5u) << error.toStdString();
    ASSERT_EQ(project()->getTemplateImports().size(), 1u);
    moveBy(nodeNamed("Blur1"), 650., 300.);
    moveBy(nodeNamed("Other1"), 500., 300.);
    moveBy(nodeNamed("Other2"), 500., 300.);
    std::string removedIds[2];
    for (int i = 0; i < 2; ++i) {
        NodePtr blur = nodeNamed("Blur" + std::to_string(i + 2));
        ASSERT_NE(blur, nullptr);
        removedIds[i] = blur->getOriginNode();
        ASSERT_FALSE(removedIds[i].empty());
        blur->destroyNode(true, false);
    }

    const ProjectMerge::ChangeSummary summary = compareWithBase();
    for (int i = 0; i < 2; ++i) {
        const ProjectMerge::NodeChange* removed = summary.find(removedIds[i]);
        ASSERT_NE(removed, nullptr);
        EXPECT_EQ(removed->kind, ProjectMerge::NodeChange::eRemoved);
        EXPECT_DOUBLE_EQ(removed->placedX, 650.);
        EXPECT_DOUBLE_EQ(removed->placedY, 100. * (i + 1) + 300.);
    }
}

TEST_F(ProjectMergeTest, NodesRemovedFromAGroupWithNoMatchedNodesKeepTheirBasePosition)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr group = createIn(PLUGINID_NATRON_GROUP, project(), "Look");
    ASSERT_NE(group, nullptr);
    NodeGroupPtr collection = std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance());
    ASSERT_NE(collection, nullptr);
    group->setPosition(0., 0.);
    NodePtr previous;
    for (int i = 1; i <= 2; ++i) {
        NodePtr inner = createIn(PLUGINID_NATRON_BLUR, collection, "Inner" + std::to_string(i));
        ASSERT_NE(inner, nullptr);
        inner->setPosition(100. * i, 50.);
        if (previous) {
            ASSERT_TRUE(NodeCollection::connectNodes(0, previous, inner, false));
        }
        previous = inner;
    }
    previous.reset();
    QString path;
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl.ntpz"), &path));
    project()->reset(false, true);
    QString error;
    ASSERT_FALSE(project()->importTemplate(path, NodeCollectionPtr(), &error).empty()) << error.toStdString();

    moveBy(nodeNamed("Look"), 500., 300.);
    std::string removedIds[2];
    for (int i = 0; i < 2; ++i) {
        NodePtr inner = nodeNamed("Look.Inner" + std::to_string(i + 1));
        ASSERT_NE(inner, nullptr);
        removedIds[i] = inner->getOriginNode();
        ASSERT_FALSE(removedIds[i].empty());
        inner->destroyNode(true, false);
    }

    const ProjectMerge::ChangeSummary summary = compareWithBase();
    for (int i = 0; i < 2; ++i) {
        const ProjectMerge::NodeChange* removed = summary.find(removedIds[i]);
        ASSERT_NE(removed, nullptr);
        EXPECT_EQ(removed->kind, ProjectMerge::NodeChange::eRemoved);
        EXPECT_DOUBLE_EQ(removed->x, 100. * (i + 1));
        EXPECT_DOUBLE_EQ(removed->y, 50.);
        EXPECT_DOUBLE_EQ(removed->placedX, removed->x);
        EXPECT_DOUBLE_EQ(removed->placedY, removed->y);
    }
}

TEST_F(ProjectMergeTest, ANodeAnUpdateAddsSitsBesideItsNeighboursLivePosition)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    const std::function<void()> addBesideBlur3 = [this] {
        NodePtr added = createBlur("Blur4");
        ASSERT_NE(added, nullptr);
        added->setPosition(200., 200.);
        ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur3"), added, false));
    };
    saveChainTemplate(dir, addBesideBlur3, &v1, &v2);
    importChain(v1);
    for (int i = 1; i <= 3; ++i) {
        moveBy(nodeNamed("Blur" + std::to_string(i)), 500., 300.);
    }

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    NodePtr added = nodeNamed("Blur4");
    ASSERT_NE(added, nullptr);
    expectAt(added, 700., 500.);
    expectAt(nodeNamed("Blur3"), 500., 500.);
}

TEST_F(ProjectMergeTest, ANodeAnUpdateAddsBesideANodeTheUpdateMovedSitsBesideItsMergedPosition)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    const std::function<void()> moveBlur3AndAddBesideIt = [this] {
        moveBy(nodeNamed("Blur3"), 100., 0.);
        NodePtr added = createBlur("Blur4");
        ASSERT_NE(added, nullptr);
        added->setPosition(300., 200.);
        ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur3"), added, false));
    };
    saveChainTemplate(dir, moveBlur3AndAddBesideIt, &v1, &v2);
    importChain(v1);

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    expectAt(nodeNamed("Blur3"), 100., 200.);
    NodePtr added = nodeNamed("Blur4");
    ASSERT_NE(added, nullptr);
    expectAt(added, 300., 200.);
}

TEST_F(ProjectMergeTest, ANodeAnUpdateAddsKeepsTheUpdatesLayoutWhenTheUpdateMovesEveryNode)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    const std::function<void()> relayOutAndAdd = [this] {
        for (int i = 1; i <= 3; ++i) {
            moveBy(nodeNamed("Blur" + std::to_string(i)), 400., 250.);
        }
        NodePtr added = createBlur("Blur4");
        ASSERT_NE(added, nullptr);
        added->setPosition(400., 550.);
        ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur3"), added, false));
    };
    saveChainTemplate(dir, relayOutAndAdd, &v1, &v2);
    importChain(v1);

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    for (int i = 1; i <= 3; ++i) {
        expectAt(nodeNamed("Blur" + std::to_string(i)), 400., 250. + 100. * (i - 1));
    }
    NodePtr added = nodeNamed("Blur4");
    ASSERT_NE(added, nullptr);
    expectAt(added, 400., 550.);
}

TEST_F(ProjectMergeTest, ACompareKeepsTheOtherVersionsDeletedNodesWithWhatTheyHold)
{
    NodePtr blur = createBlur("Blur1");
    ASSERT_NE(blur, nullptr);
    NodePtr group = createIn(PLUGINID_NATRON_GROUP, project(), "Look");
    ASSERT_NE(group, nullptr);
    NodeGroupPtr collection = std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance());
    ASSERT_NE(collection, nullptr);
    NodePtr inner = createIn(PLUGINID_NATRON_BLUR, collection, "Inner1");
    ASSERT_NE(inner, nullptr);
    const std::string blurId = blur->getNodeId();
    const std::string groupId = group->getNodeId();
    const std::string innerId = inner->getNodeId();
    const Serialization::ProjectSerialization before = snapshot();
    blur->destroyNode(true, false);
    group->destroyNode(true, false);

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    ASSERT_TRUE(summary.other != nullptr);
    ASSERT_TRUE(summary.live != nullptr);
    const Serialization::NodeSerialization* deletedBlur = summary.otherNode(blurId);
    ASSERT_TRUE(deletedBlur != nullptr);
    EXPECT_EQ(deletedBlur->scriptName, "Blur1");
    const Serialization::NodeSerialization* deletedGroup = summary.otherNode(groupId);
    ASSERT_TRUE(deletedGroup != nullptr);
    ASSERT_EQ(deletedGroup->children.size(), 1u);
    EXPECT_EQ(deletedGroup->children.front()->scriptName, "Inner1");
    const Serialization::NodeSerialization* deletedInner = summary.otherNode(innerId);
    ASSERT_TRUE(deletedInner != nullptr);
    EXPECT_EQ(deletedInner->scriptName, "Inner1");
    EXPECT_TRUE(summary.otherNode("no-such-node") == nullptr);
}

TEST_F(ProjectMergeTest, RestoringADeletedMiddleNodeSplicesItBackIn)
{
    std::vector<NodePtr> chain = createChain(3);
    ASSERT_EQ(chain.size(), 3u);
    const std::string middleId = chain[1]->getNodeId();
    const Serialization::ProjectSerialization before = snapshot();
    chain[1]->destroyNode(true, false);
    ASSERT_TRUE(chain[2]->replaceInput(chain[0], 0));

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    std::vector<Serialization::GraphOp> ops;
    std::vector<ProjectMerge::PendingSplice> pending;
    QString error;
    ASSERT_TRUE(ProjectMerge::restoreOperations(project(), summary, std::vector<std::string>(1, middleId), ProjectMerge::SpliceMode::eAsk, &ops, &pending, &error)) << error.toStdString();
    EXPECT_TRUE(pending.empty());
    applyAndUndo(ops, [&]() {
        NodePtr restored = project()->findNodeById(middleId);
        ASSERT_NE(restored, nullptr);
        EXPECT_EQ(restored->getScriptName(), "Blur2");
        EXPECT_EQ(restored->getInput(0), chain[0]);
        EXPECT_EQ(chain[2]->getInput(0), restored);
        double x = 0.;
        double y = 0.;
        restored->getPosition(&x, &y);
        EXPECT_DOUBLE_EQ(x, 0.);
        EXPECT_DOUBLE_EQ(y, 100.);
        EXPECT_TRUE(ProjectMerge::compare(project(), before).nodes.empty());
    });
}

TEST_F(ProjectMergeTest, RestoringTwoAdjacentDeletedNodesRestoresTheChain)
{
    std::vector<NodePtr> chain = createChain(4);
    ASSERT_EQ(chain.size(), 4u);
    const std::vector<std::string> ids = { chain[1]->getNodeId(), chain[2]->getNodeId() };
    const Serialization::ProjectSerialization before = snapshot();
    chain[1]->destroyNode(true, false);
    chain[2]->destroyNode(true, false);
    ASSERT_TRUE(chain[3]->replaceInput(chain[0], 0));

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    std::vector<Serialization::GraphOp> ops;
    std::vector<ProjectMerge::PendingSplice> pending;
    QString error;
    ASSERT_TRUE(ProjectMerge::restoreOperations(project(), summary, ids, ProjectMerge::SpliceMode::eAsk, &ops, &pending, &error)) << error.toStdString();
    EXPECT_TRUE(pending.empty());
    applyAndUndo(ops, [&]() {
        NodePtr second = project()->findNodeById(ids[0]);
        NodePtr third = project()->findNodeById(ids[1]);
        ASSERT_NE(second, nullptr);
        ASSERT_NE(third, nullptr);
        EXPECT_EQ(second->getInput(0), chain[0]);
        EXPECT_EQ(third->getInput(0), second);
        EXPECT_EQ(chain[3]->getInput(0), third);
        EXPECT_TRUE(ProjectMerge::compare(project(), before).nodes.empty());
    });
}

TEST_F(ProjectMergeTest, RestoringANodeWhoseReaderWasRewiredFollowsTheSpliceMode)
{
    std::vector<NodePtr> chain = createChain(3);
    ASSERT_EQ(chain.size(), 3u);
    NodePtr other = createBlur("Other");
    ASSERT_NE(other, nullptr);
    const std::string middleId = chain[1]->getNodeId();
    const Serialization::ProjectSerialization before = snapshot();
    chain[1]->destroyNode(true, false);
    ASSERT_TRUE(chain[2]->replaceInput(other, 0));
    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    const std::vector<std::string> ids(1, middleId);

    std::vector<Serialization::GraphOp> ops;
    std::vector<ProjectMerge::PendingSplice> pending;
    QString error;
    ASSERT_TRUE(ProjectMerge::restoreOperations(project(), summary, ids, ProjectMerge::SpliceMode::eAsk, &ops, &pending, &error)) << error.toStdString();
    ASSERT_EQ(pending.size(), 1u);
    EXPECT_EQ(pending[0].readerId, chain[2]->getNodeId());
    EXPECT_EQ(pending[0].restoredId, middleId);
    EXPECT_EQ(pending[0].sourceId, other->getNodeId());
    EXPECT_FALSE(pending[0].input.empty());
    applyAndUndo(ops, [&]() {
        NodePtr restored = project()->findNodeById(middleId);
        ASSERT_NE(restored, nullptr);
        EXPECT_EQ(restored->getInput(0), chain[0]);
        EXPECT_EQ(chain[2]->getInput(0), other);
    });

    ASSERT_TRUE(ProjectMerge::restoreOperations(project(), summary, ids, ProjectMerge::SpliceMode::eKeepMine, &ops, &pending, &error)) << error.toStdString();
    EXPECT_TRUE(pending.empty());
    applyAndUndo(ops, [&]() {
        ASSERT_NE(project()->findNodeById(middleId), nullptr);
        EXPECT_EQ(chain[2]->getInput(0), other);
    });

    ASSERT_TRUE(ProjectMerge::restoreOperations(project(), summary, ids, ProjectMerge::SpliceMode::eEverywhere, &ops, &pending, &error)) << error.toStdString();
    EXPECT_TRUE(pending.empty());
    applyAndUndo(ops, [&]() {
        NodePtr restored = project()->findNodeById(middleId);
        ASSERT_NE(restored, nullptr);
        EXPECT_EQ(chain[2]->getInput(0), restored);
    });
}

TEST_F(ProjectMergeTest, ARestoredNodeWhoseNameIsTakenGetsAFreshName)
{
    std::vector<NodePtr> chain = createChain(2);
    ASSERT_EQ(chain.size(), 2u);
    const std::string deletedId = chain[1]->getNodeId();
    const Serialization::ProjectSerialization before = snapshot();
    chain[1]->destroyNode(true, false);
    NodePtr newcomer = createBlur("Blur2");
    ASSERT_NE(newcomer, nullptr);
    ASSERT_EQ(newcomer->getScriptName(), "Blur2");

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    std::vector<Serialization::GraphOp> ops;
    std::vector<ProjectMerge::PendingSplice> pending;
    QString error;
    ASSERT_TRUE(ProjectMerge::restoreOperations(project(), summary, std::vector<std::string>(1, deletedId), ProjectMerge::SpliceMode::eAsk, &ops, &pending, &error)) << error.toStdString();
    applyAndUndo(ops, [&]() {
        NodePtr restored = project()->findNodeById(deletedId);
        ASSERT_NE(restored, nullptr);
        EXPECT_EQ(restored->getScriptName(), "Blur3");
        EXPECT_EQ(restored->getInput(0), chain[0]);
        EXPECT_EQ(newcomer->getScriptName(), "Blur2");
    });
}

TEST_F(ProjectMergeTest, RestoringADeletedGroupBringsBackWhatItHeld)
{
    NodePtr group = createIn(PLUGINID_NATRON_GROUP, project(), "Look");
    ASSERT_NE(group, nullptr);
    NodeGroupPtr collection = std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance());
    ASSERT_NE(collection, nullptr);
    NodePtr inner = createIn(PLUGINID_NATRON_BLUR, collection, "Inner1");
    ASSERT_NE(inner, nullptr);
    const std::string groupId = group->getNodeId();
    const std::string innerId = inner->getNodeId();
    const Serialization::ProjectSerialization before = snapshot();
    group->destroyNode(true, false);

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    std::vector<Serialization::GraphOp> ops;
    std::vector<ProjectMerge::PendingSplice> pending;
    QString error;
    ASSERT_TRUE(ProjectMerge::restoreOperations(project(), summary, std::vector<std::string>(1, groupId), ProjectMerge::SpliceMode::eAsk, &ops, &pending, &error)) << error.toStdString();
    applyAndUndo(ops, [&]() {
        ASSERT_NE(project()->findNodeById(groupId), nullptr);
        ASSERT_NE(project()->findNodeById(innerId), nullptr);
        EXPECT_NE(nodeNamed("Look.Inner1"), nullptr);
        EXPECT_TRUE(ProjectMerge::compare(project(), before).nodes.empty());
    });
}

TEST_F(ProjectMergeTest, RevertingAChangedNodeGivesItTheOtherVersionsKnobsAndInputs)
{
    std::vector<NodePtr> chain = createChain(2);
    ASSERT_EQ(chain.size(), 2u);
    const Serialization::ProjectSerialization before = snapshot();
    setSize(chain[1], 5.);
    chain[1]->disconnectInput(0);

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    const std::string id = chain[1]->getNodeId();
    ASSERT_NE(summary.find(id), nullptr);
    applyAndUndo(ProjectMerge::revertOperations(project(), summary, std::vector<std::string>(1, id)), [&]() {
        EXPECT_DOUBLE_EQ(blurSize(chain[1])->getValue(0), blurSize(chain[0])->getValue(0));
        EXPECT_EQ(chain[1]->getInput(0), chain[0]);
        EXPECT_EQ(ProjectMerge::compare(project(), before).find(id), nullptr);
    });
}

TEST_F(ProjectMergeTest, RevertingARenameGivesTheNodeItsOtherNameBack)
{
    std::vector<NodePtr> chain = createChain(3);
    ASSERT_EQ(chain.size(), 3u);
    const Serialization::ProjectSerialization before = snapshot();
    chain[1]->setScriptName("Soft");

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    const std::string id = chain[1]->getNodeId();
    const ProjectMerge::NodeChange* change = summary.find(id);
    ASSERT_NE(change, nullptr);
    EXPECT_TRUE(change->renamed);
    applyAndUndo(ProjectMerge::revertOperations(project(), summary, std::vector<std::string>(1, id)), [&]() {
        EXPECT_EQ(chain[1]->getScriptName(), "Blur2");
        EXPECT_EQ(chain[2]->getInput(0), chain[1]);
        EXPECT_TRUE(ProjectMerge::compare(project(), before).nodes.empty());
    });
}

TEST_F(ProjectMergeTest, RevertingARotoEditPutsTheShapeBack)
{
    NodePtr roto = createIn(PLUGINID_NATRON_ROTO, project(), "Roto1");
    ASSERT_NE(roto, nullptr);
    RotoContextPtr context = roto->getRotoContext();
    ASSERT_NE(context, nullptr);
    BezierPtr shape = context->makeBezier(10., 10., "Bezier", 1., false);
    ASSERT_NE(shape, nullptr);
    shape->addControlPoint(90., 10., 1.);
    shape->addControlPoint(90., 90., 1.);
    shape->setCurveFinished(true);
    const Serialization::ProjectSerialization before = snapshot();
    shape->movePointByIndex(0, 1., 15., 0.);

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    const std::string id = roto->getNodeId();
    const ProjectMerge::NodeChange* change = summary.find(id);
    ASSERT_NE(change, nullptr);
    EXPECT_TRUE(change->roto);
    applyAndUndo(ProjectMerge::revertOperations(project(), summary, std::vector<std::string>(1, id)), [&]() {
        EXPECT_EQ(ProjectMerge::compare(project(), before).find(id), nullptr);
    });
}

TEST_F(ProjectMergeTest, TakingOneKnobLeavesTheNodesOtherChanges)
{
    std::vector<NodePtr> chain = createChain(2);
    ASSERT_EQ(chain.size(), 2u);
    const Serialization::ProjectSerialization before = snapshot();
    setSize(chain[1], 5.);
    chain[1]->disconnectInput(0);

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    const std::string id = chain[1]->getNodeId();
    std::vector<Serialization::GraphOp> ops;
    EXPECT_FALSE(ProjectMerge::takeKnobOperations(project(), summary, id, "noSuchKnob", &ops));
    ASSERT_TRUE(ProjectMerge::takeKnobOperations(project(), summary, id, kBlurParamSize, &ops));
    applyAndUndo(ops, [&]() {
        EXPECT_DOUBLE_EQ(blurSize(chain[1])->getValue(0), blurSize(chain[0])->getValue(0));
        EXPECT_EQ(chain[1]->getInput(0), nullptr);
        const ProjectMerge::NodeChange* change = ProjectMerge::compare(project(), before).find(id);
        ASSERT_NE(change, nullptr);
        EXPECT_TRUE(change->knobs.empty());
        EXPECT_EQ(change->inputs.size(), 1u);
    });
}

TEST_F(ProjectMergeTest, RemovingAnAddedNodeReconnectsItsReaders)
{
    std::vector<NodePtr> chain = createChain(2);
    ASSERT_EQ(chain.size(), 2u);
    const Serialization::ProjectSerialization before = snapshot();
    NodePtr extra = createBlur("Extra");
    ASSERT_NE(extra, nullptr);
    ASSERT_TRUE(NodeCollection::connectNodes(0, chain[0], extra, false));
    ASSERT_TRUE(chain[1]->replaceInput(extra, 0));

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    const std::string id = extra->getNodeId();
    extra.reset();
    applyAndUndo(ProjectMerge::removeAddedOperations(project(), summary, std::vector<std::string>(1, id)), [&]() {
        EXPECT_EQ(project()->findNodeById(id), nullptr);
        EXPECT_EQ(chain[1]->getInput(0), chain[0]);
        EXPECT_TRUE(ProjectMerge::compare(project(), before).nodes.empty());
    });
}

TEST_F(ProjectMergeTest, RestoringATemplateNodeInTwoImportsGivesEachAFreshIdAndItsOrigin)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    QString error;
    ASSERT_EQ(project()->importTemplate(v1, NodeCollectionPtr(), &error).size(), 2u) << error.toStdString();
    ASSERT_EQ(project()->importTemplate(v1, NodeCollectionPtr(), &error).size(), 2u) << error.toStdString();
    ASSERT_EQ(project()->getTemplateImports().size(), 2u);
    std::vector<std::string> keys;
    for (const Serialization::TemplateImportSerialization& entry : project()->getTemplateImports()) {
        keys.push_back(entry.key);
    }
    ASSERT_NE(keys[0], keys[1]);
    NodePtr first = nodeNamed("Blur1");
    ASSERT_NE(first, nullptr);
    const std::string templateNode = first->getOriginNode();
    ASSERT_FALSE(templateNode.empty());
    first.reset();

    const auto fromImport = [&](const std::string& key) {
        NodesList found;
        for (const NodePtr& node : project()->getNodes()) {
            if ((node->getOriginTemplate() == key) && (node->getOriginNode() == templateNode)) {
                found.push_back(node);
            }
        }

        return found;
    };
    std::vector<std::string> deletedIds;
    for (const std::string& key : keys) {
        const NodesList members = fromImport(key);
        ASSERT_EQ(members.size(), 1u);
        deletedIds.push_back(members.front()->getNodeId());
        members.front()->destroyNode(true, false);
    }

    for (std::size_t i = 0; i < keys.size(); ++i) {
        ProjectMerge::ChangeSummary summary;
        ASSERT_TRUE(ProjectMerge::compareWithTemplateBase(project(), keys[i], &summary, &error)) << error.toStdString();
        const ProjectMerge::NodeChange* removed = summary.find(templateNode);
        ASSERT_NE(removed, nullptr);
        EXPECT_EQ(removed->kind, ProjectMerge::NodeChange::eRemoved);
        std::vector<Serialization::GraphOp> ops;
        std::vector<ProjectMerge::PendingSplice> pending;
        ASSERT_TRUE(ProjectMerge::restoreOperations(project(), summary, std::vector<std::string>(1, templateNode), ProjectMerge::SpliceMode::eAsk, &ops, &pending, &error)) << error.toStdString();
        bool restoredAll = false;
        for (const Serialization::OpResult& result : ProjectMerge::applyAllOrNothing(project(), ops, &restoredAll)) {
            EXPECT_TRUE(result.applied()) << result.message;
        }
        const NodesList restored = fromImport(keys[i]);
        ASSERT_EQ(restored.size(), 1u);
        const std::string restoredId = restored.front()->getNodeId();
        EXPECT_NE(restoredId, templateNode);
        EXPECT_NE(restoredId, deletedIds[0]);
        EXPECT_NE(restoredId, deletedIds[1]);
    }
    EXPECT_NE(fromImport(keys[0]).front()->getNodeId(), fromImport(keys[1]).front()->getNodeId());
    // Each import's two members and its template node.
    ASSERT_EQ(project()->getNodes().size(), 6u);

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), keys[0], v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    const NodesList updated = fromImport(keys[0]);
    ASSERT_EQ(updated.size(), 1u);
    EXPECT_DOUBLE_EQ(blurSize(updated.front())->getValue(0), 4.);
    EXPECT_EQ(project()->getNodes().size(), 6u);
}

TEST_F(ProjectMergeTest, RecomparingATemplateComparisonAfterAPickAndItsUndoKeepsTheCounts)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    importShot(v1);
    NodePtr blur1 = nodeNamed("Blur1");
    ASSERT_NE(blur1, nullptr);
    const double baseSize = blurSize(blur1)->getValue(0);
    setSize(blur1, baseSize + 7.);
    NodePtr blur2 = nodeNamed("Blur2");
    ASSERT_NE(blur2, nullptr);
    blur2->destroyNode(true, false);
    blur2.reset();
    ASSERT_NE(createBlur("Outsider"), nullptr);

    const auto kinds = [](const ProjectMerge::ChangeSummary& summary) {
        std::multiset<std::pair<std::string, int>> listed;
        for (const ProjectMerge::NodeChange& change : summary.nodes) {
            listed.insert(std::make_pair(change.nodeId, static_cast<int>(change.kind)));
        }

        return listed;
    };
    const ProjectMerge::ChangeSummary summary = compareWithBase();
    ASSERT_FALSE(summary.templateKey.empty());
    ASSERT_FALSE(summary.nodes.empty());
    const ProjectMerge::NodeChange* changed = summary.find(blur1->getNodeId());
    ASSERT_NE(changed, nullptr);
    EXPECT_EQ(changed->kind, ProjectMerge::NodeChange::eChanged);
    EXPECT_EQ(kinds(ProjectMerge::recompare(project(), summary)), kinds(summary));

    std::vector<Serialization::GraphOp> ops;
    ASSERT_TRUE(ProjectMerge::takeKnobOperations(project(), summary, changed->nodeId, kBlurParamSize, &ops));
    applyAndUndo(ops, [&]() {
        EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(0), baseSize);
        const ProjectMerge::ChangeSummary picked = ProjectMerge::recompare(project(), summary);
        EXPECT_EQ(picked.source, summary.source);
        EXPECT_EQ(picked.templateKey, summary.templateKey);
        EXPECT_EQ(picked.nodes.size(), summary.nodes.size() - 1);
    });
    const ProjectMerge::ChangeSummary undone = ProjectMerge::recompare(project(), summary);
    EXPECT_EQ(undone.source, summary.source);
    EXPECT_EQ(kinds(undone), kinds(summary));
    EXPECT_EQ(kinds(undone), kinds(compareWithBase()));
}

TEST_F(ProjectMergeTest, RemovingAnAddedMergeBridgesItsReaderAsDeletingItDoes)
{
    NodePtr b = createBlur("B");
    NodePtr a = createBlur("A");
    NodePtr reader = createBlur("Reader");
    ASSERT_NE(b, nullptr);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(reader, nullptr);
    const Serialization::ProjectSerialization before = snapshot();
    // One connected input, then two: the readers follow the graph's delete each time.
    for (int connected = 1; connected <= 2; ++connected) {
        NodePtr merge = createIn(PLUGINID_NATRON_NATIVE_MERGE, project(), "Merge" + std::to_string(connected));
        ASSERT_NE(merge, nullptr);
        ASSERT_GE(merge->getNInputs(), 2);
        ASSERT_TRUE(merge->connectInput(b, 0));
        if (connected == 2) {
            ASSERT_TRUE(merge->connectInput(a, 1));
        }
        ASSERT_TRUE(reader->replaceInput(merge, 0));
        const int bridged = merge->getInputReconnectedOnDelete();
        const NodePtr expected = (bridged == -1) ? NodePtr() : merge->getInput(bridged);
        if (connected == 1) {
            EXPECT_EQ(expected, b);
        }

        const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
        const std::string id = merge->getNodeId();
        merge.reset();
        applyAndUndo(ProjectMerge::removeAddedOperations(project(), summary, std::vector<std::string>(1, id)), [&]() {
            EXPECT_EQ(project()->findNodeById(id), nullptr);
            EXPECT_EQ(reader->getInput(0), expected);
        });

        NodePtr restored = project()->findNodeById(id);
        ASSERT_NE(restored, nullptr);
        ASSERT_EQ(reader->getInput(0), restored);
        // As the graph's Delete does; destroyNode() drops autoReconnect when it can tear down at once.
        restored->deactivate(NodesList(), true, true, true, false);
        restored->destroyNode(true, false);
        restored.reset();
        EXPECT_EQ(reader->getInput(0), expected);
    }
}

TEST_F(ProjectMergeTest, AMovedNodeIsNoChange)
{
    std::vector<NodePtr> chain = createChain(3);
    ASSERT_EQ(chain.size(), 3u);
    const Serialization::ProjectSerialization before = snapshot();
    chain[1]->setPosition(300., 100.);

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    EXPECT_TRUE(summary.nodes.empty());
}

TEST_F(ProjectMergeTest, PendingSplicesBecomeSpliceChoicesThatReplaceEarlierOnes)
{
    std::vector<NodePtr> chain = createChain(2);
    ASSERT_EQ(chain.size(), 2u);
    const ProjectMerge::PendingSplice splice { chain[1]->getNodeId(), "Source", "restored-id", chain[0]->getNodeId() };
    ProjectMerge::addSpliceChoices(project(), std::vector<ProjectMerge::PendingSplice>(1, splice));
    ProjectMerge::addSpliceChoices(project(), std::vector<ProjectMerge::PendingSplice>(1, splice));
    const std::vector<Serialization::MergeConflict> conflicts = project()->getMergeConflicts();
    ASSERT_EQ(conflicts.size(), 1u);
    const Serialization::MergeConflict& conflict = conflicts[0];
    EXPECT_EQ(conflict.kind, Serialization::MergeConflictKind::eSpliceChoice);
    EXPECT_EQ(conflict.nodeId, splice.readerId);
    EXPECT_EQ(conflict.input, splice.input);
    ASSERT_EQ(conflict.mine.connections.size(), 1u);
    EXPECT_EQ(conflict.mine.connections[0].sourceId, splice.sourceId);
    ASSERT_EQ(conflict.theirs.connections.size(), 1u);
    EXPECT_EQ(conflict.theirs.connections[0].sourceId, splice.restoredId);
    project()->setMergeConflicts(std::vector<Serialization::MergeConflict>());
}

TEST_F(ProjectMergeTest, PublishedVersionsAreListedNewestFirstWithDateAndAuthor)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr first = createBlur("Blur1");
    NodePtr second = createBlur("Blur2");
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_TRUE(NodeCollection::connectNodes(0, first, second, false));
    TemplateEdit edit;
    ASSERT_TRUE(project()->defineTemplate({ first, second }, "tpl", NodeCollectionPtr(), &edit)) << edit.error.toStdString();
    Serialization::TemplateImportSerialization defined = project()->getTemplateImports().front();
    defined.publishDir = dir.path().toStdString();
    project()->setTemplateImport(defined);
    QString error;
    ASSERT_TRUE(project()->publishTemplate(edit.key, &error)) << error.toStdString();
    const QString v1 = QString::fromStdString(project()->getTemplateImports().front().path);
    setSize(first, 4.);
    ASSERT_TRUE(project()->publishTemplate(edit.key, &error)) << error.toStdString();
    const QString v2 = QString::fromStdString(project()->getTemplateImports().front().path);

    const std::vector<ProjectMerge::TemplateVersion> versions = ProjectMerge::listTemplateVersions(dir.path(), defined.templateId);
    ASSERT_EQ(versions.size(), 2u);
    EXPECT_EQ(versions[0].version, 2);
    EXPECT_EQ(versions[1].version, 1);
    EXPECT_EQ(QFileInfo(versions[0].path).canonicalFilePath(), QFileInfo(v2).canonicalFilePath());
    EXPECT_EQ(QFileInfo(versions[1].path).canonicalFilePath(), QFileInfo(v1).canonicalFilePath());
    for (const ProjectMerge::TemplateVersion& version : versions) {
        EXPECT_FALSE(version.date.empty());
        EXPECT_EQ(version.author, Project::sessionAuthorName());
    }
    EXPECT_TRUE(ProjectMerge::listTemplateVersions(dir.path(), "no_such_template").empty());
}

TEST_F(ProjectMergeTest, APreviewShowsWhatTheUpdateChangesWithoutChangingTheGraph)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    importShot(v1);
    const Serialization::TemplateImportSerialization imported = project()->getTemplateImports().front();
    NodePtr blur1 = nodeNamed("Blur1");
    const double sizeBefore = blurSize(blur1)->getValue(0);
    ASSERT_NE(sizeBefore, 4.);
    const Serialization::ProjectSerialization before = state();

    const ProjectMerge::UpdatePreview preview = ProjectMerge::previewUpdate(project(), imported.key, v2);
    ASSERT_EQ(preview.status, ProjectMerge::UpdateStatus::eUpdated) << preview.error.toStdString();
    EXPECT_TRUE(preview.conflicts.empty());
    EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
    EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(0), sizeBefore);
    EXPECT_EQ(project()->getTemplateImports().front().path, imported.path);
    EXPECT_EQ(project()->getTemplateImports().front().contentHash, imported.contentHash);
    EXPECT_NE(preview.summary.source, nullptr);
    const ProjectMerge::NodeChange* changed = preview.summary.find(blur1->getNodeId());
    ASSERT_NE(changed, nullptr);
    EXPECT_EQ(changed->kind, ProjectMerge::NodeChange::eChanged);
    EXPECT_EQ(changed->knobs, std::vector<std::string>(1, kBlurParamSize));
    EXPECT_EQ(preview.summary.find(nodeNamed("Artist")->getNodeId()), nullptr);

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), imported.key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_DOUBLE_EQ(blurSize(blur1)->getValue(0), 4.);
    EXPECT_EQ(ProjectMerge::previewUpdate(project(), imported.key, v2).status, ProjectMerge::UpdateStatus::eUpToDate);
    EXPECT_EQ(ProjectMerge::previewUpdate(project(), "no_such_key", v2).status, ProjectMerge::UpdateStatus::eError);
}

TEST_F(ProjectMergeTest, AReportMeasuredFromBeforeThePreviewIncludesEditsMadeDuringIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveTemplateVersions(dir, &v1, &v2);
    importShot(v1);
    const Serialization::TemplateImportSerialization imported = project()->getTemplateImports().front();
    Serialization::ProjectSerialization baseline;
    project()->toSerialization(&baseline);

    const ProjectMerge::UpdatePreview preview = ProjectMerge::previewUpdate(project(), imported.key, v2);
    ASSERT_EQ(preview.status, ProjectMerge::UpdateStatus::eUpdated) << preview.error.toStdString();
    NodePtr artist = nodeNamed("Artist");
    ASSERT_NE(artist, nullptr);
    ASSERT_NE(blurSize(artist)->getValue(0), 7.);
    setSize(artist, 7.);

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), imported.key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    const QString report = ProjectMerge::changeReport(ProjectMerge::compare(project(), baseline));
    EXPECT_TRUE(report.contains(QString::fromUtf8("  Artist.%1: ").arg(QString::fromUtf8(kBlurParamSize)))) << report.toStdString();
    EXPECT_TRUE(report.contains(QString::fromUtf8("  Blur1.%1: ").arg(QString::fromUtf8(kBlurParamSize)))) << report.toStdString();
}

TEST_F(ProjectMergeTest, AChangeReportListsNodesKnobsAndConnections)
{
    const ProjectMerge::ChangeSummary nothing;
    const QString empty = ProjectMerge::changeReport(nothing);
    EXPECT_TRUE(empty.contains(QString::fromUtf8("Nodes added:\n  none")));
    EXPECT_TRUE(empty.contains(QString::fromUtf8("Knobs changed:\n  none")));
    EXPECT_TRUE(empty.contains(QString::fromUtf8("Connections changed:\n  none")));

    NodePtr blur1 = createBlur("Blur1");
    NodePtr blur2 = createBlur("Blur2");
    NodePtr blur3 = createBlur("Blur3");
    ASSERT_NE(blur1, nullptr);
    ASSERT_NE(blur2, nullptr);
    ASSERT_NE(blur3, nullptr);
    ASSERT_TRUE(NodeCollection::connectNodes(0, blur1, blur3, false));
    Serialization::ProjectSerialization before;
    project()->toSerialization(&before);

    setSize(blur1, 5.);
    blur2->destroyNode(true, false);
    blur2.reset();
    ASSERT_EQ(blur3->disconnectInput(0), 0);
    ASSERT_NE(createBlur("Extra"), nullptr);

    const QString report = ProjectMerge::changeReport(ProjectMerge::compare(project(), before));
    const QStringList lines = report.split(QLatin1Char('\n'));
    const int added = lines.indexOf(QString::fromUtf8("Nodes added:"));
    const int removed = lines.indexOf(QString::fromUtf8("Nodes removed:"));
    const int knobs = lines.indexOf(QString::fromUtf8("Knobs changed:"));
    const int connections = lines.indexOf(QString::fromUtf8("Connections changed:"));
    ASSERT_GE(added, 0) << report.toStdString();
    ASSERT_GE(removed, 0) << report.toStdString();
    ASSERT_GE(knobs, 0) << report.toStdString();
    ASSERT_GE(connections, 0) << report.toStdString();
    EXPECT_TRUE(lines.value(added + 1).startsWith(QString::fromUtf8("  Extra ("))) << report.toStdString();
    EXPECT_TRUE(lines.value(removed + 1).startsWith(QString::fromUtf8("  Blur2 ("))) << report.toStdString();
    const QString knobLine = lines.value(knobs + 1);
    EXPECT_TRUE(knobLine.startsWith(QString::fromUtf8("  Blur1.%1: ").arg(QString::fromUtf8(kBlurParamSize)))) << report.toStdString();
    EXPECT_TRUE(knobLine.endsWith(QString::fromUtf8("5")) || knobLine.contains(QString::fromUtf8("5,"))) << report.toStdString();
    const QString connectionLine = lines.value(connections + 1);
    EXPECT_TRUE(connectionLine.startsWith(QString::fromUtf8("  Blur3 input "))) << report.toStdString();
    EXPECT_TRUE(connectionLine.endsWith(QString::fromUtf8("Blur1 \xe2\x86\x92 unconnected"))) << report.toStdString();
}

TEST_F(ProjectMergeTest, ALiveRotoShapeMatchesTheFileItWasSavedTo)
{
    NodePtr roto = createIn(PLUGINID_NATRON_ROTO, project(), "Roto1");
    ASSERT_NE(roto, nullptr);
    RotoContextPtr context = roto->getRotoContext();
    ASSERT_NE(context, nullptr);
    BezierPtr shape = context->makeBezier(10., 10., "Bezier", 1., false);
    ASSERT_NE(shape, nullptr);
    shape->addControlPoint(90., 10., 1.);
    shape->addControlPoint(90., 90., 1.);
    shape->setCurveFinished(true);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString path;
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("roto.ntpz"), &path));

    ProjectMerge::ChangeSummary saved;
    EXPECT_EQ(changeAgainstFile(path, roto, &saved), nullptr);
    context->select(shape, RotoItem::eSelectionReasonOverlayInteract);
    ProjectMerge::ChangeSummary selected;
    EXPECT_EQ(changeAgainstFile(path, roto, &selected), nullptr);
    context->clearSelection(RotoItem::eSelectionReasonOverlayInteract);
    ProjectMerge::ChangeSummary deselected;
    EXPECT_EQ(changeAgainstFile(path, roto, &deselected), nullptr);

    shape->movePointByIndex(0, 1., 15., 0.);
    ProjectMerge::ChangeSummary moved;
    const ProjectMerge::NodeChange* change = changeAgainstFile(path, roto, &moved);
    ASSERT_NE(change, nullptr);
    EXPECT_TRUE(change->roto);
}

TEST_F(ProjectMergeTest, AnImportedRotoShapeIsNoChange)
{
    NodePtr roto = createIn(PLUGINID_NATRON_ROTO, project(), "Roto1");
    ASSERT_NE(roto, nullptr);
    RotoContextPtr context = roto->getRotoContext();
    ASSERT_NE(context, nullptr);
    BezierPtr shape = context->makeBezier(10., 10., "Bezier", 1., false);
    ASSERT_NE(shape, nullptr);
    shape->addControlPoint(90., 10., 1.);
    shape->addControlPoint(90., 90., 1.);
    shape->setCurveFinished(true);
    defineTemplate({ roto });
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString path;
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl.ntpz"), &path));
    roto.reset();
    shape.reset();
    context.reset();
    project()->reset(false, true);
    QString error;
    ASSERT_EQ(project()->importTemplate(path, NodeCollectionPtr(), &error).size(), 1u) << error.toStdString();

    const ProjectMerge::ChangeSummary summary = compareWithBase();
    for (const ProjectMerge::NodeChange& change : summary.nodes) {
        ADD_FAILURE() << change.scriptName << " kind " << int(change.kind) << " roto " << change.roto << " knobs " << change.knobs.size();
    }

    QString shot;
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("shot.ntpz"), &shot));
    NodePtr imported = nodeNamed("Roto1");
    ASSERT_NE(imported, nullptr);
    ProjectMerge::ChangeSummary saved;
    EXPECT_EQ(changeAgainstFile(shot, imported, &saved), nullptr);
}

TEST_F(ProjectMergeTest, ALiveRotoPaintStrokeMatchesTheFileItWasSavedTo)
{
    NodePtr rotoPaint = createIn(PLUGINID_NATRON_ROTOPAINT, project(), "RotoPaint1");
    ASSERT_NE(rotoPaint, nullptr);
    RotoContextPtr context = rotoPaint->getRotoContext();
    ASSERT_NE(context, nullptr);
    RotoLayerPtr layer = context->getOrCreateBaseLayer();
    ASSERT_NE(layer, nullptr);
    RotoStrokeItemPtr stroke(new RotoStrokeItem(eRotoStrokeTypeSolid, context, "stroke", RotoLayerPtr()));
    stroke->createNodes();
    context->addItem(layer, 0, stroke, RotoItem::eSelectionReasonOther);
    for (int i = 0; i < 20; ++i) {
        stroke->appendPoint(i == 0, RotoPoint(10. + i, 10. + 2 * i, 1., i));
    }
    stroke->setStrokeFinished();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString path;
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("paint.ntpz"), &path));

    ProjectMerge::ChangeSummary saved;
    EXPECT_EQ(changeAgainstFile(path, rotoPaint, &saved), nullptr);
    context->select(stroke, RotoItem::eSelectionReasonOverlayInteract);
    ProjectMerge::ChangeSummary selected;
    EXPECT_EQ(changeAgainstFile(path, rotoPaint, &selected), nullptr);
    context->clearSelection(RotoItem::eSelectionReasonOverlayInteract);
    ProjectMerge::ChangeSummary deselected;
    EXPECT_EQ(changeAgainstFile(path, rotoPaint, &deselected), nullptr);

    KnobDoublePtr opacity = stroke->getOpacityKnob();
    ASSERT_NE(opacity, nullptr);
    opacity->setValue(0.25, ViewSpec::all(), 0);
    ProjectMerge::ChangeSummary edited;
    const ProjectMerge::NodeChange* change = changeAgainstFile(path, rotoPaint, &edited);
    ASSERT_NE(change, nullptr);
    EXPECT_TRUE(change->roto);
}

// Sets the item knobs an artist sets on a shape or stroke: an animated opacity, a feather, a
// single-frame lifetime and a colour.
static void
setItemKnobs(const RotoDrawableItemPtr& item)
{
    KnobDoublePtr opacity = item->getOpacityKnob();
    ASSERT_NE(opacity, nullptr);
    opacity->setValueAtTime(1., 0.5, ViewSpec::all(), 0);
    opacity->setValueAtTime(10., 0.8, ViewSpec::all(), 0);
    KnobDoublePtr feather = item->getFeatherKnob();
    ASSERT_NE(feather, nullptr);
    feather->setValue(7.5, ViewSpec::all(), 0);
    KnobChoicePtr lifeTime = std::dynamic_pointer_cast<KnobChoice>(item->getKnobByName(kRotoDrawableItemLifeTimeParam));
    ASSERT_NE(lifeTime, nullptr);
    lifeTime->setValue(int(eRotoPaintItemLifeTimeTypeSingle));
    KnobIntPtr lifeTimeFrame = item->getLifeTimeFrameKnob();
    ASSERT_NE(lifeTimeFrame, nullptr);
    lifeTimeFrame->setValue(4, ViewSpec::all(), 0);
    KnobColorPtr color = item->getColorKnob();
    ASSERT_NE(color, nullptr);
    color->setValue(0.2, ViewSpec::all(), 0);
    color->setValue(0.4, ViewSpec::all(), 1);
    color->setValue(0.6, ViewSpec::all(), 2);
}

// Roto1 holds a bezier keyed at frames 1 and 10 in a layer of its own, RotoPaint1 a paint stroke in
// a layer, both with their item knobs set, and Blur1 sits beside them. Writes them as tpl.ntpz,
// then as tpl_v2.ntpz with Blur1's size changed, and as tpl_v3.ntpz with the bezier's feather
// changed too, and resets the project.
static void
saveRotoTemplate(const AppInstancePtr& app,
                 const QTemporaryDir& dir,
                 QString* v1,
                 QString* v2,
                 QString* v3)
{
    ProjectPtr project = app->getProject();
    CreateNodeArgs rotoArgs(PLUGINID_NATRON_ROTO, project);
    rotoArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    rotoArgs.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, "Roto1");
    NodePtr roto = app->createNode(rotoArgs);
    ASSERT_NE(roto, nullptr);
    RotoContextPtr rotoContext = roto->getRotoContext();
    ASSERT_NE(rotoContext, nullptr);
    RotoLayerPtr shapes = rotoContext->addLayer();
    ASSERT_NE(shapes, nullptr);
    BezierPtr shape = rotoContext->makeBezier(10., 10., "Bezier", 1., false);
    ASSERT_NE(shape, nullptr);
    shape->addControlPoint(90., 10., 1.);
    shape->addControlPoint(90., 90., 1.);
    shape->setCurveFinished(true);
    shape->setKeyframe(10.);
    shape->movePointByIndex(0, 10., 15., 5.);
    setItemKnobs(shape);
    ASSERT_EQ(shape->getParentLayer(), shapes);

    CreateNodeArgs paintArgs(PLUGINID_NATRON_ROTOPAINT, project);
    paintArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    paintArgs.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, "RotoPaint1");
    NodePtr rotoPaint = app->createNode(paintArgs);
    ASSERT_NE(rotoPaint, nullptr);
    RotoContextPtr paintContext = rotoPaint->getRotoContext();
    ASSERT_NE(paintContext, nullptr);
    RotoLayerPtr strokes = paintContext->addLayer();
    ASSERT_NE(strokes, nullptr);
    RotoStrokeItemPtr stroke(new RotoStrokeItem(eRotoStrokeTypeSolid, paintContext, "stroke", RotoLayerPtr()));
    stroke->createNodes();
    paintContext->addItem(strokes, 0, stroke, RotoItem::eSelectionReasonOther);
    for (int i = 0; i < 20; ++i) {
        stroke->appendPoint(i == 0, RotoPoint(10. + i, 10. + 2 * i, 1., i));
    }
    stroke->setStrokeFinished();
    setItemKnobs(stroke);
    // A wider brush grows the stroke's bounding box, so a centre worked out again on load would
    // differ from the one saved.
    KnobDoublePtr brushSize = stroke->getBrushSizeKnob();
    ASSERT_NE(brushSize, nullptr);
    brushSize->setValue(40., ViewSpec::all(), 0);

    CreateNodeArgs blurArgs(PLUGINID_NATRON_BLUR, project);
    blurArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    blurArgs.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, "Blur1");
    NodePtr blur = app->createNode(blurArgs);
    ASSERT_NE(blur, nullptr);

    TemplateEdit edit;
    ASSERT_TRUE(project->defineTemplate({ roto, rotoPaint, blur }, "tpl", NodeCollectionPtr(), &edit)) << edit.error.toStdString();
    ASSERT_TRUE(project->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl.ntpz"), v1));
    KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(blur->getKnobByName(kBlurParamSize));
    ASSERT_NE(size, nullptr);
    size->setValue(4., ViewSpec::all(), 0);
    size->setValue(4., ViewSpec::all(), 1);
    ASSERT_TRUE(project->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl_v2.ntpz"), v2));
    shape->getFeatherKnob()->setValue(12., ViewSpec::all(), 0);
    ASSERT_TRUE(project->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl_v3.ntpz"), v3));
    shape.reset();
    stroke.reset();
    project->reset(false, true);
}

// An imported Roto and RotoPaint the artist has not touched are no change against their base and
// no local edit in an update, and stay so once the shot is saved and opened again.
TEST_F(ProjectMergeTest, UntouchedRotoAndRotoPaintItemsAreNoChangeThroughImportAndReopen)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    QString v3;
    saveRotoTemplate(getApp(), dir, &v1, &v2, &v3);
    if (HasFatalFailure()) {
        return;
    }
    QString error;
    ASSERT_EQ(project()->importTemplate(v1, NodeCollectionPtr(), &error).size(), 3u) << error.toStdString();
    ASSERT_EQ(project()->getTemplateImports().size(), 1u);

    const auto expectUntouched = [&](const char* when) {
        SCOPED_TRACE(when);
        NodePtr roto = nodeNamed("Roto1");
        NodePtr rotoPaint = nodeNamed("RotoPaint1");
        ASSERT_NE(roto, nullptr);
        ASSERT_NE(rotoPaint, nullptr);
        const std::string key = project()->getTemplateImports().front().key;
        const ProjectMerge::ChangeSummary summary = compareWithBase();
        for (const ProjectMerge::NodeChange& change : summary.nodes) {
            ADD_FAILURE() << change.scriptName << " differs from the template base (roto " << change.roto << ")";
        }

        const ProjectMerge::UpdatePreview same = ProjectMerge::previewUpdate(project(), key, v1);
        EXPECT_EQ(same.status, ProjectMerge::UpdateStatus::eUpToDate) << same.error.toStdString();
        EXPECT_TRUE(same.conflicts.empty());

        const ProjectMerge::UpdatePreview other = ProjectMerge::previewUpdate(project(), key, v2);
        ASSERT_EQ(other.status, ProjectMerge::UpdateStatus::eUpdated) << other.error.toStdString();
        EXPECT_TRUE(other.conflicts.empty());
        EXPECT_EQ(other.summary.find(roto->getNodeId()), nullptr);
        EXPECT_EQ(other.summary.find(rotoPaint->getNodeId()), nullptr);
        EXPECT_EQ(other.summary.findKept(roto->getNodeId()), nullptr);
        EXPECT_EQ(other.summary.findKept(rotoPaint->getNodeId()), nullptr);

        const ProjectMerge::UpdatePreview feathered = ProjectMerge::previewUpdate(project(), key, v3);
        ASSERT_EQ(feathered.status, ProjectMerge::UpdateStatus::eUpdated) << feathered.error.toStdString();
        for (const Serialization::MergeConflict& conflict : feathered.conflicts) {
            ADD_FAILURE() << "conflict on " << conflict.nodeId << " " << conflict.knob << " " << conflict.item;
        }
        const ProjectMerge::NodeChange* change = feathered.summary.find(roto->getNodeId());
        ASSERT_NE(change, nullptr);
        EXPECT_TRUE(change->roto);
        EXPECT_EQ(feathered.summary.findKept(roto->getNodeId()), nullptr);
        EXPECT_EQ(feathered.summary.findKept(rotoPaint->getNodeId()), nullptr);
    };
    expectUntouched("imported");

    const QString shotDir = dir.path() + QLatin1Char('/');
    const QString shotName = QString::fromUtf8("shot.ntpz");
    ASSERT_TRUE(project()->saveProject(shotDir, shotName, NULL));
    project()->reset(false, true);
    ASSERT_TRUE(project()->loadProject(shotDir, shotName));
    ASSERT_EQ(project()->getTemplateImports().size(), 1u);
    expectUntouched("reopened");
}

// A real edit to an imported shape or stroke still shows against the base, before and after the
// shot is saved and opened again.
TEST_F(ProjectMergeTest, AnEditedImportedRotoItemIsAChange)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    QString v3;
    saveRotoTemplate(getApp(), dir, &v1, &v2, &v3);
    if (HasFatalFailure()) {
        return;
    }
    QString error;
    ASSERT_EQ(project()->importTemplate(v1, NodeCollectionPtr(), &error).size(), 3u) << error.toStdString();

    NodePtr rotoPaint = nodeNamed("RotoPaint1");
    ASSERT_NE(rotoPaint, nullptr);
    RotoContextPtr context = rotoPaint->getRotoContext();
    ASSERT_NE(context, nullptr);
    RotoStrokeItemPtr stroke = std::dynamic_pointer_cast<RotoStrokeItem>(context->getItemByName("stroke"));
    ASSERT_NE(stroke, nullptr);
    stroke->getOpacityKnob()->setValueAtTime(10., 0.1, ViewSpec::all(), 0);
    stroke.reset();

    const std::string id = rotoPaint->getNodeId();
    const auto expectEdited = [&](const char* when) {
        SCOPED_TRACE(when);
        const ProjectMerge::ChangeSummary summary = compareWithBase();
        const ProjectMerge::NodeChange* change = summary.find(id);
        ASSERT_NE(change, nullptr);
        EXPECT_TRUE(change->roto);
        EXPECT_EQ(summary.find(nodeNamed("Roto1")->getNodeId()), nullptr);

        const ProjectMerge::UpdatePreview preview = ProjectMerge::previewUpdate(project(), project()->getTemplateImports().front().key, v2);
        ASSERT_EQ(preview.status, ProjectMerge::UpdateStatus::eUpdated) << preview.error.toStdString();
        EXPECT_TRUE(preview.conflicts.empty());
        const ProjectMerge::NodeChange* kept = preview.summary.findKept(id);
        ASSERT_NE(kept, nullptr);
        EXPECT_TRUE(kept->roto);
    };
    expectEdited("imported");

    const QString shotDir = dir.path() + QLatin1Char('/');
    const QString shotName = QString::fromUtf8("shot.ntpz");
    ASSERT_TRUE(project()->saveProject(shotDir, shotName, NULL));
    rotoPaint.reset();
    context.reset();
    project()->reset(false, true);
    ASSERT_TRUE(project()->loadProject(shotDir, shotName));
    expectEdited("reopened");
}

TEST_F(ProjectMergeTest, ATemplateRenameOntoALocalNodesNameTakesTheNextFreeName)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    const auto rename = [this]() {
        NodePtr first = nodeNamed("Blur1");
        ASSERT_NE(first, nullptr);
        first->setScriptName("Grade2");
    };
    saveChainTemplate(dir, rename, &v1, &v2);
    importChain(v1);
    const std::string key = project()->getTemplateImports().front().key;
    NodePtr imported = nodeNamed("Blur1");
    ASSERT_NE(imported, nullptr);
    const std::string importedId = imported->getNodeId();
    NodePtr local = createBlur("Grade2");
    ASSERT_NE(local, nullptr);
    ASSERT_EQ(local->getScriptName(), "Grade2");

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    NodePtr renamed = project()->findNodeById(importedId);
    ASSERT_NE(renamed, nullptr);
    EXPECT_EQ(local->getScriptName(), "Grade2");
    EXPECT_EQ(renamed->getScriptName(), "Grade3");
    ASSERT_EQ(result.nameClashes.size(), 1u);
    EXPECT_EQ(result.nameClashes.front().nodeId, importedId);
    EXPECT_EQ(result.nameClashes.front().wanted, "Grade2");
    EXPECT_EQ(result.nameClashes.front().given, "Grade3");

    std::set<std::string> scriptNames;
    for (const NodePtr& node : project()->getNodes()) {
        EXPECT_TRUE(scriptNames.insert(node->getScriptName()).second) << node->getScriptName();
    }

    EXPECT_TRUE(ProjectMerge::compare(project(), snapshot()).nodes.empty());
    const ProjectMerge::UpdateResult again = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_TRUE(again.ops.empty());
    EXPECT_TRUE(again.nameClashes.empty());
    EXPECT_EQ(project()->findNodeById(importedId), renamed);
    EXPECT_EQ(renamed->getScriptName(), "Grade3");
}

TEST_F(ProjectMergeTest, ANodeInsertedIntoAnInputLeavesTheInputUnchanged)
{
    NodePtr read = createBlur("Read");
    NodePtr grade = createBlur("Grade");
    NodePtr blur = createBlur("Blur");
    ASSERT_NE(read, nullptr);
    ASSERT_NE(grade, nullptr);
    ASSERT_NE(blur, nullptr);
    ASSERT_TRUE(NodeCollection::connectNodes(0, read, grade, false));
    ASSERT_TRUE(NodeCollection::connectNodes(0, grade, blur, false));
    const Serialization::ProjectSerialization before = snapshot();

    NodePtr grade2 = createBlur("Grade2");
    ASSERT_NE(grade2, nullptr);
    ASSERT_TRUE(NodeCollection::connectNodes(0, grade, grade2, false));
    ASSERT_TRUE(blur->replaceInput(grade2, 0));

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    EXPECT_EQ(summary.find(blur->getNodeId()), nullptr);
    const ProjectMerge::NodeChange* added = summary.find(grade2->getNodeId());
    ASSERT_NE(added, nullptr);
    EXPECT_EQ(added->kind, ProjectMerge::NodeChange::eAdded);
    EXPECT_TRUE(ProjectMerge::changeReport(summary).contains(QString::fromUtf8("Connections changed:\n  none")));
}

TEST_F(ProjectMergeTest, ALongerChainInsertedIntoAnInputLeavesTheInputUnchanged)
{
    std::vector<NodePtr> chain = createChain(2);
    ASSERT_EQ(chain.size(), 2u);
    const Serialization::ProjectSerialization before = snapshot();

    NodePtr upstream = chain[0];
    for (int i = 1; i <= 4; ++i) {
        NodePtr inserted = createBlur("Inserted" + std::to_string(i));
        ASSERT_NE(inserted, nullptr);
        ASSERT_TRUE(NodeCollection::connectNodes(0, upstream, inserted, false));
        upstream = inserted;
    }
    ASSERT_TRUE(chain[1]->replaceInput(upstream, 0));

    const ProjectMerge::ChangeSummary summary = ProjectMerge::compare(project(), before);
    EXPECT_EQ(summary.find(chain[1]->getNodeId()), nullptr);
    EXPECT_EQ(summary.find(chain[0]->getNodeId()), nullptr);
}

TEST_F(ProjectMergeTest, AnInputRewiredAwayFromItsSourceIsChanged)
{
    std::vector<NodePtr> chain = createChain(3);
    ASSERT_EQ(chain.size(), 3u);
    NodePtr other = createBlur("Other");
    ASSERT_NE(other, nullptr);
    const Serialization::ProjectSerialization before = snapshot();

    ASSERT_TRUE(chain[2]->replaceInput(other, 0));
    const ProjectMerge::ChangeSummary elsewhere = ProjectMerge::compare(project(), before);
    const ProjectMerge::NodeChange* rewired = elsewhere.find(chain[2]->getNodeId());
    ASSERT_NE(rewired, nullptr);
    EXPECT_EQ(rewired->inputs.size(), 1u);

    ASSERT_TRUE(chain[2]->replaceInput(chain[0], 0));
    const ProjectMerge::ChangeSummary bypassed = ProjectMerge::compare(project(), before);
    const ProjectMerge::NodeChange* skipped = bypassed.find(chain[2]->getNodeId());
    ASSERT_NE(skipped, nullptr);
    EXPECT_EQ(skipped->inputs.size(), 1u);
}

TEST_F(ProjectMergeTest, NodesTheUpdateAndTheShotBothInsertIntoAChainNeverOverlap)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveInsertTemplate(dir, 2, &v1, &v2);
    importChain(v1);
    insertLocal();

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    const std::vector<std::string> names = { "Blur1", "Insert1", "Insert2", "Local", "Blur2", "Blur3" };
    std::vector<NodePtr> chain;
    for (const std::string& name : names) {
        NodePtr node = nodeNamed(name);
        ASSERT_NE(node, nullptr) << name;
        chain.push_back(node);
    }
    for (std::size_t i = 1; i < chain.size(); ++i) {
        EXPECT_EQ(chain[i]->getInput(0), chain[i - 1]) << names[i];
        EXPECT_GT(yOf(chain[i]), yOf(chain[i - 1]) + 30.) << names[i];
    }
    expectAt(chain[0], 0., 0.);
    expectAt(chain[1], 0., 100.);
    expectNoOverlaps();
}

TEST_F(ProjectMergeTest, MakingRoomShiftsWhatIsDownstreamTogetherAndLeavesNodesToTheSide)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveInsertTemplate(dir, 1, &v1, &v2);
    importChain(v1);
    NodePtr tail = createBlur("Tail");
    NodePtr after = createBlur("After");
    NodePtr side = createBlur("Side");
    ASSERT_NE(tail, nullptr);
    ASSERT_NE(after, nullptr);
    ASSERT_NE(side, nullptr);
    tail->setPosition(0., 300.);
    after->setPosition(0., 400.);
    side->setPosition(300., 150.);
    ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur3"), tail, false));
    ASSERT_TRUE(NodeCollection::connectNodes(0, tail, after, false));

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    expectAt(nodeNamed("Blur1"), 0., 0.);
    expectAt(nodeNamed("Insert1"), 0., 100.);
    expectAt(nodeNamed("Blur2"), 0., 200.);
    expectAt(nodeNamed("Blur3"), 0., 300.);
    expectAt(side, 300., 150.);
    const double pushed = yOf(tail) - 300.;
    EXPECT_GT(pushed, 0.);
    expectAt(tail, 0., 300. + pushed);
    expectAt(after, 0., 400. + pushed);
    expectNoOverlaps();
}

TEST_F(ProjectMergeTest, ABackdropGrowsToHoldTheNodesMakingRoomPushedOutOfIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveInsertTemplate(dir, 1, &v1, &v2);
    importChain(v1);
    NodePtr tail = createBlur("Tail");
    NodePtr after = createBlur("After");
    ASSERT_NE(tail, nullptr);
    ASSERT_NE(after, nullptr);
    tail->setPosition(0., 300.);
    after->setPosition(0., 400.);
    ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur3"), tail, false));
    ASSERT_TRUE(NodeCollection::connectNodes(0, tail, after, false));
    NodePtr backdrop = createIn(PLUGINID_NATRON_BACKDROP, project(), "Backdrop1");
    ASSERT_NE(backdrop, nullptr);
    backdrop->setPosition(-20., 280.);
    backdrop->setSize(120., 70.);
    ASSERT_TRUE(holds(backdrop, tail));
    ASSERT_FALSE(holds(backdrop, after));

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_GT(yOf(tail), 300.);
    expectAt(backdrop, -20., 280.);
    EXPECT_TRUE(holds(backdrop, nodeNamed("Blur3")));
    EXPECT_TRUE(holds(backdrop, tail));
    EXPECT_FALSE(holds(backdrop, after));
    expectNoOverlaps();
}

TEST_F(ProjectMergeTest, UndoingAnUpdateThatMadeRoomPutsEveryNodeBack)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveInsertTemplate(dir, 2, &v1, &v2);
    importChain(v1);
    insertLocal();
    std::map<std::string, std::pair<double, double>> positions;
    for (const NodePtr& node : project()->getNodes()) {
        double x = 0.;
        double y = 0.;
        node->getPosition(&x, &y);
        positions[node->getNodeId()] = std::make_pair(x, y);
    }
    const Serialization::ProjectSerialization before = state();

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_NE(yOf(nodeNamed("Local")), 100.);
    for (const Serialization::OpResult& undone : applyGraphOps(project(), Serialization::diffSnapshots(state(), before))) {
        EXPECT_TRUE(undone.applied()) << undone.message;
    }
    EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
    EXPECT_EQ(nodeNamed("Insert1"), nullptr);
    for (const NodePtr& node : project()->getNodes()) {
        std::map<std::string, std::pair<double, double>>::const_iterator was = positions.find(node->getNodeId());
        ASSERT_TRUE(was != positions.end()) << node->getScriptName();
        expectAt(node, was->second.first, was->second.second);
    }
}

TEST_F(ProjectMergeTest, APreviewShowsTheNodesAnUpdateAddsAndPushesWhereTheUpdatePutsThem)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveInsertTemplate(dir, 2, &v1, &v2);
    importChain(v1);
    insertLocal();
    const std::string key = project()->getTemplateImports().front().key;

    const ProjectMerge::UpdatePreview preview = ProjectMerge::previewUpdate(project(), key, v2);
    ASSERT_EQ(preview.status, ProjectMerge::UpdateStatus::eUpdated) << preview.error.toStdString();
    std::map<std::string, std::pair<double, double>> ghosts;
    for (const ProjectMerge::NodeChange& change : preview.summary.nodes) {
        if (change.kind == ProjectMerge::NodeChange::eRemoved) {
            ghosts[change.scriptName] = std::make_pair(change.placedX, change.placedY);
        }
    }
    EXPECT_EQ(ghosts.size(), 2u);
    const std::string localId = nodeNamed("Local")->getNodeId();
    EXPECT_EQ(preview.summary.find(localId), nullptr);
    const Serialization::NodeSerialization* target = preview.summary.otherNode(localId);
    ASSERT_NE(target, nullptr);
    std::map<std::string, std::pair<double, double>> moves;
    moves[localId] = std::make_pair(target->layout.x, target->layout.y);

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    for (const std::pair<const std::string, std::pair<double, double>>& ghost : ghosts) {
        NodePtr added = nodeNamed(ghost.first);
        ASSERT_NE(added, nullptr) << ghost.first;
        expectAt(added, ghost.second.first, ghost.second.second);
    }
    for (const std::pair<const std::string, std::pair<double, double>>& move : moves) {
        NodePtr moved = project()->findNodeById(move.first);
        ASSERT_NE(moved, nullptr);
        expectAt(moved, move.second.first, move.second.second);
    }
}

TEST_F(ProjectMergeTest, MembersAnUpdatePushedAsideAreNotMovedAgainstTheTemplate)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveInsertTemplate(dir, 1, &v1, &v2);
    importChain(v1);
    NodePtr note = createBlur("Note");
    ASSERT_NE(note, nullptr);
    note->setPosition(0., 190.);
    const std::string key = project()->getTemplateImports().front().key;

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    expectAt(note, 0., 190.);
    EXPECT_GT(yOf(nodeNamed("Blur2")), 210.);
    expectNoOverlaps();
    EXPECT_EQ(project()->getTemplateImports().front().pushed.size(), 2u);

    const ProjectMerge::ChangeSummary summary = compareWithBase();
    for (const char* name : { "Blur1", "Insert1", "Blur2", "Blur3" }) {
        const ProjectMerge::NodeChange* change = summary.find(nodeNamed(name)->getNodeId());
        EXPECT_TRUE(!change || !change->appearance) << name;
    }

    const ProjectMerge::UpdateResult again = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_TRUE(again.ops.empty());
    EXPECT_EQ(project()->getTemplateImports().front().pushed.size(), 2u);
}

namespace {
std::string
valueText(const std::optional<Serialization::KnobValueSerialization>& value)
{
    if (!value) {
        return "none";
    }
    std::ostringstream out;
    if (const bool* b = std::get_if<bool>(&*value)) {
        out << "bool " << *b;
    } else if (const int* i = std::get_if<int>(&*value)) {
        out << "int " << *i;
    } else if (const double* d = std::get_if<double>(&*value)) {
        out << "double " << *d;
    } else if (const std::string* text = std::get_if<std::string>(&*value)) {
        out << "string '" << *text << "'";
    }

    return out.str();
}

// A knob's dimensions with the types of their values, which its saved form does not show.
std::string
knobText(const std::optional<Serialization::KnobSerialization>& knob)
{
    if (!knob) {
        return "absent";
    }
    std::ostringstream out;
    out << "type '" << knob->typeName << "' dimension " << knob->dimension << " secret " << knob->secret;
    for (const Serialization::KnobDimensionSerialization& dimension : knob->dimensions) {
        out << " [value " << valueText(dimension.value) << ", default " << valueText(dimension.defaultValue)
            << ", enabled " << dimension.enabled << ", curve " << dimension.curve.has_value()
            << ", expression '" << dimension.expression << "']";
    }
    if (knob->choiceOptionID) {
        out << " option '" << *knob->choiceOptionID << "'";
    }

    return out.str();
}

// Every kept entry with what makes it one, so a failure names the edit the update kept.
std::string
describeKept(const std::vector<ProjectMerge::NodeChange>& kept)
{
    std::ostringstream out;
    for (const ProjectMerge::NodeChange& change : kept) {
        out << "\n"
            << change.scriptName << " (kind " << int(change.kind) << ")"
            << " renamed=" << change.renamed << " appearance=" << change.appearance
            << " userKnobs=" << change.userKnobs << " roto=" << change.roto << " tracker=" << change.tracker
            << " recreated=" << change.recreated;
        for (const std::string& knob : change.knobs) {
            out << "\n  knob " << knob;
        }
        for (const ProjectMerge::NodeChange::KnobChange& knob : change.knobChanges) {
            out << "\n  knob " << knob.name << " before: " << knobText(knob.before) << "\n    after: " << knobText(knob.after);
        }
        for (const std::string& input : change.inputs) {
            out << "\n  input " << input;
        }
    }

    return out.str();
}
} // anon namespace

TEST_F(ProjectMergeTest, APreviewListsTheLocalEditsTheUpdateKeeps)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveInsertTemplate(dir, 1, &v1, &v2);
    importChain(v1);
    const double original = blurSize(nodeNamed("Blur2"))->getValue(0);
    setSize(nodeNamed("Blur2"), original + 3.);
    const std::string key = project()->getTemplateImports().front().key;

    const ProjectMerge::UpdatePreview preview = ProjectMerge::previewUpdate(project(), key, v2);
    ASSERT_EQ(preview.status, ProjectMerge::UpdateStatus::eUpdated) << preview.error.toStdString();
    const ProjectMerge::NodeChange* kept = preview.summary.findKept(nodeNamed("Blur2")->getNodeId());
    ASSERT_NE(kept, nullptr);
    EXPECT_EQ(kept->kind, ProjectMerge::NodeChange::eChanged);
    EXPECT_EQ(kept->knobs, std::vector<std::string>(1, kBlurParamSize));
    EXPECT_EQ(preview.summary.kept.size(), 1u);
    EXPECT_EQ(preview.summary.findKept(nodeNamed("Blur1")->getNodeId()), nullptr);
    EXPECT_EQ(preview.summary.findKept(nodeNamed("Blur3")->getNodeId()), nullptr);

    const ProjectMerge::ChangeSummary again = ProjectMerge::recompare(project(), preview.summary);
    EXPECT_NE(again.findKept(nodeNamed("Blur2")->getNodeId()), nullptr);

    setSize(nodeNamed("Blur2"), original);
    const ProjectMerge::UpdatePreview plain = ProjectMerge::previewUpdate(project(), key, v2);
    ASSERT_EQ(plain.status, ProjectMerge::UpdateStatus::eUpdated) << plain.error.toStdString();
    Serialization::KnobSerialization live;
    const bool saved = blurSize(nodeNamed("Blur2"))->toSerialization(&live);
    EXPECT_TRUE(plain.summary.kept.empty()) << describeKept(plain.summary.kept) << "\nconflicts: " << plain.conflicts.size()
                                            << "\nlive Blur2 size (saved " << saved << "): " << knobText(live);
}

TEST_F(ProjectMergeTest, APreviewKeepsANodeTheArtistDeletedAndCanRestoreIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveChainTemplate(dir, [this] { setSize(nodeNamed("Blur1"), 4.); }, &v1, &v2);
    importChain(v1);
    NodePtr blur3 = nodeNamed("Blur3");
    ASSERT_NE(blur3, nullptr);
    blur3->destroyNode(true, false);
    blur3.reset();
    const std::string key = project()->getTemplateImports().front().key;

    const ProjectMerge::UpdatePreview preview = ProjectMerge::previewUpdate(project(), key, v2);
    ASSERT_EQ(preview.status, ProjectMerge::UpdateStatus::eUpdated) << preview.error.toStdString();
    std::string deletedId;
    for (const ProjectMerge::NodeChange& change : preview.summary.kept) {
        if ((change.kind == ProjectMerge::NodeChange::eRemoved) && (change.scriptName == "Blur3")) {
            deletedId = change.nodeId;
        }
    }
    ASSERT_FALSE(deletedId.empty()) << describeKept(preview.summary.kept);
    EXPECT_EQ(preview.summary.find(deletedId), nullptr);
    ASSERT_NE(preview.summary.keptNode(deletedId), nullptr);

    const ProjectMerge::ChangeSummary again = ProjectMerge::recompare(project(), preview.summary);
    EXPECT_NE(again.findKept(deletedId), nullptr);

    std::vector<Serialization::GraphOp> ops;
    std::vector<ProjectMerge::PendingSplice> pending;
    QString error;
    ASSERT_TRUE(ProjectMerge::restoreOperations(project(), preview.summary, std::vector<std::string>(1, deletedId), ProjectMerge::SpliceMode::eEverywhere, &ops, &pending, &error)) << error.toStdString();
    applyAndUndo(ops, [&]() {
        NodePtr restored = nodeNamed("Blur3");
        ASSERT_NE(restored, nullptr);
        EXPECT_EQ(restored->getInput(0), nodeNamed("Blur2"));
    });
}

TEST_F(ProjectMergeTest, LeavingOutANodeTheUpdateAddsKeepsItsReaderOnWhatItRead)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveInsertTemplate(dir, 1, &v1, &v2);
    importChain(v1);
    const std::string key = project()->getTemplateImports().front().key;

    const ProjectMerge::UpdatePreview preview = ProjectMerge::previewUpdate(project(), key, v2);
    ASSERT_EQ(preview.status, ProjectMerge::UpdateStatus::eUpdated) << preview.error.toStdString();
    std::string ghostId;
    for (const ProjectMerge::NodeChange& change : preview.summary.nodes) {
        if ((change.kind == ProjectMerge::NodeChange::eRemoved) && (change.scriptName == "Insert1")) {
            ghostId = change.nodeId;
        }
    }
    ASSERT_FALSE(ghostId.empty());
    ProjectMerge::NodePins pins;
    const std::string leaveOut = ProjectMerge::leaveOutId(preview.summary, ghostId);
    ASSERT_FALSE(leaveOut.empty());
    EXPECT_FALSE(ProjectMerge::isTurnedDown(preview.summary, pins, ghostId));
    pins.leaveOut.insert(leaveOut);
    EXPECT_TRUE(ProjectMerge::isTurnedDown(preview.summary, pins, ghostId));

    const Serialization::ProjectSerialization before = state();
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2, ProjectMerge::OpApplier(), false, ProjectMerge::KnobPins(), pins);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_EQ(nodeNamed("Insert1"), nullptr);
    ASSERT_NE(nodeNamed("Blur2"), nullptr);
    EXPECT_EQ(nodeNamed("Blur2")->getInput(0), nodeNamed("Blur1"));
    EXPECT_EQ(nodeNamed("Blur3")->getInput(0), nodeNamed("Blur2"));
    EXPECT_EQ(ProjectMerge::previewUpdate(project(), key, v2).status, ProjectMerge::UpdateStatus::eUpToDate);

    const Serialization::ProjectSerialization after = state();
    for (const Serialization::OpResult& undone : applyGraphOps(project(), Serialization::diffSnapshots(after, before))) {
        EXPECT_TRUE(undone.applied()) << undone.message;
    }
    EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
}

TEST_F(ProjectMergeTest, KeepingANodeTheUpdateRemovesKeepsItWiredIn)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    const std::function<void()> removeBlur2 = [this] {
        NodePtr blur2 = nodeNamed("Blur2");
        ASSERT_NE(blur2, nullptr);
        blur2->destroyNode(true, false);
        ASSERT_TRUE(nodeNamed("Blur3")->replaceInput(nodeNamed("Blur1"), 0));
    };
    saveChainTemplate(dir, removeBlur2, &v1, &v2);
    importChain(v1);
    const std::string key = project()->getTemplateImports().front().key;
    // Left unedited: an edit here would make the removal a delete-modify conflict, which keeps
    // Blur2 as it is without any pin.
    const double size = blurSize(nodeNamed("Blur2"))->getValue(0);
    const std::string blur2Id = nodeNamed("Blur2")->getNodeId();

    const ProjectMerge::UpdatePreview preview = ProjectMerge::previewUpdate(project(), key, v2);
    ASSERT_EQ(preview.status, ProjectMerge::UpdateStatus::eUpdated) << preview.error.toStdString();
    const ProjectMerge::NodeChange* removed = preview.summary.find(blur2Id);
    ASSERT_NE(removed, nullptr);
    EXPECT_EQ(removed->kind, ProjectMerge::NodeChange::eAdded);
    ProjectMerge::NodePins pins;
    EXPECT_FALSE(ProjectMerge::isTurnedDown(preview.summary, pins, blur2Id));
    pins.keep.insert(blur2Id);
    EXPECT_TRUE(ProjectMerge::isTurnedDown(preview.summary, pins, blur2Id));
    EXPECT_TRUE(ProjectMerge::leaveOutId(preview.summary, blur2Id).empty());

    const Serialization::ProjectSerialization before = state();
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2, ProjectMerge::OpApplier(), false, ProjectMerge::KnobPins(), pins);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    NodePtr blur2 = nodeNamed("Blur2");
    ASSERT_NE(blur2, nullptr);
    EXPECT_EQ(blur2->getNodeId(), blur2Id);
    EXPECT_DOUBLE_EQ(blurSize(blur2)->getValue(0), size);
    EXPECT_EQ(blur2->getInput(0), nodeNamed("Blur1"));
    EXPECT_EQ(nodeNamed("Blur3")->getInput(0), blur2);
    blur2.reset();

    const Serialization::ProjectSerialization after = state();
    for (const Serialization::OpResult& undone : applyGraphOps(project(), Serialization::diffSnapshots(after, before))) {
        EXPECT_TRUE(undone.applied()) << undone.message;
    }
    EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
}

TEST_F(ProjectMergeTest, TakingTheUpdatesSideOfALocalDeletionBringsTheNodeBackThroughTheUpdate)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveChainTemplate(dir, [this] { setSize(nodeNamed("Blur1"), 4.); }, &v1, &v2);
    importChain(v1);
    NodePtr blur3 = nodeNamed("Blur3");
    ASSERT_NE(blur3, nullptr);
    blur3->destroyNode(true, false);
    blur3.reset();
    const std::string key = project()->getTemplateImports().front().key;

    const ProjectMerge::UpdatePreview preview = ProjectMerge::previewUpdate(project(), key, v2);
    ASSERT_EQ(preview.status, ProjectMerge::UpdateStatus::eUpdated) << preview.error.toStdString();
    std::string deletedId;
    for (const ProjectMerge::NodeChange& change : preview.summary.kept) {
        if ((change.kind == ProjectMerge::NodeChange::eRemoved) && (change.scriptName == "Blur3")) {
            deletedId = change.nodeId;
        }
    }
    ASSERT_FALSE(deletedId.empty()) << describeKept(preview.summary.kept);

    std::vector<Serialization::GraphOp> ops;
    std::vector<ProjectMerge::PendingSplice> pending;
    QString error;
    ASSERT_TRUE(ProjectMerge::restoreOperations(project(), preview.summary, std::vector<std::string>(1, deletedId), ProjectMerge::SpliceMode::eEverywhere, &ops, &pending, &error)) << error.toStdString();
    bool restored = false;
    for (const Serialization::OpResult& applied : ProjectMerge::applyAllOrNothing(project(), ops, &restored)) {
        EXPECT_TRUE(applied.applied()) << applied.message;
    }
    EXPECT_EQ(ProjectMerge::recompare(project(), preview.summary).findKept(deletedId), nullptr);

    const Serialization::ProjectSerialization before = state();
    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_DOUBLE_EQ(blurSize(nodeNamed("Blur1"))->getValue(0), 4.);
    ASSERT_NE(nodeNamed("Blur3"), nullptr);
    EXPECT_EQ(nodeNamed("Blur3")->getInput(0), nodeNamed("Blur2"));

    const Serialization::ProjectSerialization after = state();
    for (const Serialization::OpResult& undone : applyGraphOps(project(), Serialization::diffSnapshots(after, before))) {
        EXPECT_TRUE(undone.applied()) << undone.message;
    }
    EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
}

namespace {
// Whether node's box shares any area with backdrop's.
bool
overlapsBackdrop(const NodePtr& backdrop,
                 const NodePtr& node)
{
    double bx = 0., by = 0., bw = 0., bh = 0.;
    double x = 0., y = 0., w = 0., h = 0.;
    backdrop->getPosition(&bx, &by);
    backdrop->getSize(&bw, &bh);
    node->getPosition(&x, &y);
    node->getSize(&w, &h);
    if ((w <= 0.) || (h <= 0.)) {
        w = 80.;
        h = 30.;
    }

    return (x < bx + bw) && (bx < x + w) && (y < by + bh) && (by < y + h);
}
} // anon namespace

TEST_F(ProjectMergeTest, MakingRoomPushesANodeOutsideTheTemplateOutOfItsHull)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    const std::function<void()> insertAndBranch = [this] {
        NodePtr inserted = createBlur("Insert1");
        ASSERT_NE(inserted, nullptr);
        inserted->setPosition(0., 100.);
        ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur1"), inserted, false));
        ASSERT_TRUE(nodeNamed("Blur2")->replaceInput(inserted, 0));
        moveBy(nodeNamed("Blur2"), 0., 100.);
        moveBy(nodeNamed("Blur3"), 0., 100.);
        NodePtr branch = createBlur("Branch");
        ASSERT_NE(branch, nullptr);
        branch->setPosition(200., 400.);
        ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur3"), branch, false));
    };
    saveChainTemplate(dir, insertAndBranch, &v1, &v2);
    importChain(v1);
    NodePtr tail = createBlur("Tail");
    ASSERT_NE(tail, nullptr);
    tail->setPosition(0., 300.);
    ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur3"), tail, false));

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    NodePtr branch = nodeNamed("Branch");
    ASSERT_NE(branch, nullptr);
    double bx, by, bw, bh;
    boxOf(branch, &bx, &by, &bw, &bh);
    // The hull pads each member by 18 units, so nothing below Branch's padded box is in it.
    EXPECT_GE(yOf(tail), by + bh + 18.);
    EXPECT_EQ(tail->getInput(0), nodeNamed("Blur3"));
    expectNoOverlaps();
}

TEST_F(ProjectMergeTest, MakingRoomPushesANodeOutOfABackdropThatDoesNotHoldIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveInsertTemplate(dir, 1, &v1, &v2);
    importChain(v1);
    NodePtr tail = createBlur("Tail");
    ASSERT_NE(tail, nullptr);
    tail->setPosition(0., 300.);
    ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur3"), tail, false));
    NodePtr backdrop = createIn(PLUGINID_NATRON_BACKDROP, project(), "Backdrop1");
    ASSERT_NE(backdrop, nullptr);
    backdrop->setPosition(-20., 340.);
    backdrop->setSize(120., 60.);
    ASSERT_FALSE(overlapsBackdrop(backdrop, tail));

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    expectAt(backdrop, -20., 340.);
    EXPECT_GT(yOf(tail), 300.);
    EXPECT_FALSE(overlapsBackdrop(backdrop, tail)) << yOf(tail);
    EXPECT_FALSE(holds(backdrop, tail));
    expectNoOverlaps();
}

TEST_F(ProjectMergeTest, ABackdropMakingRoomGrowsPushesTheNodesBesideItAlong)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString v1;
    QString v2;
    saveInsertTemplate(dir, 1, &v1, &v2);
    importChain(v1);
    NodePtr tail = createBlur("Tail");
    NodePtr beside = createBlur("Beside");
    ASSERT_NE(tail, nullptr);
    ASSERT_NE(beside, nullptr);
    tail->setPosition(0., 300.);
    beside->setPosition(90., 395.);
    ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur3"), tail, false));
    NodePtr backdrop = createIn(PLUGINID_NATRON_BACKDROP, project(), "Backdrop1");
    ASSERT_NE(backdrop, nullptr);
    backdrop->setPosition(-20., 280.);
    backdrop->setSize(120., 90.);
    ASSERT_TRUE(holds(backdrop, tail));
    ASSERT_FALSE(overlapsBackdrop(backdrop, beside));

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_GT(yOf(tail), 300.);
    EXPECT_TRUE(holds(backdrop, tail));
    EXPECT_FALSE(overlapsBackdrop(backdrop, beside)) << yOf(beside);
    EXPECT_FALSE(holds(backdrop, beside));
    EXPECT_GT(yOf(beside), 395.);
    expectNoOverlaps();
}

TEST_F(ProjectMergeTest, AMemberBackdropMakingRoomGrewIsNotResizedAgainstTheTemplate)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodesList members;
    for (int i = 1; i <= 3; ++i) {
        NodePtr blur = createBlur("Blur" + std::to_string(i));
        ASSERT_NE(blur, nullptr);
        blur->setPosition(0., 100. * (i - 1));
        if (!members.empty()) {
            ASSERT_TRUE(NodeCollection::connectNodes(0, members.back(), blur, false));
        }
        members.push_back(blur);
    }
    NodePtr frame = createIn(PLUGINID_NATRON_BACKDROP, project(), "Frame");
    ASSERT_NE(frame, nullptr);
    frame->setPosition(-20., 80.);
    frame->setSize(120., 170.);
    members.push_back(frame);
    defineTemplate(members);
    members.clear();
    frame.reset();
    QString v1;
    QString v2;
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl.ntpz"), &v1));
    NodePtr inserted = createBlur("Insert1");
    ASSERT_NE(inserted, nullptr);
    inserted->setPosition(0., 150.);
    ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur2"), inserted, false));
    ASSERT_TRUE(nodeNamed("Blur3")->replaceInput(inserted, 0));
    inserted.reset();
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl_v2.ntpz"), &v2));
    project()->reset(false, true);

    QString error;
    ASSERT_EQ(project()->importTemplate(v1, NodeCollectionPtr(), &error).size(), 4u) << error.toStdString();
    const std::string key = project()->getTemplateImports().front().key;
    NodePtr local = createBlur("Local");
    ASSERT_NE(local, nullptr);
    local->setPosition(0., 150.);
    ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Blur2"), local, false));
    frame = nodeNamed("Frame");
    ASSERT_NE(frame, nullptr);
    double width = 0.;
    double height = 0.;
    frame->getSize(&width, &height);

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    double grownWidth = 0.;
    double grownHeight = 0.;
    frame->getSize(&grownWidth, &grownHeight);
    EXPECT_GT(grownHeight, height);
    EXPECT_TRUE(holds(frame, local));
    EXPECT_TRUE(holds(frame, nodeNamed("Insert1")));
    expectNoOverlaps();
    const std::map<std::string, std::pair<double, double>> grown = project()->getTemplateImports().front().grown;
    ASSERT_EQ(grown.size(), 1u);
    EXPECT_EQ(grown.begin()->first, frame->getOriginNode());
    EXPECT_DOUBLE_EQ(grown.begin()->second.first, grownWidth - width);
    EXPECT_DOUBLE_EQ(grown.begin()->second.second, grownHeight - height);

    const ProjectMerge::ChangeSummary summary = compareWithBase();
    const ProjectMerge::NodeChange* change = summary.find(frame->getNodeId());
    EXPECT_TRUE(!change || !change->appearance);

    const ProjectMerge::UpdateResult again = ProjectMerge::updateFromTemplate(project(), key, v2);
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_TRUE(again.ops.empty());
    EXPECT_EQ(project()->getTemplateImports().front().grown, grown);
}

TEST_F(ProjectMergeTest, MakingRoomInsideAGroupPushesANodeOutOfABackdropThere)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr group = createIn(PLUGINID_NATRON_GROUP, project(), "Look");
    ASSERT_NE(group, nullptr);
    NodeGroupPtr collection = std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance());
    ASSERT_NE(collection, nullptr);
    group->setPosition(0., 0.);
    NodePtr previous;
    for (int i = 1; i <= 3; ++i) {
        NodePtr inner = createIn(PLUGINID_NATRON_BLUR, collection, "Inner" + std::to_string(i));
        ASSERT_NE(inner, nullptr);
        inner->setPosition(0., 100. * (i - 1));
        if (previous) {
            ASSERT_TRUE(NodeCollection::connectNodes(0, previous, inner, false));
        }
        previous = inner;
    }
    previous.reset();
    defineTemplate({ group });
    QString v1;
    QString v2;
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl.ntpz"), &v1));
    NodePtr inserted = createIn(PLUGINID_NATRON_BLUR, collection, "Inner4");
    ASSERT_NE(inserted, nullptr);
    inserted->setPosition(0., 100.);
    ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Look.Inner1"), inserted, false));
    ASSERT_TRUE(nodeNamed("Look.Inner2")->replaceInput(inserted, 0));
    moveBy(nodeNamed("Look.Inner2"), 0., 100.);
    moveBy(nodeNamed("Look.Inner3"), 0., 100.);
    inserted.reset();
    collection.reset();
    group.reset();
    ASSERT_TRUE(project()->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("tpl_v2.ntpz"), &v2));
    project()->reset(false, true);

    QString error;
    ASSERT_FALSE(project()->importTemplate(v1, NodeCollectionPtr(), &error).empty()) << error.toStdString();
    collection = std::dynamic_pointer_cast<NodeGroup>(nodeNamed("Look")->getEffectInstance());
    ASSERT_NE(collection, nullptr);
    NodePtr tail = createIn(PLUGINID_NATRON_BLUR, collection, "Tail");
    ASSERT_NE(tail, nullptr);
    tail->setPosition(0., 300.);
    ASSERT_TRUE(NodeCollection::connectNodes(0, nodeNamed("Look.Inner3"), tail, false));
    NodePtr backdrop = createIn(PLUGINID_NATRON_BACKDROP, collection, "Backdrop1");
    ASSERT_NE(backdrop, nullptr);
    backdrop->setPosition(-20., 340.);
    backdrop->setSize(120., 60.);
    ASSERT_FALSE(overlapsBackdrop(backdrop, tail));

    const ProjectMerge::UpdateResult result = ProjectMerge::updateFromTemplate(project(), project()->getTemplateImports().front().key, v2);
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    ASSERT_NE(nodeNamed("Look.Inner4"), nullptr);
    EXPECT_GT(yOf(nodeNamed("Look.Inner3")), 200.);
    EXPECT_GT(yOf(tail), 300.);
    expectAt(backdrop, -20., 340.);
    EXPECT_FALSE(overlapsBackdrop(backdrop, tail)) << yOf(tail);
    EXPECT_GT(yOf(tail), yOf(nodeNamed("Look.Inner3")) + 30.);
}
