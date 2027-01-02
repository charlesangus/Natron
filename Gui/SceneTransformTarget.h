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

#ifndef NATRON_GUI_SCENETRANSFORMTARGET_H
#define NATRON_GUI_SCENETRANSFORMTARGET_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Gui/GuiFwd.h"

// Where a drag of the 3D view's transform widget lands. Matrices are Gf (row-vector) matrices
// stored as 16 doubles row by row, so that this header needs no USD.

NATRON_NAMESPACE_ENTER

struct GeoComponentSelection;
template <typename T>
class Knob;

namespace SceneTransform {
enum ToolEnum {
    eToolSelect = 0,
    eToolTranslate,
    eToolRotate,
    eToolScale,
    // Arrows, planes, rings and boxes together, each part dragging as its single-mode tool does.
    eToolTransform,
    // The handle of the node being edited, drawn in place of the transform widget on the selection.
    eToolNodeHandle
};

// The frame the handles point along: the world's axes, the current prim's, or its parent's.
enum SpaceEnum {
    eSpaceWorld = 0,
    eSpaceLocal,
    eSpaceParent
};

/**
 * @brief Where the handles sit: the centre of the selection's bounds, the current prim's origin,
 * or a pivot moved by hand on the current prim's target.
 **/
enum PivotEnum {
    ePivotSelectionCentre = 0,
    ePivotCurrentPrim,
    ePivotEdited
};

// A handle drag's change: one value, or for a plane handle the amounts along its two axes.
struct Change {
    double value = 0.;
    double second = 0.;
};
} // namespace SceneTransform

// An op of a prim's op order, and the matrix that places the op's result in the world.
struct SceneTransformOp {
    std::string name;
    double space[16];
};

/**
 * @brief A prim a drag moves, as it was when the drag began. node is the node whose knobs the drag
 * writes for the prim, either a selected node or a targeted prim's owner; null for a prim that
 * SceneTransformOwnerTarget places. Never a USDEditTransform: its
 * one transform applies in each matched prim's own frame, so its drags go through its op handles.
 **/
struct SceneTransformPrim {
    std::string path;
    double world[16];
    double parentToWorld[16];
    bool resetsXformStack = false;
    std::vector<SceneTransformOp> ops;
    NodeWPtr node;
};

/**
 * @brief A drag of the transform widget: every prim's world transform W becomes W * delta, or
 * W * primDeltas[i] for prims[i] when primDeltas is not empty. The prims are the selection's
 * xformable prims without those under another of them, the current one last; pivot is the world
 * point the widget sat at. uniformScale is the factor of a drag of the centre box, which is
 * written to the uniform scale knob rather than to the three scales; 1 for any other drag.
 **/
struct SceneTransformDrag {
    std::vector<SceneTransformPrim> prims;
    double delta[16];
    std::vector<std::array<double, 16>> primDeltas;
    double uniformScale = 1.;
    SceneTransform::ToolEnum tool = SceneTransform::eToolSelect;
    double frame = 0.;
    double pivot[3] = { 0., 0., 0. };
};

/**
 * @brief Whether drag changes nothing: every prim's delta is the identity to within an absolute
 * 1e-9 on each entry, and uniformScale is 1. Below anything a viewport pixel can produce, so only
 * float noise from a round trip through a decomposition is treated as no change.
 **/
bool isIdentityDrag(const SceneTransformDrag& drag);

/**
 * @brief Whether drag leaves prims[i] unchanged, by the same tolerance: its delta is
 * primDeltas[i] when there is one, else delta, and uniformScale, which applies to every prim, is 1.
 **/
bool isIdentityPrimDelta(const SceneTransformDrag& drag, std::size_t i);

class SceneTransformTarget {
public:
    virtual ~SceneTransformTarget() { }

    /**
     * @brief Writes drag where it belongs, as one undo step. Returns whether anything was
     * written, so that the scene will change to show it.
     **/
    virtual bool commit(const SceneTransformDrag& drag) = 0;

    /**
     * @brief Moves the pivot of the nodes that place drag's prims, those of them with a pivot
     * knob, to drag.pivot (a world point) at drag.frame, keeping each prim where it is, as one
     * undo step. delta is unused. Returns whether anything was written.
     **/
    virtual bool commitPivot(const SceneTransformDrag& /*drag*/)
    {
        return false;
    }

    /**
     * @brief Keys every transform knob (translate, rotate, scale and uniform scale) of the nodes a
     * commit() of drag would write, at drag.frame, as one undo step. delta is unused. Returns
     * whether there was any such knob.
     **/
    virtual bool keyTransforms(const SceneTransformDrag& /*drag*/)
    {
        return false;
    }

    /**
     * @brief The node an edited pivot of drag's current prim belongs to: the existing node a
     * commit() of drag would write for that prim, else the viewed node, after which a commit()
     * would insert one; null when there is none. When that node has a pivot knob placing the
     * prim, *hasKnob is set and knobPivot is the world point the knob holds at drag.frame.
     **/
    virtual NodePtr findPivotOwner(const SceneTransformDrag& /*drag*/,
                                   bool* hasKnob,
                                   double /*knobPivot*/[3]) const
    {
        *hasKnob = false;

        return NodePtr();
    }
};

// Keeps the drags it is given and writes nothing, for tests.
class SceneTransformRecorder
    : public SceneTransformTarget {
public:
    virtual bool commit(const SceneTransformDrag& drag) OVERRIDE FINAL;

    int getCount() const
    {
        return _count;
    }

    // The last drag committed; meaningless while getCount() is 0.
    const SceneTransformDrag& getLast() const
    {
        return _last;
    }

private:
    int _count = 0;
    SceneTransformDrag _last;
};

/**
 * @brief A change to one dimension of a double knob, at frame when the dimension is animated
 * (which keys it there). hadKey tells whether the animated dimension had a key at frame before.
 **/
struct SceneKnobEdit {
    KnobDoubleWPtr knob;
    int dimension = 0;
    double oldValue = 0.;
    double newValue = 0.;
    bool animated = false;
    bool hadKey = false;
};

// The edit of knob's dimension to value at frame.
SceneKnobEdit makeSceneKnobEdit(const KnobDoublePtr& knob, int dimension, double frame, double value);

/**
 * @brief Writes edits, which belong to node, at frame, then records them in history as one
 * command labelled text, whose undo restores the old values and removes keys it added. Without a
 * history the edits are only written.
 **/
void applySceneKnobEdits(const NodePtr& node,
                         double frame,
                         const std::vector<SceneKnobEdit>& edits,
                         UndoHistory* history,
                         const QString& text);

/**
 * @brief Keys every animatable transform knob (translate, rotate, scale and uniform scale) of
 * node at the value it has at frame, recorded in history as one command labelled text. Returns
 * whether node has any such knob.
 **/
bool keySceneNodeTransforms(const NodePtr& node,
                            double frame,
                            UndoHistory* history,
                            const QString& text);

/**
 * @brief The edits of node's transform knobs that move the result of its op, which space places in
 * the world, by the world delta (both Gf matrices stored row by row): op' = op * space * delta *
 * space^-1. uniformScale, the part of delta that is a centre-box drag, goes to the uniform scale
 * knob. False if node has no transform knobs or the change collapses an axis.
 **/
bool makeSceneOpEdits(const NodePtr& node,
                      const double space[16],
                      const double delta[16],
                      double uniformScale,
                      double frame,
                      std::vector<SceneKnobEdit>* edits);

/**
 * @brief Puts edits, which belong to node and were written at frame without a history, back to
 * their old values, removing keys they added.
 **/
void restoreSceneKnobEdits(const NodePtr& node,
                           double frame,
                           const std::vector<SceneKnobEdit>& edits);

/**
 * @brief Writes newValue to knob, a knob of node, then records the change from oldValue in history
 * as one command labelled text. oldValue may differ from the knob's value before this call, so a
 * change already shown while it was being made undoes to where it started.
 **/
void applySceneStringEdit(const NodePtr& node,
                          const std::shared_ptr<Knob<std::string>>& knob,
                          const std::string& oldValue,
                          const std::string& newValue,
                          UndoHistory* history,
                          const QString& text);

/**
 * @brief Writes a drag to the knobs of each prim's owner node (or the matrix of its owning
 * Replace-mode USDEditTransform), else to the open USDEditTransform that already moves the prim,
 * else to a new USDEditTransform shared by the remaining prims. A USDEditTransform it creates goes
 * after the viewed node, its pattern naming the prims, in the same undo step as the edit, and is
 * selected with its settings panel open so that the next drag edits it.
 **/
class SceneTransformOwnerTarget
    : public SceneTransformTarget {
public:
    struct Context {
        // The node the 3D view shows.
        std::function<NodePtr()> viewedNode;
        // The evaluation context of the viewer showing it: where a Replace-mode
        // USDEditTransform's matches are looked up.
        std::function<SceneEvaluationContext()> evaluationContext;
        // The USDEditTransform whose settings panel is open, if any.
        std::function<NodePtr()> openEditNode;
        // The payload the 3D view's stage is synced to: a USDEditTransform's ops are looked up in it.
        std::function<ScenePayload()> shownScene;
        std::function<UndoHistory*()> undoHistory;
    };

    explicit SceneTransformOwnerTarget(const Context& context);

    virtual bool commit(const SceneTransformDrag& drag) OVERRIDE FINAL;
    virtual bool commitPivot(const SceneTransformDrag& drag) OVERRIDE FINAL;
    virtual bool keyTransforms(const SceneTransformDrag& drag) OVERRIDE FINAL;
    virtual NodePtr findPivotOwner(const SceneTransformDrag& drag, bool* hasKnob, double knobPivot[3]) const OVERRIDE FINAL;

private:
    struct Placer {
        NodePtr node;
        // The op of node that places the prim, and the matrix placing its result in the world.
        std::string opName;
        double space[16];
        bool hasSpace = false;
        // The prim the op and space are those of.
        std::string primPath;
    };

    // For each of drag's prims, the existing node commit() would write for it, null for none.
    std::vector<Placer> resolvePlacers(const SceneTransformDrag& drag) const;

    // The existing nodes commit() would write for drag's prims, each once, without creating any.
    std::vector<Placer> findPlacers(const SceneTransformDrag& drag) const;

    Context _context;
};

/**
 * @brief The node upstream of viewed whose transform knobs place the prim at primPath in viewed's
 * scene: a node with translate, rotate, scale, uniform scale and rotate order knobs whose Prim
 * Path is the prim's, reached through re-parenting nodes (which graft their inputs under their
 * own Prim Path). An enabled Replace-mode USDEditTransform whose pattern names the prim on the
 * way discards everything upstream of it, so it is the owner. Null for a prim no such node
 * makes, such as one read from a file. context is the asking viewer's, whose load set a stale
 * pattern is matched on.
 **/
NodePtr findSceneTransformOwner(const NodePtr& viewed, const std::string& primPath, const SceneEvaluationContext& context);

// What the 3D view's handles can do with a node selected in the node graph.
enum SceneNodeTargetStatusEnum {
    // The node's knobs move its prim.
    eSceneNodeTargetDraggable = 0,
    // The node is not upstream of the viewed node, is disabled, or places no prim there.
    eSceneNodeTargetNotInScene,
    // The node has no transform knobs, or they are hidden because its prim has no transform.
    eSceneNodeTargetNoTransform,
    // The node's translate knob is disabled, as a file camera's is while the file drives its
    // transform, so a drag would write nothing.
    eSceneNodeTargetLocked,
    // Another node downstream, such as a Replace-mode USDEditTransform, discards the node's
    // transform.
    eSceneNodeTargetReplaced
};

struct SceneNodeTarget {
    SceneNodeTargetStatusEnum status = eSceneNodeTargetNotInScene;
    // Where the prim the node places is in the viewed node's scene. Empty for a USDEditTransform,
    // whose targets come from its own matches.
    std::string primPath;
    // The node that discards the node's transform, for eSceneNodeTargetReplaced.
    NodePtr replacedBy;
};

/**
 * @brief Whether the 3D view showing viewed can move node with its handles, and where node's prim
 * is in viewed's scene. node is looked for upstream of viewed as findSceneTransformOwner() walks,
 * passing through disabled nodes, reading input 0 alone of a wrapping re-parenting node, and its
 * own prim path is mapped back down through each re-parenting node on the way. Where node reaches
 * viewed by several branches, the first one found is taken, so a drag writes the knobs once.
 * context is the viewer's, as for findSceneTransformOwner().
 **/
SceneNodeTarget resolveSceneNodeTarget(const NodePtr& viewed, const NodePtr& node, const SceneEvaluationContext& context);

/**
 * @brief Whether the group of @p node, a GeoTransform, transforms exactly @p selection, picked on
 * @p detail: an empty group transforms everything and always matches; otherwise the group must
 * select, in @p detail, what the selection carried to the group's class does. Without a detail
 * or a selection only an empty group matches.
 **/
bool geoTransformGroupMatches(const NodePtr& node, const GeoDetail* detail, const GeoComponentSelection& selection);

/**
 * @brief The nearest enabled GeoTransform at or upstream of viewed whose group matches
 * @p selection (see geoTransformGroupMatches()), the node targeted geometry moves with.
 * Only the single chain of geometry inputs above viewed is searched: a node fed by two or more
 * geometry inputs, such as a merge, ends the search, since the selection could have come from
 * any of them. Null when there is none.
 **/
NodePtr findGeoHandleOwner(const NodePtr& viewed, const GeoDetail* detail, const GeoComponentSelection& selection);

/**
 * @brief The last of @p selected that offers geometry handles at @p time with a part @p tool
 * shows, is enabled, and is viewed or upstream of it through any input: the node the moving tools
 * edit when it is selected in the node graph and no components are targeted. Null when none is.
 **/
NodePtr findSelectedGeoHandleNode(const NodePtr& viewed, const std::vector<NodePtr>& selected, double time,
                                  SceneTransform::ToolEnum tool = SceneTransform::eToolTransform);

/**
 * @brief Opens @p nodeGui's settings panel first among the panels and makes its graph the last
 * selected one, leaving the graph's selection as it is.
 **/
void openNodePanel(const NodeGuiPtr& nodeGui);

/**
 * @brief Creates a GeoTransform with its pivot at @p pivot and inserts it after viewed, taking
 * viewed's place in every input it fed, the viewer's included. Its group and group type select
 * @p selection, picked on @p detail; an empty selection leaves the group empty, transforming
 * everything. The connections are undoable; the caller wraps creation and edits in one step.
 * It is selected with its settings panel open, making it the node the next drag edits.
 **/
NodePtr createGeoTransformAfter(const NodePtr& viewed,
                                const GeoDetail* detail,
                                const GeoComponentSelection& selection,
                                const std::array<double, 3>& pivot);

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENETRANSFORMTARGET_H
