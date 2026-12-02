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

#include "KnobExportPreview.h"

#include <algorithm>

#include <QtConcurrent/QtConcurrentRun>

NATRON_NAMESPACE_ENTER

const std::string KnobExportPreview::_typeNameStr("ExportPreview");

const std::string&
KnobExportPreview::typeNameStatic()
{
    return _typeNameStr;
}

KnobExportPreview::KnobExportPreview(KnobHolder* holder,
                                     const std::string& label,
                                     int dimension,
                                     bool declaredByPlugin)
    : KnobBoolBase(holder, label, dimension, declaredByPlugin)
    , _nextListener(0)
{
    setIsPersistent(false);
    setEvaluateOnChange(false);
}

KnobExportPreview::~KnobExportPreview()
{
    quitPreviews(true);
}

void
KnobExportPreview::setJobFactory(const JobFactory& factory)
{
    _factory = factory;
}

QFuture<ExportPreviewResultPtr>
KnobExportPreview::startPreview(const std::shared_ptr<std::atomic<bool>>& cancel)
{
    _running.erase(std::remove_if(_running.begin(), _running.end(), [](const std::pair<std::shared_ptr<std::atomic<bool>>, QFuture<ExportPreviewResultPtr>>& running) {
                       return running.second.isFinished();
                   }),
                   _running.end());
    if (!_factory) {
        return QtFuture::makeReadyValueFuture(ExportPreviewResultPtr());
    }
    const Job job = _factory();
    if (!job) {
        return QtFuture::makeReadyValueFuture(ExportPreviewResultPtr());
    }
    QFuture<ExportPreviewResultPtr> future = QtConcurrent::run([job, cancel]() {
        return job(*cancel);
    });
    _running.push_back(std::make_pair(cancel, future));

    return future;
}

void
KnobExportPreview::quitPreviews(bool blocking)
{
    for (const std::pair<std::shared_ptr<std::atomic<bool>>, QFuture<ExportPreviewResultPtr>>& running : _running) {
        *running.first = true;
    }
    if (blocking) {
        for (std::pair<std::shared_ptr<std::atomic<bool>>, QFuture<ExportPreviewResultPtr>>& running : _running) {
            running.second.waitForFinished();
        }
        _running.clear();
    }
}

void
KnobExportPreview::notifyStale()
{
    // A listener may remove itself, or another, from inside its call.
    const std::map<int, std::function<void()>> listeners = _listeners;
    for (const std::pair<const int, std::function<void()>>& listener : listeners) {
        if (_listeners.count(listener.first)) {
            listener.second();
        }
    }
}

int
KnobExportPreview::addStaleListener(const std::function<void()>& listener)
{
    const int id = _nextListener++;
    _listeners[id] = listener;

    return id;
}

void
KnobExportPreview::removeStaleListener(int id)
{
    _listeners.erase(id);
}

NATRON_NAMESPACE_EXIT
