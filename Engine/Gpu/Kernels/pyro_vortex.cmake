# Pyro vortex confinement: the passes PyroVortex.cpp records. -fp-mode precise keeps slangc from
# contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_vortex_curl Kernels/pyro_vortex.slang ENTRY pyro_vortex_curl REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_vortex_force Kernels/pyro_vortex.slang ENTRY pyro_vortex_force REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_vortex_guide Kernels/pyro_vortex.slang ENTRY pyro_vortex_guide REGISTRY NatronGpu FLAGS -fp-mode precise)
