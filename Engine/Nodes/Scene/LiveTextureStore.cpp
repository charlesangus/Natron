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

#include "LiveTextureStore.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <list>
#include <new>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

#include <QtCore/QCoreApplication>
#include <QtCore/QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/LargeBuffer.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/Nodes/Scene/LiveTextureOiio/LiveTextureFile.h"
#include "Engine/Nodes/Scene/LiveTextureSharedMemory.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/TexelPages.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectI.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {
using NatronLiveTexture::kHeaderSize;

template <typename PIX>
void
copyRow(const Image::ReadAccess& access,
        const RectI& rect,
        int y,
        int numComps,
        float scale,
        bool premultiplied,
        float* row)
{
    for (int x = rect.x1; x < rect.x2; ++x, row += 4) {
        const PIX* pix = reinterpret_cast<const PIX*>(access.pixelAt(x, y));
        if (!pix) {
            row[0] = row[1] = row[2] = row[3] = 0.f;
            continue;
        }
        switch (numComps) {
        case 1:
            // An alpha-only image: its one channel is the first, which scalar inputs read. A
            // premultiplied delivery is composited by its alpha, and a plane without one covers fully.
            row[0] = row[1] = row[2] = pix[0] * scale;
            row[3] = premultiplied ? 1.f : row[0];
            break;
        case 2:
            row[0] = pix[0] * scale;
            row[1] = pix[1] * scale;
            row[2] = 0.f;
            row[3] = 1.f;
            break;
        case 3:
            row[0] = pix[0] * scale;
            row[1] = pix[1] * scale;
            row[2] = pix[2] * scale;
            row[3] = 1.f;
            break;
        default: {
            // Natron's images are premultiplied, a UsdUVTexture's are not: Storm multiplies the
            // colour by the alpha the material's opacity reads, so it is divided out here.
            const float alpha = pix[3] * scale;
            // The reciprocal of a subnormal alpha is infinite, and would turn a zero colour to NaN.
            const float unpremult = (!premultiplied && (alpha >= std::numeric_limits<float>::min())) ? (1.f / alpha) : 1.f;
            row[0] = pix[0] * scale * unpremult;
            row[1] = pix[1] * scale * unpremult;
            row[2] = pix[2] * scale * unpremult;
            row[3] = alpha;
            break;
        }
        }
    }
}

/**
 * Straight colour is undefined where the alpha is 0, and Storm's bilinear and mipmap filtering
 * blends it into the edge texels it averages with: left black, it darkens every soft or
 * antialiased edge. Texels with no alpha within kTransparentFillBand texels (counting diagonal
 * steps as one, as a mip level's square footprint does) of one with an alpha take the colour of
 * their neighbours one step nearer, weighted by alpha next to the covered texels, in time linear in
 * the texels. Farther texels, texels with an alpha, and every alpha are left as rendered.
 **/
template <typename RowAt>
void
fillTransparentColour(int width,
                      int height,
                      const RowAt& rowAt)
{
    const unsigned char unreached = std::numeric_limits<unsigned char>::max();
    std::vector<unsigned char> distance(std::size_t(width) * std::size_t(height), unreached);
    bool anyTransparent = false;

    for (int y = 0; y < height; ++y) {
        const float* row = rowAt(y);
        for (int x = 0; x < width; ++x) {
            if (row[4 * x + 3] > 0.f) {
                distance[std::size_t(y) * std::size_t(width) + std::size_t(x)] = 0;
            } else {
                anyTransparent = true;
            }
        }
    }
    if (!anyTransparent) {
        return;
    }

    const auto texelAt = [&](std::size_t i) {
        return rowAt(int(i / std::size_t(width))) + 4 * (i % std::size_t(width));
    };
    std::vector<std::size_t> frontier;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = std::size_t(y) * std::size_t(width) + std::size_t(x);
            if (distance[i] != 0) {
                continue;
            }
            bool bordersTransparent = false;
            for (int ny = std::max(y - 1, 0); ny <= std::min(y + 1, height - 1) && !bordersTransparent; ++ny) {
                for (int nx = std::max(x - 1, 0); nx <= std::min(x + 1, width - 1); ++nx) {
                    if (distance[std::size_t(ny) * std::size_t(width) + std::size_t(nx)] == unreached) {
                        bordersTransparent = true;
                        break;
                    }
                }
            }
            if (bordersTransparent) {
                frontier.push_back(i);
            }
        }
    }

    std::vector<std::size_t> next;
    for (int d = 1; (d <= LiveTextureBuffer::kTransparentFillBand) && !frontier.empty(); ++d) {
        next.clear();
        for (std::size_t i : frontier) {
            const int x = int(i % std::size_t(width));
            const int y = int(i / std::size_t(width));
            for (int ny = std::max(y - 1, 0); ny <= std::min(y + 1, height - 1); ++ny) {
                for (int nx = std::max(x - 1, 0); nx <= std::min(x + 1, width - 1); ++nx) {
                    const std::size_t n = std::size_t(ny) * std::size_t(width) + std::size_t(nx);
                    if (distance[n] == unreached) {
                        distance[n] = (unsigned char)d;
                        next.push_back(n);
                    }
                }
            }
        }
        for (std::size_t n : next) {
            const int x = int(n % std::size_t(width));
            const int y = int(n / std::size_t(width));
            float sum[4] = { 0.f, 0.f, 0.f, 0.f };
            for (int ny = std::max(y - 1, 0); ny <= std::min(y + 1, height - 1); ++ny) {
                for (int nx = std::max(x - 1, 0); nx <= std::min(x + 1, width - 1); ++nx) {
                    const std::size_t i = std::size_t(ny) * std::size_t(width) + std::size_t(nx);
                    if (distance[i] != d - 1) {
                        continue;
                    }
                    const float* nearer = texelAt(i);
                    const float weight = (d == 1) ? nearer[3] : 1.f;
                    sum[0] += nearer[0] * weight;
                    sum[1] += nearer[1] * weight;
                    sum[2] += nearer[2] * weight;
                    sum[3] += weight;
                }
            }
            if (sum[3] > 0.f) {
                float* texel = texelAt(n);
                texel[0] = sum[0] / sum[3];
                texel[1] = sum[1] / sum[3];
                texel[2] = sum[2] / sum[3];
            }
        }
        frontier.swap(next);
    }
} // fillTransparentColour

void
fillTransparentColour(LiveTextureBuffer& buffer)
{
    fillTransparentColour(buffer.getWidth(), buffer.getHeight(), [&buffer](int y) { return buffer.getRow(y); });
}

// The URI names no view and the layers that hold it are not per view, so a texture has one.
const ViewIdx kLiveTextureView(0);

// Failure messages kept for getFailure().
const std::size_t kMaxFailures = 256;

std::string
fallbackWarning(const std::string& uri,
                const std::string& failure)
{
    return "The live texture " + uri + " shows the missing-texture colour, magenta: " + failure + ".";
}

// natron://<node>/<layer>?v=<hash>, whose reader knows the node by the name it gave it.
std::string
nodeNameOfUri(const std::string& uri)
{
    const std::size_t start = std::strlen(kLiveTextureScheme "://");
    const std::size_t end = uri.rfind('/');

    return ((end == std::string::npos) || (end <= start)) ? uri : uri.substr(start, end - start);
}

std::string
megabytes(std::size_t bytes)
{
    char text[64];

    std::snprintf(text, sizeof(text), "%.1f MB", double(bytes) / (1024. * 1024.));

    return text;
}

std::string
noRoomMessage(const std::string& uri,
              std::size_t needed,
              std::size_t available)
{
    return "The live texture " + nodeNameOfUri(uri) + " needs " + megabytes(needed) + " of shared memory (" + LiveTextureSharedMemory::directory()
        + ") to reach the renderer and only " + megabytes(available) + " is free: the render stops. Free space or make the image smaller to render it";
}

/**
 * The texture of source at frame, or of its UDIM tile when tile is not 0. format receives the
 * format the texture was to span when it could be told, so a stand-in can be of its size. A tile
 * whose format cannot be told sets untiledFormat to the source's format outside any tile, when
 * that can be told.
 **/
LiveTextureBufferConstPtr
renderSource(const LiveTextureSource& source,
             double frame,
             ViewIdx view,
             int tile,
             RectI* format,
             RectI* untiledFormat,
             RectI* held,
             const AbortableRenderInfoPtr& abortInfo,
             std::string* failure)
{
    NodePtr node = source.node.lock();

    if (!node || !node->isActivated()) {
        *failure = "the node " + source.nodeName + " that feeds it no longer exists";

        return LiveTextureBufferConstPtr();
    }
    // A disabled node shows its pass-through input, as the engine renders it, but the render
    // below declines a disabled node. A source authored while the node was enabled can be
    // rendered after it is disabled, and disabling can be animated.
    node = resolveDisabledNode(node, frame);
    if (!node || !node->isActivated()) {
        *failure = "the node " + source.nodeName + " that feeds it is disabled and passes no input through";

        return LiveTextureBufferConstPtr();
    }
    char frameText[32];
    std::snprintf(frameText, sizeof(frameText), "%g", frame);
    const std::string what = node->getFullyQualifiedName() + (tile ? " for UDIM tile " + std::to_string(tile) : std::string()) + " at frame " + frameText;
    const RenderContextPtr context = tile ? RenderContext::Builder().set(RenderContextName::udimTile(), RenderContextValue(std::int64_t(tile))).build() : RenderContextPtr();
    LiveTextureWindow window;
    if (tile) {
        // A tile spans its format exactly: texture coordinates pick the tile, so no transform can
        // map them into an overscan. The format is the one the source has under the tile.
        bool hasFormat;
        {
            ActionContextScope underTile(true, context);
            hasFormat = getNodeImageWindow(node, frame, view, &window.format, &window.window);
        }
        if (!hasFormat) {
            LiveTextureWindow untiled;
            if (getNodeImageWindow(node, frame, view, &untiled.format, &untiled.window)) {
                *untiledFormat = untiled.format;
            }
            *failure = what + " has no format";

            return LiveTextureBufferConstPtr();
        }
        window.window = window.format;
    } else {
        // The texture holds the whole window its layer authored texture coordinates for: the
        // format with the overscan around it, transparent black where the image does not reach.
        window = source.getWindow(frame);
        if (window.isNull() && !getNodeImageWindow(node, frame, view, &window.format, &window.window)) {
            *failure = what + " could not be rendered";

            return LiveTextureBufferConstPtr();
        }
    }
    *format = window.format;
    *held = window.window;
    RectI rect;
    ImagePtr image;
    ImageLayerDesc plane = ImageLayerDesc::getRGBAComponents();
    if (!source.layer.empty() && (source.layer != plane.getLayerID())) {
        std::list<ImageLayerDesc> available;
        {
            ActionContextScope underTile((bool)context, context);
            node->getEffectInstance()->getAvailableLayers(frame, view, -1, &available);
        }
        const std::list<ImageLayerDesc>::const_iterator found = std::find_if(available.begin(), available.end(), [&source](const ImageLayerDesc& candidate) {
            return candidate.getLayerID() == source.layer;
        });
        if (found == available.end()) {
            *failure = what + " has no plane " + source.layer;

            return LiveTextureBufferConstPtr();
        }
        plane = *found;
    }
    const bool rendered = renderNodeImageOverWindow(node, frame, view, plane, window.window, &image, &rect, context, abortInfo);
    if (!rendered || (image && rect.isNull())) {
        *failure = what + " could not be rendered";

        return LiveTextureBufferConstPtr();
    }
    const std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(window.window.width(), window.window.height());
    if (!buffer) {
        *failure = "the image of " + what + " is too large to hold";

        return LiveTextureBufferConstPtr();
    }
    if (!image) {
        return buffer;
    }
    const int numComps = (int)image->getComponentsCount();
    Image::ReadAccess access(image.get());
    for (int y = rect.y1; y < rect.y2; ++y) {
        float* row = buffer->getRow(y - window.window.y1) + std::size_t(rect.x1 - window.window.x1) * 4;
        switch (image->getBitDepth()) {
        case eImageBitDepthByte:
            copyRow<unsigned char>(access, rect, y, numComps, 1.f / 255.f, source.premultiplied, row);
            break;
        case eImageBitDepthShort:
            copyRow<unsigned short>(access, rect, y, numComps, 1.f / 65535.f, source.premultiplied, row);
            break;
        case eImageBitDepthFloat:
            copyRow<float>(access, rect, y, numComps, 1.f, source.premultiplied, row);
            break;
        default:
            *failure = "the image of " + what + " has a bit depth live textures do not read";

            return LiveTextureBufferConstPtr();
        }
    }
    // Only RGBA colour is unpremultiplied, and an alpha-only image's colour is its alpha.
    if ((numComps >= 4) && !source.premultiplied) {
        fillTransparentColour(*buffer);
    }

    return buffer;
} // renderSource

// Storm reads every tile of a set at the size of the first, so a stand-in for that one keeps the
// size the tile would have had, when it is known.
LiveTextureBufferConstPtr
makeMagenta(const RectI& format)
{
    std::shared_ptr<LiveTextureBuffer> buffer = format.isNull() ? std::shared_ptr<LiveTextureBuffer>() : LiveTextureBuffer::create(format.width(), format.height());

    if (!buffer) {
        buffer = LiveTextureBuffer::create(1, 1);
    }
    if (!buffer) {
        return buffer;
    }
    for (int y = 0; y < buffer->getHeight(); ++y) {
        float* row = buffer->getRow(y);
        for (int x = 0; x < buffer->getWidth(); ++x, row += 4) {
            std::copy(kLiveTextureMissingColour, kLiveTextureMissingColour + 4, row);
        }
    }

    return buffer;
}

/**
 * One texture prepare() makes: a source's single texture, tile 0, or one tile of its UDIM set.
 **/
struct PrepareJob {
    const LiveTextureSource* source = nullptr;
    std::string uri;
    std::string setUri;
    int tile = 0;
};

LiveTextureOrigin
makeOrigin(const PrepareJob& job,
           double frame,
           const RectI& window)
{
    const LiveTextureSource& source = *job.source;
    LiveTextureOrigin origin;

    origin.node = source.node.lock().get();
    origin.contentHash = source.getOriginHash(frame);
    origin.layer = source.layer;
    origin.premultiplied = source.premultiplied;
    // A frame's version names its image whatever frame rendered it.
    origin.varying = source.varying && !source.frameVersions;
    origin.frame = source.getSourceFrame(frame);
    origin.tile = job.tile;
    origin.window = window;
    if (job.tile) {
        origin.setUri = job.setUri;
        for (int tile : source.getTiles(frame)) {
            if (tile <= LiveTextureSource::kLastUsdUdimTile) {
                origin.setTiles.push_back(tile);
            }
        }
    }

    return origin;
}

std::vector<PrepareJob>
makeJobs(const LiveTextureSourceList& sources,
         double frame)
{
    std::vector<PrepareJob> jobs;

    for (const LiveTextureSource& source : sources) {
        PrepareJob job;
        job.source = &source;
        job.setUri = source.getUri(frame);
        if (!source.isUdim()) {
            job.uri = job.setUri;
            jobs.push_back(job);
            continue;
        }
        for (int tile : source.getTiles(frame)) {
            job.tile = tile;
            job.uri = source.getTileUri(frame, tile);
            jobs.push_back(job);
        }
    }

    return jobs;
}

/**
 * What the tile of job shows at frame, by source, layer, tile, frame and tile version, 0 when its
 * source no longer exists. Walks the graph upstream of the source.
 **/
U64
makeTileKey(const PrepareJob& job,
            double frame)
{
    const LiveTextureSource& source = *job.source;
    const NodePtr node = source.node.lock();

    if (!node) {
        return 0;
    }
    const double sourceFrame = source.getSourceFrame(frame);
    ContentHasher h;
    h.appendString(source.nodeName);
    h.appendString(source.layer);
    h.appendBool(source.premultiplied);
    h.appendI64(job.tile);
    // A frame-varying image changes with the frame where its version does not.
    h.appendDouble(source.varying ? sourceFrame : 0.);
    h.appendU64(udimTileVersion(node, job.tile, sourceFrame, kLiveTextureView));

    return h.finalize();
}

std::string
joinTiles(const std::vector<int>& tiles)
{
    std::string text;

    for (int tile : tiles) {
        text += (text.empty() ? "" : ", ") + std::to_string(tile);
    }

    return text;
}
} // anonymous namespace

std::shared_ptr<LiveTextureBuffer>
LiveTextureBuffer::create(int width,
                          int height)
{
    if ((width <= 0) || (height <= 0)) {
        return std::shared_ptr<LiveTextureBuffer>();
    }
    const std::size_t numFloats = std::size_t(width) * std::size_t(height) * 4;
    if (numFloats > (std::numeric_limits<std::size_t>::max() - kHeaderSize) / sizeof(float)) {
        return std::shared_ptr<LiveTextureBuffer>();
    }
    const std::size_t byteSize = kHeaderSize + numFloats * sizeof(float);
    char* bytes = static_cast<char*>(LargeBuffer::allocate(byteSize));
    if (!bytes) {
        return std::shared_ptr<LiveTextureBuffer>();
    }
    NatronLiveTexture::writeHeader(bytes, width, height);

    std::shared_ptr<LiveTextureBuffer> buffer(new LiveTextureBuffer());
    buffer->_bytes = std::shared_ptr<const char>(bytes, [byteSize](const char* p) { LargeBuffer::release(const_cast<char*>(p), byteSize); });
    buffer->_byteSize = byteSize;
    buffer->_pixels = reinterpret_cast<float*>(bytes + kHeaderSize);
    buffer->_width = width;
    buffer->_height = height;
    std::fill(buffer->_pixels, buffer->_pixels + numFloats, 0.f);

    return buffer;
}

std::shared_ptr<const LiveTextureBuffer>
LiveTextureBuffer::fromFile(const std::shared_ptr<const char>& bytes,
                            std::size_t byteSize,
                            int width,
                            int height,
                            const std::string& filePath)
{
    std::shared_ptr<LiveTextureBuffer> buffer(new LiveTextureBuffer());

    buffer->_bytes = bytes;
    buffer->_byteSize = byteSize;
    // Only the const accessors can reach it, through the const pointer returned.
    buffer->_pixels = reinterpret_cast<float*>(const_cast<char*>(bytes.get()) + kHeaderSize);
    buffer->_width = width;
    buffer->_height = height;
    buffer->_filePath = filePath;

    return buffer;
}

float*
LiveTextureBuffer::getRow(int y)
{
    return _pixels + std::size_t(y) * std::size_t(_width) * 4;
}

const float*
LiveTextureBuffer::getRow(int y) const
{
    return _pixels + std::size_t(y) * std::size_t(_width) * 4;
}

bool
LiveTextureBuffer::parse(const char* bytes,
                         std::size_t size,
                         int* width,
                         int* height,
                         const float** pixels)
{
    int parsedWidth = 0;
    int parsedHeight = 0;

    if (!NatronLiveTexture::readHeader(bytes, size, &parsedWidth, &parsedHeight)
        || ((size - kHeaderSize) / sizeof(float) / 4 / std::size_t(parsedWidth) < std::size_t(parsedHeight))) {
        return false;
    }
    *width = parsedWidth;
    *height = parsedHeight;
    *pixels = reinterpret_cast<const float*>(bytes + kHeaderSize);

    return true;
}

static std::size_t
lensMapIndex(const std::vector<LiveTextureLensMap>& lensMaps,
             double frame)
{
    std::size_t index = 0;
    while ((index + 1 < lensMaps.size()) && (lensMaps[index + 1].frame <= frame)) {
        ++index;
    }

    return index;
}

const SceneLensMapBake::Request*
LiveTextureSource::getLensMap(double frame) const
{
    if ((kind != eKindLensMap) || lensMaps.empty()) {
        return nullptr;
    }

    return lensMaps[lensMapIndex(lensMaps, frame)].request.get();
}

double
LiveTextureSource::getSourceFrame(double frame) const
{
    if (kind == eKindLensMap) {
        return lensMaps.empty() ? frame : lensMaps[lensMapIndex(lensMaps, frame)].frame;
    }
    const double first = std::ceil(firstFrame);
    const double last = std::max(first, std::floor(lastFrame));

    return std::min(last, std::max(first, std::floor(frame)));
}

U64
LiveTextureSource::getOriginHash(double frame) const
{
    const double index = getRecordedIndex(frame);

    if (!frameVersions || (index < 0.) || (index >= (double)frameVersions->size())) {
        return contentHash;
    }

    return (*frameVersions)[(std::size_t)index];
}

U64
LiveTextureSource::getVersion(double frame) const
{
    if (!varying && tiles.empty()) {
        return contentHash;
    }
    const double index = getRecordedIndex(frame);
    const bool keyed = frameVersions && (index >= 0.) && (index < (double)frameVersions->size());
    ContentHasher h;
    if (keyed) {
        // Apart from contentHash's, so that no frame's version is ever a per-frame one's.
        h.appendString("frame version");
        h.appendU64((*frameVersions)[(std::size_t)index]);
    } else {
        h.appendU64(contentHash);
        if (varying) {
            h.appendDouble(getSourceFrame(frame));
        }
    }
    // Storm keeps a set it has loaded under its URI, so a set of other tiles needs another.
    const std::vector<int>& tilesAtFrame = getTiles(frame);
    h.appendU64(tilesAtFrame.size());
    for (int tile : tilesAtFrame) {
        h.appendI64(tile);
    }

    return h.finalize();
}

std::string
LiveTextureSource::getUri(double frame) const
{
    if (kind == eKindLensMap) {
        const SceneLensMapBake::Request* request = getLensMap(frame);

        return request ? SceneLensMapBake::getUri(*request) : std::string();
    }
    return makeUri(nodeName, tiles.empty() ? layer : layer + "." kLiveTextureUdimToken, getVersion(frame), premultiplied);
}

std::string
LiveTextureSource::getTileUri(double frame,
                              int tile) const
{
    return makeUri(nodeName, layer + "." + std::to_string(tile), getVersion(frame), premultiplied);
}

const std::vector<int>&
LiveTextureSource::getTiles(double frame) const
{
    const double index = getRecordedIndex(frame);

    if (!frameTiles || (index < 0.) || (index >= (double)frameTiles->size())) {
        return tiles;
    }

    return (*frameTiles)[(std::size_t)index];
}

std::vector<int>
LiveTextureSource::getTilesBeyondUsd(double frame) const
{
    const std::vector<int>& tilesAtFrame = getTiles(frame);

    return std::vector<int>(std::upper_bound(tilesAtFrame.begin(), tilesAtFrame.end(), kLastUsdUdimTile), tilesAtFrame.end());
}

std::string
LiveTextureSource::getTilesBeyondUsdWarning(double frame) const
{
    const std::vector<int> beyond = getTilesBeyondUsd(frame);

    if (beyond.empty()) {
        return std::string();
    }

    return "The UDIM tiles " + joinTiles(beyond) + " of the live texture " + getUri(frame) + " are above " + std::to_string(kLastUsdUdimTile)
        + ", the last tile USD looks for, and do not show.";
}

double
LiveTextureSource::getRecordedIndex(double frame) const
{
    return varying ? getSourceFrame(frame) - std::ceil(firstFrame) : 0.;
}

LiveTextureWindow
LiveTextureSource::getWindow(double frame) const
{
    if (kind == eKindLensMap) {
        const SceneLensMapBake::Request* request = getLensMap(frame);

        return request ? request->window : LiveTextureWindow();
    }
    const double index = getRecordedIndex(frame);

    if (!windows || (index < 0.) || (index >= (double)windows->size())) {
        return LiveTextureWindow();
    }

    return (*windows)[(std::size_t)index];
}

void
LiveTextureWindow::getUvTransform(double scale[2],
                                  double translation[2]) const
{
    if (isNull()) {
        scale[0] = scale[1] = 1.;
        translation[0] = translation[1] = 0.;

        return;
    }
    scale[0] = (double)format.width() / (double)window.width();
    scale[1] = (double)format.height() / (double)window.height();
    translation[0] = (double)(format.x1 - window.x1) / (double)window.width();
    translation[1] = (double)(format.y1 - window.y1) / (double)window.height();
}

std::string
LiveTextureSource::makeUri(const std::string& nodeName,
                           const std::string& layer,
                           U64 version,
                           bool premultiplied)
{
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)version);

    // The same image served both ways is two textures, which the store and Storm key by URI.
    return std::string(kLiveTextureScheme "://") + nodeName + "/" + layer + "?v=" + hex + (premultiplied ? "&premultiplied=1" : "");
}

LiveTextureStore::LiveTextureStore()
    : _byteBudget(0)
{
    PaintMemory::Versions versions;
    versions.residentBytes = [this]() { return getByteSize(); };
    versions.coldest = [this](std::uint64_t* used) {
        std::lock_guard<std::mutex> lock(_mutex);
        const std::list<std::string>::iterator use = coldestLocked();
        if (use == _uses.end()) {
            return false;
        }
        *used = _entries.find(*use)->second.used;

        return true;
    };
    versions.dropColdest = [this]() {
        LiveTextureBufferConstPtr dropped;
        std::lock_guard<std::mutex> lock(_mutex);
        const std::list<std::string>::iterator use = coldestLocked();
        if (use == _uses.end()) {
            return false;
        }
        const std::map<std::string, Entry>::iterator victim = _entries.find(*use);
        dropped = victim->second.buffer;
        eraseLocked(victim);

        return true;
    };
    PaintMemory::setVersions(versions);
}

LiveTextureStore::~LiveTextureStore()
{
    PaintMemory::setVersions(PaintMemory::Versions());
}

LiveTextureStore&
LiveTextureStore::instance()
{
    static LiveTextureStore store;

    return store;
}

void
LiveTextureStore::insert(const std::string& uri,
                         const LiveTextureBufferConstPtr& buffer)
{
    if (!buffer) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        insertLocked(uri, buffer, false);
        _failures.erase(uri);
        evictLocked();
    }
    (void)PaintMemory::balance();
}

void
LiveTextureStore::insertLocked(const std::string& uri,
                               const LiveTextureBufferConstPtr& buffer,
                               bool fallback,
                               const LiveTextureOrigin& origin)
{
    std::map<std::string, Entry>::iterator found = _entries.find(uri);
    if (found != _entries.end()) {
        eraseLocked(found);
    }
    _uses.push_front(uri);
    _noRoom.erase(uri);
    Entry& entry = _entries[uri];
    entry.buffer = buffer;
    entry.use = _uses.begin();
    entry.used = PaintMemory::now();
    entry.fallback = fallback;
    entry.origin = origin;
    if (++_bufferUses[buffer.get()] == 1) {
        _byteSize += buffer->getByteSize();
    }
}

void
LiveTextureStore::eraseLocked(std::map<std::string, Entry>::iterator entry)
{
    std::map<const LiveTextureBuffer*, int>::iterator uses = _bufferUses.find(entry->second.buffer.get());
    if ((uses != _bufferUses.end()) && (--uses->second == 0)) {
        _byteSize -= entry->second.buffer->getByteSize();
        _bufferUses.erase(uses);
    }
    _uses.erase(entry->second.use);
    _entries.erase(entry);
}

void
LiveTextureStore::replaceBufferLocked(std::map<std::string, Entry>::iterator entry,
                                      const LiveTextureBufferConstPtr& buffer)
{
    const LiveTextureBufferConstPtr old = entry->second.buffer;
    if (old == buffer) {
        return;
    }
    std::map<const LiveTextureBuffer*, int>::iterator uses = _bufferUses.find(old.get());
    if ((uses != _bufferUses.end()) && (--uses->second == 0)) {
        _byteSize -= old->getByteSize();
        _bufferUses.erase(uses);
        // The tile it held is reused from its file from now on.
        for (std::pair<const U64, std::weak_ptr<const LiveTextureBuffer>>& tile : _tiles) {
            if (tile.second.lock() == old) {
                tile.second = buffer;
            }
        }
    }
    entry->second.buffer = buffer;
    if (++_bufferUses[buffer.get()] == 1) {
        _byteSize += buffer->getByteSize();
    }
}

void
LiveTextureStore::setFailureLocked(const std::string& uri,
                                   const std::string& failure,
                                   const std::vector<int>& tiles)
{
    if (failure.empty()) {
        _failures.erase(uri);
        _failedTiles.erase(uri);

        return;
    }
    // A varying source's every frame and every edit has a URI of its own, most of which are never
    // tried again, so erasing on success alone would not bound this.
    if ((_failures.size() >= kMaxFailures) && (_failures.find(uri) == _failures.end())) {
        _failures.clear();
        _failedTiles.clear();
    }
    _failures[uri] = failure;
    if (tiles.empty()) {
        _failedTiles.erase(uri);
    } else {
        _failedTiles[uri] = tiles;
    }
}

void
LiveTextureStore::addFailureLocked(const std::string& uri,
                                   const std::string& failure,
                                   const std::vector<int>& tiles)
{
    if (failure.empty()) {
        return;
    }
    std::string joined = failure;
    std::vector<int> allTiles;
    const std::map<std::string, std::string>::const_iterator known = _failures.find(uri);
    if (known != _failures.end()) {
        joined = known->second;
        if (joined.find(failure) == std::string::npos) {
            joined += "; " + failure;
        }
        const std::map<std::string, std::vector<int>>::const_iterator knownTiles = _failedTiles.find(uri);
        if (knownTiles != _failedTiles.end()) {
            allTiles = knownTiles->second;
        }
    }
    for (int tile : tiles) {
        if (std::find(allTiles.begin(), allTiles.end(), tile) == allTiles.end()) {
            allTiles.push_back(tile);
        }
    }
    setFailureLocked(uri, joined, allTiles);
}

LiveTextureBufferConstPtr
LiveTextureStore::find(const std::string& uri)
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::map<std::string, Entry>::iterator found = _entries.find(uri);
    if (found == _entries.end()) {
        return LiveTextureBufferConstPtr();
    }
    touchLocked(found);

    return found->second.buffer;
}

bool
LiveTextureStore::contains(const std::string& uri) const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _entries.find(uri) != _entries.end();
}

void
LiveTextureStore::clear()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _entries.clear();
    _uses.clear();
    _failures.clear();
    _noRoom.clear();
    _failedTiles.clear();
    _lastPrepared.clear();
    _bufferUses.clear();
    _tiles.clear();
    _byteSize = 0;
}

void
LiveTextureStore::setByteBudget(std::size_t bytes)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _byteBudget = bytes;
    evictLocked();
}

std::size_t
LiveTextureStore::getByteBudget() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _byteBudget;
}

void
LiveTextureStore::setMaxConcurrentRenders(std::size_t renders)
{
    _maxConcurrentRenders = renders;
    _peakConcurrentRenders = 0;
}

std::size_t
LiveTextureStore::getMaxConcurrentRenders() const
{
    const std::size_t set = _maxConcurrentRenders.load();
    if (set != 0) {
        return set;
    }

    return std::max<std::size_t>(1, std::thread::hardware_concurrency());
}

std::size_t
LiveTextureStore::getPeakConcurrentRenders() const
{
    return _peakConcurrentRenders.load();
}

LiveTextureStore::Stats
LiveTextureStore::getStats() const
{
    Stats stats;
    stats.prepareCount = _prepareCount.load(std::memory_order_relaxed);
    stats.rendered = _renderedTiles.load(std::memory_order_relaxed);
    stats.heldRewrites = _heldRewrites.load(std::memory_order_relaxed);
    stats.heldRewritesUntargeted = _heldRewritesUntargeted.load(std::memory_order_relaxed);
    stats.heldTexturesWritten = _heldTexturesWritten.load(std::memory_order_relaxed);
    stats.pinWaits = _pinWaits.load(std::memory_order_relaxed);
    stats.pinWaitNs = _pinWaitNs.load(std::memory_order_relaxed);
    stats.pinWaitAborts = _pinWaitAborts.load(std::memory_order_relaxed);
    stats.lastPinWaitNs = _lastPinWaitNs.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(_mutex);
    std::set<const Node*> pinnedNodes;
    for (const std::pair<const std::pair<const Node*, U64>, Frozen>& pin : _pins) {
        pinnedNodes.insert(pin.first.first);
    }
    stats.pinnedNodes = pinnedNodes.size();
    stats.bytes = _byteSize;
    stats.versions = _entries.size();
    std::map<std::string, std::size_t> perKey;
    for (const std::pair<const std::string, Entry>& entry : _entries) {
        const std::size_t query = entry.first.find('?');
        const std::size_t count = ++perKey[entry.first.substr(0, query)];
        stats.maxVersionsPerKey = std::max(stats.maxVersionsPerKey, count);
    }

    return stats;
}

std::size_t
LiveTextureStore::getByteSize() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _byteSize;
}

void
LiveTextureStore::touchLocked(std::map<std::string, Entry>::iterator entry)
{
    _uses.splice(_uses.begin(), _uses, entry->second.use);
    entry->second.used = PaintMemory::now();
}

std::list<std::string>::iterator
LiveTextureStore::coldestLocked()
{
    // The most recent texture stays even over budget: it is the one about to be read. So do the
    // ones a frame on screen or being prepared reads: going over budget costs memory, while
    // dropping one shows Storm's fallback with nothing to say why. So do the ones a stroke paints
    // in place: the renderer holding one would miss every later dab.
    std::list<std::string>::iterator use = _uses.end();
    while (use != _uses.begin()) {
        --use;
        if (use == _uses.begin()) {
            break;
        }
        if ((_pinned.find(*use) != _pinned.end()) || (_lastPrepared.find(*use) != _lastPrepared.end())) {
            continue;
        }
        const std::map<std::string, Entry>::const_iterator entry = _entries.find(*use);
        if (entry == _entries.end()) {
            use = _uses.erase(use);
            continue;
        }
        if (isFrozenTargetLocked(entry->second)) {
            continue;
        }

        return use;
    }

    return _uses.end();
}

bool
LiveTextureStore::isFrozenTargetLocked(const Entry& entry) const
{
    if (!entry.origin.node || entry.fallback) {
        return false;
    }
    const std::map<const Node*, Frozen>::const_iterator frozen = _frozen.find(entry.origin.node);
    if ((frozen != _frozen.end()) && (frozen->second.contentHash == entry.origin.contentHash)) {
        return true;
    }

    return isPinnedLocked(entry.origin.node, entry.origin.contentHash);
}

bool
LiveTextureStore::isPinnedLocked(const Node* node,
                                 U64 contentHash) const
{
    for (std::map<std::pair<const Node*, U64>, Frozen>::const_iterator pin = _pins.lower_bound(std::make_pair(node, U64(0)));
         (pin != _pins.end()) && (pin->first.first == node); ++pin) {
        if (pin->second.contentHash == contentHash) {
            return true;
        }
    }

    return false;
}

LiveTextureStore::Frozen*
LiveTextureStore::heldLocked(const Node* node,
                             U64 generation)
{
    const std::map<const Node*, Frozen>::iterator frozen = _frozen.find(node);
    if ((frozen != _frozen.end()) && ((generation == 0) || (frozen->second.generation == generation))) {
        return &frozen->second;
    }
    if (generation == 0) {
        return nullptr;
    }
    const std::map<std::pair<const Node*, U64>, Frozen>::iterator pin = _pins.find(std::make_pair(node, generation));

    return (pin == _pins.end()) ? nullptr : &pin->second;
}

void
LiveTextureStore::evictLocked()
{
    for (;;) {
        const std::list<std::string>::iterator use = coldestLocked();
        if (use == _uses.end()) {
            return;
        }
        const std::map<std::string, Entry>::iterator victim = _entries.find(*use);
        bool drop = (_byteBudget != 0) && (_byteSize > _byteBudget);
        // Pages used before this texture spill first, which PaintMemory::balance() does once
        // this lock is let go: spilling writes files.
        if (!drop && (_byteSize + PaintMemory::pageBytes() > PaintMemory::limitBytes())) {
            std::uint64_t page = 0;
            drop = !PaintMemory::coldestPage(&page) || (victim->second.used < page);
        }
        if (!drop) {
            return;
        }
        eraseLocked(victim);
    }
}

void
LiveTextureStore::addConsumerLocked(const std::string& uri,
                                    const NodeWPtr& consumer)
{
    const std::map<std::string, Entry>::iterator found = _entries.find(uri);
    const NodePtr node = consumer.lock();

    if ((found == _entries.end()) || !node) {
        return;
    }
    std::vector<NodeWPtr>& consumers = found->second.consumers;
    const bool known = std::any_of(consumers.begin(), consumers.end(), [&node](const NodeWPtr& other) { return other.lock() == node; });
    if (!known) {
        consumers.push_back(consumer);
    }
}

// Returned rather than destroyed here: removing a large file from tmpfs frees its pages one by one,
// which no other texture's lookup should wait for.
std::vector<LiveTextureBufferConstPtr>
LiveTextureStore::releaseUnusedFilesLocked(const std::string& keptUri,
                                           std::size_t bytes)
{
    std::vector<LiveTextureBufferConstPtr> released;
    std::size_t freed = 0;
    std::list<std::string>::iterator use = _uses.end();

    while ((freed < bytes) && (use != _uses.begin())) {
        --use;
        const std::map<std::string, Entry>::iterator victim = _entries.find(*use);
        // A delegate's reference would keep the pages however many entries let go of them.
        if ((*use == keptUri) || (_pinned.find(*use) != _pinned.end()) || (_lastPrepared.find(*use) != _lastPrepared.end())
            || (victim == _entries.end()) || victim->second.buffer->getFilePath().empty() || (victim->second.buffer.use_count() > 1)) {
            continue;
        }
        freed += victim->second.buffer->getByteSize();
        released.push_back(victim->second.buffer);
        const std::list<std::string>::iterator next = std::next(use);
        eraseLocked(victim);
        use = next;
    }

    return released;
}

namespace {
std::function<bool()>&
exportAborted()
{
    thread_local std::function<bool()> aborted;

    return aborted;
}

const std::chrono::milliseconds kAbortPoll(10);
} // anonymous namespace

LiveTextureStore::ExportAbortScope::ExportAbortScope(const std::function<bool()>& aborted)
    : _outer(exportAborted())
{
    const std::function<bool()> outer = _outer;

    exportAborted() = outer ? std::function<bool()>([outer, aborted]() { return aborted() || outer(); }) : aborted;
}

LiveTextureStore::ExportAbortScope::~ExportAbortScope()
{
    exportAborted() = _outer;
}

std::function<bool()>
LiveTextureStore::currentExportAbort()
{
    return exportAborted();
}

LiveTextureBufferConstPtr
LiveTextureStore::exportToSharedMemory(const std::string& uri)
{
    // Ends the export on every way out, so callers waiting on the uri do not wait forever.
    class Exporting {
    public:
        Exporting(LiveTextureStore& store,
                  const std::string& uri)
            : _store(store)
            , _uri(uri)
        {
        }

        ~Exporting()
        {
            if (_held) {
                {
                    std::lock_guard<std::mutex> lock(_store._mutex);
                    _store._exporting.erase(_uri);
                }
                _store._rendered.notify_all();
            }
        }

        Exporting(const Exporting&) = delete;
        Exporting& operator=(const Exporting&) = delete;

        void beginLocked()
        {
            _store._exporting.insert(_uri);
            _held = true;
        }

        void endLocked()
        {
            _store._exporting.erase(_uri);
            _held = false;
        }

    private:
        LiveTextureStore& _store;
        const std::string& _uri;
        bool _held = false;
    };

    const std::function<bool()> aborted = exportAborted();
    Exporting exporting(*this, uri);
    LiveTextureBufferConstPtr source;
    LiveTextureBufferConstPtr replaced;
    bool warned = false;
    {
        const SceneWriteBarrier::WaitScope waiting;
        std::unique_lock<std::mutex> lock(_mutex);
        const auto idle = [&]() { return (_rendering.find(uri) == _rendering.end()) && (_exporting.find(uri) == _exporting.end()); };
        while (!idle()) {
            if (!aborted) {
                _rendered.wait(lock, idle);
            } else if (aborted()) {
                return LiveTextureBufferConstPtr();
            } else {
                _rendered.wait_for(lock, kAbortPoll);
            }
        }
        const std::map<std::string, Entry>::iterator found = _entries.find(uri);
        const std::map<std::string, std::weak_ptr<const LiveTextureBuffer>>::iterator file = _exported.find(uri);
        const LiveTextureBufferConstPtr alive = (file == _exported.end()) ? LiveTextureBufferConstPtr() : file->second.lock();
        if (found != _entries.end()) {
            touchLocked(found);
        }
        if (alive) {
            if (found != _entries.end()) {
                replaced = found->second.buffer;
                replaceBufferLocked(found, alive);
                evictLocked();
            }

            return alive;
        }
        if (found == _entries.end()) {
            if (_failures.find(uri) == _failures.end()) {
                setFailureLocked(uri, "the image of " + nodeNameOfUri(uri) + " was not rendered for this renderer");
            }

            return LiveTextureBufferConstPtr();
        }
        // Tried again every time: another texture letting go of its file can make room for this one.
        warned = _failures.find(uri) != _failures.end();
        exporting.beginLocked();
        source = found->second.buffer;
    }

    LiveTextureSharedMemory::Export file;
    int errorNumber = 0;
    std::string what;
    const auto write = [&]() {
        const utilityProfile::Span timed("live_texture_export", [&uri]() { return nodeNameOfUri(uri); });

        return LiveTextureSharedMemory::exportImage(uri, source->getWidth(), source->getHeight(), source->getRow(0), &file, &errorNumber, &what, aborted);
    };
    bool exported = write();
    if (!exported && (errorNumber == ENOSPC)) {
        std::vector<LiveTextureBufferConstPtr> released;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            released = releaseUnusedFilesLocked(uri, NatronLiveTexture::fileSize(source->getWidth(), source->getHeight()));
        }
        if (!released.empty()) {
            released.clear();
            exported = write();
        }
    }
    if (!exported && (errorNumber == ECANCELED)) {
        // Not a failure of the texture: the next render tries again.
        return LiveTextureBufferConstPtr();
    }

    LiveTextureBufferConstPtr result;
    std::string failure;
    bool noRoom = false;
    std::vector<NodeWPtr> consumers;
    const std::unique_lock<std::recursive_mutex> warning = lockWarnings();
    {
        std::lock_guard<std::mutex> lock(_mutex);
        exporting.endLocked();
        const std::map<std::string, Entry>::iterator found = _entries.find(uri);
        if (exported) {
            result = LiveTextureBuffer::fromFile(file.bytes, file.byteSize, source->getWidth(), source->getHeight(), file.path);
            for (std::map<std::string, std::weak_ptr<const LiveTextureBuffer>>::iterator it = _exported.begin(); it != _exported.end();) {
                it = it->second.expired() ? _exported.erase(it) : std::next(it);
            }
            _exported[uri] = result;
            // A tile's magenta stand-in reaches the renderer, but its texture still failed.
            if ((found == _entries.end()) || !found->second.fallback) {
                _failures.erase(uri);
            }
            _noRoom.erase(uri);
            if (found != _entries.end()) {
                replaced = found->second.buffer;
                replaceBufferLocked(found, result);
                evictLocked();
            }
        } else {
            if (errorNumber == ENOSPC) {
                failure = noRoomMessage(uri, NatronLiveTexture::fileSize(source->getWidth(), source->getHeight()), LiveTextureSharedMemory::availableBytes());
                _noRoom[uri] = failure;
                noRoom = true;
            } else {
                failure = "the image of " + nodeNameOfUri(uri) + " does not fit in shared memory (" + what + ": " + std::strerror(errorNumber) + ")";
            }
            setFailureLocked(uri, failure);
            // A UDIM set's consumers read the set's failure, not the tile's.
            if ((found != _entries.end()) && found->second.origin.tile && !found->second.origin.setUri.empty()) {
                addFailureLocked(found->second.origin.setUri, failure, std::vector<int>(1, found->second.origin.tile));
            }
            if ((found != _entries.end()) && !warned) {
                consumers = found->second.consumers;
            }
        }
    }
    _rendered.notify_all();

    for (const NodeWPtr& weak : consumers) {
        if (const NodePtr consumer = weak.lock()) {
            consumer->setPersistentMessage(eMessageTypeWarning, noRoom ? failure : fallbackWarning(uri, failure));
        }
    }

    return result;
} // LiveTextureStore::exportToSharedMemory

std::string
LiveTextureStore::getSourceOfFile(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(_mutex);

    for (const std::pair<const std::string, std::weak_ptr<const LiveTextureBuffer>>& exported : _exported) {
        const LiveTextureBufferConstPtr buffer = exported.second.lock();
        if (buffer && (buffer->getFilePath() == path)) {
            return nodeNameOfUri(exported.first);
        }
    }

    return std::string();
}

std::string
LiveTextureStore::getNoRoom(const std::string& uri) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<std::string, std::string>::const_iterator found = _noRoom.find(uri);

    return (found == _noRoom.end()) ? std::string() : found->second;
}

std::string
LiveTextureStore::getAnyNoRoom() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    // A note about a texture no recent render asked for belongs to a scene that has moved on.
    for (const std::pair<const std::string, std::string>& note : _noRoom) {
        if ((_lastPrepared.find(note.first) != _lastPrepared.end()) || (_pinned.find(note.first) != _pinned.end())) {
            return note.second;
        }
    }

    return std::string();
}

std::string
LiveTextureStore::getFailure(const std::string& uri) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::map<std::string, std::string>::const_iterator found = _failures.find(uri);

    return (found == _failures.end()) ? std::string() : found->second;
}

std::vector<int>
LiveTextureStore::getFailedTiles(const std::string& uri) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<std::string, std::vector<int>>::const_iterator found = _failedTiles.find(uri);

    return (found == _failedTiles.end()) ? std::vector<int>() : found->second;
}

std::unique_lock<std::recursive_mutex>
LiveTextureStore::lockWarnings() const
{
    return std::unique_lock<std::recursive_mutex>(_warningMutex);
}

int
LiveTextureStore::prepare(const LiveTextureSourceList& sources,
                          double frame,
                          const std::function<bool()>& aborted)
{
    _prepareCount.fetch_add(1, std::memory_order_relaxed);
    // Consumer warnings, joined and set once, so one texture's does not hide another's.
    std::map<NodePtr, std::vector<std::string>> warnings;
    const auto warn = [&warnings](const LiveTextureSource& source,
                                  const std::string& message) {
        const NodePtr consumer = source.consumer.lock();
        if (!consumer) {
            return;
        }
        std::vector<std::string>& messages = warnings[consumer];
        if (std::find(messages.begin(), messages.end(), message) == messages.end()) {
            messages.push_back(message);
        }
    };
    const auto flushWarnings = [&warnings]() {
        for (const std::pair<const NodePtr, std::vector<std::string>>& messages : warnings) {
            std::string text;
            for (const std::string& message : messages.second) {
                text += (text.empty() ? "" : "\n") + message;
            }
            messages.first->setPersistentMessage(eMessageTypeWarning, text);
        }
    };

    // A render on the main thread would block the UI and could deadlock against it.
    QCoreApplication* app = QCoreApplication::instance();
    if (app && (QThread::currentThread() == app->thread())) {
        const std::unique_lock<std::recursive_mutex> warning = lockWarnings();
        // Warn rather than leave the consumer silently showing the fallback.
        std::map<const LiveTextureSource*, std::string> missingBySource;
        int numMissing = 0;
        // The UDIM sets given a failure here, which a consumer reads rather than its tiles'.
        std::set<std::string> markedSets;
        for (const PrepareJob& job : makeJobs(sources, frame)) {
            if (contains(job.uri)) {
                continue;
            }
            ++numMissing;
            // Kept as the texture's failure: the consumer's own next evaluation, which may come
            // from any thread, would otherwise clear the warning below.
            {
                std::lock_guard<std::mutex> lock(_mutex);
                const std::string failure = "the image of " + nodeNameOfUri(job.uri) + " is not rendered on the main thread";
                if (_failures.find(job.uri) == _failures.end()) {
                    setFailureLocked(job.uri, failure);
                }
                if (job.tile && (markedSets.count(job.setUri) || (_failures.find(job.setUri) == _failures.end()))) {
                    markedSets.insert(job.setUri);
                    addFailureLocked(job.setUri, failure, std::vector<int>(1, job.tile));
                }
            }
            std::string& uris = missingBySource[job.source];
            uris += (uris.empty() ? "" : ", ") + job.uri;
        }
        std::map<NodePtr, std::string> missingByConsumer;
        for (const std::pair<const LiveTextureSource* const, std::string>& missing : missingBySource) {
            const NodePtr consumer = missing.first->consumer.lock();
            if (consumer) {
                std::string& uris = missingByConsumer[consumer];
                uris += (uris.empty() ? "" : ", ") + missing.second;
            }
        }
        for (const std::pair<const NodePtr, std::string>& missing : missingByConsumer) {
            missing.first->setPersistentMessage(eMessageTypeWarning,
                                                "The live textures " + missing.second + " are not rendered on the main thread and show the renderer's fallback.");
        }

        return numMissing;
    }

    if (sources.empty()) {
        return 0;
    }

    const std::vector<PrepareJob> jobs = makeJobs(sources, frame);
    std::set<std::string> uris;
    for (const PrepareJob& job : jobs) {
        uris.insert(job.uri);
    }
    {
        std::unique_lock<std::mutex> lock(_mutex);
        // A pinned texture still lacks the paint its node already renders.
        const auto pinned = [this, &sources, frame]() {
            for (const LiveTextureSource& source : sources) {
                const NodePtr node = source.node.lock();
                if (node && isPinnedLocked(node.get(), source.getOriginHash(frame))) {
                    return true;
                }
            }

            return false;
        };
        if (pinned()) {
            const std::chrono::steady_clock::time_point waitFrom = std::chrono::steady_clock::now();
            const auto noteWait = [this, waitFrom]() {
                const std::uint64_t ns = (std::uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - waitFrom).count();
                _pinWaits.fetch_add(1, std::memory_order_relaxed);
                _pinWaitNs.fetch_add(ns, std::memory_order_relaxed);
                _lastPinWaitNs.store(ns, std::memory_order_relaxed);
            };
            while (pinned()) {
                if (aborted && aborted()) {
                    noteWait();
                    _pinWaitAborts.fetch_add(1, std::memory_order_relaxed);

                    return 0;
                }
                _unpinned.wait_for(lock, std::chrono::milliseconds(10));
            }
            noteWait();
        }
        for (const std::string& uri : uris) {
            ++_pinned[uri];
            _noRoom.erase(uri);
        }
    }

    const auto isAborted = [&aborted]() { return aborted && aborted(); };
    int numFailed = 0;
    bool gaveUp = false;
    // The failures of each UDIM set's tiles, which getFailure() gives for the set's URI.
    std::map<std::string, std::string> setFailures;
    std::map<std::string, std::vector<int>> setFailedTiles;
    // The warnings of the textures that failed in this call, which are neither rendered nor
    // counted again for another source naming them.
    std::map<std::string, std::string> failedHere;
    // The format of each UDIM set's lowest sized tile, for the stand-in of a tile whose own is not
    // known. Renders finish in any order, so the lowest tile number decides, not the first to arrive.
    std::map<std::string, std::pair<int, RectI>> setFormats;
    const auto noteFormat = [&setFormats](const PrepareJob& job,
                                          const RectI& format) {
        const std::map<std::string, std::pair<int, RectI>>::iterator known = setFormats.find(job.setUri);
        if (known == setFormats.end()) {
            setFormats.insert(std::make_pair(job.setUri, std::make_pair(job.tile, format)));
        } else if (job.tile < known->second.first) {
            known->second = std::make_pair(job.tile, format);
        }
    };
    const auto noteSetFormat = [&noteFormat](const PrepareJob& job,
                                             const LiveTextureBufferConstPtr& buffer) {
        if (job.tile && buffer) {
            noteFormat(job, RectI(0, 0, buffer->getWidth(), buffer->getHeight()));
        }
    };
    // Failed tiles whose format is not known, stood in for once every tile of their set is tried.
    struct UnsizedTile {
        std::string uri;
        std::string setUri;
        RectI untiledFormat;
    };
    std::vector<UnsizedTile> unsizedTiles;
    // The URIs rendered again because a rewrite overlapped their render, once each.
    std::set<std::string> retried;
    for (const PrepareJob& job : jobs) {
        if (job.tile) {
            setFailures.insert(std::make_pair(job.setUri, std::string()));
        }
    }
    // Computed only for a tile the store lacks, as it walks the whole graph upstream.
    std::map<const PrepareJob*, U64> tileKeys;
    std::vector<const PrepareJob*> pending;
    // Lens maps made from another map may read one of the other sources, and a round frees its
    // URIs only once all its renders are done: in the same round they would wait for each other.
    std::vector<const PrepareJob*> dependent;
    for (const PrepareJob& job : jobs) {
        const SceneLensMapBake::Request* request = job.source->getLensMap(frame);
        ((request && request->fromMaps) ? dependent : pending).push_back(&job);
    }
    const std::size_t maxRenders = getMaxConcurrentRenders();
    // The renderers are waited for, so they read under this thread's scope if it holds one.
    const bool reading = SceneWriteBarrier::isReadingOnThisThread();
    // Another caller's renders, and the workers of these ones, may need a scope of their own.
    const SceneWriteBarrier::WaitScope waiting;
    while (!(pending.empty() && dependent.empty()) && !gaveUp) {
        if (pending.empty()) {
            pending.swap(dependent);
        }
        if (isAborted()) {
            gaveUp = true;
            break;
        }
        for (const PrepareJob* job : pending) {
            if (!job->tile || (tileKeys.find(job) != tileKeys.end())) {
                continue;
            }
            bool stored;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                const std::map<std::string, Entry>::const_iterator found = _entries.find(job->uri);
                stored = (found != _entries.end()) && !found->second.fallback;
            }
            if (!stored) {
                tileKeys[job] = makeTileKey(*job, frame);
            }
        }
        // One render per missing texture, shared by every job that names it.
        struct Render {
            const PrepareJob* job = nullptr;
            U64 tileKey = 0;
            std::vector<const PrepareJob*> sharers;
            std::string failure;
            RectI format;
            RectI untiledFormat;
            RectI held;
            LiveTextureBufferConstPtr buffer;
            AbortableRenderInfoPtr abortInfo;
            // The held textures' rewrites of the node and content hash rendered, when it began.
            const Node* watchNode = nullptr;
            U64 watchHash = 0;
            U64 watchFrom = 0;
            std::promise<void> finished;
            std::future<void> done;
            std::thread thread;
            bool handled = false;
            // Out of _rendering and its rewrite watch.
            bool released = false;
        };
        std::vector<std::unique_ptr<Render>> renders;
        std::vector<const PrepareJob*> busy;
        // Started in a later round: every render holds its full-size buffer until the round ends.
        std::vector<const PrepareJob*> deferred;
        {
            std::unique_lock<std::mutex> lock(_mutex);
            for (const PrepareJob* job : pending) {
                const LiveTextureSource& source = *job->source;
                const std::map<std::string, std::string>::const_iterator failedEarlier = failedHere.find(job->uri);
                if (failedEarlier != failedHere.end()) {
                    warn(source, failedEarlier->second);
                    continue;
                }
                const auto mine = std::find_if(renders.begin(), renders.end(), [job](const std::unique_ptr<Render>& render) { return render->job->uri == job->uri; });
                if (mine != renders.end()) {
                    (*mine)->sharers.push_back(job);
                    continue;
                }
                std::map<std::string, Entry>::iterator found = _entries.find(job->uri);
                if ((found != _entries.end()) && !found->second.fallback) {
                    touchLocked(found);
                    addConsumerLocked(job->uri, source.consumer);
                    noteSetFormat(*job, found->second.buffer);
                    continue;
                }
                const std::map<const PrepareJob*, U64>::const_iterator keyed = tileKeys.find(job);
                const U64 tileKey = (keyed == tileKeys.end()) ? 0 : keyed->second;
                if (tileKey) {
                    std::map<U64, std::weak_ptr<const LiveTextureBuffer>>::iterator held = _tiles.find(tileKey);
                    const LiveTextureBufferConstPtr buffer = (held == _tiles.end()) ? LiveTextureBufferConstPtr() : held->second.lock();
                    if (buffer) {
                        // A tile is rendered over its format whichever URI it was rendered for.
                        RectI window;
                        for (const std::pair<const std::string, Entry>& other : _entries) {
                            if ((other.second.buffer == buffer) && other.second.origin.node) {
                                window = other.second.origin.window;
                                break;
                            }
                        }
                        insertLocked(job->uri, buffer, false, window.isNull() ? LiveTextureOrigin() : makeOrigin(*job, frame, window));
                        _failures.erase(job->uri);
                        addConsumerLocked(job->uri, source.consumer);
                        noteSetFormat(*job, buffer);
                        continue;
                    }
                }
                if (_rendering.find(job->uri) != _rendering.end()) {
                    busy.push_back(job);
                    continue;
                }
                if (renders.size() >= maxRenders) {
                    deferred.push_back(job);
                    continue;
                }
                _rendering.insert(job->uri);
                std::unique_ptr<Render> render(new Render);
                render->job = job;
                render->tileKey = tileKey;
                if (const NodePtr owner = source.node.lock()) {
                    render->watchNode = owner.get();
                    render->watchHash = source.getOriginHash(frame);
                    RewriteWatch& watch = _rewriteWatches[std::make_pair(render->watchNode, render->watchHash)];
                    ++watch.renders;
                    render->watchFrom = watch.rewrites;
                }
                renders.push_back(std::move(render));
            }
            if (renders.empty() && !busy.empty()) {
                // Another consumer rendering the same textures: wait for one rather than render twice.
                const utilityProfile::Span waited("live_texture_wait", [&busy]() { return busy.front()->source->nodeName; });
                const auto anyIdle = [&]() {
                    return std::any_of(busy.begin(), busy.end(), [&](const PrepareJob* job) { return _rendering.find(job->uri) == _rendering.end(); });
                };
                while (!anyIdle() && !isAborted()) {
                    _rendered.wait_for(lock, kAbortPoll);
                }
                if (!anyIdle()) {
                    gaveUp = true;
                    break;
                }
            }
        }

        // Each on a thread of its own: a render resets the render state of the thread it runs on, and
        // the caller may be in the middle of a render of its own (USDRender). Those of a round run at
        // once, each splitting its own work over the global pool.
        std::size_t peak = _peakConcurrentRenders.load();
        while ((renders.size() > peak) && !_peakConcurrentRenders.compare_exchange_weak(peak, renders.size())) {
        }
        /*
         * On a throw, every render still out is stopped and released before its thread is joined: a
         * running thread points into its Render, and a nested prepare() in one may be waiting for
         * another of this round to leave _rendering.
         */
        const auto abandon = [&]() {
            for (const std::unique_ptr<Render>& render : renders) {
                if (render->abortInfo) {
                    render->abortInfo->setAborted();
                }
            }
            {
                std::lock_guard<std::mutex> lock(_mutex);
                for (const std::unique_ptr<Render>& render : renders) {
                    if (render->released) {
                        continue;
                    }
                    _rendering.erase(render->job->uri);
                    if (render->watchNode) {
                        const std::map<std::pair<const Node*, U64>, RewriteWatch>::iterator watch = _rewriteWatches.find(std::make_pair(render->watchNode, render->watchHash));
                        if ((watch != _rewriteWatches.end()) && (--watch->second.renders <= 0)) {
                            _rewriteWatches.erase(watch);
                        }
                    }
                }
            }
            _rendered.notify_all();
            for (const std::unique_ptr<Render>& render : renders) {
                if (render->thread.joinable()) {
                    render->thread.join();
                }
            }
        };
        try {
            for (const std::unique_ptr<Render>& render : renders) {
                render->abortInfo = AbortableRenderInfo::create(true, 0);
                render->done = render->finished.get_future();
                Render* const running = render.get();
                const double sourceFrame = running->job->source->getSourceFrame(frame);
                try {
                    running->thread = std::thread([running, sourceFrame, reading]() {
                        const SceneWriteBarrier::SharedReadScope sharedRead(reading);
                        const LiveTextureSource& source = *running->job->source;
                        try {
                            const utilityProfile::Span timed("live_texture_render", [&source]() { return source.nodeName; });

                            if (source.kind == LiveTextureSource::eKindLensMap) {
                                const SceneLensMapBake::Request* request = source.getLensMap(sourceFrame);
                                const AbortableRenderInfoPtr abortInfo = running->abortInfo;
                                running->buffer = request ? SceneLensMapBake::bake(*request, [abortInfo]() { return abortInfo->isAborted(); }, &running->failure) : LiveTextureBufferConstPtr();
                                if (!request) {
                                    running->failure = "the lens has no map at this frame";
                                }
                            } else {
                                running->buffer = renderSource(source, sourceFrame, kLiveTextureView, running->job->tile, &running->format, &running->untiledFormat, &running->held, running->abortInfo, &running->failure);
                            }
                        } catch (const std::exception& e) {
                            running->buffer.reset();
                            running->failure = e.what();
                        } catch (...) {
                            running->buffer.reset();
                            running->failure = "an unknown error occurred";
                        }
                        running->finished.set_value();
                    });
                } catch (const std::system_error& e) {
                    running->failure = e.what();
                    running->finished.set_value();
                }
            }
            const auto handle = [&](Render* render) {
                const PrepareJob& job = *render->job;
                const LiveTextureSource& source = *job.source;
                const LiveTextureBufferConstPtr& buffer = render->buffer;
                const RectI& format = render->format;
                const std::string& failure = render->failure;
                // A render stopped half way says nothing about the texture, so it is neither kept, stood
                // in for nor recorded as failed, and the next prepare() renders it again.
                const bool stopped = render->abortInfo->isAborted();
                if (stopped) {
                    render->buffer.reset();
                }
                if (job.tile && !format.isNull()) {
                    noteFormat(job, format);
                }
                noteSetFormat(job, buffer);
                const bool unsized = !buffer && !stopped && job.tile && format.isNull();
                const LiveTextureBufferConstPtr magenta = (!buffer && !stopped && job.tile && !unsized) ? makeMagenta(format) : LiveTextureBufferConstPtr();
                bool again = false;
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    _rendering.erase(job.uri);
                    if (!stopped) {
                        ++_renderCounts[job.tile];
                        _renderedTiles.fetch_add(1, std::memory_order_relaxed);
                    }
                    bool overlapped = false;
                    if (render->watchNode) {
                        const std::map<std::pair<const Node*, U64>, RewriteWatch>::iterator watch = _rewriteWatches.find(std::make_pair(render->watchNode, render->watchHash));
                        if (watch != _rewriteWatches.end()) {
                            overlapped = watch->second.rewrites != render->watchFrom;
                            if (--watch->second.renders <= 0) {
                                _rewriteWatches.erase(watch);
                            }
                        }
                    }
                    render->released = true;
                    if (buffer && overlapped) {
                        /*
                         * A rewrite while this rendered may have found no entry to write, so the texture
                         * may lack its paint. Still held, it takes the later rewrites and its freeze
                         * is not whole, so the node leaves this address; no longer held, nothing would
                         * mend it, and it is rendered once more instead.
                         */
                        Frozen* held = nullptr;
                        const std::map<const Node*, Frozen>::iterator frozen = _frozen.find(render->watchNode);
                        if ((frozen != _frozen.end()) && (frozen->second.contentHash == render->watchHash)) {
                            held = &frozen->second;
                        }
                        for (std::map<std::pair<const Node*, U64>, Frozen>::iterator pin = _pins.lower_bound(std::make_pair(render->watchNode, U64(0)));
                             !held && (pin != _pins.end()) && (pin->first.first == render->watchNode); ++pin) {
                            if (pin->second.contentHash == render->watchHash) {
                                held = &pin->second;
                            }
                        }
                        if (held) {
                            held->incomplete = true;
                        } else if (retried.insert(job.uri).second) {
                            again = true;
                        }
                    }
                    if (again) {
                        // Neither stored nor failed: the next round renders it.
                    } else if (buffer) {
                        insertLocked(job.uri, buffer, false, makeOrigin(job, frame, render->held));
                        addConsumerLocked(job.uri, source.consumer);
                        for (const PrepareJob* sharer : render->sharers) {
                            addConsumerLocked(job.uri, sharer->source->consumer);
                        }
                        if (render->tileKey && !overlapped) {
                            _tiles[render->tileKey] = buffer;
                        }
                    } else if (magenta) {
                        insertLocked(job.uri, magenta, true);
                    }
                    if (!stopped && !again) {
                        setFailureLocked(job.uri, buffer ? std::string() : failure);
                    }
                    evictLocked();
                }
                _rendered.notify_all();
                if (again) {
                    busy.push_back(&job);
                    busy.insert(busy.end(), render->sharers.begin(), render->sharers.end());
                    return;
                }

                if (!buffer && !stopped) {
                    ++numFailed;
                    std::string message;
                    if (job.tile) {
                        std::string& tileFailures = setFailures[job.setUri];
                        tileFailures += (tileFailures.empty() ? "" : "; ") + failure;
                        setFailedTiles[job.setUri].push_back(job.tile);
                        message = "The UDIM tile " + std::to_string(job.tile) + " of the live texture " + job.setUri + " shows magenta: " + failure + ".";
                        if (unsized) {
                            UnsizedTile pendingTile;
                            pendingTile.uri = job.uri;
                            pendingTile.setUri = job.setUri;
                            pendingTile.untiledFormat = render->untiledFormat;
                            unsizedTiles.push_back(pendingTile);
                        }
                    } else {
                        message = fallbackWarning(job.uri, failure);
                    }
                    failedHere[job.uri] = message;
                    warn(source, message);
                    for (const PrepareJob* sharer : render->sharers) {
                        warn(*sharer->source, message);
                    }
                }
                gaveUp = gaveUp || stopped;
            };
            /*
             * Each render is taken in as soon as it finishes: a render may itself prepare a texture
             * another render of this round is rendering, and waits for that one to be stored.
             */
            bool stopping = false;
            std::size_t left = renders.size();
            while (left > 0) {
                Render* waitingOn = nullptr;
                for (const std::unique_ptr<Render>& render : renders) {
                    if (render->handled) {
                        continue;
                    }
                    if (render->done.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                        waitingOn = waitingOn ? waitingOn : render.get();
                        continue;
                    }
                    if (render->thread.joinable()) {
                        render->thread.join();
                    }
                    render->handled = true;
                    --left;
                    handle(render.get());
                }
                if (!waitingOn) {
                    continue;
                }
                // aborted reads the caller's render state, so it is asked here, on the caller's thread.
                if (!stopping && aborted && aborted()) {
                    stopping = true;
                    for (const std::unique_ptr<Render>& each : renders) {
                        each->abortInfo->setAborted();
                    }
                }
                waitingOn->done.wait_for(kAbortPoll);
            }
        } catch (...) {
            abandon();
            throw;
        }
        if (isAborted()) {
            gaveUp = true;
        }
        busy.insert(busy.end(), deferred.begin(), deferred.end());
        pending.swap(busy);
    }
    // Storm sizes a whole set from its lowest tile, so a 1x1 stand-in there would shrink every
    // other tile to a texel.
    for (const UnsizedTile& pendingTile : unsizedTiles) {
        const std::map<std::string, std::pair<int, RectI>>::const_iterator known = setFormats.find(pendingTile.setUri);
        const LiveTextureBufferConstPtr magenta = makeMagenta((known != setFormats.end()) ? known->second.second : pendingTile.untiledFormat);
        if (!magenta) {
            continue;
        }
        std::lock_guard<std::mutex> lock(_mutex);
        const std::map<std::string, Entry>::const_iterator found = _entries.find(pendingTile.uri);
        if ((found == _entries.end()) || found->second.fallback) {
            insertLocked(pendingTile.uri, magenta, true);
            evictLocked();
        }
    }
    for (const LiveTextureSource& source : sources) {
        const std::string beyond = source.getTilesBeyondUsdWarning(frame);
        if (!beyond.empty()) {
            warn(source, beyond);
        }
        if (source.isUdim() && !source.missingTilesWarning.empty()) {
            warn(source, source.missingTilesWarning);
        }
    }
    std::unique_lock<std::recursive_mutex> warning = lockWarnings();
    {
        std::lock_guard<std::mutex> lock(_mutex);
        for (const std::pair<const std::string, std::string>& set : setFailures) {
            if (!gaveUp) {
                setFailureLocked(set.first, set.second, setFailedTiles[set.first]);
            } else {
                // A set left part way by an abort keeps what its tiles recorded before, and adds
                // the failures warned of below, which its consumers would otherwise clear.
                addFailureLocked(set.first, set.second, setFailedTiles[set.first]);
            }
        }
        for (const std::string& uri : uris) {
            std::map<std::string, int>::iterator pin = _pinned.find(uri);
            if (--pin->second == 0) {
                _pinned.erase(pin);
            }
        }
        // An abandoned prepare() leaves the last finished one's textures held for the frame on screen.
        if (!gaveUp) {
            _lastPrepared.swap(uris);
        }
        evictLocked();
        for (std::map<U64, std::weak_ptr<const LiveTextureBuffer>>::iterator it = _tiles.begin(); it != _tiles.end();) {
            if (it->second.expired()) {
                it = _tiles.erase(it);
            } else {
                ++it;
            }
        }
    }
    flushWarnings();
    warning.unlock();
    (void)PaintMemory::balance();

    return numFailed;
} // LiveTextureStore::prepare

void
LiveTextureStore::prepareWithLensMaps(const LiveTextureSourceList& images,
                                      const LiveTextureSourceList& lensMaps,
                                      double frame,
                                      const std::function<bool()>& aborted,
                                      const std::function<bool()>& lensMapsAborted)
{
    LiveTextureSourceList sources = images;
    bool baked = true;
    for (const LiveTextureSource& lensMap : lensMaps) {
        if (contains(lensMap.getUri(frame))) {
            sources.push_back(lensMap);
        } else {
            baked = false;
        }
    }
    // The maps stored already with the images, so that they stay held for the frame on screen.
    prepare(sources, frame, aborted);
    if (!baked) {
        sources = images;
        sources.insert(sources.end(), lensMaps.begin(), lensMaps.end());
        prepare(sources, frame, lensMapsAborted);
    }
}

std::map<int, std::size_t>
LiveTextureStore::getRenderCounts() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _renderCounts;
}

void
LiveTextureStore::insert(const std::string& uri,
                         const LiveTextureBufferConstPtr& buffer,
                         const LiveTextureOrigin& origin)
{
    if (!buffer) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        insertLocked(uri, buffer, false, origin);
        _failures.erase(uri);
        evictLocked();
    }
    (void)PaintMemory::balance();
}

void
LiveTextureStore::freeze(const Node* node,
                         U64 contentHash,
                         bool varying)
{
    if (!node) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    if (_frozen.find(node) == _frozen.end()) {
        Frozen& frozen = _frozen[node];
        frozen.generation = ++_lastGeneration;
        frozen.contentHash = contentHash;
        frozen.varying = varying;
    }
}

void
LiveTextureStore::freezeAtFrame(const Node* node,
                                U64 contentHash,
                                double frame)
{
    if (!node) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    if (_frozen.find(node) == _frozen.end()) {
        Frozen& frozen = _frozen[node];
        frozen.generation = ++_lastGeneration;
        frozen.contentHash = contentHash;
        frozen.atFrame = true;
        frozen.frame = std::floor(frame);
    }
}

bool
LiveTextureStore::getFrozen(const Node* node,
                            U64* contentHash,
                            bool* varying) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<const Node*, Frozen>::const_iterator found = _frozen.find(node);
    if (found == _frozen.end()) {
        return false;
    }
    *contentHash = found->second.contentHash;
    if (varying) {
        *varying = found->second.varying;
    }

    return true;
}

U64
LiveTextureStore::getFrozenGeneration(const Node* node) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<const Node*, Frozen>::const_iterator found = _frozen.find(node);

    return (found == _frozen.end()) ? 0 : found->second.generation;
}

bool
LiveTextureStore::thaw(const Node* node)
{
    // Waits for a rewrite under way, so that none lands after the node's hash moves on.
    std::lock_guard<std::mutex> rewriting(_rewriteMutex);
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<const Node*, Frozen>::iterator found = _frozen.find(node);
    if (found == _frozen.end()) {
        return false;
    }
    const bool whole = !found->second.incomplete;
    _frozen.erase(found);

    return whole;
}

bool
LiveTextureStore::thawPinned(const Node* node,
                             U64* generation)
{
    std::lock_guard<std::mutex> rewriting(_rewriteMutex);
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<const Node*, Frozen>::iterator found = _frozen.find(node);
    if (generation) {
        *generation = 0;
    }
    if (found == _frozen.end()) {
        return false;
    }
    const bool whole = !found->second.incomplete;
    Frozen pinned = found->second;
    pinned.incomplete = false;
    if (generation) {
        *generation = pinned.generation;
    }
    _pins[std::make_pair(node, pinned.generation)] = pinned;
    _frozen.erase(found);

    return whole;
}

bool
LiveTextureStore::unpin(const Node* node,
                        U64 generation)
{
    std::lock_guard<std::mutex> rewriting(_rewriteMutex);
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<std::pair<const Node*, U64>, Frozen>::iterator found = _pins.find(std::make_pair(node, generation));
    if (found == _pins.end()) {
        return true;
    }
    const bool whole = !found->second.incomplete;
    _pins.erase(found);
    _unpinned.notify_all();

    return whole;
}

bool
LiveTextureStore::isPinned(const Node* node) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<std::pair<const Node*, U64>, Frozen>::const_iterator pin = _pins.lower_bound(std::make_pair(node, U64(0)));

    return (pin != _pins.end()) && (pin->first.first == node);
}

namespace {
LiveTextureTarget
targetOf(const std::string& uri,
         const LiveTextureOrigin& origin,
         const LiveTextureBuffer& buffer)
{
    LiveTextureTarget target;
    target.uri = origin.tile ? origin.setUri : uri;
    if (origin.tile) {
        const std::vector<int>& setTiles = origin.setTiles;
        const std::vector<int>::const_iterator at = std::find(setTiles.begin(), setTiles.end(), origin.tile);
        target.layer = (at == setTiles.end()) ? -1 : int(at - setTiles.begin());
    }
    target.width = buffer.getWidth();
    target.height = buffer.getHeight();
    target.tile = origin.tile;
    target.sourceLayer = origin.layer;
    target.window = origin.window;
    target.premultiplied = origin.premultiplied;

    return target;
}
} // anon namespace

std::vector<LiveTextureTarget>
LiveTextureStore::getFrozenTargets(const Node* node,
                                   double frame,
                                   int tile,
                                   bool untiled)
{
    std::vector<LiveTextureTarget> targets;
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<const Node*, Frozen>::iterator frozen = _frozen.find(node);

    if (!node || (frozen == _frozen.end())) {
        return targets;
    }
    for (std::map<std::string, Entry>::iterator entry = _entries.begin(); entry != _entries.end(); ++entry) {
        const LiveTextureOrigin& origin = entry->second.origin;
        if ((origin.node != node) || (origin.contentHash != frozen->second.contentHash) || entry->second.fallback || !entry->second.buffer) {
            continue;
        }
        if ((origin.tile != tile) && !((origin.tile == 0) && untiled)) {
            continue;
        }
        if ((origin.varying && (origin.frame != frame)) || !entry->second.buffer->getFilePath().empty()) {
            continue;
        }
        // A paint at another frame lays that frame's strokes, which the version's image need not have.
        if (frozen->second.atFrame && (std::floor(frame) != frozen->second.frame)) {
            continue;
        }
        const LiveTextureTarget target = targetOf(entry->first, origin, *entry->second.buffer);
        if (origin.tile && (target.layer < 0)) {
            continue;
        }
        frozen->second.targets.insert(entry->first);
        targets.push_back(target);
    }

    return targets;
}

void
LiveTextureStore::unpremultiplyAndFill(int width,
                                       int height,
                                       std::vector<float>* rgba)
{
    std::vector<float>& texels = *rgba;
    for (std::size_t i = 0; i < texels.size(); i += 4) {
        const float alpha = texels[i + 3];
        // As copyRow() divides it out.
        const float unpremult = (alpha >= std::numeric_limits<float>::min()) ? (1.f / alpha) : 1.f;
        texels[i] *= unpremult;
        texels[i + 1] *= unpremult;
        texels[i + 2] *= unpremult;
    }
    fillTransparentColour(width, height, [&texels, width](int y) {
        return texels.data() + std::size_t(y) * std::size_t(width) * 4;
    });
}

std::size_t
LiveTextureStore::rewriteFrozen(const Node* node,
                                double frame,
                                int tile,
                                bool untiled,
                                const RectI& rect,
                                const TexelRender& render,
                                const Rewritten& rewritten)
{
    return rewriteLocked(0, node, frame, tile, untiled, rect, render, rewritten);
}

std::size_t
LiveTextureStore::rewriteHeld(const Node* node,
                              U64 generation,
                              double frame,
                              int tile,
                              bool untiled,
                              const RectI& rect,
                              const TexelRender& render,
                              const Rewritten& rewritten)
{
    if (generation == 0) {
        return 0;
    }

    return rewriteLocked(generation, node, frame, tile, untiled, rect, render, rewritten);
}

std::size_t
LiveTextureStore::rewriteLocked(U64 generation,
                                const Node* node,
                                double frame,
                                int tile,
                                bool untiled,
                                const RectI& rect,
                                const TexelRender& render,
                                const Rewritten& rewritten)
{
    std::size_t count = 0;
    bool grew = false;

    if (!node || rect.isNull() || !render) {
        return count;
    }
    std::lock_guard<std::mutex> rewriting(_rewriteMutex);
    struct Target {
        std::string uri;
        LiveTextureOrigin origin;
        LiveTextureBufferConstPtr buffer;
    };
    std::vector<Target> targets;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        Frozen* const held = heldLocked(node, generation);
        if (!held) {
            return count;
        }
        // Thaws wait for _rewriteMutex, so the freeze stays under this generation to the end.
        generation = held->generation;
        const std::map<std::pair<const Node*, U64>, RewriteWatch>::iterator watch = _rewriteWatches.find(std::make_pair(node, held->contentHash));
        if (watch != _rewriteWatches.end()) {
            ++watch->second.rewrites;
        }
        Frozen* const frozen = held;
        for (const std::string& known : frozen->targets) {
            if (_entries.find(known) == _entries.end()) {
                frozen->incomplete = true;
            }
        }
        for (std::map<std::string, Entry>::iterator entry = _entries.begin(); entry != _entries.end(); ++entry) {
            const LiveTextureOrigin& origin = entry->second.origin;
            if ((origin.node != node) || (origin.contentHash != frozen->contentHash) || entry->second.fallback || !entry->second.buffer) {
                continue;
            }
            if ((origin.tile != tile) && !((origin.tile == 0) && untiled)) {
                continue;
            }
            if (origin.varying && (origin.frame != frame)) {
                continue;
            }
            if (frozen->atFrame && (std::floor(frame) != frozen->frame)) {
                continue;
            }
            // A texture in shared memory is mapped read-only.
            if (!entry->second.buffer->getFilePath().empty()) {
                if (!rect.intersect(origin.window).isNull()) {
                    frozen->incomplete = true;
                }
                continue;
            }
            touchLocked(entry);
            frozen->targets.insert(entry->first);
            Target target;
            target.uri = entry->first;
            target.origin = origin;
            target.buffer = entry->second.buffer;
            targets.push_back(target);
        }
    }

    _heldRewrites.fetch_add(1, std::memory_order_relaxed);
    if (targets.empty()) {
        _heldRewritesUntargeted.fetch_add(1, std::memory_order_relaxed);
    }
    const auto markIncomplete = [this, node, generation]() {
        std::lock_guard<std::mutex> lock(_mutex);
        if (Frozen* const held = heldLocked(node, generation)) {
            held->incomplete = true;
        }
    };
    const int band = LiveTextureBuffer::kTransparentFillBand;
    for (const Target& target : targets) {
        const RectI& window = target.origin.window;
        const int width = target.buffer->getWidth();
        const int height = target.buffer->getHeight();
        RectI painted = rect.intersect(window);
        if (painted.isNull()) {
            continue;
        }
        if ((window.width() != width) || (window.height() != height)) {
            markIncomplete();
            continue;
        }
        const bool fill = !target.origin.premultiplied;
        // The fill of a texel reads only texels within band of it, so a texel within band of the
        // painted rectangle is filled exactly as the whole texture would fill it from those
        // within twice the band.
        RectI written = painted;
        RectI rendered = painted;
        if (fill) {
            written = RectI(painted.x1 - band, painted.y1 - band, painted.x2 + band, painted.y2 + band).intersect(window);
            rendered = RectI(painted.x1 - 2 * band, painted.y1 - 2 * band, painted.x2 + 2 * band, painted.y2 + 2 * band).intersect(window);
        }
        std::vector<float> texels;
        if (!render(target.origin.tile ? target.origin.tile : tile, target.origin.layer, rendered, &texels) || (texels.size() != std::size_t(rendered.width()) * std::size_t(rendered.height()) * 4)) {
            markIncomplete();
            continue;
        }
        if (fill) {
            unpremultiplyAndFill(rendered.width(), rendered.height(), &texels);
        }

        // In the texture's pixels, from its bottom-left.
        const RectI at(written.x1 - window.x1, written.y1 - window.y1, written.x2 - window.x1, written.y2 - window.y1);
        std::vector<float> rgba(std::size_t(written.width()) * std::size_t(written.height()) * 4);
        for (int y = written.y1; y < written.y2; ++y) {
            const float* from = texels.data() + (std::size_t(y - rendered.y1) * std::size_t(rendered.width()) + std::size_t(written.x1 - rendered.x1)) * 4;
            std::copy(from, from + std::size_t(written.width()) * 4, rgba.data() + std::size_t(y - written.y1) * std::size_t(written.width()) * 4);
        }

        {
            std::lock_guard<std::mutex> lock(_mutex);
            Frozen* const frozen = heldLocked(node, generation);
            const std::map<std::string, Entry>::iterator entry = _entries.find(target.uri);
            if (!frozen) {
                continue;
            }
            if (entry == _entries.end()) {
                frozen->incomplete = true;
                continue;
            }
            // Rendered again meanwhile, from paint this rewrite may postdate.
            if (entry->second.buffer != target.buffer) {
                frozen->incomplete = true;
                continue;
            }
            LiveTextureBufferConstPtr buffer = target.buffer;
            if (!frozen->patched.count(buffer)) {
                const std::map<const LiveTextureBuffer*, int>::const_iterator uses = _bufferUses.find(buffer.get());
                // Another URI showing the same texels keeps them: this one gets a copy.
                if ((uses != _bufferUses.end()) && (uses->second > 1)) {
                    const std::shared_ptr<LiveTextureBuffer> copy = LiveTextureBuffer::create(width, height);
                    if (!copy) {
                        frozen->incomplete = true;
                        continue;
                    }
                    for (int y = 0; y < height; ++y) {
                        std::copy(buffer->getRow(y), buffer->getRow(y) + std::size_t(width) * 4, copy->getRow(y));
                    }
                    replaceBufferLocked(entry, copy);
                    buffer = copy;
                    grew = true;
                } else {
                    // What it shows no longer matches the key it would be reused under.
                    for (std::map<U64, std::weak_ptr<const LiveTextureBuffer>>::iterator held = _tiles.begin(); held != _tiles.end();) {
                        if (held->second.lock() == buffer) {
                            held = _tiles.erase(held);
                        } else {
                            ++held;
                        }
                    }
                }
                frozen->patched.insert(buffer);
            }
            // Only rewriteFrozen() writes a stored texture, and only one it holds for a frozen node.
            LiveTextureBuffer* const writable = const_cast<LiveTextureBuffer*>(buffer.get());
            for (int y = at.y1; y < at.y2; ++y) {
                const float* from = rgba.data() + std::size_t(y - at.y1) * std::size_t(at.width()) * 4;
                std::copy(from, from + std::size_t(at.width()) * 4, writable->getRow(y) + std::size_t(at.x1) * 4);
            }
        }
        ++count;
        const LiveTextureTarget into = targetOf(target.uri, target.origin, *target.buffer);
        if (rewritten && !(target.origin.tile && (into.layer < 0))) {
            rewritten(into, written, rgba);
        }
    }
    _heldTexturesWritten.fetch_add(count, std::memory_order_relaxed);
    if (grew) {
        (void)PaintMemory::balance();
    }

    return count;
} // LiveTextureStore::rewriteLocked

namespace SceneCaches {
void
releaseLiveTextures()
{
    LiveTextureStore::instance().clear();
    SceneLensMapBake::forgetFailures();
}
} // namespace SceneCaches

NATRON_NAMESPACE_EXIT
