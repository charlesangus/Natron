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

#ifndef Gui_EdgeLabelPlacement_h
#define Gui_EdgeLabelPlacement_h

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QLineF>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

NATRON_NAMESPACE_ENTER

enum class PipeLabelPlacementStyle {
    // Over the middle of the pipe.
    Middle,
    // Beside the middle of the pipe, clear of its stroke.
    BesidePipe,
    // Beside the pipe a short way from the node it enters.
    NearInput
};

// Where an edge's input label goes. topLeft is the label item's position; the item turns by
// rotationDegrees about that point. plate is in the label's own coordinates, null when there is
// none. Positions are in the edge's coordinates.
struct PipeLabelLayout {
    QPointF topLeft;
    qreal rotationDegrees = 0.;
    QRectF plate;
    bool visible = false;
};

// Between the label and the outline of the pipe or arrowhead it sits beside.
constexpr qreal kPipeLabelGap = 4.;
// How far the plate reaches past the text on every side.
constexpr qreal kPipeLabelPlateMargin = 3.;
// Near Input leaves this much more than the text's width between the node and the label's centre,
// which keeps the label clear of the arrowhead.
constexpr qreal kPipeLabelNearInputMargin = 12.;

namespace PipeLabelPlacementDetail {
inline QPointF
rotated(const QPointF& p,
        qreal degrees)
{
    const qreal a = degrees * M_PI / 180.;
    const qreal c = std::cos(a);
    const qreal s = std::sin(a);

    return QPointF(p.x() * c - p.y() * s, p.x() * s + p.y() * c);
}

// The pipe's angle, turned half a turn when text along it would read upside down, so that the
// result is in (-90, 90].
inline qreal
uprightAngle(const QLineF& pipe)
{
    qreal a = std::atan2(pipe.dy(), pipe.dx()) * 180. / M_PI;

    if (a > 90.) {
        a -= 180.;
    } else if (a <= -90.) {
        a += 180.;
    }

    return a;
}

// The unit normal of the pipe pointing up the screen; a vertical pipe's points right, so that
// the label reads away from the pipe.
inline QPointF
upperNormal(const QLineF& pipe)
{
    const qreal length = pipe.length();

    if (length <= 0.) {
        return QPointF(0., -1.);
    }
    QPointF n(pipe.dy() / length, -pipe.dx() / length);
    if (std::abs(n.y()) < 1e-3) {
        return QPointF(1., 0.);
    }
    if (n.y() > 0.) {
        n = -n;
    }

    return n;
}

inline PipeLabelLayout
place(const QLineF& pipe,
      const QSizeF& textSize,
      qreal clearanceWidth,
      PipeLabelPlacementStyle style,
      bool plate,
      bool alongPipe,
      bool dangling)
{
    PipeLabelLayout layout;
    const qreal w = textSize.width();
    const qreal h = textSize.height();
    const qreal length = pipe.length();
    const QPointF middle = pipe.pointAt(0.5);
    const QPointF halfText(w / 2., h / 2.);

    if (plate) {
        layout.plate = QRectF(0., 0., w, h).adjusted(-kPipeLabelPlateMargin, -kPipeLabelPlateMargin, kPipeLabelPlateMargin, kPipeLabelPlateMargin);
    }
    layout.rotationDegrees = alongPipe ? uprightAngle(pipe) : 0.;

    // A dangling arrow is too short for the text to fit along it, and its label shows anyway.
    qreal room = length;
    QPointF anchor = middle;
    if ((style == PipeLabelPlacementStyle::NearInput) && !dangling) {
        const qreal distance = w + kPipeLabelNearInputMargin;
        anchor = (length > 0.) ? pipe.pointAt(distance / length) : pipe.p1();
        room = 2. * (length - distance);
    }
    layout.visible = dangling || ((room >= 2. * h) && (room >= w));

    if (style == PipeLabelPlacementStyle::Middle) {
        if (alongPipe) {
            layout.topLeft = middle - rotated(halfText, layout.rotationDegrees);
        } else if (dangling) {
            const qreal cosine = (length > 0.) ? (pipe.dx() / length) : 0.;
            qreal xOffset = 10.;
            if (cosine < 0.) {
                xOffset = -w;
            } else if (cosine <= 0.01) {
                xOffset = 5.;
            }
            layout.topLeft = middle + QPointF(xOffset, -20.);
        } else {
            layout.topLeft = middle + QPointF(-5., -10.);
        }

        return layout;
    }

    const QPointF n = upperNormal(pipe);
    const qreal clearance = clearanceWidth / 2. + kPipeLabelGap + (plate ? kPipeLabelPlateMargin : 0.);
    // How far the text box reaches from its centre towards the pipe.
    const qreal halfExtent = alongPipe ? (h / 2.) : ((w * std::abs(n.x()) + h * std::abs(n.y())) / 2.);
    const QPointF centre = anchor + n * (clearance + halfExtent);
    layout.topLeft = centre - rotated(halfText, layout.rotationDegrees);

    return layout;
} // place
} // namespace PipeLabelPlacementDetail

// The label of a connected pipe. pipeInputToOutput runs from where the pipe leaves the node it
// enters to where it leaves the node it comes from. The label hides when the pipe is under twice
// the text's height or under its width; Near Input measures what is left of the pipe past the
// label's centre, on both sides of it.
inline PipeLabelLayout
placePipeLabel(const QLineF& pipeInputToOutput,
               const QSizeF& textSize,
               qreal pipeWidth,
               PipeLabelPlacementStyle style,
               bool plate,
               bool alongPipe)
{
    return PipeLabelPlacementDetail::place(pipeInputToOutput, textSize, pipeWidth, style, plate, alongPipe, false);
}

// The label of an unconnected input, whose arrow runs from the node's outline to its free end
// with the arrowhead at the node. The label always shows, beside the arrow and clear of its
// head; Near Input places it as Beside Pipe, since the arrow is too short for anything else.
inline PipeLabelLayout
placeDanglingInputLabel(const QLineF& arrowNodeToFreeEnd,
                        const QSizeF& textSize,
                        qreal pipeWidth,
                        qreal arrowheadWidth,
                        PipeLabelPlacementStyle style,
                        bool plate,
                        bool alongPipe)
{
    return PipeLabelPlacementDetail::place(arrowNodeToFreeEnd, textSize, std::max(pipeWidth, arrowheadWidth), style, plate, alongPipe, true);
}

// The corners of the text box laid out by layout, clockwise from the top left of the text.
inline std::array<QPointF, 4>
pipeLabelCorners(const PipeLabelLayout& layout,
                 const QSizeF& textSize)
{
    const qreal w = textSize.width();
    const qreal h = textSize.height();
    const qreal r = layout.rotationDegrees;

    return std::array<QPointF, 4> {
        layout.topLeft,
        layout.topLeft + PipeLabelPlacementDetail::rotated(QPointF(w, 0.), r),
        layout.topLeft + PipeLabelPlacementDetail::rotated(QPointF(w, h), r),
        layout.topLeft + PipeLabelPlacementDetail::rotated(QPointF(0., h), r)
    };
}

NATRON_NAMESPACE_EXIT

#endif // Gui_EdgeLabelPlacement_h
