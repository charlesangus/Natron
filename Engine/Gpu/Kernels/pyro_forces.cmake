# Pyro buoyancy, gravity, wind and force volumes: the passes PyroForces.cpp records. -fp-mode
# precise keeps slangc from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_forces_apply Kernels/pyro_forces.slang ENTRY pyro_forces_apply REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_buoyancy_apply Kernels/pyro_forces.slang ENTRY pyro_buoyancy_apply REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_wind_apply Kernels/pyro_forces.slang ENTRY pyro_wind_apply REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_field_force_apply Kernels/pyro_forces.slang ENTRY pyro_field_force_apply REGISTRY NatronGpu FLAGS -fp-mode precise)
