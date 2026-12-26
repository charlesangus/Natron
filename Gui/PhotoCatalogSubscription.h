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

#ifndef Gui_PhotoCatalogSubscription_h
#define Gui_PhotoCatalogSubscription_h

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <memory>

#include <QtCore/QCoreApplication>
#include <QtCore/QMetaObject>

#include "Engine/Photo/PhotoCatalog.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Follows a catalog's change notifications on the GUI thread.
 *
 * The catalog calls back on whichever thread made the edit, a worker included, and may call once
 * more after unsubscribing. Each change wanted is posted to the application object, which outlives
 * every subscriber, and handed to onChange there only while this subscription is still the one
 * that posted it: reset(), a new subscribe() or the destructor drops changes already on their
 * way. Create, subscribe, reset and destroy it on the GUI thread; the catalog must outlive it or
 * be detached with reset() first.
 **/
class PhotoCatalogSubscription {
public:
    using Wanted = std::function<bool(const PhotoCatalog::Change&)>;
    using OnChange = std::function<void(const PhotoCatalog::Change&)>;

    PhotoCatalogSubscription() = default;

    ~PhotoCatalogSubscription() { reset(); }

    PhotoCatalogSubscription(const PhotoCatalogSubscription&) = delete;
    PhotoCatalogSubscription& operator=(const PhotoCatalogSubscription&) = delete;

    /// Replaces any previous subscription. wanted, when given, runs on the editing thread and
    /// must only look at the change; onChange runs on the GUI thread. A null catalog only resets.
    void subscribe(PhotoCatalog* catalog, const Wanted& wanted, const OnChange& onChange)
    {
        reset();
        if (!catalog) {
            return;
        }
        std::shared_ptr<bool> live = std::make_shared<bool>(true);
        _live = live;
        _catalog = catalog;
        _token = catalog->subscribe([live, wanted, onChange](const PhotoCatalog::Change& change) {
            if (wanted && !wanted(change)) {
                return;
            }
            QMetaObject::invokeMethod(QCoreApplication::instance(), [live, onChange, change]() {
                if (*live) {
                    onChange(change);
                } }, Qt::QueuedConnection);
        });
    }

    void reset()
    {
        if (_live) {
            *_live = false;
            _live.reset();
        }
        if (_catalog && _token != 0) {
            _catalog->unsubscribe(_token);
        }
        _catalog = nullptr;
        _token = 0;
    }

private:
    PhotoCatalog* _catalog = nullptr;
    std::uint64_t _token = 0;
    // Read and written on the GUI thread only; the posted calls share it to learn they are stale.
    std::shared_ptr<bool> _live;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PhotoCatalogSubscription_h
