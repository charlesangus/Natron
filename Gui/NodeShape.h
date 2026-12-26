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

#ifndef Gui_NodeShape_h
#define Gui_NodeShape_h

#include "Global/Macros.h"

#include <memory>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QPainterPath>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

NATRON_NAMESPACE_ENTER

/**
 * @brief What a node graph tile looks like and how it is laid out: the outline of its body, what
 * its icon area holds, where its label goes, how its outline and user colour are drawn, and the
 * few behaviours that follow from them. NodeGui draws, lays out and hit-tests a node from its
 * shape; each kind of tile is one instance, made by one of the factories below.
 **/
class NodeShape {
public:
    enum BodyEnum {
        eBodyRect = 0,
        // Corners rounded by a fixed radius.
        eBodyRounded,
        // The short ends are half discs whatever size the body is laid out at.
        eBodyPill,
        // The ellipse filling the body's rect, a circle for a square body.
        eBodyCircle,
        // A closed outline given in the unit square and stretched to the body's rect; may be concave.
        eBodyPath,
    };

    enum IconAreaEnum {
        eIconAreaNone = 0,
        // The plug-in icon in a framed column down the body's left side.
        eIconAreaPluginColumn,
        // The plug-in icon alone in the middle of the body, which holds no label.
        eIconAreaPluginCentred,
        // The plug-in icon left of the body, over the graph's background.
        eIconAreaPluginBeside,
        // A glyph on a disc concentric with the body's rounded left end.
        eIconAreaGlyph,
    };

    enum GlyphEnum {
        eGlyphNone = 0,
        eGlyphAnchor,
        eGlyphLink,
    };

    // Where a shape whose body has no room for an icon column puts the plug-in icon.
    enum IconPlacementEnum {
        // In the middle of the body, the label beside it.
        eIconPlacementCentred = 0,
        // Beside the body on its left, the label inside.
        eIconPlacementBeside,
        // Nowhere, the label inside.
        eIconPlacementNone,
    };

    enum LabelPlacementEnum {
        eLabelInside = 0,
        // Right of the body, over the graph's background.
        eLabelBeside,
        // In a header strip across the top of the body.
        eLabelFramedHeader,
    };

    enum LabelFitEnum {
        // A long label wraps, up to the widest a node gets.
        eLabelFitWrap = 0,
        // The label stays on one line and the body widens to hold it.
        eLabelFitWiden,
        // The label neither wraps nor sizes the body.
        eLabelFitNone,
    };

    enum OutlineEnum {
        // The item's default pen.
        eOutlineDefault = 0,
        // A tint of the body's colour, so the tile carries it to its edge yet parts from the graph.
        eOutlineTint,
        eOutlineTintDotted,
    };

    enum UserColorEnum {
        // Drawn as a ring around the body, which keeps its own colour.
        eUserColorBorder = 0,
        // Painted as the body, while the body colour it replaces is kept.
        eUserColorFillsBody,
        // The colour the user sets is the body colour itself; there is nothing to keep underneath.
        eUserColorIsBodyColor,
    };

    enum BadgeLayoutEnum {
        // Each badge on its own spot of the body's edges and corners.
        eBadgesOnBodyEdges = 0,
        // The shown badges in a row outwards from the middle of the left edge.
        eBadgesPackedLeft,
    };

    /**
     * @brief The outline of a body laid out in a given rect. All but the circle and the path are
     * rounded rects, so their geometry is that of a rounded rect of cornerRadius().
     **/
    class Body {
    public:
        Body(BodyEnum kind = eBodyRect,
             double radius = 0.)
            : _kind(kind)
            , _radius(radius)
        {
        }

        /**
         * @brief A body whose outline is outline, a closed path in the unit square. Its flattened
         * outline, holdScale() and a point well inside it are worked out once here and shared
         * between copies, as they are asked for on every hit test and pipe layout.
         **/
        static Body fromOutline(const QPainterPath& outline);

        BodyEnum kind() const { return _kind; }

        // The fixed rounding of an eBodyRounded body; the others ignore it.
        double radius() const { return _radius; }

        Body scaled(double factor) const
        {
            Body result(_kind, _radius * factor);

            result._path = _path;

            return result;
        }

        // The rounding of rect's corners, clamped to what rect can hold; for a circle, half its
        // smaller side.
        double cornerRadius(const QRectF& rect) const;

        /**
         * @brief The body filling rect, or the same outline moved inwards by inset, outwards when
         * inset is negative: the line a stroke of width 2 * |inset| follows to have one edge on the
         * body's. A path body moves each edge along its normal, so the result keeps the body's
         * angles and stays the same distance from it everywhere.
         **/
        QPainterPath path(const QRectF& rect, double inset = 0.) const;

        // Whether point lies in the body filling rect, grown outwards by margin; square corners
        // stay square, and a path body grows by a round stroke.
        bool contains(const QRectF& rect, const QPointF& point, double margin = 0.) const;

        /**
         * @brief Where the segment from inside, a point in the body, to outside, one on or past
         * rect's border, leaves the body filling rect. outside itself when the segment never does.
         * A path body whose outline does not hold inside starts from a point that it does hold.
         **/
        QPointF exit(const QRectF& rect, const QPointF& inside, const QPointF& outside) const;

        /**
         * @brief Where a node's output leaves the body filling rect: the lowest point of the
         * body straight below the middle of rect.
         **/
        QPointF outputExit(const QRectF& rect) const;

        /**
         * @brief Whether the body's outline runs level through outputExit(), so that an output
         * dot centred there shows its lower half below the body. Otherwise the body narrows to
         * the exit and more of the dot shows around it.
         **/
        bool isLevelAtOutput() const;

        /**
         * @brief How many times larger than a rect centred in the body the body's rect must be for
         * the body to contain it. The corners of a rounded or pill body are not counted, so those
         * and the rect give 1.
         **/
        double holdScale() const;

        bool operator==(const Body& other) const;

        bool operator!=(const Body& other) const { return !(*this == other); }

        struct PathData;

    private:
        BodyEnum _kind;
        double _radius;
        // Only a path body has one.
        std::shared_ptr<const PathData> _path;
    };

    NodeShape();

    Body body;
    IconAreaEnum iconArea;
    GlyphEnum glyph;
    LabelPlacementEnum labelPlacement;
    LabelFitEnum labelFit;
    // How much larger than the application font the label is drawn.
    double labelFontScale;
    // Whether the script name is drawn above the label; without it only a user label shows.
    bool showsScriptName;
    OutlineEnum outline;
    UserColorEnum userColor;
    BadgeLayoutEnum badgeLayout;
    // A handle in the bottom right corner the user drags to size the body.
    bool resizeHandle;
    // Whether the node can show a preview of its output in the body.
    bool preview;
    // Whether the node's pipes take the selected colour while it is selected.
    bool selectionColorsEdges;
    /**
     * @brief Whether the body is too narrow at its sides for an icon column, so that it is sized
     * to what it holds and the plug-in icon goes where withIconPlacement() puts it.
     **/
    bool sizedToContent;

    bool hasPluginIcon() const
    {
        return (iconArea == eIconAreaPluginColumn) || (iconArea == eIconAreaPluginCentred) || (iconArea == eIconAreaPluginBeside);
    }

    bool isShaped() const
    {
        return sizedToContent && (iconArea != eIconAreaGlyph);
    }

    // This shape with its plug-in icon at placement when it isShaped() and holds its label inside.
    NodeShape withIconPlacement(IconPlacementEnum placement) const;

    struct ContentLayout {
        QRectF icon;
        QRectF label;
        QRectF preset;
    };

    /**
     * @brief The smallest body size of a shaped tile, isShaped(), that holds what goes in its
     * middle: the icon grown by margin on every side for a centred icon, the label otherwise.
     **/
    QSizeF shapedBodySize(const QSizeF& icon, const QSizeF& label, double margin) const;

    /**
     * @brief Where a shaped tile whose body fills body puts an icon, a label and a preset icon of
     * the given sizes. A centred icon and an inside label sit in the middle of the body; a label
     * beside it sits gap right of the body's rect, centred on its height. An icon beside the body
     * sits left of it below its middle, gap clear of the body and of the line through its middle,
     * where pipes into inputs on the left side run. The preset icon follows the label beside the
     * body, or the icon left of it. An empty rect for each item whose size is empty, and for the
     * icon when the shape has no plug-in icon.
     **/
    ContentLayout layOutShapedContent(const QRectF& body, const QSizeF& icon, const QSizeF& label, double gap,
                                      const QSizeF& preset = QSizeF()) const;

    bool hasGlyph() const
    {
        return (iconArea == eIconAreaGlyph) && (glyph != eGlyphNone);
    }

    /**
     * @brief The width a glyph's end of a body height tall takes from the label, and the margin
     * kept clear of the other end; both 0 without a glyph.
     **/
    void labelInsets(double height, double* lead, double* trail) const;

    // The glyph's disc for a body filling rect, concentric with its left end.
    void glyphDisc(const QRectF& rect, QPointF* center, double* radius) const;

    static NodeShape classic();
    static NodeShape diamond();
    static NodeShape dot();
    static NodeShape backdrop();
    static NodeShape vertical(double cornerRadius);
    static NodeShape ports();
    static NodeShape anchor();
    static NodeShape link(bool local);
};

NATRON_NAMESPACE_EXIT

#endif // Gui_NodeShape_h
