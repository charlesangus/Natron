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

#include "PhotoFilterBar.h"

#include <algorithm>
#include <map>

#include <QtCore/QRegularExpression>
#include <QtCore/QSignalBlocker>
#include <QtCore/QTimer>
#include <QtGui/QFont>
#include <QtGui/QIcon>
#include <QtGui/QPainter>
#include <QtGui/QPen>
#include <QtGui/QPixmap>
#include <QtGui/QRegularExpressionValidator>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QSpinBox>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QTreeWidgetItemIterator>
#include <QtWidgets/QVBoxLayout>
#include <QtWidgets/QWidgetAction>

#include "Gui/PhotoLibraryTileDelegate.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kLabelButtonCount = static_cast<int>(PhotoColorLabel::ePurple) + 1;
constexpr int kValueRole = Qt::UserRole + 1;

const char* const kLabelNames[kLabelButtonCount] = { "None", "Red", "Yellow", "Green", "Blue", "Purple" };

QString
fromStd(const std::string& s)
{
    return QString::fromStdString(s);
}

QString
keywordDisplay(const std::string& path)
{
    return fromStd(path).split(QLatin1Char('|'), Qt::SkipEmptyParts).join(QStringLiteral(" > "));
}

QIcon
labelIcon(int label)
{
    QPixmap pixmap(14, 14);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor colour = PhotoLibraryTileDelegate::labelColor(label);
    if (colour.isValid()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(colour);
    } else {
        painter.setPen(QPen(QColor(170, 170, 170), 1.5));
        painter.setBrush(Qt::NoBrush);
    }
    painter.drawRoundedRect(QRectF(1.5, 1.5, 11, 11), 2, 2);
    return QIcon(pixmap);
}

QComboBox*
flagCombo(QWidget* parent, const QString& objectName, const QString& toolTip)
{
    QComboBox* combo = new QComboBox(parent);
    combo->setObjectName(objectName);
    combo->addItem(QObject::tr("Any"), static_cast<int>(PhotoFilter::Flag::eAny));
    combo->addItem(QObject::tr("Yes"), static_cast<int>(PhotoFilter::Flag::eYes));
    combo->addItem(QObject::tr("No"), static_cast<int>(PhotoFilter::Flag::eNo));
    combo->setToolTip(toolTip);
    return combo;
}

PhotoFilter::Flag
flagOf(const QComboBox* combo)
{
    return static_cast<PhotoFilter::Flag>(combo->currentData().toInt());
}

void
setFlag(QComboBox* combo, PhotoFilter::Flag flag)
{
    combo->setCurrentIndex(std::max(0, combo->findData(static_cast<int>(flag))));
}

QString
pickerText(const std::vector<std::string>& selected, const QString& several, bool keyword)
{
    if (selected.empty()) {
        return QObject::tr("Any");
    }
    if (selected.size() == 1) {
        return keyword ? keywordDisplay(selected.front()) : fromStd(selected.front());
    }
    return several.arg(selected.size());
}

int
criteriaCount(const PhotoFilter& f)
{
    int n = 0;
    n += f.ratingOp != PhotoFilter::RatingOp::eAny;
    n += f.picked || f.rejected || f.unflagged;
    n += !f.labels.empty();
    n += !f.keywords.empty();
    n += !f.cameras.empty();
    n += !f.lenses.empty();
    n += !f.captureFrom.empty() || !f.captureTo.empty();
    n += f.missing != PhotoFilter::Flag::eAny;
    n += f.sidecarNewer != PhotoFilter::Flag::eAny;
    n += f.hasTakes != PhotoFilter::Flag::eAny;
    n += !QString::fromStdString(f.text).trimmed().isEmpty();
    return n;
}

} // namespace

struct PhotoFilterBar::Implementation {
    PhotoFilterBar* bar;

    QToolButton* toggle = nullptr;
    QLineEdit* text = nullptr;
    QLabel* summary = nullptr;
    QPushButton* clear = nullptr;
    QPushButton* save = nullptr;
    QLabel* warning = nullptr;
    QWidget* body = nullptr;

    QComboBox* ratingOp = nullptr;
    QSpinBox* rating = nullptr;
    QCheckBox* picked = nullptr;
    QCheckBox* rejected = nullptr;
    QCheckBox* unflagged = nullptr;
    QToolButton* labels[kLabelButtonCount] = {};
    QCheckBox* matchTakes = nullptr;

    QToolButton* keywordButton = nullptr;
    QTreeWidget* keywordTree = nullptr;
    QComboBox* keywordMatch = nullptr;
    QCheckBox* childKeywords = nullptr;
    QToolButton* cameraButton = nullptr;
    QListWidget* cameraList = nullptr;
    QToolButton* lensButton = nullptr;
    QListWidget* lensList = nullptr;

    QLineEdit* captureFrom = nullptr;
    QLineEdit* captureTo = nullptr;
    QComboBox* missing = nullptr;
    QComboBox* sidecarNewer = nullptr;
    QComboBox* hasTakes = nullptr;

    QTimer* typingTimer = nullptr;

    std::vector<std::string> keywords;
    std::vector<std::string> cameras;
    std::vector<std::string> lenses;
    std::vector<std::string> cameraChoices;
    std::vector<std::string> lensChoices;
    std::vector<PhotoCatalog::KeywordRow> keywordChoices;

    PhotoFilter lastEmitted;
    int updating = 0;

    explicit Implementation(PhotoFilterBar* b)
        : bar(b)
    {
    }

    void build();
    QToolButton* makePicker(const QString& objectName, QWidget* list);
    void changed(bool typing);
    void flush();
    void rebuildLists();
    void fillList(QListWidget* list, const std::vector<std::string>& choices, const std::vector<std::string>& selected);
    static std::vector<std::string> checkedValues(const QListWidget* list);
    std::vector<std::string> checkedKeywords() const;
    void updatePickerText();
    void updateSummary(const PhotoFilter& f);
};

QToolButton*
PhotoFilterBar::Implementation::makePicker(const QString& objectName, QWidget* list)
{
    QToolButton* button = new QToolButton(bar);
    button->setObjectName(objectName);
    button->setPopupMode(QToolButton::InstantPopup);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setMinimumWidth(110);
    button->setMaximumWidth(180);
    QMenu* menu = new QMenu(button);
    menu->setObjectName(objectName + QStringLiteral("Menu"));
    QWidgetAction* action = new QWidgetAction(menu);
    list->setMinimumSize(280, 240);
    action->setDefaultWidget(list);
    menu->addAction(action);
    button->setMenu(menu);
    QObject::connect(menu, &QMenu::aboutToShow, bar, [this]() { Q_EMIT bar->choicesWanted(); });
    return button;
}

void
PhotoFilterBar::Implementation::build()
{
    QVBoxLayout* outer = new QVBoxLayout(bar);
    outer->setContentsMargins(4, 2, 4, 2);
    outer->setSpacing(2);

    QHBoxLayout* header = new QHBoxLayout();
    header->setSpacing(6);
    toggle = new QToolButton(bar);
    toggle->setObjectName(QStringLiteral("photoFilterToggle"));
    toggle->setText(tr("Filters"));
    toggle->setCheckable(true);
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle->setArrowType(Qt::RightArrow);
    toggle->setAutoRaise(true);
    toggle->setToolTip(tr("Show or hide the filter controls"));
    text = new QLineEdit(bar);
    text->setObjectName(QStringLiteral("photoFilterText"));
    text->setClearButtonEnabled(true);
    text->setPlaceholderText(tr("Search file names, titles, captions and keywords"));
    text->setToolTip(tr("Every word must appear in the file name, title, caption or a keyword of the image."));
    text->setMinimumWidth(220);
    text->setMaximumWidth(480);
    summary = new QLabel(bar);
    summary->setObjectName(QStringLiteral("photoFilterSummary"));
    clear = new QPushButton(tr("Clear"), bar);
    clear->setObjectName(QStringLiteral("photoFilterClear"));
    clear->setToolTip(tr("Remove every filter"));
    save = new QPushButton(tr("Save as Smart Collection..."), bar);
    save->setObjectName(QStringLiteral("photoFilterSaveSmart"));
    save->setToolTip(tr("Saves the current filter as a smart collection, which lists the images matching it whenever it is shown."));
    header->addWidget(toggle);
    header->addWidget(text, 1);
    header->addWidget(summary);
    header->addStretch();
    header->addWidget(clear);
    header->addWidget(save);
    outer->addLayout(header);

    warning = new QLabel(bar);
    warning->setObjectName(QStringLiteral("photoFilterWarning"));
    warning->setStyleSheet(QStringLiteral("color: rgb(240, 170, 60);"));
    warning->setWordWrap(true);
    warning->setVisible(false);
    outer->addWidget(warning);

    body = new QWidget(bar);
    body->setObjectName(QStringLiteral("photoFilterBody"));
    QVBoxLayout* rows = new QVBoxLayout(body);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(2);
    outer->addWidget(body);

    // Four short rows rather than two long ones keep the bar inside a Library docked beside
    // the node graph on a 1920x1080 screen.
    auto newRow = [rows]() {
        QHBoxLayout* row = new QHBoxLayout();
        row->setSpacing(6);
        rows->addLayout(row);
        return row;
    };
    auto caption = [this](const QString& text) { return new QLabel(text, body); };

    QHBoxLayout* first = newRow();
    first->addWidget(caption(tr("Rating")));
    ratingOp = new QComboBox(body);
    ratingOp->setObjectName(QStringLiteral("photoFilterRatingOp"));
    ratingOp->addItem(tr("Any"), static_cast<int>(PhotoFilter::RatingOp::eAny));
    ratingOp->addItem(QString::fromUtf8("\u2265"), static_cast<int>(PhotoFilter::RatingOp::eAtLeast));
    ratingOp->addItem(QStringLiteral("="), static_cast<int>(PhotoFilter::RatingOp::eExactly));
    ratingOp->addItem(QString::fromUtf8("\u2264"), static_cast<int>(PhotoFilter::RatingOp::eAtMost));
    ratingOp->setToolTip(tr("Compare the star rating: at least, exactly or at most"));
    rating = new QSpinBox(body);
    rating->setObjectName(QStringLiteral("photoFilterRating"));
    rating->setRange(0, 5);
    rating->setSuffix(tr(" stars"));
    rating->setEnabled(false);
    first->addWidget(ratingOp);
    first->addWidget(rating);
    first->addSpacing(12);
    picked = new QCheckBox(tr("Picked"), body);
    picked->setObjectName(QStringLiteral("photoFilterPicked"));
    rejected = new QCheckBox(tr("Rejected"), body);
    rejected->setObjectName(QStringLiteral("photoFilterRejected"));
    unflagged = new QCheckBox(tr("Unflagged"), body);
    unflagged->setObjectName(QStringLiteral("photoFilterUnflagged"));
    for (QCheckBox* box : { picked, rejected, unflagged }) {
        box->setToolTip(tr("Accept images with this pick state; none checked accepts every state"));
        first->addWidget(box);
    }
    first->addSpacing(12);
    matchTakes = new QCheckBox(tr("Match Takes"), body);
    matchTakes->setObjectName(QStringLiteral("photoFilterMatchTakes"));
    matchTakes->setToolTip(tr("Rating, pick and label also accept an image one of whose takes satisfies all three"));
    first->addWidget(matchTakes);
    first->addStretch();

    QHBoxLayout* second = newRow();
    second->addWidget(caption(tr("Label")));
    for (int i = 0; i < kLabelButtonCount; ++i) {
        QToolButton* button = new QToolButton(body);
        button->setObjectName(QStringLiteral("photoFilterLabel") + QLatin1String(kLabelNames[i]));
        button->setCheckable(true);
        button->setAutoRaise(true);
        button->setIcon(labelIcon(i));
        button->setToolTip(i == 0 ? tr("No colour label") : tr("%1 label").arg(tr(kLabelNames[i])));
        labels[i] = button;
        second->addWidget(button);
    }
    second->addSpacing(12);
    missing = flagCombo(body, QStringLiteral("photoFilterMissing"), tr("Whether the image's file is missing from disk"));
    sidecarNewer = flagCombo(body, QStringLiteral("photoFilterSidecarNewer"), tr("Whether the image's sidecar changed since the catalog read it"));
    hasTakes = flagCombo(body, QStringLiteral("photoFilterHasTakes"), tr("Whether the image has takes"));
    second->addWidget(caption(tr("Missing")));
    second->addWidget(missing);
    second->addWidget(caption(tr("Sidecar Newer")));
    second->addWidget(sidecarNewer);
    second->addWidget(caption(tr("Has Takes")));
    second->addWidget(hasTakes);
    second->addStretch();

    QHBoxLayout* third = newRow();
    third->addWidget(caption(tr("Keywords")));
    keywordTree = new QTreeWidget(bar);
    keywordTree->setObjectName(QStringLiteral("photoFilterKeywordTree"));
    keywordTree->setHeaderHidden(true);
    keywordButton = makePicker(QStringLiteral("photoFilterKeywords"), keywordTree);
    keywordButton->setToolTip(tr("Keywords the images must hold"));
    keywordMatch = new QComboBox(body);
    keywordMatch->setObjectName(QStringLiteral("photoFilterKeywordMatch"));
    keywordMatch->addItem(tr("Any of Them"), static_cast<int>(PhotoFilter::KeywordMatch::eAny));
    keywordMatch->addItem(tr("All of Them"), static_cast<int>(PhotoFilter::KeywordMatch::eAll));
    childKeywords = new QCheckBox(tr("Child Keywords"), body);
    childKeywords->setObjectName(QStringLiteral("photoFilterChildKeywords"));
    childKeywords->setChecked(true);
    childKeywords->setToolTip(tr("A keyword also matches images holding a keyword below it"));
    third->addWidget(keywordButton);
    third->addWidget(keywordMatch);
    third->addWidget(childKeywords);
    third->addSpacing(12);
    third->addWidget(caption(tr("Camera")));
    cameraList = new QListWidget(bar);
    cameraList->setObjectName(QStringLiteral("photoFilterCameraList"));
    cameraButton = makePicker(QStringLiteral("photoFilterCameras"), cameraList);
    cameraButton->setToolTip(tr("Accept images taken with any of the checked cameras"));
    third->addWidget(cameraButton);
    third->addStretch();

    QHBoxLayout* fourth = newRow();
    fourth->addWidget(caption(tr("Lens")));
    lensList = new QListWidget(bar);
    lensList->setObjectName(QStringLiteral("photoFilterLensList"));
    lensButton = makePicker(QStringLiteral("photoFilterLenses"), lensList);
    lensButton->setToolTip(tr("Accept images taken with any of the checked lenses"));
    fourth->addWidget(lensButton);
    fourth->addSpacing(12);
    const QRegularExpression datePrefix(QStringLiteral("\\d{4}(-\\d{2}(-\\d{2}(T\\d{2}(:\\d{2}(:\\d{2})?)?)?)?)?"));
    fourth->addWidget(caption(tr("Captured")));
    captureFrom = new QLineEdit(body);
    captureFrom->setObjectName(QStringLiteral("photoFilterCaptureFrom"));
    captureFrom->setPlaceholderText(tr("From YYYY-MM-DD"));
    captureTo = new QLineEdit(body);
    captureTo->setObjectName(QStringLiteral("photoFilterCaptureTo"));
    captureTo->setPlaceholderText(tr("To YYYY-MM-DD"));
    for (QLineEdit* edit : { captureFrom, captureTo }) {
        edit->setValidator(new QRegularExpressionValidator(datePrefix, edit));
        edit->setMaximumWidth(140);
        edit->setClearButtonEnabled(true);
        edit->setToolTip(tr("Inclusive; a year, a month or a day (2024, 2024-03, 2024-03-05). Images with no capture time fail any bound."));
    }
    fourth->addWidget(captureFrom);
    fourth->addWidget(caption(tr("to")));
    fourth->addWidget(captureTo);
    fourth->addStretch();

    typingTimer = new QTimer(bar);
    typingTimer->setSingleShot(true);
    typingTimer->setInterval(kTypingDelayMs);
    QObject::connect(typingTimer, &QTimer::timeout, bar, [this]() { flush(); });

    QObject::connect(toggle, &QToolButton::toggled, bar, [this](bool on) {
        toggle->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
        body->setVisible(on);
        Q_EMIT bar->expandedChanged(on);
    });
    QObject::connect(clear, &QPushButton::clicked, bar, [this]() { bar->setFilter(PhotoFilter()); });
    QObject::connect(save, &QPushButton::clicked, bar, [this]() {
        flush();
        Q_EMIT bar->saveAsSmartCollectionRequested();
    });

    QObject::connect(text, &QLineEdit::textChanged, bar, [this]() { changed(true); });
    QObject::connect(text, &QLineEdit::returnPressed, bar, [this]() { flush(); });
    for (QLineEdit* edit : { captureFrom, captureTo }) {
        QObject::connect(edit, &QLineEdit::textChanged, bar, [this]() { changed(true); });
        QObject::connect(edit, &QLineEdit::editingFinished, bar, [this]() { flush(); });
    }
    QObject::connect(ratingOp, QOverload<int>::of(&QComboBox::currentIndexChanged), bar, [this]() {
        rating->setEnabled(ratingOp->currentIndex() != 0);
        changed(false);
    });
    QObject::connect(rating, QOverload<int>::of(&QSpinBox::valueChanged), bar, [this]() { changed(false); });
    for (QCheckBox* box : { picked, rejected, unflagged, matchTakes, childKeywords }) {
        QObject::connect(box, &QCheckBox::toggled, bar, [this]() { changed(false); });
    }
    for (QToolButton* button : labels) {
        QObject::connect(button, &QToolButton::toggled, bar, [this]() { changed(false); });
    }
    for (QComboBox* combo : { keywordMatch, missing, sidecarNewer, hasTakes }) {
        QObject::connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), bar, [this]() { changed(false); });
    }
    QObject::connect(cameraList, &QListWidget::itemChanged, bar, [this]() {
        cameras = checkedValues(cameraList);
        updatePickerText();
        changed(false);
    });
    QObject::connect(lensList, &QListWidget::itemChanged, bar, [this]() {
        lenses = checkedValues(lensList);
        updatePickerText();
        changed(false);
    });
    QObject::connect(keywordTree, &QTreeWidget::itemChanged, bar, [this]() {
        keywords = checkedKeywords();
        updatePickerText();
        changed(false);
    });

    body->setVisible(false);
    rebuildLists();
    updatePickerText();
    updateSummary(PhotoFilter());
}

void
PhotoFilterBar::Implementation::changed(bool typing)
{
    if (updating) {
        return;
    }
    if (typing) {
        typingTimer->start();
    } else {
        flush();
    }
}

void
PhotoFilterBar::Implementation::flush()
{
    typingTimer->stop();
    const PhotoFilter f = bar->filter();
    updateSummary(f);
    if (f == lastEmitted) {
        return;
    }
    lastEmitted = f;
    Q_EMIT bar->filterChanged();
}

std::vector<std::string>
PhotoFilterBar::Implementation::checkedValues(const QListWidget* list)
{
    std::vector<std::string> values;
    for (int i = 0; i < list->count(); ++i) {
        const QListWidgetItem* item = list->item(i);
        if (item->checkState() == Qt::Checked) {
            values.push_back(item->data(kValueRole).toString().toStdString());
        }
    }
    return values;
}

std::vector<std::string>
PhotoFilterBar::Implementation::checkedKeywords() const
{
    std::vector<std::string> values;
    for (QTreeWidgetItemIterator it(keywordTree); *it; ++it) {
        if ((*it)->checkState(0) == Qt::Checked) {
            values.push_back((*it)->data(0, kValueRole).toString().toStdString());
        }
    }
    return values;
}

void
PhotoFilterBar::Implementation::fillList(QListWidget* list, const std::vector<std::string>& choices, const std::vector<std::string>& selected)
{
    QSignalBlocker blocker(list);
    list->clear();
    auto add = [list, &selected](const std::string& value, bool known) {
        QListWidgetItem* item = new QListWidgetItem(known ? fromStd(value) : tr("%1 (not in the catalog)").arg(fromStd(value)), list);
        item->setData(kValueRole, fromStd(value));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        const bool on = std::find(selected.begin(), selected.end(), value) != selected.end();
        item->setCheckState(on ? Qt::Checked : Qt::Unchecked);
        if (!known) {
            QFont font = item->font();
            font.setItalic(true);
            item->setFont(font);
        }
    };
    for (const std::string& value : choices) {
        add(value, true);
    }
    for (const std::string& value : selected) {
        if (std::find(choices.begin(), choices.end(), value) == choices.end()) {
            add(value, false);
        }
    }
}

void
PhotoFilterBar::Implementation::rebuildLists()
{
    fillList(cameraList, cameraChoices, cameras);
    fillList(lensList, lensChoices, lenses);

    QSignalBlocker blocker(keywordTree);
    keywordTree->clear();
    std::map<std::int64_t, QTreeWidgetItem*> byId;
    std::vector<std::string> known;
    for (const PhotoCatalog::KeywordRow& row : keywordChoices) {
        const auto parent = byId.find(row.parentId);
        QTreeWidgetItem* item = parent != byId.end() ? new QTreeWidgetItem(parent->second) : new QTreeWidgetItem(keywordTree);
        item->setText(0, fromStd(row.name));
        item->setToolTip(0, keywordDisplay(row.path));
        item->setData(0, kValueRole, fromStd(row.path));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        const bool on = std::find(keywords.begin(), keywords.end(), row.path) != keywords.end();
        item->setCheckState(0, on ? Qt::Checked : Qt::Unchecked);
        byId[row.id] = item;
        known.push_back(row.path);
    }
    for (const std::string& path : keywords) {
        if (std::find(known.begin(), known.end(), path) != known.end()) {
            continue;
        }
        QTreeWidgetItem* item = new QTreeWidgetItem(keywordTree);
        item->setText(0, tr("%1 (not in the catalog)").arg(keywordDisplay(path)));
        item->setData(0, kValueRole, fromStd(path));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        item->setCheckState(0, Qt::Checked);
        QFont font = item->font(0);
        font.setItalic(true);
        item->setFont(0, font);
    }
    keywordTree->expandAll();
}

void
PhotoFilterBar::Implementation::updatePickerText()
{
    keywordButton->setText(pickerText(keywords, tr("%1 keywords"), true));
    cameraButton->setText(pickerText(cameras, tr("%1 cameras"), false));
    lensButton->setText(pickerText(lenses, tr("%1 lenses"), false));
}

void
PhotoFilterBar::Implementation::updateSummary(const PhotoFilter& f)
{
    const int n = criteriaCount(f);
    summary->setText(n == 0 ? tr("No filters") : n == 1 ? tr("1 filter")
                                                        : tr("%1 filters").arg(n));
    clear->setEnabled(n > 0 || f.matchTakes || f.keywordMatch != PhotoFilter::KeywordMatch::eAny || !f.includeChildKeywords);
}

PhotoFilterBar::PhotoFilterBar(QWidget* parent)
    : QWidget(parent)
    , _imp(new Implementation(this))
{
    setObjectName(QStringLiteral("photoFilterBar"));
    _imp->build();
}

PhotoFilterBar::~PhotoFilterBar() = default;

PhotoFilter
PhotoFilterBar::filter() const
{
    const Implementation& d = *_imp;
    PhotoFilter f;
    f.ratingOp = static_cast<PhotoFilter::RatingOp>(d.ratingOp->currentData().toInt());
    f.rating = f.ratingOp == PhotoFilter::RatingOp::eAny ? 0 : d.rating->value();
    f.picked = d.picked->isChecked();
    f.rejected = d.rejected->isChecked();
    f.unflagged = d.unflagged->isChecked();
    for (int i = 0; i < kLabelButtonCount; ++i) {
        if (d.labels[i]->isChecked()) {
            f.labels.push_back(static_cast<PhotoColorLabel>(i));
        }
    }
    f.matchTakes = d.matchTakes->isChecked();
    f.keywords = d.keywords;
    f.keywordMatch = static_cast<PhotoFilter::KeywordMatch>(d.keywordMatch->currentData().toInt());
    f.includeChildKeywords = d.childKeywords->isChecked();
    f.cameras = d.cameras;
    f.lenses = d.lenses;
    f.captureFrom = d.captureFrom->hasAcceptableInput() ? d.captureFrom->text().toStdString() : std::string();
    f.captureTo = d.captureTo->hasAcceptableInput() ? d.captureTo->text().toStdString() : std::string();
    f.missing = flagOf(d.missing);
    f.sidecarNewer = flagOf(d.sidecarNewer);
    f.hasTakes = flagOf(d.hasTakes);
    f.text = d.text->text().trimmed().toStdString();
    return f;
}

void
PhotoFilterBar::setFilter(const PhotoFilter& f)
{
    Implementation& d = *_imp;
    ++d.updating;
    d.ratingOp->setCurrentIndex(std::max(0, d.ratingOp->findData(static_cast<int>(f.ratingOp))));
    d.rating->setValue(f.rating);
    d.rating->setEnabled(f.ratingOp != PhotoFilter::RatingOp::eAny);
    d.picked->setChecked(f.picked);
    d.rejected->setChecked(f.rejected);
    d.unflagged->setChecked(f.unflagged);
    for (int i = 0; i < kLabelButtonCount; ++i) {
        d.labels[i]->setChecked(std::find(f.labels.begin(), f.labels.end(), static_cast<PhotoColorLabel>(i)) != f.labels.end());
    }
    d.matchTakes->setChecked(f.matchTakes);
    d.keywords = f.keywords;
    d.keywordMatch->setCurrentIndex(std::max(0, d.keywordMatch->findData(static_cast<int>(f.keywordMatch))));
    d.childKeywords->setChecked(f.includeChildKeywords);
    d.cameras = f.cameras;
    d.lenses = f.lenses;
    d.captureFrom->setText(fromStd(f.captureFrom));
    d.captureTo->setText(fromStd(f.captureTo));
    setFlag(d.missing, f.missing);
    setFlag(d.sidecarNewer, f.sidecarNewer);
    setFlag(d.hasTakes, f.hasTakes);
    d.text->setText(fromStd(f.text));
    d.rebuildLists();
    d.updatePickerText();
    --d.updating;
    d.flush();
}

void
PhotoFilterBar::setChoices(const std::vector<std::string>& cameras, const std::vector<std::string>& lenses,
                           const std::vector<PhotoCatalog::KeywordRow>& keywords)
{
    _imp->cameraChoices = cameras;
    _imp->lensChoices = lenses;
    _imp->keywordChoices = keywords;
    _imp->rebuildLists();
}

bool
PhotoFilterBar::isExpanded() const
{
    return _imp->toggle->isChecked();
}

void
PhotoFilterBar::setExpanded(bool expanded)
{
    _imp->toggle->setChecked(expanded);
}

void
PhotoFilterBar::setWarning(const QString& text)
{
    _imp->warning->setText(text);
    _imp->warning->setVisible(!text.isEmpty());
}

NATRON_NAMESPACE_EXIT
