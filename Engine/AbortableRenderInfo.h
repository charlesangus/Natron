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

#ifndef ABORTABLERENDERINFO_H
#define ABORTABLERENDERINFO_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Global/GlobalDefines.h"

#include <memory>
#include <string>

#include <QCoreApplication>

#include "Engine/EngineFwd.h"


NATRON_NAMESPACE_ENTER

/**
 * @brief Holds infos necessary to identify one render request and whether it was aborted or not.
 *
 * Typical usage is to start a render on a thread deriving the AbortableThread class, then make a new
 * AbortableRenderInfo object and set the info on the thread with the AbortableThread::setAbortInfo function.
 *
 * Whenever the GenericSchedulerThread::abortThreadedTask() function is called, this will set the aborted flag on this info
 * and the thread will be notified. The thread should then periodically call AbortableThread::getAbortInfo and call the AbortableRenderInfo::isAborted()
 * function to find out whether the render was aborted or not. Some renders relying on a 3rd party library might not peek the isAborted() function.
 * In this case, if this thread does not return from its task after some time that the user called setAborted(), then the user will be notified about a potentially
 * stalled render (see AbortWatchdog).
 **/
struct AbortableRenderInfoPrivate;
class AbortableRenderInfo
    : public std::enable_shared_from_this<AbortableRenderInfo> {
    Q_DECLARE_TR_FUNCTIONS(AbortableRenderInfo)

private:
    // constructors should be privatized in any class that derives from std::enable_shared_from_this<>

    /**
     * @brief Create new infos for a specific render that can be aborted with the given age.
     * The render age identifies one single frame render in the Viewer. The older a render is, the smaller its render age is.
     * This is used in the Viewer keep and order on the render requests, even though each request runs concurrently of another.
     * This is not used by playback since in playback the ordering is controlled by the frame number.
     **/
    AbortableRenderInfo(bool canAbort,
                        U64 age);

    /**
     * @brief Same as AbortableRenderInfo(true, 0)
     **/
    AbortableRenderInfo();

public:
    // public constructors

    // Note: when switching to C++11, we can add variadic templates:
    //template<typename ... T>
    //static AbortableRenderInfoPtr create( T&& ... all ) {
    //    return AbortableRenderInfoPtr( new AbortableRenderInfo( std::forward<T>(all)... ) );
    //}

    static AbortableRenderInfoPtr create(bool canAbort,
                                                         U64 age)
    {
        return AbortableRenderInfoPtr( new AbortableRenderInfo(canAbort, age) );
    }

    static AbortableRenderInfoPtr create()
    {
        return AbortableRenderInfoPtr( new AbortableRenderInfo() );
    }

    ~AbortableRenderInfo();

    // Is this render abortable ?
    bool canAbort() const;

    // Is this render aborted ? This is extremely fast as it just dereferences an atomic integer
    bool isAborted() const;

    /**
     * @brief Set this render as aborted, cannot be reversed. This is call when the function GenericSchedulerThread::abortThreadedTask() is called
     **/
    void setAborted();

    /**
     * @brief Get the render age. The render age identifies one single frame render in the Viewer. The older a render is, the smaller its render age is.
     * This is used in the Viewer keep and order on the render requests, even though each request runs concurrently of another.
     * This is not used by playback since in playback the ordering is controlled by the frame number.
     **/
    U64 getRenderAge() const;

    /**
     * @brief A number unique to this render request and larger than that of every request
     * created before it, whatever kind of render it is (viewer, playback, writer, preview...).
     * Never 0. Unlike the render age, it orders requests of different kinds against each other.
     **/
    U64 getRenderSequence() const;

    /**
     * @brief The sequence number of the most recently created render request, 0 if none was
     * created yet.
     **/
    static U64 getLatestRenderSequence();

    /**
     * @brief Records that this render now holds the nodes it reads, past any wait for their
     * queued edits to apply, so an edit queued from here on is one it does not read. MT-safe.
     **/
    void markStarted();

    /**
     * @brief The largest sequence of a render that called markStarted(), 0 if none did.
     **/
    static U64 getLatestStartedRenderSequence();

    /**
     * @brief Marks this render as replaced by a newer request for the same output, such as a
     * viewer request for another frame. Unlike setAborted() it does not stop the render: the
     * viewer may still let it finish for feedback while scrubbing. Cannot be reversed.
     **/
    void setSuperseded();

    /**
     * @brief True once setSuperseded() was called. A superseded render reports nothing about
     * the frame it renders, since the user has moved on from it.
     **/
    bool isSuperseded() const;

    /**
     * @brief Lets a progressive renderer return a partial frame for this request instead of
     * rendering to convergence; the requester then asks again until the frame converges. Set by
     * the viewer on current-frame and playback requests, never on writers or previews.
     **/
    void setAcceptsRefinement();

    bool acceptsRefinement() const;

    /**
     * @brief Marks this request as a frame of the viewer's playback. A renderer that refines returns at most one
     * pass for it, and only where it is set to show playback that way; the viewer asks for no pass after it.
     **/
    void setPlaybackFrame();

    bool isPlaybackFrame() const;

    /**
     * @brief Called by a renderer that returned a partial frame under acceptsRefinement(), so the
     * requester knows the output is not final and must not be cached. Cannot be reversed. The
     * source's output and the outputs of the nodes downstream of it count as refining. samples and
     * targetSamples are what the pass holds and what the final frame will, -1 where unknown; a later
     * call for the same source replaces them.
     **/
    void markRefining(const Node* source,
                      int samples = -1,
                      int targetSamples = -1);

    bool isRefining() const;

    // Whether node itself returned a partial pass in this request, marked through markRefining(node).
    bool isRefiningSource(const Node* node) const;

    // The counts node gave markRefining() in this request; false where it marked none.
    bool refiningSamples(const Node* node,
                         int* samples,
                         int* targetSamples) const;

    // Whether effect's output in this request is not final: effect or a node upstream of it was marked refining.
    bool isRefiningOutputOf(const EffectInstance* effect) const;

    /**
     * @brief Registers the thread as part of this render request. Whenever AbortableThread::setAbortInfo is called, the thread is automatically registered
     * in this class as to be part of this render. This is used to monitor running threads for a specific render and to know if a thread has stalled when
     * the user called setAborted()
     * The thread must be unregistered before it is destroyed; AbortableThread's destructor does it.
     **/
    void registerThreadForRender(AbortableThread* thread);

    /**
     * @brief Unregister the thread as part of this render, returns true
     * if it was registered and found.
     * This is called whenever a thread calls cleanupTLSForThread(), i.e:
     * when its processing is finished.
     **/
    bool unregisterThreadForRender(AbortableThread* thread);

    /**
     * @brief Describes the threads of this render that are inside an action of a node, for the
     * stalled-render report. Returns false, leaving report untouched, when there is nothing to
     * report: no thread is registered, none is inside a node action, or one is inside a reader or
     * writer, whose file IO may legitimately take long without abort callbacks.
     **/
    bool getStallReport(std::string* report) const;

    // Terminates every registered thread. See AbortableThread::killThread() for the dangers.
    void killRegisteredThreads();

    /**
     * @brief Keeps object alive until this render is destroyed, so that what a node keeps for
     * one render is released when the render ends.
     **/
    void keepAliveWithRender(const std::shared_ptr<void>& object);

private:

    std::unique_ptr<AbortableRenderInfoPrivate> _imp;
};

/**
 * @brief The requests of the two viewer textures whose refining pass was shown and whose next pass is not asked for
 * yet. Holds them strongly: the render that showed a pass lets go of its request as soon as the frame is on screen,
 * often before the follow-up runs, and a request nothing holds any more still wants its next pass. Not thread safe.
 **/
class RefinementFollowUp {
public:
    /**
     * @brief Notes that the pass of info for textureIndex was shown. Returns true when no follow-up was pending, in
     * which case the caller schedules one call to take().
     **/
    bool note(int textureIndex, const AbortableRenderInfoPtr& info);

    /**
     * @brief Clears what was noted, returning whether any of it is still the latest request of its texture.
     **/
    bool take();

private:
    AbortableRenderInfoPtr _pending[2];
    bool _scheduled = false;
};

NATRON_NAMESPACE_EXIT

#endif // ABORTABLERENDERINFO_H
