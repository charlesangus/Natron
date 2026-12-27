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

#ifndef Engine_Nodes_Scene_TexelSplat_h
#define Engine_Nodes_Scene_TexelSplat_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Global/Enums.h"

#include "Engine/Nodes/Scene/PaintMeshIndex.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/TexelPages.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/RectI.h"
#include "Engine/RotoStrokeDabs.h"

namespace gpu {
class GpuTexelPaint;
}

NATRON_NAMESPACE_ENTER

/**
 * @brief Paints strokes straight into the UDIM texels of the meshes under them. Each dab is found
 * on the surface through the session camera, and its footprint is drawn over the triangles it
 * touches in their own UV layout, so paint that crosses a UV seam or a tile boundary lands on both
 * sides with falloff measured on the mesh, and the texels between UV islands stay untouched.
 *
 * The brushes are RotoPaint's, with its formulas: the dabs of a stroke build its mask, by the
 * stroke's build-up rule, and the brush then blends what it makes into the texels under that mask.
 * Smear is the exception, as in RotoPaint: each of its dabs copies what lies behind it in turn.
 *
 * Texel lists are built in parallel and laid in dab order page by page, so the result does not
 * depend on the number of threads.
 **/
namespace TexelSplat {
enum FootprintEnum {
    // Within the dab's radius, in world units at the depth of the surface under its centre, of that point.
    eFootprintSurface = 0,
    // What the dab's disc covers in the view.
    eFootprintView
};

/**
 * @brief Which target mesh's UV layout covers each texel, as USDTexturePaintCache::composeTile()
 * lays the meshes out: the last mesh covering a texel owns it.
 **/
class Coverage {
public:
    // Over index's targets as they are now; index must outlive the coverage and not be rebuilt.
    Coverage(const PaintMeshIndex& index, int tileSize);
    ~Coverage();

    Coverage(const Coverage&) = delete;
    Coverage& operator=(const Coverage&) = delete;

    int tileSize() const;

    // owner[x - rect.x1 + (y - rect.y1) * rect.width()]: the owning target's index, or -1.
    void owners(int tile, const RectI& rect, int* owner) const;

    // The tiles some target triangle covers, in order.
    std::vector<int> tiles() const;

    // Roughly what the coverage holds in memory, its bins of triangles by page.
    std::size_t byteSize() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

/**
 * @brief The base a mesh's own look gives its texels when there is no base file: colours[m], alpha
 * 1, on the texels target m owns, transparent black elsewhere.
 **/
TexelPages::BaseFill meshColourBase(const std::shared_ptr<const Coverage>& coverage,
                                    const std::vector<PXR_NS::GfVec3f>& colours);

/**
 * @brief The paint space strokes are laid in for a camera, USDTexturePaintView::paintSpaceBounds() of
 * its aspect, and the frustum that sees it.
 **/
struct PaintView {
    PXR_NS::GfFrustum frustum;
    PXR_NS::GfMatrix4d worldToCamera;
    PXR_NS::GfMatrix4d viewProjection;
    bool perspective = true;
    double viewHeight = 1.;
    double width = 1.;
    double height = 1.;

    bool init(const SceneRaster::ExplicitCamera& camera, std::string* error) WARN_UNUSED_RETURN;

    // The world size of one paint-space unit at p; 0 behind a perspective camera.
    double worldPerUnit(const PXR_NS::GfVec3d& p) const;

    bool project(const PXR_NS::GfVec3d& p, double* x, double* y) const;

    PXR_NS::GfRay ray(double x, double y) const;
};

/**
 * @brief Where the Surface footprint centres a dab at paint-space (x, y): the nearest surface under
 * it, and the world size of one paint-space unit there. False when the dab lays nothing.
 **/
bool surfaceCentre(const PaintMeshIndex& index,
                   const PaintView& view,
                   double x,
                   double y,
                   PXR_NS::GfVec3d* centre,
                   double* worldPerUnit) WARN_UNUSED_RETURN;

/**
 * @brief The GPU painter that the strokes of one paint context share, so that the meshes, the
 * camera's depth map and the surface map stay on the device from one stroke to the next while they
 * still hold. A stroke made without one has a painter of its own.
 **/
class DeviceCache {
public:
    struct Implementation;

    DeviceCache();
    ~DeviceCache();
    DeviceCache(const DeviceCache&) = delete;
    DeviceCache& operator=(const DeviceCache&) = delete;

    Implementation& implementation() { return *_imp; }

private:
    std::unique_ptr<Implementation> _imp;
};

struct Context {
    const PaintMeshIndex* index = nullptr;
    // For the seam gutter: texels no target covers take the paint laid beside them.
    const Coverage* coverage = nullptr;
    SceneRaster::ExplicitCamera camera;
    FootprintEnum footprint = eFootprintSurface;
    TexelPages* pages = nullptr;
    int plane = 0;
    // What Eraser restores, Reveal reveals and Clone copies from when it copies the base; transparent
    // black when null. Never written.
    TexelPages* base = nullptr;
    // As TextureProjection::Args::depthBias.
    double depthBias = 0.01;
    // 0 for the effect's share of the machine.
    int threads = 0;
    /**
     * Whether a texel's visibility, tested once, serves every dab over it for the rest of the stroke.
     * False tests every texel of every dab on its own and sorts each dab's texels whole: the same
     * paint, slower, kept to check the shared tests against.
     **/
    bool reuseVisibility = true;
    /**
     * Whether every stroke the GPU can lay, as TexelSplat.cpp's layableOnDevice() judges its brush
     * and through sampler, may be laid on the application's GPU, when it has one that can. The GPU
     * tests visibility against a depth map, so texels beside an occlusion edge may differ from the
     * CPU's; reuseVisibility and the visibility counters are the CPU's alone.
     **/
    bool gpu = true;
    /**
     * Called with pages before the first write to any of them, so that they can be journalled; may
     * be called more than once per stroke, with pages not passed before.
     **/
    std::function<bool(const std::vector<TexelPages::PageKey>& pages, std::string* error)> beforeWrite;
    // When set and true, painting stops and paint() returns false with an empty error.
    std::function<bool()> cancelled;
    // Shared by the strokes laid with it, one at a time or not; not part of what a stroke is laid with.
    std::shared_ptr<DeviceCache> device;
    /**
     * Whether a stroke laid on the GPU keeps what it lays there, for laidOnDevice to hand on, until a
     * paint() without it reads the pages the stroke changed back into pages, once. Neither this nor
     * the two below are part of what a stroke is laid with.
     **/
    bool holdOnDevice = false;
    // With holdOnDevice, whether the pages around those a stroke paints are read with them, for the
    // device's compose() that laidOnDevice is expected to run: what it reads them from, pages, must
    // not change before it does.
    bool composeAround = false;
    // With composeAround, the windows the compose is clipped to, as gpu::GpuTexelPaint::Compose's
    // windows: the pages around wholly outside a tile and plane's window are not read.
    std::map<std::pair<int, int>, std::array<int, 4>> composeWindows;
    // Called, with the device's paint to itself, once a paint() laid its dabs on the GPU, before
    // anything is read back.
    std::function<void(gpu::GpuTexelPaint& paint)> laidOnDevice;
    // Called before the device paint that laidOnDevice was handed is released.
    std::function<void()> releasingDevice;
    /**
     * Whether a tile and plane's base is resident on the device, and with what identity, as
     * uploadResident() put it there: the GPU then expands the base pages it reads from it instead of
     * having them read and uploaded. Only consulted for pages nothing has written to.
     **/
    std::function<bool(int tile, int plane, std::uint64_t* identity)> residentBase;
    /**
     * As residentBase, for base: true only where base reads the very texels the resident uploads
     * hold, so that the GPU expands the base pages Eraser, Reveal and Clone read from them.
     **/
    std::function<bool(int tile, int plane, std::uint64_t* identity)> residentBaseOfBase;
    /**
     * Whether a Clone stroke laid on the GPU reads the painted pages its source is about to reach on
     * a worker of its own, ahead of the paint()s that copy from them. The paint is the same either
     * way, so changing it never lays a stroke again.
     **/
    bool prefetchSources = true;
};

// What a stroke's paint()s cost on the GPU.
struct DeviceStats {
    // Laying the stroke on the GPU less submitWaitNs: planning dabs, reading pages, packing uploads.
    std::uint64_t hostNs = 0;
    // From each submit until the device finished it.
    std::uint64_t submitWaitNs = 0;
    std::uint64_t submits = 0;
    // The paint()s that laid on the GPU, over which submits are spread.
    std::uint64_t lays = 0;
    // The file bands decoded while the stroke read pages, other readers' meanwhile included.
    std::uint64_t bandDecodes = 0;
    std::uint64_t pagesRead = 0;
    std::uint64_t pagesUploaded = 0;
    std::uint64_t pagesReadBack = 0;
    // Submits waited for to read pages back, and those of them while the stroke was held on the device,
    // which should be none.
    std::uint64_t readBacks = 0;
    std::uint64_t heldReadBacks = 0;
    // Pages another stroke left on the device that were copied there as the stroke first laid on them.
    std::uint64_t pagesJournalled = 0;
    // The pages around those painted that the device read to compose the stroke's texels.
    std::uint64_t composeAroundPagesRead = 0;
    // The pages laid on or read around the stroke that were expanded from resident base tiles.
    std::uint64_t pagesFromResident = 0;
    // Clone's source pages: those read ahead on the prefetch worker, those of them a paint() took
    // instead of reading them, and those a paint() still read on the host itself.
    std::uint64_t sourcePagesPrefetched = 0;
    std::uint64_t sourcePrefetchHits = 0;
    std::uint64_t sourcePagesRead = 0;
    // Clone and blur batches laid in their probe's submit from the source pages already on the device,
    // and those of them laid again in a second submit as their probe marked a page the device lacked.
    std::uint64_t probedLays = 0;
    std::uint64_t probedLayMisses = 0;
    std::uint64_t surfaceChunks = 0;
    std::uint64_t meshUploads = 0;
    std::uint64_t depthMaps = 0;
    // The dabs planned for the device; of them, those whose centre or footprint found no triangle,
    // and those with triangles that reached no page. The batches that reached no page at all.
    std::uint64_t dabs = 0;
    std::uint64_t dabMisses = 0;
    std::uint64_t dabsWithoutPages = 0;
    std::uint64_t emptyBatches = 0;
};

/**
 * @brief A ThroughSampler's image as the GPU samples it. A placed image maps a paint-space (x, y) to
 * its (u, v) as u = m0 x + m1 y + m2, v = m3 x + m4 y + m5 by paintToImage. A projected one maps a
 * world point, a row vector, to its clip space by worldToImage and to its camera's view space by
 * worldToView, and finds a paint-space point's world point by casting it through view, of
 * viewWidth by viewHeight paint units, into index.
 **/
struct ThroughImage {
    enum KindEnum {
        eKindNone,
        eKindPlaced,
        eKindProjected
    };

    KindEnum kind = eKindNone;
    // Holds rgba; the device uploads the image again only when this changes.
    std::shared_ptr<const void> owner;
    // width x height float RGBA, row 0 at the bottom.
    const float* rgba = nullptr;
    int width = 0;
    int height = 0;
    double paintToImage[6] = {};
    double worldToImage[16] = {};
    double worldToView[16] = {};
    const PaintMeshIndex* index = nullptr;
    PXR_NS::GfFrustum view;
    double viewWidth = 0.;
    double viewHeight = 0.;
};

/**
 * @brief Colour for a stroke to take from somewhere other than the base: an image placed on the
 * paint, or one projected from a camera onto the world. Both return false where there is nothing,
 * which leaves the texel as it was.
 **/
class ThroughSampler {
public:
    virtual ~ThroughSampler() { }

    virtual bool sampleWorld(const double pos[3], float rgba[4]) const = 0;

    virtual bool samplePaint(double x, double y, float rgba[4]) const = 0;

    // False where the GPU cannot sample this the way samplePaint() and sampleWorld() do.
    virtual bool deviceImage(ThroughImage* /*image*/) const { return false; }
};

struct Stroke {
    RotoStrokeType type = eRotoStrokeTypeSolid;
    // In paint space (USDTexturePaintView::paintSpaceBounds() of the camera's aspect) at mipmap level 0.
    RotoStrokeDabs::Strokes points;
    // The sub-strokes ahead of points, in the same space. Nothing changes a list once it is here, so
    // that LiveStroke knows one it laid by its pointer.
    std::vector<std::shared_ptr<const RotoStrokeDabs::StrokePoints>> sharedPoints;
    RotoStrokeDabs::BrushParams brush;
    bool buildUp = false;
    double opacity = 1.;
    double color[3] = { 1., 1., 1. };
    // R, G, B, A: the channels the stroke writes.
    bool channels[4] = { true, true, true, true };
    // Blur's and Sharpen's size, in paint-space pixels.
    double effectStrength = 15.;
    /**
     * Clone: the paint-space point a point of the stroke copies from, sourceTransform times (x, y, 1),
     * row-major.
     **/
    double sourceTransform[9] = { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
    // Clone copies the base rather than the paint under the stroke.
    bool cloneFromBase = false;
    // With cloneFromBase, the base at another frame than context.base's, read instead of it. Never written.
    TexelPages* cloneBase = nullptr;
    /**
     * Reveal and Clone take their colour from this rather than the base. Reveal asks samplePaint
     * for sourceTransform times the projected texel when throughScreen is set and sampleWorld for
     * the texel's position when not; Clone always asks samplePaint, offset by sourceTransform.
     **/
    std::shared_ptr<const ThroughSampler> through;
    bool throughScreen = true;

    std::size_t subStrokeCount() const { return sharedPoints.size() + points.size(); }
};

/**
 * @brief Lays stroke into context.pages, which are written only once the whole stroke is worked
 * out. False with *error set when a page cannot be read or written or the camera is degenerate;
 * false with *error empty and the pages untouched when context.cancelled returns true first.
 **/
bool paint(const Context& context, const Stroke& stroke, std::string* error) WARN_UNUSED_RETURN;

enum BackendEnum {
    // Not laid yet.
    eBackendNone = 0,
    eBackendCpu,
    eBackendGpu
};

// Why a stroke the GPU could have laid is laid on the CPU.
extern const char* const kFallbackNoGpu;
extern const char* const kFallbackUnsupportedDevice;
extern const char* const kFallbackBrush;
extern const char* const kFallbackDeviceError;
extern const char* const kFallbackOutOfMemory;
extern const char* const kFallbackTooLarge;

/**
 * @brief A copy to the pages of what a stroke held on the device laid, made by LiveStroke::syncHeld()
 * without recording any device work: the copy off the device starts as it lands, or before anything
 * else uses the device's painter. Until it lands, the pages lack it: whatever reads or writes them
 * first calls landSyncs(), but for a stroke laid on the device, which takes the pages from there.
 **/
class PageSync {
public:
    ~PageSync();

    PageSync(const PageSync&) = delete;
    PageSync& operator=(const PageSync&) = delete;

    /**
     * Lands every sync of the same pages started before this one, then waits for the copy and writes
     * the pages. Once landed or failed it returns at once. False when cancelled returned true first,
     * which leaves it to a later call, or when it failed: the device was lost, and the pages lack the
     * paint for good.
     **/
    bool land(const std::function<bool()>& cancelled);
    bool landed() const;
    bool failed() const;
    // Whether the copy off the device has started; true for a sync with nothing on the device.
    bool copyStarted() const;
    const std::vector<TexelPages::PageKey>& keys() const;

    struct Implementation;

private:
    friend class LiveStroke;
    PageSync();

    std::unique_ptr<Implementation> _imp;
};
typedef std::shared_ptr<PageSync> PageSyncPtr;

// The buffers a PageSync::land() unpacks its download into.
struct PageSyncBuffers {
    std::vector<float> texels;
    std::vector<std::uint8_t> laid;
};

// Lends buffers to every PageSync::land() on this thread while it lives, which then keep their
// capacity from one land to the next.
class PageSyncBuffersLent {
public:
    explicit PageSyncBuffersLent(PageSyncBuffers& buffers);
    ~PageSyncBuffersLent();

    PageSyncBuffersLent(const PageSyncBuffersLent&) = delete;
    PageSyncBuffersLent& operator=(const PageSyncBuffersLent&) = delete;

private:
    PageSyncBuffers* _before;
};

/**
 * @brief Lands every sync of pages still owed to them, as PageSync::land(). True when there was none
 * or all landed.
 **/
bool landSyncs(TexelPages* pages, const std::function<bool()>& cancelled, std::string* error) WARN_UNUSED_RETURN;

// After pages were cleared or dropped: the syncs owed to them are dropped unlanded.
void forgetSyncs(const TexelPages* pages);

/**
 * @brief One stroke laid into context.pages as it grows. Each paint() lays only the dabs added since
 * the one before, and leaves the pages exactly as paint() of the whole stroke would. When an earlier
 * dab, a setting or the context but for its callbacks changed, the pages the stroke wrote are put
 * back and it is laid again from its start.
 *
 * While the stroke lives, nothing else may write context.pages, which must outlive it.
 **/
class LiveStroke {
public:
    // Without a journal, the stroke can be laid only once.
    explicit LiveStroke(bool keepsJournal = true);
    ~LiveStroke();

    LiveStroke(const LiveStroke&) = delete;
    LiveStroke& operator=(const LiveStroke&) = delete;

    /**
     * As TexelSplat::paint(). Cancelled, or failing before it writes, it leaves the pages as the
     * last paint() did; failing as it writes, it leaves the stroke to be laid again by the next.
     **/
    bool paint(const Context& context, const Stroke& stroke, std::string* error) WARN_UNUSED_RETURN;

    /**
     * The pages the stroke wrote, as they were before it; the stroke cannot be laid after this. A stroke
     * still held on a DeviceCache's device leaves its pages there for the next stroke laid with it, which
     * takes them as they are; otherwise they are read back into the pages when another stroke needs the
     * device. incomplete, when given, is set to why the journal lacks pages it could not take, and
     * cleared when it holds them all.
     **/
    std::vector<TexelPages::Snapshot> takeJournal(std::string* incomplete = nullptr);

    /**
     * After a paint() held on the device: makes a PageSync of the pages it changed there since the
     * last call, journalling those it had not written yet as the pages hold them when it lands. The stroke goes
     * on from them, and takeJournal() leaves them on the device for the next stroke. One already
     * landed when the stroke holds nothing on the device; null when the device could not hand the
     * pages over, which then lack what it laid there.
     **/
    PageSyncPtr syncHeld();

    /**
     * Starts reading ahead, as paint() does from its first call on, the painted pages a Clone stroke's
     * source reaches along its points so far, without waiting for them. context.index must stay as it
     * is until the next paint() of the stroke, or its end.
     **/
    void prefetch(const Context& context, const Stroke& stroke);

    // Waits up to timeoutMs for the read-ahead to finish what it was asked; true once it has.
    bool awaitPrefetchForTests(int timeoutMs);

    // While set, a paint() that is not held on the device is laid as if it were, so its pages are left
    // on the device for takeJournal().
    static void holdPenUpReadbackForTests(bool hold);

    // How many times the stroke was laid again from its start.
    int restarts() const;

    std::size_t dabCount() const;

    // The dabs worked out from the stroke's points over its life, whether or not they were laid.
    std::uint64_t dabsWalked() const;

    /**
     * Over the stroke's life, the texel hits whose visibility from the camera was tested, and those
     * that took a test made before, for another dab or an earlier paint().
     **/
    std::uint64_t visibilityTests() const;
    std::uint64_t visibilityReused() const;

    // The pages the visibility tests kept for the sub-stroke being laid.
    std::size_t visibilityPages() const;

    /**
     * Where the stroke is laid, chosen at its first paint() and kept through its restarts; a GPU
     * failure moves it to the CPU for good, laying it again there whole.
     **/
    BackendEnum backend() const;

    // One of the kFallback reasons when the stroke is on the CPU though it asked for the GPU; empty otherwise.
    const std::string& fallbackReason() const;

    // How long the stroke's paint()s spent laying it on the GPU, reading the pages back included.
    std::uint64_t deviceNs() const;

    const DeviceStats& deviceStats() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

/**
 * @brief After keys of context.pages were restored from a journal: the copies of them a settled stroke
 * left on context.device's device are dropped, and its other pages read back, so that no stroke takes
 * them up again. With context.laidOnDevice, keys are then uploaded and handed to it as a stroke's pages
 * are; true when they were. Nothing happens while a stroke holds the device.
 **/
bool restoreOnDevice(const Context& context, const std::vector<TexelPages::PageKey>& keys, std::string* error);

// After context.pages were cleared: what a settled stroke left of them on context.device's device is
// dropped unread.
void forgetDevicePages(const Context& context);

/**
 * @brief Readies context.device for strokes on context.index seen through context.camera: its painter on
 * the application's GPU, the meshes and the depth map. Gives way to any stroke that waits for the device,
 * which then does what was left. False, with error empty, without a GPU that paints, once stop returns
 * true, or after giving way.
 **/
bool prepareDevice(const Context& context, const std::function<bool()>& stop, std::string* error);

// The most bytes of a resident base to hand uploadResidentBase() at once on context.device's GPU; 0 without one.
std::uint64_t residentSliceBytes(const Context& context);

// The device bytes of a resident base of size texels on a side.
std::uint64_t residentBaseBytes(int size);

/**
 * @brief Uploads rows of a tile and plane's base, as half RGBA bits, rows bottom-up, to context.device's
 * GPU, where Context::residentBase can name it once all of its rows are there. Rows go in order from 0;
 * an identity other than that of the rows already there starts the tile over. Waits for strokes that
 * want the device first.
 **/
bool uploadResidentBase(const Context& context, int tile, int plane, std::uint64_t identity, int size, int firstRow,
                        int rows, const std::uint16_t* halves, const std::function<bool()>& stop, std::string* error);

void dropResidentBases(const Context& context, const std::vector<std::pair<int, int>>& tiles);

// Called, under the device's lock, when context.device's GPU drops its resident bases as it is lost or
// torn down.
void setResidentBasesDropped(const Context& context, std::function<void()> dropped);
} // namespace TexelSplat

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_TexelSplat_h
