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
#include <cmath>
#include <cstddef>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QLineF>
#include <QPainterPath>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

NATRON_NAMESPACE_ENTER

// Where an edge's input label goes, in the edge's coordinates: topLeft is the label item's
// position. plate is the backdrop's rect in the label's own coordinates.
struct PipeLabelLayout {
    QPointF topLeft;
    QRectF plate;
    bool visible = false;
};

// Between an unconnected input's label and the arrow or node outline it sits beside.
constexpr qreal kPipeLabelGap = 4.;
// How far the backdrop reaches past the text on every side.
constexpr qreal kPipeLabelPlateMargin = 3.;
// Between the backdrops of two neighbouring unconnected inputs' labels.
constexpr qreal kPipeLabelSpacing = 2.;

inline QRectF
pipeLabelPlateRect(const QSizeF& textSize)
{
    return QRectF(QPointF(0., 0.), textSize).adjusted(-kPipeLabelPlateMargin, -kPipeLabelPlateMargin, kPipeLabelPlateMargin, kPipeLabelPlateMargin);
}

// The point halfway along the pipe as drawn, by length, so that a curve's label sits where the
// eye takes its middle to be. pointAtPercent() alone is not enough: within one curve it maps the
// percentage to the curve's parameter, whose half can be far from the half of its length.
inline QPointF
pipeLabelAnchor(const QPainterPath& pipe)
{
    return pipe.pointAtPercent(pipe.percentAtLength(pipe.length() / 2.));
}

// The label of a connected pipe, centred on middle. It hides when the pipe is under twice the
// text's height or under its width.
inline PipeLabelLayout
placeMidPipeLabel(const QPointF& middle,
                  qreal pipeLength,
                  const QSizeF& textSize)
{
    PipeLabelLayout layout;

    layout.topLeft = middle - QPointF(textSize.width() / 2., textSize.height() / 2.);
    layout.plate = pipeLabelPlateRect(textSize);
    layout.visible = (pipeLength >= 2. * textSize.height()) && (pipeLength >= textSize.width());

    return layout;
}

inline PipeLabelLayout
placeMidPipeLabel(const QLineF& pipe,
                  const QSizeF& textSize)
{
    return placeMidPipeLabel(pipe.pointAt(0.5), pipe.length(), textSize);
}

inline PipeLabelLayout
placeMidPipeLabel(const QPainterPath& pipe,
                  const QSizeF& textSize)
{
    return placeMidPipeLabel(pipeLabelAnchor(pipe), pipe.length(), textSize);
}

// One unconnected input: its arrow from the node's outline to its free end, and its text's size.
struct DanglingInputArrow {
    QLineF nodeToFreeEnd;
    QSizeF textSize;
};

namespace PipeLabelPlacementDetail {
inline QPointF
direction(const QLineF& arrow)
{
    const qreal length = arrow.length();

    return (length > 0.) ? QPointF(arrow.dx() / length, arrow.dy() / length) : QPointF(0., -1.);
}

// Half of how far a box of size reaches along the unit direction t.
inline qreal
halfExtent(const QSizeF& size,
           const QPointF& t)
{
    return (size.width() * std::abs(t.x()) + size.height() * std::abs(t.y())) / 2.;
}

// The least distance a box centred on centre must travel along t to be clear of the box centred
// on other, with half sizes summed in reach; 0 when they are already apart.
inline qreal
pushToClear(const QPointF& centre,
            const QPointF& t,
            const QPointF& other,
            const QPointF& reach)
{
    const QPointF d = centre - other;
    // A box pushed exactly to the edge of another can land a rounding error inside it; without
    // the tolerance it would be pushed again by that error until the pass cap runs out.
    const qreal tolerance = 1e-6;

    if ((std::abs(d.x()) >= reach.x() - tolerance) || (std::abs(d.y()) >= reach.y() - tolerance)) {
        return 0.;
    }
    qreal best = -1.;
    const qreal eps = 1e-6;
    if (std::abs(t.x()) > eps) {
        const qreal target = (t.x() > 0.) ? (reach.x() - d.x()) : (-reach.x() - d.x());
        best = target / t.x();
    }
    if (std::abs(t.y()) > eps) {
        const qreal target = (t.y() > 0.) ? (reach.y() - d.y()) : (-reach.y() - d.y());
        const qreal s = target / t.y();
        best = (best < 0.) ? s : std::min(best, s);
    }

    return std::max(best, 0.);
}
} // namespace PipeLabelPlacementDetail

// The labels of a node's unconnected inputs. Each goes past its arrow's free end, straight on
// along the arrow, so it covers neither the arrow nor the node's body (inflated by the gap); a
// label that would overlap an earlier one moves further out along its arrow until it does not.
// arrowWidth is the stroke's width, whose round end reaches half of it past the free end.
// Each obstacle is a further rect (such as the node's own text) a label also keeps clear of.
inline std::vector<PipeLabelLayout>
placeDanglingInputLabels(const std::vector<DanglingInputArrow>& arrows,
                         const QRectF& nodeBody,
                         qreal arrowWidth,
                         const std::vector<QRectF>& obstacles = std::vector<QRectF>())
{
    std::vector<PipeLabelLayout> layouts(arrows.size());
    std::vector<QPointF> centres(arrows.size());
    std::vector<QSizeF> boxes(arrows.size());

    for (std::size_t i = 0; i < arrows.size(); ++i) {
        const QPointF t = PipeLabelPlacementDetail::direction(arrows[i].nodeToFreeEnd);
        const QPointF end = arrows[i].nodeToFreeEnd.p2();
        const QSizeF box = pipeLabelPlateRect(arrows[i].textSize).size();
        const qreal half = PipeLabelPlacementDetail::halfExtent(box, t);
        const qreal endReach = QPointF::dotProduct(end, t);
        const qreal bodyReach = nodeBody.isNull() ? endReach
                                                  : (QPointF::dotProduct(nodeBody.center(), t) + PipeLabelPlacementDetail::halfExtent(nodeBody.size(), t));
        const qreal nearSide = std::max(endReach + arrowWidth / 2., bodyReach) + kPipeLabelGap;
        QPointF centre = end + t * (nearSide - endReach + half);

        // Every push moves the label out along its own arrow, so it never undoes the clearances
        // above; the cap only guards against a cycle of rounding.
        for (int pass = 0; pass < 64; ++pass) {
            qreal push = 0.;
            for (std::size_t j = 0; j < i; ++j) {
                const QPointF reach((box.width() + boxes[j].width()) / 2. + kPipeLabelSpacing,
                                    (box.height() + boxes[j].height()) / 2. + kPipeLabelSpacing);
                push = PipeLabelPlacementDetail::pushToClear(centre, t, centres[j], reach);
                if (push > 0.) {
                    break;
                }
            }
            for (std::size_t j = 0; (push <= 0.) && (j < obstacles.size()); ++j) {
                const QPointF reach((box.width() + obstacles[j].width()) / 2. + kPipeLabelSpacing,
                                    (box.height() + obstacles[j].height()) / 2. + kPipeLabelSpacing);
                push = PipeLabelPlacementDetail::pushToClear(centre, t, obstacles[j].center(), reach);
            }
            if (push <= 0.) {
                break;
            }
            centre += t * push;
        }
        centres[i] = centre;
        boxes[i] = box;
        layouts[i].topLeft = centre - QPointF(arrows[i].textSize.width() / 2., arrows[i].textSize.height() / 2.);
        layouts[i].plate = pipeLabelPlateRect(arrows[i].textSize);
        layouts[i].visible = true;
    }

    return layouts;
} // placeDanglingInputLabels

NATRON_NAMESPACE_EXIT

#endif // Gui_EdgeLabelPlacement_h
