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

// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>

#include "PyroBake.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include "Engine/Geo/GeoOpenVDBTools.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef openvdb::FloatGrid FloatGrid;
typedef openvdb::Vec3SGrid Vec3Grid;
typedef openvdb::math::Transform Transform;

// ---------------------------------------------------------------------------------------------
// Blackbody

// A multi-lobe Gaussian fit of the CIE 1931 2-degree colour matching functions, accurate to a
// few percent, which is far below what a look bake can show.
double
cmfLobe(double lambda,
        double mean,
        double sigmaLow,
        double sigmaHigh)
{
    const double t = (lambda - mean) / ((lambda < mean) ? sigmaLow : sigmaHigh);

    return std::exp(-0.5 * t * t);
}

void
blackbodyXYZ(double kelvin,
             double* X,
             double* Y,
             double* Z)
{
    *X = *Y = *Z = 0.;
    if (kelvin <= 0.) {
        return;
    }
    constexpr double c2 = 1.4387769e-2;
    for (double nm = 360.; nm <= 830.; nm += 5.) {
        const double lambda = nm * 1e-9;
        const double planck = 1. / (std::pow(lambda, 5.) * (std::exp(c2 / (lambda * kelvin)) - 1.));
        if (!std::isfinite(planck)) {
            continue;
        }
        *X += planck * (1.056 * cmfLobe(nm, 599.8, 37.9, 31.0) + 0.362 * cmfLobe(nm, 442.0, 16.0, 26.7) - 0.065 * cmfLobe(nm, 501.1, 20.4, 26.2));
        *Y += planck * (0.821 * cmfLobe(nm, 568.8, 46.9, 40.5) + 0.286 * cmfLobe(nm, 530.9, 16.3, 31.1));
        *Z += planck * (1.217 * cmfLobe(nm, 437.0, 11.8, 36.0) + 0.681 * cmfLobe(nm, 459.0, 26.0, 13.8));
    }
}

constexpr double kTableStepKelvin = 25.;
constexpr int kTableSize = 2001;
// Below this the Planck terms underflow and the chromaticity is no longer meaningful.
constexpr double kMinChromaKelvin = 400.;

struct BlackbodyTable {
    std::vector<PyroBakeColor> chroma;
    std::vector<double> luminance;
};

const BlackbodyTable&
blackbodyTable()
{
    static BlackbodyTable table;
    static std::once_flag once;
    std::call_once(once, [] {
        double refX, refY, refZ;
        blackbodyXYZ(kPyroBakeReferenceKelvin, &refX, &refY, &refZ);
        table.chroma.resize(kTableSize);
        table.luminance.resize(kTableSize);
        for (int i = 0; i < kTableSize; ++i) {
            const double kelvin = i * kTableStepKelvin;
            double X, Y, Z;
            blackbodyXYZ(kelvin, &X, &Y, &Z);
            table.luminance[i] = Y / refY;
            double cX, cY, cZ;
            blackbodyXYZ(std::max(kelvin, kMinChromaKelvin), &cX, &cY, &cZ);
            const double x = cX / cY;
            const double z = cZ / cY;
            const double r = 3.2404542 * x - 1.5371385 - 0.4985314 * z;
            const double g = -0.9692660 * x + 1.8760108 + 0.0415560 * z;
            const double b = 0.0556434 * x - 0.2040259 + 1.0572252 * z;
            table.chroma[i] = { (float)std::max(r, 0.), (float)std::max(g, 0.), (float)std::max(b, 0.) };
        }
    });

    return table;
}

void
tableLookup(double kelvin,
            int* i0,
            double* frac)
{
    const double pos = std::clamp(kelvin / kTableStepKelvin, 0., double(kTableSize - 1));
    *i0 = std::min((int)pos, kTableSize - 2);
    *frac = pos - *i0;
}

// ---------------------------------------------------------------------------------------------
// Ramps

float
sampleRamp(const std::vector<float>& ramp,
           double t)
{
    const double pos = std::clamp(t, 0., 1.) * double(ramp.size() - 1);
    const std::size_t i0 = std::min((std::size_t)pos, ramp.size() - 1);
    const std::size_t i1 = std::min(i0 + 1, ramp.size() - 1);
    const double f = pos - double(i0);

    return (float)(ramp[i0] * (1. - f) + ramp[i1] * f);
}

openvdb::Vec3s
sampleColorRamp(const std::vector<PyroBakeColor>& ramp,
                double t)
{
    const double c = std::clamp(t, 0., 1.);
    if (ramp.empty()) {
        return openvdb::Vec3s((float)c);
    }
    const double pos = c * double(ramp.size() - 1);
    const std::size_t i0 = std::min((std::size_t)pos, ramp.size() - 1);
    const std::size_t i1 = std::min(i0 + 1, ramp.size() - 1);
    const float f = (float)(pos - double(i0));
    const PyroBakeColor& a = ramp[i0];
    const PyroBakeColor& b = ramp[i1];

    return openvdb::Vec3s(a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f, a[2] + (b[2] - a[2]) * f);
}

openvdb::Vec3s
toVec(const PyroBakeColor& c)
{
    return openvdb::Vec3s(c[0], c[1], c[2]);
}

float
luminanceOf(const openvdb::Vec3s& c)
{
    return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

// ---------------------------------------------------------------------------------------------
// Grids

bool
isZero(const openvdb::Vec3s& c)
{
    return (c[0] == 0.f) && (c[1] == 0.f) && (c[2] == 0.f);
}

GeoVDBGridBaseConstPtr
findGrid(const GeoDetail& detail,
         const std::string& name)
{
    GeoVDBGridBaseConstPtr found;
    if (name.empty()) {
        return found;
    }
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (found || (detail.primitiveType(prim) != eGeoPrimitiveVDB)) {
            return;
        }
        if (geoVDBName(detail, prim) == name) {
            found = geoVDBGrid(detail, prim);
        }
    });

    return found;
}

// Active tiles are spread into voxels so every pass can walk leaves alone.
template <typename GridT>
typename GridT::ConstPtr
voxelized(const typename GridT::ConstPtr& grid)
{
    if (!grid || (grid->tree().activeTileCount() == 0)) {
        return grid;
    }
    typename GridT::Ptr copy = grid->deepCopy();
    copy->tree().voxelizeActiveTiles(true);

    return copy;
}

template <typename GridT>
typename GridT::ConstPtr
typedGrid(const GeoDetail& detail,
          const std::string& name,
          const char* role,
          const char* typeName,
          std::vector<std::string>* notes)
{
    const GeoVDBGridBaseConstPtr base = findGrid(detail, name);
    if (!base) {
        notes->push_back(std::string(role) + ": no volume named \"" + name + "\".");

        return typename GridT::ConstPtr();
    }
    typename GridT::ConstPtr typed = openvdb::gridConstPtrCast<GridT>(base);
    if (!typed) {
        notes->push_back(std::string(role) + ": the volume \"" + name + "\" is not a " + typeName + " volume.");

        return typename GridT::ConstPtr();
    }

    return voxelized<GridT>(typed);
}

FloatGrid::ConstPtr
floatGrid(const GeoDetail& detail,
          const std::string& name,
          const char* role,
          std::vector<std::string>* notes)
{
    return typedGrid<FloatGrid>(detail, name, role, "float", notes);
}

/** @brief Reads a grid at the voxels of another index space, exactly when the two spaces match. */
template <typename GridT>
class SpaceSampler {
public:
    typedef typename GridT::ValueType ValueT;

    SpaceSampler(const typename GridT::ConstPtr& grid,
                 const Transform& target)
        : _grid(grid)
        , _acc(grid->getConstAccessor())
        , _target(target)
        , _same(grid->transform() == target)
    {
    }

    ValueT sample(const openvdb::Coord& ijk)
    {
        if (_same) {
            return _acc.getValue(ijk);
        }
        ValueT value = openvdb::zeroVal<ValueT>();
        openvdb::tools::BoxSampler::sample(_acc, _grid->transform().worldToIndex(_target.indexToWorld(ijk)), value);

        return value;
    }

private:
    typename GridT::ConstPtr _grid;
    typename GridT::ConstAccessor _acc;
    const Transform& _target;
    bool _same;
};

/** @brief Activates, in @p mask, every voxel of @p target's index space that @p grid's active voxels cover. */
template <typename GridT>
void
addTopology(openvdb::BoolTree& mask,
            const GridT& grid,
            const Transform& target)
{
    if (grid.transform() == target) {
        mask.topologyUnion(grid.tree());

        return;
    }
    openvdb::tree::ValueAccessor<openvdb::BoolTree> acc(mask);
    const Transform& from = grid.transform();
    for (auto it = grid.cbeginValueOn(); it; ++it) {
        const openvdb::Coord ijk = it.getCoord();
        openvdb::Vec3d lo(std::numeric_limits<double>::max());
        openvdb::Vec3d hi(-std::numeric_limits<double>::max());
        for (int corner = 0; corner < 8; ++corner) {
            const openvdb::Vec3d c(ijk.x() + ((corner & 1) ? 0.5 : -0.5),
                                   ijk.y() + ((corner & 2) ? 0.5 : -0.5),
                                   ijk.z() + ((corner & 4) ? 0.5 : -0.5));
            const openvdb::Vec3d p = target.worldToIndex(from.indexToWorld(c));
            lo = openvdb::math::minComponent(lo, p);
            hi = openvdb::math::maxComponent(hi, p);
        }
        openvdb::Coord a((int)std::ceil(lo[0]), (int)std::ceil(lo[1]), (int)std::ceil(lo[2]));
        openvdb::Coord b((int)std::floor(hi[0]), (int)std::floor(hi[1]), (int)std::floor(hi[2]));
        // A source voxel smaller than the target's may hold no target voxel centre; it still
        // marks the voxel it falls in.
        if ((a.x() > b.x()) || (a.y() > b.y()) || (a.z() > b.z())) {
            const openvdb::Vec3d centre = target.worldToIndex(from.indexToWorld(ijk));
            a = b = openvdb::Coord((int)std::lround(centre[0]), (int)std::lround(centre[1]), (int)std::lround(centre[2]));
        }
        for (int x = a.x(); x <= b.x(); ++x) {
            for (int y = a.y(); y <= b.y(); ++y) {
                for (int z = a.z(); z <= b.z(); ++z) {
                    acc.setValueOn(openvdb::Coord(x, y, z), true);
                }
            }
        }
    }
}

/** @brief A grid of @p mask's topology in @p xform's space whose voxel values are fn(ijk). */
template <typename GridT, typename Fn>
typename GridT::Ptr
gridOver(const openvdb::BoolTree& mask,
         const Transform& xform,
         const Fn& fn)
{
    typedef typename GridT::TreeType TreeT;
    typename TreeT::Ptr tree(new TreeT(mask, openvdb::zeroVal<typename GridT::ValueType>(), openvdb::TopologyCopy()));
    tree->voxelizeActiveTiles(true);
    openvdb::tree::LeafManager<TreeT> leaves(*tree);
    leaves.foreach ([&fn](typename TreeT::LeafNodeType& leaf, std::size_t /*leafIndex*/) {
        auto local = fn.makeLocal();
        for (auto it = leaf.beginValueOn(); it; ++it) {
            it.setValue(local(it.getCoord()));
        }
    });
    typename GridT::Ptr grid = GridT::create(tree);
    grid->setTransform(xform.copy());

    return grid;
}

/** @brief @p grid's active values for which keep() holds, in a fresh grid of the same space. */
template <typename GridT, typename KeepFn>
typename GridT::Ptr
keptValues(const GridT& grid,
           const KeepFn& keep)
{
    typename GridT::Ptr out = GridT::create(openvdb::zeroVal<typename GridT::ValueType>());
    out->setTransform(grid.transform().copy());
    typename GridT::Accessor acc = out->getAccessor();
    for (auto it = grid.cbeginValueOn(); it; ++it) {
        if (keep(*it)) {
            acc.setValueOn(it.getCoord(), *it);
        }
    }

    return out;
}

// ---------------------------------------------------------------------------------------------
// Scatter blur

typedef Vec3Grid::TreeType Vec3Tree;
typedef Vec3Tree::LeafNodeType Vec3Leaf;

// Leaves handed to the thread pool between two abort polls: the abort callback is only ever
// called from the baking thread.
constexpr std::size_t kLeavesPerAbortCheck = 1024;

// Above this box radius in voxels a blur step runs on a copy downsampled to bring it back under,
// so every pass reads a bounded number of voxels whatever the radius, and the passes cover the
// coarse footprint instead of the full-resolution one.
constexpr int kMaxLevelBlurRadius = 8;

/** @brief Calls fn on every leaf of @p leaves across threads; false once @p aborted asks to stop. */
template <typename TreeT, typename Fn>
bool
forEachLeaf(openvdb::tree::LeafManager<TreeT>& leaves,
            const Fn& fn,
            const GeoVDBAbortFunc& aborted)
{
    const std::size_t count = leaves.leafCount();
    for (std::size_t begin = 0; begin < count; begin += kLeavesPerAbortCheck) {
        if (aborted && aborted()) {
            return false;
        }
        const std::size_t end = std::min(count, begin + kLeavesPerAbortCheck);
        tbb::parallel_for(tbb::blocked_range<std::size_t>(begin, end), [&](const tbb::blocked_range<std::size_t>& range) {
            for (std::size_t i = range.begin(); i != range.end(); ++i) {
                fn(leaves.leaf(i));
            }
        });
    }

    return !(aborted && aborted());
}

openvdb::Coord
scaledCoord(const openvdb::Coord& c,
            int factor)
{
    return openvdb::Coord(c.x() * factor, c.y() * factor, c.z() * factor);
}

/**
 * @brief An all-zero tree whose active voxels are whole leaves covering every voxel within
 * @p reach voxels (box distance) of a leaf of @p leafOrigins, each leaf origin given in units of
 * leaves. Working in leaves keeps the dilation's cost independent of the reach in voxels.
 **/
Vec3Tree::Ptr
leafCover(openvdb::BoolTree& leafOrigins,
          int reach)
{
    const int dim = (int)Vec3Leaf::DIM;
    const int leafReach = (reach + dim - 1) / dim;
    if (leafReach > 0) {
        openvdb::tools::dilateActiveValues(leafOrigins, leafReach, openvdb::tools::NN_FACE_EDGE_VERTEX, openvdb::tools::IGNORE_TILES);
    }
    leafOrigins.voxelizeActiveTiles(true);
    Vec3Tree::Ptr tree(new Vec3Tree(openvdb::Vec3s(0.f)));
    for (auto it = leafOrigins.cbeginValueOn(); it; ++it) {
        tree->touchLeaf(scaledCoord(it.getCoord(), dim))->setValuesOn();
    }

    return tree;
}

/** @brief The leaves of @p tree as origins in units of leaves. */
openvdb::BoolTree
leafOriginsOf(const Vec3Tree& tree)
{
    const int dim = (int)Vec3Leaf::DIM;
    openvdb::BoolTree origins(false);
    {
        openvdb::tree::ValueAccessor<openvdb::BoolTree> acc(origins);
        for (auto leaf = tree.cbeginLeaf(); leaf; ++leaf) {
            const openvdb::Coord o = leaf->origin();
            acc.setValueOn(openvdb::Coord(o.x() / dim, o.y() / dim, o.z() / dim), true);
        }
    }

    return origins;
}

/**
 * @brief Writes into @p leaf's active voxels the box average of radius @p radius of @p src along
 * @p axis. Each row of the leaf along the axis is summed once and then slid, so a voxel costs two
 * reads plus a share of (2 radius + 1) / DIM, not 2 radius + 1.
 **/
void
boxPassLeaf(Vec3Leaf& leaf,
            const Vec3Grid& src,
            int radius,
            int axis)
{
    const int dim = (int)Vec3Leaf::DIM;
    const double norm = 1. / double(2 * radius + 1);
    const int u = (axis + 1) % 3;
    const int v = (axis + 2) % 3;
    const openvdb::Coord origin = leaf.origin();
    Vec3Grid::ConstAccessor acc = src.getConstAccessor();
    const auto read = [&acc](const openvdb::Coord& c) { return openvdb::Vec3d(acc.getValue(c)); };
    for (int i = 0; i < dim; ++i) {
        for (int j = 0; j < dim; ++j) {
            openvdb::Coord c = origin;
            c[u] += i;
            c[v] += j;
            openvdb::Coord q = c;
            openvdb::Vec3d sum(0.);
            // Sliding leaves rounding residue behind; counting the non-zero values in the window
            // keeps voxels out of the blur's reach exactly zero, so they are dropped later.
            int nonZero = 0;
            for (int k = -radius; k <= radius; ++k) {
                q[axis] = c[axis] + k;
                const openvdb::Vec3d value = read(q);
                sum += value;
                nonZero += (value != openvdb::Vec3d(0.)) ? 1 : 0;
            }
            for (int t = 0; t < dim; ++t) {
                openvdb::Coord p = c;
                p[axis] = origin[axis] + t;
                if (t > 0) {
                    openvdb::Coord ahead = p;
                    ahead[axis] += radius;
                    openvdb::Coord behind = p;
                    behind[axis] -= radius + 1;
                    const openvdb::Vec3d entering = read(ahead);
                    const openvdb::Vec3d leaving = read(behind);
                    sum += entering - leaving;
                    nonZero += ((entering != openvdb::Vec3d(0.)) ? 1 : 0) - ((leaving != openvdb::Vec3d(0.)) ? 1 : 0);
                }
                const openvdb::Index n = Vec3Leaf::coordToOffset(p);
                if (leaf.isValueOn(n)) {
                    leaf.setValueOnly(n, (nonZero > 0) ? openvdb::Vec3s(sum * norm) : openvdb::Vec3s(0.f));
                }
            }
        }
    }
}

/**
 * @brief @p iterations separable box passes of radius @p radius over @p src, which holds no
 * active tiles. The result's topology is fixed up front to everything the passes can reach, so it
 * is dilated once rather than once per iteration. Null when @p aborted asks to stop.
 **/
Vec3Grid::Ptr
boxBlur(const Vec3Grid& src,
        int radius,
        int iterations,
        const GeoVDBAbortFunc& aborted)
{
    openvdb::BoolTree origins = leafOriginsOf(src.tree());
    const Vec3Tree::Ptr topology = leafCover(origins, radius * iterations);
    Vec3Grid::Ptr current;
    for (int i = 0; i < iterations; ++i) {
        for (int axis = 0; axis < 3; ++axis) {
            Vec3Tree::Ptr tree(new Vec3Tree(*topology, openvdb::Vec3s(0.f), openvdb::TopologyCopy()));
            openvdb::tree::LeafManager<Vec3Tree> leaves(*tree);
            const Vec3Grid& from = current ? *current : src;
            if (!forEachLeaf(leaves, [&from, radius, axis](Vec3Leaf& leaf) { boxPassLeaf(leaf, from, radius, axis); }, aborted)) {
                return Vec3Grid::Ptr();
            }
            current = Vec3Grid::create(tree);
            current->setTransform(src.transform().copy());
        }
    }

    return current;
}

int
coarseIndex(int v,
            int factor)
{
    const int s = v + factor / 2;

    return (s >= 0) ? (s / factor) : -((-s + factor - 1) / factor);
}

openvdb::Coord
coarseCoord(const openvdb::Coord& c,
            int factor)
{
    return openvdb::Coord(coarseIndex(c.x(), factor), coarseIndex(c.y(), factor), coarseIndex(c.z(), factor));
}

/**
 * @brief @p src box-averaged over cells of @p factor voxels a side, active wherever a cell holds
 * an active voxel or tile. Every voxel of a cell counts, inactive ones with the value @p src reads
 * there, so a grid with a non-zero background keeps it. Null when @p aborted asks to stop.
 **/
template <typename GridT>
typename GridT::Ptr
downsampled(const GridT& src,
            int factor,
            const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc())
{
    typedef typename GridT::TreeType TreeT;
    typedef typename GridT::ValueType ValueT;
    openvdb::BoolTree cover(false);
    std::vector<openvdb::CoordBBox> tiles;
    {
        openvdb::tree::ValueAccessor<openvdb::BoolTree> acc(cover);
        for (auto it = src.cbeginValueOn(); it; ++it) {
            if (it.isVoxelValue()) {
                acc.setValueOn(coarseCoord(it.getCoord(), factor), true);
            } else {
                const openvdb::CoordBBox box = it.getBoundingBox();
                tiles.emplace_back(coarseCoord(box.min(), factor), coarseCoord(box.max(), factor));
            }
        }
    }
    for (const openvdb::CoordBBox& box : tiles) {
        cover.fill(box, true, true);
    }
    typename TreeT::Ptr tree(new TreeT(cover, src.background(), openvdb::TopologyCopy()));
    tree->voxelizeActiveTiles(true);
    const double norm = 1. / (double(factor) * double(factor) * double(factor));
    const int half = factor / 2;
    openvdb::tree::LeafManager<TreeT> leaves(*tree);
    const auto average = [&src, factor, norm, half](typename TreeT::LeafNodeType& leaf) {
        typename GridT::ConstAccessor acc = src.getConstAccessor();
        for (auto it = leaf.beginValueOn(); it; ++it) {
            const openvdb::Coord lo = scaledCoord(it.getCoord(), factor).offsetBy(-half);
            ValueT sum = openvdb::zeroVal<ValueT>();
            for (int x = 0; x < factor; ++x) {
                for (int y = 0; y < factor; ++y) {
                    for (int z = 0; z < factor; ++z) {
                        sum = sum + acc.getValue(lo.offsetBy(x, y, z));
                    }
                }
            }
            it.setValue(ValueT(sum * norm));
        }
    };
    if (!forEachLeaf(leaves, average, aborted)) {
        return typename GridT::Ptr();
    }
    typename GridT::Ptr out = GridT::create(tree);
    out->setTransform(geoScaledVDBTransform(src, factor));

    return out;
}

/**
 * @brief @p coarse, made by downsampled() from a grid in @p fine's space with @p factor, read back
 * at that grid's voxels by trilinear interpolation. Null when @p aborted asks to stop.
 **/
Vec3Grid::Ptr
upsampled(const Vec3Grid& coarse,
          const Transform& fine,
          int factor,
          const GeoVDBAbortFunc& aborted)
{
    const int dim = (int)Vec3Leaf::DIM;
    openvdb::BoolTree origins(false);
    {
        openvdb::tree::ValueAccessor<openvdb::BoolTree> acc(origins);
        // A coarse leaf's voxel centres span factor times its width in fine voxels; one coarse
        // voxel more on each side covers the half voxel the interpolation reaches past them.
        for (auto leaf = coarse.tree().cbeginLeaf(); leaf; ++leaf) {
            const openvdb::Coord lo = scaledCoord(leaf->origin().offsetBy(-1), factor);
            const openvdb::Coord hi = scaledCoord(leaf->origin().offsetBy(dim), factor);
            const auto toLeaf = [dim](int c) { return (c >= 0) ? (c / dim) : -((-c + dim - 1) / dim); };
            for (int x = toLeaf(lo.x()); x <= toLeaf(hi.x()); ++x) {
                for (int y = toLeaf(lo.y()); y <= toLeaf(hi.y()); ++y) {
                    for (int z = toLeaf(lo.z()); z <= toLeaf(hi.z()); ++z) {
                        acc.setValueOn(openvdb::Coord(x, y, z), true);
                    }
                }
            }
        }
    }
    const Vec3Tree::Ptr tree = leafCover(origins, 0);
    const double inverse = 1. / double(factor);
    // downsampled() averages coarse voxel k over fine voxels k * factor - factor / 2 onwards, so
    // its centre sits half a fine voxel below k * factor when the factor is even.
    const double shift = (factor % 2 == 0) ? 0.5 : 0.;
    openvdb::tree::LeafManager<Vec3Tree> leaves(*tree);
    const auto interpolate = [&coarse, inverse, shift](Vec3Leaf& leaf) {
        Vec3Grid::ConstAccessor acc = coarse.getConstAccessor();
        for (auto it = leaf.beginValueOn(); it; ++it) {
            const openvdb::Vec3d at = (it.getCoord().asVec3d() + openvdb::Vec3d(shift)) * inverse;
            openvdb::Vec3s value(0.f);
            openvdb::tools::BoxSampler::sample(acc, at, value);
            it.setValue(value);
        }
    };
    if (!forEachLeaf(leaves, interpolate, aborted)) {
        return Vec3Grid::Ptr();
    }
    Vec3Grid::Ptr out = Vec3Grid::create(tree);
    out->setTransform(fine.copy());

    return out;
}

/**
 * @brief @p src blurred by @p iterations box passes of @p radius voxels. Radii above
 * kMaxLevelBlurRadius run on a downsampled copy whose result is interpolated back. Null when
 * @p aborted asks to stop.
 **/
Vec3Grid::Ptr
blurStep(const Vec3Grid& src,
         int radius,
         int iterations,
         const GeoVDBAbortFunc& aborted)
{
    if (radius < 1) {
        return src.deepCopy();
    }
    if (radius <= kMaxLevelBlurRadius) {
        return boxBlur(src, radius, iterations, aborted);
    }
    const int factor = (radius + kMaxLevelBlurRadius - 1) / kMaxLevelBlurRadius;
    const int levelRadius = std::max(1, (int)std::lround(double(radius) / double(factor)));
    const Vec3Grid::Ptr level = downsampled(src, factor, aborted);
    if (!level) {
        return Vec3Grid::Ptr();
    }
    const Vec3Grid::Ptr blurred = boxBlur(*level, levelRadius, iterations, aborted);
    if (!blurred) {
        return Vec3Grid::Ptr();
    }

    return upsampled(*blurred, src.transform(), factor, aborted);
}

void
scaleValues(Vec3Grid& grid,
            float scale)
{
    openvdb::tree::LeafManager<Vec3Tree> leaves(grid.tree());
    leaves.foreach ([scale](Vec3Leaf& leaf, std::size_t /*leafIndex*/) {
        for (auto it = leaf.beginValueOn(); it; ++it) {
            it.setValue(*it * scale);
        }
    });
}

// ---------------------------------------------------------------------------------------------
// Fire

struct FireInputs {
    const PyroBakeFire* fire = nullptr;
    FloatGrid::ConstPtr intensity;
    FloatGrid::ConstPtr color;
    FloatGrid::ConstPtr mask;
};

class FireSampler {
public:
    FireSampler(const FireInputs& in,
                const Transform& target)
        : _fire(*in.fire)
        , _intensity(in.intensity, target)
    {
        if (in.color) {
            _color.emplace_back(in.color, target);
        }
        if (in.mask && _fire.mask.enable) {
            _mask.emplace_back(in.mask, target);
        }
    }

    float intensity(const openvdb::Coord& ijk)
    {
        const float v = _intensity.sample(ijk);
        const double shaped = (_fire.intensityMode == ePyroBakeIntensityModeRamp)
            ? (_fire.intensityRamp.empty() ? pyroBakeFit(v, _fire.intensityRange)
                                           : sampleRamp(_fire.intensityRamp, pyroBakeFit(v, _fire.intensityRange)))
            : v;
        double weight = 1.;
        if (!_mask.empty()) {
            weight = pyroBakeMaskWeight(_fire.mask, _mask.front().sample(ijk));
        }

        return (float)(_fire.intensityScale * shaped * weight);
    }

    openvdb::Vec3s emission(const openvdb::Coord& ijk,
                            float intensity)
    {
        if (intensity == 0.f) {
            return openvdb::Vec3s(0.f);
        }
        const float c = _color.empty() ? 1.f : _color.front().sample(ijk);
        openvdb::Vec3s colour;
        if (_fire.colorMode == ePyroBakeColorModeRamp) {
            colour = sampleColorRamp(_fire.colorRamp, pyroBakeFit(c, _fire.colorRange));
        } else {
            colour = toVec(pyroBakeBlackbodyEmission(_fire.blackbody, _fire.colorMode, c));
        }

        return colour * intensity;
    }

private:
    const PyroBakeFire& _fire;
    SpaceSampler<FloatGrid> _intensity;
    std::vector<SpaceSampler<FloatGrid>> _color;
    std::vector<SpaceSampler<FloatGrid>> _mask;
};

bool
fail(std::string* error,
     const char* why)
{
    if (error) {
        *error = why;
    }

    return false;
}

Vec3Grid::Ptr
bakeScatter(const FloatGrid& source,
            const FloatGrid::ConstPtr& mask,
            const PyroBakeScatter& scatter,
            const GeoVDBAbortFunc& aborted)
{
    typedef Vec3Grid::TreeType TreeT;
    TreeT::Ptr tree(new TreeT(source.tree(), openvdb::Vec3s(0.f), openvdb::TopologyCopy()));
    openvdb::tree::LeafManager<TreeT> leaves(*tree);
    leaves.foreach ([&source, &scatter](TreeT::LeafNodeType& leaf, std::size_t /*leafIndex*/) {
        FloatGrid::ConstAccessor acc = source.getConstAccessor();
        for (auto it = leaf.beginValueOn(); it; ++it) {
            const float v = acc.getValue(it.getCoord());
            const double t = pyroBakeFit(v, scatter.sourceRange);
            if (scatter.colorMode == ePyroBakeColorModeRamp) {
                it.setValue(sampleColorRamp(scatter.colorRamp, t));
            } else {
                it.setValue(toVec(pyroBakeBlackbodyEmission(scatter.blackbody, scatter.colorMode, v)) * (float)t);
            }
        }
    });
    Vec3Grid::Ptr grid = Vec3Grid::create(tree);
    grid->setTransform(source.transform().copy());

    if (scatter.downsample > 1) {
        grid = downsampled(*grid, scatter.downsample, aborted);
        if (!grid) {
            return Vec3Grid::Ptr();
        }
    }
    if (aborted && aborted()) {
        return Vec3Grid::Ptr();
    }

    if (scatter.blur) {
        const double voxel = grid->voxelSize()[0];
        const double radius = scatter.useWorldSpaceRadius ? ((voxel > 0.) ? scatter.filterRadius / voxel : 0.) : scatter.filterVoxelRadius;
        const int iterations = std::max(1, scatter.blurIterations);
        const int steps = scatter.useBlurSteps ? std::max(1, scatter.blurSteps) : 1;
        Vec3Grid::Ptr sum;
        double weightSum = 0.;
        double weight = 1.;
        for (int step = 0; (step < steps) && (weight > 0.); ++step) {
            const int r = (int)std::lround(radius * std::ldexp(1., step));
            Vec3Grid::Ptr blurred = blurStep(*grid, r, iterations, aborted);
            if (!blurred) {
                return Vec3Grid::Ptr();
            }
            scaleValues(*blurred, (float)weight);
            if (sum) {
                openvdb::tools::compSum(*sum, *blurred);
            } else {
                sum = blurred;
            }
            weightSum += weight;
            weight *= scatter.blurStepFalloff;
        }
        if (weightSum > 0.) {
            scaleValues(*sum, (float)(1. / weightSum));
        }
        grid = sum;
    }
    if (aborted && aborted()) {
        return Vec3Grid::Ptr();
    }

    std::vector<SpaceSampler<FloatGrid>> maskSampler;
    if (mask && scatter.mask.enable) {
        maskSampler.emplace_back(mask, grid->transform());
    }
    for (auto it = grid->beginValueOn(); it; ++it) {
        openvdb::Vec3s c = *it;
        c *= (float)((1. + scatter.hotCoreScale * luminanceOf(c)) * scatter.intensityScale);
        if (!maskSampler.empty()) {
            c *= (float)pyroBakeMaskWeight(scatter.mask, maskSampler.front().sample(it.getCoord()));
        }
        it.setValue(c);
    }

    return keptValues(*grid, [](const openvdb::Vec3s& c) { return !isZero(c); });
}

} // namespace

// -------------------------------------------------------------------------------------------------

PyroBakeColor
pyroBlackbodyColor(double kelvin)
{
    const BlackbodyTable& table = blackbodyTable();
    int i0;
    double f;
    tableLookup(kelvin, &i0, &f);
    const PyroBakeColor& a = table.chroma[i0];
    const PyroBakeColor& b = table.chroma[i0 + 1];
    PyroBakeColor out;
    for (int c = 0; c < 3; ++c) {
        out[c] = (float)(a[c] * (1. - f) + b[c] * f);
    }

    return out;
}

double
pyroBlackbodyLuminance(double kelvin)
{
    if (kelvin <= 0.) {
        return 0.;
    }
    const BlackbodyTable& table = blackbodyTable();
    int i0;
    double f;
    tableLookup(kelvin, &i0, &f);

    return table.luminance[i0] * (1. - f) + table.luminance[i0 + 1] * f;
}

double
pyroBakeToneMap(double luminance,
                double adaptation,
                double burn)
{
    const double x = std::max(0., adaptation * luminance);

    return x * (1. + burn * x) / (1. + x);
}

PyroBakeColor
pyroBakeBlackbodyEmission(const PyroBakeBlackbody& blackbody,
                          PyroBakeColorModeEnum mode,
                          double value)
{
    const double kelvin = blackbody.kelvinAt0 + (blackbody.kelvinAt1 - blackbody.kelvinAt0) * (value * blackbody.temperatureScale);
    PyroBakeColor colour = pyroBlackbodyColor(kelvin);
    double scale = 1.;
    if (mode == ePyroBakeColorModePlanckBlackbody) {
        scale = pyroBlackbodyLuminance(kelvin);
    } else if (blackbody.toneMapping) {
        scale = pyroBakeToneMap(pyroBlackbodyLuminance(kelvin), blackbody.adaptation, blackbody.burn);
    }
    for (float& c : colour) {
        c = (float)(c * scale);
    }

    return colour;
}

double
pyroBakeMaskWeight(const PyroBakeMask& mask,
                   double value)
{
    if (!mask.enable) {
        return 1.;
    }
    double t;
    if (mask.width <= 0.) {
        t = (value < mask.center) ? 0. : 1.;
    } else {
        t = std::clamp((value - (mask.center - 0.5 * mask.width)) / mask.width, 0., 1.);
    }
    if (mask.useRamp && !mask.ramp.empty()) {
        return sampleRamp(mask.ramp, t);
    }

    return 1. - t;
}

double
pyroBakeFit(double value,
            const std::array<double, 2>& range)
{
    if (range[1] == range[0]) {
        return (value >= range[1]) ? 1. : 0.;
    }

    return std::clamp((value - range[0]) / (range[1] - range[0]), 0., 1.);
}

bool
pyroBakeVolumeRange(const GeoDetail& detail,
                    const std::string& name,
                    std::array<double, 2>* range)
{
    const FloatGrid::ConstPtr grid = openvdb::gridConstPtrCast<FloatGrid>(findGrid(detail, name));
    if (!grid) {
        return false;
    }
    double lo = grid->background();
    double hi = lo;
    for (auto it = grid->cbeginValueOn(); it; ++it) {
        lo = std::min(lo, (double)*it);
        hi = std::max(hi, (double)*it);
    }
    *range = { lo, hi };

    return true;
}

bool
pyroBake(const GeoDetail& input,
         const PyroBakeParams& params,
         GeoVDBConvertResult* result,
         std::string* error,
         const GeoVDBAbortFunc& aborted)
{
    if (!result) {
        return fail(error, "No result to bake into.");
    }
    if ((params.scatter.downsample < 1) || (params.scatter.blurIterations < 0) || (params.scatter.blurSteps < 0)) {
        return fail(error, "Downsample must be at least 1 and the blur counts may not be negative.");
    }
    const PyroBakeBindings& names = params.bindings;
    std::vector<std::string>& notes = result->notes;
    auto stop = [&]() { return aborted && aborted(); };

    FloatGrid::ConstPtr smoke;
    if (params.smoke.enable) {
        smoke = floatGrid(input, names.smokeVolume, "Smoke", &notes);
    }

    FireInputs fires[2];
    const PyroBakeFire* fireParams[2] = { &params.fire, &params.secondFire };
    const std::string* intensityNames[2] = { &names.fireIntensityVolume, &names.secondFireIntensityVolume };
    const std::string* colorNames[2] = { &names.fireColorVolume, &names.secondFireColorVolume };
    const char* roles[2] = { "Fire", "Second Fire" };
    for (int f = 0; f < 2; ++f) {
        fires[f].fire = fireParams[f];
        if (!fireParams[f]->enable) {
            continue;
        }
        fires[f].intensity = floatGrid(input, *intensityNames[f], roles[f], &notes);
        fires[f].color = floatGrid(input, *colorNames[f], roles[f], &notes);
        if ((f == 0) && fireParams[f]->mask.enable) {
            fires[f].mask = floatGrid(input, names.fireMaskVolume, "Fire Mask", &notes);
        }
    }

    Vec3Grid::ConstPtr scatter;
    if (params.scatter.enable) {
        const FloatGrid::ConstPtr source = floatGrid(input, names.scatterSourceVolume, "Scatter", &notes);
        FloatGrid::ConstPtr mask;
        if (params.scatter.mask.enable) {
            mask = floatGrid(input, names.scatterMaskVolume, "Scatter Mask", &notes);
        }
        if (source) {
            scatter = bakeScatter(*source, mask, params.scatter, aborted);
            if (!scatter) {
                return fail(error, "aborted");
            }
            result->grids.push_back({ names.scatterVolume, scatter });
        }
    }
    if (stop()) {
        return fail(error, "aborted");
    }

    const openvdb::GridBase* reference = smoke.get();
    for (int f = 0; f < 2 && !reference; ++f) {
        reference = fires[f].intensity.get();
    }
    if (!reference) {
        reference = scatter.get();
    }
    if (!reference) {
        notes.push_back("Nothing to bake: no enabled part found its volume.");

        return true;
    }
    const Transform::Ptr refXform = reference->transform().copy();
    const Transform& ref = *refXform;

    const bool fireDensity = params.bakeFireDensity && (fires[0].intensity || fires[1].intensity);
    if (smoke || fireDensity) {
        // With Smoke off, fire density still raises whatever density the input carries rather
        // than replacing it, and leaves it unscaled.
        FloatGrid::ConstPtr base = smoke;
        double baseScale = params.smoke.densityScale;
        if (!base) {
            base = voxelized<FloatGrid>(openvdb::gridConstPtrCast<FloatGrid>(findGrid(input, names.smokeVolume)));
            baseScale = 1.;
        }
        openvdb::BoolTree mask(false);
        if (base) {
            addTopology(mask, *base, ref);
        }
        if (fireDensity) {
            for (const FireInputs& fi : fires) {
                if (fi.intensity) {
                    addTopology(mask, *fi.intensity, ref);
                }
            }
        }
        struct DensityFn {
            const FloatGrid::ConstPtr& base;
            const FireInputs* fires;
            bool fireDensity;
            double scale;
            double fireScale;
            const Transform& ref;
            auto makeLocal() const
            {
                std::vector<SpaceSampler<FloatGrid>> baseSampler;
                if (base) {
                    baseSampler.emplace_back(base, ref);
                }
                std::vector<FireSampler> samplers;
                if (fireDensity) {
                    for (int f = 0; f < 2; ++f) {
                        if (fires[f].intensity) {
                            samplers.emplace_back(fires[f], ref);
                        }
                    }
                }
                return [s = std::move(baseSampler), samplers = std::move(samplers), scale = scale, fireScale = fireScale](const openvdb::Coord& ijk) mutable {
                    float d = s.empty() ? 0.f : (float)(s.front().sample(ijk) * scale);
                    if (!samplers.empty()) {
                        float fire = 0.f;
                        for (FireSampler& fs : samplers) {
                            fire += fs.intensity(ijk);
                        }
                        d = std::max(d, (float)(fire * fireScale));
                    }
                    return d;
                };
            }
        };
        FloatGrid::Ptr density = gridOver<FloatGrid>(mask, ref, DensityFn { base, fires, fireDensity, baseScale, params.fireDensityScale, ref });
        density->setGridClass(openvdb::GRID_FOG_VOLUME);
        result->grids.push_back({ names.smokeVolume, density });
        if (stop()) {
            return fail(error, "aborted");
        }
    }

    if (smoke) {
        const PyroBakeSmoke& sp = params.smoke;
        Vec3Grid::ConstPtr diffuse;
        if ((sp.colorMode == ePyroBakeSmokeColorModeConstant) && findGrid(input, names.diffuseVolume)) {
            diffuse = typedGrid<Vec3Grid>(input, names.diffuseVolume, "Diffuse", "colour", &notes);
        }
        openvdb::BoolTree colourMask(false);
        addTopology(colourMask, *smoke, ref);
        struct ColourFn {
            const FloatGrid::ConstPtr& smoke;
            const Vec3Grid::ConstPtr& diffuse;
            const PyroBakeSmoke& sp;
            const Transform& ref;
            auto makeLocal() const
            {
                std::vector<SpaceSampler<Vec3Grid>> diffuseSampler;
                if (diffuse) {
                    diffuseSampler.emplace_back(diffuse, ref);
                }
                const openvdb::Vec3s base((float)sp.color[0], (float)sp.color[1], (float)sp.color[2]);
                return [s = SpaceSampler<FloatGrid>(smoke, ref), d = std::move(diffuseSampler), base, &sp = sp](const openvdb::Coord& ijk) mutable {
                    if (sp.colorMode == ePyroBakeSmokeColorModeRamp) {
                        const openvdb::Vec3s r = sampleColorRamp(sp.colorRamp, pyroBakeFit(s.sample(ijk), sp.densityRange));
                        return openvdb::Vec3s(base[0] * r[0], base[1] * r[1], base[2] * r[2]);
                    }
                    if (!d.empty()) {
                        const openvdb::Vec3s c = d.front().sample(ijk);
                        return openvdb::Vec3s(base[0] * c[0], base[1] * c[1], base[2] * c[2]);
                    }
                    return base;
                };
            }
        };
        Vec3Grid::Ptr colour = gridOver<Vec3Grid>(colourMask, ref, ColourFn { smoke, diffuse, sp, ref });
        result->grids.push_back({ names.smokeColorVolume, colour });
    }
    if (stop()) {
        return fail(error, "aborted");
    }

    if (params.bakeEmissionVolume && (scatter || fires[0].intensity || fires[1].intensity)) {
        openvdb::BoolTree mask(false);
        if (scatter) {
            addTopology(mask, *scatter, ref);
        }
        for (const FireInputs& fi : fires) {
            if (fi.intensity) {
                addTopology(mask, *fi.intensity, ref);
            }
        }
        struct EmissionFn {
            const Vec3Grid::ConstPtr& scatter;
            const FireInputs* fires;
            const Transform& ref;
            auto makeLocal() const
            {
                std::vector<SpaceSampler<Vec3Grid>> scatterSampler;
                if (scatter) {
                    scatterSampler.emplace_back(scatter, ref);
                }
                std::vector<FireSampler> samplers;
                for (int f = 0; f < 2; ++f) {
                    if (fires[f].intensity) {
                        samplers.emplace_back(fires[f], ref);
                    }
                }
                return [s = std::move(scatterSampler), samplers = std::move(samplers)](const openvdb::Coord& ijk) mutable {
                    openvdb::Vec3s e = s.empty() ? openvdb::Vec3s(0.f) : s.front().sample(ijk);
                    for (FireSampler& fs : samplers) {
                        e += fs.emission(ijk, fs.intensity(ijk));
                    }
                    return e;
                };
            }
        };
        Vec3Grid::Ptr emission = gridOver<Vec3Grid>(mask, ref, EmissionFn { scatter, fires, ref });
        emission = keptValues(*emission, [](const openvdb::Vec3s& c) { return !isZero(c); });
        result->grids.push_back({ names.emissionVolume, emission });
    }

    return !stop() || fail(error, "aborted");
}

void
pyroBakeApply(GeoDetailBuilder& builder,
              const GeoVDBConvertResult& result)
{
    std::map<std::string, GeoOffset> byName;
    const GeoDetail& detail = builder.detail();
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            byName.emplace(std::string(geoVDBName(detail, prim)), prim);
        }
    });
    for (const GeoVDBConvertGrid& g : result.grids) {
        const auto found = byName.find(g.name);
        if (found != byName.end()) {
            geoReplaceVDBGrid(builder, found->second, g.grid);
        } else {
            byName.emplace(g.name, geoAppendVDB(builder, g.grid, g.name));
        }
    }
}

namespace {

// @p box's extent in coarse voxels along its longest axis once downsampled by @p factor.
int
longestAxis(const openvdb::CoordBBox& box,
            int factor)
{
    if (box.empty()) {
        return 0;
    }
    int longest = 0;
    for (int axis = 0; axis < 3; ++axis) {
        const int extent = (factor > 1) ? (coarseIndex(box.max()[axis], factor) - coarseIndex(box.min()[axis], factor) + 1) : (box.max()[axis] - box.min()[axis] + 1);
        longest = std::max(longest, extent);
    }

    return longest;
}

bool
isLevelSet(const openvdb::GridBase& grid)
{
    return grid.isType<FloatGrid>() && (grid.getGridClass() == openvdb::GRID_LEVEL_SET);
}

// The level set's narrow band half width in voxels, which a resample keeps in the coarse voxels.
int
bandVoxels(const openvdb::GridBase& grid)
{
    const double voxel = grid.voxelSize()[0];
    const double background = std::abs(double(static_cast<const FloatGrid&>(grid).background()));

    return (voxel > 0.) ? int(std::ceil(background / voxel)) : 3;
}

int
ceilDiv(int a,
        int b)
{
    return (a + b - 1) / b;
}

GeoVDBGridBaseConstPtr
downsampledProxy(const openvdb::GridBase& grid,
                 int factor)
{
    // Averaged distances are no longer a distance field with a band of the same width in voxels;
    // a resample rebuilds one.
    if (isLevelSet(grid)) {
        std::string error;

        return geoResampleVDB(grid, *geoScaledVDBTransform(grid, factor), GeoVDBResampleParams(), &error);
    }
    openvdb::GridBase::Ptr out;
    if (const FloatGrid* f = dynamic_cast<const FloatGrid*>(&grid)) {
        out = downsampled(*f, factor);
    } else if (const Vec3Grid* v = dynamic_cast<const Vec3Grid*>(&grid)) {
        out = downsampled(*v, factor);
    }
    if (out) {
        out->setGridClass(grid.getGridClass());
        out->setName(grid.getName());
        out->setSaveFloatAsHalf(grid.saveFloatAsHalf());
    }

    return out;
}

void
writePrimitiveString(GeoDetailBuilder& builder,
                     const char* name,
                     const std::vector<std::pair<GeoOffset, std::string>>& values)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageString;
    const GeoAttribute* existing = builder.detail().findAttribute(eGeoAttribClassPrimitive, desc.name);
    if (!existing || !(existing->desc() == desc)) {
        builder.addAttribute(eGeoAttribClassPrimitive, desc);
    }
    GeoAttribute* attribute = builder.attributeForWriting(eGeoAttribClassPrimitive, desc.name);
    if (!attribute) {
        return;
    }
    for (const auto& v : values) {
        attribute->setString(std::size_t(v.first), v.second);
    }
}

} // namespace

bool
pyroBakeAddProxy(GeoDetailBuilder& builder,
                 int maxResolution)
{
    std::vector<GeoOffset> originals;
    std::vector<openvdb::CoordBBox> boxes;
    const GeoDetail& detail = builder.detail();
    int longest = 0;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            originals.push_back(prim);
            boxes.push_back(geoVDBGrid(detail, prim)->evalActiveVoxelBoundingBox());
            longest = std::max(longest, longestAxis(boxes.back(), 1));
        }
    });
    if (maxResolution < 1 || longest <= maxResolution) {
        return false;
    }

    // Box-filtered grids only shrink to the coarse cells their bounding box covers, so their
    // factor is exact from the boxes alone.
    int factor = ceilDiv(longest, maxResolution);
    const auto boxesFit = [&](int f) {
        return std::all_of(boxes.begin(), boxes.end(), [&](const openvdb::CoordBBox& box) { return longestAxis(box, f) <= maxResolution; });
    };
    while (!boxesFit(factor)) {
        ++factor;
    }

    // A rebuilt level set keeps its band width in coarse voxels, so only its surface shrinks with
    // the factor: the factor is predicted from the surface extent and the band, then corrected
    // from the band the rebuild actually produced. A limit no wider than the band cannot be met
    // at any factor, and that level set gets no proxy.
    std::vector<GeoVDBGridBaseConstPtr> proxies(originals.size());
    std::vector<std::size_t> levelSets;
    std::vector<int> surfaces(originals.size(), 0);
    std::vector<bool> reachable(originals.size(), true);
    for (std::size_t i = 0; i < originals.size(); ++i) {
        const openvdb::GridBase& grid = *geoVDBGrid(detail, originals[i]);
        if (!isLevelSet(grid) || boxes[i].empty()) {
            continue;
        }
        levelSets.push_back(i);
        const int band = bandVoxels(grid);
        surfaces[i] = std::max(1, longestAxis(boxes[i], 1) - 2 * band);
        const int room = maxResolution - 2 * band - 1;
        if (room < 1) {
            reachable[i] = false;
        } else {
            factor = std::max(factor, ceilDiv(surfaces[i], room));
        }
    }
    const int kMaxLevelSetAttempts = 4;
    for (int attempt = 0; !levelSets.empty() && (attempt < kMaxLevelSetAttempts); ++attempt) {
        int next = factor;
        for (const std::size_t i : levelSets) {
            if (!reachable[i]) {
                proxies[i].reset();
                continue;
            }
            proxies[i] = downsampledProxy(*geoVDBGrid(detail, originals[i]), factor);
            const int extent = proxies[i] ? longestAxis(proxies[i]->evalActiveVoxelBoundingBox(), 1) : 0;
            if (extent <= maxResolution) {
                continue;
            }
            const int band = extent - ceilDiv(surfaces[i], factor);
            const int room = maxResolution - band;
            if ((room < 1) || (factor >= surfaces[i])) {
                reachable[i] = false;
            } else {
                next = std::max(next, std::max(factor + 1, ceilDiv(surfaces[i], room)));
            }
        }
        if ((next == factor) || (attempt + 1 == kMaxLevelSetAttempts)) {
            break;
        }
        factor = next;
    }
    for (const std::size_t i : levelSets) {
        if (proxies[i] && (longestAxis(proxies[i]->evalActiveVoxelBoundingBox(), 1) > maxResolution)) {
            proxies[i].reset();
        }
    }
    for (std::size_t i = 0; i < originals.size(); ++i) {
        if (std::find(levelSets.begin(), levelSets.end(), i) == levelSets.end()) {
            proxies[i] = downsampledProxy(*geoVDBGrid(detail, originals[i]), factor);
        }
    }
    if (std::none_of(proxies.begin(), proxies.end(), [](const GeoVDBGridBaseConstPtr& p) { return bool(p); })) {
        return false;
    }

    const GeoAttribute* pathAttribute = detail.findAttribute(eGeoAttribClassPrimitive, kPyroBakePathAttr);
    const bool readablePath = pathAttribute && (pathAttribute->storage() == eGeoStorageString) && (pathAttribute->tupleSize() == 1) && !pathAttribute->isArray();
    std::vector<std::string> prefixes;
    for (const GeoOffset prim : originals) {
        const std::string base = readablePath ? std::string(pathAttribute->getString(std::size_t(prim))) : std::string();
        prefixes.push_back(base.empty() || base.back() == '/' ? base : base + "/");
    }
    std::vector<std::pair<GeoOffset, std::string>> paths;
    std::vector<std::pair<GeoOffset, std::string>> purposes;
    for (std::size_t i = 0; i < originals.size(); ++i) {
        const GeoOffset prim = originals[i];
        paths.emplace_back(prim, prefixes[i] + "render");
        purposes.emplace_back(prim, "render");
        const GeoVDBGridBaseConstPtr& proxy = proxies[i];
        if (!proxy) {
            continue;
        }
        const GeoOffset point = detail.vertexPoint(detail.primitiveVertices(prim).start);
        const GeoOffset created = geoAppendVDB(builder, point, proxy, geoVDBName(detail, prim));
        paths.emplace_back(created, prefixes[i] + "proxy");
        purposes.emplace_back(created, "proxy");
    }
    writePrimitiveString(builder, kPyroBakePathAttr, paths);
    writePrimitiveString(builder, kPyroBakePurposeAttr, purposes);

    return true;
}

NATRON_NAMESPACE_EXIT
