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

#ifndef Gui_ScenePrimInspector_h
#define Gui_ScenePrimInspector_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <memory>

#include <QWidget>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include "Engine/EngineFwd.h"
#include "Global/GlobalDefines.h"
#include "Gui/SceneGraphModel.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The second side of a comparison: a prim of another node's stage, read beside the shown
 * one. A null source compares nothing.
 **/
struct ScenePrimInspectorCompare {
    SceneGraphStageSourcePtr source;
    QString path;
    NodePtr node;
};

/**
 * @brief One read of one prim for one tab, on the inspector's worker. readStage() takes the stage
 * lock for the length of the call; the viewer and the tree wait on that lock on the main thread,
 * so a tab should take it in short calls and do its slow work between them.
 **/
class ScenePrimInspectorRead {
public:
    ScenePrimInspectorRead(const SceneGraphStageSourcePtr& source,
                           const QString& path,
                           const QString& property,
                           double frame,
                           double framesPerSecond,
                           const std::atomic<U64>& latestGeneration,
                           U64 generation,
                           const NodePtr& node,
                           const ViewerInstancePtr& viewer,
                           const std::atomic<bool>& rereadOwed,
                           const std::function<bool(const std::function<void()>& show)>& showFirst,
                           const ScenePrimInspectorCompare& compare);

    const QString& getPath() const;

    const QString& getProperty() const;

    const NodePtr& getNode() const;

    // The viewer whose 3D view shows the node, null when none does.
    const ViewerInstancePtr& getViewer() const;

    const SceneGraphStageSourcePtr& getSource() const;

    U64 getEditCount() const;

    double getFrame() const;

    double getFramesPerSecond() const;

    bool isCancelled() const;

    // Cancelled, or a later frame is waiting for this read to end. Work a tab can show without,
    // such as a bound, stops early on it.
    bool isOutdated() const;

    // Shows rows read so far, on the main thread, before the slow rest of the read. Returns false
    // when the read is cancelled meanwhile.
    bool showFirst(const std::function<void()>& show) const;

    // Calls read with the stage, or null when there is none. Returns false, without calling
    // read, when the read is cancelled, also after waiting for the lock.
    bool readStage(const std::function<void(const SceneStage* stage)>& read) const;

    // Whether a prim of a second stage is read beside the first.
    bool isComparing() const;

    const ScenePrimInspectorCompare& getCompare() const;

    // readStage() on the compared stage. Returns false, without calling read, when nothing is
    // compared or the read is cancelled, also after waiting for the lock.
    bool readCompareStage(const std::function<void(const SceneStage* stage)>& read) const;

private:
    const SceneGraphStageSourcePtr& _source;
    const QString& _path;
    const QString& _property;
    double _frame;
    double _framesPerSecond;
    const std::atomic<U64>& _latestGeneration;
    U64 _generation;
    const NodePtr& _node;
    const ViewerInstancePtr& _viewer;
    const std::atomic<bool>& _rereadOwed;
    const std::function<bool(const std::function<void()>& show)>& _showFirst;
    const ScenePrimInspectorCompare& _compare;
};

/**
 * @brief A page of the inspector. Only the tab showing is read.
 **/
class ScenePrimInspectorTab {
public:
    virtual ~ScenePrimInspectorTab() { }

    virtual QString getTitle() const = 0;

    // The inspector's tab widget becomes its parent.
    virtual QWidget* getWidget() const = 0;

    /**
     * @brief Called on the worker. Returns what shows the result, which the main thread runs
     * unless a newer read started, or an empty function when the read was cancelled.
     **/
    virtual std::function<void()> read(const ScenePrimInspectorRead& read) = 0;

    // Called once, when the tab is added. The tab calls it, on the main thread, when its own
    // setting changes what a read returns; the inspector then reads the tab again.
    virtual void setReadRequester(const std::function<void()>& /*requestRead*/) { }

    // Shows the last result greyed, as no longer current. Main thread.
    virtual void setStale(bool stale) = 0;

    // Main thread.
    virtual void clear() = 0;

    // Forgets the selected row, whose prim is no longer the one shown. Main thread.
    virtual void clearSelection() { }

    // Whether a read of node's scene needs no prim, so an empty path leaves it reading. Main thread.
    virtual bool readsWithoutPrim(const NodePtr& /*node*/) const { return false; }

    // Whether what a read returns varies with the frame. Main thread.
    virtual bool readsAtFrame() const { return true; }
};

/**
 * @brief Opens the inspector's full value window (sceneGraphFullValue) over parent. full makes the text on a
 * worker thread, and should stop early once *cancelled is set: the window closing sets it.
 **/
void openScenePrimFullValue(QWidget* parent,
                            const std::function<QString(const std::atomic<bool>* cancelled)>& full);

/**
 * @brief The selected prim's tabs: Attributes, Relationships, Time Samples, Metadata, Composition, Layer Stack, Opinions, Layer, Spreadsheet and Volume at the given frame, each
 * row naming the node or file that authored it. Attribute values are coloured by where they come
 * from (not set or blocked, schema fallback, authored default, time samples, value clips, spline),
 * with a legend under the table; relationship targets have their own colour. Above the authored
 * attributes, read after them, computed rows show what USD derives for the prim: its world and
 * local transform and bound, its computed visibility and purpose, and its bound material for all
 * purposes and for preview. A bound counts only loaded prims and never loads a payload; it is
 * computed last, on a query stage rather than under the stage lock, and its rows say Computing
 * until it lands, the other rows already up. A new prim, or a new frame during playback, stops it.
 * Decompose Transforms shows each transform as translate, rotate and scale. The Opinions tab lists the specs
 * behind the prim and behind the attribute or relationship last selected on it, strongest first,
 * and the Metadata tab lists that property's metadata, or the prim's when none is selected. The
 * Layer tab shows the shown node's own layers as USDA, or the selected prim's composed definition.
 * The Time Samples tab lists the samples of the attribute last selected, value clips included,
 * with the current frame's row highlighted; it is disabled for an attribute with none. The Layer
 * Stack tab lists the stage's layers, strongest first and nested by sublayer, then the layers each
 * arc of the prim brings in, with the node owning each layer and a bold mark on those holding a spec
 * for the prim. The Spreadsheet
 * tab lists the prim's points, vertices, primitives and detail, one column per component; native geometry
 * is the Geometry Spreadsheet panel's (GeoSpreadsheetPanel). The Volume tab lists the grids behind a
 * Volume's fields, or behind a selected field prim, from the OpenVDB files' metadata alone; a
 * field whose file is missing or unreadable says so in its Notes column. Reads run on a worker; a new prim cancels the read
 * under way, and while a read has not finished, for instance with the stage lock busy with a load,
 * the last result stays up, greyed. A new frame lets the read under way finish, and a tab that varies
 * with the frame then reads the latest one. Nothing is read while the inspector is hidden.
 *
 * A value too long for its cell shows the start of it, and as much as a tooltip can hold; a
 * double-click opens the whole of it in a window, whose text arrives a slice at a time, as the Layer
 * tab's does.
 *
 * Compare mode reads a prim of a second node's stage beside the shown one, at the same frame: the
 * Compare To chooser above the tabs picks the node, None for no comparison, and the Compare Path
 * field the prim, empty for the shown prim's path. Whoever owns the inspector makes the stage
 * (setCompare()) and ends the comparison when the node goes (endCompare()). Attributes,
 * Relationships and Metadata then list the rows of either prim, with A's value and author, the
 * shown prim's, beside B's, the compared one's; a side without the prim reads "no prim", and a
 * side without a row's property or field is blank, as is every row of a side whose node has no
 * stage yet or failed, and then nothing is marked. SceneOps::diffPrim(), with attribute values
 * compared as each side reads them at the frame, marks the rows that differ, every row when a
 * side lacks the prim, with a bar before the first column and the row tinted (each cell's
 * Qt::UserRole + 1 data is then true). Attributes leaves out its
 * computed rows, which no diff covers. Differences Only hides the rows that do not differ. The
 * other tabs show A only, with a note above them saying so.
 *
 * Scripts find its widgets by object name: sceneGraphInspector, sceneGraphInspectorTabs,
 * sceneGraphInspectorCompareNode, sceneGraphInspectorComparePath, sceneGraphInspectorCompareStatus,
 * sceneGraphInspectorDifferencesOnly, sceneGraphInspectorCompareNote,
 * sceneGraphInspectorPrim, sceneGraphAttributes, sceneGraphInspectorDecompose, sceneGraphInspectorLegend,
 * sceneGraphRelationships, sceneGraphMetadata, sceneGraphMetadataHeader, sceneGraphComposition, sceneGraphOpinions,
 * sceneGraphLayerMode, sceneGraphLayerText, sceneGraphTimeSamples (its Copy CSV action is
 * sceneGraphTimeSamplesCopyCsv), sceneGraphLayerStack, sceneGraphSpreadsheet (see GeoSpreadsheetWidget), sceneGraphVolume,
 * sceneGraphFullValue and sceneGraphFullValueText. Those last two text edits say whether their text
 * is still arriving in a natronSceneGraphTextLoading property.
 * It mirrors its state into the natronSceneGraphInspectorPath (the prim of the rows shown),
 * natronSceneGraphInspectorBusy, natronSceneGraphInspectorStale,
 * natronSceneGraphInspectorReadsStarted, natronSceneGraphInspectorReadsFinished,
 * natronSceneGraphInspectorReadsCancelled, natronSceneGraphInspectorCompositionQueries (how many
 * UsdPrimCompositionQuery the Composition tab has run) and
 * natronSceneGraphInspectorDefinitionReads (how many times the Layer tab has flattened a prim)
 * properties, and the compare row's into natronSceneGraphInspectorCompareNode (the node chosen,
 * empty for None), natronSceneGraphInspectorComparePath (the prim compared, empty when nothing is)
 * natronSceneGraphInspectorCompareStatus and natronSceneGraphInspectorDifferencesOnly. A script sets natronSceneGraphInspectorHoldReads to true to keep every read from
 * starting until it sets it back, which holds one under way for as long as a test needs, and
 * natronSceneGraphInspectorHoldComputed to true to hold an Attributes read once its rows other than
 * the bounds have shown.
 **/
class ScenePrimInspector
    : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit ScenePrimInspector(QWidget* parent);

    ~ScenePrimInspector() override;

    void addTab(std::unique_ptr<ScenePrimInspectorTab> tab);

    // The node whose scene the prim belongs to, and the viewer whose 3D view shows that node, null
    // when none does. Takes effect with the next setPrim().
    void setNode(const NodePtr& node,
                 const ViewerInstancePtr& viewer);

    // Called on the main thread when a row naming a node is double-clicked.
    void setNodeOpener(const std::function<void(const NodePtr& node)>& openNode);

    // A null source clears the tabs, as does an empty path unless the tab showing reads without a prim.
    void setPrim(const SceneGraphStageSourcePtr& source,
                 const QString& path,
                 double frame,
                 double framesPerSecond);

    // Lists, by fully qualified name, the nodes Compare To offers, each time its list opens.
    void setCompareCandidates(const std::function<QStringList()>& candidates);

    // Called on the main thread with the node name Compare To is set to, empty for None.
    void setCompareChosen(const std::function<void(const QString& name)>& chosen);

    // The stage of the compared node; a null source compares nothing. Takes effect with the next
    // setPrim().
    void setCompare(const SceneGraphStageSourcePtr& source,
                    const NodePtr& node);

    // Sets Compare To back to None, compares nothing from now on and reads the prim again,
    // showing message under the compare row; an empty message clears it.
    void endCompare(const QString& message);

    // Shows message under the compare row; empty hides it.
    void setCompareStatus(const QString& message);

    // Waits for the read under way. Nothing is read after this.
    void stop();

protected:
    bool event(QEvent* e) override;
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_ScenePrimInspector_h
