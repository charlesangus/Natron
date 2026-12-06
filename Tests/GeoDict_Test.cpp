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
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoDict.h"
#include "Engine/Geo/GeoDictJson.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_USING

namespace {

GeoAttributeDesc
makeDesc(const std::string& name,
         bool isArray = false)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageDict;
    desc.isArray = isArray;

    return desc;
}

GeoDictConstPtr
sampleDict(std::int64_t id)
{
    return GeoDict::make({ { "id", GeoDictValue(id) }, { "name", GeoDictValue("piece") }, { "weight", GeoDictValue(0.5) } });
}

// Returns the error offset, or npos when the text parses.
std::size_t
errorOffset(const std::string& json)
{
    try {
        geoDictFromJson(json);
    } catch (const GeoDictJsonError& e) {
        return e.offset();
    }

    return std::string::npos;
}

} // namespace

TEST(GeoDictTest, JsonRoundTripsNestedValuesAndKeepsIntVsFloat)
{
    const std::string json = R"({
        "int": 1,
        "float": 1.0,
        "negZero": -0.0,
        "big": 1e300,
        "tenth": 0.1,
        "min": -9223372036854775808,
        "text": "a\"b\\c\né😀",
        "ints": [1, 2, 3],
        "floats": [1.5, 2],
        "strings": ["x", "y"],
        "flag": true,
        "nested": {"inner": {"deep": [0.25, 4.0]}, "count": 7},
        "parts": [{"id": 1}, {"id": 2.0}]
    })";
    const GeoDictConstPtr dict = geoDictFromJson(json);
    ASSERT_NE(nullptr, dict);
    EXPECT_EQ(13u, dict->size());

    EXPECT_EQ(eGeoDictValueTypeInt, dict->find("int")->type());
    EXPECT_EQ(1, dict->find("int")->asInt());
    EXPECT_EQ(eGeoDictValueTypeFloat, dict->find("float")->type());
    EXPECT_EQ(1.0, dict->find("float")->asFloat());
    EXPECT_TRUE(std::signbit(dict->find("negZero")->asFloat()));
    EXPECT_EQ(1e300, dict->find("big")->asFloat());
    EXPECT_EQ(std::numeric_limits<std::int64_t>::min(), dict->find("min")->asInt());
    EXPECT_EQ(std::string("a\"b\\c\n\xc3\xa9\xf0\x9f\x98\x80"), dict->find("text")->asString());
    EXPECT_EQ(eGeoDictValueTypeIntArray, dict->find("ints")->type());
    EXPECT_EQ(eGeoDictValueTypeFloatArray, dict->find("floats")->type());
    EXPECT_EQ((std::vector<double> { 1.5, 2.0 }), dict->find("floats")->asFloatArray());
    EXPECT_EQ(eGeoDictValueTypeStringArray, dict->find("strings")->type());
    EXPECT_EQ(1, dict->find("flag")->asInt());

    const GeoDictValue* nested = dict->find("nested");
    ASSERT_NE(nullptr, nested);
    ASSERT_EQ(eGeoDictValueTypeDict, nested->type());
    const GeoDictValue* inner = nested->asDict()->find("inner");
    ASSERT_NE(nullptr, inner);
    EXPECT_EQ(eGeoDictValueTypeFloatArray, inner->asDict()->find("deep")->type());

    const GeoDictValue* parts = dict->find("parts");
    ASSERT_NE(nullptr, parts);
    ASSERT_EQ(eGeoDictValueTypeDictArray, parts->type());
    ASSERT_EQ(2u, parts->asDictArray().size());
    EXPECT_EQ(eGeoDictValueTypeInt, parts->asDictArray()[0]->find("id")->type());
    EXPECT_EQ(eGeoDictValueTypeFloat, parts->asDictArray()[1]->find("id")->type());

    const std::string written = geoDictToJson(*dict);
    const GeoDictConstPtr reread = geoDictFromJson(written);
    EXPECT_TRUE(*dict == *reread);
    EXPECT_EQ(dict->hash(), reread->hash());
    EXPECT_EQ(written, geoDictToJson(*reread));
    EXPECT_EQ(eGeoDictValueTypeFloat, reread->find("float")->type());
    EXPECT_EQ(eGeoDictValueTypeInt, reread->find("int")->type());
    EXPECT_TRUE(std::signbit(reread->find("negZero")->asFloat()));
    EXPECT_EQ(0.1, reread->find("tenth")->asFloat());
}

TEST(GeoDictTest, IntAndFloatOfEqualValueDiffer)
{
    const GeoDictConstPtr a = GeoDict::make({ { "v", GeoDictValue(2) } });
    const GeoDictConstPtr b = GeoDict::make({ { "v", GeoDictValue(2.0) } });
    EXPECT_FALSE(*a == *b);
    EXPECT_NE(a->hash(), b->hash());
    EXPECT_EQ(std::string(R"({"v":2})"), geoDictToJson(*a));
    EXPECT_EQ(std::string(R"({"v":2.0})"), geoDictToJson(*b));
}

TEST(GeoDictTest, JsonErrorsReportTheOffset)
{
    EXPECT_EQ(8u, errorOffset(R"({"a": 1,})"));
    EXPECT_EQ(6u, errorOffset(R"({"a": [1, "x"]})"));
    EXPECT_EQ(6u, errorOffset(R"({"a": tru})"));
    EXPECT_EQ(7u, errorOffset(R"({"a":1,"a":2})"));
    EXPECT_EQ(5u, errorOffset(R"({"a":null})"));
    EXPECT_EQ(0u, errorOffset(R"([1, 2])"));
    EXPECT_EQ(9u, errorOffset(R"({"a": 1} x)"));
    EXPECT_EQ(5u, errorOffset(R"({"a":99999999999999999999})"));
    EXPECT_EQ(std::string::npos, errorOffset(R"( {} )"));

    try {
        geoDictFromJson(R"({"a": 1,})");
        ADD_FAILURE() << "expected a parse error";
    } catch (const GeoDictJsonError& e) {
        EXPECT_NE(std::string::npos, std::string(e.what()).find("offset 8"));
    }
}

TEST(GeoDictTest, NonFiniteFloatsAreRefusedOnEntry)
{
    EXPECT_THROW(GeoDict::make({ { "v", GeoDictValue(std::numeric_limits<double>::infinity()) } }), std::invalid_argument);
    EXPECT_THROW(GeoDict::make({ { "v", GeoDictValue(std::vector<double> { 1., std::numeric_limits<double>::quiet_NaN() }) } }), std::invalid_argument);
    try {
        GeoDict::make({ { "weight", GeoDictValue(std::numeric_limits<double>::quiet_NaN()) } });
        ADD_FAILURE() << "expected a non-finite error";
    } catch (const std::invalid_argument& e) {
        EXPECT_NE(std::string::npos, std::string(e.what()).find("'weight'"));
    }
    const GeoDictConstPtr d = GeoDict::make({ { "v", GeoDictValue(1.) } });
    EXPECT_THROW(d->withValue("w", GeoDictValue(-std::numeric_limits<double>::infinity())), std::invalid_argument);
}

TEST(GeoDictTest, MakeRejectsRepeatedKeysAndSortsEntries)
{
    EXPECT_THROW(GeoDict::make({ { "a", GeoDictValue(1) }, { "a", GeoDictValue(2) } }), std::invalid_argument);
    const GeoDictConstPtr d = GeoDict::make({ { "b", GeoDictValue(1) }, { "a", GeoDictValue(2) } });
    ASSERT_EQ(2u, d->size());
    EXPECT_EQ(std::string("a"), d->entries()[0].first);
    EXPECT_EQ(nullptr, d->find("c"));
    EXPECT_THROW(d->find("a")->asString(), std::logic_error);

    const GeoDictConstPtr edited = d->withValue("c", GeoDictValue("x"))->without("a");
    EXPECT_EQ(2u, edited->size());
    EXPECT_EQ(std::string("x"), edited->find("c")->asString());
    EXPECT_EQ(nullptr, edited->find("a"));
    EXPECT_EQ(2u, d->size());
}

TEST(GeoDictTest, EqualDictsInternToOneIndex)
{
    GeoAttribute a(makeDesc("meta"), 4);
    EXPECT_EQ(1u, a.dictTable().size());
    EXPECT_TRUE(a.getDict(3)->isEmpty());
    EXPECT_EQ(0, a.get<std::int32_t>(3));

    const GeoDictConstPtr built = GeoDict::make({ { "name", GeoDictValue("piece") }, { "id", GeoDictValue(4) } });
    const GeoDictConstPtr parsed = geoDictFromJson(R"({"id": 4, "name": "piece"})");
    ASSERT_NE(built, parsed);
    a.setDict(0, built);
    a.setDict(1, parsed);
    EXPECT_EQ(a.get<std::int32_t>(0), a.get<std::int32_t>(1));
    EXPECT_EQ(2u, a.dictTable().size());

    a.setDict(2, sampleDict(9));
    EXPECT_NE(a.get<std::int32_t>(0), a.get<std::int32_t>(2));
    EXPECT_EQ(3u, a.dictTable().size());
    EXPECT_EQ(9, a.getDict(2)->find("id")->asInt());

    a.setDict(2, GeoDict::emptyDict());
    EXPECT_EQ(0, a.get<std::int32_t>(2));
    EXPECT_THROW(a.set<std::int32_t>(3, 99), std::out_of_range);
    EXPECT_THROW(a.setDict(3, GeoDictConstPtr()), std::invalid_argument);
    EXPECT_THROW(a.getString(0), std::logic_error);
}

TEST(GeoDictTest, SettingADictDetachesOnlyItsPage)
{
    GeoAttribute a(makeDesc("meta"), 3 * kGeoPageSize);
    const std::int32_t index = a.internDict(sampleDict(1));
    a.fill<std::int32_t>(0, a.size(), std::span<const std::int32_t>(&index, 1));

    GeoAttribute b = a;
    b.setDict(kGeoPageSize + 5, sampleDict(2));
    ASSERT_EQ(3u, b.pageCount());
    EXPECT_EQ(a.values().page(0), b.values().page(0));
    EXPECT_NE(a.values().page(1), b.values().page(1));
    EXPECT_EQ(a.values().page(2), b.values().page(2));

    EXPECT_EQ(1, a.getDict(kGeoPageSize + 5)->find("id")->asInt());
    EXPECT_EQ(2, b.getDict(kGeoPageSize + 5)->find("id")->asInt());
    EXPECT_EQ(1, b.getDict(kGeoPageSize + 4)->find("id")->asInt());
    EXPECT_EQ(2u, a.dictTable().size());
    EXPECT_EQ(3u, b.dictTable().size());
}

TEST(GeoDictTest, ContentHashChangesWithADictValue)
{
    const auto build = [](const GeoDictConstPtr& value) {
        GeoDetailBuilder builder;
        builder.appendPoints(3);
        builder.addAttribute(eGeoAttribClassDetail, makeDesc("meta")).setDict(0, value);
        GeoAttribute& perPoint = builder.addAttribute(eGeoAttribClassPoint, makeDesc("info"));
        perPoint.setDict(1, value);

        return builder.finish();
    };
    const GeoDetail base = build(sampleDict(1));
    EXPECT_EQ(base.contentHash(), build(sampleDict(1)).contentHash());
    EXPECT_NE(base.contentHash(), build(sampleDict(2)).contentHash());

    GeoDetailBuilder edit(base);
    GeoAttribute* info = edit.attributeForWriting(eGeoAttribClassPoint, "info");
    ASSERT_NE(nullptr, info);
    info->setDict(2, sampleDict(3));
    const GeoDetail edited = edit.finish();
    EXPECT_NE(base.contentHash(), edited.contentHash());
    EXPECT_EQ(1, base.findAttribute(eGeoAttribClassPoint, "info")->getDict(1)->find("id")->asInt());
    EXPECT_TRUE(base.findAttribute(eGeoAttribClassPoint, "info")->getDict(2)->isEmpty());
}

TEST(GeoDictTest, DictArrayRoundTrips)
{
    GeoAttribute a(makeDesc("parts", true), 3);
    const std::vector<GeoDictConstPtr> values { sampleDict(1), sampleDict(2), sampleDict(1) };
    a.setDictArray(1, values);
    EXPECT_EQ(3u, a.arrayLength(1));
    EXPECT_EQ(0u, a.arrayLength(0));

    std::vector<GeoDictConstPtr> out;
    a.getDictArray(1, out);
    ASSERT_EQ(values.size(), out.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
        EXPECT_TRUE(*values[i] == *out[i]) << "element " << i;
    }
    std::vector<std::int32_t> indices;
    a.getArray<std::int32_t>(1, indices);
    ASSERT_EQ(3u, indices.size());
    EXPECT_EQ(indices[0], indices[2]);
    EXPECT_NE(indices[0], indices[1]);

    const GeoAttribute gathered = a.gathered(std::vector<std::size_t> { 1, 0 });
    gathered.getDictArray(0, out);
    ASSERT_EQ(3u, out.size());
    EXPECT_EQ(2, out[1]->find("id")->asInt());

    const GeoDictConstPtr holder = GeoDict::make({ { "parts", GeoDictValue(values) } });
    const GeoDictConstPtr reread = geoDictFromJson(geoDictToJson(*holder));
    EXPECT_TRUE(*holder == *reread);
    ASSERT_EQ(eGeoDictValueTypeDictArray, reread->find("parts")->type());
    EXPECT_EQ(3u, reread->find("parts")->asDictArray().size());
}
