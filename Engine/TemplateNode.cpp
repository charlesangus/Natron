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

#include "TemplateNode.h"

#include <algorithm>
#include <list>
#include <optional>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QDateTime>
#include <QMetaObject>
#include <QStringList>
#include <QThread>
#include <QThreadPool>
#include <QTimer>

#include "Engine/AppInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/ProjectMerge.h"

#include "Serialization/Merge/MergeConflict.h"
#include "Serialization/ProjectSerialization.h"
#include "Serialization/TemplateNodeSerialization.h"

NATRON_NAMESPACE_ENTER

struct TemplateNodePrivate {
    KnobStringWPtr key;
    KnobStringWPtr name;
    KnobStringWPtr templateId;
    KnobIntWPtr version;
    KnobPathWPtr publishDir;
    KnobStringWPtr newerVersion;
    KnobChoiceWPtr targetVersion;
    KnobButtonWPtr publish;
    KnobButtonWPtr refresh;
    KnobButtonWPtr updateToTarget;
    KnobButtonWPtr updateToLatest;
    KnobButtonWPtr updateFromFile;
    KnobButtonWPtr compareWithBase;
    KnobButtonWPtr addSelected;
    KnobButtonWPtr removeSelected;
    KnobButtonWPtr detach;
    // Set while the knobs are being set from the entry, whose own values must not go back to it.
    bool refreshing = false;

    // The last newer-version check asked for; a scan or result of an earlier one is dropped.
    // Main thread only.
    unsigned checkSequence = 0;

    // What the last scan found, the newest first. Main thread only.
    std::vector<ProjectMerge::TemplateVersion> versions;
    bool versionsScanned = false;
    // Whether the node has asked for the scan it makes when it first gets its template.
    bool firstScanAsked = false;

    // What the last deactivation detached, until the node is active again.
    struct Detached {
        Serialization::TemplateImportSerialization entry;
        std::vector<Serialization::MergeConflict> conflicts;
        std::list<std::pair<NodeWPtr, std::string>> origins;
    };
    std::optional<Detached> detached;
};

TemplateNode::TemplateNode(NodePtr node)
    : NoOpBase(node)
    , _imp(new TemplateNodePrivate())
{
}

TemplateNode::~TemplateNode()
{
}

std::string
TemplateNode::getPluginDescription() const
{
    return tr("Stands for a template in the node graph: its name, identity and versions, and the "
              "actions that publish it or update it to another version.")
        .toStdString();
}

namespace {

KnobStringPtr
readOnlyString(TemplateNode* holder,
               const KnobGroupPtr& group,
               const QString& label,
               const char* name,
               const QString& hint)
{
    KnobStringPtr knob = AppManager::createKnob<KnobString>(holder, label);
    knob->setName(name);
    knob->setAnimationEnabled(false);
    knob->setEvaluateOnChange(false);
    knob->setAllDimensionsEnabled(false);
    knob->setHintToolTip(hint);
    group->addKnob(knob);

    return knob;
}

KnobIntPtr
readOnlyInt(TemplateNode* holder,
            const KnobGroupPtr& group,
            const QString& label,
            const char* name,
            const QString& hint)
{
    KnobIntPtr knob = AppManager::createKnob<KnobInt>(holder, label);
    knob->setName(name);
    knob->setAnimationEnabled(false);
    knob->setEvaluateOnChange(false);
    knob->setAllDimensionsEnabled(false);
    knob->setHintToolTip(hint);
    group->addKnob(knob);

    return knob;
}

KnobButtonPtr
button(TemplateNode* holder,
       const KnobGroupPtr& group,
       const QString& label,
       const char* name,
       const QString& hint)
{
    KnobButtonPtr knob = AppManager::createKnob<KnobButton>(holder, label);
    knob->setName(name);
    knob->setEvaluateOnChange(false);
    knob->setHintToolTip(hint);
    group->addKnob(knob);

    return knob;
}

KnobGroupPtr
section(TemplateNode* holder,
        const KnobPagePtr& page,
        const QString& label,
        const char* name)
{
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, label);
    group->setName(name);
    group->setDefaultValue(true);
    page->addKnob(group);

    return group;
}

} // namespace

void
TemplateNode::initializeKnobs()
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Controls"));

    KnobGroupPtr templateInfo = section(this, page, tr("Template Info"), "templateInfo");

    KnobStringPtr key = AppManager::createKnob<KnobString>(this, tr("Template Key"));
    key->setName(Serialization::kTemplateParamKey);
    key->setAnimationEnabled(false);
    key->setEvaluateOnChange(false);
    key->setSecretByDefault(true);
    templateInfo->addKnob(key);
    _imp->key = key;

    KnobStringPtr name = AppManager::createKnob<KnobString>(this, tr("Template Name"));
    name->setName(Serialization::kTemplateParamName);
    name->setAnimationEnabled(false);
    name->setEvaluateOnChange(false);
    name->setHintToolTip(tr("The name of the template, which its published files are named after."));
    templateInfo->addKnob(name);
    _imp->name = name;

    _imp->templateId = readOnlyString(this, templateInfo, tr("Template ID"), Serialization::kTemplateParamId,
                                      tr("The identity every version of the template shares. Update To Latest only takes files with this ID."));
    _imp->version = readOnlyInt(this, templateInfo, tr("Version"), Serialization::kTemplateParamVersion,
                                tr("The version of the template the graph was last merged with or published as, 0 for a template that was never published. Its snapshot is the base of the next update."));

    KnobStringPtr newer = readOnlyString(this, templateInfo, tr("Newer Version"), Serialization::kTemplateParamNewerVersion,
                                         tr("A newer published version of the template, empty when the graph has the latest. "
                                            "Found by the last look at the publish folder: press Refresh to look again."));
    newer->setIsPersistent(false);
    _imp->newerVersion = newer;

    KnobGroupPtr publishing = section(this, page, tr("Publishing"), "publishing");

    KnobPathPtr publishDir = AppManager::createKnob<KnobPath>(this, tr("Publish Dir"));
    publishDir->setName(Serialization::kTemplateParamPublishDir);
    publishDir->setAnimationEnabled(false);
    publishDir->setEvaluateOnChange(false);
    publishDir->setHintToolTip(tr("The folder the template's versions are published to and looked for in. "
                                  "Press Refresh after changing it to list the versions it holds."));
    publishing->addKnob(publishDir);
    _imp->publishDir = publishDir;

    _imp->publish = button(this, publishing, tr("Publish"), "publish",
                           tr("Writes the template's members as the next version in the publish folder."));

    KnobGroupPtr templateUpdate = section(this, page, tr("Template Update"), "templateUpdate");

    KnobChoicePtr target = AppManager::createKnob<KnobChoice>(this, tr("Target Version"));
    target->setName("targetVersion");
    target->setAnimationEnabled(false);
    target->setEvaluateOnChange(false);
    target->setIsPersistent(false);
    target->setAddNewLine(false);
    target->setHintToolTip(tr("The published version Update To Target uses, with the date it was published and who "
                              "published it when the file records them. The newest version unless another is picked. "
                              "The list is what the last look at the publish folder found: press Refresh to look again."));
    templateUpdate->addKnob(target);
    _imp->targetVersion = target;
    setPublishedVersions(std::vector<ProjectMerge::TemplateVersion>());
    _imp->versionsScanned = false;

    _imp->refresh = button(this, templateUpdate, tr("Refresh"), "refresh",
                           tr("Looks in the publish folder again for the published versions of the template, for "
                              "Target Version and Newer Version."));

    KnobButtonPtr updateToTarget = button(this, templateUpdate, tr("Update To Target"), "updateToTarget",
                                          tr("Shows over the node graph what merging the Target Version into the graph would "
                                             "change, keeping the edits made here. Apply Update on the merge bar makes the "
                                             "change and reports it; Clear Comparison leaves the graph as it is."));
    updateToTarget->setAddNewLine(false);
    _imp->updateToTarget = updateToTarget;
    KnobButtonPtr updateToLatest = button(this, templateUpdate, tr("Update To Latest"), "updateToLatest",
                                          tr("Update To Target with the newest version in the publish folder, looked for "
                                             "afresh."));
    updateToLatest->setAddNewLine(false);
    _imp->updateToLatest = updateToLatest;
    _imp->updateFromFile = button(this, templateUpdate, tr("Update From File"), "updateFromFile",
                                  tr("Update To Target with a file of the template you choose."));
    _imp->compareWithBase = button(this, templateUpdate, tr("Compare With Base"), "compareWithBase",
                                   tr("Shows how the template's members differ from the version they were last "
                                      "imported, updated to or published as: the edits made here."));

    KnobGroupPtr members = section(this, page, tr("Members"), "members");

    KnobButtonPtr addSelected = button(this, members, tr("Add Selected"), "addSelected",
                                       tr("Makes the nodes selected in the node graph members of the template."));
    addSelected->setAddNewLine(false);
    _imp->addSelected = addSelected;
    KnobButtonPtr removeSelected = button(this, members, tr("Remove Selected"), "removeSelected",
                                          tr("Makes the selected members of the template ordinary nodes; they stay in the graph."));
    removeSelected->setAddNewLine(false);
    _imp->removeSelected = removeSelected;
    _imp->detach = button(this, members, tr("Detach"), "detach",
                          tr("Makes the members ordinary nodes and removes the template; the members stay."));

    if (AppInstancePtr app = getApp()) {
        if (ProjectPtr project = app->getProject()) {
            QObject::connect(project.get(), &Project::templateImportsChanged, this, &TemplateNode::refreshFromEntry);
        }
    }
}

void
TemplateNode::onKnobsLoaded()
{
    // A saved knob restores its enabled state, and these must stay read only.
    for (const KnobIPtr& knob : { KnobIPtr(_imp->templateId.lock()), KnobIPtr(_imp->version.lock()), KnobIPtr(_imp->newerVersion.lock()) }) {
        if (knob) {
            knob->setAllDimensionsEnabled(false);
        }
    }
    refreshFromEntry();
}

std::string
TemplateNode::getTemplateKey() const
{
    KnobStringPtr key = _imp->key.lock();

    return key ? key->getValue() : std::string();
}

void
TemplateNode::setNewerVersion(const std::string& text)
{
    KnobStringPtr newer = _imp->newerVersion.lock();
    if (newer && (newer->getValue() != text)) {
        newer->setValue(text);
    }
}

void
TemplateNode::refreshFromEntry()
{
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const std::string key = getTemplateKey();
    if (!project || key.empty() || _imp->refreshing) {
        return;
    }
    for (const Serialization::TemplateImportSerialization& entry : project->getTemplateImports()) {
        if (entry.key != key) {
            continue;
        }
        _imp->refreshing = true;
        _imp->templateId.lock()->setValue(entry.templateId);
        _imp->name.lock()->setValue(entry.name);
        _imp->version.lock()->setValue(entry.version);
        _imp->publishDir.lock()->setValue(entry.publishDir);
        _imp->refreshing = false;
        break;
    }
    updateNewerVersion();
    // Later changes of the entry never rescan: the folder is read again only when asked to.
    if (!_imp->firstScanAsked) {
        _imp->firstScanAsked = true;
        checkForNewerVersion();
    }
}

void
TemplateNode::updateNewerVersion()
{
    if (!_imp->versionsScanned) {
        return;
    }
    KnobIntPtr version = _imp->version.lock();
    const bool newer = version && !_imp->versions.empty() && (_imp->versions.front().version > version->getValue());
    setNewerVersion(newer ? _imp->versions.front().path.toStdString() : std::string());
}

std::string
TemplateNode::getNewerVersion() const
{
    KnobStringPtr newer = _imp->newerVersion.lock();

    return newer ? newer->getValue() : std::string();
}

namespace {

TemplateNode*
templateNodeOf(const NodeWPtr& weakNode)
{
    const NodePtr node = weakNode.lock();

    return node ? dynamic_cast<TemplateNode*>(node->getEffectInstance().get()) : 0;
}

// Several template edits in a row make one scan.
constexpr int kVersionCheckDelayMs = 300;

} // namespace

void
TemplateNode::checkForNewerVersion()
{
    AppInstancePtr app = getApp();
    if (!app || app->isBackground() || (QThread::currentThread() != qApp->thread())) {
        return;
    }
    const unsigned sequence = ++_imp->checkSequence;
    const NodeWPtr weakNode = getNode();
    QTimer::singleShot(kVersionCheckDelayMs, qApp, [weakNode, sequence]() {
        TemplateNode* self = templateNodeOf(weakNode);
        if (!self || (self->_imp->checkSequence != sequence)) {
            return;
        }
        KnobPathPtr publishDir = self->_imp->publishDir.lock();
        KnobStringPtr templateId = self->_imp->templateId.lock();
        if (!publishDir || !templateId) {
            return;
        }
        const QString dir = QString::fromStdString(publishDir->getValue());
        const std::string id = templateId->getValue();
        if (dir.isEmpty() || id.empty()) {
            self->setPublishedVersions(std::vector<ProjectMerge::TemplateVersion>());
            self->updateNewerVersion();

            return;
        }
        ProjectMerge::folderScanPool()->start([dir, id, weakNode, sequence]() {
            const std::vector<ProjectMerge::TemplateVersion> versions = ProjectMerge::listTemplateVersions(dir, id);
            QMetaObject::invokeMethod(qApp, [weakNode, sequence, versions]() {
                TemplateNode* self = templateNodeOf(weakNode);
                if (!self || (self->_imp->checkSequence != sequence)) {
                    return;
                }
                self->setPublishedVersions(versions);
                self->updateNewerVersion(); }, Qt::QueuedConnection);
        });
    });
}

std::vector<ProjectMerge::TemplateVersion>
TemplateNode::getPublishedVersions() const
{
    return _imp->versions;
}

bool
TemplateNode::hasScannedVersions() const
{
    return _imp->versionsScanned;
}

QString
TemplateNode::versionLabel(const ProjectMerge::TemplateVersion& version)
{
    QStringList parts;
    parts << QString::fromUtf8("v%1").arg(version.version, 3, 10, QLatin1Char('0'));
    if (!version.date.empty()) {
        const QDateTime date = QDateTime::fromString(QString::fromStdString(version.date), Qt::ISODate);
        parts << (date.isValid() ? date.toLocalTime().toString(QString::fromUtf8("yyyy-MM-dd HH:mm")) : QString::fromStdString(version.date));
    }
    if (!version.author.empty()) {
        parts << QString::fromStdString(version.author);
    }

    return parts.join(QString::fromUtf8("  "));
}

void
TemplateNode::setPublishedVersions(const std::vector<ProjectMerge::TemplateVersion>& versions)
{
    _imp->versions = versions;
    _imp->versionsScanned = true;
    KnobChoicePtr target = _imp->targetVersion.lock();
    if (!target) {
        return;
    }
    const std::string picked = target->getActiveEntry().id;
    std::vector<ChoiceOption> options;
    for (const ProjectMerge::TemplateVersion& version : versions) {
        options.push_back(ChoiceOption(std::to_string(version.version), versionLabel(version).toStdString(), version.path.toStdString()));
    }
    if (options.empty()) {
        // A choice needs a non-empty id; version ids are numbers, so "none" never matches one.
        ChoiceOption none("none", tr("No published version").toStdString(), std::string());
        none.disabled = true;
        options.push_back(none);
    }
    target->populateChoices(options);
    int index = 0;
    for (std::size_t i = 0; i < options.size(); ++i) {
        if (!picked.empty() && (options[i].id == picked)) {
            index = (int)i;
            break;
        }
    }
    if (target->getValue() != index) {
        target->setValue(index);
    }
}

std::optional<ProjectMerge::TemplateVersion>
TemplateNode::getTargetVersion() const
{
    KnobChoicePtr target = _imp->targetVersion.lock();
    if (_imp->versions.empty()) {
        return std::nullopt;
    }
    const int index = target ? target->getValue() : 0;
    if ((index < 0) || (index >= (int)_imp->versions.size())) {
        return _imp->versions.front();
    }

    return _imp->versions[index];
}

bool
TemplateNode::setTargetVersion(int version)
{
    KnobChoicePtr target = _imp->targetVersion.lock();
    for (std::size_t i = 0; i < _imp->versions.size(); ++i) {
        if (_imp->versions[i].version == version) {
            if (target) {
                target->setValue((int)i);
            }

            return true;
        }
    }

    return false;
}

namespace {

// The project, when removing a template node may detach its import: not while the project loads or
// closes, when nodes come and go with their entries, and not off the main thread.
ProjectPtr
projectForDetach(const AppInstancePtr& app)
{
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project || project->isProjectClosing() || project->isLoadingProject() || (QThread::currentThread() != qApp->thread())) {
        return ProjectPtr();
    }

    return project;
}

} // namespace

void
TemplateNode::onNodeDeactivated()
{
    const ProjectPtr project = projectForDetach(getApp());
    const std::string key = getTemplateKey();
    if (!project || key.empty() || project->findTemplateNode(key)) {
        return;
    }
    std::list<Serialization::TemplateImportSerialization> imports = project->getTemplateImports();
    std::list<Serialization::TemplateImportSerialization>::iterator found = std::find_if(imports.begin(), imports.end(), [&key](const Serialization::TemplateImportSerialization& entry) {
        return entry.key == key;
    });
    if (found == imports.end()) {
        return;
    }
    TemplateNodePrivate::Detached detached;
    detached.entry = *found;
    imports.erase(found);

    std::vector<Serialization::MergeConflict> kept;
    for (const Serialization::MergeConflict& conflict : project->getMergeConflicts()) {
        if (conflict.templateKey == key) {
            detached.conflicts.push_back(conflict);
        } else {
            kept.push_back(conflict);
        }
    }

    // Inactive nodes too: a member deleted before is one again if its removal is undone.
    NodesList nodes;
    project->getNodes_recursive(nodes, false);
    for (const NodePtr& node : nodes) {
        if (node->getOriginTemplate() == key) {
            detached.origins.push_back(std::make_pair(NodeWPtr(node), node->getOriginNode()));
            node->setOrigin(std::string(), std::string());
        }
    }
    project->setTemplateImports(imports);
    if (!detached.conflicts.empty()) {
        project->setMergeConflicts(kept);
    }
    _imp->detached = std::move(detached);
}

void
TemplateNode::onNodeActivated()
{
    if (!_imp->detached) {
        return;
    }
    const ProjectPtr project = projectForDetach(getApp());
    if (!project) {
        return;
    }
    const TemplateNodePrivate::Detached detached = std::move(*_imp->detached);
    _imp->detached.reset();
    // A paste of the node's cut copy took the entry back already.
    if (project->hasTemplateImport(detached.entry.key)) {
        return;
    }
    for (const std::pair<NodeWPtr, std::string>& origin : detached.origins) {
        const NodePtr node = origin.first.lock();
        if (node && node->getOriginTemplate().empty()) {
            node->setOrigin(detached.entry.key, origin.second);
        }
    }
    project->setTemplateImport(detached.entry);
    if (!detached.conflicts.empty()) {
        std::vector<Serialization::MergeConflict> conflicts = project->getMergeConflicts();
        conflicts.insert(conflicts.end(), detached.conflicts.begin(), detached.conflicts.end());
        project->setMergeConflicts(conflicts);
    }
}

bool
TemplateNode::restoreDetachedEntry()
{
    const ProjectPtr project = projectForDetach(getApp());
    if (!project || !_imp->detached || project->hasTemplateImport(_imp->detached->entry.key)) {
        return false;
    }
    project->setTemplateImport(_imp->detached->entry);

    return true;
}

void
TemplateNode::writeThrough()
{
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const std::string key = getTemplateKey();
    if (!project || key.empty()) {
        return;
    }
    for (Serialization::TemplateImportSerialization entry : project->getTemplateImports()) {
        if (entry.key != key) {
            continue;
        }
        const std::string name = _imp->name.lock()->getValue();
        const std::string publishDir = _imp->publishDir.lock()->getValue();
        if ((entry.name != name) || (entry.publishDir != publishDir)) {
            entry.name = name;
            entry.publishDir = publishDir;
            _imp->refreshing = true;
            project->setTemplateImport(entry);
            _imp->refreshing = false;
        }

        return;
    }
}

bool
TemplateNode::knobChanged(KnobI* k,
                          ValueChangedReasonEnum reason,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    if (k == _imp->key.lock().get()) {
        refreshFromEntry();

        return true;
    }
    if ((k == _imp->name.lock().get()) || (k == _imp->publishDir.lock().get())) {
        if (!_imp->refreshing && (reason != eValueChangedReasonTimeChanged) && (reason != eValueChangedReasonSlaveRefresh)) {
            writeThrough();
        }

        return true;
    }
    if (k == _imp->refresh.lock().get()) {
        checkForNewerVersion();

        return true;
    }
    const std::pair<KnobButtonWPtr, AppInstance::TemplateNodeActionEnum> actions[] = {
        { _imp->publish, AppInstance::eTemplateNodeActionPublish },
        { _imp->updateToLatest, AppInstance::eTemplateNodeActionUpdateToLatest },
        { _imp->updateFromFile, AppInstance::eTemplateNodeActionUpdateFromFile },
        { _imp->compareWithBase, AppInstance::eTemplateNodeActionCompareWithBase },
        { _imp->detach, AppInstance::eTemplateNodeActionDetach },
        { _imp->updateToTarget, AppInstance::eTemplateNodeActionUpdateToTarget },
        { _imp->addSelected, AppInstance::eTemplateNodeActionAddSelected },
        { _imp->removeSelected, AppInstance::eTemplateNodeActionRemoveSelected },
    };
    for (const std::pair<KnobButtonWPtr, AppInstance::TemplateNodeActionEnum>& action : actions) {
        if (k == action.first.lock().get()) {
            if (AppInstancePtr app = getApp()) {
                app->runTemplateNodeAction(getNode(), getTemplateKey(), action.second);
            }

            return true;
        }
    }

    return false;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_TemplateNode.cpp"
