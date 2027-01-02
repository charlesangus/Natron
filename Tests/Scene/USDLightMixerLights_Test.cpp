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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/usd/usdLux/lightFilter.h>
#include <pxr/usd/usdLux/meshLightAPI.h>

#include "Engine/Nodes/Scene/USDLightMixer.h"
#include "Engine/Nodes/Scene/USDLightMixerLights.h"

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {
// Five lights the mixer lists, under /lights and inside a native instance, and two prims it does not.
UsdStageRefPtr
buildStage()
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();

    UsdLuxSphereLight::Define(stage, SdfPath("/lights/key")).CreateIntensityAttr().Set(2.f);

    const UsdAttribute rectIntensity = UsdLuxRectLight::Define(stage, SdfPath("/lights/fill")).CreateIntensityAttr();
    rectIntensity.Set(1.f, UsdTimeCode(1.));
    rectIntensity.Set(5.f, UsdTimeCode(10.));

    UsdLuxDistantLight::Define(stage, SdfPath("/lights/sun")).GetPrim().SetActive(false);

    const UsdGeomMesh mesh = UsdGeomMesh::Define(stage, SdfPath("/lights/panel"));
    UsdLuxMeshLightAPI::Apply(mesh.GetPrim());

    UsdLuxLightFilter::Define(stage, SdfPath("/lights/blocker"));

    stage->CreateClassPrim(SdfPath("/Library"));
    UsdLuxSphereLight::Define(stage, SdfPath("/Library/bulb"));
    UsdPrim instance = UsdGeomXform::Define(stage, SdfPath("/props/lamp")).GetPrim();
    instance.GetReferences().AddInternalReference(SdfPath("/Library"));
    instance.SetInstanceable(true);

    UsdGeomXform::Define(stage, SdfPath("/props/table"));

    return stage;
}

const LightMixerRow*
findRow(const std::vector<LightMixerRow>& rows,
        const std::string& path)
{
    for (const LightMixerRow& row : rows) {
        if (row.path == path) {
            return &row;
        }
    }

    return NULL;
}
} // namespace

TEST(USDLightMixerLights, ListsEveryLightTheSchemaMarksAndNothingElse)
{
    const UsdStageRefPtr stage = buildStage();
    std::vector<LightMixerRow> rows;
    std::string error;

    ASSERT_TRUE(USDLightMixerLights::collectLights(stage, "//*", UsdTimeCode(1.), &rows, &error)) << error;
    EXPECT_EQ(5u, rows.size());

    const LightMixerRow* key = findRow(rows, "/lights/key");
    ASSERT_TRUE(key != NULL);
    EXPECT_EQ(std::string("SphereLight"), key->typeName);
    EXPECT_DOUBLE_EQ(2., key->values.intensity);
    EXPECT_TRUE(key->values.active);
    EXPECT_FALSE(key->instanceProxy);

    const LightMixerRow* sun = findRow(rows, "/lights/sun");
    ASSERT_TRUE(sun != NULL);
    EXPECT_EQ(std::string("DistantLight"), sun->typeName);
    EXPECT_FALSE(sun->values.active);

    const LightMixerRow* panel = findRow(rows, "/lights/panel");
    ASSERT_TRUE(panel != NULL);
    EXPECT_NE(std::string::npos, panel->typeName.find("MeshLight"));

    const LightMixerRow* bulb = findRow(rows, "/props/lamp/bulb");
    ASSERT_TRUE(bulb != NULL);
    EXPECT_TRUE(bulb->instanceProxy);

    EXPECT_TRUE(findRow(rows, "/lights/fill") != NULL);
    EXPECT_TRUE(findRow(rows, "/lights/blocker") == NULL);
    EXPECT_TRUE(findRow(rows, "/Library/bulb") == NULL);
    EXPECT_TRUE(findRow(rows, "/props/table") == NULL);
}

TEST(USDLightMixerLights, ReadsAnimatedValuesAtTheGivenTime)
{
    const UsdStageRefPtr stage = buildStage();
    const UsdPrim fill = stage->GetPrimAtPath(SdfPath("/lights/fill"));

    ASSERT_TRUE(fill.IsValid());
    EXPECT_DOUBLE_EQ(1., USDLightMixerLights::readValues(fill, UsdTimeCode(1.)).intensity);
    EXPECT_DOUBLE_EQ(5., USDLightMixerLights::readValues(fill, UsdTimeCode(10.)).intensity);

    std::vector<LightMixerRow> rows;
    std::string error;
    ASSERT_TRUE(USDLightMixerLights::collectLights(stage, "/lights/fill", UsdTimeCode(10.), &rows, &error)) << error;
    ASSERT_EQ(1u, rows.size());
    EXPECT_DOUBLE_EQ(5., rows[0].values.intensity);
}

TEST(USDLightMixerLights, APatternNarrowsTheList)
{
    const UsdStageRefPtr stage = buildStage();
    std::vector<LightMixerRow> rows;
    std::string error;

    ASSERT_TRUE(USDLightMixerLights::collectLights(stage, "/lights/k* /lights/s*", UsdTimeCode(1.), &rows, &error)) << error;
    ASSERT_EQ(2u, rows.size());
    EXPECT_TRUE(findRow(rows, "/lights/key") != NULL);
    EXPECT_TRUE(findRow(rows, "/lights/sun") != NULL);

    std::vector<SdfPath> paths;
    ASSERT_TRUE(USDLightMixerLights::selectLights(stage, "/props//*", &paths, &error)) << error;
    ASSERT_EQ(1u, paths.size());
    EXPECT_EQ(SdfPath("/props/lamp/bulb"), paths[0]);
}

TEST(USDLightMixerLights, AnUnparsablePatternFails)
{
    const UsdStageRefPtr stage = buildStage();
    std::vector<LightMixerRow> rows;
    std::string error;

    EXPECT_FALSE(USDLightMixerLights::collectLights(stage, "/lights/(key", UsdTimeCode(1.), &rows, &error));
    EXPECT_FALSE(error.empty());
}

TEST(USDLightMixerLights, GroupMembersFollowTheListingsTraversal)
{
    const UsdStageRefPtr stage = buildStage();
    std::vector<SdfPath> members;
    std::string error;

    ASSERT_TRUE(USDLightMixerLights::selectGroupMembers(stage, "//*", "/lights/key /lights/fill", &members, &error)) << error;
    std::vector<SdfPath> expected;
    expected.push_back(SdfPath("/lights/sun"));
    expected.push_back(SdfPath("/lights/panel"));
    expected.push_back(SdfPath("/props/lamp/bulb"));
    std::sort(members.begin(), members.end());
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(expected, members);
}

TEST(USDLightMixerLights, AnOverrideIsOnStageOnlyWhereALightIs)
{
    const UsdStageRefPtr stage = buildStage();

    EXPECT_TRUE(USDLightMixerLights::isOnStage(stage, SdfPath("/lights/sun")));
    EXPECT_TRUE(USDLightMixerLights::isOnStage(stage, SdfPath("/props/lamp/bulb")));
    EXPECT_FALSE(USDLightMixerLights::isOnStage(stage, SdfPath("/props/table")));
    EXPECT_FALSE(USDLightMixerLights::isOnStage(stage, SdfPath("/lights/gone")));
}
