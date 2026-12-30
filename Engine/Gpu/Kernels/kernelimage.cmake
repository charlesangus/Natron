# The image kernel language's filtered reads as GLSL functions for the compute shaders generated from a kernel.
# -fp-mode precise matches resamplecore's SPIR-V users; slang_add_glsl_functions adds the GLSL
# precise qualifiers it implies.
slang_add_glsl_functions(kernelimage Kernels/kernelimage.slang ENTRY kernelimage_glsl SINK kernelImageSink
                         FUNCTION kernelImageSample kernelImageLimit NAME kImageSample kImageLimit RESULT vec4 float
                         SOURCE kernelImageSource SLOT kernelImageSlot FLAGS -fp-mode precise)
