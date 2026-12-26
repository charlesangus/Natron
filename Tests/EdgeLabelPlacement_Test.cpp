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

namespace {
const QSizeF kText(42., 16.);

std::vector<QLineF>
testPipes()
{
    std::vector<QLineF> pipes;
    pipes.push_back(QLineF(QPointF(0., 0.), QPointF(200., 0.)));
    pipes.push_back(QLineF(QPointF(200., 0.), QPointF(0., 0.)));
    pipes.push_back(QLineF(QPointF(0., 0.), QPointF(0., 200.)));
    pipes.push_back(QLineF(QPointF(0., 200.), QPointF(0., 0.)));
    pipes.push_back(QLineF(QPointF(0., 0.), QPointF(150., 150.)));
    pipes.push_back(QLineF(QPointF(150., 150.), QPointF(0., 0.)));
    pipes.push_back(QLineF(QPointF(0., 150.), QPointF(150., 0.)));
    pipes.push_back(QLineF(QPointF(150., 0.), QPointF(0., 150.)));

    return pipes;
}

// Signed distance from p to the infinite line through pipe.
double
signedDistance(const QLineF& pipe,
               const QPointF& p)
{
    const double length = pipe.length();

    return ((p.x() - pipe.p1().x()) * pipe.dy() - (p.y() - pipe.p1().y()) * pipe.dx()) / length;
}

// The box is convex, so it stays off the stroke of the whole line when every corner lies on one
// side of it, at least half the stroke width away.
bool
boxClearsStroke(const PipeLabelLayout& layout,
                const QSizeF& text,
                const QLineF& pipe,
                double width)
{
    const std::array<QPointF, 4> corners = pipeLabelCorners(layout, text);
    double lowest = 1e30;
    double highest = -1e30;

    for (std::size_t i = 0; i < corners.size(); ++i) {
        const double d = signedDistance(pipe, corners[i]);
        lowest = std::min(lowest, d);
        highest = std::max(highest, d);
    }

    return (lowest >= width / 2.) || (highest <= -width / 2.);
}

QPointF
boxCentre(const PipeLabelLayout& layout,
          const QSizeF& text)
{
    const std::array<QPointF, 4> corners = pipeLabelCorners(layout, text);

    return (corners[0] + corners[2]) / 2.;
}
} // anonymous namespace

TEST(EdgeLabelPlacement, BesidePipeClearsTheStroke)
{
    const std::vector<QLineF> pipes = testPipes();
    const double widths[] = { 1., 3., 8. };

    for (std::size_t i = 0; i < pipes.size(); ++i) {
        for (double width : widths) {
            for (int plate = 0; plate < 2; ++plate) {
                for (int along = 0; along < 2; ++along) {
                    const PipeLabelLayout layout = placePipeLabel(pipes[i], kText, width, PipeLabelPlacementStyle::BesidePipe,
                                                                  plate != 0, along != 0);
                    EXPECT_TRUE(layout.visible) << "pipe " << i;
                    EXPECT_TRUE(boxClearsStroke(layout, kText, pipes[i], width))
                        << "pipe " << i << " width " << width << " plate " << plate << " along " << along;
                }
            }
        }
    }
}

TEST(EdgeLabelPlacement, BesidePipeIsCentredOnTheMiddle)
{
    const std::vector<QLineF> pipes = testPipes();

    for (std::size_t i = 0; i < pipes.size(); ++i) {
        const PipeLabelLayout layout = placePipeLabel(pipes[i], kText, 3., PipeLabelPlacementStyle::BesidePipe, false, false);
        const QPointF offset = boxCentre(layout, kText) - pipes[i].pointAt(0.5);
        // The offset is across the pipe, never along it.
        const double along = (offset.x() * pipes[i].dx() + offset.y() * pipes[i].dy()) / pipes[i].length();
        EXPECT_NEAR(along, 0., 1e-9) << "pipe " << i;
    }
}

TEST(EdgeLabelPlacement, BesidePipeSitsAboveAHorizontalPipe)
{
    const QLineF pipe(QPointF(0., 100.), QPointF(200., 100.));
    const PipeLabelLayout layout = placePipeLabel(pipe, kText, 4., PipeLabelPlacementStyle::BesidePipe, false, false);

    EXPECT_NEAR(layout.topLeft.x(), 100. - kText.width() / 2., 1e-9);
    EXPECT_NEAR(layout.topLeft.y() + kText.height(), 100. - 2. - kPipeLabelGap, 1e-9);
}

TEST(EdgeLabelPlacement, AlongPipeStaysUpright)
{
    for (int i = 0; i < 16; ++i) {
        const double a = 2. * M_PI * i / 16.;
        const QLineF pipe(QPointF(0., 0.), QPointF(200. * std::cos(a), 200. * std::sin(a)));
        for (int style = 0; style < 3; ++style) {
            const PipeLabelLayout layout = placePipeLabel(pipe, kText, 3., (PipeLabelPlacementStyle)style, false, true);
            EXPECT_GT(layout.rotationDegrees, -90.) << "angle " << i;
            EXPECT_LE(layout.rotationDegrees, 90.) << "angle " << i;
            // The text runs along the pipe: its angle differs from the pipe's by a whole number of half turns.
            const double pipeDegrees = a * 180. / M_PI;
            const double halfTurns = (pipeDegrees - layout.rotationDegrees) / 180.;
            EXPECT_NEAR(halfTurns, std::round(halfTurns), 1e-9) << "angle " << i;
        }
    }
}

TEST(EdgeLabelPlacement, WithoutAlongPipeTheTextIsLevel)
{
    const QLineF pipe(QPointF(0., 0.), QPointF(120., 160.));

    for (int style = 0; style < 3; ++style) {
        EXPECT_EQ(placePipeLabel(pipe, kText, 3., (PipeLabelPlacementStyle)style, false, false).rotationDegrees, 0.);
    }
}

TEST(EdgeLabelPlacement, MiddleMatchesTheLegacyPosition)
{
    const QLineF pipe(QPointF(0., 50.), QPointF(300., 50.));
    const PipeLabelLayout layout = placePipeLabel(pipe, kText, 3., PipeLabelPlacementStyle::Middle, false, false);

    EXPECT_TRUE(layout.visible);
    EXPECT_EQ(layout.topLeft, QPointF(150. - 5., 50. - 10.));
    EXPECT_EQ(layout.rotationDegrees, 0.);
    EXPECT_TRUE(layout.plate.isNull());
}

TEST(EdgeLabelPlacement, PlateIsTheTextGrown)
{
    const QLineF pipe(QPointF(0., 50.), QPointF(300., 50.));

    for (int style = 0; style < 3; ++style) {
        const PipeLabelLayout layout = placePipeLabel(pipe, kText, 3., (PipeLabelPlacementStyle)style, true, false);
        EXPECT_EQ(layout.plate, QRectF(-3., -3., kText.width() + 6., kText.height() + 6.));
    }
}

TEST(EdgeLabelPlacement, ShortPipesHideTheLabel)
{
    // Shorter than the text.
    const QLineF narrow(QPointF(0., 0.), QPointF(0., kText.width() - 1.));
    // Longer than the text, but under twice its height.
    const QSizeF wide(10., 30.);
    const QLineF low(QPointF(0., 0.), QPointF(50., 0.));

    for (int style = 0; style < 3; ++style) {
        EXPECT_FALSE(placePipeLabel(narrow, kText, 3., (PipeLabelPlacementStyle)style, false, false).visible) << style;
        EXPECT_FALSE(placePipeLabel(low, wide, 3., (PipeLabelPlacementStyle)style, false, false).visible) << style;
    }
    EXPECT_TRUE(placePipeLabel(QLineF(QPointF(0., 0.), QPointF(0., kText.width())), kText, 3., PipeLabelPlacementStyle::Middle,
                               false, false)
                    .visible);
}

TEST(EdgeLabelPlacement, NearInputSitsOffTheInputEnd)
{
    const std::vector<QLineF> pipes = testPipes();
    const double distance = kText.width() + kPipeLabelNearInputMargin;

    for (std::size_t i = 0; i < pipes.size(); ++i) {
        const PipeLabelLayout layout = placePipeLabel(pipes[i], kText, 3., PipeLabelPlacementStyle::NearInput, false, false);
        EXPECT_TRUE(layout.visible) << "pipe " << i;
        EXPECT_TRUE(boxClearsStroke(layout, kText, pipes[i], 3.)) << "pipe " << i;
        const QPointF offset = boxCentre(layout, kText) - pipes[i].p1();
        const double along = (offset.x() * pipes[i].dx() + offset.y() * pipes[i].dy()) / pipes[i].length();
        EXPECT_NEAR(along, distance, 1e-9) << "pipe " << i;
    }
}

TEST(EdgeLabelPlacement, NearInputNeedsRoomPastTheLabel)
{
    const double distance = kText.width() + kPipeLabelNearInputMargin;
    // Past the label's centre, the pipe needs half the text's width and its height.
    const double needed = distance + std::max(kText.width() / 2., kText.height());

    EXPECT_FALSE(placePipeLabel(QLineF(QPointF(0., 0.), QPointF(needed - 1., 0.)), kText, 3., PipeLabelPlacementStyle::NearInput,
                                false, false)
                     .visible);
    EXPECT_TRUE(placePipeLabel(QLineF(QPointF(0., 0.), QPointF(needed + 1., 0.)), kText, 3., PipeLabelPlacementStyle::NearInput,
                               false, false)
                    .visible);
}

TEST(EdgeLabelPlacement, DanglingLabelsShowBesideTheArrowAndItsHead)
{
    const double arrowheadWidth = 22.;

    for (int i = 0; i < 16; ++i) {
        const double a = 2. * M_PI * i / 16.;
        const QLineF arrow(QPointF(0., 0.), QPointF(35. * std::cos(a), 35. * std::sin(a)));
        for (int style = 1; style < 3; ++style) {
            for (int along = 0; along < 2; ++along) {
                const PipeLabelLayout layout = placeDanglingInputLabel(arrow, kText, 4., arrowheadWidth, (PipeLabelPlacementStyle)style,
                                                                       false, along != 0);
                EXPECT_TRUE(layout.visible) << "angle " << i;
                EXPECT_TRUE(boxClearsStroke(layout, kText, arrow, arrowheadWidth)) << "angle " << i << " style " << style;
            }
        }
        EXPECT_TRUE(placeDanglingInputLabel(arrow, kText, 4., arrowheadWidth, PipeLabelPlacementStyle::Middle, false, false).visible);
    }
}

TEST(EdgeLabelPlacement, DanglingMiddleMatchesTheLegacyPosition)
{
    const QLineF up(QPointF(0., 0.), QPointF(0., -40.));
    const QLineF left(QPointF(0., 0.), QPointF(-40., 0.));
    const QLineF right(QPointF(0., 0.), QPointF(40., 0.));

    EXPECT_EQ(placeDanglingInputLabel(up, kText, 4., 22., PipeLabelPlacementStyle::Middle, false, false).topLeft, QPointF(5., -40.));
    EXPECT_EQ(placeDanglingInputLabel(left, kText, 4., 22., PipeLabelPlacementStyle::Middle, false, false).topLeft,
              QPointF(-20. - kText.width(), -20.));
    EXPECT_EQ(placeDanglingInputLabel(right, kText, 4., 22., PipeLabelPlacementStyle::Middle, false, false).topLeft, QPointF(30., -20.));
}
