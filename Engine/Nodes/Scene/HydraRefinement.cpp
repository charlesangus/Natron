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

#include "HydraRefinement.h"

#include <cstdint>

#include <QCoreApplication>
#include <QString>
#include <QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

bool
onMainThread()
{
    const QCoreApplication* app = QCoreApplication::instance();

    return app && (QThread::currentThread() == app->thread());
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

HydraRefinement::Progress
HydraRefinement::progress() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _progress;
}

void
HydraRefinement::note(const HydraRender::Result& result)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _progress.samples = result.samples;
    _progress.targetSamples = result.targetSamples;
    _progress.partial = result.partial;
}

void
HydraRefinement::requestRefining(U64 renderHash,
                                 double time,
                                 int view,
                                 unsigned int mipmapLevel,
                                 U64 region,
                                 bool hold,
                                 U64 sequence,
                                 HydraRender::Request* request)
{
    ContentHasher key;
    key.appendString("refine");
    key.appendU64(renderHash);
    key.appendDouble(time);
    key.appendI64((std::int64_t)view);
    key.appendI64((std::int64_t)mipmapLevel);
    if (region != 0) {
        key.appendU64(region);
    }
    request->refineKey = key.finalize();
    request->refine = engineLosses(request->refineKey, false) < 2;
    request->hold = hold;
    request->sequence = sequence;
}

bool
HydraRefinement::render(HydraRender::Request* request,
                        U64 renderHash,
                        HydraRender::Result* result,
                        std::string* error)
{
    bool rendered = HydraRender::render(*request, result, error);
    if (rendered && result->engineLost && request->refine && (engineLosses(request->refineKey, true) >= 2)) {
        // An engine lost while refining starts the frame again; lost twice, the frame renders to
        // its final samples at once rather than risk losing it a third time.
        request->refine = false;
        *result = HydraRender::Result();
        rendered = HydraRender::render(*request, result, error);
        if (rendered) {
            RenderDelegates::Delegate delegate;
            const std::string name = RenderDelegates::find(request->renderer, &delegate) ? delegate.displayName : request->renderer;
            std::lock_guard<std::mutex> lock(_mutex);
            _engineLossHash = renderHash;
            _engineLossWarning = EffectInstance::tr("The %1 engine was lost twice while refining; rendered the final samples without refinement.")
                                     .arg(QString::fromStdString(name))
                                     .toStdString();
        }
    }

    return rendered;
}

void
HydraRefinement::finish(const HydraRender::Request& request,
                        const HydraRender::Result& result,
                        const AbortableRenderInfoPtr& refinement,
                        const Node* node)
{
    note((request.refineKey != 0) ? result : HydraRender::Result());
    if ((request.refineKey != 0) && result.partial && request.refine && refinement) {
        refinement->markRefining(node, result.samples, result.targetSamples);
    }
}

int
HydraRefinement::engineLosses(std::uint64_t refineKey,
                              bool lost)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_lostRefineKey != refineKey) {
        if (!lost) {
            return 0;
        }
        _lostRefineKey = refineKey;
        _engineLosses = 0;
    }
    if (lost) {
        ++_engineLosses;
    }

    return _engineLosses;
}

std::string
HydraRefinement::engineLossWarning(U64 hash)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_engineLossHash != hash) {
        _engineLossHash = 0;
        _engineLossWarning.clear();
    }

    return _engineLossWarning;
}

void
HydraRefinement::notePauseEdited(bool paused)
{
    _pauseEdit.store(paused ? 1 : 0);
}

bool
HydraRefinement::paused(bool knobValue) const
{
    const int edited = _pauseEdit.load();
    if ((edited >= 0) && !onMainThread()) {
        return edited != 0;
    }

    return knobValue;
}

namespace HydraRenderNode {
std::vector<std::string>
prepareLiveTextures(const ScenePayload& scene,
                    double time,
                    const std::function<bool()>& aborted,
                    const std::vector<LiveTextureSource>* extra)
{
    LiveTextureSourceList liveTextures = SceneOps::getLiveTextures(scene);
    if (extra) {
        liveTextures.insert(liveTextures.end(), extra->begin(), extra->end());
    }
    LiveTextureStore::instance().prepare(liveTextures, time, aborted);
    std::vector<std::string> uris;
    uris.reserve(liveTextures.size());
    for (const LiveTextureSource& source : liveTextures) {
        uris.push_back(source.getUri(time));
    }

    return uris;
}

std::string
liveTextureNoRoom(const std::vector<std::string>& uris)
{
    for (const std::string& uri : uris) {
        const std::string message = LiveTextureStore::instance().getNoRoom(uri);
        if (!message.empty()) {
            return message;
        }
    }

    return std::string();
}

bool
rendersForViewer(const EffectInstance& effect)
{
    const ParallelRenderArgsPtr args = effect.getFrameArgs();

    if (!args) {
        return false;
    }

    const NodePtr root = args->treeRoot;

    return args->isRenderResponseToUserInteraction || (root && root->isEffectViewer());
}

std::shared_ptr<const MtlxColour>
mtlxColour(const EffectInstance& effect)
{
    const AppInstancePtr app = effect.getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    return HydraRender::mtlxColourOf(project.get());
}

void
showWarning(EffectInstance& effect,
            const std::string& warning)
{
    if (warning.empty()) {
        effect.clearPersistentMessage(false);
    } else {
        effect.setPersistentMessage(eMessageTypeWarning, warning);
    }
}

void
showRenderMessages(EffectInstance& effect,
                   const std::string& setupWarning,
                   const std::string& resultWarning,
                   const std::string& info,
                   const std::string& errors,
                   const std::string& device)
{
    // The render stands; what the delegate could not render, or logged as an error naming no prim
    // of the scene, stays on the node until a render without it.
    std::string warning = setupWarning;
    if (!resultWarning.empty()) {
        warning = warning.empty() ? resultWarning : warning + "\n" + resultWarning;
    }
    std::string rendered = device.empty() ? std::string() : "Rendered on " + device + ".";
    if (!info.empty()) {
        rendered = rendered.empty() ? info : info + "\n" + rendered;
    }
    if (!errors.empty()) {
        effect.setPersistentMessage(eMessageTypeError, warning.empty() ? errors : errors + "\n" + warning);
    } else if (!warning.empty()) {
        showWarning(effect, rendered.empty() ? warning : warning + "\n" + rendered);
    } else if (!rendered.empty()) {
        if (const NodePtr node = effect.getNode()) {
            node->setQuietInfoMessage(rendered);
        }
    } else {
        showWarning(effect, warning);
    }
}
} // namespace HydraRenderNode

NATRON_NAMESPACE_EXIT
