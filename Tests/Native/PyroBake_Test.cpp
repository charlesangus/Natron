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
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "NativePluginIdentity.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Pyro/PyroBake.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Pyro/PyroBakeVolume.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// A row of @p count voxels along x, voxel i holding value(i).
template <typename Fn>
openvdb::FloatGrid::Ptr
row(int count,
    const Fn& value)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    for (int i = 0; i < count; ++i) {
        acc.setValueOn(openvdb::Coord(i, 0, 0), value(i));
    }

    return grid;
}

GeoDetail
volumes(const std::vector<std::pair<std::string, GeoVDBGridBaseConstPtr>>& grids)
{
    GeoDetailBuilder b;
    for (const auto& g : grids) {
        (void)geoAppendVDB(b, g.second, g.first);
    }

    return b.finish();
}

GeoVDBGridBaseConstPtr
resultGrid(const GeoVDBConvertResult& result,
           const std::string& name)
{
    for (const GeoVDBConvertGrid& g : result.grids) {
        if (g.name == name) {
            return g.grid;
        }
    }

    return GeoVDBGridBaseConstPtr();
}

// The emission of a fire of constant intensity 1 coloured as a physical blackbody at @p kelvin.
openvdb::Vec3s
blackbodyFireEmission(double kelvin)
{
    const GeoDetail input = volumes({ { "flame", row(4, [](int) { return 1.f; }) } });
    PyroBakeParams p;
    p.smoke.enable = false;
    p.fire.enable = true;
    p.fire.intensityMode = ePyroBakeIntensityModeConstant;
    p.fire.colorMode = ePyroBakeColorModePhysicalBlackbody;
    p.fire.blackbody.kelvinAt0 = kelvin;
    p.fire.blackbody.kelvinAt1 = kelvin;
    p.bindings.fireIntensityVolume = "flame";
    p.bindings.fireColorVolume = "flame";

    GeoVDBConvertResult result;
    std::string error;
    EXPECT_TRUE(pyroBake(input, p, &result, &error)) << error;
    const openvdb::Vec3SGrid::ConstPtr emission = openvdb::gridConstPtrCast<openvdb::Vec3SGrid>(resultGrid(result, "emission"));
    EXPECT_TRUE(emission != nullptr);
    if (!emission) {
        return openvdb::Vec3s(0.f);
    }

    return emission->getConstAccessor().getValue(openvdb::Coord(1, 0, 0));
}

// A box of ones @p width voxels wide after @p iterations box filters of radius @p radius, sampled
// from -pad to width + pad - 1.
std::vector<double>
boxedProfile(int width,
             int radius,
             int iterations,
             int pad)
{
    std::vector<double> profile(std::size_t(width + 2 * pad), 0.);
    for (int i = 0; i < width; ++i) {
        profile[std::size_t(pad + i)] = 1.;
    }
    for (int it = 0; it < iterations; ++it) {
        std::vector<double> next(profile.size(), 0.);
        for (int i = 0; i < (int)profile.size(); ++i) {
            double sum = 0.;
            for (int k = -radius; k <= radius; ++k) {
                if ((i + k >= 0) && (i + k < (int)profile.size())) {
                    sum += profile[std::size_t(i + k)];
                }
            }
            next[std::size_t(i)] = sum / double(2 * radius + 1);
        }
        profile.swap(next);
    }

    return profile;
}

} // namespace

TEST(PyroBake, BlackbodyAt1500KelvinIsRedDominant)
{
    const openvdb::Vec3s e = blackbodyFireEmission(1500.);
    EXPECT_GT(e[0], 0.f);
    EXPECT_GT(e[0], 4.f * e[1]);
    EXPECT_GT(e[1], e[2]);
    EXPECT_GT(e[0], 10.f * e[2]);
}

TEST(PyroBake, BlackbodyAt6500KelvinIsNearWhite)
{
    const openvdb::Vec3s e = blackbodyFireEmission(6500.);
    const float mean = (e[0] + e[1] + e[2]) / 3.f;
    ASSERT_GT(mean, 0.f);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(1., e[c] / mean, 0.1) << "channel " << c;
    }
}

TEST(PyroBake, DensityScaleTwoDoublesTheDensity)
{
    const openvdb::FloatGrid::Ptr density = row(8, [](int i) { return 0.1f * float(i + 1); });
    const GeoDetail input = volumes({ { "density", density } });
    PyroBakeParams p;
    p.smoke.densityScale = 2.;

    GeoVDBConvertResult result;
    std::string error;
    ASSERT_TRUE(pyroBake(input, p, &result, &error)) << error;
    const openvdb::FloatGrid::ConstPtr out = openvdb::gridConstPtrCast<openvdb::FloatGrid>(resultGrid(result, "density"));
    ASSERT_TRUE(out != nullptr);
    EXPECT_EQ(density->activeVoxelCount(), out->activeVoxelCount());
    openvdb::FloatGrid::ConstAccessor acc = out->getConstAccessor();
    for (auto it = density->cbeginValueOn(); it; ++it) {
        EXPECT_FLOAT_EQ(2.f * *it, acc.getValue(it.getCoord())) << it.getCoord();
    }
}

TEST(PyroBake, MaskOfWidthZeroCutsScatterAtItsCentre)
{
    const int count = 8;
    const GeoDetail input = volumes({ { "temperature", row(count, [](int) { return 1.f; }) },
                                      { "density", row(count, [](int i) { return float(i) / float(count - 1); }) } });
    PyroBakeParams p;
    p.scatter.enable = true;
    p.scatter.blur = false;
    p.scatter.mask.enable = true;
    p.scatter.mask.center = 0.5;
    p.scatter.mask.width = 0.;

    GeoVDBConvertResult result;
    std::string error;
    ASSERT_TRUE(pyroBake(input, p, &result, &error)) << error;
    const openvdb::Vec3SGrid::ConstPtr scatter = openvdb::gridConstPtrCast<openvdb::Vec3SGrid>(resultGrid(result, "scatter"));
    ASSERT_TRUE(scatter != nullptr);
    openvdb::Vec3SGrid::ConstAccessor acc = scatter->getConstAccessor();
    for (int i = 0; i < count; ++i) {
        const openvdb::Vec3s s = acc.getValue(openvdb::Coord(i, 0, 0));
        const bool inside = (float(i) / float(count - 1)) < 0.5f;
        if (inside) {
            EXPECT_GT(s[0], 0.f) << "voxel " << i;
        } else {
            EXPECT_EQ(0.f, s[0]) << "voxel " << i;
            EXPECT_EQ(0.f, s[1]) << "voxel " << i;
            EXPECT_EQ(0.f, s[2]) << "voxel " << i;
        }
    }
}

TEST(PyroBake, FireDensityWithoutSmokeBakesADensityVolume)
{
    const GeoDetail input = volumes({ { "flame", row(4, [](int) { return 1.f; }) } });
    PyroBakeParams p;
    p.smoke.enable = false;
    p.fire.enable = true;
    p.fire.intensityMode = ePyroBakeIntensityModeConstant;
    p.bindings.fireIntensityVolume = "flame";
    p.bindings.fireColorVolume = "flame";
    p.bakeFireDensity = true;
    p.fireDensityScale = 0.5;

    GeoVDBConvertResult result;
    std::string error;
    ASSERT_TRUE(pyroBake(input, p, &result, &error)) << error;
    const openvdb::FloatGrid::ConstPtr density = openvdb::gridConstPtrCast<openvdb::FloatGrid>(resultGrid(result, "density"));
    ASSERT_TRUE(density != nullptr);
    EXPECT_EQ(openvdb::Index64(4), density->activeVoxelCount());
    openvdb::FloatGrid::ConstAccessor acc = density->getConstAccessor();
    for (int i = 0; i < 4; ++i) {
        EXPECT_FLOAT_EQ(0.5f, acc.getValue(openvdb::Coord(i, 0, 0))) << "voxel " << i;
    }
}

TEST(PyroBake, FireDensityWithSmokeOffRaisesTheInputDensity)
{
    const GeoDetail input = volumes({ { "flame", row(4, [](int) { return 1.f; }) },
                                      { "density", row(8, [](int i) { return 0.1f * float(i + 1); }) } });
    PyroBakeParams p;
    p.smoke.enable = false;
    p.smoke.densityScale = 3.;
    p.fire.enable = true;
    p.fire.intensityMode = ePyroBakeIntensityModeConstant;
    p.bindings.fireIntensityVolume = "flame";
    p.bindings.fireColorVolume = "flame";
    p.bakeFireDensity = true;
    p.fireDensityScale = 0.25;

    GeoVDBConvertResult result;
    std::string error;
    ASSERT_TRUE(pyroBake(input, p, &result, &error)) << error;
    const openvdb::FloatGrid::ConstPtr density = openvdb::gridConstPtrCast<openvdb::FloatGrid>(resultGrid(result, "density"));
    ASSERT_TRUE(density != nullptr);
    EXPECT_EQ(openvdb::Index64(8), density->activeVoxelCount());
    openvdb::FloatGrid::ConstAccessor acc = density->getConstAccessor();
    for (int i = 0; i < 8; ++i) {
        const float smoke = 0.1f * float(i + 1);
        const float expected = (i < 4) ? std::max(smoke, 0.25f) : smoke;
        EXPECT_FLOAT_EQ(expected, acc.getValue(openvdb::Coord(i, 0, 0))) << "voxel " << i;
    }
}

TEST(PyroBake, ProxyOfAVolumeWithActiveTilesAveragesEveryVoxel)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    grid->fill(openvdb::CoordBBox(openvdb::Coord(0), openvdb::Coord(15)), 1.f, true);
    ASSERT_GT(grid->tree().activeTileCount(), openvdb::Index64(0));

    GeoDetailBuilder b;
    (void)geoAppendVDB(b, grid, "density");
    ASSERT_TRUE(pyroBakeAddProxy(b, 8));
    const GeoDetail detail = b.finish();
    GeoVDBGridBaseConstPtr proxyBase;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if ((detail.primitiveType(prim) == eGeoPrimitiveVDB) && (geoVDBGrid(detail, prim)->voxelSize()[0] > 1.5)) {
            proxyBase = geoVDBGrid(detail, prim);
        }
    });
    const openvdb::FloatGrid::ConstPtr proxy = openvdb::gridConstPtrCast<openvdb::FloatGrid>(proxyBase);
    ASSERT_TRUE(proxy != nullptr);
    const int factor = (int)std::lround(proxy->voxelSize()[0]);
    ASSERT_GT(factor, 1);
    // Each source voxel falls in exactly one proxy voxel, so the averages carry the whole sum.
    double sum = 0.;
    for (auto it = proxy->cbeginValueOn(); it; ++it) {
        sum += double(*it);
    }
    EXPECT_NEAR(16. * 16. * 16., sum * double(factor * factor * factor), 1e-2);
    EXPECT_GT(proxy->activeVoxelCount(), openvdb::Index64(8));
    EXPECT_FLOAT_EQ(1.f, proxy->getConstAccessor().getValue(openvdb::Coord(1, 1, 1)));
}

TEST(PyroBake, WideBlurStepsMatchAFullResolutionBlur)
{
    const int width = 4;
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr source = openvdb::FloatGrid::create(0.f);
    source->setGridClass(openvdb::GRID_FOG_VOLUME);
    {
        openvdb::FloatGrid::Accessor acc = source->getAccessor();
        for (int x = 0; x < width; ++x) {
            for (int y = 0; y < width; ++y) {
                for (int z = 0; z < width; ++z) {
                    acc.setValueOn(openvdb::Coord(x, y, z), 1.f);
                }
            }
        }
    }
    const GeoDetail input = volumes({ { "temperature", source } });
    PyroBakeParams p;
    p.smoke.enable = false;
    p.bakeEmissionVolume = false;
    p.scatter.enable = true;
    p.scatter.blur = true;
    p.scatter.useBlurSteps = true;
    p.scatter.blurSteps = 3;
    p.scatter.blurStepFalloff = 1.;
    p.scatter.filterVoxelRadius = 3.;
    p.scatter.blurIterations = 2;

    GeoVDBConvertResult result;
    std::string error;
    ASSERT_TRUE(pyroBake(input, p, &result, &error)) << error;
    const openvdb::Vec3SGrid::ConstPtr scatter = openvdb::gridConstPtrCast<openvdb::Vec3SGrid>(resultGrid(result, "scatter"));
    ASSERT_TRUE(scatter != nullptr);

    // Radii 3, 6 and 12: the last runs on a downsampled copy.
    const int radii[3] = { 3, 6, 12 };
    const int pad = 2 * 12 + 8;
    std::vector<double> profiles[3];
    for (int s = 0; s < 3; ++s) {
        profiles[s] = boxedProfile(width, radii[s], 2, pad);
    }
    const auto reference = [&](const openvdb::Coord& c) {
        double v = 0.;
        for (int s = 0; s < 3; ++s) {
            v += profiles[s][std::size_t(c.x() + pad)] * profiles[s][std::size_t(c.y() + pad)] * profiles[s][std::size_t(c.z() + pad)];
        }
        return v / 3.;
    };
    const double peak = reference(openvdb::Coord(1, 1, 1));
    openvdb::Vec3SGrid::ConstAccessor acc = scatter->getConstAccessor();
    double worst = 0.;
    for (int x = -pad; x < width + pad; ++x) {
        for (int y = -pad; y < width + pad; ++y) {
            for (int z = -pad; z < width + pad; ++z) {
                const openvdb::Coord c(x, y, z);
                worst = std::max(worst, std::fabs(double(acc.getValue(c)[0]) - reference(c)));
            }
        }
    }
    EXPECT_LT(worst, 0.02 * peak);
    EXPECT_NEAR(peak, double(acc.getValue(openvdb::Coord(1, 1, 1))[0]), 0.03 * peak);

    // A box blur moves light without adding or losing any.
    double sum = 0.;
    for (auto it = scatter->cbeginValueOn(); it; ++it) {
        sum += double((*it)[0]);
    }
    EXPECT_NEAR(double(width * width * width), sum, 0.02 * double(width * width * width));

    // The widest step reaches 2 x 12 voxels, plus a voxel or two of interpolation.
    const openvdb::CoordBBox box = scatter->evalActiveVoxelBoundingBox();
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_GE(box.min()[axis], -28) << "axis " << axis;
        EXPECT_LE(box.max()[axis], width - 1 + 28) << "axis " << axis;
    }
}

TEST(PyroBake, MaskWeightOfWidthZeroIsAStep)
{
    PyroBakeMask mask;
    mask.enable = true;
    mask.center = 0.5;
    mask.width = 0.;
    EXPECT_DOUBLE_EQ(1., pyroBakeMaskWeight(mask, 0.49));
    EXPECT_DOUBLE_EQ(0., pyroBakeMaskWeight(mask, 0.5));
    EXPECT_DOUBLE_EQ(0., pyroBakeMaskWeight(mask, 0.9));
}

class PyroBakeVolumeTest
    : public BaseTest {
};

TEST_F(PyroBakeVolumeTest, RegisteredIdentityAndKnobDefaults)
{
    expectNativeIdentity(PLUGINID_NATRON_PYROBAKEVOLUME, 1, "PyroBakeVolume");
    const NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_PYROBAKEVOLUME));
    ASSERT_TRUE(node != nullptr);

    const KnobDoublePtr densityScale = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kPyroBakeParamDensityScale));
    ASSERT_TRUE(densityScale != nullptr);
    EXPECT_DOUBLE_EQ(1., densityScale->getValue());
    EXPECT_EQ(std::string("Density Scale"), densityScale->getLabel());
    const KnobBoolPtr enableFire = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kPyroBakeParamEnableFire));
    ASSERT_TRUE(enableFire != nullptr);
    EXPECT_TRUE(enableFire->getValue());
    const KnobBoolPtr enableSecondFire = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kPyroBakeParamEnableSecondFire));
    ASSERT_TRUE(enableSecondFire != nullptr);
    EXPECT_FALSE(enableSecondFire->getValue());
    const KnobStringPtr emission = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kPyroBakeParamEmissionVolume));
    ASSERT_TRUE(emission != nullptr);
    EXPECT_EQ("emission", emission->getValue());
    const KnobDoublePtr at0 = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName("scatterTemperatureAt0"));
    ASSERT_TRUE(at0 != nullptr);
    EXPECT_EQ(std::string("Scatter Temperature At 0"), at0->getLabel());

    for (const char* name : { "secondFireMaskCenter", "fireMaskCenter", "scatterMaskingRamp", "fireColorRamp", "secondFireColorRamp",
                              "computeFireSourceRange", "computeSecondFireColorRange", kPyroBakeParamDownsample,
                              kPyroBakeParamAssignMaterial, kPyroBakeParamMaterialPath, kPyroBakeParamMaxVisResolution, kPyroBakeParamBakeFireDensity }) {
        const bool expected = std::string(name) != "secondFireMaskCenter";
        EXPECT_EQ(expected, node->getKnobByName(name) != nullptr) << name;
    }
    const KnobStringPtr materialPath = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kPyroBakeParamMaterialPath));
    ASSERT_TRUE(materialPath != nullptr);
    EXPECT_EQ(std::string("Material Path"), materialPath->getLabel());
    EXPECT_EQ("", materialPath->getValue());
}

class PyroSolverLookTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    // A PyroSolver sourcing a fog sphere of radius 0.5, both of voxel size 0.2, with Look on and
    // the fire baked from the density field.
    NodePtr solverWithLook()
    {
        NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr volume = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
        NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
        if (!sphere || !volume || !node) {
            return NodePtr();
        }
        setChoice(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
        setDouble(sphere, kGeoPrimitiveParamSphereRadius, 0.5);
        connectNodes(sphere, volume, 0, true);
        setBool(volume, kVDBFromPolygonsParamFogVDB, true);
        setBool(volume, kVDBFromPolygonsParamDistanceVDB, false);
        setDouble(volume, kVDBFromPolygonsParamVoxelSize, 0.2);
        connectNodes(volume, node, 0, true);
        setDouble(node, kPyroSolverParamVoxelSize, 0.2);
        for (int d = 0; d < 3; ++d) {
            setDouble(node, kPyroSolverParamSize, 2.4, d);
            setDouble(node, kPyroSolverParamCenter, 0., d);
        }
        setBool(node, kPyroSolverParamEnableLook, true);
        setString(node, kPyroBakeParamFireIntensityVolume, "density");
        setString(node, kPyroBakeParamFireColorVolume, "density");
        setChoice(node, "fireIntensityMode", 0);
        setChoice(node, "fireColorMode", 1);

        return node;
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setString(const NodePtr& node,
                          const std::string& name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value,
                          int dimension = 0)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }

    static std::vector<std::string> vdbNames(const GeoDetailConstPtr& detail)
    {
        std::vector<std::string> names;
        detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            if (detail->primitiveType(prim) == eGeoPrimitiveVDB) {
                names.push_back(std::string(geoVDBName(*detail, prim)));
            }
        });

        return names;
    }

    static bool hasName(const std::vector<std::string>& names,
                        const std::string& name)
    {
        return std::find(names.begin(), names.end(), name) != names.end();
    }

    static std::vector<std::string> materialPaths(const GeoDetailConstPtr& detail)
    {
        std::vector<std::string> paths;
        const GeoAttribute* attribute = detail->findAttribute(eGeoAttribClassPrimitive, "usdmaterialpath");
        detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            if (detail->primitiveType(prim) == eGeoPrimitiveVDB) {
                paths.push_back(attribute ? std::string(attribute->getString(std::size_t(prim))) : std::string());
            }
        });

        return paths;
    }

    // The string attribute @p name of every VDB primitive, empty where there is none.
    static std::vector<std::string> volumeStrings(const GeoDetailConstPtr& detail,
                                                  const char* name)
    {
        std::vector<std::string> values;
        const GeoAttribute* attribute = detail->findAttribute(eGeoAttribClassPrimitive, name);
        detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            if (detail->primitiveType(prim) == eGeoPrimitiveVDB) {
                values.push_back(attribute ? std::string(attribute->getString(std::size_t(prim))) : std::string());
            }
        });

        return values;
    }

    static int largestAxis(const GeoDetailConstPtr& detail,
                           GeoOffset prim)
    {
        const openvdb::Coord dim = geoVDBGrid(*detail, prim)->evalActiveVoxelBoundingBox().dim();

        return std::max(dim.x(), std::max(dim.y(), dim.z()));
    }

    NodePtr bakeOfFog(double voxelSize = 0.2)
    {
        NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr volume = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
        NodePtr node = add(PLUGINID_NATRON_PYROBAKEVOLUME);
        if (!sphere || !volume || !node) {
            return NodePtr();
        }
        setChoice(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
        setDouble(sphere, kGeoPrimitiveParamSphereRadius, 0.5);
        connectNodes(sphere, volume, 0, true);
        setBool(volume, kVDBFromPolygonsParamFogVDB, true);
        setBool(volume, kVDBFromPolygonsParamDistanceVDB, false);
        setDouble(volume, kVDBFromPolygonsParamVoxelSize, voxelSize);
        connectNodes(volume, node, 0, true);

        return node;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(PyroSolverLookTest, LookOnExportsTheBakedEmission)
{
    NodePtr node = solverWithLook();
    ASSERT_TRUE(node != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    const std::vector<std::string> names = vdbNames(detail);
    EXPECT_TRUE(hasName(names, "emission"));
    EXPECT_TRUE(hasName(names, kPyroDensityField));
}

TEST_F(PyroSolverLookTest, EditingTheLookDoesNotSolveAgain)
{
    NodePtr node = solverWithLook();
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = std::dynamic_pointer_cast<PyroSolver>(node->getEffectInstance());
    ASSERT_TRUE(pyro != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    const std::uint64_t solved = pyro->getSolvedFrameCount();
    EXPECT_GT(solved, 0u);

    setDouble(node, kPyroBakeParamDensityScale, 3.);
    setBool(node, kPyroBakeParamEnableFire, false);
    GeoDetailConstPtr edited;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &edited, &error)) << error;
    ASSERT_TRUE(edited != NULL);
    EXPECT_EQ(solved, pyro->getSolvedFrameCount());
    EXPECT_FALSE(hasName(vdbNames(edited), "emission"));

    setDouble(node, kPyroSolverParamTimeScale, 0.5);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &edited, &error)) << error;
    EXPECT_GT(pyro->getSolvedFrameCount(), solved);
}

TEST_F(PyroSolverLookTest, AssignMaterialStampsEveryVolumeWithThePath)
{
    NodePtr node = solverWithLook();
    ASSERT_TRUE(node != NULL);
    setBool(node, kPyroBakeParamAssignMaterial, true);
    setString(node, kPyroBakeParamMaterialPath, "/materials/fire");
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    const std::vector<std::string> paths = materialPaths(detail);
    ASSERT_GE(paths.size(), 2u);
    for (const std::string& path : paths) {
        EXPECT_EQ("/materials/fire", path);
    }
}

TEST_F(PyroSolverLookTest, AssignMaterialOffLeavesTheVolumesUnbound)
{
    NodePtr node = solverWithLook();
    ASSERT_TRUE(node != NULL);
    setString(node, kPyroBakeParamMaterialPath, "/materials/fire");
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    for (const std::string& path : materialPaths(detail)) {
        EXPECT_TRUE(path.empty());
    }
}

TEST_F(PyroSolverLookTest, EditingTheMaterialPathDoesNotSolveAgain)
{
    NodePtr node = solverWithLook();
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = std::dynamic_pointer_cast<PyroSolver>(node->getEffectInstance());
    ASSERT_TRUE(pyro != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    const std::uint64_t solved = pyro->getSolvedFrameCount();

    setBool(node, kPyroBakeParamAssignMaterial, true);
    setString(node, kPyroBakeParamMaterialPath, "/materials/smoke");
    GeoDetailConstPtr edited;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &edited, &error)) << error;
    EXPECT_EQ(solved, pyro->getSolvedFrameCount());
    ASSERT_TRUE(edited != NULL);
    for (const std::string& path : materialPaths(edited)) {
        EXPECT_EQ("/materials/smoke", path);
    }
}

TEST_F(PyroSolverLookTest, BakeVolumeAssignMaterialStampsEveryVolume)
{
    NodePtr node = bakeOfFog();
    ASSERT_TRUE(node != NULL);
    setBool(node, kPyroBakeParamAssignMaterial, true);
    setString(node, kPyroBakeParamMaterialPath, "/materials/fire");
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    const std::vector<std::string> paths = materialPaths(detail);
    ASSERT_FALSE(paths.empty());
    for (const std::string& path : paths) {
        EXPECT_EQ("/materials/fire", path);
    }
}

TEST_F(PyroSolverLookTest, BakeVolumeAssignMaterialWithAnEmptyPathWarnsAndLeavesVolumesUnbound)
{
    NodePtr node = bakeOfFog();
    ASSERT_TRUE(node != NULL);
    setBool(node, kPyroBakeParamAssignMaterial, true);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    ASSERT_FALSE(materialPaths(detail).empty());
    for (const std::string& path : materialPaths(detail)) {
        EXPECT_TRUE(path.empty());
    }
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Material Path")));
}

TEST_F(PyroSolverLookTest, MaxVisResolutionAddsAProxyPurposeCopyOfEveryLargeVolume)
{
    NodePtr node = bakeOfFog(0.02);
    ASSERT_TRUE(node != NULL);
    setBool(node, kPyroBakeParamEnableMaxVisResolution, true);
    setInt(node, kPyroBakeParamMaxVisResolution, 16);
    setBool(node, kPyroBakeParamAssignMaterial, true);
    setString(node, kPyroBakeParamMaterialPath, "/materials/fire");
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);

    const std::vector<std::string> purposes = volumeStrings(detail, "usdpurpose");
    const std::vector<std::string> paths = volumeStrings(detail, "path");
    const std::vector<std::string> materials = volumeStrings(detail, "usdmaterialpath");
    const std::vector<std::string> names = vdbNames(detail);
    ASSERT_EQ(purposes.size(), names.size());
    std::size_t renders = 0;
    std::size_t proxies = 0;
    std::size_t index = 0;
    detail->primitiveMap().forEachLive([&](GeoIndex /*i*/, GeoOffset prim) {
        if (detail->primitiveType(prim) != eGeoPrimitiveVDB) {
            return;
        }
        EXPECT_EQ("/materials/fire", materials[index]);
        if (purposes[index] == "render") {
            ++renders;
            EXPECT_EQ("render", paths[index]);
            EXPECT_GT(largestAxis(detail, prim), 16);
        } else if (purposes[index] == "proxy") {
            ++proxies;
            EXPECT_EQ("proxy", paths[index]);
            EXPECT_LE(largestAxis(detail, prim), 16);
            EXPECT_GT(geoVDBGrid(*detail, prim)->voxelSize()[0], 0.02);
        } else {
            ADD_FAILURE() << "purpose '" << purposes[index] << "' of " << names[index];
        }
        ++index;
    });
    EXPECT_GT(renders, 0u);
    EXPECT_EQ(renders, proxies);
}

TEST_F(PyroSolverLookTest, MaxVisResolutionOffOutputsTheOriginalsWithNoPurpose)
{
    NodePtr node = bakeOfFog(0.02);
    ASSERT_TRUE(node != NULL);
    setInt(node, kPyroBakeParamMaxVisResolution, 16);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, "usdpurpose") == NULL);
    EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, "path") == NULL);
    EXPECT_FALSE(vdbNames(detail).empty());
}

TEST_F(PyroSolverLookTest, MaxVisResolutionAboveTheVolumeSizeAddsNoProxy)
{
    NodePtr node = bakeOfFog(0.02);
    ASSERT_TRUE(node != NULL);
    setBool(node, kPyroBakeParamEnableMaxVisResolution, true);
    setInt(node, kPyroBakeParamMaxVisResolution, 4096);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, "usdpurpose") == NULL);
}

TEST_F(PyroSolverLookTest, EditingMaxVisResolutionDoesNotSolveAgain)
{
    NodePtr node = solverWithLook();
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = std::dynamic_pointer_cast<PyroSolver>(node->getEffectInstance());
    ASSERT_TRUE(pyro != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    const std::uint64_t solved = pyro->getSolvedFrameCount();
    EXPECT_GT(solved, 0u);

    setBool(node, kPyroBakeParamEnableMaxVisResolution, true);
    setInt(node, kPyroBakeParamMaxVisResolution, 8);
    GeoDetailConstPtr edited;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &edited, &error)) << error;
    ASSERT_TRUE(edited != NULL);
    EXPECT_EQ(solved, pyro->getSolvedFrameCount());
}
