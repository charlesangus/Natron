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

#include <cstdint>
#include <string>
#include <vector>

#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/vt/value.h>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/PointInstanceEdit.h"

NATRON_NAMESPACE_USING

namespace {
const PXR_NS::SdfPath kInstancer("/World/inst");

// Ten instances along x, with orientations, scales, velocities, ids 100..109, a vertex colour
// primvar, a varying two-element primvar and a constant one.
PXR_NS::UsdStageRefPtr
makeStage(bool withIds)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/World"));
    PXR_NS::UsdGeomPointInstancer instancer = PXR_NS::UsdGeomPointInstancer::Define(stage, kInstancer);
    const std::size_t n = 10;
    PXR_NS::VtVec3fArray positions(n);
    PXR_NS::VtQuathArray orientations(n, PXR_NS::GfQuath::GetIdentity());
    PXR_NS::VtVec3fArray scales(n, PXR_NS::GfVec3f(1.f));
    PXR_NS::VtVec3fArray velocities(n, PXR_NS::GfVec3f(1.f, 0.f, 0.f));
    PXR_NS::VtInt64Array ids(n);
    PXR_NS::VtVec3fArray colours(n);
    PXR_NS::VtFloatArray pairs(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        positions[i] = PXR_NS::GfVec3f(static_cast<float>(i), 0.f, 0.f);
        ids[i] = 100 + static_cast<std::int64_t>(i);
        colours[i] = PXR_NS::GfVec3f(static_cast<float>(i) / 10.f, 0.f, 0.f);
        pairs[i * 2] = static_cast<float>(i);
        pairs[i * 2 + 1] = -static_cast<float>(i);
    }
    instancer.CreateProtoIndicesAttr().Set(PXR_NS::VtIntArray(n, 0));
    instancer.CreatePositionsAttr().Set(positions);
    instancer.CreateOrientationsAttr().Set(orientations);
    instancer.CreateScalesAttr().Set(scales);
    instancer.CreateVelocitiesAttr().Set(velocities);
    if (withIds) {
        instancer.CreateIdsAttr().Set(ids);
        instancer.CreateInvisibleIdsAttr().Set(PXR_NS::VtInt64Array({ 102, 103, 107 }));
    } else {
        instancer.CreateInvisibleIdsAttr().Set(PXR_NS::VtInt64Array({ 2, 3, 7 }));
    }
    PXR_NS::UsdGeomPrimvarsAPI primvars(instancer.GetPrim());
    primvars.CreatePrimvar(PXR_NS::TfToken("displayColor"), PXR_NS::SdfValueTypeNames->Color3fArray, PXR_NS::UsdGeomTokens->vertex).Set(colours);
    primvars.CreatePrimvar(PXR_NS::TfToken("pair"), PXR_NS::SdfValueTypeNames->FloatArray, PXR_NS::UsdGeomTokens->varying, 2).Set(pairs);
    primvars.CreatePrimvar(PXR_NS::TfToken("tint"), PXR_NS::SdfValueTypeNames->Color3fArray, PXR_NS::UsdGeomTokens->constant).Set(PXR_NS::VtVec3fArray(1));

    return stage;
}

PointInstanceEdit::InstanceArrays
readAt(const PXR_NS::UsdStageRefPtr& stage,
       double time = 1.)
{
    PointInstanceEdit::InstanceArrays arrays;
    std::vector<std::string> warnings;
    PointInstanceEdit::read(stage->GetPrimAtPath(kInstancer), PXR_NS::UsdTimeCode(time), &arrays, &warnings);
    EXPECT_TRUE(warnings.empty());

    return arrays;
}

template <class T>
PXR_NS::VtArray<T>
valuesOf(const PointInstanceEdit::InstanceArrays& arrays,
         const char* name)
{
    const PointInstanceEdit::InstanceArray* array = arrays.find(PXR_NS::TfToken(name));
    EXPECT_TRUE(array != nullptr) << name;
    if (!array || !array->values.IsHolding<PXR_NS::VtArray<T>>()) {
        ADD_FAILURE() << name << " is not the expected type";
        return PXR_NS::VtArray<T>();
    }

    return array->values.UncheckedGet<PXR_NS::VtArray<T>>();
}

// The input stage with edit authored over it in a layer of its own.
PXR_NS::UsdStageRefPtr
composeOver(const PXR_NS::UsdStageRefPtr& input,
            const PointInstanceEdit::InstancerEdit& edit)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("edit.usda");
    std::string error;
    EXPECT_TRUE(PointInstanceEdit::author(layer, edit, &error)) << error;
    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("root.usda");
    root->SetSubLayerPaths({ layer->GetIdentifier(), input->GetRootLayer()->GetIdentifier() });
    // An anonymous layer lives only while something holds it, and a sublayer path does not.
    static std::vector<PXR_NS::SdfLayerRefPtr> keepAlive;
    keepAlive.push_back(layer);

    return PXR_NS::UsdStage::Open(root);
}
} // anon namespace

TEST(PointInstanceEdit, ReadsEveryPerInstanceArrayAndSkipsConstantPrimvars)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(true);
    const PointInstanceEdit::InstanceArrays arrays = readAt(stage);

    EXPECT_EQ(arrays.count, 10u);
    EXPECT_TRUE(arrays.hasIds());
    EXPECT_TRUE(arrays.find(PXR_NS::UsdGeomTokens->positions) != nullptr);
    EXPECT_TRUE(arrays.find(PXR_NS::UsdGeomTokens->orientations) != nullptr);
    EXPECT_TRUE(arrays.find(PXR_NS::UsdGeomTokens->scales) != nullptr);
    EXPECT_TRUE(arrays.find(PXR_NS::UsdGeomTokens->velocities) != nullptr);
    EXPECT_TRUE(arrays.find(PXR_NS::TfToken("primvars:displayColor")) != nullptr);
    const PointInstanceEdit::InstanceArray* pair = arrays.find(PXR_NS::TfToken("primvars:pair"));
    ASSERT_TRUE(pair != nullptr);
    EXPECT_EQ(pair->elementSize, 2);
    EXPECT_TRUE(arrays.find(PXR_NS::TfToken("primvars:tint")) == nullptr);
    EXPECT_TRUE(arrays.find(PXR_NS::UsdGeomTokens->invisibleIds) == nullptr);
    EXPECT_EQ(arrays.invisibleIds.size(), 3u);
    EXPECT_FALSE(arrays.isModified());
}

TEST(PointInstanceEdit, AMismatchedArrayIsLeftOutWithAWarning)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(false);
    PXR_NS::UsdGeomPointInstancer(stage->GetPrimAtPath(kInstancer)).GetScalesAttr().Set(PXR_NS::VtVec3fArray(3, PXR_NS::GfVec3f(1.f)));
    PointInstanceEdit::InstanceArrays arrays;
    std::vector<std::string> warnings;
    PointInstanceEdit::read(stage->GetPrimAtPath(kInstancer), PXR_NS::UsdTimeCode(1.), &arrays, &warnings);

    EXPECT_TRUE(arrays.find(PXR_NS::UsdGeomTokens->scales) == nullptr);
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_NE(warnings.front().find("scales"), std::string::npos);
}

TEST(PointInstanceEdit, DeletingAnInstanceRemovesItFromEveryArray)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(true);
    PointInstanceEdit::InstanceArrays arrays = readAt(stage);
    std::vector<char> erased(10, 0);
    erased[3] = 1;
    PointInstanceEdit::erase(&arrays, erased);

    EXPECT_EQ(arrays.count, 9u);
    const PXR_NS::VtVec3fArray positions = valuesOf<PXR_NS::GfVec3f>(arrays, "positions");
    ASSERT_EQ(positions.size(), 9u);
    EXPECT_EQ(positions[2][0], 2.f);
    EXPECT_EQ(positions[3][0], 4.f);
    EXPECT_EQ(valuesOf<PXR_NS::GfQuath>(arrays, "orientations").size(), 9u);
    EXPECT_EQ(valuesOf<PXR_NS::GfVec3f>(arrays, "scales").size(), 9u);
    EXPECT_EQ(valuesOf<PXR_NS::GfVec3f>(arrays, "velocities").size(), 9u);
    EXPECT_EQ(valuesOf<int>(arrays, "protoIndices").size(), 9u);
    const PXR_NS::VtInt64Array ids = valuesOf<std::int64_t>(arrays, "ids");
    ASSERT_EQ(ids.size(), 9u);
    EXPECT_EQ(ids[3], 104);
    const PXR_NS::VtVec3fArray colours = valuesOf<PXR_NS::GfVec3f>(arrays, "primvars:displayColor");
    ASSERT_EQ(colours.size(), 9u);
    EXPECT_FLOAT_EQ(colours[3][0], 0.4f);
    const PXR_NS::VtFloatArray pairs = valuesOf<float>(arrays, "primvars:pair");
    ASSERT_EQ(pairs.size(), 18u);
    EXPECT_EQ(pairs[6], 4.f);
    EXPECT_EQ(pairs[7], -4.f);
    EXPECT_EQ(arrays.invisibleIds, PXR_NS::VtInt64Array({ 102, 107 }));
}

TEST(PointInstanceEdit, DeletingWithoutIdsMovesHiddenIndicesDown)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(false);
    PointInstanceEdit::InstanceArrays arrays = readAt(stage);
    std::vector<char> erased(10, 0);
    erased[3] = 1;
    erased[5] = 1;
    PointInstanceEdit::erase(&arrays, erased);

    EXPECT_EQ(arrays.count, 8u);
    EXPECT_EQ(arrays.invisibleIds, PXR_NS::VtInt64Array({ 2, 5 }));
}

TEST(PointInstanceEdit, ADuplicateIsAppendedWithANewIdAndShown)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(true);
    PointInstanceEdit::InstanceArrays arrays = readAt(stage);
    const std::size_t sources[] = { 2 };
    const std::size_t first = PointInstanceEdit::duplicate(&arrays, sources);

    EXPECT_EQ(first, 10u);
    EXPECT_EQ(arrays.count, 11u);
    const PXR_NS::VtInt64Array ids = valuesOf<std::int64_t>(arrays, "ids");
    ASSERT_EQ(ids.size(), 11u);
    EXPECT_EQ(ids[10], 110);
    const PXR_NS::VtVec3fArray positions = valuesOf<PXR_NS::GfVec3f>(arrays, "positions");
    ASSERT_EQ(positions.size(), 11u);
    EXPECT_EQ(positions[10], positions[2]);
    EXPECT_EQ(valuesOf<float>(arrays, "primvars:pair").size(), 22u);
    EXPECT_EQ(valuesOf<PXR_NS::GfVec3f>(arrays, "primvars:displayColor")[10], valuesOf<PXR_NS::GfVec3f>(arrays, "primvars:displayColor")[2]);
    EXPECT_EQ(arrays.invisibleIds.size(), 3u);
    const PointInstanceEdit::KeyIndex keys(arrays);
    EXPECT_EQ(keys.find(110), 10u);
    EXPECT_EQ(keys.find(102), 2u);
}

TEST(PointInstanceEdit, RotatingAboutAnInstanceKeepsItsPositionAndTurnsItsVelocity)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(true);
    PointInstanceEdit::InstanceArrays arrays = readAt(stage);
    const PXR_NS::GfVec3d pivot(4., 0., 0.);
    const PXR_NS::GfMatrix4d delta = PXR_NS::GfMatrix4d().SetTranslate(-pivot)
        * PXR_NS::GfMatrix4d().SetRotate(PXR_NS::GfRotation(PXR_NS::GfVec3d(0., 0., 1.), 90.))
        * PXR_NS::GfMatrix4d().SetTranslate(pivot);
    const std::size_t instances[] = { 4, 5 };
    PointInstanceEdit::transformInstances(&arrays, instances, delta);

    const PXR_NS::VtVec3fArray positions = valuesOf<PXR_NS::GfVec3f>(arrays, "positions");
    EXPECT_NEAR(positions[4][0], 4., 1e-5);
    EXPECT_NEAR(positions[4][1], 0., 1e-5);
    EXPECT_NEAR(positions[5][0], 4., 1e-5);
    EXPECT_NEAR(positions[5][1], 1., 1e-5);
    EXPECT_EQ(positions[6][0], 6.f);
    const PXR_NS::VtVec3fArray velocities = valuesOf<PXR_NS::GfVec3f>(arrays, "velocities");
    EXPECT_NEAR(velocities[4][0], 0., 1e-5);
    EXPECT_NEAR(velocities[4][1], 1., 1e-5);
    EXPECT_EQ(velocities[6], PXR_NS::GfVec3f(1.f, 0.f, 0.f));
    const PXR_NS::GfMatrix4d turned = PointInstanceEdit::getTransform(arrays, 4);
    EXPECT_NEAR(turned.TransformDir(PXR_NS::GfVec3d(1., 0., 0.))[1], 1., 2e-3);
    EXPECT_TRUE(arrays.find(PXR_NS::UsdGeomTokens->positions)->modified);
    EXPECT_FALSE(arrays.find(PXR_NS::TfToken("primvars:displayColor"))->modified);
}

TEST(PointInstanceEdit, ScalingAddsScalesOnlyWhenNeeded)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomPointInstancer instancer = PXR_NS::UsdGeomPointInstancer::Define(stage, kInstancer);
    instancer.CreateProtoIndicesAttr().Set(PXR_NS::VtIntArray(3, 0));
    instancer.CreatePositionsAttr().Set(PXR_NS::VtVec3fArray(3));
    PointInstanceEdit::InstanceArrays arrays = readAt(stage);
    const std::size_t all[] = { 0, 1, 2 };
    PointInstanceEdit::transformInstances(&arrays, all, PXR_NS::GfMatrix4d().SetTranslate(PXR_NS::GfVec3d(1., 0., 0.)));

    EXPECT_TRUE(arrays.find(PXR_NS::UsdGeomTokens->scales) == nullptr);
    EXPECT_TRUE(arrays.find(PXR_NS::UsdGeomTokens->orientationsf) == nullptr);

    const std::size_t one[] = { 1 };
    PointInstanceEdit::transformInstances(&arrays, one, PXR_NS::GfMatrix4d().SetScale(2.));
    const PXR_NS::VtVec3fArray scales = valuesOf<PXR_NS::GfVec3f>(arrays, "scales");
    ASSERT_EQ(scales.size(), 3u);
    EXPECT_EQ(scales[0], PXR_NS::GfVec3f(1.f));
    EXPECT_NEAR(scales[1][0], 2., 1e-6);
    EXPECT_EQ(valuesOf<PXR_NS::GfVec3f>(arrays, "positions")[1], PXR_NS::GfVec3f(2.f, 0.f, 0.f));
}

TEST(PointInstanceEdit, HidingAndShowingEditsInvisibleIds)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(true);
    PointInstanceEdit::InstanceArrays arrays = readAt(stage);
    const std::size_t hide[] = { 0, 2 };
    PointInstanceEdit::setHidden(&arrays, hide, true);
    EXPECT_TRUE(arrays.invisibleIdsModified);
    EXPECT_EQ(arrays.invisibleIds, PXR_NS::VtInt64Array({ 102, 103, 107, 100 }));

    const std::size_t show[] = { 3 };
    PointInstanceEdit::setHidden(&arrays, show, false);
    EXPECT_EQ(arrays.invisibleIds, PXR_NS::VtInt64Array({ 102, 107, 100 }));
}

TEST(PointInstanceEdit, AddedPropertiesAndComponentsRoundTrip)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(true);
    PointInstanceEdit::InstanceArrays arrays = readAt(stage);
    std::string error;
    PointInstanceEdit::InstanceArray* weight = PointInstanceEdit::findOrAdd(&arrays, PXR_NS::TfToken("primvars:weight"), PXR_NS::SdfValueTypeNames->Float, &error);
    ASSERT_TRUE(weight != nullptr) << error;
    EXPECT_TRUE(weight->primvar);
    EXPECT_EQ(weight->interpolation, PXR_NS::UsdGeomTokens->vertex);
    const std::size_t which[] = { 1, 4 };
    const double value[] = { 0.5 };
    EXPECT_TRUE(PointInstanceEdit::setComponents(weight, which, value, true));
    const std::vector<double> weights = PointInstanceEdit::getComponents(*weight);
    ASSERT_EQ(weights.size(), 10u);
    EXPECT_EQ(weights[0], 0.);
    EXPECT_EQ(weights[1], 0.5);
    EXPECT_EQ(weights[4], 0.5);

    EXPECT_TRUE(PointInstanceEdit::findOrAdd(&arrays, PXR_NS::TfToken("primvars:displayColor"), PXR_NS::SdfValueTypeNames->Int, &error) == nullptr);
    EXPECT_EQ(PointInstanceEdit::getComponentCount(PXR_NS::SdfValueTypeNames->QuatfArray), 4);
    EXPECT_EQ(PointInstanceEdit::getComponentCount(PXR_NS::SdfValueTypeNames->Matrix4d), 16);
    EXPECT_TRUE(PointInstanceEdit::isTextType(PXR_NS::SdfValueTypeNames->TokenArray));

    PointInstanceEdit::InstanceArray* label = PointInstanceEdit::findOrAdd(&arrays, PXR_NS::TfToken("label"), PXR_NS::SdfValueTypeNames->StringArray, &error);
    ASSERT_TRUE(label != nullptr) << error;
    EXPECT_TRUE(PointInstanceEdit::setText(label, which, "tree"));
    EXPECT_EQ(valuesOf<std::string>(arrays, "label")[4], "tree");
}

TEST(PointInstanceEdit, AuthoringWritesOnlyEditedArraysAndOneDefaultForEqualSamples)
{
    const PXR_NS::UsdStageRefPtr input = makeStage(true);
    PointInstanceEdit::EditCollector collector;
    for (double time : { 1., 2., 3. }) {
        PointInstanceEdit::InstanceArrays arrays = readAt(input, time);
        std::vector<char> erased(10, 0);
        erased[3] = 1;
        PointInstanceEdit::erase(&arrays, erased);
        collector.add(time, arrays);
    }
    const PointInstanceEdit::InstancerEdit edit = collector.finish(kInstancer, false);
    for (const PointInstanceEdit::TimedAttribute& attribute : edit.attributes) {
        EXPECT_EQ(attribute.samples.size(), 1u) << attribute.name.GetString();
    }
    EXPECT_TRUE(edit.authorsInvisibleIds);
    EXPECT_NE(PointInstanceEdit::computeDigest(edit), 0u);

    const PXR_NS::UsdStageRefPtr composed = composeOver(input, edit);
    PXR_NS::UsdGeomPointInstancer instancer(composed->GetPrimAtPath(kInstancer));
    PXR_NS::VtVec3fArray positions;
    instancer.GetPositionsAttr().Get(&positions, PXR_NS::UsdTimeCode(2.));
    ASSERT_EQ(positions.size(), 9u);
    EXPECT_EQ(positions[3][0], 4.f);
    PXR_NS::VtFloatArray pairs;
    PXR_NS::UsdGeomPrimvar(composed->GetPrimAtPath(kInstancer).GetAttribute(PXR_NS::TfToken("primvars:pair"))).Get(&pairs, PXR_NS::UsdTimeCode(2.));
    EXPECT_EQ(pairs.size(), 18u);
    PXR_NS::VtInt64Array invisible;
    instancer.GetInvisibleIdsAttr().Get(&invisible, PXR_NS::UsdTimeCode(2.));
    EXPECT_EQ(invisible, PXR_NS::VtInt64Array({ 102, 107 }));
}

TEST(PointInstanceEdit, SamplesKeepTheirShapeAndUntouchedArraysAreNotAuthored)
{
    const PXR_NS::UsdStageRefPtr input = makeStage(false);
    PXR_NS::UsdGeomPointInstancer source(input->GetPrimAtPath(kInstancer));
    PXR_NS::VtVec3fArray positions(10);
    source.GetPositionsAttr().Set(positions, PXR_NS::UsdTimeCode(1.));
    positions[0] = PXR_NS::GfVec3f(0.f, 2.f, 0.f);
    source.GetPositionsAttr().Set(positions, PXR_NS::UsdTimeCode(3.));

    PointInstanceEdit::EditCollector collector;
    const std::vector<double> times = PointInstanceEdit::getAuthoredTimes(input->GetPrimAtPath(kInstancer), PXR_NS::GfInterval(1., 3.));
    ASSERT_EQ(times, std::vector<double>({ 1., 3. }));
    for (double time : { 1., 2., 3., 4. }) {
        PointInstanceEdit::InstanceArrays arrays = readAt(input, time);
        const std::size_t first[] = { 0 };
        PointInstanceEdit::transformInstances(&arrays, first, PXR_NS::GfMatrix4d().SetTranslate(PXR_NS::GfVec3d(1., 0., 0.)));
        collector.add(time, arrays);
    }
    const PointInstanceEdit::InstancerEdit edit = collector.finish(kInstancer, true);
    ASSERT_EQ(edit.attributes.size(), 1u);
    EXPECT_EQ(edit.attributes.front().name, PXR_NS::UsdGeomTokens->positions);
    // Time 4 only repeats time 3, so it is dropped.
    EXPECT_EQ(edit.attributes.front().samples.size(), 3u);
    EXPECT_FALSE(edit.authorsInvisibleIds);
    EXPECT_TRUE(edit.blocksExtent);
}
