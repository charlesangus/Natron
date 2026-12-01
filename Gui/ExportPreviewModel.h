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

#ifndef Gui_ExportPreviewModel_h
#define Gui_ExportPreviewModel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <QtCore/QAbstractItemModel>
#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Engine/KnobExportPreview.h"

// Free of USD: KnobGuiFactory.cpp includes the knob GUI's header, which includes this one.

NATRON_NAMESPACE_ENTER

/**
 * @brief The rows an ExportPreviewModel shows, read-only once built: a preview's plan errors, then
 * its prims nested by path, only those a file holds when filtered to it.
 **/
struct ExportPreviewTree {
    struct Item {
        bool error = false;
        // Into the result's errors for an error item, into its preview rows otherwise.
        int source = -1;
        int parent = -1;
        int indexInParent = 0;
        std::vector<int> children;
        // The prim's name, or its path below the nearest listed ancestor.
        QString label;
    };

    ExportPreviewResultPtr result;
    // Empty for all files.
    QString file;
    // The written file's folder, which the File(s) column names files relative to.
    QString outputDir;
    std::vector<Item> items;
    std::vector<int> roots;
    // The fully qualified names of the nodes the errors name.
    std::vector<std::string> errorNodes;
};

typedef std::shared_ptr<const ExportPreviewTree> ExportPreviewTreePtr;

/**
 * @brief Any thread. The tree of result, filtered to the prims file holds unless file is empty.
 * Linear in the result's rows, so a large scene builds it off the main thread.
 **/
ExportPreviewTreePtr buildExportPreviewTree(const ExportPreviewResultPtr& result,
                                            const QString& file);

// One entry of the preview's file filter.
struct ExportPreviewFileChoice {
    QString label;
    // Empty for all files.
    QString path;
    // A file the export keeps as a sublayer and does not write: listed, not selectable.
    bool external = false;
};

// "All Files", the written files, then the external ones.
std::vector<ExportPreviewFileChoice> exportPreviewFileChoices(const ExportPreviewResultPtr& result);

/**
 * @brief An export preview as a tree with the columns Prim, Spec, File(s) and Node Layer(s).
 * Children are added only when a view asks for them, in batches, so a large tree costs what is
 * shown. Prims only the layers the export leaves out author are greyed; error rows, and the node
 * cells naming a node an error names, are red.
 **/
class ExportPreviewModel
    : public QAbstractItemModel {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum ColumnEnum {
        eColumnPrim = 0,
        eColumnSpec,
        eColumnFiles,
        eColumnNodes,
        eColumnCount
    };

    enum RoleEnum {
        // The prim's path, a QString; empty on an error row.
        ePrimPathRole = Qt::UserRole + 1,
        // A bool: no written file holds a spec of the prim.
        eContextOnlyRole,
        // A bool: the row is a plan error.
        eErrorRole,
    };

    // How many children one fetchMore() adds.
    static constexpr int kFetchBatchSize = 1000;

    explicit ExportPreviewModel(QObject* parent = nullptr);

    ~ExportPreviewModel() override;

    // Resets the model to tree, or to nothing for null.
    void setTree(const ExportPreviewTreePtr& tree);

    const ExportPreviewTreePtr& getTree() const;

    // Finds the nodes error rows name, by fully qualified name; without one they name none.
    void setNodeResolver(const std::function<NodePtr(const std::string& fullyQualifiedName)>& resolver);

    QString primPathOf(const QModelIndex& index) const;

    bool isErrorRow(const QModelIndex& index) const;

    bool isContextOnly(const QModelIndex& index) const;

    // The nodes index's row names in its Node Layer(s) cell, strongest first; deleted ones are null.
    std::vector<NodeWPtr> nodesAt(const QModelIndex& index) const;

    // Their fully qualified names, which outlive the nodes.
    std::vector<std::string> nodeNamesAt(const QModelIndex& index) const;

    QModelIndex index(int row, int column, const QModelIndex& parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex& child) const override;
    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    bool hasChildren(const QModelIndex& parent = QModelIndex()) const override;
    bool canFetchMore(const QModelIndex& parent) const override;
    void fetchMore(const QModelIndex& parent) override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_ExportPreviewModel_h
