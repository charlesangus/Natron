# ODT OpenDRT's kernel. -fp-mode precise keeps slangc from contracting a * b + c, which the C++
# render, built with -ffp-contract=off, never fuses.
slang_add_kernel(odtopendrt_wrapped Kernels/odtopendrt.slang ENTRY odtopendrt_wrapped REGISTRY NatronGpu FLAGS -fp-mode precise)
