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

#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/VDBAnalysis.h"

NATRON_NAMESPACE_USING

namespace {

openvdb::FloatGrid::Ptr
fogWith(const std::vector<std::pair<openvdb::Coord, float>>& voxels)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    for (const auto& v : voxels) {
        acc.setValue(v.first, v.second);
    }

    return grid;
}

GeoDetail
detailWith(const std::vector<std::pair<std::string, GeoVDBGridBaseConstPtr>>& grids)
{
    GeoDetailBuilder b;
    for (const auto& g : grids) {
        geoAppendVDB(b, g.second, g.first);
    }

    return b.finish();
}

std::map<std::string, GeoOffset>
primitivesByName(const GeoDetail& d)
{
    std::map<std::string, GeoOffset> out;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (d.primitiveType(prim) == eGeoPrimitiveVDB) {
            out[std::string(geoVDBName(d, prim))] = prim;
        }
    });

    return out;
}

float
primitiveFloat(const GeoDetail& d,
               const std::string& name,
               GeoOffset prim)
{
    const GeoAttribute* a = d.findAttribute(eGeoAttribClassPrimitive, name);
    EXPECT_TRUE(a != nullptr) << name;

    return a ? a->get<float>(std::size_t(prim)) : -1.f;
}

} // namespace

TEST(VDBAnalysisMinMaxTest, EachGridGetsItsOwnRangeAndStaysUntouched)
{
    const openvdb::FloatGrid::Ptr density = fogWith({ { openvdb::Coord(0, 0, 0), 0.25f }, { openvdb::Coord(4, 2, 1), 0.75f } });
    const openvdb::FloatGrid::Ptr temperature = fogWith({ { openvdb::Coord(1, 0, 0), 2.f }, { openvdb::Coord(30, 0, 0), 9.5f }, { openvdb::Coord(2, 0, 0), -1.5f } });
    GeoDetailBuilder b(detailWith({ { "density", density }, { "temperature", temperature } }));

    VDBAnalysisParams params;
    params.op = eVDBAnalysisOperatorMinMax;
    VDBNotes notes;
    std::string error;
    ASSERT_TRUE(VDBAnalysis::apply(b, params, nullptr, &notes, &error)) << error;
    const GeoDetail out = b.finish();
    EXPECT_TRUE(notes.warnings.empty());

    const std::map<std::string, GeoOffset> prims = primitivesByName(out);
    ASSERT_EQ(2u, prims.size());
    const GeoOffset d = prims.at("density");
    const GeoOffset t = prims.at("temperature");
    EXPECT_FLOAT_EQ(0.25f, primitiveFloat(out, "density_min", d));
    EXPECT_FLOAT_EQ(0.75f, primitiveFloat(out, "density_max", d));
    EXPECT_FLOAT_EQ(-1.5f, primitiveFloat(out, "temperature_min", t));
    EXPECT_FLOAT_EQ(9.5f, primitiveFloat(out, "temperature_max", t));

    EXPECT_EQ(density.get(), geoVDBGrid(out, d).get());
    EXPECT_EQ(temperature.get(), geoVDBGrid(out, t).get());
}

TEST(VDBAnalysisMinMaxTest, BoolGridsAreSkippedWithANote)
{
    geoInitializeOpenVDB();
    openvdb::BoolGrid::Ptr mask = openvdb::BoolGrid::create(false);
    mask->getAccessor().setValue(openvdb::Coord(0, 0, 0), true);
    GeoDetailBuilder b(detailWith({ { "active", mask } }));

    VDBAnalysisParams params;
    params.op = eVDBAnalysisOperatorMinMax;
    VDBNotes notes;
    std::string error;
    ASSERT_TRUE(VDBAnalysis::apply(b, params, nullptr, &notes, &error)) << error;
    const GeoDetail out = b.finish();
    EXPECT_EQ(1u, notes.info.size());
    EXPECT_TRUE(out.findAttribute(eGeoAttribClassPrimitive, "active_min") == nullptr);
}

TEST(VDBAnalysisMinMaxTest, IntegerVectorGridsGiveTheRangeOfTheirLengths)
{
    geoInitializeOpenVDB();
    openvdb::Vec3IGrid::Ptr grid = openvdb::Vec3IGrid::create(openvdb::Vec3i(0));
    grid->getAccessor().setValue(openvdb::Coord(0, 0, 0), openvdb::Vec3i(0, 3, 4));
    grid->getAccessor().setValue(openvdb::Coord(1, 0, 0), openvdb::Vec3i(1, 0, 0));
    GeoDetailBuilder b(detailWith({ { "offsets", grid } }));

    VDBAnalysisParams params;
    params.op = eVDBAnalysisOperatorMinMax;
    VDBNotes notes;
    std::string error;
    ASSERT_TRUE(VDBAnalysis::apply(b, params, nullptr, &notes, &error)) << error;
    const GeoDetail out = b.finish();
    const GeoOffset prim = primitivesByName(out).at("offsets");
    EXPECT_FLOAT_EQ(1.f, primitiveFloat(out, "offsets_min", prim));
    EXPECT_FLOAT_EQ(5.f, primitiveFloat(out, "offsets_max", prim));
}

TEST(VDBAnalysisMinMaxTest, AGridLeftWithoutARangeClearsAnEarlierRangeToNaN)
{
    GeoDetailBuilder first(detailWith({ { "density", fogWith({ { openvdb::Coord(0, 0, 0), 0.5f } }) } }));
    VDBAnalysisParams params;
    params.op = eVDBAnalysisOperatorMinMax;
    std::string error;
    ASSERT_TRUE(VDBAnalysis::apply(first, params, nullptr, nullptr, &error)) << error;
    GeoDetailBuilder second(first.finish());
    const GeoOffset prim = primitivesByName(second.detail()).at("density");
    geoReplaceVDBGrid(second, prim, fogWith({}));

    VDBNotes notes;
    ASSERT_TRUE(VDBAnalysis::apply(second, params, nullptr, &notes, &error)) << error;
    const GeoDetail out = second.finish();
    EXPECT_EQ(1u, notes.info.size());
    EXPECT_TRUE(std::isnan(primitiveFloat(out, "density_min", prim)));
    EXPECT_TRUE(std::isnan(primitiveFloat(out, "density_max", prim)));
}

TEST(VDBAnalysisMinMaxTest, AttributeNamesAreValidNames)
{
    EXPECT_EQ(std::string("density_min"), VDBAnalysis::minMaxAttributeName("density", "_min"));
    EXPECT_EQ(std::string("volume_max"), VDBAnalysis::minMaxAttributeName("", "_max"));
    const std::string encoded = VDBAnalysis::minMaxAttributeName("vel.x", "_min");
    EXPECT_TRUE(geoIsValidAttribName(encoded)) << encoded;
    EXPECT_EQ(std::string("_min"), encoded.substr(encoded.size() - 4));
}
