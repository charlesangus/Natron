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

#ifndef Engine_Photo_PhotoScratchApp_h
#define Engine_Photo_PhotoScratchApp_h

#include "Global/Macros.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CLArgs.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

/// An app instance with a project of its own, discarded on destruction. The user's instances
/// are never touched, apart from the top-level marker that creating an instance moves. Create
/// and destroy it on the main thread.
class PhotoScratchApp {
public:
    PhotoScratchApp()
    {
        const AppInstancePtr top = appPTR->getTopLevelInstance();
        _previousTopLevel = top ? top->getAppID() : -1;
        _app = appPTR->newBackgroundInstance(CLArgs(), true);
    }

    ~PhotoScratchApp()
    {
        if (!_app) {
            return;
        }
        const int id = _app->getAppID();
        _app->getProject()->reset(false, true);
        _app.reset();
        appPTR->removeInstance(id);
        restoreTopLevel();
    }

    /// Hands the top-level marker back to the instance that held it, for a scratch instance that
    /// outlives the call that made it.
    void restoreTopLevel()
    {
        if (_previousTopLevel != -1 && appPTR->getAppInstance(_previousTopLevel)) {
            appPTR->setAsTopLevelInstance(_previousTopLevel);
        }
    }

    PhotoScratchApp(const PhotoScratchApp&) = delete;
    PhotoScratchApp& operator=(const PhotoScratchApp&) = delete;

    const AppInstancePtr& app() const { return _app; }

private:
    AppInstancePtr _app;
    int _previousTopLevel = -1;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoScratchApp_h
