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
#include <array>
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

static_assert(sizeof(GfVec4h) == 8 && sizeof(GfVec4f) == 16, "the texel table packs half texels in 8 bytes, float in 16");

// What a range of converted texels holds: an alpha below 1 as stored, an alpha below 1 before half rounded it, and a
// value half cannot hold.
const unsigned kTranslucent = 1;
const unsigned kTranslucentFloat = 2;
const unsigned kPastHalf = 4;

// The table entries hold exactly the halves the per-texel expressions round to, so a lookup is bit-identical to
// computing.
struct ByteTables {
    GfHalf linear[256];
    GfHalf srgb[256];

    ByteTables()
    {
        for (int v = 0; v < 256; ++v) {
            linear[v] = GfHalf(v / 255.f);
            srgb[v] = GfHalf(srgbToLinear(v / 255.f));
        }
    }
};

const ByteTables&
byteTables()
{
    static const ByteTables tables;

    return tables;
}

const std::vector<GfHalf>&
shortTable(bool decode)
{
    const auto build = [](bool srgb) {
        std::vector<GfHalf> values(65536);

        for (int v = 0; v < 65536; ++v) {
            values[v] = GfHalf(srgb ? srgbToLinear(v / 65535.f) : v / 65535.f);
        }

        return values;
    };
    static const std::vector<GfHalf> linear = build(false);
    static const std::vector<GfHalf> srgb = build(true);

    return decode ? srgb : linear;
}

// One and two channel images read as grey and grey with alpha, as Storm swizzles them.
template <int Components, typename Value>
std::array<Value, 4>
expand(const Value* c)
{
    const Value one(1.f);

    if constexpr (Components == 1) {
        return { c[0], c[0], c[0], one };
    } else if constexpr (Components == 2) {
        return { c[0], c[0], c[0], c[1] };
    } else if constexpr (Components == 3) {
        return { c[0], c[1], c[2], one };
    } else {
        return { c[0], c[1], c[2], c[3] };
    }
}

unsigned
storeTexel(const std::array<GfHalf, 4>& c,
           GfVec4h* texel)
{
    *texel = GfVec4h(c[0], c[1], c[2], c[3]);

    return static_cast<float>(c[3]) < 1.f ? kTranslucent | kTranslucentFloat : 0;
}

unsigned
storeTexel(const std::array<float, 4>& c,
           GfVec4f* texel)
{
    *texel = GfVec4f(c[0], c[1], c[2], c[3]);

    return c[3] < 1.f ? kTranslucent | kTranslucentFloat : 0;
}

unsigned
storeTexel(const std::array<float, 4>& c,
           GfVec4h* texel)
{
    const GfHalf alpha(c[3]);
    unsigned found = (static_cast<float>(alpha) < 1.f ? kTranslucent : 0) | (c[3] < 1.f ? kTranslucentFloat : 0);

    for (int k = 0; k < 4; ++k) {
        if (!utilityHalfHolds(c[k])) {
            found |= kPastHalf;
        }
    }
    *texel = GfVec4h(GfHalf(c[0]), GfHalf(c[1]), GfHalf(c[2]), alpha);

    return found;
}

// Alpha, and the second channel of grey with alpha, stay linear.
template <int Components>
constexpr int kColorComponents = Components == 2 ? 1 : std::min(Components, 3);

// Returns what kTranslucent and the other flags find among the texels of [begin, end).
template <int Components, typename Load, typename Texel>
unsigned
convertRange(const unsigned char* pixels,
             std::size_t begin,
             std::size_t end,
             const Load& load,
             Texel* texels)
{
    unsigned found = 0;

    for (std::size_t p = begin; p < end; ++p) {
        const unsigned char* pixel = pixels + p * Components * sizeof(typename Load::Component);
        typename Load::Value c[4];

        for (int k = 0; k < Components; ++k) {
            c[k] = load(pixel, k, k < kColorComponents<Components>);
        }
        found |= storeTexel(expand<Components>(c), texels + p);
    }

    return found;
}

struct LoadByte {
    typedef unsigned char Component;
    typedef GfHalf Value;

    const GfHalf* color;
    const GfHalf* linear;

    GfHalf operator()(const unsigned char* pixel,
                      int k,
                      bool isColor) const
    {
        return (isColor ? color : linear)[pixel[k]];
    }
};

struct LoadShort {
    typedef std::uint16_t Component;
    typedef GfHalf Value;

    const GfHalf* color;
    const GfHalf* linear;

    GfHalf operator()(const unsigned char* pixel,
                      int k,
                      bool isColor) const
    {
        std::uint16_t v;

        std::memcpy(&v, pixel + 2 * k, sizeof(v));

        return (isColor ? color : linear)[v];
    }
};

struct LoadHalf {
    typedef GfHalf Component;
    typedef GfHalf Value;

    GfHalf operator()(const unsigned char* pixel,
                      int k,
                      bool) const
    {
        GfHalf v;

        std::memcpy(&v, pixel + 2 * k, sizeof(v));

        return v;
    }
};

struct LoadFloat {
    typedef float Component;
    typedef float Value;

    float operator()(const unsigned char* pixel,
                     int k,
                     bool) const
    {
        float v;

        std::memcpy(&v, pixel + 4 * k, sizeof(v));

        return v;
    }
};

template <typename Load, typename Texel>
unsigned
convertRangeOf(const unsigned char* pixels,
               int components,
               std::size_t begin,
               std::size_t end,
               const Load& load,
               Texel* texels)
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

unsigned
anyTranslucent(const GfVec4f* texels,
               std::size_t begin,
               std::size_t end)
{
    bool translucent = false;

    for (std::size_t p = begin; p < end; ++p) {
        translucent = translucent || texels[p][3] < 1.f;
    }

    return translucent ? kTranslucent | kTranslucentFloat : 0;
}

// Runs convert(begin, end) over chunks of [0, count) on up to threads threads; it returns what kTranslucent and the
// other flags find in its range, which found gathers. Returns false when stop ended it.
bool
forEachChunk(std::size_t count,
             int threads,
             const std::atomic<bool>* stop,
             const std::function<unsigned(std::size_t, std::size_t)>& convert,
             unsigned* found)
{
    const int chunks = static_cast<int>((count + kStopPollTexels - 1) / kStopPollTexels);
    std::atomic<bool> halted { false };
    std::atomic<unsigned> flags { 0 };

    parallelForOnGlobalPool(chunks, threads, [&](int chunk) {
        if (stopped(stop)) {
            halted.store(true, std::memory_order_relaxed);

            return;
        }

        const std::size_t begin = static_cast<std::size_t>(chunk) * kStopPollTexels;

        if (const unsigned f = convert(begin, std::min(count, begin + kStopPollTexels))) {
            flags.fetch_or(f, std::memory_order_relaxed);
        }
    });
    if (halted.load(std::memory_order_relaxed)) {
        return false;
    }
    *found = flags.load(std::memory_order_relaxed);

    return true;
}

// Narrows image's float texels to half when every value fits, dropping the float ones, and otherwise keeps them;
// sets storesFloat and translucent. Returns false when stop ended it.
bool
narrowFloatTexels(UtilityTextureImage* image,
                  const std::atomic<bool>* stop,
                  int threads)
{
    const std::size_t count = image->texels.size();
    const unsigned char* floats = reinterpret_cast<const unsigned char*>(image->texels.data());
    GfVec4h* halves = nullptr;
    unsigned found = 0;

    image->halfTexels.resize(count);
    halves = image->halfTexels.data();
    if (!forEachChunk(count, threads, stop, [&](std::size_t begin, std::size_t end) { return convertRange<4>(floats, begin, end, LoadFloat(), halves); }, &found)) {
        return false;
    }
    image->storesFloat = (found & kPastHalf) != 0;
    if (image->storesFloat) {
        std::vector<GfVec4h>().swap(image->halfTexels);
        image->translucent = (found & kTranslucentFloat) != 0;
    } else {
        std::vector<GfVec4f>().swap(image->texels);
        image->translucent = (found & kTranslucent) != 0;
    }

    return true;
}

GfVec4f
widen(const GfVec4f& texel)
{
    return texel;
}

GfVec4f
widen(const GfVec4h& texel)
{
    return GfVec4f(static_cast<float>(texel[0]), static_cast<float>(texel[1]), static_cast<float>(texel[2]), static_cast<float>(texel[3]));
}

void
narrow(const GfVec4f& value,
       GfVec4f* texel)
{
    *texel = value;
}

void
narrow(const GfVec4f& value,
       GfVec4h* texel)
{
    *texel = GfVec4h(GfHalf(value[0]), GfHalf(value[1]), GfHalf(value[2]), GfHalf(value[3]));
}

// Each mip texel is the float mean of the four above it, summed in the order Kernels/TextureMip.slang sums them,
// then stored as the image stores its texels. Returns false when stop ended it, between levels or bands.
template <typename Texel>
bool
buildMips(int width,
          int height,
          const Texel* full,
          std::vector<Texel>* mips,
          const std::atomic<bool>* stop,
          int threads)
{
    const Texel* source = full;
    std::size_t offset = 0;

    mips->resize(utilityMipChainTexels(width, height) - static_cast<std::size_t>(width) * height);
    while (width > 1 || height > 1) {
        if (stopped(stop)) {
            return false;
        }

        const int nextWidth = std::max(1, width / 2);
        const int nextHeight = std::max(1, height / 2);
        Texel* destination = mips->data() + offset;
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

                    narrow(0.25f * (widen(source[y0 * width + x0]) + widen(source[y0 * width + x1]) + widen(source[y1 * width + x0]) + widen(source[y1 * width + x1])), destination + y * nextWidth + x);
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
alignas(16) const unsigned char kNoMips[16] = {};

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
        _floats = other._floats;
        _halves = other._halves;
        _built.store(true, std::memory_order_release);
    }
}

UtilityTextureMips&
UtilityTextureMips::operator=(const UtilityTextureMips& other)
{
    if (this != &other) {
        std::vector<GfVec4f> floats;
        std::vector<GfVec4h> halves;
        bool built = false;

        {
            std::lock_guard<std::mutex> l(other._mutex);

            built = other._built.load(std::memory_order_acquire);
            if (built) {
                floats = other._floats;
                halves = other._halves;
            }
        }

        std::lock_guard<std::mutex> l(_mutex);

        _floats.swap(floats);
        _halves.swap(halves);
        _built.store(built, std::memory_order_release);
    }

    return *this;
}

UtilityTextureMips::~UtilityTextureMips()
{
}

const unsigned char*
UtilityTextureMips::get(const UtilityTextureImage& image,
                        const std::atomic<bool>* stop,
                        int threads) const
{
    const auto built = [this, &image]() -> const unsigned char* {
        if (image.storesFloat) {
            return _floats.empty() ? kNoMips : reinterpret_cast<const unsigned char*>(_floats.data());
        }

        return _halves.empty() ? kNoMips : reinterpret_cast<const unsigned char*>(_halves.data());
    };

    if (_built.load(std::memory_order_acquire)) {
        return built();
    }

    std::lock_guard<std::mutex> l(_mutex);

    if (_built.load(std::memory_order_relaxed)) {
        return built();
    }

    const utilityProfile::Scope mipsTimed(utilityProfile::Stage::TextureMips);
    const bool done = image.storesFloat
        ? buildMips(image.width, image.height, image.texels.data(), &_floats, stop, resolvedThreads(threads))
        : buildMips(image.width, image.height, image.halfTexels.data(), &_halves, stop, resolvedThreads(threads));

    if (!done) {
        return nullptr;
    }
    _built.store(true, std::memory_order_release);

    return built();
}

std::size_t
UtilityTextureImage::texelBytes() const
{
    return storesFloat ? sizeof(GfVec4f) : sizeof(GfVec4h);
}

std::size_t
UtilityTextureImage::texelCount() const
{
    return storesFloat ? texels.size() : halfTexels.size();
}

const unsigned char*
UtilityTextureImage::fullLevel() const
{
    return storesFloat ? reinterpret_cast<const unsigned char*>(texels.data()) : reinterpret_cast<const unsigned char*>(halfTexels.data());
}

GfVec4f
UtilityTextureImage::texel(std::size_t index) const
{
    return storesFloat ? texels[index] : widen(halfTexels[index]);
}

const unsigned char*
UtilityTextureImage::mips(const std::atomic<bool>* stop,
                          int threads) const
{
    return mipCache.get(*this, stop, threads);
}

GfVec4f
utilityTexelAt(const unsigned char* texels,
               bool storesFloat,
               std::size_t index)
{
    if (storesFloat) {
        GfVec4f texel;

        std::memcpy(static_cast<void*>(&texel), texels + index * sizeof(GfVec4f), sizeof(GfVec4f));

        return texel;
    }

    GfVec4h texel;

    std::memcpy(static_cast<void*>(&texel), texels + index * sizeof(GfVec4h), sizeof(GfVec4h));

    return widen(texel);
}

bool
utilityHalfHolds(float v)
{
    return !(std::fabs(v) > 65504.f);
}

bool
utilityConvertTexels(const unsigned char* pixels,
                     std::size_t pixelCount,
                     HioType type,
                     int components,
                     bool decode,
                     UtilityTextureImage* image,
                     const std::atomic<bool>* stop,
                     int threads)
{
    threads = resolvedThreads(threads);

    const ByteTables& bytes = byteTables();
    const LoadByte loadByte { decode ? bytes.srgb : bytes.linear, bytes.linear };
    const bool shorts = type == HioTypeUnsignedShort;
    const LoadShort loadShort { shorts ? shortTable(decode).data() : nullptr, shorts ? shortTable(false).data() : nullptr };
    GfVec4h* halves = nullptr;
    unsigned found = 0;

    image->storesFloat = false;
    std::vector<GfVec4f>().swap(image->texels);
    image->halfTexels.resize(pixelCount);
    halves = image->halfTexels.data();

    const auto toHalf = [&](std::size_t begin, std::size_t end) -> unsigned {
        switch (type) {
        case HioTypeUnsignedByte:
        case HioTypeUnsignedByteSRGB:
            return convertRangeOf(pixels, components, begin, end, loadByte, halves);
        case HioTypeUnsignedShort:
            return convertRangeOf(pixels, components, begin, end, loadShort, halves);
        case HioTypeHalfFloat:
            return convertRangeOf(pixels, components, begin, end, LoadHalf(), halves);
        case HioTypeFloat:
            return convertRangeOf(pixels, components, begin, end, LoadFloat(), halves);
        default:
            std::fill(halves + begin, halves + end, GfVec4h(GfHalf(0.f), GfHalf(0.f), GfHalf(0.f), GfHalf(1.f)));

            return 0;
        }
    };

    if (!forEachChunk(pixelCount, threads, stop, toHalf, &found)) {
        return false;
    }
    if (!(found & kPastHalf)) {
        image->translucent = (found & kTranslucent) != 0;

        return true;
    }

    // Only float pixels can be past half's range; they are converted again, kept float.
    std::vector<GfVec4h>().swap(image->halfTexels);
    image->storesFloat = true;
    image->texels.resize(pixelCount);

    GfVec4f* floats = image->texels.data();
    const auto toFloat = [&](std::size_t begin, std::size_t end) -> unsigned {
        if (components == 4) {
            std::memcpy(static_cast<void*>(floats + begin), pixels + begin * sizeof(GfVec4f), (end - begin) * sizeof(GfVec4f));

            return anyTranslucent(floats, begin, end);
        }

        return convertRangeOf(pixels, components, begin, end, LoadFloat(), floats);
    };

    if (!forEachChunk(pixelCount, threads, stop, toFloat, &found)) {
        return false;
    }
    image->translucent = (found & kTranslucent) != 0;

    return true;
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

    // Linear float RGBA, as a live plate is, is read straight into float texels, which then narrow to half in the
    // pass the other formats convert in.
    const bool direct = type == HioTypeFloat && components == 4;

    if (direct) {
        image->texels.resize(pixelCount);
    }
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
            ? narrowFloatTexels(image.get(), stop, threads)
            : utilityConvertTexels(bytes.data(), pixelCount, type, components, decode, image.get(), stop, threads);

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
