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

#include "USDApplyLook.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <vector>

#include <QStringList>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneFileSource.h"
#include "Engine/Nodes/Scene/SceneLook.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/usd/sdf/copyUtils.h>

NATRON_NAMESPACE_ENTER

namespace {
// Folds another root's check into report, keeping the first kLookMaxPathsNamed of each list.
void
mergeCheck(const LookCheckReport& more,
           LookCheckReport* report)
{
    const auto keepSome = [](auto* into, const auto& from) {
        for (const auto& item : from) {
            if (into->size() >= (std::size_t)kLookMaxPathsNamed) {
                break;
            }
            into->push_back(item);
        }
    };

    keepSome(&report->missingPrims, more.missingPrims);
    report->missingCount += more.missingCount;
    keepSome(&report->overriddenBindings, more.overriddenBindings);
    report->overriddenCount += more.overriddenCount;
    keepSome(&report->instanceBlockedPrims, more.instanceBlockedPrims);
    report->instanceBlockedCount += more.instanceBlockedCount;
    report->unloadedCount += more.unloadedCount;
    report->expressionCollections.insert(report->expressionCollections.end(), more.expressionCollections.begin(), more.expressionCollections.end());
    report->aborted = report->aborted || more.aborted;
}

// The materials a Layer-mode copy authors at their own paths, outside the source root.
void
collectOutsideMaterials(const PXR_NS::SdfPrimSpecHandle& prim,
                        const PXR_NS::SdfPath& sourceRoot,
                        std::vector<PXR_NS::SdfPath>* materials)
{
    const PXR_NS::SdfPath& path = prim->GetPath();

    if (path.HasPrefix(sourceRoot)) {
        return;
    }
    if (prim->GetTypeName() == PXR_NS::TfToken("Material")) {
        materials->push_back(path);
    }
    for (const PXR_NS::SdfPrimSpecHandle& child : prim->GetNameChildren()) {
        collectOutsideMaterials(child, sourceRoot, materials);
    }
}

// A look reads as the layer remapLook() copies from: one layer holding the whole look.
struct LookSource {
    PXR_NS::SdfLayerRefPtr layer;
    // The file, when the look is one; Sublayer mode sublayers it as it is.
    PXR_NS::SdfLayerRefPtr file;
    // The Look input below its breaks, when the look is not a file; Reference mode refers to it.
    ScenePayload scene;
    PXR_NS::SdfPath defaultPrim;
    U64 key = 0;
};
} // anonymous namespace

struct USDApplyLook::Memo {
    std::mutex mutex;
    U64 lookKey = 0;
    PXR_NS::SdfLayerRefPtr look;
    // Sublayer mode refers to the file by identifier only, so the layer must outlive the edit.
    PXR_NS::SdfLayerRefPtr file;
    // What the check of one result found, by a digest of the result and what was applied: the
    // check composes the result, which a re-evaluation of the same stack need not do again.
    std::map<U64, std::string> findings;
    // The last name matches, by a digest of the look, the scene and the targets they were found for.
    U64 namesKey = 0;
    std::map<PXR_NS::SdfPath, std::map<PXR_NS::SdfPath, PXR_NS::SdfPathVector>> named;
    LookNameReport nameReport;
};

USDApplyLook::USDApplyLook(NodePtr node)
    : NativeEffectBase(node)
    , _memo(new Memo())
{
}

USDApplyLook::~USDApplyLook()
{
}

const NodeSpec*
USDApplyLook::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDApplyLook::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobFilePtr file = createKnob<KnobFile>(tr("File"));
    file->setName(kUSDApplyLookParamFile);
    file->setHintToolTip(tr("The look file to apply, such as a USDWrite of a USDBakeLook wrote. Unused while the Look "
                            "input is connected."));
    file->setFileExtensions({ "usd", "usda", "usdc", "usdz" });
    file->setAnimationEnabled(false);
    page->addKnob(file);
    _file = file;

    KnobButtonPtr reload = file->createReloadButton(kUSDApplyLookParamReload,
                                                    tr("Reads the look file again, and every file it sublayers, references or "
                                                       "loads as a payload, so the look changed on disk is what the node applies. "
                                                       "Renders reading scenes are stopped or waited for first."));
    page->addKnob(reload);
    _reload = reload;

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode"));
    mode->setName(kUSDApplyLookParamMode);
    mode->setHintToolTip(tr("How the look joins the scene."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("layer", tr("Layer").toStdString(),
                                       tr("A copy of the look in the node's own layer for every prim the pattern matches, "
                                          "its paths moved from the source root to that prim. Stronger than the bindings "
                                          "the scene already has, weaker than a later assign.")
                                           .toStdString()));
        options.push_back(ChoiceOption("sublayer", tr("Sublayer").toStdString(),
                                       tr("The look stacked unchanged at the node's place, so it only binds where the scene "
                                          "has the look's own paths. A file stays a file a USDWrite refers to.")
                                           .toStdString()));
        options.push_back(ChoiceOption("reference", tr("Reference").toStdString(),
                                       tr("A reference to the look on every matched prim, weaker than the prim's own "
                                          "opinions. Works on instanceable prims. The look's materials must sit under the "
                                          "source root.")
                                           .toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue((int)eModeLayer);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    KnobStringPtr sourceRoot = createKnob<KnobString>(tr("Source Root"));
    sourceRoot->setName(kUSDApplyLookParamSourceRoot);
    sourceRoot->setHintToolTip(tr("The prim of the look whose materials and bindings are applied, such as /chair: every path "
                                  "under it moves to each matched prim. Empty takes the look's default prim, which a "
                                  "USDBakeLook of a root prim sets. Unused by Sublayer mode."));
    sourceRoot->setAnimationEnabled(false);
    sourceRoot->setPrimPathHint(KnobString::ePrimPathHintPath);
    page->addKnob(sourceRoot);
    _sourceRoot = sourceRoot;

    _primPattern.create(this, page, kUSDApplyLookParamPrimPattern, tr("Prim Pattern"),
                        tr("The prims the look is applied to, each getting its own copy, such as /set/chairs/*. Empty "
                           "applies it at the source root's own path. Unused by Sublayer mode."));

    KnobChoicePtr matchBy = createKnob<KnobChoice>(tr("Match By"));
    matchBy->setName(kUSDApplyLookParamMatchBy);
    matchBy->setHintToolTip(tr("How the look's prims under the source root find the prims they bind under each matched prim. "
                               "Layer mode only."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("path", tr("Path").toStdString(),
                                       tr("At the same path under the matched prim as under the source root: the look's "
                                          "/chair/seat binds /set/chair_01/seat.")
                                           .toStdString()));
        options.push_back(ChoiceOption("name", tr("Name").toStdString(),
                                       tr("At every prim under the matched prim with the same name, wherever it sits: the "
                                          "look's /chair/seat binds /set/stool/legs/seat. A GeomSubset binds the subset of that "
                                          "name under a prim named like the look's parent. A binding on the source root binds "
                                          "the matched prim itself.")
                                           .toStdString()));
        matchBy->populateChoices(options);
    }
    matchBy->setDefaultValue((int)eLookMatchPath);
    matchBy->setAnimationEnabled(false);
    page->addKnob(matchBy);
    _matchBy = matchBy;
} // USDApplyLook::initializeKnobs

USDApplyLook::ModeEnum
USDApplyLook::getMode() const
{
    KnobChoicePtr mode = _mode.lock();
    const int value = mode ? mode->getValue() : (int)eModeLayer;

    return (value == (int)eModeSublayer) ? eModeSublayer : (value == (int)eModeReference) ? eModeReference
                                                                                          : eModeLayer;
}

void
USDApplyLook::refreshKnobsEnabled()
{
    const bool remaps = (getMode() != eModeSublayer);
    KnobStringPtr sourceRoot = _sourceRoot.lock();
    KnobStringPtr pattern = _primPattern.getKnob();
    KnobFilePtr file = _file.lock();
    KnobButtonPtr reload = _reload.lock();
    const bool fromFile = !getInput(kUSDApplyLookInputLook);

    if (sourceRoot) {
        sourceRoot->setAllDimensionsEnabled(remaps);
    }
    if (pattern) {
        pattern->setAllDimensionsEnabled(remaps);
    }
    if (KnobChoicePtr matchBy = _matchBy.lock()) {
        matchBy->setAllDimensionsEnabled(getMode() == eModeLayer);
    }
    if (file) {
        file->setAllDimensionsEnabled(fromFile);
    }
    if (reload) {
        reload->setAllDimensionsEnabled(fromFile);
    }
}

void
USDApplyLook::reloadFile()
{
    KnobFilePtr file = _file.lock();
    const std::string path = SceneNodeAuthoring::getAnchoredFilePath(file);
    PXR_NS::SdfLayerHandle open = path.empty() ? PXR_NS::SdfLayerHandle() : PXR_NS::SdfLayer::Find(path);
    // As USDReference: a reload that ends inside this call leaves the render to the Reload bracket.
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
            _memo->lookKey = 0;
            _memo->look.Reset();
            _memo->file.Reset();
            _memo->namesKey = 0;
            _memo->findings.clear();
        }
        KnobFilePtr reloadedFile = _file.lock();
        if (reloadedFile) {
            reloadedFile->invalidateFileStamp();
        }
        invalidateSceneLayer();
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
USDApplyLook::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    KnobChoicePtr mode = _mode.lock();
    KnobButtonPtr reload = _reload.lock();

    if (mode && (k == mode.get())) {
        refreshKnobsEnabled();

        return true;
    }
    if (reload && (k == reload.get())) {
        reloadFile();

        return true;
    }

    return false;
}

void
USDApplyLook::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    refreshKnobsEnabled();
}

void
USDApplyLook::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    refreshKnobsEnabled();
}

SceneEvaluationContext
USDApplyLook::getSceneInputContext(int inputNb,
                                   const SceneEvaluationContext& ctx,
                                   double /*time*/,
                                   ViewIdx /*view*/) const
{
    if (inputNb != kUSDApplyLookInputLook) {
        return ctx;
    }

    // The whole look is read, whatever the output loads.
    return SceneEvaluationContext(ctx.id, SceneLoadSetPtr());
}

void
USDApplyLook::mapSceneInputReach(int inputNb,
                                 double /*time*/,
                                 ViewIdx /*view*/,
                                 const std::vector<std::string>& in,
                                 std::vector<std::string>* out) const
{
    if (inputNb != kUSDApplyLookInputLook) {
        *out = in;

        return;
    }
    out->clear();
}

StatusEnum
USDApplyLook::renderScene(const SceneRenderActionArgs& args,
                          ScenePayload* outputScene,
                          std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(kUSDApplyLookInputScene);
    KnobStringPtr sourceRootKnob = _sourceRoot.lock();
    KnobFilePtr fileKnob = _file.lock();

    if (!sourceRootKnob || !fileKnob || !_mode.lock()) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    const ModeEnum mode = getMode();
    if (SceneOps::getLayers(upstream).empty()) {
        *errorMessage = tr("Connect a scene to apply the look to.").toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    // The look: the Look input below its breaks, flattened, else the file.
    LookSource look;
    const bool lookConnected = args.inputScenes.count(kUSDApplyLookInputLook) > 0;
    if (lookConnected) {
        const ScenePayload lookScene = SceneOps::stripContext(args.getInputScene(kUSDApplyLookInputLook));
        if (lookScene.isEmpty()) {
            *errorMessage = tr("The Look input holds no layer below its USDLayerBreak.").toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        look.scene = lookScene;
        ContentHasher h;
        h.appendString("input");
        h.appendU64(lookScene.getStackHash());
        look.key = h.finalize();
        {
            std::lock_guard<std::mutex> lock(_memo->mutex);
            if ((_memo->lookKey == look.key) && _memo->look) {
                look.layer = _memo->look;
            }
        }
        if (!look.layer) {
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(lookScene, SceneLoadSetPtr(), errorMessage);
            const PXR_NS::UsdStageRefPtr stage = lease.getStage();
            if (!stage) {
                if (errorMessage->empty()) {
                    *errorMessage = tr("USD could not compose the Look input.").toStdString();
                }
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            look.layer = PXR_NS::UsdUtilsFlattenLayerStack(stage, "look");
            lease.release();
            if (!look.layer) {
                *errorMessage = tr("USD could not flatten the Look input.").toStdString();
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            std::string defaultPrim = lookScene.getMetadata().defaultPrim;
            // A bake of a root prim names it on its own layer, which flattening does not carry up.
            const std::vector<SceneLayerEntry> entries = SceneOps::getLayers(lookScene);
            for (std::vector<SceneLayerEntry>::const_reverse_iterator it = entries.rbegin(); defaultPrim.empty() && (it != entries.rend()); ++it) {
                if (it->layer && it->layer->HasDefaultPrim()) {
                    defaultPrim = it->layer->GetDefaultPrim().GetString();
                }
            }
            if (!defaultPrim.empty() && PXR_NS::SdfPath::IsValidIdentifier(defaultPrim)) {
                look.layer->SetDefaultPrim(PXR_NS::TfToken(defaultPrim));
            }
            std::lock_guard<std::mutex> lock(_memo->mutex);
            _memo->lookKey = look.key;
            _memo->look = look.layer;
        }
    } else {
        const std::string path = SceneNodeAuthoring::getAnchoredFilePath(fileKnob);
        if (path.empty()) {
            *outputScene = upstream;
            setPersistentMessage(eMessageTypeWarning, tr("Connect the Look input or set a look file; the scene is passed through "
                                                         "unchanged.")
                                                          .toStdString());

            return eStatusOK;
        }
        look.file = SceneFileSource::openLayer(path, errorMessage);
        if (!look.file) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        ContentHasher h;
        h.appendString("file");
        h.appendString(path);
        h.appendU64((U64)SceneOps::getFileLayerReloadCount());
        look.key = h.finalize();
        {
            std::lock_guard<std::mutex> lock(_memo->mutex);
            if ((_memo->lookKey == look.key) && _memo->look) {
                look.layer = _memo->look;
            }
        }
        // Flattened even without sublayers: that anchors the file's relative asset paths, which a
        // copy into this node's layer would otherwise resolve against the wrong directory.
        if (!look.layer) {
            const PXR_NS::UsdStageRefPtr stage = SceneOps::openStage(look.file, PXR_NS::UsdStage::LoadNone);
            look.layer = stage ? PXR_NS::UsdUtilsFlattenLayerStack(stage, "look") : PXR_NS::SdfLayerRefPtr();
            if (!look.layer) {
                *errorMessage = tr("USD could not flatten %1.").arg(QString::fromStdString(path)).toStdString();
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            if (look.file->HasDefaultPrim()) {
                look.layer->SetDefaultPrim(look.file->GetDefaultPrim());
            }
        }
        std::lock_guard<std::mutex> lock(_memo->mutex);
        _memo->lookKey = look.key;
        _memo->look = look.layer;
        _memo->file = look.file;
    }
    look.defaultPrim = look.layer->GetDefaultPrimAsPath();

    QStringList warnings;
    ContentHasher facts;
    facts.appendU64((U64)mode);
    facts.appendU64(look.key);
    PXR_NS::SdfPath sourceRoot;
    PXR_NS::SdfPathVector targets;
    LookMapping mapping;
    std::string pattern;
    SceneLayerMemo::AuthorFunc author;
    std::vector<PXR_NS::SdfPath> outside;
    if (mode != eModeSublayer) {
        if (sourceRootKnob->getValue().empty()) {
            if (look.defaultPrim.IsEmpty()) {
                *errorMessage = tr("The look has no default prim: set Source Root to the prim of the look to apply.").toStdString();
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            sourceRoot = look.defaultPrim;
        } else if (!SceneNodeAuthoring::getPrimPath(sourceRootKnob, &sourceRoot, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (!look.layer->GetPrimAtPath(sourceRoot)) {
            *errorMessage = tr("The look holds nothing at %1.").arg(QString::fromStdString(sourceRoot.GetString())).toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }

        for (const PXR_NS::SdfPrimSpecHandle& root : look.layer->GetPseudoRoot()->GetNameChildren()) {
            collectOutsideMaterials(root, sourceRoot, &outside);
        }
        const std::vector<PXR_NS::SdfPath> outsideCollections = SceneLook::collectionsOutsideRoot(look.layer, sourceRoot);
        // USD drops a reference's relationship targets that lie outside the referenced prim.
        if ((mode == eModeReference) && (!outside.empty() || !outsideCollections.empty())) {
            std::vector<PXR_NS::SdfPath> named = outside;
            named.insert(named.end(), outsideCollections.begin(), outsideCollections.end());
            *errorMessage = tr("Reference mode can only apply materials and collections under the source root %1, and the "
                               "look's bindings name these outside it: %2. Use Layer mode, or bake the look with its "
                               "materials and collections under the root.")
                                .arg(QString::fromStdString(sourceRoot.GetString()))
                                .arg(SceneLook::namePaths(named, named.size()))
                                .toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (mode == eModeLayer) {
            // A collection on an ancestor of the source root is not copied with the look.
            std::vector<PXR_NS::SdfPath> dropped;
            for (const PXR_NS::SdfPath& collection : outsideCollections) {
                if (sourceRoot.HasPrefix(collection.GetPrimPath())) {
                    dropped.push_back(collection);
                }
            }
            if (!dropped.empty()) {
                warnings += tr("The look's bindings name these collections on ancestors of the source root, which Layer "
                               "mode does not copy, so they bind only where the scene defines them: %1")
                                .arg(SceneLook::namePaths(dropped, dropped.size()));
            }
        }

        pattern = _primPattern.getExpression();
        if (PrimSelector::isBlank(pattern)) {
            targets.push_back(sourceRoot);
        } else {
            SceneQueryPool::Lease lease;
            SceneNodeAuthoring::PatternMatches matched;
            if (!SceneNodeAuthoring::matchPattern(&_patternMatches, upstream, pattern, args.context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &matched, errorMessage, true)) {
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            if (matched.paths.empty()) {
                *outputScene = upstream;
                setPersistentMessage(eMessageTypeWarning,
                                     SceneNodeAuthoring::describeNoMatch(pattern, matched, tr("the scene is passed through unchanged").toStdString()));

                return eStatusOK;
            }
            if (!matched.warnings.empty()) {
                warnings += QString::fromStdString(SceneNodeAuthoring::describeReferenceWarnings(matched));
            }
            targets = matched.paths;
        }
        mapping.sourceRoot = sourceRoot;
        mapping.targets = targets;
        KnobChoicePtr matchByKnob = _matchBy.lock();
        if ((mode == eModeLayer) && matchByKnob && (matchByKnob->getValue() == (int)eLookMatchName)) {
            mapping.matchBy = eLookMatchName;
            ContentHasher namesHash;
            namesHash.appendU64(look.key);
            namesHash.appendString(sourceRoot.GetString());
            namesHash.appendU64(upstream.getStackHash());
            namesHash.appendBool(args.context.includesEverything());
            if (!args.context.includesEverything()) {
                namesHash.appendU64(args.context.loadSet->getHash());
            }
            for (const PXR_NS::SdfPath& target : targets) {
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
                SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
                const PXR_NS::UsdStageRefPtr stage = lease.getStage();
                if (!stage) {
                    if (errorMessage->empty()) {
                        *errorMessage = tr("USD could not compose the scene.").toStdString();
                    }
                    setPersistentMessage(eMessageTypeError, *errorMessage);

                    return eStatusFailed;
                }
                nameReport = SceneLook::matchByName(stage, look.layer, &mapping, [this]() {
                    return aborted();
                });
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
        facts.appendString(sourceRoot.GetString());
        facts.appendU64((U64)mapping.matchBy);
        facts.appendU64(targets.size());
        for (const PXR_NS::SdfPath& target : targets) {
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
        if (mode == eModeReference) {
            const std::string assetPath = look.file ? look.file->GetIdentifier() : std::string();
            const ScenePayload lookScene = look.scene;
            const std::string layerTag = getScriptName_mt_safe();
            author = [assetPath, lookScene, layerTag, sourceRoot, targets](const SceneLayerEdit& edit,
                                                                           std::string* error) {
                SceneNodeAuthoring::authorLayerMetadata(edit);
                std::string asset = assetPath;
                if (!lookScene.isEmpty()) {
                    // The look has no file, so the reference points at a layer holding its stack.
                    PXR_NS::SdfLayerRefPtr stackLayer = SceneOps::createStackLayer(lookScene, layerTag + "-look");
                    if (!stackLayer || !edit.dependencies) {
                        *error = tr("USD could not create a layer for the Look input.").toStdString();

                        return false;
                    }
                    std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
                    dependencies->layers.push_back(stackLayer);
                    dependencies->stacks.push_back(lookScene);
                    *edit.dependencies = dependencies;
                    asset = stackLayer->GetIdentifier();
                }
                for (const PXR_NS::SdfPath& target : targets) {
                    const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, target);
                    if (!spec) {
                        *error = tr("USD could not author %1.").arg(QString::fromStdString(target.GetString())).toStdString();

                        return false;
                    }
                    spec->GetReferenceList().Prepend(PXR_NS::SdfReference(asset, sourceRoot));
                }

                return true;
            };
        } else {
            const PXR_NS::SdfLayerRefPtr lookLayer = look.layer;
            author = [this, lookLayer, mapping](const SceneLayerEdit& edit,
                                                std::string* error) {
                SceneNodeAuthoring::authorLayerMetadata(edit);

                return SceneLook::remapLook(lookLayer, mapping, edit.layer, nullptr, error, [this]() {
                    return aborted();
                });
            };
        }
    } else if (look.file) {
        const PXR_NS::SdfLayerRefPtr fileLayer = look.file;
        author = [fileLayer](const SceneLayerEdit& edit,
                             std::string* /*error*/) {
            SceneNodeAuthoring::authorLayerMetadata(edit);
            edit.layer->InsertSubLayerPath(fileLayer->GetIdentifier());
            if (edit.sublayerLinks) {
                *edit.sublayerLinks = SceneOps::findLayerStackLinks(fileLayer);
            }

            return true;
        };
    } else {
        // The input's look has no file to refer to, so the layer holds it as it is.
        const PXR_NS::SdfLayerRefPtr lookLayer = look.layer;
        author = [lookLayer](const SceneLayerEdit& edit,
                             std::string* error) {
            SceneNodeAuthoring::authorLayerMetadata(edit);
            for (const PXR_NS::SdfPrimSpecHandle& root : lookLayer->GetPseudoRoot()->GetNameChildren()) {
                if (!PXR_NS::SdfCopySpec(lookLayer, root->GetPath(), edit.layer, root->GetPath())) {
                    *error = tr("USD could not copy %1.").arg(QString::fromStdString(root->GetPath().GetString())).toStdString();

                    return false;
                }
            }

            return true;
        };
    }

    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = false;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        if (aborted()) {
            return eStatusFailed;
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    ContentHasher findingsHash;
    findingsHash.appendU64(reads.factsDigest);
    findingsHash.appendU64(upstream.getStackHash());
    findingsHash.appendU64(outputScene->getStackHash());
    findingsHash.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        findingsHash.appendU64(args.context.loadSet->getHash());
    }
    const U64 findingsKey = findingsHash.finalize();
    std::string findings;
    bool known = false;
    {
        std::lock_guard<std::mutex> lock(_memo->mutex);
        const std::map<U64, std::string>::const_iterator found = _memo->findings.find(findingsKey);
        if (found != _memo->findings.end()) {
            findings = found->second;
            known = true;
        }
    }
    if (!known) {
        QStringList lines;
        if (mode == eModeLayer) {
            std::vector<PXR_NS::SdfPath> instanceable;
            std::vector<PXR_NS::SdfPath> existing;
            // A scene that cannot be composed only skips these two warnings.
            std::string unchecked;
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, &unchecked);
            const PXR_NS::UsdStageRefPtr stage = lease.getStage();
            if (stage) {
                for (const PXR_NS::SdfPath& target : targets) {
                    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(target);
                    if (prim && prim.IsInstance()) {
                        instanceable.push_back(target);
                    }
                }
                for (const PXR_NS::SdfPath& material : outside) {
                    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(material);
                    if (prim && prim.IsDefined()) {
                        existing.push_back(material);
                    }
                }
            }
            if (!instanceable.empty()) {
                lines += tr("These prims are instanceable, so USD ignores the look's bindings below them; Reference mode "
                            "applies a look inside an instance: %1")
                             .arg(SceneLook::namePaths(instanceable, instanceable.size()));
            }
            if (!existing.empty()) {
                lines += tr("The scene already defines these materials the look holds outside its source root; the look's "
                            "opinions compose over them: %1")
                             .arg(SceneLook::namePaths(existing, existing.size()));
            }
        }
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(*outputScene, args.context.loadSet, errorMessage);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the scene with the look applied.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        LookCheckReport report;
        LookCheckOptions checkOptions;
        checkOptions.viaReference = (mode == eModeReference);
        checkOptions.aborted = [this]() {
            return aborted();
        };
        if (mode != eModeSublayer) {
            report = SceneLook::checkLook(stage, look.layer, mapping, checkOptions);
        } else {
            for (const PXR_NS::SdfPrimSpecHandle& root : look.layer->GetPseudoRoot()->GetNameChildren()) {
                LookMapping rootMapping;
                rootMapping.sourceRoot = root->GetPath();
                mergeCheck(SceneLook::checkLook(stage, look.layer, rootMapping, checkOptions), &report);
                if (report.aborted || aborted()) {
                    report.aborted = true;
                    break;
                }
            }
        }
        // A cancelled check is not cached, so the next evaluation checks again.
        if (report.aborted) {
            return eStatusFailed;
        }
        lines += SceneLook::describeCheck(report);
        if ((report.missingCount > 0) && (mode != eModeSublayer)) {
            const QString where = PrimSelector::isBlank(pattern) ? tr("at the source root's own path %1").arg(QString::fromStdString(sourceRoot.GetString()))
                                                                 : tr("under the prims Prim Pattern %1 matches: %2").arg(QString::fromStdString(pattern)).arg(SceneLook::namePaths(targets, targets.size()));
            lines += tr("The look lands by %1 %2").arg((mapping.matchBy == eLookMatchName) ? tr("name") : tr("path")).arg(where);
        }
        findings = lines.join(QLatin1Char('\n')).toStdString();
        std::lock_guard<std::mutex> lock(_memo->mutex);
        if (_memo->findings.size() > 16) {
            _memo->findings.clear();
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
} // USDApplyLook::renderScene

NATRON_NAMESPACE_EXIT
