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

#include "RenderCatalogueCapture.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <list>
#include <map>
#include <utility>

#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QThreadPool>

#include <OpenImageIO/imageio.h>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RenderScale.h"
#include "Engine/TLSHolder.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

namespace RenderCatalogueCapture {

namespace {

    const std::string&
    colourLayerId()
    {
        return ImageLayerDesc::getRGBAComponents().getLayerID();
    }

    bool
    isColourPlane(const ImagePlane& plane)
    {
        return ImageLayerDesc::isColorLayer(plane.layerId);
    }

    std::string
    channelOnly(const std::string& name)
    {
        const std::size_t dot = name.rfind('.');

        return (dot == std::string::npos) ? name : name.substr(dot + 1);
    }

    void
    setError(std::string* error,
             const std::string& message)
    {
        if (error) {
            *error = message;
        }
    }

    QThreadPool*
    capturePool()
    {
        // Never deleted: a snap may still run while static destructors do.
        static QThreadPool* pool = [] {
            QThreadPool* created = new QThreadPool();
            created->setMaxThreadCount(2);

            return created;
        }();

        return pool;
    }

    // The colour plane reduced to linear RGB, kThumbnailSize on its longer side at most, rows from the top.
    std::vector<float>
    thumbnailRgba(const ImageData& image,
                  int* width,
                  int* height)
    {
        const ImagePlane* plane = image.colourPlane();
        const int srcW = image.window.width();
        const int srcH = image.window.height();
        *width = 0;
        *height = 0;
        if (!plane || (srcW <= 0) || (srcH <= 0)) {
            return std::vector<float>();
        }
        const int nComps = (int)plane->channels.size();
        int r = -1, g = -1, b = -1, a = -1;
        for (int c = 0; c < nComps; ++c) {
            const std::string channel = channelOnly(plane->channels[(std::size_t)c]);
            if ((channel == "R") || (channel == "r")) {
                r = c;
            } else if ((channel == "G") || (channel == "g")) {
                g = c;
            } else if ((channel == "B") || (channel == "b")) {
                b = c;
            } else if ((channel == "A") || (channel == "a")) {
                a = c;
            }
        }
        if (r < 0) {
            r = (nComps > 0) ? 0 : -1;
            g = (nComps > 1) ? 1 : r;
            b = (nComps > 2) ? 2 : g;
            if ((nComps == 1) && (a == 0)) {
                r = g = b = a;
            }
        }
        const double scale = std::min(1., (double)kThumbnailSize / (double)std::max(srcW, srcH));
        const int dstW = std::max(1, (int)(srcW * scale + 0.5));
        const int dstH = std::max(1, (int)(srcH * scale + 0.5));
        std::vector<float> out((std::size_t)dstW * dstH * 4, 0.f);
        for (int dy = 0; dy < dstH; ++dy) {
            // Destination rows go from the top; source rows are stored from the bottom.
            const int topSrc0 = (int)((double)dy * srcH / dstH);
            const int topSrc1 = std::max(topSrc0 + 1, (int)((double)(dy + 1) * srcH / dstH));
            for (int dx = 0; dx < dstW; ++dx) {
                const int x0 = (int)((double)dx * srcW / dstW);
                const int x1 = std::max(x0 + 1, (int)((double)(dx + 1) * srcW / dstW));
                double sum[4] = { 0., 0., 0., 0. };
                int count = 0;
                for (int ty = topSrc0; ty < std::min(topSrc1, srcH); ++ty) {
                    const int row = srcH - 1 - ty;
                    const float* src = &plane->pixels[((std::size_t)row * srcW) * nComps];
                    for (int x = x0; x < std::min(x1, srcW); ++x) {
                        const float* px = src + (std::size_t)x * nComps;
                        sum[0] += (r >= 0) ? px[r] : 0.f;
                        sum[1] += (g >= 0) ? px[g] : 0.f;
                        sum[2] += (b >= 0) ? px[b] : 0.f;
                        sum[3] += (a >= 0) ? px[a] : 1.f;
                        ++count;
                    }
                }
                float* dst = &out[((std::size_t)dy * dstW + dx) * 4];
                for (int c = 0; c < 4; ++c) {
                    dst[c] = count ? (float)(sum[c] / count) : 0.f;
                }
            }
        }
        *width = dstW;
        *height = dstH;

        return out;
    }

    ImagePlane
    planeFromImage(const ImageLayerDesc& layer,
                   const ImagePtr& image,
                   const RectI& window)
    {
        ImagePlane plane;
        plane.layerId = layer.getLayerID();
        plane.channels = image->getComponents().getChannels();
        const std::size_t nComps = image->getComponentsCount();
        const std::size_t rowFloats = (std::size_t)window.width() * nComps;
        plane.pixels.assign(rowFloats * (std::size_t)window.height(), 0.f);
        const RectI covered = window.intersect(image->getBounds());
        if (covered.isNull()) {
            return plane;
        }
        Image::ReadAccess access = image->getReadRights();
        const std::size_t coveredFloats = (std::size_t)covered.width() * nComps;
        for (int y = covered.y1; y < covered.y2; ++y) {
            const float* row = reinterpret_cast<const float*>(access.pixelAt(covered.x1, y));
            const std::size_t offset = (std::size_t)(y - window.y1) * rowFloats + (std::size_t)(covered.x1 - window.x1) * nComps;
            std::memcpy(&plane.pixels[offset], row, coveredFloats * sizeof(float));
        }

        return plane;
    }

} // anon namespace

const ImagePlane*
ImageData::colourPlane() const
{
    for (const ImagePlane& plane : planes) {
        if (isColourPlane(plane)) {
            return &plane;
        }
    }

    return planes.empty() ? nullptr : &planes.front();
}

std::vector<std::string>
ImageData::layerIds() const
{
    std::vector<std::string> ids;
    for (const ImagePlane& plane : planes) {
        ids.push_back(plane.layerId);
    }

    return ids;
}

ImageData
rgbaImage(int width,
          int height,
          std::vector<float> rgba)
{
    ImageData image;
    image.window = RectI(0, 0, width, height);
    image.format = image.window;
    ImagePlane plane;
    plane.layerId = ImageLayerDesc::getRGBAComponents().getLayerID();
    plane.channels = ImageLayerDesc::getRGBAComponents().getChannels();
    plane.pixels = std::move(rgba);
    image.planes.push_back(std::move(plane));

    return image;
}

bool
writeExr(const QString& path,
         const ImageData& image,
         std::string* error)
{
    const int width = image.window.width();
    const int height = image.window.height();
    if ((width <= 0) || (height <= 0) || image.planes.empty()) {
        setError(error, "there is no image to write");

        return false;
    }
    std::vector<std::string> names;
    int alphaChannel = -1;
    for (const ImagePlane& plane : image.planes) {
        const bool colour = isColourPlane(plane);
        for (const std::string& channel : plane.channels) {
            if (colour) {
                if (channel == "A") {
                    alphaChannel = (int)names.size();
                }
                names.push_back(channel);
            } else {
                names.push_back(plane.layerId + "." + channel);
            }
        }
    }
    const RectI format = image.format.isNull() ? image.window : image.format;
    OIIO::ImageSpec spec(width, height, (int)names.size(), OIIO::TypeDesc::FLOAT);
    spec.x = image.window.x1;
    spec.y = format.y2 - image.window.y2;
    spec.full_x = format.x1;
    spec.full_y = format.y1;
    spec.full_width = format.width();
    spec.full_height = format.height();
    spec.channelnames = names;
    spec.alpha_channel = alphaChannel;
    spec.attribute("compression", "zip");
    spec.attribute("PixelAspectRatio", (float)image.pixelAspectRatio);

    OIIO::ImageOutput::unique_ptr output = OIIO::ImageOutput::create("openexr");
    if (!output) {
        setError(error, "no EXR writer is available: " + OIIO::geterror());

        return false;
    }
    if (!output->open(path.toStdString(), spec)) {
        setError(error, "could not write " + path.toStdString() + ": " + output->geterror());

        return false;
    }
    std::vector<float> row((std::size_t)width * names.size());
    for (int r = 0; r < height; ++r) {
        const int sourceRow = height - 1 - r;
        std::size_t base = 0;
        for (const ImagePlane& plane : image.planes) {
            const std::size_t nComps = plane.channels.size();
            const float* src = &plane.pixels[(std::size_t)sourceRow * width * nComps];
            for (int x = 0; x < width; ++x) {
                for (std::size_t c = 0; c < nComps; ++c) {
                    row[(std::size_t)x * names.size() + base + c] = src[(std::size_t)x * nComps + c];
                }
            }
            base += nComps;
        }
        if (!output->write_scanline(spec.y + r, 0, OIIO::TypeDesc::FLOAT, row.data())) {
            setError(error, "could not write " + path.toStdString() + ": " + output->geterror());
            output->close();

            return false;
        }
    }
    if (!output->close()) {
        setError(error, "could not write " + path.toStdString() + ": " + output->geterror());

        return false;
    }

    return true;
}

bool
writeThumbnail(const QString& path,
               const ImageData& image,
               const ProjectColorManagement::DisplayProcessorPtr& processor,
               std::string* error)
{
    int width = 0;
    int height = 0;
    std::vector<float> rgba = thumbnailRgba(image, &width, &height);
    if (rgba.empty()) {
        setError(error, "there is no image to make a thumbnail of");

        return false;
    }
    if (processor && processor->cpu) {
        try {
            for (int y = 0; y < height; ++y) {
                processor->applyForEightBitOutput(&rgba[(std::size_t)y * width * 4], width);
            }
        } catch (const std::exception& e) {
            setError(error, std::string("the display transform failed: ") + e.what());

            return false;
        }
    }
    std::vector<unsigned char> bytes((std::size_t)width * height * 3);
    for (std::size_t i = 0, n = (std::size_t)width * height; i < n; ++i) {
        for (int c = 0; c < 3; ++c) {
            const float v = std::min(1.f, std::max(0.f, rgba[i * 4 + c]));
            bytes[i * 3 + c] = (unsigned char)(v * 255.f + 0.5f);
        }
    }
    OIIO::ImageSpec spec(width, height, 3, OIIO::TypeDesc::UINT8);
    OIIO::ImageOutput::unique_ptr output = OIIO::ImageOutput::create("png");
    if (!output) {
        setError(error, "no PNG writer is available: " + OIIO::geterror());

        return false;
    }
    if (!output->open(path.toStdString(), spec) || !output->write_image(OIIO::TypeDesc::UINT8, bytes.data()) || !output->close()) {
        setError(error, "could not write " + path.toStdString() + ": " + output->geterror());

        return false;
    }

    return true;
}

bool
readImageFile(const QString& path,
              ImageData* image,
              std::string* error)
{
    OIIO::ImageInput::unique_ptr input = OIIO::ImageInput::open(path.toStdString());
    if (!input) {
        setError(error, "could not read " + path.toStdString() + ": " + OIIO::geterror());

        return false;
    }
    const OIIO::ImageSpec spec = input->spec();
    if (spec.deep) {
        setError(error, path.toStdString() + " holds deep data, which a snapshot cannot show");

        return false;
    }
    const int width = spec.width;
    const int height = spec.height;
    const int nch = spec.nchannels;
    if ((width <= 0) || (height <= 0) || (nch <= 0)) {
        setError(error, path.toStdString() + " holds no pixels");

        return false;
    }
    std::vector<float> data((std::size_t)width * height * nch);
    if (!input->read_image(0, 0, 0, nch, OIIO::TypeDesc::FLOAT, data.data())) {
        setError(error, "could not read " + path.toStdString() + ": " + input->geterror());

        return false;
    }
    input->close();

    image->planes.clear();
    const int top = spec.full_y + spec.full_height;
    image->format = RectI(spec.full_x, spec.full_y, spec.full_x + spec.full_width, top);
    image->window = RectI(spec.x, top - (spec.y + height), spec.x + width, top - spec.y);
    image->pixelAspectRatio = spec.get_float_attribute("PixelAspectRatio", 1.f);

    // Channels in file order, grouped by layer in order of first appearance.
    std::vector<std::vector<int>> sources;
    std::map<std::string, std::size_t> planeOfLayer;
    for (int c = 0; c < nch; ++c) {
        const std::string name = (c < (int)spec.channelnames.size()) ? spec.channelnames[(std::size_t)c] : ("C" + std::to_string(c));
        const std::size_t dot = name.rfind('.');
        const std::string layer = (dot == std::string::npos) ? colourLayerId() : name.substr(0, dot);
        const std::string channel = (dot == std::string::npos) ? name : name.substr(dot + 1);
        std::map<std::string, std::size_t>::iterator found = planeOfLayer.find(layer);
        if (found == planeOfLayer.end()) {
            found = planeOfLayer.insert(std::make_pair(layer, image->planes.size())).first;
            ImagePlane plane;
            plane.layerId = layer;
            image->planes.push_back(plane);
            sources.push_back(std::vector<int>());
        }
        image->planes[found->second].channels.push_back(channel);
        sources[found->second].push_back(c);
    }
    for (std::size_t p = 0; p < image->planes.size(); ++p) {
        ImagePlane& plane = image->planes[p];
        const std::vector<int>& from = sources[p];
        plane.pixels.resize((std::size_t)width * height * from.size());
        for (int y = 0; y < height; ++y) {
            const float* src = &data[(std::size_t)(height - 1 - y) * width * nch];
            float* dst = &plane.pixels[(std::size_t)y * width * from.size()];
            for (int x = 0; x < width; ++x) {
                for (std::size_t c = 0; c < from.size(); ++c) {
                    dst[(std::size_t)x * from.size() + c] = src[(std::size_t)x * nch + from[c]];
                }
            }
        }
    }

    return true;
}

bool
storeImage(CatalogueStorage& storage,
           const std::string& entryId,
           const ImageData& image,
           const ProjectColorManagement::DisplayProcessorPtr& processor,
           std::string* error)
{
    const std::string imageMember = CatalogueEntry::imageMember(entryId);
    const std::string thumbnailMember = CatalogueEntry::thumbnailMember(entryId);
    const bool written = writeExr(storage.stagingPath(imageMember), image, error) && writeThumbnail(storage.stagingPath(thumbnailMember), image, processor, error);
    if (!written || !storage.commitMember(imageMember, error) || !storage.commitMember(thumbnailMember, error)) {
        storage.abandonMember(imageMember);
        storage.abandonMember(thumbnailMember);

        return false;
    }

    return true;
}

ProjectColorManagement::DisplayProcessorPtr
defaultDisplayProcessor(const ProjectPtr& project)
{
    if (!project) {
        return ProjectColorManagement::DisplayProcessorPtr();
    }
    const ProjectColorManagementPtr colorManagement = project->getColorManagement();
    if (!colorManagement) {
        return ProjectColorManagement::DisplayProcessorPtr();
    }
    std::string display, view;
    project->getDefaultDisplayView(&display, &view);
    try {
        return colorManagement->getDisplayProcessor(project->getWorkingColorSpace(), display, view, std::string());
    } catch (const std::exception&) {
        return ProjectColorManagement::DisplayProcessorPtr();
    }
}

SnapResult
renderImage(const SnapRequest& request,
            ImageData* image)
{
    SnapResult result;
    const NodePtr node = request.node;
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (!effect) {
        result.error = "there is no node to snap";

        return result;
    }
    const AbortableRenderInfoPtr abortInfo = request.abortInfo ? request.abortInfo : AbortableRenderInfo::create(true, 0);
    QElapsedTimer timer;
    timer.start();

    const double time = request.frame;
    const ViewIdx view = request.view;
    const NodeMetadataConstPtr metadata = effect->getMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    RectD rod;
    bool isProjectFormat = false;
    if ((effect->getRegionOfDefinition_public(effect->getHash(), time, RenderScale::identity, view, &rod, &isProjectFormat) == eStatusFailed) || rod.isNull()) {
        result.error = node->getLabel_mt_safe() + " has nothing to render at frame " + std::to_string((int)time);

        return result;
    }
    RectI format = metadata ? metadata->getOutputFormat() : RectI();
    if (format.isNull()) {
        format = rod.toPixelEnclosing(0u, par);
    }
    std::list<ImageLayerDesc> layers;
    effect->getPresentLayers(time, view, -1, &layers);
    if (layers.empty()) {
        layers.push_back(ImageLayerDesc::getRGBAComponents());
    }

    std::map<ImageLayerDesc, ImagePtr> planes;
    {
        RenderingFlagSetter flagIsRendering(node);
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 view,
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 node->getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        FrameRequestMap requestPass;
        if (EffectInstance::computeRequestPass(time, view, 0, format.toCanonical_noClipping(0, par), node, requestPass) == eStatusFailed) {
            result.error = "the render of " + node->getLabel_mt_safe() + " could not be planned";

            return result;
        }
        frameRenderArgs.updateNodesRequest(requestPass);
        EffectInstance::RenderRoIArgs args(time,
                                           RenderScale::identity,
                                           0,
                                           view,
                                           false /*byPassCache*/,
                                           format,
                                           RectD(),
                                           layers,
                                           eImageBitDepthFloat,
                                           false /*calledFromGetImage*/,
                                           effect.get(),
                                           eStorageModeRAM,
                                           time);
        EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
        try {
            code = effect->renderRoI(args, &planes);
        } catch (const std::exception& e) {
            result.error = std::string("the render failed: ") + e.what();
        }
        if (abortInfo->isAborted() || (code == EffectInstance::eRenderRoIRetCodeAborted)) {
            result.aborted = true;
            result.error = "the snap was stopped";

            return result;
        }
        if (code != EffectInstance::eRenderRoIRetCodeOk) {
            if (result.error.empty()) {
                result.error = "the render of " + node->getLabel_mt_safe() + " failed";
            }

            return result;
        }
    }
    image->window = format;
    image->format = format;
    image->pixelAspectRatio = par;
    image->planes.clear();
    for (const ImageLayerDesc& layer : layers) {
        std::map<ImageLayerDesc, ImagePtr>::const_iterator found = planes.find(layer);
        if ((found == planes.end()) || !found->second || (found->second->getBitDepth() != eImageBitDepthFloat)) {
            continue;
        }
        image->planes.push_back(planeFromImage(layer, found->second, format));
    }
    if (image->planes.empty()) {
        result.error = "the render of " + node->getLabel_mt_safe() + " produced no image";

        return result;
    }
    result.ok = true;
    result.renderMs = (double)timer.nsecsElapsed() / 1.e6;
    result.width = format.width();
    result.height = format.height();
    result.pixelAspectRatio = par;
    result.layers = image->layerIds();

    return result;
}

bool
exportSnapshot(const CatalogueStorage& storage,
               const CatalogueEntry& entry,
               const QString& path,
               const ProjectColorManagement::DisplayProcessorPtr& processor,
               std::string* error)
{
    const std::string target = path.toStdString();
    if (!OiioWriteSupport::isWritablePath(target)) {
        setError(error, "no image format can be written to " + target);

        return false;
    }
    if (entry.imagePath.empty() || !storage.exists(entry.imagePath) || !storage.materialize(entry.imagePath, nullptr)) {
        setError(error, "the snapshot has no image");

        return false;
    }
    const QString source = storage.absolutePath(entry.imagePath);
    const QString extension = QFileInfo(path).suffix().toLower();
    if (extension == QString::fromUtf8("exr")) {
        const QString staging = path + QString::fromUtf8(".partial");
        QFile::remove(staging);
        if (!QFile::copy(source, staging)) {
            setError(error, "could not write " + staging.toStdString());

            return false;
        }
        QFile::remove(path);
        if (!QFile::rename(staging, path)) {
            QFile::remove(staging);
            setError(error, "could not write " + target);

            return false;
        }

        return true;
    }

    ImageData image;
    if (!readImageFile(source, &image, error)) {
        return false;
    }
    const ImagePlane* plane = image.colourPlane();
    const int width = image.window.width();
    const int height = image.window.height();
    if (!plane || (width <= 0) || (height <= 0)) {
        setError(error, "the snapshot has no colour layer");

        return false;
    }
    const std::string formatName = OiioWriteSupport::formatNameForWritableExtension(extension.toStdString());
    const OiioWriteSupport::DataType dataType = OiioWriteSupport::autoDataType(formatName, extension.toStdString());
    const bool integer = (dataType != OiioWriteSupport::DataType::Half) && (dataType != OiioWriteSupport::DataType::Float) && (dataType != OiioWriteSupport::DataType::Double);
    const OiioWriteSupport::FormatCaps caps = OiioWriteSupport::capabilities(formatName);
    const int nOut = caps.alpha ? 4 : 3;

    int r = -1, g = -1, b = -1, a = -1;
    const int nComps = (int)plane->channels.size();
    for (int c = 0; c < nComps; ++c) {
        const std::string channel = channelOnly(plane->channels[(std::size_t)c]);
        if ((channel == "R") || (channel == "r")) {
            r = c;
        } else if ((channel == "G") || (channel == "g")) {
            g = c;
        } else if ((channel == "B") || (channel == "b")) {
            b = c;
        } else if ((channel == "A") || (channel == "a")) {
            a = c;
        }
    }
    if (r < 0) {
        r = (nComps > 0) ? 0 : -1;
        g = (nComps > 1) ? 1 : r;
        b = (nComps > 2) ? 2 : g;
    }
    // Scanlines from the top, as files store them.
    std::vector<float> pixels((std::size_t)width * height * 4);
    for (int y = 0; y < height; ++y) {
        const float* src = &plane->pixels[(std::size_t)(height - 1 - y) * width * nComps];
        float* dst = &pixels[(std::size_t)y * width * 4];
        for (int x = 0; x < width; ++x) {
            const float* px = src + (std::size_t)x * nComps;
            dst[x * 4 + 0] = (r >= 0) ? px[r] : 0.f;
            dst[x * 4 + 1] = (g >= 0) ? px[g] : 0.f;
            dst[x * 4 + 2] = (b >= 0) ? px[b] : 0.f;
            dst[x * 4 + 3] = (a >= 0) ? px[a] : 1.f;
        }
    }
    if (integer && processor && processor->cpu) {
        try {
            for (int y = 0; y < height; ++y) {
                processor->applyForEightBitOutput(&pixels[(std::size_t)y * width * 4], width);
            }
        } catch (const std::exception& e) {
            setError(error, std::string("the display transform failed: ") + e.what());

            return false;
        }
    }
    if (nOut == 3) {
        for (std::size_t i = 0, n = (std::size_t)width * height; i < n; ++i) {
            pixels[i * 3 + 0] = pixels[i * 4 + 0];
            pixels[i * 3 + 1] = pixels[i * 4 + 1];
            pixels[i * 3 + 2] = pixels[i * 4 + 2];
        }
        pixels.resize((std::size_t)width * height * 3);
    }

    OIIO::ImageSpec spec(width, height, nOut, OiioWriteSupport::dataTypeOiio(dataType));
    spec.alpha_channel = (nOut == 4) ? 3 : -1;
    spec.attribute("PixelAspectRatio", (float)image.pixelAspectRatio);
    OIIO::ImageOutput::unique_ptr output = OIIO::ImageOutput::create(formatName);
    if (!output) {
        setError(error, "no writer for " + target + ": " + OIIO::geterror());

        return false;
    }
    const std::string staging = target + ".partial." + extension.toStdString();
    if (!output->open(staging, spec) || !output->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) || !output->close()) {
        setError(error, "could not write " + target + ": " + output->geterror());
        QFile::remove(QString::fromStdString(staging));

        return false;
    }
    QFile::remove(path);
    if (!QFile::rename(QString::fromStdString(staging), path)) {
        QFile::remove(QString::fromStdString(staging));
        setError(error, "could not write " + target);

        return false;
    }

    return true;
}

SnapResult
shownImage(const SnapRequest& request,
           ImageData* image)
{
    SnapResult result;
    const ImagePtr& shown = request.shown;
    if (!shown || (shown->getBitDepth() != eImageBitDepthFloat)) {
        result.error = "the viewer shows no image to keep";

        return result;
    }
    const RectI format = request.shownFormat.isNull() ? shown->getBounds() : request.shownFormat;
    if (format.isNull()) {
        result.error = "the viewer shows an empty image";

        return result;
    }
    image->window = format;
    image->format = format;
    image->pixelAspectRatio = request.shownPixelAspectRatio;
    image->planes.clear();
    image->planes.push_back(planeFromImage(shown->getComponents(), shown, format));
    result.ok = true;
    result.width = format.width();
    result.height = format.height();
    result.pixelAspectRatio = request.shownPixelAspectRatio;
    result.layers = image->layerIds();
    const RectI needed = request.shownRoD.isNull() ? RectI() : request.shownRoD.intersect(format);
    const bool cropped = !needed.isNull() && !shown->getBounds().contains(needed);
    result.incomplete = request.shownIncomplete || cropped || (request.shownMipmapLevel > 0);

    return result;
}

SnapResult
snapImageInput(const SnapRequest& request,
               CatalogueStorage& storage,
               const std::string& entryId)
{
    ImageData image;
    SnapResult result = request.shown ? shownImage(request, &image) : renderImage(request, &image);
    if (!result.ok) {
        return result;
    }
    ProjectColorManagement::DisplayProcessorPtr processor = request.display;
    if (!processor && request.node && request.node->getApp()) {
        processor = defaultDisplayProcessor(request.node->getApp()->getProject());
    }
    std::string error;
    if (!storeImage(storage, entryId, image, processor, &error)) {
        result.ok = false;
        result.error = error;

        return result;
    }
    if (request.abortInfo && request.abortInfo->isAborted()) {
        QFile::remove(storage.absolutePath(CatalogueEntry::imageMember(entryId)));
        QFile::remove(storage.absolutePath(CatalogueEntry::thumbnailMember(entryId)));
        result.ok = false;
        result.aborted = true;
        result.error = "the snap was stopped";
    }

    return result;
}

SnapJob::SnapJob(const AbortableRenderInfoPtr& abortInfo)
    : _abortInfo(abortInfo)
    , _done(false)
{
}

void
SnapJob::abort()
{
    if (_abortInfo) {
        _abortInfo->setAborted();
    }
}

bool
SnapJob::isAborted() const
{
    return _abortInfo && _abortInfo->isAborted();
}

bool
SnapJob::isDone() const
{
    std::lock_guard<std::mutex> locker(_mutex);

    return _done;
}

SnapResult
SnapJob::wait() const
{
    std::unique_lock<std::mutex> locker(_mutex);
    _cond.wait(locker, [this] { return _done; });

    return _result;
}

void
SnapJob::finish(const SnapResult& result)
{
    {
        std::lock_guard<std::mutex> locker(_mutex);
        _done = true;
        _result = result;
    }
    _cond.notify_all();
}

void
runOnCapturePool(const std::function<void()>& work)
{
    capturePool()->start([work] {
        work();
        appPTR->getAppTLS()->cleanupTLSForThread();
    });
}

void
waitForCapturePool()
{
    capturePool()->waitForDone();
}

SnapJobPtr
startSnap(SnapRequest request,
          const CatalogueStoragePtr& storage,
          const std::string& entryId,
          const std::function<void(const SnapResult&)>& done)
{
    if (!request.abortInfo) {
        request.abortInfo = AbortableRenderInfo::create(true, 0);
    }
    if (!request.display && request.node && request.node->getApp()) {
        request.display = defaultDisplayProcessor(request.node->getApp()->getProject());
    }
    SnapJobPtr job = std::make_shared<SnapJob>(request.abortInfo);
    runOnCapturePool([request, storage, entryId, done, job] {
        SnapResult result;
        if (job->isAborted()) {
            result.aborted = true;
            result.error = "the snap was stopped";
        } else {
            result = snapImageInput(request, *storage, entryId);
        }
        if (done) {
            done(result);
        }
        job->finish(result);
    });

    return job;
}

} // namespace RenderCatalogueCapture

NATRON_NAMESPACE_EXIT
