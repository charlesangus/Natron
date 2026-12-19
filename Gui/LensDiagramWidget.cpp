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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "LensDiagramWidget.h"

#include <algorithm>
#include <cmath>

CLANG_DIAG_OFF(uninitialized)
#include <QPainter>
#include <QPen>
CLANG_DIAG_ON(uninitialized)

NATRON_NAMESPACE_ENTER

QColor
lensDiagramRayColor()
{
    return QColor(150, 150, 150);
}

QColor
lensDiagramBlockedRayColor()
{
    return QColor(255, 0, 0);
}

namespace {

const double kPupilFill = 0.999;
const double kEdgeTolerance = 1e-9;

// The coordinate of a point along the meridian: y in the y-z plane, x in the x-z plane.
double
alongMeridian(const Optics::Vec3& v,
              Optics::Meridian meridian)
{
    return meridian == Optics::Meridian::YZ ? v.y : v.x;
}

Optics::Vec3
meridianVector(double along,
               double z,
               Optics::Meridian meridian)
{
    return meridian == Optics::Meridian::YZ ? Optics::Vec3 { 0., along, z } : Optics::Vec3 { along, 0., z };
}

// The profile of surface i across its clear aperture in the meridian plane.
std::vector<QPointF>
surfaceProfile(const Optics::TraceSystem& system,
               int i,
               double semiDiameter,
               Optics::Meridian meridian)
{
    const double vertexZ = system.prescription().layout()[i].vertexZ;
    std::vector<QPointF> points;
    const int samples = 24;
    for (int k = 0; k <= samples; ++k) {
        const double c = semiDiameter * (2. * k / samples - 1.);
        const Optics::Ray probe { meridianVector(c, vertexZ - 1000., meridian), Optics::Vec3 { 0., 0., 1. } };
        Optics::SurfaceHit hit;
        const double z = system.intersect(i, probe, &hit) ? hit.position.z : vertexZ;
        points.push_back(QPointF(z, c));
    }

    return points;
}

struct FanSetup {
    const Optics::TraceSystem* system = 0;
    const LensDiagramInputs* inputs = 0;
    double stopLimit = 0.;
    int stopIndex = -1;
    double pupilSemiDiameter = 0.;
    double entrancePupilZ = 0.;
    double cornerHeight = 0.;
    double efl = 0.;
    double stub = 1.;
};

// Where a ray entering at entry along the meridian crosses the stop, apertures ignored.
bool
stopCrossing(const FanSetup& setup,
             const Optics::Vec3& direction,
             double entry,
             double* height)
{
    const Optics::TraceSystem& system = *setup.system;
    const Optics::Meridian meridian = setup.inputs->meridian;
    const Optics::Vec3 entryXY = meridianVector(entry, 0., meridian);
    Optics::Ray ray = system.rayAtFrontSurface(entryXY.x, entryXY.y, direction);
    for (int i = 0; i <= setup.stopIndex; ++i) {
        Optics::SurfaceHit hit;
        if (!system.intersect(i, ray, &hit)) {
            return false;
        }
        ray.position = hit.position;
        if (i == setup.stopIndex) {
            *height = alongMeridian(hit.position, meridian);

            return std::isfinite(*height);
        }
        const double n1 = system.ior(i - 1, 0), n2 = system.ior(i, 0);
        if (n1 != n2 && !Optics::refract(ray.direction, hit.normal, n1 / n2, &ray.direction)) {
            return false;
        }
    }

    return false;
}

// The entry height whose real ray crosses the stop at target. The paraxial pupil misses the stop
// edge by the lens's pupil aberration, and the render keeps exactly the rays inside the real stop,
// so a fan aimed paraxially would draw its marginal rays clipped by the stop. Falls back to guess
// when the ray cannot be aimed.
double
aimAtStop(const FanSetup& setup,
          const Optics::Vec3& direction,
          double guess,
          double target)
{
    if (setup.stopIndex < 0) {
        return guess;
    }
    const double scale = std::max(1e-3, std::max(setup.stopLimit, setup.pupilSemiDiameter));
    const double step = 1e-5 * scale;
    double entry = guess;
    for (int it = 0; it < 30; ++it) {
        double h = 0., h2 = 0.;
        if (!stopCrossing(setup, direction, entry, &h) || !stopCrossing(setup, direction, entry + step, &h2)) {
            return guess;
        }
        const double error = h - target;
        if (std::abs(error) <= 1e-10 * scale) {
            return entry;
        }
        const double slope = (h2 - h) / step;
        if (!(std::abs(slope) > 1e-12)) {
            return guess;
        }
        entry -= error / slope;
        if (!std::isfinite(entry)) {
            return guess;
        }
    }
    double h = 0.;

    return stopCrossing(setup, direction, entry, &h) && std::abs(h - target) <= 1e-6 * scale ? entry : guess;
}

// The vertices of a sequential trace at the first wavelength. The tracer itself only reports where a
// ray lands, so the walk repeats its steps to find the vertices and the surface that first blocks the
// ray.
LensDiagramRay
traceFanRay(const FanSetup& setup,
            double fraction,
            double fieldHeight)
{
    const Optics::TraceSystem& system = *setup.system;
    const Optics::Meridian meridian = setup.inputs->meridian;
    const bool highlightBlocked = setup.inputs->rayStyle == LensDiagramInputs::eRayStyleBlocked;
    LensDiagramRay path;
    path.pupilFraction = fraction;

    const double angle = setup.efl > 0. ? std::atan(fieldHeight / setup.efl) : 0.;
    const double s = std::sin(angle), c = std::cos(angle);
    const Optics::Vec3 direction = meridian == Optics::Meridian::YZ ? Optics::Vec3 { 0., s, c } : Optics::Vec3 { s, 0., c };
    const double paraxialEntry = std::tan(angle) * -setup.entrancePupilZ + fraction * setup.pupilSemiDiameter;
    const double entry = setup.stopLimit > 0. ? aimAtStop(setup, direction, paraxialEntry, fraction * setup.stopLimit) : paraxialEntry;
    const Optics::Vec3 entryXY = meridianVector(entry, 0., meridian);
    Optics::Ray ray = system.rayAtFrontSurface(entryXY.x, entryXY.y, direction);
    const Optics::Ray start = ray;
    path.points.push_back(QPointF(ray.position.z, alongMeridian(ray.position, meridian)));

    const std::vector<Optics::Surface>& surfaces = system.prescription().surfaces;
    const int n = (int)surfaces.size();
    const auto stubTo = [&]() {
        if (highlightBlocked) {
            path.points.push_back(QPointF(ray.position.z + ray.direction.z * setup.stub, alongMeridian(ray.position, meridian) + alongMeridian(ray.direction, meridian) * setup.stub));
        }
    };
    for (int i = 0; i < n; ++i) {
        Optics::SurfaceHit hit;
        if (!system.intersect(i, ray, &hit)) {
            if (path.blockedFrom < 0) {
                path.blockedFrom = (int)path.points.size() - 1;
            }
            stubTo();

            return path;
        }
        ray.position = hit.position;
        path.points.push_back(QPointF(ray.position.z, alongMeridian(ray.position, meridian)));
        const double limit = i == setup.stopIndex ? setup.stopLimit : surfaces[i].semiDiameter;
        if (path.blockedFrom < 0 && limit > 0. && std::hypot(hit.position.x, hit.position.y) > limit + kEdgeTolerance) {
            path.blockedFrom = (int)path.points.size() - 1;
        }
        const double n1 = system.ior(i - 1, 0), n2 = system.ior(i, 0);
        if (n1 != n2 && !Optics::refract(ray.direction, hit.normal, n1 / n2, &ray.direction)) {
            if (path.blockedFrom < 0) {
                path.blockedFrom = (int)path.points.size() - 1;
            }
            stubTo();

            return path;
        }
    }

    const Optics::TraceResult result = system.traceSequential(start, 0, setup.inputs->pupilTerms.get(),
                                                              meridian == Optics::Meridian::XZ && setup.cornerHeight > 0. ? fieldHeight / setup.cornerHeight : 0.,
                                                              meridian == Optics::Meridian::YZ && setup.cornerHeight > 0. ? fieldHeight / setup.cornerHeight : 0.);
    if (result.valid) {
        path.points.push_back(QPointF(result.ray.position.z, alongMeridian(result.ray.position, meridian)));
    } else if (std::abs(ray.direction.z) > 1e-9) {
        const double t = (system.imagePlaneZ() - ray.position.z) / ray.direction.z;
        if (t > 0.) {
            path.points.push_back(QPointF(system.imagePlaneZ(), alongMeridian(ray.position, meridian) + alongMeridian(ray.direction, meridian) * t));
        }
    }

    return path;
}

} // namespace

LensDiagramGeometry
computeLensDiagram(const LensDiagramInputs& inputs)
{
    LensDiagramGeometry g;
    g.rayStyle = inputs.rayStyle;
    g.frontFilterZ = inputs.frontFilterZ;
    if (!inputs.system || inputs.system->prescription().surfaces.empty()) {
        return g;
    }

    Optics::TraceSystem local(*inputs.system);
    if (inputs.imagePlaneZ) {
        local.setImagePlaneZ(*inputs.imagePlaneZ);
    }
    const Optics::Prescription& lens = local.prescription();
    const Optics::Meridian meridian = inputs.meridian;
    const std::vector<Optics::SurfaceLayout> layout = lens.layout();
    const int n = (int)lens.surfaces.size();
    const int stopIndex = lens.stopIndex();

    g.minZ = 0.;
    g.imageZ = local.imagePlaneZ();
    g.maxZ = std::max(layout.back().vertexZ, g.imageZ);
    g.maxY = 0.;
    for (const Optics::Surface& s : lens.surfaces) {
        g.maxY = std::max(g.maxY, s.semiDiameter);
    }
    g.maxY = std::max(g.maxY, inputs.stopSemiDiameter);
    if (g.maxY <= 0.) {
        g.maxY = std::max(1., lens.totalTrack() / 4.);
    }

    for (int i = 0; i < n; ++i) {
        const Optics::Surface& s = lens.surfaces[i];
        if (s.type == Optics::SurfaceType::Stop) {
            const double semiDiameter = inputs.stopSemiDiameter > 0. ? inputs.stopSemiDiameter : s.semiDiameter;
            g.stops.push_back(std::make_pair(layout[i].vertexZ, semiDiameter > 0. ? semiDiameter : g.maxY));
            continue;
        }
        if (!s.isGlass() || i + 1 >= n) {
            continue;
        }
        const Optics::Surface& next = lens.surfaces[i + 1];
        const double front = s.semiDiameter > 0. ? s.semiDiameter : g.maxY;
        const double back = next.semiDiameter > 0. ? next.semiDiameter : front;
        const std::vector<QPointF> a = surfaceProfile(local, i, front, meridian);
        const std::vector<QPointF> b = surfaceProfile(local, i + 1, back, meridian);
        QPolygonF element;
        for (const QPointF& point : a) {
            element << point;
        }
        for (auto it = b.rbegin(); it != b.rend(); ++it) {
            element << *it;
        }
        g.elements.push_back(element);
        for (const QPointF& point : a) {
            g.minZ = std::min(g.minZ, point.x());
        }
    }

    Optics::ParaxialFacts facts;
    std::string error;
    double pupil = 0.;
    double entrancePupilZ = 0.;
    double efl = 0.;
    if (Optics::paraxialFacts(lens, &facts, &error, std::vector<double>(), meridian)) {
        pupil = facts.entrancePupilSemiDiameter;
        entrancePupilZ = facts.entrancePupilZ;
        efl = facts.effectiveFocalLength;
        if (inputs.stopSemiDiameter > 0. && stopIndex >= 0 && lens.surfaces[stopIndex].semiDiameter > 0.) {
            pupil *= inputs.stopSemiDiameter / lens.surfaces[stopIndex].semiDiameter;
        }
    }
    if (pupil <= 0.) {
        pupil = lens.surfaces.front().semiDiameter * 0.5;
    }
    g.minZ -= std::max(2., lens.totalTrack() * 0.15);

    std::vector<double> heights = inputs.fieldHeights;
    if (heights.empty() && inputs.rayStyle == LensDiagramInputs::eRayStyleSummary) {
        heights.push_back(0.);
    }
    double corner = inputs.cornerHeight;
    if (corner <= 0.) {
        for (double h : heights) {
            corner = std::max(corner, std::abs(h));
        }
    }
    for (double h : heights) {
        g.maxY = std::max(g.maxY, std::abs(h) * 1.05);
    }

    FanSetup setup;
    setup.system = &local;
    setup.inputs = &inputs;
    setup.stopLimit = inputs.stopSemiDiameter > 0. ? inputs.stopSemiDiameter : (stopIndex >= 0 ? lens.surfaces[stopIndex].semiDiameter : 0.);
    setup.stopIndex = stopIndex;
    setup.pupilSemiDiameter = pupil;
    setup.entrancePupilZ = entrancePupilZ;
    setup.cornerHeight = corner;
    setup.efl = efl;
    setup.stub = std::max(1., lens.totalTrack() * 0.1);

    const int count = std::max(1, inputs.raysPerFan);
    for (double h : heights) {
        for (int k = 0; k < count; ++k) {
            const double fraction = count == 1 ? 0. : (2. * k / (count - 1) - 1.) * kPupilFill;
            g.rays.push_back(traceFanRay(setup, fraction, h));
        }
    }
    g.valid = true;

    return g;
}

LensDiagramWidget::LensDiagramWidget(QWidget* parent)
    : QWidget(parent)
{
    setMinimumSize(480, 260);
}

LensDiagramWidget::~LensDiagramWidget()
{
}

void
LensDiagramWidget::setInputs(const LensDiagramInputs& inputs)
{
    setDiagram(computeLensDiagram(inputs));
}

void
LensDiagramWidget::setDiagram(const LensDiagramGeometry& geometry)
{
    _geometry = geometry;
    update();
}

void
LensDiagramWidget::clear()
{
    setDiagram(LensDiagramGeometry());
}

void
LensDiagramWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), QColor(32, 32, 32));
    const LensDiagramGeometry& g = _geometry;
    if (!g.valid) {
        return;
    }
    const double margin = 16.;
    const double w = std::max(1., width() - 2. * margin), h = std::max(1., height() - 2. * margin);
    const double spanZ = std::max(1e-6, g.maxZ - g.minZ), spanY = std::max(1e-6, 2. * g.maxY);
    const double scale = std::min(w / spanZ, h / spanY);
    const double originX = margin + (w - spanZ * scale) / 2. - g.minZ * scale;
    const double originY = height() / 2.;
    const auto map = [&](const QPointF& zy) { return QPointF(originX + zy.x() * scale, originY - zy.y() * scale); };

    p.setPen(QPen(QColor(90, 90, 90), 1., Qt::DashLine));
    p.drawLine(map(QPointF(g.minZ, 0.)), map(QPointF(g.maxZ, 0.)));
    p.drawLine(map(QPointF(g.imageZ, -g.maxY)), map(QPointF(g.imageZ, g.maxY)));

    if (g.frontFilterZ) {
        p.setPen(QPen(QColor(120, 200, 200), 1.5));
        p.drawLine(map(QPointF(*g.frontFilterZ, -g.maxY)), map(QPointF(*g.frontFilterZ, g.maxY)));
    }

    p.setPen(QPen(QColor(150, 190, 230), 1.2));
    p.setBrush(QColor(110, 150, 200, 90));
    for (const QPolygonF& element : g.elements) {
        QPolygonF mapped;
        for (const QPointF& zy : element) {
            mapped << map(zy);
        }
        p.drawPolygon(mapped);
    }

    p.setPen(QPen(QColor(230, 230, 230), 2.));
    for (const std::pair<double, double>& stop : g.stops) {
        const double bar = std::max(stop.second * 0.25, 1.);
        p.drawLine(map(QPointF(stop.first, stop.second)), map(QPointF(stop.first, stop.second + bar)));
        p.drawLine(map(QPointF(stop.first, -stop.second)), map(QPointF(stop.first, -stop.second - bar)));
    }

    p.setBrush(Qt::NoBrush);
    const bool summary = g.rayStyle == LensDiagramInputs::eRayStyleSummary;
    const double penWidth = summary ? 1. : 1.5;
    for (const LensDiagramRay& ray : g.rays) {
        QPolygonF mapped;
        for (const QPointF& zy : ray.points) {
            mapped << map(zy);
        }
        if (summary) {
            const bool marginal = std::abs(ray.pupilFraction) >= 0.999 - 1e-6;
            p.setPen(QPen(marginal ? QColor(240, 150, 60) : QColor(240, 220, 110), penWidth));
            p.drawPolyline(mapped);
            continue;
        }
        const int split = ray.blockedFrom < 0 ? (int)mapped.size() : ray.blockedFrom + 1;
        p.setPen(QPen(lensDiagramRayColor(), penWidth));
        p.drawPolyline(mapped.constData(), split);
        if (ray.blockedFrom >= 0) {
            p.setPen(QPen(lensDiagramBlockedRayColor(), penWidth));
            p.drawPolyline(mapped.constData() + ray.blockedFrom, (int)mapped.size() - ray.blockedFrom);
        }
    }
}

NATRON_NAMESPACE_EXIT
