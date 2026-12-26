# -fp-mode precise keeps slangc from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_wind_apply Kernels/pyro_wind.slang ENTRY pyro_wind_apply REGISTRY NatronGpu FLAGS -fp-mode precise)
