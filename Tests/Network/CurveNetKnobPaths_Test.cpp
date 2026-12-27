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

#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Bezier.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetFetch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::BezierPtr;
using NATRON_NAMESPACE::CurveNetKnobPath;
using NATRON_NAMESPACE::KnobI;
using NATRON_NAMESPACE::KnobIPtr;
using NATRON_NAMESPACE::KnobIWPtr;
using NATRON_NAMESPACE::NodeCollection;
using NATRON_NAMESPACE::NodeCollectionPtr;
using NATRON_NAMESPACE::NodePtr;
using NATRON_NAMESPACE::RotoCurveContextPtr;
using NATRON_NAMESPACE::RotoLayerPtr;
using NATRON_NAMESPACE::TrackMarkerPtr;

namespace Paths = NATRON_NAMESPACE::CurveNetKnobPaths;

typedef std::vector<std::string> Names;

class CurveNetKnobPaths
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        reader = create(PLUGINID_CURVE_FETCH, getApp()->getProject(), "Reader");
        move = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Move");
        ASSERT_TRUE(bool(reader));
        ASSERT_TRUE(bool(move));
    }

    virtual void TearDown() OVERRIDE
    {
        reader.reset();
        move.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection,
                   const std::string& name)
    {
        NATRON_NAMESPACE::CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        if (pluginId == PLUGINID_NATRON_GROUP) {
            args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        }
        const NodePtr node = getApp()->createNode(args);
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    static NodeCollectionPtr insideOf(const NodePtr& group)
    {
        return std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    }

    // The curve name of every dimension found, in order.
    static Names namesOf(const std::vector<CurveNetKnobPath>& paths)
    {
        Names names;
        for (const CurveNetKnobPath& path : paths) {
            for (const std::pair<KnobIWPtr, int>& found : path.found) {
                const KnobIPtr knob = found.first.lock();
                names.push_back(knob ? Paths::curveName(*knob, found.second) : std::string());
            }
        }

        return names;
    }

    std::vector<CurveNetKnobPath> resolve(const NodePtr& from,
                                          const std::string& text)
    {
        return Paths::resolve(from, text, std::set<const KnobI*>(), std::vector<CurveNetKnobPath>());
    }

    NodePtr reader;
    NodePtr move;
};

TEST_F(CurveNetKnobPaths, ParsesAndResolvesLikeFetch)
{
    const std::vector<CurveNetKnobPath> paths = resolve(reader, "  Move.translate\tMove.nothing Move.scale.y ");
    ASSERT_EQ(3u, paths.size());
    EXPECT_EQ(2u, paths[0].begin);
    EXPECT_EQ("Move.translate", paths[0].text);
    EXPECT_EQ("Move", paths[0].node);
    EXPECT_EQ("translate", paths[0].knob);
    EXPECT_EQ("", paths[0].dimension);
    EXPECT_TRUE(paths[0].error.empty());
    EXPECT_TRUE(paths[0].foundNode.lock() == move);

    EXPECT_TRUE(paths[1].found.empty());
    EXPECT_EQ("There is no parameter \"Move.nothing\"", paths[1].error);
    EXPECT_EQ("y", paths[2].dimension);
    EXPECT_EQ(Names({ "translate_x", "translate_y", "scale_y" }), namesOf(paths));

    const std::vector<CurveNetKnobPath> bad = resolve(reader, "Move app. .x");
    ASSERT_EQ(3u, bad.size());
    for (const CurveNetKnobPath& path : bad) {
        EXPECT_EQ("\"" + path.text + "\" is not the path of a parameter, such as Node.parameter or Node.parameter.x", path.error);
    }

    const std::vector<CurveNetKnobPath> project = resolve(reader, "app.Move.rotate");
    ASSERT_EQ(1u, project.size());
    EXPECT_TRUE(project[0].projectOnly);
    EXPECT_EQ(Names({ "rotate" }), namesOf(project));
    EXPECT_EQ("Move.translate.y", Paths::dimensionPath(*move->getKnobByName(kTransformNodeParamTranslate), 1));
}

TEST_F(CurveNetKnobPaths, WildcardsInParameterOnly)
{
    EXPECT_EQ(Names({ "skewX", "skewY" }), namesOf(resolve(reader, "Move.skew?")));
    EXPECT_EQ(Names({ "scale_y" }), namesOf(resolve(reader, "Move.scal*.y")));

    for (const std::string& text : { std::string("Mo*.rotate"), std::string("M?ve.scale") }) {
        const std::vector<CurveNetKnobPath> paths = resolve(reader, text);
        ASSERT_EQ(1u, paths.size());
        EXPECT_EQ("Only the parameter in \"" + text + "\" may hold * or ?", paths[0].error);
        EXPECT_TRUE(paths[0].found.empty());
    }
    EXPECT_TRUE(Paths::isStale(resolve(reader, "Move.rot*")));
    EXPECT_FALSE(Paths::isStale(resolve(reader, "Move.rotate")));
}

TEST_F(CurveNetKnobPaths, NearestScopeWins)
{
    const NodePtr container = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
    ASSERT_TRUE(bool(container));
    const NodePtr inner = create(PLUGINID_CURVE_FETCH, insideOf(container), "Inner");
    const NodePtr sibling = create(PLUGINID_CURVE_FETCH, insideOf(container), "Shared");
    const NodePtr outer = create(PLUGINID_CURVE_FETCH, getApp()->getProject(), "Shared");
    ASSERT_TRUE(inner && sibling && outer);

    EXPECT_TRUE(Paths::findNode(inner, "Shared", false) == sibling);
    EXPECT_TRUE(Paths::findNode(inner, "Net.Shared", false) == sibling);
    EXPECT_TRUE(Paths::findNode(inner, "Shared", true) == outer);
    EXPECT_TRUE(Paths::findNode(inner, "Move", false) == move);
    EXPECT_TRUE(Paths::findNode(reader, "Shared", false) == outer);
    EXPECT_EQ(2u, Paths::scopes(inner, false).size());
    EXPECT_TRUE(Paths::enclosingNetwork(inner) == container);
    EXPECT_FALSE(bool(Paths::enclosingNetwork(reader)));

    const std::vector<CurveNetKnobPath> paths = resolve(inner, "Shared.start");
    ASSERT_EQ(1u, paths.size());
    EXPECT_TRUE(paths[0].foundNode.lock() == sibling);
}

TEST_F(CurveNetKnobPaths, RenameRewritesText)
{
    const NodePtr group = create(PLUGINID_NATRON_GROUP, getApp()->getProject(), "Box");
    ASSERT_TRUE(bool(group));
    const NodePtr inside = create(PLUGINID_NATRON_TRANSFORM, insideOf(group), "Deep");
    ASSERT_TRUE(bool(inside));

    const std::string text = "Box.Deep.skewX  Move.translate.x\tMove.rot*";
    const std::vector<CurveNetKnobPath> paths = resolve(reader, text);
    EXPECT_EQ(Names({ "skewX", "translate_x", "rotate" }), namesOf(paths));
    EXPECT_EQ(text, Paths::followRenames(reader, text, paths));

    move->setScriptName("Shifted");
    group->setScriptName("Crate");
    EXPECT_EQ("Crate.Deep.skewX  Shifted.translate.x\tShifted.rot*", Paths::followRenames(reader, text, paths));
}

TEST_F(CurveNetKnobPaths, ResolvesBezierTranslate)
{
    const NodePtr roto = create(PLUGINID_NATRON_ROTO, getApp()->getProject(), "Mask");
    ASSERT_TRUE(bool(roto));
    const RotoCurveContextPtr context = roto->getCurveContext();
    ASSERT_TRUE(context != nullptr);
    const BezierPtr shape = context->makeSquare(0., 0., 10., 0.);
    ASSERT_TRUE(shape != nullptr);
    const KnobIPtr translate = shape->getKnobByName("translate");
    ASSERT_TRUE(translate != nullptr);

    const std::string name = shape->getScriptName();
    const std::vector<CurveNetKnobPath> paths = resolve(reader, "Mask." + name + ".translate Mask." + name + ".translate.y Mask." + name + ".trans*");
    ASSERT_EQ(3u, paths.size());
    EXPECT_TRUE(paths[0].error.empty()) << paths[0].error;
    EXPECT_EQ("Mask", paths[0].node);
    EXPECT_EQ(name, paths[0].item);
    EXPECT_EQ("translate", paths[0].knob);
    ASSERT_EQ(2u, paths[0].found.size());
    EXPECT_TRUE(paths[0].found[0].first.lock() == translate);
    EXPECT_EQ(0, paths[0].found[0].second);
    EXPECT_EQ(1, paths[0].found[1].second);
    EXPECT_TRUE(paths[0].foundNode.lock() == roto);
    EXPECT_TRUE(paths[0].foundItem.lock().get() == static_cast<NATRON_NAMESPACE::KnobItemOwner*>(shape.get()));
    ASSERT_EQ(1u, paths[1].found.size());
    EXPECT_EQ(1, paths[1].found[0].second);
    EXPECT_TRUE(paths[2].error.empty()) << paths[2].error;
    EXPECT_TRUE(paths[2].found.size() >= 2u);

    EXPECT_EQ("Mask." + shape->getFullyQualifiedName() + ".translate.x", Paths::dimensionPath(*translate, 0));

    // Wildcards apply to the parameter only.
    const std::vector<CurveNetKnobPath> refused = resolve(reader, "Mask.Bez*.translate");
    ASSERT_EQ(1u, refused.size());
    EXPECT_TRUE(refused[0].found.empty());
    EXPECT_FALSE(refused[0].error.empty());
}

TEST_F(CurveNetKnobPaths, ResolvesNestedLayer)
{
    const NodePtr roto = create(PLUGINID_NATRON_ROTO, getApp()->getProject(), "Mask");
    ASSERT_TRUE(bool(roto));
    const RotoCurveContextPtr context = roto->getCurveContext();
    ASSERT_TRUE(context != nullptr);
    const RotoLayerPtr layer = context->addLayer();
    ASSERT_TRUE(layer != nullptr);
    const BezierPtr shape = context->makeSquare(0., 0., 10., 0.);
    ASSERT_TRUE(shape != nullptr);
    ASSERT_TRUE(shape->getParentLayer() == layer);
    const KnobIPtr opacity = shape->getKnobByName("opacity");
    ASSERT_TRUE(opacity != nullptr);

    // Every layer counts as a segment, and the outer ones may be left out.
    const std::string full = shape->getFullyQualifiedName();
    const std::string nested = layer->getScriptName() + "." + shape->getScriptName();
    const std::vector<CurveNetKnobPath> paths = resolve(reader, "Mask." + full + ".opacity Mask." + nested + ".opacity Mask." + shape->getScriptName() + ".opacity Mask.NoLayer." + shape->getScriptName() + ".opacity");
    ASSERT_EQ(4u, paths.size());
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_TRUE(paths[i].error.empty()) << paths[i].text << ": " << paths[i].error;
        ASSERT_EQ(1u, paths[i].found.size());
        EXPECT_TRUE(paths[i].found[0].first.lock() == opacity);
    }
    EXPECT_EQ(full, paths[0].item);
    EXPECT_EQ(nested, paths[1].item);
    EXPECT_TRUE(paths[3].found.empty());
    EXPECT_FALSE(paths[3].error.empty());

    const std::vector<CurveNetKnobPath> layerPaths = resolve(reader, "Mask." + layer->getScriptName() + ".translate");
    ASSERT_EQ(1u, layerPaths.size());
    EXPECT_TRUE(layerPaths[0].foundItem.lock().get() == static_cast<NATRON_NAMESPACE::KnobItemOwner*>(layer.get()));
}

TEST_F(CurveNetKnobPaths, ResolvesTrackCenter)
{
    const NodePtr tracker = create(PLUGINID_NATRON_TRACKER, getApp()->getProject(), "Follow");
    ASSERT_TRUE(bool(tracker));
    const TrackMarkerPtr track = tracker->getTrackerContext()->createMarker();
    ASSERT_TRUE(track != nullptr);
    const KnobIPtr center = track->getKnobByName(kTrackerParamCenter);
    ASSERT_TRUE(center != nullptr);

    const std::string name = track->getScriptName_mt_safe();
    const std::vector<CurveNetKnobPath> paths = resolve(reader, "Follow." + name + "." + kTrackerParamCenter + ".x");
    ASSERT_EQ(1u, paths.size());
    EXPECT_TRUE(paths[0].error.empty()) << paths[0].error;
    EXPECT_EQ(name, paths[0].item);
    ASSERT_EQ(1u, paths[0].found.size());
    EXPECT_TRUE(paths[0].found[0].first.lock() == center);
    EXPECT_EQ(0, paths[0].found[0].second);
    EXPECT_EQ("Follow." + name + "." + kTrackerParamCenter + ".x", Paths::dimensionPath(*center, 0));
}

TEST_F(CurveNetKnobPaths, ResolvesSplineWarpCurve)
{
    const NodePtr warp = create(PLUGINID_NATRON_SPLINEWARP, getApp()->getProject(), "Warp");
    ASSERT_TRUE(bool(warp));
    const RotoCurveContextPtr context = warp->getCurveContext();
    ASSERT_TRUE(context != nullptr);
    const BezierPtr curve = context->makeSquare(0., 0., 10., 0.);
    ASSERT_TRUE(curve != nullptr);
    const KnobIPtr translate = curve->getKnobByName("translate");
    ASSERT_TRUE(translate != nullptr);

    const std::vector<CurveNetKnobPath> paths = resolve(reader, "Warp." + curve->getScriptName() + ".translate.x");
    ASSERT_EQ(1u, paths.size());
    EXPECT_TRUE(paths[0].error.empty()) << paths[0].error;
    ASSERT_EQ(1u, paths[0].found.size());
    EXPECT_TRUE(paths[0].found[0].first.lock() == translate);
}

TEST_F(CurveNetKnobPaths, NodeKnobWinsClash)
{
    const NodePtr roto = create(PLUGINID_NATRON_ROTO, getApp()->getProject(), "Mask");
    ASSERT_TRUE(bool(roto));
    const BezierPtr shape = roto->getCurveContext()->makeSquare(0., 0., 10., 0.);
    ASSERT_TRUE(shape != nullptr);
    const std::string name = shape->getScriptName();

    // A parameter of the node named as the shape, with a dimension named as the shape's parameter.
    const NATRON_NAMESPACE::KnobDoublePtr clash = NATRON_NAMESPACE::AppManager::createKnob<NATRON_NAMESPACE::KnobDouble>(roto->getEffectInstance().get(), name, 2, false);
    ASSERT_TRUE(clash != nullptr);
    clash->setName(name);
    clash->setDimensionName(1, "translate");
    ASSERT_TRUE(roto->getEffectInstance()->getKnobByName(name) == clash);

    const std::vector<CurveNetKnobPath> paths = resolve(reader, "Mask." + name + ".translate");
    ASSERT_EQ(1u, paths.size());
    EXPECT_TRUE(paths[0].error.empty()) << paths[0].error;
    EXPECT_EQ("", paths[0].item);
    ASSERT_EQ(1u, paths[0].found.size());
    EXPECT_TRUE(paths[0].found[0].first.lock() == clash);
    EXPECT_EQ(1, paths[0].found[0].second);
    EXPECT_FALSE(bool(paths[0].foundItem.lock()));
}
