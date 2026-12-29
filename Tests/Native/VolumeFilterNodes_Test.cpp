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

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/Geo/GeoOpenVDBLevelSetTools.h"

#include "Engine/AppManager.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Sparse/SparseTileFilter.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/VolumeBlur.h"
#include "Engine/Nodes/Geometry/VolumeSharpen.h"

#ifdef NATRON_HAVE_GPU
#include "Native/NativeGpuParity.h"

#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

namespace {

GeoDetail
detailWith(const std::vector<std::pair<std::string, GeoVDBGridBaseConstPtr>>& grids)
{
    GeoDetailBuilder b;
    for (const auto& g : grids) {
        geoAppendVDB(b, g.second, g.first);
    }

    return b.finish();
}

GeoVDBGridBaseConstPtr
findVDB(const GeoDetail& d,
        const std::string& name)
{
    GeoVDBGridBaseConstPtr found;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!found && (d.primitiveType(prim) == eGeoPrimitiveVDB) && (geoVDBName(d, prim) == name)) {
            found = geoVDBGrid(d, prim);
        }
    });

    return found;
}

/** A fog grid, background 0, with @p values at index coordinates, on 0.5 voxels moved by (1, 2, 3). */
openvdb::FloatGrid::Ptr
fog(const std::vector<std::pair<openvdb::Coord, float>>& values)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    openvdb::math::Transform::Ptr xform = openvdb::math::Transform::createLinearTransform(0.5);
    xform->postTranslate(openvdb::Vec3d(1., 2., 3.));
    grid->setTransform(xform);
    for (const auto& v : values) {
        grid->tree().setValue(v.first, v.second);
    }

    return grid;
}

// The blur of a single @p value at @p at, by the separable weights.
double
expectedDelta(const SparseTileBlurSettings& s,
              const openvdb::Coord& at,
              const openvdb::Coord& ijk,
              double value)
{
    double out = value;
    for (int a = 0; a < 3; ++a) {
        const std::vector<float> w = sparseTileFilterWeights(s.kernel, s.radius[static_cast<std::size_t>(a)]);
        const int n = (static_cast<int>(w.size()) - 1) / 2;
        const int d = ijk[a] - at[a];
        out *= (std::abs(d) <= n) ? (double)w[static_cast<std::size_t>(d + n)] : 0.;
    }

    return out;
}

// A size line of /proc/self/status such as "VmHWM: %zu kB", in bytes, or 0 when it cannot be read.
std::size_t
statusBytes(const char* format)
{
    std::FILE* f = std::fopen("/proc/self/status", "r");

    if (!f) {
        return 0;
    }
    char line[256];
    std::size_t kb = 0;
    while (std::fgets(line, sizeof(line), f)) {
        if (std::sscanf(line, format, &kb) == 1) {
            break;
        }
    }
    std::fclose(f);

    return kb * 1024;
}

std::size_t
peakResidentBytes()
{
    return statusBytes("VmHWM: %zu kB");
}

std::size_t
residentBytes()
{
    return statusBytes("VmRSS: %zu kB");
}

// Sets the peak resident set size back to the current one (Linux 4.0 and later); false when the
// kernel refused the write.
bool
resetPeakResident()
{
    std::FILE* f = std::fopen("/proc/self/clear_refs", "w");

    if (!f) {
        return false;
    }
    const bool written = (std::fputs("5", f) >= 0);

    return (std::fclose(f) == 0) && written;
}

float
wave(int i,
     int j,
     int k)
{
    return 0.5f + 0.4f * std::sin(0.37f * (float)i + 0.23f * (float)j) * std::cos(0.19f * (float)k - 0.11f * (float)i);
}

/**
 * Active voxels over x in [-20, 60), y in [-12, 28), z in [-5, 35), more than kGpuRegionMinPixels,
 * so the box crosses tile seams and the origin, less a block of inactive voxels that hold values a
 * filter must read as the background. Every value is positive.
 **/
template <typename GridT, typename ValueFn>
typename GridT::Ptr
seamGrid(const typename GridT::ValueType& background,
         ValueFn value)
{
    geoInitializeOpenVDB();
    typename GridT::Ptr grid = GridT::create(background);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    typename GridT::Accessor acc = grid->getAccessor();
    for (int i = -20; i < 60; ++i) {
        for (int j = -12; j < 28; ++j) {
            for (int k = -5; k < 35; ++k) {
                const openvdb::Coord ijk(i, j, k);
                const bool hole = (i >= 10) && (i < 18) && (j >= 0) && (j < 8) && (k >= 8) && (k < 16);
                if (hole) {
                    acc.setValueOff(ijk, value(i, j, k));
                } else {
                    acc.setValue(ijk, value(i, j, k));
                }
            }
        }
    }

    return grid;
}

openvdb::FloatGrid::Ptr
seamFloat()
{
    return seamGrid<openvdb::FloatGrid>(0.f, [](int i, int j, int k) { return wave(i, j, k); });
}

openvdb::DoubleGrid::Ptr
seamDouble()
{
    return seamGrid<openvdb::DoubleGrid>(0., [](int i, int j, int k) { return 2. * (double)wave(k, i, j); });
}

openvdb::Vec3fGrid::Ptr
seamVector()
{
    return seamGrid<openvdb::Vec3fGrid>(openvdb::Vec3f(0.f), [](int i, int j, int k) {
        return openvdb::Vec3f(wave(i, j, k), wave(j, k, i), 3.f * wave(k, i, j));
    });
}

#ifdef NATRON_HAVE_GPU
template <typename T>
double
valueRelative(const T& a,
              const T& b)
{
    const double x = (double)a;
    const double y = (double)b;

    return std::abs(x - y) / std::max({ std::abs(x), std::abs(y), 1e-3 });
}

double
valueRelative(const openvdb::Vec3f& a,
              const openvdb::Vec3f& b)
{
    return std::max({ valueRelative(a[0], b[0]), valueRelative(a[1], b[1]), valueRelative(a[2], b[2]) });
}

// The grids named @p name of @p cpu and @p device have the same active voxels and values within 1e-5
// of each other, relative to the larger and at least 1e-3.
template <typename GridT>
void
expectGridsMatch(const GeoDetail& cpu,
                 const GeoDetail& device,
                 const std::string& name,
                 const std::string& label)
{
    const typename GridT::ConstPtr c = openvdb::gridConstPtrCast<GridT>(findVDB(cpu, name));
    const typename GridT::ConstPtr g = openvdb::gridConstPtrCast<GridT>(findVDB(device, name));
    ASSERT_TRUE(c != nullptr) << label << " " << name;
    ASSERT_TRUE(g != nullptr) << label << " " << name;
    EXPECT_EQ(c->activeVoxelCount(), g->activeVoxelCount()) << label << " " << name;
    typename GridT::ConstAccessor acc = g->getConstAccessor();
    std::size_t missing = 0;
    double worst = 0.;
    for (auto it = c->cbeginValueOn(); it; ++it) {
        if (!acc.isValueOn(it.getCoord())) {
            ++missing;
            continue;
        }
        worst = std::max(worst, valueRelative(*it, acc.getValue(it.getCoord())));
    }
    EXPECT_EQ(missing, 0u) << label << " " << name;
    EXPECT_LT(worst, 1e-5) << label << " " << name;
}

GeoDetail
filtered(const GeoDetail& input,
         const VolumeFilterParams& params,
         const VolumeSharpenParams* sharpen,
         const GeoDetail* mask,
         const VolumeFilterExec& exec,
         VDBNotes* notes)
{
    GeoDetailBuilder b(input);
    std::string error;
    const bool ok = sharpen ? VolumeSharpen::apply(b, *sharpen, mask, notes, &error, exec)
                            : VolumeBlur::apply(b, params, mask, notes, &error, exec);
    EXPECT_TRUE(ok) << error;

    return b.finish();
}

// Filters @p input on the CPU and on @p runtime and compares density, heat and vel.
void
expectGpuMatchesCpu(gpu::GpuRuntime& runtime,
                    const GeoDetail& input,
                    const VolumeFilterParams& params,
                    const VolumeSharpenParams* sharpen,
                    const GeoDetail* mask,
                    bool anySize,
                    const std::string& label)
{
    const GeoDetail cpu = filtered(input, params, sharpen, mask, VolumeFilterExec(), nullptr);
    VolumeFilterExec exec;
    exec.runtime = &runtime;
    exec.useGpu = anySize ? eVolumeFilterUseGpuOn : eVolumeFilterUseGpuAuto;
    VDBNotes notes;
    const GeoDetail onGpu = filtered(input, params, sharpen, mask, exec, &notes);
    // A grid that fell back to the CPU leaves a note, and would match without testing the GPU.
    EXPECT_TRUE(notes.warnings.empty()) << label << ": " << (notes.warnings.empty() ? std::string() : notes.warnings.front());
    EXPECT_TRUE(notes.info.empty()) << label << ": " << (notes.info.empty() ? std::string() : notes.info.front());
    if (findVDB(input, "density")) {
        expectGridsMatch<openvdb::FloatGrid>(cpu, onGpu, "density", label);
    }
    if (findVDB(input, "heat")) {
        expectGridsMatch<openvdb::DoubleGrid>(cpu, onGpu, "heat", label);
    }
    if (findVDB(input, "vel")) {
        expectGridsMatch<openvdb::Vec3fGrid>(cpu, onGpu, "vel", label);
    }
}

GeoDetail
seamMask()
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr mask = openvdb::FloatGrid::create(0.f);
    mask->fill(openvdb::CoordBBox(openvdb::Coord(5, -20, -20), openvdb::Coord(70, 40, 40)), 0.7f, true);

    return detailWith({ { "mask", mask } });
}
#endif // NATRON_HAVE_GPU

} // anonymous namespace

TEST(VolumeFilterNodesTest, BlurKeepsTheGridMetadata)
{
    const openvdb::FloatGrid::Ptr density = fog({ { openvdb::Coord(3, 4, 5), 2.f } });
    // geoAppendVDB only sets the primitive's name attribute, so the grid's own name is set here.
    density->setName("density");
    density->insertMeta("source", openvdb::StringMetadata("sim"));
    const GeoDetail input = detailWith({ { "density", density } });
    VolumeFilterParams params;
    GeoDetailBuilder b(input);
    std::string error;
    ASSERT_TRUE(VolumeBlur::apply(b, params, nullptr, nullptr, &error)) << error;
    const GeoVDBGridBaseConstPtr out = findVDB(b.finish(), "density");
    ASSERT_NE(out, nullptr);
    EXPECT_NE(out, GeoVDBGridBaseConstPtr(density));
    EXPECT_TRUE(out->isType<openvdb::FloatGrid>());
    EXPECT_EQ(out->getName(), "density");
    EXPECT_EQ(out->getGridClass(), openvdb::GRID_FOG_VOLUME);
    EXPECT_TRUE(out->transform() == density->transform());
    const openvdb::StringMetadata::ConstPtr source = out->getMetadata<openvdb::StringMetadata>("source");
    ASSERT_NE(source, nullptr);
    EXPECT_EQ(source->value(), "sim");
}

TEST(VolumeFilterNodesTest, BlurValuesMatchTheKernelAcrossTileSeams)
{
    const openvdb::Coord at(3, 4, 5);
    for (SparseTileFilterKernel kernel : { SparseTileFilterKernel::eBox, SparseTileFilterKernel::eGaussian }) {
        VolumeFilterParams params;
        params.kernel = kernel;
        params.radius = 5.;
        GeoDetailBuilder b(detailWith({ { "density", fog({ { at, 2.f } }) } }));
        std::string error;
        ASSERT_TRUE(VolumeBlur::apply(b, params, nullptr, nullptr, &error)) << error;
        const openvdb::FloatGrid::ConstPtr out = openvdb::gridConstPtrCast<openvdb::FloatGrid>(findVDB(b.finish(), "density"));
        ASSERT_NE(out, nullptr);
        SparseTileBlurSettings s;
        s.kernel = kernel;
        s.radius = { 5., 5., 5. };
        const openvdb::FloatGrid::ConstAccessor acc = out->getConstAccessor();
        double total = 0.;
        for (int i = -3; i <= 9; ++i) {
            for (int j = -2; j <= 10; ++j) {
                for (int k = -1; k <= 11; ++k) {
                    const openvdb::Coord ijk(i, j, k);
                    ASSERT_NEAR(acc.getValue(ijk), expectedDelta(s, at, ijk, 2.), 1e-6) << i << " " << j << " " << k;
                    total += acc.getValue(ijk);
                }
            }
        }
        EXPECT_NEAR(total, 2., 1e-4);
    }
}

TEST(VolumeFilterNodesTest, AWorldRadiusIsDividedByTheVoxelSize)
{
    const openvdb::Coord at(3, 4, 5);
    VolumeFilterParams voxels;
    voxels.radius = 2.;
    VolumeFilterParams world = voxels;
    world.radius = 1.;
    world.radiusUnits = eVolumeFilterRadiusUnitsWorld;
    GeoDetailBuilder a(detailWith({ { "density", fog({ { at, 2.f } }) } }));
    GeoDetailBuilder b(detailWith({ { "density", fog({ { at, 2.f } }) } }));
    std::string error;
    ASSERT_TRUE(VolumeBlur::apply(a, voxels, nullptr, nullptr, &error)) << error;
    ASSERT_TRUE(VolumeBlur::apply(b, world, nullptr, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr x = openvdb::gridConstPtrCast<openvdb::FloatGrid>(findVDB(a.finish(), "density"));
    const openvdb::FloatGrid::ConstPtr y = openvdb::gridConstPtrCast<openvdb::FloatGrid>(findVDB(b.finish(), "density"));
    ASSERT_NE(x, nullptr);
    ASSERT_NE(y, nullptr);
    for (int d = -3; d <= 3; ++d) {
        const openvdb::Coord ijk(3 + d, 4, 5 - d);
        EXPECT_EQ(x->tree().getValue(ijk), y->tree().getValue(ijk));
    }
    EXPECT_GT(x->tree().getValue(openvdb::Coord(5, 4, 5)), 0.f);
}

TEST(VolumeFilterNodesTest, VectorAndDoubleGridsKeepTheirTypes)
{
    geoInitializeOpenVDB();
    const openvdb::Coord at(3, 4, 5);
    openvdb::Vec3fGrid::Ptr vel = openvdb::Vec3fGrid::create(openvdb::Vec3f(0.f));
    vel->tree().setValue(at, openvdb::Vec3f(1.f, 2.f, -3.f));
    openvdb::DoubleGrid::Ptr heat = openvdb::DoubleGrid::create(0.);
    heat->tree().setValue(at, 4.);
    VolumeFilterParams params;
    params.kernel = SparseTileFilterKernel::eBox;
    GeoDetailBuilder b(detailWith({ { "vel", vel }, { "heat", heat } }));
    std::string error;
    ASSERT_TRUE(VolumeBlur::apply(b, params, nullptr, nullptr, &error)) << error;
    const GeoDetail out = b.finish();
    const openvdb::Vec3fGrid::ConstPtr v = openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(findVDB(out, "vel"));
    const openvdb::DoubleGrid::ConstPtr h = openvdb::gridConstPtrCast<openvdb::DoubleGrid>(findVDB(out, "heat"));
    ASSERT_NE(v, nullptr);
    ASSERT_NE(h, nullptr);
    const openvdb::Coord near(4, 3, 5);
    const openvdb::Vec3f got = v->tree().getValue(near);
    EXPECT_NEAR(got.x(), 1. / 27., 1e-6);
    EXPECT_NEAR(got.y(), 2. / 27., 1e-6);
    EXPECT_NEAR(got.z(), -3. / 27., 1e-6);
    EXPECT_NEAR(h->tree().getValue(near), 4. / 27., 1e-6);
}

TEST(VolumeFilterNodesTest, LevelSetsAreRefusedWithAMessage)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr surface = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.f, openvdb::Vec3f(0.f), 0.1f);
    const GeoDetail input = detailWith({ { "surface", surface } });
    std::string error;

    VolumeFilterParams params;
    GeoDetailBuilder b(input);
    VDBNotes notes;
    ASSERT_TRUE(VolumeBlur::apply(b, params, nullptr, &notes, &error)) << error;
    EXPECT_EQ(findVDB(b.finish(), "surface"), GeoVDBGridBaseConstPtr(surface));
    EXPECT_TRUE(notes.warnings.empty());
    ASSERT_EQ(notes.info.size(), 1u);
    EXPECT_NE(notes.info[0].find("VDBSmoothSDF"), std::string::npos) << notes.info[0];

    params.group = "surface";
    GeoDetailBuilder c(input);
    VDBNotes named;
    ASSERT_TRUE(VolumeBlur::apply(c, params, nullptr, &named, &error)) << error;
    ASSERT_EQ(named.warnings.size(), 1u);
    EXPECT_NE(named.warnings[0].find("VDBSmoothSDF"), std::string::npos) << named.warnings[0];

    VolumeSharpenParams sharpen;
    sharpen.filter.group = "surface";
    GeoDetailBuilder d(input);
    VDBNotes sharpened;
    ASSERT_TRUE(VolumeSharpen::apply(d, sharpen, nullptr, &sharpened, &error)) << error;
    EXPECT_EQ(findVDB(d.finish(), "surface"), GeoVDBGridBaseConstPtr(surface));
    EXPECT_EQ(sharpened.warnings.size(), 1u);
}

TEST(VolumeFilterNodesTest, SharpenRaisesContrastAndKeepsTheActiveVoxels)
{
    std::vector<std::pair<openvdb::Coord, float>> values;
    for (int i = 0; i < 20; ++i) {
        for (int j = 0; j < 4; ++j) {
            for (int k = 0; k < 4; ++k) {
                values.push_back({ openvdb::Coord(i, j, k), (i < 10) ? 0.25f : 1.f });
            }
        }
    }
    const openvdb::FloatGrid::Ptr density = fog(values);
    VolumeSharpenParams params;
    params.filter.kernel = SparseTileFilterKernel::eBox;
    params.filter.radius = 1.;
    GeoDetailBuilder b(detailWith({ { "density", density } }));
    std::string error;
    ASSERT_TRUE(VolumeSharpen::apply(b, params, nullptr, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr out = openvdb::gridConstPtrCast<openvdb::FloatGrid>(findVDB(b.finish(), "density"));
    ASSERT_NE(out, nullptr);
    EXPECT_NEAR(out->tree().getValue(openvdb::Coord(5, 1, 1)), 0.25, 1e-6);
    EXPECT_NEAR(out->tree().getValue(openvdb::Coord(15, 1, 1)), 1., 1e-6);
    EXPECT_LT(out->tree().getValue(openvdb::Coord(9, 1, 1)), 0.25f);
    EXPECT_GT(out->tree().getValue(openvdb::Coord(10, 1, 1)), 1.f);
    EXPECT_EQ(out->tree().getValue(openvdb::Coord(5, 1, 8)), 0.f);
    EXPECT_FALSE(out->tree().isValueOn(openvdb::Coord(5, 1, 8)));

    params.amount = std::nan("");
    GeoDetailBuilder c(detailWith({ { "density", density } }));
    EXPECT_FALSE(VolumeSharpen::apply(c, params, nullptr, nullptr, &error));
}

TEST(VolumeFilterNodesTest, SettingsThatFilterNothingLeaveTheGridsUntouched)
{
    geoInitializeOpenVDB();
    openvdb::DoubleGrid::Ptr heat = openvdb::DoubleGrid::create(0.);
    heat->tree().setValue(openvdb::Coord(3, 4, 5), 0.1);
    heat->tree().setValue(openvdb::Coord(4, 4, 5), 0.);
    const GeoDetail input = detailWith({ { "heat", heat } });
    std::string error;

    VolumeFilterParams zeroRadius;
    zeroRadius.radius = 0.;
    VolumeFilterParams zeroIterations;
    zeroIterations.iterations = 0;
    for (const VolumeFilterParams& params : { zeroRadius, zeroIterations }) {
        GeoDetailBuilder b(input);
        ASSERT_TRUE(VolumeBlur::apply(b, params, nullptr, nullptr, &error)) << error;
        EXPECT_EQ(findVDB(b.finish(), "heat"), GeoVDBGridBaseConstPtr(heat));
        VolumeSharpenParams sharpen;
        sharpen.filter = params;
        GeoDetailBuilder c(input);
        ASSERT_TRUE(VolumeSharpen::apply(c, sharpen, nullptr, nullptr, &error)) << error;
        EXPECT_EQ(findVDB(c.finish(), "heat"), GeoVDBGridBaseConstPtr(heat));
    }

    VolumeSharpenParams zeroAmount;
    zeroAmount.amount = 0.;
    GeoDetailBuilder d(input);
    ASSERT_TRUE(VolumeSharpen::apply(d, zeroAmount, nullptr, nullptr, &error)) << error;
    const GeoVDBGridBaseConstPtr out = findVDB(d.finish(), "heat");
    EXPECT_EQ(out, GeoVDBGridBaseConstPtr(heat));
    const openvdb::DoubleGrid::ConstPtr kept = openvdb::gridConstPtrCast<openvdb::DoubleGrid>(out);
    ASSERT_NE(kept, nullptr);
    EXPECT_EQ(kept->tree().getValue(openvdb::Coord(3, 4, 5)), 0.1);
    EXPECT_TRUE(kept->tree().isValueOn(openvdb::Coord(4, 4, 5)));
}

TEST(VolumeFilterNodesTest, TheInputsActiveVoxelsAreKeptAndInactiveValuesIgnored)
{
    const openvdb::Coord data(3, 3, 3);
    const openvdb::Coord inactiveNear(3, 3, 4);
    const openvdb::Coord activeBackground(20, 20, 20);
    const openvdb::Coord inactiveFar(40, 40, 40);
    const openvdb::FloatGrid::Ptr density = fog({ { data, 1.f }, { activeBackground, 0.f } });
    density->tree().setValueOff(inactiveNear, 5.f);
    density->tree().setValueOff(inactiveFar, 5.f);
    ASSERT_TRUE(density->tree().isValueOn(activeBackground));
    std::string error;

    VolumeFilterParams blur;
    blur.kernel = SparseTileFilterKernel::eBox;
    GeoDetailBuilder b(detailWith({ { "density", density } }));
    ASSERT_TRUE(VolumeBlur::apply(b, blur, nullptr, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr blurred = openvdb::gridConstPtrCast<openvdb::FloatGrid>(findVDB(b.finish(), "density"));
    ASSERT_NE(blurred, nullptr);
    EXPECT_NEAR(blurred->tree().getValue(data), 1. / 27., 1e-6);
    EXPECT_NEAR(blurred->tree().getValue(inactiveNear), 1. / 27., 1e-6);
    EXPECT_TRUE(blurred->tree().isValueOn(inactiveNear));
    EXPECT_TRUE(blurred->tree().isValueOn(openvdb::Coord(4, 4, 4)));
    EXPECT_TRUE(blurred->tree().isValueOn(activeBackground));
    EXPECT_EQ(blurred->tree().getValue(activeBackground), 0.f);
    EXPECT_FALSE(blurred->tree().isValueOn(inactiveFar));
    EXPECT_EQ(blurred->tree().getValue(inactiveFar), 5.f);
    EXPECT_FALSE(blurred->tree().isValueOn(openvdb::Coord(41, 40, 40)));

    VolumeSharpenParams sharpen;
    sharpen.filter.kernel = SparseTileFilterKernel::eBox;
    GeoDetailBuilder c(detailWith({ { "density", density } }));
    ASSERT_TRUE(VolumeSharpen::apply(c, sharpen, nullptr, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr sharpened = openvdb::gridConstPtrCast<openvdb::FloatGrid>(findVDB(c.finish(), "density"));
    ASSERT_NE(sharpened, nullptr);
    EXPECT_NEAR(sharpened->tree().getValue(data), 2. - 1. / 27., 1e-6);
    EXPECT_FALSE(sharpened->tree().isValueOn(inactiveNear));
    EXPECT_FALSE(sharpened->tree().isValueOn(openvdb::Coord(4, 4, 4)));
    EXPECT_TRUE(sharpened->tree().isValueOn(activeBackground));
    EXPECT_EQ(sharpened->tree().getValue(activeBackground), 0.f);
    EXPECT_FALSE(sharpened->tree().isValueOn(inactiveFar));
    EXPECT_EQ(sharpened->tree().getValue(inactiveFar), 5.f);
    EXPECT_EQ(sharpened->tree().activeVoxelCount(), density->tree().activeVoxelCount());
}

TEST(VolumeFilterNodesTest, TheAlphaMaskLimitsTheBlur)
{
    const openvdb::FloatGrid::Ptr density = fog({ { openvdb::Coord(3, 4, 5), 2.f }, { openvdb::Coord(30, 4, 5), 2.f } });
    const openvdb::FloatGrid::Ptr mask = fog({});
    mask->fill(openvdb::CoordBBox(openvdb::Coord(20, -10, -10), openvdb::Coord(40, 20, 20)), 1.f, true);
    const GeoDetail maskDetail = detailWith({ { "mask", mask } });
    VolumeFilterParams params;
    params.kernel = SparseTileFilterKernel::eBox;
    params.useAlphaMask = true;
    params.alphaMask = "mask";
    GeoDetailBuilder b(detailWith({ { "density", density } }));
    std::string error;
    VDBNotes notes;
    ASSERT_TRUE(VolumeBlur::apply(b, params, &maskDetail, &notes, &error)) << error;
    EXPECT_TRUE(notes.warnings.empty());
    const openvdb::FloatGrid::ConstPtr out = openvdb::gridConstPtrCast<openvdb::FloatGrid>(findVDB(b.finish(), "density"));
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(out->tree().getValue(openvdb::Coord(3, 4, 5)), 2.f);
    EXPECT_EQ(out->tree().getValue(openvdb::Coord(4, 4, 5)), 0.f);
    EXPECT_NEAR(out->tree().getValue(openvdb::Coord(30, 4, 5)), 2. / 27., 1e-6);
    EXPECT_NEAR(out->tree().getValue(openvdb::Coord(31, 4, 5)), 2. / 27., 1e-6);

    params.minMaskCutoff = 1.;
    GeoDetailBuilder c(detailWith({ { "density", density } }));
    EXPECT_FALSE(VolumeBlur::apply(c, params, &maskDetail, nullptr, &error));
}

TEST(VolumeFilterNodesTest, EmptyGridsAndOtherTypesPassThrough)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr empty = fog({});
    openvdb::Int32Grid::Ptr ids = openvdb::Int32Grid::create(0);
    ids->tree().setValue(openvdb::Coord(0, 0, 0), 7);
    const GeoDetail input = detailWith({ { "empty", empty }, { "ids", ids } });
    VolumeFilterParams params;
    GeoDetailBuilder b(input);
    VDBNotes notes;
    std::string error;
    ASSERT_TRUE(VolumeBlur::apply(b, params, nullptr, &notes, &error)) << error;
    const GeoDetail out = b.finish();
    EXPECT_EQ(findVDB(out, "empty"), GeoVDBGridBaseConstPtr(empty));
    EXPECT_EQ(findVDB(out, "ids"), GeoVDBGridBaseConstPtr(ids));
    EXPECT_EQ(notes.info.size(), 1u);

    params.radius = -1.;
    GeoDetailBuilder c(input);
    EXPECT_FALSE(VolumeBlur::apply(c, params, nullptr, nullptr, &error));
}

TEST(VolumeFilterNodesTest, BlurPeakMemoryIsAboutOneCopy)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr density = openvdb::FloatGrid::create(0.f);
    density->setGridClass(openvdb::GRID_FOG_VOLUME);
    density->setName("density");
    const int side = 320;
    density->tree().fill(openvdb::CoordBBox(openvdb::Coord(0), openvdb::Coord(side - 1)), 1.f, true);
    density->tree().voxelizeActiveTiles(true);
    const std::size_t gridBytes = static_cast<std::size_t>(density->memUsage());
    ASSERT_GT(gridBytes, std::size_t(120) << 20);
    const GeoDetail input = detailWith({ { "density", density } });

    VolumeFilterParams params;
    params.radius = 1.;
    std::string error;
    GeoDetailBuilder b(input);
    ASSERT_TRUE(resetPeakResident()) << "/proc/self/clear_refs does not reset the peak resident size here";
    const std::size_t resident = residentBytes();
    const std::size_t before = peakResidentBytes();
    ASSERT_GT(resident, 0u) << "VmRSS is unreadable";
    ASSERT_GT(before, 0u) << "VmHWM is unreadable";
    // A peak left far above the resident size means the reset was ignored, and growth measured
    // over it would hide what the filter allocates.
    ASSERT_LE(before, resident + (gridBytes >> 4)) << "VmHWM " << (before >> 20) << " MB stayed above VmRSS " << (resident >> 20)
                                                   << " MB after clear_refs, so the peak cannot be measured";
    ASSERT_TRUE(VolumeBlur::apply(b, params, nullptr, nullptr, &error)) << error;
    const std::size_t peak = peakResidentBytes();
    ASSERT_GE(peak, before);
    const std::size_t growth = peak - before;
    const double ratio = double(growth) / double(gridBytes);
    std::cout << "[ peak     ] VolumeBlur peak growth " << (growth >> 20) << " MB over a " << (gridBytes >> 20)
              << " MB grid, " << ratio << "x" << std::endl;
    RecordProperty("peak_growth_ratio", std::to_string(ratio));
    // The tile field alone holds as many floats as the grid, so less growth than half the grid
    // means the measurement missed the filter's allocations.
    ASSERT_GE(growth, gridBytes / 2) << "measured growth " << (growth >> 20) << " MB is too small to be real";
    EXPECT_LE(ratio, 2.6) << "peak growth ratio " << ratio;

    const GeoDetail out = b.finish();
    const openvdb::FloatGrid::ConstPtr blurred = openvdb::gridConstPtrCast<openvdb::FloatGrid>(findVDB(out, "density"));
    ASSERT_TRUE(blurred != nullptr);
    EXPECT_NEAR(blurred->tree().getValue(openvdb::Coord(side / 2)), 1.f, 1e-5);
    EXPECT_TRUE(blurred->tree().isValueOn(openvdb::Coord(-1, side / 2, side / 2)));
    EXPECT_GT(blurred->tree().getValue(openvdb::Coord(-1, side / 2, side / 2)), 0.f);
}

TEST(VolumeFilterNodesTest, CpuAbortReplacesNothing)
{
    const openvdb::FloatGrid::Ptr a = fog({ { openvdb::Coord(3, 4, 5), 2.f }, { openvdb::Coord(20, 4, 5), 1.f } });
    const openvdb::FloatGrid::Ptr c = fog({ { openvdb::Coord(-9, 0, 2), 3.f } });
    const GeoDetail input = detailWith({ { "a", a }, { "c", c } });
    VolumeFilterParams params;
    params.radius = 2.;

    VolumeFilterExec always;
    always.aborted = [] { return true; };
    GeoDetailBuilder first(input);
    std::string error;
    EXPECT_FALSE(VolumeBlur::apply(first, params, nullptr, nullptr, &error, always));
    EXPECT_EQ(error, "aborted");
    const GeoDetail firstOut = first.finish();
    EXPECT_EQ(findVDB(firstOut, "a"), GeoVDBGridBaseConstPtr(a));
    EXPECT_EQ(findVDB(firstOut, "c"), GeoVDBGridBaseConstPtr(c));

    // Every check up to the last, which comes after "a" was filtered and while "c" is, stops it.
    bool finished = false;
    int failures = 0;
    for (int limit = 0; (limit < 100000) && !finished; ++limit) {
        int calls = 0;
        VolumeFilterExec midway;
        midway.aborted = [&] { return ++calls > limit; };
        GeoDetailBuilder second(input);
        error.clear();
        finished = VolumeBlur::apply(second, params, nullptr, nullptr, &error, midway);
        const GeoDetail secondOut = second.finish();
        if (finished) {
            EXPECT_NE(findVDB(secondOut, "a"), GeoVDBGridBaseConstPtr(a)) << limit;
            EXPECT_NE(findVDB(secondOut, "c"), GeoVDBGridBaseConstPtr(c)) << limit;
            break;
        }
        ++failures;
        EXPECT_EQ(error, "aborted") << limit;
        EXPECT_EQ(findVDB(secondOut, "a"), GeoVDBGridBaseConstPtr(a)) << limit;
        EXPECT_EQ(findVDB(secondOut, "c"), GeoVDBGridBaseConstPtr(c)) << limit;
    }
    EXPECT_TRUE(finished);
    // The first two checks come before any grid, so more failures than that reached the grids.
    EXPECT_GT(failures, 2);

    VolumeSharpenParams sharpen;
    sharpen.filter = params;
    GeoDetailBuilder third(input);
    error.clear();
    EXPECT_FALSE(VolumeSharpen::apply(third, sharpen, nullptr, nullptr, &error, always));
    EXPECT_EQ(error, "aborted");
    const GeoDetail thirdOut = third.finish();
    EXPECT_EQ(findVDB(thirdOut, "a"), GeoVDBGridBaseConstPtr(a));

    VolumeFilterExec never;
    never.aborted = [] { return false; };
    GeoDetailBuilder fourth(input);
    EXPECT_TRUE(VolumeBlur::apply(fourth, params, nullptr, nullptr, &error, never)) << error;
    GeoDetailBuilder fifth(input);
    EXPECT_TRUE(VolumeBlur::apply(fifth, params, nullptr, nullptr, &error)) << error;
    const GeoDetail fourthOut = fourth.finish();
    const GeoDetail fifthOut = fifth.finish();
    const openvdb::FloatGrid::ConstPtr polled = openvdb::gridConstPtrCast<openvdb::FloatGrid>(findVDB(fourthOut, "a"));
    const openvdb::FloatGrid::ConstPtr plain = openvdb::gridConstPtrCast<openvdb::FloatGrid>(findVDB(fifthOut, "a"));
    ASSERT_TRUE(polled != nullptr);
    ASSERT_TRUE(plain != nullptr);
    EXPECT_NE(polled, openvdb::FloatGrid::ConstPtr(a));
    EXPECT_EQ(polled->activeVoxelCount(), plain->activeVoxelCount());
    for (auto it = plain->cbeginValueOn(); it; ++it) {
        EXPECT_EQ(polled->tree().getValue(it.getCoord()), *it);
    }
}

TEST(VolumeFilterNodesTest, GpuBlurMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    gpu::GpuRuntime& runtime = rt->runtime();
    const GeoDetail input = detailWith({ { "density", seamFloat() }, { "heat", seamDouble() }, { "vel", seamVector() } });

    VolumeFilterParams box;
    box.kernel = SparseTileFilterKernel::eBox;
    box.radius = 2.5;
    expectGpuMatchesCpu(runtime, input, box, nullptr, nullptr, false, "box");

    VolumeFilterParams gaussian;
    gaussian.kernel = SparseTileFilterKernel::eGaussian;
    gaussian.radius = 3.;
    gaussian.iterations = 2;
    expectGpuMatchesCpu(runtime, input, gaussian, nullptr, nullptr, false, "gaussian x2");

    const GeoDetail mask = seamMask();
    VolumeFilterParams masked = gaussian;
    masked.useAlphaMask = true;
    masked.alphaMask = "mask";
    masked.maxMaskCutoff = 0.9;
    expectGpuMatchesCpu(runtime, input, masked, nullptr, &mask, false, "masked");

    const GeoDetail small = detailWith({ { "density", fog({ { openvdb::Coord(3, 4, 5), 2.f }, { openvdb::Coord(9, 4, 5), 1.f } }) } });
    expectGpuMatchesCpu(runtime, small, box, nullptr, nullptr, true, "small grid, any size");
#endif
}

TEST(VolumeFilterNodesTest, GpuSharpenMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    gpu::GpuRuntime& runtime = rt->runtime();
    const GeoDetail input = detailWith({ { "density", seamFloat() }, { "heat", seamDouble() }, { "vel", seamVector() } });

    VolumeSharpenParams plain;
    plain.filter.kernel = SparseTileFilterKernel::eGaussian;
    plain.filter.radius = 2.;
    plain.amount = 0.8;
    expectGpuMatchesCpu(runtime, input, plain.filter, &plain, nullptr, false, "sharpen");

    VolumeSharpenParams gated = plain;
    gated.filter.kernel = SparseTileFilterKernel::eBox;
    gated.filter.iterations = 2;
    gated.threshold = 0.02;
    expectGpuMatchesCpu(runtime, input, gated.filter, &gated, nullptr, false, "sharpen with threshold");

    const GeoDetail mask = seamMask();
    VolumeSharpenParams masked = plain;
    masked.filter.useAlphaMask = true;
    masked.filter.alphaMask = "mask";
    masked.filter.maxMaskCutoff = 0.9;
    expectGpuMatchesCpu(runtime, input, masked.filter, &masked, &mask, false, "masked sharpen");
#endif
}

TEST(VolumeFilterNodesTest, GpuAbortReplacesNothing)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    gpu::GpuRuntime& runtime = rt->runtime();
    const GeoVDBGridBaseConstPtr density = seamFloat();
    const GeoVDBGridBaseConstPtr vel = seamVector();
    const GeoDetail input = detailWith({ { "density", density }, { "vel", vel } });
    VolumeFilterParams params;
    params.radius = 2.;
    params.iterations = 2;
    VolumeSharpenParams sharpen;
    sharpen.filter = params;

    // Filters with an abort check that stops at check limit + 1 (never when limit is negative).
    // busy gets, per check, whether device buffers were live then; fired whether the run reached
    // check limit + 1, and stoppedOnGpu whether device buffers were live when it stopped.
    const auto run = [&](const VolumeSharpenParams* sharpening,
                         int limit,
                         VDBNotes* notes,
                         std::vector<char>* busy,
                         bool* fired,
                         bool* stoppedOnGpu,
                         std::string* error,
                         GeoDetail* out) -> bool {
        const std::uint64_t liveBefore = runtime.pool().stats().liveBytes;
        int calls = 0;
        VolumeFilterExec exec;
        exec.runtime = &runtime;
        exec.aborted = [&] {
            const bool live = runtime.pool().stats().liveBytes > liveBefore;
            if (busy) {
                busy->push_back(live ? 1 : 0);
            }
            if ((limit >= 0) && (++calls > limit)) {
                if (!*fired) {
                    *stoppedOnGpu = live;
                }
                *fired = true;

                return true;
            }

            return false;
        };
        GeoDetailBuilder b(input);
        const bool ok = sharpening ? VolumeSharpen::apply(b, *sharpening, nullptr, notes, error, exec)
                                   : VolumeBlur::apply(b, params, nullptr, notes, error, exec);
        *out = b.finish();
        if (!ok) {
            // A stop while waiting on a submit leaves that command buffer running, and what it uses goes back to
            // the pool only once it has finished and been reaped.
            runtime.device().finishRetiring();
        }
        EXPECT_EQ(liveBefore, runtime.pool().stats().liveBytes) << "device buffers left behind, limit " << limit;

        return ok;
    };

    const VolumeSharpenParams* const modes[] = { nullptr, &sharpen };
    for (const VolumeSharpenParams* mode : modes) {
        const std::string label = mode ? "sharpen" : "blur";
        // A run never stopped shows which checks come while the GPU holds a grid; with no fallback
        // note, both grids went to the GPU.
        std::vector<char> busy;
        VDBNotes notes;
        bool unusedFired = false;
        bool unused = false;
        std::string error;
        GeoDetail out;
        ASSERT_TRUE(run(mode, -1, &notes, &busy, &unusedFired, &unused, &error, &out)) << label << ": " << error;
        EXPECT_TRUE(notes.warnings.empty()) << label << ": " << (notes.warnings.empty() ? std::string() : notes.warnings.front());
        EXPECT_TRUE(notes.info.empty()) << label << ": " << (notes.info.empty() ? std::string() : notes.info.front());
        EXPECT_NE(findVDB(out, "density"), density) << label;
        EXPECT_NE(findVDB(out, "vel"), vel) << label;

        std::vector<int> onGpu;
        for (std::size_t i = 0; i < busy.size(); ++i) {
            if (busy[i]) {
                onGpu.push_back(static_cast<int>(i));
            }
        }
        ASSERT_FALSE(onGpu.empty()) << label << ": no abort check came while the GPU held a grid";
        // Waiting on a submit polls an unknown number of times, so only a spread of them is tried, and a run
        // that polls fewer times than the one above may finish before its limit.
        std::vector<int> limits;
        const std::size_t step = std::max<std::size_t>(1, onGpu.size() / 32);
        for (std::size_t i = 0; i < onGpu.size(); i += step) {
            limits.push_back(onGpu[i]);
        }
        limits.push_back(0);
        limits.push_back(static_cast<int>(busy.size()) - 1);

        int stoppedOnGpuCount = 0;
        for (int limit : limits) {
            bool fired = false;
            bool stoppedOnGpu = false;
            std::string abortError;
            GeoDetail aborted;
            const bool ok = run(mode, limit, nullptr, nullptr, &fired, &stoppedOnGpu, &abortError, &aborted);
            if (!fired) {
                EXPECT_TRUE(ok) << label << " " << limit << ": " << abortError;
                continue;
            }
            EXPECT_FALSE(ok) << label << " " << limit;
            EXPECT_EQ(abortError, "aborted") << label << " " << limit;
            EXPECT_EQ(findVDB(aborted, "density"), density) << label << " " << limit;
            EXPECT_EQ(findVDB(aborted, "vel"), vel) << label << " " << limit;
            if (stoppedOnGpu) {
                ++stoppedOnGpuCount;
            }
        }
        EXPECT_GT(stoppedOnGpuCount, 0) << label;
    }
#endif
}

TEST(VolumeFilterNodesTest, UseGpuPicksGridsBySize)
{
    EXPECT_FALSE(volumeFilterGridWantsGpu(eVolumeFilterUseGpuOff, std::size_t(1) << 30));
    EXPECT_TRUE(volumeFilterGridWantsGpu(eVolumeFilterUseGpuOn, 1));
    EXPECT_FALSE(volumeFilterGridWantsGpu(eVolumeFilterUseGpuAuto, 65535));
    EXPECT_TRUE(volumeFilterGridWantsGpu(eVolumeFilterUseGpuAuto, 65536));

    const GeoDetail input = detailWith({ { "density", seamFloat() } });
    VDBNotes notes;
    const VolumeFilterGpu off = volumeFilterChooseGpu(eVolumeFilterUseGpuOff, input, VolumeFilterParams(), nullptr, std::function<bool()>(), &notes);
    EXPECT_TRUE(off.runtime == nullptr);
    EXPECT_TRUE(off.hold == nullptr);
    EXPECT_TRUE(notes.warnings.empty());

    const GeoDetail small = detailWith({ { "density", fog({ { openvdb::Coord(3, 4, 5), 2.f } }) } });
    const VolumeFilterGpu autoSmall = volumeFilterChooseGpu(eVolumeFilterUseGpuAuto, small, VolumeFilterParams(), nullptr, std::function<bool()>(), &notes);
    EXPECT_TRUE(autoSmall.runtime == nullptr);
    EXPECT_TRUE(notes.warnings.empty());
}

class VolumeFilterNodeTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        if (_node) {
            appPTR->removeAllCacheEntriesForHolder(_node.get(), true);
            _node->destroyNode(false, false);
            _node.reset();
        }
        BaseTest::TearDown();
    }

    void expectHelpPageCarries(const char* pluginID,
                               const char* phrase)
    {
        _node = createNode(QString::fromUtf8(pluginID));
        ASSERT_TRUE(_node != NULL) << pluginID;
        const QString page = _node->makeDocumentation(false);
        EXPECT_TRUE(page.contains(QString::fromUtf8(phrase))) << pluginID << ": " << page.toStdString();
        EXPECT_FALSE(page.contains(QString::fromUtf8("Tolerance:"))) << pluginID;
        appPTR->removeAllCacheEntriesForHolder(_node.get(), true);
        _node->destroyNode(false, false);
        _node.reset();
    }

    NodePtr _node;
};

TEST_F(VolumeFilterNodeTest, TheHelpPagesCarryTheNodeDocs)
{
    expectHelpPageCarries(PLUGINID_NATRON_VOLUMEBLUR, "with a box or Gaussian filter");
    expectHelpPageCarries(PLUGINID_NATRON_VOLUMESHARPEN, "by pushing each voxel away from a blur");
}

TEST_F(VolumeFilterNodeTest, UseGpuDefaultsToAutoAndOffKeepsTheCpu)
{
    const char* const ids[] = { PLUGINID_NATRON_VOLUMEBLUR, PLUGINID_NATRON_VOLUMESHARPEN };
    for (const char* id : ids) {
        NodePtr node = createNode(QString::fromUtf8(id));
        ASSERT_TRUE(node != NULL) << id;
        const KnobChoicePtr useGpu = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kVolumeFilterParamUseGpu));
        ASSERT_TRUE(useGpu != nullptr) << id;
        EXPECT_EQ(int(eVolumeFilterUseGpuAuto), useGpu->getValue()) << id;
        EXPECT_EQ(3, useGpu->getNumEntries()) << id;
        EXPECT_EQ(std::string("Use Gpu"), useGpu->getLabel()) << id;
        appPTR->removeAllCacheEntriesForHolder(node.get(), true);
        node->destroyNode(false, false);
    }

    const GeoDetail input = detailWith({ { "density", seamFloat() } });
    VDBNotes offNotes;
    const VolumeFilterGpu off = volumeFilterChooseGpu(eVolumeFilterUseGpuOff, input, VolumeFilterParams(), nullptr, std::function<bool()>(), &offNotes);
    EXPECT_TRUE(off.runtime == nullptr);
    EXPECT_TRUE(offNotes.warnings.empty());

    // On either holds a runtime or says why the CPU filters instead.
    VDBNotes onNotes;
    const VolumeFilterGpu on = volumeFilterChooseGpu(eVolumeFilterUseGpuOn, input, VolumeFilterParams(), nullptr, std::function<bool()>(), &onNotes);
    EXPECT_TRUE((on.runtime != nullptr) || !onNotes.warnings.empty());
    EXPECT_EQ(on.runtime != nullptr, on.hold != nullptr);

    VolumeSharpenParams still;
    still.amount = 0.;
    VDBNotes stillNotes;
    const VolumeFilterGpu none = volumeFilterChooseGpu(eVolumeFilterUseGpuOn, input, still.filter, &still, std::function<bool()>(), &stillNotes);
    EXPECT_TRUE(none.runtime == nullptr);
    EXPECT_TRUE(none.hold == nullptr);
    EXPECT_TRUE(stillNotes.warnings.empty());
}
