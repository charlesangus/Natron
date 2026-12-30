# Sparse tile blur and sharpening: the passes SparseTileFilter.cpp records. -fp-mode precise keeps
# slangc from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(sparse_filter_pass Kernels/sparse_filter.slang ENTRY sparse_filter_pass REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(sparse_filter_sharpen Kernels/sparse_filter.slang ENTRY sparse_filter_sharpen REGISTRY NatronGpu FLAGS -fp-mode precise)
