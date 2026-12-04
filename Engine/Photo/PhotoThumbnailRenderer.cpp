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

#include "PhotoThumbnailRenderer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include <QtCore/QCryptographicHash>
#include <QtCore/QFile>
#include <QtCore/QMetaObject>
#include <QtCore/QTemporaryDir>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoScratchApp.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Photo/RenderOutputAttach.h"
#include "Engine/Project.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr int kTilePerPump = 16;
constexpr int kMaxQueued = 512;
constexpr int kBusyRetryMs = 1000;
constexpr int kViewerRetryMs = 250;
constexpr int kJpegQuality = 90;
const char kThumbnailPurpose[] = "thumbnail";
const char kPrivatePurpose[] = "photoThumbnailRender";

bool
anyViewerRendering()
{
    if (!appPTR) {
        return false;
    }
    const AppInstanceVec& apps = appPTR->getAppInstances();
    for (const AppInstancePtr& app : apps) {
        if (!app || !app->getProject()) {
            continue;
        }
        NodesList nodes;
        app->getProject()->getNodes_recursive(nodes, true);
        for (const NodePtr& node : nodes) {
            if (node && node->isEffectViewer() && node->isNodeRendering()) {
                return true;
            }
        }
    }

    return false;
}

std::string
purposeOf(const NodePtr& output)
{
    KnobString* knob = dynamic_cast<KnobString*>(output->getKnobByName(kRenderOutputParamPurpose).get());

    return knob ? knob->getValue() : std::string();
}

// The scratch project is ours to edit, so the chosen output is renamed to a purpose no other
// output has and attachOutputs sees exactly one candidate.
std::string
selectOutput(const AppInstancePtr& app, std::string* purpose)
{
    const ProjectPtr project = app->getProject();
    NodesList nodes;
    project->getNodes_recursive(nodes, true);

    std::vector<NodePtr> outputs;
    for (const NodePtr& node : nodes) {
        if (node && node->getPluginID() == PLUGINID_NATRON_RENDEROUTPUT) {
            outputs.push_back(node);
        }
    }
    std::sort(outputs.begin(), outputs.end(), [](const NodePtr& a, const NodePtr& b) {
        return a->getFullyQualifiedName() < b->getFullyQualifiedName();
    });

    NodePtr chosen;
    for (const NodePtr& node : outputs) {
        if (purposeOf(node) == kThumbnailPurpose) {
            chosen = node;
            break;
        }
    }
    if (!chosen && !outputs.empty()) {
        chosen = outputs.front();
    }
    if (!chosen) {
        NodePtr source;
        for (const NodePtr& node : nodes) {
            if (node && node->isEffectViewer() && node->getInput(0)) {
                source = node->getInput(0);
                break;
            }
        }
        if (!source) {
            return "The take has no RenderOutput and no connected Viewer";
        }
        CreateNodeArgs args(PLUGINID_NATRON_RENDEROUTPUT, project);
        chosen = app->createNode(args);
        if (!chosen || !NodeCollection::connectNodes(0, source, chosen)) {
            return "Cannot attach an output to the take's Viewer";
        }
    }

    KnobString* purposeKnob = dynamic_cast<KnobString*>(chosen->getKnobByName(kRenderOutputParamPurpose).get());
    KnobBool* useSettings = dynamic_cast<KnobBool*>(chosen->getKnobByName(kRenderOutputParamUseOutputSettings).get());
    if (!purposeKnob || !useSettings) {
        return "The take's output is not a RenderOutput";
    }
    useSettings->setValue(false);
    purposeKnob->setValue(kPrivatePurpose);
    *purpose = kPrivatePurpose;

    return std::string();
}
} // namespace

class PhotoThumbnailRenderer::Job {
public:
    Job() = default;

    ~Job() { abortAndWait(); }

    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;

    /// Main thread: loads the take into a scratch app and attaches the Write that renders the thumbnail.
    std::string prepare(const std::string& takeFile)
    {
        if (!_dir.isValid()) {
            return "Cannot create a folder for the thumbnail";
        }
        if (!_scratch.app()) {
            return "Cannot create a project for the thumbnail";
        }
        Project::OpenTarget target;
        QString refusal;
        if (!Project::classifyOpenTarget(QString::fromStdString(takeFile), &target, &refusal)) {
            return refusal.toStdString();
        }
        const ProjectPtr project = _scratch.app()->getProject();
        if (!project->loadProject(QString(), target.source)) {
            return "Cannot load " + takeFile;
        }
        std::string purpose;
        std::string error = selectOutput(_scratch.app(), &purpose);
        if (!error.empty()) {
            return error;
        }

        RenderOutputOverrides overrides;
        overrides.folder = _dir.path().toStdString();
        overrides.stem = "thumbnail";
        overrides.fileType = std::string("jpg");
        overrides.resize = std::string(kRenderOutputResizeLongEdge);
        overrides.resizeValue = kLongEdge;
        overrides.bitDepth = std::string("8i");
        overrides.quality = kJpegQuality;
        RenderOutputAttachResult attached = attachOutputs(project, std::vector<std::string>(1, purpose), overrides);
        if (!attached.ok()) {
            return attached.error.empty() ? std::string("The take has no output to render") : attached.error;
        }
        _writer = attached.writers.front();
        _file = attached.files.front();
        _frame = project->currentFrame();
        _scratch.restoreTopLevel();

        return std::string();
    }

    /// Starts the blocking render on a thread of its own; onDone runs on that thread when it ends.
    void start(std::function<void()> onDone)
    {
        _thread = std::thread([this, onDone]() {
            if (!_aborted) {
                OutputEffectInstance* effect = dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get());
                if (effect) {
                    std::list<AppInstance::RenderWork> works;
                    works.push_back(AppInstance::RenderWork(effect, _frame, _frame, 1, false));
                    _scratch.app()->startWritersRendering(eRenderModeBlocking, works);
                }
            }
            appPTR->getAppTLS()->cleanupTLSForThread();
            _done = true;
            onDone();
        });
    }

    /// Aborts the render and returns once its thread has ended. An abort that arrives before the
    /// render has started is lost, so it is repeated until the thread reports done.
    void abortAndWait()
    {
        _aborted = true;
        while (_thread.joinable() && !_done) {
            OutputEffectInstance* effect = _writer ? dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get()) : nullptr;
            RenderEnginePtr engine = effect ? effect->getRenderEngine() : RenderEnginePtr();
            if (engine) {
                engine->abortRenderingNoRestart();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (_thread.joinable()) {
            _thread.join();
        }
    }

    /// After the render thread ended: the JPEG, or the reason there is none.
    std::string result(std::string* jpeg)
    {
        if (_thread.joinable()) {
            _thread.join();
        }
        QFile file(QString::fromStdString(_file));
        if (_aborted || !file.open(QIODevice::ReadOnly)) {
            return "The take did not render an image";
        }
        const QByteArray bytes = file.readAll();
        if (bytes.isEmpty()) {
            return "The take rendered an empty image";
        }
        jpeg->assign(bytes.constData(), static_cast<std::size_t>(bytes.size()));

        return std::string();
    }

private:
    QTemporaryDir _dir;
    PhotoScratchApp _scratch;
    NodePtr _writer;
    std::string _file;
    int _frame = 0;
    std::thread _thread;
    std::atomic<bool> _done { false };
    std::atomic<bool> _aborted { false };
};

PhotoThumbnailRenderer::PhotoThumbnailRenderer(QObject* parent)
    : QObject(parent)
    , _busyCheck(anyViewerRendering)
{
    _timer.setSingleShot(true);
    connect(&_timer, &QTimer::timeout, this, [this]() { pump(); });
}

PhotoThumbnailRenderer::~PhotoThumbnailRenderer()
{
    abortActive();
}

void
PhotoThumbnailRenderer::setCatalog(PhotoCatalog* catalog)
{
    abortActive();
    ++_generation;
    _catalog = catalog;
    _queue.clear();
    _queued.clear();
    _errors.clear();
    _timer.stop();
}

void
PhotoThumbnailRenderer::setBusyCheck(std::function<bool()> check)
{
    _busyCheck = check ? std::move(check) : std::function<bool()>(anyViewerRendering);
}

void
PhotoThumbnailRenderer::request(std::int64_t imageId, std::int64_t takeId)
{
    if (!_catalog) {
        return;
    }
    const std::pair<std::int64_t, std::int64_t> key(imageId, takeId);
    if (_active && _activeRequest.imageId == imageId && _activeRequest.takeId == takeId) {
        return;
    }
    if (!_queued.insert(key).second) {
        return;
    }
    Request r;
    r.imageId = imageId;
    r.takeId = takeId;
    _queue.push_back(r);
    if (static_cast<int>(_queue.size()) > kMaxQueued) {
        _queued.erase(std::make_pair(_queue.front().imageId, _queue.front().takeId));
        _queue.pop_front();
    }
    schedulePump(0);
}

bool
PhotoThumbnailRenderer::sourceKeyOfFile(const std::string& file, std::string* key, std::string* error)
{
    QFile f(QString::fromStdString(file));
    if (!f.open(QIODevice::ReadOnly)) {
        *error = "Cannot read " + file;

        return false;
    }
    QCryptographicHash hash(QCryptographicHash::Sha1);
    if (!hash.addData(&f)) {
        *error = "Cannot read " + file;

        return false;
    }
    *key = "take:" + hash.result().toHex().toStdString();

    return true;
}

void
PhotoThumbnailRenderer::schedulePump(int delayMs)
{
    if (!_timer.isActive() || _timer.remainingTime() > delayMs) {
        _timer.start(delayMs);
    }
}

std::string
PhotoThumbnailRenderer::resolve(const Request& request, Resolved* out)
{
    std::vector<PhotoCatalog::TakeRow> takes;
    std::string error = _catalog->takesOfImage(request.imageId, &takes);
    if (!error.empty()) {
        return error;
    }
    const PhotoCatalog::TakeRow* chosen = nullptr;
    for (const PhotoCatalog::TakeRow& take : takes) {
        if (request.takeId > 0) {
            if (take.id == request.takeId) {
                chosen = &take;
                break;
            }
        } else if (take.name.empty()) {
            chosen = &take;
            break;
        } else if (!chosen) {
            chosen = &take;
        }
    }
    if (!chosen) {
        return "The image has no such take";
    }
    if (chosen->latestVersion < 1) {
        return "The take has no project file";
    }
    std::string imagePath;
    error = _catalog->imagePath(request.imageId, &imagePath);
    if (!error.empty()) {
        return error;
    }
    if (imagePath.empty()) {
        return "The image is not in the catalog";
    }
    TakeName name;
    name.imagePath = imagePath;
    name.take = chosen->name;
    name.version = chosen->latestVersion;
    out->takeId = chosen->id;
    out->file = name.format();

    std::string readError;
    if (!sourceKeyOfFile(out->file, &out->key, &readError)) {
        return readError;
    }

    return std::string();
}

void
PhotoThumbnailRenderer::pump()
{
    if (!_catalog || _active || _queue.empty()) {
        return;
    }
    if (_busyCheck && _busyCheck()) {
        schedulePump(kViewerRetryMs);

        return;
    }

    for (int served = 0; served < kTilePerPump && !_queue.empty(); ++served) {
        const Request request = _queue.back();
        _queue.pop_back();
        _queued.erase(std::make_pair(request.imageId, request.takeId));

        Resolved resolved;
        std::string error = resolve(request, &resolved);
        if (error == PhotoCatalog::busyError()) {
            _queue.push_back(request);
            _queued.insert(std::make_pair(request.imageId, request.takeId));
            schedulePump(kBusyRetryMs);

            return;
        }
        if (!error.empty()) {
            Q_EMIT thumbnailFailed(request.imageId, request.takeId, QString::fromStdString(error));
            continue;
        }

        PhotoCatalog::ThumbnailData stored;
        bool found = false;
        error = _catalog->thumbnail(request.imageId, resolved.takeId, kLongEdge, &stored, &found);
        if (error == PhotoCatalog::busyError()) {
            _queue.push_back(request);
            _queued.insert(std::make_pair(request.imageId, request.takeId));
            schedulePump(kBusyRetryMs);

            return;
        }
        if (error.empty() && found && stored.sourceKey == resolved.key) {
            Q_EMIT thumbnailReady(request.imageId, request.takeId, resolved.takeId, QByteArray(stored.bytes.data(), static_cast<int>(stored.bytes.size())));
            continue;
        }

        const auto known = _errors.find(resolved.takeId);
        if (known != _errors.end() && known->second.key == resolved.key) {
            Q_EMIT thumbnailFailed(request.imageId, request.takeId, QString::fromStdString(known->second.message));
            continue;
        }

        if (!appPTR) {
            Q_EMIT thumbnailFailed(request.imageId, request.takeId, QStringLiteral("No application to render with"));
            continue;
        }
        std::unique_ptr<Job> job(new Job);
        error = job->prepare(resolved.file);
        if (!error.empty()) {
            _errors[resolved.takeId] = KnownError { resolved.key, error };
            Q_EMIT thumbnailFailed(request.imageId, request.takeId, QString::fromStdString(error));
            continue;
        }
        _activeRequest = request;
        _activeResolved = resolved;
        _active = std::move(job);
        const std::uint64_t generation = _generation;
        _active->start([this, generation]() {
            QMetaObject::invokeMethod(this, [this, generation]() { onJobFinished(generation); }, Qt::QueuedConnection);
        });

        return;
    }
    if (!_queue.empty()) {
        schedulePump(0);
    }
}

void
PhotoThumbnailRenderer::onJobFinished(std::uint64_t generation)
{
    if (generation != _generation || !_active) {
        return;
    }
    std::unique_ptr<Job> job = std::move(_active);
    const Request request = _activeRequest;
    const Resolved resolved = _activeResolved;

    std::string jpeg;
    const std::string error = job->result(&jpeg);
    job.reset();
    ++_renderCount;

    if (!error.empty()) {
        _errors[resolved.takeId] = KnownError { resolved.key, error };
        Q_EMIT thumbnailFailed(request.imageId, request.takeId, QString::fromStdString(error));
    } else {
        _errors.erase(resolved.takeId);
        _catalog->storeThumbnail(request.imageId, resolved.takeId, kLongEdge, resolved.key, jpeg);
        Q_EMIT thumbnailReady(request.imageId, request.takeId, resolved.takeId, QByteArray(jpeg.data(), static_cast<int>(jpeg.size())));
    }
    schedulePump(0);
}

void
PhotoThumbnailRenderer::abortActive()
{
    _active.reset();
}

NATRON_NAMESPACE_EXIT
