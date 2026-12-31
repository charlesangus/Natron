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

#ifndef Engine_BezierCP_h
#define Engine_BezierCP_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <set>
#include <string>
#include <utility>

#include "Global/Macros.h"

#include "Global/GlobalDefines.h"

#include "Engine/EngineFwd.h"
#include "Engine/RippleEditKeys.h"
#include "Engine/ViewIdx.h"

#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER

class ContentHasher;

/**
 * @class A Bezier is an animated control point of a Bezier. It is the starting point
 * and/or the ending point of a bezier segment. (It would correspond to P0/P3).
 * The left bezier point/right bezier point we refer to in the functions below
 * are respectively the P2 and P1 point.
 *
 * Note on multi-thread:
 * All getters or const functions can be called in any thread, that is:
 * - The GUI thread (main-thread)
 * - The render thread
 * - The serialization thread (when saving)
 *
 * Setters or non-const functions can exclusively be called in the main-thread (Gui thread) to ensure there is no
 * race condition whatsoever.

 * More-over the setters must be called ONLY by the Bezier class which is the class handling the thread safety.
 * That's why non-const functions are private.
 **/
struct BezierCPPrivate;
class BezierCP
{
    ///This is the unique class allowed to call the setters.
    friend class Bezier;

public:
    BezierCP();

    BezierCP(const BezierCP & other);

    BezierCP(const BezierPtr& curve);

    virtual ~BezierCP();

    CurvePtr getXCurve() const;
    CurvePtr getYCurve() const;
    CurvePtr getLeftXCurve() const;
    CurvePtr getLeftYCurve() const;
    CurvePtr getRightXCurve() const;
    CurvePtr getRightYCurve() const;

    void clone(const BezierCP & other);

    void setPositionAtTime(bool useGuiCurves, double time, double x, double y);

    void setLeftBezierPointAtTime(bool useGuiCurves, double time, double x, double y);

    void setRightBezierPointAtTime(bool useGuiCurves, double time, double x, double y);

    void setBroken(bool useGuiCurves, bool broken);

    void setStaticPosition(bool useGuiCurves, double x, double y);

    /**
     * @brief Sets the override of the GUI side, and of the internal side too when !useGuiCurves.
     * A null override clears it.
     **/
    void setPositionOverride(bool useGuiCurves, int component, const KnobValueOverridePtr& valueOverride);

    /**
     * @brief Pairs this feather point with its control point: on an axis the feather has no
     * override of its own, it moves by as much as the control point's override moves that.
     **/
    void setOverrideLeader(const BezierCPPtr& controlPoint);

    void setLeftBezierStaticPosition(bool useGuiCurves, double x, double y);

    void setRightBezierStaticPosition(bool useGuiCurves, double x, double y);

    void removeKeyframe(bool useGuiCurves, double time);

    void removeAnimation(bool useGuiCurves, double currentTime);

    ///returns true if a keyframe was set
    bool cuspPoint(bool useGuiCurves, double time, ViewIdx view, bool autoKeying, const RippleEditKeys& ripple, const std::pair<double, double>& pixelScale);

    /// returns true if a keyframe was set. transform is the curve's at time: the caller reads it
    /// before taking itemMutex, because composing it may lock that mutex.
    bool smoothPoint(bool useGuiCurves, double time, ViewIdx view, bool autoKeying, const RippleEditKeys& ripple, const Transform::Matrix3x3& transform, const std::pair<double, double>& pixelScale);

    virtual bool isFeatherPoint() const
    {
        return false;
    }

    bool equalsAtTime(bool useGuiCurves, double time, ViewIdx view, const BezierCP & other) const;

    bool getPositionAtTime(bool useGuiCurves, double time, ViewIdx view, double* x, double* y) const;

    bool getLeftBezierPointAtTime(bool useGuiCurves, double time, ViewIdx view, double* x, double* y, bool reAlign = true) const;

    bool getRightBezierPointAtTime(bool useGuiCurves, double time, ViewIdx view, double *x, double *y, bool reAlign = true) const;

    bool getBroken(bool useGuiCurves = true) const;

    bool hasKeyFrameAtTime(bool useGuiCurves, double time) const;

    void getKeyframeTimes(bool useGuiCurves, std::set<double>* times) const;

    /**
     * @brief See Curve::getKeyFrameTimesAround().
     **/
    void getKeyframeTimesAround(bool useGuiCurves, double time, int reach, double* before, double* after) const;

    void getKeyFrames(bool useGuiCurves, std::list<std::pair<double, KeyframeTypeEnum> >* keys) const;

    int getKeyFrameIndex(bool useGuiCurves, double time) const;

    void setKeyFrameInterpolation(bool useGuiCurves, KeyframeTypeEnum interp, int index);

    double getKeyframeTime(bool useGuiCurves, int index) const;

    int getKeyframesCount(bool useGuiCurves) const;

    int getControlPointsCount() const;

    /**
     * @brief Pointer to the bezier holding this control point. This is not protected by a mutex
     * since it never changes.
     **/
    BezierPtr getBezier() const;

    /**
     * @brief Returns whether a tangent handle is nearby the given coordinates.
     * That is, this function a number indicating
     * if the given coordinates are close to the left control point (P2, ret = 0) or the right control point(P1, ret = 1).
     * If it is not close to any tangent, -1 is returned.
     * This function can also return the tangent of a feather point, to find out if the point is a feather point call
     * isFeatherPoint() on the returned control point. Main thread only.
     **/
    int isNearbyTangent(bool useGuiCurves, double time, ViewIdx view, double x, double y, double acceptance) const;

    SequenceTime getOffsetTime() const;

    void cloneInternalCurvesToGuiCurves();

    void cloneGuiCurvesToInternalCurves();

    /**
     * @brief Copies the GUI curves, static positions, broken flag, track link and offsets of other,
     * which are never behind its internal ones, onto this point's GUI copy, and onto its internal
     * state too when alsoInternal is true.
     **/
    void cloneGuiState(const BezierCP& other, bool alsoInternal);

    /**
     * @brief Mirrors the internal keyframe at time, or its absence, and its neighbours onto the
     * GUI curves (see Curve::copyKeyFrameFrom()), along with the static positions. The GUI
     * curves must otherwise equal the internal ones.
     **/
    void cloneInternalCurvesToGuiCurvesAtTime(double time);

    /**
     * @brief The reverse of cloneInternalCurvesToGuiCurvesAtTime().
     **/
    void cloneGuiCurvesToInternalCurvesAtTime(double time);

    /**
     * @brief Appends the state renders read: the internal curves and static positions of the
     * point and its tangents, and whether the tangents are broken. The GUI copies are left out
     * since they only reach renders once copied to the internal ones.
     **/
    void appendContentHash(ContentHasher& h) const;

    /**
     * @brief Whether the point follows a track. A linked point evaluates to the track's centre
     * plus the offsets taken at the link time, for the point and both tangents; its own
     * animation is kept but ignored until it is unlinked. Renders follow the internal link: a
     * link or unlink made during one changes the GUI copy's alone until it is written back. The
     * other track-link getters read the GUI copy's.
     **/
    bool isLinkedToTrack(bool useGuiCurves = true) const;

    /**
     * @brief The live override of the point's x (component 0) or y (component 1) on one side,
     * or null. An override replaces the keyed or track-linked position, and moves both tangents
     * with the point. It is never saved and not part of the keys. A feather point following its
     * control point's override has none of its own.
     **/
    KnobValueOverridePtr getPositionOverride(bool useGuiCurves, int component) const;

    bool hasPositionOverride(bool useGuiCurves = true) const;

    // True when an axis of the point is replaced outright; additive axes stay editable.
    bool hasReplacingPositionOverride(bool useGuiCurves = true) const;

    /**
     * @brief Advanced, after the write, whenever any point's link on either side starts or stops
     * following a track, so that a count of linked points kept against it stays exact.
     **/
    static U64 getTrackLinkEpoch();

    /**
     * @brief The linked track when it can be followed: it still exists, belongs to its tracker
     * and the tracker node is active. Null otherwise.
     **/
    TrackMarkerPtr getResolvedTrack(bool useGuiCurves = true) const;

    /**
     * @brief The linked track object while it is alive, resolvable or not. Null otherwise.
     **/
    TrackMarkerPtr getLinkedTrack() const;

    /**
     * @brief The tracker node's fully qualified name and the track's script name, read from the
     * track when it is alive so renames are followed. Empty when unlinked.
     **/
    std::string getTrackLinkTrackerName() const;
    std::string getTrackLinkTrackName() const;

    /**
     * @brief The centre the point is evaluated against at time: the track's when resolved, the
     * last known one otherwise. Returns false when unlinked.
     **/
    bool getTrackLinkCentre(double time, double* x, double* y) const;

    /**
     * @brief Keeps the centre used while the track cannot be resolved up to date: while it
     * resolves, the track's centre at time; when it stops resolving, the centre at time of the
     * track object if it is still alive, else the last one kept. Returns true when the link's
     * state changed.
     **/
    bool updateTrackLinkState(double time);

    /**
     * @brief Points an unresolved link (as loaded) at marker, keeping its offsets. Does nothing
     * when unlinked.
     **/
    void resolveTrackLink(const TrackMarkerPtr& marker);

    void toSerialization(Serialization::BezierCPSerialization* serialization) const;

    /**
     * @brief Sets the point, and its GUI copy, to the saved state.
     **/
    void fromSerialization(const Serialization::BezierCPSerialization& serialization);

    // The stored or track-linked position, before any override: where the point's own keys put it.
    bool getUnoverriddenPositionAtTime(bool useGuiCurves, double time, double* x, double* y) const;

private:
    /**
     * @brief Links the point to marker, taking the offsets of its values from the track's
     * centre at time: of the GUI copy's alone when useGuiCurves, else of both sides.
     * Bezier::linkPointToTrack() calls it for both the point and its feather point.
     **/
    void linkToTrack(const TrackMarkerPtr& marker, double time, bool useGuiCurves);

    /**
     * @brief Drops the link, of the GUI copy alone when useGuiCurves; the point evaluates from
     * its own animation again.
     **/
    void unlinkFromTrack(bool useGuiCurves);

    // The point's own value, ignoring any link. which: 0 position, 1 left, 2 right.
    bool getStoredPointAtTime(bool useGuiCurves, int which, double time, double* x, double* y) const;

    // How far the overrides, its own or the ones it follows, move the point at time; false
    // when it has none.
    bool getOverrideOffsetAtTime(bool useGuiCurves, double time, double* dx, double* dy) const;

    // The part of that offset the additive overrides add, so the setters can store a value
    // that composes back to the one given; false when none applies.
    bool getAdditiveOffsetAtTime(bool useGuiCurves, double time, double* dx, double* dy) const;

    // A value set without a time stands for the current frame.
    double getCurrentTimeOrZero() const;

    // Updates the link offsets for a value set at time, and keys the stored curves with their
    // own value there so the keyframe layout matches the other points.
    void setLinkedPointAtTime(bool useGuiCurves, int which, double time, double x, double y);

    // Updates the link offsets for a value set without a time, against the current frame's centre.
    void setLinkedStaticPoint(bool useGuiCurves, int which, double x, double y);

    std::unique_ptr<BezierCPPrivate> _imp;
};

typedef std::list<BezierCPPtr> BezierCPs;

NATRON_NAMESPACE_EXIT

#endif // Engine_BezierCP_h
