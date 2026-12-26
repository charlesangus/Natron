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

#include "PhotoLoupe.h"

#include <algorithm>
#include <exception>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <ofxImageEffect.h>

#include "Global/Enums.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/RawExtensions.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Raw/RawDevelop.h"
#include "Engine/Nodes/Transform/Crop.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/Photo/PhotoThumbnailWorker.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/PhotoLibraryPanel.h"
#include "Gui/TabWidget.h"
#include "Gui/ViewerTab.h"
#include "Serialization/Bundle/ProjectBundle.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr const char* kLoupeNamePrefix = "Natron_Photo_Loupe_";

const char* const kLoanedKnobNames[] = {
    kViewerParamAInput,
    kViewerParamBInput,
    kViewerParamOperation,
    kViewerParamWipeCenter,
    kViewerParamWipeAmount,
    kViewerParamWipeAngle,
    kViewerParamClipToFormat,
};

void
restoreLoanedKnobs(Serialization::NodeSerialization* node,
                   const std::string& path,
                   const std::string& viewerPath,
                   const std::vector<std::pair<std::string, std::optional<Serialization::KnobSerialization>>>& saved)
{
    if (path == viewerPath) {
        for (const auto& entry : saved) {
            node->knobs.remove_if([&entry](const Serialization::KnobSerialization& knob) {
                return knob.name == entry.first;
            });
            if (entry.second) {
                node->knobs.push_back(*entry.second);
            }
        }
    }
    for (const Serialization::NodeSerializationPtr& child : node->children) {
        if (child) {
            restoreLoanedKnobs(child.get(), path + "." + child->scriptName, viewerPath, saved);
        }
    }
}

bool
sameSource(const PhotoLoupe::Source& a,
           const PhotoLoupe::Source& b)
{
    return a.imagePath == b.imagePath && a.isTake == b.isTake && a.takeFile == b.takeFile;
}

bool
rodOf(Gui* gui,
      const NodePtr& root,
      RectD* rod)
{
    if (!root || !root->getEffectInstance()) {
        return false;
    }
    bool isProjectFormat = false;
    const double time = gui->getApp()->getTimeLine()->currentFrame();

    return root->getEffectInstance()->getRegionOfDefinition_public(root->getHashValue(), time, RenderScale::identity, ViewIdx(0), rod, &isProjectFormat) == eStatusOK;
}

/// The node of group that feeds the take's picture, by the thumbnail renderer's rule, null when the
/// take has none. The take's top-level Viewers are not restored into group; viewerInputs names
/// what each one's first input was connected to.
NodePtr
pickOutput(const NodePtr& groupNode,
           const NodeGroupPtr& group,
           const std::vector<std::pair<std::string, std::string>>& viewerInputs)
{
    NodesList nodes;
    group->getNodes_recursive(nodes, true);
    std::vector<TakeViewerFeed> feeds = viewerFeedsOf(nodes);
    const std::string prefix = groupNode->getFullyQualifiedName() + ".";
    for (const auto& viewer : viewerInputs) {
        TakeViewerFeed feed;
        feed.viewerPath = prefix + viewer.first;
        feed.feed = group->getNodeByName(viewer.second);
        if (feed.feed) {
            feeds.push_back(feed);
        }
    }

    return pickTakeOutput(nodes, feeds);
}

/// A node of group, outside the project and with no interface, as every node of the loupe is.
NodePtr
createHidden(const AppInstancePtr& app,
             const NodeCollectionPtr& group,
             const std::string& pluginID)
{
    CreateNodeArgs args(pluginID, group);
    args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
    args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);

    return app->createNode(args);
}

/// The display window of what node puts out at time, in canonical coordinates: its format, else
/// its region of definition when it has no format.
bool
displayWindowOf(const NodePtr& node,
                double time,
                RectD* window)
{
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (!effect) {
        return false;
    }
    const NodeMetadataConstPtr metadata = effect->getMetadata(time, ViewIdx(0));
    if (metadata && !metadata->getOutputFormat().isNull()) {
        *window = metadata->getOutputFormat().toCanonical_noClipping(0, metadata->getPixelAspectRatio(-1));

        return true;
    }
    bool isProjectFormat = false;

    return effect->getRegionOfDefinition_public(node->getHashValue(), time, RenderScale::identity, ViewIdx(0), window, &isProjectFormat) == eStatusOK;
}

/// Feeds group's Output with picture cropped to its display window with black past it, so the
/// Viewer, which does not clip the loupe to the project's format, draws the picture's own
/// rectangle and nothing a Stretch edge mode would repeat around it. Returns the error, empty on
/// success.
std::string
outputThroughDisplayWindow(const AppInstancePtr& app,
                           const NodeCollectionPtr& group,
                           const NodePtr& picture)
{
    RectD window;
    if (!displayWindowOf(picture, app->getTimeLine()->currentFrame(), &window) || window.isNull()) {
        return "The picture has no display window";
    }
    NodePtr crop = createHidden(app, group, PLUGINID_NATRON_CROP);
    KnobChoice* extent = crop ? dynamic_cast<KnobChoice*>(crop->getKnobByName(kNativeGeneratorParamExtent).get()) : nullptr;
    KnobDouble* bottomLeft = crop ? dynamic_cast<KnobDouble*>(crop->getKnobByName(kNativeGeneratorParamBottomLeft).get()) : nullptr;
    KnobDouble* size = crop ? dynamic_cast<KnobDouble*>(crop->getKnobByName(kNativeGeneratorParamSize).get()) : nullptr;
    KnobChoice* edgeMode = crop ? dynamic_cast<KnobChoice*>(crop->getKnobByName(kEdgeModeParam).get()) : nullptr;
    if (!extent || !bottomLeft || !size || !edgeMode) {
        return "Cannot crop the picture to its display window";
    }
    extent->setValueFromID(kNativeGeneratorExtentSize, 0);
    bottomLeft->setValue(window.x1, ViewSpec::all(), 0);
    bottomLeft->setValue(window.y1, ViewSpec::all(), 1);
    size->setValue(window.width(), ViewSpec::all(), 0);
    size->setValue(window.height(), ViewSpec::all(), 1);
    edgeMode->setValue(static_cast<int>(EdgeModeChoice::Black));
    if (!NodeCollection::connectNodes(0, picture, crop)) {
        return "Cannot crop the picture to its display window";
    }
    NodePtr output = createHidden(app, group, PLUGINID_NATRON_OUTPUT);
    if (!output || !output->connectInput(crop, 0)) {
        return "Cannot show the picture";
    }

    return std::string();
}

void
abortViewerRender(const NodePtr& viewerNode)
{
    ViewerInstance* viewer = viewerNode ? dynamic_cast<ViewerInstance*>(viewerNode->getEffectInstance().get()) : nullptr;
    const RenderEnginePtr engine = viewer ? viewer->getRenderEngine() : RenderEnginePtr();
    if (engine) {
        engine->abortRenderingAutoRestart();
    }
}
} // namespace

struct PhotoLoupe::LoanedViewerKnobs {
    NodeWPtr viewer;
    std::vector<std::pair<std::string, std::optional<Serialization::KnobSerialization>>> knobs;
};

PhotoLoupe::PhotoLoupe(Gui* gui)
    : _gui(gui)
{
}

PhotoLoupe::~PhotoLoupe()
{
    close();
}

bool
PhotoLoupe::isOpen() const
{
    return _open;
}

int
PhotoLoupe::count() const
{
    return _count;
}

std::string
PhotoLoupe::description(int slot) const
{
    return (slot >= 0 && slot < _count) ? _slots[slot].description : std::string();
}

int
PhotoLoupe::viewerInput(int slot) const
{
    return (slot >= 0 && slot < _count) ? _slots[slot].viewerInput : -1;
}

NodePtr
PhotoLoupe::container(int slot) const
{
    return (slot >= 0 && slot < _count) ? _slots[slot].root : NodePtr();
}

int
PhotoLoupe::outputWidth(int slot) const
{
    RectD rod;

    return rodOf(_gui, container(slot), &rod) ? static_cast<int>(rod.width()) : 0;
}

int
PhotoLoupe::outputHeight(int slot) const
{
    RectD rod;

    return rodOf(_gui, container(slot), &rod) ? static_cast<int>(rod.height()) : 0;
}

ViewerTab*
PhotoLoupe::activeOrRecentViewerTab() const
{
    ViewerTab* active = _gui->getActiveViewer();
    if (active && active->getInternalNode()) {
        return active;
    }
    // No Viewer has been focused yet, as right after a script opens the window.
    for (ViewerTab* tab : _gui->getViewersByRecentFocus()) {
        if (tab && tab->getInternalNode()) {
            return tab;
        }
    }
    for (ViewerTab* tab : _gui->getViewersList()) {
        if (tab && tab->getInternalNode()) {
            return tab;
        }
    }

    return nullptr;
}

ViewerTab*
PhotoLoupe::findViewerTab() const
{
    const NodePtr viewerNode = _viewerNode.lock();
    if (_open) {
        if (!viewerNode) {
            return nullptr;
        }
        for (ViewerTab* tab : _gui->getViewersList()) {
            if (tab->getInternalNode() && tab->getInternalNode()->getNode() == viewerNode) {
                return tab;
            }
        }

        return nullptr;
    }

    return activeOrRecentViewerTab();
}

int
PhotoLoupe::freeViewerInput(const NodePtr& viewerNode,
                            int skip) const
{
    const int n = viewerNode->getNInputs();
    for (int i = 0; i < n; ++i) {
        if (i != skip && !viewerNode->getInput(i)) {
            return i;
        }
    }

    return -1;
}

NodePtr
PhotoLoupe::createContainer(NodeGroupPtr* group)
{
    CreateNodeArgs args(PLUGINID_NATRON_GROUP, NodeCollectionPtr());
    args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
    args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, kLoupeNamePrefix + std::to_string(++_serial));
    NodePtr groupNode = _gui->getApp()->createNode(args);
    *group = groupNode ? std::dynamic_pointer_cast<NodeGroup>(groupNode->getEffectInstance()) : NodeGroupPtr();
    if (groupNode && !*group) {
        groupNode->destroyNode(true, false);
        groupNode.reset();
    }

    return groupNode;
}

std::string
PhotoLoupe::buildRead(const Source& source,
                      Slot* slot)
{
    const AppInstancePtr app = _gui->getApp();
    const std::string failure = "Cannot read " + source.imagePath;
    NodeGroupPtr group;
    NodePtr groupNode = createContainer(&group);
    if (!groupNode) {
        return failure;
    }
    std::string pluginID = appPTR->getReaderPluginIDForFile(source.imagePath, app->getProject());
    if (pluginID.empty()) {
        pluginID = PLUGINID_NATRON_READ;
    }
    NodePtr read = createHidden(app, group, pluginID);
    KnobFile* fileKnob = read ? dynamic_cast<KnobFile*>(read->getKnobByName(kOfxImageEffectFileParamName).get()) : nullptr;
    if (!fileKnob) {
        groupNode->destroyNode(true, false);

        return failure;
    }
    fileKnob->setValue(source.imagePath);

    NodePtr picture = read;
    if (RawExtensions::isRawPath(source.imagePath)) {
        // The undeveloped mosaic is not the picture: the loupe shows the default development a
        // raw Read gets in the node graph.
        const RawDevelop::Chain chain = RawDevelop::buildHeadlessChain(read, true);
        if (!chain.hasDevelopNodes()) {
            groupNode->destroyNode(true, false);

            return "Cannot develop " + source.imagePath;
        }
        picture = chain.colorCalibration;
    }
    const std::string error = outputThroughDisplayWindow(app, group, picture);
    if (!error.empty()) {
        groupNode->destroyNode(true, false);

        return error + ": " + source.imagePath;
    }
    slot->root = groupNode;
    slot->description = "read:" + source.imagePath;

    return std::string();
}

std::string
PhotoLoupe::buildTake(const Source& source,
                      Slot* slot)
{
    const std::string& file = source.takeFile;
    if (file.empty()) {
        return "The take has no project file beside " + source.imagePath;
    }

    Serialization::ProjectSerialization project;
    try {
        Serialization::ProjectBundleReader reader(file);
        project = reader.readProject();

        std::list<Serialization::NodeSerializationPtr> nodes;
        std::vector<std::pair<std::string, std::string>> viewerInputs;
        for (const Serialization::NodeSerializationPtr& node : project.nodes.nodes) {
            if (node->pluginID == PLUGINID_NATRON_VIEWER) {
                // A Viewer's first input is labelled "1".
                const auto first = node->inputs.find("1");
                if (first != node->inputs.end() && !first->second.empty()) {
                    viewerInputs.push_back(std::make_pair(node->scriptName, first->second));
                }
            } else {
                nodes.push_back(node);
            }
        }

        NodeGroupPtr group;
        NodePtr groupNode = createContainer(&group);
        if (!groupNode) {
            return "Cannot open the take " + file;
        }

        std::map<std::string, bool> moduleUpdatesProcessed;
        NodeCollection::restoreFromSerialization(nodes, group, true, &moduleUpdatesProcessed);

        const NodePtr target = pickOutput(groupNode, group, viewerInputs);
        std::string error;
        if (!target) {
            error = "The take " + file + " has no RenderOutput and its Viewer shows nothing";
        } else {
            error = outputThroughDisplayWindow(_gui->getApp(), group, target);
            if (!error.empty()) {
                error += ": the take " + file;
            }
        }
        if (!error.empty()) {
            groupNode->destroyNode(true, false);

            return error;
        }
        slot->root = groupNode;
        slot->description = "take:" + file + "#" + target->getScriptName_mt_safe();
    } catch (const std::exception& e) {
        return "Cannot open the take " + file + ": " + e.what();
    }

    return std::string();
}

std::string
PhotoLoupe::build(const Source& source,
                  Slot* slot)
{
    slot->source = source;

    return source.isTake ? buildTake(source, slot) : buildRead(source, slot);
}

void
PhotoLoupe::release(Slot* slot,
                    const NodePtr& viewerNode)
{
    if (slot->root) {
        if (viewerNode && viewerNode->isActivated() && slot->viewerInput >= 0 && viewerNode->getInput(slot->viewerInput) == slot->root) {
            // The destroy below waits for the slot's nodes to stop rendering, so the render
            // drawing them is told to stop first rather than run to its end.
            abortViewerRender(viewerNode);
            viewerNode->disconnectInput(slot->viewerInput);
        }
        slot->root->destroyNode(true, false);
    }
    *slot = Slot();
}

void
PhotoLoupe::loanProjectState(const NodePtr& viewerNode)
{
    const ProjectPtr project = _gui->getApp()->getProject();
    _previousAutoFormat = project->isAutoSetProjectFormatEnabled();
    project->setAutoSetProjectFormatEnabled(false);

    // The Viewer's knobs and connections are the user's again at close(); a save in between must not keep
    // the loupe's values, and the auto-set-format flag is not part of the file.
    auto loaned = std::make_shared<LoanedViewerKnobs>();
    loaned->viewer = viewerNode;
    for (const char* name : kLoanedKnobNames) {
        KnobIPtr knob = viewerNode->getKnobByName(name);
        if (!knob) {
            continue;
        }
        Serialization::KnobSerialization data;
        const bool saved = knob->toSerialization(&data);
        loaned->knobs.push_back(std::make_pair(std::string(name), saved ? std::optional<Serialization::KnobSerialization>(data) : std::optional<Serialization::KnobSerialization>()));
    }
    _loaned = loaned;
    project->setSerializationFilter([loaned](Serialization::ProjectSerialization* serialization) {
        const NodePtr viewer = loaned->viewer.lock();
        if (!viewer) {
            return;
        }
        // Looked up at each save: the user may rename the Viewer, or a Group holding it, while the loupe is open.
        const std::string viewerPath = viewer->getFullyQualifiedName();
        for (const Serialization::NodeSerializationPtr& node : serialization->nodes.nodes) {
            if (node) {
                restoreLoanedKnobs(node.get(), node->scriptName, viewerPath, loaned->knobs);
            }
        }
    });
}

void
PhotoLoupe::returnProjectState()
{
    const ProjectPtr project = _gui->getApp()->getProject();
    project->setSerializationFilter(std::function<void(Serialization::ProjectSerialization*)>());
    _loaned.reset();
    project->setAutoSetProjectFormatEnabled(_previousAutoFormat);
}

std::string
PhotoLoupe::show(const std::vector<Source>& sources)
{
    if (sources.empty() || sources.size() > 2) {
        close();

        return std::string();
    }
    // The loupe's own edits to the Viewer and its hidden nodes are not the user's: they must not autosave or mark the project modified.
    const Project::AutoSaveSuppressor suppressAutoSave(_gui->getApp()->getProject());
    ViewerTab* tab = findViewerTab();
    if (!tab || !tab->getInternalNode()) {
        if (_open) {
            NodePtr gone;
            for (Slot& slot : _slots) {
                release(&slot, gone);
            }
            _count = 0;
            _open = false;
            returnProjectState();
        }
        tab = activeOrRecentViewerTab();
        if (!tab || !tab->getInternalNode()) {
            return "No Viewer is open to show the photo in";
        }
    }
    const NodePtr viewerNode = tab->getInternalNode()->getNode();

    if (!_open) {
        _viewerNode = viewerNode;
        tab->getActiveInputs(&_previousA, &_previousB);
        // The tab reads the operator as None while an input is a scene; the knob keeps the user's choice.
        const std::shared_ptr<Knob<int>> operation = std::dynamic_pointer_cast<Knob<int>>(viewerNode->getKnobByName(kViewerParamOperation));
        _previousOperator = operation ? operation->getValue() : static_cast<int>(tab->getCompositingOperator());
        _previousClip = tab->isClippedToProject();
        KnobDouble* wipeCenter = dynamic_cast<KnobDouble*>(viewerNode->getKnobByName(kViewerParamWipeCenter).get());
        KnobDouble* wipeAmount = dynamic_cast<KnobDouble*>(viewerNode->getKnobByName(kViewerParamWipeAmount).get());
        KnobDouble* wipeAngle = dynamic_cast<KnobDouble*>(viewerNode->getKnobByName(kViewerParamWipeAngle).get());
        _hasPreviousWipe = wipeCenter && wipeAmount && wipeAngle;
        if (_hasPreviousWipe) {
            _previousWipeX = wipeCenter->getValue(0);
            _previousWipeY = wipeCenter->getValue(1);
            _previousWipeAmount = wipeAmount->getValue();
            _previousWipeAngle = wipeAngle->getValue();
        }
        loanProjectState(viewerNode);
        tab->setClipToProject(false);
        _open = true;
    }

    std::string firstError;
    const int wanted = static_cast<int>(sources.size());
    for (int i = 0; i < wanted; ++i) {
        Slot& slot = _slots[i];
        if (slot.root && sameSource(slot.source, sources[i])) {
            continue;
        }
        Slot fresh;
        std::string error = build(sources[i], &fresh);
        if (error.empty()) {
            int input = slot.viewerInput;
            if (input < 0) {
                input = freeViewerInput(viewerNode, _slots[1 - i].viewerInput);
            }
            if (input < 0) {
                fresh.root->destroyNode(true, false);
                error = "Every input of the Viewer is in use";
            } else {
                release(&slot, viewerNode);
                if (!viewerNode->connectInput(fresh.root, input)) {
                    fresh.root->destroyNode(true, false);
                    error = "Cannot connect the photo to the Viewer";
                } else {
                    fresh.viewerInput = input;
                    slot = fresh;
                }
            }
        }
        if (!error.empty() && firstError.empty()) {
            firstError = error;
        }
    }
    for (int i = wanted; i < 2; ++i) {
        release(&_slots[i], viewerNode);
    }

    _count = 0;
    while (_count < wanted && _slots[_count].root) {
        ++_count;
    }
    if (_count == 0) {
        close();

        return firstError;
    }

    tab->setInputA(_slots[0].viewerInput);
    if (_count == 2) {
        tab->setInputB(_slots[1].viewerInput);
        tab->setCompositingOperator(eViewerCompositingOperatorWipeUnder);
        // The wipe handle starts at the centre of the project's format, which the pictures need not touch:
        // put it in the middle of both, upright, with B fully shown past the line.
        RectD rodA, rodB;
        if (rodOf(_gui, _slots[0].root, &rodA) && rodOf(_gui, _slots[1].root, &rodB)) {
            rodA.merge(rodB);
            tab->setWipeControls(QPointF((rodA.x1 + rodA.x2) / 2., (rodA.y1 + rodA.y2) / 2.), 1., 0.);
        }
    } else {
        // B is left as the user had it; with no wipe it is not drawn.
        tab->setCompositingOperator(eViewerCompositingOperatorNone);
    }
    TabWidget* viewerPane = tab->getParentPane();
    PhotoLibraryPanel* library = _gui->getPhotoLibraryPanel();
    if (viewerPane && (!library || library->getParentPane() != viewerPane)) {
        viewerPane->setCurrentWidget(tab);
    }
    tab->getInternalNode()->renderCurrentFrame(true);

    return firstError;
}

void
PhotoLoupe::close(bool rerender)
{
    if (!_open) {
        return;
    }
    const Project::AutoSaveSuppressor suppressAutoSave(_gui->getApp()->getProject());
    // An autosave already running is not stopped by the suppressor, so the filter stays until every
    // loaned knob holds the user's value again.
    struct ProjectStateReturn {
        PhotoLoupe* loupe;
        ~ProjectStateReturn() { loupe->returnProjectState(); }
    } projectStateReturn { this };
    const NodePtr viewerNode = _viewerNode.lock();
    ViewerTab* tab = findViewerTab();
    _open = false;
    for (Slot& slot : _slots) {
        release(&slot, viewerNode);
    }
    _count = 0;

    if (!tab) {
        return;
    }
    tab->setClipToProject(_previousClip);
    tab->setInputA(_previousA);
    tab->setInputB(_previousB);
    if (_hasPreviousWipe) {
        tab->setWipeControls(QPointF(_previousWipeX, _previousWipeY), _previousWipeAmount, _previousWipeAngle);
    }
    tab->setCompositingOperator(static_cast<ViewerCompositingOperatorEnum>(_previousOperator));
    if (rerender && tab->getInternalNode()) {
        tab->getInternalNode()->renderCurrentFrame(true);
    }
}

NATRON_NAMESPACE_EXIT
