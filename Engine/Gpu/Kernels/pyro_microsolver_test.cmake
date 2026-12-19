# The test microsolver steps' kernel, for Tests/Native/PyroMicrosolverStep_Test.cpp's CPU/GPU parity.
# -fp-mode precise keeps slangc from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_microsolver_test_add Kernels/pyro_microsolver_test.slang ENTRY pyro_microsolver_test_add REGISTRY NatronGpu FLAGS -fp-mode precise)
