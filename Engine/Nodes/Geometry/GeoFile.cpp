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

#include "GeoFile.h"

#include <cctype>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <SequenceParsing.h>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Geo/GeoFileFormat.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/ReadTimeDomain.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {
bool
isDigit(char c)
{
    return c >= '0' && c <= '9';
}

const SequenceFile*
recordedFile(const std::vector<SequenceFile>& files,
             const std::string& path)
{
    for (const SequenceFile& file : files) {
        if (file.path == path) {
            return &file;
        }
    }

    return nullptr;
}

// The file of view among files[begin, *end), the files of one frame, setting *end past them.
const SequenceFile*
frameFile(const std::vector<SequenceFile>& files,
          std::size_t begin,
          std::size_t* end,
          ViewIdx view)
{
    *end = begin;
    while ((*end < files.size()) && (files[*end].frame == files[begin].frame)) {
        ++*end;
    }
    // Without a view token in the name every file sits under one view index.
    for (std::size_t j = begin; j < *end; ++j) {
        if (files[j].view == view.value()) {
            return &files[j];
        }
    }

    return &files[begin];
}

std::set<int>
existingFrames(const std::vector<SequenceFile>& files,
               ViewIdx view)
{
    std::set<int> frames;
    for (std::size_t i = 0; i < files.size();) {
        std::size_t end = i;
        const SequenceFile* file = frameFile(files, i, &end, view);
        if (file->identity.exists) {
            frames.insert(frames.end(), file->frame);
        }
        i = end;
    }

    return frames;
}

const SequenceFile*
nearestRecordedFile(const std::vector<SequenceFile>& files,
                    int frame,
                    ViewIdx view)
{
    const SequenceFile* best = nullptr;
    long long bestDistance = LLONG_MAX;
    for (std::size_t i = 0; i < files.size();) {
        std::size_t end = i;
        const SequenceFile* candidate = frameFile(files, i, &end, view);
        const long long distance = std::llabs((long long)files[i].frame - (long long)frame);
        i = end;
        if ((distance >= bestDistance) || !candidate->identity.exists) {
            continue;
        }
        best = candidate;
        bestDistance = distance;
    }

    return best;
}

GeoFile::ReadFunc
nativeReader(const EffectInstance* effect)
{
    return [effect](const std::string& path,
                    GeoDetailConstPtr* detail,
                    std::string* error) {
        GeoFileReadOptions options;
        if (effect) {
            options.aborted = [effect]() { return effect->aborted(); };
        }
        try {
            *detail = std::make_shared<const GeoDetail>(geoFileRead(path, options));
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return false;
        }

        return true;
    };
}

bool
readPinnedFile(const std::string& path,
               const FileIdentity& pinned,
               const GeoFile::ReadFunc& readFile,
               GeoDetailConstPtr* detail,
               std::string* error)
{
    if (FileStampRegistry::statNow(path) != pinned) {
        if (error) {
            *error = FileStampRegistry::changedOnDiskMessage(path);
        }

        return false;
    }
    GeoDetailConstPtr read;
    if (!readFile(path, &read, error)) {
        return false;
    }
    // A file rewritten in place while it was mapped may have decoded as either version.
    if (FileStampRegistry::statNow(path) != pinned) {
        if (error) {
            *error = FileStampRegistry::changedOnDiskMessage(path);
        }

        return false;
    }
    *detail = read;

    return true;
}

std::vector<std::string>
projectViewNames(EffectInstance* effect)
{
    std::vector<std::string> views;
    if (effect && effect->getApp() && effect->getApp()->getProject()) {
        views = effect->getApp()->getProject()->getProjectViewNames();
    }

    return views;
}

} // anonymous namespace

bool
GeoFile::isFrameSequencePattern(const std::string& pattern)
{
    if (pattern.find('#') != std::string::npos) {
        return true;
    }
    for (std::size_t i = pattern.find('%'); i != std::string::npos; i = pattern.find('%', i + 1)) {
        std::size_t j = i + 1;
        while (j < pattern.size() && isDigit(pattern[j])) {
            ++j;
        }
        if (j < pattern.size() && pattern[j] == 'd') {
            return true;
        }
    }
    for (std::size_t i = pattern.find("$F"); i != std::string::npos; i = pattern.find("$F", i + 1)) {
        const std::size_t j = i + 2;
        if (j == pattern.size() || !(std::isalpha((unsigned char)pattern[j]) || pattern[j] == '_')) {
            return true;
        }
    }

    return false;
}

std::string
GeoFile::normalizeFrameTokens(const std::string& pattern)
{
    std::string out;
    out.reserve(pattern.size());
    std::size_t i = 0;
    while (i < pattern.size()) {
        if (pattern.compare(i, 2, "$F") == 0) {
            std::size_t j = i + 2;
            while (j < pattern.size() && isDigit(pattern[j])) {
                ++j;
            }
            // $FOO is not a frame token; leave it as written.
            if (j == i + 2 && j < pattern.size() && (std::isalpha((unsigned char)pattern[j]) || pattern[j] == '_')) {
                out += pattern[i];
                ++i;
                continue;
            }
            const std::string padding = pattern.substr(i + 2, j - i - 2);
            out += padding.empty() ? std::string("%d") : "%0" + padding + "d";
            i = j;
            continue;
        }
        out += pattern[i];
        ++i;
    }

    return out;
}

std::string
GeoFile::expandPattern(EffectInstance* effect,
                       const std::string& value)
{
    std::string path = value;
    if (!path.empty() && effect && effect->getApp() && effect->getApp()->getProject()) {
        effect->getApp()->getProject()->canonicalizePath(path);
    }

    return normalizeFrameTokens(path);
}

std::string
GeoFile::expandPatternFor(EffectInstance* effect,
                          const KnobI* reader,
                          const std::string& value,
                          double time,
                          ViewIdx view)
{
    std::string path = value;
    if (!path.empty() && effect && effect->getApp() && effect->getApp()->getProject()) {
        effect->getApp()->getProject()->canonicalizePath(reader, path, time, view);
    }

    return normalizeFrameTokens(path);
}

std::string
GeoFile::resolvePath(EffectInstance* effect,
                     const std::string& pattern,
                     int frame,
                     ViewIdx view)
{
    if (!isFrameSequencePattern(pattern)) {
        return pattern;
    }

    return SequenceParsing::generateFileNameFromPattern(pattern, projectViewNames(effect), frame, view);
}

std::string
GeoFile::nearestExistingFrame(const std::string& pattern,
                              int frame,
                              ViewIdx view)
{
    if (!isFrameSequencePattern(pattern)) {
        return std::string();
    }
    const std::shared_ptr<const std::vector<SequenceFile>> files = FileStampRegistry::instance().sequenceFiles(pattern);
    const SequenceFile* nearest = files ? nearestRecordedFile(*files, frame, view) : nullptr;

    return nearest ? nearest->path : std::string();
}

U64
GeoFile::patternStamp(const std::string& pattern)
{
    if (pattern.empty()) {
        return 0;
    }
    FileStampRegistry& registry = FileStampRegistry::instance();

    return isFrameSequencePattern(pattern) ? registry.sequenceStamp(pattern) : registry.stamp(pattern);
}

bool
GeoFile::invalidatePatternIfCovered(const std::string& pattern,
                                    const std::vector<std::string>& paths)
{
    if (pattern.empty()) {
        return false;
    }
    for (const std::string& path : paths) {
        if (FileStampRegistry::coversSameFiles(path, pattern)) {
            FileStampRegistry::instance().invalidate(pattern);

            return true;
        }
    }

    return false;
}

namespace {
bool
readFrameWith(EffectInstance* effect,
              const std::string& pattern,
              GeoFileMissingFrameEnum missing,
              int frame,
              ViewIdx view,
              const GeoFile::ReadFunc& read,
              GeoDetailConstPtr* detail,
              std::string* error)
{
    std::string path = GeoFile::resolvePath(effect, pattern, frame, view);
    if (path.empty()) {
        *detail = std::make_shared<const GeoDetail>(GeoDetailBuilder().finish());

        return true;
    }

    FileStampRegistry& registry = FileStampRegistry::instance();
    std::shared_ptr<const std::vector<SequenceFile>> files;
    FileIdentity pinned;
    if (GeoFile::isFrameSequencePattern(pattern)) {
        files = registry.sequenceFiles(pattern);
        const SequenceFile* recorded = files ? recordedFile(*files, path) : nullptr;
        if (recorded) {
            pinned = recorded->identity;
        }
    } else {
        pinned = registry.identity(path);
    }

    if (!pinned.exists) {
        if (FileStampRegistry::statNow(path).exists) {
            if (error) {
                *error = FileStampRegistry::changedOnDiskMessage(path);
            }

            return false;
        }
        switch (missing) {
        case eGeoFileMissingFrameEmpty:
            *detail = std::make_shared<const GeoDetail>(GeoDetailBuilder().finish());

            return true;
        case eGeoFileMissingFrameHoldNearest: {
            const SequenceFile* nearest = files ? nearestRecordedFile(*files, frame, view) : nullptr;
            if (nearest) {
                path = nearest->path;
                pinned = nearest->identity;
                break;
            }
            if (error) {
                *error = "Geometry file '" + path + "' does not exist, and no other frame of the sequence does either";
            }

            return false;
        }
        case eGeoFileMissingFrameError:
        default:
            if (error) {
                *error = "Geometry file '" + path + "' does not exist";
            }

            return false;
        }
    }

    return readPinnedFile(path, pinned, read, detail, error);
}
} // anonymous namespace

bool
GeoFile::readFrame(EffectInstance* effect,
                   const std::string& pattern,
                   GeoFileMissingFrameEnum missing,
                   int frame,
                   ViewIdx view,
                   GeoDetailConstPtr* detail,
                   std::string* error)
{
    return readFrameWith(effect, pattern, missing, frame, view, nativeReader(effect), detail, error);
}

bool
GeoFile::readFrameAt(EffectInstance* effect,
                     const std::string& pattern,
                     const ReadTimeDomain::Settings& settings,
                     double time,
                     ViewIdx view,
                     const ReadFunc& read,
                     GeoDetailConstPtr* detail,
                     std::string* error)
{
    const auto fail = [error](const std::string& message) {
        if (error) {
            *error = message;
        }

        return false;
    };
    const auto empty = [detail]() {
        *detail = std::make_shared<const GeoDetail>(GeoDetailBuilder().finish());

        return true;
    };

    if (pattern.empty()) {
        return empty();
    }
    ReadTimeDomain::Result target;
    if (isFrameSequencePattern(pattern)) {
        const ReadTimeDomain::RangeTime mapped = ReadTimeDomain::mapIntoRange(time - ReadTimeDomain::effectiveTimeOffset(settings),
                                                                              settings.firstFrame, settings.lastFrame, settings.before, settings.after);
        if (mapped.kind == ReadTimeDomain::RangeTime::eWithin) {
            const int frame = (int)std::floor(mapped.time + 0.5);
            const std::shared_ptr<const std::vector<SequenceFile>> files = FileStampRegistry::instance().sequenceFiles(pattern);
            const std::set<int> frames = files ? existingFrames(*files, view) : std::set<int>();
            const std::string path = resolvePath(effect, pattern, frame, view);
            // A frame written since the sequence was stamped is not read in place of the nearest.
            if (!frames.count(frame) && FileStampRegistry::statNow(path).exists) {
                return fail(FileStampRegistry::changedOnDiskMessage(path));
            }
            target = ReadTimeDomain::resolve(time, settings, frames);
            if (target.kind == ReadTimeDomain::Result::eError) {
                return fail(settings.onMissingFrame == ReadTimeDomain::eMissingError
                                ? "Geometry file '" + path + "' does not exist"
                                : "Geometry file '" + path + "' does not exist, and no frame of the sequence near it does either");
            }
        } else {
            target = ReadTimeDomain::resolve(time, settings, std::set<int>());
        }
    } else {
        target = ReadTimeDomain::resolveStill(time, settings);
    }

    switch (target.kind) {
    case ReadTimeDomain::Result::eBlack:
        return empty();
    case ReadTimeDomain::Result::eError:
        return fail(target.message);
    case ReadTimeDomain::Result::eFile:
        break;
    }

    return readFrameWith(effect, pattern, eGeoFileMissingFrameError, target.frame, view, read, detail, error);
}

bool
GeoFile::isFrameVarying(const std::string& pattern,
                        const ReadTimeDomain::Settings& settings)
{
    // The geometry cache keys on time only for frame-varying nodes; without this every frame of a
    // sequence would be served the first frame's geometry. A single file differs across frames
    // only where the time domain makes frames outside its range empty or errors.
    const auto variesOutside = [](ReadTimeDomain::BeforeAfter mode) {
        return (mode == ReadTimeDomain::eBeforeAfterBlack) || (mode == ReadTimeDomain::eBeforeAfterError);
    };

    return isFrameSequencePattern(pattern) || variesOutside(settings.before) || variesOutside(settings.after);
}

void
GeoFile::frameRange(const std::string& pattern,
                    const ReadTimeDomain::Settings& settings,
                    double* first,
                    double* last)
{
    if (pattern.empty()) {
        *first = std::numeric_limits<int>::min();
        *last = std::numeric_limits<int>::max();

        return;
    }
    const ReadTimeDomain::FrameRange range = ReadTimeDomain::outputRange(settings);
    *first = range.min;
    *last = range.max;
}

void
GeoFile::refreshOriginalFrameRange(const KnobIntPtr& range,
                                   const std::string& pattern)
{
    if (!range || pattern.empty()) {
        return;
    }
    // Read's rule: a single file, or a sequence with no frame on disk, is frame 1.
    int first = 1;
    int last = 1;
    if (isFrameSequencePattern(pattern)) {
        const std::shared_ptr<const std::vector<SequenceFile>> files = FileStampRegistry::instance().sequenceFiles(pattern);
        const std::set<int> frames = files ? existingFrames(*files, ViewIdx(0)) : std::set<int>();
        if (!frames.empty()) {
            first = *frames.begin();
            last = *frames.rbegin();
        }
    }
    if ((range->getValue(0) != first) || (range->getValue(1) != last)) {
        range->setValues(first, last, ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
    }
}

void
GeoFile::reloadPattern(EffectInstance* effect,
                       const KnobFilePtr& file,
                       const std::string& pattern)
{
    // The file knob stamps its value as written, which differs from the pattern for a $F name.
    if (!pattern.empty()) {
        FileStampRegistry::instance().invalidate(pattern);
    }
    if (file) {
        file->reloadFile();
        if (!pattern.empty() && (pattern != file->getResolvedPath())) {
            KnobFile::reloadNodesReadingFiles(std::vector<std::string>(1, pattern), effect);
        }
    }
    NodePtr node = effect ? effect->getNode() : NodePtr();
    if (node) {
        node->markHashDirty();
    }
}

GeoFile::GeoFile(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoFile::~GeoFile()
{
}

const NodeSpec*
GeoFile::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoFile::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobFilePtr file = createKnob<KnobFile>(tr("File").toStdString());
    file->setName(kGeoFileParamFile);
    file->setHintToolTip(tr("The geometry file to read. For a sequence, write the frame number as #### (one # per "
                            "digit), %04d, $F (unpadded) or $F4 (padded to 4 digits). A file that exists but cannot "
                            "be read is an error; an empty name gives empty geometry.")
                             .toStdString());
    file->setFileExtensions({ kGeoFileExtension });
    file->setOpensSequences();
    file->setAnimationEnabled(false);
    page->addKnob(file);
    _file = file;

    KnobButtonPtr reload = file->createReloadButton(kGeoFileParamReload,
                                                    tr("Reads the files again, so geometry changed on disk is what the node outputs."));
    page->addKnob(reload);
    _reload = reload;

    _timeDomain.create(this, page);
    _originalFrameRange = getKnobByNameAndType<KnobInt>(kReaderParamNameOriginalFrameRange);
}

std::string
GeoFile::currentPattern() const
{
    const KnobFilePtr file = _file.lock();

    // getValue() is not const; it only reads the stored value.
    return file ? expandPattern(const_cast<GeoFile*>(this), file->getValue()) : std::string();
}

std::string
GeoFile::patternAt(double time,
                   ViewIdx view) const
{
    const KnobFilePtr file = _file.lock();

    // getValue() is not const; it only reads the stored value.
    return file ? expandPatternFor(const_cast<GeoFile*>(this), file.get(), file->getValue(), time, view) : std::string();
}

void
GeoFile::refreshOriginalFrameRange()
{
    refreshOriginalFrameRange(_originalFrameRange.lock(), currentPattern());
}

void
GeoFile::onEffectCreated(bool /*mayCreateFileDialog*/,
                         const CreateNodeArgs& /*args*/)
{
    _timeDomain.refreshKnobState();
}

void
GeoFile::onKnobsLoaded()
{
    _timeDomain.refreshKnobState();
    refreshOriginalFrameRange();
}

void
GeoFile::onFilesReloaded()
{
    refreshOriginalFrameRange();
}

void
GeoFile::getFrameRange(double* first,
                       double* last)
{
    frameRange(currentPattern(), _timeDomain.settingsAt(0.), first, last);
}

bool
GeoFile::knobChanged(KnobI* k,
                     ValueChangedReasonEnum reason,
                     ViewSpec /*view*/,
                     double /*time*/,
                     bool /*originatedFromMainThread*/)
{
    const KnobFilePtr fileKnob = _file.lock();
    if (fileKnob && (k == fileKnob.get())) {
        if (reason != eValueChangedReasonTimeChanged) {
            refreshOriginalFrameRange();
        }

        return false;
    }
    if (_timeDomain.knobChanged(k, reason)) {
        return true;
    }
    const KnobButtonPtr reload = _reload.lock();
    if (!reload || (k != reload.get())) {
        return false;
    }
    reloadPattern(this, _file.lock(), currentPattern());
    refreshOriginalFrameRange();

    return true;
}

void
GeoFile::appendNodeContentHash(ContentHasher& h) const
{
    h.appendU64(patternStamp(currentPattern()));
}

bool
GeoFile::refreshFileDependencies(const std::vector<std::string>& paths)
{
    if (!invalidatePatternIfCovered(currentPattern(), paths)) {
        return false;
    }
    purgeCaches();
    clearActionsCache();
    clearPersistentMessage(false);
    refreshOriginalFrameRange();

    return true;
}

StatusEnum
GeoFile::getPreferredMetadataAt(double time,
                                ViewIdx view,
                                NodeMetadata& metadata)
{
    metadata.setIsFrameVarying(isFrameVarying(patternAt(time, view), _timeDomain.settingsAt(time)));

    return eStatusOK;
}

StatusEnum
GeoFile::renderGeometry(const GeoRenderActionArgs& args,
                        GeoDetailConstPtr* outputDetail,
                        std::string* errorMessage)
{
    std::string error;
    if (!readFrameAt(this, patternAt(args.time, args.view), _timeDomain.settingsAt(args.time), args.time, args.view, nativeReader(this), outputDetail, &error)) {
        if (errorMessage) {
            *errorMessage = error;
        }

        return eStatusFailed;
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
