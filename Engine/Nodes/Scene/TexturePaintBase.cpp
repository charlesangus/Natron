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

#include "TexturePaintBase.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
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
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>

#include <SequenceParsing.h>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/MallocDefaults.h"
#include "Engine/MemoryInfo.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Scene/GpuTextureBudget.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/PaintMeshIndex.h"
#include "Engine/Nodes/Scene/PaintMeshSource.h"
#include "Engine/Nodes/Scene/PaintThroughProjection.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/StormTextureBudget.h"
#include "Engine/Nodes/Scene/TexelPages.h"
#include "Engine/Nodes/Scene/TexelSplat.h"
#include "Engine/Nodes/Scene/TexturePaintBasePrivate.h"
#include "Engine/Nodes/Scene/USDTexturePaintBaker.h"
#include "Engine/Nodes/Scene/USDTexturePaintCache.h"
#include "Engine/Nodes/Scene/USDTexturePaintInteract.h"
#include "Engine/Nodes/Scene/USDTexturePaintThroughView.h"
#include "Engine/Nodes/Scene/USDTexturePaintUndo.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"
#include "Engine/RenderScale.h"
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

#include "Engine/Nodes/Scene/LivePaintFeed.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuTexelPaint.h"
#include "Engine/Nodes/Scene/TexelSplatDevice.h"
#endif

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

} // namespace

namespace TexturePaintShared {
void
parseBakeRecord(const std::string& record,
                std::vector<std::string>* purposes,
                std::vector<int>* tiles,
                std::pair<int, int>* frames,
                bool* paintOnly)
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

std::string
nextBakeRecord(const std::string& previous,
               const QStringList& purposes,
               const QStringList& tiles,
               int firstFrame,
               int lastFrame,
               bool paintOnly)
{
    const QStringList fields = QString::fromStdString(previous).split(QLatin1Char(';'));
    const int count = fields.isEmpty() ? 0 : fields.front().toInt();
    QString record = QString::fromUtf8("%1;%2;%3;%4,%5").arg(count + 1).arg(purposes.join(QLatin1Char(','))).arg(tiles.join(QLatin1Char(','))).arg(firstFrame).arg(lastFrame);
    if (paintOnly) {
        record += QLatin1Char(';') + QLatin1String(kBakeRecordPaintOnly);
    }

    return record.toStdString();
}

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

bool
holdForBake(const std::shared_ptr<TexturePaintBase>& self,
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
} // namespace TexturePaintShared

using TexturePaintShared::expandFrame;
using TexturePaintShared::fileStamp;
using TexturePaintShared::holdForBake;
using TexturePaintShared::makeControl;
using TexturePaintShared::nextBakeRecord;
using TexturePaintShared::parseBakeRecord;

namespace {
std::string
planePurpose(const ImageLayerDesc& plane)
{
    return plane.isColorLayer() ? std::string(kTexturePaintPurposeDiffuseColor) : plane.getLayerID();
}

// Every paint node alive, for getPaintMemoryStats(). A node leaves before any of its members go.
struct PaintNodes {
    std::mutex mutex;
    std::set<TexturePaintBase*> nodes;
};

PaintNodes&
paintNodes()
{
    static PaintNodes nodes;

    return nodes;
}

// Written by the baker thread and the main thread, read by the benches.
struct PaintPhaseCounters {
    std::atomic<quint64> paintDirectNs { 0 };
    std::atomic<quint64> penUpSyncNs { 0 };
    std::atomic<quint64> commitStrokeNs { 0 };
    std::atomic<quint64> gpuDabStrokes { 0 };
    std::atomic<quint64> gpuDabNs { 0 };
    std::atomic<quint64> gpuDabDeviceNs { 0 };
    std::atomic<quint64> gpuDabHostNs { 0 };
    std::atomic<quint64> gpuDabSubmits { 0 };
    std::atomic<quint64> gpuDabLays { 0 };
    std::atomic<quint64> bandDecodes { 0 };
    std::atomic<quint64> pagesRead { 0 };
    std::atomic<quint64> pagesUploaded { 0 };
    std::atomic<quint64> pagesReadBack { 0 };
    std::atomic<quint64> composeAroundPagesRead { 0 };
    std::atomic<quint64> pagesFromResident { 0 };
    std::atomic<quint64> sourcePagesPrefetched { 0 };
    std::atomic<quint64> sourcePrefetchHits { 0 };
    std::atomic<quint64> sourcePagesRead { 0 };
    std::atomic<quint64> surfaceChunks { 0 };
    std::atomic<quint64> dabsPlanned { 0 };
    std::atomic<quint64> dabsWalked { 0 };
    std::atomic<quint64> dabMisses { 0 };
    std::atomic<quint64> dabsWithoutPages { 0 };
    std::atomic<quint64> emptyBatches { 0 };
    std::atomic<quint64> evaluateNs { 0 };
    std::atomic<quint64> syncHeldNs { 0 };
    std::atomic<quint64> handOffNs { 0 };
    std::atomic<quint64> firstPaintQueuedAtNs { 0 };
    std::atomic<quint64> firstPaintStartedAtNs { 0 };
    std::atomic<quint64> firstPaintSubmittedAtNs { 0 };
    std::atomic<int> firstHandOff { 0 };
    std::atomic<quint64> firstPaintDabs { 0 };
    std::atomic<quint64> firstPaintDabMisses { 0 };
    std::atomic<quint64> firstPaintDabsWithoutPages { 0 };
    std::atomic<quint64> firstPaintEmptyBatches { 0 };
    std::atomic<quint64> firstPaintSubmits { 0 };
    std::atomic<quint64> firstEvaluateNs { 0 };
    std::atomic<quint64> firstLayHostNs { 0 };
    std::atomic<quint64> firstLayDeviceNs { 0 };
    std::atomic<quint64> firstSyncHeldNs { 0 };
    std::atomic<quint64> firstComposeNs { 0 };
    std::atomic<quint64> finalPaintQueuedAtNs { 0 };
    std::atomic<quint64> finalPaintStartedAtNs { 0 };
    std::atomic<quint64> finalPaintEndedAtNs { 0 };
    std::atomic<quint64> finalWorkEndedAtNs { 0 };
    std::atomic<quint64> finalCompletionAtNs { 0 };
    std::atomic<quint64> finalCompletionEndedAtNs { 0 };
    std::atomic<quint64> finalEvaluateNs { 0 };
    std::atomic<quint64> finalLayHostNs { 0 };
    std::atomic<quint64> finalLayDeviceNs { 0 };
    std::atomic<quint64> finalSyncHeldNs { 0 };
    std::atomic<quint64> finalComposeNs { 0 };
    std::atomic<int> finalHandOff { 0 };
    std::atomic<quint64> finalDeliveryPublishedAtNs { 0 };
    std::atomic<quint64> finalDeliverySequence { 0 };
    std::atomic<quint64> nonFinalHandOffAtNs { 0 };
    std::atomic<quint64> catchUpPaints { 0 };
    std::atomic<quint64> catchUpPaintAtNs { 0 };
    std::atomic<quint64> syncStartedAtNs { 0 };
    std::atomic<quint64> syncLandedAtNs { 0 };
    std::atomic<quint64> syncRewrittenAtNs { 0 };
    std::atomic<quint64> syncPublishHostNs { 0 };
    std::atomic<quint64> syncShownHoldNs { 0 };
    std::atomic<quint64> trimStartedAtNs { 0 };
    std::atomic<quint64> trimEndedAtNs { 0 };
    std::atomic<quint64> paintIdleAtNs { 0 };
    std::mutex fallbacksMutex;
    std::map<std::string, quint64> gpuDabFallbacks;
    std::map<std::string, quint64> prepareOutcomes;
    std::map<std::string, quint64> prepareAdoptions;
};

// Now, in steady-clock nanoseconds since its epoch, as the viewports time strokes.
quint64
steadyNowNs()
{
    return (quint64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

PaintPhaseCounters&
paintPhaseCounters()
{
    static PaintPhaseCounters counters;

    return counters;
}

// Counts one more of reason in tally, a map of PaintPhaseCounters under its fallbacksMutex.
void
countReason(std::map<std::string, quint64> PaintPhaseCounters::* tally,
            const char* reason)
{
    PaintPhaseCounters& counters = paintPhaseCounters();
    std::lock_guard<std::mutex> lock(counters.fallbacksMutex);
    ++(counters.*tally)[reason];
}

// Adds the time of its scope to a counter.
class PhaseTimer {
public:
    explicit PhaseTimer(std::atomic<quint64>& total)
        : _total(total)
        , _start(std::chrono::steady_clock::now())
    {
    }

    ~PhaseTimer()
    {
        _total += (quint64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - _start).count();
    }

private:
    std::atomic<quint64>& _total;
    const std::chrono::steady_clock::time_point _start;
};
} // namespace

const char*
TexturePaintBase::handOffReasonName(int reason)
{
    static const char* const kNames[] = { "not run", "composed", "deferred", "lagging", "no subscriber", "no dirty pages", "no targets", "failed" };

    return ((reason >= 0) && (reason < (int)(sizeof(kNames) / sizeof(kNames[0])))) ? kNames[reason] : "unknown";
}

TexturePaintBase::PaintPhaseStats
TexturePaintBase::getPaintPhaseStats()
{
    PaintPhaseCounters& counters = paintPhaseCounters();
    PaintPhaseStats stats;
    stats.paintDirectNs = counters.paintDirectNs.load();
    stats.penUpSyncNs = counters.penUpSyncNs.load();
    stats.commitStrokeNs = counters.commitStrokeNs.load();
    stats.gpuDabStrokes = counters.gpuDabStrokes.load();
    stats.gpuDabNs = counters.gpuDabNs.load();
    stats.gpuDabDeviceNs = counters.gpuDabDeviceNs.load();
    stats.gpuDabHostNs = counters.gpuDabHostNs.load();
    stats.gpuDabSubmits = counters.gpuDabSubmits.load();
    stats.gpuDabLays = counters.gpuDabLays.load();
    stats.dabsWalked = counters.dabsWalked.load();
    stats.bandDecodes = counters.bandDecodes.load();
    stats.pagesRead = counters.pagesRead.load();
    stats.pagesUploaded = counters.pagesUploaded.load();
    stats.pagesReadBack = counters.pagesReadBack.load();
    stats.composeAroundPagesRead = counters.composeAroundPagesRead.load();
    stats.pagesFromResident = counters.pagesFromResident.load();
    stats.sourcePagesPrefetched = counters.sourcePagesPrefetched.load();
    stats.sourcePrefetchHits = counters.sourcePrefetchHits.load();
    stats.sourcePagesRead = counters.sourcePagesRead.load();
    stats.surfaceChunks = counters.surfaceChunks.load();
    stats.firstPaintQueuedAtNs = counters.firstPaintQueuedAtNs.load();
    stats.firstPaintStartedAtNs = counters.firstPaintStartedAtNs.load();
    stats.firstPaintSubmittedAtNs = counters.firstPaintSubmittedAtNs.load();
    stats.firstHandOff = counters.firstHandOff.load();
    stats.firstPaintDabs = counters.firstPaintDabs.load();
    stats.firstPaintDabMisses = counters.firstPaintDabMisses.load();
    stats.firstPaintDabsWithoutPages = counters.firstPaintDabsWithoutPages.load();
    stats.firstPaintEmptyBatches = counters.firstPaintEmptyBatches.load();
    stats.firstPaintSubmits = counters.firstPaintSubmits.load();
    stats.firstEvaluateNs = counters.firstEvaluateNs.load();
    stats.firstLayHostNs = counters.firstLayHostNs.load();
    stats.firstLayDeviceNs = counters.firstLayDeviceNs.load();
    stats.firstSyncHeldNs = counters.firstSyncHeldNs.load();
    stats.firstComposeNs = counters.firstComposeNs.load();
    stats.finalPaintQueuedAtNs = counters.finalPaintQueuedAtNs.load();
    stats.finalPaintStartedAtNs = counters.finalPaintStartedAtNs.load();
    stats.finalPaintEndedAtNs = counters.finalPaintEndedAtNs.load();
    stats.finalEvaluateNs = counters.finalEvaluateNs.load();
    stats.finalLayHostNs = counters.finalLayHostNs.load();
    stats.finalLayDeviceNs = counters.finalLayDeviceNs.load();
    stats.finalSyncHeldNs = counters.finalSyncHeldNs.load();
    stats.finalComposeNs = counters.finalComposeNs.load();
    stats.finalHandOff = counters.finalHandOff.load();
    stats.finalWorkEndedAtNs = counters.finalWorkEndedAtNs.load();
    stats.finalCompletionAtNs = counters.finalCompletionAtNs.load();
    stats.finalCompletionEndedAtNs = counters.finalCompletionEndedAtNs.load();
    stats.finalDeliveryPublishedAtNs = counters.finalDeliveryPublishedAtNs.load();
    stats.finalDeliverySequence = counters.finalDeliverySequence.load();
    stats.nonFinalHandOffAtNs = counters.nonFinalHandOffAtNs.load();
    stats.catchUpPaints = counters.catchUpPaints.load();
    stats.catchUpPaintAtNs = counters.catchUpPaintAtNs.load();
    stats.syncStartedAtNs = counters.syncStartedAtNs.load();
    stats.syncLandedAtNs = counters.syncLandedAtNs.load();
    stats.syncRewrittenAtNs = counters.syncRewrittenAtNs.load();
    stats.syncPublishHostNs = counters.syncPublishHostNs.load();
    stats.syncShownHoldNs = counters.syncShownHoldNs.load();
    const PaintMemory::BalanceStats balance = PaintMemory::balanceStats();
    stats.balanceNs = balance.ns;
    stats.balancePagesEvicted = balance.pagesEvicted;
    stats.trimStartedAtNs = counters.trimStartedAtNs.load();
    stats.trimEndedAtNs = counters.trimEndedAtNs.load();
    stats.paintIdleAtNs = counters.paintIdleAtNs.load();
    {
        std::lock_guard<std::mutex> lock(counters.fallbacksMutex);
        stats.gpuDabFallbacks = counters.gpuDabFallbacks;
        stats.prepareOutcomes = counters.prepareOutcomes;
        stats.prepareAdoptions = counters.prepareAdoptions;
    }

    return stats;
}

struct TexturePaintPenUpSyncs {
    std::mutex mutex;
    std::condition_variable landed;
    // The pen-up sync jobs running.
    int running = 0;
    // The ticket of each running sync. A pen-up's paint hands its own to the sync it starts.
    std::multiset<quint64> tickets;
    quint64 lastTicket = 0;
    struct Pin {
        const Node* node = nullptr;
        U64 generation = 0;
        // The newest ticket running when the pin was taken.
        quint64 through = 0;
    };
    /*
     * The nodes commitStroke() pinned while syncs ran. Each is unpinned once the syncs running then
     * have ended: a later stroke's sync rewrites what its own commit pins, and waiting for it too
     * would keep the pin while painting goes on.
     */
    std::vector<Pin> pinned;
    // Bumped, under jobsMutex, by quitBackgroundWork() and the destructor, which stop the running jobs.
    std::atomic<quint64> stops { 0 };
    // The threads in awaitPaintSync(): a sync holding for its frame to be shown runs at once for them.
    std::atomic<int> awaited { 0 };

    struct Work {
        std::shared_ptr<USDTexturePaintDirect> direct;
        const Node* node = nullptr;
        int untiledTile = 1001;
        int delayMs = 0;
        quint64 ticket = 0;
        // The LivePaintFeed finalSequence of the stroke's last hand-off, zero for none, and the
        // USDTexturePaintDirect::paintFromNs of its paint.
        uint64_t finalSequence = 0;
        quint64 paintFromNs = 0;
    };
    // A worker runs the syncs asked for under one stop count, in order, and ends with it.
    struct Job {
        std::thread thread;
        quint64 stops = 0;
        // Under jobsMutex.
        std::deque<std::unique_ptr<Work>> queue;
        // Set, under jobsMutex, once the worker has released all it holds; joining it then waits
        // for nothing.
        std::atomic<bool> done { false };
    };
    std::mutex jobsMutex;
    std::condition_variable queued;
    std::list<Job> jobs;
};

namespace {
std::atomic<int> gPenUpSyncDelayMs { 0 };
/*
 * A pen-up sync's device copy and page writes would compete with the frame showing the stroke's
 * last hand-off, so they wait for it, as long as this at most. The next stroke's first lay starts
 * and lands the sync itself if it comes first, so the before-state its journal reads is kept.
 */
const int kPenUpSyncShownHoldMs = 50;
std::atomic<int> gPenUpSyncShownHoldMs { kPenUpSyncShownHoldMs };
// Pen-up sync threads started and not yet joined, in every node.
std::atomic<int> gPenUpSyncJobs { 0 };
// Pen-up syncs running, in every node.
std::atomic<int> gPenUpSyncsRunning { 0 };
// The thread painting a pen-up, which counts as a running sync until its job starts.
thread_local bool gPaintingPenUp = false;
// The ticket of the pen-up the thread paints, 0 for none.
thread_local quint64 gPenUpTicket = 0;

// Under syncs.mutex: counts one more running sync, under ticket or a new one for 0. Returns its ticket.
quint64
beginPenUpSyncLocked(TexturePaintPenUpSyncs& syncs,
                     quint64 ticket)
{
    if (ticket == 0) {
        ticket = ++syncs.lastTicket;
    }
    syncs.tickets.insert(ticket);
    ++syncs.running;
    ++gPenUpSyncsRunning;

    return ticket;
}

// Ends one running sync, and unpins what no running sync still rewrites. Whether their rewrites were whole.
bool
endPenUpSync(TexturePaintPenUpSyncs& syncs,
             quint64 ticket)
{
    bool whole = true;
    std::lock_guard<std::mutex> lock(syncs.mutex);
    --syncs.running;
    --gPenUpSyncsRunning;
    const std::multiset<quint64>::iterator found = syncs.tickets.find(ticket);
    if (found != syncs.tickets.end()) {
        syncs.tickets.erase(found);
    }
    const quint64 oldest = syncs.tickets.empty() ? std::numeric_limits<quint64>::max() : *syncs.tickets.begin();
    for (std::vector<TexturePaintPenUpSyncs::Pin>::iterator pin = syncs.pinned.begin(); pin != syncs.pinned.end();) {
        if (pin->through < oldest) {
            whole = LiveTextureStore::instance().unpin(pin->node, pin->generation) && whole;
            pin = syncs.pinned.erase(pin);
        } else {
            ++pin;
        }
    }
    syncs.landed.notify_all();

    return whole;
}

// Joins the jobs that are done, or every job.
void
joinPenUpSyncJobs(TexturePaintPenUpSyncs& syncs,
                  bool all)
{
    std::list<TexturePaintPenUpSyncs::Job> joined;
    {
        std::lock_guard<std::mutex> lock(syncs.jobsMutex);
        for (std::list<TexturePaintPenUpSyncs::Job>::iterator it = syncs.jobs.begin(); it != syncs.jobs.end();) {
            const std::list<TexturePaintPenUpSyncs::Job>::iterator next = std::next(it);
            if (all || it->done.load()) {
                joined.splice(joined.end(), syncs.jobs, it);
            }
            it = next;
        }
    }
    for (TexturePaintPenUpSyncs::Job& job : joined) {
        job.thread.join();
        --gPenUpSyncJobs;
    }
}

// Stops the running jobs, and refuses those asked for under an earlier stop count.
void
stopPenUpSyncJobs(TexturePaintPenUpSyncs& syncs)
{
    std::lock_guard<std::mutex> lock(syncs.jobsMutex);
    ++syncs.stops;
    syncs.queued.notify_all();
}

// Counts a pen-up's paint as a running sync, so that no render takes the pages it publishes
// before their sync starts.
struct PenUpPainting {
    std::shared_ptr<TexturePaintPenUpSyncs> syncs;
    quint64 ticket = 0;

    explicit PenUpPainting(const std::shared_ptr<TexturePaintPenUpSyncs>& counted)
        : syncs(counted)
    {
        if (syncs) {
            std::lock_guard<std::mutex> lock(syncs->mutex);
            ticket = beginPenUpSyncLocked(*syncs, 0);
            gPaintingPenUp = true;
            gPenUpTicket = ticket;
        }
    }

    ~PenUpPainting()
    {
        if (syncs) {
            gPaintingPenUp = false;
            gPenUpTicket = 0;
            (void)endPenUpSync(*syncs, ticket);
        }
    }

    PenUpPainting(const PenUpPainting&) = delete;
    PenUpPainting& operator=(const PenUpPainting&) = delete;
};
} // namespace

namespace {
// A stopAt no session is: the tiles of every session, as those under a session yet to be made on top.
const RotoLayer*
aboveAllSessions()
{
    static const char tag = 0;

    return reinterpret_cast<const RotoLayer*>(&tag);
}
} // namespace

struct TexturePaintPrepareRequest {
    SceneRaster::ExplicitCamera camera;
    // The texture time.
    double time = 0.;
    ViewIdx view;
    // The open session a pen-down would paint on again; null when it would start one.
    RotoLayerPtr session;
    // USDTexturePaintDirect::belowKey of the session a pen-down would start.
    U64 belowKey = 0;
    bool depthOnly = false;
};

struct TexturePaintPrepare {
    std::mutex mutex;
    std::condition_variable wake;
    std::thread thread;
    // The stops under way: while any is, no thread starts and the running one ends at its next look.
    int stopping = 0;
    // From quitBackgroundWork() until the node is activated again: requests are refused.
    bool closed = false;
    bool pending = false;
    // From a request until its preparation ends, done or not, or is cancelled.
    bool active = false;
    TexturePaintPrepareRequest request;
    // Whether a view asked for a preparation since the node was made; a brush pick asks again through its camera.
    bool asked = false;
    // Bumped by every request, cancel and stop: the work of an older one stops.
    std::atomic<quint64> generation { 0 };
    std::atomic<bool> prepared { false };
    // Whether the last request waits for a view to show the prepared scene, and whether one did.
    std::atomic<bool> awaitsView { false };
    std::atomic<bool> shown { false };
    // Where the last preparation laid its resident tiles, and, once cancelled, when they go.
    std::weak_ptr<USDTexturePaintDirect> target;
    bool dropDue = false;
    std::chrono::steady_clock::time_point dropAt;
};

TexturePaintBase::TexturePaintBase(NodePtr node)
    : NativeEffectBase(node)
    , _tileEpoch(std::make_shared<std::atomic<std::uint64_t>>(0))
    , _prepare(new TexturePaintPrepare)
    , _penUpSyncs(std::make_shared<TexturePaintPenUpSyncs>())
    , _sessionRenders(0)
    , _bakeOwnerId(USDTexturePaintFileQueue::newId())
    , _pendingBakeOutputs(std::make_shared<std::atomic<int>>(0))
    , _cameraMenuRefreshPending(false)
    , _viewsSyncPending(false)
{
    _directStrokeCounts = std::make_shared<TexturePaintDirectStrokeCounts>();
    // paintThroughInputs() is not the derived node's while it is being constructed.
    for (int i = 0; i < kMaxPaintThroughInputs; ++i) {
        _cameraMenuRefresh[i].setRerun([this, i]() { return refreshPaintThroughCameraMenu(paintThroughInputs().first + i); });
    }
    std::lock_guard<std::mutex> lock(paintNodes().mutex);
    paintNodes().nodes.insert(this);
}

TexturePaintBase::~TexturePaintBase()
{
    {
        std::lock_guard<std::mutex> lock(paintNodes().mutex);
        paintNodes().nodes.erase(this);
    }
    stopPaintPrepare(true);
    // Before the thaw: a job rewrites the textures the store holds under this node's address.
    stopPenUpSyncJobs(*_penUpSyncs);
    joinPenUpSyncJobs(*_penUpSyncs, true);
    _directWake->frozenNode = nullptr;
    // The store compares the node's address, which a later node may take.
    if (const Node* frozen = _frozenNode.exchange(nullptr)) {
        LivePaintFeed::instance().setDrain(frozen, nullptr);
        (void)LiveTextureStore::instance().thaw(frozen);
    }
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

void
TexturePaintBase::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    initializeSourceKnobs(page);

    KnobChoicePtr tileResolution = createKnob<KnobChoice>(tr("Tile Resolution"));
    tileResolution->setName(kTexturePaintParamTileResolution);
    tileResolution->setHintToolTip(tr("The width and height of each UDIM tile of the texture set.").toStdString());
    tileResolution->populateChoices(resolutionOptions());
    tileResolution->setDefaultValue(kDefaultTileResolutionIndex);
    tileResolution->setAnimationEnabled(false);
    page->addKnob(tileResolution);
    _tileResolution = tileResolution;

    // 2K keeps a 1920x1080 view at or above one buffer pixel per screen pixel, so brush detail is
    // kept, while bounding the buffer's memory and the cost of projecting it into the tiles.
    KnobChoicePtr bufferResolution = createKnob<KnobChoice>(tr("Buffer Resolution"));
    bufferResolution->setName(kTexturePaintParamBufferResolution);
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
    textureMode->setName(kTexturePaintParamTextureMode);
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
    footprint->setName(kTexturePaintParamFootprint);
    footprint->setHintToolTip(tr("Where a dab painted straight into the texture lands. A session keeps the "
                                 "footprint it was started under.")
                                  .toStdString());
    footprint->populateChoices(footprintOptions());
    footprint->setDefaultValue((int)eFootprintSurface);
    footprint->setAnimationEnabled(false);
    page->addKnob(footprint);
    _footprint = footprint;

    KnobChoicePtr paintModel = createKnob<KnobChoice>(tr("Paint Model"));
    paintModel->setName(kTexturePaintParamPaintModel);
    paintModel->setHintToolTip(tr("How the strokes of a new session reach the texture: Direct, the default, lays "
                                  "every dab straight in the texels as it is painted; Buffer paints through the "
                                  "session camera and projects when the session closes. A session keeps the "
                                  "model it was started under; changing it closes the open session.")
                                   .toStdString());
    paintModel->populateChoices(paintModelOptions());
    paintModel->setDefaultValue((int)ePaintModelDirect);
    paintModel->setAnimationEnabled(false);
    page->addKnob(paintModel);
    _paintModel = paintModel;

    KnobChoicePtr outputMode = createKnob<KnobChoice>(tr("Output Mode"));
    outputMode->setName(kTexturePaintParamOutputMode);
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
    initializeBaseKnobs(page);

    KnobOutputFilePtr bakeOutputPath = createKnob<KnobOutputFile>(tr("Bake Output Path"));
    bakeOutputPath->setName(kTexturePaintParamBakeOutputPath);
    bakeOutputPath->setHintToolTip(tr("The files the painted texture is baked into, one per UDIM tile: the <UDIM> "
                                      "token stands for the tile number, and #### for the frame number when Texture Mode is "
                                      "Animated, which writes every frame of the project range. Baking freezes the "
                                      "sessions baked.")
                                       .toStdString());
    bakeOutputPath->setAnimationEnabled(false);
    page->addKnob(bakeOutputPath);
    _bakeOutputPath = bakeOutputPath;

    KnobButtonPtr bakeOutput = createKnob<KnobButton>(tr("Bake Output"));
    bakeOutput->setName(kTexturePaintParamBakeOutput);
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
    bakedOutput->setName(kTexturePaintParamBakedOutput);
    bakedOutput->setHintToolTip(tr("What the last Bake Output wrote: its count, purposes and UDIM tiles.").toStdString());
    bakedOutput->setAnimationEnabled(false);
    bakedOutput->setSecretByDefault(true);
    page->addKnob(bakedOutput);
    _bakedOutput = bakedOutput;

    KnobIntPtr bakeGeneration = createKnob<KnobInt>(tr("Bake Generation"));
    bakeGeneration->setName(kTexturePaintParamBakeGeneration);
    bakeGeneration->setHintToolTip(tr("How many bakes have landed. Each one changes it, so that the output refreshes.").toStdString());
    bakeGeneration->setAnimationEnabled(false);
    bakeGeneration->setSecretByDefault(true);
    bakeGeneration->setIsPersistent(false);
    page->addKnob(bakeGeneration);
    _bakeGeneration = bakeGeneration;

    KnobBoolPtr paintIdle = createKnob<KnobBool>(tr("Paint Idle"));
    paintIdle->setName(kTexturePaintParamPaintIdle);
    paintIdle->setHintToolTip(tr("On when no stroke, paint or bake is left to land.").toStdString());
    paintIdle->setAnimationEnabled(false);
    paintIdle->setSecretByDefault(true);
    paintIdle->setIsPersistent(false);
    paintIdle->setEvaluateOnChange(false);
    paintIdle->setDefaultValue(true);
    page->addKnob(paintIdle);
    _paintIdle = paintIdle;

    KnobBoolPtr paintSynced = createKnob<KnobBool>(tr("Paint Synced"));
    paintSynced->setName(kTexturePaintParamPaintSynced);
    paintSynced->setHintToolTip(tr("On when Paint Idle is, and the painted pages and stored textures hold every landed stroke.").toStdString());
    paintSynced->setAnimationEnabled(false);
    paintSynced->setSecretByDefault(true);
    paintSynced->setIsPersistent(false);
    paintSynced->setEvaluateOnChange(false);
    paintSynced->setDefaultValue(true);
    page->addKnob(paintSynced);
    _paintSynced = paintSynced;

    KnobBoolPtr paintPrepared = createKnob<KnobBool>(tr("Paint Prepared"));
    paintPrepared->setName(kTexturePaintParamPaintPrepared);
    paintPrepared->setHintToolTip(tr("On once what a paint tool over the Viewer asked the node to ready for a pen-down is ready.").toStdString());
    paintPrepared->setAnimationEnabled(false);
    paintPrepared->setSecretByDefault(true);
    paintPrepared->setIsPersistent(false);
    paintPrepared->setEvaluateOnChange(false);
    paintPrepared->setDefaultValue(false);
    page->addKnob(paintPrepared);
    _paintPrepared = paintPrepared;

    KnobIntPtr outputTile = createKnob<KnobInt>(tr("Output Tile"));
    outputTile->setName(kTexturePaintParamOutputTile);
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
    // The poll stops, and the preparations close, while the node is deleted, so an undo restarts them.
    QObject::connect(getNode().get(), &Node::activated, this, [this]() {
        reopenPaintPrepare();
        notePaintBusy();
    });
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
    for (int i = 0; i < paintThroughInputs().second; ++i) {
        _paintThrough[i] = PaintThrough::createKnobs(this, throughPage, getInputLabel(paintThroughInputs().first + i));
    }
} // TexturePaintBase::initializeKnobs

RotoPaintInteractPtr
TexturePaintBase::getPaintInteract() const
{
    return _paintInteract;
}

USDTexturePaintInteract*
TexturePaintBase::getViewInteract()
{
    if (!_viewInteract) {
        _viewInteract.reset(new USDTexturePaintInteract(this));
    }

    return _viewInteract.get();
}

void
TexturePaintBase::refreshExtraStateAfterTimeChanged(bool isPlayback,
                                                    double time)
{
    NativeEffectBase::refreshExtraStateAfterTimeChanged(isPlayback, time);
    if (_paintInteract) {
        _paintInteract->refreshAfterTimeChanged(time);
    }
    if (!isPlayback) {
        ++_directEdits;
        scheduleDirectCatchUp();
    }
}

void
TexturePaintBase::onCurveLayerCreated(const RotoLayerPtr& layer)
{
    if (!layer) {
        return;
    }
    const SceneRaster::ExplicitCamera defaults;

    KnobDoublePtr cameraToWorld = makeSessionKnob<KnobDouble>(layer, kTexturePaintSessionParamCameraToWorld, tr("Camera To World"), 16,
                                                              tr("The session camera's transform, row-major with the "
                                                                 "translation in the last row."));
    for (int i = 0; i < 16; ++i) {
        cameraToWorld->setDefaultValue(defaults.cameraToWorld[i], i);
    }

    KnobDoublePtr viewHeight = makeSessionKnob<KnobDouble>(layer, kTexturePaintSessionParamViewHeight, tr("View Height"), 1,
                                                           tr("The height of the view at unit distance for a "
                                                              "perspective camera, or in world units for an "
                                                              "orthographic one."));
    viewHeight->setDefaultValue(defaults.viewHeight);

    KnobDoublePtr aspect = makeSessionKnob<KnobDouble>(layer, kTexturePaintSessionParamAspect, tr("Aspect"), 1,
                                                       tr("The view's width over its height."));
    aspect->setDefaultValue(defaults.aspect);

    KnobBoolPtr orthographic = makeSessionKnob<KnobBool>(layer, kTexturePaintSessionParamOrthographic, tr("Orthographic"), 1,
                                                         tr("Whether the session camera is orthographic."));
    orthographic->setDefaultValue(defaults.orthographic);

    KnobDoublePtr nearClip = makeSessionKnob<KnobDouble>(layer, kTexturePaintSessionParamNearClip, tr("Near Clip"), 1,
                                                         tr("The session camera's near clipping distance."));
    nearClip->setDefaultValue(defaults.nearClip);

    KnobDoublePtr farClip = makeSessionKnob<KnobDouble>(layer, kTexturePaintSessionParamFarClip, tr("Far Clip"), 1,
                                                        tr("The session camera's far clipping distance."));
    farClip->setDefaultValue(defaults.farClip);

    KnobBoolPtr frozen = makeSessionKnob<KnobBool>(layer, kTexturePaintSessionParamFrozen, tr("Frozen"), 1,
                                                   tr("Whether the session's strokes are baked into the Bake Output "
                                                      "files and so no longer projected."));
    frozen->setDefaultValue(false);

    KnobChoicePtr footprint = makeSessionKnob<KnobChoice>(layer, kTexturePaintSessionParamFootprint, tr("Footprint"), 1,
                                                          tr("Where the session's dabs land in the texture."));
    footprint->populateChoices(footprintOptions());
    footprint->setDefaultValue((int)eFootprintSurface);

    KnobChoicePtr paintModel = makeSessionKnob<KnobChoice>(layer, kTexturePaintSessionParamPaintModel, tr("Paint Model"), 1,
                                                           tr("How the session's strokes reach the texture."));
    paintModel->populateChoices(paintModelOptions());
    paintModel->setDefaultValue((int)ePaintModelDirect);
} // TexturePaintBase::onCurveLayerCreated

void
TexturePaintBase::onEffectCreated(bool /*mayCreateFileDialog*/,
                                  const CreateNodeArgs& args)
{
    if (!args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization)) {
        // Named after the node, so that two texture paint nodes never bake over each other's files.
        const std::string name = getNode()->getScriptName_mt_safe();
        initializeBasePaths(name);
        KnobOutputFilePtr output = _bakeOutputPath.lock();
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
        std::vector<KnobOutputFilePtr> pathKnobs = getBasePathKnobs();
        pathKnobs.push_back(_bakeOutputPath.lock());
        for (const KnobOutputFilePtr& knob : pathKnobs) {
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
        std::vector<KnobStringPtr> records = getBaseRecordKnobs();
        records.push_back(_bakedOutput.lock());
        for (const KnobStringPtr& record : records) {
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
TexturePaintBase::onKnobsLoaded()
{
    refreshOutputModeLock();
    syncSessionViews();
    scheduleCameraMenuRefresh();
}

Route
TexturePaintBase::route(double /*time*/,
                        ViewIdx /*view*/)
{
    return getInput(meshInput()) ? Route::none() : Route::black();
}

ImageLayerDesc
TexturePaintBase::getPaintedPlane(double time,
                                  ViewIdx view) const
{
    std::vector<ResolvedLayer> resolved;

    if (getNode()->resolveLayerKnob(time, view, &resolved) && !resolved.empty() && (resolved.front().desc.getNumComponents() > 0)) {
        return resolved.front().desc;
    }

    return ImageLayerDesc::getRGBAComponents();
}

bool
TexturePaintBase::sessionHasStrokes(const RotoLayerPtr& session) const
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
TexturePaintBase::getOutputPlanes(double time,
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
TexturePaintBase::getComponentsNeededAndProduced(double time,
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
TexturePaintBase::getPreferredMetadataAt(double /*time*/,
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
TexturePaintBase::getPlanePurposes(double time,
                                   ViewIdx view) const
{
    std::vector<std::pair<std::string, std::string>> purposes;

    for (const ImageLayerDesc& plane : getOutputPlanes(time, view)) {
        if (plane.isColorLayer()) {
            purposes.push_back(std::make_pair(std::string("rgba"), std::string(kTexturePaintPurposeDiffuseColor)));
        } else {
            purposes.push_back(std::make_pair(plane.getLayerID(), plane.getLayerID()));
        }
    }

    return purposes;
}

ImageMetadata
TexturePaintBase::deriveOutputMetadata(double time,
                                       ViewIdx view)
{
    ImageMetadata metadata;

    for (const std::pair<std::string, std::string>& purpose : getPlanePurposes(time, view)) {
        metadata.setString(kTexturePaintMetadataPurposePrefix + purpose.first, purpose.second);
    }
    std::set<int> tiles;
    std::string error;
    if (getCoveredTiles(time, view, &tiles, &error) && !tiles.empty()) {
        metadata.setIntVector(kNatronMetadataKeyUdimTiles, std::vector<int>(tiles.begin(), tiles.end()));
    }

    return metadata;
}

bool
TexturePaintBase::getCoveredTiles(double time,
                                  ViewIdx view,
                                  std::set<int>* tiles,
                                  std::string* error)
{
    tiles->clear();
    time = getTextureTime(time);
    AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    const std::string primvar = getUvPrimvar();

    // The scene, the meshes the pattern matches in it and their UVs decide the tiles.
    ContentHasher hasher;
    const NodePtr input = getNode()->getInput(meshInput());
    hasher.appendU64(input ? input->getHashValue() : 0);
    for (const KnobIPtr& knob : getSourceKnobs()) {
        hasher.appendU64(knob ? knob->getContentHash() : 0);
    }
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

    std::shared_ptr<const PaintMeshSource> source;
    if (!openMeshSource(getInput(meshInput()), time, view, fps, getPrimPatternExpression(), primvar.empty() ? std::string("st") : primvar, &source, error)) {
        return false;
    }
    if (source && !source->coveredTiles(tiles, error)) {
        return false;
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
TexturePaintBase::getExtraContextReads() const
{
    RenderContextReadSet reads;

    reads.add(RenderContextName::udimTile());

    return reads;
}

bool
TexturePaintBase::dependsOnProjectFrameRange() const
{
    return getTextureMode() != eTextureModeAnimated;
}

int
TexturePaintBase::getRenderTile() const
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
TexturePaintBase::getRegionOfDefinition(U64 /*hash*/,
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

std::vector<KnobIPtr>
TexturePaintBase::getBakeKnobs() const
{
    const std::vector<KnobStringPtr> records = getBaseRecordKnobs();
    const std::vector<KnobOutputFilePtr> paths = getBasePathKnobs();
    std::vector<KnobIPtr> knobs;

    for (std::size_t i = 0; i < std::max(records.size(), paths.size()); ++i) {
        if (i < records.size()) {
            knobs.push_back(records[i]);
        }
        if (i < paths.size()) {
            knobs.push_back(paths[i]);
        }
    }
    knobs.push_back(_bakedOutput.lock());
    knobs.push_back(_bakeOutputPath.lock());

    return knobs;
}

U64
TexturePaintBase::getBakedFilesDigest() const
{
    const std::vector<KnobIPtr> bakeKnobs = getBakeKnobs();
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
    for (const std::vector<std::string>& files : { getBaseFiles(), getBakedOutputFiles() }) {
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
TexturePaintBase::getLaidSessions(const std::vector<RotoLayerPtr>* only,
                                  bool* narrowed,
                                  const RotoLayer* stopAt) const
{
    // Frozen sessions are in the Bake Output files; while those are the base they are not laid
    // over again.
    const bool skipFrozen = hasBakedOutput();
    const RotoLayerPtr uncomposed = getUncomposedSession(only);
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
        if ((session == uncomposed) || !sessionHasStrokes(session)) {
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
    if (narrowed && (stopAt == aboveAllSessions())) {
        *narrowed = true;
    }

    return laid;
}

void
TexturePaintBase::setOpenSession(const RotoLayerPtr& session)
{
    std::lock_guard<std::mutex> lock(_openSessionMutex);
    _openSession = session;
}

RotoLayerPtr
TexturePaintBase::getUncomposedSession(const std::vector<RotoLayerPtr>* only) const
{
    RotoLayerPtr session;
    {
        std::lock_guard<std::mutex> lock(_openSessionMutex);
        session = _openSession.lock();
    }
    if (!session || (getSessionPaintModel(session) != ePaintModelBuffer) || isSessionFrozen(session)) {
        return RotoLayerPtr();
    }
    // A bake of the open session names it.
    if (only && (std::find(only->begin(), only->end(), session) != only->end())) {
        return RotoLayerPtr();
    }

    return session;
}

std::vector<int>
TexturePaintBase::getPaintThroughInputsInUse(const RotoLayer* stopAt) const
{
    std::set<const RotoLayer*> under;
    for (const RotoLayerPtr& session : (stopAt ? getSessions() : std::list<RotoLayerPtr>())) {
        if (session.get() == stopAt) {
            break;
        }
        under.insert(session.get());
    }
    std::set<int> inputs;
    for (const std::pair<const RotoLayer*, int>& read : getPaintThroughReads()) {
        if (!stopAt || under.count(read.first)) {
            inputs.insert(read.second);
        }
    }

    return std::vector<int>(inputs.begin(), inputs.end());
}

std::set<std::pair<const RotoLayer*, int>>
TexturePaintBase::getPaintThroughReads() const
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
        const int input = sourceEntryToInput(source->getValue());
        if (input >= 0) {
            reads.insert(std::make_pair(session.get(), input));
        }
    }

    return reads;
}

bool
TexturePaintBase::isPaintThroughInput(int inputNb) const
{
    const std::pair<int, int> inputs = paintThroughInputs();

    return (inputNb >= inputs.first) && (inputNb < inputs.first + inputs.second);
}

int
TexturePaintBase::sourceEntryToInput(int entry) const
{
    const int inputNb = (entry >= 2) ? paintThroughInputs().first + entry - 2 : -1;

    return isPaintThroughInput(inputNb) ? inputNb : -1;
}

PaintThrough::Knobs
TexturePaintBase::getPaintThroughKnobs(int inputNb) const
{
    const int index = inputNb - paintThroughInputs().first;

    return ((index >= 0) && (index < paintThroughInputs().second)) ? _paintThrough[index] : PaintThrough::Knobs();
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
} // namespace

int
TexturePaintBase::getActivePaintThroughInput() const
{
    if (!_paintInteract || ((_paintInteract->selectedTool != eRotoToolReveal) && (_paintInteract->selectedTool != eRotoToolClone))) {
        return -1;
    }
    const KnobChoicePtr source = _paintInteract->sourceTypeChoice.lock();

    return source ? sourceEntryToInput(source->getValue()) : -1;
}

PaintThrough::Placement
TexturePaintBase::getPaintThroughPlacement(int inputNb,
                                           double time) const
{
    return getPaintThroughKnobs(inputNb).getPlacement(time);
}

void
TexturePaintBase::setPaintThroughPlacement(int inputNb,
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
TexturePaintBase::paintThroughPreviewNode(const void* owner,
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
        CreateNodeArgs args(throughViewPluginId(), NodeCollectionPtr());
        args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
        args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
        args.setProperty<bool>(kCreateNodeArgsPropTrustPluginID, true);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName,
                                      getNode()->getScriptName_mt_safe() + "_" + getInputLabel(inputNb) + "Preview");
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

bool
TexturePaintBase::configurePaintThroughPreview(const void* owner,
                                               int inputNb,
                                               const SceneRaster::ExplicitCamera& camera,
                                               double time)
{
    if (!isPaintThroughInput(inputNb)) {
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
    view->setPrimPattern(getPrimPatternExpression());
    view->setProjection(through.getProjection());
    view->setCameraPath(through.camera.getPath());
    view->setFitMode(through.getFitMode());
    view->setPlacement(through.getPlacement(time));
    view->endChanges();
    const NodePtr scene = getNode()->getInput(meshInput());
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
    connectThroughViewCamera(viewNode);

    return true;
}

bool
TexturePaintBase::renderPaintThroughPreview(const void* owner,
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
TexturePaintBase::getPreviewOpacity() const
{
    const KnobDoublePtr knob = _previewOpacity.lock();

    return knob ? knob->getValue() : 0.5;
}

U64
TexturePaintBase::getTileCacheKeyForTesting(double time) const
{
    return getTileCacheKey(time, ViewIdx(0));
}

U64
TexturePaintBase::getTileCacheKey(double time,
                                  ViewIdx view,
                                  const std::vector<RotoLayerPtr>* only,
                                  bool* narrowed,
                                  const RotoLayer* stopAt,
                                  bool readsUnderStopAtOnly) const
{
    ContentHasher hasher;
    bool narrower = false;
    const std::vector<RotoLayerPtr> laid = (only || stopAt) ? getLaidSessions(only, &narrower, stopAt) : std::vector<RotoLayerPtr>();
    const RotoLayerPtr uncomposed = getUncomposedSession(only);

    hasher.appendString(getPluginID());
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
    } else if (uncomposed) {
        // Blind to the open session, so that its strokes never change the key while the overlay
        // draws them.
        hasher.appendU64(context ? context->getContentHashWithout(uncomposed.get()) : 0);
        hasher.appendBool(false);
    } else {
        hasher.appendU64(context ? context->getContentHash() : 0);
    }
    std::vector<KnobIPtr> knobs = getSourceKnobs();
    knobs.insert(knobs.end(), {
                                  _tileResolution.lock(),
                                  _bufferResolution.lock(),
                                  _textureMode.lock(),
                                  _outputMode.lock(),
                                  getNode()->getLayerKnob(),
                              });
    for (const KnobIPtr& knob : knobs) {
        hasher.appendU64(knob ? knob->getContentHash() : 0);
    }
    const NodePtr input = getNode()->getInput(meshInput());
    hasher.appendU64(input ? input->getHashValue() : 0);
    const U64 baseHash = getBaseHash();
    if (baseHash) {
        hasher.appendU64(baseHash);
    }

    // A Bg input is read only by the strokes that name it as their Source, so only those tiles change with it.
    for (const int inputNb : getPaintThroughInputsInUse(readsUnderStopAtOnly ? stopAt : nullptr)) {
        const NodePtr bg = getNode()->getInput(inputNb);
        hasher.appendI64(inputNb);
        hasher.appendU64(bg ? bg->getHashValue() : 0);
        const PaintThrough::Knobs through = getPaintThroughKnobs(inputNb);
        const KnobIPtr throughKnobs[] = {
            through.projection.lock(),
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
        // The sessions from stopAt up lay nothing under it, so a pen-down's new session keeps the key
        // a preparation took before it was made.
        if (session.get() == stopAt) {
            break;
        }
        if (session == uncomposed) {
            continue;
        }
        hasher.appendBool(isSessionFrozen(session));
        hasher.appendI64((int)getSessionPaintModel(session));
        hasher.appendI64((int)getSessionFootprint(session));
    }

    for (const KnobIPtr& knob : getBakeKnobs()) {
        hasher.appendU64(knob ? knob->getContentHash() : 0);
    }
    hasher.appendU64(getBakedFilesDigest());

    if (narrowed) {
        *narrowed = narrower;
    }

    return hasher.finalize();
}

bool
TexturePaintBase::getBakeOutputPattern(std::string* pattern,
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
TexturePaintBase::hasBakedOutput() const
{
    KnobStringPtr knob = _bakedOutput.lock();
    std::vector<std::string> purposes;
    std::vector<int> tiles;

    parseBakeRecord(knob ? knob->getValue() : std::string(), &purposes, &tiles);

    return !purposes.empty() && !tiles.empty();
}

bool
TexturePaintBase::isBakedOutputPaintOnly() const
{
    KnobStringPtr knob = _bakedOutput.lock();
    std::vector<std::string> purposes;
    std::vector<int> tiles;
    bool paintOnly = false;

    parseBakeRecord(knob ? knob->getValue() : std::string(), &purposes, &tiles, 0, &paintOnly);

    return paintOnly && !purposes.empty() && !tiles.empty();
}

bool
TexturePaintBase::checkOutputModeMatchesBake(std::string* error) const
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
TexturePaintBase::refreshOutputModeLock()
{
    KnobChoicePtr knob = _outputMode.lock();

    if (knob) {
        knob->setAllDimensionsEnabled(!hasBakedOutput());
    }
}

std::string
TexturePaintBase::getBakedOutputPath(const std::string& purpose,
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
TexturePaintBase::getBakedOutputFiles() const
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

std::vector<int>
TexturePaintBase::getBakedOutputTiles() const
{
    KnobStringPtr knob = _bakedOutput.lock();
    std::vector<std::string> purposes;
    std::vector<int> tiles;

    parseBakeRecord(knob ? knob->getValue() : std::string(), &purposes, &tiles);

    return tiles;
}

std::string
TexturePaintBase::getViewBasePath(const std::string& purpose,
                                  int tile,
                                  double time) const
{
    const std::string output = getBakedOutputPath(purpose, tile, time, true);

    return output.empty() ? getBasePath(purpose, tile, time) : output;
}

namespace {
// How long a node whose tile directory could not be claimed waits before trying again.
const std::chrono::seconds kTileClaimRetry(30);
}

bool
TexturePaintBase::getTileDirectory(std::string* directory,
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

struct TexturePaintBase::BakeOutputRun {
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
TexturePaintBase::prepareBakeOutput(double time,
                                    ViewIdx view,
                                    BakeOutputRun* run,
                                    std::string* error)
{
    if (!getBakeOutputPattern(&run->pattern, error) || !checkOutputModeMatchesBake(error)) {
        return false;
    }
    run->paintOnly = getOutputMode() == eOutputModePaintOnly;
    run->time = getTextureTime(time);
    run->view = view;
    getBakeFrames(&run->firstFrame, &run->lastFrame);
    run->undoFiles = std::make_shared<BakeOutputFiles>();
    run->undoFiles->owner = _bakeOwnerId;
    // Before the bake runs, so that its thread reads the identity without the file queue's.
    run->undoFiles->bake = USDTexturePaintFileQueue::newId();
    // A group's renaming reaches no onScriptNameChanged() of the nodes in it.
    USDTexturePaintFileQueue::setOwnerName(_bakeOwnerId, getNode()->getFullyQualifiedName());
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

void
TexturePaintBase::snapshotBakeOutput(BakeOutputRun* run,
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
TexturePaintBase::isBakeOutputSnapshotCurrent(const BakeOutputRun& run) const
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
TexturePaintBase::runBakeOutput(BakeOutputRun& run,
                                const BakeControl& control,
                                std::string* error)
{
    // What it bakes reads the pages, which lack a landed stroke until its pen-up sync lands.
    if (!awaitPaintSync(control.cancelled)) {
        error->clear();

        return false;
    }
    // A bake that does not finish leaves the files as they were, and the tiles composed over the
    // files it wrote meanwhile are not used again. Its rollback follows its last file step on the
    // USDTexturePaintFileQueue, even when a cancelled wait left that step to run later.
    struct RollBack {
        std::shared_ptr<TexturePaintBase::BakeOutputFiles> files;
        std::shared_ptr<std::atomic<std::uint64_t>> epoch;
        std::weak_ptr<TexturePaintBase> node;
        std::function<bool()> cancelled;
        bool armed;
        ~RollBack()
        {
            if (armed && files) {
                (void)USDTexturePaintFileQueue::wait(TexturePaintBase::enqueueBakeOutputRollback(files, epoch, node), cancelled);
            }
        }
    } rollBack = { run.undoFiles, _tileEpoch, weakSelf(), control.cancelled, true };
    const PXR_NS::TfToken stName(run.primvar.empty() ? std::string("st") : run.primvar);
    std::shared_ptr<const PaintMeshSource> source;
    if (!openMeshSource(run.input, run.time, run.view, run.fps, run.expression, stName.GetString(), &source, error)) {
        return false;
    }
    if (!source) {
        *error = tr("There is no input scene to bake the painted texture of.").toStdString();

        return false;
    }
    const std::vector<PXR_NS::SdfPath>& meshes = source->targets();
    std::set<int> tiles;
    if (!source->coveredTiles(&tiles, error)) {
        return false;
    }
    if (tiles.empty()) {
        *error = tr("Prim Pattern matches no mesh with the primvar %1 to bake the painted texture of.").arg(QString::fromStdString(stName.GetString())).toStdString();

        return false;
    }
    source->prepareLiveTextures(run.time);
    const bool animated = getTextureMode() == eTextureModeAnimated;
    const double steps = (double)tiles.size() * (double)(run.lastFrame - run.firstFrame + 1);
    double stepsDone = 0.;
    std::set<std::string> swept;
    // The scene of the frame an Animated Paint Only bake composes the Bake Inputs base over.
    std::shared_ptr<const PaintMeshSource> frameSource;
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
                    if (animated && (!frameSource || (frameSceneTime != frameTime))) {
                        // The meshes matched at the bake's time, read at the frame's.
                        std::shared_ptr<const PaintMeshSource> opened;
                        frameSource.reset();
                        if (!openMeshSource(run.input, frameTime, run.view, run.fps, run.expression, std::string(), &opened, error)) {
                            return false;
                        }
                        if (!opened) {
                            *error = tr("There is no input scene to bake the painted texture of.").toStdString();

                            return false;
                        }
                        frameSource = opened->withTargets(meshes, stName);
                        frameSceneTime = frameTime;
                    }
                    USDTexturePaintCache::TileArgs baseArgs;
                    baseArgs.source = animated ? frameSource : source;
                    baseArgs.udimTile = tile;
                    baseArgs.size = run.size;
                    baseArgs.constantBase = hasConstantBase();
                    std::string baseWarning;
                    if (!prepareBase(tile, frameTime, run.view, control.cancelled, &baseWarning, error)) {
                        return false;
                    }
                    baseArgs.basePath = getBasePath(purpose.toStdString(), tile, frameTime);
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
        found.known = TexturePaintBase::processStartTime((long)::getpid(), &found.started);

        return found;
    }();

    return process;
}
} // namespace

const std::string&
TexturePaintBase::bakeProcessSpace()
{
    static const std::string empty;

    return bakeProcess().known ? bakeProcess().space : empty;
}

bool
TexturePaintBase::processStartTime(long pid,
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
TexturePaintBase::bakeTempPath(const std::string& path,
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
TexturePaintBase::removeStaleBakeTemps(const std::string& directory)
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
TexturePaintBase::writeBakeTarget(const BakeOutputRun& run,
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
TexturePaintBase::applyBakeOutput(BakeOutputRun& run,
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
TexturePaintBase::writeBakeOutput(double time,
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
} // TexturePaintBase::writeBakeOutput

void
TexturePaintBase::restoreBakeOutputState(const BakeOutputState& state)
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
TexturePaintBase::reapplyBakeOutputState(const BakeOutputState& state)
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
TexturePaintBase::syncStrokeLifetimes()
{
    const RotoCurveContextPtr context = getNode()->getCurveContext();

    if (context) {
        context->setIgnoreItemLifetimes(getTextureMode() != eTextureModeAnimated);
    }
}

UndoCommandPtr
TexturePaintBase::bakeOutput(double time,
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
evictBakeTargets(const TexturePaintBase::BakeOutputFiles& files)
{
    std::vector<std::string> paths;

    for (const TexturePaintBase::BakeOutputFiles::Entry& entry : files.entries) {
        paths.push_back(entry.target);
    }
    OiioReadSupport::evictHeaders(paths);
}
} // namespace

TexturePaintBase::BakeOutputFiles::FileIdentity
TexturePaintBase::BakeOutputFiles::FileIdentity::of(const std::string& path)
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
TexturePaintBase::backUpBakeTarget(BakeOutputFiles* files,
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
TexturePaintBase::markBakeTargetWritten(BakeOutputFiles* files,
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
TexturePaintBase::sealBakeOutputFiles(BakeOutputFiles* files)
{
    for (BakeOutputFiles::Entry& entry : files->entries) {
        if (entry.wrote) {
            entry.written = BakeOutputFiles::FileIdentity::of(entry.target);
        }
    }
    files->undone = false;
}

void
TexturePaintBase::rollBackBakeOutputFiles(BakeOutputFiles* files,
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
TexturePaintBase::settleBakeOutputFiles(const BakeOutputFiles& files)
{
    USDTexturePaintFileQueue::settle(files.bake);
}

namespace {
void
reportKeptOriginals(const std::weak_ptr<TexturePaintBase>& node,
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
        const std::shared_ptr<TexturePaintBase> self = node.lock();
        if (self) {
            self->setPersistentMessage(eMessageTypeWarning, message.toStdString());
        } }, Qt::QueuedConnection);
}

// A stroke's undo would leave those pages painted, which the user must know before relying on it.
void
reportIncompleteJournal(const std::weak_ptr<TexturePaintBase>& node,
                        const std::string& reason)
{
    const QString message = QCoreApplication::translate("USDTexturePaint", "Undoing the last stroke may not take all of it off: %1.").arg(QString::fromStdString(reason));
    if (appPTR) {
        appPTR->writeToErrorLog_mt_safe(QString::fromUtf8("USDTexturePaint"), QDateTime::currentDateTime(), message);
    }
    QCoreApplication* app = QCoreApplication::instance();
    if (!app || node.expired()) {
        return;
    }
    QMetaObject::invokeMethod(app, [node, message]() {
        const std::shared_ptr<TexturePaintBase> self = node.lock();
        if (self) {
            self->setPersistentMessage(eMessageTypeWarning, message.toStdString());
        } }, Qt::QueuedConnection);
}
} // namespace

USDTexturePaintFileTicket
TexturePaintBase::enqueueBakeOutputRollback(const std::shared_ptr<BakeOutputFiles>& files,
                                            const std::shared_ptr<std::atomic<std::uint64_t>>& epoch,
                                            const std::weak_ptr<TexturePaintBase>& node)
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
            reportKeptOriginals(shuttingDown ? std::weak_ptr<TexturePaintBase>() : node, kept);
        }
    });
}

bool
TexturePaintBase::swapBakeOutputFiles(BakeOutputFiles* files,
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
TexturePaintBase::discardBakeOutputFiles(const BakeOutputFiles& files)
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
} // namespace

void
TexturePaintBase::setFailReverseSwapsForTesting(bool fail)
{
    failReverseSwapsForTesting() = fail;
}

bool
TexturePaintBase::enqueueBakeOutputSwap(const std::shared_ptr<BakeOutputFiles>& files,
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
        std::weak_ptr<TexturePaintBase> node;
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
                    const std::weak_ptr<TexturePaintBase> weak = node;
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
                            const std::shared_ptr<TexturePaintBase> self = weak.lock();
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
                                message = swapped ? TexturePaintBase::tr("An undo of Bake Output stopped after moving its files, which could not be moved back (%1).") : TexturePaintBase::tr("A redo of Bake Output stopped after moving its files, which could not be moved back (%1).");
                            } else if (swapped) {
                                message = TexturePaintBase::tr("An undo of Bake Output stopped after moving its files, which could not be moved back (%1): the bake stays undone, as its files are.");
                            } else {
                                message = TexturePaintBase::tr("A redo of Bake Output stopped after moving its files, which could not be moved back (%1): the bake stays redone, as its files are.");
                            }
                            self->setPersistentMessage(eMessageTypeError, message.arg(QString::fromStdString(failure)).toStdString()); }, Qt::QueuedConnection);
                    });
                }
            }
            --*pending;
        }
    };
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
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
            const std::shared_ptr<TexturePaintBase> self = weak.lock();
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
        const std::shared_ptr<TexturePaintBase> self = weak.lock();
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
    notePaintBusy();
    if (!getBaker()->enqueue(bake)) {
        setPersistentMessage(eMessageTypeError, tr("The files of the bake could not be swapped: the node no longer bakes.").toStdString());

        return false;
    }

    return true;
}

void
TexturePaintBase::enqueueBakeOutputDiscard(const std::shared_ptr<BakeOutputFiles>& files)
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
} // namespace

void
TexturePaintBase::removeUnusedTiles(const std::string& directory)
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
TexturePaintBase::ensureTiles(double time,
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
    const EffectInstancePtr input = getInput(meshInput());
    if (input && !input->producesSceneData() && input->producesGeometryData()) {
        GeoDetailConstPtr detail;
        std::string ignored;
        (void)input->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, view), &detail, &ignored);
    } else if (input) {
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

        ++_tileBuildCalls;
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
} // TexturePaintBase::ensureTiles

namespace {
bool
hasEraserStroke(const RotoLayer& layer)
{
    for (const RotoItemPtr& item : layer.getItems_mt_safe()) {
        if (const RotoLayerPtr child = std::dynamic_pointer_cast<RotoLayer>(item)) {
            if (hasEraserStroke(*child)) {
                return true;
            }
        } else if (const RotoStrokeItemPtr stroke = std::dynamic_pointer_cast<RotoStrokeItem>(item)) {
            if (stroke->getBrushType() == eRotoStrokeTypeEraser) {
                return true;
            }
        }
    }

    return false;
}
} // namespace

bool
TexturePaintBase::buildTiles(double time,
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
    std::string baseWarning;
    if (!paintOnly && getBakedOutputPath(kTexturePaintPurposeDiffuseColor, tile, time).empty()) {
        if (!prepareBase(tile, time, view, cancelled, &baseWarning, error)) {
            return false;
        }
        // The views were set up before this first wrote the base they show.
        scheduleSessionViewsSync();
    }

    // A base file deleted or unreadable since the bake is an error rather than the constant
    // colour, which would paint over a look other than the one painted against.
    std::vector<std::string> basePaths;
    QStringList resampled;
    for (const ImageLayerDesc& plane : planes) {
        const std::string purpose = planePurpose(plane);
        const std::string output = getBakedOutputPath(purpose, tile, time);
        const std::string basePath = (output.empty() && !paintOnly) ? getBasePath(purpose, tile, time) : output;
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

    EffectInstancePtr input = getInput(meshInput());
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    const std::string primvar = getUvPrimvar();
    USDTexturePaintCache::TileArgs args;
    if (!openMeshSource(input, time, view, fps, getPrimPatternExpression(), primvar.empty() ? std::string("st") : primvar, &args.source, error)) {
        return false;
    }
    args.udimTile = tile;
    args.size = size;
    args.paintOnly = paintOnly;
    args.constantBase = hasConstantBase();
    args.cancelled = cancelled;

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
                entry.erases = hasEraserStroke(*layer);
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
            QStringList selfOverlapping;
            for (const USDTexturePaintCache::MeshPair& pair : overlaps) {
                if (pair.first == pair.second) {
                    selfOverlapping.push_back(QString::fromUtf8(pair.first.GetString().c_str()));
                } else {
                    pairs.push_back(tr("%1 and %2").arg(QString::fromUtf8(pair.first.GetString().c_str()), QString::fromUtf8(pair.second.GetString().c_str())));
                }
            }
            QStringList lines;
            if (!pairs.isEmpty()) {
                lines.push_back(tr("The UV layouts of these meshes overlap in tile %1, so their paint lands on each other: %2.")
                                    .arg(tile)
                                    .arg(pairs.join(QString::fromUtf8("; "))));
            }
            if (!selfOverlapping.isEmpty()) {
                lines.push_back(tr("Faces of these meshes share texels in tile %1, so paint on one face shows on every face sharing them; give them a non-overlapping UV layout to paint them apart: %2.")
                                    .arg(tile)
                                    .arg(selfOverlapping.join(QString::fromUtf8("; "))));
            }
            if (!resampled.isEmpty()) {
                lines.push_back(tr("Baked inputs of another size than the Tile Resolution, %1, are resampled to it: %2.")
                                    .arg(size)
                                    .arg(resampled.join(QString::fromUtf8("; "))));
            }
            if (!baseWarning.empty()) {
                lines.push_back(QString::fromStdString(baseWarning));
            }
            *note = lines.join(QLatin1Char('\n')).toStdString();
        }
        if (!USDTexturePaintCache::writeTile(path, size, rgba, *note, error)) {
            return false;
        }
    }

    return true;
} // TexturePaintBase::buildTiles

StatusEnum
TexturePaintBase::render(const RenderActionArgs& args)
{
    ++_renderCalls;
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
} // TexturePaintBase::render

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

    // Their resident pages already count in PaintMemory as pages; this bounds what they hold
    // resident and spilled together, so the spill files of undo cannot outgrow the paint budget.
    std::size_t budget() const
    {
        return PaintMemory::limitBytes();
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
} // namespace

// The tiles under a Direct paint resident on its device, and their claims on the GPU texture budget.
struct DirectResidents {
    // The budget owner the claims are made under, one path per tile below it.
    std::string owner;
    std::mutex mutex;
    // The tiles whose every row is on the device, by tile, with the identity they were uploaded with.
    std::map<int, std::uint64_t> identities;
    std::uint64_t bytes = 0;

    std::string tileOwner(int tile) const { return owner + "/" + std::to_string(tile); }

    void forget()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            identities.clear();
            bytes = 0;
        }
        StormTextureBudget::budget().release(StormTextureBudget::kPaintResidentScope, owner);
    }

    ~DirectResidents() { StormTextureBudget::budget().release(StormTextureBudget::kPaintResidentScope, owner); }
};

/*
 * The pen strokes of each item counted so far, and those of them counted on the GPU and not since as
 * fallbacks. Held by the node rather than by a paint's laid strokes: a pass cancelled or failing
 * after it took a stroke off, a replay, or a paint state dropped and made again lays the stroke anew,
 * and its pen strokes must not count again.
 */
struct TexturePaintDirectStrokeCounts {
    struct Item {
        std::weak_ptr<RotoDrawableItem> weak;
        std::size_t subStrokes = 0;
        std::size_t gpuSubStrokes = 0;
    };

    std::mutex mutex;
    std::map<const RotoDrawableItem*, Item> items;
    std::size_t pruneAt = 64;

    // Under mutex.
    Item& of(const RotoDrawableItem* item,
             const std::weak_ptr<RotoDrawableItem>& weak)
    {
        std::map<const RotoDrawableItem*, Item>::iterator it = items.find(item);
        if (it != items.end()) {
            // An expired entry was an item deleted since, whose address this one took.
            if (it->second.weak.expired()) {
                it->second = Item();
                it->second.weak = weak;
            }

            return it->second;
        }
        if (items.size() >= pruneAt) {
            for (it = items.begin(); it != items.end();) {
                if (it->second.weak.expired()) {
                    it = items.erase(it);
                } else {
                    ++it;
                }
            }
            pruneAt = std::max<std::size_t>(64, items.size() * 2);
        }
        Item& entry = items[item];
        entry.weak = weak;

        return entry;
    }
};

// The Base at another frame than the texture's, over the meshes' layout at that frame.
struct USDTexturePaintFrameBase {
    // Declared first: coverage reads it, and pages' fill holds coverage.
    PaintMeshIndex index;
    std::shared_ptr<const TexelSplat::Coverage> coverage;
    std::unique_ptr<TexelPages> pages;
};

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
        // Whether only the settled part of the live stroke is laid, its last segment waiting for the pen.
        bool partial = false;

        // What of live's work the stats hold already.
        struct Counted {
            std::uint64_t deviceNs = 0;
            std::uint64_t dabsWalked = 0;
            TexelSplat::DeviceStats device;
        };
        Counted counted;

        // Counts each pen stroke of the item once in strokes, by the backend that first laid it, unless
        // strokes is null, and adds the GPU time live spent since the last count. Each pen-down of a
        // multi-stroke item is a stroke of its own, all of them laid by one live stroke.
        void countDevice(std::size_t subStrokes,
                         TexturePaintDirectStrokeCounts* strokes)
        {
            PaintPhaseCounters& counters = paintPhaseCounters();
            counters.gpuDabNs += (quint64)(live->deviceNs() - counted.deviceNs);
            counted.deviceNs = live->deviceNs();
            counters.dabsWalked += (quint64)(live->dabsWalked() - counted.dabsWalked);
            counted.dabsWalked = live->dabsWalked();
            const TexelSplat::DeviceStats& device = live->deviceStats();
            counters.gpuDabDeviceNs += (quint64)(device.submitWaitNs - counted.device.submitWaitNs);
            counters.gpuDabHostNs += (quint64)(device.hostNs - counted.device.hostNs);
            counters.gpuDabSubmits += (quint64)(device.submits - counted.device.submits);
            counters.gpuDabLays += (quint64)(device.lays - counted.device.lays);
            counters.bandDecodes += (quint64)(device.bandDecodes - counted.device.bandDecodes);
            counters.pagesRead += (quint64)(device.pagesRead - counted.device.pagesRead);
            counters.pagesUploaded += (quint64)(device.pagesUploaded - counted.device.pagesUploaded);
            counters.pagesReadBack += (quint64)(device.pagesReadBack - counted.device.pagesReadBack);
            counters.composeAroundPagesRead += (quint64)(device.composeAroundPagesRead - counted.device.composeAroundPagesRead);
            counters.pagesFromResident += (quint64)(device.pagesFromResident - counted.device.pagesFromResident);
            counters.sourcePagesPrefetched += (quint64)(device.sourcePagesPrefetched - counted.device.sourcePagesPrefetched);
            counters.sourcePrefetchHits += (quint64)(device.sourcePrefetchHits - counted.device.sourcePrefetchHits);
            counters.sourcePagesRead += (quint64)(device.sourcePagesRead - counted.device.sourcePagesRead);
            counters.surfaceChunks += (quint64)(device.surfaceChunks - counted.device.surfaceChunks);
            counters.dabsPlanned += (quint64)(device.dabs - counted.device.dabs);
            counters.dabMisses += (quint64)(device.dabMisses - counted.device.dabMisses);
            counters.dabsWithoutPages += (quint64)(device.dabsWithoutPages - counted.device.dabsWithoutPages);
            counters.emptyBatches += (quint64)(device.emptyBatches - counted.device.emptyBatches);
            counted.device = device;
            if (!strokes || (live->backend() == TexelSplat::eBackendNone)) {
                return;
            }
            std::lock_guard<std::mutex> counting(strokes->mutex);
            TexturePaintDirectStrokeCounts::Item& itemCounted = strokes->of(item, weak);
            const quint64 fresh = (subStrokes > itemCounted.subStrokes) ? (quint64)(subStrokes - itemCounted.subStrokes) : 0;
            itemCounted.subStrokes = std::max(itemCounted.subStrokes, subStrokes);
            const std::string& fallback = live->fallbackReason();
            if (live->backend() == TexelSplat::eBackendGpu) {
                counters.gpuDabStrokes += fresh;
                itemCounted.gpuSubStrokes += (std::size_t)fresh;
            } else if (!fallback.empty()) {
                // The CPU lays again every pen stroke the device had laid, so each of those falls back too.
                const quint64 fallbacks = fresh + (quint64)itemCounted.gpuSubStrokes;
                itemCounted.gpuSubStrokes = 0;
                if (fallbacks > 0) {
                    std::lock_guard<std::mutex> lock(counters.fallbacksMutex);
                    counters.gpuDabFallbacks[fallback] += fallbacks;
                }
            }
        }
    };

    // The painted pages as they were for the strokes whose hash is strokes; what renders read.
    struct Published {
        U64 strokes = 0;
        // False while the stroke being drawn lacks its last segment.
        bool complete = true;
        // Pages lack a stroke whose paint a pen-up sync has not landed yet.
        bool syncing = false;
        TexelPages::Painted pages;
        std::vector<std::string> warnings;

        bool holds(U64 hash) const
        {
            return complete && !syncing && (strokes == hash);
        }
    };

    U64 key = 0;
    const RotoLayer* session = nullptr;
    double time = 0.;
    ViewIdx view;
    int size = 0;
    ImageLayerDesc plane;
    // Held by the one writer of everything below but the published pages: the baker.
    std::mutex mutex;
    // The index, bases and pages are open; prepared also binds the session's camera and footprint.
    bool basePrepared = false;
    bool prepared = false;
    // What the tiles under the session are keyed by, for a preparation opened before its session was made.
    U64 belowKey = 0;
    std::shared_ptr<DirectResidents> residents;
    PaintMeshIndex index;
    // Keeps the meshes, depth map and surface map on the GPU from one stroke to the next.
    std::shared_ptr<TexelSplat::DeviceCache> device = std::make_shared<TexelSplat::DeviceCache>();
    // Whether the last hand-off composed a fill band, so read the pages around the paint.
    bool composeAround = true;
    // The LivePaintFeed::HandOff of the last hand-off.
    std::atomic<int> handOff { 0 };
    // steady_clock ns when the paint laying now began reading its stroke, and of the last paint that
    // handed its dabs off: the hand-off's LivePaintFeed::Delivery::laidFromNs.
    std::atomic<quint64> paintFromNs { 0 };
    std::atomic<quint64> laidFromNs { 0 };
    // The LivePaintFeed finalSequence of the stroke's last hand-off, for its pen-up sync; zero for none.
    std::atomic<uint64_t> finalSequence { 0 };
    // The windows the last hand-off composed in, whose pages around are read.
    std::map<std::pair<int, int>, std::array<int, 4>> composeWindows;
    std::shared_ptr<const TexelSplat::Coverage> coverage;
    SceneRaster::ExplicitCamera camera;
    TexelSplat::FootprintEnum footprint = TexelSplat::eFootprintSurface;
    // What Eraser restores, and Reveal and Clone from the background read: the base the tiles are
    // composed over, under the paint of every session laid.
    std::unique_ptr<TexelPages> base;
    // The bases at the other frames Clone strokes from the base read, by frame: only those read.
    std::map<double, std::unique_ptr<USDTexturePaintFrameBase>> frameBases;
    // The tiles whose base holds bit for bit what their file holds while no session is under this one.
    std::set<int> exactBaseTiles;
    // The tiles of the sessions under this one, as is every page's start.
    std::unique_ptr<TexelPages> below;
    std::unique_ptr<TexelPages> pages;
    // The pages' fills read these from the painting threads.
    std::mutex belowMutex;
    std::map<int, std::string> belowPaths;
    std::set<int> missing;
    std::vector<std::shared_ptr<void>> leases;
    std::vector<Laid> laid;
    // False for a render's private replay, which lays again strokes the baker already counted.
    bool countsStrokes = true;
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
    // Under publishMutex. The pages the frozen textures were last rewritten from, and the freeze
    // they were rewritten under: TexturePaintBase::rewriteFrozenTextures().
    TexelPages::Painted rewrittenFrom;
    quint64 rewrittenFreeze = 0;
    // Under publishMutex. The pages the GPU handed the viewports since the freeze, which the pen-up
    // sync rewrites whatever the pages hold of them by then: an undo meanwhile takes paint off
    // that only the viewports' textures show.
    std::set<TexelPages::PageKey> deviceComposed;
    // Renders that found the published pages stale replay the strokes one at a time.
    std::mutex replayMutex;
    // The pen-up syncs of the pages, and what the stored textures are owed once they land; under
    // publishMutex.
    std::vector<TexelSplat::PageSyncPtr> syncs;
    bool rewriteOwed = false;
    // The freezes, by store generation, whose textures the owed rewrite completes.
    std::set<U64> rewriteGenerations;
    TexelPages::Painted rewriteFrom;
    std::set<TexelPages::PageKey> rewriteHanded;
    // A pen-up sync failed: the pages lack its stroke until every stroke is laid again.
    std::atomic<bool> replayOwed { false };

    bool syncingLocked() const
    {
        for (const TexelSplat::PageSyncPtr& sync : syncs) {
            if (!sync->landed()) {
                return true;
            }
        }

        return false;
    }

    bool isSyncing()
    {
        std::lock_guard<std::mutex> lock(publishMutex);

        return syncingLocked();
    }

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
        while (!published || !published->holds(strokes)) {
            if ((cancelled && cancelled()) || (std::chrono::steady_clock::now() >= until)) {
                break;
            }
            publishedChanged.wait_for(lock, std::chrono::milliseconds(20));
        }

        return published;
    }
};

namespace {
// The Direct sessions whose texels a node keeps, so that a few frames or views each keep theirs.
const std::size_t kDirectPaintsKept = 4;
const std::chrono::milliseconds kDirectLandInterval(100);
// How often an in-stroke paint waiting for the pen looks at what no request wakes it for: a cancel,
// a stop, the stroke's thaw or another bake waiting on the baker.
const std::chrono::milliseconds kDirectAskPoll(2);
const int kPaintIdlePollMs = 50;
// How long a render that must show a session's strokes as they are waits for the baker to catch up
// before painting them itself.
const std::chrono::milliseconds kDirectCatchUpWait(2000);
const char* const kDirectTileNotReady = "The tile under the session is not built yet.";

// Whether a tile file composed over the file at path alone holds the very texels path reads as at
// size: tile files are size * size half floats, so any other format rounds and any other size filters.
bool
tileKeepsBase(const std::string& path,
              int size)
{
    std::string error;
    const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(path, &error, FilePin::eDisk);

    if (!header || header->subimages.empty()) {
        return false;
    }
    const OIIO::ImageSpec& spec = header->subimages.front();
    if ((spec.format != OIIO::TypeDesc::HALF) || !spec.channelformats.empty() || (spec.nchannels > 4)) {
        return false;
    }
    const RectI window = OiioReadSupport::dataWindowOf(spec);

    return (window.width() == size) && (window.height() == size);
}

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

// Whether key is a page of plane 0 within a tile of size texels.
bool
isColourPage(const TexelPages::PageKey& key,
             int size)
{
    return (key.plane == 0) && (key.px * TexelPages::kPageSize < size) && (key.py * TexelPages::kPageSize < size);
}

// The pages of plane 0 that differ between two publishes.
std::set<TexelPages::PageKey>
changedPages(const TexelPages::Painted& before,
             const TexelPages::Painted& after,
             int size)
{
    std::set<TexelPages::PageKey> keys;
    const auto add = [&keys, size](const TexelPages::PageKey& key) {
        if (isColourPage(key, size)) {
            keys.insert(key);
        }
    };
    const auto addRow = [&add](const std::shared_ptr<const TexelPages::PageRow>& row) {
        if (!row) {
            return;
        }
        for (const std::pair<const TexelPages::PageKey, TexelPages::PagePtr>& page : *row) {
            add(page.first);
        }
    };
    const TexelPages::PaintedRows none;
    const TexelPages::PaintedRows& from = before ? *before : none;
    const TexelPages::PaintedRows& to = after ? *after : none;

    for (const std::pair<const TexelPages::PageKey, std::shared_ptr<const TexelPages::PageRow>>& row : to) {
        const TexelPages::PaintedRows::const_iterator old = from.find(row.first);
        if ((old == from.end()) || !old->second || !row.second) {
            addRow(row.second);
            if (old != from.end()) {
                addRow(old->second);
            }
            continue;
        }
        // Rows and pages are shared until written, so what no paint wrote is the same pointer.
        if (old->second == row.second) {
            continue;
        }
        for (const std::pair<const TexelPages::PageKey, TexelPages::PagePtr>& page : *row.second) {
            const TexelPages::PageRow::const_iterator was = old->second->find(page.first);
            if ((was == old->second->end()) || (was->second != page.second)) {
                add(page.first);
            }
        }
        for (const std::pair<const TexelPages::PageKey, TexelPages::PagePtr>& page : *old->second) {
            if (row.second->find(page.first) == row.second->end()) {
                add(page.first);
            }
        }
    }
    for (const std::pair<const TexelPages::PageKey, std::shared_ptr<const TexelPages::PageRow>>& row : from) {
        if (to.find(row.first) == to.end()) {
            addRow(row.second);
        }
    }

    return keys;
} // changedPages

/**
 * The texels of keys by tile: a rectangle for each run of pages along a row of pages, so that a
 * stroke across a tile rewrites only what it crossed rather than the box around it.
 **/
std::map<int, std::vector<RectI>>
pageRuns(const std::set<TexelPages::PageKey>& keys,
         int size)
{
    // PageKey orders by tile, then row, then column, so a run's pages come one after the other.
    std::map<int, std::vector<RectI>> changed;
    const TexelPages::PageKey* runStart = nullptr;
    const TexelPages::PageKey* runEnd = nullptr;
    const auto close = [&changed, &runStart, &runEnd, size]() {
        if (!runStart) {
            return;
        }
        const int y1 = runStart->py * TexelPages::kPageSize;
        changed[runStart->tile].push_back(RectI(runStart->px * TexelPages::kPageSize, y1, std::min(size, (runEnd->px + 1) * TexelPages::kPageSize), std::min(size, y1 + TexelPages::kPageSize)));
        runStart = nullptr;
    };
    for (const TexelPages::PageKey& key : keys) {
        if (runStart && ((key.tile != runEnd->tile) || (key.py != runEnd->py) || (key.px != runEnd->px + 1))) {
            close();
        }
        if (!runStart) {
            runStart = &key;
        }
        runEnd = &key;
    }
    close();

    return changed;
} // pageRuns

// The published page at key, null when the publish holds none there.
TexelPages::PagePtr
publishedPage(const USDTexturePaintDirect::Published& published,
              const TexelPages::PageKey& key)
{
    if (!published.pages) {
        return TexelPages::PagePtr();
    }
    TexelPages::PageKey rowKey = key;
    rowKey.px = 0;
    const TexelPages::PaintedRows::const_iterator row = published.pages->find(rowKey);
    if ((row == published.pages->end()) || !row->second) {
        return TexelPages::PagePtr();
    }
    const TexelPages::PageRow::const_iterator page = row->second->find(key);

    return (page == row->second->end()) ? TexelPages::PagePtr() : page->second;
}

// A viewport's view of a texture of node's: what LivePaintFeed hands it texels for.
LivePaintFeed::Target
feedTarget(const LiveTextureTarget& target)
{
    LivePaintFeed::Target into;
    into.uri = target.uri;
    into.layer = target.layer;
    into.width = target.width;
    into.height = target.height;
    into.window = target.window;

    return into;
}

#ifdef NATRON_HAVE_GPU
/**
 * Hands the colour texels the GPU laid into direct's pages since the last hand-off, composed on the
 * device as the node renders them, to the viewports showing node's frozen textures, and notes the
 * pages for the pen-up sync. The textures of a tile are composed alike: those not premultiplied as
 * the first is, or with another window, wait for the pen-up sync. The stroke's last hand-off, last,
 * replaces a delivery a viewport has yet to take rather than waiting for it.
 **/
void
handOffDevicePaint(USDTexturePaintDirect& direct,
                   const Node* node,
                   int untiledTile,
                   gpu::GpuTexelPaint& paint,
                   bool last)
{
    PhaseTimer phase(paintPhaseCounters().handOffNs);
    const auto note = [&direct, last](int reason) {
        direct.handOff = reason;
        if (last) {
            paintPhaseCounters().finalHandOff = reason;
        }
    };
    const std::vector<gpu::GpuTexelPaint::PageKey> dirty = paint.dirtyPages();
    // A publish the viewports deferred is owed to them even when nothing new was laid.
    if (dirty.empty() && !LivePaintFeed::instance().owes(node)) {
        note(TexturePaintBase::eHandOffNoDirtyPages);

        return;
    }
    std::set<int> tiles;
    {
        std::lock_guard<std::mutex> lock(direct.publishMutex);
        for (const gpu::GpuTexelPaint::PageKey& key : dirty) {
            direct.deviceComposed.insert(TexelSplatDevice::pageKey(key));
        }
        // A viewport that joined meanwhile is owed the pages of the stroke's other tiles too.
        for (const TexelPages::PageKey& key : direct.deviceComposed) {
            tiles.insert(key.tile);
        }
    }
    const std::string colour = ImageLayerDesc::getRGBAComponents().getLayerID();
    LivePaintFeed::Targets targets;
    gpu::GpuTexelPaint::Compose request;
    bool first = true;
    for (int tile : tiles) {
        for (const LiveTextureTarget& target : LiveTextureStore::instance().getFrozenTargets(node, direct.time, tile, tile == untiledTile)) {
            if (!target.sourceLayer.empty() && (target.sourceLayer != colour)) {
                continue;
            }
            if (first) {
                request.premultiplied = target.premultiplied;
                first = false;
            } else if (target.premultiplied != request.premultiplied) {
                continue;
            }
            const std::array<int, 4> window = { target.window.x1, target.window.y1, target.window.x2, target.window.y2 };
            const std::pair<std::map<std::pair<int, int>, std::array<int, 4>>::iterator, bool> windowed = request.windows.emplace(std::make_pair(tile, 0), window);
            if (windowed.first->second != window) {
                continue;
            }
            targets[std::make_pair(tile, 0)].push_back(feedTarget(target));
        }
    }
    direct.composeAround = !targets.empty() && !request.premultiplied;
    direct.composeWindows = request.windows;
    if (targets.empty()) {
        note(TexturePaintBase::eHandOffNoTargets);

        return;
    }
    TexelPages* const pages = direct.pages.get();
    request.below = [pages](std::span<const gpu::GpuTexelPaint::PageKey> keys,
                            float* data,
                            std::string* error) {
        const int threads = appPTR ? std::max(1, appPTR->getNCPUsAvailableForEffect()) : 1;
        const TexelSplatDevice::ReadPage read = [pages](const TexelPages::PageKey& key, TexelPages::PageData* page, std::string* why) {
            return pages->read(key, page, why);
        };

        return TexelSplatDevice::readRows(keys, data, threads, nullptr, read, error);
    };
    // A failed hand-off leaves the pages owed to the viewports, and the pen-up sync rewrites them.
    LivePaintFeed::HandOff handOff = LivePaintFeed::HandOff::none;
    uint64_t finalSequence = 0;
    if (!dirty.empty()) {
        direct.laidFromNs = direct.paintFromNs.load();
    }
    const gpu::GpuStatus published = LivePaintFeed::instance().publish(node, paint, request, targets, nullptr, last, &handOff, &finalSequence, direct.laidFromNs.load());
    int reason = TexturePaintBase::eHandOffNoSubscriber;
    if (!published.ok()) {
        reason = TexturePaintBase::eHandOffFailed;
    } else if (handOff == LivePaintFeed::HandOff::composed) {
        reason = TexturePaintBase::eHandOffComposed;
    } else if (handOff == LivePaintFeed::HandOff::deferred) {
        reason = TexturePaintBase::eHandOffDeferred;
    } else if (handOff == LivePaintFeed::HandOff::skipped) {
        reason = TexturePaintBase::eHandOffLagging;
    }
    note(reason);
    if (last) {
        direct.finalSequence = (reason == TexturePaintBase::eHandOffComposed) ? finalSequence : 0;
    }
    if (last && (reason == TexturePaintBase::eHandOffComposed)) {
        paintPhaseCounters().finalDeliveryPublishedAtNs = steadyNowNs();
        if (finalSequence) {
            paintPhaseCounters().finalDeliverySequence = finalSequence;
        }
    } else if (!last && (reason == TexturePaintBase::eHandOffComposed)) {
        paintPhaseCounters().nonFinalHandOffAtNs = steadyNowNs();
    }
} // handOffDevicePaint
#endif // NATRON_HAVE_GPU

/**
 * What item paints at time, as the buffer model's stroke render reads it. False when it draws
 * nothing. With settledOnly, only the part of a stroke still being drawn that no further point
 * reshapes, so that the live stroke's dabs only ever grow.
 **/
bool
directStrokeOf(const RotoDrawableItem& item,
               double time,
               const bool channels[4],
               bool settledOnly,
               TexelSplat::Stroke* stroke)
{
    const RotoStrokeItem* strokeItem = dynamic_cast<const RotoStrokeItem*>(&item);

    if (!strokeItem || !RotoStrokeDabs::readBrushParams(&item, time, 0, &stroke->brush)) {
        return false;
    }
    strokeItem->evaluateSharedStroke(0, time, &stroke->sharedPoints, nullptr, settledOnly);
    if (stroke->sharedPoints.empty()) {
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
} // namespace

namespace {
// Fills base pages from the tiles' base files, else from colours, else with transparent black.
TexelPages::BaseFill
directBaseFill(const std::map<int, std::string>& basePaths,
               const TexelPages::BaseFill& colours,
               int size)
{
    return [basePaths, colours, size](int tile, int plane, const RectI& texels, float* rgba, std::string* fillError) -> bool {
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
}
} // namespace

TexelPages*
TexturePaintBase::getDirectFrameBase(USDTexturePaintDirect& direct,
                                     double frame,
                                     const std::function<bool()>& cancelled,
                                     std::string* error)
{
    error->clear();
    if ((frame == direct.time) || !direct.coverage) {
        return direct.base.get();
    }
    const std::map<double, std::unique_ptr<USDTexturePaintFrameBase>>::const_iterator known = direct.frameBases.find(frame);
    if (known != direct.frameBases.end()) {
        return known->second->pages.get();
    }
    // The meshes, their UVs and their colours may all differ at frame: its Base is laid out over
    // them as they are there, never over the texture's frame's layout.
    const AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    const std::string primvar = getUvPrimvar();
    std::shared_ptr<const PaintMeshSource> source;
    if (!openMeshSource(getInput(meshInput()), frame, direct.view, fps, getPrimPatternExpression(), primvar.empty() ? std::string("st") : primvar, &source, error)) {
        return nullptr;
    }
    std::unique_ptr<USDTexturePaintFrameBase> frameBase(new USDTexturePaintFrameBase);
    std::vector<PXR_NS::SdfPath> meshes;
    if (source) {
        PaintMeshIndex::Key key;
        key.sceneHash = source->hash();
        key.stName = source->stName();
        key.time = source->time();
        key.meshes = source->targets();
        meshes = key.meshes;
        if (!meshes.empty()) {
            if (!frameBase->index.buildFromSource(*source, key, 0, error)) {
                return nullptr;
            }
            frameBase->coverage = std::make_shared<TexelSplat::Coverage>(frameBase->index, direct.size);
        }
    }
    const bool paintOnly = getOutputMode() == eOutputModePaintOnly;
    const std::string purpose = planePurpose(direct.plane);
    std::map<int, std::string> basePaths;
    TexelPages::BaseFill colours;
    if (frameBase->coverage) {
        for (int tile : frameBase->coverage->tiles()) {
            if (cancelled && cancelled()) {
                return nullptr;
            }
            const std::string output = getBakedOutputPath(purpose, tile, frame);
            std::string baseWarning;
            if (output.empty() && !paintOnly && !prepareFrameBase(tile, frame, direct.view, cancelled, &baseWarning, error)) {
                return nullptr;
            }
            const std::string path = (output.empty() && !paintOnly) ? getFrameBasePath(purpose, tile, frame) : output;
            if (!path.empty()) {
                basePaths[tile] = path;
            }
        }
        if (!paintOnly && direct.plane.isColorLayer() && hasConstantBase()) {
            std::vector<PXR_NS::GfVec3f> meshColours;
            for (std::size_t i = 0; i < meshes.size(); ++i) {
                meshColours.push_back(source->constantBase(i));
            }
            colours = TexelSplat::meshColourBase(frameBase->coverage, meshColours);
        }
    }
    frameBase->pages.reset(new TexelPages(direct.size, directBaseFill(basePaths, colours, direct.size)));
    TexelPages* const pages = frameBase->pages.get();
    direct.frameBases[frame] = std::move(frameBase);

    return pages;
}

bool
TexturePaintBase::setDirectPaintThrough(USDTexturePaintDirect& direct,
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
    const int inputNb = source ? sourceEntryToInput(source->getValue()) : -1;
    if (inputNb < 0) {
        return true;
    }
    const PaintThrough::Knobs knobs = getPaintThroughKnobs(inputNb);
    const PaintThrough::ProjectionEnum mode = knobs.getProjection();
    // Direct paint reads the strokes at the texture's time alone, but a paint-through source keeps
    // the frame the stroke was painted at, as the buffer's TimeOffset and FrameHold nodes do.
    const double frame = strokeSourceFrame(item, direct.time);

    stroke->cloneFromBase = false;
    strokeSourceTransform(item, direct.time, stroke->sourceTransform);
    const double identity[9] = { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
    // The buffer transforms the projected plate in paint space, so a moved source reads in paint
    // space too; an unmoved one reads at the texel's own world point, which sees round occluders.
    stroke->throughScreen = (mode == PaintThrough::eProjectionViewport) || !std::equal(identity, identity + 9, stroke->sourceTransform);

    const NodePtr input = getNode()->getInput(inputNb);
    if (!input) {
        stroke->through = emptyThroughSampler();

        return true;
    }
    const PaintThrough::FitModeEnum fit = knobs.getFitMode();
    const std::string cameraPath = knobs.camera.getPath();
    const NodePtr scene = getNode()->getInput(cameraInput());
    ContentHasher hasher;
    hasher.appendI64(inputNb);
    hasher.appendU64(input->getHashValue());
    hasher.appendDouble(frame);
    hasher.appendI64((int)mode);
    if (mode == PaintThrough::eProjectionCamera) {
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
    if (mode == PaintThrough::eProjectionCamera) {
        const AppInstancePtr app = getApp();
        const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
        std::shared_ptr<const PaintMeshSource> opened;
        std::string sceneError;
        std::string unresolved;
        bool resolved = openMeshSource(getInput(meshInput()), frame, direct.view, fps, std::string(), std::string(), &opened, &sceneError) && opened;
        const PXR_NS::UsdStageRefPtr stage = resolved ? opened->cameraStage() : PXR_NS::UsdStageRefPtr();
        resolved = resolved && stage;
        if (resolved) {
            std::string path = cameraPath;
            if (path.empty()) {
                const std::vector<PXR_NS::SdfPath> cameras = HydraRender::cameraPaths(stage);
                path = cameras.empty() ? std::string() : cameras.front().GetString();
            }
            if (path.empty()) {
                resolved = false;
                unresolved = tr("The scene has no camera to project through.").toStdString();
            } else {
                resolved = projector.resolve(stage, path, opened->time(), region.width() / region.height(), fit, &unresolved);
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
    if (mode == PaintThrough::eProjectionViewport) {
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
} // TexturePaintBase::setDirectPaintThrough

bool
TexturePaintBase::prepareDirectPaint(USDTexturePaintDirect& direct,
                                     const RotoLayerPtr& session,
                                     const std::function<bool()>& cancelled,
                                     std::string* error)
{
    if (session) {
        (void)getSessionCamera(session, &direct.camera);
        direct.footprint = (getSessionFootprint(session) == eFootprintView) ? TexelSplat::eFootprintView : TexelSplat::eFootprintSurface;
    }
    if (direct.basePrepared) {
        return true;
    }
    const AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    const std::string primvar = getUvPrimvar();
    std::shared_ptr<const PaintMeshSource> source;

    if (!openMeshSource(getInput(meshInput()), direct.time, direct.view, fps, getPrimPatternExpression(), primvar.empty() ? std::string("st") : primvar, &source, error)) {
        return false;
    }
    if (!source) {
        return true;
    }
    PaintMeshIndex::Key key;
    key.sceneHash = source->hash();
    key.stName = source->stName();
    key.time = source->time();
    key.meshes = source->targets();
    if (key.meshes.empty()) {
        return true;
    }
    if (!direct.index.buildFromSource(*source, key, 0, error)) {
        return false;
    }
    direct.coverage = std::make_shared<TexelSplat::Coverage>(direct.index, direct.size);

    // The base buildTiles() composes over: the baked output, else the baked input unless Paint
    // Only, else the meshes' own colour on the colour plane.
    const bool paintOnly = getOutputMode() == eOutputModePaintOnly;
    const std::string purpose = planePurpose(direct.plane);
    std::map<int, std::string> basePaths;
    for (int tile : direct.coverage->tiles()) {
        const std::string output = getBakedOutputPath(purpose, tile, direct.time);
        std::string baseWarning;
        if (output.empty() && !paintOnly && !prepareBase(tile, direct.time, direct.view, cancelled, &baseWarning, error)) {
            return false;
        }
        const std::string path = (output.empty() && !paintOnly) ? getBasePath(purpose, tile, direct.time) : output;
        if (!path.empty()) {
            basePaths[tile] = path;
        }
    }
    TexelPages::BaseFill colours;
    if (!paintOnly && direct.plane.isColorLayer() && hasConstantBase()) {
        std::vector<PXR_NS::GfVec3f> meshColours;
        for (std::size_t i = 0; i < key.meshes.size(); ++i) {
            meshColours.push_back(source->constantBase(i));
        }
        colours = TexelSplat::meshColourBase(direct.coverage, meshColours);
    }
    const int size = direct.size;
    direct.exactBaseTiles.clear();
    for (int tile : direct.coverage->tiles()) {
        const std::map<int, std::string>::const_iterator it = basePaths.find(tile);
        // The meshes' colours are full floats, which the tile files round.
        if ((it != basePaths.end()) ? tileKeepsBase(it->second, size) : !colours) {
            direct.exactBaseTiles.insert(tile);
        }
    }
    const TexelPages::BaseFill baseFill = directBaseFill(basePaths, colours, size);
    direct.frameBases.clear();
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
    direct.basePrepared = true;

    return true;
} // TexturePaintBase::prepareDirectPaint

U64
TexturePaintBase::getDirectStrokes(const RotoLayerPtr& session,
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
TexturePaintBase::getPreparedBelowKey(const RotoLayer* stopAt,
                                      double textureTime,
                                      ViewIdx view) const
{
    const ImageLayerDesc painted = getPaintedPlane(textureTime, view);
    ContentHasher hasher;

    // A Direct paint's key holds the Bg inputs its own session reads, but the tiles under it do not
    // depend on them, and a preparation took this before the session, and its Reveal, were made.
    hasher.appendU64(getTileCacheKey(textureTime, view, nullptr, nullptr, stopAt, true));
    hasher.appendDouble(textureTime);
    hasher.appendI64(view.value());
    hasher.appendI64(getTileResolution());
    hasher.appendString(painted.isColorLayer() ? std::string(kNatronColorLayerID) : painted.getLayerID());

    return hasher.finalize();
}

U64
TexturePaintBase::getDirectPaintKey(const RotoLayerPtr& session,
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
TexturePaintBase::findDirectPaint(const RotoLayerPtr& session,
                                  const std::vector<RotoLayerPtr>* only,
                                  double time,
                                  ViewIdx view)
{
    const ImageLayerDesc painted = getPaintedPlane(time, view);
    const U64 key = getDirectPaintKey(session, only, time, view);

    bool preparedWaiting = false;
    if (!only) {
        std::lock_guard<std::mutex> lock(_directMutex);
        preparedWaiting = _preparedDirect != nullptr;
    }
    const U64 belowKey = preparedWaiting ? getPreparedBelowKey(session.get(), time, view) : 0;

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
        if (!direct && preparedWaiting && _preparedDirect) {
            countReason(&PaintPhaseCounters::prepareAdoptions, (_preparedDirect->belowKey == belowKey) ? "adopted" : "key differs");
        }
        if (!direct && preparedWaiting && _preparedDirect && (_preparedDirect->belowKey == belowKey)) {
            // A session made since the preparation, on top of the sessions it prepared over.
            direct.swap(_preparedDirect);
            direct->key = key;
            direct->session = session.get();
            _directPaints.push_front(direct);
            while (_directPaints.size() > kDirectPaintsKept) {
                dropped.push_back(_directPaints.back());
                _directPaints.pop_back();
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
TexturePaintBase::paintDirect(USDTexturePaintDirect& direct,
                              const RotoLayerPtr& session,
                              const std::vector<RotoLayerPtr>* only,
                              bool keepLive,
                              const std::function<bool()>& cancelled,
                              const U64* unlessPast,
                              std::string* error,
                              bool holdPenUp)
{
    PhaseTimer phase(paintPhaseCounters().paintDirectNs);
    std::vector<RotoDrawableItemPtr> items;
    std::vector<U64> hashes;
    U64 strokes = 0;
    {
        PhaseTimer evaluate(paintPhaseCounters().evaluateNs);
        strokes = getDirectStrokes(session, &items, &hashes);
    }

    std::lock_guard<std::mutex> lock(direct.mutex);
    if (!direct.prepared) {
        if (!prepareDirectPaint(direct, session, cancelled, error)) {
            return false;
        }
        direct.prepared = true;
    }
    if (!reconcileDirectPaint(direct, session, only, items, hashes, keepLive, cancelled, error, holdPenUp)) {
        return false;
    }
    std::shared_ptr<USDTexturePaintDirect::Published> published = std::make_shared<USDTexturePaintDirect::Published>();
    published->strokes = strokes;
    published->complete = direct.laid.empty() || !direct.laid.back().partial;
    for (const USDTexturePaintDirect::Laid& entry : direct.laid) {
        if (!entry.throughWarning.empty() && (std::find(published->warnings.begin(), published->warnings.end(), entry.throughWarning) == published->warnings.end())) {
            published->warnings.push_back(entry.throughWarning);
        }
    }
    // The pages are taken once the syncs are seen, under the lock a landed sync republishes
    // under, so that no publish both lacks a sync's pages and claims it landed.
    std::lock_guard<std::mutex> publishing(direct.publishMutex);
    if (unlessPast && (direct.publishes != *unlessPast)) {
        return true;
    }
    published->syncing = direct.syncingLocked();
    if (direct.pages) {
        published->pages = direct.pages->sharePainted();
    }
    direct.published = published;
    ++direct.publishes;
    direct.publishedChanged.notify_all();

    return true;
}

bool
TexturePaintBase::reconcileDirectPaint(USDTexturePaintDirect& direct,
                                       const RotoLayerPtr& session,
                                       const std::vector<RotoLayerPtr>* only,
                                       const std::vector<RotoDrawableItemPtr>& items,
                                       const std::vector<U64>& hashes,
                                       bool keepLive,
                                       const std::function<bool()>& cancelled,
                                       std::string* error,
                                       bool holdPenUp)
{
    if (!direct.pages) {
        return true;
    }
    bool syncLost = direct.replayOwed.exchange(false);
    {
        std::lock_guard<std::mutex> lock(direct.publishMutex);
        std::vector<TexelSplat::PageSyncPtr> owed;
        for (const TexelSplat::PageSyncPtr& sync : direct.syncs) {
            if (sync->failed()) {
                syncLost = true;
            } else if (!sync->landed()) {
                owed.push_back(sync);
            }
        }
        direct.syncs.swap(owed);
    }
    // What is taken off is put back over pages a sync still owed would write after it.
    const auto landOwed = [&direct, &cancelled, &syncLost]() -> bool {
        std::string syncError;
        if (TexelSplat::landSyncs(direct.pages.get(), cancelled, &syncError)) {
            return true;
        }
        syncLost = syncLost || !syncError.empty();

        return !syncError.empty();
    };
    const auto settle = [this](USDTexturePaintDirect::Laid& entry) {
        if (!entry.live) {
            return;
        }
        std::string incomplete;
        entry.journal = std::make_shared<DirectJournal>(entry.live->takeJournal(&incomplete));
        if (!incomplete.empty()) {
            reportIncompleteJournal(weakSelf(), incomplete);
        }
        entry.live.reset();
        DirectJournal::account(entry.journal);
    };

    std::size_t prefix = 0;
    while ((prefix < direct.laid.size()) && (prefix < items.size()) && (direct.laid[prefix].item == items[prefix].get()) && !direct.laid[prefix].weak.expired() && !direct.laid[prefix].partial && (direct.laid[prefix].hash == hashes[prefix])) {
        ++prefix;
    }
    // The stroke being painted carries on from what it laid, whatever changed in it.
    const bool carry = !syncLost && (prefix + 1 == direct.laid.size()) && (prefix < items.size()) && direct.laid[prefix].live && (direct.laid[prefix].item == items[prefix].get()) && !direct.laid[prefix].weak.expired();
    bool replay = syncLost;
    std::vector<TexelPages::PageKey> restored;
    while (!replay && (direct.laid.size() > prefix + (carry ? 1 : 0))) {
        if (!landOwed()) {
            error->clear();

            return false;
        }
        if (syncLost) {
            replay = true;
            break;
        }
        USDTexturePaintDirect::Laid& last = direct.laid.back();
        settle(last);
        std::vector<TexelPages::Snapshot> journal;
        std::string restoreError;
        if (!last.journal || !last.journal->take(&journal) || !direct.pages->restore(journal, &restoreError)) {
            replay = true;
            break;
        }
        for (const TexelPages::Snapshot& snapshot : journal) {
            restored.push_back(snapshot.key);
        }
        direct.laid.pop_back();
    }
    if (replay) {
        // A sync landing after the clear would write its stroke back; a failed one writes nothing.
        if (!landOwed()) {
            error->clear();

            return false;
        }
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
    context.device = direct.device;
    if (const std::shared_ptr<DirectResidents> residents = direct.residents) {
        context.residentBase = [residents](int tile, int plane, std::uint64_t* identity) {
            if (plane != 0) {
                return false;
            }
            std::lock_guard<std::mutex> lock(residents->mutex);
            const std::map<int, std::uint64_t>::const_iterator it = residents->identities.find(tile);
            if (it == residents->identities.end()) {
                return false;
            }
            *identity = it->second;

            return true;
        };
    }
    std::function<bool(int tile, int plane, std::uint64_t* identity)> residentUnpaintedBase;
    if (context.residentBase && !only && getLaidSessions(nullptr, nullptr, session.get()).empty()) {
        residentUnpaintedBase = [&direct, resident = context.residentBase](int tile, int plane, std::uint64_t* identity) {
            return direct.exactBaseTiles.count(tile) && resident(tile, plane, identity);
        };
    }
#ifdef NATRON_HAVE_GPU
    /*
     * While a frozen stroke is drawn, what the GPU lays of its colour stays there, handed straight to
     * the viewports showing the frozen textures; the pages take it once, when the stroke is painted
     * whole at pen-up, and rewriteFrozenTextures() then brings the textures up to date from them.
     */
    const Node* const frozenNode = _frozenNode.load();
    const bool handOff = (keepLive || holdPenUp) && frozenNode && _strokeFrozen.load() && direct.plane.isColorLayer();
    std::function<void(gpu::GpuTexelPaint&)> laidOnDevice;
    if (handOff) {
        const KnobIntPtr outputTile = _outputTile.lock();
        const int untiledTile = outputTile ? outputTile->getValue() : 1001;
        USDTexturePaintDirect* const owner = &direct;
        laidOnDevice = [owner, frozenNode, untiledTile, holdPenUp](gpu::GpuTexelPaint& paint) {
            handOffDevicePaint(*owner, frozenNode, untiledTile, paint, holdPenUp);
        };
        context.releasingDevice = [frozenNode]() {
            LivePaintFeed::instance().dropNode(frozenNode);
        };
    }
#endif
    if (replay) {
        TexelSplat::forgetDevicePages(context);
    } else if (!restored.empty()) {
        // What was taken off reaches the frozen textures from the GPU, as a stroke's paint does.
        TexelSplat::Context undone = context;
#ifdef NATRON_HAVE_GPU
        if (frozenNode && _strokeFrozen.load() && direct.plane.isColorLayer()) {
            const KnobIntPtr outputTile = _outputTile.lock();
            const int untiledTile = outputTile ? outputTile->getValue() : 1001;
            USDTexturePaintDirect* const owner = &direct;
            undone.laidOnDevice = [owner, frozenNode, untiledTile](gpu::GpuTexelPaint& paint) {
                handOffDevicePaint(*owner, frozenNode, untiledTile, paint, false);
            };
            undone.releasingDevice = [frozenNode]() {
                LivePaintFeed::instance().dropNode(frozenNode);
            };
        }
#endif
        std::string deviceError;
        if (TexelSplat::restoreOnDevice(undone, restored, &deviceError)) {
            ++_directDeviceUndos;
        }
    }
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
        const bool settledOnly = keepLive && (i + 1 == items.size());
#ifdef NATRON_HAVE_GPU
        context.holdOnDevice = handOff && (i + 1 == items.size());
        context.composeAround = context.holdOnDevice && direct.composeAround;
        context.composeWindows = direct.composeWindows;
        context.laidOnDevice = context.holdOnDevice ? laidOnDevice : nullptr;
#endif
        TexelSplat::Stroke stroke;
        bool drawn = false;
        {
            PhaseTimer evaluate(paintPhaseCounters().evaluateNs);
            drawn = directStrokeOf(*items[i], direct.time, channels, settledOnly, &stroke);
        }
        if (drawn) {
            if (!setDirectPaintThrough(direct, *items[i], cancelled, &stroke, &entry.throughWarning, error)) {
                return false;
            }
            if ((stroke.type == eRotoStrokeTypeClone) && stroke.cloneFromBase) {
                TexelPages* frameBase = getDirectFrameBase(direct, strokeSourceFrame(*items[i], direct.time), cancelled, error);
                if (!frameBase && (!error->empty() || (cancelled && cancelled()))) {
                    return false;
                }
                stroke.cloneBase = (frameBase != direct.base.get()) ? frameBase : nullptr;
            }
            context.base = direct.base.get();
            // The resident tiles are uploaded from belowPaths, the tiles of the sessions under this
            // one. base reads other files, whose texels are the same only where nothing is laid
            // over them and no rounding or filtering came between.
            context.residentBaseOfBase = residentUnpaintedBase;
            const std::size_t dabsBefore = entry.live->dabCount();
            const int restartsBefore = entry.live->restarts();
            for (std::size_t attempt = 0;; ++attempt) {
                std::string paintError;
                // A stroke that fails keeps its hash stale, so that the next reconcile carries on with it.
                const bool painted = entry.live->paint(context, stroke, &paintError);
                entry.countDevice(stroke.subStrokeCount(), direct.countsStrokes ? _directStrokeCounts.get() : nullptr);
                if (painted) {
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
            const std::size_t dabsAfter = entry.live->dabCount();
            const int restartsAfter = entry.live->restarts();
            _directLiveRestarts += (quint64)(restartsAfter - restartsBefore);
            const bool fromStart = (restartsAfter != restartsBefore) || (dabsAfter < dabsBefore);
            _directDabsLaid += (quint64)(fromStart ? dabsAfter : dabsAfter - dabsBefore);
        } else {
            if (!landOwed()) {
                error->clear();

                return false;
            }
            if (syncLost) {
                direct.replayOwed = true;
            }
            // It draws nothing now: what it laid before comes off.
            std::string incomplete;
            std::vector<TexelPages::Snapshot> journal = entry.live->takeJournal(&incomplete);
            if (!incomplete.empty()) {
                reportIncompleteJournal(weakSelf(), incomplete);
            }
            if (!direct.pages->restore(journal, error)) {
                return false;
            }
            std::vector<TexelPages::PageKey> keys;
            for (const TexelPages::Snapshot& snapshot : journal) {
                keys.push_back(snapshot.key);
            }
            TexelSplat::Context undone = context;
            undone.laidOnDevice = nullptr;
            std::string deviceError;
            (void)TexelSplat::restoreOnDevice(undone, keys, &deviceError);
            entry.live.reset(new TexelSplat::LiveStroke);
            entry.counted = USDTexturePaintDirect::Laid::Counted();
            entry.throughWarning.clear();
        }
        entry.hash = hashes[i];
        entry.partial = settledOnly;
        // The last stroke stays live past pen-up: with multi-stroke, the next pen-down adds to the
        // same item, which then carries on from its dabs instead of being laid again whole.
        if (i + 1 < items.size()) {
            settle(entry);
        }
    }
#ifdef NATRON_HAVE_GPU
    if (holdPenUp && handOff && !direct.laid.empty() && direct.laid.back().live) {
        TexelSplat::PageSyncPtr sync;
        {
            PhaseTimer held(paintPhaseCounters().syncHeldNs);
            sync = direct.laid.back().live->syncHeld();
        }
        if (!sync) {
            // What the GPU could not hand over is laid again from the start, without it if it was lost.
            direct.replayOwed = true;

            return reconcileDirectPaint(direct, session, only, items, hashes, keepLive, cancelled, error, false);
        }
        if (!sync->landed()) {
            std::lock_guard<std::mutex> lock(direct.publishMutex);
            direct.syncs.push_back(sync);
        }
    }
#endif

    return true;
} // TexturePaintBase::reconcileDirectPaint

bool
TexturePaintBase::layDirectPaint(const RotoLayerPtr& session,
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
    // The pages lack a landed stroke until its pen-up sync lands, which needs no other thread.
    if (!awaitPaintSync(cancelled)) {
        error->clear();

        return false;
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
        if (!published || (!painting && !published->holds(strokes))) {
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
                    apart = !published || !published->holds(strokes);
                }
            }
            if (apart) {
                // One render paints them for all those waiting, and its texels go to the others unless
                // the baker published newer ones meanwhile.
                std::lock_guard<std::mutex> replayLock(direct->replayMutex);
                U64 generation = 0;
                published = direct->getPublished(&generation);
                if (!published || !published->holds(strokes)) {
                    USDTexturePaintDirect alone;
                    alone.key = direct->key;
                    alone.session = direct->session;
                    alone.time = direct->time;
                    alone.view = direct->view;
                    alone.size = direct->size;
                    alone.plane = direct->plane;
                    alone.countsStrokes = false;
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
} // TexturePaintBase::layDirectPaint

void
TexturePaintBase::scheduleDirectCatchUp()
{
    QCoreApplication* qapp = QCoreApplication::instance();

    if (!qapp) {
        return;
    }
    // Off the main thread, the posted catch-up clears it, and isPaintIdle() is false meanwhile.
    if (QThread::currentThread() == qapp->thread()) {
        notePaintBusy();
    }
    if (!_directCatchUpEnabled.load() || _directCatchUpPosted.exchange(true)) {
        return;
    }
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
    QMetaObject::invokeMethod(qapp, [weak]() {
        if (const std::shared_ptr<TexturePaintBase> self = weak.lock()) {
            if (self->_directCatchUpPosted.load()) {
                self->notePaintBusy();
                self->runPostedDirectCatchUp();
                self->settlePaintIdle();
            }
        } }, Qt::QueuedConnection);
}

void
TexturePaintBase::runPostedDirectCatchUp()
{
    if (_directCatchUpPosted.exchange(false)) {
        catchUpDirectPaint();
    }
}

RotoLayerPtr
TexturePaintBase::staleDirectSession(double* time) const
{
    const NodePtr node = getNode();
    if (!node || !node->isActivated()) {
        return RotoLayerPtr();
    }
    const AppInstancePtr app = getApp();
    *time = (app && app->getTimeLine()) ? (double)app->getTimeLine()->currentFrame() : 1.;
    // As getLaidSessions() skips them.
    const bool skipFrozen = hasBakedOutput();
    for (const RotoLayerPtr& session : getSessions()) {
        if ((getSessionPaintModel(session) == ePaintModelDirect) && !(skipFrozen && isSessionFrozen(session)) && !isDirectSessionPublished(session, *time, ViewIdx(0))) {
            return session;
        }
    }

    return RotoLayerPtr();
}

void
TexturePaintBase::catchUpDirectPaint()
{
    if (!_directCatchUpEnabled.load() || _directWake->penDown.load() || _directPainting.load()) {
        return;
    }
    double time = 1.;
    if (const RotoLayerPtr session = staleDirectSession(&time)) {
        ++paintPhaseCounters().catchUpPaints;
        paintPhaseCounters().catchUpPaintAtNs = steadyNowNs();
        requestDirectPaint(session, time, ViewIdx(0), true);
    }
}

void
TexturePaintBase::evaluate(bool isSignificant,
                           bool refreshMetadatas)
{
    NativeEffectBase::evaluate(isSignificant, refreshMetadatas);
    if (isSignificant) {
        ++_directEdits;
        scheduleDirectCatchUp();
    }
}

void
TexturePaintBase::setDirectCatchUpForTesting(bool enabled)
{
    _directCatchUpEnabled = enabled;
}

void
TexturePaintBase::requestDirectPaint(const RotoLayerPtr& session,
                                     double time,
                                     ViewIdx view,
                                     bool final)
{
    // The pen of every paint model comes through here, so its open stroke is waited for too.
    notePaintBusy();
    if (!session || (getSessionPaintModel(session) != ePaintModelDirect)) {
        return;
    }
    if (_directQueued && (_directQueuedStops != _directStops.load())) {
        _directQueued = false;
    }
    if (!final && !_directWake->penDown.load()) {
        _directFirstPending = true;
        paintPhaseCounters().firstPaintQueuedAtNs = steadyNowNs();
    }
    if (final) {
        ++_directFinalRequests;
        if (!_directFinal) {
            paintPhaseCounters().finalPaintQueuedAtNs = steadyNowNs();
        }
    }
    if (_directQueued) {
        const bool same = _directRelease.expired() && (session.get() == _directQueuedSession) && (time == _directQueuedTime) && (view.value() == _directQueuedView);
        if (!final && !_directFinal && same) {
            ++_directWake->asks;
        } else if (final && !_directQueuedFinal && same && !_directRepaintClosed.load()) {
            _directFinalAskedAt = _directFinalRequests;
            _directFinalAsk = true;
        } else {
            _directRepaintClosed = true;
        }
    }
    _directWake->penDown = !final;
    _directPainting = session.get();
    _directSession = session;
    _directTime = time;
    _directView = view.value();
    _directDirty = true;
    _directFinal = _directFinal || final;
    if (!_directQueued) {
        _directEditsAtQueue = _directEdits.load();
        enqueueDirectPaint();
    } else {
        wakeDirectPaint();
    }
}

void
TexturePaintBase::waitForDirectAsk(quint64 asked,
                                   quint64 stops)
{
    std::unique_lock<std::mutex> lock(_directWake->mutex);
    const auto asking = [this, asked]() {
        return (_directWake->asks.load() != asked) || _directFinalAsk.load() || _directRepaintClosed.load() || !_directWake->penDown.load();
    };
    // Looked at under the lock a wake takes, so that a request made before it is never counted as
    // served.
    if (asking()) {
        return;
    }
    _directWake->awaitingPen = stops + 1;
    (void)_directWake->changed.wait_for(lock, kDirectAskPoll, asking);
}

void
TexturePaintBase::DirectPaintWake::wake()
{
    // Taken between the change and the notify, so that a paint that has just found nothing to do
    // is already waiting when the notify comes.
    {
        std::lock_guard<std::mutex> lock(mutex);
        awaitingPen = 0;
    }
    changed.notify_all();
}

void
TexturePaintBase::wakeDirectPaint()
{
    _directWake->wake();
}

void
TexturePaintBase::releaseDirectPaintThrough(const RotoLayerPtr& session,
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
TexturePaintBase::enqueueDirectPaint()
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
    _directFinalAsk = false;
    const bool first = _directFirstPending && !final;
    _directFirstPending = false;
    // The closed session's last stroke settles in this paint or an earlier one, so that dropping
    // its samplers afterwards lays nothing again.
    const RotoLayerWPtr release = final ? _directRelease : RotoLayerWPtr();
    if (final) {
        _directRelease.reset();
    }
    const double time = _directTime;
    const ViewIdx view(_directView);
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
    const RotoLayerWPtr weakSession = session;
    const std::shared_ptr<std::string> failure = std::make_shared<std::string>();
    const std::shared_ptr<std::atomic<quint64>> served = std::make_shared<std::atomic<quint64>>(_directWake->asks.load());
    USDTexturePaintBaker* const baker = getBaker();
    const quint64 stops = _directStops.load();
    const quint64 syncStops = _penUpSyncs->stops.load();
    // Whether the work took up the stroke's final request.
    const std::shared_ptr<std::atomic<bool>> tookFinal = std::make_shared<std::atomic<bool>>(false);
    USDTexturePaintBaker::Bake bake;
    bake.label = tr("Painting");
    bake.showsProgress = false;
    bake.work = [weak, weakSession, time, view, failure, final, first, release, served, tookFinal, baker, stops, syncStops](USDTexturePaintBaker::Context& context) -> bool {
        const std::shared_ptr<TexturePaintBase> self = weak.lock();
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
        std::function<bool(std::string*)> hook;
        {
            std::lock_guard<std::mutex> lock(self->_directPaintHookMutex);
            hook = self->_directPaintHookForTesting;
        }
        if (hook && !hook(failure.get())) {
            return false;
        }
        const std::shared_ptr<USDTexturePaintDirect> direct = self->findDirectPaint(layer, nullptr, self->getTextureTime(time), view);
        std::optional<PenUpPainting> penUp;
        if (final) {
            penUp.emplace(self->_penUpSyncs);
        }
        PaintPhaseCounters& counters = paintPhaseCounters();
        if (first) {
            counters.firstPaintStartedAtNs = steadyNowNs();
            direct->handOff = 0;
        }

        bool painting = final;
        bool firstPaint = first;
        quint64 asked = self->_directWake->asks.load();
        for (;;) {
            const quint64 evaluateNs = counters.evaluateNs.load();
            const quint64 layHostNs = counters.gpuDabHostNs.load();
            const quint64 layDeviceNs = counters.gpuDabDeviceNs.load();
            const quint64 syncHeldNs = counters.syncHeldNs.load();
            const quint64 handOffNs = counters.handOffNs.load();
            const quint64 dabsPlanned = counters.dabsPlanned.load();
            const quint64 dabMisses = counters.dabMisses.load();
            const quint64 dabsWithoutPages = counters.dabsWithoutPages.load();
            const quint64 emptyBatches = counters.emptyBatches.load();
            const quint64 submits = counters.gpuDabSubmits.load();
            if (painting) {
                counters.finalPaintStartedAtNs = steadyNowNs();
                counters.finalHandOff = TexturePaintBase::eHandOffNotRun;
                direct->finalSequence = 0;
            }
            direct->paintFromNs = steadyNowNs();
            // Until the stroke ends, it stays open, so that the next paint lays only the dabs it gains.
            if (!self->paintDirect(*direct, layer, nullptr, !painting, cancelled, nullptr, failure.get(), painting)) {
                return false;
            }
            if (firstPaint) {
                counters.firstPaintSubmittedAtNs = steadyNowNs();
                counters.firstHandOff = direct->handOff.load();
                counters.firstPaintDabs = counters.dabsPlanned.load() - dabsPlanned;
                counters.firstPaintDabMisses = counters.dabMisses.load() - dabMisses;
                counters.firstPaintDabsWithoutPages = counters.dabsWithoutPages.load() - dabsWithoutPages;
                counters.firstPaintEmptyBatches = counters.emptyBatches.load() - emptyBatches;
                counters.firstPaintSubmits = counters.gpuDabSubmits.load() - submits;
                counters.firstEvaluateNs = counters.evaluateNs.load() - evaluateNs;
                counters.firstLayHostNs = counters.gpuDabHostNs.load() - layHostNs;
                counters.firstLayDeviceNs = counters.gpuDabDeviceNs.load() - layDeviceNs;
                counters.firstSyncHeldNs = counters.syncHeldNs.load() - syncHeldNs;
                counters.firstComposeNs = counters.handOffNs.load() - handOffNs;
                firstPaint = false;
            }
            self->rewriteFrozenTextures(*direct, painting);
            if (painting && direct->isSyncing()) {
                self->startPenUpSync(direct, syncStops);
            }
            if (painting) {
                counters.finalEvaluateNs = counters.evaluateNs.load() - evaluateNs;
                counters.finalLayHostNs = counters.gpuDabHostNs.load() - layHostNs;
                counters.finalLayDeviceNs = counters.gpuDabDeviceNs.load() - layDeviceNs;
                counters.finalSyncHeldNs = counters.syncHeldNs.load() - syncHeldNs;
                counters.finalComposeNs = counters.handOffNs.load() - handOffNs;
                counters.finalPaintEndedAtNs = steadyNowNs();
            }
            served->store(asked);
            bool again = false;
            for (;;) {
                // Read before the final ask: requestDirectPaint() asks it before it lifts the pen.
                const bool penDown = self->_directWake->penDown.load();
                // Another bake waiting on the baker, or a stroke that lands through the completion, ends the run.
                const bool open = !painting && !self->_directRepaintClosed.load() && self->_strokeFrozen.load() && !context.cancelled() && (self->_directStops.load() == stops);
                if (open && self->_directFinalAsk.exchange(false)) {
                    // Painted here, the pen-up's paint skips the completion's trip to the main thread
                    // and back.
                    tookFinal->store(true);
                    penUp.emplace(self->_penUpSyncs);
                    painting = true;
                    asked = self->_directWake->asks.load();
                    again = true;
                    break;
                }
                if (!open || (baker->getPendingCount() > 1)) {
                    break;
                }
                const quint64 now = self->_directWake->asks.load();
                if (now != asked) {
                    asked = now;
                    again = true;
                    break;
                }
                if (!penDown) {
                    break;
                }
                self->waitForDirectAsk(asked, stops);
            }
            self->_directWake->awaitingPen = 0;
            if (!again) {
                break;
            }
        }
        if (const RotoLayerPtr closed = release.lock()) {
            self->dropDirectPaintThrough(closed);
        }
        if (final || tookFinal->load()) {
            counters.finalWorkEndedAtNs = steadyNowNs();
        }

        return true;
    };
    bake.completion = [weak, failure, final, served, tookFinal](bool ok) {
        const std::shared_ptr<TexturePaintBase> self = weak.lock();
        if (!self) {
            return;
        }
        if (final || tookFinal->load()) {
            paintPhaseCounters().finalCompletionAtNs = steadyNowNs();
        }
        // So that the idle settles here rather than once the baker has let the bake go.
        struct Completing {
            std::atomic<int>& count;

            explicit Completing(std::atomic<int>& c)
                : count(c)
            {
                ++count;
            }

            ~Completing() { --count; }
        } const completing(self->_bakeCompletions);
        self->_directQueued = false;
        const bool tookUp = tookFinal->load();
        // A final request made after the one the work took up still paints.
        if (ok && tookUp && (self->_directFinalRequests == self->_directFinalAskedAt)) {
            self->_directFinal = false;
        }
        self->_directFinalAsk = false;
        // The paint took up every request made since it was queued.
        if (ok && !self->_directRepaintClosed.load() && (self->_directWake->asks.load() == served->load())) {
            self->_directDirty = false;
        }
        const bool again = self->_directDirty || self->_directFinal || !self->_directRelease.expired();
        if (!again) {
            self->_directPainting = nullptr;
        }
        // The catch-ups those edits scheduled were turned away while it painted. A failure with
        // none is not retried, as it would most likely fail the same way again.
        const bool editedMeanwhile = self->_directEdits.load() != self->_directEditsAtQueue;
        if (!ok && !failure->empty()) {
            self->setPersistentMessage(eMessageTypeError, *failure);
        }
        if (ok) {
            self->landDirectPaint(final || tookUp);
        }
        if (again) {
            self->enqueueDirectPaint();
        } else if (editedMeanwhile) {
            self->scheduleDirectCatchUp();
        } else if (ok) {
            // Other sessions left stale are caught up next; with none, the idle settles below.
            double time = 1.;
            if (self->staleDirectSession(&time)) {
                self->scheduleDirectCatchUp();
            }
        }
        self->notePaintBusy();
        // A catch-up's paint settles here too, rather than on the next poll.
        if (!again) {
            self->settlePaintIdle();
        }
        if (final || tookUp) {
            paintPhaseCounters().finalCompletionEndedAtNs = steadyNowNs();
        }
    };
    _directQueued = true;
    _directQueuedFinal = final;
    _directQueuedStops = stops;
    _directQueuedSession = session.get();
    _directQueuedTime = time;
    _directQueuedView = view.value();
    _directRepaintClosed = false;
    notePaintBusy();
    if (!getBaker()->enqueue(bake)) {
        _directQueued = false;
        _directPainting = nullptr;
    }
} // TexturePaintBase::enqueueDirectPaint

void
TexturePaintBase::landDirectPaint(bool final)
{
    // A frozen stroke lands once, as it ends: until then its paint is written into the textures.
    if (_strokeFrozen.load()) {
        // A paint queued before the next undo step wrote strokes that are no longer the node's; the
        // paint its catch-up asks lands the freeze.
        const bool stale = _strokeFrozenByEdit && (_directEdits.load() != _directEditsAtQueue);
        if (final && !_directWake->penDown.load() && !stale) {
            commitStroke(true, true);
        }

        return;
    }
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
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
    const int wait = (int)std::chrono::duration_cast<std::chrono::milliseconds>(kDirectLandInterval - since).count() + 1;
    QTimer::singleShot(wait, [weak]() {
        const std::shared_ptr<TexturePaintBase> self = weak.lock();
        if (!self) {
            return;
        }
        self->_directLandQueued = false;
        if (self->_strokeFrozen.load()) {
            return;
        }
        self->_directLanded = std::chrono::steady_clock::now();
        self->landBake(true);
    });
}

namespace {
/**
 * Rewrites the textures the store holds for node's freeze of generation, frozen or pinned, where keys lie, from the pages
 * of after, handing the texels to the viewports showing them, with unlessShown only to those that
 * have yet to show a stroke's last device delivery of them, and as delivered after the stroke with
 * afterStroke. False when stopped returned true first; a null stopped never does.
 **/
bool
rewriteHeldTextures(USDTexturePaintDirect& direct,
                    const Node* node,
                    U64 generation,
                    const std::shared_ptr<const USDTexturePaintDirect::Published>& after,
                    const std::set<TexelPages::PageKey>& keys,
                    int untiledTile,
                    const std::function<bool()>& stopped,
                    bool unlessShown = false,
                    bool afterStroke = false)
{
    if (keys.empty()) {
        return true;
    }
    const std::map<int, std::vector<RectI>> changed = pageRuns(keys, direct.size);
    const int size = direct.size;
    USDTexturePaintDirect* const owner = &direct;
    const std::string colour = ImageLayerDesc::getRGBAComponents().getLayerID();
    /*
     * As render() lays a Direct session over the tile under it. A painted page holds that tile
     * wherever no paint went, so only the texels around the painted pages that the texture's fill
     * reads come from the tile under the session: from the pages of below, which keep it in memory
     * once read, the tile files being half floats as the pages are.
     */
    const LiveTextureStore::TexelRender render = [owner, after, size, colour](int tile, const std::string& layer, const RectI& rect, std::vector<float>* rgba) -> bool {
        if (!layer.empty() && (layer != colour)) {
            return false;
        }
        rgba->assign((std::size_t)rect.width() * (std::size_t)rect.height() * 4, 0.f);
        const RectI texels = rect.intersect(RectI(0, 0, size, size));
        if (texels.isNull()) {
            return true;
        }
        const int page = TexelPages::kPageSize;
        TexelPages::PageData data;
        std::string error;
        for (int py = texels.y1 / page; py * page < texels.y2; ++py) {
            for (int px = texels.x1 / page; px * page < texels.x2; ++px) {
                const TexelPages::PageKey key = TexelPages::pageOf(tile, 0, px * page, py * page);
                const TexelPages::PagePtr painted = publishedPage(*after, key);
                if (painted ? !TexelPages::readPage(painted, &data, &error) : (!owner->below || !owner->below->read(key, &data, &error))) {
                    return false;
                }
                const RectI overlap = texels.intersect(RectI(px * page, py * page, (px + 1) * page, (py + 1) * page));
                for (int y = overlap.y1; y < overlap.y2; ++y) {
                    const float* from = data.rgba.data() + ((std::size_t)(y - py * page) * (std::size_t)page + (std::size_t)(overlap.x1 - px * page)) * 4;
                    std::copy(from, from + (std::size_t)overlap.width() * 4, rgba->data() + ((std::size_t)(y - rect.y1) * (std::size_t)rect.width() + (std::size_t)(overlap.x1 - rect.x1)) * 4);
                }
            }
        }

        return true;
    };
    for (const std::pair<const int, std::vector<RectI>>& tile : changed) {
        // The viewports showing a texture take what was written into it from host memory, as the
        // Readback rung does.
        const int at = tile.first;
        for (const RectI& run : tile.second) {
            if (stopped && stopped()) {
                return false;
            }
            // rect is run grown by a straight texture's fill band; only the band may lie on pages not run's.
            const LiveTextureStore::Rewritten rewritten = [node, at, run, unlessShown, afterStroke](const LiveTextureTarget& target, const RectI& rect, const std::vector<float>& rgba) {
                PhaseTimer phase(paintPhaseCounters().syncPublishHostNs);
                LivePaintFeed::ComposedRect composed;
                composed.tile = at;
                composed.plane = 0;
                composed.x = rect.x1;
                composed.y = rect.y1;
                composed.width = rect.width();
                composed.height = rect.height();
                const RectI painted = run.intersect(rect);
                composed.painted = { painted.x1, painted.y1, painted.x2, painted.y2 };
                LivePaintFeed::Targets targets;
                targets[std::make_pair(at, 0)].push_back(feedTarget(target));
                LivePaintFeed::instance().publishHost(node, std::vector<LivePaintFeed::ComposedRect>(1, composed), std::make_shared<const std::vector<float>>(rgba), targets, unlessShown, afterStroke);
            };
            (void)LiveTextureStore::instance().rewriteHeld(node, generation, direct.time, tile.first, tile.first == untiledTile, run, render, rewritten);
        }
    }

    return true;
} // rewriteHeldTextures

/**
 * Lands direct's pen-up syncs, publishes the pages they complete, and rewrites node's held textures
 * where the pen-up left them owed. False when stopped first; *lost when a sync failed, leaving the
 * pages without its stroke.
 **/
bool
landPenUpSyncs(USDTexturePaintDirect& direct,
               const Node* node,
               int untiledTile,
               const std::function<bool()>& stopped,
               bool* lost)
{
    std::vector<TexelSplat::PageSyncPtr> syncs;
    {
        std::lock_guard<std::mutex> lock(direct.publishMutex);
        syncs = direct.syncs;
    }
    for (const TexelSplat::PageSyncPtr& sync : syncs) {
        if (sync->land(stopped)) {
            continue;
        }
        if (!sync->failed()) {
            return false;
        }
        *lost = true;
        direct.replayOwed = true;
        break;
    }
    paintPhaseCounters().syncLandedAtNs = steadyNowNs();
    bool rewrite = false;
    std::set<U64> generations;
    TexelPages::Painted before;
    std::set<TexelPages::PageKey> handed;
    std::shared_ptr<USDTexturePaintDirect::Published> after = std::make_shared<USDTexturePaintDirect::Published>();
    {
        std::lock_guard<std::mutex> lock(direct.publishMutex);
        if (direct.pages) {
            after->pages = direct.pages->sharePainted();
        }
        if (!*lost && direct.published && direct.published->syncing) {
            std::shared_ptr<USDTexturePaintDirect::Published> landed = std::make_shared<USDTexturePaintDirect::Published>(*direct.published);
            landed->syncing = direct.syncingLocked();
            landed->pages = after->pages;
            direct.published = landed;
            ++direct.publishes;
            direct.publishedChanged.notify_all();
        }
        rewrite = direct.rewriteOwed;
        direct.rewriteOwed = false;
        generations.swap(direct.rewriteGenerations);
        before.swap(direct.rewriteFrom);
        handed.swap(direct.rewriteHanded);
    }
    if (!rewrite || *lost || !node) {
        return true;
    }
    // The viewports that took the stroke's last device delivery show its handed pages already.
    std::set<TexelPages::PageKey> shown;
    for (const TexelPages::PageKey& key : handed) {
        if (isColourPage(key, direct.size)) {
            shown.insert(key);
        }
    }
    std::set<TexelPages::PageKey> keys;
    for (const TexelPages::PageKey& key : changedPages(before, after->pages, direct.size)) {
        if (!shown.count(key)) {
            keys.insert(key);
        }
    }

    bool whole = true;
    for (U64 generation : generations) {
        whole = whole && rewriteHeldTextures(direct, node, generation, after, shown, untiledTile, stopped, true, true) && rewriteHeldTextures(direct, node, generation, after, keys, untiledTile, stopped, false, true);
    }
    paintPhaseCounters().syncRewrittenAtNs = steadyNowNs();

    return whole;
} // landPenUpSyncs
} // namespace

void
TexturePaintBase::rewriteFrozenTextures(USDTexturePaintDirect& direct,
                                        bool final)
{
    const Node* const node = _frozenNode.load();

    if (!node || !_strokeFrozen.load()) {
        return;
    }
    {
        // The store patches only the frozen frame's version, so paint at another frame leaves the
        // texture without what the commit's new keys draw.
        std::lock_guard<std::mutex> lock(_frameKeysMutex);
        if (_frameFreeze.active && (std::floor(direct.time) != _frameFreeze.frame)) {
            _strokeUnpatched = true;
        }
    }
    std::unique_ptr<PhaseTimer> phase;
    if (final) {
        phase.reset(new PhaseTimer(paintPhaseCounters().penUpSyncNs));
    }
    const quint64 freezes = _strokeFreezes.load();
    const U64 generation = _frozenGeneration.load();
    TexelPages::Painted before;
    std::shared_ptr<const USDTexturePaintDirect::Published> after;
    std::set<TexelPages::PageKey> handed;
    bool deferred = false;
    {
        std::lock_guard<std::mutex> lock(direct.publishMutex);
        // A session first painted under this freeze was in no texture before it.
        if (direct.rewrittenFreeze != freezes) {
            direct.rewrittenFrom.reset();
            direct.rewrittenFreeze = freezes;
        }
        before = direct.rewrittenFrom;
        after = direct.published;
        if (after) {
            direct.rewrittenFrom = after->pages;
        }
        if (final) {
            handed.swap(direct.deviceComposed);
        }
        // The pages lack what the GPU still holds of the stroke: its pen-up sync rewrites the
        // textures once they have it, frozen or, after the commit, pinned.
        deferred = final && after && after->syncing && direct.plane.isColorLayer();
        if (deferred) {
            if (!direct.rewriteOwed) {
                direct.rewriteFrom = before;
            }
            direct.rewriteOwed = true;
            direct.rewriteGenerations.insert(generation);
            direct.rewriteHanded.insert(handed.begin(), handed.end());
        }
    }
    // Once the textures hold the stroke, a viewport that joins is owed none of its pages.
    struct EndStroke {
        const Node* node;
        bool final;

        ~EndStroke()
        {
            if (final) {
                LivePaintFeed::instance().endStroke(node);
            }
        }
    } const endStroke { node, final };
    if (!after || deferred) {
        return;
    }
    // Only colour is rewritten; any other painted plane shows once the stroke lands.
    if (!direct.plane.isColorLayer()) {
        _strokeUnpatched = true;

        return;
    }
    std::set<TexelPages::PageKey> keys = changedPages(before, after->pages, direct.size);
    for (const TexelPages::PageKey& key : handed) {
        if (isColourPage(key, direct.size)) {
            keys.insert(key);
        }
    }
    const KnobIntPtr outputTile = _outputTile.lock();
    const int untiledTile = outputTile ? outputTile->getValue() : 1001;
    (void)rewriteHeldTextures(direct, node, generation, after, keys, untiledTile, std::function<bool()>());
} // TexturePaintBase::rewriteFrozenTextures

bool
TexturePaintBase::freezeStroke()
{
    const NodePtr node = getNode();

    if (!node) {
        return false;
    }
    if (_strokeFrozen.load()) {
        // A pen that begins under an undo step's freeze takes it over, and its pen-up lands it.
        _strokeFrozenByEdit = false;

        return false;
    }
    _frozenNonPaintParts.clear();
    _frozenNonPaintValid = getNonPaintDigest(&_frozenNonPaint, &_frozenNonPaintParts);
    _strokeUnpatched = false;
    if (!freezeFrameVersion(node.get())) {
        U64 address = getHash();
        if (!getLiveTextureAddress(&address)) {
            address = getHash();
        }
        LiveTextureStore::instance().freeze(node.get(), address, isFrameVaryingOrAnimated_Recursive());
    }
    _frozenGeneration = LiveTextureStore::instance().getFrozenGeneration(node.get());
    _frozenNode = node.get();
    // A viewport took a delivery while a hand-off waited for it: the pen's paint is asked again, on
    // the main thread as the pen asks it, so that what it owes shows with the pen held still.
    const Node* const frozen = node.get();
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
    const std::shared_ptr<DirectPaintWake> wake = _directWake;
    LivePaintFeed::instance().setDrain(frozen, [weak, wake, frozen]() {
        QCoreApplication* qapp = QCoreApplication::instance();
        if (!qapp) {
            return;
        }
        // A paint still waiting for the pen takes the ask at once rather than after whatever the
        // main thread is busy with; the main thread's ask below still covers a paint that has ended.
        if ((wake->frozenNode.load() == frozen) && wake->penDown.load()) {
            ++wake->asks;
            wake->wake();
        }
        QMetaObject::invokeMethod(qapp, [weak, frozen]() {
            const std::shared_ptr<TexturePaintBase> self = weak.lock();
            if (!self || !self->_strokeFrozen.load() || (self->_frozenNode.load() != frozen) || !self->_directWake->penDown.load()) {
                return;
            }
            if (const RotoLayerPtr session = self->_directSession.lock()) {
                self->requestDirectPaint(session, self->_directTime, ViewIdx(self->_directView), false);
            } }, Qt::QueuedConnection);
    });
    const quint64 freezes = ++_strokeFreezes;
    {
        std::lock_guard<std::mutex> lock(_directMutex);
        for (const std::shared_ptr<USDTexturePaintDirect>& direct : _directPaints) {
            std::lock_guard<std::mutex> published(direct->publishMutex);
            direct->rewrittenFrom = direct->published ? direct->published->pages : TexelPages::Painted();
            direct->deviceComposed.clear();
            direct->rewrittenFreeze = freezes;
        }
    }
    _strokeFrozen = true;
    _directWake->frozenNode = frozen;
    notePaintBusy();

    return true;
}

void
TexturePaintBase::onCurveItemsAboutToChange(const std::list<RotoItemPtr>& items)
{
    // Without the catch-up no final paint follows to write the textures, and the freeze would only
    // lapse into a new address.
    if (!_directCatchUpEnabled.load() || _strokeFrozen.load()) {
        return;
    }
    bool direct = false;
    for (const RotoItemPtr& item : items) {
        if (!item) {
            continue;
        }
        const RotoLayerPtr layer = std::dynamic_pointer_cast<RotoLayer>(item);
        const RotoLayerPtr session = (layer && isPaintTreeRoot(*layer)) ? layer : getSessionOf(*item);
        if (session && (getSessionPaintModel(session) == ePaintModelDirect)) {
            direct = true;
            break;
        }
    }
    if (direct && freezeStroke()) {
        _strokeFrozenByEdit = true;
    }
}

namespace {
struct LiveAdoptCounters {
    std::atomic<quint64> adopted { 0 };
    std::atomic<quint64> refusedNoFinalPaint { 0 };
    std::atomic<quint64> refusedNotFrozen { 0 };
    std::atomic<quint64> refusedUnpatched { 0 };
    std::atomic<quint64> refusedNonPaintInvalid { 0 };
    std::atomic<quint64> refusedVaryingAtFreeze { 0 };
    std::atomic<quint64> refusedVaryingNow { 0 };
    std::atomic<quint64> refusedNonPaintChanged { 0 };
    std::atomic<quint64> refusedIncompletePatch { 0 };
    std::atomic<quint64> refusedNotFrameKeyed { 0 };
    std::atomic<quint64> frameVersionsRetired { 0 };
    std::atomic<quint64> guardBrokenNonPaint { 0 };
    std::atomic<quint64> guardBrokenStrokes { 0 };
    std::atomic<quint64> syncLost { 0 };
    std::atomic<quint64> syncIncomplete { 0 };
    std::mutex lastChangeMutex;
    std::string lastChange;
};

LiveAdoptCounters&
liveAdoptCounters()
{
    static LiveAdoptCounters counters;

    return counters;
}

void
noteLiveAdoptChange(const std::vector<std::pair<std::string, U64>>& before,
                    const std::vector<std::pair<std::string, U64>>& after)
{
    std::map<std::string, U64> was(before.begin(), before.end());
    std::string changed;
    const auto add = [&changed](const std::string& name) {
        if (!changed.empty()) {
            changed += ',';
        }
        changed += name;
    };
    for (const std::pair<std::string, U64>& part : after) {
        const std::map<std::string, U64>::iterator found = was.find(part.first);
        if ((found == was.end()) || (found->second != part.second)) {
            add(part.first);
        }
        if (found != was.end()) {
            was.erase(found);
        }
    }
    for (const std::pair<const std::string, U64>& gone : was) {
        add(gone.first);
    }
    LiveAdoptCounters& counters = liveAdoptCounters();
    std::lock_guard<std::mutex> lock(counters.lastChangeMutex);
    counters.lastChange = changed;
}
} // namespace

TexturePaintBase::LiveAdoptStats
TexturePaintBase::getLiveAdoptStats()
{
    const LiveAdoptCounters& counters = liveAdoptCounters();
    LiveAdoptStats stats;
    stats.adopted = counters.adopted.load();
    stats.refusedNoFinalPaint = counters.refusedNoFinalPaint.load();
    stats.refusedNotFrozen = counters.refusedNotFrozen.load();
    stats.refusedUnpatched = counters.refusedUnpatched.load();
    stats.refusedNonPaintInvalid = counters.refusedNonPaintInvalid.load();
    stats.refusedVaryingAtFreeze = counters.refusedVaryingAtFreeze.load();
    stats.refusedVaryingNow = counters.refusedVaryingNow.load();
    stats.refusedNonPaintChanged = counters.refusedNonPaintChanged.load();
    stats.refusedIncompletePatch = counters.refusedIncompletePatch.load();
    stats.refusedNotFrameKeyed = counters.refusedNotFrameKeyed.load();
    stats.frameVersionsRetired = counters.frameVersionsRetired.load();
    stats.guardBrokenNonPaint = counters.guardBrokenNonPaint.load();
    stats.guardBrokenStrokes = counters.guardBrokenStrokes.load();
    stats.syncLost = counters.syncLost.load();
    stats.syncIncomplete = counters.syncIncomplete.load();
    stats.penUpSyncsRunning = (quint64)std::max(0, gPenUpSyncsRunning.load());

    return stats;
}

std::string
TexturePaintBase::getLiveAdoptLastChange()
{
    LiveAdoptCounters& counters = liveAdoptCounters();
    std::lock_guard<std::mutex> lock(counters.lastChangeMutex);

    return counters.lastChange;
}

void
TexturePaintBase::commitStroke(bool land,
                               bool inPlace)
{
    if (!_strokeFrozen.exchange(false)) {
        return;
    }
    _strokeFrozenByEdit = false;
    PhaseTimer phase(paintPhaseCounters().commitStrokeNs);
    _directWake->frozenNode = nullptr;
    const Node* const frozen = _frozenNode.exchange(nullptr);
    U64 address = 0;
    bool varying = true;
    U64 nonPaint = 0;
    NonPaintParts parts;
    LiveAdoptCounters& counters = liveAdoptCounters();
    std::atomic<quint64>* refused = nullptr;
    bool byFrame = false;
    {
        std::lock_guard<std::mutex> lock(_frameKeysMutex);
        byFrame = _frameFreeze.active;
    }
    std::shared_ptr<const std::vector<U64>> frameKeys;
    if (inPlace) {
        if (!frozen || !LiveTextureStore::instance().getFrozen(frozen, &address, &varying)) {
            refused = &counters.refusedNotFrozen;
        } else if (_strokeUnpatched.load()) {
            refused = &counters.refusedUnpatched;
        } else if (!_frozenNonPaintValid) {
            refused = &counters.refusedNonPaintInvalid;
        } else if (!byFrame && varying) {
            refused = &counters.refusedVaryingAtFreeze;
        } else if (!byFrame && isFrameVaryingOrAnimated_Recursive()) {
            refused = &counters.refusedVaryingNow;
        } else if (!getNonPaintDigest(&nonPaint, &parts)) {
            refused = &counters.refusedNonPaintInvalid;
        } else if (nonPaint != _frozenNonPaint) {
            refused = &counters.refusedNonPaintChanged;
            noteLiveAdoptChange(_frozenNonPaintParts, parts);
        } else if (byFrame) {
            const AppInstancePtr app = getApp();
            double firstFrame = 0.;
            double lastFrame = 0.;
            if (app && app->getProject()) {
                app->getProject()->getFrameRange(&firstFrame, &lastFrame);
                frameKeys = getFrameKeys(firstFrame, lastFrame, nonPaint);
            }
            if (!frameKeys) {
                refused = &counters.refusedNotFrameKeyed;
            }
        }
        if (refused) {
            ++*refused;
        }
    }
    const bool adopt = inPlace && !refused;
    U64 frameVersion = 0;
    // Set before the thaw, so that no reader finds the node neither frozen nor at its address.
    if (byFrame) {
        (void)settleFrameFreeze(adopt ? frameKeys : std::shared_ptr<const std::vector<U64>>(), &frameVersion);
    } else if (adopt) {
        const U64 guard = getLiveTextureGuard(nonPaint);
        std::lock_guard<std::mutex> lock(_liveAddressMutex);
        _liveAddress = address;
        _liveAddressGuard = guard;
        _liveAddressNonPaint = nonPaint;
        _liveAddressParts.swap(parts);
    }
    bool whole = true;
    {
        // The textures a running pen-up sync rewrites stay out of eviction and from new viewports
        // until it lands.
        std::lock_guard<std::mutex> lock(_penUpSyncs->mutex);
        if (frozen && (_penUpSyncs->running > 0)) {
            TexturePaintPenUpSyncs::Pin pin;
            whole = LiveTextureStore::instance().thawPinned(frozen, &pin.generation);
            pin.node = frozen;
            pin.through = _penUpSyncs->tickets.empty() ? _penUpSyncs->lastTicket : *_penUpSyncs->tickets.rbegin();
            _penUpSyncs->pinned.push_back(pin);
        } else {
            whole = LiveTextureStore::instance().thaw(frozen);
        }
    }
    if (adopt) {
        ++(whole ? counters.adopted : counters.refusedIncompletePatch);
    }
    if (!adopt || !whole) {
        forgetLiveTextureAddress();
    }
    if (byFrame && adopt && !whole) {
        std::lock_guard<std::mutex> lock(_frameKeysMutex);
        retireFrameVersionLocked(frameVersion);
    }
    ++_strokeCommits;
    if (const NodePtr node = getNode()) {
        node->markHashDirty();
    }
    if (land) {
        _directLanded = std::chrono::steady_clock::now();
        const KnobIntPtr generation = _bakeGeneration.lock();
        const int landed = generation ? generation->getValue() : 0;
        landBake(true);
        // A knob left as it was evaluates nothing, and the new hash must reach the renderers.
        if (!generation || (generation->getValue() == landed)) {
            incrHashAndEvaluate(true, false);
        }
    }
    notePaintBusy();
    settlePaintIdle();
}

void
TexturePaintBase::abandonStroke()
{
    if (!_strokeFrozen.exchange(false)) {
        return;
    }
    _strokeFrozenByEdit = false;
    // Whatever was written meanwhile is in the textures of the address held.
    forgetLiveTextureAddress();
    U64 frameVersion = 0;
    (void)settleFrameFreeze(std::shared_ptr<const std::vector<U64>>(), &frameVersion);
    _directWake->frozenNode = nullptr;
    const Node* const frozen = _frozenNode.exchange(nullptr);
    LivePaintFeed::instance().endStroke(frozen);
    (void)LiveTextureStore::instance().thaw(frozen);
    notePaintBusy();
}

void
TexturePaintBase::forgetLiveTextureAddress()
{
    std::lock_guard<std::mutex> lock(_liveAddressMutex);
    _liveAddress = 0;
    _liveAddressGuard = 0;
    _liveAddressNonPaint = 0;
    _liveAddressParts.clear();
}

bool
TexturePaintBase::getNonPaintDigest(U64* digest,
                                    NonPaintParts* parts) const
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project) {
        return false;
    }
    const NodePtr node = getNode();
    const RotoCurveContextPtr strokes = node ? node->getCurveContext() : RotoCurveContextPtr();
    ContentHasher h;
    const auto part = [&h, parts](const std::string& name, U64 value) {
        h.appendString(name);
        h.appendU64(value);
        if (parts) {
            parts->push_back(std::make_pair(name, value));
        }
    };
    for (const KnobIPtr& knob : getKnobs_mt_safe()) {
        // A landing bumps the generation without changing what the textures show.
        if (!knob || !knob->isRenderHashed() || (knob->getName() == kTexturePaintParamBakeGeneration)) {
            continue;
        }
        // These show the selected item's knobs, which the strokes' hash holds: selecting another
        // item, as the settings panel does with each new stroke, changes them and no texel.
        if (strokes && strokes->isItemProxyKnob(knob)) {
            continue;
        }
        // A link is read afresh by every digest, the guard's included, so only an expression,
        // which may read what no hash holds, refuses.
        bool expression = false;
        bool readsOutside = false;
        knob->getContentHashDependencies(&expression, &readsOutside);
        if (expression) {
            return false;
        }
        part(knob->getName(), knob->getContentHash());
    }
    const int inputs = getNInputs();
    h.appendI64(inputs);
    for (int i = 0; i < inputs; ++i) {
        const EffectInstancePtr input = getInput(i);
        part("input" + std::to_string(i), input ? input->getHash() : 0);
    }
    std::vector<NodePtr> extra;
    appendExtraHashSources(&extra);
    h.appendU64(extra.size());
    for (std::size_t i = 0; i < extra.size(); ++i) {
        const EffectInstancePtr effect = extra[i] ? extra[i]->getEffectInstance() : EffectInstancePtr();
        part("extra" + std::to_string(i), effect ? effect->getHash() : 0);
    }
    double first = 0.;
    double last = 0.;
    project->getFrameRange(&first, &last);
    h.appendDouble(first);
    h.appendDouble(last);
    if (parts) {
        ContentHasher range;
        range.appendDouble(first);
        range.appendDouble(last);
        parts->push_back(std::make_pair(std::string("frameRange"), range.finalize()));
    }
    part("project", project->getContentDigest());
    *digest = h.finalize();

    return true;
}

U64
TexturePaintBase::getLiveTextureGuard(U64 nonPaint) const
{
    const NodePtr node = getNode();
    const RotoCurveContextPtr strokes = node ? node->getCurveContext() : RotoCurveContextPtr();
    ContentHasher h;
    h.appendU64(nonPaint);
    h.appendU64(strokes ? strokes->getContentHash() : 0);

    return h.finalize();
}

bool
TexturePaintBase::getLiveTextureAddress(U64* contentHash) const
{
    U64 address = 0;
    U64 guard = 0;
    {
        std::lock_guard<std::mutex> lock(_liveAddressMutex);
        address = _liveAddress;
        guard = _liveAddressGuard;
    }
    if (address == 0) {
        return false;
    }
    U64 nonPaint = 0;
    const bool nonPaintValid = getNonPaintDigest(&nonPaint);
    if (nonPaintValid && (getLiveTextureGuard(nonPaint) == guard)) {
        *contentHash = address;

        return true;
    }
    NonPaintParts parts;
    if (nonPaintValid) {
        U64 again = 0;
        ignore_result(getNonPaintDigest(&again, &parts));
    }
    std::lock_guard<std::mutex> lock(_liveAddressMutex);
    if (_liveAddress == address) {
        LiveAdoptCounters& counters = liveAdoptCounters();
        if (nonPaintValid && (nonPaint == _liveAddressNonPaint)) {
            ++counters.guardBrokenStrokes;
        } else {
            ++counters.guardBrokenNonPaint;
            noteLiveAdoptChange(_liveAddressParts, parts);
        }
        _liveAddress = 0;
        _liveAddressGuard = 0;
        _liveAddressNonPaint = 0;
        _liveAddressParts.clear();
    }

    return false;
}

namespace {
bool
knobDrawsByFrame(const KnobIPtr& knob)
{
    bool expression = false;
    bool readsOutside = false;
    knob->getContentHashDependencies(&expression, &readsOutside);
    if (expression) {
        return true;
    }
    for (int i = 0; i < knob->getDimension(); ++i) {
        if (knob->getMaster(i).second) {
            return true;
        }
    }
    // A file knob hashes what its file holds now, which no frame changes.
    if (readsOutside && !std::dynamic_pointer_cast<KnobFile>(knob)) {
        return true;
    }
    if (!knob->canAnimate()) {
        return false;
    }
    // A knob keeps one curve per dimension for every view, so view 0's curve is every view's.
    for (int i = 0; i < knob->getDimension(); ++i) {
        const CurvePtr curve = knob->getCurve(ViewIdx(0), i, true);
        if (curve && !curve->isConstant()) {
            return true;
        }
    }

    return false;
}

// A version no key has, for a key whose texture no longer shows what it draws.
U64
freshFrameVersion(U64 key)
{
    static std::atomic<quint64> retirements { 0 };
    ContentHasher h;
    h.appendString("retired frame version");
    h.appendU64(key);
    h.appendU64(++retirements);

    return h.finalize();
}

// A drawable of the paint tree, with what decides the frames it is drawn at.
struct FrameDrawable {
    RotoDrawableItemPtr item;
    U64 hash = 0;
    bool enabled = false;
    int lifetime = 0;
    double lifetimeFrame = 0.;
    KnobBoolPtr activated;
    // A Clone or Reveal of the foreground reads the image at its source frame.
    bool readsForeground = false;
};

// One step of the walk of the paint tree: a layer opening, with the hash of its own knobs, a
// drawable, by index, or a layer closing.
struct FrameStep {
    enum Kind {
        eOpen,
        eDrawable,
        eClose
    } kind
        = eOpen;
    U64 value = 0;
};

bool
collectFrameSteps(const RotoLayerPtr& layer,
                  std::vector<FrameStep>* steps,
                  std::vector<FrameDrawable>* drawables)
{
    ContentHasher own;
    own.appendBool(layer->isDeactivatedRecursive());
    for (const std::list<KnobIPtr>* knobs : { &layer->getKnobs(), &layer->getHostKnobs() }) {
        for (const KnobIPtr& knob : *knobs) {
            if (!knob || !knob->isRenderHashed()) {
                continue;
            }
            if (knobDrawsByFrame(knob)) {
                return false;
            }
            own.appendU64(knob->getContentHash());
        }
    }
    FrameStep open;
    open.kind = FrameStep::eOpen;
    open.value = own.finalize();
    steps->push_back(open);
    for (const RotoItemPtr& child : layer->getItems_mt_safe()) {
        if (const RotoLayerPtr sublayer = std::dynamic_pointer_cast<RotoLayer>(child)) {
            if (!collectFrameSteps(sublayer, steps, drawables)) {
                return false;
            }
            continue;
        }
        const RotoDrawableItemPtr item = std::dynamic_pointer_cast<RotoDrawableItem>(child);
        if (!item) {
            continue;
        }
        if (!item->isMaskFrameInvariant()) {
            return false;
        }
        FrameDrawable drawable;
        drawable.item = item;
        drawable.hash = item->getContentHash();
        drawable.enabled = item->isGloballyActivated();
        const KnobIPtr lifetime = item->getKnobByName("lifeTime");
        const KnobIntPtr lifetimeFrame = item->getLifeTimeFrameKnob();
        drawable.activated = item->getActivatedKnob();
        if (!lifetime || !lifetimeFrame || !drawable.activated) {
            return false;
        }
        // isActivated() reads the lifetime and its frame at the current time, and the activated
        // curve at the frame drawn, which an expression may tie to anything.
        if (knobDrawsByFrame(lifetime) || knobDrawsByFrame(lifetimeFrame)) {
            return false;
        }
        bool expression = false;
        bool readsOutside = false;
        drawable.activated->getContentHashDependencies(&expression, &readsOutside);
        if (expression || readsOutside) {
            return false;
        }
        const KnobChoicePtr lifetimeChoice = std::dynamic_pointer_cast<KnobChoice>(lifetime);
        if (!lifetimeChoice) {
            return false;
        }
        drawable.lifetime = lifetimeChoice->getValue();
        drawable.lifetimeFrame = (double)lifetimeFrame->getValue();
        const RotoStrokeItemPtr stroke = std::dynamic_pointer_cast<RotoStrokeItem>(item);
        if (stroke && ((stroke->getBrushType() == eRotoStrokeTypeClone) || (stroke->getBrushType() == eRotoStrokeTypeReveal))) {
            const KnobChoicePtr source = stroke->getBrushSourceTypeKnob();
            drawable.readsForeground = source && (source->getValue() == 0);
        }
        FrameStep step;
        step.kind = FrameStep::eDrawable;
        step.value = drawables->size();
        steps->push_back(step);
        drawables->push_back(drawable);
    }
    FrameStep close;
    close.kind = FrameStep::eClose;
    steps->push_back(close);

    return true;
}

// As RotoDrawableItem::isActivated() at time, with the lifetime knobs read once.
bool
isDrawnAt(const FrameDrawable& drawable,
          double time)
{
    if (!drawable.enabled) {
        return false;
    }
    switch ((RotoPaintItemLifeTimeTypeEnum)drawable.lifetime) {
    case eRotoPaintItemLifeTimeTypeAll:
        return true;
    case eRotoPaintItemLifeTimeTypeSingle:
        return time == drawable.lifetimeFrame;
    case eRotoPaintItemLifeTimeTypeFromStart:
        return time <= drawable.lifetimeFrame;
    case eRotoPaintItemLifeTimeTypeToEnd:
        return time >= drawable.lifetimeFrame;
    case eRotoPaintItemLifeTimeTypeCustom:
        return drawable.activated->getValueAtTime(time);
    }

    return false;
}
} // namespace

std::shared_ptr<const std::vector<U64>>
TexturePaintBase::computeFrameKeys(double firstFrame,
                                   double lastFrame,
                                   U64 nonPaint) const
{
    const NodePtr node = getNode();
    const RotoCurveContextPtr strokes = node ? node->getCurveContext() : RotoCurveContextPtr();
    if (!strokes || (getTextureMode() != eTextureModeAnimated) || strokes->getIgnoreItemLifetimes()) {
        return std::shared_ptr<const std::vector<U64>>();
    }
    for (const KnobIPtr& knob : getKnobs_mt_safe()) {
        if (!knob || !knob->isRenderHashed() || (knob->getName() == kTexturePaintParamBakeGeneration) || strokes->isItemProxyKnob(knob)) {
            continue;
        }
        if (knobDrawsByFrame(knob)) {
            return std::shared_ptr<const std::vector<U64>>();
        }
    }
    for (int i = 0; i < getNInputs(); ++i) {
        const EffectInstancePtr input = getInput(i);
        if (input && input->isFrameVaryingOrAnimated_Recursive()) {
            return std::shared_ptr<const std::vector<U64>>();
        }
    }
    std::vector<NodePtr> extra;
    appendExtraHashSources(&extra);
    for (const NodePtr& source : extra) {
        const EffectInstancePtr effect = source ? source->getEffectInstance() : EffectInstancePtr();
        if (effect && effect->isFrameVaryingOrAnimated_Recursive()) {
            return std::shared_ptr<const std::vector<U64>>();
        }
    }
    // In Animated mode a baked file holds one frame's image.
    std::vector<KnobStringPtr> records = getBaseRecordKnobs();
    records.push_back(_bakedOutput.lock());
    for (const KnobStringPtr& record : records) {
        if (record && !record->getValue().empty()) {
            return std::shared_ptr<const std::vector<U64>>();
        }
    }
    const RotoLayerPtr base = strokes->getBaseLayer();
    std::vector<FrameStep> steps;
    std::vector<FrameDrawable> drawables;
    if (base && !collectFrameSteps(base, &steps, &drawables)) {
        return std::shared_ptr<const std::vector<U64>>();
    }
    const U64 tree = strokes->getContentHash();
    const double first = std::ceil(firstFrame);
    const double last = std::max(first, std::floor(lastFrame));
    std::shared_ptr<std::vector<U64>> keys = std::make_shared<std::vector<U64>>();
    keys->reserve((std::size_t)(last - first) + 1);
    for (double frame = first; frame <= last; frame += 1.) {
        ContentHasher h;
        h.appendU64(nonPaint);
        std::vector<double> readFrames;
        for (const FrameStep& step : steps) {
            switch (step.kind) {
            case FrameStep::eOpen:
                h.appendI64(1);
                h.appendU64(step.value);
                break;
            case FrameStep::eClose:
                h.appendI64(2);
                break;
            case FrameStep::eDrawable: {
                const FrameDrawable& drawable = drawables[(std::size_t)step.value];
                if (!isDrawnAt(drawable, frame)) {
                    break;
                }
                h.appendI64(3);
                h.appendU64(drawable.hash);
                if (drawable.readsForeground) {
                    const double read = strokeSourceFrame(*drawable.item, frame);
                    if (read != frame) {
                        readFrames.push_back(read);
                    }
                }
                break;
            }
            }
        }
        // What another frame shows depends on every stroke drawn there.
        if (!readFrames.empty()) {
            h.appendU64(tree);
            for (double read : readFrames) {
                h.appendDouble(read);
            }
        }
        keys->push_back(h.finalize());
    }

    return keys;
} // TexturePaintBase::computeFrameKeys

std::shared_ptr<const std::vector<U64>>
TexturePaintBase::getFrameKeys(double firstFrame,
                               double lastFrame,
                               U64 nonPaint) const
{
    const NodePtr node = getNode();
    const RotoCurveContextPtr strokes = node ? node->getCurveContext() : RotoCurveContextPtr();
    if (!strokes) {
        return std::shared_ptr<const std::vector<U64>>();
    }
    const U64 tree = strokes->getContentHash();
    {
        std::lock_guard<std::mutex> lock(_frameKeysMutex);
        const FrameKeyMemo& memo = _frameKeyMemo;
        if (memo.valid && (memo.nonPaint == nonPaint) && (memo.strokes == tree) && (memo.firstFrame == firstFrame) && (memo.lastFrame == lastFrame)) {
            return memo.keys;
        }
    }
    const std::shared_ptr<const std::vector<U64>> keys = computeFrameKeys(firstFrame, lastFrame, nonPaint);
    // Kept only when the strokes are still the ones walked: an edit meanwhile may not show in them.
    if (strokes->getContentHash() == tree) {
        std::lock_guard<std::mutex> lock(_frameKeysMutex);
        _frameKeyMemo.nonPaint = nonPaint;
        _frameKeyMemo.strokes = tree;
        _frameKeyMemo.firstFrame = firstFrame;
        _frameKeyMemo.lastFrame = lastFrame;
        _frameKeyMemo.keys = keys;
        _frameKeyMemo.valid = true;
    }

    return keys;
}

bool
TexturePaintBase::getLiveTextureFrameVersions(double firstFrame,
                                              double lastFrame,
                                              std::shared_ptr<const std::vector<U64>>* versions) const
{
    {
        std::lock_guard<std::mutex> lock(_frameKeysMutex);
        if (_frameFreeze.active) {
            if ((_frameFreeze.firstFrame == firstFrame) && (_frameFreeze.lastFrame == lastFrame)) {
                *versions = _frameFreeze.versions;

                return true;
            }
            // Laid out over other frames than the frozen versions: versions of their own, which
            // no paint is written into.
            const double first = std::ceil(firstFrame);
            const double last = std::max(first, std::floor(lastFrame));
            std::shared_ptr<std::vector<U64>> own = std::make_shared<std::vector<U64>>();
            for (double frame = first; frame <= last; frame += 1.) {
                ContentHasher h;
                h.appendString("frozen elsewhere");
                h.appendU64(_frameFreeze.key);
                h.appendDouble(frame);
                own->push_back(h.finalize());
            }
            *versions = own;

            return true;
        }
    }
    U64 nonPaint = 0;
    if ((getTextureMode() != eTextureModeAnimated) || !getNonPaintDigest(&nonPaint)) {
        return false;
    }
    const std::shared_ptr<const std::vector<U64>> keys = getFrameKeys(firstFrame, lastFrame, nonPaint);
    if (!keys) {
        return false;
    }
    std::lock_guard<std::mutex> lock(_frameKeysMutex);
    if (_frameVersionsMemo && (_frameVersionsMemoKeys == keys)) {
        *versions = _frameVersionsMemo;

        return true;
    }
    std::shared_ptr<std::vector<U64>> resolved = std::make_shared<std::vector<U64>>(*keys);
    if (!_frameAliases.empty()) {
        for (U64& version : *resolved) {
            const std::map<U64, U64>::const_iterator alias = _frameAliases.find(version);
            if (alias != _frameAliases.end()) {
                version = alias->second;
            }
        }
    }
    _frameVersionsMemoKeys = keys;
    _frameVersionsMemo = resolved;
    *versions = resolved;

    return true;
}

bool
TexturePaintBase::freezeFrameVersion(const Node* node)
{
    const AppInstancePtr app = getApp();
    if (!node || !app || !app->getProject()) {
        return false;
    }
    double firstFrame = 0.;
    double lastFrame = 0.;
    app->getProject()->getFrameRange(&firstFrame, &lastFrame);
    std::shared_ptr<const std::vector<U64>> versions;
    U64 nonPaint = 0;
    if (!getLiveTextureFrameVersions(firstFrame, lastFrame, &versions) || !versions || versions->empty() || !getNonPaintDigest(&nonPaint)) {
        return false;
    }
    const std::shared_ptr<const std::vector<U64>> keys = getFrameKeys(firstFrame, lastFrame, nonPaint);
    if (!keys || (keys->size() != versions->size())) {
        return false;
    }
    const double first = std::ceil(firstFrame);
    const double last = std::max(first, std::floor(lastFrame));
    const double frame = std::min(last, std::max(first, std::floor(getCurrentTime())));
    const std::size_t index = std::min(versions->size() - 1, (std::size_t)(frame - first));
    {
        std::lock_guard<std::mutex> lock(_frameKeysMutex);
        _frameFreeze.active = true;
        _frameFreeze.firstFrame = firstFrame;
        _frameFreeze.lastFrame = lastFrame;
        _frameFreeze.index = index;
        _frameFreeze.frame = frame;
        _frameFreeze.key = (*keys)[index];
        _frameFreeze.version = (*versions)[index];
        _frameFreeze.versions = versions;
    }
    LiveTextureStore::instance().freezeAtFrame(node, (*versions)[index], frame);

    return true;
}

bool
TexturePaintBase::settleFrameFreeze(const std::shared_ptr<const std::vector<U64>>& newKeys,
                                    U64* version)
{
    std::lock_guard<std::mutex> lock(_frameKeysMutex);
    if (!_frameFreeze.active) {
        return false;
    }
    const FrameFreeze frozen = _frameFreeze;
    _frameFreeze = FrameFreeze();
    *version = frozen.version;
    const bool sameLayout = newKeys && (newKeys->size() == frozen.versions->size()) && (frozen.index < newKeys->size());
    if (!sameLayout) {
        retireFrameVersionLocked(frozen.version);

        return true;
    }
    const U64 key = (*newKeys)[frozen.index];
    if (key == frozen.key) {
        return true;
    }
    retireFrameVersionLocked(frozen.version);
    // The frames the stroke covers that showed the frozen frame's image now show what it was
    // painted into.
    _frameAliases[key] = frozen.version;
    _adoptedFrameVersions.insert(frozen.version);
    _frameVersionsMemo.reset();

    return true;
}

void
TexturePaintBase::retireFrameVersionLocked(U64 version)
{
    for (std::pair<const U64, U64>& alias : _frameAliases) {
        if (alias.second == version) {
            alias.second = freshFrameVersion(alias.first);
        }
    }
    // An unaliased key is its own version.
    if (_frameAliases.find(version) == _frameAliases.end()) {
        _frameAliases[version] = freshFrameVersion(version);
    }
    _adoptedFrameVersions.erase(version);
    _frameVersionsMemo.reset();
    ++liveAdoptCounters().frameVersionsRetired;
}

void
TexturePaintBase::forgetFrameAdoptions()
{
    std::lock_guard<std::mutex> lock(_frameKeysMutex);
    const std::set<U64> adopted = _adoptedFrameVersions;
    for (U64 version : adopted) {
        retireFrameVersionLocked(version);
    }
}

void
TexturePaintBase::appendNodeContentHash(ContentHasher& h) const
{
    h.appendU64(_strokeCommits.load());
}

void
TexturePaintBase::dropDirectPaintThrough(const RotoLayerPtr& session)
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
TexturePaintBase::getDirectPaintThroughPlateCountForTesting(const RotoLayerPtr& session) const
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
TexturePaintBase::clearDirectJournalsForTesting()
{
    std::list<std::shared_ptr<USDTexturePaintDirect>> paints;
    {
        std::lock_guard<std::mutex> lock(_directMutex);
        paints = _directPaints;
    }
    for (const std::shared_ptr<USDTexturePaintDirect>& direct : paints) {
        std::lock_guard<std::mutex> lock(direct->mutex);
        for (USDTexturePaintDirect::Laid& laid : direct->laid) {
            if (laid.live) {
                laid.journal = std::make_shared<DirectJournal>(laid.live->takeJournal());
                laid.live.reset();
            }
            if (laid.journal) {
                laid.journal->drop();
            }
        }
    }
}

bool
TexturePaintBase::paintDirectForTesting(const RotoLayerPtr& session,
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
TexturePaintBase::getDirectReplayCount() const
{
    return _directReplays.load();
}

quint64
TexturePaintBase::getDirectDeviceUndoCount() const
{
    return _directDeviceUndos.load();
}

bool
TexturePaintBase::isDirectSessionPublished(const RotoLayerPtr& session,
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
            if (published && published->syncing && !direct->replayOwed.load()) {
                // Its pen-up sync publishes it once landed; a paint now would only wait for it.
                return published->complete && (published->strokes == strokes);
            }

            return published && published->holds(strokes);
        }
    }

    return items.empty();
}

quint64
TexturePaintBase::getDirectPublishCountForTesting(const RotoLayerPtr& session,
                                                  double time,
                                                  ViewIdx view) const
{
    if (!session) {
        return 0;
    }
    const U64 key = getDirectPaintKey(session, nullptr, getTextureTime(time), view);
    std::lock_guard<std::mutex> lock(_directMutex);
    for (const std::shared_ptr<USDTexturePaintDirect>& direct : _directPaints) {
        if ((direct->key == key) && (direct->session == session.get())) {
            U64 publishes = 0;
            (void)direct->getPublished(&publishes);

            return publishes;
        }
    }

    return 0;
}

quint64
TexturePaintBase::getDirectPrivateReplayCount() const
{
    return _directPrivateReplays.load();
}

bool
TexturePaintBase::isDirectSessionPatchedLive(const RotoLayerPtr& session,
                                             double time,
                                             ViewIdx view) const
{
    if (!session || !_strokeFrozen.load() || (getSessionPaintModel(session) != ePaintModelDirect)) {
        return false;
    }

    // As rewriteFrozenTextures(), which writes only colour.
    return getPaintedPlane(getTextureTime(time), view).isColorLayer();
}

quint64
TexturePaintBase::getDirectLiveRestartCount() const
{
    return _directLiveRestarts.load();
}

quint64
TexturePaintBase::getDirectDabsLaidCount() const
{
    return _directDabsLaid.load();
}

TexturePaintBase::PaintMemoryStats
TexturePaintBase::getPaintMemoryStats()
{
    PaintMemoryStats stats;
    stats.journalBytes = DirectJournals::instance().bytes.load();
    stats.journalBudgetBytes = DirectJournals::instance().budget();

    std::lock_guard<std::mutex> nodesLock(paintNodes().mutex);
    for (TexturePaintBase* node : paintNodes().nodes) {
        ++stats.nodes;
        stats.renders += node->_renderCalls.load();
        stats.tileBuilds += node->_tileBuildCalls.load();
        stats.strokeCommits += node->_strokeCommits.load();
        stats.directReplays += node->_directReplays.load();
        stats.directPrivateReplays += node->_directPrivateReplays.load();
        stats.directLiveRestarts += node->_directLiveRestarts.load();
        stats.directDabsLaid += node->_directDabsLaid.load();
        stats.preparedResidentBytes += node->getResidentBaseBytes();
        std::list<std::shared_ptr<USDTexturePaintDirect>> directs;
        {
            std::lock_guard<std::mutex> lock(node->_directMutex);
            directs = node->_directPaints;
        }
        for (const std::shared_ptr<USDTexturePaintDirect>& direct : directs) {
            ++stats.directPaints;
            U64 publishes = 0;
            (void)direct->getPublished(&publishes);
            stats.directPublishes += publishes;
            // The baker holds this for a whole paint, which may wait on the main thread.
            std::unique_lock<std::mutex> lock(direct->mutex, std::try_to_lock);
            if (!lock.owns_lock()) {
                ++stats.directBusy;
                continue;
            }
            for (const std::pair<const double, std::unique_ptr<USDTexturePaintFrameBase>>& frameBase : direct->frameBases) {
                stats.baseResidentBytes += frameBase.second->pages->residentPageCount() * TexelPages::kPageBytes;
                if (frameBase.second->coverage) {
                    stats.coverageBytes += frameBase.second->coverage->byteSize();
                }
            }
            if (direct->base) {
                stats.baseResidentBytes += direct->base->residentPageCount() * TexelPages::kPageBytes;
            }
            if (direct->below) {
                stats.belowResidentBytes += direct->below->residentPageCount() * TexelPages::kPageBytes;
            }
            if (direct->pages) {
                stats.pagesResidentBytes += direct->pages->residentPageCount() * TexelPages::kPageBytes;
                stats.pagesSpilledBytes += direct->pages->spilledPageCount() * TexelPages::kPageBytes;
            }
            if (direct->coverage) {
                stats.coverageBytes += direct->coverage->byteSize();
            }
        }
    }

    return stats;
}

FramesNeededMap
TexturePaintBase::getFramesNeeded(double /*time*/,
                                  ViewIdx /*view*/)
{
    return FramesNeededMap();
}

void
TexturePaintBase::getRegionsOfInterest(double /*time*/,
                                       const RenderScale& /*scale*/,
                                       const RectD& /*outputRoD*/,
                                       const RectD& /*renderWindow*/,
                                       ViewIdx /*view*/,
                                       RoIMap* /*ret*/)
{
}

int
TexturePaintBase::getTileResolution() const
{
    return resolutionFromChoice(_tileResolution.lock(), kDefaultTileResolutionIndex);
}

int
TexturePaintBase::getBufferResolution() const
{
    return resolutionFromChoice(_bufferResolution.lock(), kDefaultBufferResolutionIndex);
}

double
TexturePaintBase::getTextureTime(double time) const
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
TexturePaintBase::getBakeFrames(int* first,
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
TexturePaintBase::hasFrameToken(const std::string& pattern)
{
    const std::vector<std::string> views;

    return expandFrame(pattern, views, 1) != expandFrame(pattern, views, 2);
}

bool
TexturePaintBase::bakedFilePath(const std::string& pattern,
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
TexturePaintBase::recordFrame(double time,
                              int firstFrame,
                              int lastFrame) const
{
    if (getTextureMode() != eTextureModeAnimated) {
        return firstFrame;
    }

    return std::clamp((int)std::floor(time + 0.5), firstFrame, std::max(firstFrame, lastFrame));
}

TexturePaintBase::OutputModeEnum
TexturePaintBase::getOutputMode() const
{
    KnobChoicePtr knob = _outputMode.lock();

    return (knob && (knob->getValue() == (int)eOutputModePaintOnly)) ? eOutputModePaintOnly : eOutputModeOverBase;
}

std::string
TexturePaintBase::paintOnlyPattern(const std::string& pattern)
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

TexturePaintBase::FootprintEnum
TexturePaintBase::getFootprint() const
{
    KnobChoicePtr knob = _footprint.lock();

    return (knob && (knob->getValue() == (int)eFootprintView)) ? eFootprintView : eFootprintSurface;
}

TexturePaintBase::PaintModelEnum
TexturePaintBase::getPaintModel() const
{
    KnobChoicePtr knob = _paintModel.lock();

    return (knob && (knob->getValue() == (int)ePaintModelDirect)) ? ePaintModelDirect : ePaintModelBuffer;
}

TexturePaintBase::TextureModeEnum
TexturePaintBase::getTextureMode() const
{
    KnobChoicePtr knob = _textureMode.lock();

    return (knob && (knob->getValue() == (int)eTextureModeAnimated)) ? eTextureModeAnimated : eTextureModeStatic;
}

RotoLayerPtr
TexturePaintBase::addSession(const SceneRaster::ExplicitCamera& camera)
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
TexturePaintBase::getSessionOf(const RotoItem& item)
{
    RotoLayerPtr layer = item.getParentLayer();

    while (layer && (layer->getHierarchyLevel() > 1)) {
        layer = layer->getParentLayer();
    }
    if (!layer || (layer->getHierarchyLevel() != 1) || !sessionKnob<KnobBool>(layer, kTexturePaintSessionParamFrozen)) {
        return RotoLayerPtr();
    }

    return layer;
}

bool
TexturePaintBase::isPaintTreeRoot(const RotoLayer& layer) const
{
    return (layer.getHierarchyLevel() == 1) && layer.getHostKnobByName(kTexturePaintSessionParamFrozen);
}

NodePtr
TexturePaintBase::findSessionView(const RotoLayer* session) const
{
    std::lock_guard<std::mutex> lock(_viewsMutex);
    std::map<const RotoLayer*, SessionView>::const_iterator found = _views.find(session);

    return ((found != _views.end()) && !found->second.session.expired()) ? found->second.node : NodePtr();
}

NodePtr
TexturePaintBase::getPaintTreeSourceFor(const RotoDrawableItem& item) const
{
    RotoLayerPtr session = getSessionOf(item);

    // Strokes merged over nothing are the paint by itself, which then lands over the texture at
    // its own resolution rather than replacing it with the view resampled to the buffer's.
    if (!session || sessionPaintsAlone(*session)) {
        return NodePtr();
    }

    return findSessionView(session.get());
}

namespace {
void
collectStrokes(const RotoLayer& layer,
               std::vector<RotoStrokeItemPtr>* strokes)
{
    for (const RotoItemPtr& item : layer.getItems_mt_safe()) {
        if (const RotoLayerPtr child = std::dynamic_pointer_cast<RotoLayer>(item)) {
            collectStrokes(*child, strokes);
        } else if (const RotoStrokeItemPtr stroke = std::dynamic_pointer_cast<RotoStrokeItem>(item)) {
            strokes->push_back(stroke);
        }
    }
}
} // namespace

bool
TexturePaintBase::sessionPaintsAlone(const RotoLayer& session) const
{
    const NodePtr node = getNode();
    KnobLayerSelect* layerKnob = node ? dynamic_cast<KnobLayerSelect*>(node->getLayerKnob().get()) : 0;
    const std::string target = layerKnob ? layerKnob->getLayer() : std::string(kNatronColorLayerID);
    // Only the colour plane is sure to carry the alpha that says how much of the texture is covered.
    if (!ImageLayerDesc::isColorLayer(target)) {
        return false;
    }
    std::vector<RotoStrokeItemPtr> strokes;
    collectStrokes(session, &strokes);
    for (const RotoStrokeItemPtr& stroke : strokes) {
        switch (stroke->getBrushType()) {
        case eRotoStrokeTypeBlur:
        case eRotoStrokeTypeSharpen:
        case eRotoStrokeTypeSmear:
        case eRotoStrokeTypeDodge:
        case eRotoStrokeTypeBurn:
            return false;
        case eRotoStrokeTypeClone:
        case eRotoStrokeTypeReveal: {
            // "foreground" clones what lies under the stroke, the view included.
            const KnobChoicePtr source = stroke->getBrushSourceTypeKnob();
            if (source && (source->getValue() == 0)) {
                return false;
            }
            break;
        }
        default:
            break;
        }
    }

    return true;
}

NodePtr
TexturePaintBase::getPaintTreeRevealSource(const RotoDrawableItem& item,
                                           int sourceEntry) const
{
    // "background" is the session's own view of the base texture.
    if (sourceEntry == 1) {
        const RotoLayerPtr session = getSessionOf(item);

        return session ? findSessionView(session.get()) : NodePtr();
    }
    const RotoLayerPtr session = getSessionOf(item);
    const int inputNb = sourceEntryToInput(sourceEntry);

    return (session && (inputNb >= 0)) ? findThroughView(session.get(), inputNb) : NodePtr();
}

NodePtr
TexturePaintBase::findThroughView(const RotoLayer* session,
                                  int inputNb) const
{
    std::lock_guard<std::mutex> lock(_viewsMutex);
    std::map<std::pair<const RotoLayer*, int>, SessionView>::const_iterator found = _throughViews.find(std::make_pair(session, inputNb));

    return ((found != _throughViews.end()) && !found->second.session.expired()) ? found->second.node : NodePtr();
}

std::string
TexturePaintBase::throughWarningText(const NodePtr& input,
                                     const std::string& reason)
{
    return QString::fromUtf8("%1: %2").arg(QString::fromStdString(input->getLabel_mt_safe()), QString::fromStdString(reason)).toStdString();
}

void
TexturePaintBase::collectBufferThroughWarnings(std::vector<std::string>* warnings) const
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
TexturePaintBase::syncThroughView(const RotoLayerPtr& session,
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
    view->setPrimPattern(getPrimPatternExpression());
    view->setProjection(through.getProjection());
    view->setCameraPath(through.camera.getPath());
    view->setFitMode(through.getFitMode());
    view->endChanges();

    const NodePtr scene = getNode()->getInput(meshInput());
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
    connectThroughViewCamera(viewNode);
}

void
TexturePaintBase::connectThroughViewCamera(const NodePtr& viewNode) const
{
    if (cameraInput() == meshInput()) {
        return;
    }
    if (viewNode->getNInputs() <= kUSDTexturePaintThroughViewInputCamera) {
        return;
    }
    const NodePtr camera = getNode()->getInput(cameraInput());
    if (viewNode->getInput(kUSDTexturePaintThroughViewInputCamera) != camera) {
        viewNode->disconnectInput(kUSDTexturePaintThroughViewInputCamera);
        if (camera) {
            viewNode->connectInputBase(camera, kUSDTexturePaintThroughViewInputCamera);
        }
    }
}

bool
TexturePaintBase::reconcileThroughViews()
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
        if (!sessionKnob<KnobBool>(session, kTexturePaintSessionParamFrozen)) {
            continue;
        }
        for (int i = 0; i < paintThroughInputs().second; ++i) {
            const int inputNb = paintThroughInputs().first + i;
            if (!getNode()->getInput(inputNb)) {
                continue;
            }
            NodePtr viewNode = findThroughView(session.get(), inputNb);
            if (!viewNode) {
                CreateNodeArgs args(throughViewPluginId(), NodeCollectionPtr());
                args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
                args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
                args.setProperty<bool>(kCreateNodeArgsPropTrustPluginID, true);
                args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName,
                                              getNode()->getScriptName_mt_safe() + "_" + session->getScriptName() + "_" + getInputLabel(inputNb) + "View");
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
} // TexturePaintBase::reconcileThroughViews

void
TexturePaintBase::syncSessionView(const RotoLayerPtr& session,
                                  const NodePtr& viewNode)
{
    USDTexturePaintView* view = viewNode ? dynamic_cast<USDTexturePaintView*>(viewNode->getEffectInstance().get()) : 0;
    SceneRaster::ExplicitCamera camera;

    if (!view || !getSessionCamera(session, &camera)) {
        return;
    }
    view->beginChanges();
    view->setCamera(camera);
    view->setPrimPattern(getPrimPatternExpression());
    view->setUvPrimvar(getUvPrimvar());
    const AppInstancePtr app = getApp();
    const double now = (app && app->getTimeLine()) ? (double)app->getTimeLine()->currentFrame() : 1.;
    view->setBase(getViewBaseFiles(getTextureTime(now)), getTileResolution());
    view->setPaintOnly(getOutputMode() == eOutputModePaintOnly);
    view->endChanges();

    const NodePtr scene = getNode()->getInput(meshInput());
    if (viewNode->getInput(0) != scene) {
        viewNode->disconnectInput(0);
        if (scene) {
            viewNode->connectInputBase(scene, 0);
        }
    }
}

NodePtr
TexturePaintBase::ensureSessionView(const RotoLayerPtr& session,
                                    bool* created)
{
    *created = false;
    if (!session || (session->getHierarchyLevel() != 1) || !sessionKnob<KnobBool>(session, kTexturePaintSessionParamFrozen)) {
        return NodePtr();
    }
    NodePtr viewNode = findSessionView(session.get());
    if (!viewNode) {
        AppInstancePtr app = getApp();
        if (!app) {
            return NodePtr();
        }
        CreateNodeArgs args(sessionViewPluginId(), NodeCollectionPtr());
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
} // TexturePaintBase::ensureSessionView

NodePtr
TexturePaintBase::getSessionView(const RotoLayerPtr& session)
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
TexturePaintBase::syncSessionViews()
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
TexturePaintBase::quitBackgroundWork(bool blocking)
{
    stopPenUpSyncJobs(*_penUpSyncs);
    stopPaintPrepare(true);
    // Before the paints are dropped, so that the last reference to a Direct paint, and with it its
    // device objects, goes on this thread rather than the job's.
    if (blocking) {
        joinPenUpSyncJobs(*_penUpSyncs, true);
    }
    if (_strokeFrozen.exchange(false)) {
        _strokeFrozenByEdit = false;
        forgetLiveTextureAddress();
        U64 frameVersion = 0;
        (void)settleFrameFreeze(std::shared_ptr<const std::vector<U64>>(), &frameVersion);
        _directWake->frozenNode = nullptr;
        const Node* const frozen = _frozenNode.exchange(nullptr);
        LivePaintFeed::instance().setDrain(frozen, nullptr);
        (void)LiveTextureStore::instance().thaw(frozen);
        ++_strokeCommits;
        if (const NodePtr node = getNode()) {
            node->markHashDirty();
        }
    }
    std::list<std::shared_ptr<USDTexturePaintDirect>> paints;
    {
        std::lock_guard<std::mutex> lock(_directMutex);
        paints.swap(_directPaints);
        if (_preparedDirect) {
            paints.push_back(_preparedDirect);
            _preparedDirect.reset();
        }
    }
    paints.clear();
    _directPainting = nullptr;
    _directWake->penDown = false;
    _directCatchUpPosted = false;
    // The request they hold is dropped with its paint. A project close quits from a watcher
    // thread, but only a delete, on the main thread, can be undone.
    const QCoreApplication* qapp = QCoreApplication::instance();
    if (qapp && (QThread::currentThread() == qapp->thread())) {
        _directDirty = false;
        _directFinal = false;
        _directRelease.reset();
    }
    if (!_baker) {
        return;
    }
    // Even a blocking quit does not wait: the bake's work keeps the node alive until it returns,
    // and Node::deactivate() calls this on the main thread.
    _baker->requestStop(true);
    ++_directStops;
    wakeDirectPaint();
    std::lock_guard<std::mutex> lock(_pendingSessionBakesMutex);
    _pendingSessionBakes.clear();
}

void
TexturePaintBase::onScriptNameChanged(const std::string& fullyQualifiedName)
{
    USDTexturePaintFileQueue::setOwnerName(_bakeOwnerId, fullyQualifiedName);
    NativeEffectBase::onScriptNameChanged(fullyQualifiedName);
}

void
TexturePaintBase::setUndoCommandSinkForTesting(const std::function<void(const UndoCommandPtr&)>& sink)
{
    _undoSinkForTesting = sink;
}

void
TexturePaintBase::onInputChanged(int inputNo)
{
    // The tiles a preparation laid resident hold the input as it was.
    cancelPaintPrepare();
    std::shared_ptr<USDTexturePaintDirect> prepared;
    {
        std::lock_guard<std::mutex> lock(_directMutex);
        prepared.swap(_preparedDirect);
    }
    prepared.reset();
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
TexturePaintBase::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleCameraMenuRefresh();
}

void
TexturePaintBase::scheduleSessionViewsSync()
{
    if (_viewsSyncPending.exchange(true)) {
        return;
    }
    QMetaObject::invokeMethod(this, [this]() {
        _viewsSyncPending = false;
        syncSessionViews(); }, Qt::QueuedConnection);
}

void
TexturePaintBase::scheduleCameraMenuRefresh()
{
    if (_cameraMenuRefreshPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
    QMetaObject::invokeMethod(this, [this]() {
        _cameraMenuRefreshPending = false;
        for (int i = 0; i < paintThroughInputs().second; ++i) {
            (void)refreshPaintThroughCameraMenu(paintThroughInputs().first + i);
        } }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
TexturePaintBase::refreshPaintThroughCameraMenu(int inputNb)
{
    const int index = inputNb - paintThroughInputs().first;
    if ((index < 0) || (index >= paintThroughInputs().second)) {
        return std::shared_ptr<SceneMenuJob>();
    }
    SceneMenuRefresh& refresh = _cameraMenuRefresh[index];
    bool noViewer = false;
    const SceneEvaluationContext viewerContext = refresh.getContext(this, &noViewer);
    const EffectInstancePtr input = getInput(cameraInput());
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
TexturePaintBase::applyPaintThroughCameraMenu(int inputNb,
                                              const std::shared_ptr<SceneMenuJob>& job)
{
    const int index = inputNb - paintThroughInputs().first;
    if ((index < 0) || (index >= paintThroughInputs().second) || !_cameraMenuRefresh[index].take(job)) {
        return;
    }
    const SceneMenuJob::Result result = job->getResult();
    _paintThrough[index].camera.refreshMenu(result.lists.empty() ? std::vector<std::string>() : result.lists[0], true, result.unsearched, job->hasNoViewer());
}

bool
TexturePaintBase::knobChanged(KnobI* k,
                              ValueChangedReasonEnum reason,
                              ViewSpec view,
                              double time,
                              bool originatedFromMainThread)
{
    std::vector<KnobIPtr> viewKnobs = getSourceKnobs();
    viewKnobs.push_back(_tileResolution.lock());
    for (const KnobOutputFilePtr& path : getBasePathKnobs()) {
        viewKnobs.push_back(path);
    }
    viewKnobs.push_back(_bakeOutputPath.lock());
    if (k && (std::find_if(viewKnobs.begin(), viewKnobs.end(), [k](const KnobIPtr& knob) {
                  return knob.get() == k;
              })
              != viewKnobs.end())) {
        syncSessionViews();
    }
    // Whether a session's strokes start from its view depends on the plane they paint.
    if (k && (k == getNode()->getLayerKnob().get())) {
        if (const RotoContextPtr context = getNode()->getRotoContext()) {
            context->refreshRotoPaintTree();
        }
    }
    for (int i = 0; k && (i < paintThroughInputs().second); ++i) {
        const PaintThrough::Knobs& through = _paintThrough[i];
        if ((k == through.projection.lock().get()) || (k == through.camera.path.lock().get()) || (k == through.fitMode.lock().get())) {
            syncSessionViews();
            break;
        }
    }
    for (int i = 0; i < paintThroughInputs().second; ++i) {
        bool menuStale = false;
        if (k && _paintThrough[i].camera.knobChanged(k, reason, &menuStale)) {
            if (menuStale) {
                (void)refreshPaintThroughCameraMenu(paintThroughInputs().first + i);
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
            std::vector<KnobOutputFilePtr> paths = getBasePathKnobs();
            paths.push_back(_bakeOutputPath.lock());
            for (const KnobOutputFilePtr& path : paths) {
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
    bool paintRet = false;
    if (k && _paintInteract) {
        const RotoToolEnum toolBefore = _paintInteract->selectedTool;
        if (_paintInteract->onKnobChanged(k, time, &paintRet)) {
            if (_viewInteract && (_paintInteract->selectedTool != toolBefore)) {
                _viewInteract->onToolChanged(time);
                if (!USDTexturePaintInteract::isPaintBrushTool((int)_paintInteract->selectedTool)) {
                    cancelPaintPrepare();
                } else if (!USDTexturePaintInteract::isPaintBrushTool((int)toolBefore)) {
                    SceneRaster::ExplicitCamera camera;
                    ViewIdx lastView(0);
                    bool asked = false;
                    {
                        std::lock_guard<std::mutex> lock(_prepare->mutex);
                        asked = _prepare->asked;
                        camera = _prepare->request.camera;
                        lastView = _prepare->request.view;
                    }
                    if (asked) {
                        requestPaintPrepare(camera, time, lastView);
                    }
                }
            }

            return paintRet;
        }
    }

    return NativeEffectBase::knobChanged(k, reason, view, time, originatedFromMainThread);
}

USDTexturePaintBaker*
TexturePaintBase::getBaker()
{
    if (!_baker) {
        _baker.reset(new USDTexturePaintBaker);
        _bakerThread = _baker.get();
        // After the last completion, once the baker no longer counts as baking.
        QObject::connect(_baker.get(), &USDTexturePaintBaker::idle, this, [this]() { settlePaintIdle(); });
    }

    return _baker.get();
}

bool
TexturePaintBase::isBaking() const
{
    if (!_baker) {
        return false;
    }
    // The paint waiting for a held pen stays on the baker until the pen lifts, yet has nothing left to do.
    return _baker->getPendingCount() > (isDirectPaintAwaitingPen() ? 1 : 0);
}

bool
TexturePaintBase::isDirectPaintAwaitingPen() const
{
    // A stop drops the waiting paint's count before the paint has seen it.
    return _directWake->awaitingPen.load() == (_directStops.load() + 1);
}

bool
TexturePaintBase::isShowingBakeProgress() const
{
    return _baker && _baker->isShowingProgress();
}

quint64
TexturePaintBase::getBakeGeneration() const
{
    return _baker ? _baker->getGeneration() : 0;
}

bool
TexturePaintBase::isPaintIdle() const
{
    return !_strokeFrozen.load() && isPaintWorkIdle();
}

bool
TexturePaintBase::isPaintWorkIdle() const
{
    if (_paintInteract && _paintInteract->isPaintStrokePending()) {
        return false;
    }
    // A bake whose completion runs now is done with.
    const bool baking = _baker && (_baker->getPendingCount() > _bakeCompletions.load());
    if (baking || _directCatchUpPosted.load() || _directWake->penDown.load() || _directPainting.load()) {
        return false;
    }

    // A paint quitBackgroundWork() dropped never completes.
    const bool queued = _directQueued && (_directQueuedStops == _directStops.load());

    return !queued && !_directDirty && !_directFinal && _directRelease.expired() && !_directLandQueued;
}

bool
TexturePaintBase::isPaintSynced() const
{
    if (!isPaintIdle()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(_penUpSyncs->mutex);

    return _penUpSyncs->running == 0;
}

void
TexturePaintBase::setPenUpSyncDelayForTesting(int ms)
{
    gPenUpSyncDelayMs = std::max(0, ms);
}

void
TexturePaintBase::setPenUpSyncShownHoldForTesting(int ms)
{
    gPenUpSyncShownHoldMs = (ms < 0) ? kPenUpSyncShownHoldMs : ms;
}

bool
TexturePaintBase::awaitPaintSync(const std::function<bool()>& aborted) const
{
    const QCoreApplication* qapp = QCoreApplication::instance();
    if (gPaintingPenUp || (qapp && (QThread::currentThread() == qapp->thread()))) {
        return true;
    }
    struct Awaiting {
        std::atomic<int>& awaited;
        explicit Awaiting(std::atomic<int>& count)
            : awaited(count)
        {
            ++awaited;
        }
        ~Awaiting() { --awaited; }
    } const awaiting(_penUpSyncs->awaited);
    std::unique_lock<std::mutex> lock(_penUpSyncs->mutex);
    while (_penUpSyncs->running > 0) {
        if (aborted && aborted()) {
            return false;
        }
        _penUpSyncs->landed.wait_for(lock, std::chrono::milliseconds(10));
    }

    return true;
}

namespace {
// A node's sync worker, until a stop. Each sync that landed is handed to onMain on the main thread:
// whether the pages lost the paint and whether every rewrite was whole.
void
runPenUpSyncs(const std::shared_ptr<TexturePaintPenUpSyncs>& syncs,
              TexturePaintPenUpSyncs::Job* job,
              const std::function<void(bool lost, bool whole)>& onMain)
{
    // Kept from one sync to the next while they need about as much.
    TexelSplat::PageSyncBuffers buffers;
    const TexelSplat::PageSyncBuffersLent lent(buffers);
    const quint64 at = job->stops;
    const TexturePaintPenUpSyncs& counts = *syncs;
    const std::function<bool()> stopped = [&counts, at]() -> bool {
        return counts.stops.load() != at;
    };
    std::unique_lock<std::mutex> lock(syncs->jobsMutex);
    for (;;) {
        syncs->queued.wait(lock, [&]() { return !job->queue.empty() || stopped(); });
        if (stopped()) {
            break;
        }
        std::unique_ptr<TexturePaintPenUpSyncs::Work> work = std::move(job->queue.front());
        job->queue.pop_front();
        lock.unlock();
        paintPhaseCounters().syncStartedAtNs = steadyNowNs();
        const std::chrono::steady_clock::time_point until = std::chrono::steady_clock::now() + std::chrono::milliseconds(work->delayMs);
        while (!stopped() && (std::chrono::steady_clock::now() < until)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        const int holdMs = gPenUpSyncShownHoldMs.load();
        if (work->finalSequence && (holdMs > 0)) {
            const quint64 heldFrom = steadyNowNs();
            // A paint after the stroke's last is the next stroke's, which lands the sync itself, and
            // a reader waiting on the sync would wait out the hold too.
            const USDTexturePaintDirect& direct = *work->direct;
            const quint64 paintFrom = work->paintFromNs;
            const std::function<bool()> released = [&stopped, &direct, paintFrom, &counts]() -> bool {
                return stopped() || (direct.paintFromNs.load() != paintFrom) || (counts.awaited.load() > 0);
            };
            (void)LivePaintFeed::instance().awaitFinalShown(work->finalSequence, std::chrono::milliseconds(holdMs), released);
            paintPhaseCounters().syncShownHoldNs = steadyNowNs() - heldFrom;
        } else {
            paintPhaseCounters().syncShownHoldNs = 0;
        }
        bool lost = false;
        const bool landed = !stopped() && landPenUpSyncs(*work->direct, work->node, work->untiledTile, stopped, &lost);
        const quint64 ticket = work->ticket;
        // Released before the sync counts as ended, so that nothing waiting on it sees the paint
        // still held.
        work.reset();
        const bool whole = endPenUpSync(*syncs, ticket);
        if (buffers.texels.capacity() > 2 * buffers.texels.size()) {
            std::vector<float>().swap(buffers.texels);
            std::vector<std::uint8_t>().swap(buffers.laid);
        }
        QCoreApplication* qapp = QCoreApplication::instance();
        if (qapp && landed) {
            QMetaObject::invokeMethod(qapp, [onMain, lost, whole]() { onMain(lost, whole); }, Qt::QueuedConnection);
        }
        lock.lock();
    }
    std::deque<std::unique_ptr<TexturePaintPenUpSyncs::Work>> refused;
    refused.swap(job->queue);
    lock.unlock();
    for (std::unique_ptr<TexturePaintPenUpSyncs::Work>& work : refused) {
        const quint64 ticket = work->ticket;
        work.reset();
        (void)endPenUpSync(*syncs, ticket);
    }
    lock.lock();
    job->done.store(true);
}
} // namespace

void
TexturePaintBase::landedPenUpSync(bool lost,
                                  bool whole)
{
    // The stored textures lack what the pages lack, or what a rewrite skipped: the node moves to an
    // address of its own.
    if (lost || !whole) {
        ++(lost ? liveAdoptCounters().syncLost : liveAdoptCounters().syncIncomplete);
        forgetLiveTextureAddress();
        forgetFrameAdoptions();
        incrHashAndEvaluate(true, false);
    }
    if (lost) {
        scheduleDirectCatchUp();
    }
    pollPaintSynced();
}

void
TexturePaintBase::startPenUpSync(const std::shared_ptr<USDTexturePaintDirect>& direct,
                                 quint64 stops)
{
    const KnobIntPtr outputTile = _outputTile.lock();
    std::unique_ptr<TexturePaintPenUpSyncs::Work> work(new TexturePaintPenUpSyncs::Work);
    work->direct = direct;
    work->node = _frozenNode.load();
    work->untiledTile = outputTile ? outputTile->getValue() : 1001;
    work->delayMs = gPenUpSyncDelayMs.load();
    work->finalSequence = direct->finalSequence.exchange(0);
    work->paintFromNs = direct->paintFromNs.load();
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
    const std::function<void(bool, bool)> onMain = [weak](bool lost, bool whole) {
        if (const std::shared_ptr<TexturePaintBase> self = weak.lock()) {
            self->landedPenUpSync(lost, whole);
        }
    };
    const std::shared_ptr<TexturePaintPenUpSyncs> shared = _penUpSyncs;
    TexturePaintPenUpSyncs& syncs = *_penUpSyncs;

    joinPenUpSyncJobs(syncs, false);
    std::lock_guard<std::mutex> lock(syncs.jobsMutex);
    if (syncs.stops.load() != stops) {
        return;
    }
    {
        std::lock_guard<std::mutex> counting(syncs.mutex);
        work->ticket = beginPenUpSyncLocked(syncs, gPenUpTicket);
    }
    if (syncs.jobs.empty() || (syncs.jobs.back().stops != stops) || syncs.jobs.back().done.load()) {
        syncs.jobs.emplace_back();
        TexturePaintPenUpSyncs::Job* const job = &syncs.jobs.back();
        job->stops = stops;
        try {
            job->thread = std::thread([shared, job, onMain]() { runPenUpSyncs(shared, job, onMain); });
        } catch (const std::system_error&) {
            syncs.jobs.pop_back();
            (void)endPenUpSync(syncs, work->ticket);

            return;
        }
        ++gPenUpSyncJobs;
    }
    syncs.jobs.back().queue.push_back(std::move(work));
    syncs.queued.notify_all();
}

int
TexturePaintBase::getPenUpSyncJobCountForTesting()
{
    return gPenUpSyncJobs.load();
}

namespace {
std::atomic<int> gResidentSliceDelayMs { 0 };
std::atomic<int> gResidentGraceMs { 5000 };

// What names a tile file's content as uploaded: its path, its stamp on disk and the tile's size; 0 when it is gone.
std::uint64_t
residentIdentity(const std::string& path,
                 int size)
{
    const FileIdentity file = FileStampRegistry::statNow(path);
    if (!file.exists) {
        return 0;
    }
    ContentHasher hasher;
    hasher.appendString(path);
    hasher.appendI64(file.mtimeSec);
    hasher.appendI64(file.mtimeNsec);
    hasher.appendU64(file.size);
    hasher.appendU64(file.inode);
    hasher.appendI64(size);

    return hasher.finalize();
}

// Takes direct's resident tiles off its device and gives their budget back.
void
dropResidentTiles(const std::shared_ptr<USDTexturePaintDirect>& direct)
{
    const std::shared_ptr<DirectResidents> residents = direct ? direct->residents : std::shared_ptr<DirectResidents>();
    if (!residents) {
        return;
    }
    std::vector<std::pair<int, int>> tiles;
    {
        std::lock_guard<std::mutex> lock(residents->mutex);
        for (const std::pair<const int, std::uint64_t>& tile : residents->identities) {
            tiles.emplace_back(tile.first, 0);
        }
    }
    TexelSplat::Context context;
    context.device = direct->device;
    TexelSplat::dropResidentBases(context, tiles);
    residents->forget();
}
} // namespace

void
TexturePaintBase::setResidentSliceDelayForTesting(int ms)
{
    gResidentSliceDelayMs = ms;
}

void
TexturePaintBase::setResidentGraceForTesting(int ms)
{
    gResidentGraceMs = ms;
}

void
TexturePaintBase::stopPaintPrepareForTesting()
{
    stopPaintPrepare(false);
}

bool
TexturePaintBase::isPaintPrepared() const
{
    return _prepare->prepared.load() && (!_prepare->awaitsView.load() || _prepare->shown.load());
}

bool
TexturePaintBase::isPaintPrepareWorkDone() const
{
    return _prepare->prepared.load();
}

bool
TexturePaintBase::isPaintPrepareActive() const
{
    std::lock_guard<std::mutex> lock(_prepare->mutex);

    return _prepare->active;
}

quint64
TexturePaintBase::getPaintPrepareGeneration() const
{
    return _prepare->generation.load();
}

void
TexturePaintBase::notePaintPrepareShown(quint64 generation)
{
    {
        std::lock_guard<std::mutex> lock(_prepare->mutex);
        if ((_prepare->generation.load() != generation) || !_prepare->prepared.load()) {
            return;
        }
        _prepare->shown = true;
    }
    pollPaintPrepared();
}

std::uint64_t
TexturePaintBase::getResidentBaseBytes() const
{
    std::vector<std::shared_ptr<USDTexturePaintDirect>> directs;
    {
        std::lock_guard<std::mutex> lock(_directMutex);
        directs.assign(_directPaints.begin(), _directPaints.end());
        if (_preparedDirect) {
            directs.push_back(_preparedDirect);
        }
    }
    std::uint64_t bytes = 0;
    for (const std::shared_ptr<USDTexturePaintDirect>& direct : directs) {
        if (const std::shared_ptr<DirectResidents> residents = direct->residents) {
            std::lock_guard<std::mutex> lock(residents->mutex);
            bytes += residents->bytes;
        }
    }

    return bytes;
}

void
TexturePaintBase::requestPaintPrepare(const SceneRaster::ExplicitCamera& camera,
                                      double time,
                                      ViewIdx view,
                                      bool depthOnly,
                                      bool shownInView)
{
    const NodePtr node = getNode();
    if (!node || !node->isActivated() || (getPaintModel() != ePaintModelDirect)) {
        return;
    }
    // A hover may come before anything drew the brush and made the view interact.
    USDTexturePaintInteract* const viewInteract = getViewInteract();
    TexturePaintPrepareRequest request;
    request.camera = camera;
    request.time = getTextureTime(time);
    request.view = view;
    request.depthOnly = depthOnly;
    request.session = viewInteract->wouldReuseSession(camera);
    if (!request.session) {
        request.belowKey = getPreparedBelowKey(aboveAllSessions(), request.time, view);
    }
    TexturePaintPrepare& prepare = *_prepare;
    {
        std::lock_guard<std::mutex> lock(prepare.mutex);
        if (prepare.closed) {
            return;
        }
        const TexturePaintPrepareRequest& last = prepare.request;
        const bool same = (last.time == request.time) && (last.view == request.view) && (last.session == request.session)
            && (last.belowKey == request.belowKey) && USDTexturePaintInteract::sameCamera(last.camera, request.camera)
            && (!last.depthOnly || depthOnly);
        if (same && (prepare.active || prepare.prepared.load())) {
            return;
        }
        prepare.request = request;
        prepare.asked = true;
        prepare.pending = true;
        prepare.active = true;
        prepare.dropDue = false;
        prepare.prepared = false;
        prepare.awaitsView = shownInView;
        prepare.shown = false;
        ++prepare.generation;
        // A stop running starts the thread for it once it has joined the last one.
        if ((prepare.stopping == 0) && !prepare.thread.joinable()) {
            prepare.thread = std::thread([this]() { runPaintPrepare(); });
        }
    }
    prepare.wake.notify_all();
    pollPaintPrepared();
}

void
TexturePaintBase::cancelPaintPrepare()
{
    TexturePaintPrepare& prepare = *_prepare;
    {
        std::lock_guard<std::mutex> lock(prepare.mutex);
        prepare.pending = false;
        prepare.active = false;
        prepare.prepared = false;
        prepare.shown = false;
        ++prepare.generation;
        prepare.dropDue = !prepare.target.expired();
        prepare.dropAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(gResidentGraceMs.load());
    }
    prepare.wake.notify_all();
    pollPaintPrepared();
}

void
TexturePaintBase::closePaintPrepare()
{
    stopPaintPrepare(true);
}

void
TexturePaintBase::reopenPaintPrepare()
{
    TexturePaintPrepare& prepare = *_prepare;
    std::lock_guard<std::mutex> lock(prepare.mutex);
    prepare.closed = false;
}

void
TexturePaintBase::stopPaintPrepare(bool close)
{
    TexturePaintPrepare& prepare = *_prepare;
    std::thread thread;
    std::shared_ptr<USDTexturePaintDirect> target;
    {
        std::lock_guard<std::mutex> lock(prepare.mutex);
        ++prepare.stopping;
        if (close) {
            prepare.closed = true;
        }
        prepare.pending = false;
        prepare.active = false;
        prepare.prepared = false;
        prepare.shown = false;
        prepare.dropDue = false;
        ++prepare.generation;
        thread.swap(prepare.thread);
        target = prepare.target.lock();
        prepare.target.reset();
    }
    prepare.wake.notify_all();
    if (thread.joinable()) {
        if (thread.get_id() == std::this_thread::get_id()) {
            thread.detach();
        } else {
            thread.join();
        }
    }
    dropResidentTiles(target);
    {
        std::lock_guard<std::mutex> lock(prepare.mutex);
        --prepare.stopping;
        // A request that came during the stop runs now.
        if ((prepare.stopping == 0) && prepare.pending && !prepare.closed && !prepare.thread.joinable()) {
            prepare.thread = std::thread([this]() { runPaintPrepare(); });
        }
    }
}

void
TexturePaintBase::runPaintPrepare()
{
    TexturePaintPrepare& prepare = *_prepare;
    // A stop swaps the thread out, or detaches it when the thread stops itself.
    const auto stopped = [&prepare]() {
        return (prepare.stopping > 0) || (prepare.thread.get_id() != std::this_thread::get_id());
    };
    for (;;) {
        TexturePaintPrepareRequest request;
        quint64 generation = 0;
        std::shared_ptr<USDTexturePaintDirect> expired;
        {
            std::unique_lock<std::mutex> lock(prepare.mutex);
            while (!stopped() && !prepare.pending) {
                if (!prepare.dropDue) {
                    prepare.wake.wait(lock);
                    continue;
                }
                if (prepare.wake.wait_until(lock, prepare.dropAt) == std::cv_status::timeout) {
                    if (prepare.dropDue && !prepare.pending && (std::chrono::steady_clock::now() >= prepare.dropAt)) {
                        prepare.dropDue = false;
                        expired = prepare.target.lock();
                        prepare.target.reset();
                        break;
                    }
                }
            }
            if (stopped()) {
                return;
            }
            if (!expired) {
                request = prepare.request;
                generation = prepare.generation.load();
                prepare.pending = false;
            }
        }
        if (expired) {
            dropResidentTiles(expired);
            continue;
        }
        preparePaint(request, generation);
        std::lock_guard<std::mutex> lock(prepare.mutex);
        if (prepare.generation.load() == generation) {
            prepare.active = false;
        }
    }
}

void
TexturePaintBase::preparePaint(const TexturePaintPrepareRequest& request,
                               quint64 generation)
{
    TexturePaintPrepare& prepare = *_prepare;
    const std::function<bool()> stopped = [&prepare, generation]() { return prepare.generation.load() != generation; };
    std::shared_ptr<USDTexturePaintDirect> direct;
    std::shared_ptr<USDTexturePaintDirect> replaced;
    if (request.session) {
        direct = findDirectPaint(request.session, nullptr, request.time, request.view);
    } else {
        const ImageLayerDesc painted = getPaintedPlane(request.time, request.view);
        const int size = getTileResolution();
        std::lock_guard<std::mutex> lock(_directMutex);
        if (_preparedDirect && (_preparedDirect->belowKey == request.belowKey)) {
            direct = _preparedDirect;
        } else {
            direct = std::make_shared<USDTexturePaintDirect>();
            direct->time = request.time;
            direct->view = request.view;
            direct->size = size;
            direct->plane = painted;
            direct->belowKey = request.belowKey;
            replaced.swap(_preparedDirect);
            _preparedDirect = direct;
        }
    }
    replaced.reset();
    U64 belowKey = 0;
    {
        std::lock_guard<std::mutex> lock(direct->mutex);
        std::string error;
        if (!prepareDirectPaint(*direct, RotoLayerPtr(), stopped, &error) || !direct->coverage) {
            if (!stopped()) {
                countReason(&PaintPhaseCounters::prepareOutcomes, "no paint");
                prepare.prepared = true;
            }

            return;
        }
        /*
         * Opening the meshes can be the input's first evaluation, which moves its hash (a USDRead's
         * digest takes the stamps of the files it walked), so the key the request was made with is
         * taken again; before the tiles are built, so that an input changing meanwhile leaves the key
         * older than the tiles and no pen-down adopts them.
         */
        if (!request.session) {
            belowKey = getPreparedBelowKey(aboveAllSessions(), request.time, request.view);
        }
        if (!direct->residents) {
            direct->residents = std::make_shared<DirectResidents>();
            direct->residents->owner = "/paintResident/" + std::to_string((std::uintptr_t)direct.get());
        }
        const RotoLayer* const stopAt = request.session ? request.session.get() : aboveAllSessions();
        const std::list<ImageLayerDesc> planes(1, direct->plane);
        for (int tile : direct->coverage->tiles()) {
            {
                std::lock_guard<std::mutex> below(direct->belowMutex);
                if (direct->belowPaths.count(tile)) {
                    continue;
                }
            }
            std::vector<std::string> paths;
            std::string note;
            std::shared_ptr<void> lease;
            if (!ensureTiles(direct->time, direct->view, tile, planes, &paths, &note, &error, stopped, &lease, nullptr, stopAt)) {
                if (!stopped()) {
                    countReason(&PaintPhaseCounters::prepareOutcomes, "base tiles failed");
                    prepare.prepared = true;
                }

                return;
            }
            std::lock_guard<std::mutex> below(direct->belowMutex);
            direct->belowPaths[tile] = paths.front();
            direct->leases.push_back(lease);
        }
    }
    if (!request.session) {
        std::lock_guard<std::mutex> lock(_directMutex);
        direct->belowKey = belowKey;
    }
    std::shared_ptr<USDTexturePaintDirect> previous;
    {
        std::lock_guard<std::mutex> lock(prepare.mutex);
        previous = prepare.target.lock();
        prepare.target = direct;
    }
    if (previous && (previous != direct)) {
        dropResidentTiles(previous);
    }
    if (stopped()) {
        return;
    }
    // A moved camera keeps the tiles resident where they are, but not on another session's paint.
    const char* outcome = nullptr;
    if (request.depthOnly && (!previous || (previous == direct))) {
        TexelSplat::Context context;
        context.index = &direct->index;
        context.camera = request.camera;
        context.device = direct->device;
        std::string error;
        outcome = TexelSplat::prepareDevice(context, stopped, &error) ? "camera only" : "no device";
    } else {
        outcome = prepareResidentTiles(direct, request.camera, stopped);
    }
    if (!stopped()) {
        countReason(&PaintPhaseCounters::prepareOutcomes, outcome);
        prepare.prepared = true;
    }
} // TexturePaintBase::preparePaint

const char*
TexturePaintBase::prepareResidentTiles(const std::shared_ptr<USDTexturePaintDirect>& direct,
                                       const SceneRaster::ExplicitCamera& camera,
                                       const std::function<bool()>& stopped)
{
    TexelSplat::Context context;
    context.index = &direct->index;
    context.camera = camera;
    context.device = direct->device;
    std::string error;
    if (!TexelSplat::prepareDevice(context, stopped, &error)) {
        return "no device";
    }
    const std::uint64_t sliceBytes = TexelSplat::residentSliceBytes(context);
    const std::shared_ptr<DirectResidents> residents = direct->residents;
    if (!residents || (sliceBytes == 0)) {
        return "no resident upload";
    }
    const std::weak_ptr<DirectResidents> weak = residents;
    TexelSplat::setResidentBasesDropped(context, [weak]() {
        if (const std::shared_ptr<DirectResidents> dropped = weak.lock()) {
            dropped->forget();
        }
    });
    const char* refused = nullptr;
    std::map<int, std::string> paths;
    {
        std::lock_guard<std::mutex> lock(direct->belowMutex);
        paths = direct->belowPaths;
    }
    if (paths.empty()) {
        return "no tiles";
    }
    const int size = direct->size;
    const std::uint64_t bytes = TexelSplat::residentBaseBytes(size);
    int sliceRows = (int)std::max<std::uint64_t>(1, sliceBytes / (std::uint64_t(size) * 8u));
    // readFileRegion() decodes the file 64 rows at a time.
    if (sliceRows > 64) {
        sliceRows -= sliceRows % 64;
    }
    GpuTextureBudget& budget = StormTextureBudget::budget();
    std::vector<float> rgba;
    std::vector<std::uint16_t> halves;
    for (const std::pair<const int, std::string>& entry : paths) {
        if (stopped()) {
            return "stopped";
        }
        const int tile = entry.first;
        const std::uint64_t identity = residentIdentity(entry.second, size);
        if (identity == 0) {
            refused = refused ? refused : "unreadable tile";
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(residents->mutex);
            const std::map<int, std::uint64_t>::iterator it = residents->identities.find(tile);
            if (it != residents->identities.end()) {
                if (it->second == identity) {
                    continue;
                }
                residents->identities.erase(it);
                residents->bytes -= bytes;
            }
        }
        const std::string owner = residents->tileOwner(tile);
        budget.release(StormTextureBudget::kPaintResidentScope, owner);
        const std::vector<bool> admitted = budget.claim(StormTextureBudget::kPaintResidentScope, owner,
                                                        { GpuTextureBudget::Request { owner + "#" + std::to_string(identity), bytes } });
        if (admitted.empty() || !admitted.front()) {
            budget.release(StormTextureBudget::kPaintResidentScope, owner);
            refused = refused ? refused : "over budget";
            continue;
        }
        bool whole = true;
        bool read = true;
        for (int row = 0; whole && (row < size); row += sliceRows) {
            const int rows = std::min(sliceRows, size - row);
            const std::size_t count = std::size_t(rows) * std::size_t(size) * 4u;
            rgba.resize(count);
            halves.resize(count);
            whole = TexelPages::readFileRegion(entry.second, size, RectI(0, row, size, row + rows), rgba.data(), &error);
            read = whole;
            if (!whole) {
                break;
            }
            for (std::size_t i = 0; i < count; ++i) {
                halves[i] = PXR_NS::GfHalf(rgba[i]).bits();
            }
            for (int waited = 0; (waited < gResidentSliceDelayMs.load()) && !stopped(); waited += 5) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            whole = !stopped() && TexelSplat::uploadResidentBase(context, tile, 0, identity, size, row, rows, halves.data(), stopped, &error);
        }
        if (!whole) {
            TexelSplat::dropResidentBases(context, { std::make_pair(tile, 0) });
            budget.release(StormTextureBudget::kPaintResidentScope, owner);
            refused = refused ? refused : (read ? "upload failed" : "read failed");
            continue;
        }
        std::lock_guard<std::mutex> lock(residents->mutex);
        residents->identities[tile] = identity;
        residents->bytes += bytes;
    }

    return refused ? refused : "resident";
} // TexturePaintBase::prepareResidentTiles

void
TexturePaintBase::pollPaintPrepared()
{
    const NodePtr node = getNode();
    if (!node || !node->isActivated()) {
        return;
    }
    const KnobBoolPtr preparedKnob = _paintPrepared.lock();
    if (!preparedKnob) {
        return;
    }
    bool active = false;
    {
        std::lock_guard<std::mutex> lock(_prepare->mutex);
        active = _prepare->active;
    }
    const bool prepared = isPaintPrepared();
    if (preparedKnob->getValue() != prepared) {
        preparedKnob->setValue(prepared);
    }
    if (prepared || !active || _paintPreparedPollQueued) {
        return;
    }
    _paintPreparedPollQueued = true;
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
    QTimer::singleShot(kPaintIdlePollMs, [weak]() {
        if (const std::shared_ptr<TexturePaintBase> self = weak.lock()) {
            self->_paintPreparedPollQueued = false;
            self->pollPaintPrepared();
        }
    });
}

void
TexturePaintBase::pollPaintSynced()
{
    const NodePtr node = getNode();
    if (!node || !node->isActivated()) {
        return;
    }
    const KnobBoolPtr synced = _paintSynced.lock();
    if (!synced) {
        return;
    }
    if (isPaintSynced()) {
        if (!synced->getValue()) {
            synced->setValue(true);
        }

        return;
    }
    if (synced->getValue()) {
        synced->setValue(false);
    }
    if (_paintSyncedPollQueued) {
        return;
    }
    _paintSyncedPollQueued = true;
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
    QTimer::singleShot(kPaintIdlePollMs, [weak]() {
        if (const std::shared_ptr<TexturePaintBase> self = weak.lock()) {
            self->_paintSyncedPollQueued = false;
            self->pollPaintSynced();
        }
    });
}

namespace {
/*
 * malloc_trim locks every arena for tens of ms, stalling allocations on every thread, so it waits
 * for this long idle after a stroke landed: past the frame showing the stroke's last paint, and
 * short enough for a pause between strokes to fit it. Any node's paint restarts the wait.
 */
const int kTrimIdleMs = 300;
// Strokes in quick succession would never leave that long idle, so this many untrimmed landed
// strokes trim at the first idle.
const quint64 kTrimForcedAfterCommits = 8;
std::atomic<quint64> gPaintActivity { 0 };
} // anon namespace

void
TexturePaintBase::notePaintBusy()
{
    ++gPaintActivity;
    if (KnobBoolPtr idle = _paintIdle.lock()) {
        if (idle->getValue()) {
            idle->setValue(false);
        }
    }
    if (KnobBoolPtr synced = _paintSynced.lock()) {
        if (synced->getValue()) {
            synced->setValue(false);
        }
    }
    if (_paintIdlePollQueued) {
        return;
    }
    _paintIdlePollQueued = true;
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
    QTimer::singleShot(kPaintIdlePollMs, [weak]() {
        if (const std::shared_ptr<TexturePaintBase> self = weak.lock()) {
            self->_paintIdlePollQueued = false;
            self->pollPaintIdle();
        }
    });
}

void
TexturePaintBase::settlePaintIdle()
{
    // A landing sets the bake generation, whose evaluation posts a catch-up that would otherwise
    // keep the idle back for a turn and then for the next poll, even with nothing left to paint.
    runPostedDirectCatchUp();
    if (isPaintIdle()) {
        pollPaintIdle();
    }
}

void
TexturePaintBase::pollPaintIdle()
{
    // A deleted node, kept for its undo, polls again once the undo reactivates it.
    const NodePtr node = getNode();
    if (!node || !node->isActivated()) {
        return;
    }
    if (!isPaintIdle()) {
        // A frozen stroke whose last paint failed, or that laid none, lands once nothing is left.
        if (_strokeFrozen.load() && !_directWake->penDown.load() && isPaintWorkIdle()) {
            ++liveAdoptCounters().refusedNoFinalPaint;
            commitStroke(true);
            if (isPaintIdle()) {
                return;
            }
        }
        notePaintBusy();

        return;
    }
    if (KnobBoolPtr idle = _paintIdle.lock()) {
        if (!idle->getValue()) {
            paintPhaseCounters().paintIdleAtNs = steadyNowNs();
            idle->setValue(true);
        }
    }
    pollPaintSynced();
    // A stroke's large temporaries are freed on many threads, leaving holes in their arenas that
    // glibc keeps; once per landed stroke, and only when idle, so that trimming never slows painting.
    const quint64 commits = _strokeCommits.load();
    if ((commits == _trimmedCommits) || _trimQueued) {
        return;
    }
    _trimQueued = true;
    const quint64 activity = gPaintActivity.load();
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
    QTimer::singleShot((commits - _trimmedCommits >= kTrimForcedAfterCommits) ? 0 : kTrimIdleMs, [weak, activity]() {
        const std::shared_ptr<TexturePaintBase> self = weak.lock();
        if (!self) {
            return;
        }
        self->_trimQueued = false;
        // Painting meanwhile waits for the idle after it. This node's polls its idle again by
        // itself; another node's does not, so this one waits again from now.
        if ((gPaintActivity.load() != activity) || !self->isPaintIdle() || self->_directWake->penDown.load()) {
            if (self->isPaintIdle()) {
                self->pollPaintIdle();
            }

            return;
        }
        self->_trimmedCommits = self->_strokeCommits.load();
        QThreadPool::globalInstance()->start([]() {
            paintPhaseCounters().trimStartedAtNs = steadyNowNs();
            (void)trimFreedMemory();
            paintPhaseCounters().trimEndedAtNs = steadyNowNs();
        });
    });
}

void
TexturePaintBase::setDirectPaintHookForTesting(const std::function<bool(std::string*)>& hook)
{
    std::lock_guard<std::mutex> lock(_directPaintHookMutex);
    _directPaintHookForTesting = hook;
}

bool
TexturePaintBase::isSessionBakePending(const RotoLayerPtr& session) const
{
    if (!session) {
        return false;
    }
    std::lock_guard<std::mutex> lock(_pendingSessionBakesMutex);

    return (_pendingSessionBakes.find(session.get()) != _pendingSessionBakes.end());
}

void
TexturePaintBase::landBake(bool ok)
{
    KnobIntPtr generation = _bakeGeneration.lock();

    if (ok && generation) {
        generation->setValue((int)getBakeGeneration());
    }
}

std::weak_ptr<TexturePaintBase>
TexturePaintBase::weakSelf()
{
    return std::static_pointer_cast<TexturePaintBase>(shared_from_this());
}

namespace {
struct SnapshotHop {
    std::mutex mutex;
    std::condition_variable changed;
    bool ran = false;
    bool ok = false;
    bool abandoned = false;
};
} // namespace

bool
TexturePaintBase::awaitBakeOutputSnapshot(const std::weak_ptr<TexturePaintBase>& weak,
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
        const std::shared_ptr<TexturePaintBase> self = weak.lock();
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
TexturePaintBase::enqueueBakeOutput(double time,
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
        std::weak_ptr<TexturePaintBase> node;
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
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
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
        const std::shared_ptr<TexturePaintBase> self = weak.lock();
        if (!holdForBake(self, context) || !awaitBakeOutputSnapshot(weak, run, [&context]() { return context.cancelled(); })) {
            return false;
        }
        BakeControl control = makeControl<BakeControl>(context);

        return self->runBakeOutput(*run, control, failure.get());
    };
    bake.completion = [weak, run, failure, owner](bool ok) {
        const std::shared_ptr<TexturePaintBase> self = weak.lock();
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

    notePaintBusy();

    return getBaker()->enqueue(bake);
}

bool
TexturePaintBase::runSessionBake(double time,
                                 ViewIdx view,
                                 const BakeControl& control,
                                 std::string* error)
{
    time = getTextureTime(time);
    AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    const std::string primvar = getUvPrimvar();
    std::shared_ptr<const PaintMeshSource> source;

    if (!openMeshSource(getInput(meshInput()), time, view, fps, getPrimPatternExpression(), primvar.empty() ? std::string("st") : primvar, &source, error)) {
        return false;
    }
    if (!source) {
        return true;
    }
    std::set<int> tiles;
    if (!source->coveredTiles(&tiles, error)) {
        return false;
    }
    source->prepareLiveTextures(time);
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
TexturePaintBase::enqueueSessionBake(const RotoLayerPtr& session,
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
    const std::weak_ptr<TexturePaintBase> weak = weakSelf();
    bake.work = [weak, failure, time, view](USDTexturePaintBaker::Context& context) -> bool {
        const std::shared_ptr<TexturePaintBase> self = weak.lock();
        if (!holdForBake(self, context)) {
            return false;
        }
        BakeControl control = makeControl<BakeControl>(context);

        return self->runSessionBake(time, view, control, failure.get());
    };
    bake.completion = [weak, failure, key](bool ok) {
        const std::shared_ptr<TexturePaintBase> self = weak.lock();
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
    notePaintBusy();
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
TexturePaintBase::getSessionBufferSize(const RotoLayerPtr& session,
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

/**
 * As renderNodeImageIfAny() for top, the merge of a session's last stroke, with nothing over
 * pixels (true and a null image) where no stroke draws.
 **/
bool
renderStrokesIfAny(const NodePtr& top,
                   double time,
                   ViewIdx view,
                   unsigned int level,
                   const RectI& pixels,
                   const ImageLayerDesc& plane,
                   ImagePtr* image,
                   RectI* rendered,
                   const AbortableRenderInfoPtr& abortInfo)
{
    if (renderNodeImageIfAny(top, time, view, level, pixels, plane, image, rendered, abortInfo)) {
        return true;
    }
    if (abortInfo && abortInfo->isAborted()) {
        return false;
    }
    // Strokes merged over nothing, none of them drawing (inactive on the frame, or revealing an
    // input that is not connected), have no region, which the engine reports as a failed region
    // rather than as an empty render. A render failing with a region still fails.
    const EffectInstancePtr effect = top ? top->getEffectInstance() : EffectInstancePtr();
    RectD rod;
    if (!effect || (effect->getRegionOfDefinition_public(effect->getRenderHash(), time, RenderScale::fromMipmapLevel(level), view, &rod, NULL) != eStatusFailed)) {
        return false;
    }
    image->reset();

    return true;
}

bool
isEraser(const RotoDrawableItem& item)
{
    const RotoStrokeItem* stroke = dynamic_cast<const RotoStrokeItem*>(&item);

    return stroke && (stroke->getBrushType() == eRotoStrokeTypeEraser);
}

/**
 * Puts in *erase, one float per pixel of area row-major from its bottom-left, how far the Eraser
 * strokes of items take each pixel back to the view: their masks, the ones their merges copy the
 * view through, combined as 1 - (1 - m1)(1 - m2)..., as erasing twice towards the same base does.
 * False when abortInfo was aborted, with *error empty, or when a mask cannot be rendered.
 **/
bool
renderEraserCoverage(const std::vector<RotoDrawableItemPtr>& items,
                     double time,
                     ViewIdx view,
                     unsigned int level,
                     const RectI& area,
                     const AbortableRenderInfoPtr& abortInfo,
                     std::vector<float>* erase,
                     std::string* error)
{
    const std::size_t width = (std::size_t)area.width();

    erase->assign(width * (std::size_t)area.height(), 0.f);
    for (const RotoDrawableItemPtr& item : items) {
        if (!item || !isEraser(*item) || !item->isActivated(time)) {
            continue;
        }
        if (abortInfo && abortInfo->isAborted()) {
            error->clear();

            return false;
        }
        const ImagePtr mask = item->renderMaskFromStroke(ImageLayerDesc::getAlphaComponents(), time, view, eImageBitDepthFloat, level, RectD());
        // renderMaskFromStroke() reports a mask it could not allocate itself.
        if (!mask) {
            continue;
        }
        if (mask->getBitDepth() != eImageBitDepthFloat) {
            *error = QObject::tr("An eraser stroke's coverage did not render in floating point.").toStdString();

            return false;
        }
        const RectI covered = area.intersect(mask->getBounds());
        const int nComps = (int)mask->getComponentsCount();
        if (covered.isNull() || (nComps <= 0)) {
            continue;
        }
        Image::ReadAccess access(mask.get());
        for (int y = covered.y1; y < covered.y2; ++y) {
            for (int x = covered.x1; x < covered.x2; ++x) {
                const float* in = reinterpret_cast<const float*>(access.pixelAt(x, y));
                if (!in) {
                    continue;
                }
                const float m = std::min(1.f, std::max(0.f, in[nComps - 1]));
                float& out = (*erase)[(std::size_t)(y - area.y1) * width + (std::size_t)(x - area.x1)];
                out = 1.f - (1.f - out) * (1.f - m);
            }
        }
    }

    return true;
}
} // namespace

bool
TexturePaintBase::renderSessionBuffer(const RotoLayerPtr& session,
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
TexturePaintBase::renderSessionBufferFrom(const NodePtr& viewNode,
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
    buffer->alone = false;
    buffer->paint.clear();
    buffer->erase.clear();
    std::fill_n(buffer->channels, 4, true);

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

    // The top of the session's strokes is the merge of its last item in render order, the bottom
    // that of its first.
    NodePtr top;
    NodePtr bottom;
    std::vector<RotoDrawableItemPtr> erasers;
    if (painted) {
        RotoCurveContextPtr context = getNode()->getCurveContext();
        const std::list<RotoDrawableItemPtr> items = context ? context->getCurvesByRenderOrder(false) : std::list<RotoDrawableItemPtr>();
        for (const RotoDrawableItemPtr& item : items) {
            if (item && (getSessionOf(*item) == session) && item->getMergeNode()) {
                top = item->getMergeNode();
                if (!bottom) {
                    bottom = top;
                }
                if (isEraser(*item)) {
                    erasers.push_back(item);
                }
            }
        }
    }
    // Read from the tree as it is wired rather than from sessionPaintsAlone(), so that a render
    // racing a rewiring still tells what it rendered.
    const bool alone = bottom && !bottom->getInput(0);
    if (!top) {
        buffer->rgba.swap(base);

        return true;
    }
    if (abortInfo && abortInfo->isAborted()) {
        error->clear();

        return false;
    }
    ImagePtr strokesImage;
    const bool strokesOk = renderStrokesIfAny(top, time, view, level, pixels, plane, &strokesImage, &rendered, abortInfo);
    // The strokes are merged over the view or over nothing, so a render with nothing in it means
    // nothing was drawn rather than paint of transparent black over the whole texture.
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
    std::vector<float> erase;
    if (!erasers.empty() && !renderEraserCoverage(erasers, time, view, level, pixels, abortInfo, &erase, error)) {
        return false;
    }
    std::copy_n(selected, 4, buffer->channels);
    buffer->alone = alone;
    buffer->paint.clear();
    buffer->erase.swap(erase);
    if (alone) {
        if (strokesEmpty) {
            buffer->paint.assign(count * 4, 0.f);
        } else {
            if (strokes.size() != base.size()) {
                *error = tr("The session's strokes rendered %1 values where its view rendered %2.").arg((qulonglong)strokes.size()).arg((qulonglong)base.size()).toStdString();

                return false;
            }
            buffer->paint = strokes;
            // What the same strokes merged over the view would have rendered.
            for (std::size_t i = 0; i < count; ++i) {
                float* out = strokes.data() + i * 4;
                const float* under = base.data() + i * 4;
                const float uncovered = 1.f - out[3];
                for (int c = 0; c < 4; ++c) {
                    out[c] += under[c] * uncovered;
                }
            }
        }
    }

    return layStrokesOverBase(base, strokesEmpty ? NULL : &strokes, selected, buffer, error);
} // TexturePaintBase::renderSessionBufferFrom

bool
TexturePaintBase::layStrokesOverBase(std::vector<float>& base,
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

struct TexturePaintBase::SessionBufferStrokes {
    struct Item {
        RotoDrawableItemWPtr item;
        U64 live = 0;
        U64 geometry = 0;
        bool stroke = false;
        bool local = false;
        double halfSize = 0.;
        // In canonical coordinates, as evaluateStroke() gives them at level 0.
        std::list<std::list<std::pair<Point, double>>> points;
    };
    std::vector<Item> items;
};

namespace {
typedef std::list<std::pair<Point, double>> StrokePoints;

/**
 * Whether a change to stroke can only change pixels its brush reaches: then what it changed is
 * bounded by the points that changed.
 **/
bool
paintsOnlyUnderItsBrush(const RotoStrokeItem& stroke,
                        double time)
{
    // A write-on shows a share of the points, which a new point moves all along the stroke.
    const KnobDoublePtr portion = stroke.getBrushVisiblePortionKnob();
    if (portion && ((portion->getValueAtTime(time, 0) > 0.) || (portion->getValueAtTime(time, 1) < 1.))) {
        return false;
    }
    switch (stroke.getBrushType()) {
    case eRotoStrokeTypeSolid: {
        // A solid brush's merge has no mask: away from the brush it merges transparent black,
        // which only these operators leave as what is under it.
        const int op = stroke.getCompositingOperator();

        return (op == (int)eMergeOver) || (op == (int)eMergePlus) || (op == (int)eMergeScreen);
    }
    case eRotoStrokeTypeSmear:
        // Each dab moves what the dab before it left, which a render of part of the buffer may
        // not reach.
        return false;
    default:
        // Merged through the brush's own mask.
        return true;
    }
}

void
mergeReach(const StrokePoints& points,
           std::size_t first,
           double halfSize,
           RectD* box,
           bool* any)
{
    std::size_t index = 0;

    for (StrokePoints::const_iterator it = points.begin(); it != points.end(); ++it, ++index) {
        if (index < first) {
            continue;
        }
        // Pressure never grows a dab past the brush size, unless it reads above 1.
        const double reach = halfSize * std::max(1., it->second);
        const RectD dab(it->first.x - reach, it->first.y - reach, it->first.x + reach, it->first.y + reach);
        if (*any) {
            box->merge(dab);
        } else {
            *box = dab;
            *any = true;
        }
    }
}

/**
 * Merges into *box what a brush of halfSize reaches of the points that differ between before
 * and after, each from the point before the first that differs: the segment into a moved point
 * moves with it, and the dabs after it are spaced from there.
 **/
void
mergeChangedReach(const std::list<StrokePoints>& before,
                  const std::list<StrokePoints>& after,
                  double halfSize,
                  RectD* box,
                  bool* any)
{
    std::list<StrokePoints>::const_iterator b = before.begin();
    std::list<StrokePoints>::const_iterator a = after.begin();

    while ((b != before.end()) || (a != after.end())) {
        const StrokePoints* old = (b != before.end()) ? &*b : NULL;
        const StrokePoints* now = (a != after.end()) ? &*a : NULL;
        std::size_t first = 0;
        bool same = false;
        if (old && now) {
            StrokePoints::const_iterator ib = old->begin();
            StrokePoints::const_iterator ia = now->begin();
            while ((ib != old->end()) && (ia != now->end()) && (ib->first.x == ia->first.x) && (ib->first.y == ia->first.y) && (ib->second == ia->second)) {
                ++ib;
                ++ia;
                ++first;
            }
            same = (ib == old->end()) && (ia == now->end());
            first = (first > 0) ? first - 1 : 0;
        }
        if (!same) {
            if (old) {
                mergeReach(*old, first, halfSize, box, any);
            }
            if (now) {
                mergeReach(*now, first, halfSize, box, any);
            }
        }
        if (b != before.end()) {
            ++b;
        }
        if (a != after.end()) {
            ++a;
        }
    }
}
} // namespace

bool
TexturePaintBase::updateSessionBufferFrom(const NodePtr& viewNode,
                                          const RotoLayerPtr& session,
                                          const ImageLayerDesc& plane,
                                          double time,
                                          ViewIdx view,
                                          SessionBufferCache* cache,
                                          std::string* error,
                                          const AbortableRenderInfoPtr& abortInfo)
{
    syncStrokeLifetimes();
    SceneRaster::ExplicitCamera camera;
    (void)getSessionCamera(session, &camera);
    const unsigned int level = USDTexturePaintView::bufferMipmapLevel(getBufferResolution());
    const RectI pixels = USDTexturePaintView::paintSpaceBounds(camera.aspect).toPixelEnclosing(level, 1.);

    KnobLayerSelect* layerKnob = dynamic_cast<KnobLayerSelect*>(getNode()->getLayerKnob().get());
    const std::string target = layerKnob ? layerKnob->getLayer() : std::string(kNatronColorLayerID);
    const bool painted = (ImageLayerDesc::isColorLayer(target) && plane.isColorLayer()) || (target == plane.getLayerID());
    bool selected[4] = { true, true, true, true };
    const std::vector<std::string> channels = layerKnob ? layerKnob->getChannels() : std::vector<std::string>();
    if (!channels.empty()) {
        const std::vector<std::string>& names = plane.getChannels();
        for (int c = 0; c < 4; ++c) {
            const bool exists = (std::size_t)c < names.size();
            selected[c] = exists && (std::find(channels.begin(), channels.end(), names[(std::size_t)c]) != channels.end());
        }
    }

    // The same items, in the same order, renderSessionBufferFrom() takes the top and bottom of.
    std::vector<RotoDrawableItemPtr> items;
    if (painted) {
        RotoCurveContextPtr context = getNode()->getCurveContext();
        const std::list<RotoDrawableItemPtr> ordered = context ? context->getCurvesByRenderOrder(false) : std::list<RotoDrawableItemPtr>();
        for (const RotoDrawableItemPtr& item : ordered) {
            if (item && (getSessionOf(*item) == session) && item->getMergeNode()) {
                items.push_back(item);
            }
        }
    }
    const NodePtr top = items.empty() ? NodePtr() : items.back()->getMergeNode();
    const NodePtr bottom = items.empty() ? NodePtr() : items.front()->getMergeNode();
    const bool alone = bottom && !bottom->getInput(0);
    std::vector<RotoDrawableItemPtr> erasers;
    for (const RotoDrawableItemPtr& item : items) {
        if (isEraser(*item)) {
            erasers.push_back(item);
        }
    }

    const auto keyOf = [&](U64 viewContent,
                           U64 bakes) {
        ContentHasher keyHash;
        keyHash.appendU64((U64)(std::uintptr_t)viewNode.get());
        keyHash.appendU64(viewContent);
        keyHash.appendU64(bakes);
        keyHash.appendI64((std::int64_t)getTextureMode());
        keyHash.appendI64(pixels.x1);
        keyHash.appendI64(pixels.y1);
        keyHash.appendI64(pixels.x2);
        keyHash.appendI64(pixels.y2);
        keyHash.appendI64((std::int64_t)level);
        keyHash.appendString(plane.getLayerID());
        keyHash.appendI64((std::int64_t)plane.getNumComponents());
        keyHash.appendDouble(time);
        keyHash.appendI64((int)view);
        keyHash.appendString(target);
        for (int c = 0; c < 4; ++c) {
            keyHash.appendBool(selected[c]);
        }
        keyHash.appendBool(painted);
        keyHash.appendBool(bool(top));
        keyHash.appendBool(alone);
        // A buffer rendered without an Eraser stroke holds no coverage to update.
        keyHash.appendBool(!erasers.empty());

        return keyHash.finalize();
    };
    U64 viewHash = viewNode ? viewNode->getContentHash() : 0;
    U64 bakeGeneration = (U64)getBakeGeneration();
    U64 key = keyOf(viewHash, bakeGeneration);

    const std::shared_ptr<SessionBufferStrokes> previous = (cache->valid && (cache->key == key)) ? cache->strokes : std::shared_ptr<SessionBufferStrokes>();
    std::shared_ptr<SessionBufferStrokes> next = std::make_shared<SessionBufferStrokes>();
    bool full = !previous;
    RectD box;
    bool any = false;
    std::size_t matched = 0;
    for (const RotoDrawableItemPtr& item : items) {
        SessionBufferStrokes::Item entry;
        entry.item = item;
        // Read before the points, so that a point appended meanwhile moves the next update's.
        entry.geometry = item->getGeometryGeneration();
        entry.live = item->getLiveContentHash();
        const RotoStrokeItem* stroke = dynamic_cast<const RotoStrokeItem*>(item.get());
        entry.stroke = stroke != NULL;
        if (stroke) {
            entry.local = paintsOnlyUnderItsBrush(*stroke, time);
            entry.halfSize = stroke->getBrushSizeKnob()->getValueAtTime(time) / 2.;
        }
        const SessionBufferStrokes::Item* old = NULL;
        if (previous && (matched < previous->items.size()) && (previous->items[matched].item.lock() == item)) {
            old = &previous->items[matched];
            ++matched;
        }
        if (old && (old->geometry == entry.geometry)) {
            entry.points = old->points;
        } else if (stroke) {
            stroke->evaluateStroke(0, time, &entry.points);
        }
        if (!old) {
            // An item merged in below others changes what they lay over, but only where it paints.
            full = full || !entry.local;
            for (const StrokePoints& points : entry.points) {
                mergeReach(points, 0, entry.halfSize, &box, &any);
            }
        } else if ((old->live != entry.live) || (old->stroke != entry.stroke)) {
            full = true;
        } else if (old->geometry != entry.geometry) {
            full = full || !entry.local;
            if (!full) {
                mergeChangedReach(old->points, entry.points, entry.halfSize, &box, &any);
            }
        }
        next->items.push_back(std::move(entry));
    }
    // An item taken out, or one moved in the order, changes the strokes over it everywhere.
    if (previous && (matched != previous->items.size())) {
        full = true;
    }

    if (full) {
        SessionBuffer buffer;
        for (int pass = 0;; ++pass) {
            buffer = SessionBuffer();
            if (!renderSessionBufferFrom(viewNode, session, plane, time, view, &buffer, error, abortInfo)) {
                return false;
            }
            if (pass > 0) {
                break;
            }
            // A render can move what it is keyed on: the first render of a scene has its reader
            // walk the files, which moves the view's hash. Kept under the key taken before, the
            // buffer would be rendered all again by the next update, so it is rendered once more
            // under the key that holds now.
            const U64 viewHashAfter = viewNode ? viewNode->getContentHash() : 0;
            const U64 bakeGenerationAfter = (U64)getBakeGeneration();
            bool moved = (viewHashAfter != viewHash) || (bakeGenerationAfter != bakeGeneration);
            std::vector<U64> livesAfter;
            livesAfter.reserve(next->items.size());
            for (const SessionBufferStrokes::Item& entry : next->items) {
                const RotoDrawableItemPtr item = entry.item.lock();
                livesAfter.push_back(item ? item->getLiveContentHash() : entry.live);
                moved = moved || (livesAfter.back() != entry.live);
            }
            if (!moved) {
                break;
            }
            viewHash = viewHashAfter;
            bakeGeneration = bakeGenerationAfter;
            key = keyOf(viewHash, bakeGeneration);
            for (std::size_t i = 0; i < livesAfter.size(); ++i) {
                next->items[i].live = livesAfter[i];
            }
        }
        cache->buffer = std::move(buffer);
        cache->dirty = RectI(0, 0, cache->buffer.width, cache->buffer.height);
        cache->full = true;
        cache->valid = true;
        cache->key = key;
        cache->strokes = next;

        return true;
    }

    RectI rect;
    if (any) {
        // Room for the brush's antialiased edge.
        const double margin = 2. * (double)(1 << level);
        const RectD grown(box.x1 - margin, box.y1 - margin, box.x2 + margin, box.y2 + margin);
        rect = grown.toPixelEnclosing(level, 1.).intersect(pixels);
    }
    if (rect.isNull()) {
        cache->dirty = RectI();
        cache->full = false;
        cache->strokes = next;

        return true;
    }

    ++_sessionRenders;
    RectI rendered;
    std::vector<float> base;
    ImagePtr baseImage;
    const bool baseOk = renderNodeImageIfAny(viewNode, time, view, level, rect, plane, &baseImage, &rendered, abortInfo);
    if (!readPlane(baseOk, baseImage, rect, rendered, abortInfo, &base, error)) {
        return false;
    }
    baseImage.reset();
    if (abortInfo && abortInfo->isAborted()) {
        error->clear();

        return false;
    }
    ImagePtr strokesImage;
    const bool strokesOk = renderStrokesIfAny(top, time, view, level, rect, plane, &strokesImage, &rendered, abortInfo);
    const bool strokesEmpty = strokesOk && !strokesImage;
    std::vector<float> strokes;
    if (!strokesEmpty && !readPlane(strokesOk, strokesImage, rect, rendered, abortInfo, &strokes, error)) {
        return false;
    }
    strokesImage.reset();
    if (!strokesEmpty && (strokes.size() != base.size())) {
        *error = tr("The session's strokes rendered %1 values where its view rendered %2.").arg((qulonglong)strokes.size()).arg((qulonglong)base.size()).toStdString();

        return false;
    }
    std::vector<float> erase;
    if (!erasers.empty() && !renderEraserCoverage(erasers, time, view, level, rect, abortInfo, &erase, error)) {
        return false;
    }

    // As renderSessionBufferFrom() and layStrokesOverBase() lay the whole buffer, over rect.
    SessionBuffer& buffer = cache->buffer;
    const std::size_t width = (std::size_t)buffer.width;
    const std::size_t rectWidth = (std::size_t)rect.width();
    if (!erase.empty() && (buffer.erase.size() != (std::size_t)buffer.width * (std::size_t)buffer.height)) {
        *error = tr("The session's eraser coverage was not kept with its buffer.").toStdString();

        return false;
    }
    for (int y = rect.y1; y < rect.y2; ++y) {
        for (int x = rect.x1; x < rect.x2; ++x) {
            const std::size_t i = (std::size_t)(y - pixels.y1) * width + (std::size_t)(x - pixels.x1);
            const std::size_t r = (std::size_t)(y - rect.y1) * rectWidth + (std::size_t)(x - rect.x1);
            const float* under = base.data() + r * 4;
            float* out = buffer.rgba.data() + i * 4;
            buffer.touched[i] = 0;
            if (!erase.empty()) {
                buffer.erase[i] = erase[r];
            }
            if (strokesEmpty) {
                if (alone) {
                    std::fill_n(buffer.paint.data() + i * 4, 4, 0.f);
                }
                std::copy_n(under, 4, out);
                continue;
            }
            float over[4];
            std::copy_n(strokes.data() + r * 4, 4, over);
            if (alone) {
                std::copy_n(over, 4, buffer.paint.data() + i * 4);
                const float uncovered = 1.f - over[3];
                for (int c = 0; c < 4; ++c) {
                    over[c] += under[c] * uncovered;
                }
            }
            for (int c = 0; c < 4; ++c) {
                if (!selected[c]) {
                    out[c] = under[c];
                } else {
                    out[c] = over[c];
                    if (over[c] != under[c]) {
                        buffer.touched[i] = 1;
                    }
                }
            }
        }
    }
    cache->dirty = RectI(rect.x1 - pixels.x1, rect.y1 - pixels.y1, rect.x2 - pixels.x1, rect.y2 - pixels.y1);
    cache->full = false;
    cache->strokes = next;

    return true;
} // TexturePaintBase::updateSessionBufferFrom

std::list<RotoLayerPtr>
TexturePaintBase::getSessions() const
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
        if (child && sessionKnob<KnobBool>(child, kTexturePaintSessionParamFrozen)) {
            sessions.push_back(child);
        }
    }

    return sessions;
}

bool
TexturePaintBase::getSessionCamera(const RotoLayerPtr& layer,
                                   SceneRaster::ExplicitCamera* camera)
{
    KnobDoublePtr cameraToWorld = sessionKnob<KnobDouble>(layer, kTexturePaintSessionParamCameraToWorld);
    KnobDoublePtr viewHeight = sessionKnob<KnobDouble>(layer, kTexturePaintSessionParamViewHeight);
    KnobDoublePtr aspect = sessionKnob<KnobDouble>(layer, kTexturePaintSessionParamAspect);
    KnobBoolPtr orthographic = sessionKnob<KnobBool>(layer, kTexturePaintSessionParamOrthographic);
    KnobDoublePtr nearClip = sessionKnob<KnobDouble>(layer, kTexturePaintSessionParamNearClip);
    KnobDoublePtr farClip = sessionKnob<KnobDouble>(layer, kTexturePaintSessionParamFarClip);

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
TexturePaintBase::setSessionCamera(const RotoLayerPtr& layer,
                                   const SceneRaster::ExplicitCamera& camera)
{
    KnobDoublePtr cameraToWorld = sessionKnob<KnobDouble>(layer, kTexturePaintSessionParamCameraToWorld);
    KnobDoublePtr viewHeight = sessionKnob<KnobDouble>(layer, kTexturePaintSessionParamViewHeight);
    KnobDoublePtr aspect = sessionKnob<KnobDouble>(layer, kTexturePaintSessionParamAspect);
    KnobBoolPtr orthographic = sessionKnob<KnobBool>(layer, kTexturePaintSessionParamOrthographic);
    KnobDoublePtr nearClip = sessionKnob<KnobDouble>(layer, kTexturePaintSessionParamNearClip);
    KnobDoublePtr farClip = sessionKnob<KnobDouble>(layer, kTexturePaintSessionParamFarClip);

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
    TexturePaintBase* effect = host ? dynamic_cast<TexturePaintBase*>(host->getEffectInstance().get()) : 0;
    NodePtr viewNode = effect ? effect->findSessionView(layer.get()) : NodePtr();
    if (viewNode) {
        effect->syncSessionView(layer, viewNode);
    }
}

bool
TexturePaintBase::isSessionFrozen(const RotoLayerPtr& layer)
{
    KnobBoolPtr frozen = sessionKnob<KnobBool>(layer, kTexturePaintSessionParamFrozen);

    return frozen && frozen->getValue();
}

void
TexturePaintBase::setSessionFrozen(const RotoLayerPtr& layer,
                                   bool frozen)
{
    KnobBoolPtr knob = sessionKnob<KnobBool>(layer, kTexturePaintSessionParamFrozen);

    if (knob) {
        knob->setValue(frozen);
    }
}

TexturePaintBase::FootprintEnum
TexturePaintBase::getSessionFootprint(const RotoLayerPtr& layer)
{
    KnobChoicePtr knob = sessionKnob<KnobChoice>(layer, kTexturePaintSessionParamFootprint);

    return (knob && (knob->getValue() == (int)eFootprintView)) ? eFootprintView : eFootprintSurface;
}

void
TexturePaintBase::setSessionFootprint(const RotoLayerPtr& layer,
                                      FootprintEnum footprint)
{
    KnobChoicePtr knob = sessionKnob<KnobChoice>(layer, kTexturePaintSessionParamFootprint);

    if (knob) {
        knob->setValue((int)footprint);
    }
}

TexturePaintBase::PaintModelEnum
TexturePaintBase::getSessionPaintModel(const RotoLayerPtr& layer)
{
    KnobChoicePtr knob = sessionKnob<KnobChoice>(layer, kTexturePaintSessionParamPaintModel);

    return (knob && (knob->getValue() == (int)ePaintModelDirect)) ? ePaintModelDirect : ePaintModelBuffer;
}

void
TexturePaintBase::setSessionPaintModel(const RotoLayerPtr& layer,
                                       PaintModelEnum model)
{
    KnobChoicePtr knob = sessionKnob<KnobChoice>(layer, kTexturePaintSessionParamPaintModel);

    if (knob) {
        knob->setValue((int)model);
    }
}

NATRON_NAMESPACE_EXIT
