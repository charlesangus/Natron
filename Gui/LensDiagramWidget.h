/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef Gui_LensDiagramWidget_h
#define Gui_LensDiagramWidget_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <optional>
#include <utility>
#include <vector>

CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QPointF>
#include <QPolygonF>
#include <QWidget>
CLANG_DIAG_ON(uninitialized)

#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/PupilTerms.h"
#include "Engine/Optics/Trace.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

// Colours of the traced rays; a ray is drawn in the blocked colour from the surface that blocks it on.
QColor lensDiagramRayColor();
QColor lensDiagramBlockedRayColor();

struct LensDiagramInputs {
    enum RayStyle {
        // Rays in warm colours, the pupil's edge rays highlighted, drawn whole whatever blocks them.
        eRayStyleSummary,
        // Grey rays turning red from the surface that blocks them.
        eRayStyleBlocked
    };

    std::shared_ptr<const Optics::TraceSystem> system;
    // Overrides the stop's semi-diameter, in mm, when above 0; the stop's own otherwise.
    double stopSemiDiameter = 0.;
    // Overrides the system's image plane z, in mm.
    std::optional<double> imagePlaneZ;
    // z of a front filter, drawn as a vertical line.
    std::optional<double> frontFilterZ;
    // Image-plane heights in mm along the meridian; one ray fan each, entering at the field angle
    // that lands its chief ray there. Empty draws the on-axis fan only in the summary style, and none
    // in the blocked style.
    std::vector<double> fieldHeights;
    int raysPerFan = 15;
    // Read for the landing of each ray on the image plane, with the field position in frame corners
    // taken as the field height over cornerHeight.
    std::shared_ptr<const Optics::PupilTerms> pupilTerms;
    // The image-plane height of the frame's corner in mm; the largest field height when 0.
    double cornerHeight = 0.;
    Optics::Meridian meridian = Optics::Meridian::YZ;
    RayStyle rayStyle = eRayStyleBlocked;
};

struct LensDiagramRay {
    // (z, meridian coordinate) in mm.
    std::vector<QPointF> points;
    // The index in points of the first vertex drawn in the blocked colour, or -1.
    int blockedFrom = -1;
    // Where the ray crosses the pupil, -1 to 1.
    double pupilFraction = 0.;
};

struct LensDiagramGeometry {
    bool valid = false;
    std::vector<QPolygonF> elements;
    // z and semi-diameter of each stop.
    std::vector<std::pair<double, double>> stops;
    std::vector<LensDiagramRay> rays;
    LensDiagramInputs::RayStyle rayStyle = LensDiagramInputs::eRayStyleBlocked;
    std::optional<double> frontFilterZ;
    double minZ = 0.;
    double maxZ = 1.;
    double imageZ = 1.;
    double maxY = 1.;
};

// Traces and lays out the diagram. It reads nothing but its argument, so it may run on any thread.
LensDiagramGeometry computeLensDiagram(const LensDiagramInputs& inputs);

/**
 * @brief A lens cross-section: the elements, the stop, the sensor plane, an optional front filter and
 * ray fans traced through the lens. It is fed its data and reads no knob.
 **/
class LensDiagramWidget
    : public QWidget {
public:
    explicit LensDiagramWidget(QWidget* parent = 0);
    virtual ~LensDiagramWidget() OVERRIDE;

    // Computes the diagram now.
    void setInputs(const LensDiagramInputs& inputs);
    // Shows a diagram computed elsewhere.
    void setDiagram(const LensDiagramGeometry& geometry);
    // Shows nothing but the background.
    void clear();

    const LensDiagramGeometry& diagram() const { return _geometry; }

protected:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE FINAL;

private:
    LensDiagramGeometry _geometry;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_LensDiagramWidget_h
