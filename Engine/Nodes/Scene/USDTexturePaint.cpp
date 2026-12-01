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
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QMetaObject>
#include <QString>
#include <QStringList>
#include <QtCore/QThread>
#include <QtCore/QTimer>

#include <SequenceParsing.h>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/MemoryInfo.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/PaintMeshIndex.h"
#include "Engine/Nodes/Scene/PaintThroughProjection.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/TexelPages.h"
#include "Engine/Nodes/Scene/TexelSplat.h"
#include "Engine/Nodes/Scene/USDTexturePaintBaker.h"
#include "Engine/Nodes/Scene/USDTexturePaintCache.h"
#include "Engine/Nodes/Scene/USDTexturePaintInteract.h"
#include "Engine/Nodes/Scene/USDTexturePaintThroughView.h"
#include "Engine/Nodes/Scene/USDTexturePaintUndo.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoContextPrivate.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPaintInteract.h"
#include "Engine/RotoStrokeDabs.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"
#include "Engine/Transform.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kResolutionCount = 4;

static_assert((1024 << (kResolutionCount - 1)) == USDTexturePaintView::kPaintSpaceSize,
              "Every Buffer Resolution must be the paint space at a mipmap level.");

// Whole-name matches only, so that renaming Paint1 leaves Paint10's paths alone; a name may be
// followed by '_', as in the default paths.
std::string
renameInPath(const std::string& value,
             const std::string& from,
             const std::string& to)
{
    if (from.empty() || (from == to)) {
        return value;
    }
    const auto partOfName = [](char c, bool allowUnderscore) {
        return std::isalnum((unsigned char)c) || (allowUnderscore && (c == '_'));
    };
    std::string out;
    std::size_t start = 0;
    for (std::size_t at = value.find(from); at != std::string::npos; at = value.find(from, at + 1)) {
        if (at < start) {
            continue;
        }
        const std::size_t end = at + from.size();
        const bool boundedBefore = (at == 0) || !partOfName(value[at - 1], true);
        const bool boundedAfter = (end == value.size()) || !partOfName(value[end], false);
        if (!boundedBefore || !boundedAfter) {
            continue;
        }
        out += value.substr(start, at - start) + to;
        start = end;
    }

    return out + value.substr(start);
}

/**
 * Puts suffix at the end of the first dot-separated part of path's file name, in place of the
 * suffix a paste of the source gave it, so that a paste of a paste does not pile up suffixes:
 * "_" and the source's name, after any "_"-joined names of groups, the source's qualified name
 * wherever the source was pasted. A group's name is matched whole, since it may hold "_" itself.
 **/
std::string
suffixFileName(const std::string& path,
               const std::string& suffix,
               const std::string& sourceName,
               const std::set<std::string>& groupNames)
{
    const std::size_t slash = path.find_last_of('/');
    const std::size_t nameStart = (slash == std::string::npos) ? 0 : slash + 1;
    const std::size_t dot = path.find('.', nameStart);
    const std::size_t stemEnd = (dot == std::string::npos) ? path.size() : dot;
    const std::string tail = "_" + sourceName;
    std::size_t cut = stemEnd;

    if (!sourceName.empty() && (stemEnd - nameStart > tail.size()) && (path.compare(stemEnd - tail.size(), tail.size(), tail) == 0)) {
        cut = stemEnd - tail.size();
        for (;;) {
            // The longest name that ends the stem, so that "fx_grp" goes whole when "grp" is a group too.
            std::size_t longest = 0;
            for (const std::string& group : groupNames) {
                const std::size_t length = group.size() + 1;
                if (group.empty() || (cut - nameStart <= length) || (length <= longest)) {
                    continue;
                }
                if ((path[cut - length] == '_') && (path.compare(cut - group.size(), group.size(), group) == 0)) {
                    longest = length;
                }
            }
            if (longest == 0) {
                break;
            }
            cut -= longest;
        }
    }

    return path.substr(0, cut) + suffix + path.substr(stemEnd);
}

// The script names of every group in the project, the parts of a node's qualified name.
std::set<std::string>
projectGroupNames(const ProjectPtr& project)
{
    std::set<std::string> names;
    NodesList nodes;

    project->getNodes_recursive(nodes, false);
    for (const NodePtr& node : nodes) {
        if (node && node->isEffectGroup()) {
            names.insert(node->getScriptName_mt_safe());
        }
    }

    return names;
}

std::vector<ChoiceOption>
resolutionOptions()
{
    std::vector<ChoiceOption> options;

    for (int i = 0; i < kResolutionCount; ++i) {
        const int size = 1024 << i;
        const std::string id = std::to_string(1 << i) + "K";
        options.push_back(ChoiceOption(id, id, QObject::tr("%1 pixels.").arg(size).toStdString()));
    }

    return options;
}

std::vector<ChoiceOption>
paintModelOptions()
{
    std::vector<ChoiceOption> options;

    options.push_back(ChoiceOption("buffer", QObject::tr("Buffer").toStdString(),
                                   QObject::tr("Strokes land in a paint buffer seen through the session camera, "
                                               "projected onto the meshes when the session closes.")
                                       .toStdString()));
    options.push_back(ChoiceOption("direct", QObject::tr("Direct").toStdString(),
                                   QObject::tr("Every dab lands straight in the texels of the meshes under it, live, "
                                               "with no projection when the session closes.")
                                       .toStdString()));

    return options;
}

std::vector<ChoiceOption>
footprintOptions()
{
    std::vector<ChoiceOption> options;

    options.push_back(ChoiceOption("surface", QObject::tr("Surface").toStdString(),
                                   QObject::tr("A dab paints the surface within its radius of the point under its "
                                               "centre, measured on the mesh, so it keeps its size on a surface seen "
                                               "at a grazing angle.")
                                       .toStdString()));
    options.push_back(ChoiceOption("view", QObject::tr("View").toStdString(),
                                   QObject::tr("A dab paints exactly what its disc covers on screen, stretching over a "
                                               "surface seen at a grazing angle.")
                                       .toStdString()));

    return options;
}

int
resolutionFromChoice(const KnobChoicePtr& knob,
                     int fallbackIndex)
{
    int index = knob ? knob->getValue() : fallbackIndex;

    if ((index < 0) || (index >= kResolutionCount)) {
        index = fallbackIndex;
    }

    return 1024 << index;
}

// The input scene as a composed stage, held for as long as this is.
struct InputScene {
    ScenePayload scene;
    SceneQueryPool::Lease lease;
    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default();
};

// Leaves out->stage null when there is no input or its scene is empty.
bool
openInputScene(const EffectInstancePtr& input,
               double time,
               ViewIdx view,
               double fps,
               InputScene* out,
               std::string* error)
{
    if (!input) {
        return true;
    }
    if (input->evaluateScene(EffectInstance::EvaluateSceneArgs(time, view), &out->scene, error) != EffectInstance::eRenderRoIRetCodeOk) {
        if (error->empty()) {
            *error = QObject::tr("The input scene could not be evaluated.").toStdString();
        }

        return false;
    }
    if (out->scene.isEmpty()) {
        return true;
    }
    out->lease = SceneQueryPool::instance().borrow(out->scene, SceneLoadSet::everything(), error);
    out->stage = out->lease.getStage();
    if (!out->stage) {
        if (error->empty()) {
            *error = QObject::tr("USD could not compose the input scene.").toStdString();
        }

        return false;
    }
    out->time = PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(out->scene, time, fps));

    return true;
}

const int kDefaultTileResolutionIndex = 2;
const int kDefaultBufferResolutionIndex = 1;

template <typename K>
std::shared_ptr<K>
makeSessionKnob(const RotoLayerPtr& layer,
                const char* scriptName,
                const QString& label,
                int dimension,
                const QString& hint)
{
    std::shared_ptr<K> knob = std::make_shared<K>((KnobHolder*)NULL, label.toStdString(), dimension, true);

    knob->populate();
    knob->setName(scriptName);
    knob->setHintToolTip(hint.toStdString());
    knob->setAnimationEnabled(false);
    layer->addHostKnob(knob);

    return knob;
}

template <typename K>
std::shared_ptr<K>
sessionKnob(const RotoLayerPtr& layer,
            const char* scriptName)
{
    return layer ? std::dynamic_pointer_cast<K>(layer->getHostKnobByName(scriptName)) : std::shared_ptr<K>();
}

const char* const kBakeRecordPaintOnly = "paint";

/**
 * The purposes, UDIM tiles and first and last frames a bake record names, and whether it was
 * baked in Paint Only: "count;purposes;tiles;first,last", followed by ";paint" for Paint Only.
 **/
void
parseBakeRecord(const std::string& record,
                std::vector<std::string>* purposes,
                std::vector<int>* tiles,
                std::pair<int, int>* frames = 0,
                bool* paintOnly = 0)
{
    purposes->clear();
    tiles->clear();
    if (frames) {
        *frames = std::make_pair(1, 1);
    }
    if (paintOnly) {
        *paintOnly = false;
    }
    const QStringList fields = QString::fromStdString(record).split(QLatin1Char(';'));
    if ((fields.size() != 4) && ((fields.size() != 5) || (fields[4] != QLatin1String(kBakeRecordPaintOnly)))) {
        return;
    }
    if (paintOnly) {
        *paintOnly = fields.size() == 5;
    }
    if (frames) {
        const QStringList range = fields[3].split(QLatin1Char(','));
        bool firstOk = false;
        bool lastOk = false;
        const int first = (range.size() == 2) ? range[0].toInt(&firstOk) : 0;
        const int last = (range.size() == 2) ? range[1].toInt(&lastOk) : 0;
        if (firstOk && lastOk) {
            *frames = std::make_pair(first, last);
        }
    }
    for (const QString& purpose : fields[1].split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        purposes->push_back(purpose.toStdString());
    }
    for (const QString& tile : fields[2].split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        bool ok = false;
        const int number = tile.toInt(&ok);
        if (ok) {
            tiles->push_back(number);
        }
    }
}

// The record of one more bake than previous, of purposes and tiles.
std::string
nextBakeRecord(const std::string& previous,
               const QStringList& purposes,
               const QStringList& tiles,
               int firstFrame,
               int lastFrame,
               bool paintOnly = false)
{
    const QStringList fields = QString::fromStdString(previous).split(QLatin1Char(';'));
    const int count = fields.isEmpty() ? 0 : fields.front().toInt();
    QString record = QString::fromUtf8("%1;%2;%3;%4,%5").arg(count + 1).arg(purposes.join(QLatin1Char(','))).arg(tiles.join(QLatin1Char(','))).arg(firstFrame).arg(lastFrame);
    if (paintOnly) {
        record += QLatin1Char(';') + QLatin1String(kBakeRecordPaintOnly);
    }

    return record.toStdString();
}

// Changes whenever the file at path is written, replaced or deleted.
std::int64_t
fileStamp(const std::string& path)
{
    std::error_code ec;
    const std::filesystem::file_time_type modified = std::filesystem::last_write_time(path, ec);

    if (ec) {
        return -1;
    }
    const std::uintmax_t bytes = std::filesystem::file_size(path, ec);

    return (std::int64_t)modified.time_since_epoch().count() ^ (std::int64_t)(ec ? 0 : bytes);
}

// pattern with its frame tokens set to frame; pattern itself when it cannot be parsed.
std::string
expandFrame(const std::string& pattern,
            const std::vector<std::string>& views,
            int frame)
{
    try {
        return SequenceParsing::generateFileNameFromPattern(pattern, views, frame, 0);
    } catch (const std::exception&) {
        return pattern;
    }
}

std::string
planePurpose(const ImageLayerDesc& plane)
{
    return plane.isColorLayer() ? std::string(kUSDTexturePaintPurposeDiffuseColor) : plane.getLayerID();
}
} // anon namespace

USDTexturePaint::USDTexturePaint(NodePtr node)
    : NativeEffectBase(node)
    , _tileEpoch(std::make_shared<std::atomic<std::uint64_t>>(0))
    , _sessionRenders(0)
    , _bakeOwnerId(USDTexturePaintFileQueue::newId())
    , _pendingBakeOutputs(std::make_shared<std::atomic<int>>(0))
    , _cameraMenuRefreshPending(false)
{
    for (int i = 0; i < kPaintThroughInputCount; ++i) {
        const int inputNb = kFirstPaintThroughInput + i;
        _cameraMenuRefresh[i].setRerun([this, inputNb]() { return refreshPaintThroughCameraMenu(inputNb); });
    }
}

USDTexturePaint::~USDTexturePaint()
{
    USDTexturePaintBaker::retire(std::move(_baker));
    USDTexturePaintFileQueue::forgetOwner(_bakeOwnerId);

    std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> claim;
    {
        std::lock_guard<std::mutex> lock(_tileDirectoryMutex);
        claim.swap(_tileClaim);
    }
    if (!claim) {
        return;
    }
    // A saved project's tiles outlive its closing, for the next session to reuse; a deleted
    // node's, or a directory of this process alone, which nothing can name again, do not.
    const AppInstancePtr app = getApp();
    const bool closing = !app || !app->getProject() || app->getProject()->isProjectClosing();
    if (closing && claim->isShared()) {
        return;
    }
    USDTexturePaintCache::removeTileDirectory(std::move(claim));
}

const NodeSpec*
USDTexturePaint::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDTexturePaint::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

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
    uvPrimvar->setName(kUSDTexturePaintParamUvPrimvar);
    uvPrimvar->setHintToolTip(tr("The texture coordinate primvar of the meshes, which lays out the UDIM tiles: tile 1001 "
                                 "covers 0 to 1 in u and v, the next tile in u is 1002, and each row of ten up in v adds "
                                 "10.")
                                  .toStdString());
    uvPrimvar->setDefaultValue("st");
    uvPrimvar->setAnimationEnabled(false);
    page->addKnob(uvPrimvar);
    _uvPrimvar = uvPrimvar;

    KnobChoicePtr tileResolution = createKnob<KnobChoice>(tr("Tile Resolution"));
    tileResolution->setName(kUSDTexturePaintParamTileResolution);
    tileResolution->setHintToolTip(tr("The width and height of each UDIM tile of the texture set.").toStdString());
    tileResolution->populateChoices(resolutionOptions());
    tileResolution->setDefaultValue(kDefaultTileResolutionIndex);
    tileResolution->setAnimationEnabled(false);
    page->addKnob(tileResolution);
    _tileResolution = tileResolution;

    // 2K keeps a 1920x1080 view at or above one buffer pixel per screen pixel, so brush detail is
    // kept, while bounding the buffer's memory and the cost of projecting it into the tiles.
    KnobChoicePtr bufferResolution = createKnob<KnobChoice>(tr("Buffer Resolution"));
    bufferResolution->setName(kUSDTexturePaintParamBufferResolution);
    bufferResolution->setHintToolTip(tr("The longer side of the paint buffer strokes are drawn into before they are "
                                        "projected into the tiles, whatever the size of the Viewer. The shorter side "
                                        "follows the view's aspect. A larger buffer keeps finer strokes when zoomed in "
                                        "on the mesh.")
                                         .toStdString());
    bufferResolution->populateChoices(resolutionOptions());
    bufferResolution->setDefaultValue(kDefaultBufferResolutionIndex);
    bufferResolution->setAnimationEnabled(false);
    page->addKnob(bufferResolution);
    _bufferResolution = bufferResolution;

    KnobChoicePtr textureMode = createKnob<KnobChoice>(tr("Texture Mode"));
    textureMode->setName(kUSDTexturePaintParamTextureMode);
    textureMode->setHintToolTip(tr("Whether the texture is one image for every frame or changes over time.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("static", tr("Static").toStdString(),
                                       tr("One texture set for every frame: strokes painted at any frame land in the "
                                          "same tiles.")
                                           .toStdString()));
        options.push_back(ChoiceOption("animated", tr("Animated").toStdString(),
                                       tr("A texture set per frame: strokes land in the tiles of the frame they are "
                                          "painted at, and the bake paths take a frame number.")
                                           .toStdString()));
        textureMode->populateChoices(options);
    }
    textureMode->setDefaultValue((int)eTextureModeStatic);
    textureMode->setAnimationEnabled(false);
    page->addKnob(textureMode);
    _textureMode = textureMode;

    KnobChoicePtr footprint = createKnob<KnobChoice>(tr("Footprint"));
    footprint->setName(kUSDTexturePaintParamFootprint);
    footprint->setHintToolTip(tr("Where a dab painted straight into the texture lands. A session keeps the "
                                 "footprint it was started under.")
                                  .toStdString());
    footprint->populateChoices(footprintOptions());
    footprint->setDefaultValue((int)eFootprintSurface);
    footprint->setAnimationEnabled(false);
    page->addKnob(footprint);
    _footprint = footprint;

    KnobChoicePtr paintModel = createKnob<KnobChoice>(tr("Paint Model"));
    paintModel->setName(kUSDTexturePaintParamPaintModel);
    paintModel->setHintToolTip(tr("How the strokes of a new session reach the texture. A session keeps the "
                                  "model it was started under; changing it closes the open session.")
                                   .toStdString());
    paintModel->populateChoices(paintModelOptions());
    paintModel->setDefaultValue((int)ePaintModelBuffer);
    paintModel->setAnimationEnabled(false);
    page->addKnob(paintModel);
    _paintModel = paintModel;

    KnobChoicePtr outputMode = createKnob<KnobChoice>(tr("Output Mode"));
    outputMode->setName(kUSDTexturePaintParamOutputMode);
    outputMode->setHintToolTip(tr("What the strokes are laid over. Locked while a Bake Output is in effect: undo the bake to "
                                  "change it.")
                                   .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("overBase", tr("Over Base").toStdString(),
                                       tr("The strokes are painted over the look of the meshes, the Bake Inputs files or "
                                          "their constant colour, and the output is the painted texture.")
                                           .toStdString()));
        options.push_back(ChoiceOption("paintOnly", tr("Paint Only").toStdString(),
                                       tr("The strokes are painted over transparent black, so the output's alpha is their "
                                          "coverage and its colour is premultiplied by it, for layering over a material. "
                                          "Brushes that read the texture under them, such as Blur, Smear, Clone, Dodge and "
                                          "Burn, see nothing there. Bake Output writes the paint alone beside the Bake "
                                          "Output Path files, as in tex.paint.<UDIM>.exr, and the Bake Output Path files as "
                                          "the paint over the Bake Inputs base.")
                                           .toStdString()));
        outputMode->populateChoices(options);
    }
    outputMode->setDefaultValue((int)eOutputModeOverBase);
    outputMode->setAnimationEnabled(false);
    page->addKnob(outputMode);
    _outputMode = outputMode;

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

    KnobOutputFilePtr bakeOutputPath = createKnob<KnobOutputFile>(tr("Bake Output Path"));
    bakeOutputPath->setName(kUSDTexturePaintParamBakeOutputPath);
    bakeOutputPath->setHintToolTip(tr("The files the painted texture is baked into, one per UDIM tile: the <UDIM> "
                                      "token stands for the tile number, and #### for the frame number when Texture Mode is "
                                      "Animated, which writes every frame of the project range. Baking freezes the "
                                      "sessions baked.")
                                       .toStdString());
    bakeOutputPath->setAnimationEnabled(false);
    page->addKnob(bakeOutputPath);
    _bakeOutputPath = bakeOutputPath;

    KnobButtonPtr bakeOutput = createKnob<KnobButton>(tr("Bake Output"));
    bakeOutput->setName(kUSDTexturePaintParamBakeOutput);
    bakeOutput->setHintToolTip(tr("Writes the painted texture, at the current frame, into the Bake Output Path files: one "
                                  "half-float file per UDIM tile the meshes cover and painted plane, the colour plane "
                                  "under the path and any other plane named with its layer after the path's name. The "
                                  "sessions painted so far are frozen: the texture then starts from these files and only "
                                  "the sessions painted since are laid over them, so the frozen ones are never rendered "
                                  "again. Undoing the bake brings its sessions back live from their strokes.")
                                   .toStdString());
    page->addKnob(bakeOutput);
    _bakeOutput = bakeOutput;

    KnobStringPtr bakedOutput = createKnob<KnobString>(tr("Baked Output"));
    bakedOutput->setName(kUSDTexturePaintParamBakedOutput);
    bakedOutput->setHintToolTip(tr("What the last Bake Output wrote: its count, purposes and UDIM tiles.").toStdString());
    bakedOutput->setAnimationEnabled(false);
    bakedOutput->setSecretByDefault(true);
    page->addKnob(bakedOutput);
    _bakedOutput = bakedOutput;

    KnobIntPtr bakeGeneration = createKnob<KnobInt>(tr("Bake Generation"));
    bakeGeneration->setName(kUSDTexturePaintParamBakeGeneration);
    bakeGeneration->setHintToolTip(tr("How many bakes have landed. Each one changes it, so that the output refreshes.").toStdString());
    bakeGeneration->setAnimationEnabled(false);
    bakeGeneration->setSecretByDefault(true);
    bakeGeneration->setIsPersistent(false);
    page->addKnob(bakeGeneration);
    _bakeGeneration = bakeGeneration;

    KnobIntPtr outputTile = createKnob<KnobInt>(tr("Output Tile"));
    outputTile->setName(kUSDTexturePaintParamOutputTile);
    outputTile->setHintToolTip(tr("The UDIM tile the node outputs as its image, when the render names none: a "
                                  "material reading the node per UDIM tile gets each tile the meshes cover.")
                                   .toStdString());
    outputTile->setDefaultValue(1001);
    outputTile->setMinimum(1001);
    outputTile->setDisplayMinimum(1001);
    outputTile->setDisplayMaximum(1100);
    outputTile->setAnimationEnabled(false);
    page->addKnob(outputTile);
    _outputTile = outputTile;

    const RotoPaintInteractPtr paint = RotoPaintInteract::create(this, true);
    _paintInteract = paint;
    paint->createSettingKnobs(this, page);
    const KnobButtonPtr resetCloneOffset = paint->createResetCloneOffsetKnob(page);
    paint->addSettingKnobsToViewerUI(this, resetCloneOffset);
    const KnobPagePtr toolbar = paint->createToolbarKnobs(0);
    paint->createToolKnobs(this, toolbar, true);
    if (const RotoContextPtr context = getNode()->getRotoContext()) {
        const std::weak_ptr<RotoPaintInteract> weakPaint = paint;
        QObject::connect(context.get(), &RotoContext::breakMultiStroke, this, [weakPaint]() {
            if (const RotoPaintInteractPtr p = weakPaint.lock()) {
                p->onBreakMultiStrokeTriggered();
            }
        });
    }
    const KnobButtonPtr brush = paint->brushAction.lock();
    paint->setCurrentTool(brush);
    paint->onRoleChangedInternal(paint->paintBrushToolGroup.lock());
    paint->onToolChangedInternal(brush);

    KnobPagePtr throughPage = createKnob<KnobPage>(tr("Paint Through"));
    KnobDoublePtr previewOpacity = createKnob<KnobDouble>(tr("Preview Opacity"));
    previewOpacity->setName("previewOpacity");
    previewOpacity->setHintToolTip(tr("How opaque the Bg inputs are drawn over the surface while a Reveal or Clone brush "
                                      "that reads one is being placed.")
                                       .toStdString());
    previewOpacity->setDefaultValue(0.5);
    previewOpacity->setMinimum(0.);
    previewOpacity->setMaximum(1.);
    previewOpacity->setDisplayMinimum(0.);
    previewOpacity->setDisplayMaximum(1.);
    throughPage->addKnob(previewOpacity);
    _previewOpacity = previewOpacity;
    for (int i = 0; i < kPaintThroughInputCount; ++i) {
        _paintThrough[i] = PaintThrough::createKnobs(this, throughPage, "Bg" + std::to_string(i + 2));
    }
} // USDTexturePaint::initializeKnobs

RotoPaintInteractPtr
USDTexturePaint::getPaintInteract() const
{
    return _paintInteract;
}

USDTexturePaintInteract*
USDTexturePaint::getViewInteract()
{
    if (!_viewInteract) {
        _viewInteract.reset(new USDTexturePaintInteract(this));
    }

    return _viewInteract.get();
}

void
USDTexturePaint::refreshExtraStateAfterTimeChanged(bool isPlayback,
                                                   double time)
{
    NativeEffectBase::refreshExtraStateAfterTimeChanged(isPlayback, time);
    if (_paintInteract) {
        _paintInteract->refreshAfterTimeChanged(time);
    }
    if (!isPlayback) {
        scheduleDirectCatchUp();
    }
}

void
USDTexturePaint::onCurveLayerCreated(const RotoLayerPtr& layer)
{
    if (!layer) {
        return;
    }
    const SceneRaster::ExplicitCamera defaults;

    KnobDoublePtr cameraToWorld = makeSessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamCameraToWorld, tr("Camera To World"), 16,
                                                              tr("The session camera's transform, row-major with the "
                                                                 "translation in the last row."));
    for (int i = 0; i < 16; ++i) {
        cameraToWorld->setDefaultValue(defaults.cameraToWorld[i], i);
    }

    KnobDoublePtr viewHeight = makeSessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamViewHeight, tr("View Height"), 1,
                                                           tr("The height of the view at unit distance for a "
                                                              "perspective camera, or in world units for an "
                                                              "orthographic one."));
    viewHeight->setDefaultValue(defaults.viewHeight);

    KnobDoublePtr aspect = makeSessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamAspect, tr("Aspect"), 1,
                                                       tr("The view's width over its height."));
    aspect->setDefaultValue(defaults.aspect);

    KnobBoolPtr orthographic = makeSessionKnob<KnobBool>(layer, kUSDTexturePaintSessionParamOrthographic, tr("Orthographic"), 1,
                                                         tr("Whether the session camera is orthographic."));
    orthographic->setDefaultValue(defaults.orthographic);

    KnobDoublePtr nearClip = makeSessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamNearClip, tr("Near Clip"), 1,
                                                         tr("The session camera's near clipping distance."));
    nearClip->setDefaultValue(defaults.nearClip);

    KnobDoublePtr farClip = makeSessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamFarClip, tr("Far Clip"), 1,
                                                        tr("The session camera's far clipping distance."));
    farClip->setDefaultValue(defaults.farClip);

    KnobBoolPtr frozen = makeSessionKnob<KnobBool>(layer, kUSDTexturePaintSessionParamFrozen, tr("Frozen"), 1,
                                                   tr("Whether the session's strokes are baked into the Bake Output "
                                                      "files and so no longer projected."));
    frozen->setDefaultValue(false);

    KnobChoicePtr footprint = makeSessionKnob<KnobChoice>(layer, kUSDTexturePaintSessionParamFootprint, tr("Footprint"), 1,
                                                          tr("Where the session's dabs land in the texture."));
    footprint->populateChoices(footprintOptions());
    footprint->setDefaultValue((int)eFootprintSurface);

    KnobChoicePtr paintModel = makeSessionKnob<KnobChoice>(layer, kUSDTexturePaintSessionParamPaintModel, tr("Paint Model"), 1,
                                                           tr("How the session's strokes reach the texture."));
    paintModel->populateChoices(paintModelOptions());
    paintModel->setDefaultValue((int)ePaintModelBuffer);
} // USDTexturePaint::onCurveLayerCreated

void
USDTexturePaint::onEffectCreated(bool /*mayCreateFileDialog*/,
                                 const CreateNodeArgs& args)
{
    if (!args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization)) {
        // Named after the node, so that two USDTexturePaint nodes never bake over each other's files.
        const std::string name = getNode()->getScriptName_mt_safe();
        KnobOutputFilePtr inputs = _bakeInputsPath.lock();
        KnobOutputFilePtr output = _bakeOutputPath.lock();
        if (inputs) {
            inputs->setValue("[Project]/textures/" + name + "_inputs.<UDIM>.exr");
        }
        if (output) {
            output->setValue("[Project]/textures/" + name + "_output.<UDIM>.exr");
        }
        syncStrokeLifetimes();

        return;
    }

    const Serialization::NodeSerializationPtr serialization = args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization);
    const ProjectPtr project = getApp() ? getApp()->getProject() : ProjectPtr();
    // A paste or duplicate copies the path knobs too; it would bake over its source's files.
    if (serialization && project && !project->isLoadingProject()) {
        const std::string from = serialization->scriptName;
        const std::string to = getNode()->getScriptName_mt_safe();
        std::string qualified = getNode()->getFullyQualifiedName();
        std::replace(qualified.begin(), qualified.end(), '.', '_');
        const std::set<std::string> groupNames = projectGroupNames(project);
        for (const KnobOutputFilePtr& knob : { _bakeInputsPath.lock(), _bakeOutputPath.lock() }) {
            if (!knob) {
                continue;
            }
            const std::string value = knob->getValue();
            // An empty path names none of the source's files.
            if (value.empty()) {
                continue;
            }
            std::string renamed = renameInPath(value, from, to);
            if (renamed == value) {
                renamed = suffixFileName(value, "_" + qualified, from, groupNames);
            }
            if (renamed != value) {
                knob->setValue(renamed);
            }
        }
        // The records name the source's files, which the new paths no longer reach; the strokes
        // they baked are composed again from the sessions instead.
        for (const KnobStringPtr& record : { _bakedInputs.lock(), _bakedOutput.lock() }) {
            if (record && !record->getValue().empty()) {
                record->setValue(std::string());
            }
        }
        for (const RotoLayerPtr& session : getSessions()) {
            if (isSessionFrozen(session)) {
                setSessionFrozen(session, false);
            }
        }
    }

    // A loaded node's sessions get their views now, so its tiles render before any session is added.
    syncStrokeLifetimes();
    bool created = false;
    for (const RotoLayerPtr& session : getSessions()) {
        bool made = false;
        (void)ensureSessionView(session, &made);
        created = created || made;
    }
    created = reconcileThroughViews() || created;
    if (created) {
        RotoContextPtr context = getNode()->getRotoContext();
        if (context) {
            context->refreshRotoPaintTree();
        }
    }
    refreshOutputModeLock();
}

void
USDTexturePaint::onKnobsLoaded()
{
    refreshOutputModeLock();
    syncSessionViews();
    scheduleCameraMenuRefresh();
}

Route
USDTexturePaint::route(double /*time*/,
                       ViewIdx /*view*/)
{
    return getInput(0) ? Route::none() : Route::black();
}

ImageLayerDesc
USDTexturePaint::getPaintedPlane(double time,
                                 ViewIdx view) const
{
    std::vector<ResolvedLayer> resolved;

    if (getNode()->resolveLayerKnob(time, view, &resolved) && !resolved.empty() && (resolved.front().desc.getNumComponents() > 0)) {
        return resolved.front().desc;
    }

    return ImageLayerDesc::getRGBAComponents();
}

bool
USDTexturePaint::sessionHasStrokes(const RotoLayerPtr& session) const
{
    RotoCurveContextPtr context = getNode()->getCurveContext();

    if (!context || !session) {
        return false;
    }
    for (const RotoDrawableItemPtr& item : context->getCurvesByRenderOrder(false)) {
        if (item && (getSessionOf(*item) == session)) {
            return true;
        }
    }

    return false;
}

std::list<ImageLayerDesc>
USDTexturePaint::getOutputPlanes(double time,
                                 ViewIdx view) const
{
    std::list<ImageLayerDesc> planes;

    planes.push_back(ImageLayerDesc::getRGBAComponents());
    const ImageLayerDesc painted = getPaintedPlane(time, view);
    if (!painted.isColorLayer()) {
        for (const RotoLayerPtr& session : getSessions()) {
            if (sessionHasStrokes(session)) {
                planes.push_back(painted);
                break;
            }
        }
    }

    return planes;
}

void
USDTexturePaint::getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb)
{
    EffectInstance::getComponentsNeededAndProduced(time, view, comps, passThroughTime, passThroughView, passThroughInputNb);
    // Nothing is fetched from the scene input as an image.
    comps->erase(0);
    (*comps)[-1] = getOutputPlanes(time, view);
}

StatusEnum
USDTexturePaint::getPreferredMetadataAt(double /*time*/,
                                        ViewIdx /*view*/,
                                        NodeMetadata& metadata)
{
    const int size = getTileResolution();

    metadata.setBitDepth(-1, eImageBitDepthFloat);
    metadata.setComponentsType(-1, eImageComponentsTypeColor);
    metadata.setNComps(-1, 4);
    metadata.setIsFrameVarying(getTextureMode() == eTextureModeAnimated);
    metadata.setOutputFormat(RectI(0, 0, size, size));
    metadata.setPixelAspectRatio(-1, 1.);

    return eStatusOK;
}

std::vector<std::pair<std::string, std::string>>
USDTexturePaint::getPlanePurposes(double time,
                                  ViewIdx view) const
{
    std::vector<std::pair<std::string, std::string>> purposes;

    for (const ImageLayerDesc& plane : getOutputPlanes(time, view)) {
        if (plane.isColorLayer()) {
            purposes.push_back(std::make_pair(std::string("rgba"), std::string(kUSDTexturePaintPurposeDiffuseColor)));
        } else {
            purposes.push_back(std::make_pair(plane.getLayerID(), plane.getLayerID()));
        }
    }

    return purposes;
}

bool
USDTexturePaint::getSceneDisplaySource(double time,
                                       ViewIdx view,
                                       SceneDisplaySource* source) const
{
    source->sceneInput = 0;
    source->camera = nullptr;
    OutputBinding binding;
    binding.primPattern = _primPattern.getExpression();
    const KnobStringPtr uvPrimvar = _uvPrimvar.lock();
    binding.uvPrimvar = uvPrimvar ? uvPrimvar->getValue() : std::string();
    static const char* const kBound[] = { kUSDTexturePaintPurposeDiffuseColor, "roughness", "metallic", "normal", "emissiveColor" };
    for (const std::pair<std::string, std::string>& purpose : getPlanePurposes(time, view)) {
        if (std::find(std::begin(kBound), std::end(kBound), purpose.second) != std::end(kBound)) {
            binding.textures.push_back(OutputBinding::Texture { purpose.first, purpose.second });
        }
    }
    source->bindOutput = binding;

    return true;
}

ImageMetadata
USDTexturePaint::deriveOutputMetadata(double time,
                                      ViewIdx view)
{
    ImageMetadata metadata;

    for (const std::pair<std::string, std::string>& purpose : getPlanePurposes(time, view)) {
        metadata.setString(kUSDTexturePaintMetadataPurposePrefix + purpose.first, purpose.second);
    }
    std::set<int> tiles;
    std::string error;
    if (getCoveredTiles(time, view, &tiles, &error) && !tiles.empty()) {
        metadata.setIntVector(kNatronMetadataKeyUdimTiles, std::vector<int>(tiles.begin(), tiles.end()));
    }

    return metadata;
}

bool
USDTexturePaint::getCoveredTiles(double time,
                                 ViewIdx view,
                                 std::set<int>* tiles,
                                 std::string* error)
{
    tiles->clear();
    time = getTextureTime(time);
    AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    KnobStringPtr uvPrimvar = _uvPrimvar.lock();
    const std::string primvar = uvPrimvar ? uvPrimvar->getValue() : std::string();

    // The scene, the meshes the pattern matches in it and their UVs decide the tiles.
    ContentHasher hasher;
    const NodePtr input = getNode()->getInput(0);
    hasher.appendU64(input ? input->getHashValue() : 0);
    const KnobIPtr pattern = _primPattern.getKnob();
    hasher.appendU64(pattern ? pattern->getContentHash() : 0);
    hasher.appendString(primvar);
    hasher.appendDouble(time);
    hasher.appendI64(view.value());
    hasher.appendDouble(fps);
    const U64 key = hasher.finalize();
    {
        std::lock_guard<std::mutex> lock(_coveredTilesMutex);
        for (const std::pair<U64, std::set<int>>& entry : _coveredTiles) {
            if (entry.first == key) {
                *tiles = entry.second;

                return true;
            }
        }
    }

    InputScene scene;
    if (!openInputScene(getInput(0), time, view, fps, &scene, error)) {
        return false;
    }
    if (scene.stage) {
        const PXR_NS::TfToken stName(primvar.empty() ? std::string("st") : primvar);
        std::vector<PXR_NS::SdfPath> meshes;
        if (!USDTexturePaintCache::matchedMeshes(scene.stage, _primPattern.getExpression(), stName, &meshes, error)) {
            return false;
        }
        for (const PXR_NS::SdfPath& mesh : meshes) {
            if (!SceneRaster::udimTiles(scene.stage, mesh, stName, scene.time, tiles, error)) {
                return false;
            }
        }
    }

    // A few, so that the frames an animated scene plays through each keep theirs.
    const std::size_t kept = 8;
    std::lock_guard<std::mutex> lock(_coveredTilesMutex);
    _coveredTiles.push_back(std::make_pair(key, *tiles));
    while (_coveredTiles.size() > kept) {
        _coveredTiles.pop_front();
    }

    return true;
}

RenderContextReadSet
USDTexturePaint::getExtraContextReads() const
{
    RenderContextReadSet reads;

    reads.add(RenderContextName::udimTile());

    return reads;
}

int
USDTexturePaint::getRenderTile() const
{
    const RenderContextPtr context = getCurrentRenderContext();
    const RenderContextValue* value = context ? context->find(RenderContextName::udimTile()) : nullptr;
    if (value) {
        if (const std::int64_t* tile = std::get_if<std::int64_t>(value)) {
            if ((*tile >= 1001) && (*tile <= 9999)) {
                return (int)*tile;
            }
        }
    }
    KnobIntPtr outputTile = _outputTile.lock();

    return outputTile ? outputTile->getValue() : 1001;
}

StatusEnum
USDTexturePaint::getRegionOfDefinition(U64 /*hash*/,
                                       double /*time*/,
                                       const RenderScale& /*scale*/,
                                       ViewIdx /*view*/,
                                       RectD* rod)
{
    const int size = getTileResolution();

    rod->x1 = 0.;
    rod->y1 = 0.;
    rod->x2 = size;
    rod->y2 = size;

    return eStatusOK;
}

U64
USDTexturePaint::getBakedFilesDigest() const
{
    const KnobIPtr bakeKnobs[] = { _bakedInputs.lock(), _bakeInputsPath.lock(), _bakedOutput.lock(), _bakeOutputPath.lock() };
    ContentHasher signature;
    for (const KnobIPtr& knob : bakeKnobs) {
        signature.appendU64(knob ? knob->getContentHash() : 0);
    }
    signature.appendU64(_tileEpoch->load());
    const U64 current = signature.finalize();
    {
        std::lock_guard<std::mutex> lock(_stampsMutex);
        if (_stampsValid && (_stampsSignature == current)) {
            return _stampsDigest;
        }
    }

    // The stamps are read when the record changes rather than per tile request: a bake rewriting
    // the files the tiles start from must not change their key before it lands.
    ContentHasher digest;
    for (const std::vector<std::string>& files : { getBakedInputFiles(), getBakedOutputFiles() }) {
        for (const std::string& path : files) {
            digest.appendString(path);
            digest.appendI64(fileStamp(path));
        }
    }
    const U64 value = digest.finalize();
    std::lock_guard<std::mutex> lock(_stampsMutex);
    _stampsValid = true;
    _stampsSignature = current;
    _stampsDigest = value;

    return value;
}

std::vector<RotoLayerPtr>
USDTexturePaint::getLaidSessions(const std::vector<RotoLayerPtr>* only,
                                 bool* narrowed,
                                 const RotoLayer* stopAt) const
{
    // Frozen sessions are in the Bake Output files; while those are the base they are not laid
    // over again.
    const bool skipFrozen = hasBakedOutput();
    std::vector<RotoLayerPtr> laid;

    if (narrowed) {
        *narrowed = false;
    }
    for (const RotoLayerPtr& session : getSessions()) {
        if (session.get() == stopAt) {
            if (narrowed) {
                *narrowed = true;
            }
            break;
        }
        if (!sessionHasStrokes(session)) {
            continue;
        }
        const bool frozen = isSessionFrozen(session);
        if (skipFrozen && frozen) {
            continue;
        }
        if (only && !frozen && (std::find(only->begin(), only->end(), session) == only->end())) {
            if (narrowed) {
                *narrowed = true;
            }
            continue;
        }
        laid.push_back(session);
    }

    return laid;
}

std::vector<int>
USDTexturePaint::getPaintThroughInputsInUse() const
{
    std::set<int> inputs;

    for (const std::pair<const RotoLayer*, int>& read : getPaintThroughReads()) {
        inputs.insert(read.second);
    }

    return std::vector<int>(inputs.begin(), inputs.end());
}

std::set<std::pair<const RotoLayer*, int>>
USDTexturePaint::getPaintThroughReads() const
{
    std::set<std::pair<const RotoLayer*, int>> reads;
    const RotoCurveContextPtr context = getNode()->getCurveContext();

    if (!context) {
        return reads;
    }
    for (const RotoDrawableItemPtr& item : context->getCurvesByRenderOrder(false)) {
        const RotoStrokeItemPtr stroke = std::dynamic_pointer_cast<RotoStrokeItem>(item);
        if (!stroke || ((stroke->getBrushType() != eRotoStrokeTypeReveal) && (stroke->getBrushType() != eRotoStrokeTypeClone))) {
            continue;
        }
        const RotoLayerPtr session = getSessionOf(*stroke);
        const KnobChoicePtr source = stroke->getBrushSourceTypeKnob();
        if (!session || isSessionFrozen(session) || !source) {
            continue;
        }
        // The menu is foreground, background, background2 ...: entry N reads input N - 1.
        const int input = source->getValue() - 1;
        if ((input >= kFirstPaintThroughInput) && (input < kFirstPaintThroughInput + kPaintThroughInputCount)) {
            reads.insert(std::make_pair(session.get(), input));
        }
    }

    return reads;
}

PaintThrough::Knobs
USDTexturePaint::getPaintThroughKnobs(int inputNb) const
{
    const int index = inputNb - kFirstPaintThroughInput;

    return ((index >= 0) && (index < kPaintThroughInputCount)) ? _paintThrough[index] : PaintThrough::Knobs();
}

namespace {
void
applyPlacement(const PaintThrough::Knobs& knobs,
               const PaintThrough::Placement& placement,
               double time)
{
    const KnobDoublePtr translate = knobs.translate.lock();
    const KnobDoublePtr rotate = knobs.rotate.lock();
    const KnobDoublePtr scale = knobs.scale.lock();
    // A knob with keys takes the value as a key at time; setValue would move the key under the playhead.
    const auto set = [time](const KnobDoublePtr& knob, double value, int dimension) {
        if (!knob) {
            return;
        }
        if (knob->isAnimated(dimension, ViewSpec::current())) {
            knob->setValueAtTime(time, value, ViewSpec::all(), dimension);
        } else {
            knob->setValue(value, ViewSpec::all(), dimension);
        }
    };

    for (int d = 0; d < 2; ++d) {
        set(translate, placement.translate[d], d);
        set(scale, placement.scale[d], d);
    }
    set(rotate, placement.rotateDegrees, 0);
}

class PaintThroughPlacementUndoCommand
    : public UndoCommand {
public:
    PaintThroughPlacementUndoCommand(const PaintThrough::Knobs& knobs,
                                     const PaintThrough::Placement& before,
                                     const PaintThrough::Placement& after,
                                     double time)
        : UndoCommand(EffectInstance::tr("Place Paint-Through Input").toStdString())
        , _knobs(knobs)
        , _before(before)
        , _after(after)
        , _time(time)
    {
    }

    virtual void undo() OVERRIDE FINAL
    {
        applyPlacement(_knobs, _before, _time);
    }

    virtual void redo() OVERRIDE FINAL
    {
        applyPlacement(_knobs, _after, _time);
    }

private:
    PaintThrough::Knobs _knobs;
    PaintThrough::Placement _before;
    PaintThrough::Placement _after;
    double _time;
};
} // anon namespace

int
USDTexturePaint::getActivePaintThroughInput() const
{
    if (!_paintInteract || ((_paintInteract->selectedTool != eRotoToolReveal) && (_paintInteract->selectedTool != eRotoToolClone))) {
        return -1;
    }
    const KnobChoicePtr source = _paintInteract->sourceTypeChoice.lock();
    // The Source menu is foreground, background, background2 ...: entry N reads input N - 1.
    const int input = source ? source->getValue() - 1 : -1;

    return ((input >= kFirstPaintThroughInput) && (input < kFirstPaintThroughInput + kPaintThroughInputCount)) ? input : -1;
}

PaintThrough::Placement
USDTexturePaint::getPaintThroughPlacement(int inputNb,
                                          double time) const
{
    return getPaintThroughKnobs(inputNb).getPlacement(time);
}

void
USDTexturePaint::setPaintThroughPlacement(int inputNb,
                                          const PaintThrough::Placement& placement,
                                          double time)
{
    const PaintThrough::Knobs knobs = getPaintThroughKnobs(inputNb);

    if (!knobs.translate.lock()) {
        return;
    }
    const UndoCommandPtr command = std::make_shared<PaintThroughPlacementUndoCommand>(knobs, knobs.getPlacement(time), placement, time);

    if (_undoSinkForTesting) {
        command->redo();
        _undoSinkForTesting(command);
    } else {
        pushUndoCommand(command);
    }
}

NodePtr
USDTexturePaint::paintThroughPreviewNode(const void* owner,
                                         int inputNb)
{
    AppInstancePtr app = getApp();
    NodePtr viewNode;
    {
        std::lock_guard<std::mutex> lock(_viewsMutex);
        std::map<std::pair<const void*, int>, NodePtr>::const_iterator found = _previewViews.find(std::make_pair(owner, inputNb));
        if (found != _previewViews.end()) {
            viewNode = found->second;
        }
    }
    if (!viewNode && app) {
        CreateNodeArgs args(PLUGINID_NATRON_USDTEXTUREPAINTTHROUGHVIEW, NodeCollectionPtr());
        args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
        args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
        args.setProperty<bool>(kCreateNodeArgsPropTrustPluginID, true);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName,
                                      getNode()->getScriptName_mt_safe() + "_Bg" + std::to_string(inputNb + 1) + "Preview");
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        viewNode = app->createNode(args);
        if (!viewNode) {
            return NodePtr();
        }
        std::lock_guard<std::mutex> lock(_viewsMutex);
        _previewViews[std::make_pair(owner, inputNb)] = viewNode;
    }

    return viewNode;
}

std::string
USDTexturePaint::getPrimPatternExpression() const
{
    return _primPattern.getExpression();
}

bool
USDTexturePaint::configurePaintThroughPreview(const void* owner,
                                              int inputNb,
                                              const SceneRaster::ExplicitCamera& camera,
                                              double time)
{
    if ((inputNb < kFirstPaintThroughInput) || (inputNb >= kFirstPaintThroughInput + kPaintThroughInputCount)) {
        return false;
    }

    const NodePtr viewNode = paintThroughPreviewNode(owner, inputNb);
    if (!viewNode) {
        return false;
    }
    USDTexturePaintThroughView* view = dynamic_cast<USDTexturePaintThroughView*>(viewNode->getEffectInstance().get());
    if (!view) {
        return false;
    }
    const PaintThrough::Knobs through = getPaintThroughKnobs(inputNb);
    view->beginChanges();
    view->setCamera(camera);
    view->setPrimPattern(_primPattern.getExpression());
    view->setMode(through.getMode());
    view->setCameraPath(through.camera.getPath());
    view->setFitMode(through.getFitMode());
    view->setPlacement(through.getPlacement(time));
    view->endChanges();
    const NodePtr scene = getNode()->getInput(0);
    if (viewNode->getInput(kUSDTexturePaintThroughViewInputScene) != scene) {
        viewNode->disconnectInput(kUSDTexturePaintThroughViewInputScene);
        if (scene) {
            viewNode->connectInputBase(scene, kUSDTexturePaintThroughViewInputScene);
        }
    }
    const NodePtr image = getNode()->getInput(inputNb);
    if (viewNode->getInput(kUSDTexturePaintThroughViewInputImage) != image) {
        viewNode->disconnectInput(kUSDTexturePaintThroughViewInputImage);
        if (image) {
            viewNode->connectInputBase(image, kUSDTexturePaintThroughViewInputImage);
        }
    }

    return true;
}

bool
USDTexturePaint::renderPaintThroughPreview(const void* owner,
                                           int inputNb,
                                           const SceneRaster::ExplicitCamera& camera,
                                           int w,
                                           int h,
                                           double time,
                                           const AbortableRenderInfoPtr& abortInfo,
                                           std::vector<float>* rgba)
{
    if ((w <= 0) || (h <= 0) || (abortInfo && abortInfo->isAborted())) {
        return false;
    }
    NodePtr viewNode;
    {
        std::lock_guard<std::mutex> lock(_viewsMutex);
        std::map<std::pair<const void*, int>, NodePtr>::const_iterator found = _previewViews.find(std::make_pair(owner, inputNb));
        if (found != _previewViews.end()) {
            viewNode = found->second;
        }
    }
    if (!viewNode || !viewNode->getInput(kUSDTexturePaintThroughViewInputImage)) {
        return false;
    }

    // The coarsest level that still has w by h pixels to resample from.
    const RectD bounds = USDTexturePaintView::paintSpaceBounds(camera.aspect);
    unsigned int level = 0;
    while ((level < 8) && ((int)std::ceil(bounds.width() / (double)(1u << (level + 1))) >= w) && ((int)std::ceil(bounds.height() / (double)(1u << (level + 1))) >= h)) {
        ++level;
    }
    const RectI pixels = bounds.toPixelEnclosing(level, 1.);
    ImagePtr rendered;
    RectI renderedRect;
    const bool ok = renderNodeImageIfAny(viewNode, time, ViewIdx(0), level, pixels, ImageLayerDesc::getRGBAComponents(), &rendered, &renderedRect, abortInfo);
    if (!ok || (abortInfo && abortInfo->isAborted())) {
        return false;
    }

    const int sw = pixels.width();
    const int sh = pixels.height();
    std::vector<float> source((std::size_t)sw * (std::size_t)sh * 4, 0.f);
    if (rendered) {
        const RectI inside = pixels.intersect(rendered->getBounds());
        const int nComps = (int)rendered->getComponentsCount();
        Image::ReadAccess access(rendered.get());
        for (int y = inside.y1; y < inside.y2; ++y) {
            const float* row = reinterpret_cast<const float*>(access.pixelAt(inside.x1, y));
            if (!row) {
                continue;
            }
            float* out = source.data() + ((std::size_t)(y - pixels.y1) * (std::size_t)sw + (std::size_t)(inside.x1 - pixels.x1)) * 4;
            for (int x = inside.x1; x < inside.x2; ++x, row += nComps, out += 4) {
                for (int c = 0; c < std::min(nComps, 4); ++c) {
                    out[c] = row[c];
                }
            }
        }
    }
    if ((sw == w) && (sh == h)) {
        rgba->swap(source);

        return true;
    }
    rgba->assign((std::size_t)w * (std::size_t)h * 4, 0.f);
    for (int y = 0; y < h; ++y) {
        if (abortInfo && abortInfo->isAborted()) {
            return false;
        }
        const float v = (float)(((double)y + 0.5) / (double)h);
        float* out = rgba->data() + (std::size_t)y * (std::size_t)w * 4;
        for (int x = 0; x < w; ++x, out += 4) {
            PaintThrough::sampleBilinear(source.data(), sw, sh, (float)(((double)x + 0.5) / (double)w), v, out);
        }
    }

    return true;
}

double
USDTexturePaint::getPreviewOpacity() const
{
    const KnobDoublePtr knob = _previewOpacity.lock();

    return knob ? knob->getValue() : 0.5;
}

U64
USDTexturePaint::getTileCacheKeyForTesting(double time) const
{
    return getTileCacheKey(time, ViewIdx(0));
}

U64
USDTexturePaint::getTileCacheKey(double time,
                                 ViewIdx view,
                                 const std::vector<RotoLayerPtr>* only,
                                 bool* narrowed,
                                 const RotoLayer* stopAt) const
{
    ContentHasher hasher;
    bool narrower = false;
    const std::vector<RotoLayerPtr> laid = (only || stopAt) ? getLaidSessions(only, &narrower, stopAt) : std::vector<RotoLayerPtr>();

    hasher.appendString(PLUGINID_NATRON_USDTEXTUREPAINT);
    hasher.appendI64(view.value());
    if (getTextureMode() != eTextureModeAnimated) {
        hasher.appendDouble(getTextureTime(time));
    }
    hasher.appendU64(_tileEpoch->load());
    RotoCurveContextPtr context = getNode()->getCurveContext();
    // Tiles that lay every session there is keep the key of the unrestricted ones, which the
    // session bakes have cached already. Others hash only what the sessions they lay hold, so
    // that the tiles under a Direct session keep their key while its strokes change.
    if (narrower) {
        const RotoLayerPtr base = context ? context->getBaseLayer() : RotoLayerPtr();
        if (base) {
            base->appendTransformContentHash(hasher);
        }
        hasher.appendBool(true);
        for (const RotoLayerPtr& session : laid) {
            hasher.appendString(session->getScriptName());
            hasher.appendU64(session->getContentHash());
        }
    } else {
        hasher.appendU64(context ? context->getContentHash() : 0);
    }
    const KnobIPtr knobs[] = {
        _primPattern.getKnob(),
        _uvPrimvar.lock(),
        _tileResolution.lock(),
        _bufferResolution.lock(),
        _textureMode.lock(),
        _outputMode.lock(),
        getNode()->getLayerKnob(),
    };
    for (const KnobIPtr& knob : knobs) {
        hasher.appendU64(knob ? knob->getContentHash() : 0);
    }
    const NodePtr input = getNode()->getInput(0);
    hasher.appendU64(input ? input->getHashValue() : 0);

    // A Bg input is read only by the strokes that name it as their Source, so only those tiles change with it.
    for (const int inputNb : getPaintThroughInputsInUse()) {
        const NodePtr bg = getNode()->getInput(inputNb);
        hasher.appendI64(inputNb);
        hasher.appendU64(bg ? bg->getHashValue() : 0);
        const PaintThrough::Knobs through = getPaintThroughKnobs(inputNb);
        const KnobIPtr throughKnobs[] = {
            through.mode.lock(),
            through.camera.path.lock(),
            through.fitMode.lock(),
            through.translate.lock(),
            through.rotate.lock(),
            through.scale.lock(),
        };
        for (const KnobIPtr& knob : throughKnobs) {
            hasher.appendU64(knob ? knob->getContentHash() : 0);
        }
    }

    for (const RotoLayerPtr& session : getSessions()) {
        hasher.appendBool(isSessionFrozen(session));
        hasher.appendI64((int)getSessionPaintModel(session));
        hasher.appendI64((int)getSessionFootprint(session));
    }

    const KnobIPtr bakeKnobs[] = { _bakedInputs.lock(), _bakeInputsPath.lock(), _bakedOutput.lock(), _bakeOutputPath.lock() };
    for (const KnobIPtr& knob : bakeKnobs) {
        hasher.appendU64(knob ? knob->getContentHash() : 0);
    }
    hasher.appendU64(getBakedFilesDigest());

    if (narrowed) {
        *narrowed = narrower;
    }

    return hasher.finalize();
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

bool
USDTexturePaint::getBakeOutputPattern(std::string* pattern,
                                      std::string* error) const
{
    KnobOutputFilePtr knob = _bakeOutputPath.lock();

    *pattern = knob ? knob->getValue() : std::string();
    AppInstancePtr app = getApp();
    if (app && app->getProject()) {
        app->getProject()->canonicalizePath(*pattern);
    }
    if (pattern->empty() || !std::filesystem::path(*pattern).is_absolute()) {
        *error = tr("Bake Output Path \"%1\" is not an absolute path once expanded: save the project first, or give an "
                    "absolute path.")
                     .arg(QString::fromStdString(*pattern))
                     .toStdString();

        return false;
    }

    if ((getTextureMode() == eTextureModeAnimated) && !hasFrameToken(*pattern)) {
        *error = tr("%1 \"%2\" holds no frame number: Animated texture mode writes a file per frame, so put #### in it, as in tex.<UDIM>.####.exr.")
                     .arg(QString::fromUtf8("Bake Output Path"))
                     .arg(QString::fromStdString(*pattern))
                     .toStdString();

        return false;
    }

    return true;
}

bool
USDTexturePaint::hasBakedOutput() const
{
    KnobStringPtr knob = _bakedOutput.lock();
    std::vector<std::string> purposes;
    std::vector<int> tiles;

    parseBakeRecord(knob ? knob->getValue() : std::string(), &purposes, &tiles);

    return !purposes.empty() && !tiles.empty();
}

bool
USDTexturePaint::isBakedOutputPaintOnly() const
{
    KnobStringPtr knob = _bakedOutput.lock();
    std::vector<std::string> purposes;
    std::vector<int> tiles;
    bool paintOnly = false;

    parseBakeRecord(knob ? knob->getValue() : std::string(), &purposes, &tiles, 0, &paintOnly);

    return paintOnly && !purposes.empty() && !tiles.empty();
}

bool
USDTexturePaint::checkOutputModeMatchesBake(std::string* error) const
{
    if (!hasBakedOutput() || (isBakedOutputPaintOnly() == (getOutputMode() == eOutputModePaintOnly))) {
        return true;
    }
    *error = tr("Output Mode is %1 but the Bake Output in effect was baked in %2, whose files are the only record of its "
                "frozen sessions: set Output Mode back, or undo the bake.")
                 .arg(getOutputMode() == eOutputModePaintOnly ? tr("Paint Only") : tr("Over Base"))
                 .arg(isBakedOutputPaintOnly() ? tr("Paint Only") : tr("Over Base"))
                 .toStdString();

    return false;
}

void
USDTexturePaint::refreshOutputModeLock()
{
    KnobChoicePtr knob = _outputMode.lock();

    if (knob) {
        knob->setAllDimensionsEnabled(!hasBakedOutput());
    }
}

std::string
USDTexturePaint::getBakedOutputPath(const std::string& purpose,
                                    int tile,
                                    double time,
                                    bool overBase) const
{
    KnobStringPtr knob = _bakedOutput.lock();
    std::vector<std::string> purposes;
    std::vector<int> tiles;
    std::pair<int, int> frames;
    bool paintOnly = false;

    parseBakeRecord(knob ? knob->getValue() : std::string(), &purposes, &tiles, &frames, &paintOnly);
    if ((std::find(purposes.begin(), purposes.end(), purpose) == purposes.end()) || (std::find(tiles.begin(), tiles.end(), tile) == tiles.end())) {
        return std::string();
    }
    std::string pattern;
    std::string error;
    std::string path;
    if (!getBakeOutputPattern(&pattern, &error)) {
        return std::string();
    }
    if (paintOnly && !overBase) {
        pattern = paintOnlyPattern(pattern);
    }
    if (!bakedFilePath(pattern, purpose, tile, recordFrame(time, frames.first, frames.second), &path, &error)) {
        return std::string();
    }

    return path;
}

std::vector<std::string>
USDTexturePaint::getBakedOutputFiles() const
{
    KnobStringPtr knob = _bakedOutput.lock();
    std::vector<std::string> purposes;
    std::vector<int> tiles;
    std::pair<int, int> frames;
    std::vector<std::string> files;

    bool paintOnly = false;

    parseBakeRecord(knob ? knob->getValue() : std::string(), &purposes, &tiles, &frames, &paintOnly);
    for (int frame = frames.first; frame <= frames.second; ++frame) {
        for (int tile : tiles) {
            for (const std::string& purpose : purposes) {
                if (paintOnly) {
                    const std::string paint = getBakedOutputPath(purpose, tile, frame);
                    if (!paint.empty()) {
                        files.push_back(paint);
                    }
                }
                const std::string path = getBakedOutputPath(purpose, tile, frame, true);
                if (!path.empty()) {
                    files.push_back(path);
                }
            }
        }
    }

    return files;
}

std::string
USDTexturePaint::getBasePath(const std::string& purpose,
                             int tile,
                             double time) const
{
    const std::string output = getBakedOutputPath(purpose, tile, time, true);

    return output.empty() ? getBakedInputPath(purpose, tile, time) : output;
}

std::string
USDTexturePaint::getViewBaseFiles(double time) const
{
    std::set<int> tiles;
    std::vector<std::string> purposes;
    std::vector<int> recorded;

    getBakedInputs(&purposes, &recorded);
    tiles.insert(recorded.begin(), recorded.end());
    KnobStringPtr output = _bakedOutput.lock();
    parseBakeRecord(output ? output->getValue() : std::string(), &purposes, &recorded);
    tiles.insert(recorded.begin(), recorded.end());

    std::string lines;
    for (int tile : tiles) {
        const std::string path = getBasePath(kUSDTexturePaintPurposeDiffuseColor, tile, time);
        if (!path.empty()) {
            lines += std::to_string(tile) + "\t" + std::to_string(fileStamp(path)) + "\t" + path + "\n";
        }
    }

    return lines;
}

namespace {
// How long a node whose tile directory could not be claimed waits before trying again.
const std::chrono::seconds kTileClaimRetry(30);
}

bool
USDTexturePaint::getTileDirectory(std::string* directory,
                                  std::string* error) const
{
    const std::string root = appPTR->getDiskCacheLocation().toStdString();
    AppInstancePtr app = getApp();
    const bool saved = app && app->getProject() && app->getProject()->hasProjectBeenSavedByUser();
    const NodePtr node = getNode();
    const std::string id = node ? node->getCacheID() : std::string();
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> previous;
    bool claimed = false;
    bool held = false;
    std::chrono::steady_clock::time_point retry = now;
    {
        std::lock_guard<std::mutex> lock(_tileDirectoryMutex);
        const bool current = _tileClaim && (_tileClaimId == id) && (_tileClaimSaved == saved);
        const bool waiting = _tileClaimFailed && (_tileClaimFailedId == id) && (_tileClaimFailedSaved == saved) && (now < _tileClaimRetry);
        if (!current && !waiting) {
            std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> claim = USDTexturePaintCache::claimTileDirectory(root, id, saved);
            if (claim) {
                previous.swap(_tileClaim);
                _tileClaim = claim;
                _tileClaimId = id;
                _tileClaimSaved = saved;
                _tileClaimFailed = false;
                claimed = true;
            } else {
                _tileClaimFailed = true;
                _tileClaimFailedId = id;
                _tileClaimFailedSaved = saved;
                _tileClaimRetry = now + kTileClaimRetry;
            }
        }
        held = _tileClaim && (_tileClaimId == id) && (_tileClaimSaved == saved);
        if (held) {
            *directory = _tileClaim->getPath();
        } else {
            retry = _tileClaimRetry;
        }
    }
    if (previous && !previous->isShared()) {
        USDTexturePaintCache::removeTileDirectory(std::move(previous));
    }
    // After a claim, so that the prune never takes this process's own directory for an idle one.
    if (claimed) {
        static std::once_flag pruned;
        std::call_once(pruned, [root]() {
            std::thread([root]() {
                USDTexturePaintCache::pruneDeadProcessDirectories(root);
            }).detach();
        });
    }
    if (!held) {
        // A directory nothing holds can be pruned or shared while tiles are written to it.
        const long long seconds = std::max<long long>(1, (long long)std::ceil(std::chrono::duration<double>(retry - now).count()));
        *error = tr("No tile cache directory under %1 can be held for this node; trying again in %n second(s).", "", (int)seconds).arg(QString::fromStdString(root)).toStdString();

        return false;
    }

    return true;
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

struct USDTexturePaint::BakeOutputRun {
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
    std::list<ImageLayerDesc> planes;
    QStringList purposes;
    // Taken on the main thread as the bake begins: the sessions with strokes not frozen then, each
    // with its content hash then. They are all the bake renders and all it freezes.
    std::vector<std::pair<RotoLayerPtr, U64>> sessions;
    // The Output Mode as the bake was prepared, which the tiles it reads were composed in.
    bool paintOnly = false;
    // The same sessions, which the bake's tiles lay over the base.
    std::vector<RotoLayerPtr> rendered;
    std::vector<std::string> files;
    std::shared_ptr<BakeOutputFiles> undoFiles;
    QStringList tileNames;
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
    KnobStringPtr uvPrimvar = _uvPrimvar.lock();
    run->time = getTextureTime(time);
    run->view = view;
    getBakeFrames(&run->firstFrame, &run->lastFrame);
    run->primvar = uvPrimvar ? uvPrimvar->getValue() : std::string();
    run->expression = _primPattern.getExpression();
    run->size = getTileResolution();
    AppInstancePtr app = getApp();
    run->fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    if (app && app->getProject()) {
        run->viewNames = app->getProject()->getProjectViewNames();
    }
    run->input = getInput(0);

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
        InputScene scene;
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
USDTexturePaint::prepareBakeOutput(double time,
                                   ViewIdx view,
                                   BakeOutputRun* run,
                                   std::string* error)
{
    if (!getBakeOutputPattern(&run->pattern, error) || !checkOutputModeMatchesBake(error)) {
        return false;
    }
    run->paintOnly = getOutputMode() == eOutputModePaintOnly;
    KnobStringPtr uvPrimvar = _uvPrimvar.lock();
    run->time = getTextureTime(time);
    run->view = view;
    getBakeFrames(&run->firstFrame, &run->lastFrame);
    run->undoFiles = std::make_shared<BakeOutputFiles>();
    run->undoFiles->owner = _bakeOwnerId;
    // Before the bake runs, so that its thread reads the identity without the file queue's.
    run->undoFiles->bake = USDTexturePaintFileQueue::newId();
    // A group's renaming reaches no onScriptNameChanged() of the nodes in it.
    USDTexturePaintFileQueue::setOwnerName(_bakeOwnerId, getNode()->getFullyQualifiedName());
    run->primvar = uvPrimvar ? uvPrimvar->getValue() : std::string();
    run->expression = _primPattern.getExpression();
    run->size = getTileResolution();
    AppInstancePtr app = getApp();
    run->fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    if (app && app->getProject()) {
        run->viewNames = app->getProject()->getProjectViewNames();
    }
    run->input = getInput(0);

    return true;
}

void
USDTexturePaint::snapshotBakeOutput(BakeOutputRun* run,
                                    bool closeOpenSession)
{
    run->planes = getOutputPlanes(run->time, run->view);
    run->purposes.clear();
    for (const ImageLayerDesc& plane : run->planes) {
        run->purposes.push_back(QString::fromStdString(planePurpose(plane)));
    }
    // A session a stroke is going into would change under the bake: it is left out, and stays live.
    RotoLayerPtr painting;
    if (_viewInteract) {
        const RotoLayerPtr open = _viewInteract->getOpenSession();
        if (open && _viewInteract->isPainting()) {
            painting = open;
        } else if (open && closeOpenSession && sessionHasStrokes(open) && !isSessionFrozen(open)) {
            // The next stroke then starts a session of its own rather than changing one the bake renders.
            (void)_viewInteract->closeSession(run->time);
        }
    }
    run->sessions.clear();
    run->rendered.clear();
    for (const RotoLayerPtr& session : getSessions()) {
        if ((session != painting) && sessionHasStrokes(session) && !isSessionFrozen(session)) {
            run->sessions.push_back(std::make_pair(session, session->getContentHash()));
            run->rendered.push_back(session);
        }
    }
}

bool
USDTexturePaint::isBakeOutputSnapshotCurrent(const BakeOutputRun& run) const
{
    if (run.paintOnly != (getOutputMode() == eOutputModePaintOnly)) {
        return false;
    }
    const std::list<RotoLayerPtr> sessions = getSessions();

    for (const std::pair<RotoLayerPtr, U64>& entry : run.sessions) {
        if (isSessionFrozen(entry.first) || (std::find(sessions.begin(), sessions.end(), entry.first) == sessions.end()) || (entry.first->getContentHash() != entry.second)) {
            return false;
        }
    }

    return true;
}

bool
USDTexturePaint::runBakeOutput(BakeOutputRun& run,
                               const BakeControl& control,
                               std::string* error)
{
    // A bake that does not finish leaves the files as they were, and the tiles composed over the
    // files it wrote meanwhile are not used again. Its rollback follows its last file step on the
    // USDTexturePaintFileQueue, even when a cancelled wait left that step to run later.
    struct RollBack {
        std::shared_ptr<USDTexturePaint::BakeOutputFiles> files;
        std::shared_ptr<std::atomic<std::uint64_t>> epoch;
        std::weak_ptr<USDTexturePaint> node;
        std::function<bool()> cancelled;
        bool armed;
        ~RollBack()
        {
            if (armed && files) {
                (void)USDTexturePaintFileQueue::wait(USDTexturePaint::enqueueBakeOutputRollback(files, epoch, node), cancelled);
            }
        }
    } rollBack = { run.undoFiles, _tileEpoch, weakSelf(), control.cancelled, true };
    InputScene scene;
    if (!openInputScene(run.input, run.time, run.view, run.fps, &scene, error)) {
        return false;
    }
    if (!scene.stage) {
        *error = tr("There is no input scene to bake the painted texture of.").toStdString();

        return false;
    }
    const PXR_NS::TfToken stName(run.primvar.empty() ? std::string("st") : run.primvar);
    std::vector<PXR_NS::SdfPath> meshes;
    if (!USDTexturePaintCache::matchedMeshes(scene.stage, run.expression, stName, &meshes, error)) {
        return false;
    }
    std::set<int> tiles;
    for (const PXR_NS::SdfPath& mesh : meshes) {
        if (!SceneRaster::udimTiles(scene.stage, mesh, stName, scene.time, &tiles, error)) {
            return false;
        }
    }
    if (tiles.empty()) {
        *error = tr("Prim Pattern matches no mesh with the primvar %1 to bake the painted texture of.").arg(QString::fromStdString(stName.GetString())).toStdString();

        return false;
    }
    LiveTextureStore::instance().prepare(SceneOps::getLiveTextures(scene.scene), run.time);
    const bool animated = getTextureMode() == eTextureModeAnimated;
    const double steps = (double)tiles.size() * (double)(run.lastFrame - run.firstFrame + 1);
    double stepsDone = 0.;
    std::set<std::string> swept;
    // The scene of the frame an Animated Paint Only bake composes the Bake Inputs base over.
    std::unique_ptr<InputScene> frameScene;
    double frameSceneTime = 0.;
    for (int frame = run.firstFrame; frame <= run.lastFrame; ++frame) {
        const double frameTime = animated ? (double)frame : run.time;
        const std::string framePattern = expandFrame(run.pattern, run.viewNames, frame);
        for (int tile : tiles) {
            if (control.cancelled && control.cancelled()) {
                return false;
            }
            if (control.progress) {
                control.progress(stepsDone / steps, animated ? tr("Baking output, frame %1 tile %2").arg(frame).arg(tile) : tr("Baking output, tile %1").arg(tile));
            }
            std::vector<std::string> paths;
            std::string note;
            std::shared_ptr<void> lease;
            if (!ensureTiles(frameTime, run.view, tile, run.planes, &paths, &note, error, control.cancelled, &lease, &run.rendered)) {
                return false;
            }
            bool rebuilt = false;
            std::size_t index = 0;
            std::list<ImageLayerDesc>::const_iterator plane = run.planes.begin();
            for (const QString& purpose : run.purposes) {
                if (control.cancelled && control.cancelled()) {
                    return false;
                }
                const bool colour = (plane != run.planes.end()) && plane->isColorLayer();
                if (plane != run.planes.end()) {
                    ++plane;
                }
                std::vector<float> rgba;
                const std::size_t planeIndex = index++;
                if (!USDTexturePaintCache::readTile(paths[planeIndex], RectI(0, 0, run.size, run.size), &rgba, error)) {
                    // The lease keeps this node's own pruning off the files; anything else
                    // deleting the cache gets the tiles built again, once.
                    std::error_code ec;
                    if (rebuilt || std::filesystem::exists(paths[planeIndex], ec)) {
                        return false;
                    }
                    rebuilt = true;
                    lease.reset();
                    error->clear();
                    if (!ensureTiles(frameTime, run.view, tile, run.planes, &paths, &note, error, control.cancelled, &lease, &run.rendered) || !USDTexturePaintCache::readTile(paths[planeIndex], RectI(0, 0, run.size, run.size), &rgba, error)) {
                        return false;
                    }
                }
                std::vector<std::pair<std::string, std::shared_ptr<std::vector<float>>>> targets;
                if (run.paintOnly) {
                    std::string paintPath;
                    if (!MaterialBake::purposePath(paintOnlyPattern(framePattern), purpose.toStdString(), tile, &paintPath, error)) {
                        return false;
                    }
                    if (animated && (!frameScene || (frameSceneTime != frameTime))) {
                        frameScene.reset(new InputScene);
                        if (!openInputScene(run.input, frameTime, run.view, run.fps, frameScene.get(), error)) {
                            return false;
                        }
                        if (!frameScene->stage) {
                            *error = tr("There is no input scene to bake the painted texture of.").toStdString();

                            return false;
                        }
                        frameSceneTime = frameTime;
                    }
                    const InputScene& baseScene = animated ? *frameScene : scene;
                    USDTexturePaintCache::TileArgs baseArgs;
                    baseArgs.stage = baseScene.stage;
                    baseArgs.meshes = meshes;
                    baseArgs.stName = stName;
                    baseArgs.time = baseScene.time;
                    baseArgs.udimTile = tile;
                    baseArgs.size = run.size;
                    baseArgs.basePath = getBakedInputPath(purpose.toStdString(), tile, frameTime);
                    baseArgs.cancelled = control.cancelled;
                    std::shared_ptr<std::vector<float>> overBase = std::make_shared<std::vector<float>>();
                    if (!USDTexturePaintCache::composeTile(baseArgs, colour, std::vector<USDTexturePaintCache::PaintSession>(), overBase.get(), 0, error)) {
                        return false;
                    }
                    if (overBase->size() != rgba.size()) {
                        *error = tr("The base of tile %1 was composed at the wrong size.").arg(tile).toStdString();

                        return false;
                    }
                    // The paint is premultiplied by its coverage, so it lays over the base as is.
                    for (std::size_t i = 0; i < rgba.size(); i += 4) {
                        const float keep = 1.f - rgba[i + 3];
                        for (std::size_t c = 0; c < 4; ++c) {
                            (*overBase)[i + c] = rgba[i + c] + (*overBase)[i + c] * keep;
                        }
                    }
                    targets.push_back(std::make_pair(paintPath, std::make_shared<std::vector<float>>(std::move(rgba))));
                    targets.push_back(std::make_pair(std::string(), overBase));
                } else {
                    targets.push_back(std::make_pair(std::string(), std::make_shared<std::vector<float>>(std::move(rgba))));
                }
                for (std::pair<std::string, std::shared_ptr<std::vector<float>>>& target : targets) {
                    std::string path = target.first;
                    if (path.empty() && !MaterialBake::purposePath(framePattern, purpose.toStdString(), tile, &path, error)) {
                        return false;
                    }
                    const std::string directory = std::filesystem::path(path).parent_path().string();
                    if (swept.insert(directory).second) {
                        removeStaleBakeTemps(directory);
                    }
                    if (!writeBakeTarget(run, path, target.second, control, error)) {
                        return false;
                    }
                    run.files.push_back(path);
                }
            }
            if (frame == run.firstFrame) {
                run.tileNames.push_back(QString::number(tile));
            }
            stepsDone += 1.;
        }
    }
    rollBack.armed = false;

    return true;
}

namespace {
const std::size_t kBakeSpaceDigits = 12;

struct BakeProcess {
    std::string space;
    unsigned long long started = 0;
    bool known = false;
};

const BakeProcess&
bakeProcess()
{
    static const BakeProcess process = []() {
        BakeProcess found;
        std::string boot;
        std::ifstream bootFile("/proc/sys/kernel/random/boot_id");
        std::getline(bootFile, boot);
        char link[256] = {};
        const ssize_t length = ::readlink("/proc/self/ns/pid", link, sizeof(link) - 1);
        if (boot.empty() || (length <= 0)) {
            return found;
        }
        // FNV-1a: only a tag telling namespaces apart, so a short slice of it is enough.
        std::uint64_t hash = 14695981039346656037ull;
        for (const char c : boot + "/" + std::string(link, (std::size_t)length)) {
            hash ^= (unsigned char)c;
            hash *= 1099511628211ull;
        }
        char digits[17] = {};
        std::snprintf(digits, sizeof(digits), "%016llx", (unsigned long long)hash);
        found.space.assign(digits, kBakeSpaceDigits);
        found.known = USDTexturePaint::processStartTime((long)::getpid(), &found.started);

        return found;
    }();

    return process;
}
} // anon namespace

const std::string&
USDTexturePaint::bakeProcessSpace()
{
    static const std::string empty;

    return bakeProcess().known ? bakeProcess().space : empty;
}

bool
USDTexturePaint::processStartTime(long pid,
                                  unsigned long long* ticks)
{
    if (pid <= 0) {
        return false;
    }
    std::ifstream file("/proc/" + std::to_string(pid) + "/stat");
    std::string stat;
    if (!std::getline(file, stat)) {
        return false;
    }
    // The command name before ')' may itself hold spaces and parentheses.
    const std::size_t close = stat.rfind(')');
    if (close == std::string::npos) {
        return false;
    }
    std::istringstream fields(stat.substr(close + 1));
    std::string field;
    // Field 22 of the line is the 20th after the command name.
    for (int i = 0; i < 20; ++i) {
        if (!(fields >> field)) {
            return false;
        }
    }
    if (field.empty() || (field.find_first_not_of("0123456789") != std::string::npos)) {
        return false;
    }
    try {
        *ticks = std::stoull(field);
    } catch (...) {
        return false;
    }

    return true;
}

std::string
USDTexturePaint::bakeTempPath(const std::string& path,
                              const std::string& space,
                              long pid,
                              unsigned long long started,
                              unsigned int serial)
{
    const std::filesystem::path target(path);
    std::filesystem::path temp = target;

    temp.replace_filename("." + target.stem().string() + ".baking" + std::to_string(pid) + "_" + std::to_string(started) + "_" + std::to_string(serial) + "@" + space + target.extension().string());

    return temp.string();
}

void
USDTexturePaint::removeStaleBakeTemps(const std::string& directory)
{
    const std::string& space = bakeProcessSpace();
    if (space.empty()) {
        return;
    }
    std::error_code ec;

    for (std::filesystem::directory_iterator it(directory.empty() ? std::string(".") : directory, ec), end; !ec && (it != end); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        const std::size_t at = name.rfind('@');
        const std::size_t baking = (at == std::string::npos) ? std::string::npos : name.rfind(".baking", at);
        if ((name.empty() || (name[0] != '.')) || (baking == std::string::npos) || (baking == 0)) {
            continue;
        }
        // A pid of another namespace names another process, whatever it is here.
        const std::string rest = name.substr(at + 1);
        if ((rest.compare(0, space.size(), space) != 0) || ((rest.size() > space.size()) && ((rest[space.size()] != '.') || (rest.find('.', space.size() + 1) != std::string::npos)))) {
            continue;
        }
        const std::string numbers = name.substr(baking + 7, at - baking - 7);
        const std::size_t first = numbers.find('_');
        const std::size_t second = (first == std::string::npos) ? std::string::npos : numbers.find('_', first + 1);
        if ((first == 0) || (second == std::string::npos) || (second == first + 1) || (second + 1 == numbers.size()) || (numbers.find_first_not_of("0123456789_") != std::string::npos) || (numbers.find('_', second + 1) != std::string::npos)) {
            continue;
        }
        long pid = 0;
        unsigned long long recorded = 0;
        try {
            pid = std::stol(numbers.substr(0, first));
            recorded = std::stoull(numbers.substr(first + 1, second - first - 1));
        } catch (...) {
            continue;
        }
        unsigned long long running = 0;
        if (processStartTime(pid, &running)) {
            if (running == recorded) {
                continue;
            }
        } else {
            // Only a /proc entry that is absent means the writer ended; an unreadable one (descriptor
            // exhaustion, hidepid) may still belong to a live writer, and our own pid is never gone.
            struct stat entry;
            if ((pid == (long)::getpid()) || (::stat(("/proc/" + std::to_string(pid)).c_str(), &entry) == 0) || (errno != ENOENT)) {
                continue;
            }
        }
        std::error_code removed;
        std::filesystem::remove(it->path(), removed);
    }
}

bool
USDTexturePaint::writeBakeTarget(const BakeOutputRun& run,
                                 const std::string& path,
                                 const std::shared_ptr<std::vector<float>>& rgba,
                                 const BakeControl& control,
                                 std::string* error)
{
    struct Write {
        bool ok = false;
        bool heldBySameOwner = false;
        std::string error;
    };
    const std::shared_ptr<BakeOutputFiles> files = run.undoFiles;
    const std::string key = USDTexturePaintFileQueue::claimKey(path);
    // Only a bake that can be cancelled waits for an earlier Bake Output of this node that wrote
    // path to land or go back; the synchronous one refuses to start meanwhile.
    const bool waits = bool(control.cancelled);

    for (;;) {
        // Encoding is the long part: it waits for the earlier bake rather than being redone on every try.
        std::uint64_t holder = 0;
        if (waits && USDTexturePaintFileQueue::isHeldByAnotherBake(files->bake, key, &holder) && (holder == files->owner)) {
            USDTexturePaintFileQueue::waitForSettlement(std::chrono::milliseconds(50));
            if (control.cancelled()) {
                error->clear();

                return false;
            }
            continue;
        }
        static std::atomic<unsigned int> written(0);
        const std::string temp = bakeTempPath(path, bakeProcessSpace(), (long)::getpid(), bakeProcess().started, ++written);
        std::error_code ec;
        if (!USDTexturePaintCache::writeTile(temp, run.size, *rgba, std::string(), error, true)) {
            std::filesystem::remove(temp, ec);

            return false;
        }
        if (control.cancelled && control.cancelled()) {
            std::filesystem::remove(temp, ec);
            error->clear();

            return false;
        }
        const std::shared_ptr<Write> write = std::make_shared<Write>();
        const USDTexturePaintFileTicket step = USDTexturePaintFileQueue::submit([files, path, temp, write](bool shuttingDown) {
            std::error_code moved;
            if (backUpBakeTarget(files.get(), path, &write->error, &write->heldBySameOwner)) {
                std::filesystem::rename(temp, path, moved);
                write->ok = !moved;
                if (write->ok) {
                    markBakeTargetWritten(files.get(), path);
                } else {
                    write->error = tr("%1 cannot be written: %2").arg(QString::fromStdString(path)).arg(QString::fromStdString(moved.message())).toStdString();
                }
            }
            if (!write->ok) {
                std::filesystem::remove(temp, moved);
            } else if (!shuttingDown) {
                OiioReadSupport::evictHeaders(std::vector<std::string>(1, path));
            }
        });
        // A cancelled wait leaves the temporary file to the step, which still runs in its turn.
        if (!USDTexturePaintFileQueue::wait(step, control.cancelled)) {
            error->clear();

            return false;
        }
        if (write->ok) {
            return true;
        }
        if (!write->heldBySameOwner || !waits) {
            *error = write->error;

            return false;
        }
    }
}

void
USDTexturePaint::applyBakeOutput(BakeOutputRun& run,
                                 BakeOutputState* state)
{
    KnobStringPtr record = _bakedOutput.lock();
    // Read as the bake lands rather than as it was queued: an earlier bake may have landed since.
    state->record = record ? record->getValue() : std::string();
    state->frozen.clear();
    for (const std::pair<RotoLayerPtr, U64>& entry : run.sessions) {
        setSessionFrozen(entry.first, true);
        state->frozen.push_back(entry.first);
    }
    if (record) {
        state->bakedRecord = nextBakeRecord(state->record, run.purposes, run.tileNames, run.firstFrame, run.lastFrame, run.paintOnly);
        record->setValue(state->bakedRecord);
    }
    refreshOutputModeLock();
    syncSessionViews();
}

bool
USDTexturePaint::writeBakeOutput(double time,
                                 ViewIdx view,
                                 std::vector<std::string>* files,
                                 std::shared_ptr<BakeOutputFiles>* undoFiles,
                                 BakeOutputState* state,
                                 std::string* error)
{
    files->clear();
    undoFiles->reset();
    error->clear();
    // Its completion runs on this thread, which waits here: that bake's files would never settle.
    if (_pendingBakeOutputs->load() > 0) {
        *error = tr("A queued Bake Output of this node, or an undo or redo of one, has not finished yet.").toStdString();

        return false;
    }
    BakeOutputRun run;
    if (!prepareBakeOutput(time, view, &run, error)) {
        return false;
    }
    // Nothing changes the sessions while this thread waits for the bake.
    snapshotBakeOutput(&run, false);
    bool ok = false;
    // Live textures render on threads of their own and never on the main thread, which waits here.
    std::thread worker([&]() {
        ok = runBakeOutput(run, BakeControl(), error);
    });
    worker.join();
    if (!ok) {
        if (error->empty()) {
            *error = tr("The painted texture could not be baked.").toStdString();
        }

        return false;
    }
    *files = run.files;
    *undoFiles = run.undoFiles;
    settleBakeOutputFiles(*run.undoFiles);
    applyBakeOutput(run, state);

    return true;
} // USDTexturePaint::writeBakeOutput

void
USDTexturePaint::restoreBakeOutputState(const BakeOutputState& state)
{
    for (const RotoLayerWPtr& weak : state.frozen) {
        RotoLayerPtr session = weak.lock();
        if (session) {
            setSessionFrozen(session, false);
        }
    }
    KnobStringPtr record = _bakedOutput.lock();
    if (record) {
        record->setValue(state.record);
    }
    // Tiles composed over the undone bake's files must not be used again, whatever their key;
    // the next tile built deletes them.
    ++*_tileEpoch;
    refreshOutputModeLock();
    syncSessionViews();
}

void
USDTexturePaint::reapplyBakeOutputState(const BakeOutputState& state)
{
    for (const RotoLayerWPtr& weak : state.frozen) {
        RotoLayerPtr session = weak.lock();
        if (session) {
            setSessionFrozen(session, true);
        }
    }
    KnobStringPtr record = _bakedOutput.lock();
    if (record) {
        record->setValue(state.bakedRecord);
    }
    ++*_tileEpoch;
    refreshOutputModeLock();
    syncSessionViews();
}

void
USDTexturePaint::syncStrokeLifetimes()
{
    const RotoCurveContextPtr context = getNode()->getCurveContext();

    if (context) {
        context->setIgnoreItemLifetimes(getTextureMode() != eTextureModeAnimated);
    }
}

UndoCommandPtr
USDTexturePaint::bakeOutput(double time,
                            ViewIdx view,
                            std::vector<std::string>* files,
                            std::string* error)
{
    std::shared_ptr<BakeOutputFiles> undoFiles;
    BakeOutputState state;

    if (!writeBakeOutput(time, view, files, &undoFiles, &state, error)) {
        return UndoCommandPtr();
    }

    return std::make_shared<USDTexturePaintBakeOutputUndoCommand>(getNode(), state, undoFiles);
}

namespace {
// A rename, or a copy and delete where the two paths are on different file systems.
bool
moveFile(const std::string& from,
         const std::string& to,
         std::error_code& ec)
{
    ec.clear();
    std::filesystem::rename(from, to, ec);
    if (ec == std::errc::cross_device_link) {
        ec.clear();
        if (std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec)) {
            std::filesystem::remove(from, ec);
        }
    }

    return !ec;
}

// Makes to hold what from holds: a hard link, or a copy where the file system has none. Fails
// when to exists, since it may be the only copy of what a target held before a bake.
bool
keepFile(const std::string& from,
         const std::string& to,
         std::error_code& ec)
{
    ec.clear();
    if (std::filesystem::exists(std::filesystem::symlink_status(to, ec))) {
        ec = std::make_error_code(std::errc::file_exists);

        return false;
    }
    ec.clear();
    std::filesystem::create_hard_link(from, to, ec);
    if (ec && (ec != std::errc::file_exists)) {
        ec.clear();
        std::filesystem::copy_file(from, to, std::filesystem::copy_options::none, ec);
    }

    return !ec;
}

// The file moves of one swap, so that a failure part way through can put back what moved.
class SwapJournal {
public:
    bool move(const std::string& from,
              const std::string& to,
              std::string* error)
    {
        std::error_code ec;
        if (!moveFile(from, to, ec)) {
            *error = QCoreApplication::translate("USDTexturePaint", "%1 cannot be moved to %2: %3").arg(QString::fromStdString(from)).arg(QString::fromStdString(to)).arg(QString::fromStdString(ec.message())).toStdString();

            return false;
        }
        _steps.push_back(Step { from, to, false });

        return true;
    }

    bool keep(const std::string& from,
              const std::string& to,
              std::string* error)
    {
        std::error_code ec;
        if (!keepFile(from, to, ec)) {
            *error = QCoreApplication::translate("USDTexturePaint", "%1 cannot be kept to undo the bake: %2").arg(QString::fromStdString(from)).arg(QString::fromStdString(ec.message())).toStdString();

            return false;
        }
        _steps.push_back(Step { from, to, true });

        return true;
    }

    void revert()
    {
        for (std::vector<Step>::reverse_iterator it = _steps.rbegin(); it != _steps.rend(); ++it) {
            std::error_code ec;
            if (it->kept) {
                std::filesystem::remove(it->to, ec);
            } else {
                moveFile(it->to, it->from, ec);
            }
        }
        _steps.clear();
    }

private:
    struct Step {
        std::string from;
        std::string to;
        bool kept;
    };
    std::vector<Step> _steps;
};

void
evictBakeTargets(const USDTexturePaint::BakeOutputFiles& files)
{
    std::vector<std::string> paths;

    for (const USDTexturePaint::BakeOutputFiles::Entry& entry : files.entries) {
        paths.push_back(entry.target);
    }
    OiioReadSupport::evictHeaders(paths);
}
} // anon namespace

USDTexturePaint::BakeOutputFiles::FileIdentity
USDTexturePaint::BakeOutputFiles::FileIdentity::of(const std::string& path)
{
    FileIdentity identity;
    struct stat info;

    if (::stat(path.c_str(), &info) != 0) {
        return identity;
    }
    identity.device = (std::uint64_t)info.st_dev;
    identity.inode = (std::uint64_t)info.st_ino;
    identity.size = (std::int64_t)info.st_size;
    identity.mtimeSeconds = (std::int64_t)info.st_mtim.tv_sec;
    identity.mtimeNanoseconds = (std::int64_t)info.st_mtim.tv_nsec;
    identity.known = true;

    return identity;
}

bool
USDTexturePaint::backUpBakeTarget(BakeOutputFiles* files,
                                  const std::string& target,
                                  std::string* error,
                                  bool* heldBySameOwner)
{
    if (heldBySameOwner) {
        *heldBySameOwner = false;
    }
    const std::string key = USDTexturePaintFileQueue::claimKey(target);
    if (files->targets.count(key)) {
        return true;
    }
    if (files->token.empty()) {
        static std::atomic<unsigned int> bakes(0);
        files->token = std::to_string((long)::getpid()) + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + std::to_string(++bakes);
    }
    if (files->bake == 0) {
        files->bake = USDTexturePaintFileQueue::newId();
    }
    std::uint64_t holder = 0;
    const USDTexturePaintFileQueue::ClaimResultEnum claim = USDTexturePaintFileQueue::claim(files->bake, files->owner, key, &holder);
    if (claim == USDTexturePaintFileQueue::eClaimResultHeldBySameOwner) {
        if (heldBySameOwner) {
            *heldBySameOwner = true;
        }
        *error = tr("%1 is still held by an earlier Bake Output of this node.").arg(QString::fromStdString(target)).toStdString();

        return false;
    }
    if (claim == USDTexturePaintFileQueue::eClaimResultHeldByAnotherOwner) {
        const std::string name = USDTexturePaintFileQueue::getOwnerName(holder);
        *error = tr("%1 is being baked by %2, whose Bake Output has not finished; bake again once it has.").arg(QString::fromStdString(target)).arg(name.empty() ? tr("another node") : QString::fromStdString(name)).toStdString();

        return false;
    }
    // Claimed, so settled with the others whether or not the backup is made.
    files->targets.insert(key);
    const std::filesystem::path path(target);
    // Beside the target, on its file system, so that every swap is a rename.
    const std::filesystem::path directory = path.parent_path() / ".usdtexturepaint-undo" / files->token;
    std::error_code ec;
    // Another bake's discard deletes the shared parent once it looks empty, which can fall
    // between the parent's creation and the token directory's.
    for (int attempt = 0; attempt < 3; ++attempt) {
        std::filesystem::create_directories(directory, ec);
        if (!ec) {
            break;
        }
    }
    if (ec) {
        *error = tr("%1 cannot be kept to undo the bake: %2").arg(QString::fromStdString(directory.string())).arg(QString::fromStdString(ec.message())).toStdString();

        return false;
    }
    files->directories.insert(directory.string());
    BakeOutputFiles::Entry entry;
    const std::string name = path.filename().string();
    const std::string index = std::to_string(files->entries.size());
    entry.target = target;
    entry.key = key;
    entry.backup = (directory / ("b" + index + "_" + name)).string();
    entry.stash = (directory / ("s" + index + "_" + name)).string();
    if (std::filesystem::is_regular_file(path, ec)) {
        if (!keepFile(target, entry.backup, ec)) {
            *error = tr("%1 cannot be kept to undo the bake: %2").arg(QString::fromStdString(target)).arg(QString::fromStdString(ec.message())).toStdString();

            return false;
        }
        entry.hasBackup = true;
    }
    files->entries.push_back(entry);

    return true;
}

void
USDTexturePaint::markBakeTargetWritten(BakeOutputFiles* files,
                                       const std::string& target)
{
    const std::string key = USDTexturePaintFileQueue::claimKey(target);
    for (BakeOutputFiles::Entry& entry : files->entries) {
        if (entry.key == key) {
            entry.wrote = true;
            entry.written = BakeOutputFiles::FileIdentity::of(entry.target);

            return;
        }
    }
}

void
USDTexturePaint::sealBakeOutputFiles(BakeOutputFiles* files)
{
    for (BakeOutputFiles::Entry& entry : files->entries) {
        if (entry.wrote) {
            entry.written = BakeOutputFiles::FileIdentity::of(entry.target);
        }
    }
    files->undone = false;
}

void
USDTexturePaint::rollBackBakeOutputFiles(BakeOutputFiles* files,
                                         bool evict,
                                         std::vector<std::string>* kept)
{
    // Directories holding a backup that could not leave them, which may be all that is left of
    // what a target held before the bake.
    std::set<std::string> holding;
    for (std::vector<BakeOutputFiles::Entry>::reverse_iterator it = files->entries.rbegin(); it != files->entries.rend(); ++it) {
        std::error_code ec;
        if (!it->wrote) {
            // Its backup, if any, is a link to what the target still holds, deleted with its directory.
            continue;
        }
        if (BakeOutputFiles::FileIdentity::of(it->target) != it->written) {
            // Written by someone else since; with no undo step to bring it back, what the target
            // held before the bake is the user's to recover.
            if (it->hasBackup) {
                std::string keptPath = it->target + ".pre-bake";
                for (int n = 1; std::filesystem::exists(std::filesystem::symlink_status(keptPath, ec)); ++n) {
                    keptPath = it->target + ".pre-bake." + std::to_string(n);
                }
                if (!moveFile(it->backup, keptPath, ec)) {
                    keptPath = it->backup;
                    holding.insert(std::filesystem::path(it->backup).parent_path().string());
                }
                if (kept) {
                    kept->push_back(keptPath);
                }
            }
            continue;
        }
        if (it->hasBackup) {
            if (!moveFile(it->backup, it->target, ec)) {
                holding.insert(std::filesystem::path(it->backup).parent_path().string());
                if (kept) {
                    kept->push_back(it->backup);
                }
            }
        } else {
            std::filesystem::remove(it->target, ec);
        }
    }
    if (evict) {
        evictBakeTargets(*files);
    }
    BakeOutputFiles discarded;
    for (const std::string& directory : files->directories) {
        if (!holding.count(directory)) {
            discarded.directories.insert(directory);
        }
    }
    discardBakeOutputFiles(discarded);
    files->entries.clear();
    files->targets.clear();
    files->directories.clear();
}

void
USDTexturePaint::settleBakeOutputFiles(const BakeOutputFiles& files)
{
    USDTexturePaintFileQueue::settle(files.bake);
}

namespace {
void
reportKeptOriginals(const std::weak_ptr<USDTexturePaint>& node,
                    const std::vector<std::string>& kept)
{
    QStringList paths;
    for (const std::string& path : kept) {
        paths.push_back(QString::fromStdString(path));
    }
    const QString message = QCoreApplication::translate("USDTexturePaint", "A Bake Output that did not finish could not put back every file it replaced; what they held before the bake is kept as %1.").arg(paths.join(QString::fromUtf8(", ")));
    if (appPTR) {
        appPTR->writeToErrorLog_mt_safe(QString::fromUtf8("USDTexturePaint"), QDateTime::currentDateTime(), message);
    }
    QCoreApplication* app = QCoreApplication::instance();
    if (!app || node.expired()) {
        return;
    }
    QMetaObject::invokeMethod(app, [node, message]() {
        const std::shared_ptr<USDTexturePaint> self = node.lock();
        if (self) {
            self->setPersistentMessage(eMessageTypeWarning, message.toStdString());
        } }, Qt::QueuedConnection);
}
} // anon namespace

USDTexturePaintFileTicket
USDTexturePaint::enqueueBakeOutputRollback(const std::shared_ptr<BakeOutputFiles>& files,
                                           const std::shared_ptr<std::atomic<std::uint64_t>>& epoch,
                                           const std::weak_ptr<USDTexturePaint>& node)
{
    if (!files) {
        return USDTexturePaintFileTicket();
    }

    // Thousands of files for an Animated output, maybe on a network file system: never on the
    // main thread. What the bake wrote is only known on the queue, after its last write.
    return USDTexturePaintFileQueue::submit([files, epoch, node](bool shuttingDown) {
        if (files->entries.empty()) {
            settleBakeOutputFiles(*files);

            return;
        }
        if (epoch) {
            ++*epoch;
        }
        std::vector<std::string> kept;
        // The header cache is a static that may be gone by then, and of no use once shutting down.
        rollBackBakeOutputFiles(files.get(), !shuttingDown, &kept);
        settleBakeOutputFiles(*files);
        // Tiles composed while the files were going back may have read the bake's.
        if (epoch) {
            ++*epoch;
        }
        if (!kept.empty()) {
            reportKeptOriginals(shuttingDown ? std::weak_ptr<USDTexturePaint>() : node, kept);
        }
    });
}

bool
USDTexturePaint::swapBakeOutputFiles(BakeOutputFiles* files,
                                     bool undo,
                                     std::string* error,
                                     bool evict)
{
    // An undo that failed leaves the files baked while the undo stack has moved on: the redo that
    // follows must not back up the baked file over the original's backup.
    if (files->undone == undo) {
        return true;
    }
    if (files->discarded) {
        *error = tr("The files kept to undo or redo the bake are gone.").toStdString();

        return false;
    }
    for (const BakeOutputFiles::Entry& entry : files->entries) {
        std::uint64_t holder = 0;
        if (USDTexturePaintFileQueue::isHeldByAnotherBake(files->bake, entry.key, &holder)) {
            const std::string name = USDTexturePaintFileQueue::getOwnerName(holder);
            *error = tr("%1 is being baked by %2, whose Bake Output has not finished, so the bake cannot be undone or redone now.").arg(QString::fromStdString(entry.target)).arg(name.empty() ? tr("another node") : QString::fromStdString(name)).toStdString();

            return false;
        }
    }
    if (undo) {
        // The bake's own files only: a later bake, or anything else, may have written the targets
        // since, and moving those away would lose them.
        for (const BakeOutputFiles::Entry& entry : files->entries) {
            const BakeOutputFiles::FileIdentity current = BakeOutputFiles::FileIdentity::of(entry.target);
            if (current.known && (current != entry.written)) {
                *error = tr("%1 was written again after the bake, so the bake cannot be undone.").arg(QString::fromStdString(entry.target)).toStdString();

                return false;
            }
        }
    }
    SwapJournal journal;
    std::vector<bool> backedUp(files->entries.size());

    for (std::size_t i = 0; i < files->entries.size(); ++i) {
        const BakeOutputFiles::Entry& entry = files->entries[i];
        std::error_code ec;
        const bool targetExists = std::filesystem::is_regular_file(entry.target, ec);
        bool ok = true;
        if (undo) {
            backedUp[i] = entry.hasBackup;
            if (!targetExists) {
                *error = tr("%1 is missing, so the bake cannot be undone.").arg(QString::fromStdString(entry.target)).toStdString();
                ok = false;
            } else if (entry.hasBackup) {
                // A link first, then a rename over the target: the target never goes missing.
                ok = journal.keep(entry.target, entry.stash, error) && journal.move(entry.backup, entry.target, error);
            } else {
                ok = journal.move(entry.target, entry.stash, error);
            }
        } else {
            backedUp[i] = targetExists;
            if (targetExists) {
                ok = journal.keep(entry.target, entry.backup, error) && journal.move(entry.stash, entry.target, error);
            } else {
                ok = journal.move(entry.stash, entry.target, error);
            }
        }
        if (!ok) {
            journal.revert();
            if (evict) {
                evictBakeTargets(*files);
            }

            return false;
        }
    }
    for (std::size_t i = 0; i < files->entries.size(); ++i) {
        files->entries[i].hasBackup = backedUp[i];
    }
    files->undone = undo;
    if (!undo) {
        // Where the file system copies instead of linking, the redone file is a new one.
        sealBakeOutputFiles(files);
    }
    if (evict) {
        evictBakeTargets(*files);
    }

    return true;
}

void
USDTexturePaint::discardBakeOutputFiles(const BakeOutputFiles& files)
{
    for (const std::string& directory : files.directories) {
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
        // Only removed once no other bake's backups are in it.
        std::filesystem::remove(std::filesystem::path(directory).parent_path(), ec);
    }
}

namespace {
std::atomic<bool>&
failReverseSwapsForTesting()
{
    static std::atomic<bool> fail(false);

    return fail;
}

enum SwapCheckEnum {
    eSwapCheckPending,
    eSwapCheckGo,
    // The bake is applied, or not, as the swap asks already.
    eSwapCheckNothingToDo,
    eSwapCheckRefused,
};

enum SwapPhaseEnum {
    eSwapPhaseArmed,
    eSwapPhaseRan,
    eSwapPhaseDropped,
};

struct BakeOutputSwap {
    std::mutex mutex;
    std::condition_variable checked;
    // Main thread.
    SwapCheckEnum check = eSwapCheckPending;
    std::atomic<int> phase { eSwapPhaseArmed };
    // Written by the check, then by the file step, each before the baker reads them.
    bool ok = false;
    std::string failure;
};
} // anon namespace

void
USDTexturePaint::setFailReverseSwapsForTesting(bool fail)
{
    failReverseSwapsForTesting() = fail;
}

bool
USDTexturePaint::enqueueBakeOutputSwap(const std::shared_ptr<BakeOutputFiles>& files,
                                       const BakeOutputState& state,
                                       bool undo,
                                       const std::shared_ptr<bool>& applied)
{
    if (!files || !applied) {
        return false;
    }
    USDTexturePaintFileQueue::setOwnerName(_bakeOwnerId, getNode()->getFullyQualifiedName());
    const std::shared_ptr<BakeOutputSwap> swap = std::make_shared<BakeOutputSwap>();
    // The completion owns the swap: one that never runs leaves the files as they were, the file
    // step skipping when it has not begun and its reverse following it when it has.
    struct Owner {
        std::shared_ptr<BakeOutputFiles> files;
        std::shared_ptr<BakeOutputSwap> swap;
        std::shared_ptr<std::atomic<int>> pending;
        std::weak_ptr<USDTexturePaint> node;
        BakeOutputState state;
        std::shared_ptr<bool> applied;
        bool undo = false;
        bool landed = false;
        ~Owner()
        {
            if (!landed) {
                int armed = eSwapPhaseArmed;
                if (!swap->phase.compare_exchange_strong(armed, eSwapPhaseDropped)) {
                    const std::shared_ptr<BakeOutputFiles> moved = files;
                    const std::shared_ptr<BakeOutputSwap> ran = swap;
                    const std::weak_ptr<USDTexturePaint> weak = node;
                    const BakeOutputState kept = state;
                    const std::shared_ptr<bool> flag = applied;
                    const bool swapped = undo;
                    (void)USDTexturePaintFileQueue::submit([moved, ran, weak, kept, flag, swapped](bool shuttingDown) {
                        if (!ran->ok) {
                            return;
                        }
                        std::string failure;
                        if (failReverseSwapsForTesting().load()) {
                            failure = "the reverse swap was made to fail";
                        } else if (swapBakeOutputFiles(moved.get(), !swapped, &failure, !shuttingDown)) {
                            return;
                        }
                        QCoreApplication* app = QCoreApplication::instance();
                        if (shuttingDown || !app) {
                            return;
                        }
                        // The files stay as the swap left them: the node follows them, on the thread its state lives on.
                        QMetaObject::invokeMethod(app, [weak, kept, flag, swapped, failure]() {
                            const std::shared_ptr<USDTexturePaint> self = weak.lock();
                            if (!self) {
                                return;
                            }
                            const KnobStringPtr record = self->_bakedOutput.lock();
                            const std::string current = record ? record->getValue() : std::string();
                            const bool followed = (*flag == swapped) && (current == (swapped ? kept.bakedRecord : kept.record));
                            if (followed) {
                                *flag = !swapped;
                                if (swapped) {
                                    self->restoreBakeOutputState(kept);
                                } else {
                                    self->reapplyBakeOutputState(kept);
                                }
                            }
                            QString message;
                            if (!followed) {
                                message = swapped ? USDTexturePaint::tr("An undo of Bake Output stopped after moving its files, which could not be moved back (%1).") : USDTexturePaint::tr("A redo of Bake Output stopped after moving its files, which could not be moved back (%1).");
                            } else if (swapped) {
                                message = USDTexturePaint::tr("An undo of Bake Output stopped after moving its files, which could not be moved back (%1): the bake stays undone, as its files are.");
                            } else {
                                message = USDTexturePaint::tr("A redo of Bake Output stopped after moving its files, which could not be moved back (%1): the bake stays redone, as its files are.");
                            }
                            self->setPersistentMessage(eMessageTypeError, message.arg(QString::fromStdString(failure)).toStdString()); }, Qt::QueuedConnection);
                    });
                }
            }
            --*pending;
        }
    };
    const std::weak_ptr<USDTexturePaint> weak = weakSelf();
    std::shared_ptr<Owner> owner = std::make_shared<Owner>();
    owner->files = files;
    owner->swap = swap;
    owner->pending = _pendingBakeOutputs;
    owner->node = weak;
    owner->state = state;
    owner->applied = applied;
    owner->undo = undo;
    ++*_pendingBakeOutputs;

    USDTexturePaintBaker::Bake bake;
    bake.label = undo ? tr("Undoing Bake Output") : tr("Redoing Bake Output");
    bake.work = [weak, files, state, undo, applied, swap](USDTexturePaintBaker::Context& context) -> bool {
        QCoreApplication* app = QCoreApplication::instance();
        if (!app) {
            return false;
        }
        // Posted after the completions of every bake that ran before this one, so the main thread
        // sees the record as they left it; the record is read there, never on this thread.
        QMetaObject::invokeMethod(app, [weak, state, undo, applied, swap]() {
            SwapCheckEnum check = eSwapCheckRefused;
            const std::shared_ptr<USDTexturePaint> self = weak.lock();
            if (self) {
                const KnobStringPtr record = self->_bakedOutput.lock();
                const std::string current = record ? record->getValue() : std::string();
                if (*applied != undo) {
                    check = eSwapCheckNothingToDo;
                } else if (current != (undo ? state.bakedRecord : state.record)) {
                    swap->failure = (undo ? tr("A later Bake Output of this node has landed since this bake, so it cannot be undone.") : tr("A later Bake Output of this node has landed since this bake was undone, so it cannot be redone.")).toStdString();
                } else {
                    check = eSwapCheckGo;
                }
            }
            std::lock_guard<std::mutex> lock(swap->mutex);
            swap->check = check;
            swap->checked.notify_all(); }, Qt::QueuedConnection);
        {
            // Holds this baker, and every bake queued behind it, until the main loop runs the check.
            std::unique_lock<std::mutex> lock(swap->mutex);
            while (swap->check == eSwapCheckPending) {
                if (context.cancelled()) {
                    return false;
                }
                swap->checked.wait_for(lock, std::chrono::milliseconds(20));
            }
            if (swap->check != eSwapCheckGo) {
                return swap->check == eSwapCheckNothingToDo;
            }
        }
        const USDTexturePaintFileTicket step = USDTexturePaintFileQueue::submit([files, undo, swap](bool shuttingDown) {
            int armed = eSwapPhaseArmed;
            if (!swap->phase.compare_exchange_strong(armed, eSwapPhaseRan)) {
                return;
            }
            swap->ok = swapBakeOutputFiles(files.get(), undo, &swap->failure, !shuttingDown);
        });

        return USDTexturePaintFileQueue::wait(step, [&context]() { return context.cancelled(); }) && swap->ok;
    };
    bake.completion = [weak, state, undo, applied, swap, owner](bool ok) {
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (!self) {
            return;
        }
        if (!ok) {
            self->setPersistentMessage(eMessageTypeError, swap->failure.empty() ? tr("The files of the bake could not be swapped.").toStdString() : swap->failure);

            return;
        }
        owner->landed = true;
        if (swap->check == eSwapCheckNothingToDo) {
            return;
        }
        *applied = !undo;
        if (undo) {
            self->restoreBakeOutputState(state);
        } else {
            self->reapplyBakeOutputState(state);
        }
    };
    if (!getBaker()->enqueue(bake)) {
        setPersistentMessage(eMessageTypeError, tr("The files of the bake could not be swapped: the node no longer bakes.").toStdString());

        return false;
    }

    return true;
}

void
USDTexturePaint::enqueueBakeOutputDiscard(const std::shared_ptr<BakeOutputFiles>& files)
{
    if (!files) {
        return;
    }
    USDTexturePaintFileQueue::submit([files](bool /*shuttingDown*/) {
        files->discarded = true;
        discardBakeOutputFiles(*files);
    });
}

namespace {
// Whether every one of paths holds a cached tile of size; *note receives the first one's note.
bool
tilesCached(const std::vector<std::string>& paths,
            int size,
            std::string* note)
{
    note->clear();
    for (std::size_t i = 0; i < paths.size(); ++i) {
        std::string fileNote;
        if (!USDTexturePaintCache::readTileNote(paths[i], size, &fileNote)) {
            note->clear();

            return false;
        }
        if (i == 0) {
            *note = fileNote;
        }
    }

    return true;
}

// The abort state of the render running on the calling thread, null outside one.
AbortableRenderInfoPtr
callerAbortInfo(const EffectInstance& effect)
{
    const ParallelRenderArgsPtr frameArgs = effect.getFrameArgs();

    return frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
}
} // anon namespace

void
USDTexturePaint::removeUnusedTiles(const std::string& directory)
{
    const std::map<U64, std::vector<std::string>> tiles = USDTexturePaintCache::listTiles(directory);
    std::vector<U64> keys;
    std::vector<std::string> paths;
    {
        std::lock_guard<std::mutex> lock(_tilesMutex);
        std::set<U64> keep;
        for (const std::pair<const int, U64>& live : _liveTileKeys) {
            keep.insert(live.second);
        }
        for (const std::pair<const U64, int>& reader : _tileReaders) {
            keep.insert(reader.first);
        }
        for (const std::pair<const std::string, std::shared_ptr<TileBuild>>& build : _tileBuilds) {
            keep.insert(build.second->key);
        }
        for (const std::pair<const U64, std::vector<std::string>>& entry : tiles) {
            if (keep.count(entry.first) || _pruningKeys.count(entry.first)) {
                continue;
            }
            _pruningKeys.insert(entry.first);
            keys.push_back(entry.first);
            paths.insert(paths.end(), entry.second.begin(), entry.second.end());
        }
    }
    if (keys.empty()) {
        return;
    }
    USDTexturePaintCache::removeTiles(paths);
    {
        std::lock_guard<std::mutex> lock(_tilesMutex);
        for (U64 key : keys) {
            _pruningKeys.erase(key);
        }
    }
    _tileBuilt.notify_all();
}

bool
USDTexturePaint::ensureTiles(double time,
                             ViewIdx view,
                             int tile,
                             const std::list<ImageLayerDesc>& planes,
                             std::vector<std::string>* paths,
                             std::string* note,
                             std::string* error,
                             const std::function<bool()>& cancel,
                             std::shared_ptr<void>* lease,
                             const std::vector<RotoLayerPtr>* only,
                             const RotoLayer* stopAt)
{
    const int size = getTileResolution();
    const bool animated = getTextureMode() == eTextureModeAnimated;
    time = getTextureTime(time);
    syncStrokeLifetimes();
    const std::string frame = animated ? QString::number(time, 'g', 12).toStdString() : std::string();
    std::string directory;
    if (!getTileDirectory(&directory, error)) {
        return false;
    }
    // A scene file reader's hash holds the stamps of the files it brings in only once its scene
    // has been evaluated; before that it is a digest unique to the session. Keyed by that, the
    // tiles composed on a first render would never be found again.
    const EffectInstancePtr input = getInput(0);
    if (input) {
        ScenePayload scene;
        std::string ignored;
        (void)input->evaluateScene(EffectInstance::EvaluateSceneArgs(time, view), &scene, &ignored);
    }
    bool narrowed = false;
    const U64 key = getTileCacheKey(time, view, only, &narrowed, stopAt);
    // The tiles under a Direct session on top are those render() shows, its texels laid over them.
    bool shown = !narrowed;
    if (!shown && !only && stopAt) {
        const std::vector<RotoLayerPtr> all = getLaidSessions(nullptr, nullptr);
        shown = !all.empty() && (all.back().get() == stopAt);
    }

    paths->clear();
    note->clear();
    for (const ImageLayerDesc& plane : planes) {
        const std::string name = plane.isColorLayer() ? std::string("rgba") : plane.getLayerID();
        paths->push_back(USDTexturePaintCache::tilePath(directory, key, frame, name, tile));
    }

    {
        std::unique_lock<std::mutex> lock(_tilesMutex);
        ++_tileReaders[key];
        // Other tiles of fewer sessions than there are are a bake's alone, kept by its lease.
        if (shown) {
            _liveTileKeys[view.value()] = key;
        }
        // A prune that took the key for unused before this reader came is deleting its files:
        // they are built again once it is done, never read while they vanish.
        while (_pruningKeys.count(key)) {
            _tileBuilt.wait(lock);
        }
    }
    const std::shared_ptr<void> hold(nullptr, [this, key](void*) {
        std::lock_guard<std::mutex> lock(_tilesMutex);
        std::map<U64, int>::iterator it = _tileReaders.find(key);
        if ((it != _tileReaders.end()) && (--it->second <= 0)) {
            _tileReaders.erase(it);
        }
    });

    // Pool threads have no render state of their own, so the caller's abort is read through its
    // AbortableRenderInfo there rather than through aborted().
    const AbortableRenderInfoPtr parentAbort = callerAbortInfo(*this);
    const std::thread::id caller = std::this_thread::get_id();
    const std::function<bool()> cancelled = [this, cancel, parentAbort, caller]() -> bool {
        if (cancel && cancel()) {
            return true;
        }
        if (parentAbort && parentAbort->isAborted()) {
            return true;
        }

        return (std::this_thread::get_id() == caller) && aborted();
    };

    const std::string id = std::to_string(key) + "_" + frame + "_" + std::to_string(tile);
    for (;;) {
        if (tilesCached(*paths, size, note)) {
            if (lease) {
                *lease = hold;
            }

            return true;
        }
        std::shared_ptr<TileBuild> build;
        {
            std::unique_lock<std::mutex> lock(_tilesMutex);
            std::map<std::string, std::shared_ptr<TileBuild>>::iterator it = _tileBuilds.find(id);
            if (it != _tileBuilds.end()) {
                const std::shared_ptr<TileBuild> other = it->second;
                while (!other->done) {
                    if (cancelled()) {
                        error->clear();

                        return false;
                    }
                    _tileBuilt.wait_for(lock, std::chrono::milliseconds(20));
                }
                if (!other->ok && !other->error.empty()) {
                    *error = other->error;

                    return false;
                }
                // Built, or abandoned by an aborted render: either way this request looks again.
                continue;
            }
            build = std::make_shared<TileBuild>();
            build->key = key;
            _tileBuilds[id] = build;
        }

        const bool ok = buildTiles(time, view, tile, planes, *paths, note, error, cancelled, only, stopAt);
        {
            std::lock_guard<std::mutex> lock(_tilesMutex);
            build->done = true;
            build->ok = ok;
            build->error = ok ? std::string() : *error;
            _tileBuilds.erase(id);
        }
        _tileBuilt.notify_all();
        if (ok) {
            removeUnusedTiles(directory);
        }
        if (ok && lease) {
            *lease = hold;
        }

        return ok;
    }
} // USDTexturePaint::ensureTiles

bool
USDTexturePaint::buildTiles(double time,
                            ViewIdx view,
                            int tile,
                            const std::list<ImageLayerDesc>& planes,
                            const std::vector<std::string>& paths,
                            std::string* note,
                            std::string* error,
                            const std::function<bool()>& cancelled,
                            const std::vector<RotoLayerPtr>* only,
                            const RotoLayer* stopAt)
{
    const int size = getTileResolution();
    AppInstancePtr app = getApp();

    note->clear();
    if (!checkOutputModeMatchesBake(error)) {
        return false;
    }
    const bool paintOnly = getOutputMode() == eOutputModePaintOnly;

    // A base file deleted or unreadable since the bake is an error rather than the constant
    // colour, which would paint over a look other than the one painted against.
    std::vector<std::string> basePaths;
    QStringList resampled;
    for (const ImageLayerDesc& plane : planes) {
        const std::string purpose = planePurpose(plane);
        const std::string output = getBakedOutputPath(purpose, tile, time);
        const std::string basePath = (output.empty() && !paintOnly) ? getBakedInputPath(purpose, tile, time) : output;
        basePaths.push_back(basePath);
        if (basePath.empty()) {
            continue;
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(basePath, ec)) {
            *error = (output.empty() ? tr("The baked input %1 is missing: bake the inputs again.")
                                     : tr("The baked output %1 is missing: undo the bake or bake the output again."))
                         .arg(QString::fromStdString(basePath))
                         .toStdString();

            return false;
        }
        std::string headerError;
        const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(basePath, &headerError, FilePin::eDisk);
        if (!header || header->subimages.empty()) {
            *error = tr("The baked input %1 cannot be read: %2").arg(QString::fromStdString(basePath)).arg(QString::fromStdString(headerError)).toStdString();

            return false;
        }
        const OIIO::ImageSpec& spec = header->subimages.front();
        if ((spec.width != size) || (spec.height != size)) {
            resampled.push_back(tr("%1 is %2x%3").arg(QString::fromStdString(basePath)).arg(spec.width).arg(spec.height));
        }
    }

    const ImageLayerDesc painted = getPaintedPlane(time, view);
    const auto paints = [&painted](const ImageLayerDesc& plane) -> bool {
        return (plane.isColorLayer() && painted.isColorLayer()) || (plane.getLayerID() == painted.getLayerID());
    };
    const std::vector<RotoLayerPtr> laid = getLaidSessions(only, nullptr, stopAt);
    if (!laid.empty() && (getSessionPaintModel(laid.back()) == ePaintModelDirect)) {
        // The tiles under a Direct session keep their key while it is painted, so only its texels
        // are laid again.
        const RotoLayerPtr direct = laid.back();
        const RectI whole(0, 0, size, size);
        std::vector<std::string> below;
        std::shared_ptr<void> lease;
        if (!ensureTiles(time, view, tile, planes, &below, note, error, cancelled, &lease, only, direct.get())) {
            return false;
        }
        std::size_t planeIndex = 0;
        for (const ImageLayerDesc& plane : planes) {
            std::vector<float> rgba;
            if (!USDTexturePaintCache::readTile(below[planeIndex], whole, &rgba, error)) {
                return false;
            }
            if (paints(plane) && !layDirectPaint(direct, only, time, view, tile, whole, &rgba, cancelled, error)) {
                return false;
            }
            if (!USDTexturePaintCache::writeTile(paths[planeIndex], size, rgba, *note, error)) {
                return false;
            }
            ++planeIndex;
        }

        return true;
    }

    InputScene scene;
    EffectInstancePtr input = getInput(0);
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    if (!openInputScene(input, time, view, fps, &scene, error)) {
        return false;
    }
    USDTexturePaintCache::TileArgs args;
    args.udimTile = tile;
    args.size = size;
    args.paintOnly = paintOnly;
    args.cancelled = cancelled;
    if (scene.stage) {
        args.stage = scene.stage;
        args.time = scene.time;
        KnobStringPtr uvPrimvar = _uvPrimvar.lock();
        const std::string primvar = uvPrimvar ? uvPrimvar->getValue() : std::string();
        args.stName = PXR_NS::TfToken(primvar.empty() ? std::string("st") : primvar);
        if (!USDTexturePaintCache::matchedMeshes(args.stage, _primPattern.getExpression(), args.stName, &args.meshes, error)) {
            return false;
        }
    }

    std::vector<std::pair<RotoLayerPtr, NodePtr>> sessions;
    for (const RotoLayerPtr& session : laid) {
        if (getSessionPaintModel(session) == ePaintModelDirect) {
            sessions.push_back(std::make_pair(session, NodePtr()));
            continue;
        }
        NodePtr viewNode = findSessionView(session.get());
        if (!viewNode) {
            *error = tr("The session %1 has no view to paint over.").arg(QString::fromUtf8(session->getScriptName().c_str())).toStdString();

            return false;
        }
        sessions.push_back(std::make_pair(session, viewNode));
    }

    const AbortableRenderInfoPtr parentAbort = callerAbortInfo(*this);
    bool overlapsFound = false;
    std::size_t index = 0;
    for (const ImageLayerDesc& plane : planes) {
        const std::string& path = paths[index++];
        std::vector<USDTexturePaintCache::PaintSession> layered;
        if (paints(plane)) {
            for (const std::pair<RotoLayerPtr, NodePtr>& session : sessions) {
                USDTexturePaintCache::PaintSession entry;
                (void)getSessionCamera(session.first, &entry.camera);
                const RotoLayerPtr layer = session.first;
                const NodePtr viewNode = session.second;
                if (!viewNode) {
                    entry.layDirect = [this, layer, only, time, view, tile, size, cancelled](std::vector<float>* rgba, std::string* layError) -> bool {
                        return layDirectPaint(layer, only, time, view, tile, RectI(0, 0, size, size), rgba, cancelled, layError);
                    };
                    layered.push_back(entry);
                    continue;
                }
                entry.renderBuffer = [this, layer, viewNode, plane, time, view, cancelled, parentAbort](SessionBuffer* buffer, std::string* bufferError) -> bool {
                    // A bake has no render of its own to abort the session's with, so it gets one
                    // this thread aborts when the bake is cancelled.
                    const AbortableRenderInfoPtr abortInfo = parentAbort ? parentAbort : AbortableRenderInfo::create(true, 0);
                    std::atomic<bool> finished(false);
                    bool ok = false;
                    // renderNodeImage() resets the thread's render state, which this render thread still needs.
                    std::thread worker([&]() {
                        ok = renderSessionBufferFrom(viewNode, layer, plane, time, view, buffer, bufferError, abortInfo);
                        finished = true;
                    });
                    while (!finished.load()) {
                        if (cancelled()) {
                            if (abortInfo != parentAbort) {
                                abortInfo->setAborted();
                            }
                            break;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                    worker.join();
                    if (cancelled()) {
                        bufferError->clear();

                        return false;
                    }

                    return ok;
                };
                layered.push_back(entry);
            }
        }
        std::vector<float> rgba;
        std::vector<USDTexturePaintCache::MeshPair> overlaps;
        args.basePath = basePaths[index - 1];
        if (!USDTexturePaintCache::composeTile(args, plane.isColorLayer(), layered, &rgba, overlapsFound ? 0 : &overlaps, error)) {
            return false;
        }
        if (!overlapsFound) {
            overlapsFound = true;
            QStringList pairs;
            for (const USDTexturePaintCache::MeshPair& pair : overlaps) {
                pairs.push_back(tr("%1 and %2").arg(QString::fromUtf8(pair.first.GetString().c_str()), QString::fromUtf8(pair.second.GetString().c_str())));
            }
            QStringList lines;
            if (!pairs.isEmpty()) {
                lines.push_back(tr("The UV layouts of these meshes overlap in tile %1, so their paint lands on each other: %2.")
                                    .arg(tile)
                                    .arg(pairs.join(QString::fromUtf8("; "))));
            }
            if (!resampled.isEmpty()) {
                lines.push_back(tr("Baked inputs of another size than the Tile Resolution, %1, are resampled to it: %2.")
                                    .arg(size)
                                    .arg(resampled.join(QString::fromUtf8("; "))));
            }
            *note = lines.join(QLatin1Char('\n')).toStdString();
        }
        if (!USDTexturePaintCache::writeTile(path, size, rgba, *note, error)) {
            return false;
        }
    }

    return true;
} // USDTexturePaint::buildTiles

StatusEnum
USDTexturePaint::render(const RenderActionArgs& args)
{
    const int tile = getRenderTile();
    const int size = getTileResolution();

    std::list<ImageLayerDesc> planes;
    for (const std::pair<ImageLayerDesc, ImagePtr>& layer : args.outputLayers) {
        if (layer.second) {
            planes.push_back(layer.first);
        }
    }
    if (planes.empty()) {
        return eStatusOK;
    }
    // A Direct session on top is laid from its live texels over the tiles under it, so that a
    // stroke being painted never has the whole tile composed and written again.
    const std::vector<RotoLayerPtr> laid = getLaidSessions(nullptr, nullptr);
    const RotoLayerPtr direct = (!laid.empty() && (getSessionPaintModel(laid.back()) == ePaintModelDirect)) ? laid.back() : RotoLayerPtr();
    const ImageLayerDesc painted = getPaintedPlane(args.time, args.view);
    // The splat's workers have no render state of their own, as in ensureTiles().
    const AbortableRenderInfoPtr parentAbort = callerAbortInfo(*this);
    const std::thread::id caller = std::this_thread::get_id();
    const std::function<bool()> cancelled = [this, parentAbort, caller]() -> bool {
        if (parentAbort && parentAbort->isAborted()) {
            return true;
        }

        return (std::this_thread::get_id() == caller) && aborted();
    };
    std::vector<std::string> paths;
    std::string note;
    std::string error;
    std::vector<std::string> throughWarnings;
    std::shared_ptr<void> lease;
    if (!ensureTiles(args.time, args.view, tile, planes, &paths, &note, &error, std::function<bool()>(), &lease, nullptr, direct.get())) {
        if (!error.empty()) {
            setPersistentMessage(eMessageTypeError, error);
        }

        return eStatusFailed;
    }
    bool rebuilt = false;

    const unsigned int level = args.mappedScale.toMipmapLevel();
    const int step = 1 << level;
    std::size_t index = 0;
    for (const std::pair<ImageLayerDesc, ImagePtr>& layer : args.outputLayers) {
        const ImagePtr& image = layer.second;
        if (!image) {
            continue;
        }
        const std::size_t planeIndex = index++;
        if (image->getBitDepth() != eImageBitDepthFloat) {
            return eStatusFailed;
        }
        const RectI roi = args.roi.intersect(image->getBounds());
        if (roi.isNull()) {
            continue;
        }
        // Each pixel at the mipmap level takes the texel at the centre of the block it covers.
        RectI window(roi.x1 * step, roi.y1 * step, roi.x2 * step, roi.y2 * step);
        window = window.intersect(RectI(0, 0, size, size));
        std::vector<float> texels;
        if (!window.isNull() && !USDTexturePaintCache::readTile(paths[planeIndex], window, &texels, &error)) {
            // The lease keeps this node's own pruning off the files; anything else deleting the
            // cache gets the tiles built again, once.
            std::error_code ec;
            bool read = false;
            if (!rebuilt && !std::filesystem::exists(paths[planeIndex], ec)) {
                rebuilt = true;
                lease.reset();
                error.clear();
                if (!ensureTiles(args.time, args.view, tile, planes, &paths, &note, &error, std::function<bool()>(), &lease, nullptr, direct.get())) {
                    if (!error.empty()) {
                        setPersistentMessage(eMessageTypeError, error);
                    }

                    return eStatusFailed;
                }
                read = USDTexturePaintCache::readTile(paths[planeIndex], window, &texels, &error);
            }
            if (!read) {
                setPersistentMessage(eMessageTypeError, error);

                return eStatusFailed;
            }
        }
        const bool paints = (layer.first.isColorLayer() && painted.isColorLayer()) || (layer.first.getLayerID() == painted.getLayerID());
        if (direct && paints && !window.isNull() && !layDirectPaint(direct, nullptr, args.time, args.view, tile, window, &texels, cancelled, &error, &throughWarnings)) {
            if (!error.empty()) {
                setPersistentMessage(eMessageTypeError, error);
            }

            return eStatusFailed;
        }
        const bool color = layer.first.isColorLayer();
        const int nComps = (int)image->getComponentsCount();
        const std::size_t windowWidth = (std::size_t)window.width();
        Image::WriteAccess access(image.get());
        for (int y = roi.y1; y < roi.y2; ++y) {
            float* row = reinterpret_cast<float*>(access.pixelAt(roi.x1, y));
            if (!row) {
                continue;
            }
            const int ty = y * step + step / 2;
            for (int x = roi.x1; x < roi.x2; ++x) {
                const int tx = x * step + step / 2;
                float* out = row + (std::size_t)(x - roi.x1) * (std::size_t)nComps;
                const bool inside = !window.isNull() && window.contains(tx, ty);
                const float* texel = inside ? texels.data() + ((std::size_t)(ty - window.y1) * windowWidth + (std::size_t)(tx - window.x1)) * 4 : 0;
                for (int c = 0; c < nComps; ++c) {
                    // A one-channel colour plane is alpha.
                    const int channel = (color && (nComps == 1)) ? 3 : c;
                    out[c] = (texel && (channel < 4)) ? texel[channel] : 0.f;
                }
            }
        }
    }
    collectBufferThroughWarnings(&throughWarnings);
    for (const std::string& warning : throughWarnings) {
        note += (note.empty() ? std::string() : std::string("\n")) + warning;
    }
    if (note.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, note);
    }

    return eStatusOK;
} // USDTexturePaint::render

namespace {
/**
 * @brief The pages a settled stroke wrote, as they were before it, to take it off again. Every
 * Direct paint's journals share one budget, past which the oldest go, whatever node holds them:
 * undoing those strokes paints the session again.
 **/
class DirectJournal {
public:
    explicit DirectJournal(std::vector<TexelPages::Snapshot>&& pages);
    ~DirectJournal();

    DirectJournal(const DirectJournal&) = delete;
    DirectJournal& operator=(const DirectJournal&) = delete;

    // The pages, unless the budget took them; the journal is then empty.
    bool take(std::vector<TexelPages::Snapshot>* pages);

    // Drops the pages, as the budget does.
    void drop();

    bool isHeld();

    // Holds journal to the budget, dropping the oldest journals past it.
    static void account(const std::shared_ptr<DirectJournal>& journal);

private:
    std::mutex _mutex;
    std::vector<TexelPages::Snapshot> _pages;
    std::size_t _bytes = 0;
    bool _held = true;
};

class DirectJournals {
public:
    static DirectJournals& instance()
    {
        static DirectJournals journals;

        return journals;
    }

    // An eighth of the physical memory: the journals' pages spill as the texel budget decides,
    // so this bounds their memory and their spill files both.
    std::size_t budget() const
    {
        return std::max<std::size_t>(TexelPages::kPageBytes * 64, (std::size_t)(getSystemTotalRAM() / 8));
    }

    std::mutex mutex;
    // Oldest first.
    std::list<std::weak_ptr<DirectJournal>> order;
    std::atomic<std::size_t> bytes { 0 };
};

DirectJournal::DirectJournal(std::vector<TexelPages::Snapshot>&& pages)
    : _pages(std::move(pages))
{
    for (const TexelPages::Snapshot& snapshot : _pages) {
        _bytes += sizeof(TexelPages::Snapshot) + (snapshot.page ? TexelPages::kPageBytes : 0);
    }
    DirectJournals::instance().bytes += _bytes;
}

DirectJournal::~DirectJournal()
{
    drop();
}

bool
DirectJournal::take(std::vector<TexelPages::Snapshot>* pages)
{
    std::lock_guard<std::mutex> lock(_mutex);

    if (!_held) {
        return false;
    }
    *pages = std::move(_pages);
    _pages.clear();
    DirectJournals::instance().bytes -= _bytes;
    _held = false;

    return true;
}

bool
DirectJournal::isHeld()
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _held;
}

void
DirectJournal::drop()
{
    std::vector<TexelPages::Snapshot> dropped;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_held) {
            return;
        }
        dropped.swap(_pages);
        DirectJournals::instance().bytes -= _bytes;
        _held = false;
    }
}

void
DirectJournal::account(const std::shared_ptr<DirectJournal>& journal)
{
    DirectJournals& journals = DirectJournals::instance();
    const std::size_t budget = journals.budget();
    std::vector<std::shared_ptr<DirectJournal>> oldest;
    {
        std::lock_guard<std::mutex> lock(journals.mutex);
        journals.order.push_back(journal);
        // Journals taken back or gone linger behind a long-lived one; past a few, they are swept.
        if (journals.order.size() > 1024) {
            journals.order.remove_if([](const std::weak_ptr<DirectJournal>& weak) {
                const std::shared_ptr<DirectJournal> held = weak.lock();

                return !held || !held->isHeld();
            });
        }
        std::size_t bytes = journals.bytes.load();
        std::list<std::weak_ptr<DirectJournal>>::iterator it = journals.order.begin();
        while ((it != journals.order.end()) && (bytes > budget)) {
            std::shared_ptr<DirectJournal> held = it->lock();
            if (!held || !held->isHeld()) {
                it = journals.order.erase(it);
                continue;
            }
            if (held == journal) {
                break;
            }
            bytes -= std::min(bytes, held->_bytes);
            it = journals.order.erase(it);
            oldest.push_back(std::move(held));
        }
    }
    // Dropped outside the lock, which every settling stroke of every node takes.
    for (const std::shared_ptr<DirectJournal>& old : oldest) {
        old->drop();
    }
}
} // anon namespace

struct USDTexturePaintDirect {
    // A stroke laid into the pages, and the pages as they were before it, to take it off again.
    struct Laid {
        const RotoDrawableItem* item = nullptr;
        std::weak_ptr<RotoDrawableItem> weak;
        U64 hash = 0;
        // Null while live, and once taken back; a journal the budget emptied makes undoing replay.
        std::shared_ptr<DirectJournal> journal;
        // Why the stroke's paint-through source reads nothing, if it does.
        std::string throughWarning;
        // The stroke being painted, which lays only what it gained since; it holds the journal until settled.
        std::unique_ptr<TexelSplat::LiveStroke> live;
    };

    // The painted pages as they were for the strokes whose hash is strokes; what renders read.
    struct Published {
        U64 strokes = 0;
        TexelPages::Painted pages;
        std::vector<std::string> warnings;
    };

    U64 key = 0;
    const RotoLayer* session = nullptr;
    double time = 0.;
    ViewIdx view;
    int size = 0;
    ImageLayerDesc plane;
    // Held by the one writer of everything below but the published pages: the baker.
    std::mutex mutex;
    bool prepared = false;
    PaintMeshIndex index;
    std::shared_ptr<const TexelSplat::Coverage> coverage;
    SceneRaster::ExplicitCamera camera;
    TexelSplat::FootprintEnum footprint = TexelSplat::eFootprintSurface;
    // What Reveal and Clone from the background read: the base the tiles are composed over.
    std::unique_ptr<TexelPages> base;
    // What Eraser restores: the tiles of the sessions under this one, as is every page's start.
    std::unique_ptr<TexelPages> below;
    std::unique_ptr<TexelPages> pages;
    // The pages' fills read these from the painting threads.
    std::mutex belowMutex;
    std::map<int, std::string> belowPaths;
    std::set<int> missing;
    std::vector<std::shared_ptr<void>> leases;
    std::vector<Laid> laid;
    // The paint-through inputs read, by input hash and frame, and the samplers strokes read them
    // through: a stroke handed another sampler than the one it was laid with is laid again.
    std::map<std::pair<U64, double>, std::shared_ptr<const PaintThrough::Plate>> plates;
    std::map<U64, std::shared_ptr<const TexelSplat::ThroughSampler>> throughSamplers;
    std::map<U64, std::string> throughWarnings;

    std::mutex publishMutex;
    std::condition_variable publishedChanged;
    std::shared_ptr<const Published> published;
    // Bumped by each publish, so that a render's replay does not replace a newer one.
    U64 publishes = 0;
    // Renders that found the published pages stale replay the strokes one at a time.
    std::mutex replayMutex;

    std::shared_ptr<const Published> getPublished(U64* generation = nullptr)
    {
        std::lock_guard<std::mutex> lock(publishMutex);
        if (generation) {
            *generation = publishes;
        }

        return published;
    }

    void publish(const std::shared_ptr<const Published>& pages,
                 const U64* unlessPast = nullptr)
    {
        std::lock_guard<std::mutex> lock(publishMutex);
        if (unlessPast && (publishes != *unlessPast)) {
            return;
        }
        published = pages;
        ++publishes;
        publishedChanged.notify_all();
    }

    /**
     * @brief Waits until what is published holds the strokes whose hash is strokes, for at most
     * wait, polling cancelled; what is published then, matching or not.
     **/
    std::shared_ptr<const Published> awaitPublished(U64 strokes,
                                                    std::chrono::milliseconds wait,
                                                    const std::function<bool()>& cancelled)
    {
        const std::chrono::steady_clock::time_point until = std::chrono::steady_clock::now() + wait;
        std::unique_lock<std::mutex> lock(publishMutex);
        while (!published || (published->strokes != strokes)) {
            if ((cancelled && cancelled()) || (std::chrono::steady_clock::now() >= until)) {
                break;
            }
            publishedChanged.wait_for(lock, std::chrono::milliseconds(20));
        }

        return published;
    }
};

static bool holdForBake(const std::shared_ptr<USDTexturePaint>& self, USDTexturePaintBaker::Context& context);

namespace {
// The Direct sessions whose texels a node keeps, so that a few frames or views each keep theirs.
const std::size_t kDirectPaintsKept = 4;
const std::chrono::milliseconds kDirectLandInterval(100);
// How long a render that must show a session's strokes as they are waits for the baker to catch up
// before painting them itself.
const std::chrono::milliseconds kDirectCatchUpWait(2000);
const char* const kDirectTileNotReady = "The tile under the session is not built yet.";

// Writes the published pages of tile in window over rgba, as layDirectPaint() does.
bool
layPublished(const USDTexturePaintDirect::Published& published,
             int size,
             int tile,
             const RectI& window,
             std::vector<float>* rgba,
             std::string* error)
{
    if (!published.pages) {
        return true;
    }
    const std::size_t width = (std::size_t)window.width();
    TexelPages::PageData page;
    TexelPages::PageKey first;
    first.tile = tile;
    first.plane = 0;
    first.px = 0;
    first.py = std::max(0, window.y1 / TexelPages::kPageSize);

    for (TexelPages::PaintedRows::const_iterator row = published.pages->lower_bound(first);
         (row != published.pages->end()) && (row->first.tile == tile) && (row->first.plane == 0) && (row->first.py * TexelPages::kPageSize < window.y2); ++row) {
        for (const std::pair<const TexelPages::PageKey, TexelPages::PagePtr>& entry : *row->second) {
            const TexelPages::PageKey& pageKey = entry.first;
            const int x1 = pageKey.px * TexelPages::kPageSize;
            const int y1 = pageKey.py * TexelPages::kPageSize;
            const RectI texels(x1, y1, std::min(size, x1 + TexelPages::kPageSize), std::min(size, y1 + TexelPages::kPageSize));
            const RectI overlap = texels.intersect(window);
            if (overlap.isNull()) {
                continue;
            }
            if (!TexelPages::readPage(entry.second, &page, error)) {
                return false;
            }
            // A painted page holds the tile under the session wherever no paint went, so it is laid whole.
            for (int y = overlap.y1; y < overlap.y2; ++y) {
                for (int x = overlap.x1; x < overlap.x2; ++x) {
                    const float* from = page.rgba.data() + ((std::size_t)(y - texels.y1) * TexelPages::kPageSize + (std::size_t)(x - texels.x1)) * 4;
                    float* to = rgba->data() + ((std::size_t)(y - window.y1) * width + (std::size_t)(x - window.x1)) * 4;
                    std::copy_n(from, 4, to);
                }
            }
        }
    }

    return true;
}

// What item paints at time, as the buffer model's stroke render reads it. False when it draws nothing.
bool
directStrokeOf(const RotoDrawableItem& item,
               double time,
               const bool channels[4],
               TexelSplat::Stroke* stroke)
{
    const RotoStrokeItem* strokeItem = dynamic_cast<const RotoStrokeItem*>(&item);

    if (!strokeItem || !RotoStrokeDabs::readBrushParams(&item, time, 0, &stroke->brush)) {
        return false;
    }
    strokeItem->evaluateStroke(0, time, &stroke->points);
    if (stroke->points.empty()) {
        return false;
    }
    stroke->type = strokeItem->getBrushType();
    const KnobBoolPtr buildUp = item.getBuildupKnob();
    stroke->buildUp = buildUp && buildUp->getValueAtTime(time);
    stroke->opacity = item.getOpacity(time);
    item.getColor(time, stroke->color);
    std::copy_n(channels, 4, stroke->channels);
    const KnobDoublePtr effect = item.getBrushEffectKnob();
    if (effect) {
        stroke->effectStrength = effect->getValueAtTime(time);
    }
    const KnobDoublePtr translate = item.getBrushCloneTranslateKnob();
    if (translate) {
        stroke->sourceTransform[2] = -translate->getValueAtTime(time, 0);
        stroke->sourceTransform[5] = -translate->getValueAtTime(time, 1);
    }
    const KnobChoicePtr source = item.getBrushSourceTypeKnob();
    stroke->cloneFromBase = source && (source->getValue() == 1);

    return true;
}

// The frame a Reveal or Clone stroke reads its source at time, by its Time Offset as the stroke's
// TimeOffset and FrameHold nodes apply it.
double
strokeSourceFrame(const RotoDrawableItem& item,
                  double time)
{
    const KnobIntPtr offset = item.getTimeOffsetKnob();
    const KnobChoicePtr mode = item.getTimeOffsetModeKnob();
    const double value = offset ? (double)offset->getValueAtTime(time) : 0.;

    return (mode && (mode->getValue() == 1)) ? value : time - value;
}

/**
 * The paint-space point each point of a stroke reads its source at: the inverse of the Transform
 * the stroke's effect node applies to the source, row-major.
 **/
void
strokeSourceTransform(const RotoDrawableItem& item,
                      double time,
                      double matrix[9])
{
    const KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(item.getKnobByName(kRotoBrushTranslateParam));
    const KnobDoublePtr rotate = std::dynamic_pointer_cast<KnobDouble>(item.getKnobByName(kRotoBrushRotateParam));
    const KnobDoublePtr scale = std::dynamic_pointer_cast<KnobDouble>(item.getKnobByName(kRotoBrushScaleParam));
    const KnobBoolPtr uniform = std::dynamic_pointer_cast<KnobBool>(item.getKnobByName(kRotoBrushScaleUniformParam));
    const KnobDoublePtr skewX = std::dynamic_pointer_cast<KnobDouble>(item.getKnobByName(kRotoBrushSkewXParam));
    const KnobDoublePtr skewY = std::dynamic_pointer_cast<KnobDouble>(item.getKnobByName(kRotoBrushSkewYParam));
    const KnobChoicePtr skewOrder = std::dynamic_pointer_cast<KnobChoice>(item.getKnobByName(kRotoBrushSkewOrderParam));
    const KnobDoublePtr center = std::dynamic_pointer_cast<KnobDouble>(item.getKnobByName(kRotoBrushCenterParam));

    const double tx = translate ? translate->getValueAtTime(time, 0) : 0.;
    const double ty = translate ? translate->getValueAtTime(time, 1) : 0.;
    const double sx = scale ? scale->getValueAtTime(time, 0) : 1.;
    const double sy = (uniform && uniform->getValueAtTime(time)) ? sx : (scale ? scale->getValueAtTime(time, 1) : 1.);
    const double rads = Transform::toRadians(rotate ? rotate->getValueAtTime(time) : 0.);
    const double kx = skewX ? skewX->getValueAtTime(time) : 0.;
    const double ky = skewY ? skewY->getValueAtTime(time) : 0.;
    const bool skewOrderYX = skewOrder && (skewOrder->getValueAtTime(time) == 1);
    const double cx = center ? center->getValueAtTime(time, 0) : 0.;
    const double cy = center ? center->getValueAtTime(time, 1) : 0.;

    if ((sx == 0.) || (sy == 0.)) {
        // A source squashed to nothing is read nowhere: a zero matrix maps no point.
        std::fill_n(matrix, 9, 0.);

        return;
    }
    const Transform::Matrix3x3 inverse = Transform::matInverseTransformCanonical(tx, ty, sx, sy, kx, ky, skewOrderYX, rads, cx, cy);
    const double values[9] = { inverse.a, inverse.b, inverse.c, inverse.d, inverse.e, inverse.f, inverse.g, inverse.h, inverse.i };
    std::copy_n(values, 9, matrix);
}

/**
 * The colour plane of input at frame over region, packed as a plate: a plane without alpha is
 * opaque and a one-channel one is alpha. It renders on a thread of its own, which the calling one
 * aborts once cancelled. False with *error empty once cancelled.
 **/
bool
renderPlate(const NodePtr& input,
            double frame,
            ViewIdx view,
            const RectD& region,
            const std::function<bool()>& cancelled,
            PaintThrough::Plate* plate,
            std::string* error)
{
    const RectI pixels = region.toPixelEnclosing(0, 1.);

    plate->width = pixels.width();
    plate->height = pixels.height();
    plate->aspect = region.width() / region.height();
    plate->rgba.assign((std::size_t)plate->width * (std::size_t)plate->height * 4, 0.f);
    if (cancelled && cancelled()) {
        error->clear();

        return false;
    }

    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::atomic<bool> finished(false);
    bool ok = false;
    ImagePtr image;
    RectI rendered;
    // renderNodeImageIfAny() resets the render state of its thread, which a calling render still needs.
    std::thread worker([&]() {
        ok = renderNodeImageIfAny(input, frame, view, 0, pixels, ImageLayerDesc::getRGBAComponents(), &image, &rendered, abortInfo);
        finished = true;
    });
    while (!finished.load()) {
        if (cancelled && cancelled()) {
            abortInfo->setAborted();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    worker.join();
    if ((cancelled && cancelled()) || abortInfo->isAborted()) {
        error->clear();

        return false;
    }
    if (!ok) {
        *error = QObject::tr("The input %1 could not be rendered.").arg(QString::fromUtf8(input->getLabel_mt_safe().c_str())).toStdString();

        return false;
    }
    if (!image) {
        return true;
    }
    if (image->getBitDepth() != eImageBitDepthFloat) {
        *error = QObject::tr("The input %1 did not render in floating point.").arg(QString::fromUtf8(input->getLabel_mt_safe().c_str())).toStdString();

        return false;
    }
    const int nComps = (int)image->getComponentsCount();
    const RectI area = pixels.intersect(rendered).intersect(image->getBounds());
    Image::ReadAccess access(image.get());
    for (int y = area.y1; y < area.y2; ++y) {
        if (cancelled && cancelled()) {
            error->clear();

            return false;
        }
        const float* row = reinterpret_cast<const float*>(access.pixelAt(area.x1, y));
        if (!row) {
            continue;
        }
        float* out = plate->rgba.data() + ((std::size_t)(y - pixels.y1) * (std::size_t)plate->width + (std::size_t)(area.x1 - pixels.x1)) * 4;
        for (int x = area.x1; x < area.x2; ++x, row += nComps, out += 4) {
            if (nComps == 1) {
                out[3] = row[0];
                continue;
            }
            for (int c = 0; c < std::min(nComps, 4); ++c) {
                out[c] = row[c];
            }
            if (nComps < 4) {
                out[3] = 1.f;
            }
        }
    }

    return true;
} // renderPlate

const std::shared_ptr<const TexelSplat::ThroughSampler>&
emptyThroughSampler()
{
    static const std::shared_ptr<const TexelSplat::ThroughSampler> empty = std::make_shared<PaintThrough::EmptySampler>();

    return empty;
}
} // anon namespace

bool
USDTexturePaint::setDirectPaintThrough(USDTexturePaintDirect& direct,
                                       const RotoDrawableItem& item,
                                       const std::function<bool()>& cancelled,
                                       TexelSplat::Stroke* stroke,
                                       std::string* warning,
                                       std::string* error)
{
    warning->clear();
    if ((stroke->type != eRotoStrokeTypeReveal) && (stroke->type != eRotoStrokeTypeClone)) {
        return true;
    }
    const KnobChoicePtr source = item.getBrushSourceTypeKnob();
    // The Source menu is foreground, background, background2 ...: entry N reads input N - 1.
    const int inputNb = source ? source->getValue() - 1 : -1;
    if ((inputNb < kFirstPaintThroughInput) || (inputNb >= kFirstPaintThroughInput + kPaintThroughInputCount)) {
        return true;
    }
    const PaintThrough::Knobs knobs = getPaintThroughKnobs(inputNb);
    const PaintThrough::ModeEnum mode = knobs.getMode();
    // Direct paint reads the strokes at the texture's time alone, but a paint-through source keeps
    // the frame the stroke was painted at, as the buffer's TimeOffset and FrameHold nodes do.
    const double frame = strokeSourceFrame(item, direct.time);

    stroke->cloneFromBase = false;
    strokeSourceTransform(item, direct.time, stroke->sourceTransform);
    const double identity[9] = { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
    // The buffer transforms the projected plate in paint space, so a moved source reads in paint
    // space too; an unmoved one reads at the texel's own world point, which sees round occluders.
    stroke->throughScreen = (mode == PaintThrough::eModeScreen) || !std::equal(identity, identity + 9, stroke->sourceTransform);

    const NodePtr input = getNode()->getInput(inputNb);
    if (!input) {
        stroke->through = emptyThroughSampler();

        return true;
    }
    const PaintThrough::FitModeEnum fit = knobs.getFitMode();
    const std::string cameraPath = knobs.camera.getPath();
    const NodePtr scene = getNode()->getInput(0);
    ContentHasher hasher;
    hasher.appendI64(inputNb);
    hasher.appendU64(input->getHashValue());
    hasher.appendDouble(frame);
    hasher.appendI64((int)mode);
    if (mode == PaintThrough::eModeCamera) {
        hasher.appendI64((int)fit);
        hasher.appendString(cameraPath);
        hasher.appendU64(scene ? scene->getHashValue() : 0);
    }
    const U64 key = hasher.finalize();
    const std::map<U64, std::shared_ptr<const TexelSplat::ThroughSampler>>::const_iterator cached = direct.throughSamplers.find(key);
    if (cached != direct.throughSamplers.end()) {
        stroke->through = cached->second;
        const std::map<U64, std::string>::const_iterator warned = direct.throughWarnings.find(key);
        if (warned != direct.throughWarnings.end()) {
            *warning = warned->second;
        }

        return true;
    }

    RectD region;
    bool infiniteWithoutFormat = false;
    if (!PaintThrough::inputRegion(input->getEffectInstance(), frame, direct.view, &region, &infiniteWithoutFormat)) {
        region = RectD();
    }
    if (infiniteWithoutFormat) {
        *error = tr("The input %1 is infinite and the project has no format to read it over.").arg(QString::fromUtf8(input->getLabel_mt_safe().c_str())).toStdString();

        return false;
    }
    if (region.isNull()) {
        direct.throughSamplers[key] = emptyThroughSampler();
        stroke->through = emptyThroughSampler();

        return true;
    }

    PaintThrough::Projector projector;
    if (mode == PaintThrough::eModeCamera) {
        const AppInstancePtr app = getApp();
        const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
        InputScene opened;
        std::string sceneError;
        std::string unresolved;
        bool resolved = openInputScene(getInput(0), frame, direct.view, fps, &opened, &sceneError) && opened.stage;
        if (resolved) {
            std::string path = cameraPath;
            if (path.empty()) {
                const std::vector<PXR_NS::SdfPath> cameras = HydraRender::cameraPaths(opened.stage);
                path = cameras.empty() ? std::string() : cameras.front().GetString();
            }
            if (path.empty()) {
                resolved = false;
                unresolved = tr("The scene has no camera to project through.").toStdString();
            } else {
                resolved = projector.resolve(opened.stage, path, opened.time, region.width() / region.height(), fit, &unresolved);
            }
        } else {
            unresolved = cameraPath.empty() ? tr("No scene to find a camera in.").toStdString() : tr("No scene to find the camera \"%1\" in.").arg(QString::fromStdString(cameraPath)).toStdString();
            if (!sceneError.empty()) {
                unresolved += " " + sceneError;
            }
        }
        if (cancelled && cancelled()) {
            error->clear();

            return false;
        }
        if (!resolved) {
            *warning = throughWarningText(input, unresolved);
            direct.throughWarnings[key] = *warning;
            direct.throughSamplers[key] = emptyThroughSampler();
            stroke->through = emptyThroughSampler();

            return true;
        }
    }

    const std::pair<U64, double> plateKey(input->getHashValue(), frame);
    std::shared_ptr<const PaintThrough::Plate> plate;
    const std::map<std::pair<U64, double>, std::shared_ptr<const PaintThrough::Plate>>::const_iterator found = direct.plates.find(plateKey);
    if (found != direct.plates.end()) {
        plate = found->second;
    } else {
        std::shared_ptr<PaintThrough::Plate> rendered = std::make_shared<PaintThrough::Plate>();
        if (!renderPlate(input, frame, direct.view, region, cancelled, rendered.get(), error)) {
            return false;
        }
        plate = rendered;
        direct.plates[plateKey] = plate;
    }

    std::shared_ptr<const TexelSplat::ThroughSampler> sampler;
    if (mode == PaintThrough::eModeScreen) {
        sampler = std::make_shared<PaintThrough::ScreenSampler>(plate, direct.camera.aspect);
    } else {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(direct.camera.aspect);
        SceneRaster::CameraArgs args;
        args.explicitCamera = direct.camera;
        args.width = (int)bounds.width();
        args.height = (int)bounds.height();
        PXR_NS::GfFrustum frustum;
        std::string frustumError;
        // Without the session camera's frustum a Clone, which reads in paint space, reads nothing.
        const bool hasView = SceneRaster::cameraFrustum(PXR_NS::UsdStageRefPtr(), args, &frustum, &frustumError);
        sampler = std::make_shared<PaintThrough::CameraSampler>(plate, projector, hasView ? &direct.index : nullptr, frustum, bounds.width(), bounds.height());
    }
    direct.throughSamplers[key] = sampler;
    stroke->through = sampler;

    return true;
} // USDTexturePaint::setDirectPaintThrough

bool
USDTexturePaint::prepareDirectPaint(USDTexturePaintDirect& direct,
                                    const RotoLayerPtr& session,
                                    std::string* error)
{
    const AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    InputScene scene;

    if (!openInputScene(getInput(0), direct.time, direct.view, fps, &scene, error)) {
        return false;
    }
    if (!scene.stage) {
        return true;
    }
    PaintMeshIndex::Key key;
    const NodePtr input = getNode()->getInput(0);
    key.sceneHash = input ? input->getHashValue() : 0;
    KnobStringPtr uvPrimvar = _uvPrimvar.lock();
    const std::string primvar = uvPrimvar ? uvPrimvar->getValue() : std::string();
    key.stName = PXR_NS::TfToken(primvar.empty() ? std::string("st") : primvar);
    key.time = scene.time;
    if (!USDTexturePaintCache::matchedMeshes(scene.stage, _primPattern.getExpression(), key.stName, &key.meshes, error)) {
        return false;
    }
    if (key.meshes.empty()) {
        return true;
    }
    if (!direct.index.buildFromStage(scene.stage, key, 0, error)) {
        return false;
    }
    (void)getSessionCamera(session, &direct.camera);
    direct.footprint = (getSessionFootprint(session) == eFootprintView) ? TexelSplat::eFootprintView : TexelSplat::eFootprintSurface;
    direct.coverage = std::make_shared<TexelSplat::Coverage>(direct.index, direct.size);

    // The base buildTiles() composes over: the baked output, else the baked input unless Paint
    // Only, else the meshes' own colour on the colour plane.
    const bool paintOnly = getOutputMode() == eOutputModePaintOnly;
    const std::string purpose = planePurpose(direct.plane);
    std::map<int, std::string> basePaths;
    for (int tile : direct.coverage->tiles()) {
        const std::string output = getBakedOutputPath(purpose, tile, direct.time);
        const std::string path = (output.empty() && !paintOnly) ? getBakedInputPath(purpose, tile, direct.time) : output;
        if (!path.empty()) {
            basePaths[tile] = path;
        }
    }
    TexelPages::BaseFill colours;
    if (!paintOnly && direct.plane.isColorLayer()) {
        std::vector<PXR_NS::GfVec3f> meshColours;
        for (const PXR_NS::SdfPath& path : key.meshes) {
            meshColours.push_back(USDTexturePaintCache::meshBaseColor(scene.stage->GetPrimAtPath(path), scene.time));
        }
        colours = TexelSplat::meshColourBase(direct.coverage, meshColours);
    }
    const int size = direct.size;
    const TexelPages::BaseFill baseFill = [basePaths, colours, size](int tile, int plane, const RectI& texels, float* rgba, std::string* fillError) -> bool {
        const std::map<int, std::string>::const_iterator it = basePaths.find(tile);
        if (it != basePaths.end()) {
            return TexelPages::readFileRegion(it->second, size, texels, rgba, fillError);
        }
        if (colours) {
            return colours(tile, plane, texels, rgba, fillError);
        }
        std::fill_n(rgba, (std::size_t)texels.width() * (std::size_t)texels.height() * 4, 0.f);

        return true;
    };
    // A tile not built yet is noted for the painting thread to build, outside the splat's workers.
    USDTexturePaintDirect* const owner = &direct;
    const TexelPages::BaseFill belowFill = [owner, size](int tile, int /*plane*/, const RectI& texels, float* rgba, std::string* fillError) -> bool {
        std::string path;
        {
            std::lock_guard<std::mutex> lock(owner->belowMutex);
            const std::map<int, std::string>::const_iterator it = owner->belowPaths.find(tile);
            if (it == owner->belowPaths.end()) {
                owner->missing.insert(tile);
                *fillError = kDirectTileNotReady;

                return false;
            }
            path = it->second;
        }

        return TexelPages::readFileRegion(path, size, texels, rgba, fillError);
    };
    // All three share the process' texel budget with every other node's.
    direct.base.reset(new TexelPages(size, baseFill));
    direct.below.reset(new TexelPages(size, belowFill));
    direct.pages.reset(new TexelPages(size, belowFill));

    return true;
} // USDTexturePaint::prepareDirectPaint

U64
USDTexturePaint::getDirectStrokes(const RotoLayerPtr& session,
                                  std::vector<RotoDrawableItemPtr>* items,
                                  std::vector<U64>* hashes) const
{
    items->clear();
    hashes->clear();
    if (RotoCurveContextPtr context = getNode()->getCurveContext()) {
        for (const RotoDrawableItemPtr& item : context->getCurvesByRenderOrder(false)) {
            if (item && (getSessionOf(*item) == session)) {
                items->push_back(item);
            }
        }
    }
    ContentHasher hasher;
    for (const RotoDrawableItemPtr& item : *items) {
        hashes->push_back(item->getContentHash());
        hasher.appendU64((U64)(std::uintptr_t)item.get());
        hasher.appendU64(hashes->back());
    }

    return hasher.finalize();
}

U64
USDTexturePaint::getDirectPaintKey(const RotoLayerPtr& session,
                                   const std::vector<RotoLayerPtr>* only,
                                   double textureTime,
                                   ViewIdx view) const
{
    const ImageLayerDesc painted = getPaintedPlane(textureTime, view);
    ContentHasher hasher;

    hasher.appendU64(getTileCacheKey(textureTime, view, only, nullptr, session.get()));
    // The tiles' key leaves the frame out in Animated mode, where the strokes' lifetimes and the
    // baked files differ from frame to frame.
    hasher.appendDouble(textureTime);
    hasher.appendI64(view.value());
    hasher.appendString(session->getScriptName());
    for (const KnobIPtr& knob : session->getKnobs()) {
        hasher.appendU64(knob ? knob->getContentHash() : 0);
    }
    hasher.appendString(painted.isColorLayer() ? std::string(kNatronColorLayerID) : painted.getLayerID());

    return hasher.finalize();
}

std::shared_ptr<USDTexturePaintDirect>
USDTexturePaint::findDirectPaint(const RotoLayerPtr& session,
                                 const std::vector<RotoLayerPtr>* only,
                                 double time,
                                 ViewIdx view)
{
    const ImageLayerDesc painted = getPaintedPlane(time, view);
    const U64 key = getDirectPaintKey(session, only, time, view);

    std::shared_ptr<USDTexturePaintDirect> direct;
    std::list<std::shared_ptr<USDTexturePaintDirect>> dropped;
    {
        std::lock_guard<std::mutex> lock(_directMutex);
        for (std::list<std::shared_ptr<USDTexturePaintDirect>>::iterator it = _directPaints.begin(); it != _directPaints.end(); ++it) {
            if (((*it)->key == key) && ((*it)->session == session.get())) {
                direct = *it;
                _directPaints.splice(_directPaints.begin(), _directPaints, it);
                break;
            }
        }
        if (!direct) {
            direct = std::make_shared<USDTexturePaintDirect>();
            direct->key = key;
            direct->session = session.get();
            direct->time = time;
            direct->view = view;
            direct->size = getTileResolution();
            direct->plane = painted;
            _directPaints.push_front(direct);
            while (_directPaints.size() > kDirectPaintsKept) {
                dropped.push_back(_directPaints.back());
                _directPaints.pop_back();
            }
        }
    }

    return direct;
}

bool
USDTexturePaint::paintDirect(USDTexturePaintDirect& direct,
                             const RotoLayerPtr& session,
                             const std::vector<RotoLayerPtr>* only,
                             bool keepLive,
                             const std::function<bool()>& cancelled,
                             const U64* unlessPast,
                             std::string* error)
{
    std::vector<RotoDrawableItemPtr> items;
    std::vector<U64> hashes;
    const U64 strokes = getDirectStrokes(session, &items, &hashes);

    std::lock_guard<std::mutex> lock(direct.mutex);
    if (!direct.prepared) {
        if (!prepareDirectPaint(direct, session, error)) {
            return false;
        }
        direct.prepared = true;
    }
    if (!reconcileDirectPaint(direct, session, only, items, hashes, keepLive, cancelled, error)) {
        return false;
    }
    std::shared_ptr<USDTexturePaintDirect::Published> published = std::make_shared<USDTexturePaintDirect::Published>();
    published->strokes = strokes;
    if (direct.pages) {
        published->pages = direct.pages->sharePainted();
    }
    for (const USDTexturePaintDirect::Laid& entry : direct.laid) {
        if (!entry.throughWarning.empty() && (std::find(published->warnings.begin(), published->warnings.end(), entry.throughWarning) == published->warnings.end())) {
            published->warnings.push_back(entry.throughWarning);
        }
    }
    direct.publish(published, unlessPast);

    return true;
}

bool
USDTexturePaint::reconcileDirectPaint(USDTexturePaintDirect& direct,
                                      const RotoLayerPtr& session,
                                      const std::vector<RotoLayerPtr>* only,
                                      const std::vector<RotoDrawableItemPtr>& items,
                                      const std::vector<U64>& hashes,
                                      bool keepLive,
                                      const std::function<bool()>& cancelled,
                                      std::string* error)
{
    if (!direct.pages) {
        return true;
    }
    const auto settle = [](USDTexturePaintDirect::Laid& entry) {
        if (!entry.live) {
            return;
        }
        entry.journal = std::make_shared<DirectJournal>(entry.live->takeJournal());
        entry.live.reset();
        DirectJournal::account(entry.journal);
    };

    std::size_t prefix = 0;
    while ((prefix < direct.laid.size()) && (prefix < items.size()) && (direct.laid[prefix].item == items[prefix].get()) && !direct.laid[prefix].weak.expired() && (direct.laid[prefix].hash == hashes[prefix])) {
        ++prefix;
    }
    // The stroke being painted carries on from what it laid, whatever changed in it.
    const bool carry = (prefix + 1 == direct.laid.size()) && (prefix < items.size()) && direct.laid[prefix].live && (direct.laid[prefix].item == items[prefix].get()) && !direct.laid[prefix].weak.expired();
    bool replay = false;
    while (direct.laid.size() > prefix + (carry ? 1 : 0)) {
        USDTexturePaintDirect::Laid& last = direct.laid.back();
        settle(last);
        std::vector<TexelPages::Snapshot> journal;
        std::string restoreError;
        if (!last.journal || !last.journal->take(&journal) || !direct.pages->restore(journal, &restoreError)) {
            replay = true;
            break;
        }
        direct.laid.pop_back();
    }
    if (replay) {
        direct.pages->clear();
        direct.laid.clear();
        ++_directReplays;
    }

    bool channels[4] = { true, true, true, true };
    KnobLayerSelect* layerKnob = dynamic_cast<KnobLayerSelect*>(getNode()->getLayerKnob().get());
    const std::vector<std::string> selected = layerKnob ? layerKnob->getChannels() : std::vector<std::string>();
    if (!selected.empty()) {
        const std::vector<std::string>& names = direct.plane.getChannels();
        for (int c = 0; c < 4; ++c) {
            channels[c] = ((std::size_t)c < names.size()) && (std::find(selected.begin(), selected.end(), names[(std::size_t)c]) != selected.end());
        }
    }

    TexelSplat::Context context;
    context.index = &direct.index;
    context.coverage = direct.coverage.get();
    context.camera = direct.camera;
    context.footprint = direct.footprint;
    context.pages = direct.pages.get();
    context.plane = 0;
    context.cancelled = cancelled;
    const std::size_t attempts = direct.coverage->tiles().size() + 1;
    for (std::size_t i = (carry && !replay) ? prefix : direct.laid.size(); i < items.size(); ++i) {
        if (cancelled && cancelled()) {
            error->clear();

            return false;
        }
        if (i >= direct.laid.size()) {
            if (!direct.laid.empty()) {
                settle(direct.laid.back());
            }
            USDTexturePaintDirect::Laid entry;
            entry.item = items[i].get();
            entry.weak = items[i];
            entry.live.reset(new TexelSplat::LiveStroke);
            direct.laid.push_back(std::move(entry));
        }
        USDTexturePaintDirect::Laid& entry = direct.laid.back();
        TexelSplat::Stroke stroke;
        if (directStrokeOf(*items[i], direct.time, channels, &stroke)) {
            if (!setDirectPaintThrough(direct, *items[i], cancelled, &stroke, &entry.throughWarning, error)) {
                return false;
            }
            context.base = (stroke.type == eRotoStrokeTypeEraser) ? direct.below.get() : direct.base.get();
            for (std::size_t attempt = 0;; ++attempt) {
                std::string paintError;
                // A stroke that fails keeps its hash stale, so that the next reconcile carries on with it.
                if (entry.live->paint(context, stroke, &paintError)) {
                    break;
                }
                if (cancelled && cancelled()) {
                    error->clear();

                    return false;
                }
                std::set<int> missing;
                {
                    std::lock_guard<std::mutex> lock(direct.belowMutex);
                    missing.swap(direct.missing);
                }
                if (missing.empty() || (attempt >= attempts)) {
                    *error = paintError;

                    return false;
                }
                const std::list<ImageLayerDesc> planes(1, direct.plane);
                for (int tile : missing) {
                    std::vector<std::string> paths;
                    std::string note;
                    std::shared_ptr<void> lease;
                    if (!ensureTiles(direct.time, direct.view, tile, planes, &paths, &note, error, cancelled, &lease, only, session.get())) {
                        return false;
                    }
                    std::lock_guard<std::mutex> lock(direct.belowMutex);
                    direct.belowPaths[tile] = paths.front();
                    direct.leases.push_back(lease);
                }
            }
        } else {
            // It draws nothing now: what it laid before comes off.
            std::vector<TexelPages::Snapshot> journal = entry.live->takeJournal();
            if (!direct.pages->restore(journal, error)) {
                return false;
            }
            entry.live.reset(new TexelSplat::LiveStroke);
            entry.throughWarning.clear();
        }
        entry.hash = hashes[i];
        if (!keepLive || (i + 1 < items.size())) {
            settle(entry);
        }
    }
    if (!keepLive && !direct.laid.empty()) {
        settle(direct.laid.back());
    }

    return true;
} // USDTexturePaint::reconcileDirectPaint

bool
USDTexturePaint::layDirectPaint(const RotoLayerPtr& session,
                                const std::vector<RotoLayerPtr>* only,
                                double time,
                                ViewIdx view,
                                int tile,
                                const RectI& window,
                                std::vector<float>* rgba,
                                const std::function<bool()>& cancelled,
                                std::string* error,
                                std::vector<std::string>* warnings)
{
    if (!session) {
        return true;
    }
    time = getTextureTime(time);
    const std::shared_ptr<USDTexturePaintDirect> direct = findDirectPaint(session, only, time, view);
    std::shared_ptr<const USDTexturePaintDirect::Published> published;

    if (QThread::currentThread() == _bakerThread.load()) {
        if (!paintDirect(*direct, session, only, false, cancelled, nullptr, error)) {
            return false;
        }
        published = direct->getPublished();
    } else {
        std::vector<RotoDrawableItemPtr> items;
        std::vector<U64> hashes;
        const U64 strokes = getDirectStrokes(session, &items, &hashes);
        const bool painting = _directPainting.load() == session.get();
        published = direct->getPublished();
        if (!published || (!painting && (published->strokes != strokes))) {
            // The baker paints only the sessions' own texels, those of no subset, and catches up
            // only from texels it published; a background app may run no event loop to hand it
            // the request.
            const AppInstancePtr app = getApp();
            const bool bakerCatchesUp = published && !only && app && !app->isBackground() && _directCatchUpEnabled.load();
            bool apart = true;
            if (bakerCatchesUp) {
                scheduleDirectCatchUp();
                const ParallelRenderArgsPtr frameArgs = getFrameArgs();
                if (frameArgs && frameArgs->isRenderResponseToUserInteraction) {
                    // The landing re-renders it, so what was published shows until then.
                    apart = false;
                } else if (QCoreApplication::instance() && (QThread::currentThread() != QCoreApplication::instance()->thread())) {
                    published = direct->awaitPublished(strokes, kDirectCatchUpWait, cancelled);
                    if (cancelled && cancelled()) {
                        error->clear();

                        return false;
                    }
                    apart = !published || (published->strokes != strokes);
                }
            }
            if (apart) {
                // One render paints them for all those waiting, and its texels go to the others unless
                // the baker published newer ones meanwhile.
                std::lock_guard<std::mutex> replayLock(direct->replayMutex);
                U64 generation = 0;
                published = direct->getPublished(&generation);
                if (!published || (published->strokes != strokes)) {
                    USDTexturePaintDirect alone;
                    alone.key = direct->key;
                    alone.session = direct->session;
                    alone.time = direct->time;
                    alone.view = direct->view;
                    alone.size = direct->size;
                    alone.plane = direct->plane;
                    if (!paintDirect(alone, session, only, false, cancelled, nullptr, error)) {
                        return false;
                    }
                    ++_directPrivateReplays;
                    published = alone.getPublished();
                    direct->publish(published, &generation);
                }
            }
        }
    }
    if (warnings && published) {
        for (const std::string& warning : published->warnings) {
            if (std::find(warnings->begin(), warnings->end(), warning) == warnings->end()) {
                warnings->push_back(warning);
            }
        }
    }
    if (rgba && published && !window.isNull()) {
        return layPublished(*published, direct->size, tile, window, rgba, error);
    }

    return true;
} // USDTexturePaint::layDirectPaint

void
USDTexturePaint::scheduleDirectCatchUp()
{
    QCoreApplication* qapp = QCoreApplication::instance();

    if (!qapp || !_directCatchUpEnabled.load() || _directCatchUpPosted.exchange(true)) {
        return;
    }
    const std::weak_ptr<USDTexturePaint> weak = weakSelf();
    QMetaObject::invokeMethod(qapp, [weak]() {
        if (const std::shared_ptr<USDTexturePaint> self = weak.lock()) {
            self->_directCatchUpPosted = false;
            self->catchUpDirectPaint();
        } }, Qt::QueuedConnection);
}

void
USDTexturePaint::catchUpDirectPaint()
{
    const NodePtr node = getNode();
    if (!_directCatchUpEnabled.load() || _directPenDown.load() || _directPainting.load() || !node || !node->isActivated()) {
        return;
    }
    const AppInstancePtr app = getApp();
    const double time = (app && app->getTimeLine()) ? (double)app->getTimeLine()->currentFrame() : 1.;
    const ViewIdx view(0);
    // As getLaidSessions() skips them.
    const bool skipFrozen = hasBakedOutput();
    for (const RotoLayerPtr& session : getSessions()) {
        if ((getSessionPaintModel(session) == ePaintModelDirect) && !(skipFrozen && isSessionFrozen(session)) && !isDirectSessionPublished(session, time, view)) {
            requestDirectPaint(session, time, view, true);

            return;
        }
    }
}

void
USDTexturePaint::evaluate(bool isSignificant,
                          bool refreshMetadatas)
{
    NativeEffectBase::evaluate(isSignificant, refreshMetadatas);
    if (isSignificant) {
        scheduleDirectCatchUp();
    }
}

void
USDTexturePaint::setDirectCatchUpForTesting(bool enabled)
{
    _directCatchUpEnabled = enabled;
}

void
USDTexturePaint::requestDirectPaint(const RotoLayerPtr& session,
                                    double time,
                                    ViewIdx view,
                                    bool final)
{
    if (!session || (getSessionPaintModel(session) != ePaintModelDirect)) {
        return;
    }
    _directPenDown = !final;
    _directPainting = session.get();
    _directSession = session;
    _directTime = time;
    _directView = view.value();
    _directDirty = true;
    _directFinal = _directFinal || final;
    if (_directQueued && (_directQueuedStops != _directStops.load())) {
        _directQueued = false;
    }
    if (!_directQueued) {
        enqueueDirectPaint();
    }
}

void
USDTexturePaint::releaseDirectPaintThrough(const RotoLayerPtr& session,
                                           double time,
                                           ViewIdx view)
{
    if (!session || (getSessionPaintModel(session) != ePaintModelDirect)) {
        return;
    }
    _directRelease = session;
    requestDirectPaint(session, time, view, true);
}

void
USDTexturePaint::enqueueDirectPaint()
{
    const RotoLayerPtr session = _directSession.lock();

    _directDirty = false;
    if (!session) {
        _directFinal = false;
        _directRelease.reset();
        _directPainting = nullptr;

        return;
    }
    const bool final = _directFinal;
    _directFinal = false;
    // The closed session's last stroke settles in this paint or an earlier one, so that dropping
    // its samplers afterwards lays nothing again.
    const RotoLayerWPtr release = final ? _directRelease : RotoLayerWPtr();
    if (final) {
        _directRelease.reset();
    }
    const double time = _directTime;
    const ViewIdx view(_directView);
    const std::weak_ptr<USDTexturePaint> weak = weakSelf();
    const RotoLayerWPtr weakSession = session;
    const std::shared_ptr<std::string> failure = std::make_shared<std::string>();
    USDTexturePaintBaker::Bake bake;
    bake.label = tr("Painting");
    bake.showsProgress = false;
    bake.work = [weak, weakSession, time, view, failure, final, release](USDTexturePaintBaker::Context& context) -> bool {
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (!holdForBake(self, context)) {
            return false;
        }
        const RotoLayerPtr layer = weakSession.lock();
        if (!layer) {
            return false;
        }
        context.keepAlive(layer);
        const std::function<bool()> cancelled = [&context]() -> bool {
            return context.cancelled();
        };
        const std::shared_ptr<USDTexturePaintDirect> direct = self->findDirectPaint(layer, nullptr, self->getTextureTime(time), view);

        // Until the stroke ends, it stays open, so that the next paint lays only the dabs it gains.
        if (!self->paintDirect(*direct, layer, nullptr, !final, cancelled, nullptr, failure.get())) {
            return false;
        }
        if (const RotoLayerPtr closed = release.lock()) {
            self->dropDirectPaintThrough(closed);
        }

        return true;
    };
    bake.completion = [weak, failure, final](bool ok) {
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (!self) {
            return;
        }
        self->_directQueued = false;
        const bool again = self->_directDirty || self->_directFinal || !self->_directRelease.expired();
        if (!again) {
            self->_directPainting = nullptr;
        }
        if (!ok && !failure->empty()) {
            self->setPersistentMessage(eMessageTypeError, *failure);
        }
        if (ok) {
            self->landDirectPaint(final);
        }
        if (again) {
            self->enqueueDirectPaint();
        } else if (ok) {
            // Edits made while it painted, or other sessions left stale, are caught up next.
            self->scheduleDirectCatchUp();
        }
    };
    _directQueued = true;
    _directQueuedStops = _directStops.load();
    if (!getBaker()->enqueue(bake)) {
        _directQueued = false;
        _directPainting = nullptr;
    }
} // USDTexturePaint::enqueueDirectPaint

void
USDTexturePaint::landDirectPaint(bool final)
{
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    const std::chrono::steady_clock::duration since = now - _directLanded;

    if (final || (since >= kDirectLandInterval)) {
        _directLanded = now;
        landBake(true);

        return;
    }
    if (_directLandQueued) {
        return;
    }
    _directLandQueued = true;
    const std::weak_ptr<USDTexturePaint> weak = weakSelf();
    const int wait = (int)std::chrono::duration_cast<std::chrono::milliseconds>(kDirectLandInterval - since).count() + 1;
    QTimer::singleShot(wait, [weak]() {
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (!self) {
            return;
        }
        self->_directLandQueued = false;
        self->_directLanded = std::chrono::steady_clock::now();
        self->landBake(true);
    });
}

void
USDTexturePaint::dropDirectPaintThrough(const RotoLayerPtr& session)
{
    std::list<std::shared_ptr<USDTexturePaintDirect>> paints;
    {
        std::lock_guard<std::mutex> lock(_directMutex);
        paints = _directPaints;
    }
    for (const std::shared_ptr<USDTexturePaintDirect>& direct : paints) {
        if (direct->session != session.get()) {
            continue;
        }
        std::lock_guard<std::mutex> lock(direct->mutex);
        direct->plates.clear();
        direct->throughSamplers.clear();
        direct->throughWarnings.clear();
    }
}

std::size_t
USDTexturePaint::getDirectPaintThroughPlateCountForTesting(const RotoLayerPtr& session) const
{
    std::list<std::shared_ptr<USDTexturePaintDirect>> paints;
    {
        std::lock_guard<std::mutex> lock(_directMutex);
        paints = _directPaints;
    }
    std::size_t count = 0;
    for (const std::shared_ptr<USDTexturePaintDirect>& direct : paints) {
        if (direct->session == session.get()) {
            std::lock_guard<std::mutex> lock(direct->mutex);
            count += direct->plates.size();
        }
    }

    return count;
}

void
USDTexturePaint::clearDirectJournalsForTesting()
{
    std::list<std::shared_ptr<USDTexturePaintDirect>> paints;
    {
        std::lock_guard<std::mutex> lock(_directMutex);
        paints = _directPaints;
    }
    for (const std::shared_ptr<USDTexturePaintDirect>& direct : paints) {
        std::lock_guard<std::mutex> lock(direct->mutex);
        for (USDTexturePaintDirect::Laid& laid : direct->laid) {
            if (laid.journal) {
                laid.journal->drop();
            }
        }
    }
}

bool
USDTexturePaint::paintDirectForTesting(const RotoLayerPtr& session,
                                       double time,
                                       ViewIdx view,
                                       const std::function<bool()>& cancelled,
                                       bool* pagesWritten,
                                       std::string* error)
{
    const std::shared_ptr<USDTexturePaintDirect> direct = findDirectPaint(session, nullptr, getTextureTime(time), view);
    if (!direct) {
        *error = "no Direct paint state";

        return false;
    }
    const bool painted = paintDirect(*direct, session, nullptr, false, cancelled, nullptr, error);
    std::lock_guard<std::mutex> lock(direct->mutex);
    const TexelPages::Painted pages = direct->pages ? direct->pages->sharePainted() : TexelPages::Painted();

    *pagesWritten = pages && !pages->empty();

    return painted;
}

quint64
USDTexturePaint::getDirectReplayCount() const
{
    return _directReplays.load();
}

bool
USDTexturePaint::isDirectSessionPublished(const RotoLayerPtr& session,
                                          double time,
                                          ViewIdx view) const
{
    if (!session) {
        return false;
    }
    std::vector<RotoDrawableItemPtr> items;
    std::vector<U64> hashes;
    const U64 strokes = getDirectStrokes(session, &items, &hashes);
    const U64 key = getDirectPaintKey(session, nullptr, getTextureTime(time), view);
    std::lock_guard<std::mutex> lock(_directMutex);
    for (const std::shared_ptr<USDTexturePaintDirect>& direct : _directPaints) {
        if ((direct->key == key) && (direct->session == session.get())) {
            const std::shared_ptr<const USDTexturePaintDirect::Published> published = direct->getPublished();

            return published && (published->strokes == strokes);
        }
    }

    return items.empty();
}

quint64
USDTexturePaint::getDirectPrivateReplayCount() const
{
    return _directPrivateReplays.load();
}

FramesNeededMap
USDTexturePaint::getFramesNeeded(double /*time*/,
                                 ViewIdx /*view*/)
{
    return FramesNeededMap();
}

void
USDTexturePaint::getRegionsOfInterest(double /*time*/,
                                      const RenderScale& /*scale*/,
                                      const RectD& /*outputRoD*/,
                                      const RectD& /*renderWindow*/,
                                      ViewIdx /*view*/,
                                      RoIMap* /*ret*/)
{
}

int
USDTexturePaint::getTileResolution() const
{
    return resolutionFromChoice(_tileResolution.lock(), kDefaultTileResolutionIndex);
}

int
USDTexturePaint::getBufferResolution() const
{
    return resolutionFromChoice(_bufferResolution.lock(), kDefaultBufferResolutionIndex);
}

double
USDTexturePaint::getTextureTime(double time) const
{
    if (getTextureMode() == eTextureModeAnimated) {
        return time;
    }
    int first = 1;
    int last = 1;
    getBakeFrames(&first, &last);

    return first;
}

void
USDTexturePaint::getBakeFrames(int* first,
                               int* last) const
{
    double projectFirst = 1.;
    double projectLast = 1.;
    AppInstancePtr app = getApp();

    if (app && app->getProject()) {
        app->getProject()->getFrameRange(&projectFirst, &projectLast);
    }
    *first = (int)std::floor(projectFirst);
    *last = (getTextureMode() == eTextureModeAnimated) ? std::max(*first, (int)std::floor(projectLast)) : *first;
}

bool
USDTexturePaint::hasFrameToken(const std::string& pattern)
{
    const std::vector<std::string> views;

    return expandFrame(pattern, views, 1) != expandFrame(pattern, views, 2);
}

bool
USDTexturePaint::bakedFilePath(const std::string& pattern,
                               const std::string& purpose,
                               int tile,
                               int frame,
                               std::string* path,
                               std::string* error) const
{
    std::vector<std::string> views;
    AppInstancePtr app = getApp();

    if (app && app->getProject()) {
        views = app->getProject()->getProjectViewNames();
    }

    return MaterialBake::purposePath(expandFrame(pattern, views, frame), purpose, tile, path, error);
}

int
USDTexturePaint::recordFrame(double time,
                             int firstFrame,
                             int lastFrame) const
{
    if (getTextureMode() != eTextureModeAnimated) {
        return firstFrame;
    }

    return std::clamp((int)std::floor(time + 0.5), firstFrame, std::max(firstFrame, lastFrame));
}

USDTexturePaint::OutputModeEnum
USDTexturePaint::getOutputMode() const
{
    KnobChoicePtr knob = _outputMode.lock();

    return (knob && (knob->getValue() == (int)eOutputModePaintOnly)) ? eOutputModePaintOnly : eOutputModeOverBase;
}

std::string
USDTexturePaint::paintOnlyPattern(const std::string& pattern)
{
    const std::string token("<UDIM>");
    const std::size_t at = pattern.find(token);

    if (at == std::string::npos) {
        return pattern;
    }
    std::string result = pattern;
    if ((at > 0) && ((pattern[at - 1] == '.') || (pattern[at - 1] == '_'))) {
        result.insert(at, std::string("paint") + pattern[at - 1]);
    } else {
        result.insert(at, ".paint.");
    }

    return result;
}

USDTexturePaint::FootprintEnum
USDTexturePaint::getFootprint() const
{
    KnobChoicePtr knob = _footprint.lock();

    return (knob && (knob->getValue() == (int)eFootprintView)) ? eFootprintView : eFootprintSurface;
}

USDTexturePaint::PaintModelEnum
USDTexturePaint::getPaintModel() const
{
    KnobChoicePtr knob = _paintModel.lock();

    return (knob && (knob->getValue() == (int)ePaintModelDirect)) ? ePaintModelDirect : ePaintModelBuffer;
}

USDTexturePaint::TextureModeEnum
USDTexturePaint::getTextureMode() const
{
    KnobChoicePtr knob = _textureMode.lock();

    return (knob && (knob->getValue() == (int)eTextureModeAnimated)) ? eTextureModeAnimated : eTextureModeStatic;
}

RotoLayerPtr
USDTexturePaint::addSession(const SceneRaster::ExplicitCamera& camera)
{
    RotoCurveContextPtr context = getNode()->getCurveContext();

    if (!context) {
        return RotoLayerPtr();
    }
    // A layer is added into the deepest selected layer; sessions belong directly under the base layer.
    context->clearSelection(RotoItem::eSelectionReasonOther);
    RotoLayerPtr layer = context->addLayer();
    setSessionCamera(layer, camera);
    setSessionFootprint(layer, getFootprint());
    setSessionPaintModel(layer, getPaintModel());
    (void)getSessionView(layer);

    return layer;
}

RotoLayerPtr
USDTexturePaint::getSessionOf(const RotoItem& item)
{
    RotoLayerPtr layer = item.getParentLayer();

    while (layer && (layer->getHierarchyLevel() > 1)) {
        layer = layer->getParentLayer();
    }
    if (!layer || (layer->getHierarchyLevel() != 1) || !sessionKnob<KnobBool>(layer, kUSDTexturePaintSessionParamFrozen)) {
        return RotoLayerPtr();
    }

    return layer;
}

bool
USDTexturePaint::isPaintTreeRoot(const RotoLayer& layer) const
{
    return (layer.getHierarchyLevel() == 1) && layer.getHostKnobByName(kUSDTexturePaintSessionParamFrozen);
}

NodePtr
USDTexturePaint::findSessionView(const RotoLayer* session) const
{
    std::lock_guard<std::mutex> lock(_viewsMutex);
    std::map<const RotoLayer*, SessionView>::const_iterator found = _views.find(session);

    return ((found != _views.end()) && !found->second.session.expired()) ? found->second.node : NodePtr();
}

NodePtr
USDTexturePaint::getPaintTreeSourceFor(const RotoDrawableItem& item) const
{
    RotoLayerPtr session = getSessionOf(item);

    return session ? findSessionView(session.get()) : NodePtr();
}

NodePtr
USDTexturePaint::getPaintTreeRevealSource(const RotoDrawableItem& item,
                                          int inputNb) const
{
    if (inputNb == 0) {
        return getPaintTreeSourceFor(item);
    }
    const RotoLayerPtr session = getSessionOf(item);

    return session ? findThroughView(session.get(), inputNb) : NodePtr();
}

NodePtr
USDTexturePaint::findThroughView(const RotoLayer* session,
                                 int inputNb) const
{
    std::lock_guard<std::mutex> lock(_viewsMutex);
    std::map<std::pair<const RotoLayer*, int>, SessionView>::const_iterator found = _throughViews.find(std::make_pair(session, inputNb));

    return ((found != _throughViews.end()) && !found->second.session.expired()) ? found->second.node : NodePtr();
}

std::string
USDTexturePaint::throughWarningText(const NodePtr& input,
                                    const std::string& reason)
{
    return QString::fromUtf8("%1: %2").arg(QString::fromStdString(input->getLabel_mt_safe()), QString::fromStdString(reason)).toStdString();
}

void
USDTexturePaint::collectBufferThroughWarnings(std::vector<std::string>* warnings) const
{
    const std::set<std::pair<const RotoLayer*, int>> reads = getPaintThroughReads();
    std::vector<std::pair<int, NodePtr>> views;
    {
        std::lock_guard<std::mutex> lock(_viewsMutex);
        for (std::map<std::pair<const RotoLayer*, int>, SessionView>::const_iterator it = _throughViews.begin(); it != _throughViews.end(); ++it) {
            const RotoLayerPtr session = it->second.session.lock();
            if (session && (getSessionPaintModel(session) != ePaintModelDirect) && reads.count(it->first)) {
                views.push_back(std::make_pair(it->first.second, it->second.node));
            }
        }
    }
    for (std::size_t i = 0; i < views.size(); ++i) {
        const NodePtr input = getNode()->getInput(views[i].first);
        if (!input || !views[i].second->hasPersistentMessage()) {
            continue;
        }
        QString message;
        int type = -1;
        views[i].second->getPersistentMessage(&message, &type, false);
        if (type != (int)eMessageTypeWarning) {
            continue;
        }
        const std::string text = throughWarningText(input, message.toStdString());
        if (std::find(warnings->begin(), warnings->end(), text) == warnings->end()) {
            warnings->push_back(text);
        }
    }
}

void
USDTexturePaint::syncThroughView(const RotoLayerPtr& session,
                                 int inputNb,
                                 const NodePtr& viewNode)
{
    USDTexturePaintThroughView* view = viewNode ? dynamic_cast<USDTexturePaintThroughView*>(viewNode->getEffectInstance().get()) : 0;
    SceneRaster::ExplicitCamera camera;

    if (!view || !getSessionCamera(session, &camera)) {
        return;
    }
    const PaintThrough::Knobs through = getPaintThroughKnobs(inputNb);
    view->beginChanges();
    view->setCamera(camera);
    view->setPrimPattern(_primPattern.getExpression());
    view->setMode(through.getMode());
    view->setCameraPath(through.camera.getPath());
    view->setFitMode(through.getFitMode());
    view->endChanges();

    const NodePtr scene = getNode()->getInput(0);
    if (viewNode->getInput(kUSDTexturePaintThroughViewInputScene) != scene) {
        viewNode->disconnectInput(kUSDTexturePaintThroughViewInputScene);
        if (scene) {
            viewNode->connectInputBase(scene, kUSDTexturePaintThroughViewInputScene);
        }
    }
    const NodePtr image = getNode()->getInput(inputNb);
    if (viewNode->getInput(kUSDTexturePaintThroughViewInputImage) != image) {
        viewNode->disconnectInput(kUSDTexturePaintThroughViewInputImage);
        if (image) {
            viewNode->connectInputBase(image, kUSDTexturePaintThroughViewInputImage);
        }
    }
}

bool
USDTexturePaint::reconcileThroughViews()
{
    AppInstancePtr app = getApp();
    if (!app) {
        return false;
    }
    bool changed = false;
    std::vector<NodePtr> doomed;
    std::vector<std::tuple<RotoLayerPtr, int, NodePtr>> live;
    const std::list<RotoLayerPtr> sessions = getSessions();

    {
        std::lock_guard<std::mutex> lock(_viewsMutex);
        for (std::map<std::pair<const RotoLayer*, int>, SessionView>::iterator it = _throughViews.begin(); it != _throughViews.end();) {
            if (it->second.session.expired() || !getNode()->getInput(it->first.second)) {
                doomed.push_back(it->second.node);
                _throughViews.erase(it++);
            } else {
                ++it;
            }
        }
    }
    for (const NodePtr& node : doomed) {
        node->destroyNode(false, false);
        changed = true;
    }
    for (const RotoLayerPtr& session : sessions) {
        if (!sessionKnob<KnobBool>(session, kUSDTexturePaintSessionParamFrozen)) {
            continue;
        }
        for (int i = 0; i < kPaintThroughInputCount; ++i) {
            const int inputNb = kFirstPaintThroughInput + i;
            if (!getNode()->getInput(inputNb)) {
                continue;
            }
            NodePtr viewNode = findThroughView(session.get(), inputNb);
            if (!viewNode) {
                CreateNodeArgs args(PLUGINID_NATRON_USDTEXTUREPAINTTHROUGHVIEW, NodeCollectionPtr());
                args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
                args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
                args.setProperty<bool>(kCreateNodeArgsPropTrustPluginID, true);
                args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName,
                                              getNode()->getScriptName_mt_safe() + "_" + session->getScriptName() + "_Bg" + std::to_string(inputNb + 1) + "View");
                args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
                viewNode = app->createNode(args);
                if (!viewNode) {
                    continue;
                }
                SessionView entry;
                entry.session = session;
                entry.node = viewNode;
                {
                    std::lock_guard<std::mutex> lock(_viewsMutex);
                    _throughViews[std::make_pair(session.get(), inputNb)] = entry;
                }
                changed = true;
            }
            live.push_back(std::make_tuple(session, inputNb, viewNode));
        }
    }
    for (const std::tuple<RotoLayerPtr, int, NodePtr>& view : live) {
        syncThroughView(std::get<0>(view), std::get<1>(view), std::get<2>(view));
    }

    return changed;
} // USDTexturePaint::reconcileThroughViews

void
USDTexturePaint::syncSessionView(const RotoLayerPtr& session,
                                 const NodePtr& viewNode)
{
    USDTexturePaintView* view = viewNode ? dynamic_cast<USDTexturePaintView*>(viewNode->getEffectInstance().get()) : 0;
    SceneRaster::ExplicitCamera camera;

    if (!view || !getSessionCamera(session, &camera)) {
        return;
    }
    view->beginChanges();
    view->setCamera(camera);
    view->setPrimPattern(_primPattern.getExpression());
    KnobStringPtr uvPrimvar = _uvPrimvar.lock();
    view->setUvPrimvar(uvPrimvar ? uvPrimvar->getValue() : std::string("st"));
    const AppInstancePtr app = getApp();
    const double now = (app && app->getTimeLine()) ? (double)app->getTimeLine()->currentFrame() : 1.;
    view->setBase(getViewBaseFiles(getTextureTime(now)), getTileResolution());
    view->setPaintOnly(getOutputMode() == eOutputModePaintOnly);
    view->endChanges();

    const NodePtr scene = getNode()->getInput(0);
    if (viewNode->getInput(0) != scene) {
        viewNode->disconnectInput(0);
        if (scene) {
            viewNode->connectInputBase(scene, 0);
        }
    }
}

NodePtr
USDTexturePaint::ensureSessionView(const RotoLayerPtr& session,
                                   bool* created)
{
    *created = false;
    if (!session || (session->getHierarchyLevel() != 1) || !sessionKnob<KnobBool>(session, kUSDTexturePaintSessionParamFrozen)) {
        return NodePtr();
    }
    NodePtr viewNode = findSessionView(session.get());
    if (!viewNode) {
        AppInstancePtr app = getApp();
        if (!app) {
            return NodePtr();
        }
        CreateNodeArgs args(PLUGINID_NATRON_USDTEXTUREPAINTVIEW, NodeCollectionPtr());
        args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
        args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
        args.setProperty<bool>(kCreateNodeArgsPropTrustPluginID, true);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName,
                                      getNode()->getScriptName_mt_safe() + "_" + session->getScriptName() + "_View");
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        viewNode = app->createNode(args);
        if (!viewNode) {
            return NodePtr();
        }
        std::lock_guard<std::mutex> lock(_viewsMutex);
        for (std::map<const RotoLayer*, SessionView>::iterator it = _views.begin(); it != _views.end();) {
            if (it->second.session.expired()) {
                _views.erase(it++);
            } else {
                ++it;
            }
        }
        SessionView entry;
        entry.session = session;
        entry.node = viewNode;
        _views[session.get()] = entry;
        *created = true;
    }
    syncSessionView(session, viewNode);

    return viewNode;
} // USDTexturePaint::ensureSessionView

NodePtr
USDTexturePaint::getSessionView(const RotoLayerPtr& session)
{
    bool created = false;
    NodePtr viewNode = ensureSessionView(session, &created);

    if (created) {
        (void)reconcileThroughViews();
        RotoContextPtr context = getNode()->getRotoContext();
        if (context) {
            context->refreshRotoPaintTree();
        }
    }

    return viewNode;
}

void
USDTexturePaint::syncSessionViews()
{
    std::vector<std::pair<RotoLayerPtr, NodePtr>> views;
    {
        std::lock_guard<std::mutex> lock(_viewsMutex);
        for (std::map<const RotoLayer*, SessionView>::const_iterator it = _views.begin(); it != _views.end(); ++it) {
            RotoLayerPtr session = it->second.session.lock();
            if (session) {
                views.push_back(std::make_pair(session, it->second.node));
            }
        }
    }
    for (const std::pair<RotoLayerPtr, NodePtr>& view : views) {
        syncSessionView(view.first, view.second);
    }

    std::vector<std::tuple<RotoLayerPtr, int, NodePtr>> throughViews;
    {
        std::lock_guard<std::mutex> lock(_viewsMutex);
        for (std::map<std::pair<const RotoLayer*, int>, SessionView>::const_iterator it = _throughViews.begin(); it != _throughViews.end(); ++it) {
            RotoLayerPtr session = it->second.session.lock();
            if (session) {
                throughViews.push_back(std::make_tuple(session, it->first.second, it->second.node));
            }
        }
    }
    for (const std::tuple<RotoLayerPtr, int, NodePtr>& view : throughViews) {
        syncThroughView(std::get<0>(view), std::get<1>(view), std::get<2>(view));
    }
}

void
USDTexturePaint::quitBackgroundWork(bool /*blocking*/)
{
    std::list<std::shared_ptr<USDTexturePaintDirect>> paints;
    {
        std::lock_guard<std::mutex> lock(_directMutex);
        paints.swap(_directPaints);
    }
    paints.clear();
    _directPainting = nullptr;
    _directPenDown = false;
    _directCatchUpPosted = false;
    if (!_baker) {
        return;
    }
    // Even a blocking quit does not wait: the bake's work keeps the node alive until it returns,
    // and Node::deactivate() calls this on the main thread.
    _baker->requestStop(true);
    ++_directStops;
    std::lock_guard<std::mutex> lock(_pendingSessionBakesMutex);
    _pendingSessionBakes.clear();
}

void
USDTexturePaint::onScriptNameChanged(const std::string& fullyQualifiedName)
{
    USDTexturePaintFileQueue::setOwnerName(_bakeOwnerId, fullyQualifiedName);
    NativeEffectBase::onScriptNameChanged(fullyQualifiedName);
}

void
USDTexturePaint::setUndoCommandSinkForTesting(const std::function<void(const UndoCommandPtr&)>& sink)
{
    _undoSinkForTesting = sink;
}

void
USDTexturePaint::onInputChanged(int inputNo)
{
    if (reconcileThroughViews()) {
        RotoContextPtr context = getNode()->getRotoContext();
        if (context) {
            context->refreshRotoPaintTree();
        }
    }
    syncSessionViews();
    NativeEffectBase::onInputChanged(inputNo);
    scheduleCameraMenuRefresh();
}

void
USDTexturePaint::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleCameraMenuRefresh();
}

void
USDTexturePaint::scheduleCameraMenuRefresh()
{
    if (_cameraMenuRefreshPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
    QMetaObject::invokeMethod(this, [this]() {
        _cameraMenuRefreshPending = false;
        for (int i = 0; i < kPaintThroughInputCount; ++i) {
            (void)refreshPaintThroughCameraMenu(kFirstPaintThroughInput + i);
        } }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
USDTexturePaint::refreshPaintThroughCameraMenu(int inputNb)
{
    const int index = inputNb - kFirstPaintThroughInput;
    if ((index < 0) || (index >= kPaintThroughInputCount)) {
        return std::shared_ptr<SceneMenuJob>();
    }
    SceneMenuRefresh& refresh = _cameraMenuRefresh[index];
    bool noViewer = false;
    const SceneEvaluationContext viewerContext = refresh.getContext(this, &noViewer);
    const EffectInstancePtr input = getInput(0);
    const double time = getCurrentTime();
    SceneEvaluationContext context = viewerContext;
    if (input) {
        context = SceneNodeAuthoring::getCameraMenuContext(viewerContext, _paintThrough[index].camera.getPath());
        if (!context.hasSameLoadSet(viewerContext)) {
            context.id = refresh.getMappedContextId();
        }
        context.reach = std::make_shared<SceneLoadReach>();
    }
    SceneMenuRefresh::WorkFunc work = [weakInput = EffectInstanceWPtr(input), time, context](const SceneMenuJob& job,
                                                                                             SceneMenuJob::Result* result) {
        result->lists.resize(1);
        // The menu lists what the whole stage holds.
        if (context.reach) {
            context.reach->add(std::vector<std::string>(1, std::string("/")));
        }
        ScenePayload scene;
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::borrowMenuScene(weakInput, time, context, job, &scene, &lease)) {
            return;
        }
        for (const PXR_NS::SdfPath& path : HydraRender::cameraPaths(lease.getStage())) {
            result->lists[0].push_back(path.GetString());
        }
        result->unsearched = SceneNodeAuthoring::countMenuUnsearched(lease.getStage(), context);
    };

    return refresh.start(this, context, noViewer, work, [this, inputNb](const std::shared_ptr<SceneMenuJob>& job) { applyPaintThroughCameraMenu(inputNb, job); });
}

void
USDTexturePaint::applyPaintThroughCameraMenu(int inputNb,
                                             const std::shared_ptr<SceneMenuJob>& job)
{
    const int index = inputNb - kFirstPaintThroughInput;
    if ((index < 0) || (index >= kPaintThroughInputCount) || !_cameraMenuRefresh[index].take(job)) {
        return;
    }
    const SceneMenuJob::Result result = job->getResult();
    _paintThrough[index].camera.refreshMenu(result.lists.empty() ? std::vector<std::string>() : result.lists[0], true, result.unsearched, job->hasNoViewer());
}

bool
USDTexturePaint::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread)
{
    const KnobStringPtr primPattern = _primPattern.getKnob();
    const KnobIPtr viewKnobs[] = {
        primPattern,
        _uvPrimvar.lock(),
        _tileResolution.lock(),
        _bakeInputsPath.lock(),
        _bakeOutputPath.lock(),
    };
    if (k && (std::find_if(std::begin(viewKnobs), std::end(viewKnobs), [k](const KnobIPtr& knob) {
                  return knob.get() == k;
              })
              != std::end(viewKnobs))) {
        syncSessionViews();
    }
    for (int i = 0; k && (i < kPaintThroughInputCount); ++i) {
        const PaintThrough::Knobs& through = _paintThrough[i];
        if ((k == through.mode.lock().get()) || (k == through.camera.path.lock().get()) || (k == through.fitMode.lock().get())) {
            syncSessionViews();
            break;
        }
    }
    for (int i = 0; i < kPaintThroughInputCount; ++i) {
        bool menuStale = false;
        if (k && _paintThrough[i].camera.knobChanged(k, reason, &menuStale)) {
            if (menuStale) {
                (void)refreshPaintThroughCameraMenu(kFirstPaintThroughInput + i);
            }

            return true;
        }
    }
    KnobChoicePtr outputMode = _outputMode.lock();
    if (outputMode && (k == outputMode.get())) {
        syncSessionViews();
    }
    KnobStringPtr bakedOutput = _bakedOutput.lock();
    if (bakedOutput && (k == bakedOutput.get())) {
        refreshOutputModeLock();
    }
    KnobChoicePtr textureMode = _textureMode.lock();
    if (textureMode && (k == textureMode.get())) {
        syncStrokeLifetimes();
        if (getTextureMode() == eTextureModeAnimated) {
            for (const KnobOutputFilePtr& path : { _bakeInputsPath.lock(), _bakeOutputPath.lock() }) {
                const std::string value = path ? path->getValue() : std::string();
                if (path && !value.empty() && !hasFrameToken(value)) {
                    const std::size_t dot = value.find_last_of('.');
                    const std::size_t slash = value.find_last_of("/\\");
                    const bool hasExtension = (dot != std::string::npos) && ((slash == std::string::npos) || (dot > slash));
                    path->setValue(hasExtension ? value.substr(0, dot) + ".####" + value.substr(dot) : value + ".####");
                }
            }
        }
        syncSessionViews();
    }
    KnobChoicePtr paintModel = _paintModel.lock();
    if (paintModel && (k == paintModel.get()) && _viewInteract) {
        (void)_viewInteract->closeSession(time);

        return true;
    }
    KnobButtonPtr bakeOutputButton = _bakeOutput.lock();
    if (bakeOutputButton && (k == bakeOutputButton.get())) {
        (void)enqueueBakeOutput(time, ViewIdx(0));

        return true;
    }
    KnobButtonPtr bake = _bakeInputs.lock();
    if (bake && (k == bake.get())) {
        (void)enqueueBakeInputs(time, ViewIdx(0));

        return true;
    }
    bool paintRet = false;
    if (k && _paintInteract) {
        const RotoToolEnum toolBefore = _paintInteract->selectedTool;
        if (_paintInteract->onKnobChanged(k, time, &paintRet)) {
            if (_viewInteract && (_paintInteract->selectedTool != toolBefore)) {
                _viewInteract->onToolChanged(time);
            }

            return paintRet;
        }
    }

    return NativeEffectBase::knobChanged(k, reason, view, time, originatedFromMainThread);
}

USDTexturePaintBaker*
USDTexturePaint::getBaker()
{
    if (!_baker) {
        _baker.reset(new USDTexturePaintBaker);
        _bakerThread = _baker.get();
    }

    return _baker.get();
}

bool
USDTexturePaint::isBaking() const
{
    return _baker && _baker->isBaking();
}

bool
USDTexturePaint::isShowingBakeProgress() const
{
    return _baker && _baker->isShowingProgress();
}

quint64
USDTexturePaint::getBakeGeneration() const
{
    return _baker ? _baker->getGeneration() : 0;
}

bool
USDTexturePaint::isSessionBakePending(const RotoLayerPtr& session) const
{
    if (!session) {
        return false;
    }
    std::lock_guard<std::mutex> lock(_pendingSessionBakesMutex);

    return (_pendingSessionBakes.find(session.get()) != _pendingSessionBakes.end());
}

void
USDTexturePaint::landBake(bool ok)
{
    KnobIntPtr generation = _bakeGeneration.lock();

    if (ok && generation) {
        generation->setValue((int)getBakeGeneration());
    }
}

std::weak_ptr<USDTexturePaint>
USDTexturePaint::weakSelf()
{
    return std::static_pointer_cast<USDTexturePaint>(shared_from_this());
}

namespace {
// Tells the baker's progress and cancellation to the worker bodies, which know neither the baker nor Qt signals.
template <typename Control>
Control
makeControl(USDTexturePaintBaker::Context& context)
{
    Control control;

    control.cancelled = [&context]() -> bool {
        return context.cancelled();
    };
    control.progress = [&context](double fraction, const QString& label) {
        context.progress(fraction, label);
    };

    return control;
}
} // anon namespace

// The effect alone does not keep its node, and the node's teardown expects the main thread: both
// stay alive until the baker releases them there.
static bool
holdForBake(const std::shared_ptr<USDTexturePaint>& self,
            USDTexturePaintBaker::Context& context)
{
    if (!self) {
        return false;
    }
    const NodePtr node = self->getNode();
    if (!node) {
        return false;
    }
    context.keepAlive(node);
    context.keepAlive(self);

    return true;
}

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
    const std::weak_ptr<USDTexturePaint> weak = weakSelf();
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

    return getBaker()->enqueue(bake);
}

namespace {
struct SnapshotHop {
    std::mutex mutex;
    std::condition_variable changed;
    bool ran = false;
    bool ok = false;
    bool abandoned = false;
};
} // anon namespace

bool
USDTexturePaint::awaitBakeOutputSnapshot(const std::weak_ptr<USDTexturePaint>& weak,
                                         const std::shared_ptr<BakeOutputRun>& run,
                                         const std::function<bool()>& cancelled)
{
    QCoreApplication* app = QCoreApplication::instance();

    if (!app) {
        return false;
    }
    const std::shared_ptr<SnapshotHop> hop = std::make_shared<SnapshotHop>();
    // Posted after the completions of every bake that ran before this one, so that the sessions
    // they froze are seen frozen; the sessions are read there, never on this thread.
    QMetaObject::invokeMethod(app, [weak, run, hop]() {
        std::lock_guard<std::mutex> lock(hop->mutex);
        if (hop->abandoned) {
            return;
        }
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (self) {
            self->snapshotBakeOutput(run.get(), true);
        }
        hop->ok = bool(self);
        hop->ran = true;
        hop->changed.notify_all(); }, Qt::QueuedConnection);
    // Holds this baker, and every bake queued behind it, until the main loop takes the snapshot.
    std::unique_lock<std::mutex> lock(hop->mutex);
    while (!hop->ran) {
        if (cancelled()) {
            hop->abandoned = true;

            return false;
        }
        hop->changed.wait_for(lock, std::chrono::milliseconds(20));
    }

    return hop->ok;
}

bool
USDTexturePaint::enqueueBakeOutput(double time,
                                   ViewIdx view)
{
    std::shared_ptr<BakeOutputRun> run = std::make_shared<BakeOutputRun>();
    std::string error;

    if (!prepareBakeOutput(time, view, run.get(), &error)) {
        setPersistentMessage(eMessageTypeError, error);

        return false;
    }
    // A bake whose completion never runs, because the node stopped baking first, has written files
    // no record names and no undo step owns: they are put back as they were.
    // Dropped, in turn, by the baker after the bake's work returned, so that the rollback is
    // submitted after the bake's last file step; dropped at the latest by shutdownAll().
    struct Owner {
        std::shared_ptr<BakeOutputFiles> files;
        std::shared_ptr<std::atomic<std::uint64_t>> epoch;
        std::weak_ptr<USDTexturePaint> node;
        std::shared_ptr<std::atomic<int>> pending;
        bool adopted = false;
        ~Owner()
        {
            if (!adopted) {
                (void)enqueueBakeOutputRollback(files, epoch, node);
            }
            // After the rollback is submitted, so that a synchronous Bake Output allowed from now on follows it.
            --*pending;
        }
    };
    const std::weak_ptr<USDTexturePaint> weak = weakSelf();
    std::shared_ptr<Owner> owner = std::make_shared<Owner>();
    owner->files = run->undoFiles;
    owner->epoch = _tileEpoch;
    owner->node = weak;
    owner->pending = _pendingBakeOutputs;
    ++*_pendingBakeOutputs;
    std::shared_ptr<std::string> failure = std::make_shared<std::string>();
    USDTexturePaintBaker::Bake bake;
    bake.label = tr("Baking output");
    bake.work = [weak, run, failure](USDTexturePaintBaker::Context& context) -> bool {
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (!holdForBake(self, context) || !awaitBakeOutputSnapshot(weak, run, [&context]() { return context.cancelled(); })) {
            return false;
        }
        BakeControl control = makeControl<BakeControl>(context);

        return self->runBakeOutput(*run, control, failure.get());
    };
    bake.completion = [weak, run, failure, owner](bool ok) {
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (!self) {
            return;
        }
        if (!ok) {
            self->setPersistentMessage(eMessageTypeError, failure->empty() ? tr("The painted texture could not be baked.").toStdString() : *failure);
            self->landBake(false);

            return;
        }
        // Frozen, a session changed since it was rendered would show what the files lack; live,
        // what they hold twice. Unadopted, the files go back.
        if (!self->isBakeOutputSnapshotCurrent(*run)) {
            const bool modeChanged = run->paintOnly != (self->getOutputMode() == eOutputModePaintOnly);
            self->setPersistentMessage(eMessageTypeError, modeChanged ? tr("Output Mode was changed while this Bake Output baked, so its files were put back: bake the output again.").toStdString() : tr("A session this Bake Output baked was changed while it baked, so its files were put back: bake the output again.").toStdString());
            self->landBake(false);

            return;
        }
        BakeOutputState state;
        self->applyBakeOutput(*run, &state);
        self->clearPersistentMessage(false);
        self->landBake(true);
        owner->adopted = true;
        settleBakeOutputFiles(*run->undoFiles);
        const UndoCommandPtr command = std::make_shared<USDTexturePaintBakeOutputUndoCommand>(self->getNode(), state, run->undoFiles);
        if (self->_undoSinkForTesting) {
            command->redo();
            self->_undoSinkForTesting(command);
        } else {
            self->pushUndoCommand(command);
        }
    };

    return getBaker()->enqueue(bake);
}

bool
USDTexturePaint::runSessionBake(double time,
                                ViewIdx view,
                                const BakeControl& control,
                                std::string* error)
{
    time = getTextureTime(time);
    AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    KnobStringPtr uvPrimvar = _uvPrimvar.lock();
    const std::string primvar = uvPrimvar ? uvPrimvar->getValue() : std::string();
    InputScene scene;

    if (!openInputScene(getInput(0), time, view, fps, &scene, error)) {
        return false;
    }
    if (!scene.stage) {
        return true;
    }
    const PXR_NS::TfToken stName(primvar.empty() ? std::string("st") : primvar);
    std::vector<PXR_NS::SdfPath> meshes;
    if (!USDTexturePaintCache::matchedMeshes(scene.stage, _primPattern.getExpression(), stName, &meshes, error)) {
        return false;
    }
    std::set<int> tiles;
    for (const PXR_NS::SdfPath& mesh : meshes) {
        if (!SceneRaster::udimTiles(scene.stage, mesh, stName, scene.time, &tiles, error)) {
            return false;
        }
    }
    LiveTextureStore::instance().prepare(SceneOps::getLiveTextures(scene.scene), time);
    const std::list<ImageLayerDesc> planes = getOutputPlanes(time, view);
    double tilesDone = 0.;
    for (int tile : tiles) {
        if (control.cancelled && control.cancelled()) {
            return false;
        }
        if (control.progress) {
            control.progress(tilesDone / (double)tiles.size(), tr("Baking session, tile %1").arg(tile));
        }
        std::vector<std::string> paths;
        std::string note;
        if (!ensureTiles(time, view, tile, planes, &paths, &note, error, control.cancelled)) {
            return false;
        }
        tilesDone += 1.;
    }

    return true;
}

bool
USDTexturePaint::enqueueSessionBake(const RotoLayerPtr& session,
                                    double time,
                                    ViewIdx view)
{
    if (!session) {
        return false;
    }
    const RotoLayer* key = session.get();
    std::shared_ptr<std::string> failure = std::make_shared<std::string>();
    USDTexturePaintBaker::Bake bake;
    bake.label = tr("Baking session");
    const std::weak_ptr<USDTexturePaint> weak = weakSelf();
    bake.work = [weak, failure, time, view](USDTexturePaintBaker::Context& context) -> bool {
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (!holdForBake(self, context)) {
            return false;
        }
        BakeControl control = makeControl<BakeControl>(context);

        return self->runSessionBake(time, view, control, failure.get());
    };
    bake.completion = [weak, failure, key](bool ok) {
        const std::shared_ptr<USDTexturePaint> self = weak.lock();
        if (!self) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(self->_pendingSessionBakesMutex);
            std::map<const RotoLayer*, int>::iterator it = self->_pendingSessionBakes.find(key);
            if ((it != self->_pendingSessionBakes.end()) && (--it->second <= 0)) {
                self->_pendingSessionBakes.erase(it);
            }
        }
        if (!ok && !failure->empty()) {
            self->setPersistentMessage(eMessageTypeError, *failure);
        }
        self->landBake(ok);
    };
    {
        std::lock_guard<std::mutex> lock(_pendingSessionBakesMutex);
        ++_pendingSessionBakes[key];
    }
    if (!getBaker()->enqueue(bake)) {
        std::lock_guard<std::mutex> lock(_pendingSessionBakesMutex);
        if (--_pendingSessionBakes[key] <= 0) {
            _pendingSessionBakes.erase(key);
        }

        return false;
    }

    return true;
}

void
USDTexturePaint::getSessionBufferSize(const RotoLayerPtr& session,
                                      int* width,
                                      int* height) const
{
    SceneRaster::ExplicitCamera camera;
    const double aspect = getSessionCamera(session, &camera) ? camera.aspect : 1.;
    const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
    const RectI pixels = bounds.toPixelEnclosing(USDTexturePaintView::bufferMipmapLevel(getBufferResolution()), 1.);

    *width = pixels.width();
    *height = pixels.height();
}

namespace {
/**
 * The plane image holds over pixels as 4 floats per pixel, zero outside rendered, the part of
 * pixels the render covered. ok is renderNodeImageIfAny()'s result: with a null image it means the
 * node has nothing over pixels, all zeros. A failed render fails, with *error empty when abortInfo
 * was aborted: a buffer of zeros would be cached as paint that erased the texture.
 **/
bool
readPlane(bool ok,
          const ImagePtr& image,
          const RectI& pixels,
          const RectI& rendered,
          const AbortableRenderInfoPtr& abortInfo,
          std::vector<float>* rgba,
          std::string* error)
{
    const std::size_t width = (std::size_t)pixels.width();

    rgba->clear();
    if (ok && !image) {
        rgba->assign(width * (std::size_t)pixels.height() * 4, 0.f);

        return true;
    }
    if (!ok || !image) {
        if (abortInfo && abortInfo->isAborted()) {
            error->clear();
        } else {
            *error = QObject::tr("The paint buffer could not be rendered.").toStdString();
        }

        return false;
    }
    if (image->getBitDepth() != eImageBitDepthFloat) {
        *error = QObject::tr("The paint buffer did not render in floating point.").toStdString();

        return false;
    }
    const RectI area = pixels.intersect(rendered);
    if (area.isNull() || !image->getBounds().contains(area)) {
        *error = QObject::tr("The paint buffer rendered over the wrong area.").toStdString();

        return false;
    }
    rgba->assign(width * (std::size_t)pixels.height() * 4, 0.f);
    const int nComps = (int)image->getComponentsCount();
    Image::ReadAccess access(image.get());
    for (int y = area.y1; y < area.y2; ++y) {
        for (int x = area.x1; x < area.x2; ++x) {
            const float* in = reinterpret_cast<const float*>(access.pixelAt(x, y));
            if (!in) {
                continue;
            }
            float* out = rgba->data() + ((std::size_t)(y - pixels.y1) * width + (std::size_t)(x - pixels.x1)) * 4;
            for (int c = 0; (c < nComps) && (c < 4); ++c) {
                out[c] = in[c];
            }
        }
    }

    return true;
}
} // anon namespace

bool
USDTexturePaint::renderSessionBuffer(const RotoLayerPtr& session,
                                     const ImageLayerDesc& plane,
                                     double time,
                                     ViewIdx view,
                                     SessionBuffer* buffer,
                                     std::string* error)
{
    NodePtr viewNode = getSessionView(session);

    if (!viewNode) {
        *error = tr("The layer is not a session of this node.").toStdString();

        return false;
    }

    return renderSessionBufferFrom(viewNode, session, plane, time, view, buffer, error);
}

bool
USDTexturePaint::renderSessionBufferFrom(const NodePtr& viewNode,
                                         const RotoLayerPtr& session,
                                         const ImageLayerDesc& plane,
                                         double time,
                                         ViewIdx view,
                                         SessionBuffer* buffer,
                                         std::string* error,
                                         const AbortableRenderInfoPtr& abortInfo)
{
    ++_sessionRenders;
    syncStrokeLifetimes();
    SceneRaster::ExplicitCamera camera;
    (void)getSessionCamera(session, &camera);
    const unsigned int level = USDTexturePaintView::bufferMipmapLevel(getBufferResolution());
    const RectI pixels = USDTexturePaintView::paintSpaceBounds(camera.aspect).toPixelEnclosing(level, 1.);
    const std::size_t count = (std::size_t)pixels.width() * (std::size_t)pixels.height();

    buffer->width = pixels.width();
    buffer->height = pixels.height();

    RectI rendered;
    std::vector<float> base;
    ImagePtr baseImage;
    const bool baseOk = renderNodeImageIfAny(viewNode, time, view, level, pixels, plane, &baseImage, &rendered, abortInfo);
    if (!readPlane(baseOk, baseImage, pixels, rendered, abortInfo, &base, error)) {
        return false;
    }
    baseImage.reset();
    buffer->touched.assign(count, 0);

    KnobLayerSelect* layerKnob = dynamic_cast<KnobLayerSelect*>(getNode()->getLayerKnob().get());
    const std::string target = layerKnob ? layerKnob->getLayer() : std::string(kNatronColorLayerID);
    const bool painted = (ImageLayerDesc::isColorLayer(target) && plane.isColorLayer()) || (target == plane.getLayerID());

    // The top of the session's strokes is the merge of its last item in render order.
    NodePtr top;
    if (painted) {
        RotoCurveContextPtr context = getNode()->getCurveContext();
        const std::list<RotoDrawableItemPtr> items = context ? context->getCurvesByRenderOrder(false) : std::list<RotoDrawableItemPtr>();
        for (const RotoDrawableItemPtr& item : items) {
            if (item && (getSessionOf(*item) == session) && item->getMergeNode()) {
                top = item->getMergeNode();
            }
        }
    }
    if (!top) {
        buffer->rgba.swap(base);

        return true;
    }
    if (abortInfo && abortInfo->isAborted()) {
        error->clear();

        return false;
    }
    ImagePtr strokesImage;
    const bool strokesOk = renderNodeImageIfAny(top, time, view, level, pixels, plane, &strokesImage, &rendered, abortInfo);
    // The strokes are merged over the view, so a render with nothing in it means nothing was
    // drawn rather than paint of transparent black over the whole texture.
    const bool strokesEmpty = strokesOk && !strokesImage;
    std::vector<float> strokes;
    if (!strokesEmpty && !readPlane(strokesOk, strokesImage, pixels, rendered, abortInfo, &strokes, error)) {
        return false;
    }
    strokesImage.reset();

    bool selected[4] = { true, true, true, true };
    const std::vector<std::string> channels = layerKnob ? layerKnob->getChannels() : std::vector<std::string>();
    if (!channels.empty()) {
        const std::vector<std::string>& names = plane.getChannels();
        for (int c = 0; c < 4; ++c) {
            const bool exists = (std::size_t)c < names.size();
            selected[c] = exists && (std::find(channels.begin(), channels.end(), names[(std::size_t)c]) != channels.end());
        }
    }

    return layStrokesOverBase(base, strokesEmpty ? NULL : &strokes, selected, buffer, error);
} // USDTexturePaint::renderSessionBufferFrom

bool
USDTexturePaint::layStrokesOverBase(std::vector<float>& base,
                                    const std::vector<float>* strokes,
                                    const bool selected[4],
                                    SessionBuffer* buffer,
                                    std::string* error)
{
    if (strokes && (strokes->size() != base.size())) {
        *error = tr("The session's strokes rendered %1 values where its view rendered %2.").arg((qulonglong)strokes->size()).arg((qulonglong)base.size()).toStdString();

        return false;
    }
    const std::size_t count = base.size() / 4;

    buffer->touched.assign(count, 0);
    if (!strokes) {
        buffer->rgba.swap(base);

        return true;
    }
    buffer->rgba = *strokes;
    for (std::size_t i = 0; i < count; ++i) {
        float* out = buffer->rgba.data() + i * 4;
        const float* in = base.data() + i * 4;
        for (int c = 0; c < 4; ++c) {
            if (!selected[c]) {
                out[c] = in[c];
            } else if (out[c] != in[c]) {
                buffer->touched[i] = 1;
            }
        }
    }

    return true;
}

std::list<RotoLayerPtr>
USDTexturePaint::getSessions() const
{
    std::list<RotoLayerPtr> sessions;
    RotoCurveContextPtr context = getNode()->getCurveContext();

    if (!context) {
        return sessions;
    }
    // Render threads list the sessions too, so this reads only the MT-safe accessors.
    RotoLayerPtr base = context->getBaseLayer();
    if (!base) {
        return sessions;
    }
    for (const RotoItemPtr& item : base->getItems_mt_safe()) {
        RotoLayerPtr child = std::dynamic_pointer_cast<RotoLayer>(item);
        if (child && sessionKnob<KnobBool>(child, kUSDTexturePaintSessionParamFrozen)) {
            sessions.push_back(child);
        }
    }

    return sessions;
}

bool
USDTexturePaint::getSessionCamera(const RotoLayerPtr& layer,
                                  SceneRaster::ExplicitCamera* camera)
{
    KnobDoublePtr cameraToWorld = sessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamCameraToWorld);
    KnobDoublePtr viewHeight = sessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamViewHeight);
    KnobDoublePtr aspect = sessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamAspect);
    KnobBoolPtr orthographic = sessionKnob<KnobBool>(layer, kUSDTexturePaintSessionParamOrthographic);
    KnobDoublePtr nearClip = sessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamNearClip);
    KnobDoublePtr farClip = sessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamFarClip);

    if (!cameraToWorld || !viewHeight || !aspect || !orthographic || !nearClip || !farClip) {
        return false;
    }
    for (int i = 0; i < 16; ++i) {
        camera->cameraToWorld[i] = cameraToWorld->getValue(i);
    }
    camera->viewHeight = viewHeight->getValue();
    camera->aspect = aspect->getValue();
    camera->orthographic = orthographic->getValue();
    camera->nearClip = nearClip->getValue();
    camera->farClip = farClip->getValue();

    return true;
}

void
USDTexturePaint::setSessionCamera(const RotoLayerPtr& layer,
                                  const SceneRaster::ExplicitCamera& camera)
{
    KnobDoublePtr cameraToWorld = sessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamCameraToWorld);
    KnobDoublePtr viewHeight = sessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamViewHeight);
    KnobDoublePtr aspect = sessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamAspect);
    KnobBoolPtr orthographic = sessionKnob<KnobBool>(layer, kUSDTexturePaintSessionParamOrthographic);
    KnobDoublePtr nearClip = sessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamNearClip);
    KnobDoublePtr farClip = sessionKnob<KnobDouble>(layer, kUSDTexturePaintSessionParamFarClip);

    if (cameraToWorld) {
        for (int i = 0; i < 16; ++i) {
            cameraToWorld->setValue(camera.cameraToWorld[i], ViewSpec::all(), i);
        }
    }
    if (viewHeight) {
        viewHeight->setValue(camera.viewHeight);
    }
    if (aspect) {
        aspect->setValue(camera.aspect);
    }
    if (orthographic) {
        orthographic->setValue(camera.orthographic);
    }
    if (nearClip) {
        nearClip->setValue(camera.nearClip);
    }
    if (farClip) {
        farClip->setValue(camera.farClip);
    }

    RotoCurveContextPtr context = layer ? layer->getContext() : RotoCurveContextPtr();
    NodePtr host = context ? context->getNode() : NodePtr();
    USDTexturePaint* effect = host ? dynamic_cast<USDTexturePaint*>(host->getEffectInstance().get()) : 0;
    NodePtr viewNode = effect ? effect->findSessionView(layer.get()) : NodePtr();
    if (viewNode) {
        effect->syncSessionView(layer, viewNode);
    }
}

bool
USDTexturePaint::isSessionFrozen(const RotoLayerPtr& layer)
{
    KnobBoolPtr frozen = sessionKnob<KnobBool>(layer, kUSDTexturePaintSessionParamFrozen);

    return frozen && frozen->getValue();
}

void
USDTexturePaint::setSessionFrozen(const RotoLayerPtr& layer,
                                  bool frozen)
{
    KnobBoolPtr knob = sessionKnob<KnobBool>(layer, kUSDTexturePaintSessionParamFrozen);

    if (knob) {
        knob->setValue(frozen);
    }
}

USDTexturePaint::FootprintEnum
USDTexturePaint::getSessionFootprint(const RotoLayerPtr& layer)
{
    KnobChoicePtr knob = sessionKnob<KnobChoice>(layer, kUSDTexturePaintSessionParamFootprint);

    return (knob && (knob->getValue() == (int)eFootprintView)) ? eFootprintView : eFootprintSurface;
}

void
USDTexturePaint::setSessionFootprint(const RotoLayerPtr& layer,
                                     FootprintEnum footprint)
{
    KnobChoicePtr knob = sessionKnob<KnobChoice>(layer, kUSDTexturePaintSessionParamFootprint);

    if (knob) {
        knob->setValue((int)footprint);
    }
}

USDTexturePaint::PaintModelEnum
USDTexturePaint::getSessionPaintModel(const RotoLayerPtr& layer)
{
    KnobChoicePtr knob = sessionKnob<KnobChoice>(layer, kUSDTexturePaintSessionParamPaintModel);

    return (knob && (knob->getValue() == (int)ePaintModelDirect)) ? ePaintModelDirect : ePaintModelBuffer;
}

void
USDTexturePaint::setSessionPaintModel(const RotoLayerPtr& layer,
                                      PaintModelEnum model)
{
    KnobChoicePtr knob = sessionKnob<KnobChoice>(layer, kUSDTexturePaintSessionParamPaintModel);

    if (knob) {
        knob->setValue((int)model);
    }
}

NATRON_NAMESPACE_EXIT
