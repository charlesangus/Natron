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

#include "USDLensDistortion.h"

#include <algorithm>
#include <string>
#include <tuple>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kLiveTextureLayer = "rgba";

struct CameraTarget {
    PXR_NS::SdfPath camera;
    // The lenses Append keeps first, read from the input: its natron:lenses targets, or its child lenses when it authors none.
    PXR_NS::SdfPathVector lenses;
};

// One map direction: the image on its input when one is connected, else its file.
struct MapSource {
    bool live = false;
    LiveTextureSource source;
    std::string file;
};

/// The URIs the layer authors for source, recorded as one of its live textures: one per frame when the image varies.
SceneLens::MapKeys
liveMapKeys(const SceneLayerEdit& edit,
            const LiveTextureSource& source)
{
    const LiveTextureSource recorded = SceneNodeAuthoring::recordLiveTexture(edit, source);
    SceneLens::MapKeys keys;

    if (!recorded.varying) {
        keys.paths.push_back(recorded.getUri(edit.firstFrame));

        return keys;
    }
    for (double frame : SceneNodeAuthoring::getSampleFrames(edit)) {
        keys.times.push_back(SceneNodeAuthoring::frameToTimeCode(edit, frame).GetValue());
        keys.paths.push_back(recorded.getUri(frame));
    }

    return keys;
}

SceneLens::MapKeys
mapKeys(const SceneLayerEdit& edit,
        const MapSource& map)
{
    if (map.live) {
        return liveMapKeys(edit, map.source);
    }
    SceneLens::MapKeys keys;
    if (!map.file.empty()) {
        keys.paths.push_back(map.file);
    }

    return keys;
}
} // anonymous namespace

USDLensDistortion::USDLensDistortion(NodePtr node)
    : NativeEffectBase(node)
{
}

USDLensDistortion::~USDLensDistortion()
{
}

void
USDLensDistortion::purgeCaches()
{
    SceneLensMapBake::forgetFailures();
}

void
USDLensDistortion::appendNodeContentHash(ContentHasher& h) const
{
    // A map that failed for a reason its file's stamp does not show leaves the knobs' hash as it
    // was once it loads, and the images rendered without it are cached under that hash.
    h.appendU64(SceneLensMapBake::getForgottenFailures());
}

const NodeSpec*
USDLensDistortion::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDLensDistortion::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _primPattern.create(this, page, kUSDLensDistortionParamPrimPattern, tr("Prim Pattern"),
                        tr("The cameras to author the lens on; matches that are not cameras are skipped."));

    KnobStringPtr lensName = createKnob<KnobString>(tr("Lens Name"));
    lensName->setName(kUSDLensDistortionParamLensName);
    lensName->setHintToolTip(tr("The name of the lens prim, a child of each camera."));
    lensName->setDefaultValue("lens");
    lensName->setAnimationEnabled(false);
    page->addKnob(lensName);
    _lensName = lensName;

    KnobChoicePtr addToLenses = createKnob<KnobChoice>(tr("Add To Lenses"));
    addToLenses->setName(kUSDLensDistortionParamAddToLenses);
    addToLenses->setHintToolTip(tr("How the lens joins the lenses each camera lists, the first of which is its default."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("append", tr("Append").toStdString(),
                                       tr("Lists the lens after the lenses the camera already lists, which stay first.").toStdString()));
        options.push_back(ChoiceOption("replace", tr("Replace").toStdString(),
                                       tr("Makes the lens the only one the camera lists.").toStdString()));
        addToLenses->populateChoices(options);
    }
    addToLenses->setDefaultValue((int)eAddToLensesAppend);
    addToLenses->setAnimationEnabled(false);
    page->addKnob(addToLenses);
    _addToLenses = addToLenses;

    KnobGroupPtr lensGroup = createKnob<KnobGroup>(tr("Lens"));
    lensGroup->setName("lens");
    lensGroup->setHintToolTip(tr("The lens distortion authored on each camera."));
    lensGroup->setDefaultValue(true);
    page->addKnob(lensGroup);

    _lens.create(this, lensGroup, true);

    KnobChoicePtr mapType = createKnob<KnobChoice>(tr("Map Type"));
    mapType->setName(kUSDLensDistortionParamMapType);
    mapType->setHintToolTip(tr("How the maps hold positions, for both directions."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kSceneLensMapTypeSTMap, tr("STMap").toStdString(),
                                       tr("Red and green hold the position each pixel reads, normalised over the reference format, "
                                          "(0, 0) being its bottom left.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kSceneLensMapTypeIDistort, tr("IDistort").toStdString(),
                                       tr("Red and green hold the displacement from each pixel's centre to the position it reads, "
                                          "in reference pixels times IDistort Scale.")
                                           .toStdString()));
        mapType->populateChoices(options);
    }
    mapType->setDefaultValue((int)SceneLens::eMapTypeSTMap);
    mapType->setAnimationEnabled(false);
    lensGroup->addKnob(mapType);
    _mapType = mapType;

    KnobDoublePtr idistortScale = createKnob<KnobDouble>(tr("IDistort Scale"));
    idistortScale->setName(kUSDLensDistortionParamIDistortScale);
    idistortScale->setHintToolTip(tr("What the displacements of IDistort maps are multiplied by to give reference pixels."));
    idistortScale->setDefaultValue(1.);
    idistortScale->setDisplayMinimum(0.);
    idistortScale->setDisplayMaximum(10.);
    idistortScale->setAnimationEnabled(false);
    lensGroup->addKnob(idistortScale);
    _idistortScale = idistortScale;

    // The formats OpenImageIO reads, through which the nodes applying the lens load its maps.
    const std::vector<std::string> mapExtensions = { "exr", "tif", "tiff", "tx", "png", "dpx", "hdr" };
    KnobFilePtr undistortFile = createKnob<KnobFile>(tr("Undistort Map File"));
    undistortFile->setName(kUSDLensDistortionParamUndistortMapFile);
    undistortFile->setHintToolTip(tr("The undistort map, an image in undistorted space holding the distorted plate position each "
                                     "pixel reads, when nothing is connected to the Undistort Map input. Authored even when it does "
                                     "not resolve."));
    undistortFile->setAnimationEnabled(false);
    undistortFile->setFileExtensions(mapExtensions);
    lensGroup->addKnob(undistortFile);
    _undistortMapFile = undistortFile;

    KnobFilePtr redistortFile = createKnob<KnobFile>(tr("Redistort Map File"));
    redistortFile->setName(kUSDLensDistortionParamRedistortMapFile);
    redistortFile->setHintToolTip(tr("The redistort map, an image in distorted space holding the undistorted position each pixel "
                                     "reads, when nothing is connected to the Redistort Map input. Authored even when it does not "
                                     "resolve."));
    redistortFile->setAnimationEnabled(false);
    redistortFile->setFileExtensions(mapExtensions);
    lensGroup->addKnob(redistortFile);
    _redistortMapFile = redistortFile;

    updateMapVisibility();

    KnobChoicePtr sourceNode = createKnob<KnobChoice>(tr("Source Node"));
    sourceNode->setName(kUSDLensDistortionParamSourceNode);
    sourceNode->setHintToolTip(tr("The LensDistortion node of this group to copy the lens from."));
    sourceNode->setAnimationEnabled(false);
    sourceNode->setEvaluateOnChange(false);
    sourceNode->setHashExempt(true);
    page->addKnob(sourceNode);
    _sourceNode = sourceNode;

    KnobButtonPtr copy = createKnob<KnobButton>(tr("Copy From Lens Distortion"));
    copy->setName(kUSDLensDistortionParamCopyFromLensDistortion);
    copy->setHintToolTip(tr("Copies the model and the distortion parameters, with their keyframes, from the Source Node into the Lens group. "
                            "A source that reads its parameters from a file copies the values it read, not the file."));
    page->addKnob(copy);
    _copyFromLensDistortion = copy;

    refreshSourceMenu();
}

void
USDLensDistortion::updateMapVisibility()
{
    KnobChoicePtr mapType = _mapType.lock();
    KnobDoublePtr scale = _idistortScale.lock();
    if (mapType && scale) {
        scale->setSecret(mapType->getValue() != (int)SceneLens::eMapTypeIDistort);
    }
}

void
USDLensDistortion::refreshSourceMenu()
{
    KnobChoicePtr menu = _sourceNode.lock();
    if (!menu) {
        return;
    }
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption(kUSDLensDistortionSourceNodeNone, tr("None").toStdString(), ""));
    NodePtr self = getNode();
    NodeCollectionPtr group = self ? self->getGroup() : NodeCollectionPtr();
    if (group) {
        for (const NodePtr& node : group->getNodes()) {
            if (node && node->isActivated() && (node->getPluginID() == PLUGINID_NATRON_LENSDISTORTION)) {
                const std::string name = node->getScriptName_mt_safe();
                options.push_back(ChoiceOption(name, name, ""));
            }
        }
    }
    const std::string picked = menu->getActiveEntry().id;
    const std::vector<ChoiceOption> current = menu->getEntries_mt_safe();
    bool same = current.size() == options.size();
    for (std::size_t i = 0; same && (i < options.size()); ++i) {
        same = (current[i].id == options[i].id);
    }
    if (!same) {
        menu->populateChoices(options);
    }
    for (std::size_t i = 0; i < options.size(); ++i) {
        if (options[i].id == picked) {
            if (menu->getValue() != (int)i) {
                menu->setValue((int)i);
            }
            break;
        }
    }
}

void
USDLensDistortion::copyFromSourceNode()
{
    refreshSourceMenu();
    KnobChoicePtr menu = _sourceNode.lock();
    NodePtr self = getNode();
    NodeCollectionPtr group = self ? self->getGroup() : NodeCollectionPtr();
    const std::string name = menu ? menu->getActiveEntry().id : std::string();
    if (name.empty() || (name == kUSDLensDistortionSourceNodeNone) || !group) {
        setPersistentMessage(eMessageTypeWarning, tr("Choose a LensDistortion node in Source Node first.").toStdString());

        return;
    }
    NodePtr source = group->getNodeByName(name);
    if (!source || (source->getPluginID() != PLUGINID_NATRON_LENSDISTORTION)) {
        setPersistentMessage(eMessageTypeWarning, tr("\"%1\" is not a LensDistortion node of this group.").arg(QString::fromStdString(name)).toStdString());

        return;
    }
    KnobChoicePtr sourceModel = std::dynamic_pointer_cast<KnobChoice>(source->getKnobByName(kLensDistortionParamModel));
    if (!sourceModel) {
        setPersistentMessage(eMessageTypeWarning, tr("\"%1\" has no model knob to copy.").arg(QString::fromStdString(name)).toStdString());

        return;
    }

    UndoStepGuard step(getApp(), tr("Copy From Lens Distortion").toStdString());
    KnobChoicePtr model = _lens.model.lock();
    std::vector<std::tuple<KnobDoublePtr, KnobDoublePtr, int>> copies;
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        KnobDoublePtr dst = _lens.params[def.param].lock();
        KnobDoublePtr src = std::dynamic_pointer_cast<KnobDouble>(source->getKnobByName(def.name));
        if (dst && src) {
            copies.emplace_back(dst, src, std::min(def.dimensions, std::min(dst->getDimension(), src->getDimension())));
        }
    }
    recordKnobEdit(model);
    for (const std::tuple<KnobDoublePtr, KnobDoublePtr, int>& copy : copies) {
        recordKnobEdit(std::get<0>(copy));
    }
    beginChanges();
    if (model) {
        model->setValueFromID(sourceModel->getActiveEntry().id, 0);
    }
    for (const auto& [dst, src, dimensions] : copies) {
        for (int d = 0; d < dimensions; ++d) {
            dst->cloneAndUpdateGui(src.get(), d, d);
        }
    }
    _lens.updateVisibility();
    endChanges();
    clearPersistentMessage(false);
}

void
USDLensDistortion::onKnobsLoaded()
{
    refreshSourceMenu();
    _lens.updateVisibility();
    updateMapVisibility();
}

bool
USDLensDistortion::knobChanged(KnobI* k,
                               ValueChangedReasonEnum /*reason*/,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    if (KnobButtonPtr copy = _copyFromLensDistortion.lock(); copy && (k == copy.get())) {
        copyFromSourceNode();

        return true;
    }
    if (_lens.isModel(k)) {
        _lens.updateVisibility();

        return true;
    }
    if (KnobChoicePtr mapType = _mapType.lock(); mapType && (k == mapType.get())) {
        updateMapVisibility();

        return true;
    }

    return false;
}

StatusEnum
USDLensDistortion::renderScene(const SceneRenderActionArgs& args,
                               ScenePayload* outputScene,
                               std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(kUSDLensDistortionInputScene);
    const std::string pattern = _primPattern.getExpression();
    KnobStringPtr lensNameKnob = _lensName.lock();
    KnobChoicePtr addKnob = _addToLenses.lock();
    if (!lensNameKnob || !addKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    const std::string lensName = lensNameKnob->getValue();
    const SceneLens::AddMode mode = (addKnob->getValue() == (int)eAddToLensesReplace) ? SceneLens::eAddModeReplace : SceneLens::eAddModeAppend;

    if (!PrimSelector::validate(pattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (upstream.isEmpty() || PrimSelector::isBlank(pattern)) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }
    if (!PXR_NS::SdfPath::IsValidIdentifier(lensName)) {
        *errorMessage = tr("\"%1\" is not a valid lens name: use letters, digits and underscores, not starting with a digit.")
                            .arg(QString::fromStdString(lensName))
                            .toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    SceneQueryPool::Lease lease;
    SceneNodeAuthoring::PatternMatches found;
    if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, args.context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &found, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (found.paths.empty()) {
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning,
                             SceneNodeAuthoring::describeNoMatch(pattern, found, tr("the scene is passed through unchanged").toStdString()));

        return eStatusOK;
    }
    if (!lease.isValid()) {
        lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage, [this]() { return aborted(); });
    }
    if (lease.wasAborted()) {
        return eStatusFailed;
    }
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not compose the input scene.").toStdString();
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    const PXR_NS::TfToken lensToken(lensName);
    std::vector<CameraTarget> cameras;
    for (const PXR_NS::SdfPath& path : found.paths) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim || !prim.IsA<PXR_NS::UsdGeomCamera>()) {
            continue;
        }
        const PXR_NS::UsdPrim existing = stage->GetPrimAtPath(path.AppendChild(lensToken));
        if (existing && !SceneLens::isLens(existing) && !existing.GetTypeName().IsEmpty()) {
            *errorMessage = tr("%1 is a %2 in the input scene, not a lens.")
                                .arg(QString::fromStdString(existing.GetPath().GetString()))
                                .arg(QString::fromStdString(existing.GetTypeName().GetString()))
                                .toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        CameraTarget target;
        target.camera = path;
        if (mode == SceneLens::eAddModeAppend) {
            target.lenses = SceneLens::appendBaseTargets(prim);
        }
        cameras.push_back(target);
    }
    if (cameras.empty()) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }

    // A connected input wins over the file of its direction: the image is what the graph shows.
    MapSource undistort;
    MapSource redistort;
    undistort.live = SceneNodeAuthoring::getLiveTextureSource(*this, kUSDLensDistortionInputUndistortMap, kLiveTextureLayer, &undistort.source);
    redistort.live = SceneNodeAuthoring::getLiveTextureSource(*this, kUSDLensDistortionInputRedistortMap, kLiveTextureLayer, &redistort.source);
    KnobChoicePtr mapTypeKnob = _mapType.lock();
    KnobDoublePtr scaleKnob = _idistortScale.lock();
    if (!mapTypeKnob || !scaleKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    if (!undistort.live) {
        undistort.file = SceneNodeAuthoring::getAnchoredFilePath(_undistortMapFile.lock());
    }
    if (!redistort.live) {
        redistort.file = SceneNodeAuthoring::getAnchoredFilePath(_redistortMapFile.lock());
    }
    const SceneLens::MapType mapType = (mapTypeKnob->getValue() == (int)SceneLens::eMapTypeIDistort) ? SceneLens::eMapTypeIDistort : SceneLens::eMapTypeSTMap;
    const double idistortScale = scaleKnob->getValue();

    SceneLayerMemo::AuthorFunc author = [this, cameras, lensName, mode, undistort, redistort, mapType, idistortScale](const SceneLayerEdit& edit,
                                                                                                                      std::string* error) {
        SceneLens::LensValues values;
        if (!_lens.fill(edit, &values, error)) {
            return false;
        }
        values.mapType = mapType;
        values.idistortScale = idistortScale;
        values.undistortMap = mapKeys(edit, undistort);
        values.redistortMap = mapKeys(edit, redistort);
        PXR_NS::UsdStageRefPtr layerStage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!layerStage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        for (const CameraTarget& target : cameras) {
            if (!SceneLens::authorLensOver(layerStage, target.camera, lensName, values, mode, target.lenses, error)) {
                return false;
            }
        }

        return true;
    };

    // Of the input, the layer reads only which cameras match and, for Append, the lenses they
    // list: an edit upstream that keeps those re-stacks the layer without authoring it again.
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(cameras.size());
    for (const CameraTarget& target : cameras) {
        facts.appendString(target.camera.GetString());
        facts.appendU64(target.lenses.size());
        for (const PXR_NS::SdfPath& lens : target.lenses) {
            facts.appendString(lens.GetString());
        }
    }
    // The map images' identities and hashes, without rendering them: the layer reads nothing else of them.
    for (const MapSource* map : { &undistort, &redistort }) {
        facts.appendBool(map->live);
        if (map->live) {
            SceneNodeAuthoring::appendLiveTextureSource(map->source, &facts);
        }
    }
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    // Checked on every evaluation: a file can appear or vanish, or an image fail to render, while the layer stays the same.
    std::vector<std::string> fileWarnings;
    for (const MapSource* map : { &undistort, &redistort }) {
        if (!map->live && !map->file.empty() && PXR_NS::ArGetResolver().Resolve(map->file).IsEmpty()) {
            fileWarnings.push_back(tr("The map file %1 does not resolve; it is authored anyway, and nodes applying the lens fail where it "
                                      "does not resolve.")
                                       .arg(QString::fromStdString(map->file))
                                       .toStdString());
        }
    }
    const bool hasMap = undistort.live || redistort.live || !undistort.file.empty() || !redistort.file.empty();
    if (_lens.isNone() && !hasMap) {
        fileWarnings.push_back(tr("Model is None and the lens has no map: it distorts nothing.").toStdString());
    }
    SceneNodeAuthoring::showLiveTextureWarnings(*this, [&]() {
        std::vector<std::string> result;
        for (const MapSource* map : { &undistort, &redistort }) {
            if (map->live) {
                const std::string failure = SceneNodeAuthoring::getLiveTextureFailure(map->source, args.time);
                if (!failure.empty()) {
                    result.push_back(tr("The map %1 cannot be rendered: %2.").arg(QString::fromStdString(map->source.getUri(args.time))).arg(QString::fromStdString(failure)).toStdString());
                }
            }
        }
        result.insert(result.end(), fileWarnings.begin(), fileWarnings.end());

        return result;
    });

    return eStatusOK;
} // USDLensDistortion::renderScene

NATRON_NAMESPACE_EXIT
