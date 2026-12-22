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

#include "NotificationToasts.h"

#include <algorithm> // min, max
#include <cmath> // ceil
#include <memory>
#include <set>
#include <vector>

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QChildEvent>
#include <QEasingCurve>
#include <QEnterEvent>
#include <QFont>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QStatusBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextOption>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariant>
#include <QVariantAnimation>
#include <QWheelEvent>

#include "Engine/AppManager.h"

#include "Gui/Button.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h" // appPTR
#include "Gui/GuiDefines.h"
#include "Gui/ThemedIcon.h"

NATRON_NAMESPACE_ENTER

namespace {

const int kCardWidth = 360;
const int kCardGap = 10;
const int kWindowMargin = 12;
const int kShadowMargin = 14;
const int kShadowOffset = 3;
const int kShadowAlpha = 110;
const int kAccentWidth = 4;
const int kCollapsedLines = 6;
// Matches the border-radius of the cards in mainstyle.qss.
const double kCornerRadius = 8.0;

const int kFadeMs = 180;
const int kSlideMs = 180;
const int kSlideDistance = 24;
const int kAgeIntervalMs = 15000;
const int kInfoTimeoutMs = 6000;
const int kWarningTimeoutMs = 10000;
const int kWheelStep = 120;

// The newest notification any window has shown. A window opened later starts after it instead of
// raising toasts for the whole session again.
quint64 newestShownId = 0;

QString
countText(int count)
{
    return QString(QChar(0x00D7)) + QString::number(count);
}

QString
ageText(const QDateTime& time)
{
    const qint64 minutes = time.secsTo(QDateTime::currentDateTime()) / 60;

    if (minutes < 1) {
        return NotificationToasts::tr("now");
    }
    if (minutes < 60) {
        return NotificationToasts::tr("%1 min").arg(minutes);
    }
    if (minutes < 24 * 60) {
        return NotificationToasts::tr("%1 h").arg(minutes / 60);
    }

    return NotificationToasts::tr("%1 d").arg(minutes / (24 * 60));
}

Button*
createFlatButton(const QString& text,
                 const char* objectName,
                 QWidget* parent)
{
    Button* button = new Button(text, parent);

    button->setObjectName(QString::fromUtf8(objectName));
    button->setFocusPolicy(Qt::NoFocus);

    return button;
}

/**
 * @brief Cuts doc after maxLines laid out lines, ending it with an ellipsis. The text that stays keeps
 * its formatting.
 * @returns false, leaving doc as it is, when it has no more lines than that.
 **/
bool
elideDocument(QTextDocument* doc,
              int maxLines)
{
    // QTextDocument lays out lazily; asking for the size makes the lines of every block valid.
    doc->documentLayout()->documentSize();

    int lines = 0;
    int lineStart = 0;
    int lineEnd = 0;
    bool endsBlock = false;

    for (QTextBlock block = doc->begin(); block.isValid(); block = block.next()) {
        const QTextLayout* layout = block.layout();
        const int count = layout ? layout->lineCount() : 0;
        for (int i = 0; i < count; ++i) {
            if (lines == maxLines) {
                int end = lineEnd;
                while ((end > lineStart) && doc->characterAt(end - 1).isSpace()) {
                    --end;
                }
                if (!endsBlock) {
                    // Makes room for the ellipsis on a full line.
                    end = std::max(lineStart, end - 3);
                }
                QTextCursor cursor(doc);
                cursor.setPosition(end);
                cursor.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
                cursor.removeSelectedText();
                cursor.insertText(QString(QChar(0x2026)));

                return true;
            }
            const QTextLine line = layout->lineAt(i);
            lineStart = block.position() + line.textStart();
            lineEnd = lineStart + line.textLength();
            endsBlock = (i + 1 == count);
            ++lines;
        }
    }

    return false;
}

} // anon namespace

const char*
notificationSeverityIconPath(NotificationSeverityEnum severity)
{
    switch (severity) {
    case eNotificationSeverityInfo:
        break;
    case eNotificationSeverityWarning:
        return NATRON_ICONS_PATH "lucide/triangle-alert.svg";
    case eNotificationSeverityError:
        return NATRON_ICONS_PATH "lucide/circle-x.svg";
    }

    return NATRON_ICONS_PATH "lucide/info.svg";
}

QColor
notificationSeverityColor(NotificationSeverityEnum severity)
{
    switch (severity) {
    case eNotificationSeverityInfo:
        break;
    case eNotificationSeverityWarning:
        return QColor(245, 165, 20);
    case eNotificationSeverityError:
        return QColor(230, 60, 50);
    }

    return QColor(75, 155, 235);
}

class NotificationShadow
    : public QWidget {
public:
    explicit NotificationShadow(QWidget* window)
        : QWidget(window)
        , _opacity(1.0)
    {
        setObjectName(QString::fromUtf8("notificationToastShadow"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
    }

    void setOpacity(double opacity)
    {
        _opacity = opacity;
        update();
    }

private:
    virtual void paintEvent(QPaintEvent* /*e*/) OVERRIDE FINAL
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);

        // The layers add up towards the card, which gives the falloff of a blur without filtering
        // an image on every repaint.
        const int margin = std::max(1, (int)TO_DPIX(kShadowMargin));
        const int offset = std::min(margin, (int)TO_DPIY(kShadowOffset));
        const QRectF card = QRectF(rect()).adjusted(margin, margin, -margin, -margin);
        for (int i = 1; i <= margin; ++i) {
            const double spread = margin - i;
            const double weight = 2.0 * i / (margin * (margin + 1.0));
            p.setBrush(QColor(0, 0, 0, (int)std::ceil(kShadowAlpha * weight * _opacity)));
            const QRectF layer = card.adjusted(-spread, offset - spread, spread, std::min((double)margin, offset + spread));
            p.drawRoundedRect(layer, kCornerRadius + spread, kCornerRadius + spread);
        }
    }

    double _opacity;
};

/**
 * @brief A word wrapped label cut after a number of lines. text() is always the whole message.
 **/
class NotificationMessageLabel
    : public QLabel {
public:
    NotificationMessageLabel(const QString& text,
                             bool isHtml,
                             QWidget* parent)
        : QLabel(parent)
        , _maxLines(kCollapsedLines)
        , _doc()
        , _docWidth(-1)
        , _docLines(-1)
        , _docElided(false)
    {
        setTextFormat(isHtml ? Qt::RichText : Qt::PlainText);
        setTextInteractionFlags(Qt::NoTextInteraction);
        // Also makes the label's size policy depend on its width.
        setWordWrap(true);
        setText(text);
    }

    void setMaxLines(int maxLines)
    {
        if (_maxLines == maxLines) {
            return;
        }
        _maxLines = maxLines;
        updateGeometry();
        update();
    }

    int heightForLines(int width,
                       int maxLines,
                       bool* elided = nullptr) const
    {
        const QTextDocument& doc = documentFor(width, maxLines);
        if (elided) {
            *elided = _docElided;
        }

        return (int)std::ceil(doc.size().height());
    }

    virtual int heightForWidth(int width) const OVERRIDE FINAL
    {
        return heightForLines(width, _maxLines);
    }

    virtual QSize sizeHint() const OVERRIDE FINAL
    {
        const int width = TO_DPIX(kCardWidth);

        return QSize(width, heightForWidth(width));
    }

    virtual QSize minimumSizeHint() const OVERRIDE FINAL
    {
        return QSize(0, 0);
    }

private:
    virtual void paintEvent(QPaintEvent* /*e*/) OVERRIDE FINAL
    {
        const QTextDocument& doc = documentFor(width(), _maxLines);
        QPainter p(this);
        QAbstractTextDocumentLayout::PaintContext context;
        context.palette = palette();
        context.palette.setColor(QPalette::Text, ThemedIcon::themeTextColor());
        doc.documentLayout()->draw(&p, context);
    }

    const QTextDocument& documentFor(int width,
                                     int maxLines) const
    {
        if (_doc && (_docWidth == width) && (_docLines == maxLines)) {
            return *_doc;
        }
        ensurePolished();
        _doc.reset(new QTextDocument());
        _doc->setUndoRedoEnabled(false);
        _doc->setDocumentMargin(0);
        _doc->setDefaultFont(font());
        QTextOption option;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        _doc->setDefaultTextOption(option);
        if (textFormat() == Qt::RichText) {
            _doc->setHtml(text());
        } else {
            // No line holds more characters than it has pixels, so laying out more of a huge
            // message than this could not change the lines that are shown.
            const qsizetype characters = (qsizetype)(maxLines + 1) * std::max(1, width);
            _doc->setPlainText(text().left(characters).trimmed());
        }
        _doc->setTextWidth(std::max(1, width));
        _docElided = elideDocument(_doc.get(), maxLines);
        _docWidth = width;
        _docLines = maxLines;

        return *_doc;
    }

    int _maxLines;
    mutable std::unique_ptr<QTextDocument> _doc;
    mutable int _docWidth;
    mutable int _docLines;
    mutable bool _docElided;
};

NotificationFloat::NotificationFloat(QWidget* window)
    : QFrame(window)
    , _shadow(new NotificationShadow(window))
    , _effect(new QGraphicsOpacityEffect(this))
    , _fade(new QVariantAnimation(this))
    , _slide(new QPropertyAnimation(this, "pos", this))
    , _opacity(1.0)
    , _leaving(false)
{
    setAttribute(Qt::WA_NoMousePropagation);
    setFocusPolicy(Qt::NoFocus);
    setFrameShape(QFrame::StyledPanel);

    // Only enabled while fading: an effect renders the whole frame to a pixmap on each repaint.
    setGraphicsEffect(_effect);
    _effect->setEnabled(false);

    _fade->setDuration(kFadeMs);
    QObject::connect(_fade, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        setFade(value.toDouble());
    });
    QObject::connect(_fade, &QVariantAnimation::finished, this, &NotificationFloat::onFadeFinished);

    _slide->setDuration(kSlideMs);
    _slide->setEasingCurve(QEasingCurve::OutCubic);
}

NotificationFloat::~NotificationFloat()
{
    delete _shadow.data();
}

QWidget*
NotificationFloat::getShadow() const
{
    return _shadow.data();
}

void
NotificationFloat::placeAt(const QRect& geometry,
                           bool animate)
{
    resize(geometry.size());

    if (!isVisible()) {
        _slide->stop();
        _fade->stop();
        if (animate) {
            move(geometry.topLeft() + QPoint(TO_DPIX(kSlideDistance), 0));
            setFade(0.0);
            fadeTo(1.0);
        } else {
            setFade(1.0);
        }
        show();
    }

    if (!animate) {
        _slide->stop();
        move(geometry.topLeft());
    } else if (_slide->state() == QAbstractAnimation::Running) {
        if (_slide->endValue().toPoint() != geometry.topLeft()) {
            _slide->stop();
            _slide->setStartValue(pos());
            _slide->setEndValue(geometry.topLeft());
            _slide->start();
        }
    } else if (pos() != geometry.topLeft()) {
        _slide->setStartValue(pos());
        _slide->setEndValue(geometry.topLeft());
        _slide->start();
    }
}

void
NotificationFloat::dismiss()
{
    if (!isVisible()) {
        discard();

        return;
    }
    _leaving = true;
    _slide->stop();
    setAttribute(Qt::WA_TransparentForMouseEvents);
    fadeTo(0.0);
}

void
NotificationFloat::discard()
{
    _leaving = true;
    _slide->stop();
    _fade->stop();
    hide();
    deleteLater();
}

void
NotificationFloat::setFade(double opacity)
{
    _opacity = opacity;
    _effect->setOpacity(opacity);
    _effect->setEnabled(opacity < 1.0);
    if (_shadow) {
        _shadow->setOpacity(opacity);
    }
}

void
NotificationFloat::fadeTo(double opacity)
{
    _fade->stop();
    _fade->setStartValue(_opacity);
    _fade->setEndValue(opacity);
    _fade->start();
}

void
NotificationFloat::onFadeFinished()
{
    if (_leaving) {
        discard();
    }
}

void
NotificationFloat::syncShadow()
{
    if (!_shadow) {
        return;
    }
    const int margin = std::max(1, (int)TO_DPIX(kShadowMargin));
    _shadow->setGeometry(geometry().adjusted(-margin, -margin, margin, margin));
}

void
NotificationFloat::showEvent(QShowEvent* e)
{
    QFrame::showEvent(e);
    syncShadow();
    if (_shadow) {
        _shadow->show();
    }
}

void
NotificationFloat::hideEvent(QHideEvent* e)
{
    QFrame::hideEvent(e);
    // Spontaneous when the whole window is minimized, which hides the shadow as well.
    if (_shadow && !e->spontaneous()) {
        _shadow->hide();
    }
}

void
NotificationFloat::moveEvent(QMoveEvent* e)
{
    QFrame::moveEvent(e);
    syncShadow();
}

void
NotificationFloat::resizeEvent(QResizeEvent* e)
{
    QFrame::resizeEvent(e);
    syncShadow();
}

void
NotificationFloat::mousePressEvent(QMouseEvent* e)
{
    e->accept();
}

void
NotificationFloat::mouseReleaseEvent(QMouseEvent* e)
{
    e->accept();
}

void
NotificationFloat::mouseDoubleClickEvent(QMouseEvent* e)
{
    e->accept();
}

void
NotificationFloat::contextMenuEvent(QContextMenuEvent* e)
{
    e->accept();
}

void
NotificationFloat::wheelEvent(QWheelEvent* e)
{
    e->accept();
    Q_EMIT scrolled(e->angleDelta().y());
}

NotificationToastCard::NotificationToastCard(const Notification& entry,
                                             QWidget* window)
    : NotificationFloat(window)
    , _severity(entry.severity)
    , _icon(0)
    , _countLabel(0)
    , _timeLabel(0)
    , _message(0)
    , _bottomRow(0)
    , _moreButton(0)
    , _expiry(0)
    , _timeoutMs(0)
    , _time()
    , _hasActions(!entry.actions.empty())
    , _expanded(false)
    , _hovered(false)
{
    const quint64 id = entry.id;

    setObjectName(QString::fromUtf8("notificationToast"));
    setProperty("notificationId", QVariant::fromValue<quint64>(id));

    QHBoxLayout* mainLayout = new QHBoxLayout(this);
    mainLayout->setContentsMargins(TO_DPIX(kAccentWidth + 10), TO_DPIY(10), TO_DPIX(10), TO_DPIY(10));
    mainLayout->setSpacing(TO_DPIX(10));

    const int iconSize = TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE);
    _icon = new QLabel(this);
    _icon->setObjectName(QString::fromUtf8("notificationSeverityIcon"));
    _icon->setFixedSize(iconSize, iconSize);
    _icon->setPixmap(ThemedIcon::cachedPixmap(QString::fromUtf8(notificationSeverityIconPath(_severity)), iconSize, notificationSeverityColor(_severity), devicePixelRatioF()));
    mainLayout->addWidget(_icon, 0, Qt::AlignTop);

    QVBoxLayout* textLayout = new QVBoxLayout();
    textLayout->setContentsMargins(0, 0, 0, 0);
    textLayout->setSpacing(TO_DPIY(4));
    mainLayout->addLayout(textLayout, 1);

    QHBoxLayout* header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(TO_DPIX(8));
    textLayout->addLayout(header);

    QLabel* title = new QLabel(entry.title, this);
    title->setObjectName(QString::fromUtf8("notificationTitle"));
    title->setTextFormat(Qt::PlainText);
    title->setWordWrap(true);
    QFont titleFont = title->font();
    titleFont.setBold(true);
    title->setFont(titleFont);
    header->addWidget(title, 1);

    _countLabel = new QLabel(this);
    _countLabel->setObjectName(QString::fromUtf8("notificationCount"));
    _countLabel->setTextFormat(Qt::PlainText);
    _countLabel->hide();
    header->addWidget(_countLabel, 0, Qt::AlignTop);

    _timeLabel = new QLabel(this);
    _timeLabel->setObjectName(QString::fromUtf8("notificationTime"));
    _timeLabel->setTextFormat(Qt::PlainText);
    header->addWidget(_timeLabel, 0, Qt::AlignTop);

    QToolButton* close = new QToolButton(this);
    close->setObjectName(QString::fromUtf8("notificationToastClose"));
    close->setAutoRaise(true);
    close->setFocusPolicy(Qt::NoFocus);
    const int closeSize = TO_DPIX(NATRON_SMALL_BUTTON_ICON_SIZE);
    close->setIconSize(QSize(closeSize, closeSize));
    close->setIcon(ThemedIcon::icon(QString::fromUtf8(NATRON_ICONS_PATH "lucide/x.svg"), closeSize));
    close->setToolTip(tr("Dismiss this notification."));
    header->addWidget(close, 0, Qt::AlignTop);
    QObject::connect(close, &QToolButton::clicked, this, [id]() {
        appPTR->getNotificationCenter().dismiss(id);
    });

    _message = new NotificationMessageLabel(entry.message, entry.isHtml, this);
    _message->setObjectName(QString::fromUtf8("notificationMessage"));
    _message->setVisible(!entry.message.isEmpty());
    textLayout->addWidget(_message);

    _bottomRow = new QWidget(this);
    _bottomRow->setObjectName(QString::fromUtf8("notificationActions"));
    QHBoxLayout* rowLayout = new QHBoxLayout(_bottomRow);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(TO_DPIX(4));
    textLayout->addWidget(_bottomRow);

    Button* more = createFlatButton(tr("Show More"), "notificationToastMore", _bottomRow);
    more->hide();
    _moreButton = more;
    rowLayout->addWidget(more);
    QObject::connect(more, &QPushButton::clicked, this, [this, more]() {
        _expanded = !_expanded;
        more->setText(_expanded ? tr("Show Less") : tr("Show More"));
        Q_EMIT expansionChanged();
    });
    rowLayout->addStretch(1);

    for (std::size_t i = 0; i < entry.actions.size(); ++i) {
        const int index = (int)i;
        Button* button = createFlatButton(entry.actions[i].label, "notificationAction", _bottomRow);
        button->setProperty("actionIndex", index);
        rowLayout->addWidget(button);
        // Queued so that a callback which spins the event loop cannot delete this card while its
        // button is still delivering the click.
        QObject::connect(button, &QPushButton::clicked, this, [id, index]() {
            NotificationCenter* center = &appPTR->getNotificationCenter();
            QMetaObject::invokeMethod(center, [center, id, index]() { center->runAction(id, index); }, Qt::QueuedConnection);
        });
    }
    _bottomRow->setVisible(_hasActions);

    _expiry = new QTimer(this);
    _expiry->setSingleShot(true);
    QObject::connect(_expiry, &QTimer::timeout, this, &NotificationToastCard::expired);
}

NotificationToastCard::~NotificationToastCard()
{
}

void
NotificationToastCard::setOccurrences(int count,
                                      const QDateTime& time)
{
    _countLabel->setText((count > 1) ? countText(count) : QString());
    _countLabel->setVisible(count > 1);
    _time = time;
    refreshTime();
}

void
NotificationToastCard::refreshTime()
{
    _timeLabel->setText(ageText(_time));
}

bool
NotificationToastCard::isHovered() const
{
    return _hovered;
}

void
NotificationToastCard::setTimeout(int timeoutMs)
{
    _timeoutMs = timeoutMs;
    if ((_timeoutMs > 0) && !_hovered) {
        _expiry->start(_timeoutMs);
    } else {
        _expiry->stop();
    }
}

int
NotificationToastCard::layoutHeight(int width) const
{
    // A change in a child only invalidates the outer layout; the nested ones keep their cached
    // heights until it is activated.
    layout()->activate();

    return layout()->totalHeightForWidth(width);
}

int
NotificationToastCard::fit(int width,
                           int maxHeight)
{
    ensurePolished();

    if (_message->isHidden()) {
        return layoutHeight(width);
    }

    const QMargins frame = contentsMargins();
    const QMargins margins = layout()->contentsMargins();
    const int textWidth = std::max(1, width - frame.left() - frame.right() - margins.left() - margins.right() - _icon->width() - layout()->spacing());

    bool isLong = false;
    const int collapsedHeight = _message->heightForLines(textWidth, kCollapsedLines, &isLong);
    _moreButton->setVisible(isLong);
    _bottomRow->setVisible(isLong || _hasActions);

    const int chrome = layoutHeight(width) - _message->heightForWidth(textWidth);
    int lines = kCollapsedLines;
    if (isLong && _expanded) {
        const int lineHeight = std::max(1, _message->fontMetrics().lineSpacing());
        lines += std::max(0, (maxHeight - chrome - collapsedHeight) / lineHeight);
    }
    _message->setMaxLines(lines);

    return chrome + _message->heightForLines(textWidth, lines);
}

void
NotificationToastCard::enterEvent(QEnterEvent* e)
{
    _hovered = true;
    _expiry->stop();
    NotificationFloat::enterEvent(e);
}

void
NotificationToastCard::leaveEvent(QEvent* e)
{
    _hovered = false;
    setTimeout(_timeoutMs);
    NotificationFloat::leaveEvent(e);
}

void
NotificationToastCard::paintEvent(QPaintEvent* e)
{
    NotificationFloat::paintEvent(e);

    QPainterPath card;
    card.addRoundedRect(QRectF(rect()), kCornerRadius, kCornerRadius);
    QPainterPath strip;
    strip.addRect(QRectF(0, 0, TO_DPIX(kAccentWidth), height()));

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillPath(card.intersected(strip), notificationSeverityColor(_severity));
}

NotificationToasts::NotificationToasts(Gui* gui,
                                       QWidget* anchor)
    : QObject(anchor)
    , _gui(gui)
    , _anchor(anchor)
    , _statusBar(gui->statusBar())
    , _refreshTimer(0)
    , _ageTimer(0)
    , _seenCounts()
    , _toasts()
    , _cards()
    , _leaving()
    , _historyBar()
    , _emptyCard()
    , _historyShown(false)
    , _oldestShown(false)
    , _historyBottomId(0)
    , _scrollRemainder(0)
    , _instant(false)
    , _arranging(false)
    , _stackChanged(false)
{
    NotificationCenter* center = &appPTR->getNotificationCenter();

    for (const Notification& entry : center->undismissedEntries()) {
        if (entry.read || (entry.id <= newestShownId)) {
            _seenCounts[entry.id] = entry.count;
        }
    }

    _refreshTimer = new QTimer(this);
    _refreshTimer->setSingleShot(true);
    _refreshTimer->setInterval(0);
    QObject::connect(_refreshTimer, &QTimer::timeout, this, &NotificationToasts::refresh);

    _ageTimer = new QTimer(this);
    _ageTimer->setInterval(kAgeIntervalMs);
    QObject::connect(_ageTimer, &QTimer::timeout, this, &NotificationToasts::onAgeTimeout);

    QObject::connect(center, &NotificationCenter::changed, this, &NotificationToasts::scheduleRefresh, Qt::QueuedConnection);

    _gui->installEventFilter(this);
    _statusBar->installEventFilter(this);
    _anchor->installEventFilter(this);

    scheduleRefresh();
}

NotificationToasts::~NotificationToasts()
{
    // The cards are children of the main window, which can outlive the anchor.
    if (_historyShown) {
        qApp->removeEventFilter(this);
    }
    discardAll();
}

bool
NotificationToasts::isHistoryShown() const
{
    return _historyShown;
}

void
NotificationToasts::showHistory()
{
    if (_historyShown || isGuiClosing()) {
        return;
    }
    _historyShown = true;
    _historyBottomId = 0;
    _scrollRemainder = 0;
    _toasts.clear();
    for (std::map<quint64, QPointer<NotificationToastCard>>::iterator it = _cards.begin(); it != _cards.end(); ++it) {
        if (it->second) {
            it->second->setTimeout(0);
        }
    }
    qApp->installEventFilter(this);
    _instant = true;
    refresh();
}

void
NotificationToasts::hideHistory()
{
    if (!_historyShown) {
        return;
    }
    _historyShown = false;
    qApp->removeEventFilter(this);
    discardAll();
    scheduleRefresh();
}

bool
NotificationToasts::isGuiClosing() const
{
    GuiAppInstancePtr app = _gui->getApp();

    return !app || app->isClosing();
}

void
NotificationToasts::scheduleRefresh()
{
    if (!_refreshTimer->isActive()) {
        _refreshTimer->start();
    }
}

void
NotificationToasts::scheduleInstantRefresh()
{
    _instant = true;
    scheduleRefresh();
}

bool
NotificationToasts::eventFilter(QObject* watched,
                                QEvent* event)
{
    if (watched == _gui) {
        switch (event->type()) {
        case QEvent::Resize:
        case QEvent::Show:
            scheduleInstantRefresh();
            break;
        case QEvent::ChildAdded:
            // A widget added to the window is stacked above the cards.
            if (!_arranging && static_cast<QChildEvent*>(event)->child()->isWidgetType()) {
                scheduleRefresh();
            }
            break;
        default:
            break;
        }
    } else if ((watched == _statusBar) || (watched == _anchor)) {
        switch (event->type()) {
        case QEvent::Hide:
        case QEvent::Move:
        case QEvent::Resize:
        case QEvent::Show:
            scheduleInstantRefresh();
            break;
        default:
            break;
        }
    }

    if (_historyShown && ((event->type() == QEvent::ShortcutOverride) || (event->type() == QEvent::KeyPress))) {
        // An open menu or dialog, or a drag in progress, has its own use for Escape.
        QKeyEvent* key = static_cast<QKeyEvent*>(event);
        QWidget* target = qobject_cast<QWidget*>(watched);
        const bool closes = target && (target->window() == _gui) && (key->key() == Qt::Key_Escape) && (key->modifiers() == Qt::NoModifier) && !QApplication::activePopupWidget() && !QApplication::activeModalWidget() && (QApplication::mouseButtons() == Qt::NoButton);
        if (closes) {
            // Accepting the override makes Qt deliver a key press instead of trying shortcuts.
            event->accept();
            if (event->type() == QEvent::KeyPress) {
                hideHistory();
            }

            return true;
        }
    }

    return QObject::eventFilter(watched, event);
}

void
NotificationToasts::refresh()
{
    _refreshTimer->stop();
    const bool animate = !_instant;
    _instant = false;

    if (isGuiClosing()) {
        discardAll();

        return;
    }
    if (!_gui->isVisible()) {
        return;
    }

    NotificationCenter& center = appPTR->getNotificationCenter();
    if (_historyShown) {
        center.markAllRead();
    }
    const std::deque<Notification> entries = center.undismissedEntries();
    updateToasts(entries);
    arrange(entries, animate);
}

void
NotificationToasts::updateToasts(const std::deque<Notification>& entries)
{
    std::map<quint64, int> counts;
    for (const Notification& entry : entries) {
        counts[entry.id] = entry.count;
    }
    for (std::map<quint64, NotificationSeverityEnum>::iterator it = _toasts.begin(); it != _toasts.end();) {
        if (counts.count(it->first) == 0) {
            it = _toasts.erase(it);
        } else {
            ++it;
        }
    }
    if (!_historyShown) {
        for (const Notification& entry : entries) {
            const std::map<quint64, int>::const_iterator seen = _seenCounts.find(entry.id);
            if ((seen == _seenCounts.end()) || (seen->second < entry.count)) {
                addToast(entry);
            }
        }
    }
    _seenCounts.swap(counts);
    if (!entries.empty()) {
        newestShownId = std::max(newestShownId, entries.back().id);
    }
}

void
NotificationToasts::addToast(const Notification& entry)
{
    if (_toasts.count(entry.id) != 0) {
        const std::map<quint64, QPointer<NotificationToastCard>>::iterator card = _cards.find(entry.id);
        if ((card != _cards.end()) && card->second) {
            card->second->setTimeout(timeoutFor(entry.severity));
        }

        return;
    }
    if (_toasts.size() >= (std::size_t)kMaxToasts) {
        // The oldest toast that would leave by itself makes room, else the oldest; never the one under the mouse.
        std::map<quint64, NotificationSeverityEnum>::iterator evicted = _toasts.end();
        for (std::map<quint64, NotificationSeverityEnum>::iterator it = _toasts.begin(); it != _toasts.end(); ++it) {
            const std::map<quint64, QPointer<NotificationToastCard>>::const_iterator card = _cards.find(it->first);
            if ((card != _cards.end()) && card->second && card->second->isHovered()) {
                continue;
            }
            if (evicted == _toasts.end()) {
                evicted = it;
            }
            if (timeoutFor(it->second) > 0) {
                evicted = it;
                break;
            }
        }
        if (evicted != _toasts.end()) {
            _toasts.erase(evicted);
        }
    }
    _toasts[entry.id] = entry.severity;
}

int
NotificationToasts::timeoutFor(NotificationSeverityEnum severity) const
{
    const char* property = "notificationInfoTimeoutMs";
    int timeoutMs = kInfoTimeoutMs;

    switch (severity) {
    case eNotificationSeverityInfo:
        break;
    case eNotificationSeverityWarning:
        property = "notificationWarningTimeoutMs";
        timeoutMs = kWarningTimeoutMs;
        break;
    case eNotificationSeverityError:

        return 0;
    }
    const QVariant overridden = _anchor->property(property);

    return overridden.isValid() ? overridden.toInt() : timeoutMs;
}

NotificationToastCard*
NotificationToasts::cardFor(const Notification& entry)
{
    const std::map<quint64, QPointer<NotificationToastCard>>::iterator found = _cards.find(entry.id);
    NotificationToastCard* card = (found != _cards.end()) ? found->second.data() : 0;

    if (!card) {
        const quint64 id = entry.id;
        card = new NotificationToastCard(entry, _gui);
        _cards[id] = card;
        _stackChanged = true;
        QObject::connect(card, &NotificationFloat::scrolled, this, &NotificationToasts::onScrolled);
        QObject::connect(card, &NotificationToastCard::expansionChanged, this, &NotificationToasts::scheduleRefresh);
        QObject::connect(card, &NotificationToastCard::expired, this, [this, id]() {
            _toasts.erase(id);
            scheduleRefresh();
        });
        card->setTimeout(_historyShown ? 0 : timeoutFor(entry.severity));
    }
    card->setOccurrences(entry.count, entry.time);

    return card;
}

int
NotificationToasts::historyBottomIndex(const std::deque<Notification>& entries) const
{
    int index = (int)entries.size() - 1;

    if (_historyBottomId != 0) {
        while ((index > 0) && (entries[index].id > _historyBottomId)) {
            --index;
        }
    }

    return index;
}

void
NotificationToasts::arrange(const std::deque<Notification>& entries,
                            bool animate)
{
    _arranging = true;

    const int margin = TO_DPIX(kWindowMargin);
    const int gap = TO_DPIY(kCardGap);
    const QWidget* menu = _gui->menuWidget();
    // Permanent status-bar widgets added later can sit right of the bell, which the stack stays aligned with.
    int right = _gui->width() - margin;
    if (_anchor->isVisible()) {
        right = std::max(margin + 1, std::min(right, _anchor->mapTo(_gui, QPoint(_anchor->width(), 0)).x()));
    }
    const int width = std::max(1, std::min((int)TO_DPIX(kCardWidth), right - margin));
    const int top = ((menu && menu->isVisible()) ? menu->geometry().bottom() + 1 : 0) + gap;
    int bottom = (_statusBar->isVisible() ? _statusBar->y() : _gui->height()) - gap;

    arrangeHistoryBar(right, &bottom, entries.empty(), animate);

    std::set<quint64> kept;
    int shown = 0;
    bool full = false;
    _oldestShown = false;
    for (int i = historyBottomIndex(entries); i >= 0; --i) {
        const Notification& entry = entries[i];
        if (!_historyShown && (_toasts.count(entry.id) == 0)) {
            continue;
        }
        NotificationToastCard* card = cardFor(entry);
        kept.insert(entry.id);
        const int available = bottom - top;
        const int height = card->fit(width, available);
        // The newest card shows even in a window too short for it.
        full = full || ((shown > 0) && (height > available));
        if (full) {
            // Kept hidden rather than deleted: a toast without room still counts down, and creating the
            // history's first card that does not fit again on every pass would never settle.
            card->hide();
            if (_historyShown) {
                break;
            }
            continue;
        }
        card->placeAt(QRect(right - width, bottom - height, width, height), animate);
        bottom -= height + gap;
        ++shown;
        _oldestShown = (i == 0);
    }

    for (std::map<quint64, QPointer<NotificationToastCard>>::iterator it = _cards.begin(); it != _cards.end();) {
        if (kept.count(it->first) != 0) {
            ++it;
            continue;
        }
        if (NotificationToastCard* card = it->second.data()) {
            if (animate) {
                card->dismiss();
                _leaving.push_back(card);
            } else {
                card->discard();
            }
        }
        it = _cards.erase(it);
    }
    trimLeaving(shown);
    keepOnTop();

    if (_cards.empty()) {
        _ageTimer->stop();
    } else if (!_ageTimer->isActive()) {
        _ageTimer->start();
    }

    _arranging = false;
}

void
NotificationToasts::arrangeHistoryBar(int right,
                                      int* bottom,
                                      bool empty,
                                      bool animate)
{
    if (_historyShown && !_historyBar) {
        NotificationFloat* bar = new NotificationFloat(_gui);
        bar->setObjectName(QString::fromUtf8("notificationHistoryBar"));
        QHBoxLayout* barLayout = new QHBoxLayout(bar);
        barLayout->setContentsMargins(TO_DPIX(8), TO_DPIY(3), TO_DPIX(8), TO_DPIY(3));
        barLayout->setSpacing(TO_DPIX(4));
        Button* clearButton = createFlatButton(tr("Clear All"), "notificationHistoryClear", bar);
        barLayout->addWidget(clearButton);
        Button* messagesButton = createFlatButton(tr("Messages"), "notificationHistoryMessages", bar);
        messagesButton->setToolTip(tr("Shows every notification of the session in the Messages panel, including the cleared ones."));
        barLayout->addWidget(messagesButton);
        Button* logButton = createFlatButton(tr("Show Error Log"), "notificationHistoryLog", bar);
        barLayout->addWidget(logButton);
        clearButton->setToolTip(tr("Clears this history. The Messages panel keeps the notifications."));
        QObject::connect(clearButton, &QPushButton::clicked, this, []() {
            appPTR->getNotificationCenter().dismissAll();
        });
        QObject::connect(messagesButton, &QPushButton::clicked, this, [this]() {
            _gui->showMessagesPanel();
            hideHistory();
        });
        QObject::connect(logButton, &QPushButton::clicked, this, [this]() {
            _gui->showErrorLog();
        });
        QObject::connect(bar, &NotificationFloat::scrolled, this, &NotificationToasts::onScrolled);
        _historyBar = bar;
        _stackChanged = true;
    }
    if (_historyShown && empty && !_emptyCard) {
        NotificationFloat* card = new NotificationFloat(_gui);
        card->setObjectName(QString::fromUtf8("notificationHistoryEmpty"));
        QHBoxLayout* cardLayout = new QHBoxLayout(card);
        cardLayout->setContentsMargins(TO_DPIX(14), TO_DPIY(10), TO_DPIX(14), TO_DPIY(10));
        cardLayout->addWidget(new QLabel(tr("No Notifications"), card));
        _emptyCard = card;
        _stackChanged = true;
    }
    if (_emptyCard && !(_historyShown && empty)) {
        _emptyCard->discard();
        _emptyCard.clear();
    }

    NotificationFloat* rows[2] = { _historyBar.data(), _emptyCard.data() };
    for (NotificationFloat* row : rows) {
        if (!row) {
            continue;
        }
        row->ensurePolished();
        const QSize size = row->sizeHint();
        row->placeAt(QRect(QPoint(right - size.width(), *bottom - size.height()), size), animate);
        *bottom -= size.height() + TO_DPIY(kCardGap);
    }
}

void
NotificationToasts::trimLeaving(int shown)
{
    std::deque<QPointer<NotificationFloat>> leaving;
    for (const QPointer<NotificationFloat>& card : _leaving) {
        if (card && card->isVisible()) {
            leaving.push_back(card);
        }
    }
    // A card still fading out counts as visible, so it makes room at once when the stack is full.
    while (!_historyShown && !leaving.empty() && (shown + leaving.size() > (std::size_t)kMaxToasts)) {
        leaving.front()->discard();
        leaving.pop_front();
    }
    _leaving.swap(leaving);
}

void
NotificationToasts::keepOnTop()
{
    std::vector<NotificationFloat*> floats;
    for (const QPointer<NotificationFloat>& card : _leaving) {
        floats.push_back(card.data());
    }
    for (std::map<quint64, QPointer<NotificationToastCard>>::const_iterator it = _cards.begin(); it != _cards.end(); ++it) {
        floats.push_back(it->second.data());
    }
    floats.push_back(_emptyCard.data());
    floats.push_back(_historyBar.data());
    floats.erase(std::remove(floats.begin(), floats.end(), (NotificationFloat*)0), floats.end());

    // Shadows go first so that none falls on a neighbouring card.
    std::vector<QWidget*> ordered;
    for (NotificationFloat* f : floats) {
        if (QWidget* shadow = f->getShadow()) {
            ordered.push_back(shadow);
        }
    }
    ordered.insert(ordered.end(), floats.begin(), floats.end());

    const std::set<QObject*> ours(ordered.begin(), ordered.end());
    bool foundOurs = false;
    bool covered = false;
    for (QObject* child : _gui->children()) {
        if (!child->isWidgetType() || static_cast<QWidget*>(child)->isWindow()) {
            continue;
        }
        if (ours.count(child) != 0) {
            foundOurs = true;
        } else if (foundOurs) {
            covered = true;
            break;
        }
    }
    if (covered || _stackChanged) {
        for (QWidget* w : ordered) {
            w->raise();
        }
    }
    _stackChanged = false;
}

void
NotificationToasts::discardAll()
{
    for (std::map<quint64, QPointer<NotificationToastCard>>::iterator it = _cards.begin(); it != _cards.end(); ++it) {
        if (it->second) {
            it->second->discard();
        }
    }
    _cards.clear();
    for (const QPointer<NotificationFloat>& card : _leaving) {
        if (card) {
            card->discard();
        }
    }
    _leaving.clear();
    if (_emptyCard) {
        _emptyCard->discard();
        _emptyCard.clear();
    }
    if (_historyBar) {
        _historyBar->discard();
        _historyBar.clear();
    }
    _ageTimer->stop();
}

void
NotificationToasts::onScrolled(int angleDelta)
{
    if (!_historyShown) {
        return;
    }
    _scrollRemainder += angleDelta;
    int steps = _scrollRemainder / kWheelStep;
    _scrollRemainder -= steps * kWheelStep;
    if (steps == 0) {
        return;
    }
    const std::deque<Notification> entries = appPTR->getNotificationCenter().undismissedEntries();
    if (entries.empty()) {
        return;
    }
    for (; (steps > 0) && !_oldestShown; --steps) {
        const int index = historyBottomIndex(entries);
        if (index == 0) {
            break;
        }
        _historyBottomId = entries[index - 1].id;
        arrange(entries, false);
    }
    if (steps < 0) {
        const int last = (int)entries.size() - 1;
        const int index = std::min(last, historyBottomIndex(entries) - steps);
        _historyBottomId = (index == last) ? 0 : entries[index].id;
        arrange(entries, false);
    }
}

void
NotificationToasts::onAgeTimeout()
{
    for (std::map<quint64, QPointer<NotificationToastCard>>::iterator it = _cards.begin(); it != _cards.end(); ++it) {
        if (it->second) {
            it->second->refreshTime();
        }
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_NotificationToasts.cpp"
