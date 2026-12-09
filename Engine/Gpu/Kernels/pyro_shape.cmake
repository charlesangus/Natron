# Pyro disturbance, turbulence and shredding: the pass PyroShape.cpp records. -fp-mode precise keeps
# slangc from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_shape_apply Kernels/pyro_shape.slang ENTRY pyro_shape_apply REGISTRY NatronGpu FLAGS -fp-mode precise)
