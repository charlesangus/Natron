# The pyro speed field: the pass PyroFields.cpp records. -fp-mode precise keeps slangc from
# contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_fields_speed Kernels/pyro_fields_speed.slang ENTRY pyro_fields_speed REGISTRY NatronGpu FLAGS -fp-mode precise)
