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

#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "UtilityTextures.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>

#include <QThreadPool>

#include <pxr/base/gf/half.h>
#include <pxr/base/tf/fileUtils.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/imaging/hio/types.h>

#include "Engine/PoolParallelFor.h"
#include "Engine/TLSHolder.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
const char kUdimToken[] = "<UDIM>";

float
srgbToLinear(float v)
{
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

int
componentSize(HioType type)
{
    switch (type) {
    case HioTypeUnsignedByte:
    case HioTypeUnsignedByteSRGB:
        return 1;
    case HioTypeUnsignedShort:
    case HioTypeHalfFloat:
        return 2;
    case HioTypeFloat:
        return 4;
    default:
        return 0;
    }
}

bool
stopped(const std::atomic<bool>* stop)
{
    return stop && stop->load(std::memory_order_relaxed);
}

int
resolvedThreads(int threads)
{
    if (threads <= 0) {
        threads = AppTLS::currentThreadBudget();
    }
    if (threads <= 0) {
        threads = QThreadPool::globalInstance()->maxThreadCount();
    }

    return std::max(1, threads);
}

// Texels converted, or mip texels averaged, between looks at the stop flag; also the unit of work a thread claims.
const std::size_t kStopPollTexels = 1 << 18;

// The table entries hold exactly what the per-texel expressions give, so a lookup is bit-identical to computing.
struct ByteTables {
    float linear[256];
    float srgb[256];

    ByteTables()
    {
        for (int v = 0; v < 256; ++v) {
            linear[v] = v / 255.f;
            srgb[v] = srgbToLinear(v / 255.f);
        }
    }
};

const ByteTables&
byteTables()
{
    static const ByteTables tables;

    return tables;
}

const std::vector<float>&
shortSrgbTable()
{
    static const std::vector<float> table = []() {
        std::vector<float> values(65536);

        for (int v = 0; v < 65536; ++v) {
            values[v] = srgbToLinear(v / 65535.f);
        }

        return values;
    }();

    return table;
}

// One and two channel images read as grey and grey with alpha, as Storm swizzles them.
template <int Components>
GfVec4f
expand(const float* c)
{
    if constexpr (Components == 1) {
        return GfVec4f(c[0], c[0], c[0], 1.f);
    } else if constexpr (Components == 2) {
        return GfVec4f(c[0], c[0], c[0], c[1]);
    } else if constexpr (Components == 3) {
        return GfVec4f(c[0], c[1], c[2], 1.f);
    } else {
        return GfVec4f(c[0], c[1], c[2], c[3]);
    }
}

// Alpha, and the second channel of grey with alpha, stay linear.
template <int Components>
constexpr int kColorComponents = Components == 2 ? 1 : std::min(Components, 3);

// Returns whether a texel of [begin, end) has an alpha below 1.
template <int Components, typename Load>
bool
convertRange(const unsigned char* pixels,
             std::size_t begin,
             std::size_t end,
             const Load& load,
             GfVec4f* texels)
{
    bool translucent = false;

    for (std::size_t p = begin; p < end; ++p) {
        const unsigned char* pixel = pixels + p * Components * sizeof(typename Load::Component);
        float c[4];

        for (int k = 0; k < Components; ++k) {
            c[k] = load(pixel, k, k < kColorComponents<Components>);
        }

        const GfVec4f texel = expand<Components>(c);

        texels[p] = texel;
        translucent = translucent || texel[3] < 1.f;
    }

    return translucent;
}

struct LoadByte {
    typedef unsigned char Component;

    const float* color;
    const float* linear;

    float operator()(const unsigned char* pixel,
                     int k,
                     bool isColor) const
    {
        return (isColor ? color : linear)[pixel[k]];
    }
};

struct LoadShort {
    typedef std::uint16_t Component;

    const float* srgb;

    float operator()(const unsigned char* pixel,
                     int k,
                     bool isColor) const
    {
        std::uint16_t v;

        std::memcpy(&v, pixel + 2 * k, sizeof(v));

        return srgb && isColor ? srgb[v] : v / 65535.f;
    }
};

struct LoadHalf {
    typedef GfHalf Component;

    float operator()(const unsigned char* pixel,
                     int k,
                     bool) const
    {
        GfHalf v;

        std::memcpy(&v, pixel + 2 * k, sizeof(v));

        return static_cast<float>(v);
    }
};

struct LoadFloat {
    typedef float Component;

    float operator()(const unsigned char* pixel,
                     int k,
                     bool) const
    {
        float v;

        std::memcpy(&v, pixel + 4 * k, sizeof(v));

        return v;
    }
};

template <typename Load>
bool
convertRangeOf(const unsigned char* pixels,
               int components,
               std::size_t begin,
               std::size_t end,
               const Load& load,
               GfVec4f* texels)
{
    switch (components) {
    case 1:
        return convertRange<1>(pixels, begin, end, load, texels);
    case 2:
        return convertRange<2>(pixels, begin, end, load, texels);
    case 3:
        return convertRange<3>(pixels, begin, end, load, texels);
    default:
        return convertRange<4>(pixels, begin, end, load, texels);
    }
}

bool
anyTranslucent(const GfVec4f* texels,
               std::size_t begin,
               std::size_t end)
{
    bool translucent = false;

    for (std::size_t p = begin; p < end; ++p) {
        translucent = translucent || texels[p][3] < 1.f;
    }

    return translucent;
}

// Runs convert(begin, end) over chunks of [0, count) on up to threads threads; it returns whether a texel of its range
// has an alpha below 1. Returns false when stop ended it.
bool
forEachChunk(std::size_t count,
             int threads,
             const std::atomic<bool>* stop,
             const std::function<bool(std::size_t, std::size_t)>& convert,
             bool* translucent)
{
    const int chunks = static_cast<int>((count + kStopPollTexels - 1) / kStopPollTexels);
    std::atomic<bool> halted { false };
    std::atomic<bool> anyBelowOne { false };

    parallelForOnGlobalPool(chunks, threads, [&](int chunk) {
        if (stopped(stop)) {
            halted.store(true, std::memory_order_relaxed);

            return;
        }

        const std::size_t begin = static_cast<std::size_t>(chunk) * kStopPollTexels;

        if (convert(begin, std::min(count, begin + kStopPollTexels))) {
            anyBelowOne.store(true, std::memory_order_relaxed);
        }
    });
    if (halted.load(std::memory_order_relaxed)) {
        return false;
    }
    *translucent = anyBelowOne.load(std::memory_order_relaxed);

    return true;
}

// Returns false when stop ended it, between levels or bands.
bool
buildMips(const UtilityTextureImage& image,
          std::vector<GfVec4f>* mips,
          const std::atomic<bool>* stop,
          int threads)
{
    int width = image.width;
    int height = image.height;
    const GfVec4f* source = image.texels.data();
    std::size_t offset = 0;

    mips->resize(utilityMipChainTexels(width, height) - static_cast<std::size_t>(width) * height);
    while (width > 1 || height > 1) {
        if (stopped(stop)) {
            return false;
        }

        const int nextWidth = std::max(1, width / 2);
        const int nextHeight = std::max(1, height / 2);
        GfVec4f* destination = mips->data() + offset;
        const int rowsPerBand = static_cast<int>(std::max<std::size_t>(1, kStopPollTexels / static_cast<std::size_t>(nextWidth)));
        const int bands = (nextHeight + rowsPerBand - 1) / rowsPerBand;
        std::atomic<bool> halted { false };

        parallelForOnGlobalPool(bands, threads, [&](int band) {
            if (stopped(stop)) {
                halted.store(true, std::memory_order_relaxed);

                return;
            }

            const int yEnd = std::min(nextHeight, (band + 1) * rowsPerBand);

            for (int y = band * rowsPerBand; y < yEnd; ++y) {
                const int y0 = std::min(2 * y, height - 1);
                const int y1 = std::min(2 * y + 1, height - 1);

                for (int x = 0; x < nextWidth; ++x) {
                    const int x0 = std::min(2 * x, width - 1);
                    const int x1 = std::min(2 * x + 1, width - 1);

                    destination[y * nextWidth + x] = 0.25f * (source[y0 * width + x0] + source[y0 * width + x1] + source[y1 * width + x0] + source[y1 * width + x1]);
                }
            }
        });
        if (halted.load(std::memory_order_relaxed)) {
            return false;
        }
        source = destination;
        offset += static_cast<std::size_t>(nextWidth) * nextHeight;
        width = nextWidth;
        height = nextHeight;
    }

    return true;
}

std::atomic<std::uint64_t> nextImageSerial { 1 };

// What get() returns for an image with no level below its full-size one, which a null would read as stopped.
const GfVec4f kNoMips[1] = {};

UtilityTextureRef::Wrap
wrapOfAddressMode(HioAddressMode mode)
{
    switch (mode) {
    case HioAddressModeClampToEdge:
        return UtilityTextureRef::eWrapClamp;
    case HioAddressModeRepeat:
        return UtilityTextureRef::eWrapRepeat;
    case HioAddressModeMirrorClampToEdge:
    case HioAddressModeMirrorRepeat:
        return UtilityTextureRef::eWrapMirror;
    case HioAddressModeClampToBorderColor:
        break;
    }

    return UtilityTextureRef::eWrapBlack;
}

} // anon namespace

bool
UtilityTextureAsset::loaded() const
{
    return std::any_of(tiles.begin(), tiles.end(), [](const UtilityTextureImageConstPtr& tile) { return bool(tile); });
}

UtilityTexturePool::UtilityTexturePool()
{
}

UtilityTexturePool::~UtilityTexturePool()
{
}

std::size_t
utilityMipChainTexels(int width,
                      int height)
{
    std::size_t total = static_cast<std::size_t>(width) * height;

    while (width > 1 || height > 1) {
        width = std::max(1, width / 2);
        height = std::max(1, height / 2);
        total += static_cast<std::size_t>(width) * height;
    }

    return total;
}

int
utilityMipLevels(int width,
                 int height)
{
    int levels = 1;

    while (width > 1 || height > 1) {
        width = std::max(1, width / 2);
        height = std::max(1, height / 2);
        ++levels;
    }

    return levels;
}

UtilityTextureMips::UtilityTextureMips()
{
}

UtilityTextureMips::UtilityTextureMips(const UtilityTextureMips& other)
{
    std::lock_guard<std::mutex> l(other._mutex);

    if (other._built.load(std::memory_order_acquire)) {
        _texels = other._texels;
        _built.store(true, std::memory_order_release);
    }
}

UtilityTextureMips&
UtilityTextureMips::operator=(const UtilityTextureMips& other)
{
    if (this != &other) {
        std::vector<GfVec4f> texels;
        bool built = false;

        {
            std::lock_guard<std::mutex> l(other._mutex);

            built = other._built.load(std::memory_order_acquire);
            if (built) {
                texels = other._texels;
            }
        }

        std::lock_guard<std::mutex> l(_mutex);

        _texels.swap(texels);
        _built.store(built, std::memory_order_release);
    }

    return *this;
}

UtilityTextureMips::~UtilityTextureMips()
{
}

const GfVec4f*
UtilityTextureMips::get(const UtilityTextureImage& image,
                        const std::atomic<bool>* stop,
                        int threads) const
{
    if (_built.load(std::memory_order_acquire)) {
        return _texels.empty() ? kNoMips : _texels.data();
    }

    std::lock_guard<std::mutex> l(_mutex);

    if (_built.load(std::memory_order_relaxed)) {
        return _texels.empty() ? kNoMips : _texels.data();
    }

    const utilityProfile::Scope mipsTimed(utilityProfile::Stage::TextureMips);

    if (!buildMips(image, &_texels, stop, resolvedThreads(threads))) {
        return nullptr;
    }
    _built.store(true, std::memory_order_release);

    return _texels.empty() ? kNoMips : _texels.data();
}

const GfVec4f*
UtilityTextureImage::mips(const std::atomic<bool>* stop,
                          int threads) const
{
    return mipCache.get(*this, stop, threads);
}

bool
utilityConvertTexels(const unsigned char* pixels,
                     std::size_t pixelCount,
                     HioType type,
                     int components,
                     bool decode,
                     GfVec4f* texels,
                     bool* translucent,
                     const std::atomic<bool>* stop,
                     int threads)
{
    const ByteTables& bytes = byteTables();
    const LoadByte loadByte { decode ? bytes.srgb : bytes.linear, bytes.linear };
    const LoadShort loadShort { decode ? shortSrgbTable().data() : nullptr };

    const auto convert = [&](std::size_t begin, std::size_t end) {
        switch (type) {
        case HioTypeUnsignedByte:
        case HioTypeUnsignedByteSRGB:
            return convertRangeOf(pixels, components, begin, end, loadByte, texels);
        case HioTypeUnsignedShort:
            return convertRangeOf(pixels, components, begin, end, loadShort, texels);
        case HioTypeHalfFloat:
            return convertRangeOf(pixels, components, begin, end, LoadHalf(), texels);
        case HioTypeFloat:
            if (components == 4) {
                std::memcpy(static_cast<void*>(texels + begin), pixels + begin * sizeof(GfVec4f), (end - begin) * sizeof(GfVec4f));

                return anyTranslucent(texels, begin, end);
            }

            return convertRangeOf(pixels, components, begin, end, LoadFloat(), texels);
        default:
            std::fill(texels + begin, texels + end, GfVec4f(0.f, 0.f, 0.f, 1.f));

            return false;
        }
    };

    return forEachChunk(pixelCount, resolvedThreads(threads), stop, convert, translucent);
}

UtilityTextureImageConstPtr
UtilityTexturePool::loadImage(const std::string& path,
                              UtilityTextureRef::ColorSpace colorSpace,
                              std::string* error,
                              const std::atomic<bool>* stop,
                              int threads)
{
    threads = resolvedThreads(threads);

    const utilityProfile::Span loadTimed("texture_load", [&path]() { return path; });
    const HioImage::SourceColorSpace source = colorSpace == UtilityTextureRef::eColorSpaceRaw ? HioImage::Raw
        : colorSpace == UtilityTextureRef::eColorSpaceSRGB                                    ? HioImage::SRGB
                                                                                              : HioImage::Auto;
    std::optional<utilityProfile::Scope> decodeTimed(std::in_place, utilityProfile::Stage::TextureDecode);
    const HioImageSharedPtr reader = HioImage::OpenForReading(path, 0, 0, source, true);

    if (!reader) {
        *error = "cannot be opened";

        return UtilityTextureImageConstPtr();
    }
    const int width = reader->GetWidth();
    const int height = reader->GetHeight();
    const HioFormat format = reader->GetFormat();
    const HioType type = HioGetHioType(format);
    const int components = HioGetComponentCount(format);
    const int size = componentSize(type);

    if (width <= 0 || height <= 0 || size == 0 || components < 1 || components > 4) {
        *error = "has a pixel format the renderer cannot read";

        return UtilityTextureImageConstPtr();
    }
    const std::size_t pixelCount = static_cast<std::size_t>(width) * height;
    const std::size_t pixelBytes = static_cast<std::size_t>(size) * components;
    std::shared_ptr<UtilityTextureImage> image = std::make_shared<UtilityTextureImage>();

    image->width = width;
    image->height = height;
    image->levels = utilityMipLevels(width, height);
    image->texels.resize(pixelCount);

    // Linear float RGBA is already the texel layout: it is read straight into the texels, with nothing to convert.
    const bool direct = type == HioTypeFloat && components == 4;
    std::vector<unsigned char> bytes(direct ? 0 : pixelCount * pixelBytes);
    HioImage::StorageSpec spec;

    spec.width = width;
    spec.height = height;
    spec.depth = 1;
    spec.format = format;
    spec.flipped = true;
    spec.data = direct ? static_cast<void*>(image->texels.data()) : static_cast<void*>(bytes.data());
    if (!reader->Read(spec)) {
        *error = "cannot be read";

        return UtilityTextureImageConstPtr();
    }
    decodeTimed.reset();

    const bool integer = type != HioTypeHalfFloat && type != HioTypeFloat;
    const bool decode = type == HioTypeUnsignedByteSRGB
        || (integer && colorSpace == UtilityTextureRef::eColorSpaceSRGB)
        || (integer && colorSpace == UtilityTextureRef::eColorSpaceAuto && reader->IsColorSpaceSRGB());

    for (int dimension = 0; dimension < 2; ++dimension) {
        HioAddressMode mode = HioAddressModeClampToBorderColor;

        if (reader->GetSamplerMetadata(dimension == 0 ? HioAddressDimensionU : HioAddressDimensionV, &mode)) {
            image->metadataWrap[dimension] = wrapOfAddressMode(mode);
        }
    }
    {
        const utilityProfile::Scope convertTimed(utilityProfile::Stage::TextureConvert);

        const bool converted = direct
            ? forEachChunk(pixelCount, threads, stop, [&](std::size_t begin, std::size_t end) { return anyTranslucent(image->texels.data(), begin, end); }, &image->translucent)
            : utilityConvertTexels(bytes.data(), pixelCount, type, components, decode, image->texels.data(), &image->translucent, stop, threads);

        if (!converted) {
            return UtilityTextureImageConstPtr();
        }
        std::vector<unsigned char>().swap(bytes);
    }
    image->serial = nextImageSerial.fetch_add(1, std::memory_order_relaxed);

    return image;
}

UtilityTextureAssetConstPtr
UtilityTexturePool::acquire(const std::string& asset,
                            UtilityTextureRef::ColorSpace colorSpace,
                            const std::atomic<bool>* stop,
                            int threads)
{
    const Key key(asset, static_cast<int>(colorSpace));

    {
        std::lock_guard<std::mutex> l(_mutex);
        const auto it = _entries.find(key);

        if (it != _entries.end()) {
            return it->second.asset;
        }
    }
    threads = resolvedThreads(threads);

    // Loads run unlocked, so a slow file holds up no other asset; two threads may load the same
    // one, and the first to finish is kept.
    Entry entry;
    std::shared_ptr<UtilityTextureAsset> loaded = std::make_shared<UtilityTextureAsset>();
    const std::size_t udim = asset.find(kUdimToken);

    if (asset.empty()) {
        entry.error = "is not set";
    } else if (udim == std::string::npos) {
        UtilityTextureImageConstPtr image = loadImage(asset, colorSpace, &entry.error, stop, threads);

        if (image) {
            loaded->tiles.push_back(image);
        }
    } else {
        loaded->udim = true;
        loaded->tiles.resize(UtilityTextureAsset::kUdimTileCount);

        std::vector<std::pair<int, std::string>> present;

        for (int tile = 0; tile < UtilityTextureAsset::kUdimTileCount && !stopped(stop); ++tile) {
            std::string path = asset;

            path.replace(udim, sizeof(kUdimToken) - 1, TfStringPrintf("%d", 1001 + tile));
            if (TfPathExists(path)) {
                present.emplace_back(tile, path);
            }
        }

        const int count = static_cast<int>(present.size());
        const int perTile = std::max(1, threads / std::max(1, count));

        parallelForOnGlobalPool(count, threads, [&](int index) {
            if (stopped(stop)) {
                return;
            }

            std::string ignored;

            loaded->tiles[present[index].first] = loadImage(present[index].second, colorSpace, &ignored, stop, perTile);
        });
        if (!loaded->loaded()) {
            entry.error = "has no readable UDIM tiles";
        }
    }
    // A stopped load is not kept: neither its tiles so far as the asset nor as a failure.
    if (stopped(stop)) {
        return UtilityTextureAssetConstPtr();
    }
    if (loaded->loaded()) {
        entry.asset = loaded;
        entry.error.clear();
    }

    std::lock_guard<std::mutex> l(_mutex);

    return _entries.emplace(key, entry).first->second.asset;
}

bool
UtilityTexturePool::prefetch(const std::set<Key>& keys,
                             const std::atomic<bool>* stop,
                             int threads)
{
    std::vector<Key> missing;

    {
        std::lock_guard<std::mutex> l(_mutex);

        for (const Key& key : keys) {
            if (!_entries.count(key)) {
                missing.push_back(key);
            }
        }
    }
    threads = resolvedThreads(threads);

    const int count = static_cast<int>(missing.size());
    // Each load splits its own conversion and mips over its share of the threads, so a frame with one large texture
    // still uses them all.
    const int perAsset = std::max(1, threads / std::max(1, count));

    parallelForOnGlobalPool(count, threads, [&](int index) {
        if (!stopped(stop)) {
            acquire(missing[index].first, static_cast<UtilityTextureRef::ColorSpace>(missing[index].second), stop, perAsset);
        }
    });

    return !stopped(stop);
}

void
UtilityTexturePool::retainOnly(const std::set<Key>& keys)
{
    std::lock_guard<std::mutex> l(_mutex);

    for (auto it = _entries.begin(); it != _entries.end();) {
        if (keys.count(it->first)) {
            ++it;
        } else {
            it = _entries.erase(it);
        }
    }
}

std::vector<std::string>
UtilityTexturePool::failures() const
{
    std::lock_guard<std::mutex> l(_mutex);
    std::vector<std::string> lines;

    for (const auto& entry : _entries) {
        if (!entry.second.asset) {
            const std::string name = entry.first.first.empty() ? std::string("A texture") : "The texture " + entry.first.first;

            lines.push_back(name + " " + entry.second.error + "; its fallback is used.");
        }
    }

    return lines;
}

std::size_t
UtilityTexturePool::size() const
{
    std::lock_guard<std::mutex> l(_mutex);

    return _entries.size();
}

NATRON_NAMESPACE_EXIT
