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
#include <sstream>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExport.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportFlag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const int kMatrixSize = 9;
const char* const kTranslateCurve = "translate_";
const char* const kMatrixCurve = "extraMatrix_";
const double kNetworkOffsetX = 200.;
const double kNodeSpacingX = 250.;
const double kNodeSpacingY = 150.;
const double kMatrixExportOffsetY = 60.;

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

// The node and item names of the first target path of a layer Export, empty when it has none.
std::pair<std::string, std::string>
targetItemOf(const NodePtr& exporter)
{
    std::istringstream tokens(textOf(exporter, kCurveNetExportParamTargets));
    std::string first;
    if (!(tokens >> first)) {
        return std::pair<std::string, std::string>();
    }
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= first.size()) {
        const std::size_t dot = first.find('.', start);
        parts.push_back(first.substr(start, (dot == std::string::npos) ? std::string::npos : dot - start));
        if (dot == std::string::npos) {
            break;
        }
        start = dot + 1;
    }
    if (!parts.empty() && (parts.front() == "app")) {
        parts.erase(parts.begin());
    }
    if (parts.size() < 2) {
        return std::pair<std::string, std::string>();
    }

    return std::make_pair(parts[0], parts[1]);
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
    const std::pair<std::string, std::string> wanted(host->getScriptName(), item->getScriptName());
    const NodesList nodes = activeNodesOf(layer.network);
    for (const NodePtr& node : nodes) {
        if (isLayerExport(node) && (targetItemOf(node) == wanted)) {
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
VectorFollowLayer::translateCurveName(int component)
{
    return std::string(kTranslateCurve) + componentName(component);
}

std::string
VectorFollowLayer::matrixCurveName(int index)
{
    return std::string(kMatrixCurve) + std::to_string(index);
}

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
            if (isLayerExport(candidate) && (targetItemOf(candidate).first == hostName)) {
                return node;
            }
        }
    }

    return NodePtr();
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
    double row = 0.;
    for (const NodePtr& node : activeNodesOf(layer.network)) {
        if (isKeyed(node)) {
            row += 1.;
        }
    }
    if (!layer.keyed) {
        layer.keyed = createIn(app, inside, PLUGINID_CURVE_KEYED, itemName + "Layer", 0., row * kNodeSpacingY);
        if (!layer.keyed) {
            *error = "The follow layer of " + itemPath + " could not be made";

            return NodePtr();
        }
    }
    double keyedX = 0.;
    double keyedY = 0.;
    layer.keyed->getPosition(&keyedX, &keyedY);
    if (!layer.matrixExport) {
        layer.matrixExport = createIn(app, inside, PLUGINID_CURVE_EXPORT, itemName + "LayerMatrix", keyedX + kNodeSpacingX, keyedY + kMatrixExportOffsetY);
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
    if (!layer.addExport) {
        layer.addExport = createIn(app, inside, PLUGINID_CURVE_EXPORT, itemName + "LayerAdd", keyedX + kNodeSpacingX, keyedY);
        if (!layer.addExport) {
            *error = "The follow layer of " + itemPath + " could not be made";

            return NodePtr();
        }
        setBool(layer.addExport, kCurveNetExportParamActive, false);
        setChoice(layer.addExport, kCurveNetExportParamMode, (int)CurveNetExportMode::Add);
        setChoice(layer.addExport, kCurveNetExportParamMatch, (int)CurveNetExportMatch::InOrder);
        connect(layer.keyed, layer.addExport);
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
VectorFollowLayer::syncExports(const RotoDrawableItemPtr& item)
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
        setBool(layer.addExport, kCurveNetExportParamActive, !addCurves.empty());
    }
    if (layer.matrixExport) {
        std::vector<std::string> allMatrixCurves;
        for (int i = 0; i < kMatrixSize; ++i) {
            allMatrixCurves.push_back(matrixCurveName(i));
        }
        setText(layer.matrixExport, kCurveNetExportParamTargets, itemPath + ".extraMatrix");
        setText(layer.matrixExport, kCurveNetExportParamCurves, joined(allMatrixCurves));
        setBool(layer.matrixExport, kCurveNetExportParamActive, matrixCurves.size() == (std::size_t)kMatrixSize);
    }
}

NATRON_NAMESPACE_EXIT
