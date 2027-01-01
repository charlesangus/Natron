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

#include "Engine/MemoryGuard.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>

#include "Engine/MemoryInfo.h"

NATRON_NAMESPACE_ENTER

namespace MemoryGuard {
namespace {
    const std::uint64_t kMiB = 1024ULL * 1024ULL;
    const std::uint64_t kGiB = 1024ULL * kMiB;
    const char* const kFloorVariable = "NATRON_RENDER_MEMORY_FLOOR_MB";

    std::string
    fileText(const std::string& path)
    {
        std::ifstream file(path.c_str());
        if (!file) {
            return std::string();
        }
        std::stringstream contents;
        contents << file.rdbuf();

        return contents.str();
    }
} // anon namespace

const std::chrono::milliseconds Rule::kConfirm(500);
const std::chrono::milliseconds Rule::kSwapHeld(2000);
const std::chrono::milliseconds Machine::kMinInterval(100);

bool
parseCgroupBytes(const std::string& text,
                 std::uint64_t* bytes)
{
    std::istringstream field(text);
    std::string word;
    if (!(field >> word) || (word.find_first_not_of("0123456789") != std::string::npos)) {
        return false;
    }
    std::string trailing;
    if (field >> trailing) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(word.c_str(), &end, 10);
    if ((errno != 0) || !end || (*end != '\0')) {
        return false;
    }
    *bytes = (std::uint64_t)value;

    return true;
}

bool
parseSwapIns(const std::string& vmstat,
             std::uint64_t* pages)
{
    std::istringstream lines(vmstat);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string key;
        std::string value;
        if ((fields >> key >> value) && (key == "pswpin")) {
            return parseCgroupBytes(value, pages);
        }
    }

    return false;
}

std::string
cgroupPathOf(const std::string& selfCgroup)
{
    std::istringstream lines(selfCgroup);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.compare(0, 3, "0::") == 0) {
            std::string path = line.substr(3);
            while ((path.size() > 1) && (path.back() == '/')) {
                path.pop_back();
            }

            return path.empty() ? std::string("/") : path;
        }
    }

    return std::string();
}

Sample
sampleOf(const std::string& meminfo,
         std::uint64_t totalRam,
         const std::vector<CgroupText>& cgroups,
         const std::string& vmstat)
{
    Sample sample;
    unsigned long long availableKB = 0;
    if (!parseMemAvailableKB(meminfo, &availableKB)) {
        return sample;
    }
    sample.known = true;
    sample.headroom = (std::uint64_t)availableKB * 1024ULL;
    sample.capacity = totalRam;
    for (const CgroupText& cgroup : cgroups) {
        std::uint64_t limit = 0;
        std::uint64_t used = 0;
        if (!parseCgroupBytes(cgroup.max, &limit) || !parseCgroupBytes(cgroup.current, &used)) {
            continue;
        }
        sample.headroom = std::min(sample.headroom, (limit > used) ? limit - used : 0);
        if ((sample.capacity == 0) || (limit < sample.capacity)) {
            sample.capacity = limit;
        }
    }
    sample.swapInsKnown = parseSwapIns(vmstat, &sample.swapIns);

    return sample;
}

Sample
readMachine()
{
    std::vector<CgroupText> cgroups;
    std::string path = cgroupPathOf(fileText("/proc/self/cgroup"));
    // A cgroup's limit binds every cgroup below it, so each ancestor's limit counts as well.
    while (!path.empty()) {
        const std::string directory = std::string("/sys/fs/cgroup") + ((path == "/") ? std::string() : path);
        CgroupText cgroup;
        cgroup.max = fileText(directory + "/memory.max");
        if (!cgroup.max.empty()) {
            cgroup.current = fileText(directory + "/memory.current");
            cgroups.push_back(cgroup);
        }
        if (path == "/") {
            break;
        }
        const std::size_t slash = path.find_last_of('/');
        path = (slash == 0 || slash == std::string::npos) ? std::string("/") : path.substr(0, slash);
    }

    return sampleOf(fileText("/proc/meminfo"), (std::uint64_t)getSystemTotalRAM(), cgroups, fileText("/proc/vmstat"));
}

namespace {
    std::atomic<std::uint64_t> gTestFloor { 0 };
} // anon namespace

void
setFloorForTests(std::uint64_t bytes)
{
    gTestFloor.store(bytes);
}

std::uint64_t
floorOf(std::uint64_t capacity)
{
    const std::uint64_t testFloor = gTestFloor.load();
    if (testFloor > 0) {
        return testFloor;
    }
    const char* env = std::getenv(kFloorVariable);
    if (env && *env) {
        char* end = nullptr;
        const double megabytes = std::strtod(env, &end);
        if ((end != env) && (megabytes > 0.)) {
            const double bytes = megabytes * (double)kMiB;

            return (bytes >= (double)std::numeric_limits<std::uint64_t>::max()) ? std::numeric_limits<std::uint64_t>::max() : (std::uint64_t)bytes;
        }
    }

    return std::max(kGiB, capacity / 20);
}

std::string
sizeText(std::uint64_t bytes)
{
    char text[32];
    if (bytes >= kGiB) {
        std::snprintf(text, sizeof(text), "%.1f GiB", (double)bytes / (double)kGiB);
    } else {
        std::snprintf(text, sizeof(text), "%.0f MiB", (double)bytes / (double)kMiB);
    }

    return text;
}

bool
Rule::read(const Sample& sample,
           Clock::time_point now)
{
    if (!sample.known) {
        return _low;
    }
    const std::uint64_t floor = floorOf(sample.capacity);
    const bool under = sample.headroom < floor;
    if (under && !_under) {
        _underSince = now;
    }
    _under = under;
    const bool underHeld = under && (now - _underSince >= kConfirm);

    const bool tight = sample.headroom < sample.capacity / 10;
    if (!sample.swapInsKnown || !tight) {
        _checkpointed = false;
        _swapRising = false;
    } else if (!_checkpointed) {
        _checkpointed = true;
        _checkpoint = now;
        _checkpointSwapIns = sample.swapIns;
    } else if (now - _checkpoint >= kConfirm) {
        if (sample.swapIns > _checkpointSwapIns) {
            if (!_swapRising) {
                _swapRising = true;
                _swapSince = _checkpoint;
            }
        } else {
            _swapRising = false;
        }
        _checkpoint = now;
        _checkpointSwapIns = sample.swapIns;
    }
    const bool swapHeld = _swapRising && (_checkpoint - _swapSince >= kSwapHeld);

    const bool lowNow = underHeld || swapHeld;
    const std::uint64_t margin = floor / 10;
    const bool clear = !lowNow && !under && (sample.headroom - floor >= margin);
    if (!clear) {
        _recovering = false;
    } else if (!_recovering) {
        _recovering = true;
        _recoveringSince = now;
    }
    const bool recovered = _recovering && (now - _recoveringSince >= kConfirm);
    const bool low = lowNow || (_low && !recovered);
    if (low && !_low) {
        _lowSample = sample;
        _lowFloor = floor;
        _swapping = !underHeld;
    }
    _low = low;

    return _low;
}

Machine&
Machine::instance()
{
    static Machine machine;

    return machine;
}

bool
Machine::poll(Clock::time_point now,
              Rule* rule)
{
    const std::lock_guard<std::mutex> lock(_mutex);
    if (!_read || (now - _lastRead >= kMinInterval)) {
        _read = true;
        _lastRead = now;
        (void)_rule.read(readMachine(), now);
    }
    if (rule) {
        *rule = _rule;
    }

    return _rule.low();
}

namespace {
    std::string
    shortage(const Rule& rule)
    {
        const Sample& sample = rule.lowSample();
        if (rule.swapping()) {
            return "the machine is swapping with " + sizeText(sample.headroom) + " of memory left, the floor being " + sizeText(rule.lowFloor());
        }

        return "the machine has " + sizeText(sample.headroom) + " of memory left, under the floor of " + sizeText(rule.lowFloor());
    }
} // anon namespace

std::string
abortError(const std::string& renderer,
           const Rule& rule)
{
    return "The " + renderer + " render was stopped before the machine ran out of memory: " + shortage(rule) + ". Free memory, or set " + kFloorVariable + " to change the floor.";
}

std::string
warningText(const std::string& renderer,
            const Rule& rule)
{
    return "Memory is low: " + shortage(rule) + ". The " + renderer + " render goes on, but the machine may start to swap.";
}
} // namespace MemoryGuard

NATRON_NAMESPACE_EXIT
