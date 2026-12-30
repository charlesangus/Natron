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
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QFrame>
#include <QtWidgets/QLayout>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QVBoxLayout>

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

int
alongOf(const QSize& size,
        Qt::Orientation orientation)
{
    return orientation == Qt::Horizontal ? size.width() : size.height();
}

QSizePolicy::Policy
policyAlong(const QWidget* w,
            Qt::Orientation orientation)
{
    return orientation == Qt::Horizontal ? w->sizePolicy().horizontalPolicy() : w->sizePolicy().verticalPolicy();
}

// What a QBoxLayout takes for the minimum of w along orientation (qSmartMinSize).
int
smartMinimum(const QWidget* w,
             Qt::Orientation orientation)
{
    const int set = alongOf(w->minimumSize(), orientation);
    if (set > 0) {
        return set;
    }
    const QSizePolicy::Policy policy = policyAlong(w, orientation);
    if (policy == QSizePolicy::Ignored) {
        return 0;
    }
    const int minimumHint = std::max(0, alongOf(w->minimumSizeHint(), orientation));
    const int value = (policy & QSizePolicy::ShrinkFlag) ? minimumHint : std::max(minimumHint, alongOf(w->sizeHint(), orientation));

    return std::max(0, std::min(value, alongOf(w->maximumSize(), orientation)));
}

// What a QBoxLayout takes for the size hint of w along orientation (QWidgetItem::sizeHint).
int
smartHint(const QWidget* w,
          Qt::Orientation orientation)
{
    if (policyAlong(w, orientation) == QSizePolicy::Ignored) {
        return smartMinimum(w, orientation);
    }
    const int raw = std::max(alongOf(w->sizeHint(), orientation), alongOf(w->minimumSizeHint(), orientation));
    const int bounded = std::min(std::max(0, raw), alongOf(w->maximumSize(), orientation));

    return std::max(bounded, smartMinimum(w, orientation));
}

// What a QBoxLayout takes for the maximum of w along orientation (qSmartMaxSize).
int
smartMaximum(const QWidget* w,
             Qt::Orientation orientation)
{
    const int set = alongOf(w->maximumSize(), orientation);
    if (set == QWIDGETSIZE_MAX && !(policyAlong(w, orientation) & QSizePolicy::GrowFlag)) {
        return smartHint(w, orientation);
    }

    return std::max(set, smartMinimum(w, orientation));
}

// QLayoutEngine's fixed point, so that shares round as a QBoxLayout rounds them.
typedef qint64 Fixed64;

Fixed64
toFixed(int i)
{
    return (Fixed64)i * 256;
}

int
fixedRound(Fixed64 i)
{
    return (i % 256 < 128) ? int(i / 256) : int(1 + i / 256);
}

QString
labelOf(const QAbstractButton* button)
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
    , _centresAcross(true)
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
OverflowBar::addButton(QAbstractButton* button,
                       const QString& label)
{
    button->setParent(this);
    Entry entry;
    entry.kind = eEntryKindButton;
    entry.widget = button;
    entry.label = label;
    QToolButton* tool = qobject_cast<QToolButton*>(button);
    if (tool && tool->defaultAction()) {
        entry.action = tool->defaultAction();
        watchVisibility(tool->defaultAction());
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
OverflowBar::addSpacing(int size)
{
    Entry entry;
    entry.kind = eEntryKindSpacing;
    entry.gap = std::max(0, size);
    appendEntry(entry);
}

void
OverflowBar::addWidget(QWidget* widget,
                       QAction* standIn)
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

void
OverflowBar::setOverflowButtonSize(const QSize& size)
{
    _overflowButton->setFixedSize(size);
    updateGeometry();
    relayout();
}

void
OverflowBar::setCentresAcross(bool centres)
{
    _centresAcross = centres;
    relayout();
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
    if (entry.kind == eEntryKindStretch || entry.kind == eEntryKindSpacing) {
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
    if (entry.kind == eEntryKindSpacing) {
        return entry.gap;
    }
    if (entry.kind == eEntryKindStretch || !entry.widget) {
        return 0;
    }

    return smartHint(entry.widget, _orientation);
}

int
OverflowBar::minimumLengthOf(const Entry& entry) const
{
    if (entry.kind == eEntryKindSpacing) {
        return entry.gap;
    }
    if (entry.kind == eEntryKindStretch || !entry.widget) {
        return 0;
    }

    return smartMinimum(entry.widget, _orientation);
}

int
OverflowBar::maximumLengthOf(const Entry& entry) const
{
    if (entry.kind == eEntryKindSpacing) {
        return entry.gap;
    }
    if (entry.kind == eEntryKindStretch) {
        return QWIDGETSIZE_MAX;
    }
    if (!entry.widget) {
        return 0;
    }

    return smartMaximum(entry.widget, _orientation);
}

bool
OverflowBar::expands(const Entry& entry) const
{
    if (entry.kind == eEntryKindStretch) {
        return true;
    }
    if (entry.kind == eEntryKindSpacing || !entry.widget) {
        return false;
    }
    const QSizePolicy::Policy policy = policyAlong(entry.widget, _orientation);
    if (policy & QSizePolicy::ExpandFlag) {
        return true;
    }
    const QLayout* layout = entry.widget->layout();

    return (policy & QSizePolicy::GrowFlag) && layout && (layout->expandingDirections() & _orientation);
}

int
OverflowBar::spacedLength(const std::vector<int>& indices,
                          std::size_t count,
                          bool atMinimum) const
{
    int length = 0;
    bool afterItem = false;
    for (std::size_t k = 0; k < count && k < indices.size(); ++k) {
        const Entry& entry = _entries[indices[k]];
        if (!(entry.kind == eEntryKindStretch || entry.kind == eEntryKindSpacing)) {
            if (afterItem) {
                length += _spacing;
            }
            afterItem = true;
        }
        length += atMinimum ? minimumLengthOf(entry) : lengthOf(entry);
    }

    return length;
}

std::vector<int>
OverflowBar::distribute(const std::vector<int>& indices,
                        std::size_t count,
                        int space) const
{
    // QLayoutEngine's qGeomCalc for a chain of items of stretch 0.
    std::vector<int> hints(count), minimums(count), maximums(count), sizes(count);
    std::vector<bool> done(count, false);
    int sumHint = 0;
    int sumMinimum = 0;
    bool anyExpands = false;
    for (std::size_t k = 0; k < count; ++k) {
        const Entry& entry = _entries[indices[k]];
        minimums[k] = minimumLengthOf(entry);
        hints[k] = std::max(lengthOf(entry), minimums[k]);
        maximums[k] = std::max(maximumLengthOf(entry), minimums[k]);
        sumHint += hints[k];
        sumMinimum += minimums[k];
        anyExpands = anyExpands || expands(entry);
    }
    const int available = space - (spacedLength(indices, count, false) - sumHint);

    if (available >= sumHint) {
        int left = available;
        int undone = 0;
        for (std::size_t k = 0; k < count; ++k) {
            // Without an expanding entry the bar keeps what is left over at its end.
            if (!anyExpands || !expands(_entries[indices[k]]) || maximums[k] <= hints[k]) {
                sizes[k] = hints[k];
                done[k] = true;
                left -= hints[k];
            } else {
                ++undone;
            }
        }
        bool again = undone > 0;
        while (again) {
            again = false;
            const Fixed64 share = toFixed(left);
            Fixed64 accumulated = 0;
            for (std::size_t k = 0; k < count; ++k) {
                if (done[k]) {
                    continue;
                }
                accumulated += share / undone;
                const int w = fixedRound(accumulated);
                accumulated -= toFixed(w);
                if (w < hints[k] || w > maximums[k]) {
                    sizes[k] = w < hints[k] ? hints[k] : maximums[k];
                    done[k] = true;
                    left -= sizes[k];
                    --undone;
                    again = undone > 0;
                    break;
                }
                sizes[k] = w;
            }
        }
    } else if (available <= sumMinimum) {
        sizes = minimums;
    } else {
        int overdraft = sumHint - available;
        int undone = 0;
        for (std::size_t k = 0; k < count; ++k) {
            if (minimums[k] >= hints[k]) {
                sizes[k] = hints[k];
                done[k] = true;
            } else {
                ++undone;
            }
        }
        bool again = undone > 0;
        while (again) {
            again = false;
            const Fixed64 over = toFixed(overdraft);
            Fixed64 accumulated = 0;
            for (std::size_t k = 0; k < count; ++k) {
                if (done[k]) {
                    continue;
                }
                accumulated += over / undone;
                const int w = fixedRound(accumulated);
                accumulated -= toFixed(w);
                sizes[k] = hints[k] - w;
                if (sizes[k] < minimums[k]) {
                    sizes[k] = minimums[k];
                    done[k] = true;
                    overdraft -= hints[k] - minimums[k];
                    --undone;
                    again = undone > 0;
                    break;
                }
            }
        }
    }

    return sizes;
}

int
OverflowBar::thicknessOf(const Entry& entry) const
{
    if (entry.kind == eEntryKindStretch || entry.kind == eEntryKindSpacing || entry.kind == eEntryKindSeparator || !entry.widget) {
        return 0;
    }
    const QSize hint = boundedHint(entry.widget);

    return _orientation == Qt::Horizontal ? hint.height() : hint.width();
}

int
OverflowBar::placedThickness(const Entry& entry,
                             int barThickness) const
{
    if (entry.kind == eEntryKindSeparator) {
        return barThickness;
    }
    if (_centresAcross) {
        return std::min(thicknessOf(entry), barThickness);
    }
    const Qt::Orientation across = _orientation == Qt::Horizontal ? Qt::Vertical : Qt::Horizontal;

    return std::min(smartMaximum(entry.widget, across), barThickness);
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
    std::vector<int> present;
    for (std::size_t i = 0; i < _entries.size(); ++i) {
        if (isPresent(_entries[i])) {
            present.push_back((int)i);
        }
    }

    return spacedLength(present, present.size(), false);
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
    int space = available;
    // Entries fold only once the shown ones are all at their minimum lengths, so a bar squeezes
    // the way a box layout would before anything leaves it.
    const bool fits = spacedLength(present, present.size(), true) <= available;
    if (!fits) {
        const int budget = available - buttonLength() - _spacing;
        shown = 0;
        while (shown < present.size() && spacedLength(present, shown + 1, true) <= budget) {
            ++shown;
        }
        // An entry the menu cannot hold keeps its place, and so does everything before it.
        for (std::size_t k = shown; k < present.size(); ++k) {
            if (_entries[present[k]].fixedInPlace) {
                shown = k + 1;
            }
        }
        // A separator, a gap or a widget that folds as a separator (a section's heading) would only
        // end the bar next to the overflow button.
        while (shown > 0) {
            const Entry& last = _entries[present[shown - 1]];
            const bool separates = last.kind == eEntryKindSeparator || (last.kind == eEntryKindWidget && last.action && last.action->isSeparator());
            if (!separates && last.kind != eEntryKindStretch && last.kind != eEntryKindSpacing) {
                break;
            }
            --shown;
        }
        space = std::max(0, budget);
    }

    const std::vector<int> sizes = distribute(present, shown, space);
    int pos = start;
    bool afterItem = false;
    for (std::size_t k = 0; k < shown; ++k) {
        Entry& entry = _entries[present[k]];
        if ((entry.kind == eEntryKindStretch || entry.kind == eEntryKindSpacing)) {
            pos += sizes[k];
            continue;
        }
        if (afterItem) {
            pos += _spacing;
        }
        afterItem = true;
        place(entry.widget, pos, sizes[k], across, placedThickness(entry, barThickness), barThickness);
        if (entry.widget->isHidden()) {
            entry.widget->show();
        }
        pos += sizes[k];
    }

    std::vector<int> hidden;
    for (std::size_t k = shown; k < present.size(); ++k) {
        Entry& entry = _entries[present[k]];
        if (entry.widget && !entry.widget->isHidden()) {
            entry.widget->hide();
        }
        if (entry.kind != eEntryKindStretch && entry.kind != eEntryKindSpacing) {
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
        const bool separates = (entry.kind == eEntryKindSeparator) || (entry.action && entry.action->isSeparator());
        if (separates) {
            const QList<QAction*> listed = _overflowMenu->actions();
            if (!listed.isEmpty() && !listed.back()->isSeparator()) {
                _overflowMenu->addSeparator();
            }
            continue;
        }
        switch (entry.kind) {
        case eEntryKindSeparator:
            break;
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
            QAbstractButton* button = qobject_cast<QAbstractButton*>(entry.widget.data());
            if (!button) {
                break;
            }
            QToolButton* tool = qobject_cast<QToolButton*>(button);
            QPushButton* push = qobject_cast<QPushButton*>(button);
            QMenu* menu = tool ? tool->menu() : (push ? push->menu() : 0);
            const QString label = entry.label.isEmpty() ? labelOf(button) : entry.label;
            const auto addClickMirror = [&]() {
                QAction* item = new QAction(button->icon(), label, _overflowMenu);
                item->setToolTip(button->toolTip());
                item->setCheckable(button->isCheckable());
                item->setChecked(button->isChecked());
                item->setEnabled(button->isEnabled());
                QPointer<QAbstractButton> target(button);
                QObject::connect(item, &QAction::triggered, button, [target]() {
                    if (target) {
                        target->click();
                    }
                });
                _overflowMenu->addAction(item);
            };
            if (tool && tool->defaultAction()) {
                _overflowMenu->addAction(tool->defaultAction());
            } else if (menu) {
                if (button->isCheckable()) {
                    addClickMirror();
                }
                const QString menuLabel = button->isCheckable() ? tr("%1 Options").arg(label) : label;
                QAction* item = new QAction(button->icon(), menuLabel, _overflowMenu);
                item->setToolTip(button->toolTip());
                item->setEnabled(button->isEnabled());
                item->setMenu(menu);
                _overflowMenu->addAction(item);
            } else {
                addClickMirror();
            }
            break;
        }
        case eEntryKindStretch:
        case eEntryKindSpacing:
            break;
        }
    }
    const QList<QAction*> listed = _overflowMenu->actions();
    if (!listed.isEmpty() && listed.back()->isSeparator()) {
        _overflowMenu->removeAction(listed.back());
        delete listed.back();
    }
}

QAction*
makeChoiceStandIn(const QString& label,
                  const std::function<QStringList()>& items,
                  const std::function<int()>& current,
                  const std::function<void(int)>& choose,
                  QObject* parent)
{
    QAction* action = new QAction(label, parent);
    QMenu* menu = new QMenu(qobject_cast<QWidget*>(parent));
    action->setMenu(menu);
    if (!qobject_cast<QWidget*>(parent)) {
        QObject::connect(action, &QObject::destroyed, menu, &QObject::deleteLater);
    }
    // Read when it opens, so the submenu lists what the widget holds then.
    QObject::connect(menu, &QMenu::aboutToShow, menu, [menu, items, current, choose]() {
        menu->clear();
        const QStringList texts = items ? items() : QStringList();
        const int at = current ? current() : -1;
        for (int i = 0; i < texts.size(); ++i) {
            QAction* item = menu->addAction(texts[i]);
            item->setCheckable(true);
            item->setChecked(i == at);
            QObject::connect(item, &QAction::triggered, menu, [choose, i]() {
                if (choose) {
                    choose(i);
                }
            });
        }
    });

    return action;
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
