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

#include "CurveNetEditorContext.h"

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
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"
#include "Engine/Utils.h"

#include "Gui/CurveNetCurveGui.h"
#include "Gui/CurveWidget.h"

NATRON_NAMESPACE_ENTER

// A cook shorter than this shows no state, so dragging a parameter does not make the plots flicker.
static const int kSlowCookMs = 100;

static const int kMissingOutputPollMs = 500;

// Every change of the progress text repaints the tree: faster than this it costs the main thread
// more than it tells.
static const int kProgressTextMs = 100;

// Each new demand cancels the cooks of the last, so while a drag crosses block after block the
// demand changes at most this often.
static const int kViewDemandMs = 100;

static const int kCurvesItemType = QTreeWidgetItem::UserType + 101;
static const int kCurveItemType = QTreeWidgetItem::UserType + 102;

class CurveNetTreeItem
    : public QTreeWidgetItem {
public:
    CurveNetTreeItem(CurveWidget* curveWidget,
                     const CurveNetSampleSetConstPtr& set,
                     std::size_t sampledCurveIndex)
        : QTreeWidgetItem(kCurveItemType)
        , _name(set->curve(sampledCurveIndex).name())
        , _curve(std::make_shared<CurveNetCurveGui>(curveWidget, set, sampledCurveIndex))
    {
        setText(0, QString::fromStdString(_name));
    }

    const std::string& name() const
    {
        return _name;
    }

    const CurveNetCurveGuiPtr& curve() const
    {
        return _curve;
    }

    void setSampledCurve(const CurveNetSampleSetConstPtr& set,
                         std::size_t sampledCurveIndex)
    {
        const std::string& name = set->curve(sampledCurveIndex).name();
        if (name != _name) {
            _name = name;
            setText(0, QString::fromStdString(name));
            _curve->setName(text(0));
            _curve->setColor(CurveWidget::colourForName(name));
        }
        _curve->setSampledCurve(set, sampledCurveIndex);
    }

private:
    std::string _name;
    CurveNetCurveGuiPtr _curve;
};

CurveNetEditorContext::CurveNetEditorContext(CurveWidget* curveWidget,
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
    , _curvesItem(new QTreeWidgetItem(kCurvesItemType))
    , _rows()
    , _subscription()
    , _published()
    , _slowCookTimer()
    , _progressTimer()
    , _missingOutputTimer()
    , _viewDemandTimer()
    , _viewFrames()
    , _viewColumns(0)
    , _viewDemand()
    , _selectedWhileDetached()
    , _groupSelectedWhileDetached(false)
    , _editorShown(editorShown)
    , _visible(true)
    , _showsCooking(false)
    , _outputMissing(false)
    , _shownPercent(-1)
    , _progressPending(false)
    , _network()
    , _editorWatch(-1)
    , _followedBefore(false)
    , _reframePending(false)
    , _showsViewerInput(false)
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
    _viewDemandTimer.setSingleShot(true);
    _viewDemandTimer.setInterval(kViewDemandMs);
    QObject::connect(&_viewDemandTimer, SIGNAL(timeout()), this, SLOT(onViewDemandTimeout()));
    QObject::connect(_curveWidget, SIGNAL(visibleFramesChanged()), this, SLOT(onVisibleFramesChanged()));
    double left = 0., right = 0.;
    if (_curveWidget->visibleFrames(&left, &right)) {
        _viewFrames = CurveNetDemand::frames(left, right);
        _viewColumns = _curveWidget->width();
    }
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (CurveNetwork* network = dynamic_cast<CurveNetwork*>(effect.get())) {
        _network = effect;
        _showsViewerInput = true;
        _editorWatch = network->watchEditorNode([this]() { refreshSubscription(); });
    }
    refreshState();
    refreshSubscription();
}

CurveNetEditorContext::~CurveNetEditorContext()
{
    if (CurveNetwork* network = dynamic_cast<CurveNetwork*>(_network.lock().get())) {
        network->unwatchEditorNode(_editorWatch);
    }
    _subscription.reset();
    for (CurveNetTreeItem* row : _rows) {
        _curveWidget->removeCurve(row->curve().get());
    }
    const QSignalBlocker blocker(_tree);
    _curvesItem.reset();
}

void
CurveNetEditorContext::attach(QTreeWidgetItem* nodeItem)
{
    const QSignalBlocker blocker(_tree);

    _nodeItem = nodeItem;
    nodeItem->insertChild(0, _curvesItem.get());
    _curvesItem->setExpanded(true);
    _curvesItem->setHidden(!_visible);
    if (_visible) {
        nodeItem->setHidden(false);
        nodeItem->setExpanded(true);
    }
    _curvesItem->setSelected(_groupSelectedWhileDetached);
    for (CurveNetTreeItem* row : _selectedWhileDetached) {
        row->setSelected(true);
        refreshShown(row);
    }
    _groupSelectedWhileDetached = false;
    _selectedWhileDetached.clear();
    _curveWidget->update();
}

void
CurveNetEditorContext::detach()
{
    if (!_nodeItem) {
        return;
    }
    const QSignalBlocker blocker(_tree);
    // An item out of the tree forgets that it was selected.
    _groupSelectedWhileDetached = _curvesItem->isSelected();
    for (CurveNetTreeItem* row : _rows) {
        if (row->isSelected()) {
            _selectedWhileDetached.push_back(row);
        }
    }
    _nodeItem->removeChild(_curvesItem.get());
    _nodeItem = nullptr;
}

void
CurveNetEditorContext::setVisible(bool visible)
{
    if (_nodeItem) {
        _curvesItem->setHidden(!visible);
        _nodeItem->setHidden(!visible);
    }
    if (visible == _visible) {
        return;
    }
    _visible = visible;
    for (CurveNetTreeItem* row : _rows) {
        refreshShown(row);
    }
    _curveWidget->update();
    refreshSubscription();
}

void
CurveNetEditorContext::refreshShown(CurveNetTreeItem* row) const
{
    const bool shownUnselected = _visible && _showsViewerInput;
    row->curve()->setShownUnselected(shownUnselected);
    row->curve()->setVisible(shownUnselected || (_visible && row->isSelected()));
}

void
CurveNetEditorContext::setEditorShown(bool shown)
{
    if (shown != _editorShown) {
        _editorShown = shown;
        refreshSubscription();
    }
}

void
CurveNetEditorContext::clearSelection()
{
    const QSignalBlocker blocker(_tree);

    _curvesItem->setSelected(false);
    for (CurveNetTreeItem* row : _rows) {
        row->setSelected(false);
    }
}

bool
CurveNetEditorContext::ownsItem(const QTreeWidgetItem* item) const
{
    return item && ((item == _curvesItem.get()) || (item->parent() == _curvesItem.get()));
}

bool
CurveNetEditorContext::hasSelection() const
{
    if (_curvesItem->isSelected()) {
        return true;
    }

    return std::any_of(_rows.begin(), _rows.end(), [](const CurveNetTreeItem* row) { return row->isSelected(); });
}

bool
CurveNetEditorContext::recursiveSelect(QTreeWidgetItem* item,
                                       std::vector<CurveGuiPtr>* curves)
{
    if (item->type() == kCurveItemType) {
        item->setSelected(true);
        if (!item->isHidden() && !item->parent()->isHidden()) {
            curves->push_back(static_cast<CurveNetTreeItem*>(item)->curve());
        }

        return true;
    }
    if (item->type() != kCurvesItemType) {
        return false;
    }
    item->setSelected(true);
    for (int i = 0; i < item->childCount(); ++i) {
        recursiveSelect(item->child(i), curves);
    }

    return true;
}

NodePtr
CurveNetEditorContext::findNodeToFollow() const
{
    const NodePtr node = _node.lock();
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (CurveNetwork* network = dynamic_cast<CurveNetwork*>(effect.get())) {
        return network->getEditorNode();
    }

    return effect ? node : NodePtr();
}

void
CurveNetEditorContext::refreshSubscription()
{
    _missingOutputTimer.stop();
    if (!_editorShown || !_visible) {
        _subscription.reset();

        return;
    }
    const NodePtr followed = findNodeToFollow();
    const NodePtr previous = _followed.lock();
    CurveNetwork* const network = dynamic_cast<CurveNetwork*>(_network.lock().get());
    // A Curve Viewer with nothing in its shown input shows nothing rather than a missing Output.
    const bool outputMissing = !followed && _node.lock() && !(network && network->getCurveViewerNode());
    if (outputMissing) {
        // Nothing tells of an Output node being created or restored inside the network.
        _missingOutputTimer.start();
    }
    if (outputMissing != _outputMissing) {
        _outputMissing = outputMissing;
        if (outputMissing) {
            _published = CurveNetCookScheduler::Published();
            showCurves(std::make_shared<CurveNetSampleSet>());
        }
        refreshState();
    }
    if (followed != previous) {
        _reframePending = followed && _followedBefore;
        if (!followed && !outputMissing) {
            _published = CurveNetCookScheduler::Published();
            showCurves(std::make_shared<CurveNetSampleSet>());
            refreshState();
        }
    }
    _followedBefore = _followedBefore || followed;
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
    CurveNetCookScheduler* const scheduler = app ? app->getCurveNetCookScheduler() : nullptr;
    if (scheduler) {
        const ProjectPtr project = app->getProject();
        double projectStart = 1., projectEnd = 1.;
        if (project) {
            project->getFrameRange(&projectStart, &projectEnd);
            // Whether a view is cooked apart, and at what step, depends on the project range.
            QObject::connect(project.get(), &Project::frameRangeChanged, this, &CurveNetEditorContext::onProjectFrameRangeChanged, Qt::UniqueConnection);
        }
        _viewDemand = curveNetViewDemand(_viewFrames, CurveNetDemand::frames(projectStart, projectEnd), CurveNetDemand(), _viewColumns);
        _subscription = scheduler->subscribe(followed, [this]() { onPublished(); }, _viewDemand);
        onPublished();
    }
}

double
curveNetViewStep(double span,
                 int columns)
{
    if ((columns <= 0) || !std::isfinite(span) || !(span > columns)) {
        return 1.;
    }
    const double step = std::exp2(std::ceil(std::log2(span / columns)));

    return std::isfinite(step) ? step : 1.;
}

CurveNetDemand
curveNetViewDemand(const CurveNetDemand& view,
                   const CurveNetDemand& project,
                   const CurveNetDemand& current,
                   int columns)
{
    if (view.isEmpty() || !std::isfinite(view.startFrame) || !std::isfinite(view.endFrame)) {
        return current;
    }
    if (!project.isEmpty() && (view.startFrame >= project.startFrame) && (view.endFrame <= project.endFrame)) {
        return current;
    }
    const double span = view.endFrame - view.startFrame;
    const double step = curveNetViewStep(span, columns);
    // Frames cooked apart from the project range leave those between the two uncooked.
    const CurveNetDemand covered = CurveNetCookScheduler::isCookedApart(current, project) ? current : project.united(current);
    if (!current.isEmpty() && (current.step <= step) && (view.startFrame >= covered.startFrame) && (view.endFrame <= covered.endFrame)) {
        return current;
    }
    double block = kCurveNetViewMinBlockFrames;
    if (span > block) {
        block = std::exp2(std::ceil(std::log2(span)));
        if (!std::isfinite(block)) {
            return current;
        }
    }

    return view.strided(step).roundedToBlocks(block);
}

void
CurveNetEditorContext::setViewFrames(double left,
                                     double right,
                                     int columns)
{
    _viewFrames = CurveNetDemand::frames(left, right);
    _viewColumns = (columns > 0) ? columns : _curveWidget->width();
    const NodePtr followed = _followed.lock();
    const AppInstancePtr app = followed ? followed->getApp() : AppInstancePtr();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!_subscription || !project) {
        return;
    }
    double projectStart = 1., projectEnd = 1.;
    project->getFrameRange(&projectStart, &projectEnd);
    _viewDemand = curveNetViewDemand(_viewFrames, CurveNetDemand::frames(projectStart, projectEnd), _viewDemand, _viewColumns);
    _subscription->setExtraDemand(_viewDemand);
}

void
CurveNetEditorContext::onVisibleFramesChanged()
{
    if (!_viewDemandTimer.isActive()) {
        onViewDemandTimeout();
        _viewDemandTimer.start();
    }
}

void
CurveNetEditorContext::onViewDemandTimeout()
{
    double left = 0., right = 0.;
    if (_curveWidget->visibleFrames(&left, &right)) {
        setViewFrames(left, right);
    }
}

void
CurveNetEditorContext::onProjectFrameRangeChanged(int /*first*/,
                                                  int /*last*/)
{
    if (!_viewFrames.isEmpty()) {
        setViewFrames(_viewFrames.startFrame, _viewFrames.endFrame, _viewColumns);
    }
}

void
CurveNetEditorContext::onFollowedDeactivated()
{
    // The node still counts as active while it says it is going.
    QMetaObject::invokeMethod(this, "refreshSubscription", Qt::QueuedConnection);
}

void
CurveNetEditorContext::onCookIsSlow()
{
    _showsCooking = true;
    refreshState();
}

void
CurveNetEditorContext::onProgressTimeout()
{
    if (_progressPending) {
        _progressPending = false;
        refreshState();
    }
}

void
CurveNetEditorContext::onPublished()
{
    const NodePtr followed = _followed.lock();
    const AppInstancePtr app = followed ? followed->getApp() : AppInstancePtr();
    CurveNetCookScheduler* const scheduler = app ? app->getCurveNetCookScheduler() : nullptr;
    if (scheduler) {
        show(_subscription ? _subscription->published() : scheduler->published(followed));
    }
}

void
CurveNetEditorContext::show(const CurveNetCookScheduler::Published& published)
{
    const CurveNetSampleSetConstPtr shown = _published.set;
    const CurveNetSampleSetConstPtr shownView = _published.viewSet;
    _published = published;
    if (!_published.viewSet && published.cooking) {
        // Until the frames of a new view come, those of the last one are still exact where they are.
        _published.viewSet = shownView;
    }
    if (!_published.set) {
        _published.set = shown;
    } else if (_published.set != shown) {
        showCurves(_published.set);
    }
    if (_published.viewSet != shownView) {
        for (CurveNetTreeItem* row : _rows) {
            row->curve()->setViewSet(_published.viewSet);
        }
        _curveWidget->update();
    }
    if (!published.cooking) {
        _slowCookTimer.stop();
        _showsCooking = false;
    } else if (!_showsCooking && !_slowCookTimer.isActive()) {
        _slowCookTimer.start();
    }
    refreshState();
    if (_reframePending && published.set && !published.cooking) {
        _reframePending = false;
        frameShownCurves();
    }
}

void
CurveNetEditorContext::frameShownCurves()
{
    std::vector<CurveGuiPtr> shown;
    std::vector<CurveGuiPtr> all;
    for (CurveNetTreeItem* row : _rows) {
        all.push_back(row->curve());
        if (row->curve()->isVisible()) {
            shown.push_back(row->curve());
        }
    }
    if (!all.empty()) {
        _curveWidget->centerOn(shown.empty() ? all : shown, false);
    }
}

void
CurveNetEditorContext::showCurves(const CurveNetSampleSetConstPtr& set)
{
    _published.set = set;
    bool sameNames = _rows.size() == set->curveCount();
    for (std::size_t i = 0; sameNames && (i < _rows.size()); ++i) {
        sameNames = _rows[i]->name() == set->curve(i).name();
    }
    if (sameNames) {
        for (std::size_t i = 0; i < _rows.size(); ++i) {
            _rows[i]->setSampledCurve(set, i);
        }
    } else {
        rebuildRows(set);
    }
    _curveWidget->update();
}

void
CurveNetEditorContext::rebuildRows(const CurveNetSampleSetConstPtr& set)
{
    const QSignalBlocker blocker(_tree);
    const bool autoScroll = _tree->hasAutoScroll();
    const int scroll = _tree->verticalScrollBar()->value();
    QTreeWidgetItem* const current = _tree->currentItem();
    bool currentMoved = false;
    _tree->setAutoScroll(false);

    std::unordered_map<std::string, CurveNetTreeItem*> leftovers;
    for (CurveNetTreeItem* row : _rows) {
        leftovers[row->name()] = row;
    }
    const std::size_t count = set->curveCount();
    std::vector<CurveNetTreeItem*> rows(count, nullptr);
    for (std::size_t i = 0; i < count; ++i) {
        const std::unordered_map<std::string, CurveNetTreeItem*>::iterator found = leftovers.find(set->curve(i).name());
        if (found != leftovers.end()) {
            rows[i] = found->second;
            leftovers.erase(found);
        }
    }
    if (_rows.size() == count) {
        // The published set carries names only, so a new name in the place of a missing one is taken for the same curve.
        for (std::size_t i = 0; i < count; ++i) {
            if (!rows[i] && leftovers.erase(_rows[i]->name())) {
                rows[i] = _rows[i];
            }
        }
    }
    for (const std::pair<const std::string, CurveNetTreeItem*>& leftover : leftovers) {
        CurveNetTreeItem* const row = leftover.second;
        _selectedWhileDetached.erase(std::remove(_selectedWhileDetached.begin(), _selectedWhileDetached.end(), row), _selectedWhileDetached.end());
        _curveWidget->removeCurve(row->curve().get());
        delete row;
    }
    for (std::size_t i = 0; i < count; ++i) {
        CurveNetTreeItem* row = rows[i];
        const int position = static_cast<int>(i);
        if (!row) {
            row = new CurveNetTreeItem(_curveWidget, set, i);
            row->curve()->setViewSet(_published.viewSet);
            rows[i] = row;
            _curveWidget->addCurveWithNamedColor(row->curve(), row->name());
            _curvesItem->insertChild(position, row);
            if (_curvesItem->isSelected()) {
                row->setSelected(true);
            }
            refreshShown(row);
            continue;
        }
        row->setSampledCurve(set, i);
        if (_curvesItem->child(position) != row) {
            const bool selected = row->isSelected();
            currentMoved = currentMoved || (row == current);
            _curvesItem->removeChild(row);
            _curvesItem->insertChild(position, row);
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
CurveNetEditorContext::refreshState()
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

    QString text = tr("Curves");
    if (cooking) {
        text = tr("Curves (cooking %1%)").arg(percent);
    } else if (failed) {
        text = tr("Curves (error: %1)").arg(error.simplified());
    } else if (_outputMissing) {
        text = tr("Curves (no Output node)");
    }

    const QSignalBlocker blocker(_tree);
    _curvesItem->setText(0, text);
    _curvesItem->setData(0, Qt::ForegroundRole, (failed && !cooking) ? QVariant(QColor(Qt::red)) : QVariant());
    _curvesItem->setToolTip(0, failed ? convertFromPlainText(error, WhiteSpaceNormal) : QString());

    bool changed = false;
    for (CurveNetTreeItem* row : _rows) {
        // After an error the row text and tooltip say so; the last good curves draw as they are.
        if (row->curve()->isOutdated() != cooking) {
            row->curve()->setOutdated(cooking);
            changed = true;
        }
    }
    if (changed) {
        _curveWidget->update();
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_CurveNetEditorContext.cpp"
