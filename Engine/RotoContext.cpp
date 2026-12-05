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

#include "RotoContext.h"

#include <algorithm> // min, max
#include <atomic>
#include <cassert>
#include <cstring> // for std::memcpy, std::memset
#include <limits>
#include <locale>
#include <memory>
#include <new>
#include <optional>
#include <sstream>
#include <sstream> // stringstream
#include <stdexcept>
#include <vector>

#include <QDebug>
#include <QLineF>
#include <QReadWriteLock>
#include <QTimer>

//#define ROTO_RENDER_TRIANGLES_ONLY

#include "libtess.h"

#include "Engine/RotoContextPrivate.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/CacheTier.h"
#include "Engine/ContentHasher.h"
#include "Engine/CoonsRegularization.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/FeatherPoint.h"
#include "Engine/Format.h"
#include "Engine/Hash64.h"
#include "Engine/Image.h"
#include "Engine/ImageParams.h"
#include "Engine/Interpolation.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/MemoryInfo.h" // printAsRAM
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/RenderContext.h"
#include "Engine/RenderStats.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoLatencyProbe.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#define kBlurCImgParamSize "size"

#define kTransformParamTranslate "translate"
#define kTransformParamRotate "rotate"
#define kTransformParamScale "scale"
#define kTransformParamUniform "uniform"
#define kTransformParamSkewX "skewX"
#define kTransformParamSkewY "skewY"
#define kTransformParamSkewOrder "skewOrder"
#define kTransformParamCenter "center"
#define kTransformParamFilter "filter"
#define kTransformParamResetCenter "resetCenter"
#define kTransformParamBlackOutside "black_outside"

//This will enable correct evaluation of beziers
//#define ROTO_USE_MESH_PATTERN_ONLY

// The number of pressure levels is 256 on an old Wacom Graphire 4, and 512 on an entry-level Wacom Bamboo
// 512 should be OK, see:
// http://www.davidrevoy.com/article182/calibrating-wacom-stylus-pressure-on-krita
#define ROTO_PRESSURE_LEVELS 512

#ifndef M_PI
#define M_PI        3.14159265358979323846264338327950288   /* pi             */
#endif

NATRON_NAMESPACE_ENTER

////////////////////////////////////RotoContext////////////////////////////////////

static bool
isDefaultPaintNode(const NodePtr& node)
{
    RotoPaint* isRotoNode = dynamic_cast<RotoPaint*>(node->getEffectInstance().get());

    return isRotoNode && isRotoNode->isDefaultBehaviourPaintContext();
}

RotoContext::RotoContext(const NodePtr& node)
    : RotoCurveContext(node, isDefaultPaintNode(node))
{
    // Through the node: the handle may outlive the context.
    const NodeWPtr weakNode = node;
    _imp->createPaintKnobs([weakNode](double time, Transform::Matrix3x3* frame) {
        NodePtr n = weakNode.lock();
        RotoCurveContextPtr context = n ? n->getCurveContext() : RotoCurveContextPtr();

        return context && context->getTransformKnobsFrameAtTime(time, frame);
    });
}


// make_shared enabler (because make_shared needs access to the private constructor)
// see https://stackoverflow.com/a/20961251/2607517
struct RotoContext::MakeSharedEnabler: public RotoContext
{
    MakeSharedEnabler(const NodePtr& node) : RotoContext(node) {
    }
};


RotoContextPtr
RotoContext::create(const NodePtr& node)
{
    return std::make_shared<RotoContext::MakeSharedEnabler>(node);
}

void
RotoContext::onItemCreated(const RotoDrawableItemPtr& item,
                           bool connectNodes)
{
    item->createNodes(connectNodes);
}

void
RotoContext::onStructureChanged()
{
    refreshRotoPaintTree();
}

void
RotoContext::setWhileCreatingPaintStrokeOnMergeNodes(bool b)
{
    getNode()->setWhileCreatingPaintStroke(b);
    QMutexLocker k(&_imp->rotoContextMutex);
    for (NodesList::iterator it = _imp->globalMergeNodes.begin(); it != _imp->globalMergeNodes.end(); ++it) {
        (*it)->setWhileCreatingPaintStroke(b);
    }
}

NodesList
RotoContext::getRotoPaintMergeChain(const std::list<RotoDrawableItemPtr>& items) const
{
    NodesList chain;
    int bop;

    if (items.empty() || !isRotoPaintTreeConcatenatableInternal(items, &bop)) {
        return chain;
    }
    NodesList mergeNodes;
    {
        QMutexLocker k(&_imp->rotoContextMutex);
        mergeNodes = _imp->globalMergeNodes;
    }
    // Past one Merge's A inputs the items continue in Merges chained through their B input;
    // spare Merges after the chain are disconnected.
    for (NodesList::const_iterator it = mergeNodes.begin(); it != mergeNodes.end(); ++it) {
        if (!chain.empty() && ((*it)->getInput(0) != chain.back())) {
            break;
        }
        chain.push_back(*it);
    }

    return chain;
}

NodePtr
RotoContext::getRotoPaintBottomMergeNode() const
{
    std::list<RotoDrawableItemPtr> items = getCurvesByRenderOrder(false /*onlyActiveItems*/);

    if ( items.empty() ) {
        return NodePtr();
    }

    const NodesList chain = getRotoPaintMergeChain(items);
    if (!chain.empty()) {
        return chain.back();
    }

    const RotoDrawableItemPtr& firstStrokeItem = items.back();
    assert(firstStrokeItem);
    NodePtr bottomMerge = firstStrokeItem->getMergeNode();
    assert(bottomMerge);

    return bottomMerge;
}

void
RotoContext::getRotoPaintTreeNodes(NodesList* nodes) const
{
    std::list<RotoDrawableItemPtr> items = getCurvesByRenderOrder(false);

    for (std::list<RotoDrawableItemPtr>::iterator it = items.begin(); it != items.end(); ++it) {
        NodePtr effectNode = (*it)->getEffectNode();
        NodePtr mergeNode = (*it)->getMergeNode();
        NodePtr timeOffsetNode = (*it)->getTimeOffsetNode();
        NodePtr frameHoldNode = (*it)->getFrameHoldNode();
        if (effectNode) {
            nodes->push_back(effectNode);
        }
        if (mergeNode) {
            nodes->push_back(mergeNode);
        }
        if (timeOffsetNode) {
            nodes->push_back(timeOffsetNode);
        }
        if (frameHoldNode) {
            nodes->push_back(frameHoldNode);
        }
    }

    QMutexLocker k(&_imp->rotoContextMutex);
    for (NodesList::const_iterator it = _imp->globalMergeNodes.begin(); it != _imp->globalMergeNodes.end(); ++it) {
        nodes->push_back(*it);
    }
}

RotoContext::~RotoContext()
{
}

RotoStrokeItemPtr
RotoContext::makeStroke(RotoStrokeType type,
                        const std::string& baseName,
                        bool clearSel)
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    RotoLayerPtr parentLayer;
    RotoContextPtr this_shared = std::dynamic_pointer_cast<RotoContext>(shared_from_this());
    assert(this_shared);
    std::string name = generateUniqueName(baseName);

    {
        QMutexLocker l(&_imp->rotoContextMutex);
        ++_imp->age; // increase age

        RotoLayerPtr deepestLayer = _imp->findDeepestSelectedLayer();

        if (!deepestLayer) {
            /// if there is no base layer, create one
            if (_imp->layers.empty()) {
                l.unlock();
                addLayer();
                l.relock();
            }
            parentLayer = _imp->layers.front();
        } else {
            parentLayer = deepestLayer;
        }
    }
    assert(parentLayer);
    RotoStrokeItemPtr curve(new RotoStrokeItem(type, this_shared, name, RotoLayerPtr()));
    int indexInLayer = -1;
    if (parentLayer) {
        indexInLayer = 0;
        parentLayer->insertItem(curve, 0);
    }
    curve->createNodes();

    _imp->lastInsertedItem = curve;

    Q_EMIT itemInserted(indexInLayer, RotoItem::eSelectionReasonOther);

    if (clearSel) {
        clearSelection(RotoItem::eSelectionReasonOther);
        select(curve, RotoItem::eSelectionReasonOther);
    }

    return curve;
}

bool
RotoContext::isRotoPaintTreeConcatenatableInternal(const std::list<RotoDrawableItemPtr>& items,
                                                   int* blendingMode)
{
    bool operatorSet = false;
    int comp_i = -1;

    for (std::list<RotoDrawableItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        int op = (*it)->getCompositingOperator();
        if (!operatorSet) {
            operatorSet = true;
            comp_i = op;
        } else {
            if (op != comp_i) {
                // 2 items have a different compositing operator
                return false;
            }
        }
        RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(it->get());
        if (!isStroke) {
            assert(dynamic_cast<Bezier*>(it->get()));
        } else {
            if (isStroke->getBrushType() != eRotoStrokeTypeSolid) {
                return false;
            }
        }
    }
    if (operatorSet) {
        *blendingMode = comp_i;

        return true;
    }

    return false;
}

bool
RotoContext::isRotoPaintTreeConcatenatable() const
{
    // Do not use only activated items when defining the shape of the RotoPaint tree otherwise we would have to adjust the tree at each frame.
    std::list<RotoDrawableItemPtr> items = getCurvesByRenderOrder(false /*onlyActivatedItems*/);
    int bop;

    return isRotoPaintTreeConcatenatableInternal(items, &bop);
}

void
RotoContext::resetTransformsCenter(bool doClone,
                                   bool doTransform)
{
    if (doTransform) {
        resetTransformCenter();
    }
    if (doClone) {
        double time = getNode()->getApp()->getTimeLine()->currentFrame();
        RectD bbox;

        getItemsRegionOfDefinition(getSelectedItems(), time, ViewIdx(0), true, &bbox);
        setCenterKnob(_imp->cloneCenterKnob.lock(), (bbox.x1 + bbox.x2) / 2., (bbox.y1 + bbox.y2) / 2.);
    }
}

void
RotoContext::resetCloneTransformCenter()
{
    resetTransformsCenter(true, false);
}

void
RotoContext::resetCloneTransform()
{
    KnobDoublePtr translate = _imp->cloneTranslateKnob.lock();
    KnobDoublePtr center = _imp->cloneCenterKnob.lock();
    KnobDoublePtr scale = _imp->cloneScaleKnob.lock();
    KnobDoublePtr rotate = _imp->cloneRotateKnob.lock();
    KnobBoolPtr uniform = _imp->cloneUniformKnob.lock();
    KnobDoublePtr skewX = _imp->cloneSkewXKnob.lock();
    KnobDoublePtr skewY = _imp->cloneSkewYKnob.lock();
    KnobChoicePtr skewOrder = _imp->cloneSkewOrderKnob.lock();

    resetTransformInternal(translate, scale, center, rotate, skewX, skewY, uniform, skewOrder, KnobDoublePtr());
}

bool
RotoContext::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    bool ret = true;

    if (k == _imp->resetCenterKnob.lock().get()) {
        resetTransformCenter();
    } else if (k == _imp->resetCloneCenterKnob.lock().get()) {
        resetCloneTransformCenter();
    } else if (k == _imp->resetTransformKnob.lock().get()) {
        resetTransform();
    } else if (k == _imp->resetCloneTransformKnob.lock().get()) {
        resetCloneTransform();
    }
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR
    else if (k == _imp->motionBlurTypeKnob.lock().get()) {
        int mbType_i = getMotionBlurTypeKnob()->getValue();
        bool isPerShapeMB = mbType_i == 0;
        _imp->motionBlurKnob.lock()->setSecret(!isPerShapeMB);
        _imp->shutterKnob.lock()->setSecret(!isPerShapeMB);
        _imp->shutterTypeKnob.lock()->setSecret(!isPerShapeMB);
        _imp->customOffsetKnob.lock()->setSecret(!isPerShapeMB);

        _imp->globalMotionBlurKnob.lock()->setSecret(isPerShapeMB);
        _imp->globalShutterKnob.lock()->setSecret(isPerShapeMB);
        _imp->globalShutterTypeKnob.lock()->setSecret(isPerShapeMB);
        _imp->globalCustomOffsetKnob.lock()->setSecret(isPerShapeMB);
    }
#endif
    else {
        ret = false;
    }

    return ret;
}

void
RotoContext::clearViewersLastRenderedStrokes()
{
    std::list<ViewerInstance*> viewers;

    getNode()->hasViewersConnected(&viewers);
    for (std::list<ViewerInstance*>::iterator it = viewers.begin();
         it != viewers.end();
         ++it) {
        (*it)->clearLastRenderedImage();
    }
}

bool
RotoContext::isDoingNeatRender() const
{
    QMutexLocker k(&_imp->doingNeatRenderMutex);

    return _imp->doingNeatRender;
}

bool
RotoContext::mustDoNeatRender() const
{
    QMutexLocker k(&_imp->doingNeatRenderMutex);

    return _imp->mustDoNeatRender;
}

bool
RotoContext::setIsDoingNeatRender(bool doing)
{
    bool landed = false;
    {
        QMutexLocker k(&_imp->doingNeatRenderMutex);

        if (doing) {
            if (!_imp->mustDoNeatRender || _imp->doingNeatRender) {
                return false;
            }
            _imp->doingNeatRender = true;
            _imp->mustDoNeatRender = false;

            return true;
        }
        landed = _imp->doingNeatRender;
        _imp->doingNeatRender = false;
    }
    if (landed) {
        // Renders end on worker threads; callbacks belong to the main thread.
        RotoContextWPtr weakThis = std::dynamic_pointer_cast<RotoContext>(shared_from_this());
        QMetaObject::invokeMethod(qApp, [weakThis]() {
            if (RotoContextPtr self = weakThis.lock()) {
                self->onNeatRenderLanded();
            } }, Qt::QueuedConnection);
    }

    return false;
}

// A neat frame that never reaches the screen (its viewer stopped, or a newer frame superseded it before display)
// must not keep the stroke preview and the queued pen events forever.
static const int kNeatDisplayTimeoutMs = 1000;

void
RotoContext::notifyNeatRenderFrameProduced()
{
    unsigned int generation;
    {
        QMutexLocker k(&_imp->doingNeatRenderMutex);
        _imp->doingNeatRender = false;
        _imp->awaitingNeatDisplay = true;
        generation = ++_imp->neatDisplayGeneration;
    }
    RotoContextWPtr weakThis = std::dynamic_pointer_cast<RotoContext>(shared_from_this());
    QMetaObject::invokeMethod(qApp, [weakThis, generation]() { QTimer::singleShot(kNeatDisplayTimeoutMs, qApp, [weakThis, generation]() {
                                                                   RotoContextPtr self = weakThis.lock();
                                                                   if (!self) {
                                                                       return;
                                                                   }
                                                                   {
                                                                       QMutexLocker k(&self->_imp->doingNeatRenderMutex);
                                                                       if (!self->_imp->awaitingNeatDisplay || (self->_imp->neatDisplayGeneration != generation)) {
                                                                           return;
                                                                       }
                                                                       self->_imp->awaitingNeatDisplay = false;
                                                                   }
                                                                   self->onNeatRenderLanded();
                                                               }); }, Qt::QueuedConnection);
}

void
RotoContext::noteNeatRenderDisplayed()
{
    assert(QThread::currentThread() == qApp->thread());
    {
        QMutexLocker k(&_imp->doingNeatRenderMutex);
        if (!_imp->awaitingNeatDisplay) {
            return;
        }
        _imp->awaitingNeatDisplay = false;
    }
    onNeatRenderLanded();
}

void
RotoContext::onNeatRenderLanded()
{
    assert(QThread::currentThread() == qApp->thread());
    {
        QMutexLocker k(&_imp->doingNeatRenderMutex);
        // Another stroke asked for a neat render since, or this one's frame is not up yet; that landing runs the callbacks.
        if (_imp->doingNeatRender || _imp->mustDoNeatRender || _imp->awaitingNeatDisplay) {
            return;
        }
    }
    std::list<std::function<void()>> callbacks;
    callbacks.swap(_imp->neatRenderLandedCallbacks);
    for (std::list<std::function<void()>>::iterator it = callbacks.begin(); it != callbacks.end(); ++it) {
        (*it)();
    }
}

void
RotoContext::evaluateNeatStrokeRender(const std::function<void()>& onLanded)
{
    assert(QThread::currentThread() == qApp->thread());
    if (onLanded) {
        _imp->neatRenderLandedCallbacks.push_back(onLanded);
    }
    {
        QMutexLocker k(&_imp->doingNeatRenderMutex);
        _imp->mustDoNeatRender = true;
    }
    evaluateChange();

    // Viewer render requests are queued events too, so this runs after every viewer had its chance to take the
    // neat render. A request nobody took (hidden or paused-and-cached viewer, playback) must not linger.
    RotoContextWPtr weakThis = std::dynamic_pointer_cast<RotoContext>(shared_from_this());
    QMetaObject::invokeMethod(qApp, [weakThis]() {
        RotoContextPtr self = weakThis.lock();
        if (!self) {
            return;
        }
        {
            QMutexLocker k(&self->_imp->doingNeatRenderMutex);
            if (!self->_imp->mustDoNeatRender) {
                return;
            }
            self->_imp->mustDoNeatRender = false;
        }
        self->onNeatRenderLanded(); }, Qt::QueuedConnection);
}

void
RotoContext::noteStrokeDisplayed(const RotoStrokeItemPtr& stroke,
                                 int multiStrokeIndex,
                                 int age)
{
    assert(QThread::currentThread() == qApp->thread());
    if (!stroke || (multiStrokeIndex < 0)) {
        return;
    }
    if (_imp->displayedStroke.lock() != stroke) {
        _imp->displayedStroke = stroke;
        _imp->displayedStrokeAges.clear();
    }
    if ((int)_imp->displayedStrokeAges.size() <= multiStrokeIndex) {
        _imp->displayedStrokeAges.resize(multiStrokeIndex + 1, -1);
    }
    _imp->displayedStrokeAges[multiStrokeIndex] = std::max(_imp->displayedStrokeAges[multiStrokeIndex], age);
}

int
RotoContext::getDisplayedStrokeAge(const RotoStrokeItemPtr& stroke,
                                   int multiStrokeIndex) const
{
    assert(QThread::currentThread() == qApp->thread());
    if (!stroke || (multiStrokeIndex < 0) || (multiStrokeIndex >= (int)_imp->displayedStrokeAges.size()) || (_imp->displayedStroke.lock() != stroke)) {
        return -1;
    }

    return _imp->displayedStrokeAges[multiStrokeIndex];
}

CairoImageWrapper::~CairoImageWrapper()
{
    if (ctx) {
        cairo_destroy(ctx);
    }
    ////Free the buffer used by Cairo
    if (cairoImg) {
        cairo_surface_destroy(cairoImg);
    }
}

static void
adjustToPointToScale(unsigned int mipmapLevel,
                     double &x,
                     double &y)
{
    if (mipmapLevel != 0) {
        int pot = (1 << mipmapLevel);
        x /= pot;
        y /= pot;
    }
}

template <typename PIX, int maxValue, int dstNComps, int srcNComps, bool useOpacity, bool inverted>
static void
convertCairoImageToNatronImageForInverted_noColor(cairo_surface_t* cairoImg,
                                                  Image* image,
                                                  const RectI & pixelRod,
                                                  double shapeColor[3],
                                                  double opacity)
{
    unsigned char* cdata = cairo_image_surface_get_data(cairoImg);
    unsigned char* srcPix = cdata;
    int stride = cairo_image_surface_get_stride(cairoImg);
    Image::WriteAccess acc = image->getWriteRights();
    double r = useOpacity ? shapeColor[0] * opacity : shapeColor[0];
    double g = useOpacity ? shapeColor[1] * opacity : shapeColor[1];
    double b = useOpacity ? shapeColor[2] * opacity : shapeColor[2];
#ifdef DEBUG_NAN
    assert( !std::isnan(r) ); // check for NaN
    assert( !std::isnan(g) ); // check for NaN
    assert( !std::isnan(b) ); // check for NaN
#endif
    int width = pixelRod.width();
    int srcNElements = width * srcNComps;

    for ( int y = 0; y < pixelRod.height(); ++y,
          srcPix += (stride - srcNElements) ) {
        PIX* dstPix = (PIX*)acc.pixelAt(pixelRod.x1, pixelRod.y1 + y);
        assert(dstPix);

        for (int x = 0; x < width; ++x,
             dstPix += dstNComps,
             srcPix += srcNComps) {
            float cairoPixel = !inverted ? ( (float)*srcPix * (maxValue / 255.f) ) : 1. - ( (float)*srcPix * (maxValue / 255.f) );
#         ifdef DEBUG_NAN
            assert( !std::isnan(cairoPixel) ); // check for NaN
#         endif
            switch (dstNComps) {
            case 4:
                dstPix[0] = PIX(cairoPixel * r);
                dstPix[1] = PIX(cairoPixel * g);
                dstPix[2] = PIX(cairoPixel * b);
                dstPix[3] = useOpacity ? PIX(cairoPixel * opacity) : PIX(cairoPixel);
                break;
            case 1:
                dstPix[0] = useOpacity ? PIX(cairoPixel * opacity) : PIX(cairoPixel);
                break;
            case 3:
                dstPix[0] = PIX(cairoPixel * r);
                dstPix[1] = PIX(cairoPixel * g);
                dstPix[2] = PIX(cairoPixel * b);
                break;
            case 2:
                dstPix[0] = PIX(cairoPixel * r);
                dstPix[1] = PIX(cairoPixel * g);
                break;

            default:
                break;
            }
#         ifdef DEBUG_NAN
            for (int c = 0; c < dstNComps; ++c) {
                assert( !std::isnan(dstPix[c]) ); // check for NaN
            }
#         endif
        }
    }
} // convertCairoImageToNatronImageForInverted_noColor

template <typename PIX, int maxValue, int dstNComps, int srcNComps, bool useOpacity>
static void
convertCairoImageToNatronImageForDstComponents_noColor(cairo_surface_t* cairoImg,
                                                       Image* image,
                                                       const RectI & pixelRod,
                                                       double shapeColor[3],
                                                       bool inverted,
                                                       double opacity)
{
    if (inverted) {
        convertCairoImageToNatronImageForInverted_noColor<PIX, maxValue, dstNComps, srcNComps, useOpacity, true>(cairoImg, image, pixelRod, shapeColor, opacity);
    } else {
        convertCairoImageToNatronImageForInverted_noColor<PIX, maxValue, dstNComps, srcNComps, useOpacity, false>(cairoImg, image, pixelRod, shapeColor, opacity);
    }
}

template <typename PIX, int maxValue, int dstNComps, int srcNComps>
static void
convertCairoImageToNatronImageForOpacity(cairo_surface_t* cairoImg,
                                         Image* image,
                                         const RectI & pixelRod,
                                         double shapeColor[3],
                                         double opacity,
                                         bool inverted,
                                         bool useOpacity)
{
    if (useOpacity) {
        convertCairoImageToNatronImageForDstComponents_noColor<PIX, maxValue, dstNComps, srcNComps, true>(cairoImg, image, pixelRod, shapeColor, inverted, opacity);
    } else {
        convertCairoImageToNatronImageForDstComponents_noColor<PIX, maxValue, dstNComps, srcNComps, false>(cairoImg, image, pixelRod, shapeColor, inverted, opacity);
    }
}

template <typename PIX, int maxValue, int dstNComps>
static void
convertCairoImageToNatronImageForSrcComponents_noColor(cairo_surface_t* cairoImg,
                                                       int srcNComps,
                                                       Image* image,
                                                       const RectI & pixelRod,
                                                       double shapeColor[3],
                                                       double opacity,
                                                       bool inverted,
                                                       bool useOpacity)
{
    if (srcNComps == 1) {
        convertCairoImageToNatronImageForOpacity<PIX, maxValue, dstNComps, 1>(cairoImg, image, pixelRod, shapeColor, opacity, inverted, useOpacity);
    } else if (srcNComps == 4) {
        convertCairoImageToNatronImageForOpacity<PIX, maxValue, dstNComps, 4>(cairoImg, image, pixelRod, shapeColor, opacity, inverted, useOpacity);
    } else {
        assert(false);
    }
}

template <typename PIX, int maxValue>
static void
convertCairoImageToNatronImage_noColor(cairo_surface_t* cairoImg,
                                       int srcNComps,
                                       Image* image,
                                       const RectI & pixelRod,
                                       double shapeColor[3],
                                       double opacity,
                                       bool inverted,
                                       bool useOpacity)
{
    int comps = (int)image->getComponentsCount();

    switch (comps) {
    case 1:
        convertCairoImageToNatronImageForSrcComponents_noColor<PIX, maxValue, 1>(cairoImg, srcNComps, image, pixelRod, shapeColor, opacity, inverted, useOpacity);
        break;
    case 2:
        convertCairoImageToNatronImageForSrcComponents_noColor<PIX, maxValue, 2>(cairoImg, srcNComps, image, pixelRod, shapeColor, opacity, inverted, useOpacity);
        break;
    case 3:
        convertCairoImageToNatronImageForSrcComponents_noColor<PIX, maxValue, 3>(cairoImg, srcNComps, image, pixelRod, shapeColor, opacity, inverted, useOpacity);
        break;
    case 4:
        convertCairoImageToNatronImageForSrcComponents_noColor<PIX, maxValue, 4>(cairoImg, srcNComps, image, pixelRod, shapeColor, opacity, inverted, useOpacity);
        break;
    default:
        break;
    }
}

template <typename PIX, int maxValue, int dstNComps>
static void
convertAlphaToNatronImageForDstComponents(const float* alpha,
                                          Image* image,
                                          const RectI& pixelRod,
                                          double shapeColor[3],
                                          double opacity,
                                          bool inverted)
{
    Image::WriteAccess acc = image->getWriteRights();
    const float rounding = std::numeric_limits<PIX>::is_integer ? 0.5f : 0.f;
    const float r = (float)(shapeColor[0] * opacity);
    const float g = (float)(shapeColor[1] * opacity);
    const float b = (float)(shapeColor[2] * opacity);
    const float a = (float)opacity;
    const int width = pixelRod.width();

    for (int y = 0; y < pixelRod.height(); ++y) {
        PIX* dstPix = (PIX*)acc.pixelAt(pixelRod.x1, pixelRod.y1 + y);
        assert(dstPix);
        const float* src = alpha + (std::size_t)y * width;
        for (int x = 0; x < width; ++x, dstPix += dstNComps) {
            const float coverage = (inverted ? 1.f - src[x] : src[x]) * maxValue;
            switch (dstNComps) {
            case 4:
                dstPix[0] = PIX(coverage * r + rounding);
                dstPix[1] = PIX(coverage * g + rounding);
                dstPix[2] = PIX(coverage * b + rounding);
                dstPix[3] = PIX(coverage * a + rounding);
                break;
            case 1:
                dstPix[0] = PIX(coverage * a + rounding);
                break;
            case 3:
                dstPix[0] = PIX(coverage * r + rounding);
                dstPix[1] = PIX(coverage * g + rounding);
                dstPix[2] = PIX(coverage * b + rounding);
                break;
            case 2:
                dstPix[0] = PIX(coverage * r + rounding);
                dstPix[1] = PIX(coverage * g + rounding);
                break;
            default:
                break;
            }
        }
    }
}

template <typename PIX, int maxValue>
static void
convertAlphaToNatronImage(const float* alpha,
                          Image* image,
                          const RectI& pixelRod,
                          double shapeColor[3],
                          double opacity,
                          bool inverted)
{
    switch (image->getComponentsCount()) {
    case 1:
        convertAlphaToNatronImageForDstComponents<PIX, maxValue, 1>(alpha, image, pixelRod, shapeColor, opacity, inverted);
        break;
    case 2:
        convertAlphaToNatronImageForDstComponents<PIX, maxValue, 2>(alpha, image, pixelRod, shapeColor, opacity, inverted);
        break;
    case 3:
        convertAlphaToNatronImageForDstComponents<PIX, maxValue, 3>(alpha, image, pixelRod, shapeColor, opacity, inverted);
        break;
    case 4:
        convertAlphaToNatronImageForDstComponents<PIX, maxValue, 4>(alpha, image, pixelRod, shapeColor, opacity, inverted);
        break;
    default:
        break;
    }
}

#if 0
template <typename PIX, int maxValue, int srcNComps, int dstNComps>
static void
convertCairoImageToNatronImageForDstComponents(cairo_surface_t* cairoImg,
                                               Image* image,
                                               const RectI & pixelRod)
{
    unsigned char* cdata = cairo_image_surface_get_data(cairoImg);
    unsigned char* srcPix = cdata;
    int stride = cairo_image_surface_get_stride(cairoImg);
    int pixelSize = stride / pixelRod.width();
    Image::WriteAccess acc = image->getWriteRights();

    for (int y = 0; y < pixelRod.height(); ++y, srcPix += stride) {
        PIX* dstPix = (PIX*)acc.pixelAt(pixelRod.x1, pixelRod.y1 + y);
        assert(dstPix);

        for (int x = 0; x < pixelRod.width(); ++x) {
            switch (dstNComps) {
            case 4:
                assert(srcNComps == dstNComps);
                // cairo's format is ARGB (that is BGRA when interpreted as bytes)
                dstPix[x * dstNComps + 3] = PIX( (float)srcPix[x * pixelSize + 3] * (maxValue / 255.f) );
                dstPix[x * dstNComps + 0] = PIX( (float)srcPix[x * pixelSize + 2] * (maxValue / 255.f) );
                dstPix[x * dstNComps + 1] = PIX( (float)srcPix[x * pixelSize + 1] * (maxValue / 255.f) );
                dstPix[x * dstNComps + 2] = PIX( (float)srcPix[x * pixelSize + 0] * (maxValue / 255.f) );
                break;
            case 1:
                assert(srcNComps == dstNComps);
                dstPix[x] = PIX( (float)srcPix[x] * (1.f / 255) ) * maxValue;
                break;
            case 3:
                assert(srcNComps == dstNComps);
                dstPix[x * dstNComps + 0] = PIX( (float)srcPix[x * pixelSize + 2] * (maxValue / 255.f) );
                dstPix[x * dstNComps + 1] = PIX( (float)srcPix[x * pixelSize + 1] * (maxValue / 255.f) );
                dstPix[x * dstNComps + 2] = PIX( (float)srcPix[x * pixelSize + 0] * (maxValue / 255.f) );
                break;
            case 2:
                assert(srcNComps == 3);
                dstPix[x * dstNComps + 0] = PIX( (float)srcPix[x * pixelSize + 2] * (maxValue / 255.f) );
                dstPix[x * dstNComps + 1] = PIX( (float)srcPix[x * pixelSize + 1] * (maxValue / 255.f) );
                break;
            default:
                break;
            }
#         ifdef DEBUG_NAN
            for (int c = 0; c < dstNComps; ++c) {
                assert( !std::isnan(dstPix[x * dstNComps + c]) ); // check for NaN
            }
#         endif
        }
    }
}

template <typename PIX, int maxValue, int srcNComps>
static void
convertCairoImageToNatronImageForSrcComponents(cairo_surface_t* cairoImg,
                                               Image* image,
                                               const RectI & pixelRod)
{
    int comps = (int)image->getComponentsCount();

    switch (comps) {
    case 1:
        convertCairoImageToNatronImageForDstComponents<PIX, maxValue, srcNComps, 1>(cairoImg, image, pixelRod);
        break;
    case 2:
        convertCairoImageToNatronImageForDstComponents<PIX, maxValue, srcNComps, 2>(cairoImg, image, pixelRod);
        break;
    case 3:
        convertCairoImageToNatronImageForDstComponents<PIX, maxValue, srcNComps, 3>(cairoImg, image, pixelRod);
        break;
    case 4:
        convertCairoImageToNatronImageForDstComponents<PIX, maxValue, srcNComps, 4>(cairoImg, image, pixelRod);
        break;
    default:
        break;
    }
}

template <typename PIX, int maxValue>
static void
convertCairoImageToNatronImage(cairo_surface_t* cairoImg,
                               Image* image,
                               const RectI & pixelRod,
                               int srcNComps)
{
    switch (srcNComps) {
    case 1:
        convertCairoImageToNatronImageForSrcComponents<PIX, maxValue, 1>(cairoImg, image, pixelRod);
        break;
    case 2:
        convertCairoImageToNatronImageForSrcComponents<PIX, maxValue, 2>(cairoImg, image, pixelRod);
        break;
    case 3:
        convertCairoImageToNatronImageForSrcComponents<PIX, maxValue, 3>(cairoImg, image, pixelRod);
        break;
    case 4:
        convertCairoImageToNatronImageForSrcComponents<PIX, maxValue, 4>(cairoImg, image, pixelRod);
        break;
    default:
        break;
    }
}

#endif // if 0


template <typename PIX, int maxValue, int srcNComps, int dstNComps>
static void
convertNatronImageToCairoImageForComponents(unsigned char* cairoImg,
                                            std::size_t stride,
                                            Image* image,
                                            const RectI& roi,
                                            const RectI& dstBounds,
                                            double shapeColor[3])
{
    unsigned char* dstPix = cairoImg;

    dstPix += ( (roi.y1 - dstBounds.y1) * stride + (roi.x1 - dstBounds.x1) );

    Image::ReadAccess acc = image->getReadRights();

    for (int y = 0; y < roi.height(); ++y, dstPix += stride) {
        const PIX* srcPix = (const PIX*)acc.pixelAt(roi.x1, roi.y1 + y);
        assert(srcPix);

        for (int x = 0; x < roi.width(); ++x) {
#         ifdef DEBUG_NAN
            for (int c = 0; c < srcNComps; ++c) {
                assert( !std::isnan(srcPix[x * srcNComps + c]) ); // check for NaN
            }
#         endif
            if (dstNComps == 1) {
                dstPix[x] = (float)srcPix[x * srcNComps] * (255.f / maxValue);
            } else if (dstNComps == 4) {
                if (srcNComps == 4) {
                    //We are in the !buildUp case, do exactly the opposite that is done in convertNatronImageToCairoImageForComponents
                    dstPix[x * dstNComps + 0] = shapeColor[2] == 0 ? 0 : (float)(srcPix[x * srcNComps + 2] * (255.f / maxValue) ) / shapeColor[2];
                    dstPix[x * dstNComps + 1] = shapeColor[1] == 0 ? 0 : (float)(srcPix[x * srcNComps + 1] * (255.f / maxValue) ) / shapeColor[1];
                    dstPix[x * dstNComps + 2] = shapeColor[0] == 0 ? 0 : (float)(srcPix[x * srcNComps + 0] * (255.f / maxValue) ) / shapeColor[0];
                    dstPix[x * dstNComps + 3] = 255; //(float)srcPix[x * srcNComps + 3] * (255.f / maxValue);
                } else {
                    assert(srcNComps == 1);
                    float pix = (float)srcPix[x];
                    dstPix[x * dstNComps + 0] = pix * (255.f / maxValue);
                    dstPix[x * dstNComps + 1] = pix * (255.f / maxValue);
                    dstPix[x * dstNComps + 2] = pix * (255.f / maxValue);
                    dstPix[x * dstNComps + 3] = pix * (255.f / maxValue);
                }
            }
            // no need to check for NaN, dstPix is unsigned char
        }
    }
}

template <typename PIX, int maxValue, int srcComps>
static void
convertNatronImageToCairoImageForSrcComponents(unsigned char* cairoImg,
                                               int dstNComps,
                                               std::size_t stride,
                                               Image* image,
                                               const RectI& roi,
                                               const RectI& dstBounds,
                                               double shapeColor[3])
{
    if (dstNComps == 1) {
        convertNatronImageToCairoImageForComponents<PIX, maxValue, srcComps, 1>(cairoImg, stride, image, roi, dstBounds, shapeColor);
    } else if (dstNComps == 4) {
        convertNatronImageToCairoImageForComponents<PIX, maxValue, srcComps, 4>(cairoImg, stride, image, roi, dstBounds, shapeColor);
    } else {
        assert(false);
    }
}

template <typename PIX, int maxValue>
static void
convertNatronImageToCairoImage(unsigned char* cairoImg,
                               int dstNComps,
                               std::size_t stride,
                               Image* image,
                               const RectI& roi,
                               const RectI& dstBounds,
                               double shapeColor[3])
{
    int numComps = (int)image->getComponentsCount();

    switch (numComps) {
    case 1:
        convertNatronImageToCairoImageForSrcComponents<PIX, maxValue, 1>(cairoImg, dstNComps, stride, image, roi, dstBounds, shapeColor);
        break;
    case 2:
        convertNatronImageToCairoImageForSrcComponents<PIX, maxValue, 2>(cairoImg, dstNComps, stride, image, roi, dstBounds, shapeColor);
        break;
    case 3:
        convertNatronImageToCairoImageForSrcComponents<PIX, maxValue, 3>(cairoImg, dstNComps, stride, image, roi, dstBounds, shapeColor);
        break;
    case 4:
        convertNatronImageToCairoImageForSrcComponents<PIX, maxValue, 4>(cairoImg, dstNComps, stride, image, roi, dstBounds, shapeColor);
        break;
    default:
        break;
    }
}

double
RotoStrokeItem::renderSingleStroke(const RectD& pointsBbox,
                                   const std::list<std::pair<Point, double>>& points,
                                   unsigned int mipmapLevel,
                                   double par,
                                   const ImageLayerDesc& components,
                                   ImageBitDepthEnum depth,
                                   double distToNext,
                                   ImagePtr* image)
{
    double time = getContext()->getTimelineCurrentTime();
    double shapeColor[3];

    getColor(time, shapeColor);

    ImagePtr source = *image;
    const RectI pixelPointsBbox = pointsBbox.toPixelEnclosing(mipmapLevel, par);

    NodePtr node = getContext()->getNode();
    ImageFieldingOrderEnum fielding = node->getEffectInstance()->getRenderMetadata(time, ViewIdx(0))->getOutputFielding();
    bool copyFromImage = false;
    bool mipmapLevelChanged = false;
    if (!source) {
        source.reset(new Image(components,
                               pointsBbox,
                               pixelPointsBbox,
                               mipmapLevel,
                               par,
                               depth,
                               fielding,
                               false));
        *image = source;
    } else {
        if ( (*image)->getMipmapLevel() > mipmapLevel ) {
            mipmapLevelChanged = true;

            RectD otherRoD = (*image)->getRoD();
            const RectI oldBounds = otherRoD.toPixelEnclosing( (*image)->getMipmapLevel(), par);
            RectD mergeRoD = pointsBbox;
            mergeRoD.merge(otherRoD);
            const RectI mergeBounds = mergeRoD.toPixelEnclosing(mipmapLevel, par);

            //upscale the original image
            source.reset(new Image(components,
                                   mergeRoD,
                                   mergeBounds,
                                   mipmapLevel,
                                   par,
                                   depth,
                                   fielding,
                                   false));
            source->fillZero(pixelPointsBbox);
            (*image)->upscaleMipmap( oldBounds, (*image)->getMipmapLevel(), source->getMipmapLevel(), source.get() );
            *image = source;
        } else if ( (*image)->getMipmapLevel() < mipmapLevel ) {
            mipmapLevelChanged = true;

            RectD otherRoD = (*image)->getRoD();
            const RectI oldBounds = otherRoD.toPixelEnclosing( (*image)->getMipmapLevel(), par );
            RectD mergeRoD = pointsBbox;
            mergeRoD.merge(otherRoD);
            const RectI mergeBounds = mergeRoD.toPixelEnclosing(mipmapLevel, par);

            //downscale the original image
            source.reset(new Image(components,
                                   mergeRoD,
                                   mergeBounds,
                                   mipmapLevel,
                                   par,
                                   depth,
                                   fielding,
                                   false));
            source->fillZero(pixelPointsBbox);
            (*image)->downscaleMipmap( pointsBbox, oldBounds, (*image)->getMipmapLevel(), source->getMipmapLevel(), false, source.get() );
            *image = source;
        } else {
            RectD otherRoD = (*image)->getRoD();
            RectI oldBounds = (*image)->getBounds();
            RectD mergeRoD = pointsBbox;
            mergeRoD.merge(otherRoD);
            source->setRoD(mergeRoD);
            source->ensureBounds(pixelPointsBbox, true);
        }
        copyFromImage = true;
    }

    bool doBuildUp = getBuildupKnob()->getValueAtTime(time);
    cairo_format_t cairoImgFormat;
    int srcNComps;
    //For the non build-up case, we use the LIGHTEN compositing operator, which only works on colors
    if ( !doBuildUp || (components.getNumComponents() > 1) ) {
        cairoImgFormat = CAIRO_FORMAT_ARGB32;
        srcNComps = 4;
    } else {
        cairoImgFormat = CAIRO_FORMAT_A8;
        srcNComps = 1;
    }


    ////Allocate the cairo temporary buffer
    CairoImageWrapper imgWrapper;
    double opacity = getOpacity(time);
    std::vector<unsigned char> buf;
    if (copyFromImage) {
        std::size_t stride = cairo_format_stride_for_width( cairoImgFormat, pixelPointsBbox.width() );
        std::size_t memSize = stride * pixelPointsBbox.height();
        buf.resize(memSize);
        std::memset(&buf.front(), 0, sizeof(unsigned char) * memSize);
        convertNatronImageToCairoImage<float, 1>(&buf.front(), srcNComps, stride, source.get(), pixelPointsBbox, pixelPointsBbox, shapeColor);
        imgWrapper.cairoImg = cairo_image_surface_create_for_data(&buf.front(), cairoImgFormat, pixelPointsBbox.width(), pixelPointsBbox.height(),
                                                                  stride);
    } else {
        imgWrapper.cairoImg = cairo_image_surface_create( cairoImgFormat, pixelPointsBbox.width(), pixelPointsBbox.height() );
        cairo_surface_set_device_offset(imgWrapper.cairoImg, -pixelPointsBbox.x1, -pixelPointsBbox.y1);
    }
    if (cairo_surface_status(imgWrapper.cairoImg) != CAIRO_STATUS_SUCCESS) {
        return 0;
    }
    cairo_surface_set_device_offset(imgWrapper.cairoImg, -pixelPointsBbox.x1, -pixelPointsBbox.y1);
    imgWrapper.ctx = cairo_create(imgWrapper.cairoImg);
    //cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD); // creates holes on self-overlapping shapes
    cairo_set_fill_rule(imgWrapper.ctx, CAIRO_FILL_RULE_WINDING);

    // these Roto shapes must be rendered WITHOUT antialias, or the junction between the inner
    // polygon and the feather zone will have artifacts. This is partly due to the fact that cairo
    // meshes are not antialiased.
    // Use a default feather distance of 1 pixel instead!
    // UPDATE: unfortunately, this produces less artifacts, but there are still some remaining (use opacity=0.5 to test)
    // maybe the inner polygon should be made of mesh patterns too?
    cairo_set_antialias(imgWrapper.ctx, CAIRO_ANTIALIAS_NONE);

    std::list<std::list<std::pair<Point, double> > > strokes;
    std::list<std::pair<Point, double> > toScalePoints;
    int pot = 1 << mipmapLevel;
    if (mipmapLevel == 0) {
        toScalePoints = points;
    } else {
        for (std::list<std::pair<Point, double> >::const_iterator it = points.begin(); it != points.end(); ++it) {
            std::pair<Point, double> p = *it;
            p.first.x /= pot;
            p.first.y /= pot;
            toScalePoints.push_back(p);
        }
    }
    strokes.push_back(toScalePoints);

    QMutexLocker k(&_imp->strokeDotPatternsMutex);
    std::vector<cairo_pattern_t*> dotPatterns = getPatternCache();
    if (mipmapLevelChanged) {
        for (std::size_t i = 0; i < dotPatterns.size(); ++i) {
            if (dotPatterns[i]) {
                cairo_pattern_destroy(dotPatterns[i]);
                dotPatterns[i] = 0;
            }
        }
        dotPatterns.clear();
    }
    if ( dotPatterns.empty() ) {
        dotPatterns.resize(ROTO_PRESSURE_LEVELS);
        for (std::size_t i = 0; i < dotPatterns.size(); ++i) {
            dotPatterns[i] = (cairo_pattern_t*)0;
        }
    }

    distToNext = RotoContextPrivate::renderStroke(imgWrapper.ctx, dotPatterns, strokes, distToNext, this, doBuildUp, opacity, time, mipmapLevel);

    updatePatternCache(dotPatterns);

    assert(cairo_surface_status(imgWrapper.cairoImg) == CAIRO_STATUS_SUCCESS);

    ///A call to cairo_surface_flush() is required before accessing the pixel data
    ///to ensure that all pending drawing operations are finished.
    cairo_surface_flush(imgWrapper.cairoImg);

    //Never use invert while drawing
    const bool inverted = false;
    convertCairoImageToNatronImage_noColor<float, 1>(imgWrapper.cairoImg, srcNComps, source.get(), pixelPointsBbox, shapeColor, 1., inverted, false);

    return distToNext;
} // RotoStrokeItem::renderSingleStroke

namespace {
const std::size_t kMaskKeyLockCount = 64;

// Items with the same content share a mask key, so what keeps a mask from being read while it is
// drawn is a lock per key rather than per item. Keys that land on the same lock only wait on one
// another.
QReadWriteLock&
maskKeyLock(U64 rotoHash)
{
    static QReadWriteLock locks[kMaskKeyLockCount];

    return locks[rotoHash % kMaskKeyLockCount];
}

// Masks fetched concurrently can fail together; one dialog says it, the others would stack.
std::atomic<bool> gReportingMaskAllocationFailure(false);
} // anonymous namespace

ImagePtr
RotoDrawableItem::renderMaskFromStroke(const ImageLayerDesc& components,
                                       const double time,
                                       const ViewIdx view,
                                       const ImageBitDepthEnum depth,
                                       const unsigned int mipmapLevel,
                                       const RectD& rotoNodeSrcRod)
{
    NodePtr node = getContext()->getNode();
    ImagePtr image; // = stroke->getStrokeTimePreview();
    RotoRenderProfile::Scope profile(RotoRenderProfile::eKindMask, time, mipmapLevel);
    if (profile.active()) {
        profile.setNames(node->getScriptName_mt_safe(), getScriptName(), dynamic_cast<RotoStrokeItem*>(this) ? "stroke" : "bezier");
    }

#ifdef NATRON_ROTO_INVERTIBLE
    const bool inverted = getInverted(time);
#else
    const bool inverted = false;
#endif

    // Keyed on the item's own content rather than its Merge node's hash, which also covers the
    // tree upstream, so an upstream edit keeps every mask. The Merge hash still guards the store
    // and decides the salt, as it covers the item's content.
    const NodePtr mergeNode = getMergeNode();
    const EffectInstancePtr mergeEffect = mergeNode->getEffectInstance();
    const U64 mergeNodeHash = mergeEffect->getRenderHash();
    const RenderContextPtr mergeContext = mergeEffect->getCurrentRestrictedRenderContext();
    const U64 contentHash = getContentHash();
    // An inactive item's mask is empty, so it is kept to its frame rather than served at frames
    // where the item is active.
    const bool frameInvariant = isActivated(time) && isMaskFrameInvariant(contentHash);
    U64 rotoHash;
    {
        Hash64 hash;
        hash.append<U64>(0x726f746f6d61736bULL);
        hash.append(contentHash);
        hash.append<U64>(mergeContext ? mergeContext->hash() : 0);
        if (inverted) {
            hash.append(rotoNodeSrcRod.x1);
            hash.append(rotoNodeSrcRod.y1);
            hash.append(rotoNodeSrcRod.x2);
            hash.append(rotoNodeSrcRod.y2);
        }
        hash.computeHash();
        rotoHash = ContentHasher::withSaltFlag(hash.value(), ContentHasher::isSalted(mergeNodeHash));
    }
    std::unique_ptr<ImageKey> key(new ImageKey(this,
                                               rotoHash,
                                               !frameInvariant,
                                               time,
                                               view,
                                               /*pixelAspect=*/1.,
                                               /*draftMode=*/false,
                                               /*fullScaleWithDownscaleInputs=*/false));

    {
        RotoRenderProfile::StageTimer lookup(RotoRenderProfile::eStageCacheLookup);
        QReadLocker k(&maskKeyLock(rotoHash));
        node->getEffectInstance()->getImageFromCacheAndConvertIfNeeded(true, eStorageModeRAM, eStorageModeRAM, *key, mipmapLevel, NULL, NULL, RectI(), depth, components, EffectInstance::InputImagesMap(), RenderStatsPtr(), OSGLContextAttacherPtr(), &image);
    }

    if (image) {
        profile.setHit(true);
        profile.setPixels((long long)image->getBounds().area());

        return image;
    }
    const CleanHashSnapshot clean(mergeNode, mergeContext);

    RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(this);
    Bezier* isBezier = dynamic_cast<Bezier*>(this);
    double startTime = time, mbFrameStep = 1., endTime = time;
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR
    if (isBezier) {
        int mbType_i = getContext()->getMotionBlurTypeKnob()->getValue();
        bool applyPerShapeMotionBlur = mbType_i == 0;
        if (applyPerShapeMotionBlur) {
            isBezier->getMotionBlurSettings(time, false, &startTime, &endTime, &mbFrameStep);
        }
    }
#endif

    RectD rotoBbox;
    std::list<std::list<std::pair<Point, double> > > strokes;

    if (isStroke) {
        RotoRenderProfile::StageTimer polygon(RotoRenderProfile::eStagePolygon);
        isStroke->evaluateStroke(mipmapLevel, time, &strokes, &rotoBbox);
    } else if (isBezier) {
        RotoRenderProfile::StageTimer polygon(RotoRenderProfile::eStagePolygon);
        bool bboxSet = false;
        for (double t = startTime; t <= endTime; t += mbFrameStep) {
            RectD subBbox = isBezier->getBoundingBox(t, false);
            if (!bboxSet) {
                rotoBbox = subBbox;
                bboxSet = true;
            } else {
                rotoBbox.merge(subBbox);
            }
        }
        if (isBezier->isOpenBezier(false)) {
            std::list<std::list<ParametricPoint> > decastelJauPolygon;
            isBezier->evaluateAtTime_DeCasteljau_autoNbPoints(false, time, mipmapLevel, &decastelJauPolygon, 0);
            std::list<std::pair<Point, double> > points;
            for (std::list<std::list<ParametricPoint> > ::iterator it = decastelJauPolygon.begin(); it != decastelJauPolygon.end(); ++it) {
                for (std::list<ParametricPoint>::iterator it2 = it->begin(); it2 != it->end(); ++it2) {
                    Point p = {it2->x, it2->y};
                    points.push_back( std::make_pair(p, 1.) );
                }
            }
            if ( !points.empty() ) {
                strokes.push_back(points);
            }
        }
    }


    if (inverted) {
        // When inverted we at least need to have the RoD of the source of the Roto inverted
        rotoBbox.merge(rotoNodeSrcRod);
    }

    const RectI pixelRod = rotoBbox.toPixelEnclosing(mipmapLevel, 1.);
    profile.setPixels((long long)pixelRod.area());

    ImageParamsPtr params = Image::makeParams(rotoBbox,
                                              pixelRod,
                                              1., // par
                                              mipmapLevel,
                                              false,
                                              components,
                                              depth,
                                              node->getEffectInstance()->getRenderMetadata(time, view)->getOutputFielding());
    /*
       At this point we take the key's lock so that no other thread can retrieve this image from the cache while it has not been
       finished rendering. You might wonder why we do this differently here than in EffectInstance::renderRoI, this is because we do not use
       the trimap and notification system here in the rotocontext, which would be to much just for this small object, rather we just lock
       it once, which is fine.
     */
    QWriteLocker k(&maskKeyLock(rotoHash));
    bool drawnMeanwhile = false;
    {
        RotoRenderProfile::StageTimer allocate(RotoRenderProfile::eStageAllocate);
        drawnMeanwhile = appPTR->getImageOrCreate(*key, params, &image);
        if (image && !drawnMeanwhile) {
            image->allocateMemory();
        }
    }
    if (image && drawnMeanwhile) {
        // Entries under this key are only made under its lock and are removed there unless whole,
        // so one found here is finished; drawing it again would expose its readers to the redraw.
        profile.setHit(true);
        profile.setPixels((long long)image->getBounds().area());

        return image;
    }
    if (!image) {
        std::stringstream ss;
        ss << "Failed to allocate an image of ";
        std::size_t size = params->getStorageInfo().bounds.area() * params->getStorageInfo().numComponents * params->getStorageInfo().dataTypeSize;
        ss << printAsRAM( size ).toStdString();
        if (!gReportingMaskAllocationFailure.exchange(true)) {
            Dialogs::errorDialog(tr("Out of memory").toStdString(), ss.str());
            gReportingMaskAllocationFailure = false;
        } else {
            qDebug() << "Out of memory:" << ss.str().c_str();
        }

        return image;
    }

    double rasterNs = 0.;
    {
        CacheRecomputeStopwatch watch;
        image = renderMaskInternal(pixelRod, components, startTime, endTime, mbFrameStep, time, inverted, depth, mipmapLevel, strokes, image);
        rasterNs = watch.ownNs();
    }
    if (image) {
        // Gives eviction the mask's real cost rather than the unmeasured default.
        image->getEntryHeader()->recomputeCostNs.store(CacheEviction::costAfterRender(0.f, rasterNs, 1., 1.));
    }
    if (image && !clean.allowsStoreUnder(mergeNodeHash)) {
        // An edit or a mark came while drawing: the mask may be another state's.
        appPTR->removeFromNodeCache(image);
    }

    return image;
} // RotoDrawableItem::renderMaskFromStroke

ImagePtr
RotoDrawableItem::renderMaskInternal(const RectI& roi,
                                     const ImageLayerDesc& components,
                                     const double startTime,
                                     const double endTime,
                                     const double timeStep,
                                     const double time,
                                     const bool inverted,
                                     const ImageBitDepthEnum depth,
                                     const unsigned int mipmapLevel,
                                     const std::list<std::list<std::pair<Point, double>>>& strokes,
                                     const ImagePtr& image)
{
    NodePtr node = getContext()->getNode();
    RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(this);
    Bezier* isBezier = dynamic_cast<Bezier*>(this);

    assert(isStroke || isBezier);
    std::vector<EffectInstancePtr> renderers;
    for (const NodePtr& n : { getEffectNode(), getMergeNode(), node }) {
        EffectInstancePtr effect = n ? n->getEffectInstance() : EffectInstancePtr();
        if (effect) {
            renderers.push_back(effect);
        }
    }
    RenderCancellation cancel([&renderers]() {
        for (const EffectInstancePtr& effect : renderers) {
            if (effect->aborted()) {
                return true;
            }
        }

        return false;
    });

    if (!isStroke && isBezier && !isBezier->isOpenBezier(false)) {
        double shapeColor[3];
        getColor(time, shapeColor);
        const double opacity = getOpacity(time);
        const RotoContextPrivate::AlphaTileSink sink = [&](const RectI& tile, const float* alpha) {
            RotoRenderProfile::StageTimer conversion(RotoRenderProfile::eStageConversion);
            switch (depth) {
            case eImageBitDepthFloat:
                convertAlphaToNatronImage<float, 1>(alpha, image.get(), tile, shapeColor, opacity, inverted);
                break;
            case eImageBitDepthByte:
                convertAlphaToNatronImage<unsigned char, 255>(alpha, image.get(), tile, shapeColor, opacity, inverted);
                break;
            case eImageBitDepthShort:
                convertAlphaToNatronImage<unsigned short, 65535>(alpha, image.get(), tile, shapeColor, opacity, inverted);
                break;
            case eImageBitDepthHalf:
            case eImageBitDepthNone:
                assert(false);
                break;
            }
        };
        const bool rendered = RotoContextPrivate::renderBezier(isBezier, time, startTime, endTime, timeStep, mipmapLevel, 1., 1., roi, sink, &cancel);
        if (!rendered) {
            // The cache already holds the image, which is only partly drawn.
            appPTR->removeFromNodeCache(image);

            return ImagePtr();
        }

        return image;
    }

    cairo_format_t cairoImgFormat;
    int srcNComps;
    bool doBuildUp = true;

    if (isStroke) {
        //Motion-blur is not supported for strokes
        assert(startTime == endTime);

        doBuildUp = getBuildupKnob()->getValueAtTime(time);
        //For the non build-up case, we use the LIGHTEN compositing operator, which only works on colors
        if ( !doBuildUp || (components.getNumComponents() > 1) ) {
            cairoImgFormat = CAIRO_FORMAT_ARGB32;
            srcNComps = 4;
        } else {
            cairoImgFormat = CAIRO_FORMAT_A8;
            srcNComps = 1;
        }
    } else {
        cairoImgFormat = CAIRO_FORMAT_A8;
        srcNComps = 1;
    }


    double shapeColor[3];
    getColor(time, shapeColor);

    double opacity = getOpacity(time);

    RotoContextPrivate::StrokeDabs dabs;
    {
        RotoRenderProfile::StageTimer setup(RotoRenderProfile::eStageFeatherSetup);
        RotoContextPrivate::evaluateStrokeDabs(strokes, 0, this, opacity, time, mipmapLevel, &dabs);
    }

    const bool useOpacityToConvert = (isBezier != 0);
    bool rendered = false;
    try {
        std::optional<RotoRenderProfile::StageTimer> fill;
        fill.emplace(RotoRenderProfile::eStageFill);
        rendered = RotoContextPrivate::renderStrokeDabsInBands(dabs, roi, cairoImgFormat, doBuildUp, opacity, RotoContextPrivate::strokeBandCount(roi), cancel, [&](const RectI& band, cairo_surface_t* surface) {
            fill.reset();
            RotoRenderProfile::StageTimer conversion(RotoRenderProfile::eStageConversion);
            switch (depth) {
            case eImageBitDepthFloat:
                convertCairoImageToNatronImage_noColor<float, 1>(surface, srcNComps, image.get(), band, shapeColor, opacity, inverted, useOpacityToConvert);
                break;
            case eImageBitDepthByte:
                convertCairoImageToNatronImage_noColor<unsigned char, 255>(surface, srcNComps, image.get(), band, shapeColor, opacity, inverted, useOpacityToConvert);
                break;
            case eImageBitDepthShort:
                convertCairoImageToNatronImage_noColor<unsigned short, 65535>(surface, srcNComps, image.get(), band, shapeColor, opacity, inverted, useOpacityToConvert);
                break;
            case eImageBitDepthHalf:
            case eImageBitDepthNone:
                assert(false);
                break;
            }
        });
    } catch (const std::bad_alloc&) {
        rendered = false;
    }
    if (!rendered) {
        // The cache already holds the image, which is only partly drawn.
        appPTR->removeFromNodeCache(image);

        return ImagePtr();
    }

    return image;
} // RotoDrawableItem::renderMaskInternal

bool
Bezier::rasterizeCoverage(double time,
                          unsigned int mipmapLevel,
                          const RectI& roi,
                          std::vector<float>* coverage) const
{
    try {
        coverage->assign((std::size_t)std::max(0, roi.width()) * (std::size_t)std::max(0, roi.height()), 0.f);
    } catch (const std::bad_alloc&) {
        coverage->clear();

        return false;
    }
    if (roi.isNull() || !isCurveFinished(false) || isOpenBezier(false) || !isActivated(time) || (getControlPointsCount(false) <= 1)) {
        return false;
    }

    const std::size_t width = (std::size_t)roi.width();
    bool any = false;
    const bool rendered = RotoContextPrivate::renderBezier(this, time, time, time, 1., mipmapLevel, 1., 1., roi, [&](const RectI& tile, const float* alpha) {
        const std::size_t area = width * (std::size_t)tile.height();
        std::copy(alpha, alpha + area, &(*coverage)[(std::size_t)(tile.y1 - roi.y1) * width]);
        for (std::size_t i = 0; i < area && !any; ++i) {
            any = alpha[i] > 0.f;
        }
    });
    if (!rendered) {
        coverage->clear();

        return false;
    }

    return any;
}

static inline
double
hardnessGaussLookup(double f)
{
    //2 hyperbolas + 1 parabola to approximate a gauss function
    if (f < -0.5) {
        f = -1. - f;

        return (2. * f * f);
    }

    if (f < 0.5) {
        return (1. - 2. * f * f);
    }
    f = 1. - f;

    return (2. * f * f);
}

void
RotoContextPrivate::renderDot(cairo_t* cr,
                              std::vector<cairo_pattern_t*>* dotPatterns,
                              const Point &center,
                              double internalDotRadius,
                              double externalDotRadius,
                              double pressure,
                              bool doBuildUp,
                              const std::vector<std::pair<double, double> >& opacityStops,
                              double opacity)
{
    if ( !opacityStops.empty() ) {
        cairo_pattern_t* pattern;
        // sometimes, Qt gives a pressure level > 1... so we clamp it
        int pressureInt = int(std::max( 0., std::min(pressure, 1.) ) * (ROTO_PRESSURE_LEVELS - 1) + 0.5);
        assert(pressureInt >= 0 && pressureInt < ROTO_PRESSURE_LEVELS);
        if (dotPatterns && (*dotPatterns)[pressureInt]) {
            pattern = (*dotPatterns)[pressureInt];
        } else {
            pattern = cairo_pattern_create_radial(0, 0, internalDotRadius, 0, 0, externalDotRadius);
            for (std::size_t i = 0; i < opacityStops.size(); ++i) {
                if (doBuildUp) {
                    cairo_pattern_add_color_stop_rgba(pattern, opacityStops[i].first, 1., 1., 1., opacityStops[i].second);
                } else {
                    cairo_pattern_add_color_stop_rgba(pattern, opacityStops[i].first, opacityStops[i].second, opacityStops[i].second, opacityStops[i].second, 1);
                }
            }
            //dotPatterns[pressureInt] = pattern;
        }
        cairo_translate(cr, center.x, center.y);
        cairo_set_source(cr, pattern);
        cairo_translate(cr, -center.x, -center.y);
    } else {
        if (doBuildUp) {
            cairo_set_source_rgba(cr, 1., 1., 1., opacity);
        } else {
            cairo_set_source_rgba(cr, opacity, opacity, opacity, 1.);
        }
    }
#ifdef DEBUG
    //Make sure the dot we are about to render falls inside the clip region, otherwise the bounds of the image are mis-calculated.
    cairo_surface_t* target = cairo_get_target(cr);
    int w = cairo_image_surface_get_width(target);
    int h = cairo_image_surface_get_height(target);
    double x1, y1;
    cairo_surface_get_device_offset(target, &x1, &y1);
    assert(std::floor(center.x - externalDotRadius) >= -x1 && std::floor(center.x + externalDotRadius) < -x1 + w &&
           std::floor(center.y - externalDotRadius) >= -y1 && std::floor(center.y + externalDotRadius) < -y1 + h);
#endif
    cairo_arc(cr, center.x, center.y, externalDotRadius, 0, M_PI * 2);
    cairo_fill(cr);
}

void
getRenderDotParams(double alpha,
                   double brushSizePixel,
                   double brushHardness,
                   double brushSpacing,
                   double pressure,
                   bool pressureAffectsOpacity,
                   bool pressureAffectsSize,
                   bool pressureAffectsHardness,
                   double* internalDotRadius,
                   double* externalDotRadius,
                   double* spacing,
                   std::vector<std::pair<double, double>>* opacityStops)
{
    if (pressureAffectsSize) {
        brushSizePixel *= pressure;
    }
    if (pressureAffectsHardness) {
        brushHardness *= pressure;
    }
    if (pressureAffectsOpacity) {
        alpha *= pressure;
    }

    *internalDotRadius = std::max(brushSizePixel * brushHardness, 1.) / 2.;
    *externalDotRadius = std::max(brushSizePixel, 1.) / 2.;
    *spacing = *externalDotRadius * 2. * brushSpacing;


    opacityStops->clear();

    double exp = brushHardness != 1.0 ?  0.4 / (1.0 - brushHardness) : 0.;
    const int maxStops = 8;
    double incr = 1. / maxStops;

    if (brushHardness != 1.) {
        for (double d = 0; d <= 1.; d += incr) {
            double o = hardnessGaussLookup( std::pow(d, exp) );
            opacityStops->push_back( std::make_pair(d, o * alpha) );
        }
    }
}

double
RotoContextPrivate::evaluateStrokeDabs(const std::list<std::list<std::pair<Point, double>>>& strokes,
                                       double distToNext,
                                       const RotoDrawableItem* stroke,
                                       double alpha,
                                       double time,
                                       unsigned int mipmapLevel,
                                       StrokeDabs* dabs)
{
    if (strokes.empty()) {
        return distToNext;
    }

    if (!stroke || !stroke->isActivated(time)) {
        return distToNext;
    }

    KnobDoublePtr brushSizeKnob = stroke->getBrushSizeKnob();
    double brushSize = brushSizeKnob->getValueAtTime(time);
    KnobDoublePtr brushSpacingKnob = stroke->getBrushSpacingKnob();
    double brushSpacing = brushSpacingKnob->getValueAtTime(time);
    if (brushSpacing == 0.) {
        return distToNext;
    }

    brushSpacing = std::max(brushSpacing, 0.05);

    KnobDoublePtr brushHardnessKnob = stroke->getBrushHardnessKnob();
    double brushHardness = brushHardnessKnob->getValueAtTime(time);
    KnobDoublePtr visiblePortionKnob = stroke->getBrushVisiblePortionKnob();
    double writeOnStart = visiblePortionKnob->getValueAtTime(time, 0);
    double writeOnEnd = visiblePortionKnob->getValueAtTime(time, 1);
    if ((writeOnEnd - writeOnStart) <= 0.) {
        return distToNext;
    }

    KnobBoolPtr pressureOpacityKnob = stroke->getPressureOpacityKnob();
    KnobBoolPtr pressureSizeKnob = stroke->getPressureSizeKnob();
    KnobBoolPtr pressureHardnessKnob = stroke->getPressureHardnessKnob();
    bool pressureAffectsOpacity = pressureOpacityKnob->getValueAtTime(time);
    bool pressureAffectsSize = pressureSizeKnob->getValueAtTime(time);
    bool pressureAffectsHardness = pressureHardnessKnob->getValueAtTime(time);
    double brushSizePixel = brushSize;
    if (mipmapLevel != 0) {
        brushSizePixel = std::max(1., brushSizePixel / (1 << mipmapLevel));
    }

    std::vector<std::pair<double, double>> opacityStops;
    const auto addDab = [&](const Point& center, double pressure) {
        StrokeDab dab;
        double spacing;
        getRenderDotParams(alpha, brushSizePixel, brushHardness, brushSpacing, pressure, pressureAffectsOpacity, pressureAffectsSize, pressureAffectsHardness, &dab.internalRadius, &dab.externalRadius, &spacing, &opacityStops);
        if (dabs->stopLists.empty() || (dabs->stopLists.back() != opacityStops)) {
            dabs->stopLists.push_back(opacityStops);
        }
        dab.center = center;
        dab.pressure = pressure;
        dab.stops = (int)dabs->stopLists.size() - 1;
        dabs->dabs.push_back(dab);

        return spacing;
    };

    for (std::list<std::list<std::pair<Point, double>>>::const_iterator strokeIt = strokes.begin(); strokeIt != strokes.end(); ++strokeIt) {
        int firstPoint = (int)std::floor((strokeIt->size() * writeOnStart));
        int endPoint = (int)std::ceil((strokeIt->size() * writeOnEnd));
        assert(firstPoint >= 0 && firstPoint < (int)strokeIt->size() && endPoint > firstPoint && endPoint <= (int)strokeIt->size());

        /// The visible portion of the paint's stroke with points adjusted to pixel coordinates
        std::list<std::pair<Point, double>> visiblePortion;
        std::list<std::pair<Point, double>>::const_iterator startingIt = strokeIt->begin();
        std::list<std::pair<Point, double>>::const_iterator endingIt = strokeIt->begin();
        std::advance(startingIt, firstPoint);
        std::advance(endingIt, endPoint);
        for (std::list<std::pair<Point, double>>::const_iterator it = startingIt; it != endingIt; ++it) {
            visiblePortion.push_back(*it);
        }
        if (visiblePortion.empty()) {
            return distToNext;
        }

        std::list<std::pair<Point, double>>::iterator it = visiblePortion.begin();

        if (visiblePortion.size() == 1) {
            addDab(it->first, it->second);
            continue;
        }

        std::list<std::pair<Point, double>>::iterator next = it;
        ++next;

        while (next != visiblePortion.end()) {
            // Render for each point a dot. Spacing is a percentage of brushSize:
            // Spacing at 1 means no dot is overlapping another (so the spacing is in fact brushSize)
            // Spacing at 0 we do not render the stroke

            double dist = std::sqrt((next->first.x - it->first.x) * (next->first.x - it->first.x) + (next->first.y - it->first.y) * (next->first.y - it->first.y));

            // while the next point can be drawn on this segment, draw a point and advance
            while (distToNext <= dist) {
                double a = dist == 0. ? 0. : distToNext / dist;
                Point center = {
                    it->first.x * (1 - a) + next->first.x * a,
                    it->first.y * (1 - a) + next->first.y * a
                };
                double pressure = it->second * (1 - a) + next->second * a;

                distToNext += addDab(center, pressure);
            }

            // go to the next segment
            distToNext -= dist;
            ++next;
            ++it;
        }
    }

    return distToNext;
} // RotoContextPrivate::evaluateStrokeDabs

double
RotoContextPrivate::renderStroke(cairo_t* cr,
                                 std::vector<cairo_pattern_t*>& dotPatterns,
                                 const std::list<std::list<std::pair<Point, double>>>& strokes,
                                 double distToNext,
                                 const RotoDrawableItem* stroke,
                                 bool doBuildup,
                                 double alpha,
                                 double time,
                                 unsigned int mipmapLevel)
{
    if (strokes.empty()) {
        return distToNext;
    }

    if (!stroke || !stroke->isActivated(time)) {
        return distToNext;
    }

    assert(dotPatterns.size() == ROTO_PRESSURE_LEVELS);

    KnobDoublePtr brushSizeKnob = stroke->getBrushSizeKnob();
    double brushSize = brushSizeKnob->getValueAtTime(time);
    KnobDoublePtr brushSpacingKnob = stroke->getBrushSpacingKnob();
    double brushSpacing = brushSpacingKnob->getValueAtTime(time);
    if (brushSpacing == 0.) {
        return distToNext;
    }

    brushSpacing = std::max(brushSpacing, 0.05);

    KnobDoublePtr brushHardnessKnob = stroke->getBrushHardnessKnob();
    double brushHardness = brushHardnessKnob->getValueAtTime(time);
    KnobDoublePtr visiblePortionKnob = stroke->getBrushVisiblePortionKnob();
    double writeOnStart = visiblePortionKnob->getValueAtTime(time, 0);
    double writeOnEnd = visiblePortionKnob->getValueAtTime(time, 1);
    if ((writeOnEnd - writeOnStart) <= 0.) {
        return distToNext;
    }

    KnobBoolPtr pressureOpacityKnob = stroke->getPressureOpacityKnob();
    KnobBoolPtr pressureSizeKnob = stroke->getPressureSizeKnob();
    KnobBoolPtr pressureHardnessKnob = stroke->getPressureHardnessKnob();
    bool pressureAffectsOpacity = pressureOpacityKnob->getValueAtTime(time);
    bool pressureAffectsSize = pressureSizeKnob->getValueAtTime(time);
    bool pressureAffectsHardness = pressureHardnessKnob->getValueAtTime(time);
    double brushSizePixel = brushSize;
    if (mipmapLevel != 0) {
        brushSizePixel = std::max(1., brushSizePixel / (1 << mipmapLevel));
    }
    cairo_set_operator(cr, doBuildup ? CAIRO_OPERATOR_OVER : CAIRO_OPERATOR_LIGHTEN);

    for (std::list<std::list<std::pair<Point, double>>>::const_iterator strokeIt = strokes.begin(); strokeIt != strokes.end(); ++strokeIt) {
        int firstPoint = (int)std::floor((strokeIt->size() * writeOnStart));
        int endPoint = (int)std::ceil((strokeIt->size() * writeOnEnd));
        assert(firstPoint >= 0 && firstPoint < (int)strokeIt->size() && endPoint > firstPoint && endPoint <= (int)strokeIt->size());

        /// The visible portion of the paint's stroke with points adjusted to pixel coordinates
        std::list<std::pair<Point, double>> visiblePortion;
        std::list<std::pair<Point, double>>::const_iterator startingIt = strokeIt->begin();
        std::list<std::pair<Point, double>>::const_iterator endingIt = strokeIt->begin();
        std::advance(startingIt, firstPoint);
        std::advance(endingIt, endPoint);
        for (std::list<std::pair<Point, double>>::const_iterator it = startingIt; it != endingIt; ++it) {
            visiblePortion.push_back(*it);
        }
        if (visiblePortion.empty()) {
            return distToNext;
        }

        std::list<std::pair<Point, double>>::iterator it = visiblePortion.begin();

        if (visiblePortion.size() == 1) {
            double internalDotRadius, externalDotRadius, spacing;
            std::vector<std::pair<double, double>> opacityStops;
            getRenderDotParams(alpha, brushSizePixel, brushHardness, brushSpacing, it->second, pressureAffectsOpacity, pressureAffectsSize, pressureAffectsHardness, &internalDotRadius, &externalDotRadius, &spacing, &opacityStops);
            renderDot(cr, &dotPatterns, it->first, internalDotRadius, externalDotRadius, it->second, doBuildup, opacityStops, alpha);
            continue;
        }

        std::list<std::pair<Point, double>>::iterator next = it;
        ++next;

        while (next != visiblePortion.end()) {
            // Render for each point a dot. Spacing is a percentage of brushSize:
            // Spacing at 1 means no dot is overlapping another (so the spacing is in fact brushSize)
            // Spacing at 0 we do not render the stroke

            double dist = std::sqrt((next->first.x - it->first.x) * (next->first.x - it->first.x) + (next->first.y - it->first.y) * (next->first.y - it->first.y));

            // while the next point can be drawn on this segment, draw a point and advance
            while (distToNext <= dist) {
                double a = dist == 0. ? 0. : distToNext / dist;
                Point center = {
                    it->first.x * (1 - a) + next->first.x * a,
                    it->first.y * (1 - a) + next->first.y * a
                };
                double pressure = it->second * (1 - a) + next->second * a;

                // draw the dot
                double internalDotRadius, externalDotRadius, spacing;
                std::vector<std::pair<double, double>> opacityStops;
                getRenderDotParams(alpha, brushSizePixel, brushHardness, brushSpacing, pressure, pressureAffectsOpacity, pressureAffectsSize, pressureAffectsHardness, &internalDotRadius, &externalDotRadius, &spacing, &opacityStops);
                renderDot(cr, &dotPatterns, center, internalDotRadius, externalDotRadius, pressure, doBuildup, opacityStops, alpha);

                distToNext += spacing;
            }

            // go to the next segment
            distToNext -= dist;
            ++next;
            ++it;
        }
    }

    return distToNext;
} // RotoContextPrivate::renderStroke

namespace {

// Fewer rows than this per band cost more in dabs drawn into several bands than they save.
const int kMinStrokeBandRows = 64;

// How many dabs a band draws between two checks for an abort.
const std::size_t kStrokeAbortCheckDabs = 32;

// Covers cairo's arc approximation and path flattening tolerances, so a dab is never left out of
// a band it touches.
const double kStrokeDabRowMargin = 2.;

// renderDot() without its pattern cache and with dabs that may reach past the surface, which
// clips them. A pattern is kept while the dabs that follow are drawn with the same radii and stops.
class StrokeBandPainter {
public:
    StrokeBandPainter(cairo_t* cr,
                      bool doBuildUp,
                      double opacity)
        : _cr(cr)
        , _doBuildUp(doBuildUp)
        , _opacity(opacity)
    {
    }

    StrokeBandPainter(const StrokeBandPainter&) = delete;
    StrokeBandPainter& operator=(const StrokeBandPainter&) = delete;

    ~StrokeBandPainter()
    {
        if (_pattern) {
            cairo_pattern_destroy(_pattern);
        }
    }

    void draw(const RotoContextPrivate::StrokeDab& dab,
              const std::vector<std::pair<double, double>>& opacityStops)
    {
        if (!opacityStops.empty()) {
            if (!_pattern || (dab.stops != _stops) || (dab.internalRadius != _internalRadius) || (dab.externalRadius != _externalRadius)) {
                if (_pattern) {
                    cairo_pattern_destroy(_pattern);
                }
                _pattern = cairo_pattern_create_radial(0, 0, dab.internalRadius, 0, 0, dab.externalRadius);
                for (std::size_t i = 0; i < opacityStops.size(); ++i) {
                    if (_doBuildUp) {
                        cairo_pattern_add_color_stop_rgba(_pattern, opacityStops[i].first, 1., 1., 1., opacityStops[i].second);
                    } else {
                        cairo_pattern_add_color_stop_rgba(_pattern, opacityStops[i].first, opacityStops[i].second, opacityStops[i].second, opacityStops[i].second, 1);
                    }
                }
                _stops = dab.stops;
                _internalRadius = dab.internalRadius;
                _externalRadius = dab.externalRadius;
            }
            cairo_translate(_cr, dab.center.x, dab.center.y);
            cairo_set_source(_cr, _pattern);
            cairo_translate(_cr, -dab.center.x, -dab.center.y);
        } else {
            if (_doBuildUp) {
                cairo_set_source_rgba(_cr, 1., 1., 1., _opacity);
            } else {
                cairo_set_source_rgba(_cr, _opacity, _opacity, _opacity, 1.);
            }
        }
        cairo_arc(_cr, dab.center.x, dab.center.y, dab.externalRadius, 0, M_PI * 2);
        cairo_fill(_cr);
    }

private:
    cairo_t* _cr;
    const bool _doBuildUp;
    const double _opacity;
    cairo_pattern_t* _pattern = nullptr;
    int _stops = -1;
    double _internalRadius = 0.;
    double _externalRadius = 0.;
};

} // namespace

int
RotoContextPrivate::strokeBandCount(const RectI& roi)
{
    if (roi.isNull() || ((qint64)roi.width() * roi.height() < kMinParallelRowBandArea) || !appPTR) {
        return 1;
    }

    return std::max(1, std::min(appPTR->getNCPUsAvailableForEffect(), roi.height() / kMinStrokeBandRows));
}

bool
RotoContextPrivate::renderStrokeDabsInBands(const StrokeDabs& dabs,
                                            const RectI& roi,
                                            cairo_format_t format,
                                            bool doBuildUp,
                                            double opacity,
                                            int nBands,
                                            RenderCancellation& cancel,
                                            const StrokeBandSink& sink)
{
    if (roi.isNull()) {
        return !cancel.check();
    }
    nBands = std::max(1, std::min(nBands, roi.height()));
    const int rowsPerBand = (roi.height() + nBands - 1) / nBands;
    std::vector<RectI> bands;
    for (int y = roi.y1; y < roi.y2; y += rowsPerBand) {
        bands.push_back(RectI(roi.x1, y, roi.x2, std::min(y + rowsPerBand, roi.y2)));
    }

    std::vector<std::vector<std::size_t>> bandDabs(bands.size());
    for (std::size_t i = 0; i < dabs.dabs.size(); ++i) {
        const StrokeDab& dab = dabs.dabs[i];
        const double reach = dab.externalRadius + kStrokeDabRowMargin;
        const double top = std::floor(dab.center.y - reach) - roi.y1;
        const double bottom = std::ceil(dab.center.y + reach) - roi.y1;
        if ((bottom < 0.) || (top >= (double)roi.height())) {
            continue;
        }
        const int first = (int)(std::max(0., top) / rowsPerBand);
        const int last = (int)(std::min((double)roi.height() - 1., bottom) / rowsPerBand);
        for (int b = first; b <= last && b < (int)bands.size(); ++b) {
            bandDabs[b].push_back(i);
        }
    }

    std::vector<std::unique_ptr<CairoImageWrapper>> surfaces(bands.size());
    std::atomic<bool> failed(false);
    const std::function<void(int)> renderBand = [&](int b) {
        const RectI& band = bands[b];
        std::unique_ptr<CairoImageWrapper> wrapper(new CairoImageWrapper);
        wrapper->cairoImg = cairo_image_surface_create(format, band.width(), band.height());
        if (cairo_surface_status(wrapper->cairoImg) != CAIRO_STATUS_SUCCESS) {
            failed = true;

            return;
        }
        cairo_surface_set_device_offset(wrapper->cairoImg, -band.x1, -band.y1);
        wrapper->ctx = cairo_create(wrapper->cairoImg);
        cairo_set_fill_rule(wrapper->ctx, CAIRO_FILL_RULE_WINDING);
        cairo_set_antialias(wrapper->ctx, CAIRO_ANTIALIAS_NONE);
        cairo_set_operator(wrapper->ctx, doBuildUp ? CAIRO_OPERATOR_OVER : CAIRO_OPERATOR_LIGHTEN);
        {
            StrokeBandPainter painter(wrapper->ctx, doBuildUp, opacity);
            const std::vector<std::size_t>& indices = bandDabs[b];
            for (std::size_t i = 0; i < indices.size(); ++i) {
                if (((i % kStrokeAbortCheckDabs) == 0) && cancel.check()) {
                    return;
                }
                const StrokeDab& dab = dabs.dabs[indices[i]];
                painter.draw(dab, dabs.stopLists[dab.stops]);
            }
        }
        cairo_surface_flush(wrapper->cairoImg);
        if (cairo_status(wrapper->ctx) != CAIRO_STATUS_SUCCESS) {
            failed = true;

            return;
        }
        surfaces[b] = std::move(wrapper);
    };

    parallelForCancellable((int)bands.size(), nBands, cancel, renderBand);
    if (failed || cancel.check()) {
        return false;
    }
    for (std::size_t b = 0; b < bands.size(); ++b) {
        if (!surfaces[b]) {
            return false;
        }
        sink(bands[b], surfaces[b]->cairoImg);
    }

    return true;
} // RotoContextPrivate::renderStrokeDabsInBands

bool
RotoContext::allocateAndRenderSingleDotStroke(int brushSizePixel,
                                              double brushHardness,
                                              double alpha,
                                              CairoImageWrapper& wrapper)
{
    wrapper.cairoImg = cairo_image_surface_create(CAIRO_FORMAT_A8, brushSizePixel + 1, brushSizePixel + 1);
    cairo_surface_set_device_offset(wrapper.cairoImg, 0, 0);
    if (cairo_surface_status(wrapper.cairoImg) != CAIRO_STATUS_SUCCESS) {
        return false;
    }
    wrapper.ctx = cairo_create(wrapper.cairoImg);
    //cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD); // creates holes on self-overlapping shapes
    cairo_set_fill_rule(wrapper.ctx, CAIRO_FILL_RULE_WINDING);

    // these Roto shapes must be rendered WITHOUT antialias, or the junction between the inner
    // polygon and the feather zone will have artifacts. This is partly due to the fact that cairo
    // meshes are not antialiased.
    // Use a default feather distance of 1 pixel instead!
    // UPDATE: unfortunately, this produces less artifacts, but there are still some remaining (use opacity=0.5 to test)
    // maybe the inner polygon should be made of mesh patterns too?
    cairo_set_antialias(wrapper.ctx, CAIRO_ANTIALIAS_NONE);

    cairo_set_operator(wrapper.ctx, CAIRO_OPERATOR_OVER);

    double internalDotRadius, externalDotRadius, spacing;
    std::vector<std::pair<double, double> > opacityStops;
    Point p;
    p.x = brushSizePixel / 2.;
    p.y = brushSizePixel / 2.;

    const double pressure = 1.;
    const double brushspacing = 0.;

    getRenderDotParams(alpha, brushSizePixel, brushHardness, brushspacing, pressure, false, false, false, &internalDotRadius, &externalDotRadius, &spacing, &opacityStops);
    RotoContextPrivate::renderDot(wrapper.ctx, 0, p, internalDotRadius, externalDotRadius, pressure, true, opacityStops, alpha);

    return true;
}

namespace {

// Large enough to keep every thread of a big machine busy on a tile's feather, small enough that
// a shape whose feather spans tens of thousands of pixels needs no more than a few tens of MB.
const std::size_t kBezierTileArea = 2048 * 2048;

struct BezierRenderSample {
    double time;
    Transform::Matrix3x3 transform;
    std::unique_ptr<RotoFeatherRasterizer> feather;
};

} // namespace

bool
RotoContextPrivate::renderBezier(const Bezier* bezier,
                                 double time,
                                 double startTime, double endTime, double mbFrameStep,
                                 unsigned int mipmapLevel,
                                 double scaleX,
                                 double scaleY,
                                 const RectI& roi,
                                 const AlphaTileSink& sink,
                                 RenderCancellation* cancel)
{
    if (roi.isNull()) {
        return true;
    }
    const auto cancelled = [cancel]() {
        return cancel && cancel->check();
    };
    try {
        std::vector<BezierRenderSample> samples;
        BezierCPs cps;
        if (bezier->isCurveFinished(false) && bezier->isActivated(time) && (bezier->getControlPointsCount(false) > 1)) {
            RotoRenderProfile::StageTimer setup(RotoRenderProfile::eStageFeatherSetup);
            cps = bezier->getControlPoints_mt_safe(false);
            std::vector<RotoFeatherQuad> quads;
            for (double t = startTime; t <= endTime; t += mbFrameStep) {
                const double fallOff = bezier->getFeatherFallOff(t);
                double featherDist = bezier->getFeatherDistance(t);
                if (mipmapLevel != 0) {
                    featherDist /= (1 << mipmapLevel);
                }
                BezierRenderSample sample;
                sample.time = t;
                bezier->getTransformAtTime(t, &sample.transform);
                computeFeatherQuads(bezier, t, mipmapLevel, featherDist, &quads);
                for (std::size_t i = 0; i < quads.size(); ++i) {
                    Point* corners[4] = { &quads[i].inner0, &quads[i].outer0, &quads[i].outer1, &quads[i].inner1 };
                    for (int c = 0; c < 4; ++c) {
                        corners[c]->x *= scaleX;
                        corners[c]->y *= scaleY;
                    }
                }
                sample.feather.reset(new RotoFeatherRasterizer(quads, fallOff));
                samples.push_back(std::move(sample));
            }
        }

        const std::size_t width = (std::size_t)roi.width();
        const int tileRows = (int)std::max<std::size_t>(1, std::min<std::size_t>((std::size_t)roi.height(), kBezierTileArea / width));
        const std::size_t tileCapacity = width * (std::size_t)tileRows;
        std::vector<float> tileAlpha(tileCapacity);
        std::vector<float> layer((samples.size() > 1) ? tileCapacity : 0);
        CairoImageWrapper fill;
        if (!samples.empty()) {
            fill.cairoImg = cairo_image_surface_create(CAIRO_FORMAT_A8, (int)width, tileRows);
            if (cairo_surface_status(fill.cairoImg) != CAIRO_STATUS_SUCCESS) {
                return false;
            }
        }
        double unusedColor[3] = { 1., 1., 1. };

        for (int y1 = roi.y1; y1 < roi.y2; y1 += tileRows) {
            const RectI tile(roi.x1, y1, roi.x2, std::min(roi.y2, y1 + tileRows));
            const std::size_t area = width * (std::size_t)tile.height();
            std::fill(tileAlpha.begin(), tileAlpha.begin() + area, 0.f);
            for (std::size_t si = 0; si < samples.size(); ++si) {
                if (cancelled()) {
                    return false;
                }
                const BezierRenderSample& sample = samples[si];
                float* dst = layer.empty() ? &tileAlpha.front() : &layer.front();

                std::optional<RotoRenderProfile::StageTimer> fillTimer;
                fillTimer.emplace(RotoRenderProfile::eStageFill);
                cairo_surface_flush(fill.cairoImg);
                unsigned char* data = cairo_image_surface_get_data(fill.cairoImg);
                const int stride = cairo_image_surface_get_stride(fill.cairoImg);
                if (!data) {
                    return false;
                }
                std::memset(data, 0, (std::size_t)stride * (std::size_t)tileRows);
                cairo_surface_mark_dirty(fill.cairoImg);
                cairo_surface_set_device_offset(fill.cairoImg, -tile.x1, -tile.y1);
                cairo_t* ctx = cairo_create(fill.cairoImg);
                cairo_set_fill_rule(ctx, CAIRO_FILL_RULE_WINDING);
                // Without antialiasing the fill is exactly 0 or 1, so it meets the feather, which
                // starts at full opacity on the same edge, without a seam.
                cairo_set_antialias(ctx, CAIRO_ANTIALIAS_NONE);
                cairo_scale(ctx, scaleX, scaleY);
                cairo_new_path(ctx);
                renderInternalShape(sample.time, mipmapLevel, unusedColor, 1., sample.transform, ctx, NULL, cps);
                const bool filled = (cairo_status(ctx) == CAIRO_STATUS_SUCCESS);
                cairo_destroy(ctx);
                cairo_surface_flush(fill.cairoImg);
                if (!filled) {
                    return false;
                }
                for (int y = 0; y < tile.height(); ++y) {
                    const unsigned char* src = data + (std::size_t)y * (std::size_t)stride;
                    float* row = dst + (std::size_t)y * width;
                    for (std::size_t x = 0; x < width; ++x) {
                        row[x] = src[x] * (1.f / 255.f);
                    }
                }
                fillTimer.reset();

                RotoRenderProfile::StageTimer featherTimer(RotoRenderProfile::eStageFeather);
                sample.feather->rasterize(tile, dst, cancel);
                if (cancelled()) {
                    return false;
                }

                if (!layer.empty()) {
                    for (std::size_t i = 0; i < area; ++i) {
                        tileAlpha[i] = layer[i] + tileAlpha[i] * (1.f - layer[i]);
                    }
                }
            }
            if (cancelled()) {
                return false;
            }
            sink(tile, &tileAlpha.front());
        }
    } catch (const std::bad_alloc&) {
        return false;
    }

    return true;
} // RotoContextPrivate::renderBezier

void
RotoContextPrivate::computeFeatherQuads(const Bezier* bezier,
                                        double time,
                                        unsigned int mipmapLevel,
                                        double featherDist,
                                        std::vector<RotoFeatherQuad>* quads)
{
    quads->clear();
    /*
     * We descretize the feather control points to obtain a polygon so that the feather distance will be of the same thickness around all the shape.
     * If we were to extend only the end points, the resulting bezier interpolation would create a feather with different thickness around the shape,
     * yielding an unwanted behaviour for the end user.
     */
    ///here is the polygon of the feather bezier
    ///This is used only if the feather distance is different of 0 and the feather points equal
    ///the control points in order to still be able to apply the feather distance.
    std::list<ParametricPoint> featherPolygon;
    std::list<ParametricPoint> bezierPolygon;
    RectD featherPolyBBox;

    featherPolyBBox.setupInfinity();

    std::optional<RotoRenderProfile::StageTimer> polygonTimer;
    polygonTimer.emplace(RotoRenderProfile::eStagePolygon);
    bezier->evaluateFeatherPointsAtTime_DeCasteljau(false, time, mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                                    50,
#else
                                                    1,
#endif
                                                    true, &featherPolygon, &featherPolyBBox);
    bezier->evaluateAtTime_DeCasteljau(false, time, mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                       50,
#else
                                       1,
#endif
                                       &bezierPolygon, NULL);

    bool clockWise = bezier->isFeatherPolygonClockwiseOriented(false, time);
    polygonTimer.reset();

    assert( !featherPolygon.empty() && !bezierPolygon.empty() );
    if (featherPolygon.empty() || bezierPolygon.empty()) {
        return;
    }

    // prepare iterators
    std::list<ParametricPoint>::iterator next = featherPolygon.begin();
    ++next;  // can only be valid since we assert the list is not empty
    if ( next == featherPolygon.end() ) {
        next = featherPolygon.begin();
    }
    std::list<ParametricPoint>::iterator prev = featherPolygon.end();
    --prev; // can only be valid since we assert the list is not empty
    std::list<ParametricPoint>::iterator bezIT = bezierPolygon.begin();
    std::list<ParametricPoint>::iterator prevBez = bezierPolygon.end();
    --prevBez; // can only be valid since we assert the list is not empty

    // prepare p1
    double absFeatherDist = std::abs(featherDist);
    Point p1;
    p1.x = featherPolygon.begin()->x;
    p1.y = featherPolygon.begin()->y;
    double norm = sqrt( (next->x - prev->x) * (next->x - prev->x) + (next->y - prev->y) * (next->y - prev->y) );
    assert(norm != 0);
    double dx = (norm != 0) ? -( (next->y - prev->y) / norm ) : 0;
    double dy = (norm != 0) ? ( (next->x - prev->x) / norm ) : 1;

    if (!clockWise) {
        p1.x -= dx * absFeatherDist;
        p1.y -= dy * absFeatherDist;
    } else {
        p1.x += dx * absFeatherDist;
        p1.y += dy * absFeatherDist;
    }

    Point origin = p1;

    // increment for first iteration
    std::list<ParametricPoint>::iterator cur = featherPolygon.begin();
    // ++cur, ++prev, ++next, ++bezIT, ++prevBez
    // all should be valid, actually
    assert( cur != featherPolygon.end() &&
            prev != featherPolygon.end() &&
            next != featherPolygon.end() &&
            bezIT != bezierPolygon.end() &&
            prevBez != bezierPolygon.end() );
    if ( cur != featherPolygon.end() ) {
        ++cur;
    }
    if ( prev != featherPolygon.end() ) {
        ++prev;
    }
    if ( next != featherPolygon.end() ) {
        ++next;
    }
    if ( bezIT != bezierPolygon.end() ) {
        ++bezIT;
    }
    if ( prevBez != bezierPolygon.end() ) {
        ++prevBez;
    }

    for (;; ++cur) { // for each point in polygon
        if ( next == featherPolygon.end() ) {
            next = featherPolygon.begin();
        }
        if ( prev == featherPolygon.end() ) {
            prev = featherPolygon.begin();
        }
        if ( bezIT == bezierPolygon.end() ) {
            bezIT = bezierPolygon.begin();
        }
        if ( prevBez == bezierPolygon.end() ) {
            prevBez = bezierPolygon.begin();
        }
        bool mustStop = false;
        if ( cur == featherPolygon.end() ) {
            mustStop = true;
            cur = featherPolygon.begin();
        }

        Point p0, p2, p3;
        p0.x = prevBez->x;
        p0.y = prevBez->y;
        p3.x = bezIT->x;
        p3.y = bezIT->y;

        if (!mustStop) {
            norm = sqrt( (next->x - prev->x) * (next->x - prev->x) + (next->y - prev->y) * (next->y - prev->y) );
            if (norm == 0) {
                dx = 0;
                dy = 0;
            } else {
                dx = -( (next->y - prev->y) / norm );
                dy = ( (next->x - prev->x) / norm );
            }
            p2.x = cur->x;
            p2.y = cur->y;

            if (!clockWise) {
                p2.x -= dx * absFeatherDist;
                p2.y -= dy * absFeatherDist;
            } else {
                p2.x += dx * absFeatherDist;
                p2.y += dy * absFeatherDist;
            }
        } else {
            p2.x = origin.x;
            p2.y = origin.y;
        }

        RotoFeatherQuad quad;
        quad.inner0 = p0;
        quad.outer0 = p1;
        quad.outer1 = p2;
        quad.inner1 = p3;
        quads->push_back(quad);

        if (mustStop) {
            break;
        }

        p1 = p2;

        // increment for next iteration
        // ++prev, ++next, ++bezIT, ++prevBez
        if ( prev != featherPolygon.end() ) {
            ++prev;
        }
        if ( next != featherPolygon.end() ) {
            ++next;
        }
        if ( bezIT != bezierPolygon.end() ) {
            ++bezIT;
        }
        if ( prevBez != bezierPolygon.end() ) {
            ++prevBez;
        }
    }  // for each point in polygon
} // RotoContextPrivate::computeFeatherQuads

void
RotoContextPrivate::renderFeather_cairo(const std::list<RotoFeatherVertex>& vertices, double shapeColor[3], double fallOff, cairo_pattern_t * mesh)
{
    // Roto feather is rendered as triangles
    assert(vertices.size() >= 3 && vertices.size() % 3 == 0);

    double fallOffInverse = 1. / fallOff;
    
    std::list<RotoFeatherVertex>::const_iterator next = vertices.begin();
    ++next;
    std::list<RotoFeatherVertex>::const_iterator nextNext = next;
    ++nextNext;
    int index = 0;
    for (std::list<RotoFeatherVertex>::const_iterator it = vertices.begin(); it!=vertices.end(); index += 3) {


        cairo_mesh_pattern_begin_patch(mesh);

        // Only 3 of the 4 vertices are valid
        const RotoFeatherVertex* innerVertices[2] = {0, 0};
        const RotoFeatherVertex* outterVertices[2] = {0, 0};

        {
            int innerIndex = 0;
            int outterIndex = 0;
            if (it->isInner) {
                innerVertices[innerIndex] = &(*it);
                ++innerIndex;
            } else {
                outterVertices[outterIndex] = &(*it);
                ++outterIndex;
            }
            if (next->isInner) {
                assert(innerIndex <= 1);
                if (innerIndex <= 1) {
                    innerVertices[innerIndex] = &(*next);
                    ++innerIndex;
                }
            } else {
                assert(outterIndex <= 1);
                if (outterIndex <= 1) {
                    outterVertices[outterIndex] = &(*next);
                    ++outterIndex;
                }
            }
            if (nextNext->isInner) {
                assert(innerIndex <= 1);
                if (innerIndex <= 1) {
                    innerVertices[innerIndex] = &(*nextNext);
                    ++innerIndex;
                }
            } else {
                assert(outterIndex <= 1);
                if (outterIndex <= 1) {
                    outterVertices[outterIndex] = &(*nextNext);
                    ++outterIndex;
                }
            }
            assert((outterIndex == 1 && innerIndex == 2) || (innerIndex == 1 && outterIndex == 2));
        }
        // make a degenerated coons patch out of the triangle so that we can assign a color to each vertex to emulate simple gouraud shaded triangles
        Point p0, p0p1, p1, p1p0, p2, p2p3, p3p2, p3;
        p0.x = innerVertices[0]->x;
        p0.y = innerVertices[0]->y;
        p1.x = outterVertices[0]->x;
        p1.y = outterVertices[0]->y;
        if (outterVertices[1]) {
            p2.x = outterVertices[1]->x;
            p2.y = outterVertices[1]->y;
        } else {
            // Repeat p1 if only 1 outer vertex
            p2 = p1;
        }
        if (innerVertices[1]) {
            p3.x = innerVertices[1]->x;
            p3.y = innerVertices[1]->y;
        } else {
            // Repeat p0 if only 1 inner vertex
            p3 = p0;
        }


        ///linear interpolation
        p0p1.x = (p0.x * fallOff * 2. + fallOffInverse * p1.x) / (fallOff * 2. + fallOffInverse);
        p0p1.y = (p0.y * fallOff * 2. + fallOffInverse * p1.y) / (fallOff * 2. + fallOffInverse);
        p1p0.x = (p0.x * fallOff + 2. * fallOffInverse * p1.x) / (fallOff + 2. * fallOffInverse);
        p1p0.y = (p0.y * fallOff + 2. * fallOffInverse * p1.y) / (fallOff + 2. * fallOffInverse);


        p2p3.x = (p3.x * fallOff + 2. * fallOffInverse * p2.x) / (fallOff + 2. * fallOffInverse);
        p2p3.y = (p3.y * fallOff + 2. * fallOffInverse * p2.y) / (fallOff + 2. * fallOffInverse);
        p3p2.x = (p3.x * fallOff * 2. + fallOffInverse * p2.x) / (fallOff * 2. + fallOffInverse);
        p3p2.y = (p3.y * fallOff * 2. + fallOffInverse * p2.y) / (fallOff * 2. + fallOffInverse);


        // move to the initial point
        cairo_mesh_pattern_move_to(mesh, p0.x, p0.y);
        cairo_mesh_pattern_curve_to(mesh, p0p1.x, p0p1.y, p1p0.x, p1p0.y, p1.x, p1.y);
        cairo_mesh_pattern_line_to(mesh, p2.x, p2.y);
        cairo_mesh_pattern_curve_to(mesh, p2p3.x, p2p3.y, p3p2.x, p3p2.y, p3.x, p3.y);
        cairo_mesh_pattern_line_to(mesh, p0.x, p0.y);

        // Set the 4 corners color
        // inner is full color

        // IMPORTANT NOTE:
        // The two sqrt below are due to a probable cairo bug.
        // To check whether the bug is present is a given cairo version,
        // make any shape with a very large feather and set
        // opacity to 0.5. Then, zoom on the polygon border to check if the intensity is continuous
        // and approximately equal to 0.5.
        // If the bug if ixed in cairo, please use #if CAIRO_VERSION>xxx to keep compatibility with
        // older Cairo versions.
        cairo_mesh_pattern_set_corner_color_rgba( mesh, 0, shapeColor[0], shapeColor[1], shapeColor[2], 1.);
        // outer is faded
        cairo_mesh_pattern_set_corner_color_rgba(mesh, 1, shapeColor[0], shapeColor[1], shapeColor[2], 0.);
        cairo_mesh_pattern_set_corner_color_rgba(mesh, 2, shapeColor[0], shapeColor[1], shapeColor[2], 0.);
        // inner is full color
        cairo_mesh_pattern_set_corner_color_rgba(mesh, 3, shapeColor[0], shapeColor[1], shapeColor[2], 1.);
        assert(cairo_pattern_status(mesh) == CAIRO_STATUS_SUCCESS);

        cairo_mesh_pattern_end_patch(mesh);


        assert(nextNext != vertices.end());
        ++nextNext;

        // check if we reached the end
        if (nextNext == vertices.end()) {
            break;
        }
        // advance a second time
        ++nextNext;
        if (nextNext == vertices.end()) {
            break;
        }
        // advance a 3rd time
        ++nextNext;
        if (nextNext == vertices.end()) {
            break;
        }

        assert(next != vertices.end());
        ++next;
        assert(next != vertices.end());
        ++next;
        assert(next != vertices.end());
        ++next;
        assert(next != vertices.end());

        assert(it != vertices.end());
        ++it;
        assert(it != vertices.end());
        ++it;
        assert(it != vertices.end());
        ++it;
        assert(it != vertices.end());
    } // for (std::list<RotoFeatherVertex>::const_iterator it = vertices.begin(); it!=vertices.end(); ) 
} // RotoContextPrivate::renderFeather_cairo


struct tessPolygonData
{
    std::list<RotoTriangleFans>* internalFans;
    std::list<RotoTriangles>* internalTriangles;
    std::list<RotoTriangleStrips>* internalStrips;

    std::unique_ptr<RotoTriangleFans> fanBeingEdited;
    std::unique_ptr<RotoTriangles> trianglesBeingEdited;
    std::unique_ptr<RotoTriangleStrips> stripsBeingEdited;

    std::list<std::shared_ptr<Point> > allocatedIntersections;
    unsigned int error;
};

static void tess_begin_primitive_callback(unsigned int which, void *polygonData)
{

    tessPolygonData* myData = (tessPolygonData*)polygonData;
    assert(myData);

    switch (which) {
        case LIBTESS_GL_TRIANGLE_STRIP:
            assert(!myData->stripsBeingEdited);
            // scoped_ptr
            myData->stripsBeingEdited.reset(new RotoTriangleStrips);
            break;
        case LIBTESS_GL_TRIANGLE_FAN:
            assert(!myData->fanBeingEdited);
            // scoped_ptr
            myData->fanBeingEdited.reset(new RotoTriangleFans);
            break;
        case LIBTESS_GL_TRIANGLES:
            assert(!myData->trianglesBeingEdited);
            // scoped_ptr
            myData->trianglesBeingEdited.reset(new RotoTriangles);
            break;
        default:
            assert(false);
            break;
    }
}

static void tess_end_primitive_callback(void *polygonData)
{
    tessPolygonData* myData = (tessPolygonData*)polygonData;
    assert(myData);

    assert((myData->stripsBeingEdited && !myData->fanBeingEdited && !myData->trianglesBeingEdited) ||
           (!myData->stripsBeingEdited && myData->fanBeingEdited && !myData->trianglesBeingEdited) ||
           (!myData->stripsBeingEdited && !myData->fanBeingEdited && myData->trianglesBeingEdited));

    if (myData->stripsBeingEdited) {
        myData->internalStrips->push_back(*myData->stripsBeingEdited);
        myData->stripsBeingEdited.reset();
    } else if (myData->fanBeingEdited) {
        myData->internalFans->push_back(*myData->fanBeingEdited);
        myData->fanBeingEdited.reset();
    } else if (myData->trianglesBeingEdited) {
        myData->internalTriangles->push_back(*myData->trianglesBeingEdited);
        myData->trianglesBeingEdited.reset();
    }

}

static void tess_vertex_callback(void* data /*per-vertex client data*/, void *polygonData)
{
    tessPolygonData* myData = (tessPolygonData*)polygonData;
    assert(myData);

    assert((myData->stripsBeingEdited && !myData->fanBeingEdited && !myData->trianglesBeingEdited) ||
           (!myData->stripsBeingEdited && myData->fanBeingEdited && !myData->trianglesBeingEdited) ||
           (!myData->stripsBeingEdited && !myData->fanBeingEdited && myData->trianglesBeingEdited));

    Point* p = (Point*)data;
    assert(p);

    if (myData->stripsBeingEdited) {
        myData->stripsBeingEdited->vertices.push_back(*p);
    } else if (myData->fanBeingEdited) {
        myData->fanBeingEdited->vertices.push_back(*p);
    } else if (myData->trianglesBeingEdited) {
        myData->trianglesBeingEdited->vertices.push_back(*p);
    }

}

static void tess_error_callback(unsigned int error, void *polygonData)
{
    tessPolygonData* myData = (tessPolygonData*)polygonData;
    assert(myData);
    myData->error = error;
}

static void tess_intersection_combine_callback(double coords[3], void */*data*/[4] /*4 original vertices*/, double /*w*/[4] /*weights*/, void **dataOut, void *polygonData)
{
    tessPolygonData* myData = (tessPolygonData*)polygonData;
    assert(myData);

    std::shared_ptr<Point> ret = std::make_shared<Point>();
    ret->x = coords[0];
    ret->y = coords[1];
    /*new->r = w[0]*d[0]->r + w[1]*d[1]->r + w[2]*d[2]->r + w[3]*d[3]->r;
    new->g = w[0]*d[0]->g + w[1]*d[1]->g + w[2]*d[2]->g + w[3]*d[3]->g;
    new->b = w[0]*d[0]->b + w[1]*d[1]->b + w[2]*d[2]->b + w[3]*d[3]->b;
    new->a = w[0]*d[0]->a + w[1]*d[1]->a + w[2]*d[2]->a + w[3]*d[3]->a;*/
    *dataOut = ret.get();
    myData->allocatedIntersections.push_back(ret);
}

void
RotoContextPrivate::computeTriangles(const Bezier * bezier, double time, unsigned int mipmapLevel, double featherDist,
                                     std::list<RotoFeatherVertex>* featherMesh,
                                     std::list<RotoTriangleFans>* internalFans,
                                     std::list<RotoTriangles>* internalTriangles,
                                     std::list<RotoTriangleStrips>* internalStrips)
{
    ///Note that we do not use the opacity when rendering the bezier, it is rendered with correct floating point opacity/color when converting
    ///to the Natron image.

    bool clockWise = bezier->isFeatherPolygonClockwiseOriented(false, time);

    const double absFeatherDist = std::abs(featherDist);

    std::list<std::list<ParametricPoint> > featherPolygon;
    std::list<std::list<ParametricPoint> > bezierPolygon;

    RectD featherPolyBBox;
    featherPolyBBox.setupInfinity();

#ifdef ROTO_BEZIER_EVAL_ITERATIVE
    int error = -1;
#else
    double error = 1;
#endif

    bezier->evaluateFeatherPointsAtTime_DeCasteljau(false, time, mipmapLevel,error, true, &featherPolygon, &featherPolyBBox);
    bezier->evaluateAtTime_DeCasteljau(false, time, mipmapLevel, error,&bezierPolygon, NULL);


    // First compute the mesh composed of triangles of the feather
    assert( !featherPolygon.empty() && !bezierPolygon.empty() && featherPolygon.size() == bezierPolygon.size());

    std::list<std::list<ParametricPoint> >::const_iterator fIt = featherPolygon.begin();
    for (std::list<std::list<ParametricPoint> > ::const_iterator it = bezierPolygon.begin(); it != bezierPolygon.end(); ++it, ++fIt) {

        // Iterate over each bezier segment.
        // There are the same number of bezier segments for the feather and the internal bezier. Each discretized segment is a contour (list of vertices)

        std::list<ParametricPoint>::const_iterator bSegmentIt = it->begin();
        std::list<ParametricPoint>::const_iterator fSegmentIt = fIt->begin();

        assert(!it->empty() && !fIt->empty());


        // prepare iterators to compute derivatives for feather distance
        std::list<ParametricPoint>::const_iterator fnext = fSegmentIt;
        ++fnext;  // can only be valid since we assert the list is not empty
        if ( fnext == fIt->end() ) {
            fnext = fIt->begin();
        }
        std::list<ParametricPoint>::const_iterator fprev = fIt->end();
        --fprev; // can only be valid since we assert the list is not empty


        // initialize the state with a segment between the first inner vertex and first outer vertex
        RotoFeatherVertex lastInnerVert,lastOutterVert;
        {
            lastInnerVert.x = bSegmentIt->x;
            lastInnerVert.y = bSegmentIt->y;
            lastInnerVert.isInner = true;
            featherMesh->push_back(lastInnerVert);
            ++bSegmentIt;
        }
        if ( fSegmentIt != fIt->end() ) {
            lastOutterVert.x = fSegmentIt->x;
            lastOutterVert.y = fSegmentIt->y;

            if (absFeatherDist) {
                double diffx = fnext->x - fprev->x;
                double diffy = fnext->y - fprev->y;
                double norm = std::sqrt( diffx * diffx + diffy * diffy );
                double dx = (norm != 0) ? -( diffy / norm ) : 0;
                double dy = (norm != 0) ? ( diffx / norm ) : 1;

                if (!clockWise) {
                    lastOutterVert.x -= dx * absFeatherDist;
                    lastOutterVert.y -= dy * absFeatherDist;
                } else {
                    lastOutterVert.x += dx * absFeatherDist;
                    lastOutterVert.y += dy * absFeatherDist;
                }
            }

            lastOutterVert.isInner = false;
            featherMesh->push_back(lastOutterVert);
            ++fSegmentIt;
        }

        if ( fprev != fIt->end() ) {
            ++fprev;
        }
        if ( fnext != fIt->end() ) {
            ++fnext;
        }



        for (;;) {

            if ( fnext == fIt->end() ) {
                fnext = fIt->begin();
            }
            if ( fprev == fIt->end() ) {
                fprev = fIt->begin();
            }

            double inner_t = std::numeric_limits<int>::max();
            double outter_t = std::numeric_limits<int>::max();
            bool gotOne = false;
            if (bSegmentIt != it->end()) {
                inner_t = bSegmentIt->t;
                gotOne = true;
            }
            if (fSegmentIt != fIt->end()) {
                outter_t = fSegmentIt->t;
                gotOne = true;
            }

            if (!gotOne) {
                break;
            }

            // Pick the point with the minimum t
            if (inner_t <= outter_t) {
                if ( bSegmentIt != it->end() ) {
                    lastInnerVert.x = bSegmentIt->x;
                    lastInnerVert.y = bSegmentIt->y;
                    lastInnerVert.isInner = true;
                    featherMesh->push_back(lastInnerVert);
                    ++bSegmentIt;
                }
            } else {
                if ( fSegmentIt != fIt->end() ) {
                    lastOutterVert.x = fSegmentIt->x;
                    lastOutterVert.y = fSegmentIt->y;

                    if (absFeatherDist) {
                        double diffx = fnext->x - fprev->x;
                        double diffy = fnext->y - fprev->y;
                        double norm = std::sqrt( diffx * diffx + diffy * diffy );
                        double dx = (norm != 0) ? -( diffy / norm ) : 0;
                        double dy = (norm != 0) ? ( diffx / norm ) : 1;

                        if (!clockWise) {
                            lastOutterVert.x -= dx * absFeatherDist;
                            lastOutterVert.y -= dy * absFeatherDist;
                        } else {
                            lastOutterVert.x += dx * absFeatherDist;
                            lastOutterVert.y += dy * absFeatherDist;
                        }
                    }
                    lastOutterVert.isInner = false;
                    featherMesh->push_back(lastOutterVert);
                    ++fSegmentIt;
                }


                if ( fprev != fIt->end() ) {
                    ++fprev;
                }
                if ( fnext != fIt->end() ) {
                    ++fnext;
                }
            }

            // Initialize the first segment of the next triangle if we did not reach the end
            if (fSegmentIt == fIt->end() && bSegmentIt == it->end()) {
                break;
            }
            featherMesh->push_back(lastOutterVert);
            featherMesh->push_back(lastInnerVert);


        } // for(;;)


    } // for all points in polygon

    // Now tessellate the internal bezier using glu
    tessPolygonData tessData;
    tessData.internalStrips = internalStrips;
    tessData.internalFans = internalFans;
    tessData.internalTriangles = internalTriangles;
    tessData.error = 0;
    libtess_GLUtesselator* tesselator = libtess_gluNewTess();

    libtess_gluTessCallback(tesselator, LIBTESS_GLU_TESS_BEGIN_DATA, (void (*)())tess_begin_primitive_callback);
    libtess_gluTessCallback(tesselator, LIBTESS_GLU_TESS_VERTEX_DATA, (void (*)())tess_vertex_callback);
    libtess_gluTessCallback(tesselator, LIBTESS_GLU_TESS_END_DATA, (void (*)())tess_end_primitive_callback);
    libtess_gluTessCallback(tesselator, LIBTESS_GLU_TESS_ERROR_DATA, (void (*)())tess_error_callback);
    libtess_gluTessCallback(tesselator, LIBTESS_GLU_TESS_COMBINE_DATA, (void (*)())tess_intersection_combine_callback);

    // From README: if you know that all polygons lie in the x-y plane, call
    // gluTessNormal(tess, 0.0, 0.0, 1.0) before rendering any polygons.
    libtess_gluTessNormal(tesselator, 0, 0, 1);
    libtess_gluTessBeginPolygon(tesselator, (void*)&tessData);
    libtess_gluTessBeginContour(tesselator);

    for (std::list<std::list<ParametricPoint> >::const_iterator it = bezierPolygon.begin(); it != bezierPolygon.end(); ++it) {
        for (std::list<ParametricPoint>::const_iterator it2 = it->begin(); it2 != it->end(); ++it2) {
            double coords[3] = {it2->x, it2->y, 1.};
            libtess_gluTessVertex(tesselator, coords, (void*)&(*it2) /*per-vertex client data*/);
        }
    }


    libtess_gluTessEndContour(tesselator);
    libtess_gluTessEndPolygon(tesselator);
    libtess_gluDeleteTess(tesselator);

    // check for errors
    assert(tessData.error == 0);

} // RotoContextPrivate::computeFeatherTriangles

void
RotoContextPrivate::renderInternalShape_cairo(const std::list<RotoTriangles>& triangles,
                                              const std::list<RotoTriangleFans>& fans,
                                              const std::list<RotoTriangleStrips>& strips,
                                              double shapeColor[3], cairo_pattern_t * mesh)
{
    for (std::list<RotoTriangles>::const_iterator it = triangles.begin(); it!=triangles.end(); ++it ) {

        assert(it->vertices.size() >= 3 && it->vertices.size() % 3 == 0);

        int c = 0;
        const Point* coonsPatchStart = 0;
        for (std::list<Point>::const_iterator it2 = it->vertices.begin(); it2!=it->vertices.end(); ++it2) {
            if (c == 0) {
                cairo_mesh_pattern_begin_patch(mesh);
                cairo_mesh_pattern_move_to(mesh, it2->x, it2->y);
                coonsPatchStart = &(*it2);
            } else {
                cairo_mesh_pattern_line_to(mesh, it2->x, it2->y);
            }
            if (c == 2) {
                assert(coonsPatchStart);
                // close coons patch by transforming the triangle into a degenerated coons patch
                cairo_mesh_pattern_line_to(mesh, coonsPatchStart->x, coonsPatchStart->y);
                // IMPORTANT NOTE:
                // The two sqrt below are due to a probable cairo bug.
                // To check whether the bug is present is a given cairo version,
                // make any shape with a very large feather and set
                // opacity to 0.5. Then, zoom on the polygon border to check if the intensity is continuous
                // and approximately equal to 0.5.
                // If the bug if ixed in cairo, please use #if CAIRO_VERSION>xxx to keep compatibility with
                // older Cairo versions.
                cairo_mesh_pattern_set_corner_color_rgba(mesh, 0, shapeColor[0], shapeColor[1], shapeColor[2], 1);
                cairo_mesh_pattern_set_corner_color_rgba(mesh, 1, shapeColor[0], shapeColor[1], shapeColor[2], 1);
                cairo_mesh_pattern_set_corner_color_rgba(mesh, 2, shapeColor[0], shapeColor[1], shapeColor[2], 1);
                cairo_mesh_pattern_set_corner_color_rgba(mesh, 3, shapeColor[0], shapeColor[1], shapeColor[2], 1);
                assert(cairo_pattern_status(mesh) == CAIRO_STATUS_SUCCESS);

                cairo_mesh_pattern_end_patch(mesh);
                c = 0;
            } else {
                ++c;
            }
        }
    }
    for (std::list<RotoTriangleFans>::const_iterator it = fans.begin(); it!=fans.end(); ++it ) {

        assert(it->vertices.size() >= 3);
        std::list<Point>::const_iterator cur = it->vertices.begin();
        const Point* fanStart = &(*(cur));
        ++cur;
        std::list<Point>::const_iterator next = cur;
        ++next;
        for (;next != it->vertices.end();) {
            cairo_mesh_pattern_begin_patch(mesh);
            cairo_mesh_pattern_move_to(mesh, fanStart->x, fanStart->y);
            cairo_mesh_pattern_line_to(mesh, cur->x, cur->y);
            cairo_mesh_pattern_line_to(mesh, next->x, next->y);
            cairo_mesh_pattern_line_to(mesh, fanStart->x, fanStart->y);
            // IMPORTANT NOTE:
            // The two sqrt below are due to a probable cairo bug.
            // To check whether the bug is present is a given cairo version,
            // make any shape with a very large feather and set
            // opacity to 0.5. Then, zoom on the polygon border to check if the intensity is continuous
            // and approximately equal to 0.5.
            // If the bug if ixed in cairo, please use #if CAIRO_VERSION>xxx to keep compatibility with
            // older Cairo versions.
            cairo_mesh_pattern_set_corner_color_rgba(mesh, 0, shapeColor[0], shapeColor[1], shapeColor[2], 1);
            cairo_mesh_pattern_set_corner_color_rgba(mesh, 1, shapeColor[0], shapeColor[1], shapeColor[2], 1);
            cairo_mesh_pattern_set_corner_color_rgba(mesh, 2, shapeColor[0], shapeColor[1], shapeColor[2], 1);
            cairo_mesh_pattern_set_corner_color_rgba(mesh, 3, shapeColor[0], shapeColor[1], shapeColor[2], 1);
            assert(cairo_pattern_status(mesh) == CAIRO_STATUS_SUCCESS);

            cairo_mesh_pattern_end_patch(mesh);

            ++next;
            ++cur;
        }
    }
    for (std::list<RotoTriangleStrips>::const_iterator it = strips.begin(); it!=strips.end(); ++it ) {

        assert(it->vertices.size() >= 3);

        std::list<Point>::const_iterator cur = it->vertices.begin();
        const Point* prevPrev = &(*(cur));
        ++cur;
        const Point* prev = &(*(cur));
        ++cur;
        for (; cur != it->vertices.end(); ++cur) {
            cairo_mesh_pattern_begin_patch(mesh);
            cairo_mesh_pattern_move_to(mesh, prevPrev->x, prevPrev->y);
            cairo_mesh_pattern_line_to(mesh, prev->x, prev->y);
            cairo_mesh_pattern_line_to(mesh, cur->x, cur->y);
            cairo_mesh_pattern_line_to(mesh, prevPrev->x, prevPrev->y);

            // IMPORTANT NOTE:
            // The two sqrt below are due to a probable cairo bug.
            // To check whether the bug is present is a given cairo version,
            // make any shape with a very large feather and set
            // opacity to 0.5. Then, zoom on the polygon border to check if the intensity is continuous
            // and approximately equal to 0.5.
            // If the bug if ixed in cairo, please use #if CAIRO_VERSION>xxx to keep compatibility with
            // older Cairo versions.
            cairo_mesh_pattern_set_corner_color_rgba(mesh, 0, shapeColor[0], shapeColor[1], shapeColor[2], 1);
            cairo_mesh_pattern_set_corner_color_rgba(mesh, 1, shapeColor[0], shapeColor[1], shapeColor[2], 1);
            cairo_mesh_pattern_set_corner_color_rgba(mesh, 2, shapeColor[0], shapeColor[1], shapeColor[2], 1);
            cairo_mesh_pattern_set_corner_color_rgba(mesh, 3, shapeColor[0], shapeColor[1], shapeColor[2], 1);
            assert(cairo_pattern_status(mesh) == CAIRO_STATUS_SUCCESS);

            cairo_mesh_pattern_end_patch(mesh);
            
            prevPrev = prev;
            prev = &(*(cur));
        }
    }
}


void
RotoContextPrivate::renderInternalShape(double time,
                                        unsigned int mipmapLevel,
                                        double /*shapeColor*/[3],
                                        double /*opacity*/,
                                        const Transform::Matrix3x3& transform,
                                        cairo_t* cr,
#ifdef ROTO_USE_MESH_PATTERN_ONLY
                                        cairo_pattern_t* mesh,
#else
                                        cairo_pattern_t* /*mesh*/,
#endif
                                        const BezierCPs & cps)
{
    assert( !cps.empty() );
#ifdef ROTO_USE_MESH_PATTERN_ONLY
    std::list<BezierCPs> coonPatches;
    bezulate(time, cps, &coonPatches);

    for (std::list<BezierCPs>::iterator it = coonPatches.begin(); it != coonPatches.end(); ++it) {
        std::list<BezierCPs> fixedPatch;
        CoonsRegularization::regularize(*it, time, &fixedPatch);
        for (std::list<BezierCPs>::iterator it2 = fixedPatch.begin(); it2 != fixedPatch.end(); ++it2) {
            std::size_t size = it2->size();
            assert(size <= 4 && size >= 2);

            BezierCPs::iterator patchIT = it2->begin();
            BezierCPPtr p0ptr, p1ptr, p2ptr, p3ptr;
            p0ptr = *patchIT;
            ++patchIT;
            if (size == 2) {
                p1ptr = p0ptr;
                p2ptr = *patchIT;
                p3ptr = p2ptr;
            } else if (size == 3) {
                p1ptr = *patchIT;
                p2ptr = *patchIT;
                ++patchIT;
                p3ptr = *patchIT;
            } else if (size == 4) {
                p1ptr = *patchIT;
                ++patchIT;
                p2ptr = *patchIT;
                ++patchIT;
                p3ptr = *patchIT;
            }
            assert(p0ptr && p1ptr && p2ptr && p3ptr);

            Point p0, p0p1, p1p0, p1, p1p2, p2p1, p2p3, p3p2, p2, p3, p3p0, p0p3;

            p0ptr->getLeftBezierPointAtTime(time, &p0p3.x, &p0p3.y);
            p0ptr->getPositionAtTime(time, &p0.x, &p0.y);
            p0ptr->getRightBezierPointAtTime(time, &p0p1.x, &p0p1.y);

            p1ptr->getLeftBezierPointAtTime(time, &p1p0.x, &p1p0.y);
            p1ptr->getPositionAtTime(time, &p1.x, &p1.y);
            p1ptr->getRightBezierPointAtTime(time, &p1p2.x, &p1p2.y);

            p2ptr->getLeftBezierPointAtTime(time, &p2p1.x, &p2p1.y);
            p2ptr->getPositionAtTime(time, &p2.x, &p2.y);
            p2ptr->getRightBezierPointAtTime(time, &p2p3.x, &p2p3.y);

            p3ptr->getLeftBezierPointAtTime(time, &p3p2.x, &p3p2.y);
            p3ptr->getPositionAtTime(time, &p3.x, &p3.y);
            p3ptr->getRightBezierPointAtTime(time, &p3p0.x, &p3p0.y);


            adjustToPointToScale(mipmapLevel, p0.x, p0.y);
            adjustToPointToScale(mipmapLevel, p0p1.x, p0p1.y);
            adjustToPointToScale(mipmapLevel, p1p0.x, p1p0.y);
            adjustToPointToScale(mipmapLevel, p1.x, p1.y);
            adjustToPointToScale(mipmapLevel, p1p2.x, p1p2.y);
            adjustToPointToScale(mipmapLevel, p2p1.x, p2p1.y);
            adjustToPointToScale(mipmapLevel, p2.x, p2.y);
            adjustToPointToScale(mipmapLevel, p2p3.x, p2p3.y);
            adjustToPointToScale(mipmapLevel, p3p2.x, p3p2.y);
            adjustToPointToScale(mipmapLevel, p3.x, p3.y);
            adjustToPointToScale(mipmapLevel, p3p0.x, p3p0.y);
            adjustToPointToScale(mipmapLevel, p0p3.x, p0p3.y);

            // Add a Coons patch such as:

            //         C1  Side 1   C2
            //        +---------------+
            //        |               |
            //        |  P1       P2  |
            //        |               |
            // Side 0 |               | Side 2
            //        |               |
            //        |               |
            //        |  P0       P3  |
            //        |               |
            //        +---------------+
            //        C0     Side 3   C3

            // In the above drawing, C0 is p0, P0 is p0p1, P1 is p1p0, C1 is p1 and so on...

            ///move to C0
            cairo_mesh_pattern_begin_patch(mesh);
            cairo_mesh_pattern_move_to(mesh, p0.x, p0.y);
            if (size == 4) {
                cairo_mesh_pattern_curve_to(mesh, p0p1.x, p0p1.y, p1p0.x, p1p0.y, p1.x, p1.y);
                cairo_mesh_pattern_curve_to(mesh, p1p2.x, p1p2.y, p2p1.x, p2p1.y, p2.x, p2.y);
                cairo_mesh_pattern_curve_to(mesh, p2p3.x, p2p3.y, p3p2.x, p3p2.y, p3.x, p3.y);
                cairo_mesh_pattern_curve_to(mesh, p3p0.x, p3p0.y, p0p3.x, p0p3.y, p0.x, p0.y);
            } else if (size == 3) {
                cairo_mesh_pattern_curve_to(mesh, p0p1.x, p0p1.y, p1p0.x, p1p0.y, p1.x, p1.y);
                cairo_mesh_pattern_line_to(mesh, p2.x, p2.y);
                cairo_mesh_pattern_curve_to(mesh, p2p3.x, p2p3.y, p3p2.x, p3p2.y, p3.x, p3.y);
                cairo_mesh_pattern_curve_to(mesh, p3p0.x, p3p0.y, p0p3.x, p0p3.y, p0.x, p0.y);
            } else {
                assert(size == 2);
                cairo_mesh_pattern_line_to(mesh, p1.x, p1.y);
                cairo_mesh_pattern_curve_to(mesh, p1p2.x, p1p2.y, p2p1.x, p2p1.y, p2.x, p2.y);
                cairo_mesh_pattern_line_to(mesh, p3.x, p3.y);
                cairo_mesh_pattern_curve_to(mesh, p3p0.x, p3p0.y, p0p3.x, p0p3.y, p0.x, p0.y);
            }
            ///Set the 4 corners color

            // IMPORTANT NOTE:
            // The two sqrt below are due to a probable cairo bug.
            // To check whether the bug is present is a given cairo version,
            // make any shape with a very large feather and set
            // opacity to 0.5. Then, zoom on the polygon border to check if the intensity is continuous
            // and approximately equal to 0.5.
            // If the bug if ixed in cairo, please use #if CAIRO_VERSION>xxx to keep compatibility with
            // older Cairo versions.
            cairo_mesh_pattern_set_corner_color_rgba( mesh, 0, shapeColor[0], shapeColor[1], shapeColor[2],
                                                      std::sqrt(opacity) );
            cairo_mesh_pattern_set_corner_color_rgba(mesh, 1, shapeColor[0], shapeColor[1], shapeColor[2],
                                                     opacity);
            cairo_mesh_pattern_set_corner_color_rgba(mesh, 2, shapeColor[0], shapeColor[1], shapeColor[2],
                                                     opacity);
            cairo_mesh_pattern_set_corner_color_rgba( mesh, 3, shapeColor[0], shapeColor[1], shapeColor[2],
                                                      std::sqrt(opacity) );
            assert(cairo_pattern_status(mesh) == CAIRO_STATUS_SUCCESS);

            cairo_mesh_pattern_end_patch(mesh);
        }
    }
#else // ifdef ROTO_USE_MESH_PATTERN_ONLY

    cairo_set_source_rgba(cr, 1, 1, 1, 1);

    BezierCPs::const_iterator point = cps.begin();
    assert( point != cps.end() );
    if ( point == cps.end() ) {
        return;
    }
    BezierCPs::const_iterator nextPoint = point;
    if ( nextPoint != cps.end() ) {
        ++nextPoint;
    }


    Transform::Point3D initCp;
    (*point)->getPositionAtTime(false, time, ViewIdx(0), &initCp.x, &initCp.y);
    initCp.z = 1.;
    initCp = Transform::matApplyProjected(transform, initCp);

    adjustToPointToScale(mipmapLevel, initCp.x, initCp.y);

    cairo_move_to(cr, initCp.x, initCp.y);

    while ( point != cps.end() ) {
        if ( nextPoint == cps.end() ) {
            nextPoint = cps.begin();
        }

        Transform::Point3D right, nextLeft, next;
        (*point)->getRightBezierPointAtTime(false, time, ViewIdx(0), &right.x, &right.y);
        right.z = 1;
        (*nextPoint)->getLeftBezierPointAtTime(false, time, ViewIdx(0), &nextLeft.x, &nextLeft.y);
        nextLeft.z = 1;
        (*nextPoint)->getPositionAtTime(false, time, ViewIdx(0), &next.x, &next.y);
        next.z = 1;

        right = Transform::matApplyProjected(transform, right);
        nextLeft = Transform::matApplyProjected(transform, nextLeft);
        next = Transform::matApplyProjected(transform, next);

        adjustToPointToScale(mipmapLevel, right.x, right.y);
        adjustToPointToScale(mipmapLevel, next.x, next.y);
        adjustToPointToScale(mipmapLevel, nextLeft.x, nextLeft.y);
        cairo_curve_to(cr, right.x, right.y, nextLeft.x, nextLeft.y, next.x, next.y);

        // increment for next iteration
        ++point;
        if ( nextPoint != cps.end() ) {
            ++nextPoint;
        }
    } // while()
//    if (cairo_get_antialias(cr) != CAIRO_ANTIALIAS_NONE ) {
//        cairo_fill_preserve(cr);
//        // These line properties make for a nicer looking polygon mesh
//        cairo_set_line_join(cr, CAIRO_LINE_JOIN_BEVEL);
//        cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
//        // Comment out the following call to cairo_set_line width
//        // since the hard-coded width value of 1.0 is not appropriate
//        // for fills of small areas. Instead, use the line width that
//        // has already been set by the user via the above call of
//        // poly_line which in turn calls set_current_context which in
//        // turn calls cairo_set_line_width for the user-specified
//        // width.
//        cairo_set_line_width(cr, 1.0);
//        cairo_stroke(cr);
//    } else {
    cairo_fill(cr);
//    }
#endif // ifdef ROTO_USE_MESH_PATTERN_ONLY
} // RotoContextPrivate::renderInternalShape

struct qpointf_compare_less
{
    bool operator() (const QPointF& lhs,
                     const QPointF& rhs) const
    {
        if (std::abs( lhs.x() - rhs.x() ) < 1e-6) {
            if (std::abs( lhs.y() - rhs.y() ) < 1e-6) {
                return false;
            } else if ( lhs.y() < rhs.y() ) {
                return true;
            } else {
                return false;
            }
        } else if ( lhs.x() < rhs.x() ) {
            return true;
        } else {
            return false;
        }
    }
};

static bool
pointInPolygon(const Point & p,
               const std::list<Point> & polygon,
               const RectD & featherPolyBBox,
               Bezier::FillRuleEnum rule)
{
    ///first check if the point lies inside the bounding box
    if ( (p.x < featherPolyBBox.x1) || (p.x >= featherPolyBBox.x2) || (p.y < featherPolyBBox.y1) || (p.y >= featherPolyBBox.y2)
         || polygon.empty() ) {
        return false;
    }

    int winding_number = 0;
    std::list<Point>::const_iterator last_pt = polygon.begin();
    std::list<Point>::const_iterator last_start = last_pt;
    std::list<Point>::const_iterator cur = last_pt;
    ++cur;
    for (; cur != polygon.end(); ++cur, ++last_pt) {
        Bezier::point_line_intersection(*last_pt, *cur, p, &winding_number);
    }

    // implicitly close last subpath
    if (last_pt != last_start) {
        Bezier::point_line_intersection(*last_pt, *last_start, p, &winding_number);
    }

    return rule == Bezier::eFillRuleWinding
           ? (winding_number != 0)
           : ( (winding_number % 2) != 0 );
}

//From http://www.math.ualberta.ca/~bowman/publications/cad10.pdf
void
RotoContextPrivate::bezulate(double time,
                             const BezierCPs& cps,
                             std::list<BezierCPs>* patches)
{
    BezierCPs simpleClosedCurve = cps;

    while (simpleClosedCurve.size() > 4) {
        bool found = false;
        for (int n = 3; n >= 2; --n) {
            assert( (int)simpleClosedCurve.size() > n );

            //next points at point i + n
            BezierCPs::iterator next = simpleClosedCurve.begin();
            std::advance(next, n);
            std::list<Point> polygon;
            RectD bbox;
            bbox.setupInfinity();
            for (BezierCPs::iterator it = simpleClosedCurve.begin(); it != simpleClosedCurve.end(); ++it) {
                Point p;
                (*it)->getPositionAtTime(false, time, ViewIdx(0), &p.x, &p.y);
                polygon.push_back(p);
                if (p.x < bbox.x1) {
                    bbox.x1 = p.x;
                }
                if (p.x > bbox.x2) {
                    bbox.x2 = p.x;
                }
                if (p.y < bbox.y1) {
                    bbox.y1 = p.y;
                }
                if (p.y > bbox.y2) {
                    bbox.y2 = p.y;
                }
            }


            for (BezierCPs::iterator it = simpleClosedCurve.begin(); it != simpleClosedCurve.end(); ++it) {
                bool nextIsPassedEnd = false;
                if ( next == simpleClosedCurve.end() ) {
                    next = simpleClosedCurve.begin();
                    nextIsPassedEnd = true;
                }

                //mid-point of the line segment between points i and i + n
                Point nextPoint, curPoint;
                (*it)->getPositionAtTime(false, time, ViewIdx(0), &curPoint.x, &curPoint.y);
                (*next)->getPositionAtTime(false, time, ViewIdx(0), &nextPoint.x, &nextPoint.y);

                /*
                 * Compute the number of intersections between the current line segment [it,next] and all other line segments
                 * If the number of intersections is different of 2, ignore this segment.
                 */
                QLineF line( QPointF(curPoint.x, curPoint.y), QPointF(nextPoint.x, nextPoint.y) );
                std::set<QPointF, qpointf_compare_less> intersections;
                std::list<Point>::const_iterator last_pt = polygon.begin();
                std::list<Point>::const_iterator cur = last_pt;
                ++cur;
                QPointF intersectionPoint;
                for (; cur != polygon.end(); ++cur, ++last_pt) {
                    QLineF polygonSegment( QPointF(last_pt->x, last_pt->y), QPointF(cur->x, cur->y) );
                    QLineF::IntersectionType intersectType = line.intersects(polygonSegment, &intersectionPoint);

                    if (intersectType == QLineF::BoundedIntersection) {
                        intersections.insert(intersectionPoint);
                    }
                    if (intersections.size() > 2) {
                        break;
                    }
                }

                if (intersections.size() != 2) {
                    continue;
                }

                /*
                 * Check if the midpoint of the line segment [it,next] lies inside the simple closed curve (polygon), otherwise
                 * ignore it.
                 */
                Point midPoint;
                midPoint.x = (nextPoint.x + curPoint.x) / 2.;
                midPoint.y = (nextPoint.y + curPoint.y) / 2.;
                bool isInside = pointInPolygon(midPoint, polygon, bbox, Bezier::eFillRuleWinding);

                if (isInside) {
                    //Make the sub closed curve composed of the path from points i to i + n
                    BezierCPs subCurve;
                    subCurve.push_back(*it);
                    BezierCPs::iterator pointIt = it;
                    for (int i = 0; i < n - 1; ++i) {
                        ++pointIt;
                        if ( pointIt == simpleClosedCurve.end() ) {
                            pointIt = simpleClosedCurve.begin();
                        }
                        subCurve.push_back(*pointIt);
                    }
                    subCurve.push_back(*next);

                    // Ensure that all interior angles are less than 180 degrees.


                    patches->push_back(subCurve);

                    //Remove i + 1 to i + n
                    BezierCPs::iterator eraseStart = it;
                    ++eraseStart;
                    bool eraseStartIsPassedEnd = false;
                    if ( eraseStart == simpleClosedCurve.end() ) {
                        eraseStart = simpleClosedCurve.begin();
                        eraseStartIsPassedEnd = true;
                    }
                    //"it" is  invalidated after the next instructions but we leave the loop anyway
                    assert( !simpleClosedCurve.empty() );
                    if ( (!nextIsPassedEnd && !eraseStartIsPassedEnd) || (nextIsPassedEnd && eraseStartIsPassedEnd) ) {
                        simpleClosedCurve.erase(eraseStart, next);
                    } else {
                        simpleClosedCurve.erase( eraseStart, simpleClosedCurve.end() );
                        if ( !simpleClosedCurve.empty() ) {
                            simpleClosedCurve.erase(simpleClosedCurve.begin(), next);
                        }
                    }
                    found = true;
                    break;
                }

                // increment for next iteration
                if ( next != simpleClosedCurve.end() ) {
                    ++next;
                }
            } // for(it)
            if (found) {
                break;
            }
        } // for(n)

        if (!found) {
            BezierCPs subdivisedCurve;
            //Subdivise the curve at the midpoint of each segment
            BezierCPs::iterator next = simpleClosedCurve.begin();
            if ( next != simpleClosedCurve.end() ) {
                ++next;
            }
            for (BezierCPs::iterator it = simpleClosedCurve.begin(); it != simpleClosedCurve.end(); ++it) {
                if ( next == simpleClosedCurve.end() ) {
                    next = simpleClosedCurve.begin();
                }
                Point p0, p1, p2, p3, p0p1, p1p2, p2p3, p0p1_p1p2, p1p2_p2p3, dest;
                (*it)->getPositionAtTime(false, time, ViewIdx(0), &p0.x, &p0.y);
                (*it)->getRightBezierPointAtTime(false, time, ViewIdx(0), &p1.x, &p1.y);
                (*next)->getLeftBezierPointAtTime(false, time, ViewIdx(0), &p2.x, &p2.y);
                (*next)->getPositionAtTime(false, time, ViewIdx(0), &p3.x, &p3.y);
                Bezier::bezierFullPoint(p0, p1, p2, p3, 0.5, &p0p1, &p1p2, &p2p3, &p0p1_p1p2, &p1p2_p2p3, &dest);
                BezierCPPtr controlPoint = std::make_shared<BezierCP>();
                controlPoint->setStaticPosition(false, dest.x, dest.y);
                controlPoint->setLeftBezierStaticPosition(false, p0p1_p1p2.x, p0p1_p1p2.y);
                controlPoint->setRightBezierStaticPosition(false, p1p2_p2p3.x, p1p2_p2p3.y);
                subdivisedCurve.push_back(*it);
                subdivisedCurve.push_back(controlPoint);

                // increment for next iteration
                if ( next != simpleClosedCurve.end() ) {
                    ++next;
                }
            } // for()
            simpleClosedCurve = subdivisedCurve;
        }
    }
    if ( !simpleClosedCurve.empty() ) {
        assert(simpleClosedCurve.size() >= 2);
        patches->push_back(simpleClosedCurve);
    }
} // RotoContextPrivate::bezulate

NodePtr
RotoContext::createGlobalMergeNode()
{
    NodePtr node = getNode();
    QString fixedNamePrefix = QString::fromUtf8( node->getScriptName_mt_safe().c_str() );

    fixedNamePrefix.append( QLatin1Char('_') );
    fixedNamePrefix.append( QString::fromUtf8("globalMerge") );
    fixedNamePrefix.append( QLatin1Char('_') );

    CreateNodeArgs args(PLUGINID_NATRON_NATIVE_MERGE, NodeCollectionPtr());
    args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
    args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, fixedNamePrefix.toStdString());
    
    NodePtr mergeNode = node->getApp()->createNode(args);
    if (!mergeNode) {
        return mergeNode;
    }
    if ( getNode()->isDuringPaintStrokeCreation() ) {
        mergeNode->setWhileCreatingPaintStroke(true);
    }
    QMutexLocker k(&_imp->rotoContextMutex);
    _imp->globalMergeNodes.push_back(mergeNode);

    return mergeNode;
} // RotoContext::createGlobalMergeNode

void
RotoContext::refreshRotoPaintTree()
{
    if (_imp->isCurrentlyLoading) {
        return;
    }

    // Do not use only activated items when defining the shape of the RotoPaint tree otherwise we would have to adjust the tree at each frame.
    std::list<RotoDrawableItemPtr> items = getCurvesByRenderOrder(false /*onlyActivatedItems*/);
    int blendingOperator;
    bool canConcatenate = isRotoPaintTreeConcatenatableInternal(items, &blendingOperator);
    std::vector<NodePtr> mergeNodes;
    {
        QMutexLocker k(&_imp->rotoContextMutex);
        mergeNodes.assign(_imp->globalMergeNodes.begin(), _imp->globalMergeNodes.end());
    }

    // The inputs each global Merge should have, Merge by Merge: B, A, Mask, A2, A3... The items
    // fill the A inputs in render order, and a full Merge feeds the B input of the next.
    std::vector<std::vector<NodePtr>> wanted;
    if (canConcatenate) {
        NodePtr rotopaintNodeInput = getNode()->getInput(0);
        std::size_t inputNb = 0;
        for (std::list<RotoDrawableItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
            NodePtr effectNode = (*it)->getEffectNode();
            assert(effectNode);
            if (wanted.empty() || (inputNb >= wanted.back().size())) {
                const std::size_t m = wanted.size();
                if (m == mergeNodes.size()) {
                    NodePtr created = createGlobalMergeNode();
                    if (!created) {
                        break;
                    }
                    mergeNodes.push_back(created);
                }
                const int nInputs = mergeNodes[m]->getNInputs();
                assert(nInputs >= 3 && mergeNodes[m]->getEffectInstance()->isInputMask(2));
                wanted.push_back(std::vector<NodePtr>(std::max(nInputs, 3)));
                wanted.back()[0] = (m == 0) ? rotopaintNodeInput : mergeNodes[m - 1];
                inputNb = 1;
            }
            wanted.back()[inputNb] = effectNode;
            inputNb = (inputNb == 1) ? 3 : (inputNb + 1);
        }
    }

    // Only the inputs that differ are touched: each connection change aborts the renders in
    // flight and recomputes hashes and metadata, so redoing every input for each new item made
    // adding a shape cost in proportion to the shapes already there.
    for (std::size_t m = 0; m < mergeNodes.size(); ++m) {
        const NodePtr& merge = mergeNodes[m];
        const int nInputs = merge->getNInputs();
        for (int i = 0; i < nInputs; ++i) {
            const NodePtr target = (m < wanted.size() && i < (int)wanted[m].size()) ? wanted[m][i] : NodePtr();
            NodePtr current = merge->getRealGuiInput(i);
            if (current && (current != target)) {
                merge->disconnectInput(i);
            }
        }
    }

    for (std::list<RotoDrawableItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        (*it)->refreshNodesConnections();
    }

    for (std::size_t m = 0; m < wanted.size(); ++m) {
        const NodePtr& merge = mergeNodes[m];
        KnobChoice* mergeOp = dynamic_cast<KnobChoice*>(merge->getKnobByName(kNativeMergeParamOperation).get());
        if (mergeOp) {
            mergeOp->setValueFromID(Merge::getOperatorString((MergingFunctionEnum)blendingOperator), 0);
        }
        for (std::size_t i = 0; i < wanted[m].size(); ++i) {
            if (wanted[m][i] && (merge->getRealGuiInput(i) != wanted[m][i])) {
                merge->connectInput(wanted[m][i], i);
            }
        }
    }

    retargetRotoPaintTree();
} // RotoContext::refreshRotoPaintTree

void
RotoContext::retargetRotoPaintTree()
{
    KnobLayerSelect* layer = dynamic_cast<KnobLayerSelect*>(getNode()->getLayerKnob().get());

    if (!layer) {
        return;
    }
    const std::string layerID = layer->getLayer();
    NodesList nodes;
    getRotoPaintTreeNodes(&nodes);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        (*it)->retargetLayerKnob(layerID);
        NativeMerge::followContainerLayer(*it, layerID);
    }
}

void
RotoContext::onRotoPaintInputChanged(const NodePtr& node)
{
    if (node) {
    }
    refreshRotoPaintTree();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_RotoContext.cpp"
