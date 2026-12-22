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

#ifndef Serialization_ProjectSerialization_h
#define Serialization_ProjectSerialization_h

#include "Global/Macros.h"

#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Serialization/BasicSerialization.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/Merge/MergeConflict.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER
namespace Serialization {

/**
 * @brief One project layer-registry entry: the layer and where it came from, as the value of
 * Engine's LayerRegistryEntry::OriginEnum. Built-in layers are never saved.
 **/
struct LayerRegistryEntrySerialization {
    LayerSerialization layer;
    int origin;

    LayerRegistryEntrySerialization()
        : layer()
        , origin(0)
    {
    }
};

/**
 * @brief The Natron build that saved a project.
 **/
struct ProjectSavedByVersionSerialization {
    int versionMajor;
    int versionMinor;
    int versionRevision;
    std::string gitBranch;
    std::string gitCommit;
    std::string operatingSystem;
    int bits;

    ProjectSavedByVersionSerialization()
        : versionMajor(-1)
        , versionMinor(-1)
        , versionRevision(-1)
        , gitBranch()
        , gitCommit()
        , operatingSystem()
        , bits(-1)
    {
    }
};

/**
 * @brief One template in the project, defined here or imported: its key, unique in the project and
 * named by the member nodes' origins, the template's identity shared by every version and every
 * import of it, its name and the version its base is, the folder its versions are published to,
 * the template file it was last read from, the SHA-256 of that file's project.yaml, when it was
 * read (ISO 8601, UTC), the nodes taken out of it by hand, and the snapshot that is the base of
 * the next update merge. The base is stored as the bundle member templates/<key>/base.yaml so the
 * merge still has it after the published file is overwritten.
 **/
struct TemplateImportSerialization {
    std::string key;
    // A UUID, 32 lowercase hex characters.
    std::string templateId;
    std::string name;
    // 0 for a template defined here and not yet published.
    int version = 0;
    std::string publishDir;
    std::string path;
    std::string contentHash;
    std::string importedAt;
    // The IDs of the project nodes Remove from Template took out, which the merge leaves alone
    // even when they lie between members.
    std::set<std::string> excluded;
    // How far updates pushed members aside to make room for the nodes they added, by the member's
    // ID in base. base keeps the template's own positions, so the next merge keeps the pushed
    // ones; a comparison with a version adds these offsets so a push is not listed as a move.
    std::map<std::string, std::pair<double, double>> pushed;
    // How much updates grew member backdrops to keep holding their members, width then height, by
    // the backdrop's ID in base; a comparison with a version adds these as it adds pushed.
    std::map<std::string, std::pair<double, double>> grown;
    // The members the import renamed because their name was taken here, template name then
    // local name, by the member's ID in base. base already carries the local names; a version
    // node still called by its template name gets the local one too, so the import's own renames
    // never read as edits.
    std::map<std::string, std::pair<std::string, std::string>> renamed;
    std::shared_ptr<ProjectSerialization> base;
};

/**
 * @brief The plug-in ID of the template node, which stands for a template in the node graph and
 * is never a member of one.
 **/
inline constexpr std::string_view kTemplateNodePluginId = "Template";

/**
 * @brief Whether a template key is usable: non-empty ASCII letters, digits and underscores, so it
 * is also a safe bundle folder name.
 **/
inline bool
isValidTemplateKey(std::string_view key)
{
    if (key.empty()) {
        return false;
    }
    for (char c : key) {
        const bool ok = ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9')) || (c == '_');
        if (!ok) {
            return false;
        }
    }

    return true;
}

/**
 * @brief The bundle member, relative to the bundle root, holding a template import's base.
 **/
inline std::string
templateBaseMember(std::string_view key)
{
    return "templates/" + std::string(key) + "/base.yaml";
}

/**
 * @brief The saved state of a project: the build that saved it, its id, its nodes, its knobs, the
 * formats and layers the user added, the timeline position and when it was created.
 **/
struct ProjectSerialization {
    ProjectSavedByVersionSerialization savedByVersion;

    // The Project::getProjectId() of the saved project, or empty if unknown.
    std::string projectId;

    NodeCollectionSerialization nodes;

    // The persistent project knobs that differ from their defaults.
    std::list<KnobSerialization> projectKnobs;

    // The user-defined pages with their knobs and groups, and the order of all pages by name.
    std::list<GroupKnobSerialization> userPages;
    std::list<std::string> pagesOrder;

    std::list<FormatSerialization> additionalFormats;
    std::list<LayerRegistryEntrySerialization> layers;
    std::list<TemplateImportSerialization> templates;

    // The conflicts the last template merge left unresolved, kept in the bundle beside
    // project.yaml rather than in it.
    std::vector<MergeConflict> mergeConflicts;
    int timelineCurrentTime;

    // Milliseconds since the epoch.
    long long creationDate;

    ProjectSerialization()
        : savedByVersion()
        , projectId()
        , nodes()
        , projectKnobs()
        , userPages()
        , pagesOrder()
        , additionalFormats()
        , layers()
        , templates()
        , mergeConflicts()
        , timelineCurrentTime(0)
        , creationDate(0)
    {
    }
};

} // namespace Serialization
NATRON_NAMESPACE_EXIT

#endif // Serialization_ProjectSerialization_h
