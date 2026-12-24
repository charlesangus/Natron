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

#include "PhotoMetadataPane.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/QEvent>
#include <QtCore/QFutureWatcher>
#include <QtCore/QMetaObject>
#include <QtCore/QStringListModel>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtCore/QVariant>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QCompleter>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QInputDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QSplitter>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QVBoxLayout>

#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Metadata/MetadataText.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoMetadata.h"
#include "Gui/PhotoCatalogSubscription.h"
#include "Gui/PhotoKeywordTree.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr int kReloadDebounceMs = 100;
constexpr int kBusyRetryMs = 250;
// Long enough not to write the catalog per keystroke, short enough that a caption typed and
// left is kept even when focus never leaves the box.
constexpr int kCaptionIdleMs = 1000;

const char* const kPickNames[] = { "none", "picked", "rejected" };
const char* const kLabelNames[] = { "none", "red", "yellow", "green", "blue", "purple" };

struct PaneData {
    bool interrupted = false;
    std::string error;
    std::vector<PhotoCatalog::TakeRow> takes;
    std::vector<PhotoCatalog::ImageDetails> details; ///< each image of the selection once, takes' images included
    std::vector<PhotoCatalog::KeywordRow> keywords;
    std::map<std::int64_t, int> totals;
    std::map<std::int64_t, int> usage;
    std::string exifPath; ///< the file of the selection's only image, empty for any other selection
    bool exifRead = false; ///< exifTags was read from exifPath; false when it was already shown
    std::vector<std::pair<std::string, std::string>> exifTags;
};
using PaneDataPtr = std::shared_ptr<PaneData>;

std::string
imagePathOf(const PhotoCatalog::ImageDetails& d)
{
    if (d.folder.empty() || d.folder.back() == '/') {
        return d.folder + d.filename;
    }
    return d.folder + "/" + d.filename;
}

PaneDataPtr
readPane(PhotoCatalog* catalog, std::vector<std::int64_t> imageIds, std::vector<std::int64_t> takeIds, std::string shownExifPath, std::shared_ptr<std::atomic<bool>> cancel)
{
    PaneDataPtr data = std::make_shared<PaneData>();
    PhotoCatalog::PreemptibleReads reads(*catalog, cancel.get());
    std::string error = catalog->takeRows(takeIds, &data->takes);
    std::vector<std::int64_t> images;
    if (error.empty()) {
        std::set<std::int64_t> seen;
        images.reserve(imageIds.size() + data->takes.size());
        for (std::int64_t id : imageIds) {
            if (seen.insert(id).second) {
                images.push_back(id);
            }
        }
        for (const PhotoCatalog::TakeRow& take : data->takes) {
            if (seen.insert(take.imageId).second) {
                images.push_back(take.imageId);
            }
        }
        error = catalog->imageDetails(images, &data->details);
    }
    if (error.empty()) {
        error = catalog->listKeywords(&data->keywords);
    }
    if (error.empty()) {
        error = catalog->keywordImageCounts(&data->totals);
    }
    if (error.empty()) {
        std::vector<std::int64_t> known;
        known.reserve(data->details.size());
        for (const PhotoCatalog::ImageDetails& d : data->details) {
            known.push_back(d.id);
        }
        error = catalog->keywordUsage(known, &data->usage);
    }
    // The file itself, not the catalog, holds the full EXIF; it is read once per selected image.
    if (error.empty() && data->details.size() == 1 && !cancel->load()) {
        data->exifPath = imagePathOf(data->details.front());
        if (data->exifPath != shownExifPath) {
            const ImageMetadata exif = PhotoMetadata::exifMetadata(data->exifPath);
            for (ImageMetadata::const_iterator it = exif.begin(); it != exif.end(); ++it) {
                data->exifTags.emplace_back(it->first, MetadataText::formatValuePlain(it->second));
            }
            data->exifRead = true;
        }
    }
    data->error = error;
    data->interrupted = reads.interrupted() || cancel->load();
    return data;
}

template <typename T>
struct Common {
    bool any = false;
    bool mixed = false;
    T value {};

    void add(const T& v)
    {
        if (!any) {
            any = true;
            value = v;
        } else if (!(v == value)) {
            mixed = true;
        }
    }
};

QString
trimmedNumber(double v, int decimals)
{
    QString s = QString::number(v, 'f', decimals);
    if (s.contains(QLatin1Char('.'))) {
        while (s.endsWith(QLatin1Char('0'))) {
            s.chop(1);
        }
        if (s.endsWith(QLatin1Char('.'))) {
            s.chop(1);
        }
    }
    return s;
}

QString
exposureText(const PhotoCatalog::ImageDetails& d)
{
    QStringList parts;
    if (d.shutter > 0.) {
        if (d.shutter >= 1.) {
            parts << QStringLiteral("%1 s").arg(trimmedNumber(d.shutter, 1));
        } else {
            const double inverse = 1. / d.shutter;
            const double whole = std::round(inverse);
            // Slow exposures such as 0.4 s have no 1/n form; rounding would misreport them.
            if (d.shutter <= 0.25 || std::abs(inverse - whole) < 0.05) {
                parts << QStringLiteral("1/%1 s").arg(static_cast<long long>(whole));
            } else {
                parts << QStringLiteral("%1 s").arg(trimmedNumber(d.shutter, 2));
            }
        }
    }
    if (d.aperture > 0.) {
        parts << QStringLiteral("f/%1").arg(trimmedNumber(d.aperture, 1));
    }
    if (d.iso > 0) {
        parts << QStringLiteral("ISO %1").arg(d.iso);
    }
    if (d.focal > 0.) {
        parts << QStringLiteral("%1 mm").arg(trimmedNumber(d.focal, 1));
    }
    return parts.join(QStringLiteral("  "));
}

QString
sizeText(const PhotoCatalog::ImageDetails& d)
{
    if (d.width <= 0 || d.height <= 0) {
        return QString();
    }
    return QStringLiteral("%1 x %2").arg(d.width).arg(d.height);
}

QString
pathParent(const QString& path)
{
    const int cut = path.lastIndexOf(QLatin1Char('|'));
    return cut < 0 ? QString() : path.left(cut);
}

/// The entry takes comma-separated keywords, so only the text after the last comma is matched
/// and a chosen keyword replaces just that text.
class KeywordCompleter : public QCompleter {
public:
    KeywordCompleter(QAbstractItemModel* model, QLineEdit* edit)
        : QCompleter(model, edit)
        , _edit(edit)
    {
    }

    QStringList splitPath(const QString& path) const override
    {
        return { path.mid(path.lastIndexOf(QLatin1Char(',')) + 1).trimmed() };
    }

    QString pathFromIndex(const QModelIndex& index) const override
    {
        const QString keyword = QCompleter::pathFromIndex(index);
        const QString text = _edit->text();
        const int cut = text.lastIndexOf(QLatin1Char(','));
        return cut < 0 ? keyword : text.left(cut + 1) + QLatin1Char(' ') + keyword;
    }

private:
    QLineEdit* _edit;
};
} // namespace

struct PhotoMetadataPane::Implementation {
    explicit Implementation(PhotoMetadataPane* p)
        : pane(p)
    {
    }

    PhotoMetadataPane* pane;
    std::shared_ptr<PhotoCatalog> owner;
    PhotoCatalog* catalog = nullptr;
    int catalogGeneration = 0;
    PhotoCatalogSubscription subscription;

    std::vector<std::int64_t> imageIds;
    std::vector<std::int64_t> takeIds;
    /// Each image of the selection once, as of the last read applied.
    std::vector<std::int64_t> images;
    int generation = 0;
    int loadedGeneration = -1;

    QTimer* reloadTimer = nullptr;
    QTimer* captionTimer = nullptr;
    std::unique_ptr<QThreadPool> pool;
    /// One thread, so edits land in the order they were made.
    std::unique_ptr<QThreadPool> writer;
    QFutureWatcher<PaneDataPtr>* watcher = nullptr;
    int watcherGeneration = 0;
    std::shared_ptr<std::atomic<bool>> cancel;
    bool queued = false;
    bool updating = false;
    bool captionDirty = false;
    bool locked = false;
    int pendingWrites = 0;
    std::vector<std::function<void()>> afterWrites;

    QLabel* camera = nullptr;
    QLabel* lens = nullptr;
    QLabel* exposure = nullptr;
    QLabel* date = nullptr;
    QLabel* size = nullptr;
    QLineEdit* title = nullptr;
    QPlainTextEdit* caption = nullptr;
    QComboBox* rating = nullptr;
    QComboBox* pick = nullptr;
    QComboBox* label = nullptr;
    QLineEdit* entry = nullptr;
    QStringListModel* completions = nullptr;
    PhotoKeywordTree* tree = nullptr;
    QTreeWidget* exifTags = nullptr;
    std::string exifPath; ///< whose tags exifTags shows

    void buildUi();
    QLabel* addInfoRow(QFormLayout* form, const QString& name, const QString& objectName);
    QComboBox* addChoice(QFormLayout* form, const QString& name, const QString& objectName, const QStringList& items);

    bool editable() const { return catalog && !locked && loadedGeneration == generation; }
    void subscribe(PhotoCatalog* next);
    void reload();
    void stop();
    void finish(QFutureWatcher<PaneDataPtr>* finished);
    void apply(const PaneData& data);
    void applyEditable();
    void clearShown();
    void showInfo(QLabel* field, const Common<std::string>& value);
    void showChoice(QComboBox* combo, const Common<int>& value);
    void publishChoices();
    void showExifTags(const PaneData& data);

    bool succeeded(const std::string& error);
    void publishLoading();
    bool refuseWhileLocked();
    void write(const std::function<std::string(PhotoCatalog&)>& edit, const std::function<void()>& done);
    void commitPending();
    void commitTitle();
    void commitCaption();
    void commitChoice(QComboBox* combo, int index);
    void addFromEntry();
    void toggleKeyword(const QString& path, bool checked);
    void moveKeyword(const QString& path, const QString& parentPath);
    void showTreeMenu(const QPoint& pos);
    void confirmDelete(const QString& path, int used);
};

const char*
PhotoMetadataPane::mixedText()
{
    return "<mixed>";
}

PhotoMetadataPane::PhotoMetadataPane(QWidget* parent)
    : QWidget(parent)
    , _imp(new Implementation(this))
{
    setObjectName(QStringLiteral("photoMetadataPane"));
    _imp->buildUi();
    _imp->pool.reset(new QThreadPool);
    _imp->pool->setMaxThreadCount(1);
    _imp->writer.reset(new QThreadPool);
    _imp->writer->setMaxThreadCount(1);
    _imp->reloadTimer = new QTimer(this);
    _imp->reloadTimer->setSingleShot(true);
    QObject::connect(_imp->reloadTimer, &QTimer::timeout, this, [this]() { _imp->reload(); });
    _imp->captionTimer = new QTimer(this);
    _imp->captionTimer->setSingleShot(true);
    _imp->captionTimer->setInterval(kCaptionIdleMs);
    QObject::connect(_imp->captionTimer, &QTimer::timeout, this, [this]() { _imp->commitCaption(); });
    _imp->clearShown();
    _imp->applyEditable();
}

PhotoMetadataPane::~PhotoMetadataPane()
{
    setCatalog(nullptr);
    // Queued edits hold the catalogs they write and report back to this pane.
    _imp->writer->waitForDone();
    // The children outlive _imp while QWidget deletes them, and a focused editor still reports
    // losing focus then.
    _imp->caption->removeEventFilter(this);
    for (QObject* child : findChildren<QObject*>()) {
        child->disconnect(this);
    }
}

QLabel*
PhotoMetadataPane::Implementation::addInfoRow(QFormLayout* form, const QString& name, const QString& objectName)
{
    QLabel* value = new QLabel(pane);
    value->setObjectName(objectName);
    value->setTextInteractionFlags(Qt::TextSelectableByMouse);
    value->setWordWrap(true);
    form->addRow(name, value);
    return value;
}

QComboBox*
PhotoMetadataPane::Implementation::addChoice(QFormLayout* form, const QString& name, const QString& objectName, const QStringList& items)
{
    QComboBox* combo = new QComboBox(pane);
    combo->setObjectName(objectName);
    for (int i = 0; i < items.size(); ++i) {
        combo->addItem(items[i], i);
    }
    form->addRow(name, combo);
    QObject::connect(combo, &QComboBox::activated, pane, [this, combo](int index) { commitChoice(combo, index); });
    return combo;
}

void
PhotoMetadataPane::Implementation::buildUi()
{
    QVBoxLayout* layout = new QVBoxLayout(pane);
    layout->setContentsMargins(0, 0, 0, 0);
    QSplitter* split = new QSplitter(Qt::Vertical, pane);
    split->setObjectName(QStringLiteral("photoMetadataSplitter"));
    split->setChildrenCollapsible(false);
    layout->addWidget(split);

    QWidget* fields = new QWidget(split);
    fields->setObjectName(QStringLiteral("photoMetadataFields"));
    QVBoxLayout* fieldsLayout = new QVBoxLayout(fields);
    fieldsLayout->setContentsMargins(4, 4, 4, 4);
    QFormLayout* info = new QFormLayout;
    info->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    camera = addInfoRow(info, tr("Camera"), QStringLiteral("photoMetadataCamera"));
    lens = addInfoRow(info, tr("Lens"), QStringLiteral("photoMetadataLens"));
    exposure = addInfoRow(info, tr("Exposure"), QStringLiteral("photoMetadataExposure"));
    date = addInfoRow(info, tr("Date"), QStringLiteral("photoMetadataDate"));
    size = addInfoRow(info, tr("Size"), QStringLiteral("photoMetadataSize"));
    title = new QLineEdit(fields);
    title->setObjectName(QStringLiteral("photoMetadataTitle"));
    title->setToolTip(tr("The title of the selected images. Takes share their image's title."));
    info->addRow(tr("Title"), title);
    caption = new QPlainTextEdit(fields);
    caption->setObjectName(QStringLiteral("photoMetadataCaption"));
    caption->setToolTip(tr("The caption of the selected images. Takes share their image's caption. "
                           "It is saved when you leave the box or pause typing."));
    caption->setTabChangesFocus(true);
    caption->setFixedHeight(caption->fontMetrics().lineSpacing() * 4 + 12);
    caption->installEventFilter(pane);
    info->addRow(tr("Caption"), caption);
    rating = addChoice(info, tr("Rating"), QStringLiteral("photoMetadataRating"),
                       { tr("None"), tr("1 Star"), tr("2 Stars"), tr("3 Stars"), tr("4 Stars"), tr("5 Stars") });
    pick = addChoice(info, tr("Pick"), QStringLiteral("photoMetadataPick"), { tr("None"), tr("Picked"), tr("Rejected") });
    label = addChoice(info, tr("Label"), QStringLiteral("photoMetadataLabel"),
                      { tr("None"), tr("Red"), tr("Yellow"), tr("Green"), tr("Blue"), tr("Purple") });
    fieldsLayout->addLayout(info);
    fieldsLayout->addStretch(1);
    split->addWidget(fields);

    QWidget* keywords = new QWidget(split);
    QVBoxLayout* keywordsLayout = new QVBoxLayout(keywords);
    keywordsLayout->setContentsMargins(4, 4, 4, 4);
    QLabel* heading = new QLabel(tr("Keywords"), keywords);
    QFont bold = heading->font();
    bold.setBold(true);
    heading->setFont(bold);
    keywordsLayout->addWidget(heading);
    entry = new QLineEdit(keywords);
    entry->setObjectName(QStringLiteral("photoKeywordEntry"));
    entry->setPlaceholderText(tr("Add keywords, e.g. Places|Paris, Travel"));
    entry->setToolTip(tr("Type keywords and press Return to add them to the selected images. Separate "
                         "keywords with commas; \"|\" separates the levels of a keyword, so Places|Paris "
                         "is Paris under Places. Missing keywords are created."));
    completions = new QStringListModel(entry);
    QCompleter* completer = new KeywordCompleter(completions, entry);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setFilterMode(Qt::MatchContains);
    entry->setCompleter(completer);
    keywordsLayout->addWidget(entry);
    tree = new PhotoKeywordTree(keywords);
    keywordsLayout->addWidget(tree, 1);
    split->addWidget(keywords);

    QWidget* exif = new QWidget(split);
    QVBoxLayout* exifLayout = new QVBoxLayout(exif);
    exifLayout->setContentsMargins(4, 4, 4, 4);
    QLabel* exifHeading = new QLabel(tr("EXIF"), exif);
    exifHeading->setFont(bold);
    exifLayout->addWidget(exifHeading);
    exifTags = new QTreeWidget(exif);
    exifTags->setObjectName(QStringLiteral("photoMetadataExifTags"));
    exifTags->setColumnCount(2);
    exifTags->setHeaderLabels({ tr("Key"), tr("Value") });
    exifTags->setRootIsDecorated(false);
    exifTags->setUniformRowHeights(true);
    exifTags->setAlternatingRowColors(true);
    exifTags->setSelectionMode(QAbstractItemView::ExtendedSelection);
    exifTags->setToolTip(tr("Every EXIF tag of the selected image, under the metadata keys a Read node "
                            "gives it. Shown when a single image or take is selected."));
    exifLayout->addWidget(exifTags, 1);
    split->addWidget(exif);
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    split->setStretchFactor(2, 1);

    QObject::connect(title, &QLineEdit::editingFinished, pane, [this]() { commitTitle(); });
    QObject::connect(caption, &QPlainTextEdit::textChanged, pane, [this]() {
        if (updating) {
            return;
        }
        captionDirty = true;
        captionTimer->start();
        publishLoading();
    });
    QObject::connect(entry, &QLineEdit::returnPressed, pane, [this]() { addFromEntry(); });
    QObject::connect(tree, &PhotoKeywordTree::keywordToggled, pane, [this](const QString& path, bool checked) { toggleKeyword(path, checked); });
    QObject::connect(tree, &PhotoKeywordTree::moveRequested, pane, [this](const QString& path, const QString& parentPath) { moveKeyword(path, parentPath); });
    QObject::connect(tree, &QWidget::customContextMenuRequested, pane, [this](const QPoint& pos) { showTreeMenu(pos); });
}

void
PhotoMetadataPane::setCatalog(const std::shared_ptr<PhotoCatalog>& owner)
{
    PhotoCatalog* catalog = owner.get();
    if (catalog == _imp->catalog) {
        return;
    }
    if (_imp->catalog) {
        _imp->commitPending();
    }
    _imp->stop();
    _imp->subscribe(catalog);
    _imp->owner = owner;
    _imp->catalog = catalog;
    ++_imp->catalogGeneration;
    _imp->imageIds.clear();
    _imp->takeIds.clear();
    _imp->images.clear();
    ++_imp->generation;
    _imp->loadedGeneration = -1;
    _imp->clearShown();
    _imp->applyEditable();
    if (catalog) {
        _imp->reload();
    }
}

void
PhotoMetadataPane::setSelection(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds)
{
    if (imageIds == _imp->imageIds && takeIds == _imp->takeIds) {
        return;
    }
    _imp->commitPending();
    _imp->imageIds = imageIds;
    _imp->takeIds = takeIds;
    ++_imp->generation;
    _imp->applyEditable();
    setProperty("natronPhotoMetadataItems", static_cast<int>(imageIds.size() + takeIds.size()));
    if (_imp->catalog) {
        _imp->reloadTimer->start(kReloadDebounceMs);
        setProperty("natronPhotoMetadataLoading", true);
    }
}

void
PhotoMetadataPane::refresh()
{
    if (_imp->catalog) {
        _imp->reloadTimer->start(kReloadDebounceMs);
    }
}

bool
PhotoMetadataPane::isReading() const
{
    return _imp->watcher != nullptr || _imp->reloadTimer->isActive() || _imp->captionTimer->isActive() || _imp->pendingWrites > 0;
}

void
PhotoMetadataPane::whenWritten(const std::function<void()>& next)
{
    _imp->commitPending();
    if (_imp->pendingWrites == 0) {
        next();
        return;
    }
    _imp->afterWrites.push_back(next);
}

void
PhotoMetadataPane::setLocked(bool locked)
{
    if (locked == _imp->locked) {
        return;
    }
    if (locked) {
        _imp->commitPending();
    }
    _imp->locked = locked;
    _imp->applyEditable();
}

bool
PhotoMetadataPane::eventFilter(QObject* watched, QEvent* e)
{
    if (watched == _imp->caption && e->type() == QEvent::FocusOut) {
        _imp->commitCaption();
    }
    return QWidget::eventFilter(watched, e);
}

void
PhotoMetadataPane::Implementation::subscribe(PhotoCatalog* next)
{
    const unsigned shown = PhotoCatalog::eFieldRating | PhotoCatalog::eFieldPick | PhotoCatalog::eFieldLabel | PhotoCatalog::eFieldTitle | PhotoCatalog::eFieldCaption | PhotoCatalog::eFieldKeywords | PhotoCatalog::eFieldTakes;
    QTimer* timer = reloadTimer;
    subscription.subscribe(
        next,
        [shown](const PhotoCatalog::Change& change) { return change.kind != PhotoCatalog::ItemKind::eCollection && (change.fields & shown) != 0; },
        [timer](const PhotoCatalog::Change&) { timer->start(kReloadDebounceMs); });
}

void
PhotoMetadataPane::Implementation::reload()
{
    reloadTimer->stop();
    if (!catalog) {
        return;
    }
    if (watcher) {
        // Its result may predate the selection or the edit that asked for this read.
        cancel->store(true);
        catalog->wakePreemptibleReads();
        queued = true;
        return;
    }
    queued = false;
    cancel = std::make_shared<std::atomic<bool>>(false);
    watcher = new QFutureWatcher<PaneDataPtr>(pane);
    watcherGeneration = generation;
    QFutureWatcher<PaneDataPtr>* started = watcher;
    QObject::connect(started, &QFutureWatcher<PaneDataPtr>::finished, pane, [this, started]() { finish(started); });
    started->setFuture(QtConcurrent::run(pool.get(), &readPane, catalog, imageIds, takeIds, exifPath, cancel));
    pane->setProperty("natronPhotoMetadataLoading", true);
}

void
PhotoMetadataPane::Implementation::stop()
{
    reloadTimer->stop();
    queued = false;
    if (watcher) {
        cancel->store(true);
        if (catalog) {
            catalog->wakePreemptibleReads();
        }
        watcher->waitForFinished();
        watcher->disconnect(pane);
        watcher->deleteLater();
        watcher = nullptr;
    }
    publishLoading();
}

void
PhotoMetadataPane::Implementation::finish(QFutureWatcher<PaneDataPtr>* finished)
{
    finished->deleteLater();
    if (finished != watcher) {
        return;
    }
    watcher = nullptr;
    const PaneDataPtr data = finished->result();
    if (queued || data->interrupted || watcherGeneration != generation) {
        reload();
        return;
    }
    if (data->error == PhotoCatalog::busyError()) {
        reloadTimer->start(kBusyRetryMs);
        return;
    }
    if (!data->error.empty()) {
        Q_EMIT pane->editFailed(QString::fromStdString(data->error));
        // What is shown belongs to an older read, maybe of another selection; an edit made on it
        // would reach the wrong images.
        loadedGeneration = -1;
        images.clear();
        clearShown();
        applyEditable();
        publishLoading();
        return;
    }
    apply(*data);
    publishLoading();
}

void
PhotoMetadataPane::Implementation::showInfo(QLabel* field, const Common<std::string>& value)
{
    field->setText(value.mixed ? QString::fromUtf8(mixedText()) : QString::fromStdString(value.value));
}

void
PhotoMetadataPane::Implementation::showChoice(QComboBox* combo, const Common<int>& value)
{
    const bool hasMixed = combo->count() > 0 && !combo->itemData(0).isValid();
    if (value.mixed) {
        if (!hasMixed) {
            combo->insertItem(0, QString::fromUtf8(mixedText()));
        }
        combo->setCurrentIndex(0);
        return;
    }
    if (hasMixed) {
        combo->removeItem(0);
    }
    const int index = combo->findData(value.value);
    combo->setCurrentIndex(index < 0 ? 0 : index);
}

void
PhotoMetadataPane::Implementation::clearShown()
{
    updating = true;
    for (QLabel* field : { camera, lens, exposure, date, size }) {
        field->clear();
    }
    title->clear();
    title->setPlaceholderText(QString());
    title->setModified(false);
    caption->clear();
    caption->setPlaceholderText(QString());
    captionDirty = false;
    captionTimer->stop();
    showChoice(rating, Common<int>());
    showChoice(pick, Common<int>());
    showChoice(label, Common<int>());
    completions->setStringList({});
    tree->setKeywords({}, {}, {}, 0);
    exifTags->clear();
    exifPath.clear();
    updating = false;
    pane->setProperty("natronPhotoMetadataExif", QStringList());
    pane->setProperty("natronPhotoMetadataExifTags", QStringList());
    pane->setProperty("natronPhotoMetadataTitle", QString());
    pane->setProperty("natronPhotoMetadataCaption", QString());
    pane->setProperty("natronPhotoKeywordTree", QStringList());
    publishChoices();
}

void
PhotoMetadataPane::Implementation::publishChoices()
{
    auto text = [](QComboBox* combo, const char* const* names) {
        const QVariant value = combo->currentData();
        if (!value.isValid()) {
            return QString::fromUtf8(mixedText());
        }
        return names ? QString::fromUtf8(names[value.toInt()]) : QString::number(value.toInt());
    };
    pane->setProperty("natronPhotoMetadataRating", text(rating, nullptr));
    pane->setProperty("natronPhotoMetadataPick", text(pick, kPickNames));
    pane->setProperty("natronPhotoMetadataLabel", text(label, kLabelNames));
}

void
PhotoMetadataPane::Implementation::apply(const PaneData& data)
{
    const bool firstForSelection = loadedGeneration != generation;
    loadedGeneration = generation;
    images.clear();
    Common<std::string> cameraValue, lensValue, exposureValue, dateValue, sizeValue, titleValue, captionValue;
    for (const PhotoCatalog::ImageDetails& d : data.details) {
        images.push_back(d.id);
        cameraValue.add(d.camera);
        lensValue.add(d.lens);
        exposureValue.add(exposureText(d).toStdString());
        dateValue.add(d.captureTime);
        sizeValue.add(sizeText(d).toStdString());
        titleValue.add(d.title);
        captionValue.add(d.caption);
    }
    // Rating, pick and label are each tile's own: an image row's, or a take row's.
    std::set<std::int64_t> selectedImages(imageIds.begin(), imageIds.end());
    Common<int> ratingValue, pickValue, labelValue;
    for (const PhotoCatalog::ImageDetails& d : data.details) {
        if (selectedImages.count(d.id)) {
            ratingValue.add(d.rating);
            pickValue.add(d.pick < 0 ? 2 : d.pick);
            labelValue.add(static_cast<int>(d.label));
        }
    }
    for (const PhotoCatalog::TakeRow& t : data.takes) {
        ratingValue.add(t.rating);
        pickValue.add(t.pick < 0 ? 2 : t.pick);
        labelValue.add(static_cast<int>(t.label));
    }

    updating = true;
    showInfo(camera, cameraValue);
    showInfo(lens, lensValue);
    showInfo(exposure, exposureValue);
    showInfo(date, dateValue);
    showInfo(size, sizeValue);
    const bool keepTitle = !firstForSelection && title->hasFocus() && title->isModified();
    if (!keepTitle) {
        const QString shown = titleValue.mixed ? QString() : QString::fromStdString(titleValue.value);
        if (title->text() != shown) {
            title->setText(shown);
        }
        title->setPlaceholderText(titleValue.mixed ? QString::fromUtf8(mixedText()) : QString());
        title->setModified(false);
    }
    if (firstForSelection || !captionDirty) {
        const QString shown = captionValue.mixed ? QString() : QString::fromStdString(captionValue.value);
        if (caption->toPlainText() != shown) {
            caption->setPlainText(shown);
        }
        caption->setPlaceholderText(captionValue.mixed ? QString::fromUtf8(mixedText()) : QString());
        captionDirty = false;
        captionTimer->stop();
    }
    showChoice(rating, ratingValue);
    showChoice(pick, pickValue);
    showChoice(label, labelValue);
    QStringList paths;
    paths.reserve(static_cast<int>(data.keywords.size()));
    for (const PhotoCatalog::KeywordRow& row : data.keywords) {
        paths << QString::fromStdString(row.path);
    }
    completions->setStringList(paths);
    tree->setKeywords(data.keywords, data.totals, data.usage, static_cast<int>(images.size()));
    updating = false;
    applyEditable();

    QStringList exif;
    exif << QStringLiteral("camera: %1").arg(camera->text()) << QStringLiteral("lens: %1").arg(lens->text())
         << QStringLiteral("exposure: %1").arg(exposure->text()) << QStringLiteral("date: %1").arg(date->text())
         << QStringLiteral("size: %1").arg(size->text());
    pane->setProperty("natronPhotoMetadataExif", exif);
    if (data.exifRead || data.exifPath.empty()) {
        showExifTags(data);
    }
    pane->setProperty("natronPhotoMetadataTitle", titleValue.mixed ? QString::fromUtf8(mixedText()) : QString::fromStdString(titleValue.value));
    pane->setProperty("natronPhotoMetadataCaption", captionValue.mixed ? QString::fromUtf8(mixedText()) : QString::fromStdString(captionValue.value));
    pane->setProperty("natronPhotoKeywordTree", tree->describe());
    publishChoices();
}

void
PhotoMetadataPane::Implementation::showExifTags(const PaneData& data)
{
    exifPath = data.exifPath;
    exifTags->clear();
    QStringList described;
    QList<QTreeWidgetItem*> items;
    for (const std::pair<std::string, std::string>& tag : data.exifTags) {
        const QString key = QString::fromStdString(tag.first);
        const QString value = QString::fromStdString(tag.second);
        QTreeWidgetItem* item = new QTreeWidgetItem(QStringList { key, value });
        item->setToolTip(1, value);
        items << item;
        described << QStringLiteral("%1: %2").arg(key, value);
    }
    exifTags->addTopLevelItems(items);
    exifTags->resizeColumnToContents(0);
    pane->setProperty("natronPhotoMetadataExifTags", described);
}

void
PhotoMetadataPane::Implementation::applyEditable()
{
    const bool on = editable() && !(imageIds.empty() && takeIds.empty());
    title->setReadOnly(!on);
    caption->setReadOnly(!on);
    rating->setEnabled(on);
    pick->setEnabled(on);
    label->setEnabled(on);
    entry->setEnabled(on && !images.empty());
}

bool
PhotoMetadataPane::Implementation::succeeded(const std::string& error)
{
    if (error.empty()) {
        return true;
    }
    Q_EMIT pane->editFailed(QString::fromStdString(error));
    return false;
}

void
PhotoMetadataPane::Implementation::publishLoading()
{
    pane->setProperty("natronPhotoMetadataLoading", pane->isReading());
}

bool
PhotoMetadataPane::Implementation::refuseWhileLocked()
{
    if (!locked) {
        return false;
    }
    Q_EMIT pane->editFailed(QString::fromUtf8(PhotoCatalog::busyError()));
    reloadTimer->start(kReloadDebounceMs);
    return true;
}

void
PhotoMetadataPane::Implementation::write(const std::function<std::string(PhotoCatalog&)>& edit, const std::function<void()>& done)
{
    if (!owner) {
        return;
    }
    PhotoMetadataPane* receiver = pane;
    std::shared_ptr<PhotoCatalog> target = owner;
    const int written = catalogGeneration;
    ++pendingWrites;
    publishLoading();
    writer->start([this, receiver, target, written, edit, done]() {
        PhotoCatalog& into = *target;
        const std::string error = into.runQueuedWrite([&into, &edit]() { return edit(into); });
        auto report = [this, error, done, written]() {
            const bool current = written == catalogGeneration;
            if (!succeeded(error)) {
                if (current) {
                    reloadTimer->start(kReloadDebounceMs);
                }
            } else if (done && current) {
                // Before the count drops, so work waiting in whenWritten() also waits for any
                // edit done() queues.
                done();
            }
            --pendingWrites;
            publishLoading();
            if (pendingWrites == 0 && !afterWrites.empty()) {
                std::vector<std::function<void()>> ready;
                ready.swap(afterWrites);
                for (const std::function<void()>& next : ready) {
                    next();
                }
            }
        };
        QMetaObject::invokeMethod(receiver, report, Qt::QueuedConnection);
    });
}

void
PhotoMetadataPane::Implementation::commitPending()
{
    if (title->isModified()) {
        commitTitle();
    }
    if (captionDirty) {
        commitCaption();
    }
}

void
PhotoMetadataPane::Implementation::commitTitle()
{
    if (updating || !title->isModified()) {
        return;
    }
    title->setModified(false);
    if (!editable() || images.empty()) {
        return;
    }
    const std::vector<std::int64_t> ids = images;
    const std::string text = title->text().trimmed().toStdString();
    title->setPlaceholderText(QString());
    write([ids, text](PhotoCatalog& target) { return target.setTitle(ids, text); }, nullptr);
}

void
PhotoMetadataPane::Implementation::commitCaption()
{
    captionTimer->stop();
    publishLoading();
    if (updating || !captionDirty) {
        return;
    }
    captionDirty = false;
    if (!editable() || images.empty()) {
        return;
    }
    const std::vector<std::int64_t> ids = images;
    const std::string text = caption->toPlainText().toStdString();
    caption->setPlaceholderText(QString());
    write([ids, text](PhotoCatalog& target) { return target.setCaption(ids, text); }, nullptr);
}

void
PhotoMetadataPane::Implementation::commitChoice(QComboBox* combo, int index)
{
    const QVariant value = combo->itemData(index);
    if (updating || !value.isValid() || !editable()) {
        return;
    }
    const int v = value.toInt();
    std::string error;
    if (combo == rating) {
        error = catalog->setRating(imageIds, takeIds, v);
    } else if (combo == pick) {
        error = catalog->setPick(imageIds, takeIds, v == 2 ? -1 : v);
    } else {
        error = catalog->setLabel(imageIds, takeIds, static_cast<PhotoColorLabel>(v));
    }
    if (succeeded(error)) {
        showChoice(combo, Common<int> { true, false, v });
        publishChoices();
    } else {
        reloadTimer->start(kReloadDebounceMs);
    }
}

void
PhotoMetadataPane::Implementation::addFromEntry()
{
    if (!editable() || images.empty()) {
        return;
    }
    std::vector<std::string> paths;
    for (const QString& part : entry->text().split(QLatin1Char(','))) {
        const QString path = part.trimmed();
        if (!path.isEmpty()) {
            paths.push_back(path.toStdString());
        }
    }
    if (paths.empty()) {
        return;
    }
    const std::vector<std::int64_t> imagesNow = imageIds;
    const std::vector<std::int64_t> takesNow = takeIds;
    const QString submitted = entry->text();
    write([imagesNow, takesNow, paths](PhotoCatalog& target) { return target.addKeywords(imagesNow, takesNow, paths); },
          [this, submitted]() {
              if (entry->text() == submitted) {
                  entry->clear();
              }
          });
}

void
PhotoMetadataPane::Implementation::toggleKeyword(const QString& path, bool checked)
{
    if (refuseWhileLocked()) {
        return;
    }
    if (!editable() || images.empty()) {
        reloadTimer->start(kReloadDebounceMs);
        return;
    }
    const std::vector<std::int64_t> imagesNow = imageIds;
    const std::vector<std::int64_t> takesNow = takeIds;
    const std::vector<std::string> paths { path.toStdString() };
    write([imagesNow, takesNow, paths, checked](PhotoCatalog& target) {
        return checked ? target.addKeywords(imagesNow, takesNow, paths) : target.removeKeywords(imagesNow, takesNow, paths);
    },
          nullptr);
}

void
PhotoMetadataPane::Implementation::moveKeyword(const QString& path, const QString& parentPath)
{
    if (!catalog || refuseWhileLocked()) {
        return;
    }
    const std::string from = path.toStdString();
    const std::string to = parentPath.toStdString();
    write([from, to](PhotoCatalog& target) { return target.moveKeyword(from, to); }, nullptr);
}

void
PhotoMetadataPane::Implementation::confirmDelete(const QString& path, int used)
{
    if (used > 0) {
        const QMessageBox::StandardButton answer = QMessageBox::question(
            pane, tr("Delete Keyword"),
            tr("%1 and the keywords inside it are on %n image(s). Delete them and remove them from those images?", nullptr, used).arg(path),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes) {
            return;
        }
    }
    const std::string doomed = path.toStdString();
    write([doomed](PhotoCatalog& target) { return target.deleteKeyword(doomed); }, nullptr);
}

void
PhotoMetadataPane::Implementation::showTreeMenu(const QPoint& pos)
{
    if (!catalog || refuseWhileLocked()) {
        return;
    }
    const QString path = tree->pathAt(pos);
    QMenu menu(tree);
    menu.setObjectName(QStringLiteral("photoKeywordTreeMenu"));
    menu.addAction(path.isEmpty() ? tr("New Keyword...") : tr("New Keyword Inside..."), pane, [this, path]() {
        bool ok = false;
        const QString name = QInputDialog::getText(pane, tr("New Keyword"), tr("Name (\"|\" separates levels):"), QLineEdit::Normal, QString(), &ok).trimmed();
        if (ok && !name.isEmpty()) {
            const std::string created = (path.isEmpty() ? name : path + QLatin1Char('|') + name).toStdString();
            write([created](PhotoCatalog& target) { return target.createKeyword(created); }, nullptr);
        }
    });
    if (!path.isEmpty()) {
        const QString name = path.mid(path.lastIndexOf(QLatin1Char('|')) + 1);
        menu.addAction(tr("Rename..."), pane, [this, path, name]() {
            bool ok = false;
            const QString next = QInputDialog::getText(pane, tr("Rename Keyword"), tr("New name for %1:").arg(path), QLineEdit::Normal, name, &ok).trimmed();
            if (ok && !next.isEmpty() && next != name) {
                const std::string from = path.toStdString();
                const std::string to = next.toStdString();
                write([from, to](PhotoCatalog& target) { return target.renameKeyword(from, to); }, nullptr);
            }
        });
        menu.addAction(tr("Merge Into..."), pane, [this, path]() {
            QStringList targets;
            for (const QString& other : tree->paths()) {
                if (other != path && !other.startsWith(path + QLatin1Char('|'))) {
                    targets << other;
                }
            }
            if (targets.isEmpty()) {
                return;
            }
            bool ok = false;
            const QString into = QInputDialog::getItem(pane, tr("Merge Keyword"),
                                                       tr("Merge %1 into the keyword below; its images and children move there:").arg(path),
                                                       targets, 0, false, &ok);
            if (ok && !into.isEmpty()) {
                const std::string from = path.toStdString();
                const std::string to = into.toStdString();
                write([from, to](PhotoCatalog& target) { return target.mergeKeyword(from, to); }, nullptr);
            }
        });
        if (!pathParent(path).isEmpty()) {
            menu.addAction(tr("Move to Top Level"), pane, [this, path]() { moveKeyword(path, QString()); });
        }
        menu.addSeparator();
        menu.addAction(tr("Delete"), pane, [this, path]() {
            // Counted in the queue, so keywords still being added are part of the count.
            std::shared_ptr<int> used = std::make_shared<int>(0);
            const std::string counted = path.toStdString();
            write([counted, used](PhotoCatalog& target) { return target.imageCountUnderKeyword(counted, used.get()); },
                  [this, path, used]() { confirmDelete(path, *used); });
        });
    }
    menu.exec(tree->viewport()->mapToGlobal(pos));
}

NATRON_NAMESPACE_EXIT
