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

#include "DeepReadWorker.h"

#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

#include <QCoreApplication>
#include <QMetaObject>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"

NATRON_NAMESPACE_ENTER

struct DeepReadWorker::Imp {
    struct Job {
        NodeWPtr node;
        Read read;
    };

    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable idle;
    std::unique_ptr<Job> pending;
    AbortableRenderInfoPtr running;
    bool quit = false;
    std::thread worker;

    void run()
    {
        std::unique_lock<std::mutex> locker(mutex);
        for (;;) {
            wake.wait(locker, [this]() {
                return quit || pending;
            });
            if (quit) {
                return;
            }
            std::unique_ptr<Job> job = std::move(pending);
            running = AbortableRenderInfo::create(true, 0);
            const AbortableRenderInfoPtr abortInfo = running;
            locker.unlock();

            // Without an application there is no main thread to hand the references back to,
            // so nothing is read.
            QCoreApplication* app = QCoreApplication::instance();
            NodePtr node = app ? job->node.lock() : NodePtr();
            EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
            Delivery deliver;
            const bool read = effect && job->read(effect.get(), abortInfo, &deliver) && !abortInfo->isAborted();
            job.reset();

            locker.lock();
            running.reset();
            idle.notify_all();
            if (node) {
                auto handBack = [node = std::move(node), effect = std::move(effect), read, deliver = std::move(deliver)]() mutable {
                    if (read && deliver && (node->getEffectInstance() == effect)) {
                        deliver();
                    }
                    deliver = Delivery();
                    effect.reset();
                    node.reset();
                };
                QMetaObject::invokeMethod(app, std::move(handBack), Qt::QueuedConnection);
            }
        }
    }
};

DeepReadWorker::DeepReadWorker()
    : _imp(new Imp)
{
}

DeepReadWorker::~DeepReadWorker()
{
    shutdown();
}

void
DeepReadWorker::request(const NodeWPtr& node,
                        const Read& read)
{
    std::lock_guard<std::mutex> locker(_imp->mutex);

    if (_imp->quit) {
        return;
    }
    _imp->pending.reset(new Imp::Job { node, read });
    if (_imp->running) {
        _imp->running->setAborted();
    }
    if (!_imp->worker.joinable()) {
        Imp* imp = _imp.get();
        _imp->worker = std::thread([imp]() {
            imp->run();
        });
    }
    _imp->wake.notify_one();
}

void
DeepReadWorker::cancel(bool blocking)
{
    std::unique_lock<std::mutex> locker(_imp->mutex);

    _imp->pending.reset();
    if (_imp->running) {
        _imp->running->setAborted();
    }
    if (blocking && (_imp->worker.get_id() != std::this_thread::get_id())) {
        Imp* imp = _imp.get();
        _imp->idle.wait(locker, [imp]() {
            return !imp->running;
        });
    }
}

void
DeepReadWorker::shutdown()
{
    {
        std::lock_guard<std::mutex> locker(_imp->mutex);
        _imp->quit = true;
        _imp->pending.reset();
        if (_imp->running) {
            _imp->running->setAborted();
        }
        _imp->wake.notify_one();
    }
    if (_imp->worker.joinable()) {
        _imp->worker.join();
    }
}

NATRON_NAMESPACE_EXIT
