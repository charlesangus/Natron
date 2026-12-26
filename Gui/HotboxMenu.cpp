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

#include "HotboxMenu.h"

#include <algorithm>
#include <cmath>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QFont>
#include <QFontMetrics>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QRectF>
#include <QRegion>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"

#include "Gui/ColorTrackballHud.h"

NATRON_NAMESPACE_ENTER

namespace {
const QColor kBoxFill(80, 80, 80, 240);
const QColor kLitFill(75, 125, 160, 240);
const QColor kBoxBorder(40, 40, 40);
const QColor kMarkedBorder(120, 170, 205);
const QColor kCentreFill(52, 52, 52, 240);
const QColor kCentreBorder(30, 30, 30);
const QColor kLabelColour(230, 230, 230);
const QColor kDisabledLabelColour(130, 130, 130);
const QColor kTitleColour(200, 200, 200);
const double kLabelPx = 11.;
const double kTitlePx = 12.;

enum SideEnum {
    eSideAbove,
    eSideBelow,
    eSideLeft,
    eSideRight
};

struct Slot {
    SideEnum side;
    int row;
    int col;
};

double
scaled(double v)
{
    return appPTR ? TO_DPIY(v) : v;
}

int
roundHalfUp(double v)
{
    return (int)std::floor(v + 0.5);
}

QRect
rectAround(double cx,
           double cy,
           const QSize& size)
{
    return QRect(roundHalfUp(cx - 0.5 * size.width()), roundHalfUp(cy - 0.5 * size.height()), size.width(), size.height());
}

/// Row r of a side holds r + 2 boxes, so full rows alternate odd and even counts.
std::vector<Slot>
fillOrder(int count)
{
    std::vector<Slot> slots;
    int remaining = count;

    for (int row = 1; remaining > 0; ++row) {
        const int cap = row + 2;
        int above = 0;
        int below = 0;

        while ((remaining > 0) && ((above < cap) || (below < cap))) {
            const bool up = (above < cap) && ((above <= below) || (below >= cap));
            Slot slot;

            slot.side = up ? eSideAbove : eSideBelow;
            slot.row = row;
            slot.col = up ? above++ : below++;
            slots.push_back(slot);
            --remaining;
        }
        if (row == 1) {
            const SideEnum sides[] = { eSideLeft, eSideRight };

            for (int i = 0; (i < 2) && (remaining > 0); ++i) {
                Slot slot;

                slot.side = sides[i];
                slot.row = 0;
                slot.col = 0;
                slots.push_back(slot);
                --remaining;
            }
        }
    }

    return slots;
} // fillOrder

QFont
pixelFont(const QFont& base,
          double px,
          QFont::Weight weight)
{
    QFont f(base);

    f.setPixelSize(std::max(1, (int)std::lround(scaled(px))));
    f.setWeight(weight);

    return f;
}

QString
fitTwoLines(const QFontMetrics& fm,
            const QString& text,
            int width)
{
    if (fm.horizontalAdvance(text) <= width) {
        return text;
    }

    int split = -1;

    for (int i = text.size() - 1; i > 0; --i) {
        if ((text[i] == QLatin1Char(' ')) && (fm.horizontalAdvance(text.left(i)) <= width)) {
            split = i;
            break;
        }
    }

    QString first;
    QString rest;

    if (split > 0) {
        first = text.left(split);
        rest = text.mid(split + 1);
    } else {
        int n = text.size();

        while ((n > 1) && (fm.horizontalAdvance(text.left(n)) > width)) {
            --n;
        }
        first = text.left(n);
        rest = text.mid(n);
    }

    return first + QLatin1Char('\n') + fm.elidedText(rest, Qt::ElideRight, width);
}
} // namespace

int
HotboxMenu::maxEntries()
{
    return 16;
}

QSize
HotboxMenu::boxSize()
{
    return QSize(roundHalfUp(scaled(105)), roundHalfUp(scaled(34)));
}

QSize
HotboxMenu::centreBoxSize()
{
    return QSize(roundHalfUp(scaled(140)), roundHalfUp(scaled(44)));
}

int
HotboxMenu::boxGap()
{
    return std::max(1, roundHalfUp(scaled(4)));
}

std::vector<QRect>
HotboxMenu::layoutBoxes(int count,
                        const QSize& box,
                        const QSize& centre,
                        int gap)
{
    std::vector<QRect> rects;

    if (count <= 0) {
        return rects;
    }

    const std::vector<Slot> slots = fillOrder(count);
    int rows = 0;

    for (std::size_t i = 0; i < slots.size(); ++i) {
        rows = std::max(rows, slots[i].row);
    }

    // rowCount[side][row], for the two stacked sides.
    std::vector<int> rowCount[2] = { std::vector<int>(rows + 1, 0), std::vector<int>(rows + 1, 0) };

    for (std::size_t i = 0; i < slots.size(); ++i) {
        if ((slots[i].side == eSideAbove) || (slots[i].side == eSideBelow)) {
            ++rowCount[slots[i].side][slots[i].row];
        }
    }

    // Box centres are kept in half-pitch units; a row shifts by one unit when centring it would
    // stack its boxes straight over the row nearer the centre, which keeps the brick pattern for
    // a part-filled outer row too.
    std::vector<int> shift[2] = { std::vector<int>(rows + 1, 0), std::vector<int>(rows + 1, 0) };

    for (int side = 0; side < 2; ++side) {
        for (int row = 2; row <= rows; ++row) {
            const int previousParity = (rowCount[side][row - 1] - 1 + shift[side][row - 1]) % 2;

            shift[side][row] = (((rowCount[side][row] - 1) % 2) == previousParity) ? 1 : 0;
        }
    }

    const double pitchX = box.width() + gap;
    const double pitchY = box.height() + gap;
    const double nearY = 0.5 * centre.height() + gap + 0.5 * box.height();
    const double sideX = 0.5 * centre.width() + gap + 0.5 * box.width();

    rects.reserve(slots.size());
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const Slot& slot = slots[i];

        if (slot.side == eSideLeft) {
            rects.push_back(rectAround(-sideX, 0., box));
            continue;
        }
        if (slot.side == eSideRight) {
            rects.push_back(rectAround(sideX, 0., box));
            continue;
        }

        const int m = rowCount[slot.side][slot.row];
        const int halfUnits = 2 * slot.col - (m - 1) + shift[slot.side][slot.row];
        const double cx = 0.5 * halfUnits * pitchX;
        const double dy = nearY + (slot.row - 1) * pitchY;

        rects.push_back(rectAround(cx, (slot.side == eSideAbove) ? -dy : dy, box));
    }

    return rects;
} // HotboxMenu::layoutBoxes

int
HotboxMenu::boxAt(const std::vector<QRect>& rects,
                  const QPoint& offset,
                  int gap)
{
    const int before = gap / 2;
    const int after = gap - before;

    for (std::size_t i = 0; i < rects.size(); ++i) {
        if (rects[i].adjusted(-before, -before, after, after).contains(offset)) {
            return (int)i;
        }
    }

    return -1;
}

QPoint
HotboxMenu::centreOnScreen(const QPoint& wanted,
                           const QRect& bounds,
                           const QRect& screen)
{
    if (screen.isEmpty()) {
        return wanted;
    }

    QPoint centre = wanted;

    if (centre.x() + bounds.right() > screen.right()) {
        centre.setX(screen.right() - bounds.right());
    }
    if (centre.x() + bounds.left() < screen.left()) {
        centre.setX(screen.left() - bounds.left());
    }
    if (centre.y() + bounds.bottom() > screen.bottom()) {
        centre.setY(screen.bottom() - bounds.bottom());
    }
    if (centre.y() + bounds.top() < screen.top()) {
        centre.setY(screen.top() - bounds.top());
    }

    return centre;
}

HotboxMenu::HotboxMenu(QWidget* parent)
    : QWidget(parent, colorTrackballFollowCursorWindowFlags())
    , _root()
    , _levels()
    , _lit(-1)
    , _localCentre()
{
    setObjectName(QString::fromUtf8("HotboxMenu"));
    setAttribute(Qt::WA_TranslucentBackground, true);
    // The application style sheet would otherwise paint its opaque background behind the boxes.
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setFocusPolicy(Qt::NoFocus);
}

HotboxMenu::~HotboxMenu()
{
}

void
HotboxMenu::openMenu(const Entry& root,
                     const QString& title,
                     const QPoint& centre)
{
    _levels.clear();
    _root = root;
    _lit = -1;
    pushLevel(&_root, title, centre);
    if (!isVisible()) {
        show();
    }
    raise();
}

void
HotboxMenu::pushLevel(const Entry* entry,
                      const QString& title,
                      const QPoint& wanted)
{
    Level level;

    level.entry = entry;
    level.title = title;
    level.wanted = wanted;
    level.centre = wanted;
    level.leftCentre = false;
    _levels.push_back(level);
    _lit = -1;
    relayout();
}

void
HotboxMenu::ascend()
{
    if (_levels.size() < 2) {
        return;
    }
    _levels.pop_back();
    _levels.back().leftCentre = false;
    _lit = -1;
    relayout();
}

const HotboxMenu::Entry*
HotboxMenu::getGrid() const
{
    return _levels.empty() ? 0 : _levels.back().entry;
}

const HotboxMenu::Entry*
HotboxMenu::getLitEntry() const
{
    const Entry* grid = getGrid();

    if (!grid || (_lit < 0) || (_lit >= (int)grid->children.size())) {
        return 0;
    }

    return &grid->children[_lit];
}

QRect
HotboxMenu::getCentreRect() const
{
    return rectAround(0., 0., centreBoxSize());
}

void
HotboxMenu::trackPointer(const QPoint& globalPos)
{
    if (_levels.empty()) {
        return;
    }

    Level& level = _levels.back();
    const QPoint offset = globalPos - level.centre;
    int index = -1;

    if (getCentreRect().contains(offset)) {
        if ((_levels.size() > 1) && level.leftCentre) {
            ascend();

            return;
        }
    } else {
        level.leftCentre = true;
        index = boxAt(level.rects, offset, boxGap());
        if ((index >= 0) && !level.entry->children[index].enabled) {
            index = -1;
        }
    }
    if (index != _lit) {
        _lit = index;
        update();
    }
}

bool
HotboxMenu::descendLit()
{
    const Entry* lit = getLitEntry();

    if (!lit || !lit->hasChildren()) {
        return false;
    }
    pushLevel(lit, lit->label, _levels.back().centre);

    return true;
}

HotboxMenu::ActivateResultEnum
HotboxMenu::activateLit()
{
    const Entry* lit = getLitEntry();

    if (!lit) {
        cancel();

        return eActivateCancelled;
    }
    if (lit->hasChildren()) {
        descendLit();

        return eActivateDescended;
    }

    const int id = lit->id;

    hide();
    Q_EMIT picked(id);

    return eActivatePicked;
}

void
HotboxMenu::cancel()
{
    hide();
    Q_EMIT cancelled();
}

QStringList
HotboxMenu::getEntryLabels() const
{
    QStringList labels;
    const Entry* grid = getGrid();

    if (grid) {
        for (std::size_t i = 0; i < grid->children.size(); ++i) {
            labels.push_back(grid->children[i].label);
        }
    }

    return labels;
}

QVariantList
HotboxMenu::getEntryRects() const
{
    QVariantList rects;

    if (!_levels.empty()) {
        const Level& level = _levels.back();

        for (std::size_t i = 0; i < level.rects.size(); ++i) {
            rects.push_back(QVariant(level.rects[i].translated(level.centre)));
        }
    }

    return rects;
}

QString
HotboxMenu::getLitLabel() const
{
    const Entry* lit = getLitEntry();

    return lit ? lit->label : QString();
}

int
HotboxMenu::getMarkedIndex() const
{
    const Entry* grid = getGrid();

    if (grid) {
        for (std::size_t i = 0; i < grid->children.size(); ++i) {
            if (grid->children[i].marked) {
                return (int)i;
            }
        }
    }

    return -1;
}

QStringList
HotboxMenu::getPathLabels() const
{
    QStringList labels;

    for (std::size_t i = 1; i < _levels.size(); ++i) {
        labels.push_back(_levels[i].entry->label);
    }

    return labels;
}

QString
HotboxMenu::getTitle() const
{
    return _levels.empty() ? QString() : _levels.back().title;
}

void
HotboxMenu::relayout()
{
    if (_levels.empty()) {
        return;
    }

    Level& level = _levels.back();
    const QRect centreRect = getCentreRect();

    level.rects = layoutBoxes((int)level.entry->children.size(), boxSize(), centreBoxSize(), boxGap());

    QRect bounds = centreRect;
    QRegion region(centreRect);

    for (std::size_t i = 0; i < level.rects.size(); ++i) {
        bounds = bounds.united(level.rects[i]);
        region = region.united(level.rects[i]);
    }
    level.centre = centreOnScreen(level.wanted, bounds, colorTrackballScreenRectAt(level.wanted));
    _localCentre = -bounds.topLeft();
    setGeometry(bounds.translated(level.centre));
    setMask(region.translated(_localCentre));
    update();
}

void
HotboxMenu::paintEvent(QPaintEvent* /*e*/)
{
    if (_levels.empty()) {
        return;
    }

    const Level& level = _levels.back();
    QPainter p(this);

    p.setRenderHint(QPainter::Antialiasing, true);

    const double radius = scaled(3);
    const double pad = scaled(6);
    const QFont labelFont = pixelFont(font(), kLabelPx, QFont::DemiBold);
    const QFont titleFont = pixelFont(font(), kTitlePx, QFont::Bold);
    const QRectF centre = QRectF(getCentreRect().translated(_localCentre)).adjusted(0.5, 0.5, -0.5, -0.5);

    p.setPen(QPen(kCentreBorder, 1.));
    p.setBrush(kCentreFill);
    p.drawRoundedRect(centre, radius, radius);
    if (!level.title.isEmpty()) {
        const QRectF titleRect = centre.adjusted(pad, 1., -pad, -1.);

        p.setFont(titleFont);
        p.setPen(kTitleColour);
        p.drawText(titleRect, Qt::AlignCenter, fitTwoLines(QFontMetrics(titleFont), level.title, (int)titleRect.width()));
    }

    const QFontMetrics fm(labelFont);
    const double swatchSide = scaled(8);
    const QString more = QString::fromUtf8(" ▸");

    p.setFont(labelFont);
    for (std::size_t i = 0; i < level.rects.size(); ++i) {
        const Entry& entry = level.entry->children[i];
        const QRectF box = QRectF(level.rects[i].translated(_localCentre)).adjusted(0.5, 0.5, -0.5, -0.5);

        p.setPen(QPen(entry.marked ? kMarkedBorder : kBoxBorder, 1.));
        p.setBrush(((int)i == _lit) ? kLitFill : kBoxFill);
        p.drawRoundedRect(box, radius, radius);

        QRectF textRect = box.adjusted(pad, 1., -pad, -1.);

        if (entry.swatch.isValid()) {
            const QRectF square(textRect.left(), box.center().y() - 0.5 * swatchSide, swatchSide, swatchSide);

            p.setPen(QPen(QColor(0, 0, 0, 160), 1.));
            p.setBrush(entry.swatch);
            p.drawRect(square);
            textRect.setLeft(square.right() + scaled(4));
        }
        p.setPen(entry.enabled ? kLabelColour : kDisabledLabelColour);
        p.drawText(textRect, Qt::AlignCenter, fitTwoLines(fm, entry.hasChildren() ? entry.label + more : entry.label, (int)textRect.width()));
    }
} // HotboxMenu::paintEvent

NATRON_NAMESPACE_EXIT
