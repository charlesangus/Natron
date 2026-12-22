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

#include "LayeredDocument.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstring>
#include <set>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <QChar>
#include <QList>
#include <QString>

#include <OpenImageIO/ustring.h>

NATRON_NAMESPACE_ENTER

namespace LayeredDocs {
namespace {
    const int kFlattenedTileSide = 64;

    bool
    fail(std::string* error,
         const std::string& message)
    {
        if (error) {
            *error = message;
        }

        return false;
    }

    std::string
    lowerCase(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });

        return s;
    }

    std::string
    joined(const std::vector<std::string>& parts,
           const char* separator)
    {
        std::string result;

        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (i > 0) {
                result += separator;
            }
            result += parts[i];
        }

        return result;
    }

    std::string
    sanitisedName(const std::string& name)
    {
        const QString decomposed = QString::fromUtf8(name.c_str(), (int)name.size()).normalized(QString::NormalizationForm_KD);
        std::string result;

        for (const uint codePoint : decomposed.toUcs4()) {
            if (QChar::category(codePoint) == QChar::Mark_NonSpacing) {
                continue;
            }
            if (codePoint < 0x80 && (std::isalnum((int)codePoint) || codePoint == '_')) {
                result += (char)codePoint;
            } else {
                result += '_';
            }
        }

        return result;
    }

    // Names LayerRegistry refuses or keeps for its own layers, and those OiioReadSupport takes for
    // the colour plane, in lower case.
    bool
    isReservedId(const std::string& id)
    {
        static const char* const reserved[] = {
            "rgba", "rgb", "alpha", "xy", "color", "none", "all", "a",
            "forward", "backward", "disparityl", "disparityr", "depth", "primid", "normal"
        };
        const std::string lower = lowerCase(id);

        return std::any_of(std::begin(reserved), std::end(reserved), [&lower](const char* name) { return lower == name; });
    }

    int
    typeRank(OIIO::TypeDesc type)
    {
        switch (type.basetype) {
        case OIIO::TypeDesc::UINT8:
            return 0;
        case OIIO::TypeDesc::UINT16:
            return 1;
        case OIIO::TypeDesc::HALF:
            return 2;
        default:
            return 3;
        }
    }

    bool
    intersect(int x,
              int y,
              int width,
              int height,
              int canvasWidth,
              int canvasHeight,
              int* wx,
              int* wy,
              int* ww,
              int* wh)
    {
        const long long x1 = std::max<long long>(x, 0);
        const long long y1 = std::max<long long>(y, 0);
        const long long x2 = std::min<long long>((long long)x + width, canvasWidth);
        const long long y2 = std::min<long long>((long long)y + height, canvasHeight);

        if (x2 <= x1 || y2 <= y1) {
            return false;
        }
        *wx = (int)x1;
        *wy = (int)y1;
        *ww = (int)(x2 - x1);
        *wh = (int)(y2 - y1);

        return true;
    }

    std::string
    pathOf(const Layer& layer)
    {
        std::vector<std::string> path = layer.groups;

        path.push_back(layer.name);

        return joined(path, "/");
    }

    std::atomic<std::uint64_t> g_decodedRows { 0 };

    void
    stringArrayAttribute(OIIO::ImageSpec* spec,
                         const std::string& name,
                         const std::vector<std::string>& values)
    {
        if (values.empty()) {
            return;
        }
        std::vector<OIIO::ustring> strings;
        for (const std::string& value : values) {
            strings.push_back(OIIO::ustring(value));
        }
        spec->attribute(name, OIIO::TypeDesc(OIIO::TypeDesc::STRING, (int)strings.size()), strings.data());
    }
} // anonymous namespace

void
countDecodedRows(std::uint64_t rows)
{
    g_decodedRows.fetch_add(rows, std::memory_order_relaxed);
}

std::uint64_t
decodedRows()
{
    return g_decodedRows.load(std::memory_order_relaxed);
}

std::vector<std::string>
sanitisedLayerIds(const std::vector<std::vector<std::string>>& paths)
{
    std::vector<std::string> ids;
    std::set<std::string> taken;

    for (const std::vector<std::string>& path : paths) {
        std::vector<std::string> parts;
        for (const std::string& name : path) {
            const std::string part = sanitisedName(name);
            if (!part.empty()) {
                parts.push_back(part);
            }
        }
        std::string base = joined(parts, "_");
        const std::size_t first = base.find_first_not_of('_');
        base = first == std::string::npos ? std::string() : base.substr(first, base.find_last_not_of('_') - first + 1);
        if (base.empty()) {
            base = "layer";
        }

        std::string id = base;
        for (int suffix = 2; taken.count(id) > 0 || isReservedId(id); ++suffix) {
            id = base + "_" + std::to_string(suffix);
        }
        taken.insert(id);
        ids.push_back(id);
    }

    return ids;
}

void
toRgba(const float* src,
       std::size_t count,
       const std::vector<std::string>& names,
       float* dst)
{
    int index[4] = { -1, -1, -1, -1 };
    int gray = -1;
    const std::size_t nChannels = names.size();

    for (std::size_t c = 0; c < nChannels; ++c) {
        const std::string name = lowerCase(names[c]);
        if (name.size() != 1) {
            continue;
        }
        const std::size_t slot = std::string("rgba").find(name[0]);
        if (slot != std::string::npos && index[slot] < 0) {
            index[slot] = (int)c;
        } else if ((name[0] == 'y' || name[0] == 'i') && gray < 0) {
            gray = (int)c;
        }
    }
    for (int k = 0; k < 3; ++k) {
        if (index[k] < 0) {
            index[k] = gray;
        }
    }
    for (std::size_t p = 0; p < count; ++p) {
        const float* in = src + p * nChannels;
        float* out = dst + p * 4;
        for (int k = 0; k < 4; ++k) {
            out[k] = index[k] >= 0 ? in[index[k]] : (k == 3 ? 1.f : 0.f);
        }
    }
}

bool
convertValues(OIIO::TypeDesc from,
              const void* src,
              OIIO::TypeDesc to,
              void* dst,
              std::size_t count)
{
    const std::size_t chunk = (std::size_t)INT_MAX / 8;
    const unsigned char* in = static_cast<const unsigned char*>(src);
    unsigned char* out = static_cast<unsigned char*>(dst);

    for (std::size_t done = 0; done < count; done += chunk) {
        const std::size_t n = std::min(chunk, count - done);
        if (!OIIO::convert_pixel_values(from, in + done * from.size(), to, out + done * to.size(), (int)n)) {
            return false;
        }
    }

    return true;
}

OIIO::TypeDesc
deeperType(OIIO::TypeDesc a,
           OIIO::TypeDesc b)
{
    static const OIIO::TypeDesc byRank[] = { OIIO::TypeDesc::UINT8, OIIO::TypeDesc::UINT16, OIIO::TypeDesc::HALF, OIIO::TypeDesc::FLOAT };

    return byRank[std::max(typeRank(a), typeRank(b))];
}

File::File(const std::string& path)
{
    _fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (_fd < 0) {
        return;
    }
    struct stat status;
    if (::fstat(_fd, &status) != 0 || !S_ISREG(status.st_mode)) {
        ::close(_fd);
        _fd = -1;

        return;
    }
    _size = (std::uint64_t)status.st_size;
}

File::~File()
{
    if (_fd >= 0) {
        ::close(_fd);
    }
}

bool
File::readAt(std::uint64_t offset,
             void* dst,
             std::size_t count) const
{
    if (_fd < 0 || offset > _size || count > _size - offset) {
        return false;
    }
    unsigned char* out = static_cast<unsigned char*>(dst);
    while (count > 0) {
        const ssize_t n = ::pread(_fd, out, count, (off_t)offset);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        out += n;
        offset += (std::uint64_t)n;
        count -= (std::size_t)n;
    }

    return true;
}

bool
LayeredDocument::finalise(std::string* error)
{
    if (width <= 0 || height <= 0) {
        return fail(error, "The document has an empty canvas");
    }

    std::vector<Layer> kept;
    std::vector<int> keptIndex(layers.size(), -1);
    for (std::size_t i = 0; i < layers.size(); ++i) {
        Layer& layer = layers[i];
        const bool inside = intersect(layer.plane.x, layer.plane.y, layer.plane.width, layer.plane.height, width, height, &layer.windowX, &layer.windowY, &layer.windowWidth, &layer.windowHeight);
        if (!layer.plane.decodable() || layer.plane.width <= 0 || layer.plane.height <= 0) {
            skipped.push_back(pathOf(layer) + " (empty)");
        } else if (!inside) {
            skipped.push_back(pathOf(layer) + " (outside the canvas)");
        } else {
            keptIndex[i] = (int)kept.size();
            kept.push_back(std::move(layer));
        }
    }
    layers = std::move(kept);

    // A dropped layer stays in the tree as a placeholder, so that the layer below it does not
    // become the base of its clipping run.
    const auto remap = [this, &keptIndex](std::vector<StackEntry>* stack) {
        for (StackEntry& entry : *stack) {
            const bool known = entry.index >= 0 && (entry.kind == StackEntry::Kind::Layer ? (std::size_t)entry.index < keptIndex.size() : (std::size_t)entry.index < groups.size());
            if (entry.kind == StackEntry::Kind::Layer && known && keptIndex[(std::size_t)entry.index] >= 0) {
                entry.index = keptIndex[(std::size_t)entry.index];
            } else if (entry.kind != StackEntry::Kind::Group || !known) {
                entry.kind = StackEntry::Kind::Placeholder;
                entry.index = -1;
            }
        }
    };
    remap(&root);
    for (LayerGroup& group : groups) {
        remap(&group.children);
    }

    std::vector<std::vector<std::string>> paths;
    for (const Layer& layer : layers) {
        std::vector<std::string> path = layer.groups;
        path.push_back(layer.name);
        paths.push_back(path);
    }
    const std::vector<std::string> ids = sanitisedLayerIds(paths);
    for (std::size_t i = 0; i < layers.size(); ++i) {
        layers[i].id = ids[i];
    }

    _flattened = !composite.decodable() || !intersect(composite.x, composite.y, composite.width, composite.height, width, height, &_compositeX, &_compositeY, &_compositeWidth, &_compositeHeight);
    if (_flattened) {
        OIIO::TypeDesc type = OIIO::TypeDesc::UINT8;
        for (const Layer& layer : layers) {
            type = deeperType(type, layer.plane.type);
        }
        composite = Plane();
        composite.width = width;
        composite.height = height;
        composite.channels = { "R", "G", "B", "A" };
        composite.type = type;
        composite.tileWidth = kFlattenedTileSide;
        composite.tileHeight = kFlattenedTileSide;
        _compositeX = 0;
        _compositeY = 0;
        _compositeWidth = width;
        _compositeHeight = height;
    }

    _caches.clear();
    for (int s = 0; s < subimageCount(); ++s) {
        _caches.push_back(std::make_unique<Cache>());
    }

    return true;
}

const Plane&
LayeredDocument::planeOf(int subimage) const
{
    return subimage == 0 ? composite : layers[(std::size_t)subimage - 1].plane;
}

void
LayeredDocument::windowOf(int subimage,
                          int* x,
                          int* y,
                          int* w,
                          int* h) const
{
    if (subimage == 0) {
        *x = _compositeX;
        *y = _compositeY;
        *w = _compositeWidth;
        *h = _compositeHeight;
    } else {
        const Layer& layer = layers[(std::size_t)subimage - 1];
        *x = layer.windowX;
        *y = layer.windowY;
        *w = layer.windowWidth;
        *h = layer.windowHeight;
    }
}

OIIO::ImageSpec
LayeredDocument::specOf(int subimage) const
{
    const Plane& plane = planeOf(subimage);
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    windowOf(subimage, &x, &y, &w, &h);
    OIIO::ImageSpec spec(w, h, (int)plane.channels.size(), plane.type);
    spec.x = x;
    spec.y = y;
    spec.full_x = 0;
    spec.full_y = 0;
    spec.full_width = width;
    spec.full_height = height;
    spec.channelnames = plane.channels;
    const bool flattenedComposite = subimage == 0 && _flattened;
    const bool alignedTiles = plane.tiled() && ((long long)x - plane.x) % plane.tileWidth == 0 && ((long long)y - plane.y) % plane.tileHeight == 0;
    if (flattenedComposite || alignedTiles) {
        spec.tile_width = plane.tileWidth;
        spec.tile_height = plane.tileHeight;
        spec.tile_depth = 1;
    }
    spec.alpha_channel = -1;
    for (std::size_t c = 0; c < plane.channels.size(); ++c) {
        if (plane.channels[c] == "A") {
            spec.alpha_channel = (int)c;
        }
    }
    if (!colorSpace.empty()) {
        spec.attribute("oiio:ColorSpace", colorSpace);
    }
    if (subimage > 0) {
        spec.attribute("oiio:subimagename", layers[(std::size_t)subimage - 1].id);
        spec.attribute(kLayeredColourLayerAttribute, 1);
    } else {
        describe(&spec);
    }
    spec.attribute("oiio:subimages", subimageCount());

    return spec;
}

bool
LayeredDocument::pixelsOf(int subimage,
                          const std::vector<unsigned char>** pixels,
                          std::string* error) const
{
    Cache& cache = *_caches[(std::size_t)subimage];
    std::lock_guard<std::mutex> lock(cache.mutex);

    if (!cache.loaded) {
        const Plane& plane = planeOf(subimage);
        std::vector<unsigned char> loaded;
        if (!plane.load(&loaded, error)) {
            return false;
        }
        const std::size_t expected = (std::size_t)plane.width * (std::size_t)plane.height * plane.channels.size() * plane.type.size();
        if (loaded.size() != expected) {
            return fail(error, "A layer decoded to " + std::to_string(loaded.size()) + " bytes instead of " + std::to_string(expected));
        }
        cache.pixels = std::move(loaded);
        cache.loaded = true;
        _cachedBytes += cache.pixels.size();
    }
    *pixels = &cache.pixels;

    return true;
}

bool
LayeredDocument::readRegion(int subimage,
                            int x1,
                            int y1,
                            int x2,
                            int y2,
                            void* dst,
                            std::string* error) const
{
    if (subimage < 0 || subimage >= subimageCount() || _caches.size() != (std::size_t)subimageCount()) {
        return fail(error, "No subimage " + std::to_string(subimage));
    }
    int wx = 0;
    int wy = 0;
    int ww = 0;
    int wh = 0;
    windowOf(subimage, &wx, &wy, &ww, &wh);
    if (x1 < wx || x2 > wx + ww || x2 < x1 || y1 < wy || y2 > wy + wh || y2 < y1) {
        return fail(error, "Region out of range");
    }
    if (x1 == x2 || y1 == y2) {
        return true;
    }
    if (subimage == 0 && _flattened) {
        return flatten(x1, y1, x2, y2, dst, error);
    }

    const Plane& plane = planeOf(subimage);
    if (plane.loadRegion) {
        Region region;
        region.x1 = (int)((long long)x1 - plane.x);
        region.y1 = (int)((long long)y1 - plane.y);
        region.x2 = (int)((long long)x2 - plane.x);
        region.y2 = (int)((long long)y2 - plane.y);

        return plane.loadRegion(region, static_cast<unsigned char*>(dst), error);
    }

    const std::vector<unsigned char>* pixels = nullptr;
    if (!pixelsOf(subimage, &pixels, error)) {
        return false;
    }
    const std::size_t pixelBytes = plane.channels.size() * plane.type.size();
    const std::size_t sourceRowBytes = (std::size_t)plane.width * pixelBytes;
    const std::size_t rowBytes = (std::size_t)(x2 - x1) * pixelBytes;
    const std::size_t column = (std::size_t)((long long)x1 - plane.x) * pixelBytes;
    unsigned char* out = static_cast<unsigned char*>(dst);
    for (int y = y1; y < y2; ++y) {
        std::memcpy(out + (std::size_t)(y - y1) * rowBytes, pixels->data() + (std::size_t)((long long)y - plane.y) * sourceRowBytes + column, rowBytes);
    }

    return true;
}

struct FlattenTile {
    int x1 = 0;
    int y1 = 0;
    int x2 = 0;
    int y2 = 0;
    // Premultiplied R, G, B, A floats, top row first.
    std::vector<float> rgba;

    FlattenTile() = default;

    FlattenTile(int left,
                int top,
                int right,
                int bottom)
        : x1(left)
        , y1(top)
        , x2(right)
        , y2(bottom)
        , rgba((std::size_t)std::max(right - left, 0) * (std::size_t)std::max(bottom - top, 0) * 4, 0.f)
    {
    }

    bool empty() const
    {
        return x2 <= x1 || y2 <= y1;
    }

    float* at(int x,
              int y)
    {
        return &rgba[((std::size_t)(y - y1) * (std::size_t)(x2 - x1) + (std::size_t)(x - x1)) * 4];
    }

    const float* at(int x,
                    int y) const
    {
        return &rgba[((std::size_t)(y - y1) * (std::size_t)(x2 - x1) + (std::size_t)(x - x1)) * 4];
    }
};

namespace {
    // Normal-over of `source` scaled by `opacity` onto `dst` where they overlap. With `keepAlpha`
    // the colour is weighted by the destination's alpha, which stays as it is, so that `source`
    // shows only where `dst` already has coverage.
    void
    blendOnto(const FlattenTile& source,
              double opacity,
              bool keepAlpha,
              FlattenTile* dst)
    {
        const float o = (float)std::clamp(opacity, 0., 1.);
        const int x1 = std::max(source.x1, dst->x1);
        const int y1 = std::max(source.y1, dst->y1);
        const int x2 = std::min(source.x2, dst->x2);
        const int y2 = std::min(source.y2, dst->y2);

        for (int y = y1; y < y2; ++y) {
            for (int x = x1; x < x2; ++x) {
                const float* s = source.at(x, y);
                float* d = dst->at(x, y);
                const float keep = 1.f - s[3] * o;
                if (keepAlpha) {
                    for (int k = 0; k < 3; ++k) {
                        d[k] = s[k] * o * d[3] + d[k] * keep;
                    }
                } else {
                    for (int k = 0; k < 4; ++k) {
                        d[k] = s[k] * o + d[k] * keep;
                    }
                }
            }
        }
    }

    // `dst` moved towards `target`, which covers the same pixels, by `amount`.
    void
    mix(const FlattenTile& target,
        double amount,
        FlattenTile* dst)
    {
        const float t = (float)std::clamp(amount, 0., 1.);

        for (std::size_t i = 0; i < dst->rgba.size(); ++i) {
            dst->rgba[i] += (target.rgba[i] - dst->rgba[i]) * t;
        }
    }

    int
    opacityU8(double opacity)
    {
        return (int)std::lround(std::clamp(opacity, 0., 1.) * 255.);
    }

    // Pass-through opacities combine in 8 bits with truncation, as the files' own compositor
    // does; a float product would differ from it by up to a step.
    int
    mergedOpacityU8(int opacity,
                    int parentOpacity)
    {
        return parentOpacity == 255 ? opacity : opacity * parentOpacity / 255;
    }

    bool
    clips(const StackEntry& entry)
    {
        return entry.kind != StackEntry::Kind::Group && entry.clipping;
    }
} // anonymous namespace

bool
LayeredDocument::layerPixels(std::size_t layer,
                             const FlattenTile& tile,
                             FlattenTile* pixels,
                             std::string* error) const
{
    const Layer& source = layers[layer];
    *pixels = FlattenTile(std::max(tile.x1, source.windowX), std::max(tile.y1, source.windowY), std::min(tile.x2, source.windowX + source.windowWidth), std::min(tile.y2, source.windowY + source.windowHeight));
    if (pixels->empty()) {
        return true;
    }
    const Plane& plane = source.plane;
    const std::size_t count = pixels->rgba.size() / 4;
    const std::size_t nChannels = plane.channels.size();
    std::vector<unsigned char> stored(count * nChannels * plane.type.size());
    if (!readRegion((int)layer + 1, pixels->x1, pixels->y1, pixels->x2, pixels->y2, stored.data(), error)) {
        return false;
    }
    std::vector<float> values(count * nChannels);
    if (!convertValues(plane.type, stored.data(), OIIO::TypeDesc::FLOAT, values.data(), values.size())) {
        return fail(error, "Could not convert the pixels of layer " + source.name);
    }
    toRgba(values.data(), count, plane.channels, pixels->rgba.data());

    return true;
}

bool
LayeredDocument::flattenSpliced(FlattenTile* tile,
                                std::string* error) const
{
    for (std::size_t i = 0; i < layers.size(); ++i) {
        const Layer& layer = layers[i];
        const double opacity = std::clamp(layer.opacity * layer.groupOpacity, 0., 1.);
        if (!layer.visible || !layer.groupVisible || opacity <= 0.) {
            continue;
        }
        FlattenTile pixels;
        if (!layerPixels(i, *tile, &pixels, error)) {
            return false;
        }
        blendOnto(pixels, opacity, false, tile);
    }

    return true;
}

bool
LayeredDocument::flattenWithBases(const std::vector<StackEntry>& children,
                                  int depth,
                                  FlattenTile* backdrop,
                                  std::string* error) const
{
    if (depth > (int)groups.size()) {
        return fail(error, "The layer groups contain one another");
    }
    for (std::size_t i = 0; i < children.size(); ++i) {
        const StackEntry& entry = children[i];
        if (clips(entry) || entry.kind == StackEntry::Kind::Placeholder) {
            continue;
        }
        std::size_t runEnd = i + 1;
        while (runEnd < children.size() && clips(children[runEnd])) {
            ++runEnd;
        }
        const bool hasRun = runEnd > i + 1;

        double opacity = 1.;
        FlattenTile source;
        if (entry.kind == StackEntry::Kind::Layer) {
            const Layer& layer = layers[(std::size_t)entry.index];
            opacity = layer.opacity;
            if (!layer.visible || opacity <= 0.) {
                continue;
            }
            if (!layerPixels((std::size_t)entry.index, *backdrop, &source, error)) {
                return false;
            }
        } else {
            const LayerGroup& group = groups[(std::size_t)entry.index];
            opacity = group.opacity;
            if (!group.visible || opacity <= 0.) {
                continue;
            }
            if (group.passThrough && !hasRun) {
                FlattenTile through = *backdrop;
                if (!flattenWithBases(group.children, depth + 1, &through, error)) {
                    return false;
                }
                mix(through, opacity, backdrop);
                continue;
            }
            source = FlattenTile(backdrop->x1, backdrop->y1, backdrop->x2, backdrop->y2);
            if (!flattenWithBases(group.children, depth + 1, &source, error)) {
                return false;
            }
        }

        for (std::size_t j = i + 1; j < runEnd && !source.empty(); ++j) {
            if (children[j].kind != StackEntry::Kind::Layer) {
                continue;
            }
            const Layer& clip = layers[(std::size_t)children[j].index];
            if (!clip.visible || clip.opacity <= 0.) {
                continue;
            }
            FlattenTile pixels;
            if (!layerPixels((std::size_t)children[j].index, source, &pixels, error)) {
                return false;
            }
            blendOnto(pixels, clip.opacity, true, &source);
        }
        blendOnto(source, opacity, false, backdrop);
    }

    return true;
}

bool
LayeredDocument::flattenInheritingAlpha(const std::vector<StackEntry>& children,
                                        int depth,
                                        int passOpacity,
                                        bool passLocked,
                                        FlattenTile* backdrop,
                                        std::string* error) const
{
    if (depth > (int)groups.size()) {
        return fail(error, "The layer groups contain one another");
    }
    for (const StackEntry& entry : children) {
        if (entry.kind == StackEntry::Kind::Layer) {
            const Layer& layer = layers[(std::size_t)entry.index];
            const int opacity = mergedOpacityU8(opacityU8(layer.opacity), passOpacity);
            if (!layer.visible || opacity <= 0) {
                continue;
            }
            FlattenTile pixels;
            if (!layerPixels((std::size_t)entry.index, *backdrop, &pixels, error)) {
                return false;
            }
            blendOnto(pixels, opacity / 255., layer.clipping || passLocked, backdrop);
        } else if (entry.kind == StackEntry::Kind::Group) {
            const LayerGroup& group = groups[(std::size_t)entry.index];
            const int opacity = mergedOpacityU8(opacityU8(group.opacity), passOpacity);
            if (!group.visible) {
                continue;
            }
            if (group.passThrough) {
                if (!flattenInheritingAlpha(group.children, depth + 1, opacity, passLocked || group.clipping, backdrop, error)) {
                    return false;
                }
                continue;
            }
            if (opacity <= 0) {
                continue;
            }
            FlattenTile isolated(backdrop->x1, backdrop->y1, backdrop->x2, backdrop->y2);
            if (!flattenInheritingAlpha(group.children, depth + 1, 255, false, &isolated, error)) {
                return false;
            }
            blendOnto(isolated, opacity / 255., group.clipping || passLocked, backdrop);
        }
    }

    return true;
}

bool
LayeredDocument::flatten(int x1,
                         int y1,
                         int x2,
                         int y2,
                         void* dst,
                         std::string* error) const
{
    const std::size_t pixelBytes = 4 * composite.type.size();
    const std::size_t rowBytes = (std::size_t)(x2 - x1) * pixelBytes;
    unsigned char* out = static_cast<unsigned char*>(dst);

    for (int ty = y1; ty < y2; ty += kFlattenedTileSide) {
        for (int tx = x1; tx < x2; tx += kFlattenedTileSide) {
            FlattenTile tile(tx, ty, std::min(tx + kFlattenedTileSide, x2), std::min(ty + kFlattenedTileSide, y2));
            bool ok = false;
            switch (flattenRule) {
            case FlattenRule::SplicedGroups:
                ok = flattenSpliced(&tile, error);
                break;
            case FlattenRule::BaseClipping:
                ok = flattenWithBases(root, 0, &tile, error);
                break;
            case FlattenRule::InheritAlpha:
                ok = flattenInheritingAlpha(root, 0, 255, false, &tile, error);
                break;
            }
            if (!ok) {
                return false;
            }
            const std::size_t tileWidth = (std::size_t)(tile.x2 - tile.x1);
            for (int y = tile.y1; y < tile.y2; ++y) {
                unsigned char* row = out + (std::size_t)(y - y1) * rowBytes + (std::size_t)(tile.x1 - x1) * pixelBytes;
                if (!convertValues(OIIO::TypeDesc::FLOAT, tile.at(tile.x1, y), composite.type, row, tileWidth * 4)) {
                    return fail(error, "Could not convert the flattened composite");
                }
            }
        }
    }

    return true;
}

std::size_t
LayeredDocument::residentBytes() const
{
    return _cachedBytes.load() + (readerBytes ? readerBytes() : 0);
}

void
LayeredDocument::describe(OIIO::ImageSpec* spec) const
{
    const std::string prefix = kLayeredMetadataPrefix;
    std::vector<std::string> ids;

    for (const Layer& layer : layers) {
        ids.push_back(layer.id);
        const std::string key = prefix + layer.id + "/";
        spec->attribute(key + "name", layer.name);
        spec->attribute(key + "blendMode", layer.blendMode);
        spec->attribute(key + "opacity", (float)layer.opacity);
        spec->attribute(key + "visible", layer.visible ? 1 : 0);
        spec->attribute(key + "clipping", layer.clipping ? 1 : 0);
        spec->attribute(key + "group", joined(layer.groups, "/"));
    }
    stringArrayAttribute(spec, prefix + "layers", ids);
    stringArrayAttribute(spec, prefix + "skipped", skipped);
    spec->attribute(prefix + "composite", _flattened ? "flattened" : "stored");
}
} // namespace LayeredDocs

NATRON_NAMESPACE_EXIT
