#pragma once

#include "GpuBuffer.h"
#include "GpuDevice.h"
#include "GpuTexture.h"

#include <array>
#include <compare>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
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
// depth map of the paint camera for visibility, a view map of which triangle it sees at each pixel
// for the brushes that sample the view, a texture-space map of which target triangle covers each
// texel and where, and a page atlas that the dabs are laid into in stroke order, with the seam
// gutter grown around the laid paint.
//
// Pages are laid out as TexelPages lays them: kPageSize texels on a side, rows bottom-up, and per
// page the rgba of its texels then their touched, kPageFloats floats in all. A page holds a stroke's
// state from its upload until dropPages(); what it read before the stroke is kept, so that dabs
// laid in later calls blend from it as TexelSplat's carried strokes do.
//
// Every call submits its work and waits for it; layDabs() records its whole batch, from the pages'
// upload to their read back, in one submit, past which a large read back takes further submits.
// Methods are not thread-safe.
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
    };

    // Whether the device can draw the depth and surface maps.
    static bool supported(const GpuDevice& device);

    // Without a pipeline cache every submit builds its own raster pipelines.
    explicit GpuTexelPaint(GpuKernelRegistry& registry, GpuPipelineCache* pipelines = nullptr);
    ~GpuTexelPaint();
    GpuTexelPaint(const GpuTexelPaint&) = delete;
    GpuTexelPaint& operator=(const GpuTexelPaint&) = delete;

    // Each submit's wait returns early, failed with VK_INCOMPLETE, once stop returns true.
    void setStop(std::function<bool()> stop);

    // Caps every painter's atlases at `bytes` in all, in place of the device's budget; 0 lifts the cap.
    // For tests that need the budget passed on a device with room to spare.
    static void setBudgetForTests(uint64_t bytes);

    // The meshes painted on, and those that only hide them from the camera. Drops the surface map.
    GpuStatus setMeshes(std::span<const Mesh> targets, std::span<const Mesh> occluders);
    GpuStatus setCamera(const Camera& camera);
    // The texels on a side of every UDIM tile. A new size drops the surface map and the pages.
    void setTileSize(int size);
    int tileSize() const { return size_; }

    // Draws the depth map if the meshes or camera changed since it was last drawn.
    GpuStatus buildDepthMap();
    // The view depth of the nearest surface per pixel, rows bottom-up; infinity where there is none.
    GpuStatus readDepthMap(std::vector<float>& depth);

    // Draws the view map, and the depth map with it, if the meshes or camera changed since either was
    // last drawn. The view map is the depth map's size and fails past the memory budget.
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

    // Starts each page's stroke from data, kPageFloats floats per page.
    GpuStatus uploadPages(std::span<const PageKey> keys, std::span<const float> data);
    bool hasPage(const PageKey& key) const { return paintSlots_.count(key) != 0; }

    // Lays dabs, in order, on the texels of `pages` they reach, then grows the gutter around them.
    // `pages` must hold every page the dabs reach; the pages the gutter may reach are added. Pages not
    // yet uploaded are read through readPages first. `reached`, when not empty, holds per dab the pages
    // it reaches, and a page takes only those dabs; otherwise every dab is tried on every page. The
    // smear mode lays each dab after the one before it, reading what that left. With readBack, its
    // pages are read back in the same submit.
    GpuStatus layDabs(const Brush& brush, std::span<const Dab> dabs, std::span<const PageKey> pages,
                      const ReadPages& readPages, std::span<const std::vector<PageKey>> reached = {},
                      const ReadBack* readBack = nullptr);

    // What each page holds as the stroke leaves it, kPageFloats floats per page rounded to half as
    // TexelPages stores them, and per page whether the stroke laid on it or grew its gutter into it.
    // A page never uploaded reads as zeros the stroke did not lay on.
    GpuStatus readPages(std::span<const PageKey> keys, std::vector<float>& data, std::vector<uint8_t>& laid);

    // Ends the stroke: every page is forgotten.
    void dropPages();
    void dropSurface();

    // The pages the gutter around `pages` reaches in a tile of tileSize() texels, `pages` included.
    std::vector<PageKey> gutterTargets(std::span<const PageKey> pages) const;

    // How many pages the surface map holds.
    std::size_t surfacePages() const { return surfaceSlots_.size(); }
    // The bytes the page and surface atlases and the view map hold on the device.
    uint64_t atlasBytes() const;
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

        std::vector<std::byte> bytes;
        std::vector<Copy> copies;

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

    GpuStatus run(const std::function<GpuStatus(GpuRecordContext&)>& record);
    GpuStatus stage(const Upload& upload);
    GpuStatus recordUpload(GpuRecordContext& ctx, const Upload& upload);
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
    // Points the view map at the region of the view, in depth map pixels, that the source transform
    // takes the dabs' view footprints to, padded and keeping the one it covers already if it holds
    // them; the camera's floats for it go into upload. Fails with kTooLarge where the region is
    // unbounded or past the device's image limits.
    GpuStatus planViewRegion(const Brush& brush, std::span<const Dab> dabs, Upload& upload);
    // Points the view map at region, its camera floats going into upload.
    GpuStatus useRegion(const std::array<int, 4>& region, Upload& upload);
    // Uploads the brush's image unless it is the one on the device.
    GpuStatus planImage(const Image& image, Upload& upload);
    // Builds the bounding volume hierarchy of the drawn triangles the blur modes cast rays through,
    // into upload, unless the device holds it already.
    GpuStatus planHierarchy(Upload& upload);
    // The pages paintDabSources marks after the probe pass, for the plane of `plane`.
    std::vector<PageKey> markedSources(int plane) const;
    GpuStatus assignPaintSlots(std::span<const PageKey> keys);
    // Copies each key's page, kPageFloats floats from `at` in the upload, to its slot and starts its stroke.
    void addPageCopies(Upload& upload, std::span<const PageKey> keys, VkDeviceSize at);
    GpuStatus planPages(std::span<const PageKey> keys, const ReadPages& readPages, Upload& upload);
    // Reads the base of each key's page that has none on the device yet into the upload; slots are
    // taken by finishBase() once the paint's are.
    GpuStatus planBase(std::span<const PageKey> keys, const ReadPages& readBase, Upload& upload, std::vector<PageKey>& read, VkDeviceSize& at);
    // Grows the base atlas to the paint slots and copies the bases planBase() read to theirs.
    GpuStatus finishBase(Upload& upload, std::span<const PageKey> read, VkDeviceSize at);
    // Sizes the read staging buffer for one chunk of the read.
    GpuStatus planRead(std::span<const PageKey> keys, PendingRead& read);
    // Records the chunk of the read's pages that begins at `first`.
    GpuStatus recordRead(GpuRecordContext& ctx, const PendingRead& read, std::size_t first);
    // Unpacks the chunk recordRead() recorded into data and laid, which hold every key's page.
    void finishRead(const PendingRead& read, std::size_t first, std::vector<float>& data, std::vector<uint8_t>& laid);
    // Reads the chunks from `first` on, a submit each.
    GpuStatus readChunks(const PendingRead& read, std::size_t first, std::vector<float>& data, std::vector<uint8_t>& laid);
    int pagesPerSide() const;
    int surfaceSide() const;

    GpuKernelRegistry& registry_;
    GpuDevice& device_;
    GpuPipelineCache* pipelines_ = nullptr;
    std::function<bool()> stop_;
    int size_ = 0;
    Counters counters_;

    // Reused by every submit; dropped after a failed one, which the device may still be running. The
    // read staging buffer holds one chunk of a read.
    GpuBuffer uploadStaging_;
    GpuBuffer readStaging_;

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
    // The drawn triangles' points and corners as uploaded, kept for planHierarchy(), and its
    // hierarchy: per node eight words, as paint_blur reads them, and the triangles by leaf.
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
    // x, y, width and height in depth map pixels; the whole depth map unless planViewRegion() moved it.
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
};

} // namespace gpu
