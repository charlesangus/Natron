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

#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QThreadPool>

#include "BaseTest.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribPaint.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintInteract.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintStroke.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#include "GeoAttribPaintTestUtils.h"

NATRON_NAMESPACE_USING

using namespace GeoAttribPaintTest;

namespace {

constexpr double kTolerance = 1e-4;

// A stroke of one hitless sample: Fill paints every point at the stroke's opacity.
GeoPaintStroke
fillStroke(GeoPaintModeEnum mode,
           const std::array<double, 3>& value,
           double opacity,
           const std::string& attribute = "Cd")
{
    GeoPaintStroke stroke;
    stroke.operation = eGeoPaintStrokePaint;
    stroke.attribute = attribute;
    stroke.attribType = eGeoPaintAttribColor;
    stroke.value = value;
    stroke.mode = mode;
    stroke.shape = eGeoPaintShapeFill;
    stroke.opacity = opacity;
    stroke.softEdge = 0.;
    stroke.samples.push_back(GeoPaintSample());

    return stroke;
}

std::array<float, 3>
pointTuple(const GeoDetailConstPtr& detail,
           const char* name,
           GeoIndex point)
{
    std::array<float, 3> out = { -1.f, -1.f, -1.f };
    const GeoAttribute* attribute = detail ? detail->findAttribute(eGeoAttribClassPoint, name) : nullptr;
    if (!attribute) {
        ADD_FAILURE() << "no point attribute " << name;

        return out;
    }
    const std::size_t offset = (std::size_t)detail->pointMap().offsetFromIndex(point);
    for (int c = 0; c < std::min(3, attribute->tupleSize()); ++c) {
        out[c] = attribute->get<float>(offset, c);
    }

    return out;
}

void
expectTuple(const std::array<float, 3>& actual,
            double r,
            double g,
            double b)
{
    EXPECT_NEAR(r, actual[0], kTolerance);
    EXPECT_NEAR(g, actual[1], kTolerance);
    EXPECT_NEAR(b, actual[2], kTolerance);
}

// The point of detail nearest (x, y, z).
GeoIndex
nearestPoint(const GeoDetail& detail,
             double x,
             double y,
             double z)
{
    GeoIndex best = -1;
    double bestDistance = 1e300;
    for (GeoIndex p = 0; p < detail.pointCount(); ++p) {
        const std::array<double, 3> position = detail.pointPosition(detail.pointMap().offsetFromIndex(p));
        const double d = std::pow(position[0] - x, 2) + std::pow(position[1] - y, 2) + std::pow(position[2] - z, 2);
        if (d < bestDistance) {
            bestDistance = d;
            best = p;
        }
    }

    return best;
}

std::vector<GeoPaintStroke>
decoded(const std::string& text)
{
    std::vector<GeoPaintStroke> strokes;
    std::string error;
    EXPECT_TRUE(decodeStrokes(text, &strokes, &error)) << error;

    return strokes;
}

// A 2 x 2 grid, whose nine points are numbered as they are stored, with the point attributes mask (float, point number / 10)
// and id (integer, 1 on even points and 2 on odd ones).
GeoDetailConstPtr
visualizationInput()
{
    GeoDetailBuilder b(makeGrid(2, 2));
    GeoAttributeDesc maskDesc;
    maskDesc.name = "mask";
    maskDesc.storage = eGeoStorageFloat32;
    maskDesc.tupleSize = 1;
    GeoAttribute& mask = b.addAttribute(eGeoAttribClassPoint, maskDesc);
    GeoAttributeDesc idDesc;
    idDesc.name = "id";
    idDesc.storage = eGeoStorageInt32;
    idDesc.tupleSize = 1;
    GeoAttribute& id = b.addAttribute(eGeoAttribClassPoint, idDesc);
    for (GeoIndex p = 0; p < 9; ++p) {
        const std::size_t offset = (std::size_t)p;
        mask.set<float>(offset, float(p) / 10.f);
        id.set<std::int32_t>(offset, (p % 2 == 0) ? 1 : 2);
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

PXR_NS::UsdGeomMesh
onlyAuthoredMesh(const PXR_NS::UsdStageRefPtr& stage)
{
    std::vector<PXR_NS::UsdGeomMesh> meshes;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<PXR_NS::UsdGeomMesh>()) {
            meshes.push_back(PXR_NS::UsdGeomMesh(prim));
        }
    }
    EXPECT_EQ(1u, meshes.size());

    return meshes.empty() ? PXR_NS::UsdGeomMesh() : meshes.front();
}

} // namespace

class GeoAttribPaintNodeTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        QThreadPool::globalInstance()->waitForDone();
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            if (*it) {
                (*it)->destroyNode(false, false);
            }
        }
        _nodes.clear();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node)) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    template <typename K>
    static K* knob(const NodePtr& node,
                   const char* name)
    {
        K* k = dynamic_cast<K*>(node->getKnobByName(name).get());

        EXPECT_TRUE(k != NULL) << name;

        return k;
    }

    static GeoAttribPaint* effect(const NodePtr& node)
    {
        GeoAttribPaint* paint = node ? dynamic_cast<GeoAttribPaint*>(node->getEffectInstance().get()) : NULL;

        EXPECT_TRUE(paint != NULL);

        return paint;
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobStringBase* k = knob<KnobStringBase>(node, name);
        ASSERT_TRUE(k != NULL);
        k->setValue(value);
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBool* k = knob<KnobBool>(node, name);
        ASSERT_TRUE(k != NULL);
        k->setValue(value);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobInt* k = knob<KnobInt>(node, name);
        ASSERT_TRUE(k != NULL);
        k->setValue(value);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          const char* id)
    {
        KnobChoice* k = knob<KnobChoice>(node, name);
        ASSERT_TRUE(k != NULL);
        k->setValueFromID(id, 0);
    }

    static void setVector(const NodePtr& node,
                          const char* name,
                          double x,
                          double y,
                          double z)
    {
        KnobDouble* k = knob<KnobDouble>(node, name);
        ASSERT_TRUE(k != NULL);
        k->setValue(x, ViewSpec::all(), 0);
        k->setValue(y, ViewSpec::all(), 1);
        k->setValue(z, ViewSpec::all(), 2);
    }

    static void setTable(const NodePtr& node,
                         const std::list<std::vector<std::string>>& rows)
    {
        KnobTable* k = knob<KnobTable>(node, kGeoAttribPaintParamAttributes);
        ASSERT_TRUE(k != NULL);
        k->setTable(rows);
    }

    static std::string message(const NodePtr& node)
    {
        QString text;
        int type = 0;
        node->getPersistentMessage(&text, &type, false);

        return text.toStdString();
    }

    std::string tempPath(const std::string& name) const
    {
        return _dir.path().toStdString() + "/" + name;
    }

    // A rows x columns grid in XZ facing +Y, one unit across and centred on the origin.
    NodePtr grid(int rows,
                 int columns)
    {
        NodePtr node = make(PLUGINID_NATRON_GEOPRIMITIVE);
        if (node) {
            setChoice(node, kGeoPrimitiveParamType, "grid");
            setInt(node, kGeoPrimitiveParamGridRows, rows);
            setInt(node, kGeoPrimitiveParamGridColumns, columns);
        }

        return node;
    }

    void wire(const NodePtr& from,
              const NodePtr& to,
              int index)
    {
        ASSERT_TRUE(from && to);
        ASSERT_TRUE(to->connectInput(from, index));
    }

    NodePtr after(const NodePtr& input,
                  const char* pluginID)
    {
        NodePtr node = make(pluginID);
        if (node) {
            wire(input, node, 0);
        }

        return node;
    }

    // A GeoAttribPaint node over a fresh grid.
    NodePtr paintOverGrid(int rows = 4,
                          int columns = 4)
    {
        const NodePtr source = grid(rows, columns);

        return source ? after(source, PLUGINID_NATRON_GEOATTRIBPAINT) : NodePtr();
    }

    GeoDetailConstPtr pull(const NodePtr& node,
                           double time = 1.,
                           bool byPassCache = false)
    {
        GeoDetailConstPtr detail;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &detail, &error, time, byPassCache)) << error;

        return detail;
    }

    EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                              GeoDetailConstPtr* detail,
                                              std::string* error,
                                              double time = 1.,
                                              bool byPassCache = false)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(time,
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

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), byPassCache), detail, error);
    }

    PXR_NS::UsdStageRefPtr writeUsd(const NodePtr& scene,
                                    const std::string& name)
    {
        NodePtr writer = make(PLUGINID_NATRON_USDWRITE);
        if (!writer) {
            return PXR_NS::UsdStageRefPtr();
        }
        wire(scene, writer, 0);
        const std::string path = tempPath(name);
        KnobOutputFile* file = knob<KnobOutputFile>(writer, kUSDWriteParamFile);
        KnobChoice* exportMode = knob<KnobChoice>(writer, kUSDWriteParamExportMode);
        KnobChoice* pathMode = knob<KnobChoice>(writer, kUSDWriteParamPathMode);
        KnobChoice* frameRange = knob<KnobChoice>(writer, kUSDWriteParamFrameRange);
        KnobInt* first = knob<KnobInt>(writer, kUSDWriteParamFirstFrame);
        KnobInt* last = knob<KnobInt>(writer, kUSDWriteParamLastFrame);
        if (!(file && exportMode && pathMode && frameRange && first && last)) {
            return PXR_NS::UsdStageRefPtr();
        }
        file->setValue(path);
        exportMode->setValue((int)USDWrite::eExportModeFlattened);
        pathMode->setValue((int)USDWrite::ePathModeRelative);
        frameRange->setValue((int)USDWrite::eFrameRangeManual);
        first->setValue(1);
        last->setValue(1);

        USDWrite* writeEffect = dynamic_cast<USDWrite*>(writer->getEffectInstance().get());
        EXPECT_TRUE(writeEffect != NULL);
        if (!writeEffect || writeEffect->writeFrameRange(1, 1, ViewIdx(0)) != eStatusOK) {
            ADD_FAILURE() << "the write failed: " << name;

            return PXR_NS::UsdStageRefPtr();
        }
        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path);
        EXPECT_TRUE(static_cast<bool>(stage)) << path;

        return stage;
    }

    // A sample through the view centre of a camera five units above the grid, looking down.
    static GeoPaintSample centreSample(const GeoDetail& detail)
    {
        GeoPaintSample sample;
        sample.camera = orthoDownY({ 0., 5., 0. }, 2.);
        sample.viewWidth = 100;
        sample.viewHeight = 100;
        sample.u = 0.5;
        sample.v = 0.5;
        const GeoPaintMesh mesh = buildMesh(detail);
        EXPECT_TRUE(geoPaintRaycast(mesh, &sample));

        return sample;
    }

private:
    QTemporaryDir _dir;
    std::vector<NodePtr> _nodes;
};

// ---------------------------------------------------------------------------------------------
// Knobs and the Attributes table

struct KnobDefault {
    const char* name;
    const char* label;
    // "bool", "double", "int", "choice", "string", "table" or "button".
    const char* kind;
    std::vector<double> values;
    const char* id;
};

class GeoAttribPaintKnobDefaults
    : public GeoAttribPaintNodeTest,
      public ::testing::WithParamInterface<KnobDefault> {
};

TEST_P(GeoAttribPaintKnobDefaults, ExistsWithItsLabelAndDefault)
{
    const KnobDefault& expected = GetParam();
    const NodePtr node = make(PLUGINID_NATRON_GEOATTRIBPAINT);
    ASSERT_TRUE(bool(node));
    const KnobIPtr k = node->getKnobByName(expected.name);
    ASSERT_TRUE(bool(k)) << expected.name;
    EXPECT_EQ(std::string(expected.label), k->getLabel()) << expected.name;
    const std::string kind = expected.kind;
    if (kind == "bool") {
        KnobBool* b = dynamic_cast<KnobBool*>(k.get());
        ASSERT_TRUE(b != NULL) << expected.name;
        EXPECT_EQ(expected.values[0] != 0., b->getValue()) << expected.name;
    } else if (kind == "double") {
        KnobDoubleBase* d = dynamic_cast<KnobDoubleBase*>(k.get());
        ASSERT_TRUE(d != NULL) << expected.name;
        ASSERT_EQ((int)expected.values.size(), d->getDimension()) << expected.name;
        for (int c = 0; c < d->getDimension(); ++c) {
            EXPECT_NEAR(expected.values[c], d->getValue(c), 1e-9) << expected.name << "[" << c << "]";
        }
    } else if (kind == "int") {
        KnobInt* i = dynamic_cast<KnobInt*>(k.get());
        ASSERT_TRUE(i != NULL) << expected.name;
        EXPECT_EQ((int)expected.values[0], i->getValue()) << expected.name;
    } else if (kind == "choice") {
        KnobChoice* c = dynamic_cast<KnobChoice*>(k.get());
        ASSERT_TRUE(c != NULL) << expected.name;
        EXPECT_EQ(std::string(expected.id), c->getActiveEntry().id) << expected.name;
    } else if (kind == "string") {
        KnobStringBase* s = dynamic_cast<KnobStringBase*>(k.get());
        ASSERT_TRUE(s != NULL) << expected.name;
        EXPECT_EQ(std::string(), s->getValue()) << expected.name;
    } else if (kind == "table") {
        EXPECT_TRUE(dynamic_cast<KnobRowTable*>(k.get()) != NULL) << expected.name;
    } else {
        EXPECT_TRUE(dynamic_cast<KnobButton*>(k.get()) != NULL) << expected.name;
    }
}

INSTANTIATE_TEST_CASE_P(
    AllKnobs,
    GeoAttribPaintKnobDefaults,
    ::testing::Values(
        KnobDefault { kGeoAttribPaintParamGroup, "Group", "string", {}, "" },
        KnobDefault { kGeoAttribPaintParamDisplayGroup, "Display Group", "bool", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamPaintOnDisplayedNode, "Paint On Displayed Node", "bool", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamAttribute, "Attribute", "choice", {}, "Cd" },
        KnobDefault { kGeoAttribPaintParamResetAllChanges, "Reset All Changes", "button", {}, "" },
        KnobDefault { kGeoAttribPaintParamLeftButtonOperation, "Left Button Operation", "choice", {}, "paintFG" },
        KnobDefault { kGeoAttribPaintParamShiftLeftButtonOperation, "Shift Left Button Operation", "choice", {}, "smooth" },
        KnobDefault { kGeoAttribPaintParamCtrlLeftButtonOperation, "Ctrl Left Button Operation", "choice", {}, "erase" },
        KnobDefault { kGeoAttribPaintParamMiddleButtonOperation, "Middle Button Operation", "choice", {}, "paintBG" },
        KnobDefault { kGeoAttribPaintParamShiftMiddleButtonOperation, "Shift Middle Button Operation", "choice", {}, "smooth" },
        KnobDefault { kGeoAttribPaintParamCtrlMiddleButtonOperation, "Ctrl Middle Button Operation", "choice", {}, "erase" },
        KnobDefault { kGeoAttribPaintParamPaintMode, "Paint Mode", "choice", {}, "over" },
        KnobDefault { kGeoAttribPaintParamShape, "Shape", "choice", {}, "surface" },
        KnobDefault { kGeoAttribPaintParamForegroundColor, "Foreground Color", "double", { 1., 0., 0. }, "" },
        KnobDefault { kGeoAttribPaintParamBackgroundColor, "Background Color", "double", { 0., 0., 0. }, "" },
        KnobDefault { kGeoAttribPaintParamForegroundFloat, "Foreground Float", "double", { 1. }, "" },
        KnobDefault { kGeoAttribPaintParamBackgroundFloat, "Background Float", "double", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamForegroundInteger, "Foreground Integer", "int", { 1. }, "" },
        KnobDefault { kGeoAttribPaintParamBackgroundInteger, "Background Integer", "int", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamRadius, "Radius", "double", { 0.1 }, "" },
        KnobDefault { kGeoAttribPaintParamSpraySize, "Spray Size", "double", { 50. }, "" },
        KnobDefault { kGeoAttribPaintParamOpacity, "Opacity", "double", { 1. }, "" },
        KnobDefault { kGeoAttribPaintParamSoftEdge, "Soft Edge", "double", { 0.5 }, "" },
        KnobDefault { kGeoAttribPaintParamConnectedOnly, "Connected Only", "bool", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamFrontFaceOnly, "Front Face Only", "bool", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamVisibleOnly, "Visible Only", "bool", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamVisibilityBias, "Visibility Bias", "double", { 0.01 }, "" },
        KnobDefault { kGeoAttribPaintParamOpacityPressure, "Opacity Pressure", "double", { 1. }, "" },
        KnobDefault { kGeoAttribPaintParamRadiusPressure, "Radius Pressure", "double", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamShowBrushPath, "Show Brush Path", "bool", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamAttributes, "Attributes", "table", {}, "" },
        KnobDefault { kGeoAttribPaintParamResetAttribute, "Reset Attribute", "button", {}, "" },
        KnobDefault { kGeoAttribPaintParamEnableMirroring, "Enable Mirroring", "bool", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamOrigin, "Origin", "double", { 0., 0., 0. }, "" },
        KnobDefault { kGeoAttribPaintParamDirection, "Direction", "double", { 1., 0., 0. }, "" },
        KnobDefault { kGeoAttribPaintParamRecacheMethod, "Recache Method", "choice", {}, "originalValues" },
        KnobDefault { kGeoAttribPaintParamRecacheStrokes, "Recache Strokes", "button", {}, "" },
        KnobDefault { kGeoAttribPaintParamSavePointCacheToProject, "Save Point Cache To Project", "bool", { 1. }, "" },
        KnobDefault { kGeoAttribPaintParamBypassPointCache, "Bypass Point Cache", "bool", { 0. }, "" },
        KnobDefault { kGeoAttribPaintParamUpdatePointCacheOnStroke, "Update Point Cache On Stroke", "bool", { 1. }, "" },
        KnobDefault { kGeoAttribPaintParamClearStrokeHistory, "Clear Stroke History", "button", {}, "" },
        KnobDefault { kGeoAttribPaintParamStrokesFile, "Strokes File", "string", {}, "" },
        KnobDefault { kGeoAttribPaintParamBakedGeometryFile, "Baked Geometry File", "string", {}, "" },
        KnobDefault { kGeoAttribPaintParamMoveStrokesToFile, "Move Strokes To File", "button", {}, "" },
        KnobDefault { kGeoAttribPaintParamLoadStrokesFromFile, "Load Strokes From File", "button", {}, "" },
        KnobDefault { kGeoAttribPaintParamMoveBakedGeometryToFile, "Move Baked Geometry To File", "button", {}, "" },
        KnobDefault { kGeoAttribPaintParamLoadBakedGeometryFromFile, "Load Baked Geometry From File", "button", {}, "" },
        KnobDefault { kGeoAttribPaintParamStrokeGeometry, "Stroke Geometry", "string", {}, "" },
        KnobDefault { kGeoAttribPaintParamBakedGeometry, "Baked Geometry", "string", {}, "" },
        KnobDefault { kGeoAttribPaintParamActiveStroke, "Active Stroke", "string", {}, "" }));

struct KnobMenu {
    const char* name;
    std::vector<std::string> ids;
    std::vector<std::string> labels;
};

class GeoAttribPaintKnobMenus
    : public GeoAttribPaintNodeTest,
      public ::testing::WithParamInterface<KnobMenu> {
};

TEST_P(GeoAttribPaintKnobMenus, OffersEveryOptionInOrder)
{
    const KnobMenu& expected = GetParam();
    const NodePtr node = make(PLUGINID_NATRON_GEOATTRIBPAINT);
    ASSERT_TRUE(bool(node));
    KnobChoice* choice = knob<KnobChoice>(node, expected.name);
    ASSERT_TRUE(choice != NULL) << expected.name;
    const std::vector<ChoiceOption> entries = choice->getEntries_mt_safe();
    ASSERT_EQ(expected.ids.size(), entries.size()) << expected.name;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        EXPECT_EQ(expected.ids[i], entries[i].id) << expected.name << " option " << i;
        EXPECT_EQ(expected.labels[i], entries[i].label) << expected.name << " option " << i;
    }
}

namespace {
const std::vector<std::string> kOperationIds = { "paintFG", "smooth", "erase", "sampleFG", "paintBG", "sampleBG" };
const std::vector<std::string> kOperationLabels = { "Paint FG", "Smooth", "Erase", "Sample FG", "Paint BG", "Sample BG" };
} // namespace

INSTANTIATE_TEST_CASE_P(
    AllMenus,
    GeoAttribPaintKnobMenus,
    ::testing::Values(
        KnobMenu { kGeoAttribPaintParamLeftButtonOperation, kOperationIds, kOperationLabels },
        KnobMenu { kGeoAttribPaintParamShiftLeftButtonOperation, kOperationIds, kOperationLabels },
        KnobMenu { kGeoAttribPaintParamCtrlLeftButtonOperation, kOperationIds, kOperationLabels },
        KnobMenu { kGeoAttribPaintParamMiddleButtonOperation, kOperationIds, kOperationLabels },
        KnobMenu { kGeoAttribPaintParamShiftMiddleButtonOperation, kOperationIds, kOperationLabels },
        KnobMenu { kGeoAttribPaintParamCtrlMiddleButtonOperation, kOperationIds, kOperationLabels },
        KnobMenu { kGeoAttribPaintParamPaintMode,
                   { "over", "add", "maximum", "minimum", "multiply" },
                   { "Over", "Add", "Maximum", "Minimum", "Multiply" } },
        KnobMenu { kGeoAttribPaintParamShape,
                   { "volume", "surface", "screen", "fill", "nearestPoint" },
                   { "Volume", "Surface", "Screen", "Fill", "Nearest Point" } },
        KnobMenu { kGeoAttribPaintParamRecacheMethod,
                   { "originalValues", "reSendRays", "primitiveUV", "textureUV" },
                   { "Original Values", "Re-Send Rays", "Primitive UV", "Texture UV" } }));

TEST_F(GeoAttribPaintNodeTest, TheAttributesTableDefaultsToColorCdAndTheHiddenKnobsAreSecret)
{
    const NodePtr node = make(PLUGINID_NATRON_GEOATTRIBPAINT);
    ASSERT_TRUE(bool(node));
    KnobTable* table = knob<KnobTable>(node, kGeoAttribPaintParamAttributes);
    ASSERT_TRUE(table != NULL);
    std::list<std::vector<std::string>> rows;
    table->getTable(&rows);
    const std::list<std::vector<std::string>> expected = { { "color", "Cd" } };
    EXPECT_EQ(expected, rows);
    for (const char* name : { kGeoAttribPaintParamStrokeGeometry, kGeoAttribPaintParamBakedGeometry, kGeoAttribPaintParamActiveStroke }) {
        const KnobIPtr k = node->getKnobByName(name);
        ASSERT_TRUE(bool(k)) << name;
        EXPECT_TRUE(k->getIsSecret()) << name;
    }
    for (const char* name : { kGeoAttribPaintParamStrokeGeometry, kGeoAttribPaintParamBakedGeometry, kGeoAttribPaintParamActiveStroke }) {
        EXPECT_FALSE(node->getKnobByName(name)->isAnimationEnabled()) << name;
    }
    const KnobIPtr baked = node->getKnobByName(kGeoAttribPaintParamBakedGeometry);
    EXPECT_TRUE(baked->isHashExempt());
    EXPECT_FALSE(baked->getEvaluateOnChange());
}

TEST_F(GeoAttribPaintNodeTest, ListedAttributesAreCreatedWithTheirDefaults)
{
    const NodePtr paint = paintOverGrid();
    ASSERT_TRUE(bool(paint));
    setTable(paint, { { "color", "Cd" }, { "float", "mask" } });
    const GeoDetailConstPtr out = pull(paint);
    ASSERT_TRUE(bool(out));
    for (GeoIndex p = 0; p < out->pointCount(); ++p) {
        expectTuple(pointTuple(out, "Cd", p), 1., 1., 1.);
        EXPECT_NEAR(0., pointTuple(out, "mask", p)[0], kTolerance);
    }
}

TEST_F(GeoAttribPaintNodeTest, AnInputAttributeOfAnotherTypeIsAnErrorNamingBoth)
{
    const NodePtr source = grid(2, 2);
    const NodePtr wrangle = source ? after(source, PLUGINID_NATRON_GEOWRANGLE) : NodePtr();
    ASSERT_TRUE(bool(wrangle));
    setString(wrangle, kGeoWrangleParamSnippet, "f@tint = 0.5;");
    const NodePtr paint = after(wrangle, PLUGINID_NATRON_GEOATTRIBPAINT);
    ASSERT_TRUE(bool(paint));
    setTable(paint, { { "color", "tint" } });
    GeoDetailConstPtr out;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(paint, &out, &error));
    EXPECT_NE(std::string::npos, error.find("tint")) << error;
    EXPECT_NE(std::string::npos, error.find("float")) << error;
    EXPECT_NE(std::string::npos, error.find("color")) << error;
}

TEST_F(GeoAttribPaintNodeTest, TheBridgeAuthorsAPaintedFloatAsAPrimvar)
{
    const NodePtr paint = paintOverGrid();
    ASSERT_TRUE(bool(paint));
    setTable(paint, { { "color", "Cd" }, { "float", "mask" } });
    const NodePtr toUSD = after(paint, PLUGINID_NATRON_GEOTOUSD);
    ASSERT_TRUE(bool(toUSD));
    const PXR_NS::UsdStageRefPtr stage = writeUsd(toUSD, "mask.usda");
    ASSERT_TRUE(static_cast<bool>(stage));
    const PXR_NS::UsdGeomMesh mesh = onlyAuthoredMesh(stage);
    ASSERT_TRUE(static_cast<bool>(mesh));
    const PXR_NS::UsdGeomPrimvar mask = PXR_NS::UsdGeomPrimvarsAPI(mesh.GetPrim()).GetPrimvar(PXR_NS::TfToken("mask"));
    EXPECT_TRUE(mask.IsDefined());
}

TEST_F(GeoAttribPaintNodeTest, RenamingAPaintedRowMovesItsStrokesAndCache)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.) }));
    const GeoDetailConstPtr painted = pull(paint);
    ASSERT_TRUE(bool(painted));
    node->applyPendingCacheWrite();
    const std::uint64_t replayed = node->getReplayedStrokeCount();

    setTable(paint, { { "color", "tint" } });
    const std::vector<GeoPaintStroke> strokes = decoded(knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
    ASSERT_EQ(1u, strokes.size());
    EXPECT_EQ("tint", strokes[0].attribute);
    const GeoDetailConstPtr renamed = pull(paint);
    ASSERT_TRUE(bool(renamed));
    expectTuple(pointTuple(renamed, "tint", 0), 1., 0., 0.);
    EXPECT_TRUE(renamed->findAttribute(eGeoAttribClassPoint, "Cd") == nullptr);
    EXPECT_EQ(replayed, node->getReplayedStrokeCount());
}

TEST_F(GeoAttribPaintNodeTest, AddingARowLeavesThePaintOnItsAttributeAndTheNewOneUnpainted)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    KnobRowTable* table = knob<KnobRowTable>(paint, kGeoAttribPaintParamAttributes);
    ASSERT_TRUE(table != NULL);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.) }));
    ASSERT_TRUE(bool(pull(paint)));
    node->applyPendingCacheWrite();

    // The Add button appends makeNewRow(), then the user picks the new row's type and name.
    const std::vector<std::string> added = table->makeNewRow();
    const std::vector<std::string> expectedAdded = { "color", "attrib" };
    EXPECT_EQ(expectedAdded, added);
    table->appendRow(added);
    setTable(paint, { { "color", "Cd" }, { "float", "attrib" } });
    setTable(paint, { { "color", "Cd" }, { "float", "mask" } });

    std::list<std::vector<std::string>> rows;
    table->getTable(&rows);
    const std::list<std::vector<std::string>> expectedRows = { { "color", "Cd" }, { "float", "mask" } };
    EXPECT_EQ(expectedRows, rows);
    const std::vector<GeoPaintStroke> strokes = decoded(knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
    ASSERT_EQ(1u, strokes.size());
    EXPECT_EQ("Cd", strokes[0].attribute);
    EXPECT_EQ("Cd", knob<KnobChoice>(paint, kGeoAttribPaintParamAttribute)->getActiveEntry().id);
    const GeoDetailConstPtr out = pull(paint);
    ASSERT_TRUE(bool(out));
    for (GeoIndex p = 0; p < out->pointCount(); ++p) {
        expectTuple(pointTuple(out, "Cd", p), 1., 0., 0.);
        EXPECT_NEAR(0., pointTuple(out, "mask", p)[0], kTolerance);
    }
}

TEST_F(GeoAttribPaintNodeTest, RenamingARowThatDuplicatesAPaintedNameLeavesThePaint)
{
    const NodePtr paint = paintOverGrid();
    ASSERT_TRUE(bool(paint));
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.) }));
    ASSERT_TRUE(bool(pull(paint)));

    KnobRowTable* table = knob<KnobRowTable>(paint, kGeoAttribPaintParamAttributes);
    ASSERT_TRUE(table != NULL);

    setTable(paint, { { "color", "Cd" }, { "color", "Cd" } });
    setTable(paint, { { "color", "Cd" }, { "float", "Cd" } });
    std::list<std::vector<std::string>> rows;
    table->getTable(&rows);
    const std::list<std::vector<std::string>> retyped = { { "color", "Cd" }, { "float", "Cd" } };
    EXPECT_EQ(retyped, rows);

    setTable(paint, { { "color", "Cd" }, { "color", "Cd" } });
    setTable(paint, { { "color", "Cd" }, { "color", "tint" } });
    const std::vector<GeoPaintStroke> strokes = decoded(knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
    ASSERT_EQ(1u, strokes.size());
    EXPECT_EQ("Cd", strokes[0].attribute);
    const GeoDetailConstPtr out = pull(paint);
    ASSERT_TRUE(bool(out));
    expectTuple(pointTuple(out, "Cd", 0), 1., 0., 0.);
    expectTuple(pointTuple(out, "tint", 0), 1., 1., 1.);
}

TEST_F(GeoAttribPaintNodeTest, ReorderingAndRemovingRowsLeavesThePaintOnItsAttribute)
{
    const NodePtr paint = paintOverGrid();
    ASSERT_TRUE(bool(paint));
    setTable(paint, { { "color", "Cd" }, { "color", "tint" } });
    setString(paint, kGeoAttribPaintParamStrokeGeometry,
              encodeStrokes({ fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.),
                              fillStroke(eGeoPaintModeOver, { 0., 0., 1. }, 1., "tint") }));
    ASSERT_TRUE(bool(pull(paint)));

    setTable(paint, { { "color", "tint" }, { "color", "Cd" } });
    std::vector<GeoPaintStroke> strokes = decoded(knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
    ASSERT_EQ(2u, strokes.size());
    EXPECT_EQ("Cd", strokes[0].attribute);
    EXPECT_EQ("tint", strokes[1].attribute);
    GeoDetailConstPtr out = pull(paint);
    ASSERT_TRUE(bool(out));
    expectTuple(pointTuple(out, "Cd", 0), 1., 0., 0.);
    expectTuple(pointTuple(out, "tint", 0), 0., 0., 1.);

    setTable(paint, { { "color", "Cd" } });
    strokes = decoded(knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
    ASSERT_EQ(2u, strokes.size());
    EXPECT_EQ("Cd", strokes[0].attribute);
    out = pull(paint);
    ASSERT_TRUE(bool(out));
    expectTuple(pointTuple(out, "Cd", 0), 1., 0., 0.);
    EXPECT_TRUE(out->findAttribute(eGeoAttribClassPoint, "tint") == nullptr);
}

TEST_F(GeoAttribPaintNodeTest, RenamingThePaintedAttributeKeepsItChosen)
{
    const NodePtr paint = paintOverGrid();
    ASSERT_TRUE(bool(paint));
    setTable(paint, { { "color", "Cd" }, { "float", "mask" } });
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.) }));
    ASSERT_TRUE(bool(pull(paint)));
    setChoice(paint, kGeoAttribPaintParamAttribute, "Cd");

    setTable(paint, { { "color", "tint" }, { "float", "mask" } });
    EXPECT_EQ("tint", knob<KnobChoice>(paint, kGeoAttribPaintParamAttribute)->getActiveEntry().id);
}

TEST_F(GeoAttribPaintNodeTest, TheTypeColumnOffersAMenuOfTheTypesAndEachRoundTrips)
{
    const NodePtr paint = make(PLUGINID_NATRON_GEOATTRIBPAINT);
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    KnobRowTable* table = knob<KnobRowTable>(paint, kGeoAttribPaintParamAttributes);
    ASSERT_TRUE(table != NULL);
    ASSERT_EQ(2, table->getColumnsCount());
    EXPECT_EQ("Attribute Type", table->getColumnLabel(0));
    EXPECT_EQ("Attribute Name", table->getColumnLabel(1));
    EXPECT_TRUE(table->getColumnChoices(1).empty());

    const std::vector<ChoiceOption> choices = table->getColumnChoices(0);
    const std::vector<std::string> ids = { "color", "float", "integer" };
    const std::vector<std::string> labels = { "Color", "Float", "Integer" };
    const GeoPaintAttribTypeEnum types[] = { eGeoPaintAttribColor, eGeoPaintAttribFloat, eGeoPaintAttribInteger };
    ASSERT_EQ(ids.size(), choices.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        EXPECT_EQ(ids[i], choices[i].id);
        EXPECT_EQ(labels[i], choices[i].label);

        setTable(paint, { { choices[i].id, "v" } });
        std::list<std::vector<std::string>> rows;
        table->getTable(&rows);
        ASSERT_EQ(1u, rows.size());
        EXPECT_EQ(ids[i], rows.front()[0]);
        std::vector<GeoAttribPaintAttribute> attributes;
        std::string error;
        ASSERT_TRUE(node->getAttributes(&attributes, &error)) << error;
        ASSERT_EQ(1u, attributes.size());
        EXPECT_EQ(types[i], attributes[0].type);
        EXPECT_EQ("v", attributes[0].name);
    }
}

TEST_F(GeoAttribPaintNodeTest, ANewRowGetsANameNoRowHolds)
{
    const NodePtr paint = make(PLUGINID_NATRON_GEOATTRIBPAINT);
    ASSERT_TRUE(bool(paint));
    KnobRowTable* table = knob<KnobRowTable>(paint, kGeoAttribPaintParamAttributes);
    ASSERT_TRUE(table != NULL);
    table->appendRow(table->makeNewRow());
    table->appendRow(table->makeNewRow());
    table->appendRow(table->makeNewRow());
    std::list<std::vector<std::string>> rows;
    table->getTable(&rows);
    const std::list<std::vector<std::string>> expected = { { "color", "Cd" }, { "color", "attrib" }, { "color", "attrib1" }, { "color", "attrib2" } };
    EXPECT_EQ(expected, rows);
}

// ---------------------------------------------------------------------------------------------
// Replay and the point cache

TEST_F(GeoAttribPaintNodeTest, TwoStrokesGiveTheHandComputedColour)
{
    const NodePtr paint = paintOverGrid();
    ASSERT_TRUE(bool(paint));
    // White under red at 0.5 is (1, 0.5, 0.5); multiplied by 0.5 it is (0.5, 0.25, 0.25).
    setString(paint, kGeoAttribPaintParamStrokeGeometry,
              encodeStrokes({ fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 0.5),
                              fillStroke(eGeoPaintModeMultiply, { 0.5, 0.5, 0.5 }, 1.) }));
    const GeoDetailConstPtr out = pull(paint);
    ASSERT_TRUE(bool(out));
    for (GeoIndex p = 0; p < out->pointCount(); ++p) {
        expectTuple(pointTuple(out, "Cd", p), 0.5, 0.25, 0.25);
    }
}

TEST_F(GeoAttribPaintNodeTest, UndoingAStrokeServesTheEarlierCacheWithoutReplaying)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    const GeoPaintStroke first = fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 0.5);
    const GeoPaintStroke second = fillStroke(eGeoPaintModeMultiply, { 0.5, 0.5, 0.5 }, 1.);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ first }));
    ASSERT_TRUE(bool(pull(paint)));
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ first, second }));
    ASSERT_TRUE(bool(pull(paint)));
    const std::uint64_t replayed = node->getReplayedStrokeCount();
    EXPECT_EQ(2u, replayed);

    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ first }));
    const GeoDetailConstPtr out = pull(paint);
    ASSERT_TRUE(bool(out));
    expectTuple(pointTuple(out, "Cd", 0), 1., 0.5, 0.5);
    EXPECT_EQ(replayed, node->getReplayedStrokeCount());
}

TEST_F(GeoAttribPaintNodeTest, AChangedPointCountReplaysAndWarnsOfSkippedSamples)
{
    const NodePtr source = grid(4, 4);
    const NodePtr paint = source ? after(source, PLUGINID_NATRON_GEOATTRIBPAINT) : NodePtr();
    ASSERT_TRUE(bool(paint));
    setChoice(paint, kGeoAttribPaintParamRecacheMethod, "primitiveUV");
    const GeoDetailConstPtr before = pull(source);
    ASSERT_TRUE(bool(before));
    // A sample on the last of the sixteen quads, which a 2 x 2 grid lacks.
    GeoPaintSample sample;
    sample.hasHit = true;
    sample.primitive = 15;
    sample.primitiveVertexCount = 4;
    sample.primitiveTriangle = 0;
    sample.barycentrics = { 1. / 3., 1. / 3., 1. / 3. };
    GeoPaintStroke stroke = fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.);
    stroke.shape = eGeoPaintShapeVolume;
    stroke.radius = 0.1;
    stroke.samples = { sample };
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ stroke }));
    ASSERT_TRUE(bool(pull(paint)));
    EXPECT_EQ(std::string::npos, message(paint).find("skipped")) << message(paint);

    setInt(source, kGeoPrimitiveParamGridRows, 2);
    setInt(source, kGeoPrimitiveParamGridColumns, 2);
    const GeoDetailConstPtr out = pull(paint);
    ASSERT_TRUE(bool(out));
    EXPECT_EQ(9, out->pointCount());
    EXPECT_NE(std::string::npos, message(paint).find("skipped")) << message(paint);
}

TEST_F(GeoAttribPaintNodeTest, BypassWithReSendRaysFollowsTheMovedSurface)
{
    const NodePtr source = grid(4, 4);
    const NodePtr transform = source ? after(source, PLUGINID_NATRON_GEOTRANSFORM) : NodePtr();
    const NodePtr paint = transform ? after(transform, PLUGINID_NATRON_GEOATTRIBPAINT) : NodePtr();
    ASSERT_TRUE(bool(paint));
    const GeoDetailConstPtr input = pull(transform);
    ASSERT_TRUE(bool(input));
    GeoPaintStroke stroke = fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.);
    stroke.shape = eGeoPaintShapeVolume;
    stroke.radius = 0.1;
    stroke.samples = { centreSample(*input) };
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ stroke }));
    const GeoDetailConstPtr painted = pull(paint);
    ASSERT_TRUE(bool(painted));
    const GeoIndex centre = nearestPoint(*painted, 0., 0., 0.);
    expectTuple(pointTuple(painted, "Cd", centre), 1., 0., 0.);

    // Half a unit along X, the point under the view centre is another one.
    setVector(transform, kGeoTransformParamTranslate, 0.5, 0., 0.);
    setChoice(paint, kGeoAttribPaintParamRecacheMethod, "reSendRays");
    setBool(paint, kGeoAttribPaintParamBypassPointCache, true);
    const GeoDetailConstPtr moved = pull(paint);
    ASSERT_TRUE(bool(moved));
    const GeoIndex underCentre = nearestPoint(*moved, 0., 0., 0.);
    ASSERT_NE(centre, underCentre);
    expectTuple(pointTuple(moved, "Cd", underCentre), 1., 0., 0.);
    expectTuple(pointTuple(moved, "Cd", centre), 1., 1., 1.);
}

TEST_F(GeoAttribPaintNodeTest, ClearingTheHistoryThenRecachingWarnsAndKeepsTheOutput)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 0., 1., 0. }, 1.) }));
    ASSERT_TRUE(bool(pull(paint)));
    node->applyPendingCacheWrite();

    KnobButton* clear = knob<KnobButton>(paint, kGeoAttribPaintParamClearStrokeHistory);
    KnobButton* recache = knob<KnobButton>(paint, kGeoAttribPaintParamRecacheStrokes);
    ASSERT_TRUE(clear && recache);
    clear->trigger();
    EXPECT_EQ(std::string(), knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
    recache->trigger();
    const GeoDetailConstPtr out = pull(paint);
    ASSERT_TRUE(bool(out));
    expectTuple(pointTuple(out, "Cd", 0), 0., 1., 0.);
    EXPECT_NE(std::string::npos, message(paint).find("No strokes are stored")) << message(paint);
}

TEST_F(GeoAttribPaintNodeTest, UpdateOffWarnsUntilBypassIsOn)
{
    const NodePtr paint = paintOverGrid();
    ASSERT_TRUE(bool(paint));
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 0., 1., 0. }, 1.) }));
    setBool(paint, kGeoAttribPaintParamUpdatePointCacheOnStroke, false);
    ASSERT_TRUE(bool(pull(paint)));
    EXPECT_NE(std::string::npos, message(paint).find("Update Point Cache On Stroke is off")) << message(paint);

    setBool(paint, kGeoAttribPaintParamBypassPointCache, true);
    const GeoDetailConstPtr out = pull(paint);
    ASSERT_TRUE(bool(out));
    expectTuple(pointTuple(out, "Cd", 0), 0., 1., 0.);
    EXPECT_EQ(std::string::npos, message(paint).find("Update Point Cache On Stroke is off")) << message(paint);
}

TEST_F(GeoAttribPaintNodeTest, RenamingWithUpdateOffKeepsTheStrokesThePointCacheLacks)
{
    const NodePtr paint = paintOverGrid();
    ASSERT_TRUE(bool(paint));
    const GeoPaintStroke first = fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.);
    const GeoPaintStroke second = fillStroke(eGeoPaintModeMultiply, { 0.5, 0.5, 0.5 }, 1.);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ first }));
    ASSERT_TRUE(bool(pull(paint)));
    setBool(paint, kGeoAttribPaintParamUpdatePointCacheOnStroke, false);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ first, second }));
    const GeoDetailConstPtr frozen = pull(paint);
    ASSERT_TRUE(bool(frozen));
    expectTuple(pointTuple(frozen, "Cd", 0), 1., 0., 0.);

    setTable(paint, { { "color", "tint" } });
    setBool(paint, kGeoAttribPaintParamUpdatePointCacheOnStroke, true);
    const GeoDetailConstPtr out = pull(paint, 1., true /*byPassCache*/);
    ASSERT_TRUE(bool(out));
    expectTuple(pointTuple(out, "tint", 0), 0.5, 0., 0.);
}

TEST_F(GeoAttribPaintNodeTest, WithSaveOffTheCacheIsNotStoredAndAReloadReplaysToTheSameValues)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    const std::string strokes = encodeStrokes({ fillStroke(eGeoPaintModeOver, { 0., 0., 1. }, 0.75) });
    setString(paint, kGeoAttribPaintParamStrokeGeometry, strokes);
    ASSERT_TRUE(bool(pull(paint)));
    node->applyPendingCacheWrite();
    KnobString* baked = knob<KnobString>(paint, kGeoAttribPaintParamBakedGeometry);
    ASSERT_TRUE(baked != NULL);
    EXPECT_FALSE(baked->getValue().empty());

    setBool(paint, kGeoAttribPaintParamSavePointCacheToProject, false);
    const GeoDetailConstPtr out = pull(paint);
    ASSERT_TRUE(bool(out));
    node->applyPendingCacheWrite();
    EXPECT_TRUE(baked->getValue().empty());

    // A reloaded project has the strokes and no cache. The reloaded node hashes like the first, so
    // the geometry cache would serve the first node's output: a reload starts from an empty one.
    const NodePtr reloaded = paintOverGrid();
    ASSERT_TRUE(bool(reloaded));
    setBool(reloaded, kGeoAttribPaintParamSavePointCacheToProject, false);
    setString(reloaded, kGeoAttribPaintParamStrokeGeometry, strokes);
    const GeoDetailConstPtr replayed = pull(reloaded, 1., true /*byPassCache*/);
    ASSERT_TRUE(bool(replayed));
    ASSERT_EQ(out->pointCount(), replayed->pointCount());
    for (GeoIndex p = 0; p < out->pointCount(); ++p) {
        const std::array<float, 3> expected = pointTuple(out, "Cd", p);
        expectTuple(pointTuple(replayed, "Cd", p), expected[0], expected[1], expected[2]);
    }
    EXPECT_EQ(1u, effect(reloaded)->getReplayedStrokeCount());
}

TEST_F(GeoAttribPaintNodeTest, AnAbortedReplayReturnsAborted)
{
    const GeoDetail detail = makeGrid(4, 4);
    const GeoPaintMesh mesh = buildMesh(detail);
    const std::vector<GeoAttribPaintAttribute> attributes = { { "Cd", eGeoPaintAttribColor } };
    const std::vector<GeoPaintStroke> strokes = { fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.) };
    GeoPaintCache cache;
    int skipped = 0;
    std::string error;
    EXPECT_EQ(GeoAttribPaint::eReplayAborted,
              GeoAttribPaint::replayStrokes(detail, mesh, attributes, strokes, 0, strokes.size(), eGeoPaintRecacheOriginalValues, &cache, &skipped, []() { return true; }, &error));
    EXPECT_EQ(GeoAttribPaint::eReplayOK,
              GeoAttribPaint::replayStrokes(detail, mesh, attributes, strokes, 0, strokes.size(), eGeoPaintRecacheOriginalValues,
                                            &cache, &skipped, std::function<bool()>(), &error))
        << error;
}

// ---------------------------------------------------------------------------------------------
// Strokes File and Baked Geometry File

TEST_F(GeoAttribPaintNodeTest, MovingTheStrokesToAFileAndLoadingThemBackKeepsTheOutput)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    const std::string strokes = encodeStrokes({ fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 0.5) });
    setString(paint, kGeoAttribPaintParamStrokeGeometry, strokes);
    const GeoDetailConstPtr before = pull(paint);
    ASSERT_TRUE(bool(before));

    const std::string path = tempPath("strokes.ngeo");
    setString(paint, kGeoAttribPaintParamStrokesFile, path);
    std::string error;
    ASSERT_TRUE(node->moveStrokesToFile(&error)) << error;
    EXPECT_TRUE(QFile::exists(QString::fromStdString(path)));
    EXPECT_EQ(std::string(), knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
    const GeoDetailConstPtr fromFile = pull(paint);
    ASSERT_TRUE(bool(fromFile));
    expectTuple(pointTuple(fromFile, "Cd", 0), 1., 0.5, 0.5);

    ASSERT_TRUE(node->loadStrokesFromFile(&error)) << error;
    EXPECT_EQ(strokes, knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
    EXPECT_EQ(std::string(), knob<KnobOutputFile>(paint, kGeoAttribPaintParamStrokesFile)->getValue());
}

TEST_F(GeoAttribPaintNodeTest, MovingTheBakedGeometryToAFileAndLoadingItBackKeepsTheOutput)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 0., 1., 0. }, 0.5) }));
    ASSERT_TRUE(bool(pull(paint)));
    node->applyPendingCacheWrite();
    KnobString* baked = knob<KnobString>(paint, kGeoAttribPaintParamBakedGeometry);
    const std::string text = baked->getValue();
    ASSERT_FALSE(text.empty());
    const std::uint64_t replayed = node->getReplayedStrokeCount();

    setString(paint, kGeoAttribPaintParamBakedGeometryFile, tempPath("baked.ngeo"));
    std::string error;
    ASSERT_TRUE(node->moveBakedGeometryToFile(&error)) << error;
    EXPECT_TRUE(baked->getValue().empty());
    const GeoDetailConstPtr fromFile = pull(paint);
    ASSERT_TRUE(bool(fromFile));
    expectTuple(pointTuple(fromFile, "Cd", 0), 0.5, 1., 0.5);
    EXPECT_EQ(replayed, node->getReplayedStrokeCount());

    ASSERT_TRUE(node->loadBakedGeometryFromFile(&error)) << error;
    EXPECT_FALSE(baked->getValue().empty());
}

TEST_F(GeoAttribPaintNodeTest, AMissingStrokesFileIsAnErrorWithItsPath)
{
    const NodePtr paint = paintOverGrid();
    ASSERT_TRUE(bool(paint));
    const std::string path = tempPath("missing.ngeo");
    setString(paint, kGeoAttribPaintParamStrokesFile, path);
    GeoDetailConstPtr out;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(paint, &out, &error));
    EXPECT_NE(std::string::npos, error.find(path)) << error;

    std::string loadError;
    EXPECT_FALSE(effect(paint)->loadStrokesFromFile(&loadError));
    EXPECT_NE(std::string::npos, loadError.find(path)) << loadError;
}

TEST_F(GeoAttribPaintNodeTest, ResetAllChangesAlsoEmptiesBothFiles)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.) }));
    ASSERT_TRUE(bool(pull(paint)));
    node->applyPendingCacheWrite();
    setString(paint, kGeoAttribPaintParamBakedGeometryFile, tempPath("reset_baked.ngeo"));
    setString(paint, kGeoAttribPaintParamStrokesFile, tempPath("reset_strokes.ngeo"));
    std::string error;
    ASSERT_TRUE(node->moveBakedGeometryToFile(&error)) << error;
    ASSERT_TRUE(node->moveStrokesToFile(&error)) << error;
    const GeoDetailConstPtr fromFiles = pull(paint, 1., true /*byPassCache*/);
    ASSERT_TRUE(bool(fromFiles));
    expectTuple(pointTuple(fromFiles, "Cd", 0), 1., 0., 0.);

    KnobButton* reset = knob<KnobButton>(paint, kGeoAttribPaintParamResetAllChanges);
    ASSERT_TRUE(reset != NULL);
    reset->trigger();
    EXPECT_EQ(std::string(), knob<KnobOutputFile>(paint, kGeoAttribPaintParamStrokesFile)->getValue());
    EXPECT_EQ(std::string(), knob<KnobOutputFile>(paint, kGeoAttribPaintParamBakedGeometryFile)->getValue());
    const GeoDetailConstPtr out = pull(paint, 1., true /*byPassCache*/);
    ASSERT_TRUE(bool(out));
    for (GeoIndex p = 0; p < out->pointCount(); ++p) {
        expectTuple(pointTuple(out, "Cd", p), 1., 1., 1.);
    }
}

TEST_F(GeoAttribPaintNodeTest, ClearingTheHistoryOfStrokesInAFileAppliesThemOnce)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeMultiply, { 0.5, 0.5, 0.5 }, 1.) }));
    ASSERT_TRUE(bool(pull(paint)));
    setString(paint, kGeoAttribPaintParamStrokesFile, tempPath("clear_strokes.ngeo"));
    std::string error;
    ASSERT_TRUE(node->moveStrokesToFile(&error)) << error;
    const GeoDetailConstPtr fromFile = pull(paint);
    ASSERT_TRUE(bool(fromFile));
    expectTuple(pointTuple(fromFile, "Cd", 0), 0.5, 0.5, 0.5);

    KnobButton* clear = knob<KnobButton>(paint, kGeoAttribPaintParamClearStrokeHistory);
    ASSERT_TRUE(clear != NULL);
    clear->trigger();
    EXPECT_EQ(std::string(), knob<KnobOutputFile>(paint, kGeoAttribPaintParamStrokesFile)->getValue());
    const GeoDetailConstPtr out = pull(paint, 1., true /*byPassCache*/);
    ASSERT_TRUE(bool(out));
    expectTuple(pointTuple(out, "Cd", 0), 0.5, 0.5, 0.5);
}

TEST_F(GeoAttribPaintNodeTest, RenamingAPaintedRowRenamesTheStrokesOfTheStrokesFile)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 1.) }));
    ASSERT_TRUE(bool(pull(paint)));
    setString(paint, kGeoAttribPaintParamStrokesFile, tempPath("rename_strokes.ngeo"));
    std::string error;
    ASSERT_TRUE(node->moveStrokesToFile(&error)) << error;
    ASSERT_TRUE(bool(pull(paint)));

    setTable(paint, { { "color", "tint" } });
    const std::vector<GeoPaintStroke> strokes = decoded(knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
    ASSERT_EQ(1u, strokes.size());
    EXPECT_EQ("tint", strokes[0].attribute);
    const GeoDetailConstPtr out = pull(paint, 1., true /*byPassCache*/);
    ASSERT_TRUE(bool(out));
    expectTuple(pointTuple(out, "tint", 0), 1., 0., 0.);
    EXPECT_TRUE(out->findAttribute(eGeoAttribClassPoint, "Cd") == nullptr);
}

// ---------------------------------------------------------------------------------------------
// The paint interact

TEST_F(GeoAttribPaintNodeTest, ButtonsAndModifiersChooseTheOperationTheKnobsBind)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    GeoAttribPaintInteract* interact = node->getInteract();
    ASSERT_TRUE(interact != NULL);
    EXPECT_EQ(eGeoPaintOperationPaintFG, interact->operationFor(Qt::LeftButton, Qt::NoModifier));
    EXPECT_EQ(eGeoPaintOperationSmooth, interact->operationFor(Qt::MiddleButton, Qt::ShiftModifier));
    EXPECT_EQ(eGeoPaintOperationErase, interact->operationFor(Qt::LeftButton, Qt::ControlModifier));
    setChoice(paint, kGeoAttribPaintParamCtrlLeftButtonOperation, "sampleBG");
    EXPECT_EQ(eGeoPaintOperationSampleBG, interact->operationFor(Qt::LeftButton, Qt::ControlModifier));
}

TEST_F(GeoAttribPaintNodeTest, AStrokeOfTheInteractAppendsOneStroke)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 0., 0., 1. }, 0.5) }));
    ASSERT_TRUE(bool(pull(paint)));
    GeoAttribPaintInteract* interact = node->getInteract();
    const SceneRaster::ExplicitCamera camera = orthoDownY({ 0., 5., 0. }, 2.);

    ASSERT_TRUE(interact->penDown(camera, 100, 100, 0.5, 0.5, 1., 0., 1., Qt::MiddleButton, Qt::ShiftModifier)) << interact->message();
    EXPECT_EQ(eGeoPaintStrokeSmooth, interact->openStroke().operation);
    interact->endStroke();

    ASSERT_TRUE(interact->penDown(camera, 100, 100, 0.5, 0.5, 1., 0., 1., Qt::LeftButton, Qt::ControlModifier)) << interact->message();
    EXPECT_EQ(eGeoPaintStrokeErase, interact->openStroke().operation);
    interact->endStroke();

    ASSERT_TRUE(interact->penDown(camera, 100, 100, 0.5, 0.5, 1., 0., 1., Qt::LeftButton, Qt::NoModifier)) << interact->message();
    EXPECT_TRUE(interact->isPenDown());
    EXPECT_EQ(eGeoPaintStrokePaint, interact->openStroke().operation);
    EXPECT_TRUE(interact->penMotion(0.55, 0.5, 1., 0.01));
    std::string before;
    std::string after;
    ASSERT_TRUE(interact->penUp(&before, &after));
    EXPECT_FALSE(interact->isPenDown());
    const std::vector<GeoPaintStroke> previous = decoded(before);
    const std::vector<GeoPaintStroke> next = decoded(after);
    EXPECT_EQ(previous.size() + 1, next.size());
    ASSERT_FALSE(next.empty());
    EXPECT_EQ(eGeoPaintStrokePaint, next.back().operation);
    EXPECT_EQ(2u, next.back().samples.size());
    EXPECT_NEAR(1., next.back().value[0], kTolerance);
    EXPECT_EQ(after, knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
    EXPECT_EQ(std::string(), knob<KnobString>(paint, kGeoAttribPaintParamActiveStroke)->getValue());
}

TEST_F(GeoAttribPaintNodeTest, SampleFgCopiesTheColourUnderThePen)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 0., 1., 0. }, 0.5) }));
    ASSERT_TRUE(bool(pull(paint)));
    setChoice(paint, kGeoAttribPaintParamLeftButtonOperation, "sampleFG");
    GeoAttribPaintInteract* interact = node->getInteract();
    ASSERT_TRUE(interact->penDown(orthoDownY({ 0., 5., 0. }, 2.), 100, 100, 0.5, 0.5, 1., 0., 1., Qt::LeftButton, Qt::NoModifier))
        << interact->message();
    EXPECT_FALSE(interact->isPenDown());
    KnobColor* fg = knob<KnobColor>(paint, kGeoAttribPaintParamForegroundColor);
    ASSERT_TRUE(fg != NULL);
    EXPECT_NEAR(0.5, fg->getValue(0), kTolerance);
    EXPECT_NEAR(1., fg->getValue(1), kTolerance);
    EXPECT_NEAR(0.5, fg->getValue(2), kTolerance);
}

TEST_F(GeoAttribPaintNodeTest, APenDownBeforeAnyCookStartsOneAndLaterSucceeds)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    GeoAttribPaintInteract* interact = node->getInteract();
    const SceneRaster::ExplicitCamera camera = orthoDownY({ 0., 5., 0. }, 2.);
    EXPECT_FALSE(interact->penDown(camera, 100, 100, 0.5, 0.5, 1., 0., 1., Qt::LeftButton, Qt::NoModifier));
    EXPECT_FALSE(interact->message().empty());
    QThreadPool::globalInstance()->waitForDone();
    EXPECT_TRUE(interact->penDown(camera, 100, 100, 0.5, 0.5, 1., 0., 1., Qt::LeftButton, Qt::NoModifier)) << interact->message();
    interact->endStroke();
}

TEST_F(GeoAttribPaintNodeTest, EveryEndedStrokeIsKeptForOneUndoStep)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    ASSERT_TRUE(bool(pull(paint)));
    GeoAttribPaintInteract* interact = node->getInteract();
    const SceneRaster::ExplicitCamera camera = orthoDownY({ 0., 5., 0. }, 2.);
    std::string before;
    std::string after;
    bool bypassTurnedOff = true;
    EXPECT_FALSE(interact->takeEndedStroke(&before, &after, &bypassTurnedOff));

    ASSERT_TRUE(interact->penDown(camera, 100, 100, 0.5, 0.5, 1., 0., 1., Qt::LeftButton, Qt::NoModifier)) << interact->message();
    interact->endStroke();
    ASSERT_TRUE(interact->takeEndedStroke(&before, &after, &bypassTurnedOff));
    EXPECT_EQ(0u, decoded(before).size());
    EXPECT_EQ(1u, decoded(after).size());
    EXPECT_FALSE(bypassTurnedOff);
    EXPECT_FALSE(interact->takeEndedStroke(&before, &after, &bypassTurnedOff));

    // A pen-down while a stroke is open ends it; both strokes make one change.
    const std::string start = knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue();
    ASSERT_TRUE(interact->penDown(camera, 100, 100, 0.5, 0.5, 1., 0., 1., Qt::LeftButton, Qt::NoModifier)) << interact->message();
    ASSERT_TRUE(interact->penDown(camera, 100, 100, 0.55, 0.5, 1., 0., 1., Qt::LeftButton, Qt::NoModifier)) << interact->message();
    interact->endStroke();
    ASSERT_TRUE(interact->takeEndedStroke(&before, &after, &bypassTurnedOff));
    EXPECT_EQ(start, before);
    EXPECT_EQ(3u, decoded(after).size());
    EXPECT_EQ(after, knob<KnobString>(paint, kGeoAttribPaintParamStrokeGeometry)->getValue());
}

TEST_F(GeoAttribPaintNodeTest, APenUpReportsTurningBypassOff)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    ASSERT_TRUE(bool(pull(paint)));
    setBool(paint, kGeoAttribPaintParamBypassPointCache, true);
    GeoAttribPaintInteract* interact = node->getInteract();
    ASSERT_TRUE(interact->penDown(orthoDownY({ 0., 5., 0. }, 2.), 100, 100, 0.5, 0.5, 1., 0., 1., Qt::LeftButton, Qt::NoModifier))
        << interact->message();
    std::string before;
    std::string after;
    bool bypassTurnedOff = false;
    ASSERT_TRUE(interact->penUp(&before, &after, &bypassTurnedOff));
    EXPECT_TRUE(bypassTurnedOff);
    EXPECT_FALSE(knob<KnobBool>(paint, kGeoAttribPaintParamBypassPointCache)->getValue());
}

TEST_F(GeoAttribPaintNodeTest, PaintOnDisplayedNodeUsesTheInputMeshForAPaintedOutput)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    setString(paint, kGeoAttribPaintParamStrokeGeometry, encodeStrokes({ fillStroke(eGeoPaintModeOver, { 1., 0., 0. }, 0.5) }));
    const GeoDetailConstPtr displayed = pull(paint);
    ASSERT_TRUE(bool(displayed));
    QThreadPool::globalInstance()->waitForDone();
    setBool(paint, kGeoAttribPaintParamPaintOnDisplayedNode, true);
    GeoAttribPaintInteract* interact = node->getInteract();
    // A detail differing from the input only by painted values needs no mesh of its own.
    EXPECT_TRUE(interact->penDown(orthoDownY({ 0., 5., 0. }, 2.), 100, 100, 0.5, 0.5, 1., 0., 1., Qt::LeftButton, Qt::NoModifier, displayed))
        << interact->message();
    interact->endStroke();
}

TEST_F(GeoAttribPaintNodeTest, PaintOnDisplayedNodeRefusesADetailOfAnotherPointCount)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    ASSERT_TRUE(bool(pull(paint)));
    setBool(paint, kGeoAttribPaintParamPaintOnDisplayedNode, true);
    const GeoDetailConstPtr displayed = std::make_shared<const GeoDetail>(makeGrid(2, 2));
    GeoAttribPaintInteract* interact = node->getInteract();
    EXPECT_FALSE(interact->penDown(orthoDownY({ 0., 5., 0. }, 2.), 100, 100, 0.5, 0.5, 1., 0., 1., Qt::LeftButton, Qt::NoModifier, displayed));
    EXPECT_FALSE(interact->isPenDown());
    EXPECT_NE(std::string::npos, interact->message().find("points")) << interact->message();
}

// ---------------------------------------------------------------------------------------------
// Visualization

TEST_F(GeoAttribPaintNodeTest, AnInactiveVisualizationShowsTheOutputItself)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    const GeoDetailConstPtr input = visualizationInput();
    EXPECT_EQ(input.get(), node->getViewerDisplayDetail(input).get());
    EXPECT_EQ(0u, node->getViewerDisplayRevision());
}

TEST_F(GeoAttribPaintNodeTest, AFloatShowsAsGrey)
{
    const GeoDetailConstPtr input = visualizationInput();
    const GeoDetailConstPtr shown = GeoAttribPaint::visualize(input, "mask", false, std::string());
    ASSERT_TRUE(bool(shown));
    for (GeoIndex p = 0; p < 9; ++p) {
        const double m = double(p) / 10.;
        expectTuple(pointTuple(shown, "Cd", p), m, m, m);
    }
}

TEST_F(GeoAttribPaintNodeTest, IntegersShowAsDistinctStableColours)
{
    const GeoDetailConstPtr input = visualizationInput();
    const GeoDetailConstPtr shown = GeoAttribPaint::visualize(input, "id", false, std::string());
    const GeoDetailConstPtr again = GeoAttribPaint::visualize(input, "id", false, std::string());
    ASSERT_TRUE(shown && again);
    const std::array<float, 3> one = pointTuple(shown, "Cd", 0);
    const std::array<float, 3> two = pointTuple(shown, "Cd", 1);
    EXPECT_NE(one, two);
    EXPECT_EQ(one, pointTuple(shown, "Cd", 2));
    EXPECT_EQ(one, pointTuple(again, "Cd", 0));
    EXPECT_EQ(two, pointTuple(again, "Cd", 1));
}

TEST_F(GeoAttribPaintNodeTest, DisplayGroupShowsUnselectedPointsRed)
{
    const GeoDetailConstPtr input = visualizationInput();
    const GeoDetailConstPtr shown = GeoAttribPaint::visualize(input, "mask", true, "0-4");
    ASSERT_TRUE(bool(shown));
    for (GeoIndex p = 0; p < 9; ++p) {
        if (p <= 4) {
            const double m = double(p) / 10.;
            expectTuple(pointTuple(shown, "Cd", p), m, m, m);
        } else {
            expectTuple(pointTuple(shown, "Cd", p), 1., 0., 0.);
        }
    }
}

TEST_F(GeoAttribPaintNodeTest, ActivatingTheVisualizationChangesTheRevision)
{
    const NodePtr paint = paintOverGrid();
    GeoAttribPaint* node = effect(paint);
    ASSERT_TRUE(node != NULL);
    setTable(paint, { { "color", "Cd" }, { "float", "mask" } });
    setChoice(paint, kGeoAttribPaintParamAttribute, "mask");
    const U64 inactive = node->getViewerDisplayRevision();
    node->setVisualizationActive(true);
    const U64 active = node->getViewerDisplayRevision();
    EXPECT_NE(inactive, active);
    const GeoDetailConstPtr input = visualizationInput();
    const GeoDetailConstPtr shown = node->getViewerDisplayDetail(input);
    ASSERT_TRUE(bool(shown));
    EXPECT_NE(input.get(), shown.get());
    expectTuple(pointTuple(shown, "Cd", 3), 0.3, 0.3, 0.3);
    node->setVisualizationActive(false);
    EXPECT_NE(active, node->getViewerDisplayRevision());
}
