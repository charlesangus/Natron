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

#ifndef NATRON_GUI_GEOPINTOOL_H
#define NATRON_GUI_GEOPINTOOL_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include <QtCore/QMetaObject>
#include <QtCore/QObject>
#include <QtCore/QPointF>
#include <QtCore/QString>
#include <QtCore/QVariant>
#include <QtGui/QPainterPath>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Geometry/GeoPin.h"
#include "Gui/GuiFwd.h"

class QPainter;
template <typename T>
class QFutureWatcher;

NATRON_NAMESPACE_ENTER

class SceneViewport;

/**
 * @brief The 3D view's side of a GeoPin node with its settings panel open: the view looks through
 * the node's camera with its Plate input as the plate and draws wireframe; a click on the surface
 * adds a pin keyed where it was clicked, a drag of a pin keys it where it is dropped and solves the
 * frame as it goes, Delete removes the selected pin. Each press to release, and each removal, is
 * one undo step. Navigating the view leaves the node's camera and takes the tool out of play until
 * lookThroughAgain(); ending the session puts back the camera looked through before. Main thread.
 *
 * The inputs are read and the solves run on worker threads, so a slow Source or a long solve never
 * holds the view: a drag solves again with the latest pins once the solve under way ends, and a
 * solve that a frame change or a new target makes stale is aborted.
 *
 * Positions given in plate pixels follow GeoPinSolve.h; widget positions are in widget pixels,
 * top-left origin, as the view's look-through of the node's camera places them.
 **/
class GeoPinTool
    : public QObject {
public:
    explicit GeoPinTool(SceneViewport* view);
    ~GeoPinTool() override;

    void setProvider(const std::function<NodePtr()>& provider);

    // The viewer whose plate override shows the node's Plate input.
    void setViewerNodeGetter(const std::function<NodePtr()>& getter);

    void setUndoHistory(const std::function<UndoHistory*()>& history);

    // Reads the node from the provider; a node that stops being it ends its session. True on a change.
    bool followTarget();

    void setFrame(double frame);

    NodePtr target() const;

    // A node is followed, its inputs read and its camera looked through: presses on the surface
    // or on pins are taken.
    bool isActive() const;

    // Whether the view looks through the node's camera.
    bool looksThrough() const;

    // The name the view looks through the node's camera under; empty before it first does.
    QString lookThroughLabel() const;

    // Looks through the node's camera again after the view left it. False when it cannot.
    bool lookThroughAgain();

    // A press is held, or its last solve is under way and its undo step not yet made.
    bool isBusy() const;

    // A press is held, or one made while the last solve finishes waits to be replayed: the view
    // passes every move and release to the tool.
    bool isDragging() const;

    /**
     * @brief Takes a left press at pos on a pin, which it then drags, or on the surface, where it
     * adds a pin it then drags. A press on neither deselects and is not taken.
     **/
    bool press(const QPointF& pos);

    // True when the motion belongs to a press this tool took.
    bool move(const QPointF& pos);

    // Ends the press this tool took; its undo step is made once its last solve ends.
    bool release();

    // Removes the selected pin as one undo step. False when none is selected.
    bool deleteSelected();

    bool selectPin(int id);

    void draw(QPainter& painter);

    // Where a plate pixel shows in the view, and back; nullopt when the camera is not read.
    std::optional<QPointF> pixelToWidget(const std::array<double, 2>& pixel) const;
    std::optional<std::array<double, 2>> widgetToPixel(const QPointF& pos) const;

    // Reads the inputs again, as an edit upstream would make it.
    void refresh();

    /**
     * @brief Sets the view's properties for scripts: natronGeoPinActive, natronGeoPinNode,
     * natronGeoPinError, natronGeoPinLookThrough, natronGeoPinSelected, natronGeoPinBusy,
     * natronGeoPinSolving, natronGeoPinSolveCount, natronGeoPinSolveStatus, natronGeoPinRms,
     * natronGeoPinSetupCount, natronGeoPinWireEdges and natronGeoPinPins.
     **/
    void publish();

private:
    struct SetupKey {
        NodeWPtr node;
        NodeWPtr inputs[3];
        U64 marks[3] = { 0, 0, 0 };
        std::string primPath;
        std::string cameraPath;
        int mode = 0;
        double frame = 0.;

        bool operator==(const SetupKey& other) const;
    };

    struct SetupRead {
        unsigned long long generation = 0;
        bool ok = false;
        GeoPinSetup setup;
        std::shared_ptr<const GeoPinWire> wire;
        std::string error;
    };

    struct SolveRun {
        unsigned long long generation = 0;
        GeoPinSolveResult result;
        std::vector<int> solvedIds;
        std::vector<int> goneIds;
        GeoTransformParams params;
        bool solveScale = false;
        GeoPinModeEnum mode = eGeoPinModeGeometry;
        GeoMatrix4 toWorld;
        double frame = 0.;
    };

    enum GestureEnum {
        eGestureNone,
        eGestureDrag,
        // Released; waits for the last solve to make the undo step.
        eGestureCommitting,
    };

    void setTarget(const NodePtr& node);
    void endSession();
    SetupKey currentKey() const;
    void checkSetup();
    void requestSetup();
    void onSetupRead();
    // Looks through the node's camera; unless force, only when the session starts or still does.
    void applyView(bool force = false);
    void applyPlate();
    void scheduleSolve();
    void startSolve();
    void onSolveDone();
    void cancelSolve();
    void commitGesture();
    void endGesture();
    std::vector<GeoPinEntry> shownPins() const;
    GeoPinNode* effect() const;
    GeoTransformParams currentParams() const;
    // Follows the camera knobs, which move the Camera mode camera without changing the setup key.
    void syncCamera();
    int pinAt(const QPointF& pos) const;
    void touched();

    SceneViewport* _view;
    std::function<NodePtr()> _provider;
    std::function<NodePtr()> _viewerNode;
    std::function<UndoHistory*()> _history;
    NodeWPtr _target;
    std::vector<QMetaObject::Connection> _targetConnections;
    double _frame = 0.;

    SetupKey _requestedKey;
    bool _keyRequested = false;
    std::optional<GeoPinSetup> _setup;
    // Camera mode: the Source surface, which the viewer does not show, drawn as the pin target.
    std::shared_ptr<const GeoPinWire> _wire;
    int _wireEdgesDrawn = 0;
    std::string _setupError;
    unsigned long long _setupGeneration = 0;
    bool _setupRunning = false;
    bool _setupAgain = false;
    int _setupCount = 0;
    bool _checkQueued = false;
    QFutureWatcher<SetupRead>* _setupWatcher = nullptr;

    // The look-through label the view was given, and the camera, camera lock and draw mode it had
    // before.
    std::string _lookThroughLabel;
    std::optional<std::string> _previousLookThrough;
    bool _previousLockView = false;
    std::optional<int> _previousDrawMode;
    bool _lookThroughPublished = false;

    // The Camera mode wire as last projected: rebuilt only when the wire, the camera or the view's
    // size changes, so repaints between solves draw it without projecting every point.
    struct WireCache {
        std::shared_ptr<const GeoPinWire> wire;
        GeoPinCamera camera;
        int width = 0;
        int height = 0;
        double devicePixelRatio = 1.;
        QPainterPath path;
        int edges = 0;
    };
    std::optional<WireCache> _wireCache;
    NodeWPtr _plateSource;
    bool _plateOverridden = false;

    struct QueuedPress {
        QPointF press;
        std::optional<QPointF> move;
        bool released = false;
    };

    GestureEnum _gesture = eGestureNone;
    std::optional<QueuedPress> _queued;
    std::vector<GeoPinEntry> _working;
    int _selected = -1;
    QPointF _grabOffset;
    bool _moved = false;
    bool _added = false;
    GeoPinEditState _before;

    unsigned long long _solveGeneration = 0;
    bool _solveRunning = false;
    bool _solveAgain = false;
    std::shared_ptr<std::atomic<bool>> _solveAbort;
    QFutureWatcher<SolveRun>* _solveWatcher = nullptr;
    std::optional<SolveRun> _lastSolve;
    int _solveCount = 0;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_GEOPINTOOL_H
