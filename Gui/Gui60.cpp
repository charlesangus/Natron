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

#include "Gui.h"

#include <list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <QAction>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStringList>
#include <QThreadPool>
#include <QVBoxLayout>

#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/ProjectMerge.h"
#include "Engine/ProjectTemplate.h"
#include "Engine/TemplateNode.h"

#include "Gui/GuiAppInstance.h"
#include "Gui/GuiPrivate.h"
#include "Gui/LoopBlockOverlay.h"
#include "Gui/Menu.h"
#include "Gui/MergeConflictResolve.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/UndoHistory.h"

#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
std::vector<std::string>
projectFileFilters()
{
    std::vector<std::string> filters;
    filters.push_back(NATRON_PROJECT_FILE_EXT);
    filters.push_back(Project::folderProjectFileName().toStdString());

    return filters;
}

std::optional<Serialization::TemplateImportSerialization>
findImport(const ProjectPtr& project,
           const std::string& key)
{
    for (const Serialization::TemplateImportSerialization& entry : project->getTemplateImports()) {
        if (entry.key == key) {
            return entry;
        }
    }

    return std::nullopt;
}

TemplateNode*
templateNodeFor(const ProjectPtr& project,
                const std::string& key)
{
    const NodePtr node = project ? project->findTemplateNode(key) : NodePtr();

    return node ? dynamic_cast<TemplateNode*>(node->getEffectInstance().get()) : 0;
}

NodesList
selectionOf(NodeGraph* graph)
{
    NodesList nodes;
    if (!graph) {
        return nodes;
    }
    for (const NodeGuiPtr& gui : graph->getSelectedNodes()) {
        if (NodePtr node = gui->getNode()) {
            nodes.push_back(node);
        }
    }

    return nodes;
}

// A version a template node's scan found reads as its number; any other file by its name.
QString
updateTargetName(const ProjectPtr& project,
                 const std::string& key,
                 const QString& path)
{
    if (TemplateNode* templateNode = templateNodeFor(project, key)) {
        for (const ProjectMerge::TemplateVersion& version : templateNode->getPublishedVersions()) {
            if (version.path == path) {
                return QString::fromUtf8("v%1").arg(version.version, 3, 10, QLatin1Char('0'));
            }
        }
    }

    return QFileInfo(path).fileName();
}
} // anon namespace

QString
Gui::templateBaseDescription(const ProjectPtr& project,
                             const std::string& templateKey)
{
    const std::optional<Serialization::TemplateImportSerialization> entry = findImport(project, templateKey);
    const QString name = (entry && !entry->path.empty()) ? QFileInfo(QString::fromStdString(entry->path)).fileName() : QString::fromStdString(templateKey);

    return tr("the base of template %1").arg(name);
}

void
Gui::importTemplate()
{
    const std::string path = popOpenFileDialog(false, projectFileFilters(), _imp->_lastLoadProjectOpenedDir.toStdString(), false);
    if (path.empty()) {
        return;
    }
    QString error;
    const std::string key = MergeConflictResolve::importTemplate(this, QString::fromStdString(path), &error);
    if (key.empty()) {
        Notifications::error(tr("Import Template").toStdString(), error.toStdString());
    } else if (!error.isEmpty()) {
        Notifications::warning(tr("Import Template").toStdString(), tr("Only part of the template could be imported: %1").arg(error).toStdString());
    }
}

void
Gui::defineTemplate()
{
    const ProjectPtr project = getApp()->getProject();
    NodeGraph* graph = getLastSelectedGraph();
    if (!graph) {
        graph = getNodeGraph();
    }
    NodeCollectionPtr group = graph->getGroup();
    if (!group) {
        group = project;
    }
    NodesList nodes;
    for (const NodeGuiPtr& gui : graph->getSelectedNodes()) {
        if (NodePtr node = gui->getNode()) {
            nodes.push_back(node);
        }
    }
    NodePtr templateNode;
    QString error;
    MergeConflictResolve::runTemplateEdit(this, graph, tr("Define Template"), [&](TemplateEdit* edit) {
        if (!project->defineTemplate(nodes, std::string(), group, edit)) {
            error = edit->error;

            return false;
        }
        templateNode = edit->templateNode;

        return true;
    });
    if (!templateNode) {
        getApp()->showStatusMessage(tr("Define Template: %1").arg(error));

        return;
    }
    NodeGuiPtr templateGui = std::dynamic_pointer_cast<NodeGui>(templateNode->getNodeGui());
    if (templateGui) {
        graph->setSelection(NodesGuiList(1, templateGui));
        templateGui->setVisibleSettingsPanel(true);
    }
}

void
Gui::publishTemplate(const std::string& templateKey)
{
    // Not an undo step: like a save, it writes a file that an undo would not take back.
    TemplateEdit edit;
    QString error;
    const bool published = getApp()->getProject()->publishTemplate(templateKey, &error, &edit);
    const QString path = published ? edit.path : QString();
    if (path.isEmpty()) {
        getApp()->showStatusMessage(tr("Publish Template: %1").arg(error));
    } else {
        getApp()->showStatusMessage(tr("Published %1").arg(path));
    }
}

void
Gui::updateTemplateToLatest(const std::string& templateKey)
{
    const std::optional<Serialization::TemplateImportSerialization> entry = findImport(getApp()->getProject(), templateKey);
    if (!entry) {
        getApp()->showStatusMessage(tr("The project has no template import %1").arg(QString::fromStdString(templateKey)));

        return;
    }
    const QString dir = QString::fromStdString(entry->publishDir);
    const std::string templateId = entry->templateId;
    const QString name = QString::fromStdString(entry->name);
    getApp()->showStatusMessage(tr("Looking for the latest version of %1 in \"%2\"").arg(name).arg(dir));
    // Reading every file in the folder may be slow on a network share.
    QPointer<Gui> self(this);
    ProjectMerge::folderScanPool()->start([self, templateKey, templateId, name, dir]() {
        const std::optional<ProjectMerge::TemplateVersion> latest = ProjectMerge::findLatestVersion(dir, templateId);
        QMetaObject::invokeMethod(qApp, [self, templateKey, templateId, name, dir, latest]() {
            if (!self) {
                return;
            }
            // The import may have gone or been replaced while the folder was read.
            const std::optional<Serialization::TemplateImportSerialization> now = findImport(self->getApp()->getProject(), templateKey);
            if (!now || (now->templateId != templateId)) {
                return;
            }
            if (!latest) {
                self->getApp()->showStatusMessage(tr("No version of the template %1 is published in \"%2\"").arg(name).arg(dir));

                return;
            }
            self->updateTemplateFromPath(templateKey, latest->path); }, Qt::QueuedConnection);
    });
}

void
Gui::updateTemplateToTarget(const std::string& templateKey)
{
    TemplateNode* templateNode = templateNodeFor(getApp()->getProject(), templateKey);
    const std::optional<ProjectMerge::TemplateVersion> target = templateNode ? templateNode->getTargetVersion() : std::nullopt;
    if (!target) {
        updateTemplateToLatest(templateKey);

        return;
    }
    updateTemplateFromPath(templateKey, target->path);
}

void
Gui::updateTemplateFromFile(const std::string& templateKey)
{
    const std::optional<Serialization::TemplateImportSerialization> entry = findImport(getApp()->getProject(), templateKey);
    if (!entry) {
        getApp()->showStatusMessage(tr("The project has no template import %1").arg(QString::fromStdString(templateKey)));

        return;
    }
    const std::string dir = entry->publishDir.empty() ? _imp->_lastLoadProjectOpenedDir.toStdString() : entry->publishDir;
    const std::string chosen = popOpenFileDialog(false, projectFileFilters(), dir, false);
    if (chosen.empty()) {
        return;
    }
    updateTemplateFromPath(templateKey, QString::fromStdString(chosen));
}

ProjectMerge::UpdateStatus
Gui::previewTemplateUpdate(const std::string& templateKey,
                           const QString& path,
                           bool allowMismatch,
                           QString* error)
{
    const QString title = tr("Update from Template");
    const ProjectPtr project = getApp()->getProject();
    const std::shared_ptr<Serialization::ProjectSerialization> baseline = std::make_shared<Serialization::ProjectSerialization>();
    project->toSerialization(baseline.get());
    const ProjectMerge::UpdatePreview preview = ProjectMerge::previewUpdate(project, templateKey, path, allowMismatch);
    const QString name = updateTargetName(project, templateKey, path);
    if (error) {
        *error = preview.error;
    }
    switch (preview.status) {
    case ProjectMerge::UpdateStatus::eUpdated:
        _imp->pendingTemplateUpdate = GuiPrivate::PendingTemplateUpdate { templateKey, path, allowMismatch, preview.summary.source, baseline, ProjectMerge::KnobPins(), ProjectMerge::NodePins() };
        setGraphComparison(preview.summary, tr("the update to %1").arg(name));
        if (preview.conflicts.empty()) {
            getApp()->showStatusMessage(tr("Review the update to %1, then Apply Update").arg(name));
        } else {
            getApp()->showStatusMessage(tr("Review the update to %1, which will raise %n conflict(s), then Apply Update", "", (int)preview.conflicts.size()).arg(name));
        }

        return preview.status;
    case ProjectMerge::UpdateStatus::eUpToDate: {
        // Nothing in the graph changes, but the import still records the file it is up to date with.
        const ProjectMerge::UpdateResult result = MergeConflictResolve::updateFromTemplate(this, templateKey, path, allowMismatch);
        if (!result.ok) {
            if (error) {
                *error = result.error;
            }
            getApp()->showStatusMessage(tr("%1: %2").arg(title).arg(result.error));

            return ProjectMerge::UpdateStatus::eError;
        }
        getApp()->showStatusMessage(tr("The template is up to date with %1").arg(name));

        return preview.status;
    }
    case ProjectMerge::UpdateStatus::eTemplateMismatch:
        return preview.status;
    case ProjectMerge::UpdateStatus::eLowMatch:
        getApp()->showStatusMessage(preview.error);

        return preview.status;
    case ProjectMerge::UpdateStatus::eError:
        break;
    }
    getApp()->showStatusMessage(tr("%1: %2").arg(title).arg(preview.error));

    return preview.status;
}

void
Gui::updateTemplateFromPath(const std::string& templateKey,
                            const QString& path)
{
    QString error;
    if (previewTemplateUpdate(templateKey, path, false, &error) != ProjectMerge::UpdateStatus::eTemplateMismatch) {
        return;
    }
    QMessageBox box(QMessageBox::Warning, tr("Update from Template"), error, QMessageBox::Cancel, this);
    box.setObjectName(QString::fromUtf8("templateMismatchDialog"));
    QPushButton* mergeAnyway = box.addButton(tr("Merge Anyway"), QMessageBox::AcceptRole);
    mergeAnyway->setObjectName(QString::fromUtf8("mergeAnywayButton"));
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != mergeAnyway) {
        return;
    }
    previewTemplateUpdate(templateKey, path, true, 0);
}

bool
Gui::hasPendingTemplateUpdate() const
{
    return _imp->pendingTemplateUpdate.has_value();
}

bool
Gui::isKnobKeptInUpdate(const std::string& nodeId,
                        const std::string& knob) const
{
    return _imp->pendingTemplateUpdate && (_imp->pendingTemplateUpdate->keepOurs.count(std::make_pair(nodeId, knob)) > 0);
}

void
Gui::setKnobKeptInUpdate(const std::string& nodeId,
                         const std::string& knob,
                         bool keep)
{
    if (!_imp->pendingTemplateUpdate) {
        return;
    }
    ProjectMerge::KnobPins& pins = _imp->pendingTemplateUpdate->keepOurs;
    const std::pair<std::string, std::string> pin(nodeId, knob);
    const bool changed = keep ? pins.insert(pin).second : (pins.erase(pin) > 0);
    if (changed) {
        Q_EMIT graphComparisonChanged();
    }
}

bool
Gui::isNodeKeptInUpdate(const std::string& nodeId) const
{
    const ProjectMerge::ChangeSummary* summary = getGraphComparison();

    return _imp->pendingTemplateUpdate && summary && ProjectMerge::isTurnedDown(*summary, _imp->pendingTemplateUpdate->keepNodes, nodeId);
}

void
Gui::setNodeKeptInUpdate(const std::string& nodeId,
                         bool keep)
{
    const ProjectMerge::ChangeSummary* summary = getGraphComparison();
    const ProjectMerge::NodeChange* change = summary ? summary->find(nodeId) : 0;
    if (!_imp->pendingTemplateUpdate || !change) {
        return;
    }
    std::set<std::string>* pins = 0;
    std::string pin;
    if (change->kind == ProjectMerge::NodeChange::eAdded) {
        pins = &_imp->pendingTemplateUpdate->keepNodes.keep;
        pin = nodeId;
    } else if (change->kind == ProjectMerge::NodeChange::eRemoved) {
        pins = &_imp->pendingTemplateUpdate->keepNodes.leaveOut;
        pin = ProjectMerge::leaveOutId(*summary, nodeId);
    }
    if (!pins || pin.empty()) {
        return;
    }
    const bool changed = keep ? pins->insert(pin).second : (pins->erase(pin) > 0);
    if (changed) {
        Q_EMIT graphComparisonChanged();
    }
}

bool
Gui::applyTemplateUpdate()
{
    if (!_imp->pendingTemplateUpdate) {
        return false;
    }
    const GuiPrivate::PendingTemplateUpdate pending = *_imp->pendingTemplateUpdate;
    const QString title = tr("Update from Template");
    const ProjectPtr project = getApp()->getProject();
    const QString name = updateTargetName(project, pending.templateKey, pending.path);
    // Picks taken while previewing already changed the graph, so the report is measured from the graph as it was when the preview began.
    Serialization::ProjectSerialization before;
    if (pending.baseline) {
        before = *pending.baseline;
    } else {
        project->toSerialization(&before);
    }
    clearGraphComparison();

    const QUndoCommand* pushed = 0;
    const ProjectMerge::UpdateResult result = MergeConflictResolve::updateFromTemplate(this, pending.templateKey, pending.path, pending.allowMismatch, pending.keepOurs, pending.keepNodes, &pushed);
    switch (result.status) {
    case ProjectMerge::UpdateStatus::eUpdated:
        if (result.conflicts.empty()) {
            getApp()->showStatusMessage(tr("Updated to %1").arg(name));
        } else {
            getApp()->showStatusMessage(tr("Updated to %1 with %n conflict(s)", "", (int)result.conflicts.size()).arg(name));
        }
        break;
    case ProjectMerge::UpdateStatus::eUpToDate:
        getApp()->showStatusMessage(tr("The template is up to date with %1").arg(name));

        return true;
    case ProjectMerge::UpdateStatus::eTemplateMismatch:
    case ProjectMerge::UpdateStatus::eLowMatch:
        getApp()->showStatusMessage(result.error);

        return true;
    case ProjectMerge::UpdateStatus::eError:
        getApp()->showStatusMessage(tr("%1: %2").arg(title).arg(result.error));

        return true;
    }

    const ProjectMerge::ChangeSummary changes = ProjectMerge::compare(project, before);
    const std::optional<Serialization::TemplateImportSerialization> entry = findImport(project, pending.templateKey);
    const QString templateName = (entry && !entry->name.empty()) ? QString::fromStdString(entry->name) : QString::fromStdString(pending.templateKey);
    QStringList report;
    report << tr("Update of template %1 to %2").arg(templateName).arg(name);
    report << tr("Applied: %1").arg(QDateTime::currentDateTime().toString(Qt::ISODate));
    report << tr("From: %1").arg(QDir::toNativeSeparators(pending.path));
    report << QString();
    report << ProjectMerge::changeReport(changes);
    report << tr("Names already taken:");
    if (result.nameClashes.empty()) {
        report << QString::fromUtf8("  ") + tr("none");
    }
    for (const Serialization::NameClash& clash : result.nameClashes) {
        report << QString::fromUtf8("  ") + tr("%1: the template names it %2, which another node already has").arg(QString::fromStdString(clash.given)).arg(QString::fromStdString(clash.wanted));
    }
    report << tr("Conflicts raised: %1").arg(result.conflicts.size());
    _imp->templateUpdateReport = report.join(QString::fromUtf8("\n"));

    _imp->templateUpdateCommand = pushed;
    _imp->templateUpdateReportPath.clear();
    _imp->templateUpdateReportAppend.reset();
    const QString projectDir = project->getProjectPath();
    const QString projectFile = project->getProjectFilename();
    if (project->hasProjectBeenSavedByUser() && !projectDir.isEmpty() && !projectFile.isEmpty()) {
        const QString reportPath = QDir(projectDir).absoluteFilePath(QFileInfo(projectFile).completeBaseName() + QString::fromUtf8("_template_updates.txt"));
        QFile file(reportPath);
        const QByteArray text = (_imp->templateUpdateReport + QString::fromUtf8("\n\n")).toUtf8();
        if (file.open(QIODevice::WriteOnly | QIODevice::Append)) {
            const qint64 offset = file.size();
            if (file.write(text) == text.size()) {
                _imp->templateUpdateReportAppend = GuiPrivate::TemplateReportAppend { reportPath, offset, text };
            }
            _imp->templateUpdateReportPath = reportPath;
        } else {
            getApp()->showStatusMessage(tr("Updated to %1, but the report could not be written to %2").arg(name).arg(reportPath));
        }
    }

    if (!_imp->templateUpdateReportPath.isEmpty()) {
        _imp->templateUpdateReport += QString::fromUtf8("\n\n") + tr("Saved to %1").arg(QDir::toNativeSeparators(_imp->templateUpdateReportPath));
    }

    QDialog* dialog = _imp->templateUpdateReportDialog.data();
    QPlainTextEdit* text = 0;
    QPushButton* undo = 0;
    if (!dialog) {
        dialog = new QDialog(this);
        dialog->setObjectName(QString::fromUtf8("templateUpdateReportDialog"));
        dialog->setModal(false);
        dialog->resize(640, 480);
        QVBoxLayout* layout = new QVBoxLayout(dialog);
        text = new QPlainTextEdit(dialog);
        text->setObjectName(QString::fromUtf8("templateUpdateReportText"));
        text->setReadOnly(true);
        text->setLineWrapMode(QPlainTextEdit::NoWrap);
        layout->addWidget(text);
        QHBoxLayout* buttons = new QHBoxLayout;
        buttons->addStretch();
        undo = new QPushButton(tr("Undo Update"), dialog);
        undo->setObjectName(QString::fromUtf8("templateUpdateReportUndo"));
        undo->setToolTip(tr("Undoes the update as one step and takes its entry out of the report file. Only while "
                            "nothing else was done after it."));
        undo->setAutoDefault(false);
        buttons->addWidget(undo);
        QPushButton* ok = new QPushButton(tr("OK"), dialog);
        ok->setObjectName(QString::fromUtf8("templateUpdateReportOk"));
        ok->setDefault(true);
        buttons->addWidget(ok);
        layout->addLayout(buttons);
        QObject::connect(ok, &QPushButton::clicked, dialog, &QDialog::close);
        QObject::connect(undo, &QPushButton::clicked, this, [this]() {
            undoTemplateUpdate();
        });
        QPointer<QPushButton> undoButton(undo);
        QObject::connect(getUndoHistory(), &UndoHistory::changed, dialog, [this, undoButton]() {
            if (_imp->templateUpdateCommand && (getUndoHistory()->getLastCommand() != _imp->templateUpdateCommand)) {
                _imp->templateUpdateCommand = nullptr;
            }
            if (undoButton) {
                undoButton->setEnabled(canUndoTemplateUpdate());
            }
        });
        _imp->templateUpdateReportDialog = dialog;
    } else {
        text = dialog->findChild<QPlainTextEdit*>(QString::fromUtf8("templateUpdateReportText"));
        undo = dialog->findChild<QPushButton*>(QString::fromUtf8("templateUpdateReportUndo"));
    }
    dialog->setWindowTitle(tr("Template Update Report"));
    if (text) {
        text->setPlainText(_imp->templateUpdateReport);
    }
    if (undo) {
        undo->setEnabled(canUndoTemplateUpdate());
    }
    dialog->show();
    dialog->raise();

    return true;
}

bool
Gui::canUndoTemplateUpdate() const
{
    return _imp->templateUpdateCommand && (getUndoHistory()->getLastCommand() == _imp->templateUpdateCommand);
}

bool
Gui::undoTemplateUpdate()
{
    if (!canUndoTemplateUpdate()) {
        return false;
    }
    getUndoHistory()->undo();
    _imp->templateUpdateCommand = nullptr;
    QString message = tr("Template update undone");
    if (std::optional<GuiPrivate::TemplateReportAppend> append = _imp->templateUpdateReportAppend) {
        _imp->templateUpdateReportAppend.reset();
        QFile file(append->path);
        bool removed = false;
        // Only the update's own entry comes out: not when the file was edited or appended to since.
        if (file.open(QIODevice::ReadWrite) && (file.size() == append->offset + append->text.size()) && file.seek(append->offset)
            && (file.read(append->text.size()) == append->text)) {
            if (append->offset == 0) {
                file.close();
                removed = file.remove();
            } else {
                removed = file.resize(append->offset);
            }
        }
        if (!removed) {
            message = tr("Template update undone, but its entry stays in %1, which changed since").arg(QDir::toNativeSeparators(append->path));
        }
    }
    if (QDialog* dialog = _imp->templateUpdateReportDialog.data()) {
        dialog->close();
    }
    getApp()->showStatusMessage(message);

    return true;
}

QString
Gui::getTemplateUpdateReport() const
{
    return _imp->templateUpdateReport;
}

QString
Gui::getTemplateUpdateReportPath() const
{
    return _imp->templateUpdateReportPath;
}

void
Gui::addToTemplate(const std::string& templateKey,
                   const NodesList& nodes)
{
    QString error;
    MergeConflictResolve::runTemplateEdit(this, 0, tr("Add to Template"), [&](TemplateEdit* edit) {
        bool ok = true;
        for (const NodePtr& node : nodes) {
            if (!getApp()->getProject()->addToTemplate(templateKey, node, edit) && ok) {
                ok = false;
                error = edit->error;
            }
        }

        return ok;
    });
    if (!error.isEmpty()) {
        getApp()->showStatusMessage(tr("Add to Template: %1").arg(error));
    }
}

void
Gui::removeFromTemplate(const std::string& templateKey,
                        const NodesList& nodes)
{
    QString error;
    MergeConflictResolve::runTemplateEdit(this, 0, tr("Remove from Template"), [&](TemplateEdit* edit) {
        bool ok = true;
        for (const NodePtr& node : nodes) {
            if (!getApp()->getProject()->removeFromTemplate(templateKey, node, edit) && ok) {
                ok = false;
                error = edit->error;
            }
        }

        return ok;
    });
    if (!error.isEmpty()) {
        getApp()->showStatusMessage(tr("Remove from Template: %1").arg(error));
    }
}

void
Gui::removeFromTemplates(const std::map<std::string, NodesList>& nodesByTemplate)
{
    QString error;
    MergeConflictResolve::runTemplateEdit(this, 0, tr("Remove from Template"), [&](TemplateEdit* edit) {
        bool ok = true;
        for (const std::pair<const std::string, NodesList>& entry : nodesByTemplate) {
            for (const NodePtr& node : entry.second) {
                if (!getApp()->getProject()->removeFromTemplate(entry.first, node, edit) && ok) {
                    ok = false;
                    error = edit->error;
                }
            }
        }

        return ok;
    });
    if (!error.isEmpty()) {
        getApp()->showStatusMessage(tr("Remove from Template: %1").arg(error));
    }
}

void
Gui::addSelectionToTemplate(const std::string& templateKey)
{
    NodeGraph* graph = getLastSelectedGraph();
    if (!graph) {
        graph = getNodeGraph();
    }
    const ProjectPtr project = getApp()->getProject();
    NodesList graphNodes;
    for (const NodeGuiPtr& gui : graph ? graph->getAllActiveNodes() : NodesGuiList()) {
        if (NodePtr node = gui->getNode()) {
            graphNodes.push_back(node);
        }
    }
    const LoopBlockOverlay::TemplateHulls hulls = LoopBlockOverlay::templateHulls(graphNodes, project);
    NodesList nodes;
    for (const NodePtr& node : selectionOf(graph)) {
        if (!dynamic_cast<TemplateNode*>(node->getEffectInstance().get()) && !LoopBlockOverlay::templatesOf(node, hulls).count(templateKey)) {
            nodes.push_back(node);
        }
    }
    if (nodes.empty()) {
        getApp()->showStatusMessage(tr("Add Selected: select the nodes to add in the node graph"));

        return;
    }
    addToTemplate(templateKey, nodes);
}

void
Gui::removeSelectionFromTemplate(const std::string& templateKey)
{
    NodeGraph* graph = getLastSelectedGraph();
    if (!graph) {
        graph = getNodeGraph();
    }
    const ProjectPtr project = getApp()->getProject();
    NodesList graphNodes;
    for (const NodeGuiPtr& gui : graph ? graph->getAllActiveNodes() : NodesGuiList()) {
        if (NodePtr node = gui->getNode()) {
            graphNodes.push_back(node);
        }
    }
    const LoopBlockOverlay::TemplateHulls hulls = LoopBlockOverlay::templateHulls(graphNodes, project);
    NodesList nodes;
    for (const NodePtr& node : selectionOf(graph)) {
        if (!dynamic_cast<TemplateNode*>(node->getEffectInstance().get()) && LoopBlockOverlay::templatesOf(node, hulls).count(templateKey)) {
            nodes.push_back(node);
        }
    }
    if (nodes.empty()) {
        getApp()->showStatusMessage(tr("Remove Selected: select members of the template in the node graph"));

        return;
    }
    removeFromTemplate(templateKey, nodes);
}

void
Gui::detachTemplate(const std::string& templateKey)
{
    QString error;
    const bool ok = MergeConflictResolve::runTemplateEdit(this, 0, tr("Detach Template"), [&](TemplateEdit* edit) {
        const bool detached = getApp()->getProject()->detachTemplate(templateKey, edit);
        error = edit->error;

        return detached;
    });
    if (!ok) {
        getApp()->showStatusMessage(tr("Detach Template: %1").arg(error));
    }
}

void
Gui::compareWithFile()
{
    const std::string path = popOpenFileDialog(false, projectFileFilters(), _imp->_lastLoadProjectOpenedDir.toStdString(), false);
    if (path.empty()) {
        return;
    }
    ProjectMerge::ChangeSummary summary;
    QString error;
    if (!ProjectMerge::compareWithFile(getApp()->getProject(), QString::fromStdString(path), &summary, &error)) {
        Notifications::error(tr("Compare with File").toStdString(), error.toStdString());

        return;
    }
    setGraphComparison(summary, QFileInfo(QString::fromStdString(path)).fileName());
}

void
Gui::compareWithTemplateBase(const std::string& templateKey)
{
    ProjectMerge::ChangeSummary summary;
    QString error;
    if (!ProjectMerge::compareWithTemplateBase(getApp()->getProject(), templateKey, &summary, &error)) {
        getApp()->showStatusMessage(tr("Compare with Template Base: %1").arg(error));

        return;
    }
    setGraphComparison(summary, templateBaseDescription(getApp()->getProject(), templateKey));
}

const ProjectMerge::ChangeSummary*
Gui::getGraphComparison() const
{
    return _imp->graphComparison.get();
}

void
Gui::setGraphComparison(const ProjectMerge::ChangeSummary& summary,
                        const QString& description,
                        const ComparisonTakeAll& takeAll)
{
    if (_imp->pendingTemplateUpdate && (_imp->pendingTemplateUpdate->source != summary.source)) {
        _imp->pendingTemplateUpdate.reset();
    }
    _imp->graphComparison = std::make_shared<ProjectMerge::ChangeSummary>(summary);
    _imp->graphComparisonDescription = description;
    _imp->graphComparisonTakeAll = takeAll;
    Q_EMIT graphComparisonChanged();
}

void
Gui::clearGraphComparison()
{
    _imp->pendingTemplateUpdate.reset();
    _imp->graphComparisonTakeAll = ComparisonTakeAll();
    if (!_imp->graphComparison) {
        return;
    }
    _imp->graphComparison.reset();
    _imp->graphComparisonDescription.clear();
    Q_EMIT graphComparisonChanged();
}

bool
Gui::canTakeAllFromGraphComparison() const
{
    return _imp->graphComparison && static_cast<bool>(_imp->graphComparisonTakeAll);
}

bool
Gui::takeAllFromGraphComparison(QString* error)
{
    // A copy runs: the pick makes the comparison again, which replaces the stored one mid-call.
    const ComparisonTakeAll takeAll = _imp->graphComparison ? _imp->graphComparisonTakeAll : ComparisonTakeAll();
    if (!takeAll) {
        if (error) {
            *error = tr("There is no comparison to take everything from.");
        }

        return false;
    }

    return takeAll(error);
}

QString
Gui::getGraphComparisonDescription() const
{
    return _imp->graphComparisonDescription;
}

void
Gui::refreshMergeConflictBadges()
{
    const ProjectPtr project = getApp() ? getApp()->getProject() : ProjectPtr();
    if (!project) {
        return;
    }
    std::map<std::string, std::size_t> counts;
    for (const Serialization::MergeConflict& conflict : project->getMergeConflicts()) {
        if (!conflict.nodeId.empty()) {
            ++counts[conflict.nodeId];
        }
    }
    const auto nodeGuiOf = [&project](const std::string& id) {
        const NodePtr node = project->findNodeById(id);

        return node ? std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()) : NodeGuiPtr();
    };
    for (const std::string& id : _imp->mergeConflictBadged) {
        if (counts.find(id) == counts.end()) {
            if (const NodeGuiPtr nodeGui = nodeGuiOf(id)) {
                nodeGui->setMergeConflictCount(0);
            }
        }
    }
    // A node whose NodeGui does not exist yet badges itself when it is made, so it is tracked
    // all the same, for its badge to clear once its conflicts are gone.
    _imp->mergeConflictBadged.clear();
    for (const auto& entry : counts) {
        if (const NodeGuiPtr nodeGui = nodeGuiOf(entry.first)) {
            nodeGui->setMergeConflictCount(entry.second);
        }
        _imp->mergeConflictBadged.insert(entry.first);
    }
}

void
Gui::onProjectLoadedForMerge()
{
    clearGraphComparison();
    // The conflict list is set before the nodes are made.
    refreshMergeConflictBadges();
}

void
Gui::recompareGraphComparison(const std::shared_ptr<const Serialization::ProjectSerialization>& source)
{
    if (!_imp->graphComparison || !source || (_imp->graphComparison->source != source)) {
        return;
    }
    const ComparisonTakeAll takeAll = _imp->graphComparisonTakeAll;
    setGraphComparison(ProjectMerge::recompare(getApp()->getProject(), *_imp->graphComparison), _imp->graphComparisonDescription, takeAll);
}

void
Gui::onUpdateFromTemplateMenuAboutToShow()
{
    Menu* menu = _imp->menuUpdateFromTemplate;
    if (!menu) {
        return;
    }
    menu->clear();
    const GuiAppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (project) {
        for (const Serialization::TemplateImportSerialization& entry : project->getTemplateImports()) {
            const QString key = QString::fromStdString(entry.key);
            const QString path = QString::fromStdString(entry.path);
            QAction* action = menu->addAction(tr("%1 (v%2)").arg(key).arg(entry.version, 3, 10, QLatin1Char('0')));
            action->setData(key);
            action->setToolTip(path);
            QObject::connect(action, SIGNAL(triggered()), this, SLOT(onUpdateFromTemplateActionTriggered()));
        }
    }
    if (menu->isEmpty()) {
        QAction* none = menu->addAction(tr("No templates imported"));
        none->setEnabled(false);
    }
}

void
Gui::onUpdateFromTemplateActionTriggered()
{
    QAction* action = qobject_cast<QAction*>(sender());
    if (action) {
        updateTemplateToLatest(action->data().toString().toStdString());
    }
}

NATRON_NAMESPACE_EXIT
