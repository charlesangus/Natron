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

#ifndef Engine_RenderCatalogueCapture_h
#define Engine_RenderCatalogueCapture_h

#include "Global/Macros.h"

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RectI.h"
#include "Engine/RenderCatalogue.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace RenderCatalogueCapture {
/**
 * @brief One layer of a snapshot image, scene-linear floats.
 **/
struct ImagePlane {
    // ImageLayerDesc::getLayerID(); the colour layer's channels are written to files bare.
    std::string layerId;
    std::vector<std::string> channels;
    // Row-major over the image window from its bottom row, interleaved in channels order.
    std::vector<float> pixels;
};

struct ImageData {
    // Pixel coordinates, y up.
    RectI window;
    // The frame the window sits in; the files' display window.
    RectI format;
    double pixelAspectRatio = 1.;
    std::vector<ImagePlane> planes;

    // The colour layer, else the first; null without planes.
    const ImagePlane* colourPlane() const;
    std::vector<std::string> layerIds() const;
};

// A width x height image of the colour layer alone, from interleaved RGBA rows bottom-up.
ImageData rgbaImage(int width, int height, std::vector<float> rgba);

// How many pixels the longer side of a thumbnail has at most.
inline constexpr int kThumbnailSize = 256;

/**
 * @brief Writes a single-part, zip-compressed 32-bit float EXR. The colour layer's channels are
 * named R, G, B, A, every other layer's <layer>.<channel>.
 **/
bool writeExr(const QString& path, const ImageData& image, std::string* error);

/**
 * @brief Writes an 8-bit RGB PNG of the colour plane at most kThumbnailSize pixels on its longer
 * side, through processor (no transform when null).
 **/
bool writeThumbnail(const QString& path,
                    const ImageData& image,
                    const ProjectColorManagement::DisplayProcessorPtr& processor,
                    std::string* error);

/**
 * @brief Reads every channel of a flat image file, grouping layer.channel names into layers and
 * bare names into the colour layer.
 **/
bool readImageFile(const QString& path, ImageData* image, std::string* error);

/**
 * @brief Writes image and its thumbnail as the entry's members of storage. Both go to staging files
 * first and move into place together, so a reader never sees one without the other.
 **/
bool storeImage(CatalogueStorage& storage,
                const std::string& entryId,
                const ImageData& image,
                const ProjectColorManagement::DisplayProcessorPtr& processor,
                std::string* error);

// The processor for the project's default display and view.
ProjectColorManagement::DisplayProcessorPtr defaultDisplayProcessor(const ProjectPtr& project);

/**
 * @brief Writes the entry's image to path in the format its extension names, refusing an extension
 * no Write accepts (OiioWriteSupport::isWritablePath). An .exr target is a copy, every layer kept.
 * Any other format gets the colour layer alone, RGBA where the format holds alpha. Integer formats
 * are encoded through processor when one is given, so that they look as the viewer shows them;
 * floating-point formats stay scene-linear. Blocks on file IO: call it off the main thread.
 **/
bool exportSnapshot(const CatalogueStorage& storage,
                    const CatalogueEntry& entry,
                    const QString& path,
                    const ProjectColorManagement::DisplayProcessorPtr& processor,
                    std::string* error);

struct SnapRequest {
    NodePtr node;
    double frame = 0.;
    ViewIdx view = ViewIdx(0);
    // Null for the project's default display and view.
    ProjectColorManagement::DisplayProcessorPtr display;
    // Null for one made for the snap.
    AbortableRenderInfoPtr abortInfo;
    // When set, the snap keeps this float image as the viewer shows it instead of rendering the
    // node again: a progressive input would otherwise render to its last sample a second time.
    ImagePtr shown;
    // shown's format in its pixel coordinates; shown's bounds when null.
    RectI shownFormat;
    double shownPixelAspectRatio = 1.;
    // shown is a pass before the render's last.
    bool shownIncomplete = false;
    // shown's region of definition in its pixel coordinates, null to take shown as covering it.
    RectI shownRoD;
    // The level shown was rendered at: one above 0 holds less than the full resolution.
    unsigned int shownMipmapLevel = 0;
};

struct SnapResult {
    bool ok = false;
    bool aborted = false;
    std::string error;
    double renderMs = 0.;
    int width = 0;
    int height = 0;
    double pixelAspectRatio = 1.;
    std::vector<std::string> layers;
    bool incomplete = false;
};

/**
 * @brief Renders every layer of the node's output at full resolution over its format, reusing
 * cached images, on the calling thread.
 **/
SnapResult renderImage(const SnapRequest& request, ImageData* image);

/**
 * @brief The image of a request with shown set, over its format, without rendering. Never refuses
 * an incomplete one. The result is incomplete when shown is, when shown misses part of its region
 * of definition inside the format, as a viewer zoomed in holds only what it draws, or when it was
 * rendered at a reduced level.
 **/
SnapResult shownImage(const SnapRequest& request, ImageData* image);

/**
 * @brief renderImage(), or shownImage() when the request has an image shown, then storeImage(). An
 * aborted snap leaves no file behind.
 **/
SnapResult snapImageInput(const SnapRequest& request, CatalogueStorage& storage, const std::string& entryId);

/**
 * @brief A snap running on the capture pool.
 **/
class SnapJob {
public:
    explicit SnapJob(const AbortableRenderInfoPtr& abortInfo);

    void abort();
    bool isAborted() const;
    bool isDone() const;
    // Blocks until the snap and its callback are done.
    SnapResult wait() const;

    void finish(const SnapResult& result);

private:
    AbortableRenderInfoPtr _abortInfo;
    mutable std::mutex _mutex;
    mutable std::condition_variable _cond;
    bool _done;
    SnapResult _result;
};

typedef std::shared_ptr<SnapJob> SnapJobPtr;

/**
 * @brief snapImageInput() on the capture pool. done runs on the pool's thread. The default display
 * processor is resolved here, so call it from the main thread.
 **/
SnapJobPtr startSnap(SnapRequest request,
                     const CatalogueStoragePtr& storage,
                     const std::string& entryId,
                     const std::function<void(const SnapResult&)>& done);

/**
 * @brief Runs work on the capture pool, a pool of its own so that snaps never hold the threads the
 * render scheduler runs frames on.
 **/
void runOnCapturePool(const std::function<void()>& work);

// Blocks until the capture pool has nothing queued or running.
void waitForCapturePool();
} // namespace RenderCatalogueCapture

NATRON_NAMESPACE_EXIT

#endif // Engine_RenderCatalogueCapture_h
