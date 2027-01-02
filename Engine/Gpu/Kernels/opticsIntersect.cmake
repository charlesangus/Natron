# One surface's intersection in double precision, for the tests that hold opticsTrace.slang to the CPU.
slang_add_kernel(optics_intersect Kernels/opticsIntersect.slang ENTRY optics_intersect FLAGS -fp-mode precise REGISTRY NatronGpu)
