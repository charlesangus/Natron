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

#include "PhotoLibraryPanel.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QFutureWatcher>
#include <QtCore/QSettings>
#include <QtCore/QStringList>
#include <QtCore/QTimer>
#include <QtCore/QVariant>
#include <QtGui/QAction>
#include <QtGui/QKeyEvent>
#include <QtGui/QMouseEvent>
#include <QtGui/QStandardItemModel>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListView>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QProgressBar>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QSlider>
#include <QtWidgets/QSplitter>
#include <QtWidgets/QStackedWidget>
#include <QtWidgets/QTreeView>
#include <QtWidgets/QVBoxLayout>

#include "Engine/AppManager.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoImport.h"
#include "Gui/Gui.h"
#include "Gui/PhotoLibraryModel.h"
#include "Gui/PhotoLibraryTileDelegate.h"
#include "Gui/PhotoLoupe.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr int kMaxRecentCatalogs = 10;
constexpr int kFolderIdRole = Qt::UserRole + 1;
constexpr const char* kRecentKey = "photoRecentCatalogs";
constexpr const char* kLastKey = "photoLastCatalog";
constexpr const char* kTileSizeKey = "photoLibraryTileSize";

/// What a worker thread tells the GUI thread while it holds the catalog.
struct JobShared {
    std::mutex mutex;
    std::size_t done = 0;
    std::size_t total = 0;
    QString text;
    std::atomic<bool> cancel { false };
};

struct JobResult {
    QString error;
    QString summary;
};

QString
fromStd(const std::string& s)
{
    return QString::fromStdString(s);
}

QString
catalogFilter()
{
    return QObject::tr("Photo catalogs (*%1)").arg(fromStd(PhotoCatalog::extension()));
}

class PhotoImportDialog : public QDialog {
public:
    explicit PhotoImportDialog(QWidget* parent)
        : QDialog(parent)
    {
        setObjectName(QStringLiteral("PhotoImportDialog"));
        setWindowTitle(tr("Import Photos"));
        QVBoxLayout* layout = new QVBoxLayout(this);

        layout->addWidget(new QLabel(tr("Source folders:"), this));
        sources = new QListWidget(this);
        sources->setObjectName(QStringLiteral("photoImportSources"));
        sources->setSelectionMode(QAbstractItemView::ExtendedSelection);
        layout->addWidget(sources);
        QHBoxLayout* sourceButtons = new QHBoxLayout();
        QPushButton* add = new QPushButton(tr("Add Folder..."), this);
        QPushButton* remove = new QPushButton(tr("Remove"), this);
        sourceButtons->addWidget(add);
        sourceButtons->addWidget(remove);
        sourceButtons->addStretch();
        layout->addLayout(sourceButtons);

        recursive = new QCheckBox(tr("Include subfolders"), this);
        recursive->setObjectName(QStringLiteral("photoImportRecursive"));
        recursive->setChecked(true);
        layout->addWidget(recursive);

        QFormLayout* form = new QFormLayout();
        mode = new QComboBox(this);
        mode->setObjectName(QStringLiteral("photoImportMode"));
        mode->addItem(tr("In place"));
        mode->addItem(tr("Copy"));
        mode->setToolTip(tr("In place leaves each image where it is. Copy first copies each image and its sidecar under the destination, skipping images already in the catalog."));
        form->addRow(tr("Mode:"), mode);

        destination = new QLineEdit(this);
        destination->setObjectName(QStringLiteral("photoImportDestination"));
        QPushButton* browse = new QPushButton(tr("Browse..."), this);
        QHBoxLayout* destinationRow = new QHBoxLayout();
        destinationRow->addWidget(destination);
        destinationRow->addWidget(browse);
        form->addRow(tr("Destination:"), destinationRow);

        dateTemplate = new QLineEdit(fromStd(PhotoImportOptions().dateTemplate), this);
        dateTemplate->setObjectName(QStringLiteral("photoImportTemplate"));
        dateTemplate->setToolTip(tr("The folder under the destination each image is copied to. {YYYY}, {YY}, {MM} and {DD} take the capture date."));
        form->addRow(tr("Date Template:"), dateTemplate);
        layout->addLayout(form);

        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        buttons->button(QDialogButtonBox::Ok)->setText(tr("Import"));
        layout->addWidget(buttons);

        auto syncMode = [this]() {
            const bool copy = mode->currentIndex() == 1;
            destination->setEnabled(copy);
            dateTemplate->setEnabled(copy);
        };
        syncMode();
        connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, syncMode);
        connect(add, &QPushButton::clicked, this, [this]() {
            const QString dir = QFileDialog::getExistingDirectory(this, tr("Add Source Folder"));
            if (!dir.isEmpty()) {
                sources->addItem(dir);
            }
        });
        connect(remove, &QPushButton::clicked, this, [this]() {
            qDeleteAll(sources->selectedItems());
        });
        connect(browse, &QPushButton::clicked, this, [this]() {
            const QString dir = QFileDialog::getExistingDirectory(this, tr("Destination Folder"), destination->text());
            if (!dir.isEmpty()) {
                destination->setText(dir);
            }
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
            if (sources->count() == 0) {
                QMessageBox::warning(this, tr("Import Photos"), tr("Add at least one source folder."));

                return;
            }
            if (mode->currentIndex() == 1) {
                if (destination->text().trimmed().isEmpty()) {
                    QMessageBox::warning(this, tr("Import Photos"), tr("Choose a destination folder for the copies."));

                    return;
                }
                const std::string problem = PhotoImport::checkDateTemplate(dateTemplate->text().toStdString());
                if (!problem.empty()) {
                    QMessageBox::warning(this, tr("Import Photos"), fromStd(problem));

                    return;
                }
            }
            accept();
        });
    }

    PhotoImportOptions options() const
    {
        PhotoImportOptions result;
        for (int i = 0; i < sources->count(); ++i) {
            result.sources.push_back(sources->item(i)->text().toStdString());
        }
        result.recursive = recursive->isChecked();
        if (mode->currentIndex() == 1) {
            result.mode = PhotoImportOptions::Mode::eCopy;
            result.destination = destination->text().trimmed().toStdString();
            result.dateTemplate = dateTemplate->text().toStdString();
        }

        return result;
    }

    QListWidget* sources;
    QCheckBox* recursive;
    QComboBox* mode;
    QLineEdit* destination;
    QLineEdit* dateTemplate;
};

QString
importSummary(const PhotoImportResult& r)
{
    QString text = QObject::tr("Imported %1 of %2 images").arg(r.added).arg(r.found);
    if (r.alreadyInCatalog) {
        text += QObject::tr(", %1 already in the catalog").arg(r.alreadyInCatalog);
    }
    if (r.skippedDuplicates) {
        text += QObject::tr(", %1 duplicates skipped").arg(r.skippedDuplicates);
    }
    if (!r.problems.empty()) {
        text += QObject::tr(", %1 problems").arg(r.problems.size());
    }
    if (r.cancelled) {
        text += QObject::tr(" (cancelled)");
    }

    return text;
}
} // namespace

struct PhotoLibraryPanel::Implementation {
    PhotoLibraryPanel* panel;
    Gui* gui;
    std::unique_ptr<PhotoCatalog> catalog;
    PhotoLibraryModel* model;
    PhotoLibraryTileDelegate* delegate;

    QStackedWidget* stack;
    QListView* view;
    QTreeView* folders;
    QStandardItemModel* folderModel;
    QSlider* tileSize;
    QCheckBox* autoAdvance;
    QProgressBar* progress;
    QPushButton* cancel;
    QLabel* status;

    QAction* actionNew;
    QAction* actionOpen;
    QMenu* menuRecent;
    QAction* actionImport;
    QAction* actionRescan;
    QAction* actionRelocate;
    QAction* actionSave;
    QAction* actionRead;

    std::shared_ptr<JobShared> shared;
    QFutureWatcher<JobResult>* watcher;
    QTimer* pollTimer;
    QString message;
    std::int64_t selectedFolder = 0;
    std::unique_ptr<PhotoLoupe> loupe;
    QTimer* loupeTimer = nullptr;

    Implementation(PhotoLibraryPanel* p, Gui* g)
        : panel(p)
        , gui(g)
        , model(nullptr)
        , delegate(nullptr)
        , stack(nullptr)
        , view(nullptr)
        , folders(nullptr)
        , folderModel(nullptr)
        , tileSize(nullptr)
        , autoAdvance(nullptr)
        , progress(nullptr)
        , cancel(nullptr)
        , status(nullptr)
        , actionNew(nullptr)
        , actionOpen(nullptr)
        , menuRecent(nullptr)
        , actionImport(nullptr)
        , actionRescan(nullptr)
        , actionRelocate(nullptr)
        , actionSave(nullptr)
        , actionRead(nullptr)
        , watcher(nullptr)
        , pollTimer(nullptr)
    {
    }

    bool busy() const { return watcher && watcher->isRunning(); }

    void buildUi();
    void buildActions(QMenu* fileMenu);
    void rebuildFolders();
    void rebuildRecentMenu();
    void updateState();
    void showMessage(const QString& text);
    void showError(const QString& text);
    bool askCatalogPath(bool create, QString* path);
    void rememberCatalog(const QString& path);
    using JobWork = std::function<JobResult(const std::shared_ptr<JobShared>&, PhotoCatalog::ImportLease&)>;
    void startJob(const QString& label, bool cancellable, const JobWork& work);
    void finishJob();
    void pollJob();
    void selection(std::vector<std::int64_t>* imageIds, std::vector<std::int64_t>* takeIds) const;
    void runSidecar(bool write);
    enum CullField {
        eCullRating,
        eCullPick,
        eCullLabel,
    };

    bool handleKey(const QKeyEvent* e);
    void cull(CullField field, int value);
    void toggleStack(const QModelIndex& index);
    void showContextMenu(const QPoint& pos);
    void refreshLoupe();
    void closeLoupe();
    void publishLoupe(const QString& error);
};

void
PhotoLibraryPanel::Implementation::buildUi()
{
    QVBoxLayout* outer = new QVBoxLayout(panel);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(2);
    stack = new QStackedWidget(panel);
    outer->addWidget(stack, 1);

    QWidget* empty = new QWidget(stack);
    QVBoxLayout* emptyLayout = new QVBoxLayout(empty);
    emptyLayout->addStretch();
    QLabel* hint = new QLabel(tr("No catalog is open."), empty);
    hint->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(hint);
    QHBoxLayout* emptyButtons = new QHBoxLayout();
    emptyButtons->addStretch();
    QPushButton* newButton = new QPushButton(tr("New Catalog..."), empty);
    newButton->setObjectName(QStringLiteral("photoLibraryNewButton"));
    QPushButton* openButton = new QPushButton(tr("Open Catalog..."), empty);
    openButton->setObjectName(QStringLiteral("photoLibraryOpenButton"));
    emptyButtons->addWidget(newButton);
    emptyButtons->addWidget(openButton);
    emptyButtons->addStretch();
    emptyLayout->addLayout(emptyButtons);
    emptyLayout->addStretch();
    stack->addWidget(empty);
    QObject::connect(newButton, &QPushButton::clicked, panel, &PhotoLibraryPanel::newCatalog);
    QObject::connect(openButton, &QPushButton::clicked, panel, &PhotoLibraryPanel::openCatalog);

    QSplitter* splitter = new QSplitter(Qt::Horizontal, stack);
    folderModel = new QStandardItemModel(panel);
    folders = new QTreeView(splitter);
    folders->setObjectName(QStringLiteral("photoLibraryFolders"));
    folders->setModel(folderModel);
    folders->setHeaderHidden(true);
    folders->setEditTriggers(QAbstractItemView::NoEditTriggers);
    folders->setMinimumWidth(120);

    model = new PhotoLibraryModel(panel);
    delegate = new PhotoLibraryTileDelegate(panel);
    view = new QListView(splitter);
    view->setObjectName(QStringLiteral("photoLibraryView"));
    view->setModel(model);
    view->setItemDelegate(delegate);
    view->setViewMode(QListView::IconMode);
    view->setResizeMode(QListView::Adjust);
    view->setMovement(QListView::Static);
    view->setUniformItemSizes(true);
    view->setLayoutMode(QListView::Batched);
    view->setBatchSize(256);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    view->setSpacing(0);
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    view->installEventFilter(panel);
    view->viewport()->installEventFilter(panel);
    QObject::connect(view, &QWidget::customContextMenuRequested, panel, [this](const QPoint& pos) { showContextMenu(pos); });

    splitter->addWidget(folders);
    splitter->addWidget(view);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({ 200, 600 });
    stack->addWidget(splitter);

    QHBoxLayout* bar = new QHBoxLayout();
    bar->setContentsMargins(4, 0, 4, 2);
    status = new QLabel(panel);
    status->setObjectName(QStringLiteral("photoLibraryStatus"));
    progress = new QProgressBar(panel);
    progress->setObjectName(QStringLiteral("photoLibraryProgress"));
    progress->setMaximumWidth(260);
    progress->setVisible(false);
    cancel = new QPushButton(tr("Cancel"), panel);
    cancel->setObjectName(QStringLiteral("photoLibraryCancel"));
    cancel->setVisible(false);
    QLabel* sizeLabel = new QLabel(tr("Size"), panel);
    tileSize = new QSlider(Qt::Horizontal, panel);
    tileSize->setObjectName(QStringLiteral("photoLibraryTileSize"));
    tileSize->setRange(96, 320);
    tileSize->setMaximumWidth(140);
    tileSize->setToolTip(tr("Thumbnail size"));
    bar->addWidget(status, 1);
    bar->addWidget(progress);
    bar->addWidget(cancel);
    autoAdvance = new QCheckBox(tr("Auto-advance"), panel);
    autoAdvance->setObjectName(QStringLiteral("photoLibraryAutoAdvance"));
    autoAdvance->setToolTip(tr("After a rating, pick or label, move to the next tile."));
    bar->addWidget(autoAdvance);
    bar->addWidget(sizeLabel);
    bar->addWidget(tileSize);
    outer->addLayout(bar);

    QSettings settings;
    const int size = std::clamp(settings.value(QString::fromUtf8(kTileSizeKey), 160).toInt(), tileSize->minimum(), tileSize->maximum());
    tileSize->setValue(size);
    delegate->setTileSize(size);
    QObject::connect(tileSize, &QSlider::valueChanged, panel, [this](int value) {
        delegate->setTileSize(value);
        view->doItemsLayout();
        view->viewport()->update();
        QSettings().setValue(QString::fromUtf8(kTileSizeKey), value);
    });

    QObject::connect(folders->selectionModel(), &QItemSelectionModel::currentChanged, panel, [this](const QModelIndex& current) {
        if (!current.isValid() || !catalog) {
            return;
        }
        selectedFolder = current.data(kFolderIdRole).toLongLong();
        message.clear();
        model->setFolderFilter(selectedFolder, true);
        updateState();
    });
    QObject::connect(view->selectionModel(), &QItemSelectionModel::selectionChanged, panel, [this]() {
        updateState();
        loupeTimer->start();
    });
    auto onRowsChanged = [this]() { updateState(); };
    QObject::connect(model, &QAbstractItemModel::rowsInserted, panel, onRowsChanged);
    QObject::connect(model, &QAbstractItemModel::rowsRemoved, panel, onRowsChanged);
    QObject::connect(model, &QAbstractItemModel::modelReset, panel, onRowsChanged);
    QObject::connect(model, &QAbstractItemModel::dataChanged, panel, [this]() {
        panel->setProperty("natronPhotoLibraryThumbsRequested", model->requestedThumbnailCount());
        panel->setProperty("natronPhotoLibraryThumbsLoaded", model->loadedThumbnailCount());
    });

    loupe.reset(new PhotoLoupe(gui));
    loupeTimer = new QTimer(panel);
    loupeTimer->setSingleShot(true);
    loupeTimer->setInterval(40);
    QObject::connect(loupeTimer, &QTimer::timeout, panel, [this]() { refreshLoupe(); });
    publishLoupe(QString());

    pollTimer = new QTimer(panel);
    pollTimer->setInterval(100);
    QObject::connect(pollTimer, &QTimer::timeout, panel, [this]() { pollJob(); });
    watcher = new QFutureWatcher<JobResult>(panel);
    QObject::connect(watcher, &QFutureWatcher<JobResult>::finished, panel, [this]() { finishJob(); });
    QObject::connect(cancel, &QPushButton::clicked, panel, [this]() {
        if (shared) {
            shared->cancel.store(true);
            cancel->setEnabled(false);
        }
    });
}

void
PhotoLibraryPanel::Implementation::buildActions(QMenu* fileMenu)
{
    actionNew = fileMenu->addAction(tr("New Catalog..."), panel, &PhotoLibraryPanel::newCatalog);
    actionOpen = fileMenu->addAction(tr("Open Catalog..."), panel, &PhotoLibraryPanel::openCatalog);
    menuRecent = fileMenu->addMenu(tr("Open Recent Catalog"));
    QObject::connect(menuRecent, &QMenu::aboutToShow, panel, [this]() { rebuildRecentMenu(); });
    rebuildRecentMenu();
    fileMenu->addSeparator();
    actionImport = fileMenu->addAction(tr("Import Photos..."), panel, &PhotoLibraryPanel::importPhotos);
    actionRescan = fileMenu->addAction(tr("Rescan"), panel, &PhotoLibraryPanel::rescan);
    actionRescan->setToolTip(tr("Brings the catalog in line with the disk: new files are added, files that are gone are marked missing. Rescans the selected folder, or every folder."));
    actionRelocate = fileMenu->addAction(tr("Find Missing Folder..."), panel, &PhotoLibraryPanel::findMissingFolder);
    actionRelocate->setToolTip(tr("Points the folder selected in the sidebar, and its subfolders, at where it was moved to."));
    actionSave = fileMenu->addAction(tr("Save Metadata to File"), panel, &PhotoLibraryPanel::saveMetadataToFile);
    actionSave->setToolTip(tr("Writes rating, pick, label and, for images, title, caption and keywords of the selected tiles to their XMP sidecars."));
    actionRead = fileMenu->addAction(tr("Read Metadata from File"), panel, &PhotoLibraryPanel::readMetadataFromFile);
    actionRead->setToolTip(tr("Replaces the catalog's values for the selected tiles with those in their XMP sidecars."));
    updateState();
}

void
PhotoLibraryPanel::Implementation::rebuildRecentMenu()
{
    menuRecent->clear();
    const QStringList recent = QSettings().value(QString::fromUtf8(kRecentKey)).toStringList();
    for (const QString& path : recent) {
        QAction* action = menuRecent->addAction(path);
        QObject::connect(action, &QAction::triggered, panel, [this, path]() {
            if (busy()) {
                return;
            }
            const std::string error = panel->openCatalogFile(path, false);
            if (!error.empty()) {
                showError(fromStd(error));

                return;
            }
            gui->ensurePhotoLibraryVisible();
        });
    }
    menuRecent->setEnabled(!recent.isEmpty());
}

void
PhotoLibraryPanel::Implementation::rememberCatalog(const QString& path)
{
    QSettings settings;
    QStringList recent = settings.value(QString::fromUtf8(kRecentKey)).toStringList();
    recent.removeAll(path);
    recent.prepend(path);
    while (recent.size() > kMaxRecentCatalogs) {
        recent.removeLast();
    }
    settings.setValue(QString::fromUtf8(kRecentKey), recent);
    settings.setValue(QString::fromUtf8(kLastKey), path);
    if (menuRecent) {
        rebuildRecentMenu();
    }
}

void
PhotoLibraryPanel::Implementation::rebuildFolders()
{
    const std::int64_t wanted = selectedFolder;
    folderModel->clear();
    if (!catalog) {
        return;
    }
    std::vector<PhotoCatalog::FolderRow> rows;
    const std::string error = catalog->listFolders(&rows);
    if (!error.empty()) {
        showError(fromStd(error));

        return;
    }
    QStandardItem* all = new QStandardItem(tr("All Photos"));
    all->setData(QVariant::fromValue<qlonglong>(0), kFolderIdRole);
    folderModel->appendRow(all);
    std::map<std::int64_t, QStandardItem*> byId;
    QStandardItem* restore = all;
    for (const PhotoCatalog::FolderRow& row : rows) {
        const QString path = fromStd(row.path);
        QStandardItem* parent = all;
        auto it = byId.find(row.parentId);
        if (row.parentId != 0 && it != byId.end()) {
            parent = it->second;
        }
        QStandardItem* item = new QStandardItem(parent == all ? path : QFileInfo(path).fileName());
        item->setToolTip(path);
        item->setData(QVariant::fromValue<qlonglong>(row.id), kFolderIdRole);
        parent->appendRow(item);
        byId[row.id] = item;
        if (row.id == wanted) {
            restore = item;
        }
    }
    folders->expandAll();
    QSignalBlocker blocker(folders->selectionModel());
    folders->setCurrentIndex(restore->index());
    selectedFolder = restore->data(kFolderIdRole).toLongLong();
    blocker.unblock();
    if (selectedFolder != wanted) {
        model->setFolderFilter(selectedFolder, true);
    }
}

void
PhotoLibraryPanel::Implementation::showMessage(const QString& text)
{
    message = text;
    panel->setProperty("natronPhotoLibraryMessage", text);
    status->setText(text);
}

void
PhotoLibraryPanel::Implementation::showError(const QString& text)
{
    showMessage(text);
    Dialogs::errorDialog(NATRON_APPLICATION_NAME, text.toStdString());
}

void
PhotoLibraryPanel::Implementation::updateState()
{
    const bool open = catalog != nullptr;
    const bool idle = !busy();
    stack->setCurrentIndex(open ? 1 : 0);
    folders->setEnabled(idle);
    if (actionNew) {
        actionNew->setEnabled(idle);
        actionOpen->setEnabled(idle);
        menuRecent->menuAction()->setEnabled(idle && !menuRecent->isEmpty());
        actionImport->setEnabled(open && idle);
        actionRescan->setEnabled(open && idle);
        actionRelocate->setEnabled(open && idle && selectedFolder != 0);
        const bool selected = open && idle && view->selectionModel()->hasSelection();
        actionSave->setEnabled(selected);
        actionRead->setEnabled(selected);
    }
    panel->setProperty("natronPhotoLibraryCatalog", catalog ? fromStd(catalog->path()) : QString());
    panel->setProperty("natronPhotoLibraryRows", model->rowCount());
    panel->setProperty("natronPhotoLibraryBusy", !idle);
    panel->setProperty("natronPhotoLibraryThumbsRequested", model->requestedThumbnailCount());
    panel->setProperty("natronPhotoLibraryThumbsLoaded", model->loadedThumbnailCount());
    if (open && idle && message.isEmpty()) {
        status->setText(tr("%1 items").arg(model->rowCount()));
    }
}

bool
PhotoLibraryPanel::Implementation::askCatalogPath(bool create, QString* path)
{
    QFileDialog dialog(panel, create ? tr("New Catalog") : tr("Open Catalog"));
    dialog.setObjectName(QStringLiteral("PhotoCatalogDialog"));
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    dialog.setNameFilter(catalogFilter());
    dialog.setDefaultSuffix(fromStd(PhotoCatalog::extension()).mid(1));
    dialog.setAcceptMode(create ? QFileDialog::AcceptSave : QFileDialog::AcceptOpen);
    dialog.setFileMode(create ? QFileDialog::AnyFile : QFileDialog::ExistingFile);
    const QString last = QSettings().value(QString::fromUtf8(kLastKey)).toString();
    dialog.setDirectory(last.isEmpty() ? QDir::homePath() : QFileInfo(last).absolutePath());
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) {
        return false;
    }
    *path = dialog.selectedFiles().front();

    return true;
}

void
PhotoLibraryPanel::Implementation::selection(std::vector<std::int64_t>* imageIds, std::vector<std::int64_t>* takeIds) const
{
    std::set<std::int64_t> images;
    std::set<std::int64_t> takes;
    const QModelIndexList indexes = view->selectionModel()->selectedIndexes();
    for (const QModelIndex& index : indexes) {
        const std::int64_t takeId = index.data(PhotoLibraryModel::TakeIdRole).toLongLong();
        if (takeId >= 0) {
            takes.insert(takeId);
        } else {
            images.insert(index.data(PhotoLibraryModel::ImageIdRole).toLongLong());
        }
    }
    imageIds->assign(images.begin(), images.end());
    takeIds->assign(takes.begin(), takes.end());
}

void
PhotoLibraryPanel::Implementation::cull(CullField field, int value)
{
    std::vector<std::int64_t> imageIds;
    std::vector<std::int64_t> takeIds;
    selection(&imageIds, &takeIds);
    if (!catalog || busy() || (imageIds.empty() && takeIds.empty())) {
        return;
    }
    const QModelIndex current = view->currentIndex();
    std::string error;
    switch (field) {
    case eCullRating:
        error = catalog->setRating(imageIds, takeIds, value);
        break;
    case eCullPick:
        error = catalog->setPick(imageIds, takeIds, value);
        break;
    case eCullLabel:
        error = catalog->setLabel(imageIds, takeIds, static_cast<PhotoColorLabel>(value));
        break;
    }
    if (!error.empty()) {
        showError(fromStd(error));
        return;
    }
    if (autoAdvance->isChecked() && current.isValid() && current.row() + 1 < model->rowCount()) {
        const QModelIndex next = model->index(current.row() + 1);
        view->selectionModel()->setCurrentIndex(next, QItemSelectionModel::ClearAndSelect);
        view->scrollTo(next);
    }
}

void
PhotoLibraryPanel::Implementation::toggleStack(const QModelIndex& index)
{
    if (!index.isValid() || index.data(PhotoLibraryModel::TakeCountRole).toInt() <= 0) {
        return;
    }
    const std::int64_t imageId = index.data(PhotoLibraryModel::ImageIdRole).toLongLong();
    const bool expand = !model->isStackExpanded(imageId);
    model->setStackExpanded(imageId, expand);
    const int row = model->rowOfImage(imageId);
    if (row >= 0) {
        view->selectionModel()->setCurrentIndex(model->index(row), expand ? QItemSelectionModel::NoUpdate : QItemSelectionModel::ClearAndSelect);
    }
}

bool
PhotoLibraryPanel::Implementation::handleKey(const QKeyEvent* e)
{
    if (!catalog || (e->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier) {
        return false;
    }
    const int key = e->key();
    if (key >= Qt::Key_0 && key <= Qt::Key_5) {
        cull(eCullRating, key - Qt::Key_0);
    } else if (key >= Qt::Key_6 && key <= Qt::Key_9) {
        cull(eCullLabel, static_cast<int>(PhotoColorLabel::eRed) + (key - Qt::Key_6));
    } else if (key == Qt::Key_P) {
        cull(eCullPick, 1);
    } else if (key == Qt::Key_X) {
        cull(eCullPick, -1);
    } else if (key == Qt::Key_U) {
        cull(eCullPick, 0);
    } else if (key == Qt::Key_Space) {
        toggleStack(view->currentIndex());
    } else {
        return false;
    }

    return true;
}

void
PhotoLibraryPanel::Implementation::publishLoupe(const QString& error)
{
    QStringList sources;
    QVariantList inputs;
    QStringList sizes;
    for (int i = 0; i < loupe->count(); ++i) {
        sources << fromStd(loupe->description(i));
        inputs << loupe->viewerInput(i);
        sizes << QStringLiteral("%1x%2").arg(loupe->outputWidth(i)).arg(loupe->outputHeight(i));
    }
    panel->setProperty("natronPhotoLibraryLoupe", loupe->count());
    panel->setProperty("natronPhotoLibraryLoupeSources", sources);
    panel->setProperty("natronPhotoLibraryLoupeInputs", inputs);
    panel->setProperty("natronPhotoLibraryLoupeSizes", sizes);
    panel->setProperty("natronPhotoLibraryLoupeError", error);
    if (!error.isEmpty()) {
        showMessage(error);
    }
}

void
PhotoLibraryPanel::Implementation::closeLoupe()
{
    loupeTimer->stop();
    loupe->close();
    publishLoupe(QString());
}

void
PhotoLibraryPanel::Implementation::refreshLoupe()
{
    QModelIndexList indexes = view->selectionModel()->selectedIndexes();
    if (!catalog || indexes.isEmpty()) {
        closeLoupe();

        return;
    }
    std::sort(indexes.begin(), indexes.end(), [](const QModelIndex& a, const QModelIndex& b) { return a.row() < b.row(); });
    if (indexes.size() > 2) {
        const QModelIndex current = view->currentIndex();
        const QModelIndex shown = view->selectionModel()->isSelected(current) ? current : indexes.front();
        indexes = QModelIndexList { shown };
    }

    std::vector<PhotoLoupe::Source> sources;
    QString error;
    for (const QModelIndex& index : indexes) {
        if (index.data(PhotoLibraryModel::MissingRole).toBool()) {
            error = tr("%1 is missing").arg(index.data(PhotoLibraryModel::FileNameRole).toString());
            continue;
        }
        PhotoLoupe::Source source;
        source.imagePath = index.data(PhotoLibraryModel::PathRole).toString().toStdString();
        if (index.data(PhotoLibraryModel::TakeIdRole).toLongLong() >= 0) {
            source.isTake = true;
            const QString name = index.data(PhotoLibraryModel::TakeNameRole).toString();
            source.takeName = (name == QLatin1String("main")) ? std::string() : name.toStdString();
        } else if (index.data(PhotoLibraryModel::TakeCountRole).toInt() > 0) {
            std::vector<PhotoCatalog::TakeRow> takes;
            const std::string takesError = catalog->takesOfImage(index.data(PhotoLibraryModel::ImageIdRole).toLongLong(), &takes);
            if (takesError == PhotoCatalog::busyError()) {
                // Showing the raw image instead would flash the wrong picture; ask again once the import lets go.
                loupeTimer->start();

                return;
            }
            if (takesError.empty()) {
                const PhotoCatalog::TakeRow* chosen = PhotoCatalog::defaultTake(takes);
                if (chosen && chosen->latestVersion >= 1) {
                    source.isTake = true;
                    source.takeName = chosen->name;
                }
            }
        }
        sources.push_back(source);
    }
    if (sources.empty()) {
        loupe->close();
        publishLoupe(error);

        return;
    }
    const std::string shownError = loupe->show(sources);
    publishLoupe(shownError.empty() ? error : fromStd(shownError));
}

void
PhotoLibraryPanel::Implementation::showContextMenu(const QPoint& pos)
{
    if (!catalog || !view->selectionModel()->hasSelection()) {
        return;
    }
    QMenu menu(view);
    menu.setObjectName(QStringLiteral("photoLibraryContextMenu"));
    QMenu* rating = menu.addMenu(tr("Rating"));
    for (int i = 0; i <= 5; ++i) {
        rating->addAction(i == 0 ? tr("No Rating") : tr("%1 Stars").arg(i), panel, [this, i]() { cull(eCullRating, i); });
    }
    menu.addAction(tr("Pick"), panel, [this]() { cull(eCullPick, 1); });
    menu.addAction(tr("Reject"), panel, [this]() { cull(eCullPick, -1); });
    menu.addAction(tr("Unflag"), panel, [this]() { cull(eCullPick, 0); });
    QMenu* label = menu.addMenu(tr("Colour Label"));
    const char* names[] = { "No Label", "Red", "Yellow", "Green", "Blue", "Purple" };
    for (int i = 0; i <= static_cast<int>(PhotoColorLabel::ePurple); ++i) {
        label->addAction(tr(names[i]), panel, [this, i]() { cull(eCullLabel, i); });
    }
    const QModelIndex under = view->indexAt(pos);
    if (under.isValid() && under.data(PhotoLibraryModel::TakeCountRole).toInt() > 0) {
        menu.addSeparator();
        const bool expanded = model->isStackExpanded(under.data(PhotoLibraryModel::ImageIdRole).toLongLong());
        menu.addAction(expanded ? tr("Collapse Takes") : tr("Expand Takes"), panel, [this, under]() { toggleStack(under); });
    }
    menu.exec(view->viewport()->mapToGlobal(pos));
}

void
PhotoLibraryPanel::Implementation::runSidecar(bool write)
{
    std::vector<std::int64_t> imageIds;
    std::vector<std::int64_t> takeIds;
    selection(&imageIds, &takeIds);
    if (!catalog || (imageIds.empty() && takeIds.empty())) {
        return;
    }
    if (!write && QMessageBox::question(panel, tr("Read Metadata from File"), tr("Replace the catalog's rating, pick, label and keywords of the %1 selected tiles with those in their sidecar files?").arg(imageIds.size() + takeIds.size())) != QMessageBox::Yes) {
        return;
    }
    std::size_t succeeded = 0;
    std::size_t failed = 0;
    QString firstFailure;
    const std::pair<PhotoCatalog::ItemKind, const std::vector<std::int64_t>*> groups[] = {
        { PhotoCatalog::ItemKind::eImage, &imageIds },
        { PhotoCatalog::ItemKind::eTake, &takeIds },
    };
    for (const auto& group : groups) {
        if (group.second->empty()) {
            continue;
        }
        PhotoCatalog::SidecarResult result;
        const std::string error = write ? catalog->saveMetadataToFile(group.first, *group.second, &result)
                                        : catalog->readMetadataFromFile(group.first, *group.second, &result);
        if (!error.empty()) {
            showError(fromStd(error));

            return;
        }
        succeeded += result.succeeded.size();
        failed += result.failures.size();
        if (firstFailure.isEmpty() && !result.failures.empty()) {
            firstFailure = fromStd(result.failures.front().second);
        }
    }
    QString text = write ? tr("Saved metadata for %1 of the selected tiles").arg(succeeded) : tr("Read metadata for %1 of the selected tiles").arg(succeeded);
    if (failed) {
        text += tr(", %1 failed: %2").arg(failed).arg(firstFailure);
    }
    showMessage(text);
    updateState();
}

void
PhotoLibraryPanel::Implementation::startJob(const QString& label, bool cancellable, const JobWork& work)
{
    // Reserved here, before the worker is queued, so a GUI-thread catalog call cannot slip in first.
    std::shared_ptr<PhotoCatalog::ImportLease> lease = std::make_shared<PhotoCatalog::ImportLease>(*catalog);
    if (!lease->ok()) {
        showError(fromStd(PhotoCatalog::busyError()));

        return;
    }
    shared = std::make_shared<JobShared>();
    shared->text = label;
    progress->setRange(0, 0);
    progress->setVisible(true);
    cancel->setEnabled(true);
    cancel->setVisible(cancellable);
    showMessage(label);
    std::shared_ptr<JobShared> job = shared;
    watcher->setFuture(QtConcurrent::run([work, job, lease]() {
        const JobResult result = work(job, *lease);
        lease->release();

        return result;
    }));
    pollTimer->start();
    updateState();
}

void
PhotoLibraryPanel::Implementation::pollJob()
{
    if (!shared) {
        return;
    }
    std::lock_guard<std::mutex> lock(shared->mutex);
    if (shared->total > 0) {
        progress->setRange(0, static_cast<int>(shared->total));
        progress->setValue(static_cast<int>(shared->done));
    }
}

void
PhotoLibraryPanel::Implementation::finishJob()
{
    pollTimer->stop();
    progress->setVisible(false);
    cancel->setVisible(false);
    const JobResult result = watcher->result();
    shared.reset();
    message.clear();
    model->refresh();
    rebuildFolders();
    if (result.error.isEmpty()) {
        showMessage(result.summary);
    } else {
        showError(result.error);
    }
    updateState();
}

PhotoLibraryPanel::PhotoLibraryPanel(Gui* gui)
    : QWidget(gui)
    , PanelWidget(this, gui)
    , _imp(new Implementation(this, gui))
{
    setObjectName(QStringLiteral("photoLibraryPanel"));
    setMinimumWidth(320);
    _imp->buildUi();
    _imp->updateState();

    QTimer::singleShot(0, this, [this]() {
        const QString last = QSettings().value(QString::fromUtf8(kLastKey)).toString();
        if (!_imp->catalog && !last.isEmpty() && QFileInfo::exists(last)) {
            openCatalogFile(last, false);
        }
    });
}

void
PhotoLibraryPanel::closeLoupe()
{
    if (_imp->loupe->isOpen()) {
        _imp->closeLoupe();
    }
}

void
PhotoLibraryPanel::notifyGuiClosing()
{
    closeLoupe();
}

PhotoLibraryPanel::~PhotoLibraryPanel()
{
    _imp->loupe->close();
    if (_imp->shared) {
        _imp->shared->cancel.store(true);
    }
    _imp->watcher->disconnect();
    _imp->watcher->waitForFinished();
    _imp->model->setCatalog(nullptr);
}

PhotoCatalog*
PhotoLibraryPanel::getCatalog() const
{
    return _imp->catalog.get();
}

PhotoLibraryModel*
PhotoLibraryPanel::getModel() const
{
    return _imp->model;
}

bool
PhotoLibraryPanel::isBusy() const
{
    return _imp->busy();
}

std::string
PhotoLibraryPanel::openCatalogFile(const QString& path, bool create)
{
    if (_imp->busy()) {
        return PhotoCatalog::busyError();
    }
    std::unique_ptr<PhotoCatalog> next(new PhotoCatalog());
    const std::string error = create ? next->create(path.toStdString()) : next->open(path.toStdString());
    if (!error.empty()) {
        return error;
    }
    _imp->closeLoupe();
    _imp->model->setCatalog(nullptr);
    _imp->catalog = std::move(next);
    _imp->selectedFolder = 0;
    _imp->message.clear();
    _imp->model->setFolderFilter(0, true);
    _imp->model->setCatalog(_imp->catalog.get());
    _imp->rebuildFolders();
    _imp->rememberCatalog(path);
    _imp->updateState();

    return std::string();
}

void
PhotoLibraryPanel::populateFileMenu(QMenu* menu)
{
    _imp->buildActions(menu);
}

void
PhotoLibraryPanel::newCatalog()
{
    QString path;
    if (_imp->busy() || !_imp->askCatalogPath(true, &path)) {
        return;
    }
    const std::string error = openCatalogFile(path, true);
    if (!error.empty()) {
        _imp->showError(fromStd(error));

        return;
    }
    _imp->gui->ensurePhotoLibraryVisible();
}

void
PhotoLibraryPanel::openCatalog()
{
    QString path;
    if (_imp->busy() || !_imp->askCatalogPath(false, &path)) {
        return;
    }
    const std::string error = openCatalogFile(path, false);
    if (!error.empty()) {
        _imp->showError(fromStd(error));

        return;
    }
    _imp->gui->ensurePhotoLibraryVisible();
}

void
PhotoLibraryPanel::importPhotos()
{
    if (!_imp->catalog || _imp->busy()) {
        return;
    }
    PhotoImportDialog dialog(this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const PhotoImportOptions options = dialog.options();
    PhotoCatalog* catalog = _imp->catalog.get();
    _imp->startJob(tr("Importing photos..."), true, [catalog, options](const std::shared_ptr<JobShared>& shared, PhotoCatalog::ImportLease&) {
        PhotoImport importer(*catalog, options);
        const PhotoImportResult result = importer.runLeased([&shared](const PhotoImportProgress& progress) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->done = progress.done;
            shared->total = progress.total;

            return !shared->cancel.load();
        });
        JobResult out;
        out.error = fromStd(result.error);
        out.summary = importSummary(result);

        return out;
    });
}

void
PhotoLibraryPanel::rescan()
{
    if (!_imp->catalog || _imp->busy()) {
        return;
    }
    std::vector<PhotoCatalog::FolderRow> rows;
    std::string error = _imp->catalog->listFolders(&rows);
    if (!error.empty()) {
        _imp->showError(fromStd(error));

        return;
    }
    std::vector<std::string> roots;
    for (const PhotoCatalog::FolderRow& row : rows) {
        if (_imp->selectedFolder != 0 ? row.id == _imp->selectedFolder : row.parentId == 0) {
            roots.push_back(row.path);
        }
    }
    PhotoCatalog* catalog = _imp->catalog.get();
    _imp->startJob(tr("Rescanning..."), false, [catalog, roots](const std::shared_ptr<JobShared>&, PhotoCatalog::ImportLease& lease) {
        PhotoCatalog::RescanResult result;
        JobResult out;
        out.error = fromStd(catalog->rescan(roots, &result, lease));
        out.summary = QObject::tr("Rescan: %1 added, %2 missing, %3 restored, %4 with a newer sidecar")
                          .arg(result.added)
                          .arg(result.markedMissing)
                          .arg(result.restored)
                          .arg(result.sidecarNewer);
        if (!result.problems.empty()) {
            out.summary += QObject::tr(", %1 problems").arg(result.problems.size());
        }

        return out;
    });
}

void
PhotoLibraryPanel::findMissingFolder()
{
    if (!_imp->catalog || _imp->busy() || _imp->selectedFolder == 0) {
        return;
    }
    std::vector<PhotoCatalog::FolderRow> rows;
    std::string error = _imp->catalog->listFolders(&rows);
    if (!error.empty()) {
        _imp->showError(fromStd(error));

        return;
    }
    std::string oldPath;
    for (const PhotoCatalog::FolderRow& row : rows) {
        if (row.id == _imp->selectedFolder) {
            oldPath = row.path;
        }
    }
    if (oldPath.empty()) {
        return;
    }
    QFileDialog dialog(this, tr("New Location of %1").arg(fromStd(oldPath)));
    dialog.setObjectName(QStringLiteral("PhotoFolderDialog"));
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    dialog.setOption(QFileDialog::ShowDirsOnly, true);
    dialog.setFileMode(QFileDialog::Directory);
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) {
        return;
    }
    error = _imp->catalog->relocateFolder(oldPath, dialog.selectedFiles().front().toStdString());
    if (!error.empty()) {
        _imp->showError(fromStd(error));

        return;
    }
    _imp->model->refresh();
    _imp->rebuildFolders();
    _imp->showMessage(tr("Folder relocated"));
}

void
PhotoLibraryPanel::saveMetadataToFile()
{
    _imp->runSidecar(true);
}

void
PhotoLibraryPanel::readMetadataFromFile()
{
    _imp->runSidecar(false);
}

void
PhotoLibraryPanel::enterEvent(QEnterEvent* e)
{
    enterEventBase();
    QWidget::enterEvent(e);
}

void
PhotoLibraryPanel::leaveEvent(QEvent* e)
{
    leaveEventBase();
    QWidget::leaveEvent(e);
}

void
PhotoLibraryPanel::keyPressEvent(QKeyEvent* e)
{
    handleUnCaughtKeyPressEvent(e);
    QWidget::keyPressEvent(e);
}

void
PhotoLibraryPanel::keyReleaseEvent(QKeyEvent* e)
{
    handleUnCaughtKeyUpEvent(e);
    QWidget::keyReleaseEvent(e);
}

bool
PhotoLibraryPanel::eventFilter(QObject* watched, QEvent* e)
{
    if (watched == _imp->view) {
        const QEvent::Type type = e->type();
        if (type == QEvent::ShortcutOverride || type == QEvent::KeyPress) {
            QKeyEvent* key = static_cast<QKeyEvent*>(e);
            if (key->key() == Qt::Key_Escape && key->modifiers() == Qt::NoModifier && _imp->loupe->isOpen()) {
                if (type == QEvent::KeyPress) {
                    _imp->view->clearSelection();
                    _imp->closeLoupe();
                } else {
                    e->accept();
                }

                return true;
            }
            const bool ours = (key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier && _imp->catalog
                && ((key->key() >= Qt::Key_0 && key->key() <= Qt::Key_9) || key->key() == Qt::Key_P || key->key() == Qt::Key_X || key->key() == Qt::Key_U || key->key() == Qt::Key_Space);
            if (ours && type == QEvent::ShortcutOverride) {
                e->accept();
                return true;
            }
            if (ours && type == QEvent::KeyPress && !key->isAutoRepeat()) {
                return _imp->handleKey(key);
            }
            if (ours) {
                return true;
            }
        }
    } else if (watched == _imp->view->viewport() && e->type() == QEvent::MouseButtonPress) {
        const QMouseEvent* mouse = static_cast<QMouseEvent*>(e);
        if (mouse->button() == Qt::LeftButton) {
            const QModelIndex index = _imp->view->indexAt(mouse->position().toPoint());
            if (index.isValid() && index.data(PhotoLibraryModel::TakeIdRole).toLongLong() < 0 && index.data(PhotoLibraryModel::TakeCountRole).toInt() > 0
                && _imp->delegate->takeBadgeRect(_imp->view->visualRect(index)).contains(mouse->position())) {
                _imp->toggleStack(index);
                return true;
            }
        }
    }

    return QWidget::eventFilter(watched, e);
}

void
PhotoLibraryPanel::mousePressEvent(QMouseEvent* e)
{
    takeClickFocus();
    QWidget::mousePressEvent(e);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_PhotoLibraryPanel.cpp"
