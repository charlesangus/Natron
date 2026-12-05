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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/VDBRename.h"

NATRON_NAMESPACE_USING

namespace {

GeoDetail
makeDetail()
{
    geoInitializeOpenVDB();
    GeoDetailBuilder builder;
    geoAppendVDB(builder, GeoVDBGridBaseConstPtr(openvdb::FloatGrid::create(0.f)), "flames");
    geoAppendVDB(builder, GeoVDBGridBaseConstPtr(openvdb::FloatGrid::create(0.f)), "density");
    geoAppendVDB(builder, GeoVDBGridBaseConstPtr(openvdb::FloatGrid::create(0.f)), "temperature");

    return builder.finish();
}

std::vector<std::string>
names(const GeoDetail& detail)
{
    std::vector<std::string> out;
    for (const VDBSelected& s : vdbSelect(detail, "*")) {
        out.push_back(std::string(geoVDBName(detail, s.primitive)));
    }

    return out;
}

} // namespace

TEST(VDBRename, RenamesTheSelectedGridAndLeavesTheOthers)
{
    VDBRenameParams params;
    params.group = "flames";
    params.newName = "emission";
    GeoDetailBuilder builder(makeDetail());
    std::string error;
    ASSERT_TRUE(VDBRename::apply(builder, params, nullptr, &error)) << error;
    const GeoDetail out = builder.finish();
    const std::vector<std::string> expected = { "emission", "density", "temperature" };
    EXPECT_EQ(expected, names(out));
}

TEST(VDBRename, GroupWithExclusionRenamesTheRest)
{
    VDBRenameParams params;
    params.group = "* ^density";
    params.newName = "x";
    GeoDetailBuilder builder(makeDetail());
    std::string error;
    ASSERT_TRUE(VDBRename::apply(builder, params, nullptr, &error)) << error;
    const std::vector<std::string> expected = { "x", "density", "x" };
    EXPECT_EQ(expected, names(builder.finish()));
}

TEST(VDBRename, EmptyNewNameKeepsTheNamesAndWarns)
{
    VDBRenameParams params;
    params.group = "flames";
    VDBNotes notes;
    GeoDetailBuilder builder(makeDetail());
    std::string error;
    ASSERT_TRUE(VDBRename::apply(builder, params, &notes, &error)) << error;
    const std::vector<std::string> expected = { "flames", "density", "temperature" };
    EXPECT_EQ(expected, names(builder.finish()));
    EXPECT_EQ(std::size_t(1), notes.warnings.size());
}

TEST(VDBRename, GroupMatchingNothingWarnsAndChangesNothing)
{
    VDBRenameParams params;
    params.group = "missing";
    params.newName = "x";
    VDBNotes notes;
    GeoDetailBuilder builder(makeDetail());
    std::string error;
    ASSERT_TRUE(VDBRename::apply(builder, params, &notes, &error)) << error;
    const std::vector<std::string> expected = { "flames", "density", "temperature" };
    EXPECT_EQ(expected, names(builder.finish()));
    EXPECT_EQ(std::size_t(1), notes.warnings.size());
}
