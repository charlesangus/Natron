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

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QAbstractItemModelTester>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QString>
#include <QTemporaryDir>
#include <QThreadPool>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobExportPreview.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDLayerBreak.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDPrune.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/Project.h"

#include "Gui/ExportPreviewModel.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kLayerStackScene = NATRON_TESTS_FIXTURES_DIR "/m52-layer-stack.usda";

void
fetchAll(ExportPreviewModel* model,
         const QModelIndex& parent)
{
    while (model->canFetchMore(parent)) {
        model->fetchMore(parent);
    }
    for (int row = 0; row < model->rowCount(parent); ++row) {
        fetchAll(model, model->index(row, 0, parent));
    }
}

QModelIndex
childNamed(const ExportPreviewModel& model,
           const QModelIndex& parent,
           const char* label)
{
    for (int row = 0; row < model.rowCount(parent); ++row) {
        const QModelIndex index = model.index(row, ExportPreviewModel::eColumnPrim, parent);
        if (model.data(index, Qt::DisplayRole).toString() == QString::fromUtf8(label)) {
            return index;
        }
    }

    return QModelIndex();
}

QString
cell(const ExportPreviewModel& model,
     const QModelIndex& index,
     int column)
{
    return model.data(index.siblingAtColumn(column), Qt::DisplayRole).toString();
}

bool
greyed(const ExportPreviewModel& model,
       const QModelIndex& index)
{
    return model.data(index, Qt::ForegroundRole).isValid();
}

int
countGreyed(const ExportPreviewModel& model,
            const QModelIndex& parent)
{
    int count = 0;
    for (int row = 0; row < model.rowCount(parent); ++row) {
        const QModelIndex index = model.index(row, 0, parent);
        if (model.isContextOnly(index)) {
            ++count;
        }
        count += countGreyed(model, index);
    }

    return count;
}
} // anonymous namespace

// The lighting-over-landscape graph: Read -> Break -> Prune /World/Cam, merged with a light, written.
class ExportPreviewModelTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
        _app->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        if (_preview) {
            _preview->quitPreviews(true);
        }
        _preview.reset();
        _reader.reset();
        _pruned.reset();
        _key.reset();
        _writer.reset();
        if (_app) {
            _app->getProject()->reset(false, true);
        }
        QThreadPool::globalInstance()->waitForDone();
    }

    NodePtr create(const char* pluginId)
    {
        CreateNodeArgs args(std::string(pluginId), _app->getProject());
        NodePtr node = _app->createNode(args);
        EXPECT_TRUE(bool(node)) << "node creation failed for " << pluginId;

        return node;
    }

    void buildGraph(const QString& outputPath)
    {
        _reader = create(PLUGINID_NATRON_USDREAD);
        NodePtr brk = create(PLUGINID_NATRON_USDLAYERBREAK);
        _pruned = create(PLUGINID_NATRON_USDPRUNE);
        _key = create(PLUGINID_NATRON_USDLIGHT);
        NodePtr merged = create(PLUGINID_NATRON_USDMERGE);
        _writer = create(PLUGINID_NATRON_USDWRITE);
        ASSERT_TRUE(_reader && brk && _pruned && _key && merged && _writer);

        KnobFile* file = dynamic_cast<KnobFile*>(_reader->getKnobByName(kUSDReadParamFile).get());
        KnobString* pattern = dynamic_cast<KnobString*>(_pruned->getKnobByName(kUSDPruneParamPrimPattern).get());
        KnobString* primPath = dynamic_cast<KnobString*>(_key->getKnobByName(kSceneParamPrimPath).get());
        KnobOutputFile* output = dynamic_cast<KnobOutputFile*>(_writer->getKnobByName(kUSDWriteParamFile).get());
        ASSERT_TRUE(file && pattern && primPath && output);
        file->setValue(std::string(kLayerStackScene));
        pattern->setValue(std::string("/World/Cam"));
        primPath->setValue(std::string("/Key"));

        ASSERT_TRUE(brk->connectInput(_reader, 0));
        ASSERT_TRUE(_pruned->connectInput(brk, 0));
        ASSERT_TRUE(merged->connectInput(_pruned, 0));
        ASSERT_TRUE(merged->connectInput(_key, 1));
        ASSERT_TRUE(_writer->connectInput(merged, 0));
        output->setValue(outputPath.toStdString());

        _preview = std::dynamic_pointer_cast<KnobExportPreview>(_writer->getKnobByName(kUSDWriteParamPreview));
        ASSERT_TRUE(bool(_preview));
    }

    ExportPreviewResultPtr runPreview()
    {
        const std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
        QFuture<ExportPreviewResultPtr> future = _preview->startPreview(cancel);
        QElapsedTimer timer;
        timer.start();
        while (!future.isFinished() && (timer.elapsed() < 60000)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        EXPECT_TRUE(future.isFinished()) << "the preview did not finish";
        if (!future.isFinished() || !future.resultCount()) {
            return ExportPreviewResultPtr();
        }

        return future.result();
    }

    AppInstancePtr _app;
    NodePtr _reader;
    NodePtr _pruned;
    NodePtr _key;
    NodePtr _writer;
    KnobExportPreviewPtr _preview;
};

TEST_F(ExportPreviewModelTest, LightingGraphRowsColumnsAndFilter)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp.filePath(QString::fromUtf8("lighting.usda")));
    if (HasFatalFailure()) {
        return;
    }

    const ExportPreviewResultPtr result = runPreview();
    ASSERT_TRUE(bool(result));
    ASSERT_TRUE(result->message.isEmpty()) << result->message.toStdString();
    ASSERT_TRUE(result->errors.empty());
    ASSERT_EQ((std::size_t)1, result->files.size());

    ExportPreviewModel model;
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    // The tester would otherwise call fetchMore() from inside its modelReset and rowsInserted handlers,
    // starting a row insertion while it still records the previous change as in flight. fetchAll() drives
    // fetching here instead.
    tester.setUseFetchMore(false);
    model.setTree(buildExportPreviewTree(result, QString()));

    ASSERT_EQ((int)ExportPreviewModel::eColumnCount, model.columnCount(QModelIndex()));
    EXPECT_EQ(QString::fromUtf8("Prim"), model.headerData(ExportPreviewModel::eColumnPrim, Qt::Horizontal, Qt::DisplayRole).toString());
    EXPECT_EQ(QString::fromUtf8("Spec"), model.headerData(ExportPreviewModel::eColumnSpec, Qt::Horizontal, Qt::DisplayRole).toString());
    EXPECT_EQ(QString::fromUtf8("File(s)"), model.headerData(ExportPreviewModel::eColumnFiles, Qt::Horizontal, Qt::DisplayRole).toString());
    EXPECT_EQ(QString::fromUtf8("Node Layer(s)"), model.headerData(ExportPreviewModel::eColumnNodes, Qt::Horizontal, Qt::DisplayRole).toString());

    fetchAll(&model, QModelIndex());

    const QString fileName = QString::fromUtf8("lighting.usda");
    const QModelIndex keyRow = childNamed(model, QModelIndex(), "Key");
    ASSERT_TRUE(keyRow.isValid());
    EXPECT_EQ(QString::fromUtf8("/Key"), model.primPathOf(keyRow));
    EXPECT_EQ(QString::fromUtf8("def"), cell(model, keyRow, ExportPreviewModel::eColumnSpec));
    EXPECT_EQ(fileName, cell(model, keyRow, ExportPreviewModel::eColumnFiles));
    EXPECT_EQ(QString::fromStdString(_key->getFullyQualifiedName()), cell(model, keyRow, ExportPreviewModel::eColumnNodes));
    EXPECT_FALSE(model.isContextOnly(keyRow));
    EXPECT_FALSE(greyed(model, keyRow));
    const std::vector<NodeWPtr> keyNodes = model.nodesAt(keyRow.siblingAtColumn(ExportPreviewModel::eColumnNodes));
    ASSERT_EQ((std::size_t)1, keyNodes.size());
    EXPECT_TRUE(keyNodes[0].lock() == _key);
    // A rename after the run shows at once, without another preview.
    _key->setScriptName("RenamedKey");
    EXPECT_EQ(QString::fromStdString(_key->getFullyQualifiedName()), cell(model, keyRow, ExportPreviewModel::eColumnNodes));

    const QModelIndex world = childNamed(model, QModelIndex(), "World");
    ASSERT_TRUE(world.isValid());
    const QModelIndex cam = childNamed(model, world, "Cam");
    ASSERT_TRUE(cam.isValid());
    EXPECT_EQ(QString::fromUtf8("/World/Cam"), model.primPathOf(cam));
    EXPECT_EQ(QString::fromUtf8("over"), cell(model, cam, ExportPreviewModel::eColumnSpec));
    EXPECT_EQ(fileName, cell(model, cam, ExportPreviewModel::eColumnFiles));
    EXPECT_TRUE(cell(model, cam, ExportPreviewModel::eColumnNodes).contains(QString::fromStdString(_pruned->getFullyQualifiedName())));
    EXPECT_FALSE(greyed(model, cam));

    const QModelIndex asset = childNamed(model, world, "Asset");
    ASSERT_TRUE(asset.isValid());
    const QModelIndex geo = childNamed(model, asset, "Geo");
    ASSERT_TRUE(geo.isValid());
    for (const QModelIndex& context : { asset, geo }) {
        EXPECT_TRUE(model.isContextOnly(context)) << model.primPathOf(context).toStdString();
        EXPECT_TRUE(greyed(model, context)) << model.primPathOf(context).toStdString();
        EXPECT_EQ(QString::fromUtf8("none"), cell(model, context, ExportPreviewModel::eColumnSpec));
        EXPECT_TRUE(cell(model, context, ExportPreviewModel::eColumnFiles).isEmpty());
    }
    EXPECT_GE(countGreyed(model, QModelIndex()), 2);

    const std::vector<ExportPreviewFileChoice> choices = exportPreviewFileChoices(result);
    ASSERT_EQ((std::size_t)2, choices.size());
    EXPECT_EQ(QString::fromUtf8("All Files"), choices[0].label);
    EXPECT_TRUE(choices[0].path.isEmpty());
    EXPECT_EQ(result->files[0], choices[1].path);
    EXPECT_EQ(fileName, choices[1].label);
    EXPECT_FALSE(choices[1].external);

    model.setTree(buildExportPreviewTree(result, choices[1].path));
    fetchAll(&model, QModelIndex());
    EXPECT_TRUE(childNamed(model, QModelIndex(), "Key").isValid());
    const QModelIndex filteredWorld = childNamed(model, QModelIndex(), "World");
    ASSERT_TRUE(filteredWorld.isValid());
    EXPECT_TRUE(childNamed(model, filteredWorld, "Cam").isValid());
    EXPECT_FALSE(childNamed(model, filteredWorld, "Asset").isValid()) << "the filter drops prims the file does not hold";
    EXPECT_EQ(0, countGreyed(model, QModelIndex()));
}
