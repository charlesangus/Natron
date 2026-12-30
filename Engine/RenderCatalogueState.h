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

#ifndef Engine_RenderCatalogueState_h
#define Engine_RenderCatalogueState_h

#include "Global/Macros.h"

#include <cstddef>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/RenderCatalogue.h"
#include "Serialization/Ops/GraphOp.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_ENTER

namespace ProjectMerge {
struct ChangeSummary;
}

/**
 * @brief The graph a catalogue snapshot was taken from, kept as project bundle bytes.
 **/
namespace RenderCatalogueState {
// The project's editable state as a bundle. Main thread only.
std::vector<std::byte> captureGraphState(const ProjectPtr& project);

// state as a bundle, for a graph read from elsewhere, such as a background render's project file.
std::vector<std::byte> encodeGraphState(const Serialization::ProjectSerialization& state);

// The editable state a bundle holds.
bool decodeGraphState(const std::vector<std::byte>& bytes, Serialization::ProjectSerialization* state, std::string* error);

/**
 * @brief The operations that bring the project's graph back to the state in bytes. Viewers are
 * left as they are: no operation touches, creates or deletes a Viewer node. Main thread only.
 **/
bool restoreOperations(const ProjectPtr& project,
                       const std::vector<std::byte>& bytes,
                       std::vector<Serialization::GraphOp>* ops,
                       std::string* error);

/**
 * @brief How the project's graph differs from the state in bytes, as a graph comparison the node
 * graph shows: ghosts for the nodes the state has and the project no longer does, and so on, with
 * the state as the compared version. Viewer nodes are left out, now and when it is made again.
 * Main thread only.
 **/
bool compareWithGraphState(const ProjectPtr& project,
                           const std::vector<std::byte>& bytes,
                           ProjectMerge::ChangeSummary* summary,
                           std::string* error);

// The editable state of the project file at path, such as a background render's, as a bundle.
bool readProjectFileState(const std::string& path, std::vector<std::byte>* bytes, std::string* error);

// Writes bytes as the entry's graph member of storage, staged and renamed into place.
bool storeGraphState(CatalogueStorage& storage, const std::string& entryId, const std::vector<std::byte>& bytes, std::string* error);

// The entry's graph member of storage.
bool readGraphState(const CatalogueStorage& storage, const std::string& entryId, std::vector<std::byte>* bytes, std::string* error);

// Whether the project's graph, Viewers aside, is the one in bytes. Main thread only.
bool matchesGraphState(const ProjectPtr& project, const std::vector<std::byte>& bytes);
} // namespace RenderCatalogueState

NATRON_NAMESPACE_EXIT

#endif // Engine_RenderCatalogueState_h
