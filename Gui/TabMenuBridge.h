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

#ifndef Gui_TabMenuBridge_h
#define Gui_TabMenuBridge_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <QPointF>
#include <QString>

#include "Engine/EngineFwd.h"
#include "Global/Enums.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The C++ side of the Python tab menu (tabtabtab_natron). The node graph calls launch(),
 * and the adapter triggers the chosen action through triggerAction(), by way of GuiApp.
 * GUI thread only; at most one menu is open at a time.
 **/
namespace TabMenuBridge {
#define kAnchorMenuObjectName "natronAnchorMenu"
#define kAnchorMenuGroupProperty "natronAnchorGroup"
#define kAnchorMenuColorProperty "natronCategoryColor"

// Lists network node types instead of the nodes menu's: those supporting the current target.
struct NetworkFilter {
    // The targets Shift+Tab switches among, the first current until the user picks another. Empty
    // lists the network node types of every target.
    std::vector<std::string> targets;
    // Names whose current target the menu remembers between launches, such as a builder's.
    std::string key;
    // When set, only these node types are listed.
    std::optional<std::vector<std::string>> pluginIds;
    // Lists Backdrop, Dot and Input too, which a builder takes whatever its targets.
    bool withUtilityNodes = true;
    // Whether the utility nodes include Input; false where the builder refuses it, as a curve
    // network does.
    bool withInputNode = true;
};

/**
 * @brief A launch that lists only the node types that can take some data, and hands the one
 * chosen to the caller.
 **/
struct LaunchContext {
    // Only node types whose first input takes this kind are listed, and no commands.
    DataKindEnum inputKind = eDataKindScene;
    // When set, replaces inputKind: only node types whose output gives this kind are listed, and no
    // commands. A polymorphic output, or a polymorphic kind here, matches any kind.
    std::optional<DataKindEnum> outputKind;
    // With outputKind, only node types with an input other than a mask that takes this kind are
    // also listed; a node type with no input is not. A polymorphic kind matches any input.
    std::optional<DataKindEnum> sourceKind;
    // Only node types that declare a prim path or pattern knob are listed.
    bool needsPrimPathKnob = false;
    // Adds to the creation arguments of the node the chosen action creates, such as initial knob
    // values, which are in place before the node first evaluates.
    std::function<void(CreateNodeArgs& args)> decorateArgs;
    // Called with the node created, in the undo step that creates it.
    std::function<void(const NodePtr& created)> created;
    // Called with the node created once that undo step is closed, when it is the history's newest
    // entry.
    std::function<void(const NodePtr& created)> stepClosed;
    // When set, inputKind, outputKind, sourceKind and needsPrimPathKnob are ignored.
    std::optional<NetworkFilter> network;
    // When engaged, the search field opens holding this text in place of the one the last choice
    // left, which an empty string clears. Disengaged, the field opens as after any other launch.
    std::optional<std::string> initialText;
};

// The name the tab menu's adapter knows kind by: "image", "deep", "scene", "polymorphic" or "raw".
QString dataKindKey(DataKindEnum kind);

/**
 * @brief Triggers action, the tab menu's choice, with a node creation context on the graph that last
 * called launch(): nodes the action creates with no collection go into that graph, and the first one
 * with no position lands at the cursor position recorded then. The context is cleared once the action
 * returns. Without such a graph the action is triggered as is. A filtered launch's context applies to
 * this one call only; a null action, which the menu sends when it closes with no choice, drops it.
 * With no such context, a node created fed by the one selected node starts the graph's cycle of the
 * inputs that node can feed; see NodeGraph::armTabCreationCycle().
 **/
void triggerAction(QAction* action);

/**
 * @brief While triggerAction() runs the tab menu's choice, the widget that had keyboard focus when
 * the menu opened, so that the creation can hand focus back to it; null at any other time, or when
 * that widget is gone.
 **/
QWidget* creationFocusOrigin();

/**
 * @brief While triggerAction() runs the choice of a tab menu that launch() opened over a viewer,
 * that viewer; null at any other time, for a menu opened over anything else, or when the viewer is
 * gone.
 **/
ViewerTab* creationViewerOrigin();

/**
 * @brief Triggers action with a node creation context on graph at scenePos, as triggerAction() does
 * for the tab menu's graph, so that a shortcut bound to a nodes menu action creates its node where a
 * plug-in's own shortcut would. Without a graph the action is triggered as is. A filtered launch's
 * context never applies here.
 **/
void triggerActionInGraph(QAction* action, NodeGraph* graph, const QPointF& scenePos);

/**
 * @brief Records the graph and the cursor's scene position, then opens the tab menu. When every
 * node selected in graph outputs the same kind of data, the menu lists only node types with an
 * input other than a mask that takes that kind. Menu commands stay listed, as does any action in
 * the nodes menu with no plug-in behind it.
 * Inside a network builder's graph the menu lists instead the network node types supporting the
 * builder's current target, and Backdrop; see NetworkFilter.
 * viewer is the viewer the menu is opened over, null when it is opened over anything else; see
 * creationViewerOrigin().
 * A Python failure is reported in the Script Editor and on stderr.
 **/
void launch(NodeGraph* graph, ViewerTab* viewer = nullptr);

/**
 * @brief Opens the tab menu filtered by context over graph. The action chosen is triggered as one
 * undo step, with nothing selected in graph so that the node it creates connects to nothing by
 * itself; context.created is then called with that node. The selection ends as after any tab menu
 * choice, with the node created selected; the selection the user had before is not restored.
 * Returns false when the menu could not be opened, such as when its Python module failed to load;
 * the context is then dropped.
 **/
bool launch(NodeGraph* graph, const LaunchContext& context);

/**
 * @brief Opens the anchor menu over graph's main window: it lists the actions of the main window's
 * child QMenu named kAnchorMenuObjectName that carry a group property, kAnchorMenuGroupProperty,
 * such as "Anchors", and triggers the one chosen. Returns false when the menu could not be opened.
 **/
bool launchAnchors(NodeGraph* graph, bool findMode);

/**
 * @brief The filter of a builder's graph: the builder's targets, keyed by its name, and, when the
 * builder refuses a new node of some network node type (NetworkBuilder::refusesNewNode()), only the
 * types it takes. Null for any other graph.
 **/
std::optional<NetworkFilter> networkFilterOf(NodeGraph* graph);

/**
 * @brief Puts the bundled tabtabtab folder (<bin>/../Resources/tabtabtab) on sys.path, imports the
 * adapter, and has it build the menu once the main window is up. The menu's items are then kept
 * between launches; the nodes menu's rebuilds and the tab menu's Preferences reach it from here.
 **/
void bootstrap();

/**
 * @brief Makes the next launch list the menus anew, for a change their menus report no event for,
 * such as an action's shortcut or colour property.
 **/
void invalidateItems();
} // namespace TabMenuBridge

NATRON_NAMESPACE_EXIT

#endif // Gui_TabMenuBridge_h
