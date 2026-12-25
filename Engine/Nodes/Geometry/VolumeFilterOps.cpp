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

#include "VolumeFilterOps.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <QtCore/QCoreApplication>

#include "Engine/Geo/GeoPage.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GpuWeight.h"
#include "Engine/KnobTypes.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/AppManager.h"
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

#ifdef NATRON_HAVE_GPU
constexpr std::chrono::milliseconds kGpuInitPoll(20);
constexpr std::chrono::milliseconds kGpuInitWait(10000);
constexpr std::uint64_t kGpuSubmitTimeoutNs = 30'000'000'000ull;
#endif

bool
filterableType(const openvdb::GridBase& grid)
{
    return grid.isType<openvdb::FloatGrid>() || grid.isType<openvdb::DoubleGrid>() || grid.isType<openvdb::Vec3fGrid>()
        || grid.isType<openvdb::Vec3dGrid>();
}

openvdb::FloatGrid::ConstPtr
resolveMask(const VolumeFilterParams& params,
            const GeoDetail* maskDetail,
            VDBNotes& notes)
{
    const GeoVDBGridBaseConstPtr found = maskDetail ? geoFindVDB(*maskDetail, params.alphaMask) : GeoVDBGridBaseConstPtr();
    const bool scalar = found
        && (found->isType<openvdb::FloatGrid>() || found->isType<openvdb::DoubleGrid>() || found->isType<openvdb::Int32Grid>()
            || found->isType<openvdb::Int64Grid>() || found->isType<openvdb::BoolGrid>());
    openvdb::FloatGrid::ConstPtr mask;
    if (scalar) {
        std::string why;
        const GeoVDBGridBaseConstPtr asFloat = found->isType<openvdb::FloatGrid>() ? found : geoVDBConvertValues(found, eGeoVDBValueTypeFloat, eGeoVDBPrecision32, &why);
        mask = asFloat ? openvdb::gridConstPtrCast<openvdb::FloatGrid>(asFloat) : openvdb::FloatGrid::ConstPtr();
    }
    if (found && !scalar) {
        notes.warn("The Alpha Mask VDB " + geoVDBGridName(*found) + " holds " + found->valueType()
                   + " values, not one number per voxel, so the grids were filtered everywhere.");
    } else if (!mask) {
        notes.warn("No VDB on the Mask input that Alpha Mask matches holds numbers, so the grids were filtered "
                   "everywhere.");
    }

    return mask;
}

// Grows @p coords by @p reach voxels along each axis, one axis at a time, so the tiles a blur can
// carry values into exist before it runs.
std::vector<SparseTileCoord>
dilateTiles(std::vector<SparseTileCoord> coords,
            const std::array<int, 3>& reach)
{
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const std::int64_t tiles = (static_cast<std::int64_t>(reach[axis]) + kSparseTileDim - 1) / kSparseTileDim;
        if (tiles == 0) {
            continue;
        }
        std::vector<SparseTileCoord> grown;
        grown.reserve(coords.size() * static_cast<std::size_t>(2 * tiles + 1));
        for (const SparseTileCoord& c : coords) {
            const std::int64_t centre = (axis == 0) ? c.x : ((axis == 1) ? c.y : c.z);
            const std::int64_t lo = std::max<std::int64_t>(centre - tiles, kSparseTileCoordMin);
            const std::int64_t hi = std::min<std::int64_t>(centre + tiles, kSparseTileCoordMax);
            for (std::int64_t t = lo; t <= hi; ++t) {
                SparseTileCoord n = c;
                const std::int32_t v = static_cast<std::int32_t>(t);
                if (axis == 0) {
                    n.x = v;
                } else if (axis == 1) {
                    n.y = v;
                } else {
                    n.z = v;
                }
                grown.push_back(n);
            }
        }
        std::sort(grown.begin(), grown.end());
        grown.erase(std::unique(grown.begin(), grown.end()), grown.end());
        coords.swap(grown);
    }

    return coords;
}

float
maskWeight(float value,
           const VolumeFilterParams& params)
{
    double t = (double(value) - params.minMaskCutoff) / (params.maxMaskCutoff - params.minMaskCutoff);
    t = std::min(1., std::max(0., t));
    t = t * t * (3. - 2. * t);

    return float(params.invertAlphaMask ? 1. - t : t);
}

SparseTileBlurSettings
blurSettings(const VolumeFilterParams& params,
             const openvdb::GridBase& grid)
{
    SparseTileBlurSettings s;
    s.kernel = params.kernel;
    s.iterations = params.iterations;
    const openvdb::Vec3d voxel = grid.voxelSize();
    for (std::size_t a = 0; a < 3; ++a) {
        s.radius[a] = (params.radiusUnits == eVolumeFilterRadiusUnitsWorld) ? params.radius / voxel[static_cast<int>(a)] : params.radius;
    }

    return s;
}

template <typename T>
struct ValueTraits;

template <>
struct ValueTraits<float> {
    static constexpr int kWidth = 1;
    static void toFloats(float v, float* out) { sparseTileValueToFloats(v, out); }
    static float fromFloats(const float* v) { return v[0]; }
};

template <>
struct ValueTraits<double> {
    static constexpr int kWidth = 1;
    static void toFloats(double v, float* out) { sparseTileValueToFloats(v, out); }
    static double fromFloats(const float* v) { return double(v[0]); }
};

template <>
struct ValueTraits<openvdb::Vec3f> {
    static constexpr int kWidth = 3;
    static void toFloats(const openvdb::Vec3f& v, float* out) { sparseTileValueToFloats(v, out); }
    static openvdb::Vec3f fromFloats(const float* v) { return openvdb::Vec3f(v[0], v[1], v[2]); }
};

template <>
struct ValueTraits<openvdb::Vec3d> {
    static constexpr int kWidth = 3;
    static void toFloats(const openvdb::Vec3d& v, float* out) { sparseTileValueToFloats(v, out); }
    static openvdb::Vec3d fromFloats(const float* v) { return openvdb::Vec3d(double(v[0]), double(v[1]), double(v[2])); }
};

bool
differsFrom(const float* value,
            const float* background,
            int width)
{
    for (int c = 0; c < width; ++c) {
        if (value[c] != background[c]) {
            return true;
        }
    }

    return false;
}

enum class FilterOutcome {
    eFiltered,
    eAborted,
    eFailed,
};

/** @brief Why a grid meant for the GPU was filtered on the CPU. */
struct GpuFallback {
    std::string reason;
    bool outOfMemory = false;
};

#ifdef NATRON_HAVE_GPU
enum class GpuOutcome {
    eFiltered,
    eAborted,
    // The host field is as it was before the call.
    eFailed,
    // A failed download may have overwritten part of the host field.
    eFailedHostWritten,
};

/**
 * @brief Filters field @p index of @p field, @p width floats per voxel, on the GPU and copies the
 * result back. Every device buffer is released before it returns.
 **/
GpuOutcome
filterOnGpu(gpu::GpuRuntime& runtime,
            SparseTileField& field,
            int index,
            int width,
            const float* background,
            const SparseTileBlurSettings& blur,
            const SparseTileSharpenSettings* sharpen,
            const SparseTileAbortCheck& aborted,
            GpuFallback* fallback)
{
    SparseTileFieldGpu device;
    const auto failed = [&](const gpu::GpuStatus& status, GpuOutcome outcome) -> GpuOutcome {
        device.release();
        if (status.aborted || (aborted && aborted())) {
            return GpuOutcome::eAborted;
        }
        fallback->outOfMemory = SparseTileFieldGpu::isOutOfDeviceMemory(status);
        fallback->reason = status.message;

        return outcome;
    };
    gpu::GpuStatus status = device.upload(runtime, field);
    if (!status) {
        return failed(status, GpuOutcome::eFailed);
    }
    {
        std::unique_ptr<gpu::GpuRecordContext> context;
        status = runtime.newRecordContext(context);
        if (status) {
            context->setAbortCheck(aborted);
            const gpu::GpuBuffer& data = (width == 3) ? device.vectorData(index) : device.scalarData(index);
            status = sharpen ? sparseTileSharpenGpu(*context, device, false, data, width, background, *sharpen)
                             : sparseTileBlurGpu(*context, device, false, data, width, background, blur);
        }
        if (status) {
            status = runtime.note(context->submitAndWait(kGpuSubmitTimeoutNs, aborted));
        }
    }
    if (!status) {
        return failed(status, GpuOutcome::eFailed);
    }
    status = device.download(runtime, field);
    if (!status) {
        return failed(status, GpuOutcome::eFailedHostWritten);
    }
    device.release();

    return GpuOutcome::eFiltered;
}
#endif // NATRON_HAVE_GPU

/**
 * @brief Filters @p base into @p out, a copy of it under the same name with its metadata, class
 * and transform. The grid is read straight into a field of its own index space and the result
 * written into the copy, so beside the grid only the field and the copy are ever held.
 **/
template <typename GridT>
FilterOutcome
filterGrid(const GeoVDBGridBaseConstPtr& base,
           const VolumeFilterParams& params,
           const VolumeSharpenParams* sharpen,
           const openvdb::FloatGrid* mask,
           const SparseTileAbortCheck& aborted,
           gpu::GpuRuntime* runtime,
           GpuFallback* fallback,
           GeoVDBGridBaseConstPtr* out,
           std::string* error)
{
    using ValueT = typename GridT::ValueType;
    using LeafT = typename GridT::TreeType::LeafNodeType;
    using Traits = ValueTraits<ValueT>;
    constexpr int kWidth = Traits::kWidth;
    const std::size_t width = static_cast<std::size_t>(kWidth);
    const typename GridT::ConstPtr grid = openvdb::gridConstPtrCast<GridT>(base);

    float background[3] = { 0.f, 0.f, 0.f };
    Traits::toFloats(grid->background(), background);
    SparseTileField field(1., SparseTileVec3d { 0., 0., 0. }, 1., SparseTileField::Lattices::eScalarOnly);
    const int index = (kWidth == 3) ? field.addVectorField("value", SparseTileVec3f { background[0], background[1], background[2] })
                                    : field.addScalarField("value", background[0]);
    const SparseTileBlurSettings blur = blurSettings(params, *grid);
    {
        std::vector<SparseTileCoord> tiles;
        if (!sparseTileActiveIndexTiles(base, tiles, error)) {
            return FilterOutcome::eFailed;
        }
        if (!sharpen) {
            tiles = dilateTiles(std::move(tiles), sparseTileFilterReach(blur));
        }
        field.setActiveTiles(tiles);
    }
    if (!sparseTileImportActiveIndexValues(field, index, base, error)) {
        return FilterOutcome::eFailed;
    }

    float* data = (kWidth == 3) ? field.vectorData(index) : field.scalarData(index);
    SparseTileSharpenSettings sharpenSettings;
    if (sharpen) {
        sharpenSettings.blur = blur;
        sharpenSettings.amount = sharpen->amount;
        sharpenSettings.threshold = sharpen->threshold;
    }
    bool finished = false;
    bool onGpu = false;
#ifdef NATRON_HAVE_GPU
    if (runtime && runtime->isLost()) {
        fallback->reason = "the GPU device was lost";
    } else if (runtime) {
        const GpuOutcome outcome = filterOnGpu(*runtime, field, index, kWidth, background, blur, sharpen ? &sharpenSettings : nullptr, aborted, fallback);
        if (outcome == GpuOutcome::eAborted) {
            return FilterOutcome::eAborted;
        }
        onGpu = (outcome == GpuOutcome::eFiltered);
        finished = onGpu;
        if (outcome == GpuOutcome::eFailedHostWritten) {
            const std::size_t floats = field.tileCount() * kSparseTileVoxels * width;
            for (std::size_t at = 0; at < floats; ++at) {
                data[at] = background[at % width];
            }
            if (!sparseTileImportActiveIndexValues(field, index, base, error)) {
                return FilterOutcome::eFailed;
            }
        }
    }
#else
    (void)runtime;
    (void)fallback;
#endif
    if (!onGpu) {
        finished = sharpen ? sparseTileSharpen(field, false, data, kWidth, background, sharpenSettings, aborted)
                           : sparseTileBlur(field, false, data, kWidth, background, blur, aborted);
    }
    if (!finished || (aborted && aborted())) {
        return FilterOutcome::eAborted;
    }

    const typename GridT::Ptr result = grid->deepCopy();
    if (aborted && aborted()) {
        return FilterOutcome::eAborted;
    }
    result->tree().voxelizeActiveTiles(true);
    if (aborted && aborted()) {
        return FilterOutcome::eAborted;
    }
    const bool grow = !sharpen;
    const SparseTileTopology& topology = field.topology();
    std::vector<LeafT*> leafOfSlot(field.tileCount(), nullptr);
    for (auto leaf = result->tree().beginLeaf(); leaf; ++leaf) {
        const openvdb::Coord o = leaf->origin();
        const std::int32_t slot = topology.slotOf(sparseTileOfVoxel(o.x(), o.y(), o.z()));
        if (slot >= 0) {
            leafOfSlot[static_cast<std::size_t>(slot)] = &*leaf;
        }
    }

    // A voxel ends as the input blended towards the filtered value by the mask sampled at its centre;
    // an inactive voxel's input is the background. Tiles the copy has no leaf for keep their result
    // in the field until a leaf is made for them.
    std::vector<char> needsLeaf(field.tileCount(), 0);
    const openvdb::math::Transform& transform = grid->transform();
    SparseTileAbortPoll poll(aborted);
    field.forEachTile([&](std::int32_t slot) {
        if (poll.stopped()) {
            return;
        }
        const std::size_t at = static_cast<std::size_t>(slot);
        LeafT* leaf = leafOfSlot[at];
        float* tile = data + at * kSparseTileVoxels * width;
        std::unique_ptr<openvdb::FloatGrid::ConstAccessor> maskAccessor;
        if (mask) {
            maskAccessor.reset(new openvdb::FloatGrid::ConstAccessor(mask->getConstAccessor()));
        }
        const SparseTileCoord c = topology.coordOf(slot);
        const openvdb::Coord origin(c.x << kSparseTileLog2, c.y << kSparseTileLog2, c.z << kSparseTileLog2);
        bool any = false;
        for (openvdb::Index n = 0; n < LeafT::SIZE; ++n) {
            float* value = tile + static_cast<std::size_t>(n) * width;
            const bool on = leaf && leaf->isValueOn(n);
            if (mask) {
                float before[3] = { background[0], background[1], background[2] };
                if (on) {
                    Traits::toFloats(leaf->getValue(n), before);
                }
                const openvdb::Coord ijk = origin + LeafT::offsetToLocalCoord(n);
                float m = 0.f;
                openvdb::tools::BoxSampler::sample(*maskAccessor, mask->transform().worldToIndex(transform.indexToWorld(ijk)), m);
                const float a = maskWeight(m, params);
                for (std::size_t k = 0; k < width; ++k) {
                    value[k] = before[k] + a * (value[k] - before[k]);
                }
            }
            if (on) {
                leaf->setValueOnly(n, Traits::fromFloats(value));
            } else if (grow && differsFrom(value, background, kWidth)) {
                if (leaf) {
                    leaf->setValueOn(n, Traits::fromFloats(value));
                } else {
                    any = true;
                }
            }
        }
        if (any) {
            needsLeaf[at] = 1;
        }
    });
    if (poll.stopped()) {
        return FilterOutcome::eAborted;
    }

    std::vector<std::int32_t> grown;
    for (std::size_t slot = 0; slot < needsLeaf.size(); ++slot) {
        if (needsLeaf[slot]) {
            const SparseTileCoord c = topology.coordOf(static_cast<std::int32_t>(slot));
            leafOfSlot[slot] = result->tree().touchLeaf(openvdb::Coord(c.x << kSparseTileLog2, c.y << kSparseTileLog2, c.z << kSparseTileLog2));
            grown.push_back(static_cast<std::int32_t>(slot));
        }
    }
    geoParallelFor(grown.size(), [&](std::size_t g) {
        if (poll.stopped()) {
            return;
        }
        const std::size_t at = static_cast<std::size_t>(grown[g]);
        LeafT* leaf = leafOfSlot[at];
        const float* tile = data + at * kSparseTileVoxels * width;
        for (openvdb::Index n = 0; n < LeafT::SIZE; ++n) {
            const float* value = tile + static_cast<std::size_t>(n) * width;
            if (differsFrom(value, background, kWidth)) {
                leaf->setValueOn(n, Traits::fromFloats(value));
            }
        } }, 2);
    if (poll.stopped()) {
        return FilterOutcome::eAborted;
    }

    *out = result;

    return FilterOutcome::eFiltered;
}

FilterOutcome
filterAnyGrid(const GeoVDBGridBaseConstPtr& grid,
              const VolumeFilterParams& params,
              const VolumeSharpenParams* sharpen,
              const openvdb::FloatGrid* mask,
              const SparseTileAbortCheck& aborted,
              gpu::GpuRuntime* runtime,
              GpuFallback* fallback,
              GeoVDBGridBaseConstPtr* out,
              std::string* error)
{
    if (grid->isType<openvdb::FloatGrid>()) {
        return filterGrid<openvdb::FloatGrid>(grid, params, sharpen, mask, aborted, runtime, fallback, out, error);
    }
    if (grid->isType<openvdb::DoubleGrid>()) {
        return filterGrid<openvdb::DoubleGrid>(grid, params, sharpen, mask, aborted, runtime, fallback, out, error);
    }
    if (grid->isType<openvdb::Vec3fGrid>()) {
        return filterGrid<openvdb::Vec3fGrid>(grid, params, sharpen, mask, aborted, runtime, fallback, out, error);
    }

    return filterGrid<openvdb::Vec3dGrid>(grid, params, sharpen, mask, aborted, runtime, fallback, out, error);
}

// Rebuilding a grid is not free of change: double grids round through float, so settings that
// filter nothing leave every grid untouched.
bool
filtersNothing(const VolumeFilterParams& params,
               const VolumeSharpenParams* sharpen)
{
    return (params.radius == 0.) || (params.iterations == 0) || (sharpen && (sharpen->amount == 0.));
}

} // anonymous namespace

bool
volumeFilterGridWantsGpu(VolumeFilterUseGpuEnum mode,
                         std::size_t activeVoxels)
{
    if (mode == eVolumeFilterUseGpuOff) {
        return false;
    }

    return (mode == eVolumeFilterUseGpuOn) || ((double)activeVoxels >= kGpuRegionMinPixels);
}

VolumeFilterGpu
volumeFilterChooseGpu(VolumeFilterUseGpuEnum mode,
                      const GeoDetail& detail,
                      const VolumeFilterParams& params,
                      const VolumeSharpenParams* sharpen,
                      const std::function<bool()>& aborted,
                      VDBNotes* notes)
{
    VolumeFilterGpu choice;
    if ((mode == eVolumeFilterUseGpuOff) || filtersNothing(params, sharpen)) {
        return choice;
    }
    bool wanted = false;
    for (const VDBSelected& s : vdbSelect(detail, params.group)) {
        if (filterableType(*s.grid) && (s.grid->getGridClass() != openvdb::GRID_LEVEL_SET)) {
            const openvdb::Index64 voxels = s.grid->activeVoxelCount();
            if ((voxels > 0) && volumeFilterGridWantsGpu(mode, static_cast<std::size_t>(voxels))) {
                wanted = true;
                break;
            }
        }
    }
    if (!wanted) {
        return choice;
    }
    std::string unavailable;
#ifdef NATRON_HAVE_GPU
    GpuContext* context = appPTR ? appPTR->getGpuContext() : nullptr;
    if (!context) {
        unavailable = "GPU compute is turned off in the preferences";
    } else {
        for (std::chrono::milliseconds waited(0); context->isInitializing() && (waited < kGpuInitWait); waited += kGpuInitPoll) {
            if (aborted && aborted()) {
                break;
            }
            (void)context->waitForInit(kGpuInitPoll);
        }
        if (!context->recoverIfLost() || !context->isAvailable()) {
            const std::string reason = context->unavailableReason();
            unavailable = !reason.empty() ? reason : std::string("no usable Vulkan device is available");
        } else {
            choice.hold = context->holdRuntime();
            choice.runtime = context->runtime();
            if (!choice.hold || !choice.runtime || choice.runtime->isLost()) {
                choice = VolumeFilterGpu();
                unavailable = "the Vulkan device was lost";
            }
        }
    }
#else
    (void)aborted;
    unavailable = "Natron was built without the Vulkan backend";
#endif
    if (!choice.runtime && (mode == eVolumeFilterUseGpuOn) && notes) {
        notes->warn("Use Gpu is On but " + unavailable + ", so the grids were filtered on the CPU.");
    }

    return choice;
}

bool
volumeFilterApply(GeoDetailBuilder& builder,
                  const VolumeFilterParams& params,
                  const VolumeSharpenParams* sharpen,
                  const GeoDetail* maskDetail,
                  VDBNotes* notes,
                  std::string* error,
                  const VolumeFilterExec& exec)
{
    VDBNotes scratch;
    if (!notes) {
        notes = &scratch;
    }
    try {
        SparseTileBlurSettings check;
        check.iterations = params.iterations;
        if (!std::isfinite(params.radius) || (params.radius < 0.)) {
            return vdbFail(error, "The radius must be finite and not negative.");
        }
        sparseTileValidateBlur(check);
        if (sharpen) {
            SparseTileSharpenSettings s;
            s.amount = sharpen->amount;
            s.threshold = sharpen->threshold;
            sparseTileValidateSharpen(s);
        }
    } catch (const std::invalid_argument& e) {
        return vdbFail(error, e.what());
    }
    if (params.useAlphaMask && !(params.minMaskCutoff < params.maxMaskCutoff)) {
        return vdbFail(error, "Min Mask Cutoff must be below Max Mask Cutoff.");
    }
    if (filtersNothing(params, sharpen)) {
        return true;
    }
    const SparseTileAbortCheck& aborted = exec.aborted;
    if (aborted && aborted()) {
        return vdbFail(error, "aborted");
    }
    openvdb::FloatGrid::ConstPtr mask;
    if (params.useAlphaMask) {
        mask = resolveMask(params, maskDetail, *notes);
    }

    std::vector<std::pair<GeoOffset, GeoVDBGridBaseConstPtr>> replacements;
    for (const VDBSelected& s : vdbSelect(builder.detail(), params.group)) {
        if (aborted && aborted()) {
            return vdbFail(error, "aborted");
        }
        if (!filterableType(*s.grid)) {
            notes->skipped(params.group, s.name, s.name + " holds " + s.grid->valueType() + " values, not float or double numbers or "
                                                                                            "vectors, so it was left as it is.");
            continue;
        }
        if (s.grid->getGridClass() == openvdb::GRID_LEVEL_SET) {
            notes->skipped(params.group, s.name, s.name + std::string(" is an SDF, which ") + (sharpen ? "sharpening" : "blurring") + " would stop being a distance field, so it was left as it is. Use "
                                                                                                                                      "VDBSmoothSDF to smooth an SDF.");
            continue;
        }
        const openvdb::Index64 activeVoxels = s.grid->activeVoxelCount();
        if (activeVoxels == 0) {
            continue;
        }
        gpu::GpuRuntime* runtime = volumeFilterGridWantsGpu(exec.useGpu, static_cast<std::size_t>(activeVoxels)) ? exec.runtime : nullptr;
        GeoVDBGridBaseConstPtr filtered;
        GpuFallback fallback;
        FilterOutcome outcome = FilterOutcome::eFailed;
        try {
            outcome = filterAnyGrid(s.grid, params, sharpen, mask.get(), aborted, runtime, &fallback, &filtered, error);
        } catch (const std::invalid_argument& e) {
            return vdbFail(error, s.name + ": " + e.what());
        }
        if (outcome == FilterOutcome::eAborted) {
            return vdbFail(error, "aborted");
        }
        if (outcome == FilterOutcome::eFailed) {
            if (error) {
                *error = s.name + ": " + *error;
            }

            return false;
        }
        if (fallback.outOfMemory) {
            notes->info.push_back(s.name + " did not fit in the GPU memory, so it was filtered on the CPU.");
        } else if (!fallback.reason.empty()) {
            notes->warn(s.name + " was filtered on the CPU because the GPU failed: " + fallback.reason);
        }
        replacements.emplace_back(s.primitive, filtered);
    }
    for (const auto& r : replacements) {
        geoReplaceVDBGrid(builder, r.first, r.second);
    }

    return true;
}

std::string
volumeFilterTr(const char* text)
{
    return QCoreApplication::translate("VolumeFilter", text).toStdString();
}

void
VolumeFilterKnobs::createFilter(KnobHolder* holder,
                                const KnobPagePtr& page,
                                const std::string& groupToolTip,
                                const std::string& radiusToolTip,
                                const std::string& iterationsToolTip)
{
    const VolumeFilterParams defaults;
    group = geoAddStringKnob(holder, page, volumeFilterTr("Group"), kVDBSdfParamGroup, groupToolTip, defaults.group);
    useAlphaMask = geoAddBoolKnob(holder, page, volumeFilterTr("Use Alpha Mask"), kVDBSdfParamUseAlphaMask,
                                  volumeFilterTr("Blend the result with the input by a VDB on the Mask input, read as 0 "
                                                 "to 1 between Min Mask Cutoff and Max Mask Cutoff."),
                                  defaults.useAlphaMask);
    alphaMask = geoAddStringKnob(holder, page, volumeFilterTr("Alpha Mask"), kVDBSdfParamAlphaMask,
                                 volumeFilterTr("The VDB of the Mask input, by name pattern, that masks the filter; the "
                                                "first that matches is used. It may have other voxels than the grids."),
                                 defaults.alphaMask);
    {
        std::vector<ChoiceOption> types;
        types.push_back(ChoiceOption("box", volumeFilterTr("Box"),
                                     volumeFilterTr("Every voxel within the radius counts the same.")));
        types.push_back(ChoiceOption("gaussian", volumeFilterTr("Gaussian"),
                                     volumeFilterTr("Voxels count less the further they are, a third of the radius "
                                                    "being one standard deviation.")));
        filterType = geoAddChoiceKnob(holder, page, volumeFilterTr("Filter Type"), kVolumeFilterParamFilterType,
                                      volumeFilterTr("How the voxels within the radius are weighted."), types,
                                      int(defaults.kernel));
    }
    {
        KnobDoublePtr knob = geoAddDoubleKnob(holder, page, volumeFilterTr("Radius"), kVolumeFilterParamRadius, radiusToolTip,
                                              defaults.radius, 0., 10.);
        knob->setAnimationEnabled(true);
        radius = knob;
    }
    {
        std::vector<ChoiceOption> units;
        units.push_back(ChoiceOption("voxels", volumeFilterTr("Voxels"),
                                     volumeFilterTr("The radius counts voxels along each axis of the grid.")));
        units.push_back(ChoiceOption("world", volumeFilterTr("World"),
                                     volumeFilterTr("The radius is a distance in world units, so grids with different "
                                                    "voxel sizes are filtered over the same extent.")));
        radiusUnits = geoAddChoiceKnob(holder, page, volumeFilterTr("Radius Units"), kVolumeFilterParamRadiusUnits,
                                       volumeFilterTr("Whether Radius is in voxels or in world units."), units,
                                       int(defaults.radiusUnits));
    }
    {
        KnobIntPtr knob = geoAddKnob<KnobInt>(holder, page, volumeFilterTr("Iterations"), kVolumeFilterParamIterations, iterationsToolTip);
        knob->setAnimationEnabled(true);
        knob->setDefaultValue(defaults.iterations);
        knob->setMinimum(0);
        knob->setDisplayMinimum(0);
        knob->setDisplayMaximum(10);
        iterations = knob;
    }
}

void
VolumeFilterKnobs::createMask(KnobHolder* holder,
                              const KnobPagePtr& page)
{
    const VolumeFilterParams defaults;
    invertAlphaMask = geoAddBoolKnob(holder, page, volumeFilterTr("Invert Alpha Mask"), kVDBSdfParamInvertAlphaMask,
                                     volumeFilterTr("Filter where the mask is low instead of where it is high."),
                                     defaults.invertAlphaMask);
    minMaskCutoff = geoAddDoubleKnob(holder, page, volumeFilterTr("Min Mask Cutoff"), kVDBSdfParamMinMaskCutoff,
                                     volumeFilterTr("Mask values at or below this keep the input's values."),
                                     defaults.minMaskCutoff, std::numeric_limits<double>::lowest(), 1.);
    minMaskCutoff.lock()->setDisplayMinimum(0.);
    maxMaskCutoff = geoAddDoubleKnob(holder, page, volumeFilterTr("Max Mask Cutoff"), kVDBSdfParamMaxMaskCutoff,
                                     volumeFilterTr("Mask values at or above this take the filtered values fully; "
                                                    "values between the cutoffs blend smoothly."),
                                     defaults.maxMaskCutoff, std::numeric_limits<double>::lowest(), 1.);
    maxMaskCutoff.lock()->setDisplayMinimum(0.);
}

void
VolumeFilterKnobs::createUseGpu(KnobHolder* holder,
                                const KnobPagePtr& page)
{
    std::vector<ChoiceOption> modes;
    modes.push_back(ChoiceOption("auto", volumeFilterTr("Auto"),
                                 volumeFilterTr("The GPU filters a grid when one is available and the grid has at least "
                                                "65536 active voxels.")));
    modes.push_back(ChoiceOption("on", volumeFilterTr("On"),
                                 volumeFilterTr("The GPU filters every grid. Without a usable GPU the CPU does, with a "
                                                "warning.")));
    modes.push_back(ChoiceOption("off", volumeFilterTr("Off"), volumeFilterTr("The CPU filters every grid.")));
    useGpu = geoAddChoiceKnob(holder, page, volumeFilterTr("Use Gpu"), kVolumeFilterParamUseGpu,
                              volumeFilterTr("Where the grids are filtered. A grid the GPU cannot hold or fails on is "
                                             "filtered on the CPU, with a note."),
                              modes, eVolumeFilterUseGpuAuto);
}

VolumeFilterUseGpuEnum
VolumeFilterKnobs::readUseGpu() const
{
    if (const KnobChoicePtr k = useGpu.lock()) {
        return (VolumeFilterUseGpuEnum)std::clamp(k->getValue(), 0, (int)eVolumeFilterUseGpuOff);
    }

    return eVolumeFilterUseGpuAuto;
}

void
VolumeFilterKnobs::updateVisibility() const
{
    const KnobBoolPtr masked = useAlphaMask.lock();
    const bool on = masked && masked->getValue();
    geoSetKnobVisible(alphaMask, on);
    geoSetKnobVisible(invertAlphaMask, on);
    geoSetKnobVisible(minMaskCutoff, on);
    geoSetKnobVisible(maxMaskCutoff, on);
}

bool
VolumeFilterKnobs::drivesVisibility(const KnobI* k) const
{
    const KnobBoolPtr masked = useAlphaMask.lock();

    return masked && (k == masked.get());
}

VolumeFilterParams
VolumeFilterKnobs::read(double time,
                        ViewSpec view) const
{
    VolumeFilterParams p;
    p.group = geoKnobValueAt<std::string>(group, p.group, time, view);
    p.useAlphaMask = geoKnobValueAt<bool>(useAlphaMask, p.useAlphaMask, time, view);
    p.alphaMask = geoKnobValueAt<std::string>(alphaMask, p.alphaMask, time, view);
    const int type = geoKnobValueAt<int>(filterType, int(p.kernel), time, view);
    if ((type >= int(SparseTileFilterKernel::eBox)) && (type <= int(SparseTileFilterKernel::eGaussian))) {
        p.kernel = SparseTileFilterKernel(type);
    }
    p.radius = geoKnobValueAt<double>(radius, p.radius, time, view);
    const int units = geoKnobValueAt<int>(radiusUnits, int(p.radiusUnits), time, view);
    if ((units >= eVolumeFilterRadiusUnitsVoxels) && (units <= eVolumeFilterRadiusUnitsWorld)) {
        p.radiusUnits = VolumeFilterRadiusUnitsEnum(units);
    }
    p.iterations = geoKnobValueAt<int>(iterations, p.iterations, time, view);
    p.invertAlphaMask = geoKnobValueAt<bool>(invertAlphaMask, p.invertAlphaMask, time, view);
    p.minMaskCutoff = geoKnobValueAt<double>(minMaskCutoff, p.minMaskCutoff, time, view);
    p.maxMaskCutoff = geoKnobValueAt<double>(maxMaskCutoff, p.maxMaskCutoff, time, view);

    return p;
}

NATRON_NAMESPACE_EXIT
