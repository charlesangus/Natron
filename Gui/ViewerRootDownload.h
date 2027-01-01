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

#ifndef Gui_ViewerRootDownload_h
#define Gui_ViewerRootDownload_h

#include "Global/Macros.h"

#include <functional>
#include <memory>

#include "Engine/DeviceImage.h"
#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Downloads the device roots a viewer drew frames from into RAM on the global thread pool, so
 * that the first read of a frame's pixels after it is shown never waits for the device on the main
 * thread. A root has at most one download running. Main thread only, apart from the downloads.
 **/
class ViewerRootDownload {
public:
    /**
     * @brief Called on the main thread with the root and its RAM copy, null when the download failed.
     **/
    typedef std::function<void(const DeviceImagePtr& root, const ImagePtr& image)> DoneFn;

    ViewerRootDownload();

    /**
     * @brief A done function of a download still running is not called.
     **/
    ~ViewerRootDownload();

    /**
     * @brief Starts downloading root unless a download of it is running, in which case done is not
     * kept. Returns whether it started one.
     **/
    bool start(const DeviceImagePtr& root,
               const DoneFn& done);

    bool isRunning(const DeviceImage* root) const;

    /**
     * @brief Downloads started and not yet delivered.
     **/
    int runningCount() const;

private:
    struct State;
    std::shared_ptr<State> _state;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_ViewerRootDownload_h
