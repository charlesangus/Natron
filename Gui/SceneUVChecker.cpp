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

#include "SceneUVChecker.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <system_error>

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QString>
#include <QtGui/QColor>
#include <QtGui/QFont>
#include <QtGui/QFontMetricsF>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QPen>

#include "Engine/StandardPaths.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kCells = 10;
// Storm's UDIM range: 1001 to 1100.
const int kUDIMColumns = 10;
const int kUDIMRows = 10;

// The file names carry this, so that a change to how a tile is drawn is never hidden by a
// tile drawn the old way and left in the cache.
const char* const kCheckerFolder = "NatronUVChecker-3";

// Mid-grey dark cells rather than near black, and pale light ones, keep the grid calm under the
// geometry while the labels, both a clear step from the cell they sit on, stay readable.
const QColor kDarkCell(122, 122, 128);
const QColor kLightLabel(198, 198, 202);
const QColor kDarkLabel(64, 64, 70);
const QColor kCentreLine(196, 170, 108);
const QColor kMarker(184, 82, 74);
const QColor kArrow(52, 52, 58);
const QColor kHalo(222, 222, 222);

void
drawHaloText(QPainter& p,
             const QRectF& box,
             const QString& text,
             const QColor& colour)
{
    const QFontMetricsF metrics(p.font());
    const QPointF at(box.left(), box.center().y() + (metrics.ascent() - metrics.descent()) * 0.5);
    QPainterPath path;
    path.addText(at, p.font(), text);
    p.strokePath(path, QPen(kHalo, std::max(1., p.font().pixelSize() * 0.18), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.fillPath(path, colour);
}

void
drawArrow(QPainter& p,
          const QPointF& from,
          const QPointF& to,
          double width,
          double head)
{
    const QLineF line(from, to);
    const QLineF unit = line.unitVector();
    const QPointF d = unit.p2() - unit.p1();
    const QPointF n(-d.y(), d.x());
    const QPointF base = to - d * head;
    QPainterPath tip;
    tip.moveTo(to);
    tip.lineTo(base + n * head * 0.55);
    tip.lineTo(base - n * head * 0.55);
    tip.closeSubpath();
    // A light halo under the dark arrow, so that it reads over light and dark cells alike.
    for (int pass = 0; pass < 2; ++pass) {
        const QColor colour = pass ? kArrow : kHalo;
        const double grow = pass ? 0. : width * 0.9 + 2.;
        p.setPen(QPen(colour, width + grow, Qt::SolidLine, Qt::FlatCap, Qt::MiterJoin));
        p.drawLine(from, base);
        p.setPen(QPen(colour, grow, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(colour);
        p.drawPath(tip);
    }
    p.setBrush(Qt::NoBrush);
}

std::string
checkerDirectory()
{
    QString directory = StandardPaths::writableLocation(StandardPaths::eStandardLocationCache);
    if (directory.isEmpty() || !QDir().mkpath(directory)) {
        directory = QDir::tempPath();
    }
    const QString folder = QDir(directory).absoluteFilePath(QString::fromUtf8(kCheckerFolder));
    if (!QDir().mkpath(folder)) {
        return std::string();
    }

    return QDir::cleanPath(folder).toStdString();
}
} // anonymous namespace

std::vector<int>
sceneUVCheckerTiles(const std::vector<GeoUDIMSpan>& spans)
{
    std::vector<int> tiles;
    for (const GeoUDIMSpan& span : spans) {
        if ((span.uTile < 0) || (span.uTile >= kUDIMColumns)) {
            continue;
        }
        for (int v = std::max(span.vFirst, 0); v <= std::min(span.vLast, kUDIMRows - 1); ++v) {
            tiles.push_back(int(geoUDIMTileNumber(span.uTile, v)));
        }
    }
    std::sort(tiles.begin(), tiles.end());
    tiles.erase(std::unique(tiles.begin(), tiles.end()), tiles.end());

    return tiles;
}

QImage
sceneUVCheckerImage(int tile,
                    int size)
{
    QImage image(size, size, QImage::Format_RGB32);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);
    const int index = std::max(0, tile - 1001);
    const double cell = double(size) / kCells;
    // Hues a golden-angle step apart, so that neighbouring tiles never look alike.
    const QColor light = QColor::fromHsv(int(std::uint32_t(index) * 137u % 360u), 42, 216);
    const QColor& dark = kDarkCell;
    QFont font;
    font.setBold(true);
    font.setPixelSize(std::max(1, int(cell * 0.2)));
    p.setFont(font);
    for (int row = 0; row < kCells; ++row) {
        for (int column = 0; column < kCells; ++column) {
            const QRectF box(column * cell, row * cell, cell, cell);
            const bool isLight = ((row + column) % 2) == 0;
            p.fillRect(box, isLight ? light : dark);
            p.setPen(isLight ? kDarkLabel : kLightLabel);
            const QString label = QString(QChar(char16_t(u'A' + column))) + QString::number(kCells - row);
            p.drawText(box.adjusted(cell * 0.08, cell * 0.06, 0., 0.), Qt::AlignLeft | Qt::AlignTop, label);
        }
    }
    const double centreWidth = std::max(2., size / 170.);
    p.setPen(QPen(kCentreLine, centreWidth));
    p.drawLine(QPointF(size * 0.5, 0.), QPointF(size * 0.5, size));
    p.drawLine(QPointF(0., size * 0.5), QPointF(size, size * 0.5));

    const double markerLength = size * 0.09;
    const double markerWidth = std::max(3., size / 80.);
    p.setPen(QPen(kMarker, markerWidth, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
    const double m = markerWidth * 0.5;
    const QPointF corners[4] = { QPointF(m, m), QPointF(size - m, m), QPointF(size - m, size - m), QPointF(m, size - m) };
    const QPointF directions[4] = { QPointF(1., 1.), QPointF(-1., 1.), QPointF(-1., -1.), QPointF(1., -1.) };
    for (int c = 0; c < 4; ++c) {
        const QPointF& at = corners[c];
        p.drawLine(at, at + QPointF(directions[c].x() * markerLength, 0.));
        p.drawLine(at, at + QPointF(0., directions[c].y() * markerLength));
    }

    const QPointF origin(size * 0.13, size * 0.87);
    drawArrow(p, origin, QPointF(origin.x(), size * 0.6), std::max(4., size / 60.), size * 0.05);
    drawArrow(p, origin, QPointF(size * 0.4, origin.y()), std::max(1.5, size / 250.), size * 0.035);
    QFont axis = font;
    axis.setPixelSize(std::max(1, int(size * 0.035)));
    p.setFont(axis);
    drawHaloText(p, QRectF(origin.x() + size * 0.02, size * 0.58, size * 0.1, size * 0.05), QString::fromUtf8("+V"), kArrow);
    drawHaloText(p, QRectF(size * 0.4, origin.y() - size * 0.06, size * 0.1, size * 0.05), QString::fromUtf8("+U"), kArrow);

    QFont big = font;
    big.setPixelSize(std::max(1, int(size * 0.14)));
    p.setFont(big);
    const QString number = QString::number(tile);
    const QRectF numberBox(size * 0.28, size * 0.39, size * 0.44, size * 0.22);
    p.fillRect(numberBox, QColor(40, 40, 46, 176));
    p.setPen(QColor(238, 238, 238));
    p.drawText(numberBox, Qt::AlignCenter, number);
    p.end();

    return image;
}

SceneUVCheckerImages
sceneUVWriteChecker(const std::vector<int>& tiles)
{
    SceneUVCheckerImages out;
    out.tiles = tiles;
    if (tiles.empty()) {
        return out;
    }
    const std::string folder = checkerDirectory();
    std::uint64_t key = 1469598103934665603ull;
    for (int tile : tiles) {
        key = (key ^ std::uint64_t(tile)) * 1099511628211ull;
    }
    char name[32];
    std::snprintf(name, sizeof(name), "set-%016llx", (unsigned long long)key);
    static std::atomic<unsigned long long> writes(0);
    bool linked = !folder.empty();
    for (int tile : tiles) {
        if (!linked) {
            break;
        }
        const std::string tilePath = folder + "/tile." + std::to_string(tile) + ".png";
        std::error_code error;
        if (!std::filesystem::exists(tilePath, error)) {
            // Written under a name of this write's own and renamed over, so that no other job, in
            // this process or another, writes the same file or sees half of the tile.
            const std::string partial = tilePath + "." + std::to_string(QCoreApplication::applicationPid()) + "-" + std::to_string(++writes) + ".png";
            if (!sceneUVCheckerImage(tile, kSceneUVCheckerSize).save(QString::fromStdString(partial), "PNG")
                || (std::rename(partial.c_str(), tilePath.c_str()) != 0)) {
                std::remove(partial.c_str());
            }
        }
        const std::filesystem::path target(folder + "/" + name + "." + std::to_string(tile) + ".png");
        error.clear();
        if (std::filesystem::exists(target, error)) {
            continue;
        }
        std::filesystem::create_hard_link(tilePath, target, error);
        if (error) {
            error.clear();
            // Another job naming the same set can make the link between the check and this one.
            if (!std::filesystem::copy_file(tilePath, target, error) && !std::filesystem::exists(target, error)) {
                linked = false;
            }
        }
    }
    if (linked) {
        out.texture = folder + "/" + name + ".<UDIM>.png";
    }

    return out;
}

NATRON_NAMESPACE_EXIT
