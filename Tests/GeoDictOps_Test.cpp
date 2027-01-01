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
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoDict.h"
#include "Engine/Geo/GeoDictJson.h"
#include "Engine/Geo/GeoFileFormat.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoSpreadsheet.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoCopyToPoints.h"
#include "Engine/Nodes/Geometry/GeoDelete.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoSubdivide.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"

NATRON_NAMESPACE_USING

namespace {

constexpr const char* kMeta = "meta";

GeoDictConstPtr
sampleDict(std::int64_t id)
{
    return GeoDict::make({ { "id", GeoDictValue(id) }, { "name", GeoDictValue("piece") }, { "weight", GeoDictValue(0.5) } });
}

GeoAttributeDesc
dictDesc(const char* name,
         bool isArray = false)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageDict;
    desc.isArray = isArray;

    return desc;
}

// A unit cube whose six primitives carry the dicts of ids idBase .. idBase + 5.
GeoDetail
dictCube(std::int64_t idBase)
{
    GeoShapeParams params;
    params.shape = eGeoShapeCube;
    params.cubeSubdivisions = { 1, 1, 1 };
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);
    GeoAttribute& meta = builder.addAttribute(eGeoAttribClassPrimitive, dictDesc(kMeta));
    builder.detail().primitiveMap().forEachLive([&](GeoIndex index, GeoOffset primitive) {
        meta.setDict(std::size_t(primitive), sampleDict(idBase + index));
    });

    return builder.finish();
}

std::vector<std::int64_t>
primitiveIds(const GeoDetail& d)
{
    std::vector<std::int64_t> ids;
    const GeoAttribute* meta = d.findAttribute(eGeoAttribClassPrimitive, kMeta);
    if (!meta) {
        ADD_FAILURE() << "no primitive dict attribute";

        return ids;
    }
    d.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        const GeoDictConstPtr dict = meta->getDict(std::size_t(primitive));
        const GeoDictValue* id = dict->find("id");
        ids.push_back(id ? id->asInt() : -1);
    });

    return ids;
}

std::map<std::int64_t, int>
idCounts(const GeoDetail& d)
{
    std::map<std::int64_t, int> counts;
    for (const std::int64_t id : primitiveIds(d)) {
        ++counts[id];
    }

    return counts;
}

void
expectWholeDicts(const GeoDetail& d)
{
    const GeoAttribute* meta = d.findAttribute(eGeoAttribClassPrimitive, kMeta);
    ASSERT_NE(nullptr, meta);
    d.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        const GeoDictConstPtr dict = meta->getDict(std::size_t(primitive));
        EXPECT_EQ(*sampleDict(dict->find("id")->asInt()), *dict);
    });
}
} // namespace

TEST(GeoDictOps, MergeRemapsTheSecondInputsTableIntoTheFirst)
{
    const GeoDetailConstPtr a = std::make_shared<const GeoDetail>(dictCube(0));
    // Id 3 is in both tables, at different indices.
    const GeoDetailConstPtr b = std::make_shared<const GeoDetail>(dictCube(3));
    std::vector<std::string> warnings;
    const std::vector<GeoDetailConstPtr> inputs = { a, b };
    const GeoDetail out = GeoMerge::merge(inputs, &warnings);
    EXPECT_TRUE(warnings.empty());

    const std::vector<std::int64_t> expected = { 0, 1, 2, 3, 4, 5, 3, 4, 5, 6, 7, 8 };
    EXPECT_EQ(expected, primitiveIds(out));
    expectWholeDicts(out);
    const GeoAttribute* meta = out.findAttribute(eGeoAttribClassPrimitive, kMeta);
    ASSERT_NE(nullptr, meta);
    EXPECT_EQ(std::size_t(1 + 9), meta->dictTable().size());
}

TEST(GeoDictOps, MergeAgainstANonDictFollowsTheIncompatibleTypeRule)
{
    GeoDetailBuilder builder;
    GeoShapeParams params;
    params.shape = eGeoShapeCube;
    params.cubeSubdivisions = { 1, 1, 1 };
    buildGeoShape(params, builder);
    GeoAttributeDesc plain;
    plain.name = kMeta;
    plain.storage = eGeoStorageInt32;
    builder.addAttribute(eGeoAttribClassPrimitive, plain);
    const GeoDetailConstPtr nonDict = std::make_shared<const GeoDetail>(builder.finish());
    const GeoDetailConstPtr dict = std::make_shared<const GeoDetail>(dictCube(0));

    std::vector<std::string> warnings;
    const std::vector<GeoDetailConstPtr> inputs = { dict, nonDict };
    const GeoDetail out = GeoMerge::merge(inputs, &warnings);
    EXPECT_EQ(std::size_t(1), warnings.size());
    const GeoAttribute* meta = out.findAttribute(eGeoAttribClassPrimitive, kMeta);
    ASSERT_NE(nullptr, meta);
    EXPECT_EQ(eGeoStorageDict, meta->storage());
    const std::vector<std::int64_t> ids = primitiveIds(out);
    ASSERT_EQ(std::size_t(12), ids.size());
    for (std::size_t i = 6; i < ids.size(); ++i) {
        EXPECT_EQ(-1, ids[i]);
    }
}

TEST(GeoDictOps, DeleteThenDefragmentKeepsTheSurvivorsDicts)
{
    GeoDetailBuilder builder(dictCube(0));
    GeoElementGroup& group = builder.addGroup(eGeoAttribClassPrimitive, "gone");
    group.add(builder.detail().primitiveMap().offsetFromIndex(0));
    group.add(builder.detail().primitiveMap().offsetFromIndex(2));
    GeoDeleteParams params;
    params.group = "gone";
    params.groupType = eGeoSelectionClassPrimitives;
    std::string error;
    ASSERT_TRUE(GeoDelete::deleteElements(builder, params, &error)) << error;
    builder.defragment();
    const GeoDetail out = builder.finish();

    const std::vector<std::int64_t> expected = { 1, 3, 4, 5 };
    EXPECT_EQ(expected, primitiveIds(out));
    expectWholeDicts(out);
}

TEST(GeoDictOps, SubdivideGivesEveryChildItsParentsDict)
{
    GeoDetailBuilder builder(dictCube(0));
    std::string error;
    ASSERT_TRUE(subdivideGeometry(builder, GeoSubdivideParams(), &error)) << error;
    const GeoDetail out = builder.finish();

    EXPECT_EQ(GeoIndex(24), out.primitiveCount());
    expectWholeDicts(out);
    for (const auto& [id, count] : idCounts(out)) {
        EXPECT_GE(id, 0);
        EXPECT_LE(id, 5);
        EXPECT_EQ(4, count);
    }
}

TEST(GeoDictOps, CopyToPointsCopiesTheDicts)
{
    const GeoDetailConstPtr source = std::make_shared<const GeoDetail>(dictCube(0));
    GeoDetailBuilder targetBuilder;
    const GeoOffset first = targetBuilder.appendPoints(3);
    for (int i = 0; i < 3; ++i) {
        targetBuilder.setPointPosition(first + i, 10. * i, 0., 0.);
    }
    const GeoDetail target = targetBuilder.finish();

    GeoDetailBuilder out;
    std::string error;
    ASSERT_TRUE(copyGeometryToPoints(source, target, GeoCopyToPointsParams(), out, &error)) << error;
    const GeoDetail result = out.finish();

    EXPECT_EQ(GeoIndex(18), result.primitiveCount());
    expectWholeDicts(result);
    const std::map<std::int64_t, int> counts = idCounts(result);
    EXPECT_EQ(std::size_t(6), counts.size());
    for (const auto& [id, count] : counts) {
        EXPECT_EQ(3, count) << id;
    }
}

TEST(GeoDictOps, TransformLeavesTheDictsAndTheirTableShared)
{
    const GeoDetail input = dictCube(0);
    GeoDetailBuilder builder(input);
    GeoTransformParams params;
    params.translate = { 1., 2., 3. };
    std::string error;
    ASSERT_TRUE(GeoTransform::apply(builder, params, &error)) << error;
    const GeoDetail out = builder.finish();

    EXPECT_EQ(primitiveIds(input), primitiveIds(out));
    EXPECT_EQ(&input.findAttribute(eGeoAttribClassPrimitive, kMeta)->dictTable(),
              &out.findAttribute(eGeoAttribClassPrimitive, kMeta)->dictTable());
}

TEST(GeoDictOps, AKernelThatDoesNotTouchTheDictKeepsItShared)
{
    const GeoDetail input = dictCube(0);
    const GeoDetail* inputs[] = { &input };
    const GeoKernelRunResult result = geoKernelRun("@P.y += 1;", eGeoAttribClassPoint, std::span<const GeoDetail* const>(inputs), GeoKernelRunOptions());
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    EXPECT_EQ(primitiveIds(input), primitiveIds(result.detail));
    EXPECT_EQ(&input.findAttribute(eGeoAttribClassPrimitive, kMeta)->dictTable(),
              &result.detail.findAttribute(eGeoAttribClassPrimitive, kMeta)->dictTable());
}

TEST(GeoDictOps, AKernelReadingTheDictAsAFloatFailsNamingIt)
{
    const GeoDetail input = dictCube(0);
    const GeoDetail* inputs[] = { &input };
    const GeoKernelRunResult result = geoKernelRun("f@out = f@meta;", eGeoAttribClassPrimitive, std::span<const GeoDetail* const>(inputs), GeoKernelRunOptions());
    EXPECT_EQ(KernelRunStatus::eFailed, result.status);
    EXPECT_NE(std::string::npos, result.error.find("meta")) << result.error;
}

TEST(GeoDictOps, TheSpreadsheetCellIsTheJsonAndTheTooltipTheWholeValue)
{
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(dictCube(0));
    const GeoDetailSpreadsheetSource source(detail);
    const std::vector<GeoSpreadsheetColumn>& columns = source.columns(eGeoAttribClassPrimitive);
    int column = -1;
    for (std::size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].name == kMeta) {
            column = int(i);
        }
    }
    ASSERT_GE(column, 0);
    EXPECT_TRUE(columns[std::size_t(column)].hasFullValue);

    std::vector<std::string> cells;
    const int requested[] = { column };
    source.readCells(eGeoAttribClassPrimitive, 0, 6, std::span<const int>(requested), cells);
    ASSERT_EQ(std::size_t(6), cells.size());
    for (std::size_t row = 0; row < cells.size(); ++row) {
        const std::string json = geoDictToJson(*sampleDict(std::int64_t(row)));
        EXPECT_EQ(json, cells[row]);
        EXPECT_EQ(json, source.fullValue(eGeoAttribClassPrimitive, column, std::int64_t(row)));
    }
}

TEST(GeoDictOps, ALongDictIsShortenedInTheCellButNotInTheTooltip)
{
    GeoDetailBuilder builder;
    builder.appendPoints(1);
    GeoAttribute& meta = builder.addAttribute(eGeoAttribClassPoint, dictDesc(kMeta));
    const GeoDictConstPtr big = GeoDict::make({ { "text", GeoDictValue(std::string(300, 'x')) } });
    meta.setDict(0, big);
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(builder.finish());
    const GeoDetailSpreadsheetSource source(detail);
    const std::vector<GeoSpreadsheetColumn>& columns = source.columns(eGeoAttribClassPoint);
    int column = -1;
    for (std::size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].name == kMeta) {
            column = int(i);
        }
    }
    ASSERT_GE(column, 0);

    std::vector<std::string> cells;
    const int requested[] = { column };
    source.readCells(eGeoAttribClassPoint, 0, 1, std::span<const int>(requested), cells);
    ASSERT_EQ(std::size_t(1), cells.size());
    EXPECT_LT(cells[0].size(), std::size_t(120));
    EXPECT_EQ(geoDictToJson(*big), source.fullValue(eGeoAttribClassPoint, column, 0));
}

TEST(GeoDictOps, DictAttributesRoundTripThroughTheGeometryFile)
{
    GeoDetailBuilder builder(dictCube(0));
    GeoAttribute& list = builder.addAttribute(eGeoAttribClassPrimitive, dictDesc("metaList", true));
    GeoAttribute& note = builder.addAttribute(eGeoAttribClassDetail, dictDesc("note"));
    note.setDict(0, sampleDict(42));
    builder.detail().primitiveMap().forEachLive([&](GeoIndex index, GeoOffset primitive) {
        const std::vector<GeoDictConstPtr> values = { sampleDict(index), sampleDict(index + 10) };
        list.setDictArray(std::size_t(primitive), std::span<const GeoDictConstPtr>(values));
    });
    const GeoDetail original = builder.finish();

    const std::vector<unsigned char> bytes = geoFileEncode(original);
    const GeoDetail back = geoFileDecode(bytes, "memory");
    EXPECT_EQ(original.contentHash(), back.contentHash());
    EXPECT_EQ(primitiveIds(original), primitiveIds(back));

    const GeoAttribute* noteBack = back.findAttribute(eGeoAttribClassDetail, "note");
    ASSERT_NE(nullptr, noteBack);
    EXPECT_EQ(eGeoStorageDict, noteBack->storage());
    EXPECT_EQ(*sampleDict(42), *noteBack->getDict(0));
    const GeoAttribute* listBack = back.findAttribute(eGeoAttribClassPrimitive, "metaList");
    ASSERT_NE(nullptr, listBack);
    std::vector<GeoDictConstPtr> values;
    listBack->getDictArray(std::size_t(back.primitiveMap().offsetFromIndex(2)), values);
    ASSERT_EQ(std::size_t(2), values.size());
    EXPECT_EQ(*sampleDict(12), *values[1]);
}

namespace {

GeoDictConstPtr
typedDict()
{
    return GeoDict::make({
        { "count", GeoDictValue(7) },
        { "ratio", GeoDictValue(2.75) },
        { "label", GeoDictValue("piece") },
        { "dir", GeoDictValue(std::vector<double> { 1., 2., 3. }) },
        { "ids", GeoDictValue(std::vector<std::int64_t> { 4, 5, 6 }) },
        { "pair", GeoDictValue(std::vector<double> { 1., 2. }) },
        { "child", GeoDictValue(GeoDict::make({ { "depth", GeoDictValue(1) } })) },
        { "big", GeoDictValue(std::int64_t(1) << 40) },
    });
}

GeoDetail
typedPoint()
{
    GeoDetailBuilder builder;
    builder.appendPoints(1);
    GeoAttribute& meta = builder.addAttribute(eGeoAttribClassPoint, dictDesc(kMeta));
    meta.setDict(0, typedDict());

    return builder.finish();
}

GeoKernelRunResult
runOnTypedPoint(const char* source)
{
    const GeoDetail input = typedPoint();
    const GeoDetail* inputs[] = { &input };

    return geoKernelRun(source, eGeoAttribClassPoint, std::span<const GeoDetail* const>(inputs), GeoKernelRunOptions());
}

const GeoAttribute&
pointAttribute(const GeoDetail& d, const char* name)
{
    const GeoAttribute* a = d.findAttribute(eGeoAttribClassPoint, name);
    if (!a) {
        throw std::runtime_error(std::string("no point attribute ") + name);
    }

    return *a;
}

std::int32_t
pointInt(const GeoDetail& d, const char* name)
{
    return pointAttribute(d, name).get<std::int32_t>(std::size_t(d.pointMap().offsetFromIndex(0)));
}

float
pointFloat(const GeoDetail& d, const char* name, int component = 0)
{
    return pointAttribute(d, name).get<float>(std::size_t(d.pointMap().offsetFromIndex(0)), component);
}

std::string
pointString(const GeoDetail& d, const char* name)
{
    return std::string(pointAttribute(d, name).getString(std::size_t(d.pointMap().offsetFromIndex(0))));
}

GeoDictConstPtr
pointDict(const GeoDetail& d, const char* name)
{
    return pointAttribute(d, name).getDict(std::size_t(d.pointMap().offsetFromIndex(0)));
}
} // namespace

TEST(GeoDictOps, AKernelReadsAndWritesTheDict)
{
    const GeoDetail input = dictCube(0);
    const GeoDetail* inputs[] = { &input };
    const GeoKernelRunResult result = geoKernelRun("d@copy = d@meta; d@meta = setkey(d@meta, \"tag\", \"edited\");", eGeoAttribClassPrimitive,
                                                   std::span<const GeoDetail* const>(inputs), GeoKernelRunOptions());
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    const GeoAttribute* before = input.findAttribute(eGeoAttribClassPrimitive, kMeta);
    const GeoAttribute* meta = result.detail.findAttribute(eGeoAttribClassPrimitive, kMeta);
    const GeoAttribute* copy = result.detail.findAttribute(eGeoAttribClassPrimitive, "copy");
    ASSERT_NE(nullptr, meta);
    ASSERT_NE(nullptr, copy);
    EXPECT_EQ(eGeoStorageDict, copy->storage());
    EXPECT_EQ(primitiveIds(input), primitiveIds(result.detail));
    result.detail.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        const GeoDictConstPtr original = before->getDict(std::size_t(primitive));
        // An unchanged dict goes back as the same shared value.
        EXPECT_EQ(original.get(), copy->getDict(std::size_t(primitive)).get());
        const GeoDictConstPtr edited = meta->getDict(std::size_t(primitive));
        EXPECT_EQ(*original->withValue("tag", GeoDictValue("edited")), *edited);
    });
}

TEST(GeoDictOps, AWrittenDictHoldsEveryType)
{
    const GeoKernelRunResult result = runOnTypedPoint(
        "d@meta = setkey(d@meta, \"count\", 8);\n"
        "d@meta = setkey(d@meta, \"ratio\", 0.25);\n"
        "d@meta = setkey(d@meta, \"label\", \"new\");\n"
        "d@meta = setkey(d@meta, \"dir\", set(4.0, 5.0, 6.0));\n"
        "d@meta = setkey(d@meta, \"child\", dict());\n"
        "d@meta = setkey(d@meta, \"pair\", 3);\n");
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    const GeoDictConstPtr d = pointDict(result.detail, kMeta);
    ASSERT_NE(nullptr, d);
    EXPECT_EQ(8u, d->size());
    EXPECT_EQ(8, d->find("count")->asInt());
    EXPECT_DOUBLE_EQ(0.25, d->find("ratio")->asFloat());
    EXPECT_EQ("new", d->find("label")->asString());
    EXPECT_EQ((std::vector<double> { 4., 5., 6. }), d->find("dir")->asFloatArray());
    EXPECT_TRUE(d->find("child")->asDict()->isEmpty());
    EXPECT_EQ(eGeoDictValueTypeInt, d->find("pair")->type());
    EXPECT_EQ(3, d->find("pair")->asInt());
    EXPECT_EQ((std::vector<std::int64_t> { 4, 5, 6 }), d->find("ids")->asIntArray());
}

TEST(GeoDictOps, SetkeyAddsAKeyToANewDict)
{
    const GeoKernelRunResult result = runOnTypedPoint("d@fresh = setkey(setkey(dict(), \"b\", 2), \"a\", 1);");
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    const GeoDictConstPtr d = pointDict(result.detail, "fresh");
    EXPECT_EQ(*GeoDict::make({ { "a", GeoDictValue(1) }, { "b", GeoDictValue(2) } }), *d);
}

TEST(GeoDictOps, SetkeyRejectsANaN)
{
    const GeoKernelRunResult result = runOnTypedPoint("float z = getfloat(d@meta, \"missing\", 0.0); d@meta = setkey(d@meta, \"bad\", z / z);");
    EXPECT_EQ(KernelRunStatus::eFailed, result.status);
    EXPECT_NE(std::string::npos, result.error.find("NaN")) << result.error;
}

TEST(GeoDictOps, KeysListsTheKeysInOrder)
{
    const GeoKernelRunResult result = runOnTypedPoint(
        "string k[] = keys(d@meta);\n"
        "i@n = len(k); s@first = k[0]; s@last = k[len(k) - 1];\n"
        "i@none = len(keys(dict()));\n");
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    EXPECT_EQ(8, pointInt(result.detail, "n"));
    EXPECT_EQ("big", pointString(result.detail, "first"));
    EXPECT_EQ("ratio", pointString(result.detail, "last"));
    EXPECT_EQ(0, pointInt(result.detail, "none"));
}

TEST(GeoDictOps, HaskeyTellsAPresentKeyFromAMissingOne)
{
    const GeoKernelRunResult result = runOnTypedPoint("i@yes = haskey(d@meta, \"count\"); i@no = haskey(d@meta, \"missing\");");
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    EXPECT_EQ(1, pointInt(result.detail, "yes"));
    EXPECT_EQ(0, pointInt(result.detail, "no"));
}

TEST(GeoDictOps, GetintGivesTheDefaultForAMissingOrWrongTypedKey)
{
    const GeoKernelRunResult result = runOnTypedPoint(
        "i@hit = getint(d@meta, \"count\", -1);\n"
        "i@missing = getint(d@meta, \"missing\", -1);\n"
        "i@wrong = getint(d@meta, \"label\", -1);\n"
        "i@truncated = getint(d@meta, \"ratio\", -1);\n"
        "i@big = getint(d@meta, \"big\", -1);\n");
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    EXPECT_EQ(7, pointInt(result.detail, "hit"));
    EXPECT_EQ(-1, pointInt(result.detail, "missing"));
    EXPECT_EQ(-1, pointInt(result.detail, "wrong"));
    EXPECT_EQ(2, pointInt(result.detail, "truncated"));
    EXPECT_EQ(std::numeric_limits<std::int32_t>::max(), pointInt(result.detail, "big"));
}

TEST(GeoDictOps, GetfloatGivesTheDefaultForAMissingOrWrongTypedKey)
{
    const GeoKernelRunResult result = runOnTypedPoint(
        "f@hit = getfloat(d@meta, \"ratio\", -1.5);\n"
        "f@missing = getfloat(d@meta, \"missing\", -1.5);\n"
        "f@wrong = getfloat(d@meta, \"label\", -1.5);\n"
        "f@fromInt = getfloat(d@meta, \"count\", -1.5);\n");
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    EXPECT_FLOAT_EQ(2.75f, pointFloat(result.detail, "hit"));
    EXPECT_FLOAT_EQ(-1.5f, pointFloat(result.detail, "missing"));
    EXPECT_FLOAT_EQ(-1.5f, pointFloat(result.detail, "wrong"));
    EXPECT_FLOAT_EQ(7.f, pointFloat(result.detail, "fromInt"));
}

TEST(GeoDictOps, GetstringGivesTheDefaultForAMissingOrWrongTypedKey)
{
    const GeoKernelRunResult result = runOnTypedPoint(
        "s@hit = getstring(d@meta, \"label\", \"none\");\n"
        "s@missing = getstring(d@meta, \"missing\", \"none\");\n"
        "s@wrong = getstring(d@meta, \"count\", \"none\");\n");
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    EXPECT_EQ("piece", pointString(result.detail, "hit"));
    EXPECT_EQ("none", pointString(result.detail, "missing"));
    EXPECT_EQ("none", pointString(result.detail, "wrong"));
}

TEST(GeoDictOps, GetvectorGivesTheDefaultForAMissingOrWrongTypedKey)
{
    const GeoKernelRunResult result = runOnTypedPoint(
        "vector fallback = set(9.0, 9.0, 9.0);\n"
        "v@hit = getvector(d@meta, \"dir\", fallback);\n"
        "v@fromInts = getvector(d@meta, \"ids\", fallback);\n"
        "v@missing = getvector(d@meta, \"missing\", fallback);\n"
        "v@short = getvector(d@meta, \"pair\", fallback);\n"
        "v@wrong = getvector(d@meta, \"label\", fallback);\n");
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    const struct {
        const char* name;
        float expected[3];
    } cases[] = {
        { "hit", { 1.f, 2.f, 3.f } },
        { "fromInts", { 4.f, 5.f, 6.f } },
        { "missing", { 9.f, 9.f, 9.f } },
        { "short", { 9.f, 9.f, 9.f } },
        { "wrong", { 9.f, 9.f, 9.f } },
    };
    for (const auto& c : cases) {
        for (int k = 0; k < 3; ++k) {
            EXPECT_FLOAT_EQ(c.expected[k], pointFloat(result.detail, c.name, k)) << c.name << "[" << k << "]";
        }
    }
}

TEST(GeoDictOps, GetdictGivesTheDefaultForAMissingOrWrongTypedKey)
{
    const GeoKernelRunResult result = runOnTypedPoint(
        "dict fallback = setkey(dict(), \"depth\", 5);\n"
        "i@hit = getint(getdict(d@meta, \"child\", fallback), \"depth\", -1);\n"
        "i@missing = getint(getdict(d@meta, \"missing\", fallback), \"depth\", -1);\n"
        "i@wrong = getint(getdict(d@meta, \"count\", fallback), \"depth\", -1);\n");
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    EXPECT_EQ(1, pointInt(result.detail, "hit"));
    EXPECT_EQ(5, pointInt(result.detail, "missing"));
    EXPECT_EQ(5, pointInt(result.detail, "wrong"));
}
