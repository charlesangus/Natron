# Pyro advection: the passes PyroAdvect.cpp records. -fp-mode precise keeps slangc from contracting
# a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_advect_trace Kernels/pyro_advect.slang ENTRY pyro_advect_trace REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_advect_maccormack Kernels/pyro_advect.slang ENTRY pyro_advect_maccormack REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_advect_bfecc_error Kernels/pyro_advect.slang ENTRY pyro_advect_bfecc_error REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_advect_bfecc_final Kernels/pyro_advect.slang ENTRY pyro_advect_bfecc_final REGISTRY NatronGpu FLAGS -fp-mode precise)
