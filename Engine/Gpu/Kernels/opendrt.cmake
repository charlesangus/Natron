# OpenDRT's test entry: odRender() over a buffer of RGB triples, for the CPU/GPU parity test.
# -fp-mode precise keeps slangc from contracting a * b + c, which the C++ render, built with
# -ffp-contract=off, never fuses.
slang_add_kernel(opendrt_sample Kernels/opendrt_test.slang ENTRY opendrt_sample REGISTRY NatronGpu FLAGS -fp-mode precise)
