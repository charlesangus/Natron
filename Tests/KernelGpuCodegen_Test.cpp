/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Kernel/KernelBinding.h"
#include "Engine/Kernel/KernelGpuCodegen.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/Kernel/KernelTypes.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuShaderCompiler.h"

#include "kernelimage_glsl.h"
#include "kernelnoise_glsl.h"
#endif

NATRON_NAMESPACE_USING

namespace {

GeoKernelParameters
testParameters()
{
    GeoKernelParameters parameters;
    GeoKernelParameter amp;
    amp.values = { 2., 0., 0. };
    parameters["amp"] = amp;
    GeoKernelParameter count;
    count.values = { 3., 0., 0. };
    parameters["count"] = count;
    GeoKernelParameter offset;
    offset.components = 3;
    offset.values = { 0.5, -1., 2. };
    parameters["offset"] = offset;
    GeoKernelParameter tagText;
    tagText.kind = GeoKernelParameterKind::eString;
    tagText.string = "x";
    parameters["tag_text"] = tagText;
    return parameters;
}

KernelGpuPlan
planFor(const std::string& source, GeoAttribClassEnum runOver = eGeoAttribClassPoint)
{
    const GeoKernelParameters parameters = testParameters();
    const GeoKernelBinding binding(runOver, &parameters);
    KernelProgram program;
    KernelCompileError error;
    EXPECT_TRUE(kernelCompile(source, binding, program, error)) << source << "\n"
                                                                << error.line << ":" << error.column << ": " << error.message;
    return kernelGpuPlan(program, geoKernelGpuTarget());
}

const char* const kGpuSnippets[] = {
    "@P.y += 1;",
    "if (@ptnum >= 1100 && @ptnum < 1200) @P.y += 1; i@id = 7;",
    "for (int k = 0; k < @ptnum % 7; k++) f@acc += k * 0.5;",
    "int i = 0; while (i < 3) { i++; if (i == 2) break; } i@n = i;",
    "int count = 0; for (int i = 0; i < 10; ++i) { if (i % 2 == 0) continue; count += i; } i@odd = count;",
    "float n = noise(@P * 4); vector r = rand(@ptnum); @Cd = r * n;",
    "v@c = noise(@P); f@s = noise(@P.x); f@r = rand(@P.x);",
    "vector4 q = quaternion(radians(45), {0, 1, 0}); @orient = q; @N = qrotate(q, @N);",
    "matrix m = ident(); m = transpose(m) * invert(m); f@det = determinant(m);",
    "@P.x = ch(\"amp\") * @P.x + chi(\"count\"); @P += chv(\"offset\"); i@n = npoints(0); f@t = @Time + @Frame + @numpt;",
    "int a = @ptnum - 500; i@q = a / 7; i@r = a % 7; i@s = a << 3; i@t = a >> 2; int z = @ptnum * 0; i@u = a / z;",
    "f@m = @P.x % 1.5; f@r = round(@P.y); f@a = atan2(@P.y, @P.x); f@p = pow(@P.x, 1.5); f@l = log10(abs(@P.x) + 1);",
    "int i = @ptnum; @Cd[i % 3] = 1; @a = @P[i % 3] + getcomp(@P, 1);",
};

struct CpuOnlyCase {
    const char* source;
    const char* name;
};

const CpuOnlyCase kCpuOnly[] = {
    { "addpoint(0, {0, 0, 0});", "addpoint" },
    { "i@near = nearpoint(0, @P);", "nearpoint" },
    { "@P = v@opinput1_P;", "@opinput1_P" },
    { "s@name = \"a\";", "@name" },
    { "i@x = strlen(chs(\"tag_text\"));", "chs" },
    { "float vals[] = {1, 2, 3}; float sum = 0; foreach (float v; vals) sum += v; @sum = sum;", "array" },
    { "vector p = point(0, \"P\", 0); f@y = p.y;", "point" },
};

const char* const kInterface = R"GLSL(#version 460
layout(local_size_x = 64) in;
layout(std430, set = 0, binding = 0) buffer Data { uint w[]; } data;
layout(std430, set = 0, binding = 1) readonly buffer Uniforms { uint w[]; } uni;
layout(std430, set = 0, binding = 2) buffer Status { uint runaway; } status;
layout(push_constant) uniform Push { uint first; uint count; uint stride; uint jumpBudget; } push;
)GLSL";

const char* const kStraightMain = R"GLSL(void main()
{
uint e = push.first + gl_GlobalInvocationID.x;
if (e >= push.count) {
return;
}
precise float f0 = 0.0;
precise float f1 = 0.0;
precise float f2 = 0.0;
precise float f3 = 0.0;
precise float f4 = 0.0;
int i0 = 1;
int i1 = 0;
f3 = 1.00000000e+00;
f0 = uintBitsToFloat(data.w[0u * push.stride + e]);
f1 = uintBitsToFloat(data.w[1u * push.stride + e]);
f2 = uintBitsToFloat(data.w[2u * push.stride + e]);
int pc = 1;
uint jumps = 0u;
while (pc >= 0) {
switch (pc) {
case 1: {
f1 = f1 + f3;
pc = 2;
break;
}
default:
pc = -1;
break;
}
}
data.w[0u * push.stride + e] = floatBitsToUint(f0);
data.w[1u * push.stride + e] = floatBitsToUint(f1);
data.w[2u * push.stride + e] = floatBitsToUint(f2);
}
)GLSL";

const char* const kLoopMain = R"GLSL(void main()
{
uint e = push.first + gl_GlobalInvocationID.x;
if (e >= push.count) {
return;
}
precise float f0 = 0.0;
precise float f1 = 0.0;
precise float f2 = 0.0;
precise float f3 = 0.0;
precise float f4 = 0.0;
int i0 = 1;
int i1 = 0;
int i2 = 0;
int i3 = 0;
int i4 = 0;
int i5 = 0;
int i6 = 0;
int i7 = 0;
int i8 = 0;
int i9 = 0;
int i10 = 0;
i1 = 0;
i5 = 7;
i9 = 1;
i4 = int(data.w[0u * push.stride + e]);
f0 = uintBitsToFloat(data.w[1u * push.stride + e]);
int pc = 4;
uint jumps = 0u;
while (pc >= 0) {
switch (pc) {
case 4: {
i2 = i1;
i3 = i0;
pc = 6;
break;
}
case 6: {
i6 = kIMod(i4, i5);
i7 = (i2 < i6) ? 1 : 0;
i3 = (i3 != 0 && i7 != 0) ? 1 : 0;
if (i3 == 0) {
pc = 19;
} else {
pc = 10;
}
break;
}
case 10: {
i8 = i3;
if (i8 != 0) {
f1 = uintBitsToFloat(uni.w[0]);
}
f2 = float(i2);
f3 = f2 * f1;
f4 = f0 + f3;
f0 = (i8 != 0) ? f4 : f0;
i10 = i2 + i9;
i2 = (i3 != 0) ? i10 : i2;
if (++jumps > push.jumpBudget) { status.runaway = 1u; return; }
pc = 6;
break;
}
default:
pc = -1;
break;
}
}
data.w[1u * push.stride + e] = floatBitsToUint(f0);
}
)GLSL";

// 64-bit FNV-1a, which covers the helper functions without spelling them out here.
std::uint64_t
textHash(const std::string& text)
{
    std::uint64_t h = 0xcbf29ce484222325u;
    for (const char c : text) {
        h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3u;
    }
    return h;
}

std::string
mainOf(const std::string& source)
{
    const std::size_t at = source.find("void main()");
    return at == std::string::npos ? std::string() : source.substr(at);
}

bool
contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

// A small image context: @P and @ix, the vector4 @rgba, and float attributes under any other name.
class PixelBinding : public KernelBinding {
public:
    enum Builtin {
        eP,
        eIx,
    };
    enum Function {
        ePick,
        eNoForm,
        ePicky,
        eRefused,
    };

    std::optional<KernelVariable> builtinVariable(std::string_view name) const override
    {
        KernelVariable v;
        v.kind = KernelVariableKind::eBuiltin;
        v.readOnly = true;
        if (name == "P") {
            v.id = eP;
            v.type = KernelType(KernelBaseType::eVector);
            return v;
        }
        if (name == "ix") {
            v.id = eIx;
            v.type = KernelType(KernelBaseType::eInt);
            return v;
        }
        return std::nullopt;
    }

    std::optional<KernelType> attributeType(std::string_view name, std::int32_t /*input*/) const override
    {
        return KernelType(name == "rgba" ? KernelBaseType::eVector4 : KernelBaseType::eFloat);
    }

    KernelBindResult bindAttribute(const KernelAttributeRequest& request) const override
    {
        KernelVariable v;
        v.type = request.type;
        KernelBindResult result;
        result.variable = v;
        return result;
    }

    void functions(std::string_view name, std::vector<KernelFunctionSignature>& overloads) const override
    {
        const KernelType f(KernelBaseType::eFloat);
        const auto add = [&](const char* fn, std::int32_t id, KernelType result, std::vector<KernelParameter> params) {
            if (name == fn) {
                KernelFunctionSignature s;
                s.name = fn;
                s.id = id;
                s.result = result;
                s.params = std::move(params);
                overloads.push_back(s);
            }
        };
        add("pick", ePick, KernelType(KernelBaseType::eVector4),
            { { KernelType(KernelBaseType::eInt), true }, { KernelType(KernelBaseType::eString), true }, { KernelType(KernelBaseType::eVector) } });
        add("noform", eNoForm, f, { { f } });
        add("picky", ePicky, f, { { f } });
        add("refused", eRefused, f, { { f } });
    }
};

class PixelTarget : public KernelGpuTarget {
public:
    KernelGpuForm bindingForm(const KernelProgramBinding& /*binding*/, std::string* /*why*/) const override
    {
        return KernelGpuForm::ePerElement;
    }

    KernelGpuForm functionForm(const KernelProgramFunction& function) const override
    {
        return function.signature.id == PixelBinding::eNoForm ? KernelGpuForm::eUnsupported : KernelGpuForm::ePerElement;
    }

    std::string bufferDeclarations() const override
    {
        return "layout(std430, set = 0, binding = 0) writeonly buffer Destination { float v[]; } dst;\n"
               "layout(std430, set = 0, binding = 3) readonly buffer Source { float v[]; } src;\n";
    }

    std::string pushMembers() const override
    {
        return "int x1; int y1; ";
    }

    std::string helperFunctions() const override
    {
        return "vec4 pickPixel(int slot, vec2 at)\n{\nint o = 4 * (int(floor(at.y)) * int(push.stride) + int(floor(at.x)));\n"
               "return slot == 1 ? vec4(src.v[o], src.v[o + 1], src.v[o + 2], src.v[o + 3]) : vec4(0.0);\n}\n";
    }

    std::string mainHead() const override
    {
        return "ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);\nif (pixel.x >= int(push.stride)) {\nreturn;\n}\n"
               "int at = 4 * (pixel.y * int(push.stride) + pixel.x);\n";
    }

    std::string loadValue(std::size_t /*index*/, const KernelGpuColumn& column, const KernelProgramBinding& binding) const override
    {
        if (binding.variable.kind == KernelVariableKind::eBuiltin) {
            if (binding.variable.id == PixelBinding::eIx) {
                return "push.x1 + pixel.x";
            }
            static const char* const position[] = { "float(push.x1 + pixel.x) + 0.5", "float(push.y1 + pixel.y) + 0.5", "0.0" };
            return position[column.component];
        }
        return binding.name == "rgba" ? "src.v[at + " + std::to_string(column.component) + "]" : "0.0";
    }

    std::string storeStatement(std::size_t /*index*/, const KernelGpuColumn& column, const KernelProgramBinding& binding,
                               const std::string& value) const override
    {
        return binding.name == "rgba" ? "dst.v[at + " + std::to_string(column.component) + "] = " + value + ";\n" : std::string();
    }

    bool callText(const KernelGpuCall& call, std::string& out, std::string* why) const override
    {
        if (call.function.signature.id == PixelBinding::ePicky) {
            *why = "needs a finite argument";
            return false;
        }
        if (call.function.signature.id != PixelBinding::ePick) {
            return KernelGpuTarget::callText(call, out, why);
        }
        EXPECT_EQ(KernelOp::eCall, call.instruction.op);
        EXPECT_EQ(call.program.functions[std::size_t(call.instruction.imm)].signature.name, call.function.signature.name);
        results = call.results;
        arguments = call.arguments;
        if (call.results.size() != 4 || call.arguments.size() != 5) {
            return false;
        }
        out += "vec4 s = pickPixel(" + std::to_string(call.arguments[0].literal.intValue) + ", vec2(" + call.arguments[2].name + ", "
            + call.arguments[3].name + "));\n";
        for (std::size_t c = 0; c < 4; ++c) {
            out += call.results[c] + " = s[" + std::to_string(c) + "];\n";
        }
        return true;
    }

    // What the last pick() call was given.
    mutable std::vector<std::string> results;
    mutable std::vector<KernelGpuArgument> arguments;
};

#ifdef NATRON_HAVE_GPU
// PixelTarget with pick() reading its source through kernelimage.slang's functions.
class SampledPixelTarget : public PixelTarget {
public:
    std::string helperFunctions() const override
    {
        return std::string(kernelimage_glsl)
            + "float kImageWord(uint index)\n{\nfloat v = 0.0;\nswitch (kImageSlot) {\ncase 1u:\nv = src.v[index];\nbreak;\n}\nreturn v;\n}\n";
    }

    bool callText(const KernelGpuCall& call, std::string& out, std::string* why) const override
    {
        if (call.function.signature.id != PixelBinding::ePick) {
            return PixelTarget::callText(call, out, why);
        }
        const std::string x = "kImageLimit(float(push.x1 + pixel.x) + 0.5, 2.0, 1u, " + call.arguments[2].name + ")";
        const std::string y = "kImageLimit(float(push.y1 + pixel.y) + 0.5, 2.0, 1u, " + call.arguments[3].name + ")";
        out += "vec4 s = kImageSample(" + std::to_string(call.arguments[0].literal.intValue)
            + "u, ivec4(push.x1, push.y1, push.x1 + int(push.stride), push.y1 + 64), 0u, 4u * push.stride, 4u, " + x + ", " + y
            + ", 3u, 4, 0.0, 0.5, 1u);\n";
        for (std::size_t c = 0; c < 4; ++c) {
            out += call.results[c] + " = s[" + std::to_string(c) + "];\n";
        }
        return true;
    }
};
#endif

KernelGpuPlan
pixelPlan(const std::string& source, const PixelTarget& target)
{
    KernelProgram program;
    KernelCompileError error;
    EXPECT_TRUE(kernelCompile(source, PixelBinding(), program, error)) << source << "\n"
                                                                       << error.line << ":" << error.column << ": " << error.message;
    return kernelGpuPlan(program, target);
}

void
expectCompiles([[maybe_unused]] const std::string& source)
{
#ifdef NATRON_HAVE_GPU
    const std::shared_ptr<const gpu::ShaderCompileResult> compiled = gpu::compileGlsl(source, gpu::ShaderStage::Compute, "main");
    ASSERT_NE(nullptr, compiled.get());
    EXPECT_TRUE(compiled->ok) << compiled->log << "\n"
                              << source;
#endif
}

} // namespace

TEST(KernelGpuCodegenTest, GeometrySourceIsUnchanged)
{
    const struct {
        const char* source;
        const char* main;
        std::uint64_t hash;
    } cases[] = {
        { "@P.y += 1;", kStraightMain, 0x6ffad79324e1266fu },
        { "for (int k = 0; k < @ptnum % 7; k++) f@acc += k * ch(\"amp\");", kLoopMain, 0xcc2c2e7029ebc8bcu },
    };
    for (const auto& c : cases) {
        const KernelGpuPlan plan = planFor(c.source);
        ASSERT_TRUE(plan.runsOnGpu()) << c.source << ": " << plan.cpuOnlyReason;
        const std::string head(kInterface);
        EXPECT_EQ(head, plan.source.substr(0, head.size())) << c.source;
        EXPECT_EQ(std::string(c.main), mainOf(plan.source)) << c.source;
#ifdef NATRON_HAVE_GPU
        // slangc writes this header, so a hash that covered it would change with slangc's version.
        ASSERT_FALSE(contains(plan.source, kernelnoise_glsl)) << c.source;
#endif
        EXPECT_EQ(c.hash, textHash(plan.source)) << c.source << "\n"
                                                 << plan.source;
        expectCompiles(plan.source);
    }
}

TEST(KernelGpuCodegenTest, ATargetSuppliesLoadsAndStores)
{
    const PixelTarget target;
    const KernelGpuPlan plan = pixelPlan("@rgba *= @P.x + @ix; f@dropped = @P.y;", target);
    ASSERT_TRUE(plan.runsOnGpu()) << plan.cpuOnlyReason;
    const std::string body = mainOf(plan.source);
    EXPECT_TRUE(contains(plan.source, "buffer Destination { float v[]; } dst;\n")) << plan.source;
    EXPECT_FALSE(contains(plan.source, "buffer Data")) << plan.source;
    EXPECT_FALSE(contains(plan.source, "data.w[")) << plan.source;
    EXPECT_FALSE(contains(plan.source, "push.first")) << plan.source;
    EXPECT_TRUE(contains(plan.source, "uint jumpBudget; int x1; int y1; } push;\n")) << plan.source;
    EXPECT_TRUE(contains(plan.source, "binding = 1) readonly buffer Uniforms")) << plan.source;
    EXPECT_TRUE(contains(plan.source, "binding = 2) buffer Status")) << plan.source;
    EXPECT_EQ(0u, body.find("void main()\n{\nivec2 pixel = ")) << body;
    EXPECT_LT(plan.source.find("vec4 pickPixel("), plan.source.find("void main()"));

    int rgba = 0;
    int dropped = 0;
    for (const KernelGpuColumn& c : plan.columns) {
        const std::string reg = (c.bank == KernelBank::eInt ? "i" : "f") + std::to_string(c.reg);
        const std::string load = "\n" + reg + " = src.v[at + " + std::to_string(c.component) + "];\n";
        const std::string store = "\ndst.v[at + " + std::to_string(c.component) + "] = " + reg + ";\n";
        if (c.load && c.store) {
            ++rgba;
            EXPECT_TRUE(contains(body, load)) << load << body;
            EXPECT_TRUE(contains(body, store)) << store << body;
        } else if (c.store) {
            ++dropped;
            EXPECT_FALSE(contains(body, "] = " + reg + ";")) << body;
        } else if (c.bank == KernelBank::eInt) {
            EXPECT_TRUE(contains(body, "\n" + reg + " = push.x1 + pixel.x;\n")) << body;
        } else if (c.component == 0) {
            EXPECT_TRUE(contains(body, "\n" + reg + " = float(push.x1 + pixel.x) + 0.5;\n")) << body;
        }
    }
    EXPECT_EQ(4, rgba);
    EXPECT_EQ(1, dropped);
    expectCompiles(plan.source);
}

TEST(KernelGpuCodegenTest, APerElementFunctionUsesTheTargetsCall)
{
    const PixelTarget target;
    const KernelGpuPlan plan = pixelPlan(
        "vector4 sum = 0; for (int k = 0; k < 3; k++) { if (@ix > k) sum += pick(1, \"matte\", @P + k); } @rgba = sum;", target);
    ASSERT_TRUE(plan.runsOnGpu()) << plan.cpuOnlyReason;
    EXPECT_TRUE(plan.uniforms.empty());
    ASSERT_EQ(4u, target.results.size());
    ASSERT_EQ(5u, target.arguments.size());
    EXPECT_EQ(KernelBaseType::eInt, target.arguments[0].literal.type);
    EXPECT_EQ(1, target.arguments[0].literal.intValue);
    EXPECT_EQ(KernelBaseType::eString, target.arguments[1].literal.type);
    EXPECT_EQ("matte", target.arguments[1].literal.text);
    EXPECT_TRUE(target.arguments[1].name.empty());
    for (std::size_t k = 2; k < 5; ++k) {
        EXPECT_EQ(KernelBaseType::eVoid, target.arguments[k].literal.type) << k;
        EXPECT_EQ('f', target.arguments[k].name[0]) << k;
    }
    const std::string call = " != 0) {\nvec4 s = pickPixel(1, vec2(" + target.arguments[2].name + ", " + target.arguments[3].name + "));\n"
        + target.results[0] + " = s[0];\n" + target.results[1] + " = s[1];\n" + target.results[2] + " = s[2];\n" + target.results[3]
        + " = s[3];\n}\n";
    EXPECT_TRUE(contains(plan.source, call)) << call << plan.source;
    EXPECT_TRUE(contains(plan.source, "status.runaway = 1u")) << plan.source;
    expectCompiles(plan.source);
}

TEST(KernelGpuCodegenTest, AFunctionWithoutAFormNamesItself)
{
    const struct {
        const char* source;
        const char* name;
        const char* reason;
    } cases[] = {
        { "@rgba *= noform(@P.x);", "noform", "noform() has no GPU form" },
        { "@rgba *= picky(@P.x);", "picky", "picky(): needs a finite argument" },
        { "@rgba *= refused(@P.x);", "refused", "refused() has no GPU form" },
    };
    const PixelTarget target;
    for (const auto& c : cases) {
        const KernelGpuPlan plan = pixelPlan(c.source, target);
        EXPECT_FALSE(plan.runsOnGpu()) << c.source;
        EXPECT_EQ(std::string(c.name), plan.cpuOnlyName) << c.source;
        EXPECT_EQ(std::string(c.reason), plan.cpuOnlyReason) << c.source;
        EXPECT_TRUE(plan.source.empty()) << c.source;
    }
}

TEST(KernelGpuCodegenTest, ReferenceSnippetsLowerToGlsl)
{
    for (const char* source : kGpuSnippets) {
        const KernelGpuPlan plan = planFor(source);
        ASSERT_TRUE(plan.runsOnGpu()) << source << ": " << plan.cpuOnlyReason;
        EXPECT_FALSE(plan.source.empty()) << source;
        EXPECT_FALSE(plan.columns.empty()) << source;
#ifdef NATRON_HAVE_GPU
        const std::shared_ptr<const gpu::ShaderCompileResult> compiled = gpu::compileGlsl(plan.source, gpu::ShaderStage::Compute, "main");
        ASSERT_NE(nullptr, compiled.get());
        EXPECT_TRUE(compiled->ok) << source << "\n"
                                  << compiled->log << "\n"
                                  << plan.source;
        EXPECT_FALSE(compiled->spirv.empty()) << source;
#endif
    }
}

#ifdef NATRON_HAVE_GPU
TEST(KernelGpuCodegenTest, FullNoiseLowersToGlsl)
{
    const char* const sources[] = {
        "f@n = fullnoise(@P);",
        "v@Cd = fullnoise(@P, 3, 7, 2, 5, 2.5, 0.4, 0.2, 1, 5, 0.8, 0.3, 2, 0.5, 1.5);",
        "int t = @ptnum % 5; f@a = fullnoise(@P, t, @ptnum, 1.0, 3.9) + fullnoise(@P.x);",
        "vector v = @P; v = fullnoise(v, 1); @P = v;",
    };
    for (const char* source : sources) {
        const KernelGpuPlan plan = planFor(source);
        ASSERT_TRUE(plan.runsOnGpu()) << source << ": " << plan.cpuOnlyReason;
        EXPECT_NE(std::string::npos, plan.source.find("kFullNoise(")) << source;
        const std::shared_ptr<const gpu::ShaderCompileResult> compiled = gpu::compileGlsl(plan.source, gpu::ShaderStage::Compute, "main");
        ASSERT_NE(nullptr, compiled.get());
        EXPECT_TRUE(compiled->ok) << source << "\n"
                                  << compiled->log;
    }
}

// The image helpers go through a target's hooks, alone and next to the noise functions, whose header
// comes from the same generator and must not define the same names.
TEST(KernelGpuCodegenTest, ImageSampleHelpersLowerToGlsl)
{
    const SampledPixelTarget target;
    for (const char* source : { "@rgba = pick(1, \"matte\", @P);", "@rgba = pick(1, \"matte\", @P + fullnoise(@P));" }) {
        const KernelGpuPlan plan = pixelPlan(source, target);
        ASSERT_TRUE(plan.runsOnGpu()) << source << ": " << plan.cpuOnlyReason;
        EXPECT_TRUE(contains(mainOf(plan.source), "kImageSample(1u, ")) << source;
        expectCompiles(plan.source);
    }
}

TEST(KernelGpuCodegenTest, CurlNoiseLowersToGlsl)
{
    const char* const sources[] = {
        "v@c = curlnoise(@P);",
        "v@c = curlnoise(@P.x, 2);",
        "v@c = curlnoise(set(@P.x, @P.y), 3, 2.5);",
        "v@c = curlnoise(set(@P.x, @P.y, @P.z, @Time), @ptnum % 5, 1.9, 0.4);",
        "vector v = @P; v = curlnoise(v) + fullnoise(v, 1); @P = v;",
    };
    for (const char* source : sources) {
        const KernelGpuPlan plan = planFor(source);
        ASSERT_TRUE(plan.runsOnGpu()) << source << ": " << plan.cpuOnlyReason;
        EXPECT_NE(std::string::npos, plan.source.find("kCurlNoise(")) << source;
        const std::shared_ptr<const gpu::ShaderCompileResult> compiled = gpu::compileGlsl(plan.source, gpu::ShaderStage::Compute, "main");
        ASSERT_NE(nullptr, compiled.get());
        EXPECT_TRUE(compiled->ok) << source << "\n"
                                  << compiled->log;
    }
}
#endif

TEST(KernelGpuCodegenTest, UnsupportedBuiltinsNameThemselves)
{
    for (const CpuOnlyCase& c : kCpuOnly) {
        const KernelGpuPlan plan = planFor(c.source);
        EXPECT_FALSE(plan.runsOnGpu()) << c.source;
        EXPECT_EQ(std::string(c.name), plan.cpuOnlyName) << c.source << ": " << plan.cpuOnlyReason;
        EXPECT_NE(std::string::npos, plan.cpuOnlyReason.find(c.name)) << c.source << ": " << plan.cpuOnlyReason;
        EXPECT_TRUE(plan.source.empty()) << c.source;
    }
}

TEST(KernelGpuCodegenTest, ADictProgramRunsOnTheCpuAndSaysWhy)
{
    const struct {
        const char* source;
        const char* name;
    } cases[] = {
        { "d@meta = setkey(d@meta, \"k\", 1); @P.y += 1;", "@meta" },
        { "@P.y += 1; i@n = getint(d@meta, \"k\", 0);", "@meta" },
        { "dict d = setkey(dict(), \"k\", 2); @P.y += getint(d, \"k\", 0);", "dict" },
    };
    for (const auto& c : cases) {
        const KernelGpuPlan plan = planFor(c.source);
        EXPECT_FALSE(plan.runsOnGpu()) << c.source;
        EXPECT_EQ(std::string(c.name), plan.cpuOnlyName) << c.source << ": " << plan.cpuOnlyReason;
        EXPECT_NE(std::string::npos, plan.cpuOnlyReason.find("dict values have no GPU form")) << c.source << ": " << plan.cpuOnlyReason;
        EXPECT_TRUE(plan.source.empty()) << c.source;
    }
}

TEST(KernelGpuCodegenTest, ChannelValuesAndCountsBecomeUniforms)
{
    const KernelGpuPlan plan = planFor("@P.x = ch(\"amp\") * @P.x + @numpt;");
    ASSERT_TRUE(plan.runsOnGpu()) << plan.cpuOnlyReason;
    bool call = false;
    bool binding = false;
    for (const KernelGpuUniform& u : plan.uniforms) {
        call = call || u.instruction >= 0;
        binding = binding || u.binding >= 0;
    }
    EXPECT_TRUE(call);
    EXPECT_TRUE(binding);
}

TEST(KernelGpuCodegenTest, OnlyWrittenColumnsAreStored)
{
    const KernelGpuPlan plan = planFor("f@out = @P.x * 2;");
    ASSERT_TRUE(plan.runsOnGpu()) << plan.cpuOnlyReason;
    int loads = 0;
    int stores = 0;
    for (const KernelGpuColumn& c : plan.columns) {
        loads += c.load;
        stores += c.store;
    }
    EXPECT_EQ(3, loads);
    EXPECT_EQ(1, stores);
}
