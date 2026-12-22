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

#include "Gui/MessagesPanel.h"

#include <deque>
#include <map>
#include <set>

#include <QComboBox>
#include <QDate>
#include <QDateTime>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollArea>
#include <QStringList>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariant>

#include "Engine/AppManager.h"
#include "Engine/NotificationCenter.h"

#include "Gui/Button.h"
#include "Gui/Gui.h"
#include "Gui/GuiApplicationManager.h" // appPTR
#include "Gui/GuiDefines.h"
#include "Gui/NotificationToasts.h"
#include "Gui/ThemedIcon.h"

NATRON_NAMESPACE_ENTER

namespace {

const int kAccentWidth = 4;
// Matches the border-radius of the rows in mainstyle.qss.
const double kCornerRadius = 6.0;

QString
str(const char* s)
{
    return QString::fromUtf8(s);
}

const char*
severityKey(NotificationSeverityEnum severity)
{
    switch (severity) {
    case eNotificationSeverityInfo:
        break;
    case eNotificationSeverityWarning:
        return "warning";
    case eNotificationSeverityError:
        return "error";
    }

    return "info";
}

QString
timeText(const QDateTime& time)
{
    if (time.date() == QDate::currentDate()) {
        return time.toString(str("HH:mm:ss"));
    }

    return time.toString(str("yyyy-MM-dd HH:mm:ss"));
}

void
makeWrapping(QLabel* label)
{
    label->setWordWrap(true);
    // Ignored horizontally so that a long unbroken word never widens the list past the pane.
    QSizePolicy policy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    policy.setHeightForWidth(true);
    label->setSizePolicy(policy);
}

class MessagesRow
    : public QFrame {
public:
    MessagesRow(const Notification& entry,
                QWidget* parent)
        : QFrame(parent)
        , _severity(entry.severity)
        , _searchText()
        , _countLabel(0)
        , _timeLabel(0)
    {
        setObjectName(str("messagesRow"));
        setProperty("notificationId", QVariant::fromValue<quint64>(entry.id));
        setProperty("severity", str(severityKey(entry.severity)));

        const QString plainMessage = entry.isHtml ? QTextDocumentFragment::fromHtml(entry.message).toPlainText() : entry.message;
        _searchText = entry.title + QLatin1Char('\n') + plainMessage;

        QHBoxLayout* mainLayout = new QHBoxLayout(this);
        mainLayout->setContentsMargins(TO_DPIX(kAccentWidth + 8), TO_DPIY(6), TO_DPIX(8), TO_DPIY(6));
        mainLayout->setSpacing(TO_DPIX(8));

        const int iconSize = TO_DPIX(NATRON_SMALL_BUTTON_ICON_SIZE);
        QLabel* icon = new QLabel(this);
        icon->setObjectName(str("messagesRowIcon"));
        icon->setFixedSize(iconSize, iconSize);
        icon->setPixmap(ThemedIcon::cachedPixmap(str(notificationSeverityIconPath(_severity)), iconSize, notificationSeverityColor(_severity), devicePixelRatioF()));
        mainLayout->addWidget(icon, 0, Qt::AlignTop);

        QVBoxLayout* textLayout = new QVBoxLayout();
        textLayout->setContentsMargins(0, 0, 0, 0);
        textLayout->setSpacing(TO_DPIY(2));
        mainLayout->addLayout(textLayout, 1);

        QHBoxLayout* header = new QHBoxLayout();
        header->setContentsMargins(0, 0, 0, 0);
        header->setSpacing(TO_DPIX(8));
        textLayout->addLayout(header);

        QLabel* title = new QLabel(entry.title, this);
        title->setObjectName(str("messagesRowTitle"));
        title->setTextFormat(Qt::PlainText);
        title->setTextInteractionFlags(Qt::TextSelectableByMouse);
        makeWrapping(title);
        QFont titleFont = title->font();
        titleFont.setBold(true);
        title->setFont(titleFont);
        header->addWidget(title, 1);

        _countLabel = new QLabel(this);
        _countLabel->setObjectName(str("messagesRowCount"));
        _countLabel->setTextFormat(Qt::PlainText);
        header->addWidget(_countLabel, 0, Qt::AlignTop);

        _timeLabel = new QLabel(this);
        _timeLabel->setObjectName(str("messagesRowTime"));
        _timeLabel->setTextFormat(Qt::PlainText);
        header->addWidget(_timeLabel, 0, Qt::AlignTop);

        QLabel* message = new QLabel(this);
        message->setObjectName(str("messagesRowMessage"));
        message->setTextFormat(entry.isHtml ? Qt::RichText : Qt::PlainText);
        message->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
        message->setOpenExternalLinks(true);
        makeWrapping(message);
        message->setText(entry.message);
        message->setVisible(!entry.message.isEmpty());
        textLayout->addWidget(message);

        setOccurrences(entry.count, entry.time);
    }

    void setOccurrences(int count,
                        const QDateTime& time)
    {
        _countLabel->setText((count > 1) ? (QString(QChar(0x00D7)) + QString::number(count)) : QString());
        _countLabel->setVisible(count > 1);
        _timeLabel->setText(timeText(time));
        _timeLabel->setToolTip(time.toString(Qt::ISODate));
    }

    bool matches(NotificationSeverityEnum minSeverity,
                 const QStringList& words) const
    {
        if (_severity < minSeverity) {
            return false;
        }
        for (const QString& word : words) {
            if (!_searchText.contains(word, Qt::CaseInsensitive)) {
                return false;
            }
        }

        return true;
    }

protected:
    void paintEvent(QPaintEvent* e) override
    {
        QFrame::paintEvent(e);

        QPainterPath row;
        row.addRoundedRect(QRectF(rect()), kCornerRadius, kCornerRadius);
        QPainterPath strip;
        strip.addRect(QRectF(0, 0, TO_DPIX(kAccentWidth), height()));

        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillPath(row.intersected(strip), notificationSeverityColor(_severity));
    }

private:
    NotificationSeverityEnum _severity;
    QString _searchText;
    QLabel* _countLabel;
    QLabel* _timeLabel;
};

} // anon namespace

struct MessagesPanel::Implementation {
    MessagesPanel* panel;
    QComboBox* severityFilter;
    QLineEdit* textFilter;
    QLabel* status;
    QScrollArea* scroll;
    QWidget* list;
    QVBoxLayout* listLayout;
    QLabel* empty;
    QTimer refreshTimer;
    std::map<quint64, MessagesRow*> rows;
    bool dirty;

    explicit Implementation(MessagesPanel* p)
        : panel(p)
        , severityFilter(0)
        , textFilter(0)
        , status(0)
        , scroll(0)
        , list(0)
        , listLayout(0)
        , empty(0)
        , refreshTimer()
        , rows()
        , dirty(true)
    {
    }

    void scheduleRefresh()
    {
        if (!refreshTimer.isActive()) {
            refreshTimer.start();
        }
    }

    void refresh();

    void applyFilters();
};

void
MessagesPanel::Implementation::refresh()
{
    refreshTimer.stop();
    // Hidden panels catch up when shown, so a burst of posts costs nothing while the panel is closed.
    if (!panel->isVisible()) {
        dirty = true;

        return;
    }
    dirty = false;

    const std::deque<Notification> entries = appPTR->getNotificationCenter().entries();
    std::set<quint64> ids;
    for (const Notification& entry : entries) {
        ids.insert(entry.id);
    }
    for (std::map<quint64, MessagesRow*>::iterator it = rows.begin(); it != rows.end();) {
        if (ids.count(it->first) == 0) {
            delete it->second;
            it = rows.erase(it);
        } else {
            ++it;
        }
    }
    // Ids only grow, so a row created now is newer than every row already listed.
    for (const Notification& entry : entries) {
        const std::map<quint64, MessagesRow*>::iterator found = rows.find(entry.id);
        if (found != rows.end()) {
            found->second->setOccurrences(entry.count, entry.time);
        } else {
            MessagesRow* row = new MessagesRow(entry, list);
            rows[entry.id] = row;
            listLayout->insertWidget(0, row);
        }
    }
    applyFilters();
}

void
MessagesPanel::Implementation::applyFilters()
{
    NotificationSeverityEnum minSeverity = eNotificationSeverityInfo;
    switch (severityFilter->currentIndex()) {
    case 1:
        minSeverity = eNotificationSeverityWarning;
        break;
    case 2:
        minSeverity = eNotificationSeverityError;
        break;
    default:
        break;
    }
    const QStringList words = textFilter->text().split(QLatin1Char(' '), Qt::SkipEmptyParts);

    int shown = 0;
    for (std::map<quint64, MessagesRow*>::iterator it = rows.begin(); it != rows.end(); ++it) {
        const bool visible = it->second->matches(minSeverity, words);
        it->second->setVisible(visible);
        if (visible) {
            ++shown;
        }
    }
    const int total = (int)rows.size();

    empty->setText((total == 0) ? MessagesPanel::tr("No messages") : MessagesPanel::tr("No messages match the filters"));
    empty->setVisible(shown == 0);
    status->setText((shown == total) ? MessagesPanel::tr("%n message(s)", "", total) : MessagesPanel::tr("%1 of %n message(s)", "", total).arg(shown));
    panel->setProperty("natronMessagesShown", shown);
    panel->setProperty("natronMessagesTotal", total);
}

MessagesPanel::MessagesPanel(Gui* gui)
    : QWidget(gui)
    , PanelWidget(this, gui)
    , _imp(new Implementation(this))
{
    setObjectName(str("messagesPanel"));

    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    QWidget* toolbar = new QWidget(this);
    toolbar->setObjectName(str("messagesToolbar"));
    // The toolbar never sets the panel's minimum width, so the panel fits narrow panes.
    toolbar->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    QHBoxLayout* toolbarLayout = new QHBoxLayout(toolbar);
    toolbarLayout->setContentsMargins(TO_DPIX(4), TO_DPIY(4), TO_DPIX(4), TO_DPIY(4));
    toolbarLayout->setSpacing(TO_DPIX(4));
    mainLayout->addWidget(toolbar);

    _imp->severityFilter = new QComboBox(toolbar);
    _imp->severityFilter->setObjectName(str("messagesSeverityFilter"));
    _imp->severityFilter->addItem(tr("All"));
    _imp->severityFilter->addItem(tr("Warnings and Errors"));
    _imp->severityFilter->addItem(tr("Errors"));
    _imp->severityFilter->setToolTip(tr("The least severe messages listed."));
    toolbarLayout->addWidget(_imp->severityFilter);

    _imp->textFilter = new QLineEdit(toolbar);
    _imp->textFilter->setObjectName(str("messagesTextFilter"));
    _imp->textFilter->setPlaceholderText(tr("Filter"));
    _imp->textFilter->setToolTip(tr("Lists the messages whose title or text holds every word typed."));
    _imp->textFilter->setClearButtonEnabled(true);
    _imp->textFilter->setMinimumWidth(TO_DPIX(60));
    _imp->textFilter->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    toolbarLayout->addWidget(_imp->textFilter, 1);

    _imp->status = new QLabel(toolbar);
    _imp->status->setObjectName(str("messagesStatus"));
    toolbarLayout->addWidget(_imp->status);

    Button* clear = new Button(tr("Clear"), toolbar);
    clear->setObjectName(str("messagesClear"));
    clear->setToolTip(tr("Removes every message of the session, here and in the notification history."));
    toolbarLayout->addWidget(clear);

    Button* showLog = new Button(tr("Show Error Log"), toolbar);
    showLog->setObjectName(str("messagesShowErrorLog"));
    showLog->setToolTip(tr("Opens the error log."));
    toolbarLayout->addWidget(showLog);

    _imp->scroll = new QScrollArea(this);
    _imp->scroll->setObjectName(str("messagesScroll"));
    _imp->scroll->setFrameShape(QFrame::NoFrame);
    _imp->scroll->setWidgetResizable(true);
    _imp->scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mainLayout->addWidget(_imp->scroll, 1);

    _imp->list = new QWidget(_imp->scroll);
    _imp->list->setObjectName(str("messagesList"));
    _imp->listLayout = new QVBoxLayout(_imp->list);
    _imp->listLayout->setContentsMargins(TO_DPIX(6), TO_DPIY(6), TO_DPIX(6), TO_DPIY(6));
    _imp->listLayout->setSpacing(TO_DPIY(6));
    _imp->empty = new QLabel(_imp->list);
    _imp->empty->setObjectName(str("messagesEmpty"));
    _imp->empty->setAlignment(Qt::AlignCenter);
    _imp->listLayout->addWidget(_imp->empty);
    _imp->listLayout->addStretch(1);
    _imp->scroll->setWidget(_imp->list);

    _imp->refreshTimer.setSingleShot(true);
    _imp->refreshTimer.setInterval(0);
    QObject::connect(&_imp->refreshTimer, &QTimer::timeout, this, [this]() { _imp->refresh(); });

    QObject::connect(&appPTR->getNotificationCenter(), &NotificationCenter::changed, this, [this]() { _imp->scheduleRefresh(); }, Qt::QueuedConnection);
    QObject::connect(_imp->severityFilter, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() { _imp->applyFilters(); });
    QObject::connect(_imp->textFilter, &QLineEdit::textChanged, this, [this]() { _imp->applyFilters(); });
    QObject::connect(clear, &QPushButton::clicked, this, []() {
        appPTR->getNotificationCenter().clear();
    });
    QObject::connect(showLog, &QPushButton::clicked, this, [this]() {
        getGui()->showErrorLog();
    });
}

MessagesPanel::~MessagesPanel()
{
}

void
MessagesPanel::enterEvent(QEnterEvent* e)
{
    enterEventBase();
    QWidget::enterEvent(e);
}

void
MessagesPanel::leaveEvent(QEvent* e)
{
    leaveEventBase();
    QWidget::leaveEvent(e);
}

void
MessagesPanel::keyPressEvent(QKeyEvent* e)
{
    handleUnCaughtKeyPressEvent(e);
    QWidget::keyPressEvent(e);
}

void
MessagesPanel::keyReleaseEvent(QKeyEvent* e)
{
    handleUnCaughtKeyUpEvent(e);
    QWidget::keyReleaseEvent(e);
}

void
MessagesPanel::mousePressEvent(QMouseEvent* e)
{
    takeClickFocus();
    QWidget::mousePressEvent(e);
}

void
MessagesPanel::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    if (_imp->dirty) {
        _imp->refresh();
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_MessagesPanel.cpp"
