# Pyro collision correction: the pass PyroCollision.cpp records. -fp-mode precise keeps slangc from
# contracting a * b + c, which the C++ never fuses.
slang_add_kernel(pyro_collision_correct Kernels/pyro_collision.slang ENTRY pyro_collision_correct REGISTRY NatronGpu FLAGS -fp-mode precise)
