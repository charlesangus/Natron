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

#ifndef Gui_ChannelCurveEditorContext_h
#define Gui_ChannelCurveEditorContext_h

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
#include "Engine/Nodes/Network/Channel/ChannelCookScheduler.h"

#include "Gui/ChannelCurveGui.h"
#include "Gui/GuiFwd.h"

class QTreeWidget;
class QTreeWidgetItem;

NATRON_NAMESPACE_ENTER

class ChannelTreeItem;

/**
 * @brief The "Channels" row the curve editor shows under a channel node, or under a
 * ChannelNetwork, with one row per channel. A network shows the channels of its Output node.
 *
 * While the editor is shown and the filter lets the node through, it subscribes to the node, which
 * keeps it cooked. Otherwise the rows keep the last channels and nothing cooks on their account.
 *
 * A row lives as long as the channel's name, and keeps its colour, selection and visibility from
 * one set to the next. The last good channels stay, dimmed, during a cook and after a failed one,
 * and the "Channels" row says which it is. Main thread only.
 **/
class ChannelCurveEditorContext
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static bool isChannelHost(const NodePtr& node);

    ChannelCurveEditorContext(CurveWidget* curveWidget,
                              QTreeWidget* tree,
                              const NodeGuiPtr& nodeGui,
                              const NodePtr& node,
                              bool editorShown);

    virtual ~ChannelCurveEditorContext() OVERRIDE;

    NodeGuiPtr getNodeGui() const
    {
        return _nodeGui.lock();
    }

    /**
     * @brief Puts the "Channels" row under the node's row, which has to be shown for it. Detach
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
    void show(const ChannelCookScheduler::Published& published);

private Q_SLOTS:

    void refreshSubscription();

    void onFollowedDeactivated();

    void onCookIsSlow();

    void onProgressTimeout();

private:
    NodePtr findNodeToFollow() const;
    void onPublished();
    void showChannels(const ChannelSampleSetConstPtr& set);
    void rebuildRows(const ChannelSampleSetConstPtr& set);
    void refreshState();

    CurveWidget* _curveWidget;
    QTreeWidget* _tree;
    NodeGuiWPtr _nodeGui;
    NodeWPtr _node;
    NodeWPtr _followed;
    QTreeWidgetItem* _nodeItem; //< null while detached
    std::unique_ptr<QTreeWidgetItem> _channelsItem;
    std::vector<ChannelTreeItem*> _rows; //< children of _channelsItem, in the order of the set
    std::unique_ptr<ChannelCookScheduler::Subscription> _subscription;
    ChannelCookScheduler::Published _published;
    ChannelPlotSnapshotPtr _snapshot; //< shared by the curves of _rows
    QTimer _slowCookTimer;
    QTimer _progressTimer; //< runs while a change of the progress text would come too soon
    QTimer _missingOutputTimer;
    std::vector<ChannelTreeItem*> _selectedWhileDetached;
    bool _groupSelectedWhileDetached;
    bool _editorShown;
    bool _visible;
    bool _showsCooking;
    bool _outputMissing;
    int _shownPercent; //< -1 while the text shows no progress
    bool _progressPending; //< a newer progress waits for _progressTimer
};

NATRON_NAMESPACE_EXIT

#endif // Gui_ChannelCurveEditorContext_h
