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

#ifndef Engine_Nodes_Scene_BakeCommon_h
#define Engine_Nodes_Scene_BakeCommon_h

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <memory>

#include <QThreadPool>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppManager.h"
#include "Engine/EngineFwd.h"
#include "Engine/OutputEffectInstance.h"

NATRON_NAMESPACE_ENTER

namespace BakeCommon {
inline int
threadCount()
{
    return appPTR ? appPTR->getNCPUsAvailableForEffect() : QThreadPool::globalInstance()->maxThreadCount();
}

/**
 * The abort test a bake polls. The render's abort state is read by the caller on the thread it
 * lives on; the bake's pool threads have none of their own, so they poll this instead. Once an
 * abort is seen it stays seen.
 **/
inline std::function<bool()>
makeAbortPoll(const OutputEffectInstance* effect,
              const AbortableRenderInfoPtr& abortInfo)
{
    const std::shared_ptr<std::atomic<bool>> stopped = std::make_shared<std::atomic<bool>>(false);

    return [effect, stopped, abortInfo]() {
        if (stopped->load(std::memory_order_acquire)) {
            return true;
        }
        if ((abortInfo && abortInfo->isAborted()) || effect->isSequentialRenderBeingAborted()) {
            stopped->store(true, std::memory_order_release);

            return true;
        }

        return false;
    };
}
} // namespace BakeCommon

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_BakeCommon_h
