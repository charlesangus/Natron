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

#include "MtlxDiagnostics.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

void
MtlxDiagnostics::translated(const MtlxMaterialReport& report)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (report.untranslatable.empty() && report.approximations.empty()) {
        if (_reports.erase(report.material) != 0) {
            ++_version;
        }
        return;
    }
    _reports[report.material] = report;
    ++_version;
}

void
MtlxDiagnostics::removed(const SdfPath& material)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_reports.erase(material) != 0) {
        ++_version;
    }
}

std::vector<MtlxMaterialReport>
MtlxDiagnostics::reports() const
{
    std::vector<MtlxMaterialReport> result;
    std::lock_guard<std::mutex> lock(_mutex);
    result.reserve(_reports.size());
    for (const auto& entry : _reports) {
        result.push_back(entry.second);
    }

    return result;
}

std::uint64_t
MtlxDiagnostics::version() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _version;
}

NATRON_NAMESPACE_EXIT
