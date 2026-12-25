# Pyro field wrangle: the gather, scatter and velocity spread around the generated shader, as
# PyroFieldKernelGpu.cpp records them. -fp-mode precise keeps slangc from contracting a * b + c,
# which the C++ never fuses.
slang_add_kernel(pyro_field_gather Kernels/pyro_field_columns.slang ENTRY pyro_field_gather REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_field_scatter Kernels/pyro_field_columns.slang ENTRY pyro_field_scatter REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_field_spread Kernels/pyro_field_columns.slang ENTRY pyro_field_spread REGISTRY NatronGpu FLAGS -fp-mode precise)
