# Pyro dissipation: the pass PyroDissipate.cpp records. -fp-mode precise keeps slangc from
# contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_dissipate Kernels/pyro_dissipate.slang ENTRY pyro_dissipate REGISTRY NatronGpu FLAGS -fp-mode precise)
