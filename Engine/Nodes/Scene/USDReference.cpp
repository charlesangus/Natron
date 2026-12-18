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

#include "USDReference.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneClips.h"
#include "Engine/Nodes/Scene/SceneFileSource.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"

NATRON_NAMESPACE_ENTER

namespace {
// The prim path a Source input is referenced at: sourcePrim when set, else the input's default
// prim, else its first root prim. Empty with *errorMessage set when none is defined in stage.
PXR_NS::SdfPath
findInputSourcePrim(const PXR_NS::UsdStageRefPtr& stage,
                    const std::string& sourcePrim,
                    const std::string& defaultPrim,
                    std::string* errorMessage)
{
    PXR_NS::SdfPath path;

    if (!sourcePrim.empty()) {
        if (!PXR_NS::SdfPath::IsValidPathString(sourcePrim) || !PXR_NS::SdfPath(sourcePrim).IsAbsolutePath() || !PXR_NS::SdfPath(sourcePrim).IsPrimPath()) {
            *errorMessage = EffectInstance::tr("The source prim \"%1\" is not an absolute prim path such as /World/Prim.").arg(QString::fromStdString(sourcePrim)).toStdString();

            return PXR_NS::SdfPath();
        }
        path = PXR_NS::SdfPath(sourcePrim);
    } else if (!defaultPrim.empty() && PXR_NS::SdfPath::IsValidIdentifier(defaultPrim)) {
        path = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(defaultPrim));
    } else {
        const PXR_NS::UsdPrimSiblingRange roots = stage->GetPseudoRoot().GetChildren();
        if (roots.empty()) {
            *errorMessage = EffectInstance::tr("The Source input's scene has no prim to reference.").toStdString();

            return PXR_NS::SdfPath();
        }
        path = roots.front().GetPath();
    }
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
    if (!prim || !prim.IsDefined()) {
        *errorMessage = EffectInstance::tr("The Source input's scene has no prim at %1.").arg(QString::fromStdString(path.GetString())).toStdString();

        return PXR_NS::SdfPath();
    }

    return path;
}

// Composes upstream with the payloads on the way to paths loaded on top of the evaluation's
// load set, or returns null with *errorMessage set.
bool
borrowStage(const ScenePayload& payload,
            const SceneEvaluationContext& context,
            const std::vector<std::string>& paths,
            SceneQueryPool::Lease* lease,
            std::string* errorMessage)
{
    if (context.reach) {
        context.reach->add(paths);
    }
    *lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::withPaths(context.loadSet, paths), errorMessage);
    if (lease->getStage()) {
        return true;
    }
    if (errorMessage->empty()) {
        *errorMessage = EffectInstance::tr("USD could not compose the input scene.").toStdString();
    }

    return false;
}
} // anonymous namespace

USDReference::USDReference(NodePtr node)
    : NativeEffectBase(node)
    , _clips(new SceneClips::Knobs)
{
}

USDReference::~USDReference()
{
}

const NodeSpec*
USDReference::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDReference::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_primPath.lock(), getSceneNodeDefaultPrimPath(this, "Reference"));
}

void
USDReference::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobFilePtr file = createKnob<KnobFile>(tr("File"));
    file->setName(kUSDReferenceParamFile);
    file->setHintToolTip(tr("The USD file (.usd, .usda, .usdc, .usdz) or Alembic file (.abc) to reference. With Sequence on, "
                            "a frame-number pattern naming a numbered sequence of them, such as sim.####.abc."));
    file->setFileExtensions({ "usd", "usda", "usdc", "usdz", "abc" });
    file->setAnimationEnabled(false);
    page->addKnob(file);
    _file = file;

    KnobButtonPtr reload = file->createReloadButton(kUSDReferenceParamReload,
                                                    tr("Reads the file again, and every file it sublayers, references or loads as a payload, in "
                                                       "place: every scene using them shows their content on disk. Renders reading scenes are "
                                                       "stopped or waited for first."));
    page->addKnob(reload);
    _reload = reload;

    _primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "Reference"),
                                        tr("The prim the source prim composes at. It is defined when the input scene lacks it, "
                                           "its missing ancestors as Xforms."));

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode"));
    mode->setName(kUSDReferenceParamMode);
    mode->setHintToolTip(tr("The kind of composition arc the node authors on the prim."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("reference", tr("Reference").toStdString(),
                                       tr("The source prim always composes.").toStdString()));
        options.push_back(ChoiceOption("payload", tr("Payload").toStdString(),
                                       tr("The source prim composes while the payload is loaded, which Natron's scenes "
                                          "are by default.")
                                           .toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue((int)eModeReference);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    KnobChoicePtr source = createKnob<KnobChoice>(tr("Source"));
    source->setName(kUSDReferenceParamSource);
    source->setHintToolTip(tr("Where the source prim comes from."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("file", tr("File").toStdString(), tr("A USD file.").toStdString()));
        options.push_back(ChoiceOption("input", tr("Input").toStdString(),
                                       tr("The scene connected to the Source input, every layer of it.").toStdString()));
        source->populateChoices(options);
    }
    source->setDefaultValue((int)eSourceFile);
    source->setAnimationEnabled(false);
    page->addKnob(source);
    _source = source;

    KnobStringPtr sourcePrim = createKnob<KnobString>(tr("Source Prim"));
    sourcePrim->setName(kUSDReferenceParamSourcePrim);
    sourcePrim->setHintToolTip(tr("The absolute path of the prim to reference in the source. Empty references the source's "
                                  "default prim; for the Source input, its first root prim when it has no default prim."));
    sourcePrim->setAnimationEnabled(false);
    page->addKnob(sourcePrim);
    _sourcePrim = sourcePrim;

    KnobBoolPtr instanceable = createKnob<KnobBool>(tr("Instanceable"));
    instanceable->setName(kUSDReferenceParamInstanceable);
    instanceable->setHintToolTip(tr("Marks the prim instanceable, so prims referencing the same source share one copy of "
                                    "it in USD and in renders. Its descendants can then not be edited one by one."));
    instanceable->setDefaultValue(false);
    instanceable->setAnimationEnabled(false);
    page->addKnob(instanceable);
    _instanceable = instanceable;

    _clips->file = file;
    _clips->create(this, page, false, true, tr("Empty is the Source Prim, else the template file's default prim, else its first root prim."));
    _clips->setReloadButton(reload);

    refreshVisibility();
} // USDReference::initializeKnobs

USDReference::SourceEnum
USDReference::getSource() const
{
    KnobChoicePtr source = _source.lock();

    return (source && (source->getValue() == (int)eSourceInput)) ? eSourceInput : eSourceFile;
}

USDReference::SourceEnum
USDReference::getSource(double time,
                        ViewIdx view) const
{
    KnobChoicePtr source = _source.lock();

    return (source && (source->getValueAtTime(time, 0, view) == (int)eSourceInput)) ? eSourceInput : eSourceFile;
}

void
USDReference::refreshVisibility()
{
    const bool file = (getSource() == eSourceFile);

    setSceneKnobSecret(_file.lock(), !file);
    setSceneKnobSecret(_reload.lock(), !file);
    _clips->refreshVisibility();
    // A sequence is of files: the Source input has none.
    setSceneKnobSecret(_clips->sequence.lock(), !file);
    if (!file) {
        KnobGroupPtr group = _clips->group.lock();
        if (group) {
            group->setSecret(true);
        }
    }
}

bool
USDReference::isSequence() const
{
    return (getSource() == eSourceFile) && _clips->isOn();
}

void
USDReference::reloadFile()
{
    KnobFilePtr file = _file.lock();
    const bool sequence = isSequence();
    const std::string pattern = SceneNodeAuthoring::getAnchoredFilePath(file);
    std::string templateError;
    const std::string path = sequence ? _clips->getTemplatePath(pattern, &templateError) : pattern;
    const std::vector<SceneClips::FrameFile> framesBefore = sequence ? SceneClips::listFrames(pattern) : std::vector<SceneClips::FrameFile>();
    PXR_NS::SdfLayerHandle open = path.empty() ? PXR_NS::SdfLayerHandle() : PXR_NS::SdfLayer::Find(path);
    // As USDRead: the node's hash moves once the layers hold the new content, and a reload that
    // ends inside this call leaves the render to the Reload bracket.
    const std::shared_ptr<bool> inCall = std::make_shared<bool>(true);
    const std::weak_ptr<EffectInstance> self = weak_from_this();
    const auto finish = [this, self, inCall, sequence, pattern, framesBefore](bool ok,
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
        for (const KnobFilePtr& reloadedFile : { _file.lock(), _clips->templateFile.lock(), _clips->manifestFile.lock() }) {
            if (reloadedFile) {
                reloadedFile->invalidateFileStamp();
            }
        }
        if (sequence) {
            // The stamps are dropped, so this lists the directory again.
            _clips->followRange(framesBefore, SceneClips::listFrames(pattern));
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
    std::vector<PXR_NS::SdfLayerRefPtr> layers;
    if (open) {
        layers = SceneOps::getOpenFileLayers(PXR_NS::SdfLayerRefPtr(open));
    }
    for (const SceneClips::FrameFile& frame : framesBefore) {
        PXR_NS::SdfLayerHandle clip = PXR_NS::SdfLayer::Find(frame.path);
        if (clip && (std::find(layers.begin(), layers.end(), PXR_NS::SdfLayerRefPtr(clip)) == layers.end())) {
            layers.push_back(PXR_NS::SdfLayerRefPtr(clip));
        }
    }
    if (!layers.empty()) {
        SceneOps::requestFileLayerReload(SceneOps::withoutStalePendingLayers(layers), finish);
    } else {
        finish(true, std::string());
    }
    *inCall = false;
}

bool
USDReference::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    KnobChoicePtr source = _source.lock();
    KnobButtonPtr reload = _reload.lock();
    KnobFilePtr file = _file.lock();
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    // A loaded project keeps the range it was saved with.
    const bool loading = project && project->isLoadingProject();

    if (source && (k == source.get())) {
        refreshVisibility();

        return true;
    }
    if (file && (k == file.get())) {
        if (isSequence() && !loading) {
            _clips->setRangeFromDisk(SceneNodeAuthoring::getAnchoredFilePath(file));
        }

        return false;
    }
    if (_clips->owns(k)) {
        KnobBoolPtr sequence = _clips->sequence.lock();
        if (sequence && (k == sequence.get()) && isSequence() && !loading) {
            _clips->setRangeFromDisk(SceneNodeAuthoring::getAnchoredFilePath(file));
        }
        refreshVisibility();

        return true;
    }
    if (reload && (k == reload.get())) {
        reloadFile();

        return true;
    }

    return false;
}

void
USDReference::onKnobsLoaded()
{
    refreshVisibility();
}

bool
USDReference::getArcPaths(std::string* targetPath,
                          std::string* sourcePath) const
{
    return getArcPaths(getCurrentTime(), ViewIdx(0), targetPath, sourcePath);
}

bool
USDReference::getArcPaths(double time,
                          ViewIdx view,
                          std::string* targetPath,
                          std::string* sourcePath) const
{
    PXR_NS::SdfPath target;
    std::string error;
    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), time, view, &target, &error)) {
        return false;
    }
    *targetPath = target.GetString();
    KnobStringPtr sourcePrimKnob = _sourcePrim.lock();
    const std::string sourcePrim = sourcePrimKnob ? sourcePrimKnob->getValueAtTime(time, 0, view) : std::string();
    const bool valid = PXR_NS::SdfPath::IsValidPathString(sourcePrim) && PXR_NS::SdfPath(sourcePrim).IsAbsolutePath() && PXR_NS::SdfPath(sourcePrim).IsPrimPath();
    *sourcePath = valid ? sourcePrim : std::string();

    return true;
}

SceneEvaluationContext
USDReference::getSceneInputContext(int inputNb,
                                   const SceneEvaluationContext& ctx,
                                   double time,
                                   ViewIdx view) const
{
    if (inputNb != 1) {
        return ctx;
    }
    // Referencing a file, the node reads nothing of the Source input.
    if (getSource(time, view) == eSourceFile) {
        return SceneEvaluationContext(ctx.id, std::make_shared<const SceneLoadSet>(SceneLoadSet::none()));
    }
    std::string targetPath;
    std::string sourcePath;
    if (!getArcPaths(time, view, &targetPath, &sourcePath) || sourcePath.empty()) {
        return SceneEvaluationContext(ctx.id, SceneLoadSetPtr());
    }

    return SceneEvaluationContext(ctx.id, SceneOps::mapReferenceLoadSet(ctx.loadSet, targetPath, sourcePath));
}

void
USDReference::mapSceneInputReach(int inputNb,
                                 double time,
                                 ViewIdx view,
                                 const std::vector<std::string>& in,
                                 std::vector<std::string>* out) const
{
    if (inputNb != 1) {
        *out = in;

        return;
    }
    out->clear();
    std::string targetPath;
    std::string sourcePath;
    if ((getSource() == eSourceFile) || !getArcPaths(time, view, &targetPath, &sourcePath)) {
        return;
    }
    SceneOps::mapReferenceReach(targetPath, sourcePath, in, out);
}

StatusEnum
USDReference::renderScene(const SceneRenderActionArgs& args,
                          ScenePayload* outputScene,
                          std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const SourceEnum sourceKind = getSource();
    KnobChoicePtr modeKnob = _mode.lock();
    const bool payload = modeKnob && (modeKnob->getValue() == (int)eModePayload);
    KnobBoolPtr instanceableKnob = _instanceable.lock();
    const bool instanceable = instanceableKnob && instanceableKnob->getValue();
    KnobStringPtr sourcePrimKnob = _sourcePrim.lock();
    const std::string sourcePrim = sourcePrimKnob ? sourcePrimKnob->getValue() : std::string();

    PXR_NS::SdfPath path;
    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);

    // What the arc points at: a file, or the Source input's stack.
    std::string assetPath;
    PXR_NS::SdfPath sourcePath;
    ScenePayload source;
    std::shared_ptr<SceneClips::AuthorArgs> clips;
    double frameOffset = 0.;
    if (sourceKind == eSourceFile) {
        assetPath = SceneNodeAuthoring::getAnchoredFilePath(_file.lock());
        if (isSequence() && !assetPath.empty()) {
            const std::string pattern = assetPath;
            clips = std::make_shared<SceneClips::AuthorArgs>();
            if (!SceneClips::discover(_clips->getDiscoverArgs(pattern), &clips->sequence, errorMessage)) {
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            _clips->fillAuthorArgs(clips.get());
            KnobStringPtr clipSourcePrimKnob = _clips->clipSourcePrim.lock();
            const std::string clipSourcePrim = clipSourcePrimKnob ? clipSourcePrimKnob->getValue() : std::string();
            if (!clipSourcePrim.empty()) {
                if (!PXR_NS::SdfPath::IsValidPathString(clipSourcePrim) || !PXR_NS::SdfPath(clipSourcePrim).IsAbsolutePath() || !PXR_NS::SdfPath(clipSourcePrim).IsPrimPath()) {
                    *errorMessage = tr("The clip source prim \"%1\" is not an absolute prim path such as /World/Prim.").arg(QString::fromStdString(clipSourcePrim)).toStdString();
                    setPersistentMessage(eMessageTypeError, *errorMessage);

                    return eStatusFailed;
                }
                clips->clipSourcePrim = PXR_NS::SdfPath(clipSourcePrim);
            }
            clips->cancelled = [this]() { return aborted(); };
            assetPath = _clips->getTemplatePath(pattern, errorMessage);
            if (assetPath.empty()) {
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            KnobDoublePtr frameOffsetKnob = _clips->frameOffset.lock();
            frameOffset = frameOffsetKnob ? frameOffsetKnob->getValue() : 0.;
        }
        if (!sourcePrim.empty()) {
            if (!PXR_NS::SdfPath::IsValidPathString(sourcePrim) || !PXR_NS::SdfPath(sourcePrim).IsAbsolutePath() || !PXR_NS::SdfPath(sourcePrim).IsPrimPath()) {
                *errorMessage = tr("The source prim \"%1\" is not an absolute prim path such as /World/Prim.").arg(QString::fromStdString(sourcePrim)).toStdString();
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            sourcePath = PXR_NS::SdfPath(sourcePrim);
        }
    } else {
        source = args.getInputScene(1);
        if (!source.isEmpty()) {
            SceneQueryPool::Lease lease;
            std::vector<std::string> sourcePaths;
            if (!sourcePrim.empty()) {
                sourcePaths.push_back(sourcePrim);
            } else if (!source.getMetadata().defaultPrim.empty()) {
                sourcePaths.push_back("/" + source.getMetadata().defaultPrim);
            }
            if (!borrowStage(source, args.getInputContext(1), sourcePaths, &lease, errorMessage)) {
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            sourcePath = findInputSourcePrim(lease.getStage(), sourcePrim, source.getMetadata().defaultPrim, errorMessage);
            if (sourcePath.IsEmpty()) {
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
        }
        facts.appendU64(source.getContentHash());
    }
    if ((sourceKind == eSourceFile) ? assetPath.empty() : source.isEmpty()) {
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning, ((sourceKind == eSourceFile) ? tr("Set a file to reference; the scene is passed through "
                                                                                    "unchanged.")
                                                                               : tr("Connect the Source input; the scene is passed through "
                                                                                    "unchanged."))
                                                      .toStdString());

        return eStatusOK;
    }
    if ((sourceKind == eSourceFile) && PXR_NS::ArGetResolver().Resolve(assetPath).IsEmpty()) {
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning, tr("The file %1 does not resolve; the scene is passed through unchanged.").arg(QString::fromStdString(assetPath)).toStdString());

        return eStatusOK;
    }
    facts.appendString(sourcePath.GetString());

    // Whether the input defines the prim and which of its ancestors it lacks.
    bool defined = false;
    std::vector<PXR_NS::SdfPath> missing;
    for (PXR_NS::SdfPath parent = path.GetParentPath(); !parent.IsEmpty() && !parent.IsAbsoluteRootPath(); parent = parent.GetParentPath()) {
        missing.insert(missing.begin(), parent);
    }
    if (!upstream.isEmpty()) {
        SceneQueryPool::Lease lease;
        if (!borrowStage(upstream, args.context, { path.GetString() }, &lease, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        defined = prim && prim.IsDefined();
        std::vector<PXR_NS::SdfPath> lacking;
        for (const PXR_NS::SdfPath& ancestor : missing) {
            const PXR_NS::UsdPrim ancestorPrim = stage->GetPrimAtPath(ancestor);
            if (!ancestorPrim || !ancestorPrim.IsDefined()) {
                lacking.push_back(ancestor);
            }
        }
        missing.swap(lacking);
    }
    facts.appendBool(defined);
    facts.appendU64(missing.size());
    for (const PXR_NS::SdfPath& ancestor : missing) {
        facts.appendString(ancestor.GetString());
    }

    const std::string layerTag = getScriptName_mt_safe();
    const std::shared_ptr<const SceneClips::AuthorArgs> clipArgs = clips;
    SceneLayerMemo::AuthorFunc author = [this, path, defined, missing, assetPath, source, sourcePath, payload, instanceable, layerTag, clipArgs, frameOffset](const SceneLayerEdit& edit,
                                                                                                                                                              std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);
        std::string target = assetPath;
        if (!source.isEmpty()) {
            PXR_NS::SdfLayerRefPtr stackLayer = SceneOps::createStackLayer(source, layerTag + "-source");
            if (!stackLayer || !edit.dependencies) {
                *error = tr("USD could not create a layer for the Source input.").toStdString();

                return false;
            }
            std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
            dependencies->layers.push_back(stackLayer);
            dependencies->stacks.push_back(source);
            *edit.dependencies = dependencies;
            target = stackLayer->GetIdentifier();
        }
        PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, path);
        if (!spec) {
            *error = tr("USD could not author %1.").arg(QString::fromStdString(path.GetString())).toStdString();

            return false;
        }
        if (!defined) {
            spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
        }
        for (const PXR_NS::SdfPath& ancestor : missing) {
            PXR_NS::SdfPrimSpecHandle ancestorSpec = edit.layer->GetPrimAtPath(ancestor);
            if (ancestorSpec) {
                ancestorSpec->SetSpecifier(PXR_NS::SdfSpecifierDef);
                ancestorSpec->SetTypeName("Xform");
            }
        }
        if (payload) {
            spec->GetPayloadList().Prepend(PXR_NS::SdfPayload(target, sourcePath));
        } else {
            spec->GetReferenceList().Prepend(PXR_NS::SdfReference(target, sourcePath));
        }
        if (instanceable) {
            spec->SetInstanceable(true);
        }
        if (clipArgs) {
            return authorClips(edit, *clipArgs, path.GetString(), assetPath, sourcePath.GetString(), frameOffset, error);
        }

        return true;
    };

    // Of the input, the layer reads the metadata, whether the prim and its ancestors are
    // defined, and the whole Source stack, which its stack layer sublayers.
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = false;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        // An edit cancelled the sequence's file reads; the next evaluation reads them.
        if (!aborted()) {
            setPersistentMessage(eMessageTypeError, *errorMessage);
        }

        return eStatusFailed;
    }
    if (clips) {
        QStringList warnings;
        {
            std::lock_guard<std::mutex> lock(_clipWarningsMutex);
            if (_clipWarningsKey == SceneClips::getWarningsKey(*clips, assetPath)) {
                for (const std::string& warning : _clipWarnings) {
                    warnings << QString::fromStdString(warning);
                }
            }
        }
        if (!warnings.isEmpty()) {
            setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());

            return eStatusOK;
        }
    }
    clearPersistentMessage(false);

    return eStatusOK;
} // USDReference::renderScene

bool
USDReference::authorClips(const SceneLayerEdit& edit,
                          const SceneClips::AuthorArgs& clips,
                          const std::string& path,
                          const std::string& templatePath,
                          const std::string& sourcePath,
                          double frameOffset,
                          std::string* errorMessage)
{
    SceneClips::AuthorArgs args = clips;

    args.layer = edit.layer;
    args.clipPrimPath = PXR_NS::SdfPath(path);
    PXR_NS::SdfLayerRefPtr templateLayer = SceneFileSource::openLayer(templatePath, errorMessage);
    if (!templateLayer) {
        return false;
    }
    if (args.clipSourcePrim.IsEmpty()) {
        args.clipSourcePrim = sourcePath.empty() ? templateLayer->GetDefaultPrimAsPath() : PXR_NS::SdfPath(sourcePath);
        if (args.clipSourcePrim.IsEmpty() && !templateLayer->GetRootPrims().empty()) {
            args.clipSourcePrim = templateLayer->GetRootPrims().front()->GetPath();
        }
        if (args.clipSourcePrim.IsEmpty()) {
            *errorMessage = tr("%1 has no prim to reference; set Clip Source Prim.").arg(QString::fromStdString(templatePath)).toStdString();

            return false;
        }
    }
    args.timeCodesPerSecond = SceneFileSource::getTimeCodesPerSecond(templateLayer);
    // The clips' times are authored in the node's layer, whose rate can differ from the files',
    // and USD maps clip times as given, without converting between the two rates.
    const double timeCodesPerSecond = SceneNodeAuthoring::getTimeCodesPerSecond(edit);
    args.stageTimeCodesPerSecond = timeCodesPerSecond;
    const double framesPerSecond = (edit.framesPerSecond > 0.) ? edit.framesPerSecond : timeCodesPerSecond;
    args.stageTimeOfFrame = [frameOffset, timeCodesPerSecond, framesPerSecond](double frame) {
        return (frame - frameOffset) * timeCodesPerSecond / framesPerSecond;
    };
    SceneClips::AuthorResult authored;
    if (!SceneClips::author(args, &authored, errorMessage)) {
        return false;
    }
    if (!edit.dependencies) {
        *errorMessage = tr("USD could not keep the sequence's clip manifest.").toStdString();

        return false;
    }
    std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
    dependencies->layers.push_back(authored.manifest);
    *edit.dependencies = dependencies;
    std::lock_guard<std::mutex> lock(_clipWarningsMutex);
    _clipWarningsKey = SceneClips::getWarningsKey(clips, templatePath);
    _clipWarnings = authored.warnings;

    return true;
} // USDReference::authorClips

NATRON_NAMESPACE_EXIT
