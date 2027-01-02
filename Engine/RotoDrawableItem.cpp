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

#include "RotoDrawableItem.h"

#include <algorithm> // min, max
#include <sstream>
#include <locale>
#include <limits>
#include <cassert>
#include <cstring> // for std::memcpy
#include <stdexcept>

#include <QLineF>
#include <QDebug>

#include "Serialization/KnobSerialization.h"

#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Filter/Sharpen.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/RotoContextPrivate.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/ContentHasher.h"
#include "Engine/CoonsRegularization.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/FeatherPoint.h"
#include "Engine/Format.h"
#include "Engine/Hash64.h"
#include "Engine/Image.h"
#include "Engine/ImageParams.h"
#include "Engine/Interpolation.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/Time/FrameHold.h"
#include "Engine/Nodes/Time/TimeOffset.h"
#include "Engine/Project.h"
#include "Engine/RenderStats.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoCurveContext.h"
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


NATRON_NAMESPACE_ENTER


////////////////////////////////////RotoDrawableItem////////////////////////////////////

RotoDrawableItem::RotoDrawableItem(const RotoCurveContextPtr& context,
                                   const std::string& name,
                                   const RotoLayerPtr& parent,
                                   bool isStroke)
    : RotoItem(context, name, parent)
    , _imp(new RotoDrawableItemPrivate(isStroke))
{
#ifdef NATRON_ROTO_INVERTIBLE
    QObject::connect( _imp->inverted->getSignalSlotHandler().get(), SIGNAL(valueChanged(ViewSpec,int,int)), this, SIGNAL(invertedStateChanged()) );
#endif
    QObject::connect( this, SIGNAL(overlayColorChanged()), context.get(), SIGNAL(refreshViewerOverlays()) );
    QObject::connect( _imp->color->getSignalSlotHandler().get(), SIGNAL(valueChanged(ViewSpec,int,int)), this, SIGNAL(shapeColorChanged()) );
    QObject::connect( _imp->compOperator->getSignalSlotHandler().get(), SIGNAL(valueChanged(ViewSpec,int,int)), this,
                      SIGNAL(compositingOperatorChanged(ViewSpec,int,int)) );
    std::vector<ChoiceOption> operators;
    Merge::getOperatorStrings(&operators);

    _imp->compOperator->populateChoices(operators);
    _imp->compOperator->setDefaultValueFromID( Merge::getOperatorString(eMergeCopy) );
}

RotoDrawableItem::~RotoDrawableItem()
{
}

void
RotoDrawableItem::addKnob(const KnobIPtr& knob)
{
    _imp->observeKnob(knob);
    _imp->knobs.push_back(knob);
}

void
RotoDrawableItem::addHostKnob(const KnobIPtr& knob)
{
    if (knob) {
        addKnob(knob);
    }
}

void
RotoDrawableItem::setNodesThreadSafetyForRotopainting()
{
    assert( std::dynamic_pointer_cast<RotoStrokeItem>( std::dynamic_pointer_cast<RotoDrawableItem>( shared_from_this() ) ) );

    getContext()->getNode()->setRenderThreadSafety(eRenderSafetyInstanceSafe);
    RotoContextPtr paintContext = getPaintContext();
    if (paintContext) {
        paintContext->setWhileCreatingPaintStrokeOnMergeNodes(true);
    }
    if (_imp->effectNode) {
        _imp->effectNode->setWhileCreatingPaintStroke(true);
        _imp->effectNode->setRenderThreadSafety(eRenderSafetyInstanceSafe);
    }
    if (_imp->mergeNode) {
        _imp->mergeNode->setWhileCreatingPaintStroke(true);
        _imp->mergeNode->setRenderThreadSafety(eRenderSafetyInstanceSafe);
    }
    if (_imp->timeOffsetNode) {
        _imp->timeOffsetNode->setWhileCreatingPaintStroke(true);
        _imp->timeOffsetNode->setRenderThreadSafety(eRenderSafetyInstanceSafe);
    }
    if (_imp->frameHoldNode) {
        _imp->frameHoldNode->setWhileCreatingPaintStroke(true);
        _imp->frameHoldNode->setRenderThreadSafety(eRenderSafetyInstanceSafe);
    }
}

void
RotoDrawableItem::observeKnobChanges()
{
    const std::list<KnobIPtr>& knobs = getKnobs();

    for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        QObject::connect( (*it)->getSignalSlotHandler().get(), SIGNAL(valueChanged(ViewSpec,int,int)), this, SLOT(onRotoKnobChanged(ViewSpec,int,int)) );
    }
}

void
RotoDrawableItem::createNodes(bool connectNodes)
{
    observeKnobChanges();

    RotoCurveContextPtr context = getContext();
    NodePtr node = context->getNode();
    AppInstancePtr app = node->getApp();
    QString fixedNamePrefix = QString::fromUtf8( node->getScriptName_mt_safe().c_str() );
    fixedNamePrefix.append( QLatin1Char('_') );
    fixedNamePrefix.append( QString::fromUtf8( getScriptName().c_str() ) );
    fixedNamePrefix.append( QLatin1Char('_') );
    fixedNamePrefix.append( QString::number( context->getAge() ) );
    fixedNamePrefix.append( QLatin1Char('_') );

    QString pluginId;
    RotoStrokeType type;
    RotoDrawableItemPtr thisShared = std::dynamic_pointer_cast<RotoDrawableItem>( shared_from_this() );
    assert(thisShared);
    RotoStrokeItemPtr isStroke = std::dynamic_pointer_cast<RotoStrokeItem>(thisShared);

    if (isStroke) {
        type = isStroke->getBrushType();
    } else {
        type = eRotoStrokeTypeSolid;
    }

    switch (type) {
    case eRotoStrokeTypeBlur:
        pluginId = QString::fromUtf8(PLUGINID_NATRON_BLUR);
        break;
    case eRotoStrokeTypeEraser:
        pluginId = QString::fromUtf8(PLUGINID_NATRON_CONSTANT);
        break;
    case eRotoStrokeTypeSolid:
        pluginId = QString::fromUtf8(PLUGINID_OFX_ROTO);
        break;
    case eRotoStrokeTypeClone:
    case eRotoStrokeTypeReveal:
        pluginId = QString::fromUtf8(PLUGINID_NATRON_TRANSFORM);
        break;
    case eRotoStrokeTypeBurn:
    case eRotoStrokeTypeDodge:
        //uses merge
        break;
    case eRotoStrokeTypeSharpen:
        pluginId = QString::fromUtf8(PLUGINID_NATRON_SHARPEN);
        break;
    case eRotoStrokeTypeSmear:
        pluginId = QString::fromUtf8(PLUGINID_NATRON_ROTOSMEAR);
        break;
    }

    QString baseFixedName = fixedNamePrefix;
    if ( !pluginId.isEmpty() ) {
        fixedNamePrefix.append( QString::fromUtf8("Effect") );

        CreateNodeArgs args( pluginId.toStdString(), NodeCollectionPtr() );
        args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
        args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
        args.setProperty<bool>(kCreateNodeArgsPropTrustPluginID, true);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, fixedNamePrefix.toStdString());
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        _imp->effectNode = app->createNode(args);
        if (!_imp->effectNode) {
            throw std::runtime_error("Rotopaint requires the plug-in " + pluginId.toStdString() + " in order to work");
        }
        assert(_imp->effectNode);

        if ( (type == eRotoStrokeTypeClone) || (type == eRotoStrokeTypeReveal) ) {
            {
                fixedNamePrefix = baseFixedName;
                fixedNamePrefix.append( QString::fromUtf8("TimeOffset") );
                CreateNodeArgs args(PLUGINID_NATRON_TIMEOFFSET, NodeCollectionPtr());
                args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
                args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
                args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, fixedNamePrefix.toStdString());

                _imp->timeOffsetNode = app->createNode(args);
                if (!_imp->timeOffsetNode) {
                    throw std::runtime_error("Rotopaint requires the plug-in " PLUGINID_NATRON_TIMEOFFSET " in order to work");
                }
                assert(_imp->timeOffsetNode);
            }
            {
                fixedNamePrefix = baseFixedName;
                fixedNamePrefix.append( QString::fromUtf8("FrameHold") );
                CreateNodeArgs args(PLUGINID_NATRON_FRAMEHOLD, NodeCollectionPtr());
                args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
                args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
                args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, fixedNamePrefix.toStdString());
                _imp->frameHoldNode = app->createNode(args);
                if (!_imp->frameHoldNode) {
                    throw std::runtime_error("Rotopaint requires the plug-in " PLUGINID_NATRON_FRAMEHOLD " in order to work");
                }
                assert(_imp->frameHoldNode);
            }
        }
    }

    fixedNamePrefix = baseFixedName;
    fixedNamePrefix.append( QString::fromUtf8("Merge") );

    CreateNodeArgs args(PLUGINID_NATRON_NATIVE_MERGE, NodeCollectionPtr());
    args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
    args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, fixedNamePrefix.toStdString());

    _imp->mergeNode = app->createNode(args);
    if (!_imp->mergeNode) {
        throw std::runtime_error("Rotopaint requires the plug-in " PLUGINID_NATRON_NATIVE_MERGE " in order to work");
    }
    assert(_imp->mergeNode);

    // Attached before any value or input is set on the nodes: each of those recomputes their
    // hashes, and a hash computed before the attach leaves out the item and follows the
    // RotoPaint input.
    if (_imp->effectNode) {
        _imp->effectNode->attachRotoItem(thisShared);
    }
    if (_imp->mergeNode) {
        _imp->mergeNode->attachRotoItem(thisShared);
    }
    if (_imp->timeOffsetNode) {
        _imp->timeOffsetNode->attachRotoItem(thisShared);
    }
    if (_imp->frameHoldNode) {
        _imp->frameHoldNode->attachRotoItem(thisShared);
    }

    if ( (type != eRotoStrokeTypeSolid) && (type != eRotoStrokeTypeSmear) ) {
        int maxInp = _imp->mergeNode->getNInputs();
        for (int i = 0; i < maxInp; ++i) {
            if ( _imp->mergeNode->getEffectInstance()->isInputMask(i) ) {
                //Connect this rotopaint node as a mask
                bool ok = _imp->mergeNode->connectInput(node, i);
                assert(ok);
                Q_UNUSED(ok);
                break;
            }
        }
    }

    KnobIPtr mergeOperatorKnob = _imp->mergeNode->getKnobByName(kNativeMergeParamOperation);
    assert(mergeOperatorKnob);
    KnobChoice* mergeOp = dynamic_cast<KnobChoice*>( mergeOperatorKnob.get() );
    assert(mergeOp);

    KnobChoicePtr compOp = getOperatorKnob();
    MergingFunctionEnum op;
    if ( (type == eRotoStrokeTypeDodge) || (type == eRotoStrokeTypeBurn) ) {
        op = (type == eRotoStrokeTypeDodge ? eMergeColorDodge : eMergeColorBurn);
    } else if ((type == eRotoStrokeTypeSolid) || (type == eRotoStrokeTypeClone) || (type == eRotoStrokeTypeReveal)) {
        op = eMergeOver;
    } else {
        op = eMergeCopy;
    }
    if (mergeOp) {
        mergeOp->setValueFromID(Merge::getOperatorString(op), 0);
    }
    compOp->setValueFromID(Merge::getOperatorString(op), 0);

    if (isStroke) {
        if (type == eRotoStrokeTypeBlur) {
            double strength = isStroke->getBrushEffectKnob()->getValue();
            KnobIPtr knob = _imp->effectNode->getKnobByName(kBlurCImgParamSize);
            KnobDouble* isDbl = dynamic_cast<KnobDouble*>( knob.get() );
            if (isDbl) {
                isDbl->setValues(strength, strength, ViewSpec::current(), eValueChangedReasonNatronInternalEdited);
            }
        } else if (type == eRotoStrokeTypeSharpen) {
            double strength = isStroke->getBrushEffectKnob()->getValue();
            KnobIPtr knob = _imp->effectNode->getKnobByName(kSharpenParamSize);
            KnobDouble* isDbl = dynamic_cast<KnobDouble*>(knob.get());
            if (isDbl) {
                isDbl->setValues(strength, strength, ViewSpec::current(), eValueChangedReasonNatronInternalEdited);
            }
        } else if (type == eRotoStrokeTypeSmear) {
            KnobDoublePtr spacingKnob = isStroke->getBrushSpacingKnob();
            assert(spacingKnob);
            spacingKnob->setValue(0.05);
        }

        setNodesThreadSafetyForRotopainting();
    }

    if (connectNodes) {
        refreshNodesConnections();
    }
} // RotoDrawableItem::createNodes

std::string
RotoDrawableItem::getCacheID() const
{
    if (!_imp->mergeNode) {
        return getScriptName() + ".RotoDrawableItem";
    }

    //The cache iD is the one of the internal merge node + RotoDrawableItem
    return _imp->mergeNode->getCacheID() + ".RotoDrawableItem";
}

void
RotoDrawableItem::disconnectNodes()
{
    if (_imp->mergeNode) {
        _imp->mergeNode->disconnectInput(0);
        _imp->mergeNode->disconnectInput(1);
    }
    if (_imp->effectNode) {
        _imp->effectNode->disconnectInput(0);
    }
    if (_imp->timeOffsetNode) {
        _imp->timeOffsetNode->disconnectInput(0);
    }
    if (_imp->frameHoldNode) {
        _imp->frameHoldNode->disconnectInput(0);
    }
}

void
RotoDrawableItem::deactivateNodes()
{
    if (_imp->effectNode) {
        _imp->effectNode->deactivate(std::list<NodePtr>(), true, false, false, false);
    }
    if (_imp->mergeNode) {
        _imp->mergeNode->deactivate(std::list<NodePtr>(), true, false, false, false);
    }
    if (_imp->timeOffsetNode) {
        _imp->timeOffsetNode->deactivate(std::list<NodePtr>(), true, false, false, false);
    }
    if (_imp->frameHoldNode) {
        _imp->frameHoldNode->deactivate(std::list<NodePtr>(), true, false, false, false);
    }
}

void
RotoDrawableItem::activateNodes()
{
    if (_imp->effectNode) {
        _imp->effectNode->activate(std::list<NodePtr>(), false, false);
    }
    if (_imp->mergeNode) {
        _imp->mergeNode->activate(std::list<NodePtr>(), false, false);
    }
    if (_imp->timeOffsetNode) {
        _imp->timeOffsetNode->activate(std::list<NodePtr>(), false, false);
    }
    if (_imp->frameHoldNode) {
        _imp->frameHoldNode->activate(std::list<NodePtr>(), false, false);
    }
}

static RotoDrawableItem*
findPreviousOfItemInLayer(RotoLayer* layer,
                          RotoItem* item)
{
    RotoItems layerItems = layer->getItems_mt_safe();

    if ( layerItems.empty() ) {
        return 0;
    }
    RotoItems::iterator found = layerItems.end();
    if (item) {
        for (RotoItems::iterator it = layerItems.begin(); it != layerItems.end(); ++it) {
            if (it->get() == item) {
                found = it;
                break;
            }
        }
        assert( found != layerItems.end() );
    } else {
        found = layerItems.end();
    }

    if ( found != layerItems.end() ) {
        ++found;
        for (; found != layerItems.end(); ++found) {
            //We found another stroke below at the same level
            RotoDrawableItem* isDrawable = dynamic_cast<RotoDrawableItem*>( found->get() );
            if (isDrawable) {
                assert(isDrawable != item);

                return isDrawable;
            }

            //Cycle through a layer that is at the same level
            RotoLayer* isLayer = dynamic_cast<RotoLayer*>( found->get() );
            if (isLayer) {
                RotoDrawableItem* si = findPreviousOfItemInLayer(isLayer, 0);
                if (si) {
                    assert(si != item);

                    return si;
                }
            }
        }
    }

    {
        RotoCurveContextPtr context = layer->getContext();
        NodePtr host = context ? context->getNode() : NodePtr();
        EffectInstancePtr hostEffect = host ? host->getEffectInstance() : EffectInstancePtr();
        if (hostEffect && hostEffect->isPaintTreeRoot(*layer)) {
            return 0;
        }
    }

    //Item was still not found, find in great parent layer
    RotoLayerPtr parentLayer = layer->getParentLayer();
    if (!parentLayer) {
        return 0;
    }
    RotoItems greatParentItems = parentLayer->getItems_mt_safe();

    found = greatParentItems.end();
    for (RotoItems::iterator it = greatParentItems.begin(); it != greatParentItems.end(); ++it) {
        if (it->get() == layer) {
            found = it;
            break;
        }
    }
    assert( found != greatParentItems.end() );
    RotoDrawableItem* ret = findPreviousOfItemInLayer(parentLayer.get(), layer);
    //assert(ret != item); // This assert will pop up when creating 2 layers in a row (one parent and child)

    return ret;
} // findPreviousOfItemInLayer

RotoDrawableItem*
RotoDrawableItem::findPreviousInHierarchy()
{
    RotoLayerPtr layer = getParentLayer();

    if (!layer) {
        return 0;
    }

    return findPreviousOfItemInLayer(layer.get(), this);
}

void
RotoDrawableItem::onRotoKnobChanged(ViewSpec /*view*/,
                                    int /*dimension*/,
                                    int reason)
{
    KnobSignalSlotHandler* handler = qobject_cast<KnobSignalSlotHandler*>( sender() );

    if (!handler) {
        return;
    }

    KnobIPtr triggerKnob = handler->getKnob();
    assert(triggerKnob);
    rotoKnobChanged(triggerKnob, (ValueChangedReasonEnum)reason);
}

void
RotoDrawableItem::rotoKnobChanged(const KnobIPtr& knob,
                                  ValueChangedReasonEnum reason)
{
    if (!_imp->mergeNode) {
        // No render nodes to update: the item belongs to a geometry-only context.
        invalidateContentHash();

        return;
    }

    KnobChoicePtr compKnob = getOperatorKnob();

#ifdef NATRON_ROTO_INVERTIBLE
    KnobBoolPtr invertKnob = getInvertedKnob();
#endif

    RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(this);
    RotoStrokeType type;

    if (isStroke) {
        type = isStroke->getBrushType();
    } else {
        type = eRotoStrokeTypeSolid;
    }

    if (knob == compKnob) {
        KnobIPtr mergeOperatorKnob = _imp->mergeNode->getKnobByName(kNativeMergeParamOperation);
        KnobChoice* mergeOp = dynamic_cast<KnobChoice*>( mergeOperatorKnob.get() );
        if (mergeOp) {
            mergeOp->setValueFromID(compKnob->getEntry( compKnob->getValue() ).id, 0);
        }

        ///Since the compositing operator might have changed, we may have to change the rotopaint tree layout
        if (reason == eValueChangedReasonUserEdited) {
            getContext()->onStructureChanged();
        }
    }
#ifdef NATRON_ROTO_INVERTIBLE
    else if (knob == invertKnob) {
        KnobIPtr mergeMaskInvertKnob = _imp->mergeNode->getKnobByName(kOfxMaskInvertParamName);
        KnobBool* mergeMaskInv = dynamic_cast<KnobBool*>( mergeMaskInvertKnob.get() );
        if (mergeMaskInv) {
            mergeMaskInv->setValue( invertKnob->getValue() );
        }

        ///Since the invert state might have changed, we may have to change the rotopaint tree layout
        if (reason == eValueChangedReasonUserEdited) {
            getContext()->onStructureChanged();
        }
    }
#endif
    else if (knob == _imp->sourceColor) {
        refreshNodesConnections();
        // A host may start the whole tree elsewhere when a stroke clones what lies under it.
        if (const RotoCurveContextPtr context = getContext()) {
            context->onStructureChanged();
        }
    } else if (knob == _imp->effectStrength) {
        double strength = _imp->effectStrength->getValue();
        switch (type) {
        case eRotoStrokeTypeBlur: {
            KnobIPtr knob = _imp->effectNode->getKnobByName(kBlurCImgParamSize);
            KnobDouble* isDbl = dynamic_cast<KnobDouble*>( knob.get() );
            if (isDbl) {
                isDbl->setValues(strength, strength, ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
            }
            break;
        }
        case eRotoStrokeTypeSharpen: {
            KnobIPtr knob = _imp->effectNode->getKnobByName(kSharpenParamSize);
            KnobDouble* isDbl = dynamic_cast<KnobDouble*>(knob.get());
            if (isDbl) {
                isDbl->setValues(strength, strength, ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
            }
            break;
        }
        default:
            //others don't have a control
            break;
        }
    } else if ( (knob == _imp->timeOffset) && _imp->timeOffsetNode ) {
        int offsetMode_i = _imp->timeOffsetMode->getValue();
        KnobIPtr offsetKnob;

        if (offsetMode_i == 0) {
            offsetKnob = _imp->timeOffsetNode->getKnobByName(kTimeOffsetParamTimeOffset);
        } else {
            offsetKnob = _imp->frameHoldNode->getKnobByName(kFrameHoldParamFirstFrame);
        }
        KnobDouble* offset = dynamic_cast<KnobDouble*>(offsetKnob.get());
        if (offset) {
            double value = _imp->timeOffset->getValue();
            offset->setValue(value);
        }
    } else if ( (knob == _imp->timeOffsetMode) && _imp->timeOffsetNode ) {
        refreshNodesConnections();
    }

    if ( (type == eRotoStrokeTypeClone) || (type == eRotoStrokeTypeReveal) ) {
        if (knob == _imp->cloneTranslate) {
            KnobIPtr translateKnob = _imp->effectNode->getKnobByName(kTransformParamTranslate);
            KnobDouble* translate = dynamic_cast<KnobDouble*>( translateKnob.get() );
            if (translate) {
                translate->clone( _imp->cloneTranslate.get() );
            }
        } else if (knob == _imp->cloneRotate) {
            KnobIPtr rotateKnob = _imp->effectNode->getKnobByName(kTransformParamRotate);
            KnobDouble* rotate = dynamic_cast<KnobDouble*>( rotateKnob.get() );
            if (rotate) {
                rotate->clone( _imp->cloneRotate.get() );
            }
        } else if (knob == _imp->cloneScale) {
            KnobIPtr scaleKnob = _imp->effectNode->getKnobByName(kTransformParamScale);
            KnobDouble* scale = dynamic_cast<KnobDouble*>( scaleKnob.get() );
            if (scale) {
                scale->clone( _imp->cloneScale.get() );
            }
        } else if (knob == _imp->cloneScaleUniform) {
            KnobIPtr uniformKnob = _imp->effectNode->getKnobByName(kTransformParamUniform);
            KnobBool* uniform = dynamic_cast<KnobBool*>( uniformKnob.get() );
            if (uniform) {
                uniform->clone( _imp->cloneScaleUniform.get() );
            }
        } else if (knob == _imp->cloneSkewX) {
            KnobIPtr skewxKnob = _imp->effectNode->getKnobByName(kTransformParamSkewX);
            KnobDouble* skewX = dynamic_cast<KnobDouble*>( skewxKnob.get() );
            if (skewX) {
                skewX->clone( _imp->cloneSkewX.get() );
            }
        } else if (knob == _imp->cloneSkewY) {
            KnobIPtr skewyKnob = _imp->effectNode->getKnobByName(kTransformParamSkewY);
            KnobDouble* skewY = dynamic_cast<KnobDouble*>( skewyKnob.get() );
            if (skewY) {
                skewY->clone( _imp->cloneSkewY.get() );
            }
        } else if (knob == _imp->cloneSkewOrder) {
            KnobIPtr skewOrderKnob = _imp->effectNode->getKnobByName(kTransformParamSkewOrder);
            KnobChoice* skewOrder = dynamic_cast<KnobChoice*>( skewOrderKnob.get() );
            if (skewOrder) {
                skewOrder->clone( _imp->cloneSkewOrder.get() );
            }
        } else if (knob == _imp->cloneCenter) {
            KnobIPtr centerKnob = _imp->effectNode->getKnobByName(kTransformParamCenter);
            KnobDouble* center = dynamic_cast<KnobDouble*>( centerKnob.get() );
            if (center) {
                center->clone( _imp->cloneCenter.get() );
            }
        } else if (knob == _imp->cloneFilter) {
            KnobIPtr filterKnob = _imp->effectNode->getKnobByName(kTransformParamFilter);
            KnobChoice* filter = dynamic_cast<KnobChoice*>( filterKnob.get() );
            if (filter) {
                filter->clone( _imp->cloneFilter.get() );
            }
        } else if (knob == _imp->cloneBlackOutside) {
            KnobIPtr boKnob = _imp->effectNode->getKnobByName(kTransformParamBlackOutside);
            KnobBool* bo = dynamic_cast<KnobBool*>( boKnob.get() );
            if (bo) {
                bo->clone( _imp->cloneBlackOutside.get() );
            }
        }
    }

    invalidateContentHash();
} // RotoDrawableItem::rotoKnobChanged

void
RotoDrawableItem::appendLiveContentHash(ContentHasher& h) const
{
    RotoItem::appendLiveContentHash(h);

    // Read before any knob: a change made meanwhile moves it past the one stored, so the next call
    // rebuilds.
    const U64 generation = _imp->knobsGeneration->load(std::memory_order_acquire);
    QMutexLocker l(&_imp->knobsHashMutex);
    std::vector<RotoDrawableItemPrivate::KnobHashEntry>& entries = _imp->knobsHashEntries;
    if (!_imp->knobsHashValid || (_imp->knobsHashGeneration != generation)) {
        entries.clear();
        const std::list<KnobIPtr>& knobs = getKnobs();
        for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            RotoDrawableItemPrivate::KnobHashEntry entry;
            entry.hashed = (*it)->isRenderHashed();
            entry.hash = 0;
            if (entry.hashed) {
                bool hasExpression = false;
                bool readsOutsideKnob = false;
                (*it)->getContentHashDependencies(&hasExpression, &readsOutsideKnob);
                if (readsOutsideKnob) {
                    entry.liveKnob = *it;
                } else {
                    entry.hash = (*it)->getContentHash();
                }
            }
            entries.push_back(entry);
        }
        _imp->knobsHashGeneration = generation;
        _imp->knobsHashValid = true;
        notifyContentRehashedForTests();
    }

    // The knob list is fixed at construction, so positions identify knobs without their names.
    for (std::size_t i = 0; i < entries.size(); ++i) {
        h.appendBool(entries[i].hashed);
        if (entries[i].hashed) {
            h.appendU64(entries[i].liveKnob ? entries[i].liveKnob->getContentHash() : entries[i].hash);
        }
    }
}

bool
RotoDrawableItem::isMaskFrameInvariant() const
{
    return isMaskFrameInvariant(getContentHash());
}

bool
RotoDrawableItem::isMaskFrameInvariant(U64 contentHash) const
{
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR
    // The motion blur type lives on the context, outside the item's content hash.
    if (dynamic_cast<const Bezier*>(this) && (getContext()->getMotionBlurTypeKnob()->getValue() == 0) && (_imp->motionBlur->getValue() > 0.)) {
        return false;
    }
#endif
    {
        QMutexLocker l(&_imp->frameInvarianceMutex);
        if ((_imp->frameInvarianceHash != 0) && (_imp->frameInvarianceHash == contentHash)) {
            return _imp->frameInvariant;
        }
    }
    const bool invariant = computeMaskFrameInvariant();
    // An edit made while the answer was computed may not show in it, so it is kept only when the
    // content is still the one it was asked for.
    if (getContentHash() == contentHash) {
        QMutexLocker l(&_imp->frameInvarianceMutex);
        _imp->frameInvarianceHash = contentHash;
        _imp->frameInvariant = invariant;
    }

    return invariant;
}

namespace {

// A knob keeps one curve per dimension for every view, so view 0's curve is every view's.
bool
knobVariesOverFrames(const KnobIPtr& knob)
{
    if (!knob->canAnimate()) {
        return false;
    }
    for (int i = 0; i < knob->getDimension(); ++i) {
        const CurvePtr curve = knob->getCurve(ViewIdx(0), i, true);
        if (curve && !curve->isConstant()) {
            return true;
        }
    }

    return false;
}

bool
pointVariesOverFrames(const BezierCP& point)
{
    // An override's values over time are unknown here.
    if (point.hasPositionOverride(false)) {
        return true;
    }
    const CurvePtr curves[] = { point.getXCurve(), point.getYCurve(), point.getLeftXCurve(), point.getLeftYCurve(), point.getRightXCurve(), point.getRightYCurve() };
    for (const CurvePtr& curve : curves) {
        if (curve && !curve->isConstant()) {
            return true;
        }
    }

    return false;
}

} // anon namespace

bool
RotoDrawableItem::computeMaskFrameInvariant() const
{
    const std::list<KnobIPtr>& knobs = getKnobs();
    for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        const KnobIPtr& knob = *it;
        if (!knob->isRenderHashed() || (knob == _imp->activated) || (knob == _imp->lifeTime) || (knob == _imp->lifeTimeFrame)) {
            continue;
        }
        bool hasExpression = false;
        bool readsOutsideKnob = false;
        knob->getContentHashDependencies(&hasExpression, &readsOutsideKnob);
        if (hasExpression || readsOutsideKnob || knobVariesOverFrames(knob)) {
            return false;
        }
    }

    const Bezier* isBezier = dynamic_cast<const Bezier*>(this);
    if (isBezier) {
        if (isBezier->hasTrackLinks()) {
            return false;
        }
        const std::list<BezierCPPtr> points = isBezier->getControlPoints_mt_safe(false);
        for (std::list<BezierCPPtr>::const_iterator it = points.begin(); it != points.end(); ++it) {
            if (pointVariesOverFrames(**it)) {
                return false;
            }
        }
        const std::list<BezierCPPtr> feathers = isBezier->getFeatherPoints_mt_safe(false);
        for (std::list<BezierCPPtr>::const_iterator it = feathers.begin(); it != feathers.end(); ++it) {
            if (pointVariesOverFrames(**it)) {
                return false;
            }
        }
    }

    return true;
}

bool
RotoDrawableItem::isFrameInvariant() const
{
    if (!isMaskFrameInvariant()) {
        return false;
    }
    if (!isGloballyActivated()) {
        return true;
    }
    // Such a context draws every item at every frame (isActivated()), whatever its lifetime,
    // which for a paint stroke defaults to a single frame.
    const RotoCurveContextPtr context = getContext();
    if (context && context->getIgnoreItemLifetimes()) {
        return true;
    }
    const KnobIPtr lifetimeKnobs[] = { _imp->lifeTime, _imp->lifeTimeFrame, _imp->activated };
    for (const KnobIPtr& knob : lifetimeKnobs) {
        bool hasExpression = false;
        bool readsOutsideKnob = false;
        knob->getContentHashDependencies(&hasExpression, &readsOutsideKnob);
        if (hasExpression || readsOutsideKnob || knobVariesOverFrames(knob)) {
            return false;
        }
    }
    const int lifetime = _imp->lifeTime->getValue();

    return (lifetime == eRotoPaintItemLifeTimeTypeAll) || (lifetime == eRotoPaintItemLifeTimeTypeCustom);
}

NodePtr
RotoDrawableItem::getEffectNode() const
{
    return _imp->effectNode;
}

NodePtr
RotoDrawableItem::getMergeNode() const
{
    return _imp->mergeNode;
}

NodePtr
RotoDrawableItem::getTimeOffsetNode() const
{
    return _imp->timeOffsetNode;
}

NodePtr
RotoDrawableItem::getFrameHoldNode() const
{
    return _imp->frameHoldNode;
}

void
RotoDrawableItem::refreshNodesConnections()
{
    if (!_imp->mergeNode) {
        return;
    }
    RotoDrawableItem* previous = findPreviousInHierarchy();
    EffectInstancePtr hostEffect = getContext()->getNode()->getEffectInstance();
    NodePtr rotoPaintInput = hostEffect->getPaintTreeSourceFor(*this);
    NodePtr upstreamNode = previous ? previous->getMergeNode() : rotoPaintInput;
    RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(this);
    RotoStrokeType type;

    if (isStroke) {
        type = isStroke->getBrushType();
    } else {
        type = eRotoStrokeTypeSolid;
    }

    if ( _imp->effectNode &&
         ( type != eRotoStrokeTypeEraser) ) {
        /*
           Tree for this effect goes like this:
                  Effect - <Optional Time Node>------- Reveal input (Reveal/Clone) or Upstream Node otherwise
                /
           Merge
           \--------------------------------------Upstream Node

         */

        NodePtr effectInput;
        if (!_imp->timeOffsetNode) {
            effectInput = _imp->effectNode;
        } else {
            double timeOffsetMode_i = _imp->timeOffsetMode->getValue();
            if (timeOffsetMode_i == 0) {
                //relative
                effectInput = _imp->timeOffsetNode;
            } else {
                effectInput = _imp->frameHoldNode;
            }
            if (_imp->effectNode->getInput(0) != effectInput) {
                _imp->effectNode->disconnectInput(0);
                _imp->effectNode->connectInputBase(effectInput, 0);
            }
        }
        /*
         * This case handles: Stroke, Blur, Sharpen, Smear, Clone
         */
        if (_imp->mergeNode->getInput(1) != _imp->effectNode) {
            _imp->mergeNode->disconnectInput(1);
            _imp->mergeNode->connectInputBase(_imp->effectNode, 1); // A
        }

        if (_imp->mergeNode->getInput(0) != upstreamNode) {
            _imp->mergeNode->disconnectInput(0);
            if (upstreamNode) {
                _imp->mergeNode->connectInputBase(upstreamNode, 0); // B
            }
        }


        int reveal_i = _imp->sourceColor->getValue();
        NodePtr revealInput;
        bool shouldUseUpstreamForReveal = true;
        if ( ( (type == eRotoStrokeTypeReveal) ||
               ( type == eRotoStrokeTypeClone) ) && ( reveal_i > 0) ) {
            shouldUseUpstreamForReveal = false;
            revealInput = hostEffect->getPaintTreeRevealSource(*this, reveal_i);
        }
        if (!revealInput && shouldUseUpstreamForReveal) {
            if (type != eRotoStrokeTypeSolid) {
                revealInput = upstreamNode;
            }
        }

        if (revealInput) {
            if (effectInput->getInput(0) != revealInput) {
                effectInput->disconnectInput(0);
                effectInput->connectInputBase(revealInput, 0);
            }
        } else {
            if ( effectInput->getInput(0) ) {
                effectInput->disconnectInput(0);
            }
        }
    } else {
        assert(type == eRotoStrokeTypeEraser || type == eRotoStrokeTypeDodge || type == eRotoStrokeTypeBurn);

        if (type == eRotoStrokeTypeEraser) {
            /*
               Tree for this effect goes like this:
                    Constant or RotoPaint bg input
                    /
               Merge
               \--------------------Upstream Node

             */


            NodePtr eraserInput = rotoPaintInput ? rotoPaintInput : _imp->effectNode;
            if (_imp->mergeNode->getInput(1) != eraserInput) {
                _imp->mergeNode->disconnectInput(1);
                if (eraserInput) {
                    _imp->mergeNode->connectInputBase(eraserInput, 1); // A
                }
            }


            if (_imp->mergeNode->getInput(0) != upstreamNode) {
                _imp->mergeNode->disconnectInput(0);
                if (upstreamNode) {
                    _imp->mergeNode->connectInputBase(upstreamNode, 0); // B
                }
            }
        } else if ((type == eRotoStrokeTypeDodge) || (type == eRotoStrokeTypeBurn)) {
            /*
               Tree for this effect goes like this:
                            Upstream Node
                            /
               Merge (Dodge/Burn)
                            \Upstream Node

             */

            if (_imp->mergeNode->getInput(1) != upstreamNode) {
                _imp->mergeNode->disconnectInput(1);
                if (upstreamNode) {
                    _imp->mergeNode->connectInputBase(upstreamNode, 1); // A
                }
            }


            if (_imp->mergeNode->getInput(0) != upstreamNode) {
                _imp->mergeNode->disconnectInput(0);
                if (upstreamNode) {
                    _imp->mergeNode->connectInputBase(upstreamNode, 0); // B
                }
            }
        } else {
            //unhandled case
            assert(false);
        }
    } //if (_imp->effectNode &&  type != eRotoStrokeTypeEraser)
} // RotoDrawableItem::refreshNodesConnections

void
RotoDrawableItem::resetNodesThreadSafety()
{
    if (_imp->effectNode) {
        _imp->effectNode->revertToPluginThreadSafety();
    }
    if (_imp->mergeNode) {
        _imp->mergeNode->revertToPluginThreadSafety();
    }
    if (_imp->timeOffsetNode) {
        _imp->timeOffsetNode->revertToPluginThreadSafety();
    }
    if (_imp->frameHoldNode) {
        _imp->frameHoldNode->revertToPluginThreadSafety();
    }
    getContext()->getNode()->revertToPluginThreadSafety();
}

void
RotoDrawableItem::clone(const RotoItem* other)
{
    const RotoDrawableItem* otherDrawable = dynamic_cast<const RotoDrawableItem*>(other);

    if (!otherDrawable) {
        return;
    }
    // By name: a hosting effect may add knobs of its own after the built-in ones.
    for (std::list<KnobIPtr>::iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        KnobIPtr otherKnob = otherDrawable->getKnobByName((*it)->getName());
        if (otherKnob) {
            (*it)->clone(otherKnob);
        }
    }
    {
        QMutexLocker l(&itemMutex);
        std::memcpy(_imp->overlayColor, otherDrawable->_imp->overlayColor, sizeof(double) * 4);
    }
    RotoItem::clone(other);
}

static void
serializeRotoKnob(const KnobIPtr& knob,
                  Serialization::KnobSerialization* serialization)
{
    knob->toSerialization(serialization);
}

void
RotoDrawableItem::serializeKnobs(std::list<Serialization::KnobSerialization>* knobs) const
{
    for (std::list<KnobIPtr>::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        knobs->push_back(Serialization::KnobSerialization());
        serializeRotoKnob(*it, &knobs->back());
    }
}

void
RotoDrawableItem::restoreSavedKnobs(const std::list<Serialization::KnobSerialization>& knobs,
                                    const double overlayColor[4])
{
    for (std::list<Serialization::KnobSerialization>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        const std::string serializedName = NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(it->name);
        for (std::list<KnobIPtr>::const_iterator it2 = _imp->knobs.begin(); it2 != _imp->knobs.end(); ++it2) {
            if ((*it2)->getName() == serializedName) {
                KnobIPtr serializedKnob = createDetachedKnobFromSerialization(completeKnobSerializationForKnob(**it2, *it));
                if (!serializedKnob) {
                    break;
                }
                KnobSignalSlotHandlerPtr s = (*it2)->getSignalSlotHandler();
                s->blockSignals(true);
                (*it2)->clone(serializedKnob.get());
                s->blockSignals(false);
                break;
            }
        }
    }
    {
        QMutexLocker l(&itemMutex);
        std::memcpy(_imp->overlayColor, overlayColor, sizeof(double) * 4);
    }

    if (!_imp->mergeNode) {
        // A geometry-only context gives its items no render nodes to push the values to.
        return;
    }

    RotoStrokeType type;
    RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(this);
    if (isStroke) {
        type = isStroke->getBrushType();
    } else {
        type = eRotoStrokeTypeSolid;
    }

    KnobChoicePtr compKnob = getOperatorKnob();
    KnobIPtr mergeOperatorKnob = _imp->mergeNode->getKnobByName(kNativeMergeParamOperation);
    KnobChoice* mergeOp = dynamic_cast<KnobChoice*>( mergeOperatorKnob.get() );
    if (mergeOp) {
        mergeOp->setValueFromID(compKnob->getEntry( compKnob->getValue() ).id, 0);
    }

    if ( (type == eRotoStrokeTypeClone) || (type == eRotoStrokeTypeReveal) ) {
        KnobIPtr translateKnob = _imp->effectNode->getKnobByName(kTransformParamTranslate);
        KnobDouble* translate = dynamic_cast<KnobDouble*>( translateKnob.get() );
        if (translate) {
            translate->clone( _imp->cloneTranslate.get() );
        }
        KnobIPtr rotateKnob = _imp->effectNode->getKnobByName(kTransformParamRotate);
        KnobDouble* rotate = dynamic_cast<KnobDouble*>( rotateKnob.get() );
        if (rotate) {
            rotate->clone( _imp->cloneRotate.get() );
        }
        KnobIPtr scaleKnob = _imp->effectNode->getKnobByName(kTransformParamScale);
        KnobDouble* scale = dynamic_cast<KnobDouble*>( scaleKnob.get() );
        if (scale) {
            scale->clone( _imp->cloneScale.get() );
        }
        KnobIPtr uniformKnob = _imp->effectNode->getKnobByName(kTransformParamUniform);
        KnobBool* uniform = dynamic_cast<KnobBool*>( uniformKnob.get() );
        if (uniform) {
            uniform->clone( _imp->cloneScaleUniform.get() );
        }
        KnobIPtr skewxKnob = _imp->effectNode->getKnobByName(kTransformParamSkewX);
        KnobDouble* skewX = dynamic_cast<KnobDouble*>( skewxKnob.get() );
        if (skewX) {
            skewX->clone( _imp->cloneSkewX.get() );
        }
        KnobIPtr skewyKnob = _imp->effectNode->getKnobByName(kTransformParamSkewY);
        KnobDouble* skewY = dynamic_cast<KnobDouble*>( skewyKnob.get() );
        if (skewY) {
            skewY->clone( _imp->cloneSkewY.get() );
        }
        KnobIPtr skewOrderKnob = _imp->effectNode->getKnobByName(kTransformParamSkewOrder);
        KnobChoice* skewOrder = dynamic_cast<KnobChoice*>( skewOrderKnob.get() );
        if (skewOrder) {
            skewOrder->clone( _imp->cloneSkewOrder.get() );
        }
        KnobIPtr centerKnob = _imp->effectNode->getKnobByName(kTransformParamCenter);
        KnobDouble* center = dynamic_cast<KnobDouble*>( centerKnob.get() );
        if (center) {
            center->clone( _imp->cloneCenter.get() );
        }
        KnobIPtr filterKnob = _imp->effectNode->getKnobByName(kTransformParamFilter);
        KnobChoice* filter = dynamic_cast<KnobChoice*>( filterKnob.get() );
        if (filter) {
            filter->clone( _imp->cloneFilter.get() );
        }
        KnobIPtr boKnob = _imp->effectNode->getKnobByName(kTransformParamBlackOutside);
        KnobBool* bo = dynamic_cast<KnobBool*>( boKnob.get() );
        if (bo) {
            bo->clone( _imp->cloneBlackOutside.get() );
        }

        int offsetMode_i = _imp->timeOffsetMode->getValue();
        KnobIPtr offsetKnob;

        if (offsetMode_i == 0) {
            offsetKnob = _imp->timeOffsetNode->getKnobByName(kTimeOffsetParamTimeOffset);
        } else {
            offsetKnob = _imp->frameHoldNode->getKnobByName(kFrameHoldParamFirstFrame);
        }
        KnobDouble* offset = dynamic_cast<KnobDouble*>(offsetKnob.get());
        if (offset) {
            offset->clone( _imp->timeOffset.get() );
        }
    } else if ((type == eRotoStrokeTypeBlur) || (type == eRotoStrokeTypeSharpen)) {
        KnobIPtr knob = _imp->effectNode->getKnobByName((type == eRotoStrokeTypeBlur) ? kBlurCImgParamSize : kSharpenParamSize);
        KnobDouble* isDbl = dynamic_cast<KnobDouble*>( knob.get() );
        if (isDbl) {
            isDbl->clone( _imp->effectStrength.get() );
        }
    }
} // RotoDrawableItem::restoreSavedKnobs

bool
RotoDrawableItem::isActivated(double time) const
{
    if ( !isGloballyActivated() ) {
        return false;
    }
    {
        const RotoCurveContextPtr context = getContext();
        if (context && context->getIgnoreItemLifetimes()) {
            return true;
        }
    }
    try {
        RotoPaintItemLifeTimeTypeEnum lifetime = (RotoPaintItemLifeTimeTypeEnum)_imp->lifeTime->getValue();
        switch (lifetime) {
        case eRotoPaintItemLifeTimeTypeAll: {
            return true;
        }
        case eRotoPaintItemLifeTimeTypeSingle: {
            return time == _imp->lifeTimeFrame->getValue();
        }
        case eRotoPaintItemLifeTimeTypeFromStart: {
            return time <= _imp->lifeTimeFrame->getValue();
        }
        case eRotoPaintItemLifeTimeTypeToEnd: {
            return time >= _imp->lifeTimeFrame->getValue();
        }
        case eRotoPaintItemLifeTimeTypeCustom: {
            return _imp->activated->getValueAtTime(time);
        }
        }
    } catch (std::runtime_error&) {
    }
    return false;
}

void
RotoDrawableItem::setActivated(bool a,
                               double time)
{
    _imp->activated->setValueAtTime(time, a, ViewSpec::all(), 0);
    getContext()->onItemKnobChanged();
}

double
RotoDrawableItem::getOpacity(double time) const
{
    ///MT-safe thanks to Knob
    return _imp->opacity->getValueAtTime(time);
}

void
RotoDrawableItem::setOpacity(double o,
                             double time)
{
    _imp->opacity->setValueAtTime(time, o, ViewSpec::all(), 0);
    getContext()->onItemKnobChanged();
}

double
RotoDrawableItem::getFeatherDistance(double time) const
{
    ///MT-safe thanks to Knob
    return _imp->feather->getValueAtTime(time);
}

void
RotoDrawableItem::setFeatherDistance(double d,
                                     double time)
{
    _imp->feather->setValueAtTime(time, d, ViewSpec::all(), 0);
    getContext()->onItemKnobChanged();
}

int
RotoDrawableItem::getNumKeyframesFeatherDistance() const
{
    return _imp->feather->getKeyFramesCount(ViewSpec::current(), 0);
}

void
RotoDrawableItem::setFeatherFallOff(double f,
                                    double time)
{
    _imp->featherFallOff->setValueAtTime(time, f, ViewSpec::all(), 0);
    getContext()->onItemKnobChanged();
}

double
RotoDrawableItem::getFeatherFallOff(double time) const
{
    ///MT-safe thanks to Knob
    return _imp->featherFallOff->getValueAtTime(time);
}

bool
RotoDrawableItem::getInverted(double time) const
{
    ///MT-safe thanks to Knob
#ifdef NATRON_ROTO_INVERTIBLE

    return _imp->inverted->getValueAtTime(time);
#else
    Q_UNUSED(time);

    return false;
#endif
}

void
RotoDrawableItem::getColor(double time,
                           double* color) const
{
    color[0] = _imp->color->getValueAtTime(time, 0);
    color[1] = _imp->color->getValueAtTime(time, 1);
    color[2] = _imp->color->getValueAtTime(time, 2);
}

void
RotoDrawableItem::setColor(double time,
                           double r,
                           double g,
                           double b)
{
    _imp->color->setValueAtTime(time, r, ViewSpec::all(), 0);
    _imp->color->setValueAtTime(time, g, ViewSpec::all(), 1);
    _imp->color->setValueAtTime(time, b, ViewSpec::all(), 2);
    getContext()->onItemKnobChanged();
}

int
RotoDrawableItem::getCompositingOperator() const
{
    return _imp->compOperator->getValue();
}

void
RotoDrawableItem::setCompositingOperator(int op)
{
    _imp->compOperator->setValue( op);
}

std::string
RotoDrawableItem::getCompositingOperatorToolTip() const
{
    return _imp->compOperator->getHintToolTipFull();
}

void
RotoDrawableItem::getOverlayColor(double* color) const
{
    QMutexLocker l(&itemMutex);
    std::memcpy(color, _imp->overlayColor, sizeof(double) * 4);
}

void
RotoDrawableItem::setOverlayColor(const double *color)
{
    ///MT-safe: only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    {
        QMutexLocker l(&itemMutex);
        std::memcpy(_imp->overlayColor, color, sizeof(double) * 4);
    }
    Q_EMIT overlayColorChanged();
}

KnobBoolPtr RotoDrawableItem::getActivatedKnob() const
{
    return _imp->activated;
}

KnobDoublePtr RotoDrawableItem::getFeatherKnob() const
{
    return _imp->feather;
}

KnobDoublePtr RotoDrawableItem::getFeatherFallOffKnob() const
{
    return _imp->featherFallOff;
}

KnobDoublePtr RotoDrawableItem::getOpacityKnob() const
{
    return _imp->opacity;
}

KnobBoolPtr RotoDrawableItem::getInvertedKnob() const
{
#ifdef NATRON_ROTO_INVERTIBLE

    return _imp->inverted;
#else

    return KnobBoolPtr();
#endif
}

KnobChoicePtr RotoDrawableItem::getOperatorKnob() const
{
    return _imp->compOperator;
}

KnobColorPtr RotoDrawableItem::getColorKnob() const
{
    return _imp->color;
}

KnobDoublePtr
RotoDrawableItem::getBrushSizeKnob() const
{
    return _imp->brushSize;
}

KnobDoublePtr
RotoDrawableItem::getBrushHardnessKnob() const
{
    return _imp->brushHardness;
}

KnobDoublePtr
RotoDrawableItem::getBrushSpacingKnob() const
{
    return _imp->brushSpacing;
}

KnobDoublePtr
RotoDrawableItem::getBrushEffectKnob() const
{
    return _imp->effectStrength;
}

KnobDoublePtr
RotoDrawableItem::getBrushVisiblePortionKnob() const
{
    return _imp->visiblePortion;
}

KnobBoolPtr
RotoDrawableItem::getPressureOpacityKnob() const
{
    return _imp->pressureOpacity;
}

KnobBoolPtr
RotoDrawableItem::getPressureSizeKnob() const
{
    return _imp->pressureSize;
}

KnobBoolPtr
RotoDrawableItem::getPressureHardnessKnob() const
{
    return _imp->pressureHardness;
}

KnobBoolPtr
RotoDrawableItem::getBuildupKnob() const
{
    return _imp->buildUp;
}

KnobIntPtr
RotoDrawableItem::getTimeOffsetKnob() const
{
    return _imp->timeOffset;
}

KnobChoicePtr
RotoDrawableItem::getTimeOffsetModeKnob() const
{
    return _imp->timeOffsetMode;
}

KnobChoicePtr
RotoDrawableItem::getBrushSourceTypeKnob() const
{
    return _imp->sourceColor;
}

KnobDoublePtr
RotoDrawableItem::getBrushCloneTranslateKnob() const
{
    return _imp->cloneTranslate;
}

KnobDoublePtr
RotoDrawableItem::getCenterKnob() const
{
    return _imp->center;
}

KnobIntPtr
RotoDrawableItem::getLifeTimeFrameKnob() const
{
    return _imp->lifeTimeFrame;
}

KnobDoublePtr
RotoDrawableItem::getMotionBlurAmountKnob() const
{
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR

    return _imp->motionBlur;
#else

    return KnobDoublePtr();
#endif
}

KnobDoublePtr
RotoDrawableItem::getShutterOffsetKnob() const
{
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR

    return _imp->customOffset;
#else

    return KnobDoublePtr();
#endif
}

KnobDoublePtr
RotoDrawableItem::getShutterKnob() const
{
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR

    return _imp->shutter;
#else

    return KnobDoublePtr();
#endif
}

KnobChoicePtr
RotoDrawableItem::getShutterTypeKnob() const
{
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR

    return _imp->shutterType;
#else

    return KnobChoicePtr();
#endif
}

void
RotoDrawableItem::setKeyframeOnAllTransformParameters(double time)
{
    _imp->translate->setValueAtTime(time, _imp->translate->getValue(0), ViewSpec::all(), 0);
    _imp->translate->setValueAtTime(time, _imp->translate->getValue(1), ViewSpec::all(), 1);

    _imp->scale->setValueAtTime(time, _imp->scale->getValue(0), ViewSpec::all(), 0);
    _imp->scale->setValueAtTime(time, _imp->scale->getValue(1), ViewSpec::all(), 1);

    _imp->rotate->setValueAtTime(time, _imp->rotate->getValue(0), ViewSpec::all(), 0);

    _imp->skewX->setValueAtTime(time, _imp->skewX->getValue(0), ViewSpec::all(), 0);
    _imp->skewY->setValueAtTime(time, _imp->skewY->getValue(0), ViewSpec::all(), 0);
}

const std::list<KnobIPtr>&
RotoDrawableItem::getKnobs() const
{
    return _imp->knobs;
}

void
RotoDrawableItem::getTransformAtTime(double time,
                                     Transform::Matrix3x3* matrix) const
{
    RotoCurveContextPtr context = getContext();
    if (!context) {
        getLocalTransformAtTime(time, matrix);

        return;
    }
    Transform::Matrix3x3 local;
    getLocalTransformAtTime(time, &local);
    context->composeItemTransform(*this, time, local, matrix);
}

U64
RotoDrawableItem::getOverlayTransformAtTime(double time,
                                            Transform::Matrix3x3* matrix) const
{
    assert(QThread::currentThread() == qApp->thread());

    // Ids are unique across items, so a caller hashing several items' ids never sees two
    // different matrices under one id.
    static std::atomic<U64> lastId(0);

    RotoCurveContextPtr context = getContext();
    // Generations are read before any knob: a change made meanwhile moves them past the ones
    // stored, so the next call evaluates again.
    const U64 knobsGeneration = _imp->knobsGeneration->load(std::memory_order_acquire);
    bool memoizable = context && context->composesOnlyLayerTransforms() && _imp->transformFollows.get(_imp->transformKnobs, knobsGeneration);
    const bool layersOwnTransforms = memoizable && context->layersOwnTransforms();
    RotoDrawableItemPrivate::LayerGenerations& layers = _imp->overlayTransformLayersScratch;
    layers.clear();
    if (layersOwnTransforms) {
        for (RotoLayerPtr layer = getParentLayer(); layer; layer = layer->getParentLayer()) {
            const U64 layerGeneration = layer->getKnobsGeneration();
            if (!layer->transformFollowsKnobsContent(layerGeneration)) {
                memoizable = false;
                break;
            }
            layers.push_back(std::make_pair(RotoLayerWPtr(layer), layerGeneration));
        }
    }
    if (!memoizable) {
        _imp->overlayTransformValid = false;
        getTransformAtTime(time, matrix);

        return ++lastId;
    }

    bool hit = _imp->overlayTransformValid && (_imp->overlayTransformTime == time) && (_imp->overlayTransformKnobsGeneration == knobsGeneration) && (_imp->overlayTransformLayersOwnTransforms == layersOwnTransforms) && (_imp->overlayTransformLayers.size() == layers.size());
    for (std::size_t i = 0; hit && (i < layers.size()); ++i) {
        const std::pair<RotoLayerWPtr, U64>& stored = _imp->overlayTransformLayers[i];
        // A layer freed and another made at its address must not match: the stored one has expired.
        hit = (stored.second == layers[i].second) && (stored.first.lock() == layers[i].first.lock());
    }
    if (!hit) {
        getTransformAtTime(time, &_imp->overlayTransform);
        _imp->overlayTransformValid = true;
        _imp->overlayTransformTime = time;
        _imp->overlayTransformKnobsGeneration = knobsGeneration;
        _imp->overlayTransformLayersOwnTransforms = layersOwnTransforms;
        _imp->overlayTransformLayers.swap(layers);
        _imp->overlayTransformId = ++lastId;
    }
    *matrix = _imp->overlayTransform;

    return _imp->overlayTransformId;
} // RotoDrawableItem::getOverlayTransformAtTime

void
RotoDrawableItem::getLocalTransformAtTime(double time,
                                          Transform::Matrix3x3* matrix) const
{
    double tx = _imp->translate->getValueAtTime(time, 0);
    double ty = _imp->translate->getValueAtTime(time, 1);
    double sx = _imp->scale->getValueAtTime(time, 0);
    double sy = _imp->scaleUniform->getValueAtTime(time) ? sx : _imp->scale->getValueAtTime(time, 1);
    double skewX = _imp->skewX->getValueAtTime(time, 0);
    double skewY = _imp->skewY->getValueAtTime(time, 0);
    double rot = _imp->rotate->getValueAtTime(time, 0);

    rot = Transform::toRadians(rot);
    double centerX = _imp->center->getValueAtTime(time, 0);
    double centerY = _imp->center->getValueAtTime(time, 1);
    bool skewOrderYX = _imp->skewOrder->getValueAtTime(time) == 1;
    *matrix = Transform::matTransformCanonical(tx, ty, sx, sy, skewX, skewY, skewOrderYX, rot, centerX, centerY);

    Transform::Matrix3x3 extraMat;
    extraMat.a = _imp->extraMatrix->getValueAtTime(time, 0); extraMat.b = _imp->extraMatrix->getValueAtTime(time, 1); extraMat.c = _imp->extraMatrix->getValueAtTime(time, 2);
    extraMat.d = _imp->extraMatrix->getValueAtTime(time, 3); extraMat.e = _imp->extraMatrix->getValueAtTime(time, 4); extraMat.f = _imp->extraMatrix->getValueAtTime(time, 5);
    extraMat.g = _imp->extraMatrix->getValueAtTime(time, 6); extraMat.h = _imp->extraMatrix->getValueAtTime(time, 7); extraMat.i = _imp->extraMatrix->getValueAtTime(time, 8);
    *matrix = Transform::matMul(*matrix, extraMat);
}

/**
 * @brief Set the transform at the given time
 **/
void
RotoDrawableItem::setTransform(double time,
                               double tx,
                               double ty,
                               double sx,
                               double sy,
                               double centerX,
                               double centerY,
                               double rot,
                               double skewX,
                               double skewY)
{
    bool autoKeying = getContext()->isAutoKeyingEnabled();

    if (autoKeying) {
        _imp->translate->setValueAtTime(time, tx, ViewSpec::all(), 0);
        _imp->translate->setValueAtTime(time, ty, ViewSpec::all(), 1);

        _imp->scale->setValueAtTime(time, sx, ViewSpec::all(), 0);
        _imp->scale->setValueAtTime(time, sy, ViewSpec::all(), 1);

        _imp->center->setValueAtTime(time, centerX, ViewSpec::all(), 0);
        _imp->center->setValueAtTime(time, centerY, ViewSpec::all(), 1);

        _imp->rotate->setValueAtTime(time, rot, ViewSpec::all(), 0);

        _imp->skewX->setValueAtTime(time, skewX, ViewSpec::all(), 0);
        _imp->skewY->setValueAtTime(time, skewY, ViewSpec::all(), 0);
    } else {
        _imp->translate->setValue(tx, ViewSpec::all(), 0);
        _imp->translate->setValue(ty, ViewSpec::all(), 1);

        _imp->scale->setValue(sx, ViewSpec::all(), 0);
        _imp->scale->setValue(sy, ViewSpec::all(), 1);

        _imp->center->setValue(centerX, ViewSpec::all(), 0);
        _imp->center->setValue(centerY, ViewSpec::all(), 1);

        _imp->rotate->setValue(rot, ViewSpec::all(), 0);

        _imp->skewX->setValue(skewX, ViewSpec::all(), 0);
        _imp->skewY->setValue(skewY, ViewSpec::all(), 0);
    }

    onTransformSet(time);
}

void
RotoDrawableItem::setExtraMatrix(bool setKeyframe,
                                 double time,
                                 const Transform::Matrix3x3& mat)
{
    _imp->extraMatrix->beginChanges();
    if (setKeyframe) {
        _imp->extraMatrix->setValueAtTime(time, mat.a, ViewSpec::all(), 0); _imp->extraMatrix->setValueAtTime(time, mat.b, ViewSpec::all(), 1); _imp->extraMatrix->setValueAtTime(time, mat.c, ViewSpec::all(), 2);
        _imp->extraMatrix->setValueAtTime(time, mat.d, ViewSpec::all(), 3); _imp->extraMatrix->setValueAtTime(time, mat.e, ViewSpec::all(), 4); _imp->extraMatrix->setValueAtTime(time, mat.f, ViewSpec::all(), 5);
        _imp->extraMatrix->setValueAtTime(time, mat.g, ViewSpec::all(), 6); _imp->extraMatrix->setValueAtTime(time, mat.h, ViewSpec::all(), 7); _imp->extraMatrix->setValueAtTime(time, mat.i, ViewSpec::all(), 8);
    } else {
        _imp->extraMatrix->setValue(mat.a, ViewSpec::all(), 0); _imp->extraMatrix->setValue(mat.b, ViewSpec::all(), 1); _imp->extraMatrix->setValue(mat.c, ViewSpec::all(), 2);
        _imp->extraMatrix->setValue(mat.d, ViewSpec::all(), 3); _imp->extraMatrix->setValue(mat.e, ViewSpec::all(), 4); _imp->extraMatrix->setValue(mat.f, ViewSpec::all(), 5);
        _imp->extraMatrix->setValue(mat.g, ViewSpec::all(), 6); _imp->extraMatrix->setValue(mat.h, ViewSpec::all(), 7); _imp->extraMatrix->setValue(mat.i, ViewSpec::all(), 8);
    }
    _imp->extraMatrix->endChanges();
}

void
RotoDrawableItem::setTranslateKeyframe(double time,
                                       double tx,
                                       double ty)
{
    _imp->translate->beginChanges();
    _imp->translate->setValueAtTime(time, tx, ViewSpec::all(), 0);
    _imp->translate->setValueAtTime(time, ty, ViewSpec::all(), 1);
    _imp->translate->endChanges();
    onTransformSet(time);
}

void
RotoDrawableItem::resetTransformCenter()
{
    RotoCurveContextPtr context = getContext();
    double time = context->getNode()->getApp()->getTimeLine()->currentFrame();
    double centerX, centerY;
    if (!context->getDefaultTransformCenter(time, &centerX, &centerY)) {
        RectD bbox = getBoundingBox(time, true);
        centerX = (bbox.x1 + bbox.x2) / 2.;
        centerY = (bbox.y1 + bbox.y2) / 2.;
    }
    KnobDoublePtr centerKnob = _imp->center;

    centerKnob->beginChanges();

    dynamic_cast<KnobI*>( centerKnob.get() )->removeAnimation(ViewSpec::all(), 0);
    dynamic_cast<KnobI*>( centerKnob.get() )->removeAnimation(ViewSpec::all(), 1);
    centerKnob->setValues(centerX, centerY, ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
    centerKnob->endChanges();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_RotoDrawableItem.cpp"
