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

#ifndef Engine_RenderCatalogueAuto_h
#define Engine_RenderCatalogueAuto_h

#include "Global/Macros.h"

#include <functional>
#include <memory>

#include "Engine/EngineFwd.h"

#include "Serialization/Yaml/CatalogueIndexYaml.h"

class QObject;

NATRON_NAMESPACE_ENTER

/**
 * @brief The clock and single-shot timer the auto snapshot scheduler runs on, in seconds.
 **/
class AutoSnapTimer {
public:
    virtual ~AutoSnapTimer();

    virtual double now() const = 0;

    // Calls fire once, delaySeconds from now, replacing any call pending.
    virtual void start(double delaySeconds, const std::function<void()>& fire) = 0;

    virtual void stop() = 0;
};

// A timer on the event loop of the thread that makes it; parent owns it when given.
std::unique_ptr<AutoSnapTimer> makeEventLoopAutoSnapTimer(QObject* parent = nullptr);

/**
 * @brief Decides when an automatic snapshot is taken: once the viewer finished a render that
 * started after the last graph edit, no sooner than waitSeconds after that edit and no more than
 * once per limitSeconds. A newer edit cancels a snapshot not yet taken. Renders with no edit
 * before them, such as those of a pan or zoom, take none.
 **/
class AutoSnapScheduler {
public:
    // isUnchanged, when set, is asked before each request: true skips it, the graph being the
    // newest snapshot's.
    AutoSnapScheduler(std::unique_ptr<AutoSnapTimer> timer,
                      const std::function<void()>& requestSnap,
                      const std::function<bool()>& isUnchanged = std::function<bool()>());

    ~AutoSnapScheduler();

    void setOptions(const Serialization::CatalogueAutoOptions& options);
    const Serialization::CatalogueAutoOptions& getOptions() const;

    void noteEdit();
    void noteRenderStarted();
    void noteRenderFinished();

    // Whether a request is waiting for its time.
    bool isPending() const;

private:
    void schedule();
    void fire();

    std::unique_ptr<AutoSnapTimer> _timer;
    std::function<void()> _requestSnap;
    std::function<bool()> _isUnchanged;
    Serialization::CatalogueAutoOptions _options;
    bool _dirty;
    bool _pending;
    bool _rendering;
    bool _hasFired;
    double _lastEdit;
    double _renderStart;
    double _lastFired;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RenderCatalogueAuto_h
