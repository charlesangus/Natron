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

#include "SceneClips.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneFileSource.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

NATRON_NAMESPACE_ENTER

namespace SceneClips {
namespace {
    QString
    tr(const char* text)
    {
        return EffectInstance::tr(text);
    }

    QString
    q(const std::string& text)
    {
        return QString::fromStdString(text);
    }

    struct FileTimes {
        double start = 0.;
        bool hasSamples = false;
        // Whether a time other than 0 is sampled, which an Alembic file's sample at 0 hides.
        bool sampledPastZero = false;
        double timeCodesPerSecond = 24.;
    };

    FileTimes
    getFileTimes(const PXR_NS::SdfLayerRefPtr& layer,
                 int number)
    {
        FileTimes times;
        const std::set<double> samples = layer->ListAllTimeSamples();

        times.hasSamples = !samples.empty();
        times.sampledPastZero = (samples.size() > 1) || (times.hasSamples && (*samples.begin() != 0.));
        if (times.hasSamples) {
            times.start = *samples.begin();
        } else if (layer->HasStartTimeCode()) {
            times.start = layer->GetStartTimeCode();
        } else {
            times.start = number;
        }
        times.timeCodesPerSecond = SceneFileSource::getTimeCodesPerSecond(layer);

        return times;
    }

    bool
    readFileTimes(const ClipFile& file,
                  FileTimes* times,
                  std::string* errorMessage)
    {
        PXR_NS::SdfLayerRefPtr layer = SceneFileSource::openLayer(file.path, errorMessage);

        if (!layer) {
            return false;
        }
        *times = getFileTimes(layer, file.number);

        return true;
    }

    /**
     * @brief USD's Alembic plug-in lists a time sample at 0 in every file, and its writer stores a
     * real one there holding the first sample's value, so a file's first sample is not where its
     * frames start.
     **/
    bool
    isAlembic(const std::string& path)
    {
        const std::size_t dot = path.find_last_of('.');

        return (dot != std::string::npos) && (QString::fromStdString(path.substr(dot + 1)).toLower() == QString::fromUtf8("abc"));
    }

    struct TimePoint {
        double stage;
        double clip;
    };

    // A repeat of the last point makes a jump: USD reads the clip before it up to that stage time.
    void
    appendPoint(std::vector<TimePoint>* points,
                double stage,
                double clip,
                bool repeat = false)
    {
        if (!repeat && !points->empty() && (points->back().stage == stage) && (points->back().clip == clip)) {
            return;
        }
        points->push_back(TimePoint { stage, clip });
    }

    // Drops the points a straight line through their neighbours already passes through. Two points
    // at one stage time, a jump, are kept.
    std::vector<TimePoint>
    withoutCollinearPoints(const std::vector<TimePoint>& points)
    {
        std::vector<TimePoint> kept;

        for (const TimePoint& p : points) {
            while (kept.size() >= 2) {
                const TimePoint& a = kept[kept.size() - 2];
                const TimePoint& b = kept.back();
                if (!((a.stage < b.stage) && (b.stage < p.stage))) {
                    break;
                }
                const double cross = (b.clip - a.clip) * (p.stage - b.stage) - (p.clip - b.clip) * (b.stage - a.stage);
                const double scale = std::abs(p.stage - a.stage) * (std::abs(a.clip) + std::abs(b.clip) + std::abs(p.clip) + 1.);
                if (std::abs(cross) > 1e-12 * scale) {
                    break;
                }
                kept.pop_back();
            }
            kept.push_back(p);
        }

        return kept;
    }

    bool
    wasCancelled(const AuthorArgs& args,
                 AuthorResult* result,
                 std::string* errorMessage)
    {
        if (args.cancelled && args.cancelled()) {
            result->cancelled = true;
            *errorMessage = tr("Cancelled.").toStdString();

            return true;
        }

        return false;
    }
} // anonymous namespace

std::vector<FrameFile>
listFrames(const std::string& pattern)
{
    std::vector<FrameFile> frames;

    if (!FileStampRegistry::hasFramePattern(pattern)) {
        return frames;
    }
    const std::shared_ptr<const std::vector<SequenceFile>> files = FileStampRegistry::instance().sequenceFiles(pattern);
    if (!files) {
        return frames;
    }
    for (const SequenceFile& file : *files) {
        // Frame then view order: the first entry of a frame is its lowest view.
        if (!frames.empty() && (frames.back().number == file.frame)) {
            continue;
        }
        FrameFile frame;
        frame.number = file.frame;
        frame.path = file.path;
        frames.push_back(frame);
    }

    return frames;
}

bool
discover(const DiscoverArgs& args,
         Sequence* sequence,
         std::string* errorMessage)
{
    sequence->files.clear();
    sequence->warnings.clear();
    if (!FileStampRegistry::hasFramePattern(args.pattern)) {
        *errorMessage = tr("%1 has no frame number (#### or a printf-style number) to read as a sequence.").arg(q(args.pattern)).toStdString();

        return false;
    }
    const std::vector<FrameFile> frames = listFrames(args.pattern);
    if (frames.empty()) {
        *errorMessage = tr("No file matches %1.").arg(q(args.pattern)).toStdString();

        return false;
    }
    if (args.startFrame > args.endFrame) {
        *errorMessage = tr("Start Frame %1 is after End Frame %2.").arg(args.startFrame).arg(args.endFrame).toStdString();

        return false;
    }
    const long long stride = (long long)(std::max)(1, args.framesPerFile) * (long long)(std::max)(1, args.frameStep);
    const long long start = args.startFrame;
    const long long lastExpected = start + ((args.endFrame - start) / stride) * stride;
    const long long expectedCount = (lastExpected - start) / stride + 1;

    for (const FrameFile& frame : frames) {
        if ((frame.number < start) || (frame.number > lastExpected) || (((frame.number - start) % stride) != 0)) {
            continue;
        }
        ClipFile file;
        file.number = frame.number;
        file.path = frame.path;
        file.span = (int)stride;
        file.ownFrames = (std::max)(1, args.framesPerFile);
        sequence->files.push_back(file);
    }
    std::vector<ClipFile>& files = sequence->files;
    if ((long long)files.size() != expectedCount) {
        long long missing = start + (long long)files.size() * stride;
        for (std::size_t i = 0; i < files.size(); ++i) {
            if (files[i].number != start + (long long)i * stride) {
                missing = start + (long long)i * stride;
                break;
            }
        }
        if ((args.missingFrames == eMissingFramesError) || (missing == start)) {
            *errorMessage = tr("No file numbered %1 matches %2.").arg(missing).arg(q(args.pattern)).toStdString();
            files.clear();

            return false;
        }
        for (std::size_t i = 0; i + 1 < files.size(); ++i) {
            files[i].span = files[i + 1].number - files[i].number;
        }
        files.back().span = (int)(lastExpected - files.back().number + stride);
    }
    if (files.size() == 1) {
        sequence->warnings.push_back(tr("One file matched %1.").arg(q(args.pattern)).toStdString());
    }

    return true;
} // discover

U64
getWarningsKey(const AuthorArgs& args,
               const std::string& templatePath)
{
    ContentHasher h;

    h.appendString(templatePath);
    h.appendString(args.clipPrimPath.GetString());
    h.appendString(args.clipSourcePrim.GetString());
    h.appendU64((U64)args.timeInFile);
    h.appendU64((U64)args.manifest);
    h.appendString(args.manifestFile);
    for (const ClipFile& file : args.sequence.files) {
        h.appendString(file.path);
        h.appendU64((U64)file.span);
    }

    return h.finalize();
}

bool
author(const AuthorArgs& args,
       AuthorResult* result,
       std::string* errorMessage)
{
    const std::vector<ClipFile>& files = args.sequence.files;

    if (files.empty() || !args.layer || !args.stageTimeOfFrame) {
        *errorMessage = tr("No sequence to author.").toStdString();

        return false;
    }
    if (args.clipPrimPath.IsEmpty() || !args.clipPrimPath.IsAbsolutePath() || !args.clipPrimPath.IsPrimPath()) {
        *errorMessage = tr("The clip prim \"%1\" is not an absolute prim path such as /World/Prim.").arg(q(args.clipPrimPath.GetString())).toStdString();

        return false;
    }
    if (args.clipSourcePrim.IsEmpty() || !args.clipSourcePrim.IsAbsolutePath() || !args.clipSourcePrim.IsPrimPath()) {
        *errorMessage = tr("The clip source prim \"%1\" is not an absolute prim path such as /World/Prim.").arg(q(args.clipSourcePrim.GetString())).toStdString();

        return false;
    }
    if (args.clipSet.empty()) {
        *errorMessage = tr("The clip set has no name.").toStdString();

        return false;
    }

    std::string noSamples;
    std::string otherRate;
    const auto note = [&](const ClipFile& file,
                          const FileTimes& times) {
        if (!times.hasSamples && noSamples.empty()) {
            noSamples = file.path;
        }
        if ((times.timeCodesPerSecond != args.timeCodesPerSecond) && otherRate.empty()) {
            otherRate = file.path;
        }
    };

    const bool alembic = isAlembic(files.front().path);
    bool alembicByNumber = false;
    std::vector<double> clipStart(files.size());
    if ((args.timeInFile == eTimeInFileFrameNumber) || alembic) {
        for (std::size_t i = 0; i < files.size(); ++i) {
            clipStart[i] = files[i].number;
        }
        if ((args.timeInFile == eTimeInFileAutomatic) && alembic) {
            FileTimes first;
            if (wasCancelled(args, result, errorMessage) || !readFileTimes(files.front(), &first, errorMessage)) {
                return false;
            }
            note(files.front(), first);
            // A file of one sample reads it at 0 either way; only a file of several plays otherwise.
            alembicByNumber = first.sampledPastZero;
        }
    } else {
        if (wasCancelled(args, result, errorMessage)) {
            return false;
        }
        FileTimes first;
        if (!readFileTimes(files.front(), &first, errorMessage)) {
            return false;
        }
        note(files.front(), first);
        clipStart.front() = first.start;
        if (files.size() > 1) {
            FileTimes last;
            if (wasCancelled(args, result, errorMessage) || !readFileTimes(files.back(), &last, errorMessage)) {
                return false;
            }
            note(files.back(), last);
            const double firstDelta = first.start - files.front().number;
            const double lastDelta = last.start - files.back().number;
            if (firstDelta == lastDelta) {
                for (std::size_t i = 0; i < files.size(); ++i) {
                    clipStart[i] = files[i].number + firstDelta;
                }
            } else if (first.start == last.start) {
                std::fill(clipStart.begin(), clipStart.end(), first.start);
            } else {
                clipStart.back() = last.start;
                for (std::size_t i = 1; i + 1 < files.size(); ++i) {
                    FileTimes times;
                    if (wasCancelled(args, result, errorMessage) || !readFileTimes(files[i], &times, errorMessage)) {
                        return false;
                    }
                    note(files[i], times);
                    clipStart[i] = times.start;
                }
            }
        }
    }

    PXR_NS::SdfLayerRefPtr manifest;
    if (args.manifest == eManifestFromFile) {
        if (args.manifestFile.empty()) {
            *errorMessage = tr("Manifest is From File, and Manifest File names no file.").toStdString();

            return false;
        }
        manifest = SceneFileSource::openLayer(args.manifestFile, errorMessage);
        if (!manifest) {
            return false;
        }
    } else {
        std::vector<PXR_NS::SdfLayerRefPtr> layers;
        const std::size_t count = (args.manifest == eManifestAllFiles) ? files.size() : 1;
        for (std::size_t i = 0; i < count; ++i) {
            if (wasCancelled(args, result, errorMessage)) {
                return false;
            }
            PXR_NS::SdfLayerRefPtr layer = SceneFileSource::openLayer(files[i].path, errorMessage);
            if (!layer) {
                return false;
            }
            note(files[i], getFileTimes(layer, files[i].number));
            layers.push_back(layer);
        }
        if (!layers.front()->GetPrimAtPath(args.clipSourcePrim)) {
            *errorMessage = tr("%1 has no prim at %2.").arg(q(files.front().path)).arg(q(args.clipSourcePrim.GetString())).toStdString();

            return false;
        }
        PXR_NS::SdfLayerHandleVector handles;
        handles.reserve(layers.size());
        for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
            handles.push_back(PXR_NS::SdfLayerHandle(layer));
        }
        manifest = PXR_NS::UsdClipsAPI::GenerateClipManifestFromLayers(handles, args.clipSourcePrim);
        if (!manifest) {
            *errorMessage = tr("USD could not make a clip manifest from %1.").arg(q(files.front().path)).toStdString();

            return false;
        }
    }

    // With matching ends, a pass but the last leaves out what repeats the first frame: the last
    // frame of the last file's own, and the frames it is held over after them.
    const long long firstNumber = files.front().number;
    const long long fullPeriod = (long long)files.back().number + files.back().span - firstNumber;
    const long long trim = (long long)files.back().span - (std::max)(1, files.back().ownFrames) + 1;
    long long period = fullPeriod;
    bool trimLast = false;
    if (args.loop && args.loopEndsMatch && (fullPeriod > trim)) {
        period = fullPeriod - trim;
        trimLast = true;
    }
    long long passes = 1;
    if (args.loop && (args.loopUntilFrame >= firstNumber + period)) {
        passes = (args.loopUntilFrame - firstNumber) / period + 1;
    }
    const double clipPerStage = (args.stageTimeCodesPerSecond > 0.) ? args.timeCodesPerSecond / args.stageTimeCodesPerSecond : 1.;

    std::vector<TimePoint> times;
    std::vector<TimePoint> active;
    bool holding = false;
    for (long long pass = 0; pass < passes; ++pass) {
        for (std::size_t i = 0; i < files.size(); ++i) {
            const long long begin = files[i].number + pass * period;
            long long end = begin + files[i].span;
            if ((pass > 0) && (begin > args.loopUntilFrame)) {
                break;
            }
            if (trimLast && (pass + 1 < passes) && (i + 1 == files.size())) {
                end -= trim;
            }
            if (end <= begin) {
                continue;
            }
            const double stageBegin = args.stageTimeOfFrame((double)begin);
            const double stageEnd = args.stageTimeOfFrame((double)end);
            appendPoint(&times, stageBegin, clipStart[i], holding);
            appendPoint(&times, stageEnd, clipStart[i] + (stageEnd - stageBegin) * clipPerStage);
            active.push_back(TimePoint { stageBegin, (double)i });
            // Without a jump USD interpolates across the held frames into the next file's sample.
            holding = (end - begin) > files[i].ownFrames;
        }
    }
    times = withoutCollinearPoints(times);

    PXR_NS::VtArray<PXR_NS::SdfAssetPath> assetPaths;
    assetPaths.reserve(files.size());
    for (const ClipFile& file : files) {
        assetPaths.push_back(PXR_NS::SdfAssetPath(file.path));
    }
    result->times.clear();
    result->times.reserve(times.size());
    for (const TimePoint& p : times) {
        result->times.push_back(PXR_NS::GfVec2d(p.stage, p.clip));
    }
    result->active.clear();
    result->active.reserve(active.size());
    for (const TimePoint& p : active) {
        result->active.push_back(PXR_NS::GfVec2d(p.stage, p.clip));
    }

    PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(args.layer, args.clipPrimPath);
    if (!spec) {
        *errorMessage = tr("USD could not author %1.").arg(q(args.clipPrimPath.GetString())).toStdString();

        return false;
    }
    PXR_NS::VtDictionary clipSet;
    clipSet[PXR_NS::UsdClipsAPIInfoKeys->assetPaths.GetString()] = PXR_NS::VtValue(assetPaths);
    clipSet[PXR_NS::UsdClipsAPIInfoKeys->primPath.GetString()] = PXR_NS::VtValue(args.clipSourcePrim.GetString());
    clipSet[PXR_NS::UsdClipsAPIInfoKeys->active.GetString()] = PXR_NS::VtValue(result->active);
    clipSet[PXR_NS::UsdClipsAPIInfoKeys->times.GetString()] = PXR_NS::VtValue(result->times);
    clipSet[PXR_NS::UsdClipsAPIInfoKeys->manifestAssetPath.GetString()] = PXR_NS::VtValue(PXR_NS::SdfAssetPath(manifest->GetIdentifier()));
    PXR_NS::VtDictionary clips;
    const PXR_NS::VtValue existing = spec->GetInfo(PXR_NS::UsdTokens->clips);
    if (existing.IsHolding<PXR_NS::VtDictionary>()) {
        clips = existing.UncheckedGet<PXR_NS::VtDictionary>();
    }
    clips[args.clipSet] = PXR_NS::VtValue(clipSet);
    spec->SetInfo(PXR_NS::UsdTokens->clips, PXR_NS::VtValue(clips));

    result->manifest = manifest;
    result->warnings = args.sequence.warnings;
    if (!noSamples.empty()) {
        result->warnings.push_back(tr("%1 has no time samples; a clip only supplies time samples, so it adds nothing.").arg(q(noSamples)).toStdString());
    }
    if (!otherRate.empty()) {
        result->warnings.push_back(tr("%1 has other time codes per second than the template file, whose rate the scene uses.").arg(q(otherRate)).toStdString());
    }
    if (alembicByNumber) {
        result->warnings.push_back(tr("%1 is an Alembic file, whose first time sample does not show where its frames start, so Time In File "
                                      "Automatic reads the sequence as Frame Number does: a file's time at its number is its number. "
                                      "Set Time In File to Frame Number to say so.")
                                       .arg(q(files.front().path))
                                       .toStdString());
    }

    return true;
} // author

void
Knobs::create(KnobHolder* holder,
              const KnobPagePtr& page,
              bool withClipPrimPath,
              bool withFrameOffset,
              const QString& clipSourcePrimHint)
{
    KnobBoolPtr sequenceKnob = AppManager::createKnob<KnobBool>(holder, tr("Sequence"));
    sequenceKnob->setName("sequence");
    sequenceKnob->setHintToolTip(tr("Reads File as a numbered sequence (shot.####.usd, sim.%04d.abc) played as one animated scene. "
                                    "The scene graph comes from the template file, and each frame's time samples from the file "
                                    "of that frame, through USD value clips: a file is opened when a value is first read from it, "
                                    "so a long sequence plays without composing all of it."));
    sequenceKnob->setDefaultValue(false);
    sequenceKnob->setAnimationEnabled(false);
    page->addKnob(sequenceKnob);
    sequence = sequenceKnob;

    KnobGroupPtr groupKnob = AppManager::createKnob<KnobGroup>(holder, tr("Clips"));
    groupKnob->setName("clips");
    groupKnob->setHintToolTip(tr("How the sequence is read."));
    groupKnob->setDefaultValue(true);
    page->addKnob(groupKnob);
    group = groupKnob;

    const auto addString = [&](const QString& label,
                               const std::string& name,
                               const QString& hint,
                               const std::string& defaultValue) {
        KnobStringPtr knob = AppManager::createKnob<KnobString>(holder, label);
        knob->setName(name);
        knob->setHintToolTip(hint);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        groupKnob->addKnob(knob);

        return knob;
    };
    const auto addInt = [&](const QString& label,
                            const std::string& name,
                            const QString& hint,
                            int defaultValue,
                            int minimum) {
        KnobIntPtr knob = AppManager::createKnob<KnobInt>(holder, label);
        knob->setName(name);
        knob->setHintToolTip(hint);
        knob->setDefaultValue(defaultValue);
        if (minimum > INT_MIN) {
            knob->setMinimum(minimum);
            knob->setDisplayMinimum(minimum);
        }
        knob->setAnimationEnabled(false);
        groupKnob->addKnob(knob);

        return knob;
    };
    const auto addBool = [&](const QString& label,
                             const std::string& name,
                             const QString& hint) {
        KnobBoolPtr knob = AppManager::createKnob<KnobBool>(holder, label);
        knob->setName(name);
        knob->setHintToolTip(hint);
        knob->setDefaultValue(false);
        knob->setAnimationEnabled(false);
        groupKnob->addKnob(knob);

        return knob;
    };
    const auto addChoice = [&](const QString& label,
                               const std::string& name,
                               const QString& hint,
                               const std::vector<ChoiceOption>& options) {
        KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(holder, label);
        knob->setName(name);
        knob->setHintToolTip(hint);
        knob->populateChoices(options);
        knob->setDefaultValue(0);
        knob->setAnimationEnabled(false);
        groupKnob->addKnob(knob);

        return knob;
    };
    const auto addFile = [&](const QString& label,
                             const std::string& name,
                             const QString& hint) {
        KnobFilePtr knob = AppManager::createKnob<KnobFile>(holder, label);
        knob->setName(name);
        knob->setHintToolTip(hint);
        knob->setFileExtensions({ "usd", "usda", "usdc", "usdz", "abc" });
        knob->setAnimationEnabled(false);
        groupKnob->addKnob(knob);

        return knob;
    };

    if (withClipPrimPath) {
        clipPrimPath = addString(tr("Clip Prim Path"), "clipPrimPath",
                                 tr("The prim the clips are authored on: it and its descendants read their time samples from the "
                                    "sequence. Empty is the template file's default prim, else its first root prim."),
                                 std::string());
    }
    clipSourcePrim = addString(tr("Clip Source Prim"), "clipSourcePrim",
                               tr("The prim of each file in the sequence whose time samples the clip prim reads. %1").arg(clipSourcePrimHint),
                               std::string());
    clipSet = addString(tr("Clip Set"), "clipSet",
                        tr("The name of the clip set authored. A prim can hold several clip sets, one per node reading a "
                           "sequence onto it; a set of the same name replaces the weaker one."),
                        "default");
    templateFile = addFile(tr("Template File"), "templateFile",
                           tr("The file the scene graph comes from: its prims, their types and their default values. Each "
                              "frame's time samples still come from the file of that frame. Empty is the first file of the "
                              "sequence used, at Start Frame."));
    startFrame = addInt(tr("Start Frame"), "startFrame",
                        tr("The number of the first file of the sequence used. Set to the first file on disk when File changes, "
                           "and followed by Reload while it is."),
                        1, INT_MIN);
    endFrame = addInt(tr("End Frame"), "endFrame",
                      tr("The number of the last file of the sequence used. Set to the last file on disk when File changes, "
                         "and followed by Reload while it is, so files added since are read."),
                      1, INT_MIN);
    frameStep = addInt(tr("Frame Step"), "frameStep",
                       tr("Uses every n-th file of the sequence, each held until the next one used."),
                       1, 1);
    framesPerFile = addInt(tr("Frames Per File"), "framesPerFile",
                           tr("How many frames each file holds: files are numbered this many frames apart, and each is read "
                              "for that many frames."),
                           1, 1);
    frameStep.lock()->setDisplayMaximum(10);
    framesPerFile.lock()->setDisplayMaximum(10);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("error", tr("Error").toStdString(),
                                       tr("A missing file is an error naming its number.").toStdString()));
        options.push_back(ChoiceOption("holdPrevious", tr("Hold Previous").toStdString(),
                                       tr("The file before a missing one is held over the gap.").toStdString()));
        missingFrames = addChoice(tr("Missing Frames"), "missingFrames",
                                  tr("What a file missing from the numbering between Start Frame and End Frame does."), options);
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("firstFile", tr("Generate From First File").toStdString(),
                                       tr("The attributes of the first file, which every file is taken to share. Opens only the "
                                          "first file.")
                                           .toStdString()));
        options.push_back(ChoiceOption("allFiles", tr("Generate From All Files").toStdString(),
                                       tr("The attributes of every file, for sequences whose files differ. Opens every file of the "
                                          "sequence, which takes a while on a long one.")
                                           .toStdString()));
        options.push_back(ChoiceOption("fromFile", tr("From File").toStdString(),
                                       tr("The manifest Manifest File names.").toStdString()));
        manifest = addChoice(tr("Manifest"), "manifest",
                             tr("The clip manifest: the attributes the clips may supply time samples for, which USD reads "
                                "instead of opening every clip file. A generated manifest is kept in memory; USDWrite writes it "
                                "beside the file it writes. The files opened for it are checked for time samples and their time "
                                "codes per second."),
                             options);
    }
    manifestFile = addFile(tr("Manifest File"), "manifestFile",
                           tr("The clip manifest file Manifest From File uses."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("automatic", tr("Automatic").toStdString(),
                                       tr("A file's time starts at its first time sample, wherever it sits; at its start time code "
                                          "when it has no time samples. The first and last files are opened to read it, every file "
                                          "when those two disagree. Alembic files are read as Frame Number does, with a warning when "
                                          "they hold several samples, as each lists a sample at 0 whatever its frames.")
                                           .toStdString()));
        options.push_back(ChoiceOption("frameNumber", tr("Frame Number").toStdString(),
                                       tr("A file's time at its number is its number. No file is opened to read it.").toStdString()));
        timeInFile = addChoice(tr("Time In File"), "timeInFile",
                               tr("Which time in a file shows at the frame of its number."), options);
    }
    loop = addBool(tr("Loop"), "loop",
                   tr("Repeats the sequence after its last frame until Loop Until Frame."));
    loopUntilFrame = addInt(tr("Loop Until Frame"), "loopUntilFrame",
                            tr("Plays the repeats up to this frame; later frames hold the frame shown at it."),
                            100, INT_MIN);
    loopEndsMatch = addBool(tr("Loop Ends Match"), "loopEndsMatch",
                            tr("The last frame of the sequence is the same as the first, so each repeat but the last leaves it "
                               "out and the loop plays without a doubled frame."));
    if (withFrameOffset) {
        KnobDoublePtr offset = AppManager::createKnob<KnobDouble>(holder, tr("Frame Offset"));
        offset->setName("frameOffset");
        offset->setHintToolTip(tr("Frames added to the project frame before the sequence is read: frame f shows the file "
                                  "numbered f + offset."));
        offset->setDefaultValue(0.);
        offset->setAnimationEnabled(false);
        groupKnob->addKnob(offset);
        frameOffset = offset;
    }

    refreshVisibility();
} // Knobs::create

void
Knobs::setReloadButton(const KnobButtonPtr& button)
{
    for (const KnobFileWPtr& weak : { templateFile, manifestFile }) {
        KnobFilePtr knob = weak.lock();
        if (knob) {
            knob->setReloadButton(button);
        }
    }
}

bool
Knobs::isOn() const
{
    KnobBoolPtr knob = sequence.lock();

    return knob && knob->getValue();
}

bool
Knobs::owns(const KnobI* knob) const
{
    const KnobI* knobs[] = {
        sequence.lock().get(),
        clipPrimPath.lock().get(),
        clipSourcePrim.lock().get(),
        clipSet.lock().get(),
        templateFile.lock().get(),
        startFrame.lock().get(),
        endFrame.lock().get(),
        frameStep.lock().get(),
        framesPerFile.lock().get(),
        missingFrames.lock().get(),
        manifest.lock().get(),
        manifestFile.lock().get(),
        timeInFile.lock().get(),
        loop.lock().get(),
        loopUntilFrame.lock().get(),
        loopEndsMatch.lock().get(),
        frameOffset.lock().get(),
    };

    return knob && (std::find(std::begin(knobs), std::end(knobs), knob) != std::end(knobs));
}

bool
Knobs::movesTemplate(const KnobI* knob) const
{
    const KnobI* knobs[] = {
        sequence.lock().get(),
        templateFile.lock().get(),
        startFrame.lock().get(),
        endFrame.lock().get(),
        frameStep.lock().get(),
        framesPerFile.lock().get(),
        missingFrames.lock().get(),
    };

    return knob && (std::find(std::begin(knobs), std::end(knobs), knob) != std::end(knobs));
}

void
Knobs::refreshVisibility()
{
    const bool on = isOn();
    KnobGroupPtr groupKnob = group.lock();

    if (groupKnob) {
        groupKnob->setSecret(!on);
    }
    KnobFilePtr fileKnob = file.lock();
    if (fileKnob) {
        fileKnob->setOpensSequences(on);
    }
    KnobChoicePtr manifestKnob = manifest.lock();
    setSceneKnobSecret(manifestFile.lock(), !(manifestKnob && (manifestKnob->getValue() == (int)eManifestFromFile)));
    KnobBoolPtr loopKnob = loop.lock();
    const bool looping = loopKnob && loopKnob->getValue();
    KnobIntPtr until = loopUntilFrame.lock();
    if (until) {
        until->setAllDimensionsEnabled(looping);
    }
    KnobBoolPtr endsMatch = loopEndsMatch.lock();
    if (endsMatch) {
        endsMatch->setAllDimensionsEnabled(looping);
    }
}

DiscoverArgs
Knobs::getDiscoverArgs(const std::string& pattern) const
{
    DiscoverArgs args;
    args.pattern = pattern;
    if (KnobIntPtr knob = startFrame.lock()) {
        args.startFrame = knob->getValue();
    }
    if (KnobIntPtr knob = endFrame.lock()) {
        args.endFrame = knob->getValue();
    }
    if (KnobIntPtr knob = frameStep.lock()) {
        args.frameStep = knob->getValue();
    }
    if (KnobIntPtr knob = framesPerFile.lock()) {
        args.framesPerFile = knob->getValue();
    }
    KnobChoicePtr missing = missingFrames.lock();
    args.missingFrames = (missing && (missing->getValue() == (int)eMissingFramesHoldPrevious)) ? eMissingFramesHoldPrevious : eMissingFramesError;

    return args;
}

std::string
Knobs::getTemplatePath(const std::string& pattern,
                       std::string* errorMessage) const
{
    const std::string chosen = SceneNodeAuthoring::getAnchoredFilePath(templateFile.lock());

    if (!chosen.empty()) {
        return chosen;
    }
    Sequence found;
    if (!discover(getDiscoverArgs(pattern), &found, errorMessage)) {
        return std::string();
    }

    return found.files.front().path;
}

void
Knobs::fillAuthorArgs(AuthorArgs* args) const
{
    if (KnobStringPtr knob = clipSet.lock()) {
        args->clipSet = knob->getValue();
    }
    KnobChoicePtr time = timeInFile.lock();
    args->timeInFile = (time && (time->getValue() == (int)eTimeInFileFrameNumber)) ? eTimeInFileFrameNumber : eTimeInFileAutomatic;
    KnobBoolPtr loopKnob = loop.lock();
    args->loop = loopKnob && loopKnob->getValue();
    if (KnobIntPtr knob = loopUntilFrame.lock()) {
        args->loopUntilFrame = knob->getValue();
    }
    KnobBoolPtr endsMatch = loopEndsMatch.lock();
    args->loopEndsMatch = endsMatch && endsMatch->getValue();
    KnobChoicePtr manifestKnob = manifest.lock();
    const int manifestMode = manifestKnob ? manifestKnob->getValue() : 0;
    args->manifest = (manifestMode == (int)eManifestAllFiles) ? eManifestAllFiles : (manifestMode == (int)eManifestFromFile) ? eManifestFromFile
                                                                                                                             : eManifestFirstFile;
    args->manifestFile = SceneNodeAuthoring::getAnchoredFilePath(manifestFile.lock());
}

void
Knobs::setRangeFromDisk(const std::string& pattern)
{
    const std::vector<FrameFile> frames = listFrames(pattern);
    KnobIntPtr start = startFrame.lock();
    KnobIntPtr end = endFrame.lock();

    if (frames.empty() || !start || !end) {
        return;
    }
    start->setValue(frames.front().number);
    end->setValue(frames.back().number);
}

void
Knobs::followRange(const std::vector<FrameFile>& before,
                   const std::vector<FrameFile>& after)
{
    KnobIntPtr start = startFrame.lock();
    KnobIntPtr end = endFrame.lock();

    if (before.empty() || after.empty() || !start || !end) {
        return;
    }
    if ((start->getValue() == before.front().number) && (after.front().number != before.front().number)) {
        start->setValue(after.front().number);
    }
    if ((end->getValue() == before.back().number) && (after.back().number != before.back().number)) {
        end->setValue(after.back().number);
    }
}
} // namespace SceneClips

NATRON_NAMESPACE_EXIT
