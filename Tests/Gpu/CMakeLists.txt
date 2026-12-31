# Host-runnable GPU tests: links only NatronGpu (no Qt, Python or Engine) plus the bundled gtest,
# with the C++ runtime linked statically so the binary also runs outside the dev container.
find_package(OpenGL COMPONENTS EGL)

include(${CMAKE_SOURCE_DIR}/cmake/FetchSlang.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/SlangKernels.cmake)
set(NATRON_GPU_KERNEL_DIR ${CMAKE_SOURCE_DIR}/Engine/Gpu/Kernels)

# The CPU twins and the extra test kernels get their own names; NatronGpu already owns the
# SPIR-V targets named after its registry kernels.
slang_add_kernel(test_blur ${NATRON_GPU_KERNEL_DIR}/blur.slang ENTRY blurPass CPP)
foreach(_e pixelwrap_identity pixelwrap_scale pixelwrap_grade pixelwrap_invert pixelwrap_chain)
    slang_add_kernel(${_e} ${NATRON_GPU_KERNEL_DIR}/pixelwrap.slang ENTRY ${_e} CPP)
endforeach()
foreach(_e wrap_divide wrap_finish)
    slang_add_kernel(test_${_e} ${NATRON_GPU_KERNEL_DIR}/pixelwrap.slang ENTRY ${_e} CPP)
endforeach()
slang_add_kernel(compositestep_halveadd ${NATRON_GPU_KERNEL_DIR}/compositestep.slang ENTRY compositestep_halveadd CPP)
slang_add_kernel(mergeops_oracle ${NATRON_GPU_KERNEL_DIR}/mergeops_oracle.slang ENTRY mergeops_oracle CPP)
slang_add_kernel(fill kernels/fill.slang ENTRY fill_main)
slang_add_kernel(smoke kernels/smoke.slang ENTRY smoke)
slang_add_kernel(test_smoke kernels/smoke.slang ENTRY smoke CPP)
slang_add_kernel(probe_mul kernels/curvesnapshot_probe.slang ENTRY probe_mul)
slang_add_kernel(probe_fused kernels/curvesnapshot_probe.slang ENTRY probe_fused)
slang_add_kernel(int64_probe kernels/int64_probe.slang ENTRY int64_probe)

set(GpuTests_SOURCES
    ../google-test/src/gtest-all.cc
    ../google-test/src/gtest_main.cc
    BlurCpu_Test.cpp
    BlurGpu_Test.cpp
    CurveSnapshotPrecision_Test.cpp
    GpuAccel_Test.cpp
    GpuBuffer_Test.cpp
    GpuBufferInvalidate_Test.cpp
    GpuBufferPool_Test.cpp
    GpuDevice_Test.cpp
    GpuDeviceRayTracing_Test.cpp
    GpuKernel_Test.cpp
    GpuKernelRegistry_Test.cpp
    GpuPipelineCache_Test.cpp
    GpuQueuePlan_Test.cpp
    GpuRaster_Test.cpp
    GpuRecordCancel_Test.cpp
    GpuRuntime_Test.cpp
    GpuRuntimeShader_Test.cpp
    GpuShaderCompiler_Test.cpp
    GpuTransfer_Test.cpp
    MergeOpsOracle_Test.cpp
    PixelWrapCompose_Test.cpp
    PixelWrap_Test.cpp
    Smoke_Test.cpp
    # The CPU Merge operators depend on nothing but Global/Macros.h, so the oracle test holds them
    # to the Slang module without linking the Engine.
    ${CMAKE_SOURCE_DIR}/Engine/Nodes/Merge/MergeOps.cpp
)
if(TARGET OpenGL::EGL)
    list(APPEND GpuTests_SOURCES GlInterop_Test.cpp)
endif()

add_executable(GpuTests ${GpuTests_SOURCES})
target_include_directories(GpuTests
    PRIVATE
        .
        ../google-test/include
        ../google-test
        ${CMAKE_SOURCE_DIR}
)
target_compile_definitions(GpuTests PRIVATE NATRON_HAVE_GPU=1)
target_link_libraries(GpuTests
    PRIVATE
        NatronGpu
        fill
        smoke
        probe_mul
        probe_fused
        int64_probe
        test_blur
        pixelwrap_identity
        pixelwrap_scale
        pixelwrap_grade
        pixelwrap_invert
        pixelwrap_chain
        test_wrap_divide
        test_wrap_finish
        compositestep_halveadd
        mergeops_oracle
        test_smoke
        -static-libstdc++
        -static-libgcc
)
if(TARGET OpenGL::EGL)
    target_link_libraries(GpuTests PRIVATE ${OPENGL_egl_LIBRARY})
    target_include_directories(GpuTests SYSTEM PRIVATE ${OPENGL_EGL_INCLUDE_DIRS})
endif()

# glvnd reads every vendor file in the directory it is pointed at, at run time. Pointing it at the
# system directory keeps Mesa-only hosts (CI lavapipe, RADV) unchanged, while an NVIDIA container
# has 10_nvidia.json loaded first.
set(GpuTests_GL_ENV "")
if(EXISTS /usr/share/glvnd/egl_vendor.d AND EXISTS /usr/local/share/glvnd/egl_vendor.d)
    list(APPEND GpuTests_GL_ENV "__EGL_VENDOR_LIBRARY_DIRS=/usr/share/glvnd/egl_vendor.d")
endif()
string(REPLACE ";" "\;" GpuTests_GL_ENV "${GpuTests_GL_ENV}")

# Registered twice: as the device offers it, and with VK_KHR_push_descriptor masked off so the
# descriptor-pool path in GpuKernel runs on every driver. GlInterop is registered once with the
# EGL environment; the other registrations filter it out. Every ctest name starts with Gpu so
# `ctest -R '^Gpu'` selects them all, and the prefixes keep the registrations distinct.
include(${CMAKE_SOURCE_DIR}/cmake/NatronGtestSuites.cmake)
natron_add_gtest_suites(GpuTests
    TEST_PREFIX Gpu.
    TEST_FILTER -GlInteropTest.*
    PROPERTIES TIMEOUT 1200 LABELS gpu
)
natron_add_gtest_suites(GpuTests
    TEST_PREFIX GpuNoPushDescriptor.
    TEST_FILTER -GlInteropTest.*
    PROPERTIES TIMEOUT 1200 LABELS gpu ENVIRONMENT NATRON_TEST_GPU_NO_PUSH_DESCRIPTOR=1
)
# Only built with EGL; registering it otherwise would list no test, which fails the listing.
if(TARGET OpenGL::EGL)
    natron_add_gtest_suites(GpuTests
        TEST_PREFIX Gpu.
        TEST_FILTER GlInteropTest.*
        PROPERTIES TIMEOUT 1200 LABELS gpu ENVIRONMENT "${GpuTests_GL_ENV}"
    )
endif()
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${CMAKE_CURRENT_SOURCE_DIR}/SuiteProperties.cmake)
