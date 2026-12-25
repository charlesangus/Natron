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

#ifndef Gui_EditModeGearIndicator_h
#define Gui_EditModeGearIndicator_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QRectF>
#include <QRegion>
#include <QString>
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

class QColor;
class QFont;
class QPaintEvent;
class QPainter;

NATRON_NAMESPACE_ENTER

/**
 * @brief Drawing helpers the gear bar, gear arc and ruler share: a DPI-scaled length (as-is
 * without an app), a colour with another alpha, the dim glyph colour, and a font at a
 * DPI-scaled pixel size.
 **/
double editModeDpi(double v);
QColor editModeWithAlpha(const QColor& c, int alpha);
QColor editModeDimColour();
QFont editModePixelFont(const QFont& base, double px, bool bold = false);

/**
 * @brief The caption of gear index (editModeGearValue()): ×0.01, ×0.1, ×1 or ×4.
 **/
QString editModeGearCaption(int index);

/**
 * @brief The straight four-segment gear bar under a ruler, finest gear on the left, the held
 * gear lit in the accent colour. Captions sit under the segments unless hidden (Expert).
 * Sizes are DPI-scaled.
 **/
double editModeGearBarHeight(bool compact, bool captions);
QRectF editModeGearBarSegmentRect(const QRectF& bar, int index, bool compact);
void paintEditModeGearBar(QPainter& p, const QFont& base, const QRectF& bar, double gear, bool compact, bool captions);
QRegion editModeGearBarRegion(const QFont& base, const QRectF& bar, bool compact, bool captions);

/**
 * @brief The gear feedback round a disc graphic: a four-segment arc under the ring, finest gear
 * on the left, the held gear lit and captioned in the accent colour; the captions hide at the
 * Expert level and the segments stay. It is an overlay laid over the disc by the reveal, so the
 * panel's own colour wheel never draws it.
 **/
class EditModeGearArcWidget
    : public QWidget {
public:
    explicit EditModeGearArcWidget(QWidget* parent = nullptr);
    virtual ~EditModeGearArcWidget() OVERRIDE;

    /**
     * @brief How far the arc and its captions reach past the ring's outer radius, DPI-scaled.
     * The arc lies under the disc's centre, so the widget spans the disc's lower half: its top
     * edge runs through the centre, it is 2 * (ringRadius + reach()) wide and half as tall.
     **/
    static int reach(bool captions);

    void setRingRadius(double radius);
    void setGear(double gear);
    void setCaptionsShown(bool shown);

    double getGear() const
    {
        return _gear;
    }

    bool captionsShown() const
    {
        return _captions;
    }

    // The index of the lit segment, from editModeGearIndex().
    int getLitSegment() const;

    /**
     * @brief The lowest painted point below the disc's centre, DPI-scaled.
     **/
    double extentBelowCentre() const;

    /**
     * @brief What the widget paints, in its own coordinates, for the reveal's mask.
     **/
    QRegion paintedRegion() const;

protected:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE FINAL;

private:
    double _ringRadius;
    double _gear;
    bool _captions;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_EditModeGearIndicator_h
