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
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetFetch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetKnobPath;
using NATRON_NAMESPACE::KnobI;
using NATRON_NAMESPACE::KnobIPtr;
using NATRON_NAMESPACE::KnobIWPtr;
using NATRON_NAMESPACE::NodeCollection;
using NATRON_NAMESPACE::NodeCollectionPtr;
using NATRON_NAMESPACE::NodePtr;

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
