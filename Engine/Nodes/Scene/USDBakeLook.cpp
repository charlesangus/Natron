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

#include "USDBakeLook.h"

#include <algorithm>
#include <vector>

#include <QStringList>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneLook.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

namespace {
std::string
describeUnloadedPayloads(const LookReport& report)
{
    if (report.unloadedPayloads.empty()) {
        return std::string();
    }

    return EffectInstance::tr("These prims have payloads that are not loaded, so the look below them is not baked: %1. "
                              "Load them in the viewer to see it; a USDWrite loads everything and bakes it.")
        .arg(SceneLook::namePaths(report.unloadedPayloads, report.unloadedPayloads.size()))
        .toStdString();
}

std::string
describeOtherFindings(const LookReport& report)
{
    QStringList lines;

    if (!report.instanceProxyBindings.empty()) {
        lines += EffectInstance::tr("These bindings sit inside instances, where USD ignores a binding laid over the instanced prim: %1")
                     .arg(SceneLook::namePaths(report.instanceProxyBindings, report.instanceProxyBindings.size()));
    }
    if (!report.unresolvedMaterials.empty()) {
        std::vector<PXR_NS::SdfPath> bindings;
        for (const LookUnresolvedMaterial& unresolved : report.unresolvedMaterials) {
            bindings.push_back(unresolved.binding);
        }
        lines += EffectInstance::tr("These bindings name no material on the stage: %1").arg(SceneLook::namePaths(bindings, bindings.size()));
    }
    if (!report.unresolvedCollections.empty()) {
        lines += EffectInstance::tr("These collections are named by a binding but not on the stage: %1").arg(SceneLook::namePaths(report.unresolvedCollections, report.unresolvedCollections.size()));
    }
    for (std::size_t i = 0; i < report.collisions.size() && i < (std::size_t)kLookMaxPathsNamed; ++i) {
        const LookCollision& collision = report.collisions[i];
        lines += EffectInstance::tr("%1 and %2 share a name; %2 is baked as %3.")
                     .arg(QString::fromStdString(collision.occupant.GetString()))
                     .arg(QString::fromStdString(collision.source.GetString()))
                     .arg(QString::fromStdString(collision.bakedAs.GetString()));
    }
    if (report.collisions.size() > (std::size_t)kLookMaxPathsNamed) {
        lines += EffectInstance::tr("%1 more materials were renamed.").arg((int)report.collisions.size() - kLookMaxPathsNamed);
    }

    return lines.join(QLatin1Char('\n')).toStdString();
}
} // anonymous namespace

USDBakeLook::USDBakeLook(NodePtr node)
    : NativeEffectBase(node)
{
}

USDBakeLook::~USDBakeLook()
{
}

const NodeSpec*
USDBakeLook::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDBakeLook::refreshKnobsEnabled()
{
    KnobChoicePtr location = _materialsLocation.lock();
    KnobStringPtr scope = _materialsScope.lock();

    if (location && scope) {
        scope->setAllDimensionsEnabled(location->getValue() == (int)eMaterialsLocationUnderRoot);
    }
}

bool
USDBakeLook::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    KnobChoicePtr location = _materialsLocation.lock();

    if (location && (k == location.get())) {
        refreshKnobsEnabled();

        return true;
    }

    return false;
}

void
USDBakeLook::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    refreshKnobsEnabled();
}

void
USDBakeLook::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobStringPtr rootPrim = createKnob<KnobString>(tr("Root Prim"));
    rootPrim->setName(kUSDBakeLookParamRootPrim);
    rootPrim->setHintToolTip(tr("The prim whose look is baked: the materials under it and every binding on it and its "
                                "descendants. / takes the whole scene."));
    rootPrim->setAnimationEnabled(false);
    rootPrim->setPrimPathHint(KnobString::ePrimPathHintPath);
    rootPrim->setDefaultValue(std::string("/"));
    page->addKnob(rootPrim);
    _rootPrim = rootPrim;

    KnobChoicePtr location = createKnob<KnobChoice>(tr("Materials Location"));
    location->setName(kUSDBakeLookParamMaterialsLocation);
    location->setHintToolTip(tr("Where the materials the root's prims bind from outside the root go in the look."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("underRoot", tr("Under Root").toStdString(),
                                       tr("Copied under the root, in the Materials Scope, so the look holds everything it "
                                          "binds. Two materials with one name get a numbered suffix.")
                                           .toStdString()));
        options.push_back(ChoiceOption("keepPaths", tr("Keep Paths").toStdString(),
                                       tr("Left at their own paths outside the root.").toStdString()));
        location->populateChoices(options);
    }
    location->setDefaultValue((int)eMaterialsLocationUnderRoot);
    location->setAnimationEnabled(false);
    page->addKnob(location);
    _materialsLocation = location;

    KnobStringPtr scope = createKnob<KnobString>(tr("Materials Scope"));
    scope->setName(kUSDBakeLookParamMaterialsScope);
    scope->setHintToolTip(tr("The name of the prim under the root that holds the materials moved in from outside it. Used "
                             "by Under Root only."));
    scope->setAnimationEnabled(false);
    scope->setDefaultValue(std::string(kLookDefaultMaterialsScope));
    page->addKnob(scope);
    _materialsScope = scope;

    KnobBoolPtr unbound = createKnob<KnobBool>(tr("Include Unbound Materials"));
    unbound->setName(kUSDBakeLookParamIncludeUnboundMaterials);
    unbound->setHintToolTip(tr("Also bake the materials under the root that nothing under it binds. Off bakes only the "
                               "materials in use."));
    unbound->setAnimationEnabled(false);
    unbound->setDefaultValue(true);
    page->addKnob(unbound);
    _includeUnboundMaterials = unbound;

    refreshKnobsEnabled();
}

StatusEnum
USDBakeLook::renderScene(const SceneRenderActionArgs& args,
                         ScenePayload* outputScene,
                         std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    KnobStringPtr rootKnob = _rootPrim.lock();
    KnobChoicePtr locationKnob = _materialsLocation.lock();
    KnobStringPtr scopeKnob = _materialsScope.lock();
    KnobBoolPtr unboundKnob = _includeUnboundMaterials.lock();

    if (!rootKnob || !locationKnob || !scopeKnob || !unboundKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    if (SceneOps::getLayers(upstream).empty()) {
        *errorMessage = tr("Connect a scene to bake the look of.").toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    LookBakeOptions options;
    const std::string rootText = rootKnob->getValue();
    if (rootText == "/") {
        options.root = PXR_NS::SdfPath::AbsoluteRootPath();
    } else if (!SceneNodeAuthoring::getPrimPath(rootKnob, &options.root, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    options.materialsLocation = (locationKnob->getValue() == (int)eMaterialsLocationKeepPaths) ? eLookMaterialsLocationKeepPaths : eLookMaterialsLocationUnderRoot;
    options.materialsScope = scopeKnob->getValue();
    options.includeUnboundMaterials = unboundKnob->getValue();
    options.aborted = [this]() {
        return aborted();
    };

    // The bake reads the stage the viewer composes, payloads loaded only as its load set says, so
    // a layer baked from part of the payloads is never reused for another load set.
    const SceneLoadSetPtr loadSet = args.context.loadSet;
    ContentHasher facts;
    facts.appendU64(upstream.getContentHash());
    facts.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        facts.appendU64(loadSet->getHash());
    }
    const U64 factsDigest = facts.finalize();

    ContentHasher digest;
    digest.appendU64(factsDigest);
    digest.appendString(options.root.GetString());
    digest.appendU64((U64)options.materialsLocation);
    digest.appendString(options.materialsScope);
    digest.appendBool(options.includeUnboundMaterials);
    const U64 findingsKey = digest.finalize();

    SceneLayerMemo::AuthorFunc author = [this, options, loadSet, findingsKey](const SceneLayerEdit& edit,
                                                                              std::string* error) {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(edit.upstream, loadSet, error);
        PXR_NS::UsdStageRefPtr source = lease.getStage();
        if (!source) {
            if (error->empty()) {
                *error = tr("USD could not compose the input scene.").toStdString();
            }

            return false;
        }
        SceneNodeAuthoring::authorLayerMetadata(edit);
        LookReport report;
        if (!SceneLook::bakeLookInto(source, options, edit.layer, &report, error)) {
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(_findingsMutex);
            if (_findings.size() > 16) {
                _findings.clear();
            }
            Findings& findings = _findings[findingsKey];
            findings.unloadedPayloads = describeUnloadedPayloads(report);
            findings.others = describeOtherFindings(report);
        }

        return true;
    };

    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = factsDigest;
    reads.frameRange = false;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        if (aborted()) {
            return eStatusFailed;
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    QStringList warnings;
    if (!SceneOps::hasContext(upstream)) {
        warnings += tr("Nothing above this node is marked as context, so a USDWrite will include the upstream stage as well "
                       "as the look. Add a USDLayerBreak before this node to write a file holding only the look.");
    }
    {
        std::lock_guard<std::mutex> lock(_findingsMutex);
        const std::map<U64, Findings>::const_iterator found = _findings.find(findingsKey);
        const bool forViewer = (args.context.id != 0) || !args.context.includesEverything();
        if (forViewer) {
            _viewerUnloadedPayloads = (found != _findings.end()) ? found->second.unloadedPayloads : std::string();
        }
        if (found != _findings.end() && !found->second.others.empty()) {
            warnings += QString::fromStdString(found->second.others);
        }
        if (!_viewerUnloadedPayloads.empty()) {
            warnings += QString::fromStdString(_viewerUnloadedPayloads);
        }
    }
    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDBakeLook::renderScene

NATRON_NAMESPACE_EXIT
