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

#include "USDConfigureLayer.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerCustomData.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CustomDataRows.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

struct USDConfigureLayer::Knobs {
    KnobChoiceWPtr appliesTo;
    KnobStringWPtr savePath;
    KnobStringWPtr defaultPrim;
    KnobStringWPtr comment;
    KnobDoubleWPtr startTime;
    KnobDoubleWPtr endTime;
    KnobDoubleWPtr timeCodesPerSecond;
    KnobDoubleWPtr framesPerSecond;
    KnobChoiceWPtr upAxis;
    KnobDoubleWPtr metersPerUnit;
    KnobFileWPtr colorConfiguration;
    KnobStringWPtr colorManagementSystem;
    KnobStringWPtr renderSettingsPrimPath;
    KnobLayerCustomDataWPtr customData;
    KnobLayerCustomDataWPtr stageVariables;
    AuthoredKnobSet authored;
};

USDConfigureLayer::USDConfigureLayer(NodePtr node)
    : NativeEffectBase(node)
    , _knobs(new Knobs)
{
}

USDConfigureLayer::~USDConfigureLayer()
{
}

const NodeSpec*
USDConfigureLayer::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDConfigureLayer::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobChoicePtr appliesTo = createKnob<KnobChoice>(tr("Applies To"));
    appliesTo->setName(kUSDConfigureLayerParamAppliesTo);
    appliesTo->setHintToolTip(tr("Which layers go into the file this node configures."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("preceding", tr("Preceding Layers").toStdString(),
                                       tr("The layers added before this node, back to the last read file, merge, break or "
                                          "region. Across a merge it gathers every branch's unclaimed layers.")
                                           .toStdString()));
        options.push_back(ChoiceOption("following", tr("Following Layers").toStdString(),
                                       tr("The layers added after this node, up to a USDLayerEnd, a merge, a break or the "
                                          "USDWrite.")
                                           .toStdString()));
        appliesTo->populateChoices(options);
    }
    appliesTo->setDefaultValue((int)eAppliesToPreceding);
    appliesTo->setAnimationEnabled(false);
    page->addKnob(appliesTo);
    _knobs->appliesTo = appliesTo;

    KnobStringPtr savePath = createKnob<KnobString>(tr("Save Path"));
    savePath->setName(kUSDConfigureLayerParamSavePath);
    savePath->setHintToolTip(tr("The file the layers are written to. A relative path is relative to the USDWrite's output "
                                "directory, and the USDWrite's path variables apply. Blank, the layers are written into the "
                                "file of the region around them, with this node's metadata."));
    savePath->setAnimationEnabled(false);
    page->addKnob(savePath);
    _knobs->savePath = savePath;

    KnobStringPtr defaultPrim = createKnob<KnobString>(tr("Default Prim"));
    defaultPrim->setName(kUSDConfigureLayerParamDefaultPrim);
    defaultPrim->setHintToolTip(tr("The name of the root prim a reference to the file targets when it names none."));
    defaultPrim->setAnimationEnabled(false);
    _knobs->authored.add(this, page, defaultPrim);
    _knobs->defaultPrim = defaultPrim;

    KnobStringPtr comment = createKnob<KnobString>(tr("Comment"));
    comment->setName(kUSDConfigureLayerParamComment);
    comment->setHintToolTip(tr("Free text stored in the file's header."));
    comment->setAnimationEnabled(false);
    comment->setAsMultiLine();
    _knobs->authored.add(this, page, comment);
    _knobs->comment = comment;

    struct DoubleField {
        KnobDoubleWPtr* slot;
        const char* name;
        QString label;
        QString hint;
        double value;
    };
    const DoubleField doubles[] = {
        { &_knobs->startTime, kUSDConfigureLayerParamStartTime, tr("Start Time"), tr("The file's first time code."), 1. },
        { &_knobs->endTime, kUSDConfigureLayerParamEndTime, tr("End Time"), tr("The file's last time code."), 1. },
        { &_knobs->timeCodesPerSecond, kUSDConfigureLayerParamTimeCodesPerSecond, tr("Time Codes Per Second"),
          tr("How many time codes make one second of the file's animation. It sets the rate of this layer and "
             "the one later nodes see; existing samples are never rescaled."),
          24. },
        { &_knobs->framesPerSecond, kUSDConfigureLayerParamFramesPerSecond, tr("Frames Per Second"),
          tr("The playback rate the file suggests."), 24. },
    };
    for (const DoubleField& field : doubles) {
        KnobDoublePtr knob = createKnob<KnobDouble>(field.label);
        knob->setName(field.name);
        knob->setHintToolTip(field.hint);
        knob->setDefaultValue(field.value);
        knob->setAnimationEnabled(false);
        _knobs->authored.add(this, page, knob);
        *field.slot = knob;
    }

    KnobChoicePtr upAxis = createKnob<KnobChoice>(tr("Up Axis"));
    upAxis->setName(kUSDConfigureLayerParamUpAxis);
    upAxis->setHintToolTip(tr("The axis that points up in the file's scene."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("Y", "Y", ""));
        options.push_back(ChoiceOption("Z", "Z", ""));
        upAxis->populateChoices(options);
    }
    upAxis->setDefaultValue((int)SceneMetadata::eUpAxisY);
    upAxis->setAnimationEnabled(false);
    _knobs->authored.add(this, page, upAxis);
    _knobs->upAxis = upAxis;

    KnobDoublePtr metersPerUnit = createKnob<KnobDouble>(tr("Meters Per Unit"));
    metersPerUnit->setName(kUSDConfigureLayerParamMetersPerUnit);
    metersPerUnit->setHintToolTip(tr("The length of one scene unit in the file, in meters."));
    metersPerUnit->setDefaultValue(0.01);
    metersPerUnit->setAnimationEnabled(false);
    _knobs->authored.add(this, page, metersPerUnit);
    _knobs->metersPerUnit = metersPerUnit;

    KnobFilePtr colorConfiguration = createKnob<KnobFile>(tr("Color Configuration"));
    colorConfiguration->setName(kUSDConfigureLayerParamColorConfiguration);
    colorConfiguration->setHintToolTip(tr("The colour management configuration the file's colour spaces refer to."));
    colorConfiguration->setAnimationEnabled(false);
    _knobs->authored.add(this, page, colorConfiguration);
    _knobs->colorConfiguration = colorConfiguration;

    KnobStringPtr colorManagementSystem = createKnob<KnobString>(tr("Color Management System"));
    colorManagementSystem->setName(kUSDConfigureLayerParamColorManagementSystem);
    colorManagementSystem->setHintToolTip(tr("The colour management system that reads the colour configuration, such as OCIO."));
    colorManagementSystem->setAnimationEnabled(false);
    _knobs->authored.add(this, page, colorManagementSystem);
    _knobs->colorManagementSystem = colorManagementSystem;

    KnobStringPtr renderSettingsPrimPath = createKnob<KnobString>(tr("Render Settings Prim Path"));
    renderSettingsPrimPath->setName(kUSDConfigureLayerParamRenderSettingsPrimPath);
    renderSettingsPrimPath->setHintToolTip(tr("The path of the render settings prim a renderer uses when told none."));
    renderSettingsPrimPath->setAnimationEnabled(false);
    _knobs->authored.add(this, page, renderSettingsPrimPath);
    _knobs->renderSettingsPrimPath = renderSettingsPrimPath;

    KnobLayerCustomDataPtr customData = createKnob<KnobLayerCustomData>(tr("Custom Data"));
    customData->setName(kUSDConfigureLayerParamCustomData);
    customData->setHintToolTip(tr("Entries stored in the file's custom data, one per row. Type is one of String, String Array, "
                                  "Token, Token Array, Float, Integer and Boolean. Array values are separated by spaces; a "
                                  "String Array item holding spaces is quoted."));
    page->addKnob(customData);
    _knobs->customData = customData;

    KnobLayerCustomDataPtr stageVariables = createKnob<KnobLayerCustomData>(tr("Stage Variables"));
    stageVariables->setName(kUSDConfigureLayerParamStageVariables);
    stageVariables->setHintToolTip(tr("Variables that expressions in the scene's asset paths and variant selections read as ${NAME}, "
                                      "one per row. Type is one of String, String Array, Token, Token Array, Integer and Boolean; "
                                      "tokens are stored as strings. Array values are separated by spaces; a String Array item "
                                      "holding spaces is quoted. They hold for the whole scene from this node on, and a later "
                                      "node's value replaces an earlier one's of the same name."));
    page->addKnob(stageVariables);
    _knobs->stageVariables = stageVariables;
} // USDConfigureLayer::initializeKnobs

bool
USDConfigureLayer::knobChanged(KnobI* k,
                               ValueChangedReasonEnum reason,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    return _knobs->authored.onKnobChanged(k, reason);
}

StatusEnum
USDConfigureLayer::renderScene(const SceneRenderActionArgs& args,
                               ScenePayload* outputScene,
                               std::string* errorMessage)
{
    const ScenePayload input = args.getInputScene(0);
    const std::string node = getNode()->getFullyQualifiedName();

    SceneLayerRegionSettings settings;
    settings.node = node;
    KnobStringPtr savePath = _knobs->savePath.lock();
    if (savePath) {
        settings.savePath = savePath->getValue();
    }
    _knobs->authored.forEachAuthored([&](const KnobIPtr& knob) {
        const std::string& name = knob->getName();
        if (KnobString* text = dynamic_cast<KnobString*>(knob.get())) {
            const std::string value = text->getValue();
            if (name == kUSDConfigureLayerParamDefaultPrim) {
                settings.defaultPrim = value;
            } else if (name == kUSDConfigureLayerParamComment) {
                settings.comment = value;
            } else if (name == kUSDConfigureLayerParamColorManagementSystem) {
                settings.colorManagementSystem = value;
            } else if (name == kUSDConfigureLayerParamRenderSettingsPrimPath) {
                settings.renderSettingsPrimPath = value;
            }
        } else if (KnobFile* file = dynamic_cast<KnobFile*>(knob.get())) {
            settings.colorConfiguration = file->getValue();
        } else if (KnobDouble* number = dynamic_cast<KnobDouble*>(knob.get())) {
            const double value = number->getValue();
            if (name == kUSDConfigureLayerParamStartTime) {
                settings.startTime = value;
            } else if (name == kUSDConfigureLayerParamEndTime) {
                settings.endTime = value;
            } else if (name == kUSDConfigureLayerParamTimeCodesPerSecond) {
                settings.timeCodesPerSecond = value;
            } else if (name == kUSDConfigureLayerParamFramesPerSecond) {
                settings.framesPerSecond = value;
            } else if (name == kUSDConfigureLayerParamMetersPerUnit) {
                settings.metersPerUnit = value;
            }
        } else if (KnobChoice* choice = dynamic_cast<KnobChoice*>(knob.get())) {
            settings.upAxis = (choice->getValue() == (int)SceneMetadata::eUpAxisZ) ? SceneMetadata::eUpAxisZ : SceneMetadata::eUpAxisY;
        }
    });

    if (settings.metersPerUnit && (*settings.metersPerUnit <= 0.)) {
        *errorMessage = tr("Meters Per Unit must be greater than zero.").toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    if (!CustomDataRows::parseRows(_knobs->customData.lock(), tr("Custom Data").toStdString(), &settings.customData, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const std::string variablesLabel = tr("Stage Variables").toStdString();
    if (!CustomDataRows::parseRows(_knobs->stageVariables.lock(), variablesLabel, &settings.expressionVariables, errorMessage)
        || !CustomDataRows::toExpressionVariables(variablesLabel, &settings.expressionVariables, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    // Set once the layer is emitted, which can set an error of its own.
    QStringList warnings;
    {
        AppInstancePtr app = getApp();
        ProjectPtr project = app ? app->getProject() : ProjectPtr();
        if (project && settings.upAxis) {
            const SceneMetadata::UpAxisEnum projectAxis = project->isProjectUpAxisZ() ? SceneMetadata::eUpAxisZ : SceneMetadata::eUpAxisY;
            if (*settings.upAxis != projectAxis) {
                warnings << tr("Layer says %1-up; the project is %2-up; nothing is converted.")
                                .arg(QLatin1Char((*settings.upAxis == SceneMetadata::eUpAxisZ) ? 'Z' : 'Y'))
                                .arg(QLatin1Char((projectAxis == SceneMetadata::eUpAxisZ) ? 'Z' : 'Y'));
            }
        }
        if (project && settings.metersPerUnit) {
            const double projectUnits = project->getProjectMetersPerUnit();
            if (std::abs(*settings.metersPerUnit - projectUnits) > 1e-9 * std::max(std::abs(*settings.metersPerUnit), std::abs(projectUnits))) {
                warnings << tr("Layer says %1 meters per unit; the project is %2; nothing is converted.")
                                .arg(*settings.metersPerUnit, 0, 'g', 9)
                                .arg(projectUnits, 0, 'g', 9);
            }
        }
    }
    if (settings.startTime && settings.endTime && (*settings.startTime > *settings.endTime)) {
        warnings << tr("Start Time %1 is after End Time %2; both are authored as given.")
                        .arg(*settings.startTime, 0, 'g', 9)
                        .arg(*settings.endTime, 0, 'g', 9);
    }
    if (settings.defaultPrim && !settings.defaultPrim->empty()) {
        // Looked up on the evaluation's own load set, so that no payload is loaded for it.
        std::string name = *settings.defaultPrim;
        if (name.front() == '/') {
            name.erase(0, 1);
        }
        bool found = false;
        bool checked = false;
        if (!input.isEmpty()) {
            std::string lookupError;
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(input, args.getInputContext(0).loadSet, &lookupError);
            const PXR_NS::UsdStageRefPtr stage = lease.getStage();
            if (stage) {
                checked = true;
                found = bool(stage->GetPrimAtPath(PXR_NS::SdfPath("/" + name)));
            }
        } else {
            checked = true;
        }
        if (checked && !found) {
            warnings << tr("Default Prim %1 is not found in the loaded scene; it is authored anyway.").arg(QString::fromStdString(*settings.defaultPrim));
        }
    }
    const auto publishWarnings = [this, &warnings]() {
        if (warnings.isEmpty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
        }
    };

    KnobChoicePtr appliesTo = _knobs->appliesTo.lock();
    const bool following = appliesTo && (appliesTo->getValue() == (int)eAppliesToFollowing);
    const SceneLayerRegionPtr open = SceneOps::getInnermostOpenRegion(input);
    // A region a USDLayerBegin opened has no settings until a node inside it configures it.
    const bool openIsBare = open && open->settings.node.empty();

    // The colour fields and the save path concern only the files a write makes.
    SceneLayerRegionSettings live = settings;
    live.node.clear();
    live.savePath.clear();
    live.colorConfiguration.reset();
    live.colorManagementSystem.reset();
    const auto emitMetadataLayer = [this, &live, errorMessage](const ScenePayload& upstream, ScenePayload* emitted) {
        if (live.isEmpty()) {
            *emitted = upstream;

            return true;
        }
        ContentHasher facts;
        SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
        facts.appendU64(live.hash());
        SceneLayerReads reads;
        reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        reads.factsDigest = facts.finalize();
        reads.frameRange = false;
        const SceneLayerMemo::AuthorFunc author = [live](const SceneLayerEdit& edit, std::string* /*error*/) {
            SceneNodeAuthoring::authorExplicitLayerMetadata(edit, live);

            return true;
        };
        if (!emitSceneLayer(upstream, reads, author, emitted, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return false;
        }

        return true;
    };

    // The metadata layer never counts towards which region is configured: both tests read the input.
    const std::size_t openEntries = openIsBare ? SceneOps::countRegionEntries(input, open.get()) : 0;

    if (following) {
        const ScenePayload opened = (openIsBare && (openEntries == 0)) ? SceneOps::setOpenRegionSettings(input, settings)
                                                                       : SceneOps::openRegion(input, node, settings);

        // Emitted once the region is open, so that the layer belongs to it.
        if (!emitMetadataLayer(opened, outputScene)) {
            return eStatusFailed;
        }
        publishWarnings();

        return eStatusOK;
    }

    const bool configuresOpen = openIsBare && (openEntries == SceneOps::getPrecedingRun(input).size());
    // Emitted first, so that the region gathers the layer with the ones it configures.
    ScenePayload gathered;
    if (!emitMetadataLayer(input, &gathered)) {
        return eStatusFailed;
    }
    *outputScene = configuresOpen ? SceneOps::setOpenRegionSettings(gathered, settings) : SceneOps::claimPreceding(gathered, node, settings);
    publishWarnings();

    return eStatusOK;
} // USDConfigureLayer::renderScene

NATRON_NAMESPACE_EXIT
