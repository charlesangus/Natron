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

#ifndef NATRON_GUI_GEOATTRIBPAINTTOOL_H
#define NATRON_GUI_GEOATTRIBPAINTTOOL_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>

#include <QtCore/QMetaObject>
#include <QtCore/QObject>
#include <QtCore/QPointF>
#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Scene/SceneRasterCamera.h"
#include "Gui/GuiFwd.h"

class QPainter;
class QWidget;

NATRON_NAMESPACE_ENTER

/**
 * @brief The 3D view's side of painting a GeoAttribPaint node: it follows the node the view
 * paints, shows its Attribute while it is that node, hands pen events to the node's
 * GeoAttribPaintInteract, records each stroke and brush resize as one undo step, and draws the
 * brush cursor, the brush path and a HUD over the view. Main thread.
 *
 * While a stroke is open, Undo and Redo shortcuts are swallowed application-wide: an undo then
 * would rewrite strokeGeometry under the stroke that pen-up appends to it.
 **/
class GeoAttribPaintTool
    : public QObject {
public:
    // What the view looks through, in device pixels, and its size in widget pixels.
    struct ViewState {
        bool valid = false;
        SceneRaster::ExplicitCamera camera;
        int pixelWidth = 1;
        int pixelHeight = 1;
        int width = 1;
        int height = 1;
        double devicePixelRatio = 1.;
    };

    explicit GeoAttribPaintTool(QWidget* view);
    ~GeoAttribPaintTool() override;

    void setProvider(const std::function<NodePtr()>& provider);

    // Where a stroke ended outside a release (target change, node disabled) records its undo step.
    void setUndoHistory(const std::function<UndoHistory*()>& history);

    /**
     * @brief Reads the node to paint from the provider. A node that stops being it has its open
     * stroke committed as one undo step and stops showing its Attribute; the new one starts
     * showing it. True when the node changed.
     **/
    bool followTarget();

    NodePtr target() const;

    // A press this tool took is held until its button is released.
    bool isBusy() const;

    // Whether the press held is a tablet pen's, whose release comes as a tablet event.
    bool isTabletGesture() const;

    /**
     * @brief Takes a press at pos, in widget pixels, when there is a node to paint and the
     * button and modifiers paint or resize the brush. A press taken whose pen-down did nothing
     * still holds the button, so no other tool starts from it; the HUD says why.
     **/
    bool press(const ViewState& view,
               const QPointF& pos,
               double pressure,
               double timestamp,
               double time,
               Qt::MouseButton button,
               Qt::KeyboardModifiers modifiers,
               bool tablet,
               const GeoDetailConstPtr& displayed);

    // True when the motion belongs to a press this tool took.
    bool move(const QPointF& pos,
              double pressure,
              double timestamp,
              bool tablet);

    /**
     * @brief Ends the press this tool took: a stroke is appended and recorded in history as one
     * step, a resize drag as one step from the size it started at. True when there was one.
     **/
    bool release(UndoHistory* history,
                 double frame);

    /**
     * @brief Scales the brush by 1.1 per wheel step under Ctrl+Shift, one undo step per event.
     * True when the wheel was taken.
     **/
    bool wheel(double steps,
               Qt::KeyboardModifiers modifiers,
               UndoHistory* history,
               double frame);

    /**
     * @brief Draws the brush at cursor (widget pixels) where it lands on the geometry, the open
     * stroke's path with Show Brush Path on, and the HUD at the top right. Also publishes the
     * state drawn as properties of the view, for scripts.
     **/
    void drawOverlay(QPainter& painter,
                     const ViewState& view,
                     const QPointF& cursor,
                     bool cursorInside,
                     const GeoDetailConstPtr& displayed);

    /**
     * @brief Publishes that the view paints no node and draws no brush, for when it does not
     * call drawOverlay().
     **/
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
    void onDisabledToggled(bool disabled);
    // Records the strokes the node's interact ended by itself, in history or else _history's.
    void recordEndedStroke(const NodePtr& node,
                           UndoHistory* history);

    QWidget* _view;
    std::function<NodePtr()> _provider;
    std::function<UndoHistory*()> _history;
    NodeWPtr _target;
    QMetaObject::Connection _disabledConnection;
    GestureEnum _gesture = eGestureNone;
    Qt::MouseButton _button = Qt::NoButton;
    bool _tablet = false;
    bool _blockingUndo = false;
    QPointF _lastPos;
    double _resizeStart = 0.;
    QString _message;
};

/**
 * @brief Turns the mask display on for every mask node whose settings panel is open, and off for
 * those whose panel has closed since the last call. Main thread.
 **/
void geoMaskDisplayFollowPanels(Gui* gui);

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_GEOATTRIBPAINTTOOL_H
