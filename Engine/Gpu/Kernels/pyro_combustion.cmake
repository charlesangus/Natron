# Pyro combustion: the pass PyroCombustion.cpp records. -fp-mode precise keeps slangc from
# contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_combustion Kernels/pyro_combustion.slang ENTRY pyro_combustion REGISTRY NatronGpu FLAGS -fp-mode precise)
