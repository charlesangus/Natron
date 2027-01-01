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

#include "USDComponentOutput.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Scene/ComponentLayout.h"
#include "Engine/Nodes/Scene/ComponentThumbnail.h"
#include "Engine/Nodes/Scene/ComponentThumbnailScene.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneComponent.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/Nodes/Scene/USDWriteFiles.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {
// The variants of one variant set, in the order the parts author them.
struct VariantSetNames {
    std::string set;
    std::vector<std::string> names;
};

/**
 * @brief The input's parts, flattened, with the variant sets they author on /ASSET, nested ones
 * included. source is the stack they were flattened from: the flattened layers keep its arcs to
 * anonymous layers, which only it keeps alive.
 **/
struct Assembly {
    ScenePayload source;
    ComponentPartEntries entries;
    ComponentParts parts;
    std::vector<VariantSetNames> sets;
    // The variant sets the strongest geometry and material entries name, empty when no part
    // authors them.
    std::string geometrySet;
    std::string materialSet;
};

typedef std::shared_ptr<const Assembly> AssemblyPtr;

void
collectVariantSets(const PXR_NS::SdfPrimSpecHandle& spec,
                   std::vector<VariantSetNames>* sets)
{
    if (!spec) {
        return;
    }
    for (const auto& entry : spec->GetVariantSets()) {
        const PXR_NS::SdfVariantSetSpecHandle variantSet = entry.second;
        if (!variantSet) {
            continue;
        }
        const std::string setName = variantSet->GetName();
        std::vector<VariantSetNames>::iterator found = std::find_if(sets->begin(), sets->end(), [&setName](const VariantSetNames& s) {
            return s.set == setName;
        });
        if (found == sets->end()) {
            sets->push_back(VariantSetNames { setName, std::vector<std::string>() });
            found = sets->end() - 1;
        }
        for (const PXR_NS::SdfVariantSpecHandle& variant : variantSet->GetVariantList()) {
            const std::string variantName = variant->GetName();
            if (std::find(found->names.begin(), found->names.end(), variantName) == found->names.end()) {
                found->names.push_back(variantName);
            }
            collectVariantSets(variant->GetPrimSpec(), sets);
            // The recursion may have grown sets.
            found = std::find_if(sets->begin(), sets->end(), [&setName](const VariantSetNames& s) {
                return s.set == setName;
            });
        }
    }
}

// The variant set of the strongest entry naming one, empty when none does.
std::string
strongestVariantSet(const std::vector<SceneLayerEntry>& entries)
{
    for (std::vector<SceneLayerEntry>::const_reverse_iterator it = entries.rbegin(); it != entries.rend(); ++it) {
        if (!it->componentPart.variantSet.empty()) {
            return it->componentPart.variantSet;
        }
    }

    return std::string();
}

const VariantSetNames*
findSet(const std::vector<VariantSetNames>& sets,
        const std::string& name)
{
    for (const VariantSetNames& s : sets) {
        if (s.set == name) {
            return &s;
        }
    }

    return nullptr;
}

AssemblyPtr
buildAssembly(const ScenePayload& input)
{
    std::shared_ptr<Assembly> assembly = std::make_shared<Assembly>();

    assembly->source = input;
    assembly->entries = SceneComponent::sortEntries(SceneOps::getLayers(input));
    assembly->parts = SceneComponent::flattenParts(assembly->entries);
    const PXR_NS::SdfPath assetPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kComponentWorkingRoot));
    for (const PXR_NS::SdfLayerRefPtr& part : { assembly->parts.geometry, assembly->parts.material, assembly->parts.extra }) {
        if (part) {
            collectVariantSets(part->GetPrimAtPath(assetPath), &assembly->sets);
        }
    }
    const std::string geometrySet = strongestVariantSet(assembly->entries.geometry);
    if (findSet(assembly->sets, geometrySet)) {
        assembly->geometrySet = geometrySet;
    }
    const std::string materialSet = strongestVariantSet(assembly->entries.material);
    if (findSet(assembly->sets, materialSet) && (materialSet != assembly->geometrySet)) {
        assembly->materialSet = materialSet;
    }

    return assembly;
}

// What the parts are flattened from: every entry but the context ones, with their tags.
U64
hashParts(const ScenePayload& input)
{
    ContentHasher hasher;
    U64 count = 0;

    for (const SceneLayerEntry& entry : SceneOps::getLayers(input)) {
        if (entry.context) {
            continue;
        }
        ++count;
        hasher.appendU64(entry.hash);
        hasher.appendU64((U64)entry.componentPart.part);
        hasher.appendString(entry.componentPart.variantSet);
        hasher.appendString(entry.componentPart.variantName);
    }
    hasher.appendU64(count);

    return hasher.finalize();
}

std::vector<ChoiceOption>
makeOptions(const std::vector<std::string>& names)
{
    std::vector<ChoiceOption> options;

    options.reserve(names.size());
    for (const std::string& name : names) {
        options.push_back(ChoiceOption(name, name, ""));
    }

    return options;
}

const std::size_t kMemoCapacity = 8;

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

bool
isUsdFileName(const QString& name)
{
    const QString extension = QFileInfo(name).suffix().toLower();

    return (extension == QString::fromUtf8("usd")) || (extension == QString::fromUtf8("usda")) || (extension == QString::fromUtf8("usdc"));
}

bool
leavesDirectory(const QString& cleanedRelativePath)
{
    return (cleanedRelativePath == QString::fromUtf8("..")) || cleanedRelativePath.startsWith(QString::fromUtf8("../"));
}

/**
 * @brief How the top file names a file the payload depends on: ./ and the path relative to the
 * folder dir for a file inside it, as pathMode says for any other. Paths that are not absolute,
 * which name no file, are kept as they are.
 **/
std::string
dependencyAssetPath(const std::string& path,
                    const QString& dir,
                    USDWrite::PathModeEnum pathMode)
{
    const QString qpath = QString::fromStdString(path);

    if (!QDir::isAbsolutePath(qpath)) {
        return path;
    }
    const QString absolute = QDir::cleanPath(qpath);
    const QString relative = QDir(dir).relativeFilePath(absolute);
    // Across file systems with no common root a path cannot be made relative.
    const bool canBeRelative = !relative.isEmpty() && QDir::isRelativePath(relative);
    if (canBeRelative && !leavesDirectory(relative)) {
        return (QString::fromUtf8("./") + relative).toStdString();
    }
    if (canBeRelative && (pathMode == USDWrite::ePathModeRelative)) {
        return relative.toStdString();
    }

    return absolute.toStdString();
}

/**
 * @brief The comparison paths (UsdExportLayout::comparisonPath()) of the files scene reads: those
 * its layers, the layers they depend on and the stacks they reference compose, those that cannot
 * be opened and those named by payload arcs, loaded or not.
 **/
void
collectReadFiles(const ScenePayload& scene,
                 std::set<const PXR_NS::SdfLayer*>* visited,
                 std::set<QString>* files)
{
    const auto addPath = [files](const std::string& path) {
        if (!path.empty()) {
            files->insert(UsdExportLayout::comparisonPath(QString::fromStdString(path)));
        }
    };

    for (const SceneLayerEntry& entry : SceneOps::getLayers(scene)) {
        std::vector<PXR_NS::SdfLayerRefPtr> layers(1, entry.layer);
        if (entry.dependencies) {
            layers.insert(layers.end(), entry.dependencies->layers.begin(), entry.dependencies->layers.end());
        }
        for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
            if (!layer || !visited->insert(get_pointer(layer)).second) {
                continue;
            }
            std::vector<std::string> missing;
            std::vector<std::string> payloads;
            for (const PXR_NS::SdfLayerRefPtr& fileLayer : SceneOps::getFileLayerClosure(layer, &missing, &payloads)) {
                if (fileLayer && !fileLayer->IsAnonymous()) {
                    addPath(fileLayer->GetRealPath());
                }
            }
            for (const std::string& path : missing) {
                addPath(path);
            }
            for (const std::string& path : payloads) {
                addPath(path);
            }
        }
        if (entry.dependencies) {
            for (const ScenePayload& stack : entry.dependencies->stacks) {
                collectReadFiles(stack, visited, files);
            }
        }
    }
}

// The root layer metadata a variant layer copies from the top file it sublayers.
void
copyStageMetadata(const PXR_NS::SdfLayerRefPtr& from,
                  const PXR_NS::SdfLayerRefPtr& to)
{
    const PXR_NS::SdfPath root = PXR_NS::SdfPath::AbsoluteRootPath();
    const PXR_NS::TfToken fields[] = {
        PXR_NS::UsdGeomTokens->upAxis,
        PXR_NS::UsdGeomTokens->metersPerUnit,
        PXR_NS::SdfFieldKeys->TimeCodesPerSecond,
        PXR_NS::SdfFieldKeys->FramesPerSecond,
        PXR_NS::SdfFieldKeys->StartTimeCode,
        PXR_NS::SdfFieldKeys->EndTimeCode,
    };

    for (const PXR_NS::TfToken& field : fields) {
        PXR_NS::VtValue value;
        if (from->HasField(root, field, &value)) {
            to->SetField(root, field, value);
        }
    }
}
} // anonymous namespace

namespace {
// The abort flag of the thumbnail write the thread runs, which has no render to carry one.
thread_local AbortableRenderInfoPtr tThumbnailJob;

struct ThumbnailJobScope {
    explicit ThumbnailJobScope(const AbortableRenderInfoPtr& job)
    {
        tThumbnailJob = job;
    }

    ~ThumbnailJobScope()
    {
        tThumbnailJob.reset();
    }
};
} // anonymous namespace

struct USDComponentOutput::Memo {
    std::mutex mutex;
    // Keyed on hashParts(), a few at once, so that a viewer's and a render's evaluations do not
    // flatten again in turn.
    std::map<U64, AssemblyPtr> assemblies;
    // What validating an assembly under some options found, keyed on both.
    std::map<U64, std::vector<ComponentFinding>> findings;
};

USDComponentOutput::USDComponentOutput(NodePtr node)
    : NativeEffectBase(node)
    , _menuRefreshPending(false)
    , _memo(new Memo)
{
    _menuRefresh.setRerun([this]() { return refreshVariantMenus(); });
}

USDComponentOutput::~USDComponentOutput()
{
    cancelThumbnailWrite();
    _thumbnailWorker.stop();
}

const NodeSpec*
USDComponentOutput::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDComponentOutput::quitBackgroundWork(bool blocking)
{
    _menuRefresh.quit(blocking);
    cancelThumbnailWrite();
    _thumbnailWorker.drain(blocking);
}

std::string
USDComponentOutput::getDefaultRootPrim() const
{
    const std::string scriptName = getScriptName_mt_safe();

    return scriptName.empty() ? std::string("Component") : scriptName;
}

std::string
USDComponentOutput::getRootPath() const
{
    KnobStringPtr rootKnob = _rootPrim.lock();
    const std::string name = rootKnob ? rootKnob->getValue() : std::string();

    if (!PXR_NS::SdfPath::IsValidIdentifier(name) || (name == kComponentClassScope)) {
        return std::string();
    }

    return "/" + name;
}

std::string
USDComponentOutput::getDefaultLocation() const
{
    KnobStringPtr rootKnob = _rootPrim.lock();
    const std::string name = rootKnob ? rootKnob->getValue() : getDefaultRootPrim();

    return "assets/" + name + "/" + name + ".usd";
}

void
USDComponentOutput::followRootPrim()
{
    KnobOutputFilePtr location = _location.lock();
    if (!location) {
        return;
    }
    const std::string newDefault = getDefaultLocation();
    const std::string oldDefault = location->getDefaultValue(0);
    if (oldDefault == newDefault) {
        return;
    }
    if (location->getValue() == oldDefault) {
        location->setDefaultValue(newDefault);
    } else {
        location->setDefaultValueWithoutApplying(newDefault);
    }
}

void
USDComponentOutput::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_rootPrim.lock(), getDefaultRootPrim());
    followRootPrim();
}

void
USDComponentOutput::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobStringPtr rootPrim = createKnob<KnobString>(tr("Root Prim"));
    rootPrim->setName(kUSDComponentOutputParamRootPrim);
    rootPrim->setHintToolTip(tr("The name of the component's root prim, which holds everything the parts author under /ASSET. "
                                "It follows the node's name until you type another."));
    rootPrim->setAnimationEnabled(false);
    rootPrim->setDefaultValue(getDefaultRootPrim());
    page->addKnob(rootPrim);
    _rootPrim = rootPrim;

    KnobBoolPtr classInherits = createKnob<KnobBool>(tr("Class Inherits"));
    classInherits->setName(kUSDComponentOutputParamClassInherits);
    classInherits->setHintToolTip(tr("Make the root prim inherit from the class prim /__class__/<Root Prim>, so that a scene "
                                     "using the component can override every instance of it at once."));
    classInherits->setAnimationEnabled(false);
    classInherits->setDefaultValue(true);
    page->addKnob(classInherits);
    _classInherits = classInherits;

    KnobBoolPtr instanceable = createKnob<KnobBool>(tr("Instanceable"));
    instanceable->setName(kUSDComponentOutputParamInstanceable);
    instanceable->setHintToolTip(tr("Mark the root prim instanceable, so that the copies of the component in a scene share "
                                    "one prototype."));
    instanceable->setAnimationEnabled(false);
    instanceable->setDefaultValue(false);
    page->addKnob(instanceable);
    _instanceable = instanceable;

    KnobBoolPtr setDefaults = createKnob<KnobBool>(tr("Set Default Variants"));
    setDefaults->setName(kUSDComponentOutputParamSetDefaultVariants);
    setDefaults->setHintToolTip(tr("Select a variant of every variant set of the component on its root prim and in each part: "
                                   "the defaults below for the geometry and the materials, the first variant for any other "
                                   "set."));
    setDefaults->setAnimationEnabled(false);
    setDefaults->setDefaultValue(true);
    page->addKnob(setDefaults);
    _setDefaultVariants = setDefaults;

    KnobChoicePtr defaultGeometry = createKnob<KnobChoice>(tr("Default Geometry Variant"));
    defaultGeometry->setName(kUSDComponentOutputParamDefaultGeometryVariant);
    defaultGeometry->setHintToolTip(tr("The variant of the component's geometry selected by default. The menu lists the "
                                       "variants upstream; until it lists any, the first variant is selected."));
    defaultGeometry->setAnimationEnabled(false);
    page->addKnob(defaultGeometry);
    _defaultGeometryVariant = defaultGeometry;

    KnobChoicePtr defaultMaterial = createKnob<KnobChoice>(tr("Default Material Variant"));
    defaultMaterial->setName(kUSDComponentOutputParamDefaultMaterialVariant);
    defaultMaterial->setHintToolTip(tr("The variant of the component's materials selected by default. The menu lists the "
                                       "variants upstream; until it lists any, the first variant is selected."));
    defaultMaterial->setAnimationEnabled(false);
    page->addKnob(defaultMaterial);
    _defaultMaterialVariant = defaultMaterial;

    KnobStringPtr assetName = createKnob<KnobString>(tr("Asset Name"));
    assetName->setName(kUSDComponentOutputParamAssetName);
    assetName->setHintToolTip(tr("The name the component's asset info gives it. Empty takes the root prim's name."));
    assetName->setAnimationEnabled(false);
    page->addKnob(assetName);
    _assetName = assetName;

    KnobStringPtr assetVersion = createKnob<KnobString>(tr("Asset Version"));
    assetVersion->setName(kUSDComponentOutputParamAssetVersion);
    assetVersion->setHintToolTip(tr("The version the component's asset info gives it, such as 1 or v002. Empty authors none."));
    assetVersion->setAnimationEnabled(false);
    page->addKnob(assetVersion);
    _assetVersion = assetVersion;

    KnobPagePtr outputPage = createKnob<KnobPage>(tr("Output"));

    KnobOutputFilePtr location = createKnob<KnobOutputFile>(tr("Location"));
    location->setName(kUSDComponentOutputParamLocation);
    location->turnOffSequences();
    location->setFileExtensions({ "usd", "usda", "usdc" });
    location->setHintToolTip(tr("The component's top file, which a scene references, in the component's folder: its "
                                "directory holds the other files. It follows Root Prim until you type another. The "
                                "files the node names are overwritten."));
    location->setAnimationEnabled(false);
    location->setDefaultValue(getDefaultLocation());
    outputPage->addKnob(location);
    _location = location;

    const auto createLayerKnob = [this, &outputPage](const QString& label, const char* name, const QString& toolTip, const char* defaultName) {
        KnobStringPtr knob = createKnob<KnobString>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setAnimationEnabled(false);
        knob->setDefaultValue(defaultName);
        outputPage->addKnob(knob);

        return knob;
    };
    const QString layerNameRule = tr(" A file name relative to Location's directory, ending in .usd, .usda or .usdc.");
    _payloadLayer = createLayerKnob(tr("Payload Layer"), kUSDComponentOutputParamPayloadLayer,
                                    tr("The file the top file loads as its payload, which references the parts.") + layerNameRule,
                                    "payload.usdc");
    _geometryLayer = createLayerKnob(tr("Geometry Layer"), kUSDComponentOutputParamGeometryLayer,
                                     tr("The file holding the component's geometry.") + layerNameRule, "geo.usdc");
    _materialLayer = createLayerKnob(tr("Material Layer"), kUSDComponentOutputParamMaterialLayer,
                                     tr("The file holding the component's materials.") + layerNameRule, "mtl.usdc");
    _extraLayer = createLayerKnob(tr("Extra Layer"), kUSDComponentOutputParamExtraLayer,
                                  tr("The file holding every other edit of the parts, written only when there are some: "
                                     "a file of this name an earlier write left is removed when there are none.")
                                      + layerNameRule,
                                  "extra.usdc");

    KnobChoicePtr pathMode = createKnob<KnobChoice>(tr("Path Mode"));
    pathMode->setName(kUSDComponentOutputParamPathMode);
    pathMode->setHintToolTip(tr("How the component's files refer to files outside its folder, such as textures and the "
                                "USD files the parts read. The component's own files always refer to each other "
                                "relatively, so the folder can move as a whole."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("relative", tr("Relative").toStdString(),
                                       tr("Relative to the written file's directory, so the files can move together. A path "
                                          "that cannot be made relative is written absolute.")
                                           .toStdString()));
        options.push_back(ChoiceOption("absolute", tr("Absolute").toStdString(),
                                       tr("Absolute, so the written file can move on its own.").toStdString()));
        pathMode->populateChoices(options);
    }
    pathMode->setDefaultValue(USDWrite::ePathModeRelative);
    pathMode->setAnimationEnabled(false);
    outputPage->addKnob(pathMode);
    _pathMode = pathMode;

    KnobChoicePtr frameRange = createKnob<KnobChoice>(tr("Frame Range"));
    frameRange->setName(kUSDComponentOutputParamFrameRange);
    frameRange->setHintToolTip(tr("The frames whose time samples are written. Samples outside it are dropped, with samples "
                                  "added at its ends so the animation over it is unchanged."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("project", tr("Project").toStdString(),
                                       tr("The project's frame range.").toStdString()));
        options.push_back(ChoiceOption("manual", tr("Manual").toStdString(),
                                       tr("First Frame to Last Frame.").toStdString()));
        frameRange->populateChoices(options);
    }
    frameRange->setDefaultValue(USDWrite::eFrameRangeProject);
    frameRange->setAnimationEnabled(false);
    outputPage->addKnob(frameRange);
    _frameRange = frameRange;

    KnobIntPtr firstFrame = createKnob<KnobInt>(tr("First Frame"));
    firstFrame->setName(kUSDComponentOutputParamFirstFrame);
    firstFrame->setHintToolTip(tr("The first frame to write, when the frame range is Manual."));
    firstFrame->setDefaultValue(0);
    firstFrame->setAnimationEnabled(false);
    firstFrame->disableSlider();
    firstFrame->setAddNewLine(false);
    outputPage->addKnob(firstFrame);
    _firstFrame = firstFrame;

    KnobIntPtr lastFrame = createKnob<KnobInt>(tr("Last Frame"));
    lastFrame->setName(kUSDComponentOutputParamLastFrame);
    lastFrame->setHintToolTip(tr("The last frame to write, when the frame range is Manual."));
    lastFrame->setDefaultValue(0);
    lastFrame->setAnimationEnabled(false);
    lastFrame->disableSlider();
    outputPage->addKnob(lastFrame);
    _lastFrame = lastFrame;

    KnobBoolPtr exportLiveTextures = createKnob<KnobBool>(tr("Export Live Textures"));
    exportLiveTextures->setName(kUSDComponentOutputParamExportLiveTextures);
    exportLiveTextures->setHintToolTip(tr("Renders the images a USDPreviewSurface's image inputs feed the component to OpenEXR "
                                          "files in a textures folder beside the top file, one per frame for an image "
                                          "that changes over time, and points the materials at them. Off, the files name the "
                                          "images as only this Natron session can read them."));
    exportLiveTextures->setDefaultValue(true);
    exportLiveTextures->setAnimationEnabled(false);
    outputPage->addKnob(exportLiveTextures);
    _exportLiveTextures = exportLiveTextures;

    KnobBoolPtr variantLayers = createKnob<KnobBool>(tr("Variant Layers"));
    variantLayers->setName(kUSDComponentOutputParamVariantLayers);
    variantLayers->setHintToolTip(tr("Also writes, for each variant of Variant Layers Set, a file that sublayers the top file "
                                     "with that variant selected, so that a scene can reference one variant by file name: "
                                     "<top file name>_<variant>.usd in Variant Layers Directory. Files of those names an "
                                     "earlier write left that this one does not produce are removed."));
    variantLayers->setDefaultValue(false);
    variantLayers->setAnimationEnabled(false);
    outputPage->addKnob(variantLayers);
    _variantLayers = variantLayers;

    KnobStringPtr variantLayersSet = createKnob<KnobString>(tr("Variant Layers Set"));
    variantLayersSet->setName(kUSDComponentOutputParamVariantLayersSet);
    variantLayersSet->setHintToolTip(tr("The variant set of the component that Variant Layers writes a file per variant of."));
    variantLayersSet->setDefaultValue(kComponentGeometryVariantSet);
    variantLayersSet->setAnimationEnabled(false);
    outputPage->addKnob(variantLayersSet);
    _variantLayersSet = variantLayersSet;

    KnobStringPtr variantLayersDirectory = createKnob<KnobString>(tr("Variant Layers Directory"));
    variantLayersDirectory->setName(kUSDComponentOutputParamVariantLayersDirectory);
    variantLayersDirectory->setHintToolTip(tr("The directory, relative to Location's and inside it, that Variant Layers writes to. "
                                              "The Asset Gallery lists variant layers only in the default, %1.")
                                               .arg(QString::fromUtf8(ComponentLayout::kVariantLayersDirectory)));
    variantLayersDirectory->setDefaultValue(ComponentLayout::kVariantLayersDirectory);
    variantLayersDirectory->setAnimationEnabled(false);
    outputPage->addKnob(variantLayersDirectory);
    _variantLayersDirectory = variantLayersDirectory;

    KnobBoolPtr recordDependencies = createKnob<KnobBool>(tr("Record Dependencies"));
    recordDependencies->setName(kUSDComponentOutputParamRecordDependencies);
    recordDependencies->setHintToolTip(tr("Lists in the root prim's asset info, as payloadAssetDependencies, every file the "
                                          "payload brings in: the part layers, the USD files they read and their textures, so "
                                          "that a tool can gather the component without opening it."));
    recordDependencies->setDefaultValue(true);
    recordDependencies->setAnimationEnabled(false);
    outputPage->addKnob(recordDependencies);
    _recordDependencies = recordDependencies;

    KnobPagePtr thumbnailPage = createKnob<KnobPage>(tr("Thumbnail"));

    KnobChoicePtr thumbnailMode = createKnob<KnobChoice>(tr("Thumbnail Mode"));
    thumbnailMode->setName(kUSDComponentOutputParamThumbnailMode);
    thumbnailMode->setHintToolTip(tr("Where the thumbnail.png the folder holds beside the top file comes from. A thumbnail "
                                     "that cannot be written is a warning: the component is written all the same."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("none", tr("None").toStdString(),
                                       tr("No thumbnail: a thumbnail.png an earlier write left is removed.").toStdString()));
        options.push_back(ChoiceOption("file", tr("File").toStdString(),
                                       tr("Thumbnail File: a PNG is copied as it is, any other image is converted to an "
                                          "8-bit PNG.")
                                           .toStdString()));
        options.push_back(ChoiceOption("input", tr("Thumbnail Input").toStdString(),
                                       tr("The image of the Thumbnail input at Thumbnail Frame, over its region of "
                                          "definition. With nothing connected no thumbnail is written.")
                                           .toStdString()));
        options.push_back(ChoiceOption("automatic", tr("Automatic").toStdString(),
                                       tr("A render of the written component at Thumbnail Frame, through a camera "
                                          "fitted to its bounds or Thumbnail Camera, lit by the default lights and "
                                          "whatever the Thumbnail Scene input adds, rendered with Thumbnail "
                                          "Renderer.")
                                           .toStdString()));
        thumbnailMode->populateChoices(options);
    }
    thumbnailMode->setDefaultValue(eThumbnailModeAutomatic);
    thumbnailMode->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailMode);
    _thumbnailMode = thumbnailMode;

    KnobFilePtr thumbnailFile = createKnob<KnobFile>(tr("Thumbnail File"));
    thumbnailFile->setName(kUSDComponentOutputParamThumbnailFile);
    thumbnailFile->setHintToolTip(tr("The image the thumbnail is made from when Thumbnail Mode is File."));
    thumbnailFile->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailFile);
    _thumbnailFile = thumbnailFile;

    KnobIntPtr thumbnailFrame = createKnob<KnobInt>(tr("Thumbnail Frame"));
    thumbnailFrame->setName(kUSDComponentOutputParamThumbnailFrame);
    thumbnailFrame->setHintToolTip(tr("The frame of the Thumbnail input, or of the component in Automatic mode, the thumbnail "
                                      "shows. It starts at the project's first frame."));
    thumbnailFrame->setDefaultValue(0);
    thumbnailFrame->setAnimationEnabled(false);
    thumbnailFrame->disableSlider();
    thumbnailPage->addKnob(thumbnailFrame);
    _thumbnailFrame = thumbnailFrame;

    KnobDoublePtr thumbnailYaw = createKnob<KnobDouble>(tr("Thumbnail Yaw"));
    thumbnailYaw->setName(kUSDComponentOutputParamThumbnailYaw);
    thumbnailYaw->setHintToolTip(tr("In Automatic mode, the angle in degrees the fitted camera turns about the up axis: at 0 "
                                    "it looks along the scene's default view direction, -Z for a Y-up scene, +Y for a Z-up "
                                    "one."));
    thumbnailYaw->setDefaultValue(35.);
    thumbnailYaw->setDisplayMinimum(-180.);
    thumbnailYaw->setDisplayMaximum(180.);
    thumbnailYaw->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailYaw);
    _thumbnailYaw = thumbnailYaw;

    KnobDoublePtr thumbnailPitch = createKnob<KnobDouble>(tr("Thumbnail Pitch"));
    thumbnailPitch->setName(kUSDComponentOutputParamThumbnailPitch);
    thumbnailPitch->setHintToolTip(tr("In Automatic mode, the angle in degrees the fitted camera looks down on the component "
                                      "from above the horizon; negative looks up from below."));
    thumbnailPitch->setDefaultValue(20.);
    thumbnailPitch->setMinimum(-89.9);
    thumbnailPitch->setMaximum(89.9);
    thumbnailPitch->setDisplayMinimum(-89.9);
    thumbnailPitch->setDisplayMaximum(89.9);
    thumbnailPitch->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailPitch);
    _thumbnailPitch = thumbnailPitch;

    KnobDoublePtr thumbnailPadding = createKnob<KnobDouble>(tr("Thumbnail Padding"));
    thumbnailPadding->setName(kUSDComponentOutputParamThumbnailPadding);
    thumbnailPadding->setHintToolTip(tr("In Automatic mode, the fraction of the image's half-width and half-height the fitted "
                                        "camera leaves empty around the component's bounds."));
    thumbnailPadding->setDefaultValue(0.1);
    thumbnailPadding->setMinimum(0.);
    thumbnailPadding->setMaximum(0.95);
    thumbnailPadding->setDisplayMinimum(0.);
    thumbnailPadding->setDisplayMaximum(0.5);
    thumbnailPadding->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailPadding);
    _thumbnailPadding = thumbnailPadding;

    KnobChoicePtr thumbnailRenderer = createKnob<KnobChoice>(tr("Thumbnail Renderer"));
    thumbnailRenderer->setName(kUSDComponentOutputParamThumbnailRenderer);
    thumbnailRenderer->setHintToolTip(tr("In Automatic mode, the Hydra render delegate that renders the thumbnail. Natron "
                                         "Utility, the default, renders on the CPU when there is no GPU, so it works on any "
                                         "machine, without a display too; Storm needs OpenGL. A renderer that is not "
                                         "installed or cannot run here writes no thumbnail and warns."));
    {
        std::vector<ChoiceOption> options;
        int utility = 0;
        for (const RenderDelegates::Delegate& delegate : RenderDelegates::list()) {
            if (delegate.id == kRenderDelegateUtilityId) {
                utility = (int)options.size();
            }
            if (delegate.available) {
                options.push_back(ChoiceOption(delegate.id, delegate.displayName, ""));
            } else {
                options.push_back(ChoiceOption(delegate.id,
                                               tr("%1 (unavailable)").arg(QString::fromStdString(delegate.displayName)).toStdString(),
                                               delegate.error));
            }
        }
        thumbnailRenderer->populateChoices(options);
        thumbnailRenderer->setDefaultValue(utility);
    }
    thumbnailRenderer->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailRenderer);
    _thumbnailRenderer = thumbnailRenderer;

    KnobIntPtr thumbnailResolution = createKnob<KnobInt>(tr("Thumbnail Resolution"), 2);
    thumbnailResolution->setName(kUSDComponentOutputParamThumbnailResolution);
    thumbnailResolution->setHintToolTip(tr("In Automatic mode, the width and height in pixels of the rendered thumbnail."));
    thumbnailResolution->setDefaultValue(512, 0);
    thumbnailResolution->setDefaultValue(512, 1);
    thumbnailResolution->setMinimum(1, 0);
    thumbnailResolution->setMinimum(1, 1);
    thumbnailResolution->setDisplayMinimum(1, 0);
    thumbnailResolution->setDisplayMinimum(1, 1);
    thumbnailResolution->setDisplayMaximum(2048, 0);
    thumbnailResolution->setDisplayMaximum(2048, 1);
    thumbnailResolution->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailResolution);
    _thumbnailResolution = thumbnailResolution;

    KnobStringPtr thumbnailCamera = createKnob<KnobString>(tr("Thumbnail Camera"));
    thumbnailCamera->setName(kUSDComponentOutputParamThumbnailCamera);
    thumbnailCamera->setHintToolTip(tr("In Automatic mode, the path of a camera to render through, such as one the "
                                       "Thumbnail Scene input brings, its aperture grown to Thumbnail Resolution's aspect. Empty, a camera is "
                                       "fitted to the component's bounds by Thumbnail Yaw, Thumbnail Pitch and Thumbnail "
                                       "Padding."));
    thumbnailCamera->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailCamera);
    _thumbnailCamera = thumbnailCamera;

    KnobBoolPtr thumbnailDefaultLights = createKnob<KnobBool>(tr("Thumbnail Default Lights"));
    thumbnailDefaultLights->setName(kUSDComponentOutputParamThumbnailDefaultLights);
    thumbnailDefaultLights->setHintToolTip(tr("In Automatic mode, adds a dome light as fill and a distant light as key, from "
                                              "above and to the left of the camera, to whatever lights the Thumbnail Scene "
                                              "input brings."));
    thumbnailDefaultLights->setDefaultValue(true);
    thumbnailDefaultLights->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailDefaultLights);
    _thumbnailDefaultLights = thumbnailDefaultLights;

    KnobChoicePtr thumbnailBackground = createKnob<KnobChoice>(tr("Thumbnail Background"));
    thumbnailBackground->setName(kUSDComponentOutputParamThumbnailBackground);
    thumbnailBackground->setHintToolTip(tr("In Automatic mode, what the thumbnail shows where nothing is rendered."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("transparent", tr("Transparent").toStdString(),
                                       tr("The thumbnail is transparent there.").toStdString()));
        options.push_back(ChoiceOption("colour", tr("Colour").toStdString(),
                                       tr("The render is laid over Thumbnail Background Color, opaque.").toStdString()));
        thumbnailBackground->populateChoices(options);
    }
    thumbnailBackground->setDefaultValue(eThumbnailBackgroundTransparent);
    thumbnailBackground->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailBackground);
    _thumbnailBackground = thumbnailBackground;

    KnobColorPtr thumbnailBackgroundColor = createKnob<KnobColor>(tr("Thumbnail Background Color"), 3);
    thumbnailBackgroundColor->setName(kUSDComponentOutputParamThumbnailBackgroundColor);
    thumbnailBackgroundColor->setHintToolTip(tr("The colour the render is laid over when Thumbnail Background is Colour, in "
                                                "the project's working space."));
    for (int i = 0; i < 3; ++i) {
        thumbnailBackgroundColor->setDefaultValue(0.18, i);
    }
    thumbnailBackgroundColor->setAnimationEnabled(false);
    thumbnailPage->addKnob(thumbnailBackgroundColor);
    _thumbnailBackgroundColor = thumbnailBackgroundColor;

    KnobButtonPtr writeThumbnailButton = createKnob<KnobButton>(tr("Write Thumbnail"));
    writeThumbnailButton->setName(kUSDComponentOutputParamWriteThumbnail);
    writeThumbnailButton->setHintToolTip(tr("Writes thumbnail.png again, as Thumbnail Mode says, into the folder already written "
                                            "at Location, without writing the component's layers. It runs in the background; "
                                            "pressing again or changing a knob stops it."));
    thumbnailPage->addKnob(writeThumbnailButton);
    _writeThumbnailButton = writeThumbnailButton;

    refreshKnobsEnabled();
} // USDComponentOutput::initializeKnobs

void
USDComponentOutput::refreshKnobsEnabled()
{
    KnobBoolPtr setDefaults = _setDefaultVariants.lock();
    const bool enabled = setDefaults && setDefaults->getValue();

    for (const KnobChoicePtr& menu : { _defaultGeometryVariant.lock(), _defaultMaterialVariant.lock() }) {
        if (menu) {
            menu->setAllDimensionsEnabled(enabled);
        }
    }

    KnobChoicePtr frameRange = _frameRange.lock();
    const bool manual = frameRange && (frameRange->getValue() == USDWrite::eFrameRangeManual);
    setSecretAndDisabled(_firstFrame.lock(), !manual);
    setSecretAndDisabled(_lastFrame.lock(), !manual);

    KnobBoolPtr variantLayers = _variantLayers.lock();
    const bool writesVariants = variantLayers && variantLayers->getValue();
    for (const KnobStringPtr& knob : { _variantLayersSet.lock(), _variantLayersDirectory.lock() }) {
        if (knob) {
            knob->setAllDimensionsEnabled(writesVariants);
        }
    }

    KnobChoicePtr thumbnailMode = _thumbnailMode.lock();
    const int mode = thumbnailMode ? thumbnailMode->getValue() : (int)eThumbnailModeNone;
    if (KnobFilePtr thumbnailFile = _thumbnailFile.lock()) {
        thumbnailFile->setAllDimensionsEnabled(mode == eThumbnailModeFile);
    }
    if (KnobIntPtr thumbnailFrame = _thumbnailFrame.lock()) {
        thumbnailFrame->setAllDimensionsEnabled((mode == eThumbnailModeInput) || (mode == eThumbnailModeAutomatic));
    }
    const bool automatic = mode == eThumbnailModeAutomatic;
    const KnobIPtr automaticKnobs[] = { _thumbnailYaw.lock(), _thumbnailPitch.lock(), _thumbnailPadding.lock(), _thumbnailRenderer.lock(), _thumbnailResolution.lock(), _thumbnailCamera.lock(), _thumbnailDefaultLights.lock(), _thumbnailBackground.lock() };
    for (const KnobIPtr& knob : automaticKnobs) {
        if (knob) {
            knob->setAllDimensionsEnabled(automatic);
        }
    }
    KnobChoicePtr background = _thumbnailBackground.lock();
    if (KnobColorPtr backgroundColor = _thumbnailBackgroundColor.lock()) {
        backgroundColor->setAllDimensionsEnabled(automatic && background && (background->getValue() == eThumbnailBackgroundColour));
    }
}

bool
USDComponentOutput::knobChanged(KnobI* k,
                                ValueChangedReasonEnum reason,
                                ViewSpec /*view*/,
                                double /*time*/,
                                bool /*originatedFromMainThread*/)
{
    if (reason == eValueChangedReasonTimeChanged) {
        return false;
    }
    KnobButtonPtr writeThumbnailButton = _writeThumbnailButton.lock();
    if (writeThumbnailButton && (k == writeThumbnailButton.get())) {
        startThumbnailWrite();

        return true;
    }
    cancelThumbnailWrite();
    KnobStringPtr rootPrim = _rootPrim.lock();
    if (rootPrim && (k == rootPrim.get())) {
        followRootPrim();

        return true;
    }
    KnobChoicePtr frameRange = _frameRange.lock();
    if (frameRange && (k == frameRange.get())) {
        KnobIntPtr firstFrame = _firstFrame.lock();
        KnobIntPtr lastFrame = _lastFrame.lock();
        // Switching to Manual starts from the project's range rather than from 0 to 0.
        if ((frameRange->getValue() == USDWrite::eFrameRangeManual) && firstFrame && lastFrame && (firstFrame->getValue() == 0) && (lastFrame->getValue() == 0)) {
            double first = 0.;
            double last = 0.;
            getApp()->getFrameRange(&first, &last);
            firstFrame->setValue((int)std::floor(first));
            lastFrame->setValue((int)std::floor(last));
        }
        refreshKnobsEnabled();

        return true;
    }
    const KnobIPtr toggles[] = { _setDefaultVariants.lock(), _variantLayers.lock(), _thumbnailMode.lock(), _thumbnailBackground.lock() };
    for (const KnobIPtr& toggle : toggles) {
        if (toggle && (k == toggle.get())) {
            refreshKnobsEnabled();

            return true;
        }
    }

    return false;
}

void
USDComponentOutput::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    followRootPrim();
    keepLoadedThumbnailRenderer();
    refreshKnobsEnabled();
    scheduleMenuRefresh();
}

void
USDComponentOutput::keepLoadedThumbnailRenderer()
{
    KnobChoicePtr renderer = _thumbnailRenderer.lock();

    if (!renderer) {
        return;
    }
    // Loading an id the menu lacks leaves the index on the default; the menu gains the id so that
    // the knob, its hash and the next save all name it.
    const ChoiceOption active = renderer->getActiveEntry();
    if (active.id.empty() || renderer->isActiveEntryPresentInEntries()) {
        return;
    }
    renderer->appendChoice(ChoiceOption(active.id,
                                        tr("%1 (not installed)").arg(QString::fromStdString(active.id)).toStdString(),
                                        RenderDelegates::unavailableMessage(active.id)));
    renderer->setValue(renderer->getNumEntries() - 1);
}

void
USDComponentOutput::onEffectCreated(bool /*mayCreateFileDialog*/,
                                    const CreateNodeArgs& args)
{
    KnobIntPtr thumbnailFrame = _thumbnailFrame.lock();
    AppInstancePtr app = getApp();
    if (!thumbnailFrame || !app || !app->getProject() || args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization)) {
        return;
    }
    double first = 0.;
    double last = 0.;
    app->getProject()->getFrameRange(&first, &last);
    thumbnailFrame->setValue((int)std::floor(first));
}

void
USDComponentOutput::getFrameRange(double* first,
                                  double* last)
{
    KnobChoicePtr frameRange = _frameRange.lock();
    KnobIntPtr firstFrame = _firstFrame.lock();
    KnobIntPtr lastFrame = _lastFrame.lock();

    if (frameRange && (frameRange->getValue() == USDWrite::eFrameRangeManual) && firstFrame && lastFrame) {
        *first = firstFrame->getValue();
        *last = lastFrame->getValue();
    } else {
        getApp()->getFrameRange(first, last);
    }
}

bool
USDComponentOutput::dependsOnProjectFrameRange() const
{
    KnobChoicePtr frameRange = _frameRange.lock();

    return !frameRange || (frameRange->getValue() != USDWrite::eFrameRangeManual);
}

void
USDComponentOutput::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    scheduleMenuRefresh();
}

void
USDComponentOutput::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleMenuRefresh();
}

void
USDComponentOutput::scheduleMenuRefresh()
{
    if (_menuRefreshPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
    QMetaObject::invokeMethod(this, [this]() {
        _menuRefreshPending = false;
        refreshVariantMenus(); }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
USDComponentOutput::refreshVariantMenus()
{
    bool noViewer = false;
    const SceneEvaluationContext viewerContext = _menuRefresh.getContext(this, &noViewer);
    const double time = getCurrentTime();
    const std::string rootPath = getRootPath();
    SceneEvaluationContext inputContext = getSceneInputContext(kUSDComponentOutputInputScene, viewerContext, time, ViewIdx(0));
    if (!inputContext.hasSameLoadSet(viewerContext)) {
        inputContext.id = _menuRefresh.getMappedContextId();
    }
    // The input's paths are not the output's: what the search reaches is gathered apart and
    // mapped through the payload arc into the reach the refresh keeps.
    inputContext.reach = std::make_shared<SceneLoadReach>();
    const SceneLoadReachPtr outputReach = viewerContext.reach;
    const EffectInstanceWPtr weakInput(getInput(kUSDComponentOutputInputScene));
    SceneMenuRefresh::WorkFunc work = [weakInput, time, inputContext, outputReach, rootPath](const SceneMenuJob& job, SceneMenuJob::Result* result) {
        if (outputReach && !rootPath.empty()) {
            outputReach->add(std::vector<std::string>(1, rootPath));
        }
        EffectInstancePtr effect = weakInput.lock();
        if (!effect || job.isCancelled()) {
            return;
        }
        ScenePayload scene;
        std::string error;
        const EffectInstance::RenderRoIRetCode code = effect->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0), inputContext, job.getAbortInfo()), &scene, &error);
        std::shared_ptr<const EffectInstance> held = std::move(effect);
        SceneNodeAuthoring::releaseOnMainThread(&held);
        if (outputReach && !rootPath.empty()) {
            std::vector<std::string> mapped;
            SceneOps::mapReferenceReach(rootPath, "/" kComponentWorkingRoot, inputContext.reach->getPrefixes(), &mapped);
            outputReach->add(mapped);
        }
        if ((code != EffectInstance::eRenderRoIRetCodeOk) || job.isCancelled()) {
            return;
        }
        const AssemblyPtr assembly = buildAssembly(scene);
        result->lists.resize(2);
        if (const VariantSetNames* geometry = findSet(assembly->sets, assembly->geometrySet)) {
            result->lists[0] = geometry->names;
        }
        if (const VariantSetNames* material = findSet(assembly->sets, assembly->materialSet)) {
            result->lists[1] = material->names;
        }
    };

    return _menuRefresh.start(this, viewerContext, noViewer, work, [this](const std::shared_ptr<SceneMenuJob>& job) { applyVariantMenus(job); });
}

bool
USDComponentOutput::applyVariantMenus(const std::shared_ptr<SceneMenuJob>& job)
{
    if (!_menuRefresh.take(job)) {
        return false;
    }
    KnobChoicePtr geometry = _defaultGeometryVariant.lock();
    KnobChoicePtr material = _defaultMaterialVariant.lock();
    std::vector<KnobChoicePtr> choices;
    if (geometry) {
        choices.push_back(geometry);
    }
    if (material) {
        choices.push_back(material);
    }

    return SceneNodeAuthoring::applyMenuChoices(this, choices, [&job, &geometry, &material]() {
        const SceneMenuJob::Result result = job->getResult();
        // An evaluation that failed lists nothing, which says nothing about the variants.
        if (result.lists.size() < 2) {
            return true;
        }
        if (geometry) {
            geometry->populateChoices(makeOptions(result.lists[0]));
        }
        if (material) {
            material->populateChoices(makeOptions(result.lists[1]));
        }

        return true;
    });
}

SceneEvaluationContext
USDComponentOutput::getSceneInputContext(int inputNb,
                                         const SceneEvaluationContext& ctx,
                                         double /*time*/,
                                         ViewIdx /*view*/) const
{
    // Only a write reads the Thumbnail Scene, in a context of its own: the output holds none of it.
    if (inputNb == kUSDComponentOutputInputThumbnailScene) {
        return SceneEvaluationContext(ctx.id, std::make_shared<const SceneLoadSet>(SceneLoadSet::none()));
    }
    if (inputNb != kUSDComponentOutputInputScene) {
        return ctx;
    }
    const std::string rootPath = getRootPath();
    if (rootPath.empty()) {
        return SceneEvaluationContext(ctx.id, std::make_shared<const SceneLoadSet>(SceneLoadSet::none()));
    }

    // The input is what the component's payload arc brings in: its /ASSET is the output's root.
    return SceneEvaluationContext(ctx.id, SceneOps::mapReferenceLoadSet(ctx.loadSet, rootPath, "/" kComponentWorkingRoot));
}

void
USDComponentOutput::mapSceneInputReach(int inputNb,
                                       double /*time*/,
                                       ViewIdx /*view*/,
                                       const std::vector<std::string>& in,
                                       std::vector<std::string>* out) const
{
    if (inputNb == kUSDComponentOutputInputThumbnailScene) {
        out->clear();

        return;
    }
    if (inputNb != kUSDComponentOutputInputScene) {
        *out = in;

        return;
    }
    out->clear();
    const std::string rootPath = getRootPath();
    if (rootPath.empty()) {
        return;
    }
    SceneOps::mapReferenceReach(rootPath, "/" kComponentWorkingRoot, in, out);
}

StatusEnum
USDComponentOutput::writeFrameRange(int firstFrame,
                                    int lastFrame,
                                    ViewIdx view)
{
    const auto fail = [this](const QString& message) {
        setPersistentMessage(eMessageTypeError, message.toStdString());

        return eStatusFailed;
    };

    std::string usdError;
    if (!SceneOps::checkUsdRuntime(&usdError)) {
        return fail(QString::fromStdString(usdError));
    }
    if (firstFrame > lastFrame) {
        return fail(tr("The frame range is empty: the first frame, %1, is after the last, %2.").arg(firstFrame).arg(lastFrame));
    }

    KnobStringPtr rootKnob = _rootPrim.lock();
    KnobOutputFilePtr locationKnob = _location.lock();
    KnobStringPtr payloadKnob = _payloadLayer.lock();
    KnobStringPtr geometryKnob = _geometryLayer.lock();
    KnobStringPtr materialKnob = _materialLayer.lock();
    KnobStringPtr extraKnob = _extraLayer.lock();
    KnobChoicePtr pathModeKnob = _pathMode.lock();
    KnobBoolPtr exportLiveTexturesKnob = _exportLiveTextures.lock();
    KnobBoolPtr variantLayersKnob = _variantLayers.lock();
    KnobStringPtr variantSetKnob = _variantLayersSet.lock();
    KnobStringPtr variantDirectoryKnob = _variantLayersDirectory.lock();
    KnobBoolPtr recordDependenciesKnob = _recordDependencies.lock();
    if (!rootKnob || !locationKnob || !payloadKnob || !geometryKnob || !materialKnob || !extraKnob || !pathModeKnob || !exportLiveTexturesKnob || !variantLayersKnob || !variantSetKnob || !variantDirectoryKnob || !recordDependenciesKnob) {
        return fail(tr("The node is being destroyed"));
    }

    const QString pattern = locationKnob->generateFileNameAtTime(firstFrame, view);
    if (pattern.isEmpty()) {
        return fail(tr("No file to write: set Location."));
    }
    const QString topPath = QDir::cleanPath(QDir::current().absoluteFilePath(pattern));
    if (!isUsdFileName(topPath)) {
        return fail(tr("%1 is not a USD file name: it must end in .usd, .usda or .usdc.").arg(topPath));
    }
    const QFileInfo topInfo(topPath);
    const QString dir = topInfo.absolutePath();
    const QString baseName = topInfo.completeBaseName();

    struct NamedFile {
        QString label;
        QString path;
    };
    std::vector<NamedFile> named;
    named.push_back(NamedFile { tr("Location"), topPath });
    enum { ePayload = 0,
           eGeometry,
           eMaterial,
           eExtra,
           eLayerCount };
    const std::pair<QString, KnobStringPtr> layerKnobs[eLayerCount] = {
        { tr("Payload Layer"), payloadKnob },
        { tr("Geometry Layer"), geometryKnob },
        { tr("Material Layer"), materialKnob },
        { tr("Extra Layer"), extraKnob },
    };
    QString layerNames[eLayerCount];
    QString layerPaths[eLayerCount];
    for (int i = 0; i < eLayerCount; ++i) {
        const QString name = QString::fromStdString(layerKnobs[i].second->getValue());
        const QString cleaned = QDir::cleanPath(name);
        if (name.isEmpty() || !QDir::isRelativePath(name) || leavesDirectory(cleaned) || !isUsdFileName(cleaned)) {
            return fail(tr("%1 must name a file inside Location's directory, relative to it, ending in .usd, .usda or .usdc.").arg(layerKnobs[i].first));
        }
        layerNames[i] = cleaned;
        layerPaths[i] = QDir::cleanPath(QDir(dir).absoluteFilePath(cleaned));
        named.push_back(NamedFile { layerKnobs[i].first, layerPaths[i] });
    }

    const bool writeVariants = variantLayersKnob->getValue();
    const std::string variantSet = variantSetKnob->getValue();
    const QString variantDirName = QDir::cleanPath(QString::fromStdString(variantDirectoryKnob->getValue()));
    // Location's own directory is excluded: the sweep of stale variant layers would otherwise
    // reach the files beside the top file.
    const bool variantDirValid = !variantDirName.isEmpty() && (variantDirName != QString::fromUtf8(".")) && QDir::isRelativePath(variantDirName) && !leavesDirectory(variantDirName);
    const QString variantDir = variantDirValid ? QDir::cleanPath(QDir(dir).absoluteFilePath(variantDirName)) : QString();
    if (writeVariants) {
        if (variantSet.empty()) {
            return fail(tr("Variant Layers Set is empty: name the variant set to write a layer per variant of."));
        }
        if (!variantDirValid) {
            return fail(tr("Variant Layers Directory must name a directory inside Location's, relative to it."));
        }
    }

    ScenePayload scene;
    std::string sceneError;
    if (evaluateScene(EvaluateSceneArgs(firstFrame, view), &scene, &sceneError) != eRenderRoIRetCodeOk) {
        if (aborted()) {
            return eStatusFailed;
        }

        return fail(sceneError.empty() ? tr("The component could not be assembled.") : QString::fromStdString(sceneError));
    }
    const std::vector<SceneLayerEntry> entries = SceneOps::getLayers(scene);
    const std::shared_ptr<const SceneLayerDependencies> dependencies = (entries.size() == 1) ? entries.front().dependencies : nullptr;
    if (!dependencies || (dependencies->layers.size() < 3) || dependencies->stacks.empty()) {
        return fail(tr("The component could not be assembled."));
    }
    // In the order renderScene() keeps them.
    const PXR_NS::SdfLayerRefPtr partLayers[eLayerCount] = {
        dependencies->layers[0],
        dependencies->layers[1],
        dependencies->layers[2],
        (dependencies->layers.size() > 3) ? dependencies->layers[3] : PXR_NS::SdfLayerRefPtr(),
    };
    const ScenePayload& input = dependencies->stacks.front();
    const std::string rootName = rootKnob->getValue();
    const PXR_NS::TfToken rootToken(rootName);

    std::vector<std::string> variants;
    if (writeVariants) {
        std::vector<VariantSetNames> sets;
        const PXR_NS::SdfPath assetPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kComponentWorkingRoot));
        for (int i = eGeometry; i < eLayerCount; ++i) {
            if (partLayers[i]) {
                collectVariantSets(partLayers[i]->GetPrimAtPath(assetPath), &sets);
            }
        }
        const VariantSetNames* found = findSet(sets, variantSet);
        if (!found || found->names.empty()) {
            return fail(tr("The component has no variant set %1 for Variant Layers to write a layer per variant of.").arg(QString::fromStdString(variantSet)));
        }
        variants = found->names;
    }
    std::vector<QString> variantPaths;
    for (const std::string& variant : variants) {
        const QString variantName = QString::fromStdString(variant);
        variantPaths.push_back(QDir::cleanPath(QDir(variantDir).absoluteFilePath(baseName + QLatin1Char('_') + variantName + QString::fromUtf8(".usd"))));
        named.push_back(NamedFile { tr("The variant layer of %1").arg(variantName), variantPaths.back() });
    }

    std::map<QString, QString> labelOfPath;
    for (const NamedFile& file : named) {
        const std::pair<std::map<QString, QString>::iterator, bool> inserted = labelOfPath.emplace(UsdExportLayout::comparisonPath(file.path), file.label);
        if (!inserted.second) {
            return fail(tr("%1 and %2 both name %3: each file of the component needs a name of its own.").arg(inserted.first->second, file.label, file.path));
        }
    }
    std::set<QString> readFiles;
    {
        std::set<const PXR_NS::SdfLayer*> visited;
        collectReadFiles(input, &visited, &readFiles);
        for (const NamedFile& file : named) {
            if (readFiles.count(UsdExportLayout::comparisonPath(file.path)) > 0) {
                return fail(tr("The input scene reads %1, which %2 names: the component cannot overwrite a file it is made from.").arg(file.path, file.label));
            }
        }
    }
    if (aborted()) {
        return eStatusFailed;
    }

    ExportSettings settings;
    settings.outputPath = topPath;
    settings.exportMode = USDWrite::eExportModeLayered;
    const USDWrite::PathModeEnum pathMode = (pathModeKnob->getValue() == (int)USDWrite::ePathModeAbsolute) ? USDWrite::ePathModeAbsolute : USDWrite::ePathModeRelative;
    settings.pathMode = pathMode;
    settings.exportLiveTextures = exportLiveTexturesKnob->getValue();
    settings.texturesDirectory = QString::fromUtf8("textures");
    settings.firstFrame = firstFrame;
    settings.lastFrame = lastFrame;
    settings.view = view;
    AppInstancePtr app = getApp();
    settings.fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    if (app && app->getProject()) {
        settings.views = app->getProject()->getProjectViewNames();
        app->getProject()->getEnvironmentVariables(settings.env);
    }
    for (int i = 0; i < eLayerCount; ++i) {
        if (partLayers[i]) {
            settings.stackPaths[partLayers[i]->GetIdentifier()] = layerNames[i];
        }
    }

    std::vector<PXR_NS::SdfLayerRefPtr> variantLayers;
    const std::string topFromVariants = QDir(variantDir).relativeFilePath(topPath).toStdString();
    for (const std::string& variant : variants) {
        const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("component-variant");
        layer->SetSubLayerPaths(std::vector<std::string>(1, topFromVariants));
        layer->SetDefaultPrim(rootToken);
        const PXR_NS::SdfPrimSpecHandle over = PXR_NS::SdfPrimSpec::New(layer, rootName, PXR_NS::SdfSpecifierOver);
        if (!over) {
            return fail(tr("USD could not author the variant layer of %1.").arg(QString::fromStdString(variant)));
        }
        over->SetVariantSelection(variantSet, variant);
        variantLayers.push_back(layer);
    }
    if (aborted()) {
        return eStatusFailed;
    }

    if (!QDir().mkpath(dir)) {
        return fail(tr("Cannot create the directory %1.").arg(dir));
    }
    UsdExport::ExportReport report;
    if (!UsdExport::writeScene(scene, settings, &report, [this]() { return aborted(); })) {
        return report.aborted ? eStatusFailed : fail(report.error);
    }
    QStringList warnings = report.warnings;

    // The export rewrites every asset path against the working directory, the asset identifier
    // among them, and the payload's dependencies are only known once its files exist.
    PXR_NS::TfErrorMark mark;
    const PXR_NS::SdfLayerRefPtr top = PXR_NS::SdfLayer::OpenAsAnonymous(topPath.toStdString());
    const PXR_NS::SdfPrimSpecHandle rootSpec = top ? top->GetPrimAtPath(PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(rootToken)) : PXR_NS::SdfPrimSpecHandle();
    if (!rootSpec) {
        const std::string errors = UsdExportLayout::takeUsdErrors(mark);

        return fail(tr("Cannot read %1 back%2").arg(topPath).arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors)));
    }
    rootSpec->SetAssetInfo(PXR_NS::UsdModelAPIAssetInfoKeys->identifier.GetString(), PXR_NS::VtValue(PXR_NS::SdfAssetPath((QString::fromUtf8("./") + topInfo.fileName()).toStdString())));
    if (recordDependenciesKnob->getValue()) {
        std::vector<PXR_NS::SdfLayerRefPtr> dependencyLayers;
        std::vector<std::string> assets;
        std::vector<std::string> unresolved;
        PXR_NS::UsdUtilsComputeAllDependencies(PXR_NS::SdfAssetPath(layerPaths[ePayload].toStdString()), &dependencyLayers, &assets, &unresolved);
        const QString payloadKey = UsdExportLayout::comparisonPath(layerPaths[ePayload]);
        std::set<std::string> paths;
        for (const PXR_NS::SdfLayerRefPtr& layer : dependencyLayers) {
            if (!layer || layer->IsAnonymous() || layer->GetRealPath().empty()) {
                continue;
            }
            if (UsdExportLayout::comparisonPath(QString::fromStdString(layer->GetRealPath())) != payloadKey) {
                paths.insert(dependencyAssetPath(layer->GetRealPath(), dir, pathMode));
            }
        }
        for (const std::string& asset : assets) {
            paths.insert(dependencyAssetPath(asset, dir, pathMode));
        }
        for (const std::string& path : unresolved) {
            warnings += tr("The component's payload names %1, which cannot be found.").arg(QString::fromStdString(path));
        }
        PXR_NS::VtArray<PXR_NS::SdfAssetPath> recorded;
        for (const std::string& path : paths) {
            recorded.push_back(PXR_NS::SdfAssetPath(path));
        }
        rootSpec->SetAssetInfo(PXR_NS::UsdModelAPIAssetInfoKeys->payloadAssetDependencies.GetString(), PXR_NS::VtValue(recorded));
        // What could not be resolved is warned about above.
        mark.Clear();
    }
    if (!top->Export(topPath.toStdString())) {
        const std::string errors = UsdExportLayout::takeUsdErrors(mark);

        return fail(tr("Cannot write %1%2").arg(topPath).arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors)));
    }

    if (!variantLayers.empty() && !QDir().mkpath(variantDir)) {
        return fail(tr("Cannot create the directory %1.").arg(variantDir));
    }
    for (std::size_t i = 0; i < variantLayers.size(); ++i) {
        copyStageMetadata(top, variantLayers[i]);
        if (!variantLayers[i]->Export(variantPaths[i].toStdString())) {
            const std::string errors = UsdExportLayout::takeUsdErrors(mark);

            return fail(tr("Cannot write %1%2").arg(variantPaths[i]).arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors)));
        }
    }

    KnobChoicePtr thumbnailModeKnob = _thumbnailMode.lock();
    const bool writesThumbnail = thumbnailModeKnob && (thumbnailModeKnob->getValue() != eThumbnailModeNone);
    const QString thumbnailPath = QDir::cleanPath(QDir(dir).absoluteFilePath(QString::fromUtf8(ComponentLayout::kThumbnailFileName)));

    std::set<QString> written;
    written.insert(UsdExportLayout::comparisonPath(topPath));
    for (const QString& path : report.files) {
        written.insert(UsdExportLayout::comparisonPath(path));
    }
    for (const QString& path : variantPaths) {
        written.insert(UsdExportLayout::comparisonPath(path));
    }
    QStringList stale;
    if (!partLayers[eExtra]) {
        stale += layerPaths[eExtra];
    }
    if (!writesThumbnail) {
        stale += thumbnailPath;
    }
    // A top file of another extension comes from an earlier write under another Location; the
    // gallery prefers .usd over .usda and .usdc, so it would keep listing that one.
    for (const char* extension : { ".usd", ".usda", ".usdc" }) {
        stale += QDir(dir).absoluteFilePath(baseName + QString::fromUtf8(extension));
    }
    if (variantDirValid && QDir(variantDir).exists()) {
        const QRegularExpression variantLayerName(QString::fromUtf8("^") + QRegularExpression::escape(baseName + QLatin1Char('_')) + QString::fromUtf8(".+\\.usd$"));
        const QDir variantsDir(variantDir);
        for (const QString& name : variantsDir.entryList(QDir::Files)) {
            if (variantLayerName.match(name).hasMatch()) {
                stale += variantsDir.absoluteFilePath(name);
            }
        }
    }
    for (const QString& path : stale) {
        const QString key = UsdExportLayout::comparisonPath(path);
        if (!QFileInfo(path).isFile() || (written.count(key) > 0)) {
            continue;
        }
        if (readFiles.count(key) > 0) {
            warnings += tr("%1, which an earlier write of the component left, is kept: the input scene reads it.").arg(path);
        } else if (!QFile::remove(path)) {
            warnings += tr("Cannot remove %1, which an earlier write of the component left.").arg(path);
        }
    }

    std::vector<PXR_NS::SdfLayerRefPtr> open;
    QStringList rewritten { topPath };
    for (const QString& path : variantPaths) {
        rewritten += path;
    }
    for (const QString& path : rewritten) {
        const PXR_NS::SdfLayerHandle layer = PXR_NS::SdfLayer::Find(path.toStdString());
        if (layer && !SceneOps::isStalePendingLayer(PXR_NS::SdfLayerRefPtr(layer))) {
            open.push_back(PXR_NS::SdfLayerRefPtr(layer));
        }
    }
    std::string reloadError;
    if (!open.empty() && !SceneOps::reloadFileLayers(open, &reloadError)) {
        return fail(tr("The component was written, but the files open in this session could not be read again: %1").arg(QString::fromStdString(reloadError)));
    }
    const QStringList writtenProblems = validateWrittenComponent(topPath, rootName);
    if (!writtenProblems.isEmpty()) {
        return fail(tr("The component was written, but the files do not compose to a valid component:\n%1").arg(writtenProblems.join(QLatin1Char('\n'))));
    }
    // After the reload: an automatic thumbnail composes the files just written.
    if (writesThumbnail && !writeThumbnail(topPath, thumbnailPath, &warnings)) {
        // The layers are committed by now and stay: only the thumbnail is missing.
        setPersistentMessage(eMessageTypeWarning, tr("The write was cancelled while the thumbnail was being made. The component's files were already written and are left in place, without a new thumbnail.").toStdString());

        return eStatusFailed;
    }

    clearPersistentMessage(false);
    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDComponentOutput::writeFrameRange

bool
USDComponentOutput::writeThumbnail(const QString& topPath,
                                   const QString& path,
                                   QStringList* warnings)
{
    KnobChoicePtr modeKnob = _thumbnailMode.lock();
    KnobFilePtr fileKnob = _thumbnailFile.lock();
    KnobIntPtr frameKnob = _thumbnailFrame.lock();
    AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!modeKnob || !fileKnob || !frameKnob || !project) {
        return !thumbnailAborted();
    }
    const auto warn = [warnings](const QString& reason) {
        *warnings += tr("No thumbnail was written: %1").arg(reason);
    };

    std::string error;
    switch (modeKnob->getValue()) {
    case eThumbnailModeFile: {
        const QString source = QString::fromStdString(SceneNodeAuthoring::getAnchoredFilePath(fileKnob));
        if (source.isEmpty()) {
            warn(tr("Thumbnail Mode is File and Thumbnail File is empty."));
        } else if (!ComponentThumbnail::writeFromFile(*project, source, path, &error)) {
            warn(tr("%1 could not be made the thumbnail: %2").arg(source, QString::fromStdString(error)));
        }

        return !thumbnailAborted();
    }
    case eThumbnailModeInput:
        break;
    case eThumbnailModeAutomatic: {
        ComponentThumbnail::Scene scene;
        QStringList reasons;
        const bool built = buildThumbnailScene(topPath, &scene, &reasons);
        if (thumbnailAborted()) {
            return false;
        }
        for (const QString& reason : reasons) {
            warn(reason);
        }
        if (!built) {
            return true;
        }

        return renderThumbnail(scene, path, warnings);
    }
    default:
        return !thumbnailAborted();
    }

    const EffectInstancePtr connected = getInput(kUSDComponentOutputInputThumbnail);
    if (!connected) {
        warn(tr("Thumbnail Mode is Thumbnail Input and nothing is connected to the Thumbnail input."));

        return true;
    }
    const int frame = frameKnob->getValue();
    // A disabled node renders as its pass-through input, as the engine renders it.
    const NodePtr node = resolveDisabledNode(connected->getNode(), frame);
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (!effect) {
        warn(tr("the node connected to the Thumbnail input is disabled and passes no input through."));

        return true;
    }
    const QString nodeName = QString::fromStdString(node->getFullyQualifiedName());
    RectD rod;
    const StatusEnum rodStatus = effect->getRegionOfDefinition_public(effect->getRenderHash(), frame, RenderScale::identity, ViewIdx(0), &rod, nullptr);
    if ((rodStatus == eStatusFailed) || rod.isNull()) {
        warn(tr("the image of %1 is empty at frame %2.").arg(nodeName).arg(frame));

        return !thumbnailAborted();
    }
    if (rod.isInfinite()) {
        warn(tr("the image of %1 is infinite at frame %2.").arg(nodeName).arg(frame));

        return !thumbnailAborted();
    }
    const NodeMetadataConstPtr metadata = effect->getRenderMetadata(frame, ViewIdx(0));
    const RectI window = rod.toPixelEnclosing(0, metadata ? metadata->getPixelAspectRatio(-1) : 1.);

    LiveTextureSource source;
    source.node = node;
    source.nodeName = node->getFullyQualifiedName();
    source.layer = "rgba";
    // The URI does not name the window, so a scene texture of this node, rendered over its
    // format and overscan, must not be served for the thumbnail, rendered over the image.
    ContentHasher thumbnailHash;
    thumbnailHash.appendU64(effect->getHash());
    thumbnailHash.appendString("thumbnail");
    source.contentHash = thumbnailHash.finalize();
    // Varying, so the URI names the frame: the content hash does not.
    source.varying = true;
    source.firstFrame = frame;
    source.lastFrame = frame;
    source.windows = std::make_shared<const std::vector<LiveTextureWindow>>(1, LiveTextureWindow { window, window });

    LiveTextureStore& store = LiveTextureStore::instance();
    const std::string uri = source.getUri(frame);
    LiveTextureBufferConstPtr buffer = store.find(uri);
    if (!buffer) {
        store.prepare(LiveTextureSourceList(1, source), frame, [this, job = tThumbnailJob]() {
            return aborted() || (job && job->isAborted());
        });
        if (thumbnailAborted()) {
            return false;
        }
        buffer = store.find(uri);
    }
    if (!buffer) {
        const std::string failure = store.getFailure(uri);
        warn(tr("the image of %1 at frame %2 could not be rendered%3").arg(nodeName).arg(frame).arg(failure.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(failure)));

        return true;
    }

    // The buffer's rows run bottom-up, the file's top-down; its colour is not premultiplied.
    const int width = buffer->getWidth();
    const int height = buffer->getHeight();
    std::vector<float> rgba(std::size_t(width) * std::size_t(height) * 4);
    for (int y = 0; y < height; ++y) {
        const float* row = buffer->getRow(height - 1 - y);
        std::copy(row, row + std::size_t(width) * 4, rgba.begin() + (std::ptrdiff_t)(std::size_t(y) * std::size_t(width) * 4));
    }
    if (!ComponentThumbnail::writePng(rgba.data(), width, height, false, *project, path, &error)) {
        warn(tr("cannot write %1: %2").arg(path, QString::fromStdString(error)));
    }

    return !thumbnailAborted();
} // USDComponentOutput::writeThumbnail

// Opens the top file just written in a stage of its own, every payload loaded, and returns what
// is wrong with what the files compose to: those problems are not visible in the in-memory layers.
QStringList
USDComponentOutput::validateWrittenComponent(const QString& topPath,
                                             const std::string& rootName)
{
    const PXR_NS::TfToken rootToken(rootName);
    QStringList problems;
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(topPath.toStdString(), PXR_NS::UsdStage::LoadAll);
    if (!stage) {
        problems += tr("%1 cannot be opened as a stage.").arg(topPath);

        return problems;
    }
    const PXR_NS::UsdPrim root = stage->GetPrimAtPath(PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(rootToken));
    if (!root) {
        problems += tr("%1 composes without the root prim /%2.").arg(topPath, QString::fromStdString(rootToken.GetString()));

        return problems;
    }
    for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(root, PXR_NS::UsdTraverseInstanceProxies(PXR_NS::UsdPrimAllPrimsPredicate))) {
        for (const PXR_NS::PcpErrorBasePtr& error : prim.GetPrimIndex().GetLocalErrors()) {
            problems += QString::fromStdString(error->ToString());
        }
    }
    PXR_NS::TfToken kind;
    if (!PXR_NS::UsdModelAPI(root).GetKind(&kind) || (kind != PXR_NS::KindTokens->component)) {
        problems += tr("The written root prim /%1 does not have kind component.").arg(QString::fromStdString(rootToken.GetString()));
    }
    if (stage->GetDefaultPrim() != root) {
        problems += tr("The written file's default prim is not /%1.").arg(QString::fromStdString(rootToken.GetString()));
    }
    if (!root.GetChild(PXR_NS::TfToken(kComponentGeometryScope))) {
        problems += tr("The payload of /%1 composes without its %2 prim.").arg(QString::fromStdString(rootToken.GetString()), QString::fromUtf8(kComponentGeometryScope));
    }
    const PXR_NS::UsdVariantSets variantSets = root.GetVariantSets();
    for (const std::string& name : variantSets.GetNames()) {
        const PXR_NS::UsdVariantSet set = variantSets.GetVariantSet(name);
        const std::string selection = set.GetVariantSelection();
        if (selection.empty()) {
            continue;
        }
        const std::vector<std::string> names = set.GetVariantNames();
        if (std::find(names.begin(), names.end(), selection) == names.end()) {
            problems += tr("The default selection %1 of variant set %2 is not one of its variants.").arg(QString::fromStdString(selection), QString::fromStdString(name));
        }
    }

    return problems;
}

bool
USDComponentOutput::thumbnailAborted() const
{
    return aborted() || (tThumbnailJob && tThumbnailJob->isAborted());
}

void
USDComponentOutput::cancelThumbnailWrite()
{
    std::lock_guard<std::mutex> l(_thumbnailLock);

    if (_thumbnailJob) {
        _thumbnailJob->setAborted();
    }
}

bool
USDComponentOutput::waitThumbnailWrite(int timeoutMs) const
{
    return _thumbnailWorker.waitIdle(timeoutMs);
}

bool
USDComponentOutput::startThumbnailWrite()
{
    cancelThumbnailWrite();

    const auto fail = [this](const QString& message) {
        setPersistentMessage(eMessageTypeError, message.toStdString());

        return false;
    };
    std::string usdError;
    if (!SceneOps::checkUsdRuntime(&usdError)) {
        return fail(QString::fromStdString(usdError));
    }
    KnobOutputFilePtr locationKnob = _location.lock();
    KnobChoicePtr modeKnob = _thumbnailMode.lock();
    if (!locationKnob || !modeKnob) {
        return fail(tr("The node is being destroyed"));
    }
    double firstFrame = 0.;
    double lastFrame = 0.;
    getFrameRange(&firstFrame, &lastFrame);
    const QString pattern = locationKnob->generateFileNameAtTime((int)std::floor(firstFrame), ViewIdx(0));
    if (pattern.isEmpty()) {
        return fail(tr("No file to write: set Location."));
    }
    const QString topPath = QDir::cleanPath(QDir::current().absoluteFilePath(pattern));
    if (!isUsdFileName(topPath)) {
        return fail(tr("%1 is not a USD file name: it must end in .usd, .usda or .usdc.").arg(topPath));
    }
    if (!QFileInfo(topPath).isFile()) {
        return fail(tr("%1 does not exist: write the component before writing its thumbnail.").arg(topPath));
    }
    if (modeKnob->getValue() == eThumbnailModeNone) {
        clearPersistentMessage(false);
        setPersistentMessage(eMessageTypeWarning, tr("Thumbnail Mode is None: there is no thumbnail to write.").toStdString());

        return false;
    }
    const QString path = QDir::cleanPath(QFileInfo(topPath).absoluteDir().absoluteFilePath(QString::fromUtf8(ComponentLayout::kThumbnailFileName)));

    const AbortableRenderInfoPtr job = AbortableRenderInfo::create(true, 0);
    {
        std::lock_guard<std::mutex> l(_thumbnailLock);
        _thumbnailJob = job;
    }
    const EffectInstanceWPtr weakSelf = weak_from_this();
    _thumbnailWorker.post(getApp(), [this, weakSelf, job, topPath, path]() {
        // Held until the job ends, so the node outlives it; released on the main thread.
        const SceneNodeAuthoring::EffectReleasedOnMainThread held(weakSelf.lock());
        if (!held.get() || job->isAborted()) {
            return;
        }
        QStringList warnings;
        bool completed = false;
        {
            const ThumbnailJobScope scope(job);
            try {
                completed = writeThumbnail(topPath, path, &warnings);
            } catch (...) {
                warnings += tr("No thumbnail was written: the thumbnail could not be made.");
                completed = true;
            }
        }
        if (!completed || job->isAborted()) {
            return;
        }
        QMetaObject::invokeMethod(this, [this, job, warnings]() { finishThumbnailWrite(job, warnings); }, Qt::QueuedConnection); }, []() {});

    return true;
}

void
USDComponentOutput::finishThumbnailWrite(const AbortableRenderInfoPtr& job,
                                         const QStringList& warnings)
{
    {
        std::lock_guard<std::mutex> l(_thumbnailLock);
        if ((_thumbnailJob != job) || job->isAborted()) {
            return;
        }
        _thumbnailJob.reset();
    }
    clearPersistentMessage(false);
    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }
}

bool
USDComponentOutput::renderThumbnail(const ComponentThumbnail::Scene& scene,
                                    const QString& path,
                                    QStringList* warnings)
{
    KnobChoicePtr rendererKnob = _thumbnailRenderer.lock();
    KnobIntPtr resolutionKnob = _thumbnailResolution.lock();
    KnobChoicePtr backgroundKnob = _thumbnailBackground.lock();
    KnobColorPtr colorKnob = _thumbnailBackgroundColor.lock();
    AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const auto warn = [warnings](const QString& reason) {
        *warnings += tr("No thumbnail was written: %1").arg(reason);
    };
    if (!rendererKnob || !resolutionKnob || !backgroundKnob || !colorKnob || !project) {
        warn(tr("the node is being destroyed."));

        return !thumbnailAborted();
    }

    HydraRender::Request request;
    request.owner = this;
    request.scene = scene.payload;
    request.time = scene.time;
    request.frustum = scene.frustum;
    request.camera = scene.camera;
    request.fit = HydraRender::eFitModeExpand;
    request.width = resolutionKnob->getValue(0);
    request.height = resolutionKnob->getValue(1);
    request.showRender = true;
    request.showProxy = false;
    request.showGuides = false;
    request.renderer = rendererKnob->getActiveEntry().id;
    request.aborted = [this, job = tThumbnailJob]() {
        return aborted() || (job && job->isAborted());
    };
    request.abortedAnyThread = [job = tThumbnailJob]() {
        return job && job->isAborted();
    };
    request.threads = appPTR->getStableNCPUsForEffect();
    request.interactive = false;
    request.planes = 1u << HydraRender::ePlaneColor;
    if (request.renderer.empty()) {
        request.renderer = kRenderDelegateUtilityId;
    }
    // Both backgrounds go under the render, which must leave alpha zero where the default rig's dome would show.
    request.settings = RenderSettingsPrim::transparentBackground(request.renderer);

    HydraRender::Result result;
    std::string error;
    const bool rendered = HydraRender::render(request, &result, &error);
    HydraRender::release(this);
    if (thumbnailAborted()) {
        return false;
    }
    const QString rendererName = QString::fromStdString(rendererKnob->getActiveEntry().label);
    if (!rendered) {
        warn(tr("%1 could not render the component%2").arg(rendererName.isEmpty() ? QString::fromStdString(request.renderer) : rendererName).arg(error.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(error)));

        return true;
    }
    const std::size_t width = (std::size_t)request.width;
    const std::size_t height = (std::size_t)request.height;
    const std::size_t rowFloats = width * 4;
    if (result.rgba.size() != rowFloats * height) {
        warn(tr("%1 rendered no colour.").arg(rendererName));

        return true;
    }

    const bool overColour = backgroundKnob->getValue() == eThumbnailBackgroundColour;
    float background[3] = { 0.f, 0.f, 0.f };
    for (int i = 0; i < 3; ++i) {
        background[i] = (float)colorKnob->getValue(i);
    }
    // The render's rows run bottom-up and its colour is premultiplied, which the over below needs.
    std::vector<float> rgba(rowFloats * height);
    for (std::size_t y = 0; y < height; ++y) {
        const float* from = &result.rgba[(height - 1 - y) * rowFloats];
        float* to = &rgba[y * rowFloats];
        for (std::size_t x = 0; x < width; ++x) {
            const float* in = from + x * 4;
            float* out = to + x * 4;
            if (overColour) {
                const float under = 1.f - std::min(1.f, std::max(0.f, in[3]));
                for (int c = 0; c < 3; ++c) {
                    out[c] = in[c] + background[c] * under;
                }
                out[3] = 1.f;
            } else {
                std::copy(in, in + 4, out);
            }
        }
    }
    if (!ComponentThumbnail::writePng(rgba.data(), (int)width, (int)height, true, *project, path, &error)) {
        warn(tr("cannot write %1: %2").arg(path, QString::fromStdString(error)));
    }

    return !thumbnailAborted();
} // USDComponentOutput::renderThumbnail

bool
USDComponentOutput::buildThumbnailScene(const QString& topPath,
                                        ComponentThumbnail::Scene* scene,
                                        QStringList* warnings)
{
    KnobIntPtr frameKnob = _thumbnailFrame.lock();
    KnobDoublePtr yawKnob = _thumbnailYaw.lock();
    KnobDoublePtr pitchKnob = _thumbnailPitch.lock();
    KnobDoublePtr paddingKnob = _thumbnailPadding.lock();
    KnobIntPtr resolutionKnob = _thumbnailResolution.lock();
    KnobStringPtr cameraKnob = _thumbnailCamera.lock();
    KnobBoolPtr lightsKnob = _thumbnailDefaultLights.lock();
    AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!frameKnob || !yawKnob || !pitchKnob || !paddingKnob || !resolutionKnob || !cameraKnob || !lightsKnob || !project) {
        *warnings += tr("the node is being destroyed.");

        return false;
    }

    ComponentThumbnail::SceneSettings settings;
    settings.topPath = topPath;
    settings.frame = frameKnob->getValue();
    settings.framesPerSecond = project->getProjectFrameRate();
    settings.yawDeg = yawKnob->getValue();
    settings.pitchDeg = pitchKnob->getValue();
    settings.padding = paddingKnob->getValue();
    settings.width = resolutionKnob->getValue(0);
    settings.height = resolutionKnob->getValue(1);
    settings.camera = cameraKnob->getValue();
    settings.defaultLights = lightsKnob->getValue();
    settings.aborted = [this, job = tThumbnailJob]() {
        return aborted() || (job && job->isAborted());
    };

    if (const EffectInstancePtr input = getInput(kUSDComponentOutputInputThumbnailScene)) {
        std::string error;
        const RenderRoIRetCode code = input->evaluateScene(EvaluateSceneArgs(settings.frame, ViewIdx(0), SceneEvaluationContext(), tThumbnailJob), &settings.extraScene, &error);
        if (thumbnailAborted() || (code == eRenderRoIRetCodeAborted)) {
            return false;
        }
        if (code != eRenderRoIRetCodeOk) {
            *warnings += tr("the Thumbnail Scene input could not be evaluated%1").arg(error.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(error));

            return false;
        }
    }

    return ComponentThumbnail::buildScene(settings, scene, warnings);
}

StatusEnum
USDComponentOutput::renderScene(const SceneRenderActionArgs& args,
                                ScenePayload* outputScene,
                                std::string* errorMessage)
{
    KnobStringPtr rootKnob = _rootPrim.lock();
    KnobBoolPtr classKnob = _classInherits.lock();
    KnobBoolPtr instanceableKnob = _instanceable.lock();
    KnobBoolPtr setDefaultsKnob = _setDefaultVariants.lock();
    KnobChoicePtr geometryKnob = _defaultGeometryVariant.lock();
    KnobChoicePtr materialKnob = _defaultMaterialVariant.lock();
    KnobStringPtr assetNameKnob = _assetName.lock();
    KnobStringPtr assetVersionKnob = _assetVersion.lock();

    if (!rootKnob || !classKnob || !instanceableKnob || !setDefaultsKnob || !geometryKnob || !materialKnob || !assetNameKnob || !assetVersionKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }

    ComponentOptions options;
    options.name = rootKnob->getValue();
    options.assetName = assetNameKnob->getValue();
    options.assetVersion = assetVersionKnob->getValue();
    options.classInherits = classKnob->getValue();
    options.instanceable = instanceableKnob->getValue();
    if (KnobOutputFilePtr location = _location.lock()) {
        const QString fileName = QFileInfo(QString::fromStdString(location->getValue())).fileName();
        if (!fileName.isEmpty()) {
            options.assetIdentifier = (QString::fromUtf8("./") + fileName).toStdString();
        }
    }
    const bool setDefaults = setDefaultsKnob->getValue();
    const std::string geometryChoice = geometryKnob->getActiveEntry().id;
    const std::string materialChoice = materialKnob->getActiveEntry().id;

    const ScenePayload input = args.getInputScene(kUSDComponentOutputInputScene);
    const U64 partsKey = hashParts(input);
    AssemblyPtr assembly;
    {
        std::lock_guard<std::mutex> lock(_memo->mutex);
        const std::map<U64, AssemblyPtr>::const_iterator found = _memo->assemblies.find(partsKey);
        if (found != _memo->assemblies.end()) {
            assembly = found->second;
        }
    }
    if (!assembly) {
        assembly = buildAssembly(input);
        std::lock_guard<std::mutex> lock(_memo->mutex);
        if (_memo->assemblies.size() >= kMemoCapacity) {
            _memo->assemblies.clear();
        }
        _memo->assemblies[partsKey] = assembly;
    }

    if (setDefaults) {
        for (const VariantSetNames& variantSet : assembly->sets) {
            if (variantSet.names.empty()) {
                continue;
            }
            std::string selected = variantSet.names.front();
            if ((variantSet.set == assembly->geometrySet) && !geometryChoice.empty()) {
                selected = geometryChoice;
            } else if ((variantSet.set == assembly->materialSet) && !materialChoice.empty()) {
                selected = materialChoice;
            }
            options.defaultVariants.push_back(std::make_pair(variantSet.set, selected));
        }
    }

    ContentHasher optionsHasher;
    optionsHasher.appendU64(partsKey);
    optionsHasher.appendString(options.name);
    optionsHasher.appendString(options.assetName);
    optionsHasher.appendString(options.assetVersion);
    optionsHasher.appendString(options.assetIdentifier);
    optionsHasher.appendBool(options.classInherits);
    optionsHasher.appendBool(options.instanceable);
    optionsHasher.appendU64(options.defaultVariants.size());
    for (const std::pair<std::string, std::string>& selection : options.defaultVariants) {
        optionsHasher.appendString(selection.first);
        optionsHasher.appendString(selection.second);
    }
    const U64 optionsKey = optionsHasher.finalize();

    std::vector<ComponentFinding> findings;
    bool validated = false;
    {
        std::lock_guard<std::mutex> lock(_memo->mutex);
        const std::map<U64, std::vector<ComponentFinding>>::const_iterator found = _memo->findings.find(optionsKey);
        if (found != _memo->findings.end()) {
            findings = found->second;
            validated = true;
        }
    }
    if (!validated) {
        findings = SceneComponent::validateComponent(assembly->entries, assembly->parts, options);
        std::lock_guard<std::mutex> lock(_memo->mutex);
        if (_memo->findings.size() >= 2 * kMemoCapacity) {
            _memo->findings.clear();
        }
        _memo->findings[optionsKey] = findings;
    }
    QStringList errors;
    QStringList warnings;
    for (const ComponentFinding& finding : findings) {
        (finding.error ? errors : warnings) += finding.message;
    }
    if (!errors.isEmpty()) {
        *errorMessage = errors.join(QLatin1Char('\n')).toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    options.aborted = [this]() {
        return aborted();
    };
    SceneLayerMemo::AuthorFunc author = [assembly, options](const SceneLayerEdit& edit, std::string* error) {
        ComponentOptions framed = options;
        framed.firstFrame = edit.firstFrame;
        framed.lastFrame = edit.lastFrame;
        const ComponentLayers layers = SceneComponent::assembleComponent(assembly->parts, framed, error);
        if (!layers.top) {
            return false;
        }
        edit.layer->TransferContent(layers.top);
        SceneNodeAuthoring::authorLayerMetadata(edit);
        // The component keeps the time codes of its parts, whose samples it holds unconverted.
        edit.layer->SetTimeCodesPerSecond(layers.top->GetTimeCodesPerSecond());
        if (!edit.dependencies) {
            *error = tr("USD could not keep the component's layers.").toStdString();

            return false;
        }
        std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
        for (const PXR_NS::SdfLayerRefPtr& layer : { layers.payload, layers.geo, layers.mtl, layers.extra }) {
            if (layer) {
                dependencies->layers.push_back(layer);
            }
        }
        dependencies->stacks.push_back(assembly->source);
        *edit.dependencies = dependencies;

        return true;
    };

    // A stack of its own: the component's top layer, which reads the input through the parts and
    // the extents hint through the frame range.
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = optionsKey;
    reads.frameRange = true;
    if (!emitSceneLayer(ScenePayload(), reads, author, outputScene, errorMessage)) {
        if (aborted()) {
            return eStatusFailed;
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDComponentOutput::renderScene

NATRON_NAMESPACE_EXIT
