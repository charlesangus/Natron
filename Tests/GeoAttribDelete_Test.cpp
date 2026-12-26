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

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "GeoDetailSame.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribDelete.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

static_assert(GeoAttribDelete::kNodeSpec.outputKind == eDataKindGeometry, "GeoAttribDelete produces geometry");
static_assert(sizeof(GeoAttribDelete::kInputs) / sizeof(GeoAttribDelete::kInputs[0]) == 2, "GeoAttribDelete has a Source and a Reference input");

namespace {

typedef std::array<std::vector<std::string>, kGeoAttribClassCount> NamesByClass;

std::vector<std::string>
attributeNames(const GeoDetail& d,
               GeoAttribClassEnum cls)
{
    std::vector<std::string> names;
    for (std::size_t i = 0; i < d.attributeCount(cls); ++i) {
        names.push_back(d.attribute(cls, i).name());
    }

    return names;
}

GeoAttribute&
addFloat(GeoDetailBuilder& builder,
         GeoAttribClassEnum cls,
         const std::string& name,
         int tupleSize)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = tupleSize;
    GeoAttribute& a = builder.addAttribute(cls, desc);
    for (std::size_t o = 0; o < a.size(); ++o) {
        for (int c = 0; c < tupleSize; ++c) {
            a.set<float>(o, 0.25f * float(o) + float(c), c);
        }
    }

    return a;
}

void
addString(GeoDetailBuilder& builder,
          GeoAttribClassEnum cls,
          const std::string& name,
          const std::string& stem)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageString;
    GeoAttribute& a = builder.addAttribute(cls, desc);
    for (std::size_t o = 0; o < a.size(); ++o) {
        a.setString(o, stem + std::to_string(o % 3));
    }
}

void
stripAttributes(GeoDetailBuilder& builder)
{
    const GeoDetail current = builder.detail();
    const GeoAttribClassEnum classes[] = { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail };
    for (GeoAttribClassEnum cls : classes) {
        for (const std::string& name : attributeNames(current, cls)) {
            if (!(cls == eGeoAttribClassPoint && name == GeoDetail::kPositionName)) {
                builder.removeAttribute(cls, name);
            }
        }
    }
}

// A 3x3 grid of quads carrying point P, Cd, N and id, vertex uv, primitive name and material and detail frame.
GeoDetail
sourceDetail()
{
    GeoShapeParams p;
    p.shape = eGeoShapeGrid;
    p.gridSize = { 3., 3. };
    p.gridRows = 3;
    p.gridColumns = 3;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);
    stripAttributes(builder);

    addFloat(builder, eGeoAttribClassPoint, "Cd", 3);
    addFloat(builder, eGeoAttribClassPoint, "N", 3);
    GeoAttributeDesc idDesc;
    idDesc.name = "id";
    idDesc.storage = eGeoStorageInt32;
    GeoAttribute& id = builder.addAttribute(eGeoAttribClassPoint, idDesc);
    for (std::size_t o = 0; o < id.size(); ++o) {
        id.set<std::int32_t>(o, std::int32_t(o) * 7);
    }
    addFloat(builder, eGeoAttribClassVertex, "uv", 3);
    addString(builder, eGeoAttribClassPrimitive, "name", "piece");
    addString(builder, eGeoAttribClassPrimitive, "material", "/mat/m");
    addFloat(builder, eGeoAttribClassDetail, "frame", 1);

    return builder.finish();
}

// A single card carrying point Cd and rest only.
GeoDetail
referenceDetail()
{
    GeoShapeParams p;
    p.shape = eGeoShapeGrid;
    p.gridRows = 1;
    p.gridColumns = 1;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);
    stripAttributes(builder);
    addFloat(builder, eGeoAttribClassPoint, "Cd", 3);
    addFloat(builder, eGeoAttribClassPoint, "rest", 3);

    return builder.finish();
}

struct Result {
    GeoDetail detail;
    NamesByClass removed;
    bool namedPosition = false;
};

Result
run(const GeoDetail& input,
    const GeoAttribDeleteParams& params,
    const GeoDetail* reference = nullptr)
{
    Result r;
    GeoDetailBuilder builder(input);
    r.removed = GeoAttribDelete::deleteAttributes(builder, params, reference, &r.namedPosition);
    r.detail = builder.finish();

    return r;
}

GeoAttribDeleteParams
withPattern(GeoAttribClassEnum cls,
            const std::string& pattern)
{
    GeoAttribDeleteParams p;
    p.patterns[std::size_t(cls)] = pattern;

    return p;
}

// The input with the given attributes removed directly, to compare a node result against.
GeoDetail
without(const GeoDetail& input,
        GeoAttribClassEnum cls,
        const std::vector<std::string>& names)
{
    GeoDetailBuilder builder(input);
    for (const std::string& name : names) {
        EXPECT_TRUE(builder.removeAttribute(cls, name)) << name;
    }

    return builder.finish();
}

// sourceDetail() with primitive group "top" and point group "pin".
GeoDetail
groupedDetail()
{
    GeoDetailBuilder builder(sourceDetail());
    GeoElementGroup& top = builder.addGroup(eGeoAttribClassPrimitive, "top");
    top.add(1);
    top.add(4);
    builder.addGroup(eGeoAttribClassPoint, "pin").add(0);

    return builder.finish();
}

// The input with every attribute but P removed.
GeoDetail
onlyPosition(const GeoDetail& input)
{
    GeoDetail out = without(input, eGeoAttribClassPoint, { "Cd", "N", "id" });
    out = without(out, eGeoAttribClassVertex, { "uv" });
    out = without(out, eGeoAttribClassPrimitive, { "name", "material" });

    return without(out, eGeoAttribClassDetail, { "frame" });
}

const std::vector<std::string> kNone;

struct PatternCase {
    const char* label;
    GeoAttribClassEnum cls;
    const char* pattern;
    std::vector<std::string> deleted;
    std::vector<std::string> kept;
};

class GeoAttribDeletePatternTest
    : public ::testing::TestWithParam<PatternCase> {
};

const PatternCase kPatternCases[] = {
    { "PointName", eGeoAttribClassPoint, "Cd", { "Cd" }, { "P", "N", "id" } },
    { "PointGlob", eGeoAttribClassPoint, "C?", { "Cd" }, { "P", "N", "id" } },
    { "PointStarExclusion", eGeoAttribClassPoint, "* ^N", { "Cd", "id" }, { "P", "N" } },
    { "PointNoMatch", eGeoAttribClassPoint, "missing*", {}, { "P", "Cd", "N", "id" } },
    { "VertexName", eGeoAttribClassVertex, "uv", { "uv" }, {} },
    { "VertexGlob", eGeoAttribClassVertex, "u*", { "uv" }, {} },
    { "VertexExclusion", eGeoAttribClassVertex, "* ^uv", {}, { "uv" } },
    { "PrimitiveName", eGeoAttribClassPrimitive, "material", { "material" }, { "name" } },
    { "PrimitiveGlob", eGeoAttribClassPrimitive, "*a*e*", { "name", "material" }, {} },
    { "PrimitiveExclusion", eGeoAttribClassPrimitive, "* ^name", { "material" }, { "name" } },
    { "DetailName", eGeoAttribClassDetail, "frame", { "frame" }, {} },
    { "DetailGlob", eGeoAttribClassDetail, "fr?me", { "frame" }, {} },
    { "DetailExclusion", eGeoAttribClassDetail, "f* ^frame", {}, { "frame" } },
};
} // anonymous namespace

TEST_P(GeoAttribDeletePatternTest, DeletesExactlyTheMatchingAttributes)
{
    const PatternCase& c = GetParam();
    const GeoDetail input = sourceDetail();
    const Result r = run(input, withPattern(c.cls, c.pattern));

    EXPECT_EQ(c.deleted, r.removed[std::size_t(c.cls)]) << c.label;
    EXPECT_EQ(c.kept, attributeNames(r.detail, c.cls)) << c.label;
    GeoDetailSame::expectSame(without(input, c.cls, c.deleted), r.detail);
    EXPECT_FALSE(r.namedPosition) << c.label;
}

INSTANTIATE_TEST_CASE_P(Patterns,
                        GeoAttribDeletePatternTest,
                        ::testing::ValuesIn(kPatternCases));

TEST(GeoAttribDeleteTest, EmptyPatternsChangeNothing)
{
    const GeoDetail input = sourceDetail();
    const Result r = run(input, GeoAttribDeleteParams());
    for (const std::vector<std::string>& names : r.removed) {
        EXPECT_TRUE(names.empty());
    }
    GeoDetailSame::expectSame(input, r.detail);
}

TEST(GeoAttribDeleteTest, EachClassReadsOnlyItsOwnPattern)
{
    const GeoDetail input = sourceDetail();
    GeoAttribDeleteParams p;
    p.patterns[eGeoAttribClassPoint] = "N";
    p.patterns[eGeoAttribClassVertex] = "uv";
    p.patterns[eGeoAttribClassPrimitive] = "name";
    p.patterns[eGeoAttribClassDetail] = "frame";
    const Result r = run(input, p);
    EXPECT_EQ((std::vector<std::string> { "P", "Cd", "id" }), attributeNames(r.detail, eGeoAttribClassPoint));
    EXPECT_EQ(kNone, attributeNames(r.detail, eGeoAttribClassVertex));
    EXPECT_EQ((std::vector<std::string> { "material" }), attributeNames(r.detail, eGeoAttribClassPrimitive));
    EXPECT_EQ(kNone, attributeNames(r.detail, eGeoAttribClassDetail));

    // A name of another class is not deleted from this one.
    const Result crossed = run(input, withPattern(eGeoAttribClassPoint, "uv name frame"));
    GeoDetailSame::expectSame(input, crossed.detail);
}

TEST(GeoAttribDeleteTest, DeleteNonSelectedKeepsOnlyTheMatches)
{
    const GeoDetail input = sourceDetail();
    GeoAttribDeleteParams p;
    p.deleteNonSelected = true;
    p.patterns[eGeoAttribClassPoint] = "Cd";
    p.patterns[eGeoAttribClassVertex] = "uv";
    p.patterns[eGeoAttribClassPrimitive] = "* ^material";
    p.patterns[eGeoAttribClassDetail] = "nothing";
    const Result r = run(input, p);
    EXPECT_EQ((std::vector<std::string> { "P", "Cd" }), attributeNames(r.detail, eGeoAttribClassPoint));
    EXPECT_EQ((std::vector<std::string> { "uv" }), attributeNames(r.detail, eGeoAttribClassVertex));
    EXPECT_EQ((std::vector<std::string> { "name" }), attributeNames(r.detail, eGeoAttribClassPrimitive));
    EXPECT_EQ(kNone, attributeNames(r.detail, eGeoAttribClassDetail));
    EXPECT_EQ((std::vector<std::string> { "N", "id" }), r.removed[eGeoAttribClassPoint]);
    EXPECT_EQ(kNone, r.removed[eGeoAttribClassVertex]);
    EXPECT_EQ((std::vector<std::string> { "material" }), r.removed[eGeoAttribClassPrimitive]);
    EXPECT_EQ((std::vector<std::string> { "frame" }), r.removed[eGeoAttribClassDetail]);

    GeoDetail expected = without(input, eGeoAttribClassPoint, { "N", "id" });
    expected = without(expected, eGeoAttribClassPrimitive, { "material" });
    expected = without(expected, eGeoAttribClassDetail, { "frame" });
    GeoDetailSame::expectSame(expected, r.detail);
}

TEST(GeoAttribDeleteTest, GroupsSurviveEveryPattern)
{
    const GeoDetail input = groupedDetail();
    GeoAttribDeleteParams all;
    for (std::string& pattern : all.patterns) {
        pattern = "*";
    }
    GeoDetailSame::expectSame(onlyPosition(input), run(input, all).detail);

    GeoAttribDeleteParams blankInverted;
    blankInverted.deleteNonSelected = true;
    GeoDetailSame::expectSame(onlyPosition(input), run(input, blankInverted).detail);
}

TEST(GeoAttribDeleteTest, DeletingAGroupNamedAttributeKeepsTheGroup)
{
    GeoDetailBuilder builder(groupedDetail());
    GeoAttributeDesc desc;
    desc.name = "group_top";
    desc.storage = eGeoStorageInt32;
    builder.addAttribute(eGeoAttribClassPrimitive, desc);
    const GeoDetail input = builder.finish();

    const Result r = run(input, withPattern(eGeoAttribClassPrimitive, "group_*"));
    EXPECT_EQ((std::vector<std::string> { "group_top" }), r.removed[eGeoAttribClassPrimitive]);
    GeoDetailSame::expectSame(groupedDetail(), r.detail);
}

TEST(GeoAttribDeleteTest, PositionSurvivesEveryPattern)
{
    const GeoDetail input = sourceDetail();

    const Result star = run(input, withPattern(eGeoAttribClassPoint, "*"));
    EXPECT_EQ((std::vector<std::string> { "P" }), attributeNames(star.detail, eGeoAttribClassPoint));
    EXPECT_FALSE(star.namedPosition);

    GeoAttribDeleteParams keepNothing;
    keepNothing.deleteNonSelected = true;
    const Result empty = run(input, keepNothing);
    EXPECT_EQ((std::vector<std::string> { "P" }), attributeNames(empty.detail, eGeoAttribClassPoint));
    EXPECT_EQ(kNone, attributeNames(empty.detail, eGeoAttribClassVertex));
    EXPECT_EQ(kNone, attributeNames(empty.detail, eGeoAttribClassPrimitive));
    EXPECT_EQ(kNone, attributeNames(empty.detail, eGeoAttribClassDetail));
    EXPECT_FALSE(empty.namedPosition);

    const GeoAttribute* p = empty.detail.findAttribute(eGeoAttribClassPoint, GeoDetail::kPositionName);
    ASSERT_NE(nullptr, p);
    EXPECT_EQ(input.pointCount(), empty.detail.pointCount());
    EXPECT_EQ(input.vertexCount(), empty.detail.vertexCount());
    EXPECT_EQ(input.primitiveCount(), empty.detail.primitiveCount());
    input.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        const std::array<double, 3> before = input.pointPosition(o);
        const std::array<double, 3> after = empty.detail.pointPosition(o);
        EXPECT_EQ(before, after);
    });
}

TEST(GeoAttribDeleteTest, NamingPositionExplicitlyIsReported)
{
    const GeoDetail input = sourceDetail();

    const Result named = run(input, withPattern(eGeoAttribClassPoint, "Cd P"));
    EXPECT_TRUE(named.namedPosition);
    EXPECT_EQ((std::vector<std::string> { "P", "N", "id" }), attributeNames(named.detail, eGeoAttribClassPoint));

    EXPECT_FALSE(run(input, withPattern(eGeoAttribClassPoint, "P ^P")).namedPosition);
    EXPECT_FALSE(run(input, withPattern(eGeoAttribClassVertex, "P")).namedPosition);

    GeoAttribDeleteParams keep = withPattern(eGeoAttribClassPoint, "P");
    keep.deleteNonSelected = true;
    const Result kept = run(input, keep);
    EXPECT_FALSE(kept.namedPosition);
    EXPECT_EQ((std::vector<std::string> { "P" }), attributeNames(kept.detail, eGeoAttribClassPoint));

    GeoAttribDeleteParams excluded = withPattern(eGeoAttribClassPoint, "* ^P");
    excluded.deleteNonSelected = true;
    EXPECT_TRUE(run(input, excluded).namedPosition);

    GeoAttribDeleteParams blank;
    blank.deleteNonSelected = true;
    EXPECT_FALSE(run(input, blank).namedPosition);
}

TEST(GeoAttribDeleteTest, PrependReferenceAddsTheReferenceNames)
{
    const GeoDetail input = sourceDetail();
    const GeoDetail reference = referenceDetail();

    GeoAttribDeleteParams p;
    p.prependReference = true;
    EXPECT_EQ(std::string("P Cd rest "), GeoAttribDelete::effectivePattern(p, eGeoAttribClassPoint, &reference));
    EXPECT_EQ(std::string(""), GeoAttribDelete::effectivePattern(p, eGeoAttribClassVertex, &reference));

    const Result r = run(input, p, &reference);
    EXPECT_EQ((std::vector<std::string> { "Cd" }), r.removed[eGeoAttribClassPoint]);
    EXPECT_EQ((std::vector<std::string> { "P", "N", "id" }), attributeNames(r.detail, eGeoAttribClassPoint));
    EXPECT_FALSE(r.namedPosition);
    GeoDetailSame::expectSame(without(input, eGeoAttribClassPoint, { "Cd" }), r.detail);

    // The typed pattern follows the reference names, so a ^ term can take one back.
    p.patterns[eGeoAttribClassPoint] = "id ^Cd";
    const Result excluded = run(input, p, &reference);
    EXPECT_EQ((std::vector<std::string> { "id" }), excluded.removed[eGeoAttribClassPoint]);

    // With Delete Non Selected the reference names are the ones kept.
    GeoAttribDeleteParams keep;
    keep.prependReference = true;
    keep.deleteNonSelected = true;
    const Result kept = run(input, keep, &reference);
    EXPECT_EQ((std::vector<std::string> { "P", "Cd" }), attributeNames(kept.detail, eGeoAttribClassPoint));
}

TEST(GeoAttribDeleteTest, ReferenceIsIgnoredWithoutPrependReference)
{
    const GeoDetail input = sourceDetail();
    const GeoDetail reference = referenceDetail();

    GeoAttribDeleteParams p;
    EXPECT_EQ(std::string(""), GeoAttribDelete::effectivePattern(p, eGeoAttribClassPoint, &reference));
    GeoDetailSame::expectSame(input, run(input, p, &reference).detail);

    p.prependReference = true;
    p.patterns[eGeoAttribClassPoint] = "N";
    const Result noReference = run(input, p, nullptr);
    EXPECT_EQ((std::vector<std::string> { "N" }), noReference.removed[eGeoAttribClassPoint]);
}

namespace {

class GeoAttribDeleteNodeTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _source = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        _delete = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOATTRIBDELETE));
        ASSERT_TRUE(_source != NULL);
        ASSERT_TRUE(_delete != NULL);
        connectNodes(_source, _delete, 0, true);
    }

    virtual void TearDown() OVERRIDE
    {
        NodePtr* nodes[] = { &_delete, &_reference, &_source };
        for (NodePtr* node : nodes) {
            if (*node) {
                appPTR->removeAllCacheEntriesForHolder(node->get(), true);
                (*node)->destroyNode(false, false);
                node->reset();
            }
        }
        BaseTest::TearDown();
    }

    void connectReference()
    {
        _reference = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        ASSERT_TRUE(_reference != NULL);
        connectNodes(_reference, _delete, 1, true);
    }

    KnobBoolPtr boolKnob(const char* name) const
    {
        return std::dynamic_pointer_cast<KnobBool>(_delete->getKnobByName(name));
    }

    KnobStringPtr stringKnob(const char* name) const
    {
        return std::dynamic_pointer_cast<KnobString>(_delete->getKnobByName(name));
    }

    GeoDetailConstPtr pull(const NodePtr& node)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(1.,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), false /*byPassCache*/), &detail, &error))
            << error;

        return detail;
    }

    std::string persistentMessage() const
    {
        QString message;
        int type = 0;
        _delete->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

    NodePtr _source;
    NodePtr _reference;
    NodePtr _delete;
};

struct KnobCase {
    const char* name;
    const char* label;
};

const KnobCase kStringKnobs[] = {
    { kGeoAttribDeleteParamPointAttributes, "Point Attributes" },
    { kGeoAttribDeleteParamVertexAttributes, "Vertex Attributes" },
    { kGeoAttribDeleteParamPrimitiveAttributes, "Primitive Attributes" },
    { kGeoAttribDeleteParamDetailAttributes, "Detail Attributes" },
};

const KnobCase kBoolKnobs[] = {
    { kGeoAttribDeleteParamDeleteNonSelected, "Delete Non Selected" },
    { kGeoAttribDeleteParamPrependReference, "Prepend Reference" },
};
} // anonymous namespace

TEST_F(GeoAttribDeleteNodeTest, EveryControlHasItsLabelAndDefault)
{
    for (const KnobCase& c : kStringKnobs) {
        const KnobStringPtr knob = stringKnob(c.name);
        ASSERT_TRUE(knob != NULL) << c.name;
        EXPECT_EQ(std::string(c.label), knob->getLabel());
        EXPECT_EQ(std::string(), knob->getDefaultValue(0));
        EXPECT_EQ(std::string(), knob->getValue());
    }
    for (const KnobCase& c : kBoolKnobs) {
        const KnobBoolPtr knob = boolKnob(c.name);
        ASSERT_TRUE(knob != NULL) << c.name;
        EXPECT_EQ(std::string(c.label), knob->getLabel());
        EXPECT_FALSE(knob->getDefaultValue(0));
        EXPECT_FALSE(knob->getValue());
    }
}

TEST_F(GeoAttribDeleteNodeTest, TheRenderHashChangesWithEveryControl)
{
    for (const KnobCase& c : kStringKnobs) {
        const KnobStringPtr knob = stringKnob(c.name);
        ASSERT_TRUE(knob != NULL) << c.name;
        const U64 before = _delete->getHashValue();
        knob->setValue(std::string("attr*"));
        EXPECT_NE(before, _delete->getHashValue()) << c.name;
    }
    for (const KnobCase& c : kBoolKnobs) {
        const KnobBoolPtr knob = boolKnob(c.name);
        ASSERT_TRUE(knob != NULL) << c.name;
        const U64 before = _delete->getHashValue();
        knob->setValue(true);
        EXPECT_NE(before, _delete->getHashValue()) << c.name;
    }
}

TEST_F(GeoAttribDeleteNodeTest, DeletesThroughTheNode)
{
    const GeoDetailConstPtr input = pull(_source);
    ASSERT_TRUE(input != NULL);
    ASSERT_TRUE(input->findAttribute(eGeoAttribClassVertex, "uv") != NULL);

    const KnobStringPtr vertex = stringKnob(kGeoAttribDeleteParamVertexAttributes);
    ASSERT_TRUE(vertex != NULL);
    vertex->setValue(std::string("uv"));
    const GeoDetailConstPtr output = pull(_delete);
    ASSERT_TRUE(output != NULL);
    EXPECT_TRUE(output->findAttribute(eGeoAttribClassVertex, "uv") == NULL);
    EXPECT_EQ(input->vertexCount(), output->vertexCount());
    EXPECT_EQ(input->attributeCount(eGeoAttribClassVertex) - 1, output->attributeCount(eGeoAttribClassVertex));
    EXPECT_EQ(std::string(), persistentMessage());
}

TEST_F(GeoAttribDeleteNodeTest, NamingPositionPostsAnInfoMessage)
{
    const KnobStringPtr point = stringKnob(kGeoAttribDeleteParamPointAttributes);
    ASSERT_TRUE(point != NULL);
    point->setValue(std::string("P"));
    const GeoDetailConstPtr output = pull(_delete);
    ASSERT_TRUE(output != NULL);
    EXPECT_TRUE(output->findAttribute(eGeoAttribClassPoint, GeoDetail::kPositionName) != NULL);
    EXPECT_FALSE(persistentMessage().empty());

    point->setValue(std::string());
    ASSERT_TRUE(pull(_delete) != NULL);
    EXPECT_EQ(std::string(), persistentMessage());

    point->setValue(std::string("P"));
    ASSERT_TRUE(pull(_delete) != NULL);
    EXPECT_FALSE(persistentMessage().empty());
}

TEST_F(GeoAttribDeleteNodeTest, ExcludingPositionWithDeleteNonSelectedPostsAnInfoMessage)
{
    const KnobStringPtr point = stringKnob(kGeoAttribDeleteParamPointAttributes);
    const KnobBoolPtr nonSelected = boolKnob(kGeoAttribDeleteParamDeleteNonSelected);
    ASSERT_TRUE(point != NULL);
    ASSERT_TRUE(nonSelected != NULL);
    nonSelected->setValue(true);
    point->setValue(std::string("* ^P"));
    EXPECT_FALSE(persistentMessage().empty());

    point->setValue(std::string("*"));
    EXPECT_EQ(std::string(), persistentMessage());
}

TEST_F(GeoAttribDeleteNodeTest, NoInputGivesNoGeometry)
{
    disconnectNodes(_source, _delete, true);
    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    ParallelRenderArgsSetter frameRenderArgs(1.,
                                             ViewIdx(0),
                                             true /*isRenderUserInteraction*/,
                                             false /*isSequential*/,
                                             abortInfo,
                                             _delete,
                                             0 /*textureIndex*/,
                                             getApp()->getTimeLine().get(),
                                             NodePtr(),
                                             false /*isAnalysis*/,
                                             false /*draftMode*/,
                                             RenderStatsPtr());
    GeoDetailConstPtr detail;
    std::string error;
    const EffectInstance::RenderRoIRetCode code = _delete->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), false /*byPassCache*/), &detail, &error);
    EXPECT_TRUE(detail == NULL || code != EffectInstance::eRenderRoIRetCodeOk);
}

TEST_F(GeoAttribDeleteNodeTest, PrependReferenceReadsTheReferenceInput)
{
    connectReference();
    const GeoDetailConstPtr input = pull(_source);
    ASSERT_TRUE(input != NULL);
    ASSERT_TRUE(input->attributeCount(eGeoAttribClassVertex) > 0);

    const GeoDetailConstPtr untouched = pull(_delete);
    ASSERT_TRUE(untouched != NULL);
    EXPECT_EQ(input->contentHash(), untouched->contentHash());

    const KnobBoolPtr prepend = boolKnob(kGeoAttribDeleteParamPrependReference);
    ASSERT_TRUE(prepend != NULL);
    prepend->setValue(true);
    const GeoDetailConstPtr output = pull(_delete);
    ASSERT_TRUE(output != NULL);
    EXPECT_EQ(0u, output->attributeCount(eGeoAttribClassVertex));
    ASSERT_EQ(1u, output->attributeCount(eGeoAttribClassPoint));
    EXPECT_EQ(std::string(GeoDetail::kPositionName), output->attribute(eGeoAttribClassPoint, 0).name());
    EXPECT_EQ(std::string(), persistentMessage());

    prepend->setValue(false);
    const GeoDetailConstPtr restored = pull(_delete);
    ASSERT_TRUE(restored != NULL);
    EXPECT_EQ(input->contentHash(), restored->contentHash());

    NodePtr trimmed = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOATTRIBDELETE));
    ASSERT_TRUE(trimmed != NULL);
    connectNodes(_source, trimmed, 0, true);
    const KnobStringPtr trimmedVertex = std::dynamic_pointer_cast<KnobString>(trimmed->getKnobByName(kGeoAttribDeleteParamVertexAttributes));
    ASSERT_TRUE(trimmedVertex != NULL);
    disconnectNodes(_reference, _delete, true);
    connectNodes(trimmed, _delete, 1, true);

    prepend->setValue(true);
    const GeoDetailConstPtr full = pull(_delete);
    ASSERT_TRUE(full != NULL);
    trimmedVertex->setValue(std::string("*"));
    const GeoDetailConstPtr fewer = pull(_delete);
    ASSERT_TRUE(fewer != NULL);
    EXPECT_NE(full->contentHash(), fewer->contentHash());

    appPTR->removeAllCacheEntriesForHolder(trimmed.get(), true);
    trimmed->destroyNode(false, false);
}
