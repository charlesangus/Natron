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

#include "Gui/AssetGalleryDelegate.h"

#include <algorithm>
#include <cmath>

#include <QtCore/QDateTime>
#include <QtCore/QFileInfo>
#include <QtCore/QLocale>
#include <QtGui/QIcon>
#include <QtGui/QImage>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QPixmap>
#include <QtWidgets/QApplication>
#include <QtWidgets/QStyle>

#include "Engine/AssetGalleryScan.h"
#include "Gui/AssetGalleryModel.h"

NATRON_NAMESPACE_ENTER

using AssetGalleryScan::AssetKind;

namespace {

const int kMargin = 6;
const int kTextGap = 3;
const int kListRowPadding = 4;
const QColor kStarColour(242, 194, 48);

QFont
smallerFont(const QFont& font)
{
    QFont smaller = font;
    if (font.pointSizeF() > 0) {
        smaller.setPointSizeF(std::max(6., font.pointSizeF() * 0.85));
    } else if (font.pixelSize() > 0) {
        smaller.setPixelSize(std::max(8, int(font.pixelSize() * 0.85)));
    }

    return smaller;
}

QPainterPath
starPath(const QRectF& rect)
{
    QPainterPath path;
    const QPointF centre = rect.center();
    const double outer = std::min(rect.width(), rect.height()) / 2.;
    const double inner = outer * 0.45;
    for (int i = 0; i < 10; ++i) {
        const double radius = (i % 2) ? inner : outer;
        const double angle = -M_PI / 2. + i * M_PI / 5.;
        const QPointF point(centre.x() + radius * std::cos(angle), centre.y() + radius * std::sin(angle));
        if (i == 0) {
            path.moveTo(point);
        } else {
            path.lineTo(point);
        }
    }
    path.closeSubpath();

    return path;
}

void
paintStar(QPainter* painter,
          const QRect& rect,
          bool starred,
          const QPalette& palette)
{
    const QPainterPath path = starPath(QRectF(rect));
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    if (starred) {
        painter->setPen(QPen(kStarColour.darker(140), 1.));
        painter->setBrush(kStarColour);
    } else {
        QColor outline = palette.color(QPalette::Text);
        outline.setAlpha(170);
        QColor halo = palette.color(QPalette::Base);
        halo.setAlpha(110);
        painter->setPen(QPen(outline, 1.2));
        painter->setBrush(halo);
    }
    painter->drawPath(path);
    painter->restore();
}

QPixmap
decorationOf(const QModelIndex& index,
             const QSize& size)
{
    const QVariant decoration = index.data(Qt::DecorationRole);
    if (decoration.canConvert<QIcon>()) {
        const QIcon icon = decoration.value<QIcon>();
        if (!icon.isNull()) {
            return icon.pixmap(size);
        }
    }
    if (decoration.canConvert<QPixmap>()) {
        const QPixmap pixmap = decoration.value<QPixmap>();
        if (!pixmap.isNull()) {
            return pixmap;
        }
    }
    if (decoration.canConvert<QImage>()) {
        const QImage image = decoration.value<QImage>();
        if (!image.isNull()) {
            return QPixmap::fromImage(image);
        }
    }

    return QPixmap();
}

// Until a thumbnail is drawn, the item shows what it is: the file's extension, as USD, USDZ...
void
paintPlaceholder(QPainter* painter,
                 const QRect& rect,
                 const QModelIndex& index,
                 const QStyleOptionViewItem& option)
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    QColor fill = option.palette.color(QPalette::Base);
    QColor border = option.palette.color(QPalette::Mid);
    painter->setPen(QPen(border, 1.));
    painter->setBrush(fill);
    const double radius = std::max(2., rect.width() * 0.06);
    painter->drawRoundedRect(QRectF(rect).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    const QString label = QFileInfo(index.data(AssetGalleryModel::eRoleRelPath).toString()).suffix().toUpper();
    QFont font = option.font;
    font.setBold(true);
    font.setPixelSize(std::max(7, rect.height() / 5));
    painter->setFont(font);
    QColor text = option.palette.color(QPalette::Text);
    text.setAlpha(150);
    painter->setPen(text);
    painter->drawText(rect, Qt::AlignCenter, QFontMetrics(font).elidedText(label, Qt::ElideRight, rect.width() - 4));
    painter->restore();
}

void
paintThumbnail(QPainter* painter,
               const QRect& rect,
               const QModelIndex& index,
               const QStyleOptionViewItem& option)
{
    const QPixmap pixmap = decorationOf(index, rect.size());
    if (pixmap.isNull()) {
        paintPlaceholder(painter, rect, index, option);

        return;
    }
    const QSize logical = pixmap.size() / pixmap.devicePixelRatio();
    const QSize fitted = logical.scaled(rect.size(), Qt::KeepAspectRatio);
    const QRect target(rect.x() + (rect.width() - fitted.width()) / 2, rect.y() + (rect.height() - fitted.height()) / 2, fitted.width(), fitted.height());
    painter->save();
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter->drawPixmap(target, pixmap);
    painter->restore();
}

void
paintBackground(QPainter* painter,
                const QStyleOptionViewItem& option)
{
    const bool selected = option.state & QStyle::State_Selected;
    const bool hovered = option.state & QStyle::State_MouseOver;
    if (!selected && !hovered) {
        return;
    }
    QColor colour = option.palette.color(QPalette::Highlight);
    if (!selected) {
        colour.setAlpha(60);
    }
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setPen(Qt::NoPen);
    painter->setBrush(colour);
    painter->drawRoundedRect(QRectF(option.rect).adjusted(1., 1., -1., -1.), 4., 4.);
    painter->restore();
}

QColor
textColour(const QStyleOptionViewItem& option,
           bool dim)
{
    QColor colour = option.palette.color((option.state & QStyle::State_Selected) ? QPalette::HighlightedText : QPalette::Text);
    if (dim) {
        colour.setAlpha(160);
    }

    return colour;
}

QString
modifiedText(const QModelIndex& index)
{
    return QLocale().toString(QDateTime::fromMSecsSinceEpoch(index.data(AssetGalleryModel::eRoleMtime).toLongLong()), QLocale::ShortFormat);
}

} // anon namespace

AssetGalleryDelegate::AssetGalleryDelegate(QObject* parent)
    : QStyledItemDelegate(parent)
{
}

AssetGalleryDelegate::~AssetGalleryDelegate()
{
}

void
AssetGalleryDelegate::setMode(ModeEnum mode)
{
    _mode = mode;
}

AssetGalleryDelegate::ModeEnum
AssetGalleryDelegate::mode() const
{
    return _mode;
}

void
AssetGalleryDelegate::setIconSize(int size)
{
    _iconSize = std::clamp(size, int(kMinIconSize), int(kMaxIconSize));
}

int
AssetGalleryDelegate::iconSize() const
{
    return _iconSize;
}

QSize
AssetGalleryDelegate::gridCellSize(const QFontMetrics& metrics) const
{
    const QFontMetrics small(smallerFont(QApplication::font()));

    return QSize(_iconSize + 2 * kMargin, kMargin + _iconSize + kTextGap + metrics.height() + small.height() + kMargin);
}

QRect
AssetGalleryDelegate::starRect(const QRect& rect) const
{
    if (_mode == eModeList) {
        const int side = 14;

        return QRect(rect.x() + kListRowPadding + kListIconSize + 6, rect.y() + (rect.height() - side) / 2, side, side);
    }
    const int side = std::clamp(_iconSize / 6, 12, 28);
    const QRect thumbnail(rect.x() + (rect.width() - _iconSize) / 2, rect.y() + kMargin, _iconSize, _iconSize);

    return QRect(thumbnail.right() - side - 2, thumbnail.top() + 2, side, side);
}

void
AssetGalleryDelegate::paint(QPainter* painter,
                            const QStyleOptionViewItem& option,
                            const QModelIndex& index) const
{
    if (_mode == eModeList) {
        paintList(painter, option, index);
    } else {
        paintGrid(painter, option, index);
    }
}

void
AssetGalleryDelegate::paintGrid(QPainter* painter,
                                const QStyleOptionViewItem& option,
                                const QModelIndex& index) const
{
    paintBackground(painter, option);
    const QRect rect = option.rect;
    const QRect thumbnail(rect.x() + (rect.width() - _iconSize) / 2, rect.y() + kMargin, _iconSize, _iconSize);
    paintThumbnail(painter, thumbnail, index, option);

    if (index.data(AssetGalleryModel::eRoleKind).toInt() == int(AssetKind::VariantLayer)) {
        QFont badgeFont = smallerFont(option.font);
        badgeFont.setBold(true);
        const QFontMetrics badgeMetrics(badgeFont);
        const int starSide = starRect(rect).width();
        const int maxWidth = std::max(0, _iconSize - starSide - 8);
        const QString text = badgeMetrics.elidedText(index.data(AssetGalleryModel::eRoleVariant).toString(), Qt::ElideRight, std::max(0, maxWidth - 8));
        if (!text.isEmpty()) {
            const QRect badge(thumbnail.x() + 2, thumbnail.y() + 2, std::min(maxWidth, badgeMetrics.horizontalAdvance(text) + 8), badgeMetrics.height() + 2);
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            painter->setPen(Qt::NoPen);
            painter->setBrush(option.palette.color(QPalette::Highlight));
            painter->drawRoundedRect(QRectF(badge), 3., 3.);
            painter->setFont(badgeFont);
            painter->setPen(option.palette.color(QPalette::HighlightedText));
            painter->drawText(badge, Qt::AlignCenter, text);
            painter->restore();
        }
    }
    paintStar(painter, starRect(rect), index.data(AssetGalleryModel::eRoleStar).toBool(), option.palette);

    const int textWidth = rect.width() - 2 * kMargin;
    const QFontMetrics metrics(option.font);
    const QRect nameRect(rect.x() + kMargin, thumbnail.bottom() + 1 + kTextGap, textWidth, metrics.height());
    painter->save();
    painter->setFont(option.font);
    painter->setPen(textColour(option, false));
    painter->drawText(nameRect, Qt::AlignHCenter | Qt::AlignTop, metrics.elidedText(index.data(AssetGalleryModel::eRoleName).toString(), Qt::ElideRight, textWidth));
    const QStringList tags = index.data(AssetGalleryModel::eRoleTags).toStringList();
    if (!tags.isEmpty()) {
        const QFont small = smallerFont(option.font);
        const QFontMetrics smallMetrics(small);
        const QRect tagRect(nameRect.x(), nameRect.bottom() + 1, textWidth, smallMetrics.height());
        painter->setFont(small);
        painter->setPen(textColour(option, true));
        painter->drawText(tagRect, Qt::AlignHCenter | Qt::AlignTop, smallMetrics.elidedText(tags.join(QString::fromUtf8(", ")), Qt::ElideRight, textWidth));
    }
    painter->restore();
}

void
AssetGalleryDelegate::paintList(QPainter* painter,
                                const QStyleOptionViewItem& option,
                                const QModelIndex& index) const
{
    paintBackground(painter, option);
    const QRect rect = option.rect;
    const QRect icon(rect.x() + kListRowPadding, rect.y() + (rect.height() - kListIconSize) / 2, kListIconSize, kListIconSize);
    paintThumbnail(painter, icon, index, option);
    const QRect star = starRect(rect);
    paintStar(painter, star, index.data(AssetGalleryModel::eRoleStar).toBool(), option.palette);

    const int left = star.right() + 1 + 6;
    const int width = std::max(0, rect.right() - kListRowPadding - left);
    struct Column {
        double share;
        QString text;
        Qt::TextElideMode elide;
        bool dim;
    };
    const Column columns[] = {
        { 0.30, index.data(AssetGalleryModel::eRoleName).toString(), Qt::ElideRight, false },
        { 0.12, AssetGalleryModel::kindLabel(AssetKind(index.data(AssetGalleryModel::eRoleKind).toInt())), Qt::ElideRight, true },
        { 0.18, index.data(AssetGalleryModel::eRoleTags).toStringList().join(QString::fromUtf8(", ")), Qt::ElideRight, true },
        { 0.25, index.data(AssetGalleryModel::eRoleRelPath).toString(), Qt::ElideMiddle, true },
        { 0.15, modifiedText(index), Qt::ElideRight, true },
    };
    const QFontMetrics metrics(option.font);
    painter->save();
    painter->setFont(option.font);
    int x = left;
    for (const Column& column : columns) {
        const int columnWidth = int(width * column.share);
        const QRect cell(x, rect.y(), std::max(0, columnWidth - 8), rect.height());
        painter->setPen(textColour(option, column.dim));
        painter->drawText(cell, Qt::AlignLeft | Qt::AlignVCenter, metrics.elidedText(column.text, column.elide, cell.width()));
        x += columnWidth;
    }
    painter->restore();
}

QSize
AssetGalleryDelegate::sizeHint(const QStyleOptionViewItem& option,
                               const QModelIndex& /*index*/) const
{
    const QFontMetrics metrics(option.font);
    if (_mode == eModeList) {
        return QSize(kListIconSize * 8, std::max(kListIconSize, metrics.height()) + 2 * kListRowPadding);
    }

    return gridCellSize(metrics);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_AssetGalleryDelegate.cpp"
