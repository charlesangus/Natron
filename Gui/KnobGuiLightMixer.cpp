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

#include "KnobGuiLightMixer.h"

#include <algorithm>
#include <exception>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelection>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QTreeView>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <QtConcurrentRun>
#include <QtCore/QEvent>
#include <QtCore/QMetaObject>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/USDLightMixer.h"
#include "Engine/Project.h"
#include "Engine/TLSHolder.h"
#include "Engine/UndoRecorder.h"

#include "Gui/Button.h"
#include "Gui/ColorSelectorWidget.h"
#include "Gui/Gui.h"
#include "Gui/GuiMacros.h"
#include "Gui/SceneSelectionActions.h"
#include "Gui/SceneViewport.h"
#include "Gui/SpinBox.h"
#include "Gui/ViewerTab.h"

NATRON_NAMESPACE_ENTER

namespace {
// How often a showing table looks for changes of its input, the node's knobs and the viewer.
const int kPollIntervalMs = 300;

USDLightMixer*
mixerOf(const KnobIPtr& knob)
{
    return knob ? dynamic_cast<USDLightMixer*>(knob->getHolder()) : nullptr;
}

U64
inputHashOf(const LightMixerListing& listing)
{
    EffectInstancePtr input = listing.input.lock();
    NodePtr node = input ? input->getNode() : NodePtr();

    return node ? node->getHashValue() : 0;
}

bool
sameListing(const LightMixerListing& a,
            U64 aHash,
            const LightMixerListing& b,
            U64 bHash)
{
    if ((aHash != bHash) || (a.input.lock() != b.input.lock()) || (a.pattern != b.pattern) || (a.time != b.time)
        || (a.framesPerSecond != b.framesPerSecond) || (a.context.id != b.context.id) || !a.context.hasSameLoadSet(b.context)
        || (a.groups.size() != b.groups.size())) {
        return false;
    }
    for (std::size_t i = 0; i < a.groups.size(); ++i) {
        if ((a.groups[i].index != b.groups[i].index) || (a.groups[i].includes != b.groups[i].includes) || (a.groups[i].excludes != b.groups[i].excludes)) {
            return false;
        }
    }

    return true;
}

bool
isNumberColumn(int column)
{
    return (column == LightMixerModel::eColumnIntensity) || (column == LightMixerModel::eColumnExposure) || (column == LightMixerModel::eColumnColorTemperature)
        || (column == LightMixerModel::eColumnDiffuse) || (column == LightMixerModel::eColumnSpecular);
}

// Number cells edit in the spin box the knobs' own GUIs use.
class LightMixerDelegate
    : public QStyledItemDelegate {
public:
    explicit LightMixerDelegate(QObject* parent)
        : QStyledItemDelegate(parent)
    {
    }

    QWidget* createEditor(QWidget* parent,
                          const QStyleOptionViewItem& option,
                          const QModelIndex& index) const override
    {
        if (!isNumberColumn(index.column())) {
            return QStyledItemDelegate::createEditor(parent, option, index);
        }
        SpinBox* editor = new SpinBox(parent, SpinBox::eSpinBoxTypeDouble);
        editor->decimals((index.column() == LightMixerModel::eColumnColorTemperature) ? 0 : 3);

        return editor;
    }

    void setEditorData(QWidget* editor,
                       const QModelIndex& index) const override
    {
        if (SpinBox* spin = dynamic_cast<SpinBox*>(editor)) {
            spin->setValue(index.data(Qt::EditRole).toDouble());

            return;
        }
        QStyledItemDelegate::setEditorData(editor, index);
    }

    void setModelData(QWidget* editor,
                      QAbstractItemModel* model,
                      const QModelIndex& index) const override
    {
        if (SpinBox* spin = dynamic_cast<SpinBox*>(editor)) {
            const double value = spin->value();
            if (value != index.data(Qt::EditRole).toDouble()) {
                model->setData(index, value, Qt::EditRole);
            }

            return;
        }
        QStyledItemDelegate::setModelData(editor, model, index);
    }
};
} // anonymous namespace

struct LightMixerTableState {
    struct SelectedRow {
        // The group of a group row, -1 for a light row.
        int group = -1;
        // The light of a light row.
        std::string path;
        // The group a light row sits under, -1 at the top level.
        int parentGroup = -1;
    };

    // What the last listing started was made from, compared with each poll's.
    LightMixerListing listing;
    U64 inputHash = 0;
    bool haveListing = false;
    int generation = 0;
    bool updating = false;
    bool listed = false;
    std::vector<LightMixerRow> rows;
    // Why nothing is listed, or the listing's error.
    QString message;
    QString filter;
    std::vector<SelectedRow> selected;
    std::set<int> expanded;
    int scroll = 0;
    QPointer<KnobGuiLightMixer> gui;
};

namespace {
typedef std::map<const KnobI*, std::pair<KnobIWPtr, std::shared_ptr<LightMixerTableState>>> StateMap;

// Main thread only, like the GUIs that use it.
StateMap&
states()
{
    static StateMap map;

    return map;
}

std::shared_ptr<LightMixerTableState>
stateFor(const KnobIPtr& knob)
{
    StateMap& map = states();

    for (StateMap::iterator it = map.begin(); it != map.end();) {
        if (it->second.first.expired()) {
            it = map.erase(it);
        } else {
            ++it;
        }
    }
    StateMap::iterator found = map.find(knob.get());
    if (found != map.end()) {
        return found->second.second;
    }
    std::shared_ptr<LightMixerTableState> state = std::make_shared<LightMixerTableState>();
    map[knob.get()] = std::make_pair(KnobIWPtr(knob), state);

    return state;
}
} // anonymous namespace

bool
KnobGuiLightMixer::isMixerKnob(const KnobIPtr& knob)
{
    return mixerOf(knob) && (knob->getName() == kUSDLightMixerParamMixerTable);
}

KnobGuiLightMixer::KnobGuiLightMixer(KnobIPtr knob,
                                     KnobGuiContainerI* container)
    : KnobGui(knob, container)
    , _knob(knob)
    , _state(stateFor(knob))
    , _widget(0)
    , _filter(0)
    , _status(0)
    , _newGroup(0)
    , _tree(0)
    , _deleteGroupAction(0)
    , _model(0)
    , _poll(new QTimer(this))
    , _nodeHash(0)
    , _restoring(false)
{
    _state->gui = this;
    _poll->setInterval(kPollIntervalMs);
    QObject::connect(_poll, &QTimer::timeout, this, [this]() {
        poll();
    });
}

KnobGuiLightMixer::~KnobGuiLightMixer()
{
}

KnobIPtr
KnobGuiLightMixer::getKnob() const
{
    return _knob.lock();
}

void
KnobGuiLightMixer::createWidget(QHBoxLayout* layout)
{
    _widget = new QWidget(layout->parentWidget());
    QVBoxLayout* column = new QVBoxLayout(_widget);
    column->setContentsMargins(0, 0, 0, 0);

    QHBoxLayout* header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    _filter = new QLineEdit(_widget);
    _filter->setObjectName(QString::fromUtf8("LightMixerFilter"));
    _filter->setPlaceholderText(tr("Filter"));
    _filter->setToolTip(tr("Shows only the lights whose path contains this text, and the groups holding them."));
    _filter->setClearButtonEnabled(true);
    _filter->setText(_state->filter);
    QObject::connect(_filter, &QLineEdit::textChanged, this, [this](const QString& text) {
        _state->filter = text;
        saveViewState();
        _restoring = true;
        _model->setFilter(text);
        restoreViewState();
        _restoring = false;
    });
    header->addWidget(_filter, 1);
    _status = new QLabel(_widget);
    _status->setObjectName(QString::fromUtf8("LightMixerStatus"));
    _status->setWordWrap(true);
    header->addWidget(_status, 1);
    _newGroup = new Button(tr("New Group"), _widget);
    _newGroup->setObjectName(QString::fromUtf8("LightMixerNewGroup"));
    _newGroup->setToolTip(tr("Makes a group of the selected lights, which it includes by path."));
    QObject::connect(_newGroup, &QPushButton::clicked, this, [this]() {
        onNewGroup();
    });
    header->addWidget(_newGroup);
    column->addLayout(header);

    _model = new LightMixerModel(_knob.lock(), this);
    _model->setFilter(_state->filter);
    _tree = new QTreeView(_widget);
    _tree->setObjectName(QString::fromUtf8("LightMixerTree"));
    _tree->setModel(_model);
    _tree->setItemDelegate(new LightMixerDelegate(_tree));
    _tree->setUniformRowHeights(true);
    _tree->setAllColumnsShowFocus(true);
    _tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    _tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    _tree->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed | QAbstractItemView::SelectedClicked);
    _tree->setContextMenuPolicy(Qt::CustomContextMenu);
    _tree->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    _tree->setMinimumHeight(_tree->fontMetrics().height() * 14);
    _widget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    layout->parentWidget()->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    QHeaderView* treeHeader = _tree->header();
    treeHeader->setStretchLastSection(true);
    treeHeader->setSectionResizeMode(QHeaderView::Interactive);
    treeHeader->setSectionResizeMode(LightMixerModel::eColumnPath, QHeaderView::ResizeToContents);
    treeHeader->setSectionResizeMode(LightMixerModel::eColumnType, QHeaderView::ResizeToContents);
    for (int c = LightMixerModel::eColumnEnable; c <= LightMixerModel::eColumnSolo; ++c) {
        treeHeader->resizeSection(c, TO_DPIX(46));
    }
    for (int c = LightMixerModel::eColumnIntensity; c < LightMixerModel::eColumnCount; ++c) {
        treeHeader->resizeSection(c, TO_DPIX(64));
    }
    treeHeader->resizeSection(LightMixerModel::eColumnColor, TO_DPIX(110));
    treeHeader->resizeSection(LightMixerModel::eColumnColorTemperature, TO_DPIX(80));
    QObject::connect(_tree->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this]() {
        onRowsSelected();
    });
    QObject::connect(_tree, &QTreeView::expanded, this, [this](const QModelIndex& index) {
        if (!_restoring && (_model->groupIndexOf(index) >= 0)) {
            _state->expanded.insert(_model->groupIndexOf(index));
        }
    });
    QObject::connect(_tree, &QTreeView::collapsed, this, [this](const QModelIndex& index) {
        if (!_restoring && (_model->groupIndexOf(index) >= 0)) {
            _state->expanded.erase(_model->groupIndexOf(index));
        }
    });
    QObject::connect(_tree, &QAbstractItemView::doubleClicked, this, [this](const QModelIndex& index) {
        onDoubleClicked(index);
    });
    QObject::connect(_tree, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        onContextMenu(pos);
    });
    _deleteGroupAction = new QAction(tr("Delete Group"), _tree);
    _deleteGroupAction->setObjectName(QString::fromUtf8("lightMixerDeleteGroup"));
    _deleteGroupAction->setToolTip(tr("Deletes this group. The lights stay in the table."));
    _tree->addAction(_deleteGroupAction);
    QObject::connect(_deleteGroupAction, &QAction::triggered, this, [this]() {
        onDeleteGroupTriggered();
    });
    column->addWidget(_tree, 1);

    _widget->installEventFilter(this);
    layout->addWidget(_widget, 1);

    applyRows();
    refreshColumns();
}

void
KnobGuiLightMixer::removeSpecificGui()
{
    _poll->stop();
    if (_widget) {
        _widget->removeEventFilter(this);
        _widget->deleteLater();
        _widget = 0;
        _filter = 0;
        _status = 0;
        _newGroup = 0;
        _tree = 0;
    }
}

void
KnobGuiLightMixer::_hide()
{
    if (_widget) {
        _widget->hide();
    }
}

void
KnobGuiLightMixer::_show()
{
    if (_widget) {
        _widget->show();
    }
}

bool
KnobGuiLightMixer::eventFilter(QObject* watched,
                               QEvent* event)
{
    if (watched == _widget) {
        // Closing the panel or switching its page hides the widget as well as hiding it directly.
        if (event->type() == QEvent::Show) {
            _poll->start();
            QTimer::singleShot(0, this, [this]() {
                poll();
            });
        } else if (event->type() == QEvent::Hide) {
            _poll->stop();
        }
    }

    return KnobGui::eventFilter(watched, event);
}

void
KnobGuiLightMixer::poll()
{
    KnobIPtr knob = _knob.lock();
    USDLightMixer* mixer = mixerOf(knob);

    if (!mixer || !_widget || !_widget->isVisible() || !_model) {
        return;
    }
    refreshColumns();

    const NodePtr node = mixer->getNode();
    const U64 nodeHash = node ? node->getHashValue() : 0;
    if (nodeHash != _nodeHash) {
        _nodeHash = nodeHash;
        if (_model->needsRebuild()) {
            applyRows();
        } else {
            _model->refreshValues();
        }
    }

    LightMixerListing listing;
    if (!mixer->makeListing(&listing)) {
        const QString message = mixer->getInput(0) ? tr("Not shown in a viewer") : tr("Nothing is connected to the Scene input.");
        if (_state->haveListing || _state->updating || _state->listed || (_state->message != message)) {
            ++_state->generation;
            _state->haveListing = false;
            _state->updating = false;
            _state->listed = false;
            _state->rows.clear();
            _state->message = message;
            applyRows();
        }

        return;
    }
    const U64 inputHash = inputHashOf(listing);
    if (_state->haveListing && sameListing(_state->listing, _state->inputHash, listing, inputHash)) {
        return;
    }
    _state->listing = listing;
    _state->inputHash = inputHash;
    _state->haveListing = true;
    startListing();
}

void
KnobGuiLightMixer::startListing()
{
    const int generation = ++_state->generation;

    _state->updating = true;
    refreshStatus();

    const std::weak_ptr<LightMixerTableState> weakState = _state;
    const LightMixerListing listing = _state->listing;
    QtConcurrent::run([weakState, listing, generation]() {
        std::shared_ptr<std::vector<LightMixerRow>> rows = std::make_shared<std::vector<LightMixerRow>>();
        std::string error;
        bool ok = false;
        try {
            ok = USDLightMixer::listLights(listing, rows.get(), &error);
        } catch (const std::exception& e) {
            error = e.what();
        } catch (...) {
        }
        appPTR->getAppTLS()->cleanupTLSForThread();
        if (!qApp) {
            return;
        }
        QMetaObject::invokeMethod(qApp, [weakState, generation, rows, ok, error]() {
            std::shared_ptr<LightMixerTableState> state = weakState.lock();
            if (!state || (state->generation != generation)) {
                return;
            }
            state->updating = false;
            state->listed = ok;
            state->rows = ok ? *rows : std::vector<LightMixerRow>();
            state->message = ok ? QString() : ( error.empty() ? KnobGuiLightMixer::tr("The lights could not be listed.") : QString::fromStdString(error) );
            if (state->gui) {
                state->gui->onListingDone();
            } }, Qt::QueuedConnection);
    });
}

void
KnobGuiLightMixer::onListingDone()
{
    applyRows();
}

void
KnobGuiLightMixer::applyRows()
{
    if (!_model || !_tree) {
        return;
    }
    saveViewState();
    _restoring = true;
    _model->setRows(_state->rows, _state->listed);
    restoreViewState();
    _restoring = false;
    refreshStatus();
}

void
KnobGuiLightMixer::saveViewState()
{
    if (_tree) {
        _state->scroll = _tree->verticalScrollBar()->value();
    }
}

void
KnobGuiLightMixer::restoreViewState()
{
    if (!_tree || !_model) {
        return;
    }
    QItemSelection selection;
    const auto restoreRow = [this, &selection](const QModelIndex& index,
                                               int parentGroup) {
        const int group = _model->groupIndexOf(index);
        const std::string path = _model->pathOf(index).toStdString();
        for (const LightMixerTableState::SelectedRow& row : _state->selected) {
            if ((row.group == group) && (row.path == path) && (row.parentGroup == parentGroup)) {
                selection.select(index, index.sibling(index.row(), LightMixerModel::eColumnCount - 1));
            }
        }
    };
    for (int r = 0; r < _model->rowCount(); ++r) {
        const QModelIndex index = _model->index(r, 0);
        restoreRow(index, -1);
        const int group = _model->groupIndexOf(index);
        if (group < 0) {
            continue;
        }
        if (_state->expanded.count(group)) {
            _tree->setExpanded(index, true);
        }
        for (int c = 0; c < _model->rowCount(index); ++c) {
            restoreRow(_model->index(c, 0, index), group);
        }
    }
    _tree->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    _tree->verticalScrollBar()->setValue(_state->scroll);
    if (_newGroup) {
        _newGroup->setEnabled(std::any_of(_state->selected.begin(), _state->selected.end(), [](const LightMixerTableState::SelectedRow& row) { return row.group < 0; }));
    }
}

void
KnobGuiLightMixer::refreshColumns()
{
    USDLightMixer* mixer = mixerOf(_knob.lock());

    if (!mixer || !_tree) {
        return;
    }
    const std::pair<const char*, int> toggles[] = {
        std::make_pair(kUSDLightMixerParamShowDiffuse, int(LightMixerModel::eColumnDiffuse)),
        std::make_pair(kUSDLightMixerParamShowSpecular, int(LightMixerModel::eColumnSpecular)),
        std::make_pair(kUSDLightMixerParamShowNormalize, int(LightMixerModel::eColumnNormalize)),
    };
    for (const std::pair<const char*, int>& toggle : toggles) {
        KnobBoolPtr show = std::dynamic_pointer_cast<KnobBool>(mixer->getKnobByName(toggle.first));
        const bool hidden = !show || !show->getValue();
        if (_tree->isColumnHidden(toggle.second) != hidden) {
            _tree->setColumnHidden(toggle.second, hidden);
        }
    }
}

void
KnobGuiLightMixer::refreshStatus()
{
    if (!_status) {
        return;
    }
    QString text;
    if (_state->updating) {
        text = tr("Updating…");
    } else if (!_state->message.isEmpty()) {
        text = _state->message;
    } else if (_state->listed && std::none_of(_state->rows.begin(), _state->rows.end(), [](const LightMixerRow& row) { return row.matched; })) {
        text = tr("The Light Pattern matches no light of the input scene.");
    }
    _status->setText(text);
    _status->setVisible(!text.isEmpty());
}

void
KnobGuiLightMixer::onRowsSelected()
{
    if (_restoring || !_tree || !_model) {
        return;
    }
    _state->selected.clear();
    QStringList paths;
    bool anyLight = false;
    const QModelIndexList rows = _tree->selectionModel()->selectedRows(LightMixerModel::eColumnPath);
    for (const QModelIndex& row : rows) {
        LightMixerTableState::SelectedRow selected;
        selected.group = _model->groupIndexOf(row);
        selected.path = _model->pathOf(row).toStdString();
        selected.parentGroup = _model->groupIndexOf(row.parent());
        _state->selected.push_back(selected);
        anyLight = anyLight || ((selected.group < 0) && !_model->isMissing(row));
        for (const std::string& path : _model->lightPathsOf(row)) {
            const QString light = QString::fromStdString(path);
            if (!paths.contains(light)) {
                paths.push_back(light);
            }
        }
    }
    if (_newGroup) {
        _newGroup->setEnabled(anyLight);
    }

    Gui* gui = getGui();
    ViewerTab* viewer = SceneSelectionActions::selectionViewer(gui);
    SceneViewport* viewport = (viewer && viewer->isShowingScene()) ? viewer->getSceneViewport() : 0;
    if (viewport) {
        viewport->setSelection(paths);
    }
}

void
KnobGuiLightMixer::onNewGroup()
{
    USDLightMixer* mixer = mixerOf(_knob.lock());

    if (!mixer || !_tree || !_model) {
        return;
    }
    std::vector<std::string> paths;
    const QModelIndexList rows = _tree->selectionModel()->selectedRows(LightMixerModel::eColumnPath);
    for (const QModelIndex& row : rows) {
        if ((_model->groupIndexOf(row) >= 0) || _model->isMissing(row)) {
            continue;
        }
        const std::string path = _model->pathOf(row).toStdString();
        if (!path.empty() && (std::find(paths.begin(), paths.end(), path) == paths.end())) {
            paths.push_back(path);
        }
    }
    if (paths.empty()) {
        return;
    }
    std::string includes;
    for (const std::string& path : paths) {
        includes += (includes.empty() ? std::string() : std::string(" ")) + path;
    }
    // The node rebuilds its panel on a later event, which deletes this GUI; nothing here outlives that.
    (void)mixer->addLightGroup(std::string(), includes);
}

void
KnobGuiLightMixer::onDoubleClicked(const QModelIndex& index)
{
    if (index.isValid() && (index.column() == LightMixerModel::eColumnColor)) {
        openColorPicker(index);
    }
}

void
KnobGuiLightMixer::openColorPicker(const QModelIndex& index)
{
    USDLightMixer* mixer = mixerOf(_knob.lock());
    double rgb[3];

    if (!mixer || !_model || !_model->colorAt(index, rgb) || _model->data(index, LightMixerModel::eInstanceProxyRole).toBool()) {
        return;
    }
    const KnobIWPtr weakKnob = _knob;
    const std::string path = _model->pathOf(index).toStdString();
    const int groupIndex = _model->groupIndexOf(index);
    const LightMixerValues* input = _model->inputValuesOf(path);
    const bool haveSeed = (input != nullptr);
    const LightMixerValues seed = input ? *input : LightMixerValues();
    const AppInstancePtr app = mixer->getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    // One undo step for every change the picker makes until it closes.
    UndoStepGuard step(app, tr("Edit Color").toStdString());
    QMenu menu(getGui());
    ColorSelectorWidget* selector = new ColorSelectorWidget(false, project ? project->getColorManagement() : ProjectColorManagementPtr(), &menu);
    QWidgetAction* action = new QWidgetAction(&menu);
    action->setDefaultWidget(selector);
    menu.addAction(action);
    selector->setColor(float(rgb[0]), float(rgb[1]), float(rgb[2]), 1.f);
    QObject::connect(selector, &ColorSelectorWidget::colorChanged, &menu, [weakKnob, path, groupIndex, haveSeed, seed](float r, float g, float b, float) {
        const double color[3] = { r, g, b };
        (void)LightMixerModel::applyColor(weakKnob.lock(), path, groupIndex, haveSeed ? &seed : nullptr, color);
    });
    // A first edit of a light creates its overrides, and the panel rebuild that follows may delete this GUI while the menu runs.
    QPointer<KnobGuiLightMixer> guard(this);
    menu.exec(QCursor::pos());
    if (guard && guard->_model) {
        guard->_model->refreshValues();
    }
}

void
KnobGuiLightMixer::onContextMenu(const QPoint& pos)
{
    if (!_tree || !_model) {
        return;
    }
    std::vector<std::string> missing;
    const QModelIndexList rows = _tree->selectionModel()->selectedRows(LightMixerModel::eColumnPath);
    for (const QModelIndex& row : rows) {
        if (_model->isMissing(row)) {
            missing.push_back(_model->pathOf(row).toStdString());
        }
    }
    const QModelIndex clicked = _tree->indexAt(pos);
    const int clickedGroup = clicked.isValid() ? _model->groupIndexOf(clicked) : -1;
    if (missing.empty() && _model->isMissing(clicked)) {
        missing.push_back(_model->pathOf(clicked).toStdString());
    }
    if (missing.empty() && (clickedGroup < 0)) {
        return;
    }
    const KnobIWPtr weakKnob = _knob;
    QMenu menu(getGui());
    QAction* remove = 0;
    if (!missing.empty()) {
        remove = menu.addAction(tr("Remove Override"));
        remove->setToolTip(tr("Deletes the override knobs of the lights the input scene no longer has."));
    } else {
        _tree->setCurrentIndex(clicked.sibling(clicked.row(), LightMixerModel::eColumnPath));
        menu.addAction(_deleteGroupAction);
    }
    const QAction* chosen = menu.exec(_tree->viewport()->mapToGlobal(pos));
    USDLightMixer* mixer = mixerOf(weakKnob.lock());
    if (!chosen || !mixer) {
        return;
    }
    if (chosen == remove) {
        for (const std::string& path : missing) {
            (void)mixer->removeLightOverrides(path);
        }
    }
}

void
KnobGuiLightMixer::onDeleteGroupTriggered()
{
    if (!_tree || !_model) {
        return;
    }
    const int group = _model->groupIndexOf(_tree->currentIndex());
    USDLightMixer* mixer = mixerOf(_knob.lock());
    if ((group < 0) || !mixer) {
        return;
    }
    (void)mixer->removeLightGroup(group);
}

NATRON_NAMESPACE_EXIT

#include "moc_KnobGuiLightMixer.cpp"
