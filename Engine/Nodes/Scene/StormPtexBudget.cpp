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

#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/StormTextureBudget.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <numeric>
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

// Texels a patch rewrote in one level of a texture, rows as GL holds them; texels is empty when not kept.
struct MipRegion {
    RectI rect;
    std::vector<float> texels;
};

// The regions patched into one image of a texture with mip levels, which its levels below must follow.
struct MipTarget {
    HgiTextureHandle texture;
    GLuint id = 0;
    bool layered = false;
    int layer = 0;
    int width = 0;
    int height = 0;
    int levels = 1;
    std::vector<MipRegion> regions;
};

void
writeLevel(const MipTarget& target,
           int level,
           const RectI& rect,
           const float* texels)
{
    if (target.layered) {
        glTextureSubImage3D(target.id, level, rect.x1, rect.y1, target.layer, rect.width(), rect.height(), 1, GL_RGBA, GL_FLOAT, texels);
    } else {
        glTextureSubImage2D(target.id, level, rect.x1, rect.y1, rect.width(), rect.height(), GL_RGBA, GL_FLOAT, texels);
    }
}

/**
 * Rebuilds the levels below level 0 of target where its regions changed, each level a 2x2 box
 * of the one above as GenerateMipMaps() makes it, instead of regenerating every level of every
 * layer: a 4K float texture's chain is hundreds of MiB, rebuilt for each few dabs. A region whose
 * rectangle is not on even texels, or that meets another, reads the level above back from the GPU,
 * as its texels alone do not hold every 2x2 box it touches.
 **/
void
rebuildMipRegions(MipTarget& target)
{
    std::vector<MipRegion> regions;
    regions.swap(target.regions);
    for (int level = 1; (level < target.levels) && !regions.empty(); ++level) {
        const int sourceWidth = std::max(1, target.width >> (level - 1));
        const int sourceHeight = std::max(1, target.height >> (level - 1));
        const int width = std::max(1, target.width >> level);
        const int height = std::max(1, target.height >> level);
        std::vector<RectI> aligned(regions.size());
        for (std::size_t i = 0; i < regions.size(); ++i) {
            const RectI& rect = regions[i].rect;
            aligned[i] = RectI(rect.x1 - (rect.x1 & 1), rect.y1 - (rect.y1 & 1), std::min(sourceWidth, rect.x2 + (rect.x2 & 1)), std::min(sourceHeight, rect.y2 + (rect.y2 & 1)));
        }
        // Regions whose boxes meet are rebuilt together, from what the level above holds after all of them.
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

        std::vector<MipRegion> next;
        std::vector<float> read;
        for (std::size_t i = 0; i < regions.size(); ++i) {
            if (root(i) != i) {
                continue;
            }
            RectI source = aligned[i];
            std::size_t members = 0;
            for (std::size_t j = 0; j < regions.size(); ++j) {
                if (root(j) == i) {
                    source.merge(aligned[j]);
                    ++members;
                }
            }
            const float* from = nullptr;
            if ((members == 1) && (regions[i].rect == source) && !regions[i].texels.empty()) {
                from = regions[i].texels.data();
            } else {
                read.resize(std::size_t(source.width()) * std::size_t(source.height()) * 4);
                glGetTextureSubImage(target.id, level - 1, source.x1, source.y1, target.layered ? target.layer : 0, source.width(), source.height(), 1, GL_RGBA, GL_FLOAT, GLsizei(read.size() * sizeof(float)), read.data());
                from = read.data();
            }
            MipRegion region;
            region.rect = RectI(source.x1 / 2, source.y1 / 2, std::min(width, (source.x2 + 1) / 2), std::min(height, (source.y2 + 1) / 2));
            if (region.rect.isNull()) {
                continue;
            }
            const std::size_t sourceRow = std::size_t(source.width()) * 4;
            region.texels.resize(std::size_t(region.rect.width()) * std::size_t(region.rect.height()) * 4);
            float* to = region.texels.data();
            for (int y = region.rect.y1; y < region.rect.y2; ++y) {
                const int y0 = 2 * y - source.y1;
                const int y1 = std::min(2 * y + 1, source.y2 - 1) - source.y1;
                for (int x = region.rect.x1; x < region.rect.x2; ++x, to += 4) {
                    const int x0 = 2 * x - source.x1;
                    const int x1 = std::min(2 * x + 1, source.x2 - 1) - source.x1;
                    const float* a = from + std::size_t(y0) * sourceRow + std::size_t(x0) * 4;
                    const float* b = from + std::size_t(y0) * sourceRow + std::size_t(x1) * 4;
                    const float* c = from + std::size_t(y1) * sourceRow + std::size_t(x0) * 4;
                    const float* d = from + std::size_t(y1) * sourceRow + std::size_t(x1) * 4;
                    for (int k = 0; k < 4; ++k) {
                        to[k] = 0.25f * (a[k] + b[k] + c[k] + d[k]);
                    }
                }
            }
            writeLevel(target, level, region.rect, region.texels.data());
            next.push_back(std::move(region));
        }
        regions.swap(next);
    }
} // rebuildMipRegions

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

void
uploadLiveTexturePatches(Hgi* hgi,
                         const std::string& renderInstanceId,
                         const std::vector<LiveTexturePatch>& patches)
{
    if (!hgi || patches.empty() || renderInstanceId.empty()) {
        return;
    }
    std::unique_ptr<EngineRegistry> engine;
    std::unique_ptr<PixelStoreState> pixelStore;
    std::vector<MipTarget> mipTargets;
    std::vector<float> texels;

    for (const LiveTexturePatch& patch : patches) {
        const RectI& rect = patch.rect;
        if (!patch.rgba || (rect.x1 < 0) || (rect.y1 < 0) || (rect.x2 > patch.width) || (rect.y2 > patch.height) || (rect.x1 >= rect.x2) || (rect.y1 >= rect.y2)) {
            continue;
        }
        const std::size_t rowFloats = std::size_t(rect.width()) * 4;
        if (patch.rgba->size() != rowFloats * std::size_t(rect.height())) {
            continue;
        }
        for (const StormTextureBudget::LiveTextureIdentifier& identifier : StormTextureBudget::getLiveTextureIdentifiers(renderInstanceId, patch.uri)) {
            if (identifier.udim != (patch.layer >= 0)) {
                continue;
            }
            if (!engine) {
                engine.reset(new EngineRegistry(hgi));
            }
            if (!engine->registry) {
                return;
            }
            const TfToken colorSpace(identifier.sourceColorSpace);
            std::unique_ptr<const HdStSubtextureIdentifier> subtexture;
            if (identifier.udim) {
                subtexture.reset(new HdStUdimSubtextureIdentifier(identifier.premultiplyAlpha, colorSpace));
            } else {
                subtexture.reset(new HdStAssetUvSubtextureIdentifier(identifier.flipVertically, identifier.premultiplyAlpha, colorSpace));
            }
            const HdStTextureIdentifier textureId(TfToken(identifier.filePath), std::move(subtexture));
            const HgiTextureHandle texture = heldTexture(engine->registry->AllocateTextureObject(textureId, identifier.udim ? HdStTextureType::Udim : HdStTextureType::Uv), identifier.udim);
            HgiGLTexture* glTexture = texture ? dynamic_cast<HgiGLTexture*>(texture.Get()) : nullptr;
            if (!glTexture || !glTexture->GetTextureId()) {
                continue;
            }
            const HgiTextureDesc& desc = texture->GetDescriptor();
            const bool format = (desc.format == HgiFormatFloat32Vec4) || (desc.format == HgiFormatFloat16Vec4);
            const bool shape = identifier.udim ? ((desc.type == HgiTextureType2DArray) && (patch.layer < int(desc.layerCount))) : (desc.type == HgiTextureType2D);
            if (!format || !shape || (desc.dimensions[0] != patch.width) || (desc.dimensions[1] != patch.height)) {
                continue;
            }

            // Storm reads a flipped texture's rows top-down.
            const bool flip = !identifier.udim && identifier.flipVertically;
            texels.resize(patch.rgba->size());
            for (int row = 0; row < rect.height(); ++row) {
                const float* from = patch.rgba->data() + std::size_t(flip ? (rect.height() - 1 - row) : row) * rowFloats;
                float* to = texels.data() + std::size_t(row) * rowFloats;
                std::copy(from, from + rowFloats, to);
                if (identifier.premultiplyAlpha) {
                    for (std::size_t x = 0; x < rowFloats; x += 4) {
                        to[x] *= to[x + 3];
                        to[x + 1] *= to[x + 3];
                        to[x + 2] *= to[x + 3];
                    }
                }
            }
            const GLint y = flip ? (patch.height - rect.y2) : rect.y1;
            if (!pixelStore) {
                pixelStore.reset(new PixelStoreState);
            }
            MipTarget image;
            image.texture = texture;
            image.id = glTexture->GetTextureId();
            image.layered = identifier.udim;
            image.layer = identifier.udim ? patch.layer : 0;
            image.width = patch.width;
            image.height = patch.height;
            image.levels = int(desc.mipLevels);
            const RectI written(rect.x1, y, rect.x2, y + rect.height());
            writeLevel(image, 0, written, texels.data());
            if (image.levels <= 1) {
                continue;
            }
            std::vector<MipTarget>::iterator target = std::find_if(mipTargets.begin(), mipTargets.end(), [&image](const MipTarget& other) {
                return (other.texture == image.texture) && (other.layer == image.layer);
            });
            if (target == mipTargets.end()) {
                mipTargets.push_back(image);
                target = mipTargets.end() - 1;
            }
            MipRegion region;
            region.rect = written;
            region.texels = texels;
            target->regions.push_back(std::move(region));
        }
    }
    // After every patch, so that a region read back from the level above holds all of them.
    for (MipTarget& target : mipTargets) {
        rebuildMipRegions(target);
    }
} // uploadLiveTexturePatches

NATRON_NAMESPACE_EXIT
