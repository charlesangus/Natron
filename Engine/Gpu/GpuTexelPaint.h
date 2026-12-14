#pragma once

#include "GpuBuffer.h"
#include "GpuDevice.h"
#include "GpuTexture.h"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace gpu {

class GpuKernelRegistry;
class GpuPipelineCache;
class GpuRecordContext;

// Lays the per-texel paint brushes on texture pages on the device, as TexelSplat lays them on the CPU: a
// depth map of the paint camera for visibility, a ray hierarchy of the drawn triangles for the
// brushes that sample the view or cast rays, a texture-space map of which target triangle covers each
// texel and where, and a page atlas that the dabs are laid into in stroke order, with the seam
// gutter grown around the laid paint.
//
// Pages are laid out as TexelPages lays them: kPageSize texels on a side, rows bottom-up, and per
// page the rgba of its texels then their touched, kPageFloats floats in all. A page holds a stroke's
// state from its upload until dropPages(); what it read before the stroke is kept, so that dabs
// laid in later calls blend from it as TexelSplat's carried strokes do.
//
// Every call submits its work and waits for it, but a compose() told not to wait and a deferred
// layDabs(); layDabs() records its whole batch, from the pages' upload to their read back, in one
// submit, past which a large read back takes further submits. A deferred layDabs() submits nothing:
// its batch goes ahead of the next submit's own work, so that a compose() after it lays and composes
// in one submit, and every other call but the getters submits it first. Methods are not thread-safe.
//
// The page and surface atlases grow only as far as the device's memory budget allows, and a call
// that would pass it fails with VK_ERROR_OUT_OF_DEVICE_MEMORY before allocating. Atlases past a kept
// size are let go when their pages or surface map are dropped.
class GpuTexelPaint {
public:
    static constexpr int kPageSize = 64;
    static constexpr int kPageTexels = kPageSize * kPageSize;
    static constexpr int kSeamGutter = 2;
    static constexpr int kPageFloats = kPageTexels * 5;

    // A triangulated mesh in world space, as SceneRaster::TriangulatedMesh holds it.
    struct Mesh {
        // x, y, z per point.
        std::span<const float> points;
        // Three point indices per triangle.
        std::span<const int32_t> triangles;
        // x, y, z per triangle: its unit normal.
        std::span<const float> normals;
        // u, v per corner, six per triangle.
        std::span<const float> st;
        // Per triangle, nonzero when it has st.
        std::span<const uint8_t> hasSt;
    };

    // The paint camera. Matrices are row-major for row vectors, as GfMatrix4d holds them:
    // worldToCamera is GfFrustum::ComputeViewMatrix() and viewProjection that times
    // ComputeProjectionMatrix().
    struct Camera {
        std::array<double, 16> worldToCamera {};
        std::array<double, 16> viewProjection {};
        bool perspective = true;
        std::array<double, 3> eye {};
        // The orthographic camera's direction from the scene toward it.
        std::array<double, 3> towardCamera {};
        // The paint space the View footprint measures dab radii in.
        double viewWidth = 0.;
        double viewHeight = 0.;
        // The world units a paint-space pixel spans, per unit of view depth for a perspective
        // camera, as PaintView::worldPerUnit() measures it.
        double worldPerUnit = 0.;
        // The depth map's resolution.
        uint32_t mapWidth = 0;
        uint32_t mapHeight = 0;

        bool operator==(const Camera&) const = default;
    };

    struct PageKey {
        int tile = 1001;
        int plane = 0;
        int px = 0;
        int py = 0;

        auto operator<=>(const PageKey&) const = default;
    };

    // A dab as RotoStrokeDabs walks it, in view units.
    struct Dab {
        double centerX = 0.;
        double centerY = 0.;
        double internalRadius = 0.;
        double externalRadius = 0.;
        double opacity = 1.;
        std::vector<std::pair<double, double>> opacityStops;
        // For the Surface footprint: whether the dab's centre hits the surface, the hit, and the world
        // distance one view unit spans there. A dab that does not lays nothing.
        bool valid = true;
        std::array<double, 3> centre {};
        double worldPerUnit = 0.;
        // The smear mode: the paint-space offset from where the dab lays to where it copies from.
        std::array<double, 2> shift {};
    };

    // What a brush lays under its mask, as TexelSplat's brushTexel() makes it from the texel's paint
    // before the stroke and its base.
    enum class Mode : uint32_t {
        // The brush's colour, opaque.
        solid = 0,
        // The base, with touched falling by the mask.
        eraser,
        // The paint colour-dodged and colour-burnt with itself.
        dodge,
        burn,
        // The base over the paint.
        reveal,
        // What the view shows where the source transform takes the texel's view point, over the
        // paint: the paint before the stroke, or the base.
        clone,
        cloneBase,
        // The image over the paint: where the source transform takes the texel's view point, or
        // where its surface point projects into a camera image.
        throughPaint,
        throughWorld,
        // A Gaussian of the paint before the stroke over the surface around the texel, and the
        // texel pushed away from that.
        blur,
        sharpen,
        // What the view shows at the texel's view point moved by the dab's shift, as the stroke's
        // earlier dabs left it. Each dab is laid in turn, after the one before it.
        smear,
    };

    // A through sampler's image as the throughPaint and throughWorld modes read it.
    struct Image {
        enum class Kind : uint32_t {
            none = 0,
            // Placed on the paint: paintToImage takes a paint-space (x, y) to the image's (u, v)
            // as u = m0 x + m1 y + m2, v = m3 x + m4 y + m5.
            placed,
            // Projected from a camera: worldToImage takes a world point, as a row vector, to the
            // image's clip space and worldToView to its camera's view space; row-major as
            // GfMatrix4d holds them.
            projected,
        };
        Kind kind = Kind::none;
        // Who holds the image; layDabs() uploads it again only when this changes.
        std::shared_ptr<const void> owner;
        // width x height float rgba, row 0 at the bottom.
        std::span<const float> rgba;
        int width = 0;
        int height = 0;
        std::array<double, 6> paintToImage {};
        std::array<double, 16> worldToImage {};
        std::array<double, 16> worldToView {};
    };

    // What layDabs() fails with when the stroke needs more than one of the device's images or buffers
    // can hold, which no memory freed elsewhere would change.
    static constexpr VkResult kTooLarge = VK_ERROR_TOO_MANY_OBJECTS;

    // Reads what pages hold before the stroke, kPageFloats floats per page in the keys' order. The keys
    // come sorted by tile, plane, then row by row, so that pages sharing a band of the tile's file are
    // read together. False fails the call, with *error set unless the reader was stopped.
    using ReadPages = std::function<bool(std::span<const PageKey> keys, float* data, std::string* error)>;

    struct Brush {
        Mode mode = Mode::solid;
        // Where the eraser and reveal modes read the base, as readPages reads the paint; each page's
        // base is read once, beside its paint, and kept until dropPages().
        ReadPages readBase;
        // Whether a base page may be expanded from the resident tile of its tile and plane instead, and
        // the identity that tile must have been uploaded with, as a ResidentRead answers for the paint:
        // true only where readBase would read that tile's base. Null reads every base with readBase.
        std::function<bool(const PageKey& key, uint64_t* identity)> baseResident;
        // Where the clone mode reads the pages only its source reaches, as readPages reads the paint;
        // null reads them with readPages.
        ReadPages readSources;
        bool surfaceFootprint = false;
        bool buildUp = false;
        std::array<float, 3> color {};
        std::array<bool, 4> channels { true, true, true, true };
        double depthBias = 0.01;
        // Whether paint grows into the seam gutter, as it does where TexelSplat has a coverage.
        bool gutter = true;
        // The clone and throughPaint modes: the paint-space point a view point copies from, this
        // times (x, y, 1), row-major.
        std::array<double, 9> sourceTransform { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
        Image image;
        // The blur and sharpen modes' Gaussian width in paint-space pixels, 2.4 per sigma.
        double effectStrength = 0.;
    };

    // What the surface map holds at one texel: the target mesh and triangle covering it, -1 for
    // none, and the weights of its corners at the texel's centre.
    struct SurfaceTexel {
        int mesh = -1;
        int triangle = -1;
        std::array<float, 3> weights {};
    };

    // What the view map holds at one pixel: the drawn triangle nearest the camera there, as a target
    // mesh and triangle or as an occluder, and the weights of its corners at the pixel's centre.
    struct ViewPixel {
        int mesh = -1;
        int triangle = -1;
        bool occluder = false;
        std::array<float, 3> weights {};
    };

    // What the view shows at a point of paint space, as paintview's lookup finds it on the device.
    // mesh is -1 for a miss: nothing there, an occluder, a triangle without st or st outside the UDIM
    // tiles. bilinearX, bilinearY and bilinearWeights are where Sampler::bilinear() reads st in a
    // tile of the probe's size.
    struct ViewHit {
        int mesh = -1;
        int triangle = -1;
        std::array<float, 3> weights {};
        std::array<float, 3> position {};
        std::array<float, 2> st {};
        int tile = 0;
        int bilinearX = 0;
        int bilinearY = 0;
        std::array<float, 2> bilinearWeights {};
    };

    // Where layDabs() reads pages back once its dabs are laid, as readPages() does.
    struct ReadBack {
        std::span<const PageKey> keys;
        std::vector<float>* data = nullptr;
        std::vector<uint8_t>* laid = nullptr;
    };

    // Pages layDabs() copies on the device in its submit, before its dabs, and reads into data and laid as
    // readPages() would have read them then: an undo journal of pages only the device holds as they are.
    // Every key must be held. The copies count against the budget, as the atlases do.
    struct Journal {
        std::span<const PageKey> keys;
        std::vector<float>* data = nullptr;
        std::vector<uint8_t>* laid = nullptr;
    };

    // One rectangle compose() wrote, in the texels of its tile from the bottom-left: RGBA float rows
    // bottom-up, width * height texels, `offset` bytes into composed().
    struct ComposedRect {
        int tile = 1001;
        int plane = 0;
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        VkDeviceSize offset = 0;
        // The run of changed pages it was grown from, x1, y1, x2, y2 within the tile.
        std::array<int, 4> painted {};
    };

    // What compose() composes, and how its output is handed over.
    struct Compose {
        // A premultiplied texture keeps the colour as rendered; a straight one divides out the alpha
        // and fills the colour of the transparent texels within kComposeFillBand of a covered one.
        bool premultiplied = false;
        // Reads the pages the atlas does not hold as the texture shows them under the stroke, as
        // ReadPages reads; each is read once per stroke.
        ReadPages below;
        // The pages to compose, empty for those changed since the last compose().
        std::span<const PageKey> pages;
        // Makes composed() exportable, handed to another API after each compose() and taken back by
        // the next.
        bool external = false;
        // Binary semaphores, made by createExportableSemaphore(), that the compose waits for and
        // signals once it is done. They are signalled only when rects comes back not empty; after a
        // failure their state is unknown and the caller makes new ones.
        std::span<const VkSemaphore> waits;
        std::span<const VkSemaphore> signalSemaphores;
        // Per tile and plane, the texels x1, y1, x2, y2 the texture holds, as LiveTextureStore's
        // window: the runs, their fill band and what the fill reads are clipped to it. A tile and
        // plane without one is clipped to the tile.
        std::map<std::pair<int, int>, std::array<int, 4>> windows;
        // False returns once the work is submitted, for a reader that waits on signalSemaphores: the
        // painter's next call that uses the device, awaitCompose() included, waits for it first.
        bool wait = true;
        // With wait false, called by the wait that finds the submitted work failed, as the device was
        // lost or the work timed out: signalSemaphores are then never signalled.
        std::function<void()> failedLater;
    };

    // The band LiveTextureStore fills the colour of transparent texels over.
    static constexpr int kComposeFillBand = 8;

    // What the painter's device work has cost since it was made; every count only grows.
    struct Counters {
        uint64_t submits = 0;
        // Host time from each submit until the device finished it.
        uint64_t submitWaitNs = 0;
        uint64_t meshUploads = 0;
        uint64_t depthMaps = 0;
        uint64_t viewMaps = 0;
        uint64_t surfaceChunks = 0;
        uint64_t pagesRead = 0;
        uint64_t pagesUploaded = 0;
        uint64_t pagesReadBack = 0;
        // Submits waited for to read pages back, layDabs()'s own read back included.
        uint64_t readBacks = 0;
        // Pages layDabs() copied for a Journal.
        uint64_t pagesJournalled = 0;
        // The pages around the stroke read for compose(), by it or ahead of it by layDabs().
        uint64_t belowPagesRead = 0;
        // The painted pages copied on the device from the pages around a stroke read before, rather
        // than read again.
        uint64_t belowPagesReused = 0;
        uint64_t composes = 0;
        // Pages laid on or read around a stroke that were expanded from a resident tile on the device
        // rather than read on the host.
        uint64_t pagesFromResident = 0;
        // The bases of the eraser, reveal and cloneBase modes expanded from a resident tile rather than
        // read with Brush::readBase.
        uint64_t basePagesFromResident = 0;
        // Deferred layDabs() batches, each submitted ahead of a later call's work.
        uint64_t deferredLays = 0;
        // Clone and blur lays recorded in their probe's submit from the source pages already held,
        // and those of them whose probe marked a page they lacked, laid again once it was uploaded.
        uint64_t probedLays = 0;
        uint64_t probedLayMisses = 0;
    };

    /**
     * Whether a page neither laid on nor held may be expanded from the resident tile of its tile and
     * plane, and the identity that tile must have been uploaded with: true only while the page still
     * holds that tile's base, as ReadPages would read it. Called by layDabs() and compose().
     **/
    typedef std::function<bool(const PageKey& key, uint64_t* identity)> ResidentRead;

    // Whether the device can draw the depth and surface maps.
    static bool supported(const GpuDevice& device);

    // Without a pipeline cache every submit builds its own raster pipelines.
    explicit GpuTexelPaint(GpuKernelRegistry& registry, GpuPipelineCache* pipelines = nullptr);
    ~GpuTexelPaint();
    GpuTexelPaint(const GpuTexelPaint&) = delete;
    GpuTexelPaint& operator=(const GpuTexelPaint&) = delete;

    GpuDevice& device() const { return device_; }

    // Each submit's wait returns early, failed with VK_INCOMPLETE, once stop returns true.
    void setStop(std::function<bool()> stop);

    // Caps every painter's atlases at `bytes` in all, in place of the device's budget; 0 lifts the cap.
    // For tests that need the budget passed on a device with room to spare.
    static void setBudgetForTests(uint64_t bytes);
    // With twoPass, a clone or blur always lays in a submit after its probe's, as when its probe marks
    // a source page not yet on the device; for tests that compare the two.
    static void setTwoPassProbesForTests(bool twoPass);

    // The meshes painted on, and those that only hide them from the camera. Drops the surface map.
    GpuStatus setMeshes(std::span<const Mesh> targets, std::span<const Mesh> occluders);
    GpuStatus setCamera(const Camera& camera);
    // The texels on a side of every UDIM tile. A new size drops the surface map and the pages.
    void setTileSize(int size);
    int tileSize() const { return size_; }

    // Draws the depth map if the meshes or camera changed since it was last drawn.
    GpuStatus buildDepthMap();

    // Creates the pipelines of every kernel and raster the brushes and the compose run, so that the
    // first stroke does not wait for the driver to compile them.
    GpuStatus warmPipelines();
    // The view depth of the nearest surface per pixel, rows bottom-up; infinity where there is none.
    GpuStatus readDepthMap(std::vector<float>& depth);

    // Draws the view map, and the depth map with it, if the meshes or camera changed since either was
    // last drawn. The view map is the depth map's size and fails past the memory budget. The brushes
    // cast their view rays through the hierarchy; the map serves these lookups only.
    GpuStatus buildViewMap();
    // The view map's pixels, rows bottom-up.
    GpuStatus readViewMap(std::vector<ViewPixel>& pixels);
    // Looks up paint-space (x, y) points through the view map; bilinear reads are placed in tiles of
    // tileSize() texels.
    GpuStatus probeView(std::span<const std::array<double, 2>> points, std::vector<ViewHit>& hits);

    // Draws the surface map of each page not yet drawn; plane is ignored.
    GpuStatus prepareSurface(std::span<const PageKey> pages);
    // kPageTexels texels of a page prepareSurface() drew.
    GpuStatus readSurface(const PageKey& page, std::vector<SurfaceTexel>& texels);

    // Starts each page's stroke from data, kPageFloats floats per page. The pages count as changed, for
    // the next compose().
    GpuStatus uploadPages(std::span<const PageKey> keys, std::span<const float> data);
    bool hasPage(const PageKey& key) const { return paintSlots_.count(key) != 0; }

    // Lays dabs, in order, on the texels of `pages` they reach, then grows the gutter around them.
    // `pages` must hold every page the dabs reach; the pages the gutter may reach are added. Pages not
    // yet uploaded are read through readPages first. `reached`, when not empty, holds per dab the pages
    // it reaches, and a page takes only those dabs; otherwise every dab is tried on every page. The
    // smear mode lays each dab after the one before it, reading what that left. With readBack, its
    // pages are read back in the same submit, and with journal its pages are copied in it. The pages
    // of `around` neither laid on nor held yet are read in the same readPages call and kept for
    // compose() as compose.below would read them, so readPages must read those as it does. With
    // defer, and neither readBack nor journal, the batch is planned and staged but recorded only ahead
    // of the next submit, which no stop cuts short; the pages count as laid at once. A failure of that
    // submit drops the pages and the surface map, and the next flush() returns it.
    GpuStatus layDabs(const Brush& brush, std::span<const Dab> dabs, std::span<const PageKey> pages,
                      const ReadPages& readPages, std::span<const std::vector<PageKey>> reached = {},
                      const ReadBack* readBack = nullptr, std::span<const PageKey> around = {},
                      const Journal* journal = nullptr, bool defer = false);
    // Submits a deferred layDabs() batch, if any, without waiting for it. Fails with the failure of the
    // last submit that carried such a batch, once, if no call has returned it yet.
    GpuStatus flush();

    // What each page holds as the stroke leaves it, kPageFloats floats per page rounded to half as
    // TexelPages stores them, and per page whether the stroke laid on it or grew its gutter into it.
    // A page never uploaded reads as zeros the stroke did not lay on.
    GpuStatus readPages(std::span<const PageKey> keys, std::vector<float>& data, std::vector<uint8_t>& laid);

    /**
     * A copy of pages to the host that startDownload() submitted without waiting for it. Later work
     * on the painter is ordered after the copy on the queue, so it may go on at once; the copy reads
     * the pages as they were when it was started.
     **/
    class Download {
    public:
        ~Download();
        Download(const Download&) = delete;
        Download& operator=(const Download&) = delete;

        // Waits for the copy up to timeoutNs, checking stop every few milliseconds. VK_TIMEOUT once
        // timed out, an aborted VK_INCOMPLETE once stop returned true; either may be waited for again.
        GpuStatus wait(uint64_t timeoutNs, const std::function<bool()>& stop);
        // After wait() succeeded: each key's page as readPages() reads it.
        void unpack(std::vector<float>& data, std::vector<uint8_t>& laid) const;
        const std::vector<PageKey>& keys() const { return keys_; }

    private:
        friend class GpuTexelPaint;
        explicit Download(GpuDevice& device);

        GpuDevice& device_;
        std::vector<PageKey> keys_;
        // Per held page, its index in keys_.
        std::vector<std::size_t> held_;
        // One per kReadChunkPages pages held, shared with the device's retirement of the copy so that
        // a Download dropped first does not free what the copy writes.
        std::shared_ptr<std::vector<GpuBuffer>> staging_;
        VkSemaphore timeline_ = VK_NULL_HANDLE;
        bool reached_ = false;
    };

    // Starts copying keys' pages to the host. A key the painter does not hold reads as zeros it did not lay on.
    GpuStatus startDownload(std::span<const PageKey> keys, std::shared_ptr<Download>& out);

    // The pages layDabs() or uploadPages() changed since the last compose(), sorted.
    std::vector<PageKey> dirtyPages() const;

    // Composes the texels LiveTextureStore::rewriteFrozen() writes for each run of changed pages of a
    // row, as TexturePaintBase rewrites a frozen texture: the run's texels, grown by the fill band for
    // a straight texture, from the pages as TexelPages publishes them, else as compose.below reads
    // them. Each run's texels go to composed() at its rect's offset, in the order of rects. The pages
    // composed stop counting as changed.
    GpuStatus compose(const Compose& compose, std::vector<ComposedRect>& rects);
    // Valid until the next compose() or dropPages(), which may make a new buffer, then with a
    // composedGeneration() no painter in the process has used before.
    const GpuBuffer& composed() const { return composed_; }
    uint64_t composedGeneration() const { return composedGeneration_; }
    // The bytes the last compose() wrote from the start of composed().
    VkDeviceSize composedBytes() const { return composedBytes_; }
    // The last compose()'s texels, as composed() holds them, read back to the host.
    GpuStatus readComposed(std::vector<float>& texels);
    // Waits for the work of a compose() that did not wait for it. Returns an aborted VK_INCOMPLETE,
    // still owing the wait, once the stop callback returns true.
    GpuStatus awaitCompose();

    // Ends the stroke: every page is forgotten, and the atlases, staging and compose buffers past
    // what is kept between strokes are released. An exported composed() stays until a compose()
    // needs far less of it, as a viewport may still be importing it.
    void dropPages();
    void dropSurface();

    // Ends the stroke but keeps every page for the next one, which starts from what this one left, as
    // if it had been read back and uploaded again. A page the stroke laid on or grew its gutter into
    // reads as laid until the pages are dropped. Runs without waiting for the device.
    GpuStatus carryPages();

    // The pages the gutter around `pages` reaches in a tile of tileSize() texels, `pages` included.
    std::vector<PageKey> gutterTargets(std::span<const PageKey> pages) const;

    // How many pages the surface map holds.
    std::size_t surfacePages() const { return surfaceSlots_.size(); }
    // The bytes the page and surface atlases, the view map, the compose buffers and the resident tiles
    // hold on the device.
    uint64_t atlasBytes() const;

    // Every resident tile is a size * size tile of half RGBA, R, G, B and A per texel, rows bottom-up.
    static uint64_t residentTileBytes(int size) { return uint64_t(size) * uint64_t(size) * 8u; }

    /**
     * Uploads `rows` rows of a resident tile from `firstRow` on, rows * size * 4 halves. Rows are
     * uploaded in order, the first creating the tile; a tile of another identity or size is dropped
     * first. A tile that would pass the device's budget or storage buffer range fails with
     * VK_ERROR_OUT_OF_DEVICE_MEMORY before allocating, holding nothing. The tile is read from once
     * its last row is uploaded.
     **/
    GpuStatus uploadResident(int tile, int plane, uint64_t identity, int size, int firstRow, int rows,
                             std::span<const uint16_t> halves);
    // Whether tile and plane's resident tile holds every row, uploaded with identity at tileSize().
    bool residentReady(int tile, int plane, uint64_t identity) const;
    void dropResident(int tile, int plane);
    void dropResidents();
    // The bytes the resident tiles hold on the device.
    uint64_t residentBytes() const { return residentBytes_; }
    // Which pages layDabs() and compose() expand from the resident tiles; null for none.
    void setResidentRead(ResidentRead read);

    const Counters& counters() const { return counters_; }

private:
    struct SurfaceKey {
        int tile = 1001;
        int px = 0;
        int py = 0;

        auto operator<=>(const SurfaceKey&) const = default;
    };

    // One region of a tile the surface pass draws, and its pages' entries in storeEntries_.
    struct SurfaceChunk {
        int tile = 1001;
        int x1 = 0;
        int y1 = 0;
        int width = 0;
        int height = 0;
        uint32_t firstEntry = 0;
        uint32_t pageCount = 0;
    };

    // Bytes for the device, gathered so that one staging buffer and one submit carry them all.
    struct Upload {
        struct Copy {
            const GpuBuffer* dst = nullptr;
            VkDeviceSize from = 0;
            VkDeviceSize to = 0;
            VkDeviceSize bytes = 0;
        };

        // A copy between two of the painter's buffers, recorded after the copies from staging.
        struct DeviceCopy {
            const GpuBuffer* src = nullptr;
            const GpuBuffer* dst = nullptr;
            VkBufferCopy region {};
        };

        // Pages expanded from a resident tile, recorded after the device copies: count entries of
        // fetchEntries from first on, each written to first and second alike, as a page or, with
        // base, as a base slot.
        struct Fetch {
            const GpuBuffer* resident = nullptr;
            const GpuBuffer* first = nullptr;
            const GpuBuffer* second = nullptr;
            uint32_t firstEntry = 0;
            uint32_t count = 0;
            uint32_t size = 0;
            bool base = false;
        };

        std::vector<std::byte> bytes;
        std::vector<Copy> copies;
        std::vector<DeviceCopy> deviceCopies;
        std::vector<Fetch> fetches;
        // Per page fetched: its slot, column, row and a pad.
        std::vector<int32_t> fetchEntries;
        // The fetch entries finishFetches() has staged.
        std::size_t fetchEntriesStaged = 0;

        // Zeroed room for `size` bytes, where the returned offset begins.
        VkDeviceSize reserve(std::size_t size);
        VkDeviceSize add(std::span<const std::byte> data);
        void copy(std::span<const std::byte> data, const GpuBuffer& dst, VkDeviceSize to = 0);
    };

    // Pages read back: per page of keys, its slot, or none when it was never uploaded.
    struct PendingRead {
        std::vector<std::size_t> held;
        std::vector<uint32_t> slotIndices;
    };

    // Without wait, returns once submitted, the work reaching composeTimeline_ at composeSubmitted_.
    // Records pendingLay_ ahead of `record`, which may be empty.
    GpuStatus run(const std::function<GpuStatus(GpuRecordContext&)>& record, bool wait = true);
    GpuStatus stage(const Upload& upload, GpuBuffer& staging);
    GpuStatus recordUpload(GpuRecordContext& ctx, const Upload& upload, const GpuBuffer& staging);
    // Submits pendingLay_ alone, if set; a failure is kept in layFailure_.
    GpuStatus submitLay();
    // A submit that carried a deferred batch failed: the pages no longer follow what layDabs() was told.
    void loseLay(const GpuStatus& s);
    // Whether residentRead_ lets key be expanded from a resident tile that is ready.
    bool fromResident(const PageKey& key) const;
    // Adds fetches of keys from their resident tiles, each into its slot of first and second, or with
    // base into its slot of base_.
    void addFetches(Upload& upload, std::span<const PageKey> keys, std::span<const uint32_t> slots,
                    const GpuBuffer* first, const GpuBuffer* second, bool base = false);
    // Stages the fetch entries added since it last ran; called after the fetches are added, before stage().
    GpuStatus finishFetches(Upload& upload);
    GpuStatus ensureBuffer(GpuBuffer& buffer, VkDeviceSize bytes);
    // The bytes the atlases may still grow by, negative when the device is already past its budget.
    int64_t budgetRoom() const;
    GpuStatus withinBudget(uint64_t extra) const;
    GpuStatus growAtlases(std::vector<std::pair<GpuBuffer*, VkDeviceSize>> atlases, uint32_t& capacity, uint32_t needed);
    GpuStatus planSurface(std::span<const PageKey> pages, std::vector<SurfaceChunk>& chunks, std::vector<int32_t>& entries);
    GpuStatus recordSurface(GpuRecordContext& ctx, const std::vector<SurfaceChunk>& chunks);
    GpuStatus recordDepthMap(GpuRecordContext& ctx);
    GpuStatus recordViewMap(GpuRecordContext& ctx);
    uint64_t viewMapBytes() const;
    // Points the view map at region, its camera floats going into upload.
    GpuStatus useRegion(const std::array<int, 4>& region, Upload& upload);
    // Uploads the brush's image unless it is the one on the device.
    GpuStatus planImage(const Image& image, Upload& upload);
    // Builds the bounding volume hierarchy of the drawn triangles the blur modes and the modes that
    // read the view cast rays through, into upload, unless the device holds it already.
    GpuStatus planHierarchy(Upload& upload);
    // The pages paintDabSources marks after the probe pass, for the plane of `plane`.
    std::vector<PageKey> markedSources(int plane) const;
    GpuStatus assignPaintSlots(std::span<const PageKey> keys);
    // Copies each key's page, kPageFloats floats at its offset in the upload, to its slot and starts its stroke.
    void addPageCopies(Upload& upload, std::span<const PageKey> keys, std::span<const VkDeviceSize> offsets);
    GpuStatus planPages(std::span<const PageKey> keys, const ReadPages& readPages, Upload& upload,
                        std::span<const PageKey> around);
    // Reads the base of each key's page that has none on the device yet into the upload, or with
    // brush.baseResident lists it in fetched when its resident tile is ready; slots are taken by
    // finishBase() once the paint's are.
    GpuStatus planBase(std::span<const PageKey> keys, const Brush& brush, Upload& upload, std::vector<PageKey>& read, VkDeviceSize& at,
                       std::vector<PageKey>& fetched);
    // Grows the base atlas to the paint slots, copies the bases planBase() read to theirs and expands
    // those it fetched there.
    GpuStatus finishBase(Upload& upload, std::span<const PageKey> read, VkDeviceSize at, std::span<const PageKey> fetched);
    // Sizes the read staging buffer for one chunk of the read.
    GpuStatus planRead(std::span<const PageKey> keys, PendingRead& read);
    // Records the chunk of the read's pages that begins at `first`.
    GpuStatus recordRead(GpuRecordContext& ctx, const PendingRead& read, std::size_t first);
    // Records copies of the slots' pages to staging, as a read lays them out.
    GpuStatus recordSlotCopies(GpuRecordContext& ctx, std::span<const uint32_t> slots, const GpuBuffer& staging);
    // Unpacks the chunk recordRead() recorded into data and laid, which hold every key's page.
    void finishRead(const PendingRead& read, std::size_t first, std::vector<float>& data, std::vector<uint8_t>& laid);
    // Unpacks a page copied as a read lays them out into kPageFloats floats at page, and whether it was laid.
    static void unpackPage(const std::byte* from, float* page, uint8_t& laid);
    // Reads the chunks from `first` on, a submit each.
    GpuStatus readChunks(const PendingRead& read, std::size_t first, std::vector<float>& data, std::vector<uint8_t>& laid);
    int pagesPerSide() const;
    int surfaceSide() const;
    // Makes `buffer` at least `bytes` long within the budget, counting what it already holds.
    GpuStatus ensureScratch(GpuBuffer& buffer, VkDeviceSize bytes);
    GpuStatus ensureComposed(VkDeviceSize bytes, bool external);

    GpuKernelRegistry& registry_;
    GpuDevice& device_;
    GpuPipelineCache* pipelines_ = nullptr;
    std::function<bool()> stop_;
    int size_ = 0;
    Counters counters_;

    // Reached by the work of each compose() that did not wait for it: composeSubmitted_ is the last
    // value submitted, composeReached_ the last waited for.
    VkSemaphore composeTimeline_ = VK_NULL_HANDLE;
    uint64_t composeSubmitted_ = 0;
    uint64_t composeReached_ = 0;
    // The failedLater of the compose awaitCompose() waits for.
    std::function<void()> composeFailed_;
    // Whether the work awaitCompose() waits for carries a deferred layDabs() batch.
    bool layRetiring_ = false;
    // Records the deferred layDabs() batch, against the buffers as they are when it is recorded.
    std::function<GpuStatus(GpuRecordContext&)> pendingLay_;
    std::optional<GpuStatus> layFailure_;

    // Reused by every submit; dropped after a failed one, which the device may still be running. The
    // read staging buffer holds one chunk of a read.
    GpuBuffer uploadStaging_;
    GpuBuffer readStaging_;
    // Where layDabs() copies a Journal's pages.
    GpuBuffer journalStaging_;
    // A deferred layDabs() batch's bytes, which uploadStaging_ cannot hold as the submit's own work
    // stages there before it is recorded.
    GpuBuffer layStaging_;

    GpuBuffer depthPoints_;
    GpuBuffer depthTriangles_;
    uint32_t depthTriangleCount_ = 0;
    GpuBuffer targetSt_;
    GpuBuffer targetFlags_;
    GpuBuffer targetTriangles_;
    uint32_t targetTriangleCount_ = 0;
    // The first triangle of each target mesh in the concatenated buffers, then their total.
    std::vector<uint32_t> meshFirst_;
    // Per triangle of depthTriangles_: its target triangle + 1 where that has st, 0 otherwise; on the
    // host, its target triangle or -1 for an occluder.
    GpuBuffer viewOwners_;
    std::vector<int32_t> drawnTargets_;
    bool meshesSet_ = false;
    // The drawn triangles' points and corners as uploaded, kept for planHierarchy() until its
    // hierarchy is on the device, and that hierarchy, kept until the meshes change: per node eight
    // words, as paintview reads them, and the triangles by leaf.
    std::vector<float> drawnPoints_;
    std::vector<uint32_t> drawnCorners_;
    GpuBuffer hierarchyNodes_;
    GpuBuffer hierarchyOrder_;
    uint32_t hierarchyNodeCount_ = 0;
    bool hierarchyCurrent_ = false;

    Camera camera_;
    bool cameraSet_ = false;
    bool depthCurrent_ = false;
    GpuBuffer cameraBuffer_;
    std::unique_ptr<GpuTexture> depthColour_;
    std::unique_ptr<GpuTexture> depthAttachment_;
    GpuBuffer depthMap_;
    bool viewCurrent_ = false;
    std::unique_ptr<GpuTexture> viewColour_;
    // The view map's own depth attachment when its region differs from the depth map in size.
    std::unique_ptr<GpuTexture> viewDepth_;
    GpuBuffer viewMap_;
    // x, y, width and height in depth map pixels; the whole depth map unless useRegion() moved it.
    std::array<int, 4> viewRegion_ {};

    // Per UDIM tile from 1001, its index among the tiles the targets' st reaches, -1 for none.
    GpuBuffer tileIndex_;
    std::vector<int32_t> compactTiles_;
    int compactTileCount_ = 0;
    // Per page of those tiles: which pages the clone modes read, then their paint slots + 1.
    GpuBuffer sources_;
    GpuBuffer sourcesStaging_;

    GpuBuffer image_;
    GpuBuffer imageParams_;
    std::shared_ptr<const void> imageOwner_;
    // Bound where a mode reads none of a binding.
    GpuBuffer placeholder_;

    GpuBuffer surfaceAtlas_;
    uint32_t surfaceCapacity_ = 0;
    std::map<SurfaceKey, uint32_t> surfaceSlots_;
    std::unique_ptr<GpuTexture> regionAttachment_;
    int regionSide_ = 0;
    GpuBuffer region_;
    GpuBuffer storeEntries_;

    GpuBuffer pre_;
    GpuBuffer out_;
    GpuBuffer fill_;
    GpuBuffer mask_;
    GpuBuffer laid_;
    GpuBuffer filled_;
    // One word per slot: 1 once carryPages() carried paint the stroke laid there.
    GpuBuffer carried_;
    uint32_t paintCapacity_ = 0;
    std::map<PageKey, uint32_t> paintSlots_;
    // Per paint slot, the rgba of its page's base, for the pages in basePages_.
    GpuBuffer base_;
    uint32_t baseCapacity_ = 0;
    std::set<PageKey> basePages_;

    GpuBuffer dabs_;
    GpuBuffer stops_;
    GpuBuffer dabEntries_;
    GpuBuffer dabBins_;
    GpuBuffer gutterEntries_;
    // The smear mode: what a dab lays on its pages, held until it is copied into out_.
    GpuBuffer smearScratch_;

    std::set<PageKey> dirty_;
    // Pages of the tile under the stroke, as compose.below reads them, kPageFloats floats per slot.
    GpuBuffer below_;
    uint32_t belowCapacity_ = 0;
    struct Resident {
        GpuBuffer buffer;
        uint64_t identity = 0;
        int size = 0;
        int rowsDone = 0;
    };
    std::map<std::pair<int, int>, Resident> residents_;
    uint64_t residentBytes_ = 0;
    GpuBuffer residentStaging_;
    GpuBuffer fetchEntries_;
    ResidentRead residentRead_;
    std::map<PageKey, uint32_t> belowSlots_;
    GpuBuffer composeRects_;
    GpuBuffer composePages_;
    GpuBuffer composeScratch_;
    GpuBuffer composeDistance_;
    // Bound where an atlas has not been made yet.
    GpuBuffer composeEmpty_;
    GpuBuffer composed_;
    bool composedExternal_ = false;
    // Whether the last compose() handed composed_ over to another API.
    bool composedReleased_ = false;
    uint64_t composedGeneration_ = 0;
    VkDeviceSize composedBytes_ = 0;
};

} // namespace gpu
