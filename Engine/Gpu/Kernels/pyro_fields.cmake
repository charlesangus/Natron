# Pyro field updates: the passes PyroFields.cpp records. -fp-mode precise keeps slangc from
# contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_fields_pointwise Kernels/pyro_fields.slang ENTRY pyro_fields_pointwise REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_fields_smooth Kernels/pyro_fields.slang ENTRY pyro_fields_smooth REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_fields_sharpen Kernels/pyro_fields.slang ENTRY pyro_fields_sharpen REGISTRY NatronGpu FLAGS -fp-mode precise)
