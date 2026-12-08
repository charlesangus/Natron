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

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoDictJson.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribCreate.h"
#include "Engine/Nodes/Geometry/GeoGroup.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"

NATRON_NAMESPACE_USING

static_assert(GeoAttribCreate::kNodeSpec.outputKind == eDataKindGeometry, "GeoAttribCreate produces geometry");

namespace {
// A 4x4 grid of quads with the point group "left" holding its points with x < 0.
GeoDetail
gridWithLeftGroup()
{
    GeoShapeParams p;
    p.shape = eGeoShapeGrid;
    p.gridSize = { 4., 4. };
    p.gridRows = 4;
    p.gridColumns = 4;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);
    GeoGroupParams group;
    group.name = "left";
    group.elements = eGeoGroupElementPoints;
    group.pattern = "@P.x<0";
    std::string error;
    EXPECT_TRUE(GeoGroup::createGroup(builder, group, &error)) << error;

    return builder.finish();
}

GeoDetail
gridWithIntAttribute()
{
    GeoDetailBuilder builder(gridWithLeftGroup());
    GeoAttributeDesc desc;
    desc.name = "foo";
    desc.storage = eGeoStorageInt32;
    GeoAttribute& a = builder.addAttribute(eGeoAttribClassPoint, desc);
    for (std::size_t i = 0; i < a.size(); ++i) {
        a.set<std::int32_t>(i, 5);
    }

    return builder.finish();
}

GeoAttribCreateEntry
entry(const std::string& name,
      GeoAttribCreateTypeEnum type)
{
    GeoAttribCreateEntry e;
    e.name = name;
    e.type = type;

    return e;
}

struct Result {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings;
    GeoDetail detail;
};

Result
run(const GeoDetail& input,
    const GeoAttribCreateParams& params)
{
    Result r;
    GeoDetailBuilder builder(input);
    r.ok = GeoAttribCreate::createAttributes(builder, params, &r.error, &r.warnings);
    r.detail = builder.finish();

    return r;
}

GeoElementMask
leftPoints(const GeoDetail& d)
{
    GeoElementMask mask(d.elementOffsetSize(eGeoAttribClassPoint), 0);
    std::string error;
    EXPECT_TRUE(geoSelectElements(d, eGeoAttribClassPoint, "left", &mask, &error)) << error;

    return mask;
}
} // anonymous namespace

TEST(GeoAttribCreateTest, VectorColourWritesOnlyTheGroup)
{
    const GeoDetail input = gridWithLeftGroup();
    GeoAttribCreateParams p;
    p.group = "left";
    p.groupType = eGeoAttribCreateGroupPoints;
    GeoAttribCreateEntry e = entry("Cd", eGeoAttribCreateTypeVector);
    e.value = { 1., 0.5, 0.25, 0. };
    e.defaultValue = { 0.1, 0.1, 0.1, 0. };
    p.entries.push_back(e);
    const Result r = run(input, p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* cd = r.detail.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_NE(nullptr, cd);
    EXPECT_EQ(3, cd->tupleSize());
    EXPECT_EQ(eGeoTypeInfoColour, cd->typeInfo());
    const GeoElementMask left = leftPoints(r.detail);
    std::size_t inGroup = 0;
    r.detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const std::size_t o = std::size_t(point);
        if (left[o]) {
            ++inGroup;
            EXPECT_FLOAT_EQ(1.f, cd->get<float>(o, 0));
            EXPECT_FLOAT_EQ(0.5f, cd->get<float>(o, 1));
            EXPECT_FLOAT_EQ(0.25f, cd->get<float>(o, 2));
        } else {
            EXPECT_FLOAT_EQ(0.1f, cd->get<float>(o, 0));
            EXPECT_FLOAT_EQ(0.1f, cd->get<float>(o, 2));
        }
    });
    EXPECT_GT(inGroup, std::size_t(0));
}

TEST(GeoAttribCreateTest, GuessFromNameGivesTheQualifier)
{
    const GeoDetail input = gridWithLeftGroup();
    GeoAttribCreateParams p;
    p.entries.push_back(entry("N", eGeoAttribCreateTypeVector));
    GeoAttribCreateEntry uv = entry("uv", eGeoAttribCreateTypeFloat);
    uv.size = 2;
    p.entries.push_back(uv);
    GeoAttribCreateEntry plain = entry("weight", eGeoAttribCreateTypeFloat);
    p.entries.push_back(plain);
    GeoAttribCreateEntry explicitQualifier = entry("tint", eGeoAttribCreateTypeFloat);
    explicitQualifier.size = 3;
    explicitQualifier.qualifier = eGeoAttribCreateQualifierTextureCoord;
    p.entries.push_back(explicitQualifier);
    const Result r = run(input, p);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(eGeoTypeInfoNormal, r.detail.findAttribute(eGeoAttribClassPoint, "N")->typeInfo());
    EXPECT_EQ(eGeoTypeInfoTextureCoord, r.detail.findAttribute(eGeoAttribClassPoint, "uv")->typeInfo());
    EXPECT_EQ(eGeoTypeInfoNone, r.detail.findAttribute(eGeoAttribClassPoint, "weight")->typeInfo());
    EXPECT_EQ(eGeoTypeInfoTextureCoord, r.detail.findAttribute(eGeoAttribClassPoint, "tint")->typeInfo());
    EXPECT_EQ(eGeoTypeInfoNone, GeoAttribCreate::guessTypeInfo("N", 4));
    EXPECT_EQ(eGeoTypeInfoVector, GeoAttribCreate::guessTypeInfo("up", 3));
    EXPECT_EQ(eGeoTypeInfoQuaternion, GeoAttribCreate::guessTypeInfo("orient", 4));
    EXPECT_EQ(eGeoTypeInfoMatrix, GeoAttribCreate::guessTypeInfo("transform", 16));
}

TEST(GeoAttribCreateTest, AQualifierTheSizeCannotCarryIsAnError)
{
    GeoAttribCreateParams p;
    GeoAttribCreateEntry e = entry("q", eGeoAttribCreateTypeFloat);
    e.size = 2;
    e.qualifier = eGeoAttribCreateQualifierQuaternion;
    p.entries.push_back(e);
    const Result r = run(gridWithLeftGroup(), p);
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.empty());
}

TEST(GeoAttribCreateTest, AQualifierLeftOverFromAFloatTypeIsIgnored)
{
    GeoAttribCreateParams p;
    GeoAttribCreateEntry integer = entry("count", eGeoAttribCreateTypeInteger);
    integer.size = 3;
    integer.qualifier = eGeoAttribCreateQualifierPosition;
    p.entries.push_back(integer);
    GeoAttribCreateEntry floats = entry("samples", eGeoAttribCreateTypeFloatArray);
    floats.qualifier = eGeoAttribCreateQualifierColor;
    p.entries.push_back(floats);
    const Result r = run(gridWithLeftGroup(), p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* count = r.detail.findAttribute(eGeoAttribClassPoint, "count");
    ASSERT_NE(nullptr, count);
    EXPECT_EQ(eGeoTypeInfoNone, count->typeInfo());
    const GeoAttribute* samples = r.detail.findAttribute(eGeoAttribClassPoint, "samples");
    ASSERT_NE(nullptr, samples);
    EXPECT_EQ(eGeoTypeInfoNone, samples->typeInfo());
}

TEST(GeoAttribCreateTest, ExistingNameBetterWidensAndKeepsValues)
{
    const GeoDetail input = gridWithIntAttribute();
    GeoAttribCreateParams p;
    p.group = "left";
    p.groupType = eGeoAttribCreateGroupPoints;
    GeoAttribCreateEntry e = entry("foo", eGeoAttribCreateTypeFloat);
    e.size = 3;
    e.value = { 2., 3., 4., 0. };
    p.entries.push_back(e);
    const Result r = run(input, p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* foo = r.detail.findAttribute(eGeoAttribClassPoint, "foo");
    ASSERT_NE(nullptr, foo);
    EXPECT_EQ(eGeoStorageFloat32, foo->storage());
    EXPECT_EQ(3, foo->tupleSize());
    const GeoElementMask left = leftPoints(r.detail);
    r.detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const std::size_t o = std::size_t(point);
        if (left[o]) {
            EXPECT_FLOAT_EQ(2.f, foo->get<float>(o, 0));
            EXPECT_FLOAT_EQ(4.f, foo->get<float>(o, 2));
        } else {
            EXPECT_FLOAT_EQ(5.f, foo->get<float>(o, 0));
            EXPECT_FLOAT_EQ(0.f, foo->get<float>(o, 1));
        }
    });
}

TEST(GeoAttribCreateTest, ExistingNameErrorWarningAndReplace)
{
    const GeoDetail input = gridWithIntAttribute();
    GeoAttribCreateParams p;
    p.entries.push_back(entry("foo", eGeoAttribCreateTypeFloat));

    p.entries[0].existing = eGeoAttribCreateExistingError;
    Result r = run(input, p);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(std::string::npos, r.error.find("foo"));

    p.entries[0].existing = eGeoAttribCreateExistingWarning;
    r = run(input, p);
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_EQ(std::size_t(1), r.warnings.size());
    const GeoAttribute* kept = r.detail.findAttribute(eGeoAttribClassPoint, "foo");
    ASSERT_NE(nullptr, kept);
    EXPECT_EQ(eGeoStorageInt32, kept->storage());
    EXPECT_EQ(5, kept->get<std::int32_t>(0));

    p.entries[0].existing = eGeoAttribCreateExistingReplace;
    p.entries[0].writeValues = false;
    p.entries[0].defaultValue = { 7., 0., 0., 0. };
    r = run(input, p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* replaced = r.detail.findAttribute(eGeoAttribClassPoint, "foo");
    ASSERT_NE(nullptr, replaced);
    EXPECT_EQ(eGeoStorageFloat32, replaced->storage());
    EXPECT_FLOAT_EQ(7.f, replaced->get<float>(0));
}

TEST(GeoAttribCreateTest, DictionaryEntryWritesParsedJson)
{
    GeoAttribCreateParams p;
    GeoAttribCreateEntry e = entry("meta", eGeoAttribCreateTypeDictionary);
    e.cls = eGeoAttribCreateClassDetail;
    e.dictionary = "{\"a\": 1, \"b\": \"x\"}";
    p.entries.push_back(e);
    const Result r = run(gridWithLeftGroup(), p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* meta = r.detail.findAttribute(eGeoAttribClassDetail, "meta");
    ASSERT_NE(nullptr, meta);
    EXPECT_EQ(eGeoStorageDict, meta->storage());
    const GeoDictConstPtr dict = meta->getDict(0);
    ASSERT_TRUE(dict != nullptr);
    EXPECT_EQ(geoDictToJson(*geoDictFromJson("{\"b\":\"x\",\"a\":1}")), geoDictToJson(*dict));
}

TEST(GeoAttribCreateTest, InvalidJsonIsAnErrorWithTheOffset)
{
    const std::string text = "{\"a\": }";
    std::size_t offset = 0;
    try {
        (void)geoDictFromJson(text);
        FAIL() << "the text should not parse";
    } catch (const GeoDictJsonError& e) {
        offset = e.offset();
    }
    GeoAttribCreateParams p;
    GeoAttribCreateEntry e = entry("meta", eGeoAttribCreateTypeDictionary);
    e.dictionary = text;
    p.entries.push_back(e);
    const Result r = run(gridWithLeftGroup(), p);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(std::string::npos, r.error.find("character " + std::to_string(offset))) << r.error;
    EXPECT_EQ(std::string::npos, r.error.find("GeoDict JSON")) << r.error;
    EXPECT_EQ(std::string::npos, r.error.find("at offset")) << r.error;

    GeoAttribCreateParams wide;
    GeoAttribCreateEntry accented = entry("meta", eGeoAttribCreateTypeDictionary);
    accented.dictionary = "{\"\xc3\xa9\": }";
    wide.entries.push_back(accented);
    const Result w = run(gridWithLeftGroup(), wide);
    EXPECT_FALSE(w.ok);
    EXPECT_NE(std::string::npos, w.error.find("character 6")) << w.error;
}

TEST(GeoAttribCreateTest, GroupNumbersSkipTombstonedPoints)
{
    GeoDetailBuilder holed;
    const GeoOffset first = holed.appendPoints(4);
    const GeoOffset dead = first + 1;
    holed.deletePoints(std::span<const GeoOffset>(&dead, 1));
    const GeoDetail input = holed.finish();
    ASSERT_LT(GeoOffset(0), input.pointMap().tombstoneCount());

    GeoAttribCreateParams p;
    p.group = "1";
    p.groupType = eGeoAttribCreateGroupPoints;
    GeoAttribCreateEntry e = entry("w", eGeoAttribCreateTypeFloat);
    e.value = { 7., 0., 0., 0. };
    p.entries.push_back(e);
    const Result r = run(input, p);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(input.pointMap().offsetSize(), r.detail.pointMap().offsetSize());
    const GeoAttribute* w = r.detail.findAttribute(eGeoAttribClassPoint, "w");
    ASSERT_NE(nullptr, w);
    EXPECT_FLOAT_EQ(0.f, w->get<float>(std::size_t(first)));
    EXPECT_FLOAT_EQ(7.f, w->get<float>(std::size_t(first + 2)));
    EXPECT_FLOAT_EQ(0.f, w->get<float>(std::size_t(first + 3)));
}

TEST(GeoAttribCreateTest, ArraysGetNoValues)
{
    GeoAttribCreateParams p;
    p.entries.push_back(entry("list", eGeoAttribCreateTypeFloatArray));
    const Result r = run(gridWithLeftGroup(), p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* list = r.detail.findAttribute(eGeoAttribClassPoint, "list");
    ASSERT_NE(nullptr, list);
    EXPECT_TRUE(list->isArray());
    EXPECT_EQ(std::size_t(0), list->arrayLength(0));
}

TEST(GeoAttribCreateTest, EncodedNamesDecodeBack)
{
    EXPECT_EQ(std::string("xn__foobar_rla"), geoEncodeAttribName("foo:bar"));
    const char* names[] = { "foo:bar", "a b-c", "9lives", "", "xn__a", "caf\xC3\xA9", "\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87", "ok_name", "_" };
    for (const char* name : names) {
        const std::string encoded = geoEncodeAttribName(name);
        EXPECT_TRUE(geoIsValidAttribName(encoded)) << name;
        EXPECT_EQ(std::string(name), geoDecodeAttribName(encoded)) << name;
    }
    EXPECT_EQ(std::string("ok_name"), geoEncodeAttribName("ok_name"));
    EXPECT_EQ(std::string("xn__xn__a"), geoEncodeAttribName("xn__a"));
    EXPECT_EQ(std::string("plain"), geoDecodeAttribName("plain"));

    GeoAttribCreateParams p;
    p.encodeInvalidNames = true;
    p.entries.push_back(entry("foo:bar", eGeoAttribCreateTypeFloat));
    const Result r = run(gridWithLeftGroup(), p);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(nullptr, r.detail.findAttribute(eGeoAttribClassPoint, "xn__foobar_rla"));

    p.encodeInvalidNames = false;
    EXPECT_FALSE(run(gridWithLeftGroup(), p).ok);
}

TEST(GeoAttribCreateTest, EntriesReadTheInputNotEarlierEntries)
{
    const GeoDetail input = gridWithIntAttribute();
    GeoAttribCreateParams p;
    GeoAttribCreateEntry first = entry("foo", eGeoAttribCreateTypeFloat);
    first.size = 3;
    first.existing = eGeoAttribCreateExistingReplace;
    p.entries.push_back(first);
    GeoAttribCreateEntry second = entry("foo", eGeoAttribCreateTypeInteger);
    second.writeValues = false;
    p.entries.push_back(second);
    const Result r = run(input, p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* foo = r.detail.findAttribute(eGeoAttribClassPoint, "foo");
    ASSERT_NE(nullptr, foo);
    EXPECT_EQ(eGeoStorageInt32, foo->storage());
    EXPECT_EQ(1, foo->tupleSize());
    EXPECT_EQ(5, foo->get<std::int32_t>(0));
}

TEST(GeoAttribCreateTest, AGroupOfAnotherClassIsConverted)
{
    const GeoDetail input = gridWithLeftGroup();
    GeoAttribCreateParams p;
    p.group = "left";
    p.groupType = eGeoAttribCreateGroupPoints;
    GeoAttribCreateEntry e = entry("mark", eGeoAttribCreateTypeInteger);
    e.cls = eGeoAttribCreateClassPrimitive;
    e.value = { 1., 0., 0., 0. };
    p.entries.push_back(e);
    const Result r = run(input, p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* mark = r.detail.findAttribute(eGeoAttribClassPrimitive, "mark");
    ASSERT_NE(nullptr, mark);
    const GeoElementMask left = leftPoints(r.detail);
    r.detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = r.detail.primitiveVertices(prim);
        bool every = true;
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            every = every && left[std::size_t(r.detail.vertexPoint(v))];
        }
        EXPECT_EQ(every ? 1 : 0, mark->get<std::int32_t>(std::size_t(prim)));
    });
}
