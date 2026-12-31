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

#include <Python.h>

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoMaskNoise.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoMaskBuilder.h"
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/Geometry/GeoMaskPresets.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

GeoMaskBuilderLayer
layerOf(GeoMaskNoiseTypeEnum type,
        GeoMaskOperationEnum op)
{
    GeoMaskBuilderLayer layer;
    layer.noiseType = type;
    layer.operation = op;

    return layer;
}

std::vector<std::array<double, 3>>
samplePositions()
{
    std::vector<std::array<double, 3>> out;
    for (int i = 0; i < 200; ++i) {
        out.push_back({ i * 0.37 - 20., std::sin(i * 0.9) * 7., i * 0.11 + 3. });
    }

    return out;
}

TEST(GeoMaskBuilderValue, DisabledLayerChangesNothing)
{
    GeoMaskBuilderParams one;
    one.layers.push_back(layerOf(eGeoMaskNoisePerlin, eGeoMaskOperationSet));
    GeoMaskBuilderParams two = one;
    GeoMaskBuilderLayer off = layerOf(eGeoMaskNoiseWorley, eGeoMaskOperationMultiply);
    off.enable = false;
    two.layers.push_back(off);
    for (const std::array<double, 3>& p : samplePositions()) {
        EXPECT_EQ(geoMaskBuilderValue(one, p), geoMaskBuilderValue(two, p));
    }
}

TEST(GeoMaskBuilderValue, SetThenMultiplyIsTheProduct)
{
    GeoMaskBuilderParams params;
    params.scale = { 2., 3., 0.5 };
    params.offset = { 0.25, -1., 4. };
    params.layers.push_back(layerOf(eGeoMaskNoisePerlin, eGeoMaskOperationSet));
    GeoMaskBuilderLayer second = layerOf(eGeoMaskNoiseAlligator, eGeoMaskOperationMultiply);
    second.scale = { 0.5, 0.5, 2. };
    second.roughness = 0.3;
    params.layers.push_back(second);
    for (const std::array<double, 3>& p : samplePositions()) {
        std::array<double, 3> base;
        std::array<double, 3> q;
        for (std::size_t c = 0; c < 3; ++c) {
            base[c] = p[c] / params.scale[c] - params.offset[c];
            q[c] = base[c] / second.scale[c] + kGeoMaskBuilderLayerOffset;
        }
        const double expected = geoMaskPerlinNoise(base, 0.5) * geoMaskAlligatorNoise(q, 0.3);
        EXPECT_NEAR(expected, geoMaskBuilderValue(params, p), 1e-12);
    }
}

TEST(GeoMaskBuilderValue, ZeroScaleStaysFinite)
{
    GeoMaskBuilderParams params;
    params.scale = { 0., 1., 1. };
    GeoMaskBuilderLayer layer = layerOf(eGeoMaskNoisePerlin, eGeoMaskOperationSet);
    layer.scale = { 1., 0., -0. };
    params.layers.push_back(layer);
    for (const std::array<double, 3>& p : samplePositions()) {
        EXPECT_TRUE(std::isfinite(geoMaskBuilderValue(params, p)));
    }
}

class GeoMaskBuilderTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ASSERT_TRUE(_presetDir.isValid());
        geoMaskSetUserPresetPath(_presetDir.path() + QString::fromUtf8("/presets.json"));
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
        getApp()->getProject()->reset(false, true);
        geoMaskSetUserPresetPath(QString());
        BaseTest::TearDown();
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    // A grid of (segments + 1)^2 points and the given size on the XZ plane, feeding a GeoMaskBuilder.
    void makeSetup(double size,
                   int segments)
    {
        _grid = make(PLUGINID_NATRON_GEOPRIMITIVE);
        ASSERT_TRUE(bool(_grid));
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(_grid->getKnobByName(kGeoPrimitiveParamType));
        ASSERT_TRUE(bool(type));
        type->setValue((int)eGeoShapeGrid);
        KnobDoublePtr gridSize = std::dynamic_pointer_cast<KnobDouble>(_grid->getKnobByName(kGeoPrimitiveParamGridSize));
        ASSERT_TRUE(bool(gridSize));
        gridSize->setValue(size, ViewSpec::all(), 0);
        gridSize->setValue(size, ViewSpec::all(), 1);
        KnobIntPtr rows = std::dynamic_pointer_cast<KnobInt>(_grid->getKnobByName(kGeoPrimitiveParamGridRows));
        KnobIntPtr columns = std::dynamic_pointer_cast<KnobInt>(_grid->getKnobByName(kGeoPrimitiveParamGridColumns));
        ASSERT_TRUE(rows && columns);
        rows->setValue(segments);
        columns->setValue(segments);

        _builder = make(PLUGINID_NATRON_GEOMASKBUILDER);
        ASSERT_TRUE(bool(_builder));
        connectNodes(_grid, _builder, 0, true);
    }

    GeoDetailConstPtr cook(const NodePtr& node)
    {
        GeoDetailConstPtr detail;
        std::string error;
        const EffectInstance::RenderRoIRetCode code = node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), false), &detail, &error);
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, code) << error;

        return detail;
    }

    template <typename KNOB>
    std::shared_ptr<KNOB> knob(const NodePtr& node,
                               const std::string& name)
    {
        std::shared_ptr<KNOB> k = std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
        EXPECT_TRUE(bool(k)) << name;

        return k;
    }

    KnobChoicePtr presetKnob(const NodePtr& node)
    {
        return knob<KnobChoice>(node, kGeoMaskBuilderParamPreset);
    }

    static bool hasEntry(const KnobChoicePtr& choice,
                         const std::string& id)
    {
        const std::vector<ChoiceOption> entries = choice->getEntries_mt_safe();

        return std::any_of(entries.begin(), entries.end(), [&id](const ChoiceOption& o) { return o.id == id; });
    }

    static void select(const KnobChoicePtr& choice,
                       const std::string& id)
    {
        const std::vector<ChoiceOption> entries = choice->getEntries_mt_safe();
        const auto it = std::find_if(entries.begin(), entries.end(), [&id](const ChoiceOption& o) { return o.id == id; });
        ASSERT_TRUE(it != entries.end()) << id;
        choice->setValue((int)(it - entries.begin()));
    }

    static std::vector<double> maskOf(const GeoDetailConstPtr& detail)
    {
        std::vector<double> out;
        const GeoAttribute* attribute = detail ? detail->findAttribute(eGeoAttribClassPoint, kGeoMaskDefaultAttribute) : nullptr;
        EXPECT_TRUE(attribute != nullptr);
        if (!attribute) {
            return out;
        }
        for (const std::size_t p : geoLiveOffsets(detail->pointMap())) {
            out.push_back((double)attribute->get<float>(p));
        }

        return out;
    }

    static std::string warningOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

    QTemporaryDir _presetDir;
    std::vector<NodePtr> _nodes;
    NodePtr _grid;
    NodePtr _builder;
};

TEST_F(GeoMaskBuilderTest, OnePerlinLayerIsTheNoiseThroughItsRamp)
{
    makeSetup(6., 12);
    KnobDoublePtr scale = knob<KnobDouble>(_builder, kGeoMaskBuilderParamScale);
    KnobDoublePtr offset = knob<KnobDouble>(_builder, kGeoMaskBuilderParamOffset);
    ASSERT_TRUE(scale && offset);
    scale->setValue(2., ViewSpec::all(), 0);
    scale->setValue(0.5, ViewSpec::all(), 2);
    offset->setValue(0.3, ViewSpec::all(), 0);
    KnobParametricPtr remap = knob<KnobParametric>(_builder, "noise1Remap");
    ASSERT_TRUE(bool(remap));
    StatusEnum stat = remap->deleteAllControlPoints(eValueChangedReasonPluginEdited, 0);
    stat = remap->addControlPoint(eValueChangedReasonPluginEdited, 0, 0., 1., eKeyframeTypeLinear);
    stat = remap->addControlPoint(eValueChangedReasonPluginEdited, 0, 1., 0., eKeyframeTypeLinear);
    Q_UNUSED(stat);

    const GeoDetailConstPtr detail = cook(_builder);
    ASSERT_TRUE(bool(detail));
    const std::vector<double> mask = maskOf(detail);
    const std::vector<std::size_t> points = geoLiveOffsets(detail->pointMap());
    ASSERT_EQ(points.size(), mask.size());
    ASSERT_EQ((std::size_t)13 * 13, points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        const std::array<double, 3> p = detail->pointPosition((GeoOffset)points[i]);
        const std::array<double, 3> q = { p[0] / 2. - 0.3, p[1], p[2] / 0.5 };
        EXPECT_NEAR(1. - geoMaskPerlinNoise(q, 0.5), mask[i], 1e-5);
    }
}

TEST_F(GeoMaskBuilderTest, LayerListSurvivesSaveAndLoad)
{
    makeSetup(1., 2);
    KnobIntPtr count = knob<KnobInt>(_builder, kGeoMaskBuilderParamNoiseCount);
    ASSERT_TRUE(bool(count));
    count->setValue(3);
    KnobChoicePtr type = knob<KnobChoice>(_builder, "noise2NoiseType");
    KnobChoicePtr op = knob<KnobChoice>(_builder, "noise2Operation");
    KnobDoublePtr roughness = knob<KnobDouble>(_builder, "noise3Roughness");
    KnobBoolPtr enable = knob<KnobBool>(_builder, "noise3Enable");
    KnobDoublePtr layerScale = knob<KnobDouble>(_builder, "noise2Scale");
    KnobParametricPtr remap = knob<KnobParametric>(_builder, "noise2Remap");
    ASSERT_TRUE(type && op && roughness && enable && layerScale && remap);
    type->setValue((int)eGeoMaskNoiseWorley);
    op->setValue((int)eGeoMaskOperationMultiply);
    roughness->setValue(0.3);
    enable->setValue(false);
    layerScale->setValue(4., ViewSpec::all(), 1);
    StatusEnum stat = remap->addControlPoint(eValueChangedReasonPluginEdited, 0, 0.5, 0.8, eKeyframeTypeLinear);
    Q_UNUSED(stat);
    const std::vector<double> before = maskOf(cook(_builder));
    const std::string name = _builder->getFullyQualifiedName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QString savedPath;
    ProjectPtr project = getApp()->getProject();
    ASSERT_TRUE(project->saveProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("geoMaskBuilder.ntp"), &savedPath));
    _nodes.clear();
    _grid.reset();
    _builder.reset();
    type.reset();
    op.reset();
    roughness.reset();
    enable.reset();
    layerScale.reset();
    remap.reset();
    count.reset();
    project->reset(false, true);
    const QFileInfo info(savedPath);
    ASSERT_TRUE(project->loadProject(info.absolutePath() + QLatin1Char('/'), info.fileName()));

    NodePtr loaded = getApp()->getNodeByFullySpecifiedName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(3, knob<KnobInt>(loaded, kGeoMaskBuilderParamNoiseCount)->getValue());
    EXPECT_EQ((int)eGeoMaskNoiseWorley, knob<KnobChoice>(loaded, "noise2NoiseType")->getValue());
    EXPECT_EQ((int)eGeoMaskOperationMultiply, knob<KnobChoice>(loaded, "noise2Operation")->getValue());
    EXPECT_DOUBLE_EQ(0.3, knob<KnobDouble>(loaded, "noise3Roughness")->getValue());
    EXPECT_FALSE(knob<KnobBool>(loaded, "noise3Enable")->getValue());
    EXPECT_DOUBLE_EQ(4., knob<KnobDouble>(loaded, "noise2Scale")->getValue(1));
    int points = 0;
    ASSERT_EQ(eStatusOK, knob<KnobParametric>(loaded, "noise2Remap")->getNControlPoints(0, &points));
    EXPECT_EQ(3, points);
    const std::vector<double> after = maskOf(cook(loaded));
    ASSERT_EQ(before.size(), after.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_FLOAT_EQ(before[i], after[i]);
    }
}

TEST_F(GeoMaskBuilderTest, MenuListsCustomAndTheTenBuiltIns)
{
    makeSetup(1., 1);
    KnobChoicePtr preset = presetKnob(_builder);
    ASSERT_TRUE(bool(preset));
    const char* const names[] = { "streaks_0", "streaks_1", "scales_0", "scales_1", "patches_0",
                                  "patches_1", "islands_0", "islands_1", "spread_0", "spread_1" };
    EXPECT_EQ(std::string(kGeoMaskBuilderPresetCustom), preset->getActiveEntry().id);
    for (const char* name : names) {
        EXPECT_TRUE(hasEntry(preset, std::string("builtin/") + name)) << name;
    }
    EXPECT_EQ((std::size_t)11, preset->getEntries_mt_safe().size());
}

TEST_F(GeoMaskBuilderTest, EachBuiltInSpansTheRange)
{
    makeSetup(20., 9);
    KnobChoicePtr preset = presetKnob(_builder);
    ASSERT_TRUE(bool(preset));
    for (const GeoMaskPreset& p : geoMaskBuiltinPresets()) {
        select(preset, "builtin/" + p.name);
        EXPECT_EQ((int)p.layers.size(), knob<KnobInt>(_builder, kGeoMaskBuilderParamNoiseCount)->getValue()) << p.name;
        const std::vector<double> mask = maskOf(cook(_builder));
        ASSERT_EQ((std::size_t)100, mask.size());
        const auto range = std::minmax_element(mask.begin(), mask.end());
        EXPECT_LT(*range.first, 0.1) << p.name;
        EXPECT_GT(*range.second, 0.9) << p.name;
    }
}

TEST_F(GeoMaskBuilderTest, LoadingAPresetSetsItsLayers)
{
    makeSetup(1., 1);
    KnobChoicePtr preset = presetKnob(_builder);
    ASSERT_TRUE(bool(preset));
    const GeoMaskPreset& first = geoMaskBuiltinPresets().front();
    select(preset, "builtin/" + first.name);
    EXPECT_EQ("builtin/" + first.name, preset->getActiveEntry().id);
    ASSERT_EQ((int)first.layers.size(), knob<KnobInt>(_builder, kGeoMaskBuilderParamNoiseCount)->getValue());
    for (std::size_t i = 0; i < first.layers.size(); ++i) {
        const std::string stem = "noise" + std::to_string(i + 1);
        EXPECT_EQ(first.layers[i].noiseType, knob<KnobChoice>(_builder, stem + "NoiseType")->getValue());
        EXPECT_EQ(first.layers[i].operation, knob<KnobChoice>(_builder, stem + "Operation")->getValue());
        EXPECT_DOUBLE_EQ(first.layers[i].roughness, knob<KnobDouble>(_builder, stem + "Roughness")->getValue());
        int points = 0;
        ASSERT_EQ(eStatusOK, knob<KnobParametric>(_builder, stem + "Remap")->getNControlPoints(0, &points));
        EXPECT_EQ((int)first.layers[i].keys.size(), points);
    }
}

TEST_F(GeoMaskBuilderTest, EditingALayerSelectsCustom)
{
    makeSetup(1., 1);
    KnobChoicePtr preset = presetKnob(_builder);
    ASSERT_TRUE(bool(preset));
    select(preset, "builtin/scales_0");
    ASSERT_EQ(std::string("builtin/scales_0"), preset->getActiveEntry().id);
    knob<KnobDouble>(_builder, "noise1Roughness")->setValue(0.123);
    EXPECT_EQ(std::string(kGeoMaskBuilderPresetCustom), preset->getActiveEntry().id);

    select(preset, "builtin/scales_0");
    knob<KnobInt>(_builder, kGeoMaskBuilderParamNoiseCount)->setValue(7);
    EXPECT_EQ(std::string(kGeoMaskBuilderPresetCustom), preset->getActiveEntry().id);
}

TEST_F(GeoMaskBuilderTest, SaveReloadDeleteRoundTrip)
{
    makeSetup(1., 1);
    KnobChoicePtr preset = presetKnob(_builder);
    ASSERT_TRUE(bool(preset));
    knob<KnobInt>(_builder, kGeoMaskBuilderParamNoiseCount)->setValue(2);
    knob<KnobChoice>(_builder, "noise2NoiseType")->setValue((int)eGeoMaskNoiseAlligator);
    knob<KnobChoice>(_builder, "noise2Operation")->setValue((int)eGeoMaskOperationMinimum);
    knob<KnobDouble>(_builder, "noise2Roughness")->setValue(0.7);
    knob<KnobString>(_builder, kGeoMaskBuilderParamPresetName)->setValue("my_preset");
    knob<KnobButton>(_builder, kGeoMaskBuilderParamSavePreset)->trigger();

    const QString path = geoMaskUserPresetPath();
    ASSERT_TRUE(QFile::exists(path));
    std::vector<GeoMaskPreset> stored;
    std::string error;
    ASSERT_TRUE(geoMaskReadUserPresets(path, &stored, &error)) << error;
    ASSERT_EQ((std::size_t)1, stored.size());
    EXPECT_EQ("my_preset", stored[0].name);
    ASSERT_EQ((std::size_t)2, stored[0].layers.size());
    EXPECT_EQ((int)eGeoMaskNoiseAlligator, stored[0].layers[1].noiseType);
    EXPECT_EQ((int)eGeoMaskOperationMinimum, stored[0].layers[1].operation);
    EXPECT_DOUBLE_EQ(0.7, stored[0].layers[1].roughness);
    EXPECT_EQ(std::string("user/my_preset"), preset->getActiveEntry().id);

    NodePtr other = make(PLUGINID_NATRON_GEOMASKBUILDER);
    ASSERT_TRUE(bool(other));
    knob<KnobButton>(other, kGeoMaskBuilderParamReloadPresets)->trigger();
    KnobChoicePtr otherPreset = presetKnob(other);
    ASSERT_TRUE(hasEntry(otherPreset, "user/my_preset"));
    select(otherPreset, "user/my_preset");
    EXPECT_EQ(2, knob<KnobInt>(other, kGeoMaskBuilderParamNoiseCount)->getValue());
    EXPECT_EQ((int)eGeoMaskOperationMinimum, knob<KnobChoice>(other, "noise2Operation")->getValue());

    knob<KnobButton>(other, kGeoMaskBuilderParamDeletePreset)->trigger();
    EXPECT_FALSE(hasEntry(otherPreset, "user/my_preset"));
    EXPECT_EQ(std::string(kGeoMaskBuilderPresetCustom), otherPreset->getActiveEntry().id);
    ASSERT_TRUE(geoMaskReadUserPresets(path, &stored, &error)) << error;
    EXPECT_TRUE(stored.empty());

    knob<KnobButton>(_builder, kGeoMaskBuilderParamReloadPresets)->trigger();
    EXPECT_FALSE(hasEntry(preset, "user/my_preset"));
    EXPECT_EQ(std::string(kGeoMaskBuilderPresetCustom), preset->getActiveEntry().id);
}

TEST_F(GeoMaskBuilderTest, SavedPresetKeepsDisabledLayersInPlace)
{
    makeSetup(1., 4);
    knob<KnobInt>(_builder, kGeoMaskBuilderParamNoiseCount)->setValue(3);
    knob<KnobBool>(_builder, "noise1Enable")->setValue(false);
    knob<KnobChoice>(_builder, "noise2NoiseType")->setValue((int)eGeoMaskNoiseWorley);
    knob<KnobChoice>(_builder, "noise3NoiseType")->setValue((int)eGeoMaskNoiseAlligator);
    knob<KnobChoice>(_builder, "noise3Operation")->setValue((int)eGeoMaskOperationMultiply);
    const std::vector<double> before = maskOf(cook(_builder));
    knob<KnobString>(_builder, kGeoMaskBuilderParamPresetName)->setValue("with_gap");
    knob<KnobButton>(_builder, kGeoMaskBuilderParamSavePreset)->trigger();

    std::vector<GeoMaskPreset> stored;
    std::string error;
    ASSERT_TRUE(geoMaskReadUserPresets(geoMaskUserPresetPath(), &stored, &error)) << error;
    ASSERT_EQ((std::size_t)1, stored.size());
    ASSERT_EQ((std::size_t)3, stored[0].layers.size());
    EXPECT_FALSE(stored[0].layers[0].enable);
    EXPECT_TRUE(stored[0].layers[1].enable);

    NodePtr grid = _grid;
    NodePtr other = make(PLUGINID_NATRON_GEOMASKBUILDER);
    ASSERT_TRUE(bool(other));
    connectNodes(grid, other, 0, true);
    knob<KnobButton>(other, kGeoMaskBuilderParamReloadPresets)->trigger();
    select(presetKnob(other), "user/with_gap");
    EXPECT_EQ(3, knob<KnobInt>(other, kGeoMaskBuilderParamNoiseCount)->getValue());
    EXPECT_FALSE(knob<KnobBool>(other, "noise1Enable")->getValue());
    const std::vector<double> after = maskOf(cook(other));
    ASSERT_EQ(before.size(), after.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_FLOAT_EQ(before[i], after[i]);
    }
}

TEST(GeoMaskPresetFile, LayersWithoutEnableAreEnabled)
{
    std::vector<GeoMaskPreset> parsed;
    std::string error;
    const QByteArray json("{ \"p\": [ { \"noise_type\": 0, \"op\": 0, \"scale\": [1, 1, 1], \"roughness\": 0.5, \"keys\": [0, 1], \"values\": [0, 1] } ] }");
    ASSERT_TRUE(geoMaskParsePresets(json, &parsed, &error)) << error;
    ASSERT_EQ((std::size_t)1, parsed.size());
    ASSERT_EQ((std::size_t)1, parsed[0].layers.size());
    EXPECT_TRUE(parsed[0].layers[0].enable);

    parsed[0].layers[0].enable = false;
    std::vector<GeoMaskPreset> again;
    ASSERT_TRUE(geoMaskParsePresets(geoMaskSerializePresets(parsed), &again, &error)) << error;
    ASSERT_EQ((std::size_t)1, again.size());
    ASSERT_EQ((std::size_t)1, again[0].layers.size());
    EXPECT_FALSE(again[0].layers[0].enable);
}

TEST_F(GeoMaskBuilderTest, SaveWarningClearsOnNameEditOrSuccess)
{
    makeSetup(1., 1);
    KnobStringPtr name = knob<KnobString>(_builder, kGeoMaskBuilderParamPresetName);
    KnobButtonPtr save = knob<KnobButton>(_builder, kGeoMaskBuilderParamSavePreset);
    ASSERT_TRUE(name && save);
    save->trigger();
    EXPECT_FALSE(warningOf(_builder).empty());
    name->setValue("fresh");
    EXPECT_TRUE(warningOf(_builder).empty());

    name->setValue("islands_0");
    save->trigger();
    EXPECT_FALSE(warningOf(_builder).empty());
    name->setValue("fresh");
    save->trigger();
    EXPECT_TRUE(warningOf(_builder).empty());
}

TEST_F(GeoMaskBuilderTest, BuiltInsCannotBeOverwrittenOrDeleted)
{
    makeSetup(1., 1);
    knob<KnobString>(_builder, kGeoMaskBuilderParamPresetName)->setValue("islands_0");
    knob<KnobButton>(_builder, kGeoMaskBuilderParamSavePreset)->trigger();
    EXPECT_FALSE(QFile::exists(geoMaskUserPresetPath()));
    EXPECT_NE(std::string::npos, warningOf(_builder).find("islands_0"));

    KnobChoicePtr preset = presetKnob(_builder);
    select(preset, "builtin/islands_0");
    knob<KnobButton>(_builder, kGeoMaskBuilderParamDeletePreset)->trigger();
    EXPECT_TRUE(hasEntry(preset, "builtin/islands_0"));
    EXPECT_FALSE(warningOf(_builder).empty());
}

TEST_F(GeoMaskBuilderTest, BrokenPresetFileWarnsNamingIt)
{
    const QString path = geoMaskUserPresetPath();
    {
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        file.write("{ \"broken\": [ 1, 2");
    }
    makeSetup(1., 1);
    const std::string warning = warningOf(_builder);
    EXPECT_NE(std::string::npos, warning.find(path.toStdString())) << warning;
    KnobChoicePtr preset = presetKnob(_builder);
    EXPECT_EQ((std::size_t)11, preset->getEntries_mt_safe().size());
}

} // anonymous namespace
