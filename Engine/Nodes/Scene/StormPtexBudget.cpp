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
#include <pxr/imaging/hgi/blitCmds.h>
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

// GL state the uploads set, given back as found: Storm and the viewer set it for themselves.
class UnpackState {
public:
    UnpackState()
    {
        for (std::size_t i = 0; i < kCount; ++i) {
            glGetIntegerv(kNames[i], &_values[i]);
        }
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &_buffer);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        for (std::size_t i = 1; i < kCount; ++i) {
            glPixelStorei(kNames[i], 0);
        }
    }

    ~UnpackState()
    {
        for (std::size_t i = 0; i < kCount; ++i) {
            glPixelStorei(kNames[i], _values[i]);
        }
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)_buffer);
    }

private:
    static const std::size_t kCount = 6;
    static constexpr GLenum kNames[kCount] = { GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS, GL_UNPACK_IMAGE_HEIGHT, GL_UNPACK_SKIP_IMAGES };
    GLint _values[kCount] = {};
    GLint _buffer = 0;
};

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
    std::unique_ptr<UnpackState> unpack;
    std::vector<HgiTextureHandle> written;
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
            if (!unpack) {
                unpack.reset(new UnpackState);
            }
            if (identifier.udim) {
                glTextureSubImage3D(glTexture->GetTextureId(), 0, rect.x1, y, patch.layer, rect.width(), rect.height(), 1, GL_RGBA, GL_FLOAT, texels.data());
            } else {
                glTextureSubImage2D(glTexture->GetTextureId(), 0, rect.x1, y, rect.width(), rect.height(), GL_RGBA, GL_FLOAT, texels.data());
            }
            if ((desc.mipLevels > 1) && (std::find(written.begin(), written.end(), texture) == written.end())) {
                written.push_back(texture);
            }
        }
    }
    unpack.reset();
    if (written.empty()) {
        return;
    }
    HgiBlitCmdsUniquePtr blit = hgi->CreateBlitCmds();
    for (const HgiTextureHandle& texture : written) {
        blit->GenerateMipMaps(texture);
    }
    hgi->SubmitCmds(blit.get());
} // uploadLiveTexturePatches

NATRON_NAMESPACE_EXIT
