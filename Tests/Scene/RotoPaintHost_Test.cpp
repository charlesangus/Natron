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

#include <exception>
#include <list>
#include <sstream>
#include <string>
#include <typeinfo>
#include <utility>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QPointF>
#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDTexturePaint.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPaint.h"
#include "Engine/RotoPaintInteract.h"
#include "Engine/RotoStrokeItem.h"

NATRON_NAMESPACE_USING

namespace {

// The script names of the brush knobs RotoPaint has always had, which USDTexturePaint now has too.
const char* const kBrushKnobNames[] = {
    "multiStroke",
    "strokeColor",
    "blendingMode",
    "strokeOpacity",
    "pressureAffectsOpacity",
    "strokeSize",
    "pressureAffectsSize",
    "strokeHardness",
    "pressureAffectsHardness",
    "strokeBuildUp",
    "autoConnectViewer",
    "effectStrength",
    "strokeTimeOffset",
    "strokeTimeOffsetMode",
    "strokeSource",
    "resetCloneOffset",
    "PaintBrushToolButton",
    "PaintSolidTool",
    "PencilTool",
    "EraserTool",
    "CloneToolButton",
    "CloneTool",
    "RevealTool",
    "EffectToolButton",
    "BlurTool",
    "SharpenTool",
    "SmearTool",
    "MergeToolButton",
    "DodgeTool",
    "BurnTool",
};

void
pickPaintTool(const RotoPaintInteractPtr& interact,
              const KnobButtonPtr& tool,
              const KnobGroupPtr& role)
{
    interact->setCurrentTool(tool);
    interact->onRoleChangedInternal(role);
    interact->onToolChangedInternal(tool);
}

// Lets the previous stroke's neat render land, so that the next stroke reaches the engine at once.
void
landNeatRender()
{
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
    }
}

/**
 * Paints a solid brush stroke and an eraser stroke through the builder into layer, or into the
 * host's base layer when layer is null, and checks they carry the toolbar's settings.
 **/
void
paintThroughBuilder(const RotoPaintInteractPtr& interact,
                    const RotoContextPtr& context,
                    const RotoLayerPtr& layer)
{
    const KnobButtonPtr brush = interact->brushAction.lock();
    const KnobButtonPtr eraser = interact->eraserAction.lock();
    const KnobGroupPtr paintRole = interact->paintBrushToolGroup.lock();
    const KnobDoublePtr size = interact->sizeSpinbox.lock();
    const KnobButtonPtr pressureSize = interact->pressureSizeButton.lock();
    ASSERT_TRUE(brush && eraser && paintRole && size && pressureSize);

    const double time = context->getTimelineCurrentTime();
    const RotoLayerPtr expectedLayer = layer ? layer : context->getOrCreateBaseLayer();

    pickPaintTool(interact, brush, paintRole);
    size->setValue(37.);
    pressureSize->setValue(true);

    EXPECT_FALSE(interact->continuePaintStroke(QPointF(0., 0.), 1., 0.)) << "no stroke is open yet";
    ASSERT_TRUE(interact->beginPaintStroke(layer, QPointF(100., 100.), 0.5, time, 1.));
    EXPECT_TRUE(interact->continuePaintStroke(QPointF(120., 100.), 0.75, 2.));
    const RotoStrokeItemPtr solid = interact->finishPaintStroke();
    ASSERT_TRUE(bool(solid));
    EXPECT_FALSE(bool(interact->finishPaintStroke())) << "the stroke is already finished";

    EXPECT_EQ(expectedLayer, solid->getParentLayer());
    EXPECT_EQ(eRotoStrokeTypeSolid, solid->getBrushType());
    EXPECT_DOUBLE_EQ(37., solid->getBrushSizeKnob()->getValue());
    EXPECT_TRUE(solid->getPressureSizeKnob()->getValue());

    std::list<std::list<std::pair<Point, double>>> strokes;
    solid->evaluateStroke(0, time, &strokes);
    ASSERT_FALSE(strokes.empty());
    ASSERT_FALSE(strokes.front().empty());
    EXPECT_NEAR(100., strokes.front().front().first.x, 1e-3) << "points are taken as given";
    EXPECT_NEAR(100., strokes.front().front().first.y, 1e-3);
    for (const std::pair<Point, double>& point : strokes.front()) {
        EXPECT_GE(point.second, 0.5 - 1e-3);
        EXPECT_LE(point.second, 0.75 + 1e-3);
    }

    landNeatRender();

    pickPaintTool(interact, eraser, paintRole);
    ASSERT_TRUE(interact->beginPaintStroke(layer, QPointF(110., 90.), 1., time, 3.));
    EXPECT_TRUE(interact->continuePaintStroke(QPointF(110., 130.), 1., 4.));
    const RotoStrokeItemPtr erased = interact->finishPaintStroke();
    ASSERT_TRUE(bool(erased));
    EXPECT_NE(solid, erased);
    EXPECT_EQ(expectedLayer, erased->getParentLayer());
    EXPECT_EQ(eRotoStrokeTypeEraser, erased->getBrushType());

    landNeatRender();

    int found = 0;
    for (const RotoItemPtr& item : expectedLayer->getItems_mt_safe()) {
        if ((item == solid) || (item == erased)) {
            ++found;
        }
    }
    EXPECT_EQ(2, found);
} // paintThroughBuilder

// The arguments RotoDrawableItem::createNodes() creates a stroke's effect node with.
CreateNodeArgs
smearNodeArgs()
{
    CreateNodeArgs args(PLUGINID_NATRON_ROTOSMEAR, NodeCollectionPtr());
    args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
    args.setProperty<bool>(kCreateNodeArgsPropTrustPluginID, true);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

    return args;
}

/**
 * Where creating a RotoSmear node stops, for a remote run: whether the plug-in is found and
 * creatable, then what loading a node of it throws, done as AppInstance::createNodeInternal()
 * does, which reports an exception with an empty message as a silent failure.
 **/
std::string
diagnoseSmearNodeCreation(const AppInstancePtr& app)
{
    std::ostringstream out;
    Plugin* plugin = 0;
    try {
        plugin = appPTR->getPluginBinary(QString::fromUtf8(PLUGINID_NATRON_ROTOSMEAR), -1, -1, false);
    } catch (const std::exception& e) {
        out << "status: plug-in not found (" << e.what() << ")";

        return out.str();
    }
    out << "plug-in found, major " << plugin->getMajorVersion()
        << ", user creatable " << plugin->getIsUserCreatable()
        << ", internal only " << plugin->getIsForInternalUseOnly()
        << ", activated " << plugin->isActivated()
        << ", deprecated " << plugin->getIsDeprecated()
        << ", built-in " << (plugin->getLibraryBinary() != 0) << "; ";

    CreateNodeArgs args = smearNodeArgs();
    const NodeCollectionPtr group = app->getProject();
    const NodePtr node = std::make_shared<Node>(app, group, plugin);
    group->addNode(node);
    try {
        node->load(args);
        out << "loading a node of it succeeds here";
        node->destroyNode(true, false);
    } catch (const std::exception& e) {
        group->removeNode(node.get());
        out << "status: failed, Node::load() threw " << typeid(e).name() << " \"" << e.what() << "\"";
    } catch (...) {
        group->removeNode(node.get());
        out << "status: failed, Node::load() threw a non-standard exception";
    }

    return out.str();
}

/**
 * Builds a Smear stroke on the host's curve context and creates its nodes, as picking the Smear
 * tool does, and checks they include the RotoSmear effect node.
 **/
void
expectSmearStrokeCreatesItsNodes(const AppInstancePtr& app,
                                 const NodePtr& host)
{
    const RotoContextPtr context = host->getRotoContext();
    ASSERT_TRUE(bool(context));
    const RotoStrokeItemPtr stroke = std::make_shared<RotoStrokeItem>(eRotoStrokeTypeSmear, context, context->generateUniqueName(kRotoPaintSmearBaseName), RotoLayerPtr());

    std::string thrown;
    try {
        stroke->createNodes(false);
    } catch (const std::exception& e) {
        thrown = std::string(typeid(e).name()) + " \"" + e.what() + "\"";
    }
    if (!thrown.empty() || !stroke->getEffectNode()) {
        ADD_FAILURE() << host->getPluginID() << ": a Smear stroke's createNodes() "
                      << (thrown.empty() ? std::string("left no effect node") : "threw " + thrown)
                      << "; " << diagnoseSmearNodeCreation(app);

        return;
    }
    EXPECT_EQ(std::string(PLUGINID_NATRON_ROTOSMEAR), stroke->getEffectNode()->getPluginID());
    EXPECT_TRUE(bool(stroke->getMergeNode()));
    EXPECT_EQ(stroke, stroke->getEffectNode()->getAttachedRotoItem());
}

/**
 * Picks the Smear tool and paints a stroke through the builder, which must leave a Smear stroke
 * with its effect node in the target layer.
 **/
void
paintSmearThroughBuilder(const RotoPaintInteractPtr& interact,
                         const RotoContextPtr& context,
                         const RotoLayerPtr& layer)
{
    const KnobButtonPtr smear = interact->smearAction.lock();
    const KnobGroupPtr effectRole = interact->effectBrushToolGroup.lock();
    ASSERT_TRUE(smear && effectRole);

    const double time = context->getTimelineCurrentTime();
    pickPaintTool(interact, smear, effectRole);
    ASSERT_TRUE(interact->beginPaintStroke(layer, QPointF(100., 100.), 1., time, 1.));
    EXPECT_TRUE(interact->continuePaintStroke(QPointF(140., 100.), 1., 2.));
    const RotoStrokeItemPtr smeared = interact->finishPaintStroke();
    ASSERT_TRUE(bool(smeared)) << "no Smear stroke was painted";
    EXPECT_EQ(eRotoStrokeTypeSmear, smeared->getBrushType());
    EXPECT_TRUE(bool(smeared->getEffectNode()));
    EXPECT_EQ(layer ? layer : context->getOrCreateBaseLayer(), smeared->getParentLayer());

    landNeatRender();
}

} // anonymous namespace

class RotoPaintHostTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }
};

TEST_F(RotoPaintHostTest, USDTexturePaintPaintsSessionStrokesWithTheSharedBrushKnobs)
{
    getApp()->getProject()->reset(false, true);

    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(node));
    USDTexturePaint* effect = dynamic_cast<USDTexturePaint*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    for (const char* name : kBrushKnobNames) {
        EXPECT_TRUE(bool(node->getKnobByName(name))) << name;
    }

    const RotoPaintInteractPtr interact = effect->getPaintInteract();
    ASSERT_TRUE(bool(interact));
    const RotoContextPtr context = node->getRotoContext();
    ASSERT_TRUE(bool(context));
    const RotoLayerPtr session = effect->addSession(SceneRaster::ExplicitCamera());
    ASSERT_TRUE(bool(session));

    paintThroughBuilder(interact, context, session);

    getApp()->getProject()->reset(false, true);
}

TEST_F(RotoPaintHostTest, RotoPaintPaintsBuilderStrokesIntoTheBaseLayer)
{
    getApp()->getProject()->reset(false, true);

    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTOPAINT));
    ASSERT_TRUE(bool(node));
    RotoPaint* effect = dynamic_cast<RotoPaint*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    for (const char* name : kBrushKnobNames) {
        EXPECT_TRUE(bool(node->getKnobByName(name))) << name;
    }

    const RotoContextPtr context = node->getRotoContext();
    ASSERT_TRUE(bool(context));

    paintThroughBuilder(effect->getInteract(), context, RotoLayerPtr());

    getApp()->getProject()->reset(false, true);
}

TEST_F(RotoPaintHostTest, RotoSmearNodeWithoutAStrokeIsItsSource)
{
    getApp()->getProject()->reset(false, true);

    CreateNodeArgs args = smearNodeArgs();
    const NodePtr node = getApp()->createNode(args);
    if (!node) {
        ADD_FAILURE() << "creating a RotoSmear node failed; " << diagnoseSmearNodeCreation(getApp());

        return;
    }
    double inputTime = 0.;
    ViewIdx inputView(0);
    int inputNb = -1;
    bool identity = false;
    EXPECT_NO_THROW(identity = node->getEffectInstance()->isIdentity_public(false, 0, 0., RenderScale::identity, RectI(0, 0, 64, 64), ViewIdx(0), &inputTime, &inputView, &inputNb));
    EXPECT_TRUE(identity);
    EXPECT_EQ(0, inputNb);
    node->destroyNode(true, false);

    getApp()->getProject()->reset(false, true);
}

TEST_F(RotoPaintHostTest, RotoPaintSmearStrokesCreateTheirNodes)
{
    getApp()->getProject()->reset(false, true);

    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTOPAINT));
    ASSERT_TRUE(bool(node));
    RotoPaint* effect = dynamic_cast<RotoPaint*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    expectSmearStrokeCreatesItsNodes(getApp(), node);
    paintSmearThroughBuilder(effect->getInteract(), node->getRotoContext(), RotoLayerPtr());

    getApp()->getProject()->reset(false, true);
}

TEST_F(RotoPaintHostTest, USDTexturePaintSmearStrokesCreateTheirNodes)
{
    getApp()->getProject()->reset(false, true);

    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(node));
    USDTexturePaint* effect = dynamic_cast<USDTexturePaint*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    expectSmearStrokeCreatesItsNodes(getApp(), node);

    const RotoLayerPtr session = effect->addSession(SceneRaster::ExplicitCamera());
    ASSERT_TRUE(bool(session));
    paintSmearThroughBuilder(effect->getPaintInteract(), node->getRotoContext(), session);

    getApp()->getProject()->reset(false, true);
}

TEST_F(RotoPaintHostTest, BeginPaintStrokeScalesTheEffectWithTheSize)
{
    getApp()->getProject()->reset(false, true);

    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(node));
    USDTexturePaint* effect = dynamic_cast<USDTexturePaint*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    const RotoPaintInteractPtr interact = effect->getPaintInteract();
    ASSERT_TRUE(bool(interact));
    const RotoLayerPtr session = effect->addSession(SceneRaster::ExplicitCamera());
    ASSERT_TRUE(bool(session));

    const KnobButtonPtr blur = interact->blurAction.lock();
    const KnobGroupPtr effectRole = interact->effectBrushToolGroup.lock();
    const KnobDoublePtr size = interact->sizeSpinbox.lock();
    const KnobDoublePtr strength = interact->effectSpinBox.lock();
    ASSERT_TRUE(blur && effectRole && size && strength);
    pickPaintTool(interact, blur, effectRole);
    size->setValue(25.);
    strength->setValue(15.);

    const double time = node->getRotoContext()->getTimelineCurrentTime();
    ASSERT_TRUE(interact->beginPaintStroke(session, QPointF(100., 100.), 1., time, 1., 8.));
    EXPECT_TRUE(interact->continuePaintStroke(QPointF(140., 100.), 1., 2.));
    const RotoStrokeItemPtr blurred = interact->finishPaintStroke();
    ASSERT_TRUE(bool(blurred)) << "no Blur stroke was painted";
    EXPECT_EQ(eRotoStrokeTypeBlur, blurred->getBrushType());
    EXPECT_DOUBLE_EQ(200., blurred->getBrushSizeKnob()->getValue());
    EXPECT_DOUBLE_EQ(120., blurred->getBrushEffectKnob()->getValue()) << "the effect keeps its size relative to the brush";

    landNeatRender();
    getApp()->getProject()->reset(false, true);
}

TEST_F(RotoPaintHostTest, PickingTheSharpenActionSelectsTheSharpenTool)
{
    getApp()->getProject()->reset(false, true);

    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(bool(node));
    USDTexturePaint* effect = dynamic_cast<USDTexturePaint*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    const RotoPaintInteractPtr interact = effect->getPaintInteract();
    ASSERT_TRUE(bool(interact));
    const RotoLayerPtr session = effect->addSession(SceneRaster::ExplicitCamera());
    ASSERT_TRUE(bool(session));

    const KnobButtonPtr sharpen = interact->sharpenAction.lock();
    const KnobGroupPtr effectRole = interact->effectBrushToolGroup.lock();
    ASSERT_TRUE(sharpen && effectRole);
    pickPaintTool(interact, sharpen, effectRole);
    EXPECT_EQ(eRotoToolSharpen, interact->selectedTool);
    EXPECT_EQ(eRotoRoleEffectBrush, interact->selectedRole);

    const double time = node->getRotoContext()->getTimelineCurrentTime();
    ASSERT_TRUE(interact->beginPaintStroke(session, QPointF(100., 100.), 1., time, 1.));
    EXPECT_TRUE(interact->continuePaintStroke(QPointF(140., 100.), 1., 2.));
    const RotoStrokeItemPtr sharpened = interact->finishPaintStroke();
    ASSERT_TRUE(bool(sharpened)) << "no Sharpen stroke was painted";
    EXPECT_EQ(eRotoStrokeTypeSharpen, sharpened->getBrushType());

    landNeatRender();
    getApp()->getProject()->reset(false, true);
}
