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

#include "OverlayDrawProbe.h"

#include <chrono>
#include <cstring>

#include <QDebug>
#include <QFile>

NATRON_NAMESPACE_ENTER

OverlayDrawProbe* OverlayDrawProbe::s_instance = nullptr;
std::atomic<bool> OverlayDrawProbe::s_jobsEnabled { false };
std::atomic<unsigned long long> OverlayDrawProbe::s_jobsStarted { 0 };
std::atomic<unsigned long long> OverlayDrawProbe::s_jobsLanded { 0 };
std::mutex OverlayDrawProbe::s_jobsMutex;
std::vector<OverlayDrawProbe::JobRecord> OverlayDrawProbe::s_jobs;

double
OverlayDrawProbe::nowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool
OverlayDrawProbe::startFromEnvironment()
{
    const QString path = qEnvironmentVariable("NATRON_OVERLAY_DRAW_LOG");
    if (path.isEmpty()) {
        return false;
    }

    return start(path);
}

bool
OverlayDrawProbe::start(const QString& logPath)
{
    if (instance()) {
        return false;
    }
    std::FILE* log = std::fopen(QFile::encodeName(logPath).constData(), "a");
    if (!log) {
        qWarning() << "OverlayDrawProbe: cannot open" << logPath << "for appending";

        return false;
    }
    s_instance = new OverlayDrawProbe(log);
    s_jobsEnabled.store(true);

    return true;
}

void
OverlayDrawProbe::stop()
{
    OverlayDrawProbe* probe = s_instance;
    s_jobsEnabled.store(false);
    s_instance = nullptr;

    delete probe;
}

OverlayDrawProbe::OverlayDrawProbe(std::FILE* log)
    : _log(log)
    , _lists(0)
    , _rendererMs(0.)
    , _setupMs(0.)
    , _walkMs(0.)
    , _bboxMs(0.)
    , _toolsMs(0.)
    , _hostMs(0.)
    , _uploads(0)
{
}

OverlayDrawProbe::~OverlayDrawProbe()
{
    std::fclose(_log);
}

void
OverlayDrawProbe::noteJobStarted()
{
    if (jobsEnabled()) {
        s_jobsStarted.fetch_add(1);
    }
}

void
OverlayDrawProbe::noteJob(const JobRecord& record)
{
    if (!jobsEnabled()) {
        return;
    }
    if (std::strcmp(record.outcome, "landed") == 0) {
        s_jobsLanded.fetch_add(1);
    }
    std::lock_guard<std::mutex> lock(s_jobsMutex);
    s_jobs.push_back(record);
}

void
OverlayDrawProbe::noteOverlay(const OverlayRecord& record)
{
    _overlays.push_back(record);
}

void
OverlayDrawProbe::noteMapperState(const char* mapper,
                                  bool pending,
                                  bool complete)
{
    if (_overlays.empty()) {
        return;
    }
    OverlayRecord& record = _overlays.back();
    record.mapper = mapper;
    record.pending = record.pending || pending;
    record.complete = record.complete && complete;
}

void
OverlayDrawProbe::noteDrawList(double rendererMs,
                               unsigned long long uploads)
{
    ++_lists;
    _rendererMs += rendererMs;
    _uploads += uploads;
}

void
OverlayDrawProbe::noteDrawSetup(double setupMs)
{
    _setupMs += setupMs;
}

void
OverlayDrawProbe::noteWalk(double walkMs)
{
    _walkMs += walkMs;
}

void
OverlayDrawProbe::noteBBox(double bboxMs)
{
    _bboxMs += bboxMs;
}

void
OverlayDrawProbe::noteTools(double toolsMs)
{
    _toolsMs += toolsMs;
}

void
OverlayDrawProbe::noteHost(double hostMs)
{
    _hostMs += hostMs;
}

namespace {
// Script names are identifiers, so quotes and backslashes only need guarding against odd input.
std::string
jsonEscaped(const std::string& in)
{
    std::string out;
    for (char c : in) {
        if ((c == '"') || (c == '\\')) {
            out += '\\';
        }
        if (static_cast<unsigned char>(c) >= 0x20) {
            out += c;
        }
    }

    return out;
}
}

void
OverlayDrawProbe::notePass(double startMs,
                           double endMs,
                           double mapMs,
                           bool mapIncomplete,
                           double paintStartMs,
                           double finishMs)
{
    std::fprintf(_log, "{\"start_ms\": %.3f, \"end_ms\": %.3f, \"duration_ms\": %.4f", startMs, endMs, endMs - startMs);
    if (mapMs >= 0.) {
        std::fprintf(_log, ", \"map_ms\": %.4f, \"map_incomplete\": %d", mapMs, mapIncomplete ? 1 : 0);
    }
    if (paintStartMs >= 0.) {
        std::fprintf(_log, ", \"paint_ms\": %.4f, \"image_ms\": %.4f", endMs - paintStartMs, startMs - paintStartMs);
    }
    std::fprintf(_log, ", \"lists\": %d, \"renderer_ms\": %.4f, \"setup_ms\": %.4f, \"uploads\": %llu, \"walk_ms\": %.4f, \"bbox_ms\": %.4f, \"tools_ms\": %.4f, \"host_ms\": %.4f", _lists, _rendererMs, _setupMs, _uploads, _walkMs, _bboxMs, _toolsMs, _hostMs);
    if (finishMs >= 0.) {
        std::fprintf(_log, ", \"finish_ms\": %.4f", finishMs);
    }
    std::fprintf(_log, ", \"overlays\": [");
    for (std::size_t i = 0; i < _overlays.size(); ++i) {
        const OverlayRecord& o = _overlays[i];
        std::fprintf(_log, "%s{\"node\": \"%s\", \"relation\": \"%s\", \"visible\": %d, \"path\": \"%s\", \"legs\": %d, \"legs_gone\": %d, \"mapper\": \"%s\", \"pending\": %d, \"complete\": %d}",
                     i ? ", " : "", jsonEscaped(o.node).c_str(), o.relation, o.visible ? 1 : 0, o.path, o.legs, o.legsGone, o.mapper, o.pending ? 1 : 0, o.complete ? 1 : 0);
    }
    std::fprintf(_log, "], \"jobs_started\": %llu, \"jobs_landed\": %llu, \"jobs\": [", s_jobsStarted.load(), s_jobsLanded.load());
    std::vector<JobRecord> jobs;
    {
        std::lock_guard<std::mutex> lock(s_jobsMutex);
        jobs.swap(s_jobs);
    }
    for (std::size_t i = 0; i < jobs.size(); ++i) {
        const JobRecord& j = jobs[i];
        std::fprintf(_log, "%s{\"id\": %llu, \"start_ms\": %.3f, \"end_ms\": %.3f, \"prepare_ms\": %.3f, \"map_ms\": %.3f, \"prims\": %d, \"points\": %llu, \"evals\": %llu, \"outcome\": \"%s\", \"settled\": %d, \"chain_cached\": %d, \"legs\": [",
                     i ? ", " : "", j.id, j.startMs, j.endMs, j.prepareMs, j.mapMs, j.prims, j.points, j.evals, j.outcome, j.settled ? 1 : 0, j.prepare.chainCached ? 1 : 0);
        for (std::size_t k = 0; k < j.prepare.legs.size(); ++k) {
            const OverlayPointMap::PrepareStats::LegStat& l = j.prepare.legs[k];
            std::fprintf(_log, "%s{\"node\": \"%s\", \"kind\": \"%s\", \"fresh\": %d, \"settled\": %d, \"ms\": %.3f}",
                         k ? ", " : "", jsonEscaped(l.node).c_str(), l.kind, l.fresh ? 1 : 0, l.settled ? 1 : 0, l.ms);
        }
        std::fprintf(_log, "]}");
    }
    std::fprintf(_log, "]}\n");
    std::fflush(_log);
    _overlays.clear();
    _lists = 0;
    _rendererMs = 0.;
    _setupMs = 0.;
    _walkMs = 0.;
    _bboxMs = 0.;
    _toolsMs = 0.;
    _hostMs = 0.;
    _uploads = 0;
}

NATRON_NAMESPACE_EXIT
