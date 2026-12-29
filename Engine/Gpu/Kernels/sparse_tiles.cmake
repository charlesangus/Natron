# The sparse tile samplers' test entry: the module's samplers at a buffer of points, for the CPU/GPU
# parity test. -fp-mode precise keeps slangc from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(sparse_tiles_sample Kernels/sparse_tiles_test.slang ENTRY sparse_tiles_sample REGISTRY NatronGpu FLAGS -fp-mode precise)
