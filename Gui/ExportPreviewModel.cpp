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

#include "ExportPreviewModel.h"

#include <algorithm>
#include <set>
#include <unordered_map>
#include <utility>

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtGui/QBrush>
#include <QtGui/QColor>

#include "Engine/Node.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Gui/ThemedIcon.h"

NATRON_NAMESPACE_ENTER

namespace {
bool
holdsFile(const std::vector<QString>& files,
          const QString& file)
{
    return std::find(files.begin(), files.end(), file) != files.end();
}

// The specs of row the Node Layer(s) cell lists: all of them, or those file holds.
std::vector<const ExportPreviewSpec*>
listedSpecs(const ExportPreviewRow& row,
            const QString& file)
{
    std::vector<const ExportPreviewSpec*> specs;
    for (const ExportPreviewSpec& spec : row.specs) {
        if (file.isEmpty() || holdsFile(spec.files, file)) {
            specs.push_back(&spec);
        }
    }

    return specs;
}

QString
joined(const std::vector<std::string>& names)
{
    QStringList list;
    for (const std::string& name : names) {
        list.push_back(QString::fromStdString(name));
    }

    return list.join(QString::fromUtf8(", "));
}
} // anonymous namespace

ExportPreviewTreePtr
buildExportPreviewTree(const ExportPreviewResultPtr& result,
                       const QString& file)
{
    std::shared_ptr<ExportPreviewTree> tree = std::make_shared<ExportPreviewTree>();
    tree->result = result;
    tree->file = file;
    if (!result) {
        return tree;
    }
    if (!result->files.empty()) {
        tree->outputDir = QFileInfo(result->files.front()).absolutePath();
    }

    for (std::size_t i = 0; i < result->errors.size(); ++i) {
        ExportPreviewTree::Item item;
        item.error = true;
        item.source = (int)i;
        item.indexInParent = (int)tree->roots.size();
        item.label = result->errors[i].message;
        tree->roots.push_back((int)tree->items.size());
        tree->items.push_back(item);
    }

    const std::vector<ExportPreviewRow>& rows = result->preview.rows;
    std::unordered_map<PXR_NS::SdfPath, int, PXR_NS::SdfPath::Hash> itemOfPath;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const ExportPreviewRow& row = rows[i];
        if (!file.isEmpty() && !holdsFile(row.files, file)) {
            continue;
        }
        // Rows are sorted by path, so an ancestor that is listed already has its item.
        int parent = -1;
        PXR_NS::SdfPath ancestor = row.path.GetParentPath();
        while (!ancestor.IsEmpty() && !ancestor.IsAbsoluteRootPath()) {
            const std::unordered_map<PXR_NS::SdfPath, int, PXR_NS::SdfPath::Hash>::const_iterator found = itemOfPath.find(ancestor);
            if (found != itemOfPath.end()) {
                parent = found->second;
                break;
            }
            ancestor = ancestor.GetParentPath();
        }

        ExportPreviewTree::Item item;
        item.source = (int)i;
        item.parent = parent;
        const int id = (int)tree->items.size();
        if (parent < 0) {
            item.label = QString::fromStdString(row.path.GetParentPath().IsAbsoluteRootPath() ? row.path.GetName() : row.path.GetString());
            item.indexInParent = (int)tree->roots.size();
            tree->roots.push_back(id);
        } else {
            item.label = QString::fromStdString(row.path.MakeRelativePath(ancestor).GetString());
            item.indexInParent = (int)tree->items[parent].children.size();
            tree->items[parent].children.push_back(id);
        }
        tree->items.push_back(item);
        itemOfPath[row.path] = id;
    }

    return tree;
} // buildExportPreviewTree

std::vector<ExportPreviewFileChoice>
exportPreviewFileChoices(const ExportPreviewResultPtr& result)
{
    std::vector<ExportPreviewFileChoice> choices;
    ExportPreviewFileChoice all;
    all.label = ExportPreviewModel::tr("All Files");
    choices.push_back(all);
    if (!result) {
        return choices;
    }
    const QDir outputDir = result->files.empty() ? QDir() : QFileInfo(result->files.front()).absoluteDir();
    for (const QString& path : result->files) {
        ExportPreviewFileChoice choice;
        choice.label = outputDir.relativeFilePath(path);
        choice.path = path;
        choices.push_back(choice);
    }
    for (const std::string& external : result->preview.externalFiles) {
        ExportPreviewFileChoice choice;
        choice.path = QString::fromStdString(external);
        choice.label = ExportPreviewModel::tr("%1 (read, not written)").arg(choice.path);
        choice.external = true;
        choices.push_back(choice);
    }

    return choices;
}

struct ExportPreviewModel::Implementation {
    ExportPreviewTreePtr tree;
    // By item, how many of its children the model has added so far.
    std::vector<int> fetched;
    int rootsFetched = 0;
    std::function<NodePtr(const std::string&)> resolver;

    // The nodes a cell lists, strongest first, each once, with its name now, or the one it had
    // for a node that is gone.
    typedef std::vector<std::pair<NodeWPtr, std::string>> CellNodes;

    static void addCellNode(const NodePtr& node,
                            const std::string& name,
                            CellNodes* nodes)
    {
        const std::string current = node ? node->getFullyQualifiedName() : name;
        if (current.empty()) {
            return;
        }
        const bool listed = std::any_of(nodes->begin(), nodes->end(), [&node, &current](const std::pair<NodeWPtr, std::string>& other) {
            const NodePtr otherNode = other.first.lock();

            return node ? (otherNode == node) : (!otherNode && (other.second == current));
        });
        if (!listed) {
            nodes->push_back(std::make_pair(NodeWPtr(node), current));
        }
    }

    NodePtr errorNode(const ExportPlanNode& named) const
    {
        NodePtr node = named.node.lock();
        if (!node && resolver) {
            node = resolver(named.name);
        }

        return node;
    }

    CellNodes cellNodes(const QModelIndex& index) const;

    CellNodes errorCellNodes(const ExportPlanError& error) const
    {
        CellNodes nodes;
        for (const ExportPlanNode& named : error.nodes) {
            addCellNode(errorNode(named), named.name, &nodes);
        }

        return nodes;
    }

    // Whether an error names node, or, for a node that is gone, name.
    bool namesErrorNode(const NodePtr& node,
                        const std::string& name) const
    {
        for (const ExportPlanError& error : tree->result->errors) {
            for (const ExportPlanNode& named : error.nodes) {
                const NodePtr errorNodeNow = errorNode(named);
                if (node ? (errorNodeNow == node) : (!errorNodeNow && (named.name == name))) {
                    return true;
                }
            }
        }

        return false;
    }

    const ExportPreviewTree::Item* item(const QModelIndex& index) const
    {
        if (!tree || !index.isValid() || (index.internalId() >= tree->items.size())) {
            return nullptr;
        }

        return &tree->items[index.internalId()];
    }

    const ExportPreviewRow* row(const QModelIndex& index) const
    {
        const ExportPreviewTree::Item* found = item(index);
        if (!found || found->error) {
            return nullptr;
        }

        return &tree->result->preview.rows[found->source];
    }
};

ExportPreviewModel::ExportPreviewModel(QObject* parent)
    : QAbstractItemModel(parent)
    , _imp(new Implementation)
{
}

ExportPreviewModel::~ExportPreviewModel()
{
}

void
ExportPreviewModel::setTree(const ExportPreviewTreePtr& tree)
{
    beginResetModel();
    _imp->tree = tree;
    _imp->fetched.assign(tree ? tree->items.size() : 0, 0);
    _imp->rootsFetched = 0;
    endResetModel();
}

const ExportPreviewTreePtr&
ExportPreviewModel::getTree() const
{
    return _imp->tree;
}

void
ExportPreviewModel::setNodeResolver(const std::function<NodePtr(const std::string& fullyQualifiedName)>& resolver)
{
    _imp->resolver = resolver;
}

QString
ExportPreviewModel::primPathOf(const QModelIndex& index) const
{
    const ExportPreviewRow* row = _imp->row(index);

    return row ? QString::fromStdString(row->path.GetString()) : QString();
}

bool
ExportPreviewModel::isErrorRow(const QModelIndex& index) const
{
    const ExportPreviewTree::Item* item = _imp->item(index);

    return item && item->error;
}

bool
ExportPreviewModel::isContextOnly(const QModelIndex& index) const
{
    const ExportPreviewRow* row = _imp->row(index);

    return row && row->contextOnly;
}

ExportPreviewModel::Implementation::CellNodes
ExportPreviewModel::Implementation::cellNodes(const QModelIndex& index) const
{
    CellNodes nodes;
    const ExportPreviewTree::Item* found = item(index);
    if (!found) {
        return nodes;
    }
    if (found->error) {
        return errorCellNodes(tree->result->errors[found->source]);
    }
    for (const ExportPreviewSpec* spec : listedSpecs(*row(index), tree->file)) {
        addCellNode(spec->author.lock(), spec->authorName, &nodes);
    }

    return nodes;
}

std::vector<std::string>
ExportPreviewModel::nodeNamesAt(const QModelIndex& index) const
{
    std::vector<std::string> names;
    for (const std::pair<NodeWPtr, std::string>& node : _imp->cellNodes(index)) {
        names.push_back(node.second);
    }

    return names;
}

std::vector<NodeWPtr>
ExportPreviewModel::nodesAt(const QModelIndex& index) const
{
    std::vector<NodeWPtr> nodes;
    for (const std::pair<NodeWPtr, std::string>& node : _imp->cellNodes(index)) {
        nodes.push_back(node.first);
    }

    return nodes;
}

QModelIndex
ExportPreviewModel::index(int row,
                          int column,
                          const QModelIndex& parent) const
{
    if (!_imp->tree || (row < 0) || (column < 0) || (column >= eColumnCount)) {
        return QModelIndex();
    }
    if (!parent.isValid()) {
        if (row >= _imp->rootsFetched) {
            return QModelIndex();
        }

        return createIndex(row, column, (quintptr)_imp->tree->roots[row]);
    }
    const ExportPreviewTree::Item* item = _imp->item(parent);
    if (!item || (parent.column() != 0) || (row >= _imp->fetched[parent.internalId()])) {
        return QModelIndex();
    }

    return createIndex(row, column, (quintptr)item->children[row]);
}

QModelIndex
ExportPreviewModel::parent(const QModelIndex& child) const
{
    const ExportPreviewTree::Item* item = _imp->item(child);
    if (!item || (item->parent < 0)) {
        return QModelIndex();
    }

    return createIndex(_imp->tree->items[item->parent].indexInParent, 0, (quintptr)item->parent);
}

int
ExportPreviewModel::rowCount(const QModelIndex& parent) const
{
    if (!_imp->tree) {
        return 0;
    }
    if (!parent.isValid()) {
        return _imp->rootsFetched;
    }
    if ((parent.column() != 0) || !_imp->item(parent)) {
        return 0;
    }

    return _imp->fetched[parent.internalId()];
}

int
ExportPreviewModel::columnCount(const QModelIndex& /*parent*/) const
{
    return eColumnCount;
}

bool
ExportPreviewModel::hasChildren(const QModelIndex& parent) const
{
    if (!_imp->tree) {
        return false;
    }
    if (!parent.isValid()) {
        return !_imp->tree->roots.empty();
    }
    const ExportPreviewTree::Item* item = _imp->item(parent);

    return item && (parent.column() == 0) && !item->children.empty();
}

bool
ExportPreviewModel::canFetchMore(const QModelIndex& parent) const
{
    if (!_imp->tree) {
        return false;
    }
    if (!parent.isValid()) {
        return _imp->rootsFetched < (int)_imp->tree->roots.size();
    }
    const ExportPreviewTree::Item* item = _imp->item(parent);

    return item && (parent.column() == 0) && (_imp->fetched[parent.internalId()] < (int)item->children.size());
}

void
ExportPreviewModel::fetchMore(const QModelIndex& parent)
{
    if (!canFetchMore(parent)) {
        return;
    }
    int* fetched = parent.isValid() ? &_imp->fetched[parent.internalId()] : &_imp->rootsFetched;
    const int total = parent.isValid() ? (int)_imp->item(parent)->children.size() : (int)_imp->tree->roots.size();
    const int count = std::min(kFetchBatchSize, total - *fetched);
    beginInsertRows(parent, *fetched, *fetched + count - 1);
    *fetched += count;
    endInsertRows();
}

QVariant
ExportPreviewModel::data(const QModelIndex& index,
                         int role) const
{
    const ExportPreviewTree::Item* item = _imp->item(index);
    if (!item) {
        return QVariant();
    }
    const int column = index.column();
    if (item->error) {
        const ExportPlanError& error = _imp->tree->result->errors[item->source];
        switch (role) {
        case Qt::DisplayRole:
        case Qt::ToolTipRole:
            if (column == eColumnPrim) {
                return error.message;
            }
            if (column == eColumnNodes) {
                return joined(nodeNamesAt(index));
            }

            return QVariant();
        case Qt::ForegroundRole:
            return QBrush(QColor(Qt::red));
        case eErrorRole:
            return true;
        case eContextOnlyRole:
            return false;
        case ePrimPathRole:
            return QString();
        default:
            return QVariant();
        }
    }

    const ExportPreviewRow& row = _imp->tree->result->preview.rows[item->source];
    switch (role) {
    case Qt::DisplayRole:
        switch (column) {
        case eColumnPrim:
            return item->label;
        case eColumnSpec:
            if (row.contextOnly) {
                return tr("none");
            }

            return (row.specifier == PXR_NS::SdfSpecifierDef) ? QString::fromUtf8("def") : QString::fromUtf8("over");
        case eColumnFiles: {
            QStringList files;
            const QDir outputDir(_imp->tree->outputDir);
            for (const QString& file : row.files) {
                files.push_back(_imp->tree->outputDir.isEmpty() ? file : outputDir.relativeFilePath(file));
            }

            return files.join(QString::fromUtf8(", "));
        }
        case eColumnNodes:
            return joined(nodeNamesAt(index));
        default:
            return QVariant();
        }
    case Qt::ToolTipRole:
        switch (column) {
        case eColumnPrim:
            return QString::fromStdString(row.path.GetString());
        case eColumnFiles: {
            QStringList files;
            for (const QString& file : row.files) {
                files.push_back(file);
            }

            return files.join(QString::fromUtf8("\n"));
        }
        case eColumnNodes:
            return joined(nodeNamesAt(index));
        default:
            return QVariant();
        }
    case Qt::ForegroundRole: {
        if (column == eColumnNodes) {
            for (const std::pair<NodeWPtr, std::string>& node : _imp->cellNodes(index)) {
                if (_imp->namesErrorNode(node.first.lock(), node.second)) {
                    return QBrush(QColor(Qt::red));
                }
            }
        }
        if (row.contextOnly) {
            return QBrush(ThemedIcon::themeDisabledColor());
        }

        return QVariant();
    }
    case ePrimPathRole:
        return QString::fromStdString(row.path.GetString());
    case eContextOnlyRole:
        return row.contextOnly;
    case eErrorRole:
        return false;
    default:
        return QVariant();
    }
} // ExportPreviewModel::data

QVariant
ExportPreviewModel::headerData(int section,
                               Qt::Orientation orientation,
                               int role) const
{
    if ((orientation != Qt::Horizontal) || (role != Qt::DisplayRole)) {
        return QVariant();
    }
    switch (section) {
    case eColumnPrim:
        return tr("Prim");
    case eColumnSpec:
        return tr("Spec");
    case eColumnFiles:
        return tr("File(s)");
    case eColumnNodes:
        return tr("Node Layer(s)");
    default:
        return QVariant();
    }
}

Qt::ItemFlags
ExportPreviewModel::flags(const QModelIndex& index) const
{
    if (!_imp->item(index)) {
        return Qt::NoItemFlags;
    }

    return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
}

NATRON_NAMESPACE_EXIT

#include "moc_ExportPreviewModel.cpp"
