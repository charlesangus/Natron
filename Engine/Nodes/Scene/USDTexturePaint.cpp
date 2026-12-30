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

#include "USDTexturePaint.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/PaintMeshSource.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/TexturePaintBasePrivate.h"
#include "Engine/Nodes/Scene/USDTexturePaintBaker.h"
#include "Engine/Nodes/Scene/USDTexturePaintCache.h"
#include "Engine/Nodes/Scene/USDTexturePaintThroughView.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/Project.h"
#include "Engine/SceneDisplaySource.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

using TexturePaintShared::expandFrame;
using TexturePaintShared::fileStamp;
using TexturePaintShared::holdForBake;
using TexturePaintShared::makeControl;
using TexturePaintShared::nextBakeRecord;
using TexturePaintShared::parseBakeRecord;

USDTexturePaint::USDTexturePaint(NodePtr node)
    : TexturePaintBase(node)
{
}

USDTexturePaint::~USDTexturePaint()
{
    closePaintPrepare();
}

const NodeSpec*
USDTexturePaint::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
USDTexturePaint::sessionViewPluginId() const
{
    return PLUGINID_NATRON_USDTEXTUREPAINTVIEW;
}

std::string
USDTexturePaint::throughViewPluginId() const
{
    return PLUGINID_NATRON_USDTEXTUREPAINTTHROUGHVIEW;
}

void
USDTexturePaint::initializeSourceKnobs(const KnobPagePtr& page)
{
    _primPattern.create(this, page, kUSDTexturePaintParamPrimPattern, tr("Prim Pattern"),
                        tr("The meshes to paint on; other prims the pattern matches are ignored. All of them share one "
                           "UDIM texture set, so their UV layouts should not overlap."));
    {
        KnobStringPtr knob = _primPattern.getKnob();
        if (knob) {
            knob->setDefaultValue("//*");
        }
    }

    KnobStringPtr uvPrimvar = createKnob<KnobString>(tr("UV Primvar"));
    uvPrimvar->setName(kUSDTexturePaintParamUVPrimvar);
    uvPrimvar->setHintToolTip(tr("The texture coordinate primvar of the meshes, which lays out the UDIM tiles: tile 1001 "
                                 "covers 0 to 1 in u and v, the next tile in u is 1002, and each row of ten up in v adds "
                                 "10.")
                                  .toStdString());
    uvPrimvar->setDefaultValue("st");
    uvPrimvar->setAnimationEnabled(false);
    page->addKnob(uvPrimvar);
    _uvPrimvar = uvPrimvar;
}

void
USDTexturePaint::initializeBaseKnobs(const KnobPagePtr& page)
{
    KnobOutputFilePtr bakeInputsPath = createKnob<KnobOutputFile>(tr("Bake Inputs Path"));
    bakeInputsPath->setName(kUSDTexturePaintParamBakeInputsPath);
    bakeInputsPath->setHintToolTip(tr("The files the look of the input scene is baked into, one per UDIM tile: the "
                                      "<UDIM> token stands for the tile number, and #### for the frame number when "
                                      "Texture Mode is Animated, which bakes every frame of the project range. They are "
                                      "the base the strokes are painted over.")
                                       .toStdString());
    bakeInputsPath->setAnimationEnabled(false);
    page->addKnob(bakeInputsPath);
    _bakeInputsPath = bakeInputsPath;

    KnobButtonPtr bakeInputs = createKnob<KnobButton>(tr("Bake Inputs"));
    bakeInputs->setName(kUSDTexturePaintParamBakeInputs);
    bakeInputs->setHintToolTip(tr("Bakes the look of the materials bound to the matched meshes, at the current frame, "
                                  "into the Bake Inputs Path files: one per UDIM tile the meshes cover and material "
                                  "input, diffuseColor always and each other UsdPreviewSurface input a material sets, "
                                  "named with the input after the path's name. The strokes are then painted over "
                                  "these files rather than over the constant colour; a file of another size than "
                                  "Tile Resolution is resampled, and a file deleted since is an error.")
                                   .toStdString());
    page->addKnob(bakeInputs);
    _bakeInputs = bakeInputs;

    KnobStringPtr bakedInputs = createKnob<KnobString>(tr("Baked Inputs"));
    bakedInputs->setName(kUSDTexturePaintParamBakedInputs);
    bakedInputs->setHintToolTip(tr("What the last Bake Inputs wrote: its count, purposes and UDIM tiles.").toStdString());
    bakedInputs->setAnimationEnabled(false);
    bakedInputs->setSecretByDefault(true);
    page->addKnob(bakedInputs);
    _bakedInputs = bakedInputs;
}

void
USDTexturePaint::initializeBasePaths(const std::string& name)
{
    KnobOutputFilePtr inputs = _bakeInputsPath.lock();

    if (inputs) {
        inputs->setValue("[Project]/textures/" + name + "_inputs.<UDIM>.exr");
    }
}

bool
USDTexturePaint::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread)
{
    KnobButtonPtr bake = _bakeInputs.lock();

    if (bake && (k == bake.get())) {
        (void)enqueueBakeInputs(time, ViewIdx(0));

        return true;
    }

    return TexturePaintBase::knobChanged(k, reason, view, time, originatedFromMainThread);
}

bool
USDTexturePaint::getSceneDisplaySource(double time,
                                       ViewIdx view,
                                       SceneDisplaySource* source) const
{
    source->sceneInput = meshInput();
    source->camera = nullptr;
    OutputBinding binding;
    binding.primPattern = getPrimPatternExpression();
    binding.uvPrimvar = getUvPrimvar();
    static const char* const kBound[] = { kUSDTexturePaintPurposeDiffuseColor, "roughness", "metallic", "normal", "emissiveColor" };
    for (const std::pair<std::string, std::string>& purpose : getPlanePurposes(time, view)) {
        if (std::find(std::begin(kBound), std::end(kBound), purpose.second) != std::end(kBound)) {
            binding.textures.push_back(OutputBinding::Texture { purpose.first, purpose.second });
        }
    }
    source->bindOutput = binding;

    return true;
}

std::string
USDTexturePaint::getPrimPatternExpression() const
{
    return _primPattern.getExpression();
}

std::vector<KnobIPtr>
USDTexturePaint::getSourceKnobs() const
{
    return { _primPattern.getKnob(), _uvPrimvar.lock() };
}

std::string
USDTexturePaint::getUvPrimvar() const
{
    const KnobStringPtr uvPrimvar = _uvPrimvar.lock();

    return uvPrimvar ? uvPrimvar->getValue() : std::string();
}

// Leaves scene->stage null when there is no input or its scene is empty.
bool
USDTexturePaint::openInputScene(const EffectInstancePtr& input,
                                double time,
                                ViewIdx view,
                                double fps,
                                TexturePaintInputScene* scene,
                                std::string* error) const
{
    if (!input) {
        return true;
    }
    if (input->evaluateScene(EffectInstance::EvaluateSceneArgs(time, view), &scene->scene, error) != EffectInstance::eRenderRoIRetCodeOk) {
        if (error->empty()) {
            *error = QObject::tr("The input scene could not be evaluated.").toStdString();
        }

        return false;
    }
    if (scene->scene.isEmpty()) {
        return true;
    }
    scene->lease = SceneQueryPool::instance().borrow(scene->scene, SceneLoadSet::everything(), error);
    scene->stage = scene->lease.getStage();
    if (!scene->stage) {
        if (error->empty()) {
            *error = QObject::tr("USD could not compose the input scene.").toStdString();
        }

        return false;
    }
    scene->time = PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(scene->scene, time, fps));

    return true;
}

bool
USDTexturePaint::openMeshSource(const EffectInstancePtr& input,
                                double time,
                                ViewIdx view,
                                double fps,
                                const std::string& pattern,
                                const std::string& stName,
                                std::shared_ptr<const PaintMeshSource>* source,
                                std::string* error) const
{
    return PaintMeshSource::open(input, time, view, pattern, PXR_NS::TfToken(stName), fps, source, error);
}

std::vector<KnobStringPtr>
USDTexturePaint::getBaseRecordKnobs() const
{
    return { _bakedInputs.lock() };
}

std::vector<KnobOutputFilePtr>
USDTexturePaint::getBasePathKnobs() const
{
    return { _bakeInputsPath.lock() };
}

std::vector<std::string>
USDTexturePaint::getBaseFiles() const
{
    return getBakedInputFiles();
}

bool
USDTexturePaint::getBakeInputsPattern(std::string* pattern,
                                      std::string* error) const
{
    KnobOutputFilePtr knob = _bakeInputsPath.lock();

    *pattern = knob ? knob->getValue() : std::string();
    AppInstancePtr app = getApp();
    if (app && app->getProject()) {
        app->getProject()->canonicalizePath(*pattern);
    }
    if (pattern->empty() || !std::filesystem::path(*pattern).is_absolute()) {
        *error = tr("Bake Inputs Path \"%1\" is not an absolute path once expanded: save the project first, or give an "
                    "absolute path.")
                     .arg(QString::fromStdString(*pattern))
                     .toStdString();

        return false;
    }

    if ((getTextureMode() == eTextureModeAnimated) && !hasFrameToken(*pattern)) {
        *error = tr("%1 \"%2\" holds no frame number: Animated texture mode writes a file per frame, so put #### in it, as in tex.<UDIM>.####.exr.")
                     .arg(QString::fromUtf8("Bake Inputs Path"))
                     .arg(QString::fromStdString(*pattern))
                     .toStdString();

        return false;
    }

    return true;
}

void
USDTexturePaint::getBakedInputs(std::vector<std::string>* purposes,
                                std::vector<int>* tiles,
                                std::pair<int, int>* frames) const
{
    KnobStringPtr knob = _bakedInputs.lock();

    parseBakeRecord(knob ? knob->getValue() : std::string(), purposes, tiles, frames);
}

std::string
USDTexturePaint::getBakedInputPath(const std::string& purpose,
                                   int tile,
                                   double time) const
{
    std::vector<std::string> purposes;
    std::vector<int> tiles;
    std::pair<int, int> frames;

    getBakedInputs(&purposes, &tiles, &frames);
    if ((std::find(purposes.begin(), purposes.end(), purpose) == purposes.end()) || (std::find(tiles.begin(), tiles.end(), tile) == tiles.end())) {
        return std::string();
    }
    std::string pattern;
    std::string error;
    std::string path;
    if (!getBakeInputsPattern(&pattern, &error) || !bakedFilePath(pattern, purpose, tile, recordFrame(time, frames.first, frames.second), &path, &error)) {
        return std::string();
    }

    return path;
}

namespace {
const char kLookBasePrefix[] = "lookbase_";

// The key and tile of a look base file name; false for any other file.
bool
parseLookBaseFileName(const std::string& name,
                      U64* key,
                      int* tile)
{
    const std::size_t prefix = sizeof(kLookBasePrefix) - 1;
    const std::string suffix(".exr");
    if ((name.size() < prefix + 16 + 2 + suffix.size()) || (name.compare(0, prefix, kLookBasePrefix) != 0) || (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) || (name[prefix + 16] != '.')) {
        return false;
    }
    const std::string hex = name.substr(prefix, 16);
    const std::string digits = name.substr(prefix + 17, name.size() - suffix.size() - prefix - 17);
    if (digits.empty() || (digits.size() > 9) || !std::all_of(hex.begin(), hex.end(), [](char c) { return std::isxdigit((unsigned char)c) != 0; }) || !std::all_of(digits.begin(), digits.end(), [](char c) { return std::isdigit((unsigned char)c) != 0; })) {
        return false;
    }
    *key = (U64)std::stoull(hex, nullptr, 16);
    *tile = std::stoi(digits);

    return true;
}

// Whether a mesh's UsdPreviewSurface takes its diffuseColor from a texture, which the constant base cannot show.
bool
hasTexturedDiffuse(const PXR_NS::UsdStageRefPtr& stage,
                   const std::vector<PXR_NS::SdfPath>& meshes)
{
    for (const PXR_NS::SdfPath& path : meshes) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim) {
            continue;
        }
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(PXR_NS::UsdShadeTokens->preview);
        if (!material) {
            continue;
        }
        const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource();
        PXR_NS::TfToken shaderId;
        if (!surface || !surface.GetShaderId(&shaderId) || (shaderId != PXR_NS::TfToken("UsdPreviewSurface"))) {
            continue;
        }
        const PXR_NS::UsdShadeInput diffuse = surface.GetInput(PXR_NS::TfToken("diffuseColor"));
        if (diffuse && diffuse.HasConnectedSource()) {
            return true;
        }
    }

    return false;
}
} // anonymous namespace

U64
USDTexturePaint::getLookBaseKey(double textureTime) const
{
    ContentHasher hasher;
    const NodePtr node = getNode();
    const NodePtr input = node ? node->getInput(meshInput()) : NodePtr();

    hasher.appendU64(input ? input->getHashValue() : 0);
    hasher.appendString(getPrimPatternExpression());
    hasher.appendString(getUvPrimvar());
    hasher.appendI64(getTileResolution());
    hasher.appendDouble(textureTime);

    return hasher.finalize();
}

std::string
USDTexturePaint::lookBaseFileName(const std::string& directory,
                                  U64 key,
                                  const std::string& tile)
{
    char name[64];
    std::snprintf(name, sizeof(name), "%s%016" PRIx64 ".", kLookBasePrefix, (std::uint64_t)key);

    return (std::filesystem::path(directory) / (std::string(name) + tile + ".exr")).string();
}

std::string
USDTexturePaint::getLookBasePath(int tile,
                                 double textureTime) const
{
    std::string directory;
    std::string ignored;
    if (!getTileDirectory(&directory, &ignored)) {
        return std::string();
    }
    const std::string path = lookBaseFileName(directory, getLookBaseKey(textureTime), std::to_string(tile));
    std::error_code ec;

    return std::filesystem::is_regular_file(path, ec) ? path : std::string();
}

std::string
USDTexturePaint::getBasePath(const std::string& purpose,
                             int tile,
                             double time) const
{
    const std::string baked = getBakedInputPath(purpose, tile, time);
    if (!baked.empty() || (purpose != kUSDTexturePaintPurposeDiffuseColor)) {
        return baked;
    }

    return getLookBasePath(tile, getTextureTime(time));
}

std::string
USDTexturePaint::getFrameBasePath(const std::string& purpose,
                                  int tile,
                                  double frame) const
{
    const std::string baked = getBakedInputPath(purpose, tile, frame);
    if (!baked.empty() || (purpose != kUSDTexturePaintPurposeDiffuseColor)) {
        return baked;
    }

    return getLookBasePath(tile, frame);
}

bool
USDTexturePaint::prepareBase(int tile,
                             double time,
                             ViewIdx view,
                             const std::function<bool()>& cancelled,
                             std::string* warning,
                             std::string* error)
{
    if (!getBakedInputPath(kUSDTexturePaintPurposeDiffuseColor, tile, time).empty()) {
        return true;
    }

    return prepareLookBase(tile, getTextureTime(time), view, cancelled, warning, error);
}

bool
USDTexturePaint::prepareFrameBase(int tile,
                                  double frame,
                                  ViewIdx view,
                                  const std::function<bool()>& cancelled,
                                  std::string* warning,
                                  std::string* error)
{
    if (!getBakedInputPath(kUSDTexturePaintPurposeDiffuseColor, tile, frame).empty()) {
        return true;
    }

    return prepareLookBase(tile, frame, view, cancelled, warning, error);
}

bool
USDTexturePaint::prepareLookBase(int tile,
                                 double textureTime,
                                 ViewIdx view,
                                 const std::function<bool()>& cancelled,
                                 std::string* warning,
                                 std::string* error)
{
    const std::function<bool()> isCancelled = [&cancelled]() {
        return cancelled && cancelled();
    };
    std::string directory;
    if (!getTileDirectory(&directory, error)) {
        return false;
    }
    const U64 key = getLookBaseKey(textureTime);

    std::unique_lock<std::mutex> lock(_lookBaseMutex, std::defer_lock);
    while (!lock.try_lock()) {
        if (isCancelled()) {
            error->clear();

            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (_lookBaseWithoutFile.count(std::make_pair(key, 0)) || _lookBaseWithoutFile.count(std::make_pair(key, tile))) {
        return true;
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(lookBaseFileName(directory, key, std::to_string(tile)), ec)) {
        return true;
    }
    // Bounded: each entry is a key nothing will ask for once the inputs change.
    if (_lookBaseWithoutFile.size() >= 4096) {
        _lookBaseWithoutFile.clear();
    }

    const EffectInstancePtr input = getInput(meshInput());
    if (!input) {
        return true;
    }
    AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    TexturePaintInputScene scene;
    if (!openInputScene(input, textureTime, view, fps, &scene, error)) {
        return false;
    }
    MaterialBake::TilesArgs args;
    if (scene.stage) {
        const std::string primvar = getUvPrimvar();
        args.stage = scene.stage;
        args.time = scene.time;
        args.stName = PXR_NS::TfToken(primvar.empty() ? std::string("st") : primvar);
        if (!USDTexturePaintCache::matchedMeshes(args.stage, getPrimPatternExpression(), args.stName, &args.meshes, error)) {
            return false;
        }
    }
    if (args.meshes.empty() || !hasTexturedDiffuse(args.stage, args.meshes)) {
        _lookBaseWithoutFile.insert(std::make_pair(key, 0));

        return true;
    }
    args.size = getTileResolution();
    args.pathPattern = lookBaseFileName(directory, key, "<UDIM>");
    args.purposes.insert(kMaterialBakePurposeDiffuseColor);
    args.cancelled = cancelled;

    std::vector<std::string> warnings;
    bool lookBaked = false;
    const auto bakeLookBase = [&]() {
        LiveTextureStore::instance().prepare(SceneOps::getLiveTextures(scene.scene), textureTime, cancelled);
        if (isCancelled()) {
            error->clear();

            return;
        }
        std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
        std::vector<MaterialBake::BakedFile> files;
        lookBaked = MaterialBake::bakeTiles(*backend, args, &files, &warnings, error);
    };
    // Live textures never render on the main thread, which would bake their stand-in colour.
    QCoreApplication* application = QCoreApplication::instance();
    if (application && (QThread::currentThread() == application->thread())) {
        std::thread worker(bakeLookBase);
        worker.join();
    } else {
        bakeLookBase();
    }
    if (!lookBaked && error->empty()) {
        return false;
    }
    if (!lookBaked) {
        *warning = tr("The look of the meshes could not be baked, so the texture starts from their constant colour: %1")
                       .arg(QString::fromStdString(*error))
                       .toStdString();
        error->clear();
        _lookBaseWithoutFile.insert(std::make_pair(key, 0));

        return true;
    }
    for (const std::string& line : warnings) {
        *warning += (warning->empty() ? std::string() : std::string("\n")) + line;
    }
    if (!std::filesystem::is_regular_file(lookBaseFileName(directory, key, std::to_string(tile)), ec)) {
        _lookBaseWithoutFile.insert(std::make_pair(key, tile));
    }
    // A Static texture has one look base; an Animated one keeps one per frame. The look bases of
    // other frames a Static texture clones from are not its look base, so they remove nothing.
    if ((getTextureMode() != eTextureModeAnimated) && (textureTime == getTextureTime(textureTime))) {
        std::vector<std::filesystem::path> stale;
        for (std::filesystem::directory_iterator it(directory, ec), end; !ec && (it != end); it.increment(ec)) {
            U64 fileKey = 0;
            int fileTile = 0;
            if (parseLookBaseFileName(it->path().filename().string(), &fileKey, &fileTile) && (fileKey != key)) {
                stale.push_back(it->path());
            }
        }
        for (const std::filesystem::path& file : stale) {
            std::error_code removeError;
            std::filesystem::remove(file, removeError);
        }
    }

    return true;
} // USDTexturePaint::prepareLookBase

std::string
USDTexturePaint::getViewBaseFiles(double time) const
{
    std::set<int> tiles;
    std::vector<std::string> purposes;
    std::vector<int> recorded;

    getBakedInputs(&purposes, &recorded);
    tiles.insert(recorded.begin(), recorded.end());
    recorded = getBakedOutputTiles();
    tiles.insert(recorded.begin(), recorded.end());
    std::string directory;
    std::string ignored;
    if (getTileDirectory(&directory, &ignored)) {
        const U64 key = getLookBaseKey(getTextureTime(time));
        std::error_code ec;
        for (std::filesystem::directory_iterator it(directory, ec), end; !ec && (it != end); it.increment(ec)) {
            U64 fileKey = 0;
            int fileTile = 0;
            if (parseLookBaseFileName(it->path().filename().string(), &fileKey, &fileTile) && (fileKey == key)) {
                tiles.insert(fileTile);
            }
        }
    }

    std::string lines;
    for (int tile : tiles) {
        const std::string path = getViewBasePath(kUSDTexturePaintPurposeDiffuseColor, tile, time);
        if (!path.empty()) {
            lines += std::to_string(tile) + "\t" + std::to_string(fileStamp(path)) + "\t" + path + "\n";
        }
    }

    return lines;
}

std::vector<std::string>
USDTexturePaint::getBakedInputFiles() const
{
    std::vector<std::string> purposes;
    std::vector<int> tiles;
    std::pair<int, int> frames;
    std::vector<std::string> files;

    getBakedInputs(&purposes, &tiles, &frames);
    for (int frame = frames.first; frame <= frames.second; ++frame) {
        for (int tile : tiles) {
            for (const std::string& purpose : purposes) {
                const std::string path = getBakedInputPath(purpose, tile, frame);
                if (!path.empty()) {
                    files.push_back(path);
                }
            }
        }
    }

    return files;
}

struct USDTexturePaint::BakeInputsRun {
    double time = 0.;
    ViewIdx view;
    int firstFrame = 1;
    int lastFrame = 1;
    std::vector<std::string> viewNames;
    std::string pattern;
    std::string primvar;
    std::string expression;
    int size = 0;
    double fps = 24.;
    EffectInstancePtr input;
    std::vector<MaterialBake::BakedFile> baked;
    std::vector<std::string> warnings;
};

bool
USDTexturePaint::prepareBakeInputs(double time,
                                   ViewIdx view,
                                   BakeInputsRun* run,
                                   std::string* error)
{
    if (!getBakeInputsPattern(&run->pattern, error)) {
        return false;
    }
    run->time = getTextureTime(time);
    run->view = view;
    getBakeFrames(&run->firstFrame, &run->lastFrame);
    run->primvar = getUvPrimvar();
    run->expression = getPrimPatternExpression();
    run->size = getTileResolution();
    AppInstancePtr app = getApp();
    run->fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    if (app && app->getProject()) {
        run->viewNames = app->getProject()->getProjectViewNames();
    }
    run->input = getInput(meshInput());

    return true;
}

bool
USDTexturePaint::runBakeInputs(BakeInputsRun& run,
                               const BakeControl& control,
                               std::string* error)
{
    const bool animated = getTextureMode() == eTextureModeAnimated;

    for (int frame = run.firstFrame; frame <= run.lastFrame; ++frame) {
        if (control.cancelled && control.cancelled()) {
            return false;
        }
        const double time = animated ? (double)frame : run.time;
        TexturePaintInputScene scene;
        if (!openInputScene(run.input, time, run.view, run.fps, &scene, error)) {
            return false;
        }
        if (!scene.stage) {
            *error = tr("There is no input scene to bake the look of.").toStdString();

            return false;
        }
        MaterialBake::TilesArgs args;
        args.stage = scene.stage;
        args.time = scene.time;
        args.stName = PXR_NS::TfToken(run.primvar.empty() ? std::string("st") : run.primvar);
        args.size = run.size;
        args.pathPattern = expandFrame(run.pattern, run.viewNames, frame);
        args.cancelled = control.cancelled;
        if (!USDTexturePaintCache::matchedMeshes(args.stage, run.expression, args.stName, &args.meshes, error)) {
            return false;
        }
        if (args.meshes.empty()) {
            *error = tr("Prim Pattern matches no mesh with the primvar %1 to bake the look of.").arg(QString::fromStdString(args.stName.GetString())).toStdString();

            return false;
        }
        LiveTextureStore::instance().prepare(SceneOps::getLiveTextures(scene.scene), time);
        std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
        std::vector<MaterialBake::BakedFile> baked;
        std::vector<std::string> warnings;
        if (!MaterialBake::bakeTiles(*backend, args, &baked, &warnings, error)) {
            return false;
        }
        run.baked.insert(run.baked.end(), baked.begin(), baked.end());
        for (const std::string& warning : warnings) {
            if (std::find(run.warnings.begin(), run.warnings.end(), warning) == run.warnings.end()) {
                run.warnings.push_back(warning);
            }
        }
    }

    return true;
}

void
USDTexturePaint::applyBakeInputs(BakeInputsRun& run,
                                 std::vector<std::string>* files,
                                 std::string* warning)
{
    QStringList purposes;
    QStringList tiles;
    for (const MaterialBake::BakedFile& file : run.baked) {
        files->push_back(file.path);
        const QString purpose = QString::fromStdString(file.purpose);
        if (!purposes.contains(purpose)) {
            purposes.push_back(purpose);
        }
        const QString tile = QString::number(file.udimTile);
        if (!tiles.contains(tile)) {
            tiles.push_back(tile);
        }
    }
    KnobStringPtr record = _bakedInputs.lock();
    if (record) {
        record->setValue(nextBakeRecord(record->getValue(), purposes, tiles, run.firstFrame, run.lastFrame));
    }
    syncSessionViews();
    for (const std::string& line : run.warnings) {
        *warning += (warning->empty() ? std::string() : std::string("\n")) + line;
    }
}

bool
USDTexturePaint::bakeInputs(double time,
                            ViewIdx view,
                            std::vector<std::string>* files,
                            std::string* warning,
                            std::string* error)
{
    files->clear();
    warning->clear();
    error->clear();
    BakeInputsRun run;
    if (!prepareBakeInputs(time, view, &run, error)) {
        return false;
    }
    bool ok = false;
    // Live textures render on threads of their own and never on the main thread, which waits here.
    std::thread worker([&]() {
        ok = runBakeInputs(run, BakeControl(), error);
    });
    worker.join();
    if (!ok) {
        if (error->empty()) {
            *error = tr("The inputs could not be baked.").toStdString();
        }

        return false;
    }
    applyBakeInputs(run, files, warning);

    return true;
} // USDTexturePaint::bakeInputs

bool
USDTexturePaint::enqueueBakeInputs(double time,
                                   ViewIdx view)
{
    std::shared_ptr<BakeInputsRun> run = std::make_shared<BakeInputsRun>();
    std::string error;

    if (!prepareBakeInputs(time, view, run.get(), &error)) {
        setPersistentMessage(eMessageTypeError, error);

        return false;
    }
    std::shared_ptr<std::string> failure = std::make_shared<std::string>();
    USDTexturePaintBaker::Bake bake;
    bake.label = tr("Baking inputs");
    const std::weak_ptr<USDTexturePaint> weak = std::static_pointer_cast<USDTexturePaint>(weakSelf().lock());
    bake.work = [weak, run, failure](USDTexturePaintBaker::Context& context) -> bool {
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (!holdForBake(self, context)) {
            return false;
        }
        BakeControl control = makeControl<BakeControl>(context);

        return self->runBakeInputs(*run, control, failure.get());
    };
    bake.completion = [weak, run, failure](bool ok) {
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (!self) {
            return;
        }
        if (!ok) {
            self->setPersistentMessage(eMessageTypeError, failure->empty() ? tr("The inputs could not be baked.").toStdString() : *failure);
            self->landBake(false);

            return;
        }
        std::vector<std::string> files;
        std::string warning;
        self->applyBakeInputs(*run, &files, &warning);
        if (warning.empty()) {
            self->clearPersistentMessage(false);
        } else {
            self->setPersistentMessage(eMessageTypeWarning, warning);
        }
        self->landBake(true);
    };

    notePaintBusy();

    return getBaker()->enqueue(bake);
}

NATRON_NAMESPACE_EXIT
