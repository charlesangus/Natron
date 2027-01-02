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

#include "USDWriteFiles.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "Engine/AbortPollHook.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Nodes/Scene/VdbMapStore.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/usd/sdf/copyUtils.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/variableExpression.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/primRange.h>

#include <OpenImageIO/imageio.h>

NATRON_NAMESPACE_ENTER

using namespace UsdExportLayout;

namespace {
// Whether an authored asset path names a file: not empty, not a layer that lives only in the
// session, and not a URI whose scheme an asset resolver handles.
bool
isFilesystemPath(const std::string& path)
{
    if (path.empty() || SceneOps::isSessionLayerIdentifier(path)) {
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

// The absolute path of the file an authored asset path names, or an empty string when it names none
// or is a variable expression.
QString
referencedFilePath(const std::string& assetPath)
{
    std::string path;
    PXR_NS::SdfLayer::FileFormatArguments arguments;

    if (PXR_NS::SdfVariableExpression::IsExpression(assetPath) || !PXR_NS::SdfLayer::SplitIdentifier(assetPath, &path, &arguments) || !isFilesystemPath(path)) {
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
    const QRegularExpression sidecar = sidecarNamePattern(outputInfo);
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
 * that do not name a file are kept as they are, and so are variable expressions and a layer
 * identifier's file format arguments.
 **/
std::string
rewriteAssetPath(const std::string& assetPath,
                 const QString& outputDir,
                 USDWrite::PathModeEnum pathMode)
{
    std::string path;
    PXR_NS::SdfLayer::FileFormatArguments arguments;

    if (PXR_NS::SdfVariableExpression::IsExpression(assetPath) || !PXR_NS::SdfLayer::SplitIdentifier(assetPath, &path, &arguments) || !isFilesystemPath(path)) {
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

using AssetPathFunc = std::function<std::string(const std::string&)>;

// Replaces each asset path value holds, in arrays, dictionaries, time samples and arcs too, with
// what fn returns for it. Returns whether any changed.
bool
mapAssetPaths(const AssetPathFunc& fn,
              PXR_NS::VtValue* value)
{
    bool changed = false;
    const auto map = [&fn, &changed](const std::string& path) {
        const std::string mapped = fn(path);
        changed = changed || (mapped != path);

        return mapped;
    };
    const auto mapArcs = [&map, &changed, value](auto listOp) {
        listOp.ModifyOperations([&map](const auto& arc) -> std::optional<std::decay_t<decltype(arc)>> {
            std::decay_t<decltype(arc)> mapped = arc;
            mapped.SetAssetPath(map(arc.GetAssetPath()));

            return mapped;
        });
        if (changed) {
            *value = listOp;
        }
    };

    if (value->IsHolding<PXR_NS::SdfAssetPath>()) {
        const std::string mapped = map(value->UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath());
        if (changed) {
            *value = PXR_NS::SdfAssetPath(mapped);
        }
    } else if (value->IsHolding<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>()) {
        const PXR_NS::VtArray<PXR_NS::SdfAssetPath> paths = value->UncheckedGet<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>();
        PXR_NS::VtArray<PXR_NS::SdfAssetPath> mapped;
        for (const PXR_NS::SdfAssetPath& path : paths) {
            mapped.push_back(PXR_NS::SdfAssetPath(map(path.GetAssetPath())));
        }
        if (changed) {
            *value = mapped;
        }
    } else if (value->IsHolding<PXR_NS::VtDictionary>()) {
        PXR_NS::VtDictionary dictionary = value->UncheckedGet<PXR_NS::VtDictionary>();
        for (PXR_NS::VtDictionary::iterator it = dictionary.begin(); it != dictionary.end(); ++it) {
            changed = mapAssetPaths(fn, &it->second) || changed;
        }
        if (changed) {
            *value = dictionary;
        }
    } else if (value->IsHolding<PXR_NS::SdfTimeSampleMap>()) {
        PXR_NS::SdfTimeSampleMap samples = value->UncheckedGet<PXR_NS::SdfTimeSampleMap>();
        for (auto& sample : samples) {
            changed = mapAssetPaths(fn, &sample.second) || changed;
        }
        if (changed) {
            *value = samples;
        }
    } else if (value->IsHolding<PXR_NS::SdfReferenceListOp>()) {
        mapArcs(value->UncheckedGet<PXR_NS::SdfReferenceListOp>());
    } else if (value->IsHolding<PXR_NS::SdfPayloadListOp>()) {
        mapArcs(value->UncheckedGet<PXR_NS::SdfPayloadListOp>());
    }

    return changed;
}

// mapAssetPaths() on every field of every spec of layer.
void
mapLayerAssetPaths(const PXR_NS::SdfLayerRefPtr& layer,
                   const AssetPathFunc& fn)
{
    std::vector<PXR_NS::SdfPath> paths;

    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&paths](const PXR_NS::SdfPath& path) {
        paths.push_back(path);
    });
    for (const PXR_NS::SdfPath& path : paths) {
        for (const PXR_NS::TfToken& field : layer->ListFields(path)) {
            PXR_NS::VtValue value = layer->GetField(path, field);
            if (mapAssetPaths(fn, &value)) {
                layer->SetField(path, field, value);
            }
        }
    }
}

/**
 * @brief UsdUtilsModifyAssetPaths() leaving the variable expressions of layer as authored: it
 * evaluates one before calling fn and writes back what fn makes of the value, which would fix the
 * path to the variables' current values.
 **/
void
modifyAssetPathsKeepingExpressions(const PXR_NS::SdfLayerRefPtr& layer,
                                   const AssetPathFunc& fn)
{
    // The expressions stand aside under placeholder URIs meanwhile.
    std::map<std::string, std::string> placeholders;
    std::map<std::string, std::string> expressions;

    mapLayerAssetPaths(layer, [&](const std::string& path) {
        if (!PXR_NS::SdfVariableExpression::IsExpression(path)) {
            return path;
        }
        const std::pair<std::map<std::string, std::string>::iterator, bool> placeholder = placeholders.insert(std::make_pair(path, "natron-expression:" + std::to_string(placeholders.size())));
        if (placeholder.second) {
            expressions[placeholder.first->second] = path;
        }

        return placeholder.first->second;
    });
    PXR_NS::UsdUtilsModifyAssetPaths(layer, [&](const std::string& path) {
        return (expressions.count(path) != 0) ? path : fn(path);
    });
    if (!expressions.empty()) {
        mapLayerAssetPaths(layer, [&expressions](const std::string& path) {
            const std::map<std::string, std::string>::const_iterator expression = expressions.find(path);

            return (expression != expressions.end()) ? expression->second : path;
        });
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
    // Whether a lens reads it as a map of positions.
    bool lensMapInput = false;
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
 * tiles are those the set declares at that frame. A lens map, whose maps are shared by every
 * projection through the same lens, goes to lensMap_<hash>.exr. When two would go to one file, as
 * fileNameOf() may give two nodes the same name, the later gets a hash of its node and layer
 * before the tile and the frame.
 **/
std::map<std::string, LiveTextureExport>
planLiveTextureExports(const LiveTextureSourceList& sources,
                       const QString& directory)
{
    std::map<std::string, LiveTextureExport> exports;
    std::set<QString> taken;
    const auto add = [&exports, &taken](const std::string& uri, const LiveTextureExport& e, const QString& stem, const QString& suffix) {
        if (exports.find(uri) != exports.end()) {
            return;
        }
        LiveTextureExport planned = e;
        planned.path = stem + suffix;
        // The node and layer first, so that the name stays from one export to the next; the URI
        // changes with the image.
        ContentHasher names;
        names.appendString(e.source.nodeName);
        names.appendString(e.source.layer);
        ContentHasher whole;
        whole.appendString(uri);
        for (U64 hash : { names.finalize(), whole.finalize() }) {
            if (taken.find(planned.path) == taken.end()) {
                break;
            }
            planned.path = stem + QString::fromUtf8("_%1").arg((qulonglong)hash, 16, 16, QLatin1Char('0')) + suffix;
        }
        taken.insert(planned.path);
        exports.insert(std::make_pair(uri, planned));
    };

    for (const LiveTextureSource& source : sources) {
        if (source.kind == LiveTextureSource::eKindLensMap) {
            for (const LiveTextureLensMap& map : source.lensMaps) {
                LiveTextureExport e;
                e.source = source;
                e.frame = map.frame;
                add(SceneLensMapBake::getUri(*map.request), e,
                    QDir(directory).filePath(QString::fromUtf8(kSceneLensMapUriNode "_%1").arg((qulonglong)SceneLensMapBake::getHash(*map.request), 16, 16, QLatin1Char('0'))),
                    QString::fromUtf8(".exr"));
            }
            continue;
        }
        const QString stem = QDir(directory).filePath(fileNameOf(source.nodeName) + QLatin1Char('_') + fileNameOf(source.layer));
        const double first = std::ceil(source.firstFrame);
        const double last = source.varying ? std::max(first, std::floor(source.lastFrame)) : first;
        for (double frame = first; frame <= last; frame += 1.) {
            LiveTextureExport e;
            e.source = source;
            e.frame = frame;
            const QString marker = source.isUdim() ? QString::fromUtf8(kTileFileMarker kLiveTextureUdimToken) : QString();
            add(source.getUri(frame), e, stem,
                marker + (source.varying ? QString::fromUtf8(".%1.exr").arg((int)source.getSourceFrame(frame), 4, 10, QLatin1Char('0')) : QString::fromUtf8(".exr")));
        }
    }

    return exports;
}

// A VDB map the written file refers to, and the file beside it its grid is copied to.
struct VdbMapExport {
    GeoVDBGridConstPtr grid;
    std::string name;
    QString path;
};

/**
 * @brief The file in directory the grid of uri is exported to, <node>_<grid>.vdb, with the URI's
 * version appended when another URI of the same node and grid already took that name.
 **/
QString
vdbMapExportPath(const std::string& uri,
                 const std::string& gridName,
                 const QString& directory,
                 const std::map<std::string, VdbMapExport>& planned)
{
    std::string node;
    std::string grid;
    U64 version = 0;
    if (!VdbMapStore::parseUri(uri, &node, &grid, &version)) {
        node.clear();
    }
    const QString stem = QDir(directory).filePath(fileNameOf(node) + QLatin1Char('_') + fileNameOf(gridName));
    const QString plain = stem + QString::fromUtf8(".vdb");
    for (const std::pair<const std::string, VdbMapExport>& other : planned) {
        if (other.second.path == plain) {
            return stem + QLatin1Char('_') + QString::fromUtf8("%1").arg((qulonglong)version, 16, 16, QLatin1Char('0')) + QString::fromUtf8(".vdb");
        }
    }

    return plain;
}

/**
 * @brief Where the volume file at path is copied beside the written file without the grid of ones
 * MoonRay alone reads (kGeoVDBOnesGridName), which only the files of served volumes hold:
 * <directory>/<file name>. Empty for any other file, which is referenced as it is. Each file is
 * looked at once, its answer kept in planned. Only an export of live textures copies; otherwise
 * the file is referenced in the node cache, where no field binds the grid of ones.
 **/
QString
strippedVolumePath(const QString& path,
                   const QString& directory,
                   std::map<QString, QString>* planned)
{
    const std::map<QString, QString>::const_iterator known = planned->find(path);
    if (known != planned->end()) {
        return known->second;
    }
    QString exported;
    std::vector<std::string> names;
    std::string error;
    if (path.endsWith(QString::fromUtf8(".vdb"), Qt::CaseInsensitive) && geoVDBFileGridNames(path.toStdString(), &names, &error)
        && (std::find(names.begin(), names.end(), std::string(kGeoVDBOnesGridName)) != names.end())) {
        exported = QDir(directory).filePath(QFileInfo(path).fileName());
    }
    (*planned)[path] = exported;

    return exported;
}

/*
 * Writes the grids of the volume file at source to path, all but the grid of ones, stored with the
 * source's compression and each grid's half-float flag as read. Reading and writing stop once
 * aborted says so, which is the thread's export abort when the export runs under one.
 */
bool
writeStrippedVolume(const QString& source,
                    const QString& path,
                    std::string* error)
{
    const GeoVDBAbortFunc aborted = LiveTextureStore::currentExportAbort();
    GeoVDBWriteOptions options;
    if (!geoVDBFileCompression(source.toStdString(), &options.compression, error)) {
        return false;
    }
    std::vector<GeoVDBGridBaseConstPtr> grids;
    if (!geoReadVDBFile(source.toStdString(), "*", &grids, error, aborted)) {
        return false;
    }
    std::vector<GeoVDBNamedGrid> named;
    for (const GeoVDBGridBaseConstPtr& grid : grids) {
        const std::string name = geoVDBGridName(*grid);
        if (name != kGeoVDBOnesGridName) {
            named.push_back(GeoVDBNamedGrid { grid.get(), name });
        }
    }

    return geoWriteVDBFile(named, path.toStdString(), options, error, aborted);
}

/**
 * @brief Writes buffer to path as RGBA OpenEXR, top row first: half float for an image, full float
 * for data, such as a lens map's plate positions, that half float would round past its use. window
 * places the buffer in its format, for a reader that needs to know the format; when null the file
 * holds the buffer alone.
 **/
bool
writeLiveTextureFile(const LiveTextureBufferConstPtr& buffer,
                     const QString& path,
                     bool fullFloat,
                     const LiveTextureWindow& window,
                     std::string* error)
{
    const std::string file = path.toStdString();
    std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(file);

    if (!out) {
        *error = OIIO::geterror();

        return false;
    }
    OIIO::ImageSpec spec(buffer->getWidth(), buffer->getHeight(), 4, fullFloat ? OIIO::TypeDesc::FLOAT : OIIO::TypeDesc::HALF);
    spec.attribute("compression", "zip");
    if (!window.isNull()) {
        if ((window.window.width() != buffer->getWidth()) || (window.window.height() != buffer->getHeight())) {
            *error = USDWrite::tr("the image is not the size of its data window.").toStdString();

            return false;
        }
        spec.full_x = window.format.x1;
        spec.full_y = 0;
        spec.full_width = window.format.width();
        spec.full_height = window.format.height();
        spec.x = window.window.x1;
        spec.y = window.format.y2 - window.window.y2;
        spec.attribute("PixelAspectRatio", (float)window.pixelAspectRatio);
    }
    if (!out->open(file, spec)) {
        *error = out->geterror();

        return false;
    }
    bool ok = true;
    for (int y = 0; ok && (y < buffer->getHeight()); ++y) {
        ok = out->write_scanline(spec.y + y, 0, OIIO::TypeDesc::FLOAT, buffer->getRow(buffer->getHeight() - 1 - y));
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

// The textures of a write, kept apart from the files they replace until commit().
class StagedTextures {
public:
    StagedTextures()
        : _staging()
        , _directory()
        , _files()
        , _created(false)
    {
    }

    ~StagedTextures()
    {
        _staging.reset();
        if (_created) {
            // Leaves a directory that holds anything as it is.
            QDir().rmdir(_directory);
        }
    }

    StagedTextures(const StagedTextures&) = delete;
    StagedTextures& operator=(const StagedTextures&) = delete;

    // Creates directory, and the place the files wait in under it, so on the same file system.
    bool open(const QString& directory)
    {
        if (_staging) {
            return true;
        }
        _directory = directory;
        _created = !QDir(directory).exists();
        if (!QDir().mkpath(directory)) {
            return false;
        }
        _staging = std::make_unique<QTemporaryDir>(directory + QString::fromUtf8("/.staged-XXXXXX"));

        return _staging->isValid();
    }

    // Where to write the file that ends up at path, in the directory open() was given.
    QString add(const QString& path)
    {
        const QString file = _staging->filePath(QFileInfo(path).fileName());

        _files.push_back(std::make_pair(file, path));

        return file;
    }

    // Replaces nothing when a file cannot take its place for being a directory.
    bool commit(std::string* error)
    {
        for (const std::pair<QString, QString>& file : _files) {
            if (QFileInfo(file.second).isDir()) {
                *error = USDWrite::tr("Cannot write %1: it is a directory.").arg(file.second).toStdString();

                return false;
            }
        }
        for (const std::pair<QString, QString>& file : _files) {
            std::error_code code;
            std::filesystem::rename(file.first.toStdString(), file.second.toStdString(), code);
            if (code) {
                *error = USDWrite::tr("Cannot write %1: %2").arg(file.second).arg(QString::fromStdString(code.message())).toStdString();

                return false;
            }
        }

        return true;
    }

private:
    std::unique_ptr<QTemporaryDir> _staging;
    QString _directory;
    std::vector<std::pair<QString, QString>> _files;
    bool _created;
};

// Which of uris the lenses of layer name as maps, at any time.
std::set<std::string>
findLensMapInputs(const PXR_NS::SdfLayerHandle& layer,
                  const std::set<std::string>& uris)
{
    std::set<std::string> found;

    if (uris.empty()) {
        return found;
    }
    const PXR_NS::TfToken undistortMap(kSceneLensAttrUndistortMap);
    const PXR_NS::TfToken redistortMap(kSceneLensAttrRedistortMap);
    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        if (!path.IsPrimPropertyPath() || ((path.GetNameToken() != undistortMap) && (path.GetNameToken() != redistortMap))) {
            return;
        }
        std::string uri;
        PXR_NS::VtValue value;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->Default, &value) && namesOneOf(value, uris, &uri)) {
            found.insert(uri);
        }
        for (double time : layer->ListTimeSamplesForPath(path)) {
            if (layer->QueryTimeSample(path, time, &value) && namesOneOf(value, uris, &uri)) {
                found.insert(uri);
            }
        }
    });

    return found;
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
    const auto copyInput = [&out](const PXR_NS::UsdShadeShader& owner, const PXR_NS::TfToken& name) {
        const PXR_NS::UsdShadeInput input = (owner && !isProjectionNetworkNode(owner.GetPrim())) ? owner.GetInput(name) : PXR_NS::UsdShadeInput();
        if (!input) {
            return true;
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

        return true;
    };
    for (const SceneProjectionCameras::ShaderValue& projected : SceneProjectionCameras::projectorValues(PXR_NS::GfMatrix4d(0.), PXR_NS::GfVec4f(0.f))) {
        if (!copyInput(PXR_NS::UsdShadeShader(scene->GetPrimAtPath(material.AppendChild(projected.shader))), projected.input)) {
            return false;
        }
    }
    // The lens maps the stage resolved through the deferred camera, whose natron:// URIs the
    // export then writes out as live textures.
    for (const SceneProjectionCameras::ShaderValue& lens : SceneProjectionCameras::lensMapValues(PXR_NS::GfVec4f(0.f), false)) {
        if (!copyInput(PXR_NS::UsdShadeShader(scene->GetPrimAtPath(material.AppendChild(lens.shader))), lens.input)) {
            return false;
        }
    }
    if (!copyInput(PXR_NS::UsdShadeShader(scene->GetPrimAtPath(material.AppendChild(PXR_NS::TfToken(kUSDProject3DLensMapTextureName)))), PXR_NS::TfToken("file"))) {
        return false;
    }

    return true;
}

// Whether the export writes something of the composed prim at a path.
typedef std::function<bool(const PXR_NS::SdfPath&)> WrittenPrimFunc;

// Whether layers hold a spec of the prim at path, or an arc on an ancestor of it, which brings
// it in.
bool
writtenLayersReach(const std::vector<PXR_NS::SdfLayerRefPtr>& layers,
                   const PXR_NS::SdfPath& path)
{
    for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
        if (layer->GetPrimAtPath(path)) {
            return true;
        }
        for (PXR_NS::SdfPath ancestor = path.GetParentPath(); ancestor.IsPrimPath(); ancestor = ancestor.GetParentPath()) {
            if (layer->HasField(ancestor, PXR_NS::SdfFieldKeys->References) || layer->HasField(ancestor, PXR_NS::SdfFieldKeys->Payload)) {
                return true;
            }
        }
    }

    return false;
}

// What only a live projection reads, recorded per material and gprim: the Storm surface's
// placement and the Cycles and MoonRay networks.
struct ProjectionSpecs {
    WrittenSpecs properties;
    WrittenSpecs prims;
};

// Texture coordinates of a point the lens does not put on the plate, whose texture reads black there.
const double kOutsidePlate = -16.;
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
    // Why, when it was a lens map that could not be loaded.
    std::string failure;
    // The bake stopped short, and nothing of it is to be written.
    bool aborted = false;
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
 * camera's values written out for it: overs cannot reach below an instance. When writes is set,
 * a projection whose material and bound gprims it writes none of is left alone.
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
                const WrittenPrimFunc& writes,
                const LiveTextureSourceList& liveTextureSources,
                const std::function<bool()>& aborted,
                ProjectionBake* result)
{
    if (!scene || !output || times.empty()) {
        return;
    }
    // A baked UV has no texture to read: the lens model or the map the textures are baked from is
    // evaluated.
    std::map<std::string, const SceneLensMapBake::Request*> lensRequests;
    for (const LiveTextureSource& source : liveTextureSources) {
        if (source.kind == LiveTextureSource::eKindLensMap) {
            for (const LiveTextureLensMap& map : source.lensMaps) {
                lensRequests[SceneLensMapBake::getUri(*map.request)] = map.request.get();
            }
        }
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
        if (writes && !writes(materialPath) && std::none_of(gprims.begin(), gprims.end(), [&writes](const PXR_NS::UsdPrim& prim) {
                return writes(prim.GetPath());
            })) {
            continue;
        }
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
        const PXR_NS::UsdShadeInput hasLensInput = shader.GetInput(PXR_NS::TfToken(kUSDProject3DInputHasLensMap));
        const PXR_NS::UsdShadeShader lensTexture(scene->GetPrimAtPath(materialPath.AppendChild(PXR_NS::TfToken(kUSDProject3DLensMapTextureName))));
        const PXR_NS::UsdShadeInput lensFile = lensTexture ? lensTexture.GetInput(PXR_NS::TfToken("file")) : PXR_NS::UsdShadeInput();
        const bool cameraVaries = mightVary(matrixInput) || mightVary(windowInput) || mightVary(hasLensInput) || mightVary(lensFile);
        struct BakedGprim {
            PXR_NS::UsdPrim prim;
            PXR_NS::UsdGeomPrimvar framePrimvar;
            PXR_NS::UsdGeomPrimvar referencePrimvar;
            PXR_NS::UsdGeomPrimvar primvar;
            bool varies = false;
        };
        std::vector<BakedGprim> bakedGprims;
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
            bakedGprims.push_back(BakedGprim { prim, framePrimvar, referencePrimvar, primvar, varies });
        }
        // Every prim at one time before the next time, so that only one time's lens map is held and
        // none is loaded twice.
        SceneLensMaps::MapConstPtr loadedMap;
        const SceneLensMapBake::Request* loadedLens = nullptr;
        for (std::size_t i = 0; i < times.size(); ++i) {
            for (const BakedGprim& work : bakedGprims) {
                if (!work.varies && (i > 0)) {
                    continue;
                }
                if (aborted && aborted()) {
                    result->aborted = true;

                    return;
                }
                const PXR_NS::UsdPrim& prim = work.prim;
                const PXR_NS::UsdGeomMesh mesh(prim);
                const PXR_NS::UsdGeomPrimvar& framePrimvar = work.framePrimvar;
                const PXR_NS::UsdGeomPrimvar& referencePrimvar = work.referencePrimvar;
                const PXR_NS::UsdGeomPrimvar& primvar = work.primvar;
                const bool hasFrame = hasValue(framePrimvar);
                const bool hasReference = hasValue(referencePrimvar);
                const bool hasFaces = prim.IsA<PXR_NS::UsdGeomMesh>();
                const bool varies = work.varies;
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
                const SceneLensMapBake::Request* lens = nullptr;
                int hasLens = 0;
                if (hasLensInput && hasLensInput.Get(&hasLens, time) && hasLens) {
                    PXR_NS::SdfAssetPath file;
                    const std::map<std::string, const SceneLensMapBake::Request*>::const_iterator found = (lensFile && lensFile.Get(&file, time)) ? lensRequests.find(file.GetAssetPath()) : lensRequests.end();
                    if (found == lensRequests.end()) {
                        result->failed = materialPath.GetString();

                        return;
                    }
                    lens = found->second;
                }
                SceneLensMaps::MapConstPtr lensMap;
                if (lens && lens->fromMaps) {
                    if (!loadedMap || (loadedLens != lens)) {
                        loadedMap.reset();
                        loadedLens = lens;
                        const SceneLensMaps::Status status = SceneLensMaps::load(lens->maps, SceneLensMaps::eDirectionUndistort, aborted, &loadedMap, &result->failure);
                        if (status == SceneLensMaps::eStatusAborted) {
                            result->aborted = true;

                            return;
                        }
                        if (status != SceneLensMaps::eStatusLoaded) {
                            result->failed = materialPath.GetString();

                            return;
                        }
                    }
                    lensMap = loadedMap;
                }
                // Through a lens the coverage test below crops to the format as the render does.
                if (crop && !lens && ((window[0] < 1.f) || (window[1] < 1.f))) {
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
                    double frameX = c[0] / w;
                    double frameY = c[1] / w;
                    if (lens) {
                        // Where the lens puts the frame's point on the plate, as the shaders read it from
                        // the map, and far outside the plate where the map has no valid texel or the
                        // point falls past what the map covers.
                        const RectI& format = lens->window.format;
                        const double formatWidth = (double)format.width();
                        const double formatHeight = (double)format.height();
                        LensModels::Sample sample;
                        double u = kOutsidePlate;
                        double v = kOutsidePlate;
                        if (lensMap) {
                            double lensU = (frameX - lens->regionX) / lens->regionWidth;
                            double lensV = (frameY - lens->regionY) / lens->regionHeight;
                            if (SceneLensMapBake::sampleMap(*lensMap, &lensU, &lensV)) {
                                const double plateU = lens->regionX + lensU * lens->regionWidth;
                                const double plateV = lens->regionY + lensV * lens->regionHeight;
                                if (lens->coverage.contains(plateU, plateV)) {
                                    u = plateU;
                                    v = plateV;
                                }
                            }
                        } else if (lens->model.map(LensModels::eDirectionDistort, format.x1 + frameX * formatWidth, format.y1 + frameY * formatHeight, &sample) && std::isfinite(sample.x) && std::isfinite(sample.y)) {
                            const double distortedX = (sample.x - format.x1) / formatWidth;
                            const double distortedY = (sample.y - format.y1) / formatHeight;
                            if (lens->coverage.contains(distortedX, distortedY)) {
                                u = distortedX;
                                v = distortedY;
                            }
                        }
                        frameX = u;
                        frameY = v;
                    }
                    // The camera's frame is the plate's format; the texture spans its data window.
                    uvs[p] = PXR_NS::GfVec2f((float)(frameX * window[0] + window[2]), (float)(frameY * window[1] + window[3]));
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
        // The baked surface reads no lens map: its texture and inputs are no part of the export.
        if (lensTexture) {
            locator.addPrim(lensTexture.GetPrim(), &result->baked.prims);
        }
        for (const char* name : { kUSDProject3DInputHasLensMap, kUSDProject3DInputLensMap, kUSDProject3DInputLensMapTransform }) {
            locator.addAttribute(shader.GetInput(PXR_NS::TfToken(name)).GetAttr(), &result->baked.properties);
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

/**
 * @brief Authors on layer the fields of settings a payload's own metadata (SceneMetadata) lacks:
 * the comment, the time range, the frames per second and, by name, the custom data and the
 * expression variables.
 **/
void
authorDescriptiveMetadata(const PXR_NS::SdfLayerRefPtr& layer,
                          const SceneLayerRegionSettings& settings)
{
    if (settings.comment) {
        layer->SetDocumentation(*settings.comment);
    }
    if (settings.startTime) {
        layer->SetStartTimeCode(*settings.startTime);
    }
    if (settings.endTime) {
        layer->SetEndTimeCode(*settings.endTime);
    }
    if (settings.framesPerSecond) {
        layer->SetFramesPerSecond(*settings.framesPerSecond);
    }
    if (!settings.customData.empty()) {
        PXR_NS::VtDictionary customData = layer->GetCustomLayerData();
        for (const SceneLayerCustomDatum& datum : settings.customData) {
            customData[datum.name] = datum.value;
        }
        layer->SetCustomLayerData(customData);
    }
    if (!settings.expressionVariables.empty()) {
        PXR_NS::VtDictionary variables = layer->GetExpressionVariables();
        for (const SceneLayerCustomDatum& datum : settings.expressionVariables) {
            variables[datum.name] = datum.value;
        }
        layer->SetExpressionVariables(variables);
    }
}

/**
 * @brief Authors on layer the metadata a layer region sets, over what it had. A colour
 * configuration naming a file is written as the file's other asset paths are, from dir.
 **/
void
authorRegionMetadata(const PXR_NS::SdfLayerRefPtr& layer,
                     const SceneLayerRegionSettings& settings,
                     const QString& dir,
                     USDWrite::PathModeEnum pathMode)
{
    const PXR_NS::SdfPath& rootPath = PXR_NS::SdfPath::AbsoluteRootPath();

    authorDescriptiveMetadata(layer, settings);
    if (settings.defaultPrim) {
        // A root prim's path names it as well as its name does.
        const std::string& name = *settings.defaultPrim;
        layer->SetDefaultPrim(PXR_NS::TfToken((!name.empty() && (name[0] == '/') && (name.find('/', 1) == std::string::npos)) ? name.substr(1) : name));
    }
    if (settings.timeCodesPerSecond) {
        layer->SetTimeCodesPerSecond(*settings.timeCodesPerSecond);
    }
    if (settings.upAxis) {
        layer->SetField(rootPath, PXR_NS::UsdGeomTokens->upAxis, (*settings.upAxis == SceneMetadata::eUpAxisZ) ? PXR_NS::UsdGeomTokens->z : PXR_NS::UsdGeomTokens->y);
    }
    if (settings.metersPerUnit) {
        layer->SetField(rootPath, PXR_NS::UsdGeomTokens->metersPerUnit, *settings.metersPerUnit);
    }
    if (settings.colorConfiguration) {
        const std::string& path = *settings.colorConfiguration;
        layer->SetColorConfiguration(PXR_NS::SdfAssetPath(QDir::isAbsolutePath(QString::fromStdString(path)) ? rewriteAssetPath(path, dir, pathMode) : path));
    }
    if (settings.colorManagementSystem) {
        layer->SetColorManagementSystem(PXR_NS::TfToken(*settings.colorManagementSystem));
    }
    if (settings.renderSettingsPrimPath) {
        layer->SetField(rootPath, PXR_NS::UsdRenderTokens->renderSettingsPrimPath, *settings.renderSettingsPrimPath);
    }
} // authorRegionMetadata

/**
 * @brief Re-roots under prefix the paths layer's specs author into its own namespace, before its
 * root prims are copied there: relationship targets, attribute connections, inherits,
 * specializes, and the prim paths of internal references and payloads.
 **/
void
rerootLayerPaths(const PXR_NS::SdfLayerRefPtr& layer,
                 const PXR_NS::SdfPath& prefix)
{
    std::vector<PXR_NS::SdfPath> specs;
    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&specs](const PXR_NS::SdfPath& path) {
        specs.push_back(path);
    });
    const auto reroot = [&prefix](const PXR_NS::SdfPath& path) {
        return std::optional<PXR_NS::SdfPath>(rerootedPath(path, prefix));
    };
    for (const PXR_NS::SdfPath& path : specs) {
        for (const PXR_NS::TfToken& field : { PXR_NS::SdfFieldKeys->TargetPaths, PXR_NS::SdfFieldKeys->ConnectionPaths, PXR_NS::SdfFieldKeys->InheritPaths, PXR_NS::SdfFieldKeys->Specializes }) {
            PXR_NS::SdfPathListOp paths;
            if (layer->HasField(path, field, &paths)) {
                paths.ModifyOperations(reroot);
                layer->SetField(path, field, paths);
            }
        }
        PXR_NS::SdfReferenceListOp references;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->References, &references)) {
            references.ModifyOperations([&prefix](const PXR_NS::SdfReference& reference) {
                PXR_NS::SdfReference result = reference;
                if (reference.GetAssetPath().empty()) {
                    result.SetPrimPath(rerootedPath(reference.GetPrimPath(), prefix));
                }

                return std::optional<PXR_NS::SdfReference>(result);
            });
            layer->SetField(path, PXR_NS::SdfFieldKeys->References, references);
        }
        PXR_NS::SdfPayloadListOp payloads;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
            payloads.ModifyOperations([&prefix](const PXR_NS::SdfPayload& payload) {
                PXR_NS::SdfPayload result = payload;
                if (payload.GetAssetPath().empty()) {
                    result.SetPrimPath(rerootedPath(payload.GetPrimPath(), prefix));
                }

                return std::optional<PXR_NS::SdfPayload>(result);
            });
            layer->SetField(path, PXR_NS::SdfFieldKeys->Payload, payloads);
        }
    }
} // rerootLayerPaths

// Where Flatten Layers copies the stack of an anonymous layer the scene references: under prefix,
// in the written layer, whose times are its own.
struct InlinedStack {
    PXR_NS::SdfPath prefix;
    PXR_NS::TfToken defaultPrim;
    double tcps = 24.;
};

/**
 * @brief Points the references and payloads layer, of time codes per second layerTcps, authors to
 * the anonymous layers inlined names at their copies in the same layer. Composition scales an arc
 * to another layer by the ratio of the two layers' time codes per second, and an internal one by
 * nothing, so the offset takes that ratio. An arc naming no prim, to a stack with no default prim,
 * composes nothing and is dropped.
 **/
void
inlineAnonymousArcs(const PXR_NS::SdfLayerRefPtr& layer,
                    double layerTcps,
                    const std::map<std::string, InlinedStack>& inlined)
{
    const auto target = [&inlined, layerTcps](const std::string& assetPath,
                                              const PXR_NS::SdfPath& primPath,
                                              const PXR_NS::SdfLayerOffset& offset,
                                              PXR_NS::SdfPath* path,
                                              PXR_NS::SdfLayerOffset* inlinedOffset) {
        const std::map<std::string, InlinedStack>::const_iterator found = inlined.find(assetPath);
        if (found == inlined.end()) {
            return false;
        }
        const InlinedStack& stack = found->second;
        const PXR_NS::SdfPath named = !primPath.IsEmpty() ? primPath : (stack.defaultPrim.IsEmpty() ? PXR_NS::SdfPath() : PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(stack.defaultPrim));
        *path = named.IsEmpty() ? named : rerootedPath(named, stack.prefix);
        *inlinedOffset = offset * PXR_NS::SdfLayerOffset(0., layerTcps / stack.tcps);

        return true;
    };
    for (const PXR_NS::SdfPath& path : primSpecPaths(layer)) {
        PXR_NS::SdfReferenceListOp references;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->References, &references)) {
            references.ModifyOperations([&target](const PXR_NS::SdfReference& reference) -> std::optional<PXR_NS::SdfReference> {
                PXR_NS::SdfPath primPath;
                PXR_NS::SdfLayerOffset offset;
                if (!target(reference.GetAssetPath(), reference.GetPrimPath(), reference.GetLayerOffset(), &primPath, &offset)) {
                    return reference;
                }
                if (primPath.IsEmpty()) {
                    return std::nullopt;
                }

                return PXR_NS::SdfReference(std::string(), primPath, offset, reference.GetCustomData());
            });
            layer->SetField(path, PXR_NS::SdfFieldKeys->References, references);
        }
        PXR_NS::SdfPayloadListOp payloads;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
            payloads.ModifyOperations([&target](const PXR_NS::SdfPayload& payload) -> std::optional<PXR_NS::SdfPayload> {
                PXR_NS::SdfPath primPath;
                PXR_NS::SdfLayerOffset offset;
                if (!target(payload.GetAssetPath(), payload.GetPrimPath(), payload.GetLayerOffset(), &primPath, &offset)) {
                    return payload;
                }
                if (primPath.IsEmpty()) {
                    return std::nullopt;
                }

                return PXR_NS::SdfPayload(std::string(), primPath, offset);
            });
            layer->SetField(path, PXR_NS::SdfFieldKeys->Payload, payloads);
        }
    }
} // inlineAnonymousArcs

/**
 * @brief Copies the root prims of source under prefix in layer, which prefix's ancestors are
 * created in as classes: a class composes no prim of its own on the stage, so only the arcs to
 * the copies show them. False when USD cannot copy one.
 **/
bool
copyUnderClass(const PXR_NS::SdfLayerRefPtr& source,
               const PXR_NS::SdfLayerRefPtr& layer,
               const PXR_NS::SdfPath& prefix)
{
    PXR_NS::SdfPrimSpecHandle parent = layer->GetPseudoRoot();
    for (const PXR_NS::SdfPath& path : prefix.GetPrefixes()) {
        PXR_NS::SdfPrimSpecHandle prim = layer->GetPrimAtPath(path);
        if (!prim) {
            prim = PXR_NS::SdfPrimSpec::New(parent, path.GetNameToken(), PXR_NS::SdfSpecifierClass);
        }
        if (!prim) {
            return false;
        }
        parent = prim;
    }
    for (const PXR_NS::SdfPrimSpecHandle& root : source->GetRootPrims()) {
        if (!PXR_NS::SdfCopySpec(source, root->GetPath(), layer, prefix.AppendChild(root->GetNameToken()))) {
            return false;
        }
    }

    return true;
}

/**
 * @brief The live textures a write to outputInfo may export, and what rewriting the asset paths
 * of the written layers finds of them.
 **/
struct LiveTextureWrite {
    QString directory;
    bool exportTextures = true;
    std::map<std::string, LiveTextureExport> exports;
    // The URIs of exports that are images, which a lens may read as maps of positions.
    std::set<std::string> imageUris;
    // natron:// URIs written as they are, which only this session resolves.
    std::set<std::string> unexported;
    // natron:// URIs no live texture of the scene authors, such as those of a file written earlier.
    std::set<std::string> stale;
    // The textures of image inputs whose node was deleted, which nothing can render, and the nodes
    // that author them. Written without them, their materials show their own colour.
    std::set<std::string> deletedSourceUris;
    std::map<std::string, std::string> deletedSourceConsumers;
    std::set<std::string> materialsWithoutDeletedSources;
    std::set<std::string> missingTilesWarnings;
    // A <UDIM> path is resolved by looking for each tile's file on disk, so a file left by an
    // earlier export, of a tile the set no longer declares or that failed this time, would show.
    // Only the tile files exports to directory recorded are removed: never a file of the user's.
    QString tileManifest;
    std::set<QString> recordedTiles;
    std::set<QString> writtenTiles;
    QStringList tileWarnings;
    std::map<std::string, VdbMapExport> vdbMaps;
    // By the volume file referenced, its copy without the grid of ones, empty when it is kept.
    std::map<QString, QString> strippedVolumes;
    // natronvdb:// URIs whose grid this session no longer holds, or never had (a missing grid).
    std::set<std::string> staleVdbMaps;
    // natronvdb:// URIs written as they are, which only this session resolves.
    std::set<std::string> unexportedVdbMaps;
    // Staged beside the files they replace, which an abort between two of them so leaves as they were.
    StagedTextures staged;

    LiveTextureWrite(const QFileInfo& outputInfo,
                     const ExportSettings& settings)
        : directory(QDir::cleanPath(QDir(outputInfo.absolutePath()).filePath(settings.texturesDirectory.isEmpty() ? outputInfo.fileName() + QString::fromUtf8("_textures") : settings.texturesDirectory)))
        , exportTextures(settings.exportLiveTextures)
        , tileManifest(QDir(directory).filePath(QString::fromUtf8(kTileManifestName)))
        , recordedTiles(readTileManifest(tileManifest))
    {
    }

    // Plans the export of sources, before any layer is rewritten.
    void
    plan(const LiveTextureSourceList& sources)
    {
        exports = planLiveTextureExports(sources, directory);
        for (const std::pair<const std::string, LiveTextureExport>& live : exports) {
            if (live.second.source.kind == LiveTextureSource::eKindImage) {
                imageUris.insert(live.first);
            }
            const NodePtr source = live.second.source.node.lock();
            if ((live.second.source.kind == LiveTextureSource::eKindLensMap) || (source && source->isActivated())) {
                continue;
            }
            const NodePtr consumer = live.second.source.consumer.lock();
            deletedSourceUris.insert(live.first);
            deletedSourceConsumers[live.first] = consumer ? consumer->getFullyQualifiedName() : std::string();
        }
    }

    // Removes from layer the textures whose source node was deleted.
    void
    removeDeletedSources(const PXR_NS::SdfLayerHandle& layer)
    {
        for (const std::pair<const std::string, PXR_NS::SdfPath>& removed : removeTexturesReading(layer, deletedSourceUris)) {
            const std::string& consumer = deletedSourceConsumers[removed.first];
            materialsWithoutDeletedSources.insert(consumer.empty() ? removed.second.GetString() : consumer);
        }
    }

    // Marks the images the lenses of layer read as maps, which are written at full float with their window.
    void
    markLensMapInputs(const PXR_NS::SdfLayerHandle& layer)
    {
        for (const std::string& uri : findLensMapInputs(layer, imageUris)) {
            exports[uri].lensMapInput = true;
        }
    }

    static bool
    isLiveTexture(const std::string& assetPath)
    {
        return assetPath.compare(0, std::string(kLiveTextureScheme "://").size(), kLiveTextureScheme "://") == 0;
    }

    // How uri, a natron:// URI, reads from a file in dir: the file it is exported to, or the URI
    // itself when it is not exported.
    std::string
    rewrite(const std::string& uri,
            const QString& dir,
            USDWrite::PathModeEnum pathMode)
    {
        const std::map<std::string, LiveTextureExport>::iterator live = exports.find(uri);
        if (live == exports.end()) {
            stale.insert(uri);

            return uri;
        }
        if (live->second.source.isUdim() && !live->second.source.missingTilesWarning.empty()) {
            missingTilesWarnings.insert(live->second.source.missingTilesWarning);
        }
        if (!exportTextures) {
            unexported.insert(uri);

            return uri;
        }
        live->second.needed = true;

        return rewriteAssetPath(live->second.path.toStdString(), dir, pathMode);
    }

    static bool
    isVdbMap(const std::string& assetPath)
    {
        return assetPath.compare(0, std::string(kVdbMapScheme "://").size(), kVdbMapScheme "://") == 0;
    }

    // How uri, a natronvdb:// URI, reads from a file in dir: the file its grid is exported to, or
    // the URI itself when it is not exported.
    std::string
    rewriteVdbMap(const std::string& uri,
                  const QString& dir,
                  USDWrite::PathModeEnum pathMode)
    {
        std::map<std::string, VdbMapExport>::const_iterator planned = vdbMaps.find(uri);
        if (planned == vdbMaps.end()) {
            VdbMapExport e;
            if (!VdbMapStore::instance().find(uri, &e.grid, &e.name)) {
                staleVdbMaps.insert(uri);

                return uri;
            }
            if (!exportTextures) {
                unexportedVdbMaps.insert(uri);

                return uri;
            }
            e.path = vdbMapExportPath(uri, e.name, directory, vdbMaps);
            planned = vdbMaps.insert(std::make_pair(uri, e)).first;
        }

        return rewriteAssetPath(planned->second.path.toStdString(), dir, pathMode);
    }

    // The copy without the grid of ones that the volume file at referenced is exported to, or
    // empty when the file is referenced as it is.
    QString
    strippedVolume(const QString& referenced)
    {
        if (!exportTextures) {
            return QString();
        }

        return strippedVolumePath(referenced, directory, &strippedVolumes);
    }

    // Recorded before the files naming them are written, so that a later export removes them even
    // if this one fails.
    void
    recordWrittenTiles() const
    {
        if (writtenTiles.empty()) {
            return;
        }
        std::set<QString> names = recordedTiles;
        names.insert(writtenTiles.begin(), writtenTiles.end());
        writeTileManifest(tileManifest, names);
    }

    /**
     * @brief Renders and writes the textures rewrite() pointed a file at, a file per tile for a
     * UDIM set, into the staging place commit() moves them from. Call it with no ReadScope held: a
     * render may need to write to a scene of its own. Returns false with *wasStopped set, and no
     * error, when stopped answers true.
     **/
    bool
    exportNeeded(const std::function<bool()>& stopped,
                 const std::function<bool()>& aborted,
                 QString* error,
                 bool* wasStopped)
    {
        *wasStopped = false;
        const auto stop = [&stopped, wasStopped]() {
            *wasStopped = stopped && stopped();

            return *wasStopped;
        };
        const auto fail = [this, error](const QString& message) {
            recordWrittenTiles();
            *error = message;

            return false;
        };

        for (const std::pair<const std::string, LiveTextureExport>& live : exports) {
            if (!live.second.needed) {
                continue;
            }
            AbortPollHook::reached("USDWriteTextures");
            if (stop()) {
                return false;
            }
            if (!staged.open(directory)) {
                return fail(USDWrite::tr("Cannot create the directory %1.").arg(directory));
            }
            LiveTextureStore& store = LiveTextureStore::instance();
            if (live.second.source.isUdim()) {
                store.prepare(LiveTextureSourceList(1, live.second.source), live.second.frame, aborted);
                if (stop()) {
                    return false;
                }
                for (const int tile : live.second.source.getTiles(live.second.frame)) {
                    const std::string tileUri = live.second.source.getTileUri(live.second.frame, tile);
                    const LiveTextureBufferConstPtr tileBuffer = store.find(tileUri);
                    const std::string failure = store.getFailure(tileUri);
                    if (!tileBuffer || !failure.empty()) {
                        tileWarnings.push_back(USDWrite::tr("The UDIM tile %1 of the live texture %2 could not be rendered, so its file is not written%3")
                                                   .arg(tile)
                                                   .arg(QString::fromStdString(live.first))
                                                   .arg(failure.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(failure)));
                        continue;
                    }
                    QString tilePath = live.second.path;
                    tilePath.replace(QString::fromUtf8(kLiveTextureUdimToken), QString::number(tile));
                    std::string tileError;
                    if (!writeLiveTextureFile(tileBuffer, staged.add(tilePath), false, LiveTextureWindow(), &tileError)) {
                        return fail(USDWrite::tr("Cannot write %1: %2").arg(tilePath).arg(QString::fromStdString(tileError)));
                    }
                    writtenTiles.insert(QFileInfo(tilePath).fileName());
                }
                continue;
            }
            LiveTextureBufferConstPtr buffer = store.find(live.first);
            if (!buffer) {
                store.prepare(LiveTextureSourceList(1, live.second.source), live.second.frame, aborted);
                buffer = store.find(live.first);
            }
            if (!buffer && stop()) {
                return false;
            }
            if (!buffer) {
                const std::string failure = store.getFailure(live.first);

                return fail(USDWrite::tr("The live texture %1 could not be rendered%2").arg(QString::fromStdString(live.first)).arg(failure.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(failure)));
            }
            std::string writeError;
            const bool lensMap = live.second.source.kind == LiveTextureSource::eKindLensMap;
            const LiveTextureWindow window = live.second.lensMapInput ? live.second.source.getWindow(live.second.frame) : LiveTextureWindow();
            if (!writeLiveTextureFile(buffer, staged.add(live.second.path), lensMap || live.second.lensMapInput, window, &writeError)) {
                return fail(USDWrite::tr("Cannot write %1: %2").arg(live.second.path).arg(QString::fromStdString(writeError)));
            }
        }
        for (const std::pair<const std::string, VdbMapExport>& vdb : vdbMaps) {
            if (!QDir().mkpath(directory)) {
                return fail(USDWrite::tr("Cannot create the directory %1.").arg(directory));
            }
            // Written beside the layer only: going through the disk cache would write a large grid
            // twice and charge the cache for a file no render reads.
            std::string writeError;
            if (!geoWriteVDBFile(*vdb.second.grid->grid(), vdb.second.name, vdb.second.path.toStdString(), &writeError)) {
                return fail(USDWrite::tr("The VDB grid %1 could not be written: %2").arg(QString::fromStdString(vdb.first)).arg(QString::fromStdString(writeError)));
            }
        }
        for (const std::pair<const QString, QString>& volume : strippedVolumes) {
            if (volume.second.isEmpty()) {
                continue;
            }
            if (!QDir().mkpath(directory)) {
                return fail(USDWrite::tr("Cannot create the directory %1.").arg(directory));
            }
            std::string writeError;
            if (!writeStrippedVolume(volume.first, volume.second, &writeError)) {
                return fail(USDWrite::tr("The volume file %1 could not be written: %2").arg(volume.second).arg(QString::fromStdString(writeError)));
            }
        }
        for (const std::string& missing : missingTilesWarnings) {
            tileWarnings.push_back(QString::fromStdString(missing));
        }
        recordWrittenTiles();

        return true;
    }

    // Moves the textures exportNeeded() wrote to their files, before the files naming them are written.
    bool
    commit(QString* error)
    {
        std::string stagingError;
        if (!staged.commit(&stagingError)) {
            *error = QString::fromStdString(stagingError);

            return false;
        }

        return true;
    }

    // Once the files naming them are written, removes the tile files an earlier export recorded
    // that this one did not write.
    void
    removeStaleTiles()
    {
        std::set<QString> keptTiles = writtenTiles;
        for (const QString& name : recordedTiles) {
            if ((writtenTiles.count(name) != 0) || !isTileFileName(name)) {
                continue;
            }
            const QString staleTile = QDir(directory).filePath(name);
            if (QFileInfo::exists(staleTile) && !QFile::remove(staleTile)) {
                keptTiles.insert(name);
                tileWarnings.push_back(USDWrite::tr("%1 is left from an earlier export and could not be removed, so it shows as a tile of its set.").arg(staleTile));
            }
        }
        if ((recordedTiles != keptTiles) && !writeTileManifest(tileManifest, keptTiles)) {
            tileWarnings.push_back(USDWrite::tr("%1 could not be written, so the next export may leave this one's tile files behind.").arg(tileManifest));
        }
    }

    void
    appendWarnings(const QFileInfo& outputInfo,
                   QStringList* warnings) const
    {
        if (!unexported.empty()) {
            warnings->push_back(USDWrite::tr("%1 names %2 live textures, such as %3, which only this Natron session can read: "
                                             "turn on Export Live Textures to write them beside it.")
                                    .arg(outputInfo.fileName())
                                    .arg((int)unexported.size())
                                    .arg(QString::fromStdString(*unexported.begin())));
        }
        for (const std::string& material : materialsWithoutDeletedSources) {
            warnings->push_back(USDWrite::tr("The material %1 is written with its own colour in place of a texture whose node was deleted.")
                                    .arg(QString::fromStdString(material)));
        }
        if (!stale.empty()) {
            warnings->push_back(USDWrite::tr("%1 names %2 live textures, such as %3, whose source is no longer available: "
                                             "they cannot be exported, and show the renderer's fallback.")
                                    .arg(outputInfo.fileName())
                                    .arg((int)stale.size())
                                    .arg(QString::fromStdString(*stale.begin())));
        }
        if (!unexportedVdbMaps.empty()) {
            warnings->push_back(USDWrite::tr("%1 names %2 VDB maps of grids made in the node graph, such as %3, which only this Natron session can read: "
                                             "turn on Export Live Textures to write them beside it.")
                                    .arg(outputInfo.fileName())
                                    .arg((int)unexportedVdbMaps.size())
                                    .arg(QString::fromStdString(*unexportedVdbMaps.begin())));
        }
        if (!staleVdbMaps.empty()) {
            warnings->push_back(USDWrite::tr("%1 names %2 VDB maps, such as %3, whose grid is no longer available: "
                                             "they cannot be exported, and read the map's default value.")
                                    .arg(outputInfo.fileName())
                                    .arg((int)staleVdbMaps.size())
                                    .arg(QString::fromStdString(*staleVdbMaps.begin())));
        }
    }
};

/**
 * @brief Reloads in place the layers already open on paths, such as a USDRead's of them, which
 * would otherwise go on showing what the files held before, through the barrier, so every stage
 * composing them sees the new content.
 **/
bool
reloadOpenLayers(const QStringList& paths,
                 std::string* error)
{
    std::vector<PXR_NS::SdfLayerRefPtr> open;
    for (const QString& path : paths) {
        const PXR_NS::SdfLayerHandle layer = PXR_NS::SdfLayer::Find(path.toStdString());
        if (layer && !SceneOps::isStalePendingLayer(PXR_NS::SdfLayerRefPtr(layer))) {
            open.push_back(PXR_NS::SdfLayerRefPtr(layer));
        }
    }

    return open.empty() || SceneOps::reloadFileLayers(open, error);
}

// A target the stage lacks is written as it is, and dangles in the file.
std::vector<std::pair<std::string, std::string>>
findLensesOutsideStage(const PXR_NS::UsdStageRefPtr& stage)
{
    std::vector<std::pair<std::string, std::string>> outside;
    if (!stage) {
        return outside;
    }
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (!prim.IsA<PXR_NS::UsdGeomCamera>()) {
            continue;
        }
        const PXR_NS::UsdRelationship lenses = prim.GetRelationship(PXR_NS::TfToken(kSceneLensRelationship));
        PXR_NS::SdfPathVector targets;
        if (!lenses || !lenses.GetTargets(&targets)) {
            continue;
        }
        for (const PXR_NS::SdfPath& target : targets) {
            if (!stage->GetPrimAtPath(target)) {
                outside.push_back(std::make_pair(prim.GetPath().GetString(), target.GetString()));
            }
        }
    }

    return outside;
}
} // anonymous namespace

namespace UsdExport {
bool
writeScene(const ScenePayload& scene,
           const ExportSettings& settings,
           ExportReport* report,
           const std::function<bool()>& aborted)
{
    const auto fail = [report](const QString& message) {
        report->error = message;

        return false;
    };
    const auto stopped = [report, &aborted]() {
        report->aborted = report->aborted || (aborted && aborted());

        return report->aborted;
    };

    const QFileInfo outputInfo(settings.outputPath);
    const QString outputPath = QDir::cleanPath(outputInfo.absoluteFilePath());
    const QString outputDir = outputInfo.absolutePath();
    if (!QDir().mkpath(outputDir)) {
        return fail(USDWrite::tr("Cannot create the directory %1.").arg(outputDir));
    }

    const USDWrite::ExportModeEnum exportMode = settings.exportMode;
    const USDWrite::PathModeEnum pathMode = settings.pathMode;
    const double fps = settings.fps;
    const SceneMetadata& metadata = scene.getMetadata();
    const double startTime = SceneOps::frameToTimeCode(scene, settings.firstFrame, fps);
    const double endTime = SceneOps::frameToTimeCode(scene, settings.lastFrame, fps);
    const TextureBakeSettings& textureBake = settings.textureBake;

    LiveTextureWrite liveTextures(outputInfo, settings);
    // Completed with the lens maps of projections whose camera the scene resolves downstream once
    // the scene is composed, under the barrier, for the export to plan.
    LiveTextureSourceList liveTextureSources = SceneOps::getLiveTextures(scene);
    // Projections whose camera or lens the composed scene cannot resolve.
    std::vector<SceneProjectionCameras::Unresolved> unresolvedProjections;

    PXR_NS::TfErrorMark mark;
    // What is written, the file itself first, then, in layered mode, the sidecars beside it: the
    // runs of anonymous layers below a file the scene reads, and the stacks of the anonymous layers
    // the written layers reference; last, in either mode, the generated clip manifests.
    struct Written {
        QString path;
        PXR_NS::SdfLayerRefPtr layer;
    };
    std::vector<Written> written;
    ProjectionBake projectionBake;
    // Camera path and lens target pairs whose target is no prim of the written stage.
    std::vector<std::pair<std::string, std::string>> lensesOutsideStage;
    // The files the write produces or references, which a removal of stale sidecars spares.
    std::set<QString> keep;
    QStringList planWarnings;
    if (!SceneOps::loadProjectionLensMaps(scene, aborted)) {
        report->aborted = true;

        return false;
    }
    {
        // The scene's layers are read while they are flattened: no write may edit them meanwhile.
        SceneWriteBarrier::ReadScope read;
        ExportPlan plan = planExport(scene, settings);
        if (!plan.layout) {
            return fail(plan.errors.front().message);
        }
        const bool stripContext = plan.layout->stripContext;
        std::vector<WrittenStack>& stacks = plan.layout->stacks;
        const std::map<std::string, std::size_t>& stackOfLayer = plan.layout->stackOfLayer;
        const std::vector<PXR_NS::SdfLayerRefPtr>& writtenLayers = plan.layout->writtenLayers;
        keep = plan.layout->keep;
        planWarnings = plan.warnings;
        const auto flattenFailure = [&]() {
            const std::string errors = takeUsdErrors(mark);

            return fail(USDWrite::tr("The scene could not be flattened%1").arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors)));
        };
        // Before the asset paths are rewritten: the baked surfaces read the plates' live textures.
        {
            std::vector<double> times;
            for (int frame = settings.firstFrame; frame <= settings.lastFrame; ++frame) {
                times.push_back(SceneOps::frameToTimeCode(scene, frame, fps));
            }
            // The bake's overs go through schemas, which see a prim as a material or a shader only
            // where its definition composes: a layered stack whose strongest layers come from
            // another node, a USDRead above the geometry, holds those definitions below the output.
            // Stripped, the context's definitions go back in, and the written layers' too, where
            // the scene stacks them, which is not always weaker than every written layer.
            std::vector<std::string> definitions;
            if (stripContext) {
                const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(scene);
                for (std::vector<SceneLayerEntry>::const_reverse_iterator it = layers.rbegin(); it != layers.rend(); ++it) {
                    definitions.push_back(it->layer->GetIdentifier());
                }
            } else {
                std::function<void(std::size_t)> appendDefinitions = [&](std::size_t stack) {
                    for (const StackItem& item : stacks[stack].layout.sublayers) {
                        if (item.file < 0) {
                            definitions.push_back(item.layer->GetIdentifier());
                            continue;
                        }
                        definitions.push_back(stacks[(std::size_t)item.file].layout.output->GetIdentifier());
                        appendDefinitions((std::size_t)item.file);
                    }
                };
                appendDefinitions(0);
            }
            stacks[0].layout.output->SetSubLayerPaths(definitions);
            // Stripped, a projection the context alone authors, material and gprims, is no edit.
            WrittenPrimFunc writes;
            if (stripContext) {
                writes = [&writtenLayers](const PXR_NS::SdfPath& path) {
                    return writtenLayersReach(writtenLayers, path);
                };
            }
            const PXR_NS::UsdStageRefPtr composed = SceneOps::compose(scene, &liveTextureSources, &unresolvedProjections);
            if (!composed) {
                const std::string errors = takeUsdErrors(mark);

                return fail(USDWrite::tr("The scene could not be composed%1").arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors)));
            }
            liveTextures.plan(liveTextureSources);
            bakeProjections(composed, stacks[0].layout.output, times, plan.layout->locator, textureBake, writes, liveTextureSources, aborted, &projectionBake);
            if (projectionBake.aborted || stopped()) {
                report->aborted = true;
                mark.Clear();

                return false;
            }
            lensesOutsideStage = findLensesOutsideStage(composed);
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
                        if (!item.external && (item.file < 0)) {
                            stripProjectionSpecs(item.layer, propertyPaths, primPaths);
                        }
                    }
                }
            }
            if (!projectionBake.failed.empty()) {
                const std::string usdErrors = takeUsdErrors(mark);
                const std::string& errors = projectionBake.failure.empty() ? usdErrors : projectionBake.failure;

                return fail(USDWrite::tr("The projection on %1 could not be baked for export%2").arg(QString::fromStdString(projectionBake.failed)).arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors)));
            }
        }

        // A sequence's generated clip manifest is an anonymous layer, which no reader of the
        // written files could open: each is written as a sidecar, numbered after the stacks' own.
        int manifestIndex = 0;
        {
            const QRegularExpression numbered(QString::fromUtf8("^") + QRegularExpression::escape(outputInfo.completeBaseName()) + QString::fromUtf8("_layer([1-9][0-9]*)\\.") + QRegularExpression::escape(outputInfo.suffix()) + QString::fromUtf8("$"));
            const auto count = [&](const QString& path) {
                const QRegularExpressionMatch match = numbered.match(QFileInfo(path).fileName());
                if (match.hasMatch()) {
                    manifestIndex = (std::max)(manifestIndex, match.captured(1).toInt());
                }
            };
            for (const WrittenStack& stack : stacks) {
                count(stack.path);
                for (const QString& run : stack.runPaths) {
                    count(run);
                }
            }
        }
        std::map<std::string, QString> manifestPaths;
        std::vector<Written> manifests;
        const auto collectManifests = [&](const PXR_NS::SdfLayerRefPtr& layer) {
            layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
                if (!path.IsPrimPath()) {
                    return;
                }
                const PXR_NS::SdfPrimSpecHandle prim = layer->GetPrimAtPath(path);
                if (!prim || !prim->HasInfo(PXR_NS::UsdTokens->clips)) {
                    return;
                }
                const PXR_NS::VtValue clips = prim->GetInfo(PXR_NS::UsdTokens->clips);
                if (!clips.IsHolding<PXR_NS::VtDictionary>()) {
                    return;
                }
                for (const std::pair<const std::string, PXR_NS::VtValue>& clipSet : clips.UncheckedGet<PXR_NS::VtDictionary>()) {
                    if (!clipSet.second.IsHolding<PXR_NS::VtDictionary>()) {
                        continue;
                    }
                    const PXR_NS::VtDictionary& info = clipSet.second.UncheckedGet<PXR_NS::VtDictionary>();
                    const PXR_NS::VtDictionary::const_iterator manifest = info.find(PXR_NS::UsdClipsAPIInfoKeys->manifestAssetPath.GetString());
                    if ((manifest == info.end()) || !manifest->second.IsHolding<PXR_NS::SdfAssetPath>()) {
                        continue;
                    }
                    const std::string identifier = manifest->second.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath();
                    if (!PXR_NS::SdfLayer::IsAnonymousLayerIdentifier(identifier) || (manifestPaths.count(identifier) != 0)) {
                        continue;
                    }
                    const PXR_NS::SdfLayerHandle manifestLayer = PXR_NS::SdfLayer::Find(identifier);
                    if (!manifestLayer) {
                        continue;
                    }
                    const QString manifestPath = QDir(outputDir).filePath(QString::fromUtf8("%1_layer%2.%3").arg(outputInfo.completeBaseName()).arg(++manifestIndex).arg(outputInfo.suffix()));
                    manifestPaths[identifier] = manifestPath;
                    manifests.push_back(Written { manifestPath, PXR_NS::SdfLayerRefPtr(manifestLayer) });
                }
            });
        };
        // Asset paths are written relative to dir, the directory of the file holding layer.
        const auto finish = [&](const PXR_NS::SdfLayerRefPtr& layer, const WrittenStack& stack, const QString& dir, bool clip) {
            if (clip && stack.hasRange) {
                clipTimeSamples(layer, stack.startTime, stack.endTime);
            }
            collectManifests(layer);
            liveTextures.removeDeletedSources(layer);
            liveTextures.markLensMapInputs(layer);
            modifyAssetPathsKeepingExpressions(layer, [&](const std::string& assetPath) {
                const std::map<std::string, QString>::const_iterator manifestFile = manifestPaths.find(assetPath);
                if (manifestFile != manifestPaths.end()) {
                    return rewriteAssetPath(manifestFile->second.toStdString(), dir, pathMode);
                }
                const std::map<std::string, std::size_t>::const_iterator sidecar = stackOfLayer.find(assetPath);
                if (sidecar != stackOfLayer.end()) {
                    return rewriteAssetPath(stacks[sidecar->second].path.toStdString(), dir, stacks[sidecar->second].named ? USDWrite::ePathModeRelative : pathMode);
                }
                if (LiveTextureWrite::isLiveTexture(assetPath)) {
                    return liveTextures.rewrite(assetPath, dir, pathMode);
                }
                if (LiveTextureWrite::isVdbMap(assetPath)) {
                    return liveTextures.rewriteVdbMap(assetPath, dir, pathMode);
                }
                const QString referenced = referencedFilePath(assetPath);
                if (!referenced.isEmpty()) {
                    const QString stripped = liveTextures.strippedVolume(referenced);
                    if (!stripped.isEmpty()) {
                        return rewriteAssetPath(stripped.toStdString(), dir, pathMode);
                    }
                    keep.insert(referenced);
                }

                return rewriteAssetPath(assetPath, dir, pathMode);
            });
        };
        if (exportMode == USDWrite::eExportModeFlattenLayers) {
            // One file: each referenced stack is copied into it under a class, which the arcs to
            // the stack point to in place of the sidecar layered mode writes.
            std::map<std::string, InlinedStack> inlined;
            std::vector<PXR_NS::SdfPath> prefixes(stacks.size());
            for (const std::pair<const std::string, std::size_t>& stack : stackOfLayer) {
                const std::size_t i = stack.second;
                prefixes[i] = inlinedStackPrefix(i);
                InlinedStack target;
                target.prefix = prefixes[i];
                if (stacks[i].source->HasDefaultPrim()) {
                    target.defaultPrim = stacks[i].source->GetDefaultPrim();
                }
                target.tcps = stacks[i].tcps;
                inlined[stack.first] = target;
            }
            for (std::size_t i = 0; i < stacks.size(); ++i) {
                const PXR_NS::SdfLayerRefPtr& output = stacks[i].layout.output;
                if (stacks[i].hasRange) {
                    clipTimeSamples(output, stacks[i].startTime, stacks[i].endTime);
                }
                if (i > 0) {
                    rerootLayerPaths(output, prefixes[i]);
                }
                inlineAnonymousArcs(output, stacks[i].tcps, inlined);
            }
            const PXR_NS::SdfLayerRefPtr& root = stacks[0].layout.output;
            for (std::size_t i = 1; i < stacks.size(); ++i) {
                if (!copyUnderClass(stacks[i].layout.output, root, prefixes[i])) {
                    return flattenFailure();
                }
            }
            finish(root, stacks[0], outputDir, false);
            authorStageMetadata(root, metadata, startTime, endTime, fps);
            authorDescriptiveMetadata(root, SceneOps::getExplicitMetadata(scene));
            authorRegionMetadata(root, stacks[0].settings, outputDir, pathMode);
            written.push_back(Written { stacks[0].path, root });
        }
        // The time codes per second a written stack's file declares: its regions' when they set
        // one, which composition scales its sublayers by and it by in its parent.
        const auto declaredTcps = [](const WrittenStack& stack) {
            return stack.settings.timeCodesPerSecond ? *stack.settings.timeCodesPerSecond : stack.tcps;
        };
        for (const WrittenStack& stack : stacks) {
            if (exportMode == USDWrite::eExportModeFlattenLayers) {
                break;
            }
            const PXR_NS::SdfLayerRefPtr& output = stack.layout.output;
            const double fileTcps = declaredTcps(stack);
            const QString dir = QFileInfo(stack.path).absolutePath();
            finish(output, stack, dir, true);
            if (stack.region) {
                // Only a stage's root layer's metadata takes effect, but a region's file opened on
                // its own reads as the scene it holds.
                output->SetTimeCodesPerSecond(stack.tcps);
                const PXR_NS::SdfPath& rootPath = PXR_NS::SdfPath::AbsoluteRootPath();
                output->SetField(rootPath, PXR_NS::UsdGeomTokens->upAxis,
                                 (metadata.upAxis == SceneMetadata::eUpAxisZ) ? PXR_NS::UsdGeomTokens->z : PXR_NS::UsdGeomTokens->y);
                output->SetField(rootPath, PXR_NS::UsdGeomTokens->metersPerUnit, metadata.metersPerUnit);
                authorRegionMetadata(output, stack.settings, dir, pathMode);
            } else if (!stack.source) {
                authorStageMetadata(output, metadata, startTime, endTime, fps);
                authorDescriptiveMetadata(output, SceneOps::getExplicitMetadata(scene));
                authorRegionMetadata(output, stack.settings, dir, pathMode);
            } else {
                // Only a stage's root layer's metadata takes effect, but a sidecar opened on its
                // own reads as the layer it stands for. Its expression variables do take effect, in
                // what a reference to it brings in.
                const PXR_NS::SdfPath& rootPath = PXR_NS::SdfPath::AbsoluteRootPath();
                for (const PXR_NS::TfToken& field : { PXR_NS::UsdGeomTokens->upAxis, PXR_NS::UsdGeomTokens->metersPerUnit, PXR_NS::SdfFieldKeys->ExpressionVariables }) {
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
                if (item.file >= 0) {
                    // Its layers keep their own offsets to the root, which the region's file shares:
                    // a region's time codes per second are metadata, so the scale composition gives
                    // the two files' ratio is undone.
                    const WrittenStack& region = stacks[(std::size_t)item.file];
                    subLayerPaths.push_back(rewriteAssetPath(region.path.toStdString(), dir, pathMode));
                    subLayerOffsets.push_back(PXR_NS::SdfLayerOffset(0., declaredTcps(region) / fileTcps));
                    continue;
                }
                if (item.external) {
                    subLayerPaths.push_back(rewriteAssetPath(item.layer->GetIdentifier(), dir, pathMode));
                    // Authored so that composition, which scales by the ratio of the two layers' time
                    // codes per second, arrives at the offset the stack had.
                    subLayerOffsets.push_back(authoredOffset(item.toRoot, item.layer, fileTcps));
                    continue;
                }
                // A run below a file goes to a file of its own beside the written one, at the same
                // rate, so that composition leaves its times as they are.
                finish(item.layer, stack, outputDir, true);
                item.layer->SetTimeCodesPerSecond(fileTcps);
                written.push_back(Written { stack.runPaths[i], item.layer });
                subLayerPaths.push_back(rewriteAssetPath(stack.runPaths[i].toStdString(), dir, pathMode));
                subLayerOffsets.push_back(PXR_NS::SdfLayerOffset());
            }
            output->SetSubLayerPaths(subLayerPaths);
            for (std::size_t i = 0; i < subLayerOffsets.size(); ++i) {
                output->SetSubLayerOffset(subLayerOffsets[i], (int)i);
            }
        }
        // Last, so that they are written first, before the files naming them.
        written.insert(written.end(), manifests.begin(), manifests.end());
        // After the bake and the flattening, which fail first when they cannot be done either.
        if (!plan.errors.empty()) {
            return fail(plan.errors.front().message);
        }
        // A layer that lives only in this session would be a dangling link in the file, which
        // nothing could open again: the write fails rather than leave one.
        for (const Written& w : written) {
            for (const std::string& path : w.layer->GetSubLayerPaths()) {
                if (SceneOps::isSessionLayerIdentifier(path)) {
                    return fail(USDWrite::tr("Cannot write %1: it would sublayer %2, a layer that exists only in this session.")
                                    .arg(w.path, QString::fromStdString(path)));
                }
            }
            for (const PXR_NS::SdfPath& prim : primSpecPaths(w.layer)) {
                std::vector<std::string> assets;
                PXR_NS::SdfReferenceListOp references;
                if (w.layer->HasField(prim, PXR_NS::SdfFieldKeys->References, &references)) {
                    for (const PXR_NS::SdfReference& reference : references.GetAppliedItems()) {
                        assets.push_back(reference.GetAssetPath());
                    }
                }
                PXR_NS::SdfPayloadListOp payloads;
                if (w.layer->HasField(prim, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
                    for (const PXR_NS::SdfPayload& payload : payloads.GetAppliedItems()) {
                        assets.push_back(payload.GetAssetPath());
                    }
                }
                for (const std::string& asset : assets) {
                    if (SceneOps::isSessionLayerIdentifier(asset)) {
                        return fail(USDWrite::tr("Cannot write %1: %2 would reference %3, a layer that exists only in this session.")
                                        .arg(w.path, QString::fromStdString(prim.GetString()), QString::fromStdString(asset)));
                    }
                }
            }
        }
    }
    // Before the files that name them, so that a failure leaves those as they were, and after
    // the scene's layers are let go.
    {
        QString textureError;
        bool texturesStopped = false;
        if (!liveTextures.exportNeeded(stopped, aborted, &textureError, &texturesStopped)) {
            if (texturesStopped) {
                return false;
            }

            return fail(textureError);
        }
    }

    // Unlike stopped(), safe to call from the bake's threads.
    const auto isAborted = [&aborted]() { return aborted && aborted(); };
    // After the scene's layers are let go, as the live textures' export is, and before the files
    // naming them are written.
    QStringList bakeWarnings;
    if (!projectionBake.texture.meshes.empty()) {
        const TextureBake& bake = projectionBake.texture;
        const std::size_t bakeCount = bake.varies ? std::min(textureBake.framePaths.size(), (std::size_t)(settings.lastFrame - settings.firstFrame + 1)) : 1;
        std::vector<std::string> warnings;
        for (std::size_t i = 0; i < bakeCount; ++i) {
            if (stopped()) {
                return false;
            }
            const int frame = settings.firstFrame + (int)i;
            const std::string pattern = bake.varies ? textureBake.framePaths[i] : textureBake.path;
            // Named over every baked group, as bakeProjections() named the files the export reads.
            const std::map<PXR_NS::SdfPath, std::string> meshPatterns = MaterialBake::groupPathPatterns(pattern, bake.groups);
            for (const std::pair<const PXR_NS::SdfPath, std::string>& meshPattern : meshPatterns) {
                const QString directory = QFileInfo(QString::fromStdString(meshPattern.second)).absolutePath();
                if (!QDir().mkpath(directory)) {
                    return fail(USDWrite::tr("Cannot create the directory %1.").arg(directory));
                }
            }
            LiveTextureStore::instance().prepare(SceneOps::getLiveTextures(scene), frame, aborted);
            if (stopped()) {
                return false;
            }
            std::string error;
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, SceneLoadSet::everything(), &error);
            const PXR_NS::UsdStageRefPtr stage = lease.getStage();
            if (!stage) {
                return fail(error.empty() ? USDWrite::tr("USD could not compose the scene to bake the projections from.") : QString::fromStdString(error));
            }
            MaterialBake::TilesArgs args;
            args.stage = stage;
            args.time = PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(scene, frame, fps));
            args.size = textureBake.resolution;
            args.pathPattern = pattern;
            args.purposes.insert(kMaterialBakePurposeDiffuseColor);
            // Rings beyond the UV islands, so that a renderer filtering the files finds no black at their seams.
            args.padding = 4;
            // The surface reads the alpha as opacity as well, which the premultiplied colour would darken twice.
            args.unpremultiplyDiffuse = true;
            args.cancelled = isAborted;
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
                if (error.empty() || isAborted()) {
                    report->aborted = true;

                    return false;
                }

                return fail(USDWrite::tr("The projections could not be baked to texture: %1").arg(QString::fromStdString(error)));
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

    if (stopped()) {
        return false;
    }
    {
        QString stagingError;
        if (!liveTextures.commit(&stagingError)) {
            return fail(stagingError);
        }
    }
    QStringList replaced;
    // The weakest first, so that a reader of the written file never finds a sublayer missing.
    for (std::vector<Written>::const_reverse_iterator it = written.rbegin(); it != written.rend(); ++it) {
        const QString dir = QFileInfo(it->path).absolutePath();
        if (!QDir().mkpath(dir)) {
            return fail(USDWrite::tr("Cannot create the directory %1.").arg(dir));
        }
        if (!it->layer->Export(it->path.toStdString())) {
            const std::string errors = takeUsdErrors(mark);
            QString message = USDWrite::tr("Cannot write %1%2").arg(it->path).arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors));
            std::string reloadError;
            if (!reloadOpenLayers(replaced, &reloadError)) {
                message += QLatin1Char('\n') + USDWrite::tr("The scene could not read the files already written again: %1").arg(QString::fromStdString(reloadError));
            }
            mark.Clear();

            return fail(message);
        }
        replaced.push_back(it->path);
    }
    // Only once every file is written, so that a failed write leaves the earlier set whole.
    for (const Written& w : written) {
        keep.insert(QDir::cleanPath(w.path));
        report->files.push_back(w.path);
    }
    const QStringList removedSidecars = removeStaleSidecars(outputInfo, keep);
    liveTextures.removeStaleTiles();
    std::string reloadError;
    if (!reloadOpenLayers(replaced, &reloadError)) {
        return fail(USDWrite::tr("%1 was written, but the scene could not read it again: %2").arg(outputPath).arg(QString::fromStdString(reloadError)));
    }
    mark.Clear();

    QStringList& warnings = report->warnings;
    warnings.append(planWarnings);
    warnings.append(liveTextures.tileWarnings);
    warnings.append(bakeWarnings);
    liveTextures.appendWarnings(outputInfo, &warnings);
    for (const UnbakedProjection& unbaked : projectionBake.unbaked) {
        const QString material = QString::fromStdString(unbaked.material);
        const QString prim = QString::fromStdString(unbaked.prim);
        switch (unbaked.reason) {
        case UnbakedProjection::eReasonNotBound:
            warnings.push_back(USDWrite::tr("The projection material %1 is written for Storm only, which other renderers do not draw: "
                                            "it is bound to no geometry here, which its projection could be baked onto as UVs.")
                                   .arg(material));
            break;
        case UnbakedProjection::eReasonNotAMesh:
            warnings.push_back(USDWrite::tr("The projection material %1 is written for Storm only, which other renderers do not draw: "
                                            "%2, bound to it, is not a mesh, which its projection could be baked onto as UVs.")
                                   .arg(material)
                                   .arg(prim));
            break;
        case UnbakedProjection::eReasonInstanced:
            warnings.push_back(USDWrite::tr("The projection material %1 is written for Storm only, which other renderers do not draw: "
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
        warnings.push_back(USDWrite::tr("Faces of %1 reach behind the projecting camera, where their baked UVs are wrong.")
                               .arg(joinPaths(projectionBake.behind)));
    }
    if (!projectionBake.overscan.empty()) {
        warnings.push_back(USDWrite::tr("The projections %1 crop their image to its format, which baked UVs cannot: the export shows "
                                        "the image's data beyond its format there.")
                               .arg(joinPaths(projectionBake.overscan)));
    }
    for (const std::pair<const std::string, QStringList>& ignored : projectionBake.ignoredControls) {
        warnings.push_back(USDWrite::tr("The projection %1 sets %2, which baked UVs cannot honour: the export ignores them.")
                               .arg(QString::fromStdString(ignored.first))
                               .arg(ignored.second.join(QString::fromUtf8(", "))));
    }
    for (const SceneProjectionCameras::Unresolved& projection : unresolvedProjections) {
        if (!projection.lensError.empty()) {
            warnings.push_back(USDWrite::tr("%1 projects through the lens of %2, which cannot be used: %3 It projects nothing.")
                                   .arg(QString::fromStdString(projection.shader.GetString()))
                                   .arg(QString::fromStdString(projection.camera))
                                   .arg(QString::fromStdString(projection.lensError)));
        }
    }
    for (const std::pair<std::string, std::string>& outside : lensesOutsideStage) {
        warnings.push_back(USDWrite::tr("The camera %1 names the lens %2, which is no prim of the written stage: the file's lens "
                                        "relationship dangles, and its distortion is not applied.")
                               .arg(QString::fromStdString(outside.first))
                               .arg(QString::fromStdString(outside.second)));
    }
    // A layered write replaces its own sidecars, as expected; a flattened one removes files the user
    // may not know the export mode made, so it says which.
    if ((exportMode != USDWrite::eExportModeLayered) && !removedSidecars.isEmpty()) {
        const int kMaxNamed = 5;
        const QString what = (removedSidecars.size() <= kMaxNamed)
            ? removedSidecars.join(QString::fromUtf8(", "))
            : USDWrite::tr("%1 files named %2_layerN.%3").arg(removedSidecars.size()).arg(outputInfo.completeBaseName()).arg(outputInfo.suffix());
        warnings.push_back(USDWrite::tr("Removed %1 from %2: sidecar files of a layered write to %3, which the "
                                        "flattened file does not use.")
                               .arg(what)
                               .arg(outputDir)
                               .arg(outputInfo.fileName()));
    }

    return true;
} // writeScene

bool
writeLayer(const PXR_NS::SdfLayerRefPtr& layer,
           const LiveTextureSourceList& liveTextureSources,
           const ExportSettings& settings,
           ExportReport* report)
{
    const auto fail = [report](const QString& message) {
        report->error = message;

        return false;
    };

    const QFileInfo outputInfo(settings.outputPath);
    const QString outputPath = QDir::cleanPath(outputInfo.absoluteFilePath());
    const QString outputDir = outputInfo.absolutePath();
    if (!QDir().mkpath(outputDir)) {
        return fail(USDWrite::tr("Cannot create the directory %1.").arg(outputDir));
    }

    LiveTextureWrite liveTextures(outputInfo, settings);
    liveTextures.plan(liveTextureSources);
    PXR_NS::TfErrorMark mark;
    liveTextures.removeDeletedSources(layer);
    liveTextures.markLensMapInputs(layer);
    modifyAssetPathsKeepingExpressions(layer, [&](const std::string& assetPath) {
        if (LiveTextureWrite::isLiveTexture(assetPath)) {
            return liveTextures.rewrite(assetPath, outputDir, settings.pathMode);
        }
        if (LiveTextureWrite::isVdbMap(assetPath)) {
            return liveTextures.rewriteVdbMap(assetPath, outputDir, settings.pathMode);
        }

        return rewriteAssetPath(assetPath, outputDir, settings.pathMode);
    });
    {
        QString textureError;
        bool texturesStopped = false;
        if (!liveTextures.exportNeeded(std::function<bool()>(), std::function<bool()>(), &textureError, &texturesStopped) || !liveTextures.commit(&textureError)) {
            return fail(textureError);
        }
    }
    if (!layer->Export(outputPath.toStdString())) {
        const std::string errors = takeUsdErrors(mark);

        return fail(USDWrite::tr("Cannot write %1%2").arg(outputPath).arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors)));
    }
    report->files.push_back(outputPath);
    liveTextures.removeStaleTiles();
    std::string reloadError;
    if (!reloadOpenLayers(QStringList(outputPath), &reloadError)) {
        return fail(USDWrite::tr("%1 was written, but the scene could not read it again: %2").arg(outputPath).arg(QString::fromStdString(reloadError)));
    }
    mark.Clear();
    report->warnings.append(liveTextures.tileWarnings);
    liveTextures.appendWarnings(outputInfo, &report->warnings);

    return true;
} // writeLayer

bool
sampleSessionLayers(const ScenePayload& scene,
                    ExportSettings* settings,
                    ExportReport* report,
                    const std::function<bool()>& aborted)
{
    settings->sessionLayerSamples.clear();
    const auto isAborted = [&aborted]() {
        return aborted && aborted();
    };

    // Every session layer reached: a layer of copied geometry can be sampled too.
    std::vector<std::string> sessionLayers;
    {
        SceneWriteBarrier::ReadScope reading;
        std::set<std::string> seen;
        std::vector<PXR_NS::SdfLayerRefPtr> pending;
        const auto reach = [&](const std::string& identifier,
                               const PXR_NS::SdfLayerRefPtr& layer) {
            if (!SceneOps::isSessionLayerIdentifier(identifier) || !seen.insert(identifier).second) {
                return;
            }
            sessionLayers.push_back(identifier);
            if (GeoLayers::isLayerIdentifier(identifier)) {
                return;
            }
            if (layer) {
                pending.push_back(layer);
            } else if (const PXR_NS::SdfLayerRefPtr found = PXR_NS::SdfLayer::Find(identifier)) {
                pending.push_back(found);
            }
        };
        for (const SceneLayerEntry& entry : SceneOps::getLayers(scene)) {
            if (entry.layer) {
                reach(entry.layer->GetIdentifier(), entry.layer);
            }
        }
        // Only session layers are followed: a file cannot name one.
        while (!pending.empty()) {
            const PXR_NS::SdfLayerRefPtr layer = pending.back();
            pending.pop_back();
            for (const std::string& path : layer->GetSubLayerPaths()) {
                reach(path, PXR_NS::SdfLayerRefPtr());
            }
            for (const PXR_NS::SdfPath& prim : primSpecPaths(layer)) {
                PXR_NS::SdfReferenceListOp references;
                if (layer->HasField(prim, PXR_NS::SdfFieldKeys->References, &references)) {
                    for (const PXR_NS::SdfReference& reference : references.GetAppliedItems()) {
                        reach(reference.GetAssetPath(), PXR_NS::SdfLayerRefPtr());
                    }
                }
                PXR_NS::SdfPayloadListOp payloads;
                if (layer->HasField(prim, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
                    for (const PXR_NS::SdfPayload& payload : payloads.GetAppliedItems()) {
                        reach(payload.GetAssetPath(), PXR_NS::SdfLayerRefPtr());
                    }
                }
            }
        }
    }
    if (sessionLayers.empty()) {
        return true;
    }

    std::vector<double> frames;
    std::vector<double> timeCodes;
    for (int frame = settings->firstFrame; frame <= settings->lastFrame; ++frame) {
        frames.push_back(frame);
        timeCodes.push_back(SceneOps::frameToTimeCode(scene, frame, settings->fps));
    }
    const SceneMetadata& metadata = scene.getMetadata();
    for (const std::string& identifier : sessionLayers) {
        if (isAborted()) {
            report->aborted = true;

            return false;
        }
        PXR_NS::SdfLayerRefPtr sampled;
        std::string error;
        if (!GeoLayers::sampledLayer(identifier, frames, timeCodes, (int)settings->view, aborted, &sampled, &error)) {
            if (isAborted()) {
                report->aborted = true;

                return false;
            }
            report->error = USDWrite::tr("The geometry of %1 could not be written over frames %2 to %3: %4")
                                .arg(QString::fromStdString(identifier))
                                .arg(settings->firstFrame)
                                .arg(settings->lastFrame)
                                .arg(QString::fromStdString(error));

            return false;
        }
        if (sampled) {
            // Authored at the scene's time codes, the samples map one to one under its layers.
            sampled->SetTimeCodesPerSecond(metadata.timeCodesPerSecond);
            settings->sessionLayerSamples[identifier] = sampled;
        }
    }

    return true;
} // sampleSessionLayers
} // namespace UsdExport

NATRON_NAMESPACE_EXIT
