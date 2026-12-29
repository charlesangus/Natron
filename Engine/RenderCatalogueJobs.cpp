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

#include "RenderCatalogueJobs.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <vector>

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QThread>
#include <QtCore/QThreadPool>
#include <QtCore/QUuid>

#include "Serialization/Bundle/ProjectBundle.h"
#include "Serialization/Bundle/ZipStore.h"

#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepWrite.h"
#include "Engine/Nodes/IO/NativeRead.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/ProcessHandler.h"
#include "Engine/Project.h"
#include "Engine/RenderCatalogueCapture.h"
#include "Engine/RenderCatalogueState.h"
#include "Engine/TimeLine.h"

#include <ofxImageEffect.h>

NATRON_NAMESPACE_ENTER

struct RenderCatalogueJobs::Job {
    std::string entryId;
    std::shared_ptr<RenderCatalogue> catalogue;
    std::string defaultName;
    QString sourceLabel;
    QElapsedTimer timer;

    // A writer render's.
    std::weak_ptr<RenderEngine> engine;
    std::weak_ptr<ProcessHandler> process;
    KnobOutputFilePtr fileKnob;
    int followedFrame = 0;
    ViewIdx view;
    ProjectColorManagement::DisplayProcessorPtr display;
    std::vector<QMetaObject::Connection> connections;

    // A node render's.
    RenderCatalogueCapture::SnapJobPtr snap;

    std::mutex mutex;
    bool captured = false;
    bool written = false;
    int lastWritten = 0;
    bool ended = false;
    bool stopRequested = false;
    std::string captureError;
    std::deque<std::function<void()>> work;
    bool draining = false;
};

namespace {

std::mutex registryMutex;

// Work folders left by a crash are found again through the auto-saves naming them; past this age
// nothing is expected to.
const qint64 kStaleWorkFolderSeconds = 14 * 24 * 3600;

QString
workFoldersRoot()
{
    return QDir(Project::autoSavesDir()).filePath(QString::fromUtf8("Catalogues"));
}

void
sweepStaleWorkFolders()
{
    static std::once_flag swept;
    std::call_once(swept, []() {
        QThreadPool::globalInstance()->start([]() {
            const QDateTime limit = QDateTime::currentDateTime().addSecs(-kStaleWorkFolderSeconds);
            const QFileInfoList folders = QDir(workFoldersRoot()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
            for (const QFileInfo& folder : folders) {
                if ((folder.lastModified() < limit) && !ProjectCatalogueStorage::isWorkFolderInUse(folder.absoluteFilePath())) {
                    std::error_code ec;
                    std::filesystem::remove_all(std::filesystem::path(folder.absoluteFilePath().toStdString()), ec);
                }
            }
        });
    });
}

// The project file, or the folder a project opened from a folder keeps its catalogue in, that the
// project was last opened from or saved to.
void
catalogueSources(const ProjectPtr& project,
                 QString* bundlePath,
                 QString* baseFolder)
{
    if (!project || !project->hasProjectBeenSavedByUser()) {
        return;
    }
    const QString path = project->getProjectPath();
    const QString name = project->getProjectFilename();
    if (project->isLoadedFromFolder()) {
        const QString folder = QDir(path).filePath(QFileInfo(name).completeBaseName());
        *baseFolder = QDir(folder).filePath(QString::fromUtf8(Serialization::kBundleCatalogueFolder.data(), (int)Serialization::kBundleCatalogueFolder.size()));
    } else {
        *bundlePath = QDir(path).filePath(name);
    }
}

bool
sourcesHoldCatalogue(const QString& bundlePath,
                     const QString& baseFolder)
{
    if (!baseFolder.isEmpty()) {
        return QFileInfo::exists(QDir(baseFolder).filePath(QString::fromUtf8("index.yaml")));
    }
    if (bundlePath.isEmpty() || !QFileInfo::exists(bundlePath)) {
        return false;
    }
    try {
        const Serialization::ZipReader archive(bundlePath.toStdString());
        const std::optional<std::string> root = Serialization::findBundleRoot(archive);

        return root && archive.contains(*root + std::string(Serialization::kBundleCatalogueFolder) + "index.yaml");
    } catch (const std::exception&) {
        return false;
    }
}

std::map<AppInstance*, std::shared_ptr<RenderCatalogueJobs>>&
registry()
{
    static std::map<AppInstance*, std::shared_ptr<RenderCatalogueJobs>> jobs;

    return jobs;
}

KnobOutputFilePtr
imageFileKnob(OutputEffectInstance* writer)
{
    KnobOutputFilePtr named = std::dynamic_pointer_cast<KnobOutputFile>(writer->getKnobByName(kOfxImageEffectFileParamName));
    if (named) {
        return named->isOutputImageFile() ? named : KnobOutputFilePtr();
    }
    for (const KnobIPtr& knob : writer->getKnobs()) {
        KnobOutputFilePtr file = std::dynamic_pointer_cast<KnobOutputFile>(knob);
        if (file && file->isOutputImageFile()) {
            return file;
        }
    }

    return KnobOutputFilePtr();
}

// The frame of the range nearest the timeline's, the first when the timeline is outside it.
int
followedFrame(int first,
              int last,
              int step,
              int timelineFrame)
{
    step = std::max(1, std::abs(step));
    if ((timelineFrame < std::min(first, last)) || (timelineFrame > std::max(first, last))) {
        return first;
    }
    const int offset = std::abs(timelineFrame - first);
    const int down = (offset / step) * step;
    const int up = down + step;
    const int sign = (last >= first) ? 1 : -1;
    int nearest = ((offset - down) <= (up - offset)) ? down : up;
    if (nearest > std::abs(last - first)) {
        nearest = down;
    }

    return first + sign * nearest;
}

std::string
defaultEntryName(const QString& label,
                 double frame)
{
    return (label + QString::fromUtf8(" f") + QString::number(frame)).toStdString();
}

} // anon namespace

RenderCatalogueJobs::RenderCatalogueJobs(AppInstance* app)
    : QObject()
    , _app(app)
    , _enabled(!appPTR->isBackground())
{
    // Made on whichever thread first asks for it, but its queued handlers touch nodes.
    if (QCoreApplication::instance()) {
        moveToThread(QCoreApplication::instance()->thread());
    }
    const ProjectPtr project = _app ? _app->getProject() : ProjectPtr();
    if (project) {
        // Direct, so that the next project's first catalogue() call cannot get the closed one.
        QObject::connect(project.get(), &Project::projectClosed, this, &RenderCatalogueJobs::onProjectClosed, Qt::DirectConnection);
    }
}

RenderCatalogueJobs::~RenderCatalogueJobs()
{
}

std::shared_ptr<RenderCatalogueJobs>
RenderCatalogueJobs::forApp(AppInstance* app)
{
    if (!app) {
        return std::shared_ptr<RenderCatalogueJobs>();
    }
    std::lock_guard<std::mutex> locker(registryMutex);
    std::shared_ptr<RenderCatalogueJobs>& jobs = registry()[app];
    if (!jobs) {
        jobs = std::make_shared<RenderCatalogueJobs>(app);
        QObject::connect(app, &QObject::destroyed, [app]() {
            std::shared_ptr<RenderCatalogueJobs> dropped;
            {
                std::lock_guard<std::mutex> locker(registryMutex);
                std::map<AppInstance*, std::shared_ptr<RenderCatalogueJobs>>::iterator found = registry().find(app);
                if (found != registry().end()) {
                    dropped = found->second;
                    registry().erase(found);
                }
            }
        });
    }

    return jobs;
}

void
RenderCatalogueJobs::notifyRenderStarted(AppInstance* app,
                                         const AppInstance::RenderWork& work,
                                         const ProcessHandlerPtr& process,
                                         const QString& savePath)
{
    std::shared_ptr<RenderCatalogueJobs> jobs = forApp(app);
    if (jobs && jobs->isEnabled()) {
        jobs->watchRender(work, process, savePath);
    }
}

std::shared_ptr<RenderCatalogue>
RenderCatalogueJobs::catalogue()
{
    std::shared_ptr<RenderCatalogue> made;
    {
        std::lock_guard<std::mutex> locker(_mutex);
        if (_catalogue) {
            return _catalogue;
        }
        const ProjectPtr project = _app ? _app->getProject() : ProjectPtr();
        QString bundlePath;
        QString baseFolder;
        catalogueSources(project, &bundlePath, &baseFolder);
        // The catalogue of a project closed just before may still be going into this file: the
        // index is read once it is in, on the writer thread.
        const bool loadLater = !bundlePath.isEmpty() && RenderCatalogue::bundleCopiesRunning(bundlePath);
        sweepStaleWorkFolders();
        const QDir workRoot(workFoldersRoot());
        std::shared_ptr<ProjectCatalogueStorage> storage;
        // Only a folder of the catalogue's own is taken from an auto-save, since the store
        // deletes its folder when the project closes.
        const QString recovered = project ? project->getRecoveredCatalogueFolder() : QString();
        if (!recovered.isEmpty() && QFileInfo(recovered).isDir() && (QFileInfo(recovered).absoluteDir() == QDir(workRoot.absolutePath()))) {
            storage = std::make_shared<ProjectCatalogueStorage>(recovered, bundlePath, baseFolder);
            if (!storage->isLocked()) {
                storage.reset();
            }
        }
        while (!storage) {
            storage = std::make_shared<ProjectCatalogueStorage>(workRoot.filePath(QUuid::createUuid().toString(QUuid::Id128)), bundlePath, baseFolder);
            if (!storage->isLocked()) {
                storage.reset();
            }
        }
        if (project) {
            project->setCatalogueWorkFolder(storage->root());
        }
        made = std::make_shared<RenderCatalogue>(storage);
        if (loadLater) {
            made->loadAfterBundleCopies(bundlePath);
        } else {
            std::vector<std::string> warnings;
            std::string error;
            if (!made->load(&warnings, &error) && _app) {
                _app->appendToScriptEditor(error);
            }
        }
        _catalogue = made;
        watchCatalogue(made);
    }
    Q_EMIT catalogueChanged();

    return made;
}

void
RenderCatalogueJobs::setCatalogue(const std::shared_ptr<RenderCatalogue>& catalogue)
{
    std::shared_ptr<RenderCatalogue> previous;
    {
        std::lock_guard<std::mutex> locker(_mutex);
        if (_catalogue == catalogue) {
            return;
        }
        previous = _catalogue;
        _catalogue = catalogue;
        if (catalogue) {
            watchCatalogue(catalogue);
        }
    }
    if (previous) {
        QObject::disconnect(previous.get(), nullptr, this, nullptr);
    }
    Q_EMIT catalogueChanged();
}

std::shared_ptr<RenderCatalogue>
RenderCatalogueJobs::catalogueToSave()
{
    if (const std::shared_ptr<RenderCatalogue> current = currentCatalogue()) {
        return current;
    }
    const ProjectPtr project = _app ? _app->getProject() : ProjectPtr();
    QString bundlePath;
    QString baseFolder;
    catalogueSources(project, &bundlePath, &baseFolder);
    // A catalogue still going into the file is in it before this save replaces it, as the save is
    // queued behind the load of the catalogue it carries.
    if (!bundlePath.isEmpty() && RenderCatalogue::bundleCopiesRunning(bundlePath)) {
        return catalogue();
    }
    const bool recovered = project && !project->getRecoveredCatalogueFolder().isEmpty();

    return (recovered || sourcesHoldCatalogue(bundlePath, baseFolder)) ? catalogue() : std::shared_ptr<RenderCatalogue>();
}

std::shared_ptr<RenderCatalogue>
RenderCatalogueJobs::currentCatalogue() const
{
    std::lock_guard<std::mutex> locker(_mutex);

    return _catalogue;
}

void
RenderCatalogueJobs::watchCatalogue(const std::shared_ptr<RenderCatalogue>& catalogue)
{
    QObject::connect(catalogue.get(), &RenderCatalogue::entryRemoved, this, &RenderCatalogueJobs::onEntryRemoved, Qt::QueuedConnection);
    QObject::connect(catalogue.get(), &RenderCatalogue::storageMoved, this, &RenderCatalogueJobs::retargetSnapshotReaders, Qt::QueuedConnection);
    QObject::connect(catalogue.get(), &RenderCatalogue::entryAdded, this, &RenderCatalogueJobs::onEntryEdited, Qt::QueuedConnection);
    QObject::connect(catalogue.get(), &RenderCatalogue::entryRemoved, this, &RenderCatalogueJobs::onEntryEdited, Qt::QueuedConnection);
    QObject::connect(catalogue.get(), &RenderCatalogue::entryChanged, this, &RenderCatalogueJobs::onEntryEdited, Qt::QueuedConnection);
}

void
RenderCatalogueJobs::onEntryEdited(const QString& entryId)
{
    std::shared_ptr<RenderCatalogue> current;
    {
        std::lock_guard<std::mutex> locker(_mutex);
        current = _catalogue;
    }
    CatalogueEntry entry;
    if (!current || (current->find(entryId.toStdString(), &entry) && entry.live)) {
        return;
    }
    // The catalogue is part of the project, so closing without saving must ask first.
    if (const ProjectPtr project = _app ? _app->getProject() : ProjectPtr()) {
        project->markUnsavedChanges();
    }
}

void
RenderCatalogueJobs::onProjectClosed()
{
    std::shared_ptr<RenderCatalogue> dropped;
    {
        std::lock_guard<std::mutex> locker(_mutex);
        dropped.swap(_catalogue);
    }
    if (dropped) {
        QObject::disconnect(dropped.get(), nullptr, this, nullptr);
    }
    if (const ProjectPtr project = _app ? _app->getProject() : ProjectPtr()) {
        project->setCatalogueWorkFolder(QString());
    }
    const auto dropReaders = [this]() {
        std::map<std::string, NodePtr> readers;
        readers.swap(_snapshotReaders);
        for (const std::pair<const std::string, NodePtr>& reader : readers) {
            if (reader.second->isActivated()) {
                reader.second->destroyNode(false, false);
            }
        }
    };
    if (QThread::currentThread() == thread()) {
        dropReaders();
    } else {
        QMetaObject::invokeMethod(this, dropReaders, Qt::QueuedConnection);
    }
    Q_EMIT catalogueChanged();
}

void
RenderCatalogueJobs::onEntryRemoved(const QString& entryId)
{
    std::map<std::string, NodePtr>::iterator found = _snapshotReaders.find(entryId.toStdString());
    if (found != _snapshotReaders.end()) {
        const NodePtr reader = found->second;
        _snapshotReaders.erase(found);
        if (reader->isActivated()) {
            reader->destroyNode(false, false);
        }
    }
    Q_EMIT snapshotRemoved(entryId);
}

void
RenderCatalogueJobs::retargetSnapshotReaders()
{
    std::shared_ptr<RenderCatalogue> current;
    {
        std::lock_guard<std::mutex> locker(_mutex);
        current = _catalogue;
    }
    if (!current) {
        return;
    }
    for (const std::pair<const std::string, NodePtr>& reader : _snapshotReaders) {
        CatalogueEntry entry;
        KnobFile* file = dynamic_cast<KnobFile*>(reader.second->getKnobByName(kOfxImageEffectFileParamName).get());
        if (!file || !current->find(reader.first, &entry)) {
            continue;
        }
        if (!current->storage()->isMaterialized(entry.imagePath)) {
            // The reader keeps its file until the copy lands and onImageMaterialized() retargets it.
            materializeImage(current, reader.first, entry.imagePath);
            continue;
        }
        file->setValue(current->absolutePath(entry.imagePath).toStdString());
        if (const EffectInstancePtr effect = reader.second->getEffectInstance()) {
            effect->dropCachedMetadata();
        }
    }
}

void
RenderCatalogueJobs::materializeImage(const std::shared_ptr<RenderCatalogue>& catalogue,
                                      const std::string& entryId,
                                      const std::string& member)
{
    assert(QThread::currentThread() == thread());
    if (!_materializing.insert(entryId).second) {
        return;
    }
    const CatalogueStoragePtr storage = catalogue->storage();
    const QPointer<RenderCatalogueJobs> self(this);
    const std::weak_ptr<RenderCatalogue> weakCatalogue = catalogue;
    QThreadPool::globalInstance()->start([self, weakCatalogue, storage, entryId, member]() {
        const bool ok = storage && storage->materialize(member, nullptr);
        const auto deliver = [self, weakCatalogue, entryId, ok]() {
            if (self) {
                self->onImageMaterialized(weakCatalogue.lock(), entryId, ok);
            }
        };
        QMetaObject::invokeMethod(QCoreApplication::instance(), deliver, Qt::QueuedConnection);
    });
}

void
RenderCatalogueJobs::onImageMaterialized(const std::shared_ptr<RenderCatalogue>& done,
                                         const std::string& entryId,
                                         bool ok)
{
    _materializing.erase(entryId);
    const std::shared_ptr<RenderCatalogue> current = currentCatalogue();
    if (!ok || !done || (done != current)) {
        return;
    }
    CatalogueEntry entry;
    if (!current->find(entryId, &entry)) {
        return;
    }
    std::map<std::string, NodePtr>::iterator found = _snapshotReaders.find(entryId);
    if (found != _snapshotReaders.end()) {
        if (KnobFile* file = dynamic_cast<KnobFile*>(found->second->getKnobByName(kOfxImageEffectFileParamName).get())) {
            file->setValue(current->absolutePath(entry.imagePath).toStdString());
            if (const EffectInstancePtr effect = found->second->getEffectInstance()) {
                effect->dropCachedMetadata();
            }
        }
    }
    Q_EMIT snapshotImageReady(QString::fromStdString(entryId));
}

NodePtr
RenderCatalogueJobs::snapshotReader(const std::string& entryId)
{
    assert(QThread::currentThread() == thread());
    std::map<std::string, NodePtr>::iterator found = _snapshotReaders.find(entryId);
    if (found != _snapshotReaders.end()) {
        if (found->second->isActivated() && found->second->getEffectInstance()) {
            return found->second;
        }
        _snapshotReaders.erase(found);
    }
    const std::shared_ptr<RenderCatalogue> current = catalogue();
    const ProjectPtr project = _app ? _app->getProject() : ProjectPtr();
    CatalogueEntry entry;
    if (!current || !project || !current->find(entryId, &entry) || entry.live || entry.imagePath.empty()) {
        return NodePtr();
    }
    const CatalogueStoragePtr storage = current->storage();
    if (!storage->isMaterialized(entry.imagePath)) {
        // Copying an image out of the project file can take seconds, so the side stays empty
        // until it is done.
        materializeImage(current, entryId, entry.imagePath);

        return NodePtr();
    }
    const QString path = current->absolutePath(entry.imagePath);
    CreateNodeArgs args(PLUGINID_NATRON_READ, project);
    args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
    args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, "Natron_Catalogue_Snapshot");
    const NodePtr reader = _app->createNode(args);
    KnobFile* file = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kOfxImageEffectFileParamName).get()) : nullptr;
    if (!file) {
        if (reader) {
            reader->destroyNode(false, false);
        }

        return NodePtr();
    }
    file->setValue(path.toStdString());
    // The image holds working-space pixels and no colorspace tag.
    KnobChoice* space = dynamic_cast<KnobChoice*>(reader->getKnobByName(kNatronReadParamColorspace).get());
    const std::string working = project->getWorkingColorSpace();
    if (space && !working.empty()) {
        space->setValueFromID(working, 0);
    }
    if (const EffectInstancePtr effect = reader->getEffectInstance()) {
        effect->dropCachedMetadata();
    }
    _snapshotReaders[entryId] = reader;

    return reader;
}

void
RenderCatalogueJobs::setEnabled(bool enabled)
{
    std::lock_guard<std::mutex> locker(_mutex);
    _enabled = enabled;
}

bool
RenderCatalogueJobs::isEnabled() const
{
    std::lock_guard<std::mutex> locker(_mutex);

    return _enabled;
}

std::string
RenderCatalogueJobs::watchRender(const AppInstance::RenderWork& work,
                                 const ProcessHandlerPtr& process,
                                 const QString& savePath)
{
    OutputEffectInstance* writer = work.writer;
    const NodePtr node = writer ? writer->getNode() : NodePtr();
    if (!node || !_app) {
        return std::string();
    }
    const std::string pluginId = node->getPluginID();
    if ((pluginId == PLUGINID_NATRON_DEEPWRITE) || (pluginId == PLUGINID_NATRON_USDWRITE)) {
        return std::string();
    }
    const KnobOutputFilePtr fileKnob = imageFileKnob(writer);
    if (!fileKnob) {
        return std::string();
    }
    const RenderEnginePtr engine = writer->getRenderEngine();
    if (!process && !engine) {
        return std::string();
    }

    std::shared_ptr<Job> job = std::make_shared<Job>();
    job->catalogue = catalogue();
    job->entryId = RenderCatalogue::newEntryId();
    job->sourceLabel = QString::fromStdString(node->getLabel());
    job->fileKnob = fileKnob;
    job->engine = engine;
    job->process = process;
    const TimeLinePtr timeline = _app->getTimeLine();
    job->followedFrame = followedFrame(work.firstFrame, work.lastFrame, work.frameStep, timeline ? (int)timeline->currentFrame() : work.firstFrame);
    job->display = RenderCatalogueCapture::defaultDisplayProcessor(_app->getProject());
    job->defaultName = defaultEntryName(job->sourceLabel, job->followedFrame);
    job->timer.start();

    CatalogueEntry entry;
    entry.id = job->entryId;
    entry.name = job->defaultName;
    entry.createdAt = QDateTime::currentMSecsSinceEpoch();
    entry.sourceNodeId = node->getNodeId();
    entry.sourceNodeName = node->getLabel();
    entry.frame = job->followedFrame;
    entry.view = job->view;
    entry.live = true;

    const CatalogueStoragePtr storage = job->catalogue->storage();
    std::vector<std::byte> graph;
    std::string error;
    if (process) {
        if (!RenderCatalogueState::readProjectFileState(savePath.toStdString(), &graph, &error)) {
            graph.clear();
        }
    } else {
        graph = RenderCatalogueState::captureGraphState(_app->getProject());
    }
    if (!graph.empty() && RenderCatalogueState::storeGraphState(*storage, job->entryId, graph, &error)) {
        entry.graphPath = CatalogueEntry::graphMember(job->entryId);
    }

    {
        std::lock_guard<std::mutex> locker(_mutex);
        _jobs[job->entryId] = job;
    }
    job->catalogue->add(entry);

    std::weak_ptr<RenderCatalogueJobs> weakSelf = shared_from_this();
    std::weak_ptr<Job> weakJob = job;
    // Direct: a blocking render's scheduler thread emits these while the thread that would take
    // queued calls waits for it.
    if (process) {
        job->connections.push_back(QObject::connect(process.get(), &ProcessHandler::frameRendered, this, [weakSelf, weakJob](int frame, double progress) {
            std::shared_ptr<RenderCatalogueJobs> self = weakSelf.lock();
            std::shared_ptr<Job> locked = weakJob.lock();
            if (self && locked) {
                self->onFrameWritten(locked, frame, progress);
            } }, Qt::DirectConnection));
        job->connections.push_back(QObject::connect(process.get(), &ProcessHandler::processCanceled, this, [weakSelf, weakJob]() {
            std::shared_ptr<RenderCatalogueJobs> self = weakSelf.lock();
            std::shared_ptr<Job> locked = weakJob.lock();
            if (self && locked) {
                self->onRenderEnded(locked, true, false);
            } }, Qt::DirectConnection));
        job->connections.push_back(QObject::connect(process.get(), &ProcessHandler::processFinished, this, [weakSelf, weakJob](int retCode) {
            std::shared_ptr<RenderCatalogueJobs> self = weakSelf.lock();
            std::shared_ptr<Job> locked = weakJob.lock();
            if (self && locked) {
                self->onRenderEnded(locked, false, retCode != 0);
            } }, Qt::DirectConnection));
    } else {
        job->connections.push_back(QObject::connect(engine.get(), &RenderEngine::frameRendered, this, [weakSelf, weakJob](int frame, double progress) {
            std::shared_ptr<RenderCatalogueJobs> self = weakSelf.lock();
            std::shared_ptr<Job> locked = weakJob.lock();
            if (self && locked) {
                self->onFrameWritten(locked, frame, progress);
            } }, Qt::DirectConnection));
        job->connections.push_back(QObject::connect(engine.get(), &RenderEngine::renderFinished, this, [weakSelf, weakJob](int retCode) {
            std::shared_ptr<RenderCatalogueJobs> self = weakSelf.lock();
            std::shared_ptr<Job> locked = weakJob.lock();
            if (self && locked) {
                self->onRenderEnded(locked, retCode == 1, false);
            } }, Qt::DirectConnection));
    }

    return job->entryId;
}

void
RenderCatalogueJobs::onFrameWritten(const std::shared_ptr<Job>& job,
                                    int frame,
                                    double progress)
{
    bool capture = false;
    {
        std::lock_guard<std::mutex> locker(job->mutex);
        if (job->ended) {
            return;
        }
        job->written = true;
        job->lastWritten = frame;
        if (!job->captured && (frame == job->followedFrame)) {
            job->captured = true;
            capture = true;
        }
    }
    job->catalogue->updateEntry(job->entryId, [progress](CatalogueEntry& entry) {
        entry.progress = progress;
    });
    if (capture) {
        std::weak_ptr<RenderCatalogueJobs> weakSelf = shared_from_this();
        enqueue(job, [weakSelf, job, frame]() {
            std::shared_ptr<RenderCatalogueJobs> self = weakSelf.lock();
            if (self) {
                self->captureWrittenFrame(job, frame);
            }
        });
    }
}

void
RenderCatalogueJobs::onRenderEnded(const std::shared_ptr<Job>& job,
                                   bool stopped,
                                   bool failed)
{
    int captureFrame = 0;
    bool capture = false;
    {
        std::lock_guard<std::mutex> locker(job->mutex);
        if (job->ended) {
            return;
        }
        job->ended = true;
        stopped = stopped || job->stopRequested;
        if (!job->captured && job->written) {
            job->captured = true;
            capture = true;
            captureFrame = job->lastWritten;
        }
    }
    for (const QMetaObject::Connection& connection : job->connections) {
        QObject::disconnect(connection);
    }
    std::weak_ptr<RenderCatalogueJobs> weakSelf = shared_from_this();
    if (capture) {
        enqueue(job, [weakSelf, job, captureFrame]() {
            std::shared_ptr<RenderCatalogueJobs> self = weakSelf.lock();
            if (self) {
                self->captureWrittenFrame(job, captureFrame);
            }
        });
    }
    enqueue(job, [weakSelf, job, stopped, failed]() {
        std::shared_ptr<RenderCatalogueJobs> self = weakSelf.lock();
        if (self) {
            self->finishJob(job, stopped, failed);
        }
    });
}

void
RenderCatalogueJobs::captureWrittenFrame(const std::shared_ptr<Job>& job,
                                         int frame)
{
    const QString path = job->fileKnob->generateFileNameAtTime(frame, ViewSpec(job->view.value()));
    RenderCatalogueCapture::ImageData image;
    std::string error;
    const CatalogueStoragePtr storage = job->catalogue->storage();
    if (!RenderCatalogueCapture::readImageFile(path, &image, &error) || !RenderCatalogueCapture::storeImage(*storage, job->entryId, image, job->display, &error)) {
        std::lock_guard<std::mutex> locker(job->mutex);
        job->captureError = error;

        return;
    }
    const std::string defaultName = job->defaultName;
    const std::string frameName = defaultEntryName(job->sourceLabel, frame);
    const bool kept = job->catalogue->updateEntry(job->entryId, [&](CatalogueEntry& entry) {
        entry.frame = frame;
        if (entry.name == defaultName) {
            entry.name = frameName;
        }
        entry.width = image.window.width();
        entry.height = image.window.height();
        entry.pixelAspectRatio = image.pixelAspectRatio;
        entry.layers = image.layerIds();
        entry.imagePath = CatalogueEntry::imageMember(job->entryId);
        entry.thumbnailPath = CatalogueEntry::thumbnailMember(job->entryId);
        entry.imageMissing = false;
    });
    if (!kept) {
        storage->removeEntry(job->entryId);
    }
}

void
RenderCatalogueJobs::finishJob(const std::shared_ptr<Job>& job,
                               bool stopped,
                               bool failed)
{
    std::string captureError;
    {
        std::lock_guard<std::mutex> locker(job->mutex);
        captureError = job->captureError;
    }
    const double elapsedMs = (double)job->timer.elapsed();
    job->catalogue->updateEntry(job->entryId, [&](CatalogueEntry& entry) {
        entry.live = false;
        entry.renderMs = elapsedMs;
        if (stopped) {
            entry.status = eCatalogueEntryStatusStopped;
        } else if (failed || !captureError.empty() || entry.imagePath.empty()) {
            entry.status = eCatalogueEntryStatusFailed;
            entry.statusMessage = !captureError.empty() ? captureError : (failed ? "the render failed" : "no frame was written");
        } else {
            entry.status = eCatalogueEntryStatusComplete;
            entry.progress = 1.;
        }
    });
    retire(job->entryId);
}

void
RenderCatalogueJobs::enqueue(const std::shared_ptr<Job>& job,
                             const std::function<void()>& work)
{
    bool start = false;
    {
        std::lock_guard<std::mutex> locker(job->mutex);
        job->work.push_back(work);
        if (!job->draining) {
            job->draining = true;
            start = true;
        }
    }
    if (start) {
        std::shared_ptr<RenderCatalogueJobs> self = shared_from_this();
        RenderCatalogueCapture::runOnCapturePool([self, job]() {
            self->drain(job);
        });
    }
}

// One job's steps run in order, while the pool may run other jobs' steps beside them.
void
RenderCatalogueJobs::drain(const std::shared_ptr<Job>& job)
{
    for (;;) {
        std::function<void()> next;
        {
            std::lock_guard<std::mutex> locker(job->mutex);
            if (job->work.empty()) {
                job->draining = false;

                return;
            }
            next = job->work.front();
            job->work.pop_front();
        }
        next();
    }
}

void
RenderCatalogueJobs::retire(const std::string& entryId)
{
    {
        std::lock_guard<std::mutex> locker(_mutex);
        _jobs.erase(entryId);
    }
    _idle.notify_all();
}

std::string
RenderCatalogueJobs::startNodeRender(const NodePtr& node,
                                     double frame,
                                     ViewIdx view,
                                     std::string* error)
{
    return startNodeRender(node, frame, view, NodeRenderOptions(), error);
}

std::string
RenderCatalogueJobs::startNodeRender(const NodePtr& node,
                                     double frame,
                                     ViewIdx view,
                                     const NodeRenderOptions& options,
                                     std::string* error)
{
    if (!node || !_app) {
        if (error) {
            *error = "no node to render";
        }

        return std::string();
    }
    std::shared_ptr<Job> job = std::make_shared<Job>();
    job->catalogue = catalogue();
    job->entryId = RenderCatalogue::newEntryId();
    job->sourceLabel = QString::fromStdString(node->getLabel());
    job->view = view;
    job->timer.start();

    CatalogueEntry entry;
    entry.id = job->entryId;
    entry.name = defaultEntryName(job->sourceLabel, frame);
    entry.createdAt = QDateTime::currentMSecsSinceEpoch();
    entry.sourceNodeId = node->getNodeId();
    entry.sourceNodeName = node->getLabel();
    entry.frame = frame;
    entry.view = view;
    entry.live = true;
    entry.autoSnap = options.autoSnap;

    const CatalogueStoragePtr storage = job->catalogue->storage();
    std::vector<std::byte> graph = options.graph.empty() ? RenderCatalogueState::captureGraphState(_app->getProject()) : options.graph;

    {
        std::lock_guard<std::mutex> locker(_mutex);
        _jobs[job->entryId] = job;
    }
    job->catalogue->add(entry);

    RenderCatalogueCapture::SnapRequest request;
    request.node = node;
    request.frame = frame;
    request.view = view;
    request.display = options.display;
    request.shown = options.shown;
    request.shownFormat = options.shownFormat;
    request.shownPixelAspectRatio = options.shownPixelAspectRatio;
    request.shownIncomplete = options.shownIncomplete;
    request.shownRoD = options.shownRoD;
    request.shownMipmapLevel = options.shownMipmapLevel;
    std::weak_ptr<RenderCatalogueJobs> weakSelf = shared_from_this();
    const std::string entryId = job->entryId;
    const std::shared_ptr<RenderCatalogue> target = job->catalogue;
    const std::shared_ptr<const std::vector<std::byte>> graphBytes = std::make_shared<const std::vector<std::byte>>(std::move(graph));
    RenderCatalogueCapture::SnapJobPtr snap = RenderCatalogueCapture::startSnap(request, storage, entryId, [weakSelf, target, storage, entryId, graphBytes](const RenderCatalogueCapture::SnapResult& result) {
        std::string graphError;
        const bool graphStored = RenderCatalogueState::storeGraphState(*storage, entryId, *graphBytes, &graphError);
        const bool kept = target->updateEntry(entryId, [&result, &entryId, graphStored](CatalogueEntry& entry) {
            entry.live = false;
            entry.renderMs = result.renderMs;
            if (graphStored) {
                entry.graphPath = CatalogueEntry::graphMember(entryId);
            }
            if (result.ok) {
                entry.incomplete = result.incomplete;
                entry.status = eCatalogueEntryStatusComplete;
                entry.progress = 1.;
                entry.width = result.width;
                entry.height = result.height;
                entry.pixelAspectRatio = result.pixelAspectRatio;
                entry.layers = result.layers;
                entry.imagePath = CatalogueEntry::imageMember(entryId);
                entry.thumbnailPath = CatalogueEntry::thumbnailMember(entryId);
            } else if (result.aborted) {
                entry.status = eCatalogueEntryStatusStopped;
            } else {
                entry.status = eCatalogueEntryStatusFailed;
                entry.statusMessage = result.error;
            }
        });
        if (!kept) {
            storage->removeEntry(entryId);
        }
        std::shared_ptr<RenderCatalogueJobs> self = weakSelf.lock();
        if (self) {
            self->retire(entryId);
        }
    });
    {
        std::lock_guard<std::mutex> locker(job->mutex);
        job->snap = snap;
        if (job->stopRequested) {
            snap->abort();
        }
    }

    return entryId;
}

bool
RenderCatalogueJobs::stopJob(const std::string& entryId)
{
    std::shared_ptr<Job> job;
    {
        std::lock_guard<std::mutex> locker(_mutex);
        std::map<std::string, std::shared_ptr<Job>>::const_iterator found = _jobs.find(entryId);
        if (found == _jobs.end()) {
            return false;
        }
        job = found->second;
    }
    RenderCatalogueCapture::SnapJobPtr snap;
    {
        std::lock_guard<std::mutex> locker(job->mutex);
        job->stopRequested = true;
        snap = job->snap;
    }
    if (snap) {
        snap->abort();

        return true;
    }
    if (ProcessHandlerPtr process = job->process.lock()) {
        process->onProcessCanceled();

        return true;
    }
    if (RenderEnginePtr engine = job->engine.lock()) {
        engine->abortRenderingNoRestart();

        return true;
    }

    return false;
}

bool
RenderCatalogueJobs::isJobRunning(const std::string& entryId) const
{
    std::lock_guard<std::mutex> locker(_mutex);

    return _jobs.find(entryId) != _jobs.end();
}

bool
RenderCatalogueJobs::waitForIdle(int timeoutMs)
{
    std::unique_lock<std::mutex> locker(_mutex);
    if (timeoutMs < 0) {
        _idle.wait(locker, [this]() { return _jobs.empty(); });

        return true;
    }

    return _idle.wait_for(locker, std::chrono::milliseconds(timeoutMs), [this]() { return _jobs.empty(); });
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_RenderCatalogueJobs.cpp"
