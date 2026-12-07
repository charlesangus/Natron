/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "Gui/AssetGalleryPanel.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtGui/QAction>
#include <QtGui/QActionGroup>
#include <QtGui/QClipboard>
#include <QtGui/QDesktopServices>
#include <QtGui/QGuiApplication>
#include <QtGui/QKeyEvent>
#include <QtGui/QKeySequence>
#include <QtGui/QMouseEvent>
#include <QtGui/QShortcut>
#include <QtWidgets/QAbstractItemView>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListView>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QSlider>
#include <QtWidgets/QStackedLayout>
#include <QtWidgets/QStyle>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QVBoxLayout>

#include "Engine/AppManager.h"
#include "Engine/AssetGalleryScan.h"
#include "Engine/AssetGallerySidecar.h"
#include "Engine/Knob.h"
#include "Engine/Settings.h"
#include "Gui/AssetGalleryCreate.h"
#include "Gui/AssetGalleryDelegate.h"
#include "Gui/AssetGalleryModel.h"
#include "Gui/AssetGalleryScanner.h"
#include "Gui/AssetGalleryTagDialog.h"
#include "Gui/AssetGalleryThumbnails.h"
#include "Gui/Gui.h"
#include "Gui/SequenceFileDialog.h"

NATRON_NAMESPACE_ENTER

namespace {

// Below this width the filter buttons fold into one menu, so the search field keeps its room.
const int kCollapseWidth = 640;

const char* const kSettingsGroup = "AssetGallery";

QString
str(const char* text)
{
    return QString::fromUtf8(text);
}

QToolButton*
makeToolButton(QWidget* parent,
               const char* objectName)
{
    QToolButton* button = new QToolButton(parent);
    button->setObjectName(str(objectName));
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);

    return button;
}

} // anon namespace

struct AssetGalleryPanel::Implementation {
    AssetGalleryPanel* panel;
    Gui* gui;
    AssetGalleryModel* model = nullptr;
    AssetGalleryFilter* filter = nullptr;
    AssetGalleryScanner* scanner = nullptr;
    AssetGalleryDelegate* delegate = nullptr;

    QWidget* toolbar = nullptr;
    QComboBox* rootCombo = nullptr;
    QToolButton* addFolder = nullptr;
    QToolButton* removeFolder = nullptr;
    QToolButton* refresh = nullptr;
    QLineEdit* search = nullptr;
    QToolButton* starredButton = nullptr;
    QToolButton* tagsButton = nullptr;
    QToolButton* kindButton = nullptr;
    QToolButton* viewModeButton = nullptr;
    QSlider* sizeSlider = nullptr;
    QToolButton* filtersButton = nullptr;

    QAction* starredAction = nullptr;
    QAction* listAction = nullptr;
    QMenu* tagsMenu = nullptr;
    QMenu* kindMenu = nullptr;
    QMenu* folderMenu = nullptr;
    QMenu* filtersMenu = nullptr;
    QAction* kindActions[3] = { nullptr, nullptr, nullptr };

    QStackedLayout* body = nullptr;
    QWidget* empty = nullptr;
    QListView* view = nullptr;
    QLabel* status = nullptr;
    QLabel* message = nullptr;
    QAction* starAction = nullptr;
    QAction* editTagsAction = nullptr;
    QAction* createAction = nullptr;
    QAction* copyPathAction = nullptr;
    QAction* openFolderAction = nullptr;

    QTimer publishTimer;
    QTimer messageTimer;
    QString selectedRoot;
    bool collapsed = false;
    int rootsRequested = 0;
    int rootsApplied = 0;

    Implementation(AssetGalleryPanel* panel,
                   Gui* gui)
        : panel(panel)
        , gui(gui)
    {
    }

    void buildToolbar();
    void buildBody();
    void reloadRoots();
    void rebuildRootCombo();
    void applyRoot();
    void pickRoot(int index);
    void rebuildTagsMenu();
    void rebuildFolderMenu();
    void setKinds(int kinds);
    void setListMode(bool list);
    void setIconSize(int size);
    void updateCollapsed();
    void publishState();
    void addFolderFromDialog();
    void removeSelectedFolder();
    void saveState() const;
    void restoreState();
    std::vector<int> selectedRows(const QModelIndex& extra = QModelIndex()) const;
    QStringList selectedPaths(const QModelIndex& extra = QModelIndex()) const;
    void createReferences(const QStringList& paths);
    bool allStarred(const std::vector<int>& rows) const;
    QString uneditableRoot(const std::vector<int>& rows) const;
    void updateEditActions();
    void toggleStar(const std::vector<int>& rows, bool starred);
    void editTags();
    void showContextMenu(const QPoint& pos);
    void onStarClicked(const QModelIndex& proxyIndex);
    void applyEdit(const std::vector<int>& rows, const std::function<void(AssetGallerySidecar::Edit*)>& fill);
    void showMessage(const QString& text);
};

void
AssetGalleryPanel::Implementation::buildToolbar()
{
    QStyle* style = panel->style();

    toolbar = new QWidget(panel);
    toolbar->setObjectName(str("assetGalleryToolbar"));
    // The toolbar never sets the panel's minimum width; narrow panels fold the filters instead.
    toolbar->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    QHBoxLayout* layout = new QHBoxLayout(toolbar);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->setSpacing(2);

    rootCombo = new QComboBox(toolbar);
    rootCombo->setObjectName(str("assetGalleryRoot"));
    rootCombo->setToolTip(QObject::tr("The library folder whose assets are listed, or all of them."));
    rootCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    rootCombo->setMinimumContentsLength(10);
    layout->addWidget(rootCombo);

    addFolder = makeToolButton(toolbar, "assetGalleryAddFolder");
    addFolder->setIcon(style->standardIcon(QStyle::SP_FileDialogNewFolder));
    addFolder->setText(QObject::tr("Add Folder"));
    addFolder->setToolTip(QObject::tr("Adds a library folder to the ones the gallery lists. The list is kept in the preferences (Asset Gallery Paths)."));
    layout->addWidget(addFolder);

    removeFolder = makeToolButton(toolbar, "assetGalleryRemoveFolder");
    removeFolder->setIcon(style->standardIcon(QStyle::SP_DialogDiscardButton));
    removeFolder->setText(QObject::tr("Remove Folder"));
    removeFolder->setToolTip(QObject::tr("Removes the folder picked in the folder list from the library folders. Its files are kept."));
    layout->addWidget(removeFolder);

    refresh = makeToolButton(toolbar, "assetGalleryRefresh");
    refresh->setIcon(style->standardIcon(QStyle::SP_BrowserReload));
    refresh->setText(QObject::tr("Refresh"));
    refresh->setToolTip(QObject::tr("Scans the library folders again (F5). Folders are also rescanned when they change on disk."));
    layout->addWidget(refresh);

    search = new QLineEdit(toolbar);
    search->setObjectName(str("assetGallerySearch"));
    search->setPlaceholderText(QObject::tr("Search"));
    search->setToolTip(QObject::tr("Lists the assets whose name, path or tags hold every word typed."));
    search->setClearButtonEnabled(true);
    search->setMinimumWidth(60);
    search->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    layout->addWidget(search, 1);

    starredAction = new QAction(style->standardIcon(QStyle::SP_DialogYesButton), QObject::tr("Starred"), panel);
    starredAction->setObjectName(str("assetGalleryStarredAction"));
    starredAction->setCheckable(true);
    starredAction->setToolTip(QObject::tr("Lists only the starred assets."));
    starredButton = makeToolButton(toolbar, "assetGalleryStarred");
    starredButton->setDefaultAction(starredAction);
    starredButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    layout->addWidget(starredButton);

    tagsMenu = new QMenu(QObject::tr("Tags"), panel);
    tagsMenu->setObjectName(str("assetGalleryTagsMenu"));
    tagsMenu->setToolTipsVisible(true);
    tagsButton = makeToolButton(toolbar, "assetGalleryTags");
    tagsButton->setText(QObject::tr("Tags"));
    tagsButton->setToolTip(QObject::tr("Lists only the assets carrying every tag checked."));
    tagsButton->setMenu(tagsMenu);
    tagsButton->setPopupMode(QToolButton::InstantPopup);
    layout->addWidget(tagsButton);

    kindMenu = new QMenu(QObject::tr("Kind"), panel);
    kindMenu->setObjectName(str("assetGalleryKindMenu"));
    const struct {
        int flag;
        QString label;
        QString toolTip;
    } kinds[] = {
        { AssetGalleryFilter::eKindComponents, QObject::tr("Components"), QObject::tr("Folders holding a top file named after them, such as chair/chair.usd.") },
        { AssetGalleryFilter::eKindFiles, QObject::tr("Files"), QObject::tr("USD files that are not part of a component.") },
        { AssetGalleryFilter::eKindVariantLayers, QObject::tr("Variant Layers"), QObject::tr("The variant layers inside components, under variants/.") },
    };
    for (int i = 0; i < 3; ++i) {
        QAction* action = kindMenu->addAction(kinds[i].label);
        action->setCheckable(true);
        action->setToolTip(kinds[i].toolTip);
        action->setData(kinds[i].flag);
        kindActions[i] = action;
        QObject::connect(action, &QAction::toggled, panel, [this]() {
            int flags = 0;
            for (QAction* a : kindActions) {
                if (a->isChecked()) {
                    flags |= a->data().toInt();
                }
            }
            filter->setKinds(flags);
            saveState();
            publishState();
        });
    }
    kindMenu->setToolTipsVisible(true);
    kindButton = makeToolButton(toolbar, "assetGalleryKind");
    kindButton->setText(QObject::tr("Kind"));
    kindButton->setToolTip(QObject::tr("The kinds of asset listed."));
    kindButton->setMenu(kindMenu);
    kindButton->setPopupMode(QToolButton::InstantPopup);
    layout->addWidget(kindButton);

    listAction = new QAction(style->standardIcon(QStyle::SP_FileDialogDetailedView), QObject::tr("List View"), panel);
    listAction->setObjectName(str("assetGalleryViewModeAction"));
    listAction->setCheckable(true);
    listAction->setToolTip(QObject::tr("Lists the assets as rows of name, kind, tags, path and date instead of a grid of thumbnails."));
    viewModeButton = makeToolButton(toolbar, "assetGalleryViewMode");
    viewModeButton->setDefaultAction(listAction);
    layout->addWidget(viewModeButton);

    sizeSlider = new QSlider(Qt::Horizontal, toolbar);
    sizeSlider->setObjectName(str("assetGallerySize"));
    sizeSlider->setRange(AssetGalleryDelegate::kMinIconSize, AssetGalleryDelegate::kMaxIconSize);
    sizeSlider->setValue(AssetGalleryDelegate::kDefaultIconSize);
    sizeSlider->setToolTip(QObject::tr("The size of the thumbnails in the grid."));
    sizeSlider->setFixedWidth(90);
    layout->addWidget(sizeSlider);

    folderMenu = new QMenu(QObject::tr("Folder"), panel);
    folderMenu->setObjectName(str("assetGalleryFolderMenu"));
    filtersMenu = new QMenu(panel);
    filtersMenu->setObjectName(str("assetGalleryFiltersMenu"));
    filtersMenu->addMenu(folderMenu);
    filtersMenu->addAction(starredAction);
    filtersMenu->addMenu(tagsMenu);
    filtersMenu->addMenu(kindMenu);
    filtersMenu->addSeparator();
    filtersMenu->addAction(listAction);
    filtersButton = makeToolButton(toolbar, "assetGalleryFilters");
    filtersButton->setText(QObject::tr("Filters"));
    filtersButton->setToolTip(QObject::tr("Folder, star, tag, kind and view settings."));
    filtersButton->setMenu(filtersMenu);
    filtersButton->setPopupMode(QToolButton::InstantPopup);
    filtersButton->hide();
    layout->addWidget(filtersButton);

    QObject::connect(rootCombo, qOverload<int>(&QComboBox::currentIndexChanged), panel, [this]() { applyRoot(); });
    QObject::connect(rootCombo, qOverload<int>(&QComboBox::activated), panel, [this](int index) { pickRoot(index); });
    QObject::connect(addFolder, &QToolButton::clicked, panel, [this]() { addFolderFromDialog(); });
    QObject::connect(removeFolder, &QToolButton::clicked, panel, [this]() { removeSelectedFolder(); });
    QObject::connect(refresh, &QToolButton::clicked, panel, [this]() { scanner->refresh(); });
    QObject::connect(search, &QLineEdit::textChanged, panel, [this](const QString& text) {
        filter->setSearchText(text);
        publishState();
    });
    QObject::connect(starredAction, &QAction::toggled, panel, [this](bool on) {
        filter->setStarredOnly(on);
        publishState();
    });
    QObject::connect(listAction, &QAction::toggled, panel, [this](bool on) {
        setListMode(on);
        saveState();
    });
    QObject::connect(sizeSlider, &QSlider::valueChanged, panel, [this](int size) {
        setIconSize(size);
        saveState();
    });
    QObject::connect(tagsMenu, &QMenu::aboutToShow, panel, [this]() { rebuildTagsMenu(); });
    QObject::connect(folderMenu, &QMenu::aboutToShow, panel, [this]() { rebuildFolderMenu(); });

    QShortcut* refreshShortcut = new QShortcut(QKeySequence(Qt::Key_F5), panel);
    refreshShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    QObject::connect(refreshShortcut, &QShortcut::activated, panel, [this]() { scanner->refresh(); });
}

void
AssetGalleryPanel::Implementation::buildBody()
{
    empty = new QWidget(panel);
    empty->setObjectName(str("assetGalleryEmpty"));
    QVBoxLayout* emptyLayout = new QVBoxLayout(empty);
    emptyLayout->addStretch(1);
    QLabel* hint = new QLabel(QObject::tr("No library folder is set. Add one to list the USD assets it holds."), empty);
    hint->setWordWrap(true);
    hint->setAlignment(Qt::AlignCenter);
    hint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    emptyLayout->addWidget(hint);
    QPushButton* emptyAdd = new QPushButton(QObject::tr("Add Folder"), empty);
    emptyAdd->setToolTip(QObject::tr("Adds a library folder to the ones the gallery lists. The list is kept in the preferences (Asset Gallery Paths)."));
    emptyAdd->setObjectName(str("assetGalleryEmptyAddFolder"));
    emptyLayout->addWidget(emptyAdd, 0, Qt::AlignHCenter);
    emptyLayout->addStretch(1);
    QObject::connect(emptyAdd, &QPushButton::clicked, panel, [this]() { addFolderFromDialog(); });

    view = new QListView(panel);
    view->setObjectName(str("assetGalleryView"));
    view->setModel(filter);
    view->setItemDelegate(delegate);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setDragEnabled(true);
    view->setDragDropMode(QAbstractItemView::DragOnly);
    view->setDefaultDropAction(Qt::CopyAction);
    view->setUniformItemSizes(true);
    view->setResizeMode(QListView::Adjust);
    view->setMouseTracking(true);
    view->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    view->setMinimumSize(0, 0);
    QObject::connect(view->verticalScrollBar(), &QScrollBar::valueChanged, panel, [this]() { model->invalidateThumbnailRequests(); });
    QObject::connect(filter, &QAbstractItemModel::layoutChanged, panel, [this]() { model->invalidateThumbnailRequests(); });

    starAction = new QAction(QObject::tr("Star"), panel);
    starAction->setObjectName(str("assetGalleryStarAction"));
    starAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_B));
    starAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    starAction->setToolTip(QObject::tr("Stars the selected assets, or removes the star when they all have one (Ctrl+B)."));
    editTagsAction = new QAction(QObject::tr("Edit Tags…"), panel);
    editTagsAction->setObjectName(str("assetGalleryEditTagsAction"));
    editTagsAction->setToolTip(QObject::tr("Adds or removes tags on the selected assets."));
    createAction = new QAction(QObject::tr("Create USDReference"), panel);
    createAction->setObjectName(str("assetGalleryCreateAction"));
    createAction->setToolTip(QObject::tr("Creates a USDReference node for each selected asset in the active node graph, "
                                         "each connected to the selected node. Double-click or Enter does the same."));
    copyPathAction = new QAction(QObject::tr("Copy Path"), panel);
    copyPathAction->setObjectName(str("assetGalleryCopyPathAction"));
    copyPathAction->setToolTip(QObject::tr("Copies the absolute paths of the selected assets, one per line."));
    openFolderAction = new QAction(QObject::tr("Open Containing Folder"), panel);
    openFolderAction->setObjectName(str("assetGalleryOpenFolderAction"));
    openFolderAction->setToolTip(QObject::tr("Opens the folder holding the current asset in the file manager."));
    panel->addAction(starAction);
    panel->addAction(editTagsAction);
    QObject::connect(createAction, &QAction::triggered, panel, [this]() { createReferences(selectedPaths()); });
    QObject::connect(copyPathAction, &QAction::triggered, panel, [this]() {
        const QStringList paths = selectedPaths();
        if (!paths.isEmpty()) {
            QGuiApplication::clipboard()->setText(paths.join(QLatin1Char('\n')));
        }
    });
    QObject::connect(openFolderAction, &QAction::triggered, panel, [this]() {
        const QModelIndex current = view->currentIndex();
        const QStringList paths = selectedPaths(view->selectionModel()->isSelected(current) ? current : QModelIndex());
        if (!paths.isEmpty()) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(paths.front()).absolutePath()));
        }
    });
    // activated is a double-click or Enter, following the platform's item view convention.
    QObject::connect(view, &QAbstractItemView::activated, panel, [this](const QModelIndex& index) {
        createReferences(selectedPaths(view->selectionModel()->isSelected(index) ? QModelIndex() : index));
    });
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(starAction, &QAction::triggered, panel, [this]() {
        const std::vector<int> rows = selectedRows();
        toggleStar(rows, !allStarred(rows));
    });
    QObject::connect(editTagsAction, &QAction::triggered, panel, [this]() { editTags(); });
    QObject::connect(view, &QWidget::customContextMenuRequested, panel, [this](const QPoint& pos) { showContextMenu(pos); });
    QObject::connect(view->selectionModel(), &QItemSelectionModel::selectionChanged, panel, [this]() { updateEditActions(); });
    QObject::connect(filter, &QAbstractItemModel::dataChanged, panel, [this](const QModelIndex&, const QModelIndex&, const QList<int>& roles) {
        if (roles.isEmpty() || roles.contains(AssetGalleryModel::eRoleStar)) {
            updateEditActions();
        }
    });
    QObject::connect(filter, &QAbstractItemModel::modelReset, panel, [this]() { updateEditActions(); });
    QObject::connect(delegate, &AssetGalleryDelegate::starClicked, panel, [this](const QModelIndex& index) { onStarClicked(index); });
    updateEditActions();

    body = new QStackedLayout;
    body->addWidget(empty);
    body->addWidget(view);
}

std::vector<int>
AssetGalleryPanel::Implementation::selectedRows(const QModelIndex& extra) const
{
    std::vector<int> rows;
    std::set<std::pair<QString, QString>> seen;
    const auto add = [&](const QModelIndex& proxyIndex) {
        const int row = filter->mapToSource(proxyIndex).row();
        if (row < 0) {
            return;
        }
        if (seen.insert(std::make_pair(model->entryAt(row).root, model->sidecarKeyAt(row))).second) {
            rows.push_back(row);
        }
    };
    if (extra.isValid()) {
        add(extra);

        return rows;
    }
    for (const QModelIndex& index : view->selectionModel()->selectedIndexes()) {
        add(index);
    }

    return rows;
}

QStringList
AssetGalleryPanel::Implementation::selectedPaths(const QModelIndex& extra) const
{
    QModelIndexList indexes;
    if (extra.isValid()) {
        indexes.push_back(extra);
    } else {
        indexes = view->selectionModel()->selectedIndexes();
        std::sort(indexes.begin(), indexes.end(), [](const QModelIndex& a, const QModelIndex& b) { return a.row() < b.row(); });
    }
    QStringList paths;
    for (const QModelIndex& index : indexes) {
        const int row = filter->mapToSource(index).row();
        if (row >= 0) {
            paths.push_back(model->absPathAt(row));
        }
    }

    return paths;
}

void
AssetGalleryPanel::Implementation::createReferences(const QStringList& paths)
{
    if (!gui || paths.isEmpty()) {
        return;
    }
    NodeGraph* graph = gui->getLastSelectedGraph();
    if (!graph) {
        graph = gui->getNodeGraph();
    }
    AssetGalleryCreate::createReferences(gui, paths, graph, std::nullopt);
}

bool
AssetGalleryPanel::Implementation::allStarred(const std::vector<int>& rows) const
{
    for (int row : rows) {
        if (!model->starAt(row)) {
            return false;
        }
    }

    return !rows.empty();
}

QString
AssetGalleryPanel::Implementation::uneditableRoot(const std::vector<int>& rows) const
{
    for (int row : rows) {
        const QString& root = model->entryAt(row).root;
        if (!model->isSidecarEditable(root)) {
            return root;
        }
    }

    return QString();
}

void
AssetGalleryPanel::Implementation::updateEditActions()
{
    const std::vector<int> rows = selectedRows();
    const bool editable = !rows.empty() && uneditableRoot(rows).isEmpty();
    starAction->setText(allStarred(rows) ? QObject::tr("Unstar") : QObject::tr("Star"));
    starAction->setEnabled(editable);
    editTagsAction->setEnabled(editable);
    createAction->setEnabled(!rows.empty());
    copyPathAction->setEnabled(!rows.empty());
    openFolderAction->setEnabled(!rows.empty());
}

void
AssetGalleryPanel::Implementation::showMessage(const QString& text)
{
    message->setText(text);
    message->setToolTip(text);
    message->setVisible(!text.isEmpty());
    panel->setProperty("natronAssetGalleryMessage", text);
    if (text.isEmpty()) {
        messageTimer.stop();
    } else {
        messageTimer.start();
    }
}

void
AssetGalleryPanel::Implementation::applyEdit(const std::vector<int>& rows,
                                             const std::function<void(AssetGallerySidecar::Edit*)>& fill)
{
    const QString uneditable = uneditableRoot(rows);
    if (!uneditable.isEmpty()) {
        showMessage(QObject::tr("The tags file of %1 cannot be read, so its stars and tags are left as they are.").arg(uneditable));
        updateEditActions();

        return;
    }
    std::map<QString, AssetGallerySidecar::Edit> edits;
    for (int row : rows) {
        edits[model->entryAt(row).root].relPaths.push_back(model->sidecarKeyAt(row));
    }
    std::shared_ptr<QStringList> errors = std::make_shared<QStringList>();
    std::shared_ptr<std::size_t> remaining = std::make_shared<std::size_t>(edits.size());
    for (auto& rootEdit : edits) {
        fill(&rootEdit.second);
        scanner->applySidecarEdit(rootEdit.first, rootEdit.second, [this, errors, remaining](bool ok, const QString& error) {
            if (!ok) {
                errors->push_back(error);
            }
            if (--*remaining == 0) {
                showMessage(errors->join(QLatin1Char('\n')));
                updateEditActions();
            }
        });
    }
}

void
AssetGalleryPanel::Implementation::toggleStar(const std::vector<int>& rows,
                                              bool starred)
{
    if (rows.empty()) {
        return;
    }
    applyEdit(rows, [starred](AssetGallerySidecar::Edit* edit) { edit->setStar = starred; });
}

void
AssetGalleryPanel::Implementation::onStarClicked(const QModelIndex& proxyIndex)
{
    const int clicked = filter->mapToSource(proxyIndex).row();
    if (clicked < 0) {
        return;
    }
    const bool starred = !model->starAt(clicked);
    const bool inSelection = view->selectionModel()->isSelected(proxyIndex);
    toggleStar(selectedRows(inSelection ? QModelIndex() : proxyIndex), starred);
}

void
AssetGalleryPanel::Implementation::editTags()
{
    const std::vector<int> rows = selectedRows();
    if (rows.empty()) {
        return;
    }
    std::vector<QStringList> assetTags;
    for (int row : rows) {
        assetTags.push_back(model->tagsAt(row));
    }
    AssetGalleryTagDialog* dialog = new AssetGalleryTagDialog(panel, model->allTags(), assetTags);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    QObject::connect(dialog, &QDialog::accepted, panel, [this, dialog, rows]() {
        const QStringList added = dialog->addedTags();
        const QStringList removed = dialog->removedTags();
        if (added.isEmpty() && removed.isEmpty()) {
            return;
        }
        applyEdit(rows, [&added, &removed](AssetGallerySidecar::Edit* edit) {
            edit->addTags = added;
            edit->removeTags = removed;
        });
    });
    dialog->open();
}

void
AssetGalleryPanel::Implementation::showContextMenu(const QPoint& pos)
{
    const QModelIndex under = view->indexAt(pos);
    if (under.isValid() && !view->selectionModel()->isSelected(under)) {
        view->setCurrentIndex(under);
    }
    updateEditActions();
    QMenu menu(panel);
    menu.setObjectName(str("assetGalleryContextMenu"));
    menu.addAction(createAction);
    menu.addSeparator();
    menu.addAction(starAction);
    menu.addAction(editTagsAction);
    menu.addSeparator();
    menu.addAction(copyPathAction);
    menu.addAction(openFolderAction);
    menu.exec(view->viewport()->mapToGlobal(pos));
}

void
AssetGalleryPanel::Implementation::reloadRoots()
{
    std::list<std::string> paths;
    appPTR->getCurrentSettings()->getAssetGalleryPaths(&paths);
    QStringList roots;
    for (const std::string& path : paths) {
        const QString trimmed = QString::fromUtf8(path.c_str()).trimmed();
        if (!trimmed.isEmpty()) {
            roots.push_back(trimmed);
        }
    }
    const int request = ++rootsRequested;
    scanner->canonicalize(roots, [this, request](const QStringList& canonical) {
        if (request != rootsRequested) {
            return;
        }
        rootsApplied = request;
        if (canonical != scanner->roots()) {
            scanner->setRoots(canonical);
            rebuildRootCombo();
        }
        publishState();
    });
    publishState();
}

void
AssetGalleryPanel::Implementation::rebuildRootCombo()
{
    const QStringList& roots = model->roots();
    {
        const QSignalBlocker blocker(rootCombo);
        rootCombo->clear();
        rootCombo->addItem(QObject::tr("All Folders"), QString());
        rootCombo->setItemData(0, QObject::tr("Every library folder."), Qt::ToolTipRole);
        for (const QString& root : roots) {
            const QString name = QFileInfo(root).fileName();
            rootCombo->addItem(name.isEmpty() ? root : name, root);
            rootCombo->setItemData(rootCombo->count() - 1, root, Qt::ToolTipRole);
        }
        const int saved = selectedRoot.isEmpty() ? -1 : rootCombo->findData(selectedRoot);
        rootCombo->setCurrentIndex(saved > 0 ? saved : 0);
    }
    applyRoot();
}

void
AssetGalleryPanel::Implementation::applyRoot()
{
    const QString root = rootCombo->currentData().toString();
    filter->setRootIndex(root.isEmpty() ? -1 : model->roots().indexOf(root));
    removeFolder->setEnabled(!root.isEmpty());
    publishState();
}

// Only a folder the user picks is remembered: one that drops out of the preferences for a while is
// shown again when it comes back.
void
AssetGalleryPanel::Implementation::pickRoot(int index)
{
    if (rootCombo->currentIndex() != index) {
        rootCombo->setCurrentIndex(index);
    }
    selectedRoot = rootCombo->itemData(index).toString();
    saveState();
}

void
AssetGalleryPanel::Implementation::rebuildTagsMenu()
{
    tagsMenu->clear();
    const QStringList tags = model->allTags();
    QStringList required = filter->requiredTags();
    if (tags.isEmpty()) {
        QAction* none = tagsMenu->addAction(QObject::tr("No Tags"));
        none->setEnabled(false);

        return;
    }
    for (const QString& tag : tags) {
        QAction* action = tagsMenu->addAction(tag);
        action->setCheckable(true);
        action->setChecked(required.contains(tag));
        QObject::connect(action, &QAction::toggled, panel, [this, tag](bool on) {
            QStringList current = filter->requiredTags();
            if (on && !current.contains(tag)) {
                current.push_back(tag);
            } else if (!on) {
                current.removeAll(tag);
            }
            filter->setRequiredTags(current);
            tagsButton->setText(current.isEmpty() ? QObject::tr("Tags") : QObject::tr("Tags (%1)").arg(current.size()));
            publishState();
        });
    }
    if (!required.isEmpty()) {
        tagsMenu->addSeparator();
        QAction* clear = tagsMenu->addAction(QObject::tr("Clear Tags"));
        QObject::connect(clear, &QAction::triggered, panel, [this]() {
            filter->setRequiredTags(QStringList());
            tagsButton->setText(QObject::tr("Tags"));
            publishState();
        });
    }
}

void
AssetGalleryPanel::Implementation::rebuildFolderMenu()
{
    folderMenu->clear();
    QActionGroup* group = new QActionGroup(folderMenu);
    for (int i = 0; i < rootCombo->count(); ++i) {
        QAction* action = folderMenu->addAction(rootCombo->itemText(i));
        action->setCheckable(true);
        action->setChecked(i == rootCombo->currentIndex());
        action->setToolTip(rootCombo->itemData(i, Qt::ToolTipRole).toString());
        group->addAction(action);
        QObject::connect(action, &QAction::triggered, panel, [this, i]() { pickRoot(i); });
    }
    folderMenu->addSeparator();
    QAction* remove = folderMenu->addAction(QObject::tr("Remove Folder"));
    remove->setEnabled(removeFolder->isEnabled());
    QObject::connect(remove, &QAction::triggered, panel, [this]() { removeSelectedFolder(); });
}

void
AssetGalleryPanel::Implementation::setKinds(int kinds)
{
    for (QAction* action : kindActions) {
        const QSignalBlocker blocker(action);
        action->setChecked((kinds & action->data().toInt()) != 0);
    }
    filter->setKinds(kinds);
}

void
AssetGalleryPanel::Implementation::setListMode(bool list)
{
    delegate->setMode(list ? AssetGalleryDelegate::eModeList : AssetGalleryDelegate::eModeGrid);
    model->setThumbnailSize(list ? int(AssetGalleryDelegate::kListIconSize) : delegate->iconSize());
    model->invalidateThumbnailRequests();
    view->setViewMode(list ? QListView::ListMode : QListView::IconMode);
    // IconMode turns on free movement and ListMode turns wrapping off; the gallery wants neither.
    view->setMovement(QListView::Static);
    view->setFlow(list ? QListView::TopToBottom : QListView::LeftToRight);
    view->setWrapping(!list);
    view->setResizeMode(QListView::Adjust);
    view->setSpacing(list ? 0 : 4);
    view->setDragEnabled(true);
    view->setDragDropMode(QAbstractItemView::DragOnly);
    sizeSlider->setEnabled(!list);
    panel->setProperty("natronAssetGalleryListMode", list);
}

void
AssetGalleryPanel::Implementation::setIconSize(int size)
{
    delegate->setIconSize(size);
    if (delegate->mode() == AssetGalleryDelegate::eModeGrid) {
        model->setThumbnailSize(delegate->iconSize());
    }
    // Changing the icon size is what makes the view lay its items out again at the new cell size.
    view->setIconSize(QSize(delegate->iconSize(), delegate->iconSize()));
    panel->setProperty("natronAssetGalleryIconSize", delegate->iconSize());
}

void
AssetGalleryPanel::Implementation::updateCollapsed()
{
    const bool collapse = panel->width() < kCollapseWidth;
    collapsed = collapse;
    rootCombo->setVisible(!collapse);
    removeFolder->setVisible(!collapse);
    starredButton->setVisible(!collapse);
    tagsButton->setVisible(!collapse);
    kindButton->setVisible(!collapse);
    viewModeButton->setVisible(!collapse);
    sizeSlider->setVisible(!collapse);
    filtersButton->setVisible(collapse);
    panel->setProperty("natronAssetGalleryCollapsed", collapse);
}

void
AssetGalleryPanel::Implementation::publishState()
{
    publishTimer.start();
}

void
AssetGalleryPanel::Implementation::addFolderFromDialog()
{
    std::vector<std::string> filters;
    const QString start = selectedRoot.isEmpty() ? (model->roots().isEmpty() ? QDir::homePath() : model->roots().front()) : selectedRoot;
    SequenceFileDialog dialog(panel, filters, false, SequenceFileDialog::eFileDialogModeDir, start.toStdString(), gui, false);
    if (!dialog.exec()) {
        return;
    }
    const std::string chosen = dialog.selectedDirectory();
    if (chosen.empty()) {
        return;
    }
    scanner->canonicalize(QStringList(QString::fromUtf8(chosen.c_str())), [this, chosen](const QStringList& canonical) {
        selectedRoot = canonical.value(0);
        saveState();
        if (!appPTR->getCurrentSettings()->appendAssetGalleryPath(chosen)) {
            rebuildRootCombo();
        }
    });
}

void
AssetGalleryPanel::Implementation::removeSelectedFolder()
{
    const QString root = rootCombo->currentData().toString();
    if (root.isEmpty()) {
        return;
    }
    selectedRoot.clear();
    saveState();
    appPTR->getCurrentSettings()->removeAssetGalleryPath(root.toStdString());
}

void
AssetGalleryPanel::Implementation::saveState() const
{
    QSettings settings(str(NATRON_ORGANIZATION_NAME), str(NATRON_APPLICATION_NAME));
    settings.beginGroup(str(kSettingsGroup));
    settings.setValue(str("listView"), listAction->isChecked());
    settings.setValue(str("iconSize"), sizeSlider->value());
    settings.setValue(str("kinds"), filter->kinds());
    settings.setValue(str("root"), selectedRoot);
    settings.endGroup();
}

void
AssetGalleryPanel::Implementation::restoreState()
{
    QSettings settings(str(NATRON_ORGANIZATION_NAME), str(NATRON_APPLICATION_NAME));
    settings.beginGroup(str(kSettingsGroup));
    const bool list = settings.value(str("listView"), false).toBool();
    const int size = settings.value(str("iconSize"), int(AssetGalleryDelegate::kDefaultIconSize)).toInt();
    const int kinds = settings.value(str("kinds"), int(AssetGalleryFilter::eKindDefault)).toInt();
    selectedRoot = settings.value(str("root")).toString();
    settings.endGroup();

    {
        const QSignalBlocker listBlocker(listAction);
        listAction->setChecked(list);
    }
    {
        const QSignalBlocker sizeBlocker(sizeSlider);
        sizeSlider->setValue(size);
    }
    setListMode(list);
    setIconSize(sizeSlider->value());
    setKinds(kinds ? kinds : int(AssetGalleryFilter::eKindDefault));
}

AssetGalleryPanel::AssetGalleryPanel(Gui* gui)
    : QWidget(gui)
    , PanelWidget(this, gui)
    , _imp(new Implementation(this, gui))
{
    setObjectName(str("assetGalleryPanel"));

    _imp->model = new AssetGalleryModel(this);
    _imp->filter = new AssetGalleryFilter(this);
    _imp->filter->setGalleryModel(_imp->model);
    _imp->scanner = new AssetGalleryScanner(_imp->model, this);
    _imp->delegate = new AssetGalleryDelegate(this);

    _imp->publishTimer.setSingleShot(true);
    _imp->publishTimer.setInterval(0);
    QObject::connect(&_imp->publishTimer, &QTimer::timeout, this, [this]() {
        const int shown = _imp->filter->rowCount();
        const int total = _imp->model->rowCount();
        const bool rootsPending = _imp->rootsApplied != _imp->rootsRequested;
        const bool busy = _imp->scanner->isBusy() || rootsPending;
        const QStringList errors = _imp->scanner->errors();
        setProperty("natronAssetGalleryCount", shown);
        setProperty("natronAssetGalleryTotal", total);
        setProperty("natronAssetGalleryBusy", busy);
        setProperty("natronAssetGalleryErrors", errors);
        setProperty("natronAssetGalleryScansFinished", qulonglong(_imp->scanner->scansFinished()));
        _imp->body->setCurrentWidget((_imp->model->roots().isEmpty() && !rootsPending) ? _imp->empty : static_cast<QWidget*>(_imp->view));

        QString text = (shown == total) ? tr("%n asset(s)", "", shown) : tr("%1 of %n asset(s)", "", total).arg(shown);
        if (busy) {
            text = tr("Scanning… %1").arg(text);
        }
        if (!errors.isEmpty()) {
            text += tr(" · %n problem(s)", "", int(errors.size()));
        }
        _imp->status->setText(text);
        _imp->status->setToolTip(errors.join(QLatin1Char('\n')));
    });

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    _imp->buildToolbar();
    layout->addWidget(_imp->toolbar);
    _imp->buildBody();
    layout->addLayout(_imp->body, 1);

    _imp->status = new QLabel(this);
    _imp->status->setObjectName(str("assetGalleryStatus"));
    _imp->status->setContentsMargins(4, 0, 4, 0);
    // A long error line must not set the panel's minimum width.
    _imp->status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(_imp->status);

    _imp->message = new QLabel(this);
    _imp->message->setObjectName(str("assetGalleryMessage"));
    _imp->message->setContentsMargins(4, 0, 4, 0);
    _imp->message->setWordWrap(true);
    _imp->message->setStyleSheet(str("color: #e08a7a;"));
    _imp->message->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _imp->message->hide();
    layout->insertWidget(layout->indexOf(_imp->status), _imp->message);
    _imp->messageTimer.setSingleShot(true);
    _imp->messageTimer.setInterval(15000);
    QObject::connect(&_imp->messageTimer, &QTimer::timeout, this, [this]() { _imp->showMessage(QString()); });

    _imp->restoreState();

    const auto publish = [this]() { _imp->publishState(); };
    QObject::connect(_imp->filter, &QAbstractItemModel::rowsInserted, this, publish);
    QObject::connect(_imp->filter, &QAbstractItemModel::rowsRemoved, this, publish);
    QObject::connect(_imp->filter, &QAbstractItemModel::modelReset, this, publish);
    QObject::connect(_imp->filter, &QAbstractItemModel::layoutChanged, this, publish);
    QObject::connect(_imp->scanner, &AssetGalleryScanner::busyChanged, this, publish);
    QObject::connect(_imp->scanner, &AssetGalleryScanner::errorsChanged, this, publish);
    QObject::connect(_imp->scanner, &AssetGalleryScanner::scanFinished, this, publish);
    QObject::connect(_imp->model, &AssetGalleryModel::tagsChanged, this, [this]() {
        QStringList required = _imp->filter->requiredTags();
        const QStringList tags = _imp->model->allTags();
        QStringList kept;
        for (const QString& tag : required) {
            if (tags.contains(tag)) {
                kept.push_back(tag);
            }
        }
        if (kept != required) {
            _imp->filter->setRequiredTags(kept);
            _imp->tagsButton->setText(kept.isEmpty() ? tr("Tags") : tr("Tags (%1)").arg(kept.size()));
        }
        _imp->publishState();
    });
    QObject::connect(appPTR->getCurrentSettings().get(), &Settings::settingChanged, this, [this](KnobI* knob) {
        if (knob && (knob->getName() == "assetGalleryPaths")) {
            _imp->reloadRoots();
        }
    });

    _imp->rebuildRootCombo();
    _imp->reloadRoots();
    _imp->updateCollapsed();
    _imp->publishState();
}

// The children outlive this body and _imp; nothing they signal may reach the panel once it is going.
AssetGalleryPanel::~AssetGalleryPanel()
{
    _imp->publishTimer.stop();
    _imp->messageTimer.stop();
    QObject::disconnect(appPTR->getCurrentSettings().get(), nullptr, this, nullptr);
    delete _imp->scanner;
    _imp->scanner = nullptr;
    const QList<QObject*> children = findChildren<QObject*>();
    for (QObject* child : children) {
        QObject::disconnect(child, nullptr, this, nullptr);
    }
}

qulonglong
AssetGalleryPanel::thumbnailRequests() const
{
    return qulonglong(_imp->model->thumbnails()->decodesQueued());
}

AssetGalleryModel*
AssetGalleryPanel::model() const
{
    return _imp->model;
}

AssetGalleryFilter*
AssetGalleryPanel::filter() const
{
    return _imp->filter;
}

AssetGalleryScanner*
AssetGalleryPanel::scanner() const
{
    return _imp->scanner;
}

void
AssetGalleryPanel::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    _imp->scanner->setActive(true);
    _imp->publishState();
}

void
AssetGalleryPanel::hideEvent(QHideEvent* e)
{
    QWidget::hideEvent(e);
    _imp->scanner->setActive(false);
    _imp->publishState();
}

void
AssetGalleryPanel::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    _imp->model->invalidateThumbnailRequests();
    _imp->updateCollapsed();
}

void
AssetGalleryPanel::enterEvent(QEnterEvent* e)
{
    enterEventBase();
    QWidget::enterEvent(e);
}

void
AssetGalleryPanel::leaveEvent(QEvent* e)
{
    leaveEventBase();
    QWidget::leaveEvent(e);
}

void
AssetGalleryPanel::keyPressEvent(QKeyEvent* e)
{
    handleUnCaughtKeyPressEvent(e);
    QWidget::keyPressEvent(e);
}

void
AssetGalleryPanel::keyReleaseEvent(QKeyEvent* e)
{
    handleUnCaughtKeyUpEvent(e);
    QWidget::keyReleaseEvent(e);
}

void
AssetGalleryPanel::mousePressEvent(QMouseEvent* e)
{
    takeClickFocus();
    QWidget::mousePressEvent(e);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_AssetGalleryPanel.cpp"
