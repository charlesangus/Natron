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

#include "USDGeoModify.h"

#include <vector>

#include <QCoreApplication>
#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Geometry/USDToGeo.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

USDGeoModify::USDGeoModify(NodePtr node)
    : NodeGroup(node)
{
}

USDGeoModify::~USDGeoModify()
{
}

std::string
USDGeoModify::getPluginDescription() const
{
    return tr("Edits the prims Primitives selects with geometry nodes. Dive in: the Input node reads the "
              "prims into geometry, and what reaches the Output node is written back over the Scene "
              "input at the paths the prims came from, as overrides. The prims keep their place in "
              "the hierarchy, their parents' transforms, their material bindings and every property "
              "the edit leaves alone. Prims whose geometry is deleted inside are deactivated. New "
              "geometry with a relative or no path goes beside the prim it came from, suffixed _0, _1 "
              "when a sibling already has its name, and geometry with no source goes under Path "
              "Prefix. Prims beneath an instance are read through its prototype: moving them packed "
              "moves the instance when they all put it in one place, and any other edit of them, "
              "such as of their points, leaves the instance as it is, with a warning.")
        .toStdString();
}

void
USDGeoModify::getPluginGrouping(std::list<std::string>* grouping) const
{
    const std::string path(PLUGIN_GROUP_USD_EDIT);
    std::size_t start = 0;
    for (std::size_t slash = path.find('/'); slash != std::string::npos; slash = path.find('/', start)) {
        grouping->push_back(path.substr(start, slash - start));
        start = slash + 1;
    }
    grouping->push_back(path.substr(start));
}

void
USDGeoModify::initializeKnobs()
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Controls").toStdString());

    _primitives.create(this, page, kUSDGeoModifyParamPrimitives, tr("Primitives"), tr("The prims to edit."));

    KnobBoolPtr unpack = AppManager::createKnob<KnobBool>(this, tr("Unpack To Polygons").toStdString());
    unpack->setName(kUSDGeoModifyParamUnpackToPolygons);
    unpack->setHintToolTip(tr("Off, each prim comes in as one packed primitive, so transforming it moves the whole prim "
                              "and is written back as the prim's transform. On, meshes, points and curves come in as "
                              "polygons, points and curves, whose points are written back; other prims are skipped.")
                               .toStdString());
    unpack->setDefaultValue(false);
    unpack->setAnimationEnabled(false);
    page->addKnob(unpack);
    _unpackToPolygons = unpack;

    KnobStringPtr importPrimvars = AppManager::createKnob<KnobString>(this, tr("Import Primvars"));
    importPrimvars->setName(kUSDGeoModifyParamImportPrimvars);
    importPrimvars->setHintToolTip(tr("When unpacked, the primvars read, as space-separated globs over their USD names "
                                      "(displayColor, st); a glob starting with ^ removes what it matches. displayColor "
                                      "becomes Cd.")
                                       .toStdString());
    importPrimvars->setDefaultValue("*");
    importPrimvars->setAnimationEnabled(false);
    page->addKnob(importPrimvars);
    _importPrimvars = importPrimvars;

    KnobChoicePtr promote = AppManager::createKnob<KnobChoice>(this, tr("Promote Constants"));
    promote->setName(kUSDGeoModifyParamPromoteConstants);
    promote->setHintToolTip(tr("When unpacked, where constant primvars go, and the constant normals, widths and custom "
                               "attributes that hold one value for the whole prim. Written back, a value that came "
                               "from a constant primvar and is still the same across its prim stays constant.")
                                .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("primitiveIfDifferent", tr("Primitive If Different").toStdString(),
                                       tr("A detail attribute when every prim read holds the same value, otherwise a "
                                          "primitive attribute holding each prim's value. A bool value becomes a group, "
                                          "which the detail cannot hold, so it is always promoted.")
                                           .toStdString()));
        options.push_back(ChoiceOption("primitive", tr("Primitive").toStdString(),
                                       tr("A primitive attribute on every primitive of the prim, so prims read the same "
                                          "way whether or not their values match. A points prim has no primitives and "
                                          "takes it on its points.")
                                           .toStdString()));
        options.push_back(ChoiceOption("point", tr("Point").toStdString(), tr("A point attribute on every point of the prim.").toStdString()));
        options.push_back(ChoiceOption("vertex", tr("Vertex").toStdString(),
                                       tr("A vertex attribute on every vertex of the prim; a points prim takes it on its points.").toStdString()));
        options.push_back(ChoiceOption("detail", tr("Detail").toStdString(),
                                       tr("A detail attribute; where prims hold different values, the last prim read wins.").toStdString()));
        promote->populateChoices(options);
    }
    promote->setDefaultValue((int)eUSDToGeoPromoteConstantsPrimitiveIfDifferent);
    promote->setAnimationEnabled(false);
    page->addKnob(promote);
    _promoteConstants = promote;

    KnobStringPtr importAttributes = AppManager::createKnob<KnobString>(this, tr("Import Attributes"));
    importAttributes->setName(kUSDGeoModifyParamImportAttributes);
    importAttributes->setHintToolTip(tr("When unpacked, the custom attributes read besides the primvars, as globs over "
                                        "their names. Schema attributes are not matched.")
                                         .toStdString());
    importAttributes->setDefaultValue("");
    importAttributes->setAnimationEnabled(false);
    page->addKnob(importAttributes);
    _importAttributes = importAttributes;

    KnobChoicePtr timeSample = AppManager::createKnob<KnobChoice>(this, tr("Time Sample"));
    timeSample->setName(kUSDGeoModifyParamTimeSample);
    timeSample->setHintToolTip(tr("Whether the prims are read at the current frame or at one fixed frame.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("animated", tr("Animated").toStdString(), tr("Read at the frame being rendered.").toStdString()));
        options.push_back(ChoiceOption("static", tr("Static").toStdString(),
                                       tr("Read at Import Frame whatever the frame; the geometry is "
                                          "the same at every frame.")
                                           .toStdString()));
        timeSample->populateChoices(options);
    }
    timeSample->setDefaultValue((int)eUSDToGeoTimeSampleAnimated);
    timeSample->setAnimationEnabled(false);
    page->addKnob(timeSample);
    _timeSample = timeSample;

    KnobDoublePtr importFrame = AppManager::createKnob<KnobDouble>(this, tr("Import Frame"));
    importFrame->setName(kUSDGeoModifyParamImportFrame);
    importFrame->setHintToolTip(tr("With Time Sample set to Static, the frame the prims are read at.").toStdString());
    importFrame->setDefaultValue(1.);
    importFrame->setAnimationEnabled(false);
    page->addKnob(importFrame);
    _importFrame = importFrame;

    KnobBoolPtr applyInverse = AppManager::createKnob<KnobBool>(this, tr("Apply Inverse USD Transform"));
    applyInverse->setName(kUSDGeoModifyParamApplyInverseUsdTransform);
    applyInverse->setHintToolTip(tr("When unpacked, the points are in each prim's own space, so writing them back does "
                                    "not apply the prim's transform twice. Off, they are read as the prim holds them.")
                                     .toStdString());
    applyInverse->setDefaultValue(true);
    applyInverse->setAnimationEnabled(false);
    page->addKnob(applyInverse);
    _applyInverseUsdTransform = applyInverse;

    KnobChoicePtr topology = AppManager::createKnob<KnobChoice>(this, tr("Topology Attributes"));
    topology->setName(kUSDGeoModifyParamTopologyAttributes);
    topology->setHintToolTip(tr("How the face and curve vertex counts and the face vertex indices are written back.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("animated", tr("Animated").toStdString(),
                                       tr("Written with the other values, as time samples when they are animated.").toStdString()));
        options.push_back(ChoiceOption("static", tr("Static").toStdString(),
                                       tr("Written once, as a default, from the first frame, while the points are still time sampled.").toStdString()));
        options.push_back(ChoiceOption("none", tr("None").toStdString(),
                                       tr("Not written: the prims keep their topology. The node warns where that "
                                          "topology differs from the geometry's.")
                                           .toStdString()));
        topology->populateChoices(options);
    }
    topology->setDefaultValue((int)eGeoUsdTopologyAnimated);
    topology->setAnimationEnabled(false);
    page->addKnob(topology);
    _topologyAttributes = topology;

    KnobBoolPtr deactivate = AppManager::createKnob<KnobBool>(this, tr("Deactivate Removed Primitives"));
    deactivate->setName(kUSDGeoModifyParamDeactivateRemovedPrimitives);
    deactivate->setHintToolTip(tr("On, a prim whose geometry is deleted inside is deactivated. Off, it is left as the "
                                  "Scene input has it.")
                                   .toStdString());
    deactivate->setDefaultValue(true);
    deactivate->setAnimationEnabled(false);
    page->addKnob(deactivate);
    _deactivateRemovedPrimitives = deactivate;

    KnobStringPtr pathPrefix = AppManager::createKnob<KnobString>(this, tr("Path Prefix"));
    pathPrefix->setName(kUSDGeoModifyParamPathPrefix);
    pathPrefix->setHintToolTip(tr("Where geometry with no source prim goes: a relative path is resolved against it, and "
                                  "geometry without a path goes under it as mesh_0, curves_0, points_0 and so on. "
                                  "Defaults to the node's name, and follows a rename until it is edited.")
                                   .toStdString());
    pathPrefix->setDefaultValue(getSceneNodeDefaultPrimPath(this, PLUGINID_NATRON_USDGEOMODIFY));
    pathPrefix->setAnimationEnabled(false);
    page->addKnob(pathPrefix);
    _pathPrefix = pathPrefix;

    KnobBoolPtr showStage = AppManager::createKnob<KnobBool>(this, tr("Show Stage In Geometry"));
    showStage->setName(kUSDGeoModifyParamShowStageInGeometry);
    showStage->setHintToolTip(tr("On, while a node inside is viewed, the viewer also draws the rest of the Scene input "
                                 "around it, which cannot be selected, and offers its cameras to look through.")
                                  .toStdString());
    showStage->setDefaultValue(true);
    showStage->setAnimationEnabled(false);
    showStage->setEvaluateOnChange(false);
    page->addKnob(showStage);
    _showStageInGeometry = showStage;
    // A viewer looking at a node inside composes its stage from these controls, but the node it
    // views is upstream of the Output, so its hash does not change with them; evaluating on change
    // would only render the viewers downstream of the group. The Output's knobs refresh the viewers
    // from GeoToUSD::knobChanged.
    const KnobIPtr outerKnobs[] = { _primitives.getKnob(), unpack, importPrimvars, importAttributes, promote, timeSample, applyInverse, showStage };
    for (const KnobIPtr& outer : outerKnobs) {
        const KnobSignalSlotHandlerPtr handler = outer ? outer->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
        if (!handler) {
            continue;
        }
        const KnobIWPtr weakOuter = outer;
        QObject::connect(handler.get(), &KnobSignalSlotHandler::valueChanged, handler.get(), [weakOuter](ViewSpec, int, int reason) {
            if (reason == (int)eValueChangedReasonTimeChanged) {
                return;
            }
            const KnobIPtr knob = weakOuter.lock();
            KnobHolder* holder = knob ? knob->getHolder() : nullptr;
            AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
            if (app && app->getProject() && !app->getProject()->isLoadingProject()) {
                app->renderAllViewers(true);
            }
        });
    }
} // USDGeoModify::initializeKnobs

void
USDGeoModify::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_pathPrefix.lock(), getSceneNodeDefaultPrimPath(this, PLUGINID_NATRON_USDGEOMODIFY));
}

NodePtr
USDGeoModify::getInnerNode(const char* scriptName,
                           const char* pluginID,
                           NodeWPtr* found) const
{
    std::lock_guard<std::mutex> lock(_innerNodesMutex);
    const NodePtr known = found->lock();
    const NodeCollectionPtr knownGroup = known ? known->getGroup() : NodeCollectionPtr();
    if (known && known->isActivated() && (knownGroup.get() == static_cast<const NodeCollection*>(this))) {
        return known;
    }
    NodePtr node = getNodeByName(scriptName);
    if (!node || !node->isActivated() || (node->getPluginID() != pluginID)) {
        node.reset();
        for (const NodePtr& candidate : getNodes()) {
            if (!candidate || !candidate->isActivated() || (candidate->getPluginID() != pluginID)) {
                continue;
            }
            if (node) {
                return NodePtr();
            }
            node = candidate;
        }
    }
    *found = node;

    return node;
}

NodePtr
USDGeoModify::getInputNode() const
{
    return getInnerNode(kUSDGeoModifyInputNodeName, PLUGINID_NATRON_USDTOGEO, &_inputNode);
}

NodePtr
USDGeoModify::getOutputNode() const
{
    return getInnerNode(kUSDGeoModifyOutputNodeName, PLUGINID_NATRON_GEOTOUSD, &_outputNode);
}

void
USDGeoModify::aliasInnerKnob(const KnobIPtr& outer,
                             const NodePtr& inner,
                             const std::string& innerName)
{
    if (!outer || !inner) {
        return;
    }
    KnobIPtr innerKnob = inner->getKnobByName(innerName);
    if (!innerKnob) {
        return;
    }
    innerKnob->clone(outer);
    outer->setKnobAsAliasOfThis(innerKnob, true);
}

void
USDGeoModify::createFixedSubGraph()
{
    NodeGroupPtr self = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    AppInstancePtr app = getApp();
    if (!self || !app) {
        return;
    }

    const auto create = [&](const std::string& pluginID,
                            const std::string& name) {
        CreateNodeArgs args(pluginID, self);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
        return app->createNode(args);
    };

    NodePtr scene = create(PLUGINID_NATRON_INPUT, kUSDGeoModifySceneNodeName);
    NodePtr input = create(PLUGINID_NATRON_USDTOGEO, kUSDGeoModifyInputNodeName);
    NodePtr output = create(PLUGINID_NATRON_GEOTOUSD, kUSDGeoModifyOutputNodeName);
    NodePtr groupOutput = create(PLUGINID_NATRON_OUTPUT, "GroupOutput");
    if (!scene || !input || !output || !groupOutput) {
        return;
    }

    scene->setPosition(0., 0.);
    input->setPosition(0., 150.);
    output->setPosition(0., 450.);
    groupOutput->setPosition(0., 600.);

    input->connectInput(scene, 0);
    output->connectInput(input, kGeoToUSDInputGeometry);
    output->connectInput(scene, kGeoToUSDInputScene);
    groupOutput->connectInput(output, 0);
    {
        std::lock_guard<std::mutex> lock(_innerNodesMutex);
        _inputNode = input;
        _outputNode = output;
    }

    KnobBoolPtr writeSourcePath = std::dynamic_pointer_cast<KnobBool>(input->getKnobByName(kUSDToGeoParamWriteSourcePath));
    if (writeSourcePath) {
        writeSourcePath->setValue(true);
    }
    KnobBoolPtr readInstanceProxies = std::dynamic_pointer_cast<KnobBool>(input->getKnobByName(kUSDToGeoParamReadInstanceProxies));
    if (readInstanceProxies) {
        readInstanceProxies->setValue(true);
    }
    KnobChoicePtr otherPrimitives = std::dynamic_pointer_cast<KnobChoice>(output->getKnobByName(kGeoToUSDParamOtherPrimitives));
    if (otherPrimitives) {
        otherPrimitives->setValue((int)eGeoUsdOtherOverlay);
    }
    KnobBoolPtr adjust = std::dynamic_pointer_cast<KnobBool>(output->getKnobByName(kGeoToUSDParamAdjustTransformsForInputHierarchy));
    if (adjust) {
        adjust->setValue(true);
    }
    KnobBoolPtr editInPlace = std::dynamic_pointer_cast<KnobBool>(output->getKnobByName(kGeoToUSDParamEditInPlace));
    if (editInPlace) {
        editInPlace->setValue(true);
    }
    // The edit overrides these whatever they hold, so they are shown but cannot be changed.
    for (const char* fixed : { kGeoToUSDParamOtherPrimitives, kGeoToUSDParamAdjustTransformsForInputHierarchy, kGeoToUSDParamLoadAsReference }) {
        if (const KnobIPtr knob = output->getKnobByName(fixed)) {
            knob->setAllDimensionsEnabled(false);
        }
    }

    aliasInnerKnob(_primitives.getKnob(), input, kUSDToGeoParamPrimPattern);
    aliasInnerKnob(_unpackToPolygons.lock(), input, kUSDToGeoParamUnpack);
    aliasInnerKnob(_importPrimvars.lock(), input, kUSDToGeoParamImportPrimvars);
    aliasInnerKnob(_importAttributes.lock(), input, kUSDToGeoParamImportAttributes);
    aliasInnerKnob(_promoteConstants.lock(), input, kUSDToGeoParamPromoteConstants);
    aliasInnerKnob(_timeSample.lock(), input, kUSDToGeoParamTimeSample);
    aliasInnerKnob(_importFrame.lock(), input, kUSDToGeoParamImportFrame);
    aliasInnerKnob(_applyInverseUsdTransform.lock(), input, kUSDToGeoParamApplyInverseUsdTransform);
    aliasInnerKnob(_topologyAttributes.lock(), output, kGeoToUSDParamTopologyAttributes);
    aliasInnerKnob(_deactivateRemovedPrimitives.lock(), output, kGeoToUSDParamDeactivateRemovedPrimitives);
    aliasInnerKnob(_pathPrefix.lock(), output, kGeoToUSDParamPathPrefix);
} // USDGeoModify::createFixedSubGraph

EffectInstancePtr
USDGeoModify::getEditSource(const GeoToUSD* output) const
{
    NodePtr outputNode = getOutputNode();
    if (!output || !outputNode || (outputNode->getEffectInstance().get() != static_cast<const EffectInstance*>(output))) {
        return EffectInstancePtr();
    }
    NodePtr input = getInputNode();
    if (!input) {
        // Without it nothing says which prims the geometry came from, so the edit would silently
        // become a plain overlay.
        const_cast<USDGeoModify*>(this)->setPersistentMessage(eMessageTypeError,
                                                              tr("The %1 node inside is missing, so the edit cannot be put back in place.")
                                                                  .arg(QString::fromUtf8(PLUGINID_NATRON_USDTOGEO))
                                                                  .toStdString());

        return EffectInstancePtr();
    }

    return input->getEffectInstance();
}

void
USDGeoModify::setEditMessage(MessageTypeEnum type,
                             const std::string& message)
{
    if (message.empty()) {
        clearPersistentMessage(false);
    } else if (type == eMessageTypeInfo) {
        getNode()->setQuietInfoMessage(message);
    } else {
        setPersistentMessage(type, message);
    }
}

bool
USDGeoModify::isStageShownInGeometry() const
{
    KnobBoolPtr knob = _showStageInGeometry.lock();

    return knob && knob->getValue();
}

NodePtr
USDGeoModify::getSceneInputNode() const
{
    return getNode()->getInput(0);
}

std::string
USDGeoModify::getPrimitivesPattern() const
{
    return _primitives.getExpression();
}

std::shared_ptr<USDGeoModify>
USDGeoModify::enclosing(const NodePtr& node)
{
    NodeCollectionPtr collection = node ? node->getGroup() : NodeCollectionPtr();
    while (collection) {
        const NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(collection);
        if (!group) {
            break;
        }
        const std::shared_ptr<USDGeoModify> modify = std::dynamic_pointer_cast<USDGeoModify>(group);
        if (modify) {
            return modify;
        }
        const NodePtr groupNode = group->getNode();
        collection = groupNode ? groupNode->getGroup() : NodeCollectionPtr();
    }

    return std::shared_ptr<USDGeoModify>();
}

EffectInstance::RenderRoIRetCode
USDGeoModify::evaluateViewerContext(const GeoDetailConstPtr& detail,
                                    double time,
                                    ViewIdx view,
                                    const SceneEvaluationContext& context,
                                    RenderCancellation& cancel,
                                    GeoViewerContext* out,
                                    std::string* errorMessage)
{
    const NodePtr sceneNode = getSceneInputNode();
    const EffectInstancePtr scene = sceneNode ? sceneNode->getEffectInstance() : EffectInstancePtr();
    const NodePtr outputNode = getOutputNode();
    const EffectInstancePtr outputEffect = outputNode ? outputNode->getEffectInstance() : EffectInstancePtr();
    GeoToUSD* output = dynamic_cast<GeoToUSD*>(outputEffect.get());
    if (!scene || !scene->producesSceneData()) {
        *errorMessage = tr("Nothing is connected to the Scene input.").toStdString();

        return eRenderRoIRetCodeFailed;
    }
    if (!output) {
        *errorMessage = tr("The %1 node inside is missing.").arg(QString::fromUtf8(PLUGINID_NATRON_GEOTOUSD)).toStdString();

        return eRenderRoIRetCodeFailed;
    }

    SceneWriteBarrier::ReadScope read;
    RenderRoIRetCode code = scene->evaluateScene(EvaluateSceneArgs(time, view, context), &out->scene, errorMessage);
    if (code != eRenderRoIRetCodeOk) {
        return code;
    }
    if (cancel.check()) {
        return eRenderRoIRetCodeAborted;
    }
    const std::shared_ptr<GeoUsdConvertOptions> options = std::make_shared<GeoUsdConvertOptions>();
    code = output->previewEdit(detail, time, view, out->scene, context, cancel, options.get(), &out->optionsKey, &out->deactivated, errorMessage);
    if (code == eRenderRoIRetCodeOk) {
        out->options = options;
    }

    return code;
}

NATRON_NAMESPACE_EXIT
