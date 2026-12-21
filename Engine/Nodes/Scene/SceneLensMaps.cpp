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

#include "SceneLensMaps.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include <OpenImageIO/imageio.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include "Engine/AbortPollHook.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/OverlayMapFetch.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

namespace SceneLensMaps {
namespace {
    // Texels converted between two checks of the abort flag, which only the calling thread may
    // read: counted in texels rather than rows, as a map's width has no bound.
    const std::size_t kTexelsPerBand = std::size_t(1) << 16;
    // Each inverted texel runs a Newton solve, so its bands are smaller for the same latency.
    const std::size_t kInvertedTexelsPerBand = std::size_t(1) << 13;
    // Below what a float position holds at a few thousand pixels, so solving finer gains nothing.
    const double kInverseTolerancePixels = 1e-3;
    const std::size_t kCacheBudgetBytes = std::size_t(1) << 30;

    struct Cache {
        std::mutex mutex;
        std::condition_variable loaded;
        std::map<std::string, MapConstPtr> maps;
        // Most recently used first.
        std::list<std::string> order;
        std::size_t bytes = 0;
        std::set<std::string> loading;
        std::atomic<std::uint64_t> generation { 0 };

        MapConstPtr findLocked(const std::string& key)
        {
            const std::map<std::string, MapConstPtr>::const_iterator found = maps.find(key);
            if (found == maps.end()) {
                return MapConstPtr();
            }
            order.remove(key);
            order.push_front(key);

            return found->second;
        }

        void insertLocked(const std::string& key,
                          const MapConstPtr& map)
        {
            if (maps.count(key) != 0) {
                return;
            }
            maps[key] = map;
            order.push_front(key);
            bytes += map->buffer->getByteSize();
            // The map just loaded stays even over the budget: its caller is about to use it.
            while ((bytes > kCacheBudgetBytes) && (order.size() > 1)) {
                const std::string oldest = order.back();
                order.pop_back();
                const std::map<std::string, MapConstPtr>::iterator it = maps.find(oldest);
                if (it != maps.end()) {
                    bytes -= it->second->buffer->getByteSize();
                    maps.erase(it);
                }
            }
        }
    };

    Cache&
    getCache()
    {
        static Cache cache;

        return cache;
    }

    // Clears the loading mark of a key however its load ends, so waiting threads never hang.
    class LoadingGuard {
    public:
        LoadingGuard(Cache* cache,
                     const std::string& key)
            : _cache(cache)
            , _key(key)
        {
        }

        ~LoadingGuard()
        {
            {
                std::lock_guard<std::mutex> lock(_cache->mutex);
                if (result) {
                    _cache->insertLocked(_key, result);
                }
                _cache->loading.erase(_key);
            }
            _cache->loaded.notify_all();
        }

        MapConstPtr result;

    private:
        Cache* _cache;
        std::string _key;
    };

    typedef std::function<Status(MapConstPtr*, std::string*)> Producer;

    Status
    obtain(const std::string& key,
           const Producer& produce,
           const std::function<bool()>& aborted,
           MapConstPtr* map,
           std::string* error)
    {
        Cache& cache = getCache();
        // The thread loading the map may render a live one, which reads a scene.
        std::optional<SceneWriteBarrier::WaitScope> waiting;

        for (;;) {
            {
                std::unique_lock<std::mutex> lock(cache.mutex);
                const MapConstPtr found = cache.findLocked(key);
                if (found) {
                    *map = found;

                    return eStatusLoaded;
                }
                if (cache.loading.insert(key).second) {
                    break;
                }
                if (waiting) {
                    cache.loaded.wait_for(lock, std::chrono::milliseconds(10));
                }
            }
            if (!waiting) {
                waiting.emplace();
            }
            if (aborted && aborted()) {
                return eStatusAborted;
            }
        }
        waiting.reset();
        LoadingGuard guard(&cache, key);
        MapConstPtr produced;
        Status status = eStatusFailed;
        try {
            status = produce(&produced, error);
        } catch (const std::exception& e) {
            *error = std::string("The lens map could not be loaded: ") + e.what();

            return eStatusFailed;
        }
        if (status != eStatusLoaded) {
            if (status == eStatusAborted) {
                error->clear();
            }

            return status;
        }
        guard.result = produced;
        *map = produced;

        return eStatusLoaded;
    } // obtain

    std::string
    bitsOf(double value)
    {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));

        return std::to_string(bits);
    }

    // A file's key carries its stamp, so a file rewritten and reloaded is never served from the cache.
    std::string
    sourceKey(const Request& request,
              const std::string& path)
    {
        std::string key = isLiveUri(path) ? ("live|" + path) : ("file|" + path + "|" + std::to_string(FileStampRegistry::instance().stamp(path)));

        return key + ((request.mapType == eMapTypeIDistort) ? ("|idistort|" + bitsOf(request.idistortScale)) : std::string("|stmap"));
    }

    const std::string&
    authoredPath(const Request& request,
                 Direction direction)
    {
        return (direction == eDirectionUndistort) ? request.undistortMap : request.redistortMap;
    }

    Direction
    opposite(Direction direction)
    {
        return (direction == eDirectionUndistort) ? eDirectionRedistort : eDirectionUndistort;
    }

    bool
    toRect(std::int64_t x1,
           std::int64_t y1,
           std::int64_t x2,
           std::int64_t y2,
           RectI* rect)
    {
        const std::int64_t low = std::numeric_limits<int>::min();
        const std::int64_t high = std::numeric_limits<int>::max();
        if ((x1 < low) || (y1 < low) || (x2 > high) || (y2 > high) || (x2 <= x1) || (y2 <= y1)) {
            return false;
        }
        *rect = RectI((int)x1, (int)y1, (int)x2, (int)y2);

        return true;
    }

    void
    setBlank(float* texel)
    {
        texel[0] = texel[1] = std::numeric_limits<float>::quiet_NaN();
        texel[2] = texel[3] = 0.f;
    }

    struct Channels {
        int count = 0;
        int red = 0;
        int green = 1;
        // -1 when every texel has a position.
        int alpha = -1;
    };

    /*
     * Writes row j, from the bottom, of a map from the pixels of its source, as SceneLensMapBake
     * writes its texels: an STMap's red and green are kept as they are, so a baked map loads
     * unchanged. A texel without any is left NaN for extendPositions(). Returns how many texels
     * have a position.
     */
    std::size_t
    storeRow(const Request& request,
             const LiveTextureWindow& window,
             int j,
             const float* pixels,
             const Channels& channels,
             LiveTextureBuffer* buffer)
    {
        const RectI& format = window.format;
        const RectI& texels = window.window;
        const double width = (double)format.width();
        const double height = (double)format.height();
        const double y = texels.y1 + j + 0.5;
        const int columns = texels.width();
        float* row = buffer->getRow(j);
        std::size_t positions = 0;

        for (int i = 0; i < columns; ++i) {
            const float* pixel = pixels + (std::size_t)i * (std::size_t)channels.count;
            float* texel = row + 4 * (std::size_t)i;
            float u = pixel[channels.red];
            float v = pixel[channels.green];
            const bool hasPosition = (channels.alpha < 0) || (pixel[channels.alpha] > 0.f);
            // Black with alpha 0 is how most writers leave the outside of a lens.
            const bool isBlank = !hasPosition && (u == 0.f) && (v == 0.f);
            if (request.mapType == eMapTypeIDistort) {
                u = (float)((texels.x1 + i + 0.5 + (double)u * request.idistortScale - format.x1) / width);
                v = (float)((y + (double)v * request.idistortScale - format.y1) / height);
            }
            if (isBlank || !std::isfinite(u) || !std::isfinite(v)) {
                setBlank(texel);
                continue;
            }
            texel[0] = u;
            texel[1] = v;
            texel[2] = 0.f;
            texel[3] = hasPosition ? 1.f : 0.f;
            if (hasPosition) {
                ++positions;
            }
        }

        return positions;
    } // storeRow

    Status
    finish(const std::shared_ptr<LiveTextureBuffer>& buffer,
           const LiveTextureWindow& window,
           std::size_t positions,
           const std::string& path,
           const std::function<bool()>& aborted,
           MapConstPtr* map,
           std::string* error)
    {
        if (positions == 0) {
            *error = "The lens map " + path + " holds no position: its alpha is 0 throughout.";

            return eStatusFailed;
        }
        if (!extendPositions(aborted, buffer.get())) {
            return eStatusAborted;
        }
        std::shared_ptr<Map> loaded = std::make_shared<Map>();
        loaded->buffer = buffer;
        loaded->window = window;
        *map = loaded;

        return eStatusLoaded;
    }

    std::shared_ptr<LiveTextureBuffer>
    createBuffer(const RectI& window,
                 const std::string& path,
                 std::string* error)
    {
        const std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(window.width(), window.height());
        if (!buffer) {
            *error = "The lens map " + path + " of " + std::to_string(window.width()) + " by " + std::to_string(window.height()) + " pixels does not fit in memory.";
        }

        return buffer;
    }

    Status
    readLive(const Request& request,
             const std::string& uri,
             const std::function<bool()>& aborted,
             MapConstPtr* map,
             std::string* error)
    {
        LiveTextureStore& store = LiveTextureStore::instance();
        const LiveTextureSource* source = nullptr;

        for (const LiveTextureSource& candidate : request.liveTextures) {
            if (candidate.getUri(request.frame) == uri) {
                source = &candidate;
                break;
            }
        }
        LiveTextureBufferConstPtr image = store.find(uri);
        if (!image && source) {
            (void)store.prepare(LiveTextureSourceList(1, *source), request.frame, aborted);
            if (aborted && aborted()) {
                return eStatusAborted;
            }
            image = store.find(uri);
        }
        if (!image) {
            const std::string failure = store.getFailure(uri);
            if (!failure.empty()) {
                *error = "The lens map " + uri + " could not be rendered: " + failure;
            } else if (source) {
                *error = "The lens map " + uri + " could not be rendered.";
            } else {
                *error = "The lens map " + uri + " is no image of the scene.";
            }

            return eStatusFailed;
        }
        LiveTextureWindow window = source ? source->getWindow(request.frame) : LiveTextureWindow();
        if (window.isNull()) {
            window.format = RectI(0, 0, image->getWidth(), image->getHeight());
            window.window = window.format;
        } else if ((window.window.width() != image->getWidth()) || (window.window.height() != image->getHeight())) {
            *error = "The lens map " + uri + " does not cover the window it was rendered for.";

            return eStatusFailed;
        }
        const std::shared_ptr<LiveTextureBuffer> buffer = createBuffer(window.window, uri, error);
        if (!buffer) {
            return eStatusFailed;
        }
        Channels channels;
        channels.count = 4;
        channels.alpha = 3;
        const int rows = window.window.height();
        const int bandRows = std::max(1, (int)(kTexelsPerBand / (std::size_t)window.window.width()));
        std::size_t positions = 0;
        for (int j = 0; j < rows; ++j) {
            if ((j % bandRows == 0) && aborted && aborted()) {
                return eStatusAborted;
            }
            positions += storeRow(request, window, j, image->getRow(j), channels, buffer.get());
        }

        return finish(buffer, window, positions, uri, aborted, map, error);
    } // readLive

    int
    findChannel(const OIIO::ImageSpec& spec,
                const char* name)
    {
        const int named = std::min(spec.nchannels, (int)spec.channelnames.size());

        for (int c = 0; c < named; ++c) {
            if (spec.channelnames[(std::size_t)c] == name) {
                return c;
            }
        }

        return -1;
    }

    Status
    readFile(const Request& request,
             const std::string& path,
             const std::function<bool()>& aborted,
             MapConstPtr* map,
             std::string* error)
    {
        FileStampRegistry& stamps = FileStampRegistry::instance();

        if (!stamps.matchesDisk(path)) {
            *error = FileStampRegistry::changedOnDiskMessage(path);

            return eStatusFailed;
        }
        // Red and green are positions, which must not come multiplied by alpha.
        OIIO::ImageSpec config;
        config.attribute("oiio:UnassociatedAlpha", 1);
        std::unique_ptr<OIIO::ImageInput> input = OIIO::ImageInput::open(path, &config);
        if (!input) {
            *error = "The lens map " + path + " could not be read: " + OIIO::geterror();

            return eStatusFailed;
        }
        const OIIO::ImageSpec spec = input->spec();
        if (spec.nchannels < 2) {
            *error = "The lens map " + path + " has fewer than two channels.";

            return eStatusFailed;
        }
        Channels channels;
        channels.count = spec.nchannels;
        channels.red = findChannel(spec, "R");
        channels.green = findChannel(spec, "G");
        if ((channels.red < 0) || (channels.green < 0)) {
            channels.red = 0;
            channels.green = 1;
        }
        channels.alpha = findChannel(spec, "A");
        if ((channels.alpha < 0) && (spec.alpha_channel >= 0) && (spec.alpha_channel < spec.nchannels)) {
            channels.alpha = spec.alpha_channel;
        }

        // Files run top-down from their display window's top, the map bottom-up from its bottom.
        const bool hasDisplay = (spec.full_width > 0) && (spec.full_height > 0);
        const std::int64_t fullX = hasDisplay ? spec.full_x : spec.x;
        const std::int64_t fullY = hasDisplay ? spec.full_y : spec.y;
        const std::int64_t fullWidth = hasDisplay ? spec.full_width : spec.width;
        const std::int64_t fullHeight = hasDisplay ? spec.full_height : spec.height;
        const std::int64_t displayTop = fullY + fullHeight;
        LiveTextureWindow window;
        if (!toRect(fullX, displayTop - (fullY + fullHeight), fullX + fullWidth, displayTop - fullY, &window.format)
            || !toRect(spec.x, displayTop - ((std::int64_t)spec.y + spec.height), (std::int64_t)spec.x + spec.width, displayTop - spec.y, &window.window)) {
            *error = "The lens map " + path + " has an empty or out of range data or display window.";

            return eStatusFailed;
        }
        const double pixelAspectRatio = spec.get_float_attribute("PixelAspectRatio", 1.f);
        if (std::isfinite(pixelAspectRatio) && (pixelAspectRatio > 0.)) {
            window.pixelAspectRatio = pixelAspectRatio;
        }
        const std::shared_ptr<LiveTextureBuffer> buffer = createBuffer(window.window, path, error);
        if (!buffer) {
            return eStatusFailed;
        }

        const bool tiled = (spec.tile_width > 0) && (spec.tile_height > 0);
        int bandRows = std::max(1, (int)(kTexelsPerBand / (std::size_t)spec.width));
        if (tiled) {
            bandRows = std::max(1, bandRows / spec.tile_height) * spec.tile_height;
        }
        const std::size_t rowFloats = (std::size_t)spec.width * (std::size_t)spec.nchannels;
        std::vector<float> block((std::size_t)std::min(bandRows, spec.height) * rowFloats);
        const int dataY2 = spec.y + spec.height;
        std::size_t positions = 0;
        for (int y = spec.y; y < dataY2; y += bandRows) {
            AbortPollHook::reached("LensMapFileRows");
            if (aborted && aborted()) {
                return eStatusAborted;
            }
            const int y2 = (int)std::min<std::int64_t>((std::int64_t)y + bandRows, dataY2);
            const bool ok = tiled ? input->read_tiles(0, 0, spec.x, spec.x + spec.width, y, y2, 0, 1, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, block.data())
                                  : input->read_scanlines(0, 0, y, y2, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, block.data());
            if (!ok) {
                *error = "The lens map " + path + " could not be read: " + input->geterror();

                return eStatusFailed;
            }
            for (int fileRow = y; fileRow < y2; ++fileRow) {
                const int j = dataY2 - 1 - fileRow;
                positions += storeRow(request, window, j, block.data() + (std::size_t)(fileRow - y) * rowFloats, channels, buffer.get());
            }
        }
        input->close();
        if (!stamps.matchesDisk(path)) {
            *error = FileStampRegistry::changedOnDiskMessage(path);

            return eStatusFailed;
        }

        return finish(buffer, window, positions, path, aborted, map, error);
    } // readFile

    Status
    readAuthored(const Request& request,
                 const std::string& path,
                 const std::function<bool()>& aborted,
                 MapConstPtr* map,
                 std::string* error)
    {
        return isLiveUri(path) ? readLive(request, path, aborted, map, error) : readFile(request, path, aborted, map, error);
    }

    // The distance in pixels between the positions of two texels; infinite when either has none.
    double
    positionStep(const Map& map,
                 int i1,
                 int j1,
                 int i2,
                 int j2)
    {
        const int columns = map.buffer->getWidth();
        const int rows = map.buffer->getHeight();
        for (int i : { i1, i2 }) {
            if ((i < 0) || (i >= columns)) {
                return std::numeric_limits<double>::infinity();
            }
        }
        for (int j : { j1, j2 }) {
            if ((j < 0) || (j >= rows)) {
                return std::numeric_limits<double>::infinity();
            }
        }
        const float* a = map.buffer->getRow(j1) + 4 * (std::size_t)i1;
        const float* b = map.buffer->getRow(j2) + 4 * (std::size_t)i2;
        if (!(a[3] > 0.f) || !(b[3] > 0.f)) {
            return std::numeric_limits<double>::infinity();
        }

        return std::hypot(((double)a[0] - b[0]) * map.window.format.width(), ((double)a[1] - b[1]) * map.window.format.height());
    }

    /*
     * Whether the position of texel (i, j) goes on from a neighbour's: the step to it is of the
     * order of the neighbour's own steps, however far the lens stretches.
     */
    bool
    isContinuous(const Map& map,
                 int i,
                 int j)
    {
        const double maxGrowth = 16.;
        const int offsets[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
        for (const int* offset : offsets) {
            const int ni = i + offset[0];
            const int nj = j + offset[1];
            const double step = positionStep(map, i, j, ni, nj);
            if (!std::isfinite(step)) {
                continue;
            }
            // Along the same line, as a lens may stretch one axis far more than the other.
            double neighbourStep = positionStep(map, ni, nj, ni + offset[0], nj + offset[1]);
            if (!std::isfinite(neighbourStep)) {
                neighbourStep = 0.;
            }
            if (step <= maxGrowth * std::max(neighbourStep, 1.)) {
                return true;
            }
        }

        return false;
    }

    /*
     * The other direction of source at its resolution: each texel holds the position that source
     * takes to its centre, found by Newton from the source texel that lands nearest it. Between
     * texels source is bilinear over those with a position, so the inverse is smooth where source
     * is.
     */
    Status
    invert(const Map& source,
           const std::string& path,
           const std::function<bool()>& aborted,
           MapConstPtr* map,
           std::string* error)
    {
        const LiveTextureBuffer& from = *source.buffer;
        const RectI& format = source.window.format;
        const RectI& texels = source.window.window;
        const double width = (double)format.width();
        const double height = (double)format.height();
        const int columns = texels.width();
        const int rows = texels.height();

        const int bandRows = std::max(1, (int)(kTexelsPerBand / (std::size_t)columns));
        double minX = format.x1, minY = format.y1, maxX = format.x2, maxY = format.y2;
        for (int j = 0; j < rows; ++j) {
            if (j % bandRows == 0) {
                AbortPollHook::reached("LensMapInverseBounds");
                if (aborted && aborted()) {
                    return eStatusAborted;
                }
            }
            const float* row = from.getRow(j);
            for (int i = 0; i < columns; ++i) {
                const float* texel = row + 4 * (std::size_t)i;
                if (!(texel[3] > 0.f)) {
                    continue;
                }
                const double x = format.x1 + texel[0] * width;
                const double y = format.y1 + texel[1] * height;
                const bool grows = (x < minX) || (x > maxX) || (y < minY) || (y > maxY);
                // A stray texel would otherwise size the whole inverse, though nothing leads to it.
                if (grows && isContinuous(source, i, j)) {
                    minX = std::min(minX, x);
                    maxX = std::max(maxX, x);
                    minY = std::min(minY, y);
                    maxY = std::max(maxY, y);
                }
            }
        }
        LiveTextureWindow window;
        window.format = format;
        window.pixelAspectRatio = source.window.pixelAspectRatio;
        if (!toPixel(std::floor(minX), &window.window.x1) || !toPixel(std::floor(minY), &window.window.y1)
            || !toPixel(std::ceil(maxX), &window.window.x2) || !toPixel(std::ceil(maxY), &window.window.y2)) {
            *error = "The lens map " + path + " holds positions out of range, so it cannot be inverted.";

            return eStatusFailed;
        }
        const RectI& out = window.window;
        const std::shared_ptr<LiveTextureBuffer> buffer = createBuffer(out, path, error);
        if (!buffer) {
            return eStatusFailed;
        }

        OverlayPointMap::SeedGrid seeds(RectD(out.x1, out.y1, out.x2, out.y2), out.width(), out.height());
        for (int j = 0; j < rows; ++j) {
            if ((j % bandRows == 0) && aborted && aborted()) {
                return eStatusAborted;
            }
            const float* row = from.getRow(j);
            for (int i = 0; i < columns; ++i) {
                const float* texel = row + 4 * (std::size_t)i;
                if (texel[3] > 0.f) {
                    Point at, centre;
                    at.x = format.x1 + texel[0] * width;
                    at.y = format.y1 + texel[1] * height;
                    centre.x = texels.x1 + i + 0.5;
                    centre.y = texels.y1 + j + 0.5;
                    seeds.add(at, centre);
                }
            }
        }
        if (!seeds.fillHoles(aborted)) {
            return eStatusAborted;
        }

        const OverlayPointMap::PointFn forward = [&](const Point& in, Point* result) -> OverlayPointMap::Result {
            const double fx = in.x - texels.x1 - 0.5;
            const double fy = in.y - texels.y1 - 0.5;
            if (!(fx >= -0.5) || !(fy >= -0.5) || !(fx <= columns - 0.5) || !(fy <= rows - 0.5)) {
                return OverlayPointMap::eUnmappable;
            }
            const double cellX = std::floor(fx);
            const double cellY = std::floor(fy);
            const double tx = fx - cellX;
            const double ty = fy - cellY;
            double sumX = 0., sumY = 0., sumWeights = 0.;
            for (int dj = 0; dj < 2; ++dj) {
                const int j = (int)cellY + dj;
                if ((j < 0) || (j >= rows)) {
                    continue;
                }
                const float* row = from.getRow(j);
                for (int di = 0; di < 2; ++di) {
                    const int i = (int)cellX + di;
                    if ((i < 0) || (i >= columns)) {
                        continue;
                    }
                    const float* texel = row + 4 * (std::size_t)i;
                    const double weight = (di ? tx : 1. - tx) * (dj ? ty : 1. - ty);
                    if (!(texel[3] > 0.f) || !(weight > 0.)) {
                        continue;
                    }
                    sumX += weight * texel[0];
                    sumY += weight * texel[1];
                    sumWeights += weight;
                }
            }
            if (!(sumWeights > 0.)) {
                return OverlayPointMap::eUnmappable;
            }
            result->x = format.x1 + sumX / sumWeights * width;
            result->y = format.y1 + sumY / sumWeights * height;

            return OverlayPointMap::eMapped;
        };

        OverlayPointMap::InvertOptions options;
        options.tolerance = kInverseTolerancePixels;
        const std::size_t outColumns = (std::size_t)out.width();
        const std::size_t count = outColumns * (std::size_t)out.height();
        std::size_t positions = 0;
        std::mutex positionsMutex;
        for (std::size_t band = 0; band < count; band += kInvertedTexelsPerBand) {
            if (aborted && aborted()) {
                return eStatusAborted;
            }
            // This thread holds the map's loading mark: were TBB to let it steal a task that loads the
            // same map while it waits here, that task would wait on this very thread.
            tbb::this_task_arena::isolate([&]() {
                tbb::parallel_for(tbb::blocked_range<std::size_t>(band, std::min(count, band + kInvertedTexelsPerBand)), [&](const tbb::blocked_range<std::size_t>& range) {
                    std::size_t found = 0;
                    for (std::size_t index = range.begin(); index < range.end(); ++index) {
                        const int j = (int)(index / outColumns);
                        const int i = (int)(index % outColumns);
                        float* texel = buffer->getRow(j) + 4 * (std::size_t)i;
                        Point target;
                        target.x = out.x1 + i + 0.5;
                        target.y = out.y1 + j + 0.5;
                        Point seed = target;
                        (void)seeds.lookup(target, &seed);
                        Point solution;
                        if ((OverlayPointMap::invertNumerically(forward, target, seed, &solution, options) != OverlayPointMap::eMapped)
                            || !std::isfinite(solution.x) || !std::isfinite(solution.y)) {
                            setBlank(texel);
                            continue;
                        }
                        texel[0] = (float)((solution.x - format.x1) / width);
                        texel[1] = (float)((solution.y - format.y1) / height);
                        texel[2] = 0.f;
                        texel[3] = 1.f;
                        ++found;
                    }
                    std::lock_guard<std::mutex> lock(positionsMutex);
                    positions += found;
                });
            });
        }
        if (positions == 0) {
            *error = "The lens map " + path + " could not be inverted anywhere.";

            return eStatusFailed;
        }
        if (!extendPositions(aborted, buffer.get())) {
            return eStatusAborted;
        }
        std::shared_ptr<Map> inverted = std::make_shared<Map>();
        inverted->buffer = buffer;
        inverted->window = window;
        inverted->inverted = true;
        *map = inverted;

        return eStatusLoaded;
    } // invert

    bool
    keyOf(const Request& request,
          Direction direction,
          std::string* key)
    {
        const std::string& path = authoredPath(request, direction);
        if (!path.empty()) {
            *key = sourceKey(request, path);

            return true;
        }
        const std::string& other = authoredPath(request, opposite(direction));
        if (!other.empty()) {
            *key = "inverse|" + sourceKey(request, other);

            return true;
        }

        return false;
    }
} // namespace

Request
makeRequest(const SceneLens::LensSample& sample,
            double frame,
            const LiveTextureSourceList& liveTextures)
{
    Request request;

    request.undistortMap = sample.undistortMap;
    request.redistortMap = sample.redistortMap;
    request.mapType = (sample.mapType == SceneLens::eMapTypeIDistort) ? eMapTypeIDistort : eMapTypeSTMap;
    request.idistortScale = sample.idistortScale;
    request.pixelAspectRatio = sample.pixelAspectRatio;
    request.frame = frame;
    request.liveTextures = liveTextures;

    return request;
}

Status
load(const Request& request,
     Direction direction,
     const std::function<bool()>& aborted,
     MapConstPtr* map,
     std::string* error)
{
    error->clear();
    std::string key;
    if (!keyOf(request, direction, &key)) {
        *error = "The lens has no map.";

        return eStatusFailed;
    }
    const std::string& path = authoredPath(request, direction);
    if (!path.empty()) {
        const Producer readMap = [&](MapConstPtr* loaded, std::string* failure) {
            return readAuthored(request, path, aborted, loaded, failure);
        };

        return obtain(key, readMap, aborted, map, error);
    }
    const std::string& other = authoredPath(request, opposite(direction));
    const Producer solve = [&](MapConstPtr* inverted, std::string* failure) {
        MapConstPtr source;
        const Status status = load(request, opposite(direction), aborted, &source, failure);
        if (status != eStatusLoaded) {
            return status;
        }

        return invert(*source, other, aborted, inverted, failure);
    };

    return obtain(key, solve, aborted, map, error);
}

MapConstPtr
findLoaded(const Request& request,
           Direction direction)
{
    std::string key;
    if (!keyOf(request, direction, &key)) {
        return MapConstPtr();
    }
    Cache& cache = getCache();
    std::lock_guard<std::mutex> lock(cache.mutex);

    return cache.findLocked(key);
}

OverlayPointMap::Result
loadForOverlay(const EffectInstancePtr& owner,
               const std::vector<std::pair<Request, Direction>>& maps,
               std::vector<MapConstPtr>* loaded)
{
    typedef std::vector<MapConstPtr> Maps;

    loaded->clear();
    std::string key;
    for (const std::pair<Request, Direction>& map : maps) {
        key += getLoadKey(map.first) + ((map.second == eDirectionUndistort) ? "|undistort;" : "|redistort;");
    }
    const OverlayMapFetch::Work work = [maps](const std::function<bool()>& aborted) -> std::shared_ptr<const void> {
        const std::shared_ptr<Maps> all = std::make_shared<Maps>();
        for (const std::pair<Request, Direction>& map : maps) {
            MapConstPtr one;
            std::string error;
            if (load(map.first, map.second, aborted, &one, &error) != eStatusLoaded) {
                return std::shared_ptr<const void>();
            }
            all->push_back(one);
        }

        return all;
    };
    std::shared_ptr<const void> held;
    const OverlayPointMap::Result result = OverlayMapFetch::load(owner, 0, key, work, &held);
    if (result == OverlayPointMap::eMapped) {
        const std::shared_ptr<const Maps> all = std::static_pointer_cast<const Maps>(held);
        for (const MapConstPtr& map : *all) {
            // Shares the ownership of all of them, which the fetch finds again while one is held.
            loaded->push_back(MapConstPtr(all, map.get()));
        }
    }

    return result;
}

LensModels::Frame
getFormatFrame(const Request& request,
               const LiveTextureWindow& window,
               const LensModels::Frame& aperture)
{
    const double tolerance = 1e-3;
    const double par = (request.pixelAspectRatio != 1.) ? request.pixelAspectRatio : window.pixelAspectRatio;
    const double width = (aperture.x2 - aperture.x1) * aperture.par;
    const double height = aperture.y2 - aperture.y1;

    if (window.format.isNull() || !(par > 0.) || !(width > 0.) || !(height > 0.)) {
        return aperture;
    }
    const double fitted = width * window.format.height() / (window.format.width() * par);
    if (std::abs(height / fitted - 1.) <= tolerance) {
        return aperture;
    }
    const double centre = 0.5 * (aperture.y1 + aperture.y2);
    LensModels::Frame frame = aperture;
    frame.y1 = centre - 0.5 * fitted;
    frame.y2 = centre + 0.5 * fitted;

    return frame;
}

std::string
getLoadKey(const Request& request)
{
    std::string key;
    bool live = false;

    for (const std::string* path : { &request.undistortMap, &request.redistortMap }) {
        // The length keeps the two directions apart whatever a path contains.
        const std::string source = path->empty() ? std::string() : sourceKey(request, *path);
        key += std::to_string(source.size()) + ":" + source;
        live = live || isLiveUri(*path);
    }

    return live ? (key + "|" + bitsOf(request.frame)) : key;
}

bool
isLiveUri(const std::string& path)
{
    static const std::string scheme(kLiveTextureScheme "://");

    return path.compare(0, scheme.size(), scheme) == 0;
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

bool
isSameLens(const Request& a,
           const Request& b)
{
    return (a.undistortMap == b.undistortMap) && (a.redistortMap == b.redistortMap) && (a.mapType == b.mapType)
        && (a.idistortScale == b.idistortScale) && (a.pixelAspectRatio == b.pixelAspectRatio);
}

bool
extendPositions(const std::function<bool()>& aborted,
                LiveTextureBuffer* buffer)
{
    const int columns = buffer->getWidth();
    const int rows = buffer->getHeight();
    const auto texelAt = [&](std::size_t index) {
        return buffer->getRow((int)(index / (std::size_t)columns)) + 4 * (index % (std::size_t)columns);
    };
    const auto isKnown = [&](int i, int j) {
        if ((i < 0) || (j < 0) || (i >= columns) || (j >= rows)) {
            return false;
        }
        const float* texel = buffer->getRow(j) + 4 * (std::size_t)i;

        return std::isfinite(texel[0]) && std::isfinite(texel[1]);
    };
    const int offsets[8][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 }, { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 } };
    const std::size_t count = (std::size_t)columns * (std::size_t)rows;

    std::vector<std::size_t> ring;
    bool hasBlanks = false;
    for (std::size_t index = 0; index < count; ++index) {
        if ((index % kTexelsPerBand == 0) && aborted && aborted()) {
            return false;
        }
        const int i = (int)(index % (std::size_t)columns);
        const int j = (int)(index / (std::size_t)columns);
        if (isKnown(i, j)) {
            continue;
        }
        hasBlanks = true;
        if (std::any_of(std::begin(offsets), std::end(offsets), [&](const int* offset) { return isKnown(i + offset[0], j + offset[1]); })) {
            ring.push_back(index);
        }
    }
    if (hasBlanks && ring.empty()) {
        for (std::size_t index = 0; index < count; ++index) {
            std::fill_n(texelAt(index), 4, 0.f);
        }

        return true;
    }

    std::size_t visited = 0;
    while (!ring.empty()) {
        // Computed for the whole ring before any is stored, so the order of the texels is of no
        // consequence.
        std::vector<float> values;
        values.reserve(2 * ring.size());
        for (std::size_t index : ring) {
            if ((visited++ % kTexelsPerBand == 0) && aborted && aborted()) {
                return false;
            }
            const int i = (int)(index % (std::size_t)columns);
            const int j = (int)(index / (std::size_t)columns);
            double led[2] = { 0., 0. };
            double nearest[2] = { 0., 0. };
            int numLed = 0;
            int numNearest = 0;
            for (const int* offset : offsets) {
                if (!isKnown(i + offset[0], j + offset[1])) {
                    continue;
                }
                const float* near = buffer->getRow(j + offset[1]) + 4 * (std::size_t)(i + offset[0]);
                nearest[0] += near[0];
                nearest[1] += near[1];
                ++numNearest;
                if (isKnown(i + 2 * offset[0], j + 2 * offset[1])) {
                    const float* far = buffer->getRow(j + 2 * offset[1]) + 4 * (std::size_t)(i + 2 * offset[0]);
                    led[0] += 2. * near[0] - far[0];
                    led[1] += 2. * near[1] - far[1];
                    ++numLed;
                }
            }
            for (int k = 0; k < 2; ++k) {
                float value = (float)((numLed > 0) ? led[k] / numLed : nearest[k] / numNearest);
                if (!std::isfinite(value)) {
                    value = (float)(nearest[k] / numNearest);
                }
                values.push_back(std::isfinite(value) ? value : 0.f);
            }
        }
        for (std::size_t k = 0; k < ring.size(); ++k) {
            float* texel = texelAt(ring[k]);
            texel[0] = values[2 * k];
            texel[1] = values[2 * k + 1];
            texel[2] = texel[3] = 0.f;
        }
        std::vector<std::size_t> next;
        for (std::size_t index : ring) {
            const int i = (int)(index % (std::size_t)columns);
            const int j = (int)(index / (std::size_t)columns);
            for (const int* offset : offsets) {
                const int ni = i + offset[0];
                const int nj = j + offset[1];
                if ((ni < 0) || (nj < 0) || (ni >= columns) || (nj >= rows) || isKnown(ni, nj)) {
                    continue;
                }
                float* texel = buffer->getRow(nj) + 4 * (std::size_t)ni;
                // Blue marks a blank texel that is in the next ring already.
                if (texel[2] == 0.f) {
                    texel[2] = 1.f;
                    next.push_back((std::size_t)nj * columns + ni);
                }
            }
        }
        ring.swap(next);
    }

    return true;
} // extendPositions

std::uint64_t
getCacheGeneration()
{
    return getCache().generation.load();
}

void
clearCache()
{
    Cache& cache = getCache();
    std::lock_guard<std::mutex> lock(cache.mutex);

    cache.maps.clear();
    cache.order.clear();
    cache.bytes = 0;
    ++cache.generation;
}
} // namespace SceneLensMaps

NATRON_NAMESPACE_EXIT
