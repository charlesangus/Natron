slang_add_kernel(zdefocus_traced_lookup_test Kernels/zdefocus_traced.slang ENTRY zdefocus_traced_lookup_test REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(zdefocus_traced_lookup Kernels/zdefocus_traced.slang ENTRY zdefocus_traced_lookup REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(zdefocus_traced_cells Kernels/zdefocus_traced.slang ENTRY zdefocus_traced_cells REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(zdefocus_traced_build Kernels/zdefocus_traced.slang ENTRY zdefocus_traced_build REGISTRY NatronGpu FLAGS -fp-mode precise)
