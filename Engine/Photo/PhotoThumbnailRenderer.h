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

#ifndef Engine_Photo_PhotoThumbnailRenderer_h
#define Engine_Photo_PhotoThumbnailRenderer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>

#include <QtCore/QByteArray>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QTimer>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

class PhotoCatalog;

/**
 * @brief Renders the take of a catalog image through its graph, one at a time in the background,
 * and keeps the result in the catalog's thumbnail table.
 *
 * A request names an image and a take (kDefaultTake: the image's main take, else its first). The
 * renderer reads the take's latest project file, derives the cache key "take:<sha1 of the file>"
 * and, when the catalog holds a thumbnail stored under that key, answers from it. Otherwise it
 * loads the file into a scratch app instance and renders the thumbnail output (the RenderOutput
 * whose purpose is "thumbnail", else the first RenderOutput by name, else the input of the first
 * Viewer) once at kLongEdge, and stores the JPEG under the take. A take that cannot be rendered
 * is reported once per file content; it is retried when the file changes.
 *
 * Everything but the blocking render runs on the owner's thread, which is also the only thread
 * that may use the catalog. A catalog that is busy (an import holds it) defers the request. The
 * render waits while a viewer of any open project is rendering, and setCatalog() aborts the
 * render in flight and drops the queue.
 **/
class PhotoThumbnailRenderer : public QObject {
    Q_OBJECT

public:
    static constexpr int kLongEdge = 512;
    static constexpr std::int64_t kDefaultTake = -1;

    explicit PhotoThumbnailRenderer(QObject* parent = nullptr);
    ~PhotoThumbnailRenderer() override;

    /// Switches to another catalog (or none): aborts the render in flight, forgets the queue and
    /// recorded errors. The catalog must outlive the renderer or be detached first.
    void setCatalog(PhotoCatalog* catalog);

    /// Queues a request; one already queued or running for the same image and take is kept.
    /// Newest requests are served first.
    void request(std::int64_t imageId, std::int64_t takeId);

    /// Replaces the check that holds renders back while the user's viewer is rendering.
    void setBusyCheck(std::function<bool()> check);

    /// The cache key of a take file, "take:" followed by the SHA-1 of its content. False, with
    /// *error set, when the file cannot be read.
    static bool sourceKeyOfFile(const std::string& file, std::string* key, std::string* error);

    int renderCount() const { return _renderCount; }

Q_SIGNALS:
    /// A rendered thumbnail, from the catalog or just rendered. requestedTakeId is the take as
    /// requested, takeId the take it was made from.
    void thumbnailReady(qlonglong imageId, qlonglong requestedTakeId, qlonglong takeId, const QByteArray& jpeg);

    /// The take cannot be rendered; the embedded thumbnail stays.
    void thumbnailFailed(qlonglong imageId, qlonglong requestedTakeId, const QString& error);

private:
    struct Request {
        std::int64_t imageId = 0;
        std::int64_t takeId = kDefaultTake;
    };

    struct Resolved {
        std::int64_t takeId = 0;
        std::string file;
        std::string key;
    };

    struct KnownError {
        std::string key;
        std::string message;
    };

    class Job;

    void pump();
    void schedulePump(int delayMs);
    std::string resolve(const Request& request, Resolved* out);
    void onJobFinished(std::uint64_t generation);
    void abortActive();

    PhotoCatalog* _catalog = nullptr;
    std::uint64_t _generation = 0;
    std::deque<Request> _queue;
    std::set<std::pair<std::int64_t, std::int64_t>> _queued;
    std::unique_ptr<Job> _active;
    Request _activeRequest;
    Resolved _activeResolved;
    std::map<std::int64_t, KnownError> _errors;
    std::function<bool()> _busyCheck;
    QTimer _timer;
    int _renderCount = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoThumbnailRenderer_h
