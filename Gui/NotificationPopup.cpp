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

#include "NotificationPopup.h"

#include <algorithm> // min, max
#include <deque>
#include <set>

#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariant>

#include "Engine/AppManager.h"
#include "Engine/NotificationCenter.h"

#include "Gui/Button.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h" // appPTR
#include "Gui/GuiDefines.h"
#include "Gui/ThemedIcon.h"

NATRON_NAMESPACE_ENTER

namespace {

// Rebuilding up to NotificationCenter::kMaxEntries rows per post would stall the interface during a
// burst of posts, so changes are gathered and the list is rebuilt at most this often.
const int kRebuildIntervalMs = 100;

ThemedIcon::MessageGlyphEnum
glyphForSeverity(NotificationSeverityEnum severity)
{
    switch (severity) {
    case eNotificationSeverityInfo:
        break;
    case eNotificationSeverityWarning:
        return ThemedIcon::eMessageGlyphWarning;
    case eNotificationSeverityError:
        return ThemedIcon::eMessageGlyphError;
    }

    return ThemedIcon::eMessageGlyphInformation;
}

QWidget*
createRow(const Notification& entry,
          QWidget* parent)
{
    QFrame* row = new QFrame(parent);

    row->setObjectName(QString::fromUtf8("notificationRow"));
    row->setProperty("notificationId", QVariant::fromValue<quint64>(entry.id));
    row->setFrameShape(QFrame::StyledPanel);

    QHBoxLayout* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(TO_DPIX(6), TO_DPIX(4), TO_DPIX(6), TO_DPIX(4));
    rowLayout->setSpacing(TO_DPIX(6));

    const int iconSize = TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE);
    QLabel* icon = new QLabel(row);
    icon->setObjectName(QString::fromUtf8("notificationSeverityIcon"));
    ThemedIcon::setLabelIcon(icon, ThemedIcon::messageIcon(glyphForSeverity(entry.severity), iconSize), iconSize);
    icon->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
    rowLayout->addWidget(icon, 0, Qt::AlignTop);

    QVBoxLayout* textLayout = new QVBoxLayout();
    textLayout->setContentsMargins(0, 0, 0, 0);
    textLayout->setSpacing(TO_DPIX(2));
    rowLayout->addLayout(textLayout, 1);

    QHBoxLayout* header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(TO_DPIX(6));
    textLayout->addLayout(header);

    QLabel* title = new QLabel(entry.title, row);
    title->setObjectName(QString::fromUtf8("notificationTitle"));
    title->setTextFormat(Qt::PlainText);
    title->setWordWrap(true);
    QFont titleFont = title->font();
    titleFont.setBold(true);
    title->setFont(titleFont);
    header->addWidget(title, 1);

    if (entry.count > 1) {
        QLabel* count = new QLabel(QString(QChar(0x00D7)) + QString::number(entry.count), row);
        count->setObjectName(QString::fromUtf8("notificationCount"));
        count->setTextFormat(Qt::PlainText);
        header->addWidget(count, 0);
    }

    QLabel* time = new QLabel(entry.time.toLocalTime().toString(QString::fromUtf8("HH:mm:ss")), row);
    time->setObjectName(QString::fromUtf8("notificationTime"));
    time->setTextFormat(Qt::PlainText);
    header->addWidget(time, 0);

    QLabel* message = new QLabel(entry.message, row);
    message->setObjectName(QString::fromUtf8("notificationMessage"));
    message->setTextFormat(entry.isHtml ? Qt::RichText : Qt::PlainText);
    message->setWordWrap(true);
    message->setOpenExternalLinks(false);
    message->setTextInteractionFlags(Qt::NoTextInteraction);
    textLayout->addWidget(message);

    return row;
}

} // anon namespace

NotificationPopup::NotificationPopup(Gui* gui,
                                     QWidget* parent)
    : QFrame(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus)
    , _gui(gui)
    , _anchor()
    , _scroll(0)
    , _content(0)
    , _contentLayout(0)
    , _rows()
    , _buttonRow(0)
    , _emptyLabel(0)
    , _rebuildTimer(0)
{
    setObjectName(QString::fromUtf8("notificationPopup"));
    setAttribute(Qt::WA_ShowWithoutActivating);
    setFocusPolicy(Qt::NoFocus);
    setFrameShape(QFrame::StyledPanel);
    setMaximumSize(TO_DPIX(kMaxWidth), TO_DPIX(kMaxHeight));

    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(TO_DPIX(6), TO_DPIX(6), TO_DPIX(6), TO_DPIX(6));
    mainLayout->setSpacing(TO_DPIX(6));

    _scroll = new QScrollArea(this);
    _scroll->setObjectName(QString::fromUtf8("notificationList"));
    _scroll->setWidgetResizable(true);
    _scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _scroll->setFocusPolicy(Qt::NoFocus);
    mainLayout->addWidget(_scroll, 1);

    _content = new QWidget();
    _content->setObjectName(QString::fromUtf8("notificationListContent"));
    _contentLayout = new QVBoxLayout(_content);
    _contentLayout->setContentsMargins(0, 0, 0, 0);
    _contentLayout->setSpacing(TO_DPIX(4));
    _contentLayout->addStretch(1);
    _scroll->setWidget(_content);

    _emptyLabel = new QLabel(tr("No notifications."), this);
    _emptyLabel->setObjectName(QString::fromUtf8("notificationEmptyLabel"));
    _emptyLabel->setAlignment(Qt::AlignCenter);
    mainLayout->addWidget(_emptyLabel);

    _buttonRow = new QWidget(this);
    QHBoxLayout* buttons = new QHBoxLayout(_buttonRow);
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(TO_DPIX(6));

    Button* markAllRead = new Button(tr("Mark All Read"), _buttonRow);
    markAllRead->setObjectName(QString::fromUtf8("notificationMarkAllRead"));
    markAllRead->setFocusPolicy(Qt::NoFocus);
    buttons->addWidget(markAllRead);

    Button* clearButton = new Button(tr("Clear"), _buttonRow);
    clearButton->setObjectName(QString::fromUtf8("notificationClear"));
    clearButton->setFocusPolicy(Qt::NoFocus);
    buttons->addWidget(clearButton);

    buttons->addStretch(1);

    Button* showErrorLog = new Button(tr("Show Error Log"), _buttonRow);
    showErrorLog->setObjectName(QString::fromUtf8("notificationShowErrorLog"));
    showErrorLog->setFocusPolicy(Qt::NoFocus);
    buttons->addWidget(showErrorLog);

    mainLayout->addWidget(_buttonRow);

    QObject::connect(markAllRead, &QPushButton::clicked, this, &NotificationPopup::onMarkAllReadClicked);
    QObject::connect(clearButton, &QPushButton::clicked, this, &NotificationPopup::onClearClicked);
    QObject::connect(showErrorLog, &QPushButton::clicked, this, &NotificationPopup::onShowErrorLogClicked);

    _rebuildTimer = new QTimer(this);
    _rebuildTimer->setSingleShot(true);
    _rebuildTimer->setInterval(kRebuildIntervalMs);
    QObject::connect(_rebuildTimer, &QTimer::timeout, this, &NotificationPopup::rebuild);

    QObject::connect(&appPTR->getNotificationCenter(), &NotificationCenter::changed, this, &NotificationPopup::onCenterChanged, Qt::QueuedConnection);
}

NotificationPopup::~NotificationPopup()
{
}

void
NotificationPopup::showAbove(QWidget* anchor)
{
    _anchor = anchor;
    appPTR->getNotificationCenter().markAllRead();
    rebuild();
    show();
}

void
NotificationPopup::onCenterChanged()
{
    if (!isVisible() || _rebuildTimer->isActive()) {
        return;
    }
    _rebuildTimer->start();
}

void
NotificationPopup::rebuild()
{
    _rebuildTimer->stop();

    NotificationCenter& center = appPTR->getNotificationCenter();
    if (isVisible()) {
        center.markAllRead();
    }
    const std::deque<Notification> entries = center.entries();

    const int scrollValue = _scroll->verticalScrollBar()->value();

    // Rows whose notification is unchanged are kept, so opening the popup or a single post does not
    // recreate up to NotificationCenter::kMaxEntries widgets.
    std::set<quint64> live;
    for (const Notification& entry : entries) {
        live.insert(entry.id);
    }
    for (std::map<quint64, Row>::iterator it = _rows.begin(); it != _rows.end();) {
        if (live.count(it->first) == 0) {
            delete it->second.widget;
            it = _rows.erase(it);
        } else {
            ++it;
        }
    }

    while (QLayoutItem* item = _contentLayout->takeAt(0)) {
        delete item;
    }
    for (std::deque<Notification>::const_reverse_iterator it = entries.rbegin(); it != entries.rend(); ++it) {
        std::map<quint64, Row>::iterator found = _rows.find(it->id);
        if (found != _rows.end() && (found->second.count != it->count || found->second.time != it->time)) {
            delete found->second.widget;
            _rows.erase(found);
            found = _rows.end();
        }
        if (found == _rows.end()) {
            Row row;
            row.widget = createRow(*it, _content);
            row.count = it->count;
            row.time = it->time;
            found = _rows.insert(std::make_pair(it->id, row)).first;
        }
        _contentLayout->addWidget(found->second.widget);
    }
    _contentLayout->addStretch(1);

    _scroll->setVisible(!entries.empty());
    _emptyLabel->setVisible(entries.empty());

    fitAndAnchor();
    _scroll->verticalScrollBar()->setValue(scrollValue);
}

void
NotificationPopup::fitAndAnchor()
{
    ensurePolished();

    const int maxWidth = TO_DPIX(kMaxWidth);
    const int maxHeight = TO_DPIX(kMaxHeight);

    int popupHeight = maxHeight;
    if (_scroll->isVisibleTo(this)) {
        const QMargins margins = layout()->contentsMargins();
        const int contentWidth = maxWidth - margins.left() - margins.right() - 2 * _scroll->frameWidth() - _scroll->verticalScrollBar()->sizeHint().width();
        const int contentHeight = _content->hasHeightForWidth() ? _content->heightForWidth(contentWidth) : _content->sizeHint().height();
        const int chrome = margins.top() + margins.bottom() + layout()->spacing() + _buttonRow->sizeHint().height() + 2 * _scroll->frameWidth() + 2 * frameWidth();
        popupHeight = std::min(maxHeight, contentHeight + chrome);
    } else {
        popupHeight = std::min(maxHeight, sizeHint().height());
    }
    resize(maxWidth, popupHeight);

    if (!_anchor) {
        return;
    }
    const QPoint anchorTopRight = _anchor->mapToGlobal(QPoint(_anchor->width(), 0));
    QPoint topLeft(anchorTopRight.x() - width(), anchorTopRight.y() - popupHeight);
    if (QScreen* screen = _anchor->screen()) {
        const QRect available = screen->availableGeometry();
        topLeft.setX(std::max(available.left(), std::min(topLeft.x(), available.right() + 1 - width())));
        topLeft.setY(std::max(available.top(), std::min(topLeft.y(), available.bottom() + 1 - popupHeight)));
    }
    move(topLeft);
}

void
NotificationPopup::onMarkAllReadClicked()
{
    appPTR->getNotificationCenter().markAllRead();
}

void
NotificationPopup::onClearClicked()
{
    appPTR->getNotificationCenter().clear();
}

void
NotificationPopup::onShowErrorLogClicked()
{
    if (_gui) {
        _gui->showErrorLog();
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_NotificationPopup.cpp"
