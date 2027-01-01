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

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Kernel/KernelBinding.h"
#include "Engine/Kernel/KernelParser.h"

NATRON_NAMESPACE_USING

namespace {

class FakeBinding : public KernelBinding {
public:
    mutable std::vector<KernelAttributeRequest> requests;

    std::optional<KernelVariable> builtinVariable(std::string_view name) const override
    {
        KernelVariable v;
        v.kind = KernelVariableKind::eBuiltin;
        v.readOnly = true;
        if (name == "ptnum" || name == "primnum" || name == "vtxnum" || name == "numpt") {
            v.type = KernelType(KernelBaseType::eInt);
            return v;
        }
        if (name == "Frame" || name == "Time") {
            v.type = KernelType(KernelBaseType::eFloat);
            return v;
        }
        return std::nullopt;
    }

    KernelBindResult bindAttribute(const KernelAttributeRequest& request) const override
    {
        requests.push_back(request);
        KernelBindResult result;
        if (request.name == "missing") {
            result.error = "no attribute 'missing' here";
            return result;
        }
        KernelVariable v;
        v.id = static_cast<std::int32_t>(requests.size());
        v.type = request.type;
        v.readOnly = request.input > 0;
        result.variable = v;
        return result;
    }

    void functions(std::string_view name, std::vector<KernelFunctionSignature>& overloads) const override
    {
        const KernelType i(KernelBaseType::eInt);
        const KernelType s(KernelBaseType::eString);
        if (name == "point") {
            for (KernelBaseType result : { KernelBaseType::eFloat, KernelBaseType::eVector }) {
                KernelFunctionSignature sig;
                sig.name = "point";
                sig.result = KernelType(result);
                sig.params = { { i, false }, { s, true }, { i, false } };
                sig.id = result == KernelBaseType::eFloat ? 0 : 1;
                overloads.push_back(sig);
            }
        } else if (name == "addpoint") {
            KernelFunctionSignature sig;
            sig.name = "addpoint";
            sig.result = i;
            sig.params = { { i, false }, { KernelType(KernelBaseType::eVector), false } };
            sig.sideEffects = true;
            sig.id = 2;
            overloads.push_back(sig);
        } else if (name == "probe") {
            KernelFunctionSignature sig;
            sig.name = "probe";
            sig.result = i;
            KernelParameter count { i, false };
            count.output = true;
            KernelParameter direction { KernelType(KernelBaseType::eVector), false };
            direction.output = true;
            sig.params = { { i, true }, { KernelType(KernelBaseType::eVector), false }, count, direction };
            sig.id = 3;
            overloads.push_back(sig);
        }
    }
};

struct Compiled {
    bool ok = false;
    KernelProgram program;
    KernelCompileError error;
    FakeBinding binding;
};

void
compile(std::string_view source, Compiled& out)
{
    out.ok = kernelCompile(source, out.binding, out.program, out.error);
}

std::vector<KernelOp>
bodyOps(const KernelProgram& program)
{
    std::vector<KernelOp> ops;
    for (std::size_t pc = program.prologueSize; pc < program.instructions.size(); ++pc) {
        ops.push_back(program.instructions[pc].op);
    }
    return ops;
}

std::size_t
countOps(const KernelProgram& program, KernelOp op)
{
    std::size_t n = 0;
    for (const KernelInstruction& in : program.instructions) {
        n += in.op == op ? 1 : 0;
    }
    return n;
}

// Expects source to fail at the 1-based line, and at the column where marker starts on that line.
void
expectError(const std::string& source, int line, std::string_view marker, std::string_view message)
{
    Compiled c;
    compile(source, c);
    ASSERT_FALSE(c.ok) << source;
    std::size_t lineStart = 0;
    for (int l = 1; l < line; ++l) {
        lineStart = source.find('\n', lineStart) + 1;
    }
    const std::size_t at = source.find(marker, lineStart);
    ASSERT_NE(std::string::npos, at) << marker;
    EXPECT_EQ(line, c.error.line) << source << "\n"
                                  << c.error.message;
    EXPECT_EQ(static_cast<int>(at - lineStart) + 1, c.error.column) << source << "\n"
                                                                    << c.error.message;
    EXPECT_NE(std::string::npos, c.error.message.find(message)) << c.error.message;
}

// The registers holding, at the end of a program that only moves values after the instruction at
// pc, the value register src held there. mov is the move opcode of src's bank.
std::vector<std::int32_t>
copiesAfter(const KernelProgram& program, std::size_t pc, KernelOp mov, std::int32_t src)
{
    std::vector<std::int32_t> holding { src };
    const auto holds = [&](std::int32_t r) { return std::find(holding.begin(), holding.end(), r) != holding.end(); };
    for (std::size_t k = pc + 1; k < program.instructions.size(); ++k) {
        const KernelInstruction& in = program.instructions[k];
        if (in.op != mov) {
            continue;
        }
        if (holds(in.a)) {
            if (!holds(in.d)) {
                holding.push_back(in.d);
            }
        } else {
            holding.erase(std::remove(holding.begin(), holding.end(), in.d), holding.end());
        }
    }
    return holding;
}

std::vector<std::string>
readIncludeLines(const std::filesystem::path& path)
{
    std::vector<std::string> includes;
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line)) {
        if (line.find("#include") != std::string::npos) {
            includes.push_back(line);
        }
    }
    return includes;
}

} // anonymous namespace

TEST(KernelParserTest, ComponentCompoundAssignIsOneVectorWrite)
{
    Compiled c;
    compile("@P.y += 1;", c);
    ASSERT_TRUE(c.ok) << c.error.message;

    const KernelProgramBinding* p = c.program.findBinding("P");
    ASSERT_NE(nullptr, p);
    EXPECT_EQ(KernelType(KernelBaseType::eVector), p->type);
    EXPECT_EQ(KernelVariableKind::eAttribute, p->variable.kind);
    ASSERT_EQ(3u, p->registers.size());
    EXPECT_TRUE(p->read);
    EXPECT_TRUE(p->written);
    EXPECT_TRUE(p->needsGather);

    ASSERT_EQ(1u, c.binding.requests.size());
    EXPECT_EQ("P", c.binding.requests[0].name);
    EXPECT_FALSE(c.binding.requests[0].typeExplicit);
    EXPECT_TRUE(c.binding.requests[0].write);

    ASSERT_EQ(1u, c.program.prologueSize);
    const KernelInstruction& one = c.program.instructions[0];
    EXPECT_EQ(KernelOp::eFConst, one.op);
    EXPECT_EQ(1.f, one.fimm);

    ASSERT_EQ(std::vector<KernelOp> { KernelOp::eFAdd }, bodyOps(c.program));
    const KernelInstruction& add = c.program.instructions[1];
    EXPECT_EQ(p->registers[1], add.d);
    EXPECT_EQ(p->registers[1], add.a);
    EXPECT_EQ(one.d, add.b);
}

TEST(KernelParserTest, WholeWriteNeedsNoGather)
{
    Compiled c;
    compile("@Cd = {1, 0, 0};", c);
    ASSERT_TRUE(c.ok) << c.error.message;
    const KernelProgramBinding* cd = c.program.findBinding("Cd");
    ASSERT_NE(nullptr, cd);
    EXPECT_EQ(KernelType(KernelBaseType::eVector), cd->type);
    EXPECT_TRUE(cd->written);
    EXPECT_FALSE(cd->read);
    EXPECT_FALSE(cd->needsGather);
    EXPECT_EQ(2u, c.program.prologueSize);
    EXPECT_EQ((std::vector<KernelOp> { KernelOp::eFMov, KernelOp::eFMov, KernelOp::eFMov }), bodyOps(c.program));
}

TEST(KernelParserTest, BuiltinsAndPrefixedBindings)
{
    Compiled c;
    compile("f@x = @ptnum * 2;", c);
    ASSERT_TRUE(c.ok) << c.error.message;
    const KernelProgramBinding* ptnum = c.program.findBinding("ptnum");
    ASSERT_NE(nullptr, ptnum);
    EXPECT_EQ(KernelVariableKind::eBuiltin, ptnum->variable.kind);
    EXPECT_EQ(KernelType(KernelBaseType::eInt), ptnum->type);
    EXPECT_TRUE(ptnum->read);
    EXPECT_FALSE(ptnum->written);

    const KernelProgramBinding* x = c.program.findBinding("x");
    ASSERT_NE(nullptr, x);
    EXPECT_EQ(KernelType(KernelBaseType::eFloat), x->type);
    EXPECT_TRUE(x->written);
    EXPECT_FALSE(x->needsGather);
    ASSERT_EQ(1u, c.binding.requests.size());
    EXPECT_TRUE(c.binding.requests[0].typeExplicit);

    EXPECT_EQ((std::vector<KernelOp> { KernelOp::eIMul, KernelOp::eI2F }), bodyOps(c.program));
    EXPECT_EQ(x->registers[0], c.program.instructions.back().d);
}

TEST(KernelParserTest, KnownNamesAndOtherInputs)
{
    Compiled c;
    compile("@P.x = @opinput1_P.x; @id = 3; @orient = {0, 0, 0, 1}; s@name = \"a\"; @mass = 2;", c);
    ASSERT_TRUE(c.ok) << c.error.message;
    const KernelProgramBinding* other = c.program.findBinding("P", 1);
    ASSERT_NE(nullptr, other);
    EXPECT_EQ(KernelType(KernelBaseType::eVector), other->type);
    EXPECT_TRUE(other->read);
    EXPECT_FALSE(other->written);
    EXPECT_EQ(KernelType(KernelBaseType::eInt), c.program.findBinding("id")->type);
    EXPECT_EQ(KernelType(KernelBaseType::eVector4), c.program.findBinding("orient")->type);
    EXPECT_EQ(KernelType(KernelBaseType::eString), c.program.findBinding("name")->type);
    EXPECT_EQ(KernelType(KernelBaseType::eFloat), c.program.findBinding("mass")->type);
}

TEST(KernelParserTest, IfElseRunsBothBranchesUnderMasks)
{
    Compiled c;
    compile("if (@P.y > 0) @P.y = 0; else @P.y = 1;", c);
    ASSERT_TRUE(c.ok) << c.error.message;
    const std::vector<KernelOp> expected { KernelOp::eFGt, KernelOp::eIAnd, KernelOp::eIAndNot,
                                           KernelOp::eJumpIfNone, KernelOp::eFSel, KernelOp::eJumpIfNone,
                                           KernelOp::eFSel };
    ASSERT_EQ(expected, bodyOps(c.program));
    const std::size_t first = c.program.prologueSize + 3;
    const std::size_t second = c.program.prologueSize + 5;
    EXPECT_EQ(static_cast<std::int32_t>(second), c.program.instructions[first].imm);
    EXPECT_EQ(static_cast<std::int32_t>(c.program.instructions.size()), c.program.instructions[second].imm);
    EXPECT_TRUE(c.program.findBinding("P")->needsGather);
}

TEST(KernelParserTest, LoopsJumpBackwards)
{
    const char* const sources[] = {
        "int n = 0; for (int i = 0; i < 4; i++) n += i; i@count = n;",
        "int i = 0; while (i < 3) { i++; if (i == 2) break; } i@n = i;",
        "do { @a += 1; } while (@a < 10);",
        "float vals[] = {1, 2, 3}; float sum = 0; foreach (float v; vals) sum += v; @sum = sum;",
        "foreach (int i, float v; array(1.0, 2.0)) { @x += v * i; }",
    };
    for (const char* source : sources) {
        Compiled c;
        compile(source, c);
        ASSERT_TRUE(c.ok) << source << ": " << c.error.message;
        bool backwards = false;
        for (std::size_t pc = 0; pc < c.program.instructions.size(); ++pc) {
            const KernelInstruction& in = c.program.instructions[pc];
            if (in.op == KernelOp::eJump) {
                backwards |= in.imm <= static_cast<std::int32_t>(pc);
            }
            if (in.op == KernelOp::eJump || in.op == KernelOp::eJumpIfNone) {
                EXPECT_GE(in.imm, static_cast<std::int32_t>(c.program.prologueSize)) << source;
                EXPECT_LE(in.imm, static_cast<std::int32_t>(c.program.instructions.size())) << source;
            }
        }
        EXPECT_TRUE(backwards) << source;
    }
}

TEST(KernelParserTest, MainBodyReturnMasksLaterWrites)
{
    Compiled c;
    compile("if (@ptnum == 0) return; @P.y = 1;", c);
    ASSERT_TRUE(c.ok) << c.error.message;
    EXPECT_EQ(KernelOp::eFSel, c.program.instructions.back().op);
    EXPECT_TRUE(c.program.findBinding("P")->needsGather);
}

TEST(KernelParserTest, UserFunctionsAreInlined)
{
    Compiled c;
    compile("float twice(float x) { return x * 2; }\n"
            "float sq(float x) { return x * x; }\n"
            "vector sq(vector v) { return v * v; }\n"
            "void lift(vector p; float amount) { p.y += amount; }\n"
            "float absf(float x) { if (x > 0) return x; return -x; }\n"
            "@pscale = twice(@pscale);\n"
            "@P = sq(@P);\n"
            "@a = sq(2) + absf(@a);\n"
            "lift(@N, 0.5);\n",
            c);
    ASSERT_TRUE(c.ok) << c.error.message;
    EXPECT_EQ(0u, countOps(c.program, KernelOp::eCall));
    EXPECT_TRUE(c.program.findBinding("N")->written);
    for (const KernelAttributeRequest& r : c.binding.requests) {
        EXPECT_TRUE(r.write) << r.name;
    }
}

TEST(KernelParserTest, BindingFunctionsResolveByExpectedType)
{
    Compiled c;
    compile("vector q = point(1, \"P\", @ptnum); float h = point(0, \"pscale\", @ptnum); int pt = addpoint(0, q + h);", c);
    ASSERT_TRUE(c.ok) << c.error.message;
    ASSERT_EQ(3u, c.program.functions.size());
    EXPECT_EQ(KernelFunctionProvider::eBinding, c.program.functions[0].provider);
    EXPECT_EQ(1, c.program.functions[0].signature.id);
    EXPECT_EQ(0, c.program.functions[1].signature.id);
    EXPECT_EQ(2, c.program.functions[2].signature.id);
    EXPECT_EQ(3u, countOps(c.program, KernelOp::eCall));
}

TEST(KernelParserTest, OutputArgumentsAreWrittenBack)
{
    Compiled c;
    compile("int n = 5;\nvector d = {1, 2, 3};\nint hit = probe(0, @P, n, d);\ni@count = n;\nv@dir = d;", c);
    ASSERT_TRUE(c.ok) << c.error.message;
    ASSERT_EQ(1u, countOps(c.program, KernelOp::eCall));
    std::size_t pc = 0;
    while (c.program.instructions[pc].op != KernelOp::eCall) {
        ++pc;
    }
    for (std::size_t k = pc + 1; k < c.program.instructions.size(); ++k) {
        const KernelOp op = c.program.instructions[k].op;
        EXPECT_TRUE(op == KernelOp::eIMov || op == KernelOp::eFMov) << k;
    }
    const KernelInstruction& call = c.program.instructions[pc];
    ASSERT_EQ(5, call.b);
    ASSERT_EQ(9u, call.operandCount);
    const KernelOperand* results = c.program.operands.data() + call.operandBegin;
    EXPECT_EQ(KernelBank::eInt, results[0].bank);
    EXPECT_EQ(KernelBank::eInt, results[1].bank);
    for (int k = 2; k < 5; ++k) {
        EXPECT_EQ(KernelBank::eFloat, results[k].bank);
    }

    const KernelProgramBinding* count = c.program.findBinding("count");
    const KernelProgramBinding* dir = c.program.findBinding("dir");
    ASSERT_NE(nullptr, count);
    ASSERT_NE(nullptr, dir);
    ASSERT_EQ(1u, count->registers.size());
    ASSERT_EQ(3u, dir->registers.size());
    const std::vector<std::int32_t> n = copiesAfter(c.program, pc, KernelOp::eIMov, results[1].reg);
    EXPECT_NE(n.end(), std::find(n.begin(), n.end(), count->registers[0]));
    for (int k = 0; k < 3; ++k) {
        const std::vector<std::int32_t> d = copiesAfter(c.program, pc, KernelOp::eFMov, results[2 + k].reg);
        EXPECT_NE(d.end(), std::find(d.begin(), d.end(), dir->registers[std::size_t(k)])) << k;
    }
}

TEST(KernelParserTest, OutputArgumentsBindAttributesForWriting)
{
    Compiled c;
    compile("int hit = probe(0, @P, i@hits, v@dir);", c);
    ASSERT_TRUE(c.ok) << c.error.message;
    for (const char* name : { "hits", "dir" }) {
        const KernelProgramBinding* b = c.program.findBinding(name);
        ASSERT_NE(nullptr, b) << name;
        EXPECT_TRUE(b->written) << name;
        EXPECT_FALSE(b->read) << name;
    }
    const KernelProgramBinding* p = c.program.findBinding("P");
    ASSERT_NE(nullptr, p);
    EXPECT_FALSE(p->written);
    for (const KernelAttributeRequest& r : c.binding.requests) {
        EXPECT_EQ(r.name != "P", r.write) << r.name;
    }
}

TEST(KernelParserTest, UserFunctionArgumentsBindForWritingOnlyWhenWritten)
{
    const struct {
        const char* source;
        bool write;
    } cases[] = {
        { "vector same(const vector c) { return c; } vector r = same(@Cd);", false },
        { "vector same(vector c) { return c; } vector r = same(@Cd);", false },
        { "float size(vector c) { return length(c); } float r = size(@Cd);", false },
        { "float size(vector c) { return length(c); } float twice(vector v) { return 2 * size(v); } float r = twice(@Cd);", false },
        { "void set1(vector c) { c = 1; } set1(@Cd);", true },
        { "void set1(vector c) { c.x += 1; } set1(@Cd);", true },
        { "void set1(vector c) { c = 1; } void pass(vector v) { set1(v); } pass(@Cd);", true },
        { "void pass(vector v) { set1(v); } void set1(vector c) { c = 1; } pass(@Cd);", true },
        { "void set1(vector c) { c = 1; } void both(vector a, b) { set1(a); set1(b); } vector t = 0; both(t, @Cd);", true },
        { "void cast1(vector d) { int n; int hit = probe(0, {0, 1, 0}, n, d); } cast1(@Cd);", true },
        { "void f(float a) { a = 1; } void f(vector c) { float x = c.x; } f(@Cd);", true },
    };
    for (const auto& t : cases) {
        Compiled c;
        compile(t.source, c);
        ASSERT_TRUE(c.ok) << t.source << "\n"
                          << c.error.message;
        ASSERT_EQ(1u, c.binding.requests.size()) << t.source;
        EXPECT_EQ(t.write, c.binding.requests[0].write) << t.source;
        const KernelProgramBinding* cd = c.program.findBinding("Cd");
        ASSERT_NE(nullptr, cd) << t.source;
        EXPECT_TRUE(!cd->written || t.write) << t.source;
    }
}

TEST(KernelParserTest, OutputArgumentsMustBeWritablePlacesOfTheirType)
{
    expectError("vector d;\nint hit = probe(0, @P, 3, d);", 2, "3,", "must be a variable or an attribute");
    expectError("int n;\nint hit = probe(0, @P, n, {1, 2, 3});", 2, "{1", "must be a variable or an attribute");
    expectError("float n;\nvector d;\nint hit = probe(0, @P, n, d);", 3, "n, d", "cannot be a float");
    expectError("int n;\nvector4 d;\nint hit = probe(0, @P, n, d);", 3, "d)", "cannot be a vector4");
    expectError("int n;\nvector d;\nint hit = probe(0, @P, @ptnum, d);", 3, "@ptnum", "read-only");
}

TEST(KernelParserTest, ValidCorpusCompiles)
{
    const char* const corpus[] = {
        "vector n = normalize(@N); @Cd = abs(n);",
        "@P += @N * 0.1 * sin(@Frame);",
        "float d = length(@P); if (d > 1.0) { @P /= d; } else if (d < 0.5) @P *= 2;",
        "int count = 0; for (int i = 0; i < 10; ++i) { if (i % 2 == 0) continue; count += i; } i@odd = count;",
        "string s = sprintf(\"%d_%s\", @ptnum, \"pt\"); s@label = s + \"x\";",
        "matrix3 m = ident(); vector v = @P * m; @P = v;",
        "matrix m = ident(); @P = @P * m;",
        "vector4 q = quaternion(radians(45), {0, 1, 0}); @orient = q; @N = qrotate(q, @N);",
        "int arr[]; append(arr, 3); resize(arr, 5); arr[1] = 7; i@len = len(arr);",
        "@Cd = @P.x > 0 ? {1, 0, 0} : {0, 0, 1};",
        "@P.xz = @P.zx;",
        "v@vel = set(1, 2, 3); @P += @v * @Time;",
        "float n = noise(@P * 4); vector r = rand(@ptnum); @Cd = r * n;",
        "int bits = (@ptnum & 3) << 2 | 1; i@flags = ~bits ^ 5;",
        "@N = @P ^ @N;",
        "@a = fit(@P.y, 0, 1, -1, 1) + clamp(@P.x, 0, 1) + lerp(0, 1, 0.5) + smooth(0, 1, @P.z);",
        "int a = 5 / 2; float b = 5.0 / 2; s@t = itoa(a) + \" \" + sprintf(\"%g\", b);",
        "matrix m = ident(); m = transpose(m) * invert(m); f@det = determinant(m);",
        "/* block */ float x = 1e-3; // line\n x += 0x10; @w2 = x;",
        "int i = @ptnum; @Cd[i % 3] = 1; @a = @P[i % 3] + getcomp(@P, 1);",
        "if (@ptnum < @numpt / 2 && @Cd.r > 0.5 || !(@id == 3)) @P.y -= 1;",
        "float x = @a; x = x > 1 ? 1 : x; @a = max(x, 0) + min(@ptnum, 3) + pow(2, 3) + atan(1, 2);",
        "vector2 st = @uv.xy; @uv = set(st.x, st.y, 0);",
        "function float half(float x) { return x / 2; } @a = half(@a);",
    };
    for (const char* source : corpus) {
        Compiled c;
        compile(source, c);
        EXPECT_TRUE(c.ok) << source << "\n"
                          << c.error.line << ":" << c.error.column << " " << c.error.message;
        if (c.ok) {
            EXPECT_FALSE(kernelDisassemble(c.program).empty()) << source;
        }
    }
}

TEST(KernelParserTest, ErrorsCarryLineAndColumn)
{
    expectError("float x = 1;\nvector v = \"a\";", 2, "\"a\"", "cannot convert a string to a vector");
    expectError("@P.x = foo + 1;", 1, "foo", "unknown variable 'foo'");
    expectError("@P.x = 1;\n  @P = bar(1);", 2, "bar", "unknown function 'bar'");
    expectError("int h = pcopen(0, \"P\", @P, 1, 8);", 1, "pcopen", "function 'pcopen' is not supported");
    expectError("@P.x = 1 $ 2;", 1, "$", "unexpected character '$'");
    expectError("@P.x = 1\n@P.y = 2;", 2, "@P", "expected ';'");
    expectError("@ptnum = 3;", 1, "@ptnum", "read-only");
    expectError("@opinput1_P = {0, 0, 0};", 1, "@opinput1_P", "read-only");
    expectError("matrix m = ident();\nvector v = m * @P;", 2, "*", "vector * matrix");
    expectError("f@a = 1;\nv@a = {1, 2, 3};", 2, "v@a", "already bound");
    expectError("float g() { @a = 1; }", 1, "g(", "never returns");
    expectError("float f(float x) { return f(x); }\n@a = f(1);", 1, "f(x)", "recursion");
    expectError("matrix2 m;", 1, "matrix2", "not supported");
    expectError("@P = normalize(\"x\");", 1, "\"x\"", "'normalize' takes a vector");
    expectError("string s = \"P\"; vector q = point(1, s, @ptnum);", 1, "s, @", "must be a literal");
    expectError("@P.q = 1;", 1, "q", "no component 'q'");
    expectError("int i = 0;\nbreak;", 2, "break", "only allowed inside a loop");
    expectError("float x = @missing;", 1, "@missing", "no attribute 'missing' here");
    expectError("float x = 1;\nfloat x = 2;", 2, "x", "already declared");
    expectError("vector v = 1;\nv = v + \"s\";", 2, "+", "cannot be applied");
}

TEST(KernelParserTest, Noise4FunctionsTakeAnyPositionAndOptionalFractalArguments)
{
    const char* const corpus[] = {
        "f@a = pnoise(@P.x) + xnoise(@uv.xy) + valuenoise(@P) + wnoise(@orient);",
        "v@Cd = pnoise(@P); vector c = wnoise(set(@P.x, @P.y, @P.z, @Time));",
        "f@a = onoise(@P) + onoise(@P, 3) + onoise(@P, 3, 2.5) + onoise(@P, 3.7, 2, 0.4);",
        "f@a = anoise(@P, @ptnum % 4, 2, 0.5); v@b = anoise(@P);",
        "@v = curlnoise(@P) + curlnoise(@P, 2) + curlnoise(set(1, 2, 3, @Time), 3, 2, 0.5);",
    };
    for (const char* source : corpus) {
        Compiled c;
        compile(source, c);
        EXPECT_TRUE(c.ok) << source << "\n"
                          << c.error.line << ":" << c.error.column << " " << c.error.message;
    }

    expectError("f@a = pnoise(@P, 2);", 1, "pnoise", "'pnoise' takes 1 argument, not 2");
    expectError("f@a = onoise(@P, 1, 2, 3, 4);", 1, "onoise", "'onoise' takes 1 to 4 arguments, not 5");
    expectError("f@a = xnoise(\"P\");", 1, "\"P\"", "'xnoise' takes a float or a vector");
    expectError("f@a = onoise(@P, {1, 2, 3});", 1, "{1", "expected an int");
    expectError("f@a = snoise(@P);", 1, "snoise", "function 'snoise' is not supported");
}

TEST(KernelParserTest, FullNoiseTakesAPositionAndOptionalNoiseParameters)
{
    const char* const corpus[] = {
        "f@a = fullnoise(@P.x) + fullnoise(@uv.xy) + fullnoise(@P) + fullnoise(@orient);",
        "v@Cd = fullnoise(@P, 3, 7, 2, 5, 2.5, 0.4, 0.2, 1, 5, 0.8, 0.3, 2, 0.5, 1.5);",
        "int t = @ptnum % 5; f@a = fullnoise(@P, t, @ptnum, 1.0, 3.9);",
        "vector4 p = set(@P.x, @P.y, @P.z, @Time); v@v = fullnoise(p, 1) * 2;",
    };
    for (const char* source : corpus) {
        Compiled c;
        compile(source, c);
        EXPECT_TRUE(c.ok) << source << "\n"
                          << c.error.line << ":" << c.error.column << " " << c.error.message;
    }

    expectError("f@a = fullnoise();", 1, "fullnoise", "'fullnoise' takes 1 to 15 arguments, not 0");
    expectError("f@a = fullnoise(@P, 0, 0, 1, 4, 2, 0.5, 0, 0, 0, 1, 0.1, 0, 0.5, 1, 2);", 1, "fullnoise",
                "'fullnoise' takes 1 to 15 arguments, not 16");
    expectError("f@a = fullnoise(\"P\");", 1, "\"P\"", "'fullnoise' takes a float or a vector");
    expectError("f@a = fullnoise(@P, {1, 2, 3});", 1, "{1", "expected an int");
}

TEST(KernelParserTest, KernelDirectoryIncludesNoGeometryHeaders)
{
    const std::filesystem::path kernel = std::filesystem::path(NATRON_TESTS_ENGINE_DIR) / "Kernel";
    std::vector<std::filesystem::path> files;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(kernel)) {
        const std::string extension = entry.path().extension().string();
        if (extension == ".h" || extension == ".hpp" || extension == ".cpp" || extension == ".cc" || extension == ".inl") {
            files.push_back(entry.path());
        }
    }
    ASSERT_GE(files.size(), 6u);

    for (const std::filesystem::path& path : files) {
        const std::vector<std::string> includes = readIncludeLines(path);
        ASSERT_FALSE(includes.empty()) << path << " could not be read";
        for (const std::string& include : includes) {
            EXPECT_EQ(std::string::npos, include.find("GeoDetail")) << path << ": " << include;
            EXPECT_EQ(std::string::npos, include.find("Geo/")) << path << ": " << include;
        }
    }
}

TEST(KernelParserTest, IndirectRecursionIsAnError)
{
    expectError("float f(float x) { return g(x); }\nfloat g(float x) { return f(x); }\n@a = f(1);", 2, "f(x)", "calls itself");
}

TEST(KernelParserTest, IntegerLiteralsOutsideIntRangeAreErrors)
{
    Compiled lowest;
    compile("i@a = -2147483648;", lowest);
    EXPECT_TRUE(lowest.ok) << lowest.error.message;
    expectError("i@a = 2147483648;", 1, "2147483648", "out of range");
    expectError("i@a = 2147483648 - 1;", 1, "2147483648", "out of range");
    expectError("i@a = 99999999999999999999999;", 1, "9999", "out of range");
    expectError("i@a = 0x100000000;", 1, "0x", "out of range");
    Compiled hex;
    compile("i@a = 0xFFFFFFFF;", hex);
    EXPECT_TRUE(hex.ok) << hex.error.message;
}

TEST(KernelParserTest, AHugeInputNumberIsAnError)
{
    expectError("float x = @opinput99999999999999999999999_P.x;", 1, "@opinput", "out of range");
}

TEST(KernelParserTest, DeepNestingIsAnErrorNotACrash)
{
    const auto nested = [](const std::string& open, const std::string& middle, const std::string& close, int depth) {
        std::string s;
        for (int i = 0; i < depth; ++i) {
            s += open;
        }
        s += middle;
        for (int i = 0; i < depth; ++i) {
            s += close;
        }
        return s;
    };
    const auto sum = [](int terms) {
        std::string s = "a";
        for (int i = 1; i < terms; ++i) {
            s += "+a";
        }
        return s;
    };

    Compiled shallow;
    compile("float x = " + nested("(", "1", ")", 200) + ";\nfloat a = 1;\nfloat y = " + sum(200) + ";", shallow);
    EXPECT_TRUE(shallow.ok) << shallow.error.message;

    for (int depth : { 300, 100000 }) {
        Compiled parens;
        compile("float x = " + nested("(", "1", ")", depth) + ";", parens);
        EXPECT_FALSE(parens.ok);
        EXPECT_NE(std::string::npos, parens.error.message.find("nests more than")) << parens.error.message;

        Compiled unary;
        compile("int x = " + nested("!", "1", "", depth) + ";", unary);
        EXPECT_FALSE(unary.ok);
        EXPECT_NE(std::string::npos, unary.error.message.find("nests more than")) << unary.error.message;

        Compiled blocks;
        compile(nested("{", "@a = 1;", "}", depth), blocks);
        EXPECT_FALSE(blocks.ok);
        EXPECT_NE(std::string::npos, blocks.error.message.find("nests more than")) << blocks.error.message;

        Compiled chain;
        compile("float a = 1;\nfloat y = " + sum(depth) + ";", chain);
        EXPECT_FALSE(chain.ok);
        EXPECT_NE(std::string::npos, chain.error.message.find("nests more than")) << chain.error.message;
    }
}

TEST(KernelParserTest, InliningThatDoublesPerCallIsAnErrorAtTheCallSite)
{
    std::string source = "float f0(float x) { return x + 1; }\n";
    for (int k = 1; k < 40; ++k) {
        source += "float f" + std::to_string(k) + "(float x) { return f" + std::to_string(k - 1) + "(x) + f" + std::to_string(k - 1) + "(x); }\n";
    }
    source += "@a = f39(1);";
    expectError(source, 41, "f39(1)", "larger than");

    std::string empty = "void g0() { }\n";
    for (int k = 1; k < 40; ++k) {
        empty += "void g" + std::to_string(k) + "() { g" + std::to_string(k - 1) + "(); g" + std::to_string(k - 1) + "(); }\n";
    }
    empty += "g39();";
    expectError(empty, 41, "g39()", "larger than");
}

TEST(KernelParserTest, DictBindingsUseTheDictBank)
{
    Compiled c;
    compile("d@meta = setkey(d@meta, \"k\", 1);", c);
    ASSERT_TRUE(c.ok) << c.error.message;
    const KernelProgramBinding* meta = c.program.findBinding("meta");
    ASSERT_NE(nullptr, meta);
    EXPECT_EQ(KernelType(KernelBaseType::eDict), meta->type);
    EXPECT_TRUE(meta->read);
    EXPECT_TRUE(meta->written);
    EXPECT_GT(c.program.dictRegisters, 0);
    ASSERT_EQ(1u, c.binding.requests.size());
    EXPECT_TRUE(c.binding.requests[0].typeExplicit);
}

TEST(KernelParserTest, DictFunctionsTypeCheck)
{
    const char* valid[] = {
        "dict d; d = dict(); s@a = keys(d)[0]; i@b = haskey(d, \"k\");",
        "dict d = d@meta; i@a = getint(d, \"k\", 1); f@b = getfloat(d, \"k\", 1); s@c = getstring(d, \"k\", \"x\");",
        "v@a = getvector(d@meta, \"k\", {1, 2, 3}); d@b = getdict(d@meta, \"k\", dict());",
        "d@a = setkey(setkey(setkey(setkey(setkey(dict(), \"i\", 1), \"f\", 1.5), \"s\", \"x\"), \"v\", {1, 2, 3}), \"d\", dict());",
        "dict pick(dict a; dict b) { return @ptnum > 1 ? a : b; }\nd@a = pick(d@meta, dict());",
    };
    for (const char* source : valid) {
        Compiled c;
        compile(source, c);
        EXPECT_TRUE(c.ok) << source << "\n"
                          << c.error.message;
    }

    const struct {
        const char* source;
        const char* message;
    } invalid[] = {
        { "dict d[];", "dict arrays are not supported" },
        { "d[]@meta = d[]@meta;", "dict array bindings are not supported" },
        { "dict a; dict b; d@c = a + b;", "cannot be applied to a dict" },
        { "dict a; if (a) f@x = 1;", "cannot be used as a condition" },
        { "dict a; s@t = sprintf(\"%s\", a);", "cannot format a dict" },
        { "dict a; float f = a;", "cannot convert a dict to a float" },
        { "dict a = 1;", "cannot convert" },
        { "d@a = setkey(dict(), \"k\", set(1.0, 2.0));", "'setkey' stores" },
        { "i@a = getint(dict(), \"k\");", "getint" },
        { "i@a = haskey(dict(), 1);", "cannot convert" },
    };
    for (const auto& e : invalid) {
        Compiled c;
        compile(e.source, c);
        ASSERT_FALSE(c.ok) << e.source;
        EXPECT_NE(std::string::npos, c.error.message.find(e.message)) << e.source << "\n"
                                                                      << c.error.message;
    }
}
