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

#include "PhotoThumbnailWorker.h"

#include <algorithm>
#include <list>
#include <vector>

#if defined(__linux__)
#include <sys/resource.h>
#endif

#include <QtCore/QByteArray>
#include <QtCore/QFile>
#include <QtCore/QList>
#include <QtCore/QTemporaryDir>
#include <QtCore/QUrl>
#include <QtNetwork/QLocalSocket>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Photo/PhotoScratchApp.h"
#include "Engine/Photo/RenderOutputAttach.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

const char kPhotoThumbnailWorkerSwitch[] = "photo-thumbnail-worker";

namespace {
constexpr int kJpegQuality = 90;
const char kThumbnailPurpose[] = "thumbnail";
const char kPrivatePurpose[] = "photoThumbnailRender";

std::string
purposeOf(const NodePtr& output)
{
    KnobString* knob = dynamic_cast<KnobString*>(output->getKnobByName(kRenderOutputParamPurpose).get());

    return knob ? knob->getValue() : std::string();
}

bool
isRenderOutput(const NodePtr& node)
{
    return node && node->getPluginID() == PLUGINID_NATRON_RENDEROUTPUT;
}

// The scratch project is ours to edit, so the chosen output is renamed to a purpose no other
// output has and attachOutputs sees exactly one candidate.
std::string
selectOutput(const AppInstancePtr& app, std::string* purpose)
{
    const ProjectPtr project = app->getProject();
    NodesList nodes;
    project->getNodes_recursive(nodes, true);

    NodePtr chosen = pickTakeOutput(nodes, viewerFeedsOf(nodes));
    if (!chosen) {
        return "The take has no RenderOutput and no connected Viewer";
    }
    if (!isRenderOutput(chosen)) {
        const NodePtr source = chosen;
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

QByteArray
encode(const std::string& text)
{
    return QUrl::toPercentEncoding(QString::fromStdString(text));
}

std::string
decode(const QByteArray& text)
{
    return QUrl::fromPercentEncoding(text).toStdString();
}

QByteArray
handleJob(const QList<QByteArray>& fields)
{
    const QByteArray id = fields.value(1);
    if (fields.size() != 5 || fields.at(0) != "JOB") {
        return "ERR\t" + id + "\t" + encode("Malformed thumbnail job") + "\n";
    }
    const int longEdge = fields.at(4).toInt();
    const std::string error = renderTakeThumbnail(decode(fields.at(2)), longEdge, decode(fields.at(3)));

    return error.empty() ? "OK\t" + id + "\n" : "ERR\t" + id + "\t" + encode(error) + "\n";
}
} // namespace

std::vector<TakeViewerFeed>
viewerFeedsOf(const NodesList& nodes)
{
    std::vector<TakeViewerFeed> feeds;
    for (const NodePtr& node : nodes) {
        if (node && node->isActivated() && node->isEffectViewer() && node->getInput(0)) {
            TakeViewerFeed feed;
            feed.viewerPath = node->getFullyQualifiedName();
            feed.feed = node->getInput(0);
            feeds.push_back(feed);
        }
    }

    return feeds;
}

NodePtr
pickTakeOutput(const NodesList& nodes, const std::vector<TakeViewerFeed>& viewerFeeds)
{
    NodePtr thumbnail;
    NodePtr first;
    std::string thumbnailPath;
    std::string firstPath;
    for (const NodePtr& node : nodes) {
        if (!isRenderOutput(node) || !node->isActivated()) {
            continue;
        }
        const std::string path = node->getFullyQualifiedName();
        if (!first || path < firstPath) {
            first = node;
            firstPath = path;
        }
        if (purposeOf(node) == kThumbnailPurpose && (!thumbnail || path < thumbnailPath)) {
            thumbnail = node;
            thumbnailPath = path;
        }
    }
    if (thumbnail) {
        return thumbnail;
    }
    if (first) {
        return first;
    }
    const TakeViewerFeed* firstFeed = nullptr;
    for (const TakeViewerFeed& feed : viewerFeeds) {
        if (feed.feed && (!firstFeed || feed.viewerPath < firstFeed->viewerPath)) {
            firstFeed = &feed;
        }
    }

    return firstFeed ? firstFeed->feed : NodePtr();
}

std::string
renderTakeThumbnail(const std::string& takeFile, int longEdge, const std::string& outFile)
{
    QTemporaryDir dir;
    if (!dir.isValid()) {
        return "Cannot create a folder for the thumbnail";
    }
    PhotoScratchApp scratch;
    if (!scratch.app()) {
        return "Cannot create a project for the thumbnail";
    }
    Project::OpenTarget target;
    QString refusal;
    if (!Project::classifyOpenTarget(QString::fromStdString(takeFile), &target, &refusal)) {
        return refusal.toStdString();
    }
    const ProjectPtr project = scratch.app()->getProject();
    if (!project->loadProject(QString(), target.source)) {
        return "Cannot load " + takeFile;
    }
    std::string purpose;
    std::string error = selectOutput(scratch.app(), &purpose);
    if (!error.empty()) {
        return error;
    }

    RenderOutputOverrides overrides;
    overrides.folder = dir.path().toStdString();
    overrides.stem = "thumbnail";
    overrides.fileType = std::string("jpg");
    overrides.resize = std::string(kRenderOutputResizeLongEdge);
    overrides.resizeValue = longEdge;
    overrides.bitDepth = std::string("8i");
    overrides.quality = kJpegQuality;
    RenderOutputAttachResult attached = attachOutputs(project, std::vector<std::string>(1, purpose), overrides);
    if (!attached.ok()) {
        return attached.error.empty() ? std::string("The take has no output to render") : attached.error;
    }
    const NodePtr writer = attached.writers.front();
    const std::string file = attached.files.front();
    const int frame = project->currentFrame();
    scratch.restoreTopLevel();

    OutputEffectInstance* effect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
    if (!effect) {
        return "The take's output cannot render";
    }
    std::list<AppInstance::RenderWork> works;
    works.push_back(AppInstance::RenderWork(effect, frame, frame, 1, false));
    scratch.app()->startWritersRendering(eRenderModeBlocking, works);

    QFile rendered(QString::fromStdString(file));
    if (!rendered.open(QIODevice::ReadOnly)) {
        return "The take did not render an image";
    }
    const QByteArray bytes = rendered.readAll();
    rendered.close();
    if (bytes.isEmpty()) {
        return "The take rendered an empty image";
    }
    QFile out(QString::fromStdString(outFile));
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) || out.write(bytes) != bytes.size()) {
        return "Cannot write " + outFile;
    }

    return std::string();
}

int
runPhotoThumbnailWorker(const QString& serverName)
{
#if defined(__linux__)
    // The wrapper that launches this process lowers its priority, but threads made earlier keep theirs.
    setpriority(PRIO_PROCESS, 0, 19);
#endif
    QLocalSocket socket;
    socket.connectToServer(serverName);
    if (!socket.waitForConnected(15000)) {
        return 1;
    }

    QByteArray buffer;
    for (;;) {
        const int newline = buffer.indexOf('\n');
        if (newline < 0) {
            const bool more = socket.waitForReadyRead(-1);
            buffer += socket.readAll();
            if (!more && buffer.indexOf('\n') < 0) {
                return 0;
            }
            continue;
        }
        const QByteArray line = buffer.left(newline);
        buffer.remove(0, newline + 1);

        socket.write(handleJob(line.split('\t')));
        socket.waitForBytesWritten(10000);
    }
}

NATRON_NAMESPACE_EXIT
