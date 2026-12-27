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

#ifndef Engine_Geo_Pyro_PyroCheckpoint_h
#define Engine_Geo_Pyro_PyroCheckpoint_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/GeoDetail.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * Simulation checkpoints: the whole state of a pyro simulation at a solved frame, saved in the
 * native geometry file format so a later session can go on from it instead of solving again from
 * the start frame.
 *
 * A checkpoint is the solved frame's detail as the solver keeps it (one VDB primitive per scalar
 * and vector field, the staggered velocity and each staggered field such as the advection
 * reflection), with detail attributes holding the frame, the hash of the simulation that solved it
 * and the active tiles, so a field read back has the same tiles even where a grid holds only its
 * background. Everything else a step reads is either rebuilt each frame (sources, colliders,
 * substeps) or follows from absolute time (noise), so nothing more is needed to go on.
 *
 * Files are named <Checkpoint Base Name>.v<Checkpoint Version>.<frame>.ngeo, the frame padded to 4
 * digits, with .<series> before the frame for a simulation of another view or under a render context
 * (see pyroCheckpointSeries()), so each of those keeps checkpoints of its own.
 **/

// The detail attributes a checkpoint file carries beside the solved fields.
inline constexpr const char* kPyroCheckpointFormatAttr = "pyroCheckpointFormat";
inline constexpr const char* kPyroCheckpointFrameAttr = "pyroCheckpointFrame";
inline constexpr const char* kPyroCheckpointSolveHashAttr = "pyroCheckpointSolveHash";
inline constexpr const char* kPyroCheckpointTilesAttr = "pyroCheckpointTiles";

inline constexpr int kPyroCheckpointFormat = 1;

struct PyroCheckpointSettings {
    bool save = false;
    // Absolute, with project path variables already expanded.
    std::string folder;
    std::string baseName = "pyro";
    int version = 1;
    // The checkpoints kept up to the newest one written; 0 keeps every one.
    int trailLength = 2;
    // A checkpoint is written every this many solved frames.
    int interval = 5;
    // pyroCheckpointSeries() of the simulation the files are of.
    std::string series;
};

struct PyroCheckpoint {
    // The file read, which may be spelled otherwise than pyroCheckpointPath() of its frame.
    std::string path;
    int frame = 0;
    U64 solveHash = 0;
    // The solved frame without the checkpoint's own attributes.
    GeoDetailConstPtr solved;
    std::vector<SparseTileCoord> tiles;
};

struct PyroCheckpointSearch {
    bool found = false;
    PyroCheckpoint checkpoint;
    // Frames whose checkpoint was saved by another simulation, newest first.
    std::vector<int> mismatched;
    // One message per checkpoint that could not be read, newest first.
    std::vector<std::string> unreadable;
    // The search was stopped by its abort callback; nothing was found.
    bool aborted = false;
};

/**
 * @brief The identity a checkpoint is saved and matched under: @p solveHash with the render context
 * key and the view the simulation ran under folded in, since either can make it solve differently.
 * The main view under no context gives @p solveHash itself.
 **/
U64 pyroCheckpointIdentity(U64 solveHash,
                           U64 contextKey,
                           int view) WARN_UNUSED_RETURN;

/**
 * @brief The part of a checkpoint file name telling the simulations of @p view under render context
 * @p contextKey from the others: empty for the main view under no context, else "view<view>",
 * "ctx<contextKey in hex>" or both joined by an underscore.
 **/
std::string pyroCheckpointSeries(U64 contextKey,
                                 int view) WARN_UNUSED_RETURN;

/** @brief Whether checkpoints are written and read: Save Checkpoints on, with a folder and a base name. */
bool pyroCheckpointsEnabled(const PyroCheckpointSettings& settings) WARN_UNUSED_RETURN;

/**
 * @brief Whether a checkpoint is written once @p frame is solved: every Interval frames
 * counted from @p startFrame, which is the first.
 **/
bool pyroCheckpointDue(const PyroCheckpointSettings& settings,
                       int startFrame,
                       int frame) WARN_UNUSED_RETURN;

std::string pyroCheckpointPath(const PyroCheckpointSettings& settings,
                               int frame) WARN_UNUSED_RETURN;

/** @brief The frames there is a checkpoint file of, ascending; empty when the folder does not exist. */
std::vector<int> pyroCheckpointFrames(const PyroCheckpointSettings& settings) WARN_UNUSED_RETURN;

/** @brief The active tiles of @p field, in slot order. */
std::vector<SparseTileCoord> pyroCheckpointTiles(const SparseTileField& field) WARN_UNUSED_RETURN;

enum class PyroCheckpointWriteResult {
    eWritten,
    eFailed,
    eAborted,
};

/**
 * @brief Writes @p solved, the detail of solved frame @p frame, with @p solveHash and @p tiles,
 * creating the folder when missing. The file is replaced whole or not at all. eFailed with
 * @p error set on failure; eAborted, leaving no file behind, once @p aborted returns true while
 * the file is written.
 **/
PyroCheckpointWriteResult pyroWriteCheckpoint(const PyroCheckpointSettings& settings,
                                              int frame,
                                              U64 solveHash,
                                              const GeoDetail& solved,
                                              const std::vector<SparseTileCoord>& tiles,
                                              std::string* error,
                                              const std::function<bool()>& aborted = std::function<bool()>()) WARN_UNUSED_RETURN;

/**
 * @brief Reads the checkpoint at @p path. False with @p error set when it is not a readable
 * checkpoint, or when @p aborted returned true while it was read.
 **/
bool pyroReadCheckpoint(const std::string& path,
                        PyroCheckpoint* checkpoint,
                        std::string* error,
                        const std::function<bool()>& aborted = std::function<bool()>()) WARN_UNUSED_RETURN;

/**
 * @brief Deletes the checkpoints of frames up to @p newest beyond the Trail Length newest of
 * them; those after @p newest, left by an earlier run, are kept. Returns how many were deleted.
 **/
int pyroPruneCheckpoints(const PyroCheckpointSettings& settings,
                         int newest);

/**
 * @brief The newest checkpoint of a frame in [@p first, @p last] saved by the simulation of
 * @p solveHash, reporting the newer ones skipped on the way. Polls @p aborted before and while
 * reading each candidate, and stops with PyroCheckpointSearch::aborted set once it returns true.
 **/
PyroCheckpointSearch pyroFindCheckpoint(const PyroCheckpointSettings& settings,
                                        int first,
                                        int last,
                                        U64 solveHash,
                                        const std::function<bool()>& aborted = std::function<bool()>()) WARN_UNUSED_RETURN;

enum class PyroCheckpointFileState {
    // Saved by the simulation it was listed against, so it can be resumed from.
    eMatching,
    // Saved by another simulation, or by this one before an edit: never resumed from.
    eStale,
    eUnreadable,
};

struct PyroCheckpointFile {
    int frame = 0;
    std::string path;
    std::uintmax_t bytes = 0;
    PyroCheckpointFileState state = PyroCheckpointFileState::eUnreadable;
    // Empty unless state is eUnreadable.
    std::string error;
};

/**
 * @brief The checkpoint files of @p settings, ascending by frame, each matched against @p identity
 * (see pyroCheckpointIdentity()). Only the stamps of each file are read, not its fields, so the
 * file's content hash is not verified: a file damaged past its stamps is listed by its stamps and
 * reported unreadable when a resume reads it. Stops, returning those listed so far, once
 * @p aborted returns true.
 **/
std::vector<PyroCheckpointFile> pyroListCheckpoints(const PyroCheckpointSettings& settings,
                                                    U64 identity,
                                                    const std::function<bool()>& aborted = std::function<bool()>()) WARN_UNUSED_RETURN;

/** @brief The last checkpoint a solver wrote; @p written false when it has written none. */
struct PyroCheckpointWritten {
    bool written = false;
    int frame = 0;
    std::string path;
};

/**
 * @brief The one-line status of the checkpoints of @p settings: the last one written and the frames
 * on disk, each matched against @p identity as pyroListCheckpoints() does, e.g.
 * "Last written: frame 20 → /sim/pyro.v1.0020.ngeo; 2 on disk (frames 15, 20)". It ends in
 * ", stale: the solve changed since they were written" when none of them can be resumed from, else
 * names the stale and unreadable frames, as in "3 on disk (frames 5, 10, 15); stale: frame 10;
 * unreadable: frame 15", and says "none on disk" when the folder holds none or does not exist.
 * Stops listing once @p aborted returns true.
 **/
std::string pyroCheckpointStatus(const PyroCheckpointSettings& settings,
                                 const PyroCheckpointWritten& last,
                                 U64 identity,
                                 const std::function<bool()>& aborted = std::function<bool()>()) WARN_UNUSED_RETURN;

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroCheckpoint_h
