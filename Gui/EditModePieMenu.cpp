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

#include "EditModePieMenu.h"

#include <algorithm>
#include <cmath>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QFontMetrics>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QRectF>
#include <QRegion>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"

#include "Gui/ColorTrackballHud.h"
#include "Gui/EditModeGearIndicator.h"
#include "Gui/KnobGui.h"
#include "Gui/KnobGuiColor.h"
#include "Gui/ValueModeDiscWidget.h"

NATRON_NAMESPACE_ENTER

namespace {
const QColor kLabelColour(226, 226, 226);
const QColor kLitLabelColour(255, 255, 255);
const double kLabelFontPx = 12.;
const int kRingAlpha = 205;
const int kPillAlpha = 228;

double
labelGap()
{
    return editModeDpi(6);
}

double
labelPadX()
{
    return editModeDpi(6);
}

double
labelPadY()
{
    return editModeDpi(2);
}

double
iconRadius()
{
    return editModeDpi(10);
}

double
swatchRadius()
{
    return editModeDpi(4);
}

double
swatchGap()
{
    return editModeDpi(5);
}

// Degrees counter-clockwise from 3 o'clock, as QPainter's arcs take them.
double
qtAngle(double clockwiseFromUp)
{
    return 90. - clockwiseFromUp;
}

bool
labelHasSwatch(const EditModePieEntry& entry)
{
    return (entry.type == eEditModePieEntryKnob) && (entry.editKind == eEditModeKindColor);
}

bool
swatchColour(const EditModePieEntry& entry,
             QColor* colour)
{
    KnobGuiPtr knobGui = entry.knob.lock();
    KnobIPtr knob = knobGui ? knobGui->getKnob() : KnobIPtr();
    KnobColorPtr color = std::dynamic_pointer_cast<KnobColor>(knob);

    if (!color) {
        return false;
    }

    const int dims = color->getDimension();
    float rgb[3];

    rgb[0] = (float)color->getValue(0);
    rgb[1] = (dims >= 3) ? (float)color->getValue(1) : rgb[0];
    rgb[2] = (dims >= 3) ? (float)color->getValue(2) : rgb[0];

    // The same conversion the knob's own swatch and adjust panel draw with.
    if (KnobGuiColor* colorGui = dynamic_cast<KnobGuiColor*>(knobGui.get())) {
        const ColorAdjustPanel::DisplayConverter converter = colorGui->getDisplayConverter();

        if (converter) {
            converter(rgb, 1);
        }
    }
    *colour = QColor::fromRgbF(std::min(1.f, std::max(0.f, rgb[0])), std::min(1.f, std::max(0.f, rgb[1])), std::min(1.f, std::max(0.f, rgb[2])));

    return true;
}
} // namespace

double
EditModePieMenu::centreRadius()
{
    return editModeDpi(22);
}

double
EditModePieMenu::ringRadius()
{
    return editModeDpi(78);
}

EditModePieMenu::EditModePieMenu(QWidget* parent)
    : QWidget(parent, colorTrackballFollowCursorWindowFlags())
    , _root()
    , _rings()
    , _lit(-1)
    , _current(0)
    , _localCentre()
{
    setObjectName(QString::fromUtf8("EditModePieMenu"));
    setAttribute(Qt::WA_TranslucentBackground, true);
    // The application style sheet would otherwise paint its opaque background behind the disc.
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setFocusPolicy(Qt::NoFocus);
}

EditModePieMenu::~EditModePieMenu()
{
}

void
EditModePieMenu::open(const EditModePieEntry& root,
                      const QPoint& centre,
                      const KnobGui* current)
{
    _rings.clear();
    _root = root;
    _current = current;
    _lit = -1;
    pushRing(&_root, centre);
    if (!isVisible()) {
        show();
    }
    raise();
}

void
EditModePieMenu::pushRing(const EditModePieEntry* entry,
                          const QPoint& wantedCentre)
{
    Ring ring;

    ring.entry = entry;
    ring.centre = wantedCentre;
    ring.leftCentre = false;
    _rings.push_back(ring);
    _lit = -1;
    relayout();
}

void
EditModePieMenu::ascend(const QPoint& globalPos)
{
    if (_rings.size() < 2) {
        return;
    }
    _rings.pop_back();
    _rings.back().centre = globalPos;
    _rings.back().leftCentre = false;
    _lit = -1;
    relayout();
}

const EditModePieEntry*
EditModePieMenu::getRing() const
{
    return _rings.empty() ? 0 : _rings.back().entry;
}

const EditModePieEntry*
EditModePieMenu::getLitEntry() const
{
    const EditModePieEntry* ring = getRing();

    if (!ring || (_lit < 0) || (_lit >= (int)ring->children.size())) {
        return 0;
    }

    return &ring->children[_lit];
}

void
EditModePieMenu::trackPointer(const QPoint& globalPos)
{
    if (_rings.empty()) {
        return;
    }

    Ring& ring = _rings.back();
    const QPointF offset = QPointF(globalPos - ring.centre);
    const int count = (int)ring.entry->children.size();
    const int index = editModePieWedgeAt(offset, count, centreRadius());

    if (index < 0) {
        if ((_rings.size() > 1) && ring.leftCentre) {
            ascend(globalPos);
        } else if (_lit != -1) {
            _lit = -1;
            update();
        }

        return;
    }
    ring.leftCentre = true;
    if (index != _lit) {
        _lit = index;
        update();
    }

    const double distance = std::sqrt(offset.x() * offset.x() + offset.y() * offset.y());

    if ((distance > ringRadius()) && ring.entry->children[index].hasChildren()) {
        descendLit(globalPos);
    }
}

bool
EditModePieMenu::descendLit(const QPoint& globalPos)
{
    const EditModePieEntry* lit = getLitEntry();

    if (!lit || !lit->hasChildren()) {
        return false;
    }
    pushRing(lit, globalPos);

    return true;
}

QStringList
EditModePieMenu::getEntryLabels() const
{
    QStringList labels;
    const EditModePieEntry* ring = getRing();

    if (ring) {
        for (std::size_t i = 0; i < ring->children.size(); ++i) {
            labels.push_back(ring->children[i].label);
        }
    }

    return labels;
}

QString
EditModePieMenu::getLitLabel() const
{
    const EditModePieEntry* lit = getLitEntry();

    return lit ? lit->label : QString();
}

int
EditModePieMenu::getCurrentIndex() const
{
    const EditModePieEntry* ring = getRing();

    if (!ring || !_current) {
        return -1;
    }
    for (std::size_t i = 0; i < ring->children.size(); ++i) {
        if (ring->children[i].holds(_current)) {
            return (int)i;
        }
    }

    return -1;
}

QStringList
EditModePieMenu::getPathLabels() const
{
    QStringList labels;

    for (std::size_t i = 1; i < _rings.size(); ++i) {
        labels.push_back(_rings[i].entry->label);
    }

    return labels;
}

QRect
EditModePieMenu::labelRect(int index,
                           int count,
                           const EditModePieEntry& entry) const
{
    // Measured bold so the lit label, drawn bold, never outgrows its pill or the window mask.
    const QFontMetrics fm(editModePixelFont(font(), kLabelFontPx, true));
    const double swatch = labelHasSwatch(entry) ? 2. * swatchRadius() + swatchGap() : 0.;
    const double w = fm.horizontalAdvance(entry.label) + swatch + 2. * labelPadX();
    const double h = fm.height() + 2. * labelPadY();
    const QPointF dir = editModePieWedgeDirection(index, count);
    const QPointF anchor = dir * (ringRadius() + labelGap());
    const QPointF centre = anchor + QPointF(0.5 * w * dir.x(), 0.5 * h * dir.y());

    return QRectF(centre.x() - 0.5 * w, centre.y() - 0.5 * h, w, h).toAlignedRect();
}

void
EditModePieMenu::relayout()
{
    if (_rings.empty()) {
        return;
    }

    Ring& ring = _rings.back();
    const int count = (int)ring.entry->children.size();
    const int R = (int)std::ceil(ringRadius()) + 2;
    const QRect disc(-R, -R, 2 * R + 1, 2 * R + 1);
    QRect bounds = disc;
    QRegion region(disc, QRegion::Ellipse);

    for (int i = 0; i < count; ++i) {
        const QRect pill = labelRect(i, count, ring.entry->children[i]);

        bounds = bounds.united(pill);
        region = region.united(pill);
    }
    ring.centre = editModePieCentreOnScreen(ring.centre, bounds, colorTrackballScreenRectAt(ring.centre));
    _localCentre = -bounds.topLeft();
    setGeometry(bounds.translated(ring.centre));
    setMask(region.translated(_localCentre));
    update();
}

void
EditModePieMenu::drawWedgeIcon(QPainter& p,
                               const EditModePieEntry& entry,
                               const QPointF& at) const
{
    const double r = iconRadius();

    if (entry.type == eEditModePieEntryMore) {
        p.setPen(Qt::NoPen);
        p.setBrush(editModeDimColour());
        for (int i = -1; i <= 1; ++i) {
            p.drawEllipse(at + QPointF(i * r * 0.5, 0), r * 0.13, r * 0.13);
        }

        return;
    }
    if (entry.type == eEditModePieEntryGroup) {
        return;
    }
    if (entry.editKind == eEditModeKindColor) {
        p.setPen(QPen(editModeDimColour(), editModeDpi(1.2)));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(at, r * 0.55, r * 0.55);

        return;
    }
    drawValueModeGlyph(p, entry.editKind, at, r, r * 0.72, r * 0.68, true);
}

void
EditModePieMenu::paintEvent(QPaintEvent* /*e*/)
{
    const EditModePieEntry* ring = getRing();

    if (!ring) {
        return;
    }

    QPainter p(this);

    p.setRenderHint(QPainter::Antialiasing, true);

    const QPointF c(_localCentre);
    const double R = ringRadius();
    const double r0 = centreRadius();
    const int count = (int)ring->children.size();
    const double span = (count > 0) ? 360. / count : 360.;
    const QColor accent = colorTrackballHudAccent();
    const QRectF outer(c.x() - R, c.y() - R, 2 * R, 2 * R);
    const QRectF inner(c.x() - r0, c.y() - r0, 2 * r0, 2 * r0);
    const double arcPen = editModeDpi(2);
    const QRectF rim = outer.adjusted(arcPen, arcPen, -arcPen, -arcPen);
    const bool hasLit = (_lit >= 0) && (_lit < count);

    p.setPen(QPen(colorTrackballHudEdge(), editModeDpi(1)));
    p.setBrush(editModeWithAlpha(colorTrackballHudFill(), kRingAlpha));
    p.drawEllipse(outer);

    if (hasLit) {
        QPainterPath wedge;

        if (count == 1) {
            wedge.addEllipse(outer);
            wedge.addEllipse(inner);
            wedge.setFillRule(Qt::OddEvenFill);
        } else {
            const double start = qtAngle(editModePieWedgeAngle(_lit, count) + 0.5 * span);

            wedge.arcMoveTo(outer, start);
            wedge.arcTo(outer, start, span);
            wedge.arcTo(inner, start + span, -span);
            wedge.closeSubpath();
        }
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 255, 255, 16));
        p.drawPath(wedge);
    }

    if (count > 1) {
        const double gap = editModeDpi(3);

        p.setPen(QPen(QColor(255, 255, 255, 20), editModeDpi(1)));
        for (int i = 0; i < count; ++i) {
            const double border = editModePieWedgeAngle(i, count) - 0.5 * span;
            const double radians = border * 3.14159265358979323846 / 180.;
            const QPointF dir(std::sin(radians), -std::cos(radians));

            p.drawLine(c + dir * (r0 + gap), c + dir * (R - gap));
        }
    }

    const int current = getCurrentIndex();

    // The current knob's wedge keeps a faint arc so the lit arc stays the one that stands out.
    for (int pass = 0; pass < 2; ++pass) {
        const int index = (pass == 0) ? current : (hasLit ? _lit : -1);

        if (index < 0) {
            continue;
        }
        p.setPen(QPen((pass == 0) ? editModeWithAlpha(accent, 110) : accent, arcPen, Qt::SolidLine, Qt::FlatCap));
        p.setBrush(Qt::NoBrush);
        if (count == 1) {
            p.drawEllipse(rim);
        } else {
            const double start = qtAngle(editModePieWedgeAngle(index, count) + 0.5 * span);

            p.drawArc(rim, (int)std::lround(start * 16.), (int)std::lround(span * 16.));
        }
    }

    p.setPen(QPen(QColor(255, 255, 255, 18), editModeDpi(1)));
    p.setBrush(QColor(0, 0, 0, 70));
    p.drawEllipse(inner);

    const double iconAt = 0.5 * (r0 + R);
    const QFont labelFont = editModePixelFont(font(), kLabelFontPx);
    const QFont litLabelFont = editModePixelFont(font(), kLabelFontPx, true);
    const double radius = colorTrackballHudBlockRadius();

    for (int i = 0; i < count; ++i) {
        const EditModePieEntry& entry = ring->children[i];
        const bool lit = (i == _lit);
        const QPointF dir = editModePieWedgeDirection(i, count);
        const QPointF at = (count == 1) ? (c + QPointF(0, -iconAt)) : (c + dir * iconAt);

        p.setOpacity(lit ? 0.85 : 0.5);
        drawWedgeIcon(p, entry, at);
        if (entry.hasChildren()) {
            const QPointF perp(-dir.y(), dir.x());
            const QPointF tip = c + dir * (R - editModeDpi(6));
            const QPointF base = c + dir * (R - editModeDpi(10));
            QPolygonF arrow;

            arrow << tip << (base + perp * editModeDpi(3)) << (base - perp * editModeDpi(3));
            p.setPen(Qt::NoPen);
            p.setBrush(lit ? accent : editModeDimColour());
            p.drawPolygon(arrow);
        }
        p.setOpacity(1.);

        const QRectF pill = QRectF(labelRect(i, count, entry).translated(_localCentre));

        p.setPen(QPen(lit ? editModeWithAlpha(accent, 150) : colorTrackballHudEdge(), editModeDpi(1)));
        p.setBrush(lit ? QColor(40, 40, 40, kPillAlpha) : editModeWithAlpha(colorTrackballHudFill(), kPillAlpha));
        p.drawRoundedRect(pill.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);

        QRectF textRect = pill.adjusted(labelPadX(), 0, -labelPadX(), 0);
        QColor swatch;

        if (labelHasSwatch(entry)) {
            const double sr = swatchRadius();
            const QPointF dot(textRect.left() + sr, pill.center().y());

            if (swatchColour(entry, &swatch)) {
                p.setPen(QPen(QColor(0, 0, 0, 160), editModeDpi(1)));
                p.setBrush(swatch);
            } else {
                p.setPen(QPen(editModeDimColour(), editModeDpi(1)));
                p.setBrush(Qt::NoBrush);
            }
            p.drawEllipse(dot, sr, sr);
            textRect.setLeft(textRect.left() + 2. * sr + swatchGap());
        }
        p.setFont(lit ? litLabelFont : labelFont);
        p.setPen(lit ? kLitLabelColour : kLabelColour);
        p.drawText(textRect, Qt::AlignCenter, entry.label);
    }
} // EditModePieMenu::paintEvent

NATRON_NAMESPACE_EXIT
