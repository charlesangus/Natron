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

#ifndef Engine_Nodes_Scene_LevelSetFields_h
#define Engine_Nodes_Scene_LevelSetFields_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The level-set fields of USD volumes, as a 3D view reads them to draw a volume as its
 * isosurface. Renders read the fields themselves and never go through here.
 **/
namespace LevelSetFields {

/** @brief A level-set field as its OpenVDBAsset names it at one time. */
struct Field {
    PXR_NS::SdfPath path;
    // Resolved, or the asset path as authored when it resolves to nothing.
    std::string file;
    // Empty for the file's first grid.
    std::string gridName;
    // Which of the grids named gridName, from 0 in file order.
    int index = 0;

    bool operator==(const Field& other) const
    {
        return (path == other.path) && (file == other.file) && (gridName == other.gridName) && (index == other.index);
    }
};

/** @brief A volume prim drawn as the isosurface of its level-set fields. */
struct Volume {
    PXR_NS::SdfPath path;
    // In field relationship name order, those with no file at the time left out.
    std::vector<Field> fields;
    // Per field, what maps its grids' world space into the volume prim's local space: the
    // field prim's local-to-world transform, then the inverse of the volume's, at the time.
    std::vector<PXR_NS::GfMatrix4d> toVolume;
    // Whether any field's file, grid, class or transform relative to the volume may change with
    // time, so that another frame may show other grids or place them elsewhere.
    bool timeVarying = false;
};

/**
 * @brief The type the prim's strongest opinion outside @p ignored gives it: what the prim is
 * before the layer that draws it otherwise retypes it.
 **/
PXR_NS::TfToken typeNameIgnoring(const PXR_NS::UsdPrim& prim,
                                 const PXR_NS::SdfLayerHandle& ignored);

/**
 * @brief Fills @p volume with the level-set fields the volume @p prim binds at @p time. False
 * when the prim is drawn as a volume: none of its OpenVDBAsset fields has fieldClass levelSet
 * with a file at that time, or one of them is a fog volume, which is what a volume is drawn
 * from. The prim's type is not looked at.
 **/
bool collectVolume(const PXR_NS::UsdPrim& prim,
                   PXR_NS::UsdTimeCode time,
                   Volume* volume);

/**
 * @brief Reads the grid @p field names: false with @p error set when the file or grid is missing,
 * when @p aborted stops the read, or when the grid is not a float or double level set.
 **/
bool readGrid(const Field& field,
              GeoVDBGridBaseConstPtr* grid,
              std::string* error,
              const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc());

} // namespace LevelSetFields

// The memory the level-set grids read for one view may take.
inline constexpr std::size_t kLevelSetGridBudget = std::size_t(1) << 30;

/**
 * @brief Reads level-set grids for a 3D view on a thread of its own, into a cache of its own,
 * keyed by the field and the file's stamp in FileStampRegistry, so that a file reloaded is read
 * again. A read that fails is cached as failed, with its error. Grids leave least recently used
 * first once their total memory passes the budget; the one read last always stays.
 *
 * find() and request() never look at the disk: they key by the stamp FileStampRegistry has
 * recorded, and a field whose file has none is stamped on the reading thread. A read is pinned
 * to the identity recorded with that stamp: a file that is another one on disk, before or after
 * the read, is cached as failed with FileStampRegistry::changedOnDiskMessage(), until Reload
 * invalidates its stamp.
 *
 * Each request() replaces the reads queued before it and stops the read in progress unless the
 * requests passed include it: only what the view shows at the time is read. Each read runs on a
 * thread of its own, which the reading thread stops waiting for once the read is stopped, since
 * OpenVDB cannot stop within a grid: the next read starts at once and the stopped one's result is
 * dropped when it ends. A grid's content hash is computed on the read's thread too, so that
 * meshing keys cost the view nothing. The listener is called on the reading thread after each
 * read lands. Thread-safe.
 **/
class LevelSetGridLoader {
public:
    explicit LevelSetGridLoader(std::size_t budgetBytes = kLevelSetGridBudget);
    // Stops the read in progress and waits for its thread.
    ~LevelSetGridLoader();

    LevelSetGridLoader(const LevelSetGridLoader&) = delete;
    LevelSetGridLoader& operator=(const LevelSetGridLoader&) = delete;

    /**
     * @brief The grid read for @p field, null when it has not been read or its read failed, which
     * @p failed and @p error then tell. A hit becomes the most recently used.
     **/
    GeoVDBGridConstPtr find(const LevelSetFields::Field& field,
                            bool* failed = nullptr,
                            std::string* error = nullptr);

    void request(const std::vector<LevelSetFields::Field>& fields);

    void setListener(const std::function<void()>& listener);

    /**
     * @brief Calls the listener on the reading thread soon, as if a read had landed: for callers
     * that may not call it themselves under the locks they hold.
     **/
    void notify();

    /** @brief Called on the reading thread as each read starts; for tests. */
    void setStartHook(const std::function<void()>& hook);

    /** @brief Called on a read's own thread before it opens the file; for tests. */
    void setReadHook(const std::function<void(const LevelSetFields::Field&)>& hook);

    /** @brief No read queued or in progress. */
    bool isIdle() const;

    /** @brief How many reads have landed in the cache, failed ones included. */
    U64 getLandedCount() const;

    /** @brief How many reads were started. */
    U64 getReadCount() const;

    std::size_t getSizeInBytes() const;

private:
    struct Key {
        LevelSetFields::Field field;
        U64 stamp = 0;

        bool operator==(const Key& other) const
        {
            return (stamp == other.stamp) && (field == other.field);
        }

        struct Hash {
            std::size_t operator()(const Key& key) const;
        };
    };

    struct Entry {
        GeoVDBGridConstPtr grid;
        std::string error;
        std::size_t bytes = 0;
    };

    typedef std::list<std::pair<Key, Entry>> Entries;

    struct Read;

    // False when the file has no recorded stamp yet. Never looks at the disk.
    static bool recordedKey(const LevelSetFields::Field& field,
                            Key* key);
    // Needs _mutex.
    void insertLocked(const Key& key,
                      Entry entry);
    void run();
    // Joins the stopped reads that have ended; with @p room, first waits for the oldest while
    // more than that many are still running.
    void reapStopped(std::size_t room);

    mutable std::mutex _mutex;
    std::condition_variable _wake;
    std::size_t _budget;
    std::size_t _bytes = 0;
    // Most recently used first.
    Entries _entries;
    std::unordered_map<Key, Entries::iterator, Key::Hash> _index;
    std::deque<LevelSetFields::Field> _queue;
    bool _busy = false;
    LevelSetFields::Field _current;
    // Set by a request() that leaves out _current, before or after its read starts.
    bool _currentStopped = false;
    std::shared_ptr<Read> _read;
    bool _quit = false;
    bool _notify = false;
    U64 _landed = 0;
    U64 _reads = 0;
    std::mutex _listenerMutex;
    std::function<void()> _listener;
    std::function<void()> _startHook;
    std::function<void(const LevelSetFields::Field&)> _readHook;
    // The reading thread's alone, then the destructor's once that thread has ended.
    std::vector<std::pair<std::thread, std::shared_ptr<Read>>> _stopped;
    std::thread _thread;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_LevelSetFields_h
