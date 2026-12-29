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

#include <QString>

#include "BaseTest.h"
#include "NativePluginIdentity.h"

#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/VDBVectorMerge.h"
#include "Engine/Nodes/Geometry/VDBVectorSplit.h"

NATRON_NAMESPACE_USING

namespace {

std::vector<std::string>
vdbNames(const GeoDetail& d)
{
    std::vector<std::string> names;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (d.primitiveType(prim) == eGeoPrimitiveVDB) {
            names.emplace_back(geoVDBName(d, prim));
        }
    });

    return names;
}

GeoVDBGridBaseConstPtr
vdbNamed(const GeoDetail& d,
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

// Active and inactive voxels, an active and an inactive tile, all with distinct values, on a
// transform that is neither unit nor centred.
template <typename GridT>
typename GridT::Ptr
velocity()
{
    geoInitializeOpenVDB();
    using VecT = typename GridT::ValueType;
    using ElementT = typename VecT::value_type;
    typename GridT::Ptr grid = GridT::create(VecT(ElementT(0.25), ElementT(-0.5), ElementT(2)));
    openvdb::math::Transform::Ptr transform = openvdb::math::Transform::createLinearTransform(0.3);
    transform->postTranslate(openvdb::Vec3d(1., -2., 0.5));
    grid->setTransform(transform);
    grid->setVectorType(openvdb::VEC_CONTRAVARIANT_RELATIVE);
    typename GridT::Accessor acc = grid->getAccessor();
    for (int x = -3; x < 6; ++x) {
        for (int y = 0; y < 4; ++y) {
            for (int z = -2; z < 3; ++z) {
                const VecT v(ElementT(x) * ElementT(0.125), ElementT(y) - ElementT(1.5), ElementT(x * y + z));
                if (((x + y + z) % 3) == 0) {
                    acc.setValueOff(openvdb::Coord(x, y, z), v);
                } else {
                    acc.setValueOn(openvdb::Coord(x, y, z), v);
                }
            }
        }
    }
    grid->tree().addTile(1, openvdb::Coord(64, 0, 0), VecT(ElementT(1), ElementT(2), ElementT(3)), true);
    grid->tree().addTile(1, openvdb::Coord(0, 64, 0), VecT(ElementT(-1), ElementT(5), ElementT(7)), false);

    return grid;
}

template <typename GridT>
void
expectSplitMergeRoundTrip()
{
    const typename GridT::Ptr source = velocity<GridT>();
    GeoDetailBuilder b;
    geoAppendVDB(b, source, "vel");
    geoAppendVDB(b, openvdb::FloatGrid::create(1.f), "density");

    std::string error;
    VDBNotes notes;
    ASSERT_TRUE(VDBVectorSplit::apply(b, VDBVectorSplitParams(), &notes, &error)) << error;
    EXPECT_TRUE(notes.warnings.empty());
    const GeoDetail split = b.finish();
    EXPECT_EQ(vdbNames(split), (std::vector<std::string> { "density", "vel.x", "vel.y", "vel.z" }));
    const GeoVDBGridBaseConstPtr y = vdbNamed(split, "vel.y");
    ASSERT_NE(y, nullptr);
    EXPECT_EQ(y->valueType(), std::string(openvdb::typeNameAsString<typename GridT::ValueType::value_type>()));
    EXPECT_EQ(y->activeVoxelCount(), source->activeVoxelCount());
    EXPECT_TRUE(y->transform() == source->transform());

    GeoDetailBuilder m(split);
    ASSERT_TRUE(VDBVectorMerge::apply(m, VDBVectorMergeParams { "*", eVDBVectorMergeVectorTypeContravariantRelative, false }, &notes, &error)) << error;
    EXPECT_TRUE(notes.warnings.empty());
    const GeoDetail merged = m.finish();
    EXPECT_EQ(vdbNames(merged), (std::vector<std::string> { "density", "vel" }));
    const typename GridT::ConstPtr out = openvdb::gridConstPtrCast<GridT>(vdbNamed(merged, "vel"));
    ASSERT_NE(out, nullptr);
    EXPECT_TRUE(out->transform() == source->transform());
    EXPECT_EQ(out->getVectorType(), openvdb::VEC_CONTRAVARIANT_RELATIVE);
    EXPECT_EQ(out->background(), source->background());
    EXPECT_TRUE(out->tree().hasSameTopology(source->tree()));
    EXPECT_EQ(out->activeVoxelCount(), source->activeVoxelCount());
    typename GridT::ConstAccessor acc = out->getConstAccessor();
    int compared = 0;
    for (auto it = source->cbeginValueAll(); it; ++it) {
        EXPECT_EQ(acc.getValue(it.getCoord()), *it) << it.getCoord();
        EXPECT_EQ(acc.isValueOn(it.getCoord()), it.isValueOn()) << it.getCoord();
        ++compared;
    }
    EXPECT_GT(compared, 9 * 4 * 5);
    EXPECT_EQ(acc.getValue(openvdb::Coord(70, 3, 5)), source->tree().getValue(openvdb::Coord(70, 3, 5)));
    EXPECT_EQ(acc.getValue(openvdb::Coord(-500)), source->background());
}

openvdb::FloatGrid::Ptr
ramp(double voxelSize,
     int extent,
     float scale)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setTransform(openvdb::math::Transform::createLinearTransform(voxelSize));
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    for (int x = 0; x < extent; ++x) {
        for (int y = 0; y < extent; ++y) {
            for (int z = 0; z < extent; ++z) {
                acc.setValueOn(openvdb::Coord(x, y, z), scale);
            }
        }
    }

    return grid;
}

} // namespace

TEST(VDBVectorTest, SplitThenMergeGivesBackAFloatVectorExactly)
{
    expectSplitMergeRoundTrip<openvdb::Vec3SGrid>();
}

TEST(VDBVectorTest, SplitThenMergeGivesBackADoubleVectorExactly)
{
    expectSplitMergeRoundTrip<openvdb::Vec3DGrid>();
}

TEST(VDBVectorTest, SplitThenMergeGivesBackAnIntegerVectorExactly)
{
    expectSplitMergeRoundTrip<openvdb::Vec3IGrid>();
}

TEST(VDBVectorTest, MergeResamplesComponentsIntoTheFirstGridsVoxels)
{
    GeoDetailBuilder b;
    geoAppendVDB(b, ramp(1., 8, 1.f), "v.x");
    geoAppendVDB(b, ramp(0.5, 16, 2.f), "v.y");
    geoAppendVDB(b, ramp(1., 8, 3.f), "v.z");
    geoAppendVDB(b, ramp(1., 8, 4.f), "w.x");
    std::string error;
    VDBNotes notes;
    ASSERT_TRUE(VDBVectorMerge::apply(b, VDBVectorMergeParams(), &notes, &error)) << error;
    const GeoDetail merged = b.finish();
    EXPECT_EQ(vdbNames(merged), (std::vector<std::string> { "v", "w.x" }));
    EXPECT_EQ(notes.info.size(), 2u);
    const openvdb::Vec3SGrid::ConstPtr v = openvdb::gridConstPtrCast<openvdb::Vec3SGrid>(vdbNamed(merged, "v"));
    ASSERT_NE(v, nullptr);
    EXPECT_TRUE(v->transform() == *openvdb::math::Transform::createLinearTransform(1.));
    const openvdb::Vec3f centre = v->tree().getValue(openvdb::Coord(3, 3, 3));
    EXPECT_EQ(centre.x(), 1.f);
    EXPECT_NEAR(centre.y(), 2.f, 1e-5);
    EXPECT_EQ(centre.z(), 3.f);
    EXPECT_TRUE(v->tree().isValueOn(openvdb::Coord(3, 3, 3)));
}

TEST(VDBVectorTest, GroupsAndKeepOptionsChooseWhatIsReplaced)
{
    GeoDetailBuilder b;
    geoAppendVDB(b, velocity<openvdb::Vec3SGrid>(), "vel");
    geoAppendVDB(b, velocity<openvdb::Vec3SGrid>(), "N");
    std::string error;
    ASSERT_TRUE(VDBVectorSplit::apply(b, VDBVectorSplitParams { "vel", true }, nullptr, &error)) << error;
    const GeoDetail split = b.finish();
    EXPECT_EQ(vdbNames(split), (std::vector<std::string> { "vel", "N", "vel.x", "vel.y", "vel.z" }));

    GeoDetailBuilder m(split);
    VDBNotes notes;
    ASSERT_TRUE(VDBVectorMerge::apply(m, VDBVectorMergeParams { "^vel", eVDBVectorMergeVectorTypeInvariant, true }, &notes, &error)) << error;
    EXPECT_EQ(vdbNames(m.finish()), (std::vector<std::string> { "vel", "N", "vel.x", "vel.y", "vel.z" }));

    GeoDetailBuilder k(split);
    ASSERT_TRUE(VDBVectorMerge::apply(k, VDBVectorMergeParams { "vel", eVDBVectorMergeVectorTypeInvariant, true }, &notes, &error)) << error;
    EXPECT_EQ(vdbNames(k.finish()), (std::vector<std::string> { "vel", "N", "vel", "vel.y", "vel.z" }));

    GeoDetailBuilder s;
    geoAppendVDB(s, openvdb::FloatGrid::create(0.f), "density");
    VDBNotes splitNotes;
    ASSERT_TRUE(VDBVectorSplit::apply(s, VDBVectorSplitParams { "density", false }, &splitNotes, &error)) << error;
    EXPECT_EQ(splitNotes.warnings.size(), 1u);
    EXPECT_EQ(vdbNames(s.finish()), (std::vector<std::string> { "density" }));
}

class VDBVectorNodeTest
    : public BaseTest {
};

TEST_F(VDBVectorNodeTest, RegisteredIdentityAndKnobs)
{
    expectNativeIdentity(PLUGINID_NATRON_VDBVECTORSPLIT, 1, "VDBVectorSplit");
    expectNativeIdentity(PLUGINID_NATRON_VDBVECTORMERGE, 1, "VDBVectorMerge");
    const NodePtr split = createNode(QString::fromUtf8(PLUGINID_NATRON_VDBVECTORSPLIT));
    const NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_VDBVECTORMERGE));
    ASSERT_TRUE(split != nullptr);
    ASSERT_TRUE(merge != nullptr);
    const struct {
        NodePtr node;
        const char* name;
        const char* label;
    } knobs[] = {
        { split, kVDBVectorSplitParamGroup, "Group" },
        { split, kVDBVectorSplitParamKeepVector, "Keep Vector" },
        { merge, kVDBVectorMergeParamGroup, "Group" },
        { merge, kVDBVectorMergeParamVectorType, "Vector Type" },
        { merge, kVDBVectorMergeParamKeepComponents, "Keep Components" },
    };
    for (const auto& k : knobs) {
        const KnobIPtr knob = k.node->getKnobByName(k.name);
        ASSERT_TRUE(knob != nullptr) << k.name;
        EXPECT_EQ(std::string(k.label), knob->getLabel()) << k.name;
    }
}
