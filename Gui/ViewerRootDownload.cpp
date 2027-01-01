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

#include "ViewerRootDownload.h"

#include <set>

#include <QCoreApplication>
#include <QMetaObject>
#include <QThread>
#include <QThreadPool>

#include "Engine/DeviceImage.h"
#include "Engine/Image.h"

NATRON_NAMESPACE_ENTER

struct ViewerRootDownload::State {
    std::set<const DeviceImage*> running;
};

ViewerRootDownload::ViewerRootDownload()
    : _state(std::make_shared<State>())
{
}

ViewerRootDownload::~ViewerRootDownload()
{
}

bool
ViewerRootDownload::start(const DeviceImagePtr& root,
                          const DoneFn& done)
{
    assert(QThread::currentThread() == qApp->thread());
    if (!root || !_state->running.insert(root.get()).second) {
        return false;
    }
    std::weak_ptr<State> weakState = _state;
    QThreadPool::globalInstance()->start([weakState, root, done]() {
        const ImagePtr image = root->downloadToRam();
        // Delivered through the application object, which outlives every viewer, and dropped if
        // this downloader went first.
        QMetaObject::invokeMethod(qApp, [weakState, root, image, done]() {
            const std::shared_ptr<State> state = weakState.lock();
            if (!state) {
                return;
            }
            state->running.erase(root.get());
            if (done) {
                done(root, image);
            } }, Qt::QueuedConnection);
    });

    return true;
}

bool
ViewerRootDownload::isRunning(const DeviceImage* root) const
{
    return _state->running.count(root) != 0;
}

int
ViewerRootDownload::runningCount() const
{
    return (int)_state->running.size();
}

NATRON_NAMESPACE_EXIT
