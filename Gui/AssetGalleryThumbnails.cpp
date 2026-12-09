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
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <QtCore/QMetaObject>
#include <QtCore/QRunnable>
#include <QtCore/QThread>
#include <QtGui/QFont>
#include <QtGui/QImage>
#include <QtGui/QImageReader>
#include <QtGui/QPainter>
#include <QtGui/QPen>
#include <QtGui/QPolygonF>
#include <QtGui/QTransform>

#include <OpenImageIO/imageio.h>

NATRON_NAMESPACE_ENTER

namespace {

const int kMinBucket = 64;

// What a broken entry is charged against the budget, so a folder of broken files is still bounded.
const qint64 kBrokenCost = 512;

QImage
applyOrientation(const QImage& image,
                 int orientation)
{
    switch (orientation) {
    case 2:
        return image.mirrored(true, false);
    case 3:
        return image.transformed(QTransform().rotate(180));
    case 4:
        return image.mirrored(false, true);
    case 5:
        return image.transformed(QTransform().rotate(90)).mirrored(true, false);
    case 6:
        return image.transformed(QTransform().rotate(90));
    case 7:
        return image.transformed(QTransform().rotate(90)).mirrored(false, true);
    case 8:
        return image.transformed(QTransform().rotate(270));
    default:
        return image;
    }
}

// Streams the file a band of scanlines at a time and box-averages it into a bucket-sized image,
// so memory stays at one band however large the source is. OpenImageIO hands back premultiplied
// alpha.
QImage
decodeScaledWithOiio(const QString& path,
                     int bucket,
                     const std::function<bool()>& cancelled,
                     QString* error)
{
    std::unique_ptr<OIIO::ImageInput> input = OIIO::ImageInput::open(path.toStdString());
    if (!input) {
        *error = QString::fromStdString(OIIO::geterror());

        return QImage();
    }
    const OIIO::ImageSpec spec = input->spec();
    const int width = spec.width;
    const int height = spec.height;
    const int channels = std::min(spec.nchannels, 4);
    if ((width <= 0) || (height <= 0) || (channels <= 0)) {
        *error = QObject::tr("The image has no pixels.");

        return QImage();
    }
    const QSize target = QSize(width, height).scaled(std::min(bucket, width), std::min(bucket, height), Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
    const int targetWidth = target.width();
    const int targetHeight = target.height();

    std::vector<int> column(width);
    for (int x = 0; x < width; ++x) {
        column[x] = static_cast<int>((static_cast<std::int64_t>(x) * targetWidth) / width);
    }
    QImage image(target, QImage::Format_RGBA8888_Premultiplied);
    std::vector<std::uint64_t> sums(static_cast<std::size_t>(targetWidth) * 4);
    std::vector<std::uint64_t> counts(targetWidth);
    int targetRow = 0;
    const auto flush = [&]() {
        uchar* line = image.scanLine(targetRow);
        for (int x = 0; x < targetWidth; ++x) {
            const std::uint64_t n = std::max<std::uint64_t>(counts[x], 1);
            for (int c = 0; c < 4; ++c) {
                line[x * 4 + c] = static_cast<uchar>((sums[x * 4 + c] + n / 2) / n);
            }
        }
        std::fill(sums.begin(), sums.end(), 0);
        std::fill(counts.begin(), counts.end(), 0);
    };

    const int band = 64;
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * channels * band);
    for (int y0 = 0; y0 < height; y0 += band) {
        if (cancelled()) {
            return QImage();
        }
        const int rows = std::min(band, height - y0);
        if (!input->read_scanlines(0, 0, spec.y + y0, spec.y + y0 + rows, 0, 0, channels, OIIO::TypeDesc::UINT8, pixels.data())) {
            *error = QString::fromStdString(input->geterror());
            if (error->isEmpty()) {
                *error = QObject::tr("The image could not be read.");
            }

            return QImage();
        }
        for (int r = 0; r < rows; ++r) {
            const int row = static_cast<int>((static_cast<std::int64_t>(y0 + r) * targetHeight) / height);
            if (row != targetRow) {
                flush();
                targetRow = row;
            }
            const unsigned char* source = pixels.data() + static_cast<std::size_t>(r) * width * channels;
            for (int x = 0; x < width; ++x) {
                const unsigned char* p = source + static_cast<std::size_t>(x) * channels;
                std::uint64_t* sum = sums.data() + static_cast<std::size_t>(column[x]) * 4;
                if (channels <= 2) {
                    sum[0] += p[0];
                    sum[1] += p[0];
                    sum[2] += p[0];
                    sum[3] += (channels == 2) ? p[1] : 255;
                } else {
                    sum[0] += p[0];
                    sum[1] += p[1];
                    sum[2] += p[2];
                    sum[3] += (channels == 4) ? p[3] : 255;
                }
                ++counts[column[x]];
            }
        }
    }
    flush();

    return applyOrientation(image, spec.get_int_attribute("Orientation", 1));
}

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
        QString error;
        if (full.isValid() && AssetGalleryThumbnails::exceedsReaderAllocationLimit(full, reader.imageFormat())) {
            QImage image = decodeScaledWithOiio(_path, _bucket, [this]() { return _generation->load() != _jobGeneration; }, &error);
            if (image.isNull() && error.isEmpty()) {
                return;
            }
            _done(image.isNull() ? image : image.convertToFormat(QImage::Format_ARGB32_Premultiplied), error);

            return;
        }
        if (full.isValid() && ((full.width() > _bucket) || (full.height() > _bucket))) {
            reader.setScaledSize(full.scaled(_bucket, _bucket, Qt::KeepAspectRatio));
        }
        QImage image = reader.read();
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

bool
AssetGalleryThumbnails::exceedsReaderAllocationLimit(const QSize& size,
                                                     QImage::Format format)
{
    const int limitMegabytes = QImageReader::allocationLimit();
    if ((limitMegabytes <= 0) || size.isEmpty()) {
        return false;
    }
    const int bitsPerPixel = (format == QImage::Format_Invalid) ? 32 : QImage::toPixelFormat(format).bitsPerPixel();
    const qint64 bytesPerPixel = std::max<qint64>(4, (bitsPerPixel + 7) / 8);

    return (static_cast<qint64>(size.width()) * size.height() * bytesPerPixel) > (static_cast<qint64>(limitMegabytes) * 1024 * 1024);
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
                              [this, key](const QImage& image, const QString& error) {
                                  QMetaObject::invokeMethod(this, [this, key, image, error]() { onDecoded(key, image, error); }, Qt::QueuedConnection);
                              }));
}

void
AssetGalleryThumbnails::onDecoded(const Key& key,
                                  const QImage& image,
                                  const QString& error)
{
    // Only results someone still waits for are kept: a bump cleared the requests of older
    // generations, and a key requested again since may take the result of a decode that was
    // already running.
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

QStringList
AssetGalleryThumbnails::bumpGeneration()
{
    ++_generation;
    QStringList dropped;
    for (const auto& pending : _pending) {
        dropped += pending.second;
    }
    _pending.clear();
    dropped.removeDuplicates();

    return dropped;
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
