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
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

#include <QtCore/QCoreApplication>

#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

namespace {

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

// Grows the active tiles by @p reach voxels along each axis, one axis at a time, so the tiles a
// blur can carry values into exist before it runs.
void
dilateTiles(SparseTileField& field,
            const std::array<int, 3>& reach)
{
    std::vector<SparseTileCoord> coords = field.topology().coords();
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const std::int64_t tiles = (static_cast<std::int64_t>(reach[axis]) + kSparseTileDim - 1) / kSparseTileDim;
        if (tiles == 0) {
            continue;
        }
        std::vector<SparseTileCoord> grown;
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
    field.addTiles(coords);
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

// Blends the filtered @p data back towards @p before by the mask sampled at each voxel's centre;
// field index space is the grid's, so @p transform places the voxels.
void
applyMask(const SparseTileField& field,
          float* data,
          const std::vector<float>& before,
          int stride,
          const openvdb::FloatGrid& mask,
          const openvdb::math::Transform& transform,
          const VolumeFilterParams& params)
{
    const std::size_t width = static_cast<std::size_t>(stride);
    field.forEachTile([&](std::int32_t slot) {
        openvdb::FloatGrid::ConstAccessor accessor = mask.getConstAccessor();
        const SparseTileCoord tile = field.topology().coordOf(slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const openvdb::Vec3d index(double(tile.x) * kSparseTileDim + x, double(tile.y) * kSparseTileDim + y,
                                               double(tile.z) * kSparseTileDim + z);
                    const openvdb::Vec3d world = transform.indexToWorld(index);
                    float m = 0.f;
                    openvdb::tools::BoxSampler::sample(accessor, mask.transform().worldToIndex(world), m);
                    const float a = maskWeight(m, params);
                    const std::size_t at = (static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z))) * width;
                    for (std::size_t c = 0; c < width; ++c) {
                        data[at + c] = before[at + c] + a * (data[at + c] - before[at + c]);
                    }
                }
            }
        }
    });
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

// The filter reads only active values, so an inactive voxel holding something other than the
// background counts as background, as an inactive tile already does.
template <typename GridT>
GeoVDBGridBaseConstPtr
activeValuesOnly(const GeoVDBGridBaseConstPtr& base)
{
    using LeafT = typename GridT::TreeType::LeafNodeType;
    const typename GridT::ConstPtr grid = openvdb::gridConstPtrCast<GridT>(base);
    const typename GridT::Ptr out = grid->deepCopy();
    out->tree().voxelizeActiveTiles(true);
    const typename GridT::ValueType background = out->background();
    for (auto leaf = out->tree().beginLeaf(); leaf; ++leaf) {
        for (openvdb::Index n = 0; n < LeafT::SIZE; ++n) {
            if (!leaf->isValueOn(n)) {
                leaf->setValueOnly(n, background);
            }
        }
    }

    return out;
}

// The export activates voxels by their values alone; this puts back the input's own active voxels
// and its inactive values, adding the voxels a blur (@p grow) carried values into.
template <typename GridT>
GeoVDBGridBaseConstPtr
withInputTopology(const GeoVDBGridBaseConstPtr& inputBase,
                  const GeoVDBGridBaseConstPtr& filteredBase,
                  bool grow)
{
    const typename GridT::ConstPtr input = openvdb::gridConstPtrCast<GridT>(inputBase);
    const typename GridT::ConstPtr filtered = openvdb::gridConstPtrCast<GridT>(filteredBase);
    const typename GridT::Ptr out = input->deepCopy();
    out->tree().voxelizeActiveTiles(true);
    if (grow) {
        out->tree().topologyUnion(filtered->tree());
    }
    const typename GridT::ConstAccessor accessor = filtered->getConstAccessor();
    for (auto v = out->tree().beginValueOn(); v; ++v) {
        v.setValue(accessor.getValue(v.getCoord()));
    }

    return out;
}

/** @brief The filtered copy of @p grid, null with @p error set when it cannot be made. */
GeoVDBGridBaseConstPtr
filterGrid(const GeoVDBGridBaseConstPtr& grid,
           const VolumeFilterParams& params,
           const VolumeSharpenParams* sharpen,
           const openvdb::FloatGrid* mask,
           std::string* error)
{
    const bool vector = grid->isType<openvdb::Vec3fGrid>() || grid->isType<openvdb::Vec3dGrid>();
    const bool wide = grid->isType<openvdb::DoubleGrid>() || grid->isType<openvdb::Vec3dGrid>();
    GeoVDBGridBaseConstPtr narrow = grid;
    if (wide) {
        narrow = geoVDBConvertValues(grid, eGeoVDBValueTypeSame, eGeoVDBPrecision32, error);
        if (!narrow) {
            return GeoVDBGridBaseConstPtr();
        }
    }

    // Filtering in the grid's own index space, on a lattice of unit voxels at the origin, copies
    // the grid leaf to leaf whatever its transform; the transform is put back on the result.
    const GeoVDBGridBaseConstPtr indexed = narrow->copyGridReplacingTransform(openvdb::math::Transform::createLinearTransform(1.));
    SparseTileField field(1., SparseTileVec3d { 0., 0., 0. });
    int index = 0;
    int stride = 1;
    bool imported = false;
    if (vector) {
        const openvdb::Vec3f bg = openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(indexed)->background();
        index = field.addVectorField("value", SparseTileVec3f { bg.x(), bg.y(), bg.z() });
        stride = 3;
        imported = sparseTileImportVector(field, index, activeValuesOnly<openvdb::Vec3fGrid>(indexed), error);
    } else {
        index = field.addScalarField("value", openvdb::gridConstPtrCast<openvdb::FloatGrid>(indexed)->background());
        imported = sparseTileImportScalar(field, index, activeValuesOnly<openvdb::FloatGrid>(indexed), error);
    }
    if (!imported) {
        return GeoVDBGridBaseConstPtr();
    }

    const SparseTileBlurSettings blur = blurSettings(params, *grid);
    if (!sharpen) {
        dilateTiles(field, sparseTileFilterReach(blur));
    }
    float* data = vector ? field.vectorData(index) : field.scalarData(index);
    const std::size_t count = field.tileCount() * kSparseTileVoxels * static_cast<std::size_t>(stride);
    std::vector<float> before;
    if (mask) {
        before.assign(data, data + count);
    }
    const SparseTileVec3f background = vector ? field.vectorBackground(index) : SparseTileVec3f { field.scalarBackground(index), 0.f, 0.f };
    if (sharpen) {
        SparseTileSharpenSettings s;
        s.blur = blur;
        s.amount = sharpen->amount;
        s.threshold = sharpen->threshold;
        sparseTileSharpen(field, false, data, stride, background.data(), s);
    } else {
        sparseTileBlur(field, false, data, stride, background.data(), blur);
    }
    if (mask) {
        applyMask(field, data, before, stride, *mask, grid->transform(), params);
    }

    const GeoVDBGridBaseConstPtr exported = vector ? sparseTileExportVector(field, index) : sparseTileExportScalar(field, index, SparseTileVDBClass::eUnknown);
    GeoVDBGridBaseConstPtr out = vector ? withInputTopology<openvdb::Vec3fGrid>(indexed, exported, !sharpen)
                                        : withInputTopology<openvdb::FloatGrid>(indexed, exported, !sharpen);
    if (wide) {
        out = geoVDBConvertValues(out, eGeoVDBValueTypeSame, eGeoVDBPrecision64, error);
        if (!out) {
            return GeoVDBGridBaseConstPtr();
        }
    }
    // The copy shares its tree with the local @c out, so only its metadata and transform are mutable here.
    const openvdb::GridBase::Ptr placed = std::const_pointer_cast<openvdb::GridBase>(out->copyGridReplacingTransform(grid->transform().copy()));
    placed->insertMeta(*grid);
    placed->setName(grid->getName());

    return placed;
}

} // anonymous namespace

bool
volumeFilterApply(GeoDetailBuilder& builder,
                  const VolumeFilterParams& params,
                  const VolumeSharpenParams* sharpen,
                  const GeoDetail* maskDetail,
                  VDBNotes* notes,
                  std::string* error)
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
    // Rebuilding a grid is not free of change: double grids round through float, so settings that
    // filter nothing leave every grid untouched.
    if ((params.radius == 0.) || (params.iterations == 0) || (sharpen && (sharpen->amount == 0.))) {
        return true;
    }
    openvdb::FloatGrid::ConstPtr mask;
    if (params.useAlphaMask) {
        mask = resolveMask(params, maskDetail, *notes);
    }

    for (const VDBSelected& s : vdbSelect(builder.detail(), params.group)) {
        const bool supported = s.grid->isType<openvdb::FloatGrid>() || s.grid->isType<openvdb::DoubleGrid>()
            || s.grid->isType<openvdb::Vec3fGrid>() || s.grid->isType<openvdb::Vec3dGrid>();
        if (!supported) {
            notes->skipped(params.group, s.name, s.name + " holds " + s.grid->valueType() + " values, not float or double numbers or "
                                                                                            "vectors, so it was left as it is.");
            continue;
        }
        if (s.grid->getGridClass() == openvdb::GRID_LEVEL_SET) {
            notes->skipped(params.group, s.name, s.name + std::string(" is an SDF, which ") + (sharpen ? "sharpening" : "blurring") + " would stop being a distance field, so it was left as it is. Use "
                                                                                                                                      "VDBSmoothSDF to smooth an SDF.");
            continue;
        }
        if (s.grid->activeVoxelCount() == 0) {
            continue;
        }
        GeoVDBGridBaseConstPtr filtered;
        try {
            filtered = filterGrid(s.grid, params, sharpen, mask.get(), error);
        } catch (const std::invalid_argument& e) {
            return vdbFail(error, s.name + ": " + e.what());
        }
        if (!filtered) {
            if (error) {
                *error = s.name + ": " + *error;
            }

            return false;
        }
        geoReplaceVDBGrid(builder, s.primitive, filtered);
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
