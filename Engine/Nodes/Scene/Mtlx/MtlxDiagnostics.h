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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxDiagnostics_h
#define Engine_Nodes_Scene_Mtlx_MtlxDiagnostics_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The MaterialX diagnostics of one render index: for each material whose last translation
 * left something out or approximated it, that translation's report. A clean translation of a
 * material, or the removal of its prim, drops its report. Every member is MT-safe.
 **/
class MtlxDiagnostics
    : public MtlxDiagnosticsSink {
public:
    void translated(const MtlxMaterialReport& report) override;

    void removed(const PXR_NS::SdfPath& material) override;

    /**
     * @brief The reports held, by material path.
     **/
    std::vector<MtlxMaterialReport> reports() const;

    /**
     * @brief Changes each time reports() may give something else, so a reader can keep what it made
     * of them until then.
     **/
    std::uint64_t version() const;

private:
    mutable std::mutex _mutex;
    std::map<PXR_NS::SdfPath, MtlxMaterialReport> _reports;
    std::uint64_t _version = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxDiagnostics_h
