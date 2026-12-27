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

#ifndef GUIAPPWRAPPER_H
#define GUIAPPWRAPPER_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/PyAppInstance.h"
#include "Engine/PyParameter.h" // ColorTuple
#include "Engine/RectD.h"
#include "Engine/ViewIdx.h"

#include "Gui/GuiAppInstance.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER;
NATRON_PYTHON_NAMESPACE_ENTER;

class PyViewer
{
    NodeWPtr _node;
    ViewerTab* _viewer;

public:

    PyViewer(const NodePtr& node);

    ~PyViewer();


    NodePtr getInternalNode() const
    {
        return _node.lock();
    }

    void seek(int frame);

    int getCurrentFrame();

    void startForward();

    void startBackward();

    void pause();

    void redraw();

    void renderCurrentFrame(bool useCache = true);

    void setFrameRange(int firstFrame, int lastFrame);

    void getFrameRange(int* firstFrame, int* lastFrame) const;

    void setPlaybackMode(Natron::PlaybackModeEnum mode);

    Natron::PlaybackModeEnum getPlaybackMode() const;

    Natron::ViewerCompositingOperatorEnum getCompositingOperator() const;

    void setCompositingOperator(Natron::ViewerCompositingOperatorEnum op);

    int getAInput() const;

    void setAInput(int index);

    int getBInput() const;

    void setBInput(int index);

    void setChannels(Natron::DisplayChannelsEnum channels);

    Natron::DisplayChannelsEnum getChannels() const;

    void setProxyModeEnabled(bool enabled);

    bool isProxyModeEnabled() const;

    void setProxyIndex(int index);

    int getProxyIndex() const;

    /* Python API: do not use ViewIdx */
    void setCurrentView(int index);

    /* Python API: do not use ViewIdx */
    int getCurrentView() const;

    // Whether every overlay mapped through warps that would take a press has its pen map prepared
    // for the current state at the current frame and view; true when no overlay is mapped through
    // warps. The call starts preparing the maps that are not. Readiness is per warp chain, not
    // per point: a press at a point whose part of the map still waits on an image can be held
    // while this is true. While false, a press is held only when no map prepared earlier for the
    // same warps, frame and view can stand in: see getLastOverlayPressPath().
    bool isOverlayPenMapReady() const;

    // Whether a press waits for its overlay's pen map before it is replayed.
    bool hasHeldOverlayPress() const;

    // How the last press on the viewer reached its overlays: "held" when it waited for a pen map
    // (hasHeldOverlayPress() is then true until it is replayed or dropped, and "held" remains
    // after either), "current" or "earlier" when an overlay took it through the pen map for the
    // current state or one prepared earlier for the same warps, frame and view, "direct" when an
    // overlay took it without warps, "none" when no overlay took it or the viewer handled it
    // before the overlays.
    QString getLastOverlayPressPath() const;
};

class GuiApp
    : public App
{
    Q_DECLARE_TR_FUNCTIONS(GuiApp)

private:
    GuiAppInstanceWPtr _app;

public:

    GuiApp(const GuiAppInstancePtr& app);

    virtual ~GuiApp();

    GuiAppInstancePtr getInternalGuiApp() const
    {
        return _app.lock();
    }

    Gui* getGui() const;
    PyModalDialog* createModalDialog();
    PyTabWidget* getTabWidget(const QString& name) const;
    PyTabWidget* getActiveTabWidget() const;

    bool moveTab(const QString& scriptName, PyTabWidget* pane);

    void registerPythonPanel(PyPanel* panel, const QString& pythonFunction);
    void unregisterPythonPanel(PyPanel* panel);

    QString getFilenameDialog( const QStringList& filters, const QString& location = QString() ) const;

    QString getSequenceDialog( const QStringList& filters, const QString& location = QString() ) const;

    QString getDirectoryDialog( const QString& location = QString() ) const;

    QString saveFilenameDialog( const QStringList& filters, const QString& location = QString() ) const;

    QString saveSequenceDialog( const QStringList& filters, const QString& location = QString() ) const;

    ColorTuple getRGBColorDialog() const;

    /**
     * @brief Creates a node as the node graph's own creation does: it connects to the selected node
     * following the connection preferences, is placed below it or at the creation context's position,
     * opens its panel and is one undo step. Without a group, the node goes in the graph the creation
     * context names, else in the last selected graph. createNode() stays the raw script creation.
     **/
    Effect* createNodeInGraph(const QString& pluginID,
                              int majorVersion = -1,
                              Group* group = 0,
                              const NodeCreationPropertyMap& props = NodeCreationPropertyMap()) const;

    std::list<Effect*> getSelectedNodes(Group* group = 0) const;

    void selectNode(Effect* effect, bool clearPreviousSelection);
    void setSelection(const std::list<Effect*>& nodes);
    void selectAllNodes(Group* group = 0);
    void copySelectedNodes(Group* group = 0);
    void pasteNodes(Group* group = 0);
    void deselectNode(Effect* effect);
    void clearSelection(Group* group = 0);

    PyViewer* getViewer(const QString& scriptName) const;
    PyViewer* getActiveViewer() const;
    PyPanel* getUserPanel(const QString& scriptName) const;

    void renderBlocking(Effect* writeNode, int firstFrame, int lastFrame, int frameStep = 1);
    void renderBlocking(const std::list<Effect*>& effects, const std::list<int>& firstFrames, const std::list<int>& lastFrames, const std::list<int>& frameSteps);

    /**
     * @brief Triggers an action chosen in the tab menu. Nodes it creates with no group go into the graph
     * the menu was opened over, and the first one with no position lands at the cursor. None, sent
     * when the menu closes with no choice, ends a filtered launch without creating anything.
     **/
    void triggerTabMenuAction(QAction* action);

    /**
     * @brief Imports the template file at filePath into the graph last worked in, as one undo step,
     * the way File > Import Template does. Returns the new import's key, or an empty string when
     * nothing was imported; the reason, or the problems of an import that was only partly made, go
     * to the script editor. App.importTemplate() is the scripting variant, which returns the
     * created nodes.
     **/
    QString importTemplateAsUndoStep(const QString& filePath);

    /**
     * @brief Merges a version of the template import templateKey into the project as one undo
     * step: the file at filePath, or the one the import recorded when filePath is empty. Returns
     * the status: "updated", "upToDate", "lowMatch" when too few of the base's nodes are in the
     * file, or "templateMismatch" when the file's template ID is not the import's and
     * allowMismatch is not set; nothing is merged for the last two. Raises RuntimeError when the
     * merge failed.
     **/
    QString updateFromTemplate(const QString& templateKey, const QString& filePath = QString(), bool allowMismatch = false);

    // updateFromTemplate() reporting a failure in error, with an empty status, instead of raising it.
    QString updateFromTemplateChecked(const QString& templateKey, const QString& filePath, bool allowMismatch, QString* error);

    /**
     * @brief Shows what merging a version of the template import templateKey into the project
     * would change, as the node graph's comparison, the way the Update actions do: the file at
     * filePath, or the one the import recorded when filePath is empty. Returns "updated" when the
     * update is pending for applyTemplateUpdate(), "upToDate" when it changed nothing and was made
     * at once, "lowMatch" or "templateMismatch" as updateFromTemplate() does, or "error" with the
     * reason in the script editor.
     **/
    QString previewTemplateUpdate(const QString& templateKey, const QString& filePath = QString(), bool allowMismatch = false);

    /**
     * @brief Makes the pending update as one undo step and shows its change report, as Apply
     * Update on the merge bar does. False when no update is pending.
     **/
    bool applyTemplateUpdate();
    bool hasPendingTemplateUpdate() const;

    // The report of the last update applied, and the file next to the project it was appended
    // to, empty when the project was never saved.
    QString getTemplateUpdateReport() const;
    QString getTemplateUpdateReportPath() const;

    // Whether effect's node shows the badge of a node with unresolved merge conflicts.
    bool isMergeConflictBadgeShown(Effect* effect) const;

    // Whether effect's node shows the chain-link badge of a Linked Node.
    bool isLinkedNodeBadgeShown(Effect* effect) const;

    // Whether effect's node shows the change badge of a node the comparison marks.
    bool isChangeMarkerShown(Effect* effect) const;

    /**
     * @brief Shows over the node graphs how the project differs from the project file at filePath,
     * or from the stored base of the template import templateKey. False when it could not be read,
     * with the reason in the script editor.
     **/
    bool compareWithFile(const QString& filePath);
    bool compareWithTemplateBase(const QString& templateKey);

    void clearGraphComparison();

    // "added", "changed", "removed" for a node an update preview would remove, "local"
    // for one whose own edits it keeps, or an empty string when the comparison does not mark
    // effect's node.
    QString getDiffTint(Effect* effect) const;

    // The removed nodes the comparison draws in group's node graph, the top level's by default.
    int getDiffGhostCount(Group* group = 0) const;

    // The ghost at index in group's node graph, in the coordinates of node positions, or an empty
    // rectangle past the last.
    RectD getDiffGhostRect(int index, Group* group = 0) const;

    // The change badge of the ghost at index, in the same coordinates as getDiffGhostRect().
    RectD getDiffGhostBadgeRect(int index, Group* group = 0) const;

    /**
     * @brief Brings back the removed nodes the comparison draws as ghosts named in nodeNames (script
     * names or node IDs), or the selected ghosts when it is empty, as one undo step on each graph
     * that draws them. splice is "ask" (the default; inputs rewired since become splice choices
     * among the merge conflicts), "keepMine" or "everywhere". False when none of them can be
     * restored; raises RuntimeError when no ghost is named or selected or the restore fails.
     **/
    bool restoreFromComparison(const QStringList& nodeNames = QStringList(), const QString& splice = QString());

    /**
     * @brief Revert Local Changes, Take and Remove on the nodes of effects, each one undo step on
     * each graph holding them. False when none of the nodes has that pick; raises RuntimeError
     * when the pick fails.
     **/
    bool revertFromComparison(const std::list<Effect*>& effects);
    bool takeKnobFromComparison(Effect* effect, const QString& knobName);
    bool removeAddedFromComparison(const std::list<Effect*>& effects);

    // The picks above, reporting a failure in error instead of raising it.
    bool restoreFromComparisonChecked(const QStringList& nodeNames, const QString& splice, QString* error);
    bool revertFromComparisonChecked(const std::list<Effect*>& effects, QString* error);
    bool takeKnobFromComparisonChecked(Effect* effect, const QString& knobName, QString* error);
    bool removeAddedFromComparisonChecked(const std::list<Effect*>& effects, QString* error);

    // Selects the ghosts named in nodeNames (script names or node IDs) in their graphs, and no other.
    void selectComparisonGhosts(const QStringList& nodeNames);

    /**
     * @brief The removed nodes the comparison draws as ghosts, as a list of dicts: "name" (the
     * script name the node had), "nodeId", "group" (the fully qualified name of the group whose
     * graph draws it, empty for the top level), "selected", "kept" (a local deletion an update
     * preview keeps) and "leftOut" (a node the update adds that the user chose to leave out).
     **/
    PyObject* getComparisonGhosts() const;

    // Opens the merge popover of effect's node; false when it has no conflict or comparison change.
    bool openMergePopover(Effect* effect);
    bool isMergePopoverOpen() const;

    /**
     * @brief The rows the open merge popover shows: its heading (the node's script name, or Project)
     * and each conflict and change as "label | ours | theirs", without the column headings and
     * buttons; empty when no popover is open.
     **/
    QStringList getMergePopoverRows() const;

    // What the merge bar of group's node graph, the top level's by default, shows: "comparison",
    // "conflicts" or "none".
    QString mergeBarMode(Group* group = 0) const;

    // As one undo step on the graph last worked in.
    virtual bool resolveMergeConflict(int index, const QString& choice) OVERRIDE;

    /**
     * @brief Sets what the left toolbar's buttons offer and saves it in the settings: "universal",
     * one button per node category, or "usd" or "geometry", one button per submenu of that
     * category. Raises ValueError on any other name.
     **/
    void setToolbarMode(const QString& mode);

    QString getToolbarMode() const;
};

NATRON_PYTHON_NAMESPACE_EXIT;
NATRON_NAMESPACE_EXIT;

#endif // GUIAPPWRAPPER_H
