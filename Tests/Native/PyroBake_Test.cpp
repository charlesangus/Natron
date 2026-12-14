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
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativePluginIdentity.h"

#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Pyro/PyroBake.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Pyro/PyroBakeVolume.h"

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
                              kPyroBakeParamAssignMaterial, kPyroBakeParamMaxVisResolution, kPyroBakeParamBakeFireDensity }) {
        const bool expected = std::string(name) != "secondFireMaskCenter";
        EXPECT_EQ(expected, node->getKnobByName(name) != nullptr) << name;
    }
}
