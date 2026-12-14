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

Vec3Grid::Ptr
boxPass(const Vec3Grid& src,
        int radius,
        int axis)
{
    typedef Vec3Grid::TreeType TreeT;
    TreeT::Ptr tree(new TreeT(src.tree(), openvdb::Vec3s(0.f), openvdb::TopologyCopy()));
    const float norm = 1.f / float(2 * radius + 1);
    openvdb::tree::LeafManager<TreeT> leaves(*tree);
    leaves.foreach ([&src, radius, axis, norm](TreeT::LeafNodeType& leaf, std::size_t /*leafIndex*/) {
        Vec3Grid::ConstAccessor acc = src.getConstAccessor();
        for (auto it = leaf.beginValueOn(); it; ++it) {
            openvdb::Coord ijk = it.getCoord();
            const int centre = ijk[axis];
            openvdb::Vec3s sum(0.f);
            for (int k = -radius; k <= radius; ++k) {
                ijk[axis] = centre + k;
                sum += acc.getValue(ijk);
            }
            it.setValue(sum * norm);
        }
    });
    Vec3Grid::Ptr out = Vec3Grid::create(tree);
    out->setTransform(src.transform().copy());

    return out;
}

// Repeated separable box filters: each iteration widens the active region by the radius so the
// blurred light can reach past the source's own voxels.
Vec3Grid::Ptr
boxBlur(const Vec3Grid& src,
        int radius,
        int iterations,
        const GeoVDBAbortFunc& aborted)
{
    Vec3Grid::Ptr current = src.deepCopy();
    for (int i = 0; i < iterations; ++i) {
        if (aborted && aborted()) {
            return Vec3Grid::Ptr();
        }
        openvdb::tools::dilateActiveValues(current->tree(), radius, openvdb::tools::NN_FACE_EDGE_VERTEX, openvdb::tools::IGNORE_TILES);
        current->tree().voxelizeActiveTiles(true);
        for (int axis = 0; axis < 3; ++axis) {
            current = boxPass(*current, radius, axis);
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

template <typename GridT>
typename GridT::Ptr
downsampled(const GridT& src,
            int factor)
{
    typename GridT::Ptr out = GridT::create(openvdb::zeroVal<typename GridT::ValueType>());
    out->setTransform(geoScaledVDBTransform(src, factor));
    typename GridT::Accessor acc = out->getAccessor();
    const float norm = 1.f / float(factor * factor * factor);
    for (auto it = src.cbeginValueOn(); it; ++it) {
        const openvdb::Coord ijk = it.getCoord();
        const openvdb::Coord k(coarseIndex(ijk.x(), factor), coarseIndex(ijk.y(), factor), coarseIndex(ijk.z(), factor));
        acc.setValueOn(k, acc.getValue(k) + *it * norm);
    }

    return out;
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
        grid = downsampled(*grid, scatter.downsample);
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
        for (int step = 0; step < steps; ++step) {
            const int r = (int)std::lround(radius * std::ldexp(1., step));
            Vec3Grid::Ptr blurred = (r >= 1) ? boxBlur(*grid, r, iterations, aborted) : grid->deepCopy();
            if (!blurred) {
                return Vec3Grid::Ptr();
            }
            if (!sum) {
                sum = Vec3Grid::create(openvdb::Vec3s(0.f));
                sum->setTransform(grid->transform().copy());
            }
            Vec3Grid::Accessor acc = sum->getAccessor();
            for (auto it = blurred->cbeginValueOn(); it; ++it) {
                acc.setValueOn(it.getCoord(), acc.getValue(it.getCoord()) + *it * (float)weight);
            }
            weightSum += weight;
            weight *= scatter.blurStepFalloff;
        }
        if (weightSum > 0.) {
            const float norm = (float)(1. / weightSum);
            for (auto it = sum->beginValueOn(); it; ++it) {
                it.setValue(*it * norm);
            }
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

    if (smoke) {
        const PyroBakeSmoke& sp = params.smoke;
        openvdb::BoolTree mask(false);
        addTopology(mask, *smoke, ref);
        const bool fireDensity = params.bakeFireDensity && (fires[0].intensity || fires[1].intensity);
        if (fireDensity) {
            for (const FireInputs& fi : fires) {
                if (fi.intensity) {
                    addTopology(mask, *fi.intensity, ref);
                }
            }
        }
        struct DensityFn {
            const FloatGrid::ConstPtr& smoke;
            const FireInputs* fires;
            bool fireDensity;
            double scale;
            double fireScale;
            const Transform& ref;
            auto makeLocal() const
            {
                std::vector<FireSampler> samplers;
                if (fireDensity) {
                    for (int f = 0; f < 2; ++f) {
                        if (fires[f].intensity) {
                            samplers.emplace_back(fires[f], ref);
                        }
                    }
                }
                return [s = SpaceSampler<FloatGrid>(smoke, ref), samplers = std::move(samplers), scale = scale, fireScale = fireScale](const openvdb::Coord& ijk) mutable {
                    float d = (float)(s.sample(ijk) * scale);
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
        FloatGrid::Ptr density = gridOver<FloatGrid>(mask, ref, DensityFn { smoke, fires, fireDensity, sp.densityScale, params.fireDensityScale, ref });
        density->setGridClass(openvdb::GRID_FOG_VOLUME);
        result->grids.push_back({ names.smokeVolume, density });
        if (stop()) {
            return fail(error, "aborted");
        }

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

// The grid's extent in coarse voxels along its longest axis once downsampled by @p factor.
int
longestAxis(const openvdb::GridBase& grid,
            int factor)
{
    const openvdb::CoordBBox box = grid.evalActiveVoxelBoundingBox();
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

openvdb::GridBase::Ptr
downsampledProxy(const openvdb::GridBase& grid,
                 int factor)
{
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
    const GeoDetail& detail = builder.detail();
    int longest = 0;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            originals.push_back(prim);
            longest = std::max(longest, longestAxis(*geoVDBGrid(detail, prim), 1));
        }
    });
    if (maxResolution < 1 || longest <= maxResolution) {
        return false;
    }
    int factor = (longest + maxResolution - 1) / maxResolution;
    const auto fits = [&]() {
        return std::all_of(originals.begin(), originals.end(), [&](GeoOffset prim) {
            return longestAxis(*geoVDBGrid(detail, prim), factor) <= maxResolution;
        });
    };
    while (!fits()) {
        ++factor;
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
        const openvdb::GridBase::Ptr proxy = downsampledProxy(*geoVDBGrid(detail, prim), factor);
        if (!proxy) {
            continue;
        }
        const GeoOffset point = detail.vertexPoint(detail.primitiveVertices(prim).start);
        const GeoOffset created = geoAppendVDB(builder, point, GeoVDBGridBaseConstPtr(proxy), geoVDBName(detail, prim));
        paths.emplace_back(created, prefixes[i] + "proxy");
        purposes.emplace_back(created, "proxy");
    }
    writePrimitiveString(builder, kPyroBakePathAttr, paths);
    writePrimitiveString(builder, kPyroBakePurposeAttr, purposes);

    return true;
}

NATRON_NAMESPACE_EXIT
