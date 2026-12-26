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

#include "Global/Macros.h"

#include <cmath>
#include <vector>

#include <gtest/gtest.h>

#include "Gui/EdgeLabelPlacement.h"

NATRON_NAMESPACE_USING
NATRON_NAMESPACE_USING

namespace {
const QSizeF kText(42., 16.);

QRectF
textBox(const PipeLabelLayout& layout,
        const QSizeF& text)
{
    return QRectF(layout.topLeft, text);
}

QRectF
plateBox(const PipeLabelLayout& layout)
{
    return layout.plate.translated(layout.topLeft);
}

// Whether box comes within margin of the segment's line between its ends.
bool
boxTouchesSegment(const QRectF& box,
                  const QLineF& segment,
                  double margin)
{
    const QRectF grown = box.adjusted(-margin, -margin, margin, margin);
    for (int i = 0; i <= 200; ++i) {
        if (grown.contains(segment.pointAt(i / 200.))) {
            return true;
        }
    }

    return false;
}

// The length of the cubic from a through b and c to d up to parameter t, by summing short chords.
double
cubicLengthTo(const QPointF& a,
              const QPointF& b,
              const QPointF& c,
              const QPointF& d,
              double t)
{
    const int steps = 4000;
    double length = 0.;
    QPointF previous = a;
    for (int i = 1; i <= steps; ++i) {
        const double u = t * i / steps;
        const double v = 1. - u;
        const QPointF p = a * (v * v * v) + b * (3. * v * v * u) + c * (3. * v * u * u) + d * (u * u * u);
        length += QLineF(previous, p).length();
        previous = p;
    }

    return length;
}

// The arrows of a classic node's unconnected inputs, fanned over its top as the radial layout
// lays them: n inputs at even angles across the top half, plus a mask straight out to the right.
std::vector<DanglingInputArrow>
fannedArrows(const QRectF& body,
             int n,
             double arrowLength,
             const std::vector<QSizeF>& texts)
{
    std::vector<DanglingInputArrow> arrows;
    const QPointF centre = body.center();
    for (int i = 0; i <= n; ++i) {
        const double angle = (i < n) ? (M_PI * (i + 1) / (n + 1)) : 0.;
        const QPointF t(std::cos(angle), -std::sin(angle));
        // Where the ray from the centre leaves the body.
        const double sx = (std::abs(t.x()) > 1e-9) ? (body.width() / 2. / std::abs(t.x())) : 1e9;
        const double sy = (std::abs(t.y()) > 1e-9) ? (body.height() / 2. / std::abs(t.y())) : 1e9;
        const QPointF start = centre + t * std::min(sx, sy);
        DanglingInputArrow arrow;
        arrow.nodeToFreeEnd = QLineF(start, start + t * arrowLength);
        arrow.textSize = texts[i % texts.size()];
        arrows.push_back(arrow);
    }

    return arrows;
}
} // namespace

TEST(EdgeLabelPlacement, MidPipeLabelIsCentredOnAStraightPipe)
{
    const QLineF pipes[] = {
        QLineF(QPointF(0., 0.), QPointF(200., 0.)),
        QLineF(QPointF(0., 200.), QPointF(0., 0.)),
        QLineF(QPointF(10., 20.), QPointF(160., 170.)),
    };
    for (const QLineF& pipe : pipes) {
        const PipeLabelLayout layout = placeMidPipeLabel(pipe, kText);
        EXPECT_TRUE(layout.visible);
        const QPointF centre = textBox(layout, kText).center();
        EXPECT_NEAR(centre.x(), pipe.pointAt(0.5).x(), 1e-9);
        EXPECT_NEAR(centre.y(), pipe.pointAt(0.5).y(), 1e-9);
    }
}

TEST(EdgeLabelPlacement, MidPipeLabelSitsHalfwayAlongABezierByLength)
{
    // A lopsided curve, whose parameter's half is far from its length's half.
    const QPointF a(0., 0.);
    const QPointF b(0., 300.);
    const QPointF c(40., 40.);
    const QPointF d(400., 60.);
    QPainterPath pipe(a);
    pipe.cubicTo(b, c, d);

    const QPointF anchor = pipeLabelAnchor(pipe);
    const double total = cubicLengthTo(a, b, c, d, 1.);
    // The parameter whose point the anchor is, found by its distance to the curve.
    double bestT = 0.;
    double bestDistance = 1e9;
    for (int i = 0; i <= 4000; ++i) {
        const double u = i / 4000.;
        const double v = 1. - u;
        const QPointF p = a * (v * v * v) + b * (3. * v * v * u) + c * (3. * v * u * u) + d * (u * u * u);
        const double distance = QLineF(p, anchor).length();
        if (distance < bestDistance) {
            bestDistance = distance;
            bestT = u;
        }
    }
    EXPECT_LT(bestDistance, 0.5);
    EXPECT_NEAR(cubicLengthTo(a, b, c, d, bestT), total / 2., total * 0.01);

    const PipeLabelLayout layout = placeMidPipeLabel(pipe, kText);
    EXPECT_TRUE(layout.visible);
    const QPointF centre = textBox(layout, kText).center();
    EXPECT_NEAR(centre.x(), anchor.x(), 1e-9);
    EXPECT_NEAR(centre.y(), anchor.y(), 1e-9);
}

TEST(EdgeLabelPlacement, PlateIsTheTextGrown)
{
    const PipeLabelLayout layout = placeMidPipeLabel(QLineF(QPointF(0., 0.), QPointF(200., 0.)), kText);

    EXPECT_EQ(layout.plate, QRectF(-kPipeLabelPlateMargin, -kPipeLabelPlateMargin, kText.width() + 2. * kPipeLabelPlateMargin, kText.height() + 2. * kPipeLabelPlateMargin));
}

TEST(EdgeLabelPlacement, ShortPipesHideTheLabel)
{
    // Under twice the text's height.
    EXPECT_FALSE(placeMidPipeLabel(QLineF(QPointF(0., 0.), QPointF(0., 2. * kText.height() - 1.)), QSizeF(10., kText.height())).visible);
    // Under the text's width.
    EXPECT_FALSE(placeMidPipeLabel(QLineF(QPointF(0., 0.), QPointF(kText.width() - 1., 0.)), kText).visible);
    EXPECT_TRUE(placeMidPipeLabel(QLineF(QPointF(0., 0.), QPointF(kText.width(), 0.)), kText).visible);
    QPainterPath curve(QPointF(0., 0.));
    curve.cubicTo(QPointF(5., 0.), QPointF(10., 0.), QPointF(15., 0.));
    EXPECT_FALSE(placeMidPipeLabel(curve, kText).visible);
}

TEST(EdgeLabelPlacement, DanglingLabelsClearTheirArrowAndTheNode)
{
    const QRectF body(0., 0., 104., 30.);
    const std::vector<QSizeF> texts = { QSizeF(12., 16.), QSizeF(42., 16.), QSizeF(20., 16.) };
    for (int n = 1; n <= 6; ++n) {
        for (double arrowLength : { 0., 10., 35., 80. }) {
            const std::vector<DanglingInputArrow> arrows = fannedArrows(body, n, arrowLength, texts);
            const double width = 4.;
            const std::vector<PipeLabelLayout> layouts = placeDanglingInputLabels(arrows, body, width);
            ASSERT_EQ(layouts.size(), arrows.size());
            for (std::size_t i = 0; i < arrows.size(); ++i) {
                EXPECT_TRUE(layouts[i].visible);
                const QRectF plate = plateBox(layouts[i]);
                EXPECT_FALSE(plate.intersects(body)) << "n " << n << " length " << arrowLength << " input " << i;
                EXPECT_FALSE(boxTouchesSegment(plate, arrows[i].nodeToFreeEnd, width / 2.))
                    << "n " << n << " length " << arrowLength << " input " << i;
            }
        }
    }
}

TEST(EdgeLabelPlacement, DanglingLabelsDoNotOverlap)
{
    const QRectF body(0., 0., 104., 30.);
    const std::vector<QSizeF> texts = { QSizeF(12., 16.), QSizeF(60., 16.), QSizeF(20., 16.), QSizeF(36., 16.) };
    for (int n = 1; n <= 8; ++n) {
        for (double arrowLength : { 0., 10., 35. }) {
            const std::vector<DanglingInputArrow> arrows = fannedArrows(body, n, arrowLength, texts);
            const std::vector<PipeLabelLayout> layouts = placeDanglingInputLabels(arrows, body, 4.);
            for (std::size_t i = 0; i < layouts.size(); ++i) {
                for (std::size_t j = i + 1; j < layouts.size(); ++j) {
                    EXPECT_FALSE(plateBox(layouts[i]).intersects(plateBox(layouts[j])))
                        << "n " << n << " length " << arrowLength << " inputs " << i << " and " << j;
                }
            }
        }
    }
}

TEST(EdgeLabelPlacement, DanglingLabelsMoveOnlyOutAlongTheirArrow)
{
    // Two arrows side by side pointing up, closer than their labels are wide: the second label
    // moves further up its arrow, not sideways.
    const QRectF body(0., 0., 104., 30.);
    std::vector<DanglingInputArrow> arrows(2);
    arrows[0].nodeToFreeEnd = QLineF(QPointF(50., 0.), QPointF(50., -35.));
    arrows[1].nodeToFreeEnd = QLineF(QPointF(60., 0.), QPointF(60., -35.));
    arrows[0].textSize = kText;
    arrows[1].textSize = kText;
    const std::vector<PipeLabelLayout> layouts = placeDanglingInputLabels(arrows, body, 4.);

    EXPECT_NEAR(textBox(layouts[0], kText).center().x(), 50., 1e-9);
    EXPECT_NEAR(textBox(layouts[1], kText).center().x(), 60., 1e-9);
    EXPECT_LT(textBox(layouts[1], kText).bottom(), textBox(layouts[0], kText).top());
    EXPECT_FALSE(plateBox(layouts[0]).intersects(plateBox(layouts[1])));
}

TEST(EdgeLabelPlacement, DanglingLabelOfALoneArrowSitsJustPastItsEnd)
{
    const QRectF body(0., 0., 104., 30.);
    std::vector<DanglingInputArrow> arrows(1);
    arrows[0].nodeToFreeEnd = QLineF(QPointF(52., 0.), QPointF(52., -35.));
    arrows[0].textSize = kText;
    const double width = 4.;
    const PipeLabelLayout layout = placeDanglingInputLabels(arrows, body, width)[0];

    EXPECT_NEAR(plateBox(layout).bottom(), -35. - width / 2. - kPipeLabelGap, 1e-9);
    EXPECT_NEAR(textBox(layout, kText).center().x(), 52., 1e-9);
}
