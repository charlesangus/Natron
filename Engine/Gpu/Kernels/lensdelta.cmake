# The lens table's rays in single precision, as differences from each entry's chief ray, and what the
# build fits its kernels from.
slang_add_kernel(lensdelta_coarse Kernels/lensdelta.slang ENTRY lensdelta_coarse REGISTRY NatronGpu)
slang_add_kernel(lensdelta_bounds Kernels/lensdelta.slang ENTRY lensdelta_bounds REGISTRY NatronGpu)
slang_add_kernel(lensdelta_fine Kernels/lensdelta.slang ENTRY lensdelta_fine REGISTRY NatronGpu)
slang_add_kernel(lensdelta_mean Kernels/lensdelta.slang ENTRY lensdelta_mean REGISTRY NatronGpu)
slang_add_kernel(lensdelta_map Kernels/lensdelta.slang ENTRY lensdelta_map REGISTRY NatronGpu)
slang_add_kernel(lensdelta_tail Kernels/lensdelta.slang ENTRY lensdelta_tail REGISTRY NatronGpu)
slang_add_kernel(lensdelta_rings Kernels/lensdelta.slang ENTRY lensdelta_rings REGISTRY NatronGpu)
