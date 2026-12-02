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

#ifndef Engine_Nodes_Geometry_GeoAttribPaintInteract_h
#define Engine_Nodes_Geometry_GeoAttribPaintInteract_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include <QtCore/QElapsedTimer>
#include <QtCore/QtGlobal>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintStroke.h"
#include "Engine/Nodes/Scene/SceneRasterCamera.h"

class QTimer;

NATRON_NAMESPACE_ENTER

class GeoAttribPaint;
struct GeoPaintMesh;

/**
 * @brief Paints a GeoAttribPaint node from a 3D view: pen events in normalized view coordinates,
 * with the camera the view looks through, become samples of the open stroke, which is written to
 * activeStroke at most once per 16 ms and appended to strokeGeometry on pen-up.
 *
 * The pen hits the node's input as its last cook saw it (GeoAttribPaint::getPaintContext()), or,
 * with Paint on Displayed Node, the detail the viewer shows, whose hit is carried to the input by
 * primitive and barycentrics. Owned by the node. Main thread; never waits on a cook.
 **/
class GeoAttribPaintInteract {
public:
    explicit GeoAttribPaintInteract(GeoAttribPaint* node);
    ~GeoAttribPaintInteract();

    /**
     * @brief The operation the knobs bind to a button and modifiers: the LMB or MMB knob, its
     * Shift or Ctrl variant when that modifier is held. Paint FG for other buttons.
     **/
    GeoPaintOperationEnum operationFor(Qt::MouseButton button,
                                       Qt::KeyboardModifiers modifiers) const WARN_UNUSED_RETURN;

    /**
     * @brief Begins a stroke at normalized view coordinates (u, v), (0, 0) the bottom-left corner,
     * of a viewWidth x viewHeight pixel view looking through camera, at frame time. Sample FG and
     * Sample BG set the value knob of the Attribute's type from the composite under the pen and
     * open no stroke. False, with message() saying why, when nothing was begun or sampled: before
     * the node has cooked (an evaluation is started on a worker thread), for an Attribute the
     * table lacks, or for a displayed detail whose point count is not the input's.
     **/
    bool penDown(const SceneRaster::ExplicitCamera& camera,
                 int viewWidth,
                 int viewHeight,
                 double u,
                 double v,
                 double pressure,
                 double timestamp,
                 double time,
                 Qt::MouseButton button,
                 Qt::KeyboardModifiers modifiers,
                 const GeoDetailConstPtr& displayed = GeoDetailConstPtr());

    // Adds a sample to the open stroke. False when none is open.
    bool penMotion(double u,
                   double v,
                   double pressure,
                   double timestamp);

    /**
     * @brief Ends the open stroke: appends it to the strokes, clears activeStroke and, with Update
     * Point Cache on Stroke on, turns Bypass Point Cache off. @p before and @p after are the
     * strokeGeometry texts around the change, for the caller's undo step; @p bypassTurnedOff,
     * when given, says whether Bypass Point Cache was turned off, for the same step. False when no
     * stroke is open.
     **/
    bool penUp(std::string* before,
               std::string* after,
               bool* bypassTurnedOff = nullptr);

    /**
     * @brief Ends the open stroke as penUp() does, as when the node is disabled, its panel closes or
     * a pen-down comes while a stroke is open, and keeps the change for takeEndedStroke().
     **/
    void endStroke();

    /**
     * @brief The change of the strokes ended by endStroke() since the last call, for the caller's
     * undo step: strokeGeometry before and after, and whether Bypass Point Cache was turned off.
     * False when none ended.
     **/
    bool takeEndedStroke(std::string* before,
                         std::string* after,
                         bool* bypassTurnedOff);

    bool isPenDown() const WARN_UNUSED_RETURN
    {
        return _penDown;
    }

    // Scales Radius, or Spray Size for the Screen shape, by factor.
    void resizeBrush(double factor);

    struct BrushPreview {
        bool hasHit = false;
        std::array<double, 3> position = { 0., 0., 0. };
        std::array<double, 3> normal = { 0., 0., 0. };
        // World units, or pixels when screenSpace.
        double radius = 0.;
        bool screenSpace = false;
    };

    // The brush under the pen at (u, v), for drawing the cursor. False when the node has not cooked.
    bool brushPreview(const SceneRaster::ExplicitCamera& camera,
                      int viewWidth,
                      int viewHeight,
                      double u,
                      double v,
                      const GeoDetailConstPtr& displayed,
                      BrushPreview* preview);

    // Why the last pen-down did nothing; empty after one that worked.
    const std::string& message() const
    {
        return _message;
    }

    // The open stroke, for drawing the brush path.
    const GeoPaintStroke& openStroke() const
    {
        return _stroke;
    }

private:
    struct HitSource {
        GeoDetailConstPtr input;
        std::shared_ptr<const GeoPaintMesh> inputMesh;
        GeoDetailConstPtr detail;
        std::shared_ptr<const GeoPaintMesh> mesh;
    };

    struct MeshHashMemo {
        std::weak_ptr<const GeoDetail> detail;
        U64 hash = 0;
    };

    // The hash of what the paint mesh of detail is built from, computed once per detail.
    static U64 meshHashOf(const GeoDetailConstPtr& detail,
                          MeshHashMemo* memo);
    bool hitSource(const GeoDetailConstPtr& displayed,
                   double time,
                   HitSource* source);
    bool hitTest(const HitSource& source,
                 double u,
                 double v,
                 double pressure,
                 double spraySize,
                 GeoPaintSample* sample) const;
    bool resolveStroke(GeoPaintOperationEnum operation,
                       GeoPaintStroke* stroke);
    bool sampleValue(const GeoPaintSample& sample,
                     bool background);
    void requestEvaluation(double time);
    void flush();

    GeoAttribPaint* _node;
    bool _penDown = false;
    GeoPaintStroke _stroke;
    SceneRaster::ExplicitCamera _camera;
    int _viewWidth = 0;
    int _viewHeight = 0;
    GeoDetailConstPtr _displayed;
    HitSource _source;
    std::string _message;
    QElapsedTimer _sinceFlush;
    std::unique_ptr<QTimer> _flushTimer;
    bool _dirty = false;
    std::shared_ptr<std::atomic<bool>> _evaluating;
    // The paint mesh of the displayed detail, built on a worker thread.
    struct DisplayedMesh {
        std::mutex lock;
        U64 hash = 0;
        std::shared_ptr<const GeoPaintMesh> mesh;
        bool building = false;
    };
    std::shared_ptr<DisplayedMesh> _displayedMesh;
    struct EndedStroke {
        std::string before;
        std::string after;
        bool bypassTurnedOff = false;
    };
    std::optional<EndedStroke> _ended;
    MeshHashMemo _inputHash;
    MeshHashMemo _displayedHash;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribPaintInteract_h
