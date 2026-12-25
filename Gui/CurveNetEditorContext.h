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

#ifndef Gui_CurveNetEditorContext_h
#define Gui_CurveNetEditorContext_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include <QObject>
#include <QTimer>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"

#include "Gui/CurveNetCurveGui.h"
#include "Gui/GuiFwd.h"

class QTreeWidget;
class QTreeWidgetItem;

NATRON_NAMESPACE_ENTER

class CurveNetTreeItem;

/**
 * @brief The frames that blocks of the view are rounded out to are never fewer than this.
 **/
const double kCurveNetViewMinBlockFrames = 256.;

/**
 * @brief The frames per sample a view of span frames over columns pixels asks for: 1 while a
 * pixel shows no more than a frame, else the least power of two frames that is no less than those
 * of a pixel, so that zooming by less than a factor of two keeps the step and the cooks made at it.
 * Columns of 0 or less, or a span that is not finite, ask for every frame.
 **/
double curveNetViewStep(double span,
                        int columns) WARN_UNUSED_RETURN;

/**
 * @brief The extra demand a view of the frames in view, columns pixels wide, asks of the node it
 * shows, given the project range and the extra demand asked so far, current. That stays while the
 * project range holds the view, or it holds the view at the same step, so that a view showing only
 * frames already asked for cooks nothing. Otherwise the view is rounded out to blocks of the least power of two
 * frames, and at least kCurveNetViewMinBlockFrames, that is no shorter than the view: two blocks
 * at most hold it, so the frames cooked stay within four times those shown at any zoom, and
 * panning asks for new ones once per block. The demand has the step of curveNetViewStep(): past a
 * frame per pixel the scheduler cooks it at that step apart from the project range, which stays
 * exact at every frame, so that the samples cooked stay within four per pixel at any zoom. An
 * empty or non-finite view keeps current.
 **/
CurveNetDemand curveNetViewDemand(const CurveNetDemand& view,
                                  const CurveNetDemand& project,
                                  const CurveNetDemand& current,
                                  int columns) WARN_UNUSED_RETURN;

/**
 * @brief The "Curves" row the curve editor shows under a curve node, or under a
 * CurveNetwork, with one row per curve. A network shows the curves of its editor node
 * (CurveNetwork::getEditorNode()), and frames them when that node changes; cooks never move the view.
 * Those curves are drawn whether or not their rows are selected, as a viewer shows its input
 * unselected; the selection still picks the curves F frames and the network number keys switch.
 *
 * While the editor is shown and the filter lets the node through, it subscribes to the node, which
 * keeps it cooked. Otherwise the rows keep the last curves and nothing cooks on their account.
 *
 * A row lives as long as the curve's name, and keeps its selection and visibility from one set to
 * the next. Its colour comes from the name, so a curve has the same one whichever node shows it. The last good curves stay, dimmed, during a cook and after a failed one,
 * and the "Curves" row says which it is. Main thread only.
 **/
class CurveNetEditorContext
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    CurveNetEditorContext(CurveWidget* curveWidget,
                          QTreeWidget* tree,
                          const NodeGuiPtr& nodeGui,
                          const NodePtr& node,
                          bool editorShown);

    virtual ~CurveNetEditorContext() OVERRIDE;

    NodeGuiPtr getNodeGui() const
    {
        return _nodeGui.lock();
    }

    /**
     * @brief Puts the "Curves" row under the node's row, which has to be shown for it. Detach
     * before deleting the node's row, or delete this first.
     **/
    void attach(QTreeWidgetItem* nodeItem);

    /**
     * @brief Takes the rows out of the tree, for attach() to put them back as they were.
     **/
    void detach();

    /**
     * @brief Follows the filter of the editor.
     **/
    void setVisible(bool visible);

    void setEditorShown(bool shown);

    void clearSelection();

    bool ownsItem(const QTreeWidgetItem* item) const;

    /**
     * @brief Whether the "Curves" row or one of the curve rows is selected.
     **/
    bool hasSelection() const;

    /**
     * @brief Whether item is one of the rows of such a context. If so, selects those under it and
     * adds the shown curves.
     **/
    static bool recursiveSelect(QTreeWidgetItem* item,
                                std::vector<CurveGuiPtr>* curves);

    /**
     * @brief Whether it keeps a node cooked.
     **/
    bool isSubscribed() const
    {
        return bool(_subscription);
    }

    /**
     * @brief Shows what a node published: the whole of what a change in the node does here.
     **/
    void show(const CurveNetCookScheduler::Published& published);

    /**
     * @brief Asks the followed node for the frames from left to right too, per
     * curveNetViewDemand() over columns pixels, the curve widget's width for 0 or less, so that
     * its unbounded curves hold real values wherever the editor looks. The curve widget's view
     * does this by itself.
     **/
    void setViewFrames(double left,
                       double right,
                       int columns = 0);

    /**
     * @brief The extra demand the view asks of the followed node now; empty for the project
     * range alone.
     **/
    CurveNetDemand viewDemand() const
    {
        return _viewDemand;
    }

private Q_SLOTS:

    void refreshSubscription();

    void onVisibleFramesChanged();

    void onViewDemandTimeout();

    void onProjectFrameRangeChanged(int first, int last);

    void onFollowedDeactivated();

    void onCookIsSlow();

    void onProgressTimeout();

private:
    NodePtr findNodeToFollow() const;
    void onPublished();
    void showCurves(const CurveNetSampleSetConstPtr& set);
    void rebuildRows(const CurveNetSampleSetConstPtr& set);
    void refreshState();
    void frameShownCurves();
    void refreshShown(CurveNetTreeItem* row) const;

    CurveWidget* _curveWidget;
    QTreeWidget* _tree;
    NodeGuiWPtr _nodeGui;
    NodeWPtr _node;
    NodeWPtr _followed;
    QTreeWidgetItem* _nodeItem; //< null while detached
    std::unique_ptr<QTreeWidgetItem> _curvesItem;
    std::vector<CurveNetTreeItem*> _rows; //< children of _curvesItem, in the order of the set
    std::unique_ptr<CurveNetCookScheduler::Subscription> _subscription;
    CurveNetCookScheduler::Published _published;
    QTimer _slowCookTimer;
    QTimer _progressTimer; //< runs while a change of the progress text would come too soon
    QTimer _missingOutputTimer;
    QTimer _viewDemandTimer; //< runs while a change of the view's demand would come too soon
    CurveNetDemand _viewFrames; //< the frames the editor shows, empty before it is known
    int _viewColumns; //< the pixels they are shown over
    CurveNetDemand _viewDemand;
    std::vector<CurveNetTreeItem*> _selectedWhileDetached;
    bool _groupSelectedWhileDetached;
    bool _editorShown;
    bool _visible;
    bool _showsCooking;
    bool _outputMissing;
    int _shownPercent; //< -1 while the text shows no progress
    bool _progressPending; //< a newer progress waits for _progressTimer
    EffectInstanceWPtr _network; //< the CurveNetwork it watches the editor node of
    int _editorWatch;
    bool _followedBefore; //< whether it has followed a node yet
    bool _reframePending; //< frame the next curves of the followed node
    bool _showsViewerInput; //< draws the rows unselected, being those of a network's Curve Viewer input
};

NATRON_NAMESPACE_EXIT

#endif // Gui_CurveNetEditorContext_h
