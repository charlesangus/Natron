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

#ifndef Engine_EngineFwd_h
#define Engine_EngineFwd_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QtGlobal>

#include <memory>
#include <list>
#include <vector>


// boost

namespace boost {
namespace serialization {
class access;
}
}

// Qt

class QByteArray;
class QChar;
class QDateTime;
class QFileInfo;
class QLocalServer;
class QLocalSocket;
class QMutex;
class QNetworkAccessManager;
class QNetworkReply;
class QNetworkRequest;
class QProcess;
class QSettings;
class QString;
template<typename T> class QList;
template<typename T> using QVector = QList<T>;
using QStringList = QList<QString>;
class QThread;
class QTimer;
class QUrl;
class QWaitCondition;
typedef std::shared_ptr<QTimer> QTimerPtr;

// cairo
typedef struct _cairo cairo_t;
typedef struct _cairo_surface cairo_surface_t;
typedef struct _cairo_pattern cairo_pattern_t;


// OpenFX

typedef struct OfxImageMemoryStruct *OfxImageMemoryHandle;
typedef struct OfxImageEffectStruct *OfxImageEffectHandle;
typedef struct OfxImageClipStruct *OfxImageClipHandle;

namespace OFX {
namespace Host {
class Plugin;
namespace Property {
class Set;
}
namespace ImageEffect {
class ImageEffectPlugin;
class Descriptor;
class ClipDescriptor;
class OverlayInteract;
class PluginCache;
typedef std::shared_ptr<PluginCache> PluginCachePtr;
}
namespace Interact {
class Descriptor;
class Instance;
}
}
}

// SequenceParsing
namespace SequenceParsing {
class SequenceFromFiles;
typedef std::shared_ptr<SequenceFromFiles> SequenceFromFilesPtr;
}

// libmv
namespace mv {
class AutoTrack;
typedef std::shared_ptr<AutoTrack> AutoTrackPtr;
}

// Natron Engine

NATRON_NAMESPACE_ENTER
class AbortableRenderInfo;
class AbortableThread;
class AbstractOfxEffectInstance;
class ActionsCache;
class AfterQuitProcessingI;
class AppInstance;
class AppTLS;
class Bezier;
class BezierCP;
class BlockingBackgroundRender;
class BufferableObject;
class CLArgs;
class CacheEntryHolder;
class CacheRetentionSignals;
class CacheSignalEmitter;
class ContextReadSource;
class CreateNodeArgs;
class Curve;
class DeepChannelBuffer;
class DeepImage;
class DeepImageCacheEntry;
class DeepImageKey;
class DeepImageParams;
class GeoDetail;
class GeoDetailCacheEntry;
class GeoDetailKey;
class GeoDetailParams;
struct GeoGroupSummary;
struct DeepSample;
class Dimension;
class DockablePanelI;
class EffectInstance;
class FileSystemItem;
class FileSystemModel;
class Format;
class FrameEntry;
class FrameFuture;
class FrameKey;
struct ViewerFrameFilter;
class FrameParams;
class FrameRenderContext;
class FramebufferConfig;
class GLRendererID;
class GPUContextPool;
class NotificationCenter;
struct NotificationAction;
class GpuContext;
class GenericAccess;
class GenericSchedulerThread;
class GenericSchedulerThreadWatcher;
class GenericThreadExecOnMainThreadArgs;
class GenericThreadStartArgs;
class GenericWatcherCallerArgs;
class GraphEditRecorder;
class Hash64;
class HostOverlayKnobs;
class HostOverlayKnobsCornerPin;
class HostOverlayKnobsPosition;
class HostOverlayKnobsRamp;
class HostOverlayKnobsTransform;
class Image;
class ImageKey;
class ImageParams;
class ImageLayerDesc;
class InverseWarpChain;
class InverseWarpMap;
class IsolatedJob;
class KeyFrame;
struct KeyTangents;
class KnobBool;
class KnobButton;
class KnobChannelSelect;
class KnobChannelSet;
struct ResolvedLayer;
struct LayerKnobSpec;
class KnobChoice;
class KnobColor;
class KnobDouble;
class KnobDriver;
class KnobFactory;
class KnobFile;
class KnobGroup;
class KnobGuiI;
class KnobHelper;
class KnobHolder;
class KnobI;
class KnobInt;
class KnobLayerSelect;
class KnobLinkGroup;
class KnobLayerCustomData;
class KnobLayers;
class KnobRowTable;
class KnobRenderVars;
class KnobCoatings;
class KnobAttributeRules;
class KnobShuffleMap;
class KnobColorWarpPins;
struct ColorWarpPinData;
struct ColorWarpPinSet;
class KnobOutputFile;
class KnobPage;
class KnobParametric;
class KnobPath;
class KnobSeparator;
class KnobSignalSlotHandler;
class KnobString;
class KnobTLSData;
class KnobTable;
class LibraryBinary;
class LogEntry;
class MemoryFile;
class Node;
class NodeCollection;
class NodeFrameRequest;
class NodeGraphI;
class NodeGroup;
class NodeGuiI;
class NodeMetadata;
class NodeRenderWatcher;
class NodeSettingsPanel;
class OSGLContext;
class OSGLContextAttacher;
class OfxClipInstance;
class OfxEffectInstance;
class OfxHost;
class OfxImage;
class OfxImageEffectInstance;
class OfxOverlayInteract;
class OfxParamOverlayInteract;
class OfxParamToKnob;
class OfxStringInstance;
class OpenGLRendererInfo;
class OpenGLViewerI;
class OutputEffectInstance;
class OutputSchedulerThreadStartArgs;
struct OverlayColor;
class OverlayDrawList;
struct OverlayDrawState;
struct OverlayImageFrame;
class OverlayImagePass;
struct OverlayImageRequest;
class OverlaySupport;
class ParallelRenderArgs;
class ParallelRenderArgsSetter;
class Plugin;
class PluginGroupNode;
class PluginMemory;
class PrecompNode;
class ProcessHandler;
class ProcessInputChannel;
class Project;
class ProjectBeingLoadedInfo;
class ProjectColorManagement;
class RectD;
class RectI;
class RenderContext;
class RenderContextReadSet;
class RenderEngine;
class RenderScale;
class RenderScheduler;
class RenderStats;
class RenderingFlagSetter;
class RotoContext;
class RotoCurveContext;
class RotoCurveInteract;
class RotoCurvePanelHook;
class RotoDrawableItem;
class RotoItem;
class RotoLayer;
class RotoPaint;
class RotoPaintInteract;
class RotoPoint;
class RotoStrokeItem;
class SampleTable;
class Settings;
class StringAnimationManager;
class TLSHolderBase;
class Texture;
class TextureRect;
class TileCacheFile;
class TimeLapse;
class TimeLine;
class TrackArgs;
class TrackMarker;
class TrackMarkerAndOptions;
class TrackerContext;
class TrackerFrameAccessor;
class TrackerNode;
class TrackerNodeInteract;
class UndoCommand;
class UpdateViewerParams;
class ViewIdx;
class ViewerArgs;
class ViewerCurrentFrameRequestSchedulerStartArgs;
class ViewerInstance;
class ViewerParallelRenderArgsSetter;
namespace Transform {
struct Matrix3x3;
typedef std::shared_ptr<Matrix3x3> Matrix3x3Ptr;
}
namespace RFV {
struct VariableDeclaration;
}

#ifdef __NATRON_WIN32__
struct OSGLContext_wgl_data;
#endif
#ifdef __NATRON_LINUX__
class OSGLContext_egl_data;
class OSGLContext_glx_data;
#endif

NATRON_PYTHON_NAMESPACE_ENTER
class App;
class AppSettings;
class BezierCurve;
class BooleanParam;
class ButtonParam;
class ChannelSelectParam;
class ChannelSetParam;
class ChoiceParam;
class ColorParam;
class Double2DParam;
class Double3DParam;
class DoubleParam;
class Effect;
class FileParam;
class Group;
class GroupParam;
class ItemBase;
class ImageLayer;
class Int2DParam;
class Int3DParam;
class IntParam;
class Layer;
class LayerSelectParam;
class OutputFileParam;
class PathParam;
class Param;
class PageParam;
class ParametricParam;
class Roto;
class SeparatorParam;
class SplineWarpCurveLink;
class SplineWarpCurves;
class StringParam;
class Track;
class Tracker;
class UserParamHolder;

NATRON_PYTHON_NAMESPACE_EXIT


typedef std::shared_ptr<AbortableRenderInfo> AbortableRenderInfoPtr;
typedef std::shared_ptr<CacheRetentionSignals> CacheRetentionSignalsPtr;
typedef std::shared_ptr<AbstractOfxEffectInstance> AbstractOfxEffectInstancePtr;
typedef std::shared_ptr<ActionsCache> ActionsCachePtr;
typedef std::shared_ptr<AppInstance> AppInstancePtr;
typedef std::shared_ptr<Bezier> BezierPtr;
typedef std::shared_ptr<BezierCP> BezierCPPtr;
typedef std::shared_ptr<BufferableObject> BufferableObjectPtr;
typedef std::shared_ptr<CacheSignalEmitter> CacheSignalEmitterPtr;
typedef std::shared_ptr<ContextReadSource> ContextReadSourcePtr;
typedef std::shared_ptr<Curve> CurvePtr;
typedef std::shared_ptr<DeepImage> DeepImagePtr;
typedef std::shared_ptr<DeepImage const> DeepImageConstPtr;
typedef std::shared_ptr<DeepImageCacheEntry> DeepImageCacheEntryPtr;
typedef std::shared_ptr<DeepImageParams> DeepImageParamsPtr;
typedef std::shared_ptr<GeoDetail> GeoDetailPtr;
typedef std::shared_ptr<const GeoDetail> GeoDetailConstPtr;
typedef std::shared_ptr<const GeoGroupSummary> GeoGroupSummaryConstPtr;
typedef std::shared_ptr<GeoDetailCacheEntry> GeoDetailCacheEntryPtr;
typedef std::shared_ptr<GeoDetailParams> GeoDetailParamsPtr;
typedef std::shared_ptr<EffectInstance> EffectInstancePtr;
typedef std::shared_ptr<FileSystemItem> FileSystemItemPtr;
typedef std::shared_ptr<FileSystemModel> FileSystemModelPtr;
typedef std::shared_ptr<FrameEntry> FrameEntryPtr;
typedef std::shared_ptr<FrameFuture> FrameFuturePtr;
typedef std::shared_ptr<FrameParams> FrameParamsPtr;
typedef std::shared_ptr<FrameRenderContext> FrameRenderContextPtr;
typedef std::shared_ptr<GenericAccess> GenericAccessPtr;
typedef std::shared_ptr<GenericThreadExecOnMainThreadArgs> GenericThreadExecOnMainThreadArgsPtr;
typedef std::shared_ptr<GenericThreadStartArgs> GenericThreadStartArgsPtr;
typedef std::shared_ptr<GenericWatcherCallerArgs> GenericWatcherCallerArgsPtr;
typedef std::shared_ptr<HostOverlayKnobs> HostOverlayKnobsPtr;
typedef std::shared_ptr<HostOverlayKnobsCornerPin> HostOverlayKnobsCornerPinPtr;
typedef std::shared_ptr<HostOverlayKnobsPosition> HostOverlayKnobsPositionPtr;
typedef std::shared_ptr<HostOverlayKnobsRamp> HostOverlayKnobsRampPtr;
typedef std::shared_ptr<HostOverlayKnobsTransform> HostOverlayKnobsTransformPtr;
typedef std::shared_ptr<Image> ImagePtr;
typedef std::shared_ptr<Image const> ImageConstPtr;
typedef std::shared_ptr<const InverseWarpChain> InverseWarpChainConstPtr;
typedef std::shared_ptr<const InverseWarpMap> InverseWarpMapConstPtr;
typedef std::shared_ptr<ImageParams> ImageParamsPtr;
typedef std::shared_ptr<ImageLayerDesc> ImageLayerDescPtr;
typedef std::shared_ptr<KnobBool> KnobBoolPtr;
typedef std::shared_ptr<KnobButton> KnobButtonPtr;
typedef std::shared_ptr<KnobChannelSelect> KnobChannelSelectPtr;
typedef std::shared_ptr<KnobChannelSet> KnobChannelSetPtr;
typedef std::shared_ptr<KnobChoice> KnobChoicePtr;
typedef std::shared_ptr<KnobColor> KnobColorPtr;
typedef std::shared_ptr<KnobDouble> KnobDoublePtr;
typedef std::shared_ptr<const KnobDriver> KnobDriverPtr;
typedef std::shared_ptr<KnobFactory> KnobFactoryPtr;
typedef std::shared_ptr<KnobFile> KnobFilePtr;
typedef std::shared_ptr<KnobGroup> KnobGroupPtr;
typedef std::shared_ptr<KnobGuiI> KnobGuiIPtr;
typedef std::shared_ptr<KnobHelper> KnobHelperPtr;
typedef std::shared_ptr<KnobHolder> KnobHolderPtr;
typedef std::shared_ptr<KnobI> KnobIPtr;
typedef std::shared_ptr<KnobInt> KnobIntPtr;
typedef std::shared_ptr<KnobLayerSelect> KnobLayerSelectPtr;
typedef std::shared_ptr<KnobLinkGroup> KnobLinkGroupPtr;
typedef std::shared_ptr<KnobLayerCustomData> KnobLayerCustomDataPtr;
typedef std::shared_ptr<KnobLayers> KnobLayersPtr;
typedef std::shared_ptr<KnobRowTable> KnobRowTablePtr;
typedef std::shared_ptr<KnobRenderVars> KnobRenderVarsPtr;
typedef std::shared_ptr<KnobCoatings> KnobCoatingsPtr;
typedef std::shared_ptr<KnobAttributeRules> KnobAttributeRulesPtr;
typedef std::shared_ptr<KnobOutputFile> KnobOutputFilePtr;
typedef std::shared_ptr<KnobPage> KnobPagePtr;
typedef std::shared_ptr<KnobParametric> KnobParametricPtr;
typedef std::shared_ptr<KnobPath> KnobPathPtr;
typedef std::shared_ptr<KnobSeparator> KnobSeparatorPtr;
typedef std::shared_ptr<KnobShuffleMap> KnobShuffleMapPtr;
typedef std::shared_ptr<KnobColorWarpPins> KnobColorWarpPinsPtr;
typedef std::shared_ptr<KnobSignalSlotHandler> KnobSignalSlotHandlerPtr;
typedef std::shared_ptr<KnobString> KnobStringPtr;
typedef std::shared_ptr<KnobTLSData> KnobTLSDataPtr;
typedef std::shared_ptr<KnobTable> KnobTablePtr;
typedef std::shared_ptr<MemoryFile> MemoryFilePtr;
typedef std::shared_ptr<Node> NodePtr;
typedef std::shared_ptr<NodeCollection> NodeCollectionPtr;
typedef std::shared_ptr<NodeFrameRequest> NodeFrameRequestPtr;
typedef std::shared_ptr<NodeGroup> NodeGroupPtr;
typedef std::shared_ptr<NodeGuiI> NodeGuiIPtr;
typedef std::shared_ptr<NodeRenderWatcher> NodeRenderWatcherPtr;
typedef std::shared_ptr<OSGLContext> OSGLContextPtr;
typedef std::shared_ptr<OSGLContextAttacher> OSGLContextAttacherPtr;
typedef std::shared_ptr<OfxEffectInstance> OfxEffectInstancePtr;
typedef std::shared_ptr<OfxParamOverlayInteract> OfxParamOverlayInteractPtr;
typedef std::shared_ptr<OutputEffectInstance> OutputEffectInstancePtr;
typedef std::shared_ptr<OutputSchedulerThreadStartArgs> OutputSchedulerThreadStartArgsPtr;
typedef std::shared_ptr<const OverlayImageFrame> OverlayImageFrameConstPtr;
typedef std::shared_ptr<OverlayImagePass> OverlayImagePassPtr;
typedef std::shared_ptr<ParallelRenderArgs> ParallelRenderArgsPtr;
typedef std::shared_ptr<ParallelRenderArgsSetter> ParallelRenderArgsSetterPtr;
typedef std::shared_ptr<PluginGroupNode> PluginGroupNodePtr;
typedef std::shared_ptr<PluginMemory> PluginMemoryPtr;
typedef std::shared_ptr<PrecompNode> PrecompNodePtr;
typedef std::shared_ptr<ProcessHandler> ProcessHandlerPtr;
typedef std::shared_ptr<Project> ProjectPtr;
typedef std::shared_ptr<ProjectColorManagement> ProjectColorManagementPtr;
typedef std::shared_ptr<const RenderContext> RenderContextPtr;
typedef std::shared_ptr<const RenderContextReadSet> RenderContextReadSetConstPtr;
typedef std::shared_ptr<const std::vector<RFV::VariableDeclaration>> RFVDeclarationsConstPtr;
typedef std::shared_ptr<RenderEngine> RenderEnginePtr;
typedef std::shared_ptr<RenderScheduler> RenderSchedulerPtr;
typedef std::shared_ptr<RenderStats> RenderStatsPtr;
typedef std::shared_ptr<RenderingFlagSetter> RenderingFlagSetterPtr;
typedef std::shared_ptr<RotoContext> RotoContextPtr;
typedef std::shared_ptr<RotoCurveContext> RotoCurveContextPtr;
typedef std::shared_ptr<RotoCurveInteract> RotoCurveInteractPtr;
typedef std::shared_ptr<RotoDrawableItem> RotoDrawableItemPtr;
typedef std::shared_ptr<RotoItem const> RotoItemConstPtr;
typedef std::shared_ptr<RotoItem> RotoItemPtr;
typedef std::shared_ptr<RotoLayer> RotoLayerPtr;
typedef std::shared_ptr<RotoPaintInteract> RotoPaintInteractPtr;
typedef std::shared_ptr<RotoStrokeItem> RotoStrokeItemPtr;
typedef std::shared_ptr<SampleTable> SampleTablePtr;
typedef std::shared_ptr<Settings> SettingsPtr;
typedef std::shared_ptr<TLSHolderBase const> TLSHolderBaseConstPtr;
typedef std::shared_ptr<Texture> GLTexturePtr;
typedef std::shared_ptr<Texture> TexturePtr;
typedef std::shared_ptr<TileCacheFile> TileCacheFilePtr;
typedef std::shared_ptr<TimeLapse> TimeLapsePtr;
typedef std::shared_ptr<TimeLine> TimeLinePtr;
typedef std::shared_ptr<TrackArgs> TrackArgsPtr;
typedef std::shared_ptr<TrackMarker> TrackMarkerPtr;
typedef std::shared_ptr<TrackMarkerAndOptions> TrackMarkerAndOptionsPtr;
typedef std::shared_ptr<TrackerContext> TrackerContextPtr;
typedef std::shared_ptr<TrackerFrameAccessor> TrackerFrameAccessorPtr;
typedef std::shared_ptr<TrackerNode> TrackerNodePtr;
typedef std::shared_ptr<TrackerNodeInteract> TrackerNodeInteractPtr;
typedef std::shared_ptr<UndoCommand> UndoCommandPtr;
typedef std::shared_ptr<UpdateViewerParams> UpdateViewerParamsPtr;
typedef std::shared_ptr<ViewerArgs> ViewerArgsPtr;
typedef std::shared_ptr<ViewerCurrentFrameRequestSchedulerStartArgs> ViewerCurrentFrameRequestSchedulerStartArgsPtr;
typedef std::shared_ptr<ViewerInstance> ViewerInstancePtr;
typedef std::shared_ptr<ViewerParallelRenderArgsSetter> ViewerParallelRenderArgsSetterPtr;
typedef std::weak_ptr<AbortableRenderInfo> AbortableRenderInfoWPtr;
typedef std::weak_ptr<AppInstance> AppInstanceWPtr;
typedef std::weak_ptr<Bezier> BezierWPtr;
typedef std::weak_ptr<Curve> CurveWPtr;
typedef std::weak_ptr<DeepImage> DeepImageWPtr;
typedef std::weak_ptr<EffectInstance> EffectInstanceWPtr;
typedef std::weak_ptr<FileSystemItem> FileSystemItemWPtr;
typedef std::weak_ptr<FileSystemModel> FileSystemModelWPtr;
typedef std::weak_ptr<Image> ImageWPtr;
typedef std::weak_ptr<KnobBool> KnobBoolWPtr;
typedef std::weak_ptr<KnobButton> KnobButtonWPtr;
typedef std::weak_ptr<KnobChannelSelect> KnobChannelSelectWPtr;
typedef std::weak_ptr<KnobChannelSet> KnobChannelSetWPtr;
typedef std::weak_ptr<KnobChoice> KnobChoiceWPtr;
typedef std::weak_ptr<KnobColor> KnobColorWPtr;
typedef std::weak_ptr<KnobDouble> KnobDoubleWPtr;
typedef std::weak_ptr<KnobFile> KnobFileWPtr;
typedef std::weak_ptr<KnobGroup> KnobGroupWPtr;
typedef std::weak_ptr<KnobGuiI> KnobGuiIWPtr;
typedef std::weak_ptr<KnobHolder> KnobHolderWPtr;
typedef std::weak_ptr<KnobI const> KnobIConstWPtr;
typedef std::weak_ptr<KnobI> KnobIWPtr;
typedef std::weak_ptr<KnobInt> KnobIntWPtr;
typedef std::weak_ptr<KnobLayerSelect> KnobLayerSelectWPtr;
typedef std::weak_ptr<KnobLayerCustomData> KnobLayerCustomDataWPtr;
typedef std::weak_ptr<KnobLayers> KnobLayersWPtr;
typedef std::weak_ptr<KnobRowTable> KnobRowTableWPtr;
typedef std::weak_ptr<KnobRenderVars> KnobRenderVarsWPtr;
typedef std::weak_ptr<KnobCoatings> KnobCoatingsWPtr;
typedef std::weak_ptr<KnobAttributeRules> KnobAttributeRulesWPtr;
typedef std::weak_ptr<KnobOutputFile> KnobOutputFileWPtr;
typedef std::weak_ptr<KnobPage> KnobPageWPtr;
typedef std::weak_ptr<KnobParametric> KnobParametricWPtr;
typedef std::weak_ptr<KnobPath> KnobPathWPtr;
typedef std::weak_ptr<KnobSeparator> KnobSeparatorWPtr;
typedef std::weak_ptr<KnobString> KnobStringWPtr;
typedef std::weak_ptr<KnobShuffleMap> KnobShuffleMapWPtr;
typedef std::weak_ptr<KnobColorWarpPins> KnobColorWarpPinsWPtr;
typedef std::weak_ptr<KnobTable> KnobTableWPtr;
typedef std::weak_ptr<Node> NodeWPtr;
typedef std::weak_ptr<NodeCollection> NodeCollectionWPtr;
typedef std::weak_ptr<NodeGuiI> NodeGuiIWPtr;
typedef std::weak_ptr<OSGLContext> OSGLContextWPtr;
typedef std::weak_ptr<OSGLContextAttacher> OSGLContextAttacherWPtr;
typedef std::weak_ptr<OfxEffectInstance> OfxEffectInstanceWPtr;
typedef std::weak_ptr<OfxParamOverlayInteract> OfxParamOverlayInteractWPtr;
typedef std::weak_ptr<OutputEffectInstance> OutputEffectInstanceWPtr;
typedef std::weak_ptr<OutputSchedulerThreadStartArgs> OutputSchedulerThreadStartArgsWPtr;
typedef std::weak_ptr<Plugin> PluginWPtr;
typedef std::weak_ptr<PluginGroupNode> PluginGroupNodeWPtr;
typedef std::weak_ptr<PluginMemory> PluginMemoryWPtr;
typedef std::weak_ptr<PrecompNode> PrecompNodeWPtr;
typedef std::weak_ptr<Project> ProjectWPtr;
typedef std::weak_ptr<RenderEngine> RenderEngineWPtr;
typedef std::weak_ptr<RotoContext> RotoContextWPtr;
typedef std::weak_ptr<RotoCurveContext> RotoCurveContextWPtr;
typedef std::weak_ptr<RotoCurveInteract> RotoCurveInteractWPtr;
typedef std::weak_ptr<RotoDrawableItem> RotoDrawableItemWPtr;
typedef std::weak_ptr<RotoLayer> RotoLayerWPtr;
typedef std::weak_ptr<RotoPaint> RotoPaintWPtr;
typedef std::weak_ptr<RotoPaintInteract> RotoPaintInteractWPtr;
typedef std::weak_ptr<RotoStrokeItem> RotoStrokeItemWPtr;
typedef std::weak_ptr<TLSHolderBase const> TLSHolderBaseConstWPtr;
typedef std::weak_ptr<TileCacheFile> TileCacheFileWPtr;
typedef std::weak_ptr<TimeLine> TimeLineWPtr;
typedef std::weak_ptr<TrackMarker> TrackMarkerWPtr;
typedef std::weak_ptr<TrackerContext> TrackerContextWPtr;
typedef std::weak_ptr<ViewerInstance> ViewerInstanceWPtr;
typedef std::list<ImagePtr> ImageList;
typedef std::list<NodePtr> NodesList;
typedef std::list<NodeWPtr> NodesWList;
typedef std::vector<KnobIPtr> KnobsVec;

NATRON_NAMESPACE_EXIT

#endif // Engine_EngineFwd_h
