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

#ifndef Natron_Gui_NodeGui_h
#define Natron_Gui_NodeGui_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QBrush>
#include <QColor>
#include <QFont>
#include <QLineF>
#include <QMutex>
#include <QPainterPath>
#include <QPen>
#include <QPointer>
#include <QRectF>
#include <QSize>
GCC_ONLY_DIAG_OFF(class-memaccess)
#include <QVector>
GCC_ONLY_DIAG_ON(class-memaccess)
#include <QGraphicsItem>
#include <QDialog>
#include <QMutex>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/GlobalDefines.h"

#include "Engine/NodeGuiI.h"
#include "Engine/EngineFwd.h"

#include "Gui/GuiFwd.h"
#include "Gui/LiveSessionUserMark.h"
#include "Gui/NodeShape.h"

#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER

class NodeGuiDecorations;
class NodeGuiTileGlyph;

/**
 * @brief What the colour of a node's device badge says: placement chose the device, the node's Execution forced it,
 * or the node was forced to the GPU and ran on the CPU instead.
 **/
enum PlacementBadgeEnum {
    ePlacementBadgeAuto,
    ePlacementBadgeForced,
    ePlacementBadgeFallback
};

/**
 * @brief A badge drawn at a corner or edge of a node. Badges are not scene items of their own: a
 * node's badges are all drawn, hit and given tooltips by its NodeGuiDecorations item.
 **/
class NodeGuiIndicator
{
public:
    /**
     * @brief A badge filled with a flat colour, showing a letter.
     **/
    NodeGuiIndicator(NodeGuiDecorations* layer,
                     const QString& text,
                     const QPointF& topLeft,
                     int width,
                     int height,
                     const QColor& fill,
                     const QColor& textColor);

    /**
     * @brief A badge of the given diameter filled with fill, showing icon stroked in iconColor. The icon
     * is a vector path centred on (0,0) that fits in the badge: it scales with the graph and stays crisp
     * at any zoom and device pixel ratio.
     **/
    NodeGuiIndicator(NodeGuiDecorations* layer,
                     const QPainterPath& icon,
                     const QPointF& center,
                     double diameter,
                     const QColor& fill,
                     const QColor& iconColor);

    /**
     * @brief A device badge, as NodeGuiDecorations::makePlacementBadge() makes it.
     **/
    NodeGuiIndicator(NodeGuiDecorations* layer,
                     const QString& letter,
                     PlacementBadgeEnum state,
                     const QPointF& center,
                     double diameter);

    ~NodeGuiIndicator();

    void setToolTip(const QString & tooltip);

    void setActive(bool active);

    bool isActive() const;

    void refreshPosition(const QPointF & center);

    // Whether the badge is shown and its disc, rim included, holds scenePos.
    bool containsScenePos(const QPointF& scenePos) const;

    // The badge's ellipse, in the decorations item's coordinates.
    QRectF rect() const;

private:
    NodeGuiDecorations* _layer;
    std::size_t _index;
};

/**
 * @brief Draws all of a node's badges as one scene item, in the order they were added. Each badge
 * keeps the look, hit area and tooltip it had as separate ellipse, text and path items.
 **/
class NodeGuiDecorations
    : public QGraphicsItem {
public:
    enum {
        Type = UserType + 2
    };

    struct Badge {
        bool active = false;
        QString toolTip;
        QRectF ellipseRect;
        QBrush ellipseBrush;
        QPen ellipsePen;
        bool hasText = false;
        QString text;
        QPointF textPos;
        QBrush textBrush;
        QRectF textRect;
        double textScale = 0.8;
        bool hasTextFont = false;
        QFont textFont;
        QPointF textAnchor;
        bool hasIcon = false;
        QPainterPath icon;
        QPen iconPen;
        QPointF iconPos;
    };

    NodeGuiDecorations(NodeGraph* graph,
                       QGraphicsItem* parent);

    virtual ~NodeGuiDecorations();

    /**
     * @brief A flat disc of the given outer diameter, coloured for state, with a dark rim and a letter.
     **/
    static Badge makePlacementBadge(const QString& letter,
                                    PlacementBadgeEnum state,
                                    const QPointF& center,
                                    double diameter);

    static void setBadgeCenter(Badge* badge, const QPointF& center);

    // The area badge paints, in the coordinates its geometry is given in.
    static QRectF badgeBounds(const Badge& badge);

    // Draws badge whether or not it is active. The letter is left out when too small to read.
    static void paintBadge(QPainter* painter, const Badge& badge, const QFont& font, int fontHeight, bool drawText);

    // The font badge letters are laid out and drawn in.
    static QFont badgeFont();

    std::size_t addBadge(const Badge& badge);

    Badge& badge(std::size_t index)
    {
        return _badges[index];
    }

    const Badge& badge(std::size_t index) const
    {
        return _badges[index];
    }

    const QFont& textFont() const
    {
        return _textFont;
    }

    // Call after changing a badge's geometry or activity.
    void badgeGeometryChanged();

    /**
     * @brief Sets this item's tooltip to that of the topmost active badge meeting pathLocal, or
     * clears it, so the scene shows what the badge's own item would have shown.
     **/
    void refreshToolTipAt(const QPainterPath& pathLocal);

    // Whether path, in local coordinates, meets a badge other than through its letter.
    bool collidesWithPathIgnoringText(const QPainterPath& path) const;

    virtual int type() const OVERRIDE FINAL
    {
        return Type;
    }

    virtual bool collidesWithPath(const QPainterPath& path, Qt::ItemSelectionMode mode = Qt::IntersectsItemShape) const OVERRIDE FINAL;
    virtual QRectF boundingRect() const OVERRIDE FINAL;
    virtual QPainterPath shape() const OVERRIDE FINAL;
    virtual void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) OVERRIDE FINAL;

private:
    NodeGraph* _graph;
    std::vector<Badge> _badges;
    QFont _textFont;
    int _textFontHeight;
    QRectF _boundingRect;
    // The areas of the active badges' ellipses, letters and icons, each as its own item had it.
    std::vector<QPainterPath> _parts;
    std::vector<QPainterPath> _partsWithoutText;
};

class NodeGuiMessageBadge
    : public QGraphicsItem {
public:
    NodeGuiMessageBadge(NodeGraph* graph,
                        QGraphicsItem* parent,
                        double diameter);

    virtual ~NodeGuiMessageBadge();

    void setSeverity(bool isError, const QColor& fill);

    void setCenter(const QPointF& center);

    virtual QRectF boundingRect() const OVERRIDE FINAL;
    virtual QPainterPath shape() const OVERRIDE FINAL;
    virtual void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) OVERRIDE FINAL;

private:
    void refreshShapes();

    NodeGraph* _graph;
    double _diameter;
    bool _isError;
    QColor _fill;
    QPointF _center;
    QPainterPath _outline;
    QPainterPath _mark;
};

/**
 * @brief The two diagonals drawn over a disabled node, as one scene item.
 **/
class NodeGuiDisabledCross
    : public QGraphicsItem {
public:
    NodeGuiDisabledCross(NodeGraph* graph,
                         QGraphicsItem* parent,
                         const QPen& pen);

    virtual ~NodeGuiDisabledCross();

    // First is drawn first, as the first of the two former line items was.
    void setLines(const QLineF& first, const QLineF& second);

    virtual bool collidesWithPath(const QPainterPath& path, Qt::ItemSelectionMode mode = Qt::IntersectsItemShape) const OVERRIDE FINAL;
    virtual QRectF boundingRect() const OVERRIDE FINAL;
    virtual QPainterPath shape() const OVERRIDE FINAL;
    virtual void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) OVERRIDE FINAL;

private:
    NodeGraph* _graph;
    QPen _pen;
    QLineF _lines[2];
    QPainterPath _parts[2];
    QRectF _boundingRect;
    QPainterPath _shape;
};

/**
 * @brief The emblem in the left end of an Anchor or Link tile: a dark disc with the kind's symbol
 * drawn over it. It takes no mouse input and has no shape, so clicks and rubber bands reach the
 * node under it.
 **/
class NodeGuiTileGlyph
    : public QGraphicsItem {
public:
    NodeGuiTileGlyph(NodeGraph* graph,
                     QGraphicsItem* parent,
                     NodeShape::GlyphEnum glyph);

    virtual ~NodeGuiTileGlyph();

    void setDisc(const QPointF& center, double radius);

    virtual QRectF boundingRect() const OVERRIDE FINAL;
    virtual QPainterPath shape() const OVERRIDE FINAL;
    virtual void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) OVERRIDE FINAL;

private:
    NodeGraph* _graph;
    NodeShape::GlyphEnum _glyph;
    QPointF _center;
    double _radius;
};

/// A richer text item which allows text alignmenent
class TextItem
    : public QGraphicsTextItem
{
    Q_OBJECT

public:

    enum
    {
        Type = UserType + 1
    };

    TextItem(QGraphicsItem* parent = 0);
    TextItem(const QString & text,
             QGraphicsItem* parent = 0);

    void setAlignment(Qt::Alignment alignment);
    virtual int type() const;

public Q_SLOTS:

    void updateGeometry(int, int, int);
    void updateGeometry();

private:
    void init();

    Qt::Alignment _alignement;
};

class NodeGui
    : public QObject
      , public QGraphicsItem
      , public NodeGuiI
      , public std::enable_shared_from_this<NodeGui>
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON
    Q_INTERFACES(QGraphicsItem)

public:

    typedef std::vector<Edge*> InputEdges;

public:
    // TODO: enable_shared_from_this
    // constructors should be privatized in any class that derives from std::enable_shared_from_this<>

    NodeGui(QGraphicsItem *parent = 0);

public:
    void initialize(NodeGraph* dag,
                    const NodePtr & internalNode);

    // Creates the panel if needed, so might be expensive.
    void ensurePanelCreated(bool minimized = false, bool hideUnmodified = false);

    // Builds a missing panel already floating, so registering it as open never evicts a docked panel.
    void ensurePanelCreatedFloating();

    // NodeGraph::schedulePanelBuild()'s build: skipped once the node is deleted or undone. The panel
    // is built hidden in one pass and docked once complete.
    void buildDeferredPanel();

    virtual void destroyGui() OVERRIDE FINAL;

    /**
     * @brief Tears down this item so that another item can draw the same node in its place: like
     * destroyGui(), but the node keeps its group's graph and its place in the clipboard, and this
     * item stops following the node and leaves the scene.
     **/
    void destroyGuiForRestyle();

    // Takes over the viewer overlay of from, the item this one replaces, which drew the same node.
    void adoptHostOverlay(NodeGui* from);

    // Deletes every link line and builds them again, so that none still ends on a replaced item.
    void rebuildLinkLines();

    ~NodeGui() OVERRIDE;

    virtual void restoreStateAfterCreation() OVERRIDE FINAL;

    NodePtr getNode() const
    {
        return _internalNode.lock();
    }

    /*Returns a pointer to the dag gui*/
    NodeGraph* getDagGui()
    {
        return _graph;
    }

    virtual bool isSelectedInParentMultiInstance(const Node* node) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isSettingsPanelVisible() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isSettingsPanelMinimized() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setPosition(double x, double y) OVERRIDE FINAL;
    virtual void getPosition(double *x, double* y) const OVERRIDE FINAL;
    virtual void getSize(double* w, double* h) const OVERRIDE FINAL;
    virtual void setSize(double w, double h) OVERRIDE FINAL;
    virtual void getColor(double* r, double *g, double* b) const OVERRIDE FINAL;
    virtual void setColor(double r, double g, double b) OVERRIDE FINAL;
    virtual void getUserColor(double* r, double* g, double* b) const OVERRIDE FINAL;

    /*Returns true if the NodeGUI contains the point (in items coordinates)*/
    virtual bool contains(const QPointF &point) const OVERRIDE FINAL;

    /*Returns true if the bounding box of the node intersects the given rectangle in scene coordinates.*/
    bool intersects(const QRectF & rect) const;

    // The node's place among the nodes of its depth, as NodeGraphStacking hands them out.
    std::uint64_t getStackingSerial() const { return _stackingSerial; }
    void setStackingSerial(std::uint64_t serial);

    /*returns a QPainterPath indicating the global shape of the node.
       This must be provided so the QGraphicsView framework recognises the
       item correctly.*/
    virtual QPainterPath shape() const OVERRIDE;

    /*Returns the bounding box of the nodeGUI, must be derived if you
       plan on changing the shape of the node.*/
    virtual QRectF boundingRect() const OVERRIDE;

    QRectF boundingRectWithEdges() const;

    /*Like boundingRect(), but grown by the user-colour border's width when that border is
       currently drawn, since the border sits outside the node's own footprint. Edges and
       hit-testing use this so they reach past the border rather than stopping at the node
       it wraps.*/
    QRectF outlineBoundingRect() const;

    /**
     * @brief The tile's look and layout, built once by buildNodeShape() when the item is
     * initialized; NodeGui draws, lays out and hit-tests the node from it. A restyle builds a new
     * item, so the shape never changes under an item.
     **/
    const NodeShape& nodeShape() const { return _shape; }

    // The body's outline for outlineBoundingRect(), in the same units.
    NodeShape::Body outlineBody() const;

    /*The message caption hangs below the body, outside boundingRect(), so that edges keep
       attaching to the body; collision, placement and selection go through these instead.*/
    QRectF withMessageCaption(const QRectF& localRect) const;
    QRectF sceneFootprint() const;
    double messageCaptionDrop() const;

    // sceneFootprint() and the name and plug-in icon, which can reach past it when drawn beside
    // the body.
    QRectF sceneFootprintWithName() const;

    QRectF nameSceneRect() const;

    bool pluginIconSceneRect(QRectF* rect) const;

    /*this function does the painting, using QPainter, you can overload it to change the aspect of
       the node.*/
    virtual void paint(QPainter* painter, const QStyleOptionGraphicsItem* options, QWidget* parent) OVERRIDE;


    /*Returns a ref to the vector of all the input arrows. This can be used
       to query the src and dst of a specific arrow.*/
    const std::vector<Edge*> & getInputsArrows() const
    {
        return _inputEdges;
    }

    Edge* getOutputArrow() const;
    Edge* getInputArrow(int inputNb) const;

    /**
     * @brief Which input edges are drawn, folding included. With @p asIfSelected, the node's
     * Hide Inputs knob is ignored so the answer holds for the moment the node gets selected.
     **/
    std::vector<bool> computeEdgesVisibility(bool asIfSelected) const;

    // Never null: every node is built with a RadialLayout.
    ConnectorLayout* getConnectorLayout() const
    {
        return _connectorLayout.get();
    }

    // Whether the node is drawn in the Classic style, the only one whose edges are not pipes.
    bool usesRadialLayout() const;

    /*Returns true if the point is included in the rectangle +10px on all edges.*/
    bool isNearby(QPointF &point);

    /*Returns a pointer to the settings panel of this node.*/
    NodeSettingsPanel* getSettingPanel() const
    {
        return _settingsPanel;
    }

    /*Returns a pointer to the layout containing settings panels.*/
    QVBoxLayout* getDockContainer() const;


    /* @brief toggles selected on/off. MT-Safe*/
    void setUserSelected(bool b);

    /* @brief Is the node selected ? MT-Safe */
    bool getIsSelected() const;

    /**
     * @brief Outlines the node in the colour of each other live session user selecting it, one
     * ring outside the other, with their names above it.
     **/
    void setRemoteUsers(const LiveSessionUserMarks& users);

    const LiveSessionUserMarks& getRemoteUsers() const
    {
        return _remoteUsers;
    }

    virtual bool isUserSelected() const OVERRIDE FINAL
    {
        return getIsSelected();
    }

    /*Returns a pointer to the first available input. Otherwise returns NULL*/
    Edge* firstAvailableEdge();

    /*find the edge connecting this as dst and the parent as src.
       Return a valid ptr to the edge if it found it, otherwise returns NULL.*/
    Edge* findConnectedEdge(NodeGui* parent);


    void markInputNull(Edge* e);

    const std::list<std::pair<KnobIWPtr, KnobGuiPtr> > & getKnobs() const;
    static const int DEFAULT_OFFSET_BETWEEN_NODES = 30;
    // Wider than the vertical gap: the pipes between port nodes run across it, and the port
    // names on facing sides need room to stay readable.
    static const int DEFAULT_OFFSET_BETWEEN_PORT_NODES = 80;

    QSize getSize() const;

    int getDefaultWidth() const;

    // The laid-out body size that resize() takes: no outline pen.
    virtual QRectF bodyRect() const;

    Edge* hasBendPointNearbyPoint(const QPointF & pt);

    void refreshPosition( double x, double y, bool skipMagnet = false, const QPointF & mouseScenePos = QPointF() );

    void changePosition(double dx, double dy);

    void removeSettingsPanel(NodeSettingsPanel* panel);

    void discardGraphPointer();
    /**
     * @brief Given the rectangle r, move the node down so it doesn't belong
     * to this rectangle and call the same function with the new bounding box of this node
     * recursively on its outputs.
     **/
    void moveBelowPositionRecursively(const QRectF & r);

    /**
     * @brief Given the rectangle r, move the node up so it doesn't belong
     * to this rectangle and call the same function with the new bounding box of this node
     * recursively on its inputs.
     **/
    void moveAbovePositionRecursively(const QRectF & r);

    /**
     * @brief Given the rectangle r, move the node right so it doesn't belong
     * to this rectangle and call the same function with the new bounding box of this node
     * recursively on its outputs.
     **/
    void moveRightOfPositionRecursively(const QRectF& r);

    /**
     * @brief Given the rectangle r, move the node left so it doesn't belong
     * to this rectangle and call the same function with the new bounding box of this node
     * recursively on its inputs.
     **/
    void moveLeftOfPositionRecursively(const QRectF& r);

    QPointF getPos_mt_safe() const;

    void setPos_mt_safe(const QPointF & pos);

    ///same as setScale() but also scales the arrows
    void setScale_natron(double scale);

    void removeHighlightOnAllEdges();

    QColor getCurrentColor() const;

    void setCurrentColor(const QColor & c);

    void setUserColor(const QColor& c);

    /**
     * @brief Removes the user colour. A Backdrop has none, its body being the colour the
     * user sets, so it is reset to Settings::getDefaultBackdropColor() instead.
     **/
    virtual void clearUserColor() OVERRIDE FINAL;

    virtual bool hasUserColor() const OVERRIDE FINAL;

    /**
     * @brief clearUserColor() as a user edit: the node then saves no user colour. Programmatic
     * colouring goes through Node instead, which already holds the value it saves.
     **/
    void clearUserColorByUser();

    /**
     * @brief resize() as a user edit: the resulting size becomes the one the node saves. Default
     * and content-driven sizing do not, so a re-saved project keeps the size it was loaded with.
     **/
    void resizeByUser(int width, int height);

    /**
     * @brief Reads the user colour flag and value under one lock. Returns false, leaving
     * color untouched, when no user colour is set.
     **/
    bool getUserColor(QColor* color) const;

    /**
     * @brief Re-applies this node's category body colour after a Preferences
     * change, leaving any user colour border untouched. No-op for a backdrop,
     * whose body colour doubles as its user colour with no way to tell the two apart.
     **/
    void refreshCategoryColor();

    void setOverlayColor(const QColor& c);
    virtual void setOverlayColor(double r, double g, double b) OVERRIDE FINAL;

    void refreshKnobsAfterTimeChange(bool onlyTimeEvaluationKnobs, SequenceTime time);

    MultiInstancePanelPtr getMultiInstancePanel() const;

    void setParentMultiInstance(const NodeGuiPtr & parent);

    NodeGuiPtr getParentMultiInstance() const
    {
        return _parentMultiInstance.lock();
    }

    TrackerPanel* getTrackerPanel() const;

    /**
     * @brief Applies the link and expression line colours and visibility: a kind of line is shown when
     * the graph's "Show Link Lines" switch is on and that kind's preference is on.
     **/
    void refreshLinkLinesAppearance();

    /**
     * @brief Serialize this node. If this is a multi-instance node, every instance will
     * be serialized, hence the list.
     **/
    void serializeInternal(std::list<Serialization::NodeSerializationPtr>& internalSerialization) const;
    void restoreInternal(const NodeGuiPtr& thisShared,
                         const std::list<Serialization::NodeSerializationPtr>& internalSerialization);

    void setOverlayLocked(bool locked);

    /**
     * @brief Shows the merge conflict badge while count, the project's unresolved merge conflicts
     * about this node, is not zero.
     **/
    void setMergeConflictCount(std::size_t count);
    bool isMergeConflictBadgeShown() const;
    bool isLinkedNodeBadgeShown() const;
    // Hides the merge conflict badge while the Gui shows a graph comparison, shows it again after.
    void refreshMergeConflictBadge();
    bool isMergeConflictBadgeAt(const QPointF& scenePos) const;

    // The marker on a node the graph comparison shows as changed, clicked to review the changes.
    void setChangeMarkerShown(bool shown);
    bool isChangeMarkerShown() const;
    bool isChangeMarkerAt(const QPointF& scenePos) const;

    virtual void refreshStateIndicator();
    virtual void exportGroupAsPythonScript() OVERRIDE FINAL;

    bool isNearbyNameFrame(const QPointF& pos) const;

    bool isNearbyResizeHandle(const QPointF& pos) const;

    int getFrameNameHeight() const;


    bool wasBeginEditCalled()
    {
        return _wasBeginEditCalled;
    }

    virtual bool getOverlayColor(double* r, double* g, double* b) const OVERRIDE FINAL;
    virtual void addDefaultInteract(const HostOverlayKnobsPtr& knobs) OVERRIDE FINAL;
    HostOverlayPtr getHostOverlay() const WARN_UNUSED_RETURN;
    virtual void drawHostOverlay(double time,
                                 const RenderScale& renderScale,
                                 ViewIdx view)  OVERRIDE FINAL;
    virtual bool onOverlayPenDownDefault(double time,
                                         const RenderScale& renderScale,
                                         ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure)  OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenDoubleClickedDefault(double time,
                                                  const RenderScale& renderScale,
                                                  ViewIdx view, const QPointF & viewportPos, const QPointF & pos)  OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenMotionDefault(double time,
                                           const RenderScale& renderScale,
                                           ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure)  OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenUpDefault(double time,
                                       const RenderScale& renderScale,
                                       ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure)  OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayKeyDownDefault(double time,
                                         const RenderScale& renderScale,
                                         ViewIdx view, Key key, KeyboardModifiers modifiers) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayKeyUpDefault(double time,
                                       const RenderScale& renderScale,
                                       ViewIdx view, Key key, KeyboardModifiers modifiers)  OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayKeyRepeatDefault(double time,
                                           const RenderScale& renderScale,
                                           ViewIdx view, Key key, KeyboardModifiers modifiers) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayFocusGainedDefault(double time,
                                             const RenderScale& renderScale,
                                             ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayFocusLostDefault(double time,
                                           const RenderScale& renderScale,
                                           ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool hasHostOverlay() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setCurrentViewportForHostOverlays(OverlaySupport* viewPort) OVERRIDE FINAL;
    virtual bool hasHostOverlayForParam(const KnobI* param) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void removePositionHostOverlay(KnobI* knob) OVERRIDE FINAL;
    virtual void setPluginIDAndVersion(const std::list<std::string>& grouping,
                                       const std::string& pluginLabel,
                                       const std::string& pluginID,
                                       const std::string& pluginDesc,
                                       const std::string& pluginIconFilePath,
                                       unsigned int version) OVERRIDE FINAL;
    virtual void onIdentityStateChanged(int inputNb) OVERRIDE FINAL;

    void copyPreviewImageBuffer(const std::vector<unsigned int>& data, int width, int height);

    void onKnobExpressionChanged(const KnobGui* knob);

    virtual void pushUndoCommand(const UndoCommandPtr& command) OVERRIDE FINAL;

    /**
     * @brief Set the cursor to be one of the default cursor.
     * @returns True if it successfully set the cursor, false otherwise.
     * Note: this can only be called during an overlay interact action.
     **/
    virtual void setCurrentCursor(CursorEnum defaultCursor) OVERRIDE FINAL;
    virtual bool setCurrentCursor(const QString& customCursorFilePath) OVERRIDE FINAL;
    virtual void showGroupKnobAsDialog(KnobGroup* group) OVERRIDE FINAL;

    /**
     * @brief The colour a node of this category gets by default: the node's own
     * category colour, or Settings::getDefaultBackdropColor() for a backdrop.
     **/
    static bool getCategoryColor(const NodePtr& internalNode, QColor* color);

    /**
     * @brief Black or white, whichever reads better as text drawn over @p background.
     **/
    static QColor contrastingLabelTextColor(const QColor& background);

    // The WCAG 2 relative luminance of @p c, read as sRGB.
    static double wcagRelativeLuminance(const QColor& c);

    /**
     * @brief The fallback badge's text for @p node: its own forced-GPU fallback text or, for a Group with none, the
     * first descendant's, prefixed with that descendant's label. Empty when nothing fell back.
     **/
    static QString forcedFallbackBadgeText(const NodePtr& node);

    /**
     * @brief Where the line from a Curve Network export to a knob of @p node starts: @p exporter or the
     * outermost of the groups enclosing it that sits in @p node's graph. Null when none does.
     **/
    static NodePtr curveExportLineSource(const NodePtr& node, const NodePtr& exporter);

    /**
     * @brief The ends of the line from a Curve Network export to a knob of @p owner, in the innermost
     * graph holding both: @p *source is @p exporter or a group enclosing it, @p *target @p owner or a
     * group enclosing it. False, leaving both alone, when the two have no graph in common.
     **/
    static bool curveExportLineEnds(const NodePtr& owner, const NodePtr& exporter, NodePtr* source, NodePtr* target);

    struct CurveExportLink {
        KnobIPtr knob; //< null for a part of an item that is not a knob, a shape's points for instance
        int dimension;
        NodePtr exporter;
        NodePtr source; //< curveExportLineEnds() source of the exporter
        NodePtr owner; //< the node whose knob or item is driven: the drawing node or, for a Group, one inside it
        std::string itemPath; //< Rectangle1 for a shape's knob, Rectangle1.points for its points, empty for the node's own knobs
    };

    /**
     * @brief The driven dimensions whose line curveExportLineEnds() ends at @p node: those of its own
     * knobs, then, for a Group, those of the nodes inside it driven from outside it, in knob order,
     * then those of items' knobs and parts.
     **/
    static std::vector<CurveExportLink> getCurveExportLinks(const NodePtr& node);

    struct CurveNetReadLink {
        KnobIPtr knob;
        int dimension;
        NodePtr curveNode; //< the curve node the expression reads through curveNet()
        NodePtr source; //< curveExportLineEnds() source of curveNode: its network, or a group enclosing that
        NodePtr owner; //< the node whose knob reads: the drawing node or, for a Group, one inside it
    };

    /**
     * @brief The dimensions whose expression reads a curve node through curveNet() and whose line
     * curveExportLineEnds() ends at @p node: those of its own knobs, then, for a Group, those of
     * the nodes inside it reading from outside it, in knob order.
     **/
    static std::vector<CurveNetReadLink> getCurveNetReadLinks(const NodePtr& node);

    struct ParallelLinkLine {
        int kind; //< LinkLineKindEnum
        bool ownedByLower; //< whether the node of the pair with the lower address draws it
    };

    /**
     * @brief The signed slot of each of the lines drawn between one pair of nodes, in line
     * spacings along the normal of the run from the lower node to the higher one. The slots are
     * centred on 0, one line alone sits at 0, and the order is by kind then owner, whatever the
     * order of @p lines.
     **/
    static std::vector<double> getParallelLinkSlots(const std::vector<ParallelLinkLine>& lines);

    /**
     * @brief One line per node, @p node and its descendants, that has a fallback text. Empty when none does.
     **/
    static QString forcedFallbackBadgeToolTip(const NodePtr& node);

    /**
     * @brief The centre of a device badge on the bottom edge of a node covering nodeRect. indexFromRight counts from
     * the badge next to the pass-through badge, which is centred on the bottom-right corner.
     **/
    static QPointF placementBadgeCenter(const QRectF& nodeRect, double diameter, int indexFromRight);

    /**
     * @brief As above for this node, in its local coordinates, in whichever style it is drawn: the first sits where
     * its fallback badge does, the others step left from it.
     **/
    QPointF placementBadgeCenter(int indexFromRight) const;

    /**
     * @brief The outer diameter of the device badges, that of the pass-through badge with its outline.
     **/
    static double placementBadgeDiameter();

    /**
     * @brief The diameter of the template display badge's disc; its rim adds the larger of 1 and a 16th of it.
     **/
    static double templateBadgeDiameter();

    /**
     * @brief Whether this node shows the badge of a node forced to the GPU that ran on the CPU.
     **/
    bool isForcedFallbackBadgeShown() const;

    /**
     * @brief The dashed outline a node whose plug-in is missing is drawn with.
     **/
    static QPen missingPluginOutline();

    /**
     * @brief Which item draws a node: a DotGui, a BackdropGui, an AnchorGui, a LinkGui, a
     * PortNodeGui, a VerticalNodeGui or a plain NodeGui.
     **/
    enum StyleEnum {
        eStyleClassic = 0,
        eStylePorts,
        eStyleVertical,
        eStyleDot,
        eStyleBackdrop,
        eStyleAnchor,
        eStyleLink
    };

    /**
     * @brief The item style node gets. Dots and Backdrops keep their own; network nodes, and a
     * shader whose plug-in is missing inside a network builder, always show their ports, and the
     * other nodes of a builder's graph stay Classic. Any other node takes the preference of its
     * family: USD 3D, geometry (native 3D) or image (every other category).
     **/
    static StyleEnum styleFor(const NodePtr& node);

    // The style of the item this is, as styleFor() names it.
    StyleEnum getStyle() const;

    // Whether the shaped node icon placement preference has changed since this item was built.
    bool isIconPlacementStale() const;

    /**
     * @brief Recomputes the data-kind colour of this node's input and output edges; @p force
     * recomputes it even when the kind itself is unchanged, e.g. after its colour preference changed.
     **/
    void refreshEdgesDataKindPen(bool force);

    // Re-reads the pipe preferences (width, disconnected arrow and output stub lengths, output
    // style) into this node's input and output edges.
    void refreshEdgesPipeStyle();

    // Called when Edge::getKindColor() may have changed for one of this node's input edges or its
    // output edge.
    virtual void onEdgeKindColorChanged() { }

    /**
     * @brief Sets the connector, an input number or -1 for the output, whose pipe a gesture
     * carries. Its edge stays drawn, even unconnected in a layout without dangling edges, until
     * another connector or none is set, when it goes back to its usual visibility.
     **/
    void setCarriedConnector(const std::optional<int>& inputNb);

    bool isConnectorCarried(int inputNb) const
    {
        return _carriedConnector == inputNb;
    }

    // Runs the refreshes, NodeGraph::DeferredRefreshEnum flags, this node left to a node refresh
    // batch.
    void runDeferredRefreshes(int refreshes);

protected:

    virtual int getBaseDepth() const { return 20; }

    virtual bool canResize() { return true; }

    NodeGuiTileGlyph* getTileGlyphItem() const { return _tileGlyph; }

    bool hasFramedName() const;

    bool placesNameBesideBody() const;

    NodeGraphTextItem* getNameItem() const { return _nameItem; }

    // Null when the node shows no plug-in icon.
    NodeGraphPixmapItem* getPluginIconItem() const { return _pluginIcon; }

    // The Merge operator icon, hidden on other nodes.
    QGraphicsPixmapItem* getPresetIconItem() const { return _presetIcon; }

    enum NodeBadgeEnum {
        eNodeBadgeMessage = 0,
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

    static double badgeDiameter(NodeBadgeEnum badge);

    // Between packed badges, and between them and what sits beside them on the body.
    static constexpr double kPackedBadgeGap = 2.;

    // The order packed badges are placed in, nearest the body first.
    static constexpr NodeBadgeEnum kPackedBadgeOrder[] = {
        eNodeBadgeMessage,
        eNodeBadgeTemplate,
        eNodeBadgeAnchorTarget,
        eNodeBadgeLinkedNode,
        eNodeBadgeExpression,
        eNodeBadgePassThrough,
        eNodeBadgeAvailableViews,
        eNodeBadgeStreamIssues,
        eNodeBadgeMergeConflict,
        eNodeBadgeChangeMarker,
        // Outermost, so that the overlay's device badges, stepping outwards from it, cover no other badge.
        eNodeBadgeForcedFallback,
    };

    // Where badge's centre sits, in node coordinates, for a body filling bbox, as the shape's
    // badge layout places it.
    QPointF badgeCenter(NodeBadgeEnum badge, const QRectF& bbox) const;

    // Whether badge is on, also while the whole node is hidden.
    bool isBadgeShown(NodeBadgeEnum badge) const;

    // The colour the name item's text is picked to read against.
    QColor getNameBackgroundColor() const;

    /**
     * @brief Text as the node graph draws it on a node: HTML for a text item, the font it is set
     * in, and a font colour the user picked, which wins over a colour contrasting with the body.
     **/
    struct NodeLabelText {
        QString html;
        QFont font;
        bool hasUserFontColor = false;
        QColor userFontColor;
    };

    /**
     * @brief The name, then the label knob's text, then the channels summary, as the name item
     * shows them; an empty name or summary is left out.
     **/
    static NodeLabelText makeNodeLabelText(const QString& name,
                                           const QString& label,
                                           const QString& channelsExtraLabel,
                                           bool framed,
                                           bool antialias);

    // The label knob's text alone, set as the name item sets it under the name.
    NodeLabelText getUserLabelText() const;

    // Gives the lines of label text that wrap the hanging indent the name item's lines get.
    static void indentWrappedLabelLines(NodeGraphTextItem* item);

    // Called once the name item holds new text, before the node is resized to it.
    virtual void nameItemTextChanged() { }

    virtual void getInitialSize(int *w, int *h) const;

    void getSizeWithPreview(int *w, int *h) const;

    virtual void adjustSizeToContent(int *w, int *h, bool adjustToTextSize);
    virtual void resizeExtraContent(int /*w*/,
                                    int /*h*/,
                                    bool /*forceResize*/) {}

public Q_SLOTS:

    void onInputLabelChanged(int inputNb,const QString& label);

    void onInputVisibilityChanged(int inputNb);

    void onRightClickActionTriggered();

    void onRightClickMenuKnobPopulated();

    void onHideInputsKnobValueChanged(bool hidden);

    void onAvailableViewsChanged();

    void onLayerSelectionChanged();

    void onSettingsPanelClosed(bool closed);

    void onSettingsPanelMinimized();

    void onSettingsPanelMaximized();

    void onSettingsPanelColorChanged(const QColor & color);

    void togglePreview();

    void onPreviewKnobToggled();

    void refreshTemplateIndicator();

    // Shows the anchor badge while a Local Link takes its input from this node.
    void refreshAnchorTargetIndicator();

    void onDisabledKnobToggled(bool disabled);

    /**
     * @brief Only recomputes the disabled look when the Disable knob is keyed or driven by an
     * expression: either can flip the render's answer without the knob's stored value
     * changing, so scrubbing needs its own hook instead of piggy-backing on
     * disabledKnobToggled(), which only fires when that value actually changes.
     **/
    void onTimelineTimeChanged(SequenceTime time, int reason);

    // Registers the node with its graph for frame changes once its Disable knob is animated.
    void refreshFrameDependency();

    /**
     * @brief Updates the position of the items contained by the node to fit into
     * the new width and height.
     **/
    void resize(int width, int height, bool forceSize = false, bool adjustToTextSize = false);

    void refreshSize();

    /**
     * @brief resize() for a size the node's own content dictates: the top edge and the horizontal
     * centre stay put, so the node keeps lining up with its neighbours as its text grows or shrinks.
     * A node with no explicit size (Node::hasSize()) is laid out from its default size, so it
     * shrinks back when its content does; an explicitly sized node or a backdrop only grows.
     **/
    void resizeToContent(bool adjustToTextSize, bool hadContentLayout);

    /*Updates the preview image, only if the project is in auto-preview mode*/
    void updatePreviewImage(double time);

    /*Updates the preview image no matter what*/
    void forceComputePreview(double time);

    void setName(const QString & _nameItem);

    void onInternalNameChanged(const QString &);

    void onPersistentMessageChanged();

    void refreshEdges();

    /**
     * @brief Re-reads the resolved data kind of everything this node's edges are drawn from. A kind
     * resolves from the whole connected component, so an edge somewhere else in the graph can
     * retype this node and its edges without any of them being touched.
     **/
    void onDataKindChanged();

    /**
     * @brief Specific for the Viewer to  have inputs that are not used in A or B be dashed
     **/
    void refreshDashedStateOfEdges();

    void refreshKnobLinks();

    /*initialises the input edges*/
    void initializeInputs();

    void initializeKnobs();

    void activate(bool triggerRender);

    void deactivate(bool triggerRender);

    void hideGui();

    void showGui();

    /*Use NULL for src to disconnect.*/
    bool connectEdge(int edgeNumber);

    /**
     * @brief Recomputes the loop blocks once connections queued behind a render take effect.
     **/
    void onConnectionsCommitted();

    void setVisibleSettingsPanel(bool b, bool minimized = false, bool hideUnmodified = false);

    void refreshRenderingIndicator();

    // Whether the template display ring is drawn on the node.
    bool isTemplateRingShown() const;

    // Test hook: while set, refreshRenderingIndicator() lights every input edge and ignores the render state.
    void setRenderingIndicatorForced(bool forced);

    // Queues refreshRenderingIndicator() on the graph when a render starts or ends here.
    void onRenderingStateChanged();

    void beginEditKnobs();

    void centerGraphOnIt();

    /**
     * @brief Rebuilds the expression arrows, the knob link lines and the lines between Linked Nodes,
     * and the expression and Linked Node indicators. Each set of Linked Nodes and each knob link group is
     * drawn as the lines nearestMemberLines() picks, not a line per pair; each node read by expression
     * gets one arrow from this node.
     **/
    void onKnobsLinksChanged();

    /**
     * @brief Rebuilds the lines as onKnobsLinksChanged() does, once, the next time the event loop runs.
     **/
    void scheduleLinkLinesRefresh();

    void refreshOutputEdgeVisibility();

    void onStreamWarningsChanged();

    void refreshNodeText(const QString & label);

    void refreshForcedFallbackBadge();

    void scheduleForcedFallbackBadgeRefresh();

    void onSwitchInputActionTriggered();

    void onSettingsPanelClosedChanged(bool closed);

    void onParentMultiInstancePositionChanged(int x, int y);

    void refreshEdgesVisility();
    void refreshLinkOutputsVisility();

    void onPreviewImageComputed();

Q_SIGNALS:

    void colorChanged(QColor);

    void positionChanged(int x, int y);

    void settingsPanelClosed(bool b);

    void settingsPanelMinimized();

    void settingsPanelMaximized();

    void previewImageComputed();

protected:

    virtual void createGui();

    QGraphicsRectItem* getPluginIconFrame() const
    {
        return _pluginIconFrame;
    }

    // Call before the inputs are initialized, which is when a layout places them.
    void setConnectorLayout(std::unique_ptr<ConnectorLayout> layout);
    // The panel is created hidden and outside the properties bin; buildPanel() docks an open one.
    virtual NodeSettingsPanel* createPanel(QVBoxLayout* container, const NodeGuiPtr& thisAsShared);

private:
    void buildPanel(bool reselect);
    void connectSettingsPanel();
    void runPanelViewerStep();
    void setPanelViewerStepPending(bool pending, QObject* gui);
    void showViewerInterfaceIfPanelShown();

protected:
    virtual void applyBrush(const QBrush & brush);

    bool drawsUserColorAsBody() const;

    /**
     * @brief False for a subclass that draws its own selection look instead of the state
     * indicator's selected fill; selectionLookChanged() then tells it when to show it.
     **/
    virtual bool showsSelectionInStateIndicator() const { return true; }

    virtual void selectionLookChanged(bool /*selected*/) { }

    /**
     * @brief Called whenever the node's colours are refreshed, for a subclass whose label is not
     * _nameItem (e.g. DotGui, whose label sits beside the disk) to keep that label readable.
     **/
    virtual void refreshExtraLabelColor() { }

    /**
     * @brief Shows whether the node is disabled; the default draws a cross over the body.
     **/
    virtual void applyDisabledState(bool disabled);

    virtual QVariant itemChange(GraphicsItemChange change, const QVariant& value) OVERRIDE;

public:
    struct DecorationRect {
        QString name;
        bool shown = false;
        QRectF sceneRect;
    };

    /**
     * @brief The scene rects of the node's badges and of its plug-in and preset icons, shown or
     * not, named "badge:<kind>" and "icon:<kind>"; for GUI tests.
     **/
    std::vector<DecorationRect> getDecorationSceneRects() const;

    // The point size the title's first line is drawn at; -1 when the node has no name item.
    double getNameFontPointSize() const;

    // The halo drawn behind the pipes, or NULL when the node has none.
    NodeGraphRectItem* getStateIndicator() const
    {
        return _stateIndicator;
    }

    // Whether the halo is the node's sibling in the graph rather than its child.
    bool isStateIndicatorSibling() const;

private:
    void syncStateIndicatorTransform();
    void syncStateIndicatorVisibility();

    // The teardown destroyGui() and destroyGuiForRestyle() share; nodeDeleted also drops the
    // group's graph and the clipboard entry.
    void destroyGuiItems(bool nodeDeleted);

private:
    /**
     * @brief Shows the category colour, then the user colour the node holds, if any.
     **/
    void applyNodeColor();

    /**
     * @brief Shows the size, position and overlay colour the node holds, e.g. from a loaded
     * project or a paste.
     **/
    void applyNodeGeometryAndOverlayColor();

    void storeUserColorInNode(bool hasColor, const QColor& color);

    int getPluginIconWidth() const;

    double refreshPreviewAndLabelPosition(const QRectF& bbox);

    void refreshPositionEnd(double x, double y);

    // The navigator thumbnail shows node bodies, so any change to their bounds or look calls this.
    void invalidateGraphNavigator();

    void refreshAttachedEdgesAndLinks(bool refreshEdgesNow = true);

    void setNameItemHtml(const QString& label);

    void setNameItemHtmlNow(const QString& label);

    void togglePreview_internal(bool refreshPreview = true);

    void ensurePreviewCreated();

    void populateMenu();

    void refreshCurrentBrush();

    bool colorIsBody() const;

    QColor getDrawnBodyColor() const;

    bool isUserColorBorderShown() const;

    void refreshUserColorBorder();

    void refreshUserColorBorderGeometry();

    void placeTileGlyph(const QRectF& bbox);

    // The plug-in icon item, with the frame behind it when tileShape puts the icon in a column.
    void createPluginIconItems(const NodeShape& tileShape);

    // Each kind of tile returns its own shape.
    virtual NodeShape buildNodeShape() const;

    // The icon placement the preferences ask of this node's shape, none when it is not shaped.
    NodeShape::IconPlacementEnum iconPlacementFromSettings() const;

    // The shaped node icon placement preference's value, or -1 for a node that is not shaped.
    int iconPlacementPreference() const;

    // Where the icon and label of a shaped tile whose body fills bbox go.
    NodeShape::ContentLayout shapedContentLayout(const NodeShape& tileShape, const QRectF& bbox) const;

    void refreshRemoteUsersGeometry();
    void refreshMessageGeometry(const QRectF& bbox);

    // Null for the message badge, and for a badge this node cannot show.
    NodeGuiIndicator* badgeIndicator(NodeBadgeEnum badge) const;

    // Places every badge but the message one, or those shown only.
    void placeIndicators(const QRectF& bbox, bool shownOnly);

    // Shows or hides any badge but the message one.
    void setIndicatorActive(NodeBadgeEnum badge, bool active);

    // Call after a badge was shown or hidden.
    void onShownBadgesChanged();
    // Sets the node's tooltip to @p messageToolTip followed by the forced-GPU fallback lines, if any.
    void setNodeToolTip(const QString& messageToolTip);

    void refreshNameItemTextColor();

    void refreshPanelColorIndicator();

    void initializeInputsForInspector();

    // Whether the node's radial layout unfolds its inputs, as an inspector node's.
    bool unfoldsInputs() const;

    /**
     * @brief Pushes to the window's history as an entry owned by this node, whether or not its
     * settings panel exists.
     **/
    void pushToUndoHistory(QUndoCommand* command);

    /*pointer to the dag*/
    NodeGraph* _graph;

    /*pointer to the internal node*/
    NodeWPtr _internalNode;

    /*true if the node is selected by the user*/
    bool _selected;
    mutable QMutex _selectedMutex;

    bool _panelOpenedBeforeDeactivate;
    NodeGraphPixmapItem* _pluginIcon;
    QGraphicsRectItem* _pluginIconFrame;
    // Resolved when the item is built, so that its items and its shape agree until a restyle.
    NodeShape::IconPlacementEnum _iconPlacement;
    int _iconPlacementPreference;
    NodeShape _shape;
    QGraphicsPixmapItem* _presetIcon;
    NodeGraphTextItem *_nameItem;
    QGraphicsRectItem *_nameFrame;
    QGraphicsPolygonItem* _resizeHandle;

    /*A pointer to the rectangle of the node.*/
    NodeGraphRectItem* _boundingBox;

    // Sized to the node's full footprint (icon column, _boundingBox and preview) grown by the
    // border's width while it is shown, so the ring is drawn entirely outside that footprint
    // instead of eating into it, and kept above those items in z-order so it is never painted
    // over by them.
    NodeGraphRectItem* _userColorBorder;

    LiveSessionUserMarks _remoteUsers;
    std::vector<QGraphicsRectItem*> _remoteUserOutlines;
    std::vector<QGraphicsSimpleTextItem*> _remoteUserTags;

    /*A pointer to the channels pixmap displayed*/
    QGraphicsPixmapItem* _channelsPixmap;

    /*A pointer to the preview pixmap displayed for readers/*/
    QGraphicsPixmapItem* _previewPixmap;
    mutable QMutex _previewDataMutex;
    std::vector<unsigned int> _previewData;
    int _previewW, _previewH;
    NodeGuiMessageBadge* _messageBadge;
    NodeGraphRectItem* _messageBorder;
    QGraphicsSimpleTextItem* _messageCaption;
    QString _messageCaptionLine;
    NodeGuiIndicatorPtr _forcedFallbackBadge;
    QString _forcedFallbackToolTip;
    bool _forcedFallbackRefreshScheduled = false;
    // The tooltip the node's messages and stream warnings set, before the fallback lines are appended.
    QString _messageToolTip;
    // For a node above the pipes, a sibling of the node in the graph rather than a child, so that it
    // can stack under the pipes while the node's own items stack above them; the node keeps it in
    // step. A backdrop, under the pipes already, keeps it as a child.
    NodeGraphRectItem* _stateIndicator;
    bool _stateIndicatorWanted = false; //< whether the indicator is to be shown while the node is visible
    bool _stateIndicatorSelected; //< the selection refreshStateIndicator() last showed
    // Whether the node executed on each device since the refresh before the last one, as refreshRenderingIndicator()
    // took the counts.
    bool _ranOnCpu = false;
    bool _ranOnGpu = false;
    bool _renderingIndicatorForced = false;
    std::uint64_t _stackingSerial = 0;

    QGraphicsItem* edgeParent() const;

    void refreshEdgesDataKindPenNow(bool force);

    // While initialize() runs or a node refresh batch is open, the name item is laid out once, at
    // their end, from the last name and label it was given.
    bool _initializingGui = false;
    bool _nameItemHtmlDeferred = false;
    QString _deferredLabel;
    NodeGuiIndicatorPtr _streamIssuesWarning;
    NodeGuiDisabledCross* _disabledCross;
    NodeGuiTileGlyph* _tileGlyph;
    NodeGuiDecorations* _indicatorLayer;
    /*the graphical input arrows*/
    std::vector<Edge*> _inputEdges;
    Edge* _outputEdge;
    // By number rather than as an Edge*, since the input edges can be rebuilt meanwhile.
    std::optional<int> _carriedConnector;
    std::unique_ptr<ConnectorLayout> _connectorLayout;
    NodeSettingsPanel* _settingsPanel;

    ///This is valid only if the node is a multi-instance and this is the main instance.
    ///The "real" panel showed on the gui will be the _settingsPanel, but we still need to create
    ///another panel for the main-instance (hidden) knobs to function properly
    NodeSettingsPanel* _mainInstancePanel;

    //True when the settings panel has been  created
    bool _panelCreated;
    bool _floatPanelOnBuild;
    // Set from the panel's build until its viewer interface, installed after the panel's first frame, is.
    bool _panelViewerStepPending = false;
    // Where the pending step is published for GUI test scripts, and under which node name.
    QPointer<QObject> _panelViewerPendingGui;
    QString _panelViewerPendingName;
    mutable QMutex _currentColorMutex; //< protects _currentColor, _hasUserColor and _userColor
    QColor _currentColor; //< accessed by the serialization thread
    bool _hasUserColor;
    QColor _userColor;
    bool _nameItemHasUserFontColor; //< the label has a font colour the user picked, which wins over body contrast
    // The inputs setNameItemHtml() last laid the name item out from.
    struct NameItemInputs {
        QString name, label, channelsExtraLabel;
        bool framed;
        bool antialias;
        QFont applicationFont;
        QColor userFontColor;

        bool operator==(const NameItemInputs& o) const
        {
            return name == o.name && label == o.label && channelsExtraLabel == o.channelsExtraLabel && framed == o.framed && antialias == o.antialias && applicationFont == o.applicationFont;
        }
    };
    bool _nameItemInputsSet;
    NameItemInputs _nameItemInputs;
    bool _wasBeginEditCalled;
    mutable QMutex positionMutex;

    ///For each knob that has a link to another parameter, display an arrow
    struct LinkedKnob
    {
        KnobIWPtr master;
        KnobIWPtr slave;

        // Is this link valid (counter for all dimensions)
        int linkInValid;

        // The dimensions of the slave linked to the master
        std::set<int> dimensions;

        // The export driving the dimensions of a Curve Network line, or the curve node a curveNet()
        // read of an expression line reads; neither has a master knob.
        NodeWPtr driver;

        // CurveExportLink::itemPath of a Curve Network line.
        std::string itemPath;

        // CurveExportLink::owner of a Curve Network line, CurveNetReadLink::owner of a curveNet() read.
        NodeWPtr owner;

        LinkedKnob()
            : master()
            , slave()
            , linkInValid(false)
            , dimensions()
            , driver()
            , itemPath()
            , owner()
        {
        }
    };

    enum LinkLineKindEnum {
        // A directed arrow from a node whose knobs an expression of this node reads
        eLinkLineKindExpression = 0,

        // An undirected dashed line to a node with a knob sharing a link group with a knob of this node
        eLinkLineKindKnobLink,

        // An undirected solid line to a Linked Node of this node
        eLinkLineKindLinkedNodes,

        // A directed arrow, drawn as an expression's, from the Curve Network whose exports drive knobs of this node
        eLinkLineKindCurveExport
    };

    // Undirected lines are drawn by the node of the pair with the lower address, so each pair gets one line.
    struct LinkLine {
        NodeWPtr partner;
        LinkLineKindEnum kind;
        std::list<LinkedKnob> knobs;
        LinkArrow* arrow;

        // An expression arrow whose expressions are all invalid is hidden
        bool invalid;
    };

    typedef std::list<LinkLine> LinkLines;

    // Recounts the invalid expressions of an expression line's knobs and returns whether all are invalid.
    static bool refreshExpressionLineInvalid(LinkLine& line);

    bool isLinkLineShown(const LinkLine& line) const;

    // Spreads the shown lines between this node and partner, those of both, side by side.
    void refreshParallelLinkLines(const NodeGuiPtr& partner);

    LinkLines _linkLines;
    bool _linkLinesRefreshPending;
    NodeGuiIndicatorPtr _expressionIndicator;
    NodeGuiIndicatorPtr _linkedNodeIndicator;
    NodeGuiIndicatorPtr _templateIndicator;
    NodeGuiIndicatorPtr _anchorTargetIndicator;
    QPoint _magnecEnabled; //<enabled in X or/and Y
    QPointF _magnecDistance; //for x and for  y
    QPoint _updateDistanceSinceLastMagnec; //for x and for y
    QPointF _distanceSinceLastMagnec; //for x and for y
    QPointF _magnecStartingPos; //for x and for y
    QString _nodeLabel;
    QString _channelsExtraLabel;
    NodeGuiWPtr _parentMultiInstance;

    ///For the serialization thread
    mutable QMutex _mtSafeSizeMutex;
    int _mtSafeWidth, _mtSafeHeight;
    HostOverlayPtr _hostOverlay;
    bool _overlayLocked;
    NodeGuiIndicatorPtr _availableViewsIndicator;
    NodeGuiIndicatorPtr _passThroughIndicator;
    NodeGuiIndicatorPtr _mergeConflictIndicator;
    std::size_t _mergeConflictCount;
    NodeGuiIndicatorPtr _changeMarkerIndicator;
    NodeWPtr _identityInput;
    bool identityStateSet;
    NATRON_PYTHON_NAMESPACE::PyModalDialog* _activeNodeCustomModalDialog;
};

NATRON_NAMESPACE_EXIT

#endif // Natron_Gui_NodeGui_h
