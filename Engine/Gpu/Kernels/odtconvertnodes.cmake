# ODT LogConvert's kernel. -fp-mode precise keeps slangc from contracting a * b + c, which the C++
# curves, built with -ffp-contract=off, never fuse.
slang_add_kernel(odtlogconvert_wrapped Kernels/odtconvertnodes.slang ENTRY odtlogconvert_wrapped REGISTRY NatronGpu FLAGS -fp-mode precise)
