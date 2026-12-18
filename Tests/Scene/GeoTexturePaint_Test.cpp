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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>

#include "BaseTest.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/GeoUVFlatten.h"
#include "Engine/Nodes/Geometry/GeoUVLayout.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/Nodes/Scene/GeoTexturePaint.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneRasterCamera.h"
#include "Engine/Nodes/Scene/TexturePaintBase.h"
#include "Engine/Nodes/Scene/USDTexturePaint.h"
#include "Engine/Nodes/Scene/USDTexturePaintThroughView.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPoint.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/SceneDisplaySource.h"
#include "Engine/UndoCommand.h"
#include "Engine/ViewIdx.h"

#include "UdimTilesTestEffect.h"

#define kGeoTexturePaintTestQuadsPluginID "test.natron.built-in.GeoTexturePaintQuads"

NATRON_NAMESPACE_ENTER

/**
 * @brief Two quads in z = 0 facing +Z, /geo/left over x in [-3, 0] and /geo/right over x in
 * [0, 3], both over y in [-2, 2]: viewCamera() sees them edge to edge. Each is in the primitive
 * group of its name. uv runs with the position, from 0 to 1 across both quads.
 **/
struct GeoTexturePaintTestQuadsLayout {
    bool uv = true;
    // Point Cd, red at x = -3 to blue at x = 3.
    bool cd = false;
    // The right quad's uv one tile along, in tile 1002.
    bool rightInTile1002 = false;
    // The right quad's uv over the left quad's.
    bool overlap = false;
    // A packed primitive besides the quads, in no group.
    bool packed = false;
};

class GeoTexturePaintTestQuads
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new GeoTexturePaintTestQuads(n);
    }

    explicit GeoTexturePaintTestQuads(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    void setLayout(const GeoTexturePaintTestQuadsLayout& next)
    {
        {
            std::lock_guard<std::mutex> locker(_mutex);
            _layout = next;
        }
        getNode()->markHashDirty();
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL
    {
        return false;
    }

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL
    {
        std::lock_guard<std::mutex> locker(_mutex);
        h.appendI64(_layout.uv);
        h.appendI64(_layout.cd);
        h.appendI64(_layout.rightInTile1002);
        h.appendI64(_layout.overlap);
        h.appendI64(_layout.packed);
    }

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = kGeoTexturePaintTestQuadsPluginID,
        .label = "Test GeoTexturePaint Quads",
        .grouping = "Other/Test",
        .outputKind = eDataKindGeometry,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    static void buildQuads(const GeoTexturePaintTestQuadsLayout& layout,
                           GeoDetailBuilder& b)
    {
        const double xs[2][2] = { { -3., 0. }, { 0., 3. } };
        double positions[8][2];
        GeoOffset quads[2];
        for (int q = 0; q < 2; ++q) {
            const GeoOffset first = b.appendPoints(4);
            const double corners[4][2] = { { xs[q][0], -2. }, { xs[q][1], -2. }, { xs[q][1], 2. }, { xs[q][0], 2. } };
            for (int k = 0; k < 4; ++k) {
                b.setPointPosition(first + k, corners[k][0], corners[k][1], 0.);
                positions[q * 4 + k][0] = corners[k][0];
                positions[q * 4 + k][1] = corners[k][1];
            }
            const GeoOffset polygon[4] = { first, first + 1, first + 2, first + 3 };
            quads[q] = b.appendPrimitive(eGeoPrimitivePolygon, polygon);
        }
        std::size_t pointCount = 8;
        if (layout.packed) {
            GeoDetailBuilder inner;
            const GeoOffset innerFirst = inner.appendPoints(3);
            inner.setPointPosition(innerFirst, 0., 0., 0.);
            inner.setPointPosition(innerFirst + 1, 1., 0., 0.);
            inner.setPointPosition(innerFirst + 2, 0., 1., 0.);
            const GeoOffset triangle[3] = { innerFirst, innerFirst + 1, innerFirst + 2 };
            inner.appendPrimitive(eGeoPrimitivePolygon, triangle);
            const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(inner.finish());
            const GeoOffset pivot = b.appendPoints(1);
            b.setPointPosition(pivot, 0., 0., 1.);
            (void)geoAppendPackedGeometry(b, pivot, contained);
            ++pointCount;
        }

        GeoAttributeDesc pathDesc;
        pathDesc.name = "path";
        pathDesc.storage = eGeoStorageString;
        GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
        path.setString((std::size_t)quads[0], "/geo/left");
        path.setString((std::size_t)quads[1], "/geo/right");
        b.addGroup(eGeoAttribClassPrimitive, "left").add(quads[0]);
        b.addGroup(eGeoAttribClassPrimitive, "right").add(quads[1]);

        if (layout.uv) {
            GeoAttributeDesc uvDesc;
            uvDesc.name = "uv";
            uvDesc.storage = eGeoStorageFloat32;
            uvDesc.tupleSize = 2;
            GeoAttribute& uv = b.addAttribute(eGeoAttribClassPoint, uvDesc);
            for (std::size_t p = 0; p < pointCount; ++p) {
                float value[2] = { 0.f, 0.f };
                if (p < 8) {
                    float shift = 0.f;
                    if (p >= 4) {
                        shift = layout.rightInTile1002 ? 0.5f : layout.overlap ? -0.5f
                                                                               : 0.f;
                    }
                    value[0] = (float)((positions[p][0] + 3.) / 6.) + shift;
                    value[1] = (float)((positions[p][1] + 2.) / 4.);
                }
                uv.setTuple<float>(p, std::span<const float>(value, 2));
            }
        }
        if (layout.cd) {
            GeoAttributeDesc cdDesc;
            cdDesc.name = "Cd";
            cdDesc.storage = eGeoStorageFloat32;
            cdDesc.tupleSize = 3;
            GeoAttribute& cd = b.addAttribute(eGeoAttribClassPoint, cdDesc);
            for (std::size_t p = 0; p < pointCount; ++p) {
                const float a = (p < 8) ? (float)((positions[p][0] + 3.) / 6.) : 0.f;
                const float value[3] = { 1.f - a, 0.f, a };
                cd.setTuple<float>(p, std::span<const float>(value, 3));
            }
        }
    }

    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& /*args*/,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        GeoTexturePaintTestQuadsLayout current;
        {
            std::lock_guard<std::mutex> locker(_mutex);
            current = _layout;
        }

        return renderGeometryGenerator([current](GeoDetailBuilder& detail, std::string* /*error*/) {
            buildQuads(current, detail);

            return eStatusOK;
        },
                                       outputDetail, errorMessage);
    }

    mutable std::mutex _mutex;
    GeoTexturePaintTestQuadsLayout _layout;
};

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

namespace {
const int kSmallTile = 1024;

void
registerGeoTexturePaintTestQuadsOnce()
{
    static std::once_flag once;
    std::call_once(once, []() {
        EffectInstancePtr node(GeoTexturePaintTestQuads::BuildEffect(NodePtr()));
        std::map<std::string, void (*)()> functions;
        functions.insert(std::make_pair("BuildEffect", (void (*)())&GeoTexturePaintTestQuads::BuildEffect));
        LibraryBinary* binary = new LibraryBinary(functions);
        std::list<std::string> grouping;
        node->getPluginGrouping(&grouping);
        QStringList qgrouping;
        for (std::list<std::string>::iterator it = grouping.begin(); it != grouping.end(); ++it) {
            qgrouping.push_back(QString::fromUtf8(it->c_str()));
        }
        Plugin* p = appPTR->registerPlugin(QString(), qgrouping, QString::fromUtf8(node->getPluginID().c_str()), QString::fromUtf8(node->getPluginLabel().c_str()),
                                           QString::fromUtf8(""), QStringList(), node->isReader(), node->isWriter(), binary, node->renderThreadSafety() == eRenderSafetyUnsafe, node->getMajorVersion(), node->getMinorVersion(), false);
        p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(p->getPluginLabel()));
    });
}

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

TexturePaintBase*
getPaint(const NodePtr& node)
{
    return node ? dynamic_cast<TexturePaintBase*>(node->getEffectInstance().get()) : nullptr;
}

GeoTexturePaintTestQuads*
getQuads(const NodePtr& node)
{
    return node ? dynamic_cast<GeoTexturePaintTestQuads*>(node->getEffectInstance().get()) : nullptr;
}

// Orthographic, at z = 5 looking down -Z, 4 units high and 6 wide.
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

// As viewCamera(), but at y = 5 looking down -Y with -Z up, so it sees a grid as viewCamera() sees a card.
SceneRaster::ExplicitCamera
topCamera()
{
    SceneRaster::ExplicitCamera camera = viewCamera();
    const double cameraToWorld[16] = { 1., 0., 0., 0., 0., 0., -1., 0., 0., 1., 0., 0., 0., 5., 0., 1. };

    std::copy(cameraToWorld, cameraToWorld + 16, camera.cameraToWorld);

    return camera;
}

struct Texel {
    float rgba[4];
};

void
expectColor(const Texel& texel,
            float r,
            float g,
            float b,
            float a,
            const char* what,
            float tolerance = 2e-3f)
{
    EXPECT_NEAR(r, texel.rgba[0], tolerance) << what;
    EXPECT_NEAR(g, texel.rgba[1], tolerance) << what;
    EXPECT_NEAR(b, texel.rgba[2], tolerance) << what;
    EXPECT_NEAR(a, texel.rgba[3], tolerance) << what;
}

void
useSmallTiles(const NodePtr& paint)
{
    getKnob<KnobChoice>(paint, kTexturePaintParamTileResolution)->setValueFromID("1K", 0);
    getKnob<KnobChoice>(paint, kTexturePaintParamBufferResolution)->setValueFromID("1K", 0);
}

ImagePtr
renderTileAt(const NodePtr& paint,
             double time)
{
    RectI rendered;

    return renderNodeImage(paint, time, ViewIdx(0), 0, RectI(0, 0, kSmallTile, kSmallTile), ImageLayerDesc::getRGBAComponents(), &rendered);
}

ImagePtr
renderTile(const NodePtr& paint)
{
    return renderTileAt(paint, 1.);
}

// The texel of tile under texture coordinates (s, t) within the tile.
Texel
texelAt(const ImagePtr& tile,
        double s,
        double t)
{
    Texel texel = { { 0.f, 0.f, 0.f, 0.f } };
    const int x = std::min(kSmallTile - 1, std::max(0, (int)(s * kSmallTile)));
    const int y = std::min(kSmallTile - 1, std::max(0, (int)(t * kSmallTile)));

    if (!tile || !tile->getBounds().contains(x, y)) {
        ADD_FAILURE() << "no texel at " << x << ", " << y;

        return texel;
    }
    Image::ReadAccess access(tile.get());
    const float* in = reinterpret_cast<const float*>(access.pixelAt(x, y));
    const int nComps = (int)tile->getComponentsCount();
    for (int c = 0; (c < nComps) && (c < 4) && in; ++c) {
        texel.rgba[c] = in[c];
    }

    return texel;
}

// The centre, in texture coordinates, of the texel texelAt() reads at s.
double
texelCentre(double s)
{
    return ((double)std::min(kSmallTile - 1, std::max(0, (int)(s * kSmallTile))) + 0.5) / kSmallTile;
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

std::size_t
countPainted(const std::vector<float>& texels)
{
    std::size_t count = 0;
    for (std::size_t i = 3; i < texels.size(); i += 4) {
        if (texels[i] > 0.f) {
            ++count;
        }
    }

    return count;
}

/**
 * A stroke of type in session, across normalized view point (u, v), large enough to cover the
 * texel there, shown at every frame.
 **/
RotoStrokeItemPtr
addBrushStroke(const NodePtr& paint,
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

// A solid stroke along v from normalized view point u0 to u1.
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

void
setColor(const RotoStrokeItemPtr& stroke,
         double r,
         double g,
         double b)
{
    KnobColorPtr color = stroke->getColorKnob();
    color->setValue(r, ViewSpec::all(), 0);
    color->setValue(g, ViewSpec::all(), 1);
    color->setValue(b, ViewSpec::all(), 2);
}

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
setProjectFrameRange(const NodePtr& node,
                     int first,
                     int last)
{
    KnobIntPtr range = std::dynamic_pointer_cast<KnobInt>(node->getApp()->getProject()->getKnobByName("frameRange"));

    ASSERT_TRUE(bool(range));
    range->setValue(first, ViewSpec::all(), 0);
    range->setValue(last, ViewSpec::all(), 1);
}

void
setConstantColor(const NodePtr& constant,
                 const double rgba[4])
{
    KnobColorPtr color = getKnob<KnobColor>(constant, kConstantParamColor);
    ASSERT_TRUE(bool(color));
    for (int c = 0; c < 4; ++c) {
        color->setValue(rgba[c], ViewSpec::all(), c);
    }
}

// The message the node shows, empty when it shows none.
std::string
persistentMessage(const NodePtr& node,
                  int* type)
{
    QString message;

    *type = -1;
    node->getPersistentMessage(&message, type, false);

    return message.toStdString();
}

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
    EXPECT_TRUE(pumpUntil([&]() { return !getPaint(paint)->isBaking(); }, 30000));
}

void
setBakeOutputPath(const NodePtr& paint,
                  const QTemporaryDir& dir)
{
    getKnob<KnobOutputFile>(paint, kTexturePaintParamBakeOutputPath)->setValue((dir.path() + QString::fromUtf8("/out.<UDIM>.exr")).toStdString());
}
} // anonymous namespace

class GeoTexturePaintTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    // Texture paint nodes start in the Buffer model, which these tests assume unless they set Direct.
    NodePtr createNode(const QString& pluginID,
                       int majorVersion = -1,
                       int minorVersion = -1)
    {
        NodePtr node = BaseTest::createNode(pluginID, majorVersion, minorVersion);
        if (node && ((pluginID == QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT)) || (pluginID == QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT)))) {
            KnobChoicePtr model = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kTexturePaintParamPaintModel));
            if (model) {
                model->setValueFromID("buffer", 0);
            }
        }

        return node;
    }

    /**
     * A GeoTexturePaint over the test quads with layout, with one session through viewCamera()
     * and small tiles. Null after a gtest failure.
     **/
    NodePtr createPaintedQuads(const GeoTexturePaintTestQuadsLayout& layout,
                               NodePtr* quads,
                               RotoLayerPtr* session)
    {
        registerGeoTexturePaintTestQuadsOnce();
        *quads = createNode(QString::fromUtf8(kGeoTexturePaintTestQuadsPluginID));
        NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
        if (!getQuads(*quads) || !getPaint(paint)) {
            ADD_FAILURE() << "the test quads or GeoTexturePaint are not registered";

            return NodePtr();
        }
        getQuads(*quads)->setLayout(layout);
        connectNodes(*quads, paint, kGeoTexturePaintInputGeometry, true);
        useSmallTiles(paint);
        *session = getPaint(paint)->addSession(viewCamera());
        if (!*session) {
            ADD_FAILURE() << "no session";

            return NodePtr();
        }

        return paint;
    }
};

// ---------------------------------------------------------------------------------------------
// The node and its sessions

TEST_F(GeoTexturePaintTest, CreatesWithInputs)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(bool(node));
    TexturePaintBase* effect = getPaint(node);
    ASSERT_NE(effect, nullptr);

    ASSERT_EQ(12, effect->getNInputs());
    EXPECT_EQ(std::string("Geometry"), effect->getInputLabel(kGeoTexturePaintInputGeometry));
    EXPECT_EQ(eDataKindGeometry, effect->getInputDataKind(kGeoTexturePaintInputGeometry));
    EXPECT_FALSE(effect->isInputOptional(kGeoTexturePaintInputGeometry));
    EXPECT_EQ(std::string("Base"), effect->getInputLabel(kGeoTexturePaintInputBase));
    EXPECT_EQ(eDataKindImage, effect->getInputDataKind(kGeoTexturePaintInputBase));
    EXPECT_TRUE(effect->isInputOptional(kGeoTexturePaintInputBase));
    EXPECT_EQ(std::string("Camera"), effect->getInputLabel(kGeoTexturePaintInputCamera));
    EXPECT_EQ(eDataKindScene, effect->getInputDataKind(kGeoTexturePaintInputCamera));
    EXPECT_TRUE(effect->isInputOptional(kGeoTexturePaintInputCamera));
    for (int i = 3; i < 12; ++i) {
        const std::string label = "Bg" + std::to_string(i - 1);
        EXPECT_EQ(label, effect->getInputLabel(i));
        EXPECT_EQ(eDataKindImage, effect->getInputDataKind(i)) << label;
        EXPECT_TRUE(effect->isInputOptional(i)) << label;
    }
    EXPECT_EQ(std::make_pair(3, 9), effect->paintThroughInputs());
    EXPECT_TRUE(bool(node->getKnobByName("bg2Projection")));
    EXPECT_TRUE(bool(node->getKnobByName("bg10Projection")));

    KnobStringPtr group = getKnob<KnobString>(node, kGeoTexturePaintParamGroup);
    ASSERT_TRUE(bool(group));
    EXPECT_EQ(std::string("Group"), group->getLabel());
    EXPECT_FALSE(bool(node->getKnobByName(kUSDTexturePaintParamPrimPattern)));
    EXPECT_FALSE(bool(node->getKnobByName(kUSDTexturePaintParamUvPrimvar)));
    EXPECT_FALSE(bool(node->getKnobByName(kUSDTexturePaintParamBakeInputs)));

    EXPECT_EQ(std::string(PLUGINID_NATRON_GEOTEXTUREPAINTVIEW), effect->sessionViewPluginId());
    EXPECT_EQ(std::string(PLUGINID_NATRON_GEOTEXTUREPAINTTHROUGHVIEW), effect->throughViewPluginId());
}

TEST_F(GeoTexturePaintTest, SourceEntriesReadTheBgInputs)
{
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(GeoTexturePaintTestQuadsLayout(), &quads, &session);
    ASSERT_TRUE(bool(paint));
    TexturePaintBase* effect = getPaint(paint);

    EXPECT_EQ(-1, effect->sourceEntryToInput(0)) << "foreground";
    EXPECT_EQ(-1, effect->sourceEntryToInput(1)) << "background";
    EXPECT_EQ(GeoTexturePaint::kFirstPaintThroughInput, effect->sourceEntryToInput(2)) << "background2 is Bg2, not Base";
    EXPECT_EQ(std::string("Bg2"), effect->getInputLabel(effect->sourceEntryToInput(2)));
    EXPECT_EQ(std::string("Bg10"), effect->getInputLabel(effect->sourceEntryToInput(10)));
    EXPECT_EQ(-1, effect->sourceEntryToInput(11));

    NodePtr base = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr bg2 = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr bg10 = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(base && bg2 && bg10);
    connectNodes(base, paint, kGeoTexturePaintInputBase, true);
    connectNodes(bg2, paint, effect->sourceEntryToInput(2), true);
    connectNodes(bg10, paint, effect->sourceEntryToInput(10), true);

    RotoStrokeItemPtr reveal = addBrushStroke(paint, session, eRotoStrokeTypeReveal, "reveal", 0.5, 0.5);
    ASSERT_TRUE(bool(reveal));
    reveal->getBrushSourceTypeKnob()->setValue(2);
    paint->getRotoContext()->refreshRotoPaintTree();
    EXPECT_EQ(std::vector<int>(1, GeoTexturePaint::kFirstPaintThroughInput), effect->getPaintThroughInputsInUse());
    EXPECT_TRUE(bool(effect->getPaintTreeRevealSource(*reveal, 2))) << "the buffer reads Bg2";

    reveal->getBrushSourceTypeKnob()->setValue(10);
    paint->getRotoContext()->refreshRotoPaintTree();
    EXPECT_EQ(std::vector<int>(1, GeoTexturePaint::kFirstPaintThroughInput + 8), effect->getPaintThroughInputsInUse());
    EXPECT_TRUE(bool(effect->getPaintTreeRevealSource(*reveal, 10))) << "the buffer reads Bg10";
}

TEST_F(GeoTexturePaintTest, PaintsQuadSession)
{
    NodePtr grid = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(grid && getPaint(paint));
    getKnob<KnobChoice>(grid, kGeoPrimitiveParamType)->setValueFromID("grid", 0);
    KnobDoublePtr size = getKnob<KnobDouble>(grid, kGeoPrimitiveParamGridSize);
    ASSERT_TRUE(bool(size));
    size->setValue(6., ViewSpec::all(), 0);
    size->setValue(4., ViewSpec::all(), 1);
    connectNodes(grid, paint, kGeoTexturePaintInputGeometry, true);
    useSmallTiles(paint);
    RotoLayerPtr session = getPaint(paint)->addSession(topCamera());
    ASSERT_TRUE(bool(session));
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "red", 1. / 3., 0.5), 1., 0., 0.);

    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    // The grid's uv runs with x and against z, as the view does: view u = 1/3 is s = 1/3.
    expectColor(texelAt(tile, 1. / 3., 0.5), 1.f, 0.f, 0.f, 1.f, "under the stroke");
    expectColor(texelAt(tile, 0.75, 0.5), 0.f, 0.f, 0.f, 0.f, "away from the stroke, over no base");
}

TEST_F(GeoTexturePaintTest, SaveLoadRoundTrip)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(GeoTexturePaintTestQuadsLayout(), &quads, &session);
    ASSERT_TRUE(bool(paint));
    getKnob<KnobString>(paint, kGeoTexturePaintParamGroup)->setValue(std::string("left"));
    RotoStrokeItemPtr stroke = addSpanStroke(paint, session, "across", 0.17, 0.83, 0.5);
    setColor(stroke, 0., 1., 0.);
    const std::vector<float> before = tileTexels(renderTile(paint));
    const std::string name = paint->getScriptName();

    ProjectPtr project = getApp()->getProject();
    const QString dirPath = dir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("geo-texture-paint.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    stroke.reset();
    session.reset();
    paint.reset();
    quads.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    KnobStringPtr group = getKnob<KnobString>(loaded, kGeoTexturePaintParamGroup);
    ASSERT_TRUE(bool(group));
    EXPECT_EQ(std::string("left"), group->getValue());
    ImagePtr tile = renderTile(loaded);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.25, 0.5), 0.f, 1.f, 0.f, 1.f, "the stroke on the left quad");
    expectColor(texelAt(tile, 0.75, 0.5), 0.f, 0.f, 0.f, 0.f, "the right quad, outside the group");
    EXPECT_EQ(0u, countDifferences(before, tileTexels(tile), 0.f));
}

TEST_F(GeoTexturePaintTest, StaticPinsFirstFrame)
{
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(card && getPaint(paint));
    setProjectFrameRange(paint, 1, 9);
    // The card is 6 wide at frame 1 and 12 wide from frame 5: view u = 1/3, x = -1, is s = 1/3
    // on the first and s = 5/12 on the second.
    KnobDoublePtr size = getKnob<KnobDouble>(card, kGeoPrimitiveParamCardSize);
    ASSERT_TRUE(bool(size));
    size->setValueAtTime(1., 6., ViewSpec::all(), 0);
    size->setValueAtTime(1., 4., ViewSpec::all(), 1);
    size->setValueAtTime(5., 12., ViewSpec::all(), 0);
    size->setValueAtTime(5., 4., ViewSpec::all(), 1);
    connectNodes(card, paint, kGeoTexturePaintInputGeometry, true);
    useSmallTiles(paint);
    RotoLayerPtr session = getPaint(paint)->addSession(viewCamera());
    ASSERT_TRUE(bool(session));
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "green", 1. / 3., 0.5), 0., 1., 0.);

    {
        const ImagePtr atOne = renderTileAt(paint, 1.);
        const ImagePtr atFive = renderTileAt(paint, 5.);
        ASSERT_TRUE(atOne && atFive);
        expectColor(texelAt(atFive, 1. / 3., 0.5), 0.f, 1.f, 0.f, 1.f, "the stroke where the first frame's card took it");
        EXPECT_LT(texelAt(atFive, 5. / 12., 0.5).rgba[1], 0.5f) << "not where frame 5's card would take it";
        EXPECT_EQ(0u, countDifferences(tileTexels(atOne), tileTexels(atFive), 0.f));
    }

    setProjectFrameRange(paint, 5, 9);
    appPTR->clearAllCaches();
    const ImagePtr moved = renderTileAt(paint, 5.);
    ASSERT_TRUE(bool(moved));
    expectColor(texelAt(moved, 5. / 12., 0.5), 0.f, 1.f, 0.f, 1.f, "the stroke on the new first frame's card");
    EXPECT_LT(texelAt(moved, 1. / 3., 0.5).rgba[1], 0.5f) << "no longer where frame 1's card took it";
}

TEST_F(GeoTexturePaintTest, StaticFollowsFrameRangeWithoutClearingCaches)
{
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(card && getPaint(paint));
    setProjectFrameRange(paint, 1, 9);
    // As in StaticPinsFirstFrame: view u = 1/3 is s = 1/3 on frame 1's card and s = 5/12 on
    // frame 5's.
    KnobDoublePtr size = getKnob<KnobDouble>(card, kGeoPrimitiveParamCardSize);
    ASSERT_TRUE(bool(size));
    size->setValueAtTime(1., 6., ViewSpec::all(), 0);
    size->setValueAtTime(1., 4., ViewSpec::all(), 1);
    size->setValueAtTime(5., 12., ViewSpec::all(), 0);
    size->setValueAtTime(5., 4., ViewSpec::all(), 1);
    connectNodes(card, paint, kGeoTexturePaintInputGeometry, true);
    useSmallTiles(paint);
    RotoLayerPtr session = getPaint(paint)->addSession(viewCamera());
    ASSERT_TRUE(bool(session));
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "green", 1. / 3., 0.5), 0., 1., 0.);

    // Held so that its cache entry survives: only a hash that moved with the range avoids it.
    const ImagePtr before = renderTileAt(paint, 5.);
    ASSERT_TRUE(bool(before));
    expectColor(texelAt(before, 1. / 3., 0.5), 0.f, 1.f, 0.f, 1.f, "the stroke where frame 1's card took it");

    setProjectFrameRange(paint, 5, 9);
    const ImagePtr after = renderTileAt(paint, 5.);
    ASSERT_TRUE(bool(after));
    EXPECT_NE(before.get(), after.get());
    expectColor(texelAt(after, 5. / 12., 0.5), 0.f, 1.f, 0.f, 1.f, "the stroke on the new first frame's card");
    EXPECT_LT(texelAt(after, 1. / 3., 0.5).rgba[1], 0.5f) << "no longer where frame 1's card took it";
}

TEST_F(GeoTexturePaintTest, AnimatedIgnoresFrameRange)
{
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(bool(getPaint(paint)));
    EXPECT_TRUE(paint->dependsOnProjectFrameRange());
    getKnob<KnobChoice>(paint, kTexturePaintParamTextureMode)->setValueFromID("animated", 0);
    EXPECT_FALSE(paint->dependsOnProjectFrameRange());
}

// ---------------------------------------------------------------------------------------------
// The base

TEST_F(GeoTexturePaintTest, BaseImageWins)
{
    GeoTexturePaintTestQuadsLayout layout;
    layout.cd = true;
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(layout, &quads, &session);
    ASSERT_TRUE(bool(paint));
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    const double base[4] = { 0.25, 0.5, 0.75, 1. };
    setConstantColor(constant, base);
    connectNodes(constant, paint, kGeoTexturePaintInputBase, true);

    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    for (double s : { 0.05, 0.25, 0.5, 0.75, 0.95 }) {
        for (double t : { 0.1, 0.5, 0.9 }) {
            expectColor(texelAt(tile, s, t), 0.25f, 0.5f, 0.75f, 1.f, "the Base image, not Cd");
        }
    }
}

TEST_F(GeoTexturePaintTest, CdWhenNoBase)
{
    GeoTexturePaintTestQuadsLayout layout;
    layout.cd = true;
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(layout, &quads, &session);
    ASSERT_TRUE(bool(paint));

    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    // Cd runs from red at s = 0 to blue at s = 1; the tiles are half floats.
    for (double s : { 0.1, 0.3, 0.45, 0.55, 0.7, 0.9 }) {
        const float a = (float)texelCentre(s);
        for (double t : { 0.2, 0.5, 0.8 }) {
            expectColor(texelAt(tile, s, t), 1.f - a, 0.f, a, 1.f, "Cd interpolated across the quads");
        }
    }
}

TEST_F(GeoTexturePaintTest, EmptyWhenNeither)
{
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(GeoTexturePaintTestQuadsLayout(), &quads, &session);
    ASSERT_TRUE(bool(paint));

    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    EXPECT_EQ(0u, countDifferences(tileTexels(tile), std::vector<float>((std::size_t)kSmallTile * kSmallTile * 4, 0.f), 0.f));
}

TEST_F(GeoTexturePaintTest, BaseUdimTiles)
{
    registerUdimTilesTestEffectOnce();
    GeoTexturePaintTestQuadsLayout layout;
    layout.rightInTile1002 = true;
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(layout, &quads, &session);
    ASSERT_TRUE(bool(paint));
    NodePtr udims = createNode(QString::fromUtf8(kUdimTilesTestPluginID));
    UdimTilesTestEffect* udimEffect = udims ? dynamic_cast<UdimTilesTestEffect*>(udims->getEffectInstance().get()) : nullptr;
    ASSERT_NE(udimEffect, nullptr);
    connectNodes(udims, paint, kGeoTexturePaintInputBase, true);

    // Each declared tile renders its number less 1000 in red.
    KnobIntPtr outputTile = getKnob<KnobInt>(paint, kTexturePaintParamOutputTile);
    ASSERT_TRUE(bool(outputTile));
    outputTile->setValue(1001);
    ImagePtr first = renderTile(paint);
    ASSERT_TRUE(bool(first));
    expectColor(texelAt(first, 0.25, 0.5), 1.f, 0.f, 0.f, 1.f, "tile 1001's base");
    outputTile->setValue(1002);
    ImagePtr second = renderTile(paint);
    ASSERT_TRUE(bool(second));
    expectColor(texelAt(second, 0.25, 0.5), 2.f, 0.f, 0.f, 1.f, "tile 1002's base");
    expectColor(texelAt(second, 0.75, 0.5), 2.f, 0.f, 0.f, 1.f, "tile 1002's base outside the quad");
    int type = -1;
    EXPECT_EQ(std::string(), persistentMessage(paint, &type));

    udimEffect->setTilesByFrame({ { 1, "1001" } });
    ImagePtr undeclared = renderTile(paint);
    ASSERT_TRUE(bool(undeclared));
    expectColor(texelAt(undeclared, 0.25, 0.5), 0.f, 0.f, 0.f, 0.f, "no base for a tile the image does not declare");
    const std::string message = persistentMessage(paint, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_NE(std::string::npos, message.find("1002")) << message;
}

TEST_F(GeoTexturePaintTest, BaseChangeRebuilds)
{
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(GeoTexturePaintTestQuadsLayout(), &quads, &session);
    ASSERT_TRUE(bool(paint));
    TexturePaintBase* effect = getPaint(paint);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    const double red[4] = { 1., 0., 0., 1. };
    setConstantColor(constant, red);

    const U64 withoutBase = effect->getTileCacheKeyForTesting(1.);
    connectNodes(constant, paint, kGeoTexturePaintInputBase, true);
    const U64 redBase = effect->getTileCacheKeyForTesting(1.);
    EXPECT_NE(withoutBase, redBase);
    expectColor(texelAt(renderTile(paint), 0.5, 0.5), 1.f, 0.f, 0.f, 1.f, "the red base");

    const double blue[4] = { 0., 0., 1., 1. };
    setConstantColor(constant, blue);
    const U64 blueBase = effect->getTileCacheKeyForTesting(1.);
    EXPECT_NE(redBase, blueBase);
    expectColor(texelAt(renderTile(paint), 0.5, 0.5), 0.f, 0.f, 1.f, 1.f, "the edited base");
}

// ---------------------------------------------------------------------------------------------
// Group, errors and warnings

TEST_F(GeoTexturePaintTest, GroupRestrictsPainting)
{
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(GeoTexturePaintTestQuadsLayout(), &quads, &session);
    ASSERT_TRUE(bool(paint));
    setColor(addSpanStroke(paint, session, "across", 0.17, 0.83, 0.5), 1., 0., 0.);

    ImagePtr all = renderTile(paint);
    ASSERT_TRUE(bool(all));
    expectColor(texelAt(all, 0.25, 0.5), 1.f, 0.f, 0.f, 1.f, "the left quad, with no group");
    expectColor(texelAt(all, 0.75, 0.5), 1.f, 0.f, 0.f, 1.f, "the right quad, with no group");

    getKnob<KnobString>(paint, kGeoTexturePaintParamGroup)->setValue(std::string("left"));
    ImagePtr left = renderTile(paint);
    ASSERT_TRUE(bool(left));
    expectColor(texelAt(left, 0.25, 0.5), 1.f, 0.f, 0.f, 1.f, "the left quad, in the group");
    for (double s : { 0.55, 0.75, 0.8 }) {
        expectColor(texelAt(left, s, 0.5), 0.f, 0.f, 0.f, 0.f, "the right quad, outside the group");
    }
}

TEST_F(GeoTexturePaintTest, DisplaySourceBindsTheGroupOnTheGeometryInput)
{
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(getPaint(paint) != nullptr);
    getKnob<KnobString>(paint, kGeoTexturePaintParamGroup)->setValue(std::string("left"));

    SceneDisplaySource declared;
    ASSERT_TRUE(paint->getEffectInstance()->getSceneDisplaySource(1., ViewIdx(0), &declared));
    EXPECT_EQ(kGeoTexturePaintInputGeometry, declared.sceneInput);
    EXPECT_FALSE(bool(declared.camera));
    ASSERT_TRUE(declared.bindOutput.has_value());
    ASSERT_TRUE(declared.bindOutput->primitiveGroup.has_value());
    EXPECT_EQ(std::string("left"), *declared.bindOutput->primitiveGroup);
    bool diffuse = false;
    for (const OutputBinding::Texture& texture : declared.bindOutput->textures) {
        if (texture.surfaceInput == kTexturePaintPurposeDiffuseColor) {
            diffuse = true;
            EXPECT_EQ(std::string("rgba"), texture.imageLayer);
        }
    }
    EXPECT_TRUE(diffuse);

    // A blank group still binds through a primitive group, selecting every polygon.
    getKnob<KnobString>(paint, kGeoTexturePaintParamGroup)->setValue(std::string());
    ASSERT_TRUE(paint->getEffectInstance()->getSceneDisplaySource(1., ViewIdx(0), &declared));
    ASSERT_TRUE(declared.bindOutput.has_value());
    ASSERT_TRUE(declared.bindOutput->primitiveGroup.has_value());
    EXPECT_TRUE(declared.bindOutput->primitiveGroup->empty());
}

TEST_F(GeoTexturePaintTest, NonPolygonSelectionIsError)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    GeoTexturePaintTestQuadsLayout layout;
    layout.packed = true;
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(layout, &quads, &session);
    ASSERT_TRUE(bool(paint));
    setBakeOutputPath(paint, dir);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "red", 0.25, 0.5), 1., 0., 0.);

    EXPECT_FALSE(bool(renderTile(paint)));
    int type = -1;
    std::string message = persistentMessage(paint, &type);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_NE(std::string::npos, message.find("1 selected primitive is not a polygon (packed geometry)")) << message;

    std::vector<std::string> files;
    std::string error;
    EXPECT_FALSE(bool(getPaint(paint)->bakeOutput(1., ViewIdx(0), &files, &error)));
    EXPECT_NE(std::string::npos, error.find("not a polygon")) << error;
    EXPECT_TRUE(files.empty());

    // A selection of polygons only paints, whatever else the geometry holds.
    getKnob<KnobString>(paint, kGeoTexturePaintParamGroup)->setValue(std::string("left"));
    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    expectColor(texelAt(tile, 0.25, 0.5), 1.f, 0.f, 0.f, 1.f, "the left quad");
}

TEST_F(GeoTexturePaintTest, MissingUvIsErrorWithCount)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    GeoTexturePaintTestQuadsLayout layout;
    layout.uv = false;
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(layout, &quads, &session);
    ASSERT_TRUE(bool(paint));
    setBakeOutputPath(paint, dir);
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "red", 0.25, 0.5), 1., 0., 0.);

    EXPECT_FALSE(bool(renderTile(paint)));
    int type = -1;
    std::string message = persistentMessage(paint, &type);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_NE(std::string::npos, message.find("2 selected polygons have no uv attribute")) << message;

    getKnob<KnobString>(paint, kGeoTexturePaintParamGroup)->setValue(std::string("right"));
    EXPECT_FALSE(bool(renderTile(paint)));
    message = persistentMessage(paint, &type);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_NE(std::string::npos, message.find("1 selected polygon has no uv attribute")) << message;

    std::vector<std::string> files;
    std::string error;
    EXPECT_FALSE(bool(getPaint(paint)->bakeOutput(1., ViewIdx(0), &files, &error)));
    EXPECT_NE(std::string::npos, error.find("no uv attribute")) << error;
    EXPECT_TRUE(files.empty());
}

TEST_F(GeoTexturePaintTest, OverlapWarns)
{
    GeoTexturePaintTestQuadsLayout layout;
    layout.overlap = true;
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(layout, &quads, &session);
    ASSERT_TRUE(bool(paint));

    ASSERT_TRUE(bool(renderTile(paint)));
    int type = -1;
    const std::string message = persistentMessage(paint, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_NE(std::string::npos, message.find("/geo/left")) << message;
    EXPECT_NE(std::string::npos, message.find("/geo/right")) << message;

    // A group of one partition overlaps nothing.
    getKnob<KnobString>(paint, kGeoTexturePaintParamGroup)->setValue(std::string("left"));
    ASSERT_TRUE(bool(renderTile(paint)));
    EXPECT_EQ(std::string(), persistentMessage(paint, &type));
}

TEST_F(GeoTexturePaintTest, ErrorClearsWhenFixed)
{
    GeoTexturePaintTestQuadsLayout layout;
    layout.uv = false;
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(layout, &quads, &session);
    ASSERT_TRUE(bool(paint));
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "red", 0.25, 0.5), 1., 0., 0.);

    EXPECT_FALSE(bool(renderTile(paint)));
    int type = -1;
    EXPECT_FALSE(persistentMessage(paint, &type).empty());
    EXPECT_EQ((int)eMessageTypeError, type);

    layout.uv = true;
    getQuads(quads)->setLayout(layout);
    ImagePtr tile = renderTile(paint);
    ASSERT_TRUE(bool(tile));
    EXPECT_EQ(std::string(), persistentMessage(paint, &type));
    expectColor(texelAt(tile, 0.25, 0.5), 1.f, 0.f, 0.f, 1.f, "the stroke once the uv is there");
}

TEST_F(GeoTexturePaintTest, PaintIdleWaitsForTheDirectPaint)
{
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(GeoTexturePaintTestQuadsLayout(), &quads, &session);
    ASSERT_TRUE(bool(paint));
    TexturePaintBase* effect = getPaint(paint);
    const KnobBoolPtr idle = getKnob<KnobBool>(paint, kTexturePaintParamPaintIdle);
    ASSERT_TRUE(bool(idle));
    TexturePaintBase::setSessionPaintModel(session, TexturePaintBase::ePaintModelDirect);
    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    EXPECT_TRUE(pumpUntil([&]() { return idle->getValue(); }, 30000));

    std::atomic<int> entered(0);
    std::atomic<bool> released(false);
    // Bounded, so that a failed test never leaves the baker held.
    effect->setDirectPaintHookForTesting([&entered, &released](std::string*) -> bool {
        ++entered;
        const Clock::time_point deadline = Clock::now() + std::chrono::seconds(30);
        while (!released.load() && (Clock::now() < deadline)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        return true;
    });
    setColor(addBrushStroke(paint, session, eRotoStrokeTypeSolid, "red", 0.25, 0.5), 1., 0., 0.);
    paint->getRotoContext()->evaluateChange();
    EXPECT_FALSE(idle->getValue());
    EXPECT_TRUE(pumpUntil([&]() { return entered.load() > 0; }, 30000));
    EXPECT_FALSE(effect->isPaintIdle());
    EXPECT_FALSE(idle->getValue());

    released = true;
    EXPECT_TRUE(pumpUntil([&]() { return idle->getValue(); }, 30000));
    EXPECT_TRUE(effect->isPaintIdle());
    EXPECT_FALSE(effect->isBaking());
    EXPECT_TRUE(effect->isDirectSessionPublished(session, time, ViewIdx(0)));
    // The hook refers to this frame's locals.
    effect->setDirectPaintHookForTesting(nullptr);
    EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking(); }, 30000));
}

// ---------------------------------------------------------------------------------------------
// Parity with GeoToUSD into USDTexturePaint

/**
 * A cube with uv from GeoUVFlatten, laid out over UDIM tiles by GeoUVLayout, feeding both a
 * GeoTexturePaint and GeoToUSD into a USDTexturePaint, each with a session through viewCamera()
 * and Output Mode Paint Only: the bases differ by design. Each 2 by 2 face is an island packed at
 * Fixed Scale 0.2, so 0.4 uv wide: four fit in tile 1001 and the other two go to 1002, every
 * island packed and the tiles compared few.
 **/
class GeoTexturePaintParity
    : public GeoTexturePaintTest {
protected:
    NodePtr _geo;
    NodePtr _usd;
    RotoLayerPtr _geoSession;
    RotoLayerPtr _usdSession;

    bool createPair()
    {
        NodePtr primitive = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        NodePtr flatten = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOUVFLATTEN));
        NodePtr uvLayout = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOUVLAYOUT));
        NodePtr toUsd = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTOUSD));
        _usd = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
        _geo = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
        if (!primitive || !flatten || !uvLayout || !toUsd || !getPaint(_usd) || !getPaint(_geo)) {
            ADD_FAILURE() << "a node of the parity graph is not registered";

            return false;
        }
        getKnob<KnobChoice>(primitive, kGeoPrimitiveParamType)->setValueFromID("cube", 0);
        KnobDoublePtr cubeSize = getKnob<KnobDouble>(primitive, kGeoPrimitiveParamCubeSize);
        for (int d = 0; d < 3; ++d) {
            cubeSize->setValue(2., ViewSpec::all(), d);
        }
        getKnob<KnobBool>(flatten, kGeoUVFlattenParamPreserveSeams)->setValue(true);
        getKnob<KnobChoice>(uvLayout, kGeoUVLayoutParamPackInto)->setValueFromID("udim", 0);
        getKnob<KnobBool>(uvLayout, kGeoUVLayoutParamScaleIslandsToMatchSurfaceArea)->setValue(true);
        getKnob<KnobChoice>(uvLayout, kGeoUVLayoutParamScale)->setValueFromID("fixed", 0);
        getKnob<KnobDouble>(uvLayout, kGeoUVLayoutParamFixedScale)->setValue(0.2);
        connectNodes(primitive, flatten, 0, true);
        connectNodes(flatten, uvLayout, 0, true);
        connectNodes(uvLayout, toUsd, kGeoToUSDInputGeometry, true);
        connectNodes(toUsd, _usd, 0, true);
        connectNodes(uvLayout, _geo, kGeoTexturePaintInputGeometry, true);
        for (const NodePtr& paint : { _geo, _usd }) {
            useSmallTiles(paint);
            getKnob<KnobChoice>(paint, kTexturePaintParamOutputMode)->setValueFromID("paintOnly", 0);
        }
        _geoSession = getPaint(_geo)->addSession(viewCamera());
        _usdSession = getPaint(_usd)->addSession(viewCamera());
        if (!_geoSession || !_usdSession) {
            ADD_FAILURE() << "no session";

            return false;
        }

        return true;
    }

    // The same strokes on both sessions, over the cube's front face; the reveal only when asked.
    void paintBoth(bool reveal)
    {
        const std::pair<NodePtr, RotoLayerPtr> pairs[2] = { { _geo, _geoSession }, { _usd, _usdSession } };
        for (const std::pair<NodePtr, RotoLayerPtr>& entry : pairs) {
            setColor(addSpanStroke(entry.first, entry.second, "across", 0.3, 0.7, 0.5), 1., 0., 0.);
            setColor(addBrushStroke(entry.first, entry.second, eRotoStrokeTypeSolid, "dab", 0.5, 0.6), 0., 0., 1.);
            if (reveal) {
                RotoStrokeItemPtr stroke = addBrushStroke(entry.first, entry.second, eRotoStrokeTypeReveal, "reveal", 0.45, 0.4);
                stroke->getBrushSourceTypeKnob()->setValue(2);
                entry.first->getRotoContext()->refreshRotoPaintTree();
            }
        }
    }

    // Every UDIM tile the layout fills at time, rendered by both and compared texel for texel.
    void expectSameTiles(double time)
    {
        std::set<int> tiles;
        std::set<int> usdTiles;
        std::string error;
        ASSERT_TRUE(getPaint(_geo)->getCoveredTiles(time, ViewIdx(0), &tiles, &error)) << error;
        ASSERT_TRUE(getPaint(_usd)->getCoveredTiles(time, ViewIdx(0), &usdTiles, &error)) << error;
        EXPECT_TRUE(tiles == usdTiles) << "both cover the same tiles";
        ASSERT_FALSE(tiles.empty());
        EXPECT_LE(tiles.size(), 2u) << "the layout packs every island into tiles 1001 and 1002";
        std::size_t painted = 0;
        for (int tile : tiles) {
            SCOPED_TRACE(tile);
            getKnob<KnobInt>(_geo, kTexturePaintParamOutputTile)->setValue(tile);
            getKnob<KnobInt>(_usd, kTexturePaintParamOutputTile)->setValue(tile);
            const ImagePtr geoTile = renderTileAt(_geo, time);
            const ImagePtr usdTile = renderTileAt(_usd, time);
            ASSERT_EQ(bool(geoTile), bool(usdTile));
            if (!geoTile) {
                continue;
            }
            const std::vector<float> geoTexels = tileTexels(geoTile);
            EXPECT_EQ(0u, countDifferences(geoTexels, tileTexels(usdTile), 0.f));
            painted += countPainted(geoTexels);
        }
        EXPECT_GT(painted, 0u) << "the strokes land on some tile";
    }
};

TEST_F(GeoTexturePaintParity, Buffer)
{
    ASSERT_TRUE(createPair());
    paintBoth(false);
    expectSameTiles(1.);
}

TEST_F(GeoTexturePaintParity, Direct)
{
    ASSERT_TRUE(createPair());
    TexturePaintBase::setSessionPaintModel(_geoSession, TexturePaintBase::ePaintModelDirect);
    TexturePaintBase::setSessionPaintModel(_usdSession, TexturePaintBase::ePaintModelDirect);
    paintBoth(false);
    expectSameTiles(1.);
}

TEST_F(GeoTexturePaintParity, PaintThroughViewport)
{
    ASSERT_TRUE(createPair());
    NodePtr checker = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD));
    ASSERT_TRUE(bool(checker));
    getKnob<KnobChoice>(_geo, "bg2Projection")->setValueFromID("viewport", 0);
    getKnob<KnobChoice>(_usd, "bg2Projection")->setValueFromID("viewport", 0);
    connectNodes(checker, _geo, GeoTexturePaint::kFirstPaintThroughInput, true);
    connectNodes(checker, _usd, 1, true);
    paintBoth(true);
    expectSameTiles(1.);
}

TEST_F(GeoTexturePaintParity, BakeOutputAndUndo)
{
    QTemporaryDir geoDir;
    QTemporaryDir usdDir;
    ASSERT_TRUE(geoDir.isValid() && usdDir.isValid());
    ASSERT_TRUE(createPair());
    setBakeOutputPath(_geo, geoDir);
    setBakeOutputPath(_usd, usdDir);
    paintBoth(false);
    expectSameTiles(1.);

    std::vector<std::string> geoFiles;
    std::vector<std::string> usdFiles;
    std::string error;
    UndoCommandPtr geoBake = getPaint(_geo)->bakeOutput(1., ViewIdx(0), &geoFiles, &error);
    ASSERT_TRUE(bool(geoBake)) << error;
    UndoCommandPtr usdBake = getPaint(_usd)->bakeOutput(1., ViewIdx(0), &usdFiles, &error);
    ASSERT_TRUE(bool(usdBake)) << error;

    std::map<std::string, std::string> usdByName;
    for (const std::string& file : usdFiles) {
        usdByName[QFileInfo(QString::fromStdString(file)).fileName().toStdString()] = file;
    }
    ASSERT_EQ(geoFiles.size(), usdFiles.size());
    ASSERT_FALSE(geoFiles.empty());
    const auto readTexels = [&error](const std::string& file, std::vector<float>* texels) -> bool {
        bool resampled = false;

        return MaterialBake::readBaseTile(file, kSmallTile, texels, &resampled, &error);
    };
    // Paint Only bakes the paint alone to out.paint.<UDIM> and the paint over the node's base to
    // out.<UDIM>. The paint files match; the bases differ by design (none here, as the cube has no
    // Cd, against the stage's neutral grey), so the composites match only where the paint is opaque.
    std::size_t paintFiles = 0;
    std::size_t opaque = 0;
    for (const std::string& file : geoFiles) {
        const QFileInfo info(QString::fromStdString(file));
        const std::string name = info.fileName().toStdString();
        SCOPED_TRACE(name);
        const std::map<std::string, std::string>::const_iterator found = usdByName.find(name);
        ASSERT_NE(usdByName.end(), found);
        std::vector<float> geoTexels;
        std::vector<float> usdTexels;
        ASSERT_TRUE(readTexels(file, &geoTexels)) << error;
        ASSERT_TRUE(readTexels(found->second, &usdTexels)) << error;
        if (name.find(".paint.") != std::string::npos) {
            ++paintFiles;
            EXPECT_EQ(0u, countDifferences(geoTexels, usdTexels, 0.f));
            continue;
        }
        QString paintName = info.fileName();
        paintName.replace(QString::fromUtf8("out."), QString::fromUtf8("out.paint."));
        const std::map<std::string, std::string>::const_iterator usdPaintFile = usdByName.find(paintName.toStdString());
        ASSERT_NE(usdByName.end(), usdPaintFile);
        std::vector<float> geoPaint;
        std::vector<float> usdPaint;
        ASSERT_TRUE(readTexels((info.absolutePath() + QLatin1Char('/') + paintName).toStdString(), &geoPaint)) << error;
        ASSERT_TRUE(readTexels(usdPaintFile->second, &usdPaint)) << error;
        EXPECT_EQ(0u, countDifferences(geoTexels, geoPaint, 0.f)) << "over an empty base";
        ASSERT_EQ(usdTexels.size(), usdPaint.size());
        ASSERT_EQ(geoTexels.size(), usdTexels.size());
        std::size_t differ = 0;
        for (std::size_t i = 0; i < usdPaint.size(); i += 4) {
            if (usdPaint[i + 3] < 1.f) {
                continue;
            }
            ++opaque;
            for (std::size_t c = 0; c < 4; ++c) {
                if ((usdTexels[i + c] != usdPaint[i + c]) || (geoTexels[i + c] != usdTexels[i + c])) {
                    ++differ;
                }
            }
        }
        EXPECT_EQ(0u, differ) << "under opaque paint";
    }
    EXPECT_EQ(geoFiles.size(), 2 * paintFiles);
    EXPECT_GT(opaque, 0u) << "some paint is opaque";
    expectSameTiles(1.);

    undoBakeOutput(_geo, geoBake, true);
    undoBakeOutput(_usd, usdBake, true);
    EXPECT_FALSE(TexturePaintBase::isSessionFrozen(_geoSession));
    EXPECT_FALSE(TexturePaintBase::isSessionFrozen(_usdSession));
    appPTR->clearAllCaches();
    expectSameTiles(1.);
}

TEST_F(GeoTexturePaintParity, AnimatedMode)
{
    ASSERT_TRUE(createPair());
    setProjectFrameRange(_geo, 1, 9);
    getKnob<KnobChoice>(_geo, kTexturePaintParamTextureMode)->setValueFromID("animated", 0);
    getKnob<KnobChoice>(_usd, kTexturePaintParamTextureMode)->setValueFromID("animated", 0);
    paintBoth(false);
    limitLifetime(addBrushStroke(_geo, _geoSession, eRotoStrokeTypeSolid, "short", 0.4, 0.45), 5, 7);
    limitLifetime(addBrushStroke(_usd, _usdSession, eRotoStrokeTypeSolid, "short", 0.4, 0.45), 5, 7);

    for (double frame : { 1., 6., 9. }) {
        SCOPED_TRACE(frame);
        expectSameTiles(frame);
    }
}

TEST_F(GeoTexturePaintTest, BufferStrokeLaysOverTheBaseByItsCoverage)
{
    GeoTexturePaintTestQuadsLayout layout;
    layout.cd = true;
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(layout, &quads, &session);
    ASSERT_TRUE(bool(paint));
    const std::vector<float> before = tileTexels(renderTile(paint));

    // Green over Cd, which has none: the texel's green is the coverage it got.
    RotoStrokeItemPtr solid = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "green", 1. / 3., 0.5);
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
        // Texels off the quads hold seam gutter, which copies its neighbours.
        if (b[3] != 1.f) {
            continue;
        }
        if ((coverage > 0.05f) && (coverage < 0.95f)) {
            ++soft;
        }
        // The tiles are half floats.
        if ((std::abs(a[0] - b[0] * (1.f - coverage)) > 3e-3f) || (std::abs(a[2] - b[2] * (1.f - coverage)) > 3e-3f) || (std::abs(a[3] - 1.f) > 1e-3f)) {
            ++offOver;
        }
    }
    EXPECT_GT(outside, 0u);
    EXPECT_GT(soft, 0u) << "a soft brush leaves partial coverage";
    EXPECT_EQ(0u, changedOutside) << "texels the stroke does not cover keep their values";
    EXPECT_EQ(0u, offOver) << "covered texels are the paint over the base, not its view resampled";
}

namespace {
// Stores source as a viewer's prepare() would, and counts its texels of partial alpha, and of
// those the ones whose colour exceeds the alpha, which a premultiplied colour never does.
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

TEST_F(GeoTexturePaintTest, OverBaseWithNoBaseIsServedPremultiplied)
{
    NodePtr quads;
    RotoLayerPtr session;
    NodePtr paint = createPaintedQuads(GeoTexturePaintTestQuadsLayout(), &quads, &session);
    ASSERT_TRUE(bool(paint));
    getKnob<KnobChoice>(paint, kTexturePaintParamOutputMode)->setValueFromID("overBase", 0);
    ASSERT_EQ(TexturePaintBase::eOutputModeOverBase, getPaint(paint)->getOutputMode());
    RotoStrokeItemPtr green = addBrushStroke(paint, session, eRotoStrokeTypeSolid, "green", 1. / 3., 0.5);
    setColor(green, 0., 1., 0.);
    green->getBrushHardnessKnob()->setValue(0.);
    const KnobBoolPtr idle = getKnob<KnobBool>(paint, kTexturePaintParamPaintIdle);
    ASSERT_TRUE(bool(idle));
    EXPECT_TRUE(pumpUntil([&]() { return idle->getValue(); }, 30000));

    const double time = paint->getRotoContext()->getTimelineCurrentTime();
    LiveTextureSource source;
    std::string error;
    ASSERT_TRUE(SceneNodeAuthoring::getOwnLiveTextureSource(*paint->getEffectInstance(), *paint->getEffectInstance(), "rgba", &source, &error));
    ASSERT_TRUE(SceneNodeAuthoring::isPremultipliedPaintSource(source));
    source.premultiplied = SceneNodeAuthoring::isPremultipliedPaintSource(source);

    std::size_t soft = 0;
    std::size_t exceeding = 0;
    countStoredTexels(source, time, &soft, &exceeding);
    EXPECT_GT(soft, 0u) << "a soft brush leaves partial coverage";
    EXPECT_EQ(0u, exceeding) << "with no base the colour is the paint scaled by its coverage";
}
