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

#ifndef GUIAPPINSTANCE_H
#define GUIAPPINSTANCE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>

#include <QPointer>

#include "Engine/AppInstance.h"
#include "Engine/ViewIdx.h"

#include "Gui/GuiFwd.h"

class QDrag;

NATRON_NAMESPACE_ENTER

/**
 * @brief This little struct contains what enables file dialogs to show previews.
 * It is shared by all dialogs so that we don't have to recreate the nodes everytimes
 **/
class FileDialogPreviewProvider
{
public:
    // A project reset destroys the viewer node; the tab then lingers until its deferred deletion.
    QPointer<ViewerTab> viewerUI;
    NodePtr viewerNodeInternal;
    NodeGuiPtr viewerNode;
    std::map<std::string, NodePtr> readerNodes; // by plugin ID

    FileDialogPreviewProvider()
        : viewerUI()
        , viewerNodeInternal()
        , viewerNode()
        , readerNodes()
    {}

    /// The preview viewer's effect, or null when no preview viewer exists or its node was destroyed.
    ViewerInstance* getLiveViewer() const;
};


struct GuiAppInstancePrivate;
class GuiAppInstance
    : public AppInstance
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    GuiAppInstance(int appID);

    virtual ~GuiAppInstance();

    void resetPreviewProvider();

    virtual bool isBackground() const OVERRIDE FINAL { return false; }

private:


    void deletePreviewProvider();


    /** @brief Attempts to find an untitled autosave. If found one, prompts the user
     * whether he/she wants to load it. If something was loaded this function
     * returns true,otherwise false.
     **/
    bool findAndTryLoadUntitledAutoSave() WARN_UNUSED_RETURN;

public:

    virtual void aboutToQuit() OVERRIDE FINAL;

private:

    virtual void loadInternal(const CLArgs& cl, bool makeEmptyInstance) OVERRIDE FINAL;

public:


    Gui* getGui() const WARN_UNUSED_RETURN;


    //////////
    virtual bool shouldRefreshPreview() const OVERRIDE FINAL;
    virtual void errorDialog(const std::string & title, const std::string & message, bool useHtml) const OVERRIDE FINAL;
    virtual void errorDialog(const std::string & title, const std::string & message, bool* stopAsking, bool useHtml) const OVERRIDE FINAL;
    virtual void warningDialog(const std::string & title, const std::string & message, bool useHtml) const OVERRIDE FINAL;
    virtual void warningDialog(const std::string & title, const std::string & message, bool* stopAsking, bool useHtml) const OVERRIDE FINAL;
    virtual void informationDialog(const std::string & title, const std::string & message, bool useHtml) const OVERRIDE FINAL;
    virtual void informationDialog(const std::string & title, const std::string & message, bool* stopAsking, bool useHtml) const OVERRIDE FINAL;
    virtual Natron::StandardButtonEnum questionDialog(const std::string & title,
                                              const std::string & message,
                                              bool useHtml,
                                              Natron::StandardButtons buttons = Natron::StandardButtons(Natron::StandardButtonEnum::eStandardButtonYes | Natron::StandardButtonEnum::eStandardButtonNo),
                                              Natron::StandardButtonEnum defaultButton = Natron::StandardButtonEnum::eStandardButtonNoButton) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual Natron::StandardButtonEnum questionDialog(const std::string & title,
                                              const std::string & message,
                                              bool useHtml,
                                              Natron::StandardButtons buttons,
                                              Natron::StandardButtonEnum defaultButton,
                                              bool* stopAsking) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onProjectNodesRestored() OVERRIDE FINAL;
    virtual void aboutToDestroyProjectNodes() OVERRIDE FINAL;
    virtual void notifyRenderStarted(const QString & sequenceName,
                                     int firstFrame, int lastFrame,
                                     int frameStep, bool canPause,
                                     OutputEffectInstance* writer,
                                     const ProcessHandlerPtr & process) OVERRIDE FINAL;
    virtual void notifyRenderRestarted( OutputEffectInstance* writer,
                                        const ProcessHandlerPtr & process) OVERRIDE FINAL;
    virtual void renderForeground(const std::list<RenderWork>& writers) OVERRIDE FINAL;
    virtual void setupViewersForViews(const std::vector<std::string>& viewNames) OVERRIDE FINAL;

    void setViewersCurrentView(ViewIdx view);

    void setUndoRedoStackLimit(int limit);

    bool isClosing() const;

    virtual bool isGuiFrozen() const OVERRIDE FINAL;
    virtual bool isShowingDialog() const OVERRIDE FINAL;
    virtual void progressStart(const NodePtr& node, const std::string &message, const std::string &messageid, bool canCancel = true) OVERRIDE FINAL;
    virtual void progressEnd(const NodePtr& node) OVERRIDE FINAL;
    virtual bool progressUpdate(const NodePtr& node, double t) OVERRIDE FINAL;
    virtual std::shared_ptr<void> showProgressModal(const NodePtr& node, const std::string& title, const std::function<void()>& onCancel) OVERRIDE FINAL;
    virtual void onMaxPanelsOpenedChanged(int maxPanels) OVERRIDE FINAL;
    virtual void onRenderQueuingChanged(bool queueingEnabled) OVERRIDE FINAL;
    virtual void connectViewersToViewerCache() OVERRIDE FINAL;
    virtual void disconnectViewersFromViewerCache() OVERRIDE FINAL;
    FileDialogPreviewProviderPtr getPreviewProvider() const;
    virtual std::string openImageFileDialog(std::optional<std::pair<int, int>>* frameRange = nullptr) OVERRIDE FINAL;
    virtual std::string saveImageFileDialog() OVERRIDE FINAL;
    virtual int chooseItemDialog(const std::string& title, const std::string& label, const std::vector<std::string>& items) OVERRIDE FINAL;
    virtual void clearViewersLastRenderedTexture() OVERRIDE FINAL;
    virtual void appendToScriptEditor(const std::string& str) OVERRIDE FINAL;
    virtual void printAutoDeclaredVariable(const std::string& str) OVERRIDE FINAL;
    virtual void setLastViewerUsingTimeline(const NodePtr& node) OVERRIDE FINAL;
    virtual ViewerInstance* getLastViewerUsingTimeline() const OVERRIDE FINAL;
    virtual NodePtr getActiveViewerNode() const OVERRIDE FINAL;
    virtual std::list<NodePtr> getViewerNodesByRecentActivity() const OVERRIDE FINAL;

    void discardLastViewerUsingTimeline();


    virtual void declareCurrentAppVariable_Python() OVERRIDE;
    virtual void createLoadProjectSplashScreen(const QString& projectFile) OVERRIDE FINAL;
    virtual void updateProjectLoadStatus(const QString& str) OVERRIDE FINAL;
    virtual void closeLoadProjectSplashScreen() OVERRIDE FINAL;
    virtual void showStatusMessage(const QString& message) OVERRIDE FINAL;
    virtual void runTemplateNodeAction(const NodePtr& templateNode,
                                       const std::string& templateKey,
                                       TemplateNodeActionEnum action) OVERRIDE FINAL;
    virtual bool runTemplateEdit(const QString& text,
                                 const std::function<bool(TemplateEdit*)>& edit) OVERRIDE FINAL;
    virtual void setNodeGraphSelection(const NodesList& nodes) OVERRIDE FINAL;
    virtual void renderAllViewers(bool canAbort) OVERRIDE FINAL;
    virtual void refreshAllPreviews() OVERRIDE FINAL;
    virtual void abortAllViewers() OVERRIDE FINAL;
    virtual void queueRedrawForAllViewers() OVERRIDE FINAL;

    int getOverlayRedrawRequestsCount() const;

    void clearOverlayRedrawRequests();

    void setKnobDnDData(QDrag* drag, const KnobIPtr& knob, int dimension);
    void getKnobDnDData(QDrag** drag,  KnobIPtr* knob, int* dimension) const;

public Q_SLOTS:


    void reloadStylesheet();

    virtual void redrawAllViewers() OVERRIDE FINAL;

    void projectFormatChanged(const Format& f);

    virtual bool isDraftRenderEnabled() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setDraftRenderEnabled(bool b) OVERRIDE FINAL;
    virtual bool isRenderStatsActionChecked() const OVERRIDE FINAL;
    virtual bool save(const std::string& filename) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool saveAs(const std::string& filename) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual AppInstancePtr loadProject(const std::string& filename) OVERRIDE FINAL WARN_UNUSED_RETURN;

    ///Close the current project but keep the window
    virtual bool resetProject()  OVERRIDE FINAL;

    virtual bool resetProjectKeepingLayout() OVERRIDE FINAL;

    ///Reset + close window, quit if last window
    virtual bool closeProject()  OVERRIDE FINAL;

    ///Opens a new window
    virtual AppInstancePtr newProject()  OVERRIDE FINAL;

    void handleFileOpenEvent(const std::string& filename);

    virtual void goToPreviousKeyframe() OVERRIDE FINAL;
    virtual void goToNextKeyframe() OVERRIDE FINAL;

Q_SIGNALS:

    void keyframeIndicatorsChanged();

    /**
     * @brief Emitted once per event-loop turn after onPanelForegroundChanged(), for the panels that
     * publish their own markers to re-check whether they may show them.
     **/
    void panelForegroundChanged();

    /// What getDrivenFrames() gives has changed.
    void drivenFramesChanged();

    /// Emitted once per event-loop turn after curve-network exports or knob drivers change.
    void curveNetDrivesChanged();

public:

    virtual void* getOfxHostOSHandle() const OVERRIDE FINAL;


    ///Rotopaint related
    virtual void updateLastPaintStrokeData(int newAge,
                                           const std::list<std::pair<Point, double> >& points,
                                           const RectD& lastPointsBbox,
                                           int strokeIndex) OVERRIDE FINAL;
    virtual void getLastPaintStrokePoints(std::list<std::list<std::pair<Point, double> > >* strokes, int* strokeIndex) const OVERRIDE FINAL;
    virtual void getRenderStrokeData(RectD* lastStrokeMovementBbox, std::list<std::pair<Point, double> >* lastStrokeMovementPoints,
                                     double *distNextIn, ImagePtr* strokeImage) const OVERRIDE FINAL;
    virtual int getStrokeLastIndex() const OVERRIDE FINAL;
    virtual void getStrokeAndMultiStrokeIndex(RotoStrokeItemPtr* stroke, int* strokeIndex) const OVERRIDE FINAL;
    virtual void updateStrokeImage(const ImagePtr& image, double distNextOut, bool setDistNextOut) OVERRIDE FINAL;
    virtual RectD getLastPaintStrokeBbox() const OVERRIDE FINAL;
    virtual RectD getPaintStrokeWholeBbox() const OVERRIDE FINAL;
    virtual void setUserIsPainting(const NodePtr& rotopaintNode,
                                   const RotoStrokeItemPtr& stroke,
                                   bool isPainting) OVERRIDE FINAL;
    virtual void getActiveRotoDrawingStroke(NodePtr* node,
                                            RotoStrokeItemPtr* stroke,
                                            bool* isPainting) const OVERRIDE FINAL;
    virtual void reloadScriptEditorFonts() OVERRIDE FINAL;
    ///////////////// OVERRIDDEN FROM TIMELINEKEYFRAMES
    virtual void removeAllKeyframesIndicators() OVERRIDE FINAL;
    virtual void addKeyframeIndicator(SequenceTime time) OVERRIDE FINAL;
    virtual void addMultipleKeyframeIndicatorsAdded(const std::list<SequenceTime> & keys, bool emitSignal) OVERRIDE FINAL;
    virtual void removeKeyFrameIndicator(SequenceTime time) OVERRIDE FINAL;
    virtual void removeMultipleKeyframeIndicator(const std::list<SequenceTime> & keys, bool emitSignal) OVERRIDE FINAL;
    virtual void addNodesKeyframesToTimeline(const std::list<Node*> & nodes) OVERRIDE FINAL;
    virtual void addNodeKeyframesToTimeline(Node* node) OVERRIDE FINAL;
    virtual void removeNodesKeyframesFromTimeline(const std::list<Node*> & nodes) OVERRIDE FINAL;
    virtual void removeNodeKeyframesFromTimeline(Node* node) OVERRIDE FINAL;
    virtual void setNodeShownOnTimeline(const NodePtr& node, bool shown) OVERRIDE FINAL;
    virtual void invalidateNodeKeyframeIndicators() OVERRIDE FINAL;

    /**
     * @brief Called when a panel opens, closes, is minimised, expanded, floated, reordered in its
     * properties bin or switches page: node markers are rebuilt from the panels now in the
     * foreground, and panelForegroundChanged() follows.
     **/
    void onPanelForegroundChanged();
    virtual void setPanelKeyframeIndicators(const void* owner, const std::vector<SequenceTime>& keys) OVERRIDE FINAL;
    virtual void clearPanelKeyframeIndicators(const void* owner) OVERRIDE FINAL;

    /**
     * @brief Sets owner's frame spans, first to last, that the timeline marks as driven by a curve
     * network; an unbounded span has infinite ends. Replaces what owner gave before.
     **/
    void setPanelDrivenFrames(const void* owner, const std::vector<std::pair<double, double>>& spans);
    void clearPanelDrivenFrames(const void* owner);

    /// Every panel's spans together.
    std::vector<std::pair<double, double>> getDrivenFrames() const;
    virtual void getKeyframes(std::list<SequenceTime>* keys) const OVERRIDE FINAL;
    virtual void removeAllUserKeyframesIndicators() OVERRIDE FINAL;
    virtual void addUserKeyframeIndicator(SequenceTime time) OVERRIDE FINAL;
    virtual void addUserMultipleKeyframeIndicatorsAdded(const std::list<SequenceTime> & keys, bool emitSignal) OVERRIDE FINAL;
    virtual void removeUserKeyFrameIndicator(SequenceTime time) OVERRIDE FINAL;
    virtual void removeUserMultipleKeyframeIndicator(const std::list<SequenceTime> & keys, bool emitSignal) OVERRIDE FINAL;
    virtual void getUserKeyframes(std::list<SequenceTime>* keys) const OVERRIDE FINAL;
    ///////////////// END OVERRIDDEN FROM TIMELINEKEYFRAMES

private:
    virtual void onGroupCreationFinished(const NodePtr& node, const Serialization::NodeSerializationPtr& serialization, bool autoConnect) OVERRIDE FINAL;
    virtual void onNetworkBuilderPopulated(const NodePtr& node, const Serialization::NodeSerializationPtr& serialization, bool autoConnect) OVERRIDE FINAL;
    virtual void createNodeGui(const NodePtr &node,
                               const NodePtr&  parentMultiInstance,
                               const CreateNodeArgs& args) OVERRIDE FINAL;

    // Shows the application-modal progress dialog whenever `node`'s tracker tracks, if it has one.
    void followTrackingInModal(const NodePtr& node);

    // Makes a node the user made a member of the template its selection lies wholly inside, or
    // else of the template whose hull its centre landed in.
    void joinTemplate(const NodePtr& node, const NodeGuiPtr& nodeGui, NodeGraph* graph, const NodesGuiList& selectedNodes);

    bool joinSelectedTemplate(const NodePtr& node, const NodesList& graphNodes, const NodesGuiList& selectedNodes);

    // Rebuilds, the next time the event loop runs, the link lines of the nodes with knobs that a
    // Curve Network export drives or drove.
    void scheduleCurveExportLinesRefresh();

    std::unique_ptr<GuiAppInstancePrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // GUIAPPINSTANCE_H
