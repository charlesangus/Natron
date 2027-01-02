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

#include "RenderCatalogueState.h"

#include <exception>
#include <list>
#include <memory>
#include <span>

#include <QtCore/QFile>

#include "Engine/EffectInstance.h"
#include "Engine/Project.h"
#include "Engine/ProjectMerge.h"

#include "Serialization/Bundle/ProjectBundle.h"
#include "Serialization/Bundle/ZipStore.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/Ops/SnapshotDiff.h"
#include "Serialization/Yaml/ManifestYaml.h"

NATRON_NAMESPACE_ENTER

namespace {

class ByteVectorZipOutput
    : public Serialization::ZipOutput {
public:
    explicit ByteVectorZipOutput(std::vector<std::byte>* bytes)
        : _bytes(bytes)
    {
    }

    void write(const void* data,
               std::size_t size) override
    {
        const std::byte* begin = static_cast<const std::byte*>(data);
        _bytes->insert(_bytes->end(), begin, begin + size);
    }

private:
    std::vector<std::byte>* _bytes;
};

void
removeViewers(std::list<Serialization::NodeSerializationPtr>* nodes)
{
    for (std::list<Serialization::NodeSerializationPtr>::iterator it = nodes->begin(); it != nodes->end();) {
        if (!*it || ((*it)->pluginID == PLUGINID_NATRON_VIEWER)) {
            it = nodes->erase(it);
        } else {
            removeViewers(&(*it)->children);
            ++it;
        }
    }
}

// The node lists are copied as they are pruned, so the pruning never reaches a serialization
// another holder shares.
void
copyNodes(std::list<Serialization::NodeSerializationPtr>* nodes)
{
    for (Serialization::NodeSerializationPtr& node : *nodes) {
        if (node) {
            node = std::make_shared<Serialization::NodeSerialization>(*node);
            copyNodes(&node->children);
        }
    }
}

Serialization::ProjectSerialization
withoutViewers(const Serialization::ProjectSerialization& state)
{
    Serialization::ProjectSerialization pruned = state;
    copyNodes(&pruned.nodes.nodes);
    removeViewers(&pruned.nodes.nodes);

    return pruned;
}

Serialization::ProjectSerialization
liveState(const ProjectPtr& project)
{
    Serialization::ProjectSerialization serialization;
    project->toSerialization(&serialization);

    return Serialization::editableState(serialization);
}

} // anon namespace

namespace RenderCatalogueState {

std::vector<std::byte>
encodeGraphState(const Serialization::ProjectSerialization& state)
{
    Serialization::ProjectBundleWriter writer;
    writer.setProject(state);
    Serialization::BundleManifest manifest;
    manifest.appVersion = NATRON_VERSION_STRING;
    writer.setManifest(manifest);
    std::vector<std::byte> bytes;
    ByteVectorZipOutput output(&bytes);
    writer.write(output);

    return bytes;
}

std::vector<std::byte>
captureGraphState(const ProjectPtr& project)
{
    return encodeGraphState(liveState(project));
}

bool
decodeGraphState(const std::vector<std::byte>& bytes,
                 Serialization::ProjectSerialization* state,
                 std::string* error)
{
    try {
        Serialization::ProjectBundleReader reader(std::span<const std::byte>(bytes.data(), bytes.size()));
        *state = Serialization::editableState(reader.readProject());
    } catch (const std::exception& e) {
        if (error) {
            *error = std::string("the snapshot's graph cannot be read: ") + e.what();
        }

        return false;
    }

    return true;
}

bool
readProjectFileState(const std::string& path,
                     std::vector<std::byte>* bytes,
                     std::string* error)
{
    try {
        Serialization::ProjectBundleReader reader(path);
        *bytes = encodeGraphState(Serialization::editableState(reader.readProject()));
    } catch (const std::exception& e) {
        if (error) {
            *error = std::string("the project file cannot be read: ") + e.what();
        }

        return false;
    }

    return true;
}

bool
storeGraphState(CatalogueStorage& storage,
                const std::string& entryId,
                const std::vector<std::byte>& bytes,
                std::string* error)
{
    const std::string member = CatalogueEntry::graphMember(entryId);
    QFile file(storage.stagingPath(member));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || (file.write(reinterpret_cast<const char*>(bytes.data()), (qint64)bytes.size()) != (qint64)bytes.size())) {
        if (error) {
            *error = "cannot write " + file.fileName().toStdString() + ": " + file.errorString().toStdString();
        }
        file.close();
        storage.abandonMember(member);

        return false;
    }
    file.close();

    return storage.commitMember(member, error);
}

bool
readGraphState(const CatalogueStorage& storage,
               const std::string& entryId,
               std::vector<std::byte>* bytes,
               std::string* error)
{
    const std::string member = CatalogueEntry::graphMember(entryId);
    if (!storage.materialize(member, error)) {
        return false;
    }
    QFile file(storage.absolutePath(member));
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = "cannot read " + file.fileName().toStdString() + ": " + file.errorString().toStdString();
        }

        return false;
    }
    const QByteArray data = file.readAll();
    const std::byte* begin = reinterpret_cast<const std::byte*>(data.constData());
    bytes->assign(begin, begin + data.size());

    return true;
}

bool
restoreOperations(const ProjectPtr& project,
                  const std::vector<std::byte>& bytes,
                  std::vector<Serialization::GraphOp>* ops,
                  std::string* error)
{
    ops->clear();
    Serialization::ProjectSerialization snapshot;
    if (!decodeGraphState(bytes, &snapshot, error)) {
        return false;
    }
    // The project goes through the bundle encoding as the snapshot did, so what the encoding
    // drops or rounds is not taken for a change.
    Serialization::ProjectSerialization live;
    if (!decodeGraphState(captureGraphState(project), &live, error)) {
        return false;
    }
    try {
        *ops = Serialization::diffSnapshots(withoutViewers(live), withoutViewers(snapshot));
    } catch (const std::exception& e) {
        if (error) {
            *error = std::string("the snapshot's graph cannot be compared with the project's: ") + e.what();
        }

        return false;
    }

    return true;
}

bool
compareWithGraphState(const ProjectPtr& project,
                      const std::vector<std::byte>& bytes,
                      ProjectMerge::ChangeSummary* summary,
                      std::string* error)
{
    Serialization::ProjectSerialization snapshot;
    if (!decodeGraphState(bytes, &snapshot, error)) {
        return false;
    }
    try {
        *summary = ProjectMerge::compare(project, snapshot);
    } catch (const std::exception& e) {
        if (error) {
            *error = std::string("the snapshot's graph cannot be compared with the project's: ") + e.what();
        }

        return false;
    }
    ProjectMerge::leaveViewersOut(summary);

    return true;
}

bool
matchesGraphState(const ProjectPtr& project,
                  const std::vector<std::byte>& bytes)
{
    std::vector<Serialization::GraphOp> ops;

    return restoreOperations(project, bytes, &ops, nullptr) && ops.empty();
}

} // namespace RenderCatalogueState

NATRON_NAMESPACE_EXIT
