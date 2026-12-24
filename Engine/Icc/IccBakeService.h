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

#ifndef Engine_Icc_IccBakeService_h
#define Engine_Icc_IccBakeService_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>

#include <QByteArray>
#include <QString>
#include <QtGlobal>

#include "Engine/Icc/IccCube.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Bakes IccCubes on the global thread pool for clients that must not wait, such as a viewer
 * on the UI thread: a coarse cube first, then the accurate one that replaces it.
 *
 * All methods may be called from any thread, also from inside a callback, and none waits for a
 * bake except shutdown().
 *
 * What a client can rely on:
 * - Callbacks run on a thread of the global pool, never inside request(), even for a cached cube.
 * - The callbacks of one client run one at a time and in order, those of different clients may
 *   overlap. No lock of the service is held meanwhile.
 * - Once a request() returns, no callback of the client's earlier request starts, even if its cube
 *   was already finished. One that started before may still be running, since request() does not
 *   wait; the new request's callbacks start only after it returned. A callback that posts to
 *   another thread should post Result::key too, so that a late arrival can be told apart.
 * - Once withdraw() returns, no callback of the client starts or is running. The one exception is
 *   a withdraw() from inside the client's own callback, which cannot wait for itself.
 *
 * Callbacks should be short, must not throw, and must not wait for a thread or a lock that a
 * caller of withdraw() or shutdown() may hold.
 **/
class IccBakeService {
public:
    static constexpr int kCoarseGridSize = 33;
    static constexpr int kFineGridSize = 65;

    // A coarse and a fine cube together take under 4 MB.
    static constexpr std::size_t kDefaultCacheBytes = 64 * 1024 * 1024;

    /**
     * @brief One independent consumer of cubes, with at most one request at a time. A viewer that
     * needs several cubes at once (two sides, a proof and a distance) takes one for each.
     **/
    typedef quint64 ClientId;

    struct Result {
        // IccCube::key() of the description at gridSize, also when the bake failed.
        QByteArray key;
        int gridSize = 0;
        // Null if the bake failed, with the reason in error.
        IccCube::Ptr cube;
        QString error;
        // Whether this is the request's last callback: the fine cube, or a failure.
        bool isFinal = false;
    };

    typedef std::function<void(const Result&)> Callback;

    // As IccCube::bake().
    typedef std::function<IccCube::Ptr(const IccCube::Description&, const std::atomic<bool>* cancel, QString* error)> BakeFunction;

    /**
     * @brief A service of its own, with its own cache; @p bake replaces IccCube::bake() in tests.
     **/
    explicit IccBakeService(std::size_t cacheBytes = kDefaultCacheBytes, BakeFunction bake = BakeFunction());

    // Calls shutdown().
    ~IccBakeService();

    IccBakeService(const IccBakeService&) = delete;
    IccBakeService& operator=(const IccBakeService&) = delete;

    /**
     * @brief The application's service, made on first use and never destroyed. AppManager shuts it
     * down.
     **/
    static IccBakeService& global();

    // An id no other client of the process has.
    static ClientId newClient();

    /**
     * @brief Asks for the cube of @p description, whose gridSize is ignored, and replaces the
     * client's previous request.
     *
     * @p callback gets the coarse cube and then the fine one. A cached coarse cube is not baked
     * again, and when the fine one is cached it is the only callback. A failure is the last
     * callback; it is not remembered, so the next request tries again.
     *
     * Clients waiting for equal keys share one bake. A bake is cancelled when its last client is
     * gone.
     *
     * Does nothing after shutdown(), or while another thread's withdraw() of the same client
     * waits for its callback, so a callback that always asks again cannot outlive its client.
     **/
    void request(ClientId client, const IccCube::Description& description, Callback callback);

    /**
     * @brief Drops the client's request and waits for a callback of it that is running. The client
     * may request again later.
     **/
    void withdraw(ClientId client);

    /**
     * @brief Drops every request, cancels the bakes and waits for those running, which takes a
     * slice of a cube at most, and for running callbacks. It does not wait for work the pool has
     * not started, so a busy pool cannot hold it up. The cached cubes are let go. Later requests
     * are ignored.
     **/
    void shutdown();

private:
    struct State;

    // Shared with the work queued on the pool, which may start after the service is gone.
    std::shared_ptr<State> _state;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Icc_IccBakeService_h
