# Included by ctest from the generated test file, after every per-suite test has been added.
#
# A name that matches no registered test would make set_tests_properties() skip it silently, so
# each one is checked against the names the registrations recorded in NATRON_GTEST_SUITE_TESTS.

# Sets <out> to those of the given suites that are registered. While every test binary is built, a
# missing name is a renamed suite and fails. A binary that was not built, as when only some targets
# are built for a quick run, registers nothing, and a missing name may be one of its suites, so it
# is dropped instead; the full builds still catch the rename.
function(_natron_registered_suites out)
    set(_found "")
    foreach(_suite IN LISTS ARGN)
        if(_suite IN_LIST NATRON_GTEST_SUITE_TESTS)
            list(APPEND _found "${_suite}")
        elseif(NOT NATRON_GTEST_SUITES_NOT_BUILT)
            message(FATAL_ERROR "SuiteProperties.cmake: '${_suite}' is not a registered test; "
                                "update the suite name or it would silently lose its properties.")
        endif()
    endforeach()
    set(${out} "${_found}" PARENT_SCOPE)
endfunction()

# Each suite below asserts wall-clock bounds of a few seconds or less, or ratios between timings.
# Under `ctest -j` the other suites' render threads compete for the same cores and can push them
# past it, so they run alone.
set(_natron_serial_suites
    RenderSchedulerAbortTiming
    GraphScalingTiming
    GraphScalingConnectTiming
    StagedImageEffectTiming
    BezierEditScalingTiming
    AiAbortTiming
    # Its abort test bounds how long a cancelled OpenVINO run takes to stop.
    OpenVinoBackendTest
    # Its abort tests bound how long a cancelled ncnn run takes to stop.
    NcnnBackendTest
    MtlxTranslationScale
    # Prints wall times that are compared across runs, which neighbours under `ctest -j` skew by tens of percent.
    TrimapPublishBenchTest
    # Holds frames for most of a one-second no-progress limit, which a loaded machine's stalls would use up.
    NatronUtilityGpuPhase
    # Bounds the median of a hover hit-test at 5 ms, which a busy neighbour's preemption can exceed.
    RotoHoverSpeed24PointsEmptySpace
    # Bounds a 100,000-image query at 200 ms of wall time, which competing threads stretch.
    PhotoFilterPerf
)

# Each suite below keeps every core busy for minutes: whole-frame darktable-parity denoises of
# 22-24 MP raws, or GPU kernels on llvmpipe. Beside other suites under `ctest -j` they slow down
# several times over and starve their neighbours past the default timeout, so they run alone.
set(_natron_core_hogging_suites
    NativeDenoiseProfiledReferenceTest
    NativeLoopFoldGpuTest
    NativeVectorGeneratorGpuTest
    # Whole pyro steps on lavapipe, each pressure solve hundreds of dispatches per CG iteration.
    PyroCollisionTest
)

# Each suite below took more than 45 s in the debug PR CI run, or is a numerical reference or parity
# sweep. PR CI runs everything except the suites labelled `heavy`; the remote gates and the nightly
# run the whole set. A suite changes tier only by being added to or removed from this list.
set(_natron_heavy_suites
    Backends/NatronUtilityAovFilmPart1
    Backends/NatronUtilityAovFilmPart2
    Backends/NatronUtilityAovFilmPart3
    Backends/NatronUtilityCancelLatencyMeshes
    Backends/NatronUtilityCancelLatencyPixelPoints
    Backends/NatronUtilityCancelLatencyPoints
    Backends/NatronUtilityCancelTest
    Backends/NatronUtilityDeep
    Backends/NatronUtilityMotion
    Backends/NatronUtilityProjection
    Backends/NatronUtilityReflect
    Backends/NatronUtilitySampling
    CacheDiskTierProcessTest
    CacheStressTest
    Comps/CacheEquivalenceBenchCompTest
    DeepChainWriterRender
    DelegateLightLevels
    Forces/PyroShapeNodesByForceTest
    GeoTexturePaintParity
    GraphScalingConnectTest
    GraphScalingGuiEdits
    GraphScalingTLS
    KnobValueChangeCascade
    MoonRayCamera
    MoonRaySettings/USDRenderMoonRayMaterialSettingsEveryTest
    MtlxParityCyclesTest
    MtlxParityMoonRayTest
    NativeDenoiseProfiledReferenceTest
    NativeLensCorrectNoiseAspectTilesTest
    NativeLensCorrectNoiseProjectionTilesTest
    NativeLensCorrectNoiseTilesTest
    NativeLoopFeedbackTest
    NativeRawColorCalibrationReferenceTest
    NativeScreenKeyerTest
    NatronUtilityGoldenTest
    NatronUtilityLights
    NatronUtilityPointsRaster
    NatronUtilityRasterPart2
    NatronUtilityRasterPart3
    NatronUtilityRasterPart4
    NatronUtilityRasterPart5
    NatronUtilityRasterPart6
    NatronUtilityRender
    NatronUtilitySubdivRender
    Operators/RotoPaintDirectCompositeTest
    PhotoLibraryBackgroundTest
    ProgressiveRenderTest
    PyroCheckpointTest
    PyroCollisionTest
    PyroFieldKernelTest
    PyroForceNodesTest
    PyroMicrosolverStep
    PyroSharpen
    PyroSolverResume
    PyroSolverTest
    PyroStep
    PyroVortexConfine
    PyVectorFollowTest
    RawDecodeSupportTest
    RawLargeTest
    RawReferenceModulesTest
    RotoCurvesOverlayCacheTest
    RotoHoverSpeed
    RotoHoverSpeed24Points
    RotoOverlayDrawSpeedTest
    RotoPaintDirectCompositeTest
    Rows/EdgePolicyMatrixTest
    Seeds/LiveSessionConvergenceTest
    Shards/CacheEquivalenceSweepTest
    StagedResampleTest
    Steps/PyroShapeStepTest
    ThumbnailRendererFixture
    USDRenderCyclesDeepTest
    USDRenderCyclesMtlxMathTest
    USDRenderMoonRayEveryShader1Test
    USDRenderMoonRayEveryShader2Test
    USDRenderMoonRayEveryShader3Test
    USDRenderMoonRayEveryShader4Test
    USDRenderMoonRayGeometrySettingsTest
    USDRenderMoonRayLooksTest
    USDRenderMoonRayMaterialSettingsTest
    USDRenderMoonRayMtlxSurfacesTest
    USDRenderMoonRayTest
    USDRenderNodeTest
    USDRenderStormTest
    USDTexturePaintPart1
    USDTexturePaintPart2
    USDTexturePaintPart3
    USDTexturePaintPart4
    USDTexturePaintPrepareTest
    USDTexturePaintSyncTest
    VectorFollowGeneratorTest
    VolumeRenderCycles
    WarpChainAbortLatencyTest
)

# Suites whose cases add up to more than the default 300 s, at three times the slower of the
# legacy and task-graph scheduler runs.
set(_natron_long_suite_timeouts
    BaseTest 540
    FrameGraphBuild 900
    # Debug: about 250 s legacy and 350 s task-graph, almost all of it the 100 MP whole-frame
    # renders the suite exists to bound.
    RawLargeTest 1080
    # Release: about 180 s per site (Bayer, X-Trans). Debug, alone: about 440 s and 500 s, as
    # the wavelet cases denoise the whole frame whatever the crop.
    NativeDenoiseProfiledReferenceTest 1800
    # Debug: about 440 s, almost all of it the 204,800 renders of the long feedback chain.
    NativeLoopFeedbackTest 1500
    # Whole optical-flow solves on llvmpipe, several in each case.
    NativeVectorGeneratorGpuTest 1800
    # Debug: about 180 s alone and up to 315 s beside other suites, as each of its uncached variants
    # decodes and develops a whole raw.
    NativeRawColorCalibrationReferenceTest 900
    # Debug llvmpipe on a loaded runner: 150 to 285 s with ten filters, most of it one frame per
    # filter and clamp, so it grows with the filter list and the wider kernels.
    NativeSplineWarpGpuTest 900
    StagedResampleTest 900
    # Debug: about 234 s on a quiet runner, 28 to 38 s per case under load.
    GraphScalingConnectTest 900
    # Debug: 164.5 s alone, and past 300 s under the 8-way repeat load, where each case took 28 to
    # 31 s.
    Backends/NatronUtilityCancelLatencyMeshes 900
    # Every seed starts its three clients as child Tests processes, each paying a process start-up.
    Seeds/LiveSessionConvergenceTest 900
    # Each of its renders clears the whole cache, which refreshes every node of its 70-shape paint tree.
    RotoPaintDirectCompositeTest 600
    # release takes up to ~170 s under load and the debug PR CI build runs about 4× slower.
    LensTrace 1200
    # release takes up to ~170 s under load and the debug PR CI build runs about 4× slower.
    LensStages 900
    LensTable 900
    LensTableFieldGrid 900
    LensTableGridLobes 900
    NativeZDefocusTest 900
    # Debug llvmpipe: 92 s alone, and past 300 s beside other suites, where 43 of its 49 cases took 229 s.
    NativeZDefocusGpuTest 900
    LensTraceCost 1200
    # release takes up to ~170 s under load and the debug PR CI build runs about 4× slower.
    LensTraceSweepWideOpen 1200
    LensTraceSweepStoppedDown 1200
    # release takes up to ~170 s under load and the debug PR CI build runs about 4× slower.
    LensTraceReachWideOpen 1200
    # release takes up to ~170 s under load and the debug PR CI build runs about 4× slower.
    LensTableGpu 2400
    # Release on llvmpipe: 69 s alone; under `ctest -j` load its traced-kernel cases take 45 to 55 s
    # each and the suite was 13 of 17 cases in at 225 s. The debug PR CI build runs about 4× slower.
    LensLookupGpu 900
    # Each shard bakes about three anamorphic lenses, most under 60 s of CPU time in release and the
    # slowest about 100 s, and the debug PR CI build runs about 4× slower. Every bake uses all cores, so
    # shards that run side by side slow each other down as well.
    Bundled0/OpticsPatentLensBake 1200
    Bundled1/OpticsPatentLensBake 1200
    Bundled2/OpticsPatentLensBake 1200
    Bundled3/OpticsPatentLensBake 1200
    Bundled4/OpticsPatentLensBake 1200
    Bundled5/OpticsPatentLensBake 1200
    Bundled6/OpticsPatentLensBake 1200
    Bundled7/OpticsPatentLensBake 1200
    Bundled8/OpticsPatentLensBake 1200
    Bundled9/OpticsPatentLensBake 1200
    Bundled10/OpticsPatentLensBake 1200
    Bundled11/OpticsPatentLensBake 1200
    # Five scenes by five 16-layer configurations at 512x288 and 64 samples; the debug PR CI build
    # runs several times slower than release.
    DefocusHarnessDiagnosisTest 1200
    # Six scenes at 256x144 with a 32-sample truth, one render each; the debug PR CI build runs
    # several times slower than release.
    DefocusHarnessBoundTest 600
    # About 330 Cycles cards in the curated sweep, estimated at one to two seconds each; the full
    # sweep (NATRON_MTLX_PARITY_FULL=1) is about twice that.
    MtlxParityCyclesTest 1800
    # One variant per MoonRay node family, twice, at about 0.85 s a card on a quiet runner; the full
    # sweep (NATRON_MTLX_PARITY_FULL=1) of about 1400 cards took 1171 s.
    MtlxParityMoonRayTest 900
    # Debug: about 50 s alone and past 300 s beside other suites, one Cycles render per family.
    USDRenderCyclesMtlxMathTest 900
    # Debug: about 105 s alone.
    USDRenderCyclesMtlxSurfacesTest 900
    # About 42 s alone for its 48 sphere renders, about four times that beside other suites.
    USDRenderMoonRayMtlxSurfacesTest 900
    # Six 64 px renders per delegate at low sample counts; the timeout is headroom for a loaded runner.
    USDOpenPBRRenderMoonRayTest 600
    USDOpenPBRRenderCyclesTest 600
    # Two 64 px renders of a MaterialX network per delegate at the same low sample counts.
    USDMaterialBuilderMtlxRenderMoonRayTest 600
    USDMaterialBuilderMtlxRenderCyclesTest 600
    # Debug under load: every case renders the chain several times, and one pass of the suite
    # takes minutes. The stall dump fires 75 s before the timeout and stops the process while it
    # attaches, which also trips the cases' wall-clock guards.
    WarpChainAbortLatencyTest 900
    # The default 300 s for the other cases, plus the MoonRay stall case's own watchdog limit of
    # about 1100 s, the sum of its staged waits, so that a slow wait fails that case, not the suite.
    ProgressiveRenderTest 1500
    # Thirty cases, twenty on llvmpipe: about 255 s on a quiet runner, past 300 s under load.
    Backends/NatronUtilityReflect 900
    # Debug in the loaded four-way run: about 165 s, from the llvmpipe pipelines each case compiles.
    NatronUtilityRasterPart2 900
    # Debug in the loaded four-way run: about 175 s over the matrix rows, release about 145 s.
    Rows/EdgePolicyMatrixTest 900
    # About 145 to 160 s in the loaded four-way run in every configuration.
    Backends/NatronUtilityDeep 900
    # About 115 to 125 s in the loaded four-way run in every configuration.
    Backends/NatronUtilityProjection 900
    # About 87 s alone; in the loaded four-way run 66 s release, 72 s fast and 147 s debug, and past
    # 300 s twice.
    ParticleSolverGpuGraphTest 900
    # In the loaded four-way run: 123 s debug, 173 s release and 260 s fast, with one golden alone
    # taking 228 s; past 300 s once in debug.
    USDRenderMoonRayLooksTest 900
    # In the loaded eight-way release run: about 75 s for the Free GPU Memory case alone, and each progressive
    # Natron Utility case compiles every kernel on a fresh device at the viewer worker's low priority, the lost-GPU
    # case twice.
    USDRenderNodeTest 900
    # About 107 s beside other suites on lavapipe, 54 s of it one GPU-against-CPU step case; debug
    # reached 300 s.
    PyroCollisionTest 900
)

# Suites whose every case sits inside #ifdef NATRON_HAVE_GPU, so they are registered only in a
# build with NATRON_GPU on. The other *Gpu* suites keep unguarded cases and register either way.
if(NATRON_GPU)
    list(APPEND _natron_core_hogging_suites NativeDenoiseProfiledGpuTest
        FiltersFirstHalf/NativeTransformGpuFilterTest FiltersSecondHalf/NativeTransformGpuFilterTest)
    list(APPEND _natron_long_suite_timeouts
        # Debug llvmpipe: about 153 s alone.
        NativeDenoiseProfiledGpuTest 900
        NativeFilterSpecGpuTest 900
        # Passes alone in 94 s; reached 310 s beside other suites.
        FiltersFirstHalf/NativeTransformGpuFilterTest 600
        FiltersSecondHalf/NativeTransformGpuFilterTest 600
    )
endif()

# The GPU suites of the same list, measured in a GPU build. A build without the GPU backend leaves
# the ones that still register in the PR tier. The GpuTests suites are labelled in
# Tests/Gpu/SuiteProperties.cmake, since ctest adds them only after this file has run.
if(NATRON_GPU)
    list(APPEND _natron_heavy_suites
        CardProject25DGpuLensTest
        CardProject25DGpuTest
        Filters/NativeAutoStraightenGpuFilterTest
        Filters/NativeCornerPinGpuFilterTest
        Filters/NativeIWarpGpuFilterTest
        Filters/NativeLensCorrectGpuFilterTest
        Filters/NativeReformatGpuFilterTest
        FiltersFirstHalf/NativeTransformGpuFilterTest
        FiltersSecondHalf/NativeTransformGpuFilterTest
        GpuLiveStrokeParity
        NativeDenoiseProfiledGpuTest
        NativeDirBlurGpuTest
        NativeEdgeDetectGpuTest
        NativeErodeDilateGpuTest
        NativeFilterSpecGpuTest
        NativeLensCorrectGpuTest
        NativeLoopFoldGpuTest
        NativeRawDemosaicXTransGpuTest
        NativeRawDenoiseGpuTest
        NativeRawPrepTempGpuTest
        NativeSplineWarpGpuTest
        NativeWarpGpuChainTest
        NativeWarpGpuTest
        NatronUtilityPointsGpu
        ParticleGpuBirthPart2
        ParticleSolverGpuGraphTest
        ParticleSolverGpuTest
        Strokes/GpuTexelSplatParity
    )
endif()

set(_natron_long_suites "")
set(_natron_long_timeouts "")
foreach(_item IN LISTS _natron_long_suite_timeouts)
    if(_item MATCHES "^[0-9]+$")
        list(APPEND _natron_long_timeouts "${_item}")
    else()
        list(APPEND _natron_long_suites "${_item}")
    endif()
endforeach()

# Without the GPU backend, GPU-only suites compile to nothing and are not registered. The GPU build
# still checks every name, so a rename is caught there; this one drops the absent suites.
if(NOT NATRON_GPU_BUILT)
    foreach(_list IN ITEMS _natron_serial_suites _natron_core_hogging_suites _natron_heavy_suites)
        set(_kept "")
        foreach(_suite IN LISTS ${_list})
            if(_suite IN_LIST NATRON_GTEST_SUITE_TESTS)
                list(APPEND _kept "${_suite}")
            endif()
        endforeach()
        set(${_list} ${_kept})
    endforeach()
    set(_kept_suites "")
    set(_kept_timeouts "")
    set(_natron_i 0)
    foreach(_suite IN LISTS _natron_long_suites)
        if(_suite IN_LIST NATRON_GTEST_SUITE_TESTS)
            list(GET _natron_long_timeouts ${_natron_i} _timeout)
            list(APPEND _kept_suites "${_suite}")
            list(APPEND _kept_timeouts "${_timeout}")
        endif()
        math(EXPR _natron_i "${_natron_i} + 1")
    endforeach()
    set(_natron_long_suites ${_kept_suites})
    set(_natron_long_timeouts ${_kept_timeouts})
endif()
_natron_registered_suites(_natron_serial_suites ${_natron_serial_suites})
_natron_registered_suites(_natron_core_hogging_suites ${_natron_core_hogging_suites})
_natron_registered_suites(_natron_heavy_suites ${_natron_heavy_suites})

if(_natron_serial_suites OR _natron_core_hogging_suites)
    set_tests_properties(${_natron_serial_suites} ${_natron_core_hogging_suites} PROPERTIES RUN_SERIAL TRUE)
endif()

if(_natron_heavy_suites)
    set_tests_properties(${_natron_heavy_suites} PROPERTIES LABELS heavy)
endif()

# Each of these runs for minutes on lavapipe, which spreads its kernels over every core. Two of them
# started together under `ctest -j` starve each other past the timeout, so they share a lock and
# queue behind one another while the rest of the suites keep running beside them. The patterns are
# matched against the registered names, so a new suite with one of these prefixes is covered and a
# build without the GPU backend, which lacks some of them, needs no filtering.
set(_natron_lavapipe_heavy_patterns
    "^NativeZDefocusGpu"
    "^TracedRoundGpu"
    "^ZDefocusFftGpu"
    "^LensLookupGpu"
)
set(_natron_lavapipe_heavy_suites "")
foreach(_suite IN LISTS NATRON_GTEST_SUITE_TESTS)
    foreach(_pattern IN LISTS _natron_lavapipe_heavy_patterns)
        if(_suite MATCHES "${_pattern}")
            list(APPEND _natron_lavapipe_heavy_suites "${_suite}")
            break()
        endif()
    endforeach()
endforeach()
if(_natron_lavapipe_heavy_suites)
    set_tests_properties(${_natron_lavapipe_heavy_suites} PROPERTIES RESOURCE_LOCK lavapipe-heavy)
endif()

# Every registration sets NATRON_TEST_CTEST_TIMEOUT_S from its TIMEOUT through
# ENVIRONMENT_MODIFICATION (cmake/NatronGtestSuites.cmake), which the test process reads to dump
# its stacks shortly before ctest's kill. A suite's TIMEOUT or ENVIRONMENT_MODIFICATION is changed
# here only, so the two cannot drift apart: ctest applies the entries in order, and the set:
# entry made here comes after the registration's.
if(CMAKE_VERSION VERSION_LESS 3.22)
    message(FATAL_ERROR "SuiteProperties.cmake: the suites need ctest from CMake 3.22 or newer "
                        "for ENVIRONMENT_MODIFICATION.")
endif()
function(_natron_set_timeout_and_env suite timeout)
    set(_entries "NATRON_TEST_CTEST_TIMEOUT_S=set:${timeout}" ${ARGN})
    set_tests_properties(${suite} PROPERTIES TIMEOUT ${timeout} ENVIRONMENT_MODIFICATION "${_entries}")
endfunction()

set(_natron_i 0)
foreach(_suite IN LISTS _natron_long_suites)
    _natron_registered_suites(_natron_found ${_suite})
    if(_natron_found)
        list(GET _natron_long_timeouts ${_natron_i} _timeout)
        _natron_set_timeout_and_env(${_suite} ${_timeout})
    endif()
    math(EXPR _natron_i "${_natron_i} + 1")
endforeach()

# Sends the renderer probe down the probe-context path NVIDIA drivers take even under Mesa. The
# switch is read once, during start-up, so it has to be in the process environment.
# NATRON_TEST_REQUIRE_GL=1 fails the suite instead of skipping it when no GLX context can be made,
# since ctest runs under xvfb-run, where Qt's offscreen platform reaches GLX.
_natron_registered_suites(_natron_found GuiThreadGLBinding)
if(_natron_found)
    set_tests_properties(GuiThreadGLBinding PROPERTIES ENVIRONMENT "NATRON_DIAG_GL_FORCE_PROBE_CONTEXT=1;NATRON_TEST_REQUIRE_GL=1")
endif()

# The TextRenderer suite checks glyph atlases with glIsTexture in several GLX contexts.
_natron_registered_suites(_natron_found TextRenderer)
if(_natron_found)
    set_tests_properties(TextRenderer PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
endif()

# The HydraRenderCameraTest suite compares Storm renders, which skip without a GL context.
_natron_registered_suites(_natron_found HydraRenderCameraTest)
if(_natron_found)
    set_tests_properties(HydraRenderCameraTest PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
endif()

# The Storm volume suite renders through a GL context and would otherwise pass by skipping.
_natron_registered_suites(_natron_found VolumeRenderStorm)
if(_natron_found)
    set_tests_properties(VolumeRenderStorm PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
endif()

# The Storm volume material suite renders through a GL context and would otherwise pass by skipping.
_natron_registered_suites(_natron_found USDVolumeMaterialStorm)
if(_natron_found)
    set_tests_properties(USDVolumeMaterialStorm PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
endif()

# The Storm comparison needs a context from the Hydra render thread; skipping would hide it.
_natron_registered_suites(_natron_found USDRenderStormPreviewRefractionTest)
if(_natron_found)
    set_tests_properties(USDRenderStormPreviewRefractionTest PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
endif()

# One MSAA sample puts Storm's depth at the pixel's centre for this suite's comparison with a ray. The
# setting is read once per process and would change the bits of every other Storm render in it.
_natron_registered_suites(_natron_found USDRenderSingleSampleTest)
if(_natron_found)
    set_tests_properties(USDRenderSingleSampleTest PROPERTIES ENVIRONMENT "HDX_MSAA_SAMPLE_COUNT=1")
endif()

# The MtlxManifest suite registers a probe MaterialX library from a fixture directory of its own.
# USD reads the search path once per process, before any test runs, and the probe's nodedefs must
# not reach the other suites of the shared binary, so only this suite's process gets the directory.
_natron_registered_suites(_natron_found MtlxManifest)
if(_natron_found)
    set_tests_properties(MtlxManifest PROPERTIES ENVIRONMENT_MODIFICATION
        "NATRON_TEST_CTEST_TIMEOUT_S=set:${NATRON_TEST_DEFAULT_TIMEOUT_S};PXR_MTLX_PLUGIN_SEARCH_PATHS=path_list_prepend:${CMAKE_CURRENT_LIST_DIR}/fixtures/mtlx/manifest-probe")
endif()

# The MaterialX parity suite checks render output through a GL context and would otherwise pass by skipping.
_natron_registered_suites(_natron_found MtlxParity)
if(_natron_found)
    set_tests_properties(MtlxParity PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
endif()

# The Cycles parity sweep renders a card per case through MaterialX's GLSL reference and Cycles; a build
# without Cycles skips it, so only a bundled one may require it.
_natron_registered_suites(_natron_found MtlxParityCyclesTest)
if(_natron_found)
    if(NATRON_CYCLES_BUNDLED)
        set_tests_properties(MtlxParityCyclesTest PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1;NATRON_TEST_REQUIRE_CYCLES=1")
    else()
        set_tests_properties(MtlxParityCyclesTest PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
    endif()
endif()

# The MoonRay parity sweep renders a card per case through MaterialX's GLSL reference and MoonRay; a
# build without MoonRay skips it, so only a bundled one may require it.
_natron_registered_suites(_natron_found MtlxParityMoonRayTest)
if(_natron_found)
    if(NATRON_MOONRAY_BUNDLED)
        set_tests_properties(MtlxParityMoonRayTest PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1;NATRON_TEST_REQUIRE_MOONRAY=1")
    else()
        set_tests_properties(MtlxParityMoonRayTest PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
    endif()
endif()

# The USD read MaterialX suite includes a Storm render that needs a GL context and would otherwise pass by skipping.
_natron_registered_suites(_natron_found USDReadMtlxTest)
if(_natron_found)
    set_tests_properties(USDReadMtlxTest PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
endif()

# The USDOpenPBR Storm suite renders through a GL context and would otherwise pass by skipping.
_natron_registered_suites(_natron_found USDOpenPBRRenderStormTest)
if(_natron_found)
    set_tests_properties(USDOpenPBRRenderStormTest PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
endif()

# The Storm shader value suite renders through a GL context and would otherwise pass by skipping.
_natron_registered_suites(_natron_found ShaderViewValuesStormTest)
if(_natron_found)
    set_tests_properties(ShaderViewValuesStormTest PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_GL=1")
endif()

# These suites skip when the MoonRay plug-in is missing, which would hide a bundling or plug-in
# discovery regression in a build that does carry MoonRay.
if(NATRON_MOONRAY_BUNDLED)
    foreach(_suite MoonRayDelegate MoonRayCamera MoonRayDeepFrame VolumeRenderMoonRay USDVolumeMaterialMoonRay
            USDRenderMoonRayPreviewRefractionTest
            USDRenderMoonRayEveryShader1Test USDRenderMoonRayEveryShader2Test USDRenderMoonRayEveryShader3Test
            USDRenderMoonRayEveryShader4Test USDRenderMoonRayShadersTest USDRenderMoonRayBindingsTest
            USDRenderMoonRayLooksTest USDRenderMoonRayTerminalsTest
            USDRenderMoonRayMtlxShadersTest USDRenderMoonRayMtlxTest USDRenderMoonRayMtlxSurfacesTest
            USDRenderMoonRayMtlxTerminalsTest MtlxCoverage USDOpenPBRRenderMoonRayTest
            USDMaterialBuilderMtlxRenderMoonRayTest USDRenderMoonRayMaterialSettingsTest
            USDRenderMoonRayGeometrySettingsTest ShaderViewValuesMoonRayTest MoonRayVdbMapRenderTest DelegateLightLevels CyclesLightLevels)
        _natron_registered_suites(_natron_found ${_suite})
        if(_natron_found)
            set_tests_properties(${_suite} PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_MOONRAY=1")
        endif()
    endforeach()
endif()

# These suites skip when the Cycles plug-in is missing, which would hide a bundling or plug-in
# discovery regression in a build that does carry Cycles.
if(NATRON_CYCLES_BUNDLED)
    foreach(_suite CyclesDelegate USDRenderCyclesMaterialTest USDRenderCyclesInstancerTest USDRenderCyclesTest
            USDRenderCyclesSubdivisionTest USDRenderCyclesLiveTextureTest USDRenderCyclesProjectionTest
            USDRenderCyclesMotion VolumeRenderCycles USDVolumeMaterialCycles USDRenderCyclesPreviewRefractionTest
            USDRenderCyclesMtlxTest USDRenderCyclesMtlxSurfacesTest USDRenderCyclesMtlxClosuresTest
            USDRenderCyclesMtlxGeometryTest USDRenderCyclesMtlxDisplacementTest USDRenderCyclesMtlxVolumeTest
            USDRenderCyclesMtlxTrueDisplacementTest USDRenderCyclesMtlxMathTest USDOpenPBRRenderCyclesTest
            USDMaterialBuilderMtlxRenderCyclesTest USDRenderCyclesGeometrySettingsTest ShaderViewValuesCyclesTest
            DelegateLightLevels CyclesLightLevels)
        _natron_registered_suites(_natron_found ${_suite})
        if(NOT _natron_found)
            continue()
        endif()
        # set_tests_properties replaces ENVIRONMENT, so the suites that need both requirements get them in one call.
        if(NATRON_MOONRAY_BUNDLED AND _suite MATCHES "^(DelegateLightLevels|CyclesLightLevels)$")
            set_tests_properties(${_suite} PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_MOONRAY=1;NATRON_TEST_REQUIRE_CYCLES=1")
        else()
            set_tests_properties(${_suite} PROPERTIES ENVIRONMENT "NATRON_TEST_REQUIRE_CYCLES=1")
        endif()
    endforeach()
endif()
