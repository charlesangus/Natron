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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "SceneLensMapBake.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <QtCore/QCoreApplication>
#include <QtCore/QThread>

#include "Engine/ContentHasher.h"
#include "Engine/Nodes/Scene/SceneLens.h"

NATRON_NAMESPACE_ENTER

namespace SceneLensMapBake {
namespace {
    // Rows baked between two checks of the abort flag, which only the calling thread may read.
    const int kRowsPerBand = 32;

    // How many slots serve each URI: the store drops a map once none does.
    std::mutex gServedLock;
    std::map<std::string, int> gServed;

    void
    acquire(const std::string& uri)
    {
        std::lock_guard<std::mutex> lock(gServedLock);
        ++gServed[uri];
    }

    void
    release(const std::string& uri)
    {
        if (uri.empty()) {
            return;
        }
        bool last = false;
        {
            std::lock_guard<std::mutex> lock(gServedLock);
            std::map<std::string, int>::iterator found = gServed.find(uri);
            if (found == gServed.end()) {
                return;
            }
            last = (--found->second <= 0);
            if (last) {
                gServed.erase(found);
            }
        }
        if (last) {
            LiveTextureStore::instance().erase(uri);
        }
    }

    void
    appendAffine(const LensModels::Affine& a,
                 ContentHasher* hasher)
    {
        for (double value : { a.m00, a.m01, a.m10, a.m11, a.tx, a.ty }) {
            hasher->appendDouble(value);
        }
    }

    bool
    toPixel(double value,
            int* pixel)
    {
        if (!std::isfinite(value) || (value <= (double)std::numeric_limits<int>::min()) || (value >= (double)std::numeric_limits<int>::max())) {
            return false;
        }
        *pixel = (int)value;

        return true;
    }
} // namespace

bool
makeRequest(const LensModels::Model& model,
            const RectI& format,
            double pixelAspectRatio,
            Request* request,
            std::string* error)
{
    if (!model.valid || format.isNull() || !(pixelAspectRatio > 0.)) {
        *error = "The lens model or the plate's format is not valid.";

        return false;
    }
    const LensModels::Frame frame = { (double)format.x1, (double)format.y1, (double)format.x2, (double)format.y2, pixelAspectRatio };
    SceneLens::Bounds bounds;
    if (!SceneLens::undistortedBounds(model, frame, &bounds, error)) {
        return false;
    }
    RectI window;
    if (!toPixel(std::floor(std::min(bounds.x1, frame.x1)), &window.x1) || !toPixel(std::floor(std::min(bounds.y1, frame.y1)), &window.y1)
        || !toPixel(std::ceil(std::max(bounds.x2, frame.x2)), &window.x2) || !toPixel(std::ceil(std::max(bounds.y2, frame.y2)), &window.y2)) {
        *error = "The lens's undistorted bounds lie beyond the pixel coordinates a map can hold.";

        return false;
    }
    request->model = model;
    request->frame = frame;
    request->window.format = format;
    request->window.window = window;

    return true;
}

U64
getHash(const Request& request)
{
    const LensModels::Model& model = request.model;
    ContentHasher hasher;

    hasher.appendBool(model.valid);
    hasher.appendI64((std::int64_t)model.type);
    hasher.appendI64((std::int64_t)model.core);
    appendAffine(model.toCore, &hasher);
    appendAffine(model.fromCore, &hasher);
    appendAffine(model.toCoreInverse, &hasher);
    appendAffine(model.fromCoreInverse, &hasher);
    hasher.appendBytes(model.c, sizeof(model.c));
    for (double value : { request.frame.x1, request.frame.y1, request.frame.x2, request.frame.y2, request.frame.par }) {
        hasher.appendDouble(value);
    }
    for (const RectI* rect : { &request.window.format, &request.window.window }) {
        for (int side : { rect->x1, rect->y1, rect->x2, rect->y2 }) {
            hasher.appendI64(side);
        }
    }

    return hasher.finalize();
}

std::string
getUri(const Request& request)
{
    return LiveTextureSource::makeUri(kSceneLensMapUriNode, kSceneLensMapUriLayer, getHash(request));
}

LiveTextureBufferConstPtr
bake(const Request& request,
     const std::function<bool()>& aborted,
     std::string* error)
{
    error->clear();
    const RectI& window = request.window.window;
    const RectI& format = request.window.format;
    const std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(window.width(), window.height());
    if (!buffer) {
        *error = "The lens map of " + std::to_string(window.width()) + " by " + std::to_string(window.height()) + " pixels does not fit in memory.";

        return LiveTextureBufferConstPtr();
    }
    const LensModels::Model& model = request.model;
    const double width = (double)format.width();
    const double height = (double)format.height();
    const int rows = window.height();
    const int columns = window.width();
    for (int band = 0; band < rows; band += kRowsPerBand) {
        if (aborted && aborted()) {
            return LiveTextureBufferConstPtr();
        }
        tbb::parallel_for(tbb::blocked_range<int>(band, std::min(rows, band + kRowsPerBand)), [&](const tbb::blocked_range<int>& range) {
            for (int j = range.begin(); j < range.end(); ++j) {
                float* row = buffer->getRow(j);
                const double y = window.y1 + j + 0.5;
                for (int i = 0; i < columns; ++i) {
                    float* texel = row + 4 * (std::size_t)i;
                    LensModels::Sample s;
                    if (!model.map(LensModels::eDirectionDistort, window.x1 + i + 0.5, y, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
                        std::fill(texel, texel + 4, 0.f);
                        continue;
                    }
                    const double u = (s.x - format.x1) / width;
                    const double v = (s.y - format.y1) / height;
                    texel[0] = (float)u;
                    texel[1] = (float)v;
                    texel[2] = 0.f;
                    texel[3] = ((u >= 0.) && (u < 1.) && (v >= 0.) && (v < 1.)) ? 1.f : 0.f;
                }
            }
        });
    }

    return buffer;
} // bake

bool
mayBakeOnThisThread()
{
    QCoreApplication* app = QCoreApplication::instance();

    return !app || (QThread::currentThread() != app->thread());
}

Slot::~Slot()
{
    clear();
}

Slot::ResultEnum
Slot::serve(const Request& request,
            const std::function<bool()>& aborted,
            std::string* error)
{
    const std::string uri = getUri(request);
    LiveTextureStore& store = LiveTextureStore::instance();
    LiveTextureBufferConstPtr buffer = store.find(uri);
    if (!buffer) {
        std::lock_guard<std::mutex> lock(_lock);
        if (_uri == uri) {
            buffer = _buffer;
        }
    }
    if (!buffer) {
        buffer = bake(request, aborted, error);
        if (!buffer) {
            return error->empty() ? eResultAborted : eResultFailed;
        }
    }
    if (!store.contains(uri)) {
        store.insert(uri, buffer);
    }
    std::string previous;
    {
        std::lock_guard<std::mutex> lock(_lock);
        if (_uri != uri) {
            acquire(uri);
            previous = _uri;
            _uri = uri;
        }
        _buffer = buffer;
    }
    release(previous);

    return eResultServed;
}

std::string
Slot::getUri() const
{
    std::lock_guard<std::mutex> lock(_lock);

    return _uri;
}

void
Slot::clear()
{
    std::string previous;
    {
        std::lock_guard<std::mutex> lock(_lock);
        previous.swap(_uri);
        _buffer.reset();
    }
    release(previous);
}
} // namespace SceneLensMapBake

NATRON_NAMESPACE_EXIT
