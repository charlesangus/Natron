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

#include "ViewerTab.h"
#include "ViewerTabPrivate.h"

#include <algorithm>
#include <cassert>
#include <cfloat>
#include <climits>
#include <cmath>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <QDebug>
#include <QPointer>
#include <QSignalBlocker>
#include <QTimer>
#include <QUndoCommand>

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QMenu>
#include <QPalette>
#include <QSlider>
#include <QVBoxLayout>
#include <QWidgetAction>

#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoAttribPaint.h"
#include "Engine/Nodes/Geometry/GeoPin.h"
#include "Engine/Nodes/Loop/GeoSolverCache.h"
#include "Engine/Nodes/Scene/GeoTexturePaint.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneReparentNode.h"
#include "Engine/Nodes/Scene/TexturePaintBase.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/OutputSchedulerThread.h" // RenderEngine
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/UndoGesture.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "Serialization/NodeSerialization.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/Button.h"
#include "Gui/ChannelsComboBox.h"
#include "Gui/ClickableLabel.h"
#include "Gui/GeoDisplay.h"
#include "Gui/GeoGroupList.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/GuiDensity.h"
#include "Gui/InfoViewerWidget.h"
#include "Gui/Label.h"
#include "Gui/LineEdit.h"
#include "Gui/ModalDialogGuard.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/NodeViewerContext.h"
#include "Gui/OverflowBar.h"
#include "Gui/ScaleSliderQWidget.h"
#include "Gui/SceneBreadcrumbBar.h"
#include "Gui/SceneDisplayBar.h"
#include "Gui/SceneSelectionActions.h"
#include "Gui/SceneToolBar.h"
#include "Gui/SceneTopBar.h"
#include "Gui/SceneTransformTarget.h"
#include "Gui/SceneViewport.h"
#include "Gui/SequenceFileDialog.h"
#include "Gui/SpinBox.h"
#include "Gui/ThemedIcon.h"
#include "Gui/TimeLineGui.h"
#include "Gui/UndoHistory.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerZoomLadder.h"

#include <SequenceParsing.h>

NATRON_NAMESPACE_ENTER

namespace {

const char* const kViewerToolbarKnobNames[] = {
    kViewerParamEnableGain,
    kViewerParamGain,
    kViewerParamEnableGamma,
    kViewerParamGamma,
    kViewerParamCheckerboard,
    kViewerParamDisplay,
    kViewerParamView,
    kViewerParamLook,
    kViewerParamEnableViewerProcess,
    kViewerParamViewerProcess,
    kViewerParamProcessOutput,
    kViewerParamGainOrder,
    kViewerParamDisplayChannels,
    kViewerParamDisplayChannelsB,
    kViewerParamLayer,
    kViewerParamAlphaChannel,
    kViewerParamAInput,
    kViewerParamBInput,
    kViewerParamOperation,
    kViewerParamWipeCenter,
    kViewerParamWipeAmount,
    kViewerParamWipeAngle,
    kViewerParamActiveView,
    kViewerParamEnableFps,
    kViewerParamFps,
    kViewerParamInPoint,
    kViewerParamOutPoint,
    kViewerParamEnableUserRoI,
    kViewerParamUserRoIBottomLeft,
    kViewerParamUserRoISize,
    kViewerParamClipToFormat,
    kViewerParamFullFrame,
    kViewerParamEnableDownscale,
    kViewerParamDownscaleLevel,
    kViewerParamMaxSamples,
    kViewerParamRenderEverything,
    kViewerParamRefinementPaused,
    kViewerParamApplyCameraExposure,
    kViewerParamPolygonBudget,
    kViewerParamPolygonLimit,
    kViewerParamLoadBudget,
    kViewerParamLoadLimit,
    kViewerParamCountWholeScene,
    kViewerParamCullDistance,
    kViewerParamFractionDistance,
    kViewerParamFractionPercent,
    kViewerParamBudgetBoxes,
    kViewerParamMapSiblingOverlays,
    kViewerParamView3D,
    kViewerParamPlateEnabled,
    kViewerParamPlateInput,
    kViewerParamPlateOpacity,
    kViewerParamSdfAdaptivity,
    kViewerParamShaderShape,
    kViewerParamShaderRenderer,
    kViewerParamShaderResolution,
    kViewerParamShaderSamples,
    kViewerParamShaderUdimTile,
    kViewerParamShaderUdimAll,
    kViewerParamShaderSize,
    kViewerParamShaderEnvironment,
    kViewerParamShaderLightRotation,
    kViewerParamShaderLightTilt,
};

bool
isMarkerKnob(const std::string& name)
{
    static const std::set<std::string> names = []() {
        const std::vector<std::string> all = viewerMarkerKnobNames();

        return std::set<std::string>(all.begin(), all.end());
    }();

    return names.count(name) > 0;
}

// The knobs the toolbar shows and its undo steps record: its own, then the geometry marker knobs.
const std::vector<std::string>&
viewerKnobNames()
{
    static const std::vector<std::string> names = []() {
        std::vector<std::string> all(std::begin(kViewerToolbarKnobNames), std::end(kViewerToolbarKnobNames));
        const std::vector<std::string> markers = viewerMarkerKnobNames();
        all.insert(all.end(), markers.begin(), markers.end());
        all.push_back(kViewerParamVisualisers);
        all.push_back(kViewerParamShowVisualisers);

        return all;
    }();

    return names;
}

// One value per dimension: numbers for bool/int/double knobs, strings for string knobs.
struct ViewerKnobValues {
    std::vector<double> numbers;
    std::vector<std::string> strings;

    bool operator==(const ViewerKnobValues& other) const
    {
        return (numbers == other.numbers) && (strings == other.strings);
    }

    bool operator!=(const ViewerKnobValues& other) const
    {
        return !(*this == other);
    }
};

// The display, view, look and Viewer Process menus can hold a name their list lacks, which only the
// entry ID keeps.
KnobChoicePtr
displayTransformKnob(const KnobIPtr& knob)
{
    const std::string name = knob->getName();
    if ((name != kViewerParamDisplay) && (name != kViewerParamView) && (name != kViewerParamLook) && (name != kViewerParamViewerProcess)
        && (name != kViewerParamProcessOutput) && (name != kViewerParamGainOrder)) {
        return KnobChoicePtr();
    }

    return std::dynamic_pointer_cast<KnobChoice>(knob);
}

ViewerKnobValues
readViewerKnob(const KnobIPtr& knob)
{
    ViewerKnobValues values;
    if (KnobChoicePtr choice = displayTransformKnob(knob)) {
        values.strings.push_back(choice->getActiveEntry().id);

        return values;
    }
    const int nDims = knob->getDimension();

    for (int i = 0; i < nDims; ++i) {
        if (KnobStringBase* isString = dynamic_cast<KnobStringBase*>(knob.get())) {
            values.strings.push_back(isString->getValue(i));
        } else if (KnobBoolBase* isBool = dynamic_cast<KnobBoolBase*>(knob.get())) {
            values.numbers.push_back(isBool->getValue(i) ? 1. : 0.);
        } else if (KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(knob.get())) {
            values.numbers.push_back(isInt->getValue(i));
        } else if (KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(knob.get())) {
            values.numbers.push_back(isDouble->getValue(i));
        }
    }

    return values;
}

// Writes only the dimensions that differ from the knob's current values.
void
writeViewerKnob(const KnobIPtr& knob,
                const ViewerKnobValues& values)
{
    const ViewerKnobValues current = readViewerKnob(knob);

    if (KnobChoicePtr choice = displayTransformKnob(knob)) {
        if (!values.strings.empty() && (values != current)) {
            ViewerInstance::selectDisplayTransformEntry(choice, values.strings[0]);
        }

        return;
    }
    for (std::size_t i = 0; i < values.strings.size() && i < current.strings.size(); ++i) {
        if (values.strings[i] != current.strings[i]) {
            dynamic_cast<KnobStringBase*>(knob.get())->setValue(values.strings[i], ViewSpec::all(), (int)i);
        }
    }
    for (std::size_t i = 0; i < values.numbers.size() && i < current.numbers.size(); ++i) {
        if (values.numbers[i] == current.numbers[i]) {
            continue;
        }
        if (KnobBoolBase* isBool = dynamic_cast<KnobBoolBase*>(knob.get())) {
            isBool->setValue(values.numbers[i] != 0., ViewSpec::all(), (int)i);
        } else if (KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(knob.get())) {
            isInt->setValue((int)values.numbers[i], ViewSpec::all(), (int)i);
        } else if (KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(knob.get())) {
            isDouble->setValue(values.numbers[i], ViewSpec::all(), (int)i);
        }
    }
}

class ViewerKnobEdits {
public:
    explicit ViewerKnobEdits(const NodePtr& node)
        : _viewer(node ? dynamic_cast<ViewerInstance*>(node->getEffectInstance().get()) : 0)
    {
        if (_viewer) {
            _viewer->beginKnobEdits();
        }
    }

    ~ViewerKnobEdits()
    {
        if (_viewer) {
            _viewer->endKnobEdits();
        }
    }

private:
    ViewerInstance* _viewer;
};

/**
 * @brief An edit of the viewer's knobs from its toolbar. The first redo runs the edit and keeps
 * the before and after values of every viewer knob it changed; undo and redo write those back.
 **/
class ViewerKnobsCommand
    : public QUndoCommand,
      public UndoGestureMember {
public:
    ViewerKnobsCommand(const NodePtr& node,
                       const QString& text,
                       const std::function<void()>& apply,
                       quint64 gestureKey)
        : QUndoCommand(text)
        , UndoGestureMember()
        , _node(node)
        , _apply(apply)
        , _changes()
    {
        setGestureKey(gestureKey);
    }

    virtual void undo() OVERRIDE FINAL
    {
        write(false);
    }

    virtual void redo() OVERRIDE FINAL
    {
        if (!_apply) {
            write(true);

            return;
        }
        std::function<void()> apply;
        apply.swap(_apply);

        NodePtr node = _node.lock();
        if (!node) {
            setObsolete(true);

            return;
        }
        std::vector<ViewerKnobValues> before;
        const std::vector<std::string>& names = viewerKnobNames();
        for (std::size_t i = 0; i < names.size(); ++i) {
            KnobIPtr knob = node->getKnobByName(names[i]);
            before.push_back(knob ? readViewerKnob(knob) : ViewerKnobValues());
        }
        {
            ViewerKnobEdits edits(node);
            apply();
        }
        for (std::size_t i = 0; i < before.size(); ++i) {
            KnobIPtr knob = node->getKnobByName(viewerKnobNames()[i]);
            if (!knob) {
                continue;
            }
            ViewerKnobValues after = readViewerKnob(knob);
            if (after != before[i]) {
                _changes[(int)i] = std::make_pair(before[i], after);
            }
        }
        if (_changes.empty()) {
            setObsolete(true);
        }
    }

    virtual int id() const OVERRIDE FINAL
    {
        return kViewerKnobsCommandCompressionID;
    }

    virtual bool mergeWith(const QUndoCommand* command) OVERRIDE FINAL
    {
        const ViewerKnobsCommand* other = dynamic_cast<const ViewerKnobsCommand*>(command);

        if (!other || (other->id() != id()) || !inSameGestureAs(*other) || (other->_node.lock() != _node.lock())) {
            return false;
        }
        for (Changes::const_iterator it = other->_changes.begin(); it != other->_changes.end(); ++it) {
            Changes::iterator found = _changes.find(it->first);
            if (found == _changes.end()) {
                _changes.insert(*it);
            } else {
                found->second.second = it->second.second;
            }
        }

        return true;
    }

private:
    void write(bool after)
    {
        NodePtr node = _node.lock();

        if (!node) {
            return;
        }
        ViewerKnobEdits edits(node);
        for (Changes::const_iterator it = _changes.begin(); it != _changes.end(); ++it) {
            KnobIPtr knob = node->getKnobByName(viewerKnobNames()[it->first]);
            if (knob) {
                writeViewerKnob(knob, after ? it->second.second : it->second.first);
            }
        }
    }

    typedef std::map<int, std::pair<ViewerKnobValues, ViewerKnobValues>> Changes;

    NodeWPtr _node;
    std::function<void()> _apply;
    Changes _changes;
};

} // anon namespace

NATRON_NAMESPACE_ANONYMOUS_ENTER

std::string
primPathOf(const NodePtr& node)
{
    KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kSceneParamPrimPath));

    return knob ? knob->getValue() : std::string();
}

/**
 * @brief The USDCamera node upstream of node whose prim ends up at primPath in node's scene. A
 * reparenting node moves its inputs' prims, so the path is looked for in its inputs where it
 * came from (SceneReparentNode::mapToInputPath()).
 **/
NodePtr
findCameraNode(const NodePtr& node,
               const std::string& primPath,
               std::set<Node*>* visited)
{
    if (!node || primPath.empty() || !visited->insert(node.get()).second) {
        return NodePtr();
    }
    const bool disabled = node->isNodeDisabled();
    std::string inputPath = primPath;
    int inputs = node->getNInputs();
    if (!disabled) {
        if (node->getPluginID() == PLUGINID_NATRON_USDCAMERA) {
            return (primPathOf(node) == primPath) ? node : NodePtr();
        }
        if (const SceneReparentNode* reparent = dynamic_cast<const SceneReparentNode*>(node->getEffectInstance().get())) {
            inputPath = reparent->mapToInputPath(primPath);
            if (inputPath.empty()) {
                return NodePtr();
            }
            if (reparent->isWrapping()) {
                inputs = std::min(inputs, 1);
            }
        }
    }
    for (int i = 0; i < inputs; ++i) {
        NodePtr found = findCameraNode(node->getInput(i), inputPath, visited);
        if (found) {
            return found;
        }
    }

    return NodePtr();
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

static void
makeFullyQualifiedLabel(Node* node,
                        std::string* ret)
{
    NodeCollectionPtr parent = node->getGroup();
    NodeGroup* isParentGrp = dynamic_cast<NodeGroup*>( parent.get() );
    std::string toPreprend = node->getLabel();

    if (isParentGrp) {
        toPreprend.insert(0, "/");
    }
    ret->insert(0, toPreprend);
    if (isParentGrp) {
        makeFullyQualifiedLabel(isParentGrp->getNode().get(), ret);
    }
}

static void
addSpacer(OverflowBar* bar)
{
    bar->addSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_GROUP_GAP));
    QFrame* line = bar->addSeparator();
    line->setFrameShadow(QFrame::Raised);
    QPalette palette;
    palette.setColor(QPalette::WindowText, Qt::black);
    line->setPalette(palette);
    bar->addSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_GROUP_GAP));
}

namespace {

// A row's spin box as the overflow menu shows it: a box of its own that edits the row's box, with
// the check box that enables the row's box when there is one.
class SpinBoxStandIn
    : public QWidgetAction {
public:
    SpinBoxStandIn(SpinBox* box,
                   const QString& label,
                   OverflowBar* bar)
        : QWidgetAction(bar)
        , _box(box)
        , _enabler()
    {
        setText(label);
    }

    void setEnabler(QAbstractButton* enabler)
    {
        _enabler = enabler;
    }

protected:
    QWidget* createWidget(QWidget* parent) override
    {
        QWidget* row = new QWidget(parent);
        QHBoxLayout* layout = new QHBoxLayout(row);
        layout->setContentsMargins(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(1), TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(1));
        layout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
        layout->addWidget(new Label(text(), row));
        SpinBox* copy = new SpinBox(row);
        if (_box) {
            copy->copyStepsAndRangeFrom(*_box);
        }
        if (_enabler) {
            QCheckBox* enable = new QCheckBox(row);
            enable->setToolTip(_enabler->toolTip());
            layout->addWidget(enable);
            QPointer<QAbstractButton> enabler(_enabler);
            QPointer<QWidget> shown(row);
            // Toggling the enabler can change the box's value as well as its state.
            QObject::connect(enable, &QCheckBox::clicked, row, [this, enabler, shown]() {
                if (enabler) {
                    enabler->click();
                }
                if (shown) {
                    refreshCopy(shown);
                }
            });
        }
        layout->addWidget(copy);
        if (_box) {
            copy->setMinimumWidth(_box->minimumWidth());
            copy->setToolTip(_box->toolTip());
        }
        QPointer<SpinBox> box(_box);
        QPointer<SpinBox> source(copy);
        QObject::connect(copy, &SpinBox::valueChanged, row, [box, source](double value) {
            if (box && source) {
                // The viewer applies an edit only on the box's signal, and merges a gesture's
                // steps into one undo entry by the key the box reports.
                box->setValueAsEdit(value, source->getGestureKey());
            }
        });
        refreshCopy(row);

        return row;
    }

private:
    void refreshCopy(QWidget* row)
    {
        if (!_box) {
            return;
        }
        SpinBox* copy = row->findChild<SpinBox*>();
        if (copy) {
            QSignalBlocker blocker(copy);
            copy->setValue(_box->value());
            copy->setEnabled(_box->isEnabled());
        }
        QCheckBox* enable = row->findChild<QCheckBox*>();
        if (enable && _enabler) {
            enable->setChecked(_enabler->isChecked());
        }
    }

    QPointer<SpinBox> _box;
    QPointer<QAbstractButton> _enabler;
};

QAction*
makeComboStandIn(ComboBox* combo,
                 const QString& label,
                 OverflowBar* bar)
{
    QPointer<ComboBox> target(combo);
    QAction* action = makeChoiceStandIn(label, [target]() { return target ? target->itemTexts() : QStringList(); }, [target]() { return target ? target->activeIndex() : -1; }, [target](int index) {
                                            if (target) {
                                                target->setCurrentIndex(index);
                                            } }, bar);
    // The combo ignores picks while it or the item is disabled, so the menu offers neither.
    QPointer<QAction> folded(action);
    QObject::connect(bar->overflowMenu(), &QMenu::aboutToShow, action, [target, folded]() {
        if (target && folded) {
            folded->setEnabled(target->getEnabled_natron());
        }
    });
    QMenu* menu = action->menu();
    QObject::connect(menu, &QMenu::aboutToShow, menu, [target, menu]() {
        if (!target) {
            return;
        }
        const QList<QAction*> items = menu->actions();
        for (int i = 0; i < items.size(); ++i) {
            items[i]->setEnabled(target->isItemEnabled(i));
        }
    });

    return action;
}

// Widgets that only make sense side by side, such as a label and the box it names, fold as one.
QWidget*
makeRowGroup(const QList<QWidget*>& widgets,
             int spacing)
{
    QWidget* group = new QWidget();
    QHBoxLayout* layout = new QHBoxLayout(group);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(spacing);
    for (int i = 0; i < widgets.size(); ++i) {
        layout->addWidget(widgets[i]);
    }

    return group;
}

// A settings row: the bar inside the row's margins.
OverflowBar*
makeRowBar(QWidget* row,
           const QString& name,
           const QMargins& margins,
           int spacing,
           const QSize& buttonSize)
{
    QHBoxLayout* layout = new QHBoxLayout(row);
    layout->setContentsMargins(margins);
    layout->setSpacing(0);
    OverflowBar* bar = new OverflowBar(Qt::Horizontal, row);
    bar->setObjectName(name);
    bar->setSpacing(spacing);
    bar->setCentresAcross(false);
    bar->setOverflowButtonSize(buttonSize);
    layout->addWidget(bar);

    return bar;
}
} // namespace

ViewerTab::ViewerTab(const std::list<NodeGuiPtr> & existingNodesContext,
                     const std::list<NodeGuiPtr>& activePluginsContext,
                     Gui* gui,
                     ViewerInstance* node,
                     QWidget* parent)
    : QWidget(parent)
    , PanelWidget(this, gui)
    , _imp( new ViewerTabPrivate(this, node) )
{
    installEventFilter(this);

    std::string nodeName =  node->getNode()->getFullyQualifiedName();
    for (std::size_t i = 0; i < nodeName.size(); ++i) {
        if (nodeName[i] == '.') {
            nodeName[i] = '_';
        }
    }
    setScriptName(nodeName);
    std::string label;
    makeFullyQualifiedLabel(node->getNode().get(), &label);
    setLabel(label);

    NodePtr internalNode = node->getNode();
    QObject::connect( internalNode.get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onInternalNodeScriptNameChanged(QString)) );
    QObject::connect(internalNode.get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onInternalNodeLabelChanged(QString)));

    _imp->mainLayout = new QVBoxLayout(this);
    setLayout(_imp->mainLayout);
    _imp->mainLayout->setSpacing(0);
    _imp->mainLayout->setContentsMargins(0, 0, 0, 0);

    /*VIEWER SETTINGS*/

    /*1st row of buttons*/

    const int pixmapIconSize = TO_DPIX(NATRON_VIEWER_2D_BUTTON_ICON_SIZE);
    const QSize buttonSize(TO_DPIX(NATRON_VIEWER_2D_BUTTON_SIZE), TO_DPIY(NATRON_VIEWER_2D_BUTTON_SIZE));
    const QSize buttonIconSize(TO_DPIX(NATRON_VIEWER_2D_BUTTON_ICON_SIZE), TO_DPIY(NATRON_VIEWER_2D_BUTTON_ICON_SIZE));
    const int rowSpacing = TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING);
    const QMargins rowMargins(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(NATRON_DENSITY_TOOLBAR_SPACING),
                              TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(NATRON_DENSITY_TOOLBAR_SPACING));

    // The settings rows and the player row fold the controls that do not fit into a "»" menu, so
    // their widths never set how narrow the viewer pane can be.
    _imp->firstSettingsRow = new QWidget(this);
    OverflowBar* firstBar = makeRowBar(_imp->firstSettingsRow, QString::fromUtf8("viewerFirstRow"), rowMargins, rowSpacing, buttonSize);
    _imp->mainLayout->addWidget(_imp->firstSettingsRow);

    QIcon view3DIcon;
    appPTR->getIcon(NATRON_PIXMAP_3D_GROUPING, pixmapIconSize, &view3DIcon);

    _imp->view3DButton = new Button(view3DIcon, QString(), _imp->firstSettingsRow);
    _imp->view3DButton->setObjectName(QString::fromUtf8("viewer3DButton"));
    _imp->view3DButton->setFocusPolicy(Qt::NoFocus);
    _imp->view3DButton->setCheckable(true);
    _imp->view3DButton->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("View 3D: show the 3D scene of the viewed node in the viewer, instead of its image. Disabled for nodes without one."), NATRON_NAMESPACE::WhiteSpaceNormal));
    _imp->view3DButton->setFixedSize(buttonSize);
    _imp->view3DButton->setIconSize(buttonIconSize);
    QObject::connect(_imp->view3DButton, SIGNAL(clicked(bool)), this, SLOT(onView3DButtonClicked(bool)));
    firstBar->addButton(_imp->view3DButton, tr("View 3D"));

    _imp->layerChoice = new ComboBox(_imp->firstSettingsRow);
    _imp->layerChoice->setToolTip( QString::fromUtf8("<p><b>") + tr("Layer:") + QString::fromUtf8("</b></p><p>")
                                   + tr("The layer that the Viewer node will fetch upstream in the tree. "
                                        "The channels of the layer will be mapped to the RGBA channels of the viewer according to "
                                        "its number of channels. (e.g: UV would be mapped to RG)") + QString::fromUtf8("</p>") );
    QObject::connect( _imp->layerChoice, SIGNAL(currentIndexChanged(int)), this, SLOT(onLayerComboChanged(int)) );
    _imp->layerChoice->setElidedWidthWithTextToolTip(_imp->layerChoice->widthToFit(QStringList() << QString::fromUtf8("Color.Toto.RGBA")));
    _imp->layerChoice->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    firstBar->addWidget(_imp->layerChoice, makeComboStandIn(_imp->layerChoice, tr("Layer"), firstBar));

    _imp->alphaChannelChoice = new ComboBox(_imp->firstSettingsRow);
    _imp->alphaChannelChoice->setToolTip( QString::fromUtf8("<p><b>") + tr("Alpha channel:") + QString::fromUtf8("</b></p><p>")
                                          + tr("Select here a channel of any layer that will be used when displaying the "
                                               "alpha channel with the <b>Channels</b> choice on the right.") + QString::fromUtf8("</p>") );
    _imp->alphaChannelChoice->setElidedWidthWithTextToolTip(_imp->alphaChannelChoice->widthToFit(QStringList() << QString::fromUtf8("Color.alpha")));
    _imp->alphaChannelChoice->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    QObject::connect( _imp->alphaChannelChoice, SIGNAL(currentIndexChanged(int)), this, SLOT(onAlphaChannelComboChanged(int)) );
    firstBar->addWidget(_imp->alphaChannelChoice, makeComboStandIn(_imp->alphaChannelChoice, tr("Alpha Channel"), firstBar));

    _imp->viewerChannels = new ChannelsComboBox(_imp->firstSettingsRow);
    _imp->viewerChannels->setToolTip( QString::fromUtf8("<p><b>") + tr("Display Channels:") + QString::fromUtf8("</b></p><p>")
                                      + tr("The channels to display on the viewer.") + QString::fromUtf8("</p>") );
    firstBar->addWidget(_imp->viewerChannels, makeComboStandIn(_imp->viewerChannels, tr("Display Channels"), firstBar));
    _imp->viewerChannels->setFixedWidth(_imp->viewerChannels->widthToFit(QStringList() << QString::fromUtf8("Luminance")));
    _imp->viewerChannels->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    addSpacer(firstBar);

    QAction* lumiAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionLuminance, tr("Luminance").toStdString(), _imp->viewerChannels);
    QAction* rgbAction = new QAction(QIcon(), QString::fromUtf8("RGB"), _imp->viewerChannels);
    QAction* rAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionRed, "Red", _imp->viewerChannels);
    QAction* gAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionGreen, "Green", _imp->viewerChannels);
    QAction* bAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionBlue, "Blue", _imp->viewerChannels);
    QAction* aAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionAlpha, "Alpha", _imp->viewerChannels);
    QAction* matteAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionMatteOverlay, "Matte", _imp->viewerChannels);

    _imp->viewerChannels->addAction(lumiAction);
    _imp->viewerChannels->addAction(rgbAction);
    _imp->viewerChannels->addAction(rAction);
    _imp->viewerChannels->addAction(gAction);
    _imp->viewerChannels->addAction(bAction);
    _imp->viewerChannels->addAction(aAction);
    _imp->viewerChannels->addAction(matteAction);
    _imp->viewerChannels->setCurrentIndex(1);
    QObject::connect( _imp->viewerChannels, SIGNAL(currentIndexChanged(int)), this, SLOT(onViewerChannelsChanged(int)) );

    _imp->zoomCombobox = new ComboBox(_imp->firstSettingsRow);
    _imp->zoomCombobox->setToolTip( QString::fromUtf8("<p><b>") + tr("Zoom:") + QString::fromUtf8("</b></p>")
                                    + tr("The zoom applied to the image on the viewer.") + QString::fromUtf8("</p>") );


    // Keyboard shortcuts should be made visible to the user, not only in the shortcut editor, but also at logical places in the GUI.

    ActionWithShortcut* fitAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionFitViewer, "Fit", this);
    ActionWithShortcut* zoomInAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionZoomIn, "+", this);
    ActionWithShortcut* zoomOutAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionZoomOut, "-", this);
    ActionWithShortcut* level100Action = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionZoomLevel100, "100%", this);
    _imp->zoomCombobox->addAction(fitAction);
    _imp->zoomCombobox->addAction(zoomInAction);
    _imp->zoomCombobox->addAction(zoomOutAction);
    _imp->zoomCombobox->addSeparator();
    for (int percent : kViewerZoomPresetsPercent) {
        if (percent == 100) {
            _imp->zoomCombobox->addAction(level100Action);
        } else {
            _imp->zoomCombobox->addItem(QString::number(percent) + QLatin1Char('%'));
        }
    }
    _imp->zoomCombobox->setMaximumWidthFromText( QString::fromUtf8("100000%") );

    firstBar->addWidget(_imp->zoomCombobox, makeComboStandIn(_imp->zoomCombobox, tr("Zoom"), firstBar));

    QIcon lockIcon;
    appPTR->getIcon(NATRON_PIXMAP_UNLOCKED, NATRON_PIXMAP_LOCKED, pixmapIconSize, &lockIcon);

    _imp->syncViewerButton = new Button(lockIcon, QString(), _imp->firstSettingsRow);
    _imp->syncViewerButton->setCheckable(true);
    _imp->syncViewerButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("When enabled, all viewers will be synchronized to the same portion of the image in the viewport."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->syncViewerButton->setFixedSize(buttonSize);
    _imp->syncViewerButton->setIconSize(buttonIconSize);
    _imp->syncViewerButton->setFocusPolicy(Qt::NoFocus);
    QObject::connect( _imp->syncViewerButton, SIGNAL(clicked(bool)), this, SLOT(onSyncViewersButtonPressed(bool)) );
    firstBar->addButton(_imp->syncViewerButton, tr("Sync Viewers"));

    _imp->centerViewerButton = new Button(_imp->firstSettingsRow);
    _imp->centerViewerButton->setFocusPolicy(Qt::NoFocus);
    _imp->centerViewerButton->setFixedSize(buttonSize);
    _imp->centerViewerButton->setIconSize(buttonIconSize);
    firstBar->addButton(_imp->centerViewerButton, tr("Fit Image"));

    addSpacer(firstBar);

    _imp->clipToProjectFormatButton = new Button(_imp->firstSettingsRow);
    _imp->clipToProjectFormatButton->setFocusPolicy(Qt::NoFocus);
    _imp->clipToProjectFormatButton->setFixedSize(buttonSize);
    _imp->clipToProjectFormatButton->setIconSize(buttonIconSize);
    _imp->clipToProjectFormatButton->setCheckable(true);
    _imp->clipToProjectFormatButton->setChecked(true);
    _imp->clipToProjectFormatButton->setDown(true);
    firstBar->addButton(_imp->clipToProjectFormatButton, tr("Clip To Format"));

    _imp->fullFrameProcessingButton = new Button(_imp->firstSettingsRow);
    _imp->fullFrameProcessingButton->setFocusPolicy(Qt::NoFocus);
    _imp->fullFrameProcessingButton->setFixedSize(buttonSize);
    _imp->fullFrameProcessingButton->setIconSize(buttonIconSize);
    _imp->fullFrameProcessingButton->setCheckable(true);
    _imp->fullFrameProcessingButton->setChecked(false);
    _imp->fullFrameProcessingButton->setDown(false);
    firstBar->addButton(_imp->fullFrameProcessingButton, tr("Full Frame"));

    _imp->enableViewerRoI = new Button(_imp->firstSettingsRow);
    _imp->enableViewerRoI->setFocusPolicy(Qt::NoFocus);
    _imp->enableViewerRoI->setFixedSize(buttonSize);
    _imp->enableViewerRoI->setIconSize(buttonIconSize);
    _imp->enableViewerRoI->setCheckable(true);
    _imp->enableViewerRoI->setChecked(false);
    _imp->enableViewerRoI->setDown(false);
    firstBar->addButton(_imp->enableViewerRoI, tr("Region Of Interest"));

    _imp->activateRenderScale = new Button(_imp->firstSettingsRow);
    _imp->activateRenderScale->setFocusPolicy(Qt::NoFocus);
    _imp->activateRenderScale->setFixedSize(buttonSize);
    _imp->activateRenderScale->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyEnabled,
                           "<p><b>" + tr("Proxy mode:").toStdString() + "</b></p><p>" +
                           tr("Activates the downscaling by the amount indicated by the value on the right. "
                              "The rendered images are degraded and as a result of this the whole rendering pipeline "
                              "is much faster.").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->activateRenderScale);

    _imp->activateRenderScale->setCheckable(true);
    _imp->activateRenderScale->setChecked(false);
    _imp->activateRenderScale->setDown(false);
    firstBar->addButton(_imp->activateRenderScale, tr("Proxy Mode"));

    _imp->renderScaleCombo = new ComboBox(_imp->firstSettingsRow);
    _imp->renderScaleCombo->setFocusPolicy(Qt::NoFocus);
    _imp->renderScaleCombo->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("When proxy mode is activated, it scales down the rendered image by this factor "
                                                                          "to accelerate the rendering."), NATRON_NAMESPACE::WhiteSpaceNormal) );

    QAction* proxy2 = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyLevel2, "2", _imp->renderScaleCombo);
    QAction* proxy4 = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyLevel4, "4", _imp->renderScaleCombo);
    QAction* proxy8 = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyLevel8, "8", _imp->renderScaleCombo);
    QAction* proxy16 = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyLevel16, "16", _imp->renderScaleCombo);
    QAction* proxy32 = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyLevel32, "32", _imp->renderScaleCombo);
    _imp->renderScaleCombo->addAction(proxy2);
    _imp->renderScaleCombo->addAction(proxy4);
    _imp->renderScaleCombo->addAction(proxy8);
    _imp->renderScaleCombo->addAction(proxy16);
    _imp->renderScaleCombo->addAction(proxy32);
    firstBar->addWidget(_imp->renderScaleCombo, makeComboStandIn(_imp->renderScaleCombo, tr("Proxy Level"), firstBar));

    _imp->autoProxyButton = new Button(tr("Auto Proxy"), _imp->firstSettingsRow);
    _imp->autoProxyButton->setFocusPolicy(Qt::NoFocus);
    _imp->autoProxyButton->setFixedHeight(buttonSize.height());
    _imp->autoProxyButton->setCheckable(true);
    {
        const bool autoProxy = appPTR->getCurrentSettings()->isAutoProxyEnabled();
        _imp->autoProxyButton->setChecked(autoProxy);
        _imp->autoProxyButton->setDown(autoProxy);
    }
    setToolTipWithShortcut(kShortcutGroupViewer, kShortcutIDActionAutoProxyScrubbing,
                           "<p><b>" + tr("Auto Proxy Scrubbing:").toStdString() + "</b></p><p>" + tr("When checked, the viewer drafts while the timeline is scrubbed or a control is dragged, "
                                                                                                     "at the auto-proxy level of the preferences. Dragging a control of a colour node that works "
                                                                                                     "pixel by pixel never drafts, and draft turns off on its own when the viewer's full "
                                                                                                     "resolution keeps up.")
                                                                                                      .toStdString()
                               + "</p>" + "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>",
                           _imp->autoProxyButton);
    firstBar->addButton(_imp->autoProxyButton, tr("Auto Proxy"));

    addSpacer(firstBar);

    _imp->refreshButton = new Button(_imp->firstSettingsRow);
    _imp->refreshButton->setFocusPolicy(Qt::NoFocus);
    _imp->refreshButton->setFixedSize(buttonSize);
    _imp->refreshButton->setIconSize(buttonIconSize);
    {
        QKeySequence seq(Qt::CTRL | Qt::SHIFT);
        std::list<std::string> refreshActions;
        refreshActions.push_back(kShortcutIDActionRefresh);
        refreshActions.push_back(kShortcutIDActionRefreshWithStats);
        setToolTipWithShortcut2(kShortcutGroupViewer, refreshActions, "<p>" + tr("Forces a new render of the current frame.").toStdString() +
                                "</p>" + "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p><p>" +
                                tr("Press %2 to activate in-depth render statistics useful "
                                   "for debugging the composition.").toStdString() + "</p>", _imp->refreshButton);
    }
    firstBar->addButton(_imp->refreshButton, tr("Refresh"));

    _imp->pauseButton = new Button(_imp->firstSettingsRow);
    _imp->pauseButton->setFocusPolicy(Qt::NoFocus);
    _imp->pauseButton->setFixedSize(buttonSize);
    _imp->pauseButton->setIconSize(buttonIconSize);
    _imp->pauseButton->setCheckable(true);
    _imp->pauseButton->setChecked(false);
    _imp->pauseButton->setDown(false);
    {
        QKeySequence seq(Qt::CTRL | Qt::SHIFT);
        std::list<std::string> actions;
        actions.push_back(kShortcutIDActionPauseViewerInputA);
        actions.push_back(kShortcutIDActionPauseViewer);
        std::string tooltip = "<p><b>" + tr("Pause Updates:").toStdString() + "</b></p><p>";
        tooltip += tr("When activated the viewer will not update after any change that would modify the image "
                      "displayed in the viewport.")
                       .toStdString();
        tooltip += "</p><p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>";
        tooltip += tr("Use %2 to pause both input A and B").toStdString() + "</b></p><p>";
        tooltip += tr("In the 3D view, Shift+P selects components by pattern instead (Select by Pattern in the 3D "
                      "viewer shortcuts); use this button there.")
                       .toStdString();
        tooltip += "</p>";
        setToolTipWithShortcut2(kShortcutGroupViewer, actions, tooltip, _imp->pauseButton);
    }
    firstBar->addButton(_imp->pauseButton, tr("Pause Updates"));

    addSpacer(firstBar);

    _imp->firstInputLabel = new Label(QString::fromUtf8("A:"), _imp->firstSettingsRow);
    _imp->firstInputLabel->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("Viewer input A."), NATRON_NAMESPACE::WhiteSpaceNormal));

    _imp->firstInputImage = new ComboBox(_imp->firstSettingsRow);
    _imp->firstInputImage->setToolTip( _imp->firstInputLabel->toolTip() );
    _imp->firstInputImage->setElidedWidthWithTextToolTip(_imp->firstInputImage->widthToFit(QStringList() << QString::fromUtf8("ColorCorrect1")));
    _imp->firstInputImage->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    _imp->firstInputImage->addItem( QString::fromUtf8(" - ") );
    QObject::connect(_imp->firstInputImage, SIGNAL(currentIndexChanged(int)), this, SLOT(onFirstInputMenuChanged(int)));
    firstBar->addWidget(makeRowGroup(QList<QWidget*>() << _imp->firstInputLabel << _imp->firstInputImage, rowSpacing),
                        makeComboStandIn(_imp->firstInputImage, tr("Input A"), firstBar));

    QIcon mergeIcon;
    appPTR->getIcon(NATRON_PIXMAP_MERGE_GROUPING, pixmapIconSize, &mergeIcon);
    _imp->compositingOperatorLabel = new Label(QString(), _imp->firstSettingsRow);
    ThemedIcon::setLabelIcon(_imp->compositingOperatorLabel, mergeIcon, pixmapIconSize);
    _imp->compositingOperatorLabel->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("Operation applied between viewer inputs A and B. a and b are the alpha components of each input. d is the wipe dissolve factor, controlled by the arc handle."), NATRON_NAMESPACE::WhiteSpaceNormal));

    _imp->compositingOperator = new ComboBox(_imp->firstSettingsRow);
    QObject::connect( _imp->compositingOperator, SIGNAL(currentIndexChanged(int)), this, SLOT(onCompositingOperatorIndexChanged(int)) );
    _imp->compositingOperator->setFixedWidth(_imp->compositingOperator->widthToFit(QStringList() << QString::fromUtf8("W-OnionSkin")));
    _imp->compositingOperator->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    _imp->compositingOperator->setToolTip( _imp->compositingOperatorLabel->toolTip() );
    _imp->compositingOperator->addItem( tr(" - "), QIcon(), QKeySequence(), tr("No wipe or composite: A") );
    ActionWithShortcut* actionWipe = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDToggleWipe, "W-Under", _imp->compositingOperator);
    actionWipe->setToolTip( tr("Wipe under: A(1 - d) + Bd") );
    _imp->compositingOperator->addAction(actionWipe);
    _imp->compositingOperator->addItem( tr("W-Over"), QIcon(), QKeySequence(), tr("Wipe over: A + B(1 - a)d") );
    _imp->compositingOperator->addItem( tr("W-Minus"), QIcon(), QKeySequence(), tr("Wipe minus: A - B") );
    _imp->compositingOperator->addItem( tr("W-OnionSkin"), QIcon(), QKeySequence(), tr("Wipe onion skin: A + B") );
    _imp->compositingOperator->addItem( tr("S-Under"), QIcon(), QKeySequence(), tr("Stack under: B") );
    _imp->compositingOperator->addItem( tr("S-Over"), QIcon(), QKeySequence(), tr("Stack over: A + B(1 - a)") );
    _imp->compositingOperator->addItem( tr("S-Minus"), QIcon(), QKeySequence(), tr("Stack minus: A - B") );
    _imp->compositingOperator->addItem( tr("S-OnionSkin"), QIcon(), QKeySequence(), tr("Stack onion skin: A + B") );

    firstBar->addWidget(makeRowGroup(QList<QWidget*>() << _imp->compositingOperatorLabel << _imp->compositingOperator, rowSpacing),
                        makeComboStandIn(_imp->compositingOperator, tr("Composite"), firstBar));

    _imp->secondInputLabel = new Label(QString::fromUtf8("B:"), _imp->firstSettingsRow);
    _imp->secondInputLabel->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("Viewer input B."), NATRON_NAMESPACE::WhiteSpaceNormal));

    _imp->secondInputImage = new ComboBox(_imp->firstSettingsRow);
    _imp->secondInputImage->setToolTip( _imp->secondInputLabel->toolTip() );
    _imp->secondInputImage->setElidedWidthWithTextToolTip(_imp->secondInputImage->widthToFit(QStringList() << QString::fromUtf8("ColorCorrect1")));
    _imp->secondInputImage->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    _imp->secondInputImage->addItem( QString::fromUtf8(" - ") );
    QObject::connect(_imp->secondInputImage, SIGNAL(currentIndexChanged(int)), this, SLOT(onSecondInputMenuChanged(int)));
    firstBar->addWidget(makeRowGroup(QList<QWidget*>() << _imp->secondInputLabel << _imp->secondInputImage, rowSpacing),
                        makeComboStandIn(_imp->secondInputImage, tr("Input B"), firstBar));

    firstBar->addStretch();

    /*2nd row of buttons*/
    _imp->secondSettingsRow = new QWidget(this);
    OverflowBar* secondBar = makeRowBar(_imp->secondSettingsRow, QString::fromUtf8("viewerSecondRow"), rowMargins, rowSpacing, buttonSize);
    _imp->mainLayout->addWidget(_imp->secondSettingsRow);

    QIcon gainIc;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_GAIN_ENABLED, pixmapIconSize, &gainIc);
    _imp->toggleGainButton = new Button(gainIc, QString(), _imp->secondSettingsRow);
    _imp->toggleGainButton->setCheckable(true);
    _imp->toggleGainButton->setChecked(false);
    _imp->toggleGainButton->setDown(false);
    _imp->toggleGainButton->setFocusPolicy(Qt::NoFocus);
    _imp->toggleGainButton->setFixedSize(buttonSize);
    _imp->toggleGainButton->setIconSize(buttonIconSize);
    _imp->toggleGainButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Switch between \"neutral\" 1.0 gain f-stop and the previous setting."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    secondBar->addButton(_imp->toggleGainButton, tr("Neutral Gain"));
    QObject::connect( _imp->toggleGainButton, SIGNAL(clicked(bool)), this, SLOT(onGainToggled(bool)) );

    _imp->gainBox = new SpinBox(_imp->secondSettingsRow, SpinBox::eSpinBoxTypeDouble);
    QString gainTt =  QString::fromUtf8("<p><b>") + tr("Gain:") + QString::fromUtf8("</b></p><p>") + tr("Gain is shown as f-stops. The image is multiplied by pow(2,value) before display.") + QString::fromUtf8("</p>");
    _imp->gainBox->setToolTip(gainTt);
    _imp->gainBox->setIncrement(0.1);
    _imp->gainBox->setValue(0.0);

    _imp->gainSlider = new ScaleSliderQWidget(-6, 6, 0.0, false, ScaleSliderQWidget::eDataTypeDouble, getGui(), eScaleTypeLinear, _imp->secondSettingsRow);
    QObject::connect( _imp->gainSlider, SIGNAL(editingFinished(bool)), this, SLOT(onGainSliderEditingFinished(bool)) );
    _imp->gainSlider->setToolTip(gainTt);
    secondBar->addWidget(makeRowGroup(QList<QWidget*>() << _imp->gainBox << _imp->gainSlider, rowSpacing),
                         new SpinBoxStandIn(_imp->gainBox, tr("Gain"), secondBar));

    _imp->applyCameraExposureButton = new Button(tr("Cam Exp"), _imp->secondSettingsRow);
    _imp->applyCameraExposureButton->setObjectName(QString::fromUtf8(kViewerParamApplyCameraExposure));
    _imp->applyCameraExposureButton->setCheckable(true);
    _imp->applyCameraExposureButton->setChecked(true);
    _imp->applyCameraExposureButton->setDown(true);
    _imp->applyCameraExposureButton->setFocusPolicy(Qt::NoFocus);
    _imp->applyCameraExposureButton->setFixedHeight(buttonSize.height());
    _imp->applyCameraExposureButton->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("Apply Camera Exposure: while the 3D view looks through a scene camera, "
                                                                                          "multiplies what is rendered by the camera's exposure, together with Gain. "
                                                                                          "Only what the viewer shows changes."),
                                                                                       NATRON_NAMESPACE::WhiteSpaceNormal));
    _imp->applyCameraExposureButton->setEnabled(false);
    secondBar->addButton(_imp->applyCameraExposureButton, tr("Apply Camera Exposure"));
    QObject::connect(_imp->applyCameraExposureButton, SIGNAL(clicked(bool)), this, SLOT(onApplyCameraExposureButtonClicked(bool)));

    _imp->cameraExposureLabel = new Label(QString(), _imp->secondSettingsRow);
    _imp->cameraExposureLabel->setObjectName(QString::fromUtf8("cameraExposure"));
    _imp->cameraExposureLabel->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("The exposure, in stops, of the camera the 3D view looks through. "
                                                                                    "Empty when it looks through no camera or the camera has no exposure."),
                                                                                 NATRON_NAMESPACE::WhiteSpaceNormal));
    _imp->cameraExposureLabel->setFixedWidth(_imp->cameraExposureLabel->fontMetrics().horizontalAdvance(QString::fromUtf8("-100.0")) + TO_DPIX(4));
    _imp->cameraExposureLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    _imp->cameraExposureLabel->setEnabled(false);
    {
        QAction* exposureItem = new QAction(tr("Camera Exposure"), secondBar);
        exposureItem->setEnabled(false);
        QPointer<Label> exposure(_imp->cameraExposureLabel);
        QObject::connect(secondBar->overflowMenu(), &QMenu::aboutToShow, exposureItem, [exposureItem, exposure]() {
            const QString value = exposure ? exposure->text() : QString();
            exposureItem->setText(value.isEmpty() ? tr("Camera Exposure") : tr("Camera Exposure: %1").arg(value));
        });
        secondBar->addWidget(_imp->cameraExposureLabel, exposureItem);
    }

    QIcon gammaIc;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_GAMMA_ENABLED, pixmapIconSize, &gammaIc);
    _imp->toggleGammaButton = new Button(gammaIc, QString(), _imp->secondSettingsRow);
    QObject::connect( _imp->toggleGammaButton, SIGNAL(clicked(bool)), this, SLOT(onGammaToggled(bool)) );
    _imp->toggleGammaButton->setCheckable(true);
    _imp->toggleGammaButton->setChecked(false);
    _imp->toggleGammaButton->setDown(false);
    _imp->toggleGammaButton->setFocusPolicy(Qt::NoFocus);
    _imp->toggleGammaButton->setFixedSize(buttonSize);
    _imp->toggleGammaButton->setIconSize(buttonIconSize);
    _imp->toggleGammaButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Viewer gamma correction: switch between gamma=1.0 and user setting."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    secondBar->addButton(_imp->toggleGammaButton, tr("Neutral Gamma"));

    _imp->gammaBox = new SpinBox(_imp->secondSettingsRow, SpinBox::eSpinBoxTypeDouble);
    QString gammaTt = NATRON_NAMESPACE::convertFromPlainText(tr("Viewer gamma correction level (applied after the gain and the display transform)."), NATRON_NAMESPACE::WhiteSpaceNormal);
    _imp->gammaBox->setToolTip(gammaTt);
    QObject::connect( _imp->gammaBox, SIGNAL(valueChanged(double)), this, SLOT(onGammaSpinBoxValueChanged(double)) );
    _imp->gammaBox->setValue(1.0);

    _imp->gammaSlider = new ScaleSliderQWidget(0, 4, 1.0, false, ScaleSliderQWidget::eDataTypeDouble, getGui(), eScaleTypeLinear, _imp->secondSettingsRow);
    QObject::connect( _imp->gammaSlider, SIGNAL(editingFinished(bool)), this, SLOT(onGammaSliderEditingFinished(bool)) );
    _imp->gammaSlider->setToolTip(gammaTt);
    _imp->gammaSlider->setObjectName(QString::fromUtf8(kViewerParamGamma));
    QObject::connect( _imp->gammaSlider, SIGNAL(positionChanged(double)), this, SLOT(onGammaSliderValueChanged(double)) );
    secondBar->addWidget(makeRowGroup(QList<QWidget*>() << _imp->gammaBox << _imp->gammaSlider, rowSpacing),
                         new SpinBoxStandIn(_imp->gammaBox, tr("Gamma"), secondBar));

    QIcon viewerProcessIc;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_PROCESS_ENABLED, pixmapIconSize, &viewerProcessIc);
    _imp->viewerProcessButton = new Button(viewerProcessIc, QString(), _imp->secondSettingsRow);
    _imp->viewerProcessButton->setObjectName(QString::fromUtf8(kViewerParamEnableViewerProcess));
    _imp->viewerProcessButton->setFocusPolicy(Qt::NoFocus);
    _imp->viewerProcessButton->setCheckable(true);
    _imp->viewerProcessButton->setFixedSize(buttonSize);
    _imp->viewerProcessButton->setIconSize(buttonIconSize);
    secondBar->addButton(_imp->viewerProcessButton, tr("Viewer Process"));
    QObject::connect(_imp->viewerProcessButton, &QAbstractButton::clicked, this, [this](bool on) {
        editViewerKnobs(tr("Enable Viewer Process"), [this, on]() { _imp->viewerNode->setViewerProcessEnabled(on); });
        refreshViewerProcessButton();
    });

    _imp->viewerDisplay = new ComboBox(_imp->secondSettingsRow);
    _imp->viewerDisplay->setToolTip(QString::fromUtf8("<p><b>") + tr("Display:") + QString::fromUtf8("</b></p><p>") + tr("The display device the image is shown on, from the project's OpenColorIO config. "
                                                                                                                         "Images are converted from the project's working space to this display "
                                                                                                                         "through the selected view.")
                                    + QString::fromUtf8("</p>"));
    _imp->viewerDisplay->setObjectName(QString::fromUtf8(kViewerParamDisplay));
    secondBar->addWidget(_imp->viewerDisplay, makeComboStandIn(_imp->viewerDisplay, tr("Display"), secondBar));

    _imp->viewerView = new ComboBox(_imp->secondSettingsRow);
    _imp->viewerView->setToolTip(QString::fromUtf8("<p><b>") + tr("View:") + QString::fromUtf8("</b></p><p>") + tr("How the image is rendered for the selected display, for example a tone-mapped "
                                                                                                                   "or an un-tone-mapped view.")
                                 + QString::fromUtf8("</p>"));
    _imp->viewerView->setObjectName(QString::fromUtf8(kViewerParamView));
    secondBar->addWidget(_imp->viewerView, makeComboStandIn(_imp->viewerView, tr("View"), secondBar));

    _imp->viewerLook = new ComboBox(_imp->secondSettingsRow);
    _imp->viewerLook->setToolTip(QString::fromUtf8("<p><b>") + tr("Look:") + QString::fromUtf8("</b></p><p>") + tr("A creative look from the config applied before the display transform. "
                                                                                                                   "None keeps the looks the view itself defines.")
                                 + QString::fromUtf8("</p>"));
    secondBar->addWidget(_imp->viewerLook, makeComboStandIn(_imp->viewerLook, tr("Look"), secondBar));

    QIcon icCk;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_CHECKERBOARD_ENABLED, pixmapIconSize, &icCk);
    _imp->checkerboardButton = new Button(icCk, QString(), _imp->secondSettingsRow);
    _imp->checkerboardButton->setFocusPolicy(Qt::NoFocus);
    _imp->checkerboardButton->setCheckable(true);
    _imp->checkerboardButton->setChecked(false);
    _imp->checkerboardButton->setDown(false);
    _imp->checkerboardButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("If checked, the viewer draws a checkerboard under input A instead of black (disabled under the wipe area and in stack modes)."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->checkerboardButton->setFixedSize(buttonSize);
    _imp->checkerboardButton->setIconSize(buttonIconSize);
    QObject::connect( _imp->checkerboardButton, SIGNAL(clicked(bool)), this, SLOT(onCheckerboardButtonClicked()) );
    secondBar->addButton(_imp->checkerboardButton, tr("Checkerboard"));

    _imp->mapSiblingOverlaysButton = new Button(tr("Siblings"), _imp->secondSettingsRow);
    _imp->mapSiblingOverlaysButton->setObjectName(QString::fromUtf8(kViewerParamMapSiblingOverlays));
    _imp->mapSiblingOverlaysButton->setFocusPolicy(Qt::NoFocus);
    _imp->mapSiblingOverlaysButton->setCheckable(true);
    _imp->mapSiblingOverlaysButton->setChecked(true);
    _imp->mapSiblingOverlaysButton->setDown(true);
    QObject::connect(_imp->mapSiblingOverlaysButton, SIGNAL(clicked(bool)), this, SLOT(onMapSiblingOverlaysButtonClicked(bool)));
    secondBar->addButton(_imp->mapSiblingOverlaysButton, tr("Siblings"));

    _imp->viewsComboBox = new ComboBox(_imp->secondSettingsRow);
    _imp->viewsComboBox->setToolTip( QString::fromUtf8("<p><b>") + tr("Active view:") + QString::fromUtf8("</b></p>") + tr(
                                         "Tells the viewer what view should be displayed.") );
    _imp->viewsComboStandIn = makeComboStandIn(_imp->viewsComboBox, tr("Active View"), secondBar);
    secondBar->addWidget(_imp->viewsComboBox, _imp->viewsComboStandIn);
    _imp->viewsComboStandIn->setVisible(false);

    updateViewsMenu( gui->getApp()->getProject()->getProjectViewNames() );

    secondBar->addStretch();

    QIcon colorPickerIcon;
    appPTR->getIcon(NATRON_PIXMAP_COLOR_PICKER, pixmapIconSize, &colorPickerIcon);

    _imp->pickerButton = new Button(colorPickerIcon, QString(), _imp->secondSettingsRow);
    _imp->pickerButton->setFocusPolicy(Qt::NoFocus);
    _imp->pickerButton->setCheckable(true);
    _imp->pickerButton->setChecked(true);
    _imp->pickerButton->setDown(true);
    _imp->pickerButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Show/Hide information bar in the bottom of the viewer and if unchecked deactivate any active color picker."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->pickerButton->setFixedSize(buttonSize);
    _imp->pickerButton->setIconSize(buttonIconSize);
    QObject::connect( _imp->pickerButton, SIGNAL(clicked(bool)), this, SLOT(onPickerButtonClicked(bool)) );

    secondBar->addButton(_imp->pickerButton, tr("Info Bar"));

    createShaderViewRow();

    /*3D view top bar*/
    _imp->sceneTopBar = new SceneTopBar(this);
    _imp->mainLayout->addWidget(_imp->sceneTopBar);
    _imp->maxSamplesBox = _imp->sceneTopBar->getMaxSamplesBox();
    _imp->refinementPausedButton = _imp->sceneTopBar->getRefinementPausedButton();
    _imp->renderEverythingButton = _imp->sceneTopBar->getRenderEverythingButton();
    _imp->refineSamplesLabel = _imp->sceneTopBar->getRefineSamplesLabel();
    _imp->sceneTopBar->hide();
    // The first switch to the 3D view shows the bar: its style sheet polish is done
    // now rather than on that switch.
    _imp->sceneTopBar->ensurePolished();
    QObject::connect(_imp->maxSamplesBox, SIGNAL(valueChanged(double)), this, SLOT(onMaxSamplesBoxChanged(double)));
    QObject::connect(_imp->refinementPausedButton, SIGNAL(clicked(bool)), this, SLOT(onRefinementPausedButtonClicked(bool)));
    QObject::connect(_imp->renderEverythingButton, SIGNAL(clicked(bool)), this, SLOT(onRenderEverythingButtonClicked(bool)));
    QObject::connect(_imp->sceneTopBar->getPlateButton(), &QAbstractButton::clicked, this, [this](bool on) {
        editViewerKnobs(tr("Plate Enabled"), [this, on]() { _imp->setViewerValue<bool>(kViewerParamPlateEnabled, on); });
        refreshPlateControls();
    });
    QObject::connect(_imp->sceneTopBar->getPlateInputBox(), &QComboBox::activated, this, [this](int index) {
        editViewerKnobs(tr("Plate Input"), [this, index]() { _imp->setViewerValue<int>(kViewerParamPlateInput, index); });
        refreshPlateControls();
    });
    QSlider* plateOpacity = _imp->sceneTopBar->getPlateOpacitySlider();
    QObject::connect(plateOpacity, &QSlider::valueChanged, this, [this, plateOpacity](int value) {
        editViewerKnobs(tr("Plate Opacity"), [this, value]() { _imp->setViewerValue<double>(kViewerParamPlateOpacity, value / 100.); }, (quint64) reinterpret_cast<quintptr>(plateOpacity));
    });

    // Before the GL viewer, whose context menu holds them too.
    const struct
    {
        QAction** action;
        const char* name;
        QString text;
    } barToggles[] = {
        { &_imp->toggleToolBarAction, "viewerToggleToolBar", tr("Tool Bar") },
        { &_imp->toggleDisplayBarAction, "viewerToggleDisplayBar", tr("Display Bar") },
        { &_imp->toggleTopBarAction, "viewerToggleTopBar", tr("Top Bar") },
    };
    for (const auto& toggle : barToggles) {
        QAction* action = new QAction(toggle.text, this);
        action->setObjectName(QString::fromUtf8(toggle.name));
        action->setCheckable(true);
        QObject::connect(action, &QAction::triggered, this, &ViewerTab::onViewerBarToggled);
        *toggle.action = action;
    }
    /*=============================================*/

    /*OpenGL viewer*/
    _imp->viewerContainer = new QWidget(this);
    _imp->viewerLayout = new QHBoxLayout(_imp->viewerContainer);
    _imp->viewerLayout->setContentsMargins(0, 0, 0, 0);
    _imp->viewerLayout->setSpacing(0);

    _imp->viewerSubContainer = new QWidget(_imp->viewerContainer);
    //_imp->viewerSubContainer->setStyleSheet("background-color:black");
    _imp->viewerSubContainerLayout = new QVBoxLayout(_imp->viewerSubContainer);
    _imp->viewerSubContainerLayout->setContentsMargins(0, 0, 0, 0);
    _imp->viewerSubContainerLayout->setSpacing(1);


    // Info bars
    QString inputNames[2] = {
        QString::fromUtf8("A:"), QString::fromUtf8("B:")
    };
    for (int i = 0; i < 2; ++i) {
        _imp->infoWidget[i] = new InfoViewerWidget(inputNames[i], this);

    }

    // Viewer
    _imp->viewer = new ViewerGL(this);

    // Init viewer to project format
    {
        Format projectFormat;
        getGui()->getApp()->getProject()->getProjectDefaultFormat(&projectFormat);

        RectD canonicalFormat = projectFormat.toCanonicalFormat();
        for (int i = 0; i < 2; ++i) {
            _imp->viewer->setInfoViewer(_imp->infoWidget[i], i);
            _imp->viewer->setRegionOfDefinition(canonicalFormat, projectFormat.getPixelAspectRatio(), i);
            setInfoBarAndViewerResolution(projectFormat, canonicalFormat, projectFormat.getPixelAspectRatio(), i);
        }
    }

    _imp->viewerSubContainerLayout->addWidget(_imp->viewer, 1);
    for (int i = 0; i < 2; ++i) {
        _imp->viewerSubContainerLayout->addWidget(_imp->infoWidget[i]);
        if (i == 1) {
            _imp->infoWidget[i]->hide();
        }
    }

    // Node toolbars go in front of the tool bar, at the layout's start.
    _imp->sceneToolBar = new SceneToolBar(_imp->viewerContainer);
    _imp->sceneToolBar->hide();
    _imp->viewerLayout->addWidget(_imp->sceneToolBar);
    _imp->viewerLayout->addWidget(_imp->viewerSubContainer);
    _imp->sceneDisplayBar = new SceneDisplayBar(_imp->viewerContainer);
    _imp->sceneDisplayBar->hide();
    _imp->viewerLayout->addWidget(_imp->sceneDisplayBar);
    _imp->sceneDisplayBar->setEditCallback([this](const GeoDisplayOptions& options,
                                                  ViewerMarkerCategoryEnum category) {
        editViewerKnobs(tr("Geometry Display"), [this, options, category]() {
            if (_imp->viewerNode) {
                _imp->viewerNode->setMarkerOptions(options.markers);
            }
            _imp->setViewerValue<int>(kViewerParamMarkerCategory, int(category));
            _imp->setViewerValue<double>(kViewerParamSdfAdaptivity, options.sdfAdaptivity);
            _imp->setViewerValue<bool>(kViewerParamShowVisualisers, options.showVisualisers);
            if (_imp->viewerNode && (_imp->viewerNode->getVisualisers() != options.visualisers)) {
                _imp->setViewerValue<std::string>(kViewerParamVisualisers, geoVisualisersToJson(options.visualisers));
            }
        });
        refreshSceneRenderFromKnobs();
    });

    // The viewer area takes all the spare height, whichever of the image view and the
    // scene view is shown, so the settings rows and the player keep their own height.
    _imp->viewerSubContainer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    _imp->viewerContainer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    _imp->mainLayout->addWidget(_imp->viewerContainer, 1);
    /*=============================================*/

    /*=============================================*/

    /*Player buttons*/
    _imp->playerButtonsContainer = new QWidget(this);
    OverflowBar* playerBar = makeRowBar(_imp->playerButtonsContainer, QString::fromUtf8("viewerPlayerRow"), QMargins(), 0, buttonSize);

    _imp->currentFrameBox = new SpinBox(_imp->playerButtonsContainer, SpinBox::eSpinBoxTypeInt);
    _imp->currentFrameBox->setValue(0);
    _imp->currentFrameBox->setAlignment(Qt::AlignVCenter | Qt::AlignHCenter);
    _imp->currentFrameBox->setToolTip( QString::fromUtf8("<p><b>") + tr("Current frame number") + QString::fromUtf8("</b></p>") );

    _imp->firstFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->firstFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->firstFrame_Button->setFixedSize(buttonSize);
    _imp->firstFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerFirst, "<p>" + tr("First frame").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->firstFrame_Button);


    _imp->previousKeyFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->previousKeyFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->previousKeyFrame_Button->setFixedSize(buttonSize);
    _imp->previousKeyFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevKF, "<p>" + tr("Previous Keyframe").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->previousKeyFrame_Button);


    _imp->previousFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->previousFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->previousFrame_Button->setFixedSize(buttonSize);
    _imp->previousFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevious, "<p>" + tr("Previous frame").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->previousFrame_Button);


    _imp->play_Backward_Button = new Button(_imp->playerButtonsContainer);
    _imp->play_Backward_Button->setFocusPolicy(Qt::NoFocus);
    _imp->play_Backward_Button->setFixedSize(buttonSize);
    _imp->play_Backward_Button->setIconSize(buttonIconSize);
    {
        std::list<std::string> actions;
        actions.push_back(kShortcutIDActionPlayerBackward);
        actions.push_back(kShortcutIDActionPlayerStop);
        setToolTipWithShortcut2(kShortcutGroupPlayer, actions, "<p>" + tr("Play backward").toStdString() + "</p>" +
                                "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b> " +
                                tr("(%2 to stop)").toStdString() + "</p>", _imp->play_Backward_Button);
    }
    _imp->play_Backward_Button->setCheckable(true);
    _imp->play_Backward_Button->setDown(false);

    _imp->play_Forward_Button = new Button(_imp->playerButtonsContainer);
    _imp->play_Forward_Button->setFocusPolicy(Qt::NoFocus);
    _imp->play_Forward_Button->setFixedSize(buttonSize);
    _imp->play_Forward_Button->setIconSize(buttonIconSize);
    {
        std::list<std::string> actions;
        actions.push_back(kShortcutIDActionPlayerForward);
        actions.push_back(kShortcutIDActionPlayerStop);
        setToolTipWithShortcut2(kShortcutGroupPlayer, actions, "<p>" + tr("Play forward").toStdString() + "</p>" +
                                "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b> " +
                                tr("(%2 to stop)").toStdString() + "</p>", _imp->play_Forward_Button);
    }
    _imp->play_Forward_Button->setCheckable(true);
    _imp->play_Forward_Button->setDown(false);


    _imp->nextFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->nextFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->nextFrame_Button->setFixedSize(buttonSize);
    _imp->nextFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerNext, "<p>" + tr("Next frame").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->nextFrame_Button);


    _imp->nextKeyFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->nextKeyFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->nextKeyFrame_Button->setFixedSize(buttonSize);
    _imp->nextKeyFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerNextKF, "<p>" + tr("Next Keyframe").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->nextKeyFrame_Button);


    _imp->lastFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->lastFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->lastFrame_Button->setFixedSize(buttonSize);
    _imp->lastFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerLast, "<p>" + tr("Last Frame").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->lastFrame_Button);


    _imp->previousIncrement_Button = new Button(_imp->playerButtonsContainer);
    _imp->previousIncrement_Button->setFocusPolicy(Qt::NoFocus);
    _imp->previousIncrement_Button->setFixedSize(buttonSize);
    _imp->previousIncrement_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevIncr, "<p>" + tr("Previous Increment").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->previousIncrement_Button);


    _imp->incrementSpinBox = new SpinBox(_imp->playerButtonsContainer);
    _imp->incrementSpinBox->setValue(10);
    _imp->incrementSpinBox->setAlignment(Qt::AlignVCenter | Qt::AlignHCenter);
    _imp->incrementSpinBox->setToolTip( QString::fromUtf8("<p><b>") + tr("Frame increment:") + QString::fromUtf8("</b></p>") + tr(
                                            "The previous/next increment buttons step"
                                            " with this increment.") );


    _imp->nextIncrement_Button = new Button(_imp->playerButtonsContainer);
    _imp->nextIncrement_Button->setFocusPolicy(Qt::NoFocus);
    _imp->nextIncrement_Button->setFixedSize(buttonSize);
    _imp->nextIncrement_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerNextIncr, "<p>" + tr("Next Increment").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->nextIncrement_Button);

    _imp->playBackInputButton = new Button(_imp->playerButtonsContainer);
    _imp->playBackInputButton->setFocusPolicy(Qt::NoFocus);
    _imp->playBackInputButton->setFixedSize(buttonSize);
    _imp->playBackInputButton->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerPlaybackIn, "<p>" + tr("Set the playback in point at the current frame.").toStdString() + "</p>" + "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->playBackInputButton);

    _imp->playBackOutputButton = new Button(_imp->playerButtonsContainer);
    _imp->playBackOutputButton->setFocusPolicy(Qt::NoFocus);
    _imp->playBackOutputButton->setFixedSize(buttonSize);
    _imp->playBackOutputButton->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerPlaybackOut, "<p>" + tr("Set the playback out point at the current frame.").toStdString() + "</p>" + "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->playBackOutputButton);

    _imp->playBackInputSpinbox = new SpinBox(_imp->playerButtonsContainer);
    _imp->playBackInputSpinbox->setToolTip( tr("The playback in point") );
    _imp->playBackInputSpinbox->setAlignment(Qt::AlignVCenter | Qt::AlignHCenter);

    _imp->playBackOutputSpinbox = new SpinBox(_imp->playerButtonsContainer);
    _imp->playBackOutputSpinbox->setToolTip( tr("The playback out point") );
    _imp->playBackOutputSpinbox->setAlignment(Qt::AlignVCenter | Qt::AlignHCenter);

    _imp->playbackMode_Button = new Button(_imp->playerButtonsContainer);
    _imp->playbackMode_Button->setFocusPolicy(Qt::NoFocus);
    _imp->playbackMode_Button->setFixedSize(buttonSize);
    _imp->playbackMode_Button->setIconSize(buttonIconSize);
    _imp->playbackMode_Button->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Behaviour to adopt when the playback hit the end of the range: loop,bounce or stop."), NATRON_NAMESPACE::WhiteSpaceNormal) );

    TimeLinePtr timeline = getGui()->getApp()->getTimeLine();
    QIcon tripleSyncIc;
    appPTR->getIcon(NATRON_PIXMAP_UNLOCKED, NATRON_PIXMAP_LOCKED, pixmapIconSize, &tripleSyncIc);
    _imp->tripleSyncButton = new Button(tripleSyncIc, QString(), _imp->playerButtonsContainer);
    _imp->tripleSyncButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("When activated, the timeline frame-range is synchronized with the Dope Sheet and the Curve Editor."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->tripleSyncButton->setCheckable(true);
    _imp->tripleSyncButton->setChecked(false);
    _imp->tripleSyncButton->setFixedSize(buttonSize);
    _imp->tripleSyncButton->setIconSize(buttonIconSize);
    QObject:: connect( _imp->tripleSyncButton, SIGNAL(toggled(bool)),
                       this, SLOT(toggleTripleSync(bool)) );


    _imp->canEditFpsBox = new QCheckBox(_imp->playerButtonsContainer);

    QString canEditFpsBoxTT = NATRON_NAMESPACE::convertFromPlainText(tr("When unchecked, the playback frame rate is automatically set from "
                                                                " the Viewer A input.  "
                                                                "When checked, the user setting is used.")
                                                             , NATRON_NAMESPACE::WhiteSpaceNormal);

    _imp->canEditFpsBox->setFixedSize(buttonSize);
    //_imp->canEditFpsBox->setIconSize(buttonIconSize);
    _imp->canEditFpsBox->setToolTip(canEditFpsBoxTT);
    QObject::connect( _imp->canEditFpsBox, SIGNAL(clicked(bool)), this, SLOT(onCanSetFPSClicked(bool)) );

    _imp->canEditFpsLabel = new ClickableLabel(tr("fps:"), _imp->playerButtonsContainer);
    QObject::connect( _imp->canEditFpsLabel, SIGNAL(clicked(bool)), this, SLOT(onCanSetFPSLabelClicked(bool)) );
    _imp->canEditFpsLabel->setToolTip(canEditFpsBoxTT);
    //_imp->canEditFpsLabel->setFont(font);

    _imp->fpsBox = new SpinBox(_imp->playerButtonsContainer, SpinBox::eSpinBoxTypeDouble);
    _imp->fpsBox->decimals(1);
    _imp->fpsBox->setIncrement(0.1);
    _imp->fpsBox->setMinimum(kViewerMinimumFps);
    _imp->fpsBox->setToolTip( QString::fromUtf8("<p><b>") + tr("fps:") + QString::fromUtf8("</b></p>") + tr(
                                  "Viewer playback framerate, in frames per second.") );

    _imp->timeFormat = new ComboBox(_imp->playerButtonsContainer);
    _imp->timeFormat->addItem(tr("TC"), QIcon(), QKeySequence(), tr("Timecode") );
    _imp->timeFormat->addItem(tr("TF"), QIcon(), QKeySequence(), tr("Timeline Frames") );
    _imp->timeFormat->setCurrentIndex_no_emit(1);
    _imp->timeFormat->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Set the time display format.")
                                                                         , NATRON_NAMESPACE::WhiteSpaceNormal));
    _imp->timeFormat->setFixedSize(_imp->timeFormat->widthToFit(QStringList() << tr("TC") << tr("TF")), TO_DPIY(NATRON_VIEWER_2D_BUTTON_SIZE));

    QIcon icFreeze;
    appPTR->getIcon(NATRON_PIXMAP_FREEZE_ENABLED, pixmapIconSize, &icFreeze);
    _imp->turboButton = new Button(icFreeze, QString(), _imp->playerButtonsContainer);
    _imp->turboButton->setCheckable(true);
    _imp->turboButton->setChecked(false);
    _imp->turboButton->setDown(false);
    _imp->turboButton->setFixedSize(buttonSize);
    _imp->turboButton->setIconSize(buttonIconSize);
    _imp->turboButton->setToolTip( QString::fromUtf8("<p><b>") + tr("Turbo mode:") + QString::fromUtf8("</p></b><p>") +
                                   tr("When checked, only the viewer is redrawn during playback, "
                                      "for maximum efficiency.") + QString::fromUtf8("</p>") );
    _imp->turboButton->setFocusPolicy(Qt::NoFocus);
    QObject::connect( _imp->turboButton, SIGNAL (clicked(bool)), getGui(), SLOT(onFreezeUIButtonClicked(bool)) );
    const auto themedIcon = [pixmapIconSize](PixmapEnum e) {
        QIcon icon;
        appPTR->getIcon(e, pixmapIconSize, &icon);

        return icon;
    };
    const auto toggleIcon = [pixmapIconSize](PixmapEnum off, PixmapEnum on) {
        QIcon icon;
        appPTR->getIcon(off, on, pixmapIconSize, &icon);

        return icon;
    };

    _imp->firstFrame_Button->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_FIRST_FRAME));
    _imp->previousKeyFrame_Button->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_PREVIOUS_KEY));
    _imp->play_Backward_Button->setIcon(toggleIcon(NATRON_PIXMAP_PLAYER_REWIND_DISABLED, NATRON_PIXMAP_PLAYER_STOP_ENABLED));
    _imp->previousFrame_Button->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_PREVIOUS));
    _imp->nextFrame_Button->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_NEXT));
    _imp->play_Forward_Button->setIcon(toggleIcon(NATRON_PIXMAP_PLAYER_PLAY_DISABLED, NATRON_PIXMAP_PLAYER_STOP_ENABLED));
    _imp->nextKeyFrame_Button->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_NEXT_KEY));
    _imp->lastFrame_Button->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_LAST_FRAME));
    _imp->previousIncrement_Button->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_PREVIOUS_INCR));
    _imp->nextIncrement_Button->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_NEXT_INCR));
    _imp->iconRefreshOff = themedIcon(NATRON_PIXMAP_VIEWER_REFRESH);
    // Refresh isn't a checkable toggle: refreshViewerRenderingState() swaps this icon in
    // while a render is in flight, so the "active" state is the same glyph drawn in the
    // selection colour whatever the button's state.
    _imp->iconRefreshOn = ThemedIcon::selectionIcon(QString::fromUtf8(NATRON_ICONS_PATH "lucide/refresh-cw.svg"), pixmapIconSize);
    _imp->refreshButton->setIcon(_imp->iconRefreshOff);
    _imp->centerViewerButton->setIcon(themedIcon(NATRON_PIXMAP_VIEWER_CENTER));
    _imp->playbackMode_Button->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_LOOP_MODE));
    _imp->playBackInputButton->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_TIMELINE_IN));
    _imp->playBackOutputButton->setIcon(themedIcon(NATRON_PIXMAP_PLAYER_TIMELINE_OUT));

    QIcon icClip;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_CLIP_TO_PROJECT_ENABLED, pixmapIconSize, &icClip);
    _imp->clipToProjectFormatButton->setIcon(icClip);

    QIcon icfullFrame;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_FULL_FRAME_ON, pixmapIconSize, &icfullFrame);
    _imp->fullFrameProcessingButton->setIcon(icfullFrame);

    QIcon icRoI;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_ROI_ENABLED, pixmapIconSize, &icRoI);
    _imp->enableViewerRoI->setIcon(icRoI);

    QIcon icViewerRs;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_RENDER_SCALE, pixmapIconSize, &icViewerRs);
    _imp->activateRenderScale->setIcon(icViewerRs);

    QIcon icPauseViewer;
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_PAUSE_ENABLED, pixmapIconSize, &icPauseViewer);
    _imp->pauseButton->setIcon(icPauseViewer);

    setToolTipWithShortcut(kShortcutGroupViewer, kShortcutIDActionFitViewer, "<p>" +
                           tr("Scales the image so it doesn't exceed the size of the viewer and centers it.").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->centerViewerButton);

    setToolTipWithShortcut(kShortcutGroupViewer, kShortcutIDActionClipEnabled, "<p>" +
                           tr("Clips the portion of the image displayed "
                              "on the viewer to the input stream format.").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->clipToProjectFormatButton);

    setToolTipWithShortcut(kShortcutGroupViewer, kShortcutIDActionFullFrameProc, "<p>" +
                           tr("When checked, the viewer will render the image in its entirety and not just the visible portion.").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->fullFrameProcessingButton);

    setToolTipWithShortcut(kShortcutGroupViewer, kShortcutIDActionMapSiblingOverlays, "<p>" + tr("When checked, the overlay of a node on another branch of an input the viewed node shares "
                                                                                                 "is drawn through that input, so it lines up with the viewed image. "
                                                                                                 "Unchecked, it is drawn in its own space.")
                                                                                                  .toStdString()
                               + "</p>" + "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>",
                           _imp->mapSiblingOverlaysButton);

    std::list<std::string> roiActions;
    roiActions.push_back(kShortcutIDActionROIEnabled);
    roiActions.push_back(kShortcutIDActionNewROI);
    setToolTipWithShortcut2(kShortcutGroupViewer, roiActions, "<p>" +
                            tr("When active, enables the region of interest that limits"
                               " the portion of the viewer that is kept updated.").toStdString() + "</p>" +
                            "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>" +
                            "<p>" + tr("Press %2 to activate and drag a new region.").toStdString() + "</p>", _imp->enableViewerRoI);

    playerBar->addButton(_imp->playBackInputButton, tr("Set In Point"));
    playerBar->addWidget(_imp->playBackInputSpinbox, new SpinBoxStandIn(_imp->playBackInputSpinbox, tr("In Point"), playerBar));

    playerBar->addStretch();

    {
        QWidget* fpsGroup = makeRowGroup(QList<QWidget*>() << _imp->canEditFpsBox, 0);
        QHBoxLayout* fpsLayout = static_cast<QHBoxLayout*>(fpsGroup->layout());
        fpsLayout->addSpacing(TO_DPIX(5));
        fpsLayout->addWidget(_imp->canEditFpsLabel);
        fpsLayout->addWidget(_imp->fpsBox);
        SpinBoxStandIn* fpsItem = new SpinBoxStandIn(_imp->fpsBox, tr("Frame Rate"), playerBar);
        fpsItem->setEnabler(_imp->canEditFpsBox);
        playerBar->addWidget(fpsGroup, fpsItem);
    }
    playerBar->addWidget(_imp->timeFormat, makeComboStandIn(_imp->timeFormat, tr("Time Format"), playerBar));
    playerBar->addButton(_imp->turboButton, tr("Turbo Mode"));
    playerBar->addButton(_imp->playbackMode_Button, tr("Playback Mode"));
    playerBar->addSpacing(TO_DPIX(10));
    playerBar->addButton(_imp->tripleSyncButton, tr("Sync Frame Ranges"));

    playerBar->addStretch();

    playerBar->addButton(_imp->firstFrame_Button, tr("First Frame"));
    playerBar->addButton(_imp->play_Backward_Button, tr("Play Backward"));
    playerBar->addWidget(_imp->currentFrameBox, new SpinBoxStandIn(_imp->currentFrameBox, tr("Current Frame"), playerBar));
    playerBar->addButton(_imp->play_Forward_Button, tr("Play Forward"));
    playerBar->addButton(_imp->lastFrame_Button, tr("Last Frame"));

    playerBar->addSpacing(TO_DPIX(10));

    playerBar->addButton(_imp->previousFrame_Button, tr("Previous Frame"));
    playerBar->addButton(_imp->nextFrame_Button, tr("Next Frame"));

    playerBar->addSpacing(TO_DPIX(10));

    playerBar->addButton(_imp->previousKeyFrame_Button, tr("Previous Keyframe"));
    playerBar->addButton(_imp->nextKeyFrame_Button, tr("Next Keyframe"));
    playerBar->addSpacing(TO_DPIX(10));

    playerBar->addButton(_imp->previousIncrement_Button, tr("Previous Increment"));
    playerBar->addWidget(_imp->incrementSpinBox, new SpinBoxStandIn(_imp->incrementSpinBox, tr("Frame Increment"), playerBar));
    playerBar->addButton(_imp->nextIncrement_Button, tr("Next Increment"));
    playerBar->addSpacing(TO_DPIX(10));

    playerBar->addStretch();
    playerBar->addStretch();

    playerBar->addWidget(_imp->playBackOutputSpinbox, new SpinBoxStandIn(_imp->playBackOutputSpinbox, tr("Out Point"), playerBar));
    playerBar->addButton(_imp->playBackOutputButton, tr("Set Out Point"));

    /*=================================================*/

    /*frame seeker*/
    _imp->timeLineGui = new TimeLineGui(node, timeline, getGui(), this);
    QObject::connect( _imp->timeLineGui, SIGNAL(boundariesChanged(SequenceTime,SequenceTime)),
                      this, SLOT(onTimelineBoundariesChanged(SequenceTime,SequenceTime)) );
    QObject::connect( gui->getApp()->getProject().get(), SIGNAL(frameRangeChanged(int,int)), _imp->timeLineGui, SLOT(onProjectFrameRangeChanged(int,int)) );
    // Every resize during a load skips the fit, so a reopened project would keep the zoom the
    // viewer had before its pane reached its final size.
    _imp->projectLoadedConnection = QObject::connect(gui->getApp()->getProject().get(), SIGNAL(loaded()), this, SLOT(onProjectLoaded()));
    QObject::connect( _imp->timeFormat, SIGNAL(currentIndexChanged(int)), _imp->timeLineGui, SLOT(onTimeFormatChanged(int)) );
    _imp->timeLineGui->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);

    //Add some spacing because the timeline might be black as the info
    _imp->mainLayout->addSpacing( TO_DPIY(5) );
    _imp->mainLayout->addWidget(_imp->timeLineGui);
    _imp->mainLayout->addWidget(_imp->playerButtonsContainer);

    double leftBound, rightBound;
    gui->getApp()->getFrameRange(&leftBound, &rightBound);
    _imp->timeLineGui->setBoundaries(leftBound, rightBound);
    _imp->timeLineGui->setFrameRangeEdited(false);
    _imp->timeLineGui->installEventFilter(this);
    /*================================================*/


    /*slots & signals*/

    manageTimelineSlot(false, timeline);
    QObject::connect( _imp->nextKeyFrame_Button, SIGNAL(clicked(bool)), getGui()->getApp().get(), SLOT(goToNextKeyframe()) );
    QObject::connect( _imp->previousKeyFrame_Button, SIGNAL(clicked(bool)), getGui()->getApp().get(), SLOT(goToPreviousKeyframe()) );
    NodePtr wrapperNode = _imp->viewerNode->getNode();
    RenderEnginePtr engine = _imp->viewerNode->getRenderEngine();
    QObject::connect( _imp->viewerNode, SIGNAL(renderStatsAvailable(int,ViewIdx,double,RenderStatsMap)),
                      this, SLOT(onRenderStatsAvailable(int,ViewIdx,double,RenderStatsMap)) );
    QObject::connect( wrapperNode.get(), SIGNAL(inputChanged(int)), this, SLOT(onInputChanged(int)) );
    QObject::connect( wrapperNode.get(), SIGNAL(inputLabelChanged(int,QString)), this, SLOT(onInputNameChanged(int,QString)) );
    QObject::connect( _imp->viewerNode, SIGNAL(clipPreferencesChanged()), this, SLOT(onClipPreferencesChanged()) );
    QObject::connect(_imp->viewerNode, &ViewerInstance::activeInputDataKindChanged, this, &ViewerTab::onActiveInputDataKindChanged);
    QObject::connect(_imp->viewerNode, &ViewerInstance::shaderViewInfoChanged, this, [this]() { refreshShaderViewRow(); });
    // The scene viewport syncs its stage on its own worker thread, off the main thread.
    QObject::connect(_imp->viewerNode, &ViewerInstance::sceneEvaluated, this, &ViewerTab::onSceneEvaluated, Qt::QueuedConnection);
    QObject::connect( _imp->viewerNode, SIGNAL(availableComponentsChanged()), this, SLOT(onAvailableComponentsChanged()) );
    InspectorNode* isInspector = dynamic_cast<InspectorNode*>( wrapperNode.get() );
    if (isInspector) {
        QObject::connect( isInspector, SIGNAL(activeInputsChanged()), this, SLOT(onActiveInputsChanged()) );
    }
    QObject::connect(_imp->viewerDisplay, SIGNAL(currentIndexChanged(int)), this,
                     SLOT(onDisplayTransformComboBoxChanged(int)));
    QObject::connect(_imp->viewerView, SIGNAL(currentIndexChanged(int)), this,
                     SLOT(onDisplayTransformComboBoxChanged(int)));
    QObject::connect(_imp->viewerLook, SIGNAL(currentIndexChanged(int)), this,
                     SLOT(onDisplayTransformComboBoxChanged(int)));
    QObject::connect( _imp->zoomCombobox, SIGNAL(currentIndexChanged(int)), this, SLOT(onZoomComboboxCurrentIndexChanged(int)) );
    QObject::connect( _imp->viewer, SIGNAL(zoomChanged(int)), this, SLOT(updateZoomComboBox(int)) );
    QObject::connect( _imp->gainBox, SIGNAL(valueChanged(double)), this, SLOT(onGainSpinBoxValueChanged(double)) );
    QObject::connect( _imp->gainSlider, SIGNAL(positionChanged(double)), this, SLOT(onGainSliderChanged(double)) );
    QObject::connect( _imp->currentFrameBox, SIGNAL(valueChanged(double)), this, SLOT(onCurrentTimeSpinBoxChanged(double)) );
    QObject::connect( _imp->play_Forward_Button, SIGNAL(clicked(bool)), this, SLOT(startPause(bool)) );
    QObject::connect( _imp->play_Backward_Button, SIGNAL(clicked(bool)), this, SLOT(startBackward(bool)) );
    QObject::connect( _imp->previousFrame_Button, SIGNAL(clicked()), this, SLOT(previousFrame()) );
    QObject::connect( _imp->nextFrame_Button, SIGNAL(clicked()), this, SLOT(nextFrame()) );
    QObject::connect( _imp->previousIncrement_Button, SIGNAL(clicked()), this, SLOT(previousIncrement()) );
    QObject::connect( _imp->nextIncrement_Button, SIGNAL(clicked()), this, SLOT(nextIncrement()) );
    QObject::connect( _imp->firstFrame_Button, SIGNAL(clicked()), this, SLOT(firstFrame()) );
    QObject::connect( _imp->lastFrame_Button, SIGNAL(clicked()), this, SLOT(lastFrame()) );
    QObject::connect( _imp->playbackMode_Button, SIGNAL(clicked(bool)), this, SLOT(togglePlaybackMode()) );
    QObject::connect( _imp->playBackInputButton, SIGNAL(clicked()), this, SLOT(onPlaybackInButtonClicked()) );
    QObject::connect( _imp->playBackOutputButton, SIGNAL(clicked()), this, SLOT(onPlaybackOutButtonClicked()) );
    QObject::connect( _imp->playBackInputSpinbox, SIGNAL(valueChanged(double)), this, SLOT(onPlaybackInSpinboxValueChanged(double)) );
    QObject::connect( _imp->playBackOutputSpinbox, SIGNAL(valueChanged(double)), this, SLOT(onPlaybackOutSpinboxValueChanged(double)) );
    QObject::connect( _imp->refreshButton, SIGNAL(clicked()), this, SLOT(refresh()) );
    QObject::connect( _imp->pauseButton, SIGNAL(clicked(bool)), this, SLOT(onPauseViewerButtonClicked(bool)) );
    QObject::connect( _imp->centerViewerButton, SIGNAL(clicked()), this, SLOT(centerViewer()) );
    QObject::connect( _imp->viewerNode, SIGNAL(viewerDisconnected()), this, SLOT(disconnectViewer()) );
    QObject::connect( _imp->fpsBox, SIGNAL(valueChanged(double)), this, SLOT(onSpinboxFpsChanged(double)) );
    QObject::connect( engine.get(), SIGNAL(renderFinished(int)), this, SLOT(onEngineStopped()) );
    QObject::connect( engine.get(), SIGNAL(renderStarted(bool)), this, SLOT(onEngineStarted(bool)) );

    _imp->staleCueClock.start();
    _imp->staleCueTimer.setSingleShot(true);
    // A coarse timer may fire early, which would cost an extra wake-up before each deadline.
    _imp->staleCueTimer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&_imp->staleCueTimer, &QTimer::timeout, this, &ViewerTab::onStaleCueTimeout);
    QObject::connect(_imp->viewerNode, &ViewerInstance::staleChanged, this, &ViewerTab::onViewerStaleChanged);
    QObject::connect(_imp->viewerNode, &ViewerInstance::plateOverrideChanged, this, [this]() { refreshPlateControls(); });
    QObject::connect(_imp->viewerNode, &ViewerInstance::viewerProcessChanged, this, [this]() {
        refreshViewerProcessButton();
        _imp->viewer->updatePersistentMessage();
    });
    QObject::connect(_imp->viewerNode, &ViewerInstance::staleProgressed, this, &ViewerTab::onViewerStaleProgressed);

    _imp->mustSetUpPlaybackButtonsTimer.setSingleShot(true);
    QObject::connect( &_imp->mustSetUpPlaybackButtonsTimer, SIGNAL(timeout()), this, SLOT(onSetDownPlaybackButtonsTimeout()) );
    manageSlotsForInfoWidget(0, true);

    QObject::connect( _imp->clipToProjectFormatButton, SIGNAL(clicked(bool)), this, SLOT(onClipToProjectButtonToggle(bool)) );
    QObject::connect( _imp->fullFrameProcessingButton, SIGNAL(clicked(bool)), this, SLOT(onFullFrameButtonToggle(bool)) );
    QObject::connect(_imp->autoProxyButton, SIGNAL(clicked(bool)), this, SLOT(onAutoProxyButtonToggle(bool)));
    QObject::connect(appPTR->getCurrentSettings().get(), &Settings::settingChanged, this, [this](KnobI* knob) {
        if (knob && (knob->getName() == "staleCueStyle")) {
            refreshStaleCue();

            return;
        }
        if (!knob || (knob->getName() != "autoProxyScrubbing")) {
            return;
        }
        const bool autoProxy = appPTR->getCurrentSettings()->isAutoProxyEnabled();
        QSignalBlocker blocker(_imp->autoProxyButton);
        _imp->autoProxyButton->setChecked(autoProxy);
        _imp->autoProxyButton->setDown(autoProxy);
    });
    QObject::connect( _imp->viewsComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(onViewsComboboxChanged(int)) );
    QObject::connect(_imp->enableViewerRoI, SIGNAL(clicked(bool)), this, SLOT(onEnableViewerRoIButtonToggle(bool)));
    QObject::connect( _imp->renderScaleCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(onRenderScaleComboIndexChanged(int)) );
    QObject::connect( _imp->activateRenderScale, SIGNAL(toggled(bool)), this, SLOT(onRenderScaleButtonClicked(bool)) );

    connectToViewerCache();

    for (std::list<NodeGuiPtr>::const_iterator it = existingNodesContext.begin(); it != existingNodesContext.end(); ++it) {
        createNodeViewerInterface(*it);
    }
    for (std::list<NodeGuiPtr>::const_iterator it = activePluginsContext.begin(); it != activePluginsContext.end(); ++it) {
        setPluginViewerInterface(*it);
    }

    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    _imp->viewerNode->setUiContext( getViewer() );
    loadViewerBars();

    {
        ProjectPtr project = getGui()->getApp()->getProject();
        _imp->colorManagement = project ? project->getColorManagement() : ProjectColorManagementPtr();
        if (_imp->colorManagement) {
            QPointer<ViewerTab> self(this);
            _imp->configChangedCallbackId = _imp->colorManagement->addConfigChangedCallback([self]() {
                if (self) {
                    QMetaObject::invokeMethod(self.data(), "onProjectColorConfigChanged", Qt::AutoConnection);
                }
            });
        }
        // The Project default entries name the project's viewer display and view, which a viewer following them shows.
        const char* const projectKnobNames[] = { "viewerDisplay", "viewerView" };
        for (const char* knobName : projectKnobNames) {
            KnobIPtr knob = project ? project->getKnobByName(knobName) : KnobIPtr();
            KnobSignalSlotHandlerPtr handler = knob ? knob->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
            if (handler) {
                QObject::connect(handler.get(), &KnobSignalSlotHandler::valueChanged, this, [this](ViewSpec, int, int) {
                    // Closing a project resets these knobs after its nodes are gone, while the tab waits for its deferred deletion.
                    ProjectPtr p = (getGui() && getGui()->getApp()) ? getGui()->getApp()->getProject() : ProjectPtr();
                    if (p && _imp->viewerNode && !p->isLoadingProject() && !p->isProjectClosing()) {
                        _imp->viewerNode->onProjectDisplayTransformChanged();
                        refreshDisplayTransformMenus();
                    }
                });
            }
        }
    }

    // The toolbar shows the viewer node's knobs, and follows them whoever sets them.
    for (const std::string& name : viewerKnobNames()) {
        KnobIPtr knob = _imp->viewerNode->getKnobByName(name);
        KnobSignalSlotHandlerPtr handler = knob ? knob->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
        if (handler) {
            QObject::connect(handler.get(), SIGNAL(valueChanged(ViewSpec, int, int)), this, SLOT(onViewerKnobValueChanged(ViewSpec, int, int)));
        }
    }
    refreshAllFromViewerKnobs();

    QTimer::singleShot( 25, _imp->timeLineGui, SLOT(recenterOnBounds()) );


    //Refresh the viewport lock state
    const std::list<ViewerTab*>& viewers = getGui()->getViewersList();
    if ( !viewers.empty() ) {
        ViewerTab* other = viewers.front();
        if ( other->isViewersSynchroEnabled() ) {
            double left, bottom, factor, par;
            other->getViewer()->getProjection(&left, &bottom, &factor, &par);
            _imp->viewer->setProjection(left, bottom, factor, par);
            _imp->syncViewerButton->setDown(true);
            _imp->syncViewerButton->setChecked(true);
        }
    }

    onActiveInputDataKindChanged();
}

bool
ViewerTab::reselectGroupOf(const NodePtr& node)
{
    if (!_imp->reselect) {
        // The session views the node's input itself, which brings the scene view up.
        createSceneViewport();
    }
    if (!_imp->reselect) {
        return false;
    }
    _imp->reselect->beginFor(node);

    return true;
}

SceneViewport*
ViewerTab::getSceneViewport() const
{
    return _imp->sceneViewport;
}

bool
ViewerTab::isShowingScene() const
{
    return _imp->sceneViewport && !_imp->sceneViewport->isHidden();
}

void
ViewerTab::createSceneViewport()
{
    ViewerInstance* node = _imp->viewerNode;

    if (!node || _imp->sceneViewport) {
        return;
    }
    _imp->sceneViewport = new SceneViewport(_imp->viewerSubContainer);
    _imp->sceneViewport->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    _imp->sceneViewport->hide();
    QObject::connect(_imp->sceneViewport, &SceneViewport::outOfDateChanged, this, &ViewerTab::onSceneOutOfDateChanged);
    QObject::connect(_imp->sceneViewport, &SceneViewport::sceneProgressed, this, &ViewerTab::onSceneProgressed);
    _imp->sceneViewport->setOverlayPenHandler([this](const SceneOverlayPenEvent& event) { return onSceneOverlayPen(event); });
    // Overlays change with their knobs and their nodes' own state, which say so only to the 2D
    // viewer's redraws, so the 3D view gathers them again a few times a second while shown.
    _imp->sceneOverlayTimer = new QTimer(this);
    _imp->sceneOverlayTimer->setInterval(100);
    QObject::connect(_imp->sceneOverlayTimer, &QTimer::timeout, this, &ViewerTab::refreshSceneOverlays);
    const int index = _imp->viewerSubContainerLayout->indexOf(_imp->viewer);
    _imp->sceneBreadcrumbBar = new SceneBreadcrumbBar(_imp->sceneViewport, _imp->viewerSubContainer);
    _imp->sceneBreadcrumbBar->hide();
    QObject::connect(_imp->sceneBreadcrumbBar, &SceneBreadcrumbBar::showInSceneGraphRequested, this, [this](const QStringList& paths) {
        if (Gui* gui = getGui()) {
            gui->showPrimsInSceneGraph(this, paths);
        }
    });
    _imp->viewerSubContainerLayout->insertWidget(index + 1, _imp->sceneBreadcrumbBar);
    _imp->viewerSubContainerLayout->insertWidget(index + 2, _imp->sceneViewport, 1);
    // The node offering a handle tool the view draws whose settings panel was opened last.
    const std::function<NodePtr()> openEditNode = [this]() -> NodePtr {
        Gui* gui = getGui();
        if (!gui) {
            return NodePtr();
        }
        const std::list<DockablePanel*> panels = gui->getVisiblePanels_mt_safe();
        for (DockablePanel* dockable : panels) {
            NodeSettingsPanel* panel = dynamic_cast<NodeSettingsPanel*>(dockable);
            NodeGuiPtr nodeGui = panel ? panel->getNode() : NodeGuiPtr();
            NodePtr panelNode = nodeGui ? nodeGui->getNode() : NodePtr();
            if (panelNode && panelNode->isActivated() && NodeViewerContext::findHandleTool(panelNode->getPluginID())
                && _imp->sceneViewport && _imp->sceneViewport->drawsHandleOf(panelNode)) {
                return panelNode;
            }
        }

        return NodePtr();
    };
    _imp->sceneViewport->setTransformNodeProvider(openEditNode);
    _imp->sceneViewport->setOpenNodesProvider([this]() -> std::vector<NodePtr> {
        std::vector<NodePtr> nodes;
        Gui* gui = getGui();
        if (!gui) {
            return nodes;
        }
        for (DockablePanel* dockable : gui->getVisiblePanels_mt_safe()) {
            NodeSettingsPanel* panel = dynamic_cast<NodeSettingsPanel*>(dockable);
            NodeGuiPtr nodeGui = panel ? panel->getNode() : NodeGuiPtr();
            NodePtr panelNode = nodeGui ? nodeGui->getNode() : NodePtr();
            if (panelNode && panelNode->isActivated()) {
                nodes.push_back(panelNode);
            }
        }

        return nodes;
    });
    if (Gui* gui = getGui()) {
        // The guides are asked for on paint, and a panel opening or closing paints nothing here.
        SceneViewport* viewport = _imp->sceneViewport;
        QObject::connect(gui, &Gui::settingsPanelsChanged, viewport, [viewport]() { viewport->update(); });
    }
    _imp->sceneViewport->setViewedNodeProvider([this]() -> NodePtr {
        return getSceneViewedNode();
    });
    _imp->sceneViewport->setSelectedNodesProvider([this]() -> std::vector<NodePtr> {
        std::vector<NodePtr> nodes;
        Gui* gui = getGui();
        NodeGraph* graph = gui ? gui->getLastSelectedGraph() : nullptr;
        if (!graph && _imp->viewerNode) {
            const NodePtr viewerNode = _imp->viewerNode->getNode();
            const NodeCollectionPtr group = viewerNode ? viewerNode->getGroup() : NodeCollectionPtr();
            graph = group ? dynamic_cast<NodeGraph*>(group->getNodeGraph()) : nullptr;
        }
        if (!graph) {
            return nodes;
        }
        for (const NodeGuiPtr& nodeGui : graph->getSelectedNodes()) {
            const NodePtr selected = nodeGui ? nodeGui->getNode() : NodePtr();
            if (selected && selected->isActivated()) {
                nodes.push_back(selected);
            }
        }

        return nodes;
    });
    _imp->sceneViewport->setEvaluationContextProvider([this]() -> SceneEvaluationContext {
        return _imp->viewerNode ? _imp->viewerNode->getSceneEvaluationContext() : SceneEvaluationContext();
    });
    // A double click selects the nodes that own what it targets, in the graph of the clicked
    // prim's owner, and opens that owner's settings panel.
    _imp->sceneViewport->setEditTargetHandler([this](const std::vector<NodePtr>& owners, const NodePtr& opened) {
        if (owners.empty()) {
            return;
        }
        const NodePtr first = opened ? opened : owners.back();
        const NodeGuiPtr firstGui = std::dynamic_pointer_cast<NodeGui>(first->getNodeGui());
        NodeGraph* graph = firstGui ? firstGui->getDagGui() : nullptr;
        if (!graph) {
            return;
        }
        NodesGuiList selection;
        for (const NodePtr& owner : owners) {
            const NodeGuiPtr ownerGui = owner ? std::dynamic_pointer_cast<NodeGui>(owner->getNodeGui()) : NodeGuiPtr();
            if (ownerGui && (ownerGui->getDagGui() == graph) && (ownerGui != firstGui)) {
                selection.push_back(ownerGui);
            }
        }
        // The last selected is the current node.
        selection.push_back(firstGui);
        graph->setSelection(selection);
        if (opened) {
            openNodePanel(firstGui);
        } else if (Gui* gui = graph->getGui()) {
            gui->setLastSelectedGraph(graph);
        }
    });
    if (Gui* gui = getGui()) {
        // Every graph, those opened later included, forwards its selection changes to the Gui.
        SceneViewport* viewport = _imp->sceneViewport;
        QObject::connect(gui, &Gui::nodeSelectionChanged, viewport, [viewport]() { viewport->update(); });
    }
    _imp->sceneViewport->setPlateViewerNode(node->getNode());
    // Texture paint, GeoAttribPaint and GeoPin each take the view's presses and set what it shows,
    // so only the one whose settings panel was opened last is live.
    enum SceneToolEnum {
        eSceneToolNone,
        eSceneToolTexturePaint,
        eSceneToolAttribPaint,
        eSceneToolGeoPin,
    };
    const std::function<NodePtr(SceneToolEnum)> sceneToolNode = [this](SceneToolEnum wanted) -> NodePtr {
        Gui* gui = getGui();
        if (!gui) {
            return NodePtr();
        }
        const std::list<DockablePanel*> panels = gui->getVisiblePanels_mt_safe();
        for (DockablePanel* dockable : panels) {
            NodeSettingsPanel* panel = dynamic_cast<NodeSettingsPanel*>(dockable);
            NodeGuiPtr nodeGui = panel ? panel->getNode() : NodeGuiPtr();
            NodePtr panelNode = nodeGui ? nodeGui->getNode() : NodePtr();
            if (!panelNode || !panelNode->isActivated()) {
                continue;
            }
            SceneToolEnum kind = eSceneToolNone;
            if (panelNode->getPluginID() == PLUGINID_NATRON_GEOATTRIBPAINT) {
                kind = eSceneToolAttribPaint;
            } else if (panelNode->getPluginID() == PLUGINID_NATRON_GEOPIN) {
                kind = eSceneToolGeoPin;
            } else if (dynamic_cast<TexturePaintBase*>(panelNode->getEffectInstance().get())) {
                kind = eSceneToolTexturePaint;
            }
            if (kind != eSceneToolNone) {
                return (kind == wanted) ? panelNode : NodePtr();
            }
        }

        return NodePtr();
    };
    const std::function<NodePtr()> paintNode = [sceneToolNode]() { return sceneToolNode(eSceneToolTexturePaint); };
    _imp->sceneViewport->setPaintNodeProvider(paintNode);
    _imp->sceneViewport->setAttribPaintNodeProvider([sceneToolNode]() { return sceneToolNode(eSceneToolAttribPaint); });
    _imp->sceneViewport->setGeoPinNodeProvider([sceneToolNode]() { return sceneToolNode(eSceneToolGeoPin); });
    if (Gui* gui = getGui()) {
        if (GuiAppInstancePtr guiApp = gui->getApp()) {
            QObject::connect(guiApp.get(), &GuiAppInstance::panelForegroundChanged, _imp->sceneViewport, &SceneViewport::refreshAttribPaintTarget, Qt::UniqueConnection);
            QObject::connect(guiApp.get(), &GuiAppInstance::panelForegroundChanged, _imp->sceneViewport, &SceneViewport::refreshGeoPinTarget, Qt::UniqueConnection);
            // The viewer shows a GeoTexturePaint's binding on the geometry feeding it while its
            // panel is open. While that applies, edits of that node re-render the viewer through
            // the downstream walks, as the viewer registers itself with the node.
            const auto refreshPreview = [this, paintNode]() {
                if (!_imp->viewerNode) {
                    return;
                }
                NodePtr previewNode = paintNode();
                if (previewNode && !dynamic_cast<GeoTexturePaint*>(previewNode->getEffectInstance().get())) {
                    previewNode.reset();
                }
                const NodePtr appliedBefore = _imp->viewerNode->getAppliedGeometryPaintPreview();
                _imp->viewerNode->setGeometryPaintPreview(previewNode);
                if (_imp->viewerNode->getAppliedGeometryPaintPreview() != appliedBefore) {
                    _imp->viewerNode->renderCurrentFrame(true);
                }
            };
            QObject::connect(guiApp.get(), &GuiAppInstance::panelForegroundChanged, this, refreshPreview);
            refreshPreview();
        }
    }
    const auto budgetNode = [this]() -> NodePtr {
        return _imp->viewerNode ? _imp->viewerNode->getNode() : NodePtr();
    };
    const auto budgetEdit = [this](const QString& text, const std::function<void()>& apply) {
        editViewerKnobs(text, apply);
    };
    _imp->sceneViewport->setPolygonBudgetKnobs(budgetNode, budgetEdit);
    refreshSceneDisplayTransform();
    {
        SceneViewport::SelectionActions actions;
        actions.setOnNodeBlocker = [this](const QStringList& paths) -> QString {
            return SceneSelectionActions::setOnNodeBlocker(getGui(), paths);
        };
        actions.setOnNode = [this](const QStringList& paths) {
            SceneSelectionActions::setOnCurrentNode(getGui(), paths);
        };
        actions.createFromSelection = [this](const QStringList& paths) {
            SceneSelectionActions::createFromSelection(getGui(), getSceneViewedNode(), paths);
        };
        actions.createFromComponents = [this](const GeoDetailConstPtr& detail, const GeoComponentSelection& selection) {
            SceneSelectionActions::createFromComponents(getGui(), getSceneViewedNode(), detail, selection);
        };
        auto reselect = std::make_shared<SceneSelectionActions::ReselectSession>(getGui(), this, _imp->sceneViewport);
        _imp->reselect = reselect;
        actions.reselect = [reselect]() { reselect->begin(); };
        actions.commitReselect = [reselect](const GeoComponentSelection& selection) { reselect->commit(selection); };
        actions.cancelReselect = [reselect]() { reselect->cancel(); };
        _imp->sceneViewport->setSelectionActions(actions);
    }
    {
        SceneTransformOwnerTarget::Context context;
        context.viewedNode = [this]() -> NodePtr {
            return getSceneViewedNode();
        };
        context.evaluationContext = [this]() -> SceneEvaluationContext {
            return _imp->viewerNode->getSceneEvaluationContext();
        };
        context.openEditNode = openEditNode;
        context.shownScene = [this]() -> ScenePayload {
            return _imp->sceneViewport ? _imp->sceneViewport->getRenderer().getSyncedPayload() : ScenePayload();
        };
        context.undoHistory = [this]() -> UndoHistory* {
            Gui* gui = getGui();

            return gui ? gui->getUndoHistory() : nullptr;
        };
        _imp->sceneViewport->setTransformTarget(std::make_shared<SceneTransformOwnerTarget>(context));
    }
    _imp->sceneViewport->setCameraNodeProvider([this](const std::string& primPath) -> NodePtr {
        std::set<Node*> visited;

        return findCameraNode(getSceneViewedNode(), primPath, &visited);
    });
    if (Gui* gui = getGui()) {
        _imp->sceneViewport->setUndoHistory(gui->getUndoHistory());
    }
    {
        // Called on the viewport's load thread, and not once the viewport is destroyed.
        const std::weak_ptr<EffectInstance> viewer = _imp->viewerNode->shared_from_this();
        const SceneViewportRenderer::LoadSetEvaluator evaluate = [viewer](const SceneLoadSetPtr& loadSet,
                                                                          ScenePayload* payload,
                                                                          SceneLoadReachPtr* reach) {
            const EffectInstancePtr effect = viewer.lock();
            ViewerInstance* instance = dynamic_cast<ViewerInstance*>(effect.get());
            std::string error;

            return instance && instance->evaluateSceneForLoadSet(loadSet, payload, reach, &error);
        };
        const SceneViewportRenderer::LoadSetCommitted committed = [this, viewer](const SceneLoadSetPtr& loadSet,
                                                                                 bool reevaluate) {
            const EffectInstancePtr effect = viewer.lock();
            ViewerInstance* instance = dynamic_cast<ViewerInstance*>(effect.get());
            if (!instance) {
                return;
            }
            // Set here rather than on the main thread, so an evaluation starting meanwhile
            // already matches on what the stage now loads.
            instance->setSceneLoadSet(loadSet);
            if (!reevaluate) {
                return;
            }
            QMetaObject::invokeMethod(this, [this]() {
                if (_imp->viewerNode && isShowingScene()) {
                    _imp->viewerNode->renderCurrentFrame(true);
                } }, Qt::QueuedConnection);
        };
        _imp->sceneViewport->setLoadSetEvaluator(evaluate, committed);
    }
    QObject::connect(_imp->sceneViewport, &SceneViewport::rendererChanged, this, &ViewerTab::refreshSceneRenderRow);
    QObject::connect(_imp->sceneViewport, &SceneViewport::refineStateChanged, this, &ViewerTab::refreshRefineSamplesLabel);
    QObject::connect(_imp->sceneViewport, &SceneViewport::cameraExposureChanged, this, &ViewerTab::refreshCameraExposureControls);
    QObject::connect(_imp->sceneViewport, &SceneViewport::geoPickModeChanged, _imp->sceneToolBar, [this](int mode) {
        _imp->sceneToolBar->setPickMode(mode);
    });
    _imp->sceneToolBar->setPickModeCallback([this](int mode) {
        if (_imp->sceneViewport) {
            _imp->sceneViewport->setGeoPickMode((GeoComponentEnum)mode);
        }
    });
    _imp->sceneToolBar->setViewport(_imp->sceneViewport);
    _imp->sceneDisplayBar->setViewport(_imp->sceneViewport);
    _imp->groupList = new GeoGroupList(_imp->sceneViewport);
    // Native, so that it shows above the scene view's present window rather than under it; its
    // parent is native already, so no widget outside the view turns native with it.
    _imp->groupList->setAttribute(Qt::WA_NativeWindow);
    _imp->groupList->setHighlightColours(_imp->bars.groupColours);
    _imp->groupList->setHighlightCallback([this]() {
        _imp->bars.groupColours = _imp->groupList->highlightColours();
        if (_imp->viewerNode) {
            _imp->viewerNode->setViewerBars(_imp->bars);
            if (Gui* gui = getGui()) {
                gui->getApp()->triggerAutoSave();
            }
        }
        refreshSceneRenderFromKnobs();
    });
    _imp->sceneDisplayBar->setGroupListCallback([this](bool shown) {
        if (_imp->groupList) {
            _imp->groupList->setRequested(shown);
        }
    });
    _imp->sceneTopBar->setViewport(_imp->sceneViewport);
    _imp->sceneViewport->setContextMenuExtender([this](QMenu* menu) { extendSceneContextMenu(menu); });
    refreshSceneRenderFromKnobs();
    // Before the first sync, so that the saved loads go out with the scene's first stage.
    _imp->sceneViewport->restoreSceneView(node->getLoadedSceneView());
    // They were saved against the scene shown now, which must not cancel them as another's.
    _imp->sceneLoadsNode = getSceneViewedNode();
    SceneViewport* viewport = _imp->sceneViewport;
    node->setSceneViewSaver([viewport](Serialization::SceneViewSerialization* serialization) { viewport->saveSceneView(serialization); });
}

void
ViewerTab::onActiveInputDataKindChanged()
{
    ViewerInstance* node = _imp->viewerNode;

    if (!node) {
        return;
    }

    refreshCompositingOperatorFromKnob();

    const bool scene = node->getActiveInputDisplay() != ViewerInstance::eActiveDisplayImage;
    refreshView3DButton();
    if (!scene && isShowingScene() && !getSceneViewedNode()) {
        // An empty input keeps the scene view and its stage: showing the image viewer builds its GL
        // context on the main thread, and a reconnect would flip straight back and reload.
        Q_EMIT sceneViewChanged();

        return;
    }
    if (scene && !_imp->sceneViewport) {
        createSceneViewport();
    }
    if (!_imp->sceneViewport) {
        return;
    }
    if (scene) {
        _imp->viewer->hide();
        _imp->sceneBreadcrumbBar->show();
        _imp->sceneViewport->show();
        showEvaluatedScene(getTimeLine()->currentFrame(), false);
        _imp->sceneOverlayTimer->start();
        refreshSceneOverlays();
    } else {
        _imp->sceneOverlayTimer->stop();
        _imp->sceneBreadcrumbBar->hide();
        _imp->sceneViewport->hide();
        refreshSceneOverlays();
        // Lets go of the scene's layers; the viewport keeps its stage and engine for the next one.
        _imp->sceneHandedOver = ScenePayload();
        _imp->sceneViewport->clearScene();
        _imp->viewer->show();
    }
    refreshSceneRenderRow();
    refreshCameraExposureControls();
    applyStaleCueInput();
    Q_EMIT sceneViewChanged();
} // onActiveInputDataKindChanged

NodePtr
ViewerTab::getSceneViewedNode() const
{
    // The scene view shows input A.
    if (!_imp->viewerNode) {
        return NodePtr();
    }
    // The scene tools belong to the scene the image node reads: an edit cannot land downstream of the image node.
    NodePtr sceneNode;
    if (_imp->viewerNode->getActiveDisplaySceneNode(&sceneNode)) {
        return sceneNode;
    }
    int a = -1, b = -1;
    _imp->viewerNode->getActiveInputs(a, b);
    EffectInstancePtr input = (a >= 0) ? _imp->viewerNode->getInput(a) : EffectInstancePtr();

    return input ? input->getNode() : NodePtr();
}

void
ViewerTab::onView3DButtonClicked(bool checked)
{
    editViewerKnobs(tr("View 3D"), [this, checked]() {
        _imp->setViewerValue<bool>(kViewerParamView3D, checked);
    });
    refreshView3DButton();
}

void
ViewerTab::refreshView3DButton()
{
    if (!_imp->view3DButton || !_imp->viewerNode) {
        return;
    }
    const bool shown = _imp->viewerNode->getActiveInputDisplay() != ViewerInstance::eActiveDisplayImage;
    QSignalBlocker blocker(_imp->view3DButton);
    _imp->view3DButton->setChecked(shown);
    _imp->view3DButton->setDown(shown);
    _imp->view3DButton->setEnabled(_imp->viewerNode->canSwitchTo3D());
}

void
ViewerTab::refreshSceneDisplayTransform()
{
    if (!_imp->sceneViewport) {
        return;
    }
    SceneViewportRenderer::DisplayTransform transform;
    ProjectPtr project = (getGui() && getGui()->getApp()) ? getGui()->getApp()->getProject() : ProjectPtr();
    ProjectColorManagementPtr colorManagement = project ? project->getColorManagement() : ProjectColorManagementPtr();
    if (colorManagement) {
        transform.config = colorManagement->getConfig();
        transform.colorSpace = project->getWorkingColorSpace();
    }
    if (_imp->viewerNode) {
        // Resolved as the 2D viewer does: a knob on the project default takes the project's display and view, and a look the config does not list is none.
        _imp->viewerNode->getResolvedDisplayTransform(&transform.display, &transform.view, &transform.look);
        transform.gain = _imp->viewerNode->getGain();
        transform.gamma = _imp->viewerNode->getGamma();
    }
    transform.applyCameraExposure = _imp->viewerValue<bool>(kViewerParamApplyCameraExposure, true);
    _imp->sceneViewport->setDisplayTransform(transform);
}

void
ViewerTab::refreshCameraExposureControls()
{
    if (!_imp->applyCameraExposureButton || !_imp->cameraExposureLabel) {
        return;
    }
    const bool apply = _imp->viewerValue<bool>(kViewerParamApplyCameraExposure, true);
    SceneViewportRenderer::CameraExposure exposure;
    if (_imp->sceneViewport && isShowingScene()) {
        exposure = _imp->sceneViewport->getRenderer().getCameraExposure();
    }
    {
        QSignalBlocker blocker(_imp->applyCameraExposureButton);
        _imp->applyCameraExposureButton->setChecked(apply);
        _imp->applyCameraExposureButton->setDown(apply);
    }
    _imp->applyCameraExposureButton->setEnabled(exposure.authored);
    _imp->cameraExposureLabel->setEnabled(exposure.authored);
    const QString text = exposure.authored ? QString::number(exposure.stops, 'f', 1) : QString();
    if (_imp->cameraExposureLabel->text() != text) {
        _imp->cameraExposureLabel->setText(text);
    }
}

void
ViewerTab::onApplyCameraExposureButtonClicked(bool apply)
{
    editViewerKnobs(tr("Apply Camera Exposure"), [this, apply]() {
        _imp->setViewerValue<bool>(kViewerParamApplyCameraExposure, apply);
    });
    refreshCameraExposureControls();
    refreshSceneDisplayTransform();
}

void
ViewerTab::onSceneEvaluated(int textureIndex)
{
    // Only A is shown in the scene view.
    if (textureIndex == 0) {
        showEvaluatedScene(getTimeLine()->currentFrame(), true);
    }
}

void
ViewerTab::showEvaluatedScene(int frame,
                              bool onlyNewGeometry)
{
    if (!_imp->viewerNode || !isShowingScene()) {
        if (_imp->infoWidget[0]) {
            _imp->infoWidget[0]->setShowingKeptSimulationFrame(false);
        }

        return;
    }
    const NodePtr viewedNode = getSceneViewedNode();
    if (viewedNode != _imp->sceneViewedNode.lock()) {
        _imp->sceneViewedNode = viewedNode;
        Q_EMIT sceneViewedNodeChanged();
    }
    ScenePayload scene;
    std::string error;
    SceneLoadSetPtr loadSet;
    SceneLoadReachPtr reach;
    const bool ok = _imp->viewerNode->getLastEvaluatedScene(0, &scene, &error, &loadSet, &reach);
    {
        std::string renderCamera;
        if (_imp->viewerNode->getActiveInputDisplay() == ViewerInstance::eActiveDisplayImageScene) {
            _imp->viewerNode->getLastEvaluatedSceneDisplay(0, &renderCamera, NULL);
        }
        _imp->sceneViewport->setRenderCameraPath(QString::fromStdString(renderCamera));
    }
    if (!ok && error.empty()) {
        // Not evaluated yet: the evaluation the kind change started reports back here.
        return;
    }
    bool keptFrame = false;
    if (ok) {
        const std::vector<std::shared_ptr<GeoSolverCache>> solvers = GeoSolverCache::upstreamOf(viewedNode);
        for (const std::shared_ptr<GeoSolverCache>& solver : solvers) {
            keptFrame = keptFrame || solver->outputKeptFrame(frame);
        }
    }
    if (_imp->infoWidget[0]) {
        _imp->infoWidget[0]->setShowingKeptSimulationFrame(keptFrame);
    }
    if (!ok) {
        _imp->sceneHandedOver = ScenePayload();
        _imp->sceneViewport->setError(QString::fromStdString(error));
        _imp->sceneCookErrorShown = true;

        return;
    }
    QStringList messages;
    for (const std::string& message : _imp->viewerNode->getLastEvaluatedSceneMessages(0)) {
        messages << QString::fromStdString(message);
    }
    _imp->sceneViewport->setHudMessages(messages);
    if (_imp->viewerNode->getActiveInputDataKind() == eDataKindGeometry) {
        const bool changed = _imp->viewerNode->showGeometryFrame(0, frame);
        // The geometry layer refreshes in place, but the layers stacked over it, such as a texture
        // paint preview's binding, change the stack without changing the geometry. A failed cook
        // took the scene off the view, and the good cook after it may serve the very detail shown
        // before the failure, from the cache: it is new to the view all the same.
        if (!changed && onlyNewGeometry && scene.isSameStack(_imp->sceneHandedOver) && !_imp->sceneCookErrorShown) {
            return;
        }
    }
    double fps = 24.;
    if (getGui() && getGui()->getApp()) {
        fps = getGui()->getApp()->getProjectFrameRate();
    }
    if (viewedNode != _imp->sceneLoadsNode.lock()) {
        _imp->sceneLoadsNode = viewedNode;
        _imp->sceneViewport->cancelPendingLoads();
    }
    _imp->sceneViewport->setSceneEvaluatedFor(loadSet, reach);
    _imp->sceneHandedOver = scene;
    _imp->sceneViewport->setScene(scene, frame, fps);
    _imp->sceneCookErrorShown = false;
}

void
ViewerTab::editViewerKnobs(const QString& text,
                           const std::function<void()>& apply,
                           quint64 gestureKey)
{
    NodePtr node = _imp->viewerNode ? _imp->viewerNode->getNode() : NodePtr();
    UndoHistory* history = getGui() ? getGui()->getUndoHistory() : 0;

    if (!node || !history) {
        apply();

        return;
    }
    history->push(new ViewerKnobsCommand(node, text, apply, gestureKey), UndoScope(UndoScope::holderForNode(node)));
}

void
ViewerTab::commitWipeControls(const QPointF& center,
                              double mixAmount,
                              double angle)
{
    editViewerKnobs(tr("Wipe"), [this, center, mixAmount, angle]() {
        _imp->setViewerValue<double>(kViewerParamWipeCenter, center.x(), 0);
        _imp->setViewerValue<double>(kViewerParamWipeCenter, center.y(), 1);
        _imp->setViewerValue<double>(kViewerParamWipeAmount, mixAmount);
        _imp->setViewerValue<double>(kViewerParamWipeAngle, angle);
    });
    refreshWipeAndRoIFromKnobs();
}

void
ViewerTab::setWipeControls(const QPointF& center,
                           double mixAmount,
                           double angle)
{
    {
        ViewerKnobEdits edits(_imp->viewerNode ? _imp->viewerNode->getNode() : NodePtr());
        _imp->setViewerValue<double>(kViewerParamWipeCenter, center.x(), 0);
        _imp->setViewerValue<double>(kViewerParamWipeCenter, center.y(), 1);
        _imp->setViewerValue<double>(kViewerParamWipeAmount, mixAmount);
        _imp->setViewerValue<double>(kViewerParamWipeAngle, angle);
    }
    refreshWipeAndRoIFromKnobs();
}

void
ViewerTab::commitUserRoI(const RectD& roi)
{
    editViewerKnobs(tr("Region Of Interest"), [this, roi]() {
        writeUserRoIKnobs(roi);
    });
    refreshWipeAndRoIFromKnobs();
}

void
ViewerTab::onViewerKnobValueChanged(ViewSpec /*view*/,
                                    int /*dimension*/,
                                    int /*reason*/)
{
    KnobSignalSlotHandler* handler = qobject_cast<KnobSignalSlotHandler*>(sender());
    KnobIPtr knob = handler ? handler->getKnob() : KnobIPtr();

    if (knob) {
        refreshFromViewerKnob(knob->getName());
    }
}

void
ViewerTab::refreshFromViewerKnob(const std::string& name)
{
    if ((name == kViewerParamEnableGain) || (name == kViewerParamGain) || (name == kViewerParamEnableGamma) || (name == kViewerParamGamma) || (name == kViewerParamCheckerboard)) {
        refreshColorControlsFromKnobs();
    } else if ((name == kViewerParamDisplay) || (name == kViewerParamView) || (name == kViewerParamLook)) {
        refreshDisplayTransformMenus();
    } else if (name == kViewerParamDisplayChannels) {
        _imp->viewerChannels->setCurrentIndex_no_emit(_imp->viewerValue<int>(kViewerParamDisplayChannels, 1));
    } else if ((name == kViewerParamLayer) || (name == kViewerParamAlphaChannel)) {
        refreshLayerAndAlphaChannelComboBox();
    } else if ((name == kViewerParamAInput) || (name == kViewerParamBInput)) {
        refreshInputMenusFromKnobs();
    } else if (name == kViewerParamOperation) {
        refreshCompositingOperatorFromKnob();
    } else if ((name == kViewerParamWipeCenter) || (name == kViewerParamWipeAmount) || (name == kViewerParamWipeAngle) || (name == kViewerParamEnableUserRoI) || (name == kViewerParamUserRoIBottomLeft) || (name == kViewerParamUserRoISize)) {
        refreshWipeAndRoIFromKnobs();
    } else if ((name == kViewerParamClipToFormat) || (name == kViewerParamFullFrame) || (name == kViewerParamEnableDownscale) || (name == kViewerParamDownscaleLevel)) {
        refreshProcessingButtonsFromKnobs();
    } else if (name == kViewerParamActiveView) {
        refreshViewsMenuFromKnob();
        // The inputs' layers can differ from one view to another.
        refreshLayerAndAlphaChannelComboBox();
        abortRendering();
        _imp->viewerNode->renderCurrentFrame(true);
    } else if ((name == kViewerParamEnableFps) || (name == kViewerParamFps)) {
        refreshFpsFromKnobs();
    } else if ((name == kViewerParamInPoint) || (name == kViewerParamOutPoint)) {
        refreshFrameRangeFromKnobs();
        abortViewersAndRefresh();
    } else if ((name == kViewerParamMaxSamples) || (name == kViewerParamRefinementPaused) || (name == kViewerParamRenderEverything) || isMarkerKnob(name)
               || (name == kViewerParamSdfAdaptivity) || (name == kViewerParamVisualisers) || (name == kViewerParamShowVisualisers)) {
        refreshSceneRenderFromKnobs();
    } else if (name == kViewerParamApplyCameraExposure) {
        refreshCameraExposureControls();
        refreshSceneDisplayTransform();
    } else if ((name == kViewerParamPolygonBudget) || (name == kViewerParamPolygonLimit) || (name == kViewerParamLoadBudget) || (name == kViewerParamLoadLimit) || (name == kViewerParamCountWholeScene) || (name == kViewerParamCullDistance) || (name == kViewerParamFractionDistance) || (name == kViewerParamFractionPercent) || (name == kViewerParamBudgetBoxes)) {
        if (_imp->sceneViewport) {
            _imp->sceneViewport->refreshPolygonBudget();
        }
    } else if (name == kViewerParamMapSiblingOverlays) {
        refreshMapSiblingOverlaysFromKnob();
    } else if (name == kViewerParamView3D) {
        refreshView3DButton();
    } else if ((name == kViewerParamPlateEnabled) || (name == kViewerParamPlateInput) || (name == kViewerParamPlateOpacity)) {
        refreshPlateControls();
    } else if ((name == kViewerParamShaderShape) || (name == kViewerParamShaderRenderer) || (name == kViewerParamShaderResolution) || (name == kViewerParamShaderSamples)
               || (name == kViewerParamShaderUdimTile) || (name == kViewerParamShaderUdimAll) || (name == kViewerParamShaderSize) || (name == kViewerParamShaderEnvironment)
               || (name == kViewerParamShaderLightRotation) || (name == kViewerParamShaderLightTilt)) {
        refreshShaderViewRow();
    }
}

void
ViewerTab::refreshAllFromViewerKnobs()
{
    refreshColorControlsFromKnobs();
    refreshDisplayTransformMenus();
    _imp->viewerChannels->setCurrentIndex_no_emit(_imp->viewerValue<int>(kViewerParamDisplayChannels, 1));
    refreshLayerAndAlphaChannelComboBox();
    refreshInputMenusFromKnobs();
    refreshWipeAndRoIFromKnobs();
    refreshProcessingButtonsFromKnobs();
    refreshViewsMenuFromKnob();
    refreshFpsFromKnobs();
    refreshFrameRangeFromKnobs();
    refreshSceneRenderFromKnobs();
    refreshCameraExposureControls();
    if (_imp->sceneViewport) {
        _imp->sceneViewport->refreshPolygonBudget();
    }
    refreshMapSiblingOverlaysFromKnob();
    refreshView3DButton();
    refreshPlateControls();
    refreshShaderViewRow();
    refreshViewerProcessButton();
}

void
ViewerTab::createShaderViewRow()
{
    QWidget* row = new QWidget(this);
    row->setObjectName(QString::fromUtf8("shaderViewRow"));
    QHBoxLayout* layout = new QHBoxLayout(row);
    layout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
    layout->setContentsMargins(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(NATRON_DENSITY_TOOLBAR_SPACING),
                               TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(NATRON_DENSITY_TOOLBAR_SPACING));
    _imp->shaderViewRow = row;
    _imp->mainLayout->addWidget(row);

    const auto addLabel = [row, layout](const QString& text, const char* knob) {
        Label* label = new Label(text, row);
        label->setObjectName(QString::fromUtf8(knob) + QString::fromUtf8("Label"));
        layout->addWidget(label);

        return label;
    };
    const auto hintOf = [this](const char* knob) {
        const KnobIPtr k = _imp->viewerNode ? _imp->viewerNode->getKnobByName(knob) : KnobIPtr();

        return k ? NATRON_NAMESPACE::convertFromPlainText(QString::fromStdString(k->getHintToolTip()), NATRON_NAMESPACE::WhiteSpaceNormal) : QString();
    };
    const auto addMenu = [this, row, layout, hintOf](const char* knob, const QString& label, const QStringList& entries) {
        ComboBox* menu = new ComboBox(row);
        menu->setObjectName(QString::fromUtf8(knob));
        menu->setFocusPolicy(Qt::NoFocus);
        menu->setToolTip(hintOf(knob));
        for (const QString& entry : entries) {
            menu->addItem(entry);
        }
        layout->addWidget(menu);
        QObject::connect(menu, QOverload<int>::of(&ComboBox::currentIndexChanged), this, [this, knob, label](int index) {
            editViewerKnobs(label, [this, knob, index]() { _imp->setViewerValue<int>(knob, index); });
            refreshShaderViewRow();
        });

        return menu;
    };
    const auto addNumber = [this, row, layout, hintOf](const char* knob, const QString& label, bool isInt, double minimum, double maximum) {
        SpinBox* box = new SpinBox(row, isInt ? SpinBox::eSpinBoxTypeInt : SpinBox::eSpinBoxTypeDouble);
        box->setObjectName(QString::fromUtf8(knob));
        box->setToolTip(hintOf(knob));
        box->setMinimum(minimum);
        box->setMaximum(maximum);
        layout->addWidget(box);
        QObject::connect(box, &SpinBox::valueChanged, this, [this, knob, label, isInt](double value) {
            editViewerKnobs(label, [this, knob, value, isInt]() {
                if (isInt) {
                    _imp->setViewerValue<int>(knob, (int)std::lround(value));
                } else {
                    _imp->setViewerValue<double>(knob, value);
                }
            });
            refreshShaderViewRow();
        });

        return box;
    };

    addLabel(tr("Shape"), kViewerParamShaderShape);
    _imp->shaderViewShape = addMenu(kViewerParamShaderShape, tr("Shape"), { tr("Tile"), tr("Sphere"), tr("Shader Ball") });
    _imp->shaderViewRendererLabel = addLabel(tr("Renderer"), kViewerParamShaderRenderer);
    _imp->shaderViewRenderer = addMenu(kViewerParamShaderRenderer, tr("Renderer"), { tr("Storm"), tr("Cycles"), tr("MoonRay") });
    addLabel(tr("Resolution"), kViewerParamShaderResolution);
    QStringList resolutions;
    for (int pixels : ViewerInstance::getShaderViewResolutions()) {
        resolutions.push_back(QString::number(pixels));
    }
    _imp->shaderViewResolution = addMenu(kViewerParamShaderResolution, tr("Resolution"), resolutions);
    addLabel(tr("Samples"), kViewerParamShaderSamples);
    _imp->shaderViewSamples = addNumber(kViewerParamShaderSamples, tr("Samples"), true, 1, INT_MAX);
    addLabel(tr("UDIM Tile"), kViewerParamShaderUdimTile);
    _imp->shaderViewUdimTile = addNumber(kViewerParamShaderUdimTile, tr("UDIM Tile"), true, 1001, 1100);

    _imp->shaderViewUdimAll = new QCheckBox(tr("UDIM All"), row);
    _imp->shaderViewUdimAll->setObjectName(QString::fromUtf8(kViewerParamShaderUdimAll));
    _imp->shaderViewUdimAll->setFocusPolicy(Qt::NoFocus);
    _imp->shaderViewUdimAll->setToolTip(hintOf(kViewerParamShaderUdimAll));
    layout->addWidget(_imp->shaderViewUdimAll);
    QObject::connect(_imp->shaderViewUdimAll, &QCheckBox::clicked, this, [this](bool on) {
        editViewerKnobs(tr("UDIM All"), [this, on]() { _imp->setViewerValue<bool>(kViewerParamShaderUdimAll, on); });
        refreshShaderViewRow();
    });
    _imp->shaderViewUdimNote = new Label(tr("(UDIM All applies to the Tile)"), row);
    _imp->shaderViewUdimNote->setObjectName(QString::fromUtf8("shaderViewUdimNote"));
    layout->addWidget(_imp->shaderViewUdimNote);

    addLabel(tr("Size"), kViewerParamShaderSize);
    _imp->shaderViewSize = addNumber(kViewerParamShaderSize, tr("Size"), false, 1e-6, DBL_MAX);

    _imp->shaderViewEnvironmentLabel = addLabel(tr("Environment"), kViewerParamShaderEnvironment);
    _imp->shaderViewEnvironment = new LineEdit(row);
    _imp->shaderViewEnvironment->setObjectName(QString::fromUtf8(kViewerParamShaderEnvironment));
    _imp->shaderViewEnvironment->setToolTip(hintOf(kViewerParamShaderEnvironment));
    _imp->shaderViewEnvironment->setFixedWidth(TO_DPIX(180));
    layout->addWidget(_imp->shaderViewEnvironment);
    QObject::connect(_imp->shaderViewEnvironment, &QLineEdit::editingFinished, this, [this]() {
        const std::string path = _imp->shaderViewEnvironment->text().toStdString();
        editViewerKnobs(tr("Environment"), [this, path]() { _imp->setViewerValue<std::string>(kViewerParamShaderEnvironment, path); });
        refreshShaderViewRow();
    });
    _imp->shaderViewEnvironmentBrowse = new Button(QString::fromUtf8("..."), row);
    _imp->shaderViewEnvironmentBrowse->setObjectName(QString::fromUtf8("environmentBrowse"));
    _imp->shaderViewEnvironmentBrowse->setFocusPolicy(Qt::NoFocus);
    _imp->shaderViewEnvironmentBrowse->setToolTip(tr("Chooses the Environment image."));
    layout->addWidget(_imp->shaderViewEnvironmentBrowse);
    QObject::connect(_imp->shaderViewEnvironmentBrowse, &QAbstractButton::clicked, this, [this]() { browseShaderViewEnvironment(); });

    _imp->shaderViewRotationLabel = addLabel(tr("Light Rotation"), kViewerParamShaderLightRotation);
    _imp->shaderViewRotation = addNumber(kViewerParamShaderLightRotation, tr("Light Rotation"), false, -DBL_MAX, DBL_MAX);
    _imp->shaderViewTiltLabel = addLabel(tr("Light Tilt"), kViewerParamShaderLightTilt);
    _imp->shaderViewTilt = addNumber(kViewerParamShaderLightTilt, tr("Light Tilt"), false, -90., 90.);
    _imp->shaderViewResetLights = new Button(tr("Reset Lights"), row);
    _imp->shaderViewResetLights->setObjectName(QString::fromUtf8("resetLights"));
    _imp->shaderViewResetLights->setFocusPolicy(Qt::NoFocus);
    _imp->shaderViewResetLights->setToolTip(tr("Sets Light Rotation and Light Tilt back to 0. Double-clicking the viewer does the same."));
    layout->addWidget(_imp->shaderViewResetLights);
    QObject::connect(_imp->shaderViewResetLights, &QAbstractButton::clicked, this, [this]() { resetShaderLights(); });
    layout->addStretch();

    row->hide();
}

void
ViewerTab::browseShaderViewEnvironment()
{
    const KnobFilePtr knob = _imp->viewerKnob<KnobFile>(kViewerParamShaderEnvironment);
    if (!knob) {
        return;
    }
    std::vector<std::string> filters = knob->getFileExtensions();
    std::string current = knob->getValue();
    const std::string path = SequenceParsing::removePath(current);
    Gui* gui = getGui();
    SequenceFileDialog dialog(gui, filters, false, SequenceFileDialog::eFileDialogModeOpen, path, gui, true);
    if (!execWhileOwnersAlive(dialog, { this, _imp->shaderViewEnvironmentBrowse })) {
        return;
    }
    const std::string chosen = dialog.selectedFiles();
    if (chosen.empty()) {
        return;
    }
    editViewerKnobs(tr("Environment"), [this, chosen]() { _imp->setViewerValue<std::string>(kViewerParamShaderEnvironment, chosen); });
    refreshShaderViewRow();
}

void
ViewerTab::refreshShaderViewRow()
{
    _imp->shaderLightsDraggable = false;
    if (!_imp->shaderViewRow || !_imp->viewerNode) {
        return;
    }
    const ViewerInstance::ShaderViewInfo info = _imp->viewerNode->getActiveShaderViewInfo();
    _imp->shaderLightsDraggable = info.shown && info.lit;
    QSignalBlocker b0(_imp->shaderViewShape), b1(_imp->shaderViewRenderer), b2(_imp->shaderViewResolution), b3(_imp->shaderViewSamples);
    QSignalBlocker b4(_imp->shaderViewUdimTile), b5(_imp->shaderViewUdimAll), b6(_imp->shaderViewSize), b7(_imp->shaderViewEnvironment);
    QSignalBlocker b8(_imp->shaderViewRotation), b9(_imp->shaderViewTilt);

    const int shape = _imp->viewerValue<int>(kViewerParamShaderShape, 0);
    _imp->shaderViewShape->setCurrentIndex_no_emit(shape);
    _imp->shaderViewRenderer->setCurrentIndex_no_emit(_imp->viewerValue<int>(kViewerParamShaderRenderer, 0));
    _imp->shaderViewResolution->setCurrentIndex_no_emit(_imp->viewerValue<int>(kViewerParamShaderResolution, 1));
    const auto showNumber = [](SpinBox* box, double value) {
        if (box->value() != value) {
            box->setValue(value);
        }
    };
    showNumber(_imp->shaderViewSamples, _imp->viewerValue<int>(kViewerParamShaderSamples, 64));
    showNumber(_imp->shaderViewUdimTile, _imp->viewerValue<int>(kViewerParamShaderUdimTile, 1001));
    showNumber(_imp->shaderViewSize, _imp->viewerValue<double>(kViewerParamShaderSize, 1.));
    showNumber(_imp->shaderViewRotation, _imp->viewerValue<double>(kViewerParamShaderLightRotation, 0.));
    showNumber(_imp->shaderViewTilt, _imp->viewerValue<double>(kViewerParamShaderLightTilt, 0.));
    const bool udimAll = _imp->viewerValue<bool>(kViewerParamShaderUdimAll, false);
    _imp->shaderViewUdimAll->setChecked(udimAll);
    const QString environment = QString::fromStdString(_imp->viewerValue<std::string>(kViewerParamShaderEnvironment, std::string()));
    if (_imp->shaderViewEnvironment->text() != environment) {
        _imp->shaderViewEnvironment->setText(environment);
    }

    // The Sphere and the Shader Ball show 1001 while UDIM All is on, so UDIM Tile applies to neither.
    _imp->shaderViewUdimTile->setEnabled(!udimAll);
    _imp->shaderViewUdimNote->setVisible(udimAll && !info.tile);
    for (QWidget* w : std::initializer_list<QWidget*> { _imp->shaderViewRendererLabel, _imp->shaderViewRenderer }) {
        w->setEnabled(info.materialX);
    }
    for (QWidget* w : std::initializer_list<QWidget*> { _imp->shaderViewEnvironmentLabel, _imp->shaderViewEnvironment, _imp->shaderViewEnvironmentBrowse,
                                                        _imp->shaderViewRotationLabel, _imp->shaderViewRotation, _imp->shaderViewTiltLabel,
                                                        _imp->shaderViewTilt, _imp->shaderViewResetLights }) {
        w->setEnabled(info.lit);
    }
    _imp->shaderViewRow->setProperty("natronShaderViewMaterialX", info.materialX);
    _imp->shaderViewRow->setProperty("natronShaderViewLit", info.lit);
    if (_imp->shaderViewRow->isVisibleTo(this) != info.shown) {
        _imp->shaderViewRow->setVisible(info.shown);
    }
}

bool
ViewerTab::canDragShaderLights() const
{
    return _imp->shaderLightsDraggable;
}

void
ViewerTab::beginShaderLightsDrag()
{
    endShaderLightsDrag();
    _imp->shaderLightsGesture.begin();
    _imp->shaderLightsRotationOnPress = _imp->viewerValue<double>(kViewerParamShaderLightRotation, 0.);
    _imp->shaderLightsTiltOnPress = _imp->viewerValue<double>(kViewerParamShaderLightTilt, 0.);
}

void
ViewerTab::dragShaderLights(double dx,
                            double dy)
{
    if (!_imp->shaderLightsGesture.isOpen()) {
        return;
    }
    const double degreesPerPixel = 0.5;
    const double rotation = _imp->shaderLightsRotationOnPress + degreesPerPixel * dx;
    const double tilt = std::clamp(_imp->shaderLightsTiltOnPress + degreesPerPixel * dy, -90., 90.);
    // Without draft, every move aborts the render still running, and none finishes until the drag stops.
    if (getGui() && !_imp->shaderLightsDraft) {
        _imp->shaderLightsDraft = true;
        getGui()->setDraftRenderEnabled(true);
    }
    editViewerKnobs(tr("Rotate Lights"), [this, rotation, tilt]() {
        _imp->setViewerValue<double>(kViewerParamShaderLightRotation, rotation);
        _imp->setViewerValue<double>(kViewerParamShaderLightTilt, tilt); }, _imp->shaderLightsGesture.key());
}

void
ViewerTab::endShaderLightsDrag()
{
    if (!_imp->shaderLightsGesture.isOpen()) {
        return;
    }
    _imp->shaderLightsGesture.end();
    const bool moved = _imp->shaderLightsDraft;
    _imp->shaderLightsDraft = false;
    Gui* gui = getGui();
    if (!gui) {
        return;
    }
    if (moved) {
        gui->setDraftRenderEnabled(false);
    }
    // A draft frame can be at a coarser mipmap level than the settled one.
    if (moved && _imp->viewerNode && appPTR->getCurrentSettings()->isAutoProxyEnabled()) {
        _imp->viewerNode->renderCurrentFrame(true);
    }
}

void
ViewerTab::resetShaderLights()
{
    if ((_imp->viewerValue<double>(kViewerParamShaderLightRotation, 0.) == 0.) && (_imp->viewerValue<double>(kViewerParamShaderLightTilt, 0.) == 0.)) {
        return;
    }
    editViewerKnobs(tr("Reset Lights"), [this]() {
        _imp->setViewerValue<double>(kViewerParamShaderLightRotation, 0.);
        _imp->setViewerValue<double>(kViewerParamShaderLightTilt, 0.);
    });
}

void
ViewerTab::refreshViewerProcessButton()
{
    if (!_imp->viewerProcessButton || !_imp->viewerNode) {
        return;
    }
    ViewerInstance* viewer = _imp->viewerNode;
    const AppInstancePtr app = viewer->getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const ViewerProcess::Resolved chosen = ViewerProcess::resolveChoice(app, viewer->getViewerProcessChoice(), project ? project->getViewerProcessChoice() : std::string());
    const bool enabled = viewer->isViewerProcessEnabled();
    {
        QSignalBlocker b(_imp->viewerProcessButton);
        _imp->viewerProcessButton->setChecked(enabled);
        _imp->viewerProcessButton->setDown(enabled);
    }
    _imp->viewerProcessButton->setEnabled(!chosen.name.empty());
    QString tip = QString::fromUtf8("<p><b>") + tr("Viewer Process:") + QString::fromUtf8("</b></p><p>");
    if (chosen.name.empty()) {
        tip += tr("None is set. Choose one with the Viewer Process knob of the Viewer node's properties.");
    } else {
        tip += tr("Shows the viewer's inputs through %1, or as they are when off. The colour picker reads the input before the process.")
                   .arg(QString::fromUtf8(chosen.name.c_str()).toHtmlEscaped());
        if (chosen.missing) {
            tip += QString::fromUtf8("</p><p>") + tr("The group is gone or holds no ViewerProcessInput.");
        }
    }
    tip += QString::fromUtf8("</p>");
    _imp->viewerProcessButton->setToolTip(tip);
}

void
ViewerTab::refreshPlateControls()
{
    if (!_imp->sceneTopBar || !_imp->viewerNode) {
        return;
    }
    Button* enabled = _imp->sceneTopBar->getPlateButton();
    QComboBox* input = _imp->sceneTopBar->getPlateInputBox();
    QSlider* opacity = _imp->sceneTopBar->getPlateOpacitySlider();
    QSignalBlocker b0(enabled), b1(input), b2(opacity);
    const NodePtr overrideOwner = _imp->viewerNode->getPlateOverrideOwner();
    _imp->sceneTopBar->setPlateOverrideOwner(overrideOwner ? QString::fromStdString(overrideOwner->getLabel()) : QString());
    const bool on = overrideOwner || _imp->viewerValue<bool>(kViewerParamPlateEnabled, false);
    enabled->setChecked(on);
    enabled->setDown(on);
    const int count = _imp->viewerNode->getNode()->getNInputs();
    if (input->count() != count) {
        input->clear();
        for (int i = 0; i < count; ++i) {
            input->addItem(QString::number(i + 1));
        }
    }
    input->setCurrentIndex(_imp->viewerValue<int>(kViewerParamPlateInput, 0));
    opacity->setValue((int)std::lround(_imp->viewerValue<double>(kViewerParamPlateOpacity, 1.) * 100.));
}

void
ViewerTab::refreshMapSiblingOverlaysFromKnob()
{
    const bool mapped = _imp->viewerValue<bool>(kViewerParamMapSiblingOverlays, true);
    {
        QSignalBlocker b(_imp->mapSiblingOverlaysButton);
        _imp->mapSiblingOverlaysButton->setChecked(mapped);
        _imp->mapSiblingOverlaysButton->setDown(mapped);
    }
    _imp->viewer->redraw();
}

void
ViewerTab::refreshColorControlsFromKnobs()
{
    const bool gainEnabled = _imp->viewerValue<bool>(kViewerParamEnableGain, false);
    const double fstop = gainEnabled ? _imp->viewerValue<double>(kViewerParamGain, 0.) : 0.;
    const bool gammaEnabled = _imp->viewerValue<bool>(kViewerParamEnableGamma, false);
    const double gamma = gammaEnabled ? _imp->viewerValue<double>(kViewerParamGamma, 1.) : 1.;
    const bool checkerboard = _imp->viewerValue<bool>(kViewerParamCheckerboard, false);

    {
        QSignalBlocker b0(_imp->toggleGainButton), b1(_imp->gainBox), b2(_imp->gainSlider);
        QSignalBlocker b3(_imp->toggleGammaButton), b4(_imp->gammaBox), b5(_imp->gammaSlider);
        QSignalBlocker b6(_imp->checkerboardButton);

        _imp->toggleGainButton->setChecked(gainEnabled);
        _imp->toggleGainButton->setDown(gainEnabled);
        if (_imp->gainBox->value() != fstop) {
            _imp->gainBox->setValue(fstop);
        }
        _imp->gainSlider->seekScalePosition(fstop);

        _imp->toggleGammaButton->setChecked(gammaEnabled);
        _imp->toggleGammaButton->setDown(gammaEnabled);
        if (_imp->gammaBox->value() != gamma) {
            _imp->gammaBox->setValue(gamma);
        }
        _imp->gammaSlider->seekScalePosition(gamma);

        _imp->checkerboardButton->setChecked(checkerboard);
        _imp->checkerboardButton->setDown(checkerboard);
    }

    _imp->viewer->refreshGain();
    _imp->viewer->setGamma(_imp->viewerNode->getGamma());
    refreshSceneDisplayTransform();
    _imp->viewer->redraw();
}

void
ViewerTab::refreshWipeAndRoIFromKnobs()
{
    const QPointF center(_imp->viewerValue<double>(kViewerParamWipeCenter, 0., 0),
                         _imp->viewerValue<double>(kViewerParamWipeCenter, 0., 1));

    _imp->viewer->setWipeControls(center, _imp->viewerValue<double>(kViewerParamWipeAmount, 1.),
                                  _imp->viewerValue<double>(kViewerParamWipeAngle, 0.));

    _imp->viewer->setUserRoI(_imp->viewer->getUserRegionOfInterest());

    const bool roiEnabled = _imp->viewerValue<bool>(kViewerParamEnableUserRoI, false);
    {
        QSignalBlocker b(_imp->enableViewerRoI);
        _imp->enableViewerRoI->setChecked(roiEnabled);
        _imp->enableViewerRoI->setDown(roiEnabled);
    }
    _imp->viewer->setUserRoIEnabled(roiEnabled);
}

void
ViewerTab::refreshProcessingButtonsFromKnobs()
{
    const bool clip = _imp->viewerValue<bool>(kViewerParamClipToFormat, true);
    const bool fullFrame = _imp->viewerValue<bool>(kViewerParamFullFrame, false);
    const bool downscale = _imp->viewerValue<bool>(kViewerParamEnableDownscale, false);
    const int level = _imp->viewerValue<int>(kViewerParamDownscaleLevel, 0);

    QSignalBlocker b0(_imp->clipToProjectFormatButton), b1(_imp->fullFrameProcessingButton);
    QSignalBlocker b2(_imp->activateRenderScale), b3(_imp->renderScaleCombo);

    _imp->clipToProjectFormatButton->setChecked(clip);
    _imp->clipToProjectFormatButton->setDown(clip);
    _imp->fullFrameProcessingButton->setChecked(fullFrame);
    _imp->fullFrameProcessingButton->setDown(fullFrame);
    _imp->activateRenderScale->setChecked(downscale);
    _imp->activateRenderScale->setDown(downscale);
    _imp->renderScaleCombo->setCurrentIndex_no_emit(level);
}

void
ViewerTab::refreshSceneRenderFromKnobs()
{
    const int maxSamples = _imp->viewerValue<int>(kViewerParamMaxSamples, 0);
    const bool paused = _imp->viewerValue<bool>(kViewerParamRefinementPaused, false);
    const bool everything = _imp->viewerValue<bool>(kViewerParamRenderEverything, false);
    GeoDisplayOptions geoOptions;
    if (_imp->viewerNode) {
        geoOptions.markers = _imp->viewerNode->getMarkerOptions();
        geoOptions.visualisers = _imp->viewerNode->getVisualisers();
        geoOptions.showVisualisers = _imp->viewerNode->getShowVisualisers();
    }
    if (_imp->groupList) {
        geoOptions.highlightGroups = _imp->groupList->highlightGroups();
    }
    geoOptions.sdfAdaptivity = _imp->viewerValue<double>(kViewerParamSdfAdaptivity, geoOptions.sdfAdaptivity);
    _imp->sceneDisplayBar->setOptions(geoOptions, _imp->viewerNode ? _imp->viewerNode->getMarkerCategory() : eViewerMarkerCategoryDisplayed);

    {
        QSignalBlocker b0(_imp->maxSamplesBox), b1(_imp->refinementPausedButton), b2(_imp->renderEverythingButton);
        _imp->renderEverythingButton->setChecked(everything);
        _imp->renderEverythingButton->setDown(everything);
        if (_imp->maxSamplesBox->value() != maxSamples) {
            _imp->maxSamplesBox->setValue(maxSamples);
        }
        _imp->refinementPausedButton->setChecked(paused);
        _imp->refinementPausedButton->setDown(paused);
    }
    if (_imp->sceneViewport) {
        _imp->sceneViewport->setMaxSamples(maxSamples);
        _imp->sceneViewport->setRefinementPaused(paused);
        _imp->sceneViewport->setRenderEverything(everything);
        _imp->sceneViewport->setGeoDisplayOptions(geoOptions);
    }
}

void
ViewerTab::onMaxSamplesBoxChanged(double value)
{
    editViewerKnobs(tr("Max Samples"), [this, value]() { _imp->setViewerValue<int>(kViewerParamMaxSamples, (int)value); }, _imp->maxSamplesBox->getGestureKey());
    refreshSceneRenderFromKnobs();
}

void
ViewerTab::onRefinementPausedButtonClicked(bool paused)
{
    editViewerKnobs(tr("Refinement Paused"), [this, paused]() {
        _imp->setViewerValue<bool>(kViewerParamRefinementPaused, paused);
    });
    refreshSceneRenderFromKnobs();
}

void
ViewerTab::onRenderEverythingButtonClicked(bool on)
{
    editViewerKnobs(tr("Render Everything"), [this, on]() {
        _imp->setViewerValue<bool>(kViewerParamRenderEverything, on);
    });
    refreshSceneRenderFromKnobs();
}

void
ViewerTab::refreshSceneRenderRow()
{
    if (!_imp->sceneTopBar) {
        return;
    }
    bool topVisible, leftVisible, rightVisible;
    {
        QMutexLocker l(&_imp->visibleToolbarsMutex);
        topVisible = _imp->topToolbarVisible;
        leftVisible = _imp->leftToolbarVisible;
        rightVisible = _imp->rightToolbarVisible;
    }
    const bool scene = isShowingScene();
    const bool progressive = scene && (_imp->sceneViewport->getRenderer().getActiveRendererId() != kRenderDelegateStormId);
    const bool geometry = scene && _imp->viewerNode && (_imp->viewerNode->getActiveInputDataKind() == eDataKindGeometry);
    const Serialization::ViewerBarsSerialization& bars = _imp->bars;
    const bool showTool = leftVisible && (scene ? bars.toolBar3D : bars.toolBar2D);
    const bool showDisplay = rightVisible && (scene ? bars.displayBar3D : bars.displayBar2D);
    const bool showTop = topVisible && scene && bars.topBar3D;

    const bool toggled = (_imp->sceneTopBar->isVisibleTo(this) != showTop) || (_imp->sceneToolBar->isVisibleTo(this) != showTool)
        || (_imp->sceneDisplayBar->isVisibleTo(this) != showDisplay);
    _imp->sceneTopBar->setVisible(showTop);
    _imp->sceneToolBar->setVisible(showTool);
    _imp->sceneDisplayBar->setVisible(showDisplay);
    _imp->sceneTopBar->setActive(scene, progressive);
    _imp->sceneToolBar->setActive(scene, geometry);
    _imp->sceneDisplayBar->setActive(scene, geometry);
    if (_imp->groupList) {
        _imp->groupList->setActive(scene && geometry);
    }
    refreshViewerBarActions();
    // Without geometry, as downstream of a conversion to a scene, only prims are picked.
    if (_imp->sceneViewport) {
        _imp->sceneViewport->setGeometryContext(geometry);
    }
    // Geometry is shown as prims named after its pieces, not a scene to walk through by path.
    if (_imp->sceneBreadcrumbBar) {
        _imp->sceneBreadcrumbBar->setVisible(scene && !geometry);
    }
    refreshRefineSamplesLabel();
    if (toggled) {
        // Laid out now rather than at the posted layout request, so that the view's resize, which
        // paints it, comes before any repaint asked for after this (SceneViewport::setRendererId()).
        _imp->mainLayout->activate();
        _imp->viewerLayout->activate();
        if (showTool || showDisplay) {
            requestRoomForSceneBars();
        }
    }
}

void
ViewerTab::refreshViewerBarActions()
{
    const bool scene = isShowingScene();
    const Serialization::ViewerBarsSerialization& bars = _imp->bars;
    const QSignalBlocker b0(_imp->toggleToolBarAction), b1(_imp->toggleDisplayBarAction), b2(_imp->toggleTopBarAction);

    _imp->toggleToolBarAction->setChecked(scene ? bars.toolBar3D : bars.toolBar2D);
    _imp->toggleDisplayBarAction->setChecked(scene ? bars.displayBar3D : bars.displayBar2D);
    // The top bar holds 3D controls only.
    _imp->toggleTopBarAction->setChecked(bars.topBar3D);
    _imp->toggleTopBarAction->setEnabled(scene);
}

void
ViewerTab::onViewerBarToggled()
{
    Serialization::ViewerBarsSerialization& bars = _imp->bars;
    if (isShowingScene()) {
        bars.toolBar3D = _imp->toggleToolBarAction->isChecked();
        bars.displayBar3D = _imp->toggleDisplayBarAction->isChecked();
        bars.topBar3D = _imp->toggleTopBarAction->isChecked();
    } else {
        bars.toolBar2D = _imp->toggleToolBarAction->isChecked();
        bars.displayBar2D = _imp->toggleDisplayBarAction->isChecked();
    }
    if (_imp->viewerNode) {
        _imp->viewerNode->setViewerBars(bars);
        // The flags are saved with the project but are no knob, so nothing else marks it changed.
        if (Gui* gui = getGui()) {
            gui->getApp()->triggerAutoSave();
        }
    }
    refreshSceneRenderRow();
}

QList<QAction*>
ViewerTab::getViewerBarToggleActions() const
{
    return { _imp->toggleToolBarAction, _imp->toggleDisplayBarAction, _imp->toggleTopBarAction };
}

void
ViewerTab::loadViewerBars()
{
    if (_imp->viewerNode) {
        _imp->bars = _imp->viewerNode->getViewerBars();
    }
    if (_imp->groupList && (_imp->groupList->highlightColours() != _imp->bars.groupColours)) {
        _imp->groupList->setHighlightColours(_imp->bars.groupColours);
        refreshSceneRenderFromKnobs();
    }
    refreshSceneRenderRow();
}

void
ViewerTab::extendSceneContextMenu(QMenu* menu)
{
    refreshViewerBarActions();
    if (_imp->viewerNode && (_imp->viewerNode->getActiveInputDataKind() == eDataKindGeometry)) {
        QMenu* geometry = menu->addMenu(tr("Geometry Display"));
        geometry->addActions(_imp->sceneDisplayBar->getGeometryToggleActions());
    }
    QMenu* bars = menu->addMenu(tr("Bars"));
    bars->addAction(_imp->toggleToolBarAction);
    bars->addAction(_imp->toggleDisplayBarAction);
    bars->addAction(_imp->toggleTopBarAction);
}

void
ViewerTab::refreshRefineSamplesLabel()
{
    if (!_imp->sceneViewport || !_imp->sceneTopBar->isVisible()) {
        return;
    }
    if (_imp->sceneViewport->getRenderer().getActiveRendererId() == kRenderDelegateStormId) {
        // Unlike setText(), clear() repaints and relayouts the bar even on an empty label, and
        // this runs on every frame the view shows.
        if (!_imp->refineSamplesLabel->text().isEmpty()) {
            _imp->refineSamplesLabel->clear();
        }

        return;
    }
    const SceneViewportRenderer::RefineStatus refine = _imp->sceneViewport->getRenderer().getRefineStatus();
    const QString drawn = (refine.active && (refine.drawnSamples >= 0)) ? QString::number(refine.drawnSamples) : QString::fromUtf8("-");
    const QString text = (refine.maxSamples > 0) ? tr("%1 / %2 samples").arg(drawn).arg(refine.maxSamples) : tr("%1 samples").arg(drawn);

    if (_imp->refineSamplesLabel->text() != text) {
        _imp->refineSamplesLabel->setText(text);
    }
}

void
ViewerTab::onProjectLoaded()
{
    _imp->viewer->fitImageToFormatUnlessNavigated();
    loadViewerBars();
}

void
ViewerTab::refreshFpsFromKnobs()
{
    const bool userFps = _imp->viewerValue<bool>(kViewerParamEnableFps, false);
    // A locked fps follows the input's, or the project's without one.
    const double fps = std::max(userFps ? _imp->viewerValue<double>(kViewerParamFps, 24.) : getLockedFps(), kViewerMinimumFps);

    {
        QSignalBlocker b0(_imp->canEditFpsBox), b1(_imp->fpsBox);
        _imp->canEditFpsBox->setChecked(userFps);
        _imp->fpsBox->setEnabled(userFps);
        if (_imp->fpsBox->value() != fps) {
            _imp->fpsBox->setValue(fps);
        }
    }
    {
        QMutexLocker k(&_imp->fpsMutex);
        _imp->fps = fps;
    }
    RenderEnginePtr engine = _imp->viewerNode->getRenderEngine();
    if (engine) {
        engine->setDesiredFPS(fps);
    }
}

void
ViewerTab::refreshFrameRangeFromKnobs()
{
    const int first = _imp->viewerValue<int>(kViewerParamInPoint, 1);
    const int last = _imp->viewerValue<int>(kViewerParamOutPoint, 1);

    SequenceTime curFirst, curLast;
    _imp->timeLineGui->getBounds(&curFirst, &curLast);
    {
        QSignalBlocker b0(_imp->playBackInputSpinbox), b1(_imp->playBackOutputSpinbox);
        _imp->playBackInputSpinbox->setValue(first);
        _imp->playBackOutputSpinbox->setValue(last);
    }
    if ((curFirst == first) && (curLast == last)) {
        return;
    }
    _imp->timeLineGui->setBoundaries(first, last);

    // A range other than the project's no longer follows it.
    double projectFirst = first, projectLast = last;
    if (getGui() && getGui()->getApp()) {
        getGui()->getApp()->getFrameRange(&projectFirst, &projectLast);
    }
    _imp->timeLineGui->setFrameRangeEdited((first != projectFirst) || (last != projectLast));
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_ViewerTab.cpp"
