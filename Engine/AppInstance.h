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

#ifndef APPINSTANCE_H
#define APPINSTANCE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef> // for NULL
#include <functional>
#include <limits>
#include <list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QMutex>
#include <QObject> // for Q_OBJECT, Q_SIGNALS, Q_SLOTS
#include <QtCore/QStringList>
#include <QtGlobal> // for Q_UNUSED

#include "Global/GlobalDefines.h"
#include "Engine/RectD.h"
#include "Engine/TimeLineKeyFrames.h"
#include "Engine/EngineFwd.h"

#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER

struct AppInstancePrivate;
class CurveNetCookScheduler;
class CurveNetKnobDrivers;
class CurveNetReadPins;
class CurveNetExports;
struct TakeName;
struct TemplateEdit;
class PhotoCatalog;
class SessionClient;
class SessionHost;
class SessionPresence;

/**
 * @brief The Natron build that saved the project being loaded, -1 and empty strings for what
 * the file does not say.
 **/
class ProjectBeingLoadedInfo {
public:
    int vMajor, vMinor, vRev;
    std::string gitBranch, gitCommit;
    std::string osStr;
    int bits;

    ProjectBeingLoadedInfo()
        : vMajor(-1)
        , vMinor(-1)
        , vRev(-1)
        , gitBranch()
        , gitCommit()
        , osStr()
        , bits(-1)
    {
    }
};

class FlagSetter
{
    bool* p;
    QMutex* lock;

public:

    FlagSetter(bool initialValue,
               bool* p);

    FlagSetter(bool initialValue,
               bool* p,
               QMutex* mutex);

    ~FlagSetter();
};

class FlagIncrementer
{
    int* p;
    QMutex* lock;

public:

    FlagIncrementer(int* p);

    FlagIncrementer(int* p,
                    QMutex* mutex);

    ~FlagIncrementer();
};

enum CreateNodeStatusEnum {
    eCreateNodeStatusCreated,
    eCreateNodeStatusPluginNotFound,
    eCreateNodeStatusFailed,
    eCreateNodeStatusRefused
};

// How AppInstance::startWritersRendering runs its renders. A background (no GUI) app has no event
// loop to return to, so it runs every mode as eRenderModeBlocking.
enum RenderModeEnum {
    // In this process, returning at once; the caller keeps the user from editing while it runs.
    eRenderModeForeground,
    // In a separate process, rendering the project as saved when the render is started.
    eRenderModeBackground,
    // In this process, returning once every render has finished.
    eRenderModeBlocking
};

class UndoRecorderI;

class AppInstance
    : public QObject
    , public std::enable_shared_from_this<AppInstance>
    , public TimeLineKeyFrames
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    // TODO: enable_shared_from_this
    // constructors should be privatized in any class that derives from std::enable_shared_from_this<>

    AppInstance(int appID);

public:

    virtual ~AppInstance();

    virtual void aboutToQuit();
    virtual bool isBackground() const { return true; }


    struct RenderWork
    {
        OutputEffectInstance* writer;
        int firstFrame;
        int lastFrame;
        int frameStep;
        bool useRenderStats;
        bool isRestart;

        RenderWork()
            : writer(0)
            , firstFrame(0)
            , lastFrame(0)
            , frameStep(0)
            , useRenderStats(false)
            , isRestart(false)
        {
        }

        RenderWork(OutputEffectInstance* writer,
                   int firstFrame,
                   int lastFrame,
                   int frameStep,
                   bool useRenderStats)
            : writer(writer)
            , firstFrame(firstFrame)
            , lastFrame(lastFrame)
            , frameStep(frameStep)
            , useRenderStats(useRenderStats)
            , isRestart(false)
        {
        }
    };

    void load(const CLArgs& cl, bool makeEmptyInstance);

protected:

    AppInstance(const AppInstance&) = delete;

    AppInstance& operator=(const AppInstance&) = delete;

    virtual void loadInternal(const CLArgs& cl, bool makeEmptyInstance);

    void executeCommandLinePythonCommands(const CLArgs& args);

public:

    int getAppID() const;

    void exportDocs(const QString path);

    /** @brief Create a new node  in the node graph.
    **/
    NodePtr createNode(CreateNodeArgs & args);

    /**
     * @brief Creates a node from the serialization in args. When its plug-in is not installed or
     * cannot be instantiated, creates a MissingPluginNode holding that serialization instead, so
     * that saving writes the node back unchanged. The serialization's children are never created
     * for a placeholder. args is modified to name the plug-in that was used.
     **/
    NodePtr createNodeOrMissingPluginPlaceholder(CreateNodeArgs& args, bool* isPlaceholder);

    NodePtr createMissingPluginPlaceholder(CreateNodeArgs& args);

    /**
     * @brief Until cleared, a node created in the project with no collection goes into the given one, and
     * the first node created there with no position lands at (x, y). Nodes created out of the project, without
     * a GUI or from a serialization are left alone. A null collection clears the context.
     **/
    void setNodeCreationContext(const NodeCollectionPtr& collection, double x, double y);

    void clearNodeCreationContext();

    struct NodeCreationContext {
        NodeCollectionWPtr collection;
        double x = 0;
        double y = 0;
        bool positionPending = false;
    };

    /**
     * @brief The whole context, including whether its position has been used, so that a caller
     * that sets a context of its own can put the previous one back with restoreNodeCreationContext().
     **/
    NodeCreationContext getNodeCreationContext() const;

    void restoreNodeCreationContext(const NodeCreationContext& context);

    /**
     * @brief The collection set by setNodeCreationContext(), or null when no context is set.
     **/
    NodeCollectionPtr getNodeCreationContextCollection() const;

    NodePtr createReader(const std::string& filename,
                         CreateNodeArgs& args);


    NodePtr createWriter(const std::string& filename,
                         CreateNodeArgs& args,
                         int firstFrame = std::numeric_limits<int>::min(), int lastFrame = std::numeric_limits<int>::max());

    /**
     * @brief Creates a Write with no file set whose input is connected to source, as Render Selected
     * makes for a node that is not a writer. Returns null if the Write could not be created.
     **/
    NodePtr createWriterFor(const NodePtr& source,
                            CreateNodeArgs& args);

    NodePtr getNodeByFullySpecifiedName(const std::string & name) const;

    ProjectPtr getProject() const;
    TimeLinePtr getTimeLine() const;

    /*true if the user is NOT scrubbing the timeline*/
    virtual bool shouldRefreshPreview() const
    {
        return false;
    }

    virtual void connectViewersToViewerCache()
    {
    }

    virtual void disconnectViewersFromViewerCache()
    {
    }

    virtual void errorDialog(const std::string & title, const std::string & message, bool useHtml) const;
    virtual void errorDialog(const std::string & title, const std::string & message, bool* stopAsking, bool useHtml) const;
    virtual void warningDialog(const std::string & title, const std::string & message, bool useHtml) const;
    virtual void warningDialog(const std::string & title, const std::string & message, bool* stopAsking, bool useHtml) const;
    virtual void informationDialog(const std::string & title, const std::string & message, bool useHtml) const;
    virtual void informationDialog(const std::string & title, const std::string & message, bool* stopAsking, bool useHtml) const;
    virtual Natron::StandardButtonEnum questionDialog(const std::string & title,
                                              const std::string & message,
                                              bool useHtml,
                                              Natron::StandardButtons buttons =
                                                  Natron::StandardButtons(Natron::StandardButtonEnum::eStandardButtonYes | Natron::StandardButtonEnum::eStandardButtonNo),
                                              Natron::StandardButtonEnum defaultButton = Natron::StandardButtonEnum::eStandardButtonNoButton) const WARN_UNUSED_RETURN;

    /**
     * @brief Asks a question to the user and returns the reply.
     * @param stopAsking Set to true if the user do not want Natron to ask the question again.
     **/
    virtual Natron::StandardButtonEnum questionDialog(const std::string & /*title*/,
                                              const std::string & /*message*/,
                                              bool /*useHtml*/,
                                              Natron::StandardButtons /*buttons*/,
                                              Natron::StandardButtonEnum /*defaultButton*/,
                                              bool* /*stopAsking*/)
    {
        return eStandardButtonYes;
    }

    /**
     * @brief Called once a loaded project has created and restored all of its nodes.
     **/
    virtual void onProjectNodesRestored()
    {
    }

    /**
     * @brief Called before a project reset or close destroys the nodes, while they are all still
     * alive: work running off the main thread on them must have stopped when it returns.
     **/
    virtual void aboutToDestroyProjectNodes()
    {
    }

    /**
     * @brief What cooks this project's curve nodes; null only while the instance is destroyed.
     **/
    CurveNetCookScheduler* getCurveNetCookScheduler() const;

    /**
     * @brief Which curve nodes drive which knobs of this project; null only while the instance is
     * destroyed.
     **/
    CurveNetKnobDrivers* getCurveNetKnobDrivers() const;

    /**
     * @brief The sets knobs of this project read from curve nodes; null only while the instance is
     * destroyed.
     **/
    CurveNetReadPins* getCurveNetReadPins() const;

    /**
     * @brief Which curve nodes export to which knobs of this project; null only while the instance
     * is destroyed.
     **/
    CurveNetExports* getCurveNetExports() const;

    virtual void setupViewersForViews(const std::vector<std::string>& /*viewNames*/)
    {
    }

    virtual void notifyRenderStarted(const QString & /*sequenceName*/,
                                     int /*firstFrame*/,
                                     int /*lastFrame*/,
                                     int /*frameStep*/,
                                     bool /*canPause*/,
                                     OutputEffectInstance* /*writer*/,
                                     const ProcessHandlerPtr & /*process*/)
    {
    }

    virtual void notifyRenderRestarted( OutputEffectInstance* /*writer*/,
                                        const ProcessHandlerPtr & /*process*/)
    {
    }

    virtual bool isShowingDialog() const
    {
        return false;
    }

    virtual bool isGuiFrozen() const { return false; }

    virtual void progressStart(const NodePtr& node,
                               const std::string &message,
                               const std::string &messageid,
                               bool canCancel = true)
    {
        Q_UNUSED(node);
        Q_UNUSED(message);
        Q_UNUSED(messageid);
        Q_UNUSED(canCancel);
    }

    virtual void progressEnd(const NodePtr& /*node*/)
    {
    }

    virtual bool progressUpdate(const NodePtr& /*node*/,
                                double /*t*/)
    {
        return true;
    }

    /**
     * @brief Shows an application-modal dialog over the interface that follows node's progress
     * task, started by progressStart(), with Cancel as its only button, so that nothing can edit
     * what the job reads. onCancel is called when the user cancels. The dialog stays open until the
     * returned holder is dropped, for a job that outlives its progress task. Null without an
     * interface.
     **/
    virtual std::shared_ptr<void> showProgressModal(const NodePtr& /*node*/,
                                                    const std::string& /*title*/,
                                                    const std::function<void()>& /*onCancel*/)
    {
        return std::shared_ptr<void>();
    }

    /**
     * @brief Checks for a new version of Natron
     **/
    void checkForNewVersion() const;
    virtual void onMaxPanelsOpenedChanged(int /*maxPanels*/)
    {
    }

    virtual void onRenderQueuingChanged(bool /*queueingEnabled*/)
    {
    }

    double getProjectFrameRate() const;

    virtual std::string openImageFileDialog(std::optional<std::pair<int, int>>* frameRange = nullptr)
    {
        (void)frameRange;
        return std::string();
    }

    virtual std::string saveImageFileDialog() { return std::string(); }

    /**
     * @brief Asks the user to pick one of items, listed under label. Returns the index of the
     * chosen item, or -1 when the user cancels or there is no GUI.
     **/
    virtual int chooseItemDialog(const std::string& /*title*/,
                                 const std::string& /*label*/,
                                 const std::vector<std::string>& /*items*/)
    {
        return -1;
    }

    /**
     * @brief Given writer names, start rendering the given RenderRequest. If empty all Writers in the project
     * will be rendered using the frame ranges.
     **/
    void startWritersRenderingFromNames(bool enableRenderStats,
                                        RenderModeEnum mode,
                                        const std::list<std::string>& writers,
                                        const std::list<std::pair<int, std::pair<int, int>>>& frameRanges);
    void startWritersRendering(RenderModeEnum mode, const std::list<RenderWork>& writers);

    /**
     * @brief Renders writers in this process while nothing can edit what they read. Without an
     * interface the render blocks until every frame is written; an app with one returns at once
     * and blocks the interface behind a modal progress dialog until the renders end.
     **/
    virtual void renderForeground(const std::list<RenderWork>& writers);

    /**
     * @brief Renders work again in a separate process from savePath, the file saved when the
     * render was first submitted, so the restart sees the project as it was then.
     * Returns false, starting nothing, if that file is gone.
     **/
    bool restartBackgroundRender(const RenderWork& work, const QString& savePath);

    /**
     * @brief Deletes savePath, a file saved for a render process, once no task can restart from
     * it. Files still held are deleted when the app quits.
     **/
    void releaseRenderSaveFile(const QString& savePath);

    /**
     * @brief Whether a render of writer started by this app is running or queued.
     **/
    bool isRenderActiveOrQueued(const OutputEffectInstance* writer) const;

    /**
     * @brief The process of writer's running or queued separate-process render, if any.
     **/
    ProcessHandlerPtr getRenderProcess(const OutputEffectInstance* writer) const;

    /**
     * @brief Turns the -w/--writer arguments of cl into RenderWork requests, resolving each
     * named Write node and applying its optional filename override.
     **/
    void getWritersWorkForCL(const CLArgs& cl, std::list<AppInstance::RenderWork>& requests);

public:

    void addInvalidExpressionKnob(const KnobIPtr& knob);
    void removeInvalidExpressionKnob(const KnobI* knob);
    void recheckInvalidExpressions();

    /**
     * @brief Rechecks only the invalid expressions that mention one of the given node or
     * parameter script names, and those whose names cannot be read from their text.
     **/
    void recheckInvalidExpressionsReferencing(const std::set<std::string>& names);

    /**
     * @brief Between these, recheckInvalidExpressionsReferencing() on the main thread only collects
     * the names, and the last end rechecks once for all of them.
     **/
    void beginInvalidExpressionRecheckBatch();
    void endInvalidExpressionRecheckBatch();

    /**
     * @brief For tests: how many knobs the rechecks above have rechecked.
     **/
    U64 getInvalidExpressionRechecksCount() const;

private:
    void recheckInvalidExpressionsInternal(const std::set<std::string>* names);

public:
    virtual void clearViewersLastRenderedTexture() {}

    virtual void toggleAutoHideGraphInputs() {}

    /**
     * @brief Makes nodes the selection of the node graph showing them. Nothing to do without a GUI.
     **/
    virtual void setNodeGraphSelection(const NodesList& /*nodes*/) { }

    enum TemplateNodeActionEnum {
        eTemplateNodeActionPublish,
        eTemplateNodeActionUpdateToLatest,
        eTemplateNodeActionUpdateFromFile,
        eTemplateNodeActionCompareWithBase,
        eTemplateNodeActionDetach,
        // With the version the template node's Target Version picks.
        eTemplateNodeActionUpdateToTarget,
        // On the node graph's selection.
        eTemplateNodeActionAddSelected,
        eTemplateNodeActionRemoveSelected,
    };

    /**
     * @brief Runs the action of a button of the template node, for the template import templateKey,
     * as one undo step with the GUI's messages. An update is previewed as a comparison first and
     * applied from there. Nothing to do without a GUI.
     **/
    virtual void runTemplateNodeAction(const NodePtr& /*templateNode*/,
                                       const std::string& /*templateKey*/,
                                       TemplateNodeActionEnum /*action*/) { }

    /**
     * @brief Calls edit with a TemplateEdit whose applier makes its graph edits one undo step
     * titled text, the template imports and merge conflicts included, and returns what edit
     * returned. Without a GUI the applier is the default one and nothing is recorded.
     **/
    virtual bool runTemplateEdit(const QString& text,
                                 const std::function<bool(TemplateEdit*)>& edit);

    bool isCreatingPythonGroup() const;

    /**
     * @brief Whether a PyPlug's contents are being built, as opposed to only a toolset's network.
     * A PyPlug created from within a toolset counts.
     **/
    bool isCreatingPythonGroupContents() const;

    bool isCreatingNodeTree() const;

    void setIsCreatingNodeTree(bool b);

    /**
     * @brief The recorder that adds edits made from Python to the project window's undo history.
     * The window installs it; applications without one have none and record nothing.
     **/
    void setUndoRecorder(const std::shared_ptr<UndoRecorderI>& recorder);

    std::shared_ptr<UndoRecorderI> getUndoRecorder() const;

    /**
     * @brief The recorder if an edit made now should be recorded, null otherwise: off the main
     * thread, while the project loads, while a node tree or PyPlug is built, while recording is
     * suppressed and outside any open step or pushed command.
     **/
    std::shared_ptr<UndoRecorderI> getRecordingUndoRecorder() const;

    /**
     * @brief Set while recorded edits are undone or redone. Python callbacks do not run then,
     * since the records already hold what the callbacks did.
     **/
    void setReplayingUndo(bool replaying);

    bool isReplayingUndo() const;

    /**
     * @brief Set while graph operations are applied to the project (an import, an update or a
     * revert). They set every saved value themselves, so a node must not re-derive a value
     * from a new input then, as it does when the user connects one. Main thread only.
     **/
    void setApplyingGraphOps(bool applying);

    bool isApplyingGraphOps() const;

    virtual void appendToScriptEditor(const std::string& str);
    virtual void printAutoDeclaredVariable(const std::string& str);

    void getFrameRange(double* first, double* last) const;

    virtual void setLastViewerUsingTimeline(const NodePtr& /*node*/) {}

    virtual ViewerInstance* getLastViewerUsingTimeline() const { return 0; }

    /**
     * @brief The viewer the user works in: the last one to use the timeline, otherwise the first
     * viewer of the project's top level, or null. The GUI prefers the viewer last clicked or typed
     * in. Main thread.
     **/
    virtual NodePtr getActiveViewerNode() const;

    /**
     * @brief The viewers the user has worked in, the most recently active first. Without a GUI,
     * just getActiveViewerNode(). Main thread.
     **/
    virtual std::list<NodePtr> getViewerNodesByRecentActivity() const;

    /**
     * @brief For a render thread, which cannot ask the GUI which viewer is active. With no active viewer recorded, as
     * in background mode, every viewer counts. The node is only compared, never dereferenced, so it may be stale.
     **/
    void setViewerActiveForRenders(const Node* viewer);
    bool isViewerActiveForRenders(const Node* viewer) const;

    bool loadPythonScript(const QFileInfo& file);
    virtual void queueRedrawForAllViewers() {}

    virtual void renderAllViewers(bool /* canAbort*/) {}

    virtual void abortAllViewers() {}

    virtual void refreshAllPreviews() {}

    virtual void declareCurrentAppVariable_Python();

    /**
     * @brief Makes app.<name> match the project's knobs on the existing app object, keeping
     * every other attribute, such as the nodes': declares the knobs not declared yet and deletes
     * the attributes of knobs that no longer exist. Returns the script it ran; throws
     * std::runtime_error when a knob name is a Python keyword or the script fails.
     **/
    std::string declareProjectParamsToPython();

    /**
     * @brief declareProjectParamsToPython(), printing the script it ran and logging failures.
     **/
    void refreshProjectParamsInPython();

    void execOnProjectCreatedCallback();

    virtual void createLoadProjectSplashScreen(const QString& /*projectFile*/) {}

    virtual void updateProjectLoadStatus(const QString& /*str*/) {}

    virtual void closeLoadProjectSplashScreen() {}

    // A short transient message, such as why a viewer action was refused. The GUI shows it in its status bar.
    virtual void showStatusMessage(const QString& /*message*/) { }

    std::string getAppIDString() const;
    // Script that runs a single-line callback statement with the module-level `app` and `root`
    // naming this app. In a background session they name the first app again afterwards, even
    // if the statement raises. A background instance inside a GUI session leaves them alone.
    std::string moduleCallbackScript(const std::string& statement) const;
    // False for a background instance, such as a scratch app, so that in a GUI session `app`
    // keeps naming the user's project rather than the scratch one.
    bool rebindsAppVariable() const;
    const std::list<NodePtr>& getNodesBeingCreated() const;
    virtual bool isDraftRenderEnabled() const { return false; }

    virtual void setDraftRenderEnabled(bool /*b*/) {}

    /**
     * @brief Notes node as edited while draft is on. The draft session's edits decide whether the viewer drafts:
     * draftAppliesToEdits(). clearDraftEdits() starts a new session.
     **/
    void noteDraftEdit(const NodePtr& node);
    void clearDraftEdits();

    /**
     * @brief Whether a draft render should raise the viewer's mipmap level: true with no edit noted, as when
     * scrubbing the timeline, or when any node edited is not a point op.
     **/
    bool draftAppliesToEdits() const WARN_UNUSED_RETURN;

    // The nodes edited this draft session that still exist.
    std::list<NodePtr> getDraftEdits() const WARN_UNUSED_RETURN;

    virtual void setUserIsPainting(const NodePtr& /*rotopaintNode*/,
                                   const RotoStrokeItemPtr& /*stroke*/,
                                   bool /*isPainting*/) {}

    virtual void getActiveRotoDrawingStroke(NodePtr* /*node*/,
                                            RotoStrokeItemPtr* /*stroke*/,
                                            bool* /*isPainting*/) const { }

    virtual bool isRenderStatsActionChecked() const { return false; }

    bool saveTemp(const std::string& filename);

    /**
     * @brief Saves the project, or asks the host to when this app is a live session client.
     **/
    virtual bool save(const std::string& filename);

    /**
     * @brief Saves the project to filename. A live session client leaves the session first: the
     * file is its own copy.
     **/
    virtual bool saveAs(const std::string& filename);

    enum class LiveSessionState {
        eNone,
        eHosting,
        eConnecting,
        eJoined,
    };

    /**
     * @brief Shares this app's project in a live session on bindAddress (every interface when
     * empty) and port (0 picks a free one). Returns false with a message for the user in error
     * when it cannot, or when this app is already in a session.
     **/
    bool hostLiveSession(const QString& bindAddress, quint16 port, const QString& displayName, QString* error);

    /**
     * @brief Leaves any session, then joins the one at host and port: once joined, the project is
     * the host's, titled "Live: <host project> @ <host>". liveSessionEnded() follows when the
     * join fails.
     **/
    void joinLiveSession(const QString& host, quint16 port, const QString& displayName);

    /**
     * @brief Stops hosting, or leaves the session joined, telling the other peers. liveSessionEnded()
     * gives reason, or a default one when it is empty.
     **/
    void leaveLiveSession(const QString& reason = QString());

    /**
     * @brief Asks the host to save the shared project. False when this app has not joined a session.
     **/
    bool requestLiveSessionSave();

    LiveSessionState getLiveSessionState() const;

    /**
     * @brief The clients connected when hosting, else 0.
     **/
    int getLiveSessionPeerCount() const;

    /**
     * @brief host:port of the session hosted or joined, empty without one.
     **/
    QString getLiveSessionAddress() const;

    SessionHost* getLiveSessionHost() const;
    SessionClient* getLiveSessionClient() const;

    /**
     * @brief Who is in the live session hosted or joined, or null without one.
     **/
    SessionPresence* getLiveSessionPresence() const;

    /**
     * @brief This user's own viewer in the live session hosted or joined, found, claimed or made
     * on hosting, on joining and when the host's project is reloaded; null without one.
     **/
    NodePtr getLiveSessionPersonalViewer() const;
    virtual AppInstancePtr loadProject(const std::string& filename);

    /**
     * @brief Whether the open project is a photo take: the one openTake() or a take save set, as long as it
     * still names the project's file, or else whatever the project's file name and the image beside it
     * say (see parseTakeProjectFile()). Main thread only.
     **/
    bool getCurrentTake(TakeName* take) const;
    void setCurrentTake(const TakeName& take);

    /**
     * @brief The open photo catalog that take saves keep in step, null when none is open. The Library
     * panel of the window sets it when it opens a catalog; the app holds it weakly, so it turns null
     * once the panel switches or closes it. Main thread only.
     **/
    std::shared_ptr<PhotoCatalog> getPhotoCatalog() const;
    void setPhotoCatalog(const std::shared_ptr<PhotoCatalog>& catalog);

    ///Close the current project but keep the window
    virtual bool resetProject();

    /// Like resetProject(), but the window's panes stay where they are rather than going back to
    /// the default layout, for a project replaced from one of those panes.
    virtual bool resetProjectKeepingLayout() { return resetProject(); }

    ///Reset + close window, quit if last window
    virtual bool closeProject();

    ///Opens a new window
    virtual AppInstancePtr newProject();
    virtual void* getOfxHostOSHandle() const { return NULL; }

    virtual void updateLastPaintStrokeData(int /*newAge*/,
                                           const std::list<std::pair<Point, double> >& /*points*/,
                                           const RectD& /*lastPointsBbox*/,
                                           int /*strokeIndex*/) {}

    virtual void getLastPaintStrokePoints(std::list<std::list<std::pair<Point, double> > >* /*strokes*/,
                                          int* /*strokeIndex*/) const {}

    virtual int getStrokeLastIndex() const { return -1; }

    virtual void getStrokeAndMultiStrokeIndex(RotoStrokeItemPtr* /*stroke*/,
                                              int* /*strokeIndex*/) const {}

    virtual void getRenderStrokeData(RectD* /*lastStrokeMovementBbox*/,
                                     std::list<std::pair<Point, double> >* /*lastStrokeMovementPoints*/,
                                     double */*distNextIn*/,
                                     ImagePtr* /*strokeImage*/) const {}

    virtual void updateStrokeImage(const ImagePtr& /*image*/,
                                   double /*distNextOut*/,
                                   bool /*setDistNextOut*/) {}

    virtual RectD getLastPaintStrokeBbox() const { return RectD(); }

    virtual RectD getPaintStrokeWholeBbox() const { return RectD(); }

    void removeRenderFromQueue(OutputEffectInstance* writer);
    virtual void reloadScriptEditorFonts() {}

    const ProjectBeingLoadedInfo& getProjectBeingLoadedInfo() const;
    void setProjectBeingLoadedInfo(const ProjectBeingLoadedInfo& info);

    /**
     * @brief True once quit() or quitNow() has been called on this instance. Main thread only.
     **/
    bool isQuitRequested() const;

public Q_SLOTS:

    /**
     * @brief Stops the renders and closes this instance once they end. Ignored after the first call.
     **/
    void quit();

    void quitNow();

    virtual void redrawAllViewers() {}

    void triggerAutoSave();

    void clearOpenFXPluginsCaches();

    void clearAllLastRenderedImages();

    void newVersionCheckDownloaded();

    void newVersionCheckError();

    void onBackgroundRenderProcessFinished();

    void onQueuedRenderFinished(int retCode);

    void onRenderFinishedForExitStatus(int retCode);

Q_SIGNALS:

    void pluginsPopulated();

    /**
     * @brief The live session state, its address or its peer count changed.
     **/
    void liveSessionChanged();

    /**
     * @brief A line for the user about the live session.
     **/
    void liveSessionMessage(const QString& message);

    /**
     * @brief The live session ended for this app; reason is for the user. A client's project is
     * then an unsaved copy.
     **/
    void liveSessionEnded(const QString& reason);

    /**
     * @brief Emitted by EffectInstance::evaluate() for a change that calls for a new render of a
     * node and of what is downstream of it, made by the user, a script or the node itself. From
     * whichever thread evaluates, usually the main thread.
     **/
    void nodeEvaluated();

    /**
     * @brief Emitted when a user enters or leaves the live session, or takes another name.
     **/
    void liveSessionUsersChanged();

    /**
     * @brief Emitted when what userId selects, has open or views differs, or the user is gone.
     **/
    void liveSessionPresenceChanged(quint32 userId);

    /**
     * @brief Emitted when the viewer of userId differs, or the user is gone.
     **/
    void liveSessionViewerChanged(quint32 userId);

    /**
     * @brief Another user's edit, applied here, deleted the nodes with the IDs in deleted and
     * changed those in edited.
     **/
    void liveSessionRemoteEdit(const QStringList& deleted, const QStringList& edited);

    /**
     * @brief getLiveSessionPersonalViewer() was found, claimed or made again, or the session
     * ended.
     **/
    void liveSessionPersonalViewerChanged();

protected:
    virtual void onGroupCreationFinished(const NodePtr& node, const Serialization::NodeSerializationPtr& serialization, bool autoConnect);
    /**
     * @brief Called once a network builder the user created has populated its graph, which gave it
     * its inputs after createNodeGui() had placed it.
     **/
    virtual void onNetworkBuilderPopulated(const NodePtr& node, const Serialization::NodeSerializationPtr& serialization, bool autoConnect);
    virtual void createNodeGui(const NodePtr& /*node*/,
                               const NodePtr& /*parentmultiinstance*/,
                               const CreateNodeArgs& /*args*/)
    {
    }

private:
    friend struct AppInstancePrivate;

    void forwardPresence(SessionPresence* presence);

    void ensureLiveSessionPersonalViewer(bool claimUnowned);

    void startNextQueuedRender(OutputEffectInstance* finishedWriter, const ProcessHandler* finishedProcess);

    /**
     * @brief Ends writer's render run by process, if that handler still exists, which failed to
     * start and so never finishes; starts the renders queued behind it and reports the failure
     * as an error notification.
     **/
    void retireFailedRenderProcess(OutputEffectInstance* writer, const std::weak_ptr<ProcessHandler>& process, const QString& writerName);

    NodePtr createNodeInternal(CreateNodeArgs& args, CreateNodeStatusEnum* status = nullptr);

    void setGroupLabelIDAndVersion(const NodePtr& node,
                                   const QString& pythonModulePath,
                                   const QString &pythonModule);

    NodePtr createNodeFromPythonModule(Plugin* plugin,
                                       const CreateNodeArgs& args);

    std::unique_ptr<AppInstancePrivate> _imp;
};

class CreatingNodeTreeFlag_RAII
{
    AppInstanceWPtr _app;

public:

    CreatingNodeTreeFlag_RAII(const AppInstancePtr& app)
        : _app(app)
    {
        app->setIsCreatingNodeTree(true);
    }

    ~CreatingNodeTreeFlag_RAII()
    {
        AppInstancePtr a = _app.lock();

        if (a) {
            a->setIsCreatingNodeTree(false);
        }
    }
};

/**
 * @brief Applies, on construction, the edits queued on the nodes the writers render or whose
 * parameters they read, because renders held those nodes when the edits were made, so that a render
 * started while the object lives reads every value and connection set before it.
 *
 * For each node with a queue: render starts on other threads are held, the viewer renders
 * downstream are aborted unless only the node's outputs are queued, and the renders still holding
 * the node are waited for before the queue is applied. Other renders, such as a Write's, are not
 * aborted: their current frame is waited for. The wait fails once the renders holding the node
 * make no progress, none of them ending, for AbortWatchdog::getTimeoutMs() when they were all
 * aborted and no Write render downstream remains, or 60 times as long otherwise. Since no render
 * can start on the node meanwhile, the whole wait is bounded. On a failure, nothing is applied,
 * the error is logged, the render is marked failed and succeeded() is false. A node whose queue is
 * being applied further up the call stack is skipped, and the render starts that flush holds are
 * let go until this object is destroyed, since the render would wait for them.
 *
 * Only on the main thread, with the Python lock released. Elsewhere it does nothing.
 **/
class QueuedEditsFlush {
public:
    explicit QueuedEditsFlush(const std::list<AppInstance::RenderWork>& writers);

    ~QueuedEditsFlush();

    QueuedEditsFlush(const QueuedEditsFlush&) = delete;
    QueuedEditsFlush& operator=(const QueuedEditsFlush&) = delete;

    bool succeeded() const
    {
        return _error.empty();
    }

    const std::string& getError() const
    {
        return _error;
    }

private:
    std::vector<NodePtr> _suspendedHolds;
    std::string _error;
};

class ApplyingGraphOpsFlag_RAII {
    AppInstanceWPtr _app;

public:
    explicit ApplyingGraphOpsFlag_RAII(const AppInstancePtr& app)
        : _app(app)
    {
        if (app) {
            app->setApplyingGraphOps(true);
        }
    }

    ~ApplyingGraphOpsFlag_RAII()
    {
        AppInstancePtr a = _app.lock();

        if (a) {
            a->setApplyingGraphOps(false);
        }
    }
};

NATRON_NAMESPACE_EXIT

#endif // APPINSTANCE_H
