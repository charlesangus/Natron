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

#ifndef Engine_Nodes_Particles_PopForceCommon_h
#define Engine_Nodes_Particles_PopForceCommon_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoIndexMap.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Particles/PopGpuForm.h"

#define kPopForceParamEnable "enable"
#define kPopForceParamGroup "group"
#define kPopForceParamScaleAttribute "scaleAttribute"

NATRON_NAMESPACE_ENTER

/** @brief Whether a force node adds to force or edits v directly. */
enum PopForceWritesEnum {
    ePopForceWritesForce = 0,
    ePopForceWritesVelocity,
};

/** @brief The controls every force node shares; the defaults are the knobs' defaults. */
struct PopForceCommonParams {
    // Off leaves every point as it is.
    bool enable = true;
    // A point group pattern (see geoSelectElements()); blank selects every point.
    std::string group;
    // A numeric point attribute with one component that multiplies each point's effect; blank for none.
    std::string scaleAttribute;
};

struct PopForceResult {
    // Selected points with a mass of 0 or less, which take no force.
    GeoIndex massless = 0;
    // Why the node did nothing, when it is not an error.
    std::string info;
};

/** @brief What a force node's per-point function reads of one selected point. */
struct PopForcePoint {
    GeoIndex index = 0;
    GeoOffset offset = 0;
    std::array<double, 3> position { 0., 0., 0. };
    // The point's v. With ePopForceWritesVelocity it is the tuple being written.
    const float* velocity = nullptr;
    // 1 when the points have no mass attribute.
    float mass = 1.f;
    // The scale attribute's value, 1 without one.
    double scale = 1.;
};

namespace PopForceCommon {
/**
 * @brief Adds v and force (float vectors, zero) where absent. False with @p error set when v,
 * force or mass exists with another type than GeoParticles reads.
 **/
bool preparePoints(GeoDetailBuilder& builder,
                   std::string* error);

/**
 * @brief The points @p params selects, one flag per point offset, and when it names a scale
 * attribute that attribute's value per offset into @p scales (left empty otherwise). False with
 * @p error set for a malformed group pattern or a scale attribute that is absent, not numeric or
 * has more than one component.
 **/
bool selectPoints(const GeoDetail& detail,
                  const PopForceCommonParams& params,
                  GeoElementMask* mask,
                  std::vector<double>* scales,
                  std::string* error);

template <typename T>
GeoPageView<T>
readPage(const GeoAttribute& attribute,
         std::size_t page)
{
    const GeoPage& p = *attribute.values().page(page);

    return GeoPageView<T> { page, page << kGeoPageBits, attribute.pageElementCount(page), attribute.tupleSize(), p.isConstant(),
                            reinterpret_cast<const T*>(p.data()) };
}

/** @brief Whether any offset of the page is set in @p mask. */
bool pageSelected(const GeoElementMask& mask,
                  std::size_t page);

/**
 * @brief The GPU form of a force node: PopGpu::record() of @p dispatch selecting common.group
 * and scaled by common.scaleAttribute. Records nothing when common.enable is false.
 **/
ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                gpu::GpuRecordContext& context,
                                const PopForceCommonParams& common,
                                PopGpuDispatch dispatch,
                                std::string* error);
} // namespace PopForceCommon

/**
 * @brief popForceApply() over points already prepared with preparePoints() and selected with
 * selectPoints(), for a node that reads @p mask and @p scales itself before applying.
 **/
template <typename F>
void
popForceApplySelected(GeoDetailBuilder& builder,
                      PopForceWritesEnum writes,
                      const GeoElementMask& mask,
                      const std::vector<double>& scales,
                      F&& f,
                      PopForceResult* result)
{
    static_assert(GeoIndexMap::kPageShift == (int)kGeoPageBits, "point pages and attribute pages must line up");

    const bool writesForce = writes == ePopForceWritesForce;
    GeoAttribute* out = builder.attributeForWriting(eGeoAttribClassPoint, writesForce ? kGeoParticleAttrForce : kGeoParticleAttrVelocity);
    if (!out) {
        return;
    }
    out->makePageTableUnique();
    const GeoDetail& detail = builder.detail();
    const GeoAttribute& position = detail.position();
    const bool wide = detail.pointPrecision64();
    const GeoAttribute* velocity = writesForce ? detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrVelocity) : out;
    const GeoAttribute* mass = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrMass);
    const GeoIndexMap& map = detail.pointMap();
    const std::size_t pages = (std::size_t)map.pageCount();
    std::vector<GeoIndex> massless(pages, 0);

    geoParallelFor(pages, [&](std::size_t page) {
        if (!PopForceCommon::pageSelected(mask, page)) {
            return;
        }
        float* o = out->pageForWriting<float>(page);
        const GeoPageView<float> v = writesForce ? PopForceCommon::readPage<float>(*velocity, page) : GeoPageView<float> {};
        const GeoPageView<float> m = mass ? PopForceCommon::readPage<float>(*mass, page) : GeoPageView<float> {};
        const GeoPageView<float> p32 = wide ? GeoPageView<float> {} : PopForceCommon::readPage<float>(position, page);
        const GeoPageView<double> p64 = wide ? PopForceCommon::readPage<double>(position, page) : GeoPageView<double> {};
        GeoIndex skipped = 0;
        map.forEachLiveRunInPage((GeoOffset)page, [&](GeoIndex first, GeoOffset offset, GeoOffset count) {
            for (GeoOffset k = 0; k < count; ++k) {
                const std::size_t pointOffset = (std::size_t)(offset + k);
                if (!mask[pointOffset]) {
                    continue;
                }
                const std::size_t i = pointOffset & kGeoPageMask;
                PopForcePoint point;
                point.index = first + (GeoIndex)k;
                point.offset = (GeoOffset)pointOffset;
                point.mass = mass ? *m.tuple(i) : 1.f;
                if (writesForce && !(point.mass > 0.f)) {
                    ++skipped;
                    continue;
                }
                for (int c = 0; c < 3; ++c) {
                    point.position[(std::size_t)c] = wide ? p64.tuple(i)[c] : (double)p32.tuple(i)[c];
                }
                float* tuple = o + 3 * i;
                point.velocity = writesForce ? v.tuple(i) : tuple;
                point.scale = scales.empty() ? 1. : scales[pointOffset];
                f(point, tuple);
            }
        });
        massless[page] = skipped; }, 2);

    if (result) {
        for (GeoIndex count : massless) {
            result->massless += count;
        }
    }
} // popForceApplySelected

/**
 * @brief Runs @p f(point, out) over the live points @p common selects, page by page in parallel,
 * where out is the point's force tuple (ePopForceWritesForce) or its v tuple
 * (ePopForceWritesVelocity), three floats @p f may change. Every point's result depends on that
 * point alone, so the result does not depend on the number of threads. With writes on force, a
 * point whose mass is 0 or less is skipped and counted in result->massless. Does nothing when
 * common.enable is false. False with @p error set as preparePoints() and selectPoints() fail.
 **/
template <typename F>
bool
popForceApply(GeoDetailBuilder& builder,
              const PopForceCommonParams& common,
              PopForceWritesEnum writes,
              F&& f,
              PopForceResult* result,
              std::string* error)
{
    if (!common.enable) {
        return true;
    }
    if (!PopForceCommon::preparePoints(builder, error)) {
        return false;
    }
    GeoElementMask mask;
    std::vector<double> scales;
    if (!PopForceCommon::selectPoints(builder.detail(), common, &mask, &scales, error)) {
        return false;
    }
    popForceApplySelected(builder, writes, mask, scales, std::forward<F>(f), result);

    return true;
} // popForceApply

/**
 * @brief A force node for the body of a particle solver: Enable, Group and Scale Attribute on
 * top of its own controls, and the messages its result calls for.
 **/
class PopForceNode
    : public NativeEffectBase {
public:
    typedef std::function<bool(GeoDetailBuilder& builder, PopForceResult* result, std::string* error)> ApplyFunc;

protected:
    explicit PopForceNode(NodePtr node);
    virtual ~PopForceNode();

    /**
     * @brief Adds Enable, Group and Scale Attribute to @p page. @p what says what the node applies,
     * as in "the force". @p scaleToolTip replaces Scale Attribute's tooltip for a node whose scale
     * is not a multiplier; empty keeps the shared one.
     **/
    void addCommonKnobs(const KnobPagePtr& page,
                        const QString& what,
                        const QString& scaleToolTip = QString());

    PopForceCommonParams readCommonParams(double time,
                                          ViewSpec view) const WARN_UNUSED_RETURN;

    /**
     * @brief PopGpuForm::gpuFormRuns() for a node whose GPU form recordGpu() runs with any of
     * its own parameters: false when the group pattern names point numbers.
     **/
    bool commonGpuFormRuns(double time,
                           ViewSpec view,
                           std::string* reason) const WARN_UNUSED_RETURN;

    /** @brief The project's frame rate, 0 when there is no project. */
    double framesPerSecond() const WARN_UNUSED_RETURN;

    /**
     * @brief The node's renderGeometry(): runs @p apply over a copy of input 0, then shows a
     * warning for massless points, the result's info, or nothing.
     **/
    StatusEnum renderForce(const GeoRenderActionArgs& args,
                           const ApplyFunc& apply,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage) WARN_UNUSED_RETURN;

private:
    KnobBoolWPtr _enable;
    KnobStringWPtr _group;
    KnobStringWPtr _scaleAttribute;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_PopForceCommon_h
