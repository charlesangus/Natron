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

#ifndef Gui_AssetGalleryThumbnails_h
#define Gui_AssetGalleryThumbnails_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <list>
#include <map>
#include <tuple>
#include <utility>

#include <QtCore/QObject>
#include <QtCore/QSize>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QThreadPool>
#include <QtGui/QImage>
#include <QtGui/QPixmap>

NATRON_NAMESPACE_ENTER

/**
 * @brief Decodes the Asset Gallery's thumbnails on a private thread pool and keeps them in an LRU
 * cache with a byte budget.
 *
 * Only images that are requested are decoded. Each request carries the generation current when it
 * was made; bumpGeneration() makes every queued job of an older generation drop, so scrolling away
 * from a queued thumbnail never decodes it. A decode already running when the generation bumps is
 * kept only if its key was requested again since. Entries are keyed on (path, mtime, bucket), so a
 * republished file reloads.
 */
class AssetGalleryThumbnails
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum StateEnum {
        eStateLoading,
        eStateReady,
        eStateBroken
    };

    enum PlaceholderEnum {
        ePlaceholderUsd,
        ePlaceholderUsdz,
        ePlaceholderComponent,
        ePlaceholderBroken
    };

    struct Lookup {
        StateEnum state = eStateLoading;
        QPixmap pixmap;
        // Why the image could not be read; set when state is eStateBroken.
        QString error;
    };

    static const qint64 kDefaultBudgetBytes = 256ll * 1024 * 1024;

    explicit AssetGalleryThumbnails(QObject* parent = nullptr,
                                    qint64 budgetBytes = kDefaultBudgetBytes);

    // Drops the queued jobs and waits for the running ones.
    ~AssetGalleryThumbnails() override;

    // The smallest size bucket (a power of two, at least 64) that holds iconSize.
    static int bucketFor(int iconSize);

    // Whether QImageReader would refuse a full-size decode of an image this size under its
    // process-wide allocation limit; such images are decoded and scaled by OpenImageIO instead.
    // At least 4 bytes per pixel are counted because the reader may expand narrower formats.
    static bool exceedsReaderAllocationLimit(const QSize& size, QImage::Format format);

    // A neutral placeholder drawn in code, cached per bucket. Not thread-safe: GUI thread only.
    QPixmap placeholder(PlaceholderEnum kind, int bucket);

    // Returns the cached image, else queues its decode and returns eStateLoading. `requester` is
    // handed back by loaded() so the owner can update just the rows that asked.
    Lookup request(const QString& path, qint64 mtime, int bucket, const QString& requester);

    // Like request() but never queues a decode and does not refresh the entry's recency.
    Lookup peek(const QString& path, qint64 mtime, int bucket) const;

    // Drops every pending request and returns the requesters that were waiting, so the owner can
    // ask again for those still on screen.
    QStringList bumpGeneration();

    quint64 generation() const;

    // How many decode jobs were queued so far.
    quint64 decodesQueued() const;

    qint64 cachedBytes() const;

    qint64 budgetBytes() const;

    // Blocks until the pool is idle; results still need the event loop to be delivered.
    void waitForJobs();

Q_SIGNALS:

    // Emitted for each decoded (or failed) image of the current generation, with the requesters
    // that were waiting for it.
    void loaded(const QStringList& requesters);

private:
    typedef std::tuple<QString, qint64, int> Key;

    struct Entry {
        Key key;
        StateEnum state = eStateLoading;
        QPixmap pixmap;
        QString error;
        qint64 cost = 0;
    };

    void queueDecode(const Key& key);
    void onDecoded(const Key& key, const QImage& image, const QString& error);
    void evict();
    static Lookup lookupOf(const Entry& entry);

    qint64 _budget;
    qint64 _cachedBytes = 0;
    std::atomic<quint64> _generation { 0 };
    std::atomic<quint64> _decodesQueued { 0 };
    std::list<Entry> _lru;
    std::map<Key, std::list<Entry>::iterator> _entries;
    std::map<Key, QStringList> _pending;
    std::map<std::pair<int, int>, QPixmap> _placeholders;
    QThreadPool _pool;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_AssetGalleryThumbnails_h
