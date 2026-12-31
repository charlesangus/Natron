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

#include "VectorFollowLayer.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/KnobTypes.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExport.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportFlag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShapeTarget.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RotoContextPrivate.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoUndoCommand.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const int kMatrixSize = 9;
const char* const kTranslateCurve = "translate_";
const char* const kMatrixCurve = "extraMatrix_";
const double kNetworkOffsetX = 200.;
const double kNodeGapX = 80.;
const double kNodeGapY = 40.;
const double kFallbackNodeWidth = 120.;
const double kFallbackNodeHeight = 60.;

enum class CurveRole {
    None,
    Point,
    Feather,
    Translate,
    Matrix,
};

struct CurveTarget {
    CurveRole role = CurveRole::None;
    int index = 0;
    int component = 0;
    // For a point or feather curve, the length of the item name it starts with.
    std::size_t prefixSize = 0;
};

const char*
componentName(int component)
{
    return (component == 0) ? "x" : "y";
}

bool
parseIndex(const std::string& digits,
           int* index)
{
    if (digits.empty() || (digits.size() > 9) || (digits.find_first_not_of("0123456789") != std::string::npos)) {
        return false;
    }
    *index = std::stoi(digits);

    return true;
}

CurveTarget
parseCurve(const std::string& name)
{
    CurveTarget target;
    const std::string translate(kTranslateCurve);
    const std::string matrix(kMatrixCurve);

    if ((name == translate + "x") || (name == translate + "y")) {
        target.role = CurveRole::Translate;
        target.component = (name.back() == 'x') ? 0 : 1;

        return target;
    }
    if (name.compare(0, matrix.size(), matrix) == 0) {
        int index = 0;
        if (parseIndex(name.substr(matrix.size()), &index) && (index < kMatrixSize)) {
            target.role = CurveRole::Matrix;
            target.index = index;
        }

        return target;
    }
    // <item>_p<i>_x, <item>_f<i>_y: only the end says what is driven, so the item may be renamed.
    if ((name.size() < 6) || (name[name.size() - 2] != '_') || ((name.back() != 'x') && (name.back() != 'y'))) {
        return target;
    }
    const std::size_t digitsEnd = name.size() - 2;
    std::size_t digitsStart = digitsEnd;
    while ((digitsStart > 0) && std::isdigit((unsigned char)name[digitsStart - 1])) {
        --digitsStart;
    }
    if ((digitsStart < 2) || (name[digitsStart - 2] != '_') || ((name[digitsStart - 1] != 'p') && (name[digitsStart - 1] != 'f'))) {
        return target;
    }
    int index = 0;
    if (!parseIndex(name.substr(digitsStart, digitsEnd - digitsStart), &index)) {
        return target;
    }
    target.role = (name[digitsStart - 1] == 'p') ? CurveRole::Point : CurveRole::Feather;
    target.index = index;
    target.component = (name.back() == 'x') ? 0 : 1;
    target.prefixSize = digitsStart - 2;

    return target;
}

std::string
targetPath(const std::string& itemPath,
           const CurveTarget& target)
{
    switch (target.role) {
    case CurveRole::Point:
        return itemPath + ".points.p" + std::to_string(target.index) + "_" + componentName(target.component);
    case CurveRole::Feather:
        return itemPath + ".featherPoints.p" + std::to_string(target.index) + "_" + componentName(target.component);
    case CurveRole::Translate:
        return itemPath + ".translate." + componentName(target.component);
    case CurveRole::Matrix:
    case CurveRole::None:
        break;
    }

    return std::string();
}

NodePtr
hostOf(const RotoDrawableItemPtr& item)
{
    const RotoCurveContextPtr context = item ? item->getContext() : RotoCurveContextPtr();

    return context ? context->getNode() : NodePtr();
}

std::string
itemPathOf(const NodePtr& host,
           const RotoDrawableItemPtr& item)
{
    return host->getScriptName() + "." + item->getScriptName();
}

NodeCollectionPtr
collectionOf(const NodePtr& group)
{
    return group ? std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance()) : NodeCollectionPtr();
}

std::string
textOf(const NodePtr& node,
       const char* name)
{
    KnobString* const knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    return knob ? knob->getValue() : std::string();
}

int
choiceOf(const NodePtr& node,
         const char* name)
{
    KnobChoice* const knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());

    return knob ? knob->getValue() : -1;
}

void
setText(const NodePtr& node,
        const char* name,
        const std::string& text)
{
    const KnobIPtr knob = node->getKnobByName(name);
    KnobString* const string = dynamic_cast<KnobString*>(knob.get());
    if (string && (string->getValue() != text)) {
        recordKnobEdit(knob);
        (void)string->setValue(text);
    }
}

void
setChoice(const NodePtr& node,
          const char* name,
          int value)
{
    const KnobIPtr knob = node->getKnobByName(name);
    KnobChoice* const choice = dynamic_cast<KnobChoice*>(knob.get());
    if (choice && (choice->getValue() != value)) {
        recordKnobEdit(knob);
        (void)choice->setValue(value);
    }
}

void
setBool(const NodePtr& node,
        const char* name,
        bool value)
{
    const KnobIPtr knob = node->getKnobByName(name);
    KnobBool* const flag = dynamic_cast<KnobBool*>(knob.get());
    if (flag && (flag->getValue() != value)) {
        recordKnobEdit(knob);
        (void)flag->setValue(value);
    }
}

bool
isKeyed(const NodePtr& node)
{
    return node && node->isActivated() && (node->getPluginID() == PLUGINID_CURVE_KEYED);
}

// An Export of a layer: one fed by a Keyed Curves node.
bool
isLayerExport(const NodePtr& node)
{
    return node && node->isActivated() && (node->getPluginID() == PLUGINID_CURVE_EXPORT) && isKeyed(node->getInput(0));
}

struct TargetItem {
    NodePtr node;
    std::shared_ptr<KnobItemOwner> item;
};

/*
 * The node and item the target paths of a layer Export name, resolved as the Export resolves them:
 * renames rewrite the paths into forms such as "Roto1.Layer1.Bezier1" that the text alone does not
 * tell apart from other items. A point target fails to resolve once the shape lost that point, so
 * the first path that resolves to an item wins.
 */
TargetItem
targetItemOf(const NodePtr& exporter)
{
    std::istringstream tokens(textOf(exporter, kCurveNetExportParamTargets));
    std::string text;
    while (tokens >> text) {
        CurveNetKnobPath path;
        path.text = text;
        CurveNetKnobPaths::locate(exporter, std::set<const KnobI*>(), &path, true);
        TargetItem target;
        target.node = path.foundNode.lock();
        target.item = path.foundItem.lock();
        if (target.node && target.item) {
            return target;
        }
    }

    return TargetItem();
}

bool
targetsItem(const NodePtr& exporter,
            const NodePtr& host,
            const RotoDrawableItemPtr& item)
{
    const TargetItem target = targetItemOf(exporter);

    return (target.node == host) && (target.item.get() == static_cast<KnobItemOwner*>(item.get()));
}

NodesList
activeNodesOf(const NodePtr& group)
{
    NodesList ret;
    const NodeCollectionPtr collection = collectionOf(group);
    if (!collection) {
        return ret;
    }
    const NodesList nodes = collection->getNodes();
    for (const NodePtr& node : nodes) {
        if (node && node->isActivated()) {
            ret.push_back(node);
        }
    }

    return ret;
}

struct NodeBox {
    double x = 0.;
    double y = 0.;
    double width = 0.;
    double height = 0.;
};

NodeBox
boxOf(const NodePtr& node)
{
    NodeBox box;
    node->getPosition(&box.x, &box.y);
    node->getSize(&box.width, &box.height);
    // Without a GUI a node has no size; the fallback keeps the layout apart all the same.
    if (box.width <= 0.) {
        box.width = kFallbackNodeWidth;
    }
    if (box.height <= 0.) {
        box.height = kFallbackNodeHeight;
    }

    return box;
}

void
newRowOf(const NodePtr& network,
         double* x,
         double* y)
{
    bool any = false;
    double left = 0.;
    double bottom = 0.;
    for (const NodePtr& node : activeNodesOf(network)) {
        const NodeBox box = boxOf(node);
        left = any ? std::min(left, box.x) : box.x;
        bottom = any ? std::max(bottom, box.y + box.height) : box.y + box.height;
        any = true;
    }
    *x = left;
    *y = any ? bottom + kNodeGapY : 0.;
}

struct LayerNodes {
    NodePtr network;
    NodePtr keyed;
    NodePtr addExport;
    NodePtr matrixExport;
};

LayerNodes
layerNodesOf(const RotoDrawableItemPtr& item)
{
    LayerNodes layer;
    const NodePtr host = hostOf(item);
    if (!host) {
        return layer;
    }
    layer.network = VectorFollowLayer::networkOf(host);
    if (!layer.network) {
        return layer;
    }
    const NodesList nodes = activeNodesOf(layer.network);
    for (const NodePtr& node : nodes) {
        if (isLayerExport(node) && targetsItem(node, host, item)) {
            layer.keyed = node->getInput(0);
            break;
        }
    }
    if (!layer.keyed) {
        return layer;
    }
    for (const NodePtr& node : nodes) {
        if (!isLayerExport(node) || (node->getInput(0) != layer.keyed)) {
            continue;
        }
        if (choiceOf(node, kCurveNetExportParamMode) == (int)CurveNetExportMode::Add) {
            layer.addExport = node;
        } else {
            layer.matrixExport = node;
        }
    }

    return layer;
}

NodePtr
createIn(const AppInstancePtr& app,
         const NodeCollectionPtr& collection,
         const char* pluginID,
         const std::string& name,
         double x,
         double y)
{
    CreateNodeArgs args(pluginID, collection);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, x, 0);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, y, 1);
    const NodePtr node = app->createNode(args);
    if (node) {
        recordPythonNodeCreated(node);
    }

    return node;
}

void
connect(const NodePtr& input,
        const NodePtr& node)
{
    PythonInputUndoGuard undo(node, 0);
    (void)node->replaceInput(input, 0);
}

std::string
joined(const std::vector<std::string>& words)
{
    std::string ret;
    for (const std::string& word : words) {
        if (!ret.empty()) {
            ret += ' ';
        }
        ret += word;
    }

    return ret;
}

CurveNetKeyed*
keyedOf(const NodePtr& node)
{
    return node ? dynamic_cast<CurveNetKeyed*>(node->getEffectInstance().get()) : nullptr;
}

bool
boolOf(const NodePtr& node,
       const char* name)
{
    KnobBool* const knob = node ? dynamic_cast<KnobBool*>(node->getKnobByName(name).get()) : nullptr;

    return knob && knob->getValue();
}

void
insertKeyTimes(const KnobDoublePtr& knob,
               int dimension,
               std::set<double>* times)
{
    const CurvePtr curve = knob ? knob->getCurve(ViewIdx(0), dimension) : CurvePtr();
    if (!curve) {
        return;
    }
    const KeyFrameSet keys = curve->getKeyFrames_mt_safe();
    for (const KeyFrame& key : keys) {
        times->insert(key.getTime());
    }
}

double
additiveOffsetAt(const KnobDoublePtr& knob,
                 int dimension,
                 double time)
{
    const KnobValueOverridePtr driver = knob->getValueOverride(dimension);
    double value = 0.;
    if (driver && driver->isAdditive() && driver->valueAt(time, &value)) {
        return value;
    }

    return 0.;
}

// Writing a point adds its additive override back on top, so what is given is what shows plus the layer.
bool
bakePoints(const BezierPtr& bezier,
           const std::vector<VectorFollowLayerCurve>& curves)
{
    std::set<double> times;
    bezier->getKeyframeTimes(&times);
    // Per point and axis, whether its feather has a curve of its own rather than taking the point's.
    std::set<std::pair<int, int>> featherCurves;
    bool any = false;
    for (const VectorFollowLayerCurve& curve : curves) {
        if ((curve.role != VectorFollowLayerRole::ePoint) && (curve.role != VectorFollowLayerRole::eFeather)) {
            continue;
        }
        any = true;
        insertKeyTimes(curve.knob, 0, &times);
        if (curve.role == VectorFollowLayerRole::eFeather) {
            featherCurves.insert(std::make_pair(curve.index, curve.component));
        }
    }
    if (!any) {
        return false;
    }
    const RotoDrawableItemPtr item = bezier;
    const int count = bezier->getControlPointsCount();
    const bool feathers = bezier->useFeatherPoints();
    std::vector<std::pair<double, std::vector<Bezier::FollowedPoint>>> frames;
    for (double time : times) {
        const VectorFollowLayerOffsets offsets = VectorFollowLayer::offsetsAt(item, time);
        std::vector<Bezier::FollowedPoint> points;
        for (int i = 0; i < count; ++i) {
            for (int side = 0; side < (feathers ? 2 : 1); ++side) {
                const bool feather = (side == 1);
                const BezierCPPtr cp = feather ? bezier->getFeatherPointAtIndex(i) : bezier->getControlPointAtIndex(i);
                if (!cp || ((std::size_t)i >= offsets.points.size())) {
                    continue;
                }
                double offset[2] = { offsets.points[(std::size_t)i].first, offsets.points[(std::size_t)i].second };
                if (feather) {
                    for (int axis = 0; axis < 2; ++axis) {
                        if (featherCurves.count(std::make_pair(i, axis))) {
                            offset[axis] = (axis == 0) ? offsets.feathers[(std::size_t)i].first : offsets.feathers[(std::size_t)i].second;
                        }
                    }
                }
                Bezier::FollowedPoint point;
                point.index = i;
                point.feather = feather;
                cp->getPositionAtTime(true, time, ViewIdx(0), &point.x, &point.y);
                cp->getLeftBezierPointAtTime(true, time, ViewIdx(0), &point.leftX, &point.leftY, false);
                cp->getRightBezierPointAtTime(true, time, ViewIdx(0), &point.rightX, &point.rightY, false);
                point.x += offset[0];
                point.y += offset[1];
                point.leftX += offset[0];
                point.leftY += offset[1];
                point.rightX += offset[0];
                point.rightY += offset[1];
                points.push_back(point);
            }
        }
        frames.push_back(std::make_pair(time, points));
    }
    for (const std::pair<double, std::vector<Bezier::FollowedPoint>>& frame : frames) {
        bezier->setFollowedPoints(frame.first, frame.second);
    }

    return true;
}

// Writes the knob's stored values directly, so they must already hold its own part. Without times
// the knob and its layer are both unanimated, and the value is set without a key. The item's
// transform knobs have no holder to record them; the layer command snapshots them instead.
void
keyKnob(const KnobDoublePtr& knob,
        const std::set<double>& times,
        const std::map<double, std::vector<double>>& values)
{
    if (values.empty()) {
        return;
    }
    knob->beginChanges();
    for (const std::pair<const double, std::vector<double>>& frame : values) {
        for (std::size_t dim = 0; dim < frame.second.size(); ++dim) {
            if (times.empty()) {
                (void)knob->setValue(frame.second[dim], ViewSpec::all(), (int)dim);
            } else {
                knob->setValueAtTime(frame.first, frame.second[dim], ViewSpec::all(), (int)dim);
            }
        }
    }
    knob->endChanges();
}

bool
bakeTranslate(const RotoDrawableItemPtr& item,
              const std::vector<VectorFollowLayerCurve>& curves)
{
    const KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(item->getKnobByName(kRotoDrawableItemTranslateParam));
    if (!translate) {
        return false;
    }
    std::set<double> times;
    bool any = false;
    for (const VectorFollowLayerCurve& curve : curves) {
        if (curve.role == VectorFollowLayerRole::eTranslate) {
            any = true;
            insertKeyTimes(curve.knob, 0, &times);
        }
    }
    if (!any) {
        return false;
    }
    insertKeyTimes(translate, 0, &times);
    insertKeyTimes(translate, 1, &times);
    const std::set<double> sampled = times.empty() ? std::set<double> { 0. } : times;
    std::map<double, std::vector<double>> values;
    for (double time : sampled) {
        const VectorFollowLayerOffsets offsets = VectorFollowLayer::offsetsAt(item, time);
        values[time] = { translate->getValueAtTime(time, 0) - additiveOffsetAt(translate, 0, time) + offsets.translateX,
                         translate->getValueAtTime(time, 1) - additiveOffsetAt(translate, 1, time) + offsets.translateY };
    }
    keyKnob(translate, times, values);

    return true;
}

bool
bakeMatrix(const RotoDrawableItemPtr& item,
           const std::vector<VectorFollowLayerCurve>& curves)
{
    const KnobDoublePtr extra = std::dynamic_pointer_cast<KnobDouble>(item->getKnobByName(kRotoDrawableItemExtraMatrixParam));
    if (!extra) {
        return false;
    }
    std::set<double> times;
    int matrixCurves = 0;
    for (const VectorFollowLayerCurve& curve : curves) {
        if (curve.role == VectorFollowLayerRole::eMatrix) {
            ++matrixCurves;
            insertKeyTimes(curve.knob, 0, &times);
        }
    }
    if (matrixCurves != kMatrixSize) {
        return false;
    }
    for (int dim = 0; dim < kMatrixSize; ++dim) {
        insertKeyTimes(extra, dim, &times);
    }
    const std::set<double> sampled = times.empty() ? std::set<double> { 0. } : times;
    std::map<double, std::vector<double>> values;
    for (double time : sampled) {
        const VectorFollowLayerOffsets offsets = VectorFollowLayer::offsetsAt(item, time);
        values[time] = std::vector<double>(offsets.matrix, offsets.matrix + kMatrixSize);
    }
    keyKnob(extra, times, values);

    return true;
}

// Each command edits the items' own keys and records the layer nodes' edits, so one undo takes both back.
template <typename Edit>
std::list<RotoDrawableItemPtr>
editLayers(const RotoCurveContextPtr& context,
           const std::list<RotoDrawableItemPtr>& items,
           const char* text,
           UndoCommandPtr* undo,
           Edit edit)
{
    std::list<RotoDrawableItemPtr> changed;
    const NodePtr node = context ? context->getNode() : NodePtr();
    if (!node || items.empty()) {
        return changed;
    }
    const std::shared_ptr<FollowVectorsUndoCommand> command = std::make_shared<FollowVectorsUndoCommand>(context, items);
    {
        FollowVectorsUndoCommand::EditScope recording(command.get());
        for (const RotoDrawableItemPtr& item : items) {
            if (item && edit(item)) {
                changed.push_back(item);
            }
        }
    }
    if (changed.empty()) {
        return changed;
    }
    command->captureResult();
    command->setText(text);
    context->emitRefreshViewerOverlays();
    context->evaluateChange();
    if (undo) {
        *undo = command;
    } else {
        node->pushUndoCommand(command);
    }

    return changed;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

std::string
VectorFollowLayer::pointCurveName(const std::string& itemName,
                                  int index,
                                  bool feather,
                                  int component)
{
    return itemName + (feather ? "_f" : "_p") + std::to_string(index) + "_" + componentName(component);
}

std::string
VectorFollowLayer::pointCurvePrefix(const RotoDrawableItemPtr& item)
{
    CurveNetKeyed* const keyed = keyedOf(layerOf(item));
    if (keyed) {
        for (const std::string& name : keyed->getCurveNames()) {
            const CurveTarget target = parseCurve(name);
            if ((target.role == CurveRole::Point) || (target.role == CurveRole::Feather)) {
                return name.substr(0, target.prefixSize);
            }
        }
    }

    return item ? item->getScriptName() : std::string();
}

std::string
VectorFollowLayer::translateCurveName(int component)
{
    return std::string(kTranslateCurve) + componentName(component);
}

std::string
VectorFollowLayer::matrixCurveName(int index)
{
    return std::string(kMatrixCurve) + std::to_string(index);
}

namespace {
class LayerRemovalCommand
    : public UndoCommand {
public:
    LayerRemovalCommand(const AppInstancePtr& app,
                        const std::vector<UndoCommandPtr>& removals)
        : UndoCommand("Remove Follow Layer")
        , _app(app)
        , _removals(removals)
    {
    }

    virtual ~LayerRemovalCommand()
    {
        while (!_removals.empty()) {
            _removals.pop_back();
        }
    }

    virtual void undo() OVERRIDE FINAL
    {
        UndoReplayGuard replaying(_app.lock());
        for (std::vector<UndoCommandPtr>::reverse_iterator it = _removals.rbegin(); it != _removals.rend(); ++it) {
            (*it)->undo();
        }
    }

    virtual void redo() OVERRIDE FINAL
    {
        UndoReplayGuard replaying(_app.lock());
        for (const UndoCommandPtr& removal : _removals) {
            removal->redo();
        }
    }

private:
    AppInstanceWPtr _app;
    std::vector<UndoCommandPtr> _removals;
};

void
collectDrawables(const RotoItemPtr& item,
                 std::list<RotoDrawableItemPtr>* drawables)
{
    if (const RotoDrawableItemPtr drawable = std::dynamic_pointer_cast<RotoDrawableItem>(item)) {
        drawables->push_back(drawable);
    } else if (const RotoLayerPtr layer = std::dynamic_pointer_cast<RotoLayer>(item)) {
        const std::list<RotoItemPtr> children = layer->getItems_mt_safe();
        for (const RotoItemPtr& child : children) {
            collectDrawables(child, drawables);
        }
    }
}
} // namespace

NodePtr
VectorFollowLayer::networkOf(const NodePtr& host)
{
    const NodeCollectionPtr collection = host ? host->getGroup() : NodeCollectionPtr();
    if (!collection) {
        return NodePtr();
    }
    const std::string hostName = host->getScriptName();
    const NodesList nodes = collection->getNodes();
    for (const NodePtr& node : nodes) {
        if (!node || !node->isActivated() || (node->getPluginID() != PLUGINID_NATRON_CURVENETWORK)) {
            continue;
        }
        const NodesList inner = activeNodesOf(node);
        for (const NodePtr& candidate : inner) {
            if (isLayerExport(candidate) && (targetItemOf(candidate).node == host)) {
                return node;
            }
        }
    }

    // Deleting its items' layers leaves the network empty; it serves the next layer again.
    const std::string emptyName = hostName + "FollowLayer";
    for (const NodePtr& node : nodes) {
        if (!node || !node->isActivated() || (node->getPluginID() != PLUGINID_NATRON_CURVENETWORK) || (node->getScriptName() != emptyName)) {
            continue;
        }
        const NodesList inner = activeNodesOf(node);
        const bool holdsLayer = std::any_of(inner.begin(), inner.end(), [](const NodePtr& candidate) {
            return isKeyed(candidate) || isLayerExport(candidate);
        });
        if (!holdsLayer) {
            return node;
        }
    }

    return NodePtr();
}

UndoCommandPtr
VectorFollowLayer::removeLayersOf(const std::list<RotoItemPtr>& items)
{
    std::list<RotoDrawableItemPtr> drawables;
    for (const RotoItemPtr& item : items) {
        collectDrawables(item, &drawables);
    }
    AppInstancePtr app;
    std::vector<UndoCommandPtr> removals;
    std::set<NodePtr> removed;
    for (const RotoDrawableItemPtr& drawable : drawables) {
        const LayerNodes layer = layerNodesOf(drawable);
        for (const NodePtr& node : { layer.addExport, layer.matrixExport, layer.keyed }) {
            if (!node || !removed.insert(node).second) {
                continue;
            }
            if (const UndoCommandPtr removal = makeNodeRemovedCommand(node, false)) {
                app = node->getApp();
                removals.push_back(removal);
            }
        }
    }
    if (removals.empty()) {
        return UndoCommandPtr();
    }
    const UndoCommandPtr command = std::make_shared<LayerRemovalCommand>(app, removals);
    command->redo();

    return command;
}

UndoCommandPtr
VectorFollowLayer::movePointCurves(const BezierPtr& bezier,
                                   const std::vector<int>& newIndexOf)
{
    CurveNetKeyed* const keyed = keyedOf(layerOf(bezier));
    const RotoCurveContextPtr context = bezier ? bezier->getContext() : RotoCurveContextPtr();
    if (!keyed || !context) {
        return UndoCommandPtr();
    }
    struct MovedCurve {
        std::string name;
        CurveTarget target;
        int to = -1;
        CurvePtr curve;
        double value = 0.;
    };
    std::vector<MovedCurve> moved;
    for (const std::string& name : keyed->getCurveNames()) {
        const CurveTarget target = parseCurve(name);
        if ((target.role != CurveRole::Point) && (target.role != CurveRole::Feather)) {
            continue;
        }
        const int to = ((std::size_t)target.index < newIndexOf.size()) ? newIndexOf[(std::size_t)target.index] : -1;
        const KnobDoublePtr knob = keyed->getCurveKnob(name);
        if ((to == target.index) || !knob) {
            continue;
        }
        MovedCurve curve;
        curve.name = name;
        curve.target = target;
        curve.to = to;
        curve.curve = std::make_shared<Curve>();
        curve.curve->clone(*knob->getCurve(ViewIdx(0), 0));
        curve.value = knob->getValue(0);
        moved.push_back(curve);
    }
    if (moved.empty()) {
        return UndoCommandPtr();
    }
    const std::shared_ptr<FollowVectorsUndoCommand> command = std::make_shared<FollowVectorsUndoCommand>(context, std::list<RotoDrawableItemPtr>());
    {
        FollowVectorsUndoCommand::EditScope recording(command.get());
        const RotoDrawableItemPtr item = bezier;
        const bool enabled = isEnabled(item);
        const std::string prefix = pointCurvePrefix(item);
        // The Exports go off before the curves they read go, as when clearing.
        syncExports(item, false);
        for (const MovedCurve& curve : moved) {
            (void)keyed->removeCurve(curve.name);
        }
        for (const MovedCurve& curve : moved) {
            if (curve.to < 0) {
                continue;
            }
            const std::string name = pointCurveName(prefix, curve.to, curve.target.role == CurveRole::Feather, curve.target.component);
            std::string error;
            if (!keyed->addCurves(std::vector<std::string>(1, name), &error)) {
                continue;
            }
            const KnobDoublePtr knob = keyed->getCurveKnob(name);
            if (!knob) {
                continue;
            }
            recordKnobEdit(knob);
            knob->beginChanges();
            knob->cloneCurve(ViewIdx(0), 0, *curve.curve);
            if (curve.curve->getKeyFramesCount() == 0) {
                (void)knob->setValue(curve.value, ViewSpec::all(), 0);
            }
            knob->endChanges();
        }
        syncExports(item, enabled);
    }
    command->captureResult();
    command->setText("Move Follow Layer Points");

    return command;
}

NodePtr
VectorFollowLayer::layerOf(const RotoDrawableItemPtr& item)
{
    return layerNodesOf(item).keyed;
}

NodePtr
VectorFollowLayer::ensureLayer(const RotoDrawableItemPtr& item,
                               std::string* error)
{
    const NodePtr host = hostOf(item);
    const AppInstancePtr app = host ? host->getApp() : AppInstancePtr();
    if (!host || !app || !host->getGroup()) {
        *error = "The item is not in a Roto, RotoPaint or SplineWarp node";

        return NodePtr();
    }
    LayerNodes layer = layerNodesOf(item);
    if (layer.keyed && layer.addExport && layer.matrixExport) {
        return layer.keyed;
    }

    UndoStepGuard step(app, "Make Follow Layer", true);
    if (!layer.network) {
        double x = 0.;
        double y = 0.;
        host->getPosition(&x, &y);
        layer.network = createIn(app, host->getGroup(), PLUGINID_NATRON_CURVENETWORK, host->getScriptName() + "FollowLayer", x + kNetworkOffsetX, y);
        if (!layer.network) {
            *error = "The follow layer network of " + host->getScriptName() + " could not be made";

            return NodePtr();
        }
    }
    const NodeCollectionPtr inside = collectionOf(layer.network);
    if (!inside) {
        *error = "The follow layer network of " + host->getScriptName() + " holds no nodes";

        return NodePtr();
    }
    const std::string itemName = item->getScriptName();
    const std::string itemPath = itemPathOf(host, item);
    if (!layer.keyed) {
        double rowX = 0.;
        double rowY = 0.;
        newRowOf(layer.network, &rowX, &rowY);
        layer.keyed = createIn(app, inside, PLUGINID_CURVE_KEYED, itemName + "Layer", rowX, rowY);
        if (!layer.keyed) {
            *error = "The follow layer of " + itemPath + " could not be made";

            return NodePtr();
        }
    }
    const NodeBox keyedBox = boxOf(layer.keyed);
    const double exportX = keyedBox.x + keyedBox.width + kNodeGapX;
    if (!layer.addExport) {
        layer.addExport = createIn(app, inside, PLUGINID_CURVE_EXPORT, itemName + "LayerAdd", exportX, keyedBox.y);
        if (!layer.addExport) {
            *error = "The follow layer of " + itemPath + " could not be made";

            return NodePtr();
        }
        setBool(layer.addExport, kCurveNetExportParamActive, false);
        setChoice(layer.addExport, kCurveNetExportParamMode, (int)CurveNetExportMode::Add);
        setChoice(layer.addExport, kCurveNetExportParamMatch, (int)CurveNetExportMatch::InOrder);
        connect(layer.keyed, layer.addExport);
    }
    if (!layer.matrixExport) {
        const NodeBox addBox = boxOf(layer.addExport);
        layer.matrixExport = createIn(app, inside, PLUGINID_CURVE_EXPORT, itemName + "LayerMatrix", addBox.x, addBox.y + addBox.height + kNodeGapY);
        if (!layer.matrixExport) {
            *error = "The follow layer of " + itemPath + " could not be made";

            return NodePtr();
        }
        setBool(layer.matrixExport, kCurveNetExportParamActive, false);
        setChoice(layer.matrixExport, kCurveNetExportParamMode, (int)CurveNetExportMode::Replace);
        setChoice(layer.matrixExport, kCurveNetExportParamMatch, (int)CurveNetExportMatch::InOrder);
        setText(layer.matrixExport, kCurveNetExportParamTargets, itemPath + ".extraMatrix");
        connect(layer.keyed, layer.matrixExport);
    }

    return layer.keyed;
}

VectorFollowLayerOffsets
VectorFollowLayer::offsetsAt(const RotoDrawableItemPtr& item,
                             double time)
{
    VectorFollowLayerOffsets offsets;
    if (const BezierPtr bezier = std::dynamic_pointer_cast<Bezier>(item)) {
        const std::size_t count = (std::size_t)std::max(bezier->getControlPointsCount(), 0);
        offsets.points.assign(count, std::make_pair(0., 0.));
        offsets.feathers.assign(count, std::make_pair(0., 0.));
    }
    CurveNetKeyed* const keyed = keyedOf(layerOf(item));
    if (!keyed) {
        return offsets;
    }
    int matrixCurves = 0;
    for (const std::string& name : keyed->getCurveNames()) {
        const KnobDoublePtr knob = keyed->getCurveKnob(name);
        const CurveTarget target = parseCurve(name);
        if (!knob || (target.role == CurveRole::None)) {
            continue;
        }
        const double value = knob->getValueAtTime(time, 0);
        switch (target.role) {
        case CurveRole::Point:
        case CurveRole::Feather: {
            std::vector<std::pair<double, double>>& points = (target.role == CurveRole::Point) ? offsets.points : offsets.feathers;
            if ((std::size_t)target.index < points.size()) {
                (target.component == 0 ? points[(std::size_t)target.index].first : points[(std::size_t)target.index].second) = value;
            }
            break;
        }
        case CurveRole::Translate:
            (target.component == 0 ? offsets.translateX : offsets.translateY) = value;
            break;
        case CurveRole::Matrix:
            offsets.matrix[target.index] = value;
            ++matrixCurves;
            break;
        case CurveRole::None:
            break;
        }
    }
    offsets.hasMatrix = (matrixCurves == kMatrixSize);
    if (!offsets.hasMatrix) {
        const VectorFollowLayerOffsets identity;
        for (int i = 0; i < kMatrixSize; ++i) {
            offsets.matrix[i] = identity.matrix[i];
        }
    }

    return offsets;
}

bool
VectorFollowLayer::setKeys(const RotoDrawableItemPtr& item,
                           const CurveNetKeyed::CurveKeys& keys,
                           std::string* error)
{
    const bool isBezier = bool(std::dynamic_pointer_cast<Bezier>(item));
    bool writesMatrix = false;
    for (const std::pair<std::string, std::vector<CurveNetKeyed::Key>>& curve : keys) {
        const CurveTarget target = parseCurve(curve.first);
        if ((target.role == CurveRole::None) || (!isBezier && ((target.role == CurveRole::Point) || (target.role == CurveRole::Feather)))) {
            *error = "The curve \"" + curve.first + "\" drives nothing of " + (item ? item->getScriptName() : std::string());

            return false;
        }
        writesMatrix = writesMatrix || (target.role == CurveRole::Matrix);
    }
    const NodePtr host = hostOf(item);
    if (!host) {
        *error = "The item is not in a Roto, RotoPaint or SplineWarp node";

        return false;
    }

    UndoStepGuard step(host->getApp(), "Set Follow Layer Keys", true);
    CurveNetKeyed* const keyed = keyedOf(ensureLayer(item, error));
    if (!keyed) {
        return false;
    }
    if (writesMatrix) {
        // The nine curves are made together, in order, as In Order pairs them with the dimensions;
        // those left without keys hold the identity so the item keeps its shape.
        std::vector<std::string> names;
        std::vector<std::string> missing;
        for (int i = 0; i < kMatrixSize; ++i) {
            names.push_back(matrixCurveName(i));
            if (!keyed->getCurveKnob(names.back())) {
                missing.push_back(names.back());
            }
        }
        if (!missing.empty()) {
            if (!keyed->addCurves(names, error)) {
                return false;
            }
            const VectorFollowLayerOffsets identity;
            for (const std::string& name : missing) {
                const KnobDoublePtr knob = keyed->getCurveKnob(name);
                const double value = identity.matrix[parseCurve(name).index];
                if (knob && (value != 0.)) {
                    recordKnobEdit(knob);
                    (void)knob->setValue(value);
                }
            }
        }
    }
    if (!keyed->setKeys(keys, error)) {
        return false;
    }
    syncExports(item);

    return true;
}

void
VectorFollowLayer::syncExports(const RotoDrawableItemPtr& item,
                               bool enabled)
{
    const LayerNodes layer = layerNodesOf(item);
    CurveNetKeyed* const keyed = keyedOf(layer.keyed);
    const NodePtr host = hostOf(item);
    if (!keyed || !host) {
        return;
    }
    const std::string itemPath = itemPathOf(host, item);
    std::vector<std::string> addCurves;
    std::vector<std::string> addTargets;
    std::vector<std::string> matrixCurves;
    for (const std::string& name : keyed->getCurveNames()) {
        const CurveTarget target = parseCurve(name);
        if (target.role == CurveRole::Matrix) {
            matrixCurves.push_back(name);
        } else if (target.role != CurveRole::None) {
            addCurves.push_back(name);
            addTargets.push_back(targetPath(itemPath, target));
        }
    }
    if (layer.addExport) {
        setText(layer.addExport, kCurveNetExportParamCurves, joined(addCurves));
        setText(layer.addExport, kCurveNetExportParamTargets, joined(addTargets));
        setBool(layer.addExport, kCurveNetExportParamActive, enabled && !addCurves.empty());
    }
    if (layer.matrixExport) {
        std::vector<std::string> allMatrixCurves;
        for (int i = 0; i < kMatrixSize; ++i) {
            allMatrixCurves.push_back(matrixCurveName(i));
        }
        setText(layer.matrixExport, kCurveNetExportParamTargets, itemPath + ".extraMatrix");
        setText(layer.matrixExport, kCurveNetExportParamCurves, joined(allMatrixCurves));
        setBool(layer.matrixExport, kCurveNetExportParamActive, enabled && (matrixCurves.size() == (std::size_t)kMatrixSize));
    }
}

std::vector<VectorFollowLayerCurve>
VectorFollowLayer::curvesOf(const RotoDrawableItemPtr& item)
{
    std::vector<VectorFollowLayerCurve> curves;
    CurveNetKeyed* const keyed = keyedOf(layerOf(item));
    if (!keyed) {
        return curves;
    }
    const bool isBezier = bool(std::dynamic_pointer_cast<Bezier>(item));
    for (const std::string& name : keyed->getCurveNames()) {
        const CurveTarget target = parseCurve(name);
        VectorFollowLayerCurve curve;
        curve.name = name;
        curve.knob = keyed->getCurveKnob(name);
        curve.index = target.index;
        curve.component = target.component;
        switch (target.role) {
        case CurveRole::Point:
            curve.role = VectorFollowLayerRole::ePoint;
            break;
        case CurveRole::Feather:
            curve.role = VectorFollowLayerRole::eFeather;
            break;
        case CurveRole::Translate:
            curve.role = VectorFollowLayerRole::eTranslate;
            break;
        case CurveRole::Matrix:
            curve.role = VectorFollowLayerRole::eMatrix;
            break;
        case CurveRole::None:
            continue;
        }
        if (!curve.knob || (!isBezier && ((curve.role == VectorFollowLayerRole::ePoint) || (curve.role == VectorFollowLayerRole::eFeather)))) {
            continue;
        }
        curves.push_back(curve);
    }

    return curves;
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

void
extendDriven(double first,
             double last,
             VectorFollowDrivenFrames* frames)
{
    if (!frames->driven) {
        frames->first = first;
        frames->last = last;
    } else {
        frames->first = std::min(frames->first, first);
        frames->last = std::max(frames->last, last);
    }
    frames->driven = true;
}

struct DrivenFramesScan {
    LayerNodes layer;
    bool layerKeyed = false;
    double layerFirst = 0.;
    double layerLast = 0.;
    VectorFollowDrivenFrames frames;

    void add(const KnobValueOverridePtr& valueOverride,
             const NodePtr& exporter)
    {
        if (!valueOverride) {
            return;
        }
        if (exporter && ((exporter == layer.addExport) || (exporter == layer.matrixExport))) {
            // The layer's sampled curves span the whole network range; its keys are what a follow wrote.
            if (layerKeyed) {
                extendDriven(layerFirst, layerLast, &frames);
            }

            return;
        }
        CurveNetSampleSetConstPtr set;
        std::size_t index = 0;
        if (!valueOverride->getSampledCurve(&set, &index) || !set || (index >= set->curveCount()) || set->curve(index).isUnbounded()) {
            frames.driven = true;
            frames.unbounded = true;

            return;
        }
        const CurveNetSampleSet::SampledCurve& curve = set->curve(index);
        extendDriven(curve.startFrame(), curve.endFrame(), &frames);
    }
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

VectorFollowDrivenFrames
VectorFollowLayer::drivenFrames(const RotoDrawableItemPtr& item)
{
    DrivenFramesScan scan;
    if (!item) {
        return scan.frames;
    }
    scan.layer = layerNodesOf(item);
    for (const VectorFollowLayerCurve& curve : curvesOf(item)) {
        const CurvePtr keys = curve.knob->getCurve(ViewIdx(0), 0);
        const KeyFrameSet set = keys ? keys->getKeyFrames_mt_safe() : KeyFrameSet();
        if (set.empty()) {
            continue;
        }
        const double first = set.begin()->getTime();
        const double last = set.rbegin()->getTime();
        scan.layerFirst = scan.layerKeyed ? std::min(scan.layerFirst, first) : first;
        scan.layerLast = scan.layerKeyed ? std::max(scan.layerLast, last) : last;
        scan.layerKeyed = true;
    }
    const NodePtr host = hostOf(item);
    const AppInstancePtr app = host ? host->getApp() : AppInstancePtr();
    const CurveNetExports* const exports = app ? app->getCurveNetExports() : 0;

    if (const BezierPtr bezier = std::dynamic_pointer_cast<Bezier>(item)) {
        std::list<BezierCPPtr> points = bezier->getControlPoints_mt_safe();
        const std::list<BezierCPPtr> feathers = bezier->getFeatherPoints_mt_safe();
        points.insert(points.end(), feathers.begin(), feathers.end());
        for (const BezierCPPtr& point : points) {
            if (!point->hasPositionOverride(true)) {
                continue;
            }
            const NodePtr exporter = exports ? CurveNetShapeTarget::exporterOf(*exports, point) : NodePtr();
            for (int component = 0; component < 2; ++component) {
                scan.add(point->getPositionOverride(true, component), exporter);
            }
        }
    }
    const std::list<KnobIPtr>& knobs = item->getKnobs();
    for (const KnobIPtr& knob : knobs) {
        const KnobHelper* const helper = dynamic_cast<const KnobHelper*>(knob.get());
        if (!helper || !helper->hasValueOverrides()) {
            continue;
        }
        for (int dimension = 0; dimension < knob->getDimension(); ++dimension) {
            const KnobValueOverridePtr valueOverride = helper->getValueOverride(dimension);
            if (valueOverride) {
                scan.add(valueOverride, exports ? exports->getExporter(*knob, dimension) : NodePtr());
            }
        }
    }

    return scan.frames;
}

bool
VectorFollowLayer::hasCurves(const RotoDrawableItemPtr& item)
{
    return !curvesOf(item).empty();
}

bool
VectorFollowLayer::isEnabled(const RotoDrawableItemPtr& item)
{
    const LayerNodes layer = layerNodesOf(item);
    if (!layer.keyed || keyedOf(layer.keyed)->getCurveNames().empty()) {
        return false;
    }

    return boolOf(layer.addExport, kCurveNetExportParamActive) || boolOf(layer.matrixExport, kCurveNetExportParamActive);
}

std::list<RotoDrawableItemPtr>
VectorFollowLayer::clearLayers(const RotoCurveContextPtr& context,
                               const std::list<RotoDrawableItemPtr>& items,
                               UndoCommandPtr* undo)
{
    return editLayers(context, items, "Clear Follow Layer", undo, [](const RotoDrawableItemPtr& item) {
        CurveNetKeyed* const keyed = keyedOf(layerOf(item));
        if (!keyed || keyed->getCurveNames().empty()) {
            return false;
        }
        // The Exports go off before their curves go, so none is left reading a curve that is gone.
        syncExports(item, false);
        keyed->clear();
        syncExports(item, false);

        return true;
    });
}

std::list<RotoDrawableItemPtr>
VectorFollowLayer::bakeLayers(const RotoCurveContextPtr& context,
                              const std::list<RotoDrawableItemPtr>& items,
                              UndoCommandPtr* undo)
{
    return editLayers(context, items, "Bake Follow Layer", undo, [](const RotoDrawableItemPtr& item) {
        CurveNetKeyed* const keyed = keyedOf(layerOf(item));
        if (!keyed || keyed->getCurveNames().empty()) {
            return false;
        }
        const std::vector<VectorFollowLayerCurve> curves = curvesOf(item);
        if (const BezierPtr bezier = std::dynamic_pointer_cast<Bezier>(item)) {
            (void)bakePoints(bezier, curves);
        }
        (void)bakeTranslate(item, curves);
        (void)bakeMatrix(item, curves);
        syncExports(item, false);
        keyed->clear();
        syncExports(item, false);

        return true;
    });
}

std::list<RotoDrawableItemPtr>
VectorFollowLayer::setLayersEnabled(const RotoCurveContextPtr& context,
                                    const std::list<RotoDrawableItemPtr>& items,
                                    bool enabled,
                                    UndoCommandPtr* undo)
{
    return editLayers(context, items, "Follow Layer Enabled", undo, [enabled](const RotoDrawableItemPtr& item) {
        if (!hasCurves(item) || (isEnabled(item) == enabled)) {
            return false;
        }
        syncExports(item, enabled);

        return true;
    });
}

NATRON_NAMESPACE_EXIT
