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

#ifndef NATRON_GUI_GEOPAINTSURFACETOOL_H
#define NATRON_GUI_GEOPAINTSURFACETOOL_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <vector>

#include <QtCore/QObject>
#include <QtCore/QPointF>
#include <QtCore/QString>
#include <QtGui/QImage>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoPlanarSurface.h"
#include "Engine/Nodes/Geometry/GeoPaintSurface.h"
#include "Gui/GeoAttribPaintTool.h"
#include "Gui/GuiFwd.h"

class QColor;
class QPainter;
class QWidget;

NATRON_NAMESPACE_ENTER

class GeoPaintProjector;

/**
 * @brief The 3D view's side of painting a GeoPaintSurface node: it casts the cursor onto the
 * node's projection plane, draws the brush there and the stroke under way, hands each finished
 * stroke to the node as one undo step, resizes the brush (one undo step per drag or wheel event)
 * and draws a line listing the keys. Main thread.
 *
 * While a stroke is open, Undo and Redo shortcuts are swallowed application-wide: an undo then
 * would change the surface the stroke is about to be merged into.
 **/
class GeoPaintSurfaceTool
    : public QObject {
public:
    typedef GeoAttribPaintTool::ViewState ViewState;

    explicit GeoPaintSurfaceTool(QWidget* view);
    ~GeoPaintSurfaceTool() override;

    void setProvider(const std::function<NodePtr()>& provider);

    // Reads the node to paint from the provider; an open stroke on the previous one is dropped.
    bool followTarget();
    NodePtr target() const;

    // A press this tool took is held until its button is released.
    bool isBusy() const;

    /**
     * @brief Takes a left press at pos, in widget pixels: no modifier paints, Ctrl erases and
     * Ctrl+Shift starts a resize drag. A press whose cursor misses the plane still holds the
     * button, so no other tool starts from it.
     **/
    bool press(const ViewState& view,
               const QPointF& pos,
               Qt::MouseButton button,
               Qt::KeyboardModifiers modifiers);

    // True when the motion belongs to a press this tool took.
    bool move(const ViewState& view,
              const QPointF& pos);

    /**
     * @brief Ends the press this tool took: a stroke goes to the node as one undo step, a resize
     * drag is recorded in history as one step from the radius it started at. True when there
     * was one.
     **/
    bool release(UndoHistory* history,
                 double frame);

    /**
     * @brief Scales the brush by 1.1 per wheel step, or 1.02 under Shift, one undo step per
     * event. True when the wheel was taken.
     **/
    bool wheel(double steps,
               Qt::KeyboardModifiers modifiers,
               UndoHistory* history,
               double frame);

    /**
     * @brief Draws the brush at cursor (widget pixels) where it lands on the plane, the stroke
     * under way and the key hints. Also publishes what it drew and the node's surface as
     * properties of the view, for scripts.
     **/
    void drawOverlay(QPainter& painter,
                     const ViewState& view,
                     const QPointF& cursor,
                     bool cursorInside);

    // Publishes that the view paints no surface, for when it does not call drawOverlay().
    void publishInactive();

protected:
    bool eventFilter(QObject* watched, QEvent* e) override;

private:
    enum GestureEnum {
        eGestureNone,
        eGestureStroke,
        eGestureHeld,
        eGestureResize,
    };

    void setTarget(const NodePtr& node);
    void endGesture();
    void setBlockingUndo(bool block);
    void addStrokePoint(const std::array<double, 3>& world);
    void publishSurface(const NodePtr& node);
    void drawPreviewPieces(const ViewState& view,
                           const GeoPaintProjector& projector,
                           const QColor& colour,
                           std::size_t from);

    QWidget* _view;
    std::function<NodePtr()> _provider;
    NodeWPtr _target;
    GestureEnum _gesture = eGestureNone;
    bool _erase = false;
    bool _blockingUndo = false;
    GeoPaintSurfacePlane _plane;
    double _radius = 1.;
    int _resolution = 8;
    std::vector<std::array<double, 3>> _points;
    bool _hasLast = false;
    std::array<double, 3> _last { 0., 0., 0. };
    // The preview is drawn a piece at a time into an image, so a move costs the same however
    // long the stroke already is; the image is redrawn whole only when the view changes.
    std::vector<GeoPlanarRing> _previewPieces;
    QImage _previewImage;
    std::size_t _previewDrawn = 0;
    std::vector<double> _previewKey;
    QPointF _lastPos;
    double _resizeStart = 0.;
    int _strokes = 0;
    QString _message;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_GEOPAINTSURFACETOOL_H
