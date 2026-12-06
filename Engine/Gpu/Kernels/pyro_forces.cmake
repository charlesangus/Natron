# Pyro buoyancy, gravity and wind: the pass PyroForces.cpp records. -fp-mode precise keeps slangc
# from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_forces_apply Kernels/pyro_forces.slang ENTRY pyro_forces_apply REGISTRY NatronGpu FLAGS -fp-mode precise)
