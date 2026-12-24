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

#include "EditModeRulerWidget.h"

#include <algorithm>
#include <cmath>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QFont>
#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"

#include "Gui/ColorTrackballHud.h"
#include "Gui/EditModeGearIndicator.h"

NATRON_NAMESPACE_ENTER

namespace {

// Sizes before DPI scaling.
const double kWidth = 440.;
const double kHeight = 76.;
const double kCompactWidth = 176.;
const double kCompactHeight = 42.;
const double kRadius = 10.;
const double kCompactRadius = 7.;
const double kTop = 14.;
const double kCompactTop = 7.;
const double kTickLengths[3] = { 22., 15., 9. };
const double kCompactTickLengths[3] = { 10., 7., 4. };
const double kLabelPx = 11.;
const double kCompactLabelPx = 9.;
const double kLabelGap = 6.;
const double kLabelEdge = 12.;
const double kLabelNeedleClearance = 4.;
const double kFade = 46.;
const double kCompactFade = 24.;
const double kCuePx = 13.;
const double kCompactCuePx = 10.;
const double kBarGap = 5.;

const QColor kTextColour(232, 232, 232);
const QColor kDimColour(170, 170, 170);
const QColor kGlyphColour(222, 222, 222);
const QColor kRaisedColour(71, 71, 71);
const QColor kSunkenColour(31, 31, 31);

double
dpi(double v)
{
    return appPTR ? TO_DPIY(v) : v;
}

QFont
pixelFont(const QFont& base,
          double px)
{
    QFont f(base);

    f.setPixelSize(std::max(1, (int)std::lround(dpi(px))));

    return f;
}

QColor
withAlpha(const QColor& c,
          int alpha)
{
    QColor out(c);

    out.setAlpha(alpha);

    return out;
}

} // namespace

EditModeRulerWidget::EditModeRulerWidget(QWidget* parent)
    : QWidget(parent)
    , _spec()
    , _rates()
    , _dimension(0)
    , _start(0.)
    , _travel(0.)
    , _gear(1.)
    , _strokeActive(false)
    , _compact(false)
    , _captions(true)
    , _input()
{
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setFocusPolicy(Qt::NoFocus);
    setObjectName(QString::fromUtf8("EditModeRulerWidget"));
    rebuild();
    resize(sizeHint());
}

EditModeRulerWidget::~EditModeRulerWidget()
{
}

void
EditModeRulerWidget::setSource(const EditModeValueStrokeSpec& spec,
                               const EditModeValueRates& rates,
                               int dimension,
                               double start,
                               double travel,
                               bool strokeActive)
{
    _spec = spec;
    _rates = rates;
    _dimension = dimension;
    _start = start;
    _travel = travel;
    _strokeActive = strokeActive;
    rebuild();
}

void
EditModeRulerWidget::setGear(double gear)
{
    if (gear != _gear) {
        _gear = gear;
        rebuild();
    }
}

void
EditModeRulerWidget::setCompact(bool compact)
{
    if (compact != _compact) {
        _compact = compact;
        rebuild();
        resize(sizeHint());
    }
}

void
EditModeRulerWidget::setCaptionsShown(bool shown)
{
    if (shown != _captions) {
        _captions = shown;
        setProperty("editModeGearCaptions", _captions);
        resize(sizeHint());
        update();
    }
}

int
EditModeRulerWidget::getLitGearSegment() const
{
    return editModeGearIndex(_gear);
}

void
EditModeRulerWidget::rebuild()
{
    _input = makeEditModeRulerInput(_spec, _rates, _dimension, _start, _travel, _gear);
    _input.width = dpi(_compact ? kCompactWidth : kWidth);
    _input.compact = _compact;
    setProperty("editModeRulerKind", (int)_spec.kind);
    setProperty("editModeRulerValue", _input.current);
    setProperty("editModeRulerStart", _input.start);
    setProperty("editModeRulerReversed", _input.valuePerPixel < 0.);
    setProperty("editModeGear", editModeGearCaption(getLitGearSegment()));
    setProperty("editModeRulerTape", getTapeRect());
    setProperty("editModeRulerCompact", _compact);
    setProperty("editModeGearCaptions", _captions);
    update();
}

EditModeRulerLayout
EditModeRulerWidget::getLayout() const
{
    return layoutEditModeRuler(_input);
}

QRect
EditModeRulerWidget::getTapeRect() const
{
    return QRect(0, 0, (int)std::lround(dpi(_compact ? kCompactWidth : kWidth)), (int)std::lround(dpi(_compact ? kCompactHeight : kHeight)));
}

QRect
EditModeRulerWidget::getGearBarRect() const
{
    const QRect tape = getTapeRect();

    return QRect(0, tape.bottom() + 1 + (int)std::lround(dpi(kBarGap)), tape.width(), (int)std::ceil(editModeGearBarHeight(_compact, _captions)));
}

QSize
EditModeRulerWidget::sizeHint() const
{
    const QRect bar = getGearBarRect();

    return QSize(bar.width(), bar.bottom() + 1);
}

QRegion
EditModeRulerWidget::paintedRegion() const
{
    const QRect tape = getTapeRect();
    const double radius = dpi(_compact ? kCompactRadius : kRadius);

    return colorTrackballRoundedRegion(tape, radius).united(editModeGearBarRegion(font(), QRectF(getGearBarRect()), _compact, _captions));
}

void
EditModeRulerWidget::paintEvent(QPaintEvent* /*e*/)
{
    QPainter p(this);
    const QRectF tape(getTapeRect());
    const double W = tape.width();
    const double H = tape.height();
    const double cx = 0.5 * W;
    const double radius = dpi(_compact ? kCompactRadius : kRadius);
    const double top = dpi(_compact ? kCompactTop : kTop);
    const double* lengths = _compact ? kCompactTickLengths : kTickLengths;
    const QColor accent = colorTrackballHudAccent();
    const EditModeRulerLayout layout = getLayout();

    p.setRenderHint(QPainter::Antialiasing, true);

    QPainterPath outline;
    outline.addRoundedRect(tape.adjusted(1., 1., -1., -1.), radius, radius);
    p.setPen(QPen(kRaisedColour, 2.));
    p.setBrush(kSunkenColour);
    p.drawPath(outline);
    p.setClipPath(outline);

    if (_strokeActive) {
        const double sx = layout.startX;

        p.setPen(Qt::NoPen);
        p.setBrush(withAlpha(accent, 140));
        p.drawRect(QRectF(cx + std::min(0., sx), top - dpi(_compact ? 3. : 5.), std::abs(sx), dpi(_compact ? 3. : 4.)));
    }

    const QFont labelFont = pixelFont(font(), _compact ? kCompactLabelPx : kLabelPx);
    const QFontMetricsF labelMetrics(labelFont);
    double lastRight = -1e9;

    p.setFont(labelFont);
    for (const EditModeRulerTick& t : layout.ticks) {
        const double x = cx + t.x;

        if ((x < -2.) || (x > W + 2.)) {
            continue;
        }
        switch (t.level) {
        case eEditModeRulerTickMajor:
            p.setPen(QPen(kGlyphColour, 1.4));
            break;
        case eEditModeRulerTickMid:
            p.setPen(QPen(kDimColour, 1.));
            break;
        case eEditModeRulerTickMinor:
            p.setPen(QPen(withAlpha(kDimColour, 150), 1.));
            break;
        }
        p.drawLine(QPointF(x, top), QPointF(x, top + dpi(lengths[t.level])));
        if (t.label.empty()) {
            continue;
        }

        const QString label = QString::fromUtf8(t.label.c_str());
        const double tw = labelMetrics.horizontalAdvance(label);
        // Labels never overlap, crowd the ends or hide under the needle; the ticks still show.
        if ((x - 0.5 * tw > lastRight + dpi(kLabelGap)) && (x - 0.5 * tw > dpi(kLabelEdge)) && (x + 0.5 * tw < W - dpi(kLabelEdge)) && (std::abs(x - cx) > 0.5 * tw + dpi(kLabelNeedleClearance))) {
            p.setPen(kTextColour);
            p.drawText(QRectF(x - 0.5 * tw - 2., top + dpi(lengths[0] + 3.), tw + 4., dpi(14.)), Qt::AlignCenter, label);
            lastRight = x + 0.5 * tw;
        }
    }

    const double fade = dpi(_compact ? kCompactFade : kFade);
    for (int side = 0; side < 2; ++side) {
        const double x0 = (side == 0) ? 0. : W - fade;
        QLinearGradient g(x0, 0., x0 + fade, 0.);

        g.setColorAt(0., (side == 0) ? kSunkenColour : withAlpha(kSunkenColour, 0));
        g.setColorAt(1., (side == 0) ? withAlpha(kSunkenColour, 0) : kSunkenColour);
        p.fillRect(QRectF(x0, 0., fade, H), QBrush(g));
    }

    if (_strokeActive) {
        const double mx = cx + layout.startX;
        const double s = dpi(_compact ? 4. : 5.);
        const double by = H - dpi(_compact ? 7. : 9.);
        const QPolygonF diamond(QVector<QPointF>() << QPointF(mx, by - s) << QPointF(mx + s, by) << QPointF(mx, by + s) << QPointF(mx - s, by));

        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 0, 0, 200), 3.));
        p.drawPolygon(diamond);
        p.setPen(QPen(Qt::white, 1.5));
        p.drawPolygon(diamond);
    }
    p.setClipping(false);

    if ((_spec.kind == eEditModeKindRotate) && _captions) {
        // The right cue is lit: it is the way right-or-up travel turns.
        const QString counterClockwise = QString::fromUtf8("\xE2\x86\xBA");
        const QString clockwise = QString::fromUtf8("\xE2\x86\xBB");
        const bool rightIsClockwise = _spec.turnClockwise;
        const double gs = dpi(_compact ? kCompactCuePx : kCuePx);
        const double gy = _compact ? 0. : 1.;

        p.setFont(pixelFont(font(), _compact ? kCompactCuePx : kCuePx));
        p.setPen(kDimColour);
        p.drawText(QRectF(9., gy, gs + 4., gs + 2.), Qt::AlignCenter, rightIsClockwise ? counterClockwise : clockwise);
        p.setPen(accent);
        p.drawText(QRectF(W - 13. - gs, gy, gs + 4., gs + 2.), Qt::AlignCenter, rightIsClockwise ? clockwise : counterClockwise);
    }

    p.setPen(QPen(QColor(0, 0, 0, 200), 4., Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(cx, 3.), QPointF(cx, H - 3.));
    p.setPen(QPen(accent, 2., Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(cx, 3.), QPointF(cx, H - 3.));
    p.setPen(Qt::NoPen);
    p.setBrush(accent);
    p.drawPolygon(QPolygonF(QVector<QPointF>() << QPointF(cx - 5., 0.) << QPointF(cx + 5., 0.) << QPointF(cx, 7.)));

    paintEditModeGearBar(p, font(), QRectF(getGearBarRect()), _gear, _compact, _captions);
}

NATRON_NAMESPACE_EXIT
