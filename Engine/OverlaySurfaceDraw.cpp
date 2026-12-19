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

#include "OverlaySurfaceDraw.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>

#include <QThreadPool>

NATRON_NAMESPACE_ENTER

namespace OverlaySurfaceDraw {
namespace {
    typedef OverlayDrawList::Point ListPoint;
    typedef OverlayDrawList::Primitive Primitive;

    // Samples per source segment at most, so a long edge at a deep zoom stays bounded.
    const int kMaxSamplesPerSegment = 512;
    // How many times its last step a traced curve may jump before it breaks.
    const double kJumpFactor = 8.;

    double
    worldDistance(const OverlayPointMap::SurfacePoint& a,
                  const OverlayPointMap::SurfacePoint& b)
    {
        const double dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;

        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    bool
    isCurve(const Primitive& primitive)
    {
        switch (primitive.type) {
        case OverlayDrawList::ePrimitiveTypeLines:
        case OverlayDrawList::ePrimitiveTypePolyline:
        case OverlayDrawList::ePrimitiveTypePolygon:
        case OverlayDrawList::ePrimitiveTypeStroke:
            return true;
        default:
            return false;
        }
    }

    // The outlines a curve primitive draws: each a vertex sequence, the closing vertex repeated.
    std::vector<std::vector<ListPoint>>
    outlinesOf(const OverlayDrawList& list,
               const Primitive& primitive)
    {
        const std::vector<ListPoint>& points = list.points();
        std::vector<std::vector<ListPoint>> outlines;
        if (primitive.type == OverlayDrawList::ePrimitiveTypeLines) {
            for (std::size_t i = 0; (i + 1) < primitive.count; i += 2) {
                outlines.push_back({ points[primitive.first + i], points[primitive.first + i + 1] });
            }

            return outlines;
        }
        std::vector<ListPoint> outline(points.begin() + primitive.first, points.begin() + primitive.first + primitive.count);
        const bool closed = primitive.closed || (primitive.type == OverlayDrawList::ePrimitiveTypePolygon);
        if (closed && (outline.size() > 2)) {
            outline.push_back(outline.front());
        }
        outlines.push_back(outline);

        return outlines;
    }

    std::vector<ListPoint>
    sampled(const std::vector<ListPoint>& outline,
            double step)
    {
        std::vector<ListPoint> samples;
        for (std::size_t i = 0; (i + 1) < outline.size(); ++i) {
            const ListPoint& a = outline[i];
            const ListPoint& b = outline[i + 1];
            const double length = std::hypot(b.x - a.x, b.y - a.y);
            const int n = std::max(1, std::min(kMaxSamplesPerSegment, (int)std::ceil(length / step)));
            for (int k = 0; k < n; ++k) {
                const double t = (double)k / n;
                samples.push_back({ a.x + t * (b.x - a.x), a.y + t * (b.y - a.y) });
            }
        }
        if (!outline.empty()) {
            samples.push_back(outline.back());
        }

        return samples;
    }

    struct PrimitiveOf {
        std::size_t index;
        const Primitive* source;
    };

    struct OpenRun {
        WorldLine line;
        double lastStep = 0.;
    };

    // Traces samples across the surfaces into lines; false when a leg was pending.
    bool
    traceOutline(const OverlayPointMap::PreparedSurfacePath& path,
                 const PrimitiveOf& primitive,
                 const std::vector<ListPoint>& samples,
                 std::vector<WorldLine>* lines)
    {
        std::vector<OpenRun> open;
        const auto close = [lines](OpenRun& run) {
            if (run.line.points.size() >= 2) {
                lines->push_back(std::move(run.line));
            }
        };
        for (const ListPoint& sample : samples) {
            Point in;
            in.x = sample.x;
            in.y = sample.y;
            std::vector<OverlayPointMap::SurfacePoint> hits;
            const OverlayPointMap::Result result = path.mapToSurface(in, &hits);
            if (result == OverlayPointMap::ePending) {
                return false;
            }
            if (!OverlayPointMap::isUsable(result)) {
                hits.clear();
            }
            struct Link {
                double distance;
                std::size_t run;
                std::size_t hit;
            };
            std::vector<Link> links;
            for (std::size_t r = 0; r < open.size(); ++r) {
                for (std::size_t h = 0; h < hits.size(); ++h) {
                    links.push_back({ worldDistance(open[r].line.points.back(), hits[h]), r, h });
                }
            }
            std::sort(links.begin(), links.end(), [](const Link& a, const Link& b) { return a.distance < b.distance; });
            const double shortest = links.empty() ? 0. : links.front().distance;
            std::vector<bool> runTaken(open.size(), false), hitTaken(hits.size(), false);
            for (const Link& link : links) {
                if (runTaken[link.run] || hitTaken[link.hit]) {
                    continue;
                }
                OpenRun& run = open[link.run];
                const double scale = std::max(run.lastStep, shortest);
                if (link.distance > kJumpFactor * scale + std::numeric_limits<double>::epsilon()) {
                    continue;
                }
                runTaken[link.run] = true;
                hitTaken[link.hit] = true;
                run.line.points.push_back(hits[link.hit]);
                run.lastStep = link.distance;
            }
            std::vector<OpenRun> next;
            for (std::size_t r = 0; r < open.size(); ++r) {
                if (runTaken[r]) {
                    next.push_back(std::move(open[r]));
                } else {
                    close(open[r]);
                }
            }
            for (std::size_t h = 0; h < hits.size(); ++h) {
                if (!hitTaken[h]) {
                    OpenRun run;
                    run.line.primitive = primitive.index;
                    run.line.color = primitive.source->color;
                    run.line.width = primitive.source->width;
                    run.line.nearest = (h == 0) || !path.firstIsNearest();
                    run.line.points.push_back(hits[h]);
                    next.push_back(std::move(run));
                }
            }
            open.swap(next);
        }
        for (OpenRun& run : open) {
            close(run);
        }

        return true;
    }

    // The view's copy of a traced line: pieces split where visibility changes or a point has no image.
    void
    appendViewLine(const OverlayPointMap::PreparedSurfacePath& path,
                   const Primitive& source,
                   const WorldLine& line,
                   OverlayDrawList* out,
                   bool* pending)
    {
        std::vector<ListPoint> piece;
        bool pieceHidden = false;
        const auto flush = [&]() {
            if (piece.size() >= 2) {
                Primitive copy = source;
                copy.type = OverlayDrawList::ePrimitiveTypePolyline;
                copy.closed = false;
                copy.deformable = false;
                copy.arrow = OverlayDrawList::eArrowNone;
                if (pieceHidden || !line.nearest) {
                    copy.color = faintColor(copy.color);
                }
                out->addCopy(copy, piece, std::vector<ListPoint>());
            }
            piece.clear();
        };
        for (const OverlayPointMap::SurfacePoint& point : line.points) {
            OverlayPointMap::ViewPoint shown;
            const OverlayPointMap::Result result = path.viewPoint(point, &shown);
            if (result == OverlayPointMap::ePending) {
                *pending = true;
            }
            if (!OverlayPointMap::isUsable(result)) {
                flush();
                continue;
            }
            const ListPoint mapped = { shown.point.x, shown.point.y };
            if (!piece.empty() && (shown.hidden != pieceHidden)) {
                // The segment across the change goes with the piece it leaves.
                piece.push_back(mapped);
                flush();
            }
            if (piece.empty()) {
                pieceHidden = shown.hidden;
            }
            piece.push_back(mapped);
        }
        flush();
    }
    void
    mix(unsigned long long* h,
        unsigned long long v)
    {
        *h ^= v + 0x9e3779b97f4a7c15ULL + (*h << 6) + (*h >> 2);
    }

    void
    mixDouble(unsigned long long* h,
              double v)
    {
        unsigned long long bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        mix(h, bits);
    }

    // What the mapping of list reads, so that a list rebuilt the same is not mapped again.
    unsigned long long
    contentHash(const OverlayDrawList& list)
    {
        unsigned long long h = 0;
        for (const Primitive& p : list.primitives()) {
            mix(&h, (unsigned long long)p.type);
            mixDouble(&h, p.color.r);
            mixDouble(&h, p.color.g);
            mixDouble(&h, p.color.b);
            mixDouble(&h, p.color.a);
            mix(&h, p.color.nodeColor);
            mixDouble(&h, p.width);
            mix(&h, p.closed);
            mix(&h, p.count);
            mix(&h, p.glyphCount);
            mix(&h, (unsigned long long)(long long)p.handleId);
            mix(&h, (unsigned long long)p.handleShape);
            mix(&h, std::hash<std::string>()(p.text));
            mixDouble(&h, p.dashOn);
            mixDouble(&h, p.dashOff);
            mix(&h, (unsigned long long)(long long)p.layer);
            mix(&h, p.shadow);
        }
        for (const ListPoint& p : list.points()) {
            mixDouble(&h, p.x);
            mixDouble(&h, p.y);
        }
        for (const ListPoint& p : list.glyphPoints()) {
            mixDouble(&h, p.x);
            mixDouble(&h, p.y);
        }

        return h;
    }
} // anonymous namespace

OverlayColor
faintColor(const OverlayColor& color)
{
    OverlayColor faint = color;

    faint.a *= kFaintAlpha;

    return faint;
}

double
stepFor(double pixelsPerUnit,
        double tolerancePx)
{
    if (!(pixelsPerUnit > 0.) || !std::isfinite(pixelsPerUnit)) {
        return 1.;
    }

    return std::pow(2., std::round(std::log2(tolerancePx / pixelsPerUnit)));
}

void
mapList(const OverlayPointMap::PreparedSurfacePath& path,
        const OverlayDrawList& list,
        double step,
        Mapped* out)
{
    *out = Mapped();
    // A fresh build id, so a renderer never takes this copy for one it uploaded before.
    out->view.clear();
    const std::vector<Primitive>& primitives = list.primitives();
    const std::vector<ListPoint>& points = list.points();
    const std::vector<ListPoint>& glyphs = list.glyphPoints();
    for (std::size_t i = 0; i < primitives.size(); ++i) {
        const Primitive& primitive = primitives[i];
        if (isCurve(primitive)) {
            const std::size_t firstLine = out->lines.size();
            for (const std::vector<ListPoint>& outline : outlinesOf(list, primitive)) {
                if (!traceOutline(path, PrimitiveOf { i, &primitive }, sampled(outline, step), &out->lines)) {
                    out->lines.resize(firstLine);
                    out->pending = true;
                    break;
                }
            }
            if (path.hasView()) {
                for (std::size_t l = firstLine; l < out->lines.size(); ++l) {
                    appendViewLine(path, primitive, out->lines[l], &out->view, &out->pending);
                }
            }
            continue;
        }
        const std::vector<ListPoint> glyph(glyphs.begin() + primitive.glyphFirst, glyphs.begin() + primitive.glyphFirst + primitive.glyphCount);
        for (std::size_t v = 0; v < primitive.count; ++v) {
            const ListPoint& source = points[primitive.first + v];
            Point in;
            in.x = source.x;
            in.y = source.y;
            std::vector<OverlayPointMap::SurfacePoint> hits;
            const OverlayPointMap::Result result = path.mapToSurface(in, &hits);
            if (result == OverlayPointMap::ePending) {
                out->pending = true;
                continue;
            }
            if (!OverlayPointMap::isUsable(result)) {
                continue;
            }
            for (std::size_t h = 0; h < hits.size(); ++h) {
                WorldAnchor anchor;
                anchor.primitive = i;
                anchor.point = hits[h];
                anchor.source = source;
                anchor.nearest = (h == 0) || !path.firstIsNearest();
                anchor.type = primitive.type;
                anchor.color = primitive.color;
                anchor.size = primitive.width;
                out->anchors.push_back(anchor);
                if (!path.hasView()) {
                    continue;
                }
                OverlayPointMap::ViewPoint shown;
                const OverlayPointMap::Result viewed = path.viewPoint(hits[h], &shown);
                if (viewed == OverlayPointMap::ePending) {
                    out->pending = true;
                }
                if (!OverlayPointMap::isUsable(viewed)) {
                    continue;
                }
                const ListPoint mapped = { shown.point.x, shown.point.y };
                Primitive copy = primitive;
                if (shown.hidden || !anchor.nearest) {
                    copy.color = faintColor(copy.color);
                }
                out->view.addCopy(copy, std::vector<ListPoint>(1, mapped), glyph);
                if (primitive.type != OverlayDrawList::ePrimitiveTypeText) {
                    out->viewAnchors.push_back(std::make_pair(mapped, source));
                }
            }
        }
    }
} // mapList

struct Mapper::State {
    std::mutex mutex;
    std::function<void()> landed;
    bool armed = true;
    bool running = false;
    MappedConstPtr result;
    // The content hash of the list result maps.
    unsigned long long resultBuild = 0;
    const void* resultPath = nullptr;
    double resultStep = 0.;
    // Keeps the path the result was keyed on alive, so its address names only it.
    OverlayPointMap::PreparedSurfacePathConstPtr heldPath;
};

Mapper::Mapper()
    : _state(std::make_shared<State>())
{
}

Mapper::~Mapper()
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    _state->armed = false;
    _state->landed = std::function<void()>();
}

void
Mapper::setLandedCallback(const std::function<void()>& callback)
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    _state->landed = callback;
}

MappedConstPtr
Mapper::update(const OverlayDrawList& source,
               const OverlayPointMap::PreparedSurfacePathConstPtr& path,
               double step)
{
    const unsigned long long build = contentHash(source);
    std::lock_guard<std::mutex> lock(_state->mutex);
    const bool current = _state->result && (_state->resultBuild == build) && (_state->resultPath == path.get()) && (_state->resultStep == step);
    _pending = !current || (_state->result && _state->result->pending);
    if (current || _state->running || !path) {
        return _state->result;
    }
    _state->running = true;
    const std::shared_ptr<const OverlayDrawList> snapshot = std::make_shared<OverlayDrawList>(source);
    const std::shared_ptr<State> state = _state;
    QThreadPool::globalInstance()->start([state, snapshot, path, step, build]() {
        std::shared_ptr<Mapped> mapped = std::make_shared<Mapped>();
        mapList(*path, *snapshot, step, mapped.get());
        std::function<void()> landed;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->running = false;
            state->result = mapped;
            state->resultBuild = build;
            state->resultPath = path.get();
            state->resultStep = step;
            state->heldPath = path;
            if (state->armed) {
                landed = state->landed;
            }
        }
        if (landed) {
            landed();
        }
    });

    return _state->result;
} // Mapper::update

MappedConstPtr
Mapper::mapped() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    return _state->result;
}

bool
Mapper::pending() const
{
    return _pending;
}

void
Mapper::invalidatePending()
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    if (_state->result && _state->result->pending) {
        _state->resultPath = nullptr;
    }
}
} // namespace OverlaySurfaceDraw

NATRON_NAMESPACE_EXIT
