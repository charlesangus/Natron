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

#include "USDComponentGeometry.h"

#include <vector>

#include <QStringList>

#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneComponent.h"
#include "Engine/Nodes/Scene/SceneLook.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kInputCount = 3;

struct PurposeScope {
    int input;
    const char* name;
    const PXR_NS::TfToken* purpose;
};

std::string
describeInstances(const std::vector<PXR_NS::SdfPath>& paths)
{
    if (paths.empty()) {
        return std::string();
    }

    return EffectInstance::tr("These prims are instances, which are copied as plain prims: %1")
        .arg(SceneLook::namePaths(paths, paths.size()))
        .toStdString();
}

std::string
describeUnloadedPayloads(const std::vector<PXR_NS::SdfPath>& paths)
{
    if (paths.empty()) {
        return std::string();
    }

    return EffectInstance::tr("These prims have payloads that are not loaded, so their geometry is not captured in this view: %1. "
                              "A publish through USDComponentOutput loads everything and captures it.")
        .arg(SceneLook::namePaths(paths, paths.size()))
        .toStdString();
}

std::string
describeClearedKinds(const std::vector<PXR_NS::SdfPath>& paths)
{
    if (paths.empty()) {
        return std::string();
    }

    return EffectInstance::tr("The model kind of these prims was cleared, since nothing below the component's root is a model: %1")
        .arg(SceneLook::namePaths(paths, paths.size()))
        .toStdString();
}
} // anonymous namespace

USDComponentGeometry::USDComponentGeometry(NodePtr node)
    : NativeEffectBase(node)
{
}

USDComponentGeometry::~USDComponentGeometry()
{
}

const NodeSpec*
USDComponentGeometry::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
USDComponentGeometry::getDefaultVariantName() const
{
    const std::string scriptName = getScriptName_mt_safe();

    return scriptName.empty() ? std::string("Geometry") : scriptName;
}

void
USDComponentGeometry::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_variantName.lock(), getDefaultVariantName());
}

void
USDComponentGeometry::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobStringPtr variantName = createKnob<KnobString>(tr("Variant Name"));
    variantName->setName(kUSDComponentGeometryParamVariantName);
    variantName->setHintToolTip(tr("The name this geometry has as a variant of the component's geometry. It follows the node's "
                                   "name until you type another."));
    variantName->setAnimationEnabled(false);
    variantName->setDefaultValue(getDefaultVariantName());
    page->addKnob(variantName);
    _variantName = variantName;

    KnobBoolPtr enforce = createKnob<KnobBool>(tr("Enforce Kind Hierarchy"));
    enforce->setName(kUSDComponentGeometryParamEnforceKindHierarchy);
    enforce->setHintToolTip(tr("Clear the model kind of every prim copied below the component's root, so that nothing "
                               "below the root claims to be a model. A component's root is its only model."));
    enforce->setAnimationEnabled(false);
    enforce->setDefaultValue(true);
    page->addKnob(enforce);
    _enforceKindHierarchy = enforce;
}

StatusEnum
USDComponentGeometry::renderScene(const SceneRenderActionArgs& args,
                                  ScenePayload* outputScene,
                                  std::string* errorMessage)
{
    KnobStringPtr nameKnob = _variantName.lock();
    KnobBoolPtr enforceKnob = _enforceKindHierarchy.lock();

    if (!nameKnob || !enforceKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }

    ScenePayload inputs[kInputCount];
    for (int i = 0; i < kInputCount; ++i) {
        inputs[i] = args.getInputScene(i);
    }
    if (SceneOps::getLayers(inputs[kUSDComponentGeometryInputRender]).empty()) {
        *errorMessage = tr("Connect the scene holding the geometry to the Render input.").toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const std::string variantName = nameKnob->getValue();
    std::string whyNot;
    if (!PXR_NS::SdfSchema::IsValidVariantIdentifier(variantName).IsAllowed(&whyNot)) {
        *errorMessage = tr("\"%1\" is not a valid variant name: %2").arg(QString::fromStdString(variantName)).arg(QString::fromStdString(whyNot)).toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const bool enforceKinds = enforceKnob->getValue();
    const bool splitPurposes = !SceneOps::getLayers(inputs[kUSDComponentGeometryInputProxy]).empty() || !SceneOps::getLayers(inputs[kUSDComponentGeometryInputSimProxy]).empty();

    // The copy reads the stage the viewer composes, payloads loaded only as its load set says, so
    // a layer copied from part of the payloads is never reused for another load set.
    const SceneLoadSetPtr loadSet = args.context.loadSet;
    ContentHasher facts;
    for (int i = 0; i < kInputCount; ++i) {
        const bool connected = !SceneOps::getLayers(inputs[i]).empty();
        facts.appendBool(connected);
        if (connected) {
            facts.appendU64(inputs[i].getContentHash());
        }
    }
    facts.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        facts.appendU64(loadSet->getHash());
    }
    const U64 factsDigest = facts.finalize();

    ContentHasher digest;
    digest.appendU64(factsDigest);
    digest.appendBool(enforceKinds);
    const U64 findingsKey = digest.finalize();

    SceneLayerMemo::AuthorFunc author = [this, inputs, enforceKinds, splitPurposes, loadSet, findingsKey](const SceneLayerEdit& edit,
                                                                                                          std::string* error) {
        static const PurposeScope purposeScopes[] = {
            { kUSDComponentGeometryInputRender, "render", &PXR_NS::UsdGeomTokens->render },
            { kUSDComponentGeometryInputProxy, "proxy", &PXR_NS::UsdGeomTokens->proxy },
            { kUSDComponentGeometryInputSimProxy, "simproxy", &PXR_NS::UsdGeomTokens->guide },
        };
        const PXR_NS::SdfPath assetPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kComponentWorkingRoot));
        const PXR_NS::SdfPath geoPath = assetPath.AppendChild(PXR_NS::TfToken(kComponentGeometryScope));

        {
            PXR_NS::UsdStageRefPtr scaffold = SceneNodeAuthoring::openLayerStage(edit, error);
            if (!scaffold) {
                return false;
            }
            if (!scaffold->DefinePrim(assetPath, PXR_NS::TfToken("Xform")) || !scaffold->DefinePrim(geoPath, PXR_NS::TfToken("Scope"))) {
                *error = tr("USD could not author %1.").arg(QString::fromStdString(geoPath.GetString())).toStdString();

                return false;
            }
            if (splitPurposes) {
                for (const PurposeScope& scope : purposeScopes) {
                    if (SceneOps::getLayers(inputs[scope.input]).empty()) {
                        continue;
                    }
                    const PXR_NS::UsdPrim prim = scaffold->DefinePrim(geoPath.AppendChild(PXR_NS::TfToken(scope.name)), PXR_NS::TfToken("Scope"));
                    if (!prim || !PXR_NS::UsdGeomImageable(prim).CreatePurposeAttr(PXR_NS::VtValue(*scope.purpose))) {
                        *error = tr("USD could not author the %1 scope.").arg(QString::fromUtf8(scope.name)).toStdString();

                        return false;
                    }
                }
            }
        }

        ComponentCopyOptions options;
        options.clearModelKinds = enforceKinds;
        options.aborted = [this]() {
            return aborted();
        };
        ComponentCopyReport total;
        for (const PurposeScope& scope : purposeScopes) {
            if (SceneOps::getLayers(inputs[scope.input]).empty()) {
                continue;
            }
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(inputs[scope.input], loadSet, error);
            PXR_NS::UsdStageRefPtr source = lease.getStage();
            if (!source) {
                if (error->empty()) {
                    *error = tr("USD could not compose the input scene.").toStdString();
                }

                return false;
            }
            ComponentCopyReport report;
            const PXR_NS::SdfPath target = splitPurposes ? geoPath.AppendChild(PXR_NS::TfToken(scope.name)) : geoPath;
            if (!SceneComponent::copyComposedRoots(source, target, edit.layer, options, &report, error)) {
                return false;
            }
            total.instances.insert(total.instances.end(), report.instances.begin(), report.instances.end());
            total.unloadedPayloads.insert(total.unloadedPayloads.end(), report.unloadedPayloads.begin(), report.unloadedPayloads.end());
            total.clearedKinds.insert(total.clearedKinds.end(), report.clearedKinds.begin(), report.clearedKinds.end());
            if (!splitPurposes) {
                break;
            }
        }
        edit.layer->SetDefaultPrim(PXR_NS::TfToken(kComponentWorkingRoot));
        {
            std::lock_guard<std::mutex> lock(_findingsMutex);
            // Dropping one entry keeps the findings of the other load sets in use.
            while (_findings.size() > 16) {
                _findings.erase(_findings.begin());
            }
            Findings& findings = _findings[findingsKey];
            findings.instances = describeInstances(total.instances);
            findings.unloadedPayloads = describeUnloadedPayloads(total.unloadedPayloads);
            findings.clearedKinds = describeClearedKinds(total.clearedKinds);
        }

        return true;
    };

    // A stack of its own: the layer is emitted over an empty one, so nothing of the inputs'
    // stacks goes below it, and the author reads the inputs through the facts digest.
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = factsDigest;
    reads.frameRange = false;
    ScenePayload emitted;
    if (!emitSceneLayer(ScenePayload(), reads, author, &emitted, errorMessage)) {
        if (aborted()) {
            return eStatusFailed;
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    SceneComponentPart part;
    part.part = SceneComponentPart::eComponentPartGeometry;
    part.variantSet = kComponentGeometryVariantSet;
    part.variantName = variantName;
    *outputScene = SceneOps::tagComponentPart(emitted, part);

    QStringList warnings;
    {
        std::lock_guard<std::mutex> lock(_findingsMutex);
        const std::map<U64, Findings>::const_iterator found = _findings.find(findingsKey);
        const bool forViewer = (args.context.id != 0) || !args.context.includesEverything();
        if (forViewer) {
            _viewerUnloadedPayloads = (found != _findings.end()) ? found->second.unloadedPayloads : std::string();
        }
        if (found != _findings.end()) {
            for (const std::string* line : { &found->second.instances, &found->second.clearedKinds }) {
                if (!line->empty()) {
                    warnings += QString::fromStdString(*line);
                }
            }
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
} // USDComponentGeometry::renderScene

NATRON_NAMESPACE_EXIT
