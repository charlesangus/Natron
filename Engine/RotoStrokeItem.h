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

#ifndef Engine_RotoStrokeItem_h
#define Engine_RotoStrokeItem_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

// clang-format off
CLANG_DIAG_OFF(deprecated-declarations)
#include <QObject>
#include <QMutex>
#include <QMetaType>
CLANG_DIAG_ON(deprecated-declarations)
// clang-format on

#include "Global/GlobalDefines.h"
#include "Engine/FitCurve.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @class A base class for all items made by the roto context
 **/


/**
 * @class Base class for all strokes
 **/
struct RotoStrokeItemPrivate;
class RotoStrokeItem
    : public RotoDrawableItem
{
public:
    RotoStrokeItem(RotoStrokeType type,
                   const RotoCurveContextPtr& context,
                   const std::string& name,
                   const RotoLayerPtr& parent);

    virtual ~RotoStrokeItem();


    RotoStrokeType getBrushType() const;

    bool isEmpty() const;

    /**
     * @brief Appends to the paint stroke the raw points list.
     * @returns True if the number of points is > 1
     **/
    bool appendPoint(bool newStroke, const RotoPoint& p);

    void addStroke(const CurvePtr& xCurve,
                   const CurvePtr& yCurve,
                   const CurvePtr& pCurve);

    /**
     * @brief Returns true if the stroke should be removed
     **/
    bool removeLastStroke(CurvePtr* xCurve,
                          CurvePtr* yCurve,
                          CurvePtr* pCurve);

    std::vector<cairo_pattern_t*> getPatternCache() const;
    void updatePatternCache(const std::vector<cairo_pattern_t*>& cache);

    double renderSingleStroke(const RectD& rod,
                              const std::list<std::pair<Point, double>>& points,
                              unsigned int mipmapLevel,
                              double par,
                              const ImageLayerDesc& components,
                              ImageBitDepthEnum depth,
                              double distToNext,
                              ImagePtr* wholeStrokeImage);

    bool getMostRecentStrokeChangesSinceAge(double time,
                                            int lastAge,
                                            int lastMultiStrokeIndex,
                                            std::list<std::pair<Point, double> >* points,
                                            RectD* pointsBbox,
                                            RectD* wholeStrokeBbox,
                                            int* newAge,
                                            int* strokeIndex);

    RectD getWholeStrokeRoDWhilePainting() const;

    void setStrokeFinished();


    virtual void clone(const RotoItem* other) OVERRIDE FINAL;

    void toSerialization(Serialization::RotoStrokeItemSerialization* serialization) const;

    /**
     * @brief The item must have been created with the brush type the serialization holds.
     **/
    void fromSerialization(const Serialization::RotoStrokeItemSerialization& serialization);

    virtual RectD getBoundingBox(double time, bool useGuiCurves) const OVERRIDE FINAL;

    /**
     * @brief bbox is in canonical coords. With settledOnly, the last point of the last stroke is
     * left out with the segment that reaches it: the next appendPoint() moves that point's tangent
     * and so reshapes the segment, while everything before it keeps its shape. A last stroke of a
     * single point keeps it: that press point is where the grown stroke lays its first dab.
     **/
    void evaluateStroke(unsigned int mipmapLevel, double time,
                        std::list<std::list<std::pair<Point, double>>>* strokes,
                        RectD* bbox = 0,
                        bool settledOnly = false) const;

    /**
     * @brief As evaluateStroke(), without copying the sub-strokes: one that did not change since the
     * last call is the same list, which nothing changes.
     **/
    void evaluateSharedStroke(unsigned int mipmapLevel, double time,
                              std::vector<std::shared_ptr<const std::list<std::pair<Point, double>>>>* strokes,
                              RectD* bbox = 0,
                              bool settledOnly = false) const;

    std::list<CurvePtr> getXControlPoints() const;
    std::list<CurvePtr> getYControlPoints() const;

protected:
    virtual void appendGeometryContentHash(ContentHasher& h) const OVERRIDE;

private:

    RectD computeBoundingBox(double time) const;

    RectD computeBoundingBoxInternal(double time, const Transform::Matrix3x3& transform) const;

    std::unique_ptr<RotoStrokeItemPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RotoStrokeItem_h
