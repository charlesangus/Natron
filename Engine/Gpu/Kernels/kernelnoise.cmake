# The kernel language's fullnoise() as GLSL functions for Engine/Kernel/KernelGpuCodegen.cpp.
# -fp-mode precise matches noisecore's SPIR-V users; slang_add_glsl_functions adds the GLSL
# precise qualifiers it implies.
slang_add_glsl_functions(kernelnoise Kernels/kernelnoise.slang ENTRY kernelnoise_glsl SINK kernelNoiseSink
                         FUNCTION kernelFullNoise NAME kFullNoise FLAGS -fp-mode precise)
