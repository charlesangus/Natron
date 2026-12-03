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

#ifndef Engine_Nodes_Deep_DeepMatteOpBase_h
#define Engine_Nodes_Deep_DeepMatteOpBase_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cmath>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <QString>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Nodes/Deep/DeepColorOpBase.h"
#include "Engine/Nodes/Deep/DeepReadWorker.h"
#include "Engine/Nodes/NonTrappingMath.h"

#define kDeepMatteOpParamOutput "output"
#define kDeepMatteOpDefaultOutputLayer "deepMatte"
#define kDeepMatteOpParamOperation "operation"
#define kDeepMatteOpParamSelection "selection"
#define kDeepMatteOpParamTransformOrder "transformOrder"
#define kDeepMatteOpParamRotateOrder "rotateOrder"
#define kDeepMatteOpParamTranslate "translate"
#define kDeepMatteOpParamRotate "rotate"
#define kDeepMatteOpParamScale "scale"
#define kDeepMatteOpParamUniformScale "uniformScale"
#define kDeepMatteOpParamSkew "skew"
#define kDeepMatteOpParamPivot "pivot"
#define kDeepMatteOpParamSampleArea "sampleArea"
#define kDeepMatteOpParamDeepPick "deepPick"

NATRON_NAMESPACE_ENTER

enum DeepMatteOperationEnum {
    eDeepMatteOperationReplace = 0,
    eDeepMatteOperationUnion,
    eDeepMatteOperationMask,
    eDeepMatteOperationStencil,
    eDeepMatteOperationOut,
    eDeepMatteOperationMin,
    eDeepMatteOperationMax,
};

enum DeepMatteSampleAreaEnum {
    eDeepMatteSampleAreaClosest = 0,
    eDeepMatteSampleAreaFurthest,
};

namespace DeepMatteMath {
/**
 * @brief The output channel's unpremultiplied value input combined with matte by operation.
 **/
inline double
combine(DeepMatteOperationEnum operation,
        double input,
        double matte)
{
    switch (operation) {
    case eDeepMatteOperationUnion:
        return sumOrInfinity(input, differenceOrInfinity(matte, productOrInfinity(input, matte)));
    case eDeepMatteOperationMask:
        return productOrInfinity(input, matte);
    case eDeepMatteOperationStencil:
        return productOrInfinity(input, differenceOrInfinity(1., matte));
    case eDeepMatteOperationOut:
        return productOrInfinity(differenceOrInfinity(1., input), matte);
    case eDeepMatteOperationMin:
        return std::isless(matte, input) ? matte : input;
    case eDeepMatteOperationMax:
        return std::isgreater(matte, input) ? matte : input;
    case eDeepMatteOperationReplace:
    default:
        return matte;
    }
}
} // namespace DeepMatteMath

/**
 * @brief The matte of a DeepMatteOpBase node over one render, its knobs read once before the
 * render starts. It is called concurrently from several threads, so it must not change once built.
 **/
class DeepMatteSource {
public:
    virtual ~DeepMatteSource()
    {
    }

    /**
     * @brief The matte at a sample whose input data is data: the input data layer's first three
     * channels, or the input data channel followed by two zeros, divided by the sample's alpha
     * when the unpremult switch is on. A channel the layer lacks reads as zero.
     **/
    virtual double matte(const double data[3]) const = 0;

    /**
     * @brief The value an output channel combines with, colorIndex being its index within its
     * layer, 0 to 2: the matte itself unless the node shapes it per channel.
     **/
    virtual double channelMatte(double matte,
                                int colorIndex) const
    {
        Q_UNUSED(colorIndex);

        return matte;
    }
};

typedef std::unique_ptr<const DeepMatteSource> DeepMatteSourcePtr;

/**
 * @brief How a DeepMatteOpBase node names its input data knob and the unpremult switch below it.
 * A single-channel node picks one channel; the others pick a layer and read its first three.
 * defaultLayer is the layer a layer knob starts on, empty for None; missingLayerHint follows the
 * error shown when the Source lacks the chosen layer.
 **/
struct DeepMatteDataSpec {
    std::string name;
    QString label;
    QString hint;
    std::string unpremultName;
    QString unpremultLabel;
    QString unpremultHint;
    bool singleChannel;
    std::string defaultLayer;
    QString missingLayerHint;
};

/**
 * @brief The base of the deep matte nodes: a subclass computes a matte from each sample's input
 * data, and the Output channels of the sample are replaced by it or combined with it by Operation.
 * Unpremult, the masks and Mix then apply as in DeepColorOpBase.
 *
 * A missing input data layer or channel shows an error and passes the Source through. Output
 * defaults to deepMatte.alpha, and an Output layer the Source lacks is added, starting at zero.
 **/
class DeepMatteOpBase
    : public DeepColorOpBase {
public:
    explicit DeepMatteOpBase(NodePtr node);

    virtual ~DeepMatteOpBase();

    /**
     * @brief Picks the deep sample at the pixel holding the canonical position (x, y) at time and
     * view. The Source is rendered there on a worker thread, aborting the pick still running; the
     * sample Sample Area names then has its input data, read as the matte reads it, passed to
     * applyDeepPick() on the main thread, in one undo step.
     *
     * Nothing changes when the node has no Deep Pick, the input data cannot be resolved, the Source
     * has no deep data or no sample there, or, by the time the read is done, a newer pick was asked
     * for or the node, its Sample Area or its inputs were edited. Main thread only.
     **/
    void requestDeepPick(double x,
                         double y,
                         double time,
                         ViewIdx view);

    /**
     * @brief Whether the last pick requestDeepPick() started has not finished yet.
     **/
    bool isDeepPickPending() const WARN_UNUSED_RETURN;

    /**
     * @brief The input data of the sample area picks among samples, whose channels are named by
     * channelNames: the closest sample has the smallest Z, the furthest the largest, ZBack breaking
     * a tie and samples with no depth skipped. data receives the channels dataNames lists, divided
     * by the sample's alpha when unpremult is on and that alpha is not zero, then zeros up to three.
     * A channel the samples lack reads as zero.
     *
     * Returns false, leaving data untouched, when no sample has a depth.
     **/
    static bool pickedSampleData(const std::vector<std::string>& channelNames,
                                 const std::vector<DeepSample>& samples,
                                 const std::vector<std::string>& dataNames,
                                 DeepMatteSampleAreaEnum area,
                                 bool unpremult,
                                 std::array<double, 3>* data);

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE;

    virtual void quitBackgroundWork(bool blocking) OVERRIDE;

protected:
    virtual DeepMatteDataSpec matteDataSpec() const = 0;

    /**
     * @brief Creates the matte's own knobs on page, below Operation.
     **/
    virtual void initializeMatteKnobs(const KnobPagePtr& page) = 0;

    /**
     * @brief The matte at time and view, its knobs read once.
     **/
    virtual DeepMatteSourcePtr makeMatteSource(double time, ViewIdx view) const = 0;

    /**
     * @brief The knobs of a selection: a 3D transform placing a unit shape or a noise field in
     * the space of the input data.
     **/
    struct SelectionKnobs {
        KnobChoiceWPtr transformOrder;
        KnobChoiceWPtr rotateOrder;
        KnobDoubleWPtr translate;
        KnobDoubleWPtr rotate;
        KnobDoubleWPtr scale;
        KnobDoubleWPtr uniformScale;
        KnobDoubleWPtr skew;
        KnobDoubleWPtr pivot;
    };

    /**
     * @brief Creates the Selection group on page, open, holding the selection's knobs.
     **/
    KnobGroupPtr createSelectionKnobs(const KnobPagePtr& page,
                                      SelectionKnobs* knobs);

    /**
     * @brief The matrix taking input data positions into the selection's own space at time:
     * the inverse of the selection's transform, nullopt when that is singular.
     **/
    static std::optional<GeoMatrix4> selectionInverseAt(const SelectionKnobs& knobs,
                                                        double time);

    /**
     * @brief Whether a change of a picked-colour knob for reason comes from a pick or a typed
     * value, rather than from a project load, a time change, a reset or an undo or redo, which
     * restore the picked value without moving the knobs it drives: an undo or redo restores
     * those from its own record.
     **/
    bool isColourPickChange(ValueChangedReasonEnum reason) const;

    /**
     * @brief Creates Sample Area and Deep Pick on page. A point picked in a viewer with Deep Pick on
     * reads the Source's deep samples there and calls applyDeepPick(); pickHint tells what it sets.
     **/
    void createDeepPickKnobs(const KnobPagePtr& page,
                             const QString& pickHint);

    /**
     * @brief Sets the node's knobs from a picked sample's input data. It runs inside one undo
     * step, so every knob it sets is to be recorded with recordKnobEdit() before it changes.
     * Only nodes that call createDeepPickKnobs() are ever asked to.
     **/
    virtual void applyDeepPick(const std::array<double, 3>& data,
                               double time);

private:
    struct PickRequest {
        U64 serial = 0;
        U64 edits = 0;
        U64 hash = 0;
        double x = 0.;
        double y = 0.;
        double time = 0.;
        ViewIdx view;
        DeepMatteSampleAreaEnum area = eDeepMatteSampleAreaClosest;
        bool unpremult = true;
    };

    /**
     * @brief Reads the input data of the sample request picks, on the calling thread. False when
     * there is none or abortInfo was aborted.
     **/
    bool readDeepPick(const PickRequest& request,
                      const AbortableRenderInfoPtr& abortInfo,
                      std::array<double, 3>* data);

    void onDeepPickRead(const PickRequest& request,
                        bool found,
                        const std::array<double, 3>& data);

    virtual void onChannelsSelectorRefreshed() OVERRIDE FINAL;

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    virtual void initializeLeadingKnobs(const KnobPagePtr& page) OVERRIDE FINAL;

    virtual std::string channelsKnobName() const OVERRIDE FINAL;
    virtual QString channelsKnobLabel() const OVERRIDE FINAL;
    virtual QString channelsKnobHint() const OVERRIDE FINAL;
    virtual std::string channelsKnobDefaultLayer() const OVERRIDE FINAL;
    virtual bool channelsKnobCreatesLayers() const OVERRIDE FINAL;

    virtual bool getAuxiliaryChannels(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& present,
                                      std::vector<std::string>* names,
                                      QString* error) const OVERRIDE FINAL;

    virtual void initializeColorOpKnobs(const KnobPagePtr& page) OVERRIDE FINAL;

    virtual DeepColorOpPtr makeColorOp(double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobLayerSelectWPtr _dataLayer;
    KnobChannelSelectWPtr _dataChannel;
    KnobBoolWPtr _unpremultData;
    KnobChoiceWPtr _operation;
    KnobChoiceWPtr _sampleArea;
    KnobDoubleWPtr _deepPick;

    std::unique_ptr<DeepReadWorker> _pickReader;
    U64 _pickSerial;
    U64 _shownPickSerial;
    U64 _pickEdits;
    mutable std::mutex _registrySignatureMutex;
    std::string _registrySignature;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepMatteOpBase_h
