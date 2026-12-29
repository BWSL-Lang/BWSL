// BWSL Direct GLSL ES 300 Backend
// Emits GLSL ES directly from IR - no SPIR-V intermediate step
// Architecture: Arena allocation, lookup tables, compile-time string interning
//
// Uses the same IR::IRProgram that SPIRVBuilder uses, but outputs GLSL text directly

#pragma once

#include <cmath>
#include <limits>
#include <cstdio>
#include <cstring>
#include <vector>
#include <stdexcept>

#include "core/bwsl_optimizations.h"
#include "core/bwsl_defs.h"
#include "core/bwsl_arena.h"
#include "phases/ir_generation/bwsl_ir_gen.h"
#include "core/bwsl_types.h"
#include "phases/control_flow/bwsl_cfg.h"
#include "core/bwsl_render_config.h"
#include "core/bwsl_ast_soa.h"
#include "core/bwsl_gl_names.h"
#include "core/bwsl_resource_reflection.h"
#include "phases/ir_lowering/bwsl_ir_lowering.h"  // For PassVaryingContext, VaryingInfo
#include "phases/ir_generation/bwsl_ir_analysis.h"  // For IRAnalysis

namespace BWSL {
namespace GLES {

// ============================================================================
// Compile-time interned strings - zero allocation
// ============================================================================

namespace Str {
    // Type names - indexed by CoreType enum value
    // CoreType order: INVALID=0, BOOL=1, INT=2, UINT=3, FLOAT=4,
    //                 BOOL2=5, BOOL3=6, BOOL4=7, INT2=8, INT3=9, INT4=10,
    //                 UINT2=11, UINT3=12, UINT4=13, FLOAT2=14, FLOAT3=15, FLOAT4=16,
    //                 MAT2=17, MAT3=18, MAT4=19, VOID=20
    static constexpr const char* TYPE_NAMES[] = {
        "void",   // INVALID (0) - treated as void
        "bool",   // BOOL (1)
        "int",    // INT (2)
        "uint",   // UINT (3)
        "float",  // FLOAT (4)
        "bvec2",  // BOOL2 (5)
        "bvec3",  // BOOL3 (6)
        "bvec4",  // BOOL4 (7)
        "ivec2",  // INT2 (8)
        "ivec3",  // INT3 (9)
        "ivec4",  // INT4 (10)
        "uvec2",  // UINT2 (11)
        "uvec3",  // UINT3 (12)
        "uvec4",  // UINT4 (13)
        "vec2",   // FLOAT2 (14)
        "vec3",   // FLOAT3 (15)
        "vec4",   // FLOAT4 (16)
        "mat2",   // MAT2 (17)
        "mat3",   // MAT3 (18)
        "mat4",   // MAT4 (19)
        "void",   // VOID (20)
    };

    // Swizzle components
    static constexpr char SWIZZLE[] = {'x', 'y', 'z', 'w'};
}

// ============================================================================
// Opcode -> GLSL operator/function lookup table
// Indexed by (opcode - base) for each category
// ============================================================================

struct OpInfo {
    const char* str;      // Operator string or function name
    u8 arity;             // 1=unary, 2=binary, 3=ternary
    u8 isFunction;        // 0=infix operator, 1=function call
};

// Arithmetic ops: OP_FADD (0x20) through OP_FMA (0x2F)
static constexpr OpInfo ARITH_OPS[] = {
    {"+", 2, 0},          // OP_FADD
    {"-", 2, 0},          // OP_FSUB
    {"*", 2, 0},          // OP_FMUL
    {"/", 2, 0},          // OP_FDIV
    {"mod", 2, 1},        // OP_FMOD
    {"-", 1, 0},          // OP_FNEG (unary)
    {"abs", 1, 1},        // OP_FABS
    {"min", 2, 1},        // OP_FMIN
    {"max", 2, 1},        // OP_FMAX
    {"clamp", 3, 1},      // OP_FCLAMP
    {"floor", 1, 1},      // OP_FLOOR
    {"ceil", 1, 1},       // OP_CEIL
    {"round", 1, 1},      // OP_ROUND (roundEven in GLSL)
    {"trunc", 1, 1},      // OP_TRUNC
    {"fract", 1, 1},      // OP_FRACT
    {"fma", 3, 1},        // OP_FMA
};

// Integer ops: OP_IADD (0x30) through OP_UCLAMP (0x3C)
static constexpr OpInfo INT_OPS[] = {
    {"+", 2, 0},          // OP_IADD
    {"-", 2, 0},          // OP_ISUB
    {"*", 2, 0},          // OP_IMUL
    {"/", 2, 0},          // OP_IDIV
    {"%", 2, 0},          // OP_IMOD
    {"-", 1, 0},          // OP_INEG
    {"abs", 1, 1},        // OP_IABS
    {"min", 2, 1},        // OP_IMIN
    {"max", 2, 1},        // OP_IMAX
    {"clamp", 3, 1},      // OP_ICLAMP
    {"min", 2, 1},        // OP_UMIN
    {"max", 2, 1},        // OP_UMAX
    {"clamp", 3, 1},      // OP_UCLAMP
};

// Comparison ops: OP_FEQ (0x50) through OP_UGE (0x5F)
struct ComparisonOp {
    const char* scalar;
    const char* vector;
};
static constexpr ComparisonOp CMP_OPS[] = {
    {"==", "equal"}, {"!=", "notEqual"}, {"<", "lessThan"}, {"<=", "lessThanEqual"},
    {">", "greaterThan"}, {">=", "greaterThanEqual"},  // float
    {"==", "equal"}, {"!=", "notEqual"}, {"<", "lessThan"}, {"<=", "lessThanEqual"},
    {">", "greaterThan"}, {">=", "greaterThanEqual"},  // int, bool
    {"<", "lessThan"}, {"<=", "lessThanEqual"}, {">", "greaterThan"}, {">=", "greaterThanEqual"}, // uint
};

// Bitwise ops: OP_AND (0x40) through OP_REVERSE_BITS (0x4A)
static constexpr OpInfo BIT_OPS[] = {
    {"&", 2, 0},          // OP_AND
    {"|", 2, 0},          // OP_OR
    {"^", 2, 0},          // OP_XOR
    {"~", 1, 0},          // OP_NOT
    {"<<", 2, 0},         // OP_SHL
    {">>", 2, 0},         // OP_SHR
    {">>", 2, 0},         // OP_ASR (same syntax, signed context)
    {"bwsl_count_bits", 1, 1},     // OP_POPCNT (helper function)
    {"bwsl_first_bit_high", 1, 1}, // OP_CLZ (helper function)
    {"bwsl_first_bit_low", 1, 1},  // OP_CTZ (helper function)
    {"bwsl_reverse_bits", 1, 1},   // OP_REVERSE_BITS (helper function)
};

// Math functions: OP_SQRT (0x80) through OP_COSH (0x8F).
// OP_TANH is non-contiguous and handled explicitly in bwsl_gles_backend.cpp.
static constexpr const char* MATH_FUNCS[] = {
    "sqrt", "inversesqrt", "pow", "exp", "exp2", "log", "log2",
    "sin", "cos", "tan", "asin", "acos", "atan", "atan",  // atan2 uses same name
    "sinh", "cosh",
};

// Geometric: OP_DOT (0x90) through OP_FACEFORWARD (0x97)
static constexpr const char* GEOM_FUNCS[] = {
    "dot", "cross", "length", "normalize", "distance", "reflect", "refract", "faceforward",
};

// ============================================================================
// Growable output buffer; shader text must not be truncated at an arena limit.
// ============================================================================

struct StringBuilder {
    std::vector<char> storage;
    char* data;
    u32 len;
    u32 cap;

    void Init(Memory::BWEMemoryArena*, u32 capacity) {
        storage.resize(capacity);
        data = storage.data();
        len = 0;
        cap = capacity;
    }

    void Ensure(u32 extra) {
        if (len + extra + 1 <= cap) return;
        u32 next = cap;
        while (len + extra + 1 > next) next *= 2;
        storage.resize(next);
        data = storage.data();
        cap = next;
    }

    // Append compile-time string literal
    template<u32 N>
    void Lit(const char (&s)[N]) {
        Ensure(N);
        if (len + N - 1 < cap) {
            for (u32 i = 0; i < N - 1; i++) data[len++] = s[i];
        }
    }

    // Append C string
    void Str(const char* s) {
        Ensure(static_cast<u32>(strlen(s)));
        while (*s && len < cap - 1) data[len++] = *s++;
    }

    // Append with known length
    void Raw(const char* s, u32 length) {
        Ensure(length);
        if (len + length < cap) {
            for (u32 i = 0; i < length; i++) data[len++] = s[i];
        }
    }

    // Single char
    void Chr(char c) { Ensure(1); data[len++] = c; }

    // Integer (no snprintf)
    void Int(s32 v) {
        if (v == std::numeric_limits<s32>::min()) {
            Lit("(-2147483647 - 1)");
        } else {
            if (v < 0) Chr('-');
            Uint(static_cast<u32>(v < 0 ? -v : v));
        }
    }

    // Unsigned
    void Uint(u32 v) {
        if (v == 0) { Chr('0'); return; }
        char buf[12]; u32 n = 0;
        while (v > 0) { buf[n++] = '0' + (v % 10); v /= 10; }
        while (n > 0) Chr(buf[--n]);
    }

    // Round-trip precision, including tiny/large values and negative zero.
    void Flt(f32 v) {
        if (!std::isfinite(v)) {
            u32 bits;
            memcpy(&bits, &v, sizeof(bits));
            Lit("uintBitsToFloat("); Uint(bits); Lit("u)");
            return;
        }
        char text[48];
        snprintf(text, sizeof(text), "%.9g", static_cast<double>(v));
        Str(text);
        if (!strchr(text, '.') && !strchr(text, 'e') && !strchr(text, 'E')) Lit(".0");
    }

    // Newline + indent (4 spaces per level)
    void NL(u32 indent) {
        Chr('\n');
        for (u32 i = 0; i < indent * 4; i++) Chr(' ');
    }

    std::string_view View() const { return std::string_view(data, len); }
};

// ============================================================================
// Register declarations and uniform-array pointer aliases
// ============================================================================

struct RegInfo {
    u8 flags;
    // Array registers otherwise carry only their element CoreType.
    u32 arraySize;
    // Local arrays whose only write is one complete fill with constants:
    // first store + 1. The values go into the declaration instead.
    u32 constantFill;
    // Uniform-array pointer definition + 1; zero denotes an ordinary value.
    u32 uniformPointerInstruction;
    // Definition + 1 of a pointer into a local struct variable
    // (OP_LOCAL_FIELD_PTR / OP_LOCAL_INDEX_PTR); zero for other registers.
    // It is emitted as the access path itself, e.g. `r3.items[r7].kind`.
    u32 localPointerInstruction;
};

// Whether the direct emitter can express the program's local pointers: field
// and element pointers into a local struct variable, used directly by loads,
// stores and further field/element pointers. A pointer to a whole variable
// (`^var`) or a pointer that is copied (assigned, passed, merged in a phi)
// needs the SPIR-V path, which tracks its target at run time.
inline bool SupportsLocalPointers(const IR::IRProgram& program) {
    // Operands also encode constants and markers, and registerCount can
    // exceed the register range, so decode an operand before using it as a
    // register index.
    auto isRegister = [&](u16 reg) {
        return IR::IsRegister(reg) && reg < program.registerCount;
    };
    auto isAccessPointer = [&](u16 reg) {
        if (!isRegister(reg)) return false;
        for (u32 i = 0; i < program.instructionCount; i++) {
            u16 op = program.opcodes[i];
            if ((op == IR::OP_LOCAL_FIELD_PTR || op == IR::OP_LOCAL_INDEX_PTR) &&
                program.destinations[i] == reg)
                return true;
        }
        return false;
    };
    for (u32 i = 0; i < program.instructionCount; i++) {
        u16 op = program.opcodes[i];
        if (op == IR::OP_LOCAL_VAR_PTR) return false;
        bool usesPointerOperand = op == IR::OP_LOCAL_FIELD_PTR || op == IR::OP_LOCAL_INDEX_PTR ||
                                  op == IR::OP_LOCAL_LOAD || op == IR::OP_LOCAL_STORE;
        for (u32 operand = 0; operand < 4; operand++) {
            u16 reg = program.GetOperand(i, operand);
            if (!isRegister(reg) || !program.registerStorageInfo ||
                !(program.registerStorageInfo[reg] & IR::IRProgram::STORAGE_IS_FIELD_PTR))
                continue;
            // A field/element pointer may only be the address operand.
            if (!usesPointerOperand || operand != 0) return false;
        }
        if ((op == IR::OP_LOCAL_LOAD || op == IR::OP_LOCAL_STORE) &&
            !isAccessPointer(program.GetOperand(i, 0)))
            return false;
    }
    for (u32 phi = 0; phi < program.phiCount; phi++) {
        for (u32 i = 0; i < program.GetPhiOperandCount(phi); i++) {
            u16 reg = program.GetPhiOperandValue(phi, i);
            if (isRegister(reg) && program.registerStorageInfo &&
                (program.registerStorageInfo[reg] & IR::IRProgram::STORAGE_IS_PTR))
                return false;
        }
    }
    return true;
}

// Why the direct emitter can't express the program, as a target capability
// error, or null when it can. These features need GLSL ES 3.10+ (or Vulkan
// semantics), so the program is excluded from the target rather than emitted
// with the operations missing.
inline const char* UnsupportedFeatureError(const IR::IRProgram& program) {
    if (IR::WideTypesUsed(program)) return "error: GLSL ES does not support 64-bit numeric types";
    for (u32 i = 0; i < program.instructionCount; i++) {
        switch (static_cast<IR::OpCode>(program.opcodes[i])) {
            // Uniform arrays are read through LOAD_UNIFORM and storage-pointer
            // ops rooted at it; STORAGE_PTR is always a storage buffer.
            case IR::OP_STORAGE_PTR: case IR::OP_LOAD_BUFFER: case IR::OP_STORE_BUFFER:
                return "error: GLSL ES 300 does not support storage buffers (requires ES 310+)";
            case IR::OP_IMG_LOAD: case IR::OP_IMG_STORE:
                return "error: GLSL ES 300 does not support storage images (requires ES 310+)";
            case IR::OP_LOAD_SHARED: case IR::OP_STORE_SHARED:
            case IR::OP_ATOMIC_ADD: case IR::OP_ATOMIC_SUB: case IR::OP_ATOMIC_MIN:
            case IR::OP_ATOMIC_MAX: case IR::OP_ATOMIC_AND: case IR::OP_ATOMIC_OR:
            case IR::OP_ATOMIC_XOR: case IR::OP_ATOMIC_XCHG: case IR::OP_ATOMIC_CMP_XCHG:
                return "error: GLSL ES 300 does not support shared memory or atomics (requires ES 310+)";
            case IR::OP_WAVE_MIN: case IR::OP_WAVE_MAX: case IR::OP_WAVE_ALL:
            case IR::OP_WAVE_ANY: case IR::OP_WAVE_BALLOT: case IR::OP_WAVE_READ_FIRST:
            case IR::OP_WAVE_READ_LANE: case IR::OP_WAVE_SUM: case IR::OP_WAVE_MUL:
                return "error: GLSL ES does not support subgroup operations (requires Vulkan semantics)";
            default:
                break;
        }
    }
    return nullptr;
}

static constexpr u8 REG_DECLARED = 0x01;

// ============================================================================
// GLSL ES Backend
// ============================================================================

struct GLESBuilder {
    // ===== Core State =====
    Memory::BWEMemoryArena* arena;
    StringBuilder out;
    const char* sourceBase;

    // ===== IR Access =====
    IR::IRProgram* ir;
    CFG* cfg;
    ShaderStage stage;

    // ===== Register Tracking =====
    RegInfo* regInfo;        // Arena-allocated, indexed by register ID
    u32 regCount;

    // ===== Emission State =====
    u32 indent;

    // ===== Interface Info (from AST/RenderConfig) =====
    const PassData* pass;                    // Current pass for attributes
    const RenderConfig* renderConfig;
    const IRAnalysis* analysis;              // For attribute/output types
    IR::PassVaryingContext* varyings;        // Vertex→Fragment varyings
    ArenaString attributeNames[16] = {};     // Source names by attribute location
    u16 attributeNameMask = 0;               // Bit i: attributeNames[i] is set
    u32 workgroupSizeX;
    u32 workgroupSizeY;
    u32 workgroupSizeZ;
    OptimizationSet optimizations = Optimizations::Default();  // GLES_CONST_TABLES


    void DebugDumpRegisterInfo();
    // ============= Public API =============

    void Initialize(Memory::BWEMemoryArena* arenaPtr,
                    const char* source,
                    IR::IRProgram* irProgram,
                    CFG* cfgPtr,
                    ShaderStage shaderStage,
                    const PassData* passData,
                    const RenderConfig* config,
                    const IRAnalysis* analysisData,
                    IR::PassVaryingContext* varyingCtx)
    {
        arena = arenaPtr;
        sourceBase = source;
        ir = irProgram;
        cfg = cfgPtr;
        stage = shaderStage;
        pass = passData;
        renderConfig = config;
        analysis = analysisData;
        varyings = varyingCtx;
        workgroupSizeX = 1;
        workgroupSizeY = 1;
        workgroupSizeZ = 1;

        regCount = ir->registerCount;
        regInfo = static_cast<RegInfo*>(arena->Allocate(regCount * sizeof(RegInfo)));
        for (u32 i = 0; i < regCount; i++) {
            regInfo[i] = {};
        }

        // Uniform arrays use storage-pointer IR operations, but their reads
        // are legal in ES 3.00. Track only aliases rooted at those uniforms.
        for (u32 i = 0; i < ir->instructionCount; i++) {
            u16 dest = ir->destinations[i];
            if (dest >= regCount) continue;
            u16 opcode = ir->opcodes[i];
            if (opcode == IR::OP_LOCAL_FIELD_PTR || opcode == IR::OP_LOCAL_INDEX_PTR)
                regInfo[dest].localPointerInstruction = i + 1;
            if (opcode != IR::OP_LOAD_UNIFORM && opcode != IR::OP_STORAGE_INDEX &&
                opcode != IR::OP_STORAGE_FIELD) continue;
            u16 base = ir->GetOperand(i, 0);
            if ((opcode == IR::OP_LOAD_UNIFORM && base < 32 &&
                 ir->uniformArrayLengths[base] != 0) ||
                ((opcode == IR::OP_STORAGE_INDEX || opcode == IR::OP_STORAGE_FIELD) &&
                 base < regCount && regInfo[base].uniformPointerInstruction != 0)) {
                regInfo[dest].uniformPointerInstruction = i + 1;
            }
        }

        out.Init(arena, 64 * 1024);  // 64KB output buffer
        indent = 0;
    }

    std::string_view Emit();

    // Vertex inputs are emitted as "a_<name>" to match the SPIR-V path;
    // locations without a name fall back to "attr<N>".
    void SetAttributeName(u32 attributeIndex, ArenaString name) {
        if (attributeIndex >= 16) return;
        attributeNames[attributeIndex] = name;
        attributeNameMask |= static_cast<u16>(1u << attributeIndex);
    }

    void SetComputeWorkgroupSize(u32 x, u32 y, u32 z) {
        workgroupSizeX = x;
        workgroupSizeY = y;
        workgroupSizeZ = z;
    }

private:
    // ===== Analysis Pass =====

    // ===== Emission =====
    void EmitHeader();
    void EmitBitHelpers();
    u16 BitOperandType(u32 instIdx, u32 operandIdx = 0) const;
    void EmitInputs();
    void EmitOutputs();
    void EmitUniforms();
    void EmitMain();
    void PrepareArrayRegisters();
    void EmitArrayFillValue(u32 first, u32 count);
    u32 EmitArrayStoreSequence(u32 first, u32 end);
    void EmitControlFlow();
    struct LoopScope {
        u32 header;
        u32 merge;
        u32 continuation;
        bool inContinuation;
        u32 switchExit = NO_BLOCK;
    };
    void EmitLoopBreak(const LoopScope& loop);
    bool EmitSwitch(u32 block, u32 terminal, u32 merge, const LoopScope* loop, u32 depth);
    bool EmitBlockEdge(u32 fromBlock, u32 toBlock, u32 stopBlock,
                       const LoopScope* loop, u32 depth);
    bool EmitStructuredRegion(u32 block, u32 stopBlock,
                              const LoopScope* loop, u32 depth);
    void EmitPhiAssignments(u32 fromBlock, u32 toBlock);
    void EmitInstruction(u32 instIdx);

    void EmitUndefDeclarations();
    void EmitDefaultValue(u16 type);
    void EmitStructDeclarations();
    void EmitStructTypeName(u32 typeHash);
    void EmitStructFieldName(u32 fieldHash);
    void EmitStructFieldNameByIndex(u32 structHash, u16 fieldIdx);
    void EmitRegisterType(u16 reg);
    void EmitAttributeName(u32 attributeIndex);
    void EmitGLName(GLNameKind kind, const char* source);
    void EmitTextureLevelsUniformName(u16 texReg);

    // ===== Expression Emission =====
    void EmitExpr(u16 reg);
    void EmitTexture(u16 reg, u32 metadata = 0);
    // The texture whose slots include `slot` (texture arrays have one per element).
    const TextureBinding* FindTextureBinding(u16 slot) const;
    bool EmitConstantExpr(u16 reg, u32 depth = 0);
    void EmitTextureOffset(u16 reg);
    void EmitSelect(u32 instIdx);
    void EmitShuffleExpr(u32 instIdx);
    void EmitLoadExpr(u32 instIdx);
    void EmitBinaryOp(u32 instIdx, const char* op);
    void EmitUnaryOp(u32 instIdx, const char* op);
    void EmitFuncCall(u32 instIdx, const char* func, u32 arity);
    void EmitSwizzle(u32 instIdx);
    void EmitVecConstruct(u32 instIdx);

    // ===== Assignment Helpers =====
    void EmitBinaryAssign(u32 instIdx, u16 dest, const char* op);
    void EmitUnaryAssign(u32 instIdx, u16 dest, const char* op);
    void EmitFuncAssign(u32 instIdx, u16 dest, const char* func, u32 arity);

    // ===== Helpers =====
    void EmitType(u16 typeId) {
        if (typeId >= (sizeof(Str::TYPE_NAMES) / sizeof(Str::TYPE_NAMES[0]))) {
            out.Lit("void");
            return;
        }
        out.Str(Str::TYPE_NAMES[typeId]);
    }

    void EmitReg(u16 reg) {
        out.Lit("r");
        out.Uint(reg);
    }

    // Emit register with type declaration if not yet declared
    // Returns true if type was emitted (first declaration)
    bool EmitRegWithDecl(u16 reg) {
        if (reg >= regCount) {
            EmitReg(reg);
            return false;
        }
        if (!(regInfo[reg].flags & REG_DECLARED)) {
            regInfo[reg].flags |= REG_DECLARED;
            u16 regType = ir->registerTypes ? ir->registerTypes[reg] : 0;
            if (regType != 0 && regType != static_cast<u16>(CoreType::INVALID)) {
                EmitRegisterType(reg);
                out.Chr(' ');
            }
            EmitReg(reg);
            if (regInfo[reg].arraySize) {
                out.Chr('['); out.Uint(regInfo[reg].arraySize); out.Chr(']');
            }
            return true;
        }
        EmitReg(reg);
        return false;
    }

    bool IsValidOperand(u16 op) const;

    u16 Op(u32 inst, u32 idx) const { return ir->GetOperand(inst, idx); }
    u16 Opcode(u32 inst) const { return ir->opcodes[inst]; }
    u16 Dest(u32 inst) const { return ir->destinations[inst]; }
    u16 Type(u32 inst) const {
        u16 reg = ir->destinations[inst];
        if (reg < regCount && ir->registerTypes && ir->registerTypes[reg] != 0)
            return ir->registerTypes[reg];
        return ir->types[inst];
    }
};



} // namespace GLES
} // namespace BWSL
