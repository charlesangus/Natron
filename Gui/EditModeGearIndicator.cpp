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

#include "EditModeGearIndicator.h"

#include <algorithm>
#include <cmath>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QFont>
#include <QFontMetricsF>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QPen>
#include <QPolygonF>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/EditModeRuler.h"

#include "Gui/ColorTrackballHud.h"

NATRON_NAMESPACE_ENTER

namespace {

// Sizes before DPI scaling.
const double kBarGap = 5.;
const double kBarHeight = 5.;
const double kCompactBarHeight = 4.;
const double kBarCaptionGap = 3.;
const double kCaptionPx = 11.;
const double kCompactCaptionPx = 9.;
const double kArcOffset = 9.;
const double kArcCaptionOffset = 15.;
const double kArcCaptionWidth = 48.;
const double kArcCaptionHeight = 16.;
const double kArcLitWidth = 5.;
const double kArcDimWidth = 3.;
// Arc segments in degrees, counter-clockwise from the right with y up: under the ring, finest
// gear on the left.
const double kArcSegments[kEditModeGearCount][2] = { { 212., 237. }, { 241., 266. }, { 270., 295. }, { 299., 324. } };

// Where text centred in rect starts and sits on its baseline, so the painted glyphs and the
// mask built from their outlines line up exactly.
QPointF
centredBaseline(const QFont& font,
                const QRectF& rect,
                const QString& text,
                bool alignTop)
{
    const QFontMetricsF fm(font);
    const double x = rect.center().x() - 0.5 * fm.horizontalAdvance(text);
    const double y = alignTop ? rect.top() + fm.ascent() : rect.center().y() + 0.5 * (fm.ascent() - fm.descent());

    return QPointF(x, y);
}

QRegion
pathRegion(const QPainterPath& path,
           double grow)
{
    QPainterPathStroker stroker;

    stroker.setWidth(std::max(1., grow));
    stroker.setCapStyle(Qt::RoundCap);
    stroker.setJoinStyle(Qt::RoundJoin);

    const QPainterPath outline = stroker.createStroke(path).united(path);
    QRegion region;

    for (const QPolygonF& polygon : outline.toFillPolygons()) {
        region = region.united(QRegion(polygon.toPolygon(), Qt::WindingFill));
    }

    return region;
}

QRegion
textRegion(const QFont& font,
           const QPointF& baseline,
           const QString& text)
{
    QPainterPath path;

    path.addText(baseline, font, text);

    return pathRegion(path, 2.);
}

double
captionPx(bool compact)
{
    return compact ? kCompactCaptionPx : kCaptionPx;
}

QRectF
barCaptionRect(const QRectF& segment,
               bool compact)
{
    return QRectF(segment.left(), segment.bottom() + editModeDpi(kBarCaptionGap), segment.width(), editModeDpi(captionPx(compact) + 4.));
}

QPainterPath
arcSegmentPath(const QPointF& c,
               double r,
               int index)
{
    QPainterPath path;
    const int steps = 30;

    for (int i = 0; i <= steps; ++i) {
        const double a = (kArcSegments[index][0] + (kArcSegments[index][1] - kArcSegments[index][0]) * i / steps) * M_PI / 180.;
        const QPointF pt(c.x() + r * std::cos(a), c.y() - r * std::sin(a));

        if (i == 0) {
            path.moveTo(pt);
        } else {
            path.lineTo(pt);
        }
    }

    return path;
}

QRectF
arcCaptionRect(const QPointF& c,
               double r,
               int index)
{
    const double am = 0.5 * (kArcSegments[index][0] + kArcSegments[index][1]) * M_PI / 180.;
    const double rr = r + editModeDpi(kArcCaptionOffset);
    const QPointF t(c.x() + rr * std::cos(am), c.y() - rr * std::sin(am));
    const double w = editModeDpi(kArcCaptionWidth);
    const double h = editModeDpi(kArcCaptionHeight);

    return QRectF(t.x() - 0.5 * w, t.y() - 0.5 * h, w, h);
}

} // namespace

double
editModeDpi(double v)
{
    return appPTR ? TO_DPIY(v) : v;
}

QColor
editModeWithAlpha(const QColor& c,
                  int alpha)
{
    QColor out(c);

    out.setAlpha(alpha);

    return out;
}

QColor
editModeDimColour()
{
    return QColor(170, 170, 170);
}

QFont
editModePixelFont(const QFont& base,
                  double px,
                  bool bold)
{
    QFont f(base);

    f.setPixelSize(std::max(1, (int)std::lround(editModeDpi(px))));
    f.setBold(bold);

    return f;
}

QString
editModeGearCaption(int index)
{
    const char* const captions[kEditModeGearCount] = { "\xC3\x97"
                                                       "0.01",
                                                       "\xC3\x97"
                                                       "0.1",
                                                       "\xC3\x97"
                                                       "1",
                                                       "\xC3\x97"
                                                       "4" };

    return QString::fromUtf8(captions[std::max(0, std::min(kEditModeGearCount - 1, index))]);
}

double
editModeGearBarHeight(bool compact,
                      bool captions)
{
    const double bar = compact ? kCompactBarHeight : kBarHeight;

    return editModeDpi(bar + kBarCaptionGap + (captions ? captionPx(compact) + 5. : 2.));
}

QRectF
editModeGearBarSegmentRect(const QRectF& bar,
                           int index,
                           bool compact)
{
    const double gap = editModeDpi(kBarGap);
    const double w = (bar.width() - (kEditModeGearCount - 1) * gap) / kEditModeGearCount;

    return QRectF(bar.left() + index * (w + gap), bar.top() + 1., w, editModeDpi(compact ? kCompactBarHeight : kBarHeight));
}

void
paintEditModeGearBar(QPainter& p,
                     const QFont& base,
                     const QRectF& bar,
                     double gear,
                     bool compact,
                     bool captions)
{
    const int lit = editModeGearIndex(gear);
    const QColor accent = colorTrackballHudAccent();

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    for (int i = 0; i < kEditModeGearCount; ++i) {
        const QRectF segment = editModeGearBarSegmentRect(bar, i, compact);
        const double radius = 0.5 * segment.height();

        p.setPen(Qt::NoPen);
        p.setBrush((i == lit) ? accent : editModeWithAlpha(editModeDimColour(), 90));
        p.drawRoundedRect(segment, radius, radius);
        if (captions) {
            const QFont font = editModePixelFont(base, captionPx(compact), i == lit);
            const QString text = editModeGearCaption(i);

            p.setFont(font);
            p.setPen((i == lit) ? accent : editModeWithAlpha(editModeDimColour(), 170));
            p.drawText(centredBaseline(font, barCaptionRect(segment, compact), text, true), text);
        }
    }
    p.restore();
}

QRegion
editModeGearBarRegion(const QFont& base,
                      const QRectF& bar,
                      bool compact,
                      bool captions)
{
    QRegion region;

    for (int i = 0; i < kEditModeGearCount; ++i) {
        const QRectF segment = editModeGearBarSegmentRect(bar, i, compact);

        region = region.united(QRegion(segment.toAlignedRect()));
        if (captions) {
            // The lit caption is bold and the widest, so every caption is masked as if lit.
            const QFont font = editModePixelFont(base, captionPx(compact), true);
            const QString text = editModeGearCaption(i);

            region = region.united(textRegion(font, centredBaseline(font, barCaptionRect(segment, compact), text, true), text));
        }
    }

    return region;
}

EditModeGearArcWidget::EditModeGearArcWidget(QWidget* parent)
    : QWidget(parent)
    , _ringRadius(100.)
    , _gear(1.)
    , _captions(true)
{
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    // The widget overlaps the disc's lower half; without this the application style sheet's
    // QWidget background is painted over the disc.
    setAttribute(Qt::WA_NoSystemBackground, true);
    setFocusPolicy(Qt::NoFocus);
    setObjectName(QString::fromUtf8("EditModeGearArc"));
    setProperty("editModeGear", editModeGearCaption(getLitSegment()));
    setProperty("editModeGearCaptions", _captions);
}

EditModeGearArcWidget::~EditModeGearArcWidget()
{
}

int
EditModeGearArcWidget::reach(bool captions)
{
    const double arc = kArcOffset + 0.5 * kArcLitWidth + 1.;
    const double caption = kArcOffset + kArcCaptionOffset + 0.5 * kArcCaptionHeight + 1.;

    return (int)std::ceil(editModeDpi(captions ? caption : arc));
}

void
EditModeGearArcWidget::setRingRadius(double radius)
{
    if (radius != _ringRadius) {
        _ringRadius = radius;
        update();
    }
}

void
EditModeGearArcWidget::setGear(double gear)
{
    if (gear != _gear) {
        _gear = gear;
        setProperty("editModeGear", editModeGearCaption(getLitSegment()));
        update();
    }
}

void
EditModeGearArcWidget::setCaptionsShown(bool shown)
{
    if (shown != _captions) {
        _captions = shown;
        setProperty("editModeGearCaptions", _captions);
        update();
    }
}

int
EditModeGearArcWidget::getLitSegment() const
{
    return editModeGearIndex(_gear);
}

double
EditModeGearArcWidget::extentBelowCentre() const
{
    const double r = _ringRadius + editModeDpi(kArcOffset);
    double below = r + editModeDpi(0.5 * kArcLitWidth);

    if (_captions) {
        for (int i = 0; i < kEditModeGearCount; ++i) {
            below = std::max(below, arcCaptionRect(QPointF(0., 0.), r, i).bottom());
        }
    }

    return below;
}

QRegion
EditModeGearArcWidget::paintedRegion() const
{
    const QPointF c(0.5 * width(), 0.);
    const double r = _ringRadius + editModeDpi(kArcOffset);
    QRegion region;

    for (int i = 0; i < kEditModeGearCount; ++i) {
        region = region.united(pathRegion(arcSegmentPath(c, r, i), editModeDpi(kArcLitWidth) + 2.));
        if (_captions) {
            const QFont f = editModePixelFont(this->font(), kCaptionPx, true);
            const QString text = editModeGearCaption(i);

            region = region.united(textRegion(f, centredBaseline(f, arcCaptionRect(c, r, i), text, false), text));
        }
    }

    return region;
}

void
EditModeGearArcWidget::paintEvent(QPaintEvent* /*e*/)
{
    QPainter p(this);
    const QPointF c(0.5 * width(), 0.);
    const double r = _ringRadius + editModeDpi(kArcOffset);
    const int lit = getLitSegment();
    const QColor accent = colorTrackballHudAccent();

    p.setRenderHint(QPainter::Antialiasing, true);
    for (int i = 0; i < kEditModeGearCount; ++i) {
        const bool isLit = (i == lit);

        p.setPen(QPen(isLit ? accent : editModeWithAlpha(editModeDimColour(), 90), editModeDpi(isLit ? kArcLitWidth : kArcDimWidth), Qt::SolidLine, Qt::RoundCap));
        p.setBrush(Qt::NoBrush);
        p.drawPath(arcSegmentPath(c, r, i));
        if (_captions) {
            const QFont font = editModePixelFont(this->font(), kCaptionPx, isLit);
            const QString text = editModeGearCaption(i);

            p.setFont(font);
            p.setPen(isLit ? accent : editModeWithAlpha(editModeDimColour(), 170));
            p.drawText(centredBaseline(font, arcCaptionRect(c, r, i), text, false), text);
        }
    }
}

NATRON_NAMESPACE_EXIT
