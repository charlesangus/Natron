# T4 reference evaluator for ND_noise3d_float, two routes. Needs the MaterialX wheel on sys.path.
#
#   t4_noise.py osl <outdir>    writes <outdir>/noise3d.osl (shader "noise3d", output float "out") and prints
#                               the MaterialX genosl include directory oslc needs
#   t4_noise.py glsl <outdir>   renders the same graph with MaterialXRenderGlsl to a 64x64 float image and
#                               writes <outdir>/noise3d.exr (needs a GL display) and <outdir>/noise3d.frag
#
# Graph: position(object) * SCALE -> noise3d_float(amplitude 1, pivot 0) -> output "out".
import os
import sys

import MaterialX as mx
from MaterialX import PyMaterialXGenShader as mx_gen

SIZE = 64
SCALE = 8.0


def library():
    lib = mx.createDocument()
    search = mx.getDefaultDataSearchPath()
    mx.loadLibraries(mx.getDefaultDataLibraryFolders(), search, lib)
    return lib, search


def graph(lib):
    doc = mx.createDocument()
    doc.setDataLibrary(lib)
    ng = doc.addNodeGraph("NG_t4")
    pos = ng.addNode("position", "pos", "vector3")
    pos.setInputValue("space", "object")
    scaled = ng.addNode("multiply", "scaled", "vector3")
    scaled.setConnectedNode("in1", pos)
    scaled.setInputValue("in2", SCALE)
    noise = ng.addNode("noise3d", "noise", "float")
    noise.setConnectedNode("position", scaled)
    noise.setInputValue("amplitude", 1.0)
    noise.setInputValue("pivot", 0.0)
    out = ng.addOutput("out", "float")
    out.setConnectedNode(noise)
    ok, message = doc.validate()
    if not ok:
        raise RuntimeError("invalid document: " + message)
    print("nodedef", noise.getNodeDef().getName())
    return doc, out


def context_for(generator, search):
    context = mx_gen.GenContext(generator)
    context.registerSourceCodeSearchPath(search)
    return context


def gen_osl(outdir):
    from MaterialX import PyMaterialXGenOsl as mx_osl
    lib, search = library()
    doc, out = graph(lib)
    generator = mx_osl.OslShaderGenerator.create()
    shader = generator.generate("noise3d", out, context_for(generator, search))
    with open(os.path.join(outdir, "noise3d.osl"), "w") as f:
        f.write(shader.getSourceCode(mx_gen.PIXEL_STAGE))
    include = search.find(mx.FilePath("libraries/stdlib/genosl/include"))
    print("include", include.asString())


def glsl(outdir):
    import numpy
    import OpenEXR
    from MaterialX import PyMaterialXGenGlsl as mx_glsl
    from MaterialX import PyMaterialXRender as mx_render
    from MaterialX import PyMaterialXRenderGlsl as mx_render_glsl

    lib, search = library()
    doc, out = graph(lib)
    generator = mx_glsl.GlslShaderGenerator.create()
    shader = generator.generate("noise3d", out, context_for(generator, search))
    with open(os.path.join(outdir, "noise3d.frag"), "w") as f:
        f.write(shader.getSourceCode(mx_gen.PIXEL_STAGE))
    renderer = mx_render_glsl.GlslRenderer.create(SIZE, SIZE, mx_render.BaseType.FLOAT)
    renderer.initialize()
    renderer.setImageHandler(mx_render.ImageHandler.create(mx_render.StbImageLoader.create()))
    renderer.createProgram(shader)
    # Texture-space rendering draws a screen quad, so object-space position spans the quad, not a mesh.
    renderer.renderTextureSpace(mx.Vector2(0, 0), mx.Vector2(1, 1))
    image = renderer.captureImage(None)
    pixels = numpy.zeros((SIZE, SIZE), dtype=numpy.float32)
    for y in range(SIZE):
        for x in range(SIZE):
            pixels[y, x] = image.getTexelColor(x, y)[0]
    print("range %g..%g" % (float(pixels.min()), float(pixels.max())))
    header = {"compression": OpenEXR.ZIP_COMPRESSION, "type": OpenEXR.scanlineimage}
    with OpenEXR.File(header, {"Y": pixels}) as f:
        f.write(os.path.join(outdir, "noise3d.exr"))


if __name__ == "__main__":
    {"osl": gen_osl, "glsl": glsl}[sys.argv[1]](sys.argv[2])
