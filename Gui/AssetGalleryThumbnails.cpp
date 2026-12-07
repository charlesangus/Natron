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

#include "Gui/AssetGalleryThumbnails.h"

#include <algorithm>
#include <functional>
#include <utility>

#include <QtCore/QMetaObject>
#include <QtCore/QRunnable>
#include <QtCore/QThread>
#include <QtGui/QFont>
#include <QtGui/QImage>
#include <QtGui/QImageReader>
#include <QtGui/QPainter>
#include <QtGui/QPen>
#include <QtGui/QPolygonF>

NATRON_NAMESPACE_ENTER

namespace {

const int kMinBucket = 64;

// What a broken entry is charged against the budget, so a folder of broken files is still bounded.
const qint64 kBrokenCost = 512;

class DecodeJob
    : public QRunnable {
public:
    DecodeJob(const std::atomic<quint64>* generation,
              quint64 jobGeneration,
              const QString& path,
              int bucket,
              std::function<void(const QImage&, const QString&)> done)
        : _generation(generation)
        , _jobGeneration(jobGeneration)
        , _path(path)
        , _bucket(bucket)
        , _done(std::move(done))
    {
        setAutoDelete(true);
    }

    void run() override
    {
        if (_generation->load() != _jobGeneration) {
            return;
        }
        QImageReader reader(_path);
        reader.setAutoTransform(true);
        const QSize full = reader.size();
        if (full.isValid() && ((full.width() > _bucket) || (full.height() > _bucket))) {
            reader.setScaledSize(full.scaled(_bucket, _bucket, Qt::KeepAspectRatio));
        }
        QImage image = reader.read();
        QString error;
        if (image.isNull()) {
            error = reader.errorString();
            if (error.isEmpty()) {
                error = QObject::tr("The image could not be read.");
            }
        } else {
            image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        }
        _done(image, error);
    }

private:
    const std::atomic<quint64>* _generation;
    quint64 _jobGeneration;
    QString _path;
    int _bucket;
    std::function<void(const QImage&, const QString&)> _done;
};

QPixmap
drawPlaceholder(AssetGalleryThumbnails::PlaceholderEnum kind,
                int bucket)
{
    QImage image(bucket, bucket, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF box = QRectF(0, 0, bucket, bucket).adjusted(1.5, 1.5, -1.5, -1.5);
    const double radius = bucket * 0.08;
    const bool broken = (kind == AssetGalleryThumbnails::ePlaceholderBroken);
    const QColor ink = broken ? QColor(190, 100, 90) : QColor(140, 146, 156);
    painter.setPen(QPen(ink, std::max(1., bucket / 48.)));
    painter.setBrush(broken ? QColor(70, 54, 54) : QColor(58, 60, 66));
    painter.drawRoundedRect(box, radius, radius);

    painter.setPen(QPen(ink, std::max(1.5, bucket / 32.), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    const QPointF c = box.center();
    const double u = bucket / 8.;
    if (kind == AssetGalleryThumbnails::ePlaceholderComponent) {
        // An isometric cube outline.
        const QPointF top(c.x(), c.y() - 2.2 * u);
        const QPointF upperRight(c.x() + 1.9 * u, c.y() - 1.1 * u);
        const QPointF lowerRight(c.x() + 1.9 * u, c.y() + 1.1 * u);
        const QPointF bottom(c.x(), c.y() + 2.2 * u);
        const QPointF lowerLeft(c.x() - 1.9 * u, c.y() + 1.1 * u);
        const QPointF upperLeft(c.x() - 1.9 * u, c.y() - 1.1 * u);
        painter.drawPolygon(QPolygonF({ top, upperRight, lowerRight, bottom, lowerLeft, upperLeft }));
        painter.drawLine(upperLeft, c);
        painter.drawLine(upperRight, c);
        painter.drawLine(c, bottom);
    } else if (broken) {
        // A frame with a cross through it.
        const QRectF frame(c.x() - 2.2 * u, c.y() - 1.7 * u, 4.4 * u, 3.4 * u);
        painter.drawRect(frame);
        painter.drawLine(frame.topLeft(), frame.bottomRight());
        painter.drawLine(frame.topRight(), frame.bottomLeft());
    } else {
        QFont font;
        font.setBold(true);
        font.setPixelSize(std::max(7, int(bucket * ((kind == AssetGalleryThumbnails::ePlaceholderUsdz) ? 0.22 : 0.26))));
        painter.setFont(font);
        painter.drawText(box, Qt::AlignCenter, (kind == AssetGalleryThumbnails::ePlaceholderUsdz) ? QStringLiteral("USDZ") : QStringLiteral("USD"));
    }
    painter.end();

    return QPixmap::fromImage(image);
}

} // anon namespace

AssetGalleryThumbnails::AssetGalleryThumbnails(QObject* parent,
                                               qint64 budgetBytes)
    : QObject(parent)
    , _budget(budgetBytes)
{
    _pool.setMaxThreadCount(std::max(2, QThread::idealThreadCount() / 2));
}

AssetGalleryThumbnails::~AssetGalleryThumbnails()
{
    ++_generation;
    _pool.clear();
    _pool.waitForDone();
}

int
AssetGalleryThumbnails::bucketFor(int iconSize)
{
    int bucket = kMinBucket;
    while (bucket < iconSize) {
        bucket *= 2;
    }

    return bucket;
}

QPixmap
AssetGalleryThumbnails::placeholder(PlaceholderEnum kind,
                                    int bucket)
{
    const std::pair<int, int> key(int(kind), bucket);
    const auto found = _placeholders.find(key);
    if (found != _placeholders.end()) {
        return found->second;
    }

    return _placeholders.emplace(key, drawPlaceholder(kind, bucket)).first->second;
}

AssetGalleryThumbnails::Lookup
AssetGalleryThumbnails::lookupOf(const Entry& entry)
{
    Lookup lookup;
    lookup.state = entry.state;
    lookup.pixmap = entry.pixmap;
    lookup.error = entry.error;

    return lookup;
}

AssetGalleryThumbnails::Lookup
AssetGalleryThumbnails::request(const QString& path,
                                qint64 mtime,
                                int bucket,
                                const QString& requester)
{
    const Key key(path, mtime, bucket);
    const auto found = _entries.find(key);
    if (found != _entries.end()) {
        _lru.splice(_lru.begin(), _lru, found->second);

        return lookupOf(*found->second);
    }
    const auto pending = _pending.find(key);
    if (pending != _pending.end()) {
        if (!pending->second.contains(requester)) {
            pending->second.push_back(requester);
        }
    } else {
        _pending.emplace(key, QStringList(requester));
        queueDecode(key);
    }

    return Lookup();
}

AssetGalleryThumbnails::Lookup
AssetGalleryThumbnails::peek(const QString& path,
                             qint64 mtime,
                             int bucket) const
{
    const auto found = _entries.find(Key(path, mtime, bucket));

    return (found == _entries.end()) ? Lookup() : lookupOf(*found->second);
}

void
AssetGalleryThumbnails::queueDecode(const Key& key)
{
    const quint64 generation = _generation.load();
    ++_decodesQueued;
    _pool.start(new DecodeJob(&_generation, generation, std::get<0>(key), std::get<2>(key),
                              [this, key, generation](const QImage& image, const QString& error) {
                                  QMetaObject::invokeMethod(this, [this, key, generation, image, error]() { onDecoded(key, generation, image, error); }, Qt::QueuedConnection);
                              }));
}

void
AssetGalleryThumbnails::onDecoded(const Key& key,
                                  quint64 generation,
                                  const QImage& image,
                                  const QString& error)
{
    if (generation != _generation.load()) {
        return;
    }
    const auto pending = _pending.find(key);
    if (pending == _pending.end()) {
        return;
    }
    const QStringList requesters = pending->second;
    _pending.erase(pending);

    Entry entry;
    entry.key = key;
    if (image.isNull()) {
        entry.state = eStateBroken;
        entry.error = error;
        entry.cost = kBrokenCost;
    } else {
        entry.state = eStateReady;
        entry.pixmap = QPixmap::fromImage(image);
        entry.cost = qint64(image.sizeInBytes());
    }
    _cachedBytes += entry.cost;
    _lru.push_front(std::move(entry));
    _entries[key] = _lru.begin();
    evict();
    Q_EMIT loaded(requesters);
}

void
AssetGalleryThumbnails::evict()
{
    // The newest entry stays even when it alone exceeds the budget, else it would reload on every paint.
    while ((_cachedBytes > _budget) && (_lru.size() > 1)) {
        const Entry& oldest = _lru.back();
        _cachedBytes -= oldest.cost;
        _entries.erase(oldest.key);
        _lru.pop_back();
    }
}

void
AssetGalleryThumbnails::bumpGeneration()
{
    ++_generation;
    _pending.clear();
}

quint64
AssetGalleryThumbnails::generation() const
{
    return _generation.load();
}

quint64
AssetGalleryThumbnails::decodesQueued() const
{
    return _decodesQueued.load();
}

qint64
AssetGalleryThumbnails::cachedBytes() const
{
    return _cachedBytes;
}

qint64
AssetGalleryThumbnails::budgetBytes() const
{
    return _budget;
}

void
AssetGalleryThumbnails::waitForJobs()
{
    _pool.waitForDone();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_AssetGalleryThumbnails.cpp"
