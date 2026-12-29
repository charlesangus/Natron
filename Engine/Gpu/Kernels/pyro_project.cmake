# Pyro advection-reflection and hourglass filtering: the passes PyroProject.cpp records. -fp-mode precise
# keeps slangc from contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_project_reflect Kernels/pyro_project.slang ENTRY pyro_project_reflect REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_project_strength Kernels/pyro_project.slang ENTRY pyro_project_strength REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_project_strength_guide Kernels/pyro_project.slang ENTRY pyro_project_strength_guide REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_project_laplacian Kernels/pyro_project.slang ENTRY pyro_project_laplacian REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(pyro_project_hourglass Kernels/pyro_project.slang ENTRY pyro_project_hourglass REGISTRY NatronGpu FLAGS -fp-mode precise)
