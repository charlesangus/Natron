/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-3.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Gui/RenderCataloguePanel.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <QtCore/QAbstractListModel>
#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QLocale>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QSettings>
#include <QtCore/QSignalBlocker>
#include <QtCore/QSortFilterProxyModel>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtGui/QAction>
#include <QtGui/QImage>
#include <QtGui/QKeyEvent>
#include <QtGui/QKeySequence>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>
#include <QtWidgets/QAbstractItemView>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QDoubleSpinBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QFrame>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListView>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QStyledItemDelegate>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QVBoxLayout>

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/Project.h"
#include "Engine/ProjectMerge.h"
#include "Engine/RenderCatalogue.h"
#include "Engine/RenderCatalogueAuto.h"
#include "Engine/RenderCatalogueCapture.h"
#include "Engine/RenderCatalogueJobs.h"
#include "Engine/RenderCatalogueState.h"
#include "Engine/RenderContext.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewerInstance.h"
#include "Gui/ActionShortcuts.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/MergePicks.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGraphUndoRedo.h"
#include "Gui/NodeGui.h"
#include "Gui/ProgressPanel.h"
#include "Gui/ProgressTaskInfo.h"
#include "Gui/SceneViewport.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerTab.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kSettingsExportDir = "RenderCatalogue/exportDirectory";
const int kMessageMs = 15000;
const int kTickMs = 500;
// A scene view that never presents, such as one without a GL context, must not leave a busy entry for ever.
const int kSceneSnapTimeoutMs = 30000;

const int kThumbW = 160;
const int kThumbH = 90;
const int kPad = 4;
const int kNameH = 18;
const int kInfoH = 14;
const int kItemW = kThumbW + 2 * kPad;
const int kItemH = kPad + kThumbH + 2 + kNameH + 2 * kInfoH + kPad;
const int kCollapsedW = 26;

enum EntryRoleEnum {
    eEntryRoleId = Qt::UserRole + 1,
    eEntryRoleStarred,
    eEntryRoleAuto,
    eEntryRoleLive,
    eEntryRoleIncomplete,
    eEntryRoleStatus,
    eEntryRoleProgress,
    eEntryRoleNotes,
    eEntryRoleThumbnail,
    eEntryRoleThumbnailState,
    eEntryRoleSide,
    eEntryRoleCardTime,
    eEntryRoleCardNote
};

enum ThumbnailStateEnum {
    eThumbnailStateNone = 0,
    eThumbnailStateReady,
    eThumbnailStateMissing
};

QString
str(const char* text)
{
    return QString::fromUtf8(text);
}

QString
fromStd(const std::string& text)
{
    return QString::fromStdString(text);
}

QToolButton*
makeToolButton(QWidget* parent,
               const char* objectName,
               const QString& text,
               bool checkable)
{
    QToolButton* button = new QToolButton(parent);
    button->setObjectName(str(objectName));
    button->setText(text);
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setCheckable(checkable);

    return button;
}

QAction*
makeAction(QObject* parent,
           const char* objectName,
           const QString& text)
{
    QAction* action = new QAction(text, parent);
    action->setObjectName(str(objectName));

    return action;
}

QString
statusId(CatalogueEntryStatusEnum status)
{
    switch (status) {
    case eCatalogueEntryStatusStopped:
        return str("stopped");
    case eCatalogueEntryStatusFailed:
        return str("failed");
    case eCatalogueEntryStatusComplete:
    default:
        return str("complete");
    }
}

std::string
defaultName(const NodePtr& node,
            double frame)
{
    return CatalogueEntry::defaultName(node->getLabel(), frame);
}

QString
createdText(const CatalogueEntry& entry)
{
    return (entry.createdAt > 0) ? QLocale().toString(QDateTime::fromMSecsSinceEpoch(entry.createdAt), QLocale::ShortFormat) : QString();
}

// The line of the notes a card has room for: the first one with any text.
QString
cardNote(const CatalogueEntry& entry)
{
    const QStringList lines = fromStd(entry.notes).split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty()) {
            return trimmed;
        }
    }

    return QString();
}

QString
tooltipFor(const CatalogueEntry& entry)
{
    QStringList lines;
    lines << fromStd(entry.name);
    if (entry.createdAt > 0) {
        lines << QCoreApplication::translate("RenderCataloguePanel", "Created: %1").arg(createdText(entry));
    }
    if (!entry.sourceNodeName.empty() || !entry.sourceNodeId.empty()) {
        lines << QCoreApplication::translate("RenderCataloguePanel", "Source: %1").arg(fromStd(entry.sourceNodeName.empty() ? entry.sourceNodeId : entry.sourceNodeName));
    }
    lines << QCoreApplication::translate("RenderCataloguePanel", "Frame: %1").arg(CatalogueEntry::frameLabel(entry.frame));
    lines << QCoreApplication::translate("RenderCataloguePanel", "View: %1").arg(entry.view);
    if (entry.renderMs > 0.) {
        lines << QCoreApplication::translate("RenderCataloguePanel", "Render time: %1 s").arg(entry.renderMs / 1000., 0, 'f', 2);
    }
    if ((entry.width > 0) && (entry.height > 0)) {
        QString resolution = QString::fromUtf8("%1 x %2").arg(entry.width).arg(entry.height);
        if (std::abs(entry.pixelAspectRatio - 1.) > 1e-6) {
            resolution += QString::fromUtf8(", pixel aspect %1").arg(entry.pixelAspectRatio);
        }
        lines << QCoreApplication::translate("RenderCataloguePanel", "Resolution: %1").arg(resolution);
    }
    if (!entry.layers.empty()) {
        QStringList layers;
        for (const std::string& layer : entry.layers) {
            layers << fromStd(layer);
        }
        lines << QCoreApplication::translate("RenderCataloguePanel", "Layers: %1").arg(layers.join(str(", ")));
    }
    if (entry.live) {
        lines << QCoreApplication::translate("RenderCataloguePanel", "Rendering: %1%").arg(int(std::floor(entry.progress * 100. + 0.5)));
    } else if (entry.status == eCatalogueEntryStatusStopped) {
        lines << QCoreApplication::translate("RenderCataloguePanel", "Stopped");
    } else if (entry.status == eCatalogueEntryStatusFailed) {
        lines << QCoreApplication::translate("RenderCataloguePanel", "Failed: %1").arg(fromStd(entry.statusMessage));
    }
    if (entry.incomplete) {
        lines << QCoreApplication::translate("RenderCataloguePanel", "Incomplete: taken before the render finished.");
    }
    if (entry.imageMissing) {
        lines << QCoreApplication::translate("RenderCataloguePanel", "The image file is missing.");
    }
    if (!entry.notes.empty()) {
        lines << QString() << fromStd(entry.notes);
    }

    return lines.join(QLatin1Char('\n'));
}

class CatalogueModel
    : public QAbstractListModel {
public:
    explicit CatalogueModel(QObject* parent)
        : QAbstractListModel(parent)
    {
    }

    std::function<bool(const std::string& id, const std::string& name)> renameEntry;

    void setCatalogue(const std::shared_ptr<RenderCatalogue>& catalogue)
    {
        if (catalogue != _catalogue) {
            _thumbs.clear();
        }
        beginResetModel();
        _catalogue = catalogue;
        _rows = catalogue ? catalogue->entries() : std::vector<CatalogueEntry>();
        endResetModel();
    }

    const std::shared_ptr<RenderCatalogue>& catalogue() const
    {
        return _catalogue;
    }

    const std::vector<CatalogueEntry>& rows() const
    {
        return _rows;
    }

    int rowOf(const std::string& id) const
    {
        for (std::size_t i = 0; i < _rows.size(); ++i) {
            if (_rows[i].id == id) {
                return (int)i;
            }
        }

        return -1;
    }

    const CatalogueEntry* entryAt(int row) const
    {
        return ((row >= 0) && (row < (int)_rows.size())) ? &_rows[(std::size_t)row] : nullptr;
    }

    void entryAdded(const std::string& id)
    {
        CatalogueEntry entry;
        if (!_catalogue || (rowOf(id) >= 0) || !_catalogue->find(id, &entry)) {
            return;
        }
        // The catalogue appends, so the strip runs oldest to newest.
        const int row = (int)_rows.size();
        beginInsertRows(QModelIndex(), row, row);
        _rows.push_back(entry);
        endInsertRows();
    }

    void entryRemoved(const std::string& id)
    {
        const int row = rowOf(id);
        if (row < 0) {
            return;
        }
        beginRemoveRows(QModelIndex(), row, row);
        _rows.erase(_rows.begin() + row);
        endRemoveRows();
        _thumbs.erase(id);
    }

    void entryChanged(const std::string& id)
    {
        CatalogueEntry entry;
        if (!_catalogue || !_catalogue->find(id, &entry)) {
            entryRemoved(id);

            return;
        }
        const int row = rowOf(id);
        if (row < 0) {
            entryAdded(id);

            return;
        }
        _rows[(std::size_t)row] = entry;
        const QModelIndex i = index(row, 0);
        Q_EMIT dataChanged(i, i);
    }

    void reload()
    {
        beginResetModel();
        _rows = _catalogue ? _catalogue->entries() : std::vector<CatalogueEntry>();
        endResetModel();
    }

    void setSides(const std::string& a,
                  const std::string& b)
    {
        _sideA = a;
        _sideB = b;
        if (!_rows.empty()) {
            Q_EMIT dataChanged(index(0, 0), index((int)_rows.size() - 1, 0));
        }
    }

    bool thumbnailLoaded(const std::string& id) const
    {
        std::map<std::string, Thumb>::const_iterator found = _thumbs.find(id);

        return (found != _thumbs.end()) && (found->second.state == eThumbnailStateReady);
    }

    int rowCount(const QModelIndex& parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : (int)_rows.size();
    }

    Qt::ItemFlags flags(const QModelIndex& index) const override
    {
        if (!index.isValid()) {
            return Qt::NoItemFlags;
        }

        return Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsEditable;
    }

    QVariant data(const QModelIndex& index,
                  int role) const override
    {
        const CatalogueEntry* entry = entryAt(index.row());
        if (!entry) {
            return QVariant();
        }
        switch (role) {
        case Qt::DisplayRole:
        case Qt::EditRole:
            return fromStd(entry->name);
        case Qt::ToolTipRole:
            return tooltipFor(*entry);
        case eEntryRoleId:
            return fromStd(entry->id);
        case eEntryRoleStarred:
            return entry->starred;
        case eEntryRoleAuto:
            return entry->autoSnap;
        case eEntryRoleLive:
            return entry->live;
        case eEntryRoleIncomplete:
            return entry->incomplete;
        case eEntryRoleStatus:
            return statusId(entry->status);
        case eEntryRoleProgress:
            return entry->progress;
        case eEntryRoleNotes:
            return fromStd(entry->notes);
        case eEntryRoleCardTime:
            return createdText(*entry);
        case eEntryRoleCardNote:
            return cardNote(*entry);
        case eEntryRoleThumbnail: {
            requestThumbnail(*entry);
            std::map<std::string, Thumb>::const_iterator found = _thumbs.find(entry->id);

            return (found != _thumbs.end()) ? QVariant(found->second.image) : QVariant(QImage());
        }
        case eEntryRoleThumbnailState: {
            std::map<std::string, Thumb>::const_iterator found = _thumbs.find(entry->id);

            return (found != _thumbs.end()) ? found->second.state : int(eThumbnailStateNone);
        }
        case eEntryRoleSide: {
            QString side;
            if (!_sideA.empty() && (entry->id == _sideA)) {
                side += QLatin1Char('A');
            }
            if (!_sideB.empty() && (entry->id == _sideB)) {
                side += QLatin1Char('B');
            }

            return side;
        }
        default:
            return QVariant();
        }
    }

    bool setData(const QModelIndex& index,
                 const QVariant& value,
                 int role) override
    {
        const CatalogueEntry* entry = entryAt(index.row());
        if (!entry || (role != Qt::EditRole) || !renameEntry) {
            return false;
        }
        const std::string name = value.toString().trimmed().toStdString();
        if (name.empty() || (name == entry->name)) {
            return false;
        }
        if (!renameEntry(entry->id, name)) {
            return false;
        }
        CatalogueEntry& row = _rows[(std::size_t)index.row()];
        row.name = name;
        row.autoSnap = false;
        Q_EMIT dataChanged(index, index);

        return true;
    }

private:
    struct Thumb {
        QString key;
        QString loadingKey;
        QImage image;
        int state = eThumbnailStateNone;
    };

    static QString thumbnailKey(const CatalogueEntry& entry)
    {
        return QString::fromUtf8("%1|%2|%3|%4x%5|%6|%7")
            .arg(fromStd(entry.thumbnailPath))
            .arg(entry.frame)
            .arg(int(entry.status))
            .arg(entry.width)
            .arg(entry.height)
            .arg(entry.live ? 1 : 0)
            .arg(int(std::floor(entry.progress * 1000.)));
    }

    // The previous image stays shown until the new one is decoded, so a live entry does not flicker.
    void requestThumbnail(const CatalogueEntry& entry) const
    {
        if (!_catalogue || entry.thumbnailPath.empty()) {
            return;
        }
        const QString key = thumbnailKey(entry);
        Thumb& thumb = _thumbs[entry.id];
        if ((thumb.key == key) || (thumb.loadingKey == key)) {
            return;
        }
        thumb.loadingKey = key;
        const CatalogueStoragePtr storage = _catalogue->storage();
        const std::string member = entry.thumbnailPath;
        const std::string id = entry.id;
        QPointer<QAbstractItemModel> guard(const_cast<CatalogueModel*>(this));
        QThreadPool::globalInstance()->start([guard, storage, member, id, key]() {
            QImage image;
            if (storage && storage->materialize(member, nullptr)) {
                image.load(storage->absolutePath(member));
            }
            QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, id, key, image]() {
                CatalogueModel* model = static_cast<CatalogueModel*>(guard.data());
                if (model) {
                    model->thumbnailDecoded(id, key, image);
                } }, Qt::QueuedConnection);
        });
    }

    void thumbnailDecoded(const std::string& id,
                          const QString& key,
                          const QImage& image)
    {
        std::map<std::string, Thumb>::iterator found = _thumbs.find(id);
        if ((found == _thumbs.end()) || (found->second.loadingKey != key)) {
            return;
        }
        Thumb& thumb = found->second;
        thumb.loadingKey.clear();
        thumb.key = key;
        if (!image.isNull()) {
            thumb.image = image;
            thumb.state = eThumbnailStateReady;
        } else if (thumb.image.isNull()) {
            thumb.state = eThumbnailStateMissing;
        }
        const int row = rowOf(id);
        if (row >= 0) {
            const QModelIndex i = index(row, 0);
            Q_EMIT dataChanged(i, i);
        }
    }

    std::shared_ptr<RenderCatalogue> _catalogue;
    std::vector<CatalogueEntry> _rows;
    mutable std::map<std::string, Thumb> _thumbs;
    std::string _sideA;
    std::string _sideB;
};

class CatalogueFilter
    : public QSortFilterProxyModel {
public:
    explicit CatalogueFilter(QObject* parent)
        : QSortFilterProxyModel(parent)
    {
    }

    void setStarredOnly(bool on)
    {
        _starredOnly = on;
        invalidateFilter();
    }

    void setNonAutoOnly(bool on)
    {
        _nonAutoOnly = on;
        invalidateFilter();
    }

    void setText(const QString& text)
    {
        _text = text.trimmed();
        invalidateFilter();
    }

protected:
    bool filterAcceptsRow(int sourceRow,
                          const QModelIndex& sourceParent) const override
    {
        const QModelIndex i = sourceModel()->index(sourceRow, 0, sourceParent);
        if (_starredOnly && !i.data(eEntryRoleStarred).toBool()) {
            return false;
        }
        if (_nonAutoOnly && i.data(eEntryRoleAuto).toBool()) {
            return false;
        }
        if (!_text.isEmpty()) {
            const bool inName = i.data(Qt::DisplayRole).toString().contains(_text, Qt::CaseInsensitive);
            const bool inNotes = i.data(eEntryRoleNotes).toString().contains(_text, Qt::CaseInsensitive);
            if (!inName && !inNotes) {
                return false;
            }
        }

        return true;
    }

private:
    bool _starredOnly = false;
    bool _nonAutoOnly = false;
    QString _text;
};

class CatalogueDelegate
    : public QStyledItemDelegate {
public:
    explicit CatalogueDelegate(QObject* parent)
        : QStyledItemDelegate(parent)
    {
    }

    std::function<bool(const QModelIndex&)> isCollapsed;
    std::function<void(const QModelIndex&)> toggleStar;

    static QRect thumbRect(const QRect& item,
                           bool collapsed)
    {
        return QRect(item.left() + kPad, item.top() + kPad, collapsed ? (item.width() - 2 * kPad) : kThumbW, kThumbH);
    }

    static QRect starRect(const QRect& item)
    {
        return QRect(item.left() + kPad, item.top() + kPad + kThumbH + 2, kNameH, kNameH);
    }

    static QRect nameRect(const QRect& item)
    {
        const QRect star = starRect(item);

        return QRect(star.right() + 3, star.top(), kThumbW - star.width() - 2, kNameH);
    }

    struct Badge {
        QString text;
        QColor colour;
        bool bottom;
    };

    // The badges a card paints over its thumbnail.
    static std::vector<Badge> badgesFor(const QModelIndex& index)
    {
        std::vector<Badge> badges;
        const bool live = index.data(eEntryRoleLive).toBool();
        const QString status = index.data(eEntryRoleStatus).toString();
        const QString side = index.data(eEntryRoleSide).toString();
        if (side.contains(QLatin1Char('A'))) {
            badges.push_back({ str("A"), QColor(60, 120, 200), false });
        }
        if (side.contains(QLatin1Char('B'))) {
            badges.push_back({ str("B"), QColor(200, 120, 40), false });
        }
        if (!live && (status == str("failed"))) {
            badges.push_back({ QCoreApplication::translate("RenderCataloguePanel", "Failed"), QColor(170, 50, 40), false });
        } else if (!live && (status == str("stopped"))) {
            badges.push_back({ QCoreApplication::translate("RenderCataloguePanel", "Stopped"), QColor(100, 100, 100), false });
        }
        if (live) {
            badges.push_back({ QCoreApplication::translate("RenderCataloguePanel", "Rendering"), QColor(180, 100, 20), true });
        } else if (index.data(eEntryRoleAuto).toBool()) {
            badges.push_back({ QCoreApplication::translate("RenderCataloguePanel", "auto"), QColor(70, 70, 70), true });
        }

        return badges;
    }

    // row 0 is the capture time, row 1 the note.
    static QRect infoRect(const QRect& item,
                          int row)
    {
        return QRect(item.left() + kPad, item.top() + kPad + kThumbH + 2 + kNameH + row * kInfoH, kThumbW, kInfoH);
    }

    QSize sizeHint(const QStyleOptionViewItem& /*option*/,
                   const QModelIndex& index) const override
    {
        return QSize((isCollapsed && isCollapsed(index)) ? kCollapsedW : kItemW, kItemH);
    }

    void paint(QPainter* painter,
               const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        const bool collapsed = isCollapsed && isCollapsed(index);
        const bool selected = option.state & QStyle::State_Selected;
        const bool hovered = option.state & QStyle::State_MouseOver;
        painter->save();
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter->setRenderHint(QPainter::Antialiasing, true);

        const QRect cell = option.rect.adjusted(1, 1, -1, -1);
        QColor background = selected ? option.palette.highlight().color() : (hovered ? QColor(72, 72, 72) : QColor(48, 48, 48));
        painter->fillRect(cell, background);

        const QRect thumb = thumbRect(option.rect, collapsed);
        painter->fillRect(thumb, QColor(18, 18, 18));
        const QImage image = index.data(eEntryRoleThumbnail).value<QImage>();
        const bool live = index.data(eEntryRoleLive).toBool();
        const QString status = index.data(eEntryRoleStatus).toString();
        QFont small = option.font;
        small.setPixelSize(10);

        if (!image.isNull()) {
            if (collapsed) {
                const int sliceW = std::max(1, std::min(image.width(), image.height() * thumb.width() / std::max(1, thumb.height())));
                painter->drawImage(thumb, image, QRect((image.width() - sliceW) / 2, 0, sliceW, image.height()));
            } else {
                QRect target(QPoint(0, 0), image.size().scaled(thumb.size(), Qt::KeepAspectRatio));
                target.moveCenter(thumb.center());
                painter->drawImage(target, image);
            }
        } else if (!collapsed) {
            QString placeholder;
            if (live) {
                placeholder = QCoreApplication::translate("RenderCataloguePanel", "Rendering...");
            } else if (status == str("failed")) {
                placeholder = QCoreApplication::translate("RenderCataloguePanel", "Failed");
            } else if (status == str("stopped")) {
                placeholder = QCoreApplication::translate("RenderCataloguePanel", "Stopped");
            } else if (index.data(eEntryRoleThumbnailState).toInt() == eThumbnailStateMissing) {
                placeholder = QCoreApplication::translate("RenderCataloguePanel", "No Image");
            }
            painter->setPen(QColor(140, 140, 140));
            painter->setFont(option.font);
            painter->drawText(thumb, Qt::AlignCenter, placeholder);
        }

        if (live) {
            const double progress = std::max(0., std::min(1., index.data(eEntryRoleProgress).toDouble()));
            painter->fillRect(QRect(thumb.left(), thumb.bottom() - 3, thumb.width(), 4), QColor(30, 30, 30));
            painter->fillRect(QRect(thumb.left(), thumb.bottom() - 3, int(thumb.width() * progress), 4), QColor(240, 160, 40));
        }

        if (!collapsed) {
            painter->setFont(small);
            int badgeX = thumb.left() + 2;
            const QFontMetrics metrics(small);
            auto badge = [&](const QString& text, const QColor& colour, bool bottom) {
                const int w = metrics.horizontalAdvance(text) + 6;
                const int h = metrics.height() + 2;
                const QRect r = bottom ? QRect(thumb.left() + 2, thumb.bottom() - h - 5, w, h) : QRect(badgeX, thumb.top() + 2, w, h);
                painter->fillRect(r, colour);
                painter->setPen(Qt::white);
                painter->drawText(r, Qt::AlignCenter, text);
                if (!bottom) {
                    badgeX += w + 2;
                }
            };
            for (const Badge& b : badgesFor(index)) {
                badge(b.text, b.colour, b.bottom);
            }
            const bool starred = index.data(eEntryRoleStarred).toBool();
            QFont starFont = option.font;
            starFont.setPixelSize(15);
            painter->setFont(starFont);
            painter->setPen(starred ? QColor(240, 200, 60) : QColor(200, 200, 200, 170));
            painter->drawText(starRect(option.rect), Qt::AlignCenter, QString(QChar(starred ? 0x2605 : 0x2606)));

            painter->setFont(option.font);
            const QColor text = selected ? option.palette.highlightedText().color() : option.palette.text().color();
            painter->setPen(text);
            const QRect name = nameRect(option.rect);
            painter->drawText(name, Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(option.font).elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight, name.width()));

            painter->setFont(small);
            QColor dim = text;
            dim.setAlpha(170);
            painter->setPen(dim);
            const QRect time = infoRect(option.rect, 0);
            painter->drawText(time, Qt::AlignLeft | Qt::AlignVCenter, metrics.elidedText(index.data(eEntryRoleCardTime).toString(), Qt::ElideRight, time.width()));
            QFont italic = small;
            italic.setItalic(true);
            painter->setFont(italic);
            const QRect note = infoRect(option.rect, 1);
            painter->drawText(note, Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(italic).elidedText(index.data(eEntryRoleCardNote).toString(), Qt::ElideRight, note.width()));
        }
        painter->restore();
    }

    bool editorEvent(QEvent* event,
                     QAbstractItemModel* model,
                     const QStyleOptionViewItem& option,
                     const QModelIndex& index) override
    {
        const QEvent::Type type = event->type();
        if ((type == QEvent::MouseButtonPress) || (type == QEvent::MouseButtonRelease) || (type == QEvent::MouseButtonDblClick)) {
            QMouseEvent* mouse = static_cast<QMouseEvent*>(event);
            const bool collapsed = isCollapsed && isCollapsed(index);
            if ((mouse->button() == Qt::LeftButton) && !collapsed && starRect(option.rect).contains(mouse->position().toPoint())) {
                if ((type == QEvent::MouseButtonRelease) && toggleStar) {
                    toggleStar(index);
                }

                return true;
            }
        }

        return QStyledItemDelegate::editorEvent(event, model, option, index);
    }

    QWidget* createEditor(QWidget* parent,
                          const QStyleOptionViewItem& /*option*/,
                          const QModelIndex& /*index*/) const override
    {
        QLineEdit* editor = new QLineEdit(parent);
        editor->setObjectName(str("renderCatalogueNameEditor"));

        return editor;
    }

    void setEditorData(QWidget* editor,
                       const QModelIndex& index) const override
    {
        QLineEdit* line = qobject_cast<QLineEdit*>(editor);
        if (line) {
            line->setText(index.data(Qt::EditRole).toString());
            line->selectAll();
        }
    }

    void setModelData(QWidget* editor,
                      QAbstractItemModel* model,
                      const QModelIndex& index) const override
    {
        QLineEdit* line = qobject_cast<QLineEdit*>(editor);
        if (line) {
            model->setData(index, line->text(), Qt::EditRole);
        }
    }

    void updateEditorGeometry(QWidget* editor,
                              const QStyleOptionViewItem& option,
                              const QModelIndex& /*index*/) const override
    {
        editor->setGeometry(nameRect(option.rect));
    }
};

// Saves on close, which a click outside or Escape brings.
class NotesPopup
    : public QFrame {
public:
    NotesPopup(QWidget* parent)
        : QFrame(parent, Qt::Popup)
    {
        setObjectName(str("renderCatalogueNotesPopup"));
        setFrameShape(QFrame::StyledPanel);
        QVBoxLayout* layout = new QVBoxLayout(this);
        layout->setContentsMargins(6, 6, 6, 6);
        title = new QLabel(this);
        layout->addWidget(title);
        edit = new QPlainTextEdit(this);
        edit->setObjectName(str("renderCatalogueNotesEdit"));
        edit->setMinimumSize(280, 120);
        layout->addWidget(edit);
    }

    std::function<void(const std::string& id, const std::string& notes)> save;
    std::string entryId;
    QLabel* title = nullptr;
    QPlainTextEdit* edit = nullptr;

protected:
    void hideEvent(QHideEvent* e) override
    {
        if (save && !entryId.empty()) {
            save(entryId, edit->toPlainText().toStdString());
        }
        entryId.clear();
        QFrame::hideEvent(e);
    }
};

struct SceneSnapState {
    enum PhaseEnum {
        ePhaseWaiting = 0,
        ePhaseWriting,
        ePhaseAbandoned
    };

    std::atomic<int> phase { ePhaseWaiting };
    std::atomic<bool> cancelled { false };
};

typedef std::shared_ptr<SceneSnapState> SceneSnapStatePtr;

} // anon namespace

struct RenderCataloguePanel::Implementation {
    RenderCataloguePanel* panel;
    Gui* gui;
    CatalogueModel* model = nullptr;
    CatalogueFilter* filter = nullptr;
    CatalogueDelegate* delegate = nullptr;
    QListView* view = nullptr;

    QToolButton* snapButton = nullptr;
    QToolButton* aButton = nullptr;
    QToolButton* bButton = nullptr;
    QToolButton* liveButton = nullptr;
    QToolButton* starredOnlyButton = nullptr;
    QToolButton* showNonAutoButton = nullptr;
    QToolButton* autoButton = nullptr;
    QToolButton* optionsButton = nullptr;
    QToolButton* catalogueRendersButton = nullptr;
    QLineEdit* filterEdit = nullptr;
    QLabel* pathLabel = nullptr;
    QLabel* statusLabel = nullptr;
    QLabel* messageLabel = nullptr;
    QWidget* confirmBar = nullptr;
    QLabel* confirmLabel = nullptr;
    QPushButton* confirmButton = nullptr;
    QPushButton* confirmCancelButton = nullptr;

    QFrame* optionsPopup = nullptr;
    QCheckBox* optionsAuto = nullptr;
    QDoubleSpinBox* optionsLimit = nullptr;
    QDoubleSpinBox* optionsWait = nullptr;
    NotesPopup* notesPopup = nullptr;

    QMenu* menu = nullptr;
    ActionWithShortcut* snapAction = nullptr;
    QAction* renameAction = nullptr;
    QAction* starAction = nullptr;
    QAction* notesAction = nullptr;
    QAction* goToFrameAction = nullptr;
    QAction* selectSourceAction = nullptr;
    QAction* exportAction = nullptr;
    QAction* stopRenderingAction = nullptr;
    QAction* cancelSnapAction = nullptr;
    QAction* deleteAction = nullptr;
    QAction* deleteUnstarredAction = nullptr;
    QAction* setAAction = nullptr;
    QAction* setBAction = nullptr;
    QAction* stopComparingAction = nullptr;
    QAction* showLiveInputAction = nullptr;
    QAction* restoreGraphAction = nullptr;
    std::string shownSides[2];

    QTimer publishTimer;
    QTimer messageTimer;
    QTimer tickTimer;

    std::unique_ptr<AutoSnapScheduler> scheduler;
    QPointer<Project> project;
    QPointer<ViewerTab> boundTab;
    QPointer<SceneViewport> boundViewport;
    QMetaObject::Connection staleConnection;
    QMetaObject::Connection sceneConnection;

    // The graph state of each entry this panel snapped, for skipping auto snaps of an unchanged graph.
    std::map<std::string, std::vector<std::byte>> snappedGraphs;
    std::set<std::string> imageSnaps;
    std::map<std::string, SceneSnapStatePtr> sceneSnaps;
    std::string selectWhenAdded;
    std::string hoveredId;
    std::vector<std::string> pendingUnstarred;
    int exportsRunning = 0;
    qulonglong exportsDone = 0;
    QString lastExport;
    QString snapReason;

    Implementation(RenderCataloguePanel* panel,
                   Gui* gui)
        : panel(panel)
        , gui(gui)
    {
    }

    std::shared_ptr<RenderCatalogueJobs> jobs() const
    {
        AppInstancePtr app = gui ? gui->getApp() : AppInstancePtr();

        return app ? RenderCatalogueJobs::forApp(app.get()) : std::shared_ptr<RenderCatalogueJobs>();
    }

    std::shared_ptr<RenderCatalogue> ensureCatalogue()
    {
        std::shared_ptr<RenderCatalogueJobs> j = jobs();
        AppInstancePtr app = gui ? gui->getApp() : AppInstancePtr();
        const ProjectPtr project = app ? app->getProject() : ProjectPtr();
        // Mid-load the project has no path yet; a catalogue made then would be a session one.
        const bool settling = project && (project->isLoadingProject() || project->isProjectClosing());
        std::shared_ptr<RenderCatalogue> catalogue = !j ? std::shared_ptr<RenderCatalogue>() : (settling ? j->currentCatalogue() : j->catalogue());
        if (catalogue != model->catalogue()) {
            bindCatalogue(catalogue);
        }

        return catalogue;
    }

    void bindCatalogue(const std::shared_ptr<RenderCatalogue>& catalogue)
    {
        const std::shared_ptr<RenderCatalogue> previous = model->catalogue();
        if (previous) {
            QObject::disconnect(previous.get(), nullptr, panel, nullptr);
        }
        snappedGraphs.clear();
        model->setCatalogue(catalogue);
        if (catalogue) {
            // The catalogue signals from whichever thread changed it.
            QObject::connect(catalogue.get(), &RenderCatalogue::entryAdded, panel, [this](const QString& id) { onEntryAdded(id.toStdString()); }, Qt::QueuedConnection);
            QObject::connect(catalogue.get(), &RenderCatalogue::entryRemoved, panel, [this](const QString& id) { onEntryRemoved(id.toStdString()); }, Qt::QueuedConnection);
            QObject::connect(catalogue.get(), &RenderCatalogue::entryChanged, panel, [this](const QString& id) { onEntryChanged(id.toStdString()); }, Qt::QueuedConnection);
            QObject::connect(catalogue.get(), &RenderCatalogue::entriesReset, panel, [this]() { model->reload(); publishState(); }, Qt::QueuedConnection);
            QObject::connect(catalogue.get(), &RenderCatalogue::autoOptionsChanged, panel, [this]() { syncAutoOptions(); }, Qt::QueuedConnection);
            QObject::connect(catalogue.get(), &RenderCatalogue::storageMoved, panel, [this]() {
                updatePathLabel();
                publishState(); }, Qt::QueuedConnection);
            QObject::connect(catalogue.get(), &RenderCatalogue::saveFailed, panel, [this](const QString& error) { showMessage(RenderCataloguePanel::tr("The catalogue could not be saved: %1").arg(error)); }, Qt::QueuedConnection);
        }
        syncAutoOptions();
        updatePathLabel();
        reportMissingImages();
        publishState();
    }

    void reportMissingImages()
    {
        const std::shared_ptr<RenderCatalogue> catalogue = model->catalogue();
        if (!catalogue) {
            return;
        }
        int missing = 0;
        for (const CatalogueEntry& e : catalogue->entries()) {
            missing += (!e.live && e.imageMissing) ? 1 : 0;
        }
        if (missing > 0) {
            showMessage(RenderCataloguePanel::tr("%n snapshot image(s) are missing from %1.", "", missing).arg(QDir::toNativeSeparators(catalogue->storage()->location())));
        }
    }

    static bool isComparable(const CatalogueEntry& e)
    {
        return !e.live && !e.imageMissing && !e.imagePath.empty() && ((e.status == eCatalogueEntryStatusComplete) || (e.status == eCatalogueEntryStatusStopped));
    }

    ViewerTab* viewerTab() const
    {
        if (!gui) {
            return nullptr;
        }
        ViewerTab* active = gui->getActiveViewer();
        if (active && active->getInternalNode()) {
            return active;
        }
        // No Viewer has been clicked yet, as in a session the user has not touched a viewer in.
        for (ViewerTab* tab : gui->getViewersByRecentFocus()) {
            if (tab && tab->getInternalNode()) {
                return tab;
            }
        }
        for (ViewerTab* tab : gui->getViewersList()) {
            if (tab && tab->getInternalNode()) {
                return tab;
            }
        }

        return nullptr;
    }

    ViewerTab* compareTab() const
    {
        return viewerTab();
    }

    // Two selected snapshots become A and B whichever button is pressed; one goes to side.
    void setSide(int side)
    {
        std::vector<std::string> ids;
        for (const CatalogueEntry& e : selectedEntries()) {
            if (isComparable(e)) {
                ids.push_back(e.id);
            }
        }
        if (ids.empty()) {
            showMessage(RenderCataloguePanel::tr("Select a finished snapshot to compare."));

            return;
        }
        ViewerTab* tab = compareTab();
        if (!tab) {
            showMessage(RenderCataloguePanel::tr("There is no active viewer to compare in."));

            return;
        }
        if (ids.size() >= 2) {
            tab->setSnapshotSides(ids[0], ids[1]);
        } else if (side == 0) {
            tab->setSnapshotSides(ids[0], std::string());
        } else {
            tab->setSnapshotSides(std::string(), ids[0]);
        }
        syncSides();
    }

    void viewEntry(ViewerTab* tab,
                   const std::string& id)
    {
        if (!tab) {
            showMessage(RenderCataloguePanel::tr("There is no active viewer to show the snapshot in."));

            return;
        }
        tab->setSnapshotSides(id, std::string());
        syncSides(tab);
    }

    // The entry 0 shows: the current selected one when it has an image, else the newest that does
    // among those the strip's filters leave showing.
    std::string entryToView() const
    {
        CatalogueEntry current;
        if (currentEntry(&current) && isComparable(current)) {
            return current.id;
        }
        const std::vector<CatalogueEntry>& rows = model->rows();
        for (int row = (int)rows.size() - 1; row >= 0; --row) {
            if (isComparable(rows[row]) && filter->mapFromSource(model->index(row, 0)).isValid()) {
                return rows[row].id;
            }
        }

        return std::string();
    }

    void showLiveInput()
    {
        ViewerTab* tab = compareTab();
        if (tab) {
            tab->showLiveInput(-1);
            syncSides();
        }
    }

    void toggleViewer(ViewerTab* tab)
    {
        if (!tab) {
            tab = compareTab();
        }
        ViewerInstance* viewer = tab ? tab->getInternalNode() : nullptr;
        if (!viewer) {
            showMessage(RenderCataloguePanel::tr("There is no active viewer to show the snapshot in."));

            return;
        }
        if (!viewer->getSideSnapshot(0).empty()) {
            tab->showLiveInput(0);
            syncSides(tab);

            return;
        }
        ensureCatalogue();
        const std::string id = entryToView();
        if (id.empty()) {
            showMessage(RenderCataloguePanel::tr("The catalogue has no snapshot to show."));

            return;
        }
        viewEntry(tab, id);
    }

    void stopComparing()
    {
        ViewerTab* tab = compareTab();
        if (tab) {
            tab->stopComparing();
        }
        syncSides();
    }

    // Badges the snapshots tab shows, the active viewer by default.
    void syncSides(ViewerTab* tab = nullptr)
    {
        if (!tab) {
            tab = compareTab();
        }
        ViewerInstance* viewer = tab ? tab->getInternalNode() : nullptr;
        const std::string a = viewer ? viewer->getSideSnapshot(0) : std::string();
        const std::string b = viewer ? viewer->getSideSnapshot(1) : std::string();
        if ((a == shownSides[0]) && (b == shownSides[1])) {
            return;
        }
        shownSides[0] = a;
        shownSides[1] = b;
        model->setSides(a, b);
        publishState();
    }

    void restoreGraph()
    {
        CatalogueEntry entry;
        AppInstancePtr app = gui ? gui->getApp() : AppInstancePtr();
        const std::shared_ptr<RenderCatalogue> catalogue = model->catalogue();
        NodeGraph* graph = gui ? gui->getNodeGraph() : nullptr;
        if (!currentEntry(&entry) || !app || !catalogue || !graph) {
            return;
        }
        const QString name = fromStd(entry.name);
        if (entry.live || entry.graphPath.empty()) {
            showMessage(RenderCataloguePanel::tr("%1 has no graph to restore.").arg(name));

            return;
        }
        std::vector<std::byte> bytes;
        std::string error;
        if (!RenderCatalogueState::readGraphState(*catalogue->storage(), entry.id, &bytes, &error)) {
            showMessage(RenderCataloguePanel::tr("The graph of %1 could not be read: %2").arg(name, fromStd(error)));

            return;
        }
        const ProjectPtr project = app->getProject();
        if (RenderCatalogueState::matchesGraphState(project, bytes)) {
            showMessage(RenderCataloguePanel::tr("The graph already matches %1.").arg(name));

            return;
        }
        ProjectMerge::ChangeSummary summary;
        if (!RenderCatalogueState::compareWithGraphState(project, bytes, &summary, &error)) {
            showMessage(RenderCataloguePanel::tr("The graph could not be compared with %1: %2").arg(name, fromStd(error)));

            return;
        }
        gui->setGraphComparison(summary, name, takeAllFrom(entry.id, name));
        showMessage(RenderCataloguePanel::tr("The node graph shows how it differs from %1: restore, revert or remove changes one by one, or Take All.").arg(name));
    }

    /**
     * @brief The merge bar's Take All for a comparison with the graph of entry id: the state is read
     * again when it runs, since the catalogue may have been reloaded since the comparison was made.
     **/
    Gui::ComparisonTakeAll takeAllFrom(const std::string& id,
                                       const QString& name)
    {
        const std::weak_ptr<RenderCatalogue> weakCatalogue = model->catalogue();
        Gui* const owner = gui;

        return [weakCatalogue, owner, id, name](QString* error) {
            const std::shared_ptr<RenderCatalogue> catalogue = weakCatalogue.lock();
            AppInstancePtr app = owner->getApp();
            NodeGraph* graph = owner->getNodeGraph();
            QString unused;
            QString* message = error ? error : &unused;
            if (!catalogue || !app || !graph) {
                *message = RenderCataloguePanel::tr("The catalogue holding %1 is gone.").arg(name);

                return false;
            }
            std::vector<std::byte> bytes;
            std::string failure;
            std::vector<Serialization::GraphOp> ops;
            if (!RenderCatalogueState::readGraphState(*catalogue->storage(), id, &bytes, &failure) || !RenderCatalogueState::restoreOperations(app->getProject(), bytes, &ops, &failure)) {
                *message = RenderCataloguePanel::tr("The graph could not be restored to %1: %2").arg(name, fromStd(failure));

                return false;
            }
            if (ops.empty()) {
                *message = RenderCataloguePanel::tr("The graph already matches %1.").arg(name);

                return false;
            }
            if (!MergePicks::takeAll(graph, ops, RenderCataloguePanel::tr("Restore Graph to %1").arg(name), message)) {
                return false;
            }
            graph->clearSelection();
            app->triggerAutoSave();
            app->renderAllViewers(true);

            return true;
        };
    }

    void onEntryAdded(const std::string& id)
    {
        model->entryAdded(id);
        if (!selectWhenAdded.empty() && (id == selectWhenAdded)) {
            selectWhenAdded.clear();
            const int row = model->rowOf(id);
            const QModelIndex proxyIndex = filter->mapFromSource(model->index(row, 0));
            if (proxyIndex.isValid()) {
                view->selectionModel()->select(proxyIndex, QItemSelectionModel::ClearAndSelect);
                view->selectionModel()->setCurrentIndex(proxyIndex, QItemSelectionModel::NoUpdate);
                view->scrollTo(proxyIndex);
            }
        }
        publishState();
    }

    void onEntryRemoved(const std::string& id)
    {
        model->entryRemoved(id);
        snappedGraphs.erase(id);
        imageSnaps.erase(id);
        sceneSnaps.erase(id);
        publishState();
    }

    void onEntryChanged(const std::string& id)
    {
        model->entryChanged(id);
        const int row = model->rowOf(id);
        const CatalogueEntry* entry = model->entryAt(row);
        if (!entry || !entry->live) {
            imageSnaps.erase(id);
            sceneSnaps.erase(id);
        }
        updateActions();
        publishState();
    }

    void syncAutoOptions()
    {
        const std::shared_ptr<RenderCatalogue> catalogue = model->catalogue();
        const Serialization::CatalogueAutoOptions options = catalogue ? catalogue->autoOptions() : Serialization::CatalogueAutoOptions();
        if (scheduler && !(scheduler->getOptions() == options)) {
            scheduler->setOptions(options);
        }
        {
            QSignalBlocker blockAuto(autoButton);
            autoButton->setChecked(options.enabled);
        }
        {
            QSignalBlocker blockCheck(optionsAuto);
            QSignalBlocker blockLimit(optionsLimit);
            QSignalBlocker blockWait(optionsWait);
            optionsAuto->setChecked(options.enabled);
            optionsLimit->setValue(options.limitSeconds);
            optionsWait->setValue(options.waitSeconds);
        }
        publishState();
    }

    void editAutoOptions(const std::function<void(Serialization::CatalogueAutoOptions&)>& edit)
    {
        const std::shared_ptr<RenderCatalogue> catalogue = ensureCatalogue();
        if (!catalogue) {
            return;
        }
        Serialization::CatalogueAutoOptions options = catalogue->autoOptions();
        edit(options);
        catalogue->setAutoOptions(options);
        syncAutoOptions();
    }

    void updatePathLabel()
    {
        const std::shared_ptr<RenderCatalogue> catalogue = model->catalogue();
        const CatalogueStoragePtr storage = catalogue ? catalogue->storage() : CatalogueStoragePtr();
        if (!storage) {
            pathLabel->setText(QString());
            pathLabel->setToolTip(QString());

            return;
        }
        const QString location = QDir::toNativeSeparators(storage->location());
        if (storage->isTemporary()) {
            pathLabel->setText(RenderCataloguePanel::tr("Unsaved project"));
            pathLabel->setToolTip(RenderCataloguePanel::tr("Snapshots are kept in a work folder until the project is first saved, which puts them in the project file.\n%1").arg(location));
        } else {
            pathLabel->setText(location);
            pathLabel->setToolTip(RenderCataloguePanel::tr("Snapshots are saved in the project file. Those taken since the last save are kept in a work folder until the next one.\n%1").arg(location));
        }
    }

    void showMessage(const QString& text)
    {
        messageLabel->setText(text);
        messageLabel->setVisible(!text.isEmpty());
        panel->setProperty("natronRenderCatalogueMessage", text);
        if (text.isEmpty()) {
            messageTimer.stop();
        } else {
            messageTimer.start(kMessageMs);
        }
    }

    // The entries under the view's selection, in strip order.
    std::vector<CatalogueEntry> selectedEntries() const
    {
        std::vector<CatalogueEntry> out;
        if (!view->selectionModel()) {
            return out;
        }
        QModelIndexList indexes = view->selectionModel()->selectedIndexes();
        std::vector<int> rows;
        for (const QModelIndex& i : indexes) {
            rows.push_back(filter->mapToSource(i).row());
        }
        std::sort(rows.begin(), rows.end());
        rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
        for (int row : rows) {
            const CatalogueEntry* entry = model->entryAt(row);
            if (entry) {
                out.push_back(*entry);
            }
        }

        return out;
    }

    // The entry single-entry actions apply to: the current one when selected, else the first selected.
    bool currentEntry(CatalogueEntry* entry) const
    {
        const QModelIndex current = view->selectionModel() ? view->selectionModel()->currentIndex() : QModelIndex();
        if (current.isValid() && view->selectionModel()->isSelected(current)) {
            const CatalogueEntry* found = model->entryAt(filter->mapToSource(current).row());
            if (found) {
                *entry = *found;

                return true;
            }
        }
        const std::vector<CatalogueEntry> selected = selectedEntries();
        if (selected.empty()) {
            return false;
        }
        *entry = selected.front();

        return true;
    }

    bool isOwnSnap(const std::string& id) const
    {
        return (imageSnaps.count(id) > 0) || (sceneSnaps.count(id) > 0);
    }

    NodePtr sourceNode(const CatalogueEntry& entry) const
    {
        AppInstancePtr app = gui ? gui->getApp() : AppInstancePtr();
        if (!app || entry.sourceNodeId.empty()) {
            return NodePtr();
        }

        return app->getProject()->findNodeById(entry.sourceNodeId);
    }

    struct SnapTarget {
        ViewerTab* tab = nullptr;
        NodePtr node;
        bool scene = false;
        double frame = 0.;
        ViewIdx view;
        ProjectColorManagement::DisplayProcessorPtr display;
    };

    bool snapTarget(SnapTarget* target,
                    QString* why) const
    {
        AppInstancePtr app = gui ? gui->getApp() : AppInstancePtr();
        ViewerTab* tab = viewerTab();
        if (!app || !tab) {
            *why = RenderCataloguePanel::tr("There is no active viewer to snap.");

            return false;
        }
        ViewerInstance* viewer = tab->getInternalNode();
        target->tab = tab;
        target->frame = app->getTimeLine()->currentFrame();
        target->view = tab->getCurrentView();
        target->display = viewer ? viewer->getResolvedDisplayProcessor() : ProjectColorManagement::DisplayProcessorPtr();
        if (tab->isShowingScene() && tab->getSceneViewport()) {
            target->scene = true;
            target->node = tab->getSceneViewedNode();
            if (!target->node) {
                *why = RenderCataloguePanel::tr("The active viewer's A side has no input.");

                return false;
            }

            return true;
        }
        if (!viewer) {
            *why = RenderCataloguePanel::tr("There is no active viewer to snap.");

            return false;
        }
        int a = -1;
        int b = -1;
        viewer->getActiveInputs(a, b);
        const EffectInstancePtr input = (a >= 0) ? viewer->getInput(a) : EffectInstancePtr();
        target->node = input ? input->getNode() : NodePtr();
        if (!target->node) {
            *why = RenderCataloguePanel::tr("The active viewer's A side has no input.");

            return false;
        }

        return true;
    }

    bool snap(bool autoSnap,
              QString* why)
    {
        SnapTarget target;
        if (!snapTarget(&target, why)) {
            return false;
        }
        const std::shared_ptr<RenderCatalogue> catalogue = ensureCatalogue();
        std::shared_ptr<RenderCatalogueJobs> j = jobs();
        AppInstancePtr app = gui->getApp();
        if (!catalogue || !j || !app) {
            *why = RenderCataloguePanel::tr("The catalogue is not available.");

            return false;
        }
        std::vector<std::byte> graph = RenderCatalogueState::captureGraphState(app->getProject());
        std::string id;
        if (target.scene) {
            id = snapScene(target, catalogue, graph, autoSnap);
        } else {
            RenderCatalogueJobs::NodeRenderOptions options;
            options.autoSnap = autoSnap;
            options.display = target.display;
            options.graph = graph;
            keepShownImage(target, &options);
            std::string error;
            id = j->startNodeRender(target.node, target.frame, target.view, options, &error);
            if (id.empty()) {
                *why = RenderCataloguePanel::tr("The snapshot could not start: %1").arg(fromStd(error));

                return false;
            }
            imageSnaps.insert(id);
        }
        snappedGraphs[id] = std::move(graph);
        if (!autoSnap) {
            selectWhenAdded = id;
        }
        updateActions();
        publishState();

        return true;
    }

    // A progressive input is snapped as the viewer shows it, pass and all: rendering it again would
    // hold its render thread until the last sample, which the viewer's own passes wait behind. An
    // image the viewer still shows from before an edit, a frame change or another input is
    // rendered afresh instead, so a stale image is never kept as the current state.
    static void keepShownImage(const SnapTarget& target,
                               RenderCatalogueJobs::NodeRenderOptions* options)
    {
        ViewerGL* gl = target.tab ? target.tab->getViewer() : nullptr;
        ViewerInstance* viewer = target.tab ? target.tab->getInternalNode() : nullptr;
        const EffectInstancePtr input = target.node ? target.node->getEffectInstance() : EffectInstancePtr();
        if (!gl || !viewer || !input) {
            return;
        }
        ViewerGL::ShownImage shown;
        if (!gl->getShownImage(0, &shown)) {
            return;
        }
        if (!shown.incomplete && !ViewerInstance::wantsRefinementFollowUp(input, AbortableRenderInfoPtr())) {
            return;
        }
        if (shown.time != (SequenceTime)target.frame) {
            return;
        }
        // The viewer renders the nearest enabled node, under its display context for it.
        const EffectInstancePtr rendered = input->getNearestNonDisabled(target.frame);
        if (!rendered || !rendered->getNode()) {
            return;
        }
        U64 contextKey = 0;
        viewer->getInputDisplayContext(rendered, &contextKey);
        if (mixRenderContextKey(rendered->getNode()->getHashValue(), contextKey) != shown.inputHash) {
            return;
        }
        options->shown = shown.image;
        options->shownFormat = shown.format;
        options->shownPixelAspectRatio = shown.pixelAspectRatio;
        options->shownIncomplete = shown.incomplete;
        options->shownRoD = shown.rod;
        options->shownMipmapLevel = shown.mipmapLevel;
    }

    std::string snapScene(const SnapTarget& target,
                          const std::shared_ptr<RenderCatalogue>& catalogue,
                          const std::vector<std::byte>& graph,
                          bool autoSnap)
    {
        SceneViewport* viewport = target.tab->getSceneViewport();
        const CatalogueStoragePtr storage = catalogue->storage();
        CatalogueEntry entry;
        entry.id = RenderCatalogue::newEntryId();
        entry.name = defaultName(target.node, target.frame);
        entry.autoSnap = autoSnap;
        entry.createdAt = QDateTime::currentMSecsSinceEpoch();
        entry.sourceNodeId = target.node->getNodeId();
        entry.sourceNodeName = target.node->getLabel();
        entry.frame = target.frame;
        entry.view = target.view;
        entry.live = true;
        const std::shared_ptr<const std::vector<std::byte>> graphBytes = std::make_shared<const std::vector<std::byte>>(graph);
        const std::string id = entry.id;
        SceneSnapStatePtr state = std::make_shared<SceneSnapState>();
        sceneSnaps[id] = state;
        catalogue->add(entry);

        ProjectColorManagement::DisplayProcessorPtr processor = target.display;
        if (!processor) {
            AppInstancePtr app = gui->getApp();
            processor = app ? RenderCatalogueCapture::defaultDisplayProcessor(app->getProject()) : ProjectColorManagement::DisplayProcessorPtr();
        }
        std::weak_ptr<RenderCatalogue> weakCatalogue = catalogue;
        std::shared_ptr<QElapsedTimer> timer = std::make_shared<QElapsedTimer>();
        timer->start();
        viewport->requestPresentedColour([weakCatalogue, storage, id, state, processor, timer, graphBytes](const SceneViewportRenderer::PresentedColour& colour) {
            // The GL thread must not wait on file writes.
            RenderCatalogueCapture::runOnCapturePool([weakCatalogue, storage, id, state, processor, timer, colour, graphBytes]() {
                int expected = SceneSnapState::ePhaseWaiting;
                if (!state->phase.compare_exchange_strong(expected, SceneSnapState::ePhaseWriting)) {
                    if (state->cancelled) {
                        storage->removeEntry(id);
                    }

                    return;
                }
                std::string error;
                bool ok = false;
                RenderCatalogueCapture::ImageData image;
                if (state->cancelled) {
                    error = "the snap was cancelled";
                } else if ((colour.width <= 0) || (colour.height <= 0)) {
                    error = "the scene view presented nothing";
                } else {
                    image = RenderCatalogueCapture::rgbaImage(colour.width, colour.height, colour.rgba);
                    ok = RenderCatalogueCapture::storeImage(*storage, id, image, processor, &error);
                }
                std::string graphError;
                const bool graphStored = RenderCatalogueState::storeGraphState(*storage, id, *graphBytes, &graphError);
                const double elapsed = (double)timer->elapsed();
                std::shared_ptr<RenderCatalogue> target = weakCatalogue.lock();
                const bool kept = target && target->updateEntry(id, [&](CatalogueEntry& e) {
                    e.live = false;
                    e.renderMs = elapsed;
                    if (graphStored) {
                        e.graphPath = CatalogueEntry::graphMember(id);
                    }
                    if (ok) {
                        e.incomplete = colour.incomplete;
                        e.status = eCatalogueEntryStatusComplete;
                        e.progress = 1.;
                        e.width = image.window.width();
                        e.height = image.window.height();
                        e.pixelAspectRatio = 1.;
                        e.layers = image.layerIds();
                        e.imagePath = CatalogueEntry::imageMember(id);
                        e.thumbnailPath = CatalogueEntry::thumbnailMember(id);
                    } else {
                        e.status = eCatalogueEntryStatusFailed;
                        e.statusMessage = error;
                    }
                });
                if (!kept) {
                    storage->removeEntry(id);
                }
            });
        });

        QTimer::singleShot(kSceneSnapTimeoutMs, panel, [weakCatalogue, id, state]() {
            int expected = SceneSnapState::ePhaseWaiting;
            if (!state->phase.compare_exchange_strong(expected, SceneSnapState::ePhaseAbandoned)) {
                return;
            }
            std::shared_ptr<RenderCatalogue> target = weakCatalogue.lock();
            if (target) {
                target->updateEntry(id, [](CatalogueEntry& e) {
                    e.live = false;
                    e.status = eCatalogueEntryStatusFailed;
                    e.statusMessage = "the scene view presented no frame";
                });
            }
        });

        return id;
    }

    void cancelSnap(const std::string& id)
    {
        const std::shared_ptr<RenderCatalogue> catalogue = model->catalogue();
        std::map<std::string, SceneSnapStatePtr>::iterator scene = sceneSnaps.find(id);
        if (scene != sceneSnaps.end()) {
            scene->second->cancelled = true;
            int expected = SceneSnapState::ePhaseWaiting;
            scene->second->phase.compare_exchange_strong(expected, SceneSnapState::ePhaseAbandoned);
            sceneSnaps.erase(scene);
        } else if (imageSnaps.count(id)) {
            std::shared_ptr<RenderCatalogueJobs> j = jobs();
            if (j) {
                j->stopJob(id);
            }
            imageSnaps.erase(id);
        }
        if (catalogue) {
            catalogue->remove(id);
        }
    }

    void deleteEntries(const std::vector<std::string>& ids)
    {
        const std::shared_ptr<RenderCatalogue> catalogue = model->catalogue();
        std::shared_ptr<RenderCatalogueJobs> j = jobs();
        if (!catalogue) {
            return;
        }
        for (const std::string& id : ids) {
            if (isOwnSnap(id)) {
                cancelSnap(id);
                continue;
            }
            if (j && j->isJobRunning(id)) {
                j->stopJob(id);
            }
            catalogue->remove(id);
        }
        reportSaveErrors();
    }

    void reportSaveErrors()
    {
        const std::shared_ptr<RenderCatalogue> catalogue = model->catalogue();
        if (!catalogue) {
            return;
        }
        const std::vector<std::string> errors = catalogue->takeSaveErrors();
        if (!errors.empty()) {
            showMessage(RenderCataloguePanel::tr("The catalogue could not be saved: %1").arg(fromStd(errors.back())));
        }
    }

    void toggleStar(const std::vector<CatalogueEntry>& entries)
    {
        const std::shared_ptr<RenderCatalogue> catalogue = model->catalogue();
        if (!catalogue || entries.empty()) {
            return;
        }
        bool anyUnstarred = false;
        for (const CatalogueEntry& e : entries) {
            anyUnstarred = anyUnstarred || !e.starred;
        }
        for (const CatalogueEntry& e : entries) {
            catalogue->setStarred(e.id, anyUnstarred);
        }
        reportSaveErrors();
    }

    void goToFrame()
    {
        CatalogueEntry entry;
        AppInstancePtr app = gui->getApp();
        if (!currentEntry(&entry) || !app) {
            return;
        }
        app->getTimeLine()->seekFrame((SequenceTime)std::floor(entry.frame + 0.5), false, nullptr, eTimelineChangeReasonOtherSeek);
    }

    void selectSourceNode()
    {
        CatalogueEntry entry;
        if (!currentEntry(&entry)) {
            return;
        }
        const NodePtr node = sourceNode(entry);
        const NodeGuiPtr nodeGui = node ? std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()) : NodeGuiPtr();
        NodeGraph* graph = nodeGui ? nodeGui->getDagGui() : nullptr;
        if (!graph) {
            showMessage(RenderCataloguePanel::tr("%1 is no longer in the graph.").arg(fromStd(entry.sourceNodeName)));

            return;
        }
        graph->selectNode(nodeGui, false);
        nodeGui->centerGraphOnIt();
    }

    void openNotes()
    {
        CatalogueEntry entry;
        if (!currentEntry(&entry)) {
            return;
        }
        notesPopup->entryId = entry.id;
        notesPopup->title->setText(RenderCataloguePanel::tr("Note for %1").arg(fromStd(entry.name)));
        notesPopup->edit->setPlainText(fromStd(entry.notes));
        const QModelIndex proxyIndex = filter->mapFromSource(model->index(model->rowOf(entry.id), 0));
        const QRect rect = proxyIndex.isValid() ? view->visualRect(proxyIndex) : QRect();
        const QPoint anchor = view->viewport()->mapToGlobal(rect.isValid() ? rect.topLeft() : QPoint(0, 0));
        notesPopup->adjustSize();
        notesPopup->move(anchor.x(), anchor.y() - notesPopup->height());
        notesPopup->show();
        notesPopup->edit->setFocus();
    }

    void openOptions()
    {
        ensureCatalogue();
        syncAutoOptions();
        optionsPopup->adjustSize();
        const QPoint anchor = optionsButton->mapToGlobal(QPoint(0, 0));
        optionsPopup->move(anchor.x(), anchor.y() - optionsPopup->height());
        optionsPopup->show();
    }

    void exportImage()
    {
        CatalogueEntry entry;
        const std::shared_ptr<RenderCatalogue> catalogue = model->catalogue();
        AppInstancePtr app = gui->getApp();
        if (!currentEntry(&entry) || !catalogue || !app || entry.imagePath.empty()) {
            return;
        }
        QString name = fromStd(entry.name);
        name.replace(QRegularExpression(str("[^A-Za-z0-9._-]+")), str("_"));
        QString directory = QSettings().value(str(kSettingsExportDir)).toString();
        if (directory.isEmpty() || !QFileInfo(directory).isDir()) {
            const QString projectPath = app->getProject()->getProjectPath();
            directory = projectPath.isEmpty() ? QDir::homePath() : projectPath;
        }
        QFileDialog dialog(panel, RenderCataloguePanel::tr("Export Image"));
        dialog.setObjectName(str("renderCatalogueExportDialog"));
        dialog.setOption(QFileDialog::DontUseNativeDialog, true);
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        dialog.setFileMode(QFileDialog::AnyFile);
        dialog.setDefaultSuffix(str("exr"));
        dialog.setDirectory(directory);
        dialog.selectFile(name + str(".exr"));
        if ((dialog.exec() != QDialog::Accepted) || dialog.selectedFiles().isEmpty()) {
            return;
        }
        const QString path = dialog.selectedFiles().front();
        if (!OiioWriteSupport::isWritablePath(path.toStdString())) {
            showMessage(RenderCataloguePanel::tr("No image format can be written to %1.").arg(QFileInfo(path).fileName()));

            return;
        }
        QSettings().setValue(str(kSettingsExportDir), QFileInfo(path).absolutePath());
        const CatalogueStoragePtr storage = catalogue->storage();
        const ProjectColorManagement::DisplayProcessorPtr processor = RenderCatalogueCapture::defaultDisplayProcessor(app->getProject());
        QPointer<RenderCataloguePanel> self(panel);
        ++exportsRunning;
        publishState();
        RenderCatalogueCapture::runOnCapturePool([self, storage, entry, path, processor]() {
            std::string error;
            const bool ok = RenderCatalogueCapture::exportSnapshot(*storage, entry, path, processor, &error);
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, path, ok, error]() {
                if (self) {
                    self->_imp->exportFinished(path, ok, error);
                } }, Qt::QueuedConnection);
        });
    }

    void exportFinished(const QString& path,
                        bool ok,
                        const std::string& error)
    {
        exportsRunning = std::max(0, exportsRunning - 1);
        ++exportsDone;
        if (ok) {
            lastExport = path;
            statusLabel->setToolTip(RenderCataloguePanel::tr("Exported %1").arg(QDir::toNativeSeparators(path)));
        } else {
            lastExport = str("failed: ") + fromStd(error);
            showMessage(RenderCataloguePanel::tr("The image could not be exported: %1").arg(fromStd(error)));
        }
        publishState();
    }

    void armDeleteUnstarred()
    {
        pendingUnstarred.clear();
        for (const CatalogueEntry& e : model->rows()) {
            if (!e.starred) {
                pendingUnstarred.push_back(e.id);
            }
        }
        if (pendingUnstarred.empty()) {
            showMessage(RenderCataloguePanel::tr("Every snapshot is starred."));

            return;
        }
        confirmLabel->setText(RenderCataloguePanel::tr("Delete %n unstarred snapshot(s)? This cannot be undone.", "", (int)pendingUnstarred.size()));
        confirmButton->setText(RenderCataloguePanel::tr("Delete %n", "", (int)pendingUnstarred.size()));
        confirmBar->setVisible(true);
        publishState();
    }

    void dismissConfirm()
    {
        pendingUnstarred.clear();
        confirmBar->setVisible(false);
        publishState();
    }

    void bindProject()
    {
        AppInstancePtr app = gui ? gui->getApp() : AppInstancePtr();
        Project* current = app ? app->getProject().get() : nullptr;
        if (current == project.data()) {
            return;
        }
        if (project) {
            QObject::disconnect(project.data(), nullptr, panel, nullptr);
        }
        project = current;
        if (project) {
            QObject::connect(project.data(), &Project::graphEdited, panel, [this]() {
                bindViewer();
                if (scheduler) {
                    scheduler->noteEdit();
                }
            });
        }
    }

    void bindViewer()
    {
        ViewerTab* tab = viewerTab();
        SceneViewport* viewport = tab ? tab->getSceneViewport() : nullptr;
        if ((tab == boundTab.data()) && (viewport == boundViewport.data())) {
            return;
        }
        QObject::disconnect(staleConnection);
        QObject::disconnect(sceneConnection);
        boundTab = tab;
        boundViewport = viewport;
        ViewerInstance* viewer = tab ? tab->getInternalNode() : nullptr;
        if (viewer) {
            // A render with an edit before it ends when the viewer stops being stale; the scheduler
            // tells renders of a pan or zoom apart by the edit time.
            staleConnection = QObject::connect(viewer, &ViewerInstance::staleChanged, panel, [this](bool stale) {
                ViewerTab* t = boundTab.data();
                ViewerInstance* v = t ? t->getInternalNode() : nullptr;
                if (stale || !scheduler || !v || t->isShowingScene() || v->isStale()) {
                    return;
                }
                scheduler->noteRenderStarted();
                scheduler->noteRenderFinished(); }, Qt::QueuedConnection);
        }
        if (viewport) {
            sceneConnection = QObject::connect(viewport, &SceneViewport::sceneSynced, panel, [this]() {
                ViewerTab* t = boundTab.data();
                SceneViewport* vp = boundViewport.data();
                if (!scheduler || !t || !vp || !t->isShowingScene() || vp->isOutOfDate()) {
                    return;
                }
                scheduler->noteRenderStarted();
                scheduler->noteRenderFinished(); }, Qt::QueuedConnection);
        }
    }

    bool isGraphUnchanged() const
    {
        const std::vector<CatalogueEntry>& rows = model->rows();
        AppInstancePtr app = gui ? gui->getApp() : AppInstancePtr();
        if (rows.empty() || !app) {
            return false;
        }
        std::map<std::string, std::vector<std::byte>>::const_iterator found = snappedGraphs.find(rows.back().id);
        if (found == snappedGraphs.end()) {
            return false;
        }

        return RenderCatalogueState::matchesGraphState(app->getProject(), found->second);
    }

    std::string newestAutoId() const
    {
        const std::vector<CatalogueEntry>& rows = model->rows();
        for (std::vector<CatalogueEntry>::const_reverse_iterator it = rows.rbegin(); it != rows.rend(); ++it) {
            if (it->autoSnap) {
                return it->id;
            }
        }

        return std::string();
    }

    bool isCollapsed(const QModelIndex& proxyIndex) const
    {
        if (!proxyIndex.data(eEntryRoleAuto).toBool()) {
            return false;
        }
        const std::string id = proxyIndex.data(eEntryRoleId).toString().toStdString();
        if ((id == hoveredId) || (id == newestAutoId())) {
            return false;
        }

        return !(view->selectionModel() && view->selectionModel()->isSelected(proxyIndex));
    }

    void refreshSize(const std::string& id)
    {
        const int row = model->rowOf(id);
        if (row < 0) {
            return;
        }
        const QModelIndex proxyIndex = filter->mapFromSource(model->index(row, 0));
        if (proxyIndex.isValid()) {
            Q_EMIT delegate->sizeHintChanged(proxyIndex);
        }
    }

    void setHovered(const std::string& id)
    {
        if (id == hoveredId) {
            return;
        }
        const std::string previous = hoveredId;
        hoveredId = id;
        refreshSize(previous);
        refreshSize(id);
        publishState();
    }

    void updateSnapAvailability()
    {
        SnapTarget target;
        QString why;
        const bool available = snapTarget(&target, &why);
        snapReason = available ? QString() : why;
        const QString tip = available ? RenderCataloguePanel::tr("Snapshots the active viewer's A side at the current frame and view.") : why;
        snapButton->setEnabled(available);
        snapButton->setToolTip(tip);
        snapAction->setEnabled(available);
    }

    void updateActions()
    {
        const std::vector<CatalogueEntry> selected = selectedEntries();
        CatalogueEntry current;
        const bool hasCurrent = currentEntry(&current);
        bool anyUnstarred = false;
        bool anyStoppable = false;
        bool anyCancellable = false;
        std::shared_ptr<RenderCatalogueJobs> j = jobs();
        for (const CatalogueEntry& e : selected) {
            anyUnstarred = anyUnstarred || !e.starred;
            if (e.live && isOwnSnap(e.id)) {
                anyCancellable = true;
            } else if (e.live && j && j->isJobRunning(e.id)) {
                anyStoppable = true;
            }
        }
        renameAction->setEnabled(hasCurrent);
        starAction->setEnabled(!selected.empty());
        starAction->setText((selected.empty() || anyUnstarred) ? RenderCataloguePanel::tr("Star") : RenderCataloguePanel::tr("Unstar"));
        notesAction->setEnabled(hasCurrent);
        notesAction->setText((hasCurrent && !current.notes.empty()) ? RenderCataloguePanel::tr("Edit Note...") : RenderCataloguePanel::tr("Add Note..."));
        goToFrameAction->setEnabled(hasCurrent);
        const bool sourceThere = hasCurrent && sourceNode(current);
        selectSourceAction->setEnabled(sourceThere);
        selectSourceAction->setToolTip((hasCurrent && !sourceThere) ? RenderCataloguePanel::tr("%1 is no longer in the graph.").arg(fromStd(current.sourceNodeName)) : QString());
        exportAction->setEnabled(hasCurrent && !current.live && !current.imagePath.empty() && (current.status == eCatalogueEntryStatusComplete || current.status == eCatalogueEntryStatusStopped));
        stopRenderingAction->setEnabled(anyStoppable);
        stopRenderingAction->setVisible(anyStoppable);
        cancelSnapAction->setEnabled(anyCancellable);
        cancelSnapAction->setVisible(anyCancellable);
        deleteAction->setEnabled(!selected.empty());
        deleteUnstarredAction->setEnabled(!model->rows().empty());
        bool anyComparable = false;
        for (const CatalogueEntry& e : selected) {
            anyComparable = anyComparable || isComparable(e);
        }
        const bool canCompare = anyComparable && compareTab();
        setAAction->setEnabled(canCompare);
        setBAction->setEnabled(canCompare);
        aButton->setEnabled(canCompare);
        bButton->setEnabled(canCompare);
        ViewerTab* tab = compareTab();
        int inputA = -1;
        int inputB = -1;
        if (tab) {
            tab->getInternalNode()->getActiveInputs(inputA, inputB);
        }
        stopComparingAction->setEnabled(inputB != -1);
        const bool showingSnapshot = tab && (!tab->getInternalNode()->getSideSnapshot(0).empty() || !tab->getInternalNode()->getSideSnapshot(1).empty());
        showLiveInputAction->setEnabled(showingSnapshot);
        liveButton->setEnabled(showingSnapshot);
        restoreGraphAction->setEnabled(hasCurrent && !current.live && !current.graphPath.empty());
    }

    void tick()
    {
        bindProject();
        bindViewer();
        syncSides();
        if (panel->isVisible()) {
            ensureCatalogue();
            const std::shared_ptr<RenderCatalogueJobs> j = jobs();
            if (j) {
                QSignalBlocker block(catalogueRendersButton);
                catalogueRendersButton->setChecked(j->isEnabled());
            }
        }
        updateSnapAvailability();
        updateActions();
        publishState();
    }

    void publishState()
    {
        publishTimer.start();
    }

    void publishNow()
    {
        const int shown = filter->rowCount();
        const int total = model->rowCount();
        int live = 0;
        for (const CatalogueEntry& e : model->rows()) {
            live += e.live ? 1 : 0;
        }
        QString status = (shown == total) ? RenderCataloguePanel::tr("%n snapshot(s)", "", total) : RenderCataloguePanel::tr("%1 of %2 shown").arg(shown).arg(total);
        if (live > 0) {
            status += RenderCataloguePanel::tr(", %n rendering", "", live);
        }
        if (exportsRunning > 0) {
            status += RenderCataloguePanel::tr(", exporting");
        }
        statusLabel->setText(status);

        QJsonArray entries;
        const std::shared_ptr<RenderCatalogue> catalogue = model->catalogue();
        for (int r = 0; r < shown; ++r) {
            const QModelIndex proxyIndex = filter->index(r, 0);
            const CatalogueEntry* e = model->entryAt(filter->mapToSource(proxyIndex).row());
            if (!e) {
                continue;
            }
            QJsonObject o;
            o.insert(str("id"), fromStd(e->id));
            o.insert(str("name"), fromStd(e->name));
            o.insert(str("starred"), e->starred);
            o.insert(str("auto"), e->autoSnap);
            o.insert(str("live"), e->live);
            o.insert(str("status"), statusId(e->status));
            o.insert(str("statusMessage"), fromStd(e->statusMessage));
            o.insert(str("incomplete"), e->incomplete);
            o.insert(str("frame"), e->frame);
            o.insert(str("progress"), e->progress);
            o.insert(str("width"), e->width);
            o.insert(str("height"), e->height);
            o.insert(str("notes"), fromStd(e->notes));
            o.insert(str("source"), fromStd(e->sourceNodeName));
            o.insert(str("collapsed"), isCollapsed(proxyIndex));
            o.insert(str("selected"), view->selectionModel() && view->selectionModel()->isSelected(proxyIndex));
            o.insert(str("thumbnailLoaded"), model->thumbnailLoaded(e->id));
            o.insert(str("image"), (catalogue && !e->imagePath.empty()) ? catalogue->absolutePath(e->imagePath) : QString());
            o.insert(str("thumbnail"), (catalogue && !e->thumbnailPath.empty()) ? catalogue->absolutePath(e->thumbnailPath) : QString());
            const QRect item = view->visualRect(proxyIndex);
            o.insert(str("itemWidth"), item.width());
            o.insert(str("created"), double(e->createdAt));
            o.insert(str("cardTime"), proxyIndex.data(eEntryRoleCardTime).toString());
            o.insert(str("cardNote"), proxyIndex.data(eEntryRoleCardNote).toString());
            o.insert(str("tooltip"), proxyIndex.data(Qt::ToolTipRole).toString());
            QJsonArray badges;
            for (const CatalogueDelegate::Badge& b : CatalogueDelegate::badgesFor(proxyIndex)) {
                badges.append(b.text);
            }
            o.insert(str("badges"), badges);
            const QRect star = CatalogueDelegate::starRect(item).translated(-item.topLeft());
            const QRect name = CatalogueDelegate::nameRect(item).translated(-item.topLeft());
            o.insert(str("starRect"), QJsonArray { star.x(), star.y(), star.width(), star.height() });
            o.insert(str("nameRect"), QJsonArray { name.x(), name.y(), name.width(), name.height() });
            entries.append(o);
        }
        panel->setProperty("natronRenderCatalogueCount", shown);
        panel->setProperty("natronRenderCatalogueTotal", total);
        panel->setProperty("natronRenderCatalogueBusy", live > 0);
        panel->setProperty("natronRenderCatalogueEntries", QString::fromUtf8(QJsonDocument(entries).toJson(QJsonDocument::Compact)));
        panel->setProperty("natronRenderCatalogueSnapEnabled", snapButton->isEnabled());
        panel->setProperty("natronRenderCatalogueSnapReason", snapReason);
        panel->setProperty("natronRenderCataloguePath", pathLabel->toolTip());
        panel->setProperty("natronRenderCatalogueAuto", autoButton->isChecked());
        panel->setProperty("natronRenderCatalogueAutoPending", scheduler && scheduler->isPending());
        panel->setProperty("natronRenderCatalogueExportsDone", exportsDone);
        panel->setProperty("natronRenderCatalogueLastExport", lastExport);
        panel->setProperty("natronRenderCatalogueConfirming", confirmBar->isVisible());
        panel->setProperty("natronRenderCatalogueSideA", fromStd(shownSides[0]));
        panel->setProperty("natronRenderCatalogueSideB", fromStd(shownSides[1]));
    }

    void buildUi();
    void buildActions();
    void buildOptionsPopup();
};

void
RenderCataloguePanel::Implementation::buildUi()
{
    QVBoxLayout* main = new QVBoxLayout(panel);
    main->setContentsMargins(2, 2, 2, 2);
    main->setSpacing(2);

    QWidget* toolbar = new QWidget(panel);
    toolbar->setObjectName(str("renderCatalogueToolbar"));
    QHBoxLayout* bar = new QHBoxLayout(toolbar);
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setSpacing(2);

    snapButton = makeToolButton(toolbar, "renderCatalogueSnap", RenderCataloguePanel::tr("Snap"), false);
    aButton = makeToolButton(toolbar, "renderCatalogueA", RenderCataloguePanel::tr("A"), false);
    bButton = makeToolButton(toolbar, "renderCatalogueB", RenderCataloguePanel::tr("B"), false);
    aButton->setEnabled(false);
    bButton->setEnabled(false);
    aButton->setToolTip(RenderCataloguePanel::tr("Shows the selected snapshot as the active viewer's A side. With two selected, the first is A and the second B."));
    bButton->setToolTip(RenderCataloguePanel::tr("Shows the selected snapshot as the active viewer's B side and turns the wipe on. With two selected, the first is A and the second B."));
    liveButton = makeToolButton(toolbar, "renderCatalogueLive", RenderCataloguePanel::tr("Live"), false);
    liveButton->setEnabled(false);
    liveButton->setToolTip(RenderCataloguePanel::tr("Shows the active viewer's live inputs instead of catalogue snapshots. 0 in the viewer or node graph switches between the live input and a snapshot."));
    starredOnlyButton = makeToolButton(toolbar, "renderCatalogueStarredOnly", RenderCataloguePanel::tr("Starred Only"), true);
    starredOnlyButton->setToolTip(RenderCataloguePanel::tr("Shows starred snapshots only."));
    showNonAutoButton = makeToolButton(toolbar, "renderCatalogueShowNonAuto", RenderCataloguePanel::tr("Show Non-Auto"), true);
    showNonAutoButton->setToolTip(RenderCataloguePanel::tr("Hides the automatic snapshots. Starring or renaming one keeps it."));
    autoButton = makeToolButton(toolbar, "renderCatalogueAuto", RenderCataloguePanel::tr("Auto"), true);
    autoButton->setToolTip(RenderCataloguePanel::tr("Snaps the active viewer's A side when it finishes rendering after a graph edit."));
    optionsButton = makeToolButton(toolbar, "renderCatalogueAutoOptions", RenderCataloguePanel::tr("Options..."), false);
    optionsButton->setToolTip(RenderCataloguePanel::tr("Automatic snapshot options."));
    catalogueRendersButton = makeToolButton(toolbar, "renderCatalogueCatalogueRenders", RenderCataloguePanel::tr("Catalogue Renders"), true);
    catalogueRendersButton->setToolTip(RenderCataloguePanel::tr("Adds a live snapshot for each writer render."));
    catalogueRendersButton->setChecked(true);
    filterEdit = new QLineEdit(toolbar);
    filterEdit->setObjectName(str("renderCatalogueFilter"));
    filterEdit->setPlaceholderText(RenderCataloguePanel::tr("Filter names and notes"));
    filterEdit->setClearButtonEnabled(true);
    filterEdit->setMaximumWidth(220);
    pathLabel = new QLabel(toolbar);
    pathLabel->setObjectName(str("renderCataloguePath"));
    pathLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    pathLabel->setStyleSheet(str("color: #9a9a9a;"));

    bar->addWidget(snapButton);
    bar->addWidget(aButton);
    bar->addWidget(bButton);
    bar->addWidget(liveButton);
    bar->addSpacing(8);
    bar->addWidget(starredOnlyButton);
    bar->addWidget(showNonAutoButton);
    bar->addWidget(filterEdit);
    bar->addSpacing(8);
    bar->addWidget(autoButton);
    bar->addWidget(optionsButton);
    bar->addWidget(catalogueRendersButton);
    bar->addSpacing(8);
    bar->addWidget(pathLabel, 1);
    main->addWidget(toolbar);

    view = new QListView(panel);
    view->setObjectName(str("renderCatalogueView"));
    view->setViewMode(QListView::IconMode);
    view->setFlow(QListView::LeftToRight);
    view->setWrapping(false);
    view->setMovement(QListView::Static);
    view->setResizeMode(QListView::Adjust);
    view->setUniformItemSizes(false);
    view->setSpacing(1);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    // A double click views the entry; F2 or Rename renames it.
    view->setEditTriggers(QAbstractItemView::EditKeyPressed);
    view->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    view->setMouseTracking(true);
    view->setMinimumHeight(kItemH + 18);
    view->setModel(filter);
    view->setItemDelegate(delegate);
    view->viewport()->installEventFilter(panel);
    view->viewport()->setAttribute(Qt::WA_Hover, true);
    main->addWidget(view, 1);

    confirmBar = new QWidget(panel);
    confirmBar->setObjectName(str("renderCatalogueConfirmBar"));
    QHBoxLayout* confirmLayout = new QHBoxLayout(confirmBar);
    confirmLayout->setContentsMargins(0, 0, 0, 0);
    confirmLabel = new QLabel(confirmBar);
    confirmLabel->setStyleSheet(str("color: #e08a7a;"));
    confirmButton = new QPushButton(confirmBar);
    confirmButton->setObjectName(str("renderCatalogueConfirmDelete"));
    confirmCancelButton = new QPushButton(RenderCataloguePanel::tr("Keep Them"), confirmBar);
    confirmCancelButton->setObjectName(str("renderCatalogueCancelDelete"));
    confirmLayout->addWidget(confirmLabel, 1);
    confirmLayout->addWidget(confirmButton);
    confirmLayout->addWidget(confirmCancelButton);
    confirmBar->setVisible(false);
    main->addWidget(confirmBar);

    QHBoxLayout* statusRow = new QHBoxLayout();
    statusRow->setContentsMargins(2, 0, 2, 0);
    statusLabel = new QLabel(panel);
    statusLabel->setObjectName(str("renderCatalogueStatus"));
    statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    messageLabel = new QLabel(panel);
    messageLabel->setObjectName(str("renderCatalogueMessage"));
    messageLabel->setStyleSheet(str("color: #e08a7a;"));
    messageLabel->setWordWrap(true);
    messageLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    messageLabel->setVisible(false);
    statusRow->addWidget(statusLabel, 1);
    statusRow->addWidget(messageLabel, 3);
    main->addLayout(statusRow);
}

void
RenderCataloguePanel::Implementation::buildActions()
{
    snapAction = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionRenderCatalogueSnap, kShortcutDescActionRenderCatalogueSnap, panel);
    snapAction->setObjectName(str("renderCatalogueSnapAction"));
    // A window shortcut on this Gui's main window: every open project has its own panel and action.
    snapAction->setShortcutContext(Qt::WindowShortcut);
    if (gui) {
        gui->addAction(snapAction);
    }

    renameAction = makeAction(panel, "renderCatalogueRename", RenderCataloguePanel::tr("Rename"));
    starAction = makeAction(panel, "renderCatalogueStar", RenderCataloguePanel::tr("Star"));
    notesAction = makeAction(panel, "renderCatalogueNotes", RenderCataloguePanel::tr("Add Note..."));
    goToFrameAction = makeAction(panel, "renderCatalogueGoToFrame", RenderCataloguePanel::tr("Go to Frame"));
    selectSourceAction = makeAction(panel, "renderCatalogueSelectSourceNode", RenderCataloguePanel::tr("Select Source Node"));
    exportAction = makeAction(panel, "renderCatalogueExportImage", RenderCataloguePanel::tr("Export Image..."));
    stopRenderingAction = makeAction(panel, "renderCatalogueStopRendering", RenderCataloguePanel::tr("Stop Rendering"));
    cancelSnapAction = makeAction(panel, "renderCatalogueCancelSnap", RenderCataloguePanel::tr("Cancel Snap"));
    deleteAction = makeAction(panel, "renderCatalogueDelete", RenderCataloguePanel::tr("Delete"));
    deleteAction->setShortcut(QKeySequence::Delete);
    deleteAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    view->addAction(deleteAction);
    deleteUnstarredAction = makeAction(panel, "renderCatalogueDeleteUnstarred", RenderCataloguePanel::tr("Delete Unstarred"));
    setAAction = makeAction(panel, "renderCatalogueSetAsA", RenderCataloguePanel::tr("Set as A"));
    setBAction = makeAction(panel, "renderCatalogueSetAsB", RenderCataloguePanel::tr("Set as B"));
    stopComparingAction = makeAction(panel, "renderCatalogueStopComparing", RenderCataloguePanel::tr("Stop Comparing"));
    showLiveInputAction = makeAction(panel, "renderCatalogueShowLiveInput", RenderCataloguePanel::tr("Show Live Input"));
    restoreGraphAction = makeAction(panel, "renderCatalogueRestoreGraph", RenderCataloguePanel::tr("Restore Graph"));
    restoreGraphAction->setToolTip(RenderCataloguePanel::tr("Compares the node graph with the one this snapshot was taken from, in the node graph's merge bar: restore, revert or remove changes one by one, or Take All to bring the whole graph back. Viewers are left as they are. Each pick is one undo step."));

    menu = new QMenu(panel);
    menu->setObjectName(str("renderCatalogueMenu"));
    menu->addAction(renameAction);
    menu->addAction(starAction);
    menu->addAction(notesAction);
    menu->addSeparator();
    menu->addAction(setAAction);
    menu->addAction(setBAction);
    menu->addAction(stopComparingAction);
    menu->addAction(showLiveInputAction);
    menu->addSeparator();
    menu->addAction(restoreGraphAction);
    menu->addAction(goToFrameAction);
    menu->addAction(selectSourceAction);
    menu->addAction(exportAction);
    menu->addSeparator();
    menu->addAction(stopRenderingAction);
    menu->addAction(cancelSnapAction);
    menu->addAction(deleteAction);
    menu->addAction(deleteUnstarredAction);
}

void
RenderCataloguePanel::Implementation::buildOptionsPopup()
{
    optionsPopup = new QFrame(panel, Qt::Popup);
    optionsPopup->setObjectName(str("renderCatalogueOptionsPopup"));
    optionsPopup->setFrameShape(QFrame::StyledPanel);
    QFormLayout* form = new QFormLayout(optionsPopup);
    form->setContentsMargins(8, 8, 8, 8);
    optionsAuto = new QCheckBox(RenderCataloguePanel::tr("Auto"), optionsPopup);
    optionsAuto->setObjectName(str("renderCatalogueOptionsAuto"));
    optionsLimit = new QDoubleSpinBox(optionsPopup);
    optionsLimit->setObjectName(str("renderCatalogueLimitSeconds"));
    optionsLimit->setRange(0., 3600.);
    optionsLimit->setDecimals(1);
    optionsLimit->setSingleStep(1.);
    optionsWait = new QDoubleSpinBox(optionsPopup);
    optionsWait->setObjectName(str("renderCatalogueWaitSeconds"));
    optionsWait->setRange(0., 3600.);
    optionsWait->setDecimals(1);
    optionsWait->setSingleStep(0.5);
    form->addRow(optionsAuto);
    form->addRow(RenderCataloguePanel::tr("Limit to One Snapshot Every N Seconds"), optionsLimit);
    form->addRow(RenderCataloguePanel::tr("Wait N Seconds After a Change"), optionsWait);

    QObject::connect(optionsAuto, &QCheckBox::toggled, panel, [this](bool on) {
        editAutoOptions([on](Serialization::CatalogueAutoOptions& o) { o.enabled = on; });
    });
    QObject::connect(optionsLimit, &QDoubleSpinBox::valueChanged, panel, [this](double v) {
        editAutoOptions([v](Serialization::CatalogueAutoOptions& o) { o.limitSeconds = v; });
    });
    QObject::connect(optionsWait, &QDoubleSpinBox::valueChanged, panel, [this](double v) {
        editAutoOptions([v](Serialization::CatalogueAutoOptions& o) { o.waitSeconds = v; });
    });
}

RenderCataloguePanel::RenderCataloguePanel(Gui* gui)
    : QWidget(gui)
    , PanelWidget(this, gui)
    , _imp(new Implementation(this, gui))
{
    setObjectName(str("renderCataloguePanel"));

    _imp->model = new CatalogueModel(this);
    _imp->filter = new CatalogueFilter(this);
    _imp->filter->setSourceModel(_imp->model);
    _imp->delegate = new CatalogueDelegate(this);
    _imp->model->renameEntry = [this](const std::string& id, const std::string& name) {
        const std::shared_ptr<RenderCatalogue> catalogue = _imp->model->catalogue();
        const bool ok = catalogue && catalogue->rename(id, name);
        _imp->reportSaveErrors();

        return ok;
    };
    _imp->delegate->isCollapsed = [this](const QModelIndex& index) { return _imp->isCollapsed(index); };
    _imp->delegate->toggleStar = [this](const QModelIndex& index) {
        const CatalogueEntry* entry = _imp->model->entryAt(_imp->filter->mapToSource(index).row());
        if (entry) {
            _imp->toggleStar(std::vector<CatalogueEntry>(1, *entry));
        }
    };

    _imp->buildUi();
    _imp->buildActions();
    _imp->buildOptionsPopup();
    _imp->notesPopup = new NotesPopup(this);
    _imp->notesPopup->save = [this](const std::string& id, const std::string& notes) {
        const std::shared_ptr<RenderCatalogue> catalogue = _imp->model->catalogue();
        CatalogueEntry entry;
        if (catalogue && catalogue->find(id, &entry) && (entry.notes != notes)) {
            catalogue->setNotes(id, notes);
            _imp->reportSaveErrors();
        }
    };

    _imp->publishTimer.setSingleShot(true);
    _imp->publishTimer.setInterval(0);
    QObject::connect(&_imp->publishTimer, &QTimer::timeout, this, [this]() { _imp->publishNow(); });
    _imp->messageTimer.setSingleShot(true);
    QObject::connect(&_imp->messageTimer, &QTimer::timeout, this, [this]() { _imp->showMessage(QString()); });
    _imp->tickTimer.setInterval(kTickMs);
    QObject::connect(&_imp->tickTimer, &QTimer::timeout, this, [this]() { _imp->tick(); });

    _imp->scheduler.reset(new AutoSnapScheduler(makeEventLoopAutoSnapTimer(this), [this]() {
        QString why;
        _imp->snap(true, &why); }, [this]() { return _imp->isGraphUnchanged(); }));

    QObject::connect(_imp->snapButton, &QToolButton::clicked, this, [this]() { snap(); });
    QObject::connect(_imp->snapAction, &QAction::triggered, this, [this]() { snap(); });
    QObject::connect(_imp->starredOnlyButton, &QToolButton::toggled, this, [this](bool on) {
        _imp->filter->setStarredOnly(on);
        _imp->publishState();
    });
    QObject::connect(_imp->showNonAutoButton, &QToolButton::toggled, this, [this](bool on) {
        _imp->filter->setNonAutoOnly(on);
        _imp->publishState();
    });
    QObject::connect(_imp->filterEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
        _imp->filter->setText(text);
        _imp->publishState();
    });
    QObject::connect(_imp->autoButton, &QToolButton::toggled, this, [this](bool on) {
        _imp->editAutoOptions([on](Serialization::CatalogueAutoOptions& o) { o.enabled = on; });
    });
    QObject::connect(_imp->optionsButton, &QToolButton::clicked, this, [this]() { _imp->openOptions(); });
    QObject::connect(_imp->catalogueRendersButton, &QToolButton::toggled, this, [this](bool on) {
        std::shared_ptr<RenderCatalogueJobs> j = _imp->jobs();
        if (j) {
            j->setEnabled(on);
        }
        _imp->publishState();
    });
    QObject::connect(_imp->confirmButton, &QPushButton::clicked, this, [this]() {
        const std::vector<std::string> ids = _imp->pendingUnstarred;
        _imp->dismissConfirm();
        _imp->deleteEntries(ids);
    });
    QObject::connect(_imp->confirmCancelButton, &QPushButton::clicked, this, [this]() { _imp->dismissConfirm(); });

    QObject::connect(_imp->renameAction, &QAction::triggered, this, [this]() {
        CatalogueEntry entry;
        if (_imp->currentEntry(&entry)) {
            const QModelIndex proxyIndex = _imp->filter->mapFromSource(_imp->model->index(_imp->model->rowOf(entry.id), 0));
            if (proxyIndex.isValid()) {
                _imp->view->edit(proxyIndex);
            }
        }
    });
    QObject::connect(_imp->starAction, &QAction::triggered, this, [this]() { _imp->toggleStar(_imp->selectedEntries()); });
    QObject::connect(_imp->notesAction, &QAction::triggered, this, [this]() { _imp->openNotes(); });
    QObject::connect(_imp->goToFrameAction, &QAction::triggered, this, [this]() { _imp->goToFrame(); });
    QObject::connect(_imp->selectSourceAction, &QAction::triggered, this, [this]() { _imp->selectSourceNode(); });
    QObject::connect(_imp->exportAction, &QAction::triggered, this, [this]() { _imp->exportImage(); });
    QObject::connect(_imp->stopRenderingAction, &QAction::triggered, this, [this]() {
        std::shared_ptr<RenderCatalogueJobs> j = _imp->jobs();
        ProgressPanel* progress = _imp->gui ? _imp->gui->getProgressPanel() : nullptr;
        for (const CatalogueEntry& e : _imp->selectedEntries()) {
            if (j && e.live && !_imp->isOwnSnap(e.id)) {
                // Through the render's task, as its Cancel button does, so the render ends as
                // Canceled rather than reported as a failure.
                const NodePtr node = _imp->sourceNode(e);
                const ProgressTaskInfoPtr task = (progress && node) ? progress->getTaskForNode(node) : ProgressTaskInfoPtr();
                if (task && !task->wasCanceled()) {
                    task->cancelTask(false, 1);
                }
                j->stopJob(e.id);
            }
        }
    });
    QObject::connect(_imp->cancelSnapAction, &QAction::triggered, this, [this]() {
        for (const CatalogueEntry& e : _imp->selectedEntries()) {
            if (e.live && _imp->isOwnSnap(e.id)) {
                _imp->cancelSnap(e.id);
            }
        }
    });
    QObject::connect(_imp->deleteAction, &QAction::triggered, this, [this]() {
        std::vector<std::string> ids;
        for (const CatalogueEntry& e : _imp->selectedEntries()) {
            ids.push_back(e.id);
        }
        _imp->deleteEntries(ids);
    });
    QObject::connect(_imp->deleteUnstarredAction, &QAction::triggered, this, [this]() { _imp->armDeleteUnstarred(); });
    QObject::connect(_imp->aButton, &QToolButton::clicked, this, [this]() { _imp->setSide(0); });
    QObject::connect(_imp->bButton, &QToolButton::clicked, this, [this]() { _imp->setSide(1); });
    QObject::connect(_imp->setAAction, &QAction::triggered, this, [this]() { _imp->setSide(0); });
    QObject::connect(_imp->setBAction, &QAction::triggered, this, [this]() { _imp->setSide(1); });
    QObject::connect(_imp->stopComparingAction, &QAction::triggered, this, [this]() { _imp->stopComparing(); });
    QObject::connect(_imp->showLiveInputAction, &QAction::triggered, this, [this]() { _imp->showLiveInput(); });
    QObject::connect(_imp->liveButton, &QToolButton::clicked, this, [this]() { _imp->showLiveInput(); });
    QObject::connect(_imp->restoreGraphAction, &QAction::triggered, this, [this]() { _imp->restoreGraph(); });

    QObject::connect(_imp->view, &QListView::customContextMenuRequested, this, [this](const QPoint& pos) {
        const QModelIndex index = _imp->view->indexAt(pos);
        QItemSelectionModel* selection = _imp->view->selectionModel();
        if (index.isValid() && !selection->isSelected(index)) {
            selection->select(index, QItemSelectionModel::ClearAndSelect);
        }
        if (index.isValid()) {
            selection->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
        }
        _imp->updateActions();
        _imp->menu->popup(_imp->view->viewport()->mapToGlobal(pos));
    });
    QObject::connect(_imp->menu, &QMenu::aboutToShow, this, [this]() { _imp->updateActions(); });
    QObject::connect(_imp->view->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this](const QItemSelection& selected, const QItemSelection& deselected) {
        for (const QModelIndex& i : selected.indexes()) {
            Q_EMIT _imp->delegate->sizeHintChanged(i);
        }
        for (const QModelIndex& i : deselected.indexes()) {
            Q_EMIT _imp->delegate->sizeHintChanged(i);
        }
        _imp->updateActions();
        _imp->publishState();
    });
    QObject::connect(_imp->filter, &QAbstractItemModel::rowsInserted, this, [this]() { _imp->publishState(); });
    QObject::connect(_imp->filter, &QAbstractItemModel::rowsRemoved, this, [this]() { _imp->publishState(); });
    QObject::connect(_imp->filter, &QAbstractItemModel::modelReset, this, [this]() { _imp->publishState(); });
    QObject::connect(_imp->filter, &QAbstractItemModel::dataChanged, this, [this]() { _imp->publishState(); });

    if (gui) {
        QObject::connect(gui, &Gui::activeViewerChanged, this, [this]() {
            _imp->bindViewer();
            _imp->updateSnapAvailability();
            _imp->publishState();
        });
        QObject::connect(gui, &Gui::viewersChanged, this, [this]() {
            _imp->bindViewer();
            _imp->updateSnapAvailability();
            _imp->publishState();
        });
    }
    // The app and its project are not set up until the Gui is built.
    QTimer::singleShot(0, this, [this]() {
        _imp->bindProject();
        _imp->bindViewer();
        _imp->updateSnapAvailability();
        const std::shared_ptr<RenderCatalogueJobs> j = _imp->jobs();
        if (j) {
            // A closed project drops its catalogue and a saved one moves it.
            QObject::connect(j.get(), &RenderCatalogueJobs::catalogueChanged, this, [this]() {
                const std::shared_ptr<RenderCatalogueJobs> current = _imp->jobs();
                const std::shared_ptr<RenderCatalogue> catalogue = current ? current->currentCatalogue() : std::shared_ptr<RenderCatalogue>();
                if (catalogue != _imp->model->catalogue()) {
                    _imp->bindCatalogue(catalogue);
                } }, Qt::QueuedConnection);
        }
    });
    _imp->tickTimer.start();
    _imp->updateActions();
    _imp->publishState();
}

// The children outlive this body and _imp; nothing they signal may reach the panel once it is going.
RenderCataloguePanel::~RenderCataloguePanel()
{
    _imp->publishTimer.stop();
    _imp->messageTimer.stop();
    _imp->tickTimer.stop();
    _imp->scheduler.reset();
    QObject::disconnect(_imp->staleConnection);
    QObject::disconnect(_imp->sceneConnection);
    if (_imp->project) {
        QObject::disconnect(_imp->project.data(), nullptr, this, nullptr);
    }
    if (_imp->model->catalogue()) {
        QObject::disconnect(_imp->model->catalogue().get(), nullptr, this, nullptr);
    }
    if (_imp->gui) {
        QObject::disconnect(_imp->gui, nullptr, this, nullptr);
    }
    const QList<QObject*> children = findChildren<QObject*>();
    for (QObject* child : children) {
        QObject::disconnect(child, nullptr, this, nullptr);
    }
}

bool
RenderCataloguePanel::viewEntry(const QString& entryId)
{
    const std::shared_ptr<RenderCatalogue> catalogue = _imp->ensureCatalogue();
    CatalogueEntry entry;
    if (!catalogue || !catalogue->find(entryId.toStdString(), &entry) || !Implementation::isComparable(entry)) {
        _imp->showMessage(tr("Select a finished snapshot to view."));

        return false;
    }
    ViewerTab* tab = _imp->compareTab();
    _imp->viewEntry(tab, entry.id);

    return tab != nullptr;
}

void
RenderCataloguePanel::toggleViewer(ViewerTab* tab)
{
    _imp->toggleViewer(tab);
}

void
RenderCataloguePanel::toggleViewerSnapshot()
{
    _imp->toggleViewer(nullptr);
}

bool
RenderCataloguePanel::snap()
{
    QString why;
    if (!_imp->snap(false, &why)) {
        _imp->showMessage(why);

        return false;
    }

    return true;
}

void
RenderCataloguePanel::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    _imp->tick();
}

void
RenderCataloguePanel::hideEvent(QHideEvent* e)
{
    QWidget::hideEvent(e);
    _imp->publishState();
}

bool
RenderCataloguePanel::eventFilter(QObject* watched,
                                  QEvent* e)
{
    if (_imp && _imp->view && (watched == _imp->view->viewport())) {
        if (e->type() == QEvent::MouseMove) {
            const QModelIndex index = _imp->view->indexAt(static_cast<QMouseEvent*>(e)->position().toPoint());
            _imp->setHovered(index.isValid() ? index.data(eEntryRoleId).toString().toStdString() : std::string());
        } else if (e->type() == QEvent::Leave) {
            _imp->setHovered(std::string());
        } else if (e->type() == QEvent::MouseButtonDblClick) {
            const QMouseEvent* mouse = static_cast<QMouseEvent*>(e);
            const QPoint at = mouse->position().toPoint();
            const QModelIndex index = _imp->view->indexAt(at);
            const QRect item = _imp->view->visualRect(index);
            const bool onStar = index.isValid() && !_imp->isCollapsed(index) && CatalogueDelegate::starRect(item).contains(at);
            if ((mouse->button() == Qt::LeftButton) && index.isValid() && !onStar) {
                viewEntry(index.data(eEntryRoleId).toString());
            }
        }
    }

    return QWidget::eventFilter(watched, e);
}

void
RenderCataloguePanel::enterEvent(QEnterEvent* e)
{
    enterEventBase();
    QWidget::enterEvent(e);
}

void
RenderCataloguePanel::leaveEvent(QEvent* e)
{
    leaveEventBase();
    QWidget::leaveEvent(e);
}

void
RenderCataloguePanel::keyPressEvent(QKeyEvent* e)
{
    handleUnCaughtKeyPressEvent(e);
    QWidget::keyPressEvent(e);
}

void
RenderCataloguePanel::keyReleaseEvent(QKeyEvent* e)
{
    handleUnCaughtKeyUpEvent(e);
    QWidget::keyReleaseEvent(e);
}

void
RenderCataloguePanel::mousePressEvent(QMouseEvent* e)
{
    takeClickFocus();
    QWidget::mousePressEvent(e);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_RenderCataloguePanel.cpp"
