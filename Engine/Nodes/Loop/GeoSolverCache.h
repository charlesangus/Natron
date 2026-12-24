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

#ifndef Engine_Nodes_Loop_GeoSolverCache_h
#define Engine_Nodes_Loop_GeoSolverCache_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <vector>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What the timeline and the viewer read of a node that keeps solved frames: the frames it
 * holds and whether one on show came from them.
 **/
class GeoSolverCache {
public:
    virtual ~GeoSolverCache() { }

    /**
     * @brief The frames kept of the series last rendered, true for those in RAM, false for those
     * spilled to disk.
     **/
    virtual std::map<int, bool> getKeptFrames() const = 0;

    /**
     * @brief Whether frame, shown now, is one solved before rather than by the render that
     * output it.
     **/
    virtual bool outputKeptFrame(int frame) const = 0;

    /**
     * @brief The frame of a checkpoint read from disk that the series last rendered went on from,
     * false when it went on from none.
     **/
    virtual bool getResumedFrame(int* /*frame*/) const { return false; }

    /** @brief The solver caches node reads, itself included, through every input. */
    static std::vector<std::shared_ptr<GeoSolverCache>> upstreamOf(const NodePtr& node) WARN_UNUSED_RETURN;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Loop_GeoSolverCache_h
