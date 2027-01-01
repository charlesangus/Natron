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

#include "Edge.h"

#include <algorithm> // min, max
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>

#include <QApplication>
#include <QGraphicsScene>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QSize>

#include "Engine/Image.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Settings.h"
#include "Engine/ViewerInstance.h"
#include "Global/Enums.h"
#include "Gui/ConnectorLayout.h"
#include "Gui/DotGui.h"
#include "Gui/EdgeLabelMetrics.h"
#include "Gui/EdgeLabelPlacement.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGraphTextItem.h"
#include "Gui/NodeGui.h"
#include "Gui/PortListLayout.h"
#include "Gui/RadialLayout.h"

#ifndef M_PI
#define M_PI        3.14159265358979323846264338327950288   /* pi             */
#endif
#ifndef M_PI_2
#define M_PI_2      1.57079632679489661923132169163975144   /* pi/2           */
#endif
#ifndef M_PI_4
#define M_PI_4      0.785398163397448309615660845819875721  /* pi/4           */
#endif

#define EDGE_LENGTH_MIN 0.1
#define ARROW_OFFSET 3 // offset of the arrow tip from the object border
#define ARROW_HEAD_ANGLE ( (2 * M_PI) / 15 ) // 24 degrees opening angle is a nice thin arrow
// Wider than a line plus its 24 degree head, so side by side lines and heads stay apart.
#define LINK_ARROW_PARALLEL_SPACING 6.
// Dash lengths are in pen widths; they are scaled to stay the pixel lengths of a pipe this wide.
#define DASH_PEN_WIDTH 2.

// Grab radii in viewport pixels. The minimums are the fixed radii used before the radius followed
// the pipe width, so a thin pipe is never harder to grab than it was.
#define GRAB_RADIUS_MIN 10.
#define GRAB_RADIUS_PER_WIDTH 4.
#define DANGLING_GRAB_RADIUS_MIN 18.
#define DANGLING_GRAB_RADIUS_PER_WIDTH 8.
// The nub's radius as a fraction of the Output Stub Length.
#define OUTPUT_NUB_RADIUS_PER_STUB_LENGTH 0.6
// Viewport pixels between a Dot's disk and the inner edge of its output ring.
#define DOT_RING_GAP 6.

NATRON_NAMESPACE_ENTER

static int
pipeWidthPreference()
{
    // Knob::setValue does not enforce the knob minimum, so a Python script can still store 0 or less.
    return std::max(1, appPTR->getCurrentSettings()->getPipeWidth());
}

// The Arrowhead Width and Length preferences are multiples of the pipe width. As with the pipe
// width, a Python script can store values under the knob minimum.
static double
arrowheadWidthMultiple()
{
    return std::max(1., appPTR->getCurrentSettings()->getArrowheadWidth());
}

static double
arrowheadLengthMultiple()
{
    return std::max(1., appPTR->getCurrentSettings()->getArrowheadLength());
}

static void
layArrowHead(const QPointF& tip,
             double angle,
             double pipeWidth,
             double scale,
             QPolygonF* head)
{
    const double width = arrowheadWidthMultiple() * pipeWidth * scale;
    const double length = arrowheadLengthMultiple() * pipeWidth * scale;
    const QPointF along(std::cos(angle), std::sin(angle));
    const QPointF across(-along.y(), along.x());
    const QPointF base = tip + along * length;

    head->clear();
    *head << tip << (base + across * (width / 2.)) << (base - across * (width / 2.));
}

struct EdgePrivate
{
    Edge* _publicInterface;
    bool isOutputEdge;
    int inputNb;
    NodeGraphSimpleTextItem* label;
    EdgeLabelMetrics labelMetrics;
    QLineF labelSegment;
    // The label was last placed as an unconnected input's, beside its siblings'.
    bool labelDangling;
    QPolygonF arrowHead;
    NodeGuiWPtr dest;
    NodeGuiWPtr source;
    QColor defaultColor;
    QColor renderingColor;
    bool useRenderingColor;
    bool useHighlight;
    bool useSelected;
    bool hoverHighlight;
    EdgeConnectorHighlightEnum connectorHighlight;
    bool hiddenByPreview;
    bool paintWithDash;
    bool optional;
    bool paintBendPoint;
    bool bendPointHiddenAutomatically;
    bool enoughSpaceToShowLabel;
    bool isRotoMask;
    bool isMask;
    DataKindEnum dataKind;
    NodeCategoryEnum sourceCategory;
    bool hasKindTint;
    QColor kindTint;
    QPointF middlePoint; //updated only when dest && source are valid
    bool isPipe;
    // A pipe between two port lists, coloured by the type classes of its ports and without bend point.
    bool pipeTyped;
    // The pipe follows a carried end and stands for the connection it would make, so it has no
    // bend point yet.
    bool pipeCarried;
    QPainterPath pipe;
    mutable QList<QPolygonF> pipePolygons;
    mutable bool pipePolygonsValid;
    QColor pipeSourceColor;
    QColor pipeDestColor;
    // The two ends' type classes differ, so the pipe fades from one colour to the other.
    bool pipeConverts;
    bool pipeArray;
    // The full circle of the output nub; null unless this is an output stub laid out in the Nub
    // style and not being dragged. Below a body level at its output the nub is drawn as its lower
    // half, as the body would hide the rest; below any other body it is drawn whole, underneath
    // the body, which a clipped half would leave showing a flat top beside the body's tip.
    QRectF nubRect;
    bool nubFull;
    // The part of the nub outside the source's body, which is all a press can reach.
    QPainterPath nubHitPath;
    // A Dot's output in the Nub style is a ring around its disk instead, drawn only while hovered.
    // ringRect is the circle the ring's stroke is centred on; null when there is no ring. ringHit is
    // where a press pulls a new pipe, which is also the ring's shape and the gap left out of its
    // stroke, so the drawing, the hover highlight and the press always agree.
    QRectF ringRect;
    DotRingGeometry ringHit;
    double ringStrokeWidth;

    EdgePrivate(Edge* publicInterface,
                int inputNb)
        : _publicInterface(publicInterface)
        , isOutputEdge(inputNb == -1)
        , inputNb(inputNb)
        , label(NULL)
        , labelDangling(false)
        , arrowHead()
        , dest()
        , source()
        , defaultColor(Qt::black)
        , renderingColor(243, 149, 0)
        , useRenderingColor(false)
        , useHighlight(false)
        , useSelected(false)
        , hoverHighlight(false)
        , connectorHighlight(eEdgeConnectorHighlightNone)
        , hiddenByPreview(false)
        , paintWithDash(false)
        , optional(false)
        , paintBendPoint(false)
        , bendPointHiddenAutomatically(false)
        , enoughSpaceToShowLabel(true)
        , isRotoMask(false)
        , isMask(false)
        , dataKind(eDataKindPolymorphic)
        , sourceCategory(eNodeCategoryOther)
        , hasKindTint(false)
        , kindTint()
        , middlePoint()
        , isPipe(false)
        , pipeTyped(false)
        , pipeCarried(false)
        , pipe()
        , pipePolygons()
        , pipePolygonsValid(false)
        , pipeSourceColor()
        , pipeDestColor()
        , pipeConverts(false)
        , pipeArray(false)
        , nubRect()
        , nubFull(false)
        , nubHitPath()
        , ringRect()
        , ringHit()
        , ringStrokeWidth(0.)
    {
    }

    void initLabel();

    QSizeF labelTextSize();

    // Shows the label as layout says, with the backdrop the preferences ask for. segment runs from
    // the input end of the pipe to its output end, or from the node to the free end of an
    // unconnected input's arrow.
    void applyLabelLayout(const PipeLabelLayout& layout, const QLineF& segment, bool dangling);

    void layMidLabel(const QLineF& segment);

    // pipe runs from the output end to the input end, as drawn.
    void layMidLabel(const QPainterPath& pipe);
};

Edge::Edge(int inputNb_,
           const NodeGuiPtr& dest_,
           QGraphicsItem* parent)
    : QGraphicsLineItem(parent)
    , _imp(new EdgePrivate(this, inputNb_))
{
    _imp->dest = dest_;

    setPen(QPen(Qt::black, pipeWidthPreference(), Qt::SolidLine, Qt::SquareCap, Qt::BevelJoin));
    _imp->initLabel();
    setAcceptedMouseButtons(Qt::LeftButton);
    initLine();
    //setFlag(QGraphicsItem::ItemStacksBehindParent);
    setZValue(15);
    refreshState();
}

void
EdgePrivate::initLabel()
{
    NodeGuiPtr dst = dest.lock();

    if ( (inputNb != -1) && dst ) {
        label = new NodeGraphSimpleTextItem(dst->getDagGui(), _publicInterface, false);
        label->setHiddenAtLowDetail(true);
        label->setText( QString::fromUtf8( dst->getNode()->getInputLabel(inputNb).c_str() ) );
        QColor txt;
        double r, g, b;
        appPTR->getCurrentSettings()->getTextColor(&r, &g, &b);
        txt.setRgbF( Image::clamp(r, 0., 1.), Image::clamp(g, 0., 1.), Image::clamp(b, 0., 1.) );
        label->setBrush(txt);
        QFont f = qApp->font();
        bool antialias = appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled();
        if (!antialias) {
            f.setStyleStrategy(QFont::NoAntialias);
        }
        label->setFont(f);
        //_imp->label->setDefaultTextColor( QColor(200,200,200) );
    }
}

QSizeF
EdgePrivate::labelTextSize()
{
    labelMetrics.update(label->text(), label->font());

    return QSizeF(labelMetrics.width(), labelMetrics.height());
}

void
EdgePrivate::applyLabelLayout(const PipeLabelLayout& layout,
                              const QLineF& segment,
                              bool dangling)
{
    labelSegment = segment;
    labelDangling = dangling;
    label->setPos(layout.topLeft);
    label->styleAsInputName(layout.plate);
    label->setVisible(layout.visible);
    enoughSpaceToShowLabel = layout.visible;
}

void
EdgePrivate::layMidLabel(const QLineF& segment)
{
    if (!label) {
        return;
    }
    applyLabelLayout(placeMidPipeLabel(segment, labelTextSize()), segment, false);
}

void
EdgePrivate::layMidLabel(const QPainterPath& path)
{
    if (!label) {
        return;
    }
    applyLabelLayout(placeMidPipeLabel(path, labelTextSize()), QLineF(path.pointAtPercent(1.), path.pointAtPercent(0.)), false);
}

void
Edge::layDanglingInputLabels(const QRectF& nodeBody)
{
    NodeGuiPtr dest = _imp->dest.lock();
    if (!dest || !_imp->label) {
        return;
    }
    std::vector<Edge*> edges;
    std::vector<DanglingInputArrow> arrows;
    const std::vector<Edge*>& inputs = dest->getInputsArrows();
    // Laid out as if the node were selected: selecting a node with Hide Inputs on only shows
    // its edges, it does not lay them out again.
    const std::vector<bool> drawn = dest->computeEdgesVisibility(true);
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        Edge* edge = inputs[i];
        if (!edge || !drawn[i] || !edge->_imp->label || !edge->_imp->labelDangling || edge->hasSource() || edge->_imp->labelSegment.isNull()) {
            continue;
        }
        DanglingInputArrow arrow;
        arrow.nodeToFreeEnd = QLineF(mapFromItem(edge, edge->_imp->labelSegment.p1()), mapFromItem(edge, edge->_imp->labelSegment.p2()));
        arrow.textSize = edge->_imp->labelTextSize();
        edges.push_back(edge);
        arrows.push_back(arrow);
    }
    const std::vector<PipeLabelLayout> layouts = placeDanglingInputLabels(arrows, nodeBody, pen().widthF());
    for (std::size_t i = 0; i < edges.size(); ++i) {
        PipeLabelLayout layout = layouts[i];
        layout.topLeft = edges[i]->mapFromItem(this, layout.topLeft);
        edges[i]->_imp->applyLabelLayout(layout, edges[i]->_imp->labelSegment, true);
    }
}

Edge::Edge(const NodeGuiPtr& src,
           QGraphicsItem* parent)
    : QGraphicsLineItem(parent)
    , _imp(new EdgePrivate(this, -1))
{
    _imp->source = src;
    assert(src);
    setPen(QPen(Qt::black, pipeWidthPreference(), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    setAcceptedMouseButtons(Qt::LeftButton);
    initLine();
    refreshScriptData();
    // Above the pipes, which leave from under a node's nub or through a Dot's ring.
    setZValue(16);
}

Edge::~Edge()
{
    NodeGuiPtr dst = _imp->dest.lock();

    if (dst) {
        dst->markInputNull(this);
    }
}

void
Edge::setSource(const NodeGuiPtr & src)
{
    _imp->source = src;
    initLine();
    refreshState();
    invalidateGraphNavigator();
}

// Edges the graph draws for itself have neither end and are not in its hit-test grid.
static void
reportGeometryToGraph(Edge* edge)
{
    const bool isOutput = edge->isOutputEdge();
    NodeGuiPtr owner = isOutput ? edge->getSource() : edge->getDest();
    NodeGraph* graph = owner ? owner->getDagGui() : NULL;
    if (graph) {
        graph->noteEdgeGeometryChanged(owner.get(), isOutput ? -1 : edge->getInputNumber(), edge);
    }
}

// A faded edge drops its own update() requests; its owner's graph repaints it from the
// low-detail layer instead.
void
Edge::appearanceChanged()
{
    update();
    reportGeometryToGraph(this);
}

QVariant
Edge::itemChange(GraphicsItemChange change,
                 const QVariant& value)
{
    if (change == QGraphicsItem::ItemVisibleHasChanged) {
        reportGeometryToGraph(this);
    }

    return QGraphicsLineItem::itemChange(change, value);
}

void
Edge::invalidateGraphNavigator()
{
    // An input without a source widens the nodes' bounds the navigator frames.
    NodeGuiPtr dst = _imp->dest.lock();
    NodeGraph* graph = dst ? dst->getDagGui() : NULL;
    if (graph) {
        reportGeometryToGraph(this);
        graph->invalidateNavigatorImage();
    }
}

int
Edge::getInputNumber() const
{
    return _imp->inputNb;
}

void
Edge::setInputNumber(int i)
{
    _imp->inputNb = i;
}

NodeGuiPtr
Edge::getDest() const
{
    return _imp->dest.lock();
}

NodeGuiPtr
Edge::getSource() const
{
    return _imp->source.lock();
}

bool
Edge::hasSource() const
{
    return _imp->source.lock().get() != NULL;
}

const NodeGraphSimpleTextItem*
Edge::getLabelItem() const
{
    return _imp->label;
}

QLineF
Edge::getLabelSegment() const
{
    return _imp->labelSegment;
}

void
Edge::setLabel(const QString &label)
{
    _imp->label->setText(label);
}

void
Edge::turnOnRenderingColor()
{
    if (_imp->useRenderingColor) {
        return;
    }
    _imp->useRenderingColor = true;
    appearanceChanged();
}

void
Edge::turnOffRenderingColor()
{
    if (!_imp->useRenderingColor) {
        return;
    }
    _imp->useRenderingColor = false;
    appearanceChanged();
}

bool
Edge::isOutputEdge() const
{
    return _imp->isOutputEdge;
}

QColor
Edge::selectionColorWithAlpha(int alpha)
{
    double r, g, b;
    appPTR->getCurrentSettings()->getSelectionColor(&r, &g, &b);

    return QColor::fromRgbF(r, g, b, alpha / 255.);
}

bool
Edge::isBendPointVisible() const
{
    return _imp->paintBendPoint && !_imp->pipeTyped && !_imp->pipeCarried;
}

bool
Edge::isPipe() const
{
    return _imp->isPipe;
}

QPainterPath
Edge::getPipePath() const
{
    return _imp->isPipe ? _imp->pipe : QPainterPath();
}

const QList<QPolygonF>&
Edge::getPipePolygons() const
{
    if (!_imp->pipePolygonsValid) {
        _imp->pipePolygons = _imp->isPipe ? _imp->pipe.toSubpathPolygons() : QList<QPolygonF>();
        _imp->pipePolygonsValid = true;
    }

    return _imp->pipePolygons;
}

QPointF
Edge::getBendPoint() const
{
    return _imp->middlePoint;
}

bool
Edge::isRotoEdge() const
{
    return _imp->isRotoMask;
}

bool
Edge::isMask() const
{
    return _imp->isMask;
}

void
Edge::setSourceAndDestination(const NodeGuiPtr & src,
                              const NodeGuiPtr & dst)
{
    _imp->source = src;
    _imp->dest = dst;

    if (!_imp->label) {
        _imp->initLabel();
    } else {
        _imp->label->setText( QString::fromUtf8( dst->getNode()->getInputLabel(_imp->inputNb).c_str() ) );
        //_imp->label->setPlainText( QString( dst->getNode()->getInputLabel(_imp->inputNb).c_str() ) );
    }
    refreshState();
    initLine();
    invalidateGraphNavigator();
}

// A Link or Local Link keeps its input edge hidden, since its source can be anywhere in the
// graph; selecting either end brings the edge back.
static bool
isLinkNode(const NodeGuiPtr& gui)
{
    if (!gui || !gui->getNode()) {
        return false;
    }
    const std::string pluginID = gui->getNode()->getPluginID();

    return pluginID == PLUGINID_NATRON_LINK || pluginID == PLUGINID_NATRON_LOCALLINK;
}

static bool
isLinkEdgeRevealed(const NodeGuiPtr& dst,
                   const NodeGuiPtr& src)
{
    return isLinkNode(dst) && src && (dst->getIsSelected() || src->getIsSelected());
}

bool
Edge::computeVisibility(bool asIfSelected) const
{
    NodeGuiPtr dst = _imp->dest.lock();
    EffectInstancePtr effect;

    if ( dst && dst->getNode() ) {
        effect = dst->getNode()->getEffectInstance();
    }

    if (!effect) {
        return false;
    }

    // A deactivated node keeps its edges in the scene, hidden until the node is shown again.
    if (!dst->isVisibleTo(dst->parentItem())) {
        return false;
    }

    // A link without a source falls through to the dangling-edge rules of any other input.
    if (!_imp->isOutputEdge && isLinkNode(dst) && _imp->source.lock() && !isLinkEdgeRevealed(dst, _imp->source.lock())) {
        return false;
    }

    if (!_imp->isOutputEdge && dst->isConnectorCarried(_imp->inputNb) && dst->getNode()->isInputVisible(_imp->inputNb)) {
        return true;
    }
    if (!_imp->isOutputEdge && !_imp->source.lock() && !dst->getConnectorLayout()->drawsDanglingEdges()) {
        return false;
    }
    if (!_imp->isOutputEdge && !dst->getConnectorLayout()->showsInput(_imp->inputNb)) {
        return false;
    }

    bool inputVisibleInternally = dst ? dst->getNode()->isInputVisible(_imp->inputNb) : true;
    if (!inputVisibleInternally) {
        return false;
    }

    ///Determine whether the edge should be visible or not
    bool isSelected = asIfSelected || dst->getIsSelected();
    bool hideInputsKnobValue = dst ? dst->getNode()->getHideInputsKnobValue() : false;
    if ( (_imp->isRotoMask || (hideInputsKnobValue && !isSelected)) && !_imp->isOutputEdge ) {
        return false;
    } else {
        return true;
    }
}

void
Edge::refreshState()
{
    refreshDataKindPen();
    refreshScriptData();

    NodeGuiPtr dst = _imp->dest.lock();
    EffectInstancePtr effect = dst ? dst->getNode()->getEffectInstance() : EffectInstancePtr();

    if (effect) {
        ///Refresh properties
        _imp->isRotoMask = effect->isInputRotoBrush(_imp->inputNb);
        _imp->isMask = effect->isInputMask(_imp->inputNb);
        _imp->optional = _imp->isMask || effect->isInputOptional(_imp->inputNb);
        if (_imp->isMask) {
            _imp->paintWithDash = true;
        }
        bool visible = computeVisibility();
        if (isVisible() != visible) {
            setVisible(visible);
        }
    }
    refreshLinkPenData();
}

void
Edge::setOptional(bool optional)
{
    _imp->optional = optional;
}

void
Edge::setDashed(bool dashed)
{
    if (_imp->paintWithDash == dashed) {
        return;
    }
    _imp->paintWithDash = dashed;
    appearanceChanged();
}

void
Edge::setUseHighlight(bool highlight)
{
    _imp->useHighlight = highlight;
    appearanceChanged();
}

void
Edge::setHoverHighlight(bool hover)
{
    if (_imp->hoverHighlight == hover) {
        return;
    }
    _imp->hoverHighlight = hover;
    setData(kHoverHighlightDataKey, hover);
    appearanceChanged();
}

bool
Edge::isHoverHighlighted() const
{
    return _imp->hoverHighlight;
}

void
Edge::refreshScriptData()
{
    NodeGuiPtr owner = _imp->isOutputEdge ? _imp->source.lock() : _imp->dest.lock();
    NodePtr ownerNode = owner ? owner->getNode() : NodePtr();
    setData(kConnectorDataKindKey, QString::fromUtf8("classicEdge"));
    setData(kConnectorInputDataKey, _imp->isOutputEdge ? -1 : _imp->inputNb);
    setData(kConnectorNodeDataKey, ownerNode ? QString::fromUtf8(ownerNode->getFullyQualifiedName().c_str()) : QString());
}

void
Edge::refreshLinkPenData()
{
    const NodeGuiPtr dst = _imp->isOutputEdge ? NodeGuiPtr() : _imp->dest.lock();
    QString description;

    if (isVisible() && isLinkEdgeRevealed(dst, _imp->source.lock())) {
        const QPen drawn = getDrawnPen();
        description = QString::fromUtf8(drawn.style() == Qt::SolidLine ? "solid " : "dashed ") + drawn.color().name();
    }
    setData(kLinkPenDataKey, description);
}

void
Edge::setConnectorHighlight(EdgeConnectorHighlightEnum highlight)
{
    refreshScriptData();
    QString state;
    if (highlight == eEdgeConnectorHighlightHalo) {
        state = QString::fromUtf8("halo");
    } else if (highlight == eEdgeConnectorHighlightDimmed) {
        state = QString::fromUtf8("dimmed");
    }
    setData(kConnectorHighlightDataKey, state);
    if (_imp->connectorHighlight == highlight) {
        return;
    }
    // A halo widens the pen, and so the bounding rect.
    prepareGeometryChange();
    _imp->connectorHighlight = highlight;
    appearanceChanged();
}

void
Edge::setHiddenByPreview(bool hidden)
{
    if (_imp->hiddenByPreview == hidden) {
        return;
    }
    _imp->hiddenByPreview = hidden;
    setData(kHiddenByPreviewDataKey, hidden);
    appearanceChanged();
}

bool
Edge::isHiddenByPreview() const
{
    return _imp->hiddenByPreview;
}

void
Edge::setUseSelected(bool val)
{
    if (_imp->useSelected == val) {
        return;
    }
    _imp->useSelected = val;
    appearanceChanged();
}

static void
makeEdges(const QRectF & bbox,
          std::vector<QLineF> & edges)
{
    QPointF topLeft = bbox.topLeft();

    edges.push_back( QLineF( topLeft.x() + bbox.width(), // right
                             topLeft.y(),
                             topLeft.x() + bbox.width(),
                             topLeft.y() + bbox.height() ) );

    edges.push_back( QLineF( topLeft.x() + bbox.width(), // bottom
                             topLeft.y() + bbox.height(),
                             topLeft.x(),
                             topLeft.y() + bbox.height() ) );

    edges.push_back( QLineF( topLeft.x(),  // left
                             topLeft.y() + bbox.height(),
                             topLeft.x(),
                             topLeft.y() ) );

    edges.push_back( QLineF( topLeft.x(), // top
                             topLeft.y(),
                             topLeft.x() + bbox.width(),
                             topLeft.y() ) );
}

static QRectF
bendPointRect(const QPointF& centre)
{
    return QRectF(centre.x() - 5, centre.y() - 5, 10, 10);
}

static QColor
pipeColor(PortTypeClass typeClass)
{
    const PortColor color = portTypeColor(typeClass);

    return QColor(color.r, color.g, color.b);
}

static QPointF
unitVector(const QPointF& v)
{
    const double length = std::sqrt(v.x() * v.x() + v.y() * v.y());

    return (length > 0.) ? (v / length) : QPointF();
}

// Where a ray from the centre of rect along the unit direction dir leaves it.
static QPointF
rectExit(const QRectF& rect,
         const QPointF& dir)
{
    double t = std::numeric_limits<double>::infinity();

    if (dir.x() != 0.) {
        t = std::min(t, rect.width() / 2. / std::abs(dir.x()));
    }
    if (dir.y() != 0.) {
        t = std::min(t, rect.height() / 2. / std::abs(dir.y()));
    }

    return rect.center() + dir * (std::isfinite(t) ? t : 0.);
}

static QPainterPath
nubPath(const QRectF& circle,
        bool full)
{
    QPainterPath path;

    if (full) {
        path.addEllipse(circle);

        return path;
    }
    path.moveTo(circle.center());
    path.arcTo(circle, 180., 180.);
    path.closeSubpath();

    return path;
}

// Where the straight pipes a classic node feeds leave it: the nub in the Nub output style, else the
// node's centre.
static QPointF
classicLeavePoint(const NodeGuiPtr& node,
                  const ConnectorAnchor& outputAnchor)
{
    const bool nub = (appPTR->getCurrentSettings()->getOutputStyle() == Settings::eOutputStyleNub) && !dynamic_cast<DotGui*>(node.get()) && node->getConnectorLayout()->hasOutputEdge();

    return nub ? node->outlineBody().outputExit(outputAnchor.outline) : outputAnchor.point;
}

/**
 * @brief The direction pipes run through a Dot, from its input towards its outputs, so that the
 * curves meeting at the Dot join without a kink. A straight pipe on one side fixes the direction to
 * its own, which the curves on the other side continue. False when the Dot has no connection.
 **/
static bool
dotThroughDirection(const NodeGuiPtr& dot,
                    const QGraphicsItem* space,
                    QPointF* dir)
{
    const QPointF centre = dot->getConnectorLayout()->outputAnchor(std::string(), space).point;
    bool hasUp = false;
    bool upStraight = false;
    QPointF up;
    Edge* input = dot->getInputArrow(0);
    NodeGuiPtr upstream = input ? input->getSource() : NodeGuiPtr();

    if (upstream) {
        const ConnectorAnchor anchor = upstream->getConnectorLayout()->outputAnchor(std::string(), space);
        upStraight = upstream->usesRadialLayout();
        up = upStraight ? classicLeavePoint(upstream, anchor) : anchor.point;
        hasUp = true;
    }

    QPointF downSum;
    int downCount = 0;
    bool allDownStraight = true;
    NodePtr node = dot->getNode();
    const NodesWList outputs = node ? node->getGuiOutputs() : NodesWList();
    for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
        NodePtr output = it->lock();
        NodeGuiIPtr outputGuiI = output ? output->getNodeGui() : NodeGuiIPtr();
        NodeGui* outputGui = dynamic_cast<NodeGui*>(outputGuiI.get());
        if (!outputGui) {
            continue;
        }
        const std::vector<Edge*>& edges = outputGui->getInputsArrows();
        for (std::size_t i = 0; i < edges.size(); ++i) {
            if (!edges[i] || (edges[i]->getSource() != dot)) {
                continue;
            }
            downSum += outputGui->getConnectorLayout()->inputAnchor((int)i, space).point;
            ++downCount;
            if (!dynamic_cast<RadialLayout*>(outputGui->getConnectorLayout())) {
                allDownStraight = false;
            }
        }
    }
    const QPointF down = (downCount > 0) ? (downSum / downCount) : QPointF();

    QPointF d;
    if (hasUp && (upStraight || (downCount == 0))) {
        d = centre - up;
    } else if ((downCount > 0) && (allDownStraight || !hasUp)) {
        d = down - centre;
    } else if (hasUp && (downCount > 0)) {
        d = down - up;
    }
    *dir = unitVector(d);

    return !dir->isNull();
}

/**
 * @brief Where a pipe meets a classic node and the direction it leaves the node in. The pipe
 * leaves along the radial direction towards far, from the outline, or from the nub in the Nub
 * output style. Through a Dot, a curve follows the Dot's through direction instead.
 **/
static void
layClassicPipeEnd(const NodeGuiPtr& node,
                  const ConnectorAnchor& anchor,
                  bool isSource,
                  const QPointF& far,
                  bool bezier,
                  const QGraphicsItem* space,
                  QPointF* point,
                  QPointF* tangent)
{
    const bool isDot = dynamic_cast<DotGui*>(node.get()) != 0;
    QPointF through;

    if (isDot && bezier && dotThroughDirection(node, space, &through)) {
        *tangent = isSource ? through : -through;
        *point = node->outlineBody().exit(anchor.outline, anchor.outline.center(), anchor.outline.center() + *tangent * anchor.outline.width());

        return;
    }
    if (isSource) {
        const QPointF leave = classicLeavePoint(node, anchor);
        if (leave != anchor.point) {
            *tangent = unitVector(far - leave);
            *point = leave;

            return;
        }
    }
    *tangent = unitVector(far - anchor.point);
    if (tangent->isNull()) {
        *tangent = isSource ? QPointF(0., 1.) : QPointF(0., -1.);
    }
    *point = node->outlineBody().exit(anchor.outline, anchor.outline.center(), rectExit(anchor.outline, *tangent));
}

// The curve of a bezier pipe from start to end, leaving and entering along the tangents, each
// pointing from its end towards the other's side.
static void
appendPipeCurve(QPainterPath* path,
                const QPointF& start,
                const QPointF& startTangent,
                const QPointF& end,
                const QPointF& endTangent)
{
    const QPointF chord = end - start;
    const double minReach = TO_DPIX(40);
    const double startReach = std::max(std::abs(QPointF::dotProduct(chord, startTangent)) / 2., minReach);
    const double endReach = std::max(std::abs(QPointF::dotProduct(chord, endTangent)) / 2., minReach);

    path->cubicTo(start + startTangent * startReach, end + endTangent * endReach, end);
}

static bool
readsWholeNode(const NodeGuiPtr& dest)
{
    const NodePtr node = dest ? dest->getNode() : NodePtr();

    return node && node->isEffectViewer();
}

bool
Edge::buildPipe(const NodeGuiPtr& source,
                const NodeGuiPtr& dest)
{
    if (!source || !dest || _imp->isOutputEdge) {
        return false;
    }
    ConnectorLayout* sourceLayout = source->getConnectorLayout();
    ConnectorLayout* destLayout = dest->getConnectorLayout();
    const bool sourceClassic = dynamic_cast<RadialLayout*>(sourceLayout) != 0;
    const bool destClassic = dynamic_cast<RadialLayout*>(destLayout) != 0;
    if (sourceClassic && destClassic) {
        return false;
    }
    PortListLayout* sourcePorts = dynamic_cast<PortListLayout*>(sourceLayout);
    PortListLayout* destPorts = dynamic_cast<PortListLayout*>(destLayout);
    const bool typed = sourcePorts && destPorts;
    const bool bezier = appPTR->getCurrentSettings()->getPipeShape() == Settings::ePipeShapeBezier;
    const double sc = scale();

    const NetworkPorts* sourceNetwork = typed ? sourcePorts->getNetworkPorts() : NULL;
    const NetworkPorts* destNetwork = typed ? destPorts->getNetworkPorts() : NULL;
    const std::optional<PortDescriptor> input = destNetwork ? destNetwork->getInputPortDescriptor(_imp->inputNb) : std::optional<PortDescriptor>();
    const bool wholeNode = input && input->wholeNode;
    const std::string outputName = typed ? destPorts->outputNameForInput(_imp->inputNb) : std::string();
    ConnectorAnchor sourceAnchor;
    if (wholeNode) {
        sourceAnchor = sourcePorts->bodyAnchor(this);
    } else if (readsWholeNode(dest)) {
        sourceAnchor = sourceLayout->nodeAnchor(this);
    } else {
        sourceAnchor = sourceLayout->outputAnchor(outputName, this);
    }
    const ConnectorAnchor destAnchor = destLayout->inputAnchor(_imp->inputNb, this);
    QPointF start = sourceAnchor.point;
    QPointF startTangent = sourceAnchor.tangent;
    QPointF end = destAnchor.point;
    QPointF endTangent = destAnchor.tangent;
    if (sourceClassic) {
        layClassicPipeEnd(source, sourceAnchor, true, destAnchor.point, bezier, this, &start, &startTangent);
    }
    if (destClassic) {
        layClassicPipeEnd(dest, destAnchor, false, sourceAnchor.point, bezier, this, &end, &endTangent);
    }

    // A classic node is entered through an arrowhead, as its straight pipes are; the curve stops at
    // the head's base so that its width and cap do not blunt the tip.
    QPolygonF head;
    QPointF curveEnd = end;
    if (destClassic) {
        if (!bezier) {
            endTangent = unitVector(start - end);
        }
        const QPointF tip = end + endTangent * (ARROW_OFFSET * sc);
        layArrowHead(tip, std::atan2(endTangent.y(), endTangent.x()), pen().widthF(), sc, &head);
        curveEnd = (head[1] + head[2]) / 2.;
    }

    prepareGeometryChange();
    QPainterPath path(start);
    if (bezier) {
        appendPipeCurve(&path, start, startTangent, curveEnd, endTangent);
    } else {
        path.lineTo(curveEnd);
    }
    _imp->pipe = path;
    _imp->pipePolygonsValid = false;
    _imp->isPipe = true;
    _imp->pipeCarried = false;
    _imp->pipeTyped = typed;
    setLine(QLineF(end, start));
    _imp->middlePoint = _imp->pipe.pointAtPercent(0.5);
    _imp->arrowHead = head;
    _imp->nubRect = QRectF();
    _imp->ringRect = QRectF();
    if (typed) {
        _imp->paintBendPoint = false;
        _imp->bendPointHiddenAutomatically = false;
    } else {
        // As on straight pipes, a short pipe hides its bend point.
        const double visibleLength = _imp->pipe.length();
        if ((visibleLength < 50) && _imp->paintBendPoint) {
            _imp->paintBendPoint = false;
            _imp->bendPointHiddenAutomatically = true;
        } else if ((visibleLength >= 50) && _imp->bendPointHiddenAutomatically) {
            _imp->bendPointHiddenAutomatically = false;
            _imp->paintBendPoint = true;
        }
    }
    _imp->layMidLabel(_imp->pipe);

    PortTypeClass sourceClass = PortTypeClass::Custom;
    PortTypeClass destClass = PortTypeClass::Custom;
    const OutputPortDescriptor* output = NULL;
    if (typed) {
        output = (sourceNetwork && !wholeNode) ? sourceNetwork->findOutput(outputName) : NULL;
        if (!output && !wholeNode && sourceNetwork && !sourceNetwork->getOutputPorts().empty()) {
            output = &sourceNetwork->getOutputPorts().front();
        }
        destClass = input ? input->typeClass : (output ? output->typeClass : PortTypeClass::Custom);
        // A whole-node pipe reads no output, so it converts nothing and takes its input's colour.
        sourceClass = output ? output->typeClass : (wholeNode ? destClass : PortTypeClass::Custom);
    }
    _imp->pipeSourceColor = pipeColor(sourceClass);
    _imp->pipeDestColor = pipeColor(destClass);
    _imp->pipeConverts = typed && (sourceClass != destClass);
    _imp->pipeArray = output ? output->array : false;

    reportGeometryToGraph(this);

    return true;
} // Edge::buildPipe

void
Edge::relayDotNeighbourPipes()
{
    static bool relaying = false;

    if (relaying || _imp->isOutputEdge) {
        return;
    }
    NodeGuiPtr source = _imp->source.lock();
    NodeGuiPtr dest = _imp->dest.lock();
    std::vector<Edge*> neighbours;

    if (source && dynamic_cast<DotGui*>(source.get())) {
        Edge* input = source->getInputArrow(0);
        if (input && (input != this) && input->isPipe()) {
            neighbours.push_back(input);
        }
    }
    if (dest && (_imp->inputNb == 0) && dynamic_cast<DotGui*>(dest.get())) {
        NodePtr node = dest->getNode();
        const NodesWList outputs = node ? node->getGuiOutputs() : NodesWList();
        for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
            NodePtr output = it->lock();
            NodeGuiIPtr outputGuiI = output ? output->getNodeGui() : NodeGuiIPtr();
            NodeGui* outputGui = dynamic_cast<NodeGui*>(outputGuiI.get());
            if (!outputGui) {
                continue;
            }
            const std::vector<Edge*>& edges = outputGui->getInputsArrows();
            for (std::size_t i = 0; i < edges.size(); ++i) {
                if (edges[i] && (edges[i] != this) && (edges[i]->getSource() == dest) && edges[i]->isPipe()) {
                    neighbours.push_back(edges[i]);
                }
            }
        }
    }
    // A Dot's through direction depends on the pipes on both of its sides, so the curves on the far
    // side follow this one; one level is enough, since theirs depend on nothing past the Dot.
    relaying = true;
    for (std::size_t i = 0; i < neighbours.size(); ++i) {
        neighbours[i]->initLineNow();
    }
    relaying = false;
}

void
Edge::dropPipe()
{
    if (!_imp->isPipe) {
        return;
    }
    prepareGeometryChange();
    _imp->isPipe = false;
    _imp->pipeCarried = false;
    _imp->pipeTyped = false;
    _imp->pipe = QPainterPath();
    _imp->pipePolygonsValid = false;
}

void
Edge::initLine()
{
    NodeGuiPtr owner = _imp->isOutputEdge ? _imp->source.lock() : _imp->dest.lock();
    NodeGraph* graph = owner ? owner->getDagGui() : NULL;
    if (graph && graph->deferNodeRefresh(owner.get(), NodeGraph::eDeferredRefreshEdgeLines)) {
        return;
    }
    initLineNow();
}

// A node refresh lays the carried pipe out as if it were at rest; its free end goes back to the
// cursor at once rather than at the next mouse move.
static void
keepCarriedPipeAtCursor(const NodeGuiPtr& owner,
                        int inputNb)
{
    NodeGraph* graph = (owner && owner->isConnectorCarried(inputNb)) ? owner->getDagGui() : NULL;
    if (graph) {
        graph->dragPickedUpArrowToCursor();
    }
}

void
Edge::initLineNow()
{
    refreshDataKindPenNow();

    NodeGuiPtr source = _imp->source.lock();
    NodeGuiPtr dest = _imp->dest.lock();

    if (!source && !dest) {
        return;
    }

    if (buildPipe(source, dest)) {
        if ((_imp->inputNb == 0) && dynamic_cast<DotGui*>(dest.get())) {
            Edge* output = dest->getOutputArrow();
            if (output && output->isDotRing()) {
                output->initLineNow();
            }
        }
        relayDotNeighbourPipes();
        keepCarriedPipeAtCursor(dest, _imp->inputNb);

        return;
    }
    dropPipe();

    double sc = scale();
    ConnectorAnchor sourceAnchor;
    ConnectorAnchor destAnchor;
    if (source) {
        assert(source->getConnectorLayout());
        sourceAnchor = source->getConnectorLayout()->outputAnchor(std::string(), this);
    }
    if (dest) {
        assert(dest->getConnectorLayout());
        destAnchor = dest->getConnectorLayout()->inputAnchor(_imp->inputNb, this);
    }
    QRectF sourceBBOX = source ? sourceAnchor.outline : QRectF(0, 0, 1, 1);
    QRectF destBBOX = dest ? destAnchor.outline : QRectF(0, 0, 1, 1);
    QSize dstNodeSize;
    if (dest) {
        dstNodeSize = QSize( destBBOX.width(), destBBOX.height() );
    }

    QPointF dst;
    QRectF nubRect;
    QRectF ringRect;
    DotRingGeometry ringHit;
    double ringStrokeWidth = 0.;

    const bool nubStyle = appPTR->getCurrentSettings()->getOutputStyle() == Settings::eOutputStyleNub;
    const bool sourceIsDot = dynamic_cast<DotGui*>(source.get()) != 0;
    const bool dotRing = nubStyle && sourceIsDot;
    // In the Nub style a node's pipes all leave from the nub's centre, the middle of its bottom
    // edge. A Dot's pipes leave from its centre in any direction, as in the other styles. A node
    // whose outputs are ports has no nub: its pipes leave from the port.
    // Only a classic node has a nub; the others' output stubs point along their connector.
    const bool classicSource = source && source->usesRadialLayout();
    const bool fromNub = classicSource && nubStyle && !sourceIsDot && source->getConnectorLayout()->hasOutputEdge();
    const NodeShape::Body sourceBody = source ? source->outlineBody() : NodeShape::Body(NodeShape::eBodyRect);
    const QPointF bottomCentre = sourceBody.outputExit(sourceBBOX);

    if (dest) {
        dst = destAnchor.point;
    } else if (source && !dest) {
        const double stubLength = TO_DPIY(appPTR->getCurrentSettings()->getOutputStubLength());
        if (dotRing) {
            // Zoomed out, the gap and the stroke keep their size at zoom 1 in viewport pixels, and
            // the reach past the ring is the pipes' grab radius, so the ring stays visible and
            // grabbable however small the disk gets. The graph re-lays the ring when its zoom
            // changes (NodeGraph::refreshDotRingZoom()).
            NodeGraph* graph = source->getDagGui();
            const double zoom = graph ? std::abs(graph->transform().m11()) : 1.;
            const double perPixel = (zoom > 0.) ? std::max(1., 1. / zoom) : 1.;
            const QPointF centre = sourceBBOX.center();
            ringHit.centre = centre;
            ringHit.innerRadius = sourceBBOX.width() / 2.;
            ringStrokeWidth = pen().widthF() * perPixel;
            const double ringRadius = ringHit.innerRadius + TO_DPIX(DOT_RING_GAP) * sc * perPixel + ringStrokeWidth / 2.;
            const double grabRadius = std::max(grabRadiusPixels(false) / ((zoom > 0.) ? zoom : 1.), arrowheadWidthPixels() / 2.);
            ringHit.outerRadius = ringRadius + ringStrokeWidth / 2. + grabRadius;
            // The gap faces the far end of the Dot's input pipe as drawn: the node it comes from,
            // or the tip of the arrow dangling from the Dot while it has none. The input pipe
            // re-lays this ring whenever it is laid out itself (see the end of this function), so
            // the gap follows the input as it moves.
            Edge* input = source->getInputArrow(0);
            if (input && (input != this) && !input->line().isNull()) {
                ringHit.hasGap = dotRingGapAngle(centre, mapFromItem(input, input->line().p2()), &ringHit.gapAngle);
            }
            ringRect = QRectF(centre.x() - ringRadius, centre.y() - ringRadius, 2. * ringRadius, 2. * ringRadius);
            dst = centre;
        } else if (!classicSource) {
            dst = sourceAnchor.point + sourceAnchor.tangent * (sourceBBOX.height() / 2. + stubLength);
        } else if (nubStyle && !sourceIsDot) {
            const double radius = stubLength * OUTPUT_NUB_RADIUS_PER_STUB_LENGTH;
            nubRect = QRectF(bottomCentre.x() - radius, bottomCentre.y() - radius, 2. * radius, 2. * radius);
            dst = bottomCentre + QPointF(0., radius);
        } else {
            dst = bottomCentre + QPointF(0., stubLength);
        }
    }

    std::vector<QLineF> dstEdges;
    std::vector<QLineF> srcEdges;
    if (dest) {
        makeEdges(destBBOX, dstEdges);
    }
    if (source) {
        makeEdges(sourceBBOX, srcEdges);
    }


    QPointF srcpt;

    if (source && dest) {
        /// This is a connected edge, either input or output
        srcpt = fromNub ? bottomCentre : sourceAnchor.point;
        setLine( dst.x(), dst.y(), srcpt.x(), srcpt.y() );
    } else if (!source && dest) {
        /// The edge is an input edge which is unconnected
        srcpt = QPointF(dst.x() + (destAnchor.tangent.x() * 100000 * sc),
                        dst.y() + (destAnchor.tangent.y() * 100000 * sc));
        setLine( dst.x(), dst.y(), srcpt.x(), srcpt.y() );
    } else if (source && !dest) {
        /// The edge is an output edge which is unconnected
        // From the nub's centre, so that a pipe dragged out of the nub leaves from there.
        srcpt = fromNub ? bottomCentre : sourceAnchor.point;
        setLine( dst.x(), dst.y(), srcpt.x(), srcpt.y() );
    }

    bool foundDstIntersection = false;
    QPointF dstIntersection;

    if (dest) {
        for (int i = 0; i < 4; ++i) {
            QLineF::IntersectionType type = dstEdges[i].intersects(line(), &dstIntersection);

            if (type == QLineF::BoundedIntersection) {
                dstIntersection = dest->outlineBody().exit(destBBOX, line().p1(), dstIntersection);
                setLine( QLineF( dstIntersection, line().p2() ) );
                foundDstIntersection = true;
                break;
            }
        }
    }

    if (source && dest) {
        QPointF srcInteresect;
        bool foundSrcIntersection = false;
        if (foundDstIntersection && fromNub) {
            // The pipe ends on the source's bottom edge, where a bounded intersection with that
            // edge is down to rounding.
            srcInteresect = srcpt;
            foundSrcIntersection = true;
        } else if (foundDstIntersection) {
            ///Find the intersection with the source bbox
            for (int i = 0; i < 4; ++i) {
                QLineF::IntersectionType type = srcEdges[i].intersects(line(), &srcInteresect);

                if (type == QLineF::BoundedIntersection) {
                    srcInteresect = source->outlineBody().exit(sourceBBOX, line().p2(), srcInteresect);
                    foundSrcIntersection = true;
                    break;
                }
            }
        }
        if (foundSrcIntersection) {
            _imp->middlePoint = (srcInteresect + dstIntersection) / 2;
            ///Hide bend point for short edges
            double visibleLength  = QLineF(srcInteresect, dstIntersection).length();
            if ( (visibleLength < 50) && _imp->paintBendPoint ) {
                _imp->paintBendPoint = false;
                _imp->bendPointHiddenAutomatically = true;
            } else if ( (visibleLength >= 50) && _imp->bendPointHiddenAutomatically ) {
                _imp->bendPointHiddenAutomatically = false;
                _imp->paintBendPoint = true;
            }

            _imp->layMidLabel(QLineF(dstIntersection, srcInteresect));
        }
    } else if (!source && dest) {
        ///ok now that we have the direction between dst and srcPt we can get the distance between the center of the node
        ///and the intersection with the bbox. We add UNATTECHED_ARROW_LENGTH to that distance to position srcPt correctly.
        QPointF intersection;
        bool foundIntersection = false;
        for (int i = 0; i < 4; ++i) {
            QLineF::IntersectionType type = dstEdges[i].intersects(line(), &intersection);

            if (type == QLineF::BoundedIntersection) {
                intersection = dest->outlineBody().exit(destBBOX, line().p1(), intersection);
                setLine( QLineF( intersection, line().p2() ) );
                foundIntersection = true;
                break;
            }
        }

        assert(foundIntersection);
        if (foundIntersection) {
            double distToCenter = std::sqrt( ( intersection.x() - dst.x() ) * ( intersection.x() - dst.x() ) +
                                             ( intersection.y() - dst.y() ) * ( intersection.y() - dst.y() ) );
            distToCenter += TO_DPIY( appPTR->getCurrentSettings()->getDisconnectedArrowLength() );

            srcpt = QPointF(dst.x() + (destAnchor.tangent.x() * distToCenter * sc),
                            dst.y() + (destAnchor.tangent.y() * distToCenter * sc));
            setLine( dst.x(), dst.y(), srcpt.x(), srcpt.y() );

            if (_imp->label) {
                _imp->labelSegment = QLineF(intersection, srcpt);
                _imp->labelDangling = true;
                layDanglingInputLabels(destBBOX);
            }
        }
    }


    double length = std::max( EDGE_LENGTH_MIN, line().length() );


    ///This is the angle the edge forms with the X axis
    qreal a = std::acos(line().dx() / length);

    if (line().dy() < 0) {
        a = 2 * M_PI - a;
    }

    QPointF arrowIntersect;
    if (foundDstIntersection) {
        arrowIntersect = dstIntersection + QPointF(std::cos(a) * ARROW_OFFSET * sc,
                                                   std::sin(a) * ARROW_OFFSET * sc);
    } else {
        arrowIntersect = dst;
    }

    // The arrow head is part of boundingRect() and shape(), and setLine() above has already
    // announced the geometry change the line itself makes.
    prepareGeometryChange();
    _imp->arrowHead.clear();
    _imp->nubRect = nubRect;
    _imp->nubFull = !nubRect.isNull() && !sourceBody.isLevelAtOutput();
    if (nubRect.isNull()) {
        _imp->nubHitPath = QPainterPath();
    } else if (_imp->nubFull) {
        QPainterPath circle;
        circle.addEllipse(nubRect);
        _imp->nubHitPath = circle.subtracted(sourceBody.path(sourceBBOX));
    } else {
        _imp->nubHitPath = nubPath(nubRect, false);
    }
    _imp->ringRect = ringRect;
    _imp->ringHit = ringHit;
    _imp->ringStrokeWidth = ringStrokeWidth;
    if (nubRect.isNull() && ringRect.isNull()) {
        layArrowHead(arrowIntersect, a, pen().widthF(), sc, &_imp->arrowHead);
    }
    reportGeometryToGraph(this);

    if (!_imp->isOutputEdge && (_imp->inputNb == 0) && dynamic_cast<DotGui*>(dest.get())) {
        // Laid out now rather than through initLine(): a node refresh batch may be flushing this
        // edge, and the ring's gap must face where this pipe now arrives from.
        Edge* output = dest->getOutputArrow();
        if (output && output->isDotRing()) {
            output->initLineNow();
        }
    }
    relayDotNeighbourPipes();
    keepCarriedPipeAtCursor(_imp->isOutputEdge ? source : dest, _imp->inputNb);
} // initLine

// How much wider than its pen a haloed edge is drawn, in scene units.
static const double kConnectorHaloExtraWidth = 5.;

// The line's rect grown by the pen width, which holds the line stroked with any cap or join. Item
// lookups and painting ask for this on every edge, so it cannot afford the path stroking that
// QGraphicsLineItem::boundingRect() does on each call.
static QRectF
strokedLineBounds(const QLineF& line,
                  qreal penWidth)
{
    return QRectF(line.p1(), line.p2()).normalized().adjusted(-penWidth, -penWidth, penWidth, penWidth);
}

QRectF
Edge::boundingRect() const
{
    if (_imp->isPipe) {
        const qreal margin = getDrawnPen().widthF();
        QRectF rect = _imp->pipe.boundingRect().adjusted(-margin, -margin, margin, margin);
        const QRectF headRect = _imp->arrowHead.boundingRect();
        if (!headRect.isNull()) {
            rect = rect.united(headRect.adjusted(-1., -1., 1., 1.));
        }
        if (!_imp->pipeTyped) {
            rect = rect.united(bendPointRect(_imp->middlePoint).adjusted(-1., -1., 1., 1.));
        }

        return rect;
    }
    // The arrow head is painted outside the line's own rect, exactly as shape() below already
    // accounts for.
    QRectF rect = strokedLineBounds(line(), pen().widthF() + ((_imp->connectorHighlight == eEdgeConnectorHighlightHalo) ? kConnectorHaloExtraWidth : 0.));
    QRectF headRect = _imp->arrowHead.boundingRect();

    if (!headRect.isNull()) {
        // Padded a pixel for antialiasing.
        rect = rect.united(headRect.adjusted(-1., -1., 1., 1.));
    }
    if (!_imp->nubRect.isNull()) {
        // Padded a pixel for antialiasing.
        QRectF drawn = _imp->nubRect;
        if (!_imp->nubFull) {
            drawn.setTop(_imp->nubRect.center().y());
        }
        rect = rect.united(drawn.adjusted(-1., -1., 1., 1.));
    }
    if (!_imp->ringRect.isNull()) {
        // The ring's hit area, which holds its stroke, padded a pixel for antialiasing.
        const QPointF c = _imp->ringHit.centre;
        const double r = _imp->ringHit.outerRadius + 1.;
        rect = rect.united(QRectF(c.x() - r, c.y() - r, 2. * r, 2. * r));
    }

    return rect;
}

bool
dotRingGapAngle(const QPointF& centre,
                const QPointF& inputSource,
                double* gapAngle)
{
    const QPointF d = inputSource - centre;
    if ((d.x() == 0.) && (d.y() == 0.)) {
        return false;
    }
    *gapAngle = std::atan2(d.y(), d.x());

    return true;
}

bool
isPointInDotRingHitArea(const DotRingGeometry& ring,
                        const QPointF& point)
{
    const QPointF d = point - ring.centre;
    const double r = std::sqrt(d.x() * d.x() + d.y() * d.y());
    if ((r <= ring.innerRadius) || (r > ring.outerRadius)) {
        return false;
    }
    if (!ring.hasGap) {
        return true;
    }
    const double fromGap = std::remainder(std::atan2(d.y(), d.x()) - ring.gapAngle, 2. * M_PI);

    return std::abs(fromGap) >= M_PI * kDotRingGapFraction;
}

// QPainterPath measures arcs in degrees counter-clockwise on screen, from +x towards -y.
static void
dotRingArcDegrees(const DotRingGeometry& ring,
                  double* start,
                  double* span)
{
    if (!ring.hasGap) {
        *start = 0.;
        *span = 360.;

        return;
    }
    const double halfGap = 180. * kDotRingGapFraction;
    *start = -ring.gapAngle * 180. / M_PI + halfGap;
    *span = 360. - 2. * halfGap;
}

static QRectF
circleRect(const QPointF& centre,
           double radius)
{
    return QRectF(centre.x() - radius, centre.y() - radius, 2. * radius, 2. * radius);
}

QPainterPath
dotRingHitPath(const DotRingGeometry& ring)
{
    QPainterPath path;

    if (!ring.hasGap) {
        // The annulus, under the default odd-even fill.
        path.addEllipse(ring.centre, ring.outerRadius, ring.outerRadius);
        path.addEllipse(ring.centre, ring.innerRadius, ring.innerRadius);

        return path;
    }
    double start, span;
    dotRingArcDegrees(ring, &start, &span);
    const QRectF outer = circleRect(ring.centre, ring.outerRadius);
    path.arcMoveTo(outer, start);
    path.arcTo(outer, start, span);
    path.arcTo(circleRect(ring.centre, ring.innerRadius), start + span, -span);
    path.closeSubpath();

    return path;
}

QPainterPath
dotRingArcPath(const DotRingGeometry& ring,
               double radius)
{
    QPainterPath path;
    double start, span;

    dotRingArcDegrees(ring, &start, &span);
    const QRectF rect = circleRect(ring.centre, radius);
    path.arcMoveTo(rect, start);
    path.arcTo(rect, start, span);
    if (!ring.hasGap) {
        path.closeSubpath();
    }

    return path;
}

QPainterPath
Edge::shape() const
{
    if (_imp->isPipe) {
        QPainterPathStroker stroker;
        stroker.setWidth(getDrawnPen().widthF());
        QPainterPath path = stroker.createStroke(_imp->pipe);
        if (_imp->arrowHead.size() == 3) {
            QPainterPath head;
            head.addPolygon(_imp->arrowHead);
            head.closeSubpath();
            path = path.united(head);
        }

        return path;
    }
    QPainterPath path = QGraphicsLineItem::shape();

    if (_imp->arrowHead.size() == 3) {
        // The head winds against the pipe's stroke, so simply adding it would cancel the winding
        // where the pipe runs through the head and leave a hole along its axis.
        QPainterPath head;
        head.addPolygon(_imp->arrowHead);
        head.closeSubpath();
        path = path.united(head);
    }
    if (!_imp->nubRect.isNull()) {
        path.addPath(_imp->nubHitPath);
    }
    if (!_imp->ringRect.isNull()) {
        path.addPath(dotRingHitPath(_imp->ringHit));
    }

    return path;
}

static inline double
sqr(double x)
{
    return x * x;
}

static double
dist2(const QPointF & p1,
      const QPointF & p2)
{
    return sqr( p2.x() - p1.x() ) +  sqr( p2.y() - p1.y() );
}

double
Edge::dist2ToSegment(const QLineF& line,
                     const QPointF& p)
{
    double length2 = line.length() * line.length();
    const QPointF & p1 = line.p1();
    const QPointF &p2 = line.p2();

    if (length2 == 0.) {
        return dist2(p, p1);
    }
    // Consider the line extending the segment, parameterized as p1 + t (p2 - p1).
    // We find projection of point p onto the line.
    // It falls where t = [(p-p1) . (p2-p1)] / |p2-p1|^2
    double t = ( ( p.x() - p1.x() ) * ( p2.x() - p1.x() ) + ( p.y() - p1.y() ) * ( p2.y() - p1.y() ) ) / length2;
    if (t < 0) {
        return dist2(p, p1);
    }
    if (t > 1) {
        return dist2(p, p2);
    }

    return dist2( p, QPointF( p1.x() + t * ( p2.x() - p1.x() ),
                              p1.y() + t * ( p2.y() - p1.y() ) ) );
}

double
Edge::arrowheadWidthPixels()
{
    return arrowheadWidthMultiple() * pipeWidthPreference();
}

double
Edge::grabRadiusPixels(bool dangling)
{
    const double width = pipeWidthPreference();
    // A press anywhere on the arrowhead is within reach of the line through its axis.
    const double headReach = arrowheadWidthPixels() / 2.;

    if (dangling) {
        return std::max(TO_DPIX(std::max(DANGLING_GRAB_RADIUS_MIN, DANGLING_GRAB_RADIUS_PER_WIDTH * width)), headReach);
    }

    return std::max(TO_DPIX(std::max(GRAB_RADIUS_MIN, GRAB_RADIUS_PER_WIDTH * width)), headReach);
}

bool
Edge::isDangling() const
{
    return !_imp->source.lock() || !_imp->dest.lock();
}

bool
Edge::isScenePointOnNub(const QPointF& scenePoint) const
{
    if (!_imp->ringRect.isNull()) {
        return isPointInDotRingHitArea(_imp->ringHit, mapFromScene(scenePoint));
    }

    return !_imp->nubRect.isNull() && _imp->nubHitPath.contains(mapFromScene(scenePoint));
}

bool
Edge::isScenePointOnArrowhead(const QPointF& scenePoint) const
{
    return (_imp->arrowHead.size() == 3) && _imp->arrowHead.containsPoint(mapFromScene(scenePoint), Qt::OddEvenFill);
}

bool
Edge::isDotRing() const
{
    return !_imp->ringRect.isNull();
}

bool
Edge::getDotRingStroke(QPainterPath* centreLine,
                       double* strokeWidth) const
{
    if (_imp->ringRect.isNull()) {
        return false;
    }
    *centreLine = dotRingArcPath(_imp->ringHit, _imp->ringRect.width() / 2.);
    *strokeWidth = _imp->ringStrokeWidth;

    return true;
}

void
Edge::refreshPipeWidth()
{
    const int width = pipeWidthPreference();

    if (pen().width() == width) {
        return;
    }
    QPen p = pen();
    p.setWidth(width);
    setPen(p);
}

// Higher wins over lower whatever the distances: a press on a drawn nub, then on a drawn
// arrowhead, picks that item over pipes that merely pass nearer.
static int
pickPriority(const EdgeNearbyCandidate& candidate)
{
    if (candidate.onNub) {
        return 2;
    }

    return candidate.onArrowhead ? 1 : 0;
}

double
Edge::dist2ToPath(const QPainterPath& path,
                  const QPointF& point)
{
    double best = -1.;
    const QList<QPolygonF> polygons = path.toSubpathPolygons();

    for (const QPolygonF& polygon : polygons) {
        for (int i = 0; (i + 1) < polygon.size(); ++i) {
            const double d2 = dist2ToSegment(QLineF(polygon[i], polygon[i + 1]), point);
            if ((best < 0.) || (d2 < best)) {
                best = d2;
            }
        }
        if ((polygon.size() == 1) && ((best < 0.) || (dist2(polygon[0], point) < best))) {
            best = dist2(polygon[0], point);
        }
    }

    return (best < 0.) ? std::numeric_limits<double>::infinity() : best;
}

bool
isEdgeCandidateWithinReach(const QPointF& scenePos,
                           const EdgeNearbyCandidate& candidate,
                           double grabRadius,
                           double danglingGrabRadius,
                           double* dist2)
{
    const double radius = candidate.isDangling ? danglingGrabRadius : grabRadius;

    *dist2 = (candidate.drawnDist2 >= 0.) ? candidate.drawnDist2 : Edge::dist2ToSegment(candidate.line, scenePos);

    return candidate.onArrowhead || !(*dist2 > radius * radius);
}

int
pickNearestEdgeCandidate(const QPointF& scenePos,
                         const std::vector<EdgeNearbyCandidate>& candidates,
                         double grabRadius,
                         double danglingGrabRadius)
{
    int nearestIndex = -1;
    int nearestPriority = 0;
    double nearestDist2 = 0.;
    int ringIndex = -1;

    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].isDotRing) {
            // A Dot's ring has no line to grab along, only its own hit area.
            if (candidates[i].onNub && (ringIndex == -1)) {
                ringIndex = (int)i;
            }
            continue;
        }
        double d2 = 0.;
        if (!isEdgeCandidateWithinReach(scenePos, candidates[i], grabRadius, danglingGrabRadius, &d2)) {
            continue;
        }
        const int priority = pickPriority(candidates[i]);
        if ((nearestIndex == -1) || (priority > nearestPriority) || ((priority == nearestPriority) && (d2 < nearestDist2))) {
            nearestIndex = (int)i;
            nearestPriority = priority;
            nearestDist2 = d2;
        }
    }

    // The pipes a Dot feeds all leave from its centre, through its ring, so a ring that gave way
    // to the pipes within reach could never be grabbed once the graph is zoomed out and the grab
    // radius covers the whole ring. Only a nub or an arrowhead under the press beats it.
    if ((ringIndex != -1) && (nearestPriority == 0)) {
        return ringIndex;
    }

    return nearestIndex;
}

bool
Edge::layDraggedPipe(bool movesDest,
                     const QPointF& freeEnd,
                     const ConnectorAnchor* target)
{
    if (appPTR->getCurrentSettings()->getPipeShape() != Settings::ePipeShapeBezier) {
        return false;
    }
    const NodeGuiPtr fixed = movesDest ? _imp->source.lock() : _imp->dest.lock();
    ConnectorLayout* layout = fixed ? fixed->getConnectorLayout() : NULL;
    if (!layout) {
        return false;
    }
    const bool fixedClassic = dynamic_cast<RadialLayout*>(layout) != 0;
    if (fixedClassic && !target) {
        return false;
    }

    const double sc = scale();
    const QPointF freePoint = target ? target->point : freeEnd;
    std::string outputName;
    const NodeGuiPtr dest = _imp->dest.lock();
    PortListLayout* destPorts = dest ? dynamic_cast<PortListLayout*>(dest->getConnectorLayout()) : NULL;
    if (movesDest && destPorts && dynamic_cast<PortListLayout*>(layout)) {
        outputName = destPorts->outputNameForInput(_imp->inputNb);
    }
    ConnectorAnchor anchor;
    if (!movesDest) {
        anchor = layout->inputAnchor(_imp->inputNb, this);
    } else if (readsWholeNode(dest)) {
        anchor = layout->nodeAnchor(this);
    } else {
        anchor = layout->outputAnchor(outputName, this);
    }
    QPointF fixedPoint = anchor.point;
    QPointF fixedTangent = anchor.tangent;
    if (fixedClassic) {
        layClassicPipeEnd(fixed, anchor, movesDest, freePoint, true, this, &fixedPoint, &fixedTangent);
    }
    // Away from a connector, the free end comes in as the pipe would at a connector facing the
    // fixed one.
    const QPointF freeTangent = target ? target->tangent : -fixedTangent;
    const QPointF start = movesDest ? fixedPoint : freePoint;
    const QPointF startTangent = movesDest ? fixedTangent : freeTangent;
    const QPointF end = movesDest ? freePoint : fixedPoint;
    const QPointF endTangent = movesDest ? freeTangent : fixedTangent;

    // A classic destination is entered through an arrowhead, as its pipes are. A free end is never
    // one: a target is a body connector, and away from one the pipe must end at the cursor.
    QPolygonF head;
    QPointF curveEnd = end;
    if (!movesDest && fixedClassic) {
        const QPointF tip = end + endTangent * (ARROW_OFFSET * sc);
        layArrowHead(tip, std::atan2(endTangent.y(), endTangent.x()), pen().widthF(), sc, &head);
        curveEnd = (head[1] + head[2]) / 2.;
    }

    prepareGeometryChange();
    QPainterPath path(start);
    appendPipeCurve(&path, start, startTangent, curveEnd, endTangent);
    _imp->pipe = path;
    _imp->pipePolygonsValid = false;
    _imp->isPipe = true;
    _imp->pipeCarried = true;
    _imp->pipeTyped = false;
    _imp->pipeConverts = false;
    _imp->pipeArray = false;
    _imp->middlePoint = path.pointAtPercent(0.5);
    _imp->arrowHead = head;
    _imp->nubRect = QRectF();
    _imp->ringRect = QRectF();

    return true;
} // Edge::layDraggedPipe

void
Edge::dragSource(const QPointF& src,
                 const ConnectorAnchor* target)
{
    dropPipe();
    setLine( QLineF(line().p1(), src) );

    double a = std::acos( line().dx() / std::max( EDGE_LENGTH_MIN, line().length() ) );
    if (line().dy() < 0) {
        a = 2 * M_PI - a;
    }

    prepareGeometryChange();
    _imp->nubRect = QRectF();
    _imp->ringRect = QRectF();
    layArrowHead(line().p1(), a, pen().widthF(), 1., &_imp->arrowHead);

    if (layDraggedPipe(false, src, target)) {
        _imp->layMidLabel(_imp->pipe);
    } else {
        _imp->layMidLabel(QLineF(line().p1(), src));
    }
    reportGeometryToGraph(this);
}

void
Edge::dragDest(const QPointF& dst,
               const ConnectorAnchor* target)
{
    dropPipe();
    setLine( QLineF( dst, line().p2() ) );

    double a = std::acos( line().dx() / std::max( EDGE_LENGTH_MIN, line().length() ) );
    if (line().dy() < 0) {
        a = 2 * M_PI - a;
    }

    prepareGeometryChange();
    _imp->nubRect = QRectF();
    _imp->ringRect = QRectF();
    layArrowHead(line().p1(), a, pen().widthF(), 1., &_imp->arrowHead);

    if (layDraggedPipe(true, dst, target)) {
        _imp->layMidLabel(_imp->pipe);
    } else {
        _imp->layMidLabel(QLineF(dst, line().p2()));
    }
    reportGeometryToGraph(this);
}

void
Edge::setBendPointVisible(bool visible)
{
    _imp->paintBendPoint = visible;
    if (!visible) {
        _imp->bendPointHiddenAutomatically = false;
    }
    update();
}

bool
Edge::isNearbyBendPoint(const QPointF & scenePoint)
{
    if (_imp->pipeTyped) {
        return false;
    }
    assert( _imp->source.lock() && _imp->dest.lock() );
    QPointF pos = mapFromScene(scenePoint);
    if ( ( pos.x() >= (_imp->middlePoint.x() - 10) ) && ( pos.x() <= (_imp->middlePoint.x() + 10) ) &&
         ( pos.y() >= (_imp->middlePoint.y() - 10) ) && ( pos.y() <= (_imp->middlePoint.y() + 10) ) ) {
        return true;
    }

    return false;
}

// Colour is the only data-kind channel on edges, so it does not need a second (e.g. width)
// channel to stay legible. The dash pattern below is unrelated: it signals edge activity (mask /
// hidden input), an orthogonal, simultaneously-possible state. The actual colours are user-facing
// Preferences knobs (Settings::getEdgeColor), defaulting to colours that stay
// distinguishable from each other under the common forms of colour-vision deficiency.
// A source in a domain category with its own edge colour (VDB, whose grids travel as
// geometry) overrides the colour of the kind it outputs, unless that kind is the network one:
// a Pyro microsolver is in the VDB domain but passes a chain of steps, not grids.
static bool
kindTintColor(DataKindEnum kind,
              NodeCategoryEnum sourceCategory,
              QColor* color)
{
    float r, g, b;

    if (!appPTR->getCurrentSettings()->getEdgeColor(kind, sourceCategory, &r, &g, &b)) {
        return false;
    }
    color->setRgbF(r, g, b);

    return true;
}

// Only the domain half of Node::getNodeCategory(): it is all getEdgeColor() distinguishes, and
// it skips the label heuristic on a path that runs on every line refresh.
static NodeCategoryEnum
sourceDomainCategory(const NodePtr& node)
{
    std::list<std::string> grouping;
    node->getPluginGrouping(&grouping);
    NodeCategoryEnum category;

    return Node::domainCategoryFromGrouping(grouping, &category) ? category : eNodeCategoryOther;
}

void
Edge::refreshDataKindPen(bool force)
{
    NodeGuiPtr owner = _imp->isOutputEdge ? _imp->source.lock() : _imp->dest.lock();
    NodeGraph* graph = owner ? owner->getDagGui() : NULL;
    if (graph && graph->deferNodeRefresh(owner.get(), force ? NodeGraph::eDeferredRefreshDataKindPenForced : NodeGraph::eDeferredRefreshDataKindPen)) {
        return;
    }
    refreshDataKindPenNow(force);
}

void
Edge::refreshDataKindPenNow(bool force)
{
    NodeGuiPtr src = _imp->source.lock();
    DataKindEnum kind = eDataKindPolymorphic;
    NodeCategoryEnum sourceCategory = eNodeCategoryOther;

    if (src) {
        NodePtr srcNode = src->getNode();
        kind = srcNode ? srcNode->getEffectiveOutputDataKind() : eDataKindPolymorphic;
        sourceCategory = srcNode ? sourceDomainCategory(srcNode) : eNodeCategoryOther;
    } else if (!_imp->isOutputEdge) {
        // No source to take a kind from: fall back to what this input itself accepts, so a
        // dangling pipe into a Deep-only input still reads as deep. An input declaring
        // eDataKindPolymorphic (accepts anything) or eDataKindImage stays neutral, same as a
        // connected image-kind source does.
        NodeGuiPtr dst = _imp->dest.lock();
        NodePtr dstNode = dst ? dst->getNode() : NodePtr();
        EffectInstancePtr dstEffect = dstNode ? dstNode->getEffectInstance() : EffectInstancePtr();
        if (dstEffect) {
            kind = dstEffect->getInputDataKind(_imp->inputNb);
        }
    }

    if ((kind == _imp->dataKind) && (sourceCategory == _imp->sourceCategory) && !force) {
        return;
    }
    _imp->dataKind = kind;
    _imp->sourceCategory = sourceCategory;
    // Cached rather than read in paint() so the colour only follows saved Preferences.
    _imp->hasKindTint = kindTintColor(kind, sourceCategory, &_imp->kindTint);
    appearanceChanged();
    if (NodeGuiPtr owner = _imp->isOutputEdge ? src : _imp->dest.lock()) {
        owner->onEdgeKindColorChanged();
    }
}

QColor
Edge::getKindColor() const
{
    return _imp->hasKindTint ? _imp->kindTint : _imp->defaultColor;
}

// The opacity of an edge a gesture passes over, beside the ones it offers.
static const double kConnectorDimmedOpacity = 0.3;

QPen
Edge::getDrawnPen() const
{
    QPen myPen = pen();
    const NodeGuiPtr linkDst = _imp->isOutputEdge ? NodeGuiPtr() : _imp->dest.lock();
    const bool linkRevealed = isLinkNode(linkDst) && isLinkEdgeRevealed(linkDst, _imp->source.lock());
    if (_imp->paintWithDash || linkRevealed) {
        QVector<qreal> dashStyle;
        const qreal unit = DASH_PEN_WIDTH / std::max(myPen.widthF(), 1.);
        dashStyle << 3 * unit << 4 * unit;
        myPen.setDashPattern(dashStyle);
    } else {
        myPen.setStyle(Qt::SolidLine);
    }

    QColor color;
    // A highlight marks a pipe an edit in progress will change, which matters more than the
    // selection of its node.
    if (_imp->useHighlight || _imp->hoverHighlight || (_imp->connectorHighlight == eEdgeConnectorHighlightHalo)) {
        color = selectionColorWithAlpha();
    } else if (linkRevealed) {
        color = QColor(0xcc, 0x55, 0x00);
        if (linkDst->getNode()->getPluginID() == PLUGINID_NATRON_LINK) {
            double r = 0., g = 0., b = 0.;
            const NodeGuiPtr src = _imp->source.lock();
            if (src && src->getNode() && src->getNode()->getColor(&r, &g, &b)) {
                color = QColor::fromRgbF(r, g, b);
            }
        }
    } else if (_imp->useSelected) {
        color = Qt::white;
    } else if (_imp->useRenderingColor) {
        color = _imp->renderingColor;
    } else if (_imp->pipeTyped) {
        color = _imp->pipeSourceColor;
    } else {
        color = getKindColor();
    }
    if (_imp->connectorHighlight == eEdgeConnectorHighlightDimmed) {
        color.setAlphaF(color.alphaF() * kConnectorDimmedOpacity);
    }
    myPen.setColor(color);
    if (_imp->connectorHighlight == eEdgeConnectorHighlightHalo) {
        myPen.setWidthF(myPen.widthF() + kConnectorHaloExtraWidth);
    }
    if (_imp->isPipe) {
        myPen.setCapStyle(Qt::RoundCap);
        if (_imp->pipeArray) {
            myPen.setWidthF(myPen.widthF() * 2.);
        }
    }

    return myPen;
}

void
Edge::paint(QPainter* painter,
            const QStyleOptionGraphicsItem* /*options*/,
            QWidget* /*parent*/)
{
    NodeGuiPtr dst = _imp->dest.lock();
    NodeGraph* graph = dst ? dst->getDagGui() : NULL;
    if ((graph && graph->isDoingNavigatorRender()) || _imp->hiddenByPreview) {
        return;
    }
    if (!graph) {
        NodeGuiPtr src = _imp->source.lock();
        graph = src ? src->getDagGui() : NULL;
    }

    bool antialias = graph ? graph->isAntiAliasingEnabled() : appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled();
    if (!antialias) {
        painter->setRenderHint(QPainter::Antialiasing, false);
    }

    QPen myPen = getDrawnPen();
    const QColor color = myPen.color();

    if (_imp->isPipe) {
        const bool overridden = _imp->useHighlight || _imp->hoverHighlight || _imp->useSelected || _imp->useRenderingColor || (_imp->connectorHighlight == eEdgeConnectorHighlightHalo);
        if (_imp->pipeConverts && !overridden) {
            const QPointF start = _imp->pipe.pointAtPercent(0.);
            const QPointF end = _imp->pipe.pointAtPercent(1.);
            QLinearGradient gradient(start, end);
            QColor sourceColor = _imp->pipeSourceColor;
            QColor destColor = _imp->pipeDestColor;
            if (_imp->connectorHighlight == eEdgeConnectorHighlightDimmed) {
                sourceColor.setAlphaF(sourceColor.alphaF() * kConnectorDimmedOpacity);
                destColor.setAlphaF(destColor.alphaF() * kConnectorDimmedOpacity);
            }
            gradient.setColorAt(0., sourceColor);
            gradient.setColorAt(1., destColor);
            myPen.setBrush(gradient);
        }
        painter->setPen(myPen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(_imp->pipe);
        if ((_imp->arrowHead.size() == 3) && !(graph && graph->isLowDetail())) {
            QPainterPath headPath;
            headPath.addPolygon(_imp->arrowHead);
            headPath.closeSubpath();
            painter->fillPath(headPath, color);
        }
        if (isBendPointVisible()) {
            QPainterPath bendPointPath;
            bendPointPath.addEllipse(bendPointRect(_imp->middlePoint));
            bendPointPath.closeSubpath();
            painter->fillPath(bendPointPath, Qt::yellow);
        }

        return;
    }

    if (!_imp->nubRect.isNull()) {
        painter->fillPath(nubPath(_imp->nubRect, _imp->nubFull), color);

        return;
    }
    if (!_imp->ringRect.isNull()) {
        // Shown only while a press would pull a pipe from the Dot, so always in the hover colour.
        if (_imp->hoverHighlight) {
            // Flat caps end the stroke where the gap's hit test does.
            painter->setPen(QPen(color, _imp->ringStrokeWidth, Qt::SolidLine, Qt::FlatCap));
            painter->setBrush(Qt::NoBrush);
            painter->drawPath(dotRingArcPath(_imp->ringHit, _imp->ringRect.width() / 2.));
        }

        return;
    }

    painter->setPen(myPen);

    const bool drawHead = (_imp->arrowHead.size() == 3) && !(graph && graph->isLowDetail());
    QLineF drawnLine = line();
    if (drawHead) {
        // The pipe stops at the head's base: past it, its width and cap would blunt the head's tip.
        drawnLine.setP1((_imp->arrowHead[1] + _imp->arrowHead[2]) / 2.);
    }
    painter->drawLine(drawnLine);

    if (!drawHead) {
        return;
    }

    QPainterPath headPath;
    headPath.addPolygon(_imp->arrowHead);
    headPath.closeSubpath();
    painter->fillPath(headPath, color);

    if (_imp->paintBendPoint) {
        QPainterPath bendPointPath;
        bendPointPath.addEllipse(bendPointRect(_imp->middlePoint));
        bendPointPath.closeSubpath();
        painter->fillPath(bendPointPath, Qt::yellow);
    }
} // Edge::paint

LinkArrow::LinkArrow(const NodeGuiPtr& master,
                     const NodeGuiPtr& slave,
                     QGraphicsItem* parent)
    : QObject()
    , QGraphicsLineItem(parent)
    , _master(master)
    , _slave(slave)
    , _arrowHead()
    , _renderColor(Qt::black)
    , _headColor(Qt::white)
    , _lineWidth(1)
    , _undirected(false)
    , _dashed(false)
    , _parallelSlot(0.)
{
    assert(master && slave);
    QObject::connect( master.get(), SIGNAL(positionChanged(int,int)), this, SLOT(refreshPosition()) );
    QObject::connect( slave.get(), SIGNAL(positionChanged(int,int)), this, SLOT(refreshPosition()) );

    refreshPosition();
    setZValue(master->zValue() - 5);
}

LinkArrow::~LinkArrow()
{
}

void
LinkArrow::setColor(const QColor & color)
{
    _renderColor = color;
    QPen linePen = pen();
    linePen.setColor(color);
    setPen(linePen);
}

void
LinkArrow::setArrowHeadColor(const QColor & headColor)
{
    _headColor = headColor;
}

void
LinkArrow::setWidth(int lineWidth)
{
    _lineWidth = lineWidth;
}

void
LinkArrow::setUndirected(bool undirected)
{
    _undirected = undirected;
    update();
}

void
LinkArrow::setDashed(bool dashed)
{
    _dashed = dashed;
    // paint() sets the style itself; the item's pen carries it too so that scripts can read it.
    QPen itemPen = pen();
    itemPen.setStyle(dashed ? Qt::DashLine : Qt::SolidLine);
    setPen(itemPen);
    update();
}

void
LinkArrow::setParallelOffset(double slot)
{
    if (slot == _parallelSlot) {
        return;
    }
    _parallelSlot = slot;
    refreshPosition();
    update();
}

void
LinkArrow::refreshPosition()
{
    NodeGuiPtr slave = _slave.lock();
    NodeGuiPtr master = _master.lock();
    QRectF bboxSlave;

    if (slave) {
        bboxSlave = mapFromItem(slave.get(), slave->outlineBoundingRect()).boundingRect();
    }

    ///like the box master in kfc! was bound to name it so I'm hungry atm
    QRectF boxMaster;
    if (master) {
        boxMaster = mapFromItem(master.get(), master->outlineBoundingRect()).boundingRect();
    }
    QPointF dst = boxMaster.center();
    QPointF src = bboxSlave.center();
    const QLineF run(src, dst);
    if ((_parallelSlot != 0.) && (run.length() > 0.)) {
        const QPointF normal(-run.dy() / run.length(), run.dx() / run.length());
        const QPointF shift = normal * (_parallelSlot * LINK_ARROW_PARALLEL_SPACING);
        src += shift;
        dst += shift;
    }

    setLine( QLineF(src, dst) );

    ///Get the intersections of the line with the nodes
    std::vector<QLineF> masterEdges;
    std::vector<QLineF> slaveEdges;
    makeEdges(bboxSlave, slaveEdges);
    makeEdges(boxMaster, masterEdges);


    QPointF masterIntersect;
    QPointF slaveIntersect;
    bool foundIntersection = false;
    for (int i = 0; i < 4; ++i) {
        QLineF::IntersectionType type = slaveEdges[i].intersects(line(), &slaveIntersect);
        if (type == QLineF::BoundedIntersection) {
            foundIntersection = true;
            break;
        }
    }

    if (!foundIntersection) {
        ///Don't bother continuing, there's no intersection that means the line is contained in the node bbox

        ///hence that the 2 nodes are overlapping on the nodegraph so probably we wouldn't see the link anyway.
        return;
    }

    foundIntersection = false;
    for (int i = 0; i < 4; ++i) {
        QLineF::IntersectionType type = masterEdges[i].intersects(line(), &masterIntersect);
        if (type == QLineF::BoundedIntersection) {
            foundIntersection = true;
            break;
        }
    }
    if (!foundIntersection) {
        ///Don't bother continuing, there's no intersection that means the line is contained in the node bbox

        ///hence that the 2 nodes are overlapping on the nodegraph so probably we wouldn't see the link anyway.
        return;
    }

    ///Now get the middle of the visible portion of the link
    QPointF middle = (masterIntersect + slaveIntersect) / 2.;
    double length = std::max( EDGE_LENGTH_MIN, line().length() );
    ///This is the angle the edge forms with the X axis
    qreal a = std::acos(line().dx() / length);

    if (line().dy() < 0) {
        a = 2 * M_PI - a;
    }

    qreal arrowSize = 10. * scale();
    QPointF arrowP1 = middle + QPointF(std::cos(a + ARROW_HEAD_ANGLE / 2) * arrowSize,
                                       std::sin(a + ARROW_HEAD_ANGLE / 2) * arrowSize);
    QPointF arrowP2 = middle + QPointF(std::cos(a - ARROW_HEAD_ANGLE / 2) * arrowSize,
                                       std::sin(a - ARROW_HEAD_ANGLE / 2) * arrowSize);

    _arrowHead.clear();
    _arrowHead << middle << arrowP1 << arrowP2;
} // refreshPosition

QRectF
LinkArrow::boundingRect() const
{
    return strokedLineBounds(line(), std::max<qreal>(pen().widthF(), _lineWidth));
}

void
LinkArrow::paint(QPainter *painter,
                 const QStyleOptionGraphicsItem* /*options*/,
                 QWidget* /*parent*/)
{
    NodeGuiPtr node = _master.lock();
    if (!node) {
        node = _slave.lock();
    }
    NodeGraph* graph = node ? node->getDagGui() : NULL;
    bool antialias = graph ? graph->isAntiAliasingEnabled() : appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled();

    if (!antialias) {
        painter->setRenderHint(QPainter::Antialiasing, false);
    }
    QPen myPen = pen();

    myPen.setColor(_renderColor);
    myPen.setWidth(_lineWidth);
    myPen.setStyle(_dashed ? Qt::DashLine : Qt::SolidLine);
    painter->setPen(myPen);
    QLineF l = line();
    painter->drawLine(l);

    if (_undirected) {
        return;
    }

    myPen.setStyle(Qt::SolidLine);
    painter->setPen(myPen);

    QPainterPath headPath;
    headPath.addPolygon(_arrowHead);
    headPath.closeSubpath();
    painter->fillPath(headPath, _headColor);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_Edge.cpp"
