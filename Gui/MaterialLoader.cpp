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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "MaterialLoader.h"

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QMetaObject>
#include <QThreadPool>
#include <QTimer>
#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneDrawStates.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/Shaders/MaterialReader.h"
#include "Engine/Nodes/Scene/USDEditMaterial.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewerInstance.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/SceneNodeStageSource.h"
#include "Gui/SceneViewport.h"
#include "Gui/ViewerTab.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

// How long a load waits before reading again a stage its source is busy with.
const int kStageBusyRetryMs = 100;

QString
tr(const char* text)
{
    return QCoreApplication::translate("MaterialLoader", text);
}

std::string
title(bool reset = false)
{
    return (reset ? tr("Reset Material") : tr("Load Material")).toStdString();
}

struct PendingLoad {
    NodeWPtr node;
    std::string path;
    std::shared_ptr<SceneNodeStageSource> source;
    bool loadsRequested = false;
    bool reading = false;
    bool reset = false;
};

typedef std::shared_ptr<PendingLoad> PendingLoadPtr;

std::vector<PendingLoadPtr>&
pendingLoads()
{
    static std::vector<PendingLoadPtr> loads;

    return loads;
}

void
finish(const PendingLoadPtr& load)
{
    std::vector<PendingLoadPtr>& loads = pendingLoads();
    loads.erase(std::remove(loads.begin(), loads.end(), load), loads.end());
    if (load->source) {
        SceneNodeStageSource::reap(std::vector<std::shared_ptr<SceneNodeStageSource>>(1, load->source));
        load->source.reset();
    }
}

void
show(const NodePtr& node,
     const MaterialLoadReport& report,
     bool reset = false)
{
    if (report.loaded && report.droppedEdits.empty() && report.warnings.empty()) {
        return;
    }
    const std::string text = report.toString();
    if (!text.empty()) {
        Notifications::warning(title(reset), node->getLabel() + ": " + text);
    }
}

void
refuse(const NodePtr& node,
       const std::string& message,
       bool reset)
{
    MaterialLoadReport report;
    report.message = message;
    USDEditMaterial* effect = dynamic_cast<USDEditMaterial*>(node->getEffectInstance().get());
    if (effect) {
        ignore_result(effect->commitMaterialLoad(std::shared_ptr<MaterialLoadCommand>(), report));
    }
    show(node, report, reset);
}

void
apply(const PendingLoadPtr& load,
      const std::shared_ptr<const MaterialReader::MaterialDescription>& description,
      bool replaceEdits)
{
    const NodePtr node = load->node.lock();
    USDEditMaterial* effect = node ? dynamic_cast<USDEditMaterial*>(node->getEffectInstance().get()) : nullptr;
    if (!effect || !node->isActivated() || !load->source) {
        finish(load);

        return;
    }
    std::shared_ptr<MaterialLoadCommand> command;
    MaterialLoadReport refused;
    // Only the edits are measured under the stage's lock; the nodes are built once it is let go.
    const bool read = load->source->tryReadStage([&](const SceneStage* stage) {
        command = effect->prepareMaterialLoad(*description, stage ? stage->getStage() : PXR_NS::UsdStageRefPtr(), replaceEdits, &refused, load->reset);
    });
    if (!read) {
        QTimer::singleShot(kStageBusyRetryMs, qApp, [load, description, replaceEdits]() { apply(load, description, replaceEdits); });

        return;
    }
    if (!command && refused.needsConfirmation) {
        const StandardButtonEnum answer = Dialogs::questionDialog(title(load->reset), refused.message + "\n\n" + (load->reset ? tr("Reset it anyway?") : tr("Load it anyway?")).toStdString(), false);
        if (answer == eStandardButtonYes) {
            apply(load, description, true);
        } else {
            finish(load);
        }

        return;
    }
    const MaterialLoadReport report = effect->commitMaterialLoad(command, refused);
    finish(load);
    show(node, report, load->reset);
}

void
readMaterial(const PendingLoadPtr& load)
{
    if (load->reading || !load->source) {
        return;
    }
    load->reading = true;
    const std::shared_ptr<SceneNodeStageSource> source = load->source;
    const std::string path = load->path;
    QThreadPool::globalInstance()->start([load, source, path]() {
        std::shared_ptr<MaterialReader::MaterialDescription> description = std::make_shared<MaterialReader::MaterialDescription>();
        source->readStage([&description, &path](const SceneStage* stage) {
            *description = MaterialReader::readMaterial(stage ? stage->getStage() : PXR_NS::UsdStageRefPtr(), path);
        });
        const std::shared_ptr<const MaterialReader::MaterialDescription> read = description;
        QMetaObject::invokeMethod(qApp, [load, read]() { apply(load, read, false); }, Qt::QueuedConnection);
    });
}

ViewerTab*
activeViewer(Gui* gui)
{
    if (ViewerTab* active = gui->getActiveViewer()) {
        return active;
    }
    // A removed viewer's tab can stay listed while its node is deactivated.
    for (ViewerTab* tab : gui->getViewersList()) {
        const NodePtr node = (tab && tab->getInternalNode()) ? tab->getInternalNode()->getNode() : NodePtr();
        if (node && node->isActivated()) {
            return tab;
        }
    }

    return nullptr;
}

bool
sceneReaches(const NodePtr& from,
             const NodePtr& target)
{
    std::vector<NodePtr> pending(1, from);
    std::set<const Node*> seen;
    while (!pending.empty()) {
        const NodePtr node = pending.back();
        pending.pop_back();
        if (!node || !seen.insert(node.get()).second) {
            continue;
        }
        if (node == target) {
            return true;
        }
        for (std::size_t i = 0; i < node->getInputs().size(); ++i) {
            pending.push_back(node->getInput((int)i));
        }
    }

    return false;
}

// The viewer whose loaded payloads the scene is read with: the active one if its scene reaches
// target, else the first other that does.
SceneViewport*
loadRulesViewport(Gui* gui,
                  const NodePtr& target)
{
    std::vector<ViewerTab*> tabs;
    if (ViewerTab* active = activeViewer(gui)) {
        tabs.push_back(active);
    }
    for (ViewerTab* tab : gui->getViewersList()) {
        if (tab && (std::find(tabs.begin(), tabs.end(), tab) == tabs.end())) {
            tabs.push_back(tab);
        }
    }
    for (ViewerTab* tab : tabs) {
        if (tab->isShowingScene() && sceneReaches(tab->getSceneViewedNode(), target)) {
            return tab->getSceneViewport();
        }
    }

    return nullptr;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace MaterialLoader {
void
start(const NodePtr& node,
      bool reset)
{
    USDEditMaterial* effect = node ? dynamic_cast<USDEditMaterial*>(node->getEffectInstance().get()) : nullptr;
    if (!effect) {
        return;
    }
    for (const PendingLoadPtr& pending : pendingLoads()) {
        if (pending->node.lock() == node) {
            return;
        }
    }
    const NodePtr input = node->getInput(kUSDEditMaterialInputScene);
    if (!input) {
        refuse(node, tr("The Scene input is not connected.").toStdString(), reset);

        return;
    }
    const GuiAppInstancePtr app = std::dynamic_pointer_cast<GuiAppInstance>(node->getApp());
    Gui* gui = app ? app->getGui() : nullptr;
    SceneLoadRules rules;
    if (gui) {
        SceneViewport* viewport = loadRulesViewport(gui, node);
        if (!viewport) {
            viewport = loadRulesViewport(gui, input);
        }
        if (viewport) {
            ignore_result(viewport->getRenderer().getStageLoadRules(&rules));
        }
    }

    const PendingLoadPtr load = std::make_shared<PendingLoad>();
    load->node = node;
    load->path = effect->getMaterialPathValue();
    load->reset = reset;
    const std::weak_ptr<PendingLoad> weak(load);
    QObject* context = gui ? static_cast<QObject*>(gui) : static_cast<QObject*>(qApp);
    load->source = std::make_shared<SceneNodeStageSource>(input, context, [weak, rules](bool ok, const QString& error) {
        const PendingLoadPtr current = weak.lock();
        if (!current || current->reading || current->loadsRequested || !current->source) {
            return;
        }
        if (!ok) {
            const std::string message = error.isEmpty() ? tr("The Scene input could not be evaluated.").toStdString() : error.toStdString();
            current->reading = true;
            // The source is let go once its own callback has returned.
            QTimer::singleShot(0, qApp, [current, message]() {
                const NodePtr owner = current->node.lock();
                finish(current);
                if (owner) {
                    refuse(owner, message, current->reset);
                }
            });

            return;
        }
        if (sceneLoadRequestsFor(rules).empty()) {
            readMaterial(current);

            return;
        }
        current->loadsRequested = true;
        current->source->requestLoadRules(rules); }, false);
    load->source->setLoadsChanged([weak]() {
        const PendingLoadPtr current = weak.lock();
        if (current) {
            readMaterial(current);
        }
    });
    pendingLoads().push_back(load);
    const TimeLinePtr timeline = app ? app->getTimeLine() : TimeLinePtr();
    load->source->request(timeline ? (double)timeline->currentFrame() : 0.);
}
} // namespace MaterialLoader

NATRON_NAMESPACE_EXIT
