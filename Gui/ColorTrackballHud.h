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

#ifndef Gui_ColorTrackballHud_h
#define Gui_ColorTrackballHud_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QRegion>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/ColorWheelMath.h"

class QEvent;
class QPaintEvent;

NATRON_NAMESPACE_ENTER

/**
 * @brief The key that selects mode: "C", "S", "T" or "V".
 **/
QString colorEditModeKeyName(ColorEditModeEnum mode);

/**
 * @brief The flags of the trackball's windows that follow or sit by the pointer: a frameless
 * tool window on top of everything that never takes focus or input.
 **/
Qt::WindowFlags colorTrackballFollowCursorWindowFlags();

/**
 * @brief What the Edit Mode's hint block shows, gathered by the controller so the
 * widget needs no reference to the knob or the node.
 **/
struct ColorTrackballHudChip {
    QString key;
    QString caption;
    bool lit = false;
    bool dimmed = false;
};

/**
 * @brief One number of the live value: name is the dimension's ("X", "R"), empty for a folded
 * knob's single number; dimmed marks a dimension the stroke's lock leaves alone.
 **/
struct ColorTrackballHudValue {
    QString name;
    QString text;
    bool dimmed = false;
};

/**
 * @brief How much of the hint block shows: Basic everything, Advanced the knob name, the keys
 * and the rate line, Expert the knob name alone with no direction pills round the graphic, or
 * the knob name and the keys where no mode graphic shows which mode is on.
 * Matches Settings::EditModeHintDisplayEnum.
 **/
enum ColorTrackballHudLevelEnum {
    eColorTrackballHudLevelBasic = 0,
    eColorTrackballHudLevelAdvanced,
    eColorTrackballHudLevelExpert
};

struct ColorTrackballHudState {
    QString knobLabel;
    ColorEditModeEnum mode = eColorEditModeC;
    double gear = 1.0;
    ColorTrackballHudLevelEnum level = eColorTrackballHudLevelBasic;
    /// While set the value's box keeps the widest size it reached, so changing digits never
    /// make it jitter.
    bool strokeActive = false;
    /// The target's live value, one entry per number shown.
    std::vector<ColorTrackballHudValue> values;
    /// "First knob." / "Last knob.", or empty.
    QString endOfListMessage;
    /// A value target's key chips, one or two rows; empty for a colour target, which keeps its
    /// own C/S/T/V legend.
    std::vector<std::vector<ColorTrackballHudChip>> chipRows;
    /// A value target's rate and direction line under the chips.
    QString rateLine;
    /// False while no disc, ruler or widget cursor is on screen to show the mode, so Expert
    /// keeps the mode keys.
    bool modeGraphicShown = true;
};

/**
 * @brief Which of the block's gear hints gear() gives for what is held: 0 for Ctrl, 1 for
 * Shift, 2 for Ctrl+Shift, -1 for none.
 **/
int colorTrackballHudLitGear(double gear);

/**
 * @brief The decimals a value shows at gear: none for an int, the knob's own at x1 and faster,
 * one more per tenfold slower gear, so the digit the drag moves is always on screen.
 **/
int colorTrackballHudValueDecimals(int knobDecimals, bool isInt, double gear);

/**
 * @brief value at decimals, with a true minus sign.
 **/
QString colorTrackballHudFormatValue(double value, int decimals);

/**
 * @brief values as one line of text, "X 640.00   Y 361.50" or "1.250" for a folded knob.
 **/
QString colorTrackballHudValueText(const std::vector<ColorTrackballHudValue>& values);

/**
 * @brief Whether a direction pill may show at level.
 **/
bool colorTrackballHudShowsPills(ColorTrackballHudLevelEnum level);

/**
 * @brief Where a window of hudSize following the pointer at cursor goes: offset below and to
 * the right of it, or on the other side of it on any axis where that would leave screen, and in
 * any case kept on screen. An empty screen leaves just the offset applied.
 **/
QPoint colorTrackballHudFollowPosition(const QPoint& cursor, const QSize& hudSize, const QRect& screen, const QPoint& offset);

/**
 * @brief The DPI-scaled offset from the pointer of the hint block shown without pills.
 **/
QPoint colorTrackballHudFollowOffset();

/**
 * @brief The rect of the screen holding globalPos, or of the primary screen where none does;
 * empty with no screen at all.
 **/
QRect colorTrackballScreenRectAt(const QPoint& globalPos);

/**
 * @brief The DPI-scaled gap the direction pills round the pointer leave from it, enough to clear
 * the crosshair cursor, and the gap between the bottom pill and the hint block under it.
 **/
int colorTrackballPointerBadgeReach();
int colorTrackballPointerBadgeBlockGap();

/**
 * @brief Where the direction pills and the hint block round the pointer go, relative to the
 * pointer at the origin. Pills are indexed right, left, top, bottom; an empty size means no pill
 * there and a null rect for it.
 **/
struct ColorTrackballPointerBadgeRects {
    QRect pills[4];
    QRect block;
    QRect bounds;
};

/**
 * @brief Lays the pills out on their side of the pointer, reach from it (the top and bottom ones
 * further out when a side pill is taller than 2 * reach, so no two touch), and the block
 * blockGap under the bottom pill and centred on the pointer's column. With every pill empty the
 * block alone sits at followOffset, where colorTrackballHudFollowPosition() puts it away from
 * the screen edges.
 **/
ColorTrackballPointerBadgeRects colorTrackballPointerBadgeLayout(int reach, const QSize pillSizes[4], const QSize& blockSize, int blockGap, const QPoint& followOffset);

/**
 * @brief Where the window holding rects, laid out round the pointer at cursor, goes. With no
 * pill the block alone is placed by colorTrackballHudFollowPosition() at its offset; otherwise
 * the group sits on the pointer and is shifted as a whole to stay on screen, as
 * colorTrackballRevealPosition() keeps the reveal on screen. An empty screen leaves the group
 * on the pointer.
 **/
QPoint colorTrackballPointerHudPosition(const QPoint& cursor, const ColorTrackballPointerBadgeRects& rects, const QRect& screen);

/**
 * @brief Fill and edge of the trackball's pills and hint block. Opaque, since nothing paints
 * behind a frameless window without a compositor.
 **/
QColor colorTrackballHudFill();
QColor colorTrackballHudEdge();

/**
 * @brief The user's selection colour, which lit keys and the Edit Mode outlines use.
 **/
QColor colorTrackballHudAccent();

/**
 * @brief A window mask covering a rounded rect, and the hint block's corner radius.
 **/
QRegion colorTrackballRoundedRegion(const QRect& rect, double radius);
double colorTrackballHudBlockRadius();

class ColorTrackballPill;
struct ColorTrackballRevealLabels;

/**
 * @brief Where four pills of sizes, indexed right, left, top and bottom, go round a centre at
 * the origin: the side ones sideReach from it and centred on its row, the top and bottom ones
 * verticalReach from it and centred on its column. An empty size gives a null rect.
 **/
void colorTrackballPlacePills(int sideReach, int verticalReach, const QSize sizes[4], QRect rects[4]);

/**
 * @brief Gives pills, indexed right, left, top and bottom, the labels' texts, showing those
 * with text and hiding the others. True when any text or visibility changed.
 **/
bool colorTrackballSetPillTexts(ColorTrackballPill* const pills[4], const ColorTrackballRevealLabels& labels);

/**
 * @brief The rounded shapes of the pills not hidden, for a window mask.
 **/
QRegion colorTrackballPillsRegion(const ColorTrackballPill* const pills[4]);

/**
 * @brief One direction label outside the trackball reveal's ring, such as "+Hue": a small
 * dark rounded pill sized to its text, which scripts read from its "trackballPillText" property.
 **/
class ColorTrackballPill
    : public QWidget {
public:
    explicit ColorTrackballPill(QWidget* parent = nullptr);
    virtual ~ColorTrackballPill() OVERRIDE;

    void setText(const QString& text);
    QString text() const { return _text; }

    virtual QSize sizeHint() const OVERRIDE FINAL;

protected:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE FINAL;

private:
    QString _text;
};

/**
 * @brief The live value in large type under the reveal's graphic, above the hint block, in the
 * block's panel style. Its object name is "ColorTrackballReadoutBox" and scripts read the value
 * from its "trackballHudValue" property. Within a stroke it never narrows.
 **/
class ColorTrackballReadoutBox
    : public QWidget {
public:
    explicit ColorTrackballReadoutBox(QWidget* parent = nullptr);
    virtual ~ColorTrackballReadoutBox() OVERRIDE;

    void setValues(const std::vector<ColorTrackballHudValue>& values, bool strokeActive);
    const std::vector<ColorTrackballHudValue>& getValues() const { return _values; }

    /**
     * @brief The narrowest the box gets, in unscaled pixels, so it reads as part of the graphic
     * above it.
     **/
    void setMinimumBoxWidth(double width);

    /**
     * @brief The numbers' pixel size, unscaled; the box's height follows it.
     **/
    void setValueFontPx(double px);

    double getValueFontPx() const
    {
        return _valueFontPx;
    }

    virtual QSize sizeHint() const OVERRIDE FINAL;

protected:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE FINAL;

private:
    std::vector<ColorTrackballHudValue> _values;
    double _minimumBoxWidth;
    double _valueFontPx;
    int _strokeWidth;
};

/**
 * @brief The Edit Mode's hint block: the knob's name, the live value when the block is the only
 * thing shown, the C, S, T and V keys with the active one filled in the selection colour (or a
 * value target's key chips and rate line), the gear hints, a line on how C works in C, the
 * accept and knob-switch keys, and the end-of-list message when set; the state's level drops
 * some of these. It sits under the reveal's disc, or in ColorTrackballPointerHud by the pointer
 * while no disc is shown.
 *
 * setState() is the only way data reaches it, which is what lets it be exercised in isolation.
 **/
class ColorTrackballHudBlock
    : public QWidget {
public:
    explicit ColorTrackballHudBlock(QWidget* parent = nullptr);
    virtual ~ColorTrackballHudBlock() OVERRIDE;

    void setState(const ColorTrackballHudState& state);
    const ColorTrackballHudState& getState() const { return _state; }

    /**
     * @brief Whether the block draws the state's value under the title; off where a
     * ColorTrackballReadoutBox shows it instead.
     **/
    void setValueLineShown(bool shown);
    bool isValueLineShown() const { return _valueLineShown; }

    /**
     * @brief The block's lines of text top to bottom, the value as by
     * colorTrackballHudValueText(), the key caps as "C S T V", or for a value target each chip
     * row as "Q X   W Y   ...".
     **/
    QStringList lines() const;

    /**
     * @brief The lit mode key, and which gear hint the held gear is (see
     * colorTrackballHudLitGear); the block draws every gear hint alike.
     **/
    ColorEditModeEnum litKey() const { return _state.mode; }
    int litGear() const;

    virtual QSize sizeHint() const OVERRIDE FINAL;

protected:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE FINAL;

private:
    // A value target's state carries chip rows; a colour target's keeps the C/S/T/V legend.
    bool isValueLayout() const;
    double chipWidth(const ColorTrackballHudChip& chip) const;
    double chipRowWidth(const std::vector<ColorTrackballHudChip>& row) const;
    bool showsValues() const;
    bool showsKeys() const;
    bool showsRate() const;
    bool showsChroma() const;
    bool showsBasicHints() const;
    void applyState();

    ColorTrackballHudState _state;
    bool _valueLineShown;
    int _strokeWidth;
};

/**
 * @brief The window that follows the pointer while Edit Mode shows no mode graphic: the
 * target's direction pills round the pointer, laid out by colorTrackballPointerBadgeLayout(),
 * with the hint block under the bottom one, or the block alone where no pill has text. Made
 * with colorTrackballFollowCursorWindowFlags(), so it never takes input or focus, and masked
 * to its pills and block. Its object name is "ColorTrackballHudWindow"; scripts read the knob
 * and mode off its ColorTrackballHudBlock child.
 **/
class ColorTrackballPointerHud
    : public QWidget {
public:
    ColorTrackballPointerHud();
    virtual ~ColorTrackballPointerHud() OVERRIDE;

    /**
     * @brief The pills' texts and the block's state together, laid out once; an empty label
     * hides its pill.
     **/
    void setContent(const ColorTrackballRevealLabels& labels, const ColorTrackballHudState& state);
    void setState(const ColorTrackballHudState& state);

    /**
     * @brief Places the group by the pointer at globalCursor, by
     * colorTrackballPointerHudPosition() on the screen holding it, and again by the same
     * pointer whenever new content changes the layout.
     **/
    void followCursorTo(const QPoint& globalCursor);

    ColorTrackballHudBlock* getHudBlock() const
    {
        return _block;
    }

    /**
     * @brief Pills indexed right, left, top, bottom, as in ColorTrackballPointerBadgeRects.
     **/
    ColorTrackballPill* getPill(int index) const;

    /**
     * @brief The latest layout, relative to the pointer at the origin.
     **/
    const ColorTrackballPointerBadgeRects& getLayout() const
    {
        return _layout;
    }

private:
    void relayout();

    ColorTrackballPill* _pills[4];
    ColorTrackballHudBlock* _block;
    ColorTrackballPointerBadgeRects _layout;
    bool _laidOut;
    QPoint _cursor;
    bool _followsCursor;
};

/**
 * @brief A WA_TransparentForMouseEvents overlay kept the same size as, and on top of, a window
 * (the application main window, or a FloatingWidget holding the properties bin or a viewer)
 * for as long as the Edit Mode is engaged, painting a 3px border in the user's
 * selection colour (Settings::getSelectionColor) so the whole window reads as "the trackball
 * mode is live" no matter where the pointer happens to be, since a stroke can start anywhere.
 *
 * An event filter installed on the window re-syncs the overlay's geometry and raises it on
 * resize, move, show and whenever the window gains a new child, since any of those can
 * otherwise leave it the wrong size or buried under a widget added after it.
 **/
class WindowHighlightFrame
    : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit WindowHighlightFrame(QWidget* window);

    virtual ~WindowHighlightFrame() OVERRIDE;

protected:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE FINAL;
    virtual bool eventFilter(QObject* watched, QEvent* event) OVERRIDE FINAL;

private:
    void syncToWindow();

    QPointer<QWidget> _window;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_ColorTrackballHud_h
