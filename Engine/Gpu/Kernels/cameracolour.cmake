# The camera colour library's test entry: a curve or the 3x3 apply at a buffer of values, for the
# CPU/GPU parity test. -fp-mode precise keeps slangc from contracting a * b + c, which the C++
# library, built with -ffp-contract=off, never fuses.
slang_add_kernel(cameracolour_sample Kernels/cameracolour_test.slang ENTRY cameracolour_sample REGISTRY NatronGpu FLAGS -fp-mode precise)
