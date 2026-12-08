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

#include "USDComponentMaterial.h"

#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

#include <QStringList>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneComponent.h"
#include "Engine/Nodes/Scene/SceneFileSource.h"
#include "Engine/Nodes/Scene/SceneLook.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

NATRON_NAMESPACE_ENTER

namespace {
QStringList
describeBake(const LookReport& report)
{
    QStringList lines;

    if (!report.unloadedPayloads.empty()) {
        lines += EffectInstance::tr("These prims of the look have payloads that are not loaded, so nothing below them is read: %1")
                     .arg(SceneLook::namePaths(report.unloadedPayloads, report.unloadedPayloads.size()));
    }
    if (!report.unresolvedMaterials.empty()) {
        std::vector<PXR_NS::SdfPath> bindings;
        for (const LookUnresolvedMaterial& unresolved : report.unresolvedMaterials) {
            bindings.push_back(unresolved.binding);
        }
        lines += EffectInstance::tr("These bindings of the look name no material: %1")
                     .arg(SceneLook::namePaths(bindings, bindings.size()));
    }
    if (!report.unresolvedCollections.empty()) {
        lines += EffectInstance::tr("These collections the look binds are not in the scene: %1")
                     .arg(SceneLook::namePaths(report.unresolvedCollections, report.unresolvedCollections.size()));
    }

    return lines;
}

// The default prim of a stack: the payload's own, else the strongest layer's that names one.
std::string
stackDefaultPrim(const ScenePayload& scene)
{
    std::string defaultPrim = scene.getMetadata().defaultPrim;
    const std::vector<SceneLayerEntry> entries = SceneOps::getLayers(scene);

    for (std::vector<SceneLayerEntry>::const_reverse_iterator it = entries.rbegin(); defaultPrim.empty() && (it != entries.rend()); ++it) {
        if (it->layer && it->layer->HasDefaultPrim()) {
            defaultPrim = it->layer->GetDefaultPrim().GetString();
        }
    }

    return defaultPrim;
}

struct BakedLook {
    PXR_NS::SdfLayerRefPtr layer;
    PXR_NS::SdfPath sourceRoot;
    std::string warnings;
};

// The look on stage, whose payloads stay as they are, baked at explicitRoot, else /ASSET, else
// the default prim.
bool
bakeFromStage(const PXR_NS::UsdStageRefPtr& stage,
              const PXR_NS::SdfPath& explicitRoot,
              const std::string& defaultPrim,
              const std::function<bool()>& aborted,
              BakedLook* baked,
              std::string* errorMessage)
{
    PXR_NS::SdfPath root = explicitRoot;
    const PXR_NS::SdfPath assetPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kComponentWorkingRoot));

    if (root.IsEmpty()) {
        if (stage->GetPrimAtPath(assetPath)) {
            root = assetPath;
        } else if (!defaultPrim.empty() && PXR_NS::SdfPath::IsValidIdentifier(defaultPrim)) {
            root = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(defaultPrim));
        } else {
            *errorMessage = EffectInstance::tr("The look has no /%1 prim and no default prim: set Source Root to the prim of the look to use.")
                                .arg(QString::fromUtf8(kComponentWorkingRoot))
                                .toStdString();

            return false;
        }
    }
    LookBakeOptions options;
    options.root = root;
    options.materialsLocation = eLookMaterialsLocationUnderRoot;
    options.materialsScope = kComponentMaterialScope;
    options.includeOvers = true;
    options.aborted = aborted;
    LookReport report;
    baked->layer = SceneLook::bakeLook(stage, options, &report, errorMessage);
    if (!baked->layer) {
        return false;
    }
    baked->sourceRoot = root;
    baked->warnings = describeBake(report).join(QLatin1Char('\n')).toStdString();

    return true;
}
} // anonymous namespace

struct USDComponentMaterial::Memo {
    std::mutex mutex;
    U64 bakeKey = 0;
    BakedLook baked;
    // The last name matches, by a digest of the look, the scene and the targets they were found for.
    U64 namesKey = 0;
    std::map<PXR_NS::SdfPath, std::map<PXR_NS::SdfPath, PXR_NS::SdfPathVector>> named;
    LookNameReport nameReport;
    // What the check of one result found, by a digest of the result and what was applied: the
    // check composes the result, which a re-evaluation of the same stack need not do again.
    std::map<U64, std::string> findings;
};

USDComponentMaterial::USDComponentMaterial(NodePtr node)
    : NativeEffectBase(node)
    , _memo(new Memo())
{
}

USDComponentMaterial::~USDComponentMaterial()
{
}

const NodeSpec*
USDComponentMaterial::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
USDComponentMaterial::getDefaultVariantName() const
{
    const std::string scriptName = getScriptName_mt_safe();

    return scriptName.empty() ? std::string("Material") : scriptName;
}

void
USDComponentMaterial::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_variantName.lock(), getDefaultVariantName());
}

void
USDComponentMaterial::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobFilePtr file = createKnob<KnobFile>(tr("File"));
    file->setName(kUSDComponentMaterialParamFile);
    file->setHintToolTip(tr("The look file to take the materials from, such as a USDWrite of a USDBakeLook wrote. Unused while "
                            "the Look input is connected."));
    file->setFileExtensions({ "usd", "usda", "usdc", "usdz" });
    file->setAnimationEnabled(false);
    page->addKnob(file);
    _file = file;

    KnobButtonPtr reload = file->createReloadButton(kUSDComponentMaterialParamReload,
                                                    tr("Reads the look file again, and every file it sublayers, references or "
                                                       "loads as a payload, so the look changed on disk is what the node uses. "
                                                       "Renders reading scenes are stopped or waited for first."));
    page->addKnob(reload);
    _reload = reload;

    KnobStringPtr sourceRoot = createKnob<KnobString>(tr("Source Root"));
    sourceRoot->setName(kUSDComponentMaterialParamSourceRoot);
    sourceRoot->setHintToolTip(tr("The prim of the look whose materials and bindings the component takes, such as /chair. Empty "
                                  "takes /ASSET when the look has it, else the look's default prim."));
    sourceRoot->setAnimationEnabled(false);
    sourceRoot->setPrimPathHint(KnobString::ePrimPathHintPath);
    page->addKnob(sourceRoot);
    _sourceRoot = sourceRoot;

    _targetPattern.create(this, page, kUSDComponentMaterialParamTargetPattern, tr("Target Pattern"),
                          tr("The prims of the Scene input the look's bindings land on, each getting its own copy of them, "
                             "such as /ASSET/geo//chair. Empty takes /ASSET/geo//<leaf>, where <leaf> is the last name of the "
                             "source root the look resolves to: a look baked at /chair lands on every prim named chair "
                             "under /ASSET/geo, such as /ASSET/geo/render/chair and /ASSET/geo/proxy/chair; a look whose "
                             "source root is /ASSET lands on /ASSET. A match inside another match is dropped, so a "
                             "/ASSET/geo/render/chair/chair under /ASSET/geo/render/chair gets the look only through its "
                             "parent. The look's materials land once directly under /ASSET/mtl, whatever the pattern "
                             "matches."));

    KnobChoicePtr matchBy = createKnob<KnobChoice>(tr("Match By"));
    matchBy->setName(kUSDComponentMaterialParamMatchBy);
    matchBy->setHintToolTip(tr("How the look's prims under the source root find the prims they bind under each target."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("path", tr("Path").toStdString(),
                                       tr("At the same path under the target as under the source root: the look's /chair/seat "
                                          "binds /ASSET/geo/render/chair/seat.")
                                           .toStdString()));
        options.push_back(ChoiceOption("name", tr("Name").toStdString(),
                                       tr("At every prim under the target with the same name, wherever it sits: the look's "
                                          "/chair/seat binds /ASSET/geo/render/stool/legs/seat. A GeomSubset binds the subset of "
                                          "that name under a prim named like the look's parent. A binding on the source root "
                                          "binds the target itself.")
                                           .toStdString()));
        matchBy->populateChoices(options);
    }
    matchBy->setDefaultValue((int)eLookMatchPath);
    matchBy->setAnimationEnabled(false);
    page->addKnob(matchBy);
    _matchBy = matchBy;

    KnobStringPtr variantSet = createKnob<KnobString>(tr("Variant Set"));
    variantSet->setName(kUSDComponentMaterialParamVariantSet);
    variantSet->setHintToolTip(tr("The variant set of the component's materials that this look is a variant of."));
    variantSet->setAnimationEnabled(false);
    variantSet->setDefaultValue(kComponentMaterialVariantSet);
    page->addKnob(variantSet);
    _variantSet = variantSet;

    KnobStringPtr variantName = createKnob<KnobString>(tr("Variant Name"));
    variantName->setName(kUSDComponentMaterialParamVariantName);
    variantName->setHintToolTip(tr("The name this look has as a variant of the component's materials. It follows the node's "
                                   "name until you type another. Empty adds the look to the component without a variant."));
    variantName->setAnimationEnabled(false);
    variantName->setDefaultValue(getDefaultVariantName());
    page->addKnob(variantName);
    _variantName = variantName;
}

void
USDComponentMaterial::refreshKnobsEnabled()
{
    KnobFilePtr file = _file.lock();
    KnobButtonPtr reload = _reload.lock();
    const bool fromFile = !getInput(kUSDComponentMaterialInputLook);

    if (file) {
        file->setAllDimensionsEnabled(fromFile);
    }
    if (reload) {
        reload->setAllDimensionsEnabled(fromFile);
    }
}

void
USDComponentMaterial::reloadFile()
{
    KnobFilePtr file = _file.lock();
    const std::string path = SceneNodeAuthoring::getAnchoredFilePath(file);
    PXR_NS::SdfLayerHandle open = path.empty() ? PXR_NS::SdfLayerHandle() : PXR_NS::SdfLayer::Find(path);
    // A reload that ends inside this call leaves the render to the Reload bracket.
    const std::shared_ptr<bool> inCall = std::make_shared<bool>(true);
    const std::weak_ptr<EffectInstance> self = weak_from_this();
    const auto finish = [this, self, inCall](bool ok,
                                             const std::string& error) {
        const EffectInstancePtr alive = self.lock();
        if (!alive) {
            return;
        }
        if (!ok) {
            setPersistentMessage(eMessageTypeError, tr("Reload failed: %1").arg(QString::fromStdString(error)).toStdString());
        } else {
            clearPersistentMessage(false);
        }
        {
            std::lock_guard<std::mutex> lock(_memo->mutex);
            _memo->bakeKey = 0;
            _memo->baked = BakedLook();
            _memo->namesKey = 0;
            _memo->findings.clear();
        }
        KnobFilePtr reloadedFile = _file.lock();
        if (reloadedFile) {
            reloadedFile->invalidateFileStamp();
        }
        invalidateSceneLayer();
        _selectionMemo.invalidate();
        clearActionsCache();
        NodePtr node = getNode();
        if (node) {
            node->markHashDirty();
        }
        if (!*inCall) {
            evaluate(true, true);
        }
    };
    // A file no stage has open yet is read fresh when it is first composed.
    if (open) {
        SceneOps::requestFileLayerReload(SceneOps::withoutStalePendingLayers(SceneOps::getOpenFileLayers(PXR_NS::SdfLayerRefPtr(open))), finish);
    } else {
        finish(true, std::string());
    }
    *inCall = false;
}

bool
USDComponentMaterial::knobChanged(KnobI* k,
                                  ValueChangedReasonEnum /*reason*/,
                                  ViewSpec /*view*/,
                                  double /*time*/,
                                  bool /*originatedFromMainThread*/)
{
    KnobButtonPtr reload = _reload.lock();

    if (reload && (k == reload.get())) {
        reloadFile();

        return true;
    }

    return false;
}

void
USDComponentMaterial::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    refreshKnobsEnabled();
}

void
USDComponentMaterial::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    refreshKnobsEnabled();
}

SceneEvaluationContext
USDComponentMaterial::getSceneInputContext(int inputNb,
                                           const SceneEvaluationContext& ctx,
                                           double /*time*/,
                                           ViewIdx /*view*/) const
{
    if (inputNb != kUSDComponentMaterialInputLook) {
        return ctx;
    }

    // The whole look is read, whatever the output loads.
    return SceneEvaluationContext(ctx.id, SceneLoadSetPtr());
}

void
USDComponentMaterial::mapSceneInputReach(int inputNb,
                                         double /*time*/,
                                         ViewIdx /*view*/,
                                         const std::vector<std::string>& in,
                                         std::vector<std::string>* out) const
{
    if (inputNb != kUSDComponentMaterialInputLook) {
        *out = in;

        return;
    }
    out->clear();
}

StatusEnum
USDComponentMaterial::renderScene(const SceneRenderActionArgs& args,
                                  ScenePayload* outputScene,
                                  std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(kUSDComponentMaterialInputScene);
    KnobStringPtr sourceRootKnob = _sourceRoot.lock();
    KnobStringPtr setKnob = _variantSet.lock();
    KnobStringPtr nameKnob = _variantName.lock();
    KnobFilePtr fileKnob = _file.lock();

    if (!sourceRootKnob || !setKnob || !nameKnob || !fileKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    if (SceneOps::getLayers(upstream).empty()) {
        *errorMessage = tr("Connect the scene holding the component's geometry to the Scene input.").toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const std::string variantSet = setKnob->getValue();
    const std::string variantName = nameKnob->getValue();
    const bool asVariant = !variantName.empty();
    std::string whyNot;
    if (asVariant) {
        if (!PXR_NS::SdfSchema::IsValidVariantIdentifier(variantSet).IsAllowed(&whyNot)) {
            *errorMessage = tr("\"%1\" is not a valid variant set name: %2").arg(QString::fromStdString(variantSet)).arg(QString::fromStdString(whyNot)).toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (!PXR_NS::SdfSchema::IsValidVariantIdentifier(variantName).IsAllowed(&whyNot)) {
            *errorMessage = tr("\"%1\" is not a valid variant name: %2").arg(QString::fromStdString(variantName)).arg(QString::fromStdString(whyNot)).toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
    }
    PXR_NS::SdfPath explicitRoot;
    const std::string rootText = sourceRootKnob->getValue();
    if (!rootText.empty() && !SceneNodeAuthoring::getPrimPath(sourceRootKnob, &explicitRoot, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    // The look: the Look input's layers, else the file. The Look input is read with no payload loaded.
    const std::function<bool()> abortedFunc = [this]() {
        return aborted();
    };
    const bool lookConnected = args.inputScenes.count(kUSDComponentMaterialInputLook) > 0;
    ScenePayload lookScene;
    PXR_NS::SdfLayerRefPtr lookFile;
    ContentHasher bakeFacts;
    bakeFacts.appendString(rootText);
    if (lookConnected) {
        lookScene = SceneOps::stripContext(args.getInputScene(kUSDComponentMaterialInputLook));
        if (lookScene.isEmpty()) {
            *errorMessage = tr("The Look input holds no layer.").toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        bakeFacts.appendString("input");
        bakeFacts.appendU64(lookScene.getStackHash());
    } else {
        const std::string path = SceneNodeAuthoring::getAnchoredFilePath(fileKnob);
        if (path.empty()) {
            *errorMessage = tr("Connect the Look input or set a look file.").toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        lookFile = SceneFileSource::openLayer(path, errorMessage);
        if (!lookFile) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        bakeFacts.appendString("file");
        bakeFacts.appendString(path);
        bakeFacts.appendU64((U64)SceneOps::getFileLayerReloadCount());
    }
    const U64 bakeKey = bakeFacts.finalize();

    BakedLook baked;
    bool known = false;
    {
        std::lock_guard<std::mutex> lock(_memo->mutex);
        if ((_memo->bakeKey == bakeKey) && _memo->baked.layer) {
            baked = _memo->baked;
            known = true;
        }
    }
    if (!known) {
        bool ok = false;
        if (lookConnected) {
            const SceneLoadSetPtr none = std::make_shared<const SceneLoadSet>(SceneLoadSet::none());
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(lookScene, none, errorMessage);
            const PXR_NS::UsdStageRefPtr stage = lease.getStage();
            if (!stage) {
                if (errorMessage->empty()) {
                    *errorMessage = tr("USD could not compose the Look input.").toStdString();
                }
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            ok = bakeFromStage(stage, explicitRoot, stackDefaultPrim(lookScene), abortedFunc, &baked, errorMessage);
        } else {
            const PXR_NS::UsdStageRefPtr stage = SceneOps::openStage(lookFile, PXR_NS::UsdStage::LoadNone);
            if (!stage) {
                *errorMessage = tr("USD could not compose %1.").arg(QString::fromStdString(lookFile->GetIdentifier())).toStdString();
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            ok = bakeFromStage(stage, explicitRoot, lookFile->HasDefaultPrim() ? lookFile->GetDefaultPrim().GetString() : std::string(), abortedFunc, &baked, errorMessage);
        }
        if (!ok) {
            if (aborted()) {
                return eStatusFailed;
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        std::lock_guard<std::mutex> lock(_memo->mutex);
        _memo->bakeKey = bakeKey;
        _memo->baked = baked;
        _memo->findings.clear();
    }

    const PXR_NS::SdfPath assetPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kComponentWorkingRoot));
    const PXR_NS::SdfLayerRefPtr bakedLayer = baked.layer;
    const PXR_NS::SdfPath sourceRoot = baked.sourceRoot;
    QStringList warnings;
    if (!baked.warnings.empty()) {
        warnings += QString::fromStdString(baked.warnings);
    }

    // The targets: what the pattern matches in the Scene input, the component's geometry.
    std::string pattern = _targetPattern.getExpression();
    if (PrimSelector::isBlank(pattern)) {
        pattern = (sourceRoot == assetPath) ? assetPath.GetString() : assetPath.AppendChild(PXR_NS::TfToken(kComponentGeometryScope)).GetString() + "//" + sourceRoot.GetName();
    }
    KnobChoicePtr matchByKnob = _matchBy.lock();
    const LookMatchEnum matchBy = (matchByKnob && (matchByKnob->getValue() == (int)eLookMatchName)) ? eLookMatchName : eLookMatchPath;
    SceneQueryPool::Lease targetLease;
    SceneNodeAuthoring::PatternMatches matched;
    if (!SceneNodeAuthoring::matchPattern(&_targetMatches, upstream, pattern, args.context, 0, SceneNodeAuthoring::PatternFilter(), &targetLease, &matched, errorMessage, true)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    LookMapping mapping;
    mapping.sourceRoot = sourceRoot;
    // A prim named like the source root often sits inside one, and a look cannot land on a target
    // inside another target, so only the outermost matches are targets.
    std::vector<PXR_NS::SdfPath> sortedMatches = matched.paths;
    std::sort(sortedMatches.begin(), sortedMatches.end());
    for (const PXR_NS::SdfPath& match : sortedMatches) {
        if (mapping.targets.empty() || !match.HasPrefix(mapping.targets.back())) {
            mapping.targets.push_back(match);
        }
    }
    mapping.materialsScope = assetPath.AppendChild(PXR_NS::TfToken(kComponentMaterialScope));
    mapping.matchBy = matchBy;
    for (const LookCollision& collision : SceneLook::materialCollisions(bakedLayer, mapping)) {
        warnings += tr("%1 and %2 share a name; %2 lands as %3.")
                        .arg(QString::fromStdString(collision.occupant.GetString()))
                        .arg(QString::fromStdString(collision.source.GetString()))
                        .arg(QString::fromStdString(collision.bakedAs.GetString()));
    }
    if (matched.paths.empty()) {
        warnings += QString::fromStdString(SceneNodeAuthoring::describeNoMatch(pattern, matched, tr("the look's materials are added but bind nothing").toStdString()));
    } else if (matchBy == eLookMatchName) {
        ContentHasher namesHash;
        namesHash.appendU64(bakeKey);
        namesHash.appendU64(upstream.getStackHash());
        namesHash.appendBool(args.context.includesEverything());
        if (!args.context.includesEverything()) {
            namesHash.appendU64(args.context.loadSet->getHash());
        }
        for (const PXR_NS::SdfPath& target : mapping.targets) {
            namesHash.appendString(target.GetString());
        }
        const U64 namesKey = namesHash.finalize();
        LookNameReport nameReport;
        bool cached = false;
        {
            std::lock_guard<std::mutex> lock(_memo->mutex);
            if (_memo->namesKey == namesKey) {
                mapping.named = _memo->named;
                nameReport = _memo->nameReport;
                cached = true;
            }
        }
        if (!cached) {
            if (!targetLease.getStage()) {
                targetLease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
            }
            const PXR_NS::UsdStageRefPtr stage = targetLease.getStage();
            if (!stage) {
                if (errorMessage->empty()) {
                    *errorMessage = tr("USD could not compose the Scene input.").toStdString();
                }
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            nameReport = SceneLook::matchByName(stage, bakedLayer, &mapping, abortedFunc);
            if (nameReport.aborted) {
                return eStatusFailed;
            }
            std::lock_guard<std::mutex> lock(_memo->mutex);
            _memo->namesKey = namesKey;
            _memo->named = mapping.named;
            _memo->nameReport = nameReport;
        }
        warnings += SceneLook::describeNameMatches(nameReport);
    }
    targetLease.release();

    ContentHasher facts;
    facts.appendU64(bakeKey);
    facts.appendBool(asVariant);
    facts.appendString(variantSet);
    facts.appendString(variantName);
    facts.appendString(pattern);
    facts.appendU64((U64)matchBy);
    facts.appendU64(mapping.targets.size());
    for (const PXR_NS::SdfPath& target : mapping.targets) {
        facts.appendString(target.GetString());
    }
    for (const std::pair<const PXR_NS::SdfPath, std::map<PXR_NS::SdfPath, PXR_NS::SdfPathVector>>& target : mapping.named) {
        facts.appendString(target.first.GetString());
        for (const std::pair<const PXR_NS::SdfPath, PXR_NS::SdfPathVector>& lookPrim : target.second) {
            facts.appendString(lookPrim.first.GetString());
            facts.appendU64(lookPrim.second.size());
            for (const PXR_NS::SdfPath& match : lookPrim.second) {
                facts.appendString(match.GetString());
            }
        }
    }
    const U64 factsDigest = facts.finalize();

    SceneLayerMemo::AuthorFunc author = [bakedLayer, mapping, assetPath, variantSet, variantName, asVariant, abortedFunc](const SceneLayerEdit& edit,
                                                                                                                          std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);
        if (!asVariant) {
            if (!SceneLook::remapLook(bakedLayer, mapping, edit.layer, nullptr, error, abortedFunc)) {
                return false;
            }
        } else {
            const PXR_NS::SdfLayerRefPtr scratch = PXR_NS::SdfLayer::CreateAnonymous("look");
            if (!scratch || !SceneLook::remapLook(bakedLayer, mapping, scratch, nullptr, error, abortedFunc)) {
                if (error->empty()) {
                    *error = tr("USD could not create a layer for the look.").toStdString();
                }

                return false;
            }
            if (!SceneComponent::authorVariant(edit.layer, assetPath, variantSet, variantName, scratch, assetPath, error)) {
                return false;
            }
        }
        edit.layer->SetDefaultPrim(PXR_NS::TfToken(kComponentWorkingRoot));

        return true;
    };

    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = factsDigest;
    reads.frameRange = false;
    ScenePayload emitted;
    if (!emitSceneLayer(upstream, reads, author, &emitted, errorMessage)) {
        if (aborted()) {
            return eStatusFailed;
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    SceneComponentPart part;
    part.part = SceneComponentPart::eComponentPartMaterial;
    if (asVariant) {
        part.variantSet = variantSet;
        part.variantName = variantName;
    }
    ScenePayload tagged = SceneOps::tagComponentPart(emitted, part);

    // The selection lives in a layer of its own, flagged as context, which composes in the viewer
    // and which USDComponentOutput leaves out and a USDWrite leaves out when it strips
    // context layers.
    if (asVariant) {
        ContentHasher selectionFacts;
        selectionFacts.appendString(variantSet);
        selectionFacts.appendString(variantName);
        SceneLayerReads selectionReads;
        selectionReads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        selectionReads.factsDigest = selectionFacts.finalize();
        selectionReads.frameRange = false;
        SceneLayerMemo::Key selectionKey;
        if (!getSceneLayerKey(selectionReads, &selectionKey, errorMessage)) {
            return eStatusFailed;
        }
        SceneLayerMemo::AuthorFunc selectionAuthor = [variantSet, variantName, assetPath](const SceneLayerEdit& edit, std::string* error) {
            SceneNodeAuthoring::authorLayerMetadata(edit);
            PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, assetPath);
            if (!spec) {
                *error = tr("USD could not author over %1.").arg(QString::fromStdString(assetPath.GetString())).toStdString();

                return false;
            }
            spec->SetVariantSelection(variantSet, variantName);

            return true;
        };
        _selectionMemo.setOwner(getNode());
        ScenePayload withSelection;
        if (!_selectionMemo.produce(selectionKey, tagged, getScriptName_mt_safe() + "-selection", selectionAuthor, &withSelection, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        const std::vector<SceneLayerEntry> stacked = SceneOps::getLayers(withSelection);
        SceneLayerEntry selection = stacked.back();
        selection.context = true;
        tagged = SceneOps::appendEntry(tagged, selection);
    }
    *outputScene = tagged;

    ContentHasher findingsHash;
    findingsHash.appendU64(factsDigest);
    findingsHash.appendU64(upstream.getStackHash());
    findingsHash.appendU64(outputScene->getStackHash());
    findingsHash.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        findingsHash.appendU64(args.context.loadSet->getHash());
    }
    const U64 findingsKey = findingsHash.finalize();
    std::string findings;
    known = false;
    {
        std::lock_guard<std::mutex> lock(_memo->mutex);
        const std::map<U64, std::string>::const_iterator found = _memo->findings.find(findingsKey);
        if (found != _memo->findings.end()) {
            findings = found->second;
            known = true;
        }
    }
    // With no target the look binds nothing, so there is nothing to check beyond the warning that
    // the pattern matched nothing.
    if (!known && !mapping.targets.empty()) {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(*outputScene, args.context.loadSet, errorMessage);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the scene with the materials added.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        LookCheckOptions checkOptions;
        checkOptions.aborted = abortedFunc;
        const LookCheckReport report = SceneLook::checkLook(stage, bakedLayer, mapping, checkOptions);
        // A cancelled check is not cached, so the next evaluation checks again.
        if (report.aborted) {
            return eStatusFailed;
        }
        QStringList lines = SceneLook::describeCheck(report);
        if (report.missingCount > 0) {
            lines += tr("The look lands by %1 under the prims Target Pattern %2 matches: %3")
                         .arg((matchBy == eLookMatchName) ? tr("name") : tr("path"))
                         .arg(QString::fromStdString(pattern))
                         .arg(SceneLook::namePaths(mapping.targets, mapping.targets.size()));
        }
        findings = lines.join(QLatin1Char('\n')).toStdString();
        std::lock_guard<std::mutex> lock(_memo->mutex);
        // Dropping one entry keeps the findings of the other stacks in use.
        while (_memo->findings.size() > 16) {
            _memo->findings.erase(_memo->findings.begin());
        }
        _memo->findings[findingsKey] = findings;
    }

    if (!findings.empty()) {
        warnings += QString::fromStdString(findings);
    }
    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDComponentMaterial::renderScene

NATRON_NAMESPACE_EXIT
