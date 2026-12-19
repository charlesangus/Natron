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

#include "PhotoLibraryTileDelegate.h"

#include <cmath>

#include <QtGui/QColor>
#include <QtGui/QFontMetrics>
#include <QtGui/QPainter>
#include <QtGui/QPixmap>
#include <QtGui/QPolygonF>

#include "Engine/Photo/PhotoMetadata.h"
#include "Gui/PhotoLibraryModel.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr int kMargin = 6;
constexpr int kFooterHeight = 34;
} // namespace

QColor
PhotoLibraryTileDelegate::labelColor(int label)
{
    switch (static_cast<PhotoColorLabel>(label)) {
    case PhotoColorLabel::eRed:
        return QColor(220, 60, 60);
    case PhotoColorLabel::eYellow:
        return QColor(230, 200, 50);
    case PhotoColorLabel::eGreen:
        return QColor(70, 190, 90);
    case PhotoColorLabel::eBlue:
        return QColor(70, 120, 230);
    case PhotoColorLabel::ePurple:
        return QColor(160, 90, 210);
    case PhotoColorLabel::eNone:
        break;
    }

    return QColor();
}

namespace {

QPolygonF
star(const QPointF& centre, qreal radius)
{
    QPolygonF polygon;
    for (int i = 0; i < 10; ++i) {
        const qreal angle = (-90. + 36. * i) * 3.14159265358979 / 180.;
        const qreal r = (i % 2 == 0) ? radius : radius * 0.45;
        polygon << QPointF(centre.x() + r * std::cos(angle), centre.y() + r * std::sin(angle));
    }

    return polygon;
}

void
drawBadge(QPainter* painter, const QRectF& rect, const QColor& fill, const QString& text)
{
    painter->setPen(Qt::NoPen);
    painter->setBrush(fill);
    painter->drawRoundedRect(rect, rect.height() / 2., rect.height() / 2.);
    painter->setPen(Qt::white);
    painter->drawText(rect, Qt::AlignCenter, text);
}
} // namespace

PhotoLibraryTileDelegate::PhotoLibraryTileDelegate(QObject* parent)
    : QStyledItemDelegate(parent)
{
}

QRectF
PhotoLibraryTileDelegate::takeBadgeRect(const QRect& itemRect) const
{
    const QRectF tile = QRectF(itemRect).adjusted(kMargin / 2, kMargin / 2, -kMargin / 2, -kMargin / 2);
    const QRectF square(tile.left() + 3, tile.top() + 3, tile.width() - 6, tile.width() - 6);
    return QRectF(square.right() - 3 - 24, square.top() + 3, 24, 16);
}

QSize
PhotoLibraryTileDelegate::sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const
{
    return QSize(_tileSize + 2 * kMargin, _tileSize + kFooterHeight + 2 * kMargin);
}

void
PhotoLibraryTileDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

    const bool selected = option.state & QStyle::State_Selected;
    const bool missing = index.data(PhotoLibraryModel::MissingRole).toBool();
    const bool isTake = index.data(PhotoLibraryModel::TakeIdRole).toLongLong() >= 0;

    const QRectF tile = QRectF(option.rect).adjusted(kMargin / 2, kMargin / 2, -kMargin / 2, -kMargin / 2);
    painter->setPen(Qt::NoPen);
    painter->setBrush(selected ? option.palette.highlight().color().darker(130) : option.palette.base().color().darker(115));
    painter->drawRoundedRect(tile, 4, 4);
    if (isTake) {
        painter->setBrush(QColor(90, 160, 220));
        painter->drawRect(QRectF(tile.left(), tile.top() + 4, 3, tile.height() - 8));
    }

    const QRectF square(tile.left() + 3, tile.top() + 3, tile.width() - 6, tile.width() - 6);
    const QPixmap pixmap = index.data(PhotoLibraryModel::ThumbnailRole).value<QPixmap>();
    if (!pixmap.isNull()) {
        QSizeF size = pixmap.size();
        size.scale(square.size(), Qt::KeepAspectRatio);
        const QRectF target(square.left() + (square.width() - size.width()) / 2., square.top() + (square.height() - size.height()) / 2., size.width(), size.height());
        painter->setOpacity(missing ? 0.3 : 1.);
        painter->drawPixmap(target, pixmap, QRectF(pixmap.rect()));
        painter->setOpacity(1.);
    }
    if (missing) {
        painter->setPen(QColor(235, 235, 235));
        painter->drawText(square, Qt::AlignCenter, QObject::tr("Missing"));
    }

    const QString name = isTake ? index.data(PhotoLibraryModel::TakeNameRole).toString() : index.data(PhotoLibraryModel::FileNameRole).toString();
    const QRectF footer(tile.left() + 4, square.bottom() + 2, tile.width() - 8, tile.bottom() - square.bottom() - 4);
    painter->setPen(missing ? QColor(140, 140, 140) : option.palette.text().color());
    const QFontMetrics metrics(painter->font());
    painter->drawText(QRectF(footer.left(), footer.top(), footer.width(), footer.height() / 2.), Qt::AlignLeft | Qt::AlignVCenter,
                      metrics.elidedText(isTake && name.isEmpty() ? QObject::tr("main") : name, Qt::ElideMiddle, static_cast<int>(footer.width())));

    const int rating = index.data(PhotoLibraryModel::RatingRole).toInt();
    const qreal radius = 5.;
    const qreal starY = footer.bottom() - radius - 1.;
    painter->setPen(Qt::NoPen);
    for (int i = 0; i < 5; ++i) {
        painter->setBrush(i < rating ? QColor(240, 190, 40) : QColor(110, 110, 110, 160));
        painter->drawPolygon(star(QPointF(footer.left() + radius + i * (2 * radius + 1.), starY), radius));
    }

    const QColor label = labelColor(index.data(PhotoLibraryModel::LabelRole).toInt());
    if (label.isValid()) {
        painter->setBrush(label);
        painter->drawRoundedRect(QRectF(footer.right() - 18, starY - 5, 18, 10), 3, 3);
    }

    const int pick = index.data(PhotoLibraryModel::PickRole).toInt();
    const QPointF flag(square.left() + 4, square.top() + 4);
    if (pick > 0) {
        painter->setBrush(QColor(70, 190, 90));
        painter->drawRect(QRectF(flag.x(), flag.y(), 2, 16));
        painter->drawPolygon(QPolygonF({ QPointF(flag.x() + 2, flag.y()), QPointF(flag.x() + 14, flag.y() + 4), QPointF(flag.x() + 2, flag.y() + 8) }));
    } else if (pick < 0) {
        QPen pen(QColor(220, 60, 60), 3);
        pen.setCapStyle(Qt::RoundCap);
        painter->setPen(pen);
        painter->drawLine(QPointF(flag.x() + 2, flag.y() + 2), QPointF(flag.x() + 12, flag.y() + 12));
        painter->drawLine(QPointF(flag.x() + 12, flag.y() + 2), QPointF(flag.x() + 2, flag.y() + 12));
        painter->setPen(Qt::NoPen);
    }

    qreal badgeRight = square.right() - 3;
    const int takeCount = index.data(PhotoLibraryModel::TakeCountRole).toInt();
    if (!isTake && takeCount > 0) {
        drawBadge(painter, takeBadgeRect(option.rect), QColor(60, 110, 180), QString::number(takeCount));
        badgeRight -= 28;
    }
    if (index.data(PhotoLibraryModel::SidecarNewerRole).toBool()) {
        drawBadge(painter, QRectF(badgeRight - 16, square.top() + 3, 16, 16), QColor(230, 140, 30), QStringLiteral("!"));
    }
    if (!index.data(PhotoLibraryModel::ThumbnailErrorRole).toString().isEmpty()) {
        drawBadge(painter, QRectF(square.left() + 3, square.bottom() - 19, 16, 16), QColor(200, 50, 50), QStringLiteral("!"));
    }

    painter->restore();
}

NATRON_NAMESPACE_EXIT
