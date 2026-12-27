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

#ifndef NATRON_GUI_SCENERENDERPAINTGATE_H
#define NATRON_GUI_SCENERENDERPAINTGATE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Whether a viewer's composes wait for its render thread. Making the view's context current
 * while a job of the render thread works in another context of the share group waits for that work
 * in the driver, so composes are held while any job is posted. A job waiting for the stage lock,
 * which a stage edit holds for tens of milliseconds, does no GL work meanwhile: it holds nothing
 * until it has the lock, so a frame that finished before it is composed without waiting for the edit.
 *
 * Once it has the lock, the job starts its GL work only if no compose is under way; otherwise it
 * lets the lock go and waits again, unless forced. A compose checks holds() after beginCompose(), and
 * the job claims after taking the lock, so whichever comes second sees the other.
 *
 * Not thread-safe: every call is made under one mutex, the one that orders the claim and the check.
 **/
class SceneRenderPaintGate {
public:
    // outstanding counts the jobs posted and not yet over, a waiting one included.
    bool holds(int outstanding) const
    {
        return outstanding > (_waiting ? 1 : 0);
    }

    bool isWaiting() const
    {
        return _waiting;
    }

    bool isComposing() const
    {
        return _composes > 0;
    }

    // Render thread, from the job running, which found the stage lock taken.
    void beginWait()
    {
        _waiting = true;
    }

    // Render thread, the stage lock taken: whether the job may start, which ends its wait.
    bool claim(bool force)
    {
        if (!_waiting) {
            return true;
        }
        if ((_composes > 0) && !force) {
            return false;
        }
        _waiting = false;

        return true;
    }

    // Render thread, after each job, which waits no longer whichever way it ended.
    void endJob()
    {
        _waiting = false;
    }

    void beginCompose()
    {
        ++_composes;
    }

    void endCompose()
    {
        if (_composes > 0) {
            --_composes;
        }
    }

private:
    bool _waiting = false;
    int _composes = 0;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENERENDERPAINTGATE_H
