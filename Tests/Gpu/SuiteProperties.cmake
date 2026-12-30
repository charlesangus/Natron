# Included by ctest from Tests/Gpu's generated test file, after the GpuTests registrations.
#
# The heavy suites among the GpuTests registrations, in the tier Tests/SuiteProperties.cmake
# describes. ctest reads this directory after the parent's include files, so they are labelled here.
# In a ctest script, set_tests_properties(LABELS) adds to the labels a test already has, so the
# gpu label from the registration stays.
set(_natron_gpu_heavy_suites
    Gpu.GpuKernelRegistryTest
    GpuNoPushDescriptor.GpuKernelRegistryTest
)
foreach(_suite IN LISTS _natron_gpu_heavy_suites)
    if(NOT _suite IN_LIST NATRON_GTEST_SUITE_TESTS)
        message(FATAL_ERROR "Tests/Gpu/SuiteProperties.cmake: '${_suite}' is not a registered test; "
                            "update the suite name or it would silently lose its label.")
    endif()
endforeach()
set_tests_properties(${_natron_gpu_heavy_suites} PROPERTIES LABELS heavy)
