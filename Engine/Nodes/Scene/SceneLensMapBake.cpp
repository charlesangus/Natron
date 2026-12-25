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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include "Engine/ContentHasher.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Nodes/Scene/SceneLens.h"

NATRON_NAMESPACE_ENTER

namespace SceneLensMapBake {
namespace {
    // Texels baked between two checks of the abort flag, which only the calling thread may read:
    // counted in texels rather than rows, as a map's width has no bound.
    const std::size_t kTexelsPerBand = std::size_t(1) << 16;

    void
    appendAffine(const LensModels::Affine& a,
                 ContentHasher* hasher)
    {
        for (double value : { a.m00, a.m01, a.m10, a.m11, a.tx, a.ty }) {
            hasher->appendDouble(value);
        }
    }

    // A live URI names its image by content, so neither the frame nor the sources are needed.
    U64
    hashMaps(const SceneLensMaps::Request& maps)
    {
        ContentHasher hasher;

        hasher.appendString("lensMaps");
        for (const std::string* path : { &maps.undistortMap, &maps.redistortMap }) {
            hasher.appendString(*path);
            hasher.appendU64((path->empty() || SceneLensMaps::isLiveUri(*path)) ? 0 : FileStampRegistry::instance().stamp(*path));
        }
        hasher.appendI64((std::int64_t)maps.mapType);
        hasher.appendDouble(maps.idistortScale);

        return hasher.finalize();
    }

    // A texel for SceneLensMaps::extendPositions() to fill.
    void
    setBlank(float* texel)
    {
        texel[0] = texel[1] = std::numeric_limits<float>::quiet_NaN();
        texel[2] = texel[3] = 0.f;
    }

    struct LoadOutcome {
        bool loaded = false;
        LiveTextureWindow window;
        std::string error;
        std::chrono::steady_clock::time_point failedAt;
    };

    // Kept apart from the texels, which SceneLensMaps may evict: a caller that cannot wait for a
    // load must still learn the window of a map loaded once. An entry is a few numbers.
    std::mutex gOutcomesMutex;
    std::map<U64, LoadOutcome> gOutcomes;
    std::atomic<U64> gForgottenFailures(0);

    // A load may fail for a passing reason the file's stamp does not show, such as its permissions.
    // Playback evaluates a new scene per frame, which must not read the file at every one.
    std::atomic<long long> gFailureLifetimeMs(5000);

    // A live map fails for want of a source in one scene only, so that must not hold in another.
    U64
    outcomeKey(const SceneLensMaps::Request& maps,
               U64 mapsHash)
    {
        ContentHasher hasher;

        hasher.appendU64(mapsHash);
        hasher.appendU64(SceneLensMaps::getCacheGeneration());
        for (const std::string* path : { &maps.undistortMap, &maps.redistortMap }) {
            hasher.appendBool(SceneLensMaps::isLiveUri(*path) && std::any_of(maps.liveTextures.begin(), maps.liveTextures.end(), [&](const LiveTextureSource& source) { return source.getUri(maps.frame) == *path; }));
        }

        return hasher.finalize();
    }

    void
    setOutcome(U64 key,
               const LoadOutcome& outcome)
    {
        std::lock_guard<std::mutex> lock(gOutcomesMutex);

        gOutcomes[key] = outcome;
        gOutcomes[key].failedAt = std::chrono::steady_clock::now();
    }

    // The scene that asked for maps reads their failures once all are loaded, however long that took.
    void
    renewFailures(const std::vector<SceneLensMaps::Request>& maps)
    {
        for (const SceneLensMaps::Request& each : maps) {
            const U64 key = outcomeKey(each, hashMaps(each));
            std::lock_guard<std::mutex> lock(gOutcomesMutex);
            const std::map<U64, LoadOutcome>::iterator found = gOutcomes.find(key);
            if ((found != gOutcomes.end()) && !found->second.loaded) {
                found->second.failedAt = std::chrono::steady_clock::now();
            }
        }
    }

    // window and a texel around it, or window where pixel coordinates end.
    RectI
    grownByATexel(const RectI& window)
    {
        const int low = std::numeric_limits<int>::min();
        const int high = std::numeric_limits<int>::max();
        const bool fits = (window.x1 > low) && (window.y1 > low) && (window.x2 < high) && (window.y2 < high)
            && ((std::int64_t)window.x2 - window.x1 <= (std::int64_t)high - 2) && ((std::int64_t)window.y2 - window.y1 <= (std::int64_t)high - 2);

        return fits ? RectI(window.x1 - 1, window.y1 - 1, window.x2 + 1, window.y2 + 1) : window;
    }

    /*
     * The window map is baked over. Renderers read a baked map as black past its texels, so one with
     * positions at its very edge gets a texel around it, which carries them on with alpha 0.
     */
    LiveTextureWindow
    getBakedWindow(const SceneLensMaps::Map& map)
    {
        const int columns = map.buffer->getWidth();
        const int rows = map.buffer->getHeight();
        LiveTextureWindow window = map.window;
        const auto hasPosition = [&](int i, int j) { return map.buffer->getRow(j)[4 * (std::size_t)i + 3] > 0.f; };
        bool atEdge = false;
        for (int i = 0; (i < columns) && !atEdge; ++i) {
            atEdge = hasPosition(i, 0) || hasPosition(i, rows - 1);
        }
        for (int j = 0; (j < rows) && !atEdge; ++j) {
            atEdge = hasPosition(0, j) || hasPosition(columns - 1, j);
        }
        if (atEdge) {
            window.window = grownByATexel(window.window);
        }

        return window;
    }

    bool
    fillMapRequest(const SceneLensMaps::Request& maps,
                   U64 mapsHash,
                   const LiveTextureWindow& window,
                   const LensModels::Frame& aperture,
                   const LensModels::Frame& plate,
                   Request* request,
                   std::string* error)
    {
        const LensModels::Frame lens = SceneLensMaps::getFormatFrame(maps, window, aperture);
        const double width = plate.x2 - plate.x1;
        const double height = plate.y2 - plate.y1;
        if (!(width > 0.) || !(height > 0.) || !(lens.x2 > lens.x1) || !(lens.y2 > lens.y1)) {
            *error = "The plate's format is not valid.";

            return false;
        }
        request->frame = plate;
        request->fromMaps = true;
        request->maps = maps;
        request->mapsHash = mapsHash;
        request->window = window;
        request->regionX = (lens.x1 - plate.x1) / width;
        request->regionY = (lens.y1 - plate.y1) / height;
        request->regionWidth = (lens.x2 - lens.x1) / width;
        request->regionHeight = (lens.y2 - lens.y1) / height;

        return true;
    }

    LiveTextureBufferConstPtr
    bakeFromMaps(const Request& request,
                 const std::function<bool()>& aborted,
                 std::string* error)
    {
        SceneLensMaps::MapConstPtr map;
        const SceneLensMaps::Status status = SceneLensMaps::load(request.maps, SceneLensMaps::eDirectionUndistort, aborted, &map, error);
        if (status != SceneLensMaps::eStatusLoaded) {
            if (status == SceneLensMaps::eStatusAborted) {
                error->clear();
            }

            return LiveTextureBufferConstPtr();
        }
        // The request may be older than a reload of the file.
        if ((hashMaps(request.maps) != request.mapsHash) || !(getBakedWindow(*map).window == request.window.window) || !(map->window.format == request.window.format)) {
            *error = "The lens's map changed while it was being used.";

            return LiveTextureBufferConstPtr();
        }
        const RectI& window = request.window.window;
        const std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(window.width(), window.height());
        if (!buffer) {
            *error = "The lens map of " + std::to_string(window.width()) + " by " + std::to_string(window.height()) + " pixels does not fit in memory.";

            return LiveTextureBufferConstPtr();
        }
        const int mapColumns = map->buffer->getWidth();
        const int mapRows = map->buffer->getHeight();
        const int offsetX = window.x1 - map->window.window.x1;
        const int offsetY = window.y1 - map->window.window.y1;
        const std::size_t columns = (std::size_t)window.width();
        const std::size_t texels = columns * (std::size_t)window.height();
        for (std::size_t band = 0; band < texels; band += kTexelsPerBand) {
            if (aborted && aborted()) {
                return LiveTextureBufferConstPtr();
            }
            tbb::parallel_for(tbb::blocked_range<std::size_t>(band, std::min(texels, band + kTexelsPerBand)), [&](const tbb::blocked_range<std::size_t>& range) {
                for (std::size_t index = range.begin(); index < range.end(); ++index) {
                    const int j = (int)(index / columns);
                    const int i = (int)(index % columns);
                    const int mapI = i + offsetX;
                    const int mapJ = j + offsetY;
                    float* texel = buffer->getRow(j) + 4 * (std::size_t)i;
                    if ((mapI < 0) || (mapJ < 0) || (mapI >= mapColumns) || (mapJ >= mapRows)) {
                        setBlank(texel);
                        continue;
                    }
                    const float* in = map->buffer->getRow(mapJ) + 4 * (std::size_t)mapI;
                    const double u = request.regionX + in[0] * request.regionWidth;
                    const double v = request.regionY + in[1] * request.regionHeight;
                    if (!std::isfinite(u) || !std::isfinite(v)) {
                        setBlank(texel);
                        continue;
                    }
                    // Maps written as bake() writes a model's have alpha 0 off the plate with the
                    // position still in red and green. Zeroing it would bend the positions that
                    // linear filtering reads along the plate's edge.
                    texel[0] = (float)u;
                    texel[1] = (float)v;
                    texel[2] = 0.f;
                    texel[3] = ((in[3] > 0.f) && request.coverage.contains(u, v)) ? 1.f : 0.f;
                }
            });
        }
        if (!SceneLensMaps::extendPositions(aborted, buffer.get())) {
            return LiveTextureBufferConstPtr();
        }

        return buffer;
    }
} // namespace

void
Request::getUvTransform(double scale[2],
                        double translation[2]) const
{
    window.getUvTransform(scale, translation);
    translation[0] -= scale[0] * regionX / regionWidth;
    translation[1] -= scale[1] * regionY / regionHeight;
    scale[0] /= regionWidth;
    scale[1] /= regionHeight;
}

void
Coverage::unite(const Coverage& other)
{
    x1 = std::min(x1, other.x1);
    y1 = std::min(y1, other.y1);
    x2 = std::max(x2, other.x2);
    y2 = std::max(y2, other.y2);
}

Coverage
makeCoverage(bool crop,
             const double plateScale[2],
             const double plateTranslation[2])
{
    Coverage coverage;
    if (crop || !(plateScale[0] > 0.) || !(plateScale[1] > 0.) || !std::isfinite(plateTranslation[0]) || !std::isfinite(plateTranslation[1])) {
        return coverage;
    }
    const Coverage window = { -plateTranslation[0] / plateScale[0], -plateTranslation[1] / plateScale[1], (1. - plateTranslation[0]) / plateScale[0], (1. - plateTranslation[1]) / plateScale[1] };
    if (!std::isfinite(window.x1) || !std::isfinite(window.y1) || !std::isfinite(window.x2) || !std::isfinite(window.y2)) {
        return coverage;
    }
    coverage.unite(window);

    return coverage;
}

bool
makeRequest(const LensModels::Model& model,
            const RectI& format,
            double pixelAspectRatio,
            Request* request,
            std::string* error)
{
    return makeRequest(model, format, pixelAspectRatio, Coverage(), request, error);
}

bool
makeRequest(const LensModels::Model& model,
            const RectI& format,
            double pixelAspectRatio,
            const Coverage& coverage,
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
    if (coverage != Coverage()) {
        const double width = frame.x2 - frame.x1;
        const double height = frame.y2 - frame.y1;
        const LensModels::Frame covered = { frame.x1 + coverage.x1 * width, frame.y1 + coverage.y1 * height, frame.x1 + coverage.x2 * width, frame.y1 + coverage.y2 * height, pixelAspectRatio };
        SceneLens::Bounds coveredBounds;
        std::string coveredError;
        // Far past the format it is fitted to, a strong lens may have no inverse: the covered
        // region itself then bounds the window.
        if (!SceneLens::undistortedBounds(model, covered, &coveredBounds, &coveredError)) {
            coveredBounds = { covered.x1, covered.y1, covered.x2, covered.y2 };
        }
        bounds.x1 = std::min({ bounds.x1, coveredBounds.x1, covered.x1 });
        bounds.y1 = std::min({ bounds.y1, coveredBounds.y1, covered.y1 });
        bounds.x2 = std::max({ bounds.x2, coveredBounds.x2, covered.x2 });
        bounds.y2 = std::max({ bounds.y2, coveredBounds.y2, covered.y2 });
    }
    RectI window;
    if (!SceneLensMaps::toPixel(std::floor(std::min(bounds.x1, frame.x1)), &window.x1) || !SceneLensMaps::toPixel(std::floor(std::min(bounds.y1, frame.y1)), &window.y1)
        || !SceneLensMaps::toPixel(std::ceil(std::max(bounds.x2, frame.x2)), &window.x2) || !SceneLensMaps::toPixel(std::ceil(std::max(bounds.y2, frame.y2)), &window.y2)) {
        *error = "The lens's undistorted bounds lie beyond the pixel coordinates a map can hold.";

        return false;
    }
    if (((std::int64_t)window.x2 - window.x1 > std::numeric_limits<int>::max()) || ((std::int64_t)window.y2 - window.y1 > std::numeric_limits<int>::max())) {
        *error = "The lens's undistorted bounds are wider or taller than a map can hold.";

        return false;
    }
    request->model = model;
    request->frame = frame;
    request->coverage = coverage;
    request->window.format = format;
    request->window.pixelAspectRatio = pixelAspectRatio;
    // Renderers read a baked map as black past its texels, which must not reach the plate's edge.
    request->window.window = grownByATexel(window);

    return true;
}

SceneLensMaps::Status
makeMapRequest(const SceneLensMaps::Request& maps,
               const LensModels::Frame& aperture,
               const LensModels::Frame& plate,
               const std::function<bool()>& aborted,
               Request* request,
               std::string* error)
{
    const U64 mapsHash = hashMaps(maps);
    SceneLensMaps::MapConstPtr map;
    const SceneLensMaps::Status status = SceneLensMaps::load(maps, SceneLensMaps::eDirectionUndistort, aborted, &map, error);
    if (status == SceneLensMaps::eStatusAborted) {
        return status;
    }
    LoadOutcome outcome;
    outcome.loaded = status == SceneLensMaps::eStatusLoaded;
    if (outcome.loaded) {
        outcome.window = getBakedWindow(*map);
    } else {
        outcome.error = *error;
    }
    setOutcome(outcomeKey(maps, mapsHash), outcome);
    if (outcome.loaded && !fillMapRequest(maps, mapsHash, outcome.window, aperture, plate, request, error)) {
        return SceneLensMaps::eStatusFailed;
    }

    return status;
}

MapLookup
findMapRequest(const SceneLensMaps::Request& maps,
               const LensModels::Frame& aperture,
               const LensModels::Frame& plate,
               Request* request,
               std::string* error)
{
    const U64 mapsHash = hashMaps(maps);
    LoadOutcome outcome;
    {
        std::lock_guard<std::mutex> lock(gOutcomesMutex);
        const std::map<U64, LoadOutcome>::const_iterator found = gOutcomes.find(outcomeKey(maps, mapsHash));
        if (found == gOutcomes.end()) {
            return eMapLookupNotLoaded;
        }
        outcome = found->second;
    }
    if (!outcome.loaded) {
        // A load may fail for want of memory and a later one, by another node, succeed.
        const SceneLensMaps::MapConstPtr map = SceneLensMaps::findLoaded(maps, SceneLensMaps::eDirectionUndistort);
        if (map) {
            outcome.loaded = true;
            outcome.window = getBakedWindow(*map);
        }
    }
    if (!outcome.loaded) {
        if (std::chrono::steady_clock::now() - outcome.failedAt >= std::chrono::milliseconds(gFailureLifetimeMs.load())) {
            return eMapLookupNotLoaded;
        }
        *error = outcome.error;

        return eMapLookupFailed;
    }

    return fillMapRequest(maps, mapsHash, outcome.window, aperture, plate, request, error) ? eMapLookupLoaded : eMapLookupFailed;
}

bool
loadMaps(const std::vector<SceneLensMaps::Request>& maps,
         const std::function<bool()>& aborted)
{
    const LensModels::Frame unit = { 0., 0., 1., 1., 1. };
    for (const SceneLensMaps::Request& each : maps) {
        Request request;
        std::string error;
        if (makeMapRequest(each, unit, unit, aborted, &request, &error) == SceneLensMaps::eStatusAborted) {
            return false;
        }
    }
    renewFailures(maps);

    return true;
}

bool
loadMapsNearestLast(std::vector<SceneLensMaps::Request> maps,
                    double frame,
                    const std::function<bool()>& aborted,
                    const std::function<bool()>& interrupted)
{
    std::stable_sort(maps.begin(), maps.end(), [frame](const SceneLensMaps::Request& a, const SceneLensMaps::Request& b) {
        return std::abs(a.frame - frame) > std::abs(b.frame - frame);
    });
    for (std::size_t i = 0; i < maps.size(); ++i) {
        if ((i > 0) && interrupted && interrupted()) {
            return false;
        }
        if (!loadMaps(std::vector<SceneLensMaps::Request>(1, maps[i]), aborted)) {
            return false;
        }
    }
    renewFailures(maps);

    return true;
}

void
forgetFailures()
{
    std::lock_guard<std::mutex> lock(gOutcomesMutex);
    bool any = false;

    for (std::map<U64, LoadOutcome>::iterator it = gOutcomes.begin(); it != gOutcomes.end();) {
        if (it->second.loaded) {
            ++it;
        } else {
            it = gOutcomes.erase(it);
            any = true;
        }
    }
    if (any) {
        ++gForgottenFailures;
    }
}

U64
getForgottenFailures()
{
    return gForgottenFailures.load();
}

std::chrono::milliseconds
getFailureLifetime()
{
    return std::chrono::milliseconds(gFailureLifetimeMs.load());
}

void
setFailureLifetimeForTesting(std::chrono::milliseconds lifetime)
{
    gFailureLifetimeMs = lifetime.count();
}

U64
getHash(const Request& request)
{
    if (request.fromMaps) {
        ContentHasher mapHasher;
        mapHasher.appendU64(request.mapsHash);
        for (double value : { request.regionX, request.regionY, request.regionWidth, request.regionHeight, request.coverage.x1, request.coverage.y1, request.coverage.x2, request.coverage.y2 }) {
            mapHasher.appendDouble(value);
        }
        for (const RectI* rect : { &request.window.format, &request.window.window }) {
            for (int side : { rect->x1, rect->y1, rect->x2, rect->y2 }) {
                mapHasher.appendI64(side);
            }
        }

        return mapHasher.finalize();
    }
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
    for (double value : { request.frame.x1, request.frame.y1, request.frame.x2, request.frame.y2, request.frame.par, request.coverage.x1, request.coverage.y1, request.coverage.x2, request.coverage.y2 }) {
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
    if (request.fromMaps) {
        return bakeFromMaps(request, aborted, error);
    }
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
    const std::size_t columns = (std::size_t)window.width();
    const std::size_t texels = columns * (std::size_t)window.height();
    for (std::size_t band = 0; band < texels; band += kTexelsPerBand) {
        if (aborted && aborted()) {
            return LiveTextureBufferConstPtr();
        }
        tbb::parallel_for(tbb::blocked_range<std::size_t>(band, std::min(texels, band + kTexelsPerBand)), [&](const tbb::blocked_range<std::size_t>& range) {
            for (std::size_t index = range.begin(); index < range.end(); ++index) {
                const int j = (int)(index / columns);
                const int i = (int)(index % columns);
                float* texel = buffer->getRow(j) + 4 * (std::size_t)i;
                LensModels::Sample s;
                if (!model.map(LensModels::eDirectionDistort, window.x1 + i + 0.5, window.y1 + j + 0.5, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
                    setBlank(texel);
                    continue;
                }
                const double u = (s.x - format.x1) / width;
                const double v = (s.y - format.y1) / height;
                texel[0] = (float)u;
                texel[1] = (float)v;
                texel[2] = 0.f;
                texel[3] = request.coverage.contains(u, v) ? 1.f : 0.f;
            }
        });
    }
    if (!SceneLensMaps::extendPositions(aborted, buffer.get())) {
        return LiveTextureBufferConstPtr();
    }

    return buffer;
} // bake

bool
sampleMap(const SceneLensMaps::Map& map,
          double* u,
          double* v)
{
    const RectI& format = map.window.format;
    const RectI& window = map.window.window;
    if (!map.buffer || window.isNull() || format.isNull()) {
        return false;
    }
    // Texel i's centre is at i + 0.5 from the window's left.
    const double tx = format.x1 + *u * format.width() - window.x1 - 0.5;
    const double ty = format.y1 + *v * format.height() - window.y1 - 0.5;
    const int width = map.buffer->getWidth();
    const int height = map.buffer->getHeight();
    if (!std::isfinite(tx) || !std::isfinite(ty) || (tx < -0.5) || (ty < -0.5) || (tx > width - 0.5) || (ty > height - 0.5)) {
        return false;
    }
    const int x0 = (int)std::floor(tx);
    const int y0 = (int)std::floor(ty);
    const double fx = tx - x0;
    const double fy = ty - y0;
    double sampled[2] = { 0., 0. };
    double alpha = 0.;
    for (int dy = 0; dy < 2; ++dy) {
        const float* row = map.buffer->getRow(std::min(std::max(y0 + dy, 0), height - 1));
        for (int dx = 0; dx < 2; ++dx) {
            const float* texel = row + 4 * (std::size_t)std::min(std::max(x0 + dx, 0), width - 1);
            const double weight = (dx ? fx : 1. - fx) * (dy ? fy : 1. - fy);
            sampled[0] += weight * texel[0];
            sampled[1] += weight * texel[1];
            alpha += weight * texel[3];
        }
    }
    // The threshold the projection shaders test the filtered alpha against.
    if (!(alpha > 0.5) || !std::isfinite(sampled[0]) || !std::isfinite(sampled[1])) {
        return false;
    }
    *u = sampled[0];
    *v = sampled[1];

    return true;
}

LiveTextureSource
makeSource(const std::vector<double>& frames,
           const std::vector<Request>& requests)
{
    LiveTextureSource source;

    source.kind = LiveTextureSource::eKindLensMap;
    source.varying = !frames.empty();
    for (std::size_t i = 0; i < requests.size(); ++i) {
        LiveTextureLensMap map;
        map.frame = (i < frames.size()) ? frames[i] : 0.;
        map.request = std::make_shared<const Request>(requests[i]);
        source.lensMaps.push_back(map);
    }
    if (!source.lensMaps.empty()) {
        source.firstFrame = source.lensMaps.front().frame;
        source.lastFrame = source.lensMaps.back().frame;
    }

    return source;
}

} // namespace SceneLensMapBake

NATRON_NAMESPACE_EXIT
