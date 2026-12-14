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

#include "PyroPost.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoOpenVDBTools.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef openvdb::FloatGrid FloatGrid;
typedef openvdb::Vec3SGrid Vec3Grid;
typedef openvdb::HalfGrid::ValueType Half;

// What thresholds and min/max compare: a scalar's signed value, a vector's length.
float
measure(float v)
{
    return v;
}

float
measure(const openvdb::Vec3s& v)
{
    return v.length();
}

float
rounded(float v)
{
    return float(Half(v));
}

openvdb::Vec3s
rounded(const openvdb::Vec3s& v)
{
    return openvdb::Vec3s(rounded(v[0]), rounded(v[1]), rounded(v[2]));
}

bool
stopped(const GeoVDBAbortFunc& aborted)
{
    return aborted && aborted();
}

bool
isProcessed(const openvdb::GridBase& grid)
{
    return grid.isType<FloatGrid>() || grid.isType<Vec3Grid>();
}

// Calls fn with the grid as a FloatGrid or a Vec3Grid; false for any other type.
template <typename Fn>
bool
withTyped(openvdb::GridBase& grid,
          const Fn& fn)
{
    if (FloatGrid* f = dynamic_cast<FloatGrid*>(&grid)) {
        fn(*f);

        return true;
    }
    if (Vec3Grid* v = dynamic_cast<Vec3Grid*>(&grid)) {
        fn(*v);

        return true;
    }

    return false;
}

openvdb::GridBase&
writable(PyroPostGrid& entry)
{
    if (!entry.owned) {
        entry.grid = entry.grid->deepCopyGrid();
        entry.owned = true;
    }

    return const_cast<openvdb::GridBase&>(*entry.grid);
}

PyroPostGrid*
findEntry(std::vector<PyroPostGrid>& grids,
          const std::string& name)
{
    if (name.empty()) {
        return nullptr;
    }
    for (PyroPostGrid& g : grids) {
        if (g.name == name) {
            return &g;
        }
    }

    return nullptr;
}

std::string
withoutComponentSuffix(const std::string& name)
{
    if (name.size() > 2 && name[name.size() - 2] == '.' && (name.back() == 'x' || name.back() == 'y' || name.back() == 'z')) {
        return name.substr(0, name.size() - 2);
    }

    return name;
}

// The grid in the index space of @p target, or null with a note when it cannot be moved there.
GeoVDBGridBaseConstPtr
inSpaceOf(const GeoVDBGridBaseConstPtr& grid,
          const openvdb::math::Transform& target,
          const std::string& name,
          std::vector<std::string>* notes)
{
    if (grid->transform() == target) {
        return grid;
    }
    std::string error;
    GeoVDBGridBaseConstPtr moved = geoResampleVDB(*grid, target, GeoVDBResampleParams(), &error);
    if (!moved) {
        notes->push_back("\"" + name + "\" could not be moved to another voxel size: " + error);
    }

    return moved;
}

template <typename GridT>
typename GridT::Ptr
voxelizedCopy(const GridT& grid)
{
    typename GridT::Ptr copy = grid.deepCopy();
    copy->tree().voxelizeActiveTiles(true);

    return copy;
}

// ---------------------------------------------------------------------------------------------
// Combine

bool
larger(float a,
       float b)
{
    return a > b;
}

bool
larger(const openvdb::Vec3s& a,
       const openvdb::Vec3s& b)
{
    return a.lengthSqr() > b.lengthSqr();
}

template <typename GridT>
void
mergeMax(GridT& into,
         const GridT& from)
{
    typename GridT::Accessor acc = into.getAccessor();
    typename GridT::Ptr voxels = voxelizedCopy(from);
    for (auto it = voxels->cbeginValueOn(); it; ++it) {
        const openvdb::Coord c = it.getCoord();
        typename GridT::ValueType current;
        if (!acc.probeValue(c, current) || larger(*it, current)) {
            acc.setValueOn(c, *it);
        }
    }
}

void
combineSameNames(std::vector<PyroPostGrid>* grids,
                 std::vector<std::string>* notes)
{
    for (std::size_t i = 0; i < grids->size(); ++i) {
        for (std::size_t j = i + 1; j < grids->size();) {
            PyroPostGrid& a = (*grids)[i];
            PyroPostGrid& b = (*grids)[j];
            if (a.name != b.name || !isProcessed(*a.grid)) {
                ++j;
                continue;
            }
            const GeoVDBGridBaseConstPtr other = inSpaceOf(b.grid, a.grid->transform(), b.name, notes);
            const bool sameType = (a.grid->type() == b.grid->type());
            if (!other || !sameType) {
                if (other) {
                    notes->push_back("\"" + a.name + "\": the volumes of this name differ in type, so they are not combined.");
                }
                ++j;
                continue;
            }
            openvdb::GridBase& target = writable(a);
            if (FloatGrid* f = dynamic_cast<FloatGrid*>(&target)) {
                mergeMax(*f, static_cast<const FloatGrid&>(*other));
            } else {
                mergeMax(static_cast<Vec3Grid&>(target), static_cast<const Vec3Grid&>(*other));
            }
            grids->erase(grids->begin() + std::ptrdiff_t(j));
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Vector components

void
mergeVectors(std::vector<PyroPostGrid>* grids,
             const std::string& patterns,
             std::vector<std::string>* notes)
{
    if (patterns.empty()) {
        return;
    }
    std::vector<std::string> bases;
    for (const PyroPostGrid& g : *grids) {
        if (g.name.size() > 2 && g.name.compare(g.name.size() - 2, 2, ".x") == 0 && geoNameMatchesPattern(patterns, g.name.substr(0, g.name.size() - 2))) {
            bases.push_back(g.name.substr(0, g.name.size() - 2));
        }
    }
    for (const std::string& base : bases) {
        PyroPostGrid* y = findEntry(*grids, base + ".y");
        PyroPostGrid* z = findEntry(*grids, base + ".z");
        PyroPostGrid* xEntry = findEntry(*grids, base + ".x");
        if (!y || !z || !xEntry) {
            notes->push_back("\"" + base + "\": a vector needs the volumes " + base + ".x, " + base + ".y and " + base + ".z.");
            continue;
        }
        const PyroPostGrid* parts[3] = { xEntry, y, z };
        bool scalar = true;
        for (const PyroPostGrid* p : parts) {
            scalar = scalar && p->grid->isType<FloatGrid>();
        }
        if (!scalar) {
            notes->push_back("\"" + base + "\": the components are not all float volumes, so they are not merged.");
            continue;
        }
        const openvdb::math::Transform& space = xEntry->grid->transform();
        GeoVDBGridBaseConstPtr components[3];
        bool moved = true;
        for (int axis = 0; axis < 3; ++axis) {
            components[axis] = inSpaceOf(parts[axis]->grid, space, parts[axis]->name, notes);
            moved = moved && components[axis];
        }
        if (!moved) {
            continue;
        }
        Vec3Grid::Ptr vec = Vec3Grid::create(openvdb::Vec3s(0.f));
        vec->setTransform(space.copy());
        vec->setVectorType(openvdb::VEC_CONTRAVARIANT_RELATIVE);
        Vec3Grid::Accessor acc = vec->getAccessor();
        for (int axis = 0; axis < 3; ++axis) {
            const FloatGrid::Ptr voxels = voxelizedCopy(static_cast<const FloatGrid&>(*components[axis]));
            for (auto it = voxels->cbeginValueOn(); it; ++it) {
                const openvdb::Coord c = it.getCoord();
                openvdb::Vec3s v = acc.getValue(c);
                v[axis] = *it;
                acc.setValueOn(c, v);
            }
        }
        const std::string removeY = y->name;
        const std::string removeZ = z->name;
        xEntry->name = base;
        xEntry->grid = vec;
        xEntry->owned = true;
        grids->erase(std::remove_if(grids->begin(), grids->end(), [&](const PyroPostGrid& g) {
                         return g.name == removeY || g.name == removeZ;
                     }),
                     grids->end());
    }
}

// ---------------------------------------------------------------------------------------------
// Wind, flame, cull, resample, half, min and max

void
addWind(std::vector<PyroPostGrid>* grids,
        const PyroPostParams& params,
        std::vector<std::string>* notes)
{
    PyroPostGrid* vel = findEntry(*grids, params.velocityVolume);
    if (!vel || !vel->grid->isType<Vec3Grid>()) {
        notes->push_back("Add Wind To Velocity Field: no vector volume named \"" + params.velocityVolume + "\".");

        return;
    }
    const openvdb::Vec3d direction(params.windDirection[0], params.windDirection[1], params.windDirection[2]);
    const double length = direction.length();
    if (length <= 0. || params.windSpeed == 0.) {
        return;
    }
    const openvdb::Vec3s wind((direction * (params.windSpeed / length)));
    Vec3Grid& grid = static_cast<Vec3Grid&>(writable(*vel));
    for (auto it = grid.tree().beginValueOn(); it; ++it) {
        it.setValue(*it + wind);
    }
}

void
foldFlameIntoDensity(std::vector<PyroPostGrid>* grids,
                     const PyroPostParams& params,
                     std::vector<std::string>* notes)
{
    PyroPostGrid* density = findEntry(*grids, params.densityVolume);
    PyroPostGrid* flame = findEntry(*grids, params.flameVolume);
    if (!density || !flame || !density->grid->isType<FloatGrid>() || !flame->grid->isType<FloatGrid>() || density == flame) {
        notes->push_back("Flame Density: needs float volumes named \"" + params.densityVolume + "\" and \"" + params.flameVolume + "\".");

        return;
    }
    const GeoVDBGridBaseConstPtr flameInDensity = inSpaceOf(flame->grid, density->grid->transform(), flame->name, notes);
    if (!flameInDensity) {
        return;
    }
    const FloatGrid::Ptr voxels = voxelizedCopy(static_cast<const FloatGrid&>(*flameInDensity));
    FloatGrid& target = static_cast<FloatGrid&>(writable(*density));
    FloatGrid::Accessor acc = target.getAccessor();
    const float scale = float(params.flameDensity);
    for (auto it = voxels->cbeginValueOn(); it; ++it) {
        const openvdb::Coord c = it.getCoord();
        const float v = *it * scale;
        if (v > acc.getValue(c)) {
            acc.setValueOn(c, v);
        }
    }
}

template <typename GridT>
void
cullBelow(GridT& grid,
          float threshold)
{
    const typename GridT::ValueType background = grid.background();
    for (auto it = grid.tree().beginValueOn(); it; ++it) {
        if (measure(*it) < threshold) {
            it.setValue(background);
            it.setValueOff();
        }
    }
    openvdb::tools::prune(grid.tree(), openvdb::zeroVal<typename GridT::ValueType>());
}

template <typename GridT>
void
cullOutside(GridT& grid,
            const FloatGrid& mask,
            float threshold)
{
    grid.tree().voxelizeActiveTiles(true);
    const typename GridT::ValueType background = grid.background();
    const bool same = (grid.transform() == mask.transform());
    FloatGrid::ConstAccessor acc = mask.getConstAccessor();
    for (auto it = grid.tree().beginValueOn(); it; ++it) {
        openvdb::Coord at = it.getCoord();
        if (!same) {
            at = openvdb::Coord::round(mask.transform().worldToIndex(grid.transform().indexToWorld(at)));
        }
        float value = 0.f;
        if (!acc.probeValue(at, value) || value < threshold) {
            it.setValue(background);
            it.setValueOff();
        }
    }
    openvdb::tools::prune(grid.tree(), openvdb::zeroVal<typename GridT::ValueType>());
}

void
cull(std::vector<PyroPostGrid>* grids,
     const PyroPostParams& params,
     std::vector<std::string>* notes)
{
    const float threshold = float(params.cullThreshold);
    FloatGrid::ConstPtr mask;
    const PyroPostGrid* maskEntry = nullptr;
    if (!params.cullMaskVolume.empty()) {
        maskEntry = findEntry(*grids, params.cullMaskVolume);
        if (maskEntry) {
            mask = openvdb::gridConstPtrCast<FloatGrid>(maskEntry->grid);
        }
        if (!mask) {
            notes->push_back("Cull Volume: no float volume named \"" + params.cullMaskVolume + "\", so each volume is culled below the threshold on its own values.");
        }
    }
    for (PyroPostGrid& g : *grids) {
        if (!isProcessed(*g.grid) || (mask && &g == maskEntry)) {
            continue;
        }
        openvdb::GridBase& grid = writable(g);
        withTyped(grid, [&](auto& typed) {
            if (mask) {
                cullOutside(typed, *mask, threshold);
            } else {
                cullBelow(typed, threshold);
            }
        });
    }
}

void
resample(std::vector<PyroPostGrid>* grids,
         const PyroPostParams& params,
         std::vector<std::string>* notes,
         const GeoVDBAbortFunc& aborted)
{
    for (PyroPostGrid& g : *grids) {
        if (stopped(aborted)) {
            return;
        }
        if (!isProcessed(*g.grid) || !(geoNameMatchesPattern(params.resampleVolumes, g.name) || geoNameMatchesPattern(params.resampleVolumes, withoutComponentSuffix(g.name)))) {
            continue;
        }
        const std::shared_ptr<openvdb::math::Transform> target = geoScaledVDBTransform(*g.grid, params.voxelSizeScale);
        std::string error;
        GeoVDBGridBaseConstPtr resampled = geoResampleVDB(*g.grid, *target, GeoVDBResampleParams(), &error);
        if (!resampled) {
            notes->push_back("Resample Volumes: \"" + g.name + "\" was not resampled: " + error);
            continue;
        }
        g.grid = resampled;
        g.owned = false;
    }
}

template <typename GridT>
void
toHalf(GridT& grid)
{
    for (auto it = grid.tree().beginValueOn(); it; ++it) {
        it.setValue(rounded(*it));
    }
    grid.setSaveFloatAsHalf(true);
}

template <typename GridT>
void
storeMinMax(GridT& grid)
{
    double lo = measure(grid.background());
    double hi = lo;
    for (auto it = grid.cbeginValueOn(); it; ++it) {
        const double m = measure(*it);
        lo = std::min(lo, m);
        hi = std::max(hi, m);
    }
    grid.insertMeta(kPyroPostMinMeta, openvdb::DoubleMetadata(lo));
    grid.insertMeta(kPyroPostMaxMeta, openvdb::DoubleMetadata(hi));
}

} // namespace

bool
pyroPostProcess(std::vector<PyroPostGrid>* grids,
                const PyroPostParams& params,
                std::vector<std::string>* notes,
                std::string* error,
                const GeoVDBAbortFunc& aborted)
{
    const auto fail = [&]() {
        if (error) {
            *error = "aborted";
        }

        return false;
    };
    geoInitializeOpenVDB();
    std::vector<std::string> local;
    std::vector<std::string>* out = notes ? notes : &local;

    if (params.combineVolumes) {
        combineSameNames(grids, out);
    }
    mergeVectors(grids, params.vectorVdbs, out);
    if (stopped(aborted)) {
        return fail();
    }
    if (params.addWind) {
        addWind(grids, params, out);
    }
    if (params.flameDensity > 0.) {
        foldFlameIntoDensity(grids, params, out);
    }
    if (stopped(aborted)) {
        return fail();
    }
    if (params.cullVolume) {
        cull(grids, params, out);
    }
    if (params.voxelSizeScale > 0. && params.voxelSizeScale != 1.) {
        resample(grids, params, out, aborted);
        if (stopped(aborted)) {
            return fail();
        }
    }
    for (PyroPostGrid& g : *grids) {
        if (!isProcessed(*g.grid) || !(params.use16BitFloat || params.computeMinMax)) {
            continue;
        }
        if (stopped(aborted)) {
            return fail();
        }
        openvdb::GridBase& grid = writable(g);
        withTyped(grid, [&](auto& typed) {
            if (params.use16BitFloat) {
                toHalf(typed);
            }
            if (params.computeMinMax) {
                storeMinMax(typed);
            }
        });
    }

    return true;
}

bool
pyroPostProcessDetail(GeoDetailBuilder& builder,
                      const PyroPostParams& params,
                      std::vector<std::string>* notes,
                      std::string* error,
                      const GeoVDBAbortFunc& aborted)
{
    std::vector<GeoOffset> prims;
    std::vector<PyroPostGrid> grids;
    const GeoDetail& detail = builder.detail();
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            PyroPostGrid g;
            g.name = std::string(geoVDBName(detail, prim));
            g.grid = geoVDBGrid(detail, prim);
            g.source = int(prims.size());
            prims.push_back(prim);
            grids.push_back(std::move(g));
        }
    });
    std::vector<GeoVDBGridBaseConstPtr> before;
    std::vector<std::string> names;
    for (const PyroPostGrid& g : grids) {
        before.push_back(g.grid);
        names.push_back(g.name);
    }
    if (!pyroPostProcess(&grids, params, notes, error, aborted)) {
        return false;
    }

    std::vector<bool> kept(prims.size(), false);
    for (const PyroPostGrid& g : grids) {
        if (g.source < 0) {
            (void)geoAppendVDB(builder, g.grid, g.name);
            continue;
        }
        const std::size_t i = std::size_t(g.source);
        kept[i] = true;
        if (g.grid != before[i]) {
            geoReplaceVDBGrid(builder, prims[i], g.grid);
        }
        if (g.name != names[i]) {
            geoSetVDBName(builder, prims[i], g.name);
        }
    }
    std::vector<GeoOffset> removed;
    for (std::size_t i = 0; i < prims.size(); ++i) {
        if (!kept[i]) {
            removed.push_back(prims[i]);
        }
    }
    if (!removed.empty()) {
        (void)builder.deletePrimitives(removed, true);
    }

    return true;
}

NATRON_NAMESPACE_EXIT
