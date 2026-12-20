# Pyro diffusion: the plane copies PyroDiffuse.cpp records around its solves. -fp-mode precise
# matches the other pyro kernels; the copies do no arithmetic.
slang_add_kernel(pyro_diffuse Kernels/pyro_diffuse.slang ENTRY pyro_diffuse REGISTRY NatronGpu FLAGS -fp-mode precise)
