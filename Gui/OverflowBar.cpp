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

#include "OverflowBar.h"

#include <algorithm>

#include <QtCore/QChar>
#include <QtCore/QEvent>
#include <QtCore/QMargins>
#include <QtCore/QRect>
#include <QtGui/QAction>
#include <QtGui/QKeyEvent>
#include <QtGui/QResizeEvent>
#include <QtGui/QTextDocument>
#include <QtGui/QTextDocumentFragment>
#include <QtWidgets/QFrame>
#include <QtWidgets/QMenu>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QVBoxLayout>
#include <QtWidgets/QWidgetAction>

#include "Engine/AppManager.h"
#include "Gui/GuiDefines.h"

NATRON_NAMESPACE_ENTER

namespace {

// The size a layout would give w: its hint within its minimum and maximum.
QSize
boundedHint(const QWidget* w)
{
    // A line's hint leaves its length unset (-1): only its thickness matters to a layout.
    const QSize raw = w->sizeHint();
    const QSize hint(std::max(0, raw.width()), std::max(0, raw.height()));

    return hint.expandedTo(w->minimumSize()).boundedTo(w->maximumSize());
}

QString
labelOf(const QToolButton* button)
{
    if (!button->text().isEmpty()) {
        return button->text();
    }
    // Icon buttons are named only by their tooltips, which may be rich text and run to several
    // sentences; a menu draws its text plain, so the entry takes the tooltip's leading name.
    const QString rawTip = button->toolTip();
    const QString tip = (Qt::mightBeRichText(rawTip) ? QTextDocumentFragment::fromHtml(rawTip).toPlainText() : rawTip).simplified();
    if (!tip.isEmpty()) {
        const int colon = tip.indexOf(QChar::fromLatin1(':'));
        if (colon > 0) {
            return tip.left(colon).trimmed();
        }
        const int stop = tip.indexOf(QString::fromUtf8(". "));
        if (stop > 0) {
            return tip.left(stop);
        }

        return tip;
    }

    return button->objectName();
}

QToolButton*
makeBarButton(QWidget* parent)
{
    QToolButton* button = new QToolButton(parent);
    button->setFocusPolicy(Qt::NoFocus);
    button->setAutoRaise(true);
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    const int iconSize = TO_DPIX(NATRON_VIEWER_BAR_ICON_SIZE);
    button->setIconSize(QSize(iconSize, iconSize));
    button->setFixedSize(TO_DPIX(NATRON_VIEWER_BAR_BUTTON_SIZE), TO_DPIY(NATRON_VIEWER_BAR_BUTTON_SIZE));

    return button;
}
} // namespace

OverflowBar::OverflowBar(Qt::Orientation orientation,
                         QWidget* parent)
    : QWidget(parent)
    , _orientation(orientation)
    , _spacing(0)
    , _entries()
    , _overflowButton(0)
    , _overflowMenu(0)
    , _hidden()
    , _relayingOut(false)
{
    _overflowMenu = new QMenu(this);
    _overflowMenu->setObjectName(QString::fromUtf8("overflowMenu"));
    // A button made elsewhere is mirrored in the menu by a copy of its state, read when it opens.
    QObject::connect(_overflowMenu, &QMenu::aboutToShow, this, [this]() { rebuildMenu(); });

    _overflowButton = makeBarButton(this);
    _overflowButton->setObjectName(QString::fromUtf8("overflowButton"));
    _overflowButton->setText(QString(QChar(0x00BB)));
    _overflowButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    _overflowButton->setToolTip(tr("More"));
    _overflowButton->setPopupMode(QToolButton::InstantPopup);
    _overflowButton->setMenu(_overflowMenu);
    _overflowButton->hide();

    if (orientation == Qt::Horizontal) {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    } else {
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    }
}

OverflowBar::~OverflowBar()
{
}

Qt::Orientation
OverflowBar::orientation() const
{
    return _orientation;
}

void
OverflowBar::setSpacing(int spacing)
{
    _spacing = std::max(0, spacing);
    updateGeometry();
    relayout();
}

int
OverflowBar::spacing() const
{
    return _spacing;
}

QToolButton*
OverflowBar::addActionButton(QAction* action)
{
    QToolButton* button = makeBarButton(this);
    if (!action->objectName().isEmpty()) {
        button->setObjectName(action->objectName());
    }
    button->setDefaultAction(action);
    if (action->menu()) {
        button->setPopupMode(QToolButton::InstantPopup);
    }
    watchVisibility(action);

    Entry entry;
    entry.kind = eEntryKindButton;
    entry.widget = button;
    entry.action = action;
    appendEntry(entry);

    return button;
}

void
OverflowBar::addButton(QToolButton* button)
{
    button->setParent(this);
    Entry entry;
    entry.kind = eEntryKindButton;
    entry.widget = button;
    if (button->defaultAction()) {
        entry.action = button->defaultAction();
        watchVisibility(button->defaultAction());
    }
    appendEntry(entry);
}

QFrame*
OverflowBar::addSeparator()
{
    QFrame* line = new QFrame(this);
    line->setFrameShape(_orientation == Qt::Vertical ? QFrame::HLine : QFrame::VLine);
    line->setFrameShadow(QFrame::Sunken);
    Entry entry;
    entry.kind = eEntryKindSeparator;
    entry.widget = line;
    appendEntry(entry);

    return line;
}

void
OverflowBar::addStretch()
{
    Entry entry;
    entry.kind = eEntryKindStretch;
    appendEntry(entry);
}

void
OverflowBar::addWidget(QWidget* widget,
                       QWidgetAction* standIn)
{
    widget->setParent(this);
    Entry entry;
    entry.kind = eEntryKindWidget;
    entry.widget = widget;
    entry.action = standIn;
    entry.fixedInPlace = !standIn;
    if (standIn) {
        watchVisibility(standIn);
    }
    appendEntry(entry);
}

QToolButton*
OverflowBar::buttonForAction(const QAction* action) const
{
    for (std::size_t i = 0; i < _entries.size(); ++i) {
        const Entry& entry = _entries[i];
        if (entry.kind == eEntryKindButton && entry.action && entry.action.data() == action) {
            return qobject_cast<QToolButton*>(entry.widget.data());
        }
    }

    return 0;
}

QToolButton*
OverflowBar::overflowButton() const
{
    return _overflowButton;
}

QMenu*
OverflowBar::overflowMenu() const
{
    return _overflowMenu;
}

int
OverflowBar::hiddenEntryCount() const
{
    int count = 0;
    for (std::size_t i = 0; i < _hidden.size(); ++i) {
        if (_entries[_hidden[i]].kind != eEntryKindSeparator) {
            ++count;
        }
    }

    return count;
}

QSize
OverflowBar::sizeHint() const
{
    const QMargins m = contentsMargins();
    const int alongMargins = _orientation == Qt::Horizontal ? m.left() + m.right() : m.top() + m.bottom();
    const int acrossMargins = _orientation == Qt::Horizontal ? m.top() + m.bottom() : m.left() + m.right();

    return oriented(alongMargins + contentLength(), acrossMargins + contentThickness());
}

QSize
OverflowBar::minimumSizeHint() const
{
    const QMargins m = contentsMargins();
    const int alongMargins = _orientation == Qt::Horizontal ? m.left() + m.right() : m.top() + m.bottom();
    const int acrossMargins = _orientation == Qt::Horizontal ? m.top() + m.bottom() : m.left() + m.right();
    const int folded = 2 * buttonLength() + _spacing;

    return oriented(alongMargins + std::min(contentLength(), folded), acrossMargins + contentThickness());
}

void
OverflowBar::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    relayout();
}

bool
OverflowBar::event(QEvent* e)
{
    // Without a QLayout, a child whose size hint changes asks its parent through this event.
    if (e->type() == QEvent::LayoutRequest) {
        updateGeometry();
        relayout();
    }

    return QWidget::event(e);
}

void
OverflowBar::appendEntry(const Entry& entry)
{
    _entries.push_back(entry);
    _entries.back().visible = !entry.action || entry.action->isVisible();
    updateGeometry();
    relayout();
}

void
OverflowBar::watchVisibility(QAction* action)
{
    // QAction::changed also fires for check, enable, text and icon changes, none of which moves an
    // entry; a relayout on each would re-run the layouts up the chain for every toggle.
    QObject::connect(action, &QAction::changed, this, [this]() {
        bool moved = false;
        for (std::size_t i = 0; i < _entries.size(); ++i) {
            Entry& entry = _entries[i];
            if (!entry.action) {
                continue;
            }
            const bool visible = entry.action->isVisible();
            if (visible != entry.visible) {
                entry.visible = visible;
                moved = true;
            }
        }
        if (moved) {
            updateGeometry();
            relayout();
        }
    });
}

bool
OverflowBar::isPresent(const Entry& entry) const
{
    if (entry.kind == eEntryKindStretch) {
        return true;
    }
    if (!entry.widget) {
        return false;
    }
    if ((entry.kind == eEntryKindButton || entry.kind == eEntryKindWidget) && entry.action) {
        return entry.action->isVisible();
    }

    return true;
}

int
OverflowBar::lengthOf(const Entry& entry) const
{
    if (entry.kind == eEntryKindStretch || !entry.widget) {
        return 0;
    }
    const QSize hint = boundedHint(entry.widget);

    return _orientation == Qt::Horizontal ? hint.width() : hint.height();
}

int
OverflowBar::thicknessOf(const Entry& entry) const
{
    if (entry.kind == eEntryKindStretch || entry.kind == eEntryKindSeparator || !entry.widget) {
        return 0;
    }
    const QSize hint = boundedHint(entry.widget);

    return _orientation == Qt::Horizontal ? hint.height() : hint.width();
}

int
OverflowBar::buttonLength() const
{
    const QSize size = boundedHint(_overflowButton);

    return _orientation == Qt::Horizontal ? size.width() : size.height();
}

int
OverflowBar::contentLength() const
{
    int length = 0;
    int count = 0;
    for (std::size_t i = 0; i < _entries.size(); ++i) {
        if (!isPresent(_entries[i])) {
            continue;
        }
        length += lengthOf(_entries[i]);
        ++count;
    }
    if (count > 1) {
        length += (count - 1) * _spacing;
    }

    return length;
}

int
OverflowBar::contentThickness() const
{
    const QSize size = boundedHint(_overflowButton);
    int thickness = _orientation == Qt::Horizontal ? size.height() : size.width();
    for (std::size_t i = 0; i < _entries.size(); ++i) {
        if (isPresent(_entries[i])) {
            thickness = std::max(thickness, thicknessOf(_entries[i]));
        }
    }

    return thickness;
}

QSize
OverflowBar::oriented(int along,
                      int across) const
{
    return _orientation == Qt::Horizontal ? QSize(along, across) : QSize(across, along);
}

void
OverflowBar::place(QWidget* widget,
                   int along,
                   int length,
                   int across,
                   int thickness,
                   int barThickness)
{
    const int offset = across + std::max(0, (barThickness - thickness) / 2);
    if (_orientation == Qt::Horizontal) {
        widget->setGeometry(QRect(along, offset, length, thickness));
    } else {
        widget->setGeometry(QRect(offset, along, thickness, length));
    }
}

void
OverflowBar::relayout()
{
    if (_relayingOut) {
        return;
    }
    _relayingOut = true;

    const QRect r = contentsRect();
    const bool horizontal = _orientation == Qt::Horizontal;
    const int start = horizontal ? r.left() : r.top();
    const int available = horizontal ? r.width() : r.height();
    const int across = horizontal ? r.top() : r.left();
    const int barThickness = horizontal ? r.height() : r.width();

    std::vector<int> present;
    for (std::size_t i = 0; i < _entries.size(); ++i) {
        if (isPresent(_entries[i])) {
            present.push_back((int)i);
        } else if (_entries[i].widget) {
            _entries[i].widget->hide();
        }
    }

    std::size_t shown = present.size();
    const bool fits = contentLength() <= available;
    if (!fits) {
        const int budget = available - buttonLength() - _spacing;
        int pos = 0;
        shown = 0;
        while (shown < present.size()) {
            const Entry& entry = _entries[present[shown]];
            const int need = (shown > 0 ? _spacing : 0) + lengthOf(entry);
            if (pos + need > budget) {
                break;
            }
            pos += need;
            ++shown;
        }
        // An entry the menu cannot hold keeps its place, and so does everything before it.
        for (std::size_t k = shown; k < present.size(); ++k) {
            if (_entries[present[k]].fixedInPlace) {
                shown = k + 1;
            }
        }
        // A separator or a gap would only end the bar next to the overflow button.
        while (shown > 0) {
            const EntryKindEnum kind = _entries[present[shown - 1]].kind;
            if (kind != eEntryKindSeparator && kind != eEntryKindStretch) {
                break;
            }
            --shown;
        }
    }

    int stretchCount = 0;
    for (std::size_t k = 0; k < shown; ++k) {
        if (_entries[present[k]].kind == eEntryKindStretch) {
            ++stretchCount;
        }
    }
    int extra = 0;
    if (fits && stretchCount > 0) {
        extra = std::max(0, available - contentLength());
    }

    int pos = start;
    int stretchesSeen = 0;
    for (std::size_t k = 0; k < shown; ++k) {
        Entry& entry = _entries[present[k]];
        if (k > 0) {
            pos += _spacing;
        }
        if (entry.kind == eEntryKindStretch) {
            ++stretchesSeen;
            // The last stretch takes the remainder of the division.
            const int share = stretchesSeen == stretchCount ? extra - (extra / stretchCount) * (stretchCount - 1) : extra / stretchCount;
            pos += share;
            continue;
        }
        const int length = lengthOf(entry);
        const int thickness = entry.kind == eEntryKindSeparator ? barThickness : std::min(thicknessOf(entry), barThickness);
        place(entry.widget, pos, length, across, thickness, barThickness);
        if (entry.widget->isHidden()) {
            entry.widget->show();
        }
        pos += length;
    }

    std::vector<int> hidden;
    for (std::size_t k = shown; k < present.size(); ++k) {
        Entry& entry = _entries[present[k]];
        if (entry.widget && !entry.widget->isHidden()) {
            entry.widget->hide();
        }
        if (entry.kind != eEntryKindStretch) {
            hidden.push_back(present[k]);
        }
    }

    if (hidden.empty()) {
        _overflowButton->hide();
    } else {
        const int length = buttonLength();
        const QSize size = boundedHint(_overflowButton);
        const int thickness = std::min(horizontal ? size.height() : size.width(), barThickness);
        place(_overflowButton, start + std::max(0, available - length), length, across, thickness, barThickness);
        _overflowButton->raise();
        if (_overflowButton->isHidden()) {
            _overflowButton->show();
        }
    }

    if (hidden != _hidden) {
        _hidden = hidden;
        rebuildMenu();
    }

    _relayingOut = false;
}

void
OverflowBar::rebuildMenu()
{
    _overflowMenu->clear();
    for (std::size_t i = 0; i < _hidden.size(); ++i) {
        const Entry& entry = _entries[_hidden[i]];
        if (!entry.widget) {
            continue;
        }
        switch (entry.kind) {
        case eEntryKindSeparator: {
            const QList<QAction*> listed = _overflowMenu->actions();
            if (!listed.isEmpty() && !listed.back()->isSeparator()) {
                _overflowMenu->addSeparator();
            }
            break;
        }
        case eEntryKindWidget:
            if (entry.action) {
                _overflowMenu->addAction(entry.action);
            }
            break;
        case eEntryKindButton: {
            if (entry.action) {
                _overflowMenu->addAction(entry.action);
                break;
            }
            QToolButton* button = qobject_cast<QToolButton*>(entry.widget.data());
            if (!button) {
                break;
            }
            if (button->defaultAction()) {
                _overflowMenu->addAction(button->defaultAction());
            } else if (button->menu()) {
                QAction* item = new QAction(button->icon(), labelOf(button), _overflowMenu);
                item->setToolTip(button->toolTip());
                item->setEnabled(button->isEnabled());
                item->setMenu(button->menu());
                _overflowMenu->addAction(item);
            } else {
                QAction* item = new QAction(button->icon(), labelOf(button), _overflowMenu);
                item->setToolTip(button->toolTip());
                item->setCheckable(button->isCheckable());
                item->setChecked(button->isChecked());
                item->setEnabled(button->isEnabled());
                QPointer<QToolButton> target(button);
                QObject::connect(item, &QAction::triggered, button, [target]() {
                    if (target) {
                        target->click();
                    }
                });
                _overflowMenu->addAction(item);
            }
            break;
        }
        case eEntryKindStretch:
            break;
        }
    }
    const QList<QAction*> listed = _overflowMenu->actions();
    if (!listed.isEmpty() && listed.back()->isSeparator()) {
        _overflowMenu->removeAction(listed.back());
        delete listed.back();
    }
}

ClippingRow::ClippingRow(QWidget* parent)
    : QWidget(parent)
    , _content(0)
{
    _content = new QWidget(this);
}

ClippingRow::~ClippingRow()
{
}

QWidget*
ClippingRow::content() const
{
    return _content;
}

QSize
ClippingRow::sizeHint() const
{
    return _content->sizeHint().expandedTo(_content->minimumSizeHint());
}

QSize
ClippingRow::minimumSizeHint() const
{
    return QSize(0, std::max(0, _content->minimumSizeHint().height()));
}

void
ClippingRow::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    placeContent();
}

bool
ClippingRow::event(QEvent* e)
{
    // Without a QLayout, the content asks for a new size through this event.
    if (e->type() == QEvent::LayoutRequest) {
        updateGeometry();
        placeContent();
    }

    return QWidget::event(e);
}

void
ClippingRow::placeContent()
{
    const QSize minimum = _content->minimumSizeHint();
    _content->setGeometry(0, 0, std::max(width(), minimum.width()), std::max(height(), minimum.height()));
}

namespace {
class PanelScrollArea : public QScrollArea {
public:
    explicit PanelScrollArea(QWidget* parent)
        : QScrollArea(parent)
    {
    }

protected:
    // QAbstractScrollArea takes the arrow and page keys a child leaves, which would keep them from
    // the panel's own shortcut handling.
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL
    {
        e->ignore();
    }
};
}

QWidget*
makeScrollingPanelBody(QWidget* panel)
{
    QVBoxLayout* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    PanelScrollArea* scroll = new PanelScrollArea(panel);
    scroll->setObjectName(QString::fromUtf8("panelScrollArea"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    QWidget* body = new QWidget(scroll);
    body->setObjectName(QString::fromUtf8("panelBody"));
    scroll->setWidget(body);
    layout->addWidget(scroll);

    return body;
}

NATRON_NAMESPACE_EXIT
