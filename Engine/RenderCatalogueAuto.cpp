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

#include "RenderCatalogueAuto.h"

#include <algorithm>
#include <cmath>

#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QTimer>

NATRON_NAMESPACE_ENTER

namespace {

class EventLoopAutoSnapTimer
    : public AutoSnapTimer {
public:
    explicit EventLoopAutoSnapTimer(QObject* parent)
        : _timer(new QTimer(parent))
        , _owned(parent == nullptr)
    {
        _timer->setSingleShot(true);
        _clock.start();
        QObject::connect(_timer.data(), &QTimer::timeout, _timer.data(), [this]() {
            const std::function<void()> fire = _fire;
            if (fire) {
                fire();
            }
        });
    }

    ~EventLoopAutoSnapTimer() override
    {
        if (!_timer) {
            return;
        }
        _timer->stop();
        QObject::disconnect(_timer.data(), nullptr, nullptr, nullptr);
        if (_owned) {
            delete _timer.data();
        }
    }

    double now() const override
    {
        return (double)_clock.nsecsElapsed() * 1e-9;
    }

    void start(double delaySeconds,
               const std::function<void()>& fire) override
    {
        _fire = fire;
        if (!_timer) {
            return;
        }
        _timer->start((int)std::ceil(std::max(0., delaySeconds) * 1000.));
    }

    void stop() override
    {
        if (_timer) {
            _timer->stop();
        }
    }

private:
    QElapsedTimer _clock;
    QPointer<QTimer> _timer;
    bool _owned;
    std::function<void()> _fire;
};

} // anon namespace

AutoSnapTimer::~AutoSnapTimer()
{
}

std::unique_ptr<AutoSnapTimer>
makeEventLoopAutoSnapTimer(QObject* parent)
{
    return std::unique_ptr<AutoSnapTimer>(new EventLoopAutoSnapTimer(parent));
}

AutoSnapScheduler::AutoSnapScheduler(std::unique_ptr<AutoSnapTimer> timer,
                                     const std::function<void()>& requestSnap,
                                     const std::function<bool()>& isUnchanged)
    : _timer(std::move(timer))
    , _requestSnap(requestSnap)
    , _isUnchanged(isUnchanged)
    , _options()
    , _dirty(false)
    , _pending(false)
    , _rendering(false)
    , _hasFired(false)
    , _lastEdit(0.)
    , _renderStart(0.)
    , _lastFired(0.)
{
}

AutoSnapScheduler::~AutoSnapScheduler()
{
    if (_timer) {
        _timer->stop();
    }
}

void
AutoSnapScheduler::setOptions(const Serialization::CatalogueAutoOptions& options)
{
    _options = options;
    if (!_options.enabled) {
        _timer->stop();
        _pending = false;
        _dirty = false;
    } else if (_pending) {
        schedule();
    }
}

const Serialization::CatalogueAutoOptions&
AutoSnapScheduler::getOptions() const
{
    return _options;
}

void
AutoSnapScheduler::noteEdit()
{
    if (!_options.enabled) {
        return;
    }
    _lastEdit = _timer->now();
    _dirty = true;
    // A render already running shows the graph from before the edit.
    _rendering = false;
    if (_pending) {
        _timer->stop();
        _pending = false;
    }
}

void
AutoSnapScheduler::noteRenderStarted()
{
    if (!_options.enabled) {
        return;
    }
    _renderStart = _timer->now();
    _rendering = true;
}

void
AutoSnapScheduler::noteRenderFinished()
{
    if (!_options.enabled || !_dirty || !_rendering) {
        return;
    }
    _rendering = false;
    if (_renderStart < _lastEdit) {
        return;
    }
    schedule();
}

bool
AutoSnapScheduler::isPending() const
{
    return _pending;
}

void
AutoSnapScheduler::schedule()
{
    double due = _lastEdit + std::max(0., _options.waitSeconds);
    if (_hasFired) {
        due = std::max(due, _lastFired + std::max(0., _options.limitSeconds));
    }
    _pending = true;
    _timer->start(std::max(0., due - _timer->now()), [this]() {
        fire();
    });
}

void
AutoSnapScheduler::fire()
{
    if (!_pending) {
        return;
    }
    _pending = false;
    if (!_options.enabled || !_dirty) {
        return;
    }
    _dirty = false;
    if (_isUnchanged && _isUnchanged()) {
        return;
    }
    _hasFired = true;
    _lastFired = _timer->now();
    if (_requestSnap) {
        _requestSnap();
    }
}

NATRON_NAMESPACE_EXIT
