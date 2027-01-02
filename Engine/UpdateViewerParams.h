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

#ifndef Natron_Engine_UpdateViewerParams_h
#define Natron_Engine_UpdateViewerParams_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include "Global/EdgeMode.h"
#include "Global/Enums.h"

#include "Engine/BufferableObject.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/FrameKey.h"
#include "Engine/GpuContext.h"
#include "Engine/ViewerHandoff.h"
#endif
#include "Engine/ProjectColorManagement.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/TextureRect.h"


NATRON_NAMESPACE_ENTER

/// parameters send from the scheduler thread to updateViewer() (which runs in the main thread)
class UpdateViewerParams
    : public BufferableObject
{
public:

    struct CachedTile
    {
        TextureRect rect;
        RectI rectRounded;
        // This is a pointer to the data held in the cache. If this is set the ramBuffer is no more than cachedFrame->data()
        // use a shared_ptr here, so that the cache entry is never released before the end of updateViewer()
        FrameEntryPtr cachedData;
        bool isCached;
        unsigned char* ramBuffer; // a pointer to the RAM buffer held either by the cached frame or allocated by malloc()
        std::size_t bytesCount; // number of bytes in the texture


        CachedTile()
            : rect(), rectRounded(), cachedData(), isCached(false), ramBuffer(0), bytesCount(0) {}
    };

#ifdef NATRON_HAVE_GPU
    // A tile of a device frame to be written to the viewer cache from the display buffer: the key it is
    // looked up under and where its tileSize x tileSize buffer sits in the texture.
    struct DeviceCacheTile {
        FrameKey key;
        RectI rectRounded;
    };
#endif

    UpdateViewerParams()
        : mustFreeRamBuffer(false)
        , textureIndex(0)
        , time(0)
        , view(0)
        , depth()
        , gain(1.)
        , gamma(1.)
        , offset(0.)
        , mipmapLevel(0)
        , displayProcessor()
        , layer()
        , alphaLayer()
        , alphaChannelName()
        , tiles()
        , tileSize(0)
        , nbCachedTile(0)
        , colorImage()
#ifdef NATRON_HAVE_GPU
        , deviceColor()
        , deviceProcess()
        , deviceStats()
        , deviceCacheTiles()
        , deviceRootHold()
#endif
        , rod()
        , edgeMode(EdgeMode::Black)
        , pixelAspectRatio(1.)
        , abortInfo()
        , isSequential(false)
        , isPartialRect(false)
        , refining(false)
        , refineSamples(-1)
        , refineTargetSamples(-1)
        , refinePaused(false)
        , isViewerPaused(false)
        , recenterViewport(false)
        , viewportCenter()
    {
    }

    virtual ~UpdateViewerParams()
    {
        if (mustFreeRamBuffer) {
            assert(tiles.size() == 1);
            free(tiles.front().ramBuffer);
        }
    }

    virtual std::size_t sizeInRAM() const OVERRIDE FINAL
    {
        std::size_t ret = 0;

        for (std::list<CachedTile>::const_iterator it = tiles.begin(); it != tiles.end(); ++it) {
            ret += it->bytesCount;
        }

        return ret;
    }

    bool mustFreeRamBuffer; // set to true when !cachedFrame, in this case we have only 1 tile
    int textureIndex; // The texture index (for input A or B)
    int time; // the frame
    ViewIdx view; // the view
    ImageBitDepthEnum depth; // bitdepth of the texture
    double gain; // viewer gain
    double gamma; // viewer gamma
    double offset; // viewer offset
    unsigned int mipmapLevel; // viewer mipmaplevel
    ProjectColorManagement::DisplayProcessorPtr displayProcessor; // look + display/view; null applies no transform
    ImageLayerDesc layer; // the image layer
    ImageLayerDesc alphaLayer; // the alpha layer
    std::string alphaChannelName; // the alpha channel name
    std::list<CachedTile> tiles;
    int tileSize;
    int nbCachedTile;

    // The image which was used to make the texture
    ImagePtr colorImage;

    // Under a Viewer Process, the image of the input it read, at the same level and RoI as colorImage.
    ImagePtr preProcessImage;

#ifdef NATRON_HAVE_GPU
    // The colour plane in device memory, for the viewer process to run on the GPU; the tiles then hold no RAM buffer
    // and colorImage is null.
    GpuDeviceImagePtr deviceColor;

    // The viewer process deviceColor goes through, with rect in the pixel coordinates of roi.
    ViewerHandoffParams deviceProcess;

    // Counts the frames whose hand-off is refused on the main thread.
    RenderStatsPtr deviceStats;

    // Set when the frame may enter the viewer cache; empty otherwise.
    std::vector<DeviceCacheTile> deviceCacheTiles;

    // Keeps deviceColor on the device, out of reach of the pool's eviction, until the frame is shown or dropped.
    std::shared_ptr<void> deviceRootHold;
#endif

    // The RoD of the src image
    RectD rod;

    // What the src image holds past rod; the viewer displays it there without rod growing.
    EdgeMode edgeMode;

    // The hash of the input the image was rendered from, under the viewer's context for it.
    U64 inputHash = 0;

    // The RoI of the viewer, rounded to the tile size
    RectI roi,roiNotRoundedToTileSize;

    // The Par of the input image
    double pixelAspectRatio;

    // Abort data held so that we know if this frame is aborted
    AbortableRenderInfoPtr abortInfo;

    // Is this during playback ?
    bool isSequential;

    // Is this a marker overlay used when tracking ?
    bool isPartialRect;

    // The frame is a pass of a render still refining: shown, never cached, and asked for again once shown.
    bool refining;

    // The samples gathered and wanted by the USDRender the frame is a pass of, -1 where the renderer reported none.
    int refineSamples;
    int refineTargetSamples;

    // Pause Refinement is on for that USDRender, so no pass follows this one.
    bool refinePaused;

    // Is the viewer paused ?
    bool isViewerPaused;

    // Should we center the viewer on the viewportCenter
    bool recenterViewport;
    Point viewportCenter;
};


NATRON_NAMESPACE_EXIT


#endif // ifndef Natron_Engine_UpdateViewerParams_h
