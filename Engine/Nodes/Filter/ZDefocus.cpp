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

#include "ZDefocus.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cfloat>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QThread>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/GpuPlacement.h"
#include "Engine/HostImageMemory.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Filter/BokehFft.h"
#include "Engine/Nodes/Filter/Defocus.h"
#include "Engine/Nodes/Filter/LensTableCache.h"
#include "Engine/Nodes/Filter/TracedGpu.h"
#include "Engine/Nodes/Filter/TracedStagesGpu.h"
#include "Engine/Nodes/Filter/ZDefocusFill.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Optics/FilmFormats.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RenderScheduler.h"
#include "Engine/TLSHolder.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBlur.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/GpuRegionStrips.h"
#endif

NATRON_NAMESPACE_ENTER

/**
 * @brief Per slice of a traced Result render over window at scale, whether a pixel uses it, and
 * the cells of its lens a gather over the needed tiles reads, for the channel groups of the
 * colour plane's nComps channels, each with the bounds of the pixels that read it: what the CPU's
 * tile skip builds, which the GPU recording of a strip of window keeps to. Only a complete one
 * that nothing cancelled holds every such cell.
 **/
struct ZDefocusOccupancy {
    RectI window;
    RenderScale scale;
    int nComps = 0;
    bool complete = false;
    bool cancelled = false;
    std::vector<unsigned char> used;
    std::vector<std::unordered_map<std::uint64_t, RectI>> cells;

    static std::uint64_t key(int group,
                             int i,
                             int j)
    {
        return ((std::uint64_t)(std::uint32_t)group << 48) | ((std::uint64_t)((std::uint32_t)i & 0xffffffu) << 24) | (std::uint64_t)((std::uint32_t)j & 0xffffffu);
    }

    void add(std::size_t k,
             int group,
             int i,
             int j,
             const RectI& pixels)
    {
        if (cells.size() <= k) {
            cells.resize(k + 1);
        }
        cells[k][key(group, i, j)].merge(pixels);
    }

    /// Whether a pixel of rect reads slice k's kernel for group and cell (i, j).
    bool reads(std::size_t k,
               int group,
               int i,
               int j,
               const RectI& rect) const
    {
        if (k >= cells.size()) {
            return false;
        }
        const std::unordered_map<std::uint64_t, RectI>::const_iterator found = cells[k].find(key(group, i, j));

        return (found != cells[k].end()) && found->second.intersects(rect);
    }

    /// Whether some pixel of rect reads a kernel of slice k in one of groups' bits.
    bool sliceRead(std::size_t k,
                   unsigned groups,
                   const RectI& rect) const
    {
        if (k >= cells.size()) {
            return false;
        }
        for (const std::pair<const std::uint64_t, RectI>& cell : cells[k]) {
            if ((groups & (1u << (unsigned)(cell.first >> 48))) && cell.second.intersects(rect)) {
                return true;
            }
        }

        return false;
    }

    /// The cells of slice k some pixel of rect reads in one of groups' bits.
    std::size_t sliceCells(std::size_t k,
                           unsigned groups,
                           const RectI& rect) const
    {
        if (k >= cells.size()) {
            return 0;
        }
        std::size_t n = 0;
        for (const std::pair<const std::uint64_t, RectI>& cell : cells[k]) {
            n += ((groups & (1u << (unsigned)(cell.first >> 48))) && cell.second.intersects(rect)) ? 1 : 0;
        }

        return n;
    }

    /// The slices with a cell some pixel of rect reads in one of groups' bits, and those cells.
    void count(unsigned groups,
               const RectI& rect,
               std::size_t* slices,
               std::size_t* cellCount) const
    {
        *slices = 0;
        *cellCount = 0;
        for (std::size_t k = 0; k < cells.size(); ++k) {
            const std::size_t n = sliceCells(k, groups, rect);
            *slices += n ? 1 : 0;
            *cellCount += n;
        }
    }
};

/**
 * @brief What ZDefocus's probe hands its render and GPU path: the side inputs, and with a traced
 * lens on a host with a GPU, the occupancy of the region it probed.
 **/
struct ZDefocusProbeState
    : DefocusSideInputs {
    std::shared_ptr<const ZDefocusOccupancy> occupancy;
};

namespace {
constexpr InputSpec kZDefocusInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    InputSpec { .label = "Kernel", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Aperture", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "FrontFilter", .role = InputRole::Aux, .optional = true },
};

constexpr NodeSpec kZDefocusNodeSpec = {
    .id = PLUGINID_NATRON_ZDEFOCUS,
    .label = "ZDefocus",
    .description = "Defocus the input stream by depth, as a lens focused at the Focal Plane does: every pixel spreads into a bokeh whose size its "
                   "Depth sets.\n"
                   "\n"
                   "In Manual mode the Depth Of Field around the Focal Plane is sharp and the blur grows to Size infinitely far behind it; in Lens mode "
                   "a thin lens of the Focal Length, F Stop and Film Back Width sets it. Either way no bokeh exceeds Max Size.\n"
                   "\n"
                   "The depths are cut into Layers slices, each defocused with its own bokeh and laid over those behind it, so that a sharp "
                   "foreground does not bleed into a blurred background. The Focal Plane output shows the pixels in front of the focus in red, "
                   "those in focus in green and those behind it in blue. The Blur Radius output shows each pixel's circle of confusion, and the "
                   "Slices output the slice each pixel falls in. The Edge Split output shows how much of each pixel on a depth edge Edge Split "
                   "places at the nearer depth, and the Defocus Error output where Fill Behind made up what shows and where Max Size limits "
                   "the bokeh. Mask and Mix apply to the defocused image only.\n"
                   "\n"
                   "Depth 0 or below, or not a number, is infinitely far.",
    .grouping = PLUGIN_GROUP_FILTER,
    .majorVersion = PLUGIN_MAJOR_NATRON_ZDEFOCUS,
    .icon = NATRON_IMAGES_PATH "NativeNodes/ZDefocus.png",
    .inputs = kZDefocusInputs,
};

constexpr ImagePipelineSpec kZDefocusPipeline = {
    .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed, Stage::EdgeMode },
    .layers = LayerPolicy::all(),
    .op = OpKind::Passes,
};

ZDefocusOutput
outputOf(int option)
{
    switch (option) {
    case 1:
        return ZDefocusOutput::FocalPlane;
    case 2:
        return ZDefocusOutput::BlurRadius;
    case 3:
        return ZDefocusOutput::Slices;
    case 4:
        return ZDefocusOutput::EdgeSplit;
    case 5:
        return ZDefocusOutput::DefocusError;
    default:
        return ZDefocusOutput::Result;
    }
}

const double kMaxSize = 500.;
// A defensive bound on either radius, in pixels, past what the knobs reach at any aspect ratio.
const double kMaxRadius = 2048.;
// The relative defocus in front of focus where a traced lens table ends.
const double kTracedFrontReach = 4.;
const int kMaxLayers = 64;
const int kKernelTypeDisc = 0;
const int kKernelTypeBlades = 1;
const int kKernelTypeImage = 2;
const int kModeLens = 1;
const int kFocusMethodFilmbackOffset = 1;
const int kUnitsInverseDistance = 1;
// A Kernel image larger than this many pixels is read over its image only.
const std::size_t kMaxKernelImagePixels = (std::size_t)1 << 24;
// The focal plane output's classes, which are also the channels it marks.
const uint16_t kClassFront = 0;
const uint16_t kClassInFocus = 1;
const uint16_t kClassBehind = 2;
// The bits of +infinity: those of the positive finite floats are below, and of every negative value above.
const uint32_t kDepthInfinityBits = 0x7f800000u;
// A defensive bound on a ZDefocusDepthClasses' steps, past the most slices fixed or Auto Layers place.
const std::size_t kMaxDepthClassSteps = 4 * (2 * ZDefocus::kMaxAutoSlicesPerSide + 1 + ZDefocus::kCappedSlicesFront + ZDefocus::kCappedSlicesBehind);

// Millimetres per scene unit, in the order of the Scene Unit options, and their symbols.
const double kSceneUnitMillimetres[] = { 1., 10., 1000., 25.4, 304.8 };
const char* const kSceneUnitSymbols[] = { "mm", "cm", "m", "in", "ft" };
const int kSceneUnitMetres = 2;

std::string
sceneUnitName(double millimetresPerUnit)
{
    for (std::size_t i = 0; i < sizeof(kSceneUnitMillimetres) / sizeof(kSceneUnitMillimetres[0]); ++i) {
        if (kSceneUnitMillimetres[i] == millimetresPerUnit) {
            return kSceneUnitSymbols[i];
        }
    }

    return std::string();
}

// Where NATRON_ZDEFOCUS_STATS sends a line per gathering render: "1" for stderr, any other value
// the file it names, appended to; empty when unset, and renders then count nothing. Release
// builds drop qDebug(), and a bench reads the file between frames. Read once.
const std::string&
statsTarget()
{
    static const std::string target = [] {
        const char* env = std::getenv("NATRON_ZDEFOCUS_STATS");

        return (env && *env) ? std::string(env) : std::string();
    }();

    return target;
}

bool
statsEnabled()
{
    return !statsTarget().empty();
}

void
writeStatsLine(const std::string& line)
{
    static std::mutex mutex;
    const std::lock_guard<std::mutex> lock(mutex);
    if (statsTarget() == "1") {
        std::fprintf(stderr, "%s\n", line.c_str());
        std::fflush(stderr);

        return;
    }
    std::FILE* file = std::fopen(statsTarget().c_str(), "a");
    if (!file) {
        return;
    }
    std::fprintf(file, "%s\n", line.c_str());
    std::fclose(file);
}

using StatsClock = std::chrono::steady_clock;

double
millisecondsSince(StatsClock::time_point start)
{
    return std::chrono::duration<double, std::milli>(StatsClock::now() - start).count();
}

void
raiseTo(std::atomic<uint64_t>* most,
        uint64_t value)
{
    uint64_t seen = most->load(std::memory_order_relaxed);
    while ((value > seen) && !most->compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
    }
}

/**
 * @brief What one CPU render's kernel builds and gathers did, for NATRON_ZDEFOCUS_STATS: the
 * kernels built (a band's margin cells and a cache hit count again), their runs, the most of one
 * kernel and per slice, and the nanoseconds the build and gather rows took, summed over threads.
 **/
struct ZDefocusStats {
    /**
     * @brief One slice's share: the cells its build passes held a kernel for, the run kernels it
     * built and their runs; the build rows' nanoseconds, the part of them that built kernels, the
     * part of that which rounded weights, and the FFT gathers; the composite rows' nanoseconds;
     * per kind of pass, the runs of lines a thread took and the longest of them; and the span,
     * since the clock's epoch, from its first run of lines' start to its last one's end.
     **/
    struct Slice {
        std::atomic<uint64_t> cells { 0 };
        std::atomic<uint64_t> kernels { 0 };
        std::atomic<uint64_t> runs { 0 };
        std::atomic<uint64_t> kernelNs { 0 };
        std::atomic<uint64_t> roundNs { 0 };
        std::atomic<uint64_t> fftNs { 0 };
        std::atomic<uint64_t> buildNs { 0 };
        std::atomic<uint64_t> gatherNs { 0 };
        std::atomic<uint64_t> buildChunks { 0 };
        std::atomic<uint64_t> buildMaxChunkNs { 0 };
        std::atomic<uint64_t> gatherChunks { 0 };
        std::atomic<uint64_t> gatherMaxChunkNs { 0 };
        std::atomic<uint64_t> firstNs { UINT64_MAX };
        std::atomic<uint64_t> lastNs { 0 };
    };

    /**
     * @brief The time of one run of lines of a slice's pass, which the executor gives a row
     * function of its own and lets go of at the run's end, added to the slice then.
     **/
    class ChunkSpan {
    public:
        ChunkSpan(Slice* slice,
                  bool build)
            : _slice(slice)
            , _build(build)
            , _start(sinceEpoch(StatsClock::now()))
        {
        }

        ChunkSpan(const ChunkSpan&) = delete;
        ChunkSpan& operator=(const ChunkSpan&) = delete;

        ~ChunkSpan()
        {
            const uint64_t end = sinceEpoch(StatsClock::now());
            (_build ? _slice->buildChunks : _slice->gatherChunks).fetch_add(1, std::memory_order_relaxed);
            raiseTo(_build ? &_slice->buildMaxChunkNs : &_slice->gatherMaxChunkNs, end - _start);
            uint64_t first = _slice->firstNs.load(std::memory_order_relaxed);
            while ((_start < first) && !_slice->firstNs.compare_exchange_weak(first, _start, std::memory_order_relaxed)) {
            }
            raiseTo(&_slice->lastNs, end);
        }

    private:
        static uint64_t sinceEpoch(StatsClock::time_point t)
        {
            return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
        }

        Slice* _slice;
        bool _build;
        uint64_t _start;
    };

    std::atomic<uint64_t> kernels { 0 };
    std::atomic<uint64_t> runs { 0 };
    std::atomic<uint64_t> maxKernelRuns { 0 };
    std::atomic<uint64_t> buildNs { 0 };
    std::atomic<uint64_t> gatherNs { 0 };
    std::vector<std::atomic<uint64_t>> sliceRuns;
    std::vector<Slice> slices;

    explicit ZDefocusStats(std::size_t n)
        : sliceRuns(n)
        , slices(n)
    {
    }

    void addKernel(std::size_t k,
                   uint64_t n)
    {
        kernels.fetch_add(1, std::memory_order_relaxed);
        runs.fetch_add(n, std::memory_order_relaxed);
        raiseTo(&maxKernelRuns, n);
        if (k < sliceRuns.size()) {
            sliceRuns[k].fetch_add(n, std::memory_order_relaxed);
            slices[k].kernels.fetch_add(1, std::memory_order_relaxed);
            slices[k].runs.fetch_add(n, std::memory_order_relaxed);
        }
    }

    std::shared_ptr<ChunkSpan> chunkSpan(std::size_t k,
                                         bool build)
    {
        if (k >= slices.size()) {
            return std::shared_ptr<ChunkSpan>();
        }

        return std::make_shared<ChunkSpan>(&slices[k], build);
    }

    static uint64_t nsSince(StatsClock::time_point start)
    {
        return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(StatsClock::now() - start).count();
    }

    static void addTime(std::atomic<uint64_t>* to,
                        StatsClock::time_point start)
    {
        to->fetch_add((uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(StatsClock::now() - start).count(), std::memory_order_relaxed);
    }

    uint64_t maxSliceRuns() const
    {
        uint64_t most = 0;
        for (const std::atomic<uint64_t>& n : sliceRuns) {
            most = std::max(most, n.load(std::memory_order_relaxed));
        }

        return most;
    }
};

std::atomic<uint64_t> fftCellsSoFar { 0 };

/**
 * @brief The FFT gather's scratches of one render and what it did with them. A worker takes one
 * for its run of lines and gives it back after, so that a render builds no more than it runs
 * workers at once, whatever its blocks; a scratch's buffers only grow, so what they hold at the
 * end is the most they held.
 **/
class ZDefocusFftPool {
public:
    static std::shared_ptr<BokehFftScratch> take(const std::shared_ptr<ZDefocusFftPool>& pool)
    {
        std::unique_ptr<BokehFftScratch> scratch;
        {
            const std::lock_guard<std::mutex> lock(pool->_mutex);
            if (!pool->_free.empty()) {
                scratch = std::move(pool->_free.back());
                pool->_free.pop_back();
            } else {
                scratch.reset(new BokehFftScratch());
                ++pool->_created;
            }
        }

        return std::shared_ptr<BokehFftScratch>(scratch.release(), [pool](BokehFftScratch* given) {
            const std::lock_guard<std::mutex> lock(pool->_mutex);
            pool->_free.emplace_back(given);
        });
    }

    /// A cell gathered since started over blocks of outWidth x outHeight with the halos.
    void addCell(int outWidth,
                 int outHeight,
                 int haloX,
                 int haloY,
                 StatsClock::time_point started)
    {
        cells.fetch_add(1, std::memory_order_relaxed);
        fftCellsSoFar.fetch_add(1, std::memory_order_relaxed);
        int nx = 0;
        int ny = 0;
        BokehFftKernel::transformSize(outWidth, outHeight, haloX, haloY, &nx, &ny);
        const std::size_t block = bokehFftBlockBytes(outWidth, outHeight, haloX, haloY);
        const std::size_t row = (std::size_t)nx * sizeof(double);
        raiseTo(&largestRow, row);
        raiseTo(&largestSpectrum, block - row);
        ns.fetch_add((uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(StatsClock::now() - started).count(), std::memory_order_relaxed);
    }

    /**
     * @brief Once every worker has given its scratch back. A scratch's row and spectrum grow
     * apart, to the widest block's and the largest block's, so one block set is the sum of those.
     **/
    ZDefocusFftStats stats(std::size_t slices) const
    {
        ZDefocusFftStats out;
        const std::lock_guard<std::mutex> lock(_mutex);
        out.slices = slices;
        out.cells = (std::size_t)cells.load(std::memory_order_relaxed);
        out.milliseconds = 1e-6 * (double)ns.load(std::memory_order_relaxed);
        out.scratches = _created;
        out.bytes = 0;
        for (const std::unique_ptr<BokehFftScratch>& scratch : _free) {
            out.bytes += scratch->bufferBytes();
        }
        out.blockBytes = (std::size_t)(largestRow.load(std::memory_order_relaxed) + largestSpectrum.load(std::memory_order_relaxed));

        return out;
    }

private:
    std::atomic<uint64_t> cells { 0 };
    std::atomic<uint64_t> ns { 0 };
    std::atomic<uint64_t> largestRow { 0 };
    std::atomic<uint64_t> largestSpectrum { 0 };
    mutable std::mutex _mutex;
    std::vector<std::unique_ptr<BokehFftScratch>> _free;
    std::size_t _created = 0;
};

/**
 * @brief The FFT gather of one held cell kernel over the pixels of a band that read it: over
 * rect, a plane for the weights, then one for each of the job's planes of the kernel's channel
 * group in their order. Empty where nothing reads it.
 **/
struct ZDefocusFftCell {
    RectI rect;
    std::vector<float> values;

    void clear()
    {
        rect = RectI();
        std::vector<float>().swap(values);
    }

    /// Plane slot's value at x, y, 0 outside rect.
    float at(int slot,
             int x,
             int y) const
    {
        if ((x < rect.x1) || (x >= rect.x2) || (y < rect.y1) || (y >= rect.y2)) {
            return 0.f;
        }
        const std::size_t w = (std::size_t)rect.width();

        return values[((std::size_t)slot * (std::size_t)rect.height() + (std::size_t)(y - rect.y1)) * w + (std::size_t)(x - rect.x1)];
    }
};

BokehShape
shapeOf(int kernelType)
{
    switch (kernelType) {
    case kKernelTypeBlades:
        return BokehShape::Blades;
    case kKernelTypeImage:
        return BokehShape::Image;
    default:
        return BokehShape::Disc;
    }
}

// The side of the tiles the CPU skips the gathers of where a slice has nothing to spread: small
// enough to follow a slice's outline, large enough that the masks cost nothing beside the gathers.
const int kOccupancyTile = 32;

struct ZDefocusLayer {
    std::vector<BokehRun> runs;
    // A kernel that leaves the image unchanged: the layer is its weighted source.
    bool sharp = true;
};

/**
 * @brief What the passes of one render share. Over cocRect, a superset of every plane job's
 * scratch: each pixel's nearer slice and the weight of the next one, for the focal plane output
 * its class, or for the Blur Radius and Slices outputs its colour. The layers' runs, the highlight and the render window. Per plane job, the
 * prefix tables, (width + 1) x height doubles for each plane and one for the slice's weights, and
 * the accumulated coverage, width x height floats; only a job larger than any before reallocates
 * them, and never while a pass of another job runs.
 **/
struct ZDefocusState {
    RectI cocRect;
    std::vector<uint16_t> slice;
    std::vector<float> frac;
    // The Blur Radius and Slices outputs: each pixel's red, green and blue.
    std::vector<float> rgb;
    // The Edge Split output under Snap: each pixel's circle of confusion, over cocRect.
    std::vector<float> cocs;
    // The Defocus Error output: the layers carry, in the red, only the weight the fill adds, so
    // that the composite over the coverage is the share of each pixel the fill makes up; and over
    // cocRect, 1 where Max Size limits the pixel's bokeh.
    bool defocusError = false;
    std::vector<unsigned char> maxSized;
    std::vector<ZDefocusLayer> layers;
    BokehHighlight highlight;
    RectI window;
    EdgeMode edgeMode = EdgeMode::Black;

    // With lens aberrations: whether slice k leaves channel group g sharp, groupSharp[k][g]; the runs
    // of slice k's kernel for a group and cell (i, j) of its lens, sliceLens[k]; those of the band
    // being composited, in bands[sliceBand[k]], one per lens; and a coverage per group, one after
    // another, so that each channel is divided by its own. lens has the slices' channel groups.
    std::shared_ptr<const LensAberration> lens;
    std::vector<std::shared_ptr<const LensAberration>> sliceLens;
    std::vector<int> sliceBand;
    std::vector<std::vector<unsigned char>> groupSharp;
    std::function<BokehRunCache::Runs(int, int, int, int, const std::function<bool()>&)> kernel;
    // With a traced lens, the halo slice k's kernels for a group are cropped to, which the
    // gather keeps them within when it moves them: every band's margin is then 1.
    std::function<void(int, int, int*, int*)> caps;
    std::vector<LensBandRuns> bands;
    int coverageGroups = 1;
    std::size_t lensTaps = 1;
    // With lens aberrations, what slice k's kernel for a group reads around each pixel, before any
    // is built.
    std::function<ZDefocusReach(int, int)> lensReach;
    // Null unless NATRON_ZDEFOCUS_STATS is set.
    std::shared_ptr<ZDefocusStats> stats;

    // With a traced lens: slice k's dense kernel for a group and cell; per slice and group,
    // whether it gathers by FFT rather than over runs; per held kernel of the band being
    // composited, at LensBandRuns::index(), its FFT gather; and the scratches those take.
    std::function<BokehRunCache::Dense(int, int, int, int, const std::function<bool()>&)> dense;
    std::vector<std::vector<unsigned char>> fftGroup;
    std::vector<ZDefocusFftCell> fftCells;
    std::shared_ptr<ZDefocusFftPool> fftPool = std::make_shared<ZDefocusFftPool>();
    // The format's size at the render's scale, which no block outgrows.
    int formatWidth = 0;
    int formatHeight = 0;

    bool gathersByFft(int k,
                      int group) const
    {
        return ((std::size_t)k < fftGroup.size()) && fftGroup[(std::size_t)k][(std::size_t)group];
    }

    // Per plane job, for the slice being composited: per scratch row, whether its layer has a
    // value in each tile column, as its prefix tables are built; the tiles it has one in; per
    // channel group, the tiles its gather needs; and with lens aberrations, per band of
    // bands(window), whether each of the band's held kernels is read, at LensBandRuns::index().
    std::vector<unsigned char> rowOccupied;
    ZDefocusTileMask occupied;
    std::vector<ZDefocusTileMask> needed;
    std::vector<std::vector<unsigned char>> bandCells;
    // Where findNeededCells() also records the cells it finds, null when nothing asks for them;
    // and whether the passes stop at that, as the probe's do, building no prefix table.
    ZDefocusOccupancy* occupancyOut = nullptr;
    bool occupancyOnly = false;

    std::mutex mutex;
    std::unique_ptr<double[]> tables;
    std::size_t capacity = 0;
    std::unique_ptr<float[]> coverage;
    std::size_t coverageCapacity = 0;

    // Whether used slice k opens and closes its occlusion group, from back to front; and per pixel,
    // nPlanes colour planes then one coverage plane per channel group, the sums of the open
    // group's slices so far, laid over slot 2 and the coverage when the group closes.
    std::vector<unsigned char> opensGroup;
    std::vector<unsigned char> closesGroup;
    std::unique_ptr<float[]> group;
    std::size_t groupCapacity = 0;

    static std::size_t tablePlaneSize(const PassScratch& scratch)
    {
        return ((std::size_t)scratch.width + 1) * (std::size_t)scratch.height;
    }

    void reserve(const PassScratch& scratch)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const std::size_t size = occupancyOnly ? 0 : tablePlaneSize(scratch) * ((std::size_t)scratch.nPlanes + 1);
        if (capacity < size) {
            tables.reset(new double[size]);
            capacity = size;
        }
        const std::size_t pixels = (std::size_t)scratch.width * (std::size_t)scratch.height * (std::size_t)coverageGroups;
        if (coverageCapacity < pixels) {
            coverage.reset(new float[pixels]);
            coverageCapacity = pixels;
        }
        const std::size_t groupPixels = occupancyOnly ? 0 : (std::size_t)scratch.width * (std::size_t)scratch.height * ((std::size_t)scratch.nPlanes + (std::size_t)coverageGroups);
        if (groupCapacity < groupPixels) {
            group.reset(new float[groupPixels]);
            groupCapacity = groupPixels;
        }
        const std::size_t occupancy = (std::size_t)scratch.height * (std::size_t)tileColumns(scratch);
        if (rowOccupied.size() < occupancy) {
            rowOccupied.resize(occupancy);
        }
    }

    static int tileColumns(const PassScratch& scratch)
    {
        return (scratch.width + kOccupancyTile - 1) / kOccupancyTile;
    }

    /// The index in cocRect of the first pixel of row y of scratch.
    std::size_t cocIndex(const PassScratch& scratch,
                         int y) const
    {
        return (std::size_t)(scratch.rect.y1 + y - cocRect.y1) * (std::size_t)cocRect.width() + (std::size_t)(scratch.rect.x1 - cocRect.x1);
    }

    // With Edge Split on Unmix: over cocRect, each pixel's index in splitPixels, -1 when it is not
    // a candidate; per candidate, where its front and back samples sit. Per plane job, the split
    // of each candidate and, after nPlanes front colours, nPlanes back ones, boosted and per unit
    // of the sample's weight.
    struct SplitPixel {
        ZDefocusEdgeCandidate edge;
        uint16_t frontSlice = 0;
        uint16_t backSlice = 0;
        float frontFrac = 0.f;
        float backFrac = 0.f;
        int x = 0;
    };
    std::vector<int32_t> candidateOf;
    std::vector<SplitPixel> splitPixels;
    std::vector<ZDefocusEdgeUnmix> splits;
    std::vector<float> splitColours;
    int splitPlanes = 0;

    // With Fill Behind: per used slice, the farthest slice of its occlusion group; per opening
    // slice, its group's nearest slice; each slice's signed radius in pixels; and the jump flood's
    // steps. Per plane job, over the scratch, the hole, the group's weight and the nearer blur's
    // signed radius as the pixels are placed; the hole, the weight a seed needs, and the group's
    // signed radius at each pixel's own depth; the flood's two buffers, and each pixel's fill: the
    // seed it copies, scaled. The fill applies to the slices of the group fillOpener opens.
    bool fillBehind = false;
    std::vector<int> groupOpener;
    std::vector<int> groupNearest;
    std::vector<float> sliceSigned;
    std::vector<int> floodSteps;
    std::vector<float> fillHole;
    std::vector<float> fillWeight;
    std::vector<float> fillReach;
    std::vector<float> fillSeedHole;
    std::vector<float> fillSeedWeight;
    std::vector<float> fillRadius;
    std::vector<int32_t> flood[2];
    std::vector<int32_t> fillSeed;
    std::vector<float> fillScale;
    int fillOpener = -1;
    // Per scratch row, the first and last pixel fillRow() may fill, -1 for none; and the bounds of
    // those, x1, y1, x2 and y2, empty when there are none. The seeds, the flood and the fill only
    // run within the flood's reach of them, since nothing farther changes what fills them.
    std::vector<int> fillFirst;
    std::vector<int> fillLast;
    int fillBox[4] = { 0, 0, 0, 0 };

    /**
     * @brief The columns [*x1, *x2) of row y of scratch within margin pixels of fillBox, false
     * when the row has none.
     **/
    bool fillSpan(const PassScratch& scratch,
                  int y,
                  int margin,
                  int* x1,
                  int* x2) const
    {
        if ((fillBox[0] >= fillBox[2]) || (y < fillBox[1] - margin) || (y >= fillBox[3] + margin)) {
            return false;
        }
        *x1 = std::max(0, fillBox[0] - margin);
        *x2 = std::min(scratch.width, fillBox[2] + margin);

        return *x1 < *x2;
    }

    void reserveSplits(int nPlanes)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        splitPlanes = nPlanes;
        if (splits.size() < splitPixels.size()) {
            splits.resize(splitPixels.size());
        }
        const std::size_t size = splitPixels.size() * 2 * (std::size_t)nPlanes;
        if (splitColours.size() < size) {
            splitColours.resize(size);
        }
    }

    void resetFill()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        fillOpener = -1;
    }

    void reserveFill(const PassScratch& scratch)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const std::size_t pixels = (std::size_t)scratch.width * (std::size_t)scratch.height;
        if (fillSeed.size() < pixels) {
            fillHole.resize(pixels);
            fillWeight.resize(pixels);
            fillReach.resize(pixels);
            fillSeedHole.resize(pixels);
            fillSeedWeight.resize(pixels);
            fillRadius.resize(pixels);
            flood[0].resize(pixels);
            flood[1].resize(pixels);
            fillSeed.resize(pixels);
            fillScale.resize(pixels);
        }
        if (fillFirst.size() < (std::size_t)scratch.height) {
            fillFirst.resize((std::size_t)scratch.height);
            fillLast.resize((std::size_t)scratch.height);
        }
    }

    /// One slice and weight of a pixel's samples, and its colour: slot 1's, or splitColours from colour on.
    struct Part {
        int k;
        float w;
        int64_t colour;
    };

    /**
     * @brief The parts of the pixel at index at of cocRect, at most four: its tent between two
     * slices, or a split candidate's front and back samples' tents.
     **/
    int parts(std::size_t at,
              Part* out) const
    {
        const int32_t c = candidateOf.empty() ? -1 : candidateOf[at];
        if ((c < 0) || splits[c].whole) {
            out[0] = Part { slice[at], 1.f - frac[at], -1 };
            out[1] = Part { slice[at] + 1, frac[at], -1 };

            return 2;
        }
        const SplitPixel& pixel = splitPixels[c];
        const ZDefocusEdgeUnmix& split = splits[c];
        const int64_t colours = (int64_t)c * 2 * splitPlanes;
        int n = 0;
        if (split.frontWeight > 0.f) {
            out[n++] = Part { pixel.frontSlice, split.frontWeight * (1.f - pixel.frontFrac), colours };
            out[n++] = Part { pixel.frontSlice + 1, split.frontWeight * pixel.frontFrac, colours };
        }
        if (split.backWeight > 0.f) {
            out[n++] = Part { pixel.backSlice, split.backWeight * (1.f - pixel.backFrac), colours + splitPlanes };
            out[n++] = Part { pixel.backSlice + 1, split.backWeight * pixel.backFrac, colours + splitPlanes };
        }

        return n;
    }

    float weightAt(std::size_t at,
                   int k) const
    {
        Part part[4];
        const int n = parts(at, part);
        float w = 0.f;
        for (int i = 0; i < n; ++i) {
            if (part[i].k == k) {
                w += part[i].w;
            }
        }

        return w;
    }

    /// Slice k's weight times colour at index at of cocRect, of plane p, whose slot 1 value is own.
    float layerAt(std::size_t at,
                  int k,
                  int p,
                  float own) const
    {
        Part part[4];
        const int n = parts(at, part);
        float v = 0.f;
        for (int i = 0; i < n; ++i) {
            if ((part[i].k == k) && (part[i].w > 0.f)) {
                v += part[i].w * ((part[i].colour < 0) ? own : splitColours[(std::size_t)(part[i].colour + p)]);
            }
        }

        return v;
    }

    /// The index in cocRect of the pixel at index i of scratch.
    std::size_t cocAt(const PassScratch& scratch,
                      int32_t i) const
    {
        return cocIndex(scratch, i / scratch.width) + (std::size_t)(i % scratch.width);
    }

    bool fills(int k) const
    {
        return (fillOpener >= 0) && (groupOpener[k] == fillOpener);
    }

    /// Whether slice k's weights and colours are each pixel's own tent alone.
    bool plain(int k) const
    {
        return candidateOf.empty() && !fills(k) && !defocusError;
    }

    /// Slice k's weight over row y of scratch.
    void weightRow(const PassScratch& scratch,
                   int k,
                   int y,
                   float* w) const
    {
        const std::size_t base = cocIndex(scratch, y);
        if (candidateOf.empty()) {
            for (int x = 0; x < scratch.width; ++x) {
                const int s = slice[base + x];
                w[x] = (s == k) ? 1.f - frac[base + x] : ((s + 1 == k) ? frac[base + x] : 0.f);
            }
        } else {
            for (int x = 0; x < scratch.width; ++x) {
                w[x] = weightAt(base + x, k);
            }
        }
        if (!fills(k)) {
            return;
        }
        const std::size_t row = (std::size_t)y * (std::size_t)scratch.width;
        for (int x = 0; x < scratch.width; ++x) {
            const int32_t seed = fillSeed[row + x];
            if (seed >= 0) {
                w[x] += fillScale[row + x] * weightAt(cocAt(scratch, seed), k);
            }
        }
    }

    /**
     * @brief Slice k's weight times colour over columns x1 .. x2 - 1 of row y of plane p of
     * scratch, into out[0 .. x2 - x1), 0 where it is not finite; for Defocus Error, the weight the
     * fill adds in the red and 0 in the other planes.
     **/
    void layerRow(const PassScratch& scratch,
                  int k,
                  int y,
                  int p,
                  int x1,
                  int x2,
                  float* out) const
    {
        const std::size_t base = cocIndex(scratch, y);
        const std::size_t row = (std::size_t)y * (std::size_t)scratch.width;
        const float* const src = scratch.plane(1, p);
        const bool filled = fills(k);
        if (defocusError) {
            const bool red = scratch.channelBits[p] == 0;
            for (int x = x1; x < x2; ++x) {
                const int32_t seed = (red && filled) ? fillSeed[row + x] : -1;
                const float v = (seed >= 0) ? fillScale[row + x] * weightAt(cocAt(scratch, seed), k) : 0.f;
                out[x - x1] = std::isfinite(v) ? v : 0.f;
            }

            return;
        }
        for (int x = x1; x < x2; ++x) {
            float v = layerAt(base + x, k, p, src[row + x]);
            if (filled && (fillSeed[row + x] >= 0)) {
                const int32_t seed = fillSeed[row + x];
                v += fillScale[row + x] * layerAt(cocAt(scratch, seed), k, p, src[seed]);
            }
            out[x - x1] = std::isfinite(v) ? v : 0.f;
        }
    }

    /// The signed blur radius of a tent between slices k and k + 1, frac of the way to k + 1.
    float tentRadius(int k,
                     float frac) const
    {
        if ((frac > 0.f) && (k + 1 < (int)sliceSigned.size())) {
            return (1.f - frac) * sliceSigned[k] + frac * sliceSigned[k + 1];
        }

        return sliceSigned[k];
    }

    /**
     * @brief Adds a tent of weight w between slices k and k + 1, frac of the way to k + 1, to the
     * coverage of the occlusion group of slices nearest .. farthest: to hole and, by its signed
     * radius, to holeRadius where it is nearer, to weight where it is in the group.
     **/
    void addTent(int k,
                 float frac,
                 float w,
                 int nearest,
                 int farthest,
                 float* hole,
                 float* holeRadius,
                 float* weight) const
    {
        const float r = tentRadius(k, frac);
        const int ks[2] = { k, k + 1 };
        const float ws[2] = { w * (1.f - frac), w * frac };
        for (int j = 0; j < 2; ++j) {
            if (!(ws[j] > 0.f) || (ks[j] > farthest)) {
                continue;
            }
            if (ks[j] < nearest) {
                *hole += ws[j];
                *holeRadius += ws[j] * r;
            } else {
                *weight += ws[j];
            }
        }
    }

    /**
     * @brief At index at of cocRect, for the occlusion group of slices nearest .. farthest: as the
     * pixel is placed, the coverage of nearer slices, up to 1, their mean signed blur radius, and
     * the group's own coverage; and at the pixel's own depth, before any edge split, the coverage
     * of nearer slices, the coverage with which the pixel can seed the fill, and its signed radius.
     **/
    void groupCoverage(std::size_t at,
                       int nearest,
                       int farthest,
                       float* hole,
                       float* weight,
                       float* reach,
                       float* seedHole,
                       float* seedWeight,
                       float* radius) const
    {
        const int32_t c = candidateOf.empty() ? -1 : candidateOf[at];
        const bool split = (c >= 0) && !splits[c].whole;
        float h = 0.f;
        float hr = 0.f;
        float w = 0.f;
        if (split) {
            const SplitPixel& pixel = splitPixels[c];
            addTent(pixel.frontSlice, pixel.frontFrac, splits[c].frontWeight, nearest, farthest, &h, &hr, &w);
            addTent(pixel.backSlice, pixel.backFrac, splits[c].backWeight, nearest, farthest, &h, &hr, &w);
        } else {
            addTent(slice[at], frac[at], 1.f, nearest, farthest, &h, &hr, &w);
        }
        *hole = std::min(1.f, h);
        *weight = w;
        *reach = (h > 0.f) ? hr / h : 0.f;

        float ownHole = 0.f;
        float ownRadius = 0.f;
        float ownWeight = 0.f;
        if (split) {
            addTent(slice[at], frac[at], 1.f, nearest, farthest, &ownHole, &ownRadius, &ownWeight);
        } else {
            ownHole = h;
            ownWeight = w;
        }
        *seedHole = std::min(1.f, ownHole);
        // A split pixel's colours are estimates mixed across its edge, and its weight in the group
        // is not the one its fill would be scaled by, so it never seeds.
        *seedWeight = split ? 0.f : ownWeight;
        *radius = tentRadius(slice[at], frac[at]);
    }
};

using ZDefocusStatePtr = std::shared_ptr<ZDefocusState>;

// The fewest rows of a band of lens cells, so that a small cell grid still gathers in parallel.
const int kMinBandRows = 32;
using Worker = std::function<PassRowFn(const PassScratch&)>;

/// Slot 1, every pixel of every plane: slot 0 with its highlights boosted.
Worker
boostWorker(const ZDefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        const BokehHighlight highlight = state->highlight;
        const PassScratch* buffers = &scratch;

        return [highlight, buffers](int line) {
            const int height = buffers->height;
            const int width = buffers->width;
            const int p = line / height;
            const std::size_t row = (std::size_t)(line % height) * width;
            const float* const src = buffers->plane(0, p) + row;
            float* const dst = buffers->plane(1, p) + row;
            if (!highlight.isActive()) {
                std::copy(src, src + width, dst);

                return;
            }
            for (int x = 0; x < width; ++x) {
                dst[x] = highlight.boost(src[x]);
            }
        };
    };
}

/// Slot 2 and the coverage, every pixel: zero, which the layers are laid over.
Worker
clearWorker(const ZDefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        state->reserve(scratch);
        state->resetFill();
        float* const coverage = state->coverage.get();
        const int groups = state->coverageGroups;
        const PassScratch* buffers = &scratch;

        return [coverage, groups, buffers](int y) {
            const int width = buffers->width;
            const std::size_t row = (std::size_t)y * width;
            const std::size_t stride = (std::size_t)width * (std::size_t)buffers->height;
            for (int p = 0; p < buffers->nPlanes; ++p) {
                float* const dst = buffers->plane(2, p) + row;
                std::fill(dst, dst + width, 0.f);
            }
            for (int g = 0; g < groups; ++g) {
                std::fill(coverage + g * stride + row, coverage + g * stride + row + width, 0.f);
            }
        };
    };
}

/// The prefix tables of slice k's layer, every row: its weights, and slot 1 times them.
Worker
prefixWorker(const ZDefocusStatePtr& state,
             int k)
{
    return [state, k](const PassScratch& scratch) -> PassRowFn {
        state->reserve(scratch);
        const ZDefocusState* s = state.get();
        double* const tables = state->tables.get();
        const std::size_t planeSize = ZDefocusState::tablePlaneSize(scratch);
        const PassScratch* buffers = &scratch;
        std::shared_ptr<std::vector<float>> rows = std::make_shared<std::vector<float>>((std::size_t)scratch.width * 2);
        const int tiles = ZDefocusState::tileColumns(scratch);
        unsigned char* const occupied = state->rowOccupied.data();

        return [s, k, tables, planeSize, buffers, rows, tiles, occupied](int y) {
            const int width = buffers->width;
            const int nPlanes = buffers->nPlanes;
            float* const w = rows->data();
            float* const layer = w + width;
            const std::size_t tableRow = (std::size_t)y * (width + 1);
            unsigned char* const occ = occupied + (std::size_t)y * (std::size_t)tiles;
            std::fill(occ, occ + tiles, 0);
            // As bokehPrefixRow() counts them: a value that is not finite adds nothing.
            const auto mark = [occ, tiles, width](const float* v) {
                for (int t = 0; t < tiles; ++t) {
                    const int end = std::min(width, (t + 1) * kOccupancyTile);
                    for (int x = t * kOccupancyTile; !occ[t] && (x < end); ++x) {
                        occ[t] = (std::isfinite(v[x]) && (v[x] != 0.f)) ? 1 : 0;
                    }
                }
            };
            s->weightRow(*buffers, k, y, w);
            mark(w);
            const bool tabled = !s->occupancyOnly;
            if (tabled) {
                bokehPrefixRow(w, width, tables + (std::size_t)nPlanes * planeSize + tableRow);
            }
            const bool plain = s->plain(k);
            for (int p = 0; p < nPlanes; ++p) {
                if (plain) {
                    const float* const src = buffers->plane(1, p) + (std::size_t)y * width;
                    for (int x = 0; x < width; ++x) {
                        layer[x] = w[x] * src[x];
                    }
                } else {
                    s->layerRow(*buffers, k, y, p, 0, width, layer);
                }
                mark(layer);
                if (tabled) {
                    bokehPrefixRow(layer, width, tables + (std::size_t)p * planeSize + tableRow);
                }
            }
        };
    };
}

/**
 * @brief Into bandCells, for each band of slice k's lens over the window, whether a gather over
 * the needed tiles of the window reads each held kernel: with a traced lens, the four cells
 * lensBlendGatherRow() blends at each pixel, otherwise the cell forEachSegment() and rowOf() put it in.
 **/
void
findNeededCells(ZDefocusState* s,
                const PassScratch& scratch,
                int k,
                const std::function<bool()>& cancelled)
{
    const LensAberration& lens = *s->sliceLens[k];
    const LensBandRuns& held = s->bands[(std::size_t)s->sliceBand[k]];
    const std::vector<LensBand> bandList = lens.bands(s->window, kMinBandRows);
    const int x1 = std::clamp(s->window.x1 - scratch.rect.x1, 0, scratch.width);
    const int x2 = std::clamp(s->window.x2 - scratch.rect.x1, x1, scratch.width);
    const int rx1 = scratch.rect.x1;
    const int ry1 = scratch.rect.y1;
    const bool blend = held.margin > 0;
    const int groups = lens.groupCount();
    const bool skip = ZDefocus::tileSkipping();
    ZDefocusOccupancy* const out = s->occupancyOut;
    const unsigned usedGroups = out ? lens.groupsOf(scratch.channelBits.data(), scratch.nPlanes) : 0u;

    // Per window column, the lowest and highest cell column a pixel there reads.
    std::vector<int> columnLo((std::size_t)std::max(0, x2 - x1));
    std::vector<int> columnHi(columnLo.size());
    const int iLo = held.cells.i1 - held.margin;
    const int iHi = held.cells.i1 + held.cells.columns + held.margin - 2;
    if (blend) {
        for (int x = x1; x < x2; ++x) {
            double fx = 0.;
            double fy = 0.;
            lens.gridPosition(rx1 + x, ry1, &fx, &fy);
            columnLo[(std::size_t)(x - x1)] = std::clamp((int)std::floor(fx), iLo, iHi);
            columnHi[(std::size_t)(x - x1)] = columnLo[(std::size_t)(x - x1)] + 1;
        }
    } else {
        lens.forEachSegment(rx1 + x1, rx1 + x2, [&](int xa, int xb, int i) {
            std::fill(columnLo.begin() + (xa - rx1 - x1), columnLo.begin() + (xb - rx1 - x1), i);
            std::fill(columnHi.begin() + (xa - rx1 - x1), columnHi.begin() + (xb - rx1 - x1), i);
        });
    }

    s->bandCells.resize(bandList.size());
    for (std::size_t bi = 0; bi < bandList.size(); ++bi) {
        const LensBand& b = bandList[bi];
        std::vector<unsigned char>& cells = s->bandCells[bi];
        // Once cancelled, every kernel, so that no pass that still runs reads one never built.
        const bool mark = skip && !(cancelled && cancelled());
        cells.assign(held.size(b), mark ? 0 : 1);
        if (!mark) {
            if (out && skip) {
                out->cancelled = true;
            } else if (out) {
                const RectI pixels(rx1 + x1, std::max(b.y1, s->window.y1), rx1 + x2, std::min(b.y2, s->window.y2));
                for (int g = 0; !pixels.isNull() && (g < groups); ++g) {
                    if (s->groupSharp[k][g] || !(usedGroups & (1u << g))) {
                        continue;
                    }
                    for (int j = b.j1 - held.margin; j < b.j1 - held.margin + held.heldRows(b); ++j) {
                        for (int i = iLo; i < iLo + held.heldColumns(); ++i) {
                            out->add((std::size_t)k, g, i, j, pixels);
                        }
                    }
                }
            }
            continue;
        }
        const int y1 = std::clamp(std::max(b.y1, s->window.y1) - ry1, 0, scratch.height);
        const int y2 = std::clamp(std::min(b.y2, s->window.y2) - ry1, y1, scratch.height);
        const int jLo = b.j1 - held.margin;
        const int jHi = b.j2 + held.margin - 2;
        const auto rowRange = [&](int y, int* lo, int* hi) {
            if (!blend) {
                *lo = *hi = lens.rowOf(ry1 + y);

                return;
            }
            double fx = 0.;
            double fy = 0.;
            lens.gridPosition(rx1 + x1, ry1 + y, &fx, &fy);
            *lo = std::clamp((int)std::floor(fy), jLo, jHi);
            *hi = *lo + 1;
        };
        const int heldColumns = held.heldColumns();
        const int heldRows = held.heldRows(b);
        for (int g = 0; g < groups; ++g) {
            if (s->groupSharp[k][g]) {
                continue;
            }
            const ZDefocusTileMask& needed = s->needed[(std::size_t)g];
            for (int ty = y1 / kOccupancyTile; ty * kOccupancyTile < y2; ++ty) {
                int jMin = INT_MAX;
                int jMax = INT_MIN;
                for (int y = std::max(y1, ty * kOccupancyTile); y < std::min(y2, (ty + 1) * kOccupancyTile); ++y) {
                    int lo = 0;
                    int hi = 0;
                    rowRange(y, &lo, &hi);
                    jMin = std::min(jMin, lo);
                    jMax = std::max(jMax, hi);
                }
                for (int tx = x1 / kOccupancyTile; tx * kOccupancyTile < x2; ++tx) {
                    if (!needed.at(tx, ty)) {
                        continue;
                    }
                    int iMin = INT_MAX;
                    int iMax = INT_MIN;
                    for (int x = std::max(x1, tx * kOccupancyTile); x < std::min(x2, (tx + 1) * kOccupancyTile); ++x) {
                        iMin = std::min(iMin, columnLo[(std::size_t)(x - x1)]);
                        iMax = std::max(iMax, columnHi[(std::size_t)(x - x1)]);
                    }
                    const bool recorded = out && (usedGroups & (1u << g));
                    const RectI tile(rx1 + std::max(x1, tx * kOccupancyTile), ry1 + std::max(y1, ty * kOccupancyTile), rx1 + std::min(x2, (tx + 1) * kOccupancyTile),
                                     ry1 + std::min(y2, (ty + 1) * kOccupancyTile));
                    for (int j = std::max(jMin, b.j1 - held.margin); j <= std::min(jMax, b.j1 - held.margin + heldRows - 1); ++j) {
                        for (int i = std::max(iMin, iLo); i <= std::min(iMax, iLo + heldColumns - 1); ++i) {
                            cells[held.index(b, g, i, j)] = 1;
                            if (recorded) {
                                out->add((std::size_t)k, g, i, j, tile);
                            }
                        }
                    }
                }
            }
        }
    }
} // findNeededCells

/**
 * @brief On line 0 alone, from the occupancy prefixWorker() found for slice k: the tiles each
 * channel group's gather needs, every tile when tile skipping is off, and with lens aberrations
 * the kernels the gathers over those read.
 **/
Worker
occupancyWorker(const ZDefocusStatePtr& state,
                int k)
{
    return [state, k](const PassScratch& scratch) -> PassRowFn {
        state->reserve(scratch);
        ZDefocusState* s = state.get();
        const PassScratch* buffers = &scratch;
        const std::function<bool()> cancelled = passCancelled(scratch);

        return [s, k, buffers, cancelled](int y) {
            if (y != 0) {
                return;
            }
            const int width = buffers->width;
            const int height = buffers->height;
            const int tiles = ZDefocusState::tileColumns(*buffers);
            ZDefocusTileMask& occupied = s->occupied;
            occupied.reset(kOccupancyTile, width, height, 0);
            for (int row = 0; row < height; ++row) {
                const unsigned char* const occ = &s->rowOccupied[(std::size_t)row * (std::size_t)tiles];
                unsigned char* const bits = &occupied.bits[(std::size_t)(row / kOccupancyTile) * (std::size_t)tiles];
                for (int t = 0; t < tiles; ++t) {
                    bits[t] = bits[t] | occ[t];
                }
            }
            const bool skip = ZDefocus::tileSkipping();
            const int groups = s->lens ? s->lens->groupCount() : 1;
            s->needed.resize((std::size_t)groups);
            for (int g = 0; g < groups; ++g) {
                ZDefocusTileMask& needed = s->needed[(std::size_t)g];
                if (!skip) {
                    needed.reset(kOccupancyTile, width, height, 1);
                } else if (!s->lens) {
                    ZDefocus::neededTiles(occupied, ZDefocus::runsReach(s->layers[k].runs), s->edgeMode, &needed);
                } else if (s->groupSharp[k][g]) {
                    needed.reset(kOccupancyTile, width, height, 0);
                } else {
                    ZDefocus::neededTiles(occupied, s->lensReach(k, g), s->edgeMode, &needed);
                }
            }
            if (s->lens) {
                findNeededCells(s, *buffers, k, cancelled);
            }
        };
    };
}

/**
 * @brief gather(xa, xb) over the pieces of columns x1 .. x2 - 1 of row y in tiles needed has, into
 * dst + xa - x1, and 0 over the rest: what a gather there gives, since it reads only zeros.
 **/
template <typename F>
void
gatherNeeded(const ZDefocusTileMask& needed,
             int y,
             int x1,
             int x2,
             float* dst,
             F gather)
{
    const int ty = y / needed.tile;
    int x = x1;
    while (x < x2) {
        const bool on = needed.at(x / needed.tile, ty);
        int end = std::min(x2, (x / needed.tile + 1) * needed.tile);
        while ((end < x2) && (needed.at(end / needed.tile, ty) == on)) {
            end = std::min(x2, end + needed.tile);
        }
        if (on) {
            gather(x, end);
        } else {
            std::fill(dst + (x - x1), dst + (end - x1), 0.f);
        }
        x = end;
    }
}

// The largest difference in blur radius, in full-size pixels, between slices that composite as one
// surface: below it the step a slice boundary leaves is too small to see, and at the harness's
// 512 px scenes it stays under the smallest real occluder gap (aliasedEdge's, about 8 px).
const double kGroupGapPixels = 3.;

/**
 * @brief Which used slices open and close their occlusion group, from back to front. A group opens
 * at its farthest slice and takes each nearer used slice on the same side of the focus whose
 * signed blur radius is within the gap of that first one's, so that a group never spans more than
 * the gap whatever the slice spacing, and the two sides of the focus never add.
 **/
void
groupBounds(const std::vector<ZDefocusSlice>& sliceList,
            const std::vector<unsigned char>& used,
            double renderScale,
            std::vector<unsigned char>* opens,
            std::vector<unsigned char>* closes)
{
    opens->assign(sliceList.size(), 0);
    closes->assign(sliceList.size(), 0);
    const double gap = kGroupGapPixels * renderScale;
    int last = -1;
    double first = 0.;

    for (int k = (int)sliceList.size() - 1; k >= 0; --k) {
        if (!used[k]) {
            continue;
        }
        const double r = std::copysign(std::max(sliceList[k].radiusX, sliceList[k].radiusY), sliceList[k].coc);
        if ((last >= 0) && (first * r >= 0.) && (std::abs(first - r) < gap)) {
            last = k;
            continue;
        }
        if (last >= 0) {
            (*closes)[last] = 1;
        }
        (*opens)[k] = 1;
        first = r;
        last = k;
    }
    if (last >= 0) {
        (*closes)[last] = 1;
    }
}

/**
 * @brief What a slice adds to its occlusion group: in itself when the group is that slice alone,
 * else sum, which the group's first slice sets and each nearer one adds to.
 **/
const float*
addToGroup(const float* in,
           float* sum,
           bool opens,
           bool closes,
           int n)
{
    if (opens && closes) {
        return in;
    }
    for (int i = 0; i < n; ++i) {
        sum[i] = opens ? in[i] : sum[i] + in[i];
    }

    return sum;
}

/// A closed group's colour c laid over dst, which keeps what its coverage a leaves of it.
void
layGroup(const float* c,
         const float* a,
         float* dst,
         int n)
{
    for (int i = 0; i < n; ++i) {
        dst[i] = c[i] + std::max(0.f, 1.f - a[i]) * dst[i];
    }
}

/**
 * @brief Over the render window, slice k's defocused layer added to its occlusion group, and when
 * the group closes, the group laid over slot 2 and the coverage: its colour plus what its
 * coverage leaves of the groups behind it. The slices of one surface that the tent split spreads
 * apart then never hide each other.
 **/
Worker
compositeWorker(const ZDefocusStatePtr& state,
                int k)
{
    return [state, k](const PassScratch& scratch) -> PassRowFn {
        state->reserve(scratch);
        const ZDefocusState* s = state.get();
        const double* const tables = s->tables.get();
        float* const coverage = state->coverage.get();
        float* const group = state->group.get();
        const bool opens = state->opensGroup[k];
        const bool closes = state->closesGroup[k];
        const std::size_t planeSize = ZDefocusState::tablePlaneSize(scratch);
        const PassScratch* buffers = &scratch;
        const int x1 = std::clamp(s->window.x1 - scratch.rect.x1, 0, scratch.width);
        const int x2 = std::clamp(s->window.x2 - scratch.rect.x1, x1, scratch.width);
        const int y1 = s->window.y1 - scratch.rect.y1;
        const int y2 = s->window.y2 - scratch.rect.y1;
        const std::size_t n = (std::size_t)std::max(1, x2 - x1);
        std::shared_ptr<std::vector<double>> acc = std::make_shared<std::vector<double>>(n);
        std::shared_ptr<std::vector<float>> rows = std::make_shared<std::vector<float>>(2 * n + (std::size_t)scratch.width);

        const std::shared_ptr<ZDefocusStats::ChunkSpan> span = s->stats ? s->stats->chunkSpan((std::size_t)k, false) : std::shared_ptr<ZDefocusStats::ChunkSpan>();

        return [s, k, tables, coverage, group, opens, closes, planeSize, buffers, x1, x2, y1, y2, n, acc, rows, span](int y) {
            if ((y < y1) || (y >= y2) || (x1 == x2)) {
                return;
            }
            ZDefocusStats* const stats = s->stats.get();
            const StatsClock::time_point started = stats ? StatsClock::now() : StatsClock::time_point();
            const int width = buffers->width;
            const int height = buffers->height;
            const int nPlanes = buffers->nPlanes;
            const ZDefocusLayer& layer = s->layers[k];
            float* const a = rows->data();
            float* const c = a + n;
            float* const w = c + n;
            const std::size_t row = (std::size_t)y * width;
            const std::size_t stride = (std::size_t)width * (std::size_t)height;
            if (layer.sharp) {
                s->weightRow(*buffers, k, y, w);
                std::copy(w + x1, w + x2, a);
            } else {
                gatherNeeded(s->needed[0], y, x1, x2, a, [&](int xa, int xb) {
                    bokehGatherRow(tables + (std::size_t)nPlanes * planeSize, width, height, layer.runs, y, xa, xb, s->edgeMode, acc->data(), a + (xa - x1));
                });
            }
            const int m = x2 - x1;
            const float* const groupAlpha = addToGroup(a, group + (std::size_t)nPlanes * stride + row + x1, opens, closes, m);
            for (int p = 0; p < nPlanes; ++p) {
                if (layer.sharp && !s->plain(k)) {
                    s->layerRow(*buffers, k, y, p, x1, x2, c);
                } else if (layer.sharp) {
                    const float* const src = buffers->plane(1, p) + row + x1;
                    for (int i = 0; i < x2 - x1; ++i) {
                        c[i] = (a[i] > 0.f && std::isfinite(src[i])) ? a[i] * src[i] : 0.f;
                    }
                } else {
                    gatherNeeded(s->needed[0], y, x1, x2, c, [&](int xa, int xb) {
                        bokehGatherRow(tables + (std::size_t)p * planeSize, width, height, layer.runs, y, xa, xb, s->edgeMode, acc->data(), c + (xa - x1));
                    });
                }
                const float* const groupColour = addToGroup(c, group + (std::size_t)p * stride + row + x1, opens, closes, m);
                if (closes) {
                    layGroup(groupColour, groupAlpha, buffers->plane(2, p) + row + x1, m);
                }
            }
            if (closes) {
                layGroup(groupAlpha, groupAlpha, coverage + row + x1, m);
            }
            if (stats) {
                ZDefocusStats::addTime(&stats->gatherNs, started);
            }
            if (span) {
                ZDefocusStats::addTime(&stats->slices[(std::size_t)k].gatherNs, started);
            }
        };
    };
}

/**
 * @brief The Defocus Error output over columns x1 .. x2 - 1 of a row of the plane of channel bit,
 * dst holding the composite and cov its coverage, maxSized the row's Max Size flags: the filled
 * share in the red, kept within [0, 1]; 1 in the green where Max Size limits the bokeh; 0 in the
 * blue and 1 in the alpha.
 **/
void
defocusErrorRow(int bit,
                const float* cov,
                const unsigned char* maxSized,
                int x1,
                int x2,
                float* dst)
{
    for (int x = x1; x < x2; ++x) {
        float v = (bit > 2) ? 1.f : 0.f;
        if (bit == 0) {
            const float share = (cov[x] > 0.f) ? dst[x] / cov[x] : 0.f;
            v = std::min(1.f, std::max(0.f, share));
        } else if (bit == 1) {
            v = maxSized[x] ? 1.f : 0.f;
        }
        dst[x] = v;
    }
}

/**
 * @brief Slot 2 over the render window: the layers laid over each other, divided by their
 * coverage so that the slices' gaps where nearer objects stood do not darken what shows
 * through them, and unboosted.
 **/
Worker
finishWorker(const ZDefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        state->reserve(scratch);
        const ZDefocusState* s = state.get();
        const float* const coverage = state->coverage.get();
        const PassScratch* buffers = &scratch;
        const int x1 = std::clamp(s->window.x1 - scratch.rect.x1, 0, scratch.width);
        const int x2 = std::clamp(s->window.x2 - scratch.rect.x1, x1, scratch.width);
        const int y1 = s->window.y1 - scratch.rect.y1;
        const int y2 = s->window.y2 - scratch.rect.y1;
        const BokehHighlight highlight = s->highlight;
        const LensAberration* const lens = s->lens.get();

        return [s, coverage, buffers, x1, x2, y1, y2, highlight, lens](int y) {
            if ((y < y1) || (y >= y2)) {
                return;
            }
            const std::size_t row = (std::size_t)y * buffers->width;
            const std::size_t stride = (std::size_t)buffers->width * (std::size_t)buffers->height;
            for (int p = 0; p < buffers->nPlanes; ++p) {
                const int group = lens ? lens->groupOf(buffers->channelBits[p]) : 0;
                const float* const cov = coverage + (std::size_t)group * stride + row;
                float* const dst = buffers->plane(2, p) + row;
                if (s->defocusError) {
                    defocusErrorRow(buffers->channelBits[p], cov, &s->maxSized[s->cocIndex(*buffers, y)], x1, x2, dst);
                    continue;
                }
                for (int x = x1; x < x2; ++x) {
                    const float v = (cov[x] > 0.f) ? dst[x] / cov[x] : 0.f;
                    dst[x] = highlight.isActive() ? highlight.unboost(v) : v;
                }
            }
        };
    };
}

/**
 * @brief Into cell, the FFT gather with dense of band b's pixels of the render window that
 * lensBlendRow() reads cell (i, j)'s kernel of group for, moved as it moves them: the weights,
 * then each of the job's planes of group. Empty when cancelled.
 **/
void
fftGatherCell(const ZDefocusState& s,
              int k,
              const LensBand& b,
              int group,
              int i,
              int j,
              const BokehDenseKernel& dense,
              const PassScratch& scratch,
              const double* tables,
              BokehFftScratch* fft,
              const std::function<bool()>& cancelled,
              ZDefocusFftCell* cell)
{
    cell->clear();
    const LensAberration& lens = *s.sliceLens[(std::size_t)k];
    const LensBandRuns& band = s.bands[(std::size_t)s.sliceBand[(std::size_t)k]];
    const RectI area(std::clamp(s.window.x1 - scratch.rect.x1, 0, scratch.width),
                     std::clamp(std::max(b.y1, s.window.y1) - scratch.rect.y1, 0, scratch.height),
                     std::clamp(s.window.x2 - scratch.rect.x1, 0, scratch.width),
                     std::clamp(std::min(b.y2, s.window.y2) - scratch.rect.y1, 0, scratch.height));
    const RectI blend = lensBlendCellRect(lens, band, b, i, j, scratch.rect.x1, scratch.rect.y1, area);
    if ((blend.x1 >= blend.x2) || (blend.y1 >= blend.y2)) {
        return;
    }
    const RectI moved = bokehFftMovedRect(blend, dense.centre);
    int columns = 0;
    int rows = 0;
    int bw = 0;
    int bh = 0;
    bokehFftBlocks(moved.width(), moved.height(), dense.haloX, dense.haloY, &columns, &rows, &bw, &bh);
    std::vector<const double*> planes(1, tables + (std::size_t)scratch.nPlanes * ZDefocusState::tablePlaneSize(scratch));
    for (int p = 0; p < scratch.nPlanes; ++p) {
        if (lens.groupOf(scratch.channelBits[p]) == group) {
            planes.push_back(tables + (std::size_t)p * ZDefocusState::tablePlaneSize(scratch));
        }
    }
    const StatsClock::time_point started = StatsClock::now();
    BokehFftKernel kernel;
    kernel.prepare(dense, bw, bh, fft);
    const RectI rect(moved.x1, moved.y1, moved.x1 + columns * bw, moved.y1 + rows * bh);
    const std::size_t w = (std::size_t)rect.width();
    const std::size_t planeSize = w * (std::size_t)rect.height();
    std::vector<float> values(planeSize * planes.size());
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < columns; ++c) {
            // A large kernel's block takes milliseconds a plane.
            if (cancelled && cancelled()) {
                return;
            }
            const RectI out(rect.x1 + c * bw, rect.y1 + r * bh, rect.x1 + (c + 1) * bw, rect.y1 + (r + 1) * bh);
            for (std::size_t q = 0; q < planes.size(); ++q) {
                float* const dst = values.data() + q * planeSize + (std::size_t)(r * bh) * w + (std::size_t)(c * bw);
                kernel.convolvePrefix(planes[q], scratch.width, scratch.height, out, s.edgeMode, fft, dst, w);
            }
        }
    }
    cell->rect = rect;
    cell->values = std::move(values);
    s.fftPool->addCell(bw, bh, dense.haloX, dense.haloY, started);
} // fftGatherCell

/// The first step from n over the golden ratio up that is coprime with n, so that it walks each of n items once.
std::size_t
goldenStride(std::size_t n)
{
    if (n <= 2) {
        return 1;
    }
    std::size_t step = std::max<std::size_t>(1, (std::size_t)std::llround(0.6180339887498949 * (double)n));
    while (std::gcd(step, n) != 1) {
        ++step;
    }

    return step;
}

/// Slice k's kernels for band b, spread over the lines, replacing the band before.
Worker
lensBuildWorker(const ZDefocusStatePtr& state,
                int k,
                const LensBand& b,
                std::size_t bandIndex)
{
    return [state, k, b, bandIndex](const PassScratch& scratch) -> PassRowFn {
        ZDefocusState* s = state.get();
        const int nLines = scratch.height;
        const unsigned used = s->lens->groupsOf(scratch.channelBits.data(), scratch.nPlanes);
        const std::function<bool()> cancelled = passCancelled(scratch);
        const PassScratch* buffers = &scratch;
        const double* const tables = s->tables.get();

        LensBandRuns* const band = &s->bands[(std::size_t)s->sliceBand[k]];
        // Taken at this run of lines' first FFT cell and given back with the row function.
        std::shared_ptr<std::shared_ptr<BokehFftScratch>> fft = std::make_shared<std::shared_ptr<BokehFftScratch>>();
        const std::shared_ptr<ZDefocusStats::ChunkSpan> span = s->stats ? s->stats->chunkSpan((std::size_t)k, true) : std::shared_ptr<ZDefocusStats::ChunkSpan>();
        const std::size_t step = goldenStride(band->size(b));

        return [s, k, b, bandIndex, nLines, used, cancelled, band, buffers, tables, fft, span, step](int line) {
            ZDefocusStats* const stats = s->stats.get();
            ZDefocusStats::Slice* const sliceStats = (stats && ((std::size_t)k < stats->slices.size())) ? &stats->slices[(std::size_t)k] : nullptr;
            const StatsClock::time_point started = stats ? StatsClock::now() : StatsClock::time_point();
            // A slice's costly cells sit together, where its depths are, and handed out in order
            // they fill a few runs of lines, which keep the pass waiting on as many threads. Each
            // line's share of the items is taken a golden-ratio stride apart instead, so that any
            // run of lines draws its cells from all over the band.
            const std::size_t nItems = band->size(b);
            std::size_t first = 0;
            std::size_t end = 0;
            spreadItems(line, nLines, nItems, &first, &end);
            for (std::size_t q = first; q < end; ++q) {
                const std::size_t item = (std::size_t)(((unsigned long long)q * step) % nItems);
                // A line can hold many large traced kernels, each seconds long.
                if (cancelled && cancelled()) {
                    break;
                }
                int group = 0;
                int i = 0;
                int j = 0;
                band->item(b, item, &group, &i, &j);
                const bool skip = s->groupSharp[k][group] || !(used & (1u << group)) || !s->bandCells[bandIndex][item];
                if (s->gathersByFft(k, group)) {
                    band->runs[item] = BokehRunCache::Runs();
                    ZDefocusFftCell* const cell = &s->fftCells[item];
                    cell->clear();
                    const StatsClock::time_point kernelStarted = sliceStats ? StatsClock::now() : StatsClock::time_point();
                    const BokehRunCache::Dense dense = skip ? BokehRunCache::Dense() : s->dense(k, group, i, j, cancelled);
                    if (!dense) {
                        continue;
                    }
                    if (sliceStats) {
                        sliceStats->kernelNs.fetch_add(ZDefocusStats::nsSince(kernelStarted), std::memory_order_relaxed);
                        sliceStats->cells.fetch_add(1, std::memory_order_relaxed);
                    }
                    band->centres[item] = dense->centre;
                    if (!*fft) {
                        *fft = ZDefocusFftPool::take(s->fftPool);
                    }
                    const StatsClock::time_point fftStarted = sliceStats ? StatsClock::now() : StatsClock::time_point();
                    fftGatherCell(*s, k, b, group, i, j, *dense, *buffers, tables, fft->get(), cancelled, cell);
                    if (sliceStats) {
                        sliceStats->fftNs.fetch_add(ZDefocusStats::nsSince(fftStarted), std::memory_order_relaxed);
                    }
                    continue;
                }
                const StatsClock::time_point kernelStarted = sliceStats ? StatsClock::now() : StatsClock::time_point();
                const std::uint64_t roundedBefore = sliceStats ? BokehKernel::tracedRoundingNs() : 0;
                band->runs[item] = skip ? BokehRunCache::Runs() : s->kernel(k, group, i, j, cancelled);
                if (sliceStats && band->runs[item]) {
                    sliceStats->kernelNs.fetch_add(ZDefocusStats::nsSince(kernelStarted), std::memory_order_relaxed);
                    sliceStats->roundNs.fetch_add(BokehKernel::tracedRoundingNs() - roundedBefore, std::memory_order_relaxed);
                    sliceStats->cells.fetch_add(1, std::memory_order_relaxed);
                }
                if (stats && band->runs[item]) {
                    stats->addKernel((std::size_t)k, band->runs[item]->size());
                }
                if ((band->margin > 0) && band->runs[item]) {
                    int capX = 0;
                    int capY = 0;
                    s->caps(k, group, &capX, &capY);
                    band->centres[item] = lensCellCentre(*band->runs[item], capX, capY);
                }
            }
            if (stats) {
                ZDefocusStats::addTime(&stats->buildNs, started);
            }
            if (sliceStats) {
                ZDefocusStats::addTime(&sliceStats->buildNs, started);
            }
        };
    };
}

/**
 * @brief compositeWorker() over band b's rows of the render window with lens aberrations: each
 * channel group gathers with its own kernel, cell by cell, and adds to its own coverage of the
 * occlusion group, which it lays over its own coverage.
 **/
Worker
lensCompositeWorker(const ZDefocusStatePtr& state,
                    int k,
                    const LensBand& b)
{
    return [state, k, b](const PassScratch& scratch) -> PassRowFn {
        state->reserve(scratch);
        const ZDefocusState* s = state.get();
        const double* const tables = s->tables.get();
        float* const coverage = state->coverage.get();
        float* const group = state->group.get();
        const bool opens = state->opensGroup[k];
        const bool closes = state->closesGroup[k];
        const std::size_t planeSize = ZDefocusState::tablePlaneSize(scratch);
        const PassScratch* buffers = &scratch;
        const int x1 = std::clamp(s->window.x1 - scratch.rect.x1, 0, scratch.width);
        const int x2 = std::clamp(s->window.x2 - scratch.rect.x1, x1, scratch.width);
        const int y1 = std::clamp(std::max(b.y1, s->window.y1) - scratch.rect.y1, 0, scratch.height);
        const int y2 = std::clamp(std::min(b.y2, s->window.y2) - scratch.rect.y1, y1, scratch.height);
        const int groups = s->lens->groupCount();
        // Only the groups of this job's planes: finishWorker() divides by no other's coverage.
        const unsigned used = s->lens->groupsOf(scratch.channelBits.data(), scratch.nPlanes);
        const std::size_t n = (std::size_t)std::max(1, x2 - x1);
        std::shared_ptr<std::vector<double>> acc = std::make_shared<std::vector<double>>(n);
        std::shared_ptr<std::vector<float>> rows = std::make_shared<std::vector<float>>((std::size_t)(groups + 1) * n + (std::size_t)scratch.width);
        const LensBandRuns* const band = &s->bands[(std::size_t)s->sliceBand[k]];
        std::shared_ptr<LensBlendScratch> blend = (band->margin > 0) ? std::make_shared<LensBlendScratch>(n) : std::shared_ptr<LensBlendScratch>();
        const std::function<bool()> cancelled = passCancelled(scratch);
        // Each plane's slot in its group's FFT cells, after the weights'.
        std::shared_ptr<std::vector<int>> fftSlot = std::make_shared<std::vector<int>>((std::size_t)scratch.nPlanes, 0);
        {
            int ranks[4] = { 1, 1, 1, 1 };
            for (int p = 0; p < scratch.nPlanes; ++p) {
                (*fftSlot)[(std::size_t)p] = ranks[s->sliceLens[k]->groupOf(scratch.channelBits[p])]++;
            }
        }

        const std::shared_ptr<ZDefocusStats::ChunkSpan> span = s->stats ? s->stats->chunkSpan((std::size_t)k, false) : std::shared_ptr<ZDefocusStats::ChunkSpan>();

        return [s, k, b, tables, coverage, group, opens, closes, planeSize, buffers, x1, x2, y1, y2, groups, used, n, acc, rows, blend, band, cancelled, fftSlot, span](int line) {
            if (x1 == x2) {
                return;
            }
            ZDefocusStats* const stats = s->stats.get();
            const StatsClock::time_point started = stats ? StatsClock::now() : StatsClock::time_point();
            const int width = buffers->width;
            const int height = buffers->height;
            const int nPlanes = buffers->nPlanes;
            const LensAberration& lens = *s->sliceLens[k];
            const std::vector<unsigned char>& sharp = s->groupSharp[k];
            const std::size_t stride = (std::size_t)width * (std::size_t)height;
            const int rx1 = buffers->rect.x1;
            float* const c = rows->data() + (std::size_t)groups * n;
            float* const w = c + n;
            const int m = x2 - x1;
            // Each channel group's coverage of the occlusion group, which its colour is laid with;
            // a lens has at most four groups.
            const float* groupAlpha[4] = {};
            // Into out, slot's FFT gather of group's kernel of cell (ci, cj) of row yy, each pixel moved as lensBlendRow() moves it.
            const auto fftRow = [s, b, band](int g, int slot, int ci, int cj, int yy, int xa, int xb, const int* moveX, float* out) {
                const ZDefocusFftCell& cell = s->fftCells[band->index(b, g, ci, cj)];
                for (int x = xa; x < xb; ++x) {
                    out[x - xa] = cell.at(slot, x - moveX[x - xa], yy);
                }
            };
            std::size_t first = 0;
            std::size_t end = 0;
            spreadItems(line, height, (std::size_t)(y2 - y1), &first, &end);
            for (std::size_t item = first; item < end; ++item) {
                // A traced row gathers thousands of runs per pixel, too long to wait for the pass's
                // check every few lines.
                if (cancelled && cancelled()) {
                    break;
                }
                const int y = y1 + (int)item;
                const int j = lens.rowOf(buffers->rect.y1 + y);
                const std::size_t row = (std::size_t)y * width;
                // Each group's coverage of the slice, gathered from its weights.
                s->weightRow(*buffers, k, y, w);
                for (int g = 0; g < groups; ++g) {
                    if (!(used & (1u << g))) {
                        continue;
                    }
                    float* const a = rows->data() + (std::size_t)g * n;
                    if (sharp[g]) {
                        std::copy(w + x1, w + x2, a);
                        continue;
                    }
                    gatherNeeded(s->needed[(std::size_t)g], y, x1, x2, a, [&](int xa, int xb) {
                        if (s->gathersByFft(k, g)) {
                            const LensBlendGather gather = [&](int ci, int cj, int dy, int ga, int gb, const int* moveX, float* out) {
                                fftRow(g, 0, ci, cj, y - dy, ga, gb, moveX, out);
                            };
                            lensBlendRow(lens, *band, b, g, rx1, buffers->rect.y1, y, xa, xb, blend.get(), gather, a + (xa - x1));

                            return;
                        }
                        if (blend) {
                            lensBlendGatherRow(lens, *band, b, g, tables + (std::size_t)nPlanes * planeSize, width, height, rx1, buffers->rect.y1, y, xa, xb, s->edgeMode, blend.get(), a + (xa - x1));

                            return;
                        }
                        lens.forEachSegment(rx1 + xa, rx1 + xb, [&](int sa, int sb, int i) {
                            bokehGatherRow(tables + (std::size_t)nPlanes * planeSize, width, height, band->at(b, g, i, j), y, sa - rx1, sb - rx1, s->edgeMode, acc->data(), a + (sa - rx1 - x1));
                        });
                    });
                }
                for (int g = 0; g < groups; ++g) {
                    if (used & (1u << g)) {
                        groupAlpha[g] = addToGroup(rows->data() + (std::size_t)g * n, group + ((std::size_t)nPlanes + (std::size_t)g) * stride + row + x1, opens, closes, m);
                    }
                }
                for (int p = 0; p < nPlanes; ++p) {
                    const int g = lens.groupOf(buffers->channelBits[p]);
                    const float* const a = rows->data() + (std::size_t)g * n;
                    if (sharp[g] && !s->plain(k)) {
                        s->layerRow(*buffers, k, y, p, x1, x2, c);
                    } else if (sharp[g]) {
                        const float* const src = buffers->plane(1, p) + row + x1;
                        for (int x = 0; x < x2 - x1; ++x) {
                            c[x] = (a[x] > 0.f && std::isfinite(src[x])) ? a[x] * src[x] : 0.f;
                        }
                    } else {
                        gatherNeeded(s->needed[(std::size_t)g], y, x1, x2, c, [&](int xa, int xb) {
                            if (s->gathersByFft(k, g)) {
                                const int slot = (*fftSlot)[(std::size_t)p];
                                const LensBlendGather gather = [&](int ci, int cj, int dy, int ga, int gb, const int* moveX, float* out) {
                                    fftRow(g, slot, ci, cj, y - dy, ga, gb, moveX, out);
                                };
                                lensBlendRow(lens, *band, b, g, rx1, buffers->rect.y1, y, xa, xb, blend.get(), gather, c + (xa - x1));

                                return;
                            }
                            if (blend) {
                                lensBlendGatherRow(lens, *band, b, g, tables + (std::size_t)p * planeSize, width, height, rx1, buffers->rect.y1, y, xa, xb, s->edgeMode, blend.get(), c + (xa - x1));

                                return;
                            }
                            lens.forEachSegment(rx1 + xa, rx1 + xb, [&](int sa, int sb, int i) {
                                bokehGatherRow(tables + (std::size_t)p * planeSize, width, height, band->at(b, g, i, j), y, sa - rx1, sb - rx1, s->edgeMode, acc->data(), c + (sa - rx1 - x1));
                            });
                        });
                    }
                    const float* const groupColour = addToGroup(c, group + (std::size_t)p * stride + row + x1, opens, closes, m);
                    if (closes) {
                        layGroup(groupColour, groupAlpha[g], buffers->plane(2, p) + row + x1, m);
                    }
                }
                if (!closes) {
                    continue;
                }
                for (int g = 0; g < groups; ++g) {
                    if (used & (1u << g)) {
                        layGroup(groupAlpha[g], groupAlpha[g], coverage + (std::size_t)g * stride + row + x1, m);
                    }
                }
            }
            if (stats) {
                ZDefocusStats::addTime(&stats->gatherNs, started);
            }
            if (span) {
                ZDefocusStats::addTime(&stats->slices[(std::size_t)k].gatherNs, started);
            }
        };
    };
}

/**
 * @brief Slot 1, every pixel: the source halved and its colour channels' halves lit by the
 * pixel's class, red in front of the focus, green in it and blue behind it. Other channels, and
 * the alpha, keep the source.
 **/
Worker
focalPlaneWorker(const ZDefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        const ZDefocusState* s = state.get();
        const PassScratch* buffers = &scratch;

        return [s, buffers](int y) {
            const int width = buffers->width;
            const std::size_t row = (std::size_t)y * width;
            const std::size_t base = s->cocIndex(*buffers, y);
            for (int p = 0; p < buffers->nPlanes; ++p) {
                const int bit = buffers->channelBits[p];
                const float* const src = buffers->plane(0, p) + row;
                float* const dst = buffers->plane(1, p) + row;
                if (bit > 2) {
                    std::copy(src, src + width, dst);
                    continue;
                }
                for (int x = 0; x < width; ++x) {
                    const float lit = (s->slice[base + x] == bit) ? 1.f : 0.f;
                    dst[x] = 0.5f * src[x] + 0.5f * lit;
                }
            }
        };
    };
}

/**
 * @brief Slot 1, every pixel: the Blur Radius or Slices output's colour, or the Defocus Error
 * output's where nothing gathers, in the colour channels; 1 in the alpha or a lone channel.
 **/
Worker
debugWorker(const ZDefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        const ZDefocusState* s = state.get();
        const PassScratch* buffers = &scratch;

        return [s, buffers](int y) {
            const int width = buffers->width;
            const std::size_t row = (std::size_t)y * width;
            const std::size_t base = s->cocIndex(*buffers, y);
            for (int p = 0; p < buffers->nPlanes; ++p) {
                const int bit = buffers->channelBits[p];
                float* const dst = buffers->plane(1, p) + row;
                if (bit > 2) {
                    std::fill(dst, dst + width, 1.f);
                    continue;
                }
                for (int x = 0; x < width; ++x) {
                    dst[x] = s->rgb[3 * (base + x) + bit];
                }
            }
        };
    };
}

/**
 * @brief Slot 1, every pixel: the share of it the edge split places at the front end of its depth
 * edge in the colour channels, 0 where it splits nothing, and 1 in the alpha or a lone channel.
 * Under Unmix that is the front weight of each candidate's split of slot 0's planes, as the
 * Result output splits them; under Snap, 1 on an edge pixel snapped to the front end.
 **/
Worker
edgeSplitWorker(const ZDefocusStatePtr& state,
                ZDefocusEdgeSplitMode mode)
{
    return [state, mode](const PassScratch& scratch) -> PassRowFn {
        const ZDefocusState* s = state.get();
        const PassScratch* buffers = &scratch;
        std::shared_ptr<std::vector<const float*>> planes = std::make_shared<std::vector<const float*>>();
        for (int p = 0; p < scratch.nPlanes; ++p) {
            planes->push_back(scratch.plane(0, p));
        }

        return [s, buffers, planes, mode](int y) {
            const int width = buffers->width;
            const std::size_t row = (std::size_t)y * width;
            const std::size_t base = s->cocIndex(*buffers, y);
            const int cocWidth = s->cocRect.width();
            const int cocHeight = s->cocRect.height();
            const int cx = buffers->rect.x1 - s->cocRect.x1;
            const int cy = buffers->rect.y1 + y - s->cocRect.y1;
            std::vector<float> front((std::size_t)width, 0.f);
            for (int x = 0; x < width; ++x) {
                if ((mode == ZDefocusEdgeSplitMode::Unmix) && !s->candidateOf.empty()) {
                    const int32_t c = s->candidateOf[base + x];
                    if (c >= 0) {
                        const ZDefocusEdgeUnmix split = ZDefocusEdgeSplit::unmix(s->splitPixels[c].edge, planes->data(), buffers->nPlanes, width, buffers->height, x, y);
                        front[x] = split.whole ? 0.f : split.frontWeight;
                    }
                } else if ((mode == ZDefocusEdgeSplitMode::Snap) && !s->cocs.empty()) {
                    float lo = 0.f;
                    float hi = 0.f;
                    ZDefocusEdgeSplit::range(s->cocs.data(), cocWidth, cocHeight, cx + x, cy, &lo, &hi);
                    const float own = s->cocs[base + x];
                    const bool nearer = (double)own - (double)lo <= (double)hi - (double)own;
                    front[x] = (ZDefocusEdgeSplit::isEdge(lo, hi) && nearer) ? 1.f : 0.f;
                }
            }
            for (int p = 0; p < buffers->nPlanes; ++p) {
                float* const dst = buffers->plane(1, p) + row;
                if (buffers->channelBits[p] > 2) {
                    std::fill(dst, dst + width, 1.f);
                } else {
                    std::copy(front.begin(), front.end(), dst);
                }
            }
        };
    };
}

/// How far, in pixels, the edge split of a pixel reads around it.
int
edgeSplitMargin(ZDefocusEdgeSplitMode mode)
{
    if (mode == ZDefocusEdgeSplitMode::Unmix) {
        return ZDefocusEdgeSplit::kMargin;
    }
    if (mode == ZDefocusEdgeSplitMode::Snap) {
        return ZDefocusEdgeSplit::kSnapMargin;
    }

    return 0;
}

/// The passes of an output other than Result, with no work when state is null.
PassList
perPixelPasses(const ZDefocusParams& params,
               const ZDefocusStatePtr& state)
{
    PassList list;

    list.scratchSlots = 2;
    list.resultSlot = 1;
    const int margin = (params.output == ZDefocusOutput::EdgeSplit) ? edgeSplitMargin(params.edgeSplit) : 0;
    if (margin > 0) {
        Pass extent = Pass::gather(margin, margin, false, Worker());
        extent.slot = 1;
        list.passes.push_back(extent);
    }
    Worker worker;
    if (state) {
        if (params.output == ZDefocusOutput::FocalPlane) {
            worker = focalPlaneWorker(state);
        } else if (params.output == ZDefocusOutput::EdgeSplit) {
            worker = edgeSplitWorker(state, params.edgeSplit);
        } else {
            worker = debugWorker(state);
        }
    }
    Pass pass = Pass::point(false, worker);
    pass.slot = 1;
    list.passes.push_back(pass);

    return list;
}

/**
 * @brief Slice k's composite with lens aberrations, a band of cells at a time so that only the
 * band's kernels are held: each band's kernels built, then gathered.
 **/
void
appendLensComposite(const ZDefocusStatePtr& state,
                    int k,
                    PassList* list)
{
    const std::vector<LensBand> bands = state->sliceLens[k]->bands(state->window, kMinBandRows);
    LensBandRuns& held = state->bands[(std::size_t)state->sliceBand[k]];
    if (held.runs.empty()) {
        held.reserve(bands);
    }
    if ((std::size_t)k < state->fftGroup.size()) {
        for (unsigned char fft : state->fftGroup[(std::size_t)k]) {
            if (fft && (state->fftCells.size() < held.runs.size())) {
                state->fftCells.resize(held.runs.size());
            }
        }
    }
    for (std::size_t bi = 0; bi < bands.size(); ++bi) {
        const LensBand& b = bands[bi];
        Pass build = Pass::point(false, lensBuildWorker(state, k, b, bi));
        build.slot = 2;
        list->passes.push_back(build);

        Pass composite = Pass::point(false, lensCompositeWorker(state, k, b));
        composite.slot = 2;
        composite.tapsPerSample = state->lensTaps;
        list->passes.push_back(composite);
    }
}

/**
 * @brief Every split candidate's split from slot 0, unboosted, and its front and back samples'
 * colours, boosted per unit of their weights so that the layers composite them as any other pixel.
 **/
Worker
unmixWorker(const ZDefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        state->reserveSplits(scratch.nPlanes);
        ZDefocusState* s = state.get();
        const PassScratch* buffers = &scratch;
        std::shared_ptr<std::vector<const float*>> planes = std::make_shared<std::vector<const float*>>();
        for (int p = 0; p < scratch.nPlanes; ++p) {
            planes->push_back(scratch.plane(0, p));
        }
        std::shared_ptr<std::vector<float>> front = std::make_shared<std::vector<float>>((std::size_t)std::max(1, scratch.nPlanes));

        return [s, buffers, planes, front](int y) {
            const int width = buffers->width;
            const int height = buffers->height;
            const int nPlanes = buffers->nPlanes;
            const std::size_t base = s->cocIndex(*buffers, y);
            const BokehHighlight& highlight = s->highlight;
            for (int x = 0; x < width; ++x) {
                const int32_t c = s->candidateOf[base + x];
                if (c < 0) {
                    continue;
                }
                const ZDefocusEdgeCandidate& edge = s->splitPixels[c].edge;
                const ZDefocusEdgeUnmix split = ZDefocusEdgeSplit::unmix(edge, planes->data(), nPlanes, width, height, x, y);
                s->splits[c] = split;
                if (split.whole) {
                    continue;
                }
                ZDefocusEdgeSplit::frontColour(edge, split, planes->data(), nPlanes, width, height, x, y, front->data());
                float* const colours = &s->splitColours[(std::size_t)c * 2 * (std::size_t)nPlanes];
                for (int p = 0; p < nPlanes; ++p) {
                    const float own = (*planes)[p][(std::size_t)y * width + x];
                    const float f = (split.frontWeight > 0.f) ? (*front)[p] / split.frontWeight : 0.f;
                    const float b = (split.backWeight > 0.f) ? (own - (*front)[p]) / split.backWeight : 0.f;
                    colours[p] = highlight.isActive() ? highlight.boost(f) : f;
                    colours[nPlanes + p] = highlight.isActive() ? highlight.boost(b) : b;
                }
            }
        };
    };
}

/// The coverage of the occlusion group slice opener opens and of what is nearer, every pixel.
Worker
fillHoleWorker(const ZDefocusStatePtr& state,
               int opener)
{
    return [state, opener](const PassScratch& scratch) -> PassRowFn {
        state->reserveFill(scratch);
        const ZDefocusState* s = state.get();
        float* const hole = state->fillHole.data();
        float* const weight = state->fillWeight.data();
        float* const reach = state->fillReach.data();
        float* const seedHole = state->fillSeedHole.data();
        float* const seedWeight = state->fillSeedWeight.data();
        float* const radius = state->fillRadius.data();
        const int nearest = s->groupNearest[opener];
        int* const first = state->fillFirst.data();
        int* const last = state->fillLast.data();
        const PassScratch* buffers = &scratch;

        return [s, opener, hole, weight, reach, seedHole, seedWeight, radius, nearest, first, last, buffers](int y) {
            const std::size_t base = s->cocIndex(*buffers, y);
            const std::size_t row = (std::size_t)y * (std::size_t)buffers->width;
            first[y] = -1;
            last[y] = -1;
            for (int x = 0; x < buffers->width; ++x) {
                const std::size_t i = row + (std::size_t)x;
                s->groupCoverage(base + x, nearest, opener, hole + i, weight + i, reach + i, seedHole + i, seedWeight + i, radius + i);
                if (ZDefocusFill::isHole(hole[i], weight[i])) {
                    first[y] = (first[y] < 0) ? x : first[y];
                    last[y] = x;
                }
            }
        };
    };
}

/// fillBox from the rows' holes, on line 0 alone.
Worker
fillBoxWorker(const ZDefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        state->reserveFill(scratch);
        ZDefocusState* s = state.get();
        const PassScratch* buffers = &scratch;

        return [s, buffers](int y) {
            if (y != 0) {
                return;
            }
            int box[4] = { 0, 0, 0, 0 };
            bool any = false;
            for (int row = 0; row < buffers->height; ++row) {
                const int first = s->fillFirst[(std::size_t)row];
                if (first < 0) {
                    continue;
                }
                box[0] = any ? std::min(box[0], first) : first;
                box[2] = any ? std::max(box[2], s->fillLast[(std::size_t)row] + 1) : s->fillLast[(std::size_t)row] + 1;
                box[1] = any ? box[1] : row;
                box[3] = row + 1;
                any = true;
            }
            std::copy(box, box + 4, s->fillBox);
        };
    };
}

/**
 * @brief The fill's seeds, every pixel, into the first flood buffer: from the pixels' own depths,
 * so that an edge split moving a pixel nearer does not push the seeds back from the edge.
 **/
Worker
fillSeedWorker(const ZDefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        state->reserveFill(scratch);
        const ZDefocusState* s = state.get();
        const float* const hole = state->fillSeedHole.data();
        const float* const weight = state->fillSeedWeight.data();
        int32_t* const seeds = state->flood[0].data();
        const int margin = ZDefocusFill::floodReach(state->floodSteps);
        const PassScratch* buffers = &scratch;

        return [s, hole, weight, seeds, margin, buffers](int y) {
            int x1 = 0;
            int x2 = 0;
            if (s->fillSpan(*buffers, y, margin, &x1, &x2)) {
                ZDefocusFill::seedRow(hole, weight, buffers->width, buffers->height, y, x1, x2, seeds);
            }
        };
    };
}

/// Jump-flood step i, from flood buffer i % 2 into the other.
Worker
fillFloodWorker(const ZDefocusStatePtr& state,
                int i)
{
    return [state, i](const PassScratch& scratch) -> PassRowFn {
        state->reserveFill(scratch);
        const ZDefocusState* s = state.get();
        const int32_t* const from = state->flood[i % 2].data();
        int32_t* const to = state->flood[(i + 1) % 2].data();
        const int step = state->floodSteps[i];
        // What the later steps read of this one's result: a step reads step pixels from those it writes.
        const int margin = ZDefocusFill::floodReach(std::vector<int>(state->floodSteps.begin() + i + 1, state->floodSteps.end()));
        const PassScratch* buffers = &scratch;

        return [s, from, to, step, margin, buffers](int y) {
            int x1 = 0;
            int x2 = 0;
            if (s->fillSpan(*buffers, y, margin, &x1, &x2)) {
                ZDefocusFill::floodRow(from, buffers->width, buffers->height, y, step, x1, x2, to);
            }
        };
    };
}

/// Each pixel's fill for the occlusion group slice opener opens, which its slices then add.
Worker
fillWorker(const ZDefocusStatePtr& state,
           int opener)
{
    return [state, opener](const PassScratch& scratch) -> PassRowFn {
        state->reserveFill(scratch);
        {
            const std::lock_guard<std::mutex> lock(state->mutex);
            state->fillOpener = opener;
        }
        const float* const hole = state->fillHole.data();
        const float* const weight = state->fillWeight.data();
        const float* const reach = state->fillReach.data();
        const float* const radius = state->fillRadius.data();
        const int32_t* const nearest = state->flood[state->floodSteps.size() % 2].data();
        int32_t* const seed = state->fillSeed.data();
        float* const scale = state->fillScale.data();
        const ZDefocusState* s = state.get();
        const PassScratch* buffers = &scratch;

        return [s, hole, weight, reach, radius, nearest, seed, scale, buffers](int y) {
            const int width = buffers->width;
            const std::size_t row = (std::size_t)y * (std::size_t)width;
            int x1 = 0;
            int x2 = 0;
            if (!s->fillSpan(*buffers, y, 0, &x1, &x2)) {
                x1 = x2 = width;
            }
            // Past the holes fillRow() fills nothing.
            std::fill(seed + row, seed + row + x1, -1);
            std::fill(scale + row, scale + row + x1, 0.f);
            std::fill(seed + row + x2, seed + row + width, -1);
            std::fill(scale + row + x2, scale + row + width, 0.f);
            ZDefocusFill::fillRow(hole, weight, reach, radius, nearest, width, y, x1, x2, seed, scale);
        };
    };
}

/// The fill passes of the occlusion group slice opener opens, run before its first slice's.
void
appendFill(const ZDefocusStatePtr& state,
           int opener,
           PassList* list)
{
    Pass holes = Pass::point(false, fillHoleWorker(state, opener));
    holes.slot = 2;
    list->passes.push_back(holes);

    Pass box = Pass::point(false, fillBoxWorker(state));
    box.slot = 2;
    list->passes.push_back(box);

    Pass seeds = Pass::point(false, fillSeedWorker(state));
    seeds.slot = 2;
    list->passes.push_back(seeds);

    for (int i = 0; i < (int)state->floodSteps.size(); ++i) {
        Pass flood = Pass::point(false, fillFloodWorker(state, i));
        flood.slot = 2;
        flood.tapsPerSample = 9;
        list->passes.push_back(flood);
    }

    Pass fill = Pass::point(false, fillWorker(state, opener));
    fill.slot = 2;
    list->passes.push_back(fill);
}

/**
 * @brief The passes of a Result render, with no work when state is null. The first carries the
 * whole halo, so that the region actions see it once whatever the slices. Under
 * ZDefocusState::occupancyOnly, only those up to each slice's occupancy.
 **/
PassList
resultPasses(int haloX,
             int haloY,
             std::size_t taps,
             const ZDefocusStatePtr& state,
             const std::vector<unsigned char>& used)
{
    PassList list;

    list.scratchSlots = 3;
    list.resultSlot = 2;

    Pass extent = Pass::gather(haloX, haloY, false, Worker());
    extent.slot = 2;
    extent.tapsPerSample = taps;
    list.passes.push_back(extent);
    if (!state) {
        return list;
    }

    Pass boost = Pass::point(true, boostWorker(state));
    boost.slot = 1;
    list.passes.push_back(boost);

    if (!state->splitPixels.empty()) {
        Pass unmix = Pass::point(false, unmixWorker(state));
        unmix.slot = 1;
        unmix.tapsPerSample = 50;
        list.passes.push_back(unmix);
    }

    Pass clear = Pass::point(false, clearWorker(state));
    clear.slot = 2;
    list.passes.push_back(clear);

    const int nearestUsed = (int)(std::find_if(used.begin(), used.end(), [](unsigned char u) { return u != 0; }) - used.begin());
    // Back to front, each slice laid over the farther ones.
    for (int k = (int)state->layers.size() - 1; k >= 0; --k) {
        if (!used[k]) {
            continue;
        }
        if (state->fillBehind && state->opensGroup[k] && (state->groupNearest[k] > nearestUsed)) {
            appendFill(state, k, &list);
        }
        const ZDefocusLayer& layer = state->layers[k];
        if (!layer.sharp) {
            Pass prefix = Pass::point(false, prefixWorker(state, k));
            prefix.slot = 2;
            list.passes.push_back(prefix);

            Pass occupancy = Pass::point(false, occupancyWorker(state, k));
            occupancy.slot = 2;
            list.passes.push_back(occupancy);
        }
        if (state->occupancyOnly) {
            continue;
        }
        if (state->lens) {
            appendLensComposite(state, k, &list);
            continue;
        }
        Pass composite = Pass::point(false, compositeWorker(state, k));
        composite.slot = 2;
        // Two table reads per run, for the weights and for each plane.
        composite.tapsPerSample = std::max<std::size_t>(1, 2 * layer.runs.size());
        list.passes.push_back(composite);
    }

    if (!state->occupancyOnly) {
        Pass finish = Pass::point(false, finishWorker(state));
        finish.slot = 2;
        list.passes.push_back(finish);
    }

    return list;
}

using SlicePlacer = std::function<void(double, uint16_t*, float*, std::vector<unsigned char>*)>;

/**
 * @brief The edge split of cocs, width x height circles of confusion over state's cocRect: each
 * pixel placed by place at its own, or under Snap at the nearer end of its depth edge, marking
 * the slices it falls in used; under Unmix, the candidates' front and back placements too. False
 * when the render was cancelled.
 **/
bool
splitEdges(ZDefocusEdgeSplitMode mode,
           const std::vector<float>& cocs,
           int width,
           int height,
           int nThreads,
           RenderCancellation& cancel,
           const SlicePlacer& place,
           ZDefocusState* state,
           std::vector<unsigned char>* used)
{
    const std::size_t nPixels = (std::size_t)width * (std::size_t)height;
    std::vector<unsigned char> edge(nPixels, 0);
    std::mutex usedMutex;
    const auto merge = [&usedMutex, used](const std::vector<unsigned char>& chunkUsed) {
        const std::lock_guard<std::mutex> lock(usedMutex);
        for (std::size_t k = 0; k < used->size(); ++k) {
            (*used)[k] = (*used)[k] || chunkUsed[k];
        }
    };
    const int checkRows = 16;

    PassExec::forEachLineChunk(height, (std::size_t)width * 9, nThreads, cancel, [&](int first, int end) {
        std::vector<unsigned char> chunkUsed(used->size(), 0);
        for (int y = first; y < end; ++y) {
            if ((((y - first) % checkRows) == 0) && cancel.check()) {
                return;
            }
            for (int x = 0; x < width; ++x) {
                const std::size_t i = (std::size_t)y * (std::size_t)width + (std::size_t)x;
                float lo = 0.f;
                float hi = 0.f;
                ZDefocusEdgeSplit::range(cocs.data(), width, height, x, y, &lo, &hi);
                edge[i] = ZDefocusEdgeSplit::isEdge(lo, hi) ? 1 : 0;
                const float coc = (mode == ZDefocusEdgeSplitMode::Snap) ? ZDefocusEdgeSplit::snapped(cocs[i], lo, hi) : cocs[i];
                place(coc, &state->slice[i], &state->frac[i], &chunkUsed);
            }
        }
        merge(chunkUsed);
    });
    if (cancel.check()) {
        return false;
    }
    if (mode != ZDefocusEdgeSplitMode::Unmix) {
        return true;
    }

    std::vector<std::vector<ZDefocusState::SplitPixel>> rows((std::size_t)height);
    PassExec::forEachLineChunk(height, (std::size_t)width * 25, nThreads, cancel, [&](int first, int end) {
        std::vector<unsigned char> chunkUsed(used->size(), 0);
        for (int y = first; y < end; ++y) {
            if ((((y - first) % checkRows) == 0) && cancel.check()) {
                return;
            }
            for (int x = 0; x < width; ++x) {
                if (!edge[(std::size_t)y * (std::size_t)width + (std::size_t)x]) {
                    continue;
                }
                float lo = 0.f;
                float hi = 0.f;
                ZDefocusEdgeSplit::range(cocs.data(), width, height, x, y, &lo, &hi);
                ZDefocusState::SplitPixel pixel;
                if (!ZDefocusEdgeSplit::candidate(cocs.data(), edge.data(), width, height, x, y, lo, hi, &pixel.edge)) {
                    continue;
                }
                place(lo, &pixel.frontSlice, &pixel.frontFrac, &chunkUsed);
                place(hi, &pixel.backSlice, &pixel.backFrac, &chunkUsed);
                pixel.x = x;
                rows[y].push_back(pixel);
            }
        }
        merge(chunkUsed);
    });
    if (cancel.check()) {
        return false;
    }
    std::size_t count = 0;
    for (const std::vector<ZDefocusState::SplitPixel>& row : rows) {
        count += row.size();
    }
    if (count == 0) {
        return true;
    }
    state->candidateOf.assign(nPixels, -1);
    state->splitPixels.reserve(count);
    for (int y = 0; y < height; ++y) {
        for (const ZDefocusState::SplitPixel& pixel : rows[y]) {
            state->candidateOf[(std::size_t)y * (std::size_t)width + (std::size_t)pixel.x] = (int32_t)state->splitPixels.size();
            state->splitPixels.push_back(pixel);
        }
    }

    return true;
}

/// How far, in pixels, the fill looks for a seed: past both the nearer content's blur and the group's own.
double
fillReach(const ZDefocusParams& params,
          const PassContext& context,
          const std::vector<ZDefocusSlice>& sliceList,
          const LensTrace::LensTable* table)
{
    double largest = 0.;

    for (const ZDefocusSlice& slice : sliceList) {
        largest = std::max(largest, std::max(slice.radiusX, slice.radiusY));
    }
    if (params.traced.enabled) {
        // A traced kernel's tails and the lens's channel scales carry the blur past the thin-lens radius.
        int haloX = 0;
        int haloY = 0;
        ZDefocus::halo(params, context, sliceList, table, &haloX, &haloY);
        largest = std::max(largest, (double)std::max(haloX, haloY));
    }

    return 2. * largest + ZDefocusFill::kSlackPixels;
}

/**
 * @brief How far past the defocus's halo the passes read so that the edge split and the fill of
 * every pixel they composite are those of a render of the whole image.
 **/
int
edgeMargin(const ZDefocusParams& params,
           const PassContext& context,
           const std::vector<ZDefocusSlice>& sliceList,
           const LensTrace::LensTable* table)
{
    int margin = edgeSplitMargin(params.edgeSplit);

    if (params.fillBehind) {
        // The seeds read the holes of the 3x3 around them.
        margin += ZDefocusFill::floodReach(ZDefocusFill::floodSteps(fillReach(params, context, sliceList, table))) + 1;
    }

    return margin;
}

/// Each used slice's occlusion group and signed radius, the groups' nearest slices, and the fill's flood.
void
setUpFill(const ZDefocusParams& params,
          const PassContext& context,
          const std::vector<ZDefocusSlice>& sliceList,
          const LensTrace::LensTable* table,
          const std::vector<unsigned char>& used,
          ZDefocusState* state)
{
    const int n = (int)sliceList.size();

    state->fillBehind = true;
    state->sliceSigned.assign((std::size_t)n, 0.f);
    for (int k = 0; k < n; ++k) {
        state->sliceSigned[k] = (float)std::copysign(std::max(sliceList[k].radiusX, sliceList[k].radiusY), sliceList[k].coc);
    }
    state->groupOpener.assign((std::size_t)n, -1);
    state->groupNearest.assign((std::size_t)n, -1);
    int opener = -1;
    for (int k = n - 1; k >= 0; --k) {
        if (!used[k]) {
            continue;
        }
        if (state->opensGroup[k]) {
            opener = k;
        }
        state->groupOpener[k] = opener;
        state->groupNearest[opener] = k;
    }
    state->floodSteps = ZDefocusFill::floodSteps(fillReach(params, context, sliceList, table));
}

double
clampedKnob(double value,
            double lo,
            double hi,
            double fallback)
{
    return std::isfinite(value) ? std::min(hi, std::max(lo, value)) : fallback;
}

#ifdef NATRON_HAVE_GPU
// Mirror the constants of Kernels/zdefocus.slang.
const uint32_t kGpuBlock = 256;
const uint32_t kGpuBoost = 1;
const uint32_t kGpuSharp = 2;
const uint32_t kGpuInverseDistance = 8;
const uint32_t kGpuHasDepth = 16;
const uint32_t kGpuLens = 32;
const uint32_t kGpuEdgeBlack = 64;
const uint32_t kGpuSlicesOutput = 128;
const uint32_t kGpuBlend = 256;
const uint32_t kGpuDepthAdjust = 512;
const uint32_t kGpuSnap = 1024;
const uint32_t kGpuUnmix = 2048;
const uint32_t kGpuFill = 4096;
const uint32_t kGpuEdgeSplitOutput = 8192;
const uint32_t kGpuDefocusErrorOutput = 16384;
const uint32_t kGpuSkipTiles = 32768;
// Bits 16 to 23 of the flags hold the depth image's component count, bits 24 to 31 the component read.
const std::size_t kGpuMetaCocScale = 12;
const std::size_t kGpuMetaGroups = 13;
const std::size_t kGpuMetaTiles = 14;
// With the lens aberrations, a slice's cell table follows a header of its grid: the held cell
// columns and rows, and the word indices of its column and row maps. Words 15 to 17 are unused.
const std::size_t kGpuGridHeaderWords = 4;
const std::size_t kGpuMetaSharp = 18;
const std::size_t kGpuMetaClasses = 19;
const std::size_t kGpuMetaNearGain = 20;
const std::size_t kGpuMetaFarGain = 21;
const std::size_t kGpuMetaDepthGain = 22;
const std::size_t kGpuMetaDepthBias = 23;
const std::size_t kGpuMetaSlot = 24;
const std::size_t kGpuMetaColours = 25;
const std::size_t kGpuMetaFlood = 26;
const std::size_t kGpuMetaFill = 27;
const std::size_t kGpuMetaBox = 28;
const std::size_t kGpuMetaGroupAcc = 29;
const std::size_t kGpuMetaJoins = 30;
const std::size_t kGpuMetaSigned = 31;
const std::size_t kGpuMetaFloodSteps = 32;
const std::size_t kGpuMetaCentres = 33;
const uint64_t kGpuTableFloats = 4;
const uint64_t kGpuSampleFloats = 11;
// The composite's workgroup height and width, which its bands of rows and columns are multiples of
// so that no two bands' rounded-up dispatches cover the same pixel.
const uint64_t kGpuCompositeRows = 8;
const uint64_t kGpuCompositeColumns = 8;
// A composite band narrower than this many threads leaves a GPU mostly idle, so a band is widened
// to it unless that holds more than kGpuCompositeFloorBatches batches of work.
const uint64_t kGpuCompositeFloorThreads = 1u << 15;
const uint64_t kGpuCompositeFloorBatches = 8;
// Every command buffer costs a submit and a host fence wait, so a recording raises its batch past
// the device's rather than end more than this many.
const uint64_t kGpuMaxCommandBuffers = 2048;

// Mirrors ZDefocusParams in Kernels/zdefocus.slang, which has no padding between members.
struct ZDefocusGpuParams {
    int32_t domX1;
    int32_t domY1;
    uint32_t domWidth;
    uint32_t domHeight;
    uint32_t channels;
    uint32_t nBlocks;
    uint32_t sampleOffset;
    uint32_t localOffset;
    uint32_t totalOffset;
    uint32_t accOffset;
    uint32_t runOffset;
    uint32_t runCount;
    uint32_t slice;
    uint32_t flags;
    float threshold;
    float gain;
    float gamma;
    float rolloff;
    int32_t srcX1;
    int32_t srcY1;
    int32_t srcX2;
    int32_t srcY2;
    uint32_t srcOffset;
    uint32_t srcStride;
    int32_t outX1;
    int32_t outY1;
    uint32_t outWidth;
    uint32_t outHeight;
    uint32_t dstOffset;
    uint32_t dstStride;
    uint32_t depthOffset;
    uint32_t depthStride;
};
static_assert(sizeof(ZDefocusGpuParams) == 128);
static_assert(offsetof(ZDefocusGpuParams, srcX1) == 72);
static_assert(offsetof(ZDefocusGpuParams, depthOffset) == 120);

// The float index of pixel (x, y) of image, or false when the image exceeds the kernels' 32-bit
// indices.
bool
gpuFloatIndex(const gpu::GpuBlurImage& image,
              int x,
              int y,
              int nComps,
              uint32_t* out)
{
    const uint64_t index = image.offsetFloats + (uint64_t)(y - image.bounds.y1) * image.strideFloats + (uint64_t)(x - image.bounds.x1) * nComps;
    const uint64_t end = image.offsetFloats + (uint64_t)(image.bounds.y2 - image.bounds.y1) * image.strideFloats;
    if ((index > UINT32_MAX) || (end > UINT32_MAX)) {
        return false;
    }
    *out = (uint32_t)index;

    return true;
}

// Every kernel of Kernels/zdefocus.slang binds these, in this order, then work again as workBits.
struct ZDefocusGpuBuffers {
    const gpu::GpuBuffer* source = nullptr;
    const gpu::GpuBuffer* depth = nullptr;
    const gpu::GpuBuffer* meta = nullptr;
    const gpu::GpuBuffer* work = nullptr;
    const gpu::GpuBuffer* out = nullptr;
};

bool
dispatchZDefocus(gpu::GpuRecordContext& ctx,
                 gpu::GpuKernelId kernel,
                 const ZDefocusGpuBuffers& b,
                 const ZDefocusGpuParams& p,
                 uint32_t width,
                 uint32_t height,
                 uint32_t depth = 1)
{
    if (!width || !height || !depth) {
        return true;
    }

    return (bool)ctx.dispatch(kernel, { b.source, b.depth, b.meta, b.work, b.out, b.work }, p, { width, height, depth });
}

uint32_t
floatBits(double value)
{
    return std::bit_cast<uint32_t>((float)value);
}
#endif // NATRON_HAVE_GPU
} // anonymous namespace

struct ZDefocus::KernelCache {
    std::mutex mutex;
    BokehShapeParams shape;
    std::vector<std::pair<double, double>> radii;
    std::vector<std::shared_ptr<const BokehKernel>> kernels;
};

ZDefocus::ZDefocus(NodePtr node)
    : StagedImageEffect(node)
    , _depth()
    , _depthGain()
    , _depthBias()
    , _depthUnits()
    , _mode()
    , _focalPlane()
    , _depthOfField()
    , _size()
    , _maxSize()
    , _sizeScale()
    , _nearGain()
    , _farGain()
    , _focalLength()
    , _fStop()
    , _filmBackWidth()
    , _sceneUnit()
    , _focalPoint()
    , _layers()
    , _autoLayerStep()
    , _edgeSplit()
    , _fillBehind()
    , _aspectRatio()
    , _kernelType()
    , _kernelPrecision()
    , _blades()
    , _rotation()
    , _roundness()
    , _kernelChannel()
    , _highlightThreshold()
    , _highlightGain()
    , _highlightGamma()
    , _highlightRolloff()
    , _output()
    , _bokehKnobs()
    , _kernelCache(new KernelCache)
    , _runCache(BokehRunCache::shared())
{
}

ZDefocus::~ZDefocus()
{
    _tracedLensKnobs.releaseDiagram(this);
}

const NodeSpec*
ZDefocus::nodeSpec() const
{
    return staticNodeSpec<kZDefocusNodeSpec>();
}

const ImagePipelineSpec&
ZDefocus::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kZDefocusPipeline, kZDefocusNodeSpec>();
}

std::string
ZDefocus::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kZDefocusInputSource:
        return tr("The image to defocus, which holds the Depth channel.").toStdString();
    case kZDefocusInputMask:
        return tr("The mask the defocused result is mixed with the source through.").toStdString();
    case kZDefocusInputKernel:
        return tr("The Kernel: with the Image kernel type, the bokeh's shape, its Kernel Channel over its region of definition.").toStdString();
    case kZDefocusInputAperture:
        return tr("The Aperture: an image whose red, green and blue are the light the aperture passes, fitted into the iris by its Aperture Map Fit and turned with the Rotation.").toStdString();
    case kZDefocusInputFrontFilter:
        return tr("The Front Filter: with the Image front filter shape, a filter, dirt or a matte box in front of the lens, its transmission over its region of definition.").toStdString();
    }

    return std::string();
}

void
ZDefocus::initializeKnobs()
{
    const KnobPagePtr page = createControlsPage();

    _tracedLensKnobs.createDiagram(this, page, [this](double time) { return lensDiagramData(time); });

    KnobChannelSelectPtr depthKnob = AppManager::createKnob<KnobChannelSelect>(this, tr("Depth"));
    depthKnob->setName(kZDefocusParamDepth);
    depthKnob->setAnimationEnabled(false);
    depthKnob->setDefaultValue(depthKnob->encode("depth.Z"));
    depthKnob->setHintToolTip(tr("The channel of the Source input, in any of its layers, that holds the depth. A channel the input does not have, "
                                 "or None, reads 0, which is infinitely far."));
    page->addKnob(depthKnob);
    _depth = depthKnob;

    KnobDoublePtr depthGainKnob = AppManager::createKnob<KnobDouble>(this, tr("Depth Gain"));
    depthGainKnob->setName(kZDefocusParamDepthGain);
    depthGainKnob->setHintToolTip(tr("Multiplies the depth before the Depth Units apply. A negative gain swaps near and far."));
    depthGainKnob->setDisplayMinimum(-10.);
    depthGainKnob->setDisplayMaximum(10.);
    depthGainKnob->setDefaultValue(1.);
    page->addKnob(depthGainKnob);
    _depthGain = depthGainKnob;

    KnobDoublePtr biasKnob = AppManager::createKnob<KnobDouble>(this, tr("Depth Bias"));
    biasKnob->setName(kZDefocusParamDepthBias);
    biasKnob->setHintToolTip(tr("Added to the depth, after the Depth Gain and before the Depth Units apply."));
    biasKnob->setDisplayMinimum(-100.);
    biasKnob->setDisplayMaximum(100.);
    biasKnob->setDefaultValue(0.);
    page->addKnob(biasKnob);
    _depthBias = biasKnob;

    KnobChoicePtr unitsKnob = AppManager::createKnob<KnobChoice>(this, tr("Depth Units"));
    unitsKnob->setName(kZDefocusParamDepthUnits);
    unitsKnob->setHintToolTip(tr("What the Depth channel holds. The Focal Plane and Depth Of Field are in the same units."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kZDefocusParamDepthUnitsDistance, tr("Distance").toStdString(), tr("The distance to the camera.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamDepthUnitsInverseDistance, tr("Inverse Distance").toStdString(),
                                       tr("One over the distance to the camera, larger nearer, as most renderers write it.").toStdString()));
        unitsKnob->populateChoices(options);
    }
    unitsKnob->setDefaultValue(kUnitsInverseDistance);
    unitsKnob->setAnimationEnabled(false);
    page->addKnob(unitsKnob);
    _depthUnits = unitsKnob;

    KnobChoicePtr modeKnob = AppManager::createKnob<KnobChoice>(this, tr("Mode"));
    modeKnob->setName(kZDefocusParamMode);
    modeKnob->setHintToolTip(tr("How the depth sets the size of the bokeh."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kZDefocusParamModeManual, tr("Manual").toStdString(),
                                       tr("The Depth Of Field around the Focal Plane is sharp, and the bokeh grows to Size infinitely far behind it.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamModeLens, tr("Lens").toStdString(),
                                       tr("A thin lens of the Focal Length and F Stop on a film back of the Film Back Width, focused at the Focal Plane.").toStdString()));
        modeKnob->populateChoices(options);
    }
    modeKnob->setDefaultValue(0);
    modeKnob->setAnimationEnabled(false);
    page->addKnob(modeKnob);
    _mode = modeKnob;

    KnobDoublePtr focalPlaneKnob = AppManager::createKnob<KnobDouble>(this, tr("Focal Plane"));
    focalPlaneKnob->setName(kZDefocusParamFocalPlane);
    focalPlaneKnob->setHintToolTip(tr("The depth in focus, in the Depth Units. Moving the Focal Point sets it to the depth under the point."));
    focalPlaneKnob->setDisplayMinimum(0.);
    focalPlaneKnob->setDisplayMaximum(10.);
    focalPlaneKnob->setDefaultValue(1.);
    page->addKnob(focalPlaneKnob);
    _focalPlane = focalPlaneKnob;

    KnobDoublePtr dofKnob = AppManager::createKnob<KnobDouble>(this, tr("Depth Of Field"));
    dofKnob->setName(kZDefocusParamDepthOfField);
    dofKnob->setHintToolTip(tr("Manual mode only: the width, in the Depth Units, of the slice of depths around the Focal Plane that is sharp."));
    dofKnob->setMinimum(0.);
    dofKnob->setDisplayMinimum(0.);
    dofKnob->setDisplayMaximum(10.);
    dofKnob->setDefaultValue(0.);
    page->addKnob(dofKnob);
    _depthOfField = dofKnob;

    KnobDoublePtr sizeKnob = AppManager::createKnob<KnobDouble>(this, tr("Size"));
    sizeKnob->setName(kZDefocusParamSize);
    sizeKnob->setValueRole(eValueRoleSize);
    sizeKnob->setHintToolTip(tr("Manual mode only: the diameter of the bokeh, in pixel units, infinitely far behind the Depth Of Field."));
    sizeKnob->setSpatial(true);
    sizeKnob->setMinimum(0.);
    sizeKnob->setMaximum(kMaxSize);
    sizeKnob->setDisplayMinimum(0.);
    sizeKnob->setDisplayMaximum(100.);
    sizeKnob->setIncrement(0.1);
    sizeKnob->setDecimals(1);
    sizeKnob->setDefaultValue(10.);
    page->addKnob(sizeKnob);
    _size = sizeKnob;

    KnobDoublePtr maxSizeKnob = AppManager::createKnob<KnobDouble>(this, tr("Max Size"));
    maxSizeKnob->setName(kZDefocusParamMaxSize);
    maxSizeKnob->setHintToolTip(tr("The largest diameter of the bokeh, in pixel units, whatever the depth. The depths are sliced over the "
                                   "diameters up to it, so a smaller one gives the Layers finer steps. A traced lens's bokeh past it keeps its true shape and is only "
                                   "scaled down to it."));
    maxSizeKnob->setSpatial(true);
    maxSizeKnob->setMinimum(0.);
    maxSizeKnob->setMaximum(kMaxSize);
    maxSizeKnob->setDisplayMinimum(0.);
    maxSizeKnob->setDisplayMaximum(200.);
    maxSizeKnob->setDefaultValue(50.);
    page->addKnob(maxSizeKnob);
    _maxSize = maxSizeKnob;

    KnobDoublePtr sizeScaleKnob = AppManager::createKnob<KnobDouble>(this, tr("Size Scale"));
    sizeScaleKnob->setName(kZDefocusParamSizeScale);
    sizeScaleKnob->setHintToolTip(tr("Lens mode only: multiplies the circle of confusion the lens gives, before Max Size caps it, leaving the bokeh's shape unchanged."));
    sizeScaleKnob->setMinimum(0.);
    sizeScaleKnob->setMaximum(10.);
    sizeScaleKnob->setDisplayMinimum(0.);
    sizeScaleKnob->setDisplayMaximum(10.);
    sizeScaleKnob->setDefaultValue(1.);
    page->addKnob(sizeScaleKnob);
    _sizeScale = sizeScaleKnob;

    KnobDoublePtr nearGainKnob = AppManager::createKnob<KnobDouble>(this, tr("Near Gain"));
    nearGainKnob->setName(kZDefocusParamNearGain);
    nearGainKnob->setHintToolTip(tr("Multiplies the blur in front of the focal plane, before Max Size caps it. 0 leaves the foreground sharp."));
    nearGainKnob->setMinimum(0.);
    nearGainKnob->setMaximum(2.);
    nearGainKnob->setDisplayMinimum(0.);
    nearGainKnob->setDisplayMaximum(2.);
    nearGainKnob->setDefaultValue(1.);
    page->addKnob(nearGainKnob);
    _nearGain = nearGainKnob;

    KnobDoublePtr farGainKnob = AppManager::createKnob<KnobDouble>(this, tr("Far Gain"));
    farGainKnob->setName(kZDefocusParamFarGain);
    farGainKnob->setHintToolTip(tr("Multiplies the blur behind the focal plane, before Max Size caps it. 0 leaves the background sharp."));
    farGainKnob->setMinimum(0.);
    farGainKnob->setMaximum(2.);
    farGainKnob->setDisplayMinimum(0.);
    farGainKnob->setDisplayMaximum(2.);
    farGainKnob->setDefaultValue(1.);
    page->addKnob(farGainKnob);
    _farGain = farGainKnob;

    KnobDoublePtr focalLengthKnob = AppManager::createKnob<KnobDouble>(this, tr("Focal Length"));
    focalLengthKnob->setName(kZDefocusParamFocalLength);
    focalLengthKnob->setHintToolTip(tr("Lens mode only: the lens's focal length in millimetres."));
    focalLengthKnob->setMinimum(1.);
    focalLengthKnob->setMaximum(5000.);
    focalLengthKnob->setDisplayMinimum(8.);
    focalLengthKnob->setDisplayMaximum(300.);
    focalLengthKnob->setDefaultValue(50.);
    page->addKnob(focalLengthKnob);
    _focalLength = focalLengthKnob;

    KnobDoublePtr fStopKnob = AppManager::createKnob<KnobDouble>(this, tr("F Stop"));
    fStopKnob->setName(kZDefocusParamFStop);
    fStopKnob->setHintToolTip(tr("Lens mode only: the aperture's f-number. Doubling it halves the bokeh."));
    fStopKnob->setMinimum(0.5);
    fStopKnob->setMaximum(128.);
    fStopKnob->setDisplayMinimum(1.);
    fStopKnob->setDisplayMaximum(32.);
    fStopKnob->setDefaultValue(2.8);
    page->addKnob(fStopKnob);
    _fStop = fStopKnob;

    KnobChoicePtr filmFormatKnob = AppManager::createKnob<KnobChoice>(this, tr("Film Format"));
    filmFormatKnob->setName(kZDefocusParamFilmFormat);
    filmFormatKnob->setHintToolTip(tr("Lens mode only: The film or sensor format. It sets the Film Back Width; Custom leaves the width to you."));
    {
        std::vector<ChoiceOption> options;
        for (const Optics::FilmFormat& format : Optics::filmFormats()) {
            options.push_back(ChoiceOption(format.id, format.label, format.source));
        }
        filmFormatKnob->populateChoices(options);
    }
    filmFormatKnob->setDefaultValue(Optics::defaultFilmFormatIndex());
    filmFormatKnob->setAnimationEnabled(false);
    page->addKnob(filmFormatKnob);
    _filmFormat = filmFormatKnob;

    KnobDoublePtr filmBackKnob = AppManager::createKnob<KnobDouble>(this, tr("Film Back Width"));
    filmBackKnob->setName(kZDefocusParamFilmBackWidth);
    filmBackKnob->setHintToolTip(tr("Lens mode only: the width, in millimetres, of the film back or sensor the image's width spans."));
    filmBackKnob->setMinimum(0.1);
    filmBackKnob->setMaximum(1000.);
    filmBackKnob->setDisplayMinimum(4.);
    filmBackKnob->setDisplayMaximum(70.);
    filmBackKnob->setDefaultValue(36.);
    page->addKnob(filmBackKnob);
    _filmBackWidth = filmBackKnob;

    KnobChoicePtr unitKnob = AppManager::createKnob<KnobChoice>(this, tr("Scene Unit"));
    unitKnob->setName(kZDefocusParamSceneUnit);
    unitKnob->setHintToolTip(tr("Lens mode only: the unit of distance of the Depth channel, so that it compares with the Focal Length."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kZDefocusParamSceneUnitMillimetres, tr("Millimetres").toStdString(), std::string()));
        options.push_back(ChoiceOption(kZDefocusParamSceneUnitCentimetres, tr("Centimetres").toStdString(), std::string()));
        options.push_back(ChoiceOption(kZDefocusParamSceneUnitMetres, tr("Metres").toStdString(), std::string()));
        options.push_back(ChoiceOption(kZDefocusParamSceneUnitInches, tr("Inches").toStdString(), std::string()));
        options.push_back(ChoiceOption(kZDefocusParamSceneUnitFeet, tr("Feet").toStdString(), std::string()));
        unitKnob->populateChoices(options);
    }
    unitKnob->setDefaultValue(kSceneUnitMetres);
    unitKnob->setAnimationEnabled(false);
    page->addKnob(unitKnob);
    _sceneUnit = unitKnob;

    KnobChoicePtr focusMethodKnob = AppManager::createKnob<KnobChoice>(this, tr("Focus Method"));
    focusMethodKnob->setName(kZDefocusParamFocusMethod);
    focusMethodKnob->setHintToolTip(tr("Lens mode only: how the focus is set. Focal Plane focuses at the depth of the Focal Plane. Filmback Offset "
                                       "focuses by moving the sensor, as a lens racks its focus, and takes the focus distance from the Filmback Offset."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kZDefocusParamFocusMethodFocalPlane, tr("Focal Plane").toStdString(), tr("Focus at the depth of the Focal Plane.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamFocusMethodFilmbackOffset, tr("Filmback Offset").toStdString(),
                                       tr("Focus by the sensor's travel from the infinity focus.").toStdString()));
        focusMethodKnob->populateChoices(options);
    }
    focusMethodKnob->setDefaultValue(0);
    focusMethodKnob->setAnimationEnabled(false);
    page->addKnob(focusMethodKnob);
    _focusMethod = focusMethodKnob;

    KnobDoublePtr filmbackOffsetKnob = AppManager::createKnob<KnobDouble>(this, tr("Filmback Offset"));
    filmbackOffsetKnob->setName(kZDefocusParamFilmbackOffset);
    filmbackOffsetKnob->setHintToolTip(tr("Lens mode with the Filmback Offset Focus Method: the sensor's travel, in millimetres, beyond the focus at infinity. "
                                          "0 focuses at infinity and a positive offset focuses closer. A negative offset racks past infinity, where nothing is in focus and "
                                          "every depth is blurred as if in front of the focus."));
    filmbackOffsetKnob->setDisplayMinimum(-5.);
    filmbackOffsetKnob->setDisplayMaximum(5.);
    filmbackOffsetKnob->setDefaultValue(0.);
    page->addKnob(filmbackOffsetKnob);
    _filmbackOffset = filmbackOffsetKnob;

    KnobDoublePtr focalPointKnob = AppManager::createKnob<KnobDouble>(this, tr("Focal Point"), 2);
    focalPointKnob->setName(kZDefocusParamFocalPoint);
    focalPointKnob->setHintToolTip(tr("A point of the image: moving it sets the Focal Plane to the depth there."));
    focalPointKnob->setSpatial(true);
    focalPointKnob->disableSlider();
    focalPointKnob->setDefaultValuesAreNormalized(true);
    focalPointKnob->setAnimationEnabled(false);
    focalPointKnob->setEvaluateOnChange(false);
    for (int d = 0; d < 2; ++d) {
        focalPointKnob->setMinimum(-DBL_MAX, d);
        focalPointKnob->setMaximum(DBL_MAX, d);
        focalPointKnob->setDefaultValue(0.5, d);
    }
    page->addKnob(focalPointKnob);
    focalPointKnob->setHasHostOverlayHandle(true);
    _focalPoint = focalPointKnob;

    KnobIntPtr layersKnob = AppManager::createKnob<KnobInt>(this, tr("Layers"));
    layersKnob->setName(kZDefocusParamLayers);
    layersKnob->setHintToolTip(tr("How many depth slices the defocus is cut into, one in focus and the rest shared between the bokeh sizes in front "
                                  "of it and behind it. More slices give smoother steps and take longer. At 0, Auto: as many slices as the "
                                  "largest bokeh needs at the Auto Layer Step spacing, and slices no pixel falls in are skipped."));
    layersKnob->setMinimum(0);
    layersKnob->setMaximum(kMaxLayers);
    layersKnob->setDisplayMinimum(0);
    layersKnob->setDisplayMaximum(kMaxLayers);
    layersKnob->setDefaultValue(0);
    layersKnob->setAnimationEnabled(false);
    page->addKnob(layersKnob);
    _layers = layersKnob;

    KnobChoicePtr autoLayerStepKnob = AppManager::createKnob<KnobChoice>(this, tr("Auto Layer Step"));
    autoLayerStepKnob->setName(kZDefocusParamAutoLayerStep);
    autoLayerStepKnob->setHintToolTip(tr("With Layers at 0 (Auto), how far apart in bokeh radius the slices are placed, at most 256 on each side "
                                         "of focus. Closer slices give smoother steps between bokeh sizes and take longer."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kZDefocusParamAutoLayerStepHybrid, tr("Hybrid").toStdString(),
                                       tr("At most 1 pixel of radius apart up to a 16 pixel radius, then 5% of the radius apart.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamAutoLayerStepAbsolute, tr("Absolute").toStdString(),
                                       tr("At most 1 pixel of radius apart, up to 256 slices on each side of focus.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamAutoLayerStepRelative, tr("Relative").toStdString(),
                                       tr("5% of the radius apart, and at most 1 pixel apart below a 1 pixel radius.").toStdString()));
        autoLayerStepKnob->populateChoices(options);
    }
    autoLayerStepKnob->setDefaultValue(0);
    autoLayerStepKnob->setAnimationEnabled(false);
    page->addKnob(autoLayerStepKnob);
    _autoLayerStep = autoLayerStepKnob;

    KnobChoicePtr edgeSplitKnob = AppManager::createKnob<KnobChoice>(this, tr("Edge Split"));
    edgeSplitKnob->setName(kZDefocusParamEdgeSplit);
    edgeSplitKnob->setHintToolTip(tr("How a pixel on the edge of a nearer object, whose depth is one object's but whose colour mixes both, is "
                                     "defocused. Without it such a pixel carries the background's colour into the object's bokeh, or the "
                                     "object's into the background's. The Edge Split output shows the share of each pixel placed at the nearer depth."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kZDefocusParamEdgeSplitOff, tr("Off").toStdString(), tr("Each pixel is defocused at its own depth.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamEdgeSplitSnap, tr("Snap").toStdString(),
                                       tr("A pixel on a depth edge takes the nearer or the farther depth around it, whichever its own is closer to.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamEdgeSplitUnmix, tr("Unmix").toStdString(),
                                       tr("A pixel on a depth edge is split into the part of the nearer object that covers it, at the nearer depth, "
                                          "and the rest, at the farther depth, by comparing its colour with its neighbours' on either side.")
                                           .toStdString()));
        edgeSplitKnob->populateChoices(options);
    }
    edgeSplitKnob->setDefaultValue(2);
    edgeSplitKnob->setAnimationEnabled(false);
    page->addKnob(edgeSplitKnob);
    _edgeSplit = edgeSplitKnob;

    KnobBoolPtr fillBehindKnob = AppManager::createKnob<KnobBool>(this, tr("Fill Behind"));
    fillBehindKnob->setName(kZDefocusParamFillBehind);
    fillBehindKnob->setHintToolTip(tr("Fills what nearer objects hide of each depth, where their blur would let it show through, by extending the "
                                      "nearest colour seen at that depth. Without it the blurred edge of a nearer object shows a thin dark "
                                      "or transparent ring over what lies behind it. The fill reaches as far as the largest bokeh, so it costs most when "
                                      "the blur is large."));
    fillBehindKnob->setDefaultValue(true);
    fillBehindKnob->setAnimationEnabled(false);
    page->addKnob(fillBehindKnob);
    _fillBehind = fillBehindKnob;

    KnobDoublePtr aspectKnob = AppManager::createKnob<KnobDouble>(this, tr("Aspect Ratio"));
    aspectKnob->setName(kZDefocusParamAspectRatio);
    aspectKnob->setHintToolTip(tr("Width of the bokeh over its height."));
    aspectKnob->setMinimum(0.1);
    aspectKnob->setMaximum(10.);
    aspectKnob->setDisplayMinimum(0.25);
    aspectKnob->setDisplayMaximum(4.);
    aspectKnob->setIncrement(0.01);
    aspectKnob->setDecimals(2);
    aspectKnob->setDefaultValue(1.);
    page->addKnob(aspectKnob);
    _aspectRatio = aspectKnob;

    KnobChoicePtr typeKnob = AppManager::createKnob<KnobChoice>(this, tr("Kernel Type"));
    typeKnob->setName(kZDefocusParamKernelType);
    typeKnob->setHintToolTip(tr("The shape of the bokeh."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kZDefocusParamKernelTypeDisc, tr("Disc").toStdString(), tr("A disc, as a round aperture gives.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamKernelTypeBlades, tr("Blades").toStdString(), tr("An aperture of Blades straight or curved blades.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamKernelTypeImage, tr("Image").toStdString(), tr("The Kernel input's Kernel Channel, stretched over each slice's bokeh.").toStdString()));
        typeKnob->populateChoices(options);
    }
    typeKnob->setDefaultValue(kKernelTypeDisc);
    typeKnob->setAnimationEnabled(false);
    page->addKnob(typeKnob);
    _kernelType = typeKnob;

    KnobIntPtr bladesKnob = AppManager::createKnob<KnobInt>(this, tr("Blades"));
    bladesKnob->setName(kZDefocusParamBlades);
    bladesKnob->setHintToolTip(tr("Blades kernel only: the number of blades of the aperture."));
    bladesKnob->setMinimum(3);
    bladesKnob->setMaximum(16);
    bladesKnob->setDisplayMinimum(3);
    bladesKnob->setDisplayMaximum(12);
    bladesKnob->setDefaultValue(6);
    page->addKnob(bladesKnob);
    _blades = bladesKnob;

    KnobDoublePtr rotationKnob = AppManager::createKnob<KnobDouble>(this, tr("Rotation"));
    rotationKnob->setName(kZDefocusParamRotation);
    rotationKnob->setValueRole(eValueRoleRotate);
    rotationKnob->setHintToolTip(tr("Turns the iris blades and the Aperture map together, in degrees, counter-clockwise. At 0 a corner points up."));
    rotationKnob->setDisplayMinimum(-180.);
    rotationKnob->setDisplayMaximum(180.);
    rotationKnob->setDefaultValue(0.);
    page->addKnob(rotationKnob);
    _rotation = rotationKnob;

    KnobDoublePtr roundnessKnob = AppManager::createKnob<KnobDouble>(this, tr("Roundness"));
    roundnessKnob->setName(kZDefocusParamRoundness);
    roundnessKnob->setHintToolTip(tr("Blades kernel only: how curved the blades are, from straight at 0 to the disc at 1."));
    roundnessKnob->setMinimum(0.);
    roundnessKnob->setMaximum(1.);
    roundnessKnob->setDisplayMinimum(0.);
    roundnessKnob->setDisplayMaximum(1.);
    roundnessKnob->setDefaultValue(0.);
    page->addKnob(roundnessKnob);
    _roundness = roundnessKnob;

    _bokehKnobs.addTextureKnobs(this, page);

    KnobChannelSelectPtr channelKnob = AppManager::createKnob<KnobChannelSelect>(this, tr("Kernel Channel"));
    channelKnob->setName(kZDefocusParamKernelChannel);
    channelKnob->setAnimationEnabled(false);
    channelKnob->setDefaultValue(channelKnob->encode(std::string(kNatronColorViewRGBA) + ".A"));
    channelKnob->setHintToolTip(tr("Image kernel only: the channel of the Kernel input, in any of its layers, that holds the bokeh. A channel the input does not have, or None, reads 0."));
    page->addKnob(channelKnob);
    _kernelChannel = channelKnob;

    // The node's own blades and rotation shape the iris; bokeh has no light position or aperture
    // image.
    Optics::ApertureKnobOptions apertureOptions;
    apertureOptions.blades = false;
    apertureOptions.rotation = false;
    apertureOptions.shape = false;
    apertureOptions.parallax = false;
    apertureOptions.image = false;
    apertureOptions.iris = true;
    apertureOptions.map = true;
    apertureOptions.mapRotation = false;
    _apertureKnobs = Optics::ApertureKnobs::create(this, page, "aperture", "Aperture", apertureOptions);

    _tracedLensKnobs.create(this, page, _apertureKnobs);
    _tracedLensKnobs.setPreviewSettings([this](const KnobReader& reader) { return lensPreview(reader); });

    _bokehKnobs.addLensKnobs(this, page);
    _creativeKnobs.addKnobs(this, page);
    _frontFilterKnobs.addKnobs(this, page);
    refreshLensKnobs();

    KnobChoicePtr precisionKnob = AppManager::createKnob<KnobChoice>(this, tr("Kernel Precision"));
    precisionKnob->setName(kZDefocusParamKernelPrecision);
    precisionKnob->setHintToolTip(tr("Traced lenses: trades the faint tails' share of the shift and spread of aberrated or Pupil Phase bokeh against gather time. "
                                     "Accurate keeps those tails, at up to several times the gather time on the most irregular kernels. "
                                     "Fast rounds the kernel's weights more coarsely, which gathers faster but loses part of that asymmetric shift and spread. "
                                     "It only affects traced lens kernels, and only those small enough to gather by their weights' runs: "
                                     "on the CPU a larger kernel gathers by FFT over its exact weights, which neither setting rounds."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kZDefocusParamKernelPrecisionAccurate, tr("Accurate").toStdString(),
                                       tr("Keeps the faint tails of an asymmetric kernel; slower on the most irregular ones.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamKernelPrecisionFast, tr("Fast").toStdString(),
                                       tr("Rounds the weights coarsely for a faster gather; loses part of the tails' shift and spread.").toStdString()));
        precisionKnob->populateChoices(options);
    }
    precisionKnob->setDefaultValue(0);
    precisionKnob->setAnimationEnabled(false);
    page->addKnob(precisionKnob);
    _kernelPrecision = precisionKnob;

    KnobDoublePtr thresholdKnob = AppManager::createKnob<KnobDouble>(this, tr("Highlight Threshold"));
    thresholdKnob->setName(kZDefocusParamHighlightThreshold);
    thresholdKnob->setHintToolTip(tr("Values above the threshold are highlights, which Highlight Gain boosts before the defocus."));
    thresholdKnob->setMinimum(0.);
    thresholdKnob->setDisplayMinimum(0.);
    thresholdKnob->setDisplayMaximum(10.);
    thresholdKnob->setDefaultValue(1.);
    page->addKnob(thresholdKnob);
    _highlightThreshold = thresholdKnob;

    KnobDoublePtr gainKnob = AppManager::createKnob<KnobDouble>(this, tr("Highlight Gain"));
    gainKnob->setName(kZDefocusParamHighlightGain);
    gainKnob->setHintToolTip(tr("How much the highlights' excess over the threshold is multiplied by before the defocus, and divided by after it, "
                                "so that they bloom into bright bokeh. 1 leaves them as they are."));
    gainKnob->setMinimum(1.);
    gainKnob->setMaximum(1000.);
    gainKnob->setDisplayMinimum(1.);
    gainKnob->setDisplayMaximum(20.);
    gainKnob->setDefaultValue(1.);
    page->addKnob(gainKnob);
    _highlightGain = gainKnob;

    KnobDoublePtr gammaKnob = AppManager::createKnob<KnobDouble>(this, tr("Highlight Gamma"));
    gammaKnob->setName(kZDefocusParamHighlightGamma);
    gammaKnob->setHintToolTip(tr("Shapes the boost: the highlight's excess over the threshold, in units of the threshold, is raised to this power "
                                 "before Highlight Gain applies. Above 1 boosts values just over the threshold less and bright values more. "
                                 "The boost never darkens. 1 leaves the excess linear."));
    gammaKnob->setMinimum(0.1);
    gammaKnob->setMaximum(10.);
    gammaKnob->setDisplayMinimum(0.5);
    gammaKnob->setDisplayMaximum(4.);
    gammaKnob->setDefaultValue(1.);
    page->addKnob(gammaKnob);
    _highlightGamma = gammaKnob;

    KnobDoublePtr rolloffKnob = AppManager::createKnob<KnobDouble>(this, tr("Highlight Rolloff"));
    rolloffKnob->setName(kZDefocusParamHighlightRolloff);
    rolloffKnob->setHintToolTip(tr("The value at which the boost has faded out. Below it the amount the boost adds is capped so that boosted values "
                                   "stay below the rolloff and keep their order, tapering smoothly to nothing as values approach it. Values at "
                                   "or above it are left as they are. 0 turns the rolloff off."));
    rolloffKnob->setMinimum(0.);
    rolloffKnob->setDisplayMinimum(0.);
    rolloffKnob->setDisplayMaximum(100.);
    rolloffKnob->setDefaultValue(0.);
    page->addKnob(rolloffKnob);
    _highlightRolloff = rolloffKnob;

    KnobChoicePtr outputKnob = AppManager::createKnob<KnobChoice>(this, tr("Output"));
    outputKnob->setName(kZDefocusParamOutput);
    outputKnob->setHintToolTip(tr("What the node outputs: the defocused image, or a view of how it is made. Mask and Mix apply to Result only."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kZDefocusParamOutputResult, tr("Result").toStdString(), tr("The defocused image.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamOutputFocalPlane, tr("Focal Plane").toStdString(),
                                       tr("The source, its colour half red in front of the focus, green in it and blue behind it.").toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamOutputBlurRadius, tr("Blur Radius").toStdString(),
                                       tr("Each pixel's circle of confusion, a diameter in full-size pixels: red is signed, negative in front of the focus, "
                                          "and green its size, both before Max Size; blue is the size after Max Size, so it is below green where Max Size "
                                          "limits the blur. The alpha is 1.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamOutputSlices, tr("Slices").toStdString(),
                                       tr("The depth slice each pixel falls in: white in focus, the others in eight hues that cycle with the distance from "
                                          "it, so that neighbouring slices always differ. The alpha is 1.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamOutputEdgeSplit, tr("Edge Split").toStdString(),
                                       tr("How much of each pixel Edge Split places at the front, nearer end of its depth edge, in the colour channels: "
                                          "under Unmix the share of the nearer object it finds in the pixel, under Snap 1 where the pixel takes the "
                                          "nearer depth, and 0 where nothing is split or Edge Split is Off. The alpha is 1.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kZDefocusParamOutputDefocusError, tr("Defocus Error").toStdString(),
                                       tr("Where the defocus makes up or limits what it shows. The red is the share of each pixel that Fill Behind "
                                          "made up behind nearer objects, 0 with Fill Behind off; the green is 1 where the depth's bokeh would be "
                                          "larger than Max Size and is limited to it. The blue is 0 and the alpha 1.")
                                           .toStdString()));
        outputKnob->populateChoices(options);
    }
    outputKnob->setDefaultValue(0);
    outputKnob->setAnimationEnabled(false);
    page->addKnob(outputKnob);
    _output = outputKnob;

    addStageKnobs(page);

    getNode()->declareLayerKnob(depthKnob, kZDefocusInputSource, LayerKnobSpec::eRoleInputBound);
    getNode()->declareLayerKnob(channelKnob, kZDefocusInputKernel, LayerKnobSpec::eRoleInputBound);
} // ZDefocus::initializeKnobs

namespace {

void
tracedTableGeometry(const DepthOfFieldParams& dof,
                    double diagonal,
                    LensTrace::LensTableParams* table)
{
    table->focalLengthMm = dof.focalLength;
    table->fNumber = dof.fStop;
    table->focusDistanceMm = tracedFocusDistanceMm(dof.useFocusDistanceMm ? dof.focusDistanceMm : depthDistance(dof.focalPlane, dof.units) * dof.millimetresPerUnit);
    table->fieldRadiusMm = dof.filmBackWidth / 2. * diagonal;
}

} // anon namespace

Optics::LensDiagramData
ZDefocus::lensDiagramData(double time) const
{
    const ViewIdx view(0);
    const ZDefocusParams params = getParams(time, view);

    if (!params.traced.enabled) {
        return Optics::LensDiagramData();
    }

    return _tracedLensKnobs.diagramData(KnobReader(time, view), params.traced.table, params.lens.coverage);
}

ZDefocusParams
ZDefocus::getParams(double time,
                    ViewIdx view) const
{
    const KnobReader reader(time, view);
    ZDefocusParams params;
    DepthOfFieldParams& dof = params.dof;

    params.depthGain = reader.value(_depthGain);
    params.depthBias = reader.value(_depthBias);
    if (!std::isfinite(params.depthGain) || !std::isfinite(params.depthBias)) {
        params.depthGain = 1.;
        params.depthBias = 0.;
    }
    dof.units = (reader.value(_depthUnits) == kUnitsInverseDistance) ? DepthUnits::InverseDistance : DepthUnits::Distance;
    dof.mode = (reader.value(_mode) == kModeLens) ? DepthOfFieldMode::Lens : DepthOfFieldMode::Manual;
    dof.focalPlane = clampedKnob(reader.value(_focalPlane), -DBL_MAX, DBL_MAX, 0.);
    dof.depthOfField = clampedKnob(reader.value(_depthOfField), 0., DBL_MAX, 0.);
    dof.size = clampedKnob(reader.value(_size), 0., kMaxSize, 0.);
    dof.maxSize = clampedKnob(reader.value(_maxSize), 0., kMaxSize, 0.);
    dof.sizeScale = clampedKnob(reader.value(_sizeScale), 0., 10., 1.);
    dof.nearGain = clampedKnob(reader.value(_nearGain), 0., 2., 1.);
    dof.farGain = clampedKnob(reader.value(_farGain), 0., 2., 1.);
    dof.focalLength = clampedKnob(reader.value(_focalLength), 1., 5000., 50.);
    dof.fStop = clampedKnob(reader.value(_fStop), 0.5, 128., 2.8);
    dof.filmBackWidth = clampedKnob(reader.value(_filmBackWidth), 0.1, 1000., 36.);
    const int unit = std::clamp((int)reader.value(_sceneUnit), 0, (int)(sizeof(kSceneUnitMillimetres) / sizeof(kSceneUnitMillimetres[0])) - 1);
    dof.millimetresPerUnit = kSceneUnitMillimetres[unit];
    NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    // The film back's half-diagonal over its half-width.
    double diagonal = 1.;
    double pixelAspect = 1.;
    if (metadata) {
        const double par = metadata->getPixelAspectRatio(-1);
        pixelAspect = (par > 0.) ? par : 1.;
        const RectI format = metadata->getOutputFormat();
        dof.imageWidth = (double)format.width() * ((par > 0.) ? par : 1.);
        if (dof.imageWidth > 0.) {
            diagonal = std::hypot(1., (double)format.height() / dof.imageWidth);
        }
    }

    const int layers = (int)reader.value(_layers);
    params.layers = (layers <= 0) ? 0 : std::clamp(layers, 2, kMaxLayers);
    switch ((int)reader.value(_autoLayerStep)) {
    case 1:
        params.autoLayerStep = ZDefocusAutoLayerStep::Absolute;
        break;
    case 2:
        params.autoLayerStep = ZDefocusAutoLayerStep::Relative;
        break;
    default:
        params.autoLayerStep = ZDefocusAutoLayerStep::Hybrid;
        break;
    }
    switch ((int)reader.value(_edgeSplit)) {
    case 1:
        params.edgeSplit = ZDefocusEdgeSplitMode::Snap;
        break;
    case 2:
        params.edgeSplit = ZDefocusEdgeSplitMode::Unmix;
        break;
    default:
        params.edgeSplit = ZDefocusEdgeSplitMode::Off;
        break;
    }
    params.fillBehind = (bool)reader.value(_fillBehind);
    params.aspectRatio = clampedKnob(reader.value(_aspectRatio), 0.1, 10., 1.);
    params.shape.shape = shapeOf(reader.value(_kernelType));
    params.shape.blades = std::max(3, (int)reader.value(_blades));
    params.shape.rotation = reader.value(_rotation);
    params.shape.roundness = reader.value(_roundness);
    _bokehKnobs.readTexture(reader, &params.shape);
    params.shape.aperture = _apertureKnobs.params(reader);
    params.lens = _bokehKnobs.readLens(reader);
    const double offset = filmbackOffsetMm(reader, dof.mode);
    const bool filmbackOffset = !std::isnan(offset);
    if (filmbackOffset) {
        dof.useFocusDistanceMm = true;
        dof.focusDistanceMm = thinLensFocusDistanceMm(dof.focalLength, offset);
    }
    if ((params.shape.shape != BokehShape::Image) && _tracedLensKnobs.traced(reader)) {
        _tracedLensKnobs.read(reader, &params.traced, pixelAspect);
        _creativeKnobs.apply(reader, &params.traced);
        params.traced.fastKernels = (reader.value(_kernelPrecision) == 1);
        LensTrace::LensTableParams& table = params.traced.table;
        tracedTableGeometry(dof, diagonal, &table);
        table.filmbackOffsetMm = offset;
        const double coverage = params.lens.coverage;
        table.fieldCoverage = coverage;
        LensTrace::LensFocusReach reach;
        const bool reachable = _tracedLensKnobs.focusReach(this, reader, table, &reach);
        // The depth of field focuses where the table's build does, which holds the focus within
        // the lens's reach; the table itself is keyed by the focus asked for and reports the hold.
        if (filmbackOffset && reachable) {
            dof.focusDistanceMm = reach.focusDistanceForOffsetMm(tracedReachableOffsetMm(reach, offset), dof.focalLength);
            table.focusDistanceMm = tracedFocusDistanceMm(dof.focusDistanceMm);
        }
        if (!filmbackOffset && reachable) {
            const double reached = tracedReachableFocusMm(reach, table.focusDistanceMm);
            if (reached != table.focusDistanceMm) {
                dof.useFocusDistanceMm = true;
                dof.focusDistanceMm = reached;
            }
        }
        // The traced lens is the only aberration: each cell and, in colour, each channel gets its own kernels.
        params.lens = LensAberrationParams();
        params.lens.coverage = coverage;
        params.traced.stages.coverage = coverage;
        params.lens.perCell = true;
        params.lens.perChannel = table.colour;
        params.lens.cellSize = (table.quality == LensTrace::LensTableQuality::Draft) ? kLensCellSize : kLensFineCellSize;
    }
    params.apertureMap = (params.shape.shape != BokehShape::Image) && (bool)getInput(kZDefocusInputAperture);
    if (params.apertureMap) {
        // The map passes each channel its own light, so each channel gets kernels of its own.
        params.lens.perChannel = true;
        params.lens.otherGroup = true;
        params.shape.aperture.imageRotation = params.shape.rotation;
    }
    params.frontFilterImage = FrontFilterKnobs::apply(_frontFilterKnobs.read(reader), (bool)getInput(kZDefocusInputFrontFilter),
                                                      FrontFilterKnobs::thinLensCornerSlope(dof.focalLength, dof.filmBackWidth, diagonal), &params.shape, &params.lens,
                                                      &params.traced);
    params.highlight.threshold = (float)std::max(0., reader.value(_highlightThreshold));
    params.highlight.gain = (float)std::max(1., reader.value(_highlightGain));
    params.highlight.gamma = (float)std::max(0.1, reader.value(_highlightGamma));
    params.highlight.rolloff = (float)std::max(0., reader.value(_highlightRolloff));
    if (!std::isfinite(params.highlight.threshold) || !std::isfinite(params.highlight.gain) || !std::isfinite(params.highlight.gamma) || !std::isfinite(params.highlight.rolloff)) {
        params.highlight = BokehHighlight();
    }
    params.output = outputOf((int)reader.value(_output));
    if (params.output == ZDefocusOutput::DefocusError) {
        // Shares of coverage, not colours: nothing boosts them, and no image stage moves or darkens them.
        params.highlight = BokehHighlight();
        LensTrace::LensStageAmounts& stages = params.traced.stages;
        stages.distortion = 0.;
        stages.breathingX = 0.;
        stages.breathingY = 0.;
        stages.lateralCA = 0.;
        stages.vignetting = 0.;
    }

    return params;
} // ZDefocus::getParams

std::shared_ptr<const Optics::LensPreviewSettings>
ZDefocus::lensPreview(const KnobReader& reader) const
{
    const ZDefocusParams params = getParams(reader.time(), reader.view());
    std::shared_ptr<TracedLensPreview> preview = std::make_shared<TracedLensPreview>();
    preview->iris = params.shape;
    preview->aspectRatio = params.aspectRatio;
    double diagonal = 1.;
    double pixelAspect = 1.;
    NodeMetadataConstPtr metadata = getRenderMetadata(reader.time(), reader.view());
    if (metadata) {
        const double par = metadata->getPixelAspectRatio(-1);
        pixelAspect = (par > 0.) ? par : 1.;
        const RectI format = metadata->getOutputFormat();
        const double width = (double)format.width() * ((par > 0.) ? par : 1.);
        if ((width > 0.) && (format.height() > 0)) {
            diagonal = std::hypot(1., (double)format.height() / width);
            preview->cornerX = 1. / diagonal;
            preview->cornerY = (double)format.height() / width / diagonal;
        }
    }
    // The node reads its traced lens only under a traced Lens Model; the browser previews one under any.
    _tracedLensKnobs.read(reader, &preview->settings, pixelAspect);
    _creativeKnobs.apply(reader, &preview->settings);
    LensTrace::LensTableParams& table = preview->settings.table;
    if (params.traced.enabled) {
        // params.dof holds a focus the lens cannot reach at its reach, while the render's table is
        // keyed by the focus asked for.
        const LensTrace::LensTableParams& asked = params.traced.table;
        table.focalLengthMm = asked.focalLengthMm;
        table.fNumber = asked.fNumber;
        table.focusDistanceMm = asked.focusDistanceMm;
        table.fieldRadiusMm = asked.fieldRadiusMm;
        table.filmbackOffsetMm = asked.filmbackOffsetMm;
    } else {
        tracedTableGeometry(params.dof, diagonal, &table);
        table.filmbackOffsetMm = filmbackOffsetMm(reader, params.dof.mode);
    }

    return preview;
}

double
ZDefocus::filmbackOffsetMm(const KnobReader& reader,
                           DepthOfFieldMode mode) const
{
    if ((mode != DepthOfFieldMode::Lens) || (reader.value(_focusMethod) != kFocusMethodFilmbackOffset)) {
        return std::numeric_limits<double>::quiet_NaN();
    }

    return reader.value(_filmbackOffset);
}

void
ZDefocus::radii(const ZDefocusParams& params,
                const PassContext& context,
                double coc,
                double* radiusX,
                double* radiusY)
{
    const OfxPointD rs = context.scale.toOfxPointD();
    const double par = (context.pixelAspectRatio > 0.) ? context.pixelAspectRatio : 1.;
    const double size = std::abs(coc);

    *radiusX = std::min(kMaxRadius, rs.x * size * params.aspectRatio / 2. / par);
    *radiusY = std::min(kMaxRadius, rs.y * size / 2.);
}

void
ZDefocus::radii(const ZDefocusParams& params,
                const PassContext& context,
                double coc,
                double scale,
                double* radiusX,
                double* radiusY)
{
    if (scale == 1.) {
        radii(params, context, coc, radiusX, radiusY);

        return;
    }
    const double maxSize = std::max(0., params.dof.maxSize);

    radii(params, context, std::min(maxSize, std::abs(coc) * scale), radiusX, radiusY);
}

namespace {
// The Auto spacing as a warp of the blur radius r, in canonical pixels: slices sit one unit of
// autoWarp() apart or closer, so its slope is the slices per pixel of radius.
double
autoWarp(ZDefocusAutoLayerStep step,
         double r)
{
    const double logStep = std::log1p(ZDefocus::kAutoRelativeStep);
    switch (step) {
    case ZDefocusAutoLayerStep::Absolute:

        return r;
    case ZDefocusAutoLayerStep::Relative:

        return (r <= 1.) ? r : (1. + std::log(r) / logStep);
    case ZDefocusAutoLayerStep::Hybrid:
    default: {
        const double knee = ZDefocus::kAutoHybridKnee;

        return (r <= knee) ? r : (knee + std::log(r / knee) / logStep);
    }
    }
}

// The radius up to which step places its slices a whole pixel apart, in canonical pixels.
double
autoKnee(ZDefocusAutoLayerStep step)
{
    switch (step) {
    case ZDefocusAutoLayerStep::Absolute:

        return std::numeric_limits<double>::infinity();
    case ZDefocusAutoLayerStep::Relative:

        return 1.;
    case ZDefocusAutoLayerStep::Hybrid:
    default:

        return ZDefocus::kAutoHybridKnee;
    }
}
} // anon namespace

int
ZDefocus::autoSliceCount(ZDefocusAutoLayerStep step,
                         double radius)
{
    if (!(radius > 0.)) {
        return 0;
    }

    return std::clamp((int)std::ceil(autoWarp(step, radius) - 1e-9), 1, kMaxAutoSlicesPerSide);
}

std::vector<double>
ZDefocus::autoSideCocs(ZDefocusAutoLayerStep step,
                       double side,
                       double radiusPerCoc)
{
    std::vector<double> result;
    const double radius = side * radiusPerCoc;
    const int n = autoSliceCount(step, radius);
    if (n == 0) {
        return result;
    }
    // Up to the knee the slices sit on whole pixels of radius, where Absolute's do, rather than on an
    // even spacing just under a pixel: the occlusion groups are chained from slice to slice, so a
    // slightly different spacing cuts them elsewhere and the sharp kernels' edges come out unlike
    // a denser slicing of the same depths.
    const double knee = autoKnee(step);
    const int whole = (radius > knee) ? (int)knee : 0;
    const int rest = n - whole;
    if ((whole == 0) || (rest < 1)) {
        for (int i = 1; i < n; ++i) {
            result.push_back(side * i / n);
        }
    } else {
        for (int i = 1; i <= whole; ++i) {
            result.push_back(side * (double)i / radius);
        }
        for (int j = 1; j < rest; ++j) {
            result.push_back(side * (knee * std::pow(radius / knee, (double)j / rest)) / radius);
        }
    }
    result.push_back(side);

    return result;
}

std::vector<ZDefocusSlice>
ZDefocus::slices(const ZDefocusParams& params,
                 const PassContext& context)
{
    std::vector<ZDefocusSlice> result;
    const DepthOfField dof(params.dof);
    const double front = dof.frontMax();
    const double back = dof.backMax();
    double rx = 0.;
    double ry = 0.;

    // A side blurs when its most scaled channel does.
    const double scale = params.lens.maxScale();
    radii(params, context, front, scale, &rx, &ry);
    const bool frontBlurs = !BokehKernel::isIdentityRadius(rx, ry);
    radii(params, context, back, scale, &rx, &ry);
    const bool backBlurs = !BokehKernel::isIdentityRadius(rx, ry);
    if (!frontBlurs && !backBlurs) {
        return result;
    }
    std::vector<double> centres;
    int nFront = 0;
    int nBack = 0;
    if (params.layers == 0) {
        // Steps are canonical pixels of the widest kernel axis of the most scaled channel, so that
        // the slices sit at the same circles of confusion at every render scale.
        const double par = (context.pixelAspectRatio > 0.) ? context.pixelAspectRatio : 1.;
        const double radiusPerCoc = std::max(1., scale) * std::max(1., params.aspectRatio / par) / 2.;
        const std::vector<double> frontCocs = frontBlurs ? ZDefocus::autoSideCocs(params.autoLayerStep, front, radiusPerCoc) : std::vector<double>();
        const std::vector<double> backCocs = backBlurs ? ZDefocus::autoSideCocs(params.autoLayerStep, back, radiusPerCoc) : std::vector<double>();
        nFront = (int)frontCocs.size();
        nBack = (int)backCocs.size();
        for (auto it = frontCocs.rbegin(); it != frontCocs.rend(); ++it) {
            centres.push_back(-*it);
        }
        centres.push_back(0.);
        centres.insert(centres.end(), backCocs.begin(), backCocs.end());
    } else {
        // Besides the slice in focus, each side that blurs gets a share of the rest, at least one.
        const int rest = std::max(1, params.layers - 1);
        if (frontBlurs && backBlurs && rest < 2) {
            // One slice to share: it goes to the side that blurs more.
            if (front >= back) {
                nFront = 1;
            } else {
                nBack = 1;
            }
        } else if (frontBlurs && backBlurs) {
            nFront = std::clamp((int)std::lround(rest * front / (front + back)), 1, std::max(1, rest - 1));
            nBack = std::max(1, rest - nFront);
        } else if (frontBlurs) {
            nFront = rest;
        } else {
            nBack = rest;
        }
        for (int i = nFront; i >= 1; --i) {
            centres.push_back(-front * i / nFront);
        }
        centres.push_back(0.);
        for (int i = 1; i <= nBack; ++i) {
            centres.push_back(back * i / nBack);
        }
    }
    for (double coc : centres) {
        ZDefocusSlice slice;
        slice.coc = coc;
        radii(params, context, coc, &slice.radiusX, &slice.radiusY);
        result.push_back(slice);
    }

    // The capped slices: where Max Size binds, a traced kernel is still drawn at the relative
    // defocus the depth truly has and only its size is cut to the cap. Beyond the table's range
    // (-4 in front, 1 behind, the point at infinity; 1 to 5, all in front, for a virtual focus) the
    // shape no longer changes.
    const double cap = dof.maxSize();
    const double cocAtInfinity = dof.uncappedCoc(0.);
    if (params.traced.enabled && params.gathers() && (cap > 0.) && std::isfinite(cocAtInfinity) && (cocAtInfinity != 0.)) {
        const double uCap = cap / std::abs(cocAtInfinity);
        const auto cappedSlice = [&](double sign, double u) {
            ZDefocusSlice slice;
            slice.coc = sign * cap;
            radii(params, context, slice.coc, &slice.radiusX, &slice.radiusY);
            slice.capped = true;
            slice.trueCoc = u * cocAtInfinity;
            slice.shapeScale = cap / std::abs(slice.trueCoc);

            return slice;
        };
        if (cocAtInfinity < 0.) {
            // A virtual focus's u is 1 at infinity, whose circle may already pass the cap.
            const double uFrom = std::max(1., uCap);
            if ((nFront > 0) && (uFrom < LensTrace::kVirtualFocusReach)) {
                std::vector<ZDefocusSlice> front;
                for (int i = kCappedSlicesFront; i >= 1; --i) {
                    front.push_back(cappedSlice(-1., uFrom + (LensTrace::kVirtualFocusReach - uFrom) * i / kCappedSlicesFront));
                }
                result.insert(result.begin(), front.begin(), front.end());
            }
        } else if ((nFront > 0) && (uCap < kTracedFrontReach)) {
            std::vector<ZDefocusSlice> front;
            for (int i = kCappedSlicesFront; i >= 1; --i) {
                front.push_back(cappedSlice(-1., -(uCap + (kTracedFrontReach - uCap) * i / kCappedSlicesFront)));
            }
            result.insert(result.begin(), front.begin(), front.end());
        }
        if ((cocAtInfinity > 0.) && (nBack > 0) && (uCap < 1.)) {
            for (int i = 1; i <= kCappedSlicesBehind; ++i) {
                result.push_back(cappedSlice(1., uCap + (1. - uCap) * i / kCappedSlicesBehind));
            }
        }
    }

    return result;
} // ZDefocus::slices

float
ZDefocus::pixelCoc(const ZDefocusParams& params,
                   const PassContext& context,
                   const DepthOfField& dof,
                   float depth)
{
    const double coc = dof.coc(depth);
    double rx = 0.;
    double ry = 0.;

    radii(params, context, coc, params.lens.maxScale(), &rx, &ry);
    if (BokehKernel::isIdentityRadius(rx, ry)) {
        return 0.f;
    }

    // Past Max Size the uncapped circle places the pixel among the capped slices; it is the coc itself below.
    return (float)std::clamp(dof.uncappedCoc(depth), -(double)FLT_MAX, (double)FLT_MAX);
}

uint32_t
ZDefocusDepthClasses::classOf(float depth) const
{
    const uint32_t bits = std::bit_cast<uint32_t>(depth);
    if ((bits == 0u) || (bits >= kDepthInfinityBits)) {
        return invalid;
    }
    const std::size_t i = (std::size_t)(std::upper_bound(starts.begin(), starts.end(), bits) - starts.begin());

    return (i == 0) ? first : values[i - 1];
}

ZDefocusDepthClasses
ZDefocus::depthClasses(const std::function<uint32_t(float)>& classify)
{
    ZDefocusDepthClasses table;
    const uint32_t lastBits = kDepthInfinityBits - 1u;
    const uint32_t lastValue = classify(std::bit_cast<float>(lastBits));
    uint32_t lo = 1u;
    uint32_t value = classify(std::bit_cast<float>(lo));

    table.invalid = classify(0.f);
    table.first = value;
    while ((value != lastValue) && (table.starts.size() < kMaxDepthClassSteps)) {
        uint32_t hi = lastBits;
        while (hi - lo > 1u) {
            const uint32_t mid = lo + (hi - lo) / 2u;
            if (classify(std::bit_cast<float>(mid)) == value) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        value = (hi == lastBits) ? lastValue : classify(std::bit_cast<float>(hi));
        table.starts.push_back(hi);
        table.values.push_back(value);
        lo = hi;
    }

    return table;
}

ZDefocusDepthClasses
ZDefocus::blurRadiusClasses(const DepthOfField& dof)
{
    return depthClasses([&dof](float depth) -> uint32_t {
        const double coc = dof.uncappedCoc(depth);
        if (!std::isinf(coc)) {
            return (uint32_t)ZDefocusCocClass::Finite;
        }

        return (uint32_t)((coc < 0.) ? ZDefocusCocClass::InfiniteFront : ZDefocusCocClass::InfiniteBehind);
    });
}

ZDefocusDepthClasses
ZDefocus::maxSizeClasses(const DepthOfField& dof)
{
    // Max Size binds on both sides of the focus, so the flag alone is 1, 0, 1 over the depths,
    // which bisection cannot step through: tabulate the side first, then fold it into the flag.
    constexpr uint32_t kBeyondBehind = 0u;
    constexpr uint32_t kWithin = 1u;
    constexpr uint32_t kBeyondFront = 2u;
    ZDefocusDepthClasses table = depthClasses([&dof](float depth) -> uint32_t {
        const double coc = dof.uncappedCoc(depth);
        if (coc > dof.maxSize()) {
            return kBeyondBehind;
        }

        return (coc < -dof.maxSize()) ? kBeyondFront : kWithin;
    });
    const auto flag = [](uint32_t side) -> uint32_t {
        return (side == kWithin) ? 0u : 1u;
    };
    table.invalid = flag(table.invalid);
    table.first = flag(table.first);
    for (uint32_t& value : table.values) {
        value = flag(value);
    }

    return table;
}

ZDefocusDepthClasses
ZDefocus::sliceClasses(const ZDefocusParams& params,
                       const PassContext& context,
                       const DepthOfField& dof,
                       const std::vector<ZDefocusSlice>& slices)
{
    return depthClasses([&](float depth) -> uint32_t {
        return (uint32_t)sliceOf(slices, pixelCoc(params, context, dof, depth));
    });
}

ZDefocusBlurRadius
ZDefocus::blurRadius(const DepthOfField& dof,
                     const ZDefocusDepthClasses& classes,
                     float depth)
{
    ZDefocusBlurRadius result;
    const ZDefocusCocClass cocClass = (ZDefocusCocClass)classes.classOf(depth);

    if (cocClass != ZDefocusCocClass::Finite) {
        result.signedCoc = (cocClass == ZDefocusCocClass::InfiniteFront) ? -FLT_MAX : FLT_MAX;
        result.size = FLT_MAX;
        result.cappedSize = (float)dof.maxSize();

        return result;
    }
    const double uncapped = std::clamp(dof.uncappedCoc(depth), -(double)FLT_MAX, (double)FLT_MAX);
    result.signedCoc = (float)uncapped;
    result.size = std::abs(result.signedCoc);
    result.cappedSize = (float)std::abs(dof.coc(depth));

    return result;
}

int
ZDefocus::sliceOf(const std::vector<ZDefocusSlice>& slices,
                  float coc)
{
    // The tent of renderOp() between the slice at or below coc and the next one.
    int k = 0;
    while ((k < (int)slices.size()) && (slices[k].shapeCoc() <= coc)) {
        ++k;
    }
    if (k == 0) {
        return 0;
    }
    if (k >= (int)slices.size()) {
        return (int)slices.size() - 1;
    }
    --k;
    const double t = (coc - slices[k].shapeCoc()) / (slices[k + 1].shapeCoc() - slices[k].shapeCoc());

    return (t > 0.5) ? k + 1 : k;
}

int
ZDefocus::focusSlice(const std::vector<ZDefocusSlice>& slices)
{
    int focus = 0;
    while ((focus < (int)slices.size()) && (slices[focus].coc < 0.)) {
        ++focus;
    }

    return focus;
}

void
ZDefocus::sliceColour(const std::vector<ZDefocusSlice>& slices,
                      int k,
                      float rgb[3])
{
    static const float kHues[8][3] = {
        { 1.f, 0.f, 0.f },
        { 1.f, 0.5f, 0.f },
        { 1.f, 1.f, 0.f },
        { 0.f, 1.f, 0.f },
        { 0.f, 1.f, 1.f },
        { 0.f, 0.f, 1.f },
        { 0.5f, 0.f, 1.f },
        { 1.f, 0.f, 1.f },
    };
    const int d = k - focusSlice(slices);
    if (d == 0) {
        rgb[0] = rgb[1] = rgb[2] = 1.f;

        return;
    }
    const float* hue = kHues[((d % 8) + 8) % 8];
    rgb[0] = hue[0];
    rgb[1] = hue[1];
    rgb[2] = hue[2];
}

namespace {

/// The circle of confusion of a point at infinity, which a traced lens's u is relative to.
double
tracedCocAtInfinity(const ZDefocusParams& params)
{
    return DepthOfField(params.dof).uncappedCoc(0.);
}

} // anon namespace

void
ZDefocus::tracedCaps(const ZDefocusParams& params,
                     const PassContext& context,
                     const LensTrace::LensTable* table,
                     double coc,
                     double radiusX,
                     double radiusY,
                     double infinityScale,
                     int* capX,
                     int* capY)
{
    const double cocAtInfinity = tracedCocAtInfinity(params);
    double infX = 0.;
    double infY = 0.;
    tracedRadiiAtInfinity(cocAtInfinity, params.aspectRatio, context, &infX, &infY);
    infX *= infinityScale;
    infY *= infinityScale;
    tracedKernelCaps(table, params.traced, tracedRelativeDefocus(cocAtInfinity, coc), radiusX, radiusY, infX, infY, kMaxRadius, capX, capY);
}

namespace {
std::atomic<bool> tileSkippingOn { true };
}

bool
ZDefocus::tileSkipping()
{
    return tileSkippingOn.load(std::memory_order_relaxed);
}

void
ZDefocus::setTileSkipping(bool skip)
{
    tileSkippingOn.store(skip, std::memory_order_relaxed);
}

namespace {
std::atomic<bool> gpuMeshListsOn { true };
}

bool
ZDefocus::gpuMeshLists()
{
    return gpuMeshListsOn.load(std::memory_order_relaxed);
}

void
ZDefocus::setGpuMeshLists(bool listed)
{
    gpuMeshListsOn.store(listed, std::memory_order_relaxed);
}

namespace {

ZDefocusFftMode
fftModeFromEnvironment()
{
    const char* env = std::getenv("NATRON_ZDEFOCUS_FFT");
    const std::string mode = env ? std::string(env) : std::string();
    if (mode == "always") {
        return ZDefocusFftMode::Always;
    }
    if (mode == "never") {
        return ZDefocusFftMode::Never;
    }

    return ZDefocusFftMode::Auto;
}

std::atomic<int> fftModeNow { (int)fftModeFromEnvironment() };
std::atomic<bool> exactTracedRunsOn { false };
std::atomic<std::uint64_t> gpuRunTableBudgetNow { UINT64_MAX };
std::atomic<std::uint64_t> gpuFftBuildBudgetNow { UINT64_MAX };
std::atomic<std::uint64_t> gpuWorkEstimateBudgetNow { UINT64_MAX };
std::atomic<int> gpuFftKernelPieceNow { 0 };
std::atomic<bool> gpuRunTableEstimatesOn { true };
std::atomic<bool> gpuRoundSinglePrecisionOn { false };
std::mutex lastFftStatsMutex;
ZDefocusFftStats lastFftStatsSeen;
std::string lastGpuFallbackSeen;
std::uint64_t lastGpuFftCellsSeen = 0;
std::uint64_t lastGpuOccupiedSlicesSeen = 0;
std::uint64_t lastGpuOccupiedCellsSeen = 0;
std::uint64_t lastOccupiedSlicesSeen = 0;
std::uint64_t lastOccupiedCellsSeen = 0;
std::uint64_t lastGpuFftBuildsSeen = 0;
std::uint64_t lastGpuFftKernelPiecesSeen = 0;
std::uint64_t lastGpuFftBlocksSeen = 0;
std::uint64_t lastGpuFftBatchesSeen = 0;
std::uint64_t lastGpuHostKernelsSeen = 0;
std::uint64_t lastGpuProbeKernelsSeen = 0;
std::uint64_t lastGpuWorkEstimateSeen = 0;
std::uint64_t lastGpuThinnestWorkEstimateSeen = 0;
std::uint64_t lastGpuScratchSeen = 0;
std::uint64_t lastGpuScratchEstimateSeen = 0;
std::uint64_t lastGpuRoundedKernelsSeen = 0;
std::string lastGpuRoundVariantSeen;
std::vector<ZDefocusSliceChoice> lastGpuSliceChoicesSeen;
std::atomic<bool> gpuPhaseTimesOn { false };
std::vector<std::pair<std::string, double>> lastGpuPhaseTimesSeen;
std::atomic<bool> gpuRoundProbesOn { false };
std::mutex roundProbesMutex;
std::vector<ZDefocusRoundProbe> roundProbesSeen;
#ifdef NATRON_HAVE_GPU
// One run build's probes, their device half in `words` (per kernel its run slot's header, then its
// two choice words). Held by the recording, it is released once the device has run the work and
// before the device can go, so it reads `words` and publishes the probes then: a buffer kept past
// the frame would outlive the GpuContext that the device belongs to.
struct RoundProbeReadback {
    gpu::GpuBuffer words;
    std::vector<ZDefocusRoundProbe> probes;

    RoundProbeReadback() = default;
    RoundProbeReadback(const RoundProbeReadback&) = delete;
    RoundProbeReadback& operator=(const RoundProbeReadback&) = delete;

    ~RoundProbeReadback()
    {
        const std::size_t stride = TracedGpu::kRunHeader + 2;
        const std::size_t bytes = probes.size() * stride * sizeof(uint32_t);
        if (probes.empty() || !words.mapped() || !words.invalidate(0, bytes)) {
            return;
        }
        const uint32_t* w = static_cast<const uint32_t*>(words.mapped());
        const std::lock_guard<std::mutex> lock(roundProbesMutex);
        for (std::size_t k = 0; k < probes.size(); ++k) {
            ZDefocusRoundProbe probe = probes[k];
            const uint32_t* header = w + k * stride;
            const uint32_t* choice = header + TracedGpu::kRunHeader;
            probe.gpuCentreX = std::bit_cast<float>(header[2]);
            probe.gpuCentreY = std::bit_cast<float>(header[3]);
            probe.gpuRounded = choice[0] != UINT32_MAX;
            probe.gpuSteps = probe.gpuRounded ? (int)choice[0] : 0;
            probe.gpuOctaves = probe.gpuRounded ? (int)choice[1] : 0;
            roundProbesSeen.push_back(probe);
        }
    }
};
#endif

} // anon namespace

ZDefocusFftMode
ZDefocus::fftMode()
{
    return (ZDefocusFftMode)fftModeNow.load(std::memory_order_relaxed);
}

void
ZDefocus::setFftMode(ZDefocusFftMode mode)
{
    fftModeNow.store((int)mode, std::memory_order_relaxed);
}

bool
ZDefocus::useFftGather(double runs,
                       double fftCost)
{
    switch (fftMode()) {
    case ZDefocusFftMode::Always:
        return true;
    case ZDefocusFftMode::Never:
        return false;
    case ZDefocusFftMode::Auto:
        break;
    }

    return std::isfinite(fftCost) && (fftCost < runs);
}

bool
ZDefocus::exactTracedRuns()
{
    return exactTracedRunsOn.load(std::memory_order_relaxed);
}

void
ZDefocus::setExactTracedRuns(bool exact)
{
    exactTracedRunsOn.store(exact, std::memory_order_relaxed);
}

std::uint64_t
ZDefocus::gpuRunTableBudget()
{
    return gpuRunTableBudgetNow.load(std::memory_order_relaxed);
}

void
ZDefocus::setGpuRunTableBudget(std::uint64_t bytes)
{
    gpuRunTableBudgetNow.store(bytes, std::memory_order_relaxed);
}

std::uint64_t
ZDefocus::gpuFftBuildBudget()
{
    return gpuFftBuildBudgetNow.load(std::memory_order_relaxed);
}

void
ZDefocus::setGpuFftBuildBudget(std::uint64_t bytes)
{
    gpuFftBuildBudgetNow.store(bytes, std::memory_order_relaxed);
}

std::uint64_t
ZDefocus::gpuWorkEstimateBudget()
{
    return gpuWorkEstimateBudgetNow.load(std::memory_order_relaxed);
}

void
ZDefocus::setGpuWorkEstimateBudget(std::uint64_t bytes)
{
    gpuWorkEstimateBudgetNow.store(bytes, std::memory_order_relaxed);
}

int
ZDefocus::gpuFftKernelPiece()
{
    return gpuFftKernelPieceNow.load(std::memory_order_relaxed);
}

void
ZDefocus::setGpuFftKernelPiece(int taps)
{
    gpuFftKernelPieceNow.store(std::max(0, taps), std::memory_order_relaxed);
}

bool
ZDefocus::gpuRunTableEstimates()
{
    return gpuRunTableEstimatesOn.load(std::memory_order_relaxed);
}

void
ZDefocus::setGpuRunTableEstimates(bool on)
{
    gpuRunTableEstimatesOn.store(on, std::memory_order_relaxed);
}

std::string
ZDefocus::lastGpuFallback()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuFallbackSeen;
}

std::uint64_t
ZDefocus::lastGpuFftCells()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuFftCellsSeen;
}

std::uint64_t
ZDefocus::lastGpuOccupiedSlices()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuOccupiedSlicesSeen;
}

std::uint64_t
ZDefocus::lastGpuOccupiedCells()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuOccupiedCellsSeen;
}

std::uint64_t
ZDefocus::lastOccupiedSlices()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastOccupiedSlicesSeen;
}

std::uint64_t
ZDefocus::lastOccupiedCells()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastOccupiedCellsSeen;
}

std::uint64_t
ZDefocus::lastGpuFftBuilds()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuFftBuildsSeen;
}

std::uint64_t
ZDefocus::lastGpuFftKernelPieces()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuFftKernelPiecesSeen;
}

std::uint64_t
ZDefocus::lastGpuFftBlocks()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuFftBlocksSeen;
}

std::uint64_t
ZDefocus::lastGpuFftBatches()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuFftBatchesSeen;
}

std::uint64_t
ZDefocus::lastGpuHostKernels()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuHostKernelsSeen;
}

std::uint64_t
ZDefocus::lastGpuProbeKernels()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuProbeKernelsSeen;
}

std::uint64_t
ZDefocus::lastGpuWorkEstimate()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuWorkEstimateSeen;
}

std::uint64_t
ZDefocus::lastGpuThinnestWorkEstimate()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuThinnestWorkEstimateSeen;
}

std::uint64_t
ZDefocus::lastGpuScratchBytes()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuScratchSeen;
}

std::uint64_t
ZDefocus::lastGpuScratchEstimate()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuScratchEstimateSeen;
}

std::uint64_t
ZDefocus::lastGpuRoundedKernels()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuRoundedKernelsSeen;
}

std::string
ZDefocus::lastGpuRoundVariant()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuRoundVariantSeen;
}

bool
ZDefocus::gpuRoundSinglePrecision()
{
    return gpuRoundSinglePrecisionOn.load(std::memory_order_relaxed);
}

void
ZDefocus::setGpuRoundSinglePrecision(bool single)
{
    gpuRoundSinglePrecisionOn.store(single, std::memory_order_relaxed);
}

std::vector<ZDefocusSliceChoice>
ZDefocus::lastGpuSliceChoices()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuSliceChoicesSeen;
}

void
ZDefocus::setGpuRoundProbes(bool on)
{
    gpuRoundProbesOn.store(on, std::memory_order_relaxed);
    if (!on) {
        const std::lock_guard<std::mutex> lock(roundProbesMutex);
        roundProbesSeen.clear();
    }
}

std::vector<ZDefocusRoundProbe>
ZDefocus::lastGpuRoundProbes()
{
    const std::lock_guard<std::mutex> lock(roundProbesMutex);

    return roundProbesSeen;
}

void
ZDefocus::setGpuPhaseTimes(bool on)
{
    gpuPhaseTimesOn.store(on, std::memory_order_relaxed);
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);
    lastGpuPhaseTimesSeen.clear();
}

std::vector<std::pair<std::string, double>>
ZDefocus::lastGpuPhaseTimes()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastGpuPhaseTimesSeen;
}

ZDefocusFftStats
ZDefocus::lastFftStats()
{
    const std::lock_guard<std::mutex> lock(lastFftStatsMutex);

    return lastFftStatsSeen;
}

std::uint64_t
ZDefocus::fftCellsGathered()
{
    return fftCellsSoFar.load(std::memory_order_relaxed);
}

ZDefocusReach
ZDefocus::runsReach(const std::vector<BokehRun>& runs)
{
    ZDefocusReach reach;
    bool any = false;
    for (const BokehRun& run : runs) {
        if (run.length <= 0) {
            continue;
        }
        // bokehGatherRow(): pixel x reads [x - dx0 - length + 1, x - dx0] of row y - dy.
        const int x0 = -run.dx0 - run.length + 1;
        const int x1 = -run.dx0;
        reach.x0 = any ? std::min(reach.x0, x0) : x0;
        reach.x1 = any ? std::max(reach.x1, x1) : x1;
        reach.y0 = any ? std::min(reach.y0, -run.dy) : -run.dy;
        reach.y1 = any ? std::max(reach.y1, -run.dy) : -run.dy;
        any = true;
    }

    return reach;
}

ZDefocusReach
ZDefocus::radiusReach(int radiusX,
                      int radiusY)
{
    ZDefocusReach reach;
    reach.x0 = -std::max(0, radiusX);
    reach.x1 = std::max(0, radiusX);
    reach.y0 = -std::max(0, radiusY);
    reach.y1 = std::max(0, radiusY);

    return reach;
}

void
ZDefocus::neededTiles(const ZDefocusTileMask& occupied,
                      const ZDefocusReach& reach,
                      EdgeMode edgeMode,
                      ZDefocusTileMask* needed)
{
    needed->reset(occupied.tile, occupied.width, occupied.height, 0);
    if (reach.empty() || needed->bits.empty()) {
        return;
    }
    const int tile = occupied.tile;
    const int columns = occupied.columns;
    const int rows = occupied.rows;
    const std::size_t stride = (std::size_t)columns + 1;
    std::vector<int> sum(stride * ((std::size_t)rows + 1), 0);
    for (int ty = 0; ty < rows; ++ty) {
        for (int tx = 0; tx < columns; ++tx) {
            sum[(ty + 1) * stride + tx + 1] = (occupied.at(tx, ty) ? 1 : 0) + sum[ty * stride + tx + 1] + sum[(ty + 1) * stride + tx] - sum[ty * stride + tx];
        }
    }
    // Stretch reads the nearest edge pixel for any past it, Black reads nothing there.
    const bool stretch = edgeMode == EdgeMode::Stretch;
    const auto source = [stretch](int lo, int hi, int size, int* a, int* b) {
        if (stretch) {
            *a = std::clamp(lo, 0, size - 1);
            *b = std::clamp(hi, 0, size - 1);
        } else {
            *a = std::max(lo, 0);
            *b = std::min(hi, size - 1);
        }

        return *a <= *b;
    };
    for (int ty = 0; ty < rows; ++ty) {
        int ya = 0;
        int yb = 0;
        if (!source(ty * tile + reach.y0, std::min(occupied.height, (ty + 1) * tile) - 1 + reach.y1, occupied.height, &ya, &yb)) {
            continue;
        }
        const int t0 = ya / tile;
        const int t1 = yb / tile + 1;
        for (int tx = 0; tx < columns; ++tx) {
            int xa = 0;
            int xb = 0;
            if (!source(tx * tile + reach.x0, std::min(occupied.width, (tx + 1) * tile) - 1 + reach.x1, occupied.width, &xa, &xb)) {
                continue;
            }
            const int s0 = xa / tile;
            const int s1 = xb / tile + 1;
            const int count = sum[t1 * stride + s1] - sum[t0 * stride + s1] - sum[t1 * stride + s0] + sum[t0 * stride + s0];
            needed->bits[(std::size_t)ty * (std::size_t)columns + (std::size_t)tx] = (count > 0) ? 1 : 0;
        }
    }
}

void
ZDefocus::halo(const ZDefocusParams& params,
               const PassContext& context,
               const std::vector<ZDefocusSlice>& slices,
               const LensTrace::LensTable* table,
               int* haloX,
               int* haloY)
{
    *haloX = 0;
    *haloY = 0;
    if (!params.gathers()) {
        return;
    }
    const double scale = params.lens.maxScale();
    for (const ZDefocusSlice& slice : slices) {
        double rx = slice.radiusX;
        double ry = slice.radiusY;
        if (scale != 1.) {
            radii(params, context, slice.coc, scale, &rx, &ry);
        }
        if (!params.traced.enabled) {
            *haloX = std::max(*haloX, BokehKernel::extent(rx));
            *haloY = std::max(*haloY, BokehKernel::extent(ry));
            continue;
        }
        if (BokehKernel::isIdentityRadius(rx, ry)) {
            continue;
        }
        int capX = 0;
        int capY = 0;
        tracedCaps(params, context, table, slice.shapeCoc(), rx, ry, slice.shapeScale, &capX, &capY);
        *haloX = std::max(*haloX, capX);
        *haloY = std::max(*haloY, capY);
    }
}

bool
ZDefocus::fitsGpu(const ZDefocusParams& params,
                  const PassContext& context,
                  const LensTrace::LensTable* table)
{
#ifdef NATRON_HAVE_GPU
    if (!params.gathers()) {
        return true;
    }
    if (params.traced.enabled && !table) {
        return false;
    }

    return !slices(params, context).empty();
#else
    Q_UNUSED(params);
    Q_UNUSED(context);
    Q_UNUSED(table);

    return false;
#endif
}

namespace {

BokehRunCache::Runs tracedRuns(const LensTrace::LensTable& table,
                               const LensAberration& lens,
                               const ZDefocusParams& params,
                               const PassContext& context,
                               BokehRunCache& cache,
                               double cocAtInfinity,
                               double coc,
                               double infinityScale,
                               const std::pair<double, double>& r,
                               int group,
                               int i,
                               int j,
                               const std::function<bool()>& cancelled = {});

BokehRunCache::Dense tracedDense(const LensTrace::LensTable& table,
                                 const LensAberration& lens,
                                 const ZDefocusParams& params,
                                 const PassContext& context,
                                 BokehRunCache& cache,
                                 double cocAtInfinity,
                                 double coc,
                                 double infinityScale,
                                 const std::pair<double, double>& r,
                                 int group,
                                 int i,
                                 int j,
                                 const std::function<bool()>& cancelled = {});

} // anon namespace

double
ZDefocus::sliceCellSize(const ZDefocusParams& params,
                        const PassContext& context,
                        const ZDefocusSlice& slice,
                        const LensTrace::LensTable* table)
{
    if (!params.traced.enabled) {
        return params.lens.cellSize;
    }
    const OfxPointD rs = context.scale.toOfxPointD();
    const double sx = std::max(rs.x, 1e-9);
    const double sy = std::max(rs.y, 1e-9);
    double radius = std::max(slice.radiusX / sx, slice.radiusY / sy);
    if (table) {
        // A traced kernel can reach far past its thin-lens radius, and cells much smaller than it
        // hold one large kernel each to no gain in shape.
        int capX = 0;
        int capY = 0;
        tracedCaps(params, context, table, slice.shapeCoc(), slice.radiusX, slice.radiusY, slice.shapeScale, &capX, &capY);
        radius = std::max({ radius, (double)capX / sx, (double)capY / sy });
    }

    return lensCellSizeFor(params.lens.cellSize, radius);
}

namespace {

/**
 * @brief Per slice of sliceList, the lens of aberrations its kernels are drawn and gathered with:
 * one lens per cell side, which slices of that side share. Only a traced lens's kernels, those
 * the render draws with traced true, grow their cells.
 **/
std::vector<std::shared_ptr<const LensAberration>>
sliceLenses(const ZDefocusParams& params,
            const PassContext& context,
            const std::vector<ZDefocusSlice>& sliceList,
            const RectI& format,
            bool traced,
            const LensTrace::LensTable* table)
{
    const OfxPointD rs = context.scale.toOfxPointD();
    std::map<double, std::shared_ptr<const LensAberration>> bySide;
    std::vector<std::shared_ptr<const LensAberration>> lenses;
    lenses.reserve(sliceList.size());
    for (const ZDefocusSlice& slice : sliceList) {
        const double side = traced ? ZDefocus::sliceCellSize(params, context, slice, table) : params.lens.cellSize;
        std::shared_ptr<const LensAberration>& lens = bySide[side];
        if (!lens) {
            LensAberrationParams sliced = params.lens;
            sliced.cellSize = side;
            lens = std::make_shared<const LensAberration>(sliced, format, context.pixelAspectRatio, rs.x, rs.y);
        }
        lenses.push_back(lens);
    }

    return lenses;
}

} // anon namespace

BokehRunCache::Runs
ZDefocus::tracedSliceRuns(const ZDefocusParams& params,
                          const PassContext& context,
                          const LensTrace::LensTable& table,
                          const LensAberration& lens,
                          BokehRunCache& cache,
                          const ZDefocusSlice& slice,
                          const std::pair<double, double>& r,
                          int group,
                          int i,
                          int j,
                          const std::function<bool()>& cancelled)
{
    return tracedRuns(table, lens, params, context, cache, tracedCocAtInfinity(params), slice.shapeCoc(), slice.shapeScale, r, group, i, j, cancelled);
}

BokehRunCache::Dense
ZDefocus::tracedSliceDense(const ZDefocusParams& params,
                           const PassContext& context,
                           const LensTrace::LensTable& table,
                           const LensAberration& lens,
                           BokehRunCache& cache,
                           const ZDefocusSlice& slice,
                           const std::pair<double, double>& r,
                           int group,
                           int i,
                           int j,
                           const std::function<bool()>& cancelled)
{
    return tracedDense(table, lens, params, context, cache, tracedCocAtInfinity(params), slice.shapeCoc(), slice.shapeScale, r, group, i, j, cancelled);
}

namespace {

/**
 * @brief Against bokehGatherRow()'s run read per pixel, what BokehKernel::tracedQuantised() takes
 * per tap of the kernel it rounds: each of its ladders makes a few candidates, each a few passes
 * over the taps, and checks one or two for their moments and harmonics, about thirty passes in all.
 **/
const double kTracedQuantiseCostPerTap = 32.;

// The fewest planes a group's gather reads, its weights and one channel, over which a kernel's
// rounding is shared: the most that rounding can add per pixel and plane.
const double kTracedGatherPlanes = 2.;

} // anon namespace

bool
ZDefocus::tracedGathersByFft(const LensAberration& lens,
                             int formatWidth,
                             int formatHeight,
                             int capX,
                             int capY,
                             const std::function<BokehRunCache::Dense()>& dense,
                             const std::function<BokehRunCache::Runs()>& runs)
{
    const int cellWidth = std::max(1, lens.columnStart(1) - lens.columnStart(0));
    const int cellHeight = std::max(1, lens.rowStart(1) - lens.rowStart(0));
    // The blend spans kLensBlendBand cells past each of the cell's edges.
    const int w = std::min(formatWidth, (int)std::ceil((1. + 2. * kLensBlendBand) * cellWidth));
    const int h = std::min(formatHeight, (int)std::ceil((1. + 2. * kLensBlendBand) * cellHeight));
    const int spill = std::max(0, std::min(cellHeight, (h - cellHeight + 1) / 2));
    // LensAberration::bands() cuts the cell rows into bands of at least kMinBandRows rows, and a
    // cell's blend is gathered apart in each band it reaches: the cells at a band's edges in two
    // pieces, or three when the band is one cell row, the cells inside it in one.
    const int bandCells = lens.hasCatEye() ? std::max(1, (kMinBandRows + cellHeight - 1) / cellHeight) : 0;
    // Per pixel and plane of a cell's blend, with the gather's moves on top.
    const auto fftCost = [&](int haloX, int haloY, int moveX, int moveY) {
        const int mw = w + std::max(0, moveX);
        const auto piece = [&](int rows) {
            return (rows > 0) ? bokehFftRectCost(mw, rows + std::max(0, moveY), haloX, haloY) : 0.;
        };
        double total = 0.;
        if (bandCells == 0) {
            total = piece(h);
        } else if (bandCells == 1) {
            total = piece(cellHeight) + 2. * piece(spill);
        } else {
            const double edges = 2. * (piece(cellHeight + spill) + piece(spill));
            const double inside = (bandCells - 2) * piece(h);
            total = (edges + inside) / bandCells;
        }

        return total / ((double)w * h);
    };
    // Per pixel and plane of a cell's blend, rounding a kernel of taps.
    const auto rounding = [&](double taps) {
        return kTracedQuantiseCostPerTap * taps / ((double)w * h * kTracedGatherPlanes);
    };
    const double capTaps = (2. * capX + 1.) * (2. * capY + 1.);
    if (!ZDefocus::useFftGather(capTaps + rounding(capTaps), fftCost(capX, capY, 0, 0))) {
        return false;
    }
    if (ZDefocus::fftMode() == ZDefocusFftMode::Always) {
        return true;
    }
    const BokehRunCache::Dense kernel = dense();
    if (!kernel) {
        return false;
    }
    const double fft = fftCost(kernel->haloX, kernel->haloY, kernel->centre.hiX - kernel->centre.loX, kernel->centre.hiY - kernel->centre.loY);
    const int width = kernel->width();
    std::size_t rows = 0;
    std::size_t taps = 0;
    for (std::size_t r = 0; r * (std::size_t)width < kernel->weights.size(); ++r) {
        const std::size_t before = taps;
        for (int x = 0; x < width; ++x) {
            taps += (kernel->weights[r * (std::size_t)width + (std::size_t)x] != 0.f) ? 1 : 0;
        }
        rows += (taps > before) ? 1 : 0;
    }
    const double rounded = rounding((double)taps);
    // Every row with a weight has a run, and no run is shorter than one weight.
    if (ZDefocus::useFftGather((double)rows + rounded, fft)) {
        return true;
    }
    if (!ZDefocus::useFftGather((double)taps + rounded, fft)) {
        return false;
    }
    const BokehRunCache::Runs built = runs();

    return built && ZDefocus::useFftGather((double)built->size() + rounded, fft);
} // tracedGathersByFft

namespace {

/**
 * @brief The work buffer's floats ahead of the FFT and run gathers' scratch, in its order: the
 * slice table, the composite, the tiles, the FFT gathers' sums, the open group's sums, the
 * boosted source, the samples, the unmixed colours, the flood, the fill, the holes' rows and
 * bounds, the block prefixes and the block totals.
 **/
struct ZDefocusGpuWorkLayout {
    uint64_t tableFloats = 0;
    uint64_t accFloats = 0;
    uint64_t tileFloats = 0;
    uint64_t tileOffset = 0;
    uint64_t groupAccFloats = 0;
    uint64_t slotFloats = 0;
    uint64_t sampleFloats = 0;
    uint64_t colourFloats = 0;
    uint64_t floodFloats = 0;
    uint64_t fillFloats = 0;
    uint64_t boxFloats = 0;
    uint64_t localFloats = 0;
    uint64_t totalFloats = 0;
    uint64_t fftSumsOffset = 0;
    uint64_t fftSumsFloats = 0;
    uint64_t groupAccOffset = 0;
    uint64_t slotOffset = 0;
    uint64_t sampleOffset = 0;
    uint64_t colourOffset = 0;
    uint64_t floodOffset = 0;
    uint64_t fillOffset = 0;
    uint64_t boxOffset = 0;
    uint64_t localOffset = 0;
    uint64_t totalOffset = 0;

    uint64_t end() const { return totalOffset + totalFloats; }
};

/**
 * @brief The NATRON_ZDEFOCUS_STATS line of one GPU recording of a gather, written as it goes out
 * of scope so that every return reports: whether it recorded, else why the frame falls back to
 * the CPU, and its kernel build.
 **/
struct ZDefocusGpuStatsLine {
    bool active = false;
    bool ok = false;
    const char* reason = "record";
    const char* lens = "plain";
    StatsClock::time_point started = StatsClock::now();
    int width = 0;
    int height = 0;
    std::size_t slices = 0;
    uint64_t kernels = 0;
    uint64_t sampled = 0;
    uint64_t runs = 0;
    uint64_t maxKernelRuns = 0;
    uint64_t maxSliceRuns = 0;
    uint64_t estimateBytes = 0;
    uint64_t limitBytes = 0;
    double buildMs = 0.;
    uint64_t commandBuffers = 0;
    uint64_t batchWork = 0;
    std::size_t fftSlices = 0;
    uint64_t fftCells = 0;
    // The slices with a traced cell kept, and those cells, by FFT or runs.
    std::size_t occupiedSlices = 0;
    uint64_t occupiedCells = 0;
    uint64_t fftBlocks = 0;
    uint64_t fftBuilds = 0;
    uint64_t fftPieces = 0;
    uint64_t fftBatches = 0;
    uint64_t fftBytes = 0;
    uint64_t hostKernels = 0;
    uint64_t probeKernels = 0;
    uint64_t workEstimateBytes = 0;
    uint64_t thinnestWorkEstimateBytes = 0;
    // What the recording asked the device's scratch for, and what gpuScratchBytes() expects of it.
    uint64_t scratchBytes = 0;
    uint64_t scratchEstimateBytes = 0;
    uint64_t roundedKernels = 0;
    // A bit per rounding variant recorded, in kGpuRoundVariantNames' order.
    unsigned roundVariants = 0;
    std::vector<ZDefocusSliceChoice> choices;

    std::string roundVariantNames() const
    {
        static const char* const kGpuRoundVariantNames[6] = { "fast_f64", "fast_f32", "accurate_f64", "accurate_f32", "exact_f64", "exact_f32" };
        std::string names;
        for (int v = 0; v < 6; ++v) {
            if (roundVariants & (1u << v)) {
                names += names.empty() ? "" : ",";
                names += kGpuRoundVariantNames[v];
            }
        }

        return names;
    }

    ~ZDefocusGpuStatsLine()
    {
        {
            const std::lock_guard<std::mutex> lock(lastFftStatsMutex);
            lastGpuFallbackSeen = ok ? std::string() : std::string(reason);
            lastGpuFftCellsSeen = ok ? fftCells : 0;
            lastGpuOccupiedSlicesSeen = ok ? occupiedSlices : 0;
            lastGpuOccupiedCellsSeen = ok ? occupiedCells : 0;
            lastGpuFftBuildsSeen = ok ? fftBuilds : 0;
            lastGpuFftKernelPiecesSeen = ok ? fftPieces : 0;
            lastGpuFftBlocksSeen = ok ? fftBlocks : 0;
            lastGpuFftBatchesSeen = ok ? fftBatches : 0;
            lastGpuHostKernelsSeen = hostKernels;
            lastGpuProbeKernelsSeen = probeKernels;
            lastGpuWorkEstimateSeen = workEstimateBytes;
            lastGpuThinnestWorkEstimateSeen = thinnestWorkEstimateBytes;
            lastGpuScratchSeen = scratchBytes;
            lastGpuScratchEstimateSeen = scratchEstimateBytes;
            lastGpuRoundedKernelsSeen = ok ? roundedKernels : 0;
            lastGpuRoundVariantSeen = ok ? roundVariantNames() : std::string();
            lastGpuSliceChoicesSeen = ok ? choices : std::vector<ZDefocusSliceChoice>();
        }
        if (!active) {
            return;
        }
        const std::string variants = roundVariantNames();
        char line[1536];
        std::snprintf(line, sizeof(line),
                      "zdefocus device=gpu ok=%d fallback=%s lens=%s window=%dx%d slices=%zu kernels=%llu sampled=%llu runs=%llu max_kernel_runs=%llu "
                      "max_slice_runs=%llu estimate_bytes=%llu limit_bytes=%llu command_buffers=%llu batch_work=%llu fft_slices=%zu fft_cells=%llu occupied_slices=%zu occupied_cells=%llu fft_blocks=%llu "
                      "fft_builds=%llu fft_pieces=%llu fft_batches=%llu fft_bytes=%llu host_kernels=%llu probe_kernels=%llu gpu_rounded_kernels=%llu round_variant=%s work_estimate_bytes=%llu scratch_bytes=%llu scratch_estimate_bytes=%llu build_ms=%.3f record_ms=%.3f",
                      ok ? 1 : 0, ok ? "none" : reason, lens, width, height, slices, (unsigned long long)kernels, (unsigned long long)sampled,
                      (unsigned long long)runs, (unsigned long long)maxKernelRuns, (unsigned long long)maxSliceRuns, (unsigned long long)estimateBytes,
                      (unsigned long long)limitBytes, (unsigned long long)commandBuffers, (unsigned long long)batchWork, fftSlices, (unsigned long long)fftCells,
                      occupiedSlices, (unsigned long long)occupiedCells, (unsigned long long)fftBlocks, (unsigned long long)fftBuilds, (unsigned long long)fftPieces, (unsigned long long)fftBatches, (unsigned long long)fftBytes, (unsigned long long)hostKernels, (unsigned long long)probeKernels, (unsigned long long)roundedKernels, variants.empty() ? "none" : variants.c_str(), (unsigned long long)workEstimateBytes, (unsigned long long)scratchBytes, (unsigned long long)scratchEstimateBytes, buildMs, millisecondsSince(started));
        writeStatsLine(line);
    }
};

#ifdef NATRON_HAVE_GPU
const char*
zdefocusKernelName(gpu::GpuKernelId kernel)
{
    switch (kernel) {
    case gpu::GpuKernelId::zdefocus_load:
        return "load";
    case gpu::GpuKernelId::zdefocus_load_f64:
        return "load_f64";
    case gpu::GpuKernelId::zdefocus_edges:
        return "edges";
    case gpu::GpuKernelId::zdefocus_unmix:
        return "unmix";
    case gpu::GpuKernelId::zdefocus_edge_split:
        return "edge_split";
    case gpu::GpuKernelId::zdefocus_focal:
        return "focal";
    case gpu::GpuKernelId::zdefocus_debug:
        return "debug";
    case gpu::GpuKernelId::zdefocus_groups:
        return "groups";
    case gpu::GpuKernelId::zdefocus_holes:
        return "holes";
    case gpu::GpuKernelId::zdefocus_box:
        return "box";
    case gpu::GpuKernelId::zdefocus_seed:
        return "seed";
    case gpu::GpuKernelId::zdefocus_flood:
        return "flood";
    case gpu::GpuKernelId::zdefocus_fill:
        return "fill";
    case gpu::GpuKernelId::zdefocus_blocks:
        return "blocks";
    case gpu::GpuKernelId::zdefocus_needed:
        return "needed";
    case gpu::GpuKernelId::zdefocus_composite:
        return "composite";
    case gpu::GpuKernelId::zdefocus_finish:
        return "finish";
    case gpu::GpuKernelId::zdefocus_fft_stage:
        return "fft_stage";
    case gpu::GpuKernelId::zdefocus_fft_kernel:
        return "fft_kernel";
    case gpu::GpuKernelId::zdefocus_fft_blend:
        return "fft_blend";
    case gpu::GpuKernelId::zdefocus_runs_blend:
        return "runs_blend";
    case gpu::GpuKernelId::zdefocus_round_fast:
        return "round_fast";
    case gpu::GpuKernelId::zdefocus_round_fast_f64:
        return "round_fast_f64";
    case gpu::GpuKernelId::zdefocus_round_accurate:
        return "round_accurate";
    case gpu::GpuKernelId::zdefocus_round_accurate_f64:
        return "round_accurate_f64";
    case gpu::GpuKernelId::zdefocus_fft_split:
        return "fft_split";
    case gpu::GpuKernelId::zdefocus_fft_multiply:
        return "fft_multiply";
    case gpu::GpuKernelId::zdefocus_fft_lines_64:
        return "fft_lines_64";
    case gpu::GpuKernelId::zdefocus_fft_lines_80:
        return "fft_lines_80";
    case gpu::GpuKernelId::zdefocus_fft_lines_96:
        return "fft_lines_96";
    case gpu::GpuKernelId::zdefocus_fft_lines_128:
        return "fft_lines_128";
    case gpu::GpuKernelId::zdefocus_fft_lines_160:
        return "fft_lines_160";
    case gpu::GpuKernelId::zdefocus_fft_lines_192:
        return "fft_lines_192";
    case gpu::GpuKernelId::zdefocus_fft_lines_256:
        return "fft_lines_256";
    case gpu::GpuKernelId::zdefocus_fft_lines_320:
        return "fft_lines_320";
    case gpu::GpuKernelId::zdefocus_fft_lines_384:
        return "fft_lines_384";
    case gpu::GpuKernelId::zdefocus_fft_lines_512:
        return "fft_lines_512";
    case gpu::GpuKernelId::zdefocus_fft_lines_640:
        return "fft_lines_640";
    case gpu::GpuKernelId::zdefocus_fft_lines_768:
        return "fft_lines_768";
    case gpu::GpuKernelId::zdefocus_fft_lines_1024:
        return "fft_lines_1024";
    case gpu::GpuKernelId::zdefocus_traced_cells:
        return "traced_cells";
    case gpu::GpuKernelId::zdefocus_traced_lookup:
        return "traced_lookup";
    case gpu::GpuKernelId::zdefocus_traced_build:
        return "traced_build";
    case gpu::GpuKernelId::zdefocus_traced_list:
        return "traced_list";
    case gpu::GpuKernelId::zdefocus_traced_mesh_sums:
        return "traced_mesh_sums";
    case gpu::GpuKernelId::zdefocus_traced_mesh_pass:
        return "traced_mesh_pass";
    case gpu::GpuKernelId::zdefocus_traced_mesh_splat:
        return "traced_mesh_splat";
    case gpu::GpuKernelId::zdefocus_traced_mesh_finish:
        return "traced_mesh_finish";
    default:
        break;
    }

    return "other";
}

/**
 * @brief NATRON_ZDEFOCUS_STATS lines of one GPU recording as it goes: host phases, and per
 * command buffer its dispatches by kernel, its first, last and widest, each with its thread
 * counts and slice. All are written before the frame is submitted, so a frame that never
 * finishes leaves in the log what each of its command buffers holds.
 **/
struct ZDefocusGpuTrace {
    bool active = false;
    const gpu::GpuRecordContext* ctx = nullptr;
    StatsClock::time_point started = StatsClock::now();
    std::size_t batch = 0;
    uint64_t dispatches = 0;
    uint64_t widestThreads = 0;
    std::map<std::string, uint64_t> kernels;
    std::string first;
    std::string last;
    std::string widest;

    ZDefocusGpuTrace(bool on,
                     const gpu::GpuRecordContext& context)
        : active(on)
        , ctx(&context)
    {
    }

    ZDefocusGpuTrace(const ZDefocusGpuTrace&) = delete;
    ZDefocusGpuTrace& operator=(const ZDefocusGpuTrace&) = delete;

    ~ZDefocusGpuTrace()
    {
        flush();
        phase("recorded");
    }

    void phase(const std::string& what) const
    {
        if (!active) {
            return;
        }
        char line[160];
        std::snprintf(line, sizeof(line), "zdefocus gpu-phase ms=%.3f batch=%zu ", millisecondsSince(started), ctx->batchCount() - 1);
        writeStatsLine(std::string(line) + what);
    }

    void dispatched(gpu::GpuKernelId kernel,
                    uint32_t x,
                    uint32_t y,
                    uint32_t z,
                    long slice)
    {
        if (!active) {
            return;
        }
        const std::size_t now = ctx->batchCount() - 1;
        if (dispatches && (now != batch)) {
            flush();
        }
        batch = now;
        const char* name = zdefocusKernelName(kernel);
        ++dispatches;
        ++kernels[name];
        char where[128];
        std::snprintf(where, sizeof(where), "%s:%ux%ux%u:slice%ld", name, x, y, z, slice);
        if (first.empty()) {
            first = where;
        }
        last = where;
        const uint64_t threads = (uint64_t)x * y * z;
        if (widest.empty() || (threads > widestThreads)) {
            widestThreads = threads;
            widest = where;
        }
    }

    void flush()
    {
        if (!active || !dispatches) {
            return;
        }
        std::string counts;
        for (const std::pair<const std::string, uint64_t>& k : kernels) {
            counts += (counts.empty() ? "" : ",") + k.first + "*" + std::to_string(k.second);
        }
        char line[160];
        std::snprintf(line, sizeof(line), "zdefocus gpu-batch index=%zu ms=%.3f dispatches=%llu ", batch, millisecondsSince(started), (unsigned long long)dispatches);
        writeStatsLine(std::string(line) + "first=" + first + " last=" + last + " widest=" + widest + " kernels=" + counts);
        dispatches = 0;
        widestThreads = 0;
        kernels.clear();
        first.clear();
        last.clear();
        widest.clear();
    }
};

// The phases ZDefocusGpuPhaseTimes splits a recording's device time into, in its line's order.
enum class ZDefocusGpuPhase : unsigned char {
    FftSpectrum,
    FftBlocks,
    FftBlend,
    TracedLookup,
    TracedBuild,
    TracedMeshSums,
    TracedMeshSplat,
    Round,
    RunsBlend,
    Gather,
    Other,
    Count
};

const char* const kZDefocusGpuPhaseNames[(int)ZDefocusGpuPhase::Count] = { "fft_spectrum", "fft_blocks", "fft_blend", "traced_lookup", "traced_build", "traced_mesh_sums", "traced_mesh_splat", "round", "runs_blend", "gather", "other" };

ZDefocusGpuPhase
zdefocusGpuPhase(gpu::GpuKernelId kernel)
{
    switch (kernel) {
    case gpu::GpuKernelId::zdefocus_fft_kernel:
    case gpu::GpuKernelId::zdefocus_fft_split:
        return ZDefocusGpuPhase::FftSpectrum;
    case gpu::GpuKernelId::zdefocus_fft_stage:
    case gpu::GpuKernelId::zdefocus_fft_multiply:
        return ZDefocusGpuPhase::FftBlocks;
    case gpu::GpuKernelId::zdefocus_fft_blend:
        return ZDefocusGpuPhase::FftBlend;
    case gpu::GpuKernelId::zdefocus_traced_cells:
    case gpu::GpuKernelId::zdefocus_traced_lookup:
        return ZDefocusGpuPhase::TracedLookup;
    case gpu::GpuKernelId::zdefocus_traced_build:
        return ZDefocusGpuPhase::TracedBuild;
    case gpu::GpuKernelId::zdefocus_traced_list:
    case gpu::GpuKernelId::zdefocus_traced_mesh_sums:
        return ZDefocusGpuPhase::TracedMeshSums;
    case gpu::GpuKernelId::zdefocus_traced_mesh_pass:
    case gpu::GpuKernelId::zdefocus_traced_mesh_splat:
    case gpu::GpuKernelId::zdefocus_traced_mesh_finish:
        return ZDefocusGpuPhase::TracedMeshSplat;
    case gpu::GpuKernelId::zdefocus_round_fast:
    case gpu::GpuKernelId::zdefocus_round_fast_f64:
    case gpu::GpuKernelId::zdefocus_round_accurate:
    case gpu::GpuKernelId::zdefocus_round_accurate_f64:
        return ZDefocusGpuPhase::Round;
    case gpu::GpuKernelId::zdefocus_runs_blend:
        return ZDefocusGpuPhase::RunsBlend;
    case gpu::GpuKernelId::zdefocus_composite:
        return ZDefocusGpuPhase::Gather;
    default:
        return ZDefocusGpuPhase::Other;
    }
}

/**
 * @brief The device's time per phase of one GPU recording of a gather, for NATRON_ZDEFOCUS_STATS
 * and ZDefocus::setGpuPhaseTimes(). A timestamp goes in wherever the phase changes, so each
 * phase's time is the sum of its stretches. The recording holds it, and it reads the stamps as
 * it is released, once the device has run the work: it never waits for them, and a recording
 * whose work did not all run reports nothing.
 **/
struct ZDefocusGpuPhaseTimes {
    static constexpr uint32_t kPoolQueries = 4096;

    gpu::GpuDevice* device = nullptr;
    double periodNs = 1.;
    uint64_t mask = ~0ull;
    bool writeLine = false;
    bool broken = false;
    bool finished = false;
    std::string where;
    std::vector<VkQueryPool> pools;
    // The phase of the stretch after each stamp but the last.
    std::vector<ZDefocusGpuPhase> phases;
    uint32_t stamps = 0;

    ZDefocusGpuPhaseTimes() = default;
    ZDefocusGpuPhaseTimes(const ZDefocusGpuPhaseTimes&) = delete;
    ZDefocusGpuPhaseTimes& operator=(const ZDefocusGpuPhaseTimes&) = delete;

    // Null when neither stats nor a test ask for the times, or the compute queue keeps no timestamps.
    static std::shared_ptr<ZDefocusGpuPhaseTimes> create(gpu::GpuDevice& device,
                                                         bool stats,
                                                         std::string where)
    {
        if (!stats && !gpuPhaseTimesOn.load(std::memory_order_relaxed)) {
            return std::shared_ptr<ZDefocusGpuPhaseTimes>();
        }
        uint32_t n = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(device.physicalDevice(), &n, nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(device.physicalDevice(), &n, families.data());
        const uint32_t family = device.queueFamily(gpu::QueueKind::Compute);
        const uint32_t validBits = (family < n) ? families[family].timestampValidBits : 0u;
        if (validBits == 0) {
            return std::shared_ptr<ZDefocusGpuPhaseTimes>();
        }
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(device.physicalDevice(), &props);
        auto times = std::make_shared<ZDefocusGpuPhaseTimes>();
        times->device = &device;
        times->periodNs = props.limits.timestampPeriod;
        times->mask = (validBits >= 64) ? ~0ull : ((1ull << validBits) - 1);
        times->writeLine = stats;
        times->where = std::move(where);

        return times;
    }

    void stamp(gpu::GpuRecordContext& ctx)
    {
        if (broken) {
            return;
        }
        if (stamps / kPoolQueries == pools.size()) {
            VkQueryPoolCreateInfo qi { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
            qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qi.queryCount = kPoolQueries;
            VkQueryPool pool = VK_NULL_HANDLE;
            if (vkCreateQueryPool(device->device(), &qi, nullptr, &pool) != VK_SUCCESS) {
                broken = true;

                return;
            }
            pools.push_back(pool);
            ctx.resetQueries(pool, 0, kPoolQueries);
        }
        ctx.writeTimestamp(pools.back(), stamps % kPoolQueries);
        ++stamps;
    }

    // Before a dispatch of `phase`.
    void mark(gpu::GpuRecordContext& ctx,
              ZDefocusGpuPhase phase)
    {
        if (finished || (!phases.empty() && (phases.back() == phase))) {
            return;
        }
        stamp(ctx);
        if (!broken) {
            phases.push_back(phase);
        }
    }

    // After the recording's last dispatch.
    void finish(gpu::GpuRecordContext& ctx)
    {
        if (finished || phases.empty()) {
            return;
        }
        stamp(ctx);
        finished = !broken;
    }

    ~ZDefocusGpuPhaseTimes()
    {
        std::vector<uint64_t> ticks;
        bool available = finished && (phases.size() + 1 == stamps);
        for (std::size_t p = 0; available && (p < pools.size()); ++p) {
            const uint32_t count = std::min<uint32_t>(kPoolQueries, stamps - (uint32_t)p * kPoolQueries);
            std::vector<uint64_t> words(2 * (std::size_t)count);
            const VkResult r = vkGetQueryPoolResults(device->device(), pools[p], 0, count, words.size() * sizeof(uint64_t), words.data(), 2 * sizeof(uint64_t),
                                                     VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
            for (uint32_t q = 0; available && (q < count); ++q) {
                available = (r == VK_SUCCESS) && (words[2 * (std::size_t)q + 1] != 0);
                ticks.push_back(words[2 * (std::size_t)q]);
            }
        }
        for (VkQueryPool pool : pools) {
            vkDestroyQueryPool(device->device(), pool, nullptr);
        }
        if (!available) {
            return;
        }
        double ms[(int)ZDefocusGpuPhase::Count] = {};
        double total = 0.;
        for (std::size_t i = 0; i < phases.size(); ++i) {
            const double stretch = (double)((ticks[i + 1] - ticks[i]) & mask) * periodNs * 1e-6;
            ms[(int)phases[i]] += stretch;
            total += stretch;
        }
        std::vector<std::pair<std::string, double>> times;
        std::string line = "zdefocus gpu-time " + where + " stamps=" + std::to_string(stamps);
        char field[64];
        std::snprintf(field, sizeof(field), " gpu_total_ms=%.3f", total);
        line += field;
        for (int p = 0; p < (int)ZDefocusGpuPhase::Count; ++p) {
            times.emplace_back(kZDefocusGpuPhaseNames[p], ms[p]);
            std::snprintf(field, sizeof(field), " gpu_%s_ms=%.3f", kZDefocusGpuPhaseNames[p], ms[p]);
            line += field;
        }
        times.emplace_back("total", total);
        {
            const std::lock_guard<std::mutex> lock(lastFftStatsMutex);
            lastGpuPhaseTimesSeen = std::move(times);
        }
        if (writeLine) {
            writeStatsLine(line);
        }
    }
};

// zdefocus_fft.slang's push constants and flags.
struct ZDefocusFftGpuParams {
    uint32_t lines = 0;
    uint32_t offset = 0;
    uint32_t lineStride = 0;
    uint32_t elemStride = 0;
    uint32_t flags = 0;
    float scale = 1.f;
    uint32_t realOffsetA = 0;
    uint32_t realOffsetB = 0;
    uint32_t realStride = 0;
    uint32_t realWidth = 0;
    uint32_t realHeight = 0;
    uint32_t nx = 0;
    uint32_t ny = 0;
    uint32_t auxOffset = 0;
    uint32_t auxPlaneStride = 0;
    uint32_t guardOffset = 0;
    uint32_t guardMark = 0;
    uint32_t slabFloats = 0;
};
static_assert(sizeof(ZDefocusFftGpuParams) == 72);
const uint32_t kGpuFftInverse = 1;
const uint32_t kGpuFftLoadReal = 2;
const uint32_t kGpuFftStoreReal = 4;
const uint32_t kGpuFftHasB = 8;
// zdefocus_fft.slang's kSharedKernel: the kernel's passes run for the first block of each cell
// piece only, and the multiply reads that block's spectrum.
const uint32_t kGpuFftSharedKernel = 16;
// zdefocus.slang's record of one FFT block, and the header of a batch of them: its blocks, then
// the output rect, from the output's origin, that their blends cover.
const std::size_t kGpuFftRecordWords = 25;
const std::size_t kGpuFftBatchWords = 5;
// zdefocus_runs_blend's record of one run build, kRunsRecordWords of zdefocus.slang.
const std::size_t kGpuRunsRecordWords = 11;
// zdefocus.slang's kFftMaxSlabs: the most blocks one batch's dispatches transform side by side.
const uint32_t kGpuFftMaxSlabs = 64;
// What one batch's slabs may take when every block of it is transformed at once.
const uint64_t kGpuFftSlabBytes = 256ull << 20;
// How many times its blocks' blends a batch's blend may try, every block at every pixel of the rect
// they cover: blocks of cells spread along a row are tried mostly where they add nothing.
const uint64_t kGpuFftBlendSpread = 8;
// zdefocus_traced.slang's lookup of one kernel, and the threads it takes.
const uint32_t kTracedLookupFloats = 17 + 2 * LensTrace::TracedKernel::kMaxRings + 2 * LensTrace::RimOutline::kSamples
    + 6 * LensTrace::TracedKernel::kMeshMax * LensTrace::TracedKernel::kMeshMax;
const uint32_t kTracedLookupThreads = 1 + TracedGpu::kMeshMax * TracedGpu::kMeshMax;
// The spot mesh samples past which the device leaves a kernel to the host.
const uint64_t kTracedMeshSampleBudget = 1ull << 24;

// One cell of a slice's FFT gather: its held column and row, the output rect from the output's
// origin its blend writes, and the blocks of transform size nx x ny tiling, from (x1, y1) in domain
// pixels, every pixel the blend can move a pixel of that rect to. Its kernel is convolved in
// pieces of up to pieceWidth x pieceHeight taps, pieceColumns x pieceRows of them, each block once
// per piece: as the gather is linear, the pieces' blends add up to the whole kernel's.
struct GpuFftCell {
    uint32_t heldI = 0;
    uint32_t heldJ = 0;
    RectI blend;
    int nx = 0;
    int ny = 0;
    int x1 = 0;
    int y1 = 0;
    int columns = 0;
    int rows = 0;
    int blockWidth = 0;
    int blockHeight = 0;
    int pieceColumns = 1;
    int pieceRows = 1;
    int pieceWidth = 0;
    int pieceHeight = 0;

    int pieces() const { return pieceColumns * pieceRows; }
};

// The first tap, from the kernel's centre, and the taps of piece `index` along an axis of a kernel
// capped at cap, cut into pieces of piece taps.
void
gpuFftPiece(int cap,
            int piece,
            int index,
            int* first,
            int* taps)
{
    *first = index * piece - cap;
    *taps = std::min(piece, cap - *first + 1);
}

// One block of an FFT gather: its cell, of the job's, the piece of the cell's kernel and the block
// of the cell's blocks, row by row.
struct GpuFftSlabRef {
    std::size_t cell = 0;
    int piece = 0;
    int block = 0;
};

// The floats of one block's scratch from its base, each float2 run at an even float: the word that
// holds the slice's mark while the block's cell is wanted, which the transforms check, and the one
// that names the batch's block holding the cell piece's kernel spectrum; the planes,
// which the kernel's piece takes before the layer does; the packed spectrum; and the kernel piece's
// half spectrum.
struct GpuFftSlab {
    uint64_t planes = 0;
    uint64_t spec = 0;
    uint64_t aux = 0;
    uint64_t floats = 0;
};

GpuFftSlab
gpuFftSlab(int nx,
           int ny,
           uint32_t planes)
{
    const auto evenFloats = [](uint64_t v) { return (v + 1) & ~(uint64_t)1; };
    const uint64_t points = (uint64_t)nx * (uint64_t)ny;
    GpuFftSlab slab;
    slab.planes = 2;
    slab.spec = evenFloats(slab.planes + (uint64_t)planes * points);
    slab.aux = evenFloats(slab.spec + 2 * points);
    slab.floats = evenFloats(slab.aux + 2 * ((uint64_t)nx / 2 + 1) * (uint64_t)ny);

    return slab;
}

// Consecutive blocks of one build whose passes take the same sizes, each pass recorded once for all
// of them, block after block along the dispatch's z: slabs from `first` of the build's, the meta
// index of their header, and the output rect their blends cover, from the output's origin.
struct GpuFftBatch {
    std::size_t first = 0;
    uint32_t count = 0;
    std::size_t header = 0;
    uint32_t heldJ = 0;
    int nx = 0;
    int ny = 0;
    int pieceWidth = 0;
    int pieceHeight = 0;
    int inWidth = 0;
    int inHeight = 0;
    GpuFftSlab slab;
    RectI blend;
    uint64_t blendArea = 0;
};

// One traced build of an FFT or run gather: its held rows from row0, the kernels' layout for those
// rows alone, the cells, of the job's, from cellsBegin to cellsEnd, whose blends read it, those of
// held rows ownRow0 to ownRow1 - 1, and their blocks in order, in batches. A run gather's build
// rounds its kernels into run slots from runOffset of its region, and its blend covers blend, from
// the output's origin, with the meta record at runsRecord.
struct GpuFftBuild {
    uint32_t row0 = 0;
    uint32_t rows = 0;
    uint32_t ownRow0 = 0;
    uint32_t ownRow1 = 0;
    std::size_t cellsBegin = 0;
    std::size_t cellsEnd = 0;
    TracedGpu::Layout layout;
    std::vector<GpuFftSlabRef> slabs;
    std::vector<GpuFftBatch> batches;
    uint64_t runOffset = 0;
    RectI blend;
    std::size_t runsRecord = 0;

    uint32_t count(uint32_t columns) const { return columns * rows; }
};

// An FFT line pass's butterflies, the work each such pass is charged.
uint64_t
gpuFftLinesWork(int n,
                uint32_t lines)
{
    return (uint64_t)n * (uint64_t)lines * (uint64_t)std::log2((double)n);
}

// The FFT gather of one slice's kernels of one channel group: the traced build's record and
// queries for its grid's held cells, the cells its blend writes, and the builds that give them
// their kernels.
struct GpuFftGroup {
    std::size_t slice = 0;
    int group = 0;
    std::size_t grid = 0;
    int capX = 0;
    int capY = 0;
    // The weights' plane and one per channel of the group.
    uint32_t planes = 1;
    uint32_t count = 0;
    uint32_t columns = 0;
    uint32_t rows = 0;
    TracedGpu::Layout layout;
    std::vector<uint32_t> record;
    std::vector<float> queries;
    std::vector<GpuFftCell> cells;
    std::vector<GpuFftBuild> builds;
    // A run gather's: the run slot's words, the rounding entry and flags, and the runs of the
    // host's probe kernel, 0 when it built none.
    bool runs = false;
    uint32_t runStride = 0;
    gpu::GpuKernelId roundKernel = gpu::GpuKernelId::zdefocus_round_fast;
    uint32_t roundFlags = 0;
    unsigned roundVariant = 0;
    uint64_t probeRuns = 0;
    // With ZDefocus::setGpuRoundProbes(), the CPU's half of each held cell's probe.
    std::vector<ZDefocusRoundProbe> roundProbes;
};

// What one traced build may hold per job when no test sets it: enough rows that the neighbours
// each build adds stay a small share of it, and a working set that does not grow with the window.
const uint64_t kGpuFftBuildBytes = 256ull << 20;

/// What one traced build may hold per job on a device whose scratch buffers hold at most maxScratchBytes.
uint64_t
gpuFftBuildBudgetFor(uint64_t maxScratchBytes)
{
    const uint64_t budget = (ZDefocus::gpuFftBuildBudget() < UINT64_MAX) ? ZDefocus::gpuFftBuildBudget() : kGpuFftBuildBytes;

    return std::min(budget, maxScratchBytes / 4);
}

/// The most one batch's slabs may take on a device whose scratch buffers hold at most maxScratchBytes, before what the rest of the recording leaves them.
uint64_t
gpuFftSlabBudgetFor(uint64_t maxScratchBytes)
{
    return std::min(kGpuFftSlabBytes, maxScratchBytes / 4);
}

// A traced kernel's floats in a build: its mask entry, slot, spot mesh scratch and list entry, its
// lookup and its query.
uint64_t
gpuFftKernelFloats(uint32_t slotStride)
{
    return 2 + (uint64_t)slotStride + TracedGpu::kMeshHeaderFloats + (uint64_t)TracedGpu::kMeshParts * TracedGpu::kMeshPartFloats + kTracedLookupFloats
        + (uint64_t)TracedGpuQuery::kQueryFloats;
}

/**
 * @brief Splits job's traced build into runs of whole held rows within budget bytes: each
 * build's cells are those of consecutive rows, and it holds as well the row either side, whose
 * kernels' centres the blend reads. A build starts at its first cell's row and ends past its last
 * cell's, so that rows no cell blends are not built, and holds all of them when that fits. False
 * when one of them is past what a binding reaches.
 **/
bool
planGpuFftBuilds(const TracedGpu::Slice& slice,
                 uint64_t budget,
                 GpuFftGroup* job)
{
    const uint64_t kernelFloats = gpuFftKernelFloats(job->layout.slotStride) + job->runStride;
    const uint64_t perRow = std::max<uint64_t>(1, kernelFloats * job->columns);
    const uint64_t budgetFloats = budget / sizeof(float);
    const uint64_t fit = (budgetFloats > job->layout.maskOffset) ? (budgetFloats - job->layout.maskOffset) / perRow : 0;
    const uint32_t buildRows = (uint32_t)std::min<uint64_t>(job->rows, std::max<uint64_t>(3, fit));
    job->builds.clear();
    std::size_t c = 0;
    uint32_t r0 = 0;
    while ((r0 < job->rows) && (c < job->cells.size())) {
        r0 = std::max(r0, job->cells[c].heldJ);
        const uint32_t b0 = (r0 > 0) ? r0 - 1 : 0;
        uint32_t r1 = job->rows;
        if (b0 + buildRows < job->rows) {
            r1 = std::max(r0 + 1, b0 + buildRows - 1);
        }
        GpuFftBuild build;
        build.row0 = b0;
        build.ownRow0 = r0;
        build.cellsBegin = c;
        while ((c < job->cells.size()) && (job->cells[c].heldJ < r1)) {
            ++c;
        }
        build.cellsEnd = c;
        if (build.cellsEnd == build.cellsBegin) {
            r0 = r1;
            continue;
        }
        r1 = std::min(r1, job->cells[c - 1].heldJ + 1);
        build.rows = std::min(job->rows, r1 + 1) - b0;
        build.ownRow1 = r1;
        r0 = r1;
        const uint64_t count = build.count(job->columns);
        if ((uint64_t)job->layout.maskOffset + count * kernelFloats + 1 > UINT32_MAX) {
            return false;
        }
        build.layout = TracedGpu::layout(slice, (std::size_t)count, job->layout.slotStride);
        if (job->runs) {
            build.runOffset = (build.layout.words + 1) & ~(uint64_t)1;
            for (std::size_t i = build.cellsBegin; i < build.cellsEnd; ++i) {
                build.blend.merge(job->cells[i].blend);
            }
        }
        job->builds.push_back(build);
    }

    return true;
}

/**
 * @brief The transform sizes, equal blocks and kernel pieces over a width x height rect whose
 * convolution by a kernel capped at capX x capY leaves each block's output clear of the
 * transform's wrap, the least transform plus blend cost over all. A kernel wider or taller than
 * the largest transform, or than maxPiece taps when that is positive, is cut into pieces.
 **/
bool
gpuFftBlocks(int width,
             int height,
             int capX,
             int capY,
             int maxPiece,
             GpuFftCell* cell)
{
    // zdefocus_fft.slang's sizes: products of 4s, at most one 2, and at most one 3 or 5.
    static const int kSizes[] = { 64, 80, 96, 128, 160, 192, 256, 320, 384, 512, 640, 768, 1024 };
    if ((width < 1) || (height < 1) || (capX < 0) || (capY < 0)) {
        return false;
    }
    double best = std::numeric_limits<double>::infinity();
    const double blendArea = (double)std::max(0, width - 2 * capX) * (double)std::max(0, height - 2 * capY);
    const int tapsX = 2 * capX + 1;
    const int tapsY = 2 * capY + 1;
    const auto fewestPieces = [maxPiece](int taps, int n) {
        const int widest = (maxPiece > 0) ? std::min(n, maxPiece) : n;

        return (taps + widest - 1) / widest;
    };
    // Each axis is sized on its own cap, so a flat kernel does not pay for a square transform as
    // wide as its long axis.
    for (int nx : kSizes) {
        const int leastX = fewestPieces(tapsX, nx);
        // More pieces widen the blocks, which pays only up to about twice the fewest. A kernel
        // one transform holds stays whole, so that its blocks, and so its rounding, do not
        // depend on the transform sizes a cut kernel could use.
        const int mostX = (leastX > 1) ? 2 * leastX + 2 : 1;
        for (int px = leastX; px <= mostX; ++px) {
            const int pieceX = (tapsX + px - 1) / px;
            if ((maxPiece > 0) && (pieceX > maxPiece)) {
                continue;
            }
            const int sideX = nx - pieceX + 1;
            if ((sideX < 1) || ((px - 1) * pieceX >= tapsX)) {
                continue;
            }
            const int columns = (width + sideX - 1) / sideX;
            for (int ny : kSizes) {
                const int leastY = fewestPieces(tapsY, ny);
                const int mostY = (leastY > 1) ? 2 * leastY + 2 : 1;
                for (int py = leastY; py <= mostY; ++py) {
                    const int pieceY = (tapsY + py - 1) / py;
                    if ((maxPiece > 0) && (pieceY > maxPiece)) {
                        continue;
                    }
                    const int sideY = ny - pieceY + 1;
                    if ((sideY < 1) || ((py - 1) * pieceY >= tapsY)) {
                        continue;
                    }
                    const int rows = (height + sideY - 1) / sideY;
                    // Each block's blend runs over the cell's whole blend rect, so many small
                    // blocks cost more than their transforms. Half the log of the points is
                    // log2 n for a square n x n.
                    const double points = (double)nx * (double)ny;
                    const double transform = points * 0.5 * std::log2(points);
                    const double pieces = (double)px * (double)py;
                    const double cost = pieces * (double)columns * rows * (transform + blendArea);
                    if (cost < best) {
                        best = cost;
                        cell->nx = nx;
                        cell->ny = ny;
                        cell->columns = columns;
                        cell->rows = rows;
                        cell->blockWidth = (width + columns - 1) / columns;
                        cell->blockHeight = (height + rows - 1) / rows;
                        cell->pieceColumns = px;
                        cell->pieceRows = py;
                        cell->pieceWidth = pieceX;
                        cell->pieceHeight = pieceY;
                    }
                }
            }
        }
    }

    return std::isfinite(best);
}

/**
 * @brief Lists each of job's builds' blocks in the order their blends add to the sums, and groups
 * consecutive ones whose passes take the same sizes into batches: at most kGpuFftMaxSlabs, slabs
 * within budget bytes, and no batched pass charged more than work, the blend's being every block
 * tried at every pixel of the rect their blends cover. A block's dispatch is the same
 * whether batched or not, and a batch's blend adds its blocks in order, so batching changes no
 * result; it spares the recording, and the device, a dispatch and barrier per block and pass.
 **/
void
planGpuFftBatches(uint64_t budget,
                  uint64_t work,
                  GpuFftGroup* job)
{
    for (GpuFftBuild& build : job->builds) {
        build.slabs.clear();
        build.batches.clear();
        uint64_t batchPass = 0;
        uint32_t batchMost = 0;
        for (std::size_t at = build.cellsBegin; at < build.cellsEnd; ++at) {
            const GpuFftCell& cell = job->cells[at];
            const GpuFftSlab slab = gpuFftSlab(cell.nx, cell.ny, job->planes);
            const uint64_t points = (uint64_t)cell.nx * (uint64_t)cell.ny;
            for (int piece = 0; piece < cell.pieces(); ++piece) {
                int pieceX = 0;
                int pieceY = 0;
                int pieceWidth = 0;
                int pieceHeight = 0;
                gpuFftPiece(job->capX, cell.pieceWidth, piece % cell.pieceColumns, &pieceX, &pieceWidth);
                gpuFftPiece(job->capY, cell.pieceHeight, piece / cell.pieceColumns, &pieceY, &pieceHeight);
                const int inWidth = cell.blockWidth + pieceWidth - 1;
                const int inHeight = cell.blockHeight + pieceHeight - 1;
                const uint64_t pass = std::max({ gpuFftLinesWork(cell.nx, (uint32_t)cell.ny), gpuFftLinesWork(cell.ny, (uint32_t)cell.nx), points,
                                                 (uint64_t)inWidth * (uint64_t)inHeight * job->planes, (uint64_t)cell.blend.area() * (uint64_t)job->planes });
                for (int block = 0; block < cell.columns * cell.rows; ++block) {
                    GpuFftBatch* open = build.batches.empty() ? nullptr : &build.batches.back();
                    const uint64_t widest = std::max(batchPass, pass);
                    RectI blend = cell.blend;
                    if (open) {
                        blend.merge(open->blend);
                    }
                    // A batch stays within a row of cells, so that its blend's rect stays near its blocks'.
                    const bool joins = open && (open->heldJ == cell.heldJ) && (open->nx == cell.nx) && (open->ny == cell.ny) && (open->pieceWidth == pieceWidth) && (open->pieceHeight == pieceHeight)
                        && (open->inWidth == inWidth) && (open->inHeight == inHeight) && (open->count < batchMost) && ((uint64_t)(open->count + 1) * widest <= work)
                        && ((uint64_t)(open->count + 1) * blend.area() <= work)
                        && ((uint64_t)(open->count + 1) * blend.area() <= kGpuFftBlendSpread * (open->blendArea + (uint64_t)cell.blend.area()));
                    if (!joins) {
                        GpuFftBatch batch;
                        batch.first = build.slabs.size();
                        batch.heldJ = cell.heldJ;
                        batch.nx = cell.nx;
                        batch.ny = cell.ny;
                        batch.pieceWidth = pieceWidth;
                        batch.pieceHeight = pieceHeight;
                        batch.inWidth = inWidth;
                        batch.inHeight = inHeight;
                        batch.slab = slab;
                        batch.blend = cell.blend;
                        build.batches.push_back(batch);
                        open = &build.batches.back();
                        batchPass = pass;
                        batchMost = (uint32_t)std::clamp<uint64_t>(budget / std::max<uint64_t>(1, slab.floats * sizeof(float)), 1, kGpuFftMaxSlabs);
                    } else {
                        batchPass = widest;
                        open->blend = blend;
                    }
                    open->count += 1;
                    open->blendArea += (uint64_t)cell.blend.area();
                    build.slabs.push_back({ at, piece, block });
                }
            }
        }
    }
}

// The lines zdefocus_fft.slang's workgroup of n points transforms side by side: its kLines.
uint32_t
gpuFftLinesPerGroup(int n)
{
    if (n <= 64) {
        return 16;
    }
    if (n <= 128) {
        return 8;
    }
    if (n <= 256) {
        return 4;
    }

    return (n <= 512) ? 2 : 1;
}

gpu::GpuKernelId
gpuFftLines(int n)
{
    switch (n) {
    case 64:
        return gpu::GpuKernelId::zdefocus_fft_lines_64;
    case 80:
        return gpu::GpuKernelId::zdefocus_fft_lines_80;
    case 96:
        return gpu::GpuKernelId::zdefocus_fft_lines_96;
    case 128:
        return gpu::GpuKernelId::zdefocus_fft_lines_128;
    case 160:
        return gpu::GpuKernelId::zdefocus_fft_lines_160;
    case 192:
        return gpu::GpuKernelId::zdefocus_fft_lines_192;
    case 256:
        return gpu::GpuKernelId::zdefocus_fft_lines_256;
    case 320:
        return gpu::GpuKernelId::zdefocus_fft_lines_320;
    case 384:
        return gpu::GpuKernelId::zdefocus_fft_lines_384;
    case 512:
        return gpu::GpuKernelId::zdefocus_fft_lines_512;
    case 640:
        return gpu::GpuKernelId::zdefocus_fft_lines_640;
    case 768:
        return gpu::GpuKernelId::zdefocus_fft_lines_768;
    default:
        break;
    }

    return gpu::GpuKernelId::zdefocus_fft_lines_1024;
}

/// What the work buffer's layout follows: the domain, the output, and the passes the recording makes.
struct ZDefocusGpuWorkShape {
    uint64_t width = 0;
    uint64_t height = 0;
    uint64_t outWidth = 0;
    uint64_t outHeight = 0;
    uint64_t haloY = 0;
    uint64_t nComps = 0;
    uint64_t groups = 0;
    uint64_t slices = 0;
    bool gathers = false;
    bool snap = false;
    bool unmix = false;
    bool fill = false;
    bool skipTiles = false;
};

/**
 * @brief The work buffer's layout for shape over outRows rows of output; fewer than shape's are a
 * strip of it, whose domain is its rows and their halo within shape's.
 **/
ZDefocusGpuWorkLayout
gpuWorkLayout(const ZDefocusGpuWorkShape& shape,
              bool sums,
              uint64_t outRows)
{
    const uint64_t width = shape.width;
    uint64_t height = shape.height;
    if (outRows < shape.outHeight) {
        height = std::min(height, outRows + 2 * shape.haloY);
    }
    const uint64_t n = shape.nComps;
    const uint64_t groups = shape.groups;
    const bool gathers = shape.gathers;
    const uint64_t pixels = width * height;
    const uint64_t nBlocks = (width + kGpuBlock - 1) / kGpuBlock;
    const uint64_t outPixels = shape.outWidth * outRows;
    const uint64_t tileColumns = shape.skipTiles ? (width + kOccupancyTile - 1) / kOccupancyTile : 0;
    const uint64_t tileRows = shape.skipTiles ? (height + kOccupancyTile - 1) / kOccupancyTile : 0;
    ZDefocusGpuWorkLayout l;
    l.tableFloats = gathers ? kGpuTableFloats * shape.slices : 0;
    l.accFloats = gathers ? outPixels * (n + groups) : 0;
    l.tileFloats = tileColumns * tileRows * (1 + groups);
    l.tileOffset = l.tableFloats + l.accFloats;
    l.groupAccFloats = l.accFloats;
    l.slotFloats = (gathers || shape.snap || shape.unmix) ? pixels * n : 0;
    l.sampleFloats = (gathers || shape.snap || shape.unmix) ? pixels * kGpuSampleFloats : 0;
    l.colourFloats = shape.unmix ? 2 * pixels * n : 0;
    l.floodFloats = shape.fill ? 2 * pixels : 0;
    l.fillFloats = shape.fill ? 2 * pixels : 0;
    l.boxFloats = shape.fill ? 2 * height + 4 : 0;
    l.localFloats = gathers ? (width + 1) * height * (n + 1) : 0;
    l.totalFloats = gathers ? nBlocks * height * (n + 1) : 0;
    l.fftSumsOffset = l.tileOffset + l.tileFloats;
    l.fftSumsFloats = sums ? l.accFloats : 0;
    l.groupAccOffset = l.fftSumsOffset + l.fftSumsFloats;
    l.slotOffset = l.groupAccOffset + l.groupAccFloats;
    l.sampleOffset = l.slotOffset + l.slotFloats;
    l.colourOffset = l.sampleOffset + l.sampleFloats;
    l.floodOffset = l.colourOffset + l.colourFloats;
    l.fillOffset = l.floodOffset + l.floodFloats;
    l.boxOffset = l.fillOffset + l.fillFloats;
    l.localOffset = l.boxOffset + l.boxFloats;
    l.totalOffset = l.localOffset + l.localFloats;

    return l;
}

/**
 * @brief Whether occupancy, a probe's, covers output at context's scale for nComps components:
 * its own or all four, whose groups hold those of any fewer.
 **/
bool
occupancyCovers(const ZDefocusOccupancy* occupancy,
                const PassContext& context,
                const RectI& output,
                int nComps)
{
    return occupancy && occupancy->complete && !occupancy->cancelled && (occupancy->scale == context.scale) && ((occupancy->nComps == nComps) || (occupancy->nComps == 4)) && occupancy->window.contains(output);
}

/**
 * @brief The occupancy ZDefocus's probe left in io's continuation state, when it covers io.output
 * for io's components; null otherwise, for a recording that keeps every cell.
 **/
std::shared_ptr<const ZDefocusOccupancy>
probedOccupancy(const PassGpuIO& io,
                const PassContext& context,
                bool traced)
{
    if (!traced || !io.continuationState) {
        return std::shared_ptr<const ZDefocusOccupancy>();
    }
    const std::shared_ptr<const ZDefocusOccupancy> occupancy = std::static_pointer_cast<const ZDefocusProbeState>(io.continuationState)->occupancy;
    if (!occupancyCovers(occupancy.get(), context, io.output, io.nComps)) {
        return std::shared_ptr<const ZDefocusOccupancy>();
    }

    return occupancy;
}

/// The slices with a cell some pixel of output reads, of occupancy's; every slice without one.
uint64_t
gatheredSlices(const ZDefocusOccupancy* occupancy,
               const RectI& output)
{
    if (!occupancy) {
        return UINT64_MAX;
    }
    uint64_t n = 0;
    for (std::size_t k = 0; k < occupancy->cells.size(); ++k) {
        n += occupancy->sliceRead(k, ~0u, output) ? 1 : 0;
    }

    return n;
}

/**
 * @brief Near the most device bytes recordPassesGpu() allocates for shape: its work buffer, the
 * metadata every slice's grid takes and, with a traced lens whose table takes tableWords words,
 * what the traced builds of the buildSlices slices with a cell to build add to them. Each
 * build's kernels, with their lookups and queries, stay within gpuFftBuildBudgetFor() and each
 * batch's slabs within gpuFftSlabBudgetFor() of maxScratchBytes, as the recording holds them; a
 * lens grid's FFT ranges take two words per output column and row and its cell maps up to three
 * more.
 **/
uint64_t
gpuScratchEstimate(const ZDefocusGpuWorkShape& shape,
                   bool traced,
                   uint64_t tableWords,
                   uint64_t maxScratchBytes,
                   uint64_t buildSlices = UINT64_MAX)
{
    uint64_t bytes = gpuWorkLayout(shape, traced, shape.outHeight).end() * sizeof(float);
    const uint64_t gridWords = shape.gathers ? kGpuMetaCentres + shape.slices * (kGpuGridHeaderWords + 3 * shape.groups * (shape.outWidth + shape.outHeight)) : 0;
    bytes += gridWords * sizeof(uint32_t);
    const uint64_t gathered = std::min(shape.slices, buildSlices);
    if (traced && gathered) {
        const uint64_t ranges = gathered * shape.groups * 2 * (shape.outWidth + shape.outHeight);
        bytes += 2 * gpuFftBuildBudgetFor(maxScratchBytes) + gpuFftSlabBudgetFor(maxScratchBytes) + (ranges + tableWords) * sizeof(uint32_t);
    } else if (traced) {
        bytes += tableWords * sizeof(uint32_t);
    }

    return bytes;
}
#endif // NATRON_HAVE_GPU

} // anon namespace

/**
 * @brief The passes of renderOp() as the GPU records them over io.domain, the CPU's scratch rect:
 * the boosted source and every pixel's slice, split across its depth edge as splitEdges() does;
 * the occlusion groups; then for each slice from the back, its group's fill when it opens one, its
 * layer's block prefixes and its gather added to its group, the group laid over the ones behind
 * as it closes; then the composite divided by its coverage and unboosted into io.filtered. Every
 * output other than Result is one pass.
 **/
StatusEnum
ZDefocus::recordPassesGpu(const PassGpuIO& io,
                          const ZDefocusParams& params,
                          const PassContext& context,
                          const ImageLayerDesc& depthLayer,
                          int depthChannel,
                          const RectI& format,
                          const std::shared_ptr<BokehRunCache>& cache,
                          const std::shared_ptr<const LensTrace::LensTable>& table,
                          const DefocusKernelImage* kernelImage)
{
#ifdef NATRON_HAVE_GPU
    gpu::GpuRecordContext& ctx = io.context;
    const RectI& domain = io.domain;
    const int nComps = io.nComps;
    const bool traced = params.gathers() && params.traced.enabled;
    const bool gathers = params.gathers();
    const bool lensActive = gathers && params.lens.isActive();
    ZDefocusGpuStatsLine stats;
    stats.active = gathers && statsEnabled();
    stats.lens = traced ? "traced" : (lensActive ? "aberrations" : "plain");
    stats.width = io.output.width();
    stats.height = io.output.height();
    stats.limitBytes = ctx.maxScratchBytes();
    // A refusal for want of device memory is named apart, being what the scheduler retries in
    // smaller strips.
    const auto failed = [&](const char* reason, const char* outOfMemory) {
        if (io.aborted && io.aborted()) {
            stats.reason = "cancelled";
        } else {
            stats.reason = ctx.ranOutOfMemory() ? outOfMemory : reason;
        }

        return eStatusFailed;
    };
    // A refusal whose work would fit over the thinnest strip asks the scheduler for shorter
    // strips, which it gives only down to that strip.
    const bool shorterStrips = io.output.height() > kGpuStripRowQuantum;
    const uint64_t thinnestRows = (uint64_t)std::min(io.output.height(), kGpuStripRowQuantum);
    const auto tooLarge = [&](const char* reason, bool fitsThinnest) {
        if (io.aborted && io.aborted()) {
            stats.reason = "cancelled";
        } else {
            stats.reason = reason;
            if (fitsThinnest && shorterStrips) {
                ctx.reportRegionTooLarge();
            }
        }

        return eStatusFailed;
    };
    if (PassExec::isEmptyRect(domain) || PassExec::isEmptyRect(io.output) || (nComps < 1) || (nComps > 4) || !io.filtered.buffer || !fitsGpu(params, context, table.get())) {
        stats.reason = "unsupported";

        return eStatusFailed;
    }
    if (traced && !cache) {
        stats.reason = "no-run-cache";

        return eStatusFailed;
    }
    const bool image = params.gathers() && (params.shape.shape == BokehShape::Image);
    if (image && (!kernelImage || (params.lens.isActive() && !cache))) {
        stats.reason = !kernelImage ? "no-kernel-image" : "no-run-cache";

        return eStatusFailed;
    }

    const std::shared_ptr<const ZDefocusOccupancy> occupancyHeld = probedOccupancy(io, context, traced);
    const ZDefocusOccupancy* const occupancy = occupancyHeld.get();

    // The depth as the CPU reads it: past the input's image by the source's edge mode, 0 (infinitely far) under Black.
    const GpuLayerInput* depth = nullptr;
    for (const GpuLayerInput& layerInput : io.layerInputs) {
        if ((layerInput.inputNb == kZDefocusInputSource) && (layerInput.layer == depthLayer)) {
            depth = &layerInput;
            break;
        }
    }
    if (!depth) {
        stats.reason = "no-depth";

        return eStatusFailed;
    }

    const DepthOfField dof(params.dof);
    ZDefocusGpuTrace trace(stats.active, ctx);
    long traceSlice = -1;
    trace.phase("start output=" + std::to_string(io.output.width()) + "x" + std::to_string(io.output.height()));
    const OfxPointD rs = context.scale.toOfxPointD();
    const LensAberration lens(lensActive ? params.lens : LensAberrationParams(), format, context.pixelAspectRatio, rs.x, rs.y);
    const int groups = lens.groupCount();
    std::vector<ZDefocusSlice> sliceList;
    // Per slice, whether it leaves every group sharp, and a bit per group that it leaves sharp.
    std::vector<unsigned char> sliceSharp;
    std::vector<uint32_t> groupSharp;
    std::vector<BokehKernel> kernels;
    if (params.output == ZDefocusOutput::Slices) {
        sliceList = slices(params, context);
    } else if (gathers) {
        sliceList = slices(params, context);
        bool anyBlur = false;
        for (const ZDefocusSlice& slice : sliceList) {
            if (lensActive) {
                uint32_t bits = 0;
                for (int g = 0; g < groups; ++g) {
                    double rx = 0.;
                    double ry = 0.;
                    radii(params, context, slice.coc, lens.groupScale(g), &rx, &ry);
                    if (BokehKernel::isIdentityRadius(rx, ry)) {
                        bits |= 1u << g;
                    }
                }
                groupSharp.push_back(bits);
                sliceSharp.push_back(bits == (1u << groups) - 1u);
            } else {
                kernels.push_back(image ? BokehKernel::fromImage(kernelImage->values.data(), kernelImage->width, kernelImage->height, slice.radiusX, slice.radiusY) : BokehKernel::gatherKernel(params.shape, slice.radiusX, slice.radiusY));
                sliceSharp.push_back(kernels.back().isIdentity());
            }
            anyBlur = anyBlur || !sliceSharp.back();
        }
        if (!anyBlur) {
            stats.reason = "no-blur";

            return eStatusFailed;
        }
    }
    stats.slices = sliceList.size();
    double snapX = 0.;
    double snapY = 0.;
    radii(params, context, 1., &snapX, &snapY);

    std::vector<uint32_t> meta(kGpuMetaCentres, 0u);
    if (depth->view.buffer) {
        meta[0] = (uint32_t)depth->view.bounds.x1;
        meta[1] = (uint32_t)depth->view.bounds.y1;
        meta[2] = (uint32_t)depth->view.bounds.x2;
        meta[3] = (uint32_t)depth->view.bounds.y2;
    }
    meta[4] = floatBits(dof.nearEdge());
    meta[5] = floatBits(dof.farEdge());
    meta[6] = floatBits(dof.scale());
    meta[7] = floatBits(dof.minDistance());
    meta[8] = floatBits(dof.maxSize());
    meta[9] = floatBits(snapX);
    meta[10] = floatBits(snapY);
    meta[11] = (uint32_t)sliceList.size();
    meta[kGpuMetaNearGain] = floatBits(dof.nearGain());
    meta[kGpuMetaFarGain] = floatBits(dof.farGain());
    meta[kGpuMetaDepthGain] = floatBits(params.depthGain);
    meta[kGpuMetaDepthBias] = floatBits(params.depthBias);
    meta[kGpuMetaCocScale] = floatBits(params.lens.maxScale());
    meta[kGpuMetaGroups] = (uint32_t)groups << 8;
    for (int c = 0; c < std::min(nComps, 4); ++c) {
        meta[kGpuMetaGroups] |= (uint32_t)lens.groupOf(pixelKernelChannelBit(nComps, c)) << (2 * c);
    }
    for (const ZDefocusSlice& slice : sliceList) {
        meta.push_back(floatBits(slice.shapeCoc()));
    }
    // The place lambda compares a float circle against these in double, and a slice used or not
    // there regroups the whole image, so the kernels compare against each float and its rest, two
    // floats that hold it exactly.
    std::vector<double> centreRests;
    for (const ZDefocusSlice& slice : sliceList) {
        const double centre = slice.shapeCoc();
        const double nearest = (double)(float)centre;
        centreRests.push_back(std::isfinite(nearest) ? centre - nearest : 0.);
        meta.push_back(floatBits(centreRests.back()));
    }
    for (double rest : centreRests) {
        meta.push_back(floatBits(rest - (double)(float)rest));
    }
    // pixelCoc()'s model in double, for the kernel that evaluates it as the CPU does; its circles
    // decide the edge split's ties and the slices' placement, both of which a rounding flips.
    const double par = (context.pixelAspectRatio > 0.) ? context.pixelAspectRatio : 1.;
    for (double value : { dof.nearEdge(), dof.farEdge(), dof.scale(), dof.minDistance(), dof.maxSize(), dof.nearGain(), dof.farGain(), params.lens.maxScale(),
                          std::max(0., params.dof.maxSize), rs.x, rs.y, params.aspectRatio, par, kMaxRadius }) {
        const uint64_t bits = std::bit_cast<uint64_t>(value);
        meta.push_back((uint32_t)bits);
        meta.push_back((uint32_t)(bits >> 32));
    }
    const bool splitOutput = params.output == ZDefocusOutput::EdgeSplit;
    const bool snap = (gathers || splitOutput) && (params.edgeSplit == ZDefocusEdgeSplitMode::Snap);
    const bool unmix = (gathers || splitOutput) && (params.edgeSplit == ZDefocusEdgeSplitMode::Unmix);
    const bool fill = gathers && params.fillBehind;
    const bool skipTiles = gathers && ZDefocus::tileSkipping();
    const bool meshLists = ZDefocus::gpuMeshLists();
    ZDefocusGpuWorkShape workShape;
    workShape.width = (uint64_t)domain.width();
    workShape.height = (uint64_t)domain.height();
    workShape.outWidth = (uint64_t)io.output.width();
    workShape.outHeight = (uint64_t)io.output.height();
    workShape.haloY = (uint64_t)std::max(0, io.haloY);
    workShape.nComps = (uint64_t)nComps;
    workShape.groups = (uint64_t)groups;
    workShape.slices = (uint64_t)sliceList.size();
    workShape.gathers = gathers;
    workShape.snap = snap;
    workShape.unmix = unmix;
    workShape.fill = fill;
    workShape.skipTiles = skipTiles;
    const auto workLayoutOver = [&](bool sums, uint64_t outRows) { return gpuWorkLayout(workShape, sums, outRows); };
    stats.scratchEstimateBytes = gpuScratchEstimate(workShape, traced, (traced && table) ? (uint64_t)table->gpuLayout().words.size() : 0, ctx.maxScratchBytes(), gatheredSlices(occupancy, io.output));
    const auto workLayout = [&](bool sums) { return workLayoutOver(sums, (uint64_t)io.output.height()); };
    std::vector<int> floodSteps;
    if (gathers) {
        // groupBounds() and setUpFill()'s signed radii, the joins decided here in double as there.
        std::vector<double> signedRadii;
        meta[kGpuMetaSigned] = (uint32_t)meta.size();
        for (const ZDefocusSlice& slice : sliceList) {
            signedRadii.push_back(std::copysign(std::max(slice.radiusX, slice.radiusY), slice.coc));
            meta.push_back(floatBits(signedRadii.back()));
        }
        const double gap = kGroupGapPixels * rs.y;
        const std::size_t words = (sliceList.size() + 31) / 32;
        meta[kGpuMetaJoins] = (uint32_t)meta.size();
        for (std::size_t k = 0; k < sliceList.size(); ++k) {
            const std::size_t row = meta.size();
            meta.resize(row + words, 0u);
            const double first = signedRadii[k];
            for (std::size_t j = 0; j < k; ++j) {
                if ((first * signedRadii[j] >= 0.) && (std::abs(first - signedRadii[j]) < gap)) {
                    meta[row + j / 32] |= 1u << (j % 32);
                }
            }
        }
    }
    if (fill) {
        floodSteps = ZDefocusFill::floodSteps(fillReach(params, context, sliceList, table.get()));
        meta[kGpuMetaFloodSteps] = (uint32_t)meta.size();
        meta.push_back((uint32_t)ZDefocusFill::floodReach(floodSteps));
        meta.push_back((uint32_t)floodSteps.size());
        for (std::size_t i = 0; i < floodSteps.size(); ++i) {
            meta.push_back((uint32_t)floodSteps[i]);
            meta.push_back((uint32_t)ZDefocusFill::floodReach(std::vector<int>(floodSteps.begin() + i + 1, floodSteps.end())));
        }
    }
    if ((params.output == ZDefocusOutput::BlurRadius) || (params.output == ZDefocusOutput::Slices) || (params.output == ZDefocusOutput::DefocusError)) {
        // The CPU's own classes, which the kernel looks up rather than re-deriving them in float.
        ZDefocusDepthClasses classes;
        if (params.output == ZDefocusOutput::Slices) {
            classes = sliceClasses(params, context, dof, sliceList);
        } else if (params.output == ZDefocusOutput::DefocusError) {
            classes = maxSizeClasses(dof);
        } else {
            classes = blurRadiusClasses(dof);
        }
        meta[kGpuMetaClasses] = (uint32_t)meta.size();
        meta.push_back(classes.invalid);
        meta.push_back(classes.first);
        meta.push_back((uint32_t)focusSlice(sliceList));
        meta.push_back((uint32_t)classes.starts.size());
        meta.insert(meta.end(), classes.starts.begin(), classes.starts.end());
        meta.insert(meta.end(), classes.values.begin(), classes.values.end());
    }
    // Per slice, its runs' first uint and count, or with the lens aberrations its cell table.
    std::vector<uint32_t> runOffsets;
    std::vector<uint32_t> runCounts;
    // With the lens aberrations, per slice, the runs a pixel gathers on average over its cells,
    // every group's kernel.
    std::vector<uint64_t> sliceTaps(sliceList.size(), 1);
    // With a traced lens, per slice a bit per channel group whose kernels gather by FFT, those
    // gathers, and per grid the cell ranges of zdefocus_traced_cells from where its own start.
    std::vector<uint32_t> fftMask(sliceList.size(), 0u);
    // Likewise the groups whose kernels the device builds and rounds into runs, and per slice and
    // group the runs of the host's probe kernel.
    std::vector<uint32_t> runMask(sliceList.size(), 0u);
    std::vector<uint64_t> probeRunsOf(4 * sliceList.size(), 0);
    std::vector<GpuFftGroup> fftGroups;
    std::vector<uint32_t> fftRanges;
    std::vector<std::size_t> fftRangeStart;
    if (lensActive) {
        meta[kGpuMetaSharp] = (uint32_t)meta.size();
        meta.insert(meta.end(), groupSharp.begin(), groupSharp.end());

        // Each slice's kernels per group and cell of its lens's grid over the output, but for the
        // groups it leaves sharp; slices of one cell side share a grid.
        const std::vector<std::shared_ptr<const LensAberration>> lenses = sliceLenses(params, context, sliceList, format, traced, traced ? table.get() : nullptr);
        std::vector<LensBandRuns> grids;
        std::vector<const LensAberration*> gridLens;
        std::vector<LensBand> gridBands;
        std::vector<std::size_t> gridOf;
        std::map<const LensAberration*, std::size_t> gridIndex;
        for (const std::shared_ptr<const LensAberration>& sliceLens : lenses) {
            const std::pair<std::map<const LensAberration*, std::size_t>::iterator, bool> added = gridIndex.emplace(sliceLens.get(), grids.size());
            if (added.second) {
                LensBandRuns grid;
                grid.cells = sliceLens->cells(io.output);
                grid.groups = groups;
                grid.margin = traced ? 1 : 0;
                LensBand all;
                all.j1 = grid.cells.j1;
                all.j2 = grid.cells.j1 + grid.cells.rows;
                all.y1 = io.output.y1;
                all.y2 = io.output.y2;
                grids.push_back(grid);
                gridLens.push_back(sliceLens.get());
                gridBands.push_back(all);
            }
            gridOf.push_back(added.first->second);
        }
        // Slice k's kernels are items sliceStart[k] .. sliceStart[k + 1] - 1.
        std::vector<std::size_t> sliceStart(1, 0);
        for (std::size_t k = 0; k < sliceList.size(); ++k) {
            sliceStart.push_back(sliceStart.back() + grids[gridOf[k]].size(gridBands[gridOf[k]]));
        }
        const std::size_t count = sliceStart.back();
        if (count > (std::size_t)INT_MAX) {
            stats.reason = "cell-count";

            return eStatusFailed;
        }
        std::vector<BokehRunCache::Runs> built(count);
        std::vector<LensCellCentre> centres(traced ? count : 0);
        int channelBits[4] = { 0, 0, 0, 0 };
        const int nChannels = std::min(nComps, 4);
        for (int c = 0; c < nChannels; ++c) {
            channelBits[c] = pixelKernelChannelBit(nComps, c);
        }
        const unsigned used = lens.groupsOf(channelBits, nChannels);
        // The metadata so far, every slice's grid header and cell table and every grid's cell maps,
        // then the runs as they are built, so that an upload that cannot fit stops the build rather
        // than waiting for all of it.
        const uint64_t limit = ctx.maxScratchBytes();
        const uint64_t mapWords = traced ? 3 : 1;
        const uint64_t tableWords = traced ? 8 : 2;
        const uint64_t fixedWords = (uint64_t)meta.size() + kGpuGridHeaderWords * (uint64_t)sliceList.size() + tableWords * (uint64_t)count
            + mapWords * ((uint64_t)io.output.width() + (uint64_t)io.output.height()) * (uint64_t)grids.size();
        const uint64_t runBudget = (gpuRunTableBudget() < UINT64_MAX) ? std::min(limit, gpuRunTableBudget() + fixedWords * sizeof(uint32_t)) : limit;
        // Not movable, so that a table found too big is counted again in place. The kernels
        // sampled for the estimate are counted against the device's whole scratch, so that a
        // small budget still lets them be built.
        std::optional<LensRunTally> tally;
        tally.emplace(fixedWords * sizeof(uint32_t), (traced && gpuRunTableEstimates()) ? limit : runBudget);
        const BokehShapeParams shape = params.shape;
        const uint64_t imageHash = image ? BokehRunCache::imageHash(kernelImage->values.data(), kernelImage->width, kernelImage->height) : 0;
        RenderCancellation cancel(io.aborted);
        const std::function<bool()> cancelled = [&cancel]() { return cancel.check(); };
        int nThreads = appPTR->getNCPUsAvailableForEffect();
        std::shared_ptr<void> threadLease;
        if (AppTLS::isRunningScheduledTask()) {
            // A region task runs with a budget of one thread, which would build every kernel in turn on it.
            threadLease = appPTR->getRenderScheduler()->leaseCpuThreads(&nThreads);
        }
        const StatsClock::time_point buildStarted = StatsClock::now();
        std::atomic<uint64_t> hostKernels { 0 };
        std::vector<std::atomic<uint64_t>> sliceKernelNs(stats.active ? sliceList.size() : 0);
        std::vector<std::atomic<uint64_t>> sliceRoundNs(stats.active ? sliceList.size() : 0);
        std::vector<std::pair<int, int>> sliceCaps(sliceList.size(), std::pair<int, int>(0, 0));
        // Aperture layers the device cannot draw keep host-built run tables.
        const bool gpuRounds = traced && !TracedGpu::hostBuilds(params.shape);
        if (traced) {
            const int formatWidth = std::max(1, (int)std::ceil(format.width() * rs.x));
            const int formatHeight = std::max(1, (int)std::ceil(format.height() * rs.y));
            std::vector<std::pair<std::size_t, int>> blurred;
            for (std::size_t k = 0; k < sliceList.size(); ++k) {
                // The CPU chooses for the slices a pixel uses alone, which the probe found.
                if (occupancy && ((k >= occupancy->used.size()) || !occupancy->used[k])) {
                    continue;
                }
                for (int g = 0; g < groups; ++g) {
                    if (!(groupSharp[k] & (1u << g)) && (used & (1u << g))) {
                        blurred.emplace_back(k, g);
                    }
                }
            }
            std::vector<unsigned char> byFft(blurred.size(), 0);
            std::vector<uint64_t> probeRuns(blurred.size(), 0);
            std::atomic<uint64_t> probeKernels { 0 };
            std::vector<std::pair<int, int>> blurredCaps(blurred.size());
            trace.phase("fft-choice pairs=" + std::to_string(blurred.size()));
            parallelForCancellable((int)blurred.size(), nThreads, cancel, [&](int c) {
                const std::size_t k = blurred[(std::size_t)c].first;
                const int g = blurred[(std::size_t)c].second;
                double rx = 0.;
                double ry = 0.;
                radii(params, context, sliceList[k].coc, lens.groupScale(g), &rx, &ry);
                int capX = 0;
                int capY = 0;
                tracedCaps(params, context, table.get(), sliceList[k].shapeCoc(), rx, ry, sliceList[k].shapeScale, &capX, &capY);
                blurredCaps[(std::size_t)c] = { capX, capY };
                const std::pair<double, double> r(rx, ry);
                const LensAberration& sliceLens = *lenses[k];
                bool probed = false;
                const std::function<BokehRunCache::Dense()> dense = [&]() {
                    probed = true;

                    return tracedSliceDense(params, context, *table, sliceLens, *cache, sliceList[k], r, g, 0, 0, cancelled);
                };
                bool runsBuilt = false;
                BokehRunCache::Runs probe;
                const std::function<BokehRunCache::Runs()> runs = [&]() -> BokehRunCache::Runs {
                    if (runsBuilt) {
                        return probe;
                    }
                    runsBuilt = true;
                    probed = true;
                    hostKernels.fetch_add(1, std::memory_order_relaxed);
                    if (exactTracedRuns()) {
                        const BokehRunCache::Dense kernel = dense();
                        probe = kernel ? std::make_shared<const std::vector<BokehRun>>(bokehDenseRuns(*kernel)) : BokehRunCache::Runs();
                    } else {
                        probe = tracedSliceRuns(params, context, *table, sliceLens, *cache, sliceList[k], r, g, 0, 0, cancelled);
                    }

                    return probe;
                };
                byFft[(std::size_t)c] = tracedGathersByFft(sliceLens, formatWidth, formatHeight, capX, capY, dense, runs) ? 1 : 0;
                // The device's run gather is charged from the probe's runs, which the choice
                // leaves unbuilt when it never weighs them.
                if (gpuRounds && !byFft[(std::size_t)c]) {
                    const BokehRunCache::Runs built = runs();
                    probeRuns[(std::size_t)c] = built ? (uint64_t)built->size() : 0;
                }
                probeKernels.fetch_add(probed ? 1 : 0, std::memory_order_relaxed);
            });
            stats.probeKernels = probeKernels.load(std::memory_order_relaxed);
            if (cancel.check()) {
                stats.reason = "cancelled";

                return eStatusFailed;
            }
            for (std::size_t c = 0; c < blurred.size(); ++c) {
                trace.phase("fft-choice slice=" + std::to_string(blurred[c].first) + " group=" + std::to_string(blurred[c].second) + " cap=" + std::to_string(blurredCaps[c].first) + "x"
                            + std::to_string(blurredCaps[c].second) + " gather=" + (byFft[c] ? "fft" : "runs"));
                if (byFft[c]) {
                    fftMask[blurred[c].first] |= 1u << blurred[c].second;
                } else if (gpuRounds) {
                    runMask[blurred[c].first] |= 1u << blurred[c].second;
                    probeRunsOf[4 * blurred[c].first + (std::size_t)blurred[c].second] = probeRuns[c];
                }
                stats.choices.push_back({ (int)blurred[c].first, blurred[c].second, byFft[c] != 0 });
                std::pair<int, int>& caps = sliceCaps[blurred[c].first];
                caps = { std::max(caps.first, blurredCaps[c].first), std::max(caps.second, blurredCaps[c].second) };
            }
        }
        // Which kernels a build pass got to, so that one stopped by a full tally resumes where it
        // stopped.
        std::vector<unsigned char> reached(count, 0);
        const auto build = [&](std::size_t item) {
            if (tally->over()) {
                return;
            }
            reached[item] = 1;
            const std::size_t k = (std::size_t)(std::upper_bound(sliceStart.begin(), sliceStart.end(), item) - sliceStart.begin()) - 1;
            const LensAberration& sliceLens = *lenses[k];
            int group = 0;
            int i = 0;
            int j = 0;
            grids[gridOf[k]].item(gridBands[gridOf[k]], item - sliceStart[k], &group, &i, &j);
            if ((groupSharp[k] & (1u << group)) || !(used & (1u << group)) || ((fftMask[k] | runMask[k]) & (1u << group))) {
                return;
            }
            if (occupancy && !occupancy->reads(k, group, i, j, io.output)) {
                return;
            }
            double rx = 0.;
            double ry = 0.;
            radii(params, context, sliceList[k].coc, lens.groupScale(group), &rx, &ry);
            hostKernels.fetch_add(1, std::memory_order_relaxed);
            const StatsClock::time_point kernelStarted = stats.active ? StatsClock::now() : StatsClock::time_point();
            const std::uint64_t roundedBefore = stats.active ? BokehKernel::tracedRoundingNs() : 0;
            if (traced) {
                const std::pair<double, double> r(rx, ry);
                if (exactTracedRuns()) {
                    const BokehRunCache::Dense kernel = tracedSliceDense(params, context, *table, sliceLens, *cache, sliceList[k], r, group, i, j, cancelled);
                    built[item] = kernel ? std::make_shared<const std::vector<BokehRun>>(bokehDenseRuns(*kernel)) : BokehRunCache::Runs();
                } else {
                    built[item] = tracedSliceRuns(params, context, *table, sliceLens, *cache, sliceList[k], r, group, i, j, cancelled);
                }
                if (built[item]) {
                    int capX = 0;
                    int capY = 0;
                    tracedCaps(params, context, table.get(), sliceList[k].shapeCoc(), rx, ry, sliceList[k].shapeScale, &capX, &capY);
                    centres[item] = lensCellCentre(*built[item], capX, capY);
                }
            } else if (image) {
                built[item] = cache->imageRuns(kernelImage->values.data(), kernelImage->width, kernelImage->height, imageHash, rx, ry, sliceLens.clip(i, j));
            } else {
                const BokehShapeParams clipped = sliceLens.cellShape(shape, i, j, group);
                built[item] = cache ? cache->runs(clipped, rx, ry) : std::make_shared<const std::vector<BokehRun>>(BokehKernel::gatherKernel(clipped, rx, ry).runs());
            }
            if (stats.active) {
                sliceKernelNs[k].fetch_add(ZDefocusStats::nsSince(kernelStarted), std::memory_order_relaxed);
                sliceRoundNs[k].fetch_add(BokehKernel::tracedRoundingNs() - roundedBefore, std::memory_order_relaxed);
            }
            tally->add(k, built[item]);
        };
        // A host-built traced run table can need many times the device's scratch. Before building
        // it all, a few kernels per slice and group, spread over its cells, estimate it, for every
        // cell once per kernel the cache can tell apart: from each group's fewest runs of those a
        // bound the table cannot come in under, and from their mean what it likely needs. A table
        // that cannot fit falls back to the CPU now, and the kernels built so far stay in the
        // cache for it.
        std::vector<unsigned char> sampled(count, 0);
        if (traced && !gpuRounds && gpuRunTableEstimates()) {
            std::vector<std::size_t> samples;
            for (std::size_t k = 0; k < sliceList.size(); ++k) {
                const LensBandRuns& grid = grids[gridOf[k]];
                const int columns = grid.heldColumns();
                const int rows = grid.heldRows(gridBands[gridOf[k]]);
                const int m = grid.margin;
                const int spreadColumns[3] = { std::min(m, columns - 1), columns / 2, std::max(0, columns - 1 - m) };
                const int spreadRows[3] = { std::min(m, rows - 1), rows / 2, std::max(0, rows - 1 - m) };
                for (int g = 0; g < groups; ++g) {
                    if ((groupSharp[k] & (1u << g)) || !(used & (1u << g)) || (fftMask[k] & (1u << g))) {
                        continue;
                    }
                    for (int r : spreadRows) {
                        for (int c : spreadColumns) {
                            const std::size_t item = sliceStart[k] + ((std::size_t)g * (std::size_t)rows + (std::size_t)r) * (std::size_t)columns + (std::size_t)c;
                            if (!sampled[item]) {
                                sampled[item] = 1;
                                samples.push_back(item);
                            }
                        }
                    }
                }
            }
            parallelForCancellable((int)samples.size(), nThreads, cancel, [&](int s) {
                build(samples[(std::size_t)s]);
            });
            stats.sampled = samples.size();
            if (cancel.check()) {
                stats.reason = "cancelled";

                return eStatusFailed;
            }
            const bool colourTable = table->params().colour;
            // Per grid, its cells at distinct field positions: past the frame's corners cells
            // along one direction share a position, and so a kernel.
            std::vector<uint64_t> distinctCells(grids.size(), 0);
            for (std::size_t g = 0; g < grids.size(); ++g) {
                const LensBandRuns& grid = grids[g];
                const std::size_t cells = (std::size_t)grid.heldColumns() * (std::size_t)grid.heldRows(gridBands[g]);
                std::vector<std::pair<double, double>> positions(cells);
                for (std::size_t c = 0; c < cells; ++c) {
                    int group = 0;
                    int i = 0;
                    int j = 0;
                    grid.item(gridBands[g], c, &group, &i, &j);
                    gridLens[g]->cellPosition(i, j, &positions[c].first, &positions[c].second);
                }
                std::sort(positions.begin(), positions.end());
                distinctCells[g] = (uint64_t)(std::unique(positions.begin(), positions.end()) - positions.begin());
            }
            uint64_t estimate = fixedWords * sizeof(uint32_t);
            uint64_t likely = estimate;
            std::vector<uint64_t> sliceEstimate(sliceList.size(), 0);
            std::vector<uint64_t> sliceLikely(sliceList.size(), 0);
            for (std::size_t k = 0; k < sliceList.size(); ++k) {
                const LensBandRuns& grid = grids[gridOf[k]];
                const std::size_t perGroup = (std::size_t)grid.heldColumns() * (std::size_t)grid.heldRows(gridBands[gridOf[k]]);
                const uint64_t cells = distinctCells[gridOf[k]];
                // The cache keys a traced kernel by its channel and radii, among others.
                std::map<std::pair<int, std::pair<double, double>>, std::pair<uint64_t, uint64_t>> fewest;
                for (int g = 0; g < groups; ++g) {
                    if ((groupSharp[k] & (1u << g)) || !(used & (1u << g))) {
                        continue;
                    }
                    uint64_t least = UINT64_MAX;
                    uint64_t total = 0;
                    uint64_t sampledHere = 0;
                    for (std::size_t item = sliceStart[k] + (std::size_t)g * perGroup; item < sliceStart[k] + (std::size_t)(g + 1) * perGroup; ++item) {
                        if (sampled[item]) {
                            const uint64_t n = built[item] ? (uint64_t)built[item]->size() : 0;
                            least = std::min<uint64_t>(least, n);
                            total += n;
                            ++sampledHere;
                        }
                    }
                    if (least == UINT64_MAX) {
                        continue;
                    }
                    const std::pair<uint64_t, uint64_t> runs(least, (total + sampledHere - 1) / sampledHere);
                    double rx = 0.;
                    double ry = 0.;
                    radii(params, context, sliceList[k].coc, lens.groupScale(g), &rx, &ry);
                    const std::pair<int, std::pair<double, double>> key((colourTable && (g < 3)) ? g : 1, std::make_pair(rx, ry));
                    const auto added = fewest.emplace(key, runs);
                    if (!added.second) {
                        added.first->second.first = std::min(added.first->second.first, runs.first);
                        added.first->second.second = std::min(added.first->second.second, runs.second);
                    }
                }
                for (const auto& f : fewest) {
                    sliceEstimate[k] += f.second.first * cells * 4 * sizeof(uint32_t);
                    sliceLikely[k] += f.second.second * cells * 4 * sizeof(uint32_t);
                }
                estimate += sliceEstimate[k];
                likely += sliceLikely[k];
            }
            stats.estimateBytes = likely;
            tally.emplace(fixedWords * sizeof(uint32_t), runBudget);
            for (std::size_t item = 0; item < count; ++item) {
                const std::size_t k = (std::size_t)(std::upper_bound(sliceStart.begin(), sliceStart.end(), item) - sliceStart.begin()) - 1;
                tally->add(k, built[item]);
            }
            if (estimate > runBudget) {
                stats.reason = "run-table-estimate";
                stats.buildMs = millisecondsSince(buildStarted);
                stats.hostKernels = hostKernels.load(std::memory_order_relaxed);

                return eStatusFailed;
            }
        }
        // The slices with the largest kernels first, so that a table that cannot fit fills the
        // tally soonest.
        std::vector<std::size_t> order(sliceList.size());
        std::iota(order.begin(), order.end(), (std::size_t)0);
        std::stable_sort(order.begin(), order.end(), [&sliceList](std::size_t a, std::size_t b) {
            return std::max(sliceList[a].radiusX, sliceList[a].radiusY) > std::max(sliceList[b].radiusX, sliceList[b].radiusY);
        });
        std::vector<std::size_t> orderStart(1, 0);
        for (std::size_t k : order) {
            orderStart.push_back(orderStart.back() + (sliceStart[k + 1] - sliceStart[k]));
        }
        if (!gpuRounds) {
            parallelForCancellable((int)count, nThreads, cancel, [&](int index) {
                const std::size_t position = (std::size_t)(std::upper_bound(orderStart.begin(), orderStart.end(), (std::size_t)index) - orderStart.begin()) - 1;
                const std::size_t item = sliceStart[order[position]] + ((std::size_t)index - orderStart[position]);
                if (!reached[item]) {
                    build(item);
                }
            });
        }
        stats.buildMs = millisecondsSince(buildStarted);
        stats.hostKernels = hostKernels.load(std::memory_order_relaxed);
        trace.phase("built kernels=" + std::to_string(count) + " build_ms=" + std::to_string(stats.buildMs));
        if (cancel.check() || tally->over()) {
            stats.reason = cancel.check() ? "cancelled" : "run-table-over";

            return eStatusFailed;
        }
        meta.reserve((std::size_t)(tally->bytes() / sizeof(uint32_t)));
        std::vector<std::size_t> columnMaps(grids.size(), 0);
        std::vector<std::size_t> rowMaps(grids.size(), 0);
        for (std::size_t g = 0; g < grids.size(); ++g) {
            if (traced) {
                appendLensBlendMaps(*gridLens[g], grids[g].cells, io.output, &meta, &columnMaps[g], &rowMaps[g]);
            } else {
                appendLensCellMaps(*gridLens[g], grids[g].cells, io.output, &meta, &columnMaps[g], &rowMaps[g]);
            }
        }
        for (std::size_t k = 0; k < sliceList.size(); ++k) {
            const std::size_t g = gridOf[k];
            LensBandRuns& grid = grids[g];
            uint64_t most = 0;
            uint64_t sliceRuns = 0;
            for (std::size_t item = sliceStart[k]; item < sliceStart[k + 1]; ++item) {
                const uint64_t n = built[item] ? (uint64_t)built[item]->size() : 0;
                most = std::max<uint64_t>(most, n);
                sliceRuns += n;
                stats.kernels += built[item] ? 1 : 0;
            }
            stats.runs += sliceRuns;
            stats.maxKernelRuns = std::max(stats.maxKernelRuns, most);
            stats.maxSliceRuns = std::max(stats.maxSliceRuns, sliceRuns);
            const unsigned blurredGroups = ~groupSharp[k] & used & ((1u << groups) - 1u);
            if (stats.active && blurredGroups) {
                uint64_t sliceKernels = 0;
                for (std::size_t item = sliceStart[k]; item < sliceStart[k + 1]; ++item) {
                    sliceKernels += built[item] ? 1 : 0;
                }
                const unsigned fftGroups = fftMask[k] & blurredGroups;
                const uint64_t kernelNs = sliceKernelNs[k].load(std::memory_order_relaxed);
                const uint64_t roundNs = std::min(kernelNs, sliceRoundNs[k].load(std::memory_order_relaxed));
                char line[512];
                std::snprintf(line, sizeof(line),
                              "zdefocus gpu-slice slice=%zu cap=%dx%d cell=%.1f cells=%llu kernels=%llu runs=%llu gather=%s host_cpu_ms=%.3f trace_ms=%.3f round_ms=%.3f",
                              k, sliceCaps[k].first, sliceCaps[k].second, lenses[k] ? lenses[k]->cellSize() : 0., (unsigned long long)(sliceStart[k + 1] - sliceStart[k]),
                              (unsigned long long)sliceKernels, (unsigned long long)sliceRuns, !fftGroups ? "runs" : ((fftGroups == blurredGroups) ? "fft" : "mixed"),
                              1e-6 * (double)kernelNs, 1e-6 * (double)(kernelNs - roundNs), 1e-6 * (double)roundNs);
                writeStatsLine(line);
            }
            const uint64_t sliceItems = std::max<uint64_t>(1, sliceStart[k + 1] - sliceStart[k]);
            const uint64_t meanPixelRuns = ((uint64_t)groups * sliceRuns + sliceItems - 1) / sliceItems;
            sliceTaps[k] = 2 * (traced ? 4 : 1) * std::max<uint64_t>(1, meanPixelRuns);
            grid.runs.assign(built.begin() + sliceStart[k], built.begin() + sliceStart[k + 1]);
            if (traced) {
                grid.centres.assign(centres.begin() + sliceStart[k], centres.begin() + sliceStart[k + 1]);
            }
            runOffsets.push_back((uint32_t)meta.size());
            runCounts.push_back(0);
            meta.push_back((uint32_t)grid.heldColumns());
            meta.push_back((uint32_t)grid.heldRows(gridBands[g]));
            meta.push_back((uint32_t)columnMaps[g]);
            meta.push_back((uint32_t)rowMaps[g]);
            std::size_t cellTable = 0;
            appendLensRunTable(grid, gridBands[g], &meta, &cellTable);
        }
        if ((uint64_t)meta.size() * sizeof(uint32_t) > ctx.maxScratchBytes()) {
            stats.reason = "run-table-size";

            return eStatusFailed;
        }
        if (traced) {
            const double cocAtInfinity = tracedCocAtInfinity(params);
            const RectI outputArea(0, 0, io.output.width(), io.output.height());
            // Per grid, each held cell's blend rect, which no slice changes.
            std::vector<std::vector<RectI>> blendRects(grids.size());
            fftRangeStart.assign(grids.size(), 0);
            const uint64_t fftBuildBudget = gpuFftBuildBudgetFor(ctx.maxScratchBytes());
            std::atomic<bool> meshOver { false };
            const bool roundProbes = gpuRoundProbesOn.load(std::memory_order_relaxed);
            if (roundProbes) {
                const std::lock_guard<std::mutex> lock(roundProbesMutex);
                roundProbesSeen.clear();
            }
            bool sums = false;
            for (std::size_t k = 0; k < sliceList.size(); ++k) {
                sums = sums || (((fftMask[k] | runMask[k]) & ((1u << groups) - 1u)) != 0);
            }
            const uint64_t scratchLimit = ctx.maxScratchBytes();
            const ZDefocusGpuWorkLayout heldLayout = workLayout(sums);
            const uint64_t heldEnd = heldLayout.end();
            const ZDefocusGpuWorkLayout thinnestLayout = workLayoutOver(sums, thinnestRows);
            const uint64_t tableWordCount = sums ? (uint64_t)table->gpuLayout().words.size() : 0;
            const uint64_t estimateLimit = std::min(scratchLimit, gpuWorkEstimateBudget());
            const auto pastEstimate = [&](uint64_t end) { return (end > UINT32_MAX) || (end * sizeof(float) > estimateLimit); };
            stats.workEstimateBytes = heldEnd * sizeof(float);
            stats.thinnestWorkEstimateBytes = thinnestLayout.end() * sizeof(float);
            // The FFT and run builds sit behind every gather's buffers, so past the scratch those
            // leave no build room, which the per-cell work below would only find out after it.
            if (pastEstimate(heldEnd)) {
                return tooLarge("work-estimate", !pastEstimate(thinnestLayout.end()));
            }
            const auto evenUp = [](uint64_t v) { return (v + 1) & ~(uint64_t)1; };
            // The layout below with no slabs yet, so that past the scratch here it is past it there.
            const auto scratchOverAt = [&](const ZDefocusGpuWorkLayout& layout, uint64_t ranges, uint64_t region, uint64_t lookups, uint64_t queries) {
                const uint64_t end = layout.end();
                const uint64_t slabsAt = evenUp(evenUp(evenUp(end) + region) + ranges);
                const uint64_t bytes = (slabsAt - end + layout.fftSumsFloats + lookups + queries) * sizeof(float) + tableWordCount * sizeof(uint32_t);

                return (slabsAt > UINT32_MAX) || (slabsAt * sizeof(float) > scratchLimit) || (lookups * sizeof(float) > scratchLimit) || (bytes > scratchLimit);
            };
            const auto scratchOver = [&](uint64_t region, uint64_t lookups, uint64_t queries) {
                return scratchOverAt(heldLayout, fftRanges.size(), region, lookups, queries);
            };
            // What the thinnest strip would hold at most: every grid's column and row ranges, and
            // per job the fewest rows of kernels a build holds.
            const uint64_t thinnestRanges = (uint64_t)grids.size() * 2 * ((uint64_t)io.output.width() + thinnestRows);
            uint64_t thinnestRegion = 0;
            uint64_t thinnestLookups = 0;
            uint64_t thinnestQueries = 0;
            uint64_t heldRegion = 0;
            uint64_t heldLookups = 0;
            uint64_t heldQueries = 0;
            const StatsClock::time_point prepStarted = StatsClock::now();
            uint64_t blendNs = 0;
            uint64_t queryNs = 0;
            uint64_t blockNs = 0;
            uint64_t buildNs = 0;
            uint64_t reusedQueries = 0;
            const auto nsSince = [](StatsClock::time_point start) {
                return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(StatsClock::now() - start).count();
            };
            const bool colourTable = table->params().colour;
            struct SliceQueries {
                int channel = 0;
                double rx = 0.;
                double ry = 0.;
                std::vector<float> queries;
                std::vector<unsigned char> asked;
                bool meshOver = false;
            };
            for (std::size_t k = 0; k < sliceList.size(); ++k) {
                // A slice's groups that share a channel and radii ask the table the same of each cell.
                std::vector<SliceQueries> sliceQueries;
                bool sliceOccupied = false;
                for (int g = 0; g < groups; ++g) {
                    if (!((fftMask[k] | runMask[k]) & (1u << g))) {
                        continue;
                    }
                    const std::size_t gridAt = gridOf[k];
                    const LensBandRuns& grid = grids[gridAt];
                    const LensBand& band = gridBands[gridAt];
                    GpuFftGroup job;
                    job.slice = k;
                    job.group = g;
                    job.runs = (runMask[k] & (1u << g)) != 0;
                    job.grid = gridAt;
                    job.columns = (uint32_t)grid.heldColumns();
                    job.rows = (uint32_t)grid.heldRows(band);
                    job.count = job.columns * job.rows;
                    for (int c = 0; c < nChannels; ++c) {
                        job.planes += (lens.groupOf(channelBits[c]) == g) ? 1u : 0u;
                    }
                    const std::size_t first = (std::size_t)g * job.count;
                    const StatsClock::time_point blendStarted = StatsClock::now();
                    if (blendRects[gridAt].empty()) {
                        std::vector<RectI>& rects = blendRects[gridAt];
                        rects.resize(job.count);
                        parallelForCancellable((int)job.count, nThreads, cancel, [&](int c) {
                            int cellGroup = 0;
                            int i = 0;
                            int j = 0;
                            grid.item(band, (std::size_t)c, &cellGroup, &i, &j);
                            rects[(std::size_t)c] = lensBlendCellRect(*gridLens[gridAt], grid, band, i, j, io.output.x1, io.output.y1, outputArea);
                        });
                        fftRangeStart[gridAt] = fftRanges.size();
                        // Each output column's and row's lowest and highest held cell its blend reads.
                        const std::size_t nx = (std::size_t)io.output.width();
                        const std::size_t ny = (std::size_t)io.output.height();
                        std::vector<uint32_t> ranges(2 * (nx + ny));
                        for (std::size_t x = 0; x < nx; ++x) {
                            ranges[x] = meta[columnMaps[gridAt] + 3 * x];
                            ranges[nx + x] = ranges[x] + 1;
                        }
                        for (std::size_t y = 0; y < ny; ++y) {
                            ranges[2 * nx + y] = meta[rowMaps[gridAt] + 3 * y];
                            ranges[2 * nx + ny + y] = ranges[2 * nx + y] + 1;
                        }
                        fftRanges.insert(fftRanges.end(), ranges.begin(), ranges.end());
                    }
                    blendNs += nsSince(blendStarted);
                    double rx = 0.;
                    double ry = 0.;
                    radii(params, context, sliceList[k].coc, lens.groupScale(g), &rx, &ry);
                    tracedCaps(params, context, table.get(), sliceList[k].shapeCoc(), rx, ry, sliceList[k].shapeScale, &job.capX, &job.capY);
                    double infX = 0.;
                    double infY = 0.;
                    tracedRadiiAtInfinity(cocAtInfinity, params.aspectRatio, context, &infX, &infY);
                    infX *= sliceList[k].shapeScale;
                    infY *= sliceList[k].shapeScale;
                    const double u = tracedRelativeDefocus(cocAtInfinity, sliceList[k].shapeCoc());
                    const LensAberration& sliceLens = *lenses[k];
                    const auto cellAt = [&](uint32_t c, int* i, int* j) {
                        int cellGroup = 0;
                        grid.item(band, first + c, &cellGroup, i, j);
                    };
                    int i0 = 0;
                    int j0 = 0;
                    cellAt(0, &i0, &j0);
                    // What the slice's kernels share, which the first one's request holds.
                    const TracedGpuQuery shared = tracedGpuQuery(*table, params.traced, sliceLens, params.shape, u, infX, infY, job.capX, job.capY, g, i0, j0);
                    TracedGpu::Slice slice;
                    slice.iris = shared.shape;
                    slice.traced = shared.traced;
                    slice.radiusX = rx;
                    slice.radiusY = ry;
                    // An untraced kernel is drawn to its thin-lens halo rather than to the caps.
                    const int haloX = std::max(job.capX, BokehKernel::extent(rx));
                    const int haloY = std::max(job.capY, BokehKernel::extent(ry));
                    const uint64_t slotStride = TracedGpu::kSlotHeader + (uint64_t)(2 * haloX + 1) * (uint64_t)(2 * haloY + 1);
                    if (slotStride > UINT32_MAX) {
                        stats.reason = "fft-slot-size";

                        return eStatusFailed;
                    }
                    // Where the record, map and image sit, which no build's rows change.
                    job.layout = TracedGpu::layout(slice, 0, (uint32_t)slotStride);
                    job.record.assign(job.layout.maskOffset, 0u);
                    TracedGpu::packSlice(slice, job.layout, &job.record);
                    // The run table would round the kernels as the CPU's FFT does not, and the
                    // device's run gather has no host path.
                    if (job.record[TracedGpu::kSlFlags] & TracedGpu::kSlHost) {
                        stats.reason = job.runs ? "runs-host-kernel" : "fft-host-kernel";

                        return eStatusFailed;
                    }
                    if (job.runs) {
                        const uint64_t runStride = (uint64_t)TracedGpu::kRunHeader + 4 * (slotStride - TracedGpu::kSlotHeader);
                        if (runStride > UINT32_MAX) {
                            stats.reason = "runs-scratch";

                            return eStatusFailed;
                        }
                        job.runStride = TracedGpu::runStride((uint32_t)slotStride);
                        job.probeRuns = probeRunsOf[4 * k + (std::size_t)g];
                        // BokehKernel::buildTraced()'s rounding: Kernel Precision's for a traced
                        // kernel; for an untraced one gatherKernel()'s, 32 levels when textured
                        // and the exact weights otherwise.
                        const double character = shared.traced.character;
                        const bool untraced = std::isfinite(character) && (character <= 0.);
                        BokehShapeParams plain = shared.shape;
                        plain.frontFilter = shared.traced.frontFilter;
                        const bool f64 = ctx.device().info().shaderFloat64 && !gpuRoundSinglePrecision();
                        int mode = shared.traced.fastRounding ? 0 : 1;
                        if (exactTracedRuns() || (untraced && !BokehKernel::isTextured(plain))) {
                            mode = 2;
                        } else if (untraced) {
                            mode = 0;
                        }
                        if (mode == 1) {
                            job.roundKernel = f64 ? gpu::GpuKernelId::zdefocus_round_accurate_f64 : gpu::GpuKernelId::zdefocus_round_accurate;
                        } else {
                            job.roundKernel = f64 ? gpu::GpuKernelId::zdefocus_round_fast_f64 : gpu::GpuKernelId::zdefocus_round_fast;
                        }
                        job.roundFlags = TracedGpu::kRoundSkipCells | ((mode == 2) ? TracedGpu::kRoundExact : 0u);
                        job.roundVariant = 1u << (2 * mode + (f64 ? 0 : 1));
                    }
                    // The device takes a kernel's group from its index, and a job builds only its
                    // group's kernels from index 0: its map plane and bits go where group 0's are read.
                    if (slice.iris.mask) {
                        job.record[TracedGpu::kSlMapOffset] += (uint32_t)g * TracedGpu::kMapFloats;
                    }
                    job.record[TracedGpu::kSlBlocked] = (job.record[TracedGpu::kSlBlocked] >> g) & 1u;
                    job.record[TracedGpu::kSlMapRead] = (job.record[TracedGpu::kSlMapRead] >> g) & 1u;
                    // The cells some pixel of the output blends, of those the probe's occupancy has
                    // when it has one: the others gather only zeros.
                    std::vector<unsigned char> wanted(job.count, 0);
                    parallelForCancellable((int)job.count, nThreads, cancel, [&](int at) {
                        const RectI& blend = blendRects[gridAt][(std::size_t)at];
                        if ((blend.x1 >= blend.x2) || (blend.y1 >= blend.y2)) {
                            return;
                        }
                        int i = 0;
                        int j = 0;
                        cellAt((uint32_t)at, &i, &j);
                        wanted[(std::size_t)at] = (!occupancy || occupancy->reads(k, g, i, j, io.output)) ? 1 : 0;
                    });
                    // Whichever rows a build's cells are in, it holds at least two rows of kernels.
                    const bool anyCell = std::find(wanted.begin(), wanted.end(), (unsigned char)1) != wanted.end();
                    const uint64_t kernelFloats = gpuFftKernelFloats(job.layout.slotStride) + job.runStride;
                    if (anyCell) {
                        const uint64_t fewest = (uint64_t)std::min<uint32_t>(job.rows, 2) * (uint64_t)job.columns;
                        const uint64_t fewestRegion = (uint64_t)job.layout.maskOffset + fewest * (kernelFloats - kTracedLookupFloats - TracedGpuQuery::kQueryFloats);
                        // Held rows span the whole width, so a strip holds no fewer columns.
                        const bool addressable = (uint64_t)job.layout.maskOffset + fewest * kernelFloats + 1 <= UINT32_MAX;
                        thinnestRegion = std::max(thinnestRegion, fewestRegion);
                        thinnestLookups = std::max(thinnestLookups, fewest * kTracedLookupFloats);
                        thinnestQueries = std::max(thinnestQueries, fewest * TracedGpuQuery::kQueryFloats);
                        if (!addressable || scratchOver(std::max(heldRegion, fewestRegion), std::max(heldLookups, fewest * kTracedLookupFloats), std::max(heldQueries, fewest * TracedGpuQuery::kQueryFloats))) {
                            return tooLarge(job.runs ? "runs-build-size" : "fft-build-size",
                                            addressable && !scratchOverAt(thinnestLayout, thinnestRanges, thinnestRegion, thinnestLookups, thinnestQueries));
                        }
                    }
                    if (job.runs && roundProbes) {
                        job.roundProbes.resize(job.count);
                        const std::pair<double, double> r(rx, ry);
                        parallelForCancellable((int)job.count, nThreads, cancel, [&](int c) {
                            ZDefocusRoundProbe& probe = job.roundProbes[(std::size_t)c];
                            probe.slice = (int)k;
                            probe.group = g;
                            cellAt((uint32_t)c, &probe.i, &probe.j);
                            const BokehTracedChoice choice = tracedKernelChoice(*table, params.traced, sliceLens, params.shape, u, rx, ry, infX, infY, job.capX, job.capY, g, probe.i, probe.j);
                            probe.cpuSteps = choice.stepsPerOctave;
                            probe.cpuOctaves = choice.octaves;
                            const BokehRunCache::Runs runs = tracedSliceRuns(params, context, *table, sliceLens, *cache, sliceList[k], r, g, probe.i, probe.j, cancelled);
                            if (runs) {
                                const LensCellCentre centre = lensCellCentre(*runs, job.capX, job.capY);
                                probe.cpuCentreX = centre.x;
                                probe.cpuCentreY = centre.y;
                            }
                        });
                    }
                    const StatsClock::time_point blocksStarted = StatsClock::now();
                    // Each cell's blocks found apart, then kept in cell order as one pass would.
                    std::vector<GpuFftCell> cellsAt(job.count);
                    std::vector<unsigned char> cellKept(job.count, 0);
                    const int maxPiece = gpuFftKernelPiece();
                    parallelForCancellable((int)job.count, nThreads, cancel, [&](int at) {
                        const uint32_t c = (uint32_t)at;
                        if (!wanted[c]) {
                            return;
                        }
                        const RectI& blend = blendRects[gridAt][c];
                        GpuFftCell& cell = cellsAt[c];
                        cell.heldI = c % job.columns;
                        cell.heldJ = c / job.columns;
                        cell.blend = blend;
                        if (job.runs) {
                            cellKept[c] = 1;

                            return;
                        }
                        // The blend moves a pixel by at most the caps.
                        cell.x1 = blend.x1 + io.output.x1 - domain.x1 - job.capX;
                        cell.y1 = blend.y1 + io.output.y1 - domain.y1 - job.capY;
                        cellKept[c] = gpuFftBlocks(blend.width() + 2 * job.capX, blend.height() + 2 * job.capY, job.capX, job.capY, maxPiece, &cell) ? 1 : 2;
                    });
                    if (cancel.check()) {
                        stats.reason = "cancelled";

                        return eStatusFailed;
                    }
                    for (uint32_t c = 0; c < job.count; ++c) {
                        if (cellKept[c] == 0) {
                            continue;
                        }
                        if (cellKept[c] == 2) {
                            stats.reason = "fft-cap";

                            return eStatusFailed;
                        }
                        const GpuFftCell& cell = cellsAt[c];
                        if (!job.runs) {
                            stats.fftBlocks += (uint64_t)cell.columns * (uint64_t)cell.rows * (uint64_t)cell.pieces();
                            stats.fftPieces += (uint64_t)cell.pieces();
                        }
                        job.cells.push_back(cell);
                    }
                    blockNs += nsSince(blocksStarted);
                    const StatsClock::time_point buildsStarted = StatsClock::now();
                    if (!planGpuFftBuilds(slice, fftBuildBudget, &job)) {
                        // A build holds up to three whole-width rows however few rows a strip has.
                        return tooLarge(job.runs ? "runs-build-size" : "fft-build-size", (uint64_t)job.layout.maskOffset + 3 * (uint64_t)job.columns * kernelFloats + 1 <= UINT32_MAX);
                    }
                    for (const GpuFftBuild& build : job.builds) {
                        const uint64_t kernelsHeld = build.count(job.columns);
                        heldRegion = std::max<uint64_t>(heldRegion, job.runs ? build.runOffset + kernelsHeld * (job.runStride + (job.roundProbes.empty() ? 0u : 2u)) : (uint64_t)build.layout.words);
                        heldLookups = std::max<uint64_t>(heldLookups, kernelsHeld * kTracedLookupFloats);
                        heldQueries = std::max<uint64_t>(heldQueries, kernelsHeld * TracedGpuQuery::kQueryFloats);
                    }
                    buildNs += nsSince(buildsStarted);
                    const StatsClock::time_point queryStarted = StatsClock::now();
                    const int channel = (colourTable && (g < 3)) ? g : 1;
                    std::vector<SliceQueries>::iterator reuse = std::find_if(sliceQueries.begin(), sliceQueries.end(), [&](const SliceQueries& q) {
                        return (q.channel == channel) && (q.rx == rx) && (q.ry == ry);
                    });
                    if (reuse == sliceQueries.end()) {
                        SliceQueries added;
                        added.channel = channel;
                        added.rx = rx;
                        added.ry = ry;
                        added.queries.assign((std::size_t)job.count * TracedGpuQuery::kQueryFloats, 0.f);
                        added.asked.assign(job.count, 0);
                        sliceQueries.push_back(std::move(added));
                        reuse = sliceQueries.end() - 1;
                    } else {
                        ++reusedQueries;
                    }
                    // The device reads the queries of every kernel its builds hold, and no others.
                    std::vector<uint32_t> asking;
                    for (const GpuFftBuild& build : job.builds) {
                        for (uint32_t c = build.row0 * job.columns; c < (build.row0 + build.rows) * job.columns; ++c) {
                            if (!reuse->asked[c]) {
                                reuse->asked[c] = 1;
                                asking.push_back(c);
                            }
                        }
                    }
                    SliceQueries& asked = *reuse;
                    meshOver = asked.meshOver;
                    parallelForCancellable((int)asking.size(), nThreads, cancel, [&](int at) {
                        const uint32_t c = asking[(std::size_t)at];
                        int i = 0;
                        int j = 0;
                        cellAt(c, &i, &j);
                        uint64_t meshSamples = 0;
                        // Once a kernel is past the budget the job falls back whatever the rest are.
                        const bool bound = !meshOver.load(std::memory_order_relaxed);
                        const TracedGpuQuery q = tracedGpuQueryAndMeshBound(*table, params.traced, sliceLens, params.shape, u, rx, ry, infX, infY, job.capX, job.capY, g, i, j, bound ? &meshSamples : nullptr);
                        std::copy(q.query, q.query + TracedGpuQuery::kQueryFloats, asked.queries.begin() + (std::ptrdiff_t)c * TracedGpuQuery::kQueryFloats);
                        if (meshSamples > kTracedMeshSampleBudget) {
                            meshOver = true;
                        }
                    });
                    asked.meshOver = meshOver;
                    job.queries = asked.queries;
                    queryNs += nsSince(queryStarted);
                    if (cancel.check()) {
                        stats.reason = "cancelled";

                        return eStatusFailed;
                    }
                    // The device would leave such a kernel to the host, and neither of its gathers
                    // has a host path.
                    if (meshOver) {
                        stats.reason = job.runs ? "runs-mesh-budget" : "fft-mesh-budget";

                        return eStatusFailed;
                    }
                    if (scratchOver(heldRegion, heldLookups, heldQueries)) {
                        return tooLarge(job.runs ? "runs-scratch-estimate" : "fft-scratch-estimate", !scratchOverAt(thinnestLayout, thinnestRanges, thinnestRegion, thinnestLookups, thinnestQueries));
                    }
                    if (job.runs) {
                        for (const GpuFftBuild& build : job.builds) {
                            stats.roundedKernels += build.count(job.columns);
                        }
                        stats.roundVariants |= job.roundVariant;
                    } else {
                        stats.fftCells += job.cells.size();
                        stats.fftBuilds += job.builds.size();
                    }
                    stats.occupiedCells += job.cells.size();
                    sliceOccupied = sliceOccupied || !job.cells.empty();
                    fftGroups.push_back(std::move(job));
                }
                stats.fftSlices += fftMask[k] ? 1 : 0;
                stats.occupiedSlices += sliceOccupied ? 1 : 0;
            }
            if (trace.active) {
                uint64_t prepCells = 0;
                for (const GpuFftGroup& job : fftGroups) {
                    prepCells += job.cells.size();
                }
                char line[320];
                std::snprintf(line, sizeof(line), "prep jobs=%zu reused_queries=%llu cells=%llu blend_ms=%.3f query_ms=%.3f blocks_ms=%.3f builds_ms=%.3f prep_ms=%.3f",
                              fftGroups.size(), (unsigned long long)reusedQueries, (unsigned long long)prepCells, 1e-6 * (double)blendNs, 1e-6 * (double)queryNs,
                              1e-6 * (double)blockNs, 1e-6 * (double)buildNs, millisecondsSince(prepStarted));
                trace.phase(line);
            }
        }
    }
    // Per slice and channel group, what its gather reads around a pixel, as the CPU's tile skip finds it.
    std::vector<ZDefocusReach> reaches(skipTiles ? 4 * sliceList.size() : 0);
    if (skipTiles && lensActive) {
        for (std::size_t k = 0; k < sliceList.size(); ++k) {
            for (int g = 0; g < groups; ++g) {
                if (groupSharp[k] & (1u << g)) {
                    continue;
                }
                double rx = 0.;
                double ry = 0.;
                radii(params, context, sliceList[k].coc, lens.groupScale(g), &rx, &ry);
                if (traced) {
                    int capX = 0;
                    int capY = 0;
                    tracedCaps(params, context, table.get(), sliceList[k].shapeCoc(), rx, ry, sliceList[k].shapeScale, &capX, &capY);
                    reaches[4 * k + (std::size_t)g] = radiusReach(capX, capY);
                } else {
                    reaches[4 * k + (std::size_t)g] = radiusReach(BokehKernel::extent(rx), BokehKernel::extent(ry));
                }
            }
        }
    }
    for (std::size_t k = 0; k < kernels.size(); ++k) {
        const BokehKernel& kernel = kernels[k];
        const std::vector<BokehRun> runs = kernel.isIdentity() ? std::vector<BokehRun>() : kernel.runs();
        if (skipTiles) {
            reaches[4 * k] = runsReach(runs);
        }
        runOffsets.push_back((uint32_t)meta.size());
        runCounts.push_back((uint32_t)runs.size());
        for (const BokehRun& run : runs) {
            meta.push_back((uint32_t)run.dy);
            meta.push_back((uint32_t)run.dx0);
            meta.push_back((uint32_t)run.length);
            meta.push_back(std::bit_cast<uint32_t>(run.weight));
        }
    }

    const uint64_t width = (uint64_t)domain.width();
    const uint64_t height = (uint64_t)domain.height();
    const uint64_t n = (uint64_t)nComps;
    const uint64_t pixels = width * height;
    const uint64_t nBlocks = (width + kGpuBlock - 1) / kGpuBlock;
    const uint64_t outPixels = (uint64_t)io.output.width() * (uint64_t)io.output.height();
    const uint64_t tileColumns = skipTiles ? (width + kOccupancyTile - 1) / kOccupancyTile : 0;
    const uint64_t tileRows = skipTiles ? (height + kOccupancyTile - 1) / kOccupancyTile : 0;
    std::size_t tileHeader = 0;
    if (skipTiles) {
        tileHeader = meta.size();
        meta[kGpuMetaTiles] = (uint32_t)tileHeader;
        meta.resize(tileHeader + 6, 0u);
        meta[tileHeader] = (uint32_t)kOccupancyTile;
        meta[tileHeader + 1] = (uint32_t)tileColumns;
        meta[tileHeader + 2] = (uint32_t)tileRows;
        meta[tileHeader + 5] = (uint32_t)meta.size();
        for (const ZDefocusReach& reach : reaches) {
            meta.push_back((uint32_t)reach.x0);
            meta.push_back((uint32_t)reach.x1);
            meta.push_back((uint32_t)reach.y0);
            meta.push_back((uint32_t)reach.y1);
        }
    }
    // The tiles are zeroed with the composite, so that no tile holds a slice's mark before that
    // slice's passes put it there, and the FFT sums too, which the composite zeroes again as it
    // reads them.
    const ZDefocusGpuWorkLayout layoutFloats = workLayout(!fftGroups.empty());
    const uint64_t tileOffset = layoutFloats.tileOffset;
    const uint64_t fftSumsOffset = layoutFloats.fftSumsOffset;
    const uint64_t fftSumsFloats = layoutFloats.fftSumsFloats;
    const uint64_t groupAccOffset = layoutFloats.groupAccOffset;
    const uint64_t slotOffset = layoutFloats.slotOffset;
    const uint64_t sampleOffset = layoutFloats.sampleOffset;
    const uint64_t colourOffset = layoutFloats.colourOffset;
    const uint64_t floodOffset = layoutFloats.floodOffset;
    const uint64_t fillOffset = layoutFloats.fillOffset;
    const uint64_t boxOffset = layoutFloats.boxOffset;
    const uint64_t localOffset = layoutFloats.localOffset;
    const uint64_t totalOffset = layoutFloats.totalOffset;
    const uint64_t totalFloats = layoutFloats.totalFloats;
    std::vector<uint64_t> compositeTaps(sliceList.size(), 1);
    uint64_t recordingWork = pixels * (5 + ((snap || unmix) ? 10 : 0) + (unmix ? 10 : 0));
    // The Slices output lists the slices without gathering them, leaving sliceSharp and the run
    // tables empty.
    for (std::size_t k = 0; gathers && (k < sliceList.size()); ++k) {
        if (fill) {
            recordingWork += pixels * (20 + 9 * (uint64_t)floodSteps.size());
        }
        if (!sliceSharp[k]) {
            compositeTaps[k] = std::max<uint64_t>(1, lensActive ? sliceTaps[k] : 2 * (uint64_t)runCounts[k]);
            recordingWork += pixels;
        }
        recordingWork += outPixels * compositeTaps[k];
    }
    // An FFT line pass's butterflies, which each pass is charged as it is recorded so that no
    // command buffer holds a whole transform's planes; and per gather its build. Every block
    // transforms its kernel's piece, which its batch's other blocks may not share.
    const auto fftLinesWork = [](int n, uint32_t lines) { return gpuFftLinesWork(n, lines); };
    // A run gather's kernel is charged its rounding per tap, and its blend per pixel the runs it
    // reads: four cells' worth of the probe kernel's, there being four only across the cells'
    // edge bands, and never more than the kernel has taps.
    const auto roundWork = [](const GpuFftGroup& job) {
        return (uint64_t)std::ceil((double)(job.layout.slotStride - TracedGpu::kSlotHeader) * kTracedQuantiseCostPerTap);
    };
    const auto runsPixelWork = [](const GpuFftGroup& job) {
        const uint64_t taps = std::max<uint64_t>(1, job.layout.slotStride - TracedGpu::kSlotHeader);

        return job.probeRuns ? std::min<uint64_t>(taps, 4 * job.probeRuns) : taps;
    };
    for (const GpuFftGroup& job : fftGroups) {
        for (const GpuFftBuild& build : job.builds) {
            recordingWork += (uint64_t)build.count(job.columns) * (job.layout.slotStride + kTracedLookupThreads);
            if (job.runs) {
                recordingWork += (uint64_t)build.count(job.columns) * roundWork(job) + build.blend.area() * runsPixelWork(job);
            }
        }
        if (job.runs) {
            continue;
        }
        for (const GpuFftCell& cell : job.cells) {
            const uint64_t points = (uint64_t)cell.nx * (uint64_t)cell.ny;
            const uint64_t pairs = (job.planes + 1) / 2;
            const uint64_t blocks = (uint64_t)cell.columns * (uint64_t)cell.rows;
            const uint64_t transform = fftLinesWork(cell.nx, (uint32_t)cell.ny) + fftLinesWork(cell.ny, (uint32_t)cell.nx);
            const uint64_t block = transform + points + 2 * points * job.planes + pairs * (2 * transform + points);
            recordingWork += (uint64_t)cell.pieces() * blocks * block;
        }
    }
    // Set ahead of planGpuFftBatches(), whose batches hold a command buffer's work each, so that
    // they are planned to the work the recording's command buffers end at.
    struct BatchFloorScope {
        gpu::GpuRecordContext& ctx;
        const uint64_t previous;
        ~BatchFloorScope() { ctx.setBatchWorkFloor(previous); }
    } floorScope { ctx, ctx.batchWorkFloor() };
    ctx.setBatchWorkFloor(std::max(floorScope.previous, (recordingWork + kGpuMaxCommandBuffers - 1) / kGpuMaxCommandBuffers));
    // The FFT and run gathers' scratch: one traced build's region, with a run build's run slots,
    // which each slice's groups take in turn, every grid's cell ranges, then the slabs of the
    // largest batch, side by side.
    const auto evenFloats = [](uint64_t v) { return (v + 1) & ~(uint64_t)1; };
    uint64_t tracedOffset = 0;
    uint64_t rangesOffset = 0;
    uint64_t slabsOffset = 0;
    uint64_t lookupFloats = 0;
    uint64_t queryFloats = 0;
    uint64_t fftEnd = totalOffset + totalFloats;
    const std::vector<uint32_t>* tableWords = nullptr;
    if (!fftGroups.empty()) {
        tableWords = &table->gpuLayout().words;
        if (tableWords->empty()) {
            stats.reason = "fft-table";

            return eStatusFailed;
        }
        uint64_t regionFloats = 0;
        for (const GpuFftGroup& job : fftGroups) {
            for (const GpuFftBuild& build : job.builds) {
                regionFloats = std::max<uint64_t>(regionFloats, job.runs ? build.runOffset + (uint64_t)build.count(job.columns) * (job.runStride + (job.roundProbes.empty() ? 0u : 2u)) : (uint64_t)build.layout.words);
                lookupFloats = std::max<uint64_t>(lookupFloats, (uint64_t)build.count(job.columns) * kTracedLookupFloats);
                queryFloats = std::max<uint64_t>(queryFloats, (uint64_t)build.count(job.columns) * TracedGpuQuery::kQueryFloats);
            }
        }
        tracedOffset = evenFloats(fftEnd);
        rangesOffset = evenFloats(tracedOffset + regionFloats);
        slabsOffset = evenFloats(rangesOffset + fftRanges.size());
        // The slabs take what the scratch has left, so that batching never leaves a frame to the CPU
        // that one block at a time fits. A batch's passes are charged as one, so that no dispatch is
        // charged past a command buffer's work.
        const uint64_t limit = ctx.maxScratchBytes();
        const uint64_t heldFloats = std::max<uint64_t>(slabsOffset, slabsOffset - (totalOffset + totalFloats) + fftSumsFloats + lookupFloats + queryFloats + tableWords->size());
        const uint64_t leftBytes = (heldFloats * sizeof(float) < limit) ? limit - heldFloats * sizeof(float) : 0;
        const uint64_t slabBudget = std::min(gpuFftSlabBudgetFor(limit), leftBytes);
        const uint64_t batchWorkNow = ctx.batchWork();
        uint64_t slabsFloats = 0;
        for (GpuFftGroup& job : fftGroups) {
            if (job.runs) {
                continue;
            }
            planGpuFftBatches(slabBudget, batchWorkNow, &job);
            for (const GpuFftBuild& build : job.builds) {
                for (const GpuFftBatch& batch : build.batches) {
                    slabsFloats = std::max<uint64_t>(slabsFloats, (uint64_t)batch.count * batch.slab.floats);
                }
                stats.fftBatches += build.batches.size();
            }
        }
        fftEnd = slabsOffset + slabsFloats;
        stats.fftBytes = (fftEnd - (totalOffset + totalFloats) + fftSumsFloats + lookupFloats + queryFloats) * sizeof(float) + tableWords->size() * sizeof(uint32_t);
        if ((fftEnd > UINT32_MAX) || (fftEnd * sizeof(float) > limit) || (lookupFloats * sizeof(float) > limit) || (stats.fftBytes > limit)) {
            stats.reason = "fft-scratch";

            return eStatusFailed;
        }
    }
    // Each slice's entry for the composite: its groups that gather into sums, by FFT or by the
    // device's runs, and those sums; then each block's record, and each run build's.
    std::vector<uint32_t> sumsMask(sliceList.size(), 0u);
    std::vector<uint32_t> fftEntries(sliceList.size(), 0u);
    for (std::size_t k = 0; k < sliceList.size(); ++k) {
        sumsMask[k] = fftMask[k] | runMask[k];
        if (sumsMask[k]) {
            fftEntries[k] = (uint32_t)meta.size();
            meta.push_back(sumsMask[k]);
            meta.push_back((uint32_t)fftSumsOffset);
        }
    }
    for (GpuFftGroup& job : fftGroups) {
        for (GpuFftBuild& build : job.builds) {
            const uint32_t firstKernel = build.row0 * job.columns;
            if (job.runs) {
                build.runsRecord = meta.size();
                // As the FFT's slots, the bases wrap back before a build holding only later rows.
                const uint32_t record[kGpuRunsRecordWords] = {
                    (uint32_t)job.group,
                    (uint32_t)(tracedOffset + build.runOffset) - firstKernel * job.runStride,
                    job.runStride,
                    (uint32_t)(tracedOffset + build.layout.maskOffset) - firstKernel,
                    build.ownRow0,
                    build.ownRow1,
                    (uint32_t)build.blend.x1,
                    (uint32_t)build.blend.y1,
                    (uint32_t)build.blend.width(),
                    (uint32_t)build.blend.height(),
                    (uint32_t)fftSumsOffset,
                };
                meta.insert(meta.end(), record, record + kGpuRunsRecordWords);
                continue;
            }
            // The device finds a cell's slot from its index in the whole grid, so the base of a build
            // holding only later rows lies before its first slot; uint arithmetic wraps back to it.
            const uint32_t runSlots = (uint32_t)(tracedOffset + build.layout.slotOffset) - firstKernel * job.layout.slotStride;
            for (GpuFftBatch& batch : build.batches) {
                batch.header = meta.size();
                const uint32_t header[kGpuFftBatchWords] = {
                    batch.count,
                    (uint32_t)batch.blend.x1,
                    (uint32_t)batch.blend.y1,
                    (uint32_t)batch.blend.width(),
                    (uint32_t)batch.blend.height(),
                };
                meta.insert(meta.end(), header, header + kGpuFftBatchWords);
                uint32_t kernelSlab = 0;
                for (uint32_t z = 0; z < batch.count; ++z) {
                    const GpuFftSlabRef& ref = build.slabs[batch.first + z];
                    if ((z > 0) && ((ref.cell != build.slabs[batch.first + z - 1].cell) || (ref.piece != build.slabs[batch.first + z - 1].piece))) {
                        kernelSlab = z;
                    }
                    const GpuFftCell& cell = job.cells[ref.cell];
                    const uint32_t kernelIndex = cell.heldJ * job.columns + cell.heldI - firstKernel;
                    const uint64_t slab = slabsOffset + (uint64_t)z * batch.slab.floats;
                    int pieceX = 0;
                    int pieceY = 0;
                    int pieceWidth = 0;
                    int pieceHeight = 0;
                    gpuFftPiece(job.capX, cell.pieceWidth, ref.piece % cell.pieceColumns, &pieceX, &pieceWidth);
                    gpuFftPiece(job.capY, cell.pieceHeight, ref.piece / cell.pieceColumns, &pieceY, &pieceHeight);
                    const int r = ref.block / cell.columns;
                    const int c = ref.block % cell.columns;
                    const uint32_t record[kGpuFftRecordWords] = {
                        (uint32_t)job.group,
                        cell.heldI,
                        cell.heldJ,
                        runSlots,
                        job.layout.slotStride,
                        (uint32_t)pieceX,
                        (uint32_t)pieceY,
                        (uint32_t)(cell.x1 + c * cell.blockWidth),
                        (uint32_t)(cell.y1 + r * cell.blockHeight),
                        (uint32_t)cell.blockWidth,
                        (uint32_t)cell.blockHeight,
                        (uint32_t)cell.nx,
                        (uint32_t)(slab + batch.slab.planes),
                        (uint32_t)cell.nx * (uint32_t)cell.ny,
                        (uint32_t)(slab + batch.slab.planes),
                        (uint32_t)cell.blend.x1,
                        (uint32_t)cell.blend.y1,
                        (uint32_t)cell.blend.width(),
                        (uint32_t)cell.blend.height(),
                        (uint32_t)fftSumsOffset,
                        (uint32_t)(tracedOffset + build.layout.maskOffset + kernelIndex),
                        (uint32_t)pieceWidth,
                        (uint32_t)pieceHeight,
                        (uint32_t)slab,
                        kernelSlab,
                    };
                    meta.insert(meta.end(), record, record + kGpuFftRecordWords);
                }
            }
        }
    }
    const uint64_t workFloats = std::max<uint64_t>(1, fftEnd);
    // Past what one binding reaches the device cannot run the passes; below it, scratch() refuses
    // what the pool's VRAM budget cannot hold, and the region evicts, splits into strips or falls back.
    if ((workFloats > UINT32_MAX) || (meta.size() > UINT32_MAX) || (workFloats * sizeof(float) > ctx.maxScratchBytes()) || ((uint64_t)meta.size() * sizeof(uint32_t) > ctx.maxScratchBytes())) {
        stats.reason = "work-size";

        return eStatusFailed;
    }
    meta[kGpuMetaSlot] = (uint32_t)slotOffset;
    meta[kGpuMetaColours] = (uint32_t)colourOffset;
    meta[kGpuMetaFlood] = (uint32_t)floodOffset;
    meta[kGpuMetaFill] = (uint32_t)fillOffset;
    meta[kGpuMetaBox] = (uint32_t)boxOffset;
    meta[kGpuMetaGroupAcc] = (uint32_t)groupAccOffset;
    if (skipTiles) {
        meta[tileHeader + 3] = (uint32_t)tileOffset;
        meta[tileHeader + 4] = (uint32_t)(tileOffset + tileColumns * tileRows);
    }

    gpu::GpuBuffer* metaBuffer = nullptr;
    gpu::GpuBuffer* work = nullptr;
    if (!ctx.scratch(meta.size() * sizeof(uint32_t), metaBuffer) || !metaBuffer) {
        return failed("meta-scratch", "meta-scratch-oom");
    }
    if (!ctx.scratch(workFloats * sizeof(float), work) || !work) {
        return failed("work-scratch", "work-scratch-oom");
    }
    stats.scratchBytes += (uint64_t)meta.size() * sizeof(uint32_t) + workFloats * sizeof(float);
    if (!ctx.uploadBuffer(*metaBuffer, 0, std::as_bytes(std::span<const uint32_t>(meta)))) {
        return failed("meta-upload", "meta-upload-oom");
    }

    ZDefocusGpuBuffers buffers;
    buffers.source = metaBuffer;
    buffers.depth = metaBuffer;
    buffers.meta = metaBuffer;
    buffers.work = work;
    buffers.out = io.filtered.buffer;

    ZDefocusGpuParams base {};
    base.domX1 = domain.x1;
    base.domY1 = domain.y1;
    base.domWidth = (uint32_t)width;
    base.domHeight = (uint32_t)height;
    base.channels = (uint32_t)nComps;
    base.nBlocks = (uint32_t)nBlocks;
    base.sampleOffset = (uint32_t)sampleOffset;
    base.localOffset = (uint32_t)localOffset;
    base.totalOffset = (uint32_t)totalOffset;
    base.accOffset = (uint32_t)layoutFloats.tableFloats;
    base.flags = (params.highlight.isActive() && gathers) ? kGpuBoost : 0u;
    if (dof.units() == DepthUnits::InverseDistance) {
        base.flags |= kGpuInverseDistance;
    }
    if (params.adjustsDepth()) {
        base.flags |= kGpuDepthAdjust;
    }
    if (lensActive) {
        base.flags |= kGpuLens;
        if (traced) {
            base.flags |= kGpuBlend;
        }
    }
    if (io.edgeMode == EdgeMode::Black) {
        base.flags |= kGpuEdgeBlack;
    }
    if (snap) {
        base.flags |= kGpuSnap;
    }
    if (unmix) {
        base.flags |= kGpuUnmix;
    }
    if (fill) {
        base.flags |= kGpuFill;
    }
    if (splitOutput) {
        base.flags |= kGpuEdgeSplitOutput;
    }
    if (params.output == ZDefocusOutput::DefocusError) {
        base.flags |= kGpuDefocusErrorOutput;
    }
    if (skipTiles) {
        base.flags |= kGpuSkipTiles;
    }
    base.threshold = params.highlight.threshold;
    base.gain = params.highlight.gain;
    base.gamma = params.highlight.gamma;
    base.rolloff = params.highlight.rolloff;
    if (depth->view.buffer) {
        const int component = stageGpuMaskViewComponent(depthLayer, depthChannel, depth->view.nComps);
        if ((component < 0) || (component >= depth->view.nComps) || ((depth->view.byteOffset % sizeof(float)) != 0)) {
            stats.reason = "depth-view";

            return eStatusFailed;
        }
        const gpu::GpuBlurImage image = PassExec::toGpuBlurImage(depth->view);
        if (!gpuFloatIndex(image, depth->view.bounds.x1, depth->view.bounds.y1, depth->view.nComps, &base.depthOffset)) {
            stats.reason = "depth-view";

            return eStatusFailed;
        }
        base.depthStride = image.strideFloats;
        base.flags |= kGpuHasDepth | ((uint32_t)depth->view.nComps << 16) | ((uint32_t)component << 24);
        buffers.depth = depth->view.buffer;
    }
    if (io.source.buffer && !PassExec::isEmptyRect(io.sourceValid)) {
        const gpu::GpuBlurImage source = PassExec::toGpuBlurImage(io.source);
        base.srcX1 = io.sourceValid.x1;
        base.srcY1 = io.sourceValid.y1;
        base.srcX2 = io.sourceValid.x2;
        base.srcY2 = io.sourceValid.y2;
        base.srcStride = source.strideFloats;
        if (!gpuFloatIndex(source, io.sourceValid.x1, io.sourceValid.y1, nComps, &base.srcOffset)) {
            stats.reason = "source-view";

            return eStatusFailed;
        }
        buffers.source = io.source.buffer;
    }
    const gpu::GpuBlurImage filtered = PassExec::toGpuBlurImage(io.filtered);
    base.outX1 = io.output.x1;
    base.outY1 = io.output.y1;
    base.outWidth = (uint32_t)io.output.width();
    base.outHeight = (uint32_t)io.output.height();
    base.dstStride = filtered.strideFloats;
    if (!gpuFloatIndex(filtered, io.output.x1, io.output.y1, nComps, &base.dstOffset)) {
        stats.reason = "output-view";

        return eStatusFailed;
    }

    if (params.output == ZDefocusOutput::FocalPlane) {
        return dispatchZDefocus(ctx, gpu::GpuKernelId::zdefocus_focal, buffers, base, base.outWidth, base.outHeight) ? eStatusOK : failed("focal-pass", "focal-pass-oom");
    }
    if (splitOutput) {
        if (snap || unmix) {
            const gpu::GpuKernelId load = ctx.device().info().shaderFloat64 ? gpu::GpuKernelId::zdefocus_load_f64 : gpu::GpuKernelId::zdefocus_load;
            for (const gpu::GpuKernelId kernel : { load, gpu::GpuKernelId::zdefocus_edges, gpu::GpuKernelId::zdefocus_unmix }) {
                if ((kernel == gpu::GpuKernelId::zdefocus_unmix) && !unmix) {
                    continue;
                }
                if (!dispatchZDefocus(ctx, kernel, buffers, base, base.domWidth, base.domHeight)) {
                    return failed("edge-split-pass", "edge-split-pass-oom");
                }
                ctx.computeBarrier();
            }
        }

        return dispatchZDefocus(ctx, gpu::GpuKernelId::zdefocus_edge_split, buffers, base, base.outWidth, base.outHeight) ? eStatusOK : failed("edge-split-pass", "edge-split-pass-oom");
    }
    if (!gathers) {
        if (params.output == ZDefocusOutput::Slices) {
            base.flags |= kGpuSlicesOutput;
        }

        return dispatchZDefocus(ctx, gpu::GpuKernelId::zdefocus_debug, buffers, base, base.outWidth, base.outHeight) ? eStatusOK : failed("debug-pass", "debug-pass-oom");
    }

    if (!ctx.fillBuffer(*work, (layoutFloats.tableFloats + layoutFloats.accFloats + layoutFloats.tileFloats + fftSumsFloats) * sizeof(float), 0u)) {
        return failed("work-fill", "work-fill-oom");
    }
    gpu::GpuBuffer* lensBuffer = nullptr;
    gpu::GpuBuffer* queryBuffer = nullptr;
    gpu::GpuBuffer* lookupBuffer = nullptr;
    if (!fftGroups.empty()) {
        if (!ctx.scratch(tableWords->size() * sizeof(uint32_t), lensBuffer) || !lensBuffer || !ctx.scratch(std::max<uint64_t>(1, queryFloats) * sizeof(float), queryBuffer) || !queryBuffer
            || !ctx.scratch(std::max<uint64_t>(1, lookupFloats) * sizeof(float), lookupBuffer) || !lookupBuffer) {
            return failed("fft-buffers", "fft-buffers-oom");
        }
        stats.scratchBytes += (uint64_t)tableWords->size() * sizeof(uint32_t) + (std::max<uint64_t>(1, queryFloats) + std::max<uint64_t>(1, lookupFloats)) * sizeof(float);
        if (!ctx.uploadBuffer(*lensBuffer, 0, std::as_bytes(std::span<const uint32_t>(*tableWords)))
            || (!fftRanges.empty() && !ctx.uploadBuffer(*work, rangesOffset * sizeof(float), std::as_bytes(std::span<const uint32_t>(fftRanges))))) {
            return failed("fft-upload", "fft-upload-oom");
        }
    }
    const std::shared_ptr<ZDefocusGpuPhaseTimes> phaseTimes = ZDefocusGpuPhaseTimes::create(ctx.device(), stats.active, "window=" + std::to_string(stats.width) + "x" + std::to_string(stats.height) + " lens=" + stats.lens);
    if (phaseTimes) {
        ctx.hold(phaseTimes);
    }
    const auto timePhase = [&](ZDefocusGpuPhase phase) {
        if (phaseTimes) {
            phaseTimes->mark(ctx, phase);
        }
    };
    const auto pass = [&](gpu::GpuKernelId kernel, const ZDefocusGpuParams& p, uint32_t threadsX, uint32_t threadsY, uint32_t threadsZ = 1) {
        timePhase(zdefocusGpuPhase(kernel));
        if (!dispatchZDefocus(ctx, kernel, buffers, p, threadsX, threadsY, threadsZ)) {
            return false;
        }
        trace.dispatched(kernel, threadsX, threadsY, threadsZ, traceSlice);
        ctx.computeBarrier();

        return true;
    };
    // Each pass is charged as it is recorded, and the composite in bands of rows, so that the
    // submits a stop falls between hold a bounded share of the work however wide the gather.
    const auto charged = [&](gpu::GpuKernelId kernel, const ZDefocusGpuParams& p, uint32_t threadsX, uint32_t threadsY, uint64_t work) {
        return pass(kernel, p, threadsX, threadsY) && (bool)ctx.chargeWork(work);
    };
    const std::size_t firstBatch = ctx.batchCount();
    if (trace.active) {
        trace.phase("record domain=" + std::to_string(base.domWidth) + "x" + std::to_string(base.domHeight) + " blocks=" + std::to_string(base.nBlocks) + " slices=" + std::to_string(sliceList.size())
                    + " flood_steps=" + std::to_string(floodSteps.size()) + " work=" + std::to_string(recordingWork) + " batch_floor=" + std::to_string(ctx.batchWorkFloor()));
        for (std::size_t k = 0; k < sliceList.size(); ++k) {
            trace.phase("slice=" + std::to_string(k) + " sharp=" + std::to_string((int)sliceSharp[k]) + " fft_mask=" + std::to_string(fftMask[k]) + " run_mask=" + std::to_string(runMask[k]) + " runs=" + std::to_string(runCounts[k])
                        + " taps=" + std::to_string(compositeTaps[k]));
        }
        for (const GpuFftGroup& job : fftGroups) {
            int maxNx = 0;
            int maxNy = 0;
            uint64_t blocks = 0;
            for (const GpuFftCell& cell : job.cells) {
                maxNx = std::max(maxNx, cell.nx);
                maxNy = std::max(maxNy, cell.ny);
                blocks += (uint64_t)cell.columns * (uint64_t)cell.rows * (uint64_t)cell.pieces();
            }
            trace.phase(std::string(job.runs ? "runs-job" : "fft-job") + " slice=" + std::to_string(job.slice) + " group=" + std::to_string(job.group) + " kernels=" + std::to_string(job.count) + " cells=" + std::to_string(job.cells.size())
                        + " builds=" + std::to_string(job.builds.size()) + " n=" + std::to_string(maxNx) + "x" + std::to_string(maxNy) + " blocks=" + std::to_string(blocks) + " cap=" + std::to_string(job.capX) + "x" + std::to_string(job.capY) + " planes="
                        + std::to_string(job.planes) + " slot_stride=" + std::to_string(job.layout.slotStride) + " mesh_tiles=" + std::to_string(TracedGpu::meshTiles(job.capX, job.capY)));
        }
    }

    const gpu::GpuKernelId load = ctx.device().info().shaderFloat64 ? gpu::GpuKernelId::zdefocus_load_f64 : gpu::GpuKernelId::zdefocus_load;
    if (!charged(load, base, base.domWidth, base.domHeight, pixels * 5)) {
        return failed("source-pass", "source-pass-oom");
    }
    if ((snap || unmix) && !charged(gpu::GpuKernelId::zdefocus_edges, base, base.domWidth, base.domHeight, pixels * 10)) {
        return failed("edges-pass", "edges-pass-oom");
    }
    if (unmix && !charged(gpu::GpuKernelId::zdefocus_unmix, base, base.domWidth, base.domHeight, pixels * 10)) {
        return failed("unmix-pass", "unmix-pass-oom");
    }
    if (!pass(gpu::GpuKernelId::zdefocus_groups, base, 1, 1)) {
        return failed("groups-pass", "groups-pass-oom");
    }
    // The phase the line transforms recorded now are timed under.
    ZDefocusGpuPhase fftLinesPhase = ZDefocusGpuPhase::FftBlocks;
    // Each FFT pass runs over `slabs` blocks along z, block z's scratch f.slabFloats past block 0's.
    const auto fftLines = [&](int n, uint32_t lines, uint32_t slabs, ZDefocusFftGpuParams f) {
        f.lines = lines;
        timePhase(fftLinesPhase);
        const uint32_t perGroup = gpuFftLinesPerGroup(n);
        const uint32_t threadsX = perGroup * (uint32_t)n / 4;
        const uint32_t groupsY = (lines + perGroup - 1) / perGroup;
        if (!ctx.dispatch(gpuFftLines(n), { work, work, work }, f, { threadsX, groupsY, slabs })) {
            return false;
        }
        trace.dispatched(gpuFftLines(n), threadsX, groupsY, slabs, traceSlice);
        ctx.computeBarrier();

        return (bool)ctx.chargeWork(slabs * fftLinesWork(n, lines));
    };
    const auto fftPass = [&](gpu::GpuKernelId kernel, const ZDefocusFftGpuParams& f, uint32_t threadsX, uint32_t threadsY, uint32_t slabs) {
        timePhase(zdefocusGpuPhase(kernel));
        if (!ctx.dispatch(kernel, { work, work, work }, f, { threadsX, threadsY, slabs })) {
            return false;
        }
        trace.dispatched(kernel, threadsX, threadsY, slabs, traceSlice);
        ctx.computeBarrier();

        return (bool)ctx.chargeWork((uint64_t)slabs * threadsX * threadsY);
    };
    // The packed f.nx x f.ny spectrum of the inWidth x inHeight planes at realA and realB, the rest
    // 0: the rows' transforms of nx points, then the columns' of ny.
    const auto fftForward = [&](ZDefocusFftGpuParams f, uint32_t slabs, uint32_t realA, uint32_t realB, bool hasB, uint32_t realStride, uint32_t inWidth, uint32_t inHeight) {
        const uint32_t nx = f.nx;
        const uint32_t ny = f.ny;
        const uint32_t shared = f.flags & kGpuFftSharedKernel;
        f.flags = shared | kGpuFftLoadReal | (hasB ? kGpuFftHasB : 0u);
        f.realOffsetA = realA;
        f.realOffsetB = realB;
        f.realStride = realStride;
        f.realWidth = inWidth;
        f.realHeight = inHeight;
        f.lineStride = nx;
        f.elemStride = 1;
        if (!fftLines((int)nx, ny, slabs, f)) {
            return false;
        }
        f.flags = shared;
        f.lineStride = 1;
        f.elemStride = nx;

        return fftLines((int)ny, nx, slabs, f);
    };
    const auto fftInverse = [&](ZDefocusFftGpuParams f, uint32_t slabs, uint32_t realA, uint32_t realB, bool hasB) {
        const uint32_t nx = f.nx;
        const uint32_t ny = f.ny;
        f.flags = kGpuFftInverse;
        f.lineStride = 1;
        f.elemStride = nx;
        if (!fftLines((int)ny, nx, slabs, f)) {
            return false;
        }
        f.flags = kGpuFftInverse | kGpuFftStoreReal | (hasB ? kGpuFftHasB : 0u);
        f.realOffsetA = realA;
        f.realOffsetB = realB;
        f.realWidth = nx;
        f.realHeight = ny;
        f.lineStride = nx;
        f.elemStride = 1;

        return fftLines((int)nx, ny, slabs, f);
    };
    // Slice k's gathers into sums: per channel group the traced build of the kernels its needed
    // tiles read, then by FFT per batch of blocks each block's kernel piece's spectrum and
    // convolved planes, which the batch's blend adds to the slice's sums block after block, or by
    // runs each kernel rounded into its run slot and the build's cells' run gathers blended.
    const auto recordFft = [&](std::size_t k, const ZDefocusGpuParams& p) {
        const uint32_t mark = (uint32_t)k + 1u;
        const uint32_t base = (uint32_t)tracedOffset;
        const int32_t x1 = io.output.x1 - domain.x1;
        const int32_t y1 = io.output.y1 - domain.y1;
        for (const GpuFftGroup& job : fftGroups) {
            if (job.slice != k) {
                continue;
            }
            // Blocks in order, so that the blends add to the sums as one build of every row would.
            for (const GpuFftBuild& build : job.builds) {
                const uint32_t count = build.count(job.columns);
                const uint32_t firstKernel = build.row0 * job.columns;
                std::vector<uint32_t> region = job.record;
                region[TracedGpu::kSlMapOffset] += base;
                region[TracedGpu::kSlFilterImage] += base;
                region.resize((std::size_t)build.layout.maskOffset + count, skipTiles ? 0u : std::bit_cast<uint32_t>((float)mark));
                if (!ctx.uploadBuffer(*work, (uint64_t)base * sizeof(float), std::as_bytes(std::span<const uint32_t>(region)))
                    || !ctx.uploadBuffer(*queryBuffer, 0, std::as_bytes(std::span<const float>(job.queries).subspan((std::size_t)firstKernel * TracedGpuQuery::kQueryFloats, (std::size_t)count * TracedGpuQuery::kQueryFloats)))) {
                    return false;
                }
                TracedGpu::TracedParams tp;
                tp.count = count;
                tp.slice = (uint32_t)k;
                tp.flags = TracedGpu::kSkipCells;
                tp.sliceOffset = base;
                tp.maskOffset = base + build.layout.maskOffset;
                tp.slotOffset = base + build.layout.slotOffset;
                tp.slotStride = job.layout.slotStride;
                tp.cellColumns = job.columns;
                tp.cellRows = build.rows;
                tp.jBase = (int32_t)build.row0;
                tp.groups = 1;
                tp.groupMask = 1;
                tp.tileColumns = (uint32_t)tileColumns;
                tp.tileRows = (uint32_t)tileRows;
                tp.tileOffset = (uint32_t)(tileOffset + tileColumns * tileRows * (1 + (uint64_t)job.group));
                tp.tile = (uint32_t)kOccupancyTile;
                tp.rangeOffset = (uint32_t)(rangesOffset + fftRangeStart[job.grid]);
                tp.x1 = x1;
                tp.x2 = x1 + io.output.width();
                tp.y1 = y1;
                tp.y2 = y1 + io.output.height();
                tp.meshOffset = base + build.layout.meshOffset;
                tp.meshTiles = std::max(1u, TracedGpu::meshTiles(job.capX, job.capY));
                const auto tracedPass = [&](gpu::GpuKernelId kernel, uint32_t threadsX, uint32_t threadsY, uint32_t threadsZ) {
                    timePhase(zdefocusGpuPhase(kernel));
                    if (!ctx.dispatch(kernel, { lensBuffer, queryBuffer, lookupBuffer, work, work }, tp, { threadsX, threadsY, threadsZ })) {
                        return false;
                    }
                    trace.dispatched(kernel, threadsX, threadsY, threadsZ, traceSlice);
                    ctx.computeBarrier();

                    return true;
                };
                if (skipTiles) {
                    const uint32_t tile = (uint32_t)kOccupancyTile;
                    const uint32_t tilesX = (uint32_t)(tp.x2 - 1) / tile - (uint32_t)tp.x1 / tile + 1;
                    const uint32_t tilesY = (uint32_t)(tp.y2 - 1) / tile - (uint32_t)tp.y1 / tile + 1;
                    if (!tracedPass(gpu::GpuKernelId::zdefocus_traced_cells, tilesX, tilesY, 1)) {
                        return false;
                    }
                }
                if (!tracedPass(gpu::GpuKernelId::zdefocus_traced_lookup, kTracedLookupThreads, count, 1) || !tracedPass(gpu::GpuKernelId::zdefocus_traced_build, TracedGpu::kBuildThreads, count, 1)) {
                    return false;
                }
                // The spot mesh's sums and splat take far more workgroups per kernel than the
                // other passes, so with the cells skipped they run over the kernels the mask marks
                // alone, listed on the device. The list's length stays on the device, so their
                // workgroups along y are the build's cells the host kept, which the mask rarely
                // exceeds; a workgroup takes every meshRows-th listed kernel, so a longer list still
                // runs whole.
                uint32_t meshRows = count;
                if (skipTiles && meshLists) {
                    const uint32_t zero = 0;
                    const uint32_t cells = (uint32_t)(build.cellsEnd - build.cellsBegin);
                    meshRows = std::clamp<uint32_t>(cells, 1, count);
                    tp.flags |= TracedGpu::kListed;
                    tp.listOffset = base + build.layout.listOffset;
                    tp.listStride = meshRows;
                    if (!ctx.uploadBuffer(*work, (uint64_t)tp.listOffset * sizeof(float), std::as_bytes(std::span<const uint32_t>(&zero, 1)))
                        || !tracedPass(gpu::GpuKernelId::zdefocus_traced_list, count, 1, 1)) {
                        return false;
                    }
                }
                if (!tracedPass(gpu::GpuKernelId::zdefocus_traced_mesh_sums, TracedGpu::kMeshParts * TracedGpu::kBuildThreads, meshRows, 1)
                    || !tracedPass(gpu::GpuKernelId::zdefocus_traced_mesh_pass, TracedGpu::kBuildThreads, count, 1)
                    || !tracedPass(gpu::GpuKernelId::zdefocus_traced_mesh_splat, tp.meshTiles * TracedGpu::kBuildThreads, meshRows, 1)
                    || !tracedPass(gpu::GpuKernelId::zdefocus_traced_mesh_finish, TracedGpu::kBuildThreads, count, 1)
                    || !ctx.chargeWork((uint64_t)count * (job.layout.slotStride + kTracedLookupThreads))) {
                    return false;
                }
                if (job.runs) {
                    // The marked kernels, the build's edge rows too for their centres, rounded a
                    // command buffer's work at a time.
                    const uint64_t perKernel = std::max<uint64_t>(1, roundWork(job));
                    const uint32_t chunk = (uint32_t)std::clamp<uint64_t>(ctx.batchWork() / perKernel, 1, count);
                    const bool probing = !job.roundProbes.empty();
                    const uint32_t runsAt = base + (uint32_t)build.runOffset;
                    const uint32_t choiceAt = runsAt + count * job.runStride;
                    if (probing && !ctx.uploadBuffer(*work, (uint64_t)choiceAt * sizeof(float), std::as_bytes(std::span<const uint32_t>(std::vector<uint32_t>(2 * (std::size_t)count, UINT32_MAX))))) {
                        return false;
                    }
                    for (uint32_t first = 0; first < count; first += chunk) {
                        TracedGpu::RoundParams rp;
                        rp.count = std::min(chunk, count - first);
                        rp.flags = job.roundFlags | (probing ? TracedGpu::kRoundChoice : 0u);
                        rp.choiceOffset = choiceAt + 2 * first;
                        rp.slice = (uint32_t)k;
                        rp.maskOffset = base + build.layout.maskOffset + first;
                        rp.slotOffset = base + build.layout.slotOffset + first * job.layout.slotStride;
                        rp.slotStride = job.layout.slotStride;
                        rp.runOffset = (uint32_t)(base + build.runOffset) + first * job.runStride;
                        rp.runStride = job.runStride;
                        rp.capX = job.capX;
                        rp.capY = job.capY;
                        timePhase(ZDefocusGpuPhase::Round);
                        if (!ctx.dispatch(job.roundKernel, { work }, rp, { TracedGpu::kRoundThreads, rp.count, 1 })) {
                            return false;
                        }
                        trace.dispatched(job.roundKernel, TracedGpu::kRoundThreads, rp.count, 1, traceSlice);
                        ctx.computeBarrier();
                        if (!ctx.chargeWork((uint64_t)rp.count * perKernel)) {
                            return false;
                        }
                    }
                    if (probing) {
                        const std::size_t probeWords = TracedGpu::kRunHeader + 2;
                        auto readback = std::make_shared<RoundProbeReadback>();
                        const VkDeviceSize probeBytes = (VkDeviceSize)count * probeWords * sizeof(uint32_t);
                        if (!gpu::GpuBuffer::createStaging(ctx.device(), probeBytes, gpu::kGpuBufferDefaultUsage, readback->words) || !readback->words.mapped()) {
                            return false;
                        }
                        // A recording that fails before its submit still releases what it holds, so
                        // what the device never wrote reads as unrounded kernels with NaN centres.
                        std::memset(readback->words.mapped(), 0xFF, (std::size_t)probeBytes);
                        if (!readback->words.flush(0, probeBytes)) {
                            return false;
                        }
                        std::vector<VkBufferCopy> regions;
                        for (uint32_t kk = 0; kk < count; ++kk) {
                            const VkDeviceSize to = (VkDeviceSize)kk * probeWords * sizeof(uint32_t);
                            regions.push_back({ (VkDeviceSize)(runsAt + kk * job.runStride) * sizeof(uint32_t), to, TracedGpu::kRunHeader * sizeof(uint32_t) });
                            regions.push_back({ (VkDeviceSize)(choiceAt + 2 * kk) * sizeof(uint32_t), to + TracedGpu::kRunHeader * sizeof(uint32_t), 2 * sizeof(uint32_t) });
                        }
                        if (!ctx.copyBuffer(*work, readback->words, regions)) {
                            return false;
                        }
                        readback->probes.assign(job.roundProbes.begin() + firstKernel, job.roundProbes.begin() + firstKernel + count);
                        ctx.hold(std::move(readback));
                    }
                    // The blend in bands of rows, or of columns of one row, a command buffer's work each.
                    const uint64_t perPixel = runsPixelWork(job);
                    const uint64_t blendWidth = (uint64_t)build.blend.width();
                    const uint64_t blendHeight = (uint64_t)build.blend.height();
                    const uint64_t batchWork = ctx.batchWork();
                    // The blend adds to the sums in place and bounds its threads by the blend's
                    // rect only, so a band other than the last must cover whole workgroups, or
                    // the threads past its end add the next band's pixels twice.
                    const uint64_t fitRows = batchWork / std::max<uint64_t>(1, blendWidth * perPixel);
                    const uint64_t bandRows = (fitRows >= blendHeight) ? std::max<uint64_t>(1, blendHeight) : std::max<uint64_t>(kGpuCompositeRows, fitRows / kGpuCompositeRows * kGpuCompositeRows);
                    const uint64_t bandColumns = (fitRows >= bandRows) ? blendWidth : std::min<uint64_t>(std::max<uint64_t>(1, blendWidth), std::max<uint64_t>(kGpuCompositeColumns, batchWork / (bandRows * perPixel) / kGpuCompositeColumns * kGpuCompositeColumns));
                    for (uint64_t row = 0; row < blendHeight; row += bandRows) {
                        const uint64_t rows = std::min(bandRows, blendHeight - row);
                        for (uint64_t column = 0; column < blendWidth; column += bandColumns) {
                            const uint64_t columns = std::min(bandColumns, blendWidth - column);
                            ZDefocusGpuParams q = p;
                            q.runCount = (uint32_t)build.runsRecord;
                            q.dstOffset = (uint32_t)row;
                            q.dstStride = (uint32_t)column;
                            if (!pass(gpu::GpuKernelId::zdefocus_runs_blend, q, (uint32_t)columns, (uint32_t)rows) || !ctx.chargeWork(rows * columns * perPixel)) {
                                return false;
                            }
                        }
                    }
                    continue;
                }
                for (const GpuFftBatch& batch : build.batches) {
                    const uint32_t slabs = batch.count;
                    const uint32_t nx = (uint32_t)batch.nx;
                    const uint32_t ny = (uint32_t)batch.ny;
                    const uint32_t points = nx * ny;
                    const uint32_t kw = (uint32_t)batch.pieceWidth;
                    const uint32_t kh = (uint32_t)batch.pieceHeight;
                    const uint32_t inWidth = (uint32_t)batch.inWidth;
                    const uint32_t inHeight = (uint32_t)batch.inHeight;
                    const uint32_t planes = (uint32_t)(slabsOffset + batch.slab.planes);
                    ZDefocusFftGpuParams f;
                    f.offset = (uint32_t)((slabsOffset + batch.slab.spec) / 2);
                    f.nx = nx;
                    f.ny = ny;
                    f.realStride = nx;
                    f.auxOffset = (uint32_t)((slabsOffset + batch.slab.aux) / 2);
                    f.auxPlaneStride = (nx / 2 + 1) * ny;
                    f.guardOffset = (uint32_t)slabsOffset;
                    f.guardMark = mark;
                    f.slabFloats = (uint32_t)batch.slab.floats;
                    ZDefocusGpuParams q = p;
                    q.runCount = (uint32_t)batch.header;
                    // The blocks of one cell piece are consecutive, so their kernel spectrum is
                    // transformed once, in the first of them, and every one multiplies by it.
                    ZDefocusFftGpuParams kernelF = f;
                    kernelF.flags = kGpuFftSharedKernel;
                    ZDefocusFftGpuParams split = kernelF;
                    split.scale = 1.f / (float)points;
                    ZDefocusFftGpuParams multiply = f;
                    multiply.flags = kGpuFftSharedKernel;
                    multiply.scale = 1.f;
                    fftLinesPhase = ZDefocusGpuPhase::FftSpectrum;
                    if (!pass(gpu::GpuKernelId::zdefocus_fft_kernel, q, kw, kh, slabs) || !ctx.chargeWork((uint64_t)slabs * kw * kh)
                        || !fftForward(kernelF, slabs, planes, 0, false, kw, kw, kh) || !fftPass(gpu::GpuKernelId::zdefocus_fft_split, split, nx / 2 + 1, ny, slabs)) {
                        return false;
                    }
                    fftLinesPhase = ZDefocusGpuPhase::FftBlocks;
                    if (!pass(gpu::GpuKernelId::zdefocus_fft_stage, q, inWidth, inHeight, slabs) || !ctx.chargeWork((uint64_t)slabs * inWidth * inHeight * job.planes)) {
                        return false;
                    }
                    for (uint32_t a = 0; a < job.planes; a += 2) {
                        const bool hasB = a + 1 < job.planes;
                        const uint32_t realA = planes + a * points;
                        const uint32_t realB = hasB ? realA + points : 0u;
                        if (!fftForward(f, slabs, realA, realB, hasB, nx, inWidth, inHeight) || !fftPass(gpu::GpuKernelId::zdefocus_fft_multiply, multiply, nx, ny, slabs)
                            || !fftInverse(f, slabs, realA, realB, hasB)) {
                            return false;
                        }
                    }
                    const uint64_t blendWork = std::max<uint64_t>(batch.blendArea * job.planes, (uint64_t)slabs * batch.blend.area());
                    if (!pass(gpu::GpuKernelId::zdefocus_fft_blend, q, (uint32_t)batch.blend.width(), (uint32_t)batch.blend.height()) || !ctx.chargeWork(blendWork)) {
                        return false;
                    }
                }
            }
        }

        return true;
    };
    // Back to front, each slice added to its occlusion group, the group laid over the farther ones
    // as it closes. Which slices are used, and so open, close and fill a group, the GPU found: every
    // slice is recorded, and those that do not apply exit at once.
    for (int k = (int)sliceList.size() - 1; k >= 0; --k) {
        traceSlice = k;
        ZDefocusGpuParams p = base;
        p.slice = (uint32_t)k;
        p.runOffset = runOffsets[k];
        p.runCount = runCounts[k];
        if (fill) {
            if (!pass(gpu::GpuKernelId::zdefocus_holes, p, p.domHeight, 1) || !pass(gpu::GpuKernelId::zdefocus_box, p, 1, 1) || !charged(gpu::GpuKernelId::zdefocus_seed, p, p.domWidth, p.domHeight, pixels * 10)) {
                return failed("fill-pass", "fill-pass-oom");
            }
            for (std::size_t i = 0; i < floodSteps.size(); ++i) {
                ZDefocusGpuParams step = p;
                step.runOffset = (uint32_t)i;
                if (!charged(gpu::GpuKernelId::zdefocus_flood, step, p.domWidth, p.domHeight, pixels * 9)) {
                    return failed("fill-pass", "fill-pass-oom");
                }
            }
            if (!charged(gpu::GpuKernelId::zdefocus_fill, p, p.domWidth, p.domHeight, pixels * 10)) {
                return failed("fill-pass", "fill-pass-oom");
            }
        }
        if (sliceSharp[k]) {
            p.flags |= kGpuSharp;
        } else {
            if (!charged(gpu::GpuKernelId::zdefocus_blocks, p, p.nBlocks, p.domHeight, pixels)) {
                return failed("blocks-pass", "blocks-pass-oom");
            }
            if (skipTiles && !pass(gpu::GpuKernelId::zdefocus_needed, p, (uint32_t)tileColumns, (uint32_t)tileRows)) {
                return failed("tiles-pass", "tiles-pass-oom");
            }
            if (sumsMask[(std::size_t)k] && !recordFft((std::size_t)k, p)) {
                return failed("fft-record", "fft-record-oom");
            }
        }
        const uint64_t taps = compositeTaps[k];
        const uint64_t batchWork = ctx.batchWork();
        const uint64_t rowWork = (uint64_t)p.outWidth * taps;
        uint64_t bandRows = std::max<uint64_t>(kGpuCompositeRows, batchWork / std::max<uint64_t>(1, rowWork) / kGpuCompositeRows * kGpuCompositeRows);
        // A big kernel can hold more than a batch in a single workgroup row of the output, so the
        // band narrows too.
        uint64_t bandColumns = std::min<uint64_t>(p.outWidth, std::max<uint64_t>(kGpuCompositeColumns, batchWork / (bandRows * taps) / kGpuCompositeColumns * kGpuCompositeColumns));
        if ((bandRows * bandColumns < kGpuCompositeFloorThreads) && (bandColumns < p.outWidth || bandRows < p.outHeight)) {
            const auto roundUp = [](uint64_t value, uint64_t multiple) {
                return (value + multiple - 1) / multiple * multiple;
            };
            const uint64_t floorRows = roundUp((kGpuCompositeFloorThreads + p.outWidth - 1) / std::max<uint64_t>(1, p.outWidth), kGpuCompositeRows);
            const uint64_t floorColumns = std::min<uint64_t>(p.outWidth, roundUp((kGpuCompositeFloorThreads + floorRows - 1) / floorRows, kGpuCompositeColumns));
            if (floorRows * floorColumns * taps <= kGpuCompositeFloorBatches * batchWork) {
                bandRows = floorRows;
                bandColumns = floorColumns;
            }
        }
        for (uint64_t row = 0; row < p.outHeight; row += bandRows) {
            const uint64_t rows = std::min<uint64_t>(bandRows, p.outHeight - row);
            for (uint64_t column = 0; column < p.outWidth; column += bandColumns) {
                const uint64_t columns = std::min<uint64_t>(bandColumns, p.outWidth - column);
                ZDefocusGpuParams band = p;
                if (sumsMask[(std::size_t)k]) {
                    band.runCount = fftEntries[(std::size_t)k];
                }
                band.dstOffset = (uint32_t)row;
                band.dstStride = (uint32_t)column;
                if ((row == 0) && (column == 0)) {
                    trace.phase("composite slice=" + std::to_string(k) + " band=" + std::to_string(bandColumns) + "x" + std::to_string(bandRows) + " batch_work=" + std::to_string(batchWork));
                }
                if (!charged(gpu::GpuKernelId::zdefocus_composite, band, (uint32_t)columns, (uint32_t)rows, rows * columns * taps)) {
                    return failed("composite-pass", "composite-pass-oom");
                }
            }
        }
    }
    timePhase(ZDefocusGpuPhase::Other);
    if (!dispatchZDefocus(ctx, gpu::GpuKernelId::zdefocus_finish, buffers, base, base.outWidth, base.outHeight)) {
        return failed("finish-pass", "finish-pass-oom");
    }
    trace.dispatched(gpu::GpuKernelId::zdefocus_finish, base.outWidth, base.outHeight, 1, -1);
    if (phaseTimes) {
        phaseTimes->finish(ctx);
    }
    stats.commandBuffers = ctx.batchCount() - firstBatch + 1;
    stats.batchWork = ctx.batchWork();
    stats.ok = true;

    return eStatusOK;
#else
    Q_UNUSED(io);
    Q_UNUSED(params);
    Q_UNUSED(context);
    Q_UNUSED(depthLayer);
    Q_UNUSED(depthChannel);
    Q_UNUSED(format);
    Q_UNUSED(cache);
    Q_UNUSED(table);
    Q_UNUSED(kernelImage);

    return eStatusFailed;
#endif
} // ZDefocus::recordPassesGpu

bool
ZDefocus::isImageKernel(double time,
                        ViewIdx view) const
{
    const KnobReader reader(time, view);

    return shapeOf(reader.value(_kernelType)) == BokehShape::Image;
}

bool
ZDefocus::resolveKernelChannel(double time,
                               ViewIdx view,
                               ImageLayerDesc* layer,
                               int* channel) const
{
    KnobChannelSelectPtr knob = _kernelChannel.lock();
    if (!knob || knob->isNone() || !getInput(kZDefocusInputKernel)) {
        return false;
    }
    std::list<ImageLayerDesc> present;
    const_cast<ZDefocus*>(this)->getPresentLayers(time, view, kZDefocusInputKernel, &present);

    return knob->resolve(present, layer, channel) && (*channel >= 0);
}

bool
ZDefocus::resolveDepthChannel(double time,
                              ViewIdx view,
                              ImageLayerDesc* layer,
                              int* channel) const
{
    KnobChannelSelectPtr knob = _depth.lock();
    if (!knob || knob->isNone() || !getInput(kZDefocusInputSource)) {
        return false;
    }
    std::list<ImageLayerDesc> present;
    const_cast<ZDefocus*>(this)->getPresentLayers(time, view, kZDefocusInputSource, &present);

    return knob->resolve(present, layer, channel) && (*channel >= 0);
}

TracedStageGeometry
ZDefocus::stageGeometry(double time,
                        ViewIdx view,
                        const PassContext& context) const
{
    NodeMetadataConstPtr metadata = getRenderMetadata(time, view);

    return TracedStageGeometry(metadata ? metadata->getOutputFormat() : RectI(), context.pixelAspectRatio, context.scale);
}

std::uint64_t
ZDefocus::gpuScratchBytes(const ZDefocusParams& params,
                          const PassContext& context,
                          const RectI& format,
                          const LensTrace::LensTable* table,
                          const RectI& output,
                          const RectI& domain,
                          std::uint64_t maxScratchBytes,
                          const ZDefocusOccupancy* occupancy)
{
#ifdef NATRON_HAVE_GPU
    if (output.isNull() || domain.isNull()) {
        return 0;
    }
    const bool gathers = params.gathers();
    const bool lensActive = gathers && params.lens.isActive();
    const OfxPointD rs = context.scale.toOfxPointD();
    const LensAberration lens(lensActive ? params.lens : LensAberrationParams(), format, context.pixelAspectRatio, rs.x, rs.y);
    const bool splitOutput = params.output == ZDefocusOutput::EdgeSplit;
    ZDefocusGpuWorkShape shape;
    shape.width = (uint64_t)domain.width();
    shape.height = (uint64_t)domain.height();
    shape.outWidth = (uint64_t)output.width();
    shape.outHeight = (uint64_t)output.height();
    // The plane's components are not known here; the most a plane has bounds them.
    shape.nComps = 4;
    shape.groups = (uint64_t)lens.groupCount();
    shape.slices = (uint64_t)slices(params, context).size();
    shape.gathers = gathers;
    shape.snap = (gathers || splitOutput) && (params.edgeSplit == ZDefocusEdgeSplitMode::Snap);
    shape.unmix = (gathers || splitOutput) && (params.edgeSplit == ZDefocusEdgeSplitMode::Unmix);
    shape.fill = gathers && params.fillBehind;
    shape.skipTiles = gathers && tileSkipping();
    const bool traced = gathers && params.traced.enabled;
    const uint64_t tableWords = (traced && table) ? (uint64_t)table->gpuLayout().words.size() : 0;
    const bool covers = occupancyCovers(occupancy, context, output, (int)shape.nComps);

    return gpuScratchEstimate(shape, traced, tableWords, maxScratchBytes, covers ? gatheredSlices(occupancy, output) : UINT64_MAX);
#else
    (void)params;
    (void)context;
    (void)format;
    (void)table;
    (void)output;
    (void)domain;
    (void)maxScratchBytes;
    (void)occupancy;

    return 0;
#endif
}

PassList
ZDefocus::opPasses(double time,
                   ViewIdx view,
                   const RenderScale& scale) const
{
    const ZDefocusParams params = getParams(time, view);
    const PassContext context = getPassContext(time, view, scale);
    const bool perPixelError = defocusErrorPerPixel(params, context);
    if (!params.gathers() || perPixelError) {
        PassList list = perPixelPasses(params, ZDefocusStatePtr());
        if (params.output == ZDefocusOutput::EdgeSplit) {
            list.edgeMode = context.edgeMode;
            list.stretchReachX = 0;
            list.stretchReachY = 0;
        }
#ifdef NATRON_HAVE_GPU
        ImageLayerDesc depthLayer;
        int depthChannel = -1;
        if (!perPixelError && fitsGpu(params, context) && resolveDepthChannel(time, view, &depthLayer, &depthChannel)) {
            list.gpu = [params, context, depthLayer, depthChannel](const PassGpuIO& io) -> StatusEnum {
                return recordPassesGpu(io, params, context, depthLayer, depthChannel, RectI(), std::shared_ptr<BokehRunCache>());
            };
            list.gpuScratchBytes = [params, context](const RectI& output, const RectI& domain, std::uint64_t maxScratchBytes) {
                return gpuScratchBytes(params, context, RectI(), nullptr, output, domain, maxScratchBytes);
            };
        }
#endif

        return list;
    }
    if ((params.shape.shape == BokehShape::Image) && !getInput(kZDefocusInputKernel)) {
        return PassList();
    }
    const TracedStageGeometry geometry = stageGeometry(time, view, context);
    const std::vector<ZDefocusSlice> sliceList = slices(params, context);
    std::shared_ptr<const LensTrace::LensTable> table;
    if (params.traced.enabled && (!sliceList.empty() || tracedStagesRequested(params.traced))) {
        table = _tracedLensKnobs.planningTable(this, time, view, params.traced.table);
    }
    // Without a table, the stages' pass plans for the most they move the image.
    const std::shared_ptr<const LensTrace::LensStages> stages = table ? tracedStages(*table, params.traced) : std::shared_ptr<const LensTrace::LensStages>();
    if (sliceList.empty()) {
        PassList only = tracedStagesOnlyPasses(params.traced, stages, geometry, RectI(), context.edgeMode);
#ifdef NATRON_HAVE_GPU
        if (!only.empty() && stages) {
            const TracedLensSettings traced = params.traced;
            only.gpu = [traced, stages, geometry](const PassGpuIO& io) -> StatusEnum {
                return recordWithTracedStagesGpu(io, traced, stages, geometry, PassGpuRecorder());
            };
        }
#endif

        return only;
    }
    int haloX = 0;
    int haloY = 0;
    halo(params, context, sliceList, table.get(), &haloX, &haloY);
    // Every slice gathers its layer and its coverage, at most two reads per kernel row each.
    const std::size_t taps = (std::size_t)(2 * (2 * haloY + 1)) * sliceList.size();
    const int margin = edgeMargin(params, context, sliceList, table.get());
    haloX += margin;
    haloY += margin;
    PassList list = resultPasses(haloX, haloY, taps, ZDefocusStatePtr(), std::vector<unsigned char>());
    list.edgeMode = context.edgeMode;
    // The depth is a layer of the source, so one gather of both reads past the scratch by
    // repeating its edge rows and columns.
    list.stretchReachX = 0;
    list.stretchReachY = 0;
    appendTracedStagePass(&list, params.traced, stages, geometry, RectI());

#ifdef NATRON_HAVE_GPU
    ImageLayerDesc depthLayer;
    int depthChannel = -1;
    if (fitsGpu(params, context, table.get()) && resolveDepthChannel(time, view, &depthLayer, &depthChannel)) {
        RectI format;
        if (params.lens.isActive()) {
            NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
            format = metadata ? metadata->getOutputFormat() : RectI();
        }
        const std::shared_ptr<BokehRunCache> cache = _runCache;
        const bool sideInputs = readsSideInputs(params, (bool)getInput(kZDefocusInputKernel));
        if (!sideInputs) {
            const PassGpuRecorder defocus = [params, context, depthLayer, depthChannel, format, cache, table](const PassGpuIO& io) -> StatusEnum {
                return recordPassesGpu(io, params, context, depthLayer, depthChannel, format, cache, table);
            };
            const TracedLensSettings traced = params.traced;
            list.gpu = [traced, stages, geometry, defocus](const PassGpuIO& io) -> StatusEnum {
                return recordWithTracedStagesGpu(io, traced, stages, geometry, defocus);
            };
        } else {
            // The side inputs come from the probe, never from getImage(), which a recording must not call.
            list.gpu = [params, context, depthLayer, depthChannel, format, cache, geometry](const PassGpuIO& io) -> StatusEnum {
                const std::shared_ptr<const DefocusSideInputs> inputs = std::static_pointer_cast<const DefocusSideInputs>(io.continuationState);
                if (!inputs || inputs->cancelled || inputs->noneNeeded || inputs->passThrough) {
                    return eStatusFailed;
                }
                ZDefocusParams read = params;
                Defocus::applySideInputs(*inputs, read.frontFilterImage, &read.shape, &read.traced);
                const std::shared_ptr<const LensTrace::LensTable> table = inputs->table;
                if ((read.traced.enabled && !table) || ((read.shape.shape == BokehShape::Image) && !inputs->kernelImage)) {
                    return eStatusFailed;
                }
                const std::shared_ptr<const LensTrace::LensStages>& stages = inputs->stages;
                const PassGpuRecorder defocus = [read, context, depthLayer, depthChannel, format, cache, table, inputs](const PassGpuIO& stageIo) -> StatusEnum {
                    return recordPassesGpu(stageIo, read, context, depthLayer, depthChannel, format, cache, table, inputs->kernelImage.get());
                };

                return recordWithTracedStagesGpu(io, read.traced, stages, geometry, defocus);
            };
        }
        // The strip planner asks on the thread that renders the region, where the probe's state is.
        const std::shared_ptr<const ZDefocusProbeState> probed = offersRenderContinuation()
            ? std::static_pointer_cast<const ZDefocusProbeState>(renderContinuationState(time, view))
            : std::shared_ptr<const ZDefocusProbeState>();
        // With side inputs the recording reads the probe's params and table, so the estimate does too.
        ZDefocusParams recorded = params;
        std::shared_ptr<const LensTrace::LensTable> recordedTable = table;
        if (sideInputs && probed && !probed->cancelled && !probed->noneNeeded && !probed->passThrough) {
            Defocus::applySideInputs(*probed, recorded.frontFilterImage, &recorded.shape, &recorded.traced);
            recordedTable = probed->table;
        }
        const std::shared_ptr<const ZDefocusOccupancy> occupancy = (probed && recorded.traced.enabled) ? probed->occupancy : std::shared_ptr<const ZDefocusOccupancy>();
        list.gpuScratchBytes = [recorded, context, format, recordedTable, occupancy](const RectI& output, const RectI& domain, std::uint64_t maxScratchBytes) {
            return gpuScratchBytes(recorded, context, format, recordedTable.get(), output, domain, maxScratchBytes, occupancy.get());
        };
    }
#endif

    return list;
} // ZDefocus::opPasses

PassList
ZDefocus::opPassesAfterContinuation(double time,
                                    ViewIdx view,
                                    const RenderScale& scale,
                                    const std::shared_ptr<const void>& continuationState) const
{
    const std::shared_ptr<const DefocusSideInputs> inputs = std::static_pointer_cast<const DefocusSideInputs>(continuationState);
    if (!inputs || inputs->cancelled || inputs->noneNeeded) {
        return opPasses(time, view, scale);
    }
    // As renderOp(): the source is passed through, and an Image kernel with nothing to spread blurs nothing.
    if (inputs->passThrough || ((getParams(time, view).shape.shape == BokehShape::Image) && !inputs->kernelImage)) {
        return PassList();
    }

    return opPasses(time, view, scale);
}

bool
ZDefocus::readsGpuInput(int inputNb,
                        const ImageLayerDesc& /*plane*/,
                        double /*time*/,
                        ViewIdx /*view*/) const
{
    return (inputNb != kZDefocusInputKernel) && (inputNb != kZDefocusInputAperture) && (inputNb != kZDefocusInputFrontFilter);
}

GpuWeight
ZDefocus::gpuWeight(double time,
                    ViewIdx view,
                    unsigned int mipmapLevel) const
{
    const PassExtent extent = passListExtent(opPasses(time, view, RenderScale::fromMipmapLevel(mipmapLevel)));
    const int halo = std::max(extent.haloX, extent.haloY);
    if (halo <= 0) {
        return GpuWeight::filter();
    }

    // The gather visits every kernel row once per slice, so its cost follows the kernel's diameter and the slice count.
    const RenderScale scale = RenderScale::fromMipmapLevel(mipmapLevel);
    const std::size_t sliceCount = std::max<std::size_t>(1, slices(getParams(time, view), getPassContext(time, view, scale)).size());

    return gpuSizeScaledWeight(2. * halo * std::sqrt((double)sliceCount));
}

bool
ZDefocus::getGpuExtraInputLayers(int inputNb,
                                 const ImageLayerDesc& plane,
                                 double time,
                                 ViewIdx view,
                                 std::vector<ImageLayerDesc>* layers) const
{
    if (!StagedImageEffect::getGpuExtraInputLayers(inputNb, plane, time, view, layers)) {
        return false;
    }
    ImageLayerDesc layer;
    int channel = -1;
    if ((inputNb == kZDefocusInputSource) && resolveDepthChannel(time, view, &layer, &channel)) {
        layers->push_back(layer);
    }

    return true;
}

void
ZDefocus::addInputLayersNeeded(double time,
                               ViewIdx view,
                               const std::list<ImageLayerDesc>& producedPlanes,
                               EffectInstance::ComponentsNeededMap* comps)
{
    StagedImageEffect::addInputLayersNeeded(time, view, producedPlanes, comps);

    ImageLayerDesc layer;
    int channel = -1;
    if (!resolveDepthChannel(time, view, &layer, &channel)) {
        return;
    }
    std::list<ImageLayerDesc>& needed = (*comps)[kZDefocusInputSource];
    if (std::find(needed.begin(), needed.end(), layer) == needed.end()) {
        needed.push_back(layer);
    }
}

bool
ZDefocus::getInputLayersRead(int inputNb,
                             double time,
                             ViewIdx view,
                             std::list<ImageLayerDesc>* layers)
{
    if ((inputNb != kZDefocusInputKernel) || !gathersAt(time, view) || !isImageKernel(time, view)) {
        return false;
    }
    ImageLayerDesc layer;
    int channel = -1;
    if (!resolveKernelChannel(time, view, &layer, &channel)) {
        return false;
    }
    layers->push_back(layer);

    return true;
}

bool
ZDefocus::isOpIdentity(double time,
                       const RenderScale& scale,
                       const RectI& /*roi*/,
                       ViewIdx view)
{
    const bool identity = opPasses(time, view, scale).empty();
    refreshFocusWarning(time, view);

    return identity;
}

void
ZDefocus::refreshFocusWarning(double time,
                              ViewIdx view)
{
    // As Defocus::refreshFocusWarning(): only a render's own frame may post or take back the hold.
    if (!isRenderingTLS()) {
        return;
    }
    const ZDefocusParams params = getParams(time, view);
    if (!params.traced.enabled) {
        return;
    }
    LensTrace::LensFocusClamp clamp;
    if (_tracedLensKnobs.knownFocusClamp(KnobReader(time, view), params.traced.table, &clamp)) {
        _lensError.setWarning(getNode(), tracedFocusWarning(clamp, params.dof.millimetresPerUnit, sceneUnitName(params.dof.millimetresPerUnit)));
    }
}

StatusEnum
ZDefocus::readKernelImage(double time,
                          ViewIdx view,
                          const RenderScale& scale,
                          const std::function<bool()>& cancelled,
                          std::shared_ptr<const DefocusKernelImage>* image,
                          bool* empty)
{
    image->reset();
    *empty = false;
    EffectInstancePtr input = getInput(kZDefocusInputKernel);
    ImageLayerDesc layer;
    int channel = -1;
    ImagePtr read;
    if (input && resolveKernelChannel(time, view, &layer, &channel)) {
        RectI roi;
        // A selected layer is read as it is stored, not in the clip's colour layout.
        read = getImage(kZDefocusInputKernel, time, scale, view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
        if (read && !PassExec::isFloatImage(read)) {
            return eStatusFailed;
        }
    }
    if (!read || (channel >= (int)read->getComponentsCount())) {
        *empty = (bool)input;

        return eStatusOK;
    }
    // The kernel is the input's region of definition, which getRegionsOfInterest() asked for.
    RectI frame = read->getBounds();
    RectD rodD;
    bool isProjectFormat = false;
    if (input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &rodD, &isProjectFormat) == eStatusOK) {
        const double par = getRenderMetadata(time, view)->getPixelAspectRatio(kZDefocusInputKernel);
        const RectI rodPixel = PassExec::toPixelEnclosing(rodD, scale, par);
        if (!PassExec::isEmptyRect(rodPixel) && ((std::size_t)rodPixel.width() * (std::size_t)rodPixel.height() <= kMaxKernelImagePixels)) {
            frame = rodPixel;
        }
    }
    if (PassExec::isEmptyRect(frame) || ((std::size_t)frame.width() * (std::size_t)frame.height() > kMaxKernelImagePixels)) {
        *empty = true;

        return eStatusOK;
    }
    std::shared_ptr<DefocusKernelImage> result = std::make_shared<DefocusKernelImage>();
    if (!readImageChannel(read, channel, frame, &result->values, cancelled)) {
        return eStatusOK;
    }
    // The test fromImage() makes: nothing positive gives the single tap.
    const bool black = std::none_of(result->values.begin(), result->values.end(), [](float v) {
        return std::isfinite(v) && (v > 0.f);
    });
    if (black) {
        *empty = true;

        return eStatusOK;
    }
    result->width = frame.width();
    result->height = frame.height();
    *image = result;

    return eStatusOK;
} // ZDefocus::readKernelImage

void
ZDefocus::buildKernels(const ZDefocusParams& params,
                       const std::vector<ZDefocusSlice>& sliceList,
                       const DefocusKernelImage* image,
                       std::vector<std::shared_ptr<const BokehKernel>>* kernels)
{
    std::vector<std::pair<double, double>> radiiList;
    for (const ZDefocusSlice& slice : sliceList) {
        radiiList.push_back(std::make_pair(slice.radiusX, slice.radiusY));
    }
    kernels->clear();

    if (params.shape.shape != BokehShape::Image) {
        KernelCache& cache = *_kernelCache;
        const std::lock_guard<std::mutex> lock(cache.mutex);
        const bool hit = !cache.kernels.empty() && (cache.radii == radiiList) && (cache.shape == params.shape);
        if (!hit) {
            cache.kernels.clear();
            for (const std::pair<double, double>& r : radiiList) {
                cache.kernels.push_back(std::make_shared<const BokehKernel>(BokehKernel::gatherKernel(params.shape, r.first, r.second)));
            }
            cache.shape = params.shape;
            cache.radii = radiiList;
        }
        *kernels = cache.kernels;

        return;
    }
    for (const std::pair<double, double>& r : radiiList) {
        if (!image) {
            kernels->push_back(std::make_shared<const BokehKernel>());
            continue;
        }
        kernels->push_back(std::make_shared<const BokehKernel>(BokehKernel::fromImage(image->values.data(), image->width, image->height, r.first, r.second)));
    }
} // ZDefocus::buildKernels

bool
ZDefocus::readsSideInputs(const ZDefocusParams& params,
                          bool kernelConnected)
{
    return params.gathers() && (params.apertureMap || params.frontFilterImage || ((params.shape.shape == BokehShape::Image) && kernelConnected));
}

StatusEnum
ZDefocus::readSideInputs(double time,
                         ViewIdx view,
                         const RenderScale& scale,
                         ZDefocusParams* params,
                         DefocusSideInputs* inputs)
{
    const std::function<bool()> cancelled = [this]() {
        return aborted();
    };
    inputs->scale = scale;
    if (params->apertureMap) {
        const StatusEnum status = readApertureMap(*this, kZDefocusInputAperture, time, view, scale.toMipmapLevel(), params->shape.aperture, &_sideInputCaches.apertureMap, &inputs->mask, cancelled);
        if (status != eStatusOK) {
            return status;
        }
        if (cancelled()) {
            inputs->cancelled = true;

            return eStatusOK;
        }
        if (inputs->mask && inputs->mask->blocksAll()) {
            _lensError.set(getNode(), Defocus::apertureBlocksAllMessage());
            inputs->passThrough = true;

            return eStatusOK;
        }
    }
    if (params->frontFilterImage) {
        bool blocksAll = false;
        const StatusEnum status = readFrontFilterImage(*this, kZDefocusInputFrontFilter, time, view, scale.toMipmapLevel(), &_sideInputCaches.frontFilter, &inputs->frontFilter, &blocksAll, cancelled);
        if (status != eStatusOK) {
            return status;
        }
        if (cancelled()) {
            inputs->cancelled = true;

            return eStatusOK;
        }
        if (blocksAll && !params->traced.pupilPhase) {
            _lensError.set(getNode(), Defocus::frontFilterBlocksAllMessage());
            inputs->passThrough = true;

            return eStatusOK;
        }
    }
    Defocus::applySideInputs(*inputs, params->frontFilterImage, &params->shape, &params->traced);
    if (params->shape.shape == BokehShape::Image) {
        const StatusEnum status = readKernelImage(time, view, scale, cancelled, &inputs->kernelImage, &inputs->kernelEmpty);
        if (status != eStatusOK) {
            return status;
        }
        if (cancelled()) {
            inputs->cancelled = true;

            return eStatusOK;
        }
        setKernelWarning(inputs->kernelEmpty ? Defocus::kernelEmptyMessage() : std::string());
    }
    if (params->traced.enabled) {
        std::string error;
        bool traceCancelled = false;
        inputs->table = _tracedLensKnobs.table(this, time, view, params->traced.table, &error, &traceCancelled);
        if (traceCancelled) {
            inputs->cancelled = true;

            return eStatusOK;
        }
        if (inputs->table) {
            _lensError.set(getNode(), tracedFocusWarning(inputs->table->focusClamp(), params->dof.millimetresPerUnit, sceneUnitName(params->dof.millimetresPerUnit)), eMessageTypeWarning);
            inputs->stages = tracedStages(*inputs->table, params->traced);
        } else {
            _lensError.set(getNode(), error);
            inputs->passThrough = true;
        }
    } else {
        _lensError.set(getNode(), std::string());
    }

    return eStatusOK;
} // ZDefocus::readSideInputs

bool
ZDefocus::tracedLensChosen() const
{
    // Neither the lens model nor the kernel type can animate, so any time reads the ones every
    // frame has. An Image kernel turns the traced lens off, as getParams() does.
    const KnobReader reader(0., ViewIdx(0));

    return (shapeOf(reader.value(_kernelType)) != BokehShape::Image) && _tracedLensKnobs.traced(reader);
}

bool
ZDefocus::probesTracedOccupancy() const
{
    // The output cannot animate either.
    const KnobReader reader(0., ViewIdx(0));

    return tracedLensChosen() && (outputOf((int)reader.value(_output)) == ZDefocusOutput::Result) && getInput(kZDefocusInputSource) && isGpuPlacementAvailable();
}

bool
ZDefocus::offersRenderContinuation() const
{
    return getInput(kZDefocusInputKernel) || getInput(kZDefocusInputAperture) || getInput(kZDefocusInputFrontFilter) || probesTracedOccupancy();
}

bool
ZDefocus::supportsRenderContinuationOnGpu() const
{
    return offersRenderContinuation();
}

bool
ZDefocus::renderContinuationReadsInput(int inputNb) const
{
    if (inputNb == kZDefocusInputSource) {
        return probesTracedOccupancy();
    }

    return (inputNb == kZDefocusInputKernel) || (inputNb == kZDefocusInputAperture) || (inputNb == kZDefocusInputFrontFilter);
}

bool
ZDefocus::getRenderContinuation(const RenderContinuationArgs& args,
                                RenderContinuation* continuation)
{
    ZDefocusParams params = getParams(args.time, args.view);
    const RenderScale scale = RenderScale::fromMipmapLevel(args.mipmapLevel);
    std::shared_ptr<ZDefocusProbeState> inputs = std::make_shared<ZDefocusProbeState>();
    if (!readsSideInputs(params, (bool)getInput(kZDefocusInputKernel))) {
        inputs->noneNeeded = true;
    } else if (readSideInputs(args.time, args.view, scale, &params, inputs.get()) != eStatusOK) {
        // Without the state the GPU path fails, and the CPU render reports why.
        return false;
    }
    // Only a GPU recording uses the occupancy, which costs a CPU pass over the region.
    if (params.traced.enabled && probesTracedOccupancy()) {
        inputs->occupancy = probeOccupancy(args, inputs->noneNeeded ? std::shared_ptr<const DefocusSideInputs>() : std::shared_ptr<const DefocusSideInputs>(inputs));
    }
    continuation->state = inputs;

    return true;
}

std::shared_ptr<const ZDefocusOccupancy>
ZDefocus::probeOccupancy(const RenderContinuationArgs& args,
                         const std::shared_ptr<const DefocusSideInputs>& inputs)
{
    RenderActionArgs render;
    render.time = args.time;
    render.originalScale = RenderScale::fromMipmapLevel(args.mipmapLevel);
    render.mappedScale = render.originalScale;
    render.roi = args.roi;
    render.view = args.view;
    render.isSequentialRender = false;
    render.isRenderResponseToUserInteraction = false;
    render.byPassCache = false;
    render.draftMode = false;
    render.useOpenGL = false;
    // The probe knows neither the plane nor the channels: all of the colour plane's, whose cells
    // hold those of any fewer.
    render.processChannels.set();
    const StagePlan plan = resolveRenderPlan(args.time, args.view, render.processChannels);
    std::shared_ptr<ZDefocusOccupancy> occupancy = std::make_shared<ZDefocusOccupancy>();
    if ((renderResult(render, plan, inputs, occupancy.get()) != eStatusOK) || !occupancy->complete || occupancy->cancelled) {
        return std::shared_ptr<const ZDefocusOccupancy>();
    }

    return occupancy;
}

namespace {

/// What a traced lens's kernel for a slice of signed circle of confusion coc and thin-lens radii r, whose radii at infinity are scaled by infinityScale, is drawn with.
struct TracedSliceKernel {
    double infX = 0.;
    double infY = 0.;
    int capX = 0;
    int capY = 0;
    double u = 0.;

    TracedSliceKernel(const LensTrace::LensTable& table,
                      const ZDefocusParams& params,
                      const PassContext& context,
                      double cocAtInfinity,
                      double coc,
                      double infinityScale,
                      const std::pair<double, double>& r)
    {
        tracedRadiiAtInfinity(cocAtInfinity, params.aspectRatio, context, &infX, &infY);
        infX *= infinityScale;
        infY *= infinityScale;
        ZDefocus::tracedCaps(params, context, &table, coc, r.first, r.second, infinityScale, &capX, &capY);
        u = tracedRelativeDefocus(cocAtInfinity, coc);
    }
};

BokehRunCache::Runs
tracedRuns(const LensTrace::LensTable& table,
           const LensAberration& lens,
           const ZDefocusParams& params,
           const PassContext& context,
           BokehRunCache& cache,
           double cocAtInfinity,
           double coc,
           double infinityScale,
           const std::pair<double, double>& r,
           int group,
           int i,
           int j,
           const std::function<bool()>& cancelled)
{
    const TracedSliceKernel k(table, params, context, cocAtInfinity, coc, infinityScale, r);

    return tracedKernelRuns(table, params.traced, lens, params.shape, cache, k.u, r.first, r.second, k.infX, k.infY, k.capX, k.capY, group, i, j, cancelled);
}

BokehRunCache::Dense
tracedDense(const LensTrace::LensTable& table,
            const LensAberration& lens,
            const ZDefocusParams& params,
            const PassContext& context,
            BokehRunCache& cache,
            double cocAtInfinity,
            double coc,
            double infinityScale,
            const std::pair<double, double>& r,
            int group,
            int i,
            int j,
            const std::function<bool()>& cancelled)
{
    const TracedSliceKernel k(table, params, context, cocAtInfinity, coc, infinityScale, r);

    return tracedKernelDense(table, params.traced, lens, params.shape, cache, k.u, r.first, r.second, k.infX, k.infY, k.capX, k.capY, group, i, j, cancelled);
}

/**
 * @brief For a Result render with lens aberrations, the layers of state, each sharp only when
 * every channel group's kernel is, and its lens, its kernels per slice, group and cell, and
 * a coverage per group; no layers when no slice blurs. image is the Image kernel's, else null;
 * table is the traced lens's, else null.
 **/
void
setUpLens(const ZDefocusParams& params,
          const PassContext& context,
          const std::vector<ZDefocusSlice>& sliceList,
          const RectI& format,
          const RectI& window,
          const std::shared_ptr<BokehRunCache>& cache,
          const std::shared_ptr<const DefocusKernelImage>& image,
          const std::shared_ptr<const LensTrace::LensTable>& table,
          ZDefocusState* state)
{
    const OfxPointD rs = context.scale.toOfxPointD();
    std::shared_ptr<const LensAberration> lens = std::make_shared<const LensAberration>(params.lens, format, context.pixelAspectRatio, rs.x, rs.y);
    const int groups = lens->groupCount();
    // Each slice's radii per group: the group's circle of confusion clamps to Max Size on its own.
    std::vector<std::vector<std::pair<double, double>>> sliceRadii(sliceList.size(), std::vector<std::pair<double, double>>(groups));
    std::vector<std::vector<unsigned char>> groupSharp(sliceList.size(), std::vector<unsigned char>(groups, 1));
    bool anyBlur = false;
    int haloY = 0;
    for (std::size_t k = 0; k < sliceList.size(); ++k) {
        ZDefocusLayer layer;
        for (int g = 0; g < groups; ++g) {
            std::pair<double, double>& r = sliceRadii[k][g];
            ZDefocus::radii(params, context, sliceList[k].coc, lens->groupScale(g), &r.first, &r.second);
            groupSharp[k][g] = BokehKernel::isIdentityRadius(r.first, r.second);
            layer.sharp = layer.sharp && groupSharp[k][g];
            if (!groupSharp[k][g]) {
                haloY = std::max(haloY, BokehKernel::extent(r.second));
            }
        }
        anyBlur = anyBlur || !layer.sharp;
        state->layers.push_back(layer);
    }
    if (!anyBlur) {
        state->layers.clear();

        return;
    }

    const std::vector<std::shared_ptr<const LensAberration>> lenses = sliceLenses(params, context, sliceList, format, (bool)table, table.get());
    if (table) {
        if (ZDefocus::exactTracedRuns()) {
            state->kernel = [table, lenses, params, context, cache, sliceList, sliceRadii](int k, int group, int i, int j, const std::function<bool()>& cancelled) -> BokehRunCache::Runs {
                const BokehRunCache::Dense dense = ZDefocus::tracedSliceDense(params, context, *table, *lenses[k], *cache, sliceList[k], sliceRadii[k][group], group, i, j, cancelled);

                return dense ? std::make_shared<const std::vector<BokehRun>>(bokehDenseRuns(*dense)) : BokehRunCache::Runs();
            };
        } else {
            state->kernel = [table, lenses, params, context, cache, sliceList, sliceRadii](int k, int group, int i, int j, const std::function<bool()>& cancelled) -> BokehRunCache::Runs {
                return ZDefocus::tracedSliceRuns(params, context, *table, *lenses[k], *cache, sliceList[k], sliceRadii[k][group], group, i, j, cancelled);
            };
        }
        state->dense = [table, lenses, params, context, cache, sliceList, sliceRadii](int k, int group, int i, int j, const std::function<bool()>& cancelled) -> BokehRunCache::Dense {
            return ZDefocus::tracedSliceDense(params, context, *table, *lenses[k], *cache, sliceList[k], sliceRadii[k][group], group, i, j, cancelled);
        };
        state->formatWidth = std::max(1, (int)std::ceil(format.width() * rs.x));
        state->formatHeight = std::max(1, (int)std::ceil(format.height() * rs.y));
        state->caps = [table, params, context, sliceList, sliceRadii](int k, int group, int* capX, int* capY) {
            ZDefocus::tracedCaps(params, context, table.get(), sliceList[k].shapeCoc(), sliceRadii[k][group].first, sliceRadii[k][group].second, sliceList[k].shapeScale, capX, capY);
        };
        // A traced kernel is cut to its caps, and lensCellCentre() keeps it within them when the blend moves it.
        state->lensReach = [state](int k, int group) {
            int capX = 0;
            int capY = 0;
            state->caps(k, group, &capX, &capY);

            return ZDefocus::radiusReach(capX, capY);
        };
    } else if (image) {
        const uint64_t hash = BokehRunCache::imageHash(image->values.data(), image->width, image->height);
        state->kernel = [cache, image, hash, lenses, sliceRadii](int k, int group, int i, int j, const std::function<bool()>&) -> BokehRunCache::Runs {
            const std::pair<double, double>& r = sliceRadii[k][group];

            return cache->imageRuns(image->values.data(), image->width, image->height, hash, r.first, r.second, lenses[k]->clip(i, j));
        };
    } else {
        const BokehShapeParams shape = params.shape;
        state->kernel = [cache, shape, lenses, sliceRadii](int k, int group, int i, int j, const std::function<bool()>&) -> BokehRunCache::Runs {
            const BokehShapeParams clipped = lenses[k]->cellShape(shape, i, j, group);
            const std::pair<double, double>& r = sliceRadii[k][group];

            return cache->runs(clipped, r.first, r.second);
        };
    }
    if (!table) {
        state->lensReach = [sliceRadii](int k, int group) {
            const std::pair<double, double>& r = sliceRadii[k][group];

            return ZDefocus::radiusReach(BokehKernel::extent(r.first), BokehKernel::extent(r.second));
        };
    }
    state->lens = lens;
    state->groupSharp = std::move(groupSharp);
    std::map<const LensAberration*, int> bandOf;
    for (const std::shared_ptr<const LensAberration>& sliceLens : lenses) {
        const std::pair<std::map<const LensAberration*, int>::iterator, bool> added = bandOf.emplace(sliceLens.get(), (int)state->bands.size());
        if (added.second) {
            LensBandRuns band;
            band.cells = sliceLens->cells(window);
            band.groups = groups;
            band.margin = table ? 1 : 0;
            state->bands.push_back(band);
        }
        state->sliceLens.push_back(sliceLens);
        state->sliceBand.push_back(added.first->second);
    }
    state->coverageGroups = groups;
    // Two table reads per kernel row, for the weights and for each plane, per group; a traced
    // lens's blend gathers about twice.
    state->lensTaps = (std::size_t)(2 * (2 * haloY + 1)) * (std::size_t)groups * (table ? 2 : 1);
} // setUpLens

/**
 * @brief ZDefocus::tracedGathersByFft() for slice k's kernels of group, with the state's caps and kernels.
 **/
bool
fftGathers(const ZDefocusState& s,
           int k,
           int group,
           const std::function<bool()>& cancelled)
{
    int capX = 0;
    int capY = 0;
    s.caps(k, group, &capX, &capY);

    return ZDefocus::tracedGathersByFft(*s.sliceLens[(std::size_t)k], s.formatWidth, s.formatHeight, capX, capY, [&]() { return s.dense(k, group, 0, 0, cancelled); }, [&]() { return s.kernel(k, group, 0, 0, cancelled); });
}

/**
 * @brief NATRON_ZDEFOCUS_STATS's line per used, blurred slice of a CPU render. Its busy share is
 * its rows' summed time over its span times the threads, as its passes run one after another; a
 * longest run of lines near the span over the passes is one thread holding the rest up.
 **/
void
writeCpuSliceStats(const ZDefocusStats& stats,
                   const ZDefocusState& s,
                   const std::vector<unsigned char>& used,
                   int nThreads)
{
    const auto ms = [](const std::atomic<uint64_t>& ns) { return 1e-6 * (double)ns.load(std::memory_order_relaxed); };
    for (std::size_t k = 0; (k < used.size()) && (k < stats.slices.size()) && (k < s.layers.size()); ++k) {
        if (!used[k] || s.layers[k].sharp) {
            continue;
        }
        const ZDefocusStats::Slice& slice = stats.slices[k];
        int capX = 0;
        int capY = 0;
        int fftGroups = 0;
        int blurredGroups = 0;
        double cell = 0.;
        if (s.lens && (k < s.sliceLens.size()) && s.sliceLens[k]) {
            cell = s.sliceLens[k]->cellSize();
            for (int g = 0; g < s.lens->groupCount(); ++g) {
                if ((k < s.groupSharp.size()) && s.groupSharp[k][(std::size_t)g]) {
                    continue;
                }
                ++blurredGroups;
                fftGroups += s.gathersByFft((int)k, g) ? 1 : 0;
                if (s.caps) {
                    int x = 0;
                    int y = 0;
                    s.caps((int)k, g, &x, &y);
                    capX = std::max(capX, x);
                    capY = std::max(capY, y);
                }
            }
        }
        const char* const gather = (fftGroups == 0) ? "runs" : ((fftGroups == blurredGroups) ? "fft" : "mixed");
        const uint64_t kernelNs = slice.kernelNs.load(std::memory_order_relaxed);
        const uint64_t roundNs = std::min(kernelNs, slice.roundNs.load(std::memory_order_relaxed));
        const uint64_t first = slice.firstNs.load(std::memory_order_relaxed);
        const uint64_t last = slice.lastNs.load(std::memory_order_relaxed);
        const double wallNs = (last > first) ? (double)(last - first) : 0.;
        const double rowNs = (double)(slice.buildNs.load(std::memory_order_relaxed) + slice.gatherNs.load(std::memory_order_relaxed));
        char line[768];
        std::snprintf(line, sizeof(line),
                      "zdefocus cpu-slice slice=%zu cap=%dx%d cell=%.1f cells=%llu kernels=%llu runs=%llu gather=%s trace_ms=%.3f round_ms=%.3f fft_ms=%.3f "
                      "build_cpu_ms=%.3f gather_cpu_ms=%.3f wall_ms=%.3f busy=%.3f build_chunks=%llu build_max_chunk_ms=%.3f gather_chunks=%llu gather_max_chunk_ms=%.3f",
                      k, capX, capY, cell, (unsigned long long)slice.cells.load(), (unsigned long long)slice.kernels.load(), (unsigned long long)slice.runs.load(), gather,
                      1e-6 * (double)(kernelNs - roundNs), 1e-6 * (double)roundNs, ms(slice.fftNs), ms(slice.buildNs), ms(slice.gatherNs), 1e-6 * wallNs,
                      wallNs > 0. ? rowNs / (wallNs * (double)std::max(1, nThreads)) : 0., (unsigned long long)slice.buildChunks.load(), ms(slice.buildMaxChunkNs),
                      (unsigned long long)slice.gatherChunks.load(), ms(slice.gatherMaxChunkNs));
        writeStatsLine(line);
    }
}

} // anon namespace

bool
ZDefocus::gathersAt(double time,
                    ViewIdx view) const
{
    const KnobReader reader(time, view);

    const ZDefocusOutput output = outputOf((int)reader.value(_output));

    return (output == ZDefocusOutput::Result) || (output == ZDefocusOutput::DefocusError);
}

bool
ZDefocus::appliesMaskMix(double time,
                         ViewIdx view) const
{
    const KnobReader reader(time, view);

    return outputOf((int)reader.value(_output)) == ZDefocusOutput::Result;
}

bool
ZDefocus::defocusErrorPerPixel(const ZDefocusParams& params,
                               const PassContext& context) const
{
    if (params.output != ZDefocusOutput::DefocusError) {
        return false;
    }

    return ((params.shape.shape == BokehShape::Image) && !getInput(kZDefocusInputKernel)) || slices(params, context).empty();
}

StatusEnum
ZDefocus::renderOp(const RenderActionArgs& args,
                   const StagePlan& plan)
{
    return renderResult(args, plan, std::shared_ptr<const DefocusSideInputs>(), nullptr);
}

StatusEnum
ZDefocus::renderResult(const RenderActionArgs& args,
                       const StagePlan& plan,
                       const std::shared_ptr<const DefocusSideInputs>& probedInputs,
                       ZDefocusOccupancy* occupancy)
{
    const StatsClock::time_point renderStarted = StatsClock::now();
    const PassList full = opPasses(args.time, args.view, args.mappedScale);
    const auto run = [&](const PassList& list) -> StatusEnum {
        return occupancy ? eStatusOK : runPassesCpu(*this, plan, args, list);
    };

    if (full.empty()) {
        return run(full);
    }
    const char* lensKind = "plain";
    ZDefocusParams params = getParams(args.time, args.view);
    const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
    ZDefocusStatePtr state = std::make_shared<ZDefocusState>();
    std::vector<ZDefocusSlice> sliceList;
    std::shared_ptr<const LensTrace::LensTable> fillTable;
    // The traced lens's image stages resample what the defocus computes over the window and their reach.
    const TracedStageGeometry geometry = stageGeometry(args.time, args.view, context);
    std::shared_ptr<const LensTrace::LensStages> stages;
    int warpHaloX = 0;
    int warpHaloY = 0;
    RectI window = args.roi;
    const auto withoutBlur = [&]() {
        return run(tracedStagesOnlyPasses(params.traced, stages, geometry, args.roi, full.edgeMode));
    };
    // What the probe read when it ran for this render, else a fresh read; both complete params.
    const auto sideInputs = [&](std::shared_ptr<const DefocusSideInputs>* inputs) -> StatusEnum {
        const std::shared_ptr<const DefocusSideInputs> probed = probedInputs ? probedInputs : std::static_pointer_cast<const DefocusSideInputs>(renderContinuationState(args.time, args.view));
        if (probed && !probed->cancelled && !probed->noneNeeded && (probed->scale == args.mappedScale)) {
            if (!probed->passThrough && params.lens.isActive()) {
                Defocus::applySideInputs(*probed, params.frontFilterImage, &params.shape, &params.traced);
            }
            *inputs = probed;

            return eStatusOK;
        }
        std::shared_ptr<DefocusSideInputs> read = std::make_shared<DefocusSideInputs>();
        *inputs = read;

        return readSideInputs(args.time, args.view, args.mappedScale, &params, read.get());
    };

    const bool perPixelError = defocusErrorPerPixel(params, context);
    state->defocusError = (params.output == ZDefocusOutput::DefocusError) && !perPixelError;
    if (params.output == ZDefocusOutput::EdgeSplit) {
        state->cocRect = passListSourceRoI(args.roi, full);
    } else if (!params.gathers() || perPixelError) {
        state->cocRect = args.roi;
        if (params.output == ZDefocusOutput::Slices) {
            sliceList = slices(params, context);
        }
    } else if (params.lens.isActive()) {
        sliceList = slices(params, context);
        std::shared_ptr<const DefocusSideInputs> inputs;
        const StatusEnum status = sideInputs(&inputs);
        if (status != eStatusOK) {
            return status;
        }
        if (inputs->cancelled) {
            return eStatusOK;
        }
        if (inputs->passThrough || ((params.shape.shape == BokehShape::Image) && !inputs->kernelImage)) {
            return run(PassList());
        }
        const std::shared_ptr<const DefocusKernelImage> image = inputs->kernelImage;
        const std::shared_ptr<const LensTrace::LensTable> table = inputs->table;
        fillTable = table;
        if (occupancy && !table) {
            return eStatusOK;
        }
        if (table) {
            stages = inputs->stages;
            if (stages && !stages->isIdentity()) {
                tracedStageHalo(params.traced, stages.get(), geometry, &warpHaloX, &warpHaloY);
                window = RectI(args.roi.x1 - warpHaloX, args.roi.y1 - warpHaloY, args.roi.x2 + warpHaloX, args.roi.y2 + warpHaloY);
            }
        }
        NodeMetadataConstPtr metadata = getRenderMetadata(args.time, args.view);
        const RectI format = metadata ? metadata->getOutputFormat() : RectI();
        setUpLens(params, context, sliceList, format, window, _runCache, image, table, state.get());
        if (state->layers.empty()) {
            return withoutBlur();
        }
        lensKind = table ? "traced" : "aberrations";
        if (statsEnabled() && !occupancy) {
            state->stats = std::make_shared<ZDefocusStats>(sliceList.size());
        }
        state->cocRect = passListSourceRoI(args.roi, full);
        state->highlight = params.highlight;
        state->window = window;
        state->edgeMode = full.edgeMode;
    } else {
        sliceList = slices(params, context);
        std::shared_ptr<const DefocusSideInputs> inputs;
        const StatusEnum status = sideInputs(&inputs);
        if (status != eStatusOK) {
            return status;
        }
        if (inputs->cancelled) {
            return eStatusOK;
        }
        std::vector<std::shared_ptr<const BokehKernel>> kernels;
        buildKernels(params, sliceList, inputs->kernelImage.get(), &kernels);
        bool anyBlur = false;
        for (const std::shared_ptr<const BokehKernel>& kernel : kernels) {
            ZDefocusLayer layer;
            layer.sharp = !kernel || kernel->isIdentity();
            if (!layer.sharp) {
                layer.runs = kernel->runs();
                anyBlur = true;
            }
            state->layers.push_back(layer);
        }
        // Defocus Error still reports the fill and Max Size of sharp layers.
        if (!anyBlur && !state->defocusError) {
            return run(PassList());
        }
        if (statsEnabled()) {
            state->stats = std::make_shared<ZDefocusStats>(sliceList.size());
            for (std::size_t k = 0; k < state->layers.size(); ++k) {
                if (!state->layers[k].sharp) {
                    state->stats->addKernel(k, state->layers[k].runs.size());
                }
            }
        }
        state->cocRect = passListSourceRoI(args.roi, full);
        state->highlight = params.highlight;
        state->window = args.roi;
        state->edgeMode = full.edgeMode;
    }
    // The slice planes cover the scratch the result passes run over, which under Stretch holds
    // the source and the window rather than the whole halo.
    if (((params.gathers() && !perPixelError) || (params.output == ZDefocusOutput::EdgeSplit)) && (full.edgeMode == EdgeMode::Stretch) && !passScratchRect(*this, plan, full, args.roi, args.time, args.mappedScale, args.view, &state->cocRect)) {
        return eStatusFailed;
    }
    if (PassExec::isEmptyRect(state->cocRect)) {
        return withoutBlur();
    }

    // The depth under every pixel the passes read, from the Source's selected layer.
    ImageLayerDesc depthLayer;
    int depthChannel = -1;
    ImagePtr depth;
    if (resolveDepthChannel(args.time, args.view, &depthLayer, &depthChannel)) {
        RectI roi;
        depth = getImage(kZDefocusInputSource, args.time, args.mappedScale, args.view, NULL, &depthLayer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
        if (depth && !PassExec::isFloatImage(depth)) {
            return eStatusFailed;
        }
        if (depth && (depthChannel >= (int)depth->getComponentsCount())) {
            depth.reset();
        }
    }
    const RectI cocRect = state->cocRect;
    const int cocWidth = cocRect.width();
    const int cocHeight = cocRect.height();
    const std::size_t nPixels = (std::size_t)cocWidth * (std::size_t)cocHeight;
    state->slice.assign(nPixels, 0);
    const bool splitOutput = params.output == ZDefocusOutput::EdgeSplit;
    state->frac.assign((params.gathers() || splitOutput) ? nPixels : 0, 0.f);
    const bool debugOutput = (params.output == ZDefocusOutput::BlurRadius) || (params.output == ZDefocusOutput::Slices) || perPixelError;
    state->rgb.assign(debugOutput ? 3 * nPixels : 0, 0.f);
    state->maxSized.assign(state->defocusError ? nPixels : 0, 0);
    std::vector<unsigned char> used(sliceList.size(), 0);
    std::vector<double> centres;
    for (const ZDefocusSlice& slice : sliceList) {
        centres.push_back(slice.shapeCoc());
    }

    const DepthOfField dof(params.dof);
    ZDefocusDepthClasses classes;
    if (params.output == ZDefocusOutput::BlurRadius) {
        classes = blurRadiusClasses(dof);
    } else if (params.output == ZDefocusOutput::Slices) {
        classes = sliceClasses(params, context, dof, sliceList);
    } else if (params.output == ZDefocusOutput::DefocusError) {
        classes = maxSizeClasses(dof);
    }
    const RectI depthBounds = depth ? depth->getBounds() : RectI();
    const int depthComps = depth ? (int)depth->getComponentsCount() : 0;
    std::unique_ptr<Image::ReadAccess> access;
    if (depth) {
        access.reset(new Image::ReadAccess(depth.get()));
    }
    // The slice at or below coc and the weight of the next one, a tent between the two.
    const auto place = [&centres](double coc, uint16_t* slice, float* frac, std::vector<unsigned char>* chunkUsed) {
        std::size_t k = (std::size_t)(std::upper_bound(centres.begin(), centres.end(), coc) - centres.begin());
        float t = 0.f;
        if (k == 0) {
            k = 0;
        } else if (k >= centres.size()) {
            k = centres.size() - 1;
        } else {
            --k;
            t = (float)((coc - centres[k]) / (centres[k + 1] - centres[k]));
        }
        *slice = (uint16_t)k;
        *frac = t;
        (*chunkUsed)[k] = (*chunkUsed)[k] || (t < 1.f);
        if ((t > 0.f) && (k + 1 < chunkUsed->size())) {
            (*chunkUsed)[k + 1] = 1;
        }
    };
    const bool splitting = ((params.gathers() && !perPixelError) || splitOutput) && (params.edgeSplit != ZDefocusEdgeSplitMode::Off);
    std::vector<float> cocs(splitting ? nPixels : 0, 0.f);
    std::mutex usedMutex;
    RenderCancellation cancel(this);
    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    ZDefocusState* s = state.get();
    PassExec::forEachLineChunk(cocHeight, (std::size_t)cocWidth, nThreads, cancel, [&](int first, int end) {
        std::vector<float> row((std::size_t)cocWidth, 0.f);
        std::vector<unsigned char> chunkUsed(used.size(), 0);
        for (int r = first; r < end; ++r) {
            if (depth) {
                PassExec::readChannelRow(depth.get(), access.get(), depthBounds, depthComps, depthChannel, cocRect.x1, cocRect.y1 + r, cocWidth, full.edgeMode, row.data());
                if (params.adjustsDepth()) {
                    for (float& d : row) {
                        d = params.adjustedDepth(d);
                    }
                }
            }
            const std::size_t base = (std::size_t)r * cocWidth;
            for (int x = 0; x < cocWidth; ++x) {
                if (params.output == ZDefocusOutput::FocalPlane) {
                    // At full size, whatever the scale: in focus below half a pixel of radius.
                    const double coc = dof.coc(row[x]);
                    s->slice[base + x] = (std::abs(coc) < 1.) ? kClassInFocus : ((coc < 0.) ? kClassFront : kClassBehind);
                    continue;
                }
                if (params.output == ZDefocusOutput::BlurRadius) {
                    const ZDefocusBlurRadius radius = blurRadius(dof, classes, row[x]);
                    float* const rgb = &s->rgb[3 * (base + x)];
                    rgb[0] = radius.signedCoc;
                    rgb[1] = radius.size;
                    rgb[2] = radius.cappedSize;
                    continue;
                }
                if (params.output == ZDefocusOutput::Slices) {
                    sliceColour(sliceList, (int)classes.classOf(row[x]), &s->rgb[3 * (base + x)]);
                    continue;
                }
                if (perPixelError) {
                    s->rgb[3 * (base + x) + 1] = (float)classes.classOf(row[x]);
                    continue;
                }
                if (s->defocusError) {
                    s->maxSized[base + x] = (unsigned char)classes.classOf(row[x]);
                }
                if (splitOutput && !splitting) {
                    continue;
                }
                const double coc = pixelCoc(params, context, dof, row[x]);
                if (splitting) {
                    cocs[base + x] = (float)coc;
                    continue;
                }
                place(coc, &s->slice[base + x], &s->frac[base + x], &chunkUsed);
            }
        }
        const std::lock_guard<std::mutex> lock(usedMutex);
        for (std::size_t k = 0; k < used.size(); ++k) {
            used[k] = used[k] || chunkUsed[k];
        }
    });
    access.reset();
    if (cancel.check()) {
        return eStatusOK;
    }

    if (splitOutput) {
        // Only the split's ends matter here, not the slices they fall in.
        const SlicePlacer unplaced = [](double, uint16_t*, float*, std::vector<unsigned char>*) { };
        if (splitting && !splitEdges(params.edgeSplit, cocs, cocWidth, cocHeight, nThreads, cancel, unplaced, state.get(), &used)) {
            return eStatusOK;
        }
        if (params.edgeSplit == ZDefocusEdgeSplitMode::Snap) {
            state->cocs = std::move(cocs);
        }
        PassList list = perPixelPasses(params, state);
        list.edgeMode = full.edgeMode;
        list.stretchReachX = full.stretchReachX;
        list.stretchReachY = full.stretchReachY;

        return run(list);
    }
    if (!params.gathers() || perPixelError) {
        return run(perPixelPasses(params, state));
    }
    if (splitting && !splitEdges(params.edgeSplit, cocs, cocWidth, cocHeight, nThreads, cancel, place, state.get(), &used)) {
        return eStatusOK;
    }
    groupBounds(sliceList, used, context.scale.toOfxPointD().y, &state->opensGroup, &state->closesGroup);
    if (params.fillBehind) {
        setUpFill(params, context, sliceList, fillTable.get(), used, state.get());
    }
    std::size_t fftSlices = 0;
    const StatsClock::time_point choiceStarted = StatsClock::now();
    if (occupancy) {
        state->occupancyOnly = true;
        state->occupancyOut = occupancy;
        const PassExtent extent = passListExtent(full);
        PassList list = resultPasses(std::max(0, extent.haloX - warpHaloX), std::max(0, extent.haloY - warpHaloY), full.passes.front().tapsPerSample, state, used);
        list.edgeMode = full.edgeMode;
        list.stretchReachX = full.stretchReachX;
        list.stretchReachY = full.stretchReachY;
        PassList rendered = list;
        appendTracedStagePass(&rendered, params.traced, stages, geometry, args.roi);
        occupancy->window = state->window;
        occupancy->scale = args.mappedScale;
        occupancy->used = used;

        return runOccupancyPasses(args, plan, list, rendered, occupancy);
    }
    // The cells the gathers read, as the probe finds them for the GPU, for the counts to compare.
    ZDefocusOccupancy occupied;
    const bool tracedLens = std::strcmp(lensKind, "traced") == 0;
    if (tracedLens) {
        state->occupancyOut = &occupied;
    }
    if (state->dense) {
        const int groups = state->lens->groupCount();
        state->fftGroup.assign(sliceList.size(), std::vector<unsigned char>((std::size_t)groups, 0));
        std::vector<std::pair<int, int>> blurred;
        for (std::size_t k = 0; k < sliceList.size(); ++k) {
            if (!used[k] || state->layers[k].sharp) {
                continue;
            }
            for (int g = 0; g < groups; ++g) {
                if (!state->groupSharp[k][(std::size_t)g]) {
                    blurred.emplace_back((int)k, g);
                }
            }
        }
        const std::function<bool()> cancelled = [&cancel]() { return cancel.check(); };
        // Where it is left open, a choice builds a kernel, seconds for the largest.
        parallelForCancellable((int)blurred.size(), nThreads, cancel, [&](int c) {
            const std::pair<int, int>& kg = blurred[(std::size_t)c];
            state->fftGroup[(std::size_t)kg.first][(std::size_t)kg.second] = fftGathers(*state, kg.first, kg.second, cancelled) ? 1 : 0;
        });
        if (cancel.check()) {
            return eStatusOK;
        }
        for (const std::vector<unsigned char>& groupsByFft : state->fftGroup) {
            fftSlices += (std::find(groupsByFft.begin(), groupsByFft.end(), (unsigned char)1) != groupsByFft.end()) ? 1 : 0;
        }
    }
    const PassExtent extent = passListExtent(full);
    const Pass& first = full.passes.front();

    // The first pass carries the defocus's halo; the stages' pass adds its own.
    PassList list = resultPasses(std::max(0, extent.haloX - warpHaloX), std::max(0, extent.haloY - warpHaloY), first.tapsPerSample, state, used);
    list.edgeMode = full.edgeMode;
    list.stretchReachX = full.stretchReachX;
    list.stretchReachY = full.stretchReachY;
    appendTracedStagePass(&list, params.traced, stages, geometry, args.roi);

    const StatsClock::time_point passesStarted = StatsClock::now();
    const StatusEnum status = runPassesCpu(*this, plan, args, list);
    const StatsClock::time_point passesEnded = StatsClock::now();
    state->occupancyOut = nullptr;
    std::size_t occupiedSlices = 0;
    std::size_t occupiedCells = 0;
    if (tracedLens) {
        occupied.count(~0u, state->window, &occupiedSlices, &occupiedCells);
        const std::lock_guard<std::mutex> lock(lastFftStatsMutex);
        lastOccupiedSlicesSeen = occupiedSlices;
        lastOccupiedCellsSeen = occupiedCells;
    }
    ZDefocusFftStats fftStats;
    if (state->dense) {
        fftStats = state->fftPool->stats(fftSlices);
        for (std::size_t k = 0; k < state->fftGroup.size(); ++k) {
            unsigned fftGroups = 0;
            for (std::size_t g = 0; g < state->fftGroup[k].size(); ++g) {
                if (used[k] && !state->layers[k].sharp && !state->groupSharp[k][g]) {
                    fftStats.choices.push_back({ (int)k, (int)g, state->fftGroup[k][g] != 0 });
                    fftGroups |= (state->fftGroup[k][g] != 0) ? (1u << g) : 0u;
                }
            }
            fftStats.distinctCells += tracedLens ? occupied.sliceCells(k, fftGroups, state->window) : 0;
        }
        const std::lock_guard<std::mutex> lock(lastFftStatsMutex);
        lastFftStatsSeen = fftStats;
    }
    if (const ZDefocusStats* stats = state->stats.get()) {
        std::size_t usedSlices = 0;
        for (unsigned char u : used) {
            usedSlices += u ? 1 : 0;
        }
        char line[960];
        std::snprintf(line, sizeof(line),
                      "zdefocus device=cpu ok=%d cancelled=%d lens=%s window=%dx%d slices=%zu used=%zu kernels=%llu runs=%llu max_kernel_runs=%llu "
                      "max_slice_runs=%llu build_cpu_ms=%.3f gather_cpu_ms=%.3f fft_slices=%zu fft_cells=%zu occupied_slices=%zu occupied_cells=%zu fft_ms=%.3f fft_bytes=%zu "
                      "fft_scratches=%zu fft_block_bytes=%zu wall_ms=%.3f threads=%d",
                      status == eStatusOK ? 1 : 0, cancel.check() ? 1 : 0, lensKind, args.roi.width(), args.roi.height(), sliceList.size(), usedSlices,
                      (unsigned long long)stats->kernels.load(), (unsigned long long)stats->runs.load(), (unsigned long long)stats->maxKernelRuns.load(),
                      (unsigned long long)stats->maxSliceRuns(), 1e-6 * (double)stats->buildNs.load(), 1e-6 * (double)stats->gatherNs.load(),
                      fftStats.slices, fftStats.cells, occupiedSlices, occupiedCells, fftStats.milliseconds, fftStats.bytes, fftStats.scratches, fftStats.blockBytes,
                      millisecondsSince(renderStarted), nThreads);
        writeStatsLine(line);
        writeCpuSliceStats(*stats, *state, used, nThreads);
        const auto ms = [](StatsClock::time_point a, StatsClock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        // Only the slices' build and composite rows count as busy, so the prefix tables and the
        // other passes read as idle: the share is a lower bound.
        const double busyMs = 1e-6 * (double)(stats->buildNs.load() + stats->gatherNs.load());
        const double passesMs = ms(passesStarted, passesEnded);
        std::snprintf(line, sizeof(line),
                      "zdefocus cpu-phase setup_ms=%.3f fft_choice_ms=%.3f passes_ms=%.3f build_gather_cpu_ms=%.3f passes_busy=%.3f threads=%d",
                      ms(renderStarted, choiceStarted), ms(choiceStarted, passesStarted), passesMs, busyMs,
                      passesMs > 0. ? busyMs / (passesMs * (double)std::max(1, nThreads)) : 0., nThreads);
        writeStatsLine(line);
    }

    return status;
} // ZDefocus::renderResult

StatusEnum
ZDefocus::runOccupancyPasses(const RenderActionArgs& args,
                             const StagePlan& plan,
                             const PassList& list,
                             const PassList& rendered,
                             ZDefocusOccupancy* occupancy)
{
    if ((plan.mix == 0.) || PassExec::isEmptyRect(args.roi)) {
        return eStatusOK;
    }
    PassExec::PlaneJob job;
    ImageLayerDesc sourceLayer;
    if ((plan.sourceInput < 0) || !getInput(plan.sourceInput) || !resolveInputPlaneForRender(plan.sourceInput, args.time, args.view, &sourceLayer, NULL)) {
        return eStatusOK;
    }
    RectI sourceRoI;
    job.src = getImage(plan.sourceInput, args.time, args.mappedScale, args.view, NULL, &sourceLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &sourceRoI);
    if (!job.src || !PassExec::isFloatImage(job.src)) {
        return eStatusOK;
    }
    job.nComps = std::min(4, (int)job.src->getComponentsCount());
    job.channels = PassExec::processedBitsForImage(sourceLayer, job.nComps, args.processChannels);
    if (plan.divisorChannel >= 0) {
        RectI divisorRoI;
        job.divisor = getImage(plan.sourceInput, args.time, args.mappedScale, args.view, NULL, &plan.divisorLayer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &divisorRoI);
        if (job.divisor && PassExec::isFloatImage(job.divisor) && (plan.divisorChannel < (int)job.divisor->getComponentsCount())) {
            job.divisorChannel = plan.divisorChannel;
            job.skipChannel = Node::getUnPremultSkipChannel(sourceLayer.isColorLayer() ? job.src->getComponents() : sourceLayer, plan.divisorLayer, plan.divisorChannel);
        } else {
            job.divisor.reset();
        }
    }

    // Over the scratch the render's list, stage pass included, runs over, so that the cells land
    // where its gathers read them.
    RectI bufferRect;
    if (!passScratchRect(*this, plan, rendered, args.roi, args.time, args.mappedScale, args.view, &bufferRect) || PassExec::isEmptyRect(bufferRect)) {
        return eStatusOK;
    }
    job.lock();
    const PassExec::ProcessedPlanes planes(job);
    const int nPlanes = planes.count();
    const std::size_t planeSize = (std::size_t)bufferRect.width() * (std::size_t)bufferRect.height();
    if (!nPlanes || !planeSize) {
        return eStatusOK;
    }
    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    RenderCancellation cancel(this);
    HostScratchFloats sourceStorage;
    std::vector<HostScratchFloats> extraStorage(list.scratchSlots - 1);
    const ScratchSetHolder scratchHolder(sourceStorage, extraStorage, ScratchSetRegistry::global());
    sourceStorage.reserve(planeSize * nPlanes);
    PassScratch scratch;
    scratch.rect = bufferRect;
    scratch.width = bufferRect.width();
    scratch.height = bufferRect.height();
    scratch.nPlanes = nPlanes;
    scratch.planeSize = planeSize;
    scratch.buffers.push_back(sourceStorage.data());
    scratch.nComps = job.nComps;
    for (int c : planes.channel) {
        scratch.channelBits.push_back(pixelKernelChannelBit(job.nComps, c));
    }
    for (HostScratchFloats& slot : extraStorage) {
        slot.reserve(planeSize * nPlanes);
        scratch.buffers.push_back(slot.data());
    }
    PassExec::fillBuffer(job, planes, bufferRect, list.edgeMode, nThreads, cancel, sourceStorage.data());
    if (cancel.check()) {
        return eStatusOK;
    }
    runPassListOnScratch(list, scratch, nThreads, cancel);
    occupancy->nComps = job.nComps;
    occupancy->complete = !cancel.check();

    return eStatusOK;
} // ZDefocus::runOccupancyPasses

void
ZDefocus::getRegionsOfInterest(double time,
                               const RenderScale& scale,
                               const RectD& outputRoD,
                               const RectD& renderWindow,
                               ViewIdx view,
                               RoIMap* ret)
{
    StagedImageEffect::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    // The whole of each side input the render reads, whatever the window, and nothing of the others.
    const ZDefocusParams params = getParams(time, view);
    const unsigned int level = scale.toMipmapLevel();
    RectD aperture;
    RectD frontFilter;
    RectD kernel;
    if (params.gathers()) {
        if (params.apertureMap && !sideInputRegionAtLevel(*this, kZDefocusInputAperture, time, view, level, &aperture)) {
            aperture = RectD();
        }
        if (params.frontFilterImage && !sideInputRegionAtLevel(*this, kZDefocusInputFrontFilter, time, view, level, &frontFilter)) {
            frontFilter = RectD();
        }
        EffectInstancePtr input = getInput(kZDefocusInputKernel);
        bool isProjectFormat = false;
        if (input && (params.shape.shape == BokehShape::Image)
            && (input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &kernel, &isProjectFormat) != eStatusOK)) {
            kernel = RectD();
        }
    }
    setSideInputRegions(*this, { { kZDefocusInputAperture, aperture }, { kZDefocusInputFrontFilter, frontFilter }, { kZDefocusInputKernel, kernel } }, ret);
}

void
ZDefocus::onEffectCreated(bool /*mayCreateFileDialog*/,
                          const CreateNodeArgs& /*args*/)
{
    refreshKernelWarning();
    refreshLensKnobs();
    refreshFilmFormat();
    refreshFocusMethod();
}

void
ZDefocus::onKnobsLoaded()
{
    refreshLensKnobs();
    refreshFilmFormat();
    refreshFocusMethod();
}

void
ZDefocus::onInputChanged(int /*inputNo*/)
{
    refreshKernelWarning();
}

void
ZDefocus::onCurrentFrameMetadataChanged(const NodeMetadata& metadata)
{
    StagedImageEffect::onCurrentFrameMetadataChanged(metadata);
    // The diagram's corner field follows the input's format.
    _tracedLensKnobs.requestDiagramRefresh(this);
}

bool
ZDefocus::knobChanged(KnobI* k,
                      ValueChangedReasonEnum reason,
                      ViewSpec /*view*/,
                      double time,
                      bool originatedFromMainThread)
{
    if (TracedLensKnobs::affectsDiagram(k, { kZDefocusParamFStop, kZDefocusParamFocalLength, kZDefocusParamFilmFormat, kZDefocusParamFilmBackWidth, kZDefocusParamFocusMethod, kZDefocusParamFilmbackOffset, kZDefocusParamFocalPlane, kZDefocusParamDepthUnits, kZDefocusParamSceneUnit, kZDefocusParamMode })) {
        _tracedLensKnobs.requestDiagramRefresh(this);
        // A focus the lens reaches can render as an identity, which never reaches the side inputs
        // that take the hold's warning back; the next traced render posts it again if it still holds.
        if (reason != eValueChangedReasonTimeChanged) {
            _lensError.clearWarning(getNode());
        }
    }
    KnobChoicePtr type = _kernelType.lock();
    if (type && (k == type.get())) {
        refreshKernelWarning();
        refreshLensKnobs();

        return true;
    }
    KnobChoicePtr filmFormat = _filmFormat.lock();
    if (filmFormat && (k == filmFormat.get())) {
        const std::vector<Optics::FilmFormat>& formats = Optics::filmFormats();
        const int index = filmFormat->getValue();
        KnobDoublePtr width = _filmBackWidth.lock();

        if (width && (index > 0) && (index < (int)formats.size()) && (width->getValue() != formats[(std::size_t)index].widthMm)) {
            // Recorded into the choice's own undo step, so undoing the choice restores a custom width.
            recordKnobEdit(width);
            width->setValue(formats[(std::size_t)index].widthMm);
        }
        refreshFilmFormat();

        return true;
    }
    KnobChoicePtr focusMethod = _focusMethod.lock();
    KnobChoicePtr mode = _mode.lock();
    if ((focusMethod && (k == focusMethod.get())) || (mode && (k == mode.get()))) {
        refreshFocusMethod();

        return true;
    }
    if (_frontFilterKnobs.knobChanged(k)) {
        refreshLensKnobs();

        return true;
    }
    if (_creativeKnobs.knobChanged(k, reason)) {
        _tracedLensKnobs.requestDiagramRefresh(this);

        return true;
    }
    if (_tracedLensKnobs.knobChanged(k)) {
        refreshLensKnobs();
        // The next render posts the error again if the lens still cannot be traced.
        _lensError.set(getNode(), std::string());

        return true;
    }
    KnobDoublePtr point = _focalPoint.lock();
    if (point && (k == point.get())) {
        // Only a move the user makes refocuses; restoring a project or an undo of the
        // Focal Plane must not.
        if (originatedFromMainThread && ((reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonNatronGuiEdited))) {
            sampleFocalPoint(time);
        }

        return true;
    }

    return false;
}

void
ZDefocus::sampleFocalPoint(double time)
{
    EffectInstancePtr input = getInput(kZDefocusInputSource);
    KnobDoublePtr point = _focalPoint.lock();
    KnobDoublePtr focalPlane = _focalPlane.lock();
    const ViewIdx view(0);
    ImageLayerDesc layer;
    int channel = -1;

    if (!input || !point || !focalPlane || !resolveDepthChannel(time, view, &layer, &channel)) {
        return;
    }
    NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(kZDefocusInputSource) : 1.;
    const int x = (int)std::floor(point->getValue(0) / ((par > 0.) ? par : 1.));
    const int y = (int)std::floor(point->getValue(1));
    RectI rendered;
    ImagePtr image = renderNodeImage(input->getNode(), time, view, 0, RectI(x, y, x + 1, y + 1), layer, &rendered);
    if (!image || PassExec::isEmptyRect(rendered) || !PassExec::isFloatImage(image) || (channel >= (int)image->getComponentsCount())) {
        return;
    }
    float value = 0.f;
    {
        const RectI bounds = image->getBounds();
        Image::ReadAccess access(image.get());
        PassExec::readChannelRow(image.get(), &access, bounds, (int)image->getComponentsCount(), channel, x, y, 1, 0.f, &value);
    }
    value = getParams(time, view).adjustedDepth(value);
    if (std::isfinite(value)) {
        focalPlane->setValue((double)value);
    }
}

void
ZDefocus::setKernelWarning(const std::string& message)
{
    const NodePtr node = getNode();

    if (!node) {
        return;
    }
    QString current;
    int type = 0;
    node->getPersistentMessage(&current, &type, false);
    if (!message.empty()) {
        if (current != QString::fromUtf8(message.c_str())) {
            node->setPersistentMessage(eMessageTypeWarning, message);
        }

        return;
    }
    // Only our own warnings are taken back: anything posted since has replaced them.
    if ((current == QString::fromUtf8(Defocus::kernelNotConnectedMessage().c_str())) || (current == QString::fromUtf8(Defocus::kernelEmptyMessage().c_str()))) {
        node->clearPersistentMessage(false);
    }
}

void
ZDefocus::refreshKernelWarning()
{
    KnobChoicePtr type = _kernelType.lock();
    const bool image = type && (shapeOf(type->getValue()) == BokehShape::Image);

    setKernelWarning((image && !getInput(kZDefocusInputKernel)) ? Defocus::kernelNotConnectedMessage() : std::string());
}

void
ZDefocus::refreshFilmFormat()
{
    KnobChoicePtr filmFormat = _filmFormat.lock();
    KnobDoublePtr width = _filmBackWidth.lock();

    if (filmFormat && width) {
        width->setAllDimensionsEnabled(filmFormat->getValue() == 0);
    }
}

void
ZDefocus::refreshFocusMethod()
{
    KnobChoicePtr focusMethod = _focusMethod.lock();
    KnobChoicePtr mode = _mode.lock();
    KnobDoublePtr focalPlane = _focalPlane.lock();
    KnobDoublePtr focalPoint = _focalPoint.lock();
    KnobDoublePtr offset = _filmbackOffset.lock();
    const bool byOffset = focusMethod && mode && (mode->getValue() == kModeLens) && (focusMethod->getValue() == kFocusMethodFilmbackOffset);

    if (focalPlane) {
        focalPlane->setAllDimensionsEnabled(!byOffset);
    }
    if (focalPoint) {
        focalPoint->setSecret(byOffset);
        focalPoint->setAllDimensionsEnabled(!byOffset);
    }
    if (offset) {
        offset->setAllDimensionsEnabled(byOffset);
    }
    KnobDoublePtr sizeScale = _sizeScale.lock();
    if (sizeScale && mode) {
        sizeScale->setAllDimensionsEnabled(mode->getValue() == kModeLens);
    }
}

void
ZDefocus::refreshLensKnobs()
{
    KnobChoicePtr type = _kernelType.lock();

    const bool traced = _tracedLensKnobs.refresh(this, type && (shapeOf(type->getValue()) == BokehShape::Image));
    _creativeKnobs.refresh(this, traced);
    KnobChoicePtr precision = _kernelPrecision.lock();
    if (precision) {
        precision->setAllDimensionsEnabled(traced);
    }
    _tracedLensKnobs.refreshDiagram(this, traced);
    _frontFilterKnobs.refresh(this, type && (shapeOf(type->getValue()) == BokehShape::Image), traced);
}

NATRON_NAMESPACE_EXIT
