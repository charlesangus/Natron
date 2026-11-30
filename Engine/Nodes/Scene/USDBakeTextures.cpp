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

#include "USDBakeTextures.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
struct ChannelInfo {
    const char* name;
    const char* label;
    bool on;
    const char* hint;
};

// The UsdPreviewSurface inputs MaterialBake reads from the materials, in the order it writes them.
const ChannelInfo kChannels[] = {
    { kMaterialBakePurposeDiffuseColor, "Diffuse Color", true,
      "Bakes the material's diffuseColor input, in the files Filename names as it is." },
    { "emissiveColor", "Emissive Color", false,
      "Bakes the material's emissiveColor input, into files whose name ends in _emissiveColor." },
    { "specularColor", "Specular Color", false,
      "Bakes the material's specularColor input, into files whose name ends in _specularColor." },
    { "metallic", "Metallic", false,
      "Bakes the material's metallic input, into files whose name ends in _metallic, its value in R, G and B." },
    { "roughness", "Roughness", false,
      "Bakes the material's roughness input, into files whose name ends in _roughness, its value in R, G and B." },
    { "clearcoat", "Clearcoat", false,
      "Bakes the material's clearcoat input, into files whose name ends in _clearcoat, its value in R, G and B." },
    { "clearcoatRoughness", "Clearcoat Roughness", false,
      "Bakes the material's clearcoatRoughness input, into files whose name ends in _clearcoatRoughness, its value in R, G and B." },
    { "opacity", "Opacity", false,
      "Bakes the material's opacity input, into files whose name ends in _opacity, its value in R, G and B." },
    { "occlusion", "Occlusion", false,
      "Bakes the material's own occlusion input, into files whose name ends in _occlusion, its value in R, "
      "G and B. Ambient Occlusion computes occlusion from the scene instead." },
};

void
setSecretAndDisabled(const KnobIPtr& knob,
                     bool secret)
{
    if (!knob) {
        return;
    }
    knob->setSecret(secret);
    knob->setAllDimensionsEnabled(!secret);
}

void
setEnabled(const KnobIPtr& knob,
           bool enabled)
{
    if (knob) {
        knob->setAllDimensionsEnabled(enabled);
    }
}

QString
joinPaths(const std::set<std::string>& paths)
{
    QStringList names;

    for (const std::string& path : paths) {
        names.push_back(QString::fromStdString(path));
    }

    return names.join(QString::fromUtf8(", "));
}

// A point instancer draws its prototype subtrees at many points, so a mesh below one is shared like an instance proxy.
bool
isPointInstancerPrototype(const PXR_NS::UsdPrim& mesh)
{
    for (PXR_NS::UsdPrim holder = mesh.GetParent(); holder && !holder.IsPseudoRoot(); holder = holder.GetParent()) {
        const PXR_NS::UsdGeomPointInstancer instancer(holder);
        if (!instancer) {
            continue;
        }
        PXR_NS::SdfPathVector prototypes;
        instancer.GetPrototypesRel().GetTargets(&prototypes);
        for (const PXR_NS::SdfPath& prototype : prototypes) {
            if (mesh.GetPath().HasPrefix(prototype)) {
                return true;
            }
        }
    }

    return false;
}
} // anonymous namespace

USDBakeTextures::USDBakeTextures(NodePtr node)
    : NativeEffectBase(node)
{
}

USDBakeTextures::~USDBakeTextures()
{
}

const std::vector<std::string>&
USDBakeTextures::materialChannels()
{
    static const std::vector<std::string> names = []() {
        std::vector<std::string> all;

        for (const ChannelInfo& info : kChannels) {
            all.push_back(info.name);
        }

        return all;
    }();

    return names;
}

const NodeSpec*
USDBakeTextures::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDBakeTextures::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobOutputFilePtr filename = createKnob<KnobOutputFile>(tr("Filename"));
    filename->setName(kUSDBakeTexturesParamFile);
    filename->setHintToolTip(tr("The OpenEXR files to bake, one per group, channel, UDIM tile and frame, as in "
                                "textures/<group>/<channel>.<UDIM>.####.exr. A relative path is relative to the working "
                                "directory. <UDIM> stands for the tile number and a frame token such as #### for the frame, "
                                "which a range of more than one frame needs. <group> stands for the mesh or material of "
                                "Bake Grouping, its prim path with '/' and other characters a file name cannot hold made "
                                "'_': /World/Box gives World_Box, so textures/World_Box/diffuseColor.1001.0001.exr. Groups "
                                "whose paths give the same name add _2, _3 and so on in path order. A path without "
                                "<group> bakes more than one group into folders named so, inserted before the file name. "
                                "<channel> stands for the channel's name, such as diffuseColor or roughness; a path "
                                "without it takes Diffuse Color as it is and adds _<channel> for any other channel before "
                                "the '.' or '_' that precedes <UDIM>. Missing folders are created and existing files are "
                                "overwritten."));
    filename->setAnimationEnabled(false);
    page->addKnob(filename);
    _filename = filename;

    _primPattern.create(this, page, kUSDBakeTexturesParamPrimPattern, tr("Prim Pattern"),
                        tr("The meshes to bake; other prims the pattern matches are ignored, and so, with a warning, are "
                           "meshes without the UV Primvar and meshes inside instances. Each group of Bake Grouping bakes its "
                           "own UDIM texture set (see Filename)."));
    {
        KnobStringPtr knob = _primPattern.getKnob();
        if (knob) {
            knob->setDefaultValue("//*");
        }
    }

    KnobChoicePtr bakeGrouping = createKnob<KnobChoice>(tr("Bake Grouping"));
    bakeGrouping->setName(kUSDBakeTexturesParamBakeGrouping);
    bakeGrouping->setHintToolTip(tr("Which meshes bake into one UDIM texture set, named by <group> in Filename."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("perMesh", tr("Per Mesh").toStdString(),
                                       tr("Each mesh bakes its own set, so meshes laid out over the same tiles do not overwrite "
                                          "each other. <group> is the mesh's path.")
                                           .toStdString()));
        options.push_back(ChoiceOption("perMaterial", tr("Per Material").toStdString(),
                                       tr("The meshes bound to one material bake into one set, and a mesh without a material "
                                          "into its own. <group> is the material's path. Where meshes of a set overlap in UV, "
                                          "the later mesh in the scene wins.")
                                           .toStdString()));
        bakeGrouping->populateChoices(options);
    }
    bakeGrouping->setDefaultValue((int)eBakeGroupingPerMesh);
    bakeGrouping->setAnimationEnabled(false);
    page->addKnob(bakeGrouping);
    _bakeGrouping = bakeGrouping;

    KnobStringPtr uvPrimvar = createKnob<KnobString>(tr("UV Primvar"));
    uvPrimvar->setName(kUSDBakeTexturesParamUvPrimvar);
    uvPrimvar->setHintToolTip(tr("The texture coordinate primvar of the meshes, which lays out the UDIM tiles: tile 1001 "
                                 "covers 0 to 1 in u and v, the next tile in u is 1002, and each row of ten up in v adds 10."));
    uvPrimvar->setDefaultValue("st");
    uvPrimvar->setAnimationEnabled(false);
    page->addKnob(uvPrimvar);
    _uvPrimvar = uvPrimvar;

    KnobIntPtr resolution = createKnob<KnobInt>(tr("Resolution"));
    resolution->setName(kUSDBakeTexturesParamResolution);
    resolution->setHintToolTip(tr("The width and height, in texels, of every tile file."));
    resolution->setDefaultValue(1024);
    resolution->setMinimum(1);
    resolution->setDisplayMinimum(256);
    resolution->setDisplayMaximum(8192);
    resolution->setAnimationEnabled(false);
    page->addKnob(resolution);
    _resolution = resolution;

    KnobIntPtr padding = createKnob<KnobInt>(tr("Padding"));
    padding->setName(kUSDBakeTexturesParamPadding);
    padding->setHintToolTip(tr("How many texels beyond the edges of the meshes' UV islands take the value of the nearest "
                               "texel of an island, so that filtering a texture near an edge does not blend in the empty "
                               "texels around it. Texels further out are zero."));
    padding->setDefaultValue(4);
    padding->setMinimum(0);
    padding->setDisplayMinimum(0);
    padding->setDisplayMaximum(32);
    padding->setAnimationEnabled(false);
    page->addKnob(padding);
    _padding = padding;

    for (const ChannelInfo& info : kChannels) {
        KnobBoolPtr channel = createKnob<KnobBool>(tr(info.label));
        channel->setName(info.name);
        channel->setHintToolTip(tr(info.hint));
        channel->setDefaultValue(info.on);
        channel->setAnimationEnabled(false);
        page->addKnob(channel);
        _channels.push_back(channel);
    }

    KnobBoolPtr ambientOcclusion = createKnob<KnobBool>(tr("Ambient Occlusion"));
    ambientOcclusion->setName(kUSDBakeTexturesParamAmbientOcclusion);
    ambientOcclusion->setHintToolTip(tr("Bakes ambient occlusion computed from the scene, into files whose name ends in "
                                        "_ambientOcclusion: the share of rays from each texel's point, spread over the "
                                        "hemisphere above it by cosine, that travel Occlusion Distance unblocked, in R, G and "
                                        "B. 1 is fully open, 0 fully occluded."));
    ambientOcclusion->setDefaultValue(false);
    ambientOcclusion->setAnimationEnabled(false);
    page->addKnob(ambientOcclusion);
    _ambientOcclusion = ambientOcclusion;

    KnobIntPtr occlusionSamples = createKnob<KnobInt>(tr("Occlusion Samples"));
    occlusionSamples->setName(kUSDBakeTexturesParamOcclusionSamples);
    occlusionSamples->setHintToolTip(tr("The rays traced per texel for Ambient Occlusion. More rays give less noise and take "
                                        "longer."));
    occlusionSamples->setDefaultValue(64);
    occlusionSamples->setMinimum(1);
    occlusionSamples->setDisplayMinimum(1);
    occlusionSamples->setDisplayMaximum(1024);
    occlusionSamples->setAnimationEnabled(false);
    page->addKnob(occlusionSamples);
    _occlusionSamples = occlusionSamples;

    KnobDoublePtr occlusionDistance = createKnob<KnobDouble>(tr("Occlusion Distance"));
    occlusionDistance->setName(kUSDBakeTexturesParamOcclusionDistance);
    occlusionDistance->setHintToolTip(tr("How far, in scene units, geometry blocks an Ambient Occlusion ray: anything further "
                                         "from the texel's point does not occlude it."));
    occlusionDistance->setDefaultValue(10.);
    occlusionDistance->setMinimum(0.);
    occlusionDistance->setDisplayMinimum(0.);
    occlusionDistance->setDisplayMaximum(100.);
    occlusionDistance->setAnimationEnabled(false);
    page->addKnob(occlusionDistance);
    _occlusionDistance = occlusionDistance;

    KnobChoicePtr occlusionScope = createKnob<KnobChoice>(tr("Occlusion Scope"));
    occlusionScope->setName(kUSDBakeTexturesParamOcclusionScope);
    occlusionScope->setHintToolTip(tr("What blocks Ambient Occlusion rays."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("scene", tr("Whole Scene").toStdString(),
                                       tr("Every mesh the scene draws, so nearby objects darken each other.").toStdString()));
        options.push_back(ChoiceOption("self", tr("Self").toStdString(),
                                       tr("Only the mesh being baked, so a map stays right wherever the mesh is placed.").toStdString()));
        occlusionScope->populateChoices(options);
    }
    occlusionScope->setDefaultValue((int)eOcclusionScopeScene);
    occlusionScope->setAnimationEnabled(false);
    page->addKnob(occlusionScope);
    _occlusionScope = occlusionScope;

    KnobBoolPtr normal = createKnob<KnobBool>(tr("Normal"));
    normal->setName(kUSDBakeTexturesParamNormal);
    normal->setHintToolTip(tr("Bakes the normal the material shades with, its normal input applied to the mesh, in Normal "
                              "Space. A material without a normal input gives a flat map, with a warning naming the mesh."));
    normal->setDefaultValue(false);
    normal->setAnimationEnabled(false);
    page->addKnob(normal);
    _normal = normal;

    KnobChoicePtr normalSpace = createKnob<KnobChoice>(tr("Normal Space"));
    normalSpace->setName(kUSDBakeTexturesParamNormalSpace);
    normalSpace->setHintToolTip(tr("The space Normal is written in."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("tangent", tr("Tangent").toStdString(),
                                       tr("Relative to the surface, in the MikkTSpace tangent frame of the UV Primvar, encoded "
                                          "n * 0.5 + 0.5, into files whose name ends in _normal: a flat map is (0.5, 0.5, 1).")
                                           .toStdString()));
        options.push_back(ChoiceOption("object", tr("Object").toStdString(),
                                       tr("In the mesh's own space, the signed unit normal, into files whose name ends in "
                                          "_objectNormal.")
                                           .toStdString()));
        options.push_back(ChoiceOption("world", tr("World").toStdString(),
                                       tr("In world space, the signed unit normal, into files whose name ends in _worldNormal.")
                                           .toStdString()));
        normalSpace->populateChoices(options);
    }
    normalSpace->setDefaultValue((int)eNormalSpaceTangent);
    normalSpace->setAnimationEnabled(false);
    page->addKnob(normalSpace);
    _normalSpace = normalSpace;

    KnobChoicePtr frameRange = createKnob<KnobChoice>(tr("Frame Range"));
    frameRange->setName(kUSDBakeTexturesParamFrameRange);
    frameRange->setHintToolTip(tr("The frames to bake, each into files of its own."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("project", tr("Project").toStdString(),
                                       tr("The project's frame range.").toStdString()));
        options.push_back(ChoiceOption("manual", tr("Manual").toStdString(),
                                       tr("First Frame to Last Frame.").toStdString()));
        frameRange->populateChoices(options);
    }
    frameRange->setDefaultValue(eFrameRangeProject);
    frameRange->setAnimationEnabled(false);
    page->addKnob(frameRange);
    _frameRange = frameRange;

    KnobIntPtr firstFrame = createKnob<KnobInt>(tr("First Frame"));
    firstFrame->setName(kUSDBakeTexturesParamFirstFrame);
    firstFrame->setHintToolTip(tr("The first frame to bake, when the frame range is Manual."));
    firstFrame->setDefaultValue(0);
    firstFrame->setAnimationEnabled(false);
    firstFrame->disableSlider();
    firstFrame->setAddNewLine(false);
    page->addKnob(firstFrame);
    _firstFrame = firstFrame;

    KnobIntPtr lastFrame = createKnob<KnobInt>(tr("Last Frame"));
    lastFrame->setName(kUSDBakeTexturesParamLastFrame);
    lastFrame->setHintToolTip(tr("The last frame to bake, when the frame range is Manual."));
    lastFrame->setDefaultValue(0);
    lastFrame->setAnimationEnabled(false);
    lastFrame->disableSlider();
    page->addKnob(lastFrame);
    _lastFrame = lastFrame;

    refreshKnobStates();
} // USDBakeTextures::initializeKnobs

void
USDBakeTextures::onKnobsLoaded()
{
    refreshKnobStates();
}

void
USDBakeTextures::refreshKnobStates()
{
    KnobChoicePtr frameRange = _frameRange.lock();
    const bool manual = frameRange && (frameRange->getValue() == eFrameRangeManual);

    setSecretAndDisabled(_firstFrame.lock(), !manual);
    setSecretAndDisabled(_lastFrame.lock(), !manual);

    KnobBoolPtr ambientOcclusion = _ambientOcclusion.lock();
    const bool occlusion = ambientOcclusion && ambientOcclusion->getValue();
    setEnabled(_occlusionSamples.lock(), occlusion);
    setEnabled(_occlusionDistance.lock(), occlusion);
    setEnabled(_occlusionScope.lock(), occlusion);

    KnobBoolPtr normal = _normal.lock();
    setEnabled(_normalSpace.lock(), normal && normal->getValue());
}

bool
USDBakeTextures::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/)
{
    if (reason == eValueChangedReasonTimeChanged) {
        return false;
    }
    KnobChoicePtr frameRange = _frameRange.lock();
    KnobBoolPtr ambientOcclusion = _ambientOcclusion.lock();
    KnobBoolPtr normal = _normal.lock();
    const bool isFrameRange = frameRange && (k == frameRange.get());
    if (!isFrameRange && !(ambientOcclusion && (k == ambientOcclusion.get())) && !(normal && (k == normal.get()))) {
        return false;
    }
    if (isFrameRange) {
        KnobIntPtr firstFrame = _firstFrame.lock();
        KnobIntPtr lastFrame = _lastFrame.lock();
        // Switching to Manual starts from the project's range rather than from 0 to 0.
        if ((frameRange->getValue() == eFrameRangeManual) && firstFrame && lastFrame && (firstFrame->getValue() == 0) && (lastFrame->getValue() == 0)) {
            double first = 0.;
            double last = 0.;
            getApp()->getFrameRange(&first, &last);
            firstFrame->setValue((int)std::floor(first));
            lastFrame->setValue((int)std::floor(last));
        }
    }
    refreshKnobStates();

    return true;
}

void
USDBakeTextures::getFrameRange(double* first,
                               double* last)
{
    KnobChoicePtr frameRange = _frameRange.lock();
    KnobIntPtr firstFrame = _firstFrame.lock();
    KnobIntPtr lastFrame = _lastFrame.lock();

    if (frameRange && (frameRange->getValue() == eFrameRangeManual) && firstFrame && lastFrame) {
        *first = firstFrame->getValue();
        *last = lastFrame->getValue();
    } else {
        getApp()->getFrameRange(first, last);
    }
}

bool
USDBakeTextures::dependsOnProjectFrameRange() const
{
    KnobChoicePtr frameRange = _frameRange.lock();

    return !frameRange || (frameRange->getValue() != eFrameRangeManual);
}

StatusEnum
USDBakeTextures::renderScene(const SceneRenderActionArgs& args,
                             ScenePayload* outputScene,
                             std::string* /*errorMessage*/)
{
    *outputScene = args.getInputScene(0);

    return eStatusOK;
}

StatusEnum
USDBakeTextures::writeFrameRange(int firstFrame,
                                 int lastFrame,
                                 ViewIdx view)
{
    const auto fail = [this](const QString& message) {
        setPersistentMessage(eMessageTypeError, message.toStdString());

        return eStatusFailed;
    };

    clearPersistentMessage(false);

    // Read on this thread, where the render's abort state lives, and polled from the bake's pool
    // threads too, which have none of their own; once seen, the abort stays seen.
    bool userInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr treeRoot;
    ignore_result(getAbortState(&userInteraction, &abortInfo, &treeRoot));
    const std::shared_ptr<std::atomic<bool>> stopped = std::make_shared<std::atomic<bool>>(false);
    const std::function<bool()> cancelled = [this, stopped, abortInfo]() {
        if (stopped->load(std::memory_order_acquire)) {
            return true;
        }
        if ((abortInfo && abortInfo->isAborted()) || isSequentialRenderBeingAborted()) {
            stopped->store(true, std::memory_order_release);

            return true;
        }

        return false;
    };

    std::string usdError;
    if (!SceneOps::checkUsdRuntime(&usdError)) {
        return fail(QString::fromStdString(usdError));
    }
    if (firstFrame > lastFrame) {
        return fail(tr("The frame range is empty: the first frame, %1, is after the last, %2.").arg(firstFrame).arg(lastFrame));
    }

    KnobOutputFilePtr filename = _filename.lock();
    const auto patternAt = [&](int frame) {
        const QString pattern = filename ? filename->generateFileNameAtTime(frame, view) : QString();

        return pattern.isEmpty() ? QString() : QDir::cleanPath(QDir::current().absoluteFilePath(pattern));
    };
    const QString firstPattern = patternAt(firstFrame);
    if (firstPattern.isEmpty()) {
        return fail(tr("No file to bake: set Filename."));
    }
    if (!firstPattern.contains(QString::fromUtf8("<UDIM>"))) {
        return fail(tr("%1 holds no <UDIM> token, which stands for the tile number, as in tex.<UDIM>.####.exr.").arg(firstPattern));
    }
    if (QFileInfo(firstPattern).suffix().toLower() != QString::fromUtf8("exr")) {
        return fail(tr("%1 is not an OpenEXR file name: it must end in .exr.").arg(firstPattern));
    }
    if ((lastFrame > firstFrame) && (patternAt(firstFrame + 1) == firstPattern)) {
        return fail(tr("%1 holds no frame number, so every frame of %2 to %3 would bake over the same files: put #### in it, "
                       "as in tex.<UDIM>.####.exr.")
                        .arg(firstPattern)
                        .arg(firstFrame)
                        .arg(lastFrame));
    }

    KnobChoicePtr bakeGroupingKnob = _bakeGrouping.lock();
    const bool perMaterial = bakeGroupingKnob && (bakeGroupingKnob->getValue() == (int)eBakeGroupingPerMaterial);

    std::set<std::string> purposes;
    for (std::size_t i = 0; i < _channels.size(); ++i) {
        KnobBoolPtr channel = _channels[i].lock();
        if (channel && channel->getValue()) {
            purposes.insert(kChannels[i].name);
        }
    }
    KnobBoolPtr ambientOcclusionKnob = _ambientOcclusion.lock();
    if (ambientOcclusionKnob && ambientOcclusionKnob->getValue()) {
        purposes.insert(kMaterialBakePurposeAmbientOcclusion);
    }
    KnobBoolPtr normalKnob = _normal.lock();
    if (normalKnob && normalKnob->getValue()) {
        purposes.insert(kMaterialBakePurposeNormal);
    }
    // An empty set would bake every channel.
    if (purposes.empty()) {
        return fail(tr("No channel to bake: turn on at least one."));
    }

    const std::string expression = _primPattern.getExpression();
    std::string patternError;
    if (!PrimSelector::validate(expression, &patternError)) {
        return fail(QString::fromStdString(patternError));
    }
    KnobStringPtr uvPrimvarKnob = _uvPrimvar.lock();
    const std::string uvPrimvar = uvPrimvarKnob ? uvPrimvarKnob->getValue() : std::string();
    const PXR_NS::TfToken stName(uvPrimvar.empty() ? std::string("st") : uvPrimvar);

    KnobIntPtr resolutionKnob = _resolution.lock();
    KnobIntPtr paddingKnob = _padding.lock();
    KnobIntPtr occlusionSamplesKnob = _occlusionSamples.lock();
    KnobDoublePtr occlusionDistanceKnob = _occlusionDistance.lock();
    KnobChoicePtr occlusionScopeKnob = _occlusionScope.lock();
    KnobChoicePtr normalSpaceKnob = _normalSpace.lock();
    MaterialBake::TilesArgs settings;
    settings.stName = stName;
    settings.size = resolutionKnob ? resolutionKnob->getValue() : 1024;
    settings.purposes = purposes;
    settings.padding = paddingKnob ? paddingKnob->getValue() : 0;
    settings.occlusionSamples = occlusionSamplesKnob ? occlusionSamplesKnob->getValue() : 64;
    settings.occlusionDistance = occlusionDistanceKnob ? occlusionDistanceKnob->getValue() : 10.;
    settings.occlusionScope = (occlusionScopeKnob && (occlusionScopeKnob->getValue() == (int)eOcclusionScopeSelf))
        ? MaterialBake::eOcclusionScopeSelf
        : MaterialBake::eOcclusionScopeScene;
    switch (normalSpaceKnob ? normalSpaceKnob->getValue() : (int)eNormalSpaceTangent) {
    case eNormalSpaceObject:
        settings.normalSpace = MaterialBake::eNormalSpaceObject;
        break;
    case eNormalSpaceWorld:
        settings.normalSpace = MaterialBake::eNormalSpaceWorld;
        break;
    default:
        settings.normalSpace = MaterialBake::eNormalSpaceTangent;
        break;
    }
    settings.cancelled = cancelled;
    if (settings.size <= 0) {
        return fail(tr("Resolution must be at least 1."));
    }

    AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;

    std::vector<std::string> warnings;
    std::set<std::string> withoutUvs;
    std::set<std::string> instanced;
    for (int frame = firstFrame; frame <= lastFrame; ++frame) {
        if (cancelled()) {
            return eStatusOK;
        }
        const QString pattern = patternAt(frame);

        ScenePayload scene;
        std::string error;
        const RenderRoIRetCode evaluated = evaluateScene(EvaluateSceneArgs(frame, view), &scene, &error);
        if ((evaluated == eRenderRoIRetCodeAborted) || cancelled()) {
            return eStatusOK;
        }
        if (evaluated != eRenderRoIRetCodeOk) {
            return fail(error.empty() ? tr("The input scene could not be evaluated.") : QString::fromStdString(error));
        }
        if (scene.isEmpty()) {
            return fail(tr("There is no input scene to bake the look of."));
        }
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, SceneLoadSet::everything(), &error);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            return fail(error.empty() ? tr("USD could not compose the input scene.") : QString::fromStdString(error));
        }

        MaterialBake::TilesArgs args = settings;
        args.stage = stage;
        args.time = PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(scene, frame, fps));
        args.pathPattern = pattern.toStdString();

        std::vector<PXR_NS::SdfPath> selected;
        if (!SceneOps::selectPrims(stage, expression, &selected, &error, true)) {
            return fail(QString::fromStdString(error));
        }
        for (const PXR_NS::SdfPath& path : selected) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (!prim || !prim.IsA<PXR_NS::UsdGeomMesh>()) {
                continue;
            }
            if (prim.IsInstanceProxy() || isPointInstancerPrototype(prim)) {
                instanced.insert(path.GetString());
                continue;
            }
            const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(stName);
            if (!primvar || !primvar.HasValue()) {
                withoutUvs.insert(path.GetString());
                continue;
            }
            args.meshes.push_back(path);
        }
        if (args.meshes.empty()) {
            QString message = tr("Prim Pattern matches no mesh with the primvar %1 to bake the look of.").arg(QString::fromStdString(stName.GetString()));
            if (!withoutUvs.empty()) {
                message += QString::fromUtf8(" ") + tr("Skipped %1, which have no such primvar.").arg(joinPaths(withoutUvs));
            }
            if (!instanced.empty()) {
                message += QString::fromUtf8(" ") + tr("Skipped %1, which are shared by instances.").arg(joinPaths(instanced));
            }

            return fail(message);
        }
        args.meshPatterns = MaterialBake::groupPathPatterns(args.pathPattern, MaterialBake::bakeGroups(stage, args.meshes, perMaterial));
        for (const std::pair<const PXR_NS::SdfPath, std::string>& meshPattern : args.meshPatterns) {
            const QString directory = QFileInfo(QString::fromStdString(meshPattern.second)).absolutePath();
            if (!QDir().mkpath(directory)) {
                return fail(tr("Cannot create the directory %1.").arg(directory));
            }
        }

        LiveTextureStore::instance().prepare(SceneOps::getLiveTextures(scene), frame, cancelled);
        if (cancelled()) {
            return eStatusOK;
        }
        std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
        std::vector<MaterialBake::BakedFile> baked;
        std::vector<std::string> frameWarnings;
        if (!MaterialBake::bakeTiles(*backend, args, &baked, &frameWarnings, &error)) {
            if (error.empty() || cancelled()) {
                return eStatusOK;
            }

            return fail(QString::fromStdString(error));
        }
        for (const std::string& warning : frameWarnings) {
            if (std::find(warnings.begin(), warnings.end(), warning) == warnings.end()) {
                warnings.push_back(warning);
            }
        }
    }

    QStringList messages;
    for (const std::string& warning : warnings) {
        messages.push_back(QString::fromStdString(warning));
    }
    if (!withoutUvs.empty()) {
        messages.push_back(tr("Skipped %1, which have no primvar %2 to lay out the tiles with.")
                               .arg(joinPaths(withoutUvs))
                               .arg(QString::fromStdString(stName.GetString())));
    }
    if (!instanced.empty()) {
        messages.push_back(tr("Skipped %1, which lie inside instances that share them, so they cannot take textures of their own.")
                               .arg(joinPaths(instanced)));
    }
    if (!messages.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, messages.join(QString::fromUtf8("\n")).toStdString());
    }

    return eStatusOK;
} // USDBakeTextures::writeFrameRange

NATRON_NAMESPACE_EXIT
