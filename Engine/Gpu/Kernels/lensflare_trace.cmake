slang_add_kernel(lensflare_trace Kernels/lensflare_trace.slang ENTRY lensflare_trace REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(lensflare_preprocess_triangles Kernels/lensflare_trace.slang ENTRY lensflare_preprocess_triangles REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(lensflare_preprocess_reduce Kernels/lensflare_trace.slang ENTRY lensflare_preprocess_reduce REGISTRY NatronGpu FLAGS -fp-mode precise)
