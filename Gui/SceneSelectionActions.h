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

#ifndef Gui_SceneSelectionActions_h
#define Gui_SceneSelectionActions_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QtCore/QString>
#include <QtCore/QStringList>

#include <functional>
#include <memory>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/KnobTypes.h"
#include "Engine/SceneLoadSet.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

struct GeoComponentSelection;
struct NodeSpec;
class SceneStage;
class SceneGraphStageSource;
class SceneViewport;

/**
 * @brief What the 3D view and the Scene Graph panel do with the prims selected in a viewer: write
 * them into the prim knob of the current node, or create a node after the viewed node with them.
 **/
namespace SceneSelectionActions {
/**
 * @brief The viewer whose 3D selection the Scene Graph panel follows: the active viewer, else
 * the first one whose node is activated.
 **/
ViewerTab* selectionViewer(Gui* gui);

/**
 * @brief The current node: the activated node whose settings panel was opened last.
 **/
NodePtr currentNode(Gui* gui);

/**
 * @brief The knob of node that takes prims: its first prim pattern knob, else its first prim
 * path knob. Null when it has neither.
 **/
KnobStringPtr primKnob(const NodePtr& node);

/**
 * @brief selected, in the order the user selected it: the paths of order still selected, in that
 * order, then the newly selected ones in the order selected lists them. Selections are kept in
 * this order everywhere, so the current prim, the one selected last, is last.
 **/
QStringList keepSelectionOrder(const QStringList& order, const QStringList& selected);

/**
 * @brief The text a prim knob with hint holds for paths: the first path for a path knob, all of
 * them joined with spaces in their order otherwise. Every writer of a prim knob uses it.
 **/
std::string primPathsText(KnobString::PrimPathHintEnum hint, const QStringList& paths);

enum PrimEditEnum {
    ePrimEditReplace,
    ePrimEditAdd,
    ePrimEditRemove
};

/**
 * @brief The text a prim knob with hint holds after edit applies paths to current. Replace is
 * primPathsText(). For a pattern knob, Add appends the paths that are not entries yet, and Remove
 * takes out the entries that are exactly one of the paths; current is parsed as a path expression
 * (PrimSelector::getReach()) to tell a union of plain paths from anything else. Entries are only
 * removed from a union of whitespace-separated entries without operators; a path that can't be
 * removed that way is taken away with a difference, as in "(/a - /b) - /c". Adding to an
 * expression with operators parenthesizes it first. Text that would not change is returned as
 * current. A path knob only ever replaces.
 **/
std::string editPrimPathsText(KnobString::PrimPathHintEnum hint,
                              PrimEditEnum edit,
                              const std::string& current,
                              const QStringList& paths);

/**
 * @brief The prims selected now: the selection viewer's, else the Scene Graph panel's.
 **/
QStringList currentSelection(Gui* gui);

/**
 * @brief Selects in the viewer the prims the value of knob matches in the scene of its node's
 * first input, opened with the load rules of the viewer showing a scene that reaches the node, or
 * with nothing loaded if there is none. The search walks that scene in short slices between UI
 * events; the selection is set when it ends, and the status bar says what it found or why it did
 * not. Unloaded branches it could not search are reported with a "Load and select" button in the
 * status bar: it loads those payloads in the viewer, as the Scene Graph panel's Load does, and
 * searches again when the viewer has taken the loads in, or reports a payload that fails to load.
 * Nothing is loaded otherwise.
 **/
void selectMatches(Gui* gui,
                   const KnobStringPtr& knob);

/**
 * @brief Why paths can't be set on the current node now, or empty when they can.
 **/
QString setOnNodeBlocker(Gui* gui, const QStringList& paths);

/**
 * @brief Writes paths into primKnob(currentNode(gui)) as one undo step: the first path
 * for a path knob, all of them joined with spaces in their order for a pattern knob.
 * When it can't, shows why in the status bar and returns false.
 **/
bool setOnCurrentNode(Gui* gui, const QStringList& paths);

/**
 * @brief Why an expression can't be applied to the current node now, or empty when it can: the
 * node needs a prim pattern knob that can be edited.
 **/
QString applyPatternBlocker(Gui* gui);

/**
 * @brief Writes expression, as it is, into the first prim pattern knob of currentNode(gui) as one
 * undo step. When it can't, shows why in the status bar and returns false.
 **/
bool applyPatternToCurrentNode(Gui* gui, const std::string& expression);

/**
 * @brief Why a node can't be created after viewed now, or empty when it can.
 **/
QString createBlocker(Gui* gui, const NodePtr& viewed);

/**
 * @brief Opens the tab menu listing the node types that take a scene and prims. The node chosen
 * reads viewed through its scene input and takes the place of viewed in viewed's first scene
 * output only, the other outputs staying on viewed, with its prim knob set to paths, as one undo
 * step. The knob holds paths before the node first evaluates, as setOnCurrentNode() writes them,
 * and is empty when paths is. A USDXformPrim is created in wrap mode, wrapping the first path,
 * unless paths is empty.
 **/
void createFromSelection(Gui* gui, const NodePtr& viewed, const QStringList& paths);

/**
 * @brief Puts the selection viewer and the Scene Graph panels into the armed state for knob: the
 * viewer overlay and the panels say which knob the pick is for, and natronSceneArmedPick on both
 * holds "node.knob". Enter, with the focus in the viewer or a panel, calls commit with the prims
 * selected and ends the mode; Esc ends it with nothing written. Only one knob is armed: arming
 * another ends the first. The mode ends by itself when the node's settings panel closes, the node
 * goes, or the selection viewer changes. False, with the reason in the status bar, when there is
 * no viewer to select in.
 **/
bool armPick(Gui* gui,
             const KnobStringPtr& knob,
             const std::function<void(const QStringList& paths)>& commit);

/**
 * @brief Ends the armed pick, if any, writing nothing.
 **/
void cancelArmedPick();

/**
 * @brief The path of the material primPath names on stage: the prim itself when it is a Material,
 * else the material bound to it (SceneNodeAuthoring::getBoundMaterialPath()), of any purpose.
 * Empty when there is none, or no stage.
 **/
std::string boundMaterialPath(const SceneStage* stage, const std::string& primPath);

/**
 * @brief Why a Replace Material node for materialPath can't be created after viewed now, or empty
 * when it can.
 **/
QString replaceMaterialBlocker(Gui* gui, const NodePtr& viewed, const std::string& materialPath);

/**
 * @brief Why an Edit Material node for materialPath can't be created after viewed now, or empty
 * when it can. stage is the one materialPath was found on.
 **/
QString editMaterialBlocker(Gui* gui, const NodePtr& viewed, const SceneStage* stage, const std::string& materialPath);

/**
 * @brief Creates a USDEditMaterial after viewed, as createFromSelection() places a node, with
 * Material Path set to materialPath and the material loaded, and opens its settings panel. With a
 * source, the material is read from its stage on a worker, then the node is created and loaded on
 * the main thread as one undo step; without one, the node is created at once and loads its input
 * as its Load button does, as a second step. When it can't start, shows why in the status bar and
 * returns false; a material that is refused leaves the node, with the reason shown.
 **/
bool editMaterialAfter(Gui* gui, const NodePtr& viewed, const std::string& materialPath, const std::shared_ptr<SceneGraphStageSource>& source);

/**
 * @brief Creates a USDAssignMaterial in Replace mode after viewed, as createFromSelection() places
 * a node, with Replace Material set to materialPath, and opens its settings panel, as one undo
 * step. When it can't, shows why in the status bar and returns false.
 **/
bool replaceMaterialAfter(Gui* gui, const NodePtr& viewed, const std::string& materialPath);

/**
 * @brief Why viewer's draw states can't be baked into a node now, or empty when they can.
 **/
QString bakeBlocker(ViewerTab* viewer);

/**
 * @brief Writes every draw state viewer's scene view sets into a USDExpandHierarchy, one rule
 * naming each path literally, and clears them from the view, as one undo step. The node is the
 * viewed node when that is a USDExpandHierarchy, else one directly below it, else a new one that
 * takes the viewed node's place in every input the viewed node fed; the viewer then views it.
 * Descendants' rules come before their ancestors', so that, as in the view, a box or hidden prim
 * keeps the states below it without drawing them. When it can't, shows why in the status bar
 * and returns false.
 **/
bool bakeToNode(Gui* gui, ViewerTab* viewer);

/**
 * @brief The load set viewport's masks and payload rules make, as a USDConfigureStage holds it:
 * null when they include everything, or when the stage has not synced yet.
 **/
SceneLoadSetPtr viewerLoadMasks(SceneViewport* viewport);

/**
 * @brief Why viewer's load masks can't be made into a USDConfigureStage now, or empty when they can.
 **/
QString configureStageBlocker(ViewerTab* viewer);

/**
 * @brief Creates a USDConfigureStage reading the viewed node, set from viewerLoadMasks() with its
 * Set modes, and connects the viewer to it in the viewed node's place, as one undo step. The
 * viewed node's other outputs stay on it. When it can't, shows why in the status bar and returns
 * false.
 **/
bool createConfigureStageFromMasks(Gui* gui, ViewerTab* viewer);

/**
 * @brief Opens the tab menu listing the node types whose first input takes geometry. The node
 * chosen reads viewed through that input and takes its place in every output of viewed that can
 * read it, the viewer among them, as the node graph inserts a node after the selected one. When
 * the node declares a group knob (NodeSpec::geoGroupKnob), selection, picked on detail, is
 * carried to a class the group selects, written into it, and that class chosen in its group type
 * knob. Creating, connecting and setting the group are one undo step. An empty selection, or no
 * detail, leaves the group empty.
 **/
void createFromComponents(Gui* gui, const NodePtr& viewed, const GeoDetailConstPtr& detail, const GeoComponentSelection& selection);

/**
 * @brief Writes the component selection of viewer's 3D view into created's group knob and group
 * type, as createFromComponents() does, for a node created from the tab menu opened over viewer.
 * A null viewer, a node with no group knob, or a viewer with no components picked leaves the node
 * as it is.
 **/
void setGroupFromViewerSelection(Gui* gui, ViewerTab* viewer, const NodePtr& created);

/**
 * @brief Connects created after viewed through its first input taking kind, and gives it viewed's
 * first output that can read it, or with everyOutput every such output, the viewer among them,
 * as an undoable edit.
 **/
void insertNodeAfter(const NodePtr& viewed, const NodePtr& created, DataKindEnum kind, bool everyOutput);

/**
 * @brief The group pattern and group type choice id ("points", "edges" or "primitives") that
 * select @p selection, picked on @p detail, in the group of a node of @p spec, as
 * createFromComponents() writes them. False when the node has no group, or the selection is
 * empty or can't be carried to a class the group selects.
 **/
bool groupFromComponents(const NodeSpec& spec, const GeoDetail& detail, const GeoComponentSelection& selection, std::string* pattern, std::string* typeId);

/**
 * @brief Reselect for Current Node for one 3D view. begin() applies when exactly one node with a
 * group (NodeSpec::geoGroupKnob) is selected in the node graph of the view's viewer: it decodes
 * the node's group on the geometry of its first geometry input, shown in the view's component
 * selection in the matching pick mode. The view shows that input meanwhile, so the numbers are
 * those of the geometry on screen; what it showed is put back when reselecting ends. commit()
 * writes the selection and its class into the group as Create from Selection does, as one undo
 * step, and cancel() leaves the node as it is. In any other state begin() says why in the status
 * bar and does nothing.
 **/
class ReselectSession {
public:
    ReselectSession(Gui* gui, ViewerTab* tab, SceneViewport* view);
    ~ReselectSession();

    ReselectSession(const ReselectSession&) = delete;
    ReselectSession& operator=(const ReselectSession&) = delete;

    void begin();
    // Reselects the group of node, whatever the node graph selects, and makes it the node
    // begin() falls back on when the node graph selects nothing.
    void beginFor(const NodePtr& node);
    void commit(const GeoComponentSelection& selection);
    void cancel();

private:
    struct Implementation;

    const std::unique_ptr<Implementation> _imp;
};

/**
 * @brief Makes node the one Reselect falls back on when the node graph selects nothing: its group
 * field was the last one a group helper wrote or reselected.
 **/
void rememberGroupField(const NodePtr& node);

/**
 * @brief Shows text in gui's status bar for a few seconds.
 **/
void showHint(Gui* gui, const QString& text);
} // namespace SceneSelectionActions

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneSelectionActions_h
