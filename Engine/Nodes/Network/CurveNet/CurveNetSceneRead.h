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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetSceneRead_h
#define Engine_Nodes_Network_CurveNet_CurveNetSceneRead_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

class CurveNetCookContext;
class ScenePayload;

/**
 * @brief Runs work on a thread of its own while the calling thread, which gives its slot back when
 * it is a thread of the global pool, waits for it and aborts the abortInfo work is given as soon
 * as context is cancelled. The abort is lent to the thread work runs on, so every effect it
 * evaluates there sees it between steps.
 *
 * Returns false with an empty error when context was cancelled, whatever work returned; else what
 * work returns, with the error it sets. An exception work throws becomes the error.
 **/
bool runCurveNetCookWork(const CurveNetCookContext& context,
                         const std::function<bool(const AbortableRenderInfoPtr& abortInfo, std::string* error)>& work,
                         std::string* error);

/**
 * @brief Evaluates the scene of source at frame and view 0, as evaluateScene() does, aborted
 * through abortInfo. For work run by runCurveNetCookWork(): an evaluation resets the render state
 * of the thread it runs on.
 *
 * Returns false with an error naming source when it puts no scene on its output or its scene does
 * not evaluate, and false with an empty error when abortInfo was aborted.
 **/
bool evaluateCurveNetScene(const NodePtr& source,
                           double frame,
                           const AbortableRenderInfoPtr& abortInfo,
                           ScenePayload* scene,
                           std::string* error);

/**
 * @brief Evaluates the geometry of source at frame and view 0, as evaluateGeometry() does, aborted
 * through abortInfo. For work run by runCurveNetCookWork(), as evaluateCurveNetScene() is.
 *
 * Returns false with an error naming source when it puts no geometry on its output or its geometry
 * does not evaluate, and false with an empty error when abortInfo was aborted.
 **/
bool evaluateCurveNetGeometry(const NodePtr& source,
                              double frame,
                              const AbortableRenderInfoPtr& abortInfo,
                              GeoDetailConstPtr* detail,
                              std::string* error);

/// evaluateCurveNetScene() through runCurveNetCookWork().
bool readCurveNetScene(const NodePtr& source,
                       double frame,
                       const CurveNetCookContext& context,
                       ScenePayload* scene,
                       std::string* error);

/// evaluateCurveNetGeometry() through runCurveNetCookWork().
bool readCurveNetGeometry(const NodePtr& source,
                          double frame,
                          const CurveNetCookContext& context,
                          GeoDetailConstPtr* detail,
                          std::string* error);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetSceneRead_h
