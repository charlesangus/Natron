# Pyro sharpening's apply pass, recorded by PyroSharpen.cpp after a sparse_filter blur. -fp-mode
# precise keeps slangc from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_sharpen_apply Kernels/pyro_sharpen.slang ENTRY pyro_sharpen_apply REGISTRY NatronGpu FLAGS -fp-mode precise)
