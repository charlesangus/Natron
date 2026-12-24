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

#ifndef Gui_EditModeRulerWidget_h
#define Gui_EditModeRulerWidget_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QRect>
#include <QRegion>
#include <QSize>
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EditModeKind.h"
#include "Engine/EditModeRuler.h"
#include "Engine/EditModeStroke.h"

class QPaintEvent;

NATRON_NAMESPACE_ENTER

/**
 * @brief The reveal's graphic for a one-value knob (size, scale, rotate and plain numbers): a
 * tape of ticks and numbers sliding under a fixed needle, one tape pixel per pointer pixel at
 * the held gear (EditModeRuler), with the start value's mark and a band from it to the needle
 * during a stroke, the rotate direction cues, and the four-segment gear bar under the tape.
 * compact is the small widget-cursor size. Expert hides the cues and the gear captions.
 **/
class EditModeRulerWidget
    : public QWidget {
public:
    explicit EditModeRulerWidget(QWidget* parent = nullptr);
    virtual ~EditModeRulerWidget() OVERRIDE;

    /**
     * @brief What the ruler follows: the stroke's spec and rates, the dimension shown, the value
     * the travel is measured from (the knob's value when idle), the gear-weighted right-or-up
     * travel so far (zero when idle) and where the start mark goes. The two starts differ once a
     * stroke restarts its travel mid-way, as a lock or knob switch does, while the mark stays on
     * the value the stroke began from.
     **/
    void setSource(const EditModeValueStrokeSpec& spec, const EditModeValueRates& rates, int dimension, double start, double travel, bool strokeActive, double startMark);
    void setGear(double gear);
    void setCompact(bool compact);
    void setCaptionsShown(bool shown);

    bool isCompact() const
    {
        return _compact;
    }

    bool captionsShown() const
    {
        return _captions;
    }

    bool isStrokeActive() const
    {
        return _strokeActive;
    }

    EditModeKindEnum getKind() const
    {
        return _spec.kind;
    }

    int getDimension() const
    {
        return _dimension;
    }

    // The index of the lit gear segment, from editModeGearIndex().
    int getLitGearSegment() const;

    const EditModeRulerInput& getInput() const
    {
        return _input;
    }

    EditModeRulerLayout getLayout() const;

    /**
     * @brief The tape in widget coordinates; the needle runs down its centre.
     **/
    QRect getTapeRect() const;
    QRect getGearBarRect() const;

    /**
     * @brief What the widget paints, in its own coordinates, for the reveal's mask.
     **/
    QRegion paintedRegion() const;

    virtual QSize sizeHint() const OVERRIDE FINAL;

protected:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE FINAL;

private:
    void rebuild();

    EditModeValueStrokeSpec _spec;
    EditModeValueRates _rates;
    int _dimension;
    double _start;
    double _startMark;
    double _travel;
    double _gear;
    bool _strokeActive;
    bool _compact;
    bool _captions;
    EditModeRulerInput _input;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_EditModeRulerWidget_h
