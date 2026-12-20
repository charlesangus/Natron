# Pyro disturbance, turbulence and shredding: the passes PyroShape.cpp records. -fp-mode precise keeps
# slangc from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_shape_apply Kernels/pyro_shape.slang ENTRY pyro_shape_apply REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_shape_disturb Kernels/pyro_shape.slang ENTRY pyro_shape_disturb REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_shape_turbulence Kernels/pyro_shape.slang ENTRY pyro_shape_turbulence REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_shape_shred Kernels/pyro_shape.slang ENTRY pyro_shape_shred REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_shape_guide Kernels/pyro_shape.slang ENTRY pyro_shape_guide REGISTRY NatronGpu FLAGS -fp-mode precise)
