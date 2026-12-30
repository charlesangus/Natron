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

#include "Engine/Nodes/Scene/SceneRaster.h"

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QCoreApplication>
#include <QEvent>
#include <QFile>
#include <QPointer>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include "BaseTest.h"
#include "GpuPaintContext.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/GpuContext.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/LogEntry.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Metadata/EffectMetadata.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Metadata/MetadataView.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/LivePaintFeed.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/PaintThroughProjection.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/TexelPages.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDCube.h"
#include "Engine/Nodes/Scene/USDLayerTexturePaint.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDTexturePaint.h"
#include "Engine/Nodes/Scene/USDTexturePaintBaker.h"
#include "Engine/Nodes/Scene/USDTexturePaintCache.h"
#include "Engine/Nodes/Scene/USDTexturePaintInteract.h"
#include "Engine/Nodes/Scene/USDTexturePaintThroughView.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderContext.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoCurveInteract.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPaintInteract.h"
#include "Engine/RotoPoint.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/RotoUndoCommand.h"
#include "Engine/SceneDisplaySource.h"
#include "Engine/TimeLine.h"
#include "Engine/UndoCommand.h"
#include "Engine/ViewIdx.h"

#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_USING

namespace {
template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

USDTexturePaint*
getUSDTexturePaint(const NodePtr& node)
{
    return node ? dynamic_cast<USDTexturePaint*>(node->getEffectInstance().get()) : nullptr;
}

typedef std::vector<std::pair<double, double>> CurveKeys;

CurveKeys
curveKeys(const CurvePtr& curve)
{
    CurveKeys keys;
    const KeyFrameSet keyframes = curve->getKeyFrames_mt_safe();

    for (KeyFrameSet::const_iterator it = keyframes.begin(); it != keyframes.end(); ++it) {
        keys.push_back(std::make_pair(it->getTime(), it->getValue()));
    }

    return keys;
}

// Per stroke script name, the keys of its x then y curves.
std::map<std::string, std::vector<CurveKeys>>
strokeKeys(const RotoLayerPtr& layer)
{
    std::map<std::string, std::vector<CurveKeys>> strokes;

    for (const RotoItemPtr& item : layer->getItems()) {
        RotoStrokeItemPtr stroke = std::dynamic_pointer_cast<RotoStrokeItem>(item);
        if (!stroke) {
            continue;
        }
        std::vector<CurveKeys>& curves = strokes[stroke->getScriptName()];
        for (const CurvePtr& curve : stroke->getXControlPoints()) {
            curves.push_back(curveKeys(curve));
        }
        for (const CurvePtr& curve : stroke->getYControlPoints()) {
            curves.push_back(curveKeys(curve));
        }
    }

    return strokes;
}

// Near rather than equal: stroke samples may be stored as single-precision floats.
void
expectSameStrokes(const std::map<std::string, std::vector<CurveKeys>>& expected,
                  const std::map<std::string, std::vector<CurveKeys>>& actual)
{
    ASSERT_EQ(expected.size(), actual.size());
    for (const auto& stroke : expected) {
        const auto found = actual.find(stroke.first);
        ASSERT_TRUE(found != actual.end()) << stroke.first;
        ASSERT_EQ(stroke.second.size(), found->second.size()) << stroke.first;
        for (std::size_t c = 0; c < stroke.second.size(); ++c) {
            const CurveKeys& expectedKeys = stroke.second[c];
            const CurveKeys& actualKeys = found->second[c];
            ASSERT_EQ(expectedKeys.size(), actualKeys.size()) << stroke.first << " curve " << c;
            for (std::size_t k = 0; k < expectedKeys.size(); ++k) {
                EXPECT_NEAR(expectedKeys[k].first, actualKeys[k].first, 1e-6) << stroke.first << " curve " << c;
                EXPECT_NEAR(expectedKeys[k].second, actualKeys[k].second, 1e-6) << stroke.first << " curve " << c;
            }
        }
    }
}

SceneRaster::ExplicitCamera
paintedCamera()
{
    SceneRaster::ExplicitCamera camera;
    const double cameraToWorld[16] = {
        0.8,
        0.,
        -0.6,
        0.,
        0.,
        1.,
        0.,
        0.,
        0.6,
        0.,
        0.8,
        0.,
        3.5,
        1.25,
        4.75,
        1.,
    };

    for (int i = 0; i < 16; ++i) {
        camera.cameraToWorld[i] = cameraToWorld[i];
    }
    camera.viewHeight = 0.75;
    camera.aspect = 1.5;
    camera.orthographic = true;
    camera.nearClip = 0.25;
    camera.farClip = 500.;

    return camera;
}

// Two quads filling the height of viewCamera(): red on x in [-2, 0], blue on x in [0, 2].
const char* const kTwoQuads = R"usda(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Red" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2, -2, 0), (0, -2, 0), (0, 2, 0), (-2, 2, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Red>
    }

    def Mesh "Blue" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(0, -2, 0), (2, -2, 0), (2, 2, 0), (0, 2, 0)]
        texCoord2f[] primvars:st = [(1, 0), (2, 0), (2, 1), (1, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Blue>
    }

    def Scope "Looks"
    {
        def Material "Red"
        {
            token outputs:surface.connect = </World/Looks/Red/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (1, 0, 0)
                token outputs:surface
            }
        }

        def Material "Blue"
        {
            token outputs:surface.connect = </World/Looks/Blue/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 1)
                token outputs:surface
            }
        }
    }
}
)usda";

// Orthographic, at z = 5 looking down -Z, 4 units high and 6 wide: the quads fill the middle
// two thirds of the view, red at u = 1/3 and blue at u = 2/3 on the centre line.
SceneRaster::ExplicitCamera
viewCamera()
{
    SceneRaster::ExplicitCamera camera;

    camera.cameraToWorld[14] = 5.;
    camera.viewHeight = 4.;
    camera.aspect = 1.5;
    camera.orthographic = true;
    camera.nearClip = 0.1;
    camera.farClip = 100.;

    return camera;
}

const double kRedU = 1. / 3.;
const double kBlueU = 2. / 3.;

struct BufferPixel {
    float rgba[4];
    bool touched;
};

// The buffer pixel under normalized view coordinates (u, v).
BufferPixel
pixelAt(const USDTexturePaint::SessionBuffer& buffer,
        double u,
        double v)
{
    const int x = std::min(buffer.width - 1, std::max(0, (int)(u * buffer.width)));
    const int y = std::min(buffer.height - 1, std::max(0, (int)(v * buffer.height)));
    const std::size_t i = (std::size_t)y * (std::size_t)buffer.width + (std::size_t)x;
    BufferPixel pixel;

    for (int c = 0; c < 4; ++c) {
        pixel.rgba[c] = buffer.rgba[i * 4 + (std::size_t)c];
    }
    pixel.touched = buffer.touched[i] != 0;

    return pixel;
}

void
expectColor(const BufferPixel& pixel,
            float r,
            float g,
            float b,
            float a,
            const char* what)
{
    EXPECT_NEAR(r, pixel.rgba[0], 1e-3) << what;
    EXPECT_NEAR(g, pixel.rgba[1], 1e-3) << what;
    EXPECT_NEAR(b, pixel.rgba[2], 1e-3) << what;
    EXPECT_NEAR(a, pixel.rgba[3], 1e-3) << what;
}
} // anonymous namespace

class USDTexturePaintTest
    : public BaseTest {
protected:
    // Direct strokes are laid on the GPU where a device exists, on the CPU where none does.
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        _gpu.reset(new GpuPaintContext());
    }

    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        _gpu.reset();
        BaseTest::TearDown();
    }

    bool gpuActive() const
    {
        return _gpu && _gpu->active();
    }

    // A USDTexturePaint starts in the Buffer model, which these tests assume unless they set Direct.
    NodePtr createNode(const QString& pluginID,
                       int majorVersion = -1,
                       int minorVersion = -1)
    {
        NodePtr node = BaseTest::createNode(pluginID, majorVersion, minorVersion);
        if (node && (pluginID == QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT))) {
            KnobChoicePtr model = getKnob<KnobChoice>(node, kUSDTexturePaintParamPaintModel);
            if (model) {
                model->setValueFromID("buffer", 0);
            }
        }

        return node;
    }

    /**
     * A USDTexturePaint over a USDRead of kTwoQuads, written into dir, with one session through
     * viewCamera(). Null after a gtest failure.
     **/
    NodePtr createPaintedQuads(const QTemporaryDir& dir,
                               RotoLayerPtr* session)
    {
        return createPaintedScene(dir, kTwoQuads, session);
    }

    // As createPaintedQuads(), over the scene usda.
    NodePtr createPaintedScene(const QTemporaryDir& dir,
                               const char* usda,
                               RotoLayerPtr* session)
    {
        const QString path = dir.path() + QString::fromUtf8("/quads.usda");
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || (file.write(usda) < 0)) {
            ADD_FAILURE() << "could not write " << path.toStdString();

            return NodePtr();
        }
        file.close();

        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
        KnobFilePtr fileKnob = reader ? getKnob<KnobFile>(reader, kUSDReadParamFile) : KnobFilePtr();
        if (!fileKnob || !getUSDTexturePaint(paint)) {
            ADD_FAILURE() << "USDRead or USDTexturePaint is not registered";

            return NodePtr();
        }
        fileKnob->setValue(path.toStdString());
        connectNodes(reader, paint, 0, true);
        *session = getUSDTexturePaint(paint)->addSession(viewCamera());
        if (!*session) {
            ADD_FAILURE() << "no session";

            return NodePtr();
        }

        return paint;
    }

    /**
     * A stroke of type in session, across normalized view point (u, v), large enough to cover
     * the pixel there, shown at every frame.
     **/
    RotoStrokeItemPtr addBrushStroke(const NodePtr& paint,
                                     const RotoLayerPtr& session,
                                     RotoStrokeType type,
                                     const std::string& name,
                                     double u,
                                     double v)
    {
        RotoContextPtr context = paint->getRotoContext();
        RotoStrokeItemPtr stroke(new RotoStrokeItem(type, context, name, RotoLayerPtr()));

        stroke->createNodes();
        context->addItem(session, 0, stroke, RotoItem::eSelectionReasonOther);
        KnobChoicePtr lifeTime = std::dynamic_pointer_cast<KnobChoice>(stroke->getKnobByName("lifeTime"));
        if (lifeTime) {
            lifeTime->setValue(0);
        }
        stroke->getBrushSizeKnob()->setValue(400.);
        stroke->getBrushHardnessKnob()->setValue(1.);

        double x = 0.;
        double y = 0.;
        USDTexturePaintView::viewToPaintSpace(viewCamera().aspect, u, v, &x, &y);
        stroke->appendPoint(true, RotoPoint(x - 20., y, 1., 1.));
        stroke->appendPoint(false, RotoPoint(x, y, 1., 2.));
        stroke->appendPoint(false, RotoPoint(x + 20., y, 1., 3.));
        stroke->setStrokeFinished();
        context->refreshRotoPaintTree();

        return stroke;
    }

    static void setColor(const RotoStrokeItemPtr& stroke,
                         double r,
                         double g,
                         double b)
    {
        KnobColorPtr color = stroke->getColorKnob();
        color->setValue(r, ViewSpec::all(), 0);
        color->setValue(g, ViewSpec::all(), 1);
        color->setValue(b, ViewSpec::all(), 2);
    }

    static bool render(const NodePtr& paint,
                       const RotoLayerPtr& session,
                       const ImageLayerDesc& plane,
                       USDTexturePaint::SessionBuffer* buffer)
    {
        std::string error;
        const bool ok = getUSDTexturePaint(paint)->renderSessionBuffer(session, plane, 1., ViewIdx(0), buffer, &error);

        EXPECT_TRUE(ok) << error;
        EXPECT_EQ((std::size_t)buffer->width * (std::size_t)buffer->height * 4, buffer->rgba.size());
        EXPECT_EQ((std::size_t)buffer->width * (std::size_t)buffer->height, buffer->touched.size());

        return ok && !buffer->rgba.empty();
    }

    RotoStrokeItemPtr addStroke(const RotoContextPtr& context,
                                const RotoLayerPtr& layer,
                                const std::string& name,
                                double offset)
    {
        RotoStrokeItemPtr stroke(new RotoStrokeItem(eRotoStrokeTypeSolid, context, name, RotoLayerPtr()));

        stroke->createNodes();
        context->addItem(layer, 0, stroke, RotoItem::eSelectionReasonOther);
        stroke->appendPoint(true, RotoPoint(0.1 + offset, 0.1, 1., 1.));
        stroke->appendPoint(false, RotoPoint(0.4 + offset, 0.6, 0.5, 2.));
        stroke->appendPoint(false, RotoPoint(0.7 + offset, 0.15, 0.75, 3.));
        stroke->setStrokeFinished();

        return stroke;
    }

private:
    std::unique_ptr<GpuPaintContext> _gpu;
};

class USDTexturePaintPart1 : public USDTexturePaintTest { };
class USDTexturePaintPart2 : public USDTexturePaintTest { };
class USDTexturePaintPart3 : public USDTexturePaintTest { };
class USDTexturePaintPart4 : public USDTexturePaintTest { };

TEST_F(USDTexturePaintPart1, SessionsStrokesAndKnobsSurviveSaveAndLoad)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(node));
    USDTexturePaint* effect = getUSDTexturePaint(node);
    ASSERT_TRUE(effect);
    RotoContextPtr context = node->getRotoContext();
    ASSERT_TRUE(bool(context));
    const std::string name = node->getScriptName();

    getKnob<KnobString>(node, kUSDTexturePaintParamPrimPattern)->setValue(std::string("/World/Geo//*"));
    getKnob<KnobString>(node, kUSDTexturePaintParamUVPrimvar)->setValue(std::string("uv"));
    getKnob<KnobChoice>(node, kUSDTexturePaintParamTileResolution)->setValueFromID("8K", 0);
    getKnob<KnobChoice>(node, kUSDTexturePaintParamBufferResolution)->setValueFromID("4K", 0);
    getKnob<KnobChoice>(node, kUSDTexturePaintParamTextureMode)->setValueFromID("animated", 0);
    getKnob<KnobOutputFile>(node, kUSDTexturePaintParamBakeInputsPath)->setValue(std::string("[Project]/in.<UDIM>.exr"));
    getKnob<KnobOutputFile>(node, kUSDTexturePaintParamBakeOutputPath)->setValue(std::string("[Project]/out.<UDIM>.exr"));
    getKnob<KnobInt>(node, kUSDTexturePaintParamOutputTile)->setValue(1012);
    getKnob<KnobChoice>(node, kUSDTexturePaintParamFootprint)->setValueFromID("view", 0);
    getKnob<KnobChoice>(node, kUSDTexturePaintParamPaintModel)->setValueFromID("direct", 0);

    const SceneRaster::ExplicitCamera camera = paintedCamera();
    RotoLayerPtr painted = effect->addSession(camera);
    ASSERT_TRUE(bool(painted));
    EXPECT_EQ(USDTexturePaint::eFootprintView, USDTexturePaint::getSessionFootprint(painted));
    EXPECT_EQ(USDTexturePaint::ePaintModelDirect, USDTexturePaint::getSessionPaintModel(painted));
    getKnob<KnobChoice>(node, kUSDTexturePaintParamFootprint)->setValueFromID("surface", 0);
    getKnob<KnobChoice>(node, kUSDTexturePaintParamPaintModel)->setValueFromID("buffer", 0);
    USDTexturePaint::setSessionFrozen(painted, true);
    addStroke(context, painted, "firstStroke", 0.);
    addStroke(context, painted, "secondStroke", 0.05);
    const std::string paintedName = painted->getScriptName();
    const std::map<std::string, std::vector<CurveKeys>> expectedStrokes = strokeKeys(painted);
    ASSERT_EQ(2u, expectedStrokes.size());

    RotoLayerPtr unfrozen = effect->addSession(SceneRaster::ExplicitCamera());
    ASSERT_TRUE(bool(unfrozen));
    const std::string unfrozenName = unfrozen->getScriptName();
    ASSERT_EQ(2u, effect->getSessions().size());

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("texture-paint.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    painted.reset();
    unfrozen.reset();
    context.reset();
    effect = nullptr;
    node.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    USDTexturePaint* loadedEffect = getUSDTexturePaint(loaded);
    ASSERT_TRUE(loadedEffect);

    EXPECT_EQ(std::string("/World/Geo//*"), getKnob<KnobString>(loaded, kUSDTexturePaintParamPrimPattern)->getValue());
    EXPECT_EQ(std::string("uv"), getKnob<KnobString>(loaded, kUSDTexturePaintParamUVPrimvar)->getValue());
    EXPECT_EQ(8192, loadedEffect->getTileResolution());
    EXPECT_EQ(4096, loadedEffect->getBufferResolution());
    EXPECT_EQ(USDTexturePaint::eTextureModeAnimated, loadedEffect->getTextureMode());
    EXPECT_EQ(std::string("[Project]/in.<UDIM>.exr"), getKnob<KnobOutputFile>(loaded, kUSDTexturePaintParamBakeInputsPath)->getValue());
    EXPECT_EQ(std::string("[Project]/out.<UDIM>.exr"), getKnob<KnobOutputFile>(loaded, kUSDTexturePaintParamBakeOutputPath)->getValue());
    EXPECT_EQ(1012, getKnob<KnobInt>(loaded, kUSDTexturePaintParamOutputTile)->getValue());
    EXPECT_EQ(USDTexturePaint::eFootprintSurface, loadedEffect->getFootprint());
    EXPECT_EQ(USDTexturePaint::ePaintModelBuffer, loadedEffect->getPaintModel());

    const std::list<RotoLayerPtr> sessions = loadedEffect->getSessions();
    ASSERT_EQ(2u, sessions.size());
    RotoLayerPtr loadedPainted;
    RotoLayerPtr loadedUnfrozen;
    for (const RotoLayerPtr& session : sessions) {
        if (session->getScriptName() == paintedName) {
            loadedPainted = session;
        } else if (session->getScriptName() == unfrozenName) {
            loadedUnfrozen = session;
        }
    }
    ASSERT_TRUE(bool(loadedPainted));
    ASSERT_TRUE(bool(loadedUnfrozen));

    SceneRaster::ExplicitCamera loadedCamera;
    ASSERT_TRUE(USDTexturePaint::getSessionCamera(loadedPainted, &loadedCamera));
    for (int i = 0; i < 16; ++i) {
        EXPECT_DOUBLE_EQ(camera.cameraToWorld[i], loadedCamera.cameraToWorld[i]) << "element " << i;
    }
    EXPECT_DOUBLE_EQ(camera.viewHeight, loadedCamera.viewHeight);
    EXPECT_DOUBLE_EQ(camera.aspect, loadedCamera.aspect);
    EXPECT_EQ(camera.orthographic, loadedCamera.orthographic);
    EXPECT_DOUBLE_EQ(camera.nearClip, loadedCamera.nearClip);
    EXPECT_DOUBLE_EQ(camera.farClip, loadedCamera.farClip);
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(loadedPainted));
    EXPECT_EQ(USDTexturePaint::eFootprintView, USDTexturePaint::getSessionFootprint(loadedPainted));
    EXPECT_EQ(USDTexturePaint::ePaintModelDirect, USDTexturePaint::getSessionPaintModel(loadedPainted));
    EXPECT_EQ(USDTexturePaint::ePaintModelBuffer, USDTexturePaint::getSessionPaintModel(loadedUnfrozen));
    expectSameStrokes(expectedStrokes, strokeKeys(loadedPainted));

    const SceneRaster::ExplicitCamera defaults;
    SceneRaster::ExplicitCamera loadedDefaults;
    ASSERT_TRUE(USDTexturePaint::getSessionCamera(loadedUnfrozen, &loadedDefaults));
    for (int i = 0; i < 16; ++i) {
        EXPECT_DOUBLE_EQ(defaults.cameraToWorld[i], loadedDefaults.cameraToWorld[i]) << "element " << i;
    }
    EXPECT_EQ(defaults.orthographic, loadedDefaults.orthographic);
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(loadedUnfrozen));
    EXPECT_EQ(USDTexturePaint::eFootprintSurface, USDTexturePaint::getSessionFootprint(loadedUnfrozen));
    EXPECT_TRUE(strokeKeys(loadedUnfrozen).empty());

    SceneRaster::ExplicitCamera unused;
    RotoLayerPtr baseLayer = loadedPainted->getParentLayer();
    ASSERT_TRUE(bool(baseLayer));
    EXPECT_FALSE(USDTexturePaint::getSessionCamera(baseLayer, &unused));
} // TEST_F(USDTexturePaintPart1, SessionsStrokesAndKnobsSurviveSaveAndLoad)

TEST_F(USDTexturePaintPart2, ViewShowsTheMeshesThroughTheSessionCamera)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));

    USDTexturePaint::SessionBuffer buffer;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &buffer));
    expectColor(pixelAt(buffer, kRedU, 0.5), 1.f, 0.f, 0.f, 1.f, "red quad");
    expectColor(pixelAt(buffer, kBlueU, 0.5), 0.f, 0.f, 1.f, 1.f, "blue quad");
    expectColor(pixelAt(buffer, 0.05, 0.5), 0.f, 0.f, 0.f, 0.f, "no mesh");
    for (std::uint8_t touched : buffer.touched) {
        ASSERT_EQ(0, touched);
    }
}

TEST_F(USDTexturePaintPart3, SolidStrokeFillsTheBufferAndEraserRemovesIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));

    RotoStrokeItemPtr solid = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5);
    setColor(solid, 0., 1., 0.);
    USDTexturePaint::SessionBuffer painted;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &painted));
    const BufferPixel stroked = pixelAt(painted, kRedU, 0.5);
    expectColor(stroked, 0.f, 1.f, 0.f, 1.f, "under the stroke");
    EXPECT_TRUE(stroked.touched);
    const BufferPixel away = pixelAt(painted, kBlueU, 0.5);
    expectColor(away, 0.f, 0.f, 1.f, 1.f, "away from the stroke");
    EXPECT_FALSE(away.touched);

    addBrushStroke(paint, session, eRotoStrokeTypeEraser, "eraser", kRedU, 0.5);
    USDTexturePaint::SessionBuffer erased;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &erased));
    expectColor(pixelAt(erased, kRedU, 0.5), 1.f, 0.f, 0.f, 1.f, "erased back to the view");
    EXPECT_FALSE(pixelAt(erased, kBlueU, 0.5).touched);
}

TEST_F(USDTexturePaintPart4, CloneCopiesTheViewByItsOffset)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));

    RotoStrokeItemPtr clone = addBrushStroke(paint, session, eRotoStrokeTypeClone, "clone", kRedU, 0.5);
    double redX = 0., blueX = 0., y = 0.;
    USDTexturePaintView::viewToPaintSpace(viewCamera().aspect, kRedU, 0.5, &redX, &y);
    USDTexturePaintView::viewToPaintSpace(viewCamera().aspect, kBlueU, 0.5, &blueX, &y);
    // A clone stroke at p shows its source at p - translate.
    KnobDoublePtr translate = clone->getBrushCloneTranslateKnob();
    translate->setValue(redX - blueX, ViewSpec::all(), 0);
    translate->setValue(0., ViewSpec::all(), 1);

    USDTexturePaint::SessionBuffer buffer;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &buffer));
    const BufferPixel cloned = pixelAt(buffer, kRedU, 0.5);
    expectColor(cloned, 0.f, 0.f, 1.f, 1.f, "blue cloned onto red");
    EXPECT_TRUE(cloned.touched);
    expectColor(pixelAt(buffer, kBlueU, 0.5), 0.f, 0.f, 1.f, 1.f, "the source itself");
}

TEST_F(USDTexturePaintPart1, StrokeOnColorLeavesAnotherPlaneUntouched)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));

    RotoStrokeItemPtr solid = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5);
    setColor(solid, 0., 1., 0.);

    USDTexturePaint::SessionBuffer color;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &color));
    EXPECT_TRUE(pixelAt(color, kRedU, 0.5).touched);

    const std::vector<std::string> channels = { "R", "G", "B" };
    const ImageLayerDesc diffuse("diffuse", channels);
    USDTexturePaint::SessionBuffer other;
    ASSERT_TRUE(render(paint, session, diffuse, &other));
    EXPECT_EQ(color.width, other.width);
    EXPECT_EQ(color.height, other.height);
    for (std::uint8_t touched : other.touched) {
        ASSERT_EQ(0, touched);
    }
    expectColor(pixelAt(other, kRedU, 0.5), 0.f, 0.f, 0.f, 0.f, "nothing painted on diffuse");
}

TEST_F(USDTexturePaintPart2, BufferSizeFollowsBufferResolutionNotTheViewer)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5);

    // 2K by default: 2048 on the longer side, 2048 / 1.5 rounded up on the other.
    USDTexturePaint::SessionBuffer defaultSize;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &defaultSize));
    EXPECT_EQ(2048, defaultSize.width);
    EXPECT_EQ(1366, defaultSize.height);

    ProjectPtr project = getApp()->getProject();
    project->setOrAddProjectFormat(Format(0, 0, 640, 360, "small", 1.));
    USDTexturePaint::SessionBuffer small;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &small));
    EXPECT_EQ(defaultSize.width, small.width);
    EXPECT_EQ(defaultSize.height, small.height);
    EXPECT_EQ(pixelAt(defaultSize, kRedU, 0.5).touched, pixelAt(small, kRedU, 0.5).touched);

    project->setOrAddProjectFormat(Format(0, 0, 3840, 2160, "large", 1.));
    USDTexturePaint::SessionBuffer large;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &large));
    EXPECT_EQ(defaultSize.width, large.width);
    EXPECT_EQ(defaultSize.height, large.height);

    getKnob<KnobChoice>(paint, kUSDTexturePaintParamBufferResolution)->setValueFromID("1K", 0);
    int width = 0;
    int height = 0;
    effect->getSessionBufferSize(session, &width, &height);
    EXPECT_EQ(1024, width);
    EXPECT_EQ(683, height);
    USDTexturePaint::SessionBuffer oneK;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &oneK));
    EXPECT_EQ(1024, oneK.width);
    EXPECT_EQ(683, oneK.height);
    EXPECT_TRUE(pixelAt(oneK, kRedU, 0.5).touched);
}

namespace {
// A red quad on tile 1001 with the left half of it hidden behind an occluder, which has no UVs and
// so is not painted, and beside it a blue quad on tile 1002 facing away from viewCamera().
const char* const kOccludedAndBackFacing = R"usda(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Red" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2, -2, 0), (0, -2, 0), (0, 2, 0), (-2, 2, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Red>
    }

    def Mesh "Occluder"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2.5, -2.5, 1), (-1, -2.5, 1), (-1, 2.5, 1), (-2.5, 2.5, 1)]
    }

    def Mesh "Back" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 3, 2, 1]
        point3f[] points = [(0, -2, 0), (2, -2, 0), (2, 2, 0), (0, 2, 0)]
        texCoord2f[] primvars:st = [(1, 0), (2, 0), (2, 1), (1, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Blue>
    }

    def Scope "Looks"
    {
        def Material "Red"
        {
            token outputs:surface.connect = </World/Looks/Red/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (1, 0, 0)
                token outputs:surface
            }
        }

        def Material "Blue"
        {
            token outputs:surface.connect = </World/Looks/Blue/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 1)
                token outputs:surface
            }
        }
    }
}
)usda";

// Two quads side by side in space whose UV layouts both cover the whole of tile 1001.
const char* const kOverlappingQuads = R"usda(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Left"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2, -2, 0), (0, -2, 0), (0, 2, 0), (-2, 2, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
    }

    def Mesh "Right"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(0, -2, 0), (2, -2, 0), (2, 2, 0), (0, 2, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
    }
}
)usda";

const int kSmallTile = 1024;

// Keeps the tiles and buffers small so that baking stays quick.
void
useSmallTiles(const NodePtr& paint)
{
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamTileResolution)->setValueFromID("1K", 0);
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamBufferResolution)->setValueFromID("1K", 0);
}

ImagePtr
renderTile(const NodePtr& paint,
           const ImageLayerDesc& plane = ImageLayerDesc::getRGBAComponents())
{
    RectI rendered;

    return renderNodeImage(paint, 1., ViewIdx(0), 0, RectI(0, 0, kSmallTile, kSmallTile), plane, &rendered);
}

// The texel of tile under texture coordinates (s, t) within the tile.
BufferPixel
texelAt(const ImagePtr& tile,
        double s,
        double t)
{
    BufferPixel pixel = { { 0.f, 0.f, 0.f, 0.f }, false };
    const int x = std::min(kSmallTile - 1, std::max(0, (int)(s * kSmallTile)));
    const int y = std::min(kSmallTile - 1, std::max(0, (int)(t * kSmallTile)));

    if (!tile || !tile->getBounds().contains(x, y)) {
        ADD_FAILURE() << "no texel at " << x << ", " << y;

        return pixel;
    }
    Image::ReadAccess access(tile.get());
    const float* in = reinterpret_cast<const float*>(access.pixelAt(x, y));
    const int nComps = (int)tile->getComponentsCount();
    for (int c = 0; (c < nComps) && (c < 4) && in; ++c) {
        pixel.rgba[c] = in[c];
    }

    return pixel;
}

// A solid stroke along v from normalized view point u0 to u1, wide enough to cover a band of texels.
RotoStrokeItemPtr
addSpanStroke(const NodePtr& paint,
              const RotoLayerPtr& session,
              const std::string& name,
              double u0,
              double u1,
              double v)
{
    RotoContextPtr context = paint->getRotoContext();
    RotoStrokeItemPtr stroke(new RotoStrokeItem(eRotoStrokeTypeSolid, context, name, RotoLayerPtr()));

    stroke->createNodes();
    context->addItem(session, 0, stroke, RotoItem::eSelectionReasonOther);
    KnobChoicePtr lifeTime = std::dynamic_pointer_cast<KnobChoice>(stroke->getKnobByName("lifeTime"));
    if (lifeTime) {
        lifeTime->setValue(0);
    }
    stroke->getBrushSizeKnob()->setValue(400.);
    stroke->getBrushHardnessKnob()->setValue(1.);
    const int steps = 40;
    for (int i = 0; i <= steps; ++i) {
        double x = 0.;
        double y = 0.;
        USDTexturePaintView::viewToPaintSpace(viewCamera().aspect, u0 + (u1 - u0) * i / steps, v, &x, &y);
        stroke->appendPoint(i == 0, RotoPoint(x, y, 1., 1. + i));
    }
    stroke->setStrokeFinished();
    context->refreshRotoPaintTree();

    return stroke;
}
} // anonymous namespace

TEST_F(USDTexturePaintPart3, TileTakesPaintOnlyWhereTheSessionCameraSeesTheMesh)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, kOccludedAndBackFacing, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);

    // Across both quads, through the middle of the view.
    RotoStrokeItemPtr stroke = addSpanStroke(paint, session, "across", 0.17, 0.83, 0.5);
    {
        KnobColorPtr color = stroke->getColorKnob();
        color->setValue(0., ViewSpec::all(), 0);
        color->setValue(1., ViewSpec::all(), 1);
        color->setValue(0., ViewSpec::all(), 2);
    }

    ImagePtr red = renderTile(paint);
    ASSERT_TRUE(bool(red));
    // The red quad's s runs with x, so the occluder over x in [-2, -1] hides s below 0.5.
    expectColor(texelAt(red, 0.75, 0.5), 0.f, 1.f, 0.f, 1.f, "visible half under the stroke");
    expectColor(texelAt(red, 0.25, 0.5), 1.f, 0.f, 0.f, 1.f, "occluded half under the stroke");
    expectColor(texelAt(red, 0.75, 0.9), 1.f, 0.f, 0.f, 1.f, "visible half away from the stroke");

    getKnob<KnobInt>(paint, kUSDTexturePaintParamOutputTile)->setValue(1002);
    ImagePtr back = renderTile(paint);
    ASSERT_TRUE(bool(back));
    for (double s : { 0.25, 0.5, 0.75 }) {
        expectColor(texelAt(back, s, 0.5), 0.f, 0.f, 1.f, 1.f, "back face under the stroke");
    }
}

namespace {
// A red quad filling the height of viewCamera(), its st an island in the middle of tile 1001.
const char* const kInsetIsland = R"usda(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Island" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2, -2, 0), (2, -2, 0), (2, 2, 0), (-2, 2, 0)]
        texCoord2f[] primvars:st = [(0.25, 0.25), (0.75, 0.25), (0.75, 0.75), (0.25, 0.75)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Red>
    }

    def Scope "Looks"
    {
        def Material "Red"
        {
            token outputs:surface.connect = </World/Looks/Red/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (1, 0, 0)
                token outputs:surface
            }
        }
    }
}
)usda";

// The texel of tile at (x, y).
BufferPixel
texelAtIndex(const ImagePtr& tile,
             int x,
             int y)
{
    return texelAt(tile, (x + 0.5) / kSmallTile, (y + 0.5) / kSmallTile);
}
} // anonymous namespace

TEST_F(USDTexturePaintPart4, BufferStrokeGrowsTheSeamGutterAndNoFurther)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, kInsetIsland, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);

    ImagePtr before = renderTile(paint);
    ASSERT_TRUE(bool(before));

    // Over the island's right edge, s = 0.75, at the middle of the view, and on past the mesh.
    RotoStrokeItemPtr stroke = addSpanStroke(paint, session, "edge", 0.7, 0.95, 0.5);
    setColor(stroke, 0., 1., 0.);
    ImagePtr after = renderTile(paint);
    ASSERT_TRUE(bool(after));

    // Texel 767 is the island's last column; its centre is the last below s = 0.75.
    const int edge = 767;
    const int row = kSmallTile / 2;
    expectColor(texelAtIndex(after, edge, row), 0.f, 1.f, 0.f, 1.f, "the island's edge texel");
    for (int g = 1; g <= TexelPages::kSeamGutter; ++g) {
        expectColor(texelAtIndex(after, edge + g, row), 0.f, 1.f, 0.f, 1.f, "gutter texel");
    }
    for (int x = edge + TexelPages::kSeamGutter + 1; x <= edge + TexelPages::kSeamGutter + 4; ++x) {
        const BufferPixel was = texelAtIndex(before, x, row);
        expectColor(texelAtIndex(after, x, row), was.rgba[0], was.rgba[1], was.rgba[2], was.rgba[3], "texel past the gutter");
    }
}

namespace {
// The texels of tile reading as pure red outside the texel box [x0, x1] x [y0, y1], and inside it.
void
countRedTexels(const ImagePtr& tile,
               int x0,
               int x1,
               int y0,
               int y1,
               int* outside,
               int* inside)
{
    *outside = 0;
    *inside = 0;
    if (!tile) {
        ADD_FAILURE() << "no tile";

        return;
    }
    const RectI bounds = tile->getBounds();
    const int nComps = (int)tile->getComponentsCount();
    ASSERT_GE(nComps, 4);
    Image::ReadAccess access(tile.get());
    for (int y = bounds.y1; y < bounds.y2; ++y) {
        for (int x = bounds.x1; x < bounds.x2; ++x) {
            const float* in = reinterpret_cast<const float*>(access.pixelAt(x, y));
            if (!in || !((in[0] > 0.9f) && (in[1] < 0.1f) && (in[2] < 0.1f) && (in[3] > 0.9f))) {
                continue;
            }
            const bool within = (x >= x0) && (x <= x1) && (y >= y0) && (y <= y1);
            ++(within ? *inside : *outside);
        }
    }
}
} // anonymous namespace

TEST_F(USDTexturePaintPart1, BufferStrokeOnTheSeamCubeStaysInTheFrontIslandOfItsTile)
{
    QFile fixture(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/texture-paint-seam-cube.usda"));
    ASSERT_TRUE(fixture.open(QIODevice::ReadOnly));
    const QByteArray usda = fixture.readAll();
    ASSERT_FALSE(usda.isEmpty());
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, usda.constData(), &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    ASSERT_EQ(USDTexturePaint::ePaintModelBuffer, USDTexturePaint::getSessionPaintModel(session));

    ImagePtr before = renderTile(paint);
    ASSERT_TRUE(bool(before));

    // viewCamera() looks straight at the front face, x and y in [-1, 1] at u in [1/3, 2/3] and v in
    // [0.25, 0.75]; its st is [0.25, 0.45]^2, s with x and t with y. The stroke runs along y = 0
    // from inside the face over its right edge, a seam with the right face's island, and past the cube.
    RotoStrokeItemPtr stroke = addSpanStroke(paint, session, "front", 0.45, 0.75, 0.5);
    setColor(stroke, 1., 0., 0.);
    ImagePtr front = renderTile(paint);
    ASSERT_TRUE(bool(front));

    const int first = 256;
    const int last = 460;
    const int g = TexelPages::kSeamGutter;
    int outside = 0;
    int inside = 0;
    countRedTexels(front, first - g, last + g, first - g, last + g, &outside, &inside);
    EXPECT_GT(inside, 1000) << "the stroke's texels in the front face's island";
    EXPECT_EQ(0, outside) << "red texels outside the front face's island and its gutter";

    const int row = (int)(0.35 * kSmallTile);
    expectColor(texelAtIndex(front, last, row), 1.f, 0.f, 0.f, 1.f, "the front face's edge texel at the seam");
    for (int x = last + 1; x <= last + g; ++x) {
        expectColor(texelAtIndex(front, x, row), 1.f, 0.f, 0.f, 1.f, "seam gutter texel");
    }
    for (int x = last + g + 1; x <= last + g + 4; ++x) {
        const BufferPixel was = texelAtIndex(before, x, row);
        expectColor(texelAtIndex(front, x, row), was.rgba[0], was.rgba[1], was.rgba[2], was.rgba[3], "texel past the gutter");
    }

    getKnob<KnobInt>(paint, kUSDTexturePaintParamOutputTile)->setValue(1002);
    ImagePtr top = renderTile(paint);
    ASSERT_TRUE(bool(top));
    countRedTexels(top, 0, kSmallTile - 1, 0, kSmallTile - 1, &outside, &inside);
    EXPECT_EQ(0, inside + outside) << "red texels in tile 1002, which holds only the top face";
}

TEST_F(USDTexturePaintPart2, PlanePurposesReachMetadataDownstream)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5);

    NodePtr viewer = createNode(QString::fromUtf8(PLUGINID_NATRON_METADATAVIEW));
    ASSERT_TRUE(bool(viewer));
    connectNodes(paint, viewer, 0, true);
    NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(viewer->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    const ImageMetadata metadata = effect->getOutputMetadata(1., ViewIdx(0));
    const std::optional<std::string> purpose = metadata.getString(kUSDTexturePaintMetadataPurposePrefix "rgba");
    ASSERT_TRUE(purpose.has_value());
    EXPECT_EQ(std::string(kUSDTexturePaintPurposeDiffuseColor), *purpose);
}

TEST_F(USDTexturePaintPart3, DeclaresItsOutputAsTheBindingOfItsSceneInput)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    getKnob<KnobString>(paint, kUSDTexturePaintParamPrimPattern)->setValue(std::string("/World/Red"));
    getKnob<KnobString>(paint, kUSDTexturePaintParamUVPrimvar)->setValue(std::string("uv"));

    SceneDisplaySource source;
    source.sceneInput = 5;
    source.camera = [](const ScenePayload&, const SceneLoadSetPtr&) { return std::string("/World/Cam"); };
    ASSERT_TRUE(paint->getEffectInstance()->getSceneDisplaySource(1., ViewIdx(0), &source));
    EXPECT_EQ(0, source.sceneInput);
    EXPECT_FALSE(bool(source.camera));
    ASSERT_TRUE(source.bindOutput.has_value());
    EXPECT_EQ(std::string("/World/Red"), source.bindOutput->primPattern);
    EXPECT_EQ(std::string("uv"), source.bindOutput->uvPrimvar);
    ASSERT_EQ(1u, source.bindOutput->textures.size());
    EXPECT_EQ(std::string("rgba"), source.bindOutput->textures[0].imageLayer);
    EXPECT_EQ(std::string(kUSDTexturePaintPurposeDiffuseColor), source.bindOutput->textures[0].surfaceInput);
}

TEST_F(USDTexturePaintPart4, OverlappingUvLayoutsWarnNamingBothMeshes)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, kOverlappingQuads, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);

    ASSERT_TRUE(bool(renderTile(paint)));
    QString message;
    int type = -1;
    paint->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/Left"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/Right"))) << message.toStdString();
}

TEST_F(USDTexturePaintPart1, LoadedProjectRendersItsTileWithoutANewSession)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    RotoStrokeItemPtr solid = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5);
    setColor(solid, 0., 1., 0.);
    const std::string name = paint->getScriptName();

    ProjectPtr project = getApp()->getProject();
    const QString dirPath = dir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("texture-paint-tile.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    solid.reset();
    session.reset();
    paint.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    // The stroke at view u = 1/3 lies at x = -1 on the red quad, which is s = 0.5 on tile 1001.
    ImagePtr tile = renderTile(loaded);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "under the stroke");
    expectColor(texelAt(tile, 0.1, 0.5), 1.f, 0.f, 0.f, 1.f, "away from the stroke");
}

namespace {
// Tile of paint rendered under a udim.tile render context, whatever Output Tile says.
ImagePtr
renderUdimTile(const NodePtr& paint,
               int tile)
{
    const RenderContextPtr context = RenderContext::Builder().set(RenderContextName::udimTile(), RenderContextValue(std::int64_t(tile))).build();
    ImagePtr image;
    RectI rendered;

    EXPECT_TRUE(renderNodeImageOverWindow(paint, 1., ViewIdx(0), ImageLayerDesc::getRGBAComponents(), RectI(0, 0, kSmallTile, kSmallTile), &image, &rendered, context));

    return image;
}
} // anonymous namespace

TEST_F(USDTexturePaintPart2, EveryCoveredTileIsDeclaredAndServedThroughUdimTile)
{
    for (const char* model : { "buffer", "direct" }) {
        SCOPED_TRACE(model);
        getApp()->getProject()->reset(false, true);
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        RotoLayerPtr session;
        NodePtr paint = createPaintedQuads(dir, &session);
        ASSERT_TRUE(bool(paint));
        useSmallTiles(paint);
        USDTexturePaint::setSessionPaintModel(session, std::string(model) == "direct" ? USDTexturePaint::ePaintModelDirect : USDTexturePaint::ePaintModelBuffer);
        RotoStrokeItemPtr solid = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kBlueU, 0.5);
        setColor(solid, 0., 1., 0.);

        const ImageMetadata metadata = getEffectOutputMetadata(paint->getEffectInstance(), 1., ViewIdx(0));
        const ImageMetadata::Value* declared = metadata.find(kNatronMetadataKeyUdimTiles);
        ASSERT_TRUE(declared != nullptr);
        std::vector<int> tiles;
        std::string error;
        ASSERT_TRUE(parseUdimTiles(*declared, &tiles, &error)) << error;
        EXPECT_EQ(std::vector<int>({ 1001, 1002 }), tiles);

        // The stroke at view u = 2/3 lies at x = 1 on the blue quad, which is s = 0.5 on tile 1002.
        ImagePtr blue = renderUdimTile(paint, 1002);
        ASSERT_TRUE(bool(blue));
        expectColor(texelAt(blue, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "under the stroke on 1002");
        expectColor(texelAt(blue, 0.1, 0.5), 0.f, 0.f, 1.f, 1.f, "away from the stroke on 1002");
        ImagePtr red = renderUdimTile(paint, 1001);
        ASSERT_TRUE(bool(red));
        expectColor(texelAt(red, 0.5, 0.5), 1.f, 0.f, 0.f, 1.f, "tile 1001");
        ImagePtr fallback = renderTile(paint);
        ASSERT_TRUE(bool(fallback));
        expectColor(texelAt(fallback, 0.5, 0.5), 1.f, 0.f, 0.f, 1.f, "Output Tile with no udim.tile");

        NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLAYERTEXTUREPAINT));
        ASSERT_TRUE(bool(material));
        ASSERT_TRUE(material->connectInput(paint, kUSDLayerTexturePaintInputPaint));
        LiveTextureSource source;
        std::string udimError;
        ASSERT_TRUE(SceneNodeAuthoring::getLiveTextureSource(*material->getEffectInstance(), kUSDLayerTexturePaintInputPaint, "rgba", &source, &udimError));
        EXPECT_TRUE(udimError.empty()) << udimError;
        EXPECT_EQ(std::vector<int>({ 1001, 1002 }), source.tiles);

        LiveTextureSource own;
        std::string ownError;
        ASSERT_TRUE(SceneNodeAuthoring::getOwnLiveTextureSource(*paint->getEffectInstance(), *material->getEffectInstance(), "rgba", &own, &ownError));
        EXPECT_TRUE(ownError.empty()) << ownError;
        EXPECT_EQ(std::vector<int>({ 1001, 1002 }), own.tiles);
        EXPECT_TRUE(own.isUdim());
        EXPECT_NE(std::string::npos, own.getUri(1.).find("<UDIM>"));
    }
}

TEST_F(USDTexturePaintPart3, EachNodeBakesToItsOwnFiles)
{
    NodePtr first = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(first && second);

    for (const char* knob : { kUSDTexturePaintParamBakeInputsPath, kUSDTexturePaintParamBakeOutputPath }) {
        const std::string firstPath = getKnob<KnobOutputFile>(first, knob)->getValue();
        const std::string secondPath = getKnob<KnobOutputFile>(second, knob)->getValue();
        EXPECT_NE(firstPath, secondPath) << knob;
        EXPECT_NE(std::string::npos, firstPath.find(first->getScriptName())) << firstPath;
        EXPECT_NE(std::string::npos, secondPath.find(second->getScriptName())) << secondPath;
        EXPECT_NE(std::string::npos, firstPath.find("<UDIM>")) << firstPath;
    }
    EXPECT_EQ(std::string("[Project]/textures/") + first->getScriptName() + "_output.<UDIM>.exr",
              getKnob<KnobOutputFile>(first, kUSDTexturePaintParamBakeOutputPath)->getValue());
}

namespace {
// One quad on tile 1001 whose diffuseColor is the file tex.exr beside the scene, read through st.
const char* const kTexturedQuad = R"usda(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Quad" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2, -2, 0), (2, -2, 0), (2, 2, 0), (-2, 2, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Textured>
    }

    def Scope "Looks"
    {
        def Material "Textured"
        {
            token outputs:surface.connect = </World/Looks/Textured/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor.connect = </World/Looks/Textured/Texture.outputs:rgb>
                token outputs:surface
            }

            def Shader "Texture"
            {
                uniform token info:id = "UsdUVTexture"
                asset inputs:file = @tex.exr@
                float2 inputs:st.connect = </World/Looks/Textured/Reader.outputs:result>
                float3 outputs:rgb
            }

            def Shader "Reader"
            {
                uniform token info:id = "UsdPrimvarReader_float2"
                string inputs:varname = "st"
                float2 outputs:result
            }
        }
    }
}
)usda";

// Sets where paint bakes its inputs to, in dir, and returns the file of tile 1001's diffuseColor.
std::string
setBakeInputsPath(const NodePtr& paint,
                  const QTemporaryDir& dir)
{
    getKnob<KnobOutputFile>(paint, kUSDTexturePaintParamBakeInputsPath)->setValue((dir.path() + QString::fromUtf8("/in.<UDIM>.exr")).toStdString());

    return (dir.path() + QString::fromUtf8("/in.1001.exr")).toStdString();
}

bool
bake(const NodePtr& paint,
     std::vector<std::string>* files,
     std::string* warning)
{
    std::string error;
    const bool ok = getUSDTexturePaint(paint)->bakeInputs(1., ViewIdx(0), files, warning, &error);

    EXPECT_TRUE(ok) << error;

    return ok;
}

// The texel of the baked file at path, size texels wide, under texture coordinates (s, t).
BufferPixel
bakedTexelAt(const std::string& path,
             int size,
             double s,
             double t)
{
    BufferPixel pixel = { { 0.f, 0.f, 0.f, 0.f }, false };
    std::vector<float> rgba;
    bool resampled = true;
    std::string error;

    if (!MaterialBake::readBaseTile(path, size, &rgba, &resampled, &error)) {
        ADD_FAILURE() << error;

        return pixel;
    }
    EXPECT_FALSE(resampled) << path;
    const int x = std::min(size - 1, std::max(0, (int)(s * size)));
    const int y = std::min(size - 1, std::max(0, (int)(t * size)));
    const std::size_t i = ((std::size_t)y * (std::size_t)size + (std::size_t)x) * 4;
    for (int c = 0; c < 4; ++c) {
        pixel.rgba[c] = rgba[i + (std::size_t)c];
    }

    return pixel;
}
} // anonymous namespace

TEST_F(USDTexturePaintPart4, ConstantDiffuseBakesIntoItsTile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeInputsPath(paint, dir);

    std::vector<std::string> files;
    std::string warning;
    ASSERT_TRUE(bake(paint, &files, &warning));
    EXPECT_TRUE(warning.empty()) << warning;
    EXPECT_NE(files.end(), std::find(files.begin(), files.end(), red));
    const std::string blue = (dir.path() + QString::fromUtf8("/in.1002.exr")).toStdString();
    EXPECT_NE(files.end(), std::find(files.begin(), files.end(), blue));

    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 1.f, 0.f, 0.f, 1.f, "red quad's tile");
    expectColor(bakedTexelAt(blue, kSmallTile, 0.5, 0.5), 0.f, 0.f, 1.f, 1.f, "blue quad's tile");
    EXPECT_EQ(files, getUSDTexturePaint(paint)->getBakedInputFiles());

    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 1.f, 0.f, 0.f, 1.f, "the baked base");
}

TEST_F(USDTexturePaintPart1, BakedInputsOfAnotherSizeResampleAndWarn)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    {
        const std::string path = (dir.path() + QString::fromUtf8("/tex.exr")).toStdString();
        OIIO::ImageSpec spec(kSmallTile, kSmallTile, 3, OIIO::TypeDesc::HALF);
        std::vector<float> pixels;
        for (int i = 0; i < kSmallTile * kSmallTile; ++i) {
            pixels.insert(pixels.end(), { 0.25f, 0.5f, 0.75f });
        }
        OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);
        ASSERT_TRUE(bool(out));
        ASSERT_TRUE(out->open(path, spec)) << out->geterror();
        ASSERT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, pixels.data())) << out->geterror();
        ASSERT_TRUE(out->close()) << out->geterror();
    }
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, kTexturedQuad, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string base = setBakeInputsPath(paint, dir);

    std::vector<std::string> files;
    std::string warning;
    ASSERT_TRUE(bake(paint, &files, &warning));
    EXPECT_TRUE(warning.empty()) << warning;
    expectColor(bakedTexelAt(base, kSmallTile, 0.5, 0.5), 0.25f, 0.5f, 0.75f, 1.f, "the texture");

    getKnob<KnobChoice>(paint, kUSDTexturePaintParamTileResolution)->setValueFromID("2K", 0);
    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.25, 0.25), 0.25f, 0.5f, 0.75f, 1.f, "the resampled texture");
    QString message;
    int type = -1;
    paint->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("resampled"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromStdString(base))) << message.toStdString();
}

TEST_F(USDTexturePaintPart2, ProjectedCardBakesItsPlate)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ProjectPtr project = getApp()->getProject();
    project->setAutoSetProjectFormatEnabled(true);
    project->setOrAddProjectFormat(Format(0, 0, 2000, 1000, "wide2to1", 1.));

    // A camera on +Z whose frame is exactly the 2 by 1 card at the origin.
    NodePtr plate = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    NodePtr projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(plate && camera && projector && card && paint);
    KnobColorPtr color = getKnob<KnobColor>(plate, kConstantParamColor);
    ASSERT_TRUE(bool(color));
    const double plateColor[4] = { 0.25, 0.5, 0.75, 1. };
    for (int c = 0; c < 4; ++c) {
        color->setValue(plateColor[c], ViewSpec::all(), c);
    }
    getKnob<KnobDouble>(camera, kUSDCameraParamFocalLength)->setValue(50.);
    getKnob<KnobDouble>(camera, kUSDCameraParamHorizontalAperture)->setValue(36.);
    getKnob<KnobDouble>(camera, kUSDCameraParamVerticalAperture)->setValue(18.);
    getKnob<KnobDouble>(camera, kSceneParamTranslate)->setValue(50. / 18., ViewSpec::all(), 2);
    ASSERT_TRUE(projector->connectInput(plate, kUSDProject3DInputImage));
    ASSERT_TRUE(projector->connectInput(camera, kUSDProject3DInputCamera));
    ASSERT_TRUE(card->connectInput(projector, 0));
    connectNodes(card, paint, 0, true);
    useSmallTiles(paint);
    const std::string base = setBakeInputsPath(paint, dir);

    std::vector<std::string> files;
    std::string warning;
    ASSERT_TRUE(bake(paint, &files, &warning));
    EXPECT_TRUE(warning.empty()) << warning;
    ASSERT_NE(files.end(), std::find(files.begin(), files.end(), base));
    for (double s : { 0.25, 0.5, 0.75 }) {
        expectColor(bakedTexelAt(base, kSmallTile, s, 0.5), 0.25f, 0.5f, 0.75f, 1.f, "the plate");
    }
}

TEST_F(USDTexturePaintPart3, DeletedBakedInputReloadsAsMissing)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string base = setBakeInputsPath(paint, dir);
    std::vector<std::string> files;
    std::string warning;
    ASSERT_TRUE(bake(paint, &files, &warning));
    ASSERT_TRUE(bool(renderTile(paint)));
    const std::string name = paint->getScriptName();

    ProjectPtr project = getApp()->getProject();
    const QString dirPath = dir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("texture-paint-baked.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    ASSERT_TRUE(QFile::remove(QString::fromStdString(base)));

    session.reset();
    paint.reset();
    project->reset(false, true);
    appPTR->clearAllCaches();
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_FALSE(bool(renderTile(loaded)));
    QString message;
    int type = -1;
    loaded->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_TRUE(message.contains(QString::fromStdString(base))) << message.toStdString();
}

namespace {
// Sets where paint bakes its output to, in dir, and returns the file of tile 1001's diffuseColor.
std::string
setBakeOutputPath(const NodePtr& paint,
                  const QTemporaryDir& dir)
{
    getKnob<KnobOutputFile>(paint, kUSDTexturePaintParamBakeOutputPath)->setValue((dir.path() + QString::fromUtf8("/out.<UDIM>.exr")).toStdString());

    return (dir.path() + QString::fromUtf8("/out.1001.exr")).toStdString();
}

UndoCommandPtr
bakeOutput(const NodePtr& paint,
           std::vector<std::string>* files)
{
    std::string error;
    UndoCommandPtr command = getUSDTexturePaint(paint)->bakeOutput(1., ViewIdx(0), files, &error);

    EXPECT_TRUE(bool(command)) << error;

    return command;
}

// The RGBA texels of a rendered tile, row-major and bottom-up.
std::vector<float>
tileTexels(const ImagePtr& tile)
{
    std::vector<float> texels;

    if (!tile) {
        ADD_FAILURE() << "no tile";

        return texels;
    }
    const int nComps = (int)tile->getComponentsCount();
    Image::ReadAccess access(tile.get());
    for (int y = 0; y < kSmallTile; ++y) {
        for (int x = 0; x < kSmallTile; ++x) {
            const float* in = reinterpret_cast<const float*>(access.pixelAt(x, y));
            for (int c = 0; c < 4; ++c) {
                texels.push_back((in && (c < nComps)) ? in[c] : 0.f);
            }
        }
    }

    return texels;
}

// How many texel channels of a and b differ by more than tolerance.
std::size_t
countDifferences(const std::vector<float>& a,
                 const std::vector<float>& b,
                 float tolerance)
{
    if (a.size() != b.size()) {
        ADD_FAILURE() << "sizes differ: " << a.size() << " and " << b.size();

        return std::max(a.size(), b.size());
    }
    std::size_t count = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::abs(a[i] - b[i]) > tolerance) {
            ++count;
        }
    }

    return count;
}

// Writes a kSmallTile square texture at path whose left half is left and right half right.
void
writeSplitTexture(const std::string& path,
                  const float left[3],
                  const float right[3])
{
    OIIO::ImageSpec spec(kSmallTile, kSmallTile, 3, OIIO::TypeDesc::HALF);
    std::vector<float> pixels;
    for (int y = 0; y < kSmallTile; ++y) {
        for (int x = 0; x < kSmallTile; ++x) {
            const float* color = (x < kSmallTile / 2) ? left : right;
            pixels.insert(pixels.end(), { color[0], color[1], color[2] });
        }
    }
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);
    ASSERT_TRUE(bool(out));
    ASSERT_TRUE(out->open(path, spec)) << out->geterror();
    ASSERT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, pixels.data())) << out->geterror();
    ASSERT_TRUE(out->close()) << out->geterror();
}
} // anonymous namespace

TEST_F(USDTexturePaintPart4, BakeOutputFilesMatchTheOutput)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "red", kRedU, 0.5), 0., 1., 0.);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "blue", kBlueU, 0.5), 1., 1., 0.);

    const std::vector<float> painted = tileTexels(renderTile(paint));
    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    const std::string blue = (dir.path() + QString::fromUtf8("/out.1002.exr")).toStdString();
    EXPECT_NE(files.end(), std::find(files.begin(), files.end(), red));
    EXPECT_NE(files.end(), std::find(files.begin(), files.end(), blue));
    EXPECT_EQ(files, getUSDTexturePaint(paint)->getBakedOutputFiles());
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));

    std::vector<float> baked;
    bool resampled = true;
    std::string error;
    ASSERT_TRUE(MaterialBake::readBaseTile(red, kSmallTile, &baked, &resampled, &error)) << error;
    EXPECT_FALSE(resampled);
    EXPECT_EQ(0u, countDifferences(painted, baked, 1e-3f));
    const std::vector<float> output = tileTexels(renderTile(paint));
    EXPECT_EQ(0u, countDifferences(output, baked, 1e-3f));
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "red tile under its stroke");
    expectColor(bakedTexelAt(blue, kSmallTile, 0.5, 0.5), 1.f, 1.f, 0.f, 1.f, "blue tile under its stroke");

    getKnob<KnobInt>(paint, kUSDTexturePaintParamOutputTile)->setValue(1002);
    ASSERT_TRUE(MaterialBake::readBaseTile(blue, kSmallTile, &baked, &resampled, &error)) << error;
    EXPECT_EQ(0u, countDifferences(tileTexels(renderTile(paint)), baked, 1e-3f));
}

TEST_F(USDTexturePaintPart1, NewStrokesLeaveFrozenSessionsUnrendered)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr first;
    NodePtr paint = createPaintedQuads(dir, &first);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    (void)setBakeOutputPath(paint, dir);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    RotoStrokeItemPtr frozenStroke = addBrushStroke(paint, first, eRotoStrokeTypeSolid, "frozen", kRedU, 0.5);
    setColor(frozenStroke, 0., 1., 0.);

    int before = effect->getSessionRenderCount();
    ASSERT_TRUE(bool(renderTile(paint)));
    const int oneSession = effect->getSessionRenderCount() - before;
    ASSERT_GT(oneSession, 0);

    std::vector<std::string> files;
    ASSERT_TRUE(bool(bakeOutput(paint, &files)));
    ASSERT_TRUE(USDTexturePaint::isSessionFrozen(first));

    RotoLayerPtr second = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(second));
    setColor(addBrushStroke(paint, second, eRotoStrokeTypeSolid, "live", kBlueU, 0.5), 1., 1., 0.);
    before = effect->getSessionRenderCount();
    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    // Only the live session renders: the frozen one is in the baked files.
    EXPECT_EQ(oneSession, effect->getSessionRenderCount() - before);
    expectColor(texelAt(tile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the frozen stroke");

    // Deleting the frozen session's strokes cannot take back what is baked.
    paint->getRotoContext()->removeItem(frozenStroke);
    frozenStroke.reset();
    tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the frozen stroke once deleted");

    getKnob<KnobInt>(paint, kUSDTexturePaintParamOutputTile)->setValue(1002);
    tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 1.f, 1.f, 0.f, 1.f, "the live stroke");
}

namespace {
typedef std::chrono::steady_clock Clock;

// Runs the main thread's event loop, where bakes land, until done() or timeoutMs passes.
bool
pumpUntil(const std::function<bool()>& done,
          int timeoutMs)
{
    const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);

    while (!done()) {
        if (Clock::now() > deadline) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }

    return true;
}

long
millisSince(const Clock::time_point& start)
{
    return (long)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

// Undoes or redoes a Bake Output command, whose files move on the baker, and waits for it to land.
void
undoBakeOutput(const NodePtr& paint,
               const UndoCommandPtr& command,
               bool undo)
{
    if (undo) {
        command->undo();
    } else {
        command->redo();
    }
    EXPECT_TRUE(pumpUntil([&]() { return !getUSDTexturePaint(paint)->isBaking(); }, 30000));
}
} // anon namespace

TEST_F(USDTexturePaintPart2, UndoingABakeBringsItsSessionsBackLive)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    (void)setBakeOutputPath(paint, dir);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    const std::vector<float> preBake = tileTexels(renderTile(paint));

    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();
    ASSERT_TRUE(bool(renderTile(paint)));

    undoBakeOutput(paint, command, true);
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_TRUE(effect->getBakedOutputFiles().empty());
    appPTR->clearAllCaches();
    const int before = effect->getSessionRenderCount();
    const std::vector<float> undone = tileTexels(renderTile(paint));
    EXPECT_GT(effect->getSessionRenderCount(), before) << "the session renders from its strokes";
    EXPECT_EQ(0u, countDifferences(preBake, undone, 0.f));

    // Live again: a new stroke in the session lands on the tile.
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "after", kRedU, 0.5), 1., 0., 1.);
    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 1.f, 0.f, 1.f, 1.f, "a stroke after the undo");

    undoBakeOutput(paint, command, false);
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_FALSE(effect->getBakedOutputFiles().empty());
}

TEST_F(USDTexturePaintPart3, UndoingAStrokeRestoresThePreviousTile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "first", kRedU, 0.5), 0., 1., 0.);
    const std::vector<float> previous = tileTexels(renderTile(paint));

    RotoStrokeItemPtr stroke = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "second", kRedU, 0.5);
    setColor(stroke, 1., 0., 1.);
    RotoCurveInteractPtr interact = RotoCurveInteract::create(getUSDTexturePaint(paint));
    ASSERT_TRUE(bool(interact));
    AddStrokeUndoCommand command(interact, stroke);
    command.redo();
    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 1.f, 0.f, 1.f, 1.f, "the second stroke");

    command.undo();
    EXPECT_EQ(0u, countDifferences(previous, tileTexels(renderTile(paint)), 0.f));

    command.redo();
    tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 1.f, 0.f, 1.f, 1.f, "the second stroke redone");
}

namespace {
// Makes paint's next strokes go into sessions of model.
void
setPaintModel(const NodePtr& paint,
              USDTexturePaint::PaintModelEnum model)
{
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamPaintModel)->setValueFromID(model == USDTexturePaint::ePaintModelDirect ? "direct" : "buffer", 0);
}

// Has the baker bring session's texels up to date, as the end of a pen stroke does, and waits for it.
void
catchUpDirect(const NodePtr& paint,
              const RotoLayerPtr& session)
{
    USDTexturePaint* effect = getUSDTexturePaint(paint);

    effect->requestDirectPaint(session, paint->getRotoContext()->getTimelineCurrentTime(), ViewIdx(0), true);
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 30000));
}

// A stroke's own knobs have no holder, so neither adding it nor setting them reaches the node: the
// pen stroke's end does, through the curve context.
void
endStroke(const NodePtr& paint)
{
    paint->getRotoContext()->evaluateChange();
}

// Waits for the baker to bring session's texels up to date on its own, as it does after any edit.
void
awaitDirectCatchUp(const NodePtr& paint,
                   const RotoLayerPtr& session)
{
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();

    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking() && effect->isDirectSessionPublished(session, time, ViewIdx(0)); }, 30000));
}

// How many times the baker has published session's texels; what a catch-up that follows an edit moves.
quint64
directPublishes(const NodePtr& paint,
                const RotoLayerPtr& session)
{
    const double time = paint->getRotoContext()->getTimelineCurrentTime();

    return getUSDTexturePaint(paint)->getDirectPublishCountForTesting(session, time, ViewIdx(0));
}

// Like awaitDirectCatchUp, but only once the baker has published past publishesBefore: right after
// an edit the texels published for the strokes as they were still read as caught up, until the
// baker starts.
void
awaitDirectCatchUpPast(const NodePtr& paint,
                       const RotoLayerPtr& session,
                       quint64 publishesBefore)
{
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();

    EXPECT_TRUE(pumpUntil([&]() {
        return directPublishes(paint, session) > publishesBefore && !effect->isBaking() && effect->isDirectSessionPublished(session, time, ViewIdx(0));
    },
                          30000));
}

// Picks the paint brush, as the viewer's toolbar does.
void
pickBrush(USDTexturePaint* effect)
{
    const RotoPaintInteractPtr interact = effect->getPaintInteract();
    const KnobButtonPtr brush = interact->brushAction.lock();

    interact->setCurrentTool(brush);
    interact->onRoleChangedInternal(interact->paintBrushToolGroup.lock());
    interact->onToolChangedInternal(brush);
}

// Texels of a with a channel outside the range of b's texels at most one texel away, widened by tolerance.
std::size_t
countOutsideNeighbours(const std::vector<float>& a,
                       const std::vector<float>& b,
                       int size,
                       float tolerance)
{
    std::size_t count = 0;

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            for (int c = 0; c < 4; ++c) {
                float low = 1e9f;
                float high = -1e9f;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = std::min(size - 1, std::max(0, x + dx));
                        const int ny = std::min(size - 1, std::max(0, y + dy));
                        const float value = b[((std::size_t)ny * (std::size_t)size + (std::size_t)nx) * 4 + (std::size_t)c];
                        low = std::min(low, value);
                        high = std::max(high, value);
                    }
                }
                const float value = a[((std::size_t)y * (std::size_t)size + (std::size_t)x) * 4 + (std::size_t)c];
                if ((value < low - tolerance) || (value > high + tolerance)) {
                    ++count;
                    break;
                }
            }
        }
    }

    return count;
}
} // anon namespace

TEST_F(USDTexturePaintPart4, BufferAndDirectSessionsLayInSessionOrder)
{
    for (int order = 0; order < 2; ++order) {
        SCOPED_TRACE(order == 0 ? "buffer then direct" : "direct then buffer");
        getApp()->getProject()->reset(false, true);
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        RotoLayerPtr first;
        NodePtr paint = createPaintedQuads(dir, &first);
        ASSERT_TRUE(bool(paint));
        useSmallTiles(paint);
        USDTexturePaint* effect = getUSDTexturePaint(paint);
        const USDTexturePaint::PaintModelEnum below = (order == 0) ? USDTexturePaint::ePaintModelBuffer : USDTexturePaint::ePaintModelDirect;
        const USDTexturePaint::PaintModelEnum above = (order == 0) ? USDTexturePaint::ePaintModelDirect : USDTexturePaint::ePaintModelBuffer;
        USDTexturePaint::setSessionPaintModel(first, below);
        setColor(addBrushStroke(paint, first, eRotoStrokeTypeSolid, "under", kRedU, 0.5), 0., 1., 0.);
        ImagePtr tile = renderTile(paint);
        ASSERT_TRUE(bool(tile));
        expectColor(texelAt(tile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the first session alone");

        setPaintModel(paint, above);
        RotoLayerPtr second = effect->addSession(viewCamera());
        ASSERT_TRUE(bool(second));
        EXPECT_EQ(above, USDTexturePaint::getSessionPaintModel(second));
        setColor(addBrushStroke(paint, second, eRotoStrokeTypeSolid, "over", kRedU, 0.5), 1., 0., 1.);
        tile = renderTile(paint);
        ASSERT_TRUE(bool(tile));
        expectColor(texelAt(tile, 0.5, 0.5), 1.f, 0.f, 1.f, 1.f, "the later session on top");
        expectColor(texelAt(tile, 0.1, 0.5), 1.f, 0.f, 0.f, 1.f, "away from both");
    }
}

TEST_F(USDTexturePaintPart1, MixedSessionsRebuildTheSameTilesAfterSaveAndLoad)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr buffer;
    NodePtr paint = createPaintedQuads(dir, &buffer);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    setColor(addBrushStroke(paint, buffer, eRotoStrokeTypeSolid, "buffered", kRedU, 0.5), 0., 1., 0.);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    RotoLayerPtr direct = getUSDTexturePaint(paint)->addSession(viewCamera());
    ASSERT_TRUE(bool(direct));
    setColor(addBrushStroke(paint, direct, eRotoStrokeTypeSolid, "direct", kBlueU, 0.5), 1., 1., 0.);
    setColor(addBrushStroke(paint, direct, eRotoStrokeTypeSolid, "overlap", kRedU + 0.03, 0.5), 0., 1., 1.);
    const std::vector<float> red = tileTexels(renderUdimTile(paint, 1001));
    const std::vector<float> blue = tileTexels(renderUdimTile(paint, 1002));
    ASSERT_FALSE(red.empty());
    ASSERT_FALSE(blue.empty());
    const std::string name = paint->getScriptName();

    ProjectPtr project = getApp()->getProject();
    const QString dirPath = dir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("texture-paint-mixed.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    buffer.reset();
    direct.reset();
    paint.reset();
    project->reset(false, true);
    appPTR->clearAllCaches();
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(0u, countDifferences(red, tileTexels(renderUdimTile(loaded, 1001)), 0.f));
    EXPECT_EQ(0u, countDifferences(blue, tileTexels(renderUdimTile(loaded, 1002)), 0.f));
}

TEST_F(USDTexturePaintPart2, BakeOutputFreezesADirectSessionAndItsUndoGivesTheSameTile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    (void)setBakeOutputPath(paint, dir);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    const std::vector<float> preBake = tileTexels(renderTile(paint));
    ASSERT_FALSE(preBake.empty());

    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_FALSE(effect->getBakedOutputFiles().empty());
    ImagePtr baked = renderTile(paint);
    ASSERT_TRUE(bool(baked));
    expectColor(texelAt(baked, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the baked stroke");

    undoBakeOutput(paint, command, true);
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(preBake, tileTexels(renderTile(paint)), 0.f));
}

TEST_F(USDTexturePaintPart3, DirectSolidMatchesTheBufferStrokeWithinATexelOfItsEdge)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    // A buffer finer than the tile, so that its projection blurs the edge by less than a texel.
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamBufferResolution)->setValueFromID("4K", 0);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    const std::vector<float> buffered = tileTexels(renderTile(paint));

    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    const std::vector<float> direct = tileTexels(renderTile(paint));
    ASSERT_EQ((std::size_t)kSmallTile * kSmallTile * 4, buffered.size());
    ASSERT_EQ(buffered.size(), direct.size());
    const std::size_t centre = ((std::size_t)(kSmallTile / 2) * kSmallTile + kSmallTile / 2) * 4;
    EXPECT_NEAR(1.f, direct[centre + 1], 1e-3f);
    EXPECT_NEAR(0.f, direct[centre], 1e-3f);
    EXPECT_EQ(0u, countOutsideNeighbours(direct, buffered, kSmallTile, 0.02f));
    EXPECT_EQ(0u, countOutsideNeighbours(buffered, direct, kSmallTile, 0.02f));
}

TEST_F(USDTexturePaintPart4, DirectPenStrokesPaintTheTileWithoutASessionBake)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    const std::vector<float> before = tileTexels(renderTile(paint));
    const quint64 generation = effect->getBakeGeneration();

    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., time));
    EXPECT_TRUE(view->penMotion(kRedU + 0.02, 0.5, 1., 2.));
    EXPECT_TRUE(view->penMotion(kRedU + 0.04, 0.5, 1., 3.));
    EXPECT_TRUE(view->penUp());
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking() && !effect->getPaintInteract()->isPaintStrokePending(); }, 30000));

    const std::list<RotoLayerPtr> sessions = effect->getSessions();
    ASSERT_FALSE(sessions.empty());
    const RotoLayerPtr session = sessions.back();
    EXPECT_EQ(USDTexturePaint::ePaintModelDirect, USDTexturePaint::getSessionPaintModel(session));
    EXPECT_FALSE(effect->isSessionBakePending(session));
    EXPECT_GT(effect->getBakeGeneration(), generation) << "the painted texels land as a new texture version";
    EXPECT_GT(countDifferences(before, tileTexels(renderTile(paint)), 0.f), 0u);
    EXPECT_FALSE(effect->isSessionBakePending(session));
}

// The view's overlay draws an open Buffer session, so the tiles leave it out until its bake composes it.
TEST_F(USDTexturePaintPart1, AnOpenBufferSessionLeavesTheTileKeyUntilItCloses)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelBuffer);
    pickBrush(effect);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    const std::vector<float> before = tileTexels(renderTile(paint));
    const quint64 generation = effect->getBakeGeneration();

    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    const auto stroke = [&](double v, double timestamp) {
        ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, v, 1., timestamp, time));
        EXPECT_TRUE(view->penMotion(kRedU + 0.02, v, 1., timestamp + 1.));
        EXPECT_TRUE(view->penMotion(kRedU + 0.04, v, 1., timestamp + 2.));
        EXPECT_TRUE(view->penUp());
        EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking() && !effect->getPaintInteract()->isPaintStrokePending(); }, 30000));
    };

    stroke(0.5, 1.);
    const RotoLayerPtr session = view->getOpenSession();
    ASSERT_TRUE(bool(session));
    ASSERT_EQ(USDTexturePaint::ePaintModelBuffer, USDTexturePaint::getSessionPaintModel(session));
    const U64 open = effect->getTileCacheKeyForTesting(time);
    const U64 strokes = session->getContentHash();
    EXPECT_EQ(0u, countDifferences(before, tileTexels(renderTile(paint)), 1e-3f)) << "the tiles hold none of the open session's paint";

    stroke(0.45, 10.);
    EXPECT_EQ(session, view->getOpenSession());
    EXPECT_NE(strokes, session->getContentHash()) << "the second stroke changed the session";
    EXPECT_EQ(open, effect->getTileCacheKeyForTesting(time)) << "the open session's strokes are not in the key";
    EXPECT_EQ(0u, countDifferences(before, tileTexels(renderTile(paint)), 1e-3f));

    EXPECT_TRUE(view->closeSession(time)) << "closing queues the session's bake";
    EXPECT_NE(open, effect->getTileCacheKeyForTesting(time)) << "the closed session is in the key";
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking() && !effect->isSessionBakePending(session); }, 30000));
    EXPECT_GT(effect->getBakeGeneration(), generation);
    EXPECT_GT(countDifferences(before, tileTexels(renderTile(paint)), 0.f), 0u) << "the bake composed the session into the tiles";
}

TEST_F(USDTexturePaintPart2, NewNodesAndSessionsPaintDirect)
{
    NodePtr paint = BaseTest::createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect != nullptr);
    EXPECT_EQ(USDTexturePaint::ePaintModelDirect, effect->getPaintModel());
    const RotoLayerPtr session = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(session));
    EXPECT_EQ(USDTexturePaint::ePaintModelDirect, USDTexturePaint::getSessionPaintModel(session));
}

// While the pen is down, the last segment is left out of what is laid, as the next point reshapes it.
TEST_F(USDTexturePaintPart3, DirectPenStrokeLaidBetweenPointsNeverRestarts)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    const std::vector<float> before = tileTexels(renderTile(paint));
    const quint64 restarts = effect->getDirectLiveRestartCount();

    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., time));
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 30000));
    for (int i = 1; i <= 6; ++i) {
        EXPECT_TRUE(view->penMotion(kRedU + 0.01 * i, 0.5 + ((i % 2) ? 0.01 : -0.01), 1., 1. + i));
        EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 30000));
    }
    EXPECT_TRUE(view->penUp());
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking() && !effect->getPaintInteract()->isPaintStrokePending(); }, 30000));

    EXPECT_EQ(restarts, effect->getDirectLiveRestartCount()) << "each lay continued the dabs the last one laid";
    EXPECT_GT(countDifferences(before, tileTexels(renderTile(paint)), 0.f), 0u);
}

TEST_F(USDTexturePaintPart4, UndoingADirectStrokeIsExactFromTheJournalAndFromAReplay)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "first", kRedU, 0.5), 0., 1., 0.);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);
    const std::vector<float> previous = tileTexels(renderTile(paint));

    // A command's first redo adds nothing, so the second stroke's texels are the ones published
    // after it was added, which may already have happened by the time redo() returns.
    quint64 before = directPublishes(paint, session);
    RotoStrokeItemPtr stroke = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "second", kRedU + 0.02, 0.5);
    setColor(stroke, 1., 0., 1.);
    endStroke(paint);
    RotoCurveInteractPtr interact = RotoCurveInteract::create(effect);
    ASSERT_TRUE(bool(interact));
    AddStrokeUndoCommand command(interact, stroke);
    command.redo();
    awaitDirectCatchUpPast(paint, session, before);
    const std::vector<float> painted = tileTexels(renderTile(paint));
    ASSERT_GT(countDifferences(previous, painted, 0.f), 0u);
    const quint64 replays = effect->getDirectReplayCount();
    const quint64 privateReplays = effect->getDirectPrivateReplayCount();

    before = directPublishes(paint, session);
    command.undo();
    awaitDirectCatchUpPast(paint, session, before);
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(previous, tileTexels(renderTile(paint)), 0.f)) << "from the journal";
    EXPECT_EQ(replays, effect->getDirectReplayCount());
    before = directPublishes(paint, session);
    command.redo();
    awaitDirectCatchUpPast(paint, session, before);
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(painted, tileTexels(renderTile(paint)), 0.f)) << "redone";
    EXPECT_EQ(privateReplays, effect->getDirectPrivateReplayCount()) << "the renders read what the baker published";

    effect->clearDirectJournalsForTesting();
    before = directPublishes(paint, session);
    command.undo();
    awaitDirectCatchUpPast(paint, session, before);
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(previous, tileTexels(renderTile(paint)), 0.f)) << "replayed";
    EXPECT_GT(effect->getDirectReplayCount(), replays);
    before = directPublishes(paint, session);
    command.redo();
    awaitDirectCatchUpPast(paint, session, before);
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(painted, tileTexels(renderTile(paint)), 0.f)) << "redone after the replay";
    EXPECT_EQ(privateReplays, effect->getDirectPrivateReplayCount());
}

TEST_F(USDTexturePaintPart1, DirectEraserRestoresTheBaseUnderAnEarlierSessionsPaintAndItsUndoBringsThePaintBack)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr first;
    NodePtr paint = createPaintedQuads(dir, &first);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    USDTexturePaint::setSessionPaintModel(first, USDTexturePaint::ePaintModelDirect);
    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    const BufferPixel base = texelAt(tile, 0.5, 0.5);
    const std::vector<float> unpainted = tileTexels(tile);

    setColor(addBrushStroke(paint, first, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    endStroke(paint);
    awaitDirectCatchUp(paint, first);
    tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the solid stroke");
    const std::vector<float> painted = tileTexels(tile);
    const std::size_t paintedTexels = countDifferences(unpainted, painted, 1e-3f);
    ASSERT_GT(paintedTexels, 0u);

    // A session of its own, as a tool switch makes: the solid paint is then the tiles under it.
    RotoLayerPtr second = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(second));
    EXPECT_EQ(USDTexturePaint::ePaintModelDirect, USDTexturePaint::getSessionPaintModel(second));
    RotoStrokeItemPtr eraser = addBrushStroke(paint, second, eRotoStrokeTypeEraser, "eraser", kRedU, 0.5);
    endStroke(paint);
    RotoCurveInteractPtr interact = RotoCurveInteract::create(effect);
    ASSERT_TRUE(bool(interact));
    AddStrokeUndoCommand command(interact, eraser);
    command.redo();
    awaitDirectCatchUp(paint, second);
    appPTR->clearAllCaches();
    tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), base.rgba[0], base.rgba[1], base.rgba[2], base.rgba[3], "erased back to the base");
    const std::vector<float> erased = tileTexels(tile);
    EXPECT_LT(countDifferences(unpainted, erased, 1e-3f), paintedTexels) << "the eraser takes the paint off";
    EXPECT_GT(countDifferences(painted, erased, 1e-3f), 0u);

    command.undo();
    awaitDirectCatchUp(paint, second);
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(painted, tileTexels(renderTile(paint)), 0.f)) << "undone";

    command.redo();
    awaitDirectCatchUp(paint, second);
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(erased, tileTexels(renderTile(paint)), 0.f)) << "redone";
}

TEST_F(USDTexturePaintPart2, BufferEraserRestoresTheBaseUnderAnEarlierSessionsPaintAndItsUndoBringsThePaintBack)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr first;
    NodePtr paint = createPaintedQuads(dir, &first);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelBuffer);
    USDTexturePaint::setSessionPaintModel(first, USDTexturePaint::ePaintModelBuffer);
    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    const BufferPixel base = texelAt(tile, 0.5, 0.5);
    const std::vector<float> unpainted = tileTexels(tile);

    setColor(addBrushStroke(paint, first, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    endStroke(paint);
    tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the solid stroke");
    const std::vector<float> painted = tileTexels(tile);
    const std::size_t paintedTexels = countDifferences(unpainted, painted, 1e-3f);
    ASSERT_GT(paintedTexels, 0u);

    // A session of its own, as a tool switch makes: the solid paint is then the texture under it.
    RotoLayerPtr second = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(second));
    EXPECT_EQ(USDTexturePaint::ePaintModelBuffer, USDTexturePaint::getSessionPaintModel(second));
    RotoStrokeItemPtr eraser = addBrushStroke(paint, second, eRotoStrokeTypeEraser, "eraser", kRedU, 0.5);
    endStroke(paint);
    RotoCurveInteractPtr interact = RotoCurveInteract::create(effect);
    ASSERT_TRUE(bool(interact));
    AddStrokeUndoCommand command(interact, eraser);
    command.redo();
    appPTR->clearAllCaches();
    tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), base.rgba[0], base.rgba[1], base.rgba[2], base.rgba[3], "erased back to the base");
    const std::vector<float> erased = tileTexels(tile);
    EXPECT_LT(countDifferences(unpainted, erased, 1e-3f), paintedTexels) << "the eraser takes the paint off";
    EXPECT_GT(countDifferences(painted, erased, 1e-3f), 0u);

    command.undo();
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(painted, tileTexels(renderTile(paint)), 0.f)) << "undone";

    command.redo();
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(erased, tileTexels(renderTile(paint)), 0.f)) << "redone";
}

TEST_F(USDTexturePaintPart4, BufferEraserThenSolidInOneSessionLaysAsTheDirectModelDoes)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr first;
    NodePtr paint = createPaintedQuads(dir, &first);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    // A buffer finer than the tile, so that its projection blurs the edges by less than a texel.
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamBufferResolution)->setValueFromID("4K", 0);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelBuffer);
    USDTexturePaint::setSessionPaintModel(first, USDTexturePaint::ePaintModelBuffer);
    const std::vector<float> unpainted = tileTexels(renderTile(paint));
    setColor(addBrushStroke(paint, first, eRotoStrokeTypeSolid, "under", kRedU, 0.5), 0., 1., 0.);
    endStroke(paint);
    const std::vector<float> painted = tileTexels(renderTile(paint));
    const std::size_t paintedTexels = countDifferences(unpainted, painted, 1e-3f);
    ASSERT_GT(paintedTexels, 0u);

    RotoLayerPtr second = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(second));
    ASSERT_EQ(USDTexturePaint::ePaintModelBuffer, USDTexturePaint::getSessionPaintModel(second));
    RotoStrokeItemPtr eraser = addBrushStroke(paint, second, eRotoStrokeTypeEraser, "eraser", kRedU, 0.5);
    // Wider than the stroke it erases: on an edge both share, paint * (1 - eraser) keeps a ring
    // as wide as a texel whose height depends on how each model antialiases that edge.
    eraser->getBrushSizeKnob()->setValue(600.);
    RotoStrokeItemPtr over = addBrushStroke(paint, second, eRotoStrokeTypeSolid, "over", kRedU, 0.5);
    over->getBrushSizeKnob()->setValue(150.);
    setColor(over, 1., 0., 1.);
    endStroke(paint);
    appPTR->clearAllCaches();
    const std::vector<float> buffered = tileTexels(renderTile(paint));
    ASSERT_EQ((std::size_t)kSmallTile * kSmallTile * 4, buffered.size());
    const std::size_t centre = ((std::size_t)(kSmallTile / 2) * kSmallTile + kSmallTile / 2) * 4;
    EXPECT_NEAR(1.f, buffered[centre], 1e-3f) << "the solid stroke lays over what the eraser left";
    EXPECT_NEAR(0.f, buffered[centre + 1], 1e-3f);
    EXPECT_NEAR(1.f, buffered[centre + 2], 1e-3f);
    const std::size_t left = countDifferences(unpainted, buffered, 1e-3f);
    EXPECT_GT(left, 0u);
    EXPECT_LT(left, paintedTexels) << "the eraser took off the paint the smaller solid stroke leaves bare";

    USDTexturePaint::setSessionPaintModel(first, USDTexturePaint::ePaintModelDirect);
    USDTexturePaint::setSessionPaintModel(second, USDTexturePaint::ePaintModelDirect);
    appPTR->clearAllCaches();
    const std::vector<float> direct = tileTexels(renderTile(paint));
    ASSERT_EQ(buffered.size(), direct.size());
    EXPECT_EQ(0u, countOutsideNeighbours(direct, buffered, kSmallTile, 0.02f));
    EXPECT_EQ(0u, countOutsideNeighbours(buffered, direct, kSmallTile, 0.02f));
}

TEST_F(USDTexturePaintPart3, PaintMemoryStatsFollowFiveDirectStrokes)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    const TexturePaintBase::PaintMemoryStats before = TexturePaintBase::getPaintMemoryStats();
    const TexturePaintBase::PaintPhaseStats phaseBefore = TexturePaintBase::getPaintPhaseStats();
    const USDTexturePaintCache::TileIoStats tilesBefore = USDTexturePaintCache::getTileIoStats();
    EXPECT_GE(before.nodes, 1u);

    for (int i = 0; i < 5; ++i) {
        setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "stroke" + std::to_string(i), kRedU + 0.02 * i, 0.5), 1., 0., 0.);
        endStroke(paint);
        awaitDirectCatchUp(paint, session);
    }
    ASSERT_TRUE(bool(renderTile(paint)));
    EXPECT_TRUE(pumpUntil([&]() { return TexturePaintBase::getPaintMemoryStats().directBusy == 0; }, 30000));

    const TexturePaintBase::PaintMemoryStats after = TexturePaintBase::getPaintMemoryStats();
    const USDTexturePaintCache::TileIoStats tiles = USDTexturePaintCache::getTileIoStats();
    EXPECT_GE(after.nodes, 1u);
    EXPECT_GT(after.renders, before.renders);
    EXPECT_GE(after.tileBuilds, before.tileBuilds);
    EXPECT_GE(after.strokeCommits, before.strokeCommits);
    EXPECT_GE(after.directReplays, effect->getDirectReplayCount());
    EXPECT_GE(after.directPrivateReplays, effect->getDirectPrivateReplayCount());
    EXPECT_GE(after.directLiveRestarts, effect->getDirectLiveRestartCount());
    EXPECT_GE(after.directReplays, before.directReplays);
    EXPECT_GE(after.directPrivateReplays, before.directPrivateReplays);
    EXPECT_GE(after.directPaints, 1u);
    EXPECT_GE(after.directPublishes, before.directPublishes + 5);
    EXPECT_EQ(0u, after.directBusy);
    EXPECT_GT(after.journalBytes, 0u) << "each settled stroke keeps a journal";
    EXPECT_GT(after.journalBudgetBytes, after.journalBytes);
    EXPECT_GT(after.pagesResidentBytes, 0u);
    EXPECT_EQ(0u, after.pagesSpilledBytes);
    EXPECT_LE(after.baseResidentBytes + after.belowResidentBytes + after.pagesResidentBytes, (quint64)TexelPages::sharedResidentBytes());
    EXPECT_GT((quint64)TexelPages::sharedLimitBytes(), 0u);
    EXPECT_GT(after.coverageBytes, 0u);
    EXPECT_GE(tiles.reads, tilesBefore.reads);
    EXPECT_GE(tiles.readBytes, tilesBefore.readBytes);
    EXPECT_GE(tiles.writes, tilesBefore.writes);
    EXPECT_GE(tiles.writeBytes, tilesBefore.writeBytes);

    const TexturePaintBase::PaintPhaseStats phase = TexturePaintBase::getPaintPhaseStats();
    if (gpuActive()) {
        EXPECT_GT(phase.gpuDabStrokes, phaseBefore.gpuDabStrokes) << "Solid strokes are laid on the GPU";
        EXPECT_GT(phase.gpuDabNs, phaseBefore.gpuDabNs);
    } else {
        EXPECT_EQ(phaseBefore.gpuDabStrokes, phase.gpuDabStrokes);
    }
}

namespace {
// Puts the pen down again on stroke across (u, v): a multi-stroke's next pen stroke.
void
addPenStroke(const NodePtr& paint,
             const RotoStrokeItemPtr& stroke,
             double u,
             double v)
{
    double x = 0.;
    double y = 0.;

    USDTexturePaintView::viewToPaintSpace(viewCamera().aspect, u, v, &x, &y);
    stroke->appendPoint(true, RotoPoint(x - 20., y, 1., 1.));
    stroke->appendPoint(false, RotoPoint(x, y, 1., 2.));
    stroke->appendPoint(false, RotoPoint(x + 20., y, 1., 3.));
    stroke->setStrokeFinished();
    paint->getRotoContext()->refreshRotoPaintTree();
}

quint64
fallbacksOf(const TexturePaintBase::PaintPhaseStats& stats,
            const std::string& reason)
{
    std::map<std::string, quint64>::const_iterator it = stats.gpuDabFallbacks.find(reason);

    return (it == stats.gpuDabFallbacks.end()) ? 0 : it->second;
}

quint64
fallbacksOf(const TexturePaintBase::PaintPhaseStats& stats)
{
    quint64 total = 0;

    for (const std::pair<const std::string, quint64>& reason : stats.gpuDabFallbacks) {
        total += reason.second;
    }

    return total;
}

class GpuOffForTest {
public:
    GpuOffForTest()
    {
        GpuContextOptions options;
        options.mode = GpuResolvedMode::Off;
        _saved = appPTR->swapGpuContextForTests(std::unique_ptr<GpuContext>(new GpuContext(options)));
    }

    ~GpuOffForTest()
    {
        appPTR->swapGpuContextForTests(std::move(_saved));
    }

    GpuOffForTest(const GpuOffForTest&) = delete;
    GpuOffForTest& operator=(const GpuOffForTest&) = delete;

private:
    std::unique_ptr<GpuContext> _saved;
};
} // anon namespace

TEST_F(USDTexturePaintPart4, DirectPenStrokesCountOnceEachOnTheGpuOrAsAFallback)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    const int penStrokes = 4;
    // One item of penStrokes pen strokes, then an item of one.
    const auto paintStrokes = [&](const std::string& name) {
        RotoStrokeItemPtr multi = addBrushStroke(paint, session, eRotoStrokeTypeSolid, name, kRedU, 0.5);
        setColor(multi, 1., 0., 0.);
        endStroke(paint);
        awaitDirectCatchUp(paint, session);
        for (int i = 1; i < penStrokes; ++i) {
            addPenStroke(paint, multi, kRedU + 0.02 * i, 0.5);
            endStroke(paint);
            awaitDirectCatchUp(paint, session);
        }
        setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, name + "Single", kRedU, 0.45), 0., 1., 0.);
        endStroke(paint);
        awaitDirectCatchUp(paint, session);
    };

    const TexturePaintBase::PaintPhaseStats before = TexturePaintBase::getPaintPhaseStats();
    paintStrokes("device");
    const TexturePaintBase::PaintPhaseStats after = TexturePaintBase::getPaintPhaseStats();
    if (gpuActive()) {
        EXPECT_EQ(before.gpuDabStrokes + penStrokes + 1, after.gpuDabStrokes);
        EXPECT_EQ(fallbacksOf(before), fallbacksOf(after));
    } else {
        EXPECT_EQ(before.gpuDabStrokes, after.gpuDabStrokes);
        EXPECT_EQ(fallbacksOf(before, "no GPU") + penStrokes + 1, fallbacksOf(after, "no GPU"));
    }

    GpuOffForTest off;
    const TexturePaintBase::PaintPhaseStats cpuBefore = TexturePaintBase::getPaintPhaseStats();
    paintStrokes("cpu");
    const TexturePaintBase::PaintPhaseStats cpuAfter = TexturePaintBase::getPaintPhaseStats();
    EXPECT_EQ(cpuBefore.gpuDabStrokes, cpuAfter.gpuDabStrokes);
    EXPECT_EQ(fallbacksOf(cpuBefore, "no GPU") + penStrokes + 1, fallbacksOf(cpuAfter, "no GPU"));
    EXPECT_EQ(fallbacksOf(cpuBefore) + penStrokes + 1, fallbacksOf(cpuAfter));
}

// A stroke that falls back after the GPU laid some of its pen strokes counts each of those as a
// fallback too, since the CPU lays them again; they stay counted as laid on the GPU.
TEST_F(USDTexturePaintPart1, PenStrokesTheGpuLaidCountAsFallbacksWhenTheStrokeFallsBack)
{
    if (!gpuActive()) {
        return;
    }
#ifdef NATRON_HAVE_GPU
    struct Restore {
        ~Restore() { gpu::GpuTexelPaint::setBudgetForTests(0); }
    } restore;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    const int penStrokes = 3;

    const TexturePaintBase::PaintPhaseStats before = TexturePaintBase::getPaintPhaseStats();
    RotoStrokeItemPtr multi = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "multi", kRedU, 0.5);
    setColor(multi, 1., 0., 0.);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);
    for (int i = 1; i < penStrokes; ++i) {
        addPenStroke(paint, multi, kRedU + 0.02 * i, 0.5);
        endStroke(paint);
        awaitDirectCatchUp(paint, session);
    }
    const TexturePaintBase::PaintPhaseStats laid = TexturePaintBase::getPaintPhaseStats();
    ASSERT_EQ(before.gpuDabStrokes + penStrokes, laid.gpuDabStrokes);
    ASSERT_EQ(fallbacksOf(before), fallbacksOf(laid));

    gpu::GpuTexelPaint::setBudgetForTests(1);
    addPenStroke(paint, multi, kRedU + 0.02 * penStrokes, 0.5);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);
    const TexturePaintBase::PaintPhaseStats after = TexturePaintBase::getPaintPhaseStats();
    EXPECT_EQ(laid.gpuDabStrokes, after.gpuDabStrokes);
    EXPECT_EQ(fallbacksOf(laid, "out of device memory") + penStrokes + 1, fallbacksOf(after, "out of device memory"));
    EXPECT_EQ(fallbacksOf(laid) + penStrokes + 1, fallbacksOf(after));
#endif
}

// A stroke that draws nothing for a while, then draws again, does not count its pen strokes again.
TEST_F(USDTexturePaintPart2, AStrokeDrawingAgainDoesNotCountItsPenStrokesTwice)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    RotoStrokeItemPtr multi = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "multi", kRedU, 0.5);
    setColor(multi, 1., 0., 0.);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);
    addPenStroke(paint, multi, kRedU + 0.02, 0.5);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);

    const TexturePaintBase::PaintPhaseStats laid = TexturePaintBase::getPaintPhaseStats();
    const double spacing = multi->getBrushSpacingKnob()->getValue();
    // A spacing of 0 draws nothing.
    multi->getBrushSpacingKnob()->setValue(0.);
    paint->getRotoContext()->refreshRotoPaintTree();
    endStroke(paint);
    awaitDirectCatchUp(paint, session);
    multi->getBrushSpacingKnob()->setValue(spacing);
    paint->getRotoContext()->refreshRotoPaintTree();
    endStroke(paint);
    awaitDirectCatchUp(paint, session);
    const TexturePaintBase::PaintPhaseStats after = TexturePaintBase::getPaintPhaseStats();
    EXPECT_EQ(laid.gpuDabStrokes, after.gpuDabStrokes);
    EXPECT_EQ(fallbacksOf(laid), fallbacksOf(after));
}

TEST_F(USDTexturePaintPart3, PaintMemoryHoldsPagesVersionsAndJournalsToOneBudget)
{
    struct Restore {
        ~Restore()
        {
            PaintMemory::setLimitBytes(0);
            LiveTextureStore::instance().clear();
        }
    } restore;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    LiveTextureStore& store = LiveTextureStore::instance();
    store.clear();
    const auto stroke = [&](int i) {
        setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "stroke" + std::to_string(i), kRedU, 0.5), 1., 0., 0.);
        endStroke(paint);
        awaitDirectCatchUp(paint, session);
        EXPECT_TRUE(pumpUntil([&]() { return TexturePaintBase::getPaintMemoryStats().directBusy == 0; }, 30000));
    };

    stroke(0);
    stroke(1);
    const quint64 earlierJournals = TexturePaintBase::getPaintMemoryStats().journalBytes;
    stroke(2);
    const quint64 strokeJournal = TexturePaintBase::getPaintMemoryStats().journalBytes - earlierJournals;
    ASSERT_GT(strokeJournal, (quint64)TexelPages::kPageBytes) << "a stroke over paint journals the pages it covers";

    // Room for four strokes' journals, so the ones after push the oldest out.
    const std::size_t limit = std::max<std::size_t>((std::size_t)strokeJournal * 4, TexelPages::kPageBytes * 64);
    PaintMemory::setLimitBytes(limit);
    EXPECT_EQ(limit, PaintMemory::limitBytes());
    EXPECT_LE(PaintMemory::residentBytes(), limit);
    for (int i = 3; i < 11; ++i) {
        stroke(i);
        EXPECT_LE(PaintMemory::residentBytes(), limit) << "after stroke " << i;
    }
    const TexturePaintBase::PaintMemoryStats painted = TexturePaintBase::getPaintMemoryStats();
    EXPECT_EQ((quint64)limit, painted.journalBudgetBytes);
    EXPECT_LE(painted.journalBytes, (quint64)limit) << "the oldest journals went";
    EXPECT_GT(painted.journalBytes, 0u);
    ASSERT_GT(PaintMemory::pageBytes(), (std::size_t)TexelPages::kPageBytes);

    // Versions each a quarter of the budget, all used after every page: the pages spill before
    // any version goes, then the oldest versions go.
    const int side = std::max(1, (int)std::sqrt((double)(limit / 4) / (4. * sizeof(float))));
    std::vector<std::string> uris;
    std::size_t versionBytes = 0;
    for (int i = 0; i < 8; ++i) {
        const std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(side, side);
        ASSERT_TRUE(bool(buffer));
        versionBytes = buffer->getByteSize();
        uris.push_back("natron://paintMemoryTest/rgba?v=" + std::to_string(i));
        store.insert(uris.back(), buffer);
        EXPECT_LE(PaintMemory::residentBytes(), limit) << "after version " << i;
    }
    EXPECT_TRUE(store.contains(uris.back()));
    EXPECT_FALSE(store.contains(uris.front()));
    EXPECT_GT(store.getByteSize() + PaintMemory::pageBytes() + versionBytes, limit) << "no more went than had to";
    EXPECT_GE(store.getByteSize(), 2 * versionBytes) << "versions went only once the pages had spilled";
    EXPECT_LE(PaintMemory::pageBytes(), (std::size_t)TexelPages::kPageBytes);
    EXPECT_GT(TexturePaintBase::getPaintMemoryStats().pagesSpilledBytes, 0u);

    // The paint is all still there, read back from its spill files.
    ASSERT_TRUE(bool(renderTile(paint)));
    EXPECT_LE(PaintMemory::residentBytes(), limit);
}

TEST_F(USDTexturePaintPart4, AStaleDirectRenderPaintsApartAndLeavesTheBakersTexelsAlone)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    // The baker takes only the edits this test hands it.
    effect->setDirectCatchUpForTesting(false);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "first", kRedU, 0.5), 0., 1., 0.);
    const std::vector<float> previous = tileTexels(renderTile(paint));
    EXPECT_GT(effect->getDirectPrivateReplayCount(), 0u) << "nothing was published yet";

    RotoStrokeItemPtr stroke = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "second", kRedU + 0.02, 0.5);
    setColor(stroke, 1., 0., 1.);
    RotoCurveInteractPtr interact = RotoCurveInteract::create(effect);
    ASSERT_TRUE(bool(interact));
    AddStrokeUndoCommand command(interact, stroke);
    command.redo();
    catchUpDirect(paint, session);
    appPTR->clearAllCaches();
    const std::vector<float> painted = tileTexels(renderTile(paint));
    ASSERT_GT(countDifferences(previous, painted, 0.f), 0u);
    const quint64 replays = effect->getDirectReplayCount();
    quint64 privateReplays = effect->getDirectPrivateReplayCount();

    // Nothing has the baker take the undo: the render finds the published texels stale.
    command.undo();
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(previous, tileTexels(renderTile(paint)), 0.f)) << "painted apart";
    EXPECT_EQ(privateReplays + 1, effect->getDirectPrivateReplayCount());
    privateReplays = effect->getDirectPrivateReplayCount();
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(previous, tileTexels(renderTile(paint)), 0.f)) << "published for the next render";
    EXPECT_EQ(privateReplays, effect->getDirectPrivateReplayCount());

    // The baker's own texels still hold both strokes: the redo needs neither a journal nor a replay.
    command.redo();
    catchUpDirect(paint, session);
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(painted, tileTexels(renderTile(paint)), 0.f)) << "redone";
    EXPECT_EQ(replays, effect->getDirectReplayCount());
    EXPECT_EQ(privateReplays, effect->getDirectPrivateReplayCount());
    effect->setDirectCatchUpForTesting(true);
}

namespace {
bool
paintIdleKnob(const NodePtr& paint)
{
    const KnobBoolPtr idle = getKnob<KnobBool>(paint, kUSDTexturePaintParamPaintIdle);

    return idle && idle->getValue();
}

bool
paintSyncedKnob(const NodePtr& paint)
{
    const KnobBoolPtr synced = getKnob<KnobBool>(paint, kUSDTexturePaintParamPaintSynced);

    return synced && synced->getValue();
}

// Runs the main thread's event loop for ms.
void
pumpFor(int ms)
{
    (void)pumpUntil([]() { return false; }, ms);
}

// Holds every Direct paint on the baker until released, then fails the next `failures` of them.
struct DirectPaintGate {
    std::atomic<int> entered { 0 };
    std::atomic<bool> released { false };
    std::atomic<int> failures { 0 };
    std::string error;

    static std::function<bool(std::string*)> hook(const std::shared_ptr<DirectPaintGate>& gate)
    {
        return [gate](std::string* message) -> bool {
            ++gate->entered;
            // Bounded, so that a failed test never leaves the baker held.
            const Clock::time_point deadline = Clock::now() + std::chrono::seconds(30);
            while (!gate->released.load() && (Clock::now() < deadline)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (gate->failures.fetch_sub(1) > 0) {
                *message = gate->error;

                return false;
            }
            gate->failures = 0;

            return true;
        };
    }
};
} // anon namespace

namespace {
// Never runs the event loop, so nothing queued to the main thread runs meanwhile.
bool
waitWithoutEvents(const std::function<bool()>& done,
                  int timeoutMs)
{
    const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!done()) {
        if (Clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    return true;
}
} // anon namespace

TEST_F(USDTexturePaintPart1, AMoveAfterTheLastPaintFinishedIsPaintedWithoutTheMainThread)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));
    const std::vector<float> before = tileTexels(renderTile(paint));

    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    const quint64 dabsBefore = effect->getDirectDabsLaidCount();
    ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., time));
    ASSERT_TRUE(effect->isStrokeFrozen());
    ASSERT_TRUE(waitWithoutEvents([&]() { return effect->getDirectDabsLaidCount() > dabsBefore; }, 30000)) << "the pen-down's paint";
    // A move settles only the segment before it, so the first one lays no dab and each after it does.
    EXPECT_TRUE(view->penMotion(kRedU + 0.02, 0.5, 1., 2.));
    ASSERT_TRUE(waitWithoutEvents([&]() { return effect->isDirectPaintAwaitingPen(); }, 30000)) << "the first move's paint";
    EXPECT_FALSE(effect->isBaking()) << "a held pen is no bake";
    // Long enough for a paint's completion to have been queued, had it ended.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    for (int i = 2; i <= 4; ++i) {
        const quint64 dabs = effect->getDirectDabsLaidCount();
        EXPECT_TRUE(view->penMotion(kRedU + 0.02 * i, 0.5, 1., 1. + i));
        EXPECT_TRUE(waitWithoutEvents([&]() { return effect->getDirectDabsLaidCount() > dabs; }, 10000))
            << "move " << i << " waits on no completion running on the main thread";
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    EXPECT_TRUE(view->penUp());
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking() && !effect->getPaintInteract()->isPaintStrokePending(); }, 30000));
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));
    EXPECT_FALSE(effect->isStrokeFrozen()) << "the pen-up landed the stroke";
    EXPECT_GT(countDifferences(before, tileTexels(renderTile(paint)), 0.f), 0u);
}

TEST_F(USDTexturePaintPart2, AnAbortEndsAnInStrokePaintWaitingForThePen)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));

    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    const quint64 dabsBefore = effect->getDirectDabsLaidCount();
    ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., time));
    ASSERT_TRUE(waitWithoutEvents([&]() { return effect->getDirectDabsLaidCount() > dabsBefore; }, 30000));
    ASSERT_TRUE(waitWithoutEvents([&]() { return effect->isDirectPaintAwaitingPen(); }, 30000)) << "the in-stroke paint waits for the pen";

    const Clock::time_point stopAt = Clock::now();
    paint->deactivate(NodesList(), true, false, true, false);
    EXPECT_FALSE(effect->isDirectPaintAwaitingPen());
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 5000));
    EXPECT_LT(millisSince(stopAt), 1000L) << "the waiting paint gives up at once";
    paint->activate(NodesList(), true, false);
    // The stroke stays open on the view until its pen lifts, and the idle waits for that.
    EXPECT_TRUE(view->penUp());
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking() && !effect->getPaintInteract()->isPaintStrokePending(); }, 30000));
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));
}

TEST_F(USDTexturePaintPart3, PaintIdleWaitsForTheDirectPaintAndTheCatchUpOfStrokesQueuedBehindIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(bool(getKnob<KnobBool>(paint, kUSDTexturePaintParamPaintIdle)));
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "first", kRedU, 0.5), 0., 1., 0.);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));
    EXPECT_TRUE(effect->isPaintIdle());
    const std::vector<float> previous = tileTexels(renderTile(paint));

    const std::shared_ptr<DirectPaintGate> gate = std::make_shared<DirectPaintGate>();
    effect->setDirectPaintHookForTesting(DirectPaintGate::hook(gate));
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "second", kRedU + 0.02, 0.5), 1., 0., 1.);
    endStroke(paint);
    EXPECT_FALSE(paintIdleKnob(paint)) << "the edit has a catch-up to run";
    EXPECT_TRUE(pumpUntil([&]() { return gate->entered.load() > 0; }, 30000));
    EXPECT_TRUE(effect->isBaking());
    EXPECT_FALSE(effect->isPaintIdle()) << "a paint is running";

    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "third", kRedU + 0.04, 0.5), 0., 0., 1.);
    endStroke(paint);
    pumpFor(200);
    EXPECT_FALSE(effect->isPaintIdle());
    EXPECT_FALSE(paintIdleKnob(paint));
    EXPECT_FALSE(effect->isDirectSessionPublished(session, time, ViewIdx(0))) << "the third stroke's catch-up was turned away";

    // The held paint reads the session's strokes only once released, so it may paint the third
    // stroke itself rather than leave it to a second paint: the published strokes are checked,
    // not how many paints ran.
    gate->released = true;
    bool publishedWhenIdle = false;
    const std::function<bool()> idleNoted = [&]() {
        if (!paintIdleKnob(paint)) {
            return false;
        }
        publishedWhenIdle = !effect->isBaking() && effect->isDirectSessionPublished(session, time, ViewIdx(0));

        return true;
    };
    EXPECT_TRUE(pumpUntil(idleNoted, 30000));
    EXPECT_TRUE(publishedWhenIdle) << "idle only once the third stroke is painted too";
    EXPECT_TRUE(effect->isPaintIdle());
    appPTR->clearAllCaches();
    const quint64 privateReplays = effect->getDirectPrivateReplayCount();
    EXPECT_GT(countDifferences(previous, tileTexels(renderTile(paint)), 0.f), 0u);
    EXPECT_EQ(privateReplays, effect->getDirectPrivateReplayCount()) << "the render reads what the baker published";

    // A Buffer session's bake.
    RotoLayerPtr buffer = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(buffer));
    USDTexturePaint::setSessionPaintModel(buffer, USDTexturePaint::ePaintModelBuffer);
    setColor(addBrushStroke(paint, buffer, eRotoStrokeTypeSolid, "buffered", kRedU, 0.5), 1., 0., 0.);
    ASSERT_TRUE(effect->enqueueSessionBake(buffer, time, ViewIdx(0)));
    EXPECT_FALSE(paintIdleKnob(paint)) << "a bake is queued";
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 60000));
    EXPECT_FALSE(effect->isBaking());
    EXPECT_FALSE(effect->isSessionBakePending(buffer));
    effect->setDirectPaintHookForTesting(nullptr);
}

TEST_F(USDTexturePaintPart4, PaintIdleIsSetInTheTurnTheLastBakeCompletes)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(bool(getKnob<KnobBool>(paint, kUSDTexturePaintParamPaintIdle)));
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    RotoLayerPtr buffer = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(buffer));
    USDTexturePaint::setSessionPaintModel(buffer, USDTexturePaint::ePaintModelBuffer);
    setColor(addBrushStroke(paint, buffer, eRotoStrokeTypeSolid, "buffered", kRedU, 0.5), 1., 0., 0.);
    ASSERT_TRUE(effect->enqueueSessionBake(buffer, time, ViewIdx(0)));
    EXPECT_FALSE(paintIdleKnob(paint)) << "a bake is queued";

    // Checked after every event-loop turn, so that the 50 ms poll cannot account for it.
    bool idleOnFirstTurn = false;
    EXPECT_TRUE(pumpUntil([&]() {
        if (effect->isBaking() || effect->isSessionBakePending(buffer)) {
            return false;
        }
        idleOnFirstTurn = paintIdleKnob(paint);

        return true;
    },
                          60000));
    EXPECT_TRUE(idleOnFirstTurn) << "paintIdle trailed the last completion";
}

TEST_F(USDTexturePaintPart1, PaintIdleWaitsForAnOpenPenStroke)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));

    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., time));
    EXPECT_TRUE(view->penMotion(kRedU + 0.02, 0.5, 1., 2.));
    pumpFor(300);
    EXPECT_FALSE(effect->isPaintIdle()) << "the stroke is open";
    EXPECT_FALSE(paintIdleKnob(paint));

    EXPECT_TRUE(view->penUp());
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));
    EXPECT_FALSE(effect->getPaintInteract()->isPaintStrokePending());
    EXPECT_FALSE(effect->isBaking());
    const std::list<RotoLayerPtr> sessions = effect->getSessions();
    ASSERT_FALSE(sessions.empty());
    EXPECT_TRUE(effect->isDirectSessionPublished(sessions.back(), time, ViewIdx(0)));
}

TEST_F(USDTexturePaintPart2, AFailedDirectPaintCatchesUpTheStrokesReplayedWhileItRan)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "first", kRedU, 0.5), 0., 1., 0.);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);

    // The next paint fails as a cancelled one does, with no error.
    const std::shared_ptr<DirectPaintGate> gate = std::make_shared<DirectPaintGate>();
    gate->failures = 1;
    effect->setDirectPaintHookForTesting(DirectPaintGate::hook(gate));
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "second", kRedU + 0.02, 0.5), 1., 0., 1.);
    endStroke(paint);
    ASSERT_TRUE(pumpUntil([&]() { return gate->entered.load() > 0; }, 30000));

    // An undo and redo of a stroke while it runs, which replays the session's strokes.
    RotoStrokeItemPtr third = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "third", kRedU + 0.04, 0.5);
    setColor(third, 0., 0., 1.);
    endStroke(paint);
    RotoCurveInteractPtr interact = RotoCurveInteract::create(effect);
    ASSERT_TRUE(bool(interact));
    AddStrokeUndoCommand command(interact, third);
    command.redo();
    command.undo();
    command.redo();
    pumpFor(200);
    EXPECT_FALSE(effect->isDirectSessionPublished(session, time, ViewIdx(0)));

    gate->released = true;
    EXPECT_TRUE(pumpUntil([&]() { return gate->entered.load() >= 2 && !effect->isBaking() && effect->isDirectSessionPublished(session, time, ViewIdx(0)); }, 30000))
        << "the strokes replayed during the failed paint are painted without a further edit";
    // The undo step froze the stroke, so on a device the catch-up's pages wait for a pen-up sync,
    // and a render on the main thread lays the strokes itself rather than wait for it to land.
    EXPECT_TRUE(pumpUntil([&]() { return paintSyncedKnob(paint) && !effect->isBaking() && effect->isDirectSessionPublished(session, time, ViewIdx(0)); }, 60000));
    EXPECT_TRUE(paintIdleKnob(paint));
    appPTR->clearAllCaches();
    const quint64 privateReplays = effect->getDirectPrivateReplayCount();
    EXPECT_TRUE(bool(renderTile(paint)));
    EXPECT_EQ(privateReplays, effect->getDirectPrivateReplayCount()) << "the render reads what the baker published";
    effect->setDirectPaintHookForTesting(nullptr);
}

TEST_F(USDTexturePaintPart3, ADirectPaintThatKeepsFailingIsNotRetriedWithoutAnEdit)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();

    const std::shared_ptr<DirectPaintGate> gate = std::make_shared<DirectPaintGate>();
    gate->released = true;
    gate->failures = 1000000;
    gate->error = "the paint failed";
    effect->setDirectPaintHookForTesting(DirectPaintGate::hook(gate));
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "first", kRedU, 0.5), 0., 1., 0.);
    endStroke(paint);
    EXPECT_TRUE(pumpUntil([&]() { return gate->entered.load() > 0 && !effect->isBaking(); }, 30000));
    pumpFor(300);
    const int attempts = gate->entered.load();
    pumpFor(500);
    EXPECT_EQ(attempts, gate->entered.load()) << "the failure is not retried on its own";
    EXPECT_LE(attempts, 2);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000)) << "nothing is left to do";
    EXPECT_FALSE(effect->isDirectSessionPublished(session, time, ViewIdx(0)));
    QString message;
    int type = -1;
    paint->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("the paint failed"))) << message.toStdString();

    // The next edit paints again.
    gate->failures = 0;
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "second", kRedU + 0.02, 0.5), 1., 0., 1.);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);
    effect->setDirectPaintHookForTesting(nullptr);
}

TEST_F(USDTexturePaintPart4, PaintIdleSettlesAfterUndoingADeleteMidDirectPaint)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));

    const std::shared_ptr<DirectPaintGate> gate = std::make_shared<DirectPaintGate>();
    effect->setDirectPaintHookForTesting(DirectPaintGate::hook(gate));
    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., time));
    EXPECT_TRUE(pumpUntil([&]() { return gate->entered.load() > 0; }, 30000));
    // Requested while the first paint is held, so they wait for it.
    for (int i = 1; i <= 5; ++i) {
        EXPECT_TRUE(view->penMotion(kRedU + 0.01 * i, 0.5, 1., 1. + i));
    }
    EXPECT_TRUE(view->penUp());
    EXPECT_FALSE(effect->isPaintIdle());

    paint->deactivate(NodesList(), true, false, true, false);
    gate->released = true;
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 30000));
    pumpFor(200);
    paint->activate(NodesList(), true, false);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000)) << "the dropped paint leaves nothing pending";
    EXPECT_TRUE(effect->isPaintIdle());
    effect->setDirectPaintHookForTesting(nullptr);
}

TEST_F(USDTexturePaintPart1, PaintIdleClearsAsAFrameChangeQueuesACatchUp)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    // Left unpainted, so that the frame change has a catch-up to run.
    effect->setDirectCatchUpForTesting(false);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "first", kRedU, 0.5), 0., 1., 0.);
    endStroke(paint);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));
    EXPECT_FALSE(effect->isDirectSessionPublished(session, time, ViewIdx(0)));

    effect->setDirectCatchUpForTesting(true);
    effect->refreshAfterTimeChange(false, time);
    EXPECT_FALSE(paintIdleKnob(paint)) << "the catch-up is queued";
    EXPECT_FALSE(effect->isPaintIdle());
    bool publishedWhenIdle = false;
    const std::function<bool()> idleNoted = [&]() {
        if (!paintIdleKnob(paint)) {
            return false;
        }
        publishedWhenIdle = !effect->isBaking() && effect->isDirectSessionPublished(session, time, ViewIdx(0));

        return true;
    };
    EXPECT_TRUE(pumpUntil(idleNoted, 30000));
    EXPECT_TRUE(publishedWhenIdle) << "idle only once the catch-up landed";
}

TEST_F(USDTexturePaintPart2, DeletingTheNodeMidDirectStrokeIsSafe)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    ASSERT_TRUE(bool(renderTile(paint)));

    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., time));
    for (int i = 1; i <= 10; ++i) {
        EXPECT_TRUE(view->penMotion(kRedU + 0.01 * i, 0.5, 1., 1. + i));
    }

    const Clock::time_point start = Clock::now();
    paint->destroyNode(false, false);
    view = nullptr;
    effect = nullptr;
    paint.reset();
    for (int i = 0; i < 200; ++i) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    EXPECT_LT(millisSince(start), 10000);
}

TEST_F(USDTexturePaintPart3, ViewShowsTheBakedBase)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const float left[3] = { 0.25f, 0.5f, 0.75f };
    const float right[3] = { 0.75f, 0.5f, 0.25f };
    writeSplitTexture((dir.path() + QString::fromUtf8("/tex.exr")).toStdString(), left, right);
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, kTexturedQuad, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    (void)setBakeInputsPath(paint, dir);
    (void)setBakeOutputPath(paint, dir);
    std::vector<std::string> files;
    std::string warning;
    ASSERT_TRUE(bake(paint, &files, &warning));

    // The quad spans u in [1/6, 5/6], so u = 0.35 lies on its left half and u = 0.65 on its right.
    USDTexturePaint::SessionBuffer buffer;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &buffer));
    expectColor(pixelAt(buffer, 0.35, 0.5), left[0], left[1], left[2], 1.f, "the baked texture's left half");
    expectColor(pixelAt(buffer, 0.65, 0.5), right[0], right[1], right[2], 1.f, "the baked texture's right half");

    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", 0.35, 0.5), 0., 1., 0.);
    ASSERT_TRUE(bool(bakeOutput(paint, &files)));
    RotoLayerPtr next = getUSDTexturePaint(paint)->addSession(viewCamera());
    ASSERT_TRUE(bool(next));
    ASSERT_TRUE(render(paint, next, ImageLayerDesc::getRGBAComponents(), &buffer));
    expectColor(pixelAt(buffer, 0.35, 0.5), 0.f, 1.f, 0.f, 1.f, "the baked output under the stroke");
    expectColor(pixelAt(buffer, 0.65, 0.5), right[0], right[1], right[2], 1.f, "the baked output away from it");
}

TEST_F(USDTexturePaintPart4, QueuedSessionBakesFinishInOrder)
{
    USDTexturePaintBaker baker;
    std::mutex mutex;
    std::vector<int> worked;
    std::vector<int> landed;

    for (int i = 0; i < 3; ++i) {
        USDTexturePaintBaker::Bake bake;
        bake.label = QString::number(i);
        bake.work = [&, i](USDTexturePaintBaker::Context& context) {
            // Later bakes are quicker, so that only the queue keeps them in order.
            QThread::msleep(60 - 20 * i);
            context.progress(1., QString::number(i));
            std::lock_guard<std::mutex> lock(mutex);
            worked.push_back(i);

            return true;
        };
        bake.completion = [&, i](bool ok) {
            EXPECT_TRUE(ok);
            std::lock_guard<std::mutex> lock(mutex);
            landed.push_back(i);
        };
        ASSERT_TRUE(baker.enqueue(bake));
    }
    EXPECT_TRUE(baker.isBaking());
    ASSERT_TRUE(pumpUntil([&]() { return !baker.isBaking(); }, 10000));
    EXPECT_EQ((std::vector<int> { 0, 1, 2 }), worked);
    EXPECT_EQ((std::vector<int> { 0, 1, 2 }), landed);
    EXPECT_EQ(3u, baker.getGeneration());
    baker.stop();
}

TEST_F(USDTexturePaintPart1, EnqueueingABakeNeverBlocksTheMainThread)
{
    USDTexturePaintBaker baker;
    std::atomic<bool> release(false);
    long slowest = 0;

    for (int i = 0; i < 5; ++i) {
        USDTexturePaintBaker::Bake bake;
        bake.work = [&](USDTexturePaintBaker::Context& context) {
            while (!release.load() && !context.cancelled()) {
                QThread::msleep(2);
            }

            return true;
        };
        const Clock::time_point start = Clock::now();
        ASSERT_TRUE(baker.enqueue(bake));
        slowest = std::max(slowest, millisSince(start));
    }
    EXPECT_LT(slowest, 50);
    EXPECT_EQ(5, baker.getPendingCount());
    release = true;
    ASSERT_TRUE(pumpUntil([&]() { return !baker.isBaking(); }, 10000));
    baker.stop();
}

TEST_F(USDTexturePaintPart2, StoppingTheBakerCancelsTheRunningBakeAndDropsTheRest)
{
    USDTexturePaintBaker baker;
    std::atomic<bool> started(false);
    std::atomic<bool> sawCancel(false);
    std::atomic<int> completions(0);

    for (int i = 0; i < 3; ++i) {
        USDTexturePaintBaker::Bake bake;
        bake.work = [&](USDTexturePaintBaker::Context& context) {
            started = true;
            while (!context.cancelled()) {
                QThread::msleep(2);
            }
            sawCancel = true;

            return false;
        };
        bake.completion = [&](bool) { ++completions; };
        ASSERT_TRUE(baker.enqueue(bake));
    }
    ASSERT_TRUE(pumpUntil([&]() { return started.load(); }, 10000));
    const Clock::time_point start = Clock::now();
    baker.stop();
    EXPECT_LT(millisSince(start), 2000);
    EXPECT_TRUE(sawCancel.load());
    EXPECT_FALSE(baker.isBaking());
    QCoreApplication::processEvents();
    EXPECT_EQ(0, completions.load());
}

TEST_F(USDTexturePaintPart3, DeletingTheNodeMidBakeCancelsItCleanly)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(node));
    USDTexturePaint* effect = getUSDTexturePaint(node);
    ASSERT_TRUE(effect != nullptr);
    std::atomic<bool> started(false);
    std::atomic<bool> exited(false);
    std::atomic<int> completions(0);
    USDTexturePaintBaker::Bake bake;
    bake.work = [&](USDTexturePaintBaker::Context& context) {
        started = true;
        while (!context.cancelled()) {
            QThread::msleep(2);
        }
        exited = true;

        return false;
    };
    bake.completion = [&](bool) { ++completions; };
    ASSERT_TRUE(effect->getBaker()->enqueue(bake));
    ASSERT_TRUE(effect->getBaker()->enqueue(bake));
    ASSERT_TRUE(pumpUntil([&]() { return started.load(); }, 10000));

    // A non-blocking destroy, as the node graph's delete makes, quits the node's processing from a
    // watcher thread and finishes the teardown back on the main thread.
    const Clock::time_point start = Clock::now();
    node->destroyNode(false, false);
    effect = nullptr;
    node.reset();
    EXPECT_TRUE(pumpUntil([&]() { return exited.load(); }, 5000));
    EXPECT_LT(millisSince(start), 5000);
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
    }
    EXPECT_EQ(0, completions.load());
}

TEST_F(USDTexturePaintPart4, SessionBakeLandsAndBumpsTheGeneration)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "bake", kRedU, 0.5), 0., 1., 0.);

    KnobIntPtr generation = getKnob<KnobInt>(paint, kUSDTexturePaintParamBakeGeneration);
    ASSERT_TRUE(bool(generation));
    const int before = generation->getValue();
    EXPECT_EQ(0u, effect->getBakeGeneration());
    const Clock::time_point start = Clock::now();
    ASSERT_TRUE(effect->enqueueSessionBake(session, 1., ViewIdx(0)));
    EXPECT_LT(millisSince(start), 50);
    EXPECT_TRUE(effect->isSessionBakePending(session));
    ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 60000));
    EXPECT_FALSE(effect->isSessionBakePending(session));
    EXPECT_EQ(1u, effect->getBakeGeneration());
    EXPECT_NE(before, generation->getValue());
    ASSERT_TRUE(bool(renderTile(paint)));
}

namespace {
// Makes stroke show at frames first to last of 1 to 9 only, through its Custom lifetime.
void
limitLifetime(const RotoStrokeItemPtr& stroke,
              int first,
              int last)
{
    KnobChoicePtr lifeTime = std::dynamic_pointer_cast<KnobChoice>(stroke->getKnobByName("lifeTime"));
    ASSERT_TRUE(bool(lifeTime));
    lifeTime->setValue(4);
    KnobBoolPtr activated = stroke->getActivatedKnob();
    for (int frame = 1; frame <= 9; ++frame) {
        activated->setValueAtTime(frame, (frame >= first) && (frame <= last), ViewSpec::all(), 0);
    }
}

void
setTextureMode(const NodePtr& paint,
               const char* id)
{
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamTextureMode)->setValueFromID(id, 0);
}

bool
touchesAnything(const NodePtr& paint,
                const RotoLayerPtr& session,
                double time)
{
    USDTexturePaint::SessionBuffer buffer;
    std::string error;

    EXPECT_TRUE(getUSDTexturePaint(paint)->renderSessionBuffer(session, ImageLayerDesc::getRGBAComponents(), time, ViewIdx(0), &buffer, &error)) << error;

    return std::find(buffer.touched.begin(), buffer.touched.end(), 1) != buffer.touched.end();
}

void
setProjectFrameRange(const NodePtr& node,
                     int first,
                     int last)
{
    KnobIntPtr range = std::dynamic_pointer_cast<KnobInt>(node->getApp()->getProject()->getKnobByName("frameRange"));

    ASSERT_TRUE(bool(range));
    range->setValue(first, ViewSpec::all(), 0);
    range->setValue(last, ViewSpec::all(), 1);
}

std::string
framePath(const QTemporaryDir& dir,
          int tile,
          int frame)
{
    return (dir.path() + QString::fromUtf8("/anim.%1.%2.exr").arg(tile).arg(frame, 4, 10, QLatin1Char('0'))).toStdString();
}
} // anonymous namespace

TEST_F(USDTexturePaintPart1, AnimatedStrokeShowsOnlyOnItsLifetimeFrames)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    setTextureMode(paint, "animated");
    limitLifetime(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "short", kRedU, 0.5), 5, 7);

    for (int frame = 1; frame <= 9; ++frame) {
        EXPECT_EQ((frame >= 5) && (frame <= 7), touchesAnything(paint, session, frame)) << "frame " << frame;
    }
}

TEST_F(USDTexturePaintPart2, AnimatedDirectStrokeShowsOnlyOnItsLifetimeFrames)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    setTextureMode(paint, "animated");
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    RotoStrokeItemPtr stroke = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "short", kRedU, 0.5);
    setColor(stroke, 0., 1., 0.);
    limitLifetime(stroke, 5, 7);

    const ImageLayerDesc rgba = ImageLayerDesc::getRGBAComponents();
    const auto expectFrame = [&](int frame) {
        appPTR->clearAllCaches();
        RectI rendered;
        const ImagePtr tile = renderNodeImage(paint, frame, ViewIdx(0), 0, RectI(0, 0, kSmallTile, kSmallTile), rgba, &rendered);
        ASSERT_TRUE(bool(tile)) << "frame " << frame;
        const BufferPixel texel = texelAt(tile, 0.5, 0.5);
        if ((frame >= 5) && (frame <= 7)) {
            expectColor(texel, 0.f, 1.f, 0.f, 1.f, "the stroke on its lifetime frame");
        } else {
            EXPECT_LT(texel.rgba[1], 0.5f) << "no stroke at frame " << frame;
        }
    };
    for (int frame = 1; frame <= 9; ++frame) {
        expectFrame(frame);
    }
    // Back and forth across the lifetime's edges, each frame keeps its own texels.
    for (int frame : { 6, 4, 7, 8, 5 }) {
        expectFrame(frame);
    }
}

TEST_F(USDTexturePaintPart3, ADisabledDirectStrokeLeavesTheTileAsItWasWithoutIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "kept", kRedU, 0.5), 0., 0., 1.);
    appPTR->clearAllCaches();
    const std::vector<float> without = tileTexels(renderTile(paint));

    RotoStrokeItemPtr stroke = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "toggled", kRedU + 0.02, 0.5);
    setColor(stroke, 0., 1., 0.);
    appPTR->clearAllCaches();
    const std::vector<float> with = tileTexels(renderTile(paint));
    ASSERT_GT(countDifferences(without, with, 0.f), 0u);

    stroke->setGloballyActivated(false, true);
    awaitDirectCatchUp(paint, session);
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(without, tileTexels(renderTile(paint)), 0.f)) << "disabled";

    stroke->setGloballyActivated(true, true);
    awaitDirectCatchUp(paint, session);
    appPTR->clearAllCaches();
    EXPECT_EQ(0u, countDifferences(with, tileTexels(renderTile(paint)), 0.f)) << "enabled again";
}

TEST_F(USDTexturePaintPart4, StaticModeIgnoresLifetimes)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    RotoStrokeItemPtr stroke = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "short", kRedU, 0.5);
    setColor(stroke, 0., 1., 0.);
    limitLifetime(stroke, 5, 7);

    for (int frame : { 1, 6, 9 }) {
        EXPECT_TRUE(touchesAnything(paint, session, frame)) << "frame " << frame;
    }
    RectI rendered;
    const ImagePtr atNine = renderNodeImage(paint, 9., ViewIdx(0), 0, RectI(0, 0, kSmallTile, kSmallTile), ImageLayerDesc::getRGBAComponents(), &rendered);
    expectColor(texelAt(renderTile(paint), 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the stroke at the project's first frame");
    expectColor(texelAt(atNine, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the stroke at another frame");
}

TEST_F(USDTexturePaintPart1, StaticTilesFollowTheProjectsFirstFrame)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    ASSERT_TRUE(bool(renderTile(paint)));

    // Clearing the image caches makes the render reach the node, which then finds its composed tiles.
    appPTR->clearAllCaches();
    int before = effect->getSessionRenderCount();
    ASSERT_TRUE(bool(renderTile(paint)));
    EXPECT_EQ(before, effect->getSessionRenderCount()) << "the composed tiles are reused";

    setProjectFrameRange(paint, 3, 9);
    appPTR->clearAllCaches();
    before = effect->getSessionRenderCount();
    ASSERT_TRUE(bool(renderTile(paint)));
    EXPECT_GT(effect->getSessionRenderCount(), before) << "a static texture is composed at the new first frame";
}

TEST_F(USDTexturePaintPart2, QuittingBackgroundWorkNeverWaitsForTheBake)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(node));
    USDTexturePaint* effect = getUSDTexturePaint(node);
    ASSERT_TRUE(effect != nullptr);
    std::atomic<bool> started(false);
    std::atomic<bool> release(false);
    std::atomic<bool> exited(false);
    std::atomic<int> completions(0);
    USDTexturePaintBaker::Bake bake;
    // Ignores cancellation, as a bake inside one long render does until that render returns.
    bake.work = [&](USDTexturePaintBaker::Context&) {
        started = true;
        while (!release.load()) {
            QThread::msleep(2);
        }
        exited = true;

        return false;
    };
    bake.completion = [&](bool) { ++completions; };
    ASSERT_TRUE(effect->getBaker()->enqueue(bake));
    ASSERT_TRUE(pumpUntil([&]() { return started.load(); }, 10000));

    const Clock::time_point start = Clock::now();
    effect->quitBackgroundWork(true);
    EXPECT_LT(millisSince(start), 100);
    EXPECT_FALSE(exited.load());

    release = true;
    EXPECT_TRUE(pumpUntil([&]() { return exited.load(); }, 5000));
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
    }
    EXPECT_EQ(0, completions.load());
}

TEST_F(USDTexturePaintPart3, RetiringABakerReturnsAtOnceAndDeletesItLater)
{
    std::unique_ptr<USDTexturePaintBaker> baker(new USDTexturePaintBaker());
    std::atomic<bool> started(false);
    std::atomic<bool> release(false);
    std::atomic<bool> exited(false);
    std::atomic<int> completions(0);
    USDTexturePaintBaker::Bake bake;
    bake.work = [&](USDTexturePaintBaker::Context&) {
        started = true;
        while (!release.load()) {
            QThread::msleep(2);
        }
        exited = true;

        return false;
    };
    bake.completion = [&](bool) { ++completions; };
    ASSERT_TRUE(baker->enqueue(bake));
    ASSERT_TRUE(pumpUntil([&]() { return started.load(); }, 10000));

    QPointer<USDTexturePaintBaker> watched(baker.get());
    const Clock::time_point start = Clock::now();
    USDTexturePaintBaker::retire(std::move(baker));
    EXPECT_LT(millisSince(start), 100);
    EXPECT_FALSE(watched.isNull()) << "a baker whose thread still runs is not deleted yet";

    release = true;
    // processEvents() alone leaves deferred deletes posted at this loop level pending.
    EXPECT_TRUE(pumpUntil([&]() {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        return watched.isNull();
    },
                          5000));
    EXPECT_TRUE(exited.load());
    EXPECT_EQ(0, completions.load());
}

TEST_F(USDTexturePaintPart4, AnAbortedSessionRenderFailsWithoutAnError)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    NodePtr viewNode = effect->getSessionView(session);
    ASSERT_TRUE(bool(viewNode));

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    abortInfo->setAborted();
    USDTexturePaint::SessionBuffer buffer;
    std::string error;
    EXPECT_FALSE(effect->renderSessionBufferFrom(viewNode, session, ImageLayerDesc::getRGBAComponents(), 1., ViewIdx(0), &buffer, &error, abortInfo));
    EXPECT_TRUE(error.empty()) << error;

    USDTexturePaint::SessionBuffer live;
    error.clear();
    EXPECT_TRUE(effect->renderSessionBufferFrom(viewNode, session, ImageLayerDesc::getRGBAComponents(), 1., ViewIdx(0), &live, &error, AbortableRenderInfo::create(true, 0))) << error;
    EXPECT_FALSE(live.rgba.empty());
}

namespace {
// A stroke still being drawn: its first two points across (u, v), the pen not yet lifted.
RotoStrokeItemPtr
beginLiveStroke(const NodePtr& paint,
                const RotoLayerPtr& session,
                RotoStrokeType type,
                const std::string& name,
                double u,
                double v)
{
    RotoContextPtr context = paint->getRotoContext();
    RotoStrokeItemPtr stroke(new RotoStrokeItem(type, context, name, RotoLayerPtr()));

    stroke->createNodes();
    context->addItem(session, 0, stroke, RotoItem::eSelectionReasonOther);
    KnobChoicePtr lifeTime = std::dynamic_pointer_cast<KnobChoice>(stroke->getKnobByName("lifeTime"));
    if (lifeTime) {
        lifeTime->setValue(0);
    }
    stroke->getBrushSizeKnob()->setValue(200.);
    stroke->getBrushHardnessKnob()->setValue(1.);
    double x = 0.;
    double y = 0.;
    USDTexturePaintView::viewToPaintSpace(viewCamera().aspect, u, v, &x, &y);
    stroke->appendPoint(true, RotoPoint(x, y, 1., 1.));
    stroke->appendPoint(false, RotoPoint(x + 8., y + 2., 0.8, 2.));
    context->refreshRotoPaintTree();

    return stroke;
}

// Appends the pen's next point at (u, v).
void
movePen(const RotoStrokeItemPtr& stroke,
        double u,
        double v,
        double pressure,
        double timestamp)
{
    double x = 0.;
    double y = 0.;

    USDTexturePaintView::viewToPaintSpace(viewCamera().aspect, u, v, &x, &y);
    stroke->appendPoint(false, RotoPoint(x, y, pressure, timestamp));
}

void
expectSameBuffer(const USDTexturePaint::SessionBuffer& incremental,
                 const USDTexturePaint::SessionBuffer& whole)
{
    ASSERT_EQ(whole.width, incremental.width);
    ASSERT_EQ(whole.height, incremental.height);
    ASSERT_EQ(whole.rgba.size(), incremental.rgba.size());
    ASSERT_EQ(whole.touched.size(), incremental.touched.size());
    ASSERT_EQ(whole.paint.size(), incremental.paint.size());
    EXPECT_EQ(whole.alone, incremental.alone);
    std::size_t rgbaOff = 0;
    for (std::size_t i = 0; i < whole.rgba.size(); ++i) {
        if (std::fabs(whole.rgba[i] - incremental.rgba[i]) > 1e-4f) {
            ++rgbaOff;
        }
    }
    EXPECT_EQ(0u, rgbaOff) << "rgba values off the full render";
    std::size_t touchedOff = 0;
    for (std::size_t i = 0; i < whole.touched.size(); ++i) {
        if (whole.touched[i] != incremental.touched[i]) {
            ++touchedOff;
        }
    }
    EXPECT_EQ(0u, touchedOff) << "touched pixels off the full render";
    std::size_t paintOff = 0;
    for (std::size_t i = 0; i < whole.paint.size(); ++i) {
        if (std::fabs(whole.paint[i] - incremental.paint[i]) > 1e-4f) {
            ++paintOff;
        }
    }
    EXPECT_EQ(0u, paintOff) << "paint values off the full render";
    ASSERT_EQ(whole.erase.size(), incremental.erase.size());
    std::size_t eraseOff = 0;
    for (std::size_t i = 0; i < whole.erase.size(); ++i) {
        if (std::fabs(whole.erase[i] - incremental.erase[i]) > 1e-4f) {
            ++eraseOff;
        }
    }
    EXPECT_EQ(0u, eraseOff) << "eraser coverage off the full render";
}
} // anonymous namespace

TEST_F(USDTexturePaintPart1, IncrementalSessionBufferMatchesAFullRenderOfTheSameStrokes)
{
    // A solid brush paints alone; a clone of the foreground reads the view under it.
    for (int kind = 0; kind < 2; ++kind) {
        SCOPED_TRACE(kind == 0 ? "solid" : "foreground clone");
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        RotoLayerPtr session;
        NodePtr paint = createPaintedQuads(dir, &session);
        ASSERT_TRUE(bool(paint));
        USDTexturePaint* effect = getUSDTexturePaint(paint);
        const RotoStrokeType type = (kind == 0) ? eRotoStrokeTypeSolid : eRotoStrokeTypeClone;
        // A clone at p shows the view at p - translate: blue over red.
        double redX = 0., blueX = 0., y = 0.;
        USDTexturePaintView::viewToPaintSpace(viewCamera().aspect, kRedU, 0.5, &redX, &y);
        USDTexturePaintView::viewToPaintSpace(viewCamera().aspect, kBlueU, 0.5, &blueX, &y);
        RotoStrokeItemPtr first = beginLiveStroke(paint, session, type, "first", 0.25, 0.5);
        if (kind == 0) {
            setColor(first, 0., 1., 0.);
        } else {
            first->getBrushSourceTypeKnob()->setValue(0);
            first->getBrushCloneTranslateKnob()->setValue(redX - blueX, ViewSpec::all(), 0);
            paint->getRotoContext()->refreshRotoPaintTree();
        }
        NodePtr viewNode = effect->getSessionView(session);
        ASSERT_TRUE(bool(viewNode));
        const ImageLayerDesc plane = ImageLayerDesc::getRGBAComponents();

        USDTexturePaint::SessionBufferCache cache;
        std::string error;
        ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
        EXPECT_TRUE(cache.full) << "the first update renders it all";
        EXPECT_EQ(kind == 0, cache.buffer.alone);

        for (int i = 0; i < 8; ++i) {
            movePen(first, 0.27 + 0.02 * i, 0.5 + ((i % 2) ? 0.005 : -0.005), 0.5 + 0.05 * i, 3. + i);
            ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
            EXPECT_FALSE(cache.full) << "point " << i;
            EXPECT_FALSE(cache.dirty.isNull()) << "point " << i;
        }
        // Lifting the pen resets the transform centre, a knob, so that update may render it all.
        first->setStrokeFinished();
        ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;

        RotoStrokeItemPtr second = beginLiveStroke(paint, session, type, "second", 0.6, 0.6);
        if (kind == 0) {
            setColor(second, 1., 0., 1.);
        } else {
            second->getBrushSourceTypeKnob()->setValue(0);
            second->getBrushCloneTranslateKnob()->setValue(redX - blueX, ViewSpec::all(), 0);
            paint->getRotoContext()->refreshRotoPaintTree();
        }
        movePen(second, 0.62, 0.58, 1., 3.);
        ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
        EXPECT_FALSE(cache.full) << "a new stroke";

        USDTexturePaint::SessionBuffer whole;
        ASSERT_TRUE(effect->renderSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &whole, &error)) << error;
        expectSameBuffer(cache.buffer, whole);
        EXPECT_TRUE(pixelAt(whole, 0.3, 0.5).touched) << "the strokes painted";
    }
}

TEST_F(USDTexturePaintPart2, IncrementalSessionBufferKeepsTheEraserCoverageOfAFullRender)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    RotoStrokeItemPtr eraser = beginLiveStroke(paint, session, eRotoStrokeTypeEraser, "eraser", 0.25, 0.5);
    NodePtr viewNode = effect->getSessionView(session);
    ASSERT_TRUE(bool(viewNode));
    const ImageLayerDesc plane = ImageLayerDesc::getRGBAComponents();

    USDTexturePaint::SessionBufferCache cache;
    std::string error;
    ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
    EXPECT_TRUE(cache.full) << "the first update renders it all";
    for (int i = 0; i < 4; ++i) {
        movePen(eraser, 0.27 + 0.02 * i, 0.5, 1., 3. + i);
        ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
        EXPECT_FALSE(cache.full) << "point " << i;
    }

    USDTexturePaint::SessionBuffer whole;
    ASSERT_TRUE(effect->renderSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &whole, &error)) << error;
    ASSERT_EQ((std::size_t)whole.width * (std::size_t)whole.height, whole.erase.size()) << "an eraser's buffer holds its coverage";
    expectSameBuffer(cache.buffer, whole);
    float most = 0.f;
    for (float e : whole.erase) {
        most = std::max(most, e);
    }
    EXPECT_GT(most, 0.5f) << "the eraser covers the pixels under it";
    EXPECT_EQ(0.f, whole.erase.front()) << "and none away from it";
}

TEST_F(USDTexturePaintPart3, AnUpdateAfterOneNewDabRendersOnlyThatDabsPixels)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    RotoStrokeItemPtr stroke = beginLiveStroke(paint, session, eRotoStrokeTypeSolid, "live", 0.2, 0.5);
    setColor(stroke, 0., 1., 0.);
    NodePtr viewNode = effect->getSessionView(session);
    ASSERT_TRUE(bool(viewNode));
    const ImageLayerDesc plane = ImageLayerDesc::getRGBAComponents();
    USDTexturePaint::SessionBufferCache cache;
    std::string error;
    for (int i = 0; i < 4; ++i) {
        movePen(stroke, 0.22 + 0.02 * i, 0.5, 1., 3. + i);
    }
    ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
    const int renders = effect->getSessionRenderCount();
    const std::vector<float> before = cache.buffer.rgba;

    const double u = 0.32;
    const double v = 0.5;
    movePen(stroke, u, v, 1., 10.);
    ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
    ASSERT_FALSE(cache.full);
    ASSERT_FALSE(cache.dirty.isNull());
    EXPECT_EQ(renders + 1, effect->getSessionRenderCount());

    const int width = cache.buffer.width;
    const int height = cache.buffer.height;
    const double pixelsPerUnit = width / USDTexturePaintView::paintSpaceBounds(viewCamera().aspect).width();
    const int radius = (int)std::floor(100. * pixelsPerUnit);
    const int x = (int)(u * width);
    const int y = (int)(v * height);
    // The new dab, all of it.
    EXPECT_TRUE(cache.dirty.contains(RectI(x - radius, y - radius, x + radius, y + radius).intersect(RectI(0, 0, width, height))));
    // The new point moves the curve back to the point before it, whose segment and brush are all
    // that is rendered again.
    const int segment = (int)std::ceil(0.02 * width);
    EXPECT_LE(cache.dirty.width(), 4 * segment + 2 * radius + 12);
    EXPECT_LE(cache.dirty.height(), 2 * radius + 12);
    EXPECT_FALSE(cache.dirty.contains(x - 6 * segment, y)) << "the start of the stroke is not rendered again";

    std::size_t changedOutside = 0;
    for (int py = 0; py < height; ++py) {
        for (int px = 0; px < width; ++px) {
            if (cache.dirty.contains(px, py)) {
                continue;
            }
            const std::size_t i = ((std::size_t)py * (std::size_t)width + (std::size_t)px) * 4;
            for (int c = 0; c < 4; ++c) {
                if (cache.buffer.rgba[i + (std::size_t)c] != before[i + (std::size_t)c]) {
                    ++changedOutside;
                }
            }
        }
    }
    EXPECT_EQ(0u, changedOutside);
}

TEST_F(USDTexturePaintPart4, IncrementalSessionBufferRendersAllAgainAfterAnUndoOrABrushChange)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    RotoStrokeItemPtr first = beginLiveStroke(paint, session, eRotoStrokeTypeSolid, "first", 0.25, 0.5);
    setColor(first, 0., 1., 0.);
    first->setStrokeFinished();
    NodePtr viewNode = effect->getSessionView(session);
    ASSERT_TRUE(bool(viewNode));
    const ImageLayerDesc plane = ImageLayerDesc::getRGBAComponents();
    USDTexturePaint::SessionBufferCache cache;
    std::string error;
    ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;

    RotoStrokeItemPtr second = beginLiveStroke(paint, session, eRotoStrokeTypeSolid, "second", 0.6, 0.5);
    setColor(second, 1., 0., 0.);
    ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
    EXPECT_FALSE(cache.full);

    first->getBrushSizeKnob()->setValue(60.);
    ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
    EXPECT_TRUE(cache.full) << "a brush change of a stroke already rendered";

    paint->getRotoContext()->removeItem(second);
    paint->getRotoContext()->refreshRotoPaintTree();
    ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
    EXPECT_TRUE(cache.full) << "a stroke undone";
    USDTexturePaint::SessionBuffer whole;
    ASSERT_TRUE(effect->renderSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &whole, &error)) << error;
    expectSameBuffer(cache.buffer, whole);
    EXPECT_FALSE(pixelAt(cache.buffer, 0.6, 0.5).touched);

    ASSERT_TRUE(effect->updateSessionBufferFrom(viewNode, session, plane, 1., ViewIdx(0), &cache, &error)) << error;
    EXPECT_FALSE(cache.full);
    EXPECT_TRUE(cache.dirty.isNull()) << "nothing changed";
}

TEST_F(USDTexturePaintPart1, AnimatedBakeOutputWritesAFilePerFrame)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    setProjectFrameRange(paint, 4, 8);
    setTextureMode(paint, "animated");
    RotoStrokeItemPtr stroke = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "short", kRedU, 0.5);
    setColor(stroke, 0., 1., 0.);
    limitLifetime(stroke, 5, 7);

    std::string error;
    std::vector<std::string> files;
    KnobOutputFilePtr pathKnob = getKnob<KnobOutputFile>(paint, kUSDTexturePaintParamBakeOutputPath);
    pathKnob->setValue((dir.path() + QString::fromUtf8("/anim.<UDIM>.exr")).toStdString());
    EXPECT_FALSE(bool(getUSDTexturePaint(paint)->bakeOutput(1., ViewIdx(0), &files, &error)));
    EXPECT_NE(std::string::npos, error.find("frame")) << error;
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));

    pathKnob->setValue((dir.path() + QString::fromUtf8("/anim.<UDIM>.####.exr")).toStdString());
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    EXPECT_EQ(10u, files.size());
    for (int frame = 4; frame <= 8; ++frame) {
        for (int tile : { 1001, 1002 }) {
            const std::string path = framePath(dir, tile, frame);
            EXPECT_NE(files.end(), std::find(files.begin(), files.end(), path)) << path;
            EXPECT_TRUE(std::filesystem::is_regular_file(path)) << path;
        }
    }
    EXPECT_EQ(files, getUSDTexturePaint(paint)->getBakedOutputFiles());
    for (int frame = 4; frame <= 8; ++frame) {
        const BufferPixel texel = bakedTexelAt(framePath(dir, 1001, frame), kSmallTile, 0.5, 0.5);
        if ((frame >= 5) && (frame <= 7)) {
            expectColor(texel, 0.f, 1.f, 0.f, 1.f, "stroke on its lifetime frame");
        } else {
            EXPECT_LT(texel.rgba[1], 0.5f) << "no stroke at frame " << frame;
        }
    }

    // The tile at a frame starts from that frame's baked file.
    RectI rendered;
    const ImageLayerDesc rgba = ImageLayerDesc::getRGBAComponents();
    const ImagePtr atSix = renderNodeImage(paint, 6., ViewIdx(0), 0, RectI(0, 0, kSmallTile, kSmallTile), rgba, &rendered);
    const ImagePtr atFour = renderNodeImage(paint, 4., ViewIdx(0), 0, RectI(0, 0, kSmallTile, kSmallTile), rgba, &rendered);
    expectColor(texelAt(atSix, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "frame 6 of the output");
    EXPECT_LT(texelAt(atFour, 0.5, 0.5).rgba[1], 0.5f) << "frame 4 of the output";
}

TEST_F(USDTexturePaintPart1, RedoingABakeOutputRestoresItsFilesWithoutBaking)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();
    std::vector<float> baked;
    bool resampled = true;
    std::string error;
    ASSERT_TRUE(MaterialBake::readBaseTile(red, kSmallTile, &baked, &resampled, &error)) << error;

    undoBakeOutput(paint, command, true);
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_FALSE(std::filesystem::exists(red)) << "the bake made the file, so its undo takes it away";
    // Something else takes the place of the bake's file while it is undone.
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);

    const int renders = effect->getSessionRenderCount();
    undoBakeOutput(paint, command, false);
    EXPECT_EQ(renders, effect->getSessionRenderCount()) << "redo does not render a session";
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_EQ(files, effect->getBakedOutputFiles());
    std::vector<float> restored;
    ASSERT_TRUE(MaterialBake::readBaseTile(red, kSmallTile, &restored, &resampled, &error)) << error;
    EXPECT_EQ(0u, countDifferences(baked, restored, 0.f));
    expectColor(texelAt(renderTile(paint), 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the redone bake");
    EXPECT_EQ(renders, effect->getSessionRenderCount()) << "the redone bake's tiles come from its files";

    undoBakeOutput(paint, command, true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.5f, 0.5f, 0.5f, 1.f, "the file the redo replaced");
}

TEST_F(USDTexturePaintPart2, UndoingAFirstBakeOutputBringsBackTheFilesItReplaced)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const std::string blue = (dir.path() + QString::fromUtf8("/out.1002.exr")).toStdString();
    const float left[3] = { 0.25f, 0.5f, 0.75f };
    const float right[3] = { 0.75f, 0.5f, 0.25f };
    writeSplitTexture(red, left, right);
    ASSERT_FALSE(std::filesystem::exists(blue));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();
    ASSERT_TRUE(std::filesystem::exists(blue));
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the bake over the old file");

    undoBakeOutput(paint, command, true);
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_TRUE(effect->getBakedOutputFiles().empty());
    EXPECT_FALSE(std::filesystem::exists(blue)) << "the file the bake made";
    expectColor(bakedTexelAt(red, kSmallTile, 0.1, 0.5), left[0], left[1], left[2], 1.f, "the old file's left half");
    expectColor(bakedTexelAt(red, kSmallTile, 0.9, 0.5), right[0], right[1], right[2], 1.f, "the old file's right half");

    undoBakeOutput(paint, command, false);
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_TRUE(std::filesystem::exists(blue));
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the redone bake");
}

TEST_F(USDTexturePaintPart3, ACachedTileAppearsWholeOrNotAtAll)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const int size = 8;
    const std::vector<float> rgba((std::size_t)size * size * 4, 0.5f);
    const std::string path = (dir.path() + QString::fromUtf8("/tile.1001.exr")).toStdString();
    std::string error;
    ASSERT_TRUE(USDTexturePaintCache::writeTile(path, size, rgba, "note", &error)) << error;
    std::string note;
    EXPECT_TRUE(USDTexturePaintCache::readTileNote(path, size, &note));
    EXPECT_EQ("note", note);

    // A directory in the way makes the write fail at its last step, once the pixels are written.
    const std::string blocked = (dir.path() + QString::fromUtf8("/blocked.1001.exr")).toStdString();
    ASSERT_TRUE(std::filesystem::create_directory(blocked));
    error.clear();
    EXPECT_FALSE(USDTexturePaintCache::writeTile(blocked, size, rgba, "note", &error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(std::filesystem::is_directory(blocked));

    std::vector<std::string> names;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(dir.path().toStdString())) {
        names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    EXPECT_EQ((std::vector<std::string> { "blocked.1001.exr", "tile.1001.exr" }), names) << "no partial file is left";
}

TEST_F(USDTexturePaintPart4, PastedNodeBakesToItsOwnFiles)
{
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(getUSDTexturePaint(source)));
    const std::string sourceName = source->getScriptName();
    KnobOutputFilePtr sourceOutput = getKnob<KnobOutputFile>(source, kUSDTexturePaintParamBakeOutputPath);
    sourceOutput->setValue("/shots/" + sourceName + "/" + sourceName + "_out.<UDIM>.exr");
    const std::string sourceInputs = getKnob<KnobOutputFile>(source, kUSDTexturePaintParamBakeInputsPath)->getValue();
    ASSERT_NE(std::string::npos, sourceInputs.find(sourceName));

    Serialization::NodeSerializationPtr serialization = std::make_shared<Serialization::NodeSerialization>();
    source->toSerialization(serialization.get());
    CreateNodeArgs args(serialization->pluginID, source->getGroup());
    args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, serialization);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMajorVersion, 0);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMinorVersion, 1);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    NodePtr copy = getApp()->createNode(args);
    ASSERT_TRUE(bool(getUSDTexturePaint(copy)));
    const std::string copyName = copy->getScriptName();
    ASSERT_NE(sourceName, copyName);

    EXPECT_EQ("/shots/" + copyName + "/" + copyName + "_out.<UDIM>.exr", getKnob<KnobOutputFile>(copy, kUSDTexturePaintParamBakeOutputPath)->getValue());
    const std::string copyInputs = getKnob<KnobOutputFile>(copy, kUSDTexturePaintParamBakeInputsPath)->getValue();
    EXPECT_NE(sourceInputs, copyInputs);
    EXPECT_NE(std::string::npos, copyInputs.find(copyName)) << copyInputs;
    EXPECT_EQ("/shots/" + sourceName + "/" + sourceName + "_out.<UDIM>.exr", sourceOutput->getValue()) << "the source keeps its paths";
}

TEST_F(USDTexturePaintPart1, NodesAndProcessesCacheTilesApart)
{
    NodePtr first = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(first && second);
    EXPECT_NE(first->getCacheID(), second->getCacheID());
    const std::string root = "/cache";
    const std::string id = first->getCacheID();
    EXPECT_NE(USDTexturePaintCache::tileDirectory(root, id, 0), USDTexturePaintCache::tileDirectory(root, second->getCacheID(), 0));
    EXPECT_NE(USDTexturePaintCache::tileDirectory(root, id, 100), USDTexturePaintCache::tileDirectory(root, id, 101));
    EXPECT_NE(USDTexturePaintCache::tileDirectory(root, id, 0), USDTexturePaintCache::tileDirectory(root, id, 100));

    // Above the kernel's largest pid, so that no process can have it.
    const long deadPid = 4194305;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string cache = dir.path().toStdString();
    const std::string dead = USDTexturePaintCache::tileDirectory(cache, id, deadPid);
    const std::string mine = USDTexturePaintCache::tileDirectory(cache, id, (long)::getpid());
    const std::string saved = USDTexturePaintCache::tileDirectory(cache, id, 0);
    for (const std::string& path : { dead, mine, saved }) {
        ASSERT_TRUE(std::filesystem::create_directories(path)) << path;
    }
    USDTexturePaintCache::pruneDeadProcessDirectories(cache);
    EXPECT_FALSE(std::filesystem::exists(dead));
    EXPECT_TRUE(std::filesystem::exists(mine));
    EXPECT_TRUE(std::filesystem::exists(saved));
}

namespace {
// The one directory a Bake Output in dir keeps its backups and stashes in.
std::string
undoDirectory(const QTemporaryDir& dir)
{
    std::vector<std::string> found;
    std::error_code ec;

    for (std::filesystem::directory_iterator it(dir.path().toStdString() + "/.usdtexturepaint-undo", ec), end; !ec && (it != end); it.increment(ec)) {
        found.push_back(it->path().string());
    }
    EXPECT_EQ(1u, found.size());

    return found.empty() ? std::string() : found.front();
}

// The temporary files Bake Outputs left in dir, which a bake that ended removes.
std::vector<std::string>
bakeTemps(const QTemporaryDir& dir)
{
    std::vector<std::string> found;
    std::error_code ec;

    for (std::filesystem::directory_iterator it(dir.path().toStdString(), ec), end; !ec && (it != end); it.increment(ec)) {
        if (it->path().filename().string().find(".baking") != std::string::npos) {
            found.push_back(it->path().string());
        }
    }

    return found;
}
} // anon namespace

TEST_F(USDTexturePaintPart2, ARedoAfterAFailedUndoKeepsTheOriginal)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float left[3] = { 0.25f, 0.5f, 0.75f };
    const float right[3] = { 0.75f, 0.5f, 0.25f };
    writeSplitTexture(red, left, right);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();

    // Something in the way of the stash makes the undo fail before it moves a file.
    const std::string undo = undoDirectory(dir);
    ASSERT_FALSE(undo.empty());
    const std::filesystem::path blocker = std::filesystem::path(undo) / "s0_out.1001.exr";
    ASSERT_TRUE(std::filesystem::create_directories(blocker / "inside"));
    undoBakeOutput(paint, command, true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the bake the failed undo left");

    undoBakeOutput(paint, command, false);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the bake the redo kept");

    std::error_code ec;
    std::filesystem::remove_all(blocker, ec);
    ASSERT_FALSE(ec) << ec.message();
    undoBakeOutput(paint, command, true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.1, 0.5), left[0], left[1], left[2], 1.f, "the original's left half");
    expectColor(bakedTexelAt(red, kSmallTile, 0.9, 0.5), right[0], right[1], right[2], 1.f, "the original's right half");
}

TEST_F(USDTexturePaintPart3, UndoingABakeWhoseFilesALaterBakeReplacedIsRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::vector<std::string> files;
    UndoCommandPtr first = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(first));
    first->redo();

    RotoLayerPtr later = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(later));
    setColor(addBrushStroke(paint, later, eRotoStrokeTypeSolid, "later", kRedU, 0.5), 0., 0., 1.);
    UndoCommandPtr second = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(second));
    second->redo();
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 0.f, 1.f, 1.f, "the later bake");

    undoBakeOutput(paint, first, true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 0.f, 1.f, 1.f, "the later bake, which the refused undo left");

    undoBakeOutput(paint, second, true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the first bake");
    undoBakeOutput(paint, first, true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.5f, 0.5f, 0.5f, 1.f, "the file before both bakes");
}

TEST_F(USDTexturePaintPart4, StrokesThatRenderNothingTouchNoTexel)
{
    const bool all[4] = { true, true, true, true };
    const std::vector<float> view = { 0.2f, 0.4f, 0.6f, 1.f, 0.1f, 0.3f, 0.5f, 1.f };

    std::vector<float> base = view;
    USDTexturePaint::SessionBuffer buffer;
    std::string error;
    ASSERT_TRUE(USDTexturePaint::layStrokesOverBase(base, NULL, all, &buffer, &error)) << error;
    EXPECT_EQ(view, buffer.rgba);
    EXPECT_EQ((std::vector<std::uint8_t> { 0, 0 }), buffer.touched);

    // Paint on the second texel only, in a channel the layer does not select as well.
    const bool rgbOnly[4] = { true, true, true, false };
    std::vector<float> strokes = view;
    strokes[4] = 0.9f;
    strokes[7] = 0.f;
    base = view;
    ASSERT_TRUE(USDTexturePaint::layStrokesOverBase(base, &strokes, rgbOnly, &buffer, &error)) << error;
    EXPECT_EQ((std::vector<std::uint8_t> { 0, 1 }), buffer.touched);
    EXPECT_EQ((std::vector<float> { 0.2f, 0.4f, 0.6f, 1.f, 0.9f, 0.3f, 0.5f, 1.f }), buffer.rgba);

    // Strokes of another size than the view cannot be laid over it.
    const std::vector<float> shorter(view.begin(), view.begin() + 4);
    const std::vector<float> before = buffer.rgba;
    base = view;
    error.clear();
    EXPECT_FALSE(USDTexturePaint::layStrokesOverBase(base, &shorter, all, &buffer, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(before, buffer.rgba) << "the buffer is left as it was";
}

TEST_F(USDTexturePaintPart1, AFailedBakeOutputComposesItsTilesAgain)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    ASSERT_TRUE(bool(renderTile(paint)));

    // Tile 1001 is written, then a directory in the way of tile 1002 fails the bake.
    const std::string blue = (dir.path() + QString::fromUtf8("/out.1002.exr")).toStdString();
    ASSERT_TRUE(std::filesystem::create_directories(std::filesystem::path(blue) / "inside"));
    std::vector<std::string> files;
    std::string error;
    EXPECT_FALSE(bool(effect->bakeOutput(1., ViewIdx(0), &files, &error)));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(std::filesystem::exists(red)) << "the bake's own file is rolled back";
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));

    appPTR->clearAllCaches();
    const int before = effect->getSessionRenderCount();
    ASSERT_TRUE(bool(renderTile(paint)));
    EXPECT_GT(effect->getSessionRenderCount(), before) << "tiles composed while the bake ran are not reused";
}

namespace {
void startBakeOutputWithoutLanding(USDTexturePaint* effect);
} // anon namespace

TEST_F(USDTexturePaintPart2, ABakeOutputThatNeverLandsPutsItsFilesBack)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    startBakeOutputWithoutLanding(effect);
    // The baker runs one bake at a time: once the next starts, the first has written its files.
    std::atomic<bool> next(false);
    USDTexturePaintBaker::Bake marker;
    marker.work = [&](USDTexturePaintBaker::Context&) {
        next = true;

        return true;
    };
    ASSERT_TRUE(effect->getBaker()->enqueue(marker));
    const Clock::time_point deadline = Clock::now() + std::chrono::seconds(60);
    while (!next.load() && (Clock::now() < deadline)) {
        QThread::msleep(5);
    }
    ASSERT_TRUE(next.load());
    ASSERT_TRUE(std::filesystem::exists(dir.path().toStdString() + "/out.1002.exr"));

    effect->quitBackgroundWork(true);
    const std::string undoRoot = dir.path().toStdString() + "/.usdtexturepaint-undo";
    // The files go back on a thread of their own.
    EXPECT_TRUE(pumpUntil([&]() { return !std::filesystem::exists(undoRoot); }, 30000));
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_TRUE(effect->getBakedOutputFiles().empty());
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.5f, 0.5f, 0.5f, 1.f, "the file before the bake");
    EXPECT_FALSE(std::filesystem::exists(dir.path().toStdString() + "/out.1002.exr"));
    EXPECT_FALSE(std::filesystem::exists(dir.path().toStdString() + "/.usdtexturepaint-undo"));
    EXPECT_TRUE(bakeTemps(dir).empty());
}

TEST_F(USDTexturePaintPart3, WhatABakeKeepsAliveIsReleasedOnTheMainThread)
{
    std::unique_ptr<USDTexturePaintBaker> baker(new USDTexturePaintBaker());
    std::atomic<bool> released(false);
    std::atomic<bool> landed(false);
    std::thread::id releasedOn;
    std::mutex releasedMutex;
    USDTexturePaintBaker::Bake bake;
    bake.work = [&](USDTexturePaintBaker::Context& context) {
        context.keepAlive(std::shared_ptr<int>(new int(0), [&](int* value) {
            delete value;
            std::lock_guard<std::mutex> lock(releasedMutex);
            releasedOn = std::this_thread::get_id();
            released = true;
        }));

        return true;
    };
    bake.completion = [&](bool) { landed = true; };
    ASSERT_TRUE(baker->enqueue(bake));
    ASSERT_TRUE(pumpUntil([&]() { return landed.load() && released.load(); }, 10000));
    std::lock_guard<std::mutex> lock(releasedMutex);
    EXPECT_EQ(QThread::currentThread(), QCoreApplication::instance()->thread());
    EXPECT_EQ(std::this_thread::get_id(), releasedOn);
}

TEST_F(USDTexturePaintPart4, ATileDirectoryHasOneHolderAtATime)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string root = dir.path().toStdString();
    const std::string id = "paint";
    const std::string shared = USDTexturePaintCache::tileDirectory(root, id, 0);

    std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> first = USDTexturePaintCache::claimTileDirectory(root, id, true);
    ASSERT_TRUE(bool(first));
    EXPECT_TRUE(first->isShared());
    EXPECT_EQ(shared, first->getPath());

    // Another process, or a node of this one, that holds the same saved project's id.
    std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> second = USDTexturePaintCache::claimTileDirectory(root, id, true);
    ASSERT_TRUE(bool(second));
    EXPECT_FALSE(second->isShared());
    EXPECT_EQ(USDTexturePaintCache::tileDirectory(root, id, (long)::getpid()), second->getPath());
    std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> third = USDTexturePaintCache::claimTileDirectory(root, id, false);
    ASSERT_TRUE(bool(third));
    EXPECT_NE(second->getPath(), third->getPath());
    EXPECT_NE(shared, third->getPath());

    // Only the tile files are listed, never the lock.
    const std::string tile = USDTexturePaintCache::tilePath(shared, 0xabcULL, std::string(), "rgba", 1001);
    std::ofstream(tile.c_str()) << "x";
    const std::map<U64, std::vector<std::string>> tiles = USDTexturePaintCache::listTiles(shared);
    ASSERT_EQ(1u, tiles.size());
    EXPECT_EQ(0xabcULL, tiles.begin()->first);
    EXPECT_EQ((std::vector<std::string> { tile }), tiles.begin()->second);

    const std::string secondPath = second->getPath();
    USDTexturePaintCache::removeTileDirectory(std::move(second));
    EXPECT_FALSE(std::filesystem::exists(secondPath)) << "moved aside at once";

    first.reset();
    std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> again = USDTexturePaintCache::claimTileDirectory(root, id, true);
    ASSERT_TRUE(bool(again));
    EXPECT_TRUE(again->isShared());
    EXPECT_TRUE(std::filesystem::exists(tile)) << "releasing a claim deletes nothing";

    // Old shared directories are pruned unless held.
    const std::string idle = USDTexturePaintCache::tileDirectory(root, "idle", 0);
    ASSERT_TRUE(std::filesystem::create_directories(idle));
    const std::filesystem::file_time_type old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * 40);
    std::filesystem::last_write_time(idle, old);
    std::filesystem::last_write_time(shared, old);
    USDTexturePaintCache::pruneDeadProcessDirectories(root, 30);
    EXPECT_FALSE(std::filesystem::exists(idle));
    EXPECT_TRUE(std::filesystem::exists(tile)) << "a held directory is in use, however old";
}

TEST_F(USDTexturePaintPart1, PasteOfACustomPathBakesElsewhereAndStartsUnbaked)
{
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    USDTexturePaint* sourceEffect = getUSDTexturePaint(source);
    ASSERT_TRUE(sourceEffect != nullptr);
    KnobOutputFilePtr sourceOutput = getKnob<KnobOutputFile>(source, kUSDTexturePaintParamBakeOutputPath);
    sourceOutput->setValue("/shots/textures/painted.<UDIM>.exr");
    getKnob<KnobString>(source, kUSDTexturePaintParamBakedOutput)->setValue("1;diffuseColor;1001;1,1");
    RotoLayerPtr session = sourceEffect->addSession(viewCamera());
    ASSERT_TRUE(bool(session));
    USDTexturePaint::setSessionFrozen(session, true);

    Serialization::NodeSerializationPtr serialization = std::make_shared<Serialization::NodeSerialization>();
    source->toSerialization(serialization.get());
    CreateNodeArgs args(serialization->pluginID, source->getGroup());
    args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, serialization);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMajorVersion, 0);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMinorVersion, 1);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    NodePtr copy = getApp()->createNode(args);
    USDTexturePaint* copyEffect = getUSDTexturePaint(copy);
    ASSERT_TRUE(copyEffect != nullptr);

    std::string qualified = copy->getFullyQualifiedName();
    std::replace(qualified.begin(), qualified.end(), '.', '_');
    EXPECT_EQ("/shots/textures/painted_" + qualified + ".<UDIM>.exr", getKnob<KnobOutputFile>(copy, kUSDTexturePaintParamBakeOutputPath)->getValue());
    EXPECT_EQ("/shots/textures/painted.<UDIM>.exr", sourceOutput->getValue());
    EXPECT_TRUE(getKnob<KnobString>(copy, kUSDTexturePaintParamBakedOutput)->getValue().empty());
    EXPECT_TRUE(copyEffect->getBakedOutputFiles().empty());
    const std::list<RotoLayerPtr> sessions = copyEffect->getSessions();
    ASSERT_EQ(1u, sessions.size());
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(sessions.front()));
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session)) << "the source keeps its record";
}

namespace {
// What path holds, empty when it cannot be read.
std::string
readText(const std::string& path)
{
    std::ifstream in(path.c_str(), std::ios::binary);

    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Long enough for a file system's coarse clock to give a later write a later modification time.
void
waitForTheClock()
{
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
}

// A paste of source into group, its own when null: a node made from its serialization, outside a
// project load.
NodePtr
pasteNode(const AppInstancePtr& app,
          const NodePtr& source,
          const NodeCollectionPtr& group = NodeCollectionPtr())
{
    Serialization::NodeSerializationPtr serialization = std::make_shared<Serialization::NodeSerialization>();
    source->toSerialization(serialization.get());
    CreateNodeArgs args(serialization->pluginID, group ? group : source->getGroup());
    args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, serialization);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMajorVersion, 0);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMinorVersion, 1);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

    return app->createNode(args);
}

std::string
qualifiedFileName(const NodePtr& node)
{
    std::string qualified = node->getFullyQualifiedName();
    std::replace(qualified.begin(), qualified.end(), '.', '_');

    return qualified;
}
} // anon namespace

TEST_F(USDTexturePaintPart2, UndoingABakeWhoseFileWasRewrittenInPlaceIsRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();
    const USDTexturePaint::BakeOutputFiles::FileIdentity baked = USDTexturePaint::BakeOutputFiles::FileIdentity::of(red);
    ASSERT_TRUE(baked.known);

    waitForTheClock();
    const float user[3] = { 0.25f, 0.5f, 0.75f };
    writeSplitTexture(red, user, user);
    const USDTexturePaint::BakeOutputFiles::FileIdentity rewritten = USDTexturePaint::BakeOutputFiles::FileIdentity::of(red);
    ASSERT_EQ(baked.device, rewritten.device);
    ASSERT_EQ(baked.inode, rewritten.inode) << "the file is rewritten in place";
    ASSERT_TRUE(baked != rewritten);

    undoBakeOutput(paint, command, true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.25f, 0.5f, 0.75f, 1.f, "the user's file, which the refused undo left");
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session)) << "the refused undo changes nothing";

    // Dropping the step deletes its backups, never the target.
    command.reset();
    const std::string undoRoot = dir.path().toStdString() + "/.usdtexturepaint-undo";
    EXPECT_TRUE(pumpUntil([&]() { return !std::filesystem::exists(undoRoot); }, 30000));
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.25f, 0.5f, 0.75f, 1.f, "the user's file, once the step is gone");
}

namespace {
// Writes content to target as a bake does: a whole file renamed over it.
void
writeByRename(const std::string& target,
              const std::string& content)
{
    std::ofstream((target + ".tmp").c_str()) << content;
    std::filesystem::rename(target + ".tmp", target);
}

/**
 * Holds the file queue's thread before each step until released, and records the thread the
 * step ran on. Shared with the hook, which may still be returning when the gate goes.
 **/
class RollbackGate {
public:
    RollbackGate()
        : _state(std::make_shared<State>())
    {
        const std::shared_ptr<State> state = _state;
        USDTexturePaintFileQueue::setBeforeWorkHookForTesting([state]() {
            std::unique_lock<std::mutex> lock(state->mutex);
            ++state->held;
            state->thread = std::this_thread::get_id();
            state->changed.notify_all();
            state->changed.wait(lock, [&state]() { return state->released; });
        });
    }

    ~RollbackGate()
    {
        release();
        USDTexturePaintFileQueue::setBeforeWorkHookForTesting(std::function<void()>());
    }

    bool waitUntilHeld(int timeoutMs)
    {
        std::unique_lock<std::mutex> lock(_state->mutex);

        return _state->changed.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this]() { return _state->held > 0; });
    }

    std::thread::id thread() const
    {
        std::lock_guard<std::mutex> lock(_state->mutex);

        return _state->thread;
    }

    void release()
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        _state->released = true;
        _state->changed.notify_all();
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        int held = 0;
        bool released = false;
        std::thread::id thread;
    };
    std::shared_ptr<State> _state;
};
} // anon namespace

TEST_F(USDTexturePaintPart3, ADroppedBakeRollsBackOnTheFileQueueAndKeepsWhatARewrittenTargetHeld)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    const std::shared_ptr<USDTexturePaint> effect = std::dynamic_pointer_cast<USDTexturePaint>(paint->getEffectInstance());
    ASSERT_TRUE(bool(effect));
    const std::string kept = dir.path().toStdString() + "/kept.1001.exr";
    const std::string rewritten = dir.path().toStdString() + "/rewritten.1001.exr";
    std::ofstream(kept.c_str()) << "kept before";
    std::ofstream(rewritten.c_str()) << "rewritten before";

    std::shared_ptr<USDTexturePaint::BakeOutputFiles> files = std::make_shared<USDTexturePaint::BakeOutputFiles>();
    std::string error;
    ASSERT_TRUE(USDTexturePaint::backUpBakeTarget(files.get(), kept, &error)) << error;
    ASSERT_TRUE(USDTexturePaint::backUpBakeTarget(files.get(), rewritten, &error)) << error;
    for (const std::string& target : { kept, rewritten }) {
        writeByRename(target, "the bake's");
        USDTexturePaint::markBakeTargetWritten(files.get(), target);
    }
    const USDTexturePaint::BakeOutputFiles::FileIdentity baked = USDTexturePaint::BakeOutputFiles::FileIdentity::of(rewritten);

    // Same size and inode: only the modification time tells the user's file from the bake's.
    waitForTheClock();
    {
        std::ofstream out(rewritten.c_str(), std::ios::in | std::ios::out | std::ios::binary);
        out << "the user's";
    }
    const USDTexturePaint::BakeOutputFiles::FileIdentity user = USDTexturePaint::BakeOutputFiles::FileIdentity::of(rewritten);
    ASSERT_EQ(baked.inode, user.inode);
    ASSERT_EQ(baked.size, user.size);
    ASSERT_TRUE(baked != user);

    std::shared_ptr<std::atomic<std::uint64_t>> epoch = std::make_shared<std::atomic<std::uint64_t>>(0);
    {
        RollbackGate gate;
        (void)USDTexturePaint::enqueueBakeOutputRollback(files, epoch, effect);
        ASSERT_TRUE(gate.waitUntilHeld(10000));
        EXPECT_NE(std::this_thread::get_id(), gate.thread()) << "the rollback runs on the file queue's thread";
        EXPECT_EQ("the bake's", readText(kept)) << "the caller returned before the rollback ran";
        gate.release();
        ASSERT_TRUE(pumpUntil([&]() { return (epoch->load() == 2) && USDTexturePaintFileQueue::isIdleForTesting(); }, 10000));
    }
    files.reset();
    EXPECT_EQ("kept before", readText(kept));
    EXPECT_EQ("the user's", readText(rewritten)) << "a target written since the bake is left as it is";
    EXPECT_EQ("rewritten before", readText(rewritten + ".pre-bake")) << "what it held before the bake is kept beside it";
    EXPECT_FALSE(std::filesystem::exists(dir.path().toStdString() + "/.usdtexturepaint-undo"));

    ASSERT_TRUE(pumpUntil([&]() { return paint->hasPersistentMessage(); }, 10000));
    QString message;
    int type = 0;
    paint->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromStdString(rewritten + ".pre-bake"))) << message.toStdString();
    std::list<LogEntry> log;
    appPTR->getErrorLog_mt_safe(&log);
    EXPECT_TRUE(std::any_of(log.begin(), log.end(), [&](const LogEntry& entry) { return entry.message.contains(QString::fromStdString(rewritten + ".pre-bake")); }));
}

TEST_F(USDTexturePaintPart4, AFailedBakePutsBackOnlyWhatItWroteAndKeepsWhatWasEditedMidBake)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string first = dir.path().toStdString() + "/first.1001.exr";
    const std::string second = dir.path().toStdString() + "/second.1001.exr";
    const std::string third = dir.path().toStdString() + "/third.1001.exr";
    std::ofstream(first.c_str()) << "first before";
    std::ofstream(second.c_str()) << "second before";
    std::ofstream(third.c_str()) << "third before";

    std::shared_ptr<USDTexturePaint::BakeOutputFiles> files = std::make_shared<USDTexturePaint::BakeOutputFiles>();
    std::string error;
    ASSERT_TRUE(USDTexturePaint::backUpBakeTarget(files.get(), first, &error)) << error;
    writeByRename(first, "first baked");
    USDTexturePaint::markBakeTargetWritten(files.get(), first);

    // Same size and inode: only the modification time tells the user's edit from the bake's file.
    waitForTheClock();
    {
        std::ofstream out(first.c_str(), std::ios::in | std::ios::out | std::ios::binary);
        out << "first edits";
    }

    ASSERT_TRUE(USDTexturePaint::backUpBakeTarget(files.get(), second, &error)) << error;
    writeByRename(second, "second baked");
    USDTexturePaint::markBakeTargetWritten(files.get(), second);

    // Backed up, then the bake failed before its file reached the target.
    ASSERT_TRUE(USDTexturePaint::backUpBakeTarget(files.get(), third, &error)) << error;
    writeByRename(third, "third edits");
    const USDTexturePaint::BakeOutputFiles::FileIdentity thirdBefore = USDTexturePaint::BakeOutputFiles::FileIdentity::of(third);

    std::shared_ptr<std::atomic<std::uint64_t>> epoch = std::make_shared<std::atomic<std::uint64_t>>(0);
    (void)USDTexturePaint::enqueueBakeOutputRollback(files, epoch);
    ASSERT_TRUE(pumpUntil([&]() { return (epoch->load() == 2) && USDTexturePaintFileQueue::isIdleForTesting(); }, 10000));
    files.reset();

    EXPECT_EQ("first edits", readText(first)) << "an edit made mid-bake is left as it is";
    EXPECT_EQ("first before", readText(first + ".pre-bake")) << "what it held before the bake is kept beside it";
    EXPECT_EQ("second before", readText(second));
    EXPECT_FALSE(std::filesystem::exists(second + ".pre-bake"));
    EXPECT_EQ("third edits", readText(third)) << "a target the bake never wrote is not put back";
    EXPECT_TRUE(USDTexturePaint::BakeOutputFiles::FileIdentity::of(third) == thirdBefore);
    EXPECT_FALSE(std::filesystem::exists(third + ".pre-bake"));
    EXPECT_FALSE(std::filesystem::exists(dir.path().toStdString() + "/.usdtexturepaint-undo"));
}

namespace {
// A node's identity on the file queue, named as long as it lives.
struct NamedOwner {
    explicit NamedOwner(const std::string& name)
        : id(USDTexturePaintFileQueue::newId())
    {
        USDTexturePaintFileQueue::setOwnerName(id, name);
    }

    ~NamedOwner()
    {
        USDTexturePaintFileQueue::forgetOwner(id);
    }

    NamedOwner(const NamedOwner&) = delete;
    NamedOwner& operator=(const NamedOwner&) = delete;

    const std::uint64_t id;
};

// A Bake Output's files as a node's bake starts them.
std::shared_ptr<USDTexturePaint::BakeOutputFiles>
bakeOutputFilesOf(const NamedOwner& owner)
{
    std::shared_ptr<USDTexturePaint::BakeOutputFiles> files = std::make_shared<USDTexturePaint::BakeOutputFiles>();
    files->owner = owner.id;

    return files;
}

// Backs up target for files and writes content over it, as a bake does on the file queue.
bool
bakeOverOnTheQueue(const std::shared_ptr<USDTexturePaint::BakeOutputFiles>& files,
                   const std::string& target,
                   const std::string& content,
                   std::string* error)
{
    std::shared_ptr<bool> ok = std::make_shared<bool>(false);
    std::shared_ptr<std::string> failure = std::make_shared<std::string>();
    if (!USDTexturePaintFileQueue::wait(USDTexturePaintFileQueue::submit([=](bool) {
            *ok = USDTexturePaint::backUpBakeTarget(files.get(), target, failure.get());
            if (*ok) {
                writeByRename(target, content);
                USDTexturePaint::markBakeTargetWritten(files.get(), target);
            }
        }))) {
        return false;
    }
    *error = *failure;

    return *ok;
}
} // anon namespace

TEST_F(USDTexturePaintPart1, AnUnsettledBakeHoldsItsFilesAgainstEveryOtherBake)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string target = dir.path().toStdString() + "/target.1001.exr";
    std::ofstream(target.c_str()) << "the original";
    const NamedOwner paintA("Group1.PaintA");
    const NamedOwner paintB("PaintB");

    std::string error;
    std::shared_ptr<USDTexturePaint::BakeOutputFiles> first = bakeOutputFilesOf(paintA);
    ASSERT_TRUE(bakeOverOnTheQueue(first, target, "the first bake", &error)) << error;

    std::shared_ptr<USDTexturePaint::BakeOutputFiles> otherNode = bakeOutputFilesOf(paintB);
    bool heldBySameOwner = true;
    EXPECT_FALSE(USDTexturePaint::backUpBakeTarget(otherNode.get(), target, &error, &heldBySameOwner));
    EXPECT_FALSE(heldBySameOwner);
    EXPECT_NE(std::string::npos, error.find("Group1.PaintA")) << "the error names the node holding the file: " << error;
    EXPECT_TRUE(otherNode->entries.empty());

    std::shared_ptr<USDTexturePaint::BakeOutputFiles> sameNode = bakeOutputFilesOf(paintA);
    EXPECT_FALSE(USDTexturePaint::backUpBakeTarget(sameNode.get(), target, &error, &heldBySameOwner));
    EXPECT_TRUE(heldBySameOwner) << "a later bake of the same node waits for the earlier one instead of failing";
    EXPECT_EQ("the first bake", readText(target));

    std::uint64_t holder = 0;
    EXPECT_TRUE(USDTexturePaintFileQueue::isHeldByAnotherBake(otherNode->bake, USDTexturePaintFileQueue::claimKey(target), &holder));
    EXPECT_EQ(paintA.id, holder);
    EXPECT_EQ("Group1.PaintA", USDTexturePaintFileQueue::getOwnerName(holder));

    // Two dropped bakes of one file: the newer one could only claim it once the older one went
    // back, so the file ends as it was before both.
    const USDTexturePaintFileTicket rollBack = USDTexturePaint::enqueueBakeOutputRollback(first, std::shared_ptr<std::atomic<std::uint64_t>>());
    ASSERT_TRUE(USDTexturePaintFileQueue::wait(rollBack));
    EXPECT_EQ("the original", readText(target));
    ASSERT_TRUE(bakeOverOnTheQueue(otherNode, target, "the other node's bake", &error)) << error;
    ASSERT_TRUE(USDTexturePaintFileQueue::wait(USDTexturePaint::enqueueBakeOutputRollback(otherNode, std::shared_ptr<std::atomic<std::uint64_t>>())));
    EXPECT_EQ("the original", readText(target));
    EXPECT_FALSE(std::filesystem::exists(target + ".pre-bake"));
    EXPECT_FALSE(std::filesystem::exists(dir.path().toStdString() + "/.usdtexturepaint-undo"));
}

TEST_F(USDTexturePaintPart2, ABakeAfterADroppedOneBacksUpTheOriginal)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string target = dir.path().toStdString() + "/target.1001.exr";
    std::ofstream(target.c_str()) << "the original";
    const NamedOwner paint("Paint1");

    std::string error;
    std::shared_ptr<USDTexturePaint::BakeOutputFiles> dropped = bakeOutputFilesOf(paint);
    ASSERT_TRUE(bakeOverOnTheQueue(dropped, target, "the dropped bake", &error)) << error;

    std::shared_ptr<std::atomic<std::uint64_t>> epoch = std::make_shared<std::atomic<std::uint64_t>>(0);
    std::shared_ptr<USDTexturePaint::BakeOutputFiles> next = bakeOutputFilesOf(paint);
    std::shared_ptr<bool> ok = std::make_shared<bool>(false);
    std::shared_ptr<std::string> nextError = std::make_shared<std::string>();
    USDTexturePaintFileTicket backUp;
    {
        RollbackGate gate;
        (void)USDTexturePaint::enqueueBakeOutputRollback(dropped, epoch);
        ASSERT_TRUE(gate.waitUntilHeld(10000));
        // Submitted while the rollback has not run: the queue still runs it after the rollback.
        backUp = USDTexturePaintFileQueue::submit([next, target, ok, nextError](bool) {
            *ok = USDTexturePaint::backUpBakeTarget(next.get(), target, nextError.get());
        });
        EXPECT_EQ("the dropped bake", readText(target));
        gate.release();
        ASSERT_TRUE(USDTexturePaintFileQueue::wait(backUp));
    }
    ASSERT_TRUE(*ok) << *nextError;
    EXPECT_EQ(2u, epoch->load());
    ASSERT_EQ(1u, next->entries.size());
    ASSERT_TRUE(next->entries[0].hasBackup);
    EXPECT_EQ("the original", readText(next->entries[0].backup));

    ASSERT_TRUE(USDTexturePaintFileQueue::wait(USDTexturePaint::enqueueBakeOutputRollback(next, epoch)));
    EXPECT_EQ("the original", readText(target));
}

TEST_F(USDTexturePaintPart3, AnUndoSubmittedAfterARollbackOfTheSameFileRunsAfterIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string target = dir.path().toStdString() + "/target.1001.exr";
    std::ofstream(target.c_str()) << "the original";
    const NamedOwner paint("Paint1");

    // A landed bake, whose undo step owns its files.
    std::string error;
    std::shared_ptr<USDTexturePaint::BakeOutputFiles> landed = bakeOutputFilesOf(paint);
    ASSERT_TRUE(bakeOverOnTheQueue(landed, target, "the landed bake", &error)) << error;
    USDTexturePaint::settleBakeOutputFiles(*landed);
    // A later bake of the same file that was then dropped.
    std::shared_ptr<USDTexturePaint::BakeOutputFiles> dropped = bakeOutputFilesOf(paint);
    ASSERT_TRUE(bakeOverOnTheQueue(dropped, target, "the dropped bake", &error)) << error;

    std::string swapError;
    EXPECT_FALSE(USDTexturePaint::swapBakeOutputFiles(landed.get(), true, &swapError)) << "an undo never moves a file another bake holds";
    EXPECT_NE(std::string::npos, swapError.find("Paint1")) << swapError;
    EXPECT_EQ("the dropped bake", readText(target));

    std::shared_ptr<bool> undone = std::make_shared<bool>(false);
    std::shared_ptr<std::string> undoError = std::make_shared<std::string>();
    {
        RollbackGate gate;
        (void)USDTexturePaint::enqueueBakeOutputRollback(dropped, std::shared_ptr<std::atomic<std::uint64_t>>());
        ASSERT_TRUE(gate.waitUntilHeld(10000));
        const USDTexturePaintFileTicket undo = USDTexturePaintFileQueue::submit([landed, undone, undoError](bool) {
            *undone = USDTexturePaint::swapBakeOutputFiles(landed.get(), true, undoError.get());
        });
        gate.release();
        ASSERT_TRUE(USDTexturePaintFileQueue::wait(undo));
    }
    ASSERT_TRUE(*undone) << *undoError;
    EXPECT_EQ("the original", readText(target)) << "the rollback put the landed bake's file back, then the undo the original";
    EXPECT_FALSE(std::filesystem::exists(target + ".pre-bake"));

    USDTexturePaint::discardBakeOutputFiles(*landed);
    EXPECT_FALSE(std::filesystem::exists(dir.path().toStdString() + "/.usdtexturepaint-undo"));
}

TEST_F(USDTexturePaintPart4, ABakeRemovesOnlyTheTemporaryFilesOfEndedProcessesOfThisPidNamespace)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string target = dir.path().toStdString() + "/texture.1001.exr";
    const std::string& space = USDTexturePaint::bakeProcessSpace();
    ASSERT_EQ(12u, space.size()) << "a short token, whatever the host name";
    EXPECT_EQ(std::string::npos, space.find_first_not_of("0123456789abcdef")) << space;
    const long self = (long)::getpid();
    unsigned long long started = 0;
    ASSERT_TRUE(USDTexturePaint::processStartTime(self, &started));

    const pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        ::_exit(0);
    }
    int status = 0;
    ASSERT_EQ(child, ::waitpid(child, &status, 0));
    const long ended = (long)child;
    unsigned long long unused = 0;
    ASSERT_FALSE(USDTexturePaint::processStartTime(ended, &unused));

    const std::string otherSpace = (space == "000000000000") ? std::string("ffffffffffff") : std::string("000000000000");
    const std::string dead = USDTexturePaint::bakeTempPath(target, space, ended, started, 1);
    const std::string earlierRun = USDTexturePaint::bakeTempPath(target, space, self, started + 1, 2);
    const std::string live = USDTexturePaint::bakeTempPath(target, space, self, started, 3);
    const std::string elsewhere = USDTexturePaint::bakeTempPath(target, otherSpace, ended, started, 4);
    for (const std::string& path : { dead, earlierRun, live, elsewhere }) {
        std::ofstream(path.c_str()) << "partial";
        ASSERT_TRUE(std::filesystem::exists(path)) << path;
    }

    USDTexturePaint::removeStaleBakeTemps(dir.path().toStdString());
    EXPECT_FALSE(std::filesystem::exists(dead)) << "the process that wrote it has ended";
    EXPECT_FALSE(std::filesystem::exists(earlierRun)) << "this pid then named an earlier process, started at another time";
    EXPECT_TRUE(std::filesystem::exists(live)) << "this process may still rename it";
    EXPECT_TRUE(std::filesystem::exists(elsewhere)) << "its pid names a process of another pid namespace";
}

TEST_F(USDTexturePaintPart1, ShuttingDownStopsEveryBakerAndPutsBackTheFilesOfABakeThatNeverLanded)
{
    // Destroyed last, whatever fails first, so that the tests after this one bake again.
    struct RestartAfterShutdown {
        ~RestartAfterShutdown()
        {
            USDTexturePaintBaker::restartForTesting();
        }
    } restart;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    startBakeOutputWithoutLanding(effect);
    // Running once the bake has written its files, and only cancellation ends it; nothing pumps
    // the main thread meanwhile, so the bake's completion is still queued when shutting down.
    std::atomic<bool> started(false);
    USDTexturePaintBaker::Bake marker;
    marker.work = [&](USDTexturePaintBaker::Context& context) {
        started = true;
        const Clock::time_point deadline = Clock::now() + std::chrono::seconds(120);
        while (!context.cancelled() && (Clock::now() < deadline)) {
            QThread::msleep(2);
        }

        return false;
    };
    ASSERT_TRUE(effect->getBaker()->enqueue(marker));
    const Clock::time_point deadline = Clock::now() + std::chrono::seconds(60);
    while (!started.load() && (Clock::now() < deadline)) {
        QThread::msleep(5);
    }
    ASSERT_TRUE(started.load());
    ASSERT_TRUE(std::filesystem::exists(dir.path().toStdString() + "/out.1002.exr"));

    USDTexturePaintBaker::shutdownAll();
    EXPECT_FALSE(effect->getBaker()->isRunning()) << "the baker is joined";
    EXPECT_FALSE(USDTexturePaintFileQueue::isThreadRunningForTesting()) << "the file queue is drained and joined";
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.5f, 0.5f, 0.5f, 1.f, "the file before the bake");
    EXPECT_FALSE(std::filesystem::exists(dir.path().toStdString() + "/out.1002.exr"));
    EXPECT_FALSE(std::filesystem::exists(dir.path().toStdString() + "/.usdtexturepaint-undo"));
    EXPECT_TRUE(bakeTemps(dir).empty());
}

TEST_F(USDTexturePaintPart2, PasteOfAPasteReplacesTheSuffixAndKeepsEmptyPathsEmpty)
{
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(getUSDTexturePaint(source)));
    getKnob<KnobOutputFile>(source, kUSDTexturePaintParamBakeOutputPath)->setValue("/shots/textures/painted.<UDIM>.exr");
    getKnob<KnobOutputFile>(source, kUSDTexturePaintParamBakeInputsPath)->setValue(std::string());

    NodePtr copy = pasteNode(getApp(), source);
    ASSERT_TRUE(bool(getUSDTexturePaint(copy)));
    NodePtr copyOfCopy = pasteNode(getApp(), copy);
    ASSERT_TRUE(bool(getUSDTexturePaint(copyOfCopy)));

    EXPECT_EQ("/shots/textures/painted_" + qualifiedFileName(copy) + ".<UDIM>.exr", getKnob<KnobOutputFile>(copy, kUSDTexturePaintParamBakeOutputPath)->getValue());
    EXPECT_EQ("/shots/textures/painted_" + qualifiedFileName(copyOfCopy) + ".<UDIM>.exr", getKnob<KnobOutputFile>(copyOfCopy, kUSDTexturePaintParamBakeOutputPath)->getValue());
    EXPECT_TRUE(getKnob<KnobOutputFile>(copy, kUSDTexturePaintParamBakeInputsPath)->getValue().empty());
    EXPECT_TRUE(getKnob<KnobOutputFile>(copyOfCopy, kUSDTexturePaintParamBakeInputsPath)->getValue().empty());
}

TEST_F(USDTexturePaintPart3, PasteOfAPasteIntoAnotherGroupReplacesTheGroupQualifiedSuffix)
{
    AppInstancePtr app = getApp();
    const NodeCollectionPtr project = app->getProject();
    // Group names holding "_" themselves, and one that ends another: "grp" ends "fx_grp".
    const std::vector<std::pair<std::string, std::string>> pairs = { { "Outer", "Other" }, { "grp", "lt_grp" }, { "fx_grp", "Other2" } };
    for (const std::pair<std::string, std::string>& pair : pairs) {
        SCOPED_TRACE(pair.first + " then " + pair.second);
        std::vector<NodePtr> groups;
        for (const std::string& name : { pair.first, pair.second }) {
            CreateNodeArgs args(PLUGINID_NATRON_GROUP, project);
            args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
            args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
            NodePtr group = app->createNode(args);
            ASSERT_TRUE(bool(group));
            ASSERT_EQ(name, group->getScriptName());
            groups.push_back(group);
        }
        NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
        ASSERT_TRUE(bool(getUSDTexturePaint(source)));
        getKnob<KnobOutputFile>(source, kUSDTexturePaintParamBakeOutputPath)->setValue("/shots/textures/painted.<UDIM>.exr");

        NodePtr copy = pasteNode(app, source, std::dynamic_pointer_cast<NodeCollection>(groups[0]->getEffectInstance()));
        ASSERT_TRUE(bool(getUSDTexturePaint(copy)));
        ASSERT_NE(std::string::npos, qualifiedFileName(copy).find(pair.first + "_")) << "the copy's name is qualified by its group";
        EXPECT_EQ("/shots/textures/painted_" + qualifiedFileName(copy) + ".<UDIM>.exr", getKnob<KnobOutputFile>(copy, kUSDTexturePaintParamBakeOutputPath)->getValue());

        NodePtr copyOfCopy = pasteNode(app, copy, std::dynamic_pointer_cast<NodeCollection>(groups[1]->getEffectInstance()));
        ASSERT_TRUE(bool(getUSDTexturePaint(copyOfCopy)));
        EXPECT_EQ("/shots/textures/painted_" + qualifiedFileName(copyOfCopy) + ".<UDIM>.exr", getKnob<KnobOutputFile>(copyOfCopy, kUSDTexturePaintParamBakeOutputPath)->getValue()) << "nothing of the first group's qualified name is left";
    }
}

TEST_F(USDTexturePaintPart4, AClaimedTileDirectoryIsNeverPrunedAndExcludesOtherClaimsOfTheProcess)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string root = dir.path().toStdString();
    const std::string id = "held";
    const std::string shared = USDTexturePaintCache::tileDirectory(root, id, 0);
    const std::filesystem::file_time_type::clock::time_point old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * 40);
    ASSERT_TRUE(std::filesystem::create_directories(shared));
    // Made beforehand, so that only the claim itself can change the directory's time.
    std::ofstream((shared + "/.lock").c_str()) << "";
    std::filesystem::last_write_time(shared, old);

    std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> first = USDTexturePaintCache::claimTileDirectory(root, id, true);
    ASSERT_TRUE(bool(first));
    ASSERT_TRUE(first->isShared());
    EXPECT_GT(std::filesystem::last_write_time(shared), old + std::chrono::hours(24 * 39)) << "a claim touches the directory";

    std::filesystem::last_write_time(shared, old);
    USDTexturePaintCache::pruneDeadProcessDirectories(root, 30);
    ASSERT_TRUE(std::filesystem::exists(shared)) << "a held directory is in use, however old";
    EXPECT_TRUE(first->isShared());
    EXPECT_EQ(shared, first->getPath());

    std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> second = USDTexturePaintCache::claimTileDirectory(root, id, true);
    ASSERT_TRUE(bool(second));
    EXPECT_FALSE(second->isShared()) << "two claims of one process exclude each other";
    second.reset();
    std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> third = USDTexturePaintCache::claimTileDirectory(root, id, true);
    ASSERT_TRUE(bool(third));
    EXPECT_FALSE(third->isShared()) << "releasing one claim leaves the other held";
    third.reset();

    first.reset();
    std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> again = USDTexturePaintCache::claimTileDirectory(root, id, true);
    ASSERT_TRUE(bool(again));
    EXPECT_TRUE(again->isShared());
}

namespace {
// Whether a child process gets id's shared tile directory under root: 1 when it does, 0 when not,
// -1 when the child cannot be run or does not finish. Forked rather than a re-run of this binary,
// which would load every plug-in again for one claim. A forked copy of a threaded process may only
// use what no other thread held at the fork: the child only claims and exits, glibc makes malloc
// safe across fork, and no other thread of the test claims tile directories meanwhile. Should one
// ever do so, the deadline turns the hung child into a failure, never a hung test.
int
childGetsSharedTileDirectory(const std::string& root,
                             const std::string& id)
{
    const pid_t child = ::fork();
    if (child < 0) {
        return -1;
    }
    if (child == 0) {
        USDTexturePaintCache::forgetProcessClaimsForTesting();
        int code = 2;
        {
            std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> claim = USDTexturePaintCache::claimTileDirectory(root, id, true);
            if (claim) {
                code = claim->isShared() ? 1 : 0;
            }
        }
        ::_exit(code);
    }
    const Clock::time_point deadline = Clock::now() + std::chrono::seconds(20);
    int status = 0;
    for (;;) {
        const pid_t done = ::waitpid(child, &status, WNOHANG);
        if (done == child) {
            break;
        }
        if ((done < 0) || (Clock::now() > deadline)) {
            ::kill(child, SIGKILL);
            ::waitpid(child, &status, 0);

            return -1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!WIFEXITED(status) || (WEXITSTATUS(status) > 1)) {
        return -1;
    }

    return WEXITSTATUS(status);
}
} // anon namespace

TEST_F(USDTexturePaintPart1, ATileDirectoryClaimExcludesClaimsOfThisProcessAndOthersWithEitherLockKind)
{
    struct LockKindReset {
        ~LockKindReset() { USDTexturePaintCache::setRecordLocksForTesting(false); }
    } reset;
    for (bool recordLocks : { false, true }) {
        SCOPED_TRACE(recordLocks ? "record locks" : "flock");
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        const std::string root = dir.path().toStdString();
        const std::string id = "held";
        USDTexturePaintCache::setRecordLocksForTesting(recordLocks);

        std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> first = USDTexturePaintCache::claimTileDirectory(root, id, true);
        ASSERT_TRUE(bool(first));
        ASSERT_TRUE(first->isShared());
        EXPECT_EQ(0, childGetsSharedTileDirectory(root, id)) << "another process cannot get a held directory";

        std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> second = USDTexturePaintCache::claimTileDirectory(root, id, true);
        ASSERT_TRUE(bool(second));
        EXPECT_FALSE(second->isShared()) << "two claims of one process exclude each other";
        second.reset();
        // A record lock goes with any descriptor of its file that its process closes.
        EXPECT_EQ(0, childGetsSharedTileDirectory(root, id)) << "releasing one claim leaves the other's lock held";
        std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> third = USDTexturePaintCache::claimTileDirectory(root, id, true);
        ASSERT_TRUE(bool(third));
        EXPECT_FALSE(third->isShared()) << "releasing one claim leaves the other held in the process";
        third.reset();

        first.reset();
        EXPECT_EQ(1, childGetsSharedTileDirectory(root, id)) << "a released directory goes to the next process";
        std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> again = USDTexturePaintCache::claimTileDirectory(root, id, true);
        ASSERT_TRUE(bool(again));
        EXPECT_TRUE(again->isShared());
        again.reset();
    }
}

TEST_F(USDTexturePaintPart2, ASessionWhoseStrokesRenderNothingTouchesNoTexelOfTheView)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    NodePtr viewNode = effect->getSessionView(session);
    ASSERT_TRUE(bool(viewNode));

    // A stroke far outside the view. Its merge is wired over the view, which has an image wherever
    // the view does, so no wired session renders nothing: cutting the merge from the view leaves
    // the stroke alone, which is the only way to reach the path for strokes that render nothing.
    RotoStrokeItemPtr stroke = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "away", 20., 20.);
    NodePtr merge = stroke->getMergeNode();
    ASSERT_TRUE(bool(merge));
    merge->disconnectInput(0);
    ASSERT_FALSE(bool(merge->getInput(0)));
    const unsigned int level = USDTexturePaintView::bufferMipmapLevel(effect->getBufferResolution());
    const RectI pixels = USDTexturePaintView::paintSpaceBounds(viewCamera().aspect).toPixelEnclosing(level, 1.);
    ImagePtr strokes;
    RectI rendered;
    ASSERT_TRUE(renderNodeImageIfAny(merge, 1., ViewIdx(0), level, pixels, ImageLayerDesc::getRGBAComponents(), &strokes, &rendered));
    ASSERT_FALSE(bool(strokes)) << "the strokes render nothing";

    USDTexturePaint::SessionBuffer buffer;
    std::string error;
    ASSERT_TRUE(effect->renderSessionBufferFrom(viewNode, session, ImageLayerDesc::getRGBAComponents(), 1., ViewIdx(0), &buffer, &error)) << error;
    ASSERT_EQ((std::size_t)buffer.width * (std::size_t)buffer.height, buffer.touched.size());
    for (std::uint8_t touched : buffer.touched) {
        ASSERT_EQ(0, touched);
    }
    expectColor(pixelAt(buffer, kRedU, 0.5), 1.f, 0.f, 0.f, 1.f, "the view's red quad");
    expectColor(pixelAt(buffer, kBlueU, 0.5), 0.f, 0.f, 1.f, 1.f, "the view's blue quad");
}

TEST_F(USDTexturePaintPart3, UndoingABakeWhileALaterBakeIsQueuedIsRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::vector<std::string> files;
    UndoCommandPtr first = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(first));
    first->redo();

    RotoLayerPtr later = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(later));
    setColor(addBrushStroke(paint, later, eRotoStrokeTypeSolid, "later", kRedU, 0.5), 0., 0., 1.);

    // The baker runs one bake at a time, in order: held by the marker, the later bake is still
    // queued when the undo is asked for, and the undo's swap runs after it.
    std::atomic<bool> release(false);
    USDTexturePaintBaker::Bake marker;
    marker.work = [&](USDTexturePaintBaker::Context&) {
        const Clock::time_point deadline = Clock::now() + std::chrono::seconds(60);
        while (!release.load() && (Clock::now() < deadline)) {
            QThread::msleep(2);
        }

        return true;
    };
    ASSERT_TRUE(effect->getBaker()->enqueue(marker));
    ASSERT_TRUE(effect->enqueueBakeOutput(1., ViewIdx(0)));
    first->undo();
    EXPECT_FALSE(paint->hasPersistentMessage()) << "the undo waits for the bake instead of being refused at once";
    release = true;
    ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 60000));

    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 0.f, 1.f, 1.f, "the later bake, which the refused undo left");
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session)) << "the refused undo changes nothing";
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(later));
    EXPECT_TRUE(paint->hasPersistentMessage());
    const std::string record = getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue();
    EXPECT_FALSE(record.empty());

    // The undo never happened, so redoing the bake has nothing to do.
    undoBakeOutput(paint, first, false);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 0.f, 1.f, 1.f, "the later bake, which the redo left");
    EXPECT_EQ(record, getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue());
}

namespace {
// Holds paint's baker on a bake of its own until release is set, so that what is enqueued after
// it is still queued.
void
holdBaker(USDTexturePaint* effect,
          std::atomic<bool>* release)
{
    USDTexturePaintBaker::Bake marker;
    marker.work = [release](USDTexturePaintBaker::Context&) {
        const Clock::time_point deadline = Clock::now() + std::chrono::seconds(60);
        while (!release->load() && (Clock::now() < deadline)) {
            QThread::msleep(2);
        }

        return true;
    };
    ASSERT_TRUE(effect->getBaker()->enqueue(marker));
}

// Waits until every bake paint's baker ran before now has finished and its result, landed or
// dropped, has reached the main thread.
bool
drainBaker(USDTexturePaint* effect)
{
    const std::shared_ptr<std::atomic<bool>> done = std::make_shared<std::atomic<bool>>(false);
    USDTexturePaintBaker::Bake marker;
    marker.work = [](USDTexturePaintBaker::Context&) {
        return true;
    };
    marker.completion = [done](bool) {
        *done = true;
    };
    if (!effect->getBaker()->enqueue(marker)) {
        return false;
    }

    return pumpUntil([&]() { return done->load(); }, 60000);
}

/**
 * Lets the file queue's steps through one at a time, as allowed, holding the rest before they
 * run. Shared with the hook, which may still be returning when the gate goes.
 **/
class StepGate {
public:
    StepGate()
        : _state(std::make_shared<State>())
    {
        const std::shared_ptr<State> state = _state;
        USDTexturePaintFileQueue::setBeforeWorkHookForTesting([state]() {
            std::unique_lock<std::mutex> lock(state->mutex);
            ++state->arrived;
            state->changed.notify_all();
            state->changed.wait(lock, [&state]() { return state->open || (state->passed < state->allowed); });
            ++state->passed;
        });
    }

    ~StepGate()
    {
        open();
        USDTexturePaintFileQueue::setBeforeWorkHookForTesting(std::function<void()>());
    }

    // Whether count steps have reached the gate, through it or held at it, within timeoutMs.
    bool waitUntilArrived(int count,
                          int timeoutMs)
    {
        std::unique_lock<std::mutex> lock(_state->mutex);

        return _state->changed.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this, count]() { return _state->arrived >= count; });
    }

    void allowOne()
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        ++_state->allowed;
        _state->changed.notify_all();
    }

    void open()
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        _state->open = true;
        _state->changed.notify_all();
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        int arrived = 0;
        int allowed = 0;
        int passed = 0;
        bool open = false;
    };
    std::shared_ptr<State> _state;
};

std::string
persistentMessageOf(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return message.toStdString();
}

/**
 * Enqueues a Bake Output of effect and pumps the main thread only until the bake has taken its
 * snapshot there and reached its first file step, so that its completion stays queued for as long
 * as the caller does not pump.
 **/
void
startBakeOutputWithoutLanding(USDTexturePaint* effect)
{
    StepGate gate;
    ASSERT_TRUE(effect->enqueueBakeOutput(1., ViewIdx(0)));
    ASSERT_TRUE(pumpUntil([&]() { return gate.waitUntilArrived(1, 0); }, 60000)) << "the bake writes its files";
}
} // anon namespace

TEST_F(USDTexturePaintPart4, AnUndoDroppedBeforeItsFileStepRunsLeavesTheFilesAndTheRecord)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();
    const std::string record = getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue();

    {
        RollbackGate gate;
        command->undo();
        ASSERT_TRUE(pumpUntil([&]() { return gate.waitUntilHeld(0); }, 30000)) << "the undo's file step is next";
        effect->quitBackgroundWork(true);
        ASSERT_TRUE(drainBaker(effect));
        gate.release();
        ASSERT_TRUE(pumpUntil([]() { return USDTexturePaintFileQueue::isIdleForTesting(); }, 30000));
    }
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the bake, which the dropped undo left");
    EXPECT_EQ(record, getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue());
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));

    // Still applied: a redo has nothing to do, and an undo puts back what the bake replaced.
    undoBakeOutput(paint, command, false);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the bake, which the redo left");
    undoBakeOutput(paint, command, true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.5f, 0.5f, 0.5f, 1.f, "the file before the bake");
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
}

namespace {
/**
 * Drops paint's undo of command after its file step has run and before its result reaches the
 * main thread, then lets the step that puts the files back run. target must hold mid-grey before
 * the bake.
 **/
void
dropUndoAfterItsFileStep(const NodePtr& paint,
                         const UndoCommandPtr& command,
                         const std::string& target)
{
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    StepGate gate;
    command->undo();
    ASSERT_TRUE(pumpUntil([&]() { return gate.waitUntilArrived(1, 0); }, 30000)) << "the undo's file step is next";
    // Behind the undo's step: once it reaches the gate, that step has run.
    (void)USDTexturePaintFileQueue::submit([](bool) { });
    gate.allowOne();
    ASSERT_TRUE(gate.waitUntilArrived(2, 30000));
    const BufferPixel undone = bakedTexelAt(target, kSmallTile, 0.5, 0.5);
    const float grey[4] = { 0.5f, 0.5f, 0.5f, 1.f };
    for (int c = 0; c < 4; ++c) {
        EXPECT_NEAR(grey[c], undone.rgba[c], 1e-3) << "the undo's step put back the file before the bake, channel " << c;
    }
    effect->quitBackgroundWork(true);
    ASSERT_TRUE(drainBaker(effect));
    gate.open();
    ASSERT_TRUE(pumpUntil([]() { return USDTexturePaintFileQueue::isIdleForTesting(); }, 30000));
}
} // anon namespace

TEST_F(USDTexturePaintPart1, AnUndoDroppedAfterItsFileStepRanPutsTheFilesBack)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();
    const std::string record = getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue();

    dropUndoAfterItsFileStep(paint, command, red);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the bake, which the dropped undo put back");
    EXPECT_EQ(record, getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue());
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));

    undoBakeOutput(paint, command, true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.5f, 0.5f, 0.5f, 1.f, "the file before the bake, which a later undo put back");
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
}

TEST_F(USDTexturePaintPart2, AnUndoDroppedAfterItsFileStepRanThatCannotPutTheFilesBackLeavesTheBakeUndone)
{
    struct FailReverses {
        FailReverses()
        {
            USDTexturePaint::setFailReverseSwapsForTesting(true);
        }

        ~FailReverses()
        {
            USDTexturePaint::setFailReverseSwapsForTesting(false);
        }
    };
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    const std::string before = getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue();

    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();
    ASSERT_TRUE(USDTexturePaint::isSessionFrozen(session));

    {
        FailReverses failing;
        dropUndoAfterItsFileStep(paint, command, red);
        EXPECT_TRUE(pumpUntil([&]() { return getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue() == before; }, 30000)) << "the record follows the files";
    }
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.5f, 0.5f, 0.5f, 1.f, "the file before the bake, which the undo left");
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
    const std::string message = persistentMessageOf(paint);
    EXPECT_NE(std::string::npos, message.find("could not be moved back")) << message;
    EXPECT_NE(std::string::npos, message.find("stays undone")) << message;

    // The node knows the bake is undone: an undo has nothing to do, and a redo brings it back.
    undoBakeOutput(paint, command, true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.5f, 0.5f, 0.5f, 1.f, "the file before the bake, which the undo left");
    undoBakeOutput(paint, command, false);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the bake, which the redo brought back");
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));
}

TEST_F(USDTexturePaintPart3, AnUndoQueuedBehindAFailedBakeOutputLandsOnceItEnds)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    const std::string before = getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue();
    std::vector<std::string> files;
    UndoCommandPtr first = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(first));
    first->redo();

    // Under a regular file, where no tile can be written.
    const std::string blocker = dir.path().toStdString() + "/blocker";
    std::ofstream(blocker.c_str()) << "not a directory";
    getKnob<KnobOutputFile>(paint, kUSDTexturePaintParamBakeOutputPath)->setValue(blocker + "/out.<UDIM>.exr");

    std::atomic<bool> release(false);
    holdBaker(effect, &release);
    ASSERT_TRUE(effect->enqueueBakeOutput(1., ViewIdx(0)));
    first->undo();
    release = true;
    ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 60000));

    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.5f, 0.5f, 0.5f, 1.f, "the file before the bake, which the undo put back");
    EXPECT_EQ(before, getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue()) << "the record before the first bake";
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_TRUE(bakeTemps(dir).empty());
}

TEST_F(USDTexturePaintPart4, EveryPathToAClaimedFileFindsItsClaim)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string base = dir.path().toStdString();
    std::filesystem::create_directories(base + "/a");
    std::filesystem::create_directory_symlink(base + "/a", base + "/link");
    const std::uint64_t first = USDTexturePaintFileQueue::newId();
    const std::uint64_t second = USDTexturePaintFileQueue::newId();
    USDTexturePaintFileQueue::setOwnerName(first, "Group1.PaintA");
    USDTexturePaintFileQueue::setOwnerName(second, "Group1.PaintB");
    const std::uint64_t firstBake = USDTexturePaintFileQueue::newId();
    const std::uint64_t secondBake = USDTexturePaintFileQueue::newId();

    std::uint64_t holder = 0;
    ASSERT_EQ(USDTexturePaintFileQueue::eClaimResultTaken, USDTexturePaintFileQueue::claim(firstBake, first, USDTexturePaintFileQueue::claimKey(base + "/a/x.exr"), &holder));
    for (const std::string& alias : { base + "/a/../a/x.exr", base + "/link/x.exr", base + "//a/./x.exr", base + "/missing/../a/x.exr" }) {
        EXPECT_EQ(USDTexturePaintFileQueue::claimKey(base + "/a/x.exr"), USDTexturePaintFileQueue::claimKey(alias)) << alias;
        holder = 0;
        EXPECT_EQ(USDTexturePaintFileQueue::eClaimResultHeldByAnotherOwner, USDTexturePaintFileQueue::claim(secondBake, second, USDTexturePaintFileQueue::claimKey(alias), &holder)) << alias;
        EXPECT_EQ(first, holder) << alias;
        EXPECT_EQ("Group1.PaintA", USDTexturePaintFileQueue::getOwnerName(holder)) << alias;
    }
    EXPECT_NE(USDTexturePaintFileQueue::claimKey(base + "/a/y.exr"), USDTexturePaintFileQueue::claimKey(base + "/a/x.exr"));

    USDTexturePaintFileQueue::forgetOwner(first);
    EXPECT_EQ("Group1.PaintA", USDTexturePaintFileQueue::getOwnerName(first)) << "a refusal still names a node whose bake holds the file";
    USDTexturePaintFileQueue::settle(firstBake);
    EXPECT_TRUE(USDTexturePaintFileQueue::getOwnerName(first).empty());
    USDTexturePaintFileQueue::settle(secondBake);
    USDTexturePaintFileQueue::forgetOwner(second);
    EXPECT_TRUE(USDTexturePaintFileQueue::getOwnerName(second).empty());
    EXPECT_EQ(USDTexturePaintFileQueue::eClaimResultTaken, USDTexturePaintFileQueue::claim(secondBake, second, USDTexturePaintFileQueue::claimKey(base + "/link/x.exr"), &holder));
    USDTexturePaintFileQueue::settle(secondBake);
}

TEST_F(USDTexturePaintPart1, TwoQueuedBakeOutputsOfANodeToTheSameFilesLandInOrder)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    writeSplitTexture(red, grey, grey);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::vector<UndoCommandPtr> commands;
    effect->setUndoCommandSinkForTesting([&commands](const UndoCommandPtr& command) {
        commands.push_back(command);
    });
    RotoLayerPtr later;
    {
        // A bake renders the strokes there are when it runs: held at its first file write, the
        // first bake has rendered before the later session is painted and the second bake queued.
        StepGate gate;
        ASSERT_TRUE(effect->enqueueBakeOutput(1., ViewIdx(0)));
        ASSERT_TRUE(pumpUntil([&]() { return gate.waitUntilArrived(1, 0); }, 60000)) << "the first bake writes its files";
        later = effect->addSession(viewCamera());
        ASSERT_TRUE(bool(later));
        setColor(addBrushStroke(paint, later, eRotoStrokeTypeSolid, "later", kRedU, 0.5), 0., 0., 1.);
        ASSERT_TRUE(effect->enqueueBakeOutput(1., ViewIdx(0)));
        EXPECT_TRUE(effect->isBaking()) << "the second bake is queued behind the first";
        gate.open();
        ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 60000));
    }
    effect->setUndoCommandSinkForTesting(std::function<void(const UndoCommandPtr&)>());

    EXPECT_FALSE(paint->hasPersistentMessage()) << persistentMessageOf(paint);
    ASSERT_EQ(2u, commands.size());
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 0.f, 1.f, 1.f, "the second bake");
    EXPECT_TRUE(bakeTemps(dir).empty());

    undoBakeOutput(paint, commands[1], true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the first bake, which the second backed up");
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(later));
    undoBakeOutput(paint, commands[0], true);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.5f, 0.5f, 0.5f, 1.f, "the file before both bakes");
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
}

TEST_F(USDTexturePaintPart2, ASessionPaintedAfterABakeOutputStartedIsNotBakedAndStaysLive)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const std::string blue = (dir.path() + QString::fromUtf8("/out.1002.exr")).toStdString();
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::vector<UndoCommandPtr> commands;
    effect->setUndoCommandSinkForTesting([&commands](const UndoCommandPtr& command) {
        commands.push_back(command);
    });
    RotoLayerPtr later;
    {
        // Held at the write of tile 1001, the bake has not rendered tile 1002 yet, which the
        // later session paints.
        StepGate gate;
        ASSERT_TRUE(effect->enqueueBakeOutput(1., ViewIdx(0)));
        ASSERT_TRUE(pumpUntil([&]() { return gate.waitUntilArrived(1, 0); }, 60000)) << "the bake writes its files";
        later = effect->addSession(viewCamera());
        ASSERT_TRUE(bool(later));
        setColor(addBrushStroke(paint, later, eRotoStrokeTypeSolid, "later", kBlueU, 0.5), 1., 1., 0.);
        gate.open();
        ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 60000));
    }

    EXPECT_FALSE(paint->hasPersistentMessage()) << persistentMessageOf(paint);
    ASSERT_EQ(1u, commands.size());
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the session the bake began with");
    EXPECT_LT(bakedTexelAt(blue, kSmallTile, 0.5, 0.5).rgba[0], 0.9f) << "the later session is not in the files";
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(later)) << "the later session stays live";

    // The next bake takes it.
    ASSERT_TRUE(effect->enqueueBakeOutput(1., ViewIdx(0)));
    ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 60000));
    effect->setUndoCommandSinkForTesting(std::function<void(const UndoCommandPtr&)>());
    EXPECT_FALSE(paint->hasPersistentMessage()) << persistentMessageOf(paint);
    expectColor(bakedTexelAt(blue, kSmallTile, 0.5, 0.5), 1.f, 1.f, 0.f, 1.f, "the later session, baked next");
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(later));
}

TEST_F(USDTexturePaintPart3, ASessionPaintedWhileABakeOutputIsQueuedIsBakedAndFrozen)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    const std::string blue = (dir.path() + QString::fromUtf8("/out.1002.exr")).toStdString();
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    std::atomic<bool> release(false);
    holdBaker(effect, &release);
    ASSERT_TRUE(effect->enqueueBakeOutput(1., ViewIdx(0)));
    RotoLayerPtr later = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(later));
    setColor(addBrushStroke(paint, later, eRotoStrokeTypeSolid, "later", kBlueU, 0.5), 1., 1., 0.);
    release = true;
    ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 60000));

    EXPECT_FALSE(paint->hasPersistentMessage()) << persistentMessageOf(paint);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the session painted before the bake was queued");
    expectColor(bakedTexelAt(blue, kSmallTile, 0.5, 0.5), 1.f, 1.f, 0.f, 1.f, "the session painted while the bake was queued");
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(later)) << "a bake freezes every session it rendered";
}

TEST_F(USDTexturePaintPart4, ABakeOutputEnqueuedAsTheNodeStopsItsBakerRunsOnceItHasStopped)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::string red = setBakeOutputPath(paint, dir);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);

    // Still running when asked to stop, the held bake keeps the baker's thread from exiting at once.
    std::atomic<bool> release(false);
    holdBaker(effect, &release);
    effect->quitBackgroundWork(true);
    ASSERT_TRUE(effect->enqueueBakeOutput(1., ViewIdx(0))) << "queued behind the restart rather than refused";
    EXPECT_FALSE(paint->hasPersistentMessage()) << persistentMessageOf(paint);
    release = true;
    ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 60000));

    EXPECT_FALSE(paint->hasPersistentMessage()) << persistentMessageOf(paint);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the bake enqueued after the stop");
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));
}

TEST_F(USDTexturePaintPart1, ABakeOutputOfFilesAnotherNodeIsBakingFailsNamingIt)
{
    QTemporaryDir dir;
    QTemporaryDir otherDir;
    ASSERT_TRUE(dir.isValid() && otherDir.isValid());
    RotoLayerPtr session;
    RotoLayerPtr otherSession;
    NodePtr paint = createPaintedQuads(dir, &session);
    NodePtr other = createPaintedQuads(otherDir, &otherSession);
    ASSERT_TRUE(paint && other);
    useSmallTiles(paint);
    useSmallTiles(other);
    const std::string red = setBakeOutputPath(paint, dir);
    (void)setBakeOutputPath(other, dir);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    setColor(addBrushStroke(other, otherSession, eRotoStrokeTypeSolid, "other", kRedU, 0.5), 0., 0., 1.);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    USDTexturePaint* otherEffect = getUSDTexturePaint(other);

    {
        RollbackGate gate;
        ASSERT_TRUE(effect->enqueueBakeOutput(1., ViewIdx(0)));
        ASSERT_TRUE(pumpUntil([&]() { return gate.waitUntilHeld(0); }, 60000)) << "the first node's tile is about to be written";
        ASSERT_TRUE(otherEffect->enqueueBakeOutput(1., ViewIdx(0)));
        ASSERT_TRUE(pumpUntil([]() { return USDTexturePaintFileQueue::getQueuedCountForTesting() >= 1; }, 60000));
        gate.release();
        ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking() && !otherEffect->isBaking(); }, 60000));
    }

    EXPECT_FALSE(paint->hasPersistentMessage()) << persistentMessageOf(paint);
    ASSERT_TRUE(other->hasPersistentMessage());
    EXPECT_NE(std::string::npos, persistentMessageOf(other).find(paint->getFullyQualifiedName())) << persistentMessageOf(other);
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "the first node's bake");
    EXPECT_TRUE(bakeTemps(dir).empty());
}

TEST_F(USDTexturePaintPart2, UndoingABakeWhoseFilesAnotherNodeIsBakingIsRefusedNamingIt)
{
    QTemporaryDir dir;
    QTemporaryDir otherDir;
    ASSERT_TRUE(dir.isValid() && otherDir.isValid());
    RotoLayerPtr session;
    RotoLayerPtr otherSession;
    NodePtr paint = createPaintedQuads(dir, &session);
    NodePtr other = createPaintedQuads(otherDir, &otherSession);
    ASSERT_TRUE(paint && other);
    useSmallTiles(paint);
    useSmallTiles(other);
    const std::string red = setBakeOutputPath(paint, dir);
    (void)setBakeOutputPath(other, dir);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5), 0., 1., 0.);
    setColor(addBrushStroke(other, otherSession, eRotoStrokeTypeSolid, "other", kRedU, 0.5), 0., 0., 1.);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    USDTexturePaint* otherEffect = getUSDTexturePaint(other);

    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();
    const std::string record = getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue();

    {
        RollbackGate gate;
        ASSERT_TRUE(otherEffect->enqueueBakeOutput(1., ViewIdx(0)));
        ASSERT_TRUE(pumpUntil([&]() { return gate.waitUntilHeld(0); }, 60000)) << "the other node's tile is about to be written";
        command->undo();
        // The undo's file step queues behind the held one, while the other node holds the file.
        ASSERT_TRUE(pumpUntil([]() { return USDTexturePaintFileQueue::getQueuedCountForTesting() >= 1; }, 60000));
        gate.release();
        ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking() && !otherEffect->isBaking(); }, 60000));
    }

    ASSERT_TRUE(paint->hasPersistentMessage());
    EXPECT_NE(std::string::npos, persistentMessageOf(paint).find(other->getFullyQualifiedName())) << persistentMessageOf(paint);
    EXPECT_EQ(record, getKnob<KnobString>(paint, kUSDTexturePaintParamBakedOutput)->getValue()) << "the refused undo changes nothing";
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));
    expectColor(bakedTexelAt(red, kSmallTile, 0.5, 0.5), 0.f, 0.f, 1.f, 1.f, "the other node's bake");
    EXPECT_TRUE(bakeTemps(dir).empty());
}

namespace {
void
setPaintOnly(const NodePtr& paint,
             bool paintOnly)
{
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamOutputMode)->setValueFromID(paintOnly ? "paintOnly" : "overBase", 0);
}
} // anon namespace

TEST_F(USDTexturePaintPart3, PaintOnlyAlphaIsTheStrokeCoverage)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    (void)setBakeInputsPath(paint, dir);
    std::vector<std::string> files;
    std::string warning;
    ASSERT_TRUE(bake(paint, &files, &warning));
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "green", kRedU, 0.5), 0., 1., 0.);

    const std::vector<float> overBase = tileTexels(renderTile(paint));
    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "over base, under the stroke");
    expectColor(texelAt(tile, 0.5, 0.9), 1.f, 0.f, 0.f, 1.f, "over base, away from the stroke");

    setPaintOnly(paint, true);
    tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "paint only, under the stroke");
    expectColor(texelAt(tile, 0.5, 0.9), 0.f, 0.f, 0.f, 0.f, "paint only, away from the stroke");

    setPaintOnly(paint, false);
    EXPECT_EQ(0u, countDifferences(overBase, tileTexels(renderTile(paint)), 1e-5f)) << "over base once switched back";
}

TEST_F(USDTexturePaintPart4, PaintOnlyBakeOutputKeepsThePaintAndLocksTheMode)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    (void)setBakeInputsPath(paint, dir);
    std::vector<std::string> inputs;
    std::string warning;
    ASSERT_TRUE(bake(paint, &inputs, &warning));
    const std::string overBasePath = setBakeOutputPath(paint, dir);
    const std::string paintPath = (dir.path() + QString::fromUtf8("/out.paint.1001.exr")).toStdString();
    setPaintOnly(paint, true);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "green", kRedU, 0.5), 0., 1., 0.);

    const std::vector<float> painted = tileTexels(renderTile(paint));
    std::vector<std::string> files;
    UndoCommandPtr command = bakeOutput(paint, &files);
    ASSERT_TRUE(bool(command));
    command->redo();
    EXPECT_NE(files.end(), std::find(files.begin(), files.end(), paintPath));
    EXPECT_NE(files.end(), std::find(files.begin(), files.end(), overBasePath));
    EXPECT_EQ(files, getUSDTexturePaint(paint)->getBakedOutputFiles());
    EXPECT_TRUE(USDTexturePaint::isSessionFrozen(session));

    std::vector<float> baked;
    bool resampled = true;
    std::string error;
    ASSERT_TRUE(MaterialBake::readBaseTile(paintPath, kSmallTile, &baked, &resampled, &error)) << error;
    EXPECT_EQ(0u, countDifferences(painted, baked, 1e-3f));
    EXPECT_EQ(0u, countDifferences(painted, tileTexels(renderTile(paint)), 1e-3f)) << "paint only after the bake";
    expectColor(bakedTexelAt(overBasePath, kSmallTile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "over base file under the stroke");
    expectColor(bakedTexelAt(overBasePath, kSmallTile, 0.5, 0.9), 1.f, 0.f, 0.f, 1.f, "over base file away from the stroke");

    KnobChoicePtr mode = getKnob<KnobChoice>(paint, kUSDTexturePaintParamOutputMode);
    EXPECT_FALSE(mode->isEnabled(0)) << "locked while the bake is in effect";
    undoBakeOutput(paint, command, true);
    EXPECT_TRUE(mode->isEnabled(0)) << "free once the bake is undone";
    EXPECT_FALSE(USDTexturePaint::isSessionFrozen(session));
    undoBakeOutput(paint, command, false);
    EXPECT_FALSE(mode->isEnabled(0)) << "locked again on redo";

    const std::string name = paint->getScriptName();
    ProjectPtr project = getApp()->getProject();
    const QString dirPath = dir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("texture-paint-paint-only.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    mode.reset();
    command.reset();
    session.reset();
    paint.reset();
    project->reset(false, true);
    appPTR->clearAllCaches();
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_FALSE(getKnob<KnobChoice>(loaded, kUSDTexturePaintParamOutputMode)->isEnabled(0)) << "locked once loaded";
    EXPECT_EQ(0u, countDifferences(baked, tileTexels(renderTile(loaded)), 1e-3f)) << "paint only once loaded";
}

TEST_F(USDTexturePaintPart1, PaintThroughInputsAreBg2ToBg10)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(node));
    USDTexturePaint* effect = getUSDTexturePaint(node);
    ASSERT_TRUE(effect);

    EXPECT_EQ(std::string("Scene"), effect->getInputLabel(0));
    for (int i = 1; i <= 9; ++i) {
        const std::string label = "Bg" + std::to_string(i + 1);
        EXPECT_EQ(label, effect->getInputLabel(i));
        EXPECT_TRUE(effect->isInputOptional(i)) << label;

        std::string prefix = label;
        prefix[0] = (char)std::tolower((unsigned char)prefix[0]);
        KnobIPtr group = node->getKnobByName(prefix);
        ASSERT_TRUE(bool(group)) << prefix;
        EXPECT_EQ(label, group->getLabel());
        for (const char* suffix : { "Projection", "Camera", "CameraPath", "FitMode", "Translate", "Rotate", "Scale" }) {
            EXPECT_TRUE(bool(node->getKnobByName(prefix + suffix))) << prefix << suffix;
        }
        EXPECT_EQ(label + " Fit Mode", node->getKnobByName(prefix + "FitMode")->getLabel());
        EXPECT_TRUE(bool(effect->getPaintThroughKnobs(i).projection.lock())) << label;
        KnobChoicePtr projection = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(prefix + "Projection"));
        ASSERT_TRUE(bool(projection)) << prefix;
        EXPECT_EQ(label + " Projection", projection->getLabel());
        EXPECT_EQ(2, projection->getNumEntries());
        EXPECT_EQ(std::string("viewport"), projection->getEntry(0).id);
        EXPECT_EQ(std::string("camera"), projection->getEntry(1).id);
    }
    KnobDoublePtr opacity = getKnob<KnobDouble>(node, "previewOpacity");
    ASSERT_TRUE(bool(opacity));
    EXPECT_EQ(std::string("Preview Opacity"), opacity->getLabel());
    EXPECT_DOUBLE_EQ(0.5, opacity->getValue());
    EXPECT_DOUBLE_EQ(0.5, effect->getPreviewOpacity());
}

TEST_F(USDTexturePaintPart2, PaintThroughKnobsSurviveSaveAndLoad)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(node));
    const std::string name = node->getScriptName();

    getKnob<KnobDouble>(node, "previewOpacity")->setValue(0.25);
    getKnob<KnobChoice>(node, "bg3Projection")->setValueFromID("camera", 0);
    getKnob<KnobString>(node, "bg3CameraPath")->setValue(std::string("/World/Cam"));
    getKnob<KnobChoice>(node, "bg3FitMode")->setValueFromID("horizontal", 0);
    getKnob<KnobDouble>(node, "bg3Translate")->setValue(0.1, ViewSpec::all(), 0);
    getKnob<KnobDouble>(node, "bg3Translate")->setValue(-0.2, ViewSpec::all(), 1);
    getKnob<KnobDouble>(node, "bg3Rotate")->setValue(30.);
    getKnob<KnobDouble>(node, "bg3Scale")->setValue(2., ViewSpec::all(), 0);
    getKnob<KnobDouble>(node, "bg3Scale")->setValue(3., ViewSpec::all(), 1);

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("paint-through.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    node.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_DOUBLE_EQ(0.25, getKnob<KnobDouble>(loaded, "previewOpacity")->getValue());
    EXPECT_EQ(std::string("camera"), getKnob<KnobChoice>(loaded, "bg3Projection")->getActiveEntry().id);
    EXPECT_EQ(std::string("/World/Cam"), getKnob<KnobString>(loaded, "bg3CameraPath")->getValue());
    EXPECT_EQ(std::string("horizontal"), getKnob<KnobChoice>(loaded, "bg3FitMode")->getActiveEntry().id);
    EXPECT_DOUBLE_EQ(0.1, getKnob<KnobDouble>(loaded, "bg3Translate")->getValue(0));
    EXPECT_DOUBLE_EQ(-0.2, getKnob<KnobDouble>(loaded, "bg3Translate")->getValue(1));
    EXPECT_DOUBLE_EQ(30., getKnob<KnobDouble>(loaded, "bg3Rotate")->getValue());
    EXPECT_DOUBLE_EQ(2., getKnob<KnobDouble>(loaded, "bg3Scale")->getValue(0));
    EXPECT_DOUBLE_EQ(3., getKnob<KnobDouble>(loaded, "bg3Scale")->getValue(1));
}

TEST_F(USDTexturePaintPart3, ChangingBg2ChangesTheTileKeyOnlyWhileALiveStrokeReadsIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    connectNodes(constant, paint, 1, true);
    KnobColorPtr color = getKnob<KnobColor>(constant, kConstantParamColor);
    ASSERT_TRUE(bool(color));

    RotoStrokeItemPtr stroke = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", kRedU, 0.5);
    KnobChoicePtr source = stroke->getBrushSourceTypeKnob();
    ASSERT_TRUE(bool(source));

    source->setValue(1);
    EXPECT_TRUE(effect->getPaintThroughInputsInUse().empty());
    const U64 unread = effect->getTileCacheKeyForTesting(1.);
    color->setValue(0.3, ViewSpec::all(), 0);
    EXPECT_EQ(unread, effect->getTileCacheKeyForTesting(1.)) << "no stroke reads Bg2";

    source->setValue(2);
    ASSERT_EQ(std::vector<int>(1, 1), effect->getPaintThroughInputsInUse());
    const U64 read = effect->getTileCacheKeyForTesting(1.);
    EXPECT_NE(unread, read);
    color->setValue(0.6, ViewSpec::all(), 0);
    EXPECT_NE(read, effect->getTileCacheKeyForTesting(1.)) << "Bg2 changed under a live stroke";

    const U64 placed = effect->getTileCacheKeyForTesting(1.);
    getKnob<KnobDouble>(paint, "bg2Rotate")->setValue(15.);
    EXPECT_NE(placed, effect->getTileCacheKeyForTesting(1.)) << "Bg2's placement changed";

    USDTexturePaint::setSessionFrozen(session, true);
    EXPECT_TRUE(effect->getPaintThroughInputsInUse().empty());
    const U64 frozen = effect->getTileCacheKeyForTesting(1.);
    color->setValue(0.9, ViewSpec::all(), 0);
    EXPECT_EQ(frozen, effect->getTileCacheKeyForTesting(1.)) << "the session is frozen";
}

namespace {
NodePtr
createPaintThroughView(const AppInstancePtr& app)
{
    CreateNodeArgs args(PLUGINID_NATRON_USDTEXTUREPAINTTHROUGHVIEW, NodeCollectionPtr());

    args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
    args.setProperty<bool>(kCreateNodeArgsPropTrustPluginID, true);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

    return app->createNode(args);
}

USDTexturePaintThroughView*
getPaintThroughView(const NodePtr& node)
{
    return node ? dynamic_cast<USDTexturePaintThroughView*>(node->getEffectInstance().get()) : nullptr;
}

// The canonical region the view reads of node: its region of definition, or the project format.
RectD
readRegion(const AppInstancePtr& app,
           const NodePtr& node,
           double time)
{
    EffectInstancePtr effect = node->getEffectInstance();
    RectD rod;
    bool isProjectFormat = false;

    if ((effect->getRegionOfDefinition_public(effect->getRenderHash(), time, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat) == eStatusFailed) || rod.isInfinite()) {
        Format format;
        app->getProject()->getProjectDefaultFormat(&format);
        rod = format.toCanonicalFormat();
    }

    return rod;
}

// node's colour plane over pixels at mipmapLevel, 4 floats per pixel, bottom-up; empty on failure.
std::vector<float>
renderPixels(const NodePtr& node,
             double time,
             unsigned int mipmapLevel,
             const RectI& pixels)
{
    RectI rendered;
    ImagePtr image = renderNodeImage(node, time, ViewIdx(0), mipmapLevel, pixels, ImageLayerDesc::getRGBAComponents(), &rendered);
    std::vector<float> rgba;

    if (!image || (image->getBitDepth() != eImageBitDepthFloat)) {
        return rgba;
    }
    const int nComps = (int)image->getComponentsCount();
    const RectI bounds = image->getBounds();
    rgba.assign((std::size_t)pixels.width() * (std::size_t)pixels.height() * 4, 0.f);
    Image::ReadAccess access(image.get());
    for (int y = pixels.y1; y < pixels.y2; ++y) {
        for (int x = pixels.x1; x < pixels.x2; ++x) {
            if (!bounds.contains(x, y)) {
                continue;
            }
            const float* in = reinterpret_cast<const float*>(access.pixelAt(x, y));
            float* out = rgba.data() + ((std::size_t)(y - pixels.y1) * (std::size_t)pixels.width() + (std::size_t)(x - pixels.x1)) * 4;
            for (int c = 0; c < std::min(nComps, 4); ++c) {
                out[c] = in[c];
            }
        }
    }

    return rgba;
}

const float*
pixelOf(const std::vector<float>& rgba,
        const RectI& pixels,
        int x,
        int y)
{
    return rgba.data() + ((std::size_t)(y - pixels.y1) * (std::size_t)pixels.width() + (std::size_t)(x - pixels.x1)) * 4;
}
} // anonymous namespace

TEST_F(USDTexturePaintPart4, PaintThroughViewViewportFitsTheInput)
{
    NodePtr view = createPaintThroughView(getApp());
    USDTexturePaintThroughView* effect = getPaintThroughView(view);
    ASSERT_TRUE(effect);
    NodePtr checker = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD));
    ASSERT_TRUE(bool(checker));
    ASSERT_TRUE(view->connectInputBase(checker, kUSDTexturePaintThroughViewInputImage));

    // Wider than the input, so the fitted input leaves transparent margins on both sides.
    SceneRaster::ExplicitCamera camera = viewCamera();
    camera.aspect = 2.5;
    effect->setCamera(camera);
    effect->setProjection(PaintThrough::eProjectionViewport);

    const unsigned int level = 3;
    const double pixelSize = 8.;
    const RectD paintSpace = USDTexturePaintView::paintSpaceBounds(camera.aspect);
    const RectI viewPixels = paintSpace.toPixelEnclosing(level, 1.);
    const std::vector<float> rendered = renderPixels(view, 1., level, viewPixels);
    ASSERT_FALSE(rendered.empty());

    const RectD region = readRegion(getApp(), checker, 1.);
    ASSERT_FALSE(region.isNull());
    const double inputAspect = region.width() / region.height();
    ASSERT_LT(inputAspect, camera.aspect);
    const RectI inputPixels = region.toPixelEnclosing(level, 1.);
    const std::vector<float> plate = renderPixels(checker, 1., level, inputPixels);
    ASSERT_FALSE(plate.empty());

    const double height = paintSpace.height();
    const double centreX = (paintSpace.x1 + paintSpace.x2) / 2.;
    const double centreY = (paintSpace.y1 + paintSpace.y2) / 2.;
    const double points[][2] = { { 0.5, 0.5 }, { 0.2, 0.3 }, { 0.8, 0.7 }, { 0.1, 0.9 }, { 0.93, 0.06 } };
    for (const auto& point : points) {
        const int x = (int)std::floor((centreX + (point[0] - 0.5) * inputAspect * height) / pixelSize);
        const int y = (int)std::floor((centreY + (point[1] - 0.5) * height) / pixelSize);
        const double u = ((x + 0.5) * pixelSize - centreX) / (inputAspect * height) + 0.5;
        const double v = ((y + 0.5) * pixelSize - centreY) / height + 0.5;
        float expected[4];
        PaintThrough::sampleBilinear(plate.data(), inputPixels.width(), inputPixels.height(), (float)u, (float)v, expected);
        const float* actual = pixelOf(rendered, viewPixels, x, y);
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(expected[c], actual[c], 1e-3) << "input (" << point[0] << ", " << point[1] << ") channel " << c;
        }
        EXPECT_NEAR(1.f, actual[3], 1e-3) << "the checker is opaque";
    }

    const int middle = viewPixels.y1 + viewPixels.height() / 2;
    for (int x : { viewPixels.x1 + 2, viewPixels.x2 - 3 }) {
        const float* margin = pixelOf(rendered, viewPixels, x, middle);
        for (int c = 0; c < 4; ++c) {
            EXPECT_EQ(0.f, margin[c]) << "margin at x " << x << " channel " << c;
        }
    }
}

TEST_F(USDTexturePaintPart1, PaintThroughViewProjectsThroughTheAnimatedCamera)
{
    QFile fixture(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad-projector.usda"));
    ASSERT_TRUE(fixture.open(QIODevice::ReadOnly));
    const QByteArray usda = fixture.readAll();
    ASSERT_FALSE(usda.isEmpty());
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + QString::fromUtf8("/projector.usda");
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(usda.size(), file.write(usda));
    file.close();

    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(reader));
    getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(path.toStdString());

    // A horizontal ramp, so the value of a plate pixel tells where across the plate it lies.
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
    ASSERT_TRUE(bool(ramp));
    const RectD region = readRegion(getApp(), ramp, 1.);
    ASSERT_FALSE(region.isNull());
    const double middleY = (region.y1 + region.y2) / 2.;
    KnobDoublePtr point0 = getKnob<KnobDouble>(ramp, kRampParamPoint0);
    KnobDoublePtr point1 = getKnob<KnobDouble>(ramp, kRampParamPoint1);
    KnobColorPtr color0 = getKnob<KnobColor>(ramp, kRampParamColor0);
    KnobColorPtr color1 = getKnob<KnobColor>(ramp, kRampParamColor1);
    ASSERT_TRUE(point0 && point1 && color0 && color1);
    point0->setValue(region.x1, ViewSpec::all(), 0);
    point0->setValue(middleY, ViewSpec::all(), 1);
    point1->setValue(region.x2, ViewSpec::all(), 0);
    point1->setValue(middleY, ViewSpec::all(), 1);
    for (int c = 0; c < 4; ++c) {
        color0->setValue((c == 3) ? 1. : 0., ViewSpec::all(), c);
        color1->setValue(1., ViewSpec::all(), c);
    }

    NodePtr view = createPaintThroughView(getApp());
    USDTexturePaintThroughView* effect = getPaintThroughView(view);
    ASSERT_TRUE(effect);
    ASSERT_TRUE(view->connectInputBase(reader, kUSDTexturePaintThroughViewInputScene));
    ASSERT_TRUE(view->connectInputBase(ramp, kUSDTexturePaintThroughViewInputImage));
    effect->setCamera(viewCamera());
    effect->setPrimPattern("//*");
    effect->setProjection(PaintThrough::eProjectionCamera);
    effect->setCameraPath("/World/Projector");
    effect->setFitMode(PaintThrough::eFitModeFill);

    const unsigned int level = 3;
    const RectI viewPixels = USDTexturePaintView::paintSpaceBounds(viewCamera().aspect).toPixelEnclosing(level, 1.);
    const std::vector<float> atOne = renderPixels(view, 1., level, viewPixels);
    const std::vector<float> atTen = renderPixels(view, 10., level, viewPixels);
    ASSERT_FALSE(atOne.empty());
    ASSERT_FALSE(atTen.empty());

    const RectI inputPixels = region.toPixelEnclosing(level, 1.);
    const std::vector<float> plate = renderPixels(ramp, 1., level, inputPixels);
    ASSERT_FALSE(plate.empty());
    float plateCentre[4];
    PaintThrough::sampleBilinear(plate.data(), inputPixels.width(), inputPixels.height(), 0.5f, 0.5f, plateCentre);

    // viewCamera() looks at the quad's centre from straight ahead, so it lies at the view's centre.
    const int centreX = viewPixels.x1 + viewPixels.width() / 2;
    const int centreY = viewPixels.y1 + viewPixels.height() / 2;
    const float* one = pixelOf(atOne, viewPixels, centreX, centreY);
    const float* ten = pixelOf(atTen, viewPixels, centreX, centreY);
    EXPECT_NEAR(plateCentre[0], one[0], 0.02) << "the quad's centre takes the plate's centre at frame 1";
    EXPECT_NEAR(1.f, one[3], 1e-3);
    EXPECT_GT(std::abs(one[0] - ten[0]), 0.1f) << "the projector moved between frames 1 and 10";

    const float* offQuad = pixelOf(atOne, viewPixels, viewPixels.x1 + viewPixels.width() / 20, centreY);
    for (int c = 0; c < 4; ++c) {
        EXPECT_EQ(0.f, offQuad[c]) << "no mesh, channel " << c;
    }
}

// A paint node over the projector scene whose Bg2 is a horizontal ramp read through the animated
// projector camera, with one Reveal stroke across the quad's centre.
#define PAINT_THROUGH_PROJECTOR_SETUP(textureMode)                                                        \
    QFile fixture(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad-projector.usda"));     \
    ASSERT_TRUE(fixture.open(QIODevice::ReadOnly));                                                       \
    const QByteArray usda = fixture.readAll();                                                            \
    ASSERT_FALSE(usda.isEmpty());                                                                         \
    QTemporaryDir dir;                                                                                    \
    ASSERT_TRUE(dir.isValid());                                                                           \
    RotoLayerPtr session;                                                                                 \
    NodePtr paint = createPaintedScene(dir, usda.constData(), &session);                                  \
    ASSERT_TRUE(bool(paint));                                                                             \
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));                                   \
    ASSERT_TRUE(bool(ramp));                                                                              \
    const RectD region = readRegion(getApp(), ramp, 1.);                                                  \
    ASSERT_FALSE(region.isNull());                                                                        \
    const double middleY = (region.y1 + region.y2) / 2.;                                                  \
    KnobDoublePtr point0 = getKnob<KnobDouble>(ramp, kRampParamPoint0);                                   \
    KnobDoublePtr point1 = getKnob<KnobDouble>(ramp, kRampParamPoint1);                                   \
    KnobColorPtr color0 = getKnob<KnobColor>(ramp, kRampParamColor0);                                     \
    KnobColorPtr color1 = getKnob<KnobColor>(ramp, kRampParamColor1);                                     \
    ASSERT_TRUE(point0 && point1 && color0 && color1);                                                    \
    point0->setValue(region.x1, ViewSpec::all(), 0);                                                      \
    point0->setValue(middleY, ViewSpec::all(), 1);                                                        \
    point1->setValue(region.x2, ViewSpec::all(), 0);                                                      \
    point1->setValue(middleY, ViewSpec::all(), 1);                                                        \
    for (int c = 0; c < 4; ++c) {                                                                         \
        color0->setValue((c == 3) ? 1. : 0., ViewSpec::all(), c);                                         \
        color1->setValue(1., ViewSpec::all(), c);                                                         \
    }                                                                                                     \
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamTextureMode)->setValueFromID(textureMode, 0);         \
    getKnob<KnobChoice>(paint, "bg2Projection")->setValueFromID("camera", 0);                             \
    getKnob<KnobString>(paint, "bg2CameraPath")->setValue(std::string("/World/Projector"));               \
    connectNodes(ramp, paint, 1, true);                                                                   \
    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", 0.5, 0.5); \
    reveal->getBrushSourceTypeKnob()->setValue(2)

TEST_F(USDTexturePaintPart2, StaticRevealThroughCameraKeepsTheFramePaintedAt)
{
    PAINT_THROUGH_PROJECTOR_SETUP("static");

    // As penDown stores them in Static mode: absolute, at the frame painted at.
    reveal->getTimeOffsetModeKnob()->setValue(1);
    reveal->getTimeOffsetKnob()->setValue(10);
    paint->getRotoContext()->refreshRotoPaintTree();

    USDTexturePaint::SessionBuffer atOne;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &atOne));
    USDTexturePaint::SessionBuffer atTen;
    {
        USDTexturePaint* effect = getUSDTexturePaint(paint);
        std::string error;
        ASSERT_TRUE(effect->renderSessionBuffer(session, ImageLayerDesc::getRGBAComponents(), 10., ViewIdx(0), &atTen, &error)) << error;
    }

    // Relative zero at frame 10 is the frame-10 projection itself.
    reveal->getTimeOffsetModeKnob()->setValue(0);
    reveal->getTimeOffsetKnob()->setValue(0);
    paint->getRotoContext()->refreshRotoPaintTree();
    USDTexturePaint::SessionBuffer frameTen;
    {
        std::string error;
        ASSERT_TRUE(getUSDTexturePaint(paint)->renderSessionBuffer(session, ImageLayerDesc::getRGBAComponents(), 10., ViewIdx(0), &frameTen, &error)) << error;
    }

    const BufferPixel one = pixelAt(atOne, 0.5, 0.5);
    const BufferPixel ten = pixelAt(atTen, 0.5, 0.5);
    const BufferPixel reference = pixelAt(frameTen, 0.5, 0.5);
    EXPECT_TRUE(one.touched);
    EXPECT_GT(std::abs(reference.rgba[0] - 0.5f), 0.1f) << "the projector has moved by frame 10";
    EXPECT_NEAR(reference.rgba[0], one.rgba[0], 0.02) << "frame 1 shows the frame-10 projection, not its own";
    EXPECT_NEAR(reference.rgba[0], ten.rgba[0], 0.02);
}

// kTwoQuads whose red quad's colour is keyed: blue at frame 1, red at 2 and green at 5.
const char* const kTwoQuadsAnimatedRed = R"usda(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Red" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2, -2, 0), (0, -2, 0), (0, 2, 0), (-2, 2, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Red>
    }

    def Mesh "Blue" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(0, -2, 0), (2, -2, 0), (2, 2, 0), (0, 2, 0)]
        texCoord2f[] primvars:st = [(1, 0), (2, 0), (2, 1), (1, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Blue>
    }

    def Scope "Looks"
    {
        def Material "Red"
        {
            token outputs:surface.connect = </World/Looks/Red/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor.timeSamples = {
                    1: (0, 0, 1),
                    2: (1, 0, 0),
                    5: (0, 1, 0),
                }
                token outputs:surface
            }
        }

        def Material "Blue"
        {
            token outputs:surface.connect = </World/Looks/Blue/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 1)
                token outputs:surface
            }
        }
    }
}
)usda";

TEST_F(USDTexturePaintPart1, StaticCloneFromTheBaseReadsTheBaseAtItsFrame)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, kTwoQuadsAnimatedRed, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamTextureMode)->setValueFromID("static", 0);
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamOutputMode)->setValueFromID("overBase", 0);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    getApp()->getTimeLine()->seekFrame(5, false, NULL, eTimelineChangeReasonOtherSeek);

    // As penDown stores it at frame 5 with a relative Time Offset of 3.
    RotoStrokeItemPtr clone = addBrushStroke(paint, session, eRotoStrokeTypeClone, "clone", kRedU, 0.5);
    clone->getBrushSourceTypeKnob()->setValue(1);
    clone->getTimeOffsetModeKnob()->setValue(1);
    clone->getTimeOffsetKnob()->setValue(2);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);

    RectI rendered;
    const ImagePtr tile = renderNodeImage(paint, 5., ViewIdx(0), 0, RectI(0, 0, kSmallTile, kSmallTile), ImageLayerDesc::getRGBAComponents(), &rendered);
    ASSERT_TRUE(bool(tile));
    // The stroke at view u = 1/3 lies at x = -1 on the red quad, which is s = 0.5 on tile 1001.
    expectColor(texelAt(tile, 0.5, 0.5), 1.f, 0.f, 0.f, 1.f, "the base at frame 2");
    expectColor(texelAt(tile, 0.1, 0.5), 0.f, 0.f, 1.f, 1.f, "the texture's own base, at its frame 1");
}

TEST_F(USDTexturePaintPart2, StaticCloneFromTheBaseAtZeroOffsetReadsTheTextureTimeBase)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, kTwoQuadsAnimatedRed, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamTextureMode)->setValueFromID("static", 0);
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamOutputMode)->setValueFromID("overBase", 0);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    getApp()->getTimeLine()->seekFrame(5, false, NULL, eTimelineChangeReasonOtherSeek);

    RotoStrokeItemPtr clone = addBrushStroke(paint, session, eRotoStrokeTypeClone, "clone", kRedU, 0.5);
    clone->getBrushSourceTypeKnob()->setValue(1);
    clone->getTimeOffsetModeKnob()->setValue(0);
    clone->getTimeOffsetKnob()->setValue(0);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);

    RectI rendered;
    const ImagePtr tile = renderNodeImage(paint, 5., ViewIdx(0), 0, RectI(0, 0, kSmallTile, kSmallTile), ImageLayerDesc::getRGBAComponents(), &rendered);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 0.f, 0.f, 1.f, 1.f, "the texture's own base, not the base at frame 5");
    expectColor(texelAt(tile, 0.1, 0.5), 0.f, 0.f, 1.f, 1.f, "the texture's own base, at its frame 1");
}

// kTwoQuadsAnimatedRed whose red quad's UVs shrink to s < 0.25 from frame 2.
const char* const kTwoQuadsAnimatedRedUvs = R"usda(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Red" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2, -2, 0), (0, -2, 0), (0, 2, 0), (-2, 2, 0)]
        texCoord2f[] primvars:st (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st.timeSamples = {
            1: [(0, 0), (1, 0), (1, 1), (0, 1)],
            2: [(0, 0), (0.25, 0), (0.25, 1), (0, 1)],
        }
        rel material:binding = </World/Looks/Red>
    }

    def Mesh "Blue" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(0, -2, 0), (2, -2, 0), (2, 2, 0), (0, 2, 0)]
        texCoord2f[] primvars:st = [(1, 0), (2, 0), (2, 1), (1, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Blue>
    }

    def Scope "Looks"
    {
        def Material "Red"
        {
            token outputs:surface.connect = </World/Looks/Red/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor.timeSamples = {
                    1: (0, 0, 1),
                    2: (1, 0, 0),
                    5: (0, 1, 0),
                }
                token outputs:surface
            }
        }

        def Material "Blue"
        {
            token outputs:surface.connect = </World/Looks/Blue/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 1)
                token outputs:surface
            }
        }
    }
}
)usda";

TEST_F(USDTexturePaintPart3, StaticCloneFromTheBaseUsesTheUvLayoutOfItsFrame)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, kTwoQuadsAnimatedRedUvs, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamTextureMode)->setValueFromID("static", 0);
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamOutputMode)->setValueFromID("overBase", 0);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    getApp()->getTimeLine()->seekFrame(5, false, NULL, eTimelineChangeReasonOtherSeek);

    RotoStrokeItemPtr clone = addBrushStroke(paint, session, eRotoStrokeTypeClone, "clone", kRedU, 0.5);
    clone->getBrushSourceTypeKnob()->setValue(1);
    clone->getTimeOffsetModeKnob()->setValue(1);
    clone->getTimeOffsetKnob()->setValue(2);
    endStroke(paint);
    awaitDirectCatchUp(paint, session);

    RectI rendered;
    const ImagePtr tile = renderNodeImage(paint, 5., ViewIdx(0), 0, RectI(0, 0, kSmallTile, kSmallTile), ImageLayerDesc::getRGBAComponents(), &rendered);
    ASSERT_TRUE(bool(tile));
    // At frame 2 the red quad covers only s < 0.25, so its red never reaches s = 0.5 there.
    const BufferPixel cloned = texelAt(tile, 0.5, 0.5);
    EXPECT_LT(cloned.rgba[0], 0.5f) << "the Base at frame 2 is laid out by frame 2's UVs, not the texture frame's";
    expectColor(texelAt(tile, 0.1, 0.5), 0.f, 0.f, 1.f, 1.f, "the texture's own base, at its frame 1");
}

TEST_F(USDTexturePaintPart3, AnimatedRevealThroughCameraFollowsTheCameraPerFrame)
{
    PAINT_THROUGH_PROJECTOR_SETUP("animated");

    reveal->getTimeOffsetModeKnob()->setValue(0);
    reveal->getTimeOffsetKnob()->setValue(0);
    paint->getRotoContext()->refreshRotoPaintTree();

    USDTexturePaint::SessionBuffer atOne;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &atOne));
    USDTexturePaint::SessionBuffer atTen;
    {
        std::string error;
        ASSERT_TRUE(getUSDTexturePaint(paint)->renderSessionBuffer(session, ImageLayerDesc::getRGBAComponents(), 10., ViewIdx(0), &atTen, &error)) << error;
    }

    const BufferPixel one = pixelAt(atOne, 0.5, 0.5);
    const BufferPixel ten = pixelAt(atTen, 0.5, 0.5);
    EXPECT_TRUE(one.touched);
    EXPECT_TRUE(ten.touched);
    EXPECT_NEAR(0.5f, one.rgba[0], 0.05) << "frame 1 projects the plate's centre onto the quad's centre";
    EXPECT_GT(std::abs(ten.rgba[0] - one.rgba[0]), 0.1f) << "each frame has its own projection";
}

#undef PAINT_THROUGH_PROJECTOR_SETUP

TEST_F(USDTexturePaintPart4, RevealFromBg2PaintsTheInputIntoTheBuffer)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    KnobColorPtr color = getKnob<KnobColor>(constant, kConstantParamColor);
    ASSERT_TRUE(bool(color));
    for (int c = 0; c < 4; ++c) {
        color->setValue((c == 0 || c == 3) ? 1. : 0., ViewSpec::all(), c);
    }
    connectNodes(constant, paint, 1, true);

    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", kBlueU, 0.5);
    reveal->getBrushSourceTypeKnob()->setValue(2);
    paint->getRotoContext()->refreshRotoPaintTree();
    EXPECT_TRUE(bool(getUSDTexturePaint(paint)->getPaintTreeRevealSource(*reveal, 2)));

    USDTexturePaint::SessionBuffer buffer;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &buffer));
    const BufferPixel revealed = pixelAt(buffer, kBlueU, 0.5);
    expectColor(revealed, 1.f, 0.f, 0.f, 1.f, "Bg2 revealed over the blue quad");
    EXPECT_TRUE(revealed.touched);
    expectColor(pixelAt(buffer, kRedU, 0.5), 1.f, 0.f, 0.f, 1.f, "the base where no stroke lands");
    EXPECT_FALSE(pixelAt(buffer, kRedU, 0.5).touched);
}

TEST_F(USDTexturePaintPart1, RevealFromAnUnconnectedInputPaintsNothing)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));

    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", kBlueU, 0.5);
    reveal->getBrushSourceTypeKnob()->setValue(2);
    paint->getRotoContext()->refreshRotoPaintTree();
    EXPECT_FALSE(bool(getUSDTexturePaint(paint)->getPaintTreeRevealSource(*reveal, 2)));

    USDTexturePaint::SessionBuffer buffer;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &buffer));
    const BufferPixel pixel = pixelAt(buffer, kBlueU, 0.5);
    expectColor(pixel, 0.f, 0.f, 1.f, 1.f, "the base under the stroke");
    EXPECT_FALSE(pixel.touched);
}

TEST_F(USDTexturePaintPart4, RevealThroughCameraLandsTheProjectedPlateInTheTile)
{
    QFile fixture(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad-projector.usda"));
    ASSERT_TRUE(fixture.open(QIODevice::ReadOnly));
    const QByteArray usda = fixture.readAll();
    ASSERT_FALSE(usda.isEmpty());
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, usda.constData(), &session);
    ASSERT_TRUE(bool(paint));

    // A horizontal ramp, so the value of a plate pixel tells where across the plate it lies.
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
    ASSERT_TRUE(bool(ramp));
    const RectD region = readRegion(getApp(), ramp, 1.);
    ASSERT_FALSE(region.isNull());
    const double middleY = (region.y1 + region.y2) / 2.;
    KnobDoublePtr point0 = getKnob<KnobDouble>(ramp, kRampParamPoint0);
    KnobDoublePtr point1 = getKnob<KnobDouble>(ramp, kRampParamPoint1);
    KnobColorPtr color0 = getKnob<KnobColor>(ramp, kRampParamColor0);
    KnobColorPtr color1 = getKnob<KnobColor>(ramp, kRampParamColor1);
    ASSERT_TRUE(point0 && point1 && color0 && color1);
    point0->setValue(region.x1, ViewSpec::all(), 0);
    point0->setValue(middleY, ViewSpec::all(), 1);
    point1->setValue(region.x2, ViewSpec::all(), 0);
    point1->setValue(middleY, ViewSpec::all(), 1);
    for (int c = 0; c < 4; ++c) {
        color0->setValue((c == 3) ? 1. : 0., ViewSpec::all(), c);
        color1->setValue(1., ViewSpec::all(), c);
    }
    getKnob<KnobChoice>(paint, "bg2Projection")->setValueFromID("camera", 0);
    getKnob<KnobString>(paint, "bg2CameraPath")->setValue(std::string("/World/Projector"));
    connectNodes(ramp, paint, 1, true);

    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", 0.5, 0.5);
    reveal->getBrushSourceTypeKnob()->setValue(2);
    paint->getRotoContext()->refreshRotoPaintTree();

    USDTexturePaint::SessionBuffer buffer;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &buffer));
    // viewCamera() looks at the quad's centre from straight ahead, which the projector sees at its plate's centre.
    const BufferPixel centre = pixelAt(buffer, 0.5, 0.5);
    EXPECT_TRUE(centre.touched);
    EXPECT_NEAR(0.5f, centre.rgba[0], 0.05) << "the plate's centre lands on the quad's centre";
    EXPECT_NEAR(1.f, centre.rgba[3], 1e-3);
}

namespace {
// A horizontal ramp, so the value of a plate pixel tells where across the plate it lies.
bool
makeHorizontalRamp(const AppInstancePtr& app,
                   const NodePtr& ramp)
{
    const RectD region = readRegion(app, ramp, 1.);
    KnobDoublePtr point0 = getKnob<KnobDouble>(ramp, kRampParamPoint0);
    KnobDoublePtr point1 = getKnob<KnobDouble>(ramp, kRampParamPoint1);
    KnobColorPtr color0 = getKnob<KnobColor>(ramp, kRampParamColor0);
    KnobColorPtr color1 = getKnob<KnobColor>(ramp, kRampParamColor1);
    if (region.isNull() || !point0 || !point1 || !color0 || !color1) {
        return false;
    }
    const double middleY = (region.y1 + region.y2) / 2.;
    point0->setValue(region.x1, ViewSpec::all(), 0);
    point0->setValue(middleY, ViewSpec::all(), 1);
    point1->setValue(region.x2, ViewSpec::all(), 0);
    point1->setValue(middleY, ViewSpec::all(), 1);
    for (int c = 0; c < 4; ++c) {
        color0->setValue((c == 3) ? 1. : 0., ViewSpec::all(), c);
        color1->setValue(1., ViewSpec::all(), c);
    }

    return true;
}

// The Direct tile against the buffered one, both of one reveal stroke at the quad's centre.
void
expectDirectRevealMatchesBuffer(const std::vector<float>& buffered,
                                const std::vector<float>& direct)
{
    ASSERT_EQ((std::size_t)kSmallTile * kSmallTile * 4, buffered.size());
    ASSERT_EQ(buffered.size(), direct.size());
    const std::size_t centre = ((std::size_t)(kSmallTile / 2) * kSmallTile + kSmallTile / 2) * 4;
    EXPECT_GT(direct[centre + 1], 0.05f) << "the plate, not the base, under the stroke";
    EXPECT_NEAR(direct[centre], direct[centre + 1], 1e-3f);
    EXPECT_NEAR(1.f, direct[centre + 3], 1e-3f);
    EXPECT_EQ(0u, countOutsideNeighbours(direct, buffered, kSmallTile, 0.02f));
    EXPECT_EQ(0u, countOutsideNeighbours(buffered, direct, kSmallTile, 0.02f));
}
} // anon namespace

TEST_F(USDTexturePaintPart2, DirectRevealMatchesBufferRevealWithinATexelOfItsEdgeInViewportProjection)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    // A buffer finer than the tile, so that its projection blurs the edge by less than a texel.
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamBufferResolution)->setValueFromID("4K", 0);
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
    ASSERT_TRUE(bool(ramp));
    ASSERT_TRUE(makeHorizontalRamp(getApp(), ramp));
    connectNodes(ramp, paint, 1, true);

    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", kRedU, 0.5);
    reveal->getBrushSourceTypeKnob()->setValue(2);
    // A moved source, so that both read the plate through the stroke's Transform.
    KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(reveal->getKnobByName("cloneTranslate"));
    ASSERT_TRUE(bool(translate));
    translate->setValue(60., ViewSpec::all(), 0);
    translate->setValue(-20., ViewSpec::all(), 1);
    paint->getRotoContext()->refreshRotoPaintTree();
    const std::vector<float> buffered = tileTexels(renderTile(paint));

    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    const std::vector<float> direct = tileTexels(renderTile(paint));
    expectDirectRevealMatchesBuffer(buffered, direct);
}

TEST_F(USDTexturePaintPart3, DirectRevealMatchesBufferRevealWithinATexelOfItsEdgeInCameraMode)
{
    QFile fixture(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad-projector.usda"));
    ASSERT_TRUE(fixture.open(QIODevice::ReadOnly));
    const QByteArray usda = fixture.readAll();
    ASSERT_FALSE(usda.isEmpty());
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, usda.constData(), &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    getKnob<KnobChoice>(paint, kUSDTexturePaintParamBufferResolution)->setValueFromID("4K", 0);
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
    ASSERT_TRUE(bool(ramp));
    ASSERT_TRUE(makeHorizontalRamp(getApp(), ramp));
    getKnob<KnobChoice>(paint, "bg2Projection")->setValueFromID("camera", 0);
    getKnob<KnobString>(paint, "bg2CameraPath")->setValue(std::string("/World/Projector"));
    connectNodes(ramp, paint, 1, true);

    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", 0.5, 0.5);
    reveal->getBrushSourceTypeKnob()->setValue(2);
    paint->getRotoContext()->refreshRotoPaintTree();
    const std::vector<float> buffered = tileTexels(renderTile(paint));

    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    const std::vector<float> direct = tileTexels(renderTile(paint));
    expectDirectRevealMatchesBuffer(buffered, direct);
}

TEST_F(USDTexturePaintPart4, DirectRevealThroughAMissingCameraWarnsWithThePath)
{
    QFile fixture(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad-projector.usda"));
    ASSERT_TRUE(fixture.open(QIODevice::ReadOnly));
    const QByteArray usda = fixture.readAll();
    ASSERT_FALSE(usda.isEmpty());
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, usda.constData(), &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
    ASSERT_TRUE(bool(ramp));
    ASSERT_TRUE(makeHorizontalRamp(getApp(), ramp));
    getKnob<KnobChoice>(paint, "bg2Projection")->setValueFromID("camera", 0);
    KnobStringPtr cameraPath = getKnob<KnobString>(paint, "bg2CameraPath");
    cameraPath->setValue(std::string("/World/NoSuchCamera"));
    connectNodes(ramp, paint, 1, true);

    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", 0.5, 0.5);
    reveal->getBrushSourceTypeKnob()->setValue(2);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    paint->getRotoContext()->refreshRotoPaintTree();

    const std::vector<float> missing = tileTexels(renderTile(paint));
    ASSERT_FALSE(missing.empty());
    const std::size_t centre = ((std::size_t)(kSmallTile / 2) * kSmallTile + kSmallTile / 2) * 4;
    EXPECT_NEAR(0.18f, missing[centre + 1], 0.01f) << "an unresolved camera reveals nothing of the plate, so the base shows";
    ASSERT_TRUE(paint->hasPersistentMessage());
    QString message;
    int type = -1;
    paint->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/NoSuchCamera"))) << message.toStdString();

    cameraPath->setValue(std::string("/World/Projector"));
    const std::vector<float> resolved = tileTexels(renderTile(paint));
    ASSERT_FALSE(resolved.empty());
    EXPECT_GT(std::fabs(resolved[centre + 1] - missing[centre + 1]), 0.05f) << "a resolved camera reveals the plate";
    message.clear();
    if (paint->hasPersistentMessage()) {
        paint->getPersistentMessage(&message, &type, false);
    }
    EXPECT_FALSE(message.contains(QString::fromUtf8("NoSuchCamera"))) << message.toStdString();
}

TEST_F(USDTexturePaintPart1, BufferRevealThroughAMissingCameraWarnsWithThePath)
{
    QFile fixture(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad-projector.usda"));
    ASSERT_TRUE(fixture.open(QIODevice::ReadOnly));
    const QByteArray usda = fixture.readAll();
    ASSERT_FALSE(usda.isEmpty());
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, usda.constData(), &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
    ASSERT_TRUE(bool(ramp));
    ASSERT_TRUE(makeHorizontalRamp(getApp(), ramp));
    getKnob<KnobChoice>(paint, "bg2Projection")->setValueFromID("camera", 0);
    KnobStringPtr cameraPath = getKnob<KnobString>(paint, "bg2CameraPath");
    cameraPath->setValue(std::string("/World/NoSuchCamera"));
    connectNodes(ramp, paint, 1, true);

    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", 0.5, 0.5);
    reveal->getBrushSourceTypeKnob()->setValue(2);
    ASSERT_EQ(USDTexturePaint::ePaintModelBuffer, USDTexturePaint::getSessionPaintModel(session));
    paint->getRotoContext()->refreshRotoPaintTree();

    const std::vector<float> missing = tileTexels(renderTile(paint));
    ASSERT_FALSE(missing.empty());
    const std::size_t centre = ((std::size_t)(kSmallTile / 2) * kSmallTile + kSmallTile / 2) * 4;
    EXPECT_NEAR(0.18f, missing[centre + 1], 0.01f) << "an unresolved camera reveals nothing of the plate, so the base shows";
    ASSERT_TRUE(paint->hasPersistentMessage());
    QString message;
    int type = -1;
    paint->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/NoSuchCamera"))) << message.toStdString();

    cameraPath->setValue(std::string("/World/Projector"));
    const std::vector<float> resolved = tileTexels(renderTile(paint));
    ASSERT_FALSE(resolved.empty());
    EXPECT_GT(std::fabs(resolved[centre + 1] - missing[centre + 1]), 0.05f) << "a resolved camera reveals the plate";
    message.clear();
    if (paint->hasPersistentMessage()) {
        paint->getPersistentMessage(&message, &type, false);
    }
    EXPECT_FALSE(message.contains(QString::fromUtf8("NoSuchCamera"))) << message.toStdString();
}

TEST_F(USDTexturePaintPart2, BufferThroughWarningGoesWhenNoStrokeReadsTheInput)
{
    QFile fixture(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad-projector.usda"));
    ASSERT_TRUE(fixture.open(QIODevice::ReadOnly));
    const QByteArray usda = fixture.readAll();
    ASSERT_FALSE(usda.isEmpty());
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, usda.constData(), &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
    ASSERT_TRUE(bool(ramp));
    ASSERT_TRUE(makeHorizontalRamp(getApp(), ramp));
    getKnob<KnobChoice>(paint, "bg2Projection")->setValueFromID("camera", 0);
    getKnob<KnobString>(paint, "bg2CameraPath")->setValue(std::string("/World/NoSuchCamera"));
    connectNodes(ramp, paint, 1, true);

    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", 0.5, 0.5);
    reveal->getBrushSourceTypeKnob()->setValue(2);
    ASSERT_EQ(USDTexturePaint::ePaintModelBuffer, USDTexturePaint::getSessionPaintModel(session));
    paint->getRotoContext()->refreshRotoPaintTree();
    ASSERT_FALSE(tileTexels(renderTile(paint)).empty());
    ASSERT_TRUE(paint->hasPersistentMessage());
    QString message;
    int type = -1;
    paint->getPersistentMessage(&message, &type, false);
    ASSERT_TRUE(message.contains(QString::fromUtf8("/World/NoSuchCamera"))) << message.toStdString();

    reveal->getBrushSourceTypeKnob()->setValue(3);
    paint->getRotoContext()->refreshRotoPaintTree();
    ASSERT_FALSE(tileTexels(renderTile(paint)).empty());
    message.clear();
    if (paint->hasPersistentMessage()) {
        paint->getPersistentMessage(&message, &type, false);
    }
    EXPECT_FALSE(message.contains(QString::fromUtf8("NoSuchCamera"))) << "no stroke reads Bg2 any more: " << message.toStdString();
}

TEST_F(USDTexturePaintPart3, ClosingADirectSessionDropsItsPaintThroughPlates)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect);
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
    ASSERT_TRUE(bool(ramp));
    ASSERT_TRUE(makeHorizontalRamp(getApp(), ramp));
    connectNodes(ramp, paint, 1, true);

    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", kRedU, 0.5);
    reveal->getBrushSourceTypeKnob()->setValue(2);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    paint->getRotoContext()->refreshRotoPaintTree();
    catchUpDirect(paint, session);
    ASSERT_GT(effect->getDirectPaintThroughPlateCountForTesting(session), 0u);
    const std::vector<float> before = tileTexels(renderTile(paint));
    ASSERT_FALSE(before.empty());

    effect->releaseDirectPaintThrough(session, paint->getRotoContext()->getTimelineCurrentTime(), ViewIdx(0));
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 30000));
    EXPECT_EQ(0u, effect->getDirectPaintThroughPlateCountForTesting(session));
    const std::vector<float> after = tileTexels(renderTile(paint));
    ASSERT_EQ(before.size(), after.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        ASSERT_NEAR(before[i], after[i], 1e-6f) << "float " << i << ": the texels painted stay";
    }
}

TEST_F(USDTexturePaintPart4, ACancelledDirectPaintThroughReturnsQuicklyWithThePagesUntouched)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
    ASSERT_TRUE(bool(ramp));
    ASSERT_TRUE(makeHorizontalRamp(getApp(), ramp));
    connectNodes(ramp, paint, 1, true);
    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", kRedU, 0.5);
    reveal->getBrushSourceTypeKnob()->setValue(2);
    paint->getRotoContext()->refreshRotoPaintTree();

    // Cancelled before the input is rendered, then while it renders.
    for (int flipAt : { 2, 3 }) {
        SCOPED_TRACE(flipAt);
        int polls = 0;
        const std::function<bool()> cancelled = [&polls, flipAt]() {
            return ++polls >= flipAt;
        };
        bool pagesWritten = true;
        std::string error;
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        EXPECT_FALSE(effect->paintDirectForTesting(session, 1., ViewIdx(0), cancelled, &pagesWritten, &error));
        EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(5));
        EXPECT_TRUE(error.empty()) << error;
        EXPECT_FALSE(pagesWritten);
    }

    bool pagesWritten = false;
    std::string error;
    EXPECT_TRUE(effect->paintDirectForTesting(session, 1., ViewIdx(0), std::function<bool()>(), &pagesWritten, &error)) << error;
    EXPECT_TRUE(pagesWritten);
}

namespace {
void
pickPaintTool(USDTexturePaint* effect,
              const KnobButtonPtr& tool)
{
    const RotoPaintInteractPtr interact = effect->getPaintInteract();

    interact->setCurrentTool(tool);
    interact->onRoleChangedInternal(interact->paintBrushToolGroup.lock());
    interact->onToolChangedInternal(tool);
}
} // anonymous namespace

TEST_F(USDTexturePaintPart1, ActivePaintThroughInputFollowsToolAndSource)
{
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect);
    const RotoPaintInteractPtr interact = effect->getPaintInteract();
    const KnobChoicePtr source = interact->sourceTypeChoice.lock();
    ASSERT_TRUE(bool(source));

    pickPaintTool(effect, interact->brushAction.lock());
    EXPECT_EQ(-1, effect->getActivePaintThroughInput()) << "Solid";
    source->setValue(4);
    EXPECT_EQ(-1, effect->getActivePaintThroughInput()) << "a tool that paints no source";

    pickPaintTool(effect, interact->revealAction.lock());
    EXPECT_EQ(1, effect->getActivePaintThroughInput()) << "Reveal starts on background 2";
    source->setValue(5);
    EXPECT_EQ(4, effect->getActivePaintThroughInput());
    source->setValue(10);
    EXPECT_EQ(9, effect->getActivePaintThroughInput());
    source->setValue(1);
    EXPECT_EQ(-1, effect->getActivePaintThroughInput()) << "background";
    source->setValue(0);
    EXPECT_EQ(-1, effect->getActivePaintThroughInput()) << "foreground";

    pickPaintTool(effect, interact->cloneAction.lock());
    EXPECT_EQ(-1, effect->getActivePaintThroughInput()) << "Clone starts on background";
    source->setValue(3);
    EXPECT_EQ(2, effect->getActivePaintThroughInput());

    pickPaintTool(effect, interact->brushAction.lock());
    EXPECT_EQ(-1, effect->getActivePaintThroughInput());
}

TEST_F(USDTexturePaintPart2, InputLayoutHooks)
{
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect);
    const TexturePaintBase* base = effect;

    EXPECT_EQ(std::make_pair(1, 9), base->paintThroughInputs());
    EXPECT_EQ(0, base->meshInput());
    EXPECT_EQ(std::string(PLUGINID_NATRON_USDTEXTUREPAINTVIEW), base->sessionViewPluginId());
    EXPECT_EQ(std::string(PLUGINID_NATRON_USDTEXTUREPAINTTHROUGHVIEW), base->throughViewPluginId());
    EXPECT_FALSE(base->isPaintThroughInput(0));
    EXPECT_TRUE(base->isPaintThroughInput(1));
    EXPECT_TRUE(base->isPaintThroughInput(9));
    EXPECT_FALSE(base->isPaintThroughInput(10));

    const RotoPaintInteractPtr interact = effect->getPaintInteract();
    const KnobChoicePtr source = interact->sourceTypeChoice.lock();
    ASSERT_TRUE(bool(source));
    pickPaintTool(effect, interact->revealAction.lock());
    source->setValue(3);
    EXPECT_EQ(2, base->getActivePaintThroughInput()) << "Reveal from background 3";
}

TEST_F(USDTexturePaintPart3, PaintThroughPlacementIsOneUndoStep)
{
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect);
    std::vector<UndoCommandPtr> commands;
    effect->setUndoCommandSinkForTesting([&commands](const UndoCommandPtr& command) {
        commands.push_back(command);
    });

    PaintThrough::Placement placement;
    placement.translate[0] = 0.25;
    placement.translate[1] = -0.5;
    placement.rotateDegrees = 30.;
    placement.scale[0] = 2.;
    placement.scale[1] = 0.5;
    effect->setPaintThroughPlacement(3, placement, 1.);
    ASSERT_EQ(1u, commands.size());
    PaintThrough::Placement now = effect->getPaintThroughPlacement(3, 1.);
    EXPECT_EQ(0.25, now.translate[0]);
    EXPECT_EQ(-0.5, now.translate[1]);
    EXPECT_EQ(30., now.rotateDegrees);
    EXPECT_EQ(2., now.scale[0]);
    EXPECT_EQ(0.5, now.scale[1]);
    EXPECT_EQ(0., effect->getPaintThroughPlacement(2, 1.).translate[0]) << "another input is untouched";

    commands[0]->undo();
    now = effect->getPaintThroughPlacement(3, 1.);
    EXPECT_EQ(0., now.translate[0]);
    EXPECT_EQ(0., now.translate[1]);
    EXPECT_EQ(0., now.rotateDegrees);
    EXPECT_EQ(1., now.scale[0]);
    EXPECT_EQ(1., now.scale[1]);
    effect->setUndoCommandSinkForTesting(std::function<void(const UndoCommandPtr&)>());
}

TEST_F(USDTexturePaintPart4, PaintThroughPreviewMatchesTheView)
{
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect);
    NodePtr checker = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD));
    ASSERT_TRUE(bool(checker));
    connectNodes(checker, paint, 1, true);

    NodePtr view = createPaintThroughView(getApp());
    USDTexturePaintThroughView* viewEffect = getPaintThroughView(view);
    ASSERT_TRUE(viewEffect);
    ASSERT_TRUE(view->connectInputBase(checker, kUSDTexturePaintThroughViewInputImage));

    SceneRaster::ExplicitCamera camera = viewCamera();
    camera.aspect = 2.;
    viewEffect->setCamera(camera);
    viewEffect->setProjection(PaintThrough::eProjectionViewport);

    const unsigned int level = 3;
    const RectI viewPixels = USDTexturePaintView::paintSpaceBounds(camera.aspect).toPixelEnclosing(level, 1.);

    for (int placed = 0; placed < 2; ++placed) {
        SCOPED_TRACE(placed);
        PaintThrough::Placement placement;
        if (placed) {
            placement.translate[0] = 0.1;
            placement.rotateDegrees = 20.;
            placement.scale[0] = 0.6;
            placement.scale[1] = 0.6;
            effect->setPaintThroughPlacement(1, placement, 1.);
        }
        viewEffect->setPlacement(placement);

        const std::vector<float> expected = renderPixels(view, 1., level, viewPixels);
        ASSERT_FALSE(expected.empty());
        std::vector<float> preview;
        ASSERT_TRUE(effect->configurePaintThroughPreview(this, 1, camera, 1.));
        ASSERT_TRUE(effect->renderPaintThroughPreview(this, 1, camera, viewPixels.width(), viewPixels.height(), 1., AbortableRenderInfo::create(true, 0), &preview));
        ASSERT_EQ(expected.size(), preview.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            ASSERT_NEAR(expected[i], preview[i], 1e-5) << "float " << i;
        }
    }

    std::vector<float> small;
    ASSERT_TRUE(effect->renderPaintThroughPreview(this, 1, camera, 64, 32, 1., AbortableRenderInfo::create(true, 0), &small));
    EXPECT_EQ((std::size_t)64 * 32 * 4, small.size());
    EXPECT_FALSE(effect->renderPaintThroughPreview(this, 2, camera, 64, 32, 1., AbortableRenderInfo::create(true, 0), &small)) << "Bg3's view was never configured";
    ASSERT_TRUE(effect->configurePaintThroughPreview(this, 2, camera, 1.));
    EXPECT_FALSE(effect->renderPaintThroughPreview(this, 2, camera, 64, 32, 1., AbortableRenderInfo::create(true, 0), &small)) << "no image on Bg3";
}

TEST_F(USDTexturePaintPart1, PaintThroughPreviewKeepsEachOwnersCamera)
{
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect);
    NodePtr checker = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD));
    ASSERT_TRUE(bool(checker));
    connectNodes(checker, paint, 1, true);

    NodePtr view = createPaintThroughView(getApp());
    USDTexturePaintThroughView* viewEffect = getPaintThroughView(view);
    ASSERT_TRUE(viewEffect);
    ASSERT_TRUE(view->connectInputBase(checker, kUSDTexturePaintThroughViewInputImage));

    SceneRaster::ExplicitCamera wide = viewCamera();
    wide.aspect = 2.;
    SceneRaster::ExplicitCamera tall = viewCamera();
    tall.aspect = 0.5;
    viewEffect->setCamera(wide);
    viewEffect->setProjection(PaintThrough::eProjectionViewport);

    const unsigned int level = 3;
    const RectI viewPixels = USDTexturePaintView::paintSpaceBounds(wide.aspect).toPixelEnclosing(level, 1.);
    const std::vector<float> expected = renderPixels(view, 1., level, viewPixels);
    ASSERT_FALSE(expected.empty());

    const int first = 0;
    const int second = 0;
    ASSERT_TRUE(effect->configurePaintThroughPreview(&first, 1, wide, 1.));
    ASSERT_TRUE(effect->configurePaintThroughPreview(&second, 1, tall, 1.));
    std::vector<float> preview;
    ASSERT_TRUE(effect->renderPaintThroughPreview(&first, 1, wide, viewPixels.width(), viewPixels.height(), 1., AbortableRenderInfo::create(true, 0), &preview));
    ASSERT_EQ(expected.size(), preview.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        ASSERT_NEAR(expected[i], preview[i], 1e-5) << "float " << i << ": the second owner's camera must not reach the first's preview";
    }
}

TEST_F(USDTexturePaintPart2, AbortedPaintThroughPreviewReturnsAtOnce)
{
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect);
    NodePtr checker = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD));
    ASSERT_TRUE(bool(checker));
    connectNodes(checker, paint, 1, true);

    ASSERT_TRUE(effect->configurePaintThroughPreview(this, 1, viewCamera(), 1.));
    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    abortInfo->setAborted();
    std::vector<float> rgba;
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    EXPECT_FALSE(effect->renderPaintThroughPreview(this, 1, viewCamera(), 1024, 1024, 1., abortInfo, &rgba));
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(1));
}

namespace {
// One mesh of two faces sharing all of st: the front at z = 0.5 facing viewCamera(), then the
// back at z = -0.5 facing away, drawn last.
const char* const kFacesSharingTexels = R"usda(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Box"
    {
        int[] faceVertexCounts = [4, 4]
        int[] faceVertexIndices = [0, 1, 2, 3, 4, 5, 6, 7]
        point3f[] points = [(-1, -1, 0.5), (1, -1, 0.5), (1, 1, 0.5), (-1, 1, 0.5), (-1, -1, -0.5), (-1, 1, -0.5), (1, 1, -0.5), (1, -1, -0.5)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1), (0, 0), (0, 1), (1, 1), (1, 0)] (
            interpolation = "faceVarying"
        )
    }
}
)usda";

bool
isNeutralGrey(const BufferPixel& pixel)
{
    return (std::abs(pixel.rgba[0] - 0.18f) < 1e-3f) && (std::abs(pixel.rgba[1] - 0.18f) < 1e-3f) && (std::abs(pixel.rgba[2] - 0.18f) < 1e-3f);
}
} // anonymous namespace

TEST_F(USDTexturePaintPart3, PaintLandsOnTheSeenFaceWhereFacesShareTexels)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, kFacesSharingTexels, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "front", 0.5, 0.5), 0., 1., 0.);

    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.5), 0.f, 1.f, 0.f, 1.f, "under the stroke, on the front face");
    expectColor(texelAt(tile, 0.05, 0.05), 0.18f, 0.18f, 0.18f, 1.f, "away from the stroke");

    QString message;
    int type = -1;
    paint->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/Box"))) << message.toStdString();
}

TEST_F(USDTexturePaintPart4, CheckerboardCubeShowsThePaintOverTheCheckerboardAfterTheSessionBake)
{
    NodePtr checker = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD));
    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
    NodePtr cube = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCUBE));
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(checker && material && cube && paint);
    ASSERT_TRUE(material->connectInput(checker, kUSDPreviewSurfaceInputDiffuseColor));
    ASSERT_TRUE(cube->connectInput(material, 0));
    connectNodes(cube, paint, 0, true);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect);
    useSmallTiles(paint);

    // The unit cube's front face fills a quarter of viewCamera()'s height; the dab covers the
    // middle of it, which is the middle of the +Z face's cell in the 3 x 2 st atlas.
    RotoLayerPtr session = effect->addSession(viewCamera());
    ASSERT_TRUE(bool(session));
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "dab", 0.5, 0.5), 0., 1., 0.);
    ASSERT_TRUE(effect->enqueueSessionBake(session, 1., ViewIdx(0)));
    ASSERT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 60000));
    EXPECT_FALSE(effect->isSessionBakePending(session));

    SceneDisplaySource source;
    ASSERT_TRUE(paint->getEffectInstance()->getSceneDisplaySource(1., ViewIdx(0), &source));
    ASSERT_TRUE(source.bindOutput.has_value());
    ASSERT_FALSE(source.bindOutput->textures.empty());
    EXPECT_EQ(std::string("rgba"), source.bindOutput->textures[0].imageLayer);
    EXPECT_EQ(std::string(kUSDTexturePaintPurposeDiffuseColor), source.bindOutput->textures[0].surfaceInput);

    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.5, 0.75), 0.f, 1.f, 0.f, 1.f, "under the stroke");

    // Away from the stroke, still inside the +Z cell, the checkerboard shows, not the grey of a mesh without a constant colour.
    std::vector<BufferPixel> away;
    for (int k = 0; k <= 25; ++k) {
        away.push_back(texelAt(tile, (1. + 0.05 + 0.01 * k) / 3., 0.5 + 0.1 / 2.));
    }
    bool varies = false;
    for (const BufferPixel& pixel : away) {
        EXPECT_FALSE(isNeutralGrey(pixel)) << pixel.rgba[0] << ", " << pixel.rgba[1] << ", " << pixel.rgba[2];
        EXPECT_NEAR(1.f, pixel.rgba[3], 1e-3);
        for (int c = 0; c < 3; ++c) {
            varies = varies || (std::abs(pixel.rgba[c] - away.front().rgba[c]) > 0.05f);
        }
    }
    EXPECT_TRUE(varies) << "the checkerboard's squares";
}

namespace {
std::vector<RotoStrokeItemPtr>
allStrokes(const NodePtr& paint)
{
    std::vector<RotoStrokeItemPtr> strokes;
    for (const RotoLayerPtr& layer : paint->getCurveContext()->getLayers()) {
        for (const RotoItemPtr& item : layer->getItems()) {
            RotoStrokeItemPtr stroke = std::dynamic_pointer_cast<RotoStrokeItem>(item);
            if (stroke && (std::find(strokes.begin(), strokes.end(), stroke) == strokes.end())) {
                strokes.push_back(stroke);
            }
        }
    }

    return strokes;
}

std::size_t
totalRenders()
{
    std::size_t total = 0;
    for (const std::pair<const int, std::size_t>& count : LiveTextureStore::instance().getRenderCounts()) {
        total += count.second;
    }

    return total;
}

// What a viewport on the Readback rung writes into a texture from one delivery: rect in the
// texture's texels, rgba its rows bottom-up.
struct Delivered {
    std::string uri;
    int layer = -1;
    int width = 0;
    int height = 0;
    RectI rect;
    std::vector<float> rgba;
};

// Takes subscriber's deliveries, all in host memory as it names no rung, as a viewport uploads them.
void
takeDeliveries(int subscriber,
               std::vector<Delivered>* into)
{
    LivePaintFeed::instance().consume(subscriber, [into](const LivePaintFeed::Delivery& delivery) {
        LivePaintFeed::Consumed consumed;
        if (!delivery.host) {
            ADD_FAILURE() << "a subscriber with no rung takes its deliveries from host memory";
            consumed.failed = true;

            return consumed;
        }
        for (const LivePaintFeed::Upload& upload : delivery.uploads) {
            Delivered one;
            one.uri = upload.uri;
            one.layer = upload.layer;
            one.width = upload.width;
            one.height = upload.height;
            one.rect = upload.rect;
            const float* from = delivery.host->data() + upload.offset / sizeof(float);
            for (int y = 0; y < upload.rect.height(); ++y) {
                const float* row = from + std::size_t(y) * std::size_t(upload.rowLength) * 4;
                one.rgba.insert(one.rgba.end(), row, row + std::size_t(upload.rect.width()) * 4);
            }
            into->push_back(std::move(one));
        }

        return consumed;
    });
}
} // anon namespace

namespace {
// What a 16x16 tile 1001 texture, shown whole, is handed: every texel of rect set to value.
struct FeedFixture {
    std::string uri = "natron://live-paint-feed-test/rgba";
    LivePaintFeed::Targets targets;

    FeedFixture()
    {
        LivePaintFeed::Target target;
        target.uri = uri;
        target.layer = -1;
        target.width = 16;
        target.height = 16;
        target.window = RectI(0, 0, 16, 16);
        targets[std::make_pair(1001, 0)].push_back(target);
    }

    void publish(const Node* node,
                 const RectI& rect,
                 float value) const
    {
        LivePaintFeed::ComposedRect composed;
        composed.tile = 1001;
        composed.plane = 0;
        composed.x = rect.x1;
        composed.y = rect.y1;
        composed.width = rect.width();
        composed.height = rect.height();
        composed.painted = { rect.x1, rect.y1, rect.x2, rect.y2 };
        LivePaintFeed::instance().publishHost(node, std::vector<LivePaintFeed::ComposedRect>(1, composed),
                                              std::make_shared<const std::vector<float>>(std::size_t(rect.width()) * std::size_t(rect.height()) * 4, value), targets);
    }
};
} // anon namespace

// unsubscribe() returns only once a notify running on another thread has, and a notify may
// unsubscribe its own subscriber.
TEST(LivePaintFeedTest, UnsubscribeWaitsForARunningNotify)
{
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);
    const FeedFixture fixture;
    LivePaintFeed& feed = LivePaintFeed::instance();

    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool released = false;
    std::atomic<bool> finished(false);
    std::atomic<int> calls(0);
    const LivePaintFeed::Wants wants = [&fixture](const std::string& wanted) { return wanted == fixture.uri; };
    const std::function<void()> blocking = [&]() {
        ++calls;
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        changed.notify_all();
        changed.wait(lock, [&released]() { return released; });
        finished = true;
    };
    const int subscriber = feed.subscribe(wants, blocking);
    std::thread publisher([&]() { fixture.publish(node, RectI(0, 0, 4, 4), 0.5f); });
    bool reached = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        reached = changed.wait_for(lock, std::chrono::seconds(30), [&entered]() { return entered; });
        if (!reached) {
            released = true;
        }
    }
    if (!reached) {
        publisher.join();
        feed.unsubscribe(subscriber);
        FAIL() << "the publish never called notify";
    }
    std::atomic<bool> unsubscribed(false);
    std::atomic<bool> finishedFirst(false);
    std::thread unsubscriber([&]() {
        feed.unsubscribe(subscriber);
        finishedFirst = finished.load();
        unsubscribed = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_FALSE(unsubscribed.load()) << "unsubscribe() waits for the notify";
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
    }
    changed.notify_all();
    unsubscriber.join();
    publisher.join();
    EXPECT_TRUE(finishedFirst.load());
    fixture.publish(node, RectI(0, 0, 4, 4), 0.5f);
    EXPECT_EQ(1, calls.load()) << "no notify after unsubscribe() returns";

    std::atomic<int> self(-1);
    std::atomic<int> selfCalls(0);
    const std::function<void()> leaving = [&feed, &self, &selfCalls]() {
        ++selfCalls;
        feed.unsubscribe(self.load());
    };
    self = feed.subscribe(wants, leaving);
    fixture.publish(node, RectI(0, 0, 4, 4), 0.5f);
    fixture.publish(node, RectI(0, 0, 4, 4), 0.5f);
    EXPECT_EQ(1, selfCalls.load()) << "a notify that unsubscribes does not wait for itself";
    feed.dropNode(node);
}

// A subscriber takes a node's deliveries in the order they were made, the later texels last, and
// forgets what it imported for the node when the stroke ends or the node goes.
TEST(LivePaintFeedTest, DeliveriesInOrderAndForgets)
{
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);
    const FeedFixture fixture;
    LivePaintFeed& feed = LivePaintFeed::instance();
    struct Subscribed {
        int id;
        ~Subscribed() { LivePaintFeed::instance().unsubscribe(id); }
    } const subscribed { feed.subscribe([&fixture](const std::string& wanted) { return wanted == fixture.uri; }, std::function<void()>()) };

    fixture.publish(node, RectI(0, 0, 8, 8), 0.25f);
    fixture.publish(node, RectI(4, 4, 12, 12), 0.75f);
    std::vector<uint64_t> sequences;
    std::vector<float> values;
    std::vector<const Node*> forgotten;
    const auto take = [&]() {
        feed.consume(
            subscribed.id,
            [&](LivePaintFeed::Delivery& delivery) {
                sequences.push_back(delivery.sequence);
                values.push_back(delivery.host ? delivery.host->front() : -1.f);

                return LivePaintFeed::Consumed();
            },
            [&forgotten](const Node* gone) { forgotten.push_back(gone); });
    };
    ASSERT_TRUE(feed.pending(subscribed.id));
    take();
    ASSERT_EQ(2u, sequences.size());
    EXPECT_LT(sequences[0], sequences[1]);
    EXPECT_EQ(0.25f, values[0]);
    EXPECT_EQ(0.75f, values[1]);
    EXPECT_TRUE(forgotten.empty());
    EXPECT_FALSE(feed.pending(subscribed.id));

    feed.endStroke(node);
    EXPECT_TRUE(feed.pending(subscribed.id)) << "the end of a stroke is a request to forget";
    take();
    ASSERT_EQ(1u, forgotten.size());
    EXPECT_EQ(node, forgotten[0]);
    EXPECT_FALSE(feed.pending(subscribed.id));

    fixture.publish(node, RectI(0, 0, 8, 8), 0.5f);
    feed.dropNode(node);
    EXPECT_TRUE(feed.pending(subscribed.id));
    sequences.clear();
    take();
    EXPECT_TRUE(sequences.empty()) << "a dropped node's deliveries go with it";
    ASSERT_EQ(2u, forgotten.size());
    EXPECT_EQ(node, forgotten[1]);
}

TEST_F(USDTexturePaintPart1, ADirectPenStrokeCommitsIntoItsTextureInPlace)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));

    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLAYERTEXTUREPAINT));
    ASSERT_TRUE(bool(material));
    ASSERT_TRUE(material->connectInput(paint, kUSDLayerTexturePaintInputPaint));
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    const auto readSource = [&](LiveTextureSource* source) {
        std::string error;

        return SceneNodeAuthoring::getLiveTextureSource(*material->getEffectInstance(), kUSDLayerTexturePaintInputPaint, "rgba", source, &error);
    };
    LiveTextureSource before;
    ASSERT_TRUE(readSource(&before));
    const std::string uri = before.getUri(time);

    // The store holds the texture as a viewer's prepare() leaves it, for the stroke to patch.
    std::atomic<bool> prepared(false);
    std::atomic<int> failed(-1);
    std::thread preparer([&]() {
        failed = LiveTextureStore::instance().prepare(LiveTextureSourceList(1, before), time);
        prepared = true;
    });
    EXPECT_TRUE(pumpUntil([&]() { return prepared.load(); }, 60000));
    preparer.join();
    ASSERT_EQ(0, failed.load());

    // A viewport showing the texture, which the stroke hands what it lays.
    std::atomic<int> delivered(0);
    // Unsubscribed on any return: the feed outlives this test's locals.
    struct Subscribed {
        int id;
        ~Subscribed() { LivePaintFeed::instance().unsubscribe(id); }
    } const subscribed { LivePaintFeed::instance().subscribe([uri](const std::string& wanted) { return wanted == uri; }, [&delivered]() { ++delivered; }) };
    std::vector<Delivered> heard;
    // The landed bakes; the baker's own count also takes each paint the stroke lays.
    const KnobIntPtr landings = getKnob<KnobInt>(paint, kUSDTexturePaintParamBakeGeneration);
    ASSERT_TRUE(bool(landings));
    const int generation = landings->getValue();
    // A UDIM texture is held per tile, under the tile's URI.
    std::vector<std::string> heldUris;
    if (before.isUdim()) {
        for (int tile : before.getTiles(time)) {
            heldUris.push_back(before.getTileUri(time, tile));
        }
    } else {
        heldUris.push_back(uri);
    }
    ASSERT_FALSE(heldUris.empty());

    const std::vector<RotoStrokeItemPtr> strokesBefore = allStrokes(paint);
    const TexturePaintBase::LiveAdoptStats adoptBefore = TexturePaintBase::getLiveAdoptStats();
    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., time));
    EXPECT_TRUE(effect->isStrokeFrozen());
    double u = kRedU;
    double motionTime = 2.;
    for (int landing = 0; landing < 3; ++landing) {
        const int deliveredBefore = delivered.load();
        u += 0.02;
        EXPECT_TRUE(view->penMotion(u, 0.5, 1., motionTime));
        motionTime += 1.;
        EXPECT_TRUE(pumpUntil([&]() { return delivered.load() > deliveredBefore; }, 30000)) << "landing " << landing << " reaches the viewport's texture";

        LiveTextureSource during;
        ASSERT_TRUE(readSource(&during));
        EXPECT_EQ(before.contentHash, during.contentHash) << "landing " << landing;
        EXPECT_EQ(uri, during.getUri(time)) << "landing " << landing;
        EXPECT_EQ(generation, landings->getValue()) << "landing " << landing;
        for (const std::string& held : heldUris) {
            EXPECT_TRUE(LiveTextureStore::instance().contains(held)) << "landing " << landing << ": " << held;
        }
    }
    takeDeliveries(subscribed.id, &heard);
    EXPECT_FALSE(heard.empty());
    for (const Delivered& one : heard) {
        EXPECT_EQ(uri, one.uri);
        EXPECT_EQ(before.isUdim(), one.layer >= 0);
        EXPECT_EQ(std::size_t(one.rect.width()) * std::size_t(one.rect.height()) * 4, one.rgba.size());
    }

    EXPECT_TRUE(view->penUp());
    EXPECT_TRUE(pumpUntil([&]() { return paintSyncedKnob(paint); }, 30000));
    EXPECT_FALSE(effect->isStrokeFrozen());
    EXPECT_GT(landings->getValue(), generation);
    const int landed = landings->getValue();
    pumpFor(500);
    EXPECT_EQ(landed, landings->getValue());

    // The stroke's landing moved the node's hash, but not the texture's address.
    LiveTextureSource after;
    ASSERT_TRUE(readSource(&after));
    EXPECT_EQ(before.contentHash, after.contentHash) << "pen-up keeps the texture's address";
    EXPECT_EQ(uri, after.getUri(time));

    // A viewer preparing the committed scene finds every texture stored.
    const std::size_t rendersBefore = totalRenders();
    const LiveTextureStore::Stats statsBefore = LiveTextureStore::instance().getStats();
    prepared = false;
    failed = -1;
    std::thread again([&]() {
        failed = LiveTextureStore::instance().prepare(LiveTextureSourceList(1, after), time);
        prepared = true;
    });
    EXPECT_TRUE(pumpUntil([&]() { return prepared.load(); }, 60000));
    again.join();
    EXPECT_EQ(0, failed.load());
    EXPECT_EQ(rendersBefore, totalRenders()) << "nothing is rendered again";
    EXPECT_EQ(statsBefore.versions, LiveTextureStore::instance().getStats().versions);

    // The pen-up sync handed the viewport what it wrote last into the stored texture.
    takeDeliveries(subscribed.id, &heard);
    ASSERT_FALSE(heard.empty());
    const Delivered last = heard.back();
    ASSERT_FALSE(last.rect.isNull());
    bool found = false;
    for (const std::string& held : heldUris) {
        const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(held);
        ASSERT_TRUE(bool(buffer)) << held;
        if ((buffer->getWidth() != last.width) || (buffer->getHeight() != last.height)) {
            continue;
        }
        std::size_t differences = 0;
        for (int y = last.rect.y1; y < last.rect.y2; ++y) {
            const float* expected = last.rgba.data() + std::size_t(y - last.rect.y1) * std::size_t(last.rect.width()) * 4;
            const float* stored = buffer->getRow(y) + std::size_t(last.rect.x1) * 4;
            for (std::size_t i = 0; i < std::size_t(last.rect.width()) * 4; ++i) {
                differences += (expected[i] != stored[i]) ? 1 : 0;
            }
        }
        found = found || (differences == 0);
    }
    EXPECT_TRUE(found) << "the committed paint is in the stored texture";

    // Each later stroke adopts too, though the settings panel selects the stroke it paints, which
    // shows that stroke's knobs on the node's item knobs.
    const int kLaterStrokes = 4;
    for (int later = 0; later < kLaterStrokes; ++later) {
        const std::vector<RotoStrokeItemPtr> strokesBeforeLater = allStrokes(paint);
        ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., time)) << "stroke " << later;
        EXPECT_TRUE(effect->isStrokeFrozen()) << "stroke " << later;
        EXPECT_TRUE(view->penMotion(kRedU + 0.02 * (later + 1), 0.5, 1., 2.)) << "stroke " << later;
        for (const RotoStrokeItemPtr& candidate : allStrokes(paint)) {
            if (std::find(strokesBeforeLater.begin(), strokesBeforeLater.end(), candidate) == strokesBeforeLater.end()) {
                paint->getRotoContext()->clearSelection(RotoItem::eSelectionReasonOther);
                paint->getRotoContext()->select(candidate, RotoItem::eSelectionReasonOther);
            }
        }
        EXPECT_TRUE(view->penUp()) << "stroke " << later;
        EXPECT_TRUE(pumpUntil([&]() { return paintSyncedKnob(paint) && !effect->isStrokeFrozen(); }, 30000)) << "stroke " << later;
        LiveTextureSource now;
        ASSERT_TRUE(readSource(&now)) << "stroke " << later;
        EXPECT_EQ(before.contentHash, now.contentHash) << "stroke " << later << " keeps the texture's address";
    }
    const TexturePaintBase::LiveAdoptStats adoptAfter = TexturePaintBase::getLiveAdoptStats();
    EXPECT_EQ(adoptBefore.adopted + 1 + kLaterStrokes, adoptAfter.adopted);
    EXPECT_EQ(adoptBefore.refusedNoFinalPaint, adoptAfter.refusedNoFinalPaint);
    EXPECT_EQ(adoptBefore.refusedNotFrozen, adoptAfter.refusedNotFrozen);
    EXPECT_EQ(adoptBefore.refusedUnpatched, adoptAfter.refusedUnpatched);
    EXPECT_EQ(adoptBefore.refusedNonPaintInvalid, adoptAfter.refusedNonPaintInvalid);
    EXPECT_EQ(adoptBefore.refusedVaryingAtFreeze, adoptAfter.refusedVaryingAtFreeze);
    EXPECT_EQ(adoptBefore.refusedVaryingNow, adoptAfter.refusedVaryingNow);
    EXPECT_EQ(adoptBefore.refusedNonPaintChanged, adoptAfter.refusedNonPaintChanged) << TexturePaintBase::getLiveAdoptLastChange();
    EXPECT_EQ(adoptBefore.refusedIncompletePatch, adoptAfter.refusedIncompletePatch);
    EXPECT_EQ(adoptBefore.guardBrokenNonPaint, adoptAfter.guardBrokenNonPaint) << TexturePaintBase::getLiveAdoptLastChange();
    EXPECT_EQ(adoptBefore.guardBrokenStrokes, adoptAfter.guardBrokenStrokes);

    // Undoing the stroke rewrites the texture where it was.
    RotoStrokeItemPtr stroke;
    for (const RotoStrokeItemPtr& candidate : allStrokes(paint)) {
        if (std::find(strokesBefore.begin(), strokesBefore.end(), candidate) == strokesBefore.end()) {
            stroke = candidate;
        }
    }
    ASSERT_TRUE(bool(stroke));
    RotoCurveInteractPtr interact = RotoCurveInteract::create(effect);
    ASSERT_TRUE(bool(interact));
    AddStrokeUndoCommand command(interact, stroke);
    command.redo();
    command.undo();
    EXPECT_TRUE(pumpUntil([&]() { return paintSyncedKnob(paint) && !effect->isStrokeFrozen(); }, 30000));
    LiveTextureSource undone;
    ASSERT_TRUE(readSource(&undone));
    EXPECT_EQ(before.contentHash, undone.contentHash) << "an undo keeps the texture's address";
    EXPECT_EQ(uri, undone.getUri(time));
    EXPECT_EQ(adoptAfter.adopted + 1, TexturePaintBase::getLiveAdoptStats().adopted);
}

// The pen-up sync leaves each stored texture of the painted tiles, which the stroke rewrote in
// place, as the node renders the tile: on the GPU where a device exists, on the CPU where none does
// or the build has no GPU support.
TEST_F(USDTexturePaintPart2, AfterPenUpTheStoredTextureIsTheNodesRender)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));

    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLAYERTEXTUREPAINT));
    ASSERT_TRUE(bool(material));
    ASSERT_TRUE(material->connectInput(paint, kUSDLayerTexturePaintInputPaint));
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    LiveTextureSource source;
    std::string sourceError;
    ASSERT_TRUE(SceneNodeAuthoring::getLiveTextureSource(*material->getEffectInstance(), kUSDLayerTexturePaintInputPaint, "rgba", &source, &sourceError)) << sourceError;
    ASSERT_FALSE(source.premultiplied) << "the texture compared is filled as a straight one";

    // The store holds the texture as a viewer's prepare() leaves it, for the stroke to rewrite.
    std::atomic<bool> prepared(false);
    std::atomic<int> failed(-1);
    std::thread preparer([&]() {
        failed = LiveTextureStore::instance().prepare(LiveTextureSourceList(1, source), time);
        prepared = true;
    });
    EXPECT_TRUE(pumpUntil([&]() { return prepared.load(); }, 60000));
    preparer.join();
    ASSERT_EQ(0, failed.load());

    // Each tile with the texture showing it, 0 for a single texture, and its texels before the stroke.
    struct Held {
        int tile = 0;
        std::string uri;
        std::vector<float> before;
    };
    std::vector<Held> held;
    if (source.isUdim()) {
        for (int tile : source.getTiles(time)) {
            held.push_back(Held { tile, source.getTileUri(time, tile), std::vector<float>() });
        }
    } else {
        held.push_back(Held { 0, source.getUri(time), std::vector<float>() });
    }
    ASSERT_FALSE(held.empty());
    for (Held& one : held) {
        const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(one.uri);
        ASSERT_TRUE(bool(buffer)) << one.uri;
        ASSERT_EQ(kSmallTile, buffer->getWidth()) << one.uri;
        ASSERT_EQ(kSmallTile, buffer->getHeight()) << one.uri;
        for (int y = 0; y < kSmallTile; ++y) {
            one.before.insert(one.before.end(), buffer->getRow(y), buffer->getRow(y) + std::size_t(kSmallTile) * 4);
        }
    }

    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., time));
    EXPECT_TRUE(effect->isStrokeFrozen());
    double u = kRedU;
    for (int motion = 0; motion < 4; ++motion) {
        u += 0.02;
        EXPECT_TRUE(view->penMotion(u, 0.5, 1., 2. + motion));
        pumpFor(50);
    }
    EXPECT_TRUE(view->penUp());
    EXPECT_TRUE(pumpUntil([&]() { return paintSyncedKnob(paint) && !effect->isStrokeFrozen(); }, 30000));

    std::size_t changed = 0;
    for (const Held& one : held) {
        SCOPED_TRACE(one.uri);
        const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(one.uri);
        ASSERT_TRUE(bool(buffer)) << "the stroke keeps the texture stored";
        const ImagePtr image = source.isUdim() ? renderUdimTile(paint, one.tile) : renderTile(paint);
        ASSERT_TRUE(bool(image));
        ASSERT_TRUE(image->getBounds().contains(RectI(0, 0, kSmallTile, kSmallTile)));
        ASSERT_EQ(4u, (unsigned)image->getComponentsCount());
        std::vector<float> rendered;
        rendered.reserve(std::size_t(kSmallTile) * std::size_t(kSmallTile) * 4);
        {
            Image::ReadAccess access(image.get());
            for (int y = 0; y < kSmallTile; ++y) {
                const float* row = reinterpret_cast<const float*>(access.pixelAt(0, y));
                ASSERT_TRUE(row != nullptr);
                rendered.insert(rendered.end(), row, row + std::size_t(kSmallTile) * 4);
            }
        }
        // As a texture that is not premultiplied holds the render.
        LiveTextureStore::unpremultiplyAndFill(kSmallTile, kSmallTile, &rendered);
        std::size_t differences = 0;
        for (int y = 0; y < kSmallTile; ++y) {
            const float* stored = buffer->getRow(y);
            for (int x = 0; x < kSmallTile * 4; ++x) {
                const std::size_t i = std::size_t(y) * std::size_t(kSmallTile) * 4 + std::size_t(x);
                changed += (stored[x] != one.before[i]) ? 1 : 0;
                if (std::fabs(stored[x] - rendered[i]) > 1e-4f) {
                    if (differences == 0) {
                        ADD_FAILURE() << "texel " << (x / 4) << ", " << y << " channel " << (x % 4) << " holds " << stored[x] << ", the node renders " << rendered[i];
                    }
                    ++differences;
                }
            }
        }
        EXPECT_EQ(0u, differences);
    }
    EXPECT_GT(changed, 0u) << "the stroke reached the stored texture";
}

// Undoing and redoing Direct pen strokes one by one rewrites each stored texture where it is, as the
// node then renders it: no texture moves to a new address, and no new version of one is stored. The
// GPU, where a device exists, hands what an undo takes off to the textures' viewports.
TEST_F(USDTexturePaintPart3, UndoAndRedoOfDirectStrokesRewriteTheStoredTexturesInPlace)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));

    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLAYERTEXTUREPAINT));
    ASSERT_TRUE(bool(material));
    ASSERT_TRUE(material->connectInput(paint, kUSDLayerTexturePaintInputPaint));
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    const auto readSource = [&](LiveTextureSource* source) {
        std::string error;

        return SceneNodeAuthoring::getLiveTextureSource(*material->getEffectInstance(), kUSDLayerTexturePaintInputPaint, "rgba", source, &error);
    };
    LiveTextureSource source;
    ASSERT_TRUE(readSource(&source));
    ASSERT_FALSE(source.premultiplied) << "the texture compared is filled as a straight one";
    const std::string uri = source.getUri(time);

    std::atomic<bool> prepared(false);
    std::atomic<int> failed(-1);
    std::thread preparer([&]() {
        failed = LiveTextureStore::instance().prepare(LiveTextureSourceList(1, source), time);
        prepared = true;
    });
    EXPECT_TRUE(pumpUntil([&]() { return prepared.load(); }, 60000));
    preparer.join();
    ASSERT_EQ(0, failed.load());

    // Each tile with the texture showing it, 0 for a single texture.
    std::vector<std::pair<int, std::string>> held;
    if (source.isUdim()) {
        for (int tile : source.getTiles(time)) {
            held.push_back(std::make_pair(tile, source.getTileUri(time, tile)));
        }
    } else {
        held.push_back(std::make_pair(0, uri));
    }
    ASSERT_FALSE(held.empty());
    typedef std::vector<std::vector<float>> Stored;
    const auto readStored = [&](Stored* stored) {
        stored->clear();
        for (const std::pair<int, std::string>& one : held) {
            const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(one.second);
            if (!buffer || (buffer->getWidth() != kSmallTile) || (buffer->getHeight() != kSmallTile)) {
                return false;
            }
            std::vector<float> texels;
            for (int y = 0; y < kSmallTile; ++y) {
                texels.insert(texels.end(), buffer->getRow(y), buffer->getRow(y) + std::size_t(kSmallTile) * 4);
            }
            stored->push_back(texels);
        }

        return true;
    };
    const auto differences = [](const std::vector<float>& a, const std::vector<float>& b) {
        std::size_t count = 0;
        for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
            count += (std::fabs(a[i] - b[i]) > 1e-4f) ? 1 : 0;
        }

        return count + std::max(a.size(), b.size()) - std::min(a.size(), b.size());
    };
    // The stored textures as the node renders their tiles from the session's pages, read as the baker
    // published them rather than painted again.
    const auto expectStoredIsRender = [&](const Stored& stored, const std::string& step) {
        SCOPED_TRACE(step);
        ASSERT_EQ(held.size(), stored.size());
        // Not clearAllCaches(), which empties the texture store the next step rewrites in place.
        appPTR->clearNodeCache();
        const quint64 privateReplays = effect->getDirectPrivateReplayCount();
        for (std::size_t i = 0; i < held.size(); ++i) {
            const ImagePtr image = source.isUdim() ? renderUdimTile(paint, held[i].first) : renderTile(paint);
            ASSERT_TRUE(bool(image));
            ASSERT_TRUE(image->getBounds().contains(RectI(0, 0, kSmallTile, kSmallTile)));
            ASSERT_EQ(4u, (unsigned)image->getComponentsCount());
            std::vector<float> rendered;
            {
                Image::ReadAccess access(image.get());
                for (int y = 0; y < kSmallTile; ++y) {
                    const float* row = reinterpret_cast<const float*>(access.pixelAt(0, y));
                    ASSERT_TRUE(row != nullptr);
                    rendered.insert(rendered.end(), row, row + std::size_t(kSmallTile) * 4);
                }
            }
            LiveTextureStore::unpremultiplyAndFill(kSmallTile, kSmallTile, &rendered);
            EXPECT_EQ(0u, differences(stored[i], rendered)) << held[i].second;
        }
        EXPECT_EQ(privateReplays, effect->getDirectPrivateReplayCount()) << "the pages are the strokes'";
    };

    // Ten overlapping strokes, each its own item, and the stored textures after none and each.
    const int kStrokes = 10;
    std::vector<Stored> after(kStrokes + 1);
    ASSERT_TRUE(readStored(&after[0]));
    RotoCurveInteractPtr interact = RotoCurveInteract::create(effect);
    ASSERT_TRUE(bool(interact));
    // Each made as its stroke ends, so that its redo puts the stroke back where it was among the others.
    std::vector<std::unique_ptr<AddStrokeUndoCommand>> commands;
    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    for (int i = 0; i < kStrokes; ++i) {
        const std::vector<RotoStrokeItemPtr> strokesBefore = allStrokes(paint);
        double u = kRedU + 0.01 * i;
        const double v = 0.45 + 0.01 * i;
        // Multi-Stroke, on by default, would add this pen stroke to the last one's item.
        effect->getPaintInteract()->onBreakMultiStrokeTriggered();
        ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, u, v, 1., 1., time)) << "stroke " << i;
        for (int motion = 0; motion < 3; ++motion) {
            u += 0.02;
            EXPECT_TRUE(view->penMotion(u, v, 1., 2. + motion)) << "stroke " << i;
        }
        EXPECT_TRUE(view->penUp()) << "stroke " << i;
        EXPECT_TRUE(pumpUntil([&]() { return paintSyncedKnob(paint) && !effect->isStrokeFrozen(); }, 30000)) << "stroke " << i;
        RotoStrokeItemPtr added;
        for (const RotoStrokeItemPtr& candidate : allStrokes(paint)) {
            if (std::find(strokesBefore.begin(), strokesBefore.end(), candidate) == strokesBefore.end()) {
                added = candidate;
            }
        }
        ASSERT_TRUE(bool(added)) << "stroke " << i << " is an item of its own";
        commands.emplace_back(new AddStrokeUndoCommand(interact, added));
        commands.back()->redo();
        ASSERT_TRUE(readStored(&after[i + 1])) << "stroke " << i;
        std::size_t changed = 0;
        for (std::size_t t = 0; t < held.size(); ++t) {
            changed += differences(after[i][t], after[i + 1][t]);
        }
        EXPECT_GT(changed, 0u) << "stroke " << i << " reached the stored texture";
    }

    const LiveTextureStore::Stats statsBefore = LiveTextureStore::instance().getStats();
    const TexturePaintBase::LiveAdoptStats adoptBefore = TexturePaintBase::getLiveAdoptStats();
    const quint64 replays = effect->getDirectReplayCount();
    const quint64 deviceUndos = effect->getDirectDeviceUndoCount();
    const auto settle = [&](const std::string& step, int state) {
        SCOPED_TRACE(step);
        EXPECT_TRUE(pumpUntil([&]() { return paintSyncedKnob(paint) && !effect->isStrokeFrozen(); }, 30000));
        LiveTextureSource now;
        ASSERT_TRUE(readSource(&now));
        EXPECT_EQ(source.contentHash, now.contentHash) << "the texture keeps its address";
        EXPECT_EQ(uri, now.getUri(time));
        EXPECT_EQ(statsBefore.versions, LiveTextureStore::instance().getStats().versions) << "no new version is stored";
        Stored stored;
        ASSERT_TRUE(readStored(&stored)) << "the texture stays stored";
        for (std::size_t t = 0; t < held.size(); ++t) {
            EXPECT_EQ(0u, differences(after[state][t], stored[t])) << held[t].second;
        }
        expectStoredIsRender(stored, step);
    };
    for (int i = kStrokes - 1; i >= 0; --i) {
        commands[i]->undo();
        settle("undo " + std::to_string(i), i);
    }
    for (int i = 0; i < kStrokes; ++i) {
        commands[i]->redo();
        settle("redo " + std::to_string(i), i + 1);
    }
    EXPECT_EQ(adoptBefore.adopted + 2 * kStrokes, TexturePaintBase::getLiveAdoptStats().adopted);
    EXPECT_EQ(adoptBefore.refusedNoFinalPaint, TexturePaintBase::getLiveAdoptStats().refusedNoFinalPaint);
    EXPECT_EQ(replays, effect->getDirectReplayCount()) << "every undo is taken from its journal";
    if (gpuActive()) {
        EXPECT_EQ(deviceUndos + kStrokes, effect->getDirectDeviceUndoCount()) << "every undo is handed on from the GPU";
    } else {
        EXPECT_EQ(deviceUndos, effect->getDirectDeviceUndoCount());
    }
}

class USDTexturePaintSyncTest
    : public USDTexturePaintTest {
protected:
    // The project is reset while the device the jobs hold objects of still exists.
    virtual void TearDown() OVERRIDE
    {
        TexturePaintBase::setPenUpSyncDelayForTesting(0);
        TexturePaintBase::setPenUpSyncShownHoldForTesting(-1);
        if (AppInstancePtr app = getApp()) {
            app->getProject()->reset(false, true);
        }
        EXPECT_EQ(0, TexturePaintBase::getPenUpSyncJobCountForTesting()) << "a pen-up sync thread outlived its node";
        USDTexturePaintTest::TearDown();
    }

    // The stored textures, or rendered tiles, of each held tile.
    typedef std::vector<std::vector<float>> Tiles;

    // What the paint node's hash is made of, to tell which part moved.
    struct HashProbe {
        U64 hash = 0;
        U64 input = 0;
        U64 strokes = 0;
        int bakeGeneration = 0;
        quint64 strokeCommits = 0;
        bool frozen = false;
        U64 liveAddress = 0;
        double firstFrame = 0.;
        double lastFrame = 0.;
    };

    static HashProbe probe(const NodePtr& paint,
                           const USDTexturePaint* effect)
    {
        HashProbe p;
        p.hash = paint->getEffectInstance()->getHash();
        const EffectInstancePtr input = paint->getEffectInstance()->getInput(0);
        p.input = input ? input->getHash() : 0;
        const RotoCurveContextPtr strokes = paint->getCurveContext();
        p.strokes = strokes ? strokes->getContentHash() : 0;
        const KnobIntPtr generation = getKnob<KnobInt>(paint, kUSDTexturePaintParamBakeGeneration);
        p.bakeGeneration = generation ? generation->getValue() : -1;
        p.strokeCommits = TexturePaintBase::getPaintMemoryStats().strokeCommits;
        p.frozen = effect->isStrokeFrozen();
        if (!effect->getLiveTextureAddress(&p.liveAddress)) {
            p.liveAddress = 0;
        }
        paint->getApp()->getProject()->getFrameRange(&p.firstFrame, &p.lastFrame);

        return p;
    }

    static std::string describe(const HashProbe& p)
    {
        std::ostringstream s;
        s << "hash " << p.hash << " input " << p.input << " strokes " << p.strokes << " bakeGeneration " << p.bakeGeneration
          << " strokeCommits " << p.strokeCommits << " frozen " << p.frozen << " liveAddress " << p.liveAddress
          << " frameRange " << p.firstFrame << "-" << p.lastFrame;

        return s.str();
    }

    struct Scene {
        NodePtr paint;
        NodePtr material;
        USDTexturePaint* effect = nullptr;
        double time = 0.;
        LiveTextureSource source;
        // Each tile with the texture showing it, 0 for a single texture.
        std::vector<std::pair<int, std::string>> held;
        HashProbe atStore;
        HashProbe afterPrepare;
    };

    // A direct-painting scene in dir whose painted texture a viewer has stored.
    void makeScene(const QTemporaryDir& dir,
                   Scene* scene)
    {
        RotoLayerPtr unused;
        scene->paint = createPaintedQuads(dir, &unused);
        ASSERT_TRUE(bool(scene->paint));
        useSmallTiles(scene->paint);
        scene->effect = getUSDTexturePaint(scene->paint);
        ASSERT_TRUE(scene->effect != nullptr);
        setPaintModel(scene->paint, USDTexturePaint::ePaintModelDirect);
        pickBrush(scene->effect);
        EXPECT_TRUE(pumpUntil([&]() { return paintSyncedKnob(scene->paint); }, 30000));

        scene->material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLAYERTEXTUREPAINT));
        ASSERT_TRUE(bool(scene->material));
        ASSERT_TRUE(scene->material->connectInput(scene->paint, kUSDLayerTexturePaintInputPaint));
        scene->time = scene->paint->getRotoContext()->getTimelineCurrentTime();
        storeTextures(scene);
    }

    // Has the store hold the painted texture at the node's address now, as a viewer would.
    void storeTextures(Scene* scene)
    {
        std::string error;
        scene->atStore = probe(scene->paint, scene->effect);
        ASSERT_TRUE(SceneNodeAuthoring::getLiveTextureSource(*scene->material->getEffectInstance(), kUSDLayerTexturePaintInputPaint, "rgba", &scene->source, &error)) << error;

        std::atomic<int> failed(-1);
        const LiveTextureSource source = scene->source;
        const double time = scene->time;
        std::thread preparer([&failed, source, time]() { failed = LiveTextureStore::instance().prepare(LiveTextureSourceList(1, source), time); });
        EXPECT_TRUE(pumpUntil([&]() { return failed.load() != -1; }, 60000));
        preparer.join();
        ASSERT_EQ(0, failed.load());
        scene->afterPrepare = probe(scene->paint, scene->effect);

        scene->held.clear();
        if (scene->source.isUdim()) {
            for (int tile : scene->source.getTiles(scene->time)) {
                scene->held.push_back(std::make_pair(tile, scene->source.getTileUri(scene->time, tile)));
            }
        } else {
            scene->held.push_back(std::make_pair(0, scene->source.getUri(scene->time)));
        }
        ASSERT_FALSE(scene->held.empty());
    }

    // A pen stroke across the red quad, the index-th of a run, left to land.
    void stroke(const Scene& scene,
                int index)
    {
        USDTexturePaintInteract* view = scene.effect->getViewInteract();
        ASSERT_TRUE(view != nullptr);
        double u = kRedU + 0.01 * index;
        const double v = 0.45 + 0.01 * index;
        // Multi-Stroke, on by default, would add this pen stroke to the last one's item.
        scene.effect->getPaintInteract()->onBreakMultiStrokeTriggered();
        ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, u, v, 1., 1., scene.time)) << "stroke " << index;
        for (int motion = 0; motion < 3; ++motion) {
            u += 0.02;
            EXPECT_TRUE(view->penMotion(u, v, 1., 2. + motion)) << "stroke " << index;
        }
        EXPECT_TRUE(view->penUp()) << "stroke " << index;
    }

    static bool landed(const Scene& scene)
    {
        return paintIdleKnob(scene.paint) && !scene.effect->isStrokeFrozen();
    }

    static bool synced(const Scene& scene)
    {
        return paintSyncedKnob(scene.paint) && !scene.effect->isStrokeFrozen();
    }

    // Whether the pen-up sync of what just landed is still to run: on the GPU it waits out the delay
    // set, without one nothing is held back.
    void expectSyncOwed(const Scene& scene)
    {
        EXPECT_TRUE(scene.effect->isPaintIdle());
        if (gpuActive()) {
            EXPECT_FALSE(scene.effect->isPaintSynced()) << "the pages are still on the device";
            EXPECT_FALSE(paintSyncedKnob(scene.paint));
        } else {
            EXPECT_TRUE(scene.effect->isPaintSynced());
        }
    }

    static void readStored(const Scene& scene,
                           Tiles* stored)
    {
        stored->clear();
        for (const std::pair<int, std::string>& one : scene.held) {
            const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(one.second);
            ASSERT_TRUE(bool(buffer)) << one.second;
            ASSERT_EQ(kSmallTile, buffer->getWidth()) << one.second;
            ASSERT_EQ(kSmallTile, buffer->getHeight()) << one.second;
            std::vector<float> texels;
            for (int y = 0; y < kSmallTile; ++y) {
                texels.insert(texels.end(), buffer->getRow(y), buffer->getRow(y) + std::size_t(kSmallTile) * 4);
            }
            stored->push_back(texels);
        }
    }

    // The tiles the node renders, straight and filled as the store holds them.
    static void renderStraight(const Scene& scene,
                               Tiles* rendered)
    {
        rendered->clear();
        appPTR->clearAllCaches();
        for (const std::pair<int, std::string>& one : scene.held) {
            const ImagePtr image = scene.source.isUdim() ? renderUdimTile(scene.paint, one.first) : renderTile(scene.paint);
            std::vector<float> texels = tileTexels(image);
            ASSERT_EQ(std::size_t(kSmallTile) * kSmallTile * 4, texels.size()) << one.second;
            LiveTextureStore::unpremultiplyAndFill(kSmallTile, kSmallTile, &texels);
            rendered->push_back(texels);
        }
    }

    static std::size_t differences(const Tiles& a,
                                   const Tiles& b)
    {
        EXPECT_EQ(a.size(), b.size());
        std::size_t count = 0;
        for (std::size_t i = 0; (i < a.size()) && (i < b.size()); ++i) {
            count += countDifferences(a[i], b[i], 1e-4f);
        }

        return count;
    }

    struct AdoptSnapshot {
        TexturePaintBase::LiveAdoptStats adopt;
        quint64 catchUpPaints = 0;
        std::size_t heldRewrites = 0;
        std::size_t heldRewritesUntargeted = 0;
    };

    static AdoptSnapshot snapshotAdopt()
    {
        AdoptSnapshot snapshot;
        snapshot.adopt = TexturePaintBase::getLiveAdoptStats();
        snapshot.catchUpPaints = TexturePaintBase::getPaintPhaseStats().catchUpPaints;
        const LiveTextureStore::Stats store = LiveTextureStore::instance().getStats();
        snapshot.heldRewrites = store.heldRewrites;
        snapshot.heldRewritesUntargeted = store.heldRewritesUntargeted;
        return snapshot;
    }

    // One line labelled `label`: the delta of each commit-adoption and store rewrite counter against
    // `before`, so a failing comparison shows a refused adoption or a catch-up paint.
    static void appendStrokeDiag(std::string* diag,
                                 const std::string& label,
                                 const AdoptSnapshot& before)
    {
        const AdoptSnapshot after = snapshotAdopt();
        std::ostringstream line;
        line << label << ":";
        const auto delta = [&line](const char* name, quint64 was, quint64 now) {
            if (now != was) {
                line << " " << name << "+" << (now - was);
            }
        };
        const TexturePaintBase::LiveAdoptStats& b = before.adopt;
        const TexturePaintBase::LiveAdoptStats& a = after.adopt;
        delta("adopted", b.adopted, a.adopted);
        delta("refusedNoFinalPaint", b.refusedNoFinalPaint, a.refusedNoFinalPaint);
        delta("refusedNotFrozen", b.refusedNotFrozen, a.refusedNotFrozen);
        delta("refusedUnpatched", b.refusedUnpatched, a.refusedUnpatched);
        delta("refusedNonPaintInvalid", b.refusedNonPaintInvalid, a.refusedNonPaintInvalid);
        delta("refusedVaryingAtFreeze", b.refusedVaryingAtFreeze, a.refusedVaryingAtFreeze);
        delta("refusedVaryingNow", b.refusedVaryingNow, a.refusedVaryingNow);
        delta("refusedNonPaintChanged", b.refusedNonPaintChanged, a.refusedNonPaintChanged);
        delta("refusedIncompletePatch", b.refusedIncompletePatch, a.refusedIncompletePatch);
        delta("refusedNotFrameKeyed", b.refusedNotFrameKeyed, a.refusedNotFrameKeyed);
        delta("frameVersionsRetired", b.frameVersionsRetired, a.frameVersionsRetired);
        delta("guardBrokenNonPaint", b.guardBrokenNonPaint, a.guardBrokenNonPaint);
        delta("guardBrokenStrokes", b.guardBrokenStrokes, a.guardBrokenStrokes);
        delta("syncLost", b.syncLost, a.syncLost);
        delta("syncIncomplete", b.syncIncomplete, a.syncIncomplete);
        delta("catchUpPaints", before.catchUpPaints, after.catchUpPaints);
        delta("heldRewrites", before.heldRewrites, after.heldRewrites);
        delta("heldRewritesUntargeted", before.heldRewritesUntargeted, after.heldRewritesUntargeted);
        line << " penUpSyncsRunning=" << a.penUpSyncsRunning << " lastChange=[" << TexturePaintBase::getLiveAdoptLastChange() << "]\n";
        *diag += line.str();
    }

    // Lays count strokes in a new scene in dir, each after the last's pen-up has synced, and gives its
    // stored textures and rendered tiles. A diag given collects a line per stroke.
    void paintSynchronously(const QTemporaryDir& dir,
                            int count,
                            Tiles* stored,
                            Tiles* rendered,
                            std::string* diag = nullptr)
    {
        TexturePaintBase::setPenUpSyncDelayForTesting(0);
        ASSERT_TRUE(dir.isValid());
        Scene scene;
        makeScene(dir, &scene);
        ASSERT_FALSE(HasFatalFailure());
        for (int i = 0; i < count; ++i) {
            const AdoptSnapshot before = snapshotAdopt();
            stroke(scene, i);
            const bool strokeSynced = pumpUntil([&]() { return synced(scene); }, 30000);
            if (diag) {
                appendStrokeDiag(diag, "synchronous stroke " + std::to_string(i), before);
            }
            ASSERT_TRUE(strokeSynced) << "stroke " << i << (diag ? "\n" + *diag : std::string());
        }
        readStored(scene, stored);
        renderStraight(scene, rendered);
    }

    // A render of the output tile on a worker thread, as a viewer's.
    static ImagePtr renderOffMain(const NodePtr& paint,
                                  const AbortableRenderInfoPtr& abortInfo,
                                  long* millis)
    {
        appPTR->clearAllCaches();
        ImagePtr image;
        std::atomic<bool> done(false);
        const Clock::time_point start = Clock::now();
        std::thread worker([&]() {
            RectI rendered;
            image = renderNodeImage(paint, 1., ViewIdx(0), 0, RectI(0, 0, kSmallTile, kSmallTile), ImageLayerDesc::getRGBAComponents(), &rendered, abortInfo);
            done = true;
        });
        if (abortInfo) {
            pumpFor(300);
            abortInfo->setAborted();
        }
        const Clock::time_point asked = Clock::now();
        EXPECT_TRUE(pumpUntil([&]() { return done.load(); }, 60000));
        worker.join();
        *millis = millisSince(abortInfo ? asked : start);

        return image;
    }
};

TEST_F(USDTexturePaintSyncTest, PenUpLandsIdleBeforeItsPagesSync)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Scene scene;
    makeScene(dir, &scene);
    ASSERT_FALSE(HasFatalFailure());
    Tiles before;
    readStored(scene, &before);
    const TexturePaintBase::LiveAdoptStats adoptBefore = TexturePaintBase::getLiveAdoptStats();
    const quint64 replays = scene.effect->getDirectReplayCount();
    const U64 addressAtPenDown = scene.paint->getEffectInstance()->getHash();
    EXPECT_EQ(scene.source.contentHash, addressAtPenDown) << "the node is at the stored address when the pen goes down\n  at store:      " << describe(scene.atStore)
                                                          << "\n  after prepare: " << describe(scene.afterPrepare) << "\n  at pen-down:   " << describe(probe(scene.paint, scene.effect));

    TexturePaintBase::setPenUpSyncDelayForTesting(3000);
    stroke(scene, 0);
    const Clock::time_point penUp = Clock::now();
    ASSERT_TRUE(pumpUntil([&]() { return landed(scene); }, 30000));
    if (gpuActive()) {
        EXPECT_LT(millisSince(penUp), 3000) << "the pen-up lands without waiting for its pages";
    }
    expectSyncOwed(scene);

    ASSERT_TRUE(pumpUntil([&]() { return synced(scene); }, 30000));
    EXPECT_TRUE(scene.effect->isPaintSynced());
    const TexturePaintBase::LiveAdoptStats adoptAfter = TexturePaintBase::getLiveAdoptStats();
    EXPECT_EQ(adoptBefore.adopted + 1, adoptAfter.adopted) << TexturePaintBase::getLiveAdoptLastChange();
    EXPECT_EQ(adoptBefore.refusedNoFinalPaint, adoptAfter.refusedNoFinalPaint);
    EXPECT_EQ(adoptBefore.refusedIncompletePatch, adoptAfter.refusedIncompletePatch);
    EXPECT_EQ(replays, scene.effect->getDirectReplayCount()) << "the pen-up sync landed";
    EXPECT_EQ(adoptBefore.syncLost, adoptAfter.syncLost);
    EXPECT_EQ(adoptBefore.syncIncomplete, adoptAfter.syncIncomplete);
    EXPECT_EQ(adoptBefore.guardBrokenNonPaint, adoptAfter.guardBrokenNonPaint) << TexturePaintBase::getLiveAdoptLastChange();
    EXPECT_EQ(adoptBefore.guardBrokenStrokes, adoptAfter.guardBrokenStrokes);
    LiveTextureSource now;
    std::string error;
    ASSERT_TRUE(SceneNodeAuthoring::getLiveTextureSource(*scene.material->getEffectInstance(), kUSDLayerTexturePaintInputPaint, "rgba", &now, &error)) << error;
    EXPECT_EQ(scene.source.contentHash, now.contentHash) << "the stored texture keeps its address; at pen-down the node was at " << addressAtPenDown << ", it is now at " << scene.paint->getEffectInstance()->getHash();
    Tiles stored;
    readStored(scene, &stored);
    EXPECT_GT(differences(before, stored), 0u) << "the sync wrote the stroke into the stored texture";
}

TEST_F(USDTexturePaintSyncTest, SyncedPagesAndStoredTexturesMatchASynchronousRun)
{
    Tiles expectedStored;
    Tiles expectedRendered;
    QTemporaryDir referenceDir;
    paintSynchronously(referenceDir, 1, &expectedStored, &expectedRendered);
    ASSERT_FALSE(HasFatalFailure());

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Scene scene;
    makeScene(dir, &scene);
    ASSERT_FALSE(HasFatalFailure());
    const quint64 privateReplays = scene.effect->getDirectPrivateReplayCount();
    TexturePaintBase::setPenUpSyncDelayForTesting(1500);
    stroke(scene, 0);
    ASSERT_TRUE(pumpUntil([&]() { return landed(scene); }, 30000));
    expectSyncOwed(scene);
    ASSERT_TRUE(pumpUntil([&]() { return synced(scene); }, 30000));

    Tiles stored;
    readStored(scene, &stored);
    EXPECT_EQ(0u, differences(expectedStored, stored));
    EXPECT_EQ(privateReplays, scene.effect->getDirectPrivateReplayCount()) << "the synced pages serve the render";
    Tiles rendered;
    renderStraight(scene, &rendered);
    EXPECT_EQ(0u, differences(expectedRendered, rendered));
    EXPECT_EQ(0u, differences(stored, rendered));
}

TEST_F(USDTexturePaintSyncTest, StrokesLaidWhileThePenUpSyncRunsLayAsASynchronousRun)
{
    const int kStrokes = 3;
    Tiles expectedStored;
    Tiles expectedRendered;
    QTemporaryDir referenceDir;
    std::string diag;
    paintSynchronously(referenceDir, kStrokes, &expectedStored, &expectedRendered, &diag);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(0u, differences(expectedStored, expectedRendered)) << diag;

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Scene scene;
    makeScene(dir, &scene);
    ASSERT_FALSE(HasFatalFailure());
    const quint64 replays = scene.effect->getDirectReplayCount();
    TexturePaintBase::setPenUpSyncDelayForTesting(1500);
    const AdoptSnapshot beforeStrokes = snapshotAdopt();
    for (int i = 0; i < kStrokes; ++i) {
        const AdoptSnapshot before = snapshotAdopt();
        stroke(scene, i);
        const bool strokeLanded = pumpUntil([&]() { return landed(scene); }, 30000);
        appendStrokeDiag(&diag, "penUpSync stroke " + std::to_string(i), before);
        ASSERT_TRUE(strokeLanded) << "stroke " << i << "\n"
                                  << diag;
        expectSyncOwed(scene);
    }
    const bool allSynced = pumpUntil([&]() { return synced(scene); }, 30000);
    appendStrokeDiag(&diag, "penUpSync total", beforeStrokes);
    ASSERT_TRUE(allSynced) << "the last pen-up sync\n"
                           << diag;
    EXPECT_EQ(replays, scene.effect->getDirectReplayCount()) << "each stroke carried on from the pages held";

    Tiles stored;
    readStored(scene, &stored);
    EXPECT_EQ(0u, differences(expectedStored, stored)) << diag;
    Tiles rendered;
    renderStraight(scene, &rendered);
    EXPECT_EQ(0u, differences(expectedRendered, rendered)) << diag;
    EXPECT_EQ(0u, differences(stored, rendered)) << diag;
}

// A pen-up sync waits for a viewport to show the stroke's last texels; a stroke started before any
// viewport did lays on the pages as a synchronous run's and lands each stroke whole.
TEST_F(USDTexturePaintSyncTest, PenDownBeforeTheFinalTexelsAreShownLaysAsASynchronousRun)
{
    const int kStrokes = 2;
    Tiles expectedStored;
    Tiles expectedRendered;
    QTemporaryDir referenceDir;
    paintSynchronously(referenceDir, kStrokes, &expectedStored, &expectedRendered);
    ASSERT_FALSE(HasFatalFailure());
    Tiles firstStored;
    Tiles firstRendered;
    QTemporaryDir firstDir;
    paintSynchronously(firstDir, 1, &firstStored, &firstRendered);
    ASSERT_FALSE(HasFatalFailure());

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Scene scene;
    makeScene(dir, &scene);
    ASSERT_FALSE(HasFatalFailure());
    // A viewport that takes every delivery and never shows one.
    LivePaintFeed& feed = LivePaintFeed::instance();
    struct Subscribed {
        int id;
        ~Subscribed() { LivePaintFeed::instance().unsubscribe(id); }
    } const subscribed { feed.subscribe([](const std::string&) { return true; }, std::function<void()>()) };
    const auto takeDeliveries = [&]() {
        feed.consume(subscribed.id, [](LivePaintFeed::Delivery&) { return LivePaintFeed::Consumed(); });
    };
    const quint64 replays = scene.effect->getDirectReplayCount();
    const TexturePaintBase::LiveAdoptStats adoptBefore = TexturePaintBase::getLiveAdoptStats();
    TexturePaintBase::setPenUpSyncShownHoldForTesting(60000);
    const quint64 finalBefore = TexturePaintBase::getPaintPhaseStats().finalDeliverySequence;
    stroke(scene, 0);
    ASSERT_TRUE(pumpUntil([&]() { takeDeliveries(); return landed(scene); }, 30000));
    const quint64 finalSequence = TexturePaintBase::getPaintPhaseStats().finalDeliverySequence;
    if (gpuActive() && (finalSequence != finalBefore)) {
        EXPECT_FALSE(scene.effect->isPaintSynced()) << "the pen-up sync waits for the final texels to be shown";
    }
    RotoCurveInteractPtr interact = RotoCurveInteract::create(scene.effect);
    ASSERT_TRUE(bool(interact));
    const std::vector<RotoStrokeItemPtr> strokesBefore = allStrokes(scene.paint);
    stroke(scene, 1);
    ASSERT_TRUE(pumpUntil([&]() { takeDeliveries(); return landed(scene); }, 30000));
    RotoStrokeItemPtr added;
    for (const RotoStrokeItemPtr& candidate : allStrokes(scene.paint)) {
        if (std::find(strokesBefore.begin(), strokesBefore.end(), candidate) == strokesBefore.end()) {
            added = candidate;
        }
    }
    ASSERT_TRUE(bool(added));
    // From here the viewport shows what it takes.
    const auto showDeliveries = [&]() {
        takeDeliveries();
        feed.noteFinalShown(TexturePaintBase::getPaintPhaseStats().finalDeliverySequence);
    };
    ASSERT_TRUE(pumpUntil([&]() { showDeliveries(); return synced(scene); }, 30000));
    EXPECT_EQ(replays, scene.effect->getDirectReplayCount()) << "each stroke carried on from the pages held";
    const TexturePaintBase::LiveAdoptStats adoptAfter = TexturePaintBase::getLiveAdoptStats();
    EXPECT_EQ(adoptBefore.syncLost, adoptAfter.syncLost);
    EXPECT_EQ(adoptBefore.syncIncomplete, adoptAfter.syncIncomplete);

    Tiles stored;
    readStored(scene, &stored);
    EXPECT_EQ(0u, differences(expectedStored, stored));
    Tiles rendered;
    renderStraight(scene, &rendered);
    EXPECT_EQ(0u, differences(expectedRendered, rendered));
    // The render cleared every cache, the store included.
    storeTextures(&scene);
    ASSERT_FALSE(HasFatalFailure());

    // The second stroke's undo journal holds the first stroke's texels as its before-state.
    AddStrokeUndoCommand command(interact, added);
    command.redo();
    command.undo();
    ASSERT_TRUE(pumpUntil([&]() { showDeliveries(); return synced(scene); }, 30000));
    readStored(scene, &stored);
    EXPECT_EQ(0u, differences(firstStored, stored)) << "the undo left the first stroke alone";
    renderStraight(scene, &rendered);
    EXPECT_EQ(0u, differences(firstRendered, rendered));
}

TEST_F(USDTexturePaintSyncTest, UndoWhileThePenUpSyncRunsRestoresTheTexture)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Scene scene;
    makeScene(dir, &scene);
    ASSERT_FALSE(HasFatalFailure());
    Tiles before;
    readStored(scene, &before);
    RotoCurveInteractPtr interact = RotoCurveInteract::create(scene.effect);
    ASSERT_TRUE(bool(interact));

    TexturePaintBase::setPenUpSyncDelayForTesting(1500);
    const std::vector<RotoStrokeItemPtr> strokesBefore = allStrokes(scene.paint);
    stroke(scene, 0);
    ASSERT_TRUE(pumpUntil([&]() { return landed(scene); }, 30000));
    RotoStrokeItemPtr added;
    for (const RotoStrokeItemPtr& candidate : allStrokes(scene.paint)) {
        if (std::find(strokesBefore.begin(), strokesBefore.end(), candidate) == strokesBefore.end()) {
            added = candidate;
        }
    }
    ASSERT_TRUE(bool(added));
    AddStrokeUndoCommand command(interact, added);
    command.redo();
    expectSyncOwed(scene);

    command.undo();
    ASSERT_TRUE(pumpUntil([&]() { return synced(scene); }, 30000));
    Tiles stored;
    readStored(scene, &stored);
    EXPECT_EQ(0u, differences(before, stored)) << "the undo took the stroke back out";
    Tiles rendered;
    renderStraight(scene, &rendered);
    EXPECT_EQ(0u, differences(before, rendered));
    // The render cleared every cache, the store included.
    storeTextures(&scene);
    ASSERT_FALSE(HasFatalFailure());

    command.redo();
    ASSERT_TRUE(pumpUntil([&]() { return synced(scene); }, 30000));
    readStored(scene, &stored);
    EXPECT_GT(differences(before, stored), 0u) << "the redo laid it again";
    renderStraight(scene, &rendered);
    EXPECT_EQ(0u, differences(stored, rendered));
}

TEST_F(USDTexturePaintSyncTest, ARenderAndBakeOutputRightAfterPenUpShowTheStroke)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Scene scene;
    makeScene(dir, &scene);
    ASSERT_FALSE(HasFatalFailure());
    const std::string red = setBakeOutputPath(scene.paint, dir);
    long millis = 0;
    const ImagePtr unpainted = renderOffMain(scene.paint, AbortableRenderInfoPtr(), &millis);

    TexturePaintBase::setPenUpSyncDelayForTesting(1500);
    stroke(scene, 0);
    ASSERT_TRUE(pumpUntil([&]() { return landed(scene); }, 30000));
    expectSyncOwed(scene);
    const ImagePtr painted = renderOffMain(scene.paint, AbortableRenderInfoPtr(), &millis);
    ASSERT_TRUE(bool(painted));
    EXPECT_GT(countDifferences(tileTexels(unpainted), tileTexels(painted), 1e-4f), 0u) << "the render shows the stroke";
    ASSERT_TRUE(pumpUntil([&]() { return synced(scene); }, 30000));
    const std::vector<float> settled = tileTexels(renderTile(scene.paint));
    EXPECT_EQ(0u, countDifferences(settled, tileTexels(painted), 1e-4f));

    stroke(scene, 1);
    ASSERT_TRUE(pumpUntil([&]() { return landed(scene); }, 30000));
    expectSyncOwed(scene);
    std::vector<std::string> files;
    ASSERT_TRUE(bool(bakeOutput(scene.paint, &files)));
    EXPECT_NE(files.end(), std::find(files.begin(), files.end(), red));
    ASSERT_TRUE(pumpUntil([&]() { return synced(scene); }, 30000));
    std::vector<float> baked;
    bool resampled = true;
    std::string error;
    ASSERT_TRUE(MaterialBake::readBaseTile(red, kSmallTile, &baked, &resampled, &error)) << error;
    EXPECT_FALSE(resampled);
    EXPECT_GT(countDifferences(settled, baked, 1e-3f), 0u) << "the bake holds the second stroke";
    EXPECT_EQ(0u, countDifferences(tileTexels(renderTile(scene.paint)), baked, 1e-3f));
}

TEST_F(USDTexturePaintSyncTest, AnAbortedRenderDuringAPenUpSyncReturnsPromptly)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Scene scene;
    makeScene(dir, &scene);
    ASSERT_FALSE(HasFatalFailure());

    TexturePaintBase::setPenUpSyncDelayForTesting(10000);
    stroke(scene, 0);
    ASSERT_TRUE(pumpUntil([&]() { return landed(scene); }, 30000));
    expectSyncOwed(scene);
    long millis = 0;
    const ImagePtr image = renderOffMain(scene.paint, AbortableRenderInfo::create(true, 0), &millis);
    EXPECT_LT(millis, 1000) << "the abort reached the wait for the pen-up sync";
    if (gpuActive()) {
        EXPECT_FALSE(bool(image)) << "an aborted render hands back no image";
        EXPECT_FALSE(scene.effect->isPaintSynced()) << "the render was aborted while the sync ran";
    }
    ASSERT_TRUE(pumpUntil([&]() { return synced(scene); }, 30000));
}

TEST_F(USDTexturePaintSyncTest, DeletingTheNodeDuringAPenUpSyncIsClean)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Scene scene;
    makeScene(dir, &scene);
    ASSERT_FALSE(HasFatalFailure());

    TexturePaintBase::setPenUpSyncDelayForTesting(10000);
    stroke(scene, 0);
    ASSERT_TRUE(pumpUntil([&]() { return landed(scene); }, 30000));
    expectSyncOwed(scene);

    if (gpuActive()) {
        EXPECT_EQ(1, TexturePaintBase::getPenUpSyncJobCountForTesting());
    }

    const Clock::time_point start = Clock::now();
    scene.material->destroyNode(false, false);
    scene.paint->destroyNode(false, false);
    scene.effect = nullptr;
    scene.material.reset();
    scene.paint.reset();
    EXPECT_TRUE(pumpUntil([]() { return TexturePaintBase::getPenUpSyncJobCountForTesting() == 0; }, 5000)) << "the deletion joined the sync";
    EXPECT_LT(millisSince(start), 1000) << "the sync stopped rather than ran out its delay";
    pumpFor(500);
}

TEST_F(USDTexturePaintSyncTest, ResettingTheProjectDuringAPenUpSyncIsClean)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Scene scene;
    makeScene(dir, &scene);
    ASSERT_FALSE(HasFatalFailure());

    TexturePaintBase::setPenUpSyncDelayForTesting(10000);
    stroke(scene, 0);
    ASSERT_TRUE(pumpUntil([&]() { return landed(scene); }, 30000));
    expectSyncOwed(scene);
    if (gpuActive()) {
        EXPECT_EQ(1, TexturePaintBase::getPenUpSyncJobCountForTesting());
    }

    scene.effect = nullptr;
    scene.material.reset();
    scene.paint.reset();
    const Clock::time_point start = Clock::now();
    getApp()->getProject()->reset(false, true);
    EXPECT_LT(millisSince(start), 1000) << "the reset stopped the sync rather than waited out its delay";
    EXPECT_EQ(0, TexturePaintBase::getPenUpSyncJobCountForTesting()) << "the reset joined the sync";
    pumpFor(500);
}

// Paint idle is set when the final frame is drawn, not at the next poll, and every pen-up sync of a
// node runs on the one worker, which outlives each sync until the node stops it.
TEST_F(USDTexturePaintSyncTest, PenUpSyncsShareOneWorkerAndIdleFollowsTheFinalPaint)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Scene scene;
    makeScene(dir, &scene);
    ASSERT_FALSE(HasFatalFailure());

    const auto nowNs = []() {
        return (quint64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    int mostJobs = 0;
    for (int i = 0; i < 3; ++i) {
        const quint64 penUpNs = nowNs();
        stroke(scene, i);
        ASSERT_TRUE(pumpUntil([&]() {
            mostJobs = std::max(mostJobs, TexturePaintBase::getPenUpSyncJobCountForTesting());

            return landed(scene);
        },
                              30000))
            << "stroke " << i;
        const quint64 landedNs = nowNs();
        const TexturePaintBase::PaintPhaseStats phase = TexturePaintBase::getPaintPhaseStats();
        EXPECT_GE(phase.paintIdleAtNs, penUpNs) << "stroke " << i;
        EXPECT_LE(phase.paintIdleAtNs, landedNs) << "stroke " << i;
        EXPECT_GE(phase.paintIdleAtNs, phase.finalPaintEndedAtNs) << "idle follows the final paint, stroke " << i;
        EXPECT_GE(phase.finalPaintEndedAtNs, penUpNs) << "stroke " << i;
        ASSERT_TRUE(pumpUntil([&]() {
            mostJobs = std::max(mostJobs, TexturePaintBase::getPenUpSyncJobCountForTesting());

            return synced(scene);
        },
                              30000))
            << "stroke " << i;
        if (gpuActive()) {
            EXPECT_EQ(1, TexturePaintBase::getPenUpSyncJobCountForTesting()) << "the worker waits for the next sync, stroke " << i;
        }
    }
    EXPECT_LE(mostJobs, 1) << "one worker per node";

    scene.material->destroyNode(false, false);
    scene.paint->destroyNode(false, false);
    scene.effect = nullptr;
    scene.material.reset();
    scene.paint.reset();
    EXPECT_TRUE(pumpUntil([]() { return TexturePaintBase::getPenUpSyncJobCountForTesting() == 0; }, 5000)) << "the deletion joined the worker";
}

namespace {
// Writes a kSmallTile square texture at path whose red and blue alternate texel by texel, with no
// green: detail no buffer as coarse as the tile can carry.
void
writeCheckerTexture(const std::string& path)
{
    OIIO::ImageSpec spec(kSmallTile, kSmallTile, 3, OIIO::TypeDesc::HALF);
    std::vector<float> pixels;
    for (int y = 0; y < kSmallTile; ++y) {
        for (int x = 0; x < kSmallTile; ++x) {
            const bool odd = ((x + y) % 2) != 0;
            pixels.insert(pixels.end(), { odd ? 1.f : 0.25f, 0.f, odd ? 0.125f : 0.75f });
        }
    }
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);
    ASSERT_TRUE(bool(out));
    ASSERT_TRUE(out->open(path, spec)) << out->geterror();
    ASSERT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, pixels.data())) << out->geterror();
    ASSERT_TRUE(out->close()) << out->geterror();
}
} // anonymous namespace

TEST_F(USDTexturePaintPart4, PaintAloneIsPremultipliedAndOverTheViewMatchesTheBuffer)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));

    USDTexturePaint::SessionBuffer view;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &view));
    RotoStrokeItemPtr solid = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", kRedU, 0.5);
    setColor(solid, 0.25, 1., 0.5);
    solid->getBrushHardnessKnob()->setValue(0.);

    USDTexturePaint::SessionBuffer buffer;
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &buffer));
    EXPECT_TRUE(buffer.alone);
    ASSERT_EQ(buffer.rgba.size(), buffer.paint.size());
    ASSERT_EQ(view.rgba.size(), buffer.rgba.size());
    std::size_t soft = 0;
    std::size_t unpremultiplied = 0;
    std::size_t offOver = 0;
    for (std::size_t i = 0; i < buffer.touched.size(); ++i) {
        const float* p = &buffer.paint[i * 4];
        if ((p[3] > 0.05f) && (p[3] < 0.95f)) {
            ++soft;
        }
        for (int c = 0; c < 3; ++c) {
            if (p[c] > p[3] + 1e-5f) {
                ++unpremultiplied;
            }
        }
        for (int c = 0; c < 4; ++c) {
            const float over = p[c] + view.rgba[i * 4 + (std::size_t)c] * (1.f - p[3]);
            if (std::abs(over - buffer.rgba[i * 4 + (std::size_t)c]) > 1e-5f) {
                ++offOver;
            }
        }
    }
    EXPECT_GT(soft, 0u) << "a soft brush leaves partial coverage";
    EXPECT_EQ(0u, unpremultiplied);
    EXPECT_EQ(0u, offOver) << "the buffer is the paint over the view";

    // A blur reads the view under it, so the session paints over its view again.
    addBrushStroke(paint, session, eRotoStrokeTypeBlur, "blur", kBlueU, 0.5);
    ASSERT_TRUE(render(paint, session, ImageLayerDesc::getRGBAComponents(), &buffer));
    EXPECT_FALSE(buffer.alone);
    EXPECT_TRUE(buffer.paint.empty());
    EXPECT_TRUE(pixelAt(buffer, kRedU, 0.5).touched);
}

TEST_F(USDTexturePaintPart1, FirstStrokeLaysOverTheTextureAtItsOwnResolution)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeCheckerTexture((dir.path() + QString::fromUtf8("/tex.exr")).toStdString());
    RotoLayerPtr session;
    NodePtr paint = createPaintedScene(dir, kTexturedQuad, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    const std::vector<float> before = tileTexels(renderTile(paint));

    // Green over a texture without green: the texel's green is the coverage it got.
    RotoStrokeItemPtr solid = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "solid", 0.5, 0.5);
    setColor(solid, 0., 1., 0.);
    solid->getBrushHardnessKnob()->setValue(0.);
    const std::vector<float> after = tileTexels(renderTile(paint));
    ASSERT_EQ((std::size_t)kSmallTile * kSmallTile * 4, before.size());
    ASSERT_EQ(before.size(), after.size());

    std::size_t outside = 0;
    std::size_t soft = 0;
    std::size_t changedOutside = 0;
    std::size_t offOver = 0;
    for (std::size_t i = 0; i < before.size(); i += 4) {
        const float* b = &before[i];
        const float* a = &after[i];
        const float coverage = a[1];
        if (coverage == 0.f) {
            ++outside;
            if ((a[0] != b[0]) || (a[1] != b[1]) || (a[2] != b[2]) || (a[3] != b[3])) {
                ++changedOutside;
            }
            continue;
        }
        if ((coverage > 0.05f) && (coverage < 0.95f)) {
            ++soft;
        }
        // The tiles are half floats.
        if ((std::abs(a[0] - b[0] * (1.f - coverage)) > 3e-3f) || (std::abs(a[2] - b[2] * (1.f - coverage)) > 3e-3f) || (std::abs(a[3] - (coverage + b[3] * (1.f - coverage))) > 3e-3f)) {
            ++offOver;
        }
    }
    EXPECT_GT(outside, 0u);
    EXPECT_GT(soft, 0u) << "a soft brush leaves partial coverage";
    EXPECT_EQ(0u, changedOutside) << "texels the stroke does not cover keep their values";
    EXPECT_EQ(0u, offOver) << "covered texels are the paint over the texture, texel by texel";
}

TEST_F(USDTexturePaintPart2, PaintOnlyStrokesStayPremultipliedWhereTheyOverlap)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    setPaintOnly(paint, true);
    RotoStrokeItemPtr green = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "green", kRedU, 0.5);
    setColor(green, 0., 1., 0.);
    green->getBrushHardnessKnob()->setValue(0.);
    RotoStrokeItemPtr white = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "white", kRedU + 0.05, 0.5);
    setColor(white, 1., 1., 1.);
    white->getBrushHardnessKnob()->setValue(0.);

    const std::vector<float> texels = tileTexels(renderTile(paint));
    ASSERT_EQ((std::size_t)kSmallTile * kSmallTile * 4, texels.size());
    std::size_t soft = 0;
    std::size_t unpremultiplied = 0;
    for (std::size_t i = 0; i < texels.size(); i += 4) {
        const float* t = &texels[i];
        if ((t[3] > 0.05f) && (t[3] < 0.95f)) {
            ++soft;
        }
        for (int c = 0; c < 3; ++c) {
            // The tiles are half floats.
            if (t[c] > t[3] + 1e-3f) {
                ++unpremultiplied;
            }
        }
    }
    EXPECT_GT(soft, 0u) << "soft brushes leave partial coverage";
    EXPECT_EQ(0u, unpremultiplied);
}

namespace {
// Stores the texture source gives as a viewer's prepare() would, and counts the texels of it whose
// alpha is partial, and of those the ones whose colour exceeds the alpha, which a premultiplied
// colour never does.
void
countStoredTexels(const LiveTextureSource& source,
                  double time,
                  std::size_t* soft,
                  std::size_t* exceeding)
{
    std::atomic<int> failed(-1);
    std::thread preparer([&]() { failed = LiveTextureStore::instance().prepare(LiveTextureSourceList(1, source), time); });
    EXPECT_TRUE(pumpUntil([&]() { return failed.load() != -1; }, 60000));
    preparer.join();
    ASSERT_EQ(0, failed.load());
    // A UDIM texture is held per tile, under the tile's URI.
    std::vector<std::string> uris;
    if (source.isUdim()) {
        for (int tile : source.getTiles(time)) {
            uris.push_back(source.getTileUri(time, tile));
        }
    } else {
        uris.push_back(source.getUri(time));
    }
    ASSERT_FALSE(uris.empty());
    *soft = 0;
    *exceeding = 0;
    for (const std::string& uri : uris) {
        const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(uri);
        ASSERT_TRUE(bool(buffer)) << uri;
        for (int y = 0; y < buffer->getHeight(); ++y) {
            const float* row = buffer->getRow(y);
            for (int x = 0; x < buffer->getWidth(); ++x) {
                const float* t = row + std::size_t(x) * 4;
                if ((t[3] > 0.05f) && (t[3] < 0.95f)) {
                    ++*soft;
                    for (int c = 0; c < 3; ++c) {
                        if (t[c] > t[3] + 1e-3f) {
                            ++*exceeding;
                            break;
                        }
                    }
                }
            }
        }
    }
}
} // anonymous namespace

TEST_F(USDTexturePaintPart3, PaintOnlyLiveTextureIsServedPremultipliedWhereTheConsumerReadsNoOpacity)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    setPaintOnly(paint, true);
    RotoStrokeItemPtr green = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "green", kRedU, 0.5);
    setColor(green, 0., 1., 0.);
    green->getBrushHardnessKnob()->setValue(0.);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));

    NodePtr consumer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLAYERTEXTUREPAINT));
    ASSERT_TRUE(bool(consumer));
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    LiveTextureSource straight;
    std::string error;
    ASSERT_TRUE(SceneNodeAuthoring::getOwnLiveTextureSource(*paint->getEffectInstance(), *consumer->getEffectInstance(), "rgba", &straight, &error));
    EXPECT_FALSE(straight.premultiplied);
    ASSERT_TRUE(SceneNodeAuthoring::isPremultipliedPaintSource(straight));

    LiveTextureSource premultiplied = straight;
    premultiplied.premultiplied = SceneNodeAuthoring::isPremultipliedPaintSource(premultiplied);
    std::size_t soft = 0;
    std::size_t exceeding = 0;
    countStoredTexels(premultiplied, time, &soft, &exceeding);
    EXPECT_GT(soft, 0u) << "a soft brush leaves partial coverage";
    EXPECT_EQ(0u, exceeding) << "the colour is the paint scaled by its coverage";

    std::size_t softStraight = 0;
    std::size_t exceedingStraight = 0;
    countStoredTexels(straight, time, &softStraight, &exceedingStraight);
    EXPECT_GT(exceedingStraight, 0u) << "a source not served premultiplied keeps the colour divided by its alpha";

    setPaintOnly(paint, false);
    LiveTextureSource overBase;
    ASSERT_TRUE(SceneNodeAuthoring::getOwnLiveTextureSource(*paint->getEffectInstance(), *consumer->getEffectInstance(), "rgba", &overBase, &error));
    EXPECT_TRUE(SceneNodeAuthoring::isPremultipliedPaintSource(overBase));
}

namespace {
/**
 * Paints strokeCount pen strokes with Multi-Stroke on and returns the dabs each one laid. Paced, the
 * event loop runs after every pen event, as under a real pen, so that the baker paints mid-stroke.
 **/
std::vector<quint64>
paintPenStrokes(const NodePtr& paint,
                USDTexturePaint* effect,
                int strokeCount,
                bool paced)
{
    std::vector<quint64> laid;
    USDTexturePaintInteract* view = effect->getViewInteract();
    EXPECT_TRUE(view != nullptr);
    if (!view) {
        return laid;
    }
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    const auto pace = [&]() {
        if (paced) {
            EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 30000));
        }
    };
    double timestamp = 1.;
    for (int n = 0; n < strokeCount; ++n) {
        // The rows repeat after eight strokes, so the later strokes cross pages earlier ones painted.
        const double v = 0.35 + 0.04 * (double)(n % 8);
        const quint64 dabsBefore = effect->getDirectDabsLaidCount();
        EXPECT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU - 0.06, v, 1., timestamp, time)) << "stroke " << n;
        pace();
        for (int i = 1; i <= 4; ++i) {
            timestamp += 1.;
            EXPECT_TRUE(view->penMotion(kRedU - 0.06 + 0.02 * i, v, 1., timestamp)) << "stroke " << n;
            pace();
        }
        EXPECT_TRUE(view->penUp());
        timestamp += 1.;
        EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000)) << "stroke " << n;
        laid.push_back(effect->getDirectDabsLaidCount() - dabsBefore);
    }

    return laid;
}

void
expectEachPenStrokeLaysOnlyItsOwnDabs(const NodePtr& paint,
                                      bool paced)
{
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect != nullptr);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));
    const std::vector<float> before = tileTexels(renderTile(paint));
    const std::size_t itemsBefore = allStrokes(paint).size();
    const quint64 replays = effect->getDirectReplayCount();
    const quint64 privateReplays = effect->getDirectPrivateReplayCount();
    const quint64 restarts = effect->getDirectLiveRestartCount();

    const int strokeCount = 12;
    const std::vector<quint64> laid = paintPenStrokes(paint, effect, strokeCount, paced);

    EXPECT_EQ(itemsBefore + 1, allStrokes(paint).size()) << "Multi-Stroke keeps the strokes in one item";
    ASSERT_EQ((std::size_t)strokeCount, laid.size());
    EXPECT_GT(laid[1], 0u);
    EXPECT_LE((double)laid.back(), 1.5 * (double)laid[1]) << "the last stroke laid " << laid.back() << " dabs, the second " << laid[1];
    EXPECT_EQ(replays, effect->getDirectReplayCount());
    EXPECT_EQ(privateReplays, effect->getDirectPrivateReplayCount());
    EXPECT_EQ(restarts, effect->getDirectLiveRestartCount()) << "each paint continued the dabs the one before laid";
    EXPECT_GT(countDifferences(before, tileTexels(renderTile(paint)), 0.f), 0u);
}
} // anon namespace

// Multi-Stroke adds every pen stroke to one item, so laying the item again whole would make each
// stroke cost all the strokes before it.
TEST_F(USDTexturePaintPart4, EachDirectPenStrokeLaysOnlyItsOwnDabs)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    expectEachPenStrokeLaysOnlyItsOwnDabs(paint, false);
}

// A stroke painted while the pen is still down first lays a lone point of it, which must not
// differ from where the stroke's dabs fall once it grows.
TEST_F(USDTexturePaintPart1, EachDirectPenStrokePaintedMidStrokeLaysOnlyItsOwnDabs)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    expectEachPenStrokeLaysOnlyItsOwnDabs(paint, true);
}

// A pen-down lays its press dab at the first paint, before the pen moves: the next pen stroke of a
// multi-stroke item starts its spacing at its own press point.
TEST_F(USDTexturePaintPart2, DirectPenDownLaysThePressDabOnTheFirstPaint)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr unused;
    NodePtr paint = createPaintedQuads(dir, &unused);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    ASSERT_TRUE(effect != nullptr);
    setPaintModel(paint, USDTexturePaint::ePaintModelDirect);
    pickBrush(effect);
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));
    const std::size_t itemsBefore = allStrokes(paint).size();
    const quint64 restarts = effect->getDirectLiveRestartCount();

    const std::vector<quint64> first = paintPenStrokes(paint, effect, 1, true);
    ASSERT_EQ(1u, first.size());
    EXPECT_GT(first.front(), 0u);
    const std::vector<float> before = tileTexels(renderTile(paint));

    USDTexturePaintInteract* view = effect->getViewInteract();
    ASSERT_TRUE(view != nullptr);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    const quint64 dabsBefore = effect->getDirectDabsLaidCount();
    const quint64 submittedBefore = TexturePaintBase::getPaintPhaseStats().firstPaintSubmittedAtNs;
    ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 100., time));
    EXPECT_TRUE(pumpUntil([&]() { return effect->getDirectDabsLaidCount() > dabsBefore; }, 30000)) << "the press dab is laid with the pen still down";
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 30000));
    EXPECT_GE(effect->getDirectDabsLaidCount(), dabsBefore + 1);
    const TexturePaintBase::PaintPhaseStats firstPaint = TexturePaintBase::getPaintPhaseStats();
    EXPECT_GT(firstPaint.firstPaintSubmittedAtNs, submittedBefore) << "the pen-down's paint is the stroke's first";
    if (gpuActive()) {
        EXPECT_GE(firstPaint.firstPaintDabs, 1u) << "the first paint plans the press dab";
        EXPECT_EQ(0u, firstPaint.firstPaintDabMisses) << "the press dab's ray hits the surface";
        EXPECT_EQ(0u, firstPaint.firstPaintDabsWithoutPages) << "the press dab reaches a page";
        EXPECT_EQ(0u, firstPaint.firstPaintEmptyBatches) << "the first paint's batch lays a page";
    }
    EXPECT_TRUE(view->penUp());
    EXPECT_TRUE(pumpUntil([&]() { return paintIdleKnob(paint); }, 30000));

    EXPECT_EQ(itemsBefore + 1, allStrokes(paint).size()) << "Multi-Stroke keeps both pen strokes in one item";
    EXPECT_EQ(restarts, effect->getDirectLiveRestartCount()) << "the press dab is the start of the pen stroke's dabs";
    EXPECT_GT(countDifferences(before, tileTexels(renderTile(paint)), 0.f), 0u) << "the press dab changed the texels under it";
}

TEST_F(USDTexturePaintPart3, AnimatedFramesDrawingTheSameStrokesShareATextureVersion)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(dir, &session);
    ASSERT_TRUE(bool(paint));
    useSmallTiles(paint);
    setTextureMode(paint, "animated");
    setProjectFrameRange(paint, 1, 9);
    USDTexturePaint::setSessionPaintModel(session, USDTexturePaint::ePaintModelDirect);
    RotoStrokeItemPtr stroke = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "short", kRedU, 0.5);
    setColor(stroke, 0., 1., 0.);
    limitLifetime(stroke, 5, 7);

    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLAYERTEXTUREPAINT));
    ASSERT_TRUE(bool(material));
    ASSERT_TRUE(material->connectInput(paint, kUSDLayerTexturePaintInputPaint));
    const auto readSource = [&](LiveTextureSource* source) {
        std::string error;

        return SceneNodeAuthoring::getLiveTextureSource(*material->getEffectInstance(), kUSDLayerTexturePaintInputPaint, "rgba", source, &error);
    };
    const auto urisOf = [](const LiveTextureSource& source) {
        std::vector<std::string> uris;
        for (int frame = 1; frame <= 9; ++frame) {
            uris.push_back(source.getUri(frame));
        }

        return uris;
    };
    const auto prepareAt = [](const LiveTextureSource& source,
                              int frame) {
        std::atomic<bool> prepared(false);
        std::atomic<int> failed(-1);
        std::thread preparer([&]() {
            failed = LiveTextureStore::instance().prepare(LiveTextureSourceList(1, source), frame);
            prepared = true;
        });
        EXPECT_TRUE(pumpUntil([&]() { return prepared.load(); }, 60000)) << "frame " << frame;
        preparer.join();
        EXPECT_EQ(0, failed.load()) << "frame " << frame;
    };

    LiveTextureSource source;
    ASSERT_TRUE(readSource(&source));
    ASSERT_TRUE(bool(source.frameVersions)) << "an Animated texture with frame-invariant strokes is keyed per frame";
    const std::vector<std::string> uris = urisOf(source);
    for (int frame = 1; frame <= 9; ++frame) {
        const bool drawn = (frame >= 5) && (frame <= 7);
        EXPECT_EQ(uris[drawn ? 4 : 0], uris[frame - 1]) << "frame " << frame << " shares the version of the frames drawing what it draws";
    }
    EXPECT_NE(uris[0], uris[4]) << "frames drawing the stroke never share the version of frames without it";

    prepareAt(source, 1);
    prepareAt(source, 5);
    const std::size_t rendersBefore = totalRenders();
    const LiveTextureStore::Stats statsBefore = LiveTextureStore::instance().getStats();
    for (int frame : { 2, 3, 4, 6, 7, 8, 9, 5, 1 }) {
        prepareAt(source, frame);
    }
    EXPECT_EQ(rendersBefore, totalRenders()) << "stepping across frames that draw the same strokes renders nothing";
    const LiveTextureStore::Stats statsAfter = LiveTextureStore::instance().getStats();
    EXPECT_EQ(statsBefore.rendered, statsAfter.rendered);
    EXPECT_EQ(statsBefore.versions, statsAfter.versions) << "and stores no new version";

    // An edit of the stroke changes the frames it is drawn at, and only those.
    setColor(stroke, 0., 0., 1.);
    LiveTextureSource edited;
    ASSERT_TRUE(readSource(&edited));
    const std::vector<std::string> editedUris = urisOf(edited);
    for (int frame = 1; frame <= 9; ++frame) {
        const bool drawn = (frame >= 5) && (frame <= 7);
        if (drawn) {
            EXPECT_NE(uris[frame - 1], editedUris[frame - 1]) << "frame " << frame;
        } else {
            EXPECT_EQ(uris[frame - 1], editedUris[frame - 1]) << "frame " << frame;
        }
    }

    // A second stroke on frame 6 alone parts frame 6 from frames 5 and 7.
    RotoStrokeItemPtr second = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "single", kBlueU, 0.5);
    limitLifetime(second, 6, 6);
    LiveTextureSource split;
    ASSERT_TRUE(readSource(&split));
    const std::vector<std::string> splitUris = urisOf(split);
    EXPECT_EQ(splitUris[4], splitUris[6]);
    EXPECT_NE(splitUris[4], splitUris[5]);
    EXPECT_EQ(editedUris[4], splitUris[4]) << "frames the new stroke is not drawn at keep their version";
    EXPECT_EQ(editedUris[0], splitUris[0]);

    // Taking the stroke and the edit back gives every frame its first version again.
    paint->getRotoContext()->removeItem(second);
    second.reset();
    setColor(stroke, 0., 1., 0.);
    LiveTextureSource restored;
    ASSERT_TRUE(readSource(&restored));
    EXPECT_EQ(uris, urisOf(restored));
    const std::size_t rendersRestored = totalRenders();
    prepareAt(restored, 6);
    prepareAt(restored, 3);
    EXPECT_EQ(rendersRestored, totalRenders()) << "the restored frames find their versions stored";
}
