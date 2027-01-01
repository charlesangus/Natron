# ***** BEGIN LICENSE BLOCK *****
# This file is part of Natron <https://natrongithub.github.io/>,
# (C) 2018-2023 The Natron developers
# (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
#
# Natron is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# Natron is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
# ***** END LICENSE BLOCK *****

# Where the test-only OFX bundles are built; the test mains append it to OFX_PLUGIN_PATH.
set(NATRON_TEST_OFX_PLUGIN_DIR ${CMAKE_BINARY_DIR}/Tests/TestPlugins)

set(Tests_HEADERS Ai/AiModelTestEffect.h BaseTest.h CacheMemoryPressureGuard.h CacheStress.h CacheStressTestEffect.h ContextTestEffects.h ContinuationTestEffects.h CountingTestEffect.h CurveHostTestEffect.h DataKindTestEffect.h DeepRenderTestEffect.h FlatExrReader.h ImageFileTestUtils.h Flow/FlowTestPlate.h GeoDetailSame.h GeoRenderTestEffect.h GroupConnectorTestEffect.h IdentityHopTestEffect.h InputChangedFetchTestEffect.h MultiplanarTestEffect.h Native/EdgePushReference.h Native/KeyerMatteReference.h Native/NativeBlurRange.h Native/NativeGolden.h Native/NativeGpuParity.h Native/NativeTimeNodesTest.h Native/PyroMicrosolverTestSupport.h NativeMetadataTestEffect.h NativeParity.h PerProcessUserDirs.h RenderBothWays.h SceneTestEffect.h TestWatchdog.h SplineWarpHostTestEffect.h Native/SplineWarpTestCurves.h SubPixelRoITestEffect.h TestOfxPluginPath.h TwoPlaneTestEffect.h ViewerInstanceTestAccess.h WarpChainTestEffects.h)
list(APPEND Tests_HEADERS DeepColorOpTestEffect.h)
list(APPEND Tests_HEADERS DeepMatteOpTestEffect.h)
list(APPEND Tests_HEADERS DeepColorNodesTestSupport.h)
list(APPEND Tests_HEADERS DeepTestSamples.h)
list(APPEND Tests_HEADERS IccTestProfiles.h)
set(Tests_SOURCES
    google-test/src/gtest-all.cc
    google-mock/src/gmock-all.cc
    AddLayers_Test.cpp
    AddLayersRender_Test.cpp
    BaseTest.cpp
    ImageFileTestUtils.cpp
    CacheDiskTier_Test.cpp
    CacheDiskTierProcess_Test.cpp
    CacheHostTier_Test.cpp
    CacheRetention_Test.cpp
    MallocDefaults_Test.cpp
    CacheStress.cpp
    CacheStress_Test.cpp
    CacheStressConcurrent_Test.cpp
    CacheStressSelf_Test.cpp
    AbortableRenderInfo_Test.cpp
    AssetGalleryScan_Test.cpp
    AssetGallerySettings_Test.cpp
    AssetGallerySidecar_Test.cpp
    BlockingRenderIdle_Test.cpp
    CardProject25D_Test.cpp
    ChannelSetRender_Test.cpp
    CLArgs_Test.cpp
    ColorViews_Test.cpp
    ColorViewsRender_Test.cpp
    ColorWheelMath_Test.cpp
    IccTestProfiles.cpp
    IccTestProfiles_Test.cpp
    IccProfile_Test.cpp
    IccTransform_Test.cpp
    IccCube_Test.cpp
    IccBakeService_Test.cpp
    IccColourSpaceMatch_Test.cpp
    OutputRecipe_Test.cpp
    OutputRecipeStore_Test.cpp
    ContentHasher_Test.cpp
    Curve_Test.cpp
    CurveHost_Test.cpp
    DataKind_Test.cpp
    DataKindGroup_Test.cpp
    GroupDirectRender_Test.cpp
    GroupInputOrder_Test.cpp
    DataKindProjectLoad_Test.cpp
    ExecutionKnob_Test.cpp
    DeepBlur_Test.cpp
    DeepChainRender_Test.cpp
    DeepChannelNodes_Test.cpp
    DeepChannelMerge_Test.cpp
    DeepColorNodes_Test.cpp
    DeepExpressionEvaluator_Test.cpp
    DeepCompaction_Test.cpp
    DeepFlatten_Test.cpp
    DeepHueMatrixLookup_Test.cpp
    DeepHoldoutOutputs_Test.cpp
    DeepImage_Test.cpp
    DeepImageCache_Test.cpp
    DeepInfo_Test.cpp
    DeepLayers_Test.cpp
    DeepMattesAndNoise_Test.cpp
    DeepNodes_Test.cpp
    DeepPipeline_Test.cpp
    DeepPixelOps_Test.cpp
    DeepReadWrite_Test.cpp
    DeepRenderPipeline_Test.cpp
    DeepSample_Test.cpp
    DeepTransform_Test.cpp
    DeepWorldSampleTools_Test.cpp
    DefaultChannelSet_Test.cpp
    ExpressionFrameVarying_Test.cpp
    FileSystemModel_Test.cpp
    FrameGraphBuild_Test.cpp
    FrameRenderContext_Test.cpp
    FrameStoreHandoff_Test.cpp
    GeneratorLayer_Test.cpp
    GeoAttribCreate_Test.cpp
    GeoAttribDelete_Test.cpp
    GeoAttribPromote_Test.cpp
    GeoAttribRamp_Test.cpp
    GeoAttribOps_Test.cpp
    GeoAttribTransfer_Test.cpp
    GeoAttribute_Test.cpp
    GeoBVH_Test.cpp
    GeoBend_Test.cpp
    GeoBezier_Test.cpp
    GeoBench_Test.cpp
    GeoClean_Test.cpp
    GeoBoolean_Test.cpp
    GeoConvert_Test.cpp
    GeoCopyToPoints_Test.cpp
    GeoDetail_Test.cpp
    GeoDetailCache_Test.cpp
    GeoHalfEdge_Test.cpp
    GeoDict_Test.cpp
    GeoDictOps_Test.cpp
    GeoDeformCapture_Test.cpp
    GeoDelete_Test.cpp
    GeoDisplace_Test.cpp
    GeoDivide_Test.cpp
    GeoFileFormat_Test.cpp
    GeoFileCache_Test.cpp
    GeoFile_Test.cpp
    GeoEdit_Test.cpp
    GeoFuse_Test.cpp
    GeoGroup_Test.cpp
    GeoGroupOps_Test.cpp
    GeoGroupSummary_Test.cpp
    GeoImportOBJ_Test.cpp
    GeoIndexMap_Test.cpp
    GeoKernelRunner_Test.cpp
    GeoKernelTopology_Test.cpp
    GeoMeasure_Test.cpp
    GeoMerge_Test.cpp
    GeoMeshArrangement_Test.cpp
    GeoNormals_Test.cpp
    GeoOpUtils_Test.cpp
    GeoPacked_Test.cpp
    GeoPinSolve_Test.cpp
    GeoPin_Test.cpp
    GeoPolyBevel_Test.cpp
    GeoPolyReduce_Test.cpp
    GeoRemesh_Test.cpp
    GeoPolyExtrude_Test.cpp
    GeoPrimitive_Test.cpp
    GeoPython_Test.cpp
    GeoRay_Test.cpp
    GeoRender_Test.cpp
    GeoResample_Test.cpp
    GeoScatter_Test.cpp
    GeoSmooth_Test.cpp
    GeoSpreadsheet_Test.cpp
    GeoSubdivide_Test.cpp
    GeoDisplayFlags_Test.cpp
    GeoTrail_Test.cpp
    GeoTrailGraph_Test.cpp
    GeoTimeBlend_Test.cpp
    GeoSweep_Test.cpp
    GeoTransform_Test.cpp
    GeoTriangulate_Test.cpp
    GeoUVEditOps_Test.cpp
    GeoUVEdit_Test.cpp
    GeoUVFlatten_Test.cpp
    GeoUVFlattenSolver_Test.cpp
    GeoUVIslands_Test.cpp
    GeoUVLayout_Test.cpp
    GeoUVPack_Test.cpp
    GeoUVProject_Test.cpp
    GeoUVView_Test.cpp
    GeoVDB_Test.cpp
    GeoVDBConvert_Test.cpp
    VDBConvert_Test.cpp
    VDBFrom_Test.cpp
    VDBRead_Test.cpp
    VDBRename_Test.cpp
    VDBSdfOps_Test.cpp
    VDBWrite_Test.cpp
    GeoVDBDisplayMesh_Test.cpp
    GeoKernelParams_Test.cpp
    GeoKernel_Test.cpp
    VolumeKernel_Test.cpp
    GLScheduler_Test.cpp
    KnobChangeGLContext_Test.cpp
    EditModeKind_Test.cpp
    EditModeStroke_Test.cpp
    EditModeRuler_Test.cpp
    GpuContext_Test.cpp
    GpuMemberTiming_Test.cpp
    GpuPlacement_Test.cpp
    GpuRegionFallback_Test.cpp
    GpuRegionRaster_Test.cpp
    GpuResidency_Test.cpp
    GpuWeight_Test.cpp
    GraphScaling_Test.cpp
    GraphScalingConnect_Test.cpp
    GraphScalingExpressionDeps_Test.cpp
    GraphScalingGuiEdits_Test.cpp
    GraphScalingNaming_Test.cpp
    GraphScalingTLS_Test.cpp
    Hash64_Test.cpp
    HashInvariants_Test.cpp
    HashPluginSweep_Test.cpp
    IdentityHop_Test.cpp
    Image_Test.cpp
    KernelCatalogue_Test.cpp
    KernelGpuCodegen_Test.cpp
    KernelParser_Test.cpp
    KnobChannelSet_Test.cpp
    KnobFile_Test.cpp
    KnobValueRole_Test.cpp
    KnobLayerSelect_Test.cpp
    KnobShuffleMap_Test.cpp
    KnobContentHash_Test.cpp
    KnobDriver_Test.cpp
    KnobValueOverride_Test.cpp
    KnobExpressionCache_Test.cpp
    KnobExpressionCall_Test.cpp
    KnobExpressionSiblings_Test.cpp
    KnobLinkGroup_Test.cpp
    KnobNoOpWrite_Test.cpp
    KnobSetValueAtTime_Test.cpp
    KnobQueuedValueChange_Test.cpp
    LazyHash_Test.cpp
    LinkedNode_Test.cpp
    NodeAutoConnect_Test.cpp
    NodeContentHash_Test.cpp
    NodeDestroyWatcher_Test.cpp
    NodeConvert_Test.cpp
    NodeLabel_Test.cpp
    NodeId_Test.cpp
    GraphOpApply_Test.cpp
    ProjectMerge_Test.cpp
    LiveSessionConvergence_Test.cpp
    LiveSessionProject_Test.cpp
    LiveSessionPresence_Test.cpp
    LiveSessionPersonalViewer_Test.cpp
    GraphEditRecorder_Test.cpp
    GraphEditReplay_Test.cpp
    GenericSchedulerAbortWait_Test.cpp
    FileStamp_Test.cpp
    RotoContentHash_Test.cpp
    RotoSelectionProxy_Test.cpp
    PyRotoCreate_Test.cpp
    CurveTrackLink_Test.cpp
    VectorSampler_Test.cpp
    VectorFollow_Test.cpp
    VectorFollowModels_Test.cpp
    VectorFollowBake_Test.cpp
    VectorFollowLayer_Test.cpp
    VectorFollowReduce_Test.cpp
    SplineWarpFollowVectors_Test.cpp
    CurveClipboard_Test.cpp
    BezierEditScaling_Test.cpp
    BezierGuiCopyEquivalence_Test.cpp
    BezierIncrementalCopy_Test.cpp
    BezierSmooth_Test.cpp
    BezierPointOverride_Test.cpp
    RippleEditModes_Test.cpp
    RotoUndoGesture_Test.cpp
    RotoDragUndo_Test.cpp
    RotoCurvesOverlayCache_Test.cpp
    RotoOverlayDrawSpeed_Test.cpp
    RotoHoverHitTest_Test.cpp
    RotoInsertPointDrag_Test.cpp
    RotoOverlayHomography_Test.cpp
    RotoDragRenderThrottle_Test.cpp
    RotoKeyDuringRender_Test.cpp
    RotoRenderProfile_Test.cpp
    RotoMaskCache_Test.cpp
    RotoPaintDirectComposite_Test.cpp
    RotoStrokeBands_Test.cpp
    RotoPaintExtraBgRoD_Test.cpp
    RotoStrokeDabs_Test.cpp
    StrokeRenderCoalescer_Test.cpp
    Knob_Test.cpp
    LayerKnobsRender_Test.cpp
    LayerKnobs_Test.cpp
    LayerRegistry_Test.cpp
    Lut_Test.cpp
    MemoryInfo_Test.cpp
    Metadata_Test.cpp
    NativeParity.cpp
    Native/ColorWarpCompare.cpp
    Native/NativeGolden.cpp
    Native/NativeGpuParity.cpp
    Gpu/RawRegionGpu_Test.cpp
    Gpu/CacheStressGpu_Test.cpp
    Gpu/CacheDeviceTier_Test.cpp
    Gpu/RawAmazeGpu_Test.cpp
    Gpu/GpuFlowPyramid_Test.cpp
    Gpu/GpuDisFlow_Test.cpp
    Gpu/GpuTvL1Flow_Test.cpp
    Gpu/GpuFlowConfidence_Test.cpp
    Gpu/GpuSplitWork_Test.cpp
    Gpu/SparseTileFieldGpu_Test.cpp
    Gpu/PyroAdvectGpu_Test.cpp
    Gpu/PyroPressureGpu_Test.cpp
    Gpu/PyroProjectGpu_Test.cpp
    Gpu/GeoKernelGpu_Test.cpp
    Ai/AiSettings_Test.cpp
    PhotoMetadata_Test.cpp
    PhotoCatalog_Test.cpp
    PhotoExport_Test.cpp
    PhotoFilter_Test.cpp
    PhotoTakes_Test.cpp
    PhotoTemplates_Test.cpp
    PhotoThumbnailRenderer_Test.cpp
    PhotoThumbnailMeasure_Test.cpp
    Ai/InferenceSession_Test.cpp
    Ai/NcnnBackend_Test.cpp
    Ai/OpenVinoBackend_Test.cpp
    Ai/TiledInference_Test.cpp
    Ai/ModelRegistry_Test.cpp
    Ai/ModelDownloader_Test.cpp
    Ai/ModelKnob_Test.cpp
    Ai/Segmentation_Test.cpp
    Ai/MaskTrace_Test.cpp
    Ai/OpticalFlow_Test.cpp
    NodeCategory_Test.cpp
    NodePresetApply_Test.cpp
    TabMenuSettings_Test.cpp
    SettingsColorTrackball_Test.cpp
    NodeColorSampler_Test.cpp
    OSGLContext_Test.cpp
    PersistentMessage_Test.cpp
    PlaybackTimer_Test.cpp
    PluginIdentity_Test.cpp
    ImagePasteBands_Test.cpp
    PoolParallelFor_Test.cpp
    PoolQueueWait_Test.cpp
    PoolSharing_Test.cpp
    FpTrapGuard_Test.cpp
    PremultAbsence_Test.cpp
    ProjectColorManagement_Test.cpp
    ProjectReservedNames_Test.cpp
    ProjectResetListeners_Test.cpp
    QueuedInputEdit_Test.cpp
    ViewerDisplayTransform_Test.cpp
    ViewerProcess_Test.cpp
    ViewerKnobs_Test.cpp
    ViewerMarkerCategories_Test.cpp
    ViewerVisualisers_Test.cpp
    ViewerScheduler_Test.cpp
    ViewerStaleState_Test.cpp
    RefiningOutputCache_Test.cpp
    ProjectOCIODefaults_Test.cpp
    ProjectOCIOPlugins_Test.cpp
    ProjectOCIO_Test.cpp
    ProjectSerialization_Test.cpp
    ProjectUserParamsPython_Test.cpp
    Serialization/ProjectEquivalence.cpp
    PyKeyTangents_Test.cpp
    PyVectorFollow_Test.cpp
    PyContainerGroup_Test.cpp
    PyLinks_Test.cpp
    PyStaleHandles_Test.cpp
    PyPlugExport_Test.cpp
    PyPlugInstantiate_Test.cpp
    PySetExpressionEvaluates_Test.cpp
    PythonUndo_Test.cpp
    RFV_Test.cpp
    RFVExpression_Test.cpp
    RFVMetadata_Test.cpp
    RFVPatternMatch_Test.cpp
    RFVPython_Test.cpp
    RFVRead_Test.cpp
    RFVRender_Test.cpp
    RFVSetNode_Test.cpp
    RFVSwitch_Test.cpp
    ReadFormat_Test.cpp
    RemoveLayers_Test.cpp
    RemoveLayersRender_Test.cpp
    RenderBothWays.cpp
    RenderBothWaysSelf_Test.cpp
    RenderContext_Test.cpp
    RenderContextMetadata_Test.cpp
    RenderContextUdim_Test.cpp
    RenderContextRequest_Test.cpp
    ModalDialogSites_Test.cpp
    NotificationCenter_Test.cpp
    RenderContinuation_Test.cpp
    RenderIsolation_Test.cpp
    RenderProfile_Test.cpp
    RenderRange_Test.cpp
    RenderScheduler_Test.cpp
    RenderSchedulerAbort_Test.cpp
    RenderSchedulerConcurrent_Test.cpp
    RequestPassPixelRoI_Test.cpp
    RotoFeatherBanding_Test.cpp
    RotoFeatherDrag_Test.cpp
    RenderOutput_Test.cpp
    RotoLayer_Test.cpp
    SchedulerAbortLatency_Test.cpp
    SchedulerEquivalence_Test.cpp
    SchedulerWriters_Test.cpp
    SecondBackgroundApp_Test.cpp
    Shuffle_Test.cpp
    ShufflePluginList_Test.cpp
    ShuffleRender_Test.cpp
    TimeRouteKinds_Test.cpp
    TimeVaryingLayers_Test.cpp
    TrackerLayer_Test.cpp
    Tracker_Test.cpp
    OnTheFlyPlanes_Test.cpp
    TwoPlaneRender_Test.cpp
    TypedPassthrough_Test.cpp
    UdimTileVersion_Test.cpp
    UserKnobEdit_Test.cpp
    ViewerUiContextLoss_Test.cpp
    WeightedInterpolation_Test.cpp
    WriteAllLayers_Test.cpp
    ImageConvert_Test.cpp
    ImageKeyServing_Test.cpp
    ImageMetadata_Test.cpp
    NativeKnobRepeat_Test.cpp
    NativeMetadata_Test.cpp
    NativeMetadataPolicy_Test.cpp
    PerFrameMetadata_Test.cpp
    OfxClipPreferencesThread_Test.cpp
    OfxPerFrameMetadata_Test.cpp
    OfxMetadataBridge_Test.cpp
    OfxTestPlugin_Test.cpp
    OverlayDrawList_Test.cpp
    OverlayImage_Test.cpp
    OverlayPath_Test.cpp
    OverlayPointMap_Test.cpp
    OverlayWarpBench_Test.cpp
    WarpChainConcat_Test.cpp
    WarpChainGpuPlacement_Test.cpp
    TestExitReport.cpp
    wmain.cpp
)
# Per-node native tests are picked up without editing this list; CONFIGURE_DEPENDS re-globs on
# every build, so a newly added file is compiled without re-running cmake by hand.
file(GLOB Tests_NATIVE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Native/*_Test.cpp)
list(APPEND Tests_SOURCES ${Tests_NATIVE_SOURCES})
# Same CONFIGURE_DEPENDS auto-pickup for the serialization-boundary tests.
file(GLOB Tests_SERIALIZATION_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Serialization/*_Test.cpp)
list(APPEND Tests_SOURCES ${Tests_SERIALIZATION_SOURCES})
# Same CONFIGURE_DEPENDS auto-pickup for the engine core tests.
file(GLOB Tests_ENGINE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Engine/*_Test.cpp)
list(APPEND Tests_SOURCES ${Tests_ENGINE_SOURCES})
# Same CONFIGURE_DEPENDS auto-pickup for the port network tests.
file(GLOB Tests_NETWORK_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Network/*_Test.cpp)
list(APPEND Tests_SOURCES ${Tests_NETWORK_SOURCES})
# Same CONFIGURE_DEPENDS auto-pickup for the optical-flow library tests.
file(GLOB Tests_FLOW_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Flow/*_Test.cpp)
list(APPEND Tests_SOURCES ${Tests_FLOW_SOURCES})
# Same CONFIGURE_DEPENDS auto-pickup for the scene (USD) transport tests.
file(GLOB Tests_SCENE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Scene/*_Test.cpp)
# Authors the layers of SceneTestEffect.h's stubs, which wmain.cpp registers.
list(APPEND Tests_SCENE_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/Scene/SceneTestAuthoring.cpp)
list(APPEND Tests_SCENE_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/Scene/MtlxParity.cpp)
list(APPEND Tests_SOURCES ${Tests_SCENE_SOURCES})
# They include OpenUSD's headers, which need the full Python API (see Engine/CMakeLists.txt).
set_source_files_properties(${Tests_SCENE_SOURCES} PROPERTIES COMPILE_OPTIONS -UPy_LIMITED_API)
# Same CONFIGURE_DEPENDS auto-pickup for the DCTL reference programs, helpers included.
file(GLOB Tests_DCTL_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Dctl/*.cpp)
list(APPEND Tests_SOURCES ${Tests_DCTL_SOURCES})
# The references are the bit-exact oracle for the native and GPU ports, so no FMA contraction
# or fast-math may reorder their float maths. Vendored DCTL mixes `;`-terminated and bare
# param macros, leaves transform() arguments and spare gamut tables unused and reads
# uninitialised locals in branches whose result it discards.
set_source_files_properties(${Tests_DCTL_SOURCES}
                            PROPERTIES COMPILE_OPTIONS
                            "-ffp-contract=off;-fno-fast-math;-Wno-extra-semi;-Wno-unused-parameter;-Wno-unused-variable;-Wno-unused-but-set-variable;$<$<CXX_COMPILER_ID:GNU>:-Wno-maybe-uninitialized>")
add_executable(Tests ${Tests_HEADERS} ${Tests_SOURCES})
add_dependencies(Tests NatronRenderer)
target_link_libraries(Tests
    PRIVATE
        NatronEngine
        LCMS2::LCMS2
        Qt::Core
        Qt::Concurrent
        Qt::Network
        Python3::Python
        openMVG
        rawspeed::rawspeed
        lensfun::lensfun
        Exiv2::exiv2lib
        SQLite::SQLite3
        Qt::Gui
        # The scene tests inspect payloads through USD directly; NatronEngine links it privately.
        ${NATRON_USD_ENGINE_LIBRARIES}
        # Scene/StormVolumeDefaultMaterial_Test.cpp writes the .vdb files it reads.
        OpenVDB::openvdb
        # Its half-float grids need Imath, which the OpenVDB stand-in target does not carry.
        Imath::Imath
)
# Scene/MtlxParity.cpp renders MaterialX's own GLSL as the reference the render backends are held
# to. MaterialX's own config names its targets <Lib>, a Conan build materialx::<Lib>.
foreach(_natron_mtlx_lib MaterialXRenderGlsl MaterialXGenGlsl MaterialXRender MaterialXGenShader MaterialXFormat MaterialXCore)
    if(TARGET materialx::${_natron_mtlx_lib})
        target_link_libraries(Tests PRIVATE materialx::${_natron_mtlx_lib})
    elseif(TARGET ${_natron_mtlx_lib})
        target_link_libraries(Tests PRIVATE ${_natron_mtlx_lib})
    else()
        message(FATAL_ERROR "MaterialX target ${_natron_mtlx_lib} not found; Tests/Scene/MtlxParity.cpp needs it.")
    endif()
endforeach()
unset(_natron_mtlx_lib)
# MtlxParity.cpp probes the X display itself, since MaterialX exits the process without one.
target_link_libraries(Tests PRIVATE ${X11_LIBRARIES})
natron_link_embedded_python(Tests)
# TestExitReport.cpp replaces these for the libraries too.
target_link_options(Tests PRIVATE "LINKER:--export-dynamic-symbol=_exit,--export-dynamic-symbol=_Exit")
if(NATRON_GPU)
    include(${CMAKE_SOURCE_DIR}/cmake/FetchSlang.cmake)
    include(${CMAKE_SOURCE_DIR}/cmake/SlangKernels.cmake)
    # StagedImageEffectGpu_Test registers this at run time as its test node's GPU kernel. GpuTests
    # already owns a target named pixelwrap_scale.
    slang_add_kernel(staged_test_pixelwrap_scale ${CMAKE_SOURCE_DIR}/Engine/Gpu/Kernels/pixelwrap.slang ENTRY pixelwrap_scale)
    target_link_libraries(Tests PRIVATE staged_test_pixelwrap_scale)
    # StagedImageEffectGpu_Test registers this as its alpha-carrying Composite test node's kernel.
    slang_add_kernel(staged_test_compositealpha_xor ${CMAKE_SOURCE_DIR}/Engine/Gpu/Kernels/compositealpha.slang ENTRY compositealpha_xor)
    target_link_libraries(Tests PRIVATE staged_test_compositealpha_xor)
    # Gpu/RawRegionGpu_Test registers this at run time to read a raw layout back from the device.
    slang_add_kernel(raw_test_layout_probe ${CMAKE_SOURCE_DIR}/Engine/Gpu/Kernels/rawprepare.slang ENTRY rawlayout_probe)
    target_link_libraries(Tests PRIVATE raw_test_layout_probe)
    # Native/NativeRawDemosaicXTransGpu_Test registers this at run time as the serial walk the GPU
    # Markesteijn green minima and maxima are held to.
    slang_add_kernel(raw_test_markesteijn_minmax_serial ${CMAKE_SOURCE_DIR}/Engine/Gpu/Kernels/demosaic_markesteijn.slang ENTRY markesteijn_minmax_serial)
    target_link_libraries(Tests PRIVATE raw_test_markesteijn_minmax_serial)
    # Native/PyroMicrosolverStep_Test registers this at run time as its test microsolvers' kernel.
    # -fp-mode precise keeps slangc from contracting a * b + c, which the C++ twin never fuses.
    slang_add_kernel(pyro_microsolver_test_add ${CMAKE_CURRENT_SOURCE_DIR}/Gpu/kernels/pyro_microsolver_test.slang ENTRY pyro_microsolver_test_add FLAGS -fp-mode precise)
    target_link_libraries(Tests PRIVATE pyro_microsolver_test_add)
endif()
# Compiler, build type and the flags that set optimisation and FMA contraction, so fast
# (Release at -O1), release (RelWithDebInfo) and debug builds stamp distinct goldens.
string(TOUPPER "${CMAKE_BUILD_TYPE}" NATRON_GOLDEN_BUILD_TYPE_UPPER)
string(STRIP "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${NATRON_GOLDEN_BUILD_TYPE_UPPER}}" NATRON_GOLDEN_FLAGS)
string(REGEX REPLACE "[^A-Za-z0-9.+=-]+" "_" NATRON_GOLDEN_FLAGS "${NATRON_GOLDEN_FLAGS}")
set(NATRON_GOLDEN_CONFIG "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_BUILD_TYPE}-${NATRON_GOLDEN_FLAGS}")
# What fetch-assets.sh pins, against what the installed lensfun was built from: stale assets fail.
set(NATRON_ASSET_PINS_FILE "${CMAKE_SOURCE_DIR}/tools/ci/local/deps/pins-assets.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NATRON_ASSET_PINS_FILE}")
file(READ "${NATRON_ASSET_PINS_FILE}" NATRON_ASSET_PINS_JSON)
string(JSON NATRON_ASSET_PINS_COUNT LENGTH "${NATRON_ASSET_PINS_JSON}")
math(EXPR NATRON_ASSET_PINS_LAST "${NATRON_ASSET_PINS_COUNT} - 1")
set(NATRON_TESTS_LENSFUN_PIN "")
foreach(pin_index RANGE ${NATRON_ASSET_PINS_LAST})
    string(JSON pin_name GET "${NATRON_ASSET_PINS_JSON}" ${pin_index} name)
    if(pin_name STREQUAL "lensfun")
        string(JSON NATRON_TESTS_LENSFUN_PIN GET "${NATRON_ASSET_PINS_JSON}" ${pin_index} commit)
    endif()
endforeach()
if(NOT NATRON_TESTS_LENSFUN_PIN)
    message(FATAL_ERROR "no lensfun pin in ${NATRON_ASSET_PINS_FILE}")
endif()
target_compile_definitions(Tests
    PRIVATE
        NATRON_GOLDEN_CONFIG="${NATRON_GOLDEN_CONFIG}"
        NATRON_TESTS_LENSFUN_PIN="${NATRON_TESTS_LENSFUN_PIN}"
        NATRON_TESTS_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        NATRON_TESTS_PYPLUGS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../Gui/Resources/PyPlugs"
        NATRON_TESTS_ENGINE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../Engine"
        NATRON_TESTS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/.."
        NATRON_TESTS_PYTHON_DIR="${CMAKE_CURRENT_SOURCE_DIR}/python"
        NATRON_TESTS_CIMG_HEADER="${CMAKE_CURRENT_SOURCE_DIR}/../build/assets/CImg/CImg.h"
        NATRON_TEST_OFX_PLUGIN_DIR="${NATRON_TEST_OFX_PLUGIN_DIR}"
        NATRON_TESTS_NATRON_MERGE="$<TARGET_FILE:natron-merge>"
)
add_dependencies(Tests natron-merge)
# The Engine binary directory holds the aggregates Engine/CMakeLists.txt generates, such as
# NativeRegistryAll.inc, which NativePluginList_Test expands itself.
target_include_directories(Tests
    PRIVATE
        .
        ..
        $<TARGET_PROPERTY:NatronEngine,BINARY_DIR>
        ../libs/SequenceParsing
        ../libs/xxhash
        google-test/include
        google-test
        google-mock/include
        google-mock
)
# Widget tests live in their own binary: they need a QApplication, and the Tests
# binary's AppManager already owns a QCoreApplication that a QApplication cannot
# be created next to. guimain.cpp builds the QApplication on the offscreen
# platform, so the suite runs without a display.
set(GuiTests_SOURCES
    google-test/src/gtest-all.cc
    google-mock/src/gmock-all.cc
    ActionShortcuts_Test.cpp
    AssetGalleryModel_Test.cpp
    AssetGalleryScanner_Test.cpp
    AssetGalleryThumbnails_Test.cpp
    CurveNameColour_Test.cpp
    CurveNetCurveGui_Test.cpp
    CurveNetworkUndo_Test.cpp
    ColorAdjustPanel_Test.cpp
    ColorEditSlider_Test.cpp
    ColorKnobUndoMerge_Test.cpp
    ColorModeDiscWidget_Test.cpp
    ColorPickerLabel_Test.cpp
    EditModeController_Test.cpp
    EditModeHoldTracker_Test.cpp
    EditModePieMenu_Test.cpp
    EditModePieModel_Test.cpp
    ColorTrackballHud_Test.cpp
    ColorTrackballReveal_Test.cpp
    ColorTrackballTarget_Test.cpp
    ColorWheelWidget_Test.cpp
    ComboBox_Test.cpp
    CurveTangentJoin_Test.cpp
    CurveWeightedTangent_Test.cpp
    DeepMenuIcons_Test.cpp
    DisplayLegendColour_Test.cpp
    DrivenKnobGui_Test.cpp
    EdgeGeometry_Test.cpp
    EdgeLabelPlacement_Test.cpp
    EdgeNearbyGrab_Test.cpp
    ExportPreviewModel_Test.cpp
    GeoDisplayMarkers_Test.cpp
    GeoSpreadsheetModel_Test.cpp
    GeoTransformHandles_Test.cpp
    EditModeTargeting_Test.cpp
    GpuOverlayMapping_Test.cpp
    GuiGLRequirements_Test.cpp
    GuiThreadGLBinding_Test.cpp
    HeldOverlayPress_Test.cpp
    HotboxMenu_Test.cpp
    IccTestProfiles.cpp
    KernelCodeEditEditing_Test.cpp
    KernelCodeEditSync_Test.cpp
    KernelCompletion_Test.cpp
    KernelSyntaxHighlighter_Test.cpp
    KnobGuiColorWheelWidth_Test.cpp
    KnobGuiString_Test.cpp
    KnobGuiTrapezoid_Test.cpp
    KnobLabelGestures_Test.cpp
    KnobUndoHash_Test.cpp
    PhotoLibraryModel_Test.cpp
    LayerChannelRow_Test.cpp
    MainThreadEventLog_Test.cpp
    MonitorProfileColord_Test.cpp
    MonitorProfileManager_Test.cpp
    MonitorProfileX11_Test.cpp
    NearestMemberLines_Test.cpp
    NodeGraphAnchorCycle_Test.cpp
    NodeGraphConnect_Test.cpp
    NodeGraphDeleteLinks_Test.cpp
    NodeGraphClickSelect_Test.cpp
    NodeGraphViewerKeyPick_Test.cpp
    NodeGraphItemGrid_Test.cpp
    QtEnumConvertMnemonics_Test.cpp
    NodeGraphKiss_Test.cpp
    NodeGraphPickUp_Test.cpp
    NodeGraphShake_Test.cpp
    NodeGraphSplice_Test.cpp
    NodeGraphStacking_Test.cpp
    NodeGraphViewHistory_Test.cpp
    NodeGuiCurveExportLink_Test.cpp
    NodeGuiForcedBadge_Test.cpp
    NodeShape_Test.cpp
    NodeOverlayRenderer_Test.cpp
    OutputRecipeDialog_Test.cpp
    OverflowBar_Test.cpp
    OverlayImageRenderer_Test.cpp
    PythonUndoStep_Test.cpp
    ReadOnlyCurveGui_Test.cpp
    RenderDialogRange_Test.cpp
    RotoLatencyProbe_Test.cpp
    RotoItemKnobKeyframes_Test.cpp
    ScaleSliderQWidget_Test.cpp
    SceneDragWritePacer_Test.cpp
    SceneDrawBoxes_Test.cpp
    SceneDrawFilter_Test.cpp
    SceneGizmo_Test.cpp
    PaintThroughHandles_Test.cpp
    SceneGraphModel_Test.cpp
    SceneGuides_Test.cpp
    SceneHover_Test.cpp
    ScenePresentPacer_Test.cpp
    SceneRenderPaintGate_Test.cpp
    SceneSelectionActions_Test.cpp
    SceneSelectionTasks_Test.cpp
    SceneViewport_Test.cpp
    SceneViewportCamera_Test.cpp
    ShuffleMatrix_Test.cpp
    SpinBox_Test.cpp
    StallMonitor_Test.cpp
    TabMenuBridge_Test.cpp
    TextRenderer_Test.cpp
    ThemedIcon_Test.cpp
    TransformGroupEditModeTarget_Test.cpp
    UndoHistory_Test.cpp
    USDVolumeUndo_Test.cpp
    ValueKnobEditSession_Test.cpp
    ValueKnobEditModeTarget_Test.cpp
    VerticalLayout_Test.cpp
    ViewerPixelGrid_Test.cpp
    ViewerStaleCueTiming_Test.cpp
    ViewerZoomLadder_Test.cpp
    WindowPlacement_Test.cpp
    WindowPresentPace_Test.cpp
    TestExitReport.cpp
    guimain.cpp
)
# QAbstractItemModelTester checks the item models.
find_package(Qt6 6.8 CONFIG REQUIRED COMPONENTS Test)
add_executable(GuiTests ${GuiTests_SOURCES})
# PhotoLibraryModel_Test renders takes through it.
add_dependencies(GuiTests NatronRenderer)
# Build their scenes with OpenUSD, whose headers need the full Python API.
set_source_files_properties(ExportPreviewModel_Test.cpp GeoDisplayMarkers_Test.cpp SceneDrawBoxes_Test.cpp SceneDrawFilter_Test.cpp SceneGizmo_Test.cpp SceneGraphModel_Test.cpp SceneGuides_Test.cpp SceneSelectionTasks_Test.cpp SceneViewport_Test.cpp SceneViewportCamera_Test.cpp PROPERTIES COMPILE_OPTIONS -UPy_LIMITED_API)
target_link_libraries(GuiTests
    PRIVATE
        NatronGui
        NatronEngine
        Qt::Core
        Qt::DBus
        Qt::Widgets
        Qt::Test
        Python3::Python
        Exiv2::exiv2lib
        LCMS2::LCMS2
        X11::xcb
        ${NATRON_USD_ENGINE_LIBRARIES}
        usdVol
)
natron_link_embedded_python(GuiTests)
# TestExitReport.cpp replaces these for the libraries too.
target_link_options(GuiTests PRIVATE "LINKER:--export-dynamic-symbol=_exit,--export-dynamic-symbol=_Exit")
target_compile_definitions(GuiTests
    PRIVATE
        NATRON_TESTS_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        NATRON_TESTS_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/output"
        NATRON_TEST_OFX_PLUGIN_DIR="${NATRON_TEST_OFX_PLUGIN_DIR}"
)
target_include_directories(GuiTests
    PRIVATE
        ..
        ../libs/SequenceParsing
        google-test/include
        google-test
        google-mock/include
        google-mock
)

# After both test executables exist: each bundle adds itself as a dependency of them.
add_subdirectory(OfxTestPlugins)

include(NatronGtestSuites)
# One ctest entry per suite: every launch of these binaries pays a cold OFX rescan plus Python and
# OCIO init in AppManager::load(), so a process per case spends most of a run starting up. The
# suites are listed at ctest time, under --gtest_list_tests, which both mains answer before load().
# TIMEOUT 300 turns a scheduler wait that never returns (OutputSchedulerThread.cpp's
# bufEmptyCondition wait has no predicate, loop or timeout) into a failed suite instead of a process
# that never exits; SuiteProperties.cmake raises it for the suites that run longer than that.
set(NATRON_TEST_DEFAULT_TIMEOUT_S 300)
natron_add_gtest_suites(Tests PROPERTIES TIMEOUT ${NATRON_TEST_DEFAULT_TIMEOUT_S})
natron_add_gtest_suites(GuiTests PROPERTIES TIMEOUT ${NATRON_TEST_DEFAULT_TIMEOUT_S})
# Per-suite properties go in an include that ctest runs after the includes registered above, once
# their add_test() calls have run.
# SuiteProperties.cmake runs at ctest time and cannot see configure-time variables, so what it needs
# from the configure step is written to an include that ctest runs just before it.
# A build configured with a MoonRay install bundles it, so MoonRayDelegate must fail, not skip, if
# the plug-in is not registered (the test itself skips on a CPU the runtime gate refuses).
if(NATRON_MOONRAY_PREFIX)
    set(NATRON_MOONRAY_BUNDLED ON)
else()
    set(NATRON_MOONRAY_BUNDLED OFF)
endif()
# A build whose OpenUSD install carries the Cycles delegate (tools/ci/local/build-cycles.sh) bundles
# it, so CyclesDelegate must fail, not skip, if the plug-in is not registered.
if(EXISTS "${NATRON_USD_PREFIX}/plugin/usd/hdCycles.so")
    set(NATRON_CYCLES_BUNDLED ON)
else()
    set(NATRON_CYCLES_BUNDLED OFF)
endif()
# Cases that fail only now and then under load, registered again one suite per entry for
# `test.sh repeat` (build.sh --repeat-test Repeat.<suite>:<N>), with Cycles' debug log on so a
# failing iteration's log shows the delegate's scene updates. Disabled, as a plain ctest run already
# runs them in their own suites; the repeat runs the registered command itself, whatever DISABLED.
# Only a build with Cycles bundled runs these cases; elsewhere they skip, so a repeat there proves nothing.
set(NATRON_REPEAT_ENV "CYCLES_LOGGING=1" "CYCLES_LOGGING_LEVEL=debug")
if(NATRON_CYCLES_BUNDLED)
    list(APPEND NATRON_REPEAT_ENV "NATRON_TEST_REQUIRE_CYCLES=1")
endif()
string(REPLACE ";" "\;" NATRON_REPEAT_ENV "${NATRON_REPEAT_ENV}")
natron_add_gtest_suites(Tests
    TEST_PREFIX Repeat.
    TEST_FILTER "VolumeRenderCycles.ALiveFieldEditMovesTheVolume:CyclesDelegate.DrawFilterHidesPrimsAndLights"
    PROPERTIES TIMEOUT ${NATRON_TEST_DEFAULT_TIMEOUT_S} DISABLED TRUE ENVIRONMENT "${NATRON_REPEAT_ENV}"
)
if(NATRON_GPU)
    set(NATRON_GPU_BUILT ON)
else()
    set(NATRON_GPU_BUILT OFF)
endif()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/SuiteConfigure.cmake "set(NATRON_GPU_BUILT ${NATRON_GPU_BUILT})\nset(NATRON_CYCLES_BUNDLED ${NATRON_CYCLES_BUNDLED})\nset(NATRON_MOONRAY_BUNDLED ${NATRON_MOONRAY_BUNDLED})\nset(NATRON_GPU ${NATRON_GPU})\nset(NATRON_TEST_DEFAULT_TIMEOUT_S ${NATRON_TEST_DEFAULT_TIMEOUT_S})\n")
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${CMAKE_CURRENT_BINARY_DIR}/SuiteConfigure.cmake)
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${CMAKE_CURRENT_SOURCE_DIR}/SuiteProperties.cmake)

if(NATRON_GPU)
    add_subdirectory(Gpu)
endif()

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME RenderProfileReportSelfTest
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/bench/render-profile-report.py --self-test)
    add_test(NAME GuiBenchCompareSelfTest
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/bench/gui/compare.py --self-test)
    add_test(NAME TabTabTabPython
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/Tests/python/run_tabtabtab_tests.py)
    add_test(NAME NodeIconCentring
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/icons/recentre_icons.py
                     --check ${CMAKE_SOURCE_DIR}/Gui/Resources/Images/NativeNodes)
    add_test(NAME ShaderManifestPython
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/Tests/python/test_shader_manifest.py)
    add_test(NAME ShaderDocsPython
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/shaders/audit_shader_nodes.py --check-docs)
endif()

add_executable(merge_scenario_writer merge/write_scenarios.cpp)
target_link_libraries(merge_scenario_writer PRIVATE NatronSerialization)
target_include_directories(merge_scenario_writer PRIVATE .. Serialization)
set_target_properties(merge_scenario_writer PROPERTIES AUTOMOC OFF)
add_test(NAME NatronMergeGitDriver
         COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/merge/git_driver_test.sh $<TARGET_FILE:natron-merge> $<TARGET_FILE:merge_scenario_writer>)
add_test(NAME NatronMergeLinkCheck
         COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/merge/link_check.sh $<TARGET_FILE:natron-merge>)
