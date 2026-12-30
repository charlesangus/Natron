# Pyro speed limit: the passes PyroLimit.cpp records. -fp-mode precise keeps slangc from contracting
# a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_limit_factor Kernels/pyro_limit.slang ENTRY pyro_limit_factor REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_limit_apply Kernels/pyro_limit.slang ENTRY pyro_limit_apply REGISTRY NatronGpu FLAGS -fp-mode precise)
