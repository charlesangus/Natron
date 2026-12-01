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

#include "USDWrite.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/BakeCommon.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/primRange.h>

#include <OpenImageIO/imageio.h>

NATRON_NAMESPACE_ENTER

namespace {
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

// The messages of the USD errors posted since mark was set, which are cleared.
std::string
takeUsdErrors(PXR_NS::TfErrorMark& mark)
{
    std::string text;

    for (PXR_NS::TfErrorMark::Iterator it = mark.GetBegin(); it != mark.GetEnd(); ++it) {
        if (!text.empty()) {
            text += "; ";
        }
        text += it->GetCommentary();
    }
    mark.Clear();

    return text;
}

// Whether an authored asset path names a file: not empty, not an anonymous layer, and not a URI
// whose scheme an asset resolver handles.
bool
isFilesystemPath(const std::string& path)
{
    if (path.empty() || PXR_NS::SdfLayer::IsAnonymousLayerIdentifier(path)) {
        return false;
    }
    const std::size_t colon = path.find(':');

    return (colon == std::string::npos) || (path.find('/') < colon);
}

// path made absolute, against the working directory when relative. Scene nodes author anchored
// paths (SceneNodeAuthoring::getAnchoredFilePath), so this only cleans those up.
std::string
absolutePath(const std::string& path)
{
    const QString qpath = QString::fromStdString(path);

    return QDir::cleanPath(QDir::current().absoluteFilePath(qpath)).toStdString();
}

// The absolute path of the file an authored asset path names, or an empty string when it names none.
QString
referencedFilePath(const std::string& assetPath)
{
    std::string path;
    PXR_NS::SdfLayer::FileFormatArguments arguments;

    if (!PXR_NS::SdfLayer::SplitIdentifier(assetPath, &path, &arguments) || !isFilesystemPath(path)) {
        return QString();
    }

    return QString::fromStdString(absolutePath(path));
}

/**
 * @brief Removes the files beside outputInfo that carry its sidecar names, name_layerN.ext as the
 * layered write names them, except those in keep: what an earlier layered write left, which
 * nothing written references. A file that cannot be removed stays, as the written files do not
 * depend on it. Returns the names of the files removed.
 **/
QStringList
removeStaleSidecars(const QFileInfo& outputInfo,
                    const std::set<QString>& keep)
{
    QStringList removed;
    const QDir dir(outputInfo.absolutePath());
    const QRegularExpression sidecar(QString::fromUtf8("^") + QRegularExpression::escape(outputInfo.completeBaseName()) + QString::fromUtf8("_layer[1-9][0-9]*\\.") + QRegularExpression::escape(outputInfo.suffix()) + QString::fromUtf8("$"));
    const QStringList names = dir.entryList(QDir::Files | QDir::Hidden | QDir::System);

    // A symlinked output folder spells the same file two ways, so keep entries also match by
    // canonical path.
    std::set<QString> keepCanonical;
    for (const QString& k : keep) {
        const QString canonical = QFileInfo(k).canonicalFilePath();
        if (!canonical.isEmpty()) {
            keepCanonical.insert(canonical);
        }
    }

    for (const QString& name : names) {
        if (!sidecar.match(name).hasMatch()) {
            continue;
        }
        const QString path = QDir::cleanPath(dir.absoluteFilePath(name));
        if (keepCanonical.count(QFileInfo(path).canonicalFilePath()) != 0) {
            continue;
        }
        if ((keep.count(path) == 0) && QFile::remove(path)) {
            removed.push_back(name);
        }
    }

    return removed;
}

/**
 * @brief How an asset path reads from a file in outputDir: relative to it, or absolute. Paths
 * that do not name a file are kept as they are, and so are a layer identifier's file format
 * arguments.
 **/
std::string
rewriteAssetPath(const std::string& assetPath,
                 const QString& outputDir,
                 USDWrite::PathModeEnum pathMode)
{
    std::string path;
    PXR_NS::SdfLayer::FileFormatArguments arguments;

    if (!PXR_NS::SdfLayer::SplitIdentifier(assetPath, &path, &arguments) || !isFilesystemPath(path)) {
        return assetPath;
    }
    std::string rewritten = absolutePath(path);
    if (pathMode == USDWrite::ePathModeRelative) {
        const QString relative = QDir(outputDir).relativeFilePath(QString::fromStdString(rewritten));
        // Across file systems with no common root a path cannot be made relative: it stays absolute.
        if (!relative.isEmpty() && QDir::isRelativePath(relative)) {
            // ./ anchors the path to the file; a bare name would also be looked up on the resolver's
            // search path.
            rewritten = (relative.startsWith(QString::fromUtf8("..")) ? relative : QString::fromUtf8("./") + relative).toStdString();
        }
    }

    return arguments.empty() ? rewritten : PXR_NS::SdfLayer::CreateIdentifier(rewritten, arguments);
}

/**
 * @brief One layer of the scene's layer stack laid out flat: either the content of an anonymous
 * layer, without its sublayers, or a file layer the scene brings in as a sublayer, which layered
 * mode keeps a sublayer of what it writes. toRoot maps the layer's times to the composed stage's
 * root.
 **/
struct StackItem {
    PXR_NS::SdfLayerRefPtr layer;
    PXR_NS::SdfLayerOffset toRoot;
    bool external = false;
    // What an anonymous item's layer is a copy of.
    std::string source;
};

/**
 * @brief Appends the layer stack of source to *items, strongest first, as composition orders it:
 * source's own content, then each sublayer's stack in turn. A file layer is one item; what it
 * sublayers in turn stays its own business. Anonymous layers are copied without their sublayers.
 **/
void
appendLayerStack(const PXR_NS::SdfLayerHandle& source,
                 const PXR_NS::SdfLayerOffset& toRoot,
                 std::vector<StackItem>* items)
{
    PXR_NS::SdfLayerRefPtr copy = PXR_NS::SdfLayer::CreateAnonymous("natron-usdwrite-copy");

    copy->TransferContent(source);
    copy->SetSubLayerPaths(std::vector<std::string>());
    items->push_back(StackItem { copy, toRoot, false, source->GetIdentifier() });

    const std::vector<std::string> paths = source->GetSubLayerPaths();
    const PXR_NS::SdfLayerOffsetVector offsets = source->GetSubLayerOffsets();
    const double sourceTcps = source->GetTimeCodesPerSecond();
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const PXR_NS::SdfLayerRefPtr sublayer = PXR_NS::SdfLayer::FindOrOpenRelativeToLayer(source, paths[i]);
        if (!sublayer) {
            continue;
        }
        const PXR_NS::SdfLayerOffset authored = (i < offsets.size()) ? offsets[i] : PXR_NS::SdfLayerOffset();
        // What composition does: the authored offset, then the scale between the two layers' time
        // codes per second.
        const PXR_NS::SdfLayerOffset toSource(authored.GetOffset(), authored.GetScale() * sourceTcps / sublayer->GetTimeCodesPerSecond());
        const PXR_NS::SdfLayerOffset sublayerToRoot = toRoot * toSource;
        if (sublayer->IsAnonymous()) {
            appendLayerStack(sublayer, sublayerToRoot, items);
        } else {
            items->push_back(StackItem { sublayer, sublayerToRoot, true, std::string() });
        }
    }
}

/**
 * @brief The sublayer offset that, authored in a layer of time codes per second rootTcps, maps
 * layer's times as toRoot does: composition scales an authored offset by the ratio of the two
 * layers' time codes per second.
 **/
PXR_NS::SdfLayerOffset
authoredOffset(const PXR_NS::SdfLayerOffset& toRoot,
               const PXR_NS::SdfLayerRefPtr& layer,
               double rootTcps)
{
    return PXR_NS::SdfLayerOffset(toRoot.GetOffset(), toRoot.GetScale() * layer->GetTimeCodesPerSecond() / rootTcps);
}

// The paths of layer's prim specs, variant ones included.
std::vector<PXR_NS::SdfPath>
primSpecPaths(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::vector<PXR_NS::SdfPath> paths;

    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&paths](const PXR_NS::SdfPath& path) {
        if (path.IsPrimOrPrimVariantSelectionPath()) {
            paths.push_back(path);
        }
    });

    return paths;
}

/**
 * @brief Composes scale after the layer offset of each of layer's references and payloads to
 * another layer. UsdUtilsFlattenLayerStack folds the offset a layer has in the stack, its time
 * codes per second against the root's included, into these arcs, while composition of the
 * flattened layer scales them again by the root's rate against the target's: scaling them by the
 * layer's rate against the root's first leaves the arc mapping the target as it did in the layer.
 **/
void
scaleArcOffsets(const PXR_NS::SdfLayerRefPtr& layer,
                double scale)
{
    const PXR_NS::SdfLayerOffset scaling(0., scale);

    for (const PXR_NS::SdfPath& path : primSpecPaths(layer)) {
        PXR_NS::SdfReferenceListOp references;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->References, &references)) {
            references.ModifyOperations([&scaling](const PXR_NS::SdfReference& reference) -> std::optional<PXR_NS::SdfReference> {
                PXR_NS::SdfReference scaled(reference);
                if (!reference.GetAssetPath().empty()) {
                    scaled.SetLayerOffset(reference.GetLayerOffset() * scaling);
                }

                return scaled;
            });
            layer->SetField(path, PXR_NS::SdfFieldKeys->References, references);
        }
        PXR_NS::SdfPayloadListOp payloads;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
            payloads.ModifyOperations([&scaling](const PXR_NS::SdfPayload& payload) -> std::optional<PXR_NS::SdfPayload> {
                PXR_NS::SdfPayload scaled(payload);
                if (!payload.GetAssetPath().empty()) {
                    scaled.SetLayerOffset(payload.GetLayerOffset() * scaling);
                }

                return scaled;
            });
            layer->SetField(path, PXR_NS::SdfFieldKeys->Payload, payloads);
        }
    }
}

// A reference or payload to an anonymous layer, and the layer offset it maps the layer's times by.
struct AnonymousArc {
    std::string identifier;
    PXR_NS::SdfLayerOffset offset;
};

// The references and payloads layer authors to anonymous layers, in traversal order.
std::vector<AnonymousArc>
anonymousArcs(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::vector<AnonymousArc> arcs;

    for (const PXR_NS::SdfPath& path : primSpecPaths(layer)) {
        PXR_NS::SdfReferenceListOp references;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->References, &references)) {
            for (const PXR_NS::SdfReference& reference : references.GetAppliedItems()) {
                if (PXR_NS::SdfLayer::IsAnonymousLayerIdentifier(reference.GetAssetPath())) {
                    arcs.push_back(AnonymousArc { reference.GetAssetPath(), reference.GetLayerOffset() });
                }
            }
        }
        PXR_NS::SdfPayloadListOp payloads;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
            for (const PXR_NS::SdfPayload& payload : payloads.GetAppliedItems()) {
                if (PXR_NS::SdfLayer::IsAnonymousLayerIdentifier(payload.GetAssetPath())) {
                    arcs.push_back(AnonymousArc { payload.GetAssetPath(), payload.GetLayerOffset() });
                }
            }
        }
    }

    return arcs;
}

/**
 * @brief The anonymous layers run, strongest first, flattened into one layer of time codes per
 * second rootTcps, their times mapped to the root's. Null when USD cannot.
 **/
PXR_NS::SdfLayerRefPtr
flattenRun(const std::vector<StackItem>& run,
           double rootTcps)
{
    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("natron-usdwrite-root");

    root->SetTimeCodesPerSecond(rootTcps);
    std::vector<std::string> paths;
    for (const StackItem& item : run) {
        // The run's layers are copies, which are ours to edit.
        const double tcps = item.layer->GetTimeCodesPerSecond();
        if (tcps != rootTcps) {
            scaleArcOffsets(item.layer, tcps / rootTcps);
        }
        paths.push_back(item.layer->GetIdentifier());
    }
    root->SetSubLayerPaths(paths);
    for (std::size_t i = 0; i < run.size(); ++i) {
        root->SetSubLayerOffset(authoredOffset(run[i].toRoot, run[i].layer, rootTcps), (int)i);
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(root, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadNone);
    if (!stage) {
        return PXR_NS::SdfLayerRefPtr();
    }

    // The scene nodes' layers author anchored asset paths, kept as they are; a file's are resolved
    // against the file. The written layers make them relative afterwards when asked.
    return PXR_NS::UsdUtilsFlattenLayerStack(stage, [](const PXR_NS::SdfLayerHandle& sourceLayer, const std::string& assetPath) {
        if ( sourceLayer && !sourceLayer->IsAnonymous() ) {
            return PXR_NS::UsdUtilsFlattenLayerStackResolveAssetPath(sourceLayer, assetPath);
        }

        return assetPath; }, "natron-usdwrite");
}

/**
 * @brief A layer stack as layered mode writes it: its strongest run of anonymous layers flattened
 * into output, and output's sublayers, strongest first: the files the stack reads, and between them
 * the runs of anonymous layers weaker than one, flattened in place so the written stack composes
 * with the strength order it had.
 **/
struct StackLayout {
    PXR_NS::SdfLayerRefPtr output;
    std::vector<StackItem> sublayers;
};

// Lays out items, strongest first, in layers of time codes per second rootTcps. False when USD
// cannot flatten a run.
bool
layOutStack(const std::vector<StackItem>& items,
            double rootTcps,
            StackLayout* layout)
{
    // A file read twice the same way is one sublayer, where it is strongest.
    std::set<std::pair<std::string, std::pair<double, double>>> seen;
    std::vector<StackItem> run;
    bool flattenedOk = true;
    auto endRun = [&]() {
        if (run.empty()) {
            return;
        }
        PXR_NS::SdfLayerRefPtr flattened = flattenRun(run, rootTcps);
        run.clear();
        if (!flattened) {
            flattenedOk = false;
        } else if (!layout->output && layout->sublayers.empty()) {
            layout->output = flattened;
        } else {
            layout->sublayers.push_back(StackItem { flattened, PXR_NS::SdfLayerOffset(), false, std::string() });
        }
    };

    for (const StackItem& item : items) {
        if (!item.external) {
            run.push_back(item);
            continue;
        }
        if (!seen.insert(std::make_pair(item.layer->GetIdentifier(), std::make_pair(item.toRoot.GetOffset(), item.toRoot.GetScale()))).second) {
            continue;
        }
        endRun();
        layout->sublayers.push_back(item);
    }
    endRun();
    if (!flattenedOk) {
        return false;
    }
    if (!layout->output) {
        // The strongest layer is a file: the written layer holds nothing but its sublayers.
        layout->output = PXR_NS::SdfLayer::CreateAnonymous("natron-usdwrite");
    }

    return true;
}

/**
 * @brief A layer stack written to files: the scene's, or, in layered mode, that of an anonymous
 * layer a written layer references, as a re-parenting node references the layer it grafts its
 * input from. Such a stack goes to a sidecar, which the reference is pointed at. source is the
 * referenced layer, null for the scene's stack. Its written layers carry time codes per second
 * tcps, and [startTime, endTime] is the range of its times the frame range reaches.
 **/
struct WrittenStack {
    PXR_NS::SdfLayerRefPtr source;
    QString path;
    double tcps = 24.;
    StackLayout layout;
    // Where each run among layout.sublayers is written; empty for a file.
    std::vector<QString> runPaths;
    bool hasRange = false;
    double startTime = 0.;
    double endTime = 0.;
};

// A written stack's reference to another's: toFrom maps the times of stack to those of stack from.
struct StackArc {
    std::size_t from;
    std::size_t to;
    PXR_NS::SdfLayerOffset toFrom;
};

/**
 * @brief Widens each referenced stack's range to hold every time its references map the
 * referencing stacks' ranges to, until no range grows: references between written stacks follow
 * the scene's node graph, which has no cycles.
 **/
void
propagateRanges(const std::vector<StackArc>& arcs,
                std::vector<WrittenStack>* stacks)
{
    for (bool grew = true; grew;) {
        grew = false;
        for (const StackArc& arc : arcs) {
            const WrittenStack& from = (*stacks)[arc.from];
            if (!from.hasRange || !arc.toFrom.IsValid() || (arc.toFrom.GetScale() == 0.)) {
                continue;
            }
            const PXR_NS::SdfLayerOffset fromTo = arc.toFrom.GetInverse();
            const double a = fromTo * from.startTime;
            const double b = fromTo * from.endTime;
            const double start = std::min(a, b);
            const double end = std::max(a, b);
            WrittenStack& to = (*stacks)[arc.to];
            if (!to.hasRange) {
                to.hasRange = true;
                to.startTime = start;
                to.endTime = end;
                grew = true;
            } else if ((start < to.startTime) || (end > to.endTime)) {
                to.startTime = std::min(start, to.startTime);
                to.endTime = std::max(end, to.endTime);
                grew = true;
            }
        }
    }
}

/**
 * @brief Removes layer's time samples outside [startTime, endTime], first adding samples at the
 * bounds with the value the attribute had there, interpolated, so the clipped animation matches
 * the original over the range.
 **/
void
clipTimeSamples(const PXR_NS::SdfLayerRefPtr& layer,
                double startTime,
                double endTime)
{
    std::vector<PXR_NS::SdfPath> animated;

    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        if (path.IsPropertyPath() && (layer->GetNumTimeSamplesForPath(path) > 0)) {
            const std::set<double> times = layer->ListTimeSamplesForPath(path);
            if ((*times.begin() < startTime) || (*times.rbegin() > endTime)) {
                animated.push_back(path);
            }
        }
    });
    if (animated.empty()) {
        return;
    }

    struct Bound {
        PXR_NS::SdfPath path;
        double time;
        PXR_NS::VtValue value;
    };
    std::vector<Bound> bounds;
    {
        // The layer composed on its own interpolates its samples as a stage reading the file will.
        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadNone);
        for (const PXR_NS::SdfPath& path : animated) {
            const std::set<double> times = layer->ListTimeSamplesForPath(path);
            const PXR_NS::UsdAttribute attribute = stage ? stage->GetAttributeAtPath(path) : PXR_NS::UsdAttribute();
            for (int i = 0; i < 2; ++i) {
                const double time = (i == 0) ? startTime : endTime;
                if ((i == 0) ? (*times.begin() >= startTime) : (*times.rbegin() <= endTime)) {
                    continue;
                }
                PXR_NS::VtValue value;
                if (!attribute || !attribute.Get(&value, PXR_NS::UsdTimeCode(time)) || value.IsEmpty()) {
                    // Not on the stage, as under an inactive prim: the sample in force at time
                    // holds.
                    double lower = time;
                    double upper = time;
                    if (!layer->GetBracketingTimeSamplesForPath(path, time, &lower, &upper) || !layer->QueryTimeSample(path, (lower <= time) ? lower : upper, &value)) {
                        continue;
                    }
                }
                bounds.push_back(Bound { path, time, value });
            }
        }
    }

    for (const Bound& bound : bounds) {
        layer->SetTimeSample(bound.path, bound.time, bound.value);
    }
    for (const PXR_NS::SdfPath& path : animated) {
        const std::set<double> times = layer->ListTimeSamplesForPath(path);
        for (double time : times) {
            if ((time < startTime) || (time > endTime)) {
                layer->EraseTimeSample(path, time);
            }
        }
    }
} // clipTimeSamples

void
authorStageMetadata(const PXR_NS::SdfLayerRefPtr& layer,
                    const SceneMetadata& metadata,
                    double startTime,
                    double endTime,
                    double framesPerSecond)
{
    const PXR_NS::SdfPath& rootPath = PXR_NS::SdfPath::AbsoluteRootPath();

    layer->SetField(rootPath, PXR_NS::UsdGeomTokens->upAxis,
                    (metadata.upAxis == SceneMetadata::eUpAxisZ) ? PXR_NS::UsdGeomTokens->z : PXR_NS::UsdGeomTokens->y);
    layer->SetField(rootPath, PXR_NS::UsdGeomTokens->metersPerUnit, metadata.metersPerUnit);
    if (metadata.defaultPrim.empty()) {
        layer->ClearDefaultPrim();
    } else {
        layer->SetDefaultPrim(PXR_NS::TfToken(metadata.defaultPrim));
    }
    if (metadata.renderSettingsPrimPath.empty()) {
        layer->EraseField(rootPath, PXR_NS::UsdRenderTokens->renderSettingsPrimPath);
    } else {
        layer->SetField(rootPath, PXR_NS::UsdRenderTokens->renderSettingsPrimPath, metadata.renderSettingsPrimPath);
    }
    layer->SetTimeCodesPerSecond(metadata.timeCodesPerSecond);
    layer->SetFramesPerSecond(framesPerSecond);
    layer->SetStartTimeCode(startTime);
    layer->SetEndTimeCode(endTime);
}

// A live texture the written file refers to, and the file it is exported to.
struct LiveTextureExport {
    LiveTextureSource source;
    // A frame whose URI it is.
    double frame = 0.;
    // For a UDIM set, holds kLiveTextureUdimToken where each tile's file has its tile number.
    QString path;
    bool needed = false;
};

// What sets a tile file's name apart from any other texture's: <stem>.udim.<tile>[.<frame>].exr.
#define kTileFileMarker ".udim."

// The file in a textures directory listing the tile files exports to it wrote, one name a line.
#define kTileManifestName ".natron-udim-tiles"

// The tile files a manifest lists, by name; none when it cannot be read.
std::set<QString>
readTileManifest(const QString& manifest)
{
    std::set<QString> names;
    QFile file(manifest);

    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return names;
    }
    const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString& line : lines) {
        names.insert(line.trimmed());
    }

    return names;
}

// Writes names to manifest, or removes it when there are none. False when it cannot.
bool
writeTileManifest(const QString& manifest,
                  const std::set<QString>& names)
{
    if (names.empty()) {
        return !QFileInfo::exists(manifest) || QFile::remove(manifest);
    }
    QFile file(manifest);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        return false;
    }
    QByteArray text;
    for (const QString& name : names) {
        text += name.toUtf8() + '\n';
    }

    return file.write(text) == text.size();
}

// Whether name, an entry of a manifest, is a tile file directly in its directory.
bool
isTileFileName(const QString& name)
{
    static const QRegularExpression tileFile(QString::fromUtf8("^[^/\\\\]+") + QRegularExpression::escape(QString::fromUtf8(kTileFileMarker)) + QString::fromUtf8("[0-9]{4}(\\.-?[0-9]+)?\\.exr$"));

    return tileFile.match(name).hasMatch();
}

// Letters, digits, '_', '-' and '.' kept, anything else '_': a node's name as a file name.
QString
fileNameOf(const std::string& name)
{
    QString result = QString::fromStdString(name);

    for (QChar& c : result) {
        if (!c.isLetterOrNumber() && (c != QLatin1Char('_')) && (c != QLatin1Char('-')) && (c != QLatin1Char('.'))) {
            c = QLatin1Char('_');
        }
    }

    return result;
}

/**
 * @brief Every URI sources author over their frames, keyed to the file in directory it is
 * exported to: <node>_<layer>.exr for a source that does not vary, else <node>_<layer>.<frame>.exr,
 * the frame padded to 4 digits. A UDIM set has a file per tile, <node>_<layer>.udim.<tile>.exr or
 * <node>_<layer>.udim.<tile>.<frame>.exr, which its path names with the token for the tile. The
 * tiles are those the set declares at that frame.
 **/
std::map<std::string, LiveTextureExport>
planLiveTextureExports(const LiveTextureSourceList& sources,
                       const QString& directory)
{
    std::map<std::string, LiveTextureExport> exports;

    for (const LiveTextureSource& source : sources) {
        const QString stemName = fileNameOf(source.nodeName) + QLatin1Char('_') + fileNameOf(source.layer);
        const QString stem = QDir(directory).filePath(stemName);
        const double first = std::ceil(source.firstFrame);
        const double last = source.varying ? std::max(first, std::floor(source.lastFrame)) : first;
        for (double frame = first; frame <= last; frame += 1.) {
            LiveTextureExport e;
            e.source = source;
            e.frame = frame;
            const QString base = source.isUdim() ? stem + QString::fromUtf8(kTileFileMarker kLiveTextureUdimToken) : stem;
            e.path = source.varying ? QString::fromUtf8("%1.%2.exr").arg(base).arg((int)source.getSourceFrame(frame), 4, 10, QLatin1Char('0')) : base + QString::fromUtf8(".exr");
            exports.insert(std::make_pair(source.getUri(frame), e));
        }
    }

    return exports;
}

// Writes buffer to path as half-float RGBA OpenEXR, top row first.
bool
writeLiveTextureFile(const LiveTextureBufferConstPtr& buffer,
                     const QString& path,
                     std::string* error)
{
    const std::string file = path.toStdString();
    std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(file);

    if (!out) {
        *error = OIIO::geterror();

        return false;
    }
    OIIO::ImageSpec spec(buffer->getWidth(), buffer->getHeight(), 4, OIIO::TypeDesc::HALF);
    spec.attribute("compression", "zip");
    if (!out->open(file, spec)) {
        *error = out->geterror();

        return false;
    }
    bool ok = true;
    for (int y = 0; ok && (y < buffer->getHeight()); ++y) {
        ok = out->write_scanline(y, 0, OIIO::TypeDesc::FLOAT, buffer->getRow(buffer->getHeight() - 1 - y));
    }
    ok = out->close() && ok;
    if (!ok) {
        *error = out->geterror();
    }

    return ok;
}

// Whether value is an asset path one of uris names, which it returns in *uri.
bool
namesOneOf(const PXR_NS::VtValue& value,
           const std::set<std::string>& uris,
           std::string* uri)
{
    if (!value.IsHolding<PXR_NS::SdfAssetPath>()) {
        return false;
    }
    const std::string& path = value.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath();
    if (uris.find(path) == uris.end()) {
        return false;
    }
    *uri = path;

    return true;
}

/**
 * @brief Removes from layer every texture shader whose file is one of uris, and every connection to
 * it, so the inputs it fed take the values authored on them. Returns the URIs it found, each with
 * the path of a prim whose texture read it.
 **/
std::map<std::string, PXR_NS::SdfPath>
removeTexturesReading(const PXR_NS::SdfLayerHandle& layer,
                      const std::set<std::string>& uris)
{
    std::map<std::string, PXR_NS::SdfPath> found;

    if (uris.empty()) {
        return found;
    }
    const PXR_NS::TfToken fileInput("inputs:file");
    std::set<PXR_NS::SdfPath> textures;
    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        if (!path.IsPrimPropertyPath() || (path.GetNameToken() != fileInput)) {
            return;
        }
        std::string uri;
        PXR_NS::VtValue value;
        bool reads = layer->HasField(path, PXR_NS::SdfFieldKeys->Default, &value) && namesOneOf(value, uris, &uri);
        for (double time : layer->ListTimeSamplesForPath(path)) {
            if (reads) {
                break;
            }
            reads = layer->QueryTimeSample(path, time, &value) && namesOneOf(value, uris, &uri);
        }
        if (reads) {
            found[uri] = path.GetPrimPath().GetParentPath();
            textures.insert(path.GetPrimPath());
        }
    });
    if (textures.empty()) {
        return found;
    }
    const auto intoTexture = [&textures](const PXR_NS::SdfPath& target) {
        for (const PXR_NS::SdfPath& texture : textures) {
            if (target.HasPrefix(texture)) {
                return true;
            }
        }

        return false;
    };
    std::vector<PXR_NS::SdfAttributeSpecHandle> connected;
    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        if (!path.IsPrimPropertyPath()) {
            return;
        }
        const PXR_NS::SdfAttributeSpecHandle attribute = layer->GetAttributeAtPath(path);
        if (attribute && attribute->HasConnectionPaths()) {
            connected.push_back(attribute);
        }
    });

    PXR_NS::SdfChangeBlock block;
    for (const PXR_NS::SdfAttributeSpecHandle& attribute : connected) {
        if (textures.count(attribute->GetPath().GetPrimPath())) {
            continue;
        }
        bool changed = false;
        for (const PXR_NS::SdfPath& target : attribute->GetConnectionPathList().GetAppliedItems()) {
            if (intoTexture(target)) {
                attribute->GetConnectionPathList().RemoveItemEdits(target);
                changed = true;
            }
        }
        if (changed && attribute->GetConnectionPathList().GetAppliedItems().empty()) {
            attribute->ClearConnectionPaths();
        }
    }
    for (const PXR_NS::SdfPath& texture : textures) {
        const PXR_NS::SdfPrimSpecHandle prim = layer->GetPrimAtPath(texture);
        const PXR_NS::SdfPrimSpecHandle parent = layer->GetPrimAtPath(texture.GetParentPath());
        if (prim && parent) {
            parent->RemoveNameChild(prim);
        }
    }

    return found;
}

bool
meshMightVary(const PXR_NS::UsdGeomMesh& mesh)
{
    return mesh.GetPointsAttr().ValueMightBeTimeVarying() || mesh.GetFaceVertexIndicesAttr().ValueMightBeTimeVarying() || SceneProjectionCameras::transformMightVary(mesh.GetPrim());
}

// A projection material left with its Storm shader, and why.
struct UnbakedProjection {
    enum ReasonEnum {
        eReasonNotBound,
        eReasonNotAMesh,
        eReasonInstanced
    };

    std::string material;
    ReasonEnum reason;
    // The prim that stopped the bake; empty when the material is bound to nothing.
    std::string prim;
};

// Whether prim is a node of the Cycles or MoonRay network USDProject3D authors.
bool
isProjectionNetworkNode(const PXR_NS::UsdPrim& prim)
{
    const PXR_NS::VtValue mark = prim ? prim.GetCustomDataByKey(PXR_NS::TfToken(kSceneProjectionNetworkMark)) : PXR_NS::VtValue();

    return mark.IsHolding<bool>() && mark.UncheckedGet<bool>();
}

/**
 * @brief Copies a deferred camera's values (SceneProjectionCameras::projectorValues()) from the
 * composed scene onto the Storm surface of shader's material in out: the delegate networks are
 * stripped from every export. A layered export writes the
 * scene's own layers, which name the camera but hold no values for it: compose() resolves those
 * into a layer that is not exported.
 **/
bool
authorResolvedProjector(const PXR_NS::UsdShadeShader& shader,
                        const PXR_NS::UsdStageRefPtr& out)
{
    const PXR_NS::UsdAttribute camera = shader.GetPrim().GetAttribute(PXR_NS::TfToken(kUSDProject3DAttrCamera));
    std::string cameraPath;
    if (!camera || !camera.Get(&cameraPath) || cameraPath.empty()) {
        return true;
    }
    const PXR_NS::SdfPath material = shader.GetPath().GetParentPath();
    const PXR_NS::UsdStageRefPtr scene = shader.GetPrim().GetStage();
    for (const SceneProjectionCameras::ShaderValue& projected : SceneProjectionCameras::projectorValues(PXR_NS::GfMatrix4d(0.), PXR_NS::GfVec4f(0.f))) {
        const PXR_NS::UsdShadeShader owner(scene->GetPrimAtPath(material.AppendChild(projected.shader)));
        const PXR_NS::UsdShadeInput input = (owner && !isProjectionNetworkNode(owner.GetPrim())) ? owner.GetInput(projected.input) : PXR_NS::UsdShadeInput();
        if (!input) {
            continue;
        }
        const PXR_NS::UsdPrim over = out->OverridePrim(owner.GetPath());
        if (!over) {
            return false;
        }
        const PXR_NS::UsdAttribute source = input.GetAttr();
        PXR_NS::UsdAttribute target = over.GetAttribute(source.GetName());
        // Over the layer's own values, whose time samples would win over a default.
        if (target) {
            target.Clear();
        }
        target = over.CreateAttribute(source.GetName(), source.GetTypeName());
        if (!target) {
            return false;
        }
        std::vector<double> times;
        source.GetTimeSamples(&times);
        PXR_NS::VtValue value;
        if (times.empty()) {
            if (source.Get(&value) && !target.Set(value)) {
                return false;
            }
        }
        for (const double time : times) {
            if (source.Get(&value, time) && !target.Set(value, time)) {
                return false;
            }
        }
    }

    return true;
}

// A spec the export writes: its written stack, and its path in that stack's own namespace.
typedef std::pair<std::size_t, PXR_NS::SdfPath> WrittenSpec;
typedef std::set<WrittenSpec> WrittenSpecs;

/**
 * @brief Where the specs of the composed scene land among the written stacks. A file is written as it
 * is, so its specs land nowhere. A referenced layer's prims sit at other paths once composed, and one
 * referenced twice holds a single spec for both, so a layered export has to be told apart by spec, not
 * by composed path. A flattened export is one stack in the composed namespace.
 **/
struct WrittenSpecLocator {
    bool flattened = false;
    std::map<std::string, std::vector<std::size_t>> stacksOfLayer;

    template <typename SPEC_HANDLES>
    void
    add(const PXR_NS::SdfPath& composedPath,
        const SPEC_HANDLES& specs,
        WrittenSpecs* into) const
    {
        if (flattened) {
            into->insert(WrittenSpec(0, composedPath));

            return;
        }
        for (const auto& spec : specs) {
            const std::map<std::string, std::vector<std::size_t>>::const_iterator found = stacksOfLayer.find(spec->GetLayer()->GetIdentifier());
            if (found != stacksOfLayer.end()) {
                for (const std::size_t stack : found->second) {
                    into->insert(WrittenSpec(stack, spec->GetPath()));
                }
            }
        }
    }

    void
    addAttribute(const PXR_NS::UsdAttribute& attribute,
                 WrittenSpecs* into) const
    {
        if (attribute) {
            add(attribute.GetPath(), attribute.GetPropertyStack(), into);
        }
    }

    void
    addPrim(const PXR_NS::UsdPrim& prim,
            WrittenSpecs* into) const
    {
        if (prim) {
            add(prim.GetPath(), prim.GetPrimStack(), into);
        }
    }
};

// What only a live projection reads, recorded per material and gprim: the Storm surface's
// placement and the Cycles and MoonRay networks.
struct ProjectionSpecs {
    WrittenSpecs properties;
    WrittenSpecs prims;
};

// Where Bake To Texture writes, given to bakeProjections() when it is on.
struct TextureBakeSettings {
    bool enabled = false;
    // Absolute, holding <UDIM>: the files of a bake that does not change over the frame range, and
    // those of each of its times, which differ by frame, for one that does.
    std::string path;
    std::vector<std::string> framePaths;
    // Whether the meshes bound to one material share its files, rather than each having its own.
    bool perMaterial = false;
};

// The meshes whose projection is baked into files, to bake once the export's overs are authored.
struct TextureBake {
    std::vector<PXR_NS::SdfPath> meshes;
    // The group each of meshes bakes its files with, for MaterialBake::groupPathPatterns().
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> groups;
    // Of meshes, those of projections that change over the frame range.
    std::set<PXR_NS::SdfPath> varyingMeshes;
    // Whether any does, so that every time of the range is baked into its framePaths entry, the
    // first with every mesh, which the other projections read at all times.
    bool varies = false;
};

struct ProjectionBake {
    std::vector<UnbakedProjection> unbaked;
    std::set<std::string> behind;
    // Materials whose cropped projection shows the plate's data beyond its format once baked.
    std::set<std::string> overscan;
    // Materials setting controls baked UVs cannot honour, and those controls.
    std::map<std::string, QStringList> ignoredControls;
    // The prim whose authoring failed, if one did.
    std::string failed;
    // The specs the Geometry projections that were baked and those that keep their Storm shader
    // reach. A baked one's specs are stripped unless a kept one also reaches them, since one
    // referenced layer can serve both.
    ProjectionSpecs baked;
    ProjectionSpecs kept;
    // The Cycles and MoonRay networks and the primvars only they read, stripped from every
    // projection: a renderer reading the export takes the baked surface, or the Storm shader of a
    // kept one, which it ignores, rather than a network nothing outside Natron maintains.
    ProjectionSpecs networks;
    TextureBake texture;
};

/**
 * @brief Bakes the USDProject3D materials of scene for renderers other than Storm, as overs in
 * output: each mesh bound to one gets its projection as faceVarying st (sampled at times when the
 * camera or the mesh moves) and the material's surface becomes an unlit UsdPreviewSurface reading
 * the plate's texture through st. A material bound to nothing, inside an instance, or also bound to
 * a gprim that is not a mesh or lies inside an instance keeps its Storm shader, with a deferred
 * camera's values written out for it: overs cannot reach below an instance.
 *
 * With texture.enabled, a mesh with st of its own keeps it, and its material's surface becomes an
 * unlit UsdPreviewSurface reading its group's files (MaterialBake::groupPathPatterns() of
 * texture.path over result->texture.groups) through st instead, which result->texture lists it
 * for the caller to bake. The group is the mesh, or with texture.perMaterial its material. A
 * material whose meshes do not all read one group's files keeps its own surface for the meshes
 * given the projection's st, and binds each group baked to texture, for the purposes its meshes
 * showed the material under, to a material of its own beside it holding the surface reading the
 * group's files: <material>_<mesh>_bakedTexture per mesh, <material>_bakedTexture per material.
 **/
void
bakeProjections(const PXR_NS::UsdStageRefPtr& scene,
                const PXR_NS::SdfLayerRefPtr& output,
                const std::vector<double>& times,
                const WrittenSpecLocator& locator,
                const TextureBakeSettings& texture,
                ProjectionBake* result)
{
    if (!scene || !output || times.empty()) {
        return;
    }
    const auto everyPrim = PXR_NS::UsdTraverseInstanceProxies();
    std::map<PXR_NS::SdfPath, PXR_NS::UsdShadeShader> projections;
    for (const PXR_NS::UsdPrim& prim : scene->Traverse(everyPrim)) {
        if (prim.IsA<PXR_NS::UsdShadeMaterial>()) {
            const PXR_NS::UsdShadeShader surface = PXR_NS::UsdShadeMaterial(prim).ComputeSurfaceSource();
            if (SceneNodeAuthoring::isProjectionShader(surface)) {
                projections[prim.GetPath()] = surface;
            }
        }
    }
    if (projections.empty()) {
        return;
    }
    std::map<PXR_NS::SdfPath, std::vector<PXR_NS::UsdPrim>> bound;
    // Every material a gprim shows under any purpose, where bound holds the one it bakes from.
    std::map<PXR_NS::SdfPath, std::vector<PXR_NS::UsdPrim>> users;
    // The purposes each gprim shows each material under, by material and then gprim.
    std::map<PXR_NS::SdfPath, std::map<PXR_NS::SdfPath, std::vector<PXR_NS::TfToken>>> purposesOf;
    for (const PXR_NS::UsdPrim& prim : scene->Traverse(everyPrim)) {
        if (!prim.IsA<PXR_NS::UsdGeomGprim>()) {
            continue;
        }
        // A material can be bound for one purpose only, and a mesh baked under any of them keeps
        // its projection in the export.
        const PXR_NS::UsdShadeMaterialBindingAPI binding(prim);
        bool baking = false;
        PXR_NS::SdfPathSet used;
        for (const PXR_NS::TfToken& purpose : { PXR_NS::UsdShadeTokens->allPurpose, PXR_NS::UsdShadeTokens->full, PXR_NS::UsdShadeTokens->preview }) {
            const PXR_NS::UsdShadeMaterial material = binding.ComputeBoundMaterial(purpose);
            if (material && projections.count(material.GetPath())) {
                if (!baking) {
                    bound[material.GetPath()].push_back(prim);
                    baking = true;
                }
                if (used.insert(material.GetPath()).second) {
                    users[material.GetPath()].push_back(prim);
                }
                purposesOf[material.GetPath()][prim.GetPath()].push_back(purpose);
            }
        }
    }

    const PXR_NS::UsdStageRefPtr out = PXR_NS::UsdStage::Open(output, PXR_NS::UsdStage::LoadNone);
    if (!out) {
        result->failed = output->GetIdentifier();

        return;
    }
    const PXR_NS::TfToken st("st");
    // The files' readers, whose file the bake's times and meshes decide once every material is seen.
    struct TextureReader {
        PXR_NS::UsdShadeShader files;
        bool varies;
        PXR_NS::SdfPath mesh;
    };
    std::vector<TextureReader> textureReaders;
    // Names for the materials of meshes that may be baked to texture, unique among them all.
    std::map<PXR_NS::SdfPath, std::string> textureNames;
    if (texture.enabled) {
        std::vector<PXR_NS::SdfPath> candidates;
        for (const std::pair<const PXR_NS::SdfPath, std::vector<PXR_NS::UsdPrim>>& entry : bound) {
            for (const PXR_NS::UsdPrim& prim : entry.second) {
                if (prim.IsA<PXR_NS::UsdGeomMesh>()) {
                    candidates.push_back(prim.GetPath());
                }
            }
        }
        textureNames = MaterialBake::pathFileNames(candidates);
    }
    for (const std::pair<const PXR_NS::SdfPath, PXR_NS::UsdShadeShader>& entry : projections) {
        const PXR_NS::SdfPath& materialPath = entry.first;
        const PXR_NS::UsdShadeShader& shader = entry.second;
        const std::vector<PXR_NS::UsdPrim>& gprims = bound[materialPath];
        SceneGeometryProjection geometryProjection;
        SceneNodeAuthoring::readGeometryProjection(scene->GetPrimAtPath(materialPath), &geometryProjection);
        const std::vector<PXR_NS::UsdPrim>::const_iterator instanced = std::find_if(gprims.begin(), gprims.end(), [](const PXR_NS::UsdPrim& prim) {
            return prim.IsInstanceProxy();
        });
        // HasValue() on a primvar with no attribute throws instead of answering false, which on the write thread terminates the process.
        const auto hasValue = [](const PXR_NS::UsdGeomPrimvar& primvar) {
            return primvar.GetAttr() && primvar.HasValue();
        };
        const auto referenceOf = [&geometryProjection](const PXR_NS::UsdPrim& prim) {
            return geometryProjection.referencePrimvar.empty()
                ? PXR_NS::UsdGeomPrimvar(PXR_NS::UsdAttribute())
                : PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken(geometryProjection.referencePrimvar));
        };
        const auto frameOf = [&geometryProjection](const PXR_NS::UsdPrim& prim) {
            return geometryProjection.framePrimvar.empty()
                ? PXR_NS::UsdGeomPrimvar(PXR_NS::UsdAttribute())
                : PXR_NS::UsdGeomPrimvarsAPI(prim).FindPrimvarWithInheritance(PXR_NS::TfToken(geometryProjection.framePrimvar));
        };
        // By the mark on their nodes, since a network holds nodes no surface reads, such as the
        // facing test under Project On Both, and the user may author shaders of their own under
        // the material.
        const auto recordNetworks = [&](const std::vector<PXR_NS::UsdPrim>& prims) {
            ProjectionSpecs* specs = &result->networks;
            const PXR_NS::UsdPrim materialPrim = scene->GetPrimAtPath(materialPath);
            const PXR_NS::UsdShadeMaterial material(materialPrim);
            if (materialPrim) {
                for (const PXR_NS::UsdPrim& child : materialPrim.GetAllChildren()) {
                    if (isProjectionNetworkNode(child)) {
                        locator.addPrim(child, &specs->prims);
                    }
                }
            }
            for (const char* context : { "cycles", "moonray" }) {
                const PXR_NS::UsdShadeOutput output = material ? material.GetSurfaceOutput(PXR_NS::TfToken(context)) : PXR_NS::UsdShadeOutput();
                if (output) {
                    locator.addAttribute(output.GetAttr(), &specs->properties);
                }
            }
            if (geometryProjection.framePrimvar.empty()) {
                return;
            }
            std::vector<std::string> names;
            for (int column = 0; column < 3; ++column) {
                names.push_back(SceneProjectionCameras::frameColumnPrimvar(geometryProjection.framePrimvar, column));
            }
            for (int part = 0; part < 4; ++part) {
                names.push_back(SceneProjectionCameras::moonRayFramePrimvar(geometryProjection.framePrimvar, part));
            }
            if (!geometryProjection.referencePrimvar.empty()) {
                names.push_back(SceneProjectionCameras::cyclesReferencePresentPrimvar(geometryProjection.referencePrimvar));
            }
            for (const PXR_NS::UsdPrim& prim : prims) {
                for (const std::string& name : names) {
                    locator.addAttribute(PXR_NS::UsdGeomPrimvarsAPI(prim).FindPrimvarWithInheritance(PXR_NS::TfToken(name)).GetAttr(), &specs->properties);
                }
            }
        };
        const auto recordSpecs = [&](const std::vector<PXR_NS::UsdPrim>& prims, ProjectionSpecs* specs) {
            recordNetworks(prims);
            if (geometryProjection.framePrimvar.empty()) {
                return;
            }
            for (const PXR_NS::UsdPrim& prim : prims) {
                locator.addAttribute(frameOf(prim).GetAttr(), &specs->properties);
                locator.addAttribute(referenceOf(prim).GetAttr(), &specs->properties);
            }
            for (const char* name : { kUSDProject3DInputGeometryFrame, kUSDProject3DInputReferencePoints }) {
                const PXR_NS::UsdShadeInput input = shader.GetInput(PXR_NS::TfToken(name));
                if (!input) {
                    continue;
                }
                PXR_NS::UsdShadeConnectableAPI reader;
                PXR_NS::TfToken readerOutput;
                PXR_NS::UsdShadeAttributeType readerOutputType;
                if (input.GetConnectedSource(&reader, &readerOutput, &readerOutputType)) {
                    locator.addPrim(reader.GetPrim(), &specs->prims);
                }
                locator.addAttribute(input.GetAttr(), &specs->properties);
            }
            locator.addAttribute(shader.GetPrim().GetAttribute(PXR_NS::TfToken(kUSDProject3DAttrFrameHold)), &specs->properties);
        };
        const std::vector<PXR_NS::UsdPrim>::const_iterator other = std::find_if(gprims.begin(), gprims.end(), [&referenceOf, &hasValue](const PXR_NS::UsdPrim& prim) {
            return !prim.IsA<PXR_NS::UsdGeomMesh>() && !hasValue(referenceOf(prim));
        });
        const bool materialInstanced = shader.GetPrim().IsInstanceProxy();
        if (materialInstanced || gprims.empty() || (instanced != gprims.end()) || (other != gprims.end())) {
            recordSpecs(users[materialPath], &result->kept);
            if (materialInstanced) {
                result->unbaked.push_back(UnbakedProjection { materialPath.GetString(), UnbakedProjection::eReasonInstanced, materialPath.GetString() });
            } else if (gprims.empty()) {
                result->unbaked.push_back(UnbakedProjection { materialPath.GetString(), UnbakedProjection::eReasonNotBound, std::string() });
            } else if (instanced != gprims.end()) {
                result->unbaked.push_back(UnbakedProjection { materialPath.GetString(), UnbakedProjection::eReasonInstanced, instanced->GetPath().GetString() });
            } else {
                result->unbaked.push_back(UnbakedProjection { materialPath.GetString(), UnbakedProjection::eReasonNotAMesh, other->GetPath().GetString() });
            }
            if (!materialInstanced && !authorResolvedProjector(shader, out)) {
                result->failed = materialPath.GetString();

                return;
            }
            continue;
        }

        std::vector<PXR_NS::UsdPrim> projected;
        std::vector<PXR_NS::UsdPrim> textured;
        for (const PXR_NS::UsdPrim& prim : gprims) {
            const bool ownUVs = texture.enabled && prim.IsA<PXR_NS::UsdGeomMesh>() && hasValue(PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(st));
            (ownUVs ? textured : projected).push_back(prim);
        }

        QStringList ignored;
        const auto differs = [&shader](const char* name, int defaultValue) {
            const PXR_NS::UsdShadeInput input = shader.GetInput(PXR_NS::TfToken(name));
            int value = defaultValue;

            return input && input.Get(&value) && (value != defaultValue);
        };
        if (differs("projectOn", (int)USDProject3D::eProjectOnBoth)) {
            ignored.push_back(QString::fromUtf8("Project On"));
        }
        if (differs("clip", 0)) {
            ignored.push_back(QString::fromUtf8("Clip Near Far"));
        }
        if (differs("outside", (int)USDProject3D::eOutsideBlack)) {
            ignored.push_back(QString::fromUtf8("Outside"));
        }
        // The files hold the projection as it shows live, which honours them.
        if (!ignored.isEmpty() && !projected.empty()) {
            result->ignoredControls[materialPath.GetString()] = ignored;
        }

        const PXR_NS::UsdShadeInput matrixInput = shader.GetInput(PXR_NS::TfToken(kUSDProject3DInputWorldToProjector));
        const PXR_NS::UsdShadeInput windowInput = shader.GetInput(PXR_NS::TfToken(kUSDProject3DInputPlateTransform));
        const PXR_NS::UsdShadeInput spaceInput = shader.GetInput(PXR_NS::TfToken(kUSDProject3DInputProjectionSpace));
        int space = (int)USDProject3D::eProjectionSpaceWorld;
        if (spaceInput) {
            spaceInput.Get(&space);
        }
        const bool geometrySpace = (space == (int)USDProject3D::eProjectionSpaceGeometry);
        int crop = 0;
        const PXR_NS::UsdShadeInput cropInput = shader.GetInput(PXR_NS::TfToken("crop"));
        if (cropInput) {
            cropInput.Get(&crop);
        }
        const auto mightVary = [](const PXR_NS::UsdShadeInput& input) {
            return input && input.GetAttr().ValueMightBeTimeVarying();
        };
        const bool cameraVaries = mightVary(matrixInput) || mightVary(windowInput);
        for (const PXR_NS::UsdPrim& prim : projected) {
            const PXR_NS::UsdGeomMesh mesh(prim);
            const PXR_NS::UsdGeomPrimvar framePrimvar = frameOf(prim);
            const bool hasFrame = hasValue(framePrimvar);
            const PXR_NS::UsdGeomPrimvar referencePrimvar = referenceOf(prim);
            const bool hasReference = hasValue(referencePrimvar);
            const bool hasFaces = prim.IsA<PXR_NS::UsdGeomMesh>();
            const bool varies = cameraVaries || (!hasReference && (meshMightVary(mesh) || (hasFrame && framePrimvar.ValueMightBeTimeVarying())));
            const PXR_NS::UsdPrim over = out->OverridePrim(prim.GetPath());
            if (!over) {
                result->failed = prim.GetPath().GetString();

                return;
            }
            // Over any st the layer already holds, whose time samples would win over a default.
            for (const char* name : { "primvars:st", "primvars:st:indices" }) {
                const PXR_NS::UsdAttribute attribute = over.GetAttribute(PXR_NS::TfToken(name));
                if (attribute) {
                    attribute.Clear();
                }
            }
            const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(over).CreatePrimvar(st, PXR_NS::SdfValueTypeNames->TexCoord2fArray, hasFaces ? PXR_NS::UsdGeomTokens->faceVarying : PXR_NS::UsdGeomTokens->vertex);
            if (!primvar) {
                result->failed = prim.GetPath().GetString();

                return;
            }
            const std::size_t sampleCount = varies ? times.size() : 1;
            for (std::size_t i = 0; i < sampleCount; ++i) {
                const PXR_NS::UsdTimeCode time(times[i]);
                const PXR_NS::UsdTimeCode authored = varies ? time : PXR_NS::UsdTimeCode::Default();
                PXR_NS::GfMatrix4d worldToProjector(1.);
                PXR_NS::GfMatrix4d geometryFrame(1.);
                PXR_NS::GfVec4f window(1.f, 1.f, 0.f, 0.f);
                PXR_NS::VtVec3fArray points;
                PXR_NS::VtIntArray counts;
                PXR_NS::VtIntArray indices;
                if (matrixInput) {
                    matrixInput.Get(&worldToProjector, time);
                }
                if (hasFrame) {
                    framePrimvar.Get(&geometryFrame, time);
                }
                if (windowInput) {
                    windowInput.Get(&window, time);
                }
                if (crop && ((window[0] < 1.f) || (window[1] < 1.f))) {
                    result->overscan.insert(materialPath.GetString());
                }
                if (hasReference) {
                    referencePrimvar.Get(&points);
                } else {
                    mesh.GetPointsAttr().Get(&points, time);
                }
                if (hasFaces) {
                    mesh.GetFaceVertexCountsAttr().Get(&counts, time);
                    mesh.GetFaceVertexIndicesAttr().Get(&indices, time);
                }
                // In Geometry space the projection was set up on the geometry as its own node placed
                // it, wherever it has been moved since. Reference points are already in the world.
                const PXR_NS::GfMatrix4d toReference = hasReference ? PXR_NS::GfMatrix4d(1.) : geometrySpace ? geometryFrame
                                                                                                             : PXR_NS::UsdGeomXformCache(time).GetLocalToWorldTransform(prim);
                const PXR_NS::GfMatrix4d toProjector = toReference * worldToProjector;

                PXR_NS::VtVec2fArray uvs(points.size());
                std::vector<double> depths(points.size());
                for (std::size_t p = 0; p < points.size(); ++p) {
                    const PXR_NS::GfVec4d c = PXR_NS::GfVec4d(points[p][0], points[p][1], points[p][2], 1.) * toProjector;
                    // Behind the camera the frame is mirrored through it: the UV is where the
                    // point would be in front, the face it is on wrong either way.
                    const double w = std::max(std::abs(c[3]), 1e-12);
                    depths[p] = c[3];
                    // The camera's frame is the plate's format; the texture spans its data window.
                    uvs[p] = PXR_NS::GfVec2f((float)(c[0] / w * window[0] + window[2]), (float)(c[1] / w * window[1] + window[3]));
                }
                std::size_t offset = 0;
                for (const int count : counts) {
                    double nearest = HUGE_VAL;
                    for (int v = 0; (v < count) && (offset + v < indices.size()); ++v) {
                        const int index = indices[offset + v];
                        if ((index >= 0) && ((std::size_t)index < depths.size())) {
                            nearest = std::min(nearest, depths[index]);
                        }
                    }
                    offset += (std::size_t)std::max(count, 0);
                    if ((nearest <= 0.) && (nearest != HUGE_VAL)) {
                        result->behind.insert(prim.GetPath().GetString());
                    }
                }
                if (!hasFaces && !depths.empty() && (*std::min_element(depths.begin(), depths.end()) <= 0.)) {
                    result->behind.insert(prim.GetPath().GetString());
                }
                if (!primvar.Set(uvs, authored) || (hasFaces && !primvar.SetIndices(indices, authored))) {
                    result->failed = prim.GetPath().GetString();

                    return;
                }
            }
        }

        PXR_NS::UsdShadeConnectableAPI plateSource;
        PXR_NS::TfToken plateOutput;
        PXR_NS::UsdShadeAttributeType plateType;
        const PXR_NS::UsdShadeInput plate = shader.GetInput(PXR_NS::TfToken("plate"));
        const bool plateConnected = plate && plate.GetConnectedSource(&plateSource, &plateOutput, &plateType);
        const PXR_NS::UsdShadeMaterial material(out->OverridePrim(materialPath));
        bool ok = bool(material);
        if (ok && !projected.empty()) {
            // The plate's texture, already reading st, feeds an unlit preview surface in place of the
            // projection shader. The plate holds straight colour, which the presence opacity mode
            // multiplies by the plate's alpha as the live projection does.
            PXR_NS::UsdShadeShader surface = PXR_NS::UsdShadeShader::Define(out, materialPath.AppendChild(PXR_NS::TfToken("BakedSurface")));
            PXR_NS::UsdShadeInput emissive;
            ok = surface && surface.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPreviewSurface")))
                && SceneNodeAuthoring::authorUnlitSurfaceInputs(surface, &emissive);
            if (ok && plateConnected) {
                PXR_NS::UsdShadeShader plateTexture(out->OverridePrim(plateSource.GetPath()));
                const PXR_NS::UsdShadeOutput rgb = plateTexture ? plateTexture.CreateOutput(PXR_NS::TfToken("rgb"), PXR_NS::SdfValueTypeNames->Float3) : PXR_NS::UsdShadeOutput();
                ok = rgb && emissive.ConnectToSource(rgb) && SceneNodeAuthoring::connectOpacityToAlpha(surface, plateTexture);
            } else if (ok) {
                ok = emissive.Set(PXR_NS::GfVec3f(0.f));
            }
            const PXR_NS::UsdShadeOutput surfaceOutput = ok ? surface.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeOutput();
            ok = surfaceOutput && material.CreateSurfaceOutput().ConnectToSource(surfaceOutput);
        }
        if (ok && !textured.empty()) {
            // What the projection reads as it shows live, any of which changing calls for a bake per frame.
            bool projectionVaries = cameraVaries;
            for (const PXR_NS::UsdShadeInput& input : shader.GetInputs()) {
                projectionVaries = projectionVaries || mightVary(input);
            }
            if (plateConnected) {
                projectionVaries = projectionVaries || mightVary(PXR_NS::UsdShadeShader(plateSource.GetPrim()).GetInput(PXR_NS::TfToken("file")));
            }

            // The meshes reading one set of files: each mesh, or with perMaterial all of them, which a
            // change to any re-bakes together.
            struct TexturedGroup {
                std::vector<PXR_NS::UsdPrim> meshes;
                bool varies;
            };
            std::vector<TexturedGroup> groups;
            for (const PXR_NS::UsdPrim& prim : textured) {
                const PXR_NS::UsdGeomPrimvar framePrimvar = frameOf(prim);
                const bool varies = projectionVaries || meshMightVary(PXR_NS::UsdGeomMesh(prim)) || (hasValue(framePrimvar) && framePrimvar.ValueMightBeTimeVarying());
                if (texture.perMaterial && !groups.empty()) {
                    groups.front().meshes.push_back(prim);
                    groups.front().varies = groups.front().varies || varies;
                } else {
                    groups.push_back(TexturedGroup { { prim }, varies });
                }
            }
            const bool ownMaterials = !projected.empty() || (groups.size() > 1);
            const std::map<PXR_NS::SdfPath, std::vector<PXR_NS::TfToken>>& purposes = purposesOf[materialPath];
            for (const TexturedGroup& group : groups) {
                PXR_NS::UsdShadeMaterial target = material;
                if (ownMaterials) {
                    const std::string base = materialPath.GetName() + (texture.perMaterial ? std::string() : "_" + textureNames[group.meshes.front().GetPath()]) + "_bakedTexture";
                    PXR_NS::SdfPath ownPath = materialPath.GetParentPath().AppendChild(PXR_NS::TfToken(base));
                    for (int n = 2; scene->GetPrimAtPath(ownPath) || out->GetPrimAtPath(ownPath); ++n) {
                        ownPath = materialPath.GetParentPath().AppendChild(PXR_NS::TfToken(base + std::to_string(n)));
                    }
                    target = PXR_NS::UsdShadeMaterial::Define(out, ownPath);
                    std::map<std::pair<PXR_NS::SdfPath, PXR_NS::TfToken>, std::vector<PXR_NS::SdfPath>> overridden;
                    for (const PXR_NS::UsdPrim& prim : group.meshes) {
                        const std::map<PXR_NS::SdfPath, std::vector<PXR_NS::TfToken>>::const_iterator shown = purposes.find(prim.GetPath());
                        const PXR_NS::UsdPrim over = target ? out->OverridePrim(prim.GetPath()) : PXR_NS::UsdPrim();
                        if (!over || (shown == purposes.end())) {
                            ok = false;
                            break;
                        }
                        // A collection binding of the material, on the mesh or an ancestor, wins over the mesh's direct
                        // binding however it is bound, so the mesh leaves those collections for the one it is bound to now.
                        for (const PXR_NS::TfToken& purpose : shown->second) {
                            for (PXR_NS::UsdPrim holder = prim; holder && !holder.IsPseudoRoot(); holder = holder.GetParent()) {
                                for (const PXR_NS::UsdRelationship& rel : PXR_NS::UsdShadeMaterialBindingAPI(holder).GetCollectionBindingRels(purpose)) {
                                    const PXR_NS::UsdShadeMaterialBindingAPI::CollectionBinding collectionBinding(rel);
                                    if (!collectionBinding.IsValid() || (collectionBinding.GetMaterialPath() != materialPath)) {
                                        continue;
                                    }
                                    const PXR_NS::UsdCollectionAPI collection = collectionBinding.GetCollection();
                                    if (collection.ComputeMembershipQuery().IsPathIncluded(prim.GetPath())) {
                                        const PXR_NS::UsdPrim collectionOwner = out->OverridePrim(collection.GetCollectionPath().GetPrimPath());
                                        ok = ok && collectionOwner
                                            && PXR_NS::UsdCollectionAPI(collectionOwner, collection.GetName()).CreateExcludesRel().AddTarget(prim.GetPath());
                                    }
                                }
                            }
                        }
                        const PXR_NS::UsdShadeMaterialBindingAPI binding = PXR_NS::UsdShadeMaterialBindingAPI::Apply(over);
                        for (const PXR_NS::TfToken& purpose : shown->second) {
                            ok = ok && binding.Bind(target, PXR_NS::UsdShadeTokens->fallbackStrength, purpose);
                            // An ancestor's strongerThanDescendants direct binding beats the mesh's own, and the topmost
                            // such ancestor wins, so a collection binding on it, which beats its direct one, takes the mesh.
                            PXR_NS::SdfPath strongest;
                            for (PXR_NS::UsdPrim holder = prim.GetParent(); holder && !holder.IsPseudoRoot(); holder = holder.GetParent()) {
                                const PXR_NS::UsdShadeMaterialBindingAPI holderBinding(holder);
                                const PXR_NS::UsdRelationship rel = holderBinding.GetDirectBindingRel(purpose);
                                if (rel && (holderBinding.GetDirectBinding(purpose).GetMaterialPath() == materialPath)
                                    && (PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(rel) == PXR_NS::UsdShadeTokens->strongerThanDescendants)) {
                                    strongest = holder.GetPath();
                                }
                            }
                            if (!strongest.IsEmpty()) {
                                overridden[std::make_pair(strongest, purpose)].push_back(prim.GetPath());
                            }
                        }
                    }
                    for (const std::pair<const std::pair<PXR_NS::SdfPath, PXR_NS::TfToken>, std::vector<PXR_NS::SdfPath>>& holder : overridden) {
                        const PXR_NS::UsdPrim holderOver = ok ? out->OverridePrim(holder.first.first) : PXR_NS::UsdPrim();
                        if (!holderOver) {
                            ok = false;
                            break;
                        }
                        const PXR_NS::TfToken& purpose = holder.first.second;
                        const std::string stem = (purpose == PXR_NS::UsdShadeTokens->allPurpose) ? target.GetPath().GetName() : target.GetPath().GetName() + "_" + purpose.GetString();
                        // A name already used for a collection or collection binding on the ancestor would keep that
                        // collection's members, which include meshes that are not baked.
                        const auto nameTaken = [&holder, &purpose, &scene, &out](const PXR_NS::TfToken& candidate) {
                            for (const PXR_NS::UsdPrim& existing : { scene->GetPrimAtPath(holder.first.first), out->GetPrimAtPath(holder.first.first) }) {
                                if (existing
                                    && (existing.HasAPI<PXR_NS::UsdCollectionAPI>(candidate)
                                        || existing.HasRelationship(PXR_NS::TfToken("collection:" + candidate.GetString() + ":includes"))
                                        || PXR_NS::UsdShadeMaterialBindingAPI(existing).GetCollectionBindingRel(candidate, purpose))) {
                                    return true;
                                }
                            }

                            return false;
                        };
                        PXR_NS::TfToken name(stem);
                        for (int n = 2; nameTaken(name); ++n) {
                            name = PXR_NS::TfToken(stem + std::to_string(n));
                        }
                        PXR_NS::UsdCollectionAPI collection = PXR_NS::UsdCollectionAPI::Apply(holderOver, name);
                        for (const PXR_NS::SdfPath& meshPath : holder.second) {
                            ok = ok && collection && collection.CreateIncludesRel().AddTarget(meshPath);
                        }
                        ok = ok && collection && PXR_NS::UsdShadeMaterialBindingAPI::Apply(holderOver).Bind(collection, target, name, PXR_NS::UsdShadeTokens->strongerThanDescendants, purpose);
                    }
                    if (!ok) {
                        break;
                    }
                }
                // The files hold the projection's straight colour with its alpha, which the surface reads as opacity.
                const PXR_NS::SdfPath targetPath = (ok && target) ? target.GetPath() : PXR_NS::SdfPath();
                PXR_NS::UsdShadeShader surface = targetPath.IsEmpty() ? PXR_NS::UsdShadeShader() : PXR_NS::UsdShadeShader::Define(out, targetPath.AppendChild(PXR_NS::TfToken("BakedSurface")));
                PXR_NS::UsdShadeShader reader = surface ? PXR_NS::UsdShadeShader::Define(out, targetPath.AppendChild(PXR_NS::TfToken("BakedTextureReader"))) : PXR_NS::UsdShadeShader();
                PXR_NS::UsdShadeShader files = reader ? PXR_NS::UsdShadeShader::Define(out, targetPath.AppendChild(PXR_NS::TfToken("BakedTexture"))) : PXR_NS::UsdShadeShader();
                const PXR_NS::UsdShadeInput varname = reader ? reader.CreateInput(PXR_NS::TfToken("varname"), PXR_NS::SdfValueTypeNames->String) : PXR_NS::UsdShadeInput();
                const PXR_NS::UsdShadeOutput coordinates = reader ? reader.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float2) : PXR_NS::UsdShadeOutput();
                const PXR_NS::UsdShadeInput filesSt = files ? files.CreateInput(st, PXR_NS::SdfValueTypeNames->Float2) : PXR_NS::UsdShadeInput();
                const PXR_NS::UsdShadeOutput rgb = files ? files.CreateOutput(PXR_NS::TfToken("rgb"), PXR_NS::SdfValueTypeNames->Float3) : PXR_NS::UsdShadeOutput();
                PXR_NS::UsdShadeInput emissive;
                ok = files && surface.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPreviewSurface")))
                    && reader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPrimvarReader_float2")))
                    && files.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdUVTexture")))
                    && varname && varname.Set(st.GetString())
                    && coordinates && filesSt && filesSt.ConnectToSource(coordinates)
                    && SceneNodeAuthoring::authorUnlitSurfaceInputs(surface, &emissive)
                    && rgb && emissive.ConnectToSource(rgb) && SceneNodeAuthoring::connectOpacityToAlpha(surface, files);
                const PXR_NS::UsdShadeOutput surfaceOutput = ok ? surface.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeOutput();
                ok = surfaceOutput && target.CreateSurfaceOutput().ConnectToSource(surfaceOutput);
                if (!ok) {
                    break;
                }

                for (const PXR_NS::UsdPrim& prim : group.meshes) {
                    result->texture.meshes.push_back(prim.GetPath());
                    result->texture.groups[prim.GetPath()] = texture.perMaterial ? materialPath : prim.GetPath();
                    if (group.varies) {
                        result->texture.varyingMeshes.insert(prim.GetPath());
                    }
                }
                result->texture.varies = result->texture.varies || group.varies;
                textureReaders.push_back(TextureReader { files, group.varies, group.meshes.front().GetPath() });
            }
        }
        const PXR_NS::UsdPrim projection = ok ? out->OverridePrim(shader.GetPath()) : PXR_NS::UsdPrim();
        if (!projection || !projection.SetActive(false)) {
            result->failed = materialPath.GetString();

            return;
        }
        recordSpecs(gprims, &result->baked);
    }

    const std::map<PXR_NS::SdfPath, std::string> stillPatterns = MaterialBake::groupPathPatterns(texture.path, result->texture.groups);
    std::vector<std::map<PXR_NS::SdfPath, std::string>> framePatterns;
    if (!textureReaders.empty() && result->texture.varies) {
        for (const std::string& framePath : texture.framePaths) {
            framePatterns.push_back(MaterialBake::groupPathPatterns(framePath, result->texture.groups));
        }
    }
    for (TextureReader& reader : textureReaders) {
        const PXR_NS::UsdShadeInput file = reader.files.CreateInput(PXR_NS::TfToken("file"), PXR_NS::SdfValueTypeNames->Asset);
        bool ok = bool(file);
        if (!result->texture.varies) {
            const std::map<PXR_NS::SdfPath, std::string>::const_iterator pattern = stillPatterns.find(reader.mesh);
            ok = ok && (pattern != stillPatterns.end()) && file.Set(PXR_NS::SdfAssetPath(pattern->second));
        } else if (!reader.varies) {
            ok = ok && !framePatterns.empty() && framePatterns.front().count(reader.mesh) && file.Set(PXR_NS::SdfAssetPath(framePatterns.front().at(reader.mesh)));
        } else {
            for (std::size_t i = 0; ok && (i < times.size()) && (i < framePatterns.size()); ++i) {
                const std::map<PXR_NS::SdfPath, std::string>::const_iterator pattern = framePatterns[i].find(reader.mesh);
                ok = (pattern != framePatterns[i].end()) && file.Set(PXR_NS::SdfAssetPath(pattern->second), PXR_NS::UsdTimeCode(times[i]));
            }
        }
        if (!ok) {
            result->failed = reader.files.GetPath().GetString();

            return;
        }
    }
} // bakeProjections

// Of baked, what kept does not reach, and all of always, by written stack.
std::map<std::size_t, std::vector<PXR_NS::SdfPath>>
getStrippableSpecs(const WrittenSpecs& baked,
                   const WrittenSpecs& kept,
                   const WrittenSpecs& always)
{
    WrittenSpecs strippable = always;

    for (const WrittenSpec& spec : baked) {
        if (!kept.count(spec)) {
            strippable.insert(spec);
        }
    }
    std::map<std::size_t, std::vector<PXR_NS::SdfPath>> byStack;
    for (const WrittenSpec& spec : strippable) {
        byStack[spec.first].push_back(spec.second);
    }

    return byStack;
}

void
stripProjectionSpecs(const PXR_NS::SdfLayerRefPtr& layer,
                     const std::vector<PXR_NS::SdfPath>& properties,
                     const std::vector<PXR_NS::SdfPath>& prims)
{
    for (const PXR_NS::SdfPath& path : properties) {
        const PXR_NS::SdfPropertySpecHandle property = layer->GetPropertyAtPath(path);
        if (property) {
            layer->GetPrimAtPath(path.GetPrimPath())->RemoveProperty(property);
        }
    }
    for (const PXR_NS::SdfPath& path : prims) {
        const PXR_NS::SdfPrimSpecHandle prim = layer->GetPrimAtPath(path);
        const PXR_NS::SdfPrimSpecHandle parent = prim ? layer->GetPrimAtPath(path.GetParentPath()) : PXR_NS::SdfPrimSpecHandle();
        if (parent) {
            parent->RemoveNameChild(prim);
        }
    }
}
} // anonymous namespace

USDWrite::USDWrite(NodePtr node)
    : NativeEffectBase(node)
    , _writeCount(0)
{
}

USDWrite::~USDWrite()
{
}

const NodeSpec*
USDWrite::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDWrite::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobOutputFilePtr filename = createKnob<KnobOutputFile>(tr("File"));
    filename->setName(kUSDWriteParamFile);
    filename->turnOffSequences();
    filename->setHintToolTip(tr("The USD file to write: .usda for text, .usdc for binary, .usd for binary under the name "
                                "every USD application opens. An existing file is overwritten."));
    page->addKnob(filename);
    _filename = filename;

    KnobChoicePtr exportMode = createKnob<KnobChoice>(tr("Export Mode"));
    exportMode->setName(kUSDWriteParamExportMode);
    exportMode->setHintToolTip(tr("What goes into the file."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("layered", tr("Layered").toStdString(),
                                       tr("Flattens what the nodes of this project authored into the file, and keeps the USD "
                                          "files the scene reads (USDRead's) as sublayers, so they are referred to rather "
                                          "than copied. Each file keeps its strength: what was authored below one goes to "
                                          "a file of its own beside the written one (name_layer1.usda, ...), sublayered "
                                          "below it, and so does what a node places under one of its prims, as USDXformPrim "
                                          "does its inputs, which the written file references. Files of those names that the write does not produce, left by an earlier write, are "
                                          "removed.")
                                           .toStdString()));
        options.push_back(ChoiceOption("flattened", tr("Flattened").toStdString(),
                                       tr("Bakes the whole composed scene, the files it reads included, into the file, which "
                                          "then stands on its own. Sidecar files a layered write to the same name left beside it "
                                          "(name_layer1.usda, ...) are removed, with a warning naming them, unless the scene reads them.")
                                           .toStdString()));
        exportMode->populateChoices(options);
    }
    exportMode->setDefaultValue(eExportModeLayered);
    exportMode->setAnimationEnabled(false);
    page->addKnob(exportMode);
    _exportMode = exportMode;

    KnobChoicePtr pathMode = createKnob<KnobChoice>(tr("Asset Paths"));
    pathMode->setName(kUSDWriteParamPathMode);
    pathMode->setHintToolTip(tr("How the file refers to other files: the sublayers it reads in Layered mode, and the "
                                "textures and other assets of the scene."));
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
    pathMode->setDefaultValue(ePathModeRelative);
    pathMode->setAnimationEnabled(false);
    page->addKnob(pathMode);
    _pathMode = pathMode;

    KnobBoolPtr exportLiveTextures = createKnob<KnobBool>(tr("Export Live Textures"));
    exportLiveTextures->setName(kUSDWriteParamExportLiveTextures);
    exportLiveTextures->setHintToolTip(tr("Renders the images a USDPreviewSurface's image inputs feed the scene to OpenEXR files in "
                                          "<file name>_textures beside the file (scene.usda_textures for scene.usda), one per frame for an "
                                          "image that changes over time and one per UDIM tile, and points the materials at them. Off, the file names the images as only this "
                                          "Natron session can read them."));
    exportLiveTextures->setDefaultValue(true);
    exportLiveTextures->setAnimationEnabled(false);
    page->addKnob(exportLiveTextures);
    _exportLiveTextures = exportLiveTextures;

    KnobBoolPtr bakeToTexture = createKnob<KnobBool>(tr("Bake To Texture"));
    bakeToTexture->setName(kUSDWriteParamBakeToTexture);
    bakeToTexture->setHintToolTip(tr("How a USDProject3D projection onto a mesh with UVs of its own (primvars:st) is written for "
                                     "renderers other than Storm. On, the projection is baked, as it shows live, into UDIM "
                                     "OpenEXR files at Bake Texture Path, which the mesh reads through its own UVs, left as "
                                     "they are; faces behind the projecting camera take the projection's Outside colour. Off, "
                                     "the mesh's UVs are replaced by the projection's, which read the image directly and "
                                     "write no file. A mesh without UVs is given the projection's either way."));
    bakeToTexture->setDefaultValue(false);
    bakeToTexture->setAnimationEnabled(false);
    page->addKnob(bakeToTexture);
    _bakeToTexture = bakeToTexture;

    KnobOutputFilePtr bakeTexturePath = createKnob<KnobOutputFile>(tr("Bake Texture Path"));
    bakeTexturePath->setName(kUSDWriteParamBakeTexturePath);
    bakeTexturePath->setHintToolTip(tr("The OpenEXR files Bake To Texture writes, one per group of Bake Grouping and UDIM tile "
                                       "its UVs cover. A relative path is relative to File's folder. <UDIM> stands for the tile "
                                       "number, <file> for File without its extension and <group> for the group's mesh or "
                                       "material, its prim path with '/' and other characters a file name cannot hold made '_': "
                                       "for scene.usda and /World/Box, scene_textures/World_Box/proj.1001.exr. Groups whose paths "
                                       "give the same name add _2, _3 and so on in path order, and a path without <group> bakes "
                                       "more than one group into folders named so, inserted before the file name. When a "
                                       "projection changes over the frame range, a file is baked per frame: a frame token such as "
                                       "#### places its number, and without one it goes before .exr (proj.1001.0001.exr). The "
                                       "exported scene refers to the files as Asset Paths says. Missing folders are created and "
                                       "existing files are overwritten."));
    bakeTexturePath->setDefaultValue("<file>_textures/<group>/proj.<UDIM>.exr");
    bakeTexturePath->setAnimationEnabled(false);
    page->addKnob(bakeTexturePath);
    _bakeTexturePath = bakeTexturePath;

    KnobChoicePtr bakeGrouping = createKnob<KnobChoice>(tr("Bake Grouping"));
    bakeGrouping->setName(kUSDWriteParamBakeGrouping);
    bakeGrouping->setHintToolTip(tr("Which meshes Bake To Texture bakes into one UDIM texture set, named by <group> in Bake "
                                    "Texture Path."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("perMesh", tr("Per Mesh").toStdString(),
                                       tr("Each mesh bakes its own set, so meshes laid out over the same tiles do not overwrite "
                                          "each other. <group> is the mesh's path, and meshes sharing a material are each given "
                                          "a material of their own, <material>_<mesh>_bakedTexture, reading their set.")
                                           .toStdString()));
        options.push_back(ChoiceOption("perMaterial", tr("Per Material").toStdString(),
                                       tr("The meshes bound to one material bake into one set, which the material reads. <group> "
                                          "is the material's path. Where meshes of a set overlap in UV, the later mesh in the "
                                          "scene wins.")
                                           .toStdString()));
        bakeGrouping->populateChoices(options);
    }
    bakeGrouping->setDefaultValue((int)eBakeGroupingPerMesh);
    bakeGrouping->setAnimationEnabled(false);
    page->addKnob(bakeGrouping);
    _bakeGrouping = bakeGrouping;

    KnobIntPtr bakeResolution = createKnob<KnobInt>(tr("Bake Resolution"));
    bakeResolution->setName(kUSDWriteParamBakeResolution);
    bakeResolution->setHintToolTip(tr("The width and height, in texels, of each UDIM tile Bake To Texture writes."));
    bakeResolution->setDefaultValue(1024);
    bakeResolution->setMinimum(1);
    bakeResolution->setDisplayMinimum(1);
    bakeResolution->setDisplayMaximum(8192);
    bakeResolution->setAnimationEnabled(false);
    page->addKnob(bakeResolution);
    _bakeResolution = bakeResolution;

    KnobChoicePtr frameRange = createKnob<KnobChoice>(tr("Frame Range"));
    frameRange->setName(kUSDWriteParamFrameRange);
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
    frameRange->setDefaultValue(eFrameRangeProject);
    frameRange->setAnimationEnabled(false);
    page->addKnob(frameRange);
    _frameRange = frameRange;

    KnobIntPtr firstFrame = createKnob<KnobInt>(tr("First Frame"));
    firstFrame->setName(kUSDWriteParamFirstFrame);
    firstFrame->setHintToolTip(tr("The first frame to write, when the frame range is Manual."));
    firstFrame->setDefaultValue(0);
    firstFrame->setAnimationEnabled(false);
    firstFrame->disableSlider();
    firstFrame->setAddNewLine(false);
    page->addKnob(firstFrame);
    _firstFrame = firstFrame;

    KnobIntPtr lastFrame = createKnob<KnobInt>(tr("Last Frame"));
    lastFrame->setName(kUSDWriteParamLastFrame);
    lastFrame->setHintToolTip(tr("The last frame to write, when the frame range is Manual."));
    lastFrame->setDefaultValue(0);
    lastFrame->setAnimationEnabled(false);
    lastFrame->disableSlider();
    page->addKnob(lastFrame);
    _lastFrame = lastFrame;

    refreshFrameRangeKnobs();
    refreshBakeKnobs();
} // USDWrite::initializeKnobs

void
USDWrite::onKnobsLoaded()
{
    refreshFrameRangeKnobs();
    refreshBakeKnobs();
}

void
USDWrite::refreshBakeKnobs()
{
    KnobBoolPtr bakeToTexture = _bakeToTexture.lock();
    const bool baking = bakeToTexture && bakeToTexture->getValue();

    for (const KnobIPtr& knob : { KnobIPtr(_bakeTexturePath.lock()), KnobIPtr(_bakeGrouping.lock()), KnobIPtr(_bakeResolution.lock()) }) {
        if (knob) {
            knob->setAllDimensionsEnabled(baking);
        }
    }
}

void
USDWrite::refreshFrameRangeKnobs()
{
    KnobChoicePtr frameRange = _frameRange.lock();
    const bool manual = frameRange && (frameRange->getValue() == eFrameRangeManual);

    setSecretAndDisabled(_firstFrame.lock(), !manual);
    setSecretAndDisabled(_lastFrame.lock(), !manual);
}

bool
USDWrite::knobChanged(KnobI* k,
                      ValueChangedReasonEnum reason,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    if (reason == eValueChangedReasonTimeChanged) {
        return false;
    }
    KnobBoolPtr bakeToTexture = _bakeToTexture.lock();
    if (bakeToTexture && (k == bakeToTexture.get())) {
        refreshBakeKnobs();

        return true;
    }
    KnobChoicePtr frameRange = _frameRange.lock();
    if (!frameRange || (k != frameRange.get())) {
        return false;
    }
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
    refreshFrameRangeKnobs();

    return true;
}

void
USDWrite::getFrameRange(double* first,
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
USDWrite::dependsOnProjectFrameRange() const
{
    KnobChoicePtr frameRange = _frameRange.lock();

    return !frameRange || (frameRange->getValue() != eFrameRangeManual);
}

StatusEnum
USDWrite::renderScene(const SceneRenderActionArgs& args,
                      ScenePayload* outputScene,
                      std::string* /*errorMessage*/)
{
    *outputScene = args.getInputScene(0);

    return eStatusOK;
}

StatusEnum
USDWrite::writeFrameRange(int firstFrame,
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

    KnobOutputFilePtr filename = _filename.lock();
    const QString pattern = filename ? filename->generateFileNameAtTime(firstFrame, view) : QString();
    if (pattern.isEmpty()) {
        return fail(tr("No file to write: set File."));
    }
    const QFileInfo outputInfo(QDir::current().absoluteFilePath(pattern));
    const QString outputPath = QDir::cleanPath(outputInfo.absoluteFilePath());
    const QString extension = outputInfo.suffix().toLower();
    if ((extension != QString::fromUtf8("usd")) && (extension != QString::fromUtf8("usda")) && (extension != QString::fromUtf8("usdc"))) {
        return fail(tr("%1 is not a USD file name: it must end in .usd, .usda or .usdc.").arg(outputPath));
    }
    const QString outputDir = outputInfo.absolutePath();
    if (!QDir().mkpath(outputDir)) {
        return fail(tr("Cannot create the directory %1.").arg(outputDir));
    }

    KnobBoolPtr bakeToTextureKnob = _bakeToTexture.lock();
    KnobOutputFilePtr bakeTexturePathKnob = _bakeTexturePath.lock();
    KnobIntPtr bakeResolutionKnob = _bakeResolution.lock();
    KnobChoicePtr bakeGroupingKnob = _bakeGrouping.lock();
    TextureBakeSettings textureBake;
    textureBake.enabled = bakeToTextureKnob && bakeToTextureKnob->getValue();
    textureBake.perMaterial = bakeGroupingKnob && (bakeGroupingKnob->getValue() == (int)eBakeGroupingPerMaterial);
    const int bakeResolution = bakeResolutionKnob ? bakeResolutionKnob->getValue() : 1024;
    if (textureBake.enabled) {
        const QString fileStem = QDir(outputDir).filePath(outputInfo.completeBaseName());
        const auto bakePathAt = [&](int frame) {
            QString path = bakeTexturePathKnob ? bakeTexturePathKnob->generateFileNameAtTime(frame, view) : QString();
            path.replace(QString::fromUtf8("<file>"), fileStem);

            return path.isEmpty() ? QString() : QDir::cleanPath(QDir(outputDir).absoluteFilePath(path));
        };
        const QString bakePath = bakePathAt(firstFrame);
        if (bakePath.isEmpty()) {
            return fail(tr("No file to bake the projections into: set Bake Texture Path, or turn off Bake To Texture."));
        }
        if (!bakePath.contains(QString::fromUtf8("<UDIM>"))) {
            return fail(tr("%1 holds no <UDIM> token, which stands for the tile number, as in <file>_textures/<group>/proj.<UDIM>.exr.").arg(bakePath));
        }
        if (QFileInfo(bakePath).suffix().toLower() != QString::fromUtf8("exr")) {
            return fail(tr("%1 is not an OpenEXR file name: it must end in .exr.").arg(bakePath));
        }
        if (bakeResolution <= 0) {
            return fail(tr("Bake Resolution must be at least 1."));
        }
        const bool framed = (bakePathAt(firstFrame + 1) != bakePath);
        textureBake.path = bakePath.toStdString();
        for (int frame = firstFrame; frame <= lastFrame; ++frame) {
            QString path = bakePathAt(frame);
            if (!framed) {
                path.chop(4);
                path += QString::fromUtf8(".%1.exr").arg(frame, 4, 10, QLatin1Char('0'));
            }
            textureBake.framePaths.push_back(path.toStdString());
        }
    }

    ScenePayload scene;
    std::string sceneError;
    if (evaluateScene(EvaluateSceneArgs(firstFrame, view), &scene, &sceneError) != eRenderRoIRetCodeOk) {
        return fail(sceneError.empty() ? tr("The input scene could not be evaluated.") : QString::fromStdString(sceneError));
    }

    KnobChoicePtr exportModeKnob = _exportMode.lock();
    KnobChoicePtr pathModeKnob = _pathMode.lock();
    const ExportModeEnum exportMode = (exportModeKnob && (exportModeKnob->getValue() == (int)eExportModeFlattened)) ? eExportModeFlattened : eExportModeLayered;
    const PathModeEnum pathMode = (pathModeKnob && (pathModeKnob->getValue() == (int)ePathModeAbsolute)) ? ePathModeAbsolute : ePathModeRelative;
    AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    const SceneMetadata& metadata = scene.getMetadata();
    const double startTime = SceneOps::frameToTimeCode(scene, firstFrame, fps);
    const double endTime = SceneOps::frameToTimeCode(scene, lastFrame, fps);

    KnobBoolPtr exportLiveTexturesKnob = _exportLiveTextures.lock();
    const bool exportLiveTextures = exportLiveTexturesKnob && exportLiveTexturesKnob->getValue();
    // The whole file name, so that scene.usda and scene.usdc beside it keep their textures apart.
    const QString texturesDir = QDir(outputDir).filePath(outputInfo.fileName() + QString::fromUtf8("_textures"));
    std::map<std::string, LiveTextureExport> liveTextures = planLiveTextureExports(SceneOps::getLiveTextures(scene), texturesDir);
    // natron:// URIs written as they are, which only this session resolves.
    std::set<std::string> unexportedLiveTextures;
    // natron:// URIs no live texture of the scene authors, such as those of a file written earlier.
    std::set<std::string> staleLiveTextures;
    std::set<std::string> missingTilesWarnings;
    // The textures of image inputs whose node was deleted, which nothing can render, and the nodes
    // that author them. Written without them, their materials show their own colour.
    std::set<std::string> deletedSourceUris;
    std::map<std::string, std::string> deletedSourceConsumers;
    for (const std::pair<const std::string, LiveTextureExport>& live : liveTextures) {
        const NodePtr source = live.second.source.node.lock();
        if (source && source->isActivated()) {
            continue;
        }
        const NodePtr consumer = live.second.source.consumer.lock();
        deletedSourceUris.insert(live.first);
        deletedSourceConsumers[live.first] = consumer ? consumer->getFullyQualifiedName() : std::string();
    }
    std::set<std::string> materialsWithoutDeletedSources;

    PXR_NS::TfErrorMark mark;
    // What is written, the file itself first, then, in layered mode, the sidecars beside it: the
    // runs of anonymous layers below a file the scene reads, and the stacks of the anonymous layers
    // the written layers reference.
    struct Written {
        QString path;
        PXR_NS::SdfLayerRefPtr layer;
    };
    std::vector<Written> written;
    ProjectionBake projectionBake;
    // The files the write produces or references, which a removal of stale sidecars spares.
    std::set<QString> keep;
    {
        // The scene's layers are read while they are flattened: no write may edit them meanwhile.
        SceneWriteBarrier::ReadScope read;
        // The written stacks, the scene's first. Each anonymous layer a written layer references
        // is one stack, numbered among the sidecars in the order the written layers reference it,
        // so the same scene gets the same names.
        std::vector<WrittenStack> stacks(1);
        stacks[0].path = outputPath;
        stacks[0].tcps = metadata.timeCodesPerSecond;
        stacks[0].hasRange = true;
        stacks[0].startTime = startTime;
        stacks[0].endTime = endTime;
        std::map<std::string, std::size_t> stackOfLayer;
        std::vector<StackArc> arcs;
        WrittenSpecLocator locator;
        locator.flattened = (exportMode == eExportModeFlattened);
        int sidecarIndex = 0;
        const auto nextSidecarPath = [&]() {
            return QDir(outputDir).filePath(QString::fromUtf8("%1_layer%2.%3").arg(outputInfo.completeBaseName()).arg(++sidecarIndex).arg(outputInfo.suffix()));
        };
        const auto flattenFailure = [&]() {
            const std::string errors = takeUsdErrors(mark);

            return fail(tr("The scene could not be flattened%1").arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors)));
        };
        if (exportMode == eExportModeFlattened) {
            PXR_NS::UsdStageRefPtr stage = SceneOps::compose(scene);
            stacks[0].layout.output = stage ? stage->Flatten(false) : PXR_NS::SdfLayerRefPtr();
            if (!stacks[0].layout.output) {
                return flattenFailure();
            }
            // The flattened file holds what these files author, but the nodes reading them, a
            // USDRead of one, still need them.
            for (const PXR_NS::SdfLayerHandle& layer : stage->GetUsedLayers()) {
                const std::string realPath = layer ? layer->GetRealPath() : std::string();
                if (!realPath.empty()) {
                    keep.insert(QDir::cleanPath(QString::fromStdString(realPath)));
                }
            }
        } else {
            for (std::size_t i = 0; i < stacks.size(); ++i) {
                std::vector<StackItem> items;
                if (i == 0) {
                    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(scene);
                    for (std::vector<SceneLayerEntry>::const_reverse_iterator it = layers.rbegin(); it != layers.rend(); ++it) {
                        // As composition maps a sublayer of the root: by the ratio of their time codes per second.
                        const PXR_NS::SdfLayerOffset toRoot(0., metadata.timeCodesPerSecond / it->layer->GetTimeCodesPerSecond());
                        appendLayerStack(it->layer, toRoot, &items);
                    }
                } else {
                    appendLayerStack(stacks[i].source, PXR_NS::SdfLayerOffset(), &items);
                }
                for (const StackItem& item : items) {
                    if (!item.external) {
                        locator.stacksOfLayer[item.source].push_back(i);
                    }
                }
                StackLayout layout;
                if (!layOutStack(items, stacks[i].tcps, &layout)) {
                    return flattenFailure();
                }
                std::vector<PXR_NS::SdfLayerRefPtr> layers(1, layout.output);
                std::vector<QString> runPaths;
                for (const StackItem& item : layout.sublayers) {
                    runPaths.push_back(item.external ? QString() : nextSidecarPath());
                    if (!item.external) {
                        layers.push_back(item.layer);
                    }
                }
                stacks[i].layout = layout;
                stacks[i].runPaths = runPaths;

                for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
                    for (const AnonymousArc& arc : anonymousArcs(layer)) {
                        std::map<std::string, std::size_t>::const_iterator found = stackOfLayer.find(arc.identifier);
                        std::size_t to = 0;
                        if (found != stackOfLayer.end()) {
                            to = found->second;
                        } else {
                            const PXR_NS::SdfLayerHandle referenced = PXR_NS::SdfLayer::Find(arc.identifier);
                            if (!referenced) {
                                return fail(tr("The scene refers to the layer %1, which no longer exists.").arg(QString::fromStdString(arc.identifier)));
                            }
                            to = stacks.size();
                            stackOfLayer[arc.identifier] = to;
                            WrittenStack stack;
                            stack.source = PXR_NS::SdfLayerRefPtr(referenced);
                            stack.path = nextSidecarPath();
                            stack.tcps = referenced->GetTimeCodesPerSecond();
                            stacks.push_back(stack);
                        }
                        // As composition maps a reference: its offset, then the scale between the
                        // two layers' time codes per second.
                        arcs.push_back(StackArc { i, to, arc.offset * PXR_NS::SdfLayerOffset(0., stacks[i].tcps / stacks[to].tcps) });
                    }
                }
            }
            propagateRanges(arcs, &stacks);
        }

        // Before the asset paths are rewritten: the baked surfaces read the plates' live textures.
        {
            std::vector<double> times;
            for (int frame = firstFrame; frame <= lastFrame; ++frame) {
                times.push_back(SceneOps::frameToTimeCode(scene, frame, fps));
            }
            // The bake's overs go through schemas, which see a prim as a material or a shader only
            // where its definition composes: a layered stack whose strongest layers come from
            // another node, a USDRead above the geometry, holds those definitions below the output.
            std::vector<std::string> definitions;
            for (const StackItem& item : stacks[0].layout.sublayers) {
                definitions.push_back(item.layer->GetIdentifier());
            }
            stacks[0].layout.output->SetSubLayerPaths(definitions);
            bakeProjections(SceneOps::compose(scene), stacks[0].layout.output, times, locator, textureBake, &projectionBake);
            stacks[0].layout.output->SetSubLayerPaths(std::vector<std::string>());
            if (projectionBake.failed.empty()) {
                const std::map<std::size_t, std::vector<PXR_NS::SdfPath>> properties = getStrippableSpecs(projectionBake.baked.properties, projectionBake.kept.properties, projectionBake.networks.properties);
                const std::map<std::size_t, std::vector<PXR_NS::SdfPath>> prims = getStrippableSpecs(projectionBake.baked.prims, projectionBake.kept.prims, projectionBake.networks.prims);
                const std::vector<PXR_NS::SdfPath> none;
                for (std::size_t i = 0; i < stacks.size(); ++i) {
                    const std::map<std::size_t, std::vector<PXR_NS::SdfPath>>::const_iterator stackProperties = properties.find(i);
                    const std::map<std::size_t, std::vector<PXR_NS::SdfPath>>::const_iterator stackPrims = prims.find(i);
                    const std::vector<PXR_NS::SdfPath>& propertyPaths = (stackProperties != properties.end()) ? stackProperties->second : none;
                    const std::vector<PXR_NS::SdfPath>& primPaths = (stackPrims != prims.end()) ? stackPrims->second : none;
                    stripProjectionSpecs(stacks[i].layout.output, propertyPaths, primPaths);
                    for (const StackItem& item : stacks[i].layout.sublayers) {
                        if (!item.external) {
                            stripProjectionSpecs(item.layer, propertyPaths, primPaths);
                        }
                    }
                }
            }
            if (!projectionBake.failed.empty()) {
                const std::string errors = takeUsdErrors(mark);

                return fail(tr("The projection on %1 could not be baked for export%2").arg(QString::fromStdString(projectionBake.failed)).arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors)));
            }
        }

        const auto finish = [&](const PXR_NS::SdfLayerRefPtr& layer, const WrittenStack& stack) {
            if (stack.hasRange) {
                clipTimeSamples(layer, stack.startTime, stack.endTime);
            }
            for (const std::pair<const std::string, PXR_NS::SdfPath>& removed : removeTexturesReading(layer, deletedSourceUris)) {
                const std::string& consumer = deletedSourceConsumers[removed.first];
                materialsWithoutDeletedSources.insert(consumer.empty() ? removed.second.GetString() : consumer);
            }
            PXR_NS::UsdUtilsModifyAssetPaths(layer, [&](const std::string& assetPath) {
                const std::map<std::string, std::size_t>::const_iterator sidecar = stackOfLayer.find(assetPath);
                if (sidecar != stackOfLayer.end()) {
                    return rewriteAssetPath(stacks[sidecar->second].path.toStdString(), outputDir, pathMode);
                }
                if (assetPath.compare(0, std::string(kLiveTextureScheme "://").size(), kLiveTextureScheme "://") == 0) {
                    const std::map<std::string, LiveTextureExport>::iterator live = liveTextures.find(assetPath);
                    if (live == liveTextures.end()) {
                        staleLiveTextures.insert(assetPath);

                        return assetPath;
                    }
                    if (live->second.source.isUdim() && !live->second.source.missingTilesWarning.empty()) {
                        missingTilesWarnings.insert(live->second.source.missingTilesWarning);
                    }
                    if (!exportLiveTextures) {
                        unexportedLiveTextures.insert(assetPath);

                        return assetPath;
                    }
                    live->second.needed = true;

                    return rewriteAssetPath(live->second.path.toStdString(), outputDir, pathMode);
                }
                const QString referenced = referencedFilePath(assetPath);
                if (!referenced.isEmpty()) {
                    keep.insert(referenced);
                }

                return rewriteAssetPath(assetPath, outputDir, pathMode);
            });
        };
        for (const WrittenStack& stack : stacks) {
            const PXR_NS::SdfLayerRefPtr& output = stack.layout.output;
            finish(output, stack);
            if (!stack.source) {
                authorStageMetadata(output, metadata, startTime, endTime, fps);
            } else {
                // Only a stage's root layer's metadata takes effect, but a sidecar opened on its
                // own reads as the layer it stands for.
                const PXR_NS::SdfPath& rootPath = PXR_NS::SdfPath::AbsoluteRootPath();
                for (const PXR_NS::TfToken& field : { PXR_NS::UsdGeomTokens->upAxis, PXR_NS::UsdGeomTokens->metersPerUnit }) {
                    PXR_NS::VtValue value;
                    if (stack.source->HasField(rootPath, field, &value)) {
                        output->SetField(rootPath, field, value);
                    }
                }
                if (stack.source->HasDefaultPrim()) {
                    output->SetDefaultPrim(stack.source->GetDefaultPrim());
                }
                output->SetTimeCodesPerSecond(stack.tcps);
            }
            written.push_back(Written { stack.path, output });

            // After the asset paths are rewritten, which would drop the offsets of the sublayers.
            std::vector<std::string> subLayerPaths;
            PXR_NS::SdfLayerOffsetVector subLayerOffsets;
            for (std::size_t i = 0; i < stack.layout.sublayers.size(); ++i) {
                const StackItem& item = stack.layout.sublayers[i];
                if (item.external) {
                    subLayerPaths.push_back(rewriteAssetPath(item.layer->GetIdentifier(), outputDir, pathMode));
                    // Authored so that composition, which scales by the ratio of the two layers' time
                    // codes per second, arrives at the offset the stack had.
                    subLayerOffsets.push_back(authoredOffset(item.toRoot, item.layer, stack.tcps));
                    continue;
                }
                // A run below a file goes to a file of its own beside the written one.
                finish(item.layer, stack);
                item.layer->SetTimeCodesPerSecond(stack.tcps);
                written.push_back(Written { stack.runPaths[i], item.layer });
                subLayerPaths.push_back(rewriteAssetPath(stack.runPaths[i].toStdString(), outputDir, pathMode));
                subLayerOffsets.push_back(PXR_NS::SdfLayerOffset());
            }
            output->SetSubLayerPaths(subLayerPaths);
            for (std::size_t i = 0; i < subLayerOffsets.size(); ++i) {
                output->SetSubLayerOffset(subLayerOffsets[i], (int)i);
            }
        }
        for (const WrittenStack& stack : stacks) {
            for (const StackItem& item : stack.layout.sublayers) {
                if (!item.external) {
                    continue;
                }
                const QString realPath = QDir::cleanPath(QString::fromStdString(item.layer->GetRealPath()));
                keep.insert(realPath);
                for (const Written& w : written) {
                    if (realPath == w.path) {
                        return fail(tr("%1 is read by the scene it would be overwritten with: write to another file, or use Flattened mode.").arg(w.path));
                    }
                }
            }
        }
    }
    QStringList tileWarnings;
    // A <UDIM> path is resolved by looking for each tile's file on disk, so a file left by an
    // earlier export, of a tile the set no longer declares or that failed this time, would show.
    // Only the tile files exports to texturesDir recorded are removed: never a file of the user's.
    const QString tileManifest = QDir(texturesDir).filePath(QString::fromUtf8(kTileManifestName));
    const std::set<QString> recordedTiles = readTileManifest(tileManifest);
    std::set<QString> writtenTiles;
    // Recorded before the files naming them are written, so that a later export removes them even
    // if this one fails.
    const auto recordWrittenTiles = [&]() {
        if (writtenTiles.empty()) {
            return;
        }
        std::set<QString> names = recordedTiles;
        names.insert(writtenTiles.begin(), writtenTiles.end());
        writeTileManifest(tileManifest, names);
    };
    const auto failAfterTiles = [&](const QString& message) {
        recordWrittenTiles();

        return fail(message);
    };
    // Before the files that name them, so that a failure leaves the earlier files whole, and after
    // the scene's layers are let go: a render may need to write to a scene of its own.
    for (const std::pair<const std::string, LiveTextureExport>& live : liveTextures) {
        if (!live.second.needed) {
            continue;
        }
        if (!QDir().mkpath(texturesDir)) {
            return failAfterTiles(tr("Cannot create the directory %1.").arg(texturesDir));
        }
        LiveTextureStore& store = LiveTextureStore::instance();
        if (live.second.source.isUdim()) {
            store.prepare(LiveTextureSourceList(1, live.second.source), live.second.frame);
            for (const int tile : live.second.source.getTiles(live.second.frame)) {
                const std::string tileUri = live.second.source.getTileUri(live.second.frame, tile);
                const LiveTextureBufferConstPtr tileBuffer = store.find(tileUri);
                const std::string failure = store.getFailure(tileUri);
                if (!tileBuffer || !failure.empty()) {
                    tileWarnings.push_back(tr("The UDIM tile %1 of the live texture %2 could not be rendered, so its file is not written%3")
                                               .arg(tile)
                                               .arg(QString::fromStdString(live.first))
                                               .arg(failure.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(failure)));
                    continue;
                }
                QString tilePath = live.second.path;
                tilePath.replace(QString::fromUtf8(kLiveTextureUdimToken), QString::number(tile));
                std::string tileError;
                if (!writeLiveTextureFile(tileBuffer, tilePath, &tileError)) {
                    return failAfterTiles(tr("Cannot write %1: %2").arg(tilePath).arg(QString::fromStdString(tileError)));
                }
                writtenTiles.insert(QFileInfo(tilePath).fileName());
            }
            continue;
        }
        LiveTextureBufferConstPtr buffer = store.find(live.first);
        if (!buffer) {
            store.prepare(LiveTextureSourceList(1, live.second.source), live.second.frame);
            buffer = store.find(live.first);
        }
        if (!buffer) {
            const std::string failure = store.getFailure(live.first);

            return failAfterTiles(tr("The live texture %1 could not be rendered%2").arg(QString::fromStdString(live.first)).arg(failure.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(failure)));
        }
        std::string writeError;
        if (!writeLiveTextureFile(buffer, live.second.path, &writeError)) {
            return failAfterTiles(tr("Cannot write %1: %2").arg(live.second.path).arg(QString::fromStdString(writeError)));
        }
    }
    for (const std::string& missing : missingTilesWarnings) {
        tileWarnings.push_back(QString::fromStdString(missing));
    }
    recordWrittenTiles();

    // After the scene's layers are let go, as the live textures' export is, and before the files
    // naming them are written.
    QStringList bakeWarnings;
    if (!projectionBake.texture.meshes.empty()) {
        bool userInteraction = false;
        AbortableRenderInfoPtr abortInfo;
        EffectInstancePtr treeRoot;
        ignore_result(getAbortState(&userInteraction, &abortInfo, &treeRoot));
        const std::function<bool()> cancelled = BakeCommon::makeAbortPoll(this, abortInfo);
        const TextureBake& bake = projectionBake.texture;
        const std::size_t bakeCount = bake.varies ? std::min(textureBake.framePaths.size(), (std::size_t)(lastFrame - firstFrame + 1)) : 1;
        std::vector<std::string> warnings;
        for (std::size_t i = 0; i < bakeCount; ++i) {
            if (cancelled()) {
                return eStatusOK;
            }
            const int frame = firstFrame + (int)i;
            const std::string pattern = bake.varies ? textureBake.framePaths[i] : textureBake.path;
            // Named over every baked group, as bakeProjections() named the files the export reads.
            const std::map<PXR_NS::SdfPath, std::string> meshPatterns = MaterialBake::groupPathPatterns(pattern, bake.groups);
            for (const std::pair<const PXR_NS::SdfPath, std::string>& meshPattern : meshPatterns) {
                const QString directory = QFileInfo(QString::fromStdString(meshPattern.second)).absolutePath();
                if (!QDir().mkpath(directory)) {
                    return fail(tr("Cannot create the directory %1.").arg(directory));
                }
            }
            LiveTextureStore::instance().prepare(SceneOps::getLiveTextures(scene), frame, cancelled);
            if (cancelled()) {
                return eStatusOK;
            }
            std::string error;
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, SceneLoadSet::everything(), &error);
            const PXR_NS::UsdStageRefPtr stage = lease.getStage();
            if (!stage) {
                return fail(error.empty() ? tr("USD could not compose the scene to bake the projections from.") : QString::fromStdString(error));
            }
            MaterialBake::TilesArgs args;
            args.stage = stage;
            args.time = PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(scene, frame, fps));
            args.size = bakeResolution;
            args.pathPattern = pattern;
            args.purposes.insert(kMaterialBakePurposeDiffuseColor);
            // Rings beyond the UV islands, so that a renderer filtering the files finds no black at their seams.
            args.padding = 4;
            // The surface reads the alpha as opacity as well, which the premultiplied colour would darken twice.
            args.unpremultiplyDiffuse = true;
            args.cancelled = cancelled;
            for (const PXR_NS::SdfPath& mesh : bake.meshes) {
                if ((i == 0) || bake.varyingMeshes.count(mesh)) {
                    args.meshes.push_back(mesh);
                }
            }
            args.meshPatterns = meshPatterns;
            std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
            std::vector<MaterialBake::BakedFile> files;
            std::vector<std::string> frameWarnings;
            if (!MaterialBake::bakeTiles(*backend, args, &files, &frameWarnings, &error)) {
                if (error.empty() || cancelled()) {
                    return eStatusOK;
                }

                return fail(tr("The projections could not be baked to texture: %1").arg(QString::fromStdString(error)));
            }
            for (const std::string& warning : frameWarnings) {
                if (std::find(warnings.begin(), warnings.end(), warning) == warnings.end()) {
                    warnings.push_back(warning);
                }
            }
        }
        for (const std::string& warning : warnings) {
            bakeWarnings.push_back(QString::fromStdString(warning));
        }
    }

    // Layers already open on the files, such as a USDRead's of them, would go on showing what
    // they held before: they are reloaded in place, through the barrier, so every stage composing
    // them sees the new content.
    const auto reloadOpenLayers = [](const QStringList& paths, std::string* error) {
        std::vector<PXR_NS::SdfLayerRefPtr> open;
        for (const QString& path : paths) {
            const PXR_NS::SdfLayerHandle layer = PXR_NS::SdfLayer::Find(path.toStdString());
            if (layer && !SceneOps::isStalePendingLayer(PXR_NS::SdfLayerRefPtr(layer))) {
                open.push_back(PXR_NS::SdfLayerRefPtr(layer));
            }
        }

        return open.empty() || SceneOps::reloadFileLayers(open, error);
    };
    QStringList replaced;
    // The weakest first, so that a reader of the written file never finds a sublayer missing.
    for (std::vector<Written>::const_reverse_iterator it = written.rbegin(); it != written.rend(); ++it) {
        if (!it->layer->Export(it->path.toStdString())) {
            const std::string errors = takeUsdErrors(mark);
            QString message = tr("Cannot write %1%2").arg(it->path).arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors));
            std::string reloadError;
            if (!reloadOpenLayers(replaced, &reloadError)) {
                message += QLatin1Char('\n') + tr("The scene could not read the files already written again: %1").arg(QString::fromStdString(reloadError));
            }
            mark.Clear();

            return fail(message);
        }
        replaced.push_back(it->path);
    }
    // Only once every file is written, so that a failed write leaves the earlier set whole.
    for (const Written& w : written) {
        keep.insert(QDir::cleanPath(w.path));
    }
    const QStringList removedSidecars = removeStaleSidecars(outputInfo, keep);
    std::set<QString> keptTiles = writtenTiles;
    for (const QString& name : recordedTiles) {
        if ((writtenTiles.count(name) != 0) || !isTileFileName(name)) {
            continue;
        }
        const QString stale = QDir(texturesDir).filePath(name);
        if (QFileInfo::exists(stale) && !QFile::remove(stale)) {
            keptTiles.insert(name);
            tileWarnings.push_back(tr("%1 is left from an earlier export and could not be removed, so it shows as a tile of its set.").arg(stale));
        }
    }
    if ((recordedTiles != keptTiles) && !writeTileManifest(tileManifest, keptTiles)) {
        tileWarnings.push_back(tr("%1 could not be written, so the next export may leave this one's tile files behind.").arg(tileManifest));
    }
    std::string reloadError;
    if (!reloadOpenLayers(replaced, &reloadError)) {
        return fail(tr("%1 was written, but the scene could not read it again: %2").arg(outputPath).arg(QString::fromStdString(reloadError)));
    }
    mark.Clear();

    clearPersistentMessage(false);
    QStringList warnings = tileWarnings;
    warnings.append(bakeWarnings);
    if (!unexportedLiveTextures.empty()) {
        warnings.push_back(tr("%1 names %2 live textures, such as %3, which only this Natron session can read: "
                              "turn on Export Live Textures to write them beside it.")
                               .arg(outputInfo.fileName())
                               .arg((int)unexportedLiveTextures.size())
                               .arg(QString::fromStdString(*unexportedLiveTextures.begin())));
    }
    for (const std::string& material : materialsWithoutDeletedSources) {
        warnings.push_back(tr("The material %1 is written with its own colour in place of a texture whose node was deleted.")
                               .arg(QString::fromStdString(material)));
    }
    if (!staleLiveTextures.empty()) {
        warnings.push_back(tr("%1 names %2 live textures, such as %3, whose source is no longer available: "
                              "they cannot be exported, and show the renderer's fallback.")
                               .arg(outputInfo.fileName())
                               .arg((int)staleLiveTextures.size())
                               .arg(QString::fromStdString(*staleLiveTextures.begin())));
    }
    for (const UnbakedProjection& unbaked : projectionBake.unbaked) {
        const QString material = QString::fromStdString(unbaked.material);
        const QString prim = QString::fromStdString(unbaked.prim);
        switch (unbaked.reason) {
        case UnbakedProjection::eReasonNotBound:
            warnings.push_back(tr("The projection material %1 is written for Storm only, which other renderers do not draw: "
                                  "it is bound to no geometry here, which its projection could be baked onto as UVs.")
                                   .arg(material));
            break;
        case UnbakedProjection::eReasonNotAMesh:
            warnings.push_back(tr("The projection material %1 is written for Storm only, which other renderers do not draw: "
                                  "%2, bound to it, is not a mesh, which its projection could be baked onto as UVs.")
                                   .arg(material)
                                   .arg(prim));
            break;
        case UnbakedProjection::eReasonInstanced:
            warnings.push_back(tr("The projection material %1 is written for Storm only, which other renderers do not draw: "
                                  "%2 lies inside an instance, which an export cannot author baked UVs or surfaces into.")
                                   .arg(material)
                                   .arg(prim));
            break;
        }
    }
    const auto joinPaths = [](const std::set<std::string>& paths) {
        QStringList names;
        for (const std::string& path : paths) {
            names.push_back(QString::fromStdString(path));
        }

        return names.join(QString::fromUtf8(", "));
    };
    if (!projectionBake.behind.empty()) {
        warnings.push_back(tr("Faces of %1 reach behind the projecting camera, where their baked UVs are wrong.")
                               .arg(joinPaths(projectionBake.behind)));
    }
    if (!projectionBake.overscan.empty()) {
        warnings.push_back(tr("The projections %1 crop their image to its format, which baked UVs cannot: the export shows "
                              "the image's data beyond its format there.")
                               .arg(joinPaths(projectionBake.overscan)));
    }
    for (const std::pair<const std::string, QStringList>& ignored : projectionBake.ignoredControls) {
        warnings.push_back(tr("The projection %1 sets %2, which baked UVs cannot honour: the export ignores them.")
                               .arg(QString::fromStdString(ignored.first))
                               .arg(ignored.second.join(QString::fromUtf8(", "))));
    }
    // A layered write replaces its own sidecars, as expected; a flattened one removes files the user
    // may not know the export mode made, so it says which.
    if ((exportMode == eExportModeFlattened) && !removedSidecars.isEmpty()) {
        const int kMaxNamed = 5;
        const QString what = (removedSidecars.size() <= kMaxNamed)
            ? removedSidecars.join(QString::fromUtf8(", "))
            : tr("%1 files named %2_layerN.%3").arg(removedSidecars.size()).arg(outputInfo.completeBaseName()).arg(outputInfo.suffix());
        warnings.push_back(tr("Removed %1 from %2: sidecar files of a layered write to %3, which the "
                              "flattened file does not use.")
                               .arg(what)
                               .arg(outputDir)
                               .arg(outputInfo.fileName()));
    }
    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QString::fromUtf8("\n")).toStdString());
    }
    ++_writeCount;

    return eStatusOK;
} // USDWrite::writeFrameRange

NATRON_NAMESPACE_EXIT
