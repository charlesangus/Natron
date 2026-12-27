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

#include "SceneLoadMasksPopup.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <set>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCompleter>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QShowEvent>
#include <QStringListModel>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>

#include "Engine/Nodes/Scene/SceneDrawStates.h"
#include "Engine/SceneLoadSet.h"
#include "Gui/SceneSelectionActions.h"
#include "Gui/SceneViewport.h"

NATRON_NAMESPACE_ENTER

namespace {
enum FallbackColumnEnum {
    eFallbackColumnEnable,
    eFallbackColumnName,
    eFallbackColumnSelections,
    eFallbackColumnCount
};

const char* const kRuleNames[] = { "all", "only", "none" };

QStringList
splitPaths(const QString& text)
{
    QStringList paths;
    for (const QString& part : text.split(QRegularExpression(QString::fromUtf8("[\\s,]+")), Qt::SkipEmptyParts)) {
        if (part.startsWith(QLatin1Char('/')) && !paths.contains(part)) {
            paths.push_back(part);
        }
    }

    return paths;
}

std::vector<std::string>
toStd(const QStringList& list)
{
    std::vector<std::string> out;
    out.reserve(list.size());
    for (const QString& entry : list) {
        out.push_back(entry.toStdString());
    }

    return out;
}

QStringList
toQt(const std::vector<std::string>& list)
{
    QStringList out;
    for (const std::string& entry : list) {
        out.push_back(QString::fromStdString(entry));
    }

    return out;
}

bool
isAtOrBelow(const std::string& path,
            const std::string& root)
{
    if (root == "/") {
        return true;
    }

    return (path == root) || ((path.size() > root.size()) && (path.compare(0, root.size(), root) == 0) && (path[root.size()] == '/'));
}

// A prim is on a masked stage when it is at or below a populated path, or above one as its ancestor.
bool
isPopulated(const std::string& path,
            const SceneLoadSet::Masks& masks)
{
    if (!masks.populationMasked) {
        return true;
    }

    return std::any_of(masks.populationPaths.begin(), masks.populationPaths.end(), [&path](const std::string& populated) {
        return isAtOrBelow(path, populated) || isAtOrBelow(populated, path);
    });
}

class VariantSetDelegate
    : public QStyledItemDelegate {
public:
    VariantSetDelegate(QStringListModel* names,
                       QObject* parent)
        : QStyledItemDelegate(parent)
        , _names(names)
    {
    }

    QWidget* createEditor(QWidget* parent,
                          const QStyleOptionViewItem& option,
                          const QModelIndex& index) const override
    {
        QWidget* editor = QStyledItemDelegate::createEditor(parent, option, index);
        QLineEdit* line = qobject_cast<QLineEdit*>(editor);
        if (line && (index.column() == eFallbackColumnName)) {
            QCompleter* completer = new QCompleter(_names, line);
            completer->setCaseSensitivity(Qt::CaseInsensitive);
            line->setCompleter(completer);
        }

        return editor;
    }

private:
    QStringListModel* _names;
};

// Lets the reader thread outlive neither the viewer's renderer nor the popup.
struct RendererGate {
    std::shared_mutex mutex;
    SceneViewportRenderer* renderer = nullptr;
    std::atomic<bool> cancelled { false };
};
} // anon namespace

struct SceneLoadMasksPopup::Implementation {
    SceneLoadMasksPopup* popup;
    QPointer<SceneViewport> viewport;
    std::function<QStringList()> selection;
    std::function<void()> createConfigureStage;
    QPointer<QObject> mirror;
    QPushButton* createNode = nullptr;
    std::shared_ptr<RendererGate> gate;

    QCheckBox* populateAll = nullptr;
    QTreeWidget* populationList = nullptr;
    QLineEdit* populationEntry = nullptr;
    QLabel* populationMessage = nullptr;
    QCheckBox* loadAll = nullptr;
    QTreeWidget* rules = nullptr;
    QLineEdit* ruleEntry = nullptr;
    QTreeWidget* layers = nullptr;
    QTableWidget* fallbacks = nullptr;
    QStringListModel* variantSetNames = nullptr;
    std::vector<QWidget*> editors;

    QTimer refreshDebounce;
    // Set while widgets are filled from the viewer, so that their change signals edit nothing.
    bool filling = false;
    SceneLoadRules loadRules;
    bool hasRules = false;

    std::thread reader;
    bool reading = false;
    bool readWanted = false;
    bool sourcesRead = false;
    SceneViewportRenderer::LoadMaskSources sources;
    std::set<std::string> missing;
    // A muted layer leaves the stage, and with it the node it was read through.
    std::map<std::string, std::string> knownOwners;

    explicit Implementation(SceneLoadMasksPopup* popup_)
        : popup(popup_)
        , gate(std::make_shared<RendererGate>())
    {
    }

    ~Implementation()
    {
        gate->cancelled = true;
        if (reader.joinable()) {
            reader.join();
        }
    }

    SceneViewport::LoadMaskEdits getEdits() const
    {
        return viewport ? viewport->getLoadMaskEdits() : SceneViewport::LoadMaskEdits();
    }

    void commit(const SceneViewport::LoadMaskEdits& edits)
    {
        if (viewport) {
            viewport->requestLoadMasks(edits);
        }
    }

    QPushButton* makeButton(const char* objectName,
                            const QString& text,
                            const QString& tip)
    {
        QPushButton* button = new QPushButton(text, popup);
        button->setObjectName(QString::fromUtf8(objectName));
        button->setToolTip(tip);
        button->setAutoDefault(false);
        editors.push_back(button);

        return button;
    }

    QTreeWidget* makeTree(const char* objectName,
                          const QStringList& headers)
    {
        QTreeWidget* tree = new QTreeWidget(popup);
        tree->setObjectName(QString::fromUtf8(objectName));
        tree->setHeaderLabels(headers);
        tree->setRootIsDecorated(false);
        tree->setUniformRowHeights(true);
        tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
        tree->header()->setStretchLastSection(false);
        tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        for (int column = 1; column < headers.size(); ++column) {
            tree->header()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
        }
        tree->setMinimumHeight(110);
        editors.push_back(tree);

        return tree;
    }

    QStringList selectedPaths(QTreeWidget* tree) const
    {
        QStringList paths;
        for (QTreeWidgetItem* item : tree->selectedItems()) {
            paths.push_back(item->text(0));
        }

        return paths;
    }

    // The population paths the list shows: the mask's, or those held while Populate All is on.
    static std::vector<std::string> listedPopulation(const SceneViewport::LoadMaskEdits& edits)
    {
        return edits.masks.populationMasked ? edits.masks.populationPaths : edits.heldPopulationPaths;
    }

    static void setListedPopulation(SceneViewport::LoadMaskEdits* edits,
                                    const std::vector<std::string>& paths)
    {
        if (edits->masks.populationMasked) {
            edits->masks.populationPaths = paths;
            edits->masks = SceneLoadSet::Masks::normalized(edits->masks);
        } else {
            std::vector<std::string> held = paths;
            std::sort(held.begin(), held.end());
            held.erase(std::unique(held.begin(), held.end()), held.end());
            edits->heldPopulationPaths = held;
        }
    }

    void addPopulation(const QStringList& paths)
    {
        if (paths.isEmpty()) {
            return;
        }
        SceneViewport::LoadMaskEdits edits = getEdits();
        std::vector<std::string> listed = listedPopulation(edits);
        for (const std::string& path : toStd(paths)) {
            listed.push_back(path);
        }
        setListedPopulation(&edits, listed);
        commit(edits);
    }

    void removePopulation(const QStringList& paths,
                          bool withChildren)
    {
        const std::vector<std::string> removed = toStd(paths);
        if (removed.empty()) {
            return;
        }
        SceneViewport::LoadMaskEdits edits = getEdits();
        std::vector<std::string> listed = listedPopulation(edits);
        listed.erase(std::remove_if(listed.begin(), listed.end(), [&removed, withChildren](const std::string& path) {
                         return std::any_of(removed.begin(), removed.end(), [&path, withChildren](const std::string& root) {
                             return withChildren ? isAtOrBelow(path, root) : (path == root);
                         });
                     }),
                     listed.end());
        setListedPopulation(&edits, listed);
        commit(edits);
    }

    void setPopulateAll(bool all)
    {
        SceneViewport::LoadMaskEdits edits = getEdits();
        if (all == !edits.masks.populationMasked) {
            return;
        }
        if (all) {
            edits.heldPopulationPaths = edits.masks.populationPaths;
            edits.masks.populationMasked = false;
            edits.masks.populationPaths.clear();
        } else {
            edits.masks.populationMasked = true;
            edits.masks.populationPaths = edits.heldPopulationPaths;
            edits.heldPopulationPaths.clear();
        }
        commit(edits);
    }

    void setLoadAll(bool all)
    {
        if (!viewport) {
            return;
        }
        const QStringList root(QString::fromUtf8("/"));
        if (all) {
            viewport->requestLoad(root, true);
        } else {
            viewport->requestUnload(root);
        }
        SceneViewport::LoadMaskEdits edits = getEdits();
        edits.loadAllPayloads = all;
        commit(edits);
    }

    void setRule(const QStringList& paths,
                 SceneLoadRuleEnum rule)
    {
        if (!viewport || paths.isEmpty()) {
            return;
        }
        switch (rule) {
        case eSceneLoadRuleAll:
            viewport->requestLoad(paths, true);
            break;
        case eSceneLoadRuleOnly:
            viewport->requestLoad(paths, false);
            break;
        case eSceneLoadRuleNone:
            viewport->requestUnload(paths);
            break;
        }
    }

    // A path without a rule of its own follows the nearest ancestor that has one, None at the root.
    void removeRules(const QStringList& paths)
    {
        QStringList loads;
        QStringList unloads;
        for (const QString& path : paths) {
            SceneLoadRuleEnum governing = eSceneLoadRuleNone;
            std::string parent = path.toStdString();
            while (parent != "/") {
                const std::size_t slash = parent.find_last_of('/');
                parent = (slash == 0) ? std::string("/") : parent.substr(0, slash);
                const SceneLoadRules::const_iterator found = loadRules.find(parent);
                if (found != loadRules.end()) {
                    governing = found->second;
                    break;
                }
            }
            if (governing == eSceneLoadRuleAll) {
                loads.push_back(path);
            } else {
                unloads.push_back(path);
            }
        }
        setRule(loads, eSceneLoadRuleAll);
        setRule(unloads, eSceneLoadRuleNone);
    }

    // The enabled and disabled fallbacks the table holds; rows lacking a name or selections stay
    // in the table only.
    void readFallbackTable(SceneLoadSet::VariantFallbacks* enabled,
                           SceneLoadSet::VariantFallbacks* disabled) const
    {
        for (int row = 0; row < fallbacks->rowCount(); ++row) {
            const QTableWidgetItem* enable = fallbacks->item(row, eFallbackColumnEnable);
            const QTableWidgetItem* name = fallbacks->item(row, eFallbackColumnName);
            const QTableWidgetItem* selections = fallbacks->item(row, eFallbackColumnSelections);
            const QString setName = name ? name->text().trimmed() : QString();
            const QStringList names = selections ? selections->text().split(QRegularExpression(QString::fromUtf8("[\\s,]+")), Qt::SkipEmptyParts) : QStringList();
            if (setName.isEmpty() || names.isEmpty()) {
                continue;
            }
            const bool on = enable && (enable->checkState() == Qt::Checked);
            (on ? *enabled : *disabled)[setName.toStdString()] = toStd(names);
        }
    }

    void commitFallbacks()
    {
        if (filling) {
            return;
        }
        SceneViewport::LoadMaskEdits edits = getEdits();
        edits.masks.variantFallbacks.clear();
        edits.disabledFallbacks.clear();
        readFallbackTable(&edits.masks.variantFallbacks, &edits.disabledFallbacks);
        commit(edits);
    }

    void addFallbackRow(const QString& name,
                        const QStringList& selections,
                        bool enabled)
    {
        const int row = fallbacks->rowCount();
        fallbacks->insertRow(row);
        QTableWidgetItem* enable = new QTableWidgetItem();
        enable->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        enable->setCheckState(enabled ? Qt::Checked : Qt::Unchecked);
        fallbacks->setItem(row, eFallbackColumnEnable, enable);
        fallbacks->setItem(row, eFallbackColumnName, new QTableWidgetItem(name));
        fallbacks->setItem(row, eFallbackColumnSelections, new QTableWidgetItem(selections.join(QLatin1Char(' '))));
    }

    void fillPopulation(const SceneViewport::LoadMaskEdits& edits)
    {
        populateAll->setChecked(!edits.masks.populationMasked);
        const QStringList selected = selectedPaths(populationList);
        populationList->clear();
        const QBrush grey = popup->palette().brush(QPalette::Disabled, QPalette::Text);
        for (const std::string& path : listedPopulation(edits)) {
            QTreeWidgetItem* item = new QTreeWidgetItem(populationList);
            item->setText(0, QString::fromStdString(path));
            const bool absent = sourcesRead && (missing.count(path) > 0);
            if (absent) {
                item->setText(1, SceneLoadMasksPopup::tr("not in scene"));
            }
            if (absent || !edits.masks.populationMasked) {
                item->setForeground(0, grey);
                item->setForeground(1, grey);
            }
            item->setSelected(selected.contains(item->text(0)));
        }
        const bool empty = edits.masks.populationMasked && edits.masks.populationPaths.empty();
        populationMessage->setText(empty ? SceneLoadMasksPopup::tr("Populate All is off and no path is listed: the stage has no prims.") : QString());
        populationMessage->setVisible(empty);
    }

    void fillRules(const SceneViewport::LoadMaskEdits& edits)
    {
        loadRules.clear();
        hasRules = viewport && viewport->getRenderer().getStageLoadRules(&loadRules);
        const SceneLoadRules::const_iterator root = loadRules.find("/");
        const bool rootAll = (root != loadRules.end()) && (root->second == eSceneLoadRuleAll);
        const bool anyNone = std::any_of(loadRules.begin(), loadRules.end(), [](const std::pair<const std::string, SceneLoadRuleEnum>& rule) {
            return rule.second == eSceneLoadRuleNone;
        });
        loadAll->setChecked(rootAll || (edits.loadAllPayloads && !anyNone));
        const QStringList selected = selectedPaths(rules);
        rules->clear();
        const QBrush grey = popup->palette().brush(QPalette::Disabled, QPalette::Text);
        const QString ruleLabels[] = { SceneLoadMasksPopup::tr("All"), SceneLoadMasksPopup::tr("Only"), SceneLoadMasksPopup::tr("None") };
        for (const std::pair<const std::string, SceneLoadRuleEnum>& rule : loadRules) {
            QTreeWidgetItem* item = new QTreeWidgetItem(rules);
            item->setText(0, QString::fromStdString(rule.first));
            item->setText(1, ruleLabels[rule.second]);
            item->setData(1, Qt::UserRole, QString::fromUtf8(kRuleNames[rule.second]));
            if (!isPopulated(rule.first, edits.masks)) {
                item->setText(2, SceneLoadMasksPopup::tr("not populated"));
                for (int column = 0; column < 3; ++column) {
                    item->setForeground(column, grey);
                }
            } else if (sourcesRead && (missing.count(rule.first) > 0)) {
                item->setText(2, SceneLoadMasksPopup::tr("not in scene"));
                for (int column = 0; column < 3; ++column) {
                    item->setForeground(column, grey);
                }
            }
            item->setSelected(selected.contains(item->text(0)));
        }
    }

    void fillLayers(const SceneViewport::LoadMaskEdits& edits)
    {
        std::map<std::string, std::string> rows;
        for (std::size_t i = 0; i < sources.layers.size(); ++i) {
            const std::string owner = (i < sources.owners.size()) ? sources.owners[i] : std::string();
            rows[sources.layers[i]] = owner;
            if (!owner.empty()) {
                knownOwners[sources.layers[i]] = owner;
            }
        }
        for (const std::string& muted : edits.masks.mutedLayers) {
            const std::map<std::string, std::string>::const_iterator owner = knownOwners.find(muted);
            rows[muted] = (owner != knownOwners.end()) ? owner->second : std::string();
        }
        layers->clear();
        for (const std::pair<const std::string, std::string>& row : rows) {
            QTreeWidgetItem* item = new QTreeWidgetItem(layers);
            item->setText(0, QString::fromStdString(row.first));
            item->setText(1, QString::fromStdString(row.second));
            item->setToolTip(0, item->text(0));
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            const bool muted = std::binary_search(edits.masks.mutedLayers.begin(), edits.masks.mutedLayers.end(), row.first);
            item->setCheckState(0, muted ? Qt::Checked : Qt::Unchecked);
        }
    }

    void fillFallbacks(const SceneViewport::LoadMaskEdits& edits)
    {
        SceneLoadSet::VariantFallbacks enabled;
        SceneLoadSet::VariantFallbacks disabled;
        readFallbackTable(&enabled, &disabled);
        if ((enabled == edits.masks.variantFallbacks) && (disabled == edits.disabledFallbacks)) {
            return;
        }
        fallbacks->setRowCount(0);
        std::map<std::string, std::pair<std::vector<std::string>, bool>> rows;
        for (const std::pair<const std::string, std::vector<std::string>>& entry : edits.disabledFallbacks) {
            rows[entry.first] = std::make_pair(entry.second, false);
        }
        for (const std::pair<const std::string, std::vector<std::string>>& entry : edits.masks.variantFallbacks) {
            rows[entry.first] = std::make_pair(entry.second, true);
        }
        for (const std::pair<const std::string, std::pair<std::vector<std::string>, bool>>& row : rows) {
            addFallbackRow(QString::fromStdString(row.first), toQt(row.second.first), row.second.second);
        }
    }

    void fill()
    {
        const SceneViewport::LoadMaskEdits edits = getEdits();
        filling = true;
        fillPopulation(edits);
        fillRules(edits);
        fillLayers(edits);
        fillFallbacks(edits);
        filling = false;
        const bool usable = !viewport.isNull();
        for (QWidget* editor : editors) {
            editor->setEnabled(usable);
        }
        if (createNode) {
            createNode->setEnabled(usable && bool(SceneSelectionActions::viewerLoadMasks(viewport.data())));
        }
        publishState();
    }

    void publishState()
    {
        QObject* target = mirror ? mirror.data() : popup->parent();
        if (!target) {
            return;
        }
        target->setProperty("natronSceneGraphLoadMaskOpen", popup->isVisible());
        target->setProperty("natronSceneGraphLoadMaskLoadAll", loadAll->isChecked());
        QStringList ruleList;
        for (const std::pair<const std::string, SceneLoadRuleEnum>& rule : loadRules) {
            ruleList.push_back(QString::fromStdString(rule.first) + QLatin1Char('=') + QString::fromUtf8(kRuleNames[rule.second]));
        }
        target->setProperty("natronSceneGraphLoadMaskRules", ruleList);
        QStringList missingList;
        for (const std::string& path : missing) {
            missingList.push_back(QString::fromStdString(path));
        }
        target->setProperty("natronSceneGraphLoadMaskMissing", missingList);
        QStringList layerList;
        QStringList ownerList;
        for (int row = 0; row < layers->topLevelItemCount(); ++row) {
            layerList.push_back(layers->topLevelItem(row)->text(0));
            ownerList.push_back(layers->topLevelItem(row)->text(1));
        }
        target->setProperty("natronSceneGraphLoadMaskLayers", layerList);
        target->setProperty("natronSceneGraphLoadMaskOwners", ownerList);
        target->setProperty("natronSceneGraphLoadMaskVariantSets", toQt(sources.variantSets));
        target->setProperty("natronSceneGraphLoadMaskSourcesBusy", reading || readWanted);
    }

    void startRead()
    {
        if (!viewport || !popup->isVisible()) {
            return;
        }
        if (reading) {
            readWanted = true;
            publishState();

            return;
        }
        if (reader.joinable()) {
            reader.join();
        }
        readWanted = false;
        reading = true;
        const SceneViewport::LoadMaskEdits edits = getEdits();
        std::vector<std::string> paths = edits.masks.populationPaths;
        paths.insert(paths.end(), edits.heldPopulationPaths.begin(), edits.heldPopulationPaths.end());
        for (const std::pair<const std::string, SceneLoadRuleEnum>& rule : loadRules) {
            paths.push_back(rule.first);
        }
        const std::shared_ptr<RendererGate> readGate = gate;
        const QPointer<SceneLoadMasksPopup> target(popup);
        reader = std::thread([readGate, target, paths]() {
            SceneViewportRenderer::LoadMaskSources found;
            bool read = false;
            {
                std::shared_lock<std::shared_mutex> lock(readGate->mutex);
                if (readGate->renderer && !readGate->cancelled) {
                    read = readGate->renderer->readLoadMaskSources(paths, &found, [readGate]() { return readGate->cancelled.load(); });
                }
            }
            if (readGate->cancelled) {
                return;
            }
            QMetaObject::invokeMethod(qApp, [target, found, read]() {
                if (target) {
                    target->_imp->onRead(found, read);
                } }, Qt::QueuedConnection);
        });
        publishState();
    }

    void onRead(const SceneViewportRenderer::LoadMaskSources& found,
                bool read)
    {
        reading = false;
        if (read) {
            sources = found;
            missing = std::set<std::string>(found.missing.begin(), found.missing.end());
            sourcesRead = true;
        } else {
            sources = SceneViewportRenderer::LoadMaskSources();
            missing.clear();
            sourcesRead = false;
        }
        variantSetNames->setStringList(toQt(sources.variantSets));
        fill();
        if (readWanted) {
            startRead();
        }
    }
};

SceneLoadMasksPopup::SceneLoadMasksPopup(SceneViewport* viewport,
                                         const std::function<QStringList()>& selection,
                                         const std::function<void()>& createConfigureStage,
                                         QObject* mirror,
                                         QWidget* parent)
    : QWidget(parent, Qt::Tool)
    , _imp(new Implementation(this))
{
    setObjectName(QString::fromUtf8("sceneGraphLoadMasksPopup"));
    setWindowTitle(tr("Load Masks"));
    _imp->viewport = viewport;
    _imp->selection = selection;
    _imp->createConfigureStage = createConfigureStage;
    _imp->mirror = mirror;
    if (viewport) {
        _imp->gate->renderer = &viewport->getRenderer();
        const std::shared_ptr<RendererGate> gate = _imp->gate;
        QObject::connect(viewport, &SceneViewport::closing, viewport, [gate]() {
            gate->cancelled = true;
            std::unique_lock<std::shared_mutex> lock(gate->mutex);
            gate->renderer = nullptr;
        });
        QObject::connect(viewport, &SceneViewport::loadMasksChanged, this, [this]() { _imp->refreshDebounce.start(); });
        QObject::connect(viewport, &SceneViewport::stageLoadsChanged, this, [this]() { _imp->refreshDebounce.start(); });
        QObject::connect(viewport, &SceneViewport::sceneSynced, this, [this]() { _imp->refreshDebounce.start(); });
        // QWidget's destructor signals this after SceneViewport's has run, before QPointer clears.
        QObject::connect(viewport, &QObject::destroyed, this, [this]() {
            _imp->viewport.clear();
            _imp->fill();
        });
    }
    _imp->refreshDebounce.setSingleShot(true);
    _imp->refreshDebounce.setInterval(100);
    QObject::connect(&_imp->refreshDebounce, &QTimer::timeout, this, [this]() { refresh(); });

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    QGroupBox* population = new QGroupBox(tr("Population"), this);
    QVBoxLayout* populationLayout = new QVBoxLayout(population);
    _imp->populateAll = new QCheckBox(tr("Populate All"), population);
    _imp->populateAll->setObjectName(QString::fromUtf8("sceneGraphLoadMaskPopulateAll"));
    _imp->populateAll->setToolTip(tr("Populates every prim of the stage. Turned off, only the listed paths, their ancestors and their "
                                     "descendants are on the stage; the list is kept while it is on."));
    _imp->editors.push_back(_imp->populateAll);
    populationLayout->addWidget(_imp->populateAll);
    _imp->populationList = _imp->makeTree("sceneGraphLoadMaskPopulationList", QStringList { tr("Path"), tr("State") });
    populationLayout->addWidget(_imp->populationList);
    QHBoxLayout* populationEntryLayout = new QHBoxLayout();
    _imp->populationEntry = new QLineEdit(population);
    _imp->populationEntry->setObjectName(QString::fromUtf8("sceneGraphLoadMaskPopulationEntry"));
    _imp->populationEntry->setPlaceholderText(tr("Prim paths, separated by spaces or commas"));
    _imp->editors.push_back(_imp->populationEntry);
    populationEntryLayout->addWidget(_imp->populationEntry, 1);
    QPushButton* populationAdd = _imp->makeButton("sceneGraphLoadMaskPopulationAdd", tr("Add"), tr("Adds the paths typed beside it to the list."));
    populationEntryLayout->addWidget(populationAdd);
    QPushButton* populationPaste = _imp->makeButton("sceneGraphLoadMaskPopulationPaste", tr("Paste"), tr("Adds the prim paths on the clipboard to the list."));
    populationEntryLayout->addWidget(populationPaste);
    populationLayout->addLayout(populationEntryLayout);
    QHBoxLayout* populationButtons = new QHBoxLayout();
    QPushButton* populationAddSelected = _imp->makeButton("sceneGraphLoadMaskPopulationAddSelected", tr("Add Selected"), tr("Adds the rows selected in the Scene Graph to the list."));
    QPushButton* populationRemove = _imp->makeButton("sceneGraphLoadMaskPopulationRemove", tr("Remove"), tr("Takes the selected paths off the list."));
    QPushButton* populationRemoveWithChildren = _imp->makeButton("sceneGraphLoadMaskPopulationRemoveWithChildren", tr("Remove With Children"),
                                                                 tr("Takes the selected paths, and the listed paths below them or below the rows selected in the "
                                                                    "Scene Graph, off the list."));
    populationButtons->addWidget(populationAddSelected);
    populationButtons->addWidget(populationRemove);
    populationButtons->addWidget(populationRemoveWithChildren);
    populationButtons->addStretch(1);
    populationLayout->addLayout(populationButtons);
    _imp->populationMessage = new QLabel(population);
    _imp->populationMessage->setObjectName(QString::fromUtf8("sceneGraphLoadMaskPopulationMessage"));
    _imp->populationMessage->setWordWrap(true);
    _imp->populationMessage->setVisible(false);
    populationLayout->addWidget(_imp->populationMessage);
    layout->addWidget(population);

    QGroupBox* payloads = new QGroupBox(tr("Payloads"), this);
    QVBoxLayout* payloadsLayout = new QVBoxLayout(payloads);
    _imp->loadAll = new QCheckBox(tr("Load All Payloads"), payloads);
    _imp->loadAll->setObjectName(QString::fromUtf8("sceneGraphLoadMaskLoadAll"));
    _imp->loadAll->setToolTip(tr("Loads every payload of the stage, a few at a time; turned off, unloads them all."));
    _imp->editors.push_back(_imp->loadAll);
    payloadsLayout->addWidget(_imp->loadAll);
    _imp->rules = _imp->makeTree("sceneGraphLoadMaskRules", QStringList { tr("Path"), tr("Rule"), tr("State") });
    _imp->rules->setToolTip(tr("The stage's payload rules: All loads the prim's payload and those below it, Only its own, None neither."));
    payloadsLayout->addWidget(_imp->rules);
    QHBoxLayout* ruleEntryLayout = new QHBoxLayout();
    _imp->ruleEntry = new QLineEdit(payloads);
    _imp->ruleEntry->setObjectName(QString::fromUtf8("sceneGraphLoadMaskRuleEntry"));
    _imp->ruleEntry->setPlaceholderText(tr("Prim paths to load with all below them"));
    _imp->editors.push_back(_imp->ruleEntry);
    ruleEntryLayout->addWidget(_imp->ruleEntry, 1);
    QPushButton* ruleAddSelected = _imp->makeButton("sceneGraphLoadMaskRuleAddSelected", tr("Add Selected"),
                                                    tr("Loads the rows selected in the Scene Graph with everything below them."));
    ruleEntryLayout->addWidget(ruleAddSelected);
    payloadsLayout->addLayout(ruleEntryLayout);
    QHBoxLayout* ruleButtons = new QHBoxLayout();
    ruleButtons->addWidget(new QLabel(tr("Set Selected To"), payloads));
    QPushButton* ruleAll = _imp->makeButton("sceneGraphLoadMaskRule_all", tr("All"), tr("Loads the selected rules' prims with every payload below them."));
    QPushButton* ruleOnly = _imp->makeButton("sceneGraphLoadMaskRule_only", tr("Only"), tr("Loads the selected rules' own payloads and none below them."));
    QPushButton* ruleNone = _imp->makeButton("sceneGraphLoadMaskRule_none", tr("None"), tr("Unloads the selected rules' payloads and every one below them."));
    QPushButton* ruleRemove = _imp->makeButton("sceneGraphLoadMaskRuleRemove", tr("Remove"),
                                               tr("Takes the selected rules off: each prim then loads as the nearest rule above it says."));
    ruleButtons->addWidget(ruleAll);
    ruleButtons->addWidget(ruleOnly);
    ruleButtons->addWidget(ruleNone);
    ruleButtons->addStretch(1);
    ruleButtons->addWidget(ruleRemove);
    payloadsLayout->addLayout(ruleButtons);
    layout->addWidget(payloads);

    QGroupBox* muted = new QGroupBox(tr("Muted Layers"), this);
    QVBoxLayout* mutedLayout = new QVBoxLayout(muted);
    _imp->layers = _imp->makeTree("sceneGraphLoadMaskLayers", QStringList { tr("Layer"), tr("Node") });
    _imp->layers->setToolTip(tr("The file layers the stage composes. A checked layer is muted: the stage composes as if it were not there."));
    _imp->layers->setSelectionMode(QAbstractItemView::NoSelection);
    mutedLayout->addWidget(_imp->layers);
    layout->addWidget(muted);

    QGroupBox* variants = new QGroupBox(tr("Variant Fallbacks"), this);
    QVBoxLayout* variantsLayout = new QVBoxLayout(variants);
    _imp->fallbacks = new QTableWidget(0, eFallbackColumnCount, variants);
    _imp->fallbacks->setObjectName(QString::fromUtf8("sceneGraphLoadMaskFallbacks"));
    _imp->fallbacks->setHorizontalHeaderLabels(QStringList { tr("Enable"), tr("Variant Set Name"), tr("Fallback Selections") });
    _imp->fallbacks->setToolTip(tr("For each variant set a prim has no selection for, the first of the fallback selections, separated by "
                                   "spaces or commas, that the set has."));
    _imp->fallbacks->horizontalHeader()->setSectionResizeMode(eFallbackColumnEnable, QHeaderView::ResizeToContents);
    _imp->fallbacks->horizontalHeader()->setSectionResizeMode(eFallbackColumnName, QHeaderView::Stretch);
    _imp->fallbacks->horizontalHeader()->setSectionResizeMode(eFallbackColumnSelections, QHeaderView::Stretch);
    _imp->fallbacks->verticalHeader()->setVisible(false);
    _imp->fallbacks->setSelectionBehavior(QAbstractItemView::SelectRows);
    _imp->fallbacks->setMinimumHeight(110);
    _imp->variantSetNames = new QStringListModel(this);
    _imp->fallbacks->setItemDelegate(new VariantSetDelegate(_imp->variantSetNames, _imp->fallbacks));
    _imp->editors.push_back(_imp->fallbacks);
    variantsLayout->addWidget(_imp->fallbacks);
    QHBoxLayout* fallbackButtons = new QHBoxLayout();
    QPushButton* fallbackAdd = _imp->makeButton("sceneGraphLoadMaskFallbackAdd", tr("Add"), tr("Adds an enabled row to fill in."));
    QPushButton* fallbackRemove = _imp->makeButton("sceneGraphLoadMaskFallbackRemove", tr("Remove"), tr("Takes the selected rows off."));
    fallbackButtons->addWidget(fallbackAdd);
    fallbackButtons->addWidget(fallbackRemove);
    fallbackButtons->addStretch(1);
    variantsLayout->addLayout(fallbackButtons);
    layout->addWidget(variants);

    QHBoxLayout* bottom = new QHBoxLayout();
    QPushButton* reset = _imp->makeButton("sceneGraphLoadMaskReset", tr("Reset All Load Masks"),
                                          tr("Empties the population paths, the payload rules, the muted layers and the variant fallbacks. Populate "
                                             "All and Load All Payloads stay as they are."));
    bottom->addWidget(reset);
    bottom->addStretch(1);
    _imp->createNode = new QPushButton(tr("Create USDConfigureStage From Load Masks"), this);
    _imp->createNode->setObjectName(QString::fromUtf8("sceneGraphLoadMaskCreateNode"));
    _imp->createNode->setToolTip(tr("Creates a USDConfigureStage after the viewed node that holds these masks and payload rules, and "
                                    "views it. Renders and writes of its output load what the viewer loads. Off while nothing is "
                                    "masked and every payload loads."));
    _imp->createNode->setAutoDefault(false);
    bottom->addWidget(_imp->createNode);
    layout->addLayout(bottom);

    QObject::connect(_imp->populateAll, &QCheckBox::toggled, this, [this](bool on) {
        if (!_imp->filling) {
            _imp->setPopulateAll(on);
        }
    });
    const auto addTyped = [this]() {
        _imp->addPopulation(splitPaths(_imp->populationEntry->text()));
        _imp->populationEntry->clear();
    };
    QObject::connect(_imp->populationEntry, &QLineEdit::returnPressed, this, addTyped);
    QObject::connect(populationAdd, &QPushButton::clicked, this, addTyped);
    QObject::connect(populationPaste, &QPushButton::clicked, this, [this]() { _imp->addPopulation(splitPaths(QApplication::clipboard()->text())); });
    QObject::connect(populationAddSelected, &QPushButton::clicked, this, [this]() {
        if (_imp->selection) {
            _imp->addPopulation(_imp->selection());
        }
    });
    QObject::connect(populationRemove, &QPushButton::clicked, this, [this]() { _imp->removePopulation(_imp->selectedPaths(_imp->populationList), false); });
    QObject::connect(populationRemoveWithChildren, &QPushButton::clicked, this, [this]() {
        QStringList roots = _imp->selectedPaths(_imp->populationList);
        if (_imp->selection) {
            roots.append(_imp->selection());
        }
        _imp->removePopulation(roots, true);
    });
    QObject::connect(_imp->loadAll, &QCheckBox::toggled, this, [this](bool on) {
        if (!_imp->filling) {
            _imp->setLoadAll(on);
        }
    });
    QObject::connect(_imp->ruleEntry, &QLineEdit::returnPressed, this, [this]() {
        _imp->setRule(splitPaths(_imp->ruleEntry->text()), eSceneLoadRuleAll);
        _imp->ruleEntry->clear();
    });
    QObject::connect(ruleAddSelected, &QPushButton::clicked, this, [this]() {
        if (_imp->selection) {
            _imp->setRule(_imp->selection(), eSceneLoadRuleAll);
        }
    });
    QObject::connect(ruleAll, &QPushButton::clicked, this, [this]() { _imp->setRule(_imp->selectedPaths(_imp->rules), eSceneLoadRuleAll); });
    QObject::connect(ruleOnly, &QPushButton::clicked, this, [this]() { _imp->setRule(_imp->selectedPaths(_imp->rules), eSceneLoadRuleOnly); });
    QObject::connect(ruleNone, &QPushButton::clicked, this, [this]() { _imp->setRule(_imp->selectedPaths(_imp->rules), eSceneLoadRuleNone); });
    QObject::connect(ruleRemove, &QPushButton::clicked, this, [this]() { _imp->removeRules(_imp->selectedPaths(_imp->rules)); });
    QObject::connect(_imp->layers, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int column) {
        if (_imp->filling || (column != 0)) {
            return;
        }
        SceneViewport::LoadMaskEdits edits = _imp->getEdits();
        std::vector<std::string>& mutedLayers = edits.masks.mutedLayers;
        const std::string identifier = item->text(0).toStdString();
        mutedLayers.erase(std::remove(mutedLayers.begin(), mutedLayers.end(), identifier), mutedLayers.end());
        if (item->checkState(0) == Qt::Checked) {
            mutedLayers.push_back(identifier);
        }
        std::sort(mutedLayers.begin(), mutedLayers.end());
        _imp->commit(edits);
    });
    QObject::connect(_imp->fallbacks, &QTableWidget::itemChanged, this, [this]() { _imp->commitFallbacks(); });
    QObject::connect(fallbackAdd, &QPushButton::clicked, this, [this]() {
        _imp->filling = true;
        _imp->addFallbackRow(QString(), QStringList(), true);
        _imp->filling = false;
        const int row = _imp->fallbacks->rowCount() - 1;
        _imp->fallbacks->setCurrentCell(row, eFallbackColumnName);
        _imp->fallbacks->editItem(_imp->fallbacks->item(row, eFallbackColumnName));
    });
    QObject::connect(fallbackRemove, &QPushButton::clicked, this, [this]() {
        std::set<int> rows;
        for (const QModelIndex& index : _imp->fallbacks->selectionModel()->selectedRows()) {
            rows.insert(index.row());
        }
        if (rows.empty() && (_imp->fallbacks->currentRow() >= 0)) {
            rows.insert(_imp->fallbacks->currentRow());
        }
        _imp->filling = true;
        for (std::set<int>::const_reverse_iterator row = rows.rbegin(); row != rows.rend(); ++row) {
            _imp->fallbacks->removeRow(*row);
        }
        _imp->filling = false;
        _imp->commitFallbacks();
    });
    QObject::connect(_imp->createNode, &QPushButton::clicked, this, [this]() {
        if (_imp->createConfigureStage) {
            _imp->createConfigureStage();
        }
    });
    QObject::connect(reset, &QPushButton::clicked, this, [this]() {
        SceneViewport::LoadMaskEdits edits = _imp->getEdits();
        edits.masks.populationPaths.clear();
        edits.heldPopulationPaths.clear();
        edits.masks.mutedLayers.clear();
        edits.masks.variantFallbacks.clear();
        edits.disabledFallbacks.clear();
        _imp->filling = true;
        _imp->fallbacks->setRowCount(0);
        _imp->filling = false;
        _imp->commit(edits);
        _imp->setRule(QStringList(QString::fromUtf8("/")), _imp->loadAll->isChecked() ? eSceneLoadRuleAll : eSceneLoadRuleNone);
    });

    resize(620, 840);
    _imp->fill();
}

SceneLoadMasksPopup::~SceneLoadMasksPopup()
{
    // A parent being destroyed is not one to set properties on, and its guard is cleared by then.
    if (_imp->mirror) {
        _imp->mirror->setProperty("natronSceneGraphLoadMaskOpen", false);
    }
}

SceneViewport*
SceneLoadMasksPopup::getViewport() const
{
    return _imp->viewport.data();
}

void
SceneLoadMasksPopup::refresh()
{
    _imp->fill();
    _imp->startRead();
}

void
SceneLoadMasksPopup::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    refresh();
}

void
SceneLoadMasksPopup::hideEvent(QHideEvent* e)
{
    QWidget::hideEvent(e);
    _imp->refreshDebounce.stop();
    _imp->publishState();
}

NATRON_NAMESPACE_EXIT
