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

#include "SceneTransformTarget.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

#include <QUndoCommand>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneReparentNode.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Settings.h"
#include "Gui/Gui.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGraphUndoRedo.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/SceneSelectionActions.h"
#include "Gui/SceneTransformWidget.h"
#include "Gui/SceneViewport.h"
#include "Gui/UndoHistory.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

bool
computeSceneWorldDelta(const double from[16],
                       const double to[16],
                       double delta[16])
{
    double determinant = 0.;
    const GfMatrix4d inverse = SceneTransformWidget::loadMatrix(from).GetInverse(&determinant);

    if (determinant == 0.) {
        return false;
    }
    SceneTransformWidget::storeMatrix(inverse * SceneTransformWidget::loadMatrix(to), delta);

    return true;
}

bool
computeSceneInstanceDelta(const double instancerWorld[16],
                          const double worldDelta[16],
                          double local[16])
{
    const GfMatrix4d world = SceneTransformWidget::loadMatrix(instancerWorld);
    double determinant = 0.;
    const GfMatrix4d inverse = world.GetInverse(&determinant);

    if (determinant == 0.) {
        return false;
    }
    SceneTransformWidget::storeMatrix(world * SceneTransformWidget::loadMatrix(worldDelta) * inverse, local);

    return true;
}

bool
SceneTransformRecorder::commit(const SceneTransformDrag& drag)
{
    _last = drag;
    ++_count;

    return false;
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

struct SceneStringEdit {
    KnobStringWPtr knob;
    std::string oldValue;
    std::string newValue;
};

void
setSceneKnobValue(const KnobDoublePtr& knob,
                  int dimension,
                  double frame,
                  bool animated,
                  double value)
{
    if (animated) {
        // setValueAtTime writes the key it adds through this pointer unchecked.
        KeyFrame key;
        knob->setValueAtTime(frame, value, ViewSpec::all(), dimension, eValueChangedReasonNatronGuiEdited, &key);
    } else {
        knob->setValue(value, ViewSpec::all(), dimension, eValueChangedReasonNatronGuiEdited, nullptr);
    }
}

/**
 * @brief Edits of one node's knobs at a frame, already made when the command is pushed, so that
 * the first redo does nothing. Undoing an animated dimension that had no key at the frame removes
 * the key the edit added.
 **/
class SceneKnobEditCommand
    : public QUndoCommand {
public:
    SceneKnobEditCommand(const NodePtr& node,
                         double frame,
                         const std::vector<SceneKnobEdit>& edits,
                         const std::vector<SceneStringEdit>& strings,
                         const QString& text)
        : QUndoCommand(text)
        , _node(node)
        , _frame(frame)
        , _edits(edits)
        , _strings(strings)
    {
    }

    void undo() override
    {
        apply(true);
    }

    void redo() override
    {
        if (_firstRedo) {
            _firstRedo = false;

            return;
        }
        apply(false);
    }

    static void write(const NodePtr& node,
                      double frame,
                      const std::vector<SceneKnobEdit>& edits,
                      const std::vector<SceneStringEdit>& strings,
                      bool old)
    {
        EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

        if (!effect) {
            return;
        }
        effect->beginChanges();
        for (const SceneStringEdit& s : strings) {
            if (KnobStringPtr knob = s.knob.lock()) {
                knob->setValue(old ? s.oldValue : s.newValue, ViewSpec::all(), 0, eValueChangedReasonNatronGuiEdited, nullptr);
            }
        }
        for (const SceneKnobEdit& d : edits) {
            KnobDoublePtr knob = d.knob.lock();
            if (!knob) {
                continue;
            }
            if (old && d.animated && !d.hadKey) {
                // Public on the knob interface only.
                const KnobIPtr base = knob;
                base->deleteValueAtTime(eCurveChangeReasonInternal, frame, ViewSpec::all(), d.dimension, false);
            } else {
                setSceneKnobValue(knob, d.dimension, frame, d.animated, old ? d.oldValue : d.newValue);
            }
        }
        effect->endChanges();
    }

private:
    void apply(bool old)
    {
        write(_node.lock(), _frame, _edits, _strings, old);
    }

    NodeWPtr _node;
    double _frame;
    std::vector<SceneKnobEdit> _edits;
    std::vector<SceneStringEdit> _strings;
    bool _firstRedo = true;
};

void
applyEdits(const NodePtr& node,
           double frame,
           const std::vector<SceneKnobEdit>& edits,
           const std::vector<SceneStringEdit>& strings,
           UndoHistory* history,
           const QString& text)
{
    if (!node || (edits.empty() && strings.empty())) {
        return;
    }
    SceneKnobEditCommand::write(node, frame, edits, strings, false);
    if (history) {
        history->push(new SceneKnobEditCommand(node, frame, edits, strings, text), UndoScope(UndoScope::holderForNode(node)));
    }
}

std::string
primPathOf(const NodePtr& node)
{
    KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kSceneParamPrimPath));

    return knob ? knob->getValue() : std::string();
}

// A node's translate, rotate and scale knobs, and its pivot when it has one.
struct TransformKnobs {
    KnobDoublePtr translate;
    KnobDoublePtr rotate;
    KnobDoublePtr scale;
    KnobDoublePtr uniformScale;
    KnobChoicePtr rotateOrder;
    KnobDoublePtr pivot;
};

bool
getTransformKnobs(const NodePtr& node,
                  TransformKnobs* knobs)
{
    knobs->translate = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kSceneParamTranslate));
    knobs->rotate = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kSceneParamRotate));
    knobs->scale = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kSceneParamScale));
    knobs->uniformScale = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kSceneParamUniformScale));
    knobs->rotateOrder = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kSceneParamRotateOrder));
    // USDXformPrim and USDEditTransform name theirs alike.
    knobs->pivot = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kUSDEditTransformParamPivot));

    return knobs->translate && knobs->rotate && knobs->scale && knobs->uniformScale && knobs->rotateOrder;
}

// The transform values a node's knobs hold, or that a new USDEditTransform starts from.
struct TransformValues {
    GfVec3d translate = GfVec3d(0.);
    GfVec3d rotate = GfVec3d(0.);
    GfVec3d scale = GfVec3d(1.);
    double uniformScale = 1.;
    SceneRotateOrderEnum rotateOrder = eSceneRotateOrderXYZ;
    GfVec3d pivot = GfVec3d(0.);

    GfMatrix4d compose() const
    {
        return SceneNodeAuthoring::composeTransformMatrix(translate, rotate, scale * uniformScale, pivot, rotateOrder);
    }
};

TransformValues
readTransformValues(const TransformKnobs& knobs,
                    double frame)
{
    TransformValues values;

    for (int d = 0; d < 3; ++d) {
        values.translate[d] = knobs.translate->getValueAtTime(frame, d);
        values.rotate[d] = knobs.rotate->getValueAtTime(frame, d);
        values.scale[d] = knobs.scale->getValueAtTime(frame, d);
        values.pivot[d] = knobs.pivot ? knobs.pivot->getValueAtTime(frame, d) : 0.;
    }
    values.uniformScale = knobs.uniformScale->getValueAtTime(frame, 0);
    const int order = knobs.rotateOrder->getValue();
    if ((order >= (int)eSceneRotateOrderXYZ) && (order <= (int)eSceneRotateOrderZYX)) {
        values.rotateOrder = (SceneRotateOrderEnum)order;
    }

    return values;
}

/**
 * @brief The values whose compose() is matrix, about base's pivot, with base's uniform scale and
 * rotate order. The signs of the scale and the rotate values nearest base's are kept, as the
 * matrix does not tell them apart. False for a matrix that collapses an axis.
 **/
bool
decomposeTransform(const GfMatrix4d& matrix,
                   const TransformValues& base,
                   TransformValues* values)
{
    *values = base;
    if (std::abs(base.uniformScale) < 1e-12) {
        return false;
    }
    GfMatrix4d rotation(1.);
    for (int i = 0; i < 3; ++i) {
        const GfVec3d row(matrix[i][0], matrix[i][1], matrix[i][2]);
        const double length = row.GetLength();
        if (length < 1e-12) {
            return false;
        }
        const double sign = (base.scale[i] * base.uniformScale < 0.) ? -1. : 1.;
        const double scale = sign * length;
        for (int j = 0; j < 3; ++j) {
            rotation[i][j] = row[j] / scale;
        }
        values->scale[i] = scale / base.uniformScale;
    }
    values->rotate = SceneNodeAuthoring::decomposeRotationMatrix(rotation, base.rotateOrder, base.rotate);
    // compose() moves the origin to translate + pivot - pivot * A.
    values->translate = matrix.ExtractTranslation() - base.pivot + matrix.TransformDir(base.pivot);

    return true;
}

bool
changedValue(double oldValue,
             double newValue)
{
    return std::abs(newValue - oldValue) > 1e-9 * std::max(1., std::abs(oldValue));
}

// The edits that take knobs from base to values at frame.
void
makeTransformEdits(const TransformKnobs& knobs,
                   double frame,
                   const TransformValues& base,
                   const TransformValues& values,
                   std::vector<SceneKnobEdit>* edits)
{
    for (int d = 0; d < 3; ++d) {
        if (changedValue(base.translate[d], values.translate[d])) {
            edits->push_back(makeSceneKnobEdit(knobs.translate, d, frame, values.translate[d]));
        }
        if (changedValue(base.rotate[d], values.rotate[d])) {
            edits->push_back(makeSceneKnobEdit(knobs.rotate, d, frame, values.rotate[d]));
        }
        if (changedValue(base.scale[d], values.scale[d])) {
            edits->push_back(makeSceneKnobEdit(knobs.scale, d, frame, values.scale[d]));
        }
    }
    if (changedValue(base.uniformScale, values.uniformScale)) {
        edits->push_back(makeSceneKnobEdit(knobs.uniformScale, 0, frame, values.uniformScale));
    }
}

// The world delta of prim, one of drag's prims.
GfMatrix4d
getPrimDelta(const SceneTransformDrag& drag,
             const SceneTransformPrim* prim)
{
    const std::size_t i = prim - drag.prims.data();

    return (i < drag.primDeltas.size()) ? SceneTransformWidget::loadMatrix(drag.primDeltas[i].data()) : SceneTransformWidget::loadMatrix(drag.delta);
}

const SceneTransformOp*
findOp(const SceneTransformPrim& prim,
       const std::string& name)
{
    for (const SceneTransformOp& op : prim.ops) {
        if (op.name == name) {
            return &op;
        }
    }

    return nullptr;
}

/**
 * @brief The edits of node's transform knobs that move the result of its op, which space places
 * in the world, by the world delta: op' = op * space * delta * space^-1. uniformScale, the part of
 * delta that is a centre-box drag, goes to the uniform scale knob.
 **/
bool
makeOpEdits(const NodePtr& node,
            const GfMatrix4d& space,
            const GfMatrix4d& delta,
            double uniformScale,
            double frame,
            std::vector<SceneKnobEdit>* edits)
{
    TransformKnobs knobs;

    if (!getTransformKnobs(node, &knobs)) {
        return false;
    }
    const TransformValues base = readTransformValues(knobs, frame);
    // Decomposed about the scaled uniform scale, the three scales keep what they were.
    TransformValues scaled = base;
    scaled.uniformScale *= uniformScale;
    TransformValues values;
    if (!decomposeTransform(base.compose() * space * delta * space.GetInverse(), scaled, &values)) {
        return false;
    }
    makeTransformEdits(knobs, frame, base, values, edits);

    return true;
}

// The name of the first op the owner node authors on its prim.
std::string
getOwnerOpName(const NodePtr& owner)
{
    // USDXformPrim authors one matrix op; the other owners translate, rotate and scale ops.
    return dynamic_cast<SceneReparentNode*>(owner->getEffectInstance().get()) ? UsdGeomXformOp::GetOpName(UsdGeomXformOp::TypeTransform).GetString() : UsdGeomXformOp::GetOpName(UsdGeomXformOp::TypeTranslate).GetString();
}

USDEditTransform*
toEditTransform(const NodePtr& node)
{
    return node ? dynamic_cast<USDEditTransform*>(node->getEffectInstance().get()) : nullptr;
}

// As a double-click on the node does: the next drag finds it as the node whose panel is open.
void
openSettingsPanel(const NodePtr& node)
{
    NodeGuiPtr nodeGui = node ? std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()) : NodeGuiPtr();
    NodeGraph* graph = nodeGui ? nodeGui->getDagGui() : nullptr;
    if (!graph) {
        return;
    }
    nodeGui->setVisibleSettingsPanel(true);
    if (Gui* gui = graph->getGui()) {
        gui->putSettingsPanelFirst(nodeGui->getSettingPanel());
    }
}

// Whether the USDEditTransform node matches exactly the prims.
bool
matchesExactly(const NodePtr& node,
               const std::vector<const SceneTransformPrim*>& prims)
{
    USDEditTransform* edit = toEditTransform(node);
    if (!edit) {
        return false;
    }
    std::vector<std::string> matched, opNames;
    edit->getMatchedPrims(&matched, &opNames);
    std::set<std::string> selected;
    for (const SceneTransformPrim* prim : prims) {
        selected.insert(prim->path);
    }

    return selected == std::set<std::string>(matched.begin(), matched.end());
}

std::string
joinPaths(const std::vector<std::string>& paths)
{
    std::string joined;

    for (const std::string& path : paths) {
        if (!joined.empty()) {
            joined += ' ';
        }
        joined += path;
    }

    return joined;
}

std::array<double, 16>
toArray16(const GfMatrix4d& matrix)
{
    std::array<double, 16> values;

    SceneTransformWidget::storeMatrix(matrix, values.data());

    return values;
}

// The change of an op's matrix that moves its result, which space places in the world, by delta.
GfMatrix4d
getOpChange(const GfMatrix4d& space,
            const GfMatrix4d& delta)
{
    return space * delta * space.GetInverse();
}

bool
sameMatrix(const GfMatrix4d& a,
           const GfMatrix4d& b)
{
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            if (std::abs(a[i][j] - b[i][j]) > 1e-9 * std::max(1., std::max(std::abs(a[i][j]), std::abs(b[i][j])))) {
                return false;
            }
        }
    }

    return true;
}

/**
 * @brief Whether the drag's own per-prim deltas move changes (the op change of each prim, in the
 * prim's order) by amounts one shared transform cannot hold. A drag without per-prim deltas
 * never does: its one delta goes to the shared transform as it always has.
 **/
bool
needsPrimTransforms(const SceneTransformDrag& drag,
                    const std::vector<GfMatrix4d>& changes)
{
    if (drag.primDeltas.empty()) {
        return false;
    }
    for (std::size_t i = 1; i < changes.size(); ++i) {
        if (!sameMatrix(changes[0], changes[i])) {
            return true;
        }
    }

    return false;
}

/**
 * @brief The edits of an existing USDEditTransform for prims, the current one last. Its shared
 * transform applies to every prim it matches without a Prim Transforms entry, in each prim's own
 * frame, so the last such prim's delta is taken in the space of its op; a prim it does not match
 * yet gets the op appended last, in the prim's own frame. A prim with a Prim Transforms entry
 * takes its own delta on that entry, after what the entry gives its op, so a static entry moves
 * at every frame and a keyed one at the drag's frame. When the drag moves the prims' ops by
 * different amounts, or when an entry follows the shared values, every dragged prim gets an
 * entry, so one node holds them all. Prims the pattern misses are added to it.
 **/
bool
editExistingNode(const NodePtr& node,
                 const std::vector<const SceneTransformPrim*>& prims,
                 const SceneTransformDrag& drag,
                 UndoHistory* history,
                 const QString& text)
{
    const double frame = drag.frame;
    USDEditTransform* edit = toEditTransform(node);

    if (!edit || prims.empty()) {
        return false;
    }
    std::vector<std::string> matched, opNames;
    edit->getMatchedPrims(&matched, &opNames);
    const bool replace = edit->getMode() == USDEditTransform::eModeReplace;
    KnobStringPtr tableKnob = edit->getPrimTransformsKnob();
    const std::string tableBefore = tableKnob ? tableKnob->getValue() : std::string();
    std::vector<USDEditTransform::PrimTransform> table = USDEditTransform::decodePrimTransforms(tableBefore);
    std::unordered_map<std::string, std::size_t> tableIndex = USDEditTransform::indexPrimTransforms(table);
    std::unordered_map<std::string, std::size_t> matchedIndex;
    matchedIndex.reserve(matched.size());
    for (std::size_t i = 0; i < matched.size(); ++i) {
        matchedIndex.emplace(matched[i], i);
    }

    // Each prim's op space and the change of its op the drag makes.
    std::vector<GfMatrix4d> spaces, changes;
    std::vector<char> hasEntry, hasOp;
    std::vector<std::string> missing;
    for (const SceneTransformPrim* prim : prims) {
        const auto it = matchedIndex.find(prim->path);
        const SceneTransformOp* op = (it == matchedIndex.end()) ? nullptr : findOp(*prim, opNames[it->second]);
        if (it == matchedIndex.end()) {
            missing.push_back(prim->path);
        }
        // A new op goes last: after the prim's ops, or after a reset that drops them and the
        // parent transform.
        const GfMatrix4d space = op ? SceneTransformWidget::loadMatrix(op->space) : replace ? GfMatrix4d(1.)
                                                                                            : SceneTransformWidget::loadMatrix(prim->world);
        spaces.push_back(space);
        changes.push_back(getOpChange(space, getPrimDelta(drag, prim)));
        hasEntry.push_back(tableIndex.count(prim->path) ? 1 : 0);
        hasOp.push_back(op ? 1 : 0);
    }
    std::vector<GfMatrix4d> sharedChanges;
    for (std::size_t i = 0; i < prims.size(); ++i) {
        if (!hasEntry[i]) {
            sharedChanges.push_back(changes[i]);
        }
    }
    // A relative entry follows the shared values, so changing them would move its prim too; the
    // dragged prims then get entries of their own instead.
    const bool followed = std::any_of(table.begin(), table.end(), [](const USDEditTransform::PrimTransform& entry) {
        return entry.relative;
    });
    const bool perPrim = needsPrimTransforms(drag, sharedChanges) || (followed && !sharedChanges.empty());

    std::vector<SceneKnobEdit> edits;
    const SceneTransformPrim* reference = nullptr;
    GfMatrix4d space(1.);
    bool shared = false;
    bool tableChanged = false;
    for (std::size_t i = 0; i < prims.size(); ++i) {
        if (hasEntry[i] || perPrim) {
            tableChanged = true;
            const auto known = tableIndex.find(prims[i]->path);
            USDEditTransform::PrimTransform* entry = (known == tableIndex.end()) ? nullptr : &table[known->second];
            if (!entry) {
                if (hasOp[i]) {
                    table.push_back(edit->seedPrimTransform(prims[i]->path, frame));
                } else {
                    // A prim the node does not move yet: in Replace mode its world matrix keeps it
                    // in place under the reset.
                    USDEditTransform::PrimTransform seed;
                    seed.path = prims[i]->path;
                    USDEditTransform::setPrimTransformKey(&seed, frame, toArray16(replace ? SceneTransformWidget::loadMatrix(prims[i]->world) : GfMatrix4d(1.)));
                    table.push_back(seed);
                }
                tableIndex.emplace(prims[i]->path, table.size() - 1);
                entry = &table.back();
            }
            const GfMatrix4d current = SceneTransformWidget::loadMatrix(USDEditTransform::evaluatePrimTransform(*entry, frame).data());
            USDEditTransform::setPrimTransformKey(entry, frame, toArray16(current * changes[i]));
            continue;
        }
        shared = true;
        if (hasOp[i]) {
            reference = prims[i];
            space = spaces[i];
        } else if (!reference) {
            space = SceneTransformWidget::loadMatrix(prims[i]->world);
        }
    }
    if (shared) {
        const SceneTransformPrim* deltaPrim = reference;
        for (std::size_t i = prims.size(); !deltaPrim && (i > 0); --i) {
            if (!hasEntry[i - 1]) {
                deltaPrim = prims[i - 1];
            }
        }
        if (!makeOpEdits(node, space, getPrimDelta(drag, deltaPrim), drag.uniformScale, frame, &edits)) {
            return false;
        }
    }
    std::vector<SceneStringEdit> strings;
    if (!missing.empty()) {
        KnobStringPtr pattern = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUSDEditTransformParamPrimPattern));
        if (pattern) {
            SceneStringEdit s;
            s.knob = pattern;
            s.oldValue = pattern->getValue();
            s.newValue = s.oldValue.empty() ? joinPaths(missing) : s.oldValue + ' ' + joinPaths(missing);
            strings.push_back(s);
        }
    }
    // Re-encoded only when an entry moved, so a drag of the shared transform alone leaves the
    // table's text as it was.
    const std::string tableAfter = tableChanged ? USDEditTransform::encodePrimTransforms(table) : tableBefore;
    if (tableKnob && (tableAfter != tableBefore)) {
        SceneStringEdit s;
        s.knob = tableKnob;
        s.oldValue = tableBefore;
        s.newValue = tableAfter;
        strings.push_back(s);
    }
    if (edits.empty() && strings.empty()) {
        return false;
    }
    applyEdits(node, frame, edits, strings, history, text);

    return true;
} // editExistingNode

/**
 * @brief Inserts a USDEditTransform after viewed, its pattern naming prims (the current one
 * last), set to move them by drag: its op goes last in each prim's op order, so in the last
 * prim's frame W it is W * delta * W^-1, about the widget's pivot. When the drag's per-prim
 * deltas make different ops, the shared transform is left at rest and each prim gets its own
 * W * delta * W^-1 as a Prim Transforms entry.
 **/
NodePtr
createEditNode(const NodePtr& viewed,
               const std::vector<const SceneTransformPrim*>& prims,
               const SceneTransformDrag& drag)
{
    const GfVec3d pivotWorld(drag.pivot[0], drag.pivot[1], drag.pivot[2]);
    AppInstancePtr app = viewed ? viewed->getApp() : AppInstancePtr();

    if (!app || prims.empty()) {
        return NodePtr();
    }
    const GfMatrix4d world = SceneTransformWidget::loadMatrix(prims.back()->world);
    const GfMatrix4d worldInverse = world.GetInverse();
    TransformValues base;
    base.pivot = worldInverse.Transform(pivotWorld);
    base.uniformScale = drag.uniformScale;
    TransformValues values;
    if (!decomposeTransform(world * getPrimDelta(drag, prims.back()) * worldInverse, base, &values)) {
        return NodePtr();
    }
    std::vector<std::string> paths;
    std::vector<GfMatrix4d> primChanges;
    for (const SceneTransformPrim* prim : prims) {
        paths.push_back(prim->path);
        primChanges.push_back(getOpChange(SceneTransformWidget::loadMatrix(prim->world), getPrimDelta(drag, prim)));
    }
    std::vector<USDEditTransform::PrimTransform> table;
    if (needsPrimTransforms(drag, primChanges)) {
        values = TransformValues();
        values.pivot = base.pivot;
        for (std::size_t i = 0; i < prims.size(); ++i) {
            USDEditTransform::PrimTransform entry;
            entry.path = prims[i]->path;
            USDEditTransform::setPrimTransformKey(&entry, drag.frame, toArray16(primChanges[i]));
            table.push_back(entry);
        }
    }

    CreateNodeArgs args(PLUGINID_NATRON_USDEDITTRANSFORM, viewed->getGroup());
    double x = 0., y = 0.;
    viewed->getPosition(&x, &y);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, x, 0);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, y + 100., 1);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.addParamDefaultValue<std::string>(kUSDEditTransformParamPrimPattern, joinPaths(paths));
    args.addParamDefaultValueN<double>(kSceneParamTranslate, std::vector<double> { values.translate[0], values.translate[1], values.translate[2] });
    args.addParamDefaultValueN<double>(kSceneParamRotate, std::vector<double> { values.rotate[0], values.rotate[1], values.rotate[2] });
    args.addParamDefaultValueN<double>(kSceneParamScale, std::vector<double> { values.scale[0], values.scale[1], values.scale[2] });
    args.addParamDefaultValue<double>(kSceneParamUniformScale, values.uniformScale);
    args.addParamDefaultValueN<double>(kUSDEditTransformParamPivot, std::vector<double> { base.pivot[0], base.pivot[1], base.pivot[2] });
    if (!table.empty()) {
        args.addParamDefaultValue<std::string>(kUSDEditTransformParamPrimTransforms, USDEditTransform::encodePrimTransforms(table));
    }
    NodePtr node = app->createNode(args);
    if (!node) {
        return NodePtr();
    }

    // Takes viewed's place in every input it fed, the viewer's included.
    std::vector<ReconnectInputsCommand::InputChange> changes;
    for (const NodeWPtr& outputW : viewed->getOutputs()) {
        NodePtr output = outputW.lock();
        if (!output || (output == node)) {
            continue;
        }
        const int inputs = output->getNInputs();
        for (int i = 0; i < inputs; ++i) {
            if (output->getInput(i) == viewed) {
                changes.push_back(ReconnectInputsCommand::InputChange { output, i, viewed, node });
            }
        }
    }
    changes.push_back(ReconnectInputsCommand::InputChange { node, 0, NodeWPtr(), viewed });
    for (const ReconnectInputsCommand::InputChange& change : changes) {
        ignore_result(change.node.lock()->replaceInput(change.after.lock(), change.inputNb));
    }
    NodeCollectionPtr group = viewed->getGroup();
    NodeGraph* graph = group ? dynamic_cast<NodeGraph*>(group->getNodeGraph()) : nullptr;
    if (graph) {
        UndoScope scope;
        scope.touchNode(node);
        scope.touchNode(viewed);
        // The connections are made, so the command's first redo does nothing.
        graph->pushUndoCommand(new ReconnectInputsCommand(graph, changes), scope);
    }
    openSettingsPanel(node);

    return node;
} // createEditNode

// A Replace-mode USDEditTransform discards every transform authored upstream of it on the prims
// it matches, so for those prims it is the only node whose writes show.
bool
replacesTransformOf(const NodePtr& node,
                    const std::string& primPath,
                    const SceneEvaluationContext& context)
{
    USDEditTransform* edit = toEditTransform(node);

    return edit && (edit->getMode() == USDEditTransform::eModeReplace) && edit->transformsPrim(primPath, context);
}

NodePtr
findOwner(const NodePtr& node,
          const std::string& primPath,
          const SceneEvaluationContext& context,
          std::set<Node*>* visited)
{
    if (!node || primPath.empty() || !visited->insert(node.get()).second) {
        return NodePtr();
    }
    std::string inputPath = primPath;
    int inputs = node->getNInputs();
    if (!node->isNodeDisabled()) {
        if (replacesTransformOf(node, primPath, context)) {
            return node;
        }
        TransformKnobs knobs;
        const bool hasTransform = getTransformKnobs(node, &knobs) && !toEditTransform(node);
        const SceneReparentNode* reparent = dynamic_cast<const SceneReparentNode*>(node->getEffectInstance().get());
        const std::string own = reparent ? reparent->getDefinedPrimPath() : primPathOf(node);
        if (hasTransform && (own == primPath)) {
            return node;
        }
        if (reparent) {
            inputPath = reparent->mapToInputPath(primPath);
            if (inputPath.empty()) {
                return NodePtr();
            }
            if (reparent->isWrapping()) {
                inputs = std::min(inputs, 1);
            }
        }
    }
    const EffectInstancePtr effect = node->getEffectInstance();
    for (int i = 0; i < inputs; ++i) {
        // Each input is asked in the context its evaluation stored its result under.
        SceneEvaluationContext inputContext = context;
        if (effect) {
            try {
                inputContext = effect->getEvaluatedSceneInputContext(i, context, effect->getCurrentTime(), ViewIdx(0));
            } catch (...) {
                inputContext = context;
            }
        }
        NodePtr found = findOwner(node->getInput(i), inputPath, inputContext, visited);
        if (found) {
            return found;
        }
    }

    return NodePtr();
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

SceneKnobEdit
makeSceneKnobEdit(const KnobDoublePtr& knob,
                  int dimension,
                  double frame,
                  double value)
{
    SceneKnobEdit edit;

    edit.knob = knob;
    edit.dimension = dimension;
    edit.oldValue = knob->getValueAtTime(frame, dimension);
    edit.newValue = value;
    edit.animated = knob->isAnimated(dimension);
    edit.hadKey = edit.animated && (knob->getKeyFrameIndex(ViewSpec::current(), dimension, frame) >= 0);

    return edit;
}

bool
makeSceneOpEdits(const NodePtr& node,
                 const double space[16],
                 const double delta[16],
                 double uniformScale,
                 double frame,
                 std::vector<SceneKnobEdit>* edits)
{
    return makeOpEdits(node, SceneTransformWidget::loadMatrix(space), SceneTransformWidget::loadMatrix(delta), uniformScale, frame, edits);
}

void
applySceneKnobEdits(const NodePtr& node,
                    double frame,
                    const std::vector<SceneKnobEdit>& edits,
                    UndoHistory* history,
                    const QString& text)
{
    applyEdits(node, frame, edits, std::vector<SceneStringEdit>(), history, text);
}

void
restoreSceneKnobEdits(const NodePtr& node,
                      double frame,
                      const std::vector<SceneKnobEdit>& edits)
{
    SceneKnobEditCommand::write(node, frame, edits, std::vector<SceneStringEdit>(), true);
}

void
applySceneStringEdit(const NodePtr& node,
                     const KnobStringPtr& knob,
                     const std::string& oldValue,
                     const std::string& newValue,
                     UndoHistory* history,
                     const QString& text)
{
    if (!knob) {
        return;
    }
    SceneStringEdit edit;
    edit.knob = knob;
    edit.oldValue = oldValue;
    edit.newValue = newValue;
    applyEdits(node, 0., std::vector<SceneKnobEdit>(), { edit }, history, text);
}

NodePtr
findSceneTransformOwner(const NodePtr& viewed,
                        const std::string& primPath,
                        const SceneEvaluationContext& context)
{
    std::set<Node*> visited;

    return findOwner(viewed, primPath, context, &visited);
}

bool
geoTransformGroupMatches(const NodePtr& node,
                         const GeoDetail* detail,
                         const GeoComponentSelection& selection)
{
    KnobStringPtr groupKnob = node ? std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kGeoTransformParamGroup)) : KnobStringPtr();
    KnobChoicePtr typeKnob = node ? std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoTransformParamGroupType)) : KnobChoicePtr();
    if (!groupKnob || !typeKnob) {
        return false;
    }
    const QString group = QString::fromStdString(groupKnob->getValue()).trimmed();
    if (group.isEmpty()) {
        return true;
    }
    std::string pattern, typeId;
    if (!detail || !SceneSelectionActions::groupFromComponents(GeoTransform::kNodeSpec, *detail, selection, &pattern, &typeId)) {
        return false;
    }
    GeoComponentEnum type = eGeoComponentPoints;
    if (typeId == "edges") {
        type = eGeoComponentEdges;
    } else if (typeId == "primitives") {
        type = eGeoComponentPrimitives;
    }
    GeoSelectionClassEnum explicitClass = eGeoSelectionClassPoints;
    if (geoSelectionClassFromId(typeKnob->getEntry(typeKnob->getValue()).id, &explicitClass)) {
        type = explicitClass == eGeoSelectionClassEdges     ? eGeoComponentEdges
            : explicitClass == eGeoSelectionClassPrimitives ? eGeoComponentPrimitives
                                                            : eGeoComponentPoints;
    }
    GeoComponentSelection grouped;
    std::string error;
    if (!SceneViewport::componentSelectionFromPattern(*detail, type, group.toStdString(), &grouped, &error)) {
        return false;
    }
    GeoComponentSelection carried = SceneViewport::convertedComponentSelection(*detail, selection, type);
    grouped.normalize();
    carried.normalize();

    return !carried.empty() && (grouped == carried);
}

NodePtr
findGeoHandleOwner(const NodePtr& viewed,
                   const GeoDetail* detail,
                   const GeoComponentSelection& selection)
{
    // Only the chain that leads straight to the viewed node is searched. Past a node with two or
    // more geometry inputs the picked indices could come from any of them, so the search stops
    // there rather than move another branch's geometry.
    std::set<Node*> visited;
    NodePtr node = viewed;
    while (node && visited.insert(node.get()).second) {
        if ((node->getPluginID() == PLUGINID_NATRON_GEOTRANSFORM) && !node->isNodeDisabled() && geoTransformGroupMatches(node, detail, selection)) {
            return node;
        }
        NodePtr next;
        const int inputs = node->getNInputs();
        for (int i = 0; i < inputs; ++i) {
            NodePtr input = node->getInput(i);
            EffectInstancePtr effect = input ? input->getEffectInstance() : EffectInstancePtr();
            if (!effect || !effect->producesGeometryData()) {
                continue;
            }
            if (next) {
                return NodePtr();
            }
            next = input;
        }
        node = next;
    }

    return NodePtr();
}

NodePtr
createGeoTransformAfter(const NodePtr& viewed,
                        const GeoDetail* detail,
                        const GeoComponentSelection& selection,
                        const std::array<double, 3>& pivot)
{
    AppInstancePtr app = viewed ? viewed->getApp() : AppInstancePtr();
    if (!app) {
        return NodePtr();
    }
    CreateNodeArgs args(PLUGINID_NATRON_GEOTRANSFORM, viewed->getGroup());
    double x = 0., y = 0.;
    viewed->getPosition(&x, &y);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, x, 0);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, y + 100., 1);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    std::string pattern, typeId;
    if (detail && SceneSelectionActions::groupFromComponents(GeoTransform::kNodeSpec, *detail, selection, &pattern, &typeId)) {
        const std::vector<GeoSelectionClassEnum>& classes = GeoTransform::groupRules().classes;
        GeoSelectionClassEnum cls = eGeoSelectionClassPoints;
        geoSelectionClassFromId(typeId, &cls);
        const int type = int(std::find(classes.begin(), classes.end(), cls) - classes.begin());
        args.addParamDefaultValue<std::string>(kGeoTransformParamGroup, pattern);
        args.addParamDefaultValue<int>(kGeoTransformParamGroupType, type);
    }
    args.addParamDefaultValueN<double>(kGeoTransformParamPivot, std::vector<double> { pivot[0], pivot[1], pivot[2] });
    NodePtr node = app->createNode(args);
    if (!node) {
        return NodePtr();
    }
    SceneSelectionActions::insertNodeAfter(viewed, node, eDataKindGeometry, true);
    openSettingsPanel(node);

    return node;
}

SceneTransformPolicyTarget::SceneTransformPolicyTarget(const Context& context)
    : _context(context)
{
}

bool
SceneTransformPolicyTarget::commit(const SceneTransformDrag& drag)
{
    NodePtr viewed = _context.viewedNode ? _context.viewedNode() : NodePtr();

    if (!viewed || drag.prims.empty()) {
        return false;
    }
    const SceneEvaluationContext evaluation = _context.evaluationContext ? _context.evaluationContext() : SceneEvaluationContext();
    UndoHistory* history = _context.undoHistory ? _context.undoHistory() : nullptr;
    const Settings::Viewer3DTransformTargetEnum policy = appPTR->getCurrentSettings()->getViewer3DTransformTarget();
    const QString text = QObject::tr("Move %1").arg(QString::fromStdString(drag.prims.back().path));

    if (history) {
        history->openStep(text);
    }
    bool written = false;
    std::vector<const SceneTransformPrim*> rest;
    for (const SceneTransformPrim& prim : drag.prims) {
        rest.push_back(&prim);
    }

    switch (policy) {
    case Settings::eViewer3DTransformTargetOwner: {
        std::vector<const SceneTransformPrim*> unowned;
        std::vector<std::pair<NodePtr, std::vector<const SceneTransformPrim*>>> replacing;
        for (const SceneTransformPrim* prim : rest) {
            NodePtr owner = findSceneTransformOwner(viewed, prim->path, evaluation);
            if (toEditTransform(owner)) {
                std::size_t i = 0;
                while ((i < replacing.size()) && (replacing[i].first != owner)) {
                    ++i;
                }
                if (i == replacing.size()) {
                    replacing.emplace_back(owner, std::vector<const SceneTransformPrim*>());
                }
                replacing[i].second.push_back(prim);
                continue;
            }
            const SceneTransformOp* op = owner ? findOp(*prim, getOwnerOpName(owner)) : nullptr;
            std::vector<SceneKnobEdit> edits;
            if (op && makeOpEdits(owner, SceneTransformWidget::loadMatrix(op->space), getPrimDelta(drag, prim), drag.uniformScale, drag.frame, &edits)) {
                applySceneKnobEdits(owner, drag.frame, edits, history, text);
                written = written || !edits.empty();
            } else {
                unowned.push_back(prim);
            }
        }
        for (const std::pair<NodePtr, std::vector<const SceneTransformPrim*>>& group : replacing) {
            if (editExistingNode(group.first, group.second, drag, history, text)) {
                written = true;
            }
        }
        rest.clear();
        // Then the open USDEditTransform, for the prims it already moves.
        NodePtr open = _context.openEditNode ? _context.openEditNode() : NodePtr();
        if (USDEditTransform* edit = toEditTransform(open)) {
            std::vector<std::string> matched, opNames;
            edit->getMatchedPrims(&matched, &opNames);
            std::vector<const SceneTransformPrim*> targeted;
            for (const SceneTransformPrim* prim : unowned) {
                if (std::find(matched.begin(), matched.end(), prim->path) != matched.end()) {
                    targeted.push_back(prim);
                } else {
                    rest.push_back(prim);
                }
            }
            if (!targeted.empty() && editExistingNode(open, targeted, drag, history, text)) {
                written = true;
            }
        } else {
            rest = unowned;
        }
        break;
    }
    case Settings::eViewer3DTransformTargetOpenEdit: {
        NodePtr open = _context.openEditNode ? _context.openEditNode() : NodePtr();
        if (toEditTransform(open)) {
            written = editExistingNode(open, rest, drag, history, text);
            rest.clear();
        }
        break;
    }
    case Settings::eViewer3DTransformTargetAlwaysEdit: {
        // A new node per edit, but a node already moving exactly these prims, the one whose
        // panel is open (as the drag that made it leaves it) or the viewed one, is that edit.
        NodePtr open = _context.openEditNode ? _context.openEditNode() : NodePtr();
        const NodePtr reused = matchesExactly(open, rest) ? open : matchesExactly(viewed, rest) ? viewed
                                                                                                : NodePtr();
        if (reused) {
            written = editExistingNode(reused, rest, drag, history, text);
            rest.clear();
        }
        break;
    }
    }

    if (!rest.empty() && createEditNode(viewed, rest, drag)) {
        written = true;
    }
    if (history) {
        history->closeStep();
    }

    return written;
} // SceneTransformPolicyTarget::commit

std::vector<SceneTransformPolicyTarget::Placer>
SceneTransformPolicyTarget::resolvePlacers(const SceneTransformDrag& drag) const
{
    std::vector<Placer> placers;
    NodePtr viewed = _context.viewedNode ? _context.viewedNode() : NodePtr();

    if (!viewed) {
        return placers;
    }
    const SceneEvaluationContext evaluation = _context.evaluationContext ? _context.evaluationContext() : SceneEvaluationContext();
    const Settings::Viewer3DTransformTargetEnum policy = appPTR->getCurrentSettings()->getViewer3DTransformTarget();
    NodePtr open = _context.openEditNode ? _context.openEditNode() : NodePtr();
    if (!toEditTransform(open)) {
        open.reset();
    }
    // A USDEditTransform names the op it authors on each prim it matches.
    const auto editOpName = [](const NodePtr& node, const std::string& path, std::string* opName) {
        std::vector<std::string> matched, opNames;
        toEditTransform(node)->getMatchedPrims(&matched, &opNames);
        const std::vector<std::string>::const_iterator it = std::find(matched.begin(), matched.end(), path);
        if (it == matched.end()) {
            return false;
        }
        *opName = opNames[it - matched.begin()];

        return true;
    };

    // commit() reuses the open or viewed USDEditTransform only for exactly the prims it matches,
    // and otherwise inserts a new one, which has nothing to key yet.
    NodePtr reused;
    if (policy == Settings::eViewer3DTransformTargetAlwaysEdit) {
        std::vector<const SceneTransformPrim*> prims;
        for (const SceneTransformPrim& prim : drag.prims) {
            prims.push_back(&prim);
        }
        reused = matchesExactly(open, prims) ? open : matchesExactly(viewed, prims) ? viewed
                                                                                    : NodePtr();
    }

    for (const SceneTransformPrim& prim : drag.prims) {
        Placer placer;
        placer.primPath = prim.path;
        switch (policy) {
        case Settings::eViewer3DTransformTargetOwner: {
            NodePtr owner = findSceneTransformOwner(viewed, prim.path, evaluation);
            if (toEditTransform(owner)) {
                if (editOpName(owner, prim.path, &placer.opName)) {
                    placer.node = owner;
                }
            } else if (owner && findOp(prim, getOwnerOpName(owner))) {
                placer.node = owner;
                placer.opName = getOwnerOpName(owner);
            } else if (open && editOpName(open, prim.path, &placer.opName)) {
                placer.node = open;
            }
            break;
        }
        case Settings::eViewer3DTransformTargetOpenEdit:
            // commit() writes the open node for every prim, adding those it misses to its pattern.
            if (open) {
                placer.node = open;
                editOpName(open, prim.path, &placer.opName);
            }
            break;
        case Settings::eViewer3DTransformTargetAlwaysEdit:
            if (reused && editOpName(reused, prim.path, &placer.opName)) {
                placer.node = reused;
            }
            break;
        }
        const SceneTransformOp* op = placer.node ? findOp(prim, placer.opName) : nullptr;
        if (op) {
            std::copy(op->space, op->space + 16, placer.space);
            placer.hasSpace = true;
        }
        placers.push_back(placer);
    }

    return placers;
} // SceneTransformPolicyTarget::resolvePlacers

std::vector<SceneTransformPolicyTarget::Placer>
SceneTransformPolicyTarget::findPlacers(const SceneTransformDrag& drag) const
{
    std::vector<Placer> placers;

    for (const Placer& placer : resolvePlacers(drag)) {
        if (!placer.node) {
            continue;
        }
        // A node placing several prims is written once, for the last of them: the current prim.
        std::size_t i = 0;
        while ((i < placers.size()) && (placers[i].node != placer.node)) {
            ++i;
        }
        if (i == placers.size()) {
            placers.push_back(placer);
        } else if (placer.hasSpace || !placers[i].hasSpace) {
            placers[i] = placer;
        }
    }

    return placers;
} // SceneTransformPolicyTarget::findPlacers

NodePtr
SceneTransformPolicyTarget::findPivotOwner(const SceneTransformDrag& drag,
                                           bool* hasKnob,
                                           double knobPivot[3]) const
{
    *hasKnob = false;
    const std::vector<Placer> placers = resolvePlacers(drag);
    if (placers.empty()) {
        return NodePtr();
    }
    const Placer& placer = placers.back();
    if (!placer.node) {
        return _context.viewedNode ? _context.viewedNode() : NodePtr();
    }
    TransformKnobs knobs;
    if (placer.hasSpace && getTransformKnobs(placer.node, &knobs) && knobs.pivot) {
        const TransformValues values = readTransformValues(knobs, drag.frame);
        // The inverse of commitPivot(): the op takes its pivot p to matrix(p), which its space
        // places in the world.
        const GfVec3d world = SceneTransformWidget::loadMatrix(placer.space).Transform(values.compose().Transform(values.pivot));
        for (int i = 0; i < 3; ++i) {
            knobPivot[i] = world[i];
        }
        *hasKnob = true;
    }

    return placer.node;
}

bool
SceneTransformPolicyTarget::commitPivot(const SceneTransformDrag& drag)
{
    UndoHistory* history = _context.undoHistory ? _context.undoHistory() : nullptr;
    const GfVec3d pivotWorld(drag.pivot[0], drag.pivot[1], drag.pivot[2]);
    const QString text = drag.prims.empty() ? QString() : QObject::tr("Move Pivot of %1").arg(QString::fromStdString(drag.prims.back().path));
    bool written = false;

    if (history) {
        history->openStep(text);
    }
    for (const Placer& placer : findPlacers(drag)) {
        TransformKnobs knobs;
        if (!placer.hasSpace || !getTransformKnobs(placer.node, &knobs) || !knobs.pivot) {
            continue;
        }
        const TransformValues base = readTransformValues(knobs, drag.frame);
        const GfMatrix4d matrix = base.compose();
        // The op takes its pivot p to p + translate = matrix(p), which its space places in the
        // world; the new p is the one matrix takes to where the pivot was moved.
        const GfVec3d pivot = matrix.GetInverse().Transform(SceneTransformWidget::loadMatrix(placer.space).GetInverse().Transform(pivotWorld));
        TransformValues moved = base;
        moved.pivot = pivot;
        TransformValues values;
        if (!decomposeTransform(matrix, moved, &values)) {
            continue;
        }
        std::vector<SceneKnobEdit> edits;
        for (int d = 0; d < 3; ++d) {
            if (changedValue(base.translate[d], values.translate[d])) {
                edits.push_back(makeSceneKnobEdit(knobs.translate, d, drag.frame, values.translate[d]));
            }
            if (changedValue(base.pivot[d], pivot[d])) {
                edits.push_back(makeSceneKnobEdit(knobs.pivot, d, drag.frame, pivot[d]));
            }
        }
        if (!edits.empty()) {
            applySceneKnobEdits(placer.node, drag.frame, edits, history, text);
            written = true;
        }
    }
    if (history) {
        history->closeStep();
    }

    return written;
} // SceneTransformPolicyTarget::commitPivot

bool
SceneTransformPolicyTarget::keyTransforms(const SceneTransformDrag& drag)
{
    UndoHistory* history = _context.undoHistory ? _context.undoHistory() : nullptr;
    const QString text = drag.prims.empty() ? QString() : QObject::tr("Key Transform of %1").arg(QString::fromStdString(drag.prims.back().path));
    bool found = false;

    if (history) {
        history->openStep(text);
    }
    const std::vector<Placer> placed = resolvePlacers(drag);
    for (const Placer& placer : findPlacers(drag)) {
        TransformKnobs knobs;
        if (!getTransformKnobs(placer.node, &knobs)) {
            continue;
        }
        std::vector<SceneStringEdit> strings;
        USDEditTransform* editNode = toEditTransform(placer.node);
        KnobStringPtr tableKnob = editNode ? editNode->getPrimTransformsKnob() : KnobStringPtr();
        if (tableKnob) {
            // The node's entries for the dragged prims are keyed as its knobs are.
            const std::string before = tableKnob->getValue();
            std::vector<USDEditTransform::PrimTransform> table = USDEditTransform::decodePrimTransforms(before);
            const std::unordered_map<std::string, std::size_t> tableIndex = USDEditTransform::indexPrimTransforms(table);
            bool keyed = false;
            for (const Placer& dragged : placed) {
                if (dragged.node != placer.node) {
                    continue;
                }
                const auto known = tableIndex.find(dragged.primPath);
                if (known == tableIndex.end()) {
                    continue;
                }
                USDEditTransform::PrimTransform* entry = &table[known->second];
                const USDEditTransform::Matrix16 matrix = USDEditTransform::evaluatePrimTransform(*entry, drag.frame);
                if (!entry->animated) {
                    entry->animated = true;
                    entry->keys.clear();
                }
                USDEditTransform::setPrimTransformKey(entry, drag.frame, matrix);
                keyed = true;
            }
            const std::string after = keyed ? USDEditTransform::encodePrimTransforms(table) : before;
            if (after != before) {
                SceneStringEdit s;
                s.knob = tableKnob;
                s.oldValue = before;
                s.newValue = after;
                strings.push_back(s);
            }
        }
        std::vector<SceneKnobEdit> edits;
        for (const KnobDoublePtr& knob : { knobs.translate, knobs.rotate, knobs.scale, knobs.uniformScale }) {
            // Public on the knob interface only.
            const KnobIPtr base = knob;
            if (!base->canAnimate() || !base->isAnimationEnabled()) {
                continue;
            }
            for (int d = 0; d < knob->getDimension(); ++d) {
                // Written as animated, so the write keys the value it already has; the undo then
                // removes a key that was not there before.
                SceneKnobEdit edit = makeSceneKnobEdit(knob, d, drag.frame, knob->getValueAtTime(drag.frame, d));
                edit.animated = true;
                edit.hadKey = knob->isAnimated(d) && (knob->getKeyFrameIndex(ViewSpec::current(), d, drag.frame) >= 0);
                edits.push_back(edit);
            }
        }
        if (edits.empty() && strings.empty()) {
            continue;
        }
        found = true;
        applyEdits(placer.node, drag.frame, edits, strings, history, text);
    }
    if (history) {
        history->closeStep();
    }

    return found;
} // SceneTransformPolicyTarget::keyTransforms

NATRON_NAMESPACE_EXIT
