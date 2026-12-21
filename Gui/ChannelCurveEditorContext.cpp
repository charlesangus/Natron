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

#include "ChannelCurveEditorContext.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include <QColor>
#include <QItemSelectionModel>
#include <QMetaObject>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QString>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVariant>

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/Channel/ChannelNetwork.h"
#include "Engine/Nodes/Network/Channel/ChannelNode.h"
#include "Engine/Utils.h"

#include "Gui/ChannelCurveGui.h"
#include "Gui/CurveWidget.h"

NATRON_NAMESPACE_ENTER

// A cook shorter than this shows no state, so dragging a parameter does not make the plots flicker.
static const int kSlowCookMs = 100;

static const int kMissingOutputPollMs = 500;

// Every change of the progress text repaints the tree: faster than this it costs the main thread
// more than it tells.
static const int kProgressTextMs = 100;

static const int kChannelsItemType = QTreeWidgetItem::UserType + 101;
static const int kChannelItemType = QTreeWidgetItem::UserType + 102;

class ChannelTreeItem
    : public QTreeWidgetItem {
public:
    ChannelTreeItem(CurveWidget* curveWidget,
                    const ChannelPlotSnapshotPtr& snapshot,
                    const ChannelSampleSetConstPtr& set,
                    std::size_t channelIndex)
        : QTreeWidgetItem(kChannelItemType)
        , _name(set->channel(channelIndex).name())
        , _curve(std::make_shared<ChannelCurveGui>(curveWidget, set, channelIndex))
    {
        setText(0, QString::fromStdString(_name));
        _curve->setSnapshot(snapshot);
    }

    const std::string& name() const
    {
        return _name;
    }

    const ChannelCurveGuiPtr& curve() const
    {
        return _curve;
    }

    void setChannel(const ChannelSampleSetConstPtr& set,
                    std::size_t channelIndex)
    {
        const std::string& name = set->channel(channelIndex).name();
        if (name != _name) {
            _name = name;
            setText(0, QString::fromStdString(name));
            _curve->setName(text(0));
        }
        _curve->setChannel(set, channelIndex);
    }

private:
    std::string _name;
    ChannelCurveGuiPtr _curve;
};

bool
ChannelCurveEditorContext::isChannelHost(const NodePtr& node)
{
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

    return dynamic_cast<ChannelNode*>(effect.get()) || dynamic_cast<ChannelNetwork*>(effect.get());
}

ChannelCurveEditorContext::ChannelCurveEditorContext(CurveWidget* curveWidget,
                                                     QTreeWidget* tree,
                                                     const NodeGuiPtr& nodeGui,
                                                     const NodePtr& node,
                                                     bool editorShown)
    : QObject()
    , _curveWidget(curveWidget)
    , _tree(tree)
    , _nodeGui(nodeGui)
    , _node(node)
    , _followed()
    , _nodeItem(nullptr)
    , _channelsItem(new QTreeWidgetItem(kChannelsItemType))
    , _rows()
    , _subscription()
    , _published()
    , _snapshot(std::make_shared<ChannelPlotSnapshot>(curveWidget))
    , _slowCookTimer()
    , _progressTimer()
    , _missingOutputTimer()
    , _selectedWhileDetached()
    , _groupSelectedWhileDetached(false)
    , _editorShown(editorShown)
    , _visible(true)
    , _showsCooking(false)
    , _outputMissing(false)
    , _shownPercent(-1)
    , _progressPending(false)
{
    _slowCookTimer.setSingleShot(true);
    _slowCookTimer.setInterval(kSlowCookMs);
    QObject::connect(&_slowCookTimer, SIGNAL(timeout()), this, SLOT(onCookIsSlow()));
    _progressTimer.setSingleShot(true);
    _progressTimer.setInterval(kProgressTextMs);
    QObject::connect(&_progressTimer, SIGNAL(timeout()), this, SLOT(onProgressTimeout()));
    _missingOutputTimer.setSingleShot(true);
    _missingOutputTimer.setInterval(kMissingOutputPollMs);
    QObject::connect(&_missingOutputTimer, SIGNAL(timeout()), this, SLOT(refreshSubscription()));
    refreshState();
    refreshSubscription();
}

ChannelCurveEditorContext::~ChannelCurveEditorContext()
{
    _subscription.reset();
    for (ChannelTreeItem* row : _rows) {
        _curveWidget->removeCurve(row->curve().get());
    }
    const QSignalBlocker blocker(_tree);
    _channelsItem.reset();
}

void
ChannelCurveEditorContext::attach(QTreeWidgetItem* nodeItem)
{
    const QSignalBlocker blocker(_tree);

    _nodeItem = nodeItem;
    nodeItem->insertChild(0, _channelsItem.get());
    _channelsItem->setExpanded(true);
    _channelsItem->setHidden(!_visible);
    if (_visible) {
        nodeItem->setHidden(false);
        nodeItem->setExpanded(true);
    }
    _channelsItem->setSelected(_groupSelectedWhileDetached);
    for (ChannelTreeItem* row : _selectedWhileDetached) {
        row->setSelected(true);
        row->curve()->setVisible(_visible);
    }
    _groupSelectedWhileDetached = false;
    _selectedWhileDetached.clear();
    _curveWidget->update();
}

void
ChannelCurveEditorContext::detach()
{
    if (!_nodeItem) {
        return;
    }
    const QSignalBlocker blocker(_tree);
    // An item out of the tree forgets that it was selected.
    _groupSelectedWhileDetached = _channelsItem->isSelected();
    for (ChannelTreeItem* row : _rows) {
        if (row->isSelected()) {
            _selectedWhileDetached.push_back(row);
        }
    }
    _nodeItem->removeChild(_channelsItem.get());
    _nodeItem = nullptr;
}

void
ChannelCurveEditorContext::setVisible(bool visible)
{
    if (_nodeItem) {
        _channelsItem->setHidden(!visible);
        _nodeItem->setHidden(!visible);
    }
    if (visible == _visible) {
        return;
    }
    _visible = visible;
    for (ChannelTreeItem* row : _rows) {
        row->curve()->setVisible(visible && row->isSelected());
    }
    _curveWidget->update();
    refreshSubscription();
}

void
ChannelCurveEditorContext::setEditorShown(bool shown)
{
    if (shown != _editorShown) {
        _editorShown = shown;
        refreshSubscription();
    }
}

void
ChannelCurveEditorContext::clearSelection()
{
    const QSignalBlocker blocker(_tree);

    _channelsItem->setSelected(false);
    for (ChannelTreeItem* row : _rows) {
        row->setSelected(false);
    }
}

bool
ChannelCurveEditorContext::ownsItem(const QTreeWidgetItem* item) const
{
    return item && ((item == _channelsItem.get()) || (item->parent() == _channelsItem.get()));
}

bool
ChannelCurveEditorContext::recursiveSelect(QTreeWidgetItem* item,
                                           std::vector<CurveGuiPtr>* curves)
{
    if (item->type() == kChannelItemType) {
        item->setSelected(true);
        if (!item->isHidden() && !item->parent()->isHidden()) {
            curves->push_back(static_cast<ChannelTreeItem*>(item)->curve());
        }

        return true;
    }
    if (item->type() != kChannelsItemType) {
        return false;
    }
    item->setSelected(true);
    for (int i = 0; i < item->childCount(); ++i) {
        recursiveSelect(item->child(i), curves);
    }

    return true;
}

NodePtr
ChannelCurveEditorContext::findNodeToFollow() const
{
    const NodePtr node = _node.lock();
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (ChannelNetwork* network = dynamic_cast<ChannelNetwork*>(effect.get())) {
        return network->getResultNode();
    }

    return effect ? node : NodePtr();
}

void
ChannelCurveEditorContext::refreshSubscription()
{
    _missingOutputTimer.stop();
    if (!_editorShown || !_visible) {
        _subscription.reset();

        return;
    }
    const NodePtr followed = findNodeToFollow();
    const NodePtr previous = _followed.lock();
    const bool outputMissing = !followed && _node.lock();
    if (outputMissing) {
        // Nothing tells of an Output node being created or restored inside the network.
        _missingOutputTimer.start();
    }
    if (outputMissing != _outputMissing) {
        _outputMissing = outputMissing;
        if (outputMissing) {
            _published = ChannelCookScheduler::Published();
            showChannels(std::make_shared<ChannelSampleSet>());
        }
        refreshState();
    }
    if ((followed != previous) || !followed) {
        _subscription.reset();
        if (previous) {
            QObject::disconnect(previous.get(), SIGNAL(deactivated(bool)), this, SLOT(onFollowedDeactivated()));
        }
        _followed = followed;
        if (followed) {
            QObject::connect(followed.get(), SIGNAL(deactivated(bool)), this, SLOT(onFollowedDeactivated()));
        }
    }
    if (!followed || _subscription) {
        return;
    }
    const AppInstancePtr app = followed->getApp();
    ChannelCookScheduler* const scheduler = app ? app->getChannelCookScheduler() : nullptr;
    if (scheduler) {
        _subscription = scheduler->subscribe(followed, [this]() { onPublished(); });
        onPublished();
    }
}

void
ChannelCurveEditorContext::onFollowedDeactivated()
{
    // The node still counts as active while it says it is going.
    QMetaObject::invokeMethod(this, "refreshSubscription", Qt::QueuedConnection);
}

void
ChannelCurveEditorContext::onCookIsSlow()
{
    _showsCooking = true;
    refreshState();
}

void
ChannelCurveEditorContext::onProgressTimeout()
{
    if (_progressPending) {
        _progressPending = false;
        refreshState();
    }
}

void
ChannelCurveEditorContext::onPublished()
{
    const NodePtr followed = _followed.lock();
    const AppInstancePtr app = followed ? followed->getApp() : AppInstancePtr();
    ChannelCookScheduler* const scheduler = app ? app->getChannelCookScheduler() : nullptr;
    if (scheduler) {
        show(scheduler->published(followed));
    }
}

void
ChannelCurveEditorContext::show(const ChannelCookScheduler::Published& published)
{
    const ChannelSampleSetConstPtr shown = _published.set;
    _published = published;
    if (!_published.set) {
        _published.set = shown;
    } else if (_published.set != shown) {
        showChannels(_published.set);
    }
    if (!published.cooking) {
        _slowCookTimer.stop();
        _showsCooking = false;
    } else if (!_showsCooking && !_slowCookTimer.isActive()) {
        _slowCookTimer.start();
    }
    refreshState();
}

void
ChannelCurveEditorContext::showChannels(const ChannelSampleSetConstPtr& set)
{
    _published.set = set;
    bool sameNames = _rows.size() == set->channelCount();
    for (std::size_t i = 0; sameNames && (i < _rows.size()); ++i) {
        sameNames = _rows[i]->name() == set->channel(i).name();
    }
    if (sameNames) {
        for (std::size_t i = 0; i < _rows.size(); ++i) {
            _rows[i]->setChannel(set, i);
        }
    } else {
        rebuildRows(set);
    }
    _curveWidget->update();
}

void
ChannelCurveEditorContext::rebuildRows(const ChannelSampleSetConstPtr& set)
{
    const QSignalBlocker blocker(_tree);
    const bool autoScroll = _tree->hasAutoScroll();
    const int scroll = _tree->verticalScrollBar()->value();
    QTreeWidgetItem* const current = _tree->currentItem();
    bool currentMoved = false;
    _tree->setAutoScroll(false);

    std::unordered_map<std::string, ChannelTreeItem*> leftovers;
    for (ChannelTreeItem* row : _rows) {
        leftovers[row->name()] = row;
    }
    const std::size_t count = set->channelCount();
    std::vector<ChannelTreeItem*> rows(count, nullptr);
    for (std::size_t i = 0; i < count; ++i) {
        const std::unordered_map<std::string, ChannelTreeItem*>::iterator found = leftovers.find(set->channel(i).name());
        if (found != leftovers.end()) {
            rows[i] = found->second;
            leftovers.erase(found);
        }
    }
    if (_rows.size() == count) {
        // The published set carries names only, so a new name in the place of a missing one is taken for the same channel.
        for (std::size_t i = 0; i < count; ++i) {
            if (!rows[i] && leftovers.erase(_rows[i]->name())) {
                rows[i] = _rows[i];
            }
        }
    }
    for (const std::pair<const std::string, ChannelTreeItem*>& leftover : leftovers) {
        ChannelTreeItem* const row = leftover.second;
        _selectedWhileDetached.erase(std::remove(_selectedWhileDetached.begin(), _selectedWhileDetached.end(), row), _selectedWhileDetached.end());
        _curveWidget->removeCurve(row->curve().get());
        delete row;
    }
    for (std::size_t i = 0; i < count; ++i) {
        ChannelTreeItem* row = rows[i];
        const int position = static_cast<int>(i);
        if (!row) {
            row = new ChannelTreeItem(_curveWidget, _snapshot, set, i);
            rows[i] = row;
            _curveWidget->addCurveAndSetColor(row->curve());
            _channelsItem->insertChild(position, row);
            if (_channelsItem->isSelected()) {
                row->setSelected(true);
                row->curve()->setVisible(_visible);
            }
            continue;
        }
        row->setChannel(set, i);
        if (_channelsItem->child(position) != row) {
            const bool selected = row->isSelected();
            currentMoved = currentMoved || (row == current);
            _channelsItem->removeChild(row);
            _channelsItem->insertChild(position, row);
            row->setSelected(selected);
        }
    }
    _rows.swap(rows);

    if (currentMoved) {
        _tree->setCurrentItem(current, 0, QItemSelectionModel::NoUpdate);
    }
    _tree->verticalScrollBar()->setValue(scroll);
    _tree->setAutoScroll(autoScroll);
}

void
ChannelCurveEditorContext::refreshState()
{
    const bool failed = !_published.error.empty();
    const bool cooking = _published.cooking && _showsCooking;
    const QString error = QString::fromStdString(_published.error);
    int percent = -1;
    if (cooking) {
        percent = static_cast<int>(std::floor(_published.progress * 100.));
        if ((_shownPercent >= 0) && (percent != _shownPercent)) {
            if (_progressTimer.isActive()) {
                percent = _shownPercent;
                _progressPending = true;
            } else {
                _progressTimer.start();
            }
        }
    } else {
        _progressPending = false;
    }
    _shownPercent = percent;

    QString text = tr("Channels");
    if (cooking) {
        text = tr("Channels (cooking %1%)").arg(percent);
    } else if (failed) {
        text = tr("Channels (error: %1)").arg(error.simplified());
    } else if (_outputMissing) {
        text = tr("Channels (no Output node)");
    }

    const QSignalBlocker blocker(_tree);
    _channelsItem->setText(0, text);
    _channelsItem->setData(0, Qt::ForegroundRole, (failed && !cooking) ? QVariant(QColor(Qt::red)) : QVariant());
    _channelsItem->setToolTip(0, failed ? convertFromPlainText(error, WhiteSpaceNormal) : QString());

    bool changed = false;
    for (ChannelTreeItem* row : _rows) {
        if (row->curve()->isOutdated() != (cooking || failed)) {
            row->curve()->setOutdated(cooking || failed);
            changed = true;
        }
    }
    if (changed) {
        if (!cooking && !failed) {
            _snapshot->release();
        }
        _curveWidget->update();
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_ChannelCurveEditorContext.cpp"
