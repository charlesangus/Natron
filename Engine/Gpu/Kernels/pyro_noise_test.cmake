# The pyro shaping noise's test entry: each evaluation at a buffer of points, for the CPU/GPU parity
# test. -fp-mode precise keeps slangc from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_noise_sample Kernels/pyro_noise_test.slang ENTRY pyro_noise_sample REGISTRY NatronGpu FLAGS -fp-mode precise)
