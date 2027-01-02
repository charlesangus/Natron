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

#ifndef Engine_ProjectMerge_h
#define Engine_ProjectMerge_h

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QString>

class QThreadPool;

#include "Engine/EngineFwd.h"
#include "Serialization/Merge/MergeConflict.h"
#include "Serialization/Ops/GraphOp.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Template updates and comparisons of the open project. Main thread only.
 **/
namespace ProjectMerge {
/**
 * @brief Applies a batch of operations to the open project and returns one result per operation,
 * in order. applyAllOrNothing() is one; the node graph passes one that does the same inside an
 * undo command.
 **/
typedef std::function<std::vector<Serialization::OpResult>(const std::vector<Serialization::GraphOp>&)> OpApplier;

/**
 * @brief applyGraphOps(), except that when any operation fails the ones that applied are undone,
 * leaving the project as it was. restored, when given, is false when undoing them failed too.
 **/
std::vector<Serialization::OpResult> applyAllOrNothing(const ProjectPtr& project,
                                                       const std::vector<Serialization::GraphOp>& ops,
                                                       bool* restored = nullptr);

// Knobs by node ID and knob name.
typedef std::set<std::pair<std::string, std::string>> KnobPins;

/**
 * @brief Node changes of an update turned down. leaveOut names nodes the update would add by their
 * ID in the template version, as their origin records it, since the merge gives each a fresh ID;
 * keep names live nodes the update would remove.
 *
 * A node left out is treated as a local deletion: each node reading from it reads instead from
 * what it read on its only connected input, followed through other nodes left out, and is left
 * unconnected when it read from none or from more than one. A node kept stays with its live state;
 * an input whose source the update removes is disconnected, and a node that read from it in the
 * live graph reads from it again where the update rewired that input to the kept node's only
 * source or left it unconnected. A kept node whose name an added node takes gets the next free one.
 **/
struct NodePins {
    std::set<std::string> leaveOut;
    std::set<std::string> keep;

    bool empty() const
    {
        return leaveOut.empty() && keep.empty();
    }
};

enum class UpdateStatus {
    // The merge changed the graph or raised conflicts.
    eUpdated,
    // The merge changed nothing and raised no conflict.
    eUpToDate,
    // The file is not a version of the import's template: its template ID differs or it has none.
    eTemplateMismatch,
    // Too few of the base's nodes are in the file for it to be a version of it.
    eLowMatch,
    eError,
};

struct UpdateResult {
    // False when nothing was merged or an operation could not be applied; error says why. The
    // graph, the template import and the project's saved conflicts are then left as they were.
    bool ok = false;
    UpdateStatus status = UpdateStatus::eError;
    QString error;
    // The conflicts this merge raised. Each is already resolved in the graph, mostly by keeping mine.
    std::vector<Serialization::MergeConflict> conflicts;
    // The template's nodes that took the next free name, another node of their group already
    // showing the one the template gives them.
    std::vector<Serialization::NameClash> nameClashes;
    // What was applied to the graph, and how each operation went.
    std::vector<Serialization::GraphOp> ops;
    std::vector<Serialization::OpResult> results;
};

/**
 * @brief Merges a version of a template into the project: base is the import's stored snapshot,
 * mine is the live project, theirs is the template file newPath without its template node. A file
 * whose template ID is not the import's is refused as eTemplateMismatch unless allowMismatch is
 * set. The knobs in keepMine keep their live state whatever the merge gives them. The
 * operations that turn the live graph into the merged one go through applier
 * (applyAllOrNothing() when it is empty). When one fails, the graph is put back as it was before
 * the update. When all of them apply, the import's base, path and version become theirs, and the
 * project's saved conflicts become the earlier ones still open plus this merge's; when merging the
 * same file again the graph does not change and the status is eUpToDate. The node changes
 * nodePins names are turned down.
 **/
UpdateResult updateFromTemplate(const ProjectPtr& project,
                                const std::string& templateKey,
                                const QString& newPath,
                                const OpApplier& applier = OpApplier(),
                                bool allowMismatch = false,
                                const KnobPins& keepMine = KnobPins(),
                                const NodePins& nodePins = NodePins());

// A published version of a template. date (ISO 8601 UTC) and author are what the file's manifest
// recorded when it was written, empty when it recorded nothing.
struct TemplateVersion {
    QString path;
    int version = 0;
    std::string date;
    std::string author;
};

// A template file, the template identity and version its template node holds, and who wrote it when.
struct PublishedFile {
    QString path;
    std::string templateId;
    int version = 0;
    std::string date;
    std::string author;
};

/**
 * @brief Every template file (*.ntpz) in dir with a template node, in file-name order. Only each
 * file's project.yaml is read, never its payloads; files that cannot be read are skipped. Safe to
 * call from any thread.
 **/
std::vector<PublishedFile> listPublishedFiles(const QString& dir);

/**
 * @brief The single low-priority thread that publish folders are scanned on, apart from the render
 * threads, which a slow network share must not hold. Main thread only.
 **/
QThreadPool* folderScanPool();

/**
 * @brief The newest version of the template templateId among the template files (*.ntpz) in dir,
 * by the version their template node holds, or nothing when none has that ID. Only each file's
 * project.yaml is read, never its payloads; files that cannot be read are skipped. Safe to call
 * from any thread.
 **/
std::optional<TemplateVersion> findLatestVersion(const QString& dir,
                                                 const std::string& templateId);

/**
 * @brief Every version of the template templateId among the template files (*.ntpz) in dir, the
 * newest first. A version found in several files is listed once, from the first file in file-name
 * order. Reads what findLatestVersion() reads, and is safe to call from any thread.
 **/
std::vector<TemplateVersion> listTemplateVersions(const QString& dir,
                                                  const std::string& templateId);

struct NodeChange {
    enum Kind {
        eAdded,
        eChanged,
        eRemoved,
    };

    Kind kind = eChanged;
    std::string nodeId;
    // The group the node is in, by ID, or empty at the top level.
    std::string parentId;
    // As in the live project, or as in the other snapshot for a removed node.
    std::string scriptName;
    std::string pluginID;
    bool hasPosition = false;
    double x = 0.;
    double y = 0.;
    // Where the node belongs in the live graph: x and y, except for a removed node, whose base
    // position is shifted by the offset of its nearest matched neighbour in the other snapshot's
    // wiring, or by its group's offset when no neighbour is matched. A group's offset is the median
    // of how far its matched nodes moved, so moving a whole template is no change.
    double placedX = 0.;
    double placedY = 0.;
    // eChanged: what differs, by knob name and input label.
    std::vector<std::string> knobs;
    std::vector<std::string> inputs;

    struct KnobChange {
        std::string name;
        // The live knob's label, or its name when the live node has no such knob.
        std::string label;
        // Absent when the knob is at its default on that side.
        std::optional<Serialization::KnobSerialization> before;
        std::optional<Serialization::KnobSerialization> after;
    };

    struct InputChange {
        std::string label;
        // The source's script name, empty when unconnected.
        std::string before;
        std::string after;
    };

    // eChanged: knobs and inputs again, in the same order, with each side's state.
    std::vector<KnobChange> knobChanges;
    std::vector<InputChange> inputChanges;
    // eChanged with renamed: the script name in the other snapshot.
    std::string previousScriptName;

    struct Link {
        std::string input;
        std::string nodeId;
    };

    // eRemoved: in the other snapshot, the node's sources by its input label, and the nodes in its
    // group that read from it by their input label.
    std::vector<Link> sources;
    std::vector<Link> readers;
    bool renamed = false;
    // eChanged: the node's size, colour or overlay colour changed.
    bool appearance = false;
    bool userKnobs = false;
    bool roto = false;
    bool tracker = false;
    // The plug-in, plug-in version, Python module or parent changed.
    bool recreated = false;
};

struct ChangeSummary {
    // Added and changed nodes in the live graph's order, then the removed ones in the other's.
    std::vector<NodeChange> nodes;
    // The project knobs that differ, by name, and whether its formats, layers, variables or user
    // pages do.
    std::vector<std::string> projectKnobs;
    bool projectData = false;
    // The two snapshots compared, in their editable state with knobs in their saved form: the
    // other version, under the IDs of the live nodes its nodes stand for, and the live project.
    std::shared_ptr<const Serialization::ProjectSerialization> other;
    std::shared_ptr<const Serialization::ProjectSerialization> live;
    // The other version as it was given, before its IDs were mapped to the live nodes: what
    // recompare() compares with again. Every comparison made again from this one shares it.
    std::shared_ptr<const Serialization::ProjectSerialization> source;
    // For a template version, the live nodes the comparison covers besides those other has; null
    // when it covers every node.
    std::shared_ptr<const std::set<std::string>> scope;
    // The template import other is a version of, empty when it is not one.
    std::string templateKey;
    // Other is what the live project is about to become, as in an update preview: removed nodes are
    // placed where other has them, with no group offset taken off.
    bool exactPlacement = false;
    // In an update preview, the live nodes the template covers that keep edits of their own through
    // the update: how the graph the update would make differs there from the version it updates
    // to, as compare() lists changes, with that version as before. A node the artist added between
    // members is listed as added, and a node of the version the artist deleted, which the update
    // leaves deleted, as removed. Empty outside an update preview.
    std::vector<NodeChange> kept;
    // kept as the update preview found it, before recompare() dropped what the artist has since
    // undone, so an undo of that brings it back; null outside an update preview.
    std::shared_ptr<const std::vector<NodeChange>> keptFound;
    // The version kept is measured against, in the same form as other; null outside an update
    // preview.
    std::shared_ptr<const Serialization::ProjectSerialization> keptOther;
    // The template import keptOther is a version of.
    std::string keptTemplateKey;
    // Viewer nodes are left out of nodes, and recompare() leaves them out again: a comparison with
    // a graph whose viewers the artist keeps as they are, such as a render catalogue snapshot's.
    bool viewersLeftOut = false;

    const NodeChange* find(const std::string& nodeId) const;

    const NodeChange* findKept(const std::string& nodeId) const;

    /**
     * @brief The node of the other snapshot with that ID, with its children for a group, or null.
     **/
    const Serialization::NodeSerialization* otherNode(const std::string& nodeId) const;

    /**
     * @brief The node of keptOther with that ID, with its children for a group, or null.
     **/
    const Serialization::NodeSerialization* keptNode(const std::string& nodeId) const;
};

/**
 * @brief The comparison previous made, made again against the same other version, as after an edit
 * of the live project. A template version is matched with the live nodes again and filtered as the
 * first comparison filtered it, so a restored node is matched through its origin. It shares
 * previous's source, so a pick recorded against that source still finds it. In an update preview,
 * a kept deletion the artist has restored, which restoreOperations() gives a fresh ID with the
 * deleted node as its origin, is neither kept nor listed as a node the update removes, and comes
 * back as kept when the restore is undone. An empty summary when
 * previous has no other version.
 **/
ChangeSummary recompare(const ProjectPtr& project,
                        const ChangeSummary& previous);

// Drops the Viewer nodes from summary's nodes and sets its viewersLeftOut.
void leaveViewersOut(ChangeSummary* summary);

/**
 * @brief How the live project differs from other, node by node, matched by ID: nodes the live
 * project has and other does not are added, the reverse are removed. Changes to the project's
 * own knobs, formats, layers and variables are listed apart. Nothing is changed.
 **/
ChangeSummary compare(const ProjectPtr& project,
                      const Serialization::ProjectSerialization& other);

/**
 * @brief compare() against the project file at path. When the live nodes' origins name the file's
 * nodes more often than the live nodes' own IDs do, the file is a version of that template import
 * and is compared as compareWithTemplateBase() compares the import with its base. Returns false with error set when it cannot be read.
 **/
bool compareWithFile(const ProjectPtr& project,
                     const QString& path,
                     ChangeSummary* summary,
                     QString* error);

/**
 * @brief How the nodes of a template import differ from the import's stored base: the base's
 * nodes stand for the live nodes the merge would match them with, and only those nodes and the
 * nodes added inside the import's groups are listed. Returns false with error set when the project
 * has no such import or it has no base.
 **/
bool compareWithTemplateBase(const ProjectPtr& project,
                             const std::string& templateKey,
                             ChangeSummary* summary,
                             QString* error);

/**
 * @brief What updateFromTemplate() would do, worked out without changing the project.
 **/
struct UpdatePreview {
    // eUpdated when the update would change the graph or raise conflicts; the other statuses as
    // updateFromTemplate() returns them, with error set for all but eUpToDate.
    UpdateStatus status = UpdateStatus::eError;
    QString error;
    // eUpdated: the live project compared with the graph the update would make, as compare()
    // compares it, so that the ghosts are the nodes the update adds, the added nodes the ones it
    // removes and the changed nodes the ones it changes. Its picks take single changes of the update.
    ChangeSummary summary;
    // The conflicts the update would raise, each kept as mine in summary.
    std::vector<Serialization::MergeConflict> conflicts;
    // The version the file holds, 0 when it is not a version of the import's template.
    int version = 0;
};

UpdatePreview previewUpdate(const ProjectPtr& project,
                            const std::string& templateKey,
                            const QString& newPath,
                            bool allowMismatch = false);

/**
 * @brief For a ghost of an update preview's summary that stands for a node the update adds, the
 * ID NodePins::leaveOut names it by; empty for any other node.
 **/
std::string leaveOutId(const ChangeSummary& summary,
                       const std::string& nodeId);

/**
 * @brief Whether pins turn down the change an update preview's summary shows for nodeId: a ghost
 * of a node the update adds that stays out, or a live node the update removes that stays.
 **/
bool isTurnedDown(const ChangeSummary& summary,
                  const NodePins& pins,
                  const std::string& nodeId);

/**
 * @brief A readable report of what changed from summary's other snapshot to its live one: the
 * nodes added, removed and moved, the knobs changed with both values, and the connections
 * changed, one change per line under a heading per kind. Kinds with no change say "none".
 **/
QString changeReport(const ChangeSummary& summary);

/**
 * @brief What restoring a node does to an input that read from it in the other version and that
 * the artist has since wired to something else. An input left empty, or still on what the node
 * read from in the other version, always goes back to the restored node.
 **/
enum class SpliceMode {
    // Leave the input, and report it so the artist can choose.
    eAsk,
    // Leave the input.
    eKeepMine,
    // Connect the input to the restored node.
    eEverywhere,
};

/**
 * @brief An input that a restore left wired as the artist has it, by node IDs: reader's input
 * read from restored in the other version and reads from source (empty when unconnected) now.
 **/
struct PendingSplice {
    std::string readerId;
    std::string input;
    std::string restoredId;
    std::string sourceId;
};

/**
 * @brief The operations that bring back nodes of summary's other version that the live project no
 * longer has, by ID, under their IDs: each at its placed position with its knobs, a group with
 * everything inside it. From a template version, a node and its children belong to the import
 * again instead: each takes a fresh ID and keeps its ID in the version as its origin, as an
 * imported node does, so pending names the restored node by its fresh ID. A node takes a fresh script name when a live node of its group has its
 * name, and the inputs and expressions of the restored nodes that name it follow. An input of a
 * restored node connects to its source when that is live in the same group or restored with it,
 * and stays empty otherwise. Restored nodes that read from each other are wired as in the other
 * version. A live node that read from a restored node in the other version is connected to it
 * again on that input, as mode says when the artist has rewired the input since; under eAsk each
 * such input is added to pending. An ID the live project has, or that the other version does not,
 * is skipped, as is a node inside a group restored with it. Outside a template version, a restored
 * group with a node whose ID the live project has fails the restore. Returns false with error set, and no
 * operations, when a node's group is neither live nor restored with it. When every node asked for
 * is a removal in summary's kept edits rather than in its nodes, the nodes come from keptOther.
 **/
bool restoreOperations(const ProjectPtr& project,
                       const ChangeSummary& summary,
                       const std::vector<std::string>& nodeIds,
                       SpliceMode mode,
                       std::vector<Serialization::GraphOp>* ops,
                       std::vector<PendingSplice>* pending,
                       QString* error);

/**
 * @brief The operations that give changed nodes, by ID, their other version's state of everything
 * that changed: knobs, inputs, script name, appearance (size, colour and overlay colour), user
 * knobs, roto shapes and tracks. An input goes back to its source in the other version when that
 * is live in the node's group, and is disconnected otherwise. A script name another node of the
 * group holds is left as it is. A node changed in summary's kept edits goes back to keptOther,
 * the version the update keeps those edits against; otherwise to other. Nodes changed in neither
 * are skipped.
 **/
std::vector<Serialization::GraphOp> revertOperations(const ProjectPtr& project,
                                                     const ChangeSummary& summary,
                                                     const std::vector<std::string>& nodeIds);

/**
 * @brief The operation that gives one changed knob of a changed node its other version's state,
 * or false when summary lists no such change.
 **/
bool takeKnobOperations(const ProjectPtr& project,
                        const ChangeSummary& summary,
                        const std::string& nodeId,
                        const std::string& knobName,
                        std::vector<Serialization::GraphOp>* ops);

/**
 * @brief The operations that delete added nodes, by ID. The nodes reading from one are connected
 * to the source of the input Node::getInputReconnectedOnDelete() names, as deleting the node in
 * the graph connects them, and are disconnected when it names none or when they are Links or
 * Local Links. Nodes that are not added in
 * summary are skipped.
 **/
std::vector<Serialization::GraphOp> removeAddedOperations(const ProjectPtr& project,
                                                          const ChangeSummary& summary,
                                                          const std::vector<std::string>& nodeIds);

/**
 * @brief A splice choice for each of pending, appended to the project's merge conflicts in place
 * of any for the same input: Mine (Keep My Wiring) leaves the input as it is, Theirs (Splice In)
 * connects it to the restored node.
 **/
void addSpliceChoices(const ProjectPtr& project,
                      const std::vector<PendingSplice>& pending);

/**
 * @brief The splice choice for one pending input.
 **/
Serialization::MergeConflict spliceChoice(const PendingSplice& splice);

/**
 * @brief What conflict is about, in a line, as the conflict lists show it.
 **/
QString conflictLabel(const Serialization::MergeConflict& conflict);

enum class ConflictSide {
    eMine,
    eTheirs,
    eBase,
};

/**
 * @brief One way to resolve a conflict: a side, or the handler option named option.
 **/
struct ConflictChoice {
    ConflictSide side = ConflictSide::eMine;
    // Empty for a side.
    std::string option;
    QString label;
};

/**
 * @brief The choices to offer for conflict, in Mine, Theirs, Base, options order: each one whose
 * state can be put back in the project, less any whose result equals that of an earlier choice
 * offered. A side without state of its own is not offered (Base for a node only mine has, a group
 * the merge did not keep), nor Base where it is what Mine or Theirs already gives. A splice choice offers Keep My Wiring (Mine, always) and Splice
 * In (Theirs). Every UI and binding offers these and only these.
 **/
std::vector<ConflictChoice> availableChoices(const ProjectPtr& project,
                                             const Serialization::MergeConflict& conflict);

// "mine", "theirs" or "base" for a side, else the option's name: how scripts name a choice.
std::string choiceName(const ConflictChoice& choice);

/**
 * @brief The choice of availableChoices() that choiceName() calls name. False when it offers none
 * by that name.
 **/
bool findChoice(const ProjectPtr& project,
                const Serialization::MergeConflict& conflict,
                const std::string& name,
                ConflictChoice* choice);

/**
 * @brief Whether availableChoices() offers side: the knob, node, roto item or track it names is
 * still there, the side has a state of its own (a side whose input source or group the merge did
 * not keep has none), and it gives a result no earlier side gives.
 *
 * The state is, by kind: a value or curve key on a knob of a node, of a roto item or track, or of
 * the project; an input's source; an inserted chain's connections; a node's group and inputs
 * there; the knobs an adopted node left at their default; a roto item, track or spline warp. For
 * a delete-modify conflict the side that deleted deletes, the side that kept keeps the graph as
 * it is, and the base gives a node the knobs it had in the base.
 **/
bool canChooseSide(const ProjectPtr& project,
                   const Serialization::MergeConflict& conflict,
                   ConflictSide side);

/**
 * @brief The operations that give the project side's state for conflict, leaving the rest of the
 * graph as it is now, possibly none when it already has it. A node moved back into a group keeps
 * its ID; the nodes that read from it in the group it left are disconnected. A roto item or
 * track the node lost goes back at the end of its list. Returns false with error set when
 * canChooseSide() is false or the state no longer fits the graph. Keep My Wiring of a splice
 * choice gives none.
 **/
bool sideOperations(const ProjectPtr& project,
                    const Serialization::MergeConflict& conflict,
                    ConflictSide side,
                    std::vector<Serialization::GraphOp>* ops,
                    QString* error);

/**
 * @brief Whether availableChoices() offers conflict's handler option named option.
 **/
bool canChooseOption(const ProjectPtr& project,
                     const Serialization::MergeConflict& conflict,
                     const std::string& option);

/**
 * @brief sideOperations() for the state of conflict's handler option named option.
 **/
bool optionOperations(const ProjectPtr& project,
                      const Serialization::MergeConflict& conflict,
                      const std::string& option,
                      std::vector<Serialization::GraphOp>* ops,
                      QString* error);

} // namespace ProjectMerge

NATRON_NAMESPACE_EXIT

#endif // Engine_ProjectMerge_h
