# The lens table's ray sampling, in double precision. -fp-mode precise keeps slangc from contracting
# a * b + c, which the C++ sampler never fuses.
slang_add_kernel(lenstable_chief Kernels/lenstable.slang ENTRY lenstable_chief FLAGS -fp-mode precise REGISTRY NatronGpu)
slang_add_kernel(lenstable_coarse Kernels/lenstable.slang ENTRY lenstable_coarse FLAGS -fp-mode precise REGISTRY NatronGpu)
slang_add_kernel(lenstable_bounds Kernels/lenstable.slang ENTRY lenstable_bounds FLAGS -fp-mode precise REGISTRY NatronGpu)
slang_add_kernel(lenstable_fine Kernels/lenstable.slang ENTRY lenstable_fine FLAGS -fp-mode precise REGISTRY NatronGpu)
