# Included by ctest from Tests/Gpu's generated test file, after the GpuTests registrations.
#
# The heavy suites among the GpuTests registrations, in the tier Tests/SuiteProperties.cmake
# describes. ctest reads this directory after the parent's include files, so they are labelled here.
# ctest runs every directory's test file in one scope, so the parent's _natron_registered_suites and
# this directory's own NATRON_GTEST_SUITES_NOT_BUILT entries are both visible here.
# In a ctest script, set_tests_properties(LABELS) adds to the labels a test already has, so the
# gpu label from the registration stays.
set(_natron_gpu_heavy_candidates
    Gpu.GpuKernelRegistryTest
    GpuNoPushDescriptor.GpuKernelRegistryTest
)
# Run on its own (ctest --test-dir .../Tests/Gpu), only this directory's test file is read, so the
# parent's helper is undefined; the rename check is skipped there and the parent run still does it.
if(COMMAND _natron_registered_suites)
    _natron_registered_suites(_natron_gpu_heavy_suites ${_natron_gpu_heavy_candidates})
else()
    set(_natron_gpu_heavy_suites "")
    foreach(_suite IN LISTS _natron_gpu_heavy_candidates)
        list(FIND NATRON_GTEST_SUITE_TESTS "${_suite}" _natron_suite_index)
        if(NOT _natron_suite_index EQUAL -1)
            list(APPEND _natron_gpu_heavy_suites "${_suite}")
        endif()
    endforeach()
endif()
if(_natron_gpu_heavy_suites)
    set_tests_properties(${_natron_gpu_heavy_suites} PROPERTIES LABELS heavy)
endif()
