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

#include "NodeGui.h"

#include <algorithm> // min, max
#include <cassert>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAbstractTextDocumentLayout>
#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QDebug>
#include <QFile>
#include <QFontMetrics>
#include <QGraphicsPathItem>
#include <QGridLayout>
#include <QLayout>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QStringList>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QThread>
#include <QTimer>
#include <QTransform>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include <ofxNatron.h>

#include "Engine/Backdrop.h"
#include "Engine/Dot.h"
#include "Engine/EffectInstance.h"
#include "Engine/GroupInput.h"
#include "Engine/GroupOutput.h"
#include "Engine/Image.h"
#include "Engine/Knob.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobItemOwner.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobLinkGroup.h"
#include "Engine/KnobTypes.h"
#include "Engine/Lut.h" // Color::floatToInt
#include "Engine/MergingEnum.h"
#include "Engine/Node.h"
#include "Engine/NodeCreationStageLog.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/Merge/Switch.h"
#include "Engine/Nodes/MissingPluginNode.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/RFV/RFVSwitch.h"
#include "Engine/OfxEffectInstance.h"
#include "Engine/OfxImageEffectInstance.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/PyNode.h"
#include "Engine/PyParameter.h"
#include "Engine/RotoLayer.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/ViewerInstance.h"
#include "Global/Enums.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/AnchorGui.h"
#include "Gui/BackdropGui.h"
#include "Gui/Button.h"
#include "Gui/CurveEditor.h"
#include "Gui/DockablePanel.h"
#include "Gui/DopeSheetEditor.h"
#include "Gui/DotGui.h"
#include "Gui/Edge.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/HostOverlay.h"
#include "Gui/KnobGui.h"
#include "Gui/KnobGuiString.h"
#include "Gui/Label.h"
#include "Gui/LineEdit.h"
#include "Gui/LinkGui.h"
#include "Gui/Menu.h"
#include "Gui/MultiInstancePanel.h"
#include "Gui/NearestMemberLines.h"
#include "Gui/NodeClipBoard.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGraphLowDetailLayer.h"
#include "Gui/NodeGraphRectItem.h"
#include "Gui/NodeGraphStacking.h"
#include "Gui/NodeGraphTextItem.h"
#include "Gui/NodeGraphUndoRedo.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/PortNodeGui.h"
#include "Gui/PreviewThread.h"
#include "Gui/PythonPanels.h"
#include "Gui/QtEnumConvert.h"
#include "Gui/RadialLayout.h"
#include "Gui/SequenceFileDialog.h"
#include "Gui/SpinBox.h"
#include "Gui/ThemedIcon.h"
#include "Gui/UndoHistory.h"
#include "Gui/VerticalNodeGui.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerTab.h"

#include "Serialization/Merge/MergeConflict.h"
#include "Serialization/NodeSerialization.h"

#define NATRON_STATE_INDICATOR_OFFSET 5

// The z Edge gives the pipes, and that of a node's halo, between the pipes and the backdrops.
static const double kPipesZ = 15;
static const double kStateIndicatorZ = 14;

// Strictly thinner than the state indicator band around the node, so the two never look alike.
#define NATRON_USER_COLOR_BORDER_WIDTH 5
#define NATRON_REMOTE_USER_OUTLINE_WIDTH 3

#define NATRON_EDGE_DROP_TOLERANCE 15

#define NATRON_MAGNETIC_GRID_GRIP_TOLERANCE 20

#define NATRON_MAGNETIC_GRID_RELEASE_DISTANCE 30

#define NATRON_ELLIPSE_WARN_DIAMETER 10
#define NATRON_LINK_BADGE_DIAMETER 18
#define NATRON_MESSAGE_BADGE_DIAMETER 14
#define NATRON_MESSAGE_BORDER_WIDTH 2
#define NATRON_MESSAGE_CAPTION_GAP 4
#define NATRON_NAME_BESIDE_BODY_GAP 6

#define NATRON_PLUGIN_ICON_SIZE 20
#define PLUGIN_ICON_OFFSET 2
// Logical px kept clear around a plug-in icon in the middle of a shaped body.
#define NATRON_SHAPED_ICON_MARGIN 4

// Logical px that a wrapped label's continuation lines sit right of its first line.
#define NATRON_NODE_LABEL_WRAP_INDENT 8

NATRON_NAMESPACE_ENTER

using std::make_pair;

#ifndef M_PI
#define M_PI        3.14159265358979323846264338327950288   /* pi             */
#define M_PI_2      1.57079632679489661923132169163975144   /* pi/2           */
#endif

static const qreal kDisabledCrossPenWidth = 2.;
static const qreal kMissingPluginOutlineWidth = 2.;

/**
 * @brief Two interlocking chain links on the badge's diagonal, centred on (0,0), sized for a badge of
 * the given diameter and meant to be stroked.
 **/
static QPainterPath
makeChainLinkIcon(double diameter)
{
    const double rad = diameter / 2.;
    const double length = 1.0 * rad;
    const double width = 0.52 * rad;
    const double offset = 0.30 * rad;
    QPainterPath link;
    link.addRoundedRect(QRectF(-length / 2., -width / 2., length, width), width / 2., width / 2.);
    QPainterPath icon;
    icon.addPath(link.translated(-offset, 0.));
    icon.addPath(link.translated(offset, 0.));
    QTransform rotation;
    rotation.rotate(-45.);

    return rotation.map(icon);
}

/**
 * @brief An exclamation mark centred on (0,0), sized for a badge of the given diameter and meant to
 * be stroked with round caps, which turn its zero-length lower stroke into the dot.
 **/
static QPainterPath
makeWarningIcon(double diameter)
{
    const double rad = diameter / 2.;
    QPainterPath icon;
    icon.moveTo(0., -0.5 * rad);
    icon.lineTo(0., 0.1 * rad);
    icon.moveTo(0., 0.45 * rad);
    icon.lineTo(0., 0.45 * rad);

    return icon;
}

// Where the merge conflict badge sits: on the top edge, left of the expression badge at the
// top-right corner.
static QPointF
mergeConflictBadgeCenter(const QPointF& topRight)
{
    const double offset = TO_DPIX(NATRON_ELLIPSE_WARN_DIAMETER) / 2. + TO_DPIX(NATRON_LINK_BADGE_DIAMETER) / 2. + TO_DPIX(2);

    return QPointF(topRight.x() - offset, topRight.y());
}

// A delta, for what changed.
static QPainterPath
makeChangeIcon(double diameter)
{
    const double rad = diameter / 2.;
    QPainterPath icon;
    icon.moveTo(0., -0.42 * rad);
    icon.lineTo(0.42 * rad, 0.32 * rad);
    icon.lineTo(-0.42 * rad, 0.32 * rad);
    icon.closeSubpath();

    return icon;
}

/**
 * @brief A circle centred on (0,0), sized for a badge of the given diameter and meant to be stroked.
 **/
static QPainterPath
makeRingIcon(double diameter)
{
    const double rad = 0.55 * diameter / 2.;
    QPainterPath ring;
    ring.addEllipse(QPointF(0., 0.), rad, rad);

    return ring;
}

// The symbols are laid out in units of the disc's radius, around its centre.
static QPainterPath
anchorGlyphPath(double s)
{
    QPainterPath path;
    path.addEllipse(QPointF(0., -0.52 * s), 0.13 * s, 0.13 * s);
    path.moveTo(0., -0.39 * s);
    path.lineTo(0., 0.6 * s);
    path.moveTo(-0.3 * s, -0.2 * s);
    path.lineTo(0.3 * s, -0.2 * s);
    const QRectF arms(-0.5 * s, -0.42 * s, s, s);
    path.arcMoveTo(arms, 200.);
    const QPointF leftTip = path.currentPosition();
    path.arcTo(arms, 200., 140.);
    const QPointF rightTip = path.currentPosition();
    path.moveTo(leftTip);
    path.lineTo(leftTip + QPointF(-0.06 * s, -0.2 * s));
    path.moveTo(rightTip);
    path.lineTo(rightTip + QPointF(0.06 * s, -0.2 * s));

    return path;
}

/**
 * @brief An anchor centred on (0,0), sized for a badge of the given diameter and meant to be stroked.
 **/
static QPainterPath
makeAnchorIcon(double diameter)
{
    return anchorGlyphPath(0.75 * diameter / 2.);
}

static QColor
missingPluginColor()
{
    return QColor(128, 0, 0, 255);
}

QPen
NodeGui::missingPluginOutline()
{
    QPen outline(missingPluginColor(), TO_DPIX(kMissingPluginOutlineWidth), Qt::DashLine);
    outline.setJoinStyle(Qt::MiterJoin);

    return outline;
}

static const double kTileOutlineWidth = 2.;

// A tint of the body's own colour, so a tile carries its anchor's colour out to its edge while
// the outline still parts it from the graph's background.
static QPen
tileOutlinePen(const QColor& body,
               bool dotted)
{
    const QColor towards = (body.lightnessF() > 0.55) ? QColor(0, 0, 0) : QColor(255, 255, 255);
    const double mix = 0.45;
    const QColor edge = QColor::fromRgbF(body.redF() + (towards.redF() - body.redF()) * mix,
                                         body.greenF() + (towards.greenF() - body.greenF()) * mix,
                                         body.blueF() + (towards.blueF() - body.blueF()) * mix);
    QPen pen(edge, TO_DPIX(kTileOutlineWidth));
    pen.setJoinStyle(Qt::RoundJoin);
    if (dotted) {
        pen.setCapStyle(Qt::FlatCap);
        pen.setDashPattern(QList<qreal>() << 1.5 << 1.5);
    }

    return pen;
}

// Shared by the message badge, border and caption and the state indicator; both read on the
// graph's dark background and on light node bodies.
static QColor
nodeErrorColor()
{
    return QColor(230, 60, 50, 255);
}

static QColor
nodeWarningColor()
{
    return QColor(245, 165, 20, 255);
}

static QColor
cpuExecutionColor()
{
    return QColor(Qt::yellow);
}

// Apart from the teal of the GPU region overlay's outlines as well as from the CPU yellow.
static QColor
gpuExecutionColor()
{
    return QColor(70, 150, 255);
}

// A wide stroke ending on the box's corners would stick out of the box: pull each end in along
// the diagonal until both corners of its flat cap sit inside the box.
static QLineF
insetDiagonal(const QPointF& from,
              const QPointF& to,
              qreal penWidth)
{
    const qreal dx = std::abs(to.x() - from.x());
    const qreal dy = std::abs(to.y() - from.y());
    const QLineF line(from, to);

    if ((dx <= 0.) || (dy <= 0.)) {
        return line;
    }
    const qreal inset = penWidth / 2. * std::max(dx / dy, dy / dx);
    const qreal length = line.length();
    if (2. * inset >= length) {
        return QLineF(line.center(), line.center());
    }
    const QPointF step = (to - from) * (inset / length);

    return QLineF(from + step, to - step);
}

// Ends on a slanted outline: pulling each end in by the pen's width keeps the corners of its
// flat cap off the outline for any slant up to 60 degrees from the stroke.
static QLineF
insetSegment(const QPointF& from,
             const QPointF& to,
             qreal penWidth)
{
    const QLineF line(from, to);
    const qreal length = line.length();

    if (2. * penWidth >= length) {
        return QLineF(line.center(), line.center());
    }
    const QPointF step = (to - from) * (penWidth / length);

    return QLineF(from + step, to - step);
}

static void
replaceLineBreaksWithHtmlParagraph(QString &txt)
{
    txt.replace( QString::fromUtf8("\n"), QString::fromUtf8("<br />") );
}

/**
 * @brief Splits each <br /> line of the label into its own block and gives every block a hanging
 * indent, so a line that wraps reads as the continuation of the line above while the label's own
 * line breaks still start flush left.
 **/
static void
applyLabelHangingIndent(QTextDocument* doc,
                        qreal indent)
{
    const QString lineSeparator(QChar::LineSeparator);
    QTextCursor found = doc->find(lineSeparator);

    while (!found.isNull()) {
        const QTextCharFormat charFormat = found.charFormat();
        const QTextBlockFormat blockFormat = found.blockFormat();
        found.removeSelectedText();
        found.insertBlock(blockFormat, charFormat);
        found = doc->find(lineSeparator, found);
    }

    QTextBlockFormat hanging;
    hanging.setLeftMargin(indent);
    hanging.setTextIndent(-indent);
    QTextCursor all(doc);
    all.select(QTextCursor::Document);
    all.mergeBlockFormat(hanging);
}

static void
getPixmapForMergeOperator(const QString& op,
                          QPixmap* pix)
{
    std::string opstd = op.toStdString();

    for (int i = 0; i <= (int)eMergeXOR; ++i) {
        std::string opStr = Merge::getOperatorString( (MergingFunctionEnum)i );
        if (opStr == opstd) {
            PixmapEnum pixEnum = Merge::getOperatorPixmap( (MergingFunctionEnum)i );
            appPTR->getIcon(pixEnum, TO_DPIX(NATRON_PLUGIN_ICON_SIZE), pix);

            return;
        }
    }
}

// The label's font tag stays in the HTML handed to the text item, so an inline colour there would
// beat setDefaultTextColor(); an automatic one is cut out so the contrast colour can show.
static bool
takeUserLabelFontColor(QString* html,
                       QColor* userColor)
{
    const QString sizeTag = QString::fromUtf8(kFontSizeTag);
    const QString colorTag = QString::fromUtf8(kFontColorTag);
    const int fontTagStart = html->indexOf(sizeTag);
    if (fontTagStart == -1) {
        return false;
    }
    const int fontTagEnd = html->indexOf(QLatin1Char('>'), fontTagStart);
    const int attrStart = html->indexOf(colorTag, fontTagStart);
    if ((attrStart == -1) || ((fontTagEnd != -1) && (attrStart > fontTagEnd))) {
        return false;
    }
    const int valueStart = attrStart + colorTag.size();
    const int valueEnd = html->indexOf(QLatin1Char('"'), valueStart);
    if (valueEnd == -1) {
        return false;
    }
    const QString colorName = html->mid(valueStart, valueEnd - valueStart);
    const QColor parsed(colorName);
    if (parsed.isValid() && !KnobGuiString::isAutomaticLabelFontColorName(colorName)) {
        *userColor = parsed;

        return true;
    }
    int attrEnd = valueEnd + 1;
    if ((attrEnd < html->size()) && (html->at(attrEnd) == QLatin1Char(' '))) {
        ++attrEnd;
    }
    html->remove(attrStart, attrEnd - attrStart);

    return false;
} // takeUserLabelFontColor

// Qt reads a font tag's size as an HTML size step and draws any size over 6 at 2.4 times the
// text item's font. An anchor's title size is meant in points, which the item font already
// carries, so the attribute is cut out of the HTML.
static void
removeLabelFontSizeAttribute(QString* html)
{
    const QString sizeTag = QString::fromUtf8(kFontSizeTag);
    const int fontTagStart = html->indexOf(sizeTag);
    if (fontTagStart == -1) {
        return;
    }
    const int valueStart = fontTagStart + sizeTag.size();
    const int valueEnd = html->indexOf(QLatin1Char('"'), valueStart);
    if (valueEnd == -1) {
        return;
    }
    const int attrStart = fontTagStart + QString::fromUtf8("<font").size();
    html->remove(attrStart, valueEnd + 1 - attrStart);
}

// Only a user colour close to the body in both luminance and hue is pushed away from it: a pure
// hue difference at matched luminance is already visible and must keep the user's exact colour.
static QColor
userBorderColorAgainstBody(const QColor& user,
                           const QColor& body)
{
    const double lBody = ThemedIcon::relativeLuminance(body);
    const double lUser = ThemedIcon::relativeLuminance(user);
    const double contrastRatio = (std::max(lBody, lUser) + 0.05) / (std::min(lBody, lUser) + 0.05);
    const double dr = user.redF() - body.redF();
    const double dg = user.greenF() - body.greenF();
    const double db = user.blueF() - body.blueF();
    const double distance = std::sqrt(dr * dr + dg * dg + db * db);

    if ((contrastRatio >= 1.3) || (distance >= 0.10)) {
        return user;
    }
    const double target = lBody < 0.5 ? 1. : 0.;
    const double keep = 0.65;
    QColor mixed;
    mixed.setRgbF(user.redF() * keep + target * (1. - keep),
                  user.greenF() * keep + target * (1. - keep),
                  user.blueF() * keep + target * (1. - keep),
                  user.alphaF());

    return mixed;
}

NodeGui::NodeGui(QGraphicsItem* parent)
    : QObject()
    , QGraphicsItem(parent)
    , _graph(NULL)
    , _internalNode()
    , _selected(false)
    , _panelOpenedBeforeDeactivate(false)
    , _pluginIcon(NULL)
    , _pluginIconFrame(NULL)
    , _iconPlacement(NodeShape::eIconPlacementNone)
    , _iconPlacementPreference(-1)
    , _shape()
    , _presetIcon(NULL)
    , _nameItem(NULL)
    , _nameFrame(NULL)
    , _resizeHandle(NULL)
    , _boundingBox(NULL)
    , _userColorBorder(NULL)
    , _channelsPixmap(NULL)
    , _previewPixmap(NULL)
    , _previewDataMutex()
    , _previewData(NATRON_PREVIEW_HEIGHT * NATRON_PREVIEW_WIDTH * sizeof(unsigned int))
    , _previewW(NATRON_PREVIEW_WIDTH)
    , _previewH(NATRON_PREVIEW_HEIGHT)
    , _messageBadge(NULL)
    , _messageBorder(NULL)
    , _messageCaption(NULL)
    , _messageCaptionLine()
    , _forcedFallbackBadge()
    , _forcedFallbackToolTip()
    , _messageToolTip()
    , _stateIndicator(NULL)
    , _stateIndicatorSelected(false)
    , _streamIssuesWarning()
    , _disabledCross(NULL)
    , _tileGlyph(NULL)
    , _indicatorLayer(NULL)
    , _inputEdges()
    , _outputEdge(NULL)
    , _connectorLayout(new RadialLayout(this))
    , _settingsPanel(NULL)
    , _mainInstancePanel(NULL)
    , _panelCreated(false)
    , _floatPanelOnBuild(false)
    , _currentColorMutex()
    , _currentColor()
    , _hasUserColor(false)
    , _userColor()
    , _nameItemHasUserFontColor(false)
    , _nameItemInputsSet(false)
    , _nameItemInputs()
    , _wasBeginEditCalled(false)
    , positionMutex()
    , _linkLines()
    , _linkLinesRefreshPending(false)
    , _expressionIndicator()
    , _linkedNodeIndicator()
    , _templateIndicator()
    , _anchorTargetIndicator()
    , _magnecEnabled()
    , _magnecDistance()
    , _updateDistanceSinceLastMagnec()
    , _distanceSinceLastMagnec()
    , _magnecStartingPos()
    , _nodeLabel()
    , _parentMultiInstance()
    , _mtSafeSizeMutex()
    , _mtSafeWidth(0)
    , _mtSafeHeight(0)
    , _hostOverlay()
    , _overlayLocked(false)
    , _availableViewsIndicator()
    , _passThroughIndicator()
    , _mergeConflictIndicator()
    , _mergeConflictCount(0)
    , _changeMarkerIndicator()
    , identityStateSet(false)
{
}

NodeGui::~NodeGui()
{
    setPanelViewerStepPending(false, 0);
    delete _stateIndicator;
}

void
NodeGui::initialize(NodeGraph* dag,
                    const NodePtr & internalNode)
{
    _internalNode = internalNode;
    assert(internalNode);
    _graph = dag;
    _initializingGui = true;

    NodeGuiPtr thisAsShared = shared_from_this();

    internalNode->setNodeGuiPointer(thisAsShared);

    QObject::connect(internalNode.get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onInternalNameChanged(QString)));
    QObject::connect( internalNode.get(), SIGNAL(refreshEdgesGUI()), this, SLOT(refreshEdges()) );
    QObject::connect( internalNode.get(), SIGNAL(knobsInitialized()), this, SLOT(initializeKnobs()) );
    QObject::connect( internalNode.get(), SIGNAL(inputsInitialized()), this, SLOT(initializeInputs()) );
    QObject::connect( internalNode.get(), SIGNAL(previewImageChanged(double)), this, SLOT(updatePreviewImage(double)) );
    QObject::connect( internalNode.get(), SIGNAL(previewRefreshRequested(double)), this, SLOT(forceComputePreview(double)) );
    QObject::connect( internalNode.get(), SIGNAL(deactivated(bool)), this, SLOT(deactivate(bool)) );
    QObject::connect( internalNode.get(), SIGNAL(activated(bool)), this, SLOT(activate(bool)) );
    QObject::connect( internalNode.get(), SIGNAL(inputChanged(int)), this, SLOT(connectEdge(int)) );
    QObject::connect(internalNode.get(), SIGNAL(connectionsCommitted()), this, SLOT(onConnectionsCommitted()));
    QObject::connect(internalNode.get(), SIGNAL(persistentMessageChanged()), this, SLOT(onPersistentMessageChanged()));
    // Emitted from render threads; the indicators are refreshed in batches on the graph's timer.
    QObject::connect(internalNode.get(), SIGNAL(renderingStarted()), this, SLOT(onRenderingStateChanged()), Qt::QueuedConnection);
    QObject::connect(internalNode.get(), SIGNAL(renderingEnded()), this, SLOT(onRenderingStateChanged()), Qt::QueuedConnection);
    QObject::connect(internalNode.get(), SIGNAL(executionCountChanged()), this, SLOT(onRenderingStateChanged()), Qt::QueuedConnection);
    QObject::connect(internalNode.get(), SIGNAL(inputExecutionCountChanged()), this, SLOT(onRenderingStateChanged()), Qt::QueuedConnection);
    QObject::connect( internalNode.get(), SIGNAL(knobsLinksChanged()), this, SLOT(onKnobsLinksChanged()) );
    QObject::connect(internalNode.get(), SIGNAL(linksChanged()), this, SLOT(onKnobsLinksChanged()));
    QObject::connect( internalNode.get(), SIGNAL(outputsChanged()), this, SLOT(refreshOutputEdgeVisibility()) );
    QObject::connect( internalNode.get(), SIGNAL(previewKnobToggled()), this, SLOT(onPreviewKnobToggled()) );
    QObject::connect(internalNode.get(), SIGNAL(templateDisplayChanged()), this, SLOT(refreshTemplateIndicator()));
    QObject::connect(internalNode.get(), SIGNAL(outputsChanged()), this, SLOT(refreshAnchorTargetIndicator()));
    QObject::connect( internalNode.get(), SIGNAL(disabledKnobToggled(bool)), this, SLOT(onDisabledKnobToggled(bool)) );
    // Whatever can key the Disable knob or give it an expression makes the node follow the timeline.
    KnobBoolPtr disabledKnob = internalNode->getDisabledKnob();
    KnobSignalSlotHandler* disabledHandler = disabledKnob ? disabledKnob->getSignalSlotHandler().get() : 0;
    if (disabledHandler) {
        QObject::connect(disabledHandler, SIGNAL(keyFrameSet(double, ViewSpec, int, int, bool)), this, SLOT(refreshFrameDependency()));
        QObject::connect(disabledHandler, SIGNAL(multipleKeyFramesSet(std::list<double>, ViewSpec, int, int)), this, SLOT(refreshFrameDependency()));
        QObject::connect(disabledHandler, SIGNAL(expressionChanged(int)), this, SLOT(refreshFrameDependency()));
        QObject::connect(disabledHandler, SIGNAL(knobSlaved(int, bool)), this, SLOT(refreshFrameDependency()));
        QObject::connect(disabledHandler, SIGNAL(linkChanged()), this, SLOT(refreshFrameDependency()));
        QObject::connect(disabledHandler, SIGNAL(valueChanged(ViewSpec, int, int)), this, SLOT(refreshFrameDependency()));
        QObject::connect(disabledHandler, SIGNAL(animationLevelChanged(ViewSpec, int)), this, SLOT(refreshFrameDependency()));
    }
    QObject::connect( internalNode.get(), SIGNAL(streamWarningsChanged()), this, SLOT(onStreamWarningsChanged()) );
    QObject::connect( internalNode.get(), SIGNAL(nodeExtraLabelChanged(QString)), this, SLOT(refreshNodeText(QString)) );
    QObject::connect(internalNode.get(), SIGNAL(forcedGpuFallbackChanged()), this, SLOT(refreshForcedFallbackBadge()), Qt::QueuedConnection);
    QObject::connect(internalNode.get(), SIGNAL(executionChanged()), this, SLOT(refreshForcedFallbackBadge()), Qt::QueuedConnection);
    QObject::connect(internalNode.get(), SIGNAL(descendantForcedGpuFallbackChanged()), this, SLOT(scheduleForcedFallbackBadgeRefresh()),
                     Qt::QueuedConnection);
    QObject::connect(internalNode.get(), SIGNAL(layerSelectionChanged()), this, SLOT(onLayerSelectionChanged()));
    QObject::connect( internalNode.get(), SIGNAL(hideInputsKnobChanged(bool)), this, SLOT(onHideInputsKnobValueChanged(bool)) );
    QObject::connect( internalNode.get(), SIGNAL(availableViewsChanged()), this, SLOT(onAvailableViewsChanged()) );
    QObject::connect( internalNode.get(), SIGNAL(rightClickMenuKnobPopulated()), this, SLOT(onRightClickMenuKnobPopulated()) );
    QObject::connect( internalNode.get(), SIGNAL(inputEdgeLabelChanged(int, QString)), this, SLOT(onInputLabelChanged(int,QString)) );
    QObject::connect( internalNode.get(), SIGNAL(inputVisibilityChanged(int)), this, SLOT(onInputVisibilityChanged(int)) );
    QObject::connect(internalNode.get(), SIGNAL(dataKindChanged()), this, SLOT(onDataKindChanged()));
    QObject::connect( this, SIGNAL(previewImageComputed()), this, SLOT(onPreviewImageComputed()) );
    setCacheMode(kNodeCacheModeFullDetail);

    OutputEffectInstance* isOutput = dynamic_cast<OutputEffectInstance*>( internalNode->getEffectInstance().get() );
    if (isOutput) {
        // Unique: a restyled node is initialized again with the same graph.
        QObject::connect(isOutput->getRenderEngine().get(), SIGNAL(refreshAllKnobs()), _graph, SLOT(refreshAllKnobsGui()), Qt::UniqueConnection);
    }

    InspectorNode* isInspector = dynamic_cast<InspectorNode*>( internalNode.get() );
    if (isInspector) {
        QObject::connect( isInspector, SIGNAL(refreshOptionalState()), this, SLOT(refreshDashedStateOfEdges()) );
    }

    _iconPlacementPreference = iconPlacementPreference();
    _iconPlacement = iconPlacementFromSettings();
    _shape = buildNodeShape();
    createGui();

    NodePtr parent = internalNode->getParentMultiInstance();
    if (parent) {
        NodeGuiIPtr parentNodeGui_i = parent->getNodeGui();
        NodeGui* parentGui = dynamic_cast<NodeGui*>( parentNodeGui_i.get() );
        assert(parentGui);
        if ( parentGui && parentGui->isSettingsPanelVisible() ) {
            ensurePanelCreated();
            MultiInstancePanelPtr panel = parentGui->getMultiInstancePanel();
            assert(panel);
            panel->onChildCreated(internalNode);
        }
    } else if ( internalNode->getEffectInstance()->isBuiltinTrackerNode() ) {
        ensurePanelCreated();
    }

    //Refresh the merge operator icon
    if (internalNode->getPluginID() == PLUGINID_NATRON_NATIVE_MERGE) {
        refreshNodeText(QString::fromUtf8(internalNode->getSublabel().c_str()));
    }

    if ( internalNode->makePreviewByDefault() ) {
        ///It calls resize
        togglePreview_internal(false);
    } else {
        int w, h;
        getInitialSize(&w, &h);
        resize(w, h);
    }

    ///Make the output edge
    EffectInstancePtr iseffect = internalNode->getEffectInstance();
    Backdrop* isBd = dynamic_cast<Backdrop*>( iseffect.get() );
    if (!isBd && !internalNode->isOutputNode() && _connectorLayout->hasOutputEdge()) {
        _outputEdge = new Edge(thisAsShared, edgeParent());
        if (!_connectorLayout->drawsDanglingEdges()) {
            _outputEdge->setActive(false);
            _outputEdge->hide();
        }
    }

    restoreStateAfterCreation();

    applyNodeGeometryAndOverlayColor();
    setFlag(QGraphicsItem::ItemSendsGeometryChanges);
    if (isStateIndicatorSibling()) {
        syncStateIndicatorTransform();
    }

    ///Link the position of the node to the position of the parent multi-instance
    const std::string parentMultiInstanceName = internalNode->getParentMultiInstanceName();
    if ( !parentMultiInstanceName.empty() ) {
        NodePtr parentNode = internalNode->getGroup()->getNodeByName(parentMultiInstanceName);
        NodeGuiIPtr parentNodeGui_I = parentNode->getNodeGui();
        assert(parentNode && parentNodeGui_I);
        NodeGui* parentNodeGui = dynamic_cast<NodeGui*>( parentNodeGui_I.get() );
        assert(parentNodeGui);
        QObject::connect( parentNodeGui, SIGNAL(positionChanged(int,int)), this, SLOT(onParentMultiInstancePositionChanged(int,int)) );
        QPointF p = parentNodeGui->pos();
        refreshPosition(p.x(), p.y(), true);
    }

    if (internalNode) {
        internalNode->initializeHostOverlays();
    }
    refreshFrameDependency();
    refreshForcedFallbackBadge();

    _initializingGui = false;
    if (_nameItemHtmlDeferred) {
        setNameItemHtml(_deferredLabel);
    }
} // initialize

void
NodeGui::applyNodeColor()
{
    NodePtr node = getNode();
    QColor categoryColor;

    if (getCategoryColor(node, &categoryColor)) {
        setCurrentColor(categoryColor);
    }
    if (!node || !node->hasUserColor()) {
        return;
    }
    double r, g, b;
    node->getUserColor(&r, &g, &b);
    const QColor userColor = QColor::fromRgbF(r, g, b);
    if (colorIsBody()) {
        setCurrentColor(userColor);
    } else {
        setUserColor(userColor);
    }
}

void
NodeGui::applyNodeGeometryAndOverlayColor()
{
    NodePtr node = getNode();

    if (!node) {
        return;
    }
    if (node->hasSize()) {
        double w, h;
        node->getSize(&w, &h);
        resize(qRound(w), qRound(h), colorIsBody());
    }
    double x, y;
    node->getPosition(&x, &y);
    if (QPointF(x, y) != pos()) {
        refreshPosition(x, y, true);
    }
    if (node->hasOverlayColor()) {
        double r, g, b;
        node->getStoredOverlayColor(&r, &g, &b);
        setOverlayColor(QColor::fromRgbF(r, g, b));
    }
}

void
NodeGui::storeUserColorInNode(bool hasColor,
                              const QColor& color)
{
    NodePtr node = getNode();

    if (node) {
        node->setLayoutFromGuiUserColor(hasColor, color.redF(), color.greenF(), color.blueF());
    }
}

QVariant
NodeGui::itemChange(GraphicsItemChange change,
                    const QVariant& value)
{
    if (_stateIndicator && (change == QGraphicsItem::ItemVisibleHasChanged)) {
        syncStateIndicatorVisibility();
    }
    if (isStateIndicatorSibling()) {
        switch (change) {
        case QGraphicsItem::ItemPositionHasChanged:
            _stateIndicator->setPos(pos());
            break;
        case QGraphicsItem::ItemScaleHasChanged:
        case QGraphicsItem::ItemRotationHasChanged:
        case QGraphicsItem::ItemTransformHasChanged:
        case QGraphicsItem::ItemTransformOriginPointHasChanged:
            syncStateIndicatorTransform();
            break;
        case QGraphicsItem::ItemOpacityHasChanged:
            _stateIndicator->setOpacity(opacity());
            break;
        case QGraphicsItem::ItemParentHasChanged:
            if (parentItem()) {
                _stateIndicator->setParentItem(parentItem());
                syncStateIndicatorTransform();
                _stateIndicator->setOpacity(opacity());
            } else {
                // A parentless item left in a scene would stay in it as a top-level item.
                _stateIndicator->setParentItem(NULL);
                if (_stateIndicator->scene()) {
                    _stateIndicator->scene()->removeItem(_stateIndicator);
                }
            }
            break;
        default:
            break;
        }
    }
    if (change == QGraphicsItem::ItemPositionHasChanged) {
        NodePtr node = _internalNode.lock();
        if (node) {
            const QPointF p = value.toPointF();
            node->setLayoutFromGuiPosition(p.x(), p.y());
        }
    }
    if ((change == QGraphicsItem::ItemPositionHasChanged) || (change == QGraphicsItem::ItemVisibleHasChanged) || (change == QGraphicsItem::ItemScaleHasChanged)) {
        if (_graph) {
            _graph->noteNodeGeometryChanged(this);
        }
        invalidateGraphNavigator();
    }

    return QGraphicsItem::itemChange(change, value);
}

bool
NodeGui::isStateIndicatorSibling() const
{
    return _stateIndicator && (_stateIndicator->parentItem() != this);
}

void
NodeGui::syncStateIndicatorTransform()
{
    _stateIndicator->setTransformOriginPoint(transformOriginPoint());
    _stateIndicator->setTransform(transform());
    _stateIndicator->setRotation(rotation());
    _stateIndicator->setScale(scale());
    _stateIndicator->setPos(pos());
}

void
NodeGui::syncStateIndicatorVisibility()
{
    _stateIndicator->setVisible(_stateIndicatorWanted && isVisible());
}

void
NodeGui::invalidateGraphNavigator()
{
    if (_graph) {
        _graph->noteNodeGeometryChanged(this);
        _graph->invalidateNavigatorImage();
    }
}

// The node's own grouping decides first; any other node whose declared output is geometry (a
// volume, a particle or loop node filed under a non-geometry menu) is drawn as geometry too. The
// declared kind, not the resolved one, so a node keeps its style whatever is connected to it.
static Settings::NodeFamilyEnum
nodeFamilyOf(const NodePtr& node,
             const EffectInstancePtr& effect)
{
    switch (node->getNodeCategory()) {
    case eNodeCategoryUsd3D:
        return Settings::eNodeFamilyUsd;
    case eNodeCategoryNative3D:
    case eNodeCategoryVDB:
        return Settings::eNodeFamilyGeometry;
    default:
        break;
    }

    return effect->getOutputDataKind() == eDataKindGeometry ? Settings::eNodeFamilyGeometry : Settings::eNodeFamilyImage;
}

namespace {
bool
isSwitchPlugin(const std::string& pluginID)
{
    return (pluginID == PLUGINID_NATRON_SWITCH) || (pluginID == PLUGINID_NATRON_RFVSWITCH);
}

// The shape of node's classic item before its plug-in icon is placed.
NodeShape
classicItemShape(const NodePtr& node)
{
    return (node && isSwitchPlugin(node->getPluginID())) ? NodeShape::diamond() : NodeShape::classic();
}
} // anonymous namespace

NodeGui::StyleEnum
NodeGui::styleFor(const NodePtr& node)
{
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (!effect) {
        return eStyleClassic;
    }
    if (dynamic_cast<Dot*>(effect.get())) {
        return eStyleDot;
    }
    if (dynamic_cast<Backdrop*>(effect.get())) {
        return eStyleBackdrop;
    }
    const std::string pluginID = node->getPluginID();
    if (pluginID == PLUGINID_NATRON_ANCHOR) {
        return eStyleAnchor;
    }
    if (pluginID == PLUGINID_NATRON_LINK || pluginID == PLUGINID_NATRON_LOCALLINK) {
        return eStyleLink;
    }
    if (networkPortsOf(node)) {
        return eStylePorts;
    }
    if (dynamic_cast<NetworkBuilder*>(node->getGroup().get())) {
        // A shader whose plug-in is missing keeps its ports, so its pipes stay where they were.
        return dynamic_cast<MissingPluginNode*>(effect.get()) ? eStylePorts : eStyleClassic;
    }
    if (isSwitchPlugin(pluginID)) {
        return eStyleClassic;
    }
    switch (appPTR->getCurrentSettings()->getNodeStyle(nodeFamilyOf(node, effect))) {
    case Settings::eNodeStyleVertical:
        return eStyleVertical;
    case Settings::eNodeStyleClassic:
    default:
        return eStyleClassic;
    }
}

NodeGui::StyleEnum
NodeGui::getStyle() const
{
    if (dynamic_cast<const DotGui*>(this)) {
        return eStyleDot;
    }
    if (dynamic_cast<const BackdropGui*>(this)) {
        return eStyleBackdrop;
    }
    if (dynamic_cast<const AnchorGui*>(this)) {
        return eStyleAnchor;
    }
    if (dynamic_cast<const LinkGui*>(this)) {
        return eStyleLink;
    }
    if (dynamic_cast<const PortNodeGui*>(this)) {
        return eStylePorts;
    }
    if (dynamic_cast<const VerticalNodeGui*>(this)) {
        return eStyleVertical;
    }

    return eStyleClassic;
}

bool
NodeGui::getCategoryColor(const NodePtr& internalNode,
                          QColor* color)
{
    if (!internalNode) {
        return false;
    }
    EffectInstancePtr iseffect = internalNode->getEffectInstance();
    if (!iseffect) {
        return false;
    }
    SettingsPtr settings = appPTR->getCurrentSettings();
    float r, g, b;

    if (internalNode->isBackdropNode()) {
        settings->getDefaultBackdropColor(&r, &g, &b);
    } else if (internalNode->getPluginID() == PLUGINID_NATRON_LOCALLINK) {
        color->setRgb(0xcc, 0x55, 0x00);

        return true;
    } else if (internalNode->getPluginID() == PLUGINID_NATRON_ANCHOR || internalNode->getPluginID() == PLUGINID_NATRON_LINK) {
        color->setRgb(0x6f, 0x33, 0x99);

        return true;
    } else {
        settings->getNodeCategoryColor(internalNode->getNodeCategory(), &r, &g, &b);
    }
    color->setRgbF( Image::clamp<qreal>(r, 0., 1.),
                    Image::clamp<qreal>(g, 0., 1.),
                    Image::clamp<qreal>(b, 0., 1.) );
    return true;
}

void
NodeGui::restoreStateAfterCreation()
{
    NodePtr internalNode = getNode();
    if (!internalNode) {
        return;
    }

    applyNodeColor();

    KnobBoolPtr disabledknob = internalNode->getDisabledKnob();
    if ( disabledknob && disabledknob->getValue() ) {
        onDisabledKnobToggled(true);
    }
    if ( !internalNode->isMultiInstance() ) {
        _nodeLabel = QString::fromUtf8( internalNode->getNodeExtraLabel().c_str() );
        replaceLineBreaksWithHtmlParagraph(_nodeLabel);
    }
    ///Refresh the name in the line edit
    onInternalNameChanged(QString::fromUtf8(internalNode->getScriptName().c_str()));
    onLayerSelectionChanged();
    internalNode->refreshIdentityState();
    onPersistentMessageChanged();
    onKnobsLinksChanged();
    refreshTemplateIndicator();
    refreshAnchorTargetIndicator();

    // A partner whose GUI was created first could not draw its line to this node yet, and this node can
    // be nearer to a partner than the one that partner's lines join.
    NodesList partners;
    internalNode->getKnobLinkedNodes(&partners);
    for (NodesList::iterator it = partners.begin(); it != partners.end(); ++it) {
        NodeGuiPtr partnerGui = std::dynamic_pointer_cast<NodeGui>((*it)->getNodeGui());
        if (partnerGui) {
            partnerGui->onKnobsLinksChanged();
        }
    }
}

void
NodeGui::ensurePanelCreated(bool minimized, bool hideUnmodified)
{
    if (_panelCreated) {
        return;
    }
    buildPanel(false);

    if (hideUnmodified && _settingsPanel) {
        _settingsPanel->restoreHideUnmodifiedState(true);
    }

    if (minimized && _settingsPanel) {
        _settingsPanel->restoreMinimizedState(true);
    }
} // NodeGui::ensurePanelCreated

// GUI test scripts wait until a node's name leaves this list: the viewer interface its panel adds one
// event-loop step after opening re-fits the viewer. A name appears once per pending step.
static const char* const kPanelViewerPendingProperty = "natronPanelViewerPending";

void
NodeGui::setPanelViewerStepPending(bool pending,
                                   QObject* gui)
{
    if (pending == _panelViewerStepPending) {
        return;
    }
    _panelViewerStepPending = pending;
    QObject* owner = pending ? gui : _panelViewerPendingGui.data();
    if (pending) {
        NodePtr node = getNode();
        _panelViewerPendingName = node ? QString::fromUtf8(node->getScriptName_mt_safe().c_str()) : QString();
        _panelViewerPendingGui = gui;
    } else {
        _panelViewerPendingGui.clear();
    }
    if (!owner) {
        return;
    }
    QStringList names = owner->property(kPanelViewerPendingProperty).toStringList();
    if (pending) {
        names.append(_panelViewerPendingName);
    } else {
        names.removeOne(_panelViewerPendingName);
    }
    owner->setProperty(kPanelViewerPendingProperty, names);
}

void
NodeGui::ensurePanelCreatedFloating()
{
    if (_panelCreated) {
        return;
    }
    _floatPanelOnBuild = true;
    ensurePanelCreated();
    _floatPanelOnBuild = false;
}

void
NodeGui::buildPanel(bool reselect)
{
    _panelCreated = true;
    NodeCreationStageLog::Scope stage("panelBuild");
    // Before the knob GUIs are built from it: a panel is shown as it is created.
    NodePtr shownNode = getNode();
    if (shownNode) {
        shownNode->refreshPanelInputRelatedData();
    }
    Gui* gui = getDagGui()->getGui();
    QVBoxLayout* propsLayout = gui->getPropertiesLayout();
    assert(propsLayout);
    NodeGuiPtr thisShared = shared_from_this();
    // Every row is built while the panel is still hidden and the panel is docked once it is complete:
    // a row shown inside a visible panel pays for its own restyle and its ancestors' relayout.
    _settingsPanel = createPanel(propsLayout, thisShared);
    if (_settingsPanel && shownNode && shownNode->hasOverlayColor()) {
        double r, g, b;
        shownNode->getStoredOverlayColor(&r, &g, &b);
        _settingsPanel->setOverlayColor(QColor::fromRgbF(r, g, b));
    }

    initializeKnobs();
    beginEditKnobs();
    connectSettingsPanel();
    if (_settingsPanel && _floatPanelOnBuild && !_settingsPanel->isFloating()) {
        _settingsPanel->openFloating();
    }
    if (_settingsPanel && !_settingsPanel->isClosed() && _graph) {
        NodeCreationStageLog::Scope dockStage("panelDock");
        gui->addVisibleDockablePanel(_settingsPanel);
    }
    if (!_graph) {
        return;
    }

    NodeCreationStageLog::Scope tailStage("panelBuildTail");
    {
        NodeCreationStageLog::Scope curveStage("panelTailCurveEditor");
        gui->addNodeGuiToCurveEditor(thisShared);
    }
    {
        NodeCreationStageLog::Scope dopeStage("panelTailDopeSheet");
        gui->addNodeGuiToDopeSheetEditor(thisShared);
    }
    // The viewer interface reflows the viewer, which costs a heavy node's toolbar tens of milliseconds:
    // an open panel is shown before it. The selection below must not install it either.
    setPanelViewerStepPending(_settingsPanel != 0, gui);
    {
        NodeCreationStageLog::Scope finishStage("panelTailFinish");
        // Ensure panel for all children if multi-instance
        MultiInstancePanelPtr panel = getMultiInstancePanel();
        if (_mainInstancePanel && panel) {
            panel->setRedrawOnSelectionChanged(false);

            /*
             * If there are many children, each children may request for a redraw of the viewer which may
             * very well freeze the UI.
             * We just do one redraw when all children are created
             */
            NodesList children;
            if (shownNode) {
                shownNode->getChildrenMultiInstance(&children);
            }
            for (NodesList::iterator it = children.begin(); it != children.end(); ++it) {
                NodeGuiIPtr gui_i = (*it)->getNodeGui();
                assert(gui_i);
                NodeGui* childGui = dynamic_cast<NodeGui*>(gui_i.get());
                assert(childGui);
                childGui->ensurePanelCreated();

                panel->onChildCreated(*it);
            }
            panel->setRedrawOnSelectionChanged(true);
        }

        // A panel created open never goes through setClosed(false), which refreshes an opened panel.
        AppInstancePtr shownApp = shownNode ? shownNode->getApp() : AppInstancePtr();
        if (_settingsPanel && !_settingsPanel->isClosed() && shownApp && shownApp->getTimeLine()) {
            shownNode->getEffectInstance()->refreshAfterTimeChange(false, shownApp->getTimeLine()->currentFrame());
            shownNode->getEffectInstance()->onSettingsPanelOpened();
        }

        // The selection reached this node before its panel existed.
        if (reselect && _settingsPanel && getIsSelected()) {
            setUserSelected(true);
        }
    }
    if (!_panelViewerStepPending) {
        return;
    }
    if (_settingsPanel->isClosed()) {
        runPanelViewerStep();

        return;
    }
    NodeGuiWPtr weakThis = thisShared;
    _settingsPanel->runAfterNextFrame([weakThis]() {
        NodeGuiPtr self = weakThis.lock();
        if (!self) {
            return;
        }
        // Closed or minimized while it waited: reopening installs it.
        if (!self->isSettingsPanelVisible()) {
            self->setPanelViewerStepPending(false, 0);

            return;
        }
        self->runPanelViewerStep();
    });
} // NodeGui::buildPanel

void
NodeGui::connectSettingsPanel()
{
    if (!_settingsPanel) {
        return;
    }
    QObject::connect(_settingsPanel, SIGNAL(nameChanged(QString)), this, SLOT(setName(QString)));
    QObject::connect(_settingsPanel, SIGNAL(closeChanged(bool)), this, SLOT(onSettingsPanelClosed(bool)));
    QObject::connect(_settingsPanel, SIGNAL(minimized()), this, SLOT(onSettingsPanelMinimized()));
    QObject::connect(_settingsPanel, SIGNAL(maximized()), this, SLOT(onSettingsPanelMaximized()));
    QObject::connect(_settingsPanel, SIGNAL(colorChanged(QColor)), this, SLOT(onSettingsPanelColorChanged(QColor)));
    if (NodePtr node = getNode()) {
        node->noteSettingsPanelVisibility(isSettingsPanelVisible());
    }
}

void
NodeGui::runPanelViewerStep()
{
    if (!_panelViewerStepPending) {
        return;
    }
    // Scripts run on this thread, so they cannot see the name gone before the interface is installed.
    setPanelViewerStepPending(false, 0);
    if (!_settingsPanel || !_graph || !_graph->getGui()) {
        return;
    }
    NodeCreationStageLog::Scope stage("panelTailViewerInterface");
    _graph->getGui()->setNodeViewerInterface(shared_from_this());
}

void
NodeGui::showViewerInterfaceIfPanelShown()
{
    // The viewer interface is built on first use, so a node whose panel opens for the first time has
    // none yet to answer the signals below.
    if (!_panelViewerStepPending && isSettingsPanelVisible() && _graph && _graph->getGui()) {
        _graph->getGui()->setNodeViewerInterface(shared_from_this());
    }
}

void
NodeGui::buildDeferredPanel()
{
    if (_panelCreated) {
        return;
    }
    NodePtr node = getNode();
    if (!node || !node->isActivated()) {
        return;
    }
    buildPanel(true);
}

void
NodeGui::onSettingsPanelClosed(bool closed)
{
    if (closed) {
        NodePtr closedNode = getNode();
        EffectInstancePtr effect = closedNode ? closedNode->getEffectInstance() : EffectInstancePtr();
        if (effect) {
            effect->closeOverlayEditStepIfOwner();
        }
    }
    {
        NodePtr node = getNode();
        EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
        if (effect) {
            effect->refreshOverlayImages();
        }
    }
    if (NodePtr shown = getNode()) {
        shown->noteSettingsPanelVisibility(isSettingsPanelVisible());
    }
    // A node nobody looks at is left dirty by the edits upstream of it, and its panel shows it.
    NodePtr node = closed ? NodePtr() : getNode();
    if (node) {
        node->refreshPanelInputRelatedData();
    }
    if (!closed) {
        showViewerInterfaceIfPanelShown();
    }
    Q_EMIT settingsPanelClosed(closed);
}

void
NodeGui::onSettingsPanelMinimized()
{
    if (NodePtr node = getNode()) {
        node->noteSettingsPanelVisibility(isSettingsPanelVisible());
    }
    Q_EMIT settingsPanelMinimized();
}

void
NodeGui::onSettingsPanelMaximized()
{
    if (NodePtr node = getNode()) {
        node->noteSettingsPanelVisibility(isSettingsPanelVisible());
    }
    showViewerInterfaceIfPanelShown();
    Q_EMIT settingsPanelMaximized();
}

NodeSettingsPanel*
NodeGui::createPanel(QVBoxLayout* container,
                     const NodeGuiPtr& thisAsShared)
{
    NodeSettingsPanel* panel = 0;
    NodePtr node = getNode();

    if ( node && node->getEffectInstance()->getMakeSettingsPanel() ) {
        assert(container);
        MultiInstancePanelPtr multiPanel;
        if ( node->isTrackerNodePlugin() && node->isMultiInstance() && node->getParentMultiInstanceName().empty() ) {
            multiPanel.reset( new TrackerPanelV1(thisAsShared) );

            ///This is valid only if the node is a multi-instance and this is the main instance.
            ///The "real" panel showed on the gui will be the _settingsPanel, but we still need to create
            ///another panel for the main-instance (hidden) knobs to function properly (and also be showed in the CurveEditor)

            _mainInstancePanel = new NodeSettingsPanel( MultiInstancePanelPtr(), _graph->getGui(),
                                                        thisAsShared, container, container->parentWidget() );
            _mainInstancePanel->blockSignals(true);
            _mainInstancePanel->setClosed(true);
            _mainInstancePanel->initializeKnobs();
        }
        panel = new NodeSettingsPanel( multiPanel, _graph->getGui(), thisAsShared, container, container->parentWidget() );

        if (panel) {
            bool isCreatingPythonGroup = getDagGui()->getGui()->getApp()->isCreatingPythonGroup();
            std::string pluginID = node->getPluginID();
            if ( (pluginID == PLUGINID_NATRON_OUTPUT) ||
                 ( isCreatingPythonGroup && ( pluginID != PLUGINID_NATRON_GROUP) ) ||
                 !node->getParentMultiInstanceName().empty() ) {
                panel->setClosed(true);
            }
        }
    }

    return panel;
}

int
NodeGui::getDefaultWidth() const
{
    int w, h;

    getInitialSize(&w, &h);

    return w;
}

void
NodeGui::getSizeWithPreview(int *w,
                            int *h) const
{
    getInitialSize(w, h);
    *w = *w -  (TO_DPIX(NODE_WIDTH) / 2.) + TO_DPIX(NATRON_PREVIEW_WIDTH);
    *h = *h + TO_DPIY(NATRON_PREVIEW_HEIGHT) + 10;
}

void
NodeGui::getInitialSize(int *w,
                        int *h) const
{
    NodePtr internalNode = getNode();
    if (!internalNode) {
        *w = TO_DPIX(NODE_WIDTH);
        *h = TO_DPIY(NODE_HEIGHT);
        return;
    }
    const QString& iconFilePath = internalNode->getPlugin()->getIconFilePath();

    if ( !iconFilePath.isEmpty() && QFile::exists(iconFilePath) && appPTR->getCurrentSettings()->isPluginIconActivatedOnNodeGraph() ) {
        *w = TO_DPIX(NODE_WIDTH) + TO_DPIX(NATRON_PLUGIN_ICON_SIZE) + TO_DPIX(PLUGIN_ICON_OFFSET) * 2;
    } else {
        *w = TO_DPIX(NODE_WIDTH);
    }
    *h = TO_DPIY(NODE_HEIGHT);
}

void
NodeGui::createGui()
{
    int depth = getBaseDepth();

    setZValue(depth);
    NodePtr node = getNode();
    if (!node) {
        return; // throw exception instead?
    }
    const NodeShape& tileShape = nodeShape();
    _boundingBox = new NodeGraphRectItem(this, tileShape.body);
    _boundingBox->setZValue(depth);
    if (node->getPluginID() == PLUGINID_NATRON_MISSING_PLUGIN) {
        _boundingBox->setPen(missingPluginOutline());
    }

    _userColorBorder = new NodeGraphRectItem(this, tileShape.body);
    _userColorBorder->setZValue(depth + 1.5);
    _userColorBorder->setPen(Qt::NoPen);
    _userColorBorder->setBrush(Qt::NoBrush);

    if (tileShape.labelPlacement == NodeShape::eLabelFramedHeader) {
        _nameFrame = new QGraphicsRectItem(this);
        _nameFrame->setZValue(depth + 1);
    }

    if (tileShape.resizeHandle) {
        _resizeHandle = new QGraphicsPolygonItem(this);
        _resizeHandle->setZValue(depth + 1);
    }

    const QString& iconFilePath = node->getPlugin()->getIconFilePath();
    BackdropGui* isBd = dynamic_cast<BackdropGui*>(this);

    if (tileShape.hasPluginIcon() && !iconFilePath.isEmpty() && appPTR->getCurrentSettings()->isPluginIconActivatedOnNodeGraph()) {
        createPluginIconItems(tileShape);

        int size = TO_DPIX(NATRON_PLUGIN_ICON_SIZE);
        if (ThemedIcon::isSvgPath(iconFilePath)) {
            if (!_pluginIcon->setSvgIcon(iconFilePath, size)) {
                _pluginIcon->hide();
            }
        } else {
            QPixmap pix;
            pix.load(iconFilePath);
            if (!pix.isNull() && (std::max(pix.width(), pix.height()) != size)) {
                pix = pix.scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            if (!pix.isNull()) {
                _pluginIcon->setPixmap(pix);
            } else {
                _pluginIcon->hide();
            }
        }
    }

    NodeGraphPixmapItem* presetIcon = new NodeGraphPixmapItem(getDagGui(), this);
    presetIcon->setHiddenAtLowDetail(true);
    _presetIcon = presetIcon;
    _presetIcon->setZValue(depth + 1);
    _presetIcon->hide();


    _nameItem = new NodeGraphTextItem(getDagGui(), this, false);
    _nameItem->setPlainText(QString::fromUtf8(node->getScriptName().c_str()));
    // setNameItemHtml() re-picks this against the real body colour as soon as the category
    // colour is known; until then, fall back to black against the still-undetermined body.
    QColor initialCategoryColor;
    _nameItem->setDefaultTextColor(getCategoryColor(node, &initialCategoryColor) ? ThemedIcon::contrastingLineColor(initialCategoryColor) : QColor(0, 0, 0, 255));
    //_nameItem->setFont( QFont(appFont,appFontSize) );
    _nameItem->setZValue(depth + 1);

    if (!isBd) {
        _messageBorder = new NodeGraphRectItem(this, tileShape.body);
        _messageBorder->setZValue(depth + 1.6);
        _messageBorder->setBrush(Qt::NoBrush);
        _messageBorder->hide();

        _messageBadge = new NodeGuiMessageBadge(getDagGui(), this, TO_DPIX(NATRON_MESSAGE_BADGE_DIAMETER));
        _messageBadge->setZValue(depth + 3);
        _messageBadge->hide();

        NodeGraphSimpleTextItem* caption = new NodeGraphSimpleTextItem(getDagGui(), this, false);
        caption->setHiddenAtLowDetail(true);
        _messageCaption = caption;
        _messageCaption->setZValue(depth + 3);
        QFont f = _messageCaption->font();
        f.setFamily(appFont);
        f.setPointSizeF(std::max(6., appFontSize * 0.85));
        _messageCaption->setFont(f);
        _messageCaption->hide();

        // Lets scripts tell the message items apart from the node's other children.
        _messageBorder->setData(0, QString::fromUtf8("nodeMessageBorder"));
        _messageBadge->setData(0, QString::fromUtf8("nodeMessageBadge"));
        _messageCaption->setData(0, QString::fromUtf8("nodeMessageCaption"));
    }

    // A backdrop's halo stays its child, just under its body: a sibling would have to stack under
    // every backdrop sharing the depth, so that a backdrop nested in another would hide it.
    const bool haloIsSibling = (depth > kPipesZ);
    _stateIndicator = new NodeGraphRectItem(haloIsSibling ? parentItem() : this, tileShape.body);
    _stateIndicator->setZValue(haloIsSibling ? kStateIndicatorZ : depth - 1);
    _stateIndicator->setAcceptedMouseButtons(Qt::NoButton);
    _stateIndicator->hide();
    if (haloIsSibling) {
        syncStateIndicatorTransform();
    }

    QRectF bbox = boundingRect();

    double ellipseDiam = TO_DPIX(NATRON_ELLIPSE_WARN_DIAMETER);

    _indicatorLayer = new NodeGuiDecorations(getDagGui(), this);
    _indicatorLayer->setZValue(depth + 2);

    _streamIssuesWarning.reset(new NodeGuiIndicator(_indicatorLayer, QString::fromUtf8("C"), QPointF(bbox.x() + bbox.width() / 2, bbox.y()),
                                                    ellipseDiam, ellipseDiam,
                                                    QColor(Qt::yellow), QColor(0, 0, 0, 255)));
    _streamIssuesWarning->setActive(false);

    const QColor exprColor(Qt::green);
    _expressionIndicator.reset(new NodeGuiIndicator(_indicatorLayer, QString::fromUtf8("E"), bbox.topRight(), ellipseDiam, ellipseDiam, exprColor, QColor(255, 255, 255)));
    _expressionIndicator->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("This node has one or several expression(s) involving values of parameters of other "
                                                                        "nodes in the project. Hover the mouse on the green connections to see what are the effective links."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _expressionIndicator->setActive(false);

    _availableViewsIndicator.reset(new NodeGuiIndicator(_indicatorLayer, QString::fromUtf8("V"), bbox.topLeft(), ellipseDiam, ellipseDiam, exprColor, QColor(255, 255, 255)));
    _availableViewsIndicator->setActive(false);

    // Shown whatever the line preferences, so a Linked Node stays recognisable when its partners are
    // off-screen or in another group.
    // A vector chain link rather than a letter: small text is hinted and scaled with the graph and
    // smears at the corner, while a path is rasterised at the view's zoom and device pixel ratio.
    const double linkDiam = TO_DPIX(NATRON_LINK_BADGE_DIAMETER);
    _linkedNodeIndicator.reset(new NodeGuiIndicator(_indicatorLayer, makeChainLinkIcon(linkDiam), bbox.bottomLeft(), linkDiam,
                                                    QColor(40, 95, 205), QColor(255, 255, 255)));
    _linkedNodeIndicator->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("This node is a Linked Node: its parameters are linked to those of "
                                                                               "one or more nodes of the same kind. Use Unlink Node to make it independent."),
                                                                            NATRON_NAMESPACE::WhiteSpaceNormal));
    _linkedNodeIndicator->setActive(false);

    _mergeConflictIndicator.reset(new NodeGuiIndicator(_indicatorLayer, makeWarningIcon(linkDiam), mergeConflictBadgeCenter(bbox.topRight()), linkDiam,
                                                       QColor(232, 160, 20), QColor(30, 30, 30)));
    _mergeConflictIndicator->setActive(false);
    _changeMarkerIndicator.reset(new NodeGuiIndicator(_indicatorLayer, makeChangeIcon(linkDiam), mergeConflictBadgeCenter(bbox.topRight()), linkDiam,
                                                      QColor(255, 176, 30), QColor(30, 30, 30)));
    _changeMarkerIndicator->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("This node differs from the compared version. Click to review the changes."),
                                                                              NATRON_NAMESPACE::WhiteSpaceNormal));
    _changeMarkerIndicator->setActive(false);
    {
        const std::string nodeId = node->getNodeId();
        std::size_t conflicts = 0;
        if (!nodeId.empty()) {
            for (const Serialization::MergeConflict& conflict : node->getApp()->getProject()->getMergeConflicts()) {
                if (conflict.nodeId == nodeId) {
                    ++conflicts;
                }
            }
        }
        setMergeConflictCount(conflicts);
    }
    if (node->hasTemplateDisplayKnob()) {
        const double ringDiam = templateBadgeDiameter();
        _templateIndicator.reset(new NodeGuiIndicator(_indicatorLayer, makeRingIcon(ringDiam), bbox.bottomLeft(), ringDiam,
                                                      QColor(214, 112, 20), QColor(255, 255, 255)));
        _templateIndicator->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("This node is the template display: its geometry is drawn as a wireframe "
                                                                                 "behind the geometry being viewed."),
                                                                              NATRON_NAMESPACE::WhiteSpaceNormal));
        _templateIndicator->setActive(false);
    }
    _anchorTargetIndicator.reset(new NodeGuiIndicator(_indicatorLayer, makeAnchorIcon(linkDiam), bbox.topLeft(), linkDiam,
                                                      QColor(111, 51, 153), QColor(255, 255, 255)));
    _anchorTargetIndicator->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("A Local Link takes its image from this node."),
                                                                              NATRON_NAMESPACE::WhiteSpaceNormal));
    _anchorTargetIndicator->setActive(false);
    refreshAnchorTargetIndicator();

    onAvailableViewsChanged();

    const bool isGroupInput = actsAsGroupInput(node->getEffectInstance().get());
    GroupOutput* isGroupOutput = dynamic_cast<GroupOutput*>( node->getEffectInstance().get() );

    if (!isGroupInput && !isGroupOutput) {
        _passThroughIndicator.reset(new NodeGuiIndicator(_indicatorLayer, QString::fromUtf8("P"), bbox.topRight(), ellipseDiam, ellipseDiam, QColor(0, 50, 200), QColor(255, 255, 255)));
        _passThroughIndicator->setActive(false);
    }

    if (!isBd) {
        const double placementDiam = placementBadgeDiameter();
        _forcedFallbackBadge.reset(new NodeGuiIndicator(_indicatorLayer, QString::fromUtf8("C"), ePlacementBadgeFallback,
                                                        placementBadgeCenter(bbox, placementDiam, 0), placementDiam));
    }

    QPen crossPen;
    crossPen.setWidthF(kDisabledCrossPenWidth);
    crossPen.setCapStyle(Qt::FlatCap);
    _disabledCross = new NodeGuiDisabledCross(getDagGui(), this, crossPen);
    _disabledCross->setZValue(depth + 1);
    _disabledCross->hide();

    if (tileShape.hasGlyph()) {
        _tileGlyph = new NodeGuiTileGlyph(getDagGui(), this, tileShape.glyph);
        _tileGlyph->setZValue(depth + 1);
        // Lets scripts find the glyph among the node's other children.
        _tileGlyph->setData(0, QString::fromUtf8("nodeTileGlyph"));
    }
    placeTileGlyph(_boundingBox->rect());
} // NodeGui::createGui

void
NodeGui::createPluginIconItems(const NodeShape& tileShape)
{
    if (_pluginIcon) {
        return;
    }
    _pluginIcon = new NodeGraphPixmapItem(getDagGui(), this);
    _pluginIcon->setHiddenAtLowDetail(true);
    _pluginIcon->setZValue(getBaseDepth() + 1);
    ThemedIcon::connectThemeChanged(this, [this]() {
        refreshPluginIconBackground();
        _pluginIcon->update();
    });
    if (tileShape.iconArea == NodeShape::eIconAreaPluginColumn) {
        _pluginIconFrame = new QGraphicsRectItem(this);
        _pluginIconFrame->setZValue(getBaseDepth());
        int r, g, b;
        appPTR->getCurrentSettings()->getPluginIconFrameColor(&r, &g, &b);
        _pluginIconFrame->setBrush(QColor(r, g, b));
    }
    refreshPluginIconBackground();
    _pluginIcon->setSvgDisabled(_disabledCross && _disabledCross->isVisibleTo(this));
}

void
NodeGui::onSettingsPanelColorChanged(const QColor & color)
{
    NodePtr node = getNode();
    const bool hadUserColor = colorIsBody() ? (node && node->hasUserColor()) : hasUserColor();

    // Compared at 8 bits per channel, the precision the colour dialog hands back, so
    // confirming the dialog unchanged does not turn the body colour into a user colour.
    if (!hadUserColor && (color.rgb() == getCurrentColor().rgb())) {
        return;
    }
    if (colorIsBody()) {
        setCurrentColor(color);
    } else {
        setUserColor(color);
    }
    storeUserColorInNode(true, color);
}

void
NodeGui::beginEditKnobs()
{
    _wasBeginEditCalled = true;
    NodePtr node = getNode();
    if (node) {
        node->beginEditKnobs();
    }
}

void
NodeGui::togglePreview_internal(bool refreshPreview)
{
    if (!nodeShape().preview) {
        return;
    }
    NodePtr node = getNode();
    if ( node && getNode()->isPreviewEnabled() ) {
        ensurePreviewCreated();
        if (refreshPreview) {
            getNode()->computePreviewImage( _graph->getGui()->getApp()->getTimeLine()->currentFrame() );
        }
    } else {
        if (_previewPixmap) {
            _previewPixmap->setVisible(false);
        }
        int w, h;
        getInitialSize(&w, &h);
        resize(w, h);
    }
}

void
NodeGui::ensurePreviewCreated()
{
    bool created = false;
    if (!_previewPixmap) {
        QImage prev(NATRON_PREVIEW_WIDTH, NATRON_PREVIEW_HEIGHT, QImage::Format_ARGB32);
        prev.fill(Qt::black);
        QPixmap prev_pixmap = QPixmap::fromImage(prev);
        _previewPixmap = new NodeGraphPixmapItem(getDagGui(), this);
        //Scale the widget according to the DPI of the screen otherwise the pixmap will cover exactly as many pixels
        //as there are in the image
        _previewPixmap->setTransform(QTransform::fromScale( appPTR->getLogicalDPIXRATIO(), appPTR->getLogicalDPIYRATIO() ), true);
        _previewPixmap->setPixmap(prev_pixmap);
        _previewPixmap->setZValue(getBaseDepth() + 1);
        created = true;
    }
    QSize size = getSize();
    int w, h;
    getSizeWithPreview(&w, &h);
    if ( (size.width() < w) ||
         ( size.height() < h) ) {
        resize(w, h);
        _previewPixmap->stackBefore(_nameItem);
    } else if (created) {
        // Already big enough for the preview, but a wrapped label still has to grow the node
        // to stack under it.
        resize(size.width(), size.height());
        _previewPixmap->stackBefore(_nameItem);
    }
}

void
NodeGui::onPreviewKnobToggled()
{
    togglePreview_internal();
}

void
NodeGui::refreshAnchorTargetIndicator()
{
    NodePtr node = getNode();
    if (!_anchorTargetIndicator || !node) {
        return;
    }
    bool targeted = false;
    for (const NodeWPtr& weakOutput : node->getGuiOutputs()) {
        const NodePtr output = weakOutput.lock();
        // A Local Link has one input, so being among this node's outputs means it reads this node.
        if (output && (output->getPluginID() == PLUGINID_NATRON_LOCALLINK)) {
            targeted = true;
            break;
        }
    }
    setIndicatorActive(eNodeBadgeAnchorTarget, targeted);
}

void
NodeGui::refreshTemplateIndicator()
{
    if (!_templateIndicator) {
        return;
    }
    NodePtr node = getNode();
    const bool shown = node && node->isTemplateDisplayEnabled();
    setIndicatorActive(eNodeBadgeTemplate, shown);
}

bool
NodeGui::isTemplateRingShown() const
{
    return _templateIndicator && _templateIndicator->isActive();
}

void
NodeGui::togglePreview()
{
    NodePtr node = getNode();
    if (node) {
        node->togglePreview();
    }
    togglePreview_internal();
}

void
NodeGui::discardGraphPointer()
{
    _graph = 0;
}

void
NodeGui::removeSettingsPanel(NodeSettingsPanel* panel)
{
    //called by DockablePanel when it is deleted by Qt's parenting scheme
    if (panel != _settingsPanel) {
        return;
    }
    _settingsPanel = NULL;
    setPanelViewerStepPending(false, 0);
}

void
NodeGui::refreshSize()
{
    resizeToContent(!_nodeLabel.isEmpty(), _nameItemInputsSet);
}

void
NodeGui::resizeToContent(bool adjustToTextSize,
                         bool hadContentLayout)
{
    const int oldWidth = getSize().width();
    const QPointF oldPos = pos();
    NodePtr node = getNode();

    const QRectF bbox = bodyRect();
    int width = bbox.width();
    int height = bbox.height();
    const bool layoutFromDefaultSize = node && !node->hasSize() && !hasFramedName();
    if (layoutFromDefaultSize) {
        if (_previewPixmap && _previewPixmap->isVisible()) {
            getSizeWithPreview(&width, &height);
        } else {
            getInitialSize(&width, &height);
        }
    }
    // An explicitly sized node keeps its size as a minimum, so its label may only grow it.
    resize(width, height, false, layoutFromDefaultSize && adjustToTextSize);

    // Before the first name layout the width is a placeholder, and a project load or node-tree
    // creation restores positions that were saved against the final size.
    if (!hadContentLayout || oldWidth <= 0 || hasFramedName() || !node) {
        return;
    }
    AppInstancePtr app = node->getApp();
    if (!app || app->isCreatingNodeTree() || (app->getProject() && app->getProject()->isLoadingProject())) {
        return;
    }
    const int newWidth = getSize().width();
    if (newWidth == oldWidth) {
        return;
    }
    refreshPosition(oldPos.x() - (newWidth - oldWidth) / 2.0, oldPos.y(), true);
}

int
NodeGui::getFrameNameHeight() const
{
    if (hasFramedName()) {
        return _nameFrame->rect().height();
    } else {
        return bodyRect().height();
    }
}

bool
NodeGui::isNearbyNameFrame(const QPointF& pos) const
{
    if (!hasFramedName()) {
        return _boundingBox->boundingRect().contains(pos);
    } else {
        QRectF headerBbox = _nameFrame->boundingRect();
        headerBbox.adjust(-5, -5, 5, 5);

        return headerBbox.contains(pos);
    }
}

bool
NodeGui::isNearbyResizeHandle(const QPointF& pos) const
{
    if (!_resizeHandle) {
        return false;
    }

    QPolygonF resizePoly = _resizeHandle->polygon();

    return resizePoly.containsPoint(pos, Qt::OddEvenFill);
}

void
NodeGui::adjustSizeToContent(int* w,
                             int* h,
                             bool adjustToTextSize)
{
    const NodeShape& tileShape = nodeShape();
    if (tileShape.isShaped()) {
        // The body holds only what goes in its middle, whatever size it was given.
        _nameItem->setTextWidth(-1);
        const double icon = TO_DPIX(NATRON_PLUGIN_ICON_SIZE);
        const QSizeF size = tileShape.shapedBodySize(QSizeF(icon, icon), _nameItem->boundingRect().size(), TO_DPIX(NATRON_SHAPED_ICON_MARGIN));
        *w = (int)std::ceil(size.width());
        *h = (int)std::ceil(size.height());

        return;
    }
    bool labelWrapped = false;
    int unwrappedWidth = 0;
    if (tileShape.labelFit == NodeShape::eLabelFitWrap) {
        _nameItem->setTextWidth(-1);
        const qreal naturalWidth = _nameItem->document()->idealWidth();
        const int iconWidth = getPluginIconWidth();
        const qreal maxContentWidth = std::max(0., TO_DPIX(NODE_MAX_WIDTH) - iconWidth);
        // idealWidth() is the text layout width alone; boundingRect() (and so the item's
        // on-screen width) also carries the document's left/right margins.
        const qreal padding = 2. * _nameItem->document()->documentMargin();
        const qreal contentWidth = std::min(naturalWidth + padding, maxContentWidth);

        *w = std::max(*w, (int)std::ceil(contentWidth) + iconWidth);
        if (naturalWidth > contentWidth) {
            _nameItem->setTextWidth(contentWidth);
            labelWrapped = true;
        }
    } else if (tileShape.labelFit == NodeShape::eLabelFitWiden) {
        _nameItem->setTextWidth(-1);
        const qreal padding = 2. * _nameItem->document()->documentMargin();
        unwrappedWidth = (int)std::ceil(_nameItem->document()->idealWidth() + padding) + getPluginIconWidth();
        *w = std::max(*w, unwrappedWidth);
    }

    QRectF labelBbox = _nameItem->boundingRect();

    const bool hasPreview = _previewPixmap && _previewPixmap->isVisible();
    if (adjustToTextSize) {
        if (hasPreview) {
            int pw, ph;
            getSizeWithPreview(&pw, &ph);
            *h = ph;
        } else {
            *h = labelBbox.height() * 1.2;
        }
    } else {
        *h = std::max( (double)*h, labelBbox.height() * 1.2 );
    }
    if (hasPreview && labelWrapped) {
        // The label stacks under the preview, so a wrapped label needs a taller node to hold both.
        const double stacked = TO_DPIY(NATRON_PREVIEW_HEIGHT) + 10 + labelBbox.height() * 1.2;
        *h = std::max(*h, (int)std::ceil(stacked));
    }
    if (_pluginIcon && _pluginIcon->isVisible() && _presetIcon && _presetIcon->isVisible()) {
        int iconsHeight = _pluginIcon->boundingRect().height() + _presetIcon->boundingRect().height();
        *h = std::max(*h, iconsHeight);
    }
    if (unwrappedWidth > 0) {
        double lead, trail;
        tileShape.labelInsets(*h, &lead, &trail);
        *w = std::max(*w, unwrappedWidth + (int)std::ceil(lead + trail));
    }
}

NodeShape::ContentLayout
NodeGui::shapedContentLayout(const NodeShape& tileShape,
                             const QRectF& bbox) const
{
    const double icon = TO_DPIX(NATRON_PLUGIN_ICON_SIZE);
    const QSizeF label = _nameItem ? _nameItem->boundingRect().size() : QSizeF();
    const bool hasIcon = _pluginIcon && _pluginIcon->isVisible();
    const bool hasPreset = _presetIcon && _presetIcon->isVisible();

    return tileShape.layOutShapedContent(bbox, hasIcon ? QSizeF(icon, icon) : QSizeF(), label, TO_DPIX(NATRON_NAME_BESIDE_BODY_GAP),
                                         hasPreset ? QSizeF(icon, icon) : QSizeF());
}

int
NodeGui::getPluginIconWidth() const
{
    // Only a column takes width from the label; an icon centred in the body shares it with no text.
    if (nodeShape().iconArea != NodeShape::eIconAreaPluginColumn) {
        return 0;
    }

    return _pluginIcon  && _pluginIcon->isVisible() ? TO_DPIX(NATRON_PLUGIN_ICON_SIZE + PLUGIN_ICON_OFFSET * 2) : 0;
}

double
NodeGui::refreshPreviewAndLabelPosition(const QRectF& bbox)
{
    const QRectF labelBbox = _nameItem->boundingRect();
    const double labelHeight = labelBbox.height();
    int prevW, prevH;
    {
        QMutexLocker k(&_previewDataMutex);
        prevW = _previewW;
        prevH = _previewH;
    }

    if ( !_previewPixmap || !_previewPixmap->isVisible() ) {
        prevW = 0;
        prevH = 0;
    }
    const double textPlusPixHeight = std::min( (double)prevH + 5. + labelHeight, bbox.height() - 5 );
    const int iconWidth = getPluginIconWidth();

    if (_previewPixmap) {
        double pixX = bbox.x() + iconWidth;
        double remainingSpace = bbox.width() - pixX;
        pixX = pixX + remainingSpace / 2. - prevW / 2.;
        double pixY = bbox.y() + bbox.height() / 2 - textPlusPixHeight / 2;
        _previewPixmap->setPos(pixX, pixY);
    }

    double height = bbox.height();

    {
        const NodeShape& tileShape = nodeShape();
        int nameWidth = labelBbox.width();
        double lead, trail;
        tileShape.labelInsets(bbox.height(), &lead, &trail);
        double textX = bbox.x() + iconWidth + lead + ((bbox.width() - iconWidth - lead - trail) / 2) - (nameWidth / 2);
        //double textY = topLeft.y() + labelHeight * 0.1;
        double textY;
        if (tileShape.isShaped()) {
            const QPointF topLeft = shapedContentLayout(tileShape, bbox).label.topLeft();
            textX = topLeft.x();
            textY = topLeft.y();
        } else if (tileShape.labelPlacement == NodeShape::eLabelBeside) {
            textX = bbox.right() + TO_DPIX(NATRON_NAME_BESIDE_BODY_GAP);
            textY = bbox.center().y() - labelHeight / 2;
        } else if (tileShape.labelPlacement == NodeShape::eLabelFramedHeader) {
            double frameHeight = 1.5 * labelHeight;
            QRectF nameFrameBox(bbox.x(), bbox.y(), bbox.width(), frameHeight);
            _nameFrame->setRect(nameFrameBox);
            height = std::max( (double)bbox.height(), nameFrameBox.height() );
            textY = bbox.y() + frameHeight / 2 -  labelHeight / 2;
        } else {
            if ( _previewPixmap && _previewPixmap->isVisible() ) {
                textY = bbox.y() + height / 2 - textPlusPixHeight / 2 + prevH;
            } else {
                textY = bbox.y() + height / 2 - labelHeight / 2;
            }
        }

        _nameItem->setPos(textX, textY);
    }

    return height;
} // NodeGui::refreshPreviewAndLabelPosition

void
NodeGui::resize(int width,
                int height,
                bool forceSize,
                bool adjustToTextSize)
{
    if ( !canResize() ) {
        return;
    }
    const bool hasPluginIcon = _pluginIcon && _pluginIcon->isVisible();

    adjustSizeToContent(&width, &height, adjustToTextSize);
    const int iconWidth = getPluginIconWidth();

    {
        QMutexLocker k(&_mtSafeSizeMutex);
        _mtSafeWidth = width;
        _mtSafeHeight = height;
    }
    const QPointF topLeft = mapFromParent( pos() );
    const QPointF bottomRight(topLeft.x() + width, topLeft.y() + height);

    QRectF bbox(topLeft.x(), topLeft.y(), width, height);

    _boundingBox->setRect(bbox);
    if (_graph) {
        _graph->scheduleLoopBlockRefresh(false);
    }

    int iconSize = TO_DPIY(NATRON_PLUGIN_ICON_SIZE);
    int iconOffsetX = TO_DPIX(PLUGIN_ICON_OFFSET);
    const NodeShape& tileShape = nodeShape();
    const bool hasPresetIcon = _presetIcon && _presetIcon->isVisible();
    if (tileShape.isShaped()) {
        const NodeShape::ContentLayout content = shapedContentLayout(tileShape, bbox);
        if (hasPluginIcon) {
            _pluginIcon->setPos(content.icon.center() - _pluginIcon->boundingRect().center());
        }
        if (hasPresetIcon) {
            _presetIcon->setPos(content.preset.center() - _presetIcon->boundingRect().center());
        }
    } else if (hasPluginIcon) {
        _pluginIcon->setX(topLeft.x() + iconOffsetX);
        int iconsYOffset = _presetIcon  && _presetIcon->isVisible() ? (height - 2 * iconSize) / 3. : (height - iconSize) / 2.;
        _pluginIcon->setY(topLeft.y() + iconsYOffset);
        if (_pluginIconFrame) {
            _pluginIconFrame->setRect(topLeft.x(), topLeft.y(), iconWidth, height);
            _pluginIconFrame->setVisible(iconWidth > 0);
        }
    }

    if (hasPresetIcon && !tileShape.isShaped()) {
        int iconsYOffset =  (height - 2 * iconSize) / 3.;
        _presetIcon->setX(topLeft.x() + iconOffsetX);
        _presetIcon->setY(topLeft.y() + iconsYOffset * 2 + iconSize);
    }

    height = refreshPreviewAndLabelPosition(bbox);

    if (_resizeHandle) {
        QPolygonF poly;
        poly.push_back( QPointF( bottomRight.x() - TO_DPIX(20), bottomRight.y() ) );
        poly.push_back(bottomRight);
        poly.push_back( QPointF( bottomRight.x(), bottomRight.y() - TO_DPIY(20) ) );
        _resizeHandle->setPolygon(poly);
    }

    placeIndicators(bbox, false);

    refreshUserColorBorderGeometry();
    refreshMessageGeometry(_boundingBox->rect());
    placeTileGlyph(bbox);

    if (tileShape.body.kind() == NodeShape::eBodyPath) {
        // The rect's corners lie outside the outline: the cross ends where it leaves the body.
        const QPointF c = bbox.center();
        const NodeShape::Body& body = tileShape.body;
        _disabledCross->setLines(insetSegment(body.exit(bbox, c, bbox.bottomLeft()), body.exit(bbox, c, bbox.topRight()), kDisabledCrossPenWidth),
                                 insetSegment(body.exit(bbox, c, bbox.topLeft()), body.exit(bbox, c, bbox.bottomRight()), kDisabledCrossPenWidth));
    } else {
        _disabledCross->setLines(insetDiagonal(bbox.bottomLeft(), bbox.topRight(), kDisabledCrossPenWidth),
                                 insetDiagonal(bbox.topLeft(), bbox.bottomRight(), kDisabledCrossPenWidth));
    }

    resizeExtraContent(width, height, forceSize);

    refreshPosition( pos().x(), pos().y(), true );
    if (_graph) {
        _graph->noteNodeGeometryChanged(this);
    }
} // NodeGui::resize

void
NodeGui::refreshPositionEnd(double x,
                            double y)
{
    setPos(x, y);
    if (isStateIndicatorSibling()) {
        syncStateIndicatorTransform();
    }
    // A resize leaves the position, and so itemChange(), untouched.
    invalidateGraphNavigator();
    if (_graph) {
        _graph->scheduleLoopBlockRefresh(false);
        if (!_graph->deferNodeStacking(this)) {
            _graph->raiseNodes(std::vector<NodeGui*>(1, this));
        }
    }
    // A project load refreshes every edge once its nodes are restored.
    refreshAttachedEdgesAndLinks(!_graph || !_graph->isLoadingProjectNodes());
}

void
NodeGui::refreshAttachedEdgesAndLinks(bool refreshEdgesNow)
{
    NodePtr node = getNode();
    if (refreshEdgesNow) {
        refreshEdges();
    }
    if (node && refreshEdgesNow) {
        const NodesWList & outputs = node->getGuiOutputs();

        for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
            NodePtr output = it->lock();
            if (output) {
                output->doRefreshEdgesGUI();
            }
        }
    }
    // Knob-link arrows on both ends listen to this signal to re-attach to the node's outline.
    Q_EMIT positionChanged(pos().x(), pos().y());

    // Moving a node can change which member of each of its link groups is nearest to which.
    if (node) {
        NodesList partners;
        node->getKnobLinkedNodes(&partners);
        if (!partners.empty()) {
            scheduleLinkLinesRefresh();
            for (NodesList::const_iterator it = partners.begin(); it != partners.end(); ++it) {
                NodeGuiPtr partnerGui = std::dynamic_pointer_cast<NodeGui>((*it)->getNodeGui());
                if (partnerGui) {
                    partnerGui->scheduleLinkLinesRefresh();
                }
            }
        }
    }
}

void
NodeGui::scheduleLinkLinesRefresh()
{
    if (_linkLinesRefreshPending) {
        return;
    }
    _linkLinesRefreshPending = true;
    QTimer::singleShot(0, this, [this]() {
        _linkLinesRefreshPending = false;
        onKnobsLinksChanged();
    });
}

void
NodeGui::refreshPosition(double x,
                         double y,
                         bool skipMagnet,
                         const QPointF & mouseScenePos)
{
    if (appPTR->getCurrentSettings()->isSnapToNodeEnabled() && !skipMagnet) {
        QSize size = getSize();
        ///handle magnetic grid
        QPointF middlePos(x + size.width() / 2, y + size.height() / 2);


        if ( _magnecEnabled.x() || _magnecEnabled.y() ) {
            if ( _magnecEnabled.x() ) {
                _magnecDistance.rx() += ( x - _magnecStartingPos.x() );
                if ( std::abs( _magnecDistance.x() ) >= TO_DPIX(NATRON_MAGNETIC_GRID_RELEASE_DISTANCE) ) {
                    _magnecEnabled.rx() = 0;
                    _updateDistanceSinceLastMagnec.rx() = 1;
                    _distanceSinceLastMagnec.rx() = 0;
                }
            }
            if ( _magnecEnabled.y() ) {
                _magnecDistance.ry() += ( y - _magnecStartingPos.y() );
                if ( std::abs( _magnecDistance.y() ) >= TO_DPIY(NATRON_MAGNETIC_GRID_RELEASE_DISTANCE) ) {
                    _magnecEnabled.ry() = 0;
                    _updateDistanceSinceLastMagnec.ry() = 1;
                    _distanceSinceLastMagnec.ry() = 0;
                }
            }


            if ( !_magnecEnabled.x() && !_magnecEnabled.y() ) {
                ///When releasing the grip, make sure to follow the mouse
                QPointF newPos = ( mapToParent( mapFromScene(mouseScenePos) ) );
                newPos.rx() -= size.width() / 2;
                newPos.ry() -= size.height() / 2;
                refreshPositionEnd( newPos.x(), newPos.y() );

                return;
            } else if ( _magnecEnabled.x() && !_magnecEnabled.y() ) {
                x = pos().x();
            } else if ( !_magnecEnabled.x() && _magnecEnabled.y() ) {
                y = pos().y();
            } else {
                return;
            }
        }

        bool continueMagnet = true;
        if (_updateDistanceSinceLastMagnec.rx() == 1) {
            _distanceSinceLastMagnec.rx() = x - _magnecStartingPos.x();
            if ( std::abs( _distanceSinceLastMagnec.x() ) > ( TO_DPIX(NATRON_MAGNETIC_GRID_GRIP_TOLERANCE) ) ) {
                _updateDistanceSinceLastMagnec.rx() = 0;
            } else {
                continueMagnet = false;
            }
        }
        if (_updateDistanceSinceLastMagnec.ry() == 1) {
            _distanceSinceLastMagnec.ry() = y - _magnecStartingPos.y();
            if ( std::abs( _distanceSinceLastMagnec.y() ) > ( TO_DPIY(NATRON_MAGNETIC_GRID_GRIP_TOLERANCE) ) ) {
                _updateDistanceSinceLastMagnec.ry() = 0;
            } else {
                continueMagnet = false;
            }
        }


        if ( ( !_magnecEnabled.x() || !_magnecEnabled.y() ) && continueMagnet ) {
            for (InputEdges::iterator it = _inputEdges.begin(); it != _inputEdges.end(); ++it) {
                ///For each input try to find if the magnet should be enabled
                NodeGuiPtr inputSource = (*it)->getSource();
                if (inputSource) {
                    QSize inputSize = inputSource->getSize();
                    QPointF inputScenePos = inputSource->scenePos();
                    QPointF inputPos = inputScenePos + QPointF(inputSize.width() / 2, inputSize.height() / 2);
                    QPointF mapped = mapToParent( mapFromScene(inputPos) );
                    if ( !contains(mapped) ) {
                        if ( !_magnecEnabled.x() && ( ( mapped.x() >= ( middlePos.x() - TO_DPIX(NATRON_MAGNETIC_GRID_GRIP_TOLERANCE) ) ) &&
                                                      ( mapped.x() <= ( middlePos.x() + TO_DPIX(NATRON_MAGNETIC_GRID_GRIP_TOLERANCE) ) ) ) ) {
                            _magnecEnabled.rx() = 1;
                            _magnecDistance.rx() = 0;
                            x = mapped.x() - size.width() / 2;
                            _magnecStartingPos.setX(x);
                        } else if ( !_magnecEnabled.y() && ( ( mapped.y() >= ( middlePos.y() - TO_DPIX(NATRON_MAGNETIC_GRID_GRIP_TOLERANCE) ) ) &&
                                                             ( mapped.y() <= ( middlePos.y() + TO_DPIX(NATRON_MAGNETIC_GRID_GRIP_TOLERANCE) ) ) ) ) {
                            _magnecEnabled.ry() = 1;
                            _magnecDistance.ry() = 0;
                            y = mapped.y() - size.height() / 2;
                            _magnecStartingPos.setY(y);
                        }
                    }
                }
            }

            NodePtr node = getNode();
            if ( node && ( !_magnecEnabled.x() || !_magnecEnabled.y() ) ) {
                ///check now the outputs
                const NodesWList & outputs = node->getGuiOutputs();
                for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
                    NodePtr output = it->lock();
                    if (!output) {
                        continue;
                    }
                    NodeGuiIPtr node_gui_i = output->getNodeGui();
                    if (!node_gui_i) {
                        continue;
                    }
                    NodeGui* node = dynamic_cast<NodeGui*>( node_gui_i.get() );
                    assert(node);
                    if (!node) {
                        return;
                    }
                    QSize outputSize = node->getSize();
                    QPointF nodeScenePos = node->scenePos();
                    QPointF outputPos = nodeScenePos  + QPointF(outputSize.width() / 2, outputSize.height() / 2);
                    QPointF mapped = mapToParent( mapFromScene(outputPos) );
                    if ( !contains(mapped) ) {
                        if ( !_magnecEnabled.x() && ( ( mapped.x() >= ( middlePos.x() - TO_DPIX(NATRON_MAGNETIC_GRID_GRIP_TOLERANCE) ) ) &&
                                                      ( mapped.x() <= ( middlePos.x() + TO_DPIX(NATRON_MAGNETIC_GRID_GRIP_TOLERANCE) ) ) ) ) {
                            _magnecEnabled.rx() = 1;
                            _magnecDistance.rx() = 0;
                            x = mapped.x() - size.width() / 2;
                            _magnecStartingPos.setX(x);
                        } else if ( !_magnecEnabled.y() && ( ( mapped.y() >= ( middlePos.y() - TO_DPIY(NATRON_MAGNETIC_GRID_GRIP_TOLERANCE) ) ) &&
                                                             ( mapped.y() <= ( middlePos.y() + TO_DPIY(NATRON_MAGNETIC_GRID_GRIP_TOLERANCE) ) ) ) ) {
                            _magnecEnabled.ry() = 1;
                            _magnecDistance.ry() = 0;
                            y = mapped.y() - size.height() / 2;
                            _magnecStartingPos.setY(y);
                        }
                    }
                }
            }
        }
    }

    refreshPositionEnd(x, y);
} // refreshPosition

QGraphicsItem*
NodeGui::edgeParent() const
{
    QGraphicsItem* layer = _graph ? _graph->getEdgeLayer() : NULL;

    return layer ? layer : parentItem();
}

void
NodeGui::setStackingSerial(std::uint64_t serial)
{
    if (serial == _stackingSerial) {
        return;
    }
    _stackingSerial = serial;
    setZValue(getBaseDepth() + NodeGraphStacking::offsetOf(serial));
}

void
NodeGui::changePosition(double dx,
                        double dy)
{
    QPointF p = pos();

    refreshPosition(p.x() + dx, p.y() + dy, true);
}

void
NodeGui::refreshDashedStateOfEdges()
{
    NodePtr node = getNode();

    ViewerInstance* viewer = node ? node->isEffectViewer() : NULL;

    if (viewer) {
        int activeInputs[2];
        viewer->getActiveInputs(activeInputs[0], activeInputs[1]);

        int nbInputsConnected = 0;

        for (U32 i = 0; i < _inputEdges.size(); ++i) {
            if ( ( (int)i == activeInputs[0] ) || ( (int)i == activeInputs[1] ) ) {
                _inputEdges[i]->setDashed(false);
            } else {
                _inputEdges[i]->setDashed(true);
            }
            if ( _inputEdges[i]->getSource() ) {
                ++nbInputsConnected;
            }
        }
        if ( (nbInputsConnected == 0) && !_inputEdges.empty() ) {
            if (_inputEdges[0]) {
                _inputEdges[0]->setDashed(false);
            }
        }
    }
}

void
NodeGui::refreshEdges()
{
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    const std::vector<NodeWPtr> & nodeInputs = node->getGuiInputs();

    if ( _inputEdges.size() != nodeInputs.size() ) {
        return;
    }

    for (U32 i = 0; i < _inputEdges.size(); ++i) {
        assert( i < nodeInputs.size() );
        assert(_inputEdges[i]);

        NodePtr input = nodeInputs[i].lock();
        if (input) {
            NodeGuiIPtr nodeInputGui_i = input->getNodeGui();
            if (!nodeInputGui_i) {
                continue;
            }
            NodeGuiPtr node = std::dynamic_pointer_cast<NodeGui>(nodeInputGui_i);
            if (_inputEdges[i]->getSource() != node) {
                _inputEdges[i]->setSource(node);
            } else {
                _inputEdges[i]->initLine();
            }
        } else {
            _inputEdges[i]->initLine();
        }
    }
    if (_outputEdge) {
        _outputEdge->initLine();
    }
}

void
NodeGui::onDataKindChanged()
{
    refreshEdgesDataKindPen(false);
}

void
NodeGui::refreshEdgesDataKindPen(bool force)
{
    if (_graph && _graph->deferNodeRefresh(this, force ? NodeGraph::eDeferredRefreshDataKindPenForced : NodeGraph::eDeferredRefreshDataKindPen)) {
        return;
    }
    refreshEdgesDataKindPenNow(force);
}

void
NodeGui::refreshEdgesDataKindPenNow(bool force)
{
    for (InputEdges::const_iterator it = _inputEdges.begin(); it != _inputEdges.end(); ++it) {
        if (*it) {
            (*it)->refreshDataKindPenNow(force);
        }
    }
    if (_outputEdge) {
        _outputEdge->refreshDataKindPenNow(force);
    }
}

void
NodeGui::refreshEdgesPipeStyle()
{
    for (InputEdges::const_iterator it = _inputEdges.begin(); it != _inputEdges.end(); ++it) {
        if (*it) {
            (*it)->refreshPipeWidth();
            (*it)->initLine();
        }
    }
    if (_outputEdge) {
        _outputEdge->refreshPipeWidth();
        _outputEdge->initLine();
    }
    refreshOutputEdgeVisibility();
}

void
NodeGui::refreshKnobLinks()
{
    for (LinkLines::iterator it = _linkLines.begin(); it != _linkLines.end(); ++it) {
        it->arrow->refreshPosition();
    }
}

void
NodeGui::markInputNull(Edge* e)
{
    for (U32 i = 0; i < _inputEdges.size(); ++i) {
        if (_inputEdges[i] == e) {
            _inputEdges[i] = 0;
        }
    }
}

void
NodeGui::updatePreviewImage(double time)
{
    NodePtr node = getNode();

    if ( isVisible() && node && node->isPreviewEnabled() && node->isActivated() && node->getApp()->getProject()->isAutoPreviewEnabled() ) {
        if ( (node->getScriptName().find(NATRON_FILE_DIALOG_PREVIEW_READER_NAME) != std::string::npos) ||
             ( node->getScriptName().find(NATRON_FILE_DIALOG_PREVIEW_VIEWER_NAME) != std::string::npos) ) {
            return;
        }

        ensurePreviewCreated();

        NodeGuiPtr thisShared = shared_from_this();
        assert(thisShared);
        appPTR->appendTaskToPreviewThread(thisShared, time);
    }
}

void
NodeGui::forceComputePreview(double time)
{
    NodePtr node = getNode();

    if ( !node || !node->isActivated() ) {
        return;
    }
    if ( isVisible() && node->isPreviewEnabled() && !node->getApp()->getProject()->isLoadingProject() ) {
        if ( (node->getScriptName().find(NATRON_FILE_DIALOG_PREVIEW_READER_NAME) != std::string::npos) ||
             ( node->getScriptName().find(NATRON_FILE_DIALOG_PREVIEW_VIEWER_NAME) != std::string::npos) ) {
            return;
        }

        ensurePreviewCreated();
        NodeGuiPtr thisShared = shared_from_this();
        assert(thisShared);
        appPTR->appendTaskToPreviewThread(thisShared, time);
    }
}

void
NodeGui::onPreviewImageComputed()
{
    assert( QThread::currentThread() == qApp->thread() );
    assert(_previewPixmap);
    bool becameVisible = false;
    if ( !_previewPixmap->isVisible() ) {
        _previewPixmap->setVisible(true);
        becameVisible = true;
    }

    {
        QMutexLocker k(&_previewDataMutex);
        QImage img(reinterpret_cast<const uchar*>( &_previewData.front() ), _previewW, _previewH, QImage::Format_ARGB32_Premultiplied);
        QPixmap pix = QPixmap::fromImage(img);
        _previewPixmap->setPixmap(pix);
    }
    const QPointF topLeft = mapFromParent( pos() );
    int width, height;
    {
        QMutexLocker k(&_mtSafeSizeMutex);
        height = _mtSafeHeight;
        width = _mtSafeWidth;
    }
    if (becameVisible) {
        // The node was last sized without the preview, so a wrapped label may need more height.
        resize(width, height);
    } else {
        QRectF bbox(topLeft.x(), topLeft.y(), width, height);
        refreshPreviewAndLabelPosition(bbox);
    }
    if (_graph) {
        _graph->noteNodeGeometryChanged(this);
    }
}

void
NodeGui::copyPreviewImageBuffer(const std::vector<unsigned int>& data,
                                int width,
                                int height)
{
    {
        QMutexLocker k(&_previewDataMutex);
        _previewData = data;
        _previewW = width;
        _previewH = height;
    }
    Q_EMIT previewImageComputed();
}

bool
NodeGui::getOverlayColor(double* r,
                         double* g,
                         double* b) const
{
    if ( !getSettingPanel() ) {
        NodePtr node = getNode();
        if (!node || !node->hasOverlayColor()) {
            return false;
        }
        node->getStoredOverlayColor(r, g, b);

        return true;
    }
    if (_overlayLocked) {
        *r = 0.5;
        *g = 0.5;
        *b = 0.5;

        return true;
    }
    if ( !getSettingPanel()->hasOverlayColor() ) {
        return false;
    }
    QColor c = getSettingPanel()->getOverlayColor();
    *r = c.redF();
    *g = c.greenF();
    *b = c.blueF();

    return true;
}

void
NodeGui::setConnectorLayout(std::unique_ptr<ConnectorLayout> layout)
{
    assert(layout);
    _connectorLayout = std::move(layout);
}

QColor
NodeGui::getNameBackgroundColor() const
{
    if (!placesNameBesideBody()) {
        return getDrawnBodyColor();
    }
    double r, g, b;
    appPTR->getCurrentSettings()->getBaseColor(&r, &g, &b);

    return QColor(Color::floatToInt<256>(r), Color::floatToInt<256>(g), Color::floatToInt<256>(b));
}

bool
NodeGui::usesRadialLayout() const
{
    return dynamic_cast<const RadialLayout*>(_connectorLayout.get()) != 0;
}

bool
NodeGui::unfoldsInputs() const
{
    return usesRadialLayout() && RadialLayout::unfoldsInputs(getNode());
}

void
NodeGui::initializeInputsForInspector()
{
    NodePtr node = getNode();

    assert(node);
    if (!node) {
        return;
    }
    _connectorLayout->layoutInputs();

    refreshEdgesVisility();
}

void
NodeGui::initializeInputs()
{
    ///Also refresh the output position
    if (_outputEdge) {
        _outputEdge->initLine();
    }

    NodePtr node = getNode();

    ///The actual numbers of inputs of the internal node
    const std::vector<NodeWPtr>& inputs = node->getGuiInputs();

    // Newest first, for the reason given in destroyGui().
    for (InputEdges::reverse_iterator it = _inputEdges.rbegin(); it != _inputEdges.rend(); ++it) {
        delete *it;
    }
    _inputEdges.clear();

    _connectorLayout->resetInputs(inputs.size());

    ///Make new edge for all non existing inputs
    NodeGuiPtr thisShared = shared_from_this();
    for (U32 i = 0; i < inputs.size(); ++i) {
        Edge* edge = new Edge(i, thisShared, edgeParent());
        edge->setUseSelected(getIsSelected() && nodeShape().selectionColorsEdges);
        if ( ( node && node->getEffectInstance()->isInputRotoBrush(i) ) || !isVisible() ) {
            edge->setActive(false);
            edge->hide();
        }

        NodePtr input = inputs[i].lock();
        if (input) {
            NodeGuiIPtr gui_i = input->getNodeGui();
            // The input node can exist before its own GUI does (nodes created or restored out
            // of order). Leave this freshly made edge sourceless rather than asserting; the late
            // GUI's own creation path (GuiAppInstance::createNodeGui) repairs it once it appears.
            if (gui_i) {
                NodeGuiPtr gui = std::dynamic_pointer_cast<NodeGui>(gui_i);
                if (gui) {
                    edge->setSource(gui);
                }
            }
        }
        _inputEdges.push_back(edge);
    }


    refreshDashedStateOfEdges();

    if (unfoldsInputs()) {
        initializeInputsForInspector();
    } else {
        _connectorLayout->layoutInputs();
    }
} // initializeInputs

bool
NodeGui::contains(const QPointF &point) const
{
    return outlineBody().contains(outlineBoundingRect(), point, 5.);
}

bool
NodeGui::intersects(const QRectF & rect) const
{
    QRectF mapped = mapRectFromScene(rect);

    return withMessageCaption(boundingRect()).intersects(mapped);
}

QPainterPath
NodeGui::shape() const
{
    return _boundingBox->shape();
}

QRectF
NodeGui::boundingRect() const
{
    QTransform t;
    QRectF bbox = _boundingBox->boundingRect();

    QPointF center = bbox.center();

    t.translate( center.x(), center.y() );
    t.scale( scale(), scale() );
    t.translate( -center.x(), -center.y() );

    return t.mapRect(bbox);
}

QRectF
NodeGui::bodyRect() const
{
    return _boundingBox->rect();
}

QRectF
NodeGui::outlineBoundingRect() const
{
    if (!isUserColorBorderShown()) {
        return boundingRect();
    }

    QTransform t;
    QRectF bbox = _userColorBorder->rect();

    QPointF center = bbox.center();

    t.translate(center.x(), center.y());
    t.scale(scale(), scale());
    t.translate(-center.x(), -center.y());

    return t.mapRect(bbox);
}

void
NodeGui::refreshLinkOutputsVisility()
{
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    const NodesWList& outputs = node->getGuiOutputs();
    for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
        NodePtr output = it->lock();
        NodeGuiPtr outputGui = output ? std::dynamic_pointer_cast<NodeGui>(output->getNodeGui()) : NodeGuiPtr();
        if (!outputGui) {
            continue;
        }
        const std::string pluginID = output->getPluginID();
        if (pluginID == PLUGINID_NATRON_LINK || pluginID == PLUGINID_NATRON_LOCALLINK) {
            outputGui->refreshEdgesVisility();
        }
    }
}

std::vector<bool>
NodeGui::computeEdgesVisibility(bool asIfSelected) const
{
    std::vector<bool> edgesVisibility( _inputEdges.size() );

    for (std::size_t i = 0; i < _inputEdges.size(); ++i) {
        edgesVisibility[i] = _inputEdges[i]->computeVisibility(asIfSelected);
    }

    NodePtr node = getNode();
    if (unfoldsInputs()) {
        bool isViewer = node->isEffectViewer() != 0;
        int maxInitiallyOnTopVisibleInputs = isViewer ? 1 : 2;
        bool inputAsideDisplayed = false;

        /*
         * If optional inputs are displayed, only show one input on th left side of the node
         */
        const EffectInstancePtr effect = node->getEffectInstance();
        std::vector<int> sideInputs;
        for (int i = 0; i < (int)_inputEdges.size(); ++i) {
            if (effect->isInputFirstOnSide(i)) {
                sideInputs.push_back(i);
            }
        }
        for (int i = maxInitiallyOnTopVisibleInputs; i < (int)_inputEdges.size(); ++i) {
            if (!effect->isInputFirstOnSide(i)) {
                sideInputs.push_back(i);
            }
        }
        for (int i : sideInputs) {
            if ( !edgesVisibility[i] || _inputEdges[i]->isMask() ) {
                continue;
            }
            if (!inputAsideDisplayed) {
                if ( !_inputEdges[i]->getSource() ) {
                    inputAsideDisplayed = true;
                }
            } else {
                if ( !_inputEdges[i]->getSource() ) {
                    edgesVisibility[i] = false;
                }
            }
        }
    }

    return edgesVisibility;
}

void
NodeGui::refreshEdgesVisility()
{
    const std::vector<bool> edgesVisibility = computeEdgesVisibility(false);
    bool hasChanged = false;
    for (std::size_t i = 0; i < _inputEdges.size(); ++i) {
        if (_inputEdges[i]->isVisible() != edgesVisibility[i]) {
            _inputEdges[i]->setVisible(edgesVisibility[i]);
            hasChanged = true;
        }
        _inputEdges[i]->refreshLinkPenData();
    }
    if (hasChanged) {
        update();
    }
}

QRectF
NodeGui::boundingRectWithEdges() const
{
    QRectF ret = sceneFootprint();

    for (InputEdges::const_iterator it = _inputEdges.begin(); it != _inputEdges.end(); ++it) {
        if ( !(*it)->hasSource() ) {
            ret = ret.united( (*it)->mapToScene( (*it)->boundingRect() ).boundingRect() );
        }
    }

    return ret;
}

bool
NodeGui::isNearby(QPointF &point)
{
    QPointF p = mapFromScene(point);
    QRectF bbox = outlineBoundingRect();
    QRectF r( bbox.x() - TO_DPIX(NATRON_EDGE_DROP_TOLERANCE), bbox.y() - TO_DPIY(NATRON_EDGE_DROP_TOLERANCE),
              bbox.width() + TO_DPIX(NATRON_EDGE_DROP_TOLERANCE), bbox.height() + TO_DPIY(NATRON_EDGE_DROP_TOLERANCE) );

    return r.contains(p);
}

Edge*
NodeGui::firstAvailableEdge()
{
    for (U32 i = 0; i < _inputEdges.size(); ++i) {
        Edge* a = _inputEdges[i];
        if ( !a->hasSource() ) {
            NodePtr node;
            if ( node && node->getEffectInstance()->isInputOptional(i) ) {
                continue;
            }
        }

        return a;
    }

    return NULL;
}

void
NodeGui::applyBrush(const QBrush & brush)
{
    _boundingBox->setBrush(brush);
    const NodeShape::OutlineEnum outline = nodeShape().outline;
    if (outline != NodeShape::eOutlineDefault) {
        _boundingBox->setPen(tileOutlinePen(brush.color(), outline == NodeShape::eOutlineTintDotted));
    }
    if (_nameFrame) {
        _nameFrame->setBrush(brush);
    }
    if (_resizeHandle) {
        _resizeHandle->setBrush(brush);
    }
}

NodeShape
NodeGui::buildNodeShape() const
{
    return classicItemShape(getNode()).withIconPlacement(_iconPlacement);
}

int
NodeGui::iconPlacementPreference() const
{
    const NodePtr node = getNode();

    return (node && classicItemShape(node).isShaped()) ? (int)appPTR->getCurrentSettings()->getShapedNodeIconPlacement() : -1;
}

NodeShape::IconPlacementEnum
NodeGui::iconPlacementFromSettings() const
{
    const NodePtr node = getNode();
    if (!node || !classicItemShape(node).isShaped()) {
        return NodeShape::eIconPlacementNone;
    }
    const SettingsPtr settings = appPTR->getCurrentSettings();
    // Without an icon to show, a centred placement would leave the body empty and the label outside.
    // Like the icon of every other node, whether icons show at all is read once, when the item is built.
    const Plugin* plugin = node->getPlugin();
    if (!plugin || plugin->getIconFilePath().isEmpty() || !settings->isPluginIconActivatedOnNodeGraph()) {
        return NodeShape::eIconPlacementNone;
    }
    switch (settings->getShapedNodeIconPlacement()) {
    case Settings::eShapedNodeIconPlacementCentred:
        return NodeShape::eIconPlacementCentred;
    case Settings::eShapedNodeIconPlacementBeside:
        return NodeShape::eIconPlacementBeside;
    case Settings::eShapedNodeIconPlacementNone:
    default:
        return NodeShape::eIconPlacementNone;
    }
}

bool
NodeGui::isIconPlacementStale() const
{
    return _iconPlacementPreference != iconPlacementPreference();
}

bool
NodeGui::hasFramedName() const
{
    return nodeShape().labelPlacement == NodeShape::eLabelFramedHeader;
}

bool
NodeGui::placesNameBesideBody() const
{
    return nodeShape().labelPlacement == NodeShape::eLabelBeside;
}

bool
NodeGui::drawsUserColorAsBody() const
{
    return nodeShape().userColor == NodeShape::eUserColorFillsBody;
}

bool
NodeGui::colorIsBody() const
{
    return nodeShape().userColor == NodeShape::eUserColorIsBodyColor;
}

QColor
NodeGui::getDrawnBodyColor() const
{
    QMutexLocker k(&_currentColorMutex);

    return (_hasUserColor && drawsUserColorAsBody()) ? _userColor : _currentColor;
}

void
NodeGui::refreshCurrentBrush()
{
    QColor drawnBodyColor = getDrawnBodyColor();
    applyBrush(drawnBodyColor);
    invalidateGraphNavigator();
    refreshUserColorBorder();
    refreshNameItemTextColor();
    refreshPluginIconBackground();
    refreshExtraLabelColor();
    if (_graph) {
        _graph->noteNodeGeometryChanged(this);
    }
}

void
NodeGui::refreshNameItemTextColor()
{
    // A font colour the user picked in the label editor always wins over body contrast.
    if (!_nameItem || _nameItemHasUserFontColor) {
        return;
    }
    _nameItem->setDefaultTextColor(ThemedIcon::contrastingLineColor(getNameBackgroundColor()));
}

void
NodeGui::refreshPluginIconBackground()
{
    if (!_pluginIcon) {
        return;
    }
    if (_pluginIconFrame) {
        _pluginIcon->setSvgBackground(_pluginIconFrame->brush().color());
    } else if (nodeShape().iconArea == NodeShape::eIconAreaPluginBeside) {
        // A label beside the body picks its colour over the theme base, so the icon beside it does too.
        _pluginIcon->setSvgBackground(ThemedIcon::themeBaseColor());
    } else {
        _pluginIcon->setSvgBackground(getDrawnBodyColor());
    }
}

bool
NodeGui::isUserColorBorderShown() const
{
    if (!_userColorBorder || drawsUserColorAsBody()) {
        return false;
    }
    QMutexLocker k(&_currentColorMutex);

    return _hasUserColor;
}

void
NodeGui::refreshUserColorBorder()
{
    if (!_userColorBorder || drawsUserColorAsBody()) {
        return;
    }
    // Compared via the ring's own rect: _hasUserColor has already changed by the time this runs,
    // so outlineBoundingRect() cannot tell what the edges were last attached to.
    const QRectF ringBefore = _userColorBorder->rect();
    if (!isUserColorBorderShown()) {
        _userColorBorder->clearInsetBorder();
    } else {
        QColor body, user;
        {
            QMutexLocker k(&_currentColorMutex);
            body = _currentColor;
            user = _userColor;
        }
        _userColorBorder->setInsetBorder(userBorderColorAgainstBody(user, body), TO_DPIX(NATRON_USER_COLOR_BORDER_WIDTH));
    }
    refreshUserColorBorderGeometry();
    if (_userColorBorder->rect() != ringBefore) {
        refreshAttachedEdgesAndLinks();
    }
    if (_graph) {
        _graph->noteNodeGeometryChanged(this);
    }
}

void
NodeGui::placeTileGlyph(const QRectF& bbox)
{
    if (!_tileGlyph) {
        return;
    }
    QPointF center;
    double radius;
    nodeShape().glyphDisc(bbox, &center, &radius);
    _tileGlyph->setDisc(center, radius);
}

NodeShape::Body
NodeGui::outlineBody() const
{
    return nodeShape().body.scaled(scale());
}

void
NodeGui::refreshUserColorBorderGeometry()
{
    if (!_userColorBorder || !_stateIndicator || !_boundingBox) {
        return;
    }
    const QRectF bbox = _boundingBox->rect();
    const double borderWidth = isUserColorBorderShown() ? (double)TO_DPIX(NATRON_USER_COLOR_BORDER_WIDTH) : 0.;

    // The border's outer edge sits on _userColorBorder's own rect (NodeGraphRectItem::setInsetBorder
    // strokes inward from it), so growing that rect by the border's width, rather than the body's
    // rect, moves the whole ring outside the footprint instead of eating into it.
    _userColorBorder->setGrownRect(bbox, borderWidth);

    // The selection halo grows by the same amount so it keeps sitting outside the border instead
    // of the two overlapping.
    const double indicatorOffset = (double)TO_DPIX(NATRON_STATE_INDICATOR_OFFSET) + borderWidth;
    _stateIndicator->setGrownRect(bbox, indicatorOffset);
    refreshRemoteUsersGeometry();
}

void
NodeGui::setRemoteUsers(const LiveSessionUserMarks& users)
{
    if (users == _remoteUsers) {
        return;
    }
    _remoteUsers = users;
    while (_remoteUserOutlines.size() > users.size()) {
        delete _remoteUserOutlines.back();
        _remoteUserOutlines.pop_back();
        delete _remoteUserTags.back();
        _remoteUserTags.pop_back();
    }
    const double depth = zValue();
    while (_remoteUserOutlines.size() < users.size()) {
        QGraphicsRectItem* outline = new QGraphicsRectItem(this);
        outline->setBrush(Qt::NoBrush);
        outline->setZValue(depth + 1.6);
        outline->setAcceptedMouseButtons(Qt::NoButton);
        _remoteUserOutlines.push_back(outline);
        QGraphicsSimpleTextItem* tag = new QGraphicsSimpleTextItem(this);
        tag->setZValue(depth + 1.6);
        tag->setAcceptedMouseButtons(Qt::NoButton);
        _remoteUserTags.push_back(tag);
    }
    for (std::size_t i = 0; i < users.size(); ++i) {
        QPen pen(users[i].colour, TO_DPIX(NATRON_REMOTE_USER_OUTLINE_WIDTH));
        pen.setJoinStyle(Qt::MiterJoin);
        _remoteUserOutlines[i]->setPen(pen);
        _remoteUserOutlines[i]->setToolTip(users[i].name);
        _remoteUserTags[i]->setText(users[i].name);
        _remoteUserTags[i]->setBrush(users[i].colour);
        _remoteUserTags[i]->setToolTip(users[i].name);
    }
    refreshRemoteUsersGeometry();
}

void
NodeGui::refreshRemoteUsersGeometry()
{
    if (_remoteUserOutlines.empty() || !_stateIndicator) {
        return;
    }
    const QRectF halo = _stateIndicator->rect();
    const double width = (double)TO_DPIX(NATRON_REMOTE_USER_OUTLINE_WIDTH);
    const double outermost = width * double(_remoteUserOutlines.size());
    double tagTop = halo.top() - outermost;
    for (std::size_t i = 0; i < _remoteUserOutlines.size(); ++i) {
        // Each ring sits just outside the previous one, so that every user stays visible.
        const double grow = width * (0.5 + double(i));
        _remoteUserOutlines[i]->setRect(halo.adjusted(-grow, -grow, grow, grow));
        tagTop -= _remoteUserTags[i]->boundingRect().height();
        _remoteUserTags[i]->setPos(halo.left(), tagTop);
    }
}

void
NodeGui::refreshMessageGeometry(const QRectF& bbox)
{
    if (!_messageBadge || !_messageBorder || !_messageCaption) {
        return;
    }
    const double half = TO_DPIX(NATRON_MESSAGE_BORDER_WIDTH) / 2.;
    _messageBorder->setGrownRect(bbox, -half);

    _messageBadge->setCenter(badgeCenter(eNodeBadgeMessage, bbox));

    if (_messageCaptionLine.isEmpty()) {
        _messageCaption->setText(QString());

        return;
    }
    const QFontMetricsF metrics(_messageCaption->font());
    const bool besideBody = placesNameBesideBody() && _nameItem;
    const double maxWidth = besideBody ? std::max(2. * bbox.width(), (double)TO_DPIX(NODE_MAX_WIDTH)) : 2. * bbox.width();
    const QString elided = metrics.elidedText(_messageCaptionLine, Qt::ElideRight, maxWidth);
    if (_messageCaption->text() != elided) {
        _messageCaption->setText(elided);
    }
    if (besideBody) {
        // Lined up with the name's text rather than its item, which starts at the document margin.
        const QRectF name = _nameItem->mapRectToParent(_nameItem->boundingRect());
        const double margin = _nameItem->document()->documentMargin();
        _messageCaption->setPos(name.left() + margin, std::max(name.bottom() - margin, bbox.bottom()) + TO_DPIY(NATRON_MESSAGE_CAPTION_GAP));

        return;
    }
    const double textWidth = _messageCaption->boundingRect().width();
    _messageCaption->setPos(bbox.center().x() - textWidth / 2., bbox.bottom() + TO_DPIY(NATRON_MESSAGE_CAPTION_GAP));
}

double
NodeGui::badgeDiameter(NodeBadgeEnum badge)
{
    switch (badge) {
    case eNodeBadgeMessage:
        return TO_DPIX(NATRON_MESSAGE_BADGE_DIAMETER);
    case eNodeBadgeLinkedNode:
    case eNodeBadgeTemplate:
    case eNodeBadgeMergeConflict:
    case eNodeBadgeChangeMarker:
    case eNodeBadgeAnchorTarget:
        return TO_DPIX(NATRON_LINK_BADGE_DIAMETER);
    case eNodeBadgeForcedFallback:
        return placementBadgeDiameter();
    case eNodeBadgeStreamIssues:
    case eNodeBadgeExpression:
    case eNodeBadgeAvailableViews:
    case eNodeBadgePassThrough:
    default:
        // Letter badges take a whole number of pixels.
        return (int)TO_DPIX(NATRON_ELLIPSE_WARN_DIAMETER);
    }
}

QPointF
NodeGui::badgeCenter(NodeBadgeEnum badge,
                     const QRectF& bbox) const
{
    if (nodeShape().badgeLayout == NodeShape::eBadgesPackedLeft) {
        // Outwards from the middle of the left edge; a hidden badge takes no room.
        const double centreY = std::floor(bbox.center().y());
        const double gap = TO_DPIX(kPackedBadgeGap);
        double centreX = std::floor(bbox.left());
        bool nearest = true;

        for (NodeBadgeEnum candidate : kPackedBadgeOrder) {
            if ((candidate != badge) && !isBadgeShown(candidate)) {
                continue;
            }
            const double radius = badgeDiameter(candidate) / 2.;
            if (!nearest) {
                // Whole pixels, as letter badges are laid out on them.
                centreX = std::floor(centreX - gap - radius);
            }
            if (candidate == badge) {
                return QPointF(centreX, centreY);
            }
            nearest = false;
            // From here on the outer edge of the badges placed so far.
            centreX -= radius;
        }
    }

    const int iconWidth = getPluginIconWidth();
    const int width = (int)bbox.width();
    const int midNodeX = (int)(bbox.left() + iconWidth + (width - iconWidth) / 2);
    const NodeShape::Body& body = nodeShape().body;
    // A path body leaves the rect's corners empty: corner badges sit where the outline heads for them.
    auto corner = [&body, &bbox](const QPointF& rectCorner) {
        return (body.kind() == NodeShape::eBodyPath) ? body.exit(bbox, bbox.center(), rectCorner) : rectCorner;
    };

    switch (badge) {
    case eNodeBadgeMessage: {
        // One expression badge's width in from the corner, so the two stay side by side.
        const double expressionRadius = TO_DPIX(NATRON_ELLIPSE_WARN_DIAMETER) / 2.;
        const QPointF topRight = corner(bbox.topRight());

        return QPointF(topRight.x() - expressionRadius - badgeDiameter(eNodeBadgeMessage) / 2., topRight.y());
    }
    case eNodeBadgeStreamIssues:
        return QPointF(midNodeX, 0);
    case eNodeBadgeExpression:
        return corner(bbox.topRight());
    case eNodeBadgeAvailableViews:
        return corner(bbox.topLeft());
    case eNodeBadgeLinkedNode:
        return corner(bbox.bottomLeft());
    case eNodeBadgePassThrough:
        return corner(bbox.bottomRight());
    case eNodeBadgeMergeConflict:
    case eNodeBadgeChangeMarker:
        return mergeConflictBadgeCenter(corner(bbox.topRight()));
    case eNodeBadgeForcedFallback:
        return placementBadgeCenter(bbox, placementBadgeDiameter(), 0);
    case eNodeBadgeAnchorTarget: {
        // Beside the views badge on the top edge, mirroring the merge conflict badge: input pipes
        // meet an edge's middle in either flow direction, so the corners' neighbourhood stays free.
        const QPointF topLeft = corner(bbox.topLeft());

        return QPointF(2. * topLeft.x() - mergeConflictBadgeCenter(topLeft).x(), topLeft.y());
    }
    case eNodeBadgeTemplate:
    default:
        return QPointF(midNodeX, bbox.bottom());
    }
}

NodeGuiIndicator*
NodeGui::badgeIndicator(NodeBadgeEnum badge) const
{
    switch (badge) {
    case eNodeBadgeStreamIssues:
        return _streamIssuesWarning.get();
    case eNodeBadgeExpression:
        return _expressionIndicator.get();
    case eNodeBadgeAvailableViews:
        return _availableViewsIndicator.get();
    case eNodeBadgeLinkedNode:
        return _linkedNodeIndicator.get();
    case eNodeBadgePassThrough:
        return _passThroughIndicator.get();
    case eNodeBadgeTemplate:
        return _templateIndicator.get();
    case eNodeBadgeMergeConflict:
        return _mergeConflictIndicator.get();
    case eNodeBadgeChangeMarker:
        return _changeMarkerIndicator.get();
    case eNodeBadgeForcedFallback:
        return _forcedFallbackBadge.get();
    case eNodeBadgeAnchorTarget:
        return _anchorTargetIndicator.get();
    case eNodeBadgeMessage:
    default:
        return NULL;
    }
}

bool
NodeGui::isBadgeShown(NodeBadgeEnum badge) const
{
    if (badge == eNodeBadgeMessage) {
        return _messageBadge && _messageBadge->isVisibleTo(this);
    }
    const NodeGuiIndicator* indicator = badgeIndicator(badge);

    return indicator && indicator->isActive();
}

void
NodeGui::placeIndicators(const QRectF& bbox,
                         bool shownOnly)
{
    static const NodeBadgeEnum badges[] = {
        eNodeBadgeStreamIssues,
        eNodeBadgeExpression,
        eNodeBadgeAvailableViews,
        eNodeBadgeLinkedNode,
        eNodeBadgePassThrough,
        eNodeBadgeTemplate,
        eNodeBadgeMergeConflict,
        eNodeBadgeChangeMarker,
        eNodeBadgeForcedFallback,
        eNodeBadgeAnchorTarget,
    };
    for (NodeBadgeEnum badge : badges) {
        NodeGuiIndicator* indicator = badgeIndicator(badge);
        if (indicator && (!shownOnly || indicator->isActive())) {
            indicator->refreshPosition(badgeCenter(badge, bbox));
        }
    }
}

void
NodeGui::setIndicatorActive(NodeBadgeEnum badge,
                            bool active)
{
    NodeGuiIndicator* indicator = badgeIndicator(badge);
    if (!indicator || (indicator->isActive() == active)) {
        return;
    }
    indicator->setActive(active);
    onShownBadgesChanged();
}

void
NodeGui::onShownBadgesChanged()
{
    // Badges on the body's edges each keep their own spot; packed ones move as others come and go.
    if (nodeShape().badgeLayout != NodeShape::eBadgesPackedLeft) {
        return;
    }
    // Not resize(): the body and its pipes stay as they are, and it would raise the node.
    placeIndicators(bodyRect(), true);
    if (_graph) {
        // The badges reach outside the body, so the area the graph finds this node in changes.
        _graph->noteNodeGeometryChanged(this);
    }
}

double
NodeGui::getNameFontPointSize() const
{
    if (!_nameItem) {
        return -1.;
    }
    const QFont font = _nameItem->font();
    const double fontHeight = QFontMetricsF(font).height();
    QTextDocument* doc = _nameItem->document();
    // Markup in the HTML can resize the text away from the item's font, so the size is read off
    // the laid-out first line rather than the font.
    doc->documentLayout()->documentSize();
    for (QTextBlock block = doc->begin(); block.isValid(); block = block.next()) {
        const QTextLayout* layout = block.layout();
        if (block.text().trimmed().isEmpty() || !layout || (layout->lineCount() == 0) || (fontHeight <= 0.)) {
            continue;
        }

        return font.pointSizeF() * layout->lineAt(0).height() / fontHeight;
    }

    return font.pointSizeF();
}

std::vector<NodeGui::DecorationRect>
NodeGui::getDecorationSceneRects() const
{
    std::vector<DecorationRect> rects;
    const std::pair<const char*, const NodeGuiIndicatorPtr*> indicators[] = {
        { "badge:streamIssues", &_streamIssuesWarning },
        { "badge:expression", &_expressionIndicator },
        { "badge:availableViews", &_availableViewsIndicator },
        { "badge:linkedNode", &_linkedNodeIndicator },
        { "badge:passThrough", &_passThroughIndicator },
        { "badge:template", &_templateIndicator },
        { "badge:mergeConflict", &_mergeConflictIndicator },
        { "badge:changeMarker", &_changeMarkerIndicator },
        { "badge:forcedFallback", &_forcedFallbackBadge },
        { "badge:anchorTarget", &_anchorTargetIndicator },
    };
    for (const auto& indicator : indicators) {
        const NodeGuiIndicatorPtr& badge = *indicator.second;
        if (badge && _indicatorLayer) {
            rects.push_back(DecorationRect { QString::fromUtf8(indicator.first), badge->isActive(), _indicatorLayer->mapRectToScene(badge->rect()) });
        }
    }
    if (_messageBadge) {
        rects.push_back(DecorationRect { QString::fromUtf8("badge:message"), _messageBadge->isVisible(), _messageBadge->mapRectToScene(_messageBadge->shape().boundingRect()) });
    }
    const std::pair<const char*, const QGraphicsPixmapItem*> icons[] = {
        { "icon:plugin", _pluginIcon },
        { "icon:preset", _presetIcon },
    };
    for (const auto& icon : icons) {
        if (icon.second) {
            rects.push_back(DecorationRect { QString::fromUtf8(icon.first), icon.second->isVisible(), icon.second->mapRectToScene(icon.second->boundingRect()) });
        }
    }

    return rects;
}

namespace {

NodesList
forcedFallbackNodes(const NodePtr& node)
{
    NodesList nodes;
    NodeGroup* group = node ? node->isEffectGroup() : NULL;

    if (group) {
        group->getNodes_recursive(nodes, true);
    }

    return nodes;
}

QString
labelledFallbackText(const NodePtr& node)
{
    const std::string text = node->getForcedGpuFallbackText();

    if (text.empty()) {
        return QString();
    }

    return QString::fromUtf8(node->getLabel().c_str()) + QString::fromUtf8(": ") + QString::fromUtf8(text.c_str());
}

} // namespace

QString
NodeGui::forcedFallbackBadgeText(const NodePtr& node)
{
    if (!node) {
        return QString();
    }
    const std::string own = node->getForcedGpuFallbackText();
    if (!own.empty()) {
        return QString::fromUtf8(own.c_str());
    }
    const NodesList descendants = forcedFallbackNodes(node);
    for (NodesList::const_iterator it = descendants.begin(); it != descendants.end(); ++it) {
        const QString text = labelledFallbackText(*it);
        if (!text.isEmpty()) {
            return text;
        }
    }

    return QString();
}

QString
NodeGui::forcedFallbackBadgeToolTip(const NodePtr& node)
{
    if (!node) {
        return QString();
    }
    QStringList lines;
    const std::string own = node->getForcedGpuFallbackText();
    if (!own.empty()) {
        lines.push_back(QString::fromUtf8(own.c_str()));
    }
    const NodesList descendants = forcedFallbackNodes(node);
    for (NodesList::const_iterator it = descendants.begin(); it != descendants.end(); ++it) {
        const QString text = labelledFallbackText(*it);
        if (!text.isEmpty()) {
            lines.push_back(text);
        }
    }

    return lines.join(QLatin1Char('\n'));
}

namespace {
// The badge is not a scene item of its own that a script could find, so the graph view lists the visible badges.
void
publishForcedFallbackBadge(NodeGraph* graph,
                           const QString& scriptName,
                           const QString& text)
{
    if (!graph) {
        return;
    }
    const QString prefix = scriptName + QLatin1Char('=');
    QStringList entries = graph->property("forcedFallbackBadges").toStringList();
    for (int i = entries.size() - 1; i >= 0; --i) {
        if (entries[i].startsWith(prefix)) {
            entries.removeAt(i);
        }
    }
    if (!text.isEmpty()) {
        entries.push_back(prefix + text);
    }
    entries.sort();
    if (entries != graph->property("forcedFallbackBadges").toStringList()) {
        graph->setProperty("forcedFallbackBadges", entries);
    }
}
}

void
NodeGui::refreshForcedFallbackBadge()
{
    _forcedFallbackRefreshScheduled = false;
    if (!_forcedFallbackBadge) {
        return;
    }
    const NodePtr node = getNode();
    if (!node) {
        return;
    }
    const QString text = forcedFallbackBadgeText(node);
    _forcedFallbackToolTip = text.isEmpty() ? QString() : forcedFallbackBadgeToolTip(node);
    _forcedFallbackBadge->setToolTip(_forcedFallbackToolTip);
    setIndicatorActive(eNodeBadgeForcedFallback, !text.isEmpty());
    setNodeToolTip(_messageToolTip);
    publishForcedFallbackBadge(_graph, QString::fromStdString(node->getScriptName()), text);
}

void
NodeGui::scheduleForcedFallbackBadgeRefresh()
{
    // A render can change many descendants at once, and each refresh walks the whole Group: one walk covers them all.
    if (_forcedFallbackRefreshScheduled) {
        return;
    }
    _forcedFallbackRefreshScheduled = true;
    QMetaObject::invokeMethod(this, "refreshForcedFallbackBadge", Qt::QueuedConnection);
}

QPointF
NodeGui::placementBadgeCenter(const QRectF& nodeRect,
                              double diameter,
                              int indexFromRight)
{
    return QPointF(nodeRect.right() - (1 + indexFromRight) * diameter, nodeRect.bottom());
}

QPointF
NodeGui::placementBadgeCenter(int indexFromRight) const
{
    const QPointF first = badgeCenter(eNodeBadgeForcedFallback, _boundingBox ? bodyRect() : boundingRect());

    return QPointF(first.x() - indexFromRight * placementBadgeDiameter(), first.y());
}

double
NodeGui::placementBadgeDiameter()
{
    // The lettered badges have a whole size and are outlined by a default pen, half of whose unit width lies outside.
    return (int)TO_DPIX(NATRON_ELLIPSE_WARN_DIAMETER) + QPen().widthF();
}

double
NodeGui::templateBadgeDiameter()
{
    return TO_DPIX(NATRON_LINK_BADGE_DIAMETER);
}

bool
NodeGui::isForcedFallbackBadgeShown() const
{
    return _forcedFallbackBadge && _forcedFallbackBadge->isActive();
}

void
NodeGui::setNodeToolTip(const QString& messageToolTip)
{
    _messageToolTip = messageToolTip;
    QString tip = messageToolTip;
    if (!_forcedFallbackToolTip.isEmpty()) {
        if (tip.isEmpty()) {
            tip = _forcedFallbackToolTip;
        } else if (Qt::mightBeRichText(tip)) {
            tip += NATRON_NAMESPACE::convertFromPlainText(_forcedFallbackToolTip, NATRON_NAMESPACE::WhiteSpaceNormal);
        } else {
            tip += QLatin1Char('\n') + _forcedFallbackToolTip;
        }
    }
    if (toolTip() != tip) {
        setToolTip(tip);
    }
}

QRectF
NodeGui::withMessageCaption(const QRectF& localRect) const
{
    // isVisible() rather than the level of detail: the caption is only skipped when painted
    // zoomed out, and a node's footprint must not change with the zoom.
    if (!_messageCaption || !_messageCaption->isVisible()) {
        return localRect;
    }

    return localRect | mapRectFromItem(_messageCaption, _messageCaption->boundingRect());
}

QRectF
NodeGui::sceneFootprint() const
{
    return mapToScene(withMessageCaption(boundingRect())).boundingRect();
}

QRectF
NodeGui::sceneFootprintWithName() const
{
    QRectF footprint = sceneFootprint();
    if (_nameItem && _nameItem->isVisible()) {
        footprint |= _nameItem->sceneBoundingRect();
    }
    if (_pluginIcon && _pluginIcon->isVisible() && (nodeShape().iconArea == NodeShape::eIconAreaPluginBeside)) {
        footprint |= _pluginIcon->sceneBoundingRect();
    }
    if (_presetIcon && _presetIcon->isVisible() && nodeShape().isShaped()) {
        footprint |= _presetIcon->sceneBoundingRect();
    }

    return footprint;
}

QRectF
NodeGui::nameSceneRect() const
{
    return _nameItem ? _nameItem->sceneBoundingRect() : QRectF();
}

bool
NodeGui::pluginIconSceneRect(QRectF* rect) const
{
    *rect = _pluginIcon ? _pluginIcon->sceneBoundingRect() : QRectF();

    return _pluginIcon && _pluginIcon->isVisible();
}

double
NodeGui::messageCaptionDrop() const
{
    return sceneFootprint().bottom() - mapToScene(boundingRect()).boundingRect().bottom();
}

bool
NodeGui::isSelectedInParentMultiInstance(const Node* node) const
{
    MultiInstancePanelPtr multiInstance = getMultiInstancePanel();

    if (!multiInstance) {
        return false;
    }

    const std::list<std::pair<NodeWPtr, bool > >& instances = multiInstance->getInstances();
    for (std::list<std::pair<NodeWPtr, bool > >::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        NodePtr instance = it->first.lock();
        if (instance.get() == node) {
            return it->second;
        }
    }

    return false;
}

void
NodeGui::setUserSelected(bool b)
{
    bool changed;
    {
        QMutexLocker l(&_selectedMutex);
        changed = (_selected != b);
        _selected = b;
    }
    if (changed && _graph) {
        _graph->scheduleLoopBlockRefresh(false);
        _graph->scheduleSelectionChanged();
    }
    // Selecting a node again still brings its open panel's viewer interface forward.
    if (_settingsPanel) {
        _settingsPanel->setSelected(b);
        _settingsPanel->update();
        if (b && isSettingsPanelVisible() && !_panelViewerStepPending) {
            NodeGuiPtr thisShared = shared_from_this();
            _graph->getGui()->setNodeViewerInterface(thisShared);
        }
    }

    if (changed) {
        refreshEdgesVisility();
        refreshLinkOutputsVisility();
        refreshStateIndicator();
        if (_graph && _graph->getGui()) {
            _graph->getGui()->notifyLocalPresenceChanged();
        }
    }
}

bool
NodeGui::getIsSelected() const
{
    QMutexLocker l(&_selectedMutex);

    return _selected;
}

Edge*
NodeGui::findConnectedEdge(NodeGui* parent)
{
    for (U32 i = 0; i < _inputEdges.size(); ++i) {
        Edge* e = _inputEdges[i];

        if ( e && (e->getSource().get() == parent) ) {
            return e;
        }
    }

    return NULL;
}

void
NodeGui::onConnectionsCommitted()
{
    if (_graph) {
        _graph->scheduleLoopBlockRefresh(true);
    }
}

bool
NodeGui::connectEdge(int edgeNumber)
{
    NodePtr node = getNode();
    if (!node) {
        return false;
    }
    if (_graph) {
        _graph->scheduleLoopBlockRefresh(true);
    }
    const std::vector<NodeWPtr> & inputs = node->getGuiInputs();

    if ( (edgeNumber < 0) || ( edgeNumber >= (int)inputs.size() ) || ( _inputEdges.size() != inputs.size() ) ) {
        return false;
    }

    NodePtr input = inputs[edgeNumber].lock();
    if (!input) {
        _inputEdges[edgeNumber]->setSource(NodeGuiPtr());
    } else {
        NodeGuiIPtr ngi = input->getNodeGui();
        if (ngi) {
            _inputEdges[edgeNumber]->setSource(std::dynamic_pointer_cast<NodeGui>(ngi));
        } else {
            // Without a GUI for the input yet, a source that is still this input is kept (see
            // initializeInputs()), but a source for a different node is stale and must go.
            NodeGuiPtr currentSource = _inputEdges[edgeNumber]->getSource();
            if (currentSource && (currentSource->getNode() != input)) {
                _inputEdges[edgeNumber]->setSource(NodeGuiPtr());
            }
        }
    }

    assert(node);
    if (unfoldsInputs()) {
        initializeInputsForInspector();
    } else if (_connectorLayout->layoutFollowsConnections()) {
        _connectorLayout->layoutInputs();
    }

    refreshEdgesVisility();

    // Any connection can change which nodes feed a viewer, and so whose errors it shows.
    ProjectPtr project = node->getApp() ? node->getApp()->getProject() : ProjectPtr();
    if (getDagGui() && getDagGui()->getGui() && project && !project->isLoadingProject()) {
        const std::list<ViewerTab*>& viewers = getDagGui()->getGui()->getViewersList();
        for (std::list<ViewerTab*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
            (*it)->getViewer()->updatePersistentMessage();
        }
    }

    return true;
}

Edge*
NodeGui::hasBendPointNearbyPoint(const QPointF & pt)
{
    for (InputEdges::const_iterator it = _inputEdges.begin(); it != _inputEdges.end(); ++it) {
        if ( (*it) && (*it)->hasSource() && (*it)->isBendPointVisible() ) {
            if ( (*it)->isNearbyBendPoint(pt) ) {
                return (*it);
            }
        }
    }

    return NULL;
}

void
NodeGui::showGui()
{
    show();
    setActive(true);
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }
    for (U32 i = 0; i < _inputEdges.size(); ++i) {
        if ( !node->getEffectInstance()->isInputRotoBrush(i) ) {
            _inputEdges[i]->setActive(true);
        }
    }
    if (_outputEdge) {
        _outputEdge->setActive(true);
    }
    refreshOutputEdgeVisibility();
    refreshEdges();
    // An edge created while this node was hidden was force-hidden regardless of its real
    // connection state (see initializeInputs()); now that the node is shown again, recompute
    // each edge's visibility from its actual state instead of leaving it stuck hidden.
    refreshEdgesVisility();
    const NodesWList & outputs = node->getGuiOutputs();
    for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
        NodePtr output = it->lock();
        if (output) {
            output->doRefreshEdgesGUI();
        }
    }
    if (_panelOpenedBeforeDeactivate) {
        if (!_panelCreated && _graph) {
            _graph->schedulePanelBuild(shared_from_this());
        } else {
            setVisibleSettingsPanel(true);
        }
    }
    ViewerInstance* viewer = node->isEffectViewer();
    if (viewer) {
        _graph->getGui()->activateViewerTab(viewer);
    } else {
        // Only an open panel earns the node its viewer toolbar; a reactivated node whose panel is closed keeps none.
        showViewerInterfaceIfPanelShown();

        OfxEffectInstance* ofxNode = dynamic_cast<OfxEffectInstance*>( node->getEffectInstance().get() );
        if (ofxNode) {
            ofxNode->effectInstance()->beginInstanceEditAction();
        }
    }

    refreshLinkLinesAppearance();
} // NodeGui::showGui

void
NodeGui::activate(bool triggerRender)
{
    ///first activate all child instance if any
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }
    bool isMultiInstanceChild = !node->getParentMultiInstanceName().empty();

    if (!isMultiInstanceChild) {
        showGui();
    } else {
        ///don't show gui if it is a multi instance child, but still Q_EMIT the begin edit action
        OfxEffectInstance* ofxNode = dynamic_cast<OfxEffectInstance*>( node->getEffectInstance().get() );
        if (ofxNode) {
            ofxNode->effectInstance()->beginInstanceEditAction();
        }
    }
    _graph->restoreFromTrash(this);
    //_graph->getGui()->getCurveEditor()->addNode(shared_from_this());
    if (_graph->getGui()) {
        _graph->getGui()->getCurveEditor()->addCurveNetwork(shared_from_this());
        _graph->getGui()->refreshNodesToolBoxContextLater(_graph);
    }

    if (!isMultiInstanceChild && triggerRender) {
        std::list<ViewerInstance* > viewers;
        node->hasViewersConnected(&viewers);
        for (std::list<ViewerInstance* >::iterator it = viewers.begin(); it != viewers.end(); ++it) {
            (*it)->renderCurrentFrame(true);
        }
    }
}

void
NodeGui::hideGui()
{
    if ( !_graph || !_graph->getGui() ) {
        return;
    }
    hide();
    setActive(false);
    // The edges stay in the scene, hidden: removing an item costs as much as the scene is large,
    // which a removal of many nodes would pay for each of their edges.
    for (InputEdges::const_iterator it = _inputEdges.begin(); it != _inputEdges.end(); ++it) {
        (*it)->setActive(false);
        (*it)->setSource( NodeGuiPtr() );
        (*it)->hide();
    }
    if (_outputEdge) {
        _outputEdge->setActive(false);
        _outputEdge->hide();
    }

    for (LinkLines::iterator it = _linkLines.begin(); it != _linkLines.end(); ++it) {
        it->arrow->hide();
    }
    NodePtr node = getNode();
    // A node whose panel is still waiting to be built would have had it open: redo queues it again.
    const bool panelBuildQueued = _graph->cancelPanelBuild(shared_from_this());
    _panelOpenedBeforeDeactivate = isSettingsPanelVisible() || (panelBuildQueued && !_panelCreated);
    // A panel still waiting to be built is not built only to be closed.
    if (_panelCreated && _panelOpenedBeforeDeactivate) {
        setVisibleSettingsPanel(false);
    }
    ViewerInstance* isViewer = node ? node->isEffectViewer() : NULL;
    if (isViewer) {
        ViewerGL* viewerGui = dynamic_cast<ViewerGL*>( isViewer->getUiContext() );
        if (viewerGui) {
            viewerGui->clearLastRenderedTexture();
            _graph->getGui()->deactivateViewerTab(isViewer);
        }
    } else {
        NodeGuiPtr thisShared = shared_from_this();
        _graph->getGui()->removeNodeViewerInterface(thisShared, false);

        NodeGroup* isGrp = node ? node->isEffectGroup() : NULL;
        if ( isGrp && isGrp->isSubGraphUserVisible() ) {
            NodeGraphI* graph_i = isGrp->getNodeGraph();
            assert(graph_i);
            NodeGraph* graph = dynamic_cast<NodeGraph*>(graph_i);
            assert(graph);
            if (graph) {
                _graph->getGui()->removeGroupGui(graph, false);
            }
        }
    }
} // hideGui

void
NodeGui::deactivate(bool triggerRender)
{
    // A trashed node is no longer reachable to release the test pin, and undo would restore it pinned.
    if (_renderingIndicatorForced) {
        _renderingIndicatorForced = false;
        for (std::size_t i = 0; i < _inputEdges.size(); ++i) {
            _inputEdges[i]->turnOffRenderingColor();
        }
    }
    ///first deactivate all child instance if any
    NodePtr node = getNode();
    bool isMultiInstanceChild = node ? node->getParentMultiInstance().get() != NULL : false;

    if (!isMultiInstanceChild) {
        hideGui();
    }
    OfxEffectInstance* ofxNode = !node ? 0 : dynamic_cast<OfxEffectInstance*>( node->getEffectInstance().get() );
    if (ofxNode) {
        ofxNode->effectInstance()->endInstanceEditAction();
    }
    if (_graph) {
        _graph->moveToTrash(this);
        if ( _graph->getGui() ) {
            _graph->getGui()->getCurveEditor()->removeCurveNetwork(this);
            _graph->getGui()->getCurveEditor()->removeNode(this);
            _graph->getGui()->getDopeSheetEditor()->removeNode(this);
            _graph->getGui()->refreshNodesToolBoxContextLater(_graph);
        }
    }

    if (!isMultiInstanceChild && triggerRender) {
        std::list<ViewerInstance* > viewers;
        if (node) {
            node->hasViewersConnected(&viewers);
        }
        for (std::list<ViewerInstance* >::iterator it = viewers.begin(); it != viewers.end(); ++it) {
            (*it)->renderCurrentFrame(true);
        }
    }
}

void
NodeGui::initializeKnobs()
{
    if (_settingsPanel) {
        _settingsPanel->initializeKnobs();
    }
}

void
NodeGui::setVisibleSettingsPanel(bool b, bool m, bool h)
{
    ensurePanelCreated(m, h);
    if (_settingsPanel) {
        _settingsPanel->setClosed(!b);
        if (b) {
            // also maximize (but don't minimize when closing)
            _settingsPanel->minimizeOrMaximize(false);
        }
    }
}

bool
NodeGui::isSettingsPanelVisible() const
{
    return _settingsPanel && !_settingsPanel->isClosed() && !_settingsPanel->isMinimized();
}

bool
NodeGui::isSettingsPanelMinimized() const
{
    return _settingsPanel && _settingsPanel->isMinimized();
}

void
NodeGui::onPersistentMessageChanged()
{
    if (!_stateIndicator || !_graph || !_graph->getGui()) {
        return;
    }

    QString message;
    QString bareMessage;
    int type = 0;
    NodePtr node = getNode();
    if (node) {
        node->getPersistentMessage(&message, &type);
        node->getPersistentMessage(&bareMessage, &type, false);
    }
    const bool isError = (type == eMessageTypeError);
    const bool isWarning = (type == eMessageTypeWarning);
    // A placeholder is already marked by its dashed outline and "missing:" caption; the message
    // stays in the tooltip.
    const bool isPlaceholder = node && node->getPluginID() == PLUGINID_NATRON_MISSING_PLUGIN;
    const bool showMessage = !message.isEmpty() && (isError || isWarning) && !isPlaceholder;

    // An information message is only readable: no badge, border or caption, just the tooltip.
    const bool isInfo = (type == eMessageTypeInfo);
    setNodeToolTip(node && !message.isEmpty() && (isError || isWarning || isInfo) ? message : QString());

    if (_messageBadge && _messageBorder && _messageCaption) {
        if (showMessage) {
            const QColor color = isError ? nodeErrorColor() : nodeWarningColor();
            const QString colorName = color.name();
            _messageBadge->setSeverity(isError, color);
            _messageBadge->setToolTip(message);
            _messageBadge->setData(1, colorName);

            QPen borderPen(color, TO_DPIX(NATRON_MESSAGE_BORDER_WIDTH));
            borderPen.setJoinStyle(Qt::MiterJoin);
            _messageBorder->setPen(borderPen);
            _messageBorder->setData(1, colorName);

            _messageCaptionLine = bareMessage.section(QLatin1Char('\n'), 0, 0).trimmed();
            _messageCaption->setBrush(color);
            _messageCaption->setToolTip(message);
            _messageCaption->setData(1, colorName);
        } else {
            _messageCaptionLine.clear();
        }
        const bool badgeToggled = isBadgeShown(eNodeBadgeMessage) != showMessage;
        _messageBadge->setVisible(showMessage);
        _messageBorder->setVisible(showMessage);
        _messageCaption->setVisible(showMessage && !_messageCaptionLine.isEmpty());
        refreshMessageGeometry(_boundingBox->rect());
        if (badgeToggled) {
            onShownBadgesChanged();
        }
    }
    refreshStateIndicator();

    const std::list<ViewerTab*>& viewers = getDagGui()->getGui()->getViewersList();
    for (std::list<ViewerTab*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
        (*it)->getViewer()->updatePersistentMessage();
    }

    // The caption hangs below the body, and showing or hiding it does not go through resize().
    _graph->noteNodeGeometryChanged(this);
    // Covers the message kinds handled above without a refresh of the indicator.
    _graph->scheduleNodeRenderStateRefresh(this);
}

QVBoxLayout*
NodeGui::getDockContainer() const
{
    return _settingsPanel->getContainer();
}

void
NodeGui::paint(QPainter* /*painter*/,
               const QStyleOptionGraphicsItem* /*options*/,
               QWidget* /*parent*/)
{
    // nothing special
}

const std::list<std::pair<KnobIWPtr, KnobGuiPtr> > &
NodeGui::getKnobs() const
{
    assert(_settingsPanel);
    if (_mainInstancePanel) {
        return _mainInstancePanel->getKnobsMapping();
    }

    return _settingsPanel->getKnobsMapping();
}

void
NodeGui::serializeInternal(std::list<Serialization::NodeSerializationPtr>& internalSerialization) const
{
    NodePtr node = getNode();
    Serialization::NodeSerializationPtr thisSerialization = std::make_shared<Serialization::NodeSerialization>();
    node->toSerialization(thisSerialization.get(), false);

    internalSerialization.push_back(thisSerialization);

    ///For multi-instancs, serialize children too
    if ( node->isMultiInstance() ) {
        assert(_settingsPanel);
        MultiInstancePanelPtr panel = _settingsPanel->getMultiInstancePanel();
        assert(panel);

        const std::list<std::pair<NodeWPtr, bool> >& instances = panel->getInstances();
        for (std::list<std::pair<NodeWPtr, bool> >::const_iterator it = instances.begin();
             it != instances.end(); ++it) {
            Serialization::NodeSerializationPtr childSerialization = std::make_shared<Serialization::NodeSerialization>();
            NodePtr instance = it->first.lock();
            if (instance) {
                instance->toSerialization(childSerialization.get(), false);
            }
            internalSerialization.push_back(childSerialization);
        }
    }
}

void
NodeGui::restoreInternal(const NodeGuiPtr& thisShared,
                         const std::list<Serialization::NodeSerializationPtr>& internalSerialization)
{
    assert(internalSerialization.size() >= 1);

    LoadNodePresetsCommand* command = new LoadNodePresetsCommand(thisShared, internalSerialization);
    Gui* gui = _graph ? _graph->getGui() : 0;
    if (!gui) {
        command->redo();
        delete command;

        return;
    }
    NodePtr node = getNode();
    UndoScope scope(UndoScope::holderForNode(node));
    // The preset replaces the multi-instance children wholesale.
    NodesList children;
    node->getChildrenMultiInstance(&children);
    for (NodesList::const_iterator it = children.begin(); it != children.end(); ++it) {
        scope.touchNode(*it);
    }
    gui->getUndoHistory()->push(command, scope);
}

void
NodeGui::pushToUndoHistory(QUndoCommand* command)
{
    Gui* gui = _graph ? _graph->getGui() : 0;

    if (!gui) {
        command->redo();
        delete command;

        return;
    }
    gui->getUndoHistory()->push(command, UndoScope(UndoScope::holderForNode(getNode())));
}

void
NodeGui::refreshStateIndicator()
{
    if (!_stateIndicator) {
        return;
    }
    QString message;
    int type;
    NodePtr node = getNode();
    if ( !node ) {
        return;
    }
    node->getPersistentMessage(&message, &type);

    bool showIndicator = true;
    QBrush brush = _stateIndicator->brush();
    bool isSelected = getIsSelected();
    if (_ranOnCpu && _ranOnGpu) {
        QLinearGradient split(0., 0., 1., 0.);
        split.setCoordinateMode(QGradient::ObjectBoundingMode);
        split.setColorAt(0., cpuExecutionColor());
        split.setColorAt(0.4999, cpuExecutionColor());
        split.setColorAt(0.5, gpuExecutionColor());
        split.setColorAt(1., gpuExecutionColor());
        brush = QBrush(split);
    } else if (_ranOnCpu) {
        brush = QBrush(cpuExecutionColor());
    } else if (_ranOnGpu) {
        brush = QBrush(gpuExecutionColor());
    } else if (isSelected && showsSelectionInStateIndicator()) {
        brush = QBrush(Qt::white);
    } else if (!message.isEmpty() && ((type == 1) || (type == 2))) {
        brush = QBrush((type == 1) ? nodeErrorColor() : nodeWarningColor());
    } else {
        showIndicator = false;
    }

    const bool wasShown = _stateIndicatorWanted;
    const bool selectionChanged = (isSelected != _stateIndicatorSelected);
    // Called each time a render starts or ends on the node, mostly with nothing to change, and a
    // change repaints the node and refiles it in the graph.
    if ((showIndicator == wasShown) && (!showIndicator || (brush == _stateIndicator->brush())) && !selectionChanged) {
        return;
    }
    if (showIndicator) {
        _stateIndicator->setBrush(brush);
    }
    if (selectionChanged) {
        selectionLookChanged(isSelected);
    }
    if (selectionChanged && nodeShape().selectionColorsEdges) {
        if (_outputEdge) {
            _outputEdge->setUseSelected(isSelected);
        }
        for (std::vector<Edge*>::iterator it = _inputEdges.begin(); it != _inputEdges.end(); ++it) {
            if (*it) {
                (*it)->setUseSelected(isSelected);
            }
        }
    }
    _stateIndicatorSelected = isSelected;
    _stateIndicatorWanted = showIndicator;
    syncStateIndicatorVisibility();
    _stateIndicator->update();
    update();
    // A faded node's halo is drawn by the low-detail layers, which ignore the item's own update().
    if (_graph) {
        _graph->repaintLowDetailItem(this);
    }
    // The thumbnail shows the indicator and the selected look of the edges.
    invalidateGraphNavigator();
}

void
NodeGui::onRenderingStateChanged()
{
    if (_graph) {
        _graph->scheduleNodeRenderStateRefresh(this);
    }
}

void
NodeGui::setRenderingIndicatorForced(bool forced)
{
    _renderingIndicatorForced = forced;
    refreshRenderingIndicator();
}

void
NodeGui::refreshRenderingIndicator()
{
    NodePtr node = getNode();

    if (!node) {
        return;
    }
    EffectInstancePtr effect = node->getEffectInstance();
    if (!effect) {
        return;
    }
    if (_renderingIndicatorForced) {
        refreshStateIndicator();
        for (std::size_t i = 0; i < _inputEdges.size(); ++i) {
            _inputEdges[i]->turnOnRenderingColor();
        }
        return;
    }
    _ranOnCpu = node->takeExecutionCount(Node::eExecutionDeviceCpu) > 0;
    _ranOnGpu = node->takeExecutionCount(Node::eExecutionDeviceGpu) > 0;
    bool latched = _ranOnCpu || _ranOnGpu;
    refreshStateIndicator();
    for (std::size_t i = 0; i < _inputEdges.size(); ++i) {
        const bool executed = node->takeInputExecutionCount(i) > 0;
        latched = latched || executed;
        if (executed) {
            _inputEdges[i]->turnOnRenderingColor();
        } else {
            _inputEdges[i]->turnOffRenderingColor();
        }
    }
    // Nothing else may come to clear what a finished execution lit, so the next refresh is queued now.
    if (latched && _graph) {
        _graph->scheduleNodeRenderStateRefresh(this);
    }
    ViewerInstance* isViewer = dynamic_cast<ViewerInstance*>( effect.get() );
    if (isViewer) {
        ViewerGL* hasUI = dynamic_cast<ViewerGL*>( isViewer->getUiContext() );
        if (hasUI) {
            hasUI->getViewerTab()->refreshViewerRenderingState();
        }
    }
}

void
NodeGui::moveBelowPositionRecursively(const QRectF & r)
{
    QRectF sceneRect = sceneFootprint();

    NodePtr node = getNode();

    if (!node) {
        return;
    }
    if ( r.intersects(sceneRect) ) {
        changePosition(0, r.height() + NodeGui::DEFAULT_OFFSET_BETWEEN_NODES);
        const NodesWList & outputs = node->getGuiOutputs();
        for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
            NodePtr output = it->lock();
            if (!output) {
                continue;
            }
            NodeGuiIPtr outputGuiI = output->getNodeGui();
            if (!outputGuiI) {
                continue;
            }
            NodeGui* gui = dynamic_cast<NodeGui*>( outputGuiI.get() );
            assert(gui);
            sceneRect = sceneFootprint();
            gui->moveBelowPositionRecursively(sceneRect);
        }
    }
}

void
NodeGui::moveAbovePositionRecursively(const QRectF & r)
{
    QRectF sceneRect = sceneFootprint();

    if ( r.intersects(sceneRect) ) {
        changePosition(0, -r.height() - NodeGui::DEFAULT_OFFSET_BETWEEN_NODES);
        for (U32 i = 0; i < _inputEdges.size(); ++i) {
            if ( _inputEdges[i]->hasSource() ) {
                sceneRect = sceneFootprint();
                _inputEdges[i]->getSource()->moveAbovePositionRecursively(sceneRect);
            }
        }
    }
}

void
NodeGui::moveRightOfPositionRecursively(const QRectF& r)
{
    QRectF sceneRect = sceneFootprint();
    NodePtr node = getNode();

    if (!node) {
        return;
    }
    if (r.intersects(sceneRect)) {
        changePosition(r.right() - sceneRect.left() + NodeGui::DEFAULT_OFFSET_BETWEEN_PORT_NODES, 0);
        const NodesWList& outputs = node->getGuiOutputs();
        for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
            NodePtr output = it->lock();
            if (!output) {
                continue;
            }
            NodeGuiIPtr outputGuiI = output->getNodeGui();
            NodeGui* gui = dynamic_cast<NodeGui*>(outputGuiI.get());
            if (!gui) {
                continue;
            }
            sceneRect = sceneFootprint();
            gui->moveRightOfPositionRecursively(sceneRect);
        }
    }
}

void
NodeGui::moveLeftOfPositionRecursively(const QRectF& r)
{
    QRectF sceneRect = sceneFootprint();

    if (r.intersects(sceneRect)) {
        changePosition(r.left() - sceneRect.right() - NodeGui::DEFAULT_OFFSET_BETWEEN_PORT_NODES, 0);
        for (U32 i = 0; i < _inputEdges.size(); ++i) {
            if (_inputEdges[i]->hasSource()) {
                sceneRect = sceneFootprint();
                _inputEdges[i]->getSource()->moveLeftOfPositionRecursively(sceneRect);
            }
        }
    }
}

QPointF
NodeGui::getPos_mt_safe() const
{
    QMutexLocker l(&positionMutex);

    return pos();
}

void
NodeGui::setPos_mt_safe(const QPointF & pos)
{
    QMutexLocker l(&positionMutex);

    setPos(pos);
}

void
NodeGui::centerGraphOnIt()
{
    _graph->centerOnItem(this);
}

static QString
makeLinkString(Node* masterNode,
               KnobI* master,
               Node* slaveNode,
               KnobI* slave)
{
    QString tt = QString::fromUtf8("<p>");

    tt.append( QString::fromUtf8( masterNode->getLabel().c_str() ) );
    tt.append( QLatin1Char('.') );
    tt.append( QString::fromUtf8( master->getName().c_str() ) );


    tt.append( QString::fromUtf8(" (master) ") );

    tt.append( QString::fromUtf8("------->") );

    tt.append( QString::fromUtf8( slaveNode->getLabel().c_str() ) );
    tt.append( QString::fromUtf8(".") );
    tt.append( QString::fromUtf8( slave->getName().c_str() ) );


    tt.append( QString::fromUtf8(" (slave)</p>") );

    return tt;
}

static QString
makeKnobLinkString(Node* node,
                   KnobI* knob,
                   Node* otherNode,
                   KnobI* otherKnob)
{
    QString tt = QString::fromUtf8("<p>");

    tt.append(QString::fromUtf8(node->getLabel().c_str()));
    tt.append(QLatin1Char('.'));
    tt.append(QString::fromUtf8(knob->getName().c_str()));
    tt.append(QString::fromUtf8(" &lt;-------&gt; "));
    tt.append(QString::fromUtf8(otherNode->getLabel().c_str()));
    tt.append(QLatin1Char('.'));
    tt.append(QString::fromUtf8(otherKnob->getName().c_str()));
    tt.append(QString::fromUtf8("</p>"));

    return tt;
}

static QString
makeCurveNetReadString(Node* curveNode,
                       Node* slaveNode,
                       bool insideGroup,
                       KnobI* slave)
{
    QString tt = QString::fromUtf8("<p>");

    tt.append(QString::fromUtf8(curveNode->getFullyQualifiedName().c_str()));
    tt.append(QString::fromUtf8(" (curveNet) ------->"));
    tt.append(QString::fromUtf8((insideGroup ? slaveNode->getFullyQualifiedName() : slaveNode->getLabel()).c_str()));
    tt.append(QLatin1Char('.'));
    tt.append(QString::fromUtf8(slave->getName().c_str()));
    tt.append(QString::fromUtf8(" (slave)</p>"));

    return tt;
}

// Names the driven dimensions only when the export drives some of a knob's, not all.
static QString
makeCurveExportString(const NodePtr& driver,
                      Node* slaveNode,
                      bool insideGroup,
                      KnobI* slave,
                      const std::string& itemPath,
                      const std::set<int>& dimensions)
{
    QString tt = QString::fromUtf8("<p>");

    tt.append(KnobGui::getDriverPath(driver));
    tt.append(QString::fromUtf8(" (export) ------->"));
    tt.append(QString::fromUtf8((insideGroup ? slaveNode->getFullyQualifiedName() : slaveNode->getLabel()).c_str()));
    if (!itemPath.empty()) {
        tt.append(QLatin1Char('.'));
        tt.append(QString::fromUtf8(itemPath.c_str()));
    }
    if (!slave) {
        tt.append(QString::fromUtf8(" (driven)</p>"));

        return tt;
    }
    tt.append(QLatin1Char('.'));
    tt.append(QString::fromUtf8(slave->getName().c_str()));
    if ((slave->getDimension() > 1) && ((int)dimensions.size() < slave->getDimension())) {
        QStringList names;
        for (std::set<int>::const_iterator it = dimensions.begin(); it != dimensions.end(); ++it) {
            names << QString::fromUtf8(slave->getDimensionName(*it).c_str());
        }
        tt.append(QLatin1Char('.'));
        tt.append(names.join(QLatin1Char(',')));
    }
    tt.append(QString::fromUtf8(" (driven)</p>"));

    return tt;
}

NodePtr
NodeGui::curveExportLineSource(const NodePtr& node,
                               const NodePtr& exporter)
{
    if (!node || !exporter) {
        return NodePtr();
    }
    const NodeCollectionPtr graph = node->getGroup();
    for (NodePtr it = exporter; it;) {
        if (it->getGroup() == graph) {
            return it;
        }
        NodeGroupPtr enclosing = std::dynamic_pointer_cast<NodeGroup>(it->getGroup());
        it = enclosing ? enclosing->getNode() : NodePtr();
    }

    return NodePtr();
}

bool
NodeGui::curveExportLineEnds(const NodePtr& owner,
                             const NodePtr& exporter,
                             NodePtr* source,
                             NodePtr* target)
{
    for (NodePtr it = owner; it;) {
        const NodePtr found = curveExportLineSource(it, exporter);
        if (found) {
            *source = found;
            *target = it;

            return true;
        }
        NodeGroupPtr enclosing = std::dynamic_pointer_cast<NodeGroup>(it->getGroup());
        it = enclosing ? enclosing->getNode() : NodePtr();
    }

    return false;
}

std::vector<NodeGui::CurveExportLink>
NodeGui::getCurveExportLinks(const NodePtr& node)
{
    std::vector<CurveExportLink> links;
    const AppInstancePtr app = node ? node->getApp() : AppInstancePtr();
    const CurveNetKnobDrivers* const drivers = app ? app->getCurveNetKnobDrivers() : 0;
    if (!drivers || (drivers->size() == 0)) {
        return links;
    }
    // A node inside a Group driven from outside it has its line drawn by the Group, at the level
    // of the graph that shows the exporter.
    NodesList owners(1, node);
    if (const NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(node->getEffectInstance())) {
        group->getNodes_recursive(owners, true);
    }
    const auto lineSource = [&node](const NodePtr& owner, const NodePtr& exporter) {
        NodePtr source;
        NodePtr target;
        if (!curveExportLineEnds(owner, exporter, &source, &target) || (target != node) || (source == node) || !source->isActivated()) {
            return NodePtr();
        }

        return source;
    };
    std::set<const Node*> ownerSet;
    for (NodesList::const_iterator owner = owners.begin(); owner != owners.end(); ++owner) {
        ownerSet.insert(owner->get());
        const KnobsVec& knobs = (*owner)->getKnobs();
        for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            for (int d = 0; d < (*it)->getDimension(); ++d) {
                const NodePtr exporter = KnobGui::getDimensionDriver(*it, d);
                const NodePtr source = exporter ? lineSource(*owner, exporter) : NodePtr();
                if (!source) {
                    continue;
                }
                CurveExportLink link;
                link.knob = *it;
                link.dimension = d;
                link.exporter = exporter;
                link.source = source;
                link.owner = *owner;
                links.push_back(link);
            }
        }
    }

    // The knobs and parts of the node's items, a shape's translate or points for instance, are
    // none of the node's knobs.
    CurveNetExports* const exports = app->getCurveNetExports();
    const std::vector<CurveNetExports::Driven> driven = exports ? exports->getDriven() : std::vector<CurveNetExports::Driven>();
    std::vector<CurveExportLink> itemLinks;
    for (const CurveNetExports::Driven& entry : driven) {
        if (!entry.owner || !ownerSet.count(entry.owner.get()) || !entry.target) {
            continue;
        }
        CurveExportLink link;
        NodePtr exporter;
        if (entry.knob) {
            const std::shared_ptr<KnobItemOwner> item = KnobHelper::getItemOwner(entry.knob.get());
            if (!item) {
                continue;
            }
            link.itemPath = item->getItemPath();
            exporter = drivers->getDriver(*entry.knob, entry.dimension);
        } else {
            const std::string nodePrefix = entry.owner->getFullyQualifiedName() + ".";
            std::string path = entry.target->getPath();
            if (path.compare(0, nodePrefix.size(), nodePrefix) == 0) {
                path.erase(0, nodePrefix.size());
            }
            const std::size_t component = path.rfind('.');
            if (component != std::string::npos) {
                path.erase(component);
            }
            link.itemPath = path;
            exporter = drivers->getDriver(entry.target->getIdentity());
        }
        const NodePtr source = exporter ? lineSource(entry.owner, exporter) : NodePtr();
        if (!source) {
            continue;
        }
        link.knob = entry.knob;
        link.dimension = entry.knob ? entry.dimension : 0;
        link.exporter = exporter;
        link.source = source;
        link.owner = entry.owner;
        itemLinks.push_back(link);
    }
    std::sort(itemLinks.begin(), itemLinks.end(), [](const CurveExportLink& a, const CurveExportLink& b) {
        const std::string aOwner = a.owner->getFullyQualifiedName();
        const std::string bOwner = b.owner->getFullyQualifiedName();
        const std::string aKnob = a.knob ? a.knob->getName() : std::string();
        const std::string bKnob = b.knob ? b.knob->getName() : std::string();

        return std::tie(aOwner, a.itemPath, aKnob, a.dimension) < std::tie(bOwner, b.itemPath, bKnob, b.dimension);
    });
    links.insert(links.end(), itemLinks.begin(), itemLinks.end());

    return links;
}

std::vector<NodeGui::CurveNetReadLink>
NodeGui::getCurveNetReadLinks(const NodePtr& node)
{
    std::vector<CurveNetReadLink> links;
    if (!node) {
        return links;
    }
    NodesList owners(1, node);
    if (const NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(node->getEffectInstance())) {
        group->getNodes_recursive(owners, true);
    }
    for (NodesList::const_iterator owner = owners.begin(); owner != owners.end(); ++owner) {
        std::list<Node::KnobLink> knobLinks;
        (*owner)->getKnobsLinks(knobLinks);
        for (std::list<Node::KnobLink>::const_iterator it = knobLinks.begin(); it != knobLinks.end(); ++it) {
            if (it->kind != Node::eKnobLinkKindCurveNetRead) {
                continue;
            }
            const KnobIPtr knob = it->slave.lock();
            const NodePtr curveNode = it->masterNode.lock();
            NodePtr source;
            NodePtr target;
            if (!knob || !curveNode || !curveExportLineEnds(*owner, curveNode, &source, &target) || (target != node) || (source == node) || !source->isActivated()) {
                continue;
            }
            CurveNetReadLink link;
            link.knob = knob;
            link.dimension = it->dimension;
            link.curveNode = curveNode;
            link.source = source;
            link.owner = *owner;
            links.push_back(link);
        }
    }

    return links;
}

std::vector<double>
NodeGui::getParallelLinkSlots(const std::vector<ParallelLinkLine>& lines)
{
    std::vector<std::size_t> order(lines.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [&lines](std::size_t a, std::size_t b) {
        return std::make_pair(lines[a].kind, lines[a].ownedByLower) < std::make_pair(lines[b].kind, lines[b].ownedByLower);
    });
    std::vector<double> placed(lines.size(), 0.);
    const double centre = (lines.size() > 1) ? (lines.size() - 1) / 2. : 0.;
    for (std::size_t rank = 0; rank < order.size(); ++rank) {
        placed[order[rank]] = rank - centre;
    }

    return placed;
}

bool
NodeGui::refreshExpressionLineInvalid(LinkLine& line)
{
    int totalLinks = 0;
    int totalInvalid = 0;

    for (std::list<LinkedKnob>::iterator it = line.knobs.begin(); it != line.knobs.end(); ++it) {
        KnobIPtr slave = it->slave.lock();
        int invalid = 0;
        if (slave) {
            for (std::set<int>::const_iterator d = it->dimensions.begin(); d != it->dimensions.end(); ++d) {
                if (!slave->getExpression(*d).empty() && !slave->isExpressionValid(*d, 0)) {
                    ++invalid;
                }
            }
        }
        totalLinks += it->dimensions.size();
        totalInvalid += invalid;
        it->linkInValid = invalid;
    }
    line.invalid = (totalLinks > 0) && (totalInvalid >= totalLinks);

    return line.invalid;
}

void
NodeGui::onKnobExpressionChanged(const KnobGui* knob)
{
    KnobIPtr internalKnob = knob->getKnob();

    for (LinkLines::iterator it = _linkLines.begin(); it != _linkLines.end(); ++it) {
        if (it->kind != eLinkLineKindExpression) {
            continue;
        }
        bool isCurrentLink = false;
        for (std::list<LinkedKnob>::iterator it2 = it->knobs.begin(); it2 != it->knobs.end(); ++it2) {
            if (it2->slave.lock() == internalKnob) {
                isCurrentLink = true;
                break;
            }
        }
        if (isCurrentLink) {
            refreshExpressionLineInvalid(*it);
            refreshLinkLinesAppearance();
            break;
        }
    }
}

namespace {

// A track's knobs count as its tracker's.
NodePtr
nodeOfHolder(KnobHolder* holder)
{
    if (EffectInstance* isEffect = dynamic_cast<EffectInstance*>(holder)) {
        return isEffect->getNode();
    } else if (TrackMarker* isMarker = dynamic_cast<TrackMarker*>(holder)) {
        TrackerContextPtr context = isMarker->getContext();

        return context ? context->getNode() : NodePtr();
    }

    return NodePtr();
}

void
appendUnique(NodesList& nodes,
             const NodePtr& node)
{
    if (node && (std::find(nodes.begin(), nodes.end(), node) == nodes.end())) {
        nodes.push_back(node);
    }
}

// The nodes of the members of a link group that are linked to it.
NodesList
linkGroupMemberNodes(const KnobLinkGroup& group)
{
    NodesList nodes;
    const std::vector<KnobLinkGroup::Member> members = group.getMembers();

    for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
        if (!it->linked) {
            continue;
        }
        KnobIPtr knob = it->knob.lock();
        appendUnique(nodes, knob ? nodeOfHolder(knob->getHolder()) : NodePtr());
    }

    return nodes;
}

/*
 * The members of set, of which node is one, that node is joined to: the set's active members shown in
 * node's graph are joined as nearestMemberLines() joins them. The members are ordered by address, so
 * every node of the set picks the same lines.
 */
NodesList
nearestMemberNeighbours(const NodePtr& node,
                        const NodesList& set)
{
    std::vector<std::pair<NodePtr, NodeGuiPtr>> members;
    NodesList candidates = set;

    appendUnique(candidates, node);
    for (NodesList::const_iterator it = candidates.begin(); it != candidates.end(); ++it) {
        if (!*it || !(*it)->isActivated() || ((*it)->getGroup() != node->getGroup())) {
            continue;
        }
        NodeGuiPtr gui = std::dynamic_pointer_cast<NodeGui>((*it)->getNodeGui());
        if (gui) {
            members.push_back(std::make_pair(*it, gui));
        }
    }
    std::sort(members.begin(), members.end(), [](const std::pair<NodePtr, NodeGuiPtr>& a, const std::pair<NodePtr, NodeGuiPtr>& b) {
        return a.first.get() < b.first.get();
    });

    std::vector<QPointF> centres;
    centres.reserve(members.size());
    for (std::size_t i = 0; i < members.size(); ++i) {
        const NodeGuiPtr& gui = members[i].second;
        centres.push_back(gui->mapToScene(gui->boundingRect().center()));
    }

    NodesList neighbours;
    const std::vector<std::pair<std::size_t, std::size_t>> lines = nearestMemberLines(centres);
    for (std::vector<std::pair<std::size_t, std::size_t>>::const_iterator it = lines.begin(); it != lines.end(); ++it) {
        if (members[it->first].first == node) {
            neighbours.push_back(members[it->second].first);
        } else if (members[it->second].first == node) {
            neighbours.push_back(members[it->first].first);
        }
    }

    return neighbours;
}

// The neighbours an undirected line goes to from node: of each pair, the node with the lower address draws it.
NodesList
higherNeighbours(const NodePtr& node,
                 const NodesList& neighbours)
{
    NodesList higher;

    for (NodesList::const_iterator it = neighbours.begin(); it != neighbours.end(); ++it) {
        if (node.get() < it->get()) {
            higher.push_back(*it);
        }
    }

    return higher;
}

} // anon namespace

void
NodeGui::onKnobsLinksChanged()
{
    if (!_expressionIndicator) {
        return;
    }
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }

    // The lines are rebuilt; one that joins the same partner as before, as the same kind, keeps its arrow,
    // so rebuilding as a node moves leaves the lines whose ends stay alone.
    LinkLines oldLines;
    oldLines.swap(_linkLines);
    // Keyed by (kind, partner), in list order, so that a node with many links rebuilds in linear time.
    typedef std::pair<int, const Node*> LineKey;
    std::multimap<LineKey, LinkLines::iterator> oldArrows;
    for (LinkLines::iterator it = oldLines.begin(); it != oldLines.end(); ++it) {
        if (it->arrow) {
            oldArrows.insert(std::make_pair(LineKey(it->kind, it->partner.lock().get()), it));
        }
    }
    NodeGuiPtr thisShared;
    const auto takeArrow = [&oldArrows, &thisShared, this](LinkLineKindEnum kind, const NodePtr& partner, const NodeGuiPtr& partnerGui) {
        std::multimap<LineKey, LinkLines::iterator>::iterator found = oldArrows.find(LineKey(kind, partner.get()));
        if (found != oldArrows.end()) {
            LinkArrow* arrow = found->second->arrow;
            found->second->arrow = 0;
            oldArrows.erase(found);

            return arrow;
        }

        if (!_graph) {
            return new LinkArrow(partnerGui, thisShared, parentItem());
        }

        return new LinkArrow(partnerGui, thisShared, _graph->getLinkArrowLayer(dynamic_cast<BackdropGui*>(partnerGui.get()) != 0));
    };
    std::map<LineKey, LinkLines::iterator> lineIndex;
    std::map<std::tuple<const LinkLine*, const KnobI*, const KnobI*>, std::list<LinkedKnob>::iterator> knobIndex;

    typedef std::list<Node::KnobLink> InternalLinks;
    InternalLinks links;
    node->getKnobsLinks(links);

    bool hasExpression = false;
    for (InternalLinks::iterator it = links.begin(); it != links.end(); ++it) {
        if (it->kind == Node::eKnobLinkKindExpression) {
            hasExpression = true;
            break;
        }
    }

    // A deactivated node (deleted, or in the undo history) draws no line; its partners drop theirs
    // to it on the linksChanged its deactivation emits.
    if (node->isActivated()) {
        thisShared = shared_from_this();
        NodesList linkedNodes;
        node->getLinkedNodes(&linkedNodes);
        std::set<const Node*> linkedNodeSet;
        for (NodesList::const_iterator it = linkedNodes.begin(); it != linkedNodes.end(); ++it) {
            linkedNodeSet.insert(it->get());
        }

        const NodesList linkedNodeLines = higherNeighbours(node, nearestMemberNeighbours(node, linkedNodes));
        for (NodesList::const_iterator it = linkedNodeLines.begin(); it != linkedNodeLines.end(); ++it) {
            const NodePtr& partner = *it;
            NodeGuiPtr partnerGui = std::dynamic_pointer_cast<NodeGui>(partner->getNodeGui());
            if (!partnerGui) {
                continue;
            }
            LinkLine line;
            line.partner = partner;
            line.kind = eLinkLineKindLinkedNodes;
            line.invalid = false;
            line.arrow = takeArrow(eLinkLineKindLinkedNodes, partner, partnerGui);
            line.arrow->setWidth(2);
            line.arrow->setUndirected(true);
            line.arrow->setDashed(false);
            line.arrow->setToolTip(tr("<p>%1 and %2 are Linked Nodes</p>").arg(QString::fromUtf8(node->getLabel().c_str())).arg(QString::fromUtf8(partner->getLabel().c_str())));
            _linkLines.push_back(line);
            lineIndex.insert(std::make_pair(LineKey(line.kind, partner.get()), --_linkLines.end()));
        }

        // The nodes this node draws a knob-link line to, per link group.
        std::map<KnobLinkGroup*, std::set<const Node*>> knobLinkLines;
        for (InternalLinks::iterator it = links.begin(); it != links.end(); ++it) {
            // Knobs slaved by a node's own internals (Roto, Tracker...) draw no line; curveNet()
            // reads are drawn below, by the rule that crosses groups.
            if ((it->kind == Node::eKnobLinkKindSlave) || (it->kind == Node::eKnobLinkKindCurveNetRead)) {
                continue;
            }
            NodePtr partner = it->masterNode.lock();
            if (!partner || (partner == node) || (partner->getGroup() != node->getGroup())) {
                continue;
            }
            LinkLineKindEnum kind = eLinkLineKindExpression;
            if (it->kind == Node::eKnobLinkKindLinkGroup) {
                // The partner draws the line, or the pair are Linked Nodes, whose own lines stand for it.
                if ((partner.get() < node.get()) || linkedNodeSet.count(partner.get())) {
                    continue;
                }
                KnobIPtr slave = it->slave.lock();
                KnobLinkGroupPtr group = slave ? slave->getLinkGroup(it->dimension) : KnobLinkGroupPtr();
                if (!group) {
                    continue;
                }
                std::map<KnobLinkGroup*, std::set<const Node*>>::iterator lines = knobLinkLines.find(group.get());
                if (lines == knobLinkLines.end()) {
                    const NodesList members = higherNeighbours(node, nearestMemberNeighbours(node, linkGroupMemberNodes(*group)));
                    std::set<const Node*> memberSet;
                    for (NodesList::const_iterator m = members.begin(); m != members.end(); ++m) {
                        memberSet.insert(m->get());
                    }
                    lines = knobLinkLines.insert(std::make_pair(group.get(), memberSet)).first;
                }
                if (!lines->second.count(partner.get())) {
                    continue;
                }
                kind = eLinkLineKindKnobLink;
            }

            LinkLines::iterator found = _linkLines.end();
            std::map<LineKey, LinkLines::iterator>::const_iterator indexed = lineIndex.find(LineKey(kind, partner.get()));
            if (indexed != lineIndex.end()) {
                found = indexed->second;
            }
            if (found == _linkLines.end()) {
                NodeGuiPtr partnerGui = std::dynamic_pointer_cast<NodeGui>(partner->getNodeGui());
                if (!partnerGui) {
                    continue;
                }
                LinkLine line;
                line.partner = partner;
                line.kind = kind;
                line.invalid = false;
                line.arrow = takeArrow(kind, partner, partnerGui);
                line.arrow->setWidth(2);
                line.arrow->setUndirected(kind == eLinkLineKindKnobLink);
                line.arrow->setDashed(kind == eLinkLineKindKnobLink);
                _linkLines.push_back(line);
                found = _linkLines.end();
                --found;
                lineIndex.insert(std::make_pair(LineKey(kind, partner.get()), found));
            }

            KnobIPtr slave = it->slave.lock();
            KnobIPtr master = it->master.lock();
            const std::tuple<const LinkLine*, const KnobI*, const KnobI*> knobKey(&*found, slave.get(), master.get());
            std::list<LinkedKnob>::iterator foundKnob;
            std::map<std::tuple<const LinkLine*, const KnobI*, const KnobI*>, std::list<LinkedKnob>::iterator>::const_iterator indexedKnob = knobIndex.find(knobKey);
            if (indexedKnob != knobIndex.end()) {
                foundKnob = indexedKnob->second;
            } else {
                LinkedKnob k;
                k.slave = slave;
                k.master = master;
                k.linkInValid = 0;
                found->knobs.push_back(k);
                foundKnob = found->knobs.end();
                --foundKnob;
                knobIndex.insert(std::make_pair(knobKey, foundKnob));
            }
            foundKnob->dimensions.insert(it->dimension);
        }

        // A curveNet() read joins the expression line to its partner, as a read of a knob there would.
        typedef std::tuple<const LinkLine*, const Node*, const KnobI*, const Node*> CurveReadKnobKey;
        std::map<CurveReadKnobKey, std::list<LinkedKnob>::iterator> curveReadKnobIndex;
        const std::vector<CurveNetReadLink> curveReadLinks = getCurveNetReadLinks(node);
        for (std::vector<CurveNetReadLink>::const_iterator it = curveReadLinks.begin(); it != curveReadLinks.end(); ++it) {
            const NodePtr& partner = it->source;
            LinkLines::iterator found = _linkLines.end();
            std::map<LineKey, LinkLines::iterator>::const_iterator indexed = lineIndex.find(LineKey(eLinkLineKindExpression, partner.get()));
            if (indexed != lineIndex.end()) {
                found = indexed->second;
            }
            if (found == _linkLines.end()) {
                NodeGuiPtr partnerGui = std::dynamic_pointer_cast<NodeGui>(partner->getNodeGui());
                if (!partnerGui) {
                    continue;
                }
                LinkLine line;
                line.partner = partner;
                line.kind = eLinkLineKindExpression;
                line.invalid = false;
                line.arrow = takeArrow(eLinkLineKindExpression, partner, partnerGui);
                line.arrow->setWidth(2);
                line.arrow->setUndirected(false);
                line.arrow->setDashed(false);
                _linkLines.push_back(line);
                found = _linkLines.end();
                --found;
                lineIndex.insert(std::make_pair(LineKey(eLinkLineKindExpression, partner.get()), found));
            }

            const CurveReadKnobKey knobKey(&*found, it->owner.get(), it->knob.get(), it->curveNode.get());
            std::list<LinkedKnob>::iterator foundKnob;
            std::map<CurveReadKnobKey, std::list<LinkedKnob>::iterator>::const_iterator indexedKnob = curveReadKnobIndex.find(knobKey);
            if (indexedKnob != curveReadKnobIndex.end()) {
                foundKnob = indexedKnob->second;
            } else {
                LinkedKnob k;
                k.slave = it->knob;
                k.driver = it->curveNode;
                k.owner = it->owner;
                k.linkInValid = 0;
                found->knobs.push_back(k);
                foundKnob = found->knobs.end();
                --foundKnob;
                curveReadKnobIndex.insert(std::make_pair(knobKey, foundKnob));
            }
            foundKnob->dimensions.insert(it->dimension);
        }

        typedef std::tuple<const LinkLine*, const Node*, const KnobI*, const Node*, std::string> ExportKnobKey;
        std::map<ExportKnobKey, std::list<LinkedKnob>::iterator> exportKnobIndex;
        const std::vector<CurveExportLink> exportLinks = getCurveExportLinks(node);
        for (std::vector<CurveExportLink>::const_iterator it = exportLinks.begin(); it != exportLinks.end(); ++it) {
            const NodePtr& partner = it->source;
            LinkLines::iterator found = _linkLines.end();
            std::map<LineKey, LinkLines::iterator>::const_iterator indexed = lineIndex.find(LineKey(eLinkLineKindCurveExport, partner.get()));
            if (indexed != lineIndex.end()) {
                found = indexed->second;
            } else {
                NodeGuiPtr partnerGui = std::dynamic_pointer_cast<NodeGui>(partner->getNodeGui());
                if (!partnerGui) {
                    continue;
                }
                LinkLine line;
                line.partner = partner;
                line.kind = eLinkLineKindCurveExport;
                line.invalid = false;
                line.arrow = takeArrow(eLinkLineKindCurveExport, partner, partnerGui);
                line.arrow->setWidth(2);
                line.arrow->setUndirected(false);
                line.arrow->setDashed(false);
                _linkLines.push_back(line);
                found = _linkLines.end();
                --found;
                lineIndex.insert(std::make_pair(LineKey(eLinkLineKindCurveExport, partner.get()), found));
            }

            const ExportKnobKey knobKey(&*found, it->owner.get(), it->knob.get(), it->exporter.get(), it->itemPath);
            std::list<LinkedKnob>::iterator foundKnob;
            std::map<ExportKnobKey, std::list<LinkedKnob>::iterator>::const_iterator indexedKnob = exportKnobIndex.find(knobKey);
            if (indexedKnob != exportKnobIndex.end()) {
                foundKnob = indexedKnob->second;
            } else {
                LinkedKnob k;
                k.slave = it->knob;
                k.driver = it->exporter;
                k.itemPath = it->itemPath;
                k.owner = it->owner;
                k.linkInValid = 0;
                found->knobs.push_back(k);
                foundKnob = found->knobs.end();
                --foundKnob;
                exportKnobIndex.insert(std::make_pair(knobKey, foundKnob));
            }
            foundKnob->dimensions.insert(it->dimension);
        }

        for (LinkLines::iterator it = _linkLines.begin(); it != _linkLines.end(); ++it) {
            if (it->kind == eLinkLineKindLinkedNodes) {
                continue;
            }
            NodePtr partner = it->partner.lock();
            QString toolTip;
            for (std::list<LinkedKnob>::iterator it2 = it->knobs.begin(); it2 != it->knobs.end(); ++it2) {
                KnobIPtr slave = it2->slave.lock();
                if (it->kind == eLinkLineKindCurveExport) {
                    NodePtr driver = it2->driver.lock();
                    NodePtr owner = it2->owner.lock();
                    if ((slave || !it2->itemPath.empty()) && driver && owner) {
                        toolTip.append(makeCurveExportString(driver, owner.get(), owner != node, slave.get(), it2->itemPath, it2->dimensions));
                    }
                    continue;
                }
                KnobIPtr master = it2->master.lock();
                NodePtr curveNode = it2->driver.lock();
                NodePtr owner = it2->owner.lock();
                if ((it->kind == eLinkLineKindExpression) && !master && slave && curveNode && owner) {
                    toolTip.append(makeCurveNetReadString(curveNode.get(), owner.get(), owner != node, slave.get()));
                    continue;
                }
                if (!partner || !slave || !master) {
                    continue;
                }
                if (it->kind == eLinkLineKindExpression) {
                    toolTip.append(makeLinkString(partner.get(), master.get(), node.get(), slave.get()));
                } else {
                    toolTip.append(makeKnobLinkString(node.get(), slave.get(), partner.get(), master.get()));
                }
            }
            it->arrow->setToolTip(toolTip);
            if (it->kind == eLinkLineKindExpression) {
                refreshExpressionLineInvalid(*it);
            }
        }
    }

    std::set<NodeGuiPtr> oldPartners;
    for (LinkLines::iterator it = oldLines.begin(); it != oldLines.end(); ++it) {
        delete it->arrow;
        const NodePtr partner = it->partner.lock();
        const NodeGuiPtr partnerGui = partner ? std::dynamic_pointer_cast<NodeGui>(partner->getNodeGui()) : NodeGuiPtr();
        if (partnerGui) {
            oldPartners.insert(partnerGui);
        }
    }
    for (std::set<NodeGuiPtr>::const_iterator it = oldPartners.begin(); it != oldPartners.end(); ++it) {
        refreshParallelLinkLines(*it);
    }

    refreshLinkLinesAppearance();

    setIndicatorActive(eNodeBadgeExpression, hasExpression);
    if (_linkedNodeIndicator) {
        setIndicatorActive(eNodeBadgeLinkedNode, node->isLinkedNode());
    }
} // onKnobsLinksChanged

void
NodeGui::refreshOutputEdgeVisibility()
{
    if (_outputEdge) {
        NodePtr node = getNode();
        // A classic node's nub stays on a connected output too, as the handle for pulling another
        // pipe from it. A layout without dangling edges draws no stub at all: its output
        // connector is the handle.
        const bool classic = dynamic_cast<RadialLayout*>(_connectorLayout.get()) != 0;
        const bool nubStyle = appPTR->getCurrentSettings()->getOutputStyle() == Settings::eOutputStyleNub;
        const bool restingStub = node && _connectorLayout->drawsDanglingEdges() && (node->getGuiOutputs().empty() || (classic && nubStyle));
        const bool showStub = restingStub || (node && isConnectorCarried(-1));
        if (showStub && isVisibleTo(parentItem())) {
            if ( !_outputEdge->isVisible() ) {
                _outputEdge->setActive(true);
                _outputEdge->show();
            }
        } else {
            if ( _outputEdge->isVisible() ) {
                _outputEdge->setActive(false);
                _outputEdge->hide();
            }
        }
    }
}

void
NodeGui::setCarriedConnector(const std::optional<int>& inputNb)
{
    const std::optional<int> previous = _carriedConnector;
    if (previous == inputNb) {
        return;
    }
    _carriedConnector = inputNb;
    if (!getNode()) {
        return;
    }
    for (const std::optional<int>& changed : { previous, _carriedConnector }) {
        if (!changed) {
            continue;
        }
        if (*changed < 0) {
            refreshOutputEdgeVisibility();
        } else if (Edge* edge = getInputArrow(*changed)) {
            edge->refreshState();
        }
    }
}

void
NodeGui::destroyGui()
{
    destroyGuiItems(true);
}

void
NodeGui::destroyGuiForRestyle()
{
    NodePtr internalNode = _internalNode.lock();
    if (internalNode) {
        QObject::disconnect(internalNode.get(), 0, this, 0);
        KnobBoolPtr disabledKnob = internalNode->getDisabledKnob();
        KnobSignalSlotHandler* disabledHandler = disabledKnob ? disabledKnob->getSignalSlotHandler().get() : 0;
        if (disabledHandler) {
            QObject::disconnect(disabledHandler, 0, this, 0);
        }
    }
    destroyGuiItems(false);
    // Whatever still holds this item, a pipe of a node in the undo history for one, must not draw it.
    hide();
    if (isStateIndicatorSibling()) {
        _stateIndicator->hide();
        if (_stateIndicator->scene()) {
            _stateIndicator->scene()->removeItem(_stateIndicator);
        }
    }
    setParentItem(0);
    if (scene()) {
        scene()->removeItem(this);
    }
}

void
NodeGui::adoptHostOverlay(NodeGui* from)
{
    if (!from || !from->_hostOverlay) {
        return;
    }
    _hostOverlay = from->_hostOverlay;
    from->_hostOverlay.reset();
    _hostOverlay->setNode(shared_from_this());
}

void
NodeGui::rebuildLinkLines()
{
    for (LinkLines::iterator it = _linkLines.begin(); it != _linkLines.end(); ++it) {
        delete it->arrow;
    }
    _linkLines.clear();
    onKnobsLinksChanged();
}

void
NodeGui::destroyGuiItems(bool nodeDeleted)
{
    Gui* guiObj = getDagGui()->getGui();

    if (!guiObj) {
        return;
    }

    NodeGuiPtr thisShared = shared_from_this();

    {
        ///Remove from the nodegraph containers
        _graph->deleteNodePermanantly(thisShared);
    }
    NodePtr internalNode = _internalNode.lock();
    assert(internalNode);
    if (internalNode) {
        internalNode->noteSettingsPanelVisibility(false);
    }

    //Remove viewer UI
    guiObj->removeNodeViewerInterface(thisShared, true);


    //Remove from curve editor
    guiObj->getCurveEditor()->removeCurveNetwork(this);
    guiObj->getCurveEditor()->removeNode(this);

    //Remove from dope sheet
    guiObj->getDopeSheetEditor()->removeNode(this);


    //Remove nodegraph if group
    if (nodeDeleted && internalNode->getEffectInstance()) {
        NodeGroup* isGrp = internalNode->isEffectGroup();
        if (isGrp) {
            NodeGraphI* graph_i = isGrp->getNodeGraph();
            if (graph_i) {
                NodeGraph* graph = dynamic_cast<NodeGraph*>(graph_i);
                assert(graph);
                if (graph) {
                    guiObj->removeGroupGui(graph, true);
                }
            }
        }
    }

    // remove from clipboard if existing
    if (nodeDeleted && internalNode) {
        ///remove the node from the clipboard if it is
        NodeClipBoard &cb = appPTR->getNodeClipBoard();
        std::list<Serialization::NodeSerializationPtr>::iterator itNode = cb.nodes.begin();
        for (std::list<NodePtr>::iterator it = cb.sourceNodes.begin();
             it != cb.sourceNodes.end() && itNode != cb.nodes.end(); ++it, ++itNode) {
            if (*it == internalNode) {
                cb.nodes.erase(itNode);
                cb.sourceNodes.erase(it);
                break;
            }
        }
    }

    for (LinkLines::iterator it = _linkLines.begin(); it != _linkLines.end(); ++it) {
        delete it->arrow;
    }
    _linkLines.clear();

    // Newest first, the reverse of initialize() and initializeInputs(): a just-created node's edges
    // are the edge layer's last children, and Qt renumbers every child of that layer on the next
    // addition after any child but the last is removed.
    for (InputEdges::const_reverse_iterator it = _inputEdges.rbegin(); it != _inputEdges.rend(); ++it) {
        QGraphicsScene* scene = (*it)->scene();
        if (scene) {
            scene->removeItem( (*it) );
        }
        (*it)->setParentItem(0);
        delete *it;
    }
    _inputEdges.clear();

    if (_outputEdge) {
        QGraphicsScene* scene = _outputEdge->scene();
        if (scene) {
            scene->removeItem(_outputEdge);
        }
        _outputEdge->setParentItem(0);
        delete _outputEdge;
        _outputEdge = 0;
    }

    // A node destroyed from Python never gets its open panel closed first, and the viewer's
    // overlay pass walks the opened-panels list on its next paint.
    if (_settingsPanel) {
        guiObj->removeVisibleDockablePanel(_settingsPanel);
    }
    delete _settingsPanel;
    _settingsPanel = 0;
    setPanelViewerStepPending(false, 0);
} // NodeGui::destroyGuiItems

QSize
NodeGui::getSize() const
{
    QMutexLocker k(&_mtSafeSizeMutex);

    return QSize(_mtSafeWidth, _mtSafeHeight);
}

void
NodeGui::setSize(double w,
                 double h)
{
    resize(w, h);
}

void
NodeGui::onDisabledKnobToggled(bool disabled)
{
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }
    ///When received whilst the node is under a multi instance, let the MultiInstancePanel call this slot instead.
    if ( ( sender() == node.get() ) && node->isMultiInstance() ) {
        return;
    }

    int firstFrame, lastFrame;
    bool lifetimeEnabled = node->isLifetimeActivated(&firstFrame, &lastFrame);
    int curFrame = node->getApp()->getTimeLine()->currentFrame();
    bool enabled = ( !lifetimeEnabled || (curFrame >= firstFrame && curFrame <= lastFrame) ) && !disabled;

    applyDisabledState(!enabled);
    invalidateGraphNavigator();
    update();
    if (_graph) {
        _graph->noteNodeGeometryChanged(this);
    }
}

void
NodeGui::applyDisabledState(bool disabled)
{
    if (_pluginIcon) {
        _pluginIcon->setSvgDisabled(disabled);
    }
    if (!_disabledCross) {
        return;
    }
    _disabledCross->setVisible(disabled);
}

void
NodeGui::refreshFrameDependency()
{
    if (!_graph) {
        return;
    }
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    KnobBoolPtr disabledKnob = node->getDisabledKnob();
    if (disabledKnob && disabledKnob->hasAnimation()) {
        _graph->registerFrameDependentNode(this);
    }
}

void
NodeGui::onTimelineTimeChanged(SequenceTime time,
                               int /*reason*/)
{
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    KnobBoolPtr disabledKnob = node->getDisabledKnob();
    if (!disabledKnob || !disabledKnob->hasAnimation()) {
        return;
    }
    onDisabledKnobToggled(disabledKnob->getValueAtTime(time));
}

void
NodeGui::onStreamWarningsChanged()
{
    if (!_streamIssuesWarning) {
        return;
    }

    std::map<Node::StreamWarningEnum, QString> warnings;
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }
    node->getStreamWarnings(&warnings);
    if ( warnings.empty() ) {
        setIndicatorActive(eNodeBadgeStreamIssues, false);

        return;
    }
    QString tooltip;
    for (std::map<Node::StreamWarningEnum, QString>::iterator it = warnings.begin(); it != warnings.end(); ++it) {
        if ( it->second.isEmpty() ) {
            continue;
        }
        QString tt = QString::fromUtf8("<p><b>") + tr("Stream issue:") + QString::fromUtf8("</b></p>");
        tt += NATRON_NAMESPACE::convertFromPlainText(it->second.trimmed(), NATRON_NAMESPACE::WhiteSpaceNormal);
        tooltip += tt;
    }
    setNodeToolTip(tooltip);
    _streamIssuesWarning->setToolTip(tooltip);
    setIndicatorActive(eNodeBadgeStreamIssues, !tooltip.isEmpty());
}

////////////////////////////////////////// NodeGuiIndicator ////////////////////////////////////////////////////////

// Height in device pixels below which badge letters are not drawn, as for the graph's other
// non-essential text.
#define NODEGUI_BADGE_TEXT_MIN_HEIGHT_PX 6
#define NODEGUI_PLACEMENT_LETTER_LAYOUT_PX 32
#define NODEGUI_PLACEMENT_LETTER_HEIGHT_FRACTION 0.58
#define NODEGUI_PLACEMENT_LETTER_WIDTH_FRACTION 0.7

// The area a shape item with this outline and pen covers, as QGraphicsItem computes it.
static QPainterPath
strokedShape(const QPainterPath& path,
             const QPen& pen)
{
    if ((path == QPainterPath()) || (pen.style() == Qt::NoPen)) {
        return path;
    }
    QPainterPathStroker ps;
    ps.setCapStyle(pen.capStyle());
    ps.setWidth(pen.widthF() <= 0. ? qreal(0.00000001) : pen.widthF());
    ps.setJoinStyle(pen.joinStyle());
    ps.setMiterLimit(pen.miterLimit());
    QPainterPath p = ps.createStroke(path);
    p.addPath(path);

    return p;
}

static QRectF
layoutBadgeText(QTextLayout* layout)
{
    layout->setCacheEnabled(true);
    layout->beginLayout();
    while (layout->createLine().isValid()) {
    }
    layout->endLayout();
    qreal maxWidth = 0;
    qreal y = 0;
    for (int i = 0; i < layout->lineCount(); ++i) {
        QTextLine line = layout->lineAt(i);
        maxWidth = std::max(maxWidth, line.naturalTextWidth());
        line.setPosition(QPointF(0, y));
        y += line.height();
    }

    return QRectF(0, 0, maxWidth, y);
}

static QString
badgeLayoutText(const QString& text)
{
    QString tmp = text;
    tmp.replace(QLatin1Char('\n'), QChar::LineSeparator);

    return tmp;
}

NodeGuiIndicator::NodeGuiIndicator(NodeGuiDecorations* layer,
                                   const QString& text,
                                   const QPointF& topLeft,
                                   int width,
                                   int height,
                                   const QColor& fill,
                                   const QColor& textColor)
    : _layer(layer)
    , _index(0)
{
    NodeGuiDecorations::Badge b;
    int ellipseRad = width / 2;
    QPoint ellipsePos(topLeft.x() + (width / 2) - ellipseRad, -ellipseRad);
    b.ellipseRect = QRectF(ellipsePos.x(), ellipsePos.y(), width, height);
    b.ellipseBrush = QBrush(fill);
    b.hasText = true;
    b.text = text;
    b.textBrush = QBrush(textColor);
    QTextLayout layout(badgeLayoutText(text), layer->textFont());
    b.textRect = layoutBadgeText(&layout);
    b.textAnchor = b.textRect.center();
    // Centred at full size, then drawn scaled: refreshPosition() centres it at the drawn size.
    b.textPos = b.ellipseRect.center() - QPointF(b.textRect.width() / 2., b.textRect.height() / 2.);
    _index = layer->addBadge(b);
}

NodeGuiIndicator::NodeGuiIndicator(NodeGuiDecorations* layer,
                                   const QPainterPath& icon,
                                   const QPointF& center,
                                   double diameter,
                                   const QColor& fill,
                                   const QColor& iconColor)
    : _layer(layer)
    , _index(0)
{
    // A flat fill with a dark rim: a gradient with a light centre washes out a white glyph.
    NodeGuiDecorations::Badge b;
    const double rad = diameter / 2.;
    b.ellipseRect = QRectF(center.x() - rad, center.y() - rad, diameter, diameter);
    b.ellipseBrush = QBrush(fill);
    b.ellipsePen = QPen(fill.darker(250), std::max(1., diameter / 16.));
    b.hasIcon = true;
    b.icon = icon;
    b.iconPen = QPen(iconColor, std::max(1.25, diameter / 11.));
    b.iconPen.setCapStyle(Qt::RoundCap);
    b.iconPen.setJoinStyle(Qt::RoundJoin);
    b.iconPos = center;
    _index = layer->addBadge(b);
}

NodeGuiIndicator::NodeGuiIndicator(NodeGuiDecorations* layer,
                                   const QString& letter,
                                   PlacementBadgeEnum state,
                                   const QPointF& center,
                                   double diameter)
    : _layer(layer)
    , _index(layer->addBadge(NodeGuiDecorations::makePlacementBadge(letter, state, center, diameter)))
{
}

NodeGuiIndicator::~NodeGuiIndicator()
{
}

void
NodeGuiIndicator::setToolTip(const QString & tooltip)
{
    _layer->badge(_index).toolTip = tooltip;
}

void
NodeGuiIndicator::setActive(bool active)
{
    NodeGuiDecorations::Badge& b = _layer->badge(_index);
    if (b.active == active) {
        return;
    }
    b.active = active;
    _layer->badgeGeometryChanged();
}

bool
NodeGuiIndicator::isActive() const
{
    return _layer->badge(_index).active;
}

bool
NodeGuiIndicator::containsScenePos(const QPointF& scenePos) const
{
    const NodeGuiDecorations::Badge& b = _layer->badge(_index);
    if (!b.active || !_layer->isVisible()) {
        return false;
    }
    const QPointF local = _layer->mapFromScene(scenePos);
    const double rad = b.ellipseRect.width() / 2. + b.ellipsePen.widthF();
    const QPointF d = local - b.ellipseRect.center();

    return (d.x() * d.x() + d.y() * d.y()) <= rad * rad;
}

QRectF
NodeGuiIndicator::rect() const
{
    const NodeGuiDecorations* layer = _layer;

    return layer->badge(_index).ellipseRect;
}

void
NodeGuiIndicator::refreshPosition(const QPointF & center)
{
    NodeGuiDecorations::setBadgeCenter(&_layer->badge(_index), center);
    _layer->badgeGeometryChanged();
}

////////////////////////////////////////// NodeGuiDecorations ////////////////////////////////////////////////////////

NodeGuiDecorations::NodeGuiDecorations(NodeGraph* graph,
                                       QGraphicsItem* parent)
    : QGraphicsItem(parent)
    , _graph(graph)
    , _badges()
    , _textFont(badgeFont())
    , _textFontHeight(0)
    , _boundingRect()
    , _parts()
    , _partsWithoutText()
{
    _textFontHeight = QFontMetrics(_textFont).height();
    setVisible(false);
}

NodeGuiDecorations::~NodeGuiDecorations()
{
}

QFont
NodeGuiDecorations::badgeFont()
{
    QFont font;
    if (!appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled()) {
        font.setStyleStrategy(QFont::NoAntialias);
    }

    return font;
}

namespace {
struct PlacementBadgeColors {
    QColor fill;
    QColor letter;
};

PlacementBadgeColors
placementBadgeColors(PlacementBadgeEnum state)
{
    switch (state) {
    case ePlacementBadgeForced:

        return { QColor(130, 70, 190), QColor(255, 255, 255) };
    case ePlacementBadgeFallback:

        return { QColor(240, 165, 40), QColor(20, 20, 20) };
    case ePlacementBadgeAuto:
        break;
    }

    return { QColor(150, 150, 150), QColor(20, 20, 20) };
}
} // anon namespace

NodeGuiDecorations::Badge
NodeGuiDecorations::makePlacementBadge(const QString& letter,
                                       PlacementBadgeEnum state,
                                       const QPointF& center,
                                       double diameter)
{
    const PlacementBadgeColors colors = placementBadgeColors(state);
    const double rim = std::max(1., diameter / 16.);
    Badge b;
    // The rim is stroked half outside the ellipse.
    b.ellipseRect = QRectF(0., 0., diameter - rim, diameter - rim);
    b.ellipseBrush = QBrush(colors.fill);
    b.ellipsePen = QPen(colors.fill.darker(250), rim);
    b.hasText = true;
    b.text = letter;
    b.textBrush = QBrush(colors.letter);
    // The letter is laid out at a fixed size and scaled at paint time so that it keeps its proportion
    // to the disc at any zoom. Its ink, not the line box, is what is sized and centred.
    const double inner = std::max(1., diameter - 2. * rim);
    b.textFont = badgeFont();
    b.textFont.setPixelSize(NODEGUI_PLACEMENT_LETTER_LAYOUT_PX);
    b.hasTextFont = true;
    QTextLayout layout(badgeLayoutText(letter), b.textFont);
    b.textRect = layoutBadgeText(&layout);
    const QFontMetricsF metrics(b.textFont);
    QRectF ink = metrics.tightBoundingRect(letter);
    if (ink.isEmpty()) {
        ink = QRectF(0., -metrics.ascent(), metrics.averageCharWidth(), metrics.ascent());
    }
    ink.translate(0., layout.lineAt(0).ascent());
    b.textScale = std::min(NODEGUI_PLACEMENT_LETTER_HEIGHT_FRACTION * inner / ink.height(),
                           NODEGUI_PLACEMENT_LETTER_WIDTH_FRACTION * inner / ink.width());
    b.textAnchor = ink.center();
    setBadgeCenter(&b, center);

    return b;
}

void
NodeGuiDecorations::setBadgeCenter(Badge* badge,
                                   const QPointF& center)
{
    const QSizeF size = badge->ellipseRect.size();
    if (badge->hasIcon || badge->hasTextFont) {
        badge->ellipseRect = QRectF(center.x() - size.width() / 2., center.y() - size.height() / 2., size.width(), size.height());
    } else {
        // Letter badges in the graph's font sit on whole pixels.
        int ellipseRad = size.width() / 2;
        QPoint ellipsePos(center.x() - ellipseRad, center.y() - ellipseRad);
        badge->ellipseRect = QRectF(ellipsePos.x(), ellipsePos.y(), size.width(), size.height());
    }
    badge->iconPos = center;
    badge->textPos = badge->ellipseRect.center() - QPointF(badge->textAnchor.x() * badge->textScale, badge->textAnchor.y() * badge->textScale);
}

QRectF
NodeGuiDecorations::badgeBounds(const Badge& badge)
{
    const double rim = badge.ellipsePen.style() == Qt::NoPen ? 0. : badge.ellipsePen.widthF() / 2.;
    QRectF bounds = badge.ellipseRect.adjusted(-rim, -rim, rim, rim);
    if (badge.hasText) {
        bounds |= QRectF(badge.textPos, badge.textRect.size() * badge.textScale);
    }
    if (badge.hasIcon) {
        bounds |= strokedShape(badge.icon, badge.iconPen).translated(badge.iconPos).controlPointRect();
    }

    return bounds;
}

std::size_t
NodeGuiDecorations::addBadge(const Badge& badge)
{
    _badges.push_back(badge);
    badgeGeometryChanged();

    return _badges.size() - 1;
}

void
NodeGuiDecorations::badgeGeometryChanged()
{
    prepareGeometryChange();
    _parts.clear();
    _partsWithoutText.clear();
    _boundingRect = QRectF();
    bool anyActive = false;
    for (std::vector<Badge>::const_iterator it = _badges.begin(); it != _badges.end(); ++it) {
        if (!it->active) {
            continue;
        }
        anyActive = true;
        QPainterPath ellipsePath;
        ellipsePath.addEllipse(it->ellipseRect);
        QPainterPath ellipseShape = strokedShape(ellipsePath, it->ellipsePen);
        _parts.push_back(ellipseShape);
        _partsWithoutText.push_back(ellipseShape);
        if (it->hasText && !it->text.isEmpty()) {
            QPainterPath textShape;
            textShape.addRect(QRectF(it->textPos, it->textRect.size() * it->textScale));
            _parts.push_back(textShape);
        }
        if (it->hasIcon) {
            QPainterPath iconShape = strokedShape(it->icon, it->iconPen).translated(it->iconPos);
            _parts.push_back(iconShape);
            _partsWithoutText.push_back(iconShape);
        }
    }
    for (std::vector<QPainterPath>::const_iterator it = _parts.begin(); it != _parts.end(); ++it) {
        _boundingRect |= it->controlPointRect();
    }
    if (isVisible() != anyActive) {
        setVisible(anyActive);
    } else {
        update();
    }
    if (_graph) {
        _graph->noteNodeGeometryChanged(dynamic_cast<NodeGui*>(parentItem()));
        _graph->invalidateNavigatorImage();
    }
}

void
NodeGuiDecorations::refreshToolTipAt(const QPainterPath& pathLocal)
{
    QString tip;
    // Last added is topmost, as the separate items were.
    for (std::vector<Badge>::const_reverse_iterator it = _badges.rbegin(); it != _badges.rend(); ++it) {
        if (!it->active || it->toolTip.isEmpty()) {
            continue;
        }
        QPainterPath ellipsePath;
        ellipsePath.addEllipse(it->ellipseRect);
        if (pathLocal.intersects(strokedShape(ellipsePath, it->ellipsePen))) {
            tip = it->toolTip;
            break;
        }
    }
    if (toolTip() != tip) {
        setToolTip(tip);
    }
}

bool
NodeGuiDecorations::collidesWithPathIgnoringText(const QPainterPath& path) const
{
    for (std::vector<QPainterPath>::const_iterator it = _partsWithoutText.begin(); it != _partsWithoutText.end(); ++it) {
        if (path.intersects(*it)) {
            return true;
        }
    }

    return false;
}

bool
NodeGuiDecorations::collidesWithPath(const QPainterPath& path,
                                     Qt::ItemSelectionMode mode) const
{
    if ((mode != Qt::IntersectsItemShape) || path.isEmpty()) {
        return QGraphicsItem::collidesWithPath(path, mode);
    }
    // Each badge part on its own, as each was a separate item: the parts overlap, and a single
    // path made of them would leave holes where they do.
    for (std::vector<QPainterPath>::const_iterator it = _parts.begin(); it != _parts.end(); ++it) {
        if (path.intersects(*it)) {
            return true;
        }
    }

    return false;
}

QRectF
NodeGuiDecorations::boundingRect() const
{
    return _boundingRect;
}

QPainterPath
NodeGuiDecorations::shape() const
{
    QPainterPath ret;
    for (std::vector<QPainterPath>::const_iterator it = _parts.begin(); it != _parts.end(); ++it) {
        ret = ret.united(*it);
    }

    return ret;
}

void
NodeGuiDecorations::paint(QPainter* painter,
                          const QStyleOptionGraphicsItem* /*option*/,
                          QWidget* /*widget*/)
{
    const bool navigatorRender = _graph && _graph->isDoingNavigatorRender();
    if (!navigatorRender && _graph && _graph->isLowDetail()) {
        return;
    }
    // Later badges draw over earlier ones where they overlap.
    for (std::vector<Badge>::const_iterator it = _badges.begin(); it != _badges.end(); ++it) {
        if (it->active) {
            paintBadge(painter, *it, _textFont, _textFontHeight, !navigatorRender);
        }
    }
}

void
NodeGuiDecorations::paintBadge(QPainter* painter,
                               const Badge& badge,
                               const QFont& font,
                               int fontHeight,
                               bool drawText)
{
    painter->setPen(badge.ellipsePen);
    painter->setBrush(badge.ellipseBrush);
    painter->drawEllipse(badge.ellipseRect);

    if (badge.hasText && !badge.text.isEmpty() && drawText) {
        painter->save();
        painter->translate(badge.textPos);
        painter->scale(badge.textScale, badge.textScale);
        const QTransform& t = painter->worldTransform();
        QPoint top = t.map(QPointF(0, 0)).toPoint();
        QPoint btm = t.map(QPointF(0, badge.hasTextFont ? badge.textRect.height() : fontHeight)).toPoint();
        if (std::abs(btm.y() - top.y()) >= NODEGUI_BADGE_TEXT_MIN_HEIGHT_PX) {
            QTextLayout layout(badgeLayoutText(badge.text), badge.hasTextFont ? badge.textFont : font);
            QPen p;
            p.setBrush(badge.textBrush);
            painter->setPen(p);
            painter->setBrush(Qt::NoBrush);
            layoutBadgeText(&layout);
            layout.draw(painter, QPointF(0, 0));
        }
        painter->restore();
    }

    if (badge.hasIcon) {
        painter->save();
        painter->translate(badge.iconPos);
        painter->setPen(badge.iconPen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(badge.icon);
        painter->restore();
    }
}

////////////////////////////////////////// NodeGuiDisabledCross ////////////////////////////////////////////////////////

NodeGuiDisabledCross::NodeGuiDisabledCross(NodeGraph* graph,
                                           QGraphicsItem* parent,
                                           const QPen& pen)
    : QGraphicsItem(parent)
    , _graph(graph)
    , _pen(pen)
    , _shape()
{
}

NodeGuiDisabledCross::~NodeGuiDisabledCross()
{
}

void
NodeGuiDisabledCross::setLines(const QLineF& first,
                               const QLineF& second)
{
    if ((_lines[0] == first) && (_lines[1] == second)) {
        return;
    }
    prepareGeometryChange();
    _lines[0] = first;
    _lines[1] = second;
    _parts[0] = QPainterPath();
    _parts[1] = QPainterPath();
    _boundingRect = QRectF();
    for (int i = 0; i < 2; ++i) {
        QPainterPath line;
        if (_lines[i] != QLineF()) {
            line.moveTo(_lines[i].p1());
            line.lineTo(_lines[i].p2());
        }
        _parts[i] = strokedShape(line, _pen);
        _boundingRect |= _parts[i].controlPointRect();
    }
    _shape = _parts[0].united(_parts[1]);
}

bool
NodeGuiDisabledCross::collidesWithPath(const QPainterPath& path,
                                       Qt::ItemSelectionMode mode) const
{
    if ((mode != Qt::IntersectsItemShape) || path.isEmpty()) {
        return QGraphicsItem::collidesWithPath(path, mode);
    }

    return path.intersects(_parts[0]) || path.intersects(_parts[1]);
}

QRectF
NodeGuiDisabledCross::boundingRect() const
{
    return _boundingRect;
}

QPainterPath
NodeGuiDisabledCross::shape() const
{
    return _shape;
}

void
NodeGuiDisabledCross::paint(QPainter* painter,
                            const QStyleOptionGraphicsItem* /*option*/,
                            QWidget* /*widget*/)
{
    if (_graph && !_graph->isDoingNavigatorRender() && _graph->isLowDetail()) {
        return;
    }
    painter->setPen(_pen);
    painter->drawLine(_lines[0]);
    painter->drawLine(_lines[1]);
}

NodeGuiTileGlyph::NodeGuiTileGlyph(NodeGraph* graph,
                                   QGraphicsItem* parent,
                                   NodeShape::GlyphEnum glyph)
    : QGraphicsItem(parent)
    , _graph(graph)
    , _glyph(glyph)
    , _center(0., 0.)
    , _radius(0.)
{
    setAcceptedMouseButtons(Qt::NoButton);
    setAcceptHoverEvents(false);
}

NodeGuiTileGlyph::~NodeGuiTileGlyph()
{
}

void
NodeGuiTileGlyph::setDisc(const QPointF& center,
                          double radius)
{
    if ((_center == center) && (_radius == radius)) {
        return;
    }
    prepareGeometryChange();
    _center = center;
    _radius = std::max(0., radius);
}

QRectF
NodeGuiTileGlyph::boundingRect() const
{
    return QRectF(_center.x() - _radius, _center.y() - _radius, 2. * _radius, 2. * _radius);
}

QPainterPath
NodeGuiTileGlyph::shape() const
{
    return QPainterPath();
}

static QPainterPath
linkGlyphPath(double s)
{
    QPainterPath path;
    const double length = 0.74 * s;
    const double thickness = 0.4 * s;
    path.addRoundedRect(QRectF(-0.64 * s, -thickness / 2., length, thickness), thickness / 2., thickness / 2.);
    path.addRoundedRect(QRectF(-0.1 * s, -thickness / 2., length, thickness), thickness / 2., thickness / 2.);

    return QTransform().rotate(-45.).map(path);
}

void
NodeGuiTileGlyph::paint(QPainter* painter,
                        const QStyleOptionGraphicsItem* /*option*/,
                        QWidget* /*widget*/)
{
    if (_radius <= 0.) {
        return;
    }
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(0, 0, 0, 115));
    painter->drawEllipse(_center, _radius, _radius);

    // Zoomed out or in the navigator the symbol is too small to read, and the disc alone still
    // marks the tile.
    const bool detailed = !_graph || (!_graph->isDoingNavigatorRender() && !_graph->isLowDetail());
    if (detailed && (_glyph != NodeShape::eGlyphNone)) {
        QPen pen(QColor(240, 240, 240));
        pen.setWidthF(_radius * 0.16);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter->setPen(pen);
        painter->setBrush(Qt::NoBrush);
        painter->translate(_center);
        painter->drawPath((_glyph == NodeShape::eGlyphAnchor) ? anchorGlyphPath(_radius) : linkGlyphPath(_radius));
    }
    painter->restore();
}

NodeGuiMessageBadge::NodeGuiMessageBadge(NodeGraph* graph,
                                         QGraphicsItem* parent,
                                         double diameter)
    : QGraphicsItem(parent)
    , _graph(graph)
    , _diameter(diameter)
    , _isError(true)
    , _fill(nodeErrorColor())
    , _center(0., 0.)
    , _outline()
    , _mark()
{
    refreshShapes();
}

NodeGuiMessageBadge::~NodeGuiMessageBadge()
{
}

void
NodeGuiMessageBadge::setSeverity(bool isError,
                                 const QColor& fill)
{
    if ((isError == _isError) && (fill == _fill)) {
        return;
    }
    if (isError != _isError) {
        prepareGeometryChange();
    }
    _isError = isError;
    _fill = fill;
    refreshShapes();
    update();
}

void
NodeGuiMessageBadge::setCenter(const QPointF& center)
{
    if (center == _center) {
        return;
    }
    prepareGeometryChange();
    _center = center;
    refreshShapes();
}

void
NodeGuiMessageBadge::refreshShapes()
{
    const double r = _diameter / 2.;
    _outline = QPainterPath();
    if (_isError) {
        _outline.addEllipse(_center, r, r);
    } else {
        QPolygonF triangle;
        triangle << QPointF(_center.x(), _center.y() - r)
                 << QPointF(_center.x() + r, _center.y() + r * 0.8)
                 << QPointF(_center.x() - r, _center.y() + r * 0.8);
        _outline.addPolygon(triangle);
        _outline.closeSubpath();
    }

    // The mark is a filled path rather than a glyph so that it stays centred and crisp at any zoom.
    const double barWidth = _diameter * 0.16;
    const double top = _isError ? _center.y() - r * 0.55 : _center.y() - r * 0.3;
    const double barBottom = _isError ? _center.y() + r * 0.2 : _center.y() + r * 0.15;
    const double dotTop = barBottom + barWidth * 0.7;
    _mark = QPainterPath();
    _mark.addRoundedRect(QRectF(_center.x() - barWidth / 2., top, barWidth, barBottom - top), barWidth / 2., barWidth / 2.);
    _mark.addEllipse(QRectF(_center.x() - barWidth / 2., dotTop, barWidth, barWidth));
}

QRectF
NodeGuiMessageBadge::boundingRect() const
{
    return _outline.boundingRect().adjusted(-1., -1., 1., 1.);
}

QPainterPath
NodeGuiMessageBadge::shape() const
{
    return _outline;
}

void
NodeGuiMessageBadge::paint(QPainter* painter,
                           const QStyleOptionGraphicsItem* /*option*/,
                           QWidget* /*widget*/)
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    const double diameterPx = painter->worldTransform().map(QLineF(0., 0., 0., _diameter)).length();
    // A one-pixel outline on a badge only a few pixels across would cover all of its fill and
    // leave a dark speck instead of the severity colour.
    if (diameterPx >= 8.) {
        QPen outlinePen(QColor(0, 0, 0, 160));
        outlinePen.setCosmetic(true);
        outlinePen.setJoinStyle(Qt::RoundJoin);
        painter->setPen(outlinePen);
    } else {
        painter->setPen(Qt::NoPen);
    }
    painter->setBrush(_fill);
    painter->drawPath(_outline);
    // Skipped once too small to read; the coloured shape alone still marks the node.
    if (diameterPx >= 6. && !(_graph && _graph->isDoingNavigatorRender())) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(_isError ? QColor(255, 255, 255) : QColor(30, 20, 0));
        painter->drawPath(_mark);
    }
    painter->restore();
}

///////////////////

void
NodeGui::setScale_natron(double scale)
{
    setScale(scale);
    for (InputEdges::iterator it = _inputEdges.begin(); it != _inputEdges.end(); ++it) {
        (*it)->setScale(scale);
    }

    if (_outputEdge) {
        _outputEdge->setScale(scale);
    }
    refreshEdges();
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        update();
        return;
    }
    const NodesWList & outputs = node->getGuiOutputs();
    for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
        NodePtr output = it->lock();
        if (output) {
            output->doRefreshEdgesGUI();
        }
    }
    update();
}

void
NodeGui::removeHighlightOnAllEdges()
{
    for (InputEdges::iterator it = _inputEdges.begin(); it != _inputEdges.end(); ++it) {
        (*it)->setUseHighlight(false);
    }
    if (_outputEdge) {
        _outputEdge->setUseHighlight(false);
    }
}

Edge*
NodeGui::getInputArrow(int inputNb) const
{
    if (inputNb == -1) {
        return _outputEdge;
    }
    if ( inputNb >= (int)_inputEdges.size() ) {
        return 0;
    }

    return _inputEdges[inputNb];
}

Edge*
NodeGui::getOutputArrow() const
{
    return _outputEdge;
}

void
NodeGui::runDeferredRefreshes(int refreshes)
{
    if ((refreshes & NodeGraph::eDeferredRefreshName) && _nameItemHtmlDeferred) {
        setNameItemHtmlNow(_deferredLabel);
    }
    if (refreshes & NodeGraph::eDeferredRefreshEdgeLines) {
        for (std::vector<Edge*>::iterator it = _inputEdges.begin(); it != _inputEdges.end(); ++it) {
            if (*it) {
                (*it)->initLineNow();
            }
        }
        if (_outputEdge) {
            _outputEdge->initLineNow();
        }
    }
    if (refreshes & (NodeGraph::eDeferredRefreshDataKindPen | NodeGraph::eDeferredRefreshDataKindPenForced)) {
        refreshEdgesDataKindPenNow((refreshes & NodeGraph::eDeferredRefreshDataKindPenForced) != 0);
    }
}

void
NodeGui::setNameItemHtml(const QString& label)
{
    if (_initializingGui || (_graph && _graph->deferNodeRefresh(this, NodeGraph::eDeferredRefreshName))) {
        _deferredLabel = label;
        _nameItemHtmlDeferred = true;

        return;
    }
    setNameItemHtmlNow(label);
}

void
NodeGui::setNameItemHtmlNow(const QString& label)
{
    _nameItemHtmlDeferred = false;
    NodePtr node = getNode();
    if (!_graph->getGui() || !_nameItem || !node) {
        return;
    }
    const NodeShape& tileShape = nodeShape();
    const QString name = tileShape.showsScriptName ? QString::fromUtf8(node->getScriptName().c_str()) : QString();

    NameItemInputs inputs;
    inputs.name = name;
    inputs.label = label;
    inputs.channelsExtraLabel = _channelsExtraLabel;
    inputs.framed = (tileShape.labelPlacement == NodeShape::eLabelFramedHeader);
    inputs.antialias = appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled();
    inputs.applicationFont = QApplication::font();
    if (_nameItemInputsSet && (inputs == _nameItemInputs)) {
        // Same text, font and layout: only the body colour the text contrasts with may have moved.
        const QColor color = _nameItemHasUserFontColor ? _nameItemInputs.userFontColor : ThemedIcon::contrastingLineColor(getNameBackgroundColor());
        if (_nameItem->defaultTextColor() != color) {
            _nameItem->setDefaultTextColor(color);
            // A faded node's label ignores its own update().
            _graph->repaintLowDetailItem(this);
        }

        return;
    }

    NodeLabelText text = makeNodeLabelText(name, label, _channelsExtraLabel, inputs.framed, inputs.antialias);
    _nameItemHasUserFontColor = text.hasUserFontColor;
    inputs.userFontColor = text.userFontColor;
    if (node->getPluginID() == PLUGINID_NATRON_ANCHOR) {
        removeLabelFontSizeAttribute(&text.html);
    }
    const bool hadContentLayout = _nameItemInputsSet;
    _nameItemInputs = inputs;
    _nameItemInputsSet = true;

    _nameItem->setDefaultTextColor(_nameItemHasUserFontColor ? text.userFontColor : ThemedIcon::contrastingLineColor(getNameBackgroundColor()));
    _nameItem->setFont(text.font);
    _nameItem->setHtml(text.html);
    if (!inputs.framed) {
        indentWrappedLabelLines(_nameItem);
    }
    _nameItem->adjustSize();
    nameItemTextChanged();

    resizeToContent(!label.isEmpty(), hadContentLayout);
} // setNameItemHtml

NodeGui::NodeLabelText
NodeGui::makeNodeLabelText(const QString& name,
                           const QString& label,
                           const QString& channelsExtraLabel,
                           bool framed,
                           bool antialias)
{
    QString textLabel;

    if ( !label.isEmpty() ) {
        QString labelCopy = label;

        ///remove any custom data tag natron might have added
        QString startCustomTag = QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_START);
        int startCustomData = labelCopy.indexOf(startCustomTag);
        if (startCustomData != -1) {
            labelCopy.remove( startCustomData, startCustomTag.size() );

            QString endCustomTag = QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_END);
            int endCustomData = labelCopy.indexOf(endCustomTag, startCustomData);
            assert(endCustomData != -1);
            labelCopy.remove(endCustomData, endCustomTag.size());
        }

        ///add the node name into the html encoded label
        int startFontTag = labelCopy.indexOf( QString::fromUtf8("<font size=") );
        if (startFontTag != -1) {
            QString toFind = QString::fromUtf8("\">");
            int endFontTag = labelCopy.indexOf(toFind, startFontTag);
            if (endFontTag != -1) {
                endFontTag += toFind.size();
            }
            QString toInsert = name.trimmed();
            int labelEndPos = -1;
            // is there really something before the closing font tag? if yes, insert a newline
            if (endFontTag != -1) {
                labelEndPos = labelCopy.indexOf(QString::fromUtf8("</font>"), endFontTag);
                if ((labelEndPos != endFontTag) && !toInsert.isEmpty()) {
                    toInsert += QLatin1Char('\n');
                }
            }
            if (!channelsExtraLabel.isEmpty()) {
                QString extra = QLatin1Char('\n') + channelsExtraLabel;
                if (labelEndPos != -1) {
                    labelCopy.insert(labelEndPos, extra);
                } else {
                    toInsert += extra;
                }
            }
            labelCopy.insert(endFontTag == -1 ? 0 : endFontTag, toInsert);
        } else {
            if (!name.trimmed().isEmpty()) {
                labelCopy.prepend(name.trimmed() + QLatin1Char('\n'));
            }
            if (!channelsExtraLabel.isEmpty()) {
                labelCopy.append(QLatin1Char('\n') + channelsExtraLabel.trimmed());
            }
        }
        textLabel.append(labelCopy);
    } else {
        textLabel.append(name + QLatin1Char('\n') + channelsExtraLabel);
    }
    QString finalText;
    finalText += textLabel.trimmed();

    replaceLineBreaksWithHtmlParagraph(finalText);

    // A backdrop's framed title stays centred; every other node's label reads left-aligned.
    finalText.prepend(QString::fromUtf8(framed ? "<div align=\"center\">" : "<div align=\"left\">"));
    finalText.append( QString::fromUtf8("</div>") );

    NodeLabelText text;
    text.hasUserFontColor = takeUserLabelFontColor(&finalText, &text.userFontColor);
    if (finalText.indexOf(QString::fromUtf8(kFontSizeTag)) != -1) {
        QColor colorFromTag;
        KnobGuiString::parseFont(finalText, &text.font, &colorFromTag);
    } else {
        text.font = QApplication::font();
    }
    if (!antialias) {
        text.font.setStyleStrategy(QFont::NoAntialias);
    }
    text.html = finalText;

    return text;
} // NodeGui::makeNodeLabelText

NodeGui::NodeLabelText
NodeGui::getUserLabelText() const
{
    return makeNodeLabelText(QString(), _nodeLabel, QString(), false, appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled());
}

void
NodeGui::indentWrappedLabelLines(NodeGraphTextItem* item)
{
    applyLabelHangingIndent(item->document(), TO_DPIX(NATRON_NODE_LABEL_WRAP_INDENT));
}

void
NodeGui::onLayerSelectionChanged()
{
    NodePtr internalNode = getNode();
    if (!internalNode) {
        return;
    }

    QString extraLayerStr;
    const MissingPluginNode* placeholder = dynamic_cast<const MissingPluginNode*>(internalNode->getEffectInstance().get());
    if (placeholder) {
        extraLayerStr = QString::fromUtf8("<font color=\"%1\">%2</font>")
                            .arg(missingPluginColor().name())
                            .arg(placeholder->getMissingSummary().toHtmlEscaped());
    }
    KnobIPtr layerKnob = internalNode->getLayerKnob();
    if (layerKnob) {
        std::string summary;
        if (KnobChannelSet* isChannelSet = dynamic_cast<KnobChannelSet*>(layerKnob.get())) {
            std::list<ImageLayerDesc> present;
            internalNode->listLayersForKnob(layerKnob, &present);
            summary = isChannelSet->getSummary(present);
        } else if (KnobLayerSelect* isLayerSelect = dynamic_cast<KnobLayerSelect*>(layerKnob.get())) {
            summary = isLayerSelect->getSummary();
        }
        // The bare rgba label is the implicit default (every channel of the colour plane);
        // the knob's persisted default value does not always encode it, so compare on text.
        if (summary == kNatronColorViewRGBA) {
            summary.clear();
        }
        if (!summary.empty()) {
            extraLayerStr.push_back(QLatin1Char('('));
            extraLayerStr.append(QString::fromUtf8(summary.c_str()));
            extraLayerStr.push_back(QLatin1Char(')'));
        }
    }
    if (extraLayerStr == _channelsExtraLabel) {
        return;
    }
    _channelsExtraLabel = extraLayerStr;
    setNameItemHtml(_nodeLabel);
}

void
NodeGui::refreshNodeText(const QString & label)
{
    if ( !_graph->getGui() ) {
        return;
    }
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }
    _nodeLabel = label;
    if ( node->isMultiInstance() ) {
        ///The multi-instances store in the kNatronOfxParamStringSublabelName knob the name of the instance
        ///Since the "main-instance" is the one displayed on the node-graph we don't want it to display its name
        ///hence we remove it
        _nodeLabel = KnobGuiString::removeNatronHtmlTag(_nodeLabel);
    }
    replaceLineBreaksWithHtmlParagraph(_nodeLabel); ///< maybe we should do this in the knob itself when the user writes ?
    setNameItemHtml(_nodeLabel);

    // For the merge nodes, set its operator icon
    if (node->getPlugin()->getPluginID() == QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE)) {
        QString subLabelContent = KnobGuiString::getNatronHtmlTagContent(label);
        if  ( !subLabelContent.isEmpty() ) {
            //Remove surrounding parenthesis
            if ( subLabelContent[0] == QLatin1Char('(') ) {
                subLabelContent.remove(0, 1);
            }
            if ( subLabelContent[subLabelContent.size() - 1] == QLatin1Char(')') ) {
                subLabelContent.remove(subLabelContent.size() - 1, 1);
            }
        }
        assert(_presetIcon);
        if (_presetIcon) {
            QPixmap pix;
            getPixmapForMergeOperator(subLabelContent, &pix);
            if ( pix.isNull() ) {
                _presetIcon->setVisible(false);
            } else {
                _presetIcon->setVisible(true);
                _presetIcon->setPixmap(pix);
            }
        }
        refreshSize();
    }
}

QColor
NodeGui::getCurrentColor() const
{
    QMutexLocker k(&_currentColorMutex);

    return _currentColor;
}

void
NodeGui::setCurrentColor(const QColor & c)
{
    {
        QMutexLocker k(&_currentColorMutex);
        _currentColor = c;
    }
    Q_EMIT colorChanged(c);
    refreshCurrentBrush();
    refreshPanelColorIndicator();
    // A template's hull takes its template node's colour.
    if (_graph && (QThread::currentThread() == qApp->thread())) {
        _graph->scheduleLoopBlockRefresh(false);
    }
}

void
NodeGui::setUserColor(const QColor& c)
{
    {
        QMutexLocker k(&_currentColorMutex);
        _hasUserColor = true;
        _userColor = c;
    }
    refreshCurrentBrush();
    refreshPanelColorIndicator();
}

void
NodeGui::clearUserColor()
{
    if (colorIsBody()) {
        QColor defaultColor;
        if (getCategoryColor(getNode(), &defaultColor)) {
            setCurrentColor(defaultColor);
        }

        return;
    }
    {
        QMutexLocker k(&_currentColorMutex);
        _hasUserColor = false;
        _userColor = QColor();
    }
    refreshCurrentBrush();
    refreshPanelColorIndicator();
}

void
NodeGui::refreshPanelColorIndicator()
{
    if (_settingsPanel) {
        QColor color;
        if (!getUserColor(&color)) {
            color = getCurrentColor();
        }
        _settingsPanel->setCurrentColor(color);
    }
}

void
NodeGui::clearUserColorByUser()
{
    clearUserColor();
    storeUserColorInNode(false, QColor());
}

void
NodeGui::resizeByUser(int width,
                      int height)
{
    if (!canResize()) {
        return;
    }
    resize(width, height);
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    int w, h;
    {
        QMutexLocker k(&_mtSafeSizeMutex);
        w = _mtSafeWidth;
        h = _mtSafeHeight;
    }
    node->setLayoutFromGuiSize(w, h);
}

bool
NodeGui::hasUserColor() const
{
    QMutexLocker k(&_currentColorMutex);

    return _hasUserColor;
}

bool
NodeGui::getUserColor(QColor* color) const
{
    QMutexLocker k(&_currentColorMutex);

    if (!_hasUserColor) {
        return false;
    }
    *color = _userColor;

    return true;
}

void
NodeGui::refreshCategoryColor()
{
    if (colorIsBody()) {
        return;
    }
    QColor color;
    if (getCategoryColor(getNode(), &color) && (color != getCurrentColor())) {
        setCurrentColor(color);
    }
}

void
NodeGui::setOverlayColor(const QColor& c)
{
    if (_settingsPanel) {
        _settingsPanel->setOverlayColor(c);
    }
}

void
NodeGui::setOverlayColor(double r,
                         double g,
                         double b)
{
    setOverlayColor(QColor::fromRgbF(r, g, b));
}

void
NodeGui::onSwitchInputActionTriggered()
{
    NodePtr node = getNode();

    if (node && node->getNInputs() >= 2) {
        node->switchInput0And1();
        std::list<ViewerInstance* > viewers;
        node->hasViewersConnected(&viewers);
        for (std::list<ViewerInstance* >::iterator it = viewers.begin(); it != viewers.end(); ++it) {
            (*it)->renderCurrentFrame(true);
        }
        update();
        node->getApp()->triggerAutoSave();
    }
}

///////////////////

TextItem::TextItem(QGraphicsItem* parent )
    : QGraphicsTextItem(parent)
    , _alignement(Qt::AlignCenter)
{
    init();
}

TextItem::TextItem(const QString & text,
                   QGraphicsItem* parent)
    : QGraphicsTextItem(text, parent)
    , _alignement(Qt::AlignCenter)
{
    init();
}

void
TextItem::setAlignment(Qt::Alignment alignment)
{
    _alignement = alignment;
    QTextBlockFormat format;
    format.setAlignment(alignment);
    QTextCursor cursor = textCursor();      // save cursor position
    int position = textCursor().position();
    cursor.select(QTextCursor::Document);
    cursor.mergeBlockFormat(format);
    cursor.clearSelection();
    cursor.setPosition(position);           // restore cursor position
    setTextCursor(cursor);
}

int
TextItem::type() const
{
    return Type;
}

void
TextItem::updateGeometry(int,
                         int,
                         int)
{
    updateGeometry();
}

void
TextItem::updateGeometry()
{
    QPointF topRightPrev = boundingRect().topRight();

    setTextWidth(-1);
    setTextWidth( boundingRect().width() );
    setAlignment(_alignement);
    QPointF topRight = boundingRect().topRight();

    if (_alignement & Qt::AlignRight) {
        setPos( pos() + (topRightPrev - topRight) );
    }
}

void
TextItem::init()
{
    updateGeometry();
    connect( document(), SIGNAL(contentsChange(int,int,int)),
             this, SLOT(updateGeometry(int,int,int)) );
}

void
NodeGui::refreshKnobsAfterTimeChange(bool onlyTimeEvaluationKnobs,
                                     SequenceTime time)
{
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }
    if ( ( _settingsPanel && !_settingsPanel->isClosed() ) ) {
        if (onlyTimeEvaluationKnobs) {
            node->getEffectInstance()->refreshAfterTimeChangeOnlyKnobsWithTimeEvaluation(time);
        } else {
            node->getEffectInstance()->refreshAfterTimeChange(false, time);
        }
    } else if ( !node->getParentMultiInstanceName().empty() ) {
        node->getEffectInstance()->refreshInstanceSpecificKnobsOnly(false, time);
    }
}

void
NodeGui::onSettingsPanelClosedChanged(bool closed)
{
    if (!_settingsPanel) {
        return;
    }

    DockablePanel* panel = dynamic_cast<DockablePanel*>( sender() );
    assert(panel);
    if (panel == _settingsPanel) {
        ///if it is a multiinstance, notify the multi instance panel
        if (_mainInstancePanel) {
            _settingsPanel->getMultiInstancePanel()->onSettingsPanelClosed(closed);
        } else {
            NodePtr node = getNode();
            assert(node);
            if (node && !closed) {
                SequenceTime time = node->getApp()->getTimeLine()->currentFrame();
                node->getEffectInstance()->refreshAfterTimeChange(false, time);
            }
        }
    }
}

MultiInstancePanelPtr NodeGui::getMultiInstancePanel() const
{
    if (_settingsPanel) {
        return _settingsPanel->getMultiInstancePanel();
    } else {
        return MultiInstancePanelPtr();
    }
}

TrackerPanel*
NodeGui::getTrackerPanel() const
{
    return _settingsPanel ? _settingsPanel->getTrackerPanel() : 0;
}

void
NodeGui::setParentMultiInstance(const NodeGuiPtr & node)
{
    _parentMultiInstance = node;
}

void
NodeGui::refreshLinkLinesAppearance()
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    float r, g, b;
    QColor linkColor, expressionColor, drivenColor;

    settings->getLinkLineColor(&r, &g, &b);
    linkColor.setRgbF(r, g, b);
    settings->getExpressionLineColor(&r, &g, &b);
    expressionColor.setRgbF(r, g, b);
    double dr, dg, db;
    settings->getDrivenColor(&dr, &dg, &db);
    drivenColor.setRgbF(dr, dg, db);

    std::set<NodeGuiPtr> partners;
    for (LinkLines::iterator it = _linkLines.begin(); it != _linkLines.end(); ++it) {
        const bool isExpression = (it->kind == eLinkLineKindExpression) || (it->kind == eLinkLineKindCurveExport);
        const QColor& color = (it->kind == eLinkLineKindCurveExport) ? drivenColor : (isExpression ? expressionColor : linkColor);
        it->arrow->setColor(color);
        it->arrow->setArrowHeadColor(color.lighter(150));
        it->arrow->setVisible(isLinkLineShown(*it));
        it->arrow->update();
        const NodePtr partner = it->partner.lock();
        const NodeGuiPtr partnerGui = partner ? std::dynamic_pointer_cast<NodeGui>(partner->getNodeGui()) : NodeGuiPtr();
        if (partnerGui) {
            partners.insert(partnerGui);
        }
    }
    for (std::set<NodeGuiPtr>::const_iterator it = partners.begin(); it != partners.end(); ++it) {
        refreshParallelLinkLines(*it);
    }
}

bool
NodeGui::isLinkLineShown(const LinkLine& line) const
{
    if (line.invalid || !_graph || !_graph->areKnobLinksVisible()) {
        return false;
    }
    // The graph's switch is a session-wide master over both per-kind preferences.
    SettingsPtr settings = appPTR->getCurrentSettings();
    const bool isExpression = (line.kind == eLinkLineKindExpression) || (line.kind == eLinkLineKindCurveExport);

    return isExpression ? settings->isExpressionLinesVisible() : settings->isLinkLinesVisible();
}

void
NodeGui::refreshParallelLinkLines(const NodeGuiPtr& partnerGui)
{
    const NodePtr node = getNode();
    const NodePtr partner = partnerGui ? partnerGui->getNode() : NodePtr();
    if (!node || !partner || (partner == node)) {
        return;
    }
    std::vector<ParallelLinkLine> lines;
    std::vector<std::pair<LinkArrow*, bool>> arrows;
    const auto collect = [&lines, &arrows](const NodeGui& owner, const Node* other, bool ownedByLower) {
        for (LinkLines::const_iterator it = owner._linkLines.begin(); it != owner._linkLines.end(); ++it) {
            if (!it->arrow || (it->partner.lock().get() != other)) {
                continue;
            }
            if (!owner.isLinkLineShown(*it)) {
                it->arrow->setParallelOffset(0.);
                continue;
            }
            ParallelLinkLine line;
            line.kind = it->kind;
            line.ownedByLower = ownedByLower;
            lines.push_back(line);
            arrows.push_back(std::make_pair(it->arrow, ownedByLower));
        }
    };
    const bool thisIsLower = node.get() < partner.get();
    collect(*this, partner.get(), thisIsLower);
    collect(*partnerGui, node.get(), !thisIsLower);
    const std::vector<double> placed = getParallelLinkSlots(lines);
    for (std::size_t i = 0; i < arrows.size(); ++i) {
        // An arrow runs from its owner to the partner, so one drawn by the higher node runs
        // against the pair's reference direction and its normal is flipped.
        arrows[i].first->setParallelOffset(arrows[i].second ? placed[i] : -placed[i]);
    }
}

void
NodeGui::onParentMultiInstancePositionChanged(int x,
                                              int y)
{
    refreshPosition(x, y, true);
}

void
NodeGui::onInternalNameChanged(const QString & s)
{
    setNameItemHtml(_nodeLabel);
    for (std::size_t i = 0; i < _inputEdges.size(); ++i) {
        _inputEdges[i]->refreshScriptData();
    }
    if (_outputEdge) {
        _outputEdge->refreshScriptData();
    }

    if (_settingsPanel) {
        _settingsPanel->setName(s);
    }
    scene()->update();
}

void
NodeGui::setName(const QString & newName)
{
    std::string stdName = newName.toStdString();

    stdName = NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(stdName);

    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }
    try {
        node->setScriptName(stdName);
    } catch (const std::exception& e) {
        Notifications::error(tr("Rename").toStdString(), tr("Could not set node script-name to ").toStdString() + stdName + ": " + e.what());
        return;
    }
    // The panel's name field still holds the typed text when it made no rename (same name after sanitising).
    onInternalNameChanged(QString::fromUtf8(node->getScriptName().c_str()));
}

void
NodeGui::setPosition(double x,
                     double y)
{
    refreshPosition(x, y, true);
}

void
NodeGui::getPosition(double *x,
                     double* y) const
{
    QPointF pos = getPos_mt_safe();

    *x = pos.x();
    *y = pos.y();
}

void
NodeGui::getSize(double* w,
                 double* h) const
{
    QSize s = getSize();

    *w = s.width();
    *h = s.height();
}

void
NodeGui::exportGroupAsPythonScript()
{
    NodePtr node = getNode();

    if (!node) {
        return;
    }
    NodeGroup* isGroup = node->isEffectGroup();
    if (!isGroup) {
        qDebug() << "Attempting to export a non-group as a python script.";

        return;
    }
    getDagGui()->getGui()->exportGroupAsPythonScript(isGroup);
}

void
NodeGui::getColor(double* r,
                  double *g,
                  double* b) const
{
    QColor c;
    if (!getUserColor(&c)) {
        c = getCurrentColor();
    }

    *r = c.redF();
    *g = c.greenF();
    *b = c.blueF();
}

void
NodeGui::getUserColor(double* r,
                      double* g,
                      double* b) const
{
    QColor c;
    if (!getUserColor(&c)) {
        *r = *g = *b = 0.;

        return;
    }

    *r = c.redF();
    *g = c.greenF();
    *b = c.blueF();
}

void
NodeGui::setColor(double r,
                  double g,
                  double b)
{
    QColor c;

    c.setRgbF(r, g, b);
    if (colorIsBody()) {
        setCurrentColor(c);

        return;
    }
    QColor categoryColor;
    if (getCategoryColor(getNode(), &categoryColor) && (std::abs(c.redF() - categoryColor.redF()) <= 0.05) && (std::abs(c.greenF() - categoryColor.greenF()) <= 0.05) && (std::abs(c.blueF() - categoryColor.blueF()) <= 0.05)) {
        clearUserColor();
    } else {
        setUserColor(c);
    }
}

void
NodeGui::addDefaultInteract(const HostOverlayKnobsPtr& knobs)
{
    assert( QThread::currentThread() == qApp->thread() );
    if (!_hostOverlay) {
        _hostOverlay.reset( new HostOverlay( shared_from_this() ) );
    }

    if ( _hostOverlay->addInteract(knobs) ) {
        getDagGui()->getGui()->redrawAllViewers();
    }
}

HostOverlayPtr
NodeGui::getHostOverlay() const
{
    return _hostOverlay;
}

bool
NodeGui::hasHostOverlay() const
{
    if (_hostOverlay) {
        return true;
    }

    return false;
}

void
NodeGui::setCurrentViewportForHostOverlays(OverlaySupport* viewPort)
{
    if (_hostOverlay) {
        _hostOverlay->setCallingViewport(viewPort);
    }
}

void
NodeGui::drawHostOverlay(double time,
                         const RenderScale& renderScale,
                         ViewIdx view)
{
    if (_hostOverlay) {
        OverlaySupport* overlaySupport = _hostOverlay->getLastCallingViewport();
        NatronOverlayInteractSupport::OGLContextSaver s( overlaySupport );
        _hostOverlay->draw(time, renderScale, view);
    }
}

bool
NodeGui::onOverlayPenDownDefault(double time,
                                 const RenderScale& renderScale,
                                 ViewIdx view,
                                 const QPointF & viewportPos,
                                 const QPointF & pos,
                                 double pressure)
{
    if (_hostOverlay) {
        return _hostOverlay->penDown(time, renderScale, view, pos, viewportPos.toPoint(), pressure);
    }

    return false;
}

bool
NodeGui::onOverlayPenDoubleClickedDefault(double time,
                                          const RenderScale& renderScale,
                                          ViewIdx view,
                                          const QPointF & viewportPos,
                                          const QPointF & pos)
{
    if (_hostOverlay) {
        return _hostOverlay->penDoubleClicked( time, renderScale, view, pos, viewportPos.toPoint() );
    }

    return false;
}

bool
NodeGui::onOverlayPenMotionDefault(double time,
                                   const RenderScale& renderScale,
                                   ViewIdx view,
                                   const QPointF & viewportPos,
                                   const QPointF & pos,
                                   double pressure)
{
    if (_hostOverlay) {
        return _hostOverlay->penMotion(time, renderScale, view, pos, viewportPos.toPoint(), pressure);
    }

    return false;
}

bool
NodeGui::onOverlayPenUpDefault(double time,
                               const RenderScale& renderScale,
                               ViewIdx view,
                               const QPointF & viewportPos,
                               const QPointF & pos,
                               double pressure)
{
    if (_hostOverlay) {
        return _hostOverlay->penUp(time, renderScale, view, pos, viewportPos.toPoint(), pressure);
    }

    return false;
}

bool
NodeGui::onOverlayKeyDownDefault(double time,
                                 const RenderScale& renderScale,
                                 ViewIdx view,
                                 Key key,
                                 KeyboardModifiers /*modifiers*/)
{
    if (_hostOverlay) {
        QByteArray keyStr;

        return _hostOverlay->keyDown( time, renderScale, view, (int)key, keyStr.data() );
    }

    return false;
}

bool
NodeGui::onOverlayKeyUpDefault(double time,
                               const RenderScale& renderScale,
                               ViewIdx view,
                               Key key,
                               KeyboardModifiers /*modifiers*/)
{
    if (_hostOverlay) {
        QByteArray keyStr;

        return _hostOverlay->keyUp( time, renderScale, view, (int)key, keyStr.data() );
    }

    return false;
}

bool
NodeGui::onOverlayKeyRepeatDefault(double time,
                                   const RenderScale& renderScale,
                                   ViewIdx view,
                                   Key key,
                                   KeyboardModifiers /*modifiers*/)
{
    if (_hostOverlay) {
        QByteArray keyStr;

        return _hostOverlay->keyRepeat( time, renderScale, view, (int)key, keyStr.data() );
    }

    return false;
}

bool
NodeGui::onOverlayFocusGainedDefault(double time,
                                     const RenderScale& renderScale,
                                     ViewIdx view)
{
    if (_hostOverlay) {
        QByteArray keyStr;

        return _hostOverlay->gainFocus(time, renderScale, view);
    }

    return false;
}

bool
NodeGui::onOverlayFocusLostDefault(double time,
                                   const RenderScale& renderScale,
                                   ViewIdx view)
{
    if (_hostOverlay) {
        QByteArray keyStr;

        return _hostOverlay->loseFocus(time, renderScale, view);
    }

    return false;
}

bool
NodeGui::hasHostOverlayForParam(const KnobI* param)
{
    if (_hostOverlay) {
        return _hostOverlay->hasHostOverlayForParam(param);
    }

    return false;
}

void
NodeGui::removePositionHostOverlay(KnobI* knob)
{
    if (_hostOverlay) {
        _hostOverlay->removePositionHostOverlay(knob);
        if ( _hostOverlay->isEmpty() ) {
            _hostOverlay.reset();
        }
    }
}


void
NodeGui::setPluginIDAndVersion(const std::list<std::string>& /*grouping*/,
                               const std::string& pluginLabel,
                               const std::string& pluginID,
                               const std::string& pluginDesc,
                               const std::string& pluginIconFilePath,
                               unsigned int version)
{
    QColor color;
    if (getCategoryColor(getNode(), &color)) {
        setCurrentColor(color);
    }
    if ( getSettingPanel() ) {
        getSettingPanel()->setPluginIDAndVersion(pluginLabel, pluginID, pluginDesc, version);
    }

    if (!appPTR->getCurrentSettings()->isPluginIconActivatedOnNodeGraph()) {
        return;
    }
    const QString iconPath = QString::fromUtf8(pluginIconFilePath.c_str());
    const bool isSvg = ThemedIcon::isSvgPath(iconPath);
    const int size = TO_DPIX(NATRON_PLUGIN_ICON_SIZE);
    QPixmap p;
    if (!isSvg) {
        if (!p.load(iconPath)) {
            return;
        }
        if (std::max(p.width(), p.height()) != size) {
            p = p.scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
    }

    if ( getSettingPanel() ) {
        getSettingPanel()->setPluginIcon(isSvg ? ThemedIcon::icon(iconPath, size) : QIcon(p), size);
    }

    const NodeShape& tileShape = nodeShape();
    if (!tileShape.hasPluginIcon()) {
        return;
    }
    createPluginIconItems(tileShape);

    if (_pluginIcon) {
        if (isSvg) {
            if (!_pluginIcon->setSvgIcon(iconPath, size)) {
                _pluginIcon->hide();
                if (_pluginIconFrame) {
                    _pluginIconFrame->hide();
                }

                return;
            }
        } else {
            _pluginIcon->clearSvgIcon();
            _pluginIcon->setPixmap(p);
        }
        if ( !_pluginIcon->isVisible() ) {
            _pluginIcon->show();
            if (_pluginIconFrame) {
                _pluginIconFrame->show();
            }
        }
        double w, h;
        getSize(&w, &h);
        if (tileShape.iconArea != NodeShape::eIconAreaPluginColumn) {
            // The column alone widens the body; any other placement lays the icon out where it was.
            resize(w, h);

            return;
        }
        w = TO_DPIX(NODE_WIDTH) + TO_DPIX(NATRON_PLUGIN_ICON_SIZE) + TO_DPIX(PLUGIN_ICON_OFFSET) * 2;
        resize(w, h);

        double x, y;
        getPosition(&x, &y);
        x -= TO_DPIX(NATRON_PLUGIN_ICON_SIZE) / 2. + TO_DPIX(PLUGIN_ICON_OFFSET);
        setPosition(x, y);
    }
}


void
NodeGui::setOverlayLocked(bool locked)
{
    assert( QThread::currentThread() == qApp->thread() );
    _overlayLocked = locked;
}

bool
NodeGui::isMergeConflictBadgeShown() const
{
    return _mergeConflictIndicator && _mergeConflictIndicator->isActive();
}

bool
NodeGui::isLinkedNodeBadgeShown() const
{
    return _linkedNodeIndicator && _linkedNodeIndicator->isActive();
}

void
NodeGui::setMergeConflictCount(std::size_t count)
{
    _mergeConflictCount = count;
    refreshMergeConflictBadge();
}

void
NodeGui::refreshMergeConflictBadge()
{
    if (!_mergeConflictIndicator) {
        return;
    }
    NodeGraph* graph = getDagGui();
    Gui* gui = graph ? graph->getGui() : 0;
    const bool comparing = gui && gui->getGraphComparison();
    if ((_mergeConflictCount == 0) || comparing) {
        setIndicatorActive(eNodeBadgeMergeConflict, false);

        return;
    }
    const QString tooltip = (_mergeConflictCount == 1) ? tr("This node has an unresolved merge conflict. Click to resolve.")
                                                       : tr("This node has %1 unresolved merge conflicts. Click to resolve.").arg(_mergeConflictCount);
    _mergeConflictIndicator->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tooltip, NATRON_NAMESPACE::WhiteSpaceNormal));
    setIndicatorActive(eNodeBadgeMergeConflict, true);
}

bool
NodeGui::isMergeConflictBadgeAt(const QPointF& scenePos) const
{
    return _mergeConflictIndicator && _mergeConflictIndicator->containsScenePos(scenePos);
}

void
NodeGui::setChangeMarkerShown(bool shown)
{
    setIndicatorActive(eNodeBadgeChangeMarker, shown);
}

bool
NodeGui::isChangeMarkerShown() const
{
    return _changeMarkerIndicator && _changeMarkerIndicator->isActive();
}

bool
NodeGui::isChangeMarkerAt(const QPointF& scenePos) const
{
    return _changeMarkerIndicator && _changeMarkerIndicator->containsScenePos(scenePos);
}

void
NodeGui::onAvailableViewsChanged()
{
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }
    const std::vector<std::string>& views = node->getCreatedViews();

    if ( views.empty() || (views.size() == 1) ) {
        setIndicatorActive(eNodeBadgeAvailableViews, false);

        return;
    }

    const std::vector<std::string>& projectViews = getDagGui()->getGui()->getApp()->getProject()->getProjectViewNames();
    QStringList qProjectViews;
    for (std::size_t i = 0; i < projectViews.size(); ++i) {
        qProjectViews.push_back( QString::fromUtf8( projectViews[i].c_str() ) );
    }

    QString toolTip;
    toolTip.append( tr("The following views are available in this node:") );
    toolTip.append( QString::fromUtf8(" ") );
    for (std::size_t i = 0; i < views.size(); ++i) {
        ///Try to find a match in the project views to have the same case sensitivity
        QString qView = QString::fromUtf8( views[i].c_str() );
        for (QStringList::Iterator it = qProjectViews.begin(); it != qProjectViews.end(); ++it) {
            if ( ( it->size() == qView.size() ) && it->startsWith(qView, Qt::CaseInsensitive) ) {
                qView = *it;
                break;
            }
        }
        toolTip.append(qView);
        if (i < views.size() - 1) {
            toolTip.push_back( QLatin1Char(',') );
        }
    }
    _availableViewsIndicator->setToolTip(toolTip);
    setIndicatorActive(eNodeBadgeAvailableViews, true);
}

void
NodeGui::onIdentityStateChanged(int inputNb)
{
    if (!_passThroughIndicator) {
        return;
    }
    NodePtr ptInput;
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }
    bool disabled = node->isNodeDisabled();
    int firstFrame, lastFrame;
    bool lifetimeEnabled = node->isLifetimeActivated(&firstFrame, &lastFrame);
    int curFrame = node->getApp()->getTimeLine()->currentFrame();
    bool enabled = ( !lifetimeEnabled || (curFrame >= firstFrame && curFrame <= lastFrame) ) && !disabled;
    if (_disabledCross->isVisible() != !enabled) {
        _disabledCross->setVisible(!enabled);
        invalidateGraphNavigator();
    }
    if (_pluginIcon) {
        _pluginIcon->setSvgDisabled(!enabled);
    }

    if (inputNb >= 0) {
        ptInput = node->getInput(inputNb);
    }
    NodePtr prevIdentityInput = _identityInput.lock();
    if ( identityStateSet && ( ( ptInput && (ptInput == prevIdentityInput) ) ||
                               (!ptInput && !prevIdentityInput) ) ) {
        return;
    }

    identityStateSet = true;
    _identityInput = ptInput;

    setIndicatorActive(eNodeBadgePassThrough, ptInput.get() != 0);
    if (ptInput) {
        QString tooltip = tr("This node is a pass-through and produces the same results as %1.").arg( QString::fromUtf8( ptInput->getLabel().c_str() ) );
        _passThroughIndicator->setToolTip(tooltip);
        for (std::size_t i = 0; i < _inputEdges.size(); ++i) {
            if ( (int)i != inputNb ) {
                _inputEdges[i]->setDashed(true);
            } else {
                _inputEdges[i]->setDashed(false);
            }
        }
    } else {
        for (std::size_t i = 0; i < _inputEdges.size(); ++i) {
            _inputEdges[i]->setDashed( node->getEffectInstance()->isInputMask(i) );
        }
    }
} // NodeGui::onIdentityStateChanged

void
NodeGui::onHideInputsKnobValueChanged(bool /*hidden*/)
{
    refreshEdgesVisility();
}

class NodeUndoRedoCommand
    : public QUndoCommand
{
    UndoCommandPtr _command;

public:

    NodeUndoRedoCommand(const UndoCommandPtr& command)
        : QUndoCommand()
        , _command(command)
    {
        setText( QString::fromUtf8( command->getText().c_str() ) );
    }

    virtual ~NodeUndoRedoCommand()
    {
    }

    virtual void redo() OVERRIDE FINAL
    {
        _command->redo();
        if (_command->isObsolete()) {
            setObsolete(true);
        }
    }

    virtual void undo() OVERRIDE FINAL
    {
        _command->undo();
    }

    virtual int id() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kNodeUndoChangeCommandCompressionID;
    }

    virtual bool mergeWith(const QUndoCommand* other) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        const NodeUndoRedoCommand* o = dynamic_cast<const NodeUndoRedoCommand*>(other);

        if (!o) {
            return false;
        }

        return _command->mergeWith(o->_command);
    }
};

void
NodeGui::pushUndoCommand(const UndoCommandPtr& command)
{
    pushToUndoHistory(new NodeUndoRedoCommand(command));
}

void
NodeGui::setCurrentCursor(CursorEnum defaultCursor)
{
    NodePtr node = getNode();

    if (!node) {
        return;
    }
    OverlaySupport* overlayInteract = node->getEffectInstance()->getCurrentViewportForOverlays();
    if (!overlayInteract) {
        return;
    }
    ViewerGL* isViewer = dynamic_cast<ViewerGL*>(overlayInteract);
    if (!isViewer) {
        return;
    }

    if (defaultCursor == eCursorDefault) {
        isViewer->unsetCursor();
    }
    Qt::CursorShape qtCursor;
    bool ok = QtEnumConvert::toQtCursor(defaultCursor, &qtCursor);
    if (!ok) {
        return;
    }
    isViewer->setCursor(qtCursor);
}

bool
NodeGui::setCurrentCursor(const QString& customCursorFilePath)
{
    NodePtr node = getNode();

    if (!node) {
        return false;
    }
    OverlaySupport* overlayInteract = node->getEffectInstance()->getCurrentViewportForOverlays();
    if (!overlayInteract) {
        return false;
    }
    ViewerGL* isViewer = dynamic_cast<ViewerGL*>(overlayInteract);
    if (!isViewer) {
        return false;
    }
    if ( customCursorFilePath.isEmpty() ) {
        return false;
    }

    QString cursorFilePath = customCursorFilePath;

    if ( !QFile::exists(customCursorFilePath) ) {
        QString resourcesPath = QString::fromUtf8( node->getPluginResourcesPath().c_str() );
        if ( !resourcesPath.endsWith( QLatin1Char('/') ) ) {
            resourcesPath += QLatin1Char('/');
        }
        cursorFilePath.prepend(resourcesPath);
    }

    if ( !QFile::exists(cursorFilePath) ) {
        return false;
    }

    QPixmap pix(cursorFilePath);
    if ( pix.isNull() ) {
        return false;
    }
    QCursor c(pix);
    isViewer->setCursor(c);

    return true;
}

class GroupKnobDialog
    : public NATRON_PYTHON_NAMESPACE::PyModalDialog
{
public:


    GroupKnobDialog(Gui* gui,
                    const KnobGroup* group);

    virtual ~GroupKnobDialog()
    {
    }
};

GroupKnobDialog::GroupKnobDialog(Gui* gui,
                                 const KnobGroup* group)
    : NATRON_PYTHON_NAMESPACE::PyModalDialog(gui, eStandardButtonNoButton)
{
    setWindowTitle( QString::fromUtf8( group->getLabel().c_str() ) );
    std::vector<KnobIPtr> children = group->getChildren();
    for (std::size_t i = 0; i < children.size(); ++i) {
        KnobIPtr duplicate = children[i]->createDuplicateOnHolder(getKnobsHolder(), KnobPagePtr(), KnobGroupPtr(), i, true, children[i]->getName(), children[i]->getLabel(), children[i]->getHintToolTip(), false, true);
        duplicate->setAddNewLine( children[i]->isNewLineActivated() );
    }

    refreshUserParamsGUI();
}

void
NodeGui::showGroupKnobAsDialog(KnobGroup* group)
{
    assert( QThread::currentThread() == qApp->thread() );
    assert(group);
    bool showDialog = group->getValue();
    if (showDialog) {
        _activeNodeCustomModalDialog = new GroupKnobDialog(getDagGui()->getGui(), group);
        _activeNodeCustomModalDialog->move( QCursor::pos() );
        int accepted = _activeNodeCustomModalDialog->exec();
        Q_UNUSED(accepted);
        // Notify dialog closed
        group->onValueChanged(false, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
        _activeNodeCustomModalDialog->deleteLater();
        _activeNodeCustomModalDialog = 0;
    } else if (_activeNodeCustomModalDialog) {
        _activeNodeCustomModalDialog->close();
        _activeNodeCustomModalDialog->deleteLater();
        _activeNodeCustomModalDialog = 0;
    }
}

void
NodeGui::onRightClickMenuKnobPopulated()
{
    NodePtr node = getNode();

    if (!node) {
        return;
    }
    OverlaySupport* overlayInteract = node->getEffectInstance()->getCurrentViewportForOverlays();
    if (!overlayInteract) {
        return;
    }
    ViewerGL* isViewer = dynamic_cast<ViewerGL*>(overlayInteract);
    if (!isViewer) {
        return;
    }

    KnobIPtr rightClickKnob = node->getKnobByName(kNatronOfxParamRightClickMenu);
    if (!rightClickKnob) {
        return;
    }
    KnobChoice* isChoice = dynamic_cast<KnobChoice*>( rightClickKnob.get() );
    if (!isChoice) {
        return;
    }
    std::vector<ChoiceOption> entries = isChoice->getEntries_mt_safe();
    if ( entries.empty() ) {
        return;
    }

    Menu m(isViewer);
    for (std::vector<ChoiceOption>::iterator it = entries.begin(); it != entries.end(); ++it) {
        KnobIPtr knob = node->getKnobByName(it->id);
        if (!knob) {
            // Plug-in specified invalid knob name in the menu
            continue;
        }
        KnobButton* button = dynamic_cast<KnobButton*>( knob.get() );
        if (!button) {
            // Plug-in must only use buttons inside menu
            continue;
        }
        bool checkable = button->getIsCheckable();
        ActionWithShortcut* action = new ActionWithShortcut(node->getPlugin()->getPluginShortcutGroup().toStdString(),
                                                            button->getName(),
                                                            button->getLabel(),
                                                            &m);
        if (checkable) {
            action->setCheckable(true);
            action->setChecked( button->getValue() );
        }
        // A plug-in greys out an entry that would refuse the current selection.
        action->setEnabled(button->isEnabled(0));
        QObject::connect( action, SIGNAL(triggered()), this, SLOT(onRightClickActionTriggered()) );
        m.addAction(action);
    }

    m.exec( QCursor::pos() );
} // NodeGui::onRightClickMenuKnobPopulated

void
NodeGui::onRightClickActionTriggered()
{
    ActionWithShortcut* action = dynamic_cast<ActionWithShortcut*>( sender() );

    if (!action) {
        return;
    }
    const std::vector<std::pair<QString, QKeySequence> >& shortcuts = action->getShortcuts();
    assert( !shortcuts.empty() );
    std::string knobName = shortcuts.front().first.toStdString();
    NodePtr node = getNode();
    assert(node);
    if (!node) {
        return;
    }
    KnobIPtr knob = node->getKnobByName(knobName);
    if (!knob) {
        // Plug-in specified invalid knob name in the menu
        return;
    }
    KnobButton* button = dynamic_cast<KnobButton*>( knob.get() );
    if (!button) {
        // Plug-in must only use buttons inside menu
        return;
    }
    if ( button->getIsCheckable() ) {
        button->setValue( !button->getValue() );
    } else {
        button->trigger();
    }
}

void
NodeGui::onInputLabelChanged(int inputNb,const QString& label)
{
    if (inputNb < 0 || inputNb >= (int)_inputEdges.size()) {
        return;
    }
    assert(_inputEdges[inputNb]);
    if (_inputEdges[inputNb]) {
        _inputEdges[inputNb]->setLabel(label);
    }
}

void
NodeGui::onInputVisibilityChanged(int /*inputNb*/)
{
    refreshEdgesVisility();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_NodeGui.cpp"
