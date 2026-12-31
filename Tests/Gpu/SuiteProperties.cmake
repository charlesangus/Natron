# Included by ctest from Tests/Gpu's generated test file, after the GpuTests registrations.
#
# The heavy suites among the GpuTests registrations, in the tier Tests/SuiteProperties.cmake
# describes. ctest reads this directory after the parent's include files, so they are labelled here.
# ctest runs every directory's test file in one scope, so the parent's _natron_registered_suites and
# this directory's own NATRON_GTEST_SUITES_NOT_BUILT entries are both visible here.
# In a ctest script, set_tests_properties(LABELS) adds to the labels a test already has, so the
# gpu label from the registration stays.
_natron_registered_suites(_natron_gpu_heavy_suites
    Gpu.GpuKernelRegistryTest
    GpuNoPushDescriptor.GpuKernelRegistryTest
)
if(_natron_gpu_heavy_suites)
    set_tests_properties(${_natron_gpu_heavy_suites} PROPERTIES LABELS heavy)
endif()
