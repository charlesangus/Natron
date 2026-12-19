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

#include "StormPtexBudget.h"

#include "Engine/Nodes/Scene/LivePaintFeed.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/StormTextureBudget.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/AppManager.h"
#include "Engine/Gpu/GlInterop.h"
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/garch/glApi.h>
#include <pxr/imaging/hd/driver.h>
#include <pxr/imaging/hdSt/enums.h>
#include <pxr/imaging/hdSt/renderDelegate.h>
#include <pxr/imaging/hdSt/resourceRegistry.h>
#include <pxr/imaging/hdSt/subtextureIdentifier.h>
#include <pxr/imaging/hdSt/textureIdentifier.h>
#include <pxr/imaging/hdSt/textureObject.h>
#include <pxr/imaging/hdSt/udimTextureObject.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>
#include <pxr/imaging/hgi/tokens.h>
#include <pxr/imaging/hgi/types.h>
#include <pxr/imaging/hgiGL/texture.h>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
// The engine keeps its delegate private, but Storm holds one registry per Hgi (v26.08
// hdSt/renderDelegate.cpp, _HgiToResourceRegistryMap), so a delegate given the engine's Hgi
// hands back the engine's registry. No Hydra prim is ever made with this delegate.
class EngineRegistry {
public:
    explicit EngineRegistry(Hgi* hgi)
        : _driver { HgiTokens->renderDriver, VtValue(hgi) }
    {
        _delegate.SetDrivers({ &_driver });
        registry = std::dynamic_pointer_cast<HdStResourceRegistry>(_delegate.GetResourceRegistry());
    }

    HdStResourceRegistrySharedPtr registry;

private:
    HdDriver _driver;
    HdStRenderDelegate _delegate;
};

// GL state the uploads and mip readbacks set, given back as found: Storm and the viewer set it for themselves.
class PixelStoreState {
public:
    PixelStoreState()
    {
        for (std::size_t i = 0; i < kCount; ++i) {
            glGetIntegerv(kNames[i], &_values[i]);
        }
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &_unpackBuffer);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &_packBuffer);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        for (std::size_t i = 0; i < kCount; ++i) {
            glPixelStorei(kNames[i], ((kNames[i] == GL_UNPACK_ALIGNMENT) || (kNames[i] == GL_PACK_ALIGNMENT)) ? 4 : 0);
        }
    }

    ~PixelStoreState()
    {
        for (std::size_t i = 0; i < kCount; ++i) {
            glPixelStorei(kNames[i], _values[i]);
        }
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)_unpackBuffer);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)_packBuffer);
    }

private:
    static const std::size_t kCount = 12;
    static constexpr GLenum kNames[kCount] = { GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS, GL_UNPACK_IMAGE_HEIGHT, GL_UNPACK_SKIP_IMAGES,
                                               GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS, GL_PACK_IMAGE_HEIGHT, GL_PACK_SKIP_IMAGES };
    GLint _values[kCount] = {};
    GLint _unpackBuffer = 0;
    GLint _packBuffer = 0;
};

// The rectangles written into one image of a texture with mip levels, which its levels below must follow.
struct MipTarget {
    LiveGlTexture texture;
    std::vector<RectI> regions;
};

void
addMipRegion(std::vector<MipTarget>& targets,
             const LiveGlTexture& texture,
             const RectI& written)
{
    if (texture.levels <= 1) {
        return;
    }
    std::vector<MipTarget>::iterator target = std::find_if(targets.begin(), targets.end(), [&texture](const MipTarget& other) {
        return (other.texture.id == texture.id) && (other.texture.layer == texture.layer);
    });
    if (target == targets.end()) {
        targets.push_back(MipTarget { texture, std::vector<RectI>() });
        target = targets.end() - 1;
    }
    target->regions.push_back(written);
}

// texels is a host pointer, or an offset into the bound GL_PIXEL_UNPACK_BUFFER, of type floats.
void
writeLevel(const LiveGlTexture& texture,
           int level,
           const RectI& rect,
           const void* texels,
           GLenum type = GL_FLOAT)
{
    if (texture.layered) {
        glTextureSubImage3D(texture.id, level, rect.x1, rect.y1, texture.layer, rect.width(), rect.height(), 1, GL_RGBA, type, texels);
    } else {
        glTextureSubImage2D(texture.id, level, rect.x1, rect.y1, rect.width(), rect.height(), GL_RGBA, type, texels);
    }
}

/*
 * A float's half, rounded to nearest even, as kHalfBitsSource rounds on the GPU. GL leaves the
 * rounding of a float written into a half texture to the implementation, so every rung converts
 * itself and they agree to the bit.
 */
uint16_t
halfBits(float value)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = (bits >> 16) & 0x8000u;
    const uint32_t magnitude = bits & 0x7fffffffu;
    if (magnitude >= 0x7f800000u) {
        return uint16_t(sign | 0x7c00u | ((magnitude > 0x7f800000u) ? 0x200u : 0u));
    }
    if (magnitude >= 0x477ff000u) {
        return uint16_t(sign | 0x7c00u);
    }
    if (magnitude < 0x38800000u) {
        // A half subnormal: the float's significand shifted to units of 2^-24, rounded to even.
        const uint32_t exponent = magnitude >> 23;
        uint32_t q = 0;
        if (exponent >= 102u) {
            const uint32_t significand = (magnitude & 0x7fffffu) | 0x800000u;
            const uint32_t shift = 126u - exponent;
            q = significand >> shift;
            const uint32_t rest = significand & ((1u << shift) - 1u);
            const uint32_t halfway = 1u << (shift - 1u);
            if ((rest > halfway) || ((rest == halfway) && ((q & 1u) != 0u))) {
                ++q;
            }
        }
        return uint16_t(sign | q);
    }
    const uint32_t mantissa = magnitude & 0x7fffffu;
    uint32_t h = (((magnitude >> 23) - 112u) << 10) | (mantissa >> 13);
    const uint32_t rest = mantissa & 0x1fffu;
    if ((rest > 0x1000u) || ((rest == 0x1000u) && ((h & 1u) != 0u))) {
        ++h;
    }

    return uint16_t(h | sign);
}

// Host texels into a level, converted with halfBits() for a half texture.
void
writeLevelFromHost(const LiveGlTexture& texture,
                   int level,
                   const RectI& rect,
                   const float* texels,
                   std::vector<uint16_t>& halves)
{
    if (!texture.half) {
        writeLevel(texture, level, rect, texels);

        return;
    }
    halves.resize(std::size_t(rect.width()) * std::size_t(rect.height()) * 4);
    for (std::size_t i = 0; i < halves.size(); ++i) {
        halves[i] = halfBits(texels[i]);
    }
    writeLevel(texture, level, rect, halves.data(), GL_HALF_FLOAT);
}

// The rows a rectangle of texels, bottom-up, takes in the texture.
RectI
writtenRect(const LiveGlTexture& texture,
            const RectI& rect)
{
    // Storm reads a flipped texture's rows top-down.
    const int y = texture.flip ? (texture.height - rect.y2) : rect.y1;

    return RectI(rect.x1, y, rect.x2, y + rect.height());
}

// One 2x2 box filter pass: target, in the level below, from source, in the level above.
struct MipBox {
    RectI source;
    RectI target;
};

/**
 * The boxes that rebuild `level` where regions of the level above changed, each texel a 2x2 box of
 * the level above as GenerateMipMaps() makes it, instead of regenerating every level of every layer:
 * a 4K float texture's chain is hundreds of MiB, rebuilt for each few dabs. A region is widened to
 * even texels, as its boxes reach past it, and regions whose boxes meet are rebuilt together, from
 * what the level above holds after all of them.
 **/
std::vector<MipBox>
mipBoxes(const std::vector<RectI>& regions,
         const LiveGlTexture& texture,
         int level)
{
    const int sourceWidth = std::max(1, texture.width >> (level - 1));
    const int sourceHeight = std::max(1, texture.height >> (level - 1));
    const int width = std::max(1, texture.width >> level);
    const int height = std::max(1, texture.height >> level);
    std::vector<RectI> aligned(regions.size());
    for (std::size_t i = 0; i < regions.size(); ++i) {
        const RectI& rect = regions[i];
        aligned[i] = RectI(rect.x1 - (rect.x1 & 1), rect.y1 - (rect.y1 & 1), std::min(sourceWidth, rect.x2 + (rect.x2 & 1)), std::min(sourceHeight, rect.y2 + (rect.y2 & 1)));
    }
    std::vector<std::size_t> cluster(regions.size());
    std::iota(cluster.begin(), cluster.end(), std::size_t(0));
    const auto root = [&cluster](std::size_t i) {
        while (cluster[i] != i) {
            i = cluster[i] = cluster[cluster[i]];
        }

        return i;
    };
    for (std::size_t i = 0; i < regions.size(); ++i) {
        for (std::size_t j = i + 1; j < regions.size(); ++j) {
            if (aligned[i].intersects(aligned[j])) {
                cluster[root(j)] = root(i);
            }
        }
    }

    std::vector<MipBox> boxes;
    for (std::size_t i = 0; i < regions.size(); ++i) {
        if (root(i) != i) {
            continue;
        }
        MipBox box;
        box.source = aligned[i];
        for (std::size_t j = 0; j < regions.size(); ++j) {
            if (root(j) == i) {
                box.source.merge(aligned[j]);
            }
        }
        box.target = RectI(box.source.x1 / 2, box.source.y1 / 2, std::min(width, (box.source.x2 + 1) / 2), std::min(height, (box.source.y2 + 1) / 2));
        if (!box.target.isNull()) {
            boxes.push_back(box);
        }
    }

    return boxes;
} // mipBoxes

// A half texture is written through an rgba16ui view of it, the bits from halfBits().
const char* const kHalfBitsSource = R"(
#if HALF
layout(rgba16ui, binding = TARGET) writeonly uniform uimage2D target;
uint halfBits(float value)
{
    uint bits = floatBitsToUint(value);
    uint sign = (bits >> 16) & 0x8000u;
    uint magnitude = bits & 0x7fffffffu;
    if (magnitude >= 0x7f800000u) {
        return sign | 0x7c00u | ((magnitude > 0x7f800000u) ? 0x200u : 0u);
    }
    if (magnitude >= 0x477ff000u) {
        return sign | 0x7c00u;
    }
    if (magnitude < 0x38800000u) {
        uint exponent = magnitude >> 23;
        uint q = 0u;
        if (exponent >= 102u) {
            uint significand = (magnitude & 0x7fffffu) | 0x800000u;
            uint shift = 126u - exponent;
            q = significand >> shift;
            uint rest = significand & ((1u << shift) - 1u);
            uint halfway = 1u << (shift - 1u);
            if ((rest > halfway) || ((rest == halfway) && ((q & 1u) != 0u))) {
                q = q + 1u;
            }
        }
        return sign | q;
    }
    uint mantissa = magnitude & 0x7fffffu;
    uint h = (((magnitude >> 23) - 112u) << 10) | (mantissa >> 13);
    uint rest = mantissa & 0x1fffu;
    if ((rest > 0x1000u) || ((rest == 0x1000u) && ((h & 1u) != 0u))) {
        h = h + 1u;
    }
    return h | sign;
}
void store(ivec2 at, vec4 texel)
{
    imageStore(target, at, uvec4(halfBits(texel.x), halfBits(texel.y), halfBits(texel.z), halfBits(texel.w)));
}
#else
layout(rgba32f, binding = TARGET) writeonly uniform image2D target;
void store(ivec2 at, vec4 texel)
{
    imageStore(target, at, texel);
}
#endif
)";

// The texel of a box at (x, y) of its target: the edge of the source is repeated past it, as an odd
// level's last column and row have no pair. Summed in the host's order.
const char* const kBoxSource = R"(
#if HALF
layout(rgba16f, binding = 0) readonly uniform image2D source;
#else
layout(rgba32f, binding = 0) readonly uniform image2D source;
#endif
uniform ivec4 region;
uniform ivec2 sourceEnd;
void main()
{
    ivec2 at = region.xy + ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(at, region.zw))) {
        return;
    }
    ivec2 p0 = 2 * at;
    ivec2 p1 = min(p0 + 1, sourceEnd - 1);
    vec4 a = imageLoad(source, p0);
    vec4 b = imageLoad(source, ivec2(p1.x, p0.y));
    vec4 c = imageLoad(source, ivec2(p0.x, p1.y));
    vec4 d = imageLoad(source, p1);
    precise vec4 sum = ((a + b) + c) + d;
    precise vec4 box = 0.25 * sum;
    store(at, box);
}
)";

// Texels from a buffer into level 0, straight ones premultiplied in one rounding, as the host does them.
const char* const kWriteSource = R"(
layout(std430, binding = 0) readonly buffer Texels {
    float texels[];
};
uniform ivec4 region;
uniform uint first;
uniform int rowLength;
uniform int flip;
uniform int premultiply;
void main()
{
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if ((at.x >= region.z) || (at.y >= region.w)) {
        return;
    }
    int row = (flip != 0) ? (region.w - 1 - at.y) : at.y;
    uint i = first + 4u * (uint(row) * uint(rowLength) + uint(at.x));
    vec4 texel = vec4(texels[i], texels[i + 1u], texels[i + 2u], texels[i + 3u]);
    precise vec3 rgb = texel.rgb * texel.a;
    store(region.xy + at, (premultiply != 0) ? vec4(rgb, texel.a) : texel);
}
)";

GLuint
buildProgram(const char* source,
             bool half,
             int target)
{
    std::string helpers(kHalfBitsSource);
    const std::string token("TARGET");
    for (std::size_t at = helpers.find(token); at != std::string::npos; at = helpers.find(token, at)) {
        helpers.replace(at, token.size(), std::to_string(target));
    }
    const std::string text = std::string("#version 430\n#define HALF ") + (half ? "1" : "0") + "\nlayout(local_size_x = 8, local_size_y = 8) in;\n" + helpers + source;
    const GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
    if (!shader) {
        return 0;
    }
    const GLchar* sources[] = { text.c_str() };
    glShaderSource(shader, 1, sources, nullptr);
    glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    GLuint program = 0;
    if (compiled == GL_TRUE) {
        program = glCreateProgram();
        glAttachShader(program, shader);
        glLinkProgram(program);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (linked != GL_TRUE) {
            glDeleteProgram(program);
            program = 0;
        }
    }
    glDeleteShader(shader);

    return program;
}

GLenum
imageFormat(const LiveGlTexture& texture)
{
    return texture.half ? GL_RGBA16F : GL_RGBA32F;
}

// The format a program writes a texture through, as kHalfBitsSource declares it.
GLenum
writeFormat(const LiveGlTexture& texture)
{
    return texture.half ? GL_RGBA16UI : GL_RGBA32F;
}

HgiTextureHandle
heldTexture(const HdStTextureObjectSharedPtr& object,
            bool udim)
{
    // The registry and this hold the object; a third holder is a material's texture handle.
    if (!object || (object.use_count() <= 2) || !object->IsValid()) {
        return HgiTextureHandle();
    }
    if (udim) {
        const HdStUdimTextureObject* texture = dynamic_cast<const HdStUdimTextureObject*>(object.get());

        return texture ? texture->GetTexelTexture() : HgiTextureHandle();
    }
    const HdStUvTextureObject* texture = dynamic_cast<const HdStUvTextureObject*>(object.get());

    return texture ? texture->GetTexture() : HgiTextureHandle();
}

// Lookups whose identifier no material held a loaded texture under, which leaves the registry a new
// texture object to load at its next commit.
std::atomic<uint64_t> gLookupAllocations { 0 };

// The GL texture a material holds under identifier, or null.
HgiTextureHandle
heldLiveTexture(const HdStResourceRegistrySharedPtr& registry,
                const StormTextureBudget::LiveTextureIdentifier& identifier)
{
    const TfToken colorSpace(identifier.sourceColorSpace);
    std::unique_ptr<const HdStSubtextureIdentifier> subtexture;
    if (identifier.udim) {
        subtexture.reset(new HdStUdimSubtextureIdentifier(identifier.premultiplyAlpha, colorSpace));
    } else {
        subtexture.reset(new HdStAssetUvSubtextureIdentifier(identifier.flipVertically, identifier.premultiplyAlpha, colorSpace));
    }
#if PXR_VERSION >= 2603
    const HdStTextureIdentifier textureId(TfToken(identifier.filePath), std::move(subtexture), identifier.fallbackValue());
#else
    const HdStTextureIdentifier textureId(TfToken(identifier.filePath), std::move(subtexture));
#endif
    // OpenUSD offers no lookup that does not allocate: AllocateTextureObject() queues a new
    // identifier's object for loading. The identifiers come from the materials the engine holds now,
    // so they name objects those allocated already.
    const HdStTextureObjectSharedPtr object = registry->AllocateTextureObject(textureId, identifier.udim ? HdStTextureType::Udim : HdStTextureType::Uv);
    if (object && (object.use_count() <= 2) && !object->IsValid()) {
        gLookupAllocations.fetch_add(1, std::memory_order_relaxed);
    }
    const HgiTextureHandle texture = heldTexture(object, identifier.udim);
    HgiGLTexture* glTexture = texture ? dynamic_cast<HgiGLTexture*>(texture.Get()) : nullptr;

    return (glTexture && glTexture->GetTextureId()) ? texture : HgiTextureHandle();
}

bool
isLiveFormat(HgiFormat format)
{
    return (format == HgiFormatFloat32Vec4) || (format == HgiFormatFloat16Vec4);
}

// The image of texture, from heldLiveTexture(), at layer of a UDIM set.
LiveGlTexture
liveGlTexture(const HgiTextureHandle& texture,
              const StormTextureBudget::LiveTextureIdentifier& identifier,
              int layer)
{
    const HgiTextureDesc& desc = texture->GetDescriptor();
    LiveGlTexture live;
    live.id = static_cast<HgiGLTexture*>(texture.Get())->GetTextureId();
    live.layered = identifier.udim;
    live.layer = identifier.udim ? layer : 0;
    live.width = desc.dimensions[0];
    live.height = desc.dimensions[1];
    live.levels = std::max(1, int(desc.mipLevels));
    live.half = desc.format == HgiFormatFloat16Vec4;
    live.flip = !identifier.udim && identifier.flipVertically;
    live.premultiply = identifier.premultiplyAlpha;

    return live;
}

// The side of the square rewriteHeld() writes back; any will do.
const int kRewriteSize = 64;
const uint64_t kRewriteBytes = uint64_t(kRewriteSize) * kRewriteSize * 4 * sizeof(float);

RectI
rewriteRect(const LiveGlTexture& texture)
{
    return RectI(0, 0, std::min(kRewriteSize, texture.width), std::min(kRewriteSize, texture.height));
}

std::atomic<bool> gCountHostTexelsChanged { false };

std::atomic<uint64_t> gLookupsFound { 0 };
std::atomic<uint64_t> gLookupsUnrecorded { 0 };
std::atomic<uint64_t> gLookupsUnheld { 0 };
std::atomic<uint64_t> gLookupsMismatched { 0 };

uint64_t
steadyNs()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

#ifdef NATRON_HAVE_GPU
std::mutex gForcedRungMutex;
std::optional<gpu::GlHandoffPath> gForcedRung;

// A probe import's size; any will do.
const VkDeviceSize kProbeBytes = 4096;
#endif
} // anonymous namespace

void
applyStormPtexBudget(Hgi* hgi)
{
    if (!hgi) {
        return;
    }
    StormTextureBudget::noteCurrentGLContext();

    const EngineRegistry engine(hgi);
    if (engine.registry) {
        engine.registry->SetMemoryRequestForTextureType(HdStTextureType::Ptex, kStormPtexMemoryRequest);
    }
}

LiveGlTextures
stormLiveTextures(Hgi* hgi,
                  const std::string& renderInstanceId)
{
    std::shared_ptr<std::unique_ptr<EngineRegistry>> engine = std::make_shared<std::unique_ptr<EngineRegistry>>();

    return [hgi, renderInstanceId, engine](const std::string& uri, int layer, int width, int height) {
        std::vector<LiveGlTexture> textures;
        if (!hgi || renderInstanceId.empty()) {
            return textures;
        }
        bool recorded = false;
        bool held = false;
        for (const StormTextureBudget::LiveTextureIdentifier& identifier : StormTextureBudget::getLiveTextureIdentifiers(renderInstanceId, uri)) {
            if (identifier.udim != (layer >= 0)) {
                continue;
            }
            recorded = true;
            if (!*engine) {
                engine->reset(new EngineRegistry(hgi));
            }
            if (!(*engine)->registry) {
                return textures;
            }
            const HgiTextureHandle texture = heldLiveTexture((*engine)->registry, identifier);
            if (!texture) {
                continue;
            }
            held = true;
            const HgiTextureDesc& desc = texture->GetDescriptor();
            const bool shape = identifier.udim ? ((desc.type == HgiTextureType2DArray) && (layer < int(desc.layerCount))) : (desc.type == HgiTextureType2D);
            if (!isLiveFormat(desc.format) || !shape || (desc.dimensions[0] != width) || (desc.dimensions[1] != height)) {
                continue;
            }
            textures.push_back(liveGlTexture(texture, identifier, layer));
        }
        ++(!textures.empty() ? gLookupsFound : !recorded ? gLookupsUnrecorded
               : !held                                   ? gLookupsUnheld
                                                         : gLookupsMismatched);

        return textures;
    };
} // stormLiveTextures

StormLiveTextureLookups
getStormLiveTextureLookups()
{
    StormLiveTextureLookups lookups;
    lookups.found = gLookupsFound.load(std::memory_order_relaxed);
    lookups.unrecorded = gLookupsUnrecorded.load(std::memory_order_relaxed);
    lookups.unheld = gLookupsUnheld.load(std::memory_order_relaxed);
    lookups.mismatched = gLookupsMismatched.load(std::memory_order_relaxed);
    lookups.allocated = gLookupAllocations.load(std::memory_order_relaxed);

    return lookups;
}

std::vector<LiveGlTexture>
stormHeldLiveTextures(Hgi* hgi,
                      const std::string& renderInstanceId)
{
    std::vector<LiveGlTexture> textures;
    if (!hgi || renderInstanceId.empty()) {
        return textures;
    }
    const std::vector<StormTextureBudget::LiveTextureIdentifier> identifiers = StormTextureBudget::getLiveTextureIdentifiers(renderInstanceId, std::string());
    if (identifiers.empty()) {
        return textures;
    }
    const EngineRegistry engine(hgi);
    if (!engine.registry) {
        return textures;
    }
    for (const StormTextureBudget::LiveTextureIdentifier& identifier : identifiers) {
        const HgiTextureHandle texture = heldLiveTexture(engine.registry, identifier);
        if (!texture) {
            continue;
        }
        const HgiTextureDesc& desc = texture->GetDescriptor();
        if (!isLiveFormat(desc.format) || (desc.type != (identifier.udim ? HgiTextureType2DArray : HgiTextureType2D))) {
            continue;
        }
        const int layers = identifier.udim ? int(desc.layerCount) : 1;
        for (int layer = 0; layer < layers; ++layer) {
            textures.push_back(liveGlTexture(texture, identifier, layer));
        }
    }

    return textures;
} // stormHeldLiveTextures

struct LivePaintGl::Implementation {
    std::function<bool(const std::string&)> wants;
    std::function<void()> notify;
    std::atomic<uint64_t> readbacks { 0 };
    std::atomic<uint64_t> deviceDeliveries { 0 };
    std::atomic<uint64_t> hostDeliveries { 0 };
    std::atomic<uint64_t> strokeDeliveries { 0 };
    std::atomic<uint64_t> lastWrittenAtNs { 0 };
    std::atomic<uint64_t> finalSequence { 0 };
    std::atomic<uint64_t> finalWrittenAtNs { 0 };
    std::atomic<uint64_t> laidDeliveries { 0 };
    std::atomic<uint64_t> laidFromNs { 0 };
    std::atomic<uint64_t> hostTexelsChanged { 0 };
    std::atomic<uint64_t> hostChangedAtNs { 0 };
    std::atomic<uint64_t> chooseNs { 0 };
    std::atomic<uint64_t> importNs { 0 };
    std::atomic<uint64_t> waitNs { 0 };
    std::atomic<uint64_t> writeNs { 0 };
    std::atomic<uint64_t> mipsNs { 0 };
    mutable std::mutex rungMutex;
    std::string rung;
    std::string reason;

    bool programsTried = false;
    // Indexed by LiveGlTexture::half.
    GLuint box[2] = { 0, 0 };
    GLuint write[2] = { 0, 0 };
    int subscriber = 0;

#ifdef NATRON_HAVE_GPU
    struct Import {
        gpu::GpuDevice* device = nullptr;
        const gpu::GpuBuffer* buffer = nullptr;
        uint64_t generation = 0;
        // What GL may read of glBuffer.
        uint64_t bytes = 0;
        unsigned int glMemory = 0;
        unsigned int glBuffer = 0;
        uint64_t semaphoreGeneration = 0;
        unsigned int glReady = 0;
        unsigned int glDone = 0;
    };

    std::unique_ptr<gpu::GlExternal> gl;
    gpu::GpuDevice* device = nullptr;
    std::optional<gpu::GlHandoffPath> path;
    std::map<const Node*, Import> imports;
#endif

    bool programs()
    {
        if (!programsTried) {
            programsTried = true;
            for (int half = 0; half < 2; ++half) {
                box[half] = buildProgram(kBoxSource, half != 0, 1);
                write[half] = buildProgram(kWriteSource, half != 0, 0);
            }
        }

        return box[0] && box[1] && write[0] && write[1];
    }

    void releasePrograms()
    {
        for (GLuint* program : { &box[0], &box[1], &write[0], &write[1] }) {
            if (*program) {
                glDeleteProgram(*program);
                *program = 0;
            }
        }
        programsTried = false;
    }

    // Needs a PixelStoreState. The levels below the regions on the host, from what is read back.
    void rebuildOnHost(const MipTarget& target)
    {
        const LiveGlTexture& texture = target.texture;
        std::vector<RectI> regions = target.regions;
        std::vector<float> read;
        std::vector<float> texels;
        std::vector<uint16_t> halves;
        for (int level = 1; (level < texture.levels) && !regions.empty(); ++level) {
            std::vector<RectI> next;
            for (const MipBox& box : mipBoxes(regions, texture, level)) {
                const RectI& source = box.source;
                read.resize(std::size_t(source.width()) * std::size_t(source.height()) * 4);
                glGetTextureSubImage(texture.id, level - 1, source.x1, source.y1, texture.layered ? texture.layer : 0, source.width(), source.height(), 1, GL_RGBA, GL_FLOAT, GLsizei(read.size() * sizeof(float)), read.data());
                readbacks.fetch_add(1, std::memory_order_relaxed);
                const std::size_t sourceRow = std::size_t(source.width()) * 4;
                texels.resize(std::size_t(box.target.width()) * std::size_t(box.target.height()) * 4);
                float* to = texels.data();
                for (int y = box.target.y1; y < box.target.y2; ++y) {
                    const int y0 = 2 * y - source.y1;
                    const int y1 = std::min(2 * y + 1, source.y2 - 1) - source.y1;
                    for (int x = box.target.x1; x < box.target.x2; ++x, to += 4) {
                        const int x0 = 2 * x - source.x1;
                        const int x1 = std::min(2 * x + 1, source.x2 - 1) - source.x1;
                        const float* a = read.data() + std::size_t(y0) * sourceRow + std::size_t(x0) * 4;
                        const float* b = read.data() + std::size_t(y0) * sourceRow + std::size_t(x1) * 4;
                        const float* c = read.data() + std::size_t(y1) * sourceRow + std::size_t(x0) * 4;
                        const float* d = read.data() + std::size_t(y1) * sourceRow + std::size_t(x1) * 4;
                        for (int k = 0; k < 4; ++k) {
                            to[k] = 0.25f * (a[k] + b[k] + c[k] + d[k]);
                        }
                    }
                }
                writeLevelFromHost(texture, level, box.target, texels.data(), halves);
                next.push_back(box.target);
            }
            regions.swap(next);
        }
    }

    // Needs a PixelStoreState. After every write, so that a box reads all of them.
    void rebuildMips(const std::vector<MipTarget>& targets)
    {
        if (targets.empty()) {
            return;
        }
        if (!programs()) {
            for (const MipTarget& target : targets) {
                rebuildOnHost(target);
            }

            return;
        }
        GLint current = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &current);
        for (const MipTarget& target : targets) {
            const LiveGlTexture& texture = target.texture;
            const GLuint program = box[texture.half ? 1 : 0];
            glUseProgram(program);
            const GLint region = glGetUniformLocation(program, "region");
            const GLint sourceEnd = glGetUniformLocation(program, "sourceEnd");
            std::vector<RectI> regions = target.regions;
            for (int level = 1; (level < texture.levels) && !regions.empty(); ++level) {
                glBindImageTexture(0, texture.id, level - 1, GL_FALSE, texture.layered ? texture.layer : 0, GL_READ_ONLY, imageFormat(texture));
                glBindImageTexture(1, texture.id, level, GL_FALSE, texture.layered ? texture.layer : 0, GL_WRITE_ONLY, writeFormat(texture));
                std::vector<RectI> next;
                // Boxes of one level write apart: their sources are disjoint and on even texels.
                for (const MipBox& box : mipBoxes(regions, texture, level)) {
                    glUniform4i(region, box.target.x1, box.target.y1, box.target.x2, box.target.y2);
                    glUniform2i(sourceEnd, box.source.x2, box.source.y2);
                    glDispatchCompute(GLuint((box.target.width() + 7) / 8), GLuint((box.target.height() + 7) / 8), 1);
                    next.push_back(box.target);
                }
                glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
                regions.swap(next);
            }
        }
        glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
        glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F);
        glBindImageTexture(1, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F);
        glUseProgram(GLuint(current));
    }

    // Needs a PixelStoreState. rect's rows bottom-up from texels, rowLength texels apart.
    void writeFromHost(const float* texels,
                       int rowLength,
                       const RectI& rect,
                       const LiveGlTexture& texture,
                       std::vector<MipTarget>& mips,
                       std::vector<float>& scratch,
                       std::vector<uint16_t>& halves)
    {
        const std::size_t rowFloats = std::size_t(rect.width()) * 4;
        scratch.resize(rowFloats * std::size_t(rect.height()));
        for (int row = 0; row < rect.height(); ++row) {
            const float* from = texels + std::size_t(texture.flip ? (rect.height() - 1 - row) : row) * std::size_t(rowLength) * 4;
            float* to = scratch.data() + std::size_t(row) * rowFloats;
            std::copy(from, from + rowFloats, to);
            if (texture.premultiply) {
                for (std::size_t x = 0; x < rowFloats; x += 4) {
                    to[x] *= to[x + 3];
                    to[x + 1] *= to[x + 3];
                    to[x + 2] *= to[x + 3];
                }
            }
        }
        const RectI written = writtenRect(texture, rect);
        if (gCountHostTexelsChanged.load(std::memory_order_relaxed)) {
            countChanged(texture, written, scratch);
        }
        writeLevelFromHost(texture, 0, written, scratch.data(), halves);
        addMipRegion(mips, texture, written);
    }

    // Needs a PixelStoreState. Counts the texels of rect, bottom-up in the texture, that texels, as
    // written to it, change.
    void countChanged(const LiveGlTexture& texture,
                      const RectI& rect,
                      const std::vector<float>& texels)
    {
        const std::size_t count = std::size_t(rect.width()) * std::size_t(rect.height());
        uint64_t changed = 0;
        if (texture.half) {
            std::vector<uint16_t> held(count * 4);
            glGetTextureSubImage(texture.id, 0, rect.x1, rect.y1, texture.layered ? texture.layer : 0, rect.width(), rect.height(), 1, GL_RGBA, GL_HALF_FLOAT, GLsizei(held.size() * sizeof(uint16_t)), held.data());
            for (std::size_t i = 0; i < count; ++i) {
                for (std::size_t k = 0; k < 4; ++k) {
                    if (held[i * 4 + k] != halfBits(texels[i * 4 + k])) {
                        ++changed;
                        break;
                    }
                }
            }
        } else {
            std::vector<float> held(count * 4);
            glGetTextureSubImage(texture.id, 0, rect.x1, rect.y1, texture.layered ? texture.layer : 0, rect.width(), rect.height(), 1, GL_RGBA, GL_FLOAT, GLsizei(held.size() * sizeof(float)), held.data());
            for (std::size_t i = 0; i < count; ++i) {
                if (std::memcmp(held.data() + i * 4, texels.data() + i * 4, 4 * sizeof(float)) != 0) {
                    ++changed;
                }
            }
        }
        if (changed) {
            hostTexelsChanged.fetch_add(changed, std::memory_order_relaxed);
            hostChangedAtNs.store(steadyNs(), std::memory_order_relaxed);
        }
    }

    /**
     * Needs a PixelStoreState and buffer bound as GL_PIXEL_UNPACK_BUFFER. rect's rows bottom-up from
     * offset bytes into buffer, rowLength texels apart. False when the texels need premultiplying and
     * the context cannot run the pass. A half texture is written by the pass where it runs, rounded
     * as the host rounds, and so is any with wantPass.
     **/
    bool writeFromBuffer(GLuint buffer,
                         uint64_t offset,
                         int rowLength,
                         const RectI& rect,
                         const LiveGlTexture& texture,
                         std::vector<MipTarget>& mips,
                         bool wantPass = false)
    {
        const RectI written = writtenRect(texture, rect);
        const bool pass = (texture.premultiply || texture.half || wantPass) && programs();
        if (texture.premultiply && !pass) {
            return false;
        }
        if (pass) {
            GLint current = 0;
            glGetIntegerv(GL_CURRENT_PROGRAM, &current);
            const GLuint program = write[texture.half ? 1 : 0];
            glUseProgram(program);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffer);
            glBindImageTexture(0, texture.id, 0, GL_FALSE, texture.layered ? texture.layer : 0, GL_WRITE_ONLY, writeFormat(texture));
            glUniform4i(glGetUniformLocation(program, "region"), written.x1, written.y1, written.width(), written.height());
            glUniform1ui(glGetUniformLocation(program, "first"), GLuint(offset / sizeof(float)));
            glUniform1i(glGetUniformLocation(program, "rowLength"), rowLength);
            glUniform1i(glGetUniformLocation(program, "flip"), texture.flip ? 1 : 0);
            glUniform1i(glGetUniformLocation(program, "premultiply"), texture.premultiply ? 1 : 0);
            glDispatchCompute(GLuint((written.width() + 7) / 8), GLuint((written.height() + 7) / 8), 1);
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
            glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
            glUseProgram(GLuint(current));
        } else {
            glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
            if (!texture.flip) {
                writeLevel(texture, 0, written, reinterpret_cast<const void*>(uintptr_t(offset)));
            } else {
                // Unpacking has no negative row stride: a row at a time, the first one last.
                for (int row = 0; row < rect.height(); ++row) {
                    const int y = written.y2 - 1 - row;
                    const uint64_t at = offset + uint64_t(row) * uint64_t(rowLength) * 4 * sizeof(float);
                    writeLevel(texture, 0, RectI(written.x1, y, written.x2, y + 1), reinterpret_cast<const void*>(uintptr_t(at)));
                }
            }
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        }
        addMipRegion(mips, texture, written);

        return true;
    }

    // Writes a delivery in host memory; false when it holds none.
    bool writeHostDelivery(const LivePaintFeed::Delivery& delivery,
                           const LiveGlTextures& textures)
    {
        if (!delivery.host) {
            return false;
        }
        std::vector<MipTarget> mips;
        const PixelStoreState pixelStore;
        std::vector<float> scratch;
        std::vector<uint16_t> halves;
        const std::size_t floats = delivery.host->size();
        for (const LivePaintFeed::Upload& upload : delivery.uploads) {
            const std::size_t first = std::size_t(upload.offset / sizeof(float));
            const std::size_t last = first + (std::size_t(upload.rect.height() - 1) * std::size_t(upload.rowLength) + std::size_t(upload.rect.width())) * 4;
            if (upload.rect.isNull() || (last > floats)) {
                continue;
            }
            for (const LiveGlTexture& texture : textures(upload.uri, upload.layer, upload.width, upload.height)) {
                writeFromHost(delivery.host->data() + first, upload.rowLength, upload.rect, texture, mips, scratch, halves);
            }
        }
        rebuildMips(mips);

        return true;
    }

    // Writes the first texels of each texture back over themselves, as bits.
    void rewriteFromHost(const std::vector<LiveGlTexture>& textures)
    {
        const PixelStoreState pixelStore;
        std::vector<char> texels(std::size_t(kRewriteSize) * std::size_t(kRewriteSize) * 4 * sizeof(float));
        for (const LiveGlTexture& texture : textures) {
            const RectI rect = rewriteRect(texture);
            const GLenum type = texture.half ? GL_HALF_FLOAT : GL_FLOAT;
            glGetTextureSubImage(texture.id, 0, rect.x1, rect.y1, texture.layered ? texture.layer : 0, rect.width(), rect.height(), 1, GL_RGBA, type, GLsizei(texels.size()), texels.data());
            writeLevel(texture, 0, rect, texels.data(), type);
        }
    }

    // As rewriteFromHost(), through buffer, kRewriteBytes long.
    void rewriteFromBuffer(const std::vector<LiveGlTexture>& textures,
                           GLuint buffer)
    {
        const PixelStoreState pixelStore;
        std::vector<MipTarget> mips;
        for (const LiveGlTexture& texture : textures) {
            const RectI rect = rewriteRect(texture);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
            glGetTextureSubImage(texture.id, 0, rect.x1, rect.y1, texture.layered ? texture.layer : 0, rect.width(), rect.height(), 1, GL_RGBA, GL_FLOAT, GLsizei(kRewriteBytes), nullptr);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            // What the texture holds is flipped and premultiplied already, and its levels follow it.
            LiveGlTexture held = texture;
            held.flip = false;
            held.premultiply = false;
            held.levels = 1;
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
            (void)writeFromBuffer(buffer, 0, rect.width(), rect, held, mips, texture.premultiply);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        }
    }

    void noteWritten(const LivePaintFeed::Delivery& delivery)
    {
        bool ofStroke = !delivery.afterStroke;
#ifdef NATRON_HAVE_GPU
        ofStroke = ofStroke && !delivery.lastOfStroke;
#endif
        if (ofStroke) {
            strokeDeliveries.fetch_add(1, std::memory_order_relaxed);
        }
        if (delivery.last) {
            lastWrittenAtNs.store(steadyNs(), std::memory_order_relaxed);
        }
        if (delivery.finalSequence) {
            finalWrittenAtNs.store(steadyNs(), std::memory_order_relaxed);
            finalSequence.store(delivery.finalSequence, std::memory_order_relaxed);
        }
        if (delivery.laid) {
            laidDeliveries.fetch_add(1, std::memory_order_relaxed);
            if (delivery.laidFromNs > laidFromNs.load(std::memory_order_relaxed)) {
                laidFromNs.store(delivery.laidFromNs, std::memory_order_relaxed);
            }
        }
    }

    void setRung(const std::string& name,
                 const std::string& why)
    {
        std::lock_guard<std::mutex> lock(rungMutex);
        rung = name;
        reason = why;
    }

#ifdef NATRON_HAVE_GPU
    void choose(gpu::GpuDevice& on,
                const ProcLoader& loader);
    LivePaintFeed::Consumed consumeOne(LivePaintFeed::Delivery& delivery,
                                       const LiveGlTextures& textures,
                                       const ProcLoader& loader);
    void forgetImport(const Node* node);
    void releaseImport(Import& import);
#endif
};

#ifdef NATRON_HAVE_GPU
void
LivePaintGl::Implementation::choose(gpu::GpuDevice& on,
                                    const ProcLoader& loader)
{
    std::optional<gpu::GlHandoffPath> forced;
    {
        std::lock_guard<std::mutex> lock(gForcedRungMutex);
        forced = gForcedRung;
    }
    std::string prefix;
    if (!forced) {
        const char* env = std::getenv("NATRON_VIEWER_HANDOFF");
        std::string value = env ? std::string(env) : std::string();
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        // The viewer's "cpu" refuses its own hand-off; live paint still has to reach the texture.
        forced = (value == "cpu") ? std::optional<gpu::GlHandoffPath>(gpu::GlHandoffPath::Readback) : gpu::parseOverride(env);
        if (forced) {
            prefix = "NATRON_VIEWER_HANDOFF=" + value;
        }
    } else {
        prefix = std::string("NATRON_VIEWER_HANDOFF=") + gpu::overrideName(*forced);
    }
    const gpu::GlHandoffPath first = forced.value_or(gpu::GlHandoffPath::ZeroCopy);
    device = &on;
    path = gpu::GlHandoffPath::Readback;
    std::string why;
    if (first != gpu::GlHandoffPath::Readback) {
        gpu::GlInteropCaps caps;
        gpu::GpuStatus s = gl ? gpu::GpuStatus() : gpu::GlExternal::load(loader, gl);
        if (s) {
            s = gpu::GlInterop::probe(on, loader, caps);
        }
        if (!s) {
            why = "GL interop unavailable: " + s.message;
        } else {
            const gpu::GlHandoffChoice choice = gpu::chooseHandoffPath(caps, first, [&](gpu::GlHandoffPath tried) -> gpu::GpuStatus {
                if (tried == gpu::GlHandoffPath::Readback) {
                    return {};
                }
                gpu::GpuBuffer buffer;
                gpu::GpuStatus built = gpu::GpuBuffer::createExportable(on, kProbeBytes + gpu::GlExternal::kImportSlackBytes, gpu::kGpuBufferDefaultUsage, buffer);
                unsigned int glMemory = 0;
                unsigned int glBuffer = 0;
                if (built) {
                    built = gl->importBuffer(on, buffer, kProbeBytes, &glMemory, &glBuffer);
                }
                gl->deleteBuffer(&glMemory, &glBuffer);
                VkSemaphore semaphore = VK_NULL_HANDLE;
                unsigned int glSemaphore = 0;
                if (built && (tried == gpu::GlHandoffPath::ZeroCopy)) {
                    built = gpu::createExportableSemaphore(on, &semaphore);
                    if (built) {
                        built = gl->importSemaphore(on, semaphore, &glSemaphore);
                    }
                }
                gl->deleteSemaphore(&glSemaphore);
                if (semaphore != VK_NULL_HANDLE) {
                    vkDestroySemaphore(on.device(), semaphore, nullptr);
                }

                return built;
            });
            why = choice.reasons;
            if (choice.lost) {
                why = "device lost while building the GL interop";
            } else if (choice.path) {
                path = choice.path;
            }
        }
    }
    LivePaintFeed::instance().setPath(subscriber, path);
    setRung(gpu::overrideName(*path), prefix + ((prefix.empty() || why.empty()) ? "" : "; ") + why);
} // LivePaintGl::Implementation::choose

void
LivePaintGl::Implementation::releaseImport(Import& import)
{
    if (gl) {
        gl->deleteBuffer(&import.glMemory, &import.glBuffer);
        gl->deleteSemaphore(&import.glReady);
        gl->deleteSemaphore(&import.glDone);
    }
    import = Import();
}

void
LivePaintGl::Implementation::forgetImport(const Node* node)
{
    const std::map<const Node*, Import>::iterator found = imports.find(node);
    if (found == imports.end()) {
        return;
    }
    releaseImport(found->second);
    imports.erase(found);
}

LivePaintFeed::Consumed
LivePaintGl::Implementation::consumeOne(LivePaintFeed::Delivery& delivery,
                                        const LiveGlTextures& textures,
                                        const ProcLoader& loader)
{
    LivePaintFeed::Consumed consumed;
    // Adds the time since at to counter, and restarts at.
    std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now();
    const auto charge = [&at](std::atomic<uint64_t>& counter) {
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        counter.fetch_add((uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now - at).count(), std::memory_order_relaxed);
        at = now;
    };
    if (delivery.device && (!path || (device != delivery.device))) {
        choose(*delivery.device, loader);
        consumed.path = path;
        charge(chooseNs);
    }
    if (!delivery.path) {
        consumed.failed = !writeHostDelivery(delivery, textures);
        charge(writeNs);

        return consumed;
    }

    // A delivery made for a rung this context has since left.
    if (!gl || (path == gpu::GlHandoffPath::Readback) || (device != delivery.device) || !delivery.buffer) {
        consumed.failed = true;
        consumed.path = path;

        return consumed;
    }
    Import& import = imports[delivery.node];
    gpu::GpuStatus s;
    if ((import.device != delivery.device) || (import.buffer != delivery.buffer) || (import.generation != delivery.generation) || !import.glBuffer) {
        // The painter let the buffer go after this delivery was made; the pages are composed again.
        if (!delivery.buffer || !*delivery.buffer || (delivery.buffer->size() <= gpu::GlExternal::kImportSlackBytes)) {
            releaseImport(import);
            imports.erase(delivery.node);
            consumed.failed = true;

            return consumed;
        }
        gl->deleteBuffer(&import.glMemory, &import.glBuffer);
        import.device = delivery.device;
        import.buffer = delivery.buffer;
        import.generation = delivery.generation;
        import.bytes = delivery.buffer->size() - gpu::GlExternal::kImportSlackBytes;
        s = gl->importBuffer(*delivery.device, *delivery.buffer, import.bytes, &import.glMemory, &import.glBuffer);
    }
    const bool zeroCopy = delivery.path == gpu::GlHandoffPath::ZeroCopy;
    if (s && zeroCopy && ((import.semaphoreGeneration != delivery.semaphoreGeneration) || !import.glReady || !import.glDone)) {
        gl->deleteSemaphore(&import.glReady);
        gl->deleteSemaphore(&import.glDone);
        import.semaphoreGeneration = delivery.semaphoreGeneration;
        s = gl->importSemaphore(*delivery.device, delivery.ready, &import.glReady);
        if (s) {
            s = gl->importSemaphore(*delivery.device, delivery.done, &import.glDone);
        }
    }
    charge(importNs);
    // GL holds its own references to what it imported: the painter may let them go from here.
    delivery.lease.reset();
    // A compose that failed once submitted never signals ready, and work the device abandoned may
    // never finish: GL must not wait for either.
    const bool unreachable = delivery.device->isLost() || delivery.device->hasAbandonedWork()
        || (delivery.composeFailed && delivery.composeFailed->load(std::memory_order_acquire));
    if (s && unreachable) {
        s = gpu::GpuStatus { VK_ERROR_DEVICE_LOST, "live paint: the compose failed after it was submitted" };
    }
    if (s && zeroCopy && delivery.waitReady) {
        const unsigned int buffers[] = { import.glBuffer };
        s = gl->wait(import.glReady, buffers);
    }
    charge(waitNs);
    std::vector<MipTarget> mips;
    if (s) {
        const PixelStoreState pixelStore;
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, import.glBuffer);
        const uint64_t bytes = import.bytes;
        bool written = true;
        for (const LivePaintFeed::Upload& upload : delivery.uploads) {
            const uint64_t last = upload.offset + (uint64_t(upload.rect.height() - 1) * uint64_t(upload.rowLength) + uint64_t(upload.rect.width())) * 4 * sizeof(float);
            if (upload.rect.isNull() || (last > bytes)) {
                continue;
            }
            for (const LiveGlTexture& texture : textures(upload.uri, upload.layer, upload.width, upload.height)) {
                written = writeFromBuffer(import.glBuffer, upload.offset, upload.rowLength, upload.rect, texture, mips) && written;
            }
        }
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        s = written ? gl->error("live paint upload") : gpu::GpuStatus { VK_ERROR_FEATURE_NOT_PRESENT, "the context cannot premultiply on the GPU" };
        // Hands the buffer back before the mip levels, which do not read it.
        if (s && zeroCopy) {
            s = gl->signal(import.glDone, import.glBuffer);
            consumed.signalled = s.ok();
        } else if (s) {
            s = gl->finish();
        }
        charge(writeNs);
        if (s) {
            rebuildMips(mips);
            charge(mipsNs);
        }
    }
    if (!s) {
        // A wait queued on a semaphore the device will not signal would hold glFinish() forever.
        if (!unreachable) {
            (void)gl->finish();
        }
        releaseImport(import);
        imports.erase(delivery.node);
        const bool lost = gpu::isDeviceLost(s);
        path = (lost || (delivery.path != gpu::GlHandoffPath::ZeroCopy)) ? gpu::GlHandoffPath::Readback : gpu::GlHandoffPath::ZeroCopyHostSync;
        setRung(gpu::overrideName(*path), std::string(gpu::overrideName(*delivery.path)) + " failed: " + s.message);
        consumed.failed = true;
        consumed.signalled = false;
        consumed.path = path;
    }

    return consumed;
} // LivePaintGl::Implementation::consumeOne
#endif // NATRON_HAVE_GPU

LivePaintGl::LivePaintGl(std::function<bool(const std::string& uri)> wants,
                         std::function<void()> notify)
    : _imp(new Implementation)
{
    _imp->wants = std::move(wants);
    _imp->notify = std::move(notify);
    _imp->subscriber = LivePaintFeed::instance().subscribe(_imp->wants, _imp->notify);
}

LivePaintGl::~LivePaintGl()
{
    LivePaintFeed::instance().unsubscribe(_imp->subscriber);
}

bool
LivePaintGl::pending() const
{
    return LivePaintFeed::instance().pending(_imp->subscriber);
}

void
LivePaintGl::consume(const LiveGlTextures& textures,
                     const ProcLoader& loader)
{
#ifdef NATRON_HAVE_GPU
    LivePaintFeed::instance().consume(
        _imp->subscriber, [this, &textures, &loader](LivePaintFeed::Delivery& delivery) {
            const bool onDevice = bool(delivery.path);
            const LivePaintFeed::Consumed consumed = _imp->consumeOne(delivery, textures, loader);
            if (!consumed.failed) {
                ++(onDevice ? _imp->deviceDeliveries : _imp->hostDeliveries);
                _imp->noteWritten(delivery);
            }

            return consumed; },
        [this](const Node* node) { _imp->forgetImport(node); });
#else
    (void)loader;
    LivePaintFeed::instance().consume(_imp->subscriber, [this, &textures](const LivePaintFeed::Delivery& delivery) {
        LivePaintFeed::Consumed consumed;
        consumed.failed = !_imp->writeHostDelivery(delivery, textures);
        if (!consumed.failed) {
            ++_imp->hostDeliveries;
            _imp->noteWritten(delivery);
        }

        return consumed;
    });
#endif
}

void
LivePaintGl::warm(const ProcLoader& loader)
{
    (void)_imp->programs();
#ifdef NATRON_HAVE_GPU
    if (_imp->path) {
        return;
    }
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
    const std::shared_ptr<void> hold = (gpu && gpu->isAvailable()) ? gpu->holdRuntime() : std::shared_ptr<void>();
    gpu::GpuRuntime* runtime = hold ? gpu->runtime() : nullptr;
    if (runtime && !runtime->isLost()) {
        const std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now();
        _imp->choose(runtime->device(), loader);
        _imp->chooseNs.fetch_add((uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - at).count(),
                                 std::memory_order_relaxed);
    }
#else
    (void)loader;
#endif
}

std::size_t
LivePaintGl::rewriteHeld(const std::vector<LiveGlTexture>& textures)
{
#ifdef NATRON_HAVE_GPU
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
    const std::shared_ptr<void> hold = (gpu && gpu->isAvailable()) ? gpu->holdRuntime() : std::shared_ptr<void>();
    gpu::GpuRuntime* runtime = hold ? gpu->runtime() : nullptr;

    return rewriteHeld(textures, (runtime && !runtime->isLost()) ? &runtime->device() : nullptr);
#else
    _imp->rewriteFromHost(textures);

    return textures.size();
#endif
}

#ifdef NATRON_HAVE_GPU
std::size_t
LivePaintGl::rewriteHeld(const std::vector<LiveGlTexture>& textures,
                         gpu::GpuDevice* device)
{
    if (textures.empty()) {
        return 0;
    }
    const bool imports = device && (device == _imp->device) && _imp->gl && _imp->path && (*_imp->path != gpu::GlHandoffPath::Readback) && !device->isLost()
        && !device->hasAbandonedWork();
    if (imports) {
        gpu::GpuBuffer buffer;
        gpu::GpuStatus s = gpu::GpuBuffer::createExportable(*device, kRewriteBytes + gpu::GlExternal::kImportSlackBytes, gpu::kGpuBufferDefaultUsage, buffer);
        unsigned int glMemory = 0;
        unsigned int glBuffer = 0;
        if (s) {
            s = _imp->gl->importBuffer(*device, buffer, kRewriteBytes, &glMemory, &glBuffer);
        }
        if (s) {
            _imp->rewriteFromBuffer(textures, glBuffer);
            if (*_imp->path == gpu::GlHandoffPath::ZeroCopyHostSync) {
                (void)_imp->gl->finish();
            }
        }
        _imp->gl->deleteBuffer(&glMemory, &glBuffer);
        if (s) {
            return textures.size();
        }
    }
    _imp->rewriteFromHost(textures);

    return textures.size();
}
#endif

LivePaintGl::ConsumeTimes
LivePaintGl::consumeTimes() const
{
    ConsumeTimes times;
    times.chooseNs = _imp->chooseNs.load(std::memory_order_relaxed);
    times.importNs = _imp->importNs.load(std::memory_order_relaxed);
    times.waitNs = _imp->waitNs.load(std::memory_order_relaxed);
    times.writeNs = _imp->writeNs.load(std::memory_order_relaxed);
    times.mipsNs = _imp->mipsNs.load(std::memory_order_relaxed);

    return times;
}

#ifdef NATRON_HAVE_GPU
void
LivePaintGl::prepare(gpu::GpuDevice& device,
                     const ProcLoader& loader)
{
    _imp->choose(device, loader);
}

void
LivePaintGl::setForcedRungForTests(std::optional<gpu::GlHandoffPath> path)
{
    std::lock_guard<std::mutex> lock(gForcedRungMutex);

    gForcedRung = path;
}
#endif

void
LivePaintGl::releaseGL()
{
    _imp->releasePrograms();
#ifdef NATRON_HAVE_GPU
    if (_imp->gl) {
        if (!_imp->device || (!_imp->device->isLost() && !_imp->device->hasAbandonedWork())) {
            (void)_imp->gl->finish();
        }
        for (std::pair<const Node* const, Implementation::Import>& import : _imp->imports) {
            _imp->releaseImport(import.second);
        }
    }
    _imp->imports.clear();
    _imp->gl.reset();
    _imp->device = nullptr;
    _imp->path.reset();
    // A later context chooses again, from deliveries in host memory until then.
    LivePaintFeed::instance().setPath(_imp->subscriber, std::nullopt);
    _imp->setRung(std::string(), std::string());
#endif
}

std::string
LivePaintGl::rung() const
{
    std::lock_guard<std::mutex> lock(_imp->rungMutex);

    return _imp->rung;
}

std::string
LivePaintGl::rungReason() const
{
    std::lock_guard<std::mutex> lock(_imp->rungMutex);

    return _imp->reason;
}

uint64_t
LivePaintGl::readbacks() const
{
    return _imp->readbacks.load(std::memory_order_relaxed);
}

uint64_t
LivePaintGl::deviceDeliveries() const
{
    return _imp->deviceDeliveries.load(std::memory_order_relaxed);
}

uint64_t
LivePaintGl::hostDeliveries() const
{
    return _imp->hostDeliveries.load(std::memory_order_relaxed);
}

uint64_t
LivePaintGl::strokeDeliveries() const
{
    return _imp->strokeDeliveries.load(std::memory_order_relaxed);
}

uint64_t
LivePaintGl::lastDeliveryWrittenAtNs() const
{
    return _imp->lastWrittenAtNs.load(std::memory_order_relaxed);
}

uint64_t
LivePaintGl::lastFinalSequence() const
{
    return _imp->finalSequence.load(std::memory_order_relaxed);
}

uint64_t
LivePaintGl::lastFinalWrittenAtNs() const
{
    return _imp->finalWrittenAtNs.load(std::memory_order_relaxed);
}

uint64_t
LivePaintGl::laidDeliveries() const
{
    return _imp->laidDeliveries.load(std::memory_order_relaxed);
}

uint64_t
LivePaintGl::laidFromNs() const
{
    return _imp->laidFromNs.load(std::memory_order_relaxed);
}

void
LivePaintGl::setCountHostTexelsChanged(bool count)
{
    gCountHostTexelsChanged.store(count, std::memory_order_relaxed);
}

bool
LivePaintGl::countsHostTexelsChanged()
{
    return gCountHostTexelsChanged.load(std::memory_order_relaxed);
}

uint64_t
LivePaintGl::hostTexelsChanged() const
{
    return _imp->hostTexelsChanged.load(std::memory_order_relaxed);
}

uint64_t
LivePaintGl::hostTexelsChangedAtNs() const
{
    return _imp->hostChangedAtNs.load(std::memory_order_relaxed);
}

NATRON_NAMESPACE_EXIT
