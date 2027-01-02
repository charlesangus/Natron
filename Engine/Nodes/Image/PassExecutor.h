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

#ifndef Engine_Nodes_Image_PassExecutor_h
#define Engine_Nodes_Image_PassExecutor_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <bitset>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "Engine/EffectInstance.h"
#include "Engine/EngineFwd.h"
#include "Engine/HostImageMemory.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Image/EdgeSample.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBlur.h"
#endif

NATRON_NAMESPACE_ENTER

struct StagePlan;

/**
 * @brief The planar-buffer plumbing of the Passes executor, ported from openfx-misc's
 * CImgFilterPluginHelper: the source over a planar buffer, whole-line parallelism, and the write
 * back with premultiply, mask and mix.
 **/
namespace PassExec {
// How many lines a worker filters or writes between two abort checks.
const int kAbortCheckLines = 16;

/**
 * @brief How many lines of samplesPerLine samples read each (pixels times taps per pixel) a
 * worker runs between two abort checks: kAbortCheckLines for cheap lines, fewer as lines cost
 * more, down to a check before every line. A pool thread only sees an abort once the thread that
 * owns the cancellation has checked, so the interval counts twice in how long a cancel takes.
 **/
int abortCheckLines(std::size_t samplesPerLine) WARN_UNUSED_RETURN;

/**
 * @brief The index in an nComps-channel pixel of the channel on colour bit `bit`, or -1.
 **/
int channelIndexForBit(int nComps, int bit) WARN_UNUSED_RETURN;

/**
 * @brief The bits processed in a dstNComps-channel image holding `plane`. A one-channel plane
 * rendered into a wider image sits where EffectInstance's copy back reads it: alpha for a colour
 * plane, channel 0 otherwise.
 **/
std::bitset<4> processedBitsForImage(const ImageLayerDesc& plane, int dstNComps, const std::bitset<4>& planeBits) WARN_UNUSED_RETURN;

bool isFloatImage(const ImagePtr& image) WARN_UNUSED_RETURN;

bool isEmptyRect(const RectI& r) WARN_UNUSED_RETURN;

bool isEmptyRect(const RectD& r) WARN_UNUSED_RETURN;

/**
 * @brief OFX::Coords::toPixelEnclosing().
 **/
RectI toPixelEnclosing(const RectD& r, const RenderScale& scale, double par) WARN_UNUSED_RETURN;

/**
 * @brief OFX::Coords::toCanonical().
 **/
RectD toCanonical(const RectI& r, const RenderScale& scale, double par) WARN_UNUSED_RETURN;

/**
 * @brief OFX::Coords::rectIntersection(): rectangles that merely touch still intersect, and a
 * failed intersection leaves an empty rectangle at the origin.
 **/
bool intersectRects(const RectI& a, const RectI& b, RectI* out);

/**
 * @brief Copies `width` pixels of row y starting at x0 into row (nComps floats per pixel),
 * writing zero wherever the image has no pixel. An image in another layout is mapped channel by
 * colour bit, a channel it lacks reading as zero.
 **/
void readSourceRow(const Image* image,
                   const Image::ReadAccess* access,
                   const RectI& bounds,
                   int srcNComps,
                   int x0,
                   int y,
                   int width,
                   int nComps,
                   float* row);

/**
 * @brief readSourceRow(), read outside the image by mode (EdgeSample::coord()). With no image, or
 * an empty one, the row is zero.
 **/
void readSourceRow(const Image* image,
                   const Image::ReadAccess* access,
                   const RectI& bounds,
                   int srcNComps,
                   int x0,
                   int y,
                   int width,
                   int nComps,
                   EdgeMode mode,
                   float* row);

/**
 * @brief One value per pixel of `channel` of row y, `fill` wherever the image has no pixel: for
 * a read whose missing pixels stand for a value (an opaque alpha, an unset mask) rather than for
 * the image's edge.
 **/
void readChannelRow(const Image* image,
                    const Image::ReadAccess* access,
                    const RectI& bounds,
                    int imageNComps,
                    int channel,
                    int x0,
                    int y,
                    int width,
                    float fill,
                    float* row);

/**
 * @brief One value per pixel of `channel` of row y, read outside the image by mode
 * (EdgeSample::coord()). With no image, or an empty one, the row is zero.
 **/
void readChannelRow(const Image* image,
                    const Image::ReadAccess* access,
                    const RectI& bounds,
                    int imageNComps,
                    int channel,
                    int x0,
                    int y,
                    int width,
                    EdgeMode mode,
                    float* row);

/**
 * @brief The value of `channel` at (x, y), read outside the image by mode (EdgeSample::pixel()).
 * Zero with no image, or an empty one.
 **/
float readChannelAt(const Image* image,
                    const Image::ReadAccess* access,
                    const RectI& bounds,
                    int imageNComps,
                    int channel,
                    int x,
                    int y,
                    EdgeMode mode) WARN_UNUSED_RETURN;

/**
 * @brief One output plane of a render with the images it reads. Image::getBounds() takes the
 * image's lock, which a pool thread must never ask for: behind a writer waiting on an image this
 * render holds for reading, it blocks forever. lock() reads the bounds and takes the accesses on
 * the calling thread, and the pool threads only compute pixel addresses through them. A job
 * with no dst only reads, through fillBuffer().
 **/
struct PlaneJob {
    ImagePtr dst;
    std::bitset<4> channels;
    ImagePtr src;
    ImagePtr divisor;
    int divisorChannel;
    int skipChannel;
    int nComps;
    int srcNComps;
    int divisorNComps;
    RectI srcBounds;
    RectI divisorBounds;
    std::shared_ptr<Image::ReadAccess> srcAccess;
    std::shared_ptr<Image::ReadAccess> divisorAccess;
    std::shared_ptr<Image::WriteAccess> dstAccess;

    PlaneJob();

    void lock();
};

/**
 * @brief The mask a render reads, locked on the calling thread like PlaneJob. With no image, an
 * applied mask reads as zero everywhere.
 **/
struct MaskInput {
    bool applied;
    bool invert;
    ImagePtr image;
    int channel;
    int nComps;
    RectI bounds;
    std::shared_ptr<Image::ReadAccess> access;
    // What the mask reads past bounds.
    EdgeMode edgeMode;

    MaskInput();

    void lock();
};

/**
 * @brief The processed channels of job, one buffer plane each in channel order, the way
 * CImgFilterPluginHelper extracts them. planeOfChannel maps a channel to its plane or -1.
 **/
struct ProcessedPlanes {
    std::vector<int> channel;
    int planeOfChannel[4];

    explicit ProcessedPlanes(const PlaneJob& job);

    int count() const WARN_UNUSED_RETURN
    {
        return (int)channel.size();
    }
};

/**
 * @brief How nLines lines of pixelsPerLine pixels each are split for nThreads threads:
 * consecutive bands of linesPerBand lines, the last possibly shorter, count in all. One band when
 * nThreads is 1 or the work is too small to be worth sharing; no band when nLines is not positive.
 **/
struct LineBands {
    int linesPerBand = 0;
    int count = 0;
};

LineBands splitLines(int nLines, std::size_t pixelsPerLine, int nThreads) WARN_UNUSED_RETURN;

/**
 * @brief Runs body(first, end) over [0, nLines) split by splitLines() on the global pool,
 * stopping once cancel is set. Each line is processed whole by one call, so the result does not
 * depend on the split.
 **/
void forEachLineChunk(int nLines,
                      std::size_t pixelsPerLine,
                      int nThreads,
                      RenderCancellation& cancel,
                      const std::function<void(int, int)>& body);

/**
 * @brief Fills buffer, one bufferRect-sized plane per processed channel, with the source of job,
 * outside its image by edgeMode (EdgeSample::pixel()), divided by the "(Un)premult by" channel where that is usable.
 **/
void fillBuffer(const PlaneJob& job,
                const ProcessedPlanes& planes,
                const RectI& bufferRect,
                EdgeMode edgeMode,
                int nThreads,
                RenderCancellation& cancel,
                float* buffer);

/**
 * @brief What writeWindow() writes: roi, of which processWindow (when processing) is taken from
 * the planar buffer over bufferRect and the rest passed through from the source.
 **/
struct WindowLayout {
    RectI roi;
    RectI processWindow;
    bool processing;
    RectI bufferRect;
    const float* buffer;
    float mix;
    // How the source the window blends with and passes through reads past its image.
    EdgeMode sourceEdgeMode = EdgeMode::Black;
};

/**
 * @brief Writes job's window in row bands: each processed channel of the processed window is
 * the buffer value multiplied back by the divisor, then blended with the undivided
 * source by mask x mix; unprocessed channels and the pixels outside the processed window pass
 * through. The source reads past its image by layout.sourceEdgeMode, and a buffer value outside
 * bufferRect as zero.
 **/
void writeWindow(const PlaneJob& job,
                 const ProcessedPlanes& planes,
                 const MaskInput& mask,
                 const WindowLayout& layout,
                 int nThreads,
                 RenderCancellation& cancel);

/**
 * @brief Whether view holds nComps floats per pixel at a float-aligned offset, rows at least as
 * long as its bounds.
 **/
bool isUsableGpuView(const GpuImageView& view, int nComps) WARN_UNUSED_RETURN;

/**
 * @brief The part of view over r, which lies within view's bounds; an empty view when r is empty.
 **/
GpuImageView cropGpuView(const GpuImageView& view, const RectI& r) WARN_UNUSED_RETURN;

#ifdef NATRON_HAVE_GPU
gpu::GpuBlurRect toGpuBlurRect(const RectI& r) WARN_UNUSED_RETURN;

gpu::GpuBlurImage toGpuBlurImage(const GpuImageView& view) WARN_UNUSED_RETURN;
#endif
} // namespace PassExec

/**
 * @brief What one pass of a Passes op computes over the planar scratch buffers.
 *
 * LineX and LineY filter every row, or every column, of one scratch slot in place, each line
 * whole. Gather computes each output pixel from a neighbourhood of the buffers, Point from the same
 * pixel of them. Resample and Downsample change the sampling grid; they are declared for the
 * resampling ops and neither executor runs them yet.
 **/
enum class PassKind : unsigned char {
    LineX,
    LineY,
    Gather,
    Point,
    Resample,
    Downsample
};

/**
 * @brief The scratch buffers a pass reads and writes: nPlanes planes of width x height floats
 * over rect per slot, slot 0 holding the divided source when the passes start. channelBits holds
 * the channel of each plane, in the bit space of pixelKernelChannelBit() for an nComps-channel
 * image, for a pass that combines channels. mask is set for a list with opMask whose mask is
 * applied: one plane of width x height floats over rect, the mask's channel there and 0 outside
 * the mask's image; null when no mask is applied, which reads as 1 everywhere. cancel is the
 * render's cancellation while a Gather or Point pass runs, null otherwise: see passCancelled().
 **/
struct PassScratch {
    RectI rect;
    int width = 0;
    int height = 0;
    int nPlanes = 0;
    std::size_t planeSize = 0;
    std::vector<float*> buffers;
    int nComps = 0;
    std::vector<int> channelBits;
    const float* mask = nullptr;
    RenderCancellation* cancel = nullptr;

    float* plane(int slot,
                 int p) const
    {
        return buffers[slot] + (std::size_t)p * planeSize;
    }
};

/**
 * @brief For a row worker that waits on work outside its pass, such as a kernel another thread is
 * building: whether the render was aborted, from any thread, or empty with no cancellation.
 **/
std::function<bool()> passCancelled(const PassScratch& scratch) WARN_UNUSED_RETURN;

/**
 * @brief Filters count adjacent lines of length samples, consecutive samples stride floats
 * apart and adjacent lines one float apart. count is 1 except for a LineY pass with a column
 * block.
 **/
using PassLineFn = std::function<void(float* line, int length, std::ptrdiff_t stride, int count)>;

/**
 * @brief Computes one line of a Gather or Point pass: a row of one plane (line = plane x height
 * + row) for a per-plane pass, a row of every plane otherwise. For a pass over columns, a column
 * instead: line = plane x width + column, or the column of every plane.
 **/
using PassRowFn = std::function<void(int line)>;

/**
 * @brief One pass of a pass list.
 *
 * haloX and haloY are how far, in pixels, the pass reads beyond what it writes, and growX and
 * growY how far it spreads the source's region of definition; both add up over the list. A pass
 * with no work only contributes them.
 *
 * The executor calls lineWorker (LineX, LineY) or rowWorker (Gather, Point) once per chunk of
 * lines a thread takes, so the function it returns may own scratch memory it reuses across the
 * chunk's lines; a chunk is only ever run by one thread.
 **/
struct Pass {
    PassKind kind = PassKind::Point;
    int slot = 0;
    int haloX = 0;
    int haloY = 0;
    int growX = 0;
    int growY = 0;
    // Samples read per output sample, which weighs the split of the lines between threads.
    std::size_t tapsPerSample = 1;
    // For LineY, the number of adjacent columns one call filters, so that it reads the plane row
    // by row; 1 filters each column alone.
    int columnBlock = 1;
    bool perPlane = true;
    // For Gather and Point, whether the lines are columns rather than rows, for a pass that runs
    // down the columns, such as the column sums of a summed-area table.
    bool columns = false;
    std::function<PassLineFn()> lineWorker;
    std::function<PassRowFn(const PassScratch&)> rowWorker;

    bool hasWork() const WARN_UNUSED_RETURN
    {
        return lineWorker || rowWorker;
    }

    static Pass lineX(int halo, int grow, std::function<PassLineFn()> worker) WARN_UNUSED_RETURN;
    static Pass lineY(int halo, int grow, std::function<PassLineFn()> worker) WARN_UNUSED_RETURN;
    static Pass gather(int haloX, int haloY, bool perPlane, std::function<PassRowFn(const PassScratch&)> worker) WARN_UNUSED_RETURN;
    static Pass point(bool perPlane, std::function<PassRowFn(const PassScratch&)> worker) WARN_UNUSED_RETURN;
};

/**
 * @brief Everything a pass list's GPU recorder reads and writes. source holds the source over
 * at least sourceValid, outside which it reads by edgeMode, divided by the divisor when the Premult
 * stage has one. The recorder writes filtered over output, the passes running over domain: output
 * grown by the halo and clipped as runPassesCpu() clips its scratch. rod is this effect's region of definition. Dispatches the
 * recorder makes in sequence must be separated by compute barriers; the executor orders its own.
 * inputs holds the effect's other inputs by input number, each cropped to that input's region of
 * definition, outside which it reads zero; an input that is disconnected, not read on the GPU or
 * empty there, and the source's own entry, are views without a buffer.
 *
 * For a list with opMask, maskApplied is whether the mask is connected and enabled; mask is then
 * its view, maskComponent the component of it that holds the mask's channel, and the mask reads
 * past mask.bounds by maskEdgeMode, 0 everywhere when mask has no buffer or maskComponent is -1.
 * Without an applied mask, the mask reads 1 everywhere.
 **/
struct PassGpuIO {
    gpu::GpuRecordContext& context;
    // The plane rendered, nComps components; filtered is in it.
    ImageLayerDesc plane;
    GpuImageView source;
    // The source's components: nComps, unless opPassesSourceLayer() reads it in another layer than
    // plane, in which case nothing after the recorder touches filtered, which is the output.
    int sourceNComps = 0;
    RectI sourceValid;
    // How the source reads outside sourceValid: PassList::edgeMode.
    EdgeMode edgeMode = EdgeMode::Black;
    GpuImageView filtered;
    RectI output;
    RectI domain;
    RectI rod;
    int haloX = 0;
    int haloY = 0;
    int nComps = 0;
    // The processed channels, in the bit space of pixelKernelChannelBit(); the finish restores the
    // others from the source, but a recorder that combines channels must leave them out.
    std::bitset<4> channels;
    std::vector<GpuImageView> inputs;
    // The layers getGpuExtraInputLayers() adds, each cropped to its input's region of definition.
    std::vector<GpuLayerInput> layerInputs;
    bool maskApplied = false;
    GpuImageView mask;
    int maskComponent = -1;
    EdgeMode maskEdgeMode = EdgeMode::Black;
    // GpuRenderArgs::continuationState, for an effect whose GPU path renders after its render continuation.
    std::shared_ptr<const void> continuationState;
    // True once the render is aborted, for a recorder doing long host work before its dispatches; only asked on the
    // recording thread. Empty where nothing aborts the recording.
    std::function<bool()> aborted;

    explicit PassGpuIO(gpu::GpuRecordContext& ctx)
        : context(ctx)
    {
    }
};

using PassGpuRecorder = std::function<StatusEnum(const PassGpuIO&)>;

/**
 * @brief What a Passes op computes for one render: passes in order over scratchSlots scratch
 * buffers, the result read from resultSlot. edgeMode is how slot 0 reads the source outside its
 * image. gpu records the whole list on the GPU; without it, or for a query gpuAccepts refuses,
 * the op stays on the CPU.
 *
 * opMask is for an op that applies its mask itself, inside the passes, rather than the MaskMix
 * stage blending its output with the source: the executors hand the mask over in PassScratch::mask
 * and PassGpuIO::mask, over the source's region of interest. The op's pipeline must not have the
 * MaskMix stage.
 **/
struct PassList {
    std::vector<Pass> passes;
    EdgeMode edgeMode = EdgeMode::Black;
    int scratchSlots = 1;
    int resultSlot = 0;
    bool opMask = false;
    // For a list whose windows shrink at this effect's region of definition rather than read past
    // it: the scratch is then clipped to that region, and edgeMode never reaches the passes.
    bool clipToRegion = false;
    // Under Stretch, how far past the source along each axis the scratch must reach for passes
    // that read past the scratch by repeating its edge to give what they would over the source
    // extended indefinitely; negative for a list that must hold its whole halo instead.
    //
    // Outside the source a stretched image repeats its edge row or column, so a pass that reads
    // the same way at every position gives, outside the source grown by its reach along an axis,
    // a result that repeats along that axis too: holding the source and the window is enough, and
    // a halo far larger than the image costs no memory. A reach is needed only where a pass reads
    // what an earlier pass computed past the source, as an iterated box does along its line; a
    // pass that reads in a frame other than the scratch's axes reads that frame's edge instead.
    int stretchReachX = -1;
    int stretchReachY = -1;
    // Under Stretch with a reach, the region of definition of an input other than the source that
    // the passes read per pixel, such as a Map, in this effect's pixels: what they compute varies
    // there as it does over the source, and up to one pixel past it, where an input read under
    // Black turns to black.
    RectI stretchVaries = RectI(0, 0, 0, 0);
    // Under Stretch with a reach, whether the passes include recursive filters, whose results near
    // the end of a line depend on where it ends: the scratch then covers the region of definition
    // whatever the window, so that a tile's line ends are the whole image's.
    bool stretchLinesEndAtRegion = false;
    PassGpuRecorder gpu;
    // When set, gpu records the list only for the queries it accepts, as a frame within the
    // device's scratch.
    std::function<bool(const GpuQuery&)> gpuAccepts;
    // The device bytes gpu allocates for itself to produce output over domain, the source window the list reads for
    // it, on a device whose scratch buffers hold at most maxScratchBytes: see
    // NativeEffectBase::getGpuScratchEstimate(). None when unset.
    std::function<std::uint64_t(const RectI& output, const RectI& domain, std::uint64_t maxScratchBytes)> gpuScratchBytes;

    bool empty() const WARN_UNUSED_RETURN
    {
        return passes.empty();
    }
};

/**
 * @brief What a Passes op's passes() is built for: the scale the render runs at, the pixel
 * aspect ratio of the op's source, which turns a horizontal size in canonical units into pixels,
 * and the edge mode the op reads its source under (StagedImageEffect::resolvedEdgeMode()), which
 * also fixes the line ends of its separable filters.
 **/
struct PassContext {
    RenderScale scale;
    double pixelAspectRatio = 1.;
    EdgeMode edgeMode = EdgeMode::Stretch;
};

/**
 * @brief How far a pass list reads beyond its output (halo) and spreads the source's region of
 * definition (grow), the sums over its passes.
 **/
struct PassExtent {
    int haloX = 0;
    int haloY = 0;
    int growX = 0;
    int growY = 0;
};

PassExtent passListExtent(const PassList& list) WARN_UNUSED_RETURN;

/**
 * @brief The pixels list reads to produce rect: rect grown by the halo.
 **/
RectI passListSourceRoI(const RectI& rect, const PassList& list) WARN_UNUSED_RETURN;

/**
 * @brief The region of definition list gives a source whose region is srcRoD: srcRoD grown by
 * the grow sums, unchanged when it is empty.
 **/
RectI passListRoD(const RectI& srcRoD, const PassList& list) WARN_UNUSED_RETURN;

bool isRunnablePassList(const PassList& list) WARN_UNUSED_RETURN;

/**
 * @brief The scratch sets live at once, counted by ScratchSetHolder. A set is counted from its
 * holder's construction until its buffers are back in the pool or freed.
 **/
struct ScratchSetRegistry {
    std::mutex mutex;
    int active = 0;
    /// Run between deciding a set's fate and releasing it, so that a test can start another
    /// holder in that window.
    std::function<void()> beforeRelease;

    static ScratchSetRegistry& global();
};

/**
 * @brief Marks one runPassesCpu() call's scratch as live for its lifetime, and releases it when
 * it ends. When it ends while another call's scratch is still live, as when two frames render at
 * once, the scratch goes back to the OS instead of the pool, so that overlapping renders do not
 * leave two sets resident. A lone call pools its scratch for the next render; no holder can
 * register until that is done, so the next one finds the pooled set rather than allocating
 * another. Declare it after the storages it covers.
 **/
class ScratchSetHolder {
public:
    ScratchSetHolder(HostScratchFloats& source,
                     std::vector<HostScratchFloats>& extra,
                     ScratchSetRegistry& registry);
    ~ScratchSetHolder();

    ScratchSetHolder(const ScratchSetHolder&) = delete;
    ScratchSetHolder& operator=(const ScratchSetHolder&) = delete;

private:
    HostScratchFloats& _source;
    std::vector<HostScratchFloats>& _extra;
    ScratchSetRegistry& _registry;
};

/**
 * @brief Renders args through plan with list on the CPU.
 *
 * The images are fetched and locked as runStagesCpu() does. The window, empty with a mix of 0,
 * grown by the halo and clipped by the edge mode (clipToRegion, Black's one-pixel border past
 * the region and the source's region, or under Stretch the source grown by the list's stretch
 * reach), is the scratch rect: slot 0 is
 * filled with the source there (fillBuffer()), the passes run in order, each over whole lines
 * split between threads, and the window is written from resultSlot (writeWindow()). Fails on a
 * list isRunnablePassList() refuses.
 **/
StatusEnum runPassesCpu(EffectInstance& effect,
                        const StagePlan& plan,
                        const EffectInstance::RenderActionArgs& args,
                        const PassList& list) WARN_UNUSED_RETURN;

/**
 * @brief The scratch rect runPassesCpu() runs list over for window, for an op that sizes its own
 * per-pixel state to it. False when effect's region of definition is unavailable.
 **/
bool passScratchRect(EffectInstance& effect,
                     const StagePlan& plan,
                     const PassList& list,
                     const RectI& window,
                     double time,
                     const RenderScale& scale,
                     ViewIdx view,
                     RectI* rect) WARN_UNUSED_RETURN;

/**
 * @brief The region of definition of effect's input inputNb in pixels at scale, by that input's
 * pixel aspect ratio; empty when it is disconnected or has none.
 **/
RectI passInputRoDPixels(EffectInstance& effect,
                         int inputNb,
                         double time,
                         const RenderScale& scale,
                         ViewIdx view) WARN_UNUSED_RETURN;

/**
 * @brief Runs the passes of list in order over scratch, each over whole lines split between
 * threads, as runPassesCpu() runs them after filling slot 0: for an op that runs another node's
 * passes on a buffer of its own. The caller sizes every slot and fills slot 0; the list must be
 * runnable (isRunnablePassList()). Stops between passes once cancel is set.
 **/
void runPassListOnScratch(const PassList& list,
                          const PassScratch& scratch,
                          int nThreads,
                          RenderCancellation& cancel);

/**
 * @brief Whether recordPassesGpu() can run list for query through plan, reading the source in
 * sourceLayer: canRunStagesGpu(), at most 4 channels, a runnable list and, unless it is empty, a
 * GPU recorder. A sourceLayer other than query.plane needs a non-empty list and 1 to 4 components.
 **/
bool canRecordPassesGpu(const StagePlan& plan,
                        const GpuQuery& query,
                        const PassList& list,
                        const ImageLayerDesc& sourceLayer) WARN_UNUSED_RETURN;

/**
 * @brief Records list over args.outputRect of args.output through plan, as runPassesCpu()
 * renders it. The source is divided into a scratch buffer over the domain only when the Premult
 * stage resolves a divisor; the list's recorder writes the filtered window into a scratch buffer,
 * or straight into the output when no stage changes it, and recordStagesGpuFinish() multiplies
 * back, masks and mixes. An empty list, or a mix of 0, finishes from the divided source over the
 * window.
 *
 * With the source read in sourceLayer, another layer than the plane rendered, the recorder writes
 * args.output itself and none of that applies: no division, no finish and no mix.
 **/
StatusEnum recordPassesGpu(EffectInstance& effect,
                           const StagePlan& plan,
                           const GpuRenderArgs& args,
                           const PassList& list,
                           const ImageLayerDesc& sourceLayer) WARN_UNUSED_RETURN;

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Image_PassExecutor_h
