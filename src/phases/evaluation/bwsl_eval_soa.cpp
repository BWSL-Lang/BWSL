#include "bwsl_eval_soa.h"
#include "phases/parser/bwsl_parser_soa.h"
#include <bit>
#include <climits>
#include <limits>
#include <type_traits>
#include <cstring>
#include <cmath>
#include <vector>

namespace BWSL {

// Saturating float-to-int conversion. Plain `(int)x` is undefined behaviour
// when x is NaN or outside the representable range; this clamps into a
// well-defined range so the constant folder never trips UBSan on crafted
// input.
static inline int SafeFloatToInt(float x) {
    if (std::isnan(x)) return 0;
    if (x >= (float)INT_MAX) return INT_MAX;
    if (x <= (float)INT_MIN) return INT_MIN;
    return (int)x;
}

static inline u32 SafeFloatToUint(float x) {
    if (std::isnan(x) || x <= 0.0f) return 0;
    if (x >= static_cast<float>(UINT_MAX)) return UINT_MAX;
    return static_cast<u32>(x);
}

bool CompileTimeEvaluatorSoA::ScalarCondition(const LiteralValue& value, bool* result) {
    switch (value.type) {
        case LiteralValue::INT64: case LiteralValue::UINT64: *result = value.wideBits != 0; return true;
        case LiteralValue::DOUBLE: *result = std::bit_cast<double>(value.wideBits) != 0; return true;
        case LiteralValue::BOOL: *result = value.boolValue; return true;
        case LiteralValue::INT: *result = value.intValue != 0; return true;
        case LiteralValue::UINT: *result = value.uintValue != 0; return true;
        case LiteralValue::FLOAT: *result = value.floatValue != 0.0f; return true;
        default: return false;
    }
}

// Component ("lane") kinds of numeric scalars and vectors. Vector arithmetic
// runs lane by lane; a scalar is a single lane.
enum class LaneKind : u8 { NONE, FLOAT, INT, UINT };

static LaneKind GetLaneKind(LiteralValue::Type type) {
    switch (type) {
        case LiteralValue::FLOAT: case LiteralValue::FLOAT2:
        case LiteralValue::FLOAT3: case LiteralValue::FLOAT4:
            return LaneKind::FLOAT;
        case LiteralValue::INT: case LiteralValue::INT2:
        case LiteralValue::INT3: case LiteralValue::INT4:
            return LaneKind::INT;
        case LiteralValue::UINT: case LiteralValue::UINT2:
        case LiteralValue::UINT3: case LiteralValue::UINT4:
            return LaneKind::UINT;
        default:
            return LaneKind::NONE;
    }
}

// The scalar (count 1) or vector type with count lanes of kind.
static LiteralValue::Type MakeLaneType(LaneKind kind, u32 count) {
    LiteralValue::Type scalar = kind == LaneKind::FLOAT ? LiteralValue::FLOAT
                              : kind == LaneKind::INT ? LiteralValue::INT : LiteralValue::UINT;
    LiteralValue::Type vec2 = kind == LaneKind::FLOAT ? LiteralValue::FLOAT2
                            : kind == LaneKind::INT ? LiteralValue::INT2 : LiteralValue::UINT2;
    return count <= 1 ? scalar : static_cast<LiteralValue::Type>(vec2 + count - 2);
}

// Converts a scalar to lane kind with the eval assignment rules: int and uint
// promote to float, uint converts to int within the signed range, and a
// nonnegative int converts to uint.
static bool ConvertScalarLane(LiteralValue* value, LaneKind kind) {
    if (value->IsVector()) return false;
    switch (kind) {
        case LaneKind::FLOAT:
            if (value->type == LiteralValue::INT) value->floatValue = static_cast<float>(value->intValue);
            else if (value->type == LiteralValue::UINT) value->floatValue = static_cast<float>(value->uintValue);
            else return value->type == LiteralValue::FLOAT;
            value->type = LiteralValue::FLOAT;
            return true;
        case LaneKind::INT:
            if (value->type == LiteralValue::UINT && value->uintValue <= static_cast<u32>(INT_MAX)) {
                value->intValue = static_cast<int>(value->uintValue);
                value->type = LiteralValue::INT;
            }
            return value->type == LiteralValue::INT;
        case LaneKind::UINT:
            if (value->type == LiteralValue::INT && value->intValue >= 0) {
                value->uintValue = static_cast<u32>(value->intValue);
                value->type = LiteralValue::UINT;
            }
            return value->type == LiteralValue::UINT;
        default:
            return false;
    }
}

static void CopyLane(LaneKind kind, const LiteralValue& from, u32 fromLane,
                     LiteralValue* to, u32 toLane) {
    switch (kind) {
        case LaneKind::FLOAT: to->floatVec[toLane] = from.floatVec[fromLane]; break;
        case LaneKind::INT: to->intVec[toLane] = from.intVec[fromLane]; break;
        case LaneKind::UINT: to->uintVec[toLane] = from.uintVec[fromLane]; break;
        default: break;
    }
}

static bool IsComparisonOp(BinaryOpType op) {
    return op == BinaryOpType::EQUALS || op == BinaryOpType::NOT_EQUALS ||
           op == BinaryOpType::LESS || op == BinaryOpType::GREATER ||
           op == BinaryOpType::LESS_EQUAL || op == BinaryOpType::GREATER_EQUAL;
}

// Pre-computed hashes for vector constructor names
static const u32 kFloat2Hash = Utils::HashStr("float2");
static const u32 kFloat3Hash = Utils::HashStr("float3");
static const u32 kFloat4Hash = Utils::HashStr("float4");
static const u32 kInt2Hash = Utils::HashStr("int2");
static const u32 kInt3Hash = Utils::HashStr("int3");
static const u32 kInt4Hash = Utils::HashStr("int4");
static const u32 kUint2Hash = Utils::HashStr("uint2");
static const u32 kUint3Hash = Utils::HashStr("uint3");
static const u32 kUint4Hash = Utils::HashStr("uint4");
static const u32 kVec2Hash = Utils::HashStr("vec2");
static const u32 kVec3Hash = Utils::HashStr("vec3");
static const u32 kVec4Hash = Utils::HashStr("vec4");
static const u32 kIvec2Hash = Utils::HashStr("ivec2");
static const u32 kIvec3Hash = Utils::HashStr("ivec3");
static const u32 kIvec4Hash = Utils::HashStr("ivec4");
static const u32 kDoubleHash = Utils::HashStr("double");
static const u32 kInt64Hash = Utils::HashStr("int64");
static const u32 kUint64Hash = Utils::HashStr("uint64");
static const u32 kFloatHash = Utils::HashStr("float");
static const u32 kIntHash = Utils::HashStr("int");
static const u32 kUintHash = Utils::HashStr("uint");
static const u32 kBoolHash = Utils::HashStr("bool");

static bool IsScalarConstructor(u32 nameHash, LiteralValue::Type* outType = nullptr) {
    if (nameHash == kDoubleHash || nameHash == kInt64Hash || nameHash == kUint64Hash) {
        if (outType) *outType = nameHash == kDoubleHash ? LiteralValue::DOUBLE :
                                nameHash == kInt64Hash ? LiteralValue::INT64 : LiteralValue::UINT64;
        return true;
    }
    if (nameHash == kFloatHash) {
        if (outType) *outType = LiteralValue::FLOAT;
        return true;
    }
    if (nameHash == kIntHash) {
        if (outType) *outType = LiteralValue::INT;
        return true;
    }
    if (nameHash == kUintHash) {
        if (outType) *outType = LiteralValue::UINT;
        return true;
    }
    if (nameHash == kBoolHash) {
        if (outType) *outType = LiteralValue::BOOL;
        return true;
    }
    return false;
}

// Check if a function call is a vector constructor
static bool IsVectorConstructor(u32 nameHash, LiteralValue::Type* outType = nullptr) {
    if (nameHash == kFloat2Hash || nameHash == kVec2Hash) {
        if (outType) *outType = LiteralValue::FLOAT2;
        return true;
    }
    if (nameHash == kFloat3Hash || nameHash == kVec3Hash) {
        if (outType) *outType = LiteralValue::FLOAT3;
        return true;
    }
    if (nameHash == kFloat4Hash || nameHash == kVec4Hash) {
        if (outType) *outType = LiteralValue::FLOAT4;
        return true;
    }
    if (nameHash == kInt2Hash || nameHash == kIvec2Hash) {
        if (outType) *outType = LiteralValue::INT2;
        return true;
    }
    if (nameHash == kInt3Hash || nameHash == kIvec3Hash) {
        if (outType) *outType = LiteralValue::INT3;
        return true;
    }
    if (nameHash == kInt4Hash || nameHash == kIvec4Hash) {
        if (outType) *outType = LiteralValue::INT4;
        return true;
    }
    if (nameHash == kUint2Hash) {
        if (outType) *outType = LiteralValue::UINT2;
        return true;
    }
    if (nameHash == kUint3Hash) {
        if (outType) *outType = LiteralValue::UINT3;
        return true;
    }
    if (nameHash == kUint4Hash) {
        if (outType) *outType = LiteralValue::UINT4;
        return true;
    }
    return false;
}

void CompileTimeEvaluatorSoA::Init(EvalStateSoA* state, Parser* parser, AST* ast) {
    state->parser = parser;
    state->pipeline = parser ? parser->currentPipeline : NodeRef::Null();
    state->owner = parser ? parser->currentPass : NodeRef::Null();
    if (parser && parser->symbolTable.inModuleScope)
        state->owner = NodeRef(ASTNodeType::MODULE, parser->symbolTable.currentModuleIndex);
    state->ast = ast;
    state->depth = 0;
    state->hasError = false;
    state->errorMsg[0] = '\0';
    state->errorLine = 0;
    state->errorColumn = 0;
    state->iterationLimit = 10000;
    state->iterationCount = 0;
    state->comptimeUser = nullptr;
    state->lookupComptimeBinding = nullptr;
    state->evaluateComptimeUpdate = nullptr;
    state->evaluateComptimeArray = nullptr;
    state->evaluateComptimeFunction = nullptr;
}

void CompileTimeEvaluatorSoA::SetError(EvalStateSoA* state, const char* msg) {
    state->hasError = true;
    strncpy(state->errorMsg, msg, sizeof(state->errorMsg) - 1);
    state->errorMsg[sizeof(state->errorMsg) - 1] = '\0';
}

template<class T>
static bool IntegerOp(BinaryOpType op, T left, T right, T* result) {
    // Use unsigned arithmetic for +, -, *, << so signed overflow (which is
    // undefined behaviour in C++) cannot be triggered by hostile or malformed
    // inputs. This matches the modular wrap semantics that SPIR-V, HLSL and
    // GLSL use for integer ops at run time.
    using U = std::make_unsigned_t<T>;
    U uleft = static_cast<U>(left);
    U uright = static_cast<U>(right);
    switch (op) {
        case BinaryOpType::ADD:      *result = static_cast<T>(uleft + uright); return true;
        case BinaryOpType::SUBTRACT: *result = static_cast<T>(uleft - uright); return true;
        case BinaryOpType::MULTIPLY: *result = static_cast<T>(uleft * uright); return true;
        case BinaryOpType::DIVIDE:
            // Signed minimum divided by -1 is not representable.
            if (right == 0) return false;
            if (std::is_signed_v<T> && left == std::numeric_limits<T>::min() && right == T(-1)) return false;
            *result = left / right;
            return true;
        case BinaryOpType::MODULO:
            if (right == 0) return false;
            if (std::is_signed_v<T> && left == std::numeric_limits<T>::min() && right == T(-1)) { *result = 0; return true; }
            *result = left % right;
            return true;
        case BinaryOpType::EQUALS: *result = (left == right) ? 1 : 0; return true;
        case BinaryOpType::NOT_EQUALS: *result = (left != right) ? 1 : 0; return true;
        case BinaryOpType::LESS: *result = (left < right) ? 1 : 0; return true;
        case BinaryOpType::GREATER: *result = (left > right) ? 1 : 0; return true;
        case BinaryOpType::LESS_EQUAL: *result = (left <= right) ? 1 : 0; return true;
        case BinaryOpType::GREATER_EQUAL: *result = (left >= right) ? 1 : 0; return true;
        case BinaryOpType::BITWISE_AND: *result = left & right; return true;
        case BinaryOpType::BITWISE_OR: *result = left | right; return true;
        case BinaryOpType::BITWISE_XOR: *result = left ^ right; return true;
        case BinaryOpType::LEFT_SHIFT: {
            // Refuse to fold when the shift count is out of range. Runtime
            // behaviour in every target backend is "undefined" here, so the
            // safest option is to not constant-fold it.
            if (uright >= sizeof(T) * CHAR_BIT) return false;
            *result = static_cast<T>(uleft << (unsigned)right);
            return true;
        }
        case BinaryOpType::RIGHT_SHIFT: {
            if (uright >= sizeof(T) * CHAR_BIT) return false;
            // Arithmetic right shift: SPIR-V OpShiftRightArithmetic, HLSL
            // signed `>>` and GLSL `>>` on signed types all sign-extend.
            // Implementation-defined in C++, but GCC/Clang both sign-extend,
            // which matches target semantics.
            *result = left >> right;
            return true;
        }
        default: return false;
    }
}

template<class T>
static bool FloatingOp(BinaryOpType op, T left, T right, T* result) {
    switch (op) {
        case BinaryOpType::ADD: *result = left + right; return true;
        case BinaryOpType::SUBTRACT: *result = left - right; return true;
        case BinaryOpType::MULTIPLY: *result = left * right; return true;
        case BinaryOpType::DIVIDE:
            if (right == 0.0f) return false;
            *result = left / right;
            return true;
        case BinaryOpType::MODULO:
            // Float `%` lowers to OP_FMOD (OpFMod), which floors:
            // x - y * floor(x / y). Fold it the same way constant
            // propagation does so folding never changes the result.
            if (right == 0.0f) return false;
            *result = left - right * std::floor(left / right);
            return true;
        default: return false;
    }
}

bool CompileTimeEvaluatorSoA::PerformIntOp(BinaryOpType op, int left, int right, int* result) {
    return IntegerOp(op, left, right, result);
}

bool CompileTimeEvaluatorSoA::PerformUintOp(BinaryOpType op, u32 left, u32 right, u32* result) {
    return IntegerOp(op, left, right, result);
}

bool CompileTimeEvaluatorSoA::PerformFloatOp(BinaryOpType op, float left, float right, float* result) {
    return FloatingOp(op, left, right, result);
}

bool CompileTimeEvaluatorSoA::PerformBoolOp(BinaryOpType op, bool left, bool right, bool* result) {
    switch (op) {
        case BinaryOpType::AND: *result = left && right; return true;
        case BinaryOpType::OR: *result = left || right; return true;
        case BinaryOpType::EQUALS: *result = (left == right); return true;
        case BinaryOpType::NOT_EQUALS: *result = (left != right); return true;
        default: return false;
    }
}

// Apply the same depth limit to both traversals, including constant
// expressions which no longer pass through the AST cloner.
struct EvalDepthGuard {
    EvalStateSoA* state;
    explicit EvalDepthGuard(EvalStateSoA* s) : state(s) { ++state->depth; }
    ~EvalDepthGuard() { --state->depth; }
};

bool CompileTimeEvaluatorSoA::CanEvaluateNode(EvalStateSoA* state, NodeRef node) {
    if (state->depth >= EvalStateSoA::MAX_DEPTH) {
        SetError(state, "Expression nesting too deep for constant evaluation");
        return false;
    }
    EvalDepthGuard depth(state);
    if (node.IsNull()) return false;

    switch (node.Type()) {
        case ASTNodeType::LITERAL:
            return true;

        case ASTNodeType::IDENTIFIER: {
            // Check if identifier refers to an eval constant
            const IdentifierData& ident = state->ast->GetIdentifier(node);
            if (state->lookupComptimeBinding) {
                const auto lookup = state->lookupComptimeBinding(state->comptimeUser, ident.name.nameHash, nullptr);
                if (lookup != ComptimeLookup::Missing) return lookup == ComptimeLookup::Value;
            }
            if (ident.requiresLocalBinding) return false;
            if (state->parser->allowBareVariantLookup &&
                state->parser->LookupActiveVariantBinding(ident.name.nameHash)) {
                return true;
            }
            Symbol* sym = SymbolTable::LookupAny(&state->parser->symbolTable, ident.name);
            if (sym) {
                if (sym->kind == SymbolKind::EVAL_CONSTANT) return true;
                if (sym->kind == SymbolKind::VARIABLE) {
                    VariableData& var = state->parser->symbolTable.variables[sym->index];
                    if (var.isEval && var.hasEvalValue) return true;
                }
            }
            return false;
        }

        case ASTNodeType::BINARY_OP: {
            const BinaryOpData& binOp = state->ast->GetBinaryOp(node);
            return CanEvaluateNode(state, binOp.left) && CanEvaluateNode(state, binOp.right);
        }

        case ASTNodeType::UNARY_OP: {
            const UnaryOpData& unaryOp = state->ast->GetUnaryOp(node);
            return CanEvaluateNode(state, unaryOp.operand);
        }

        case ASTNodeType::TERNARY_EXPRESSION: {
            const TernaryExprData& expr = state->ast->GetTernaryExpression(node);
            return CanEvaluateNode(state, expr.condition) && CanEvaluateNode(state, expr.trueExpr) &&
                   CanEvaluateNode(state, expr.falseExpr);
        }

        case ASTNodeType::FUNCTION_CALL: {
            // Only certain intrinsics can be evaluated at compile time
            const FunctionCallData& func = state->ast->GetFunctionCall(node);

            if (func.moduleObject.IsValid() || func.moduleQualifiedHash ||
                (func.flags & (FunctionCallFlags::IS_METHOD_CALL | FunctionCallFlags::IS_MODULE_FUNCTION)))
                return false;

            if (IsScalarConstructor(func.name.nameHash) && func.arguments.count == 1) {
                return CanEvaluateNode(state, func.arguments[0]);
            }

            // Check for vector constructors first (float2, float3, float4, etc.)
            if (IsVectorConstructor(func.name.nameHash)) {
                // All arguments must be evaluable
                for (u32 i = 0; i < func.arguments.count; i++) {
                    if (!CanEvaluateNode(state, func.arguments[i])) return false;
                }
                return true;
            }

            if (!(func.flags & FunctionCallFlags::IS_INTRINSIC)) {
                if (state->evaluateComptimeFunction &&
                    state->evaluateComptimeFunction(state->comptimeUser, node, nullptr,
                                                     func.arguments.count, nullptr)) {
                    for (u32 i = 0; i < func.arguments.count; ++i) {
                        if (!CanEvaluateNode(state, func.arguments[i])) return false;
                    }
                    return true;
                }
                // Check for user-defined eval functions
                const u32 argCount = func.arguments.count;
                std::vector<OverloadTypeMask> argMasks(argCount);
                for (u32 i = 0; i < argCount; i++) {
                    TypeInfo argType = state->parser->GetExpressionType(func.arguments[i]);
                    argMasks[i] = MakeOverloadMask(argType);
                }
                Symbol* sym = SymbolTable::LookupFunctionOverload(&state->parser->symbolTable,
                    func.name, argMasks.data(), argCount);
                if (!sym || sym->kind != SymbolKind::FUNCTION) return false;
                if (!state->parser->symbolTable.functions[sym->index].isEval) return false;
            }
            // All arguments must be evaluable
            for (u32 i = 0; i < func.arguments.count; i++) {
                if (!CanEvaluateNode(state, func.arguments[i])) return false;
            }
            return true;
        }

        case ASTNodeType::ARRAY_ACCESS:
            return state->evaluateComptimeArray && state->evaluateComptimeArray(state, node, nullptr);

        case ASTNodeType::MEMBER_ACCESS: {
            // Check if this is a module-qualified constant access (e.g., Math::PI)
            const MemberAccessData& access = state->ast->GetMemberAccess(node);
            if (!access.isModuleQualified && access.member.nameHash == Utils::HashStr("length") &&
                state->evaluateComptimeArray) return state->evaluateComptimeArray(state, node, nullptr);
            if (access.object.Type() == ASTNodeType::IDENTIFIER) {
                const IdentifierData& objectIdent = state->ast->GetIdentifier(access.object);
                if (objectIdent.identifierKind == SpecialIdentifier::VARIANTS &&
                    state->parser->LookupActiveVariantBinding(access.member.nameHash)) {
                    return true;
                }
            }
            if (!access.isModuleQualified) {
                // A swizzle of a compile-time scalar or vector.
                u8 indices[4] = {};
                u32 length = 0;
                return CanEvaluateNode(state, access.object) &&
                       Utils::DecodeSwizzleByHash(access.member.nameHash, access.member.nameLength,
                                                  indices, &length);
            }
            if (access.isModuleQualified) {
                // Get the module name from the object (should be an identifier)
                if (access.object.Type() != ASTNodeType::IDENTIFIER) return false;
                const IdentifierData& moduleIdent = state->ast->GetIdentifier(access.object);

                // Local enum access that remained deferred until parse completed
                Symbol* enumSym = SymbolTable::LookupByHash(&state->parser->symbolTable, moduleIdent.name.nameHash);
                if (enumSym && (enumSym->kind == SymbolKind::ENUM || enumSym->kind == SymbolKind::ENUM_SYMBOL)) {
                    return true;
                }

                // Look up as a qualified name (Module::member). The parser
                // canonicalizes aliases when it creates the member access.
                u32 qualifiedHash = access.qualifiedNameHash;
                if (qualifiedHash == 0) {
                    std::string moduleName = moduleIdent.name.ToString(state->parser->sourceBase());
                    std::string memberName = access.member.ToString(state->parser->sourceBase());
                    std::string qualifiedName = moduleName + "::" + memberName;
                    qualifiedHash = Utils::HashStr(qualifiedName.c_str());
                }

                Symbol* sym = SymbolTable::LookupByHash(&state->parser->symbolTable, qualifiedHash);
                if (sym && sym->kind == SymbolKind::EVAL_CONSTANT) return true;
                if (sym && sym->kind == SymbolKind::VARIABLE) {
                    VariableData& var = state->parser->symbolTable.variables[sym->index];
                    if (var.isEval && var.hasEvalValue) return true;
                }
            }
            return false;
        }

        default:
            return false;
    }
}

bool CompileTimeEvaluatorSoA::EvaluateBinaryOp(EvalStateSoA* state, NodeRef node, LiteralValue* outValue) {
    const BinaryOpData& binOp = state->ast->GetBinaryOp(node);

    LiteralValue leftVal, rightVal;
    if (!EvaluateNode(state, binOp.left, &leftVal)) return false;
    if (binOp.op == BinaryOpType::AND || binOp.op == BinaryOpType::OR) {
        bool left, right;
        if (!ScalarCondition(leftVal, &left)) return false;
        outValue->type = LiteralValue::BOOL;
        if ((binOp.op == BinaryOpType::AND && !left) || (binOp.op == BinaryOpType::OR && left)) {
            outValue->boolValue = left;
            return true;
        }
        if (!EvaluateNode(state, binOp.right, &rightVal) || !ScalarCondition(rightVal, &right)) return false;
        outValue->boolValue = right;
        return true;
    }
    if (!EvaluateNode(state, binOp.right, &rightVal)) return false;

    return EvaluateBinaryValues(state, binOp.op, leftVal, rightVal, outValue);
}

// Cast directly from the source type. Routing integer conversions through
// double would discard low bits above 2^53.
template<class T>
static bool CastWideScalar(T x, LiteralValue::Type target, LiteralValue* result) {
    auto integer = [x]<class I>(I* out) {
        if constexpr (std::is_floating_point_v<T>) {
            // Reject undefined float-to-integer conversions before the host cast.
            const T limit = std::ldexp(T(1), std::numeric_limits<I>::digits);
            if (!std::isfinite(x) || x >= limit || x < (std::is_signed_v<I> ? -limit : T(0))) return false;
        }
        *out = static_cast<I>(x);
        return true;
    };
    LiteralValue v{};
    v.type = target;
    switch (target) {
        case LiteralValue::BOOL: v.boolValue = x != 0; break;
        case LiteralValue::FLOAT: v.floatValue = static_cast<float>(x); break;
        case LiteralValue::DOUBLE: v.wideBits = std::bit_cast<u64>(static_cast<double>(x)); break;
        case LiteralValue::INT: if (!integer(&v.intValue)) return false; break;
        case LiteralValue::UINT: if (!integer(&v.uintValue)) return false; break;
        case LiteralValue::UINT64: if (!integer(&v.wideBits)) return false; break;
        case LiteralValue::INT64: {
            s64 signedValue;
            if (!integer(&signedValue)) return false;
            v.wideBits = static_cast<u64>(signedValue);
            break;
        }
        default: return false;
    }
    *result = v;
    return true;
}

static bool ConvertWideScalar(const LiteralValue& input, LiteralValue::Type type, LiteralValue* out) {
    switch (input.type) {
        case LiteralValue::DOUBLE: return CastWideScalar(std::bit_cast<double>(input.wideBits), type, out);
        case LiteralValue::INT64: return CastWideScalar(static_cast<s64>(input.wideBits), type, out);
        case LiteralValue::UINT64: return CastWideScalar(input.wideBits, type, out);
        case LiteralValue::INT: return CastWideScalar(input.intValue, type, out);
        case LiteralValue::UINT: return CastWideScalar(input.uintValue, type, out);
        case LiteralValue::FLOAT: return CastWideScalar(input.floatValue, type, out);
        case LiteralValue::BOOL: return CastWideScalar(input.boolValue, type, out);
        default: return false;
    }
}

bool CompileTimeEvaluatorSoA::CoerceWideLiteral(CoreType type, LiteralValue* value) {
    if (value->type == LiteralValue::BOOL) return false;
    switch (type) {
        case CoreType::INT64: return ConvertWideScalar(*value, LiteralValue::INT64, value);
        case CoreType::UINT64: return ConvertWideScalar(*value, LiteralValue::UINT64, value);
        case CoreType::DOUBLE: return ConvertWideScalar(*value, LiteralValue::DOUBLE, value);
        default: return false;
    }
}

template<class T>
static bool EvaluateWideOp(BinaryOpType op, T a, T b, LiteralValue* out) {
    out->type = LiteralValue::BOOL;
    switch (op) {
        case BinaryOpType::EQUALS: out->boolValue = a == b; return true;
        case BinaryOpType::NOT_EQUALS: out->boolValue = a != b; return true;
        case BinaryOpType::LESS: out->boolValue = a < b; return true;
        case BinaryOpType::GREATER: out->boolValue = a > b; return true;
        case BinaryOpType::LESS_EQUAL: out->boolValue = a <= b; return true;
        case BinaryOpType::GREATER_EQUAL: out->boolValue = a >= b; return true;
        default: break;
    }
    T result;
    if constexpr (std::is_floating_point_v<T>) {
        if (!FloatingOp(op, a, b, &result)) return false;
        out->type = LiteralValue::DOUBLE;
    } else {
        if (!IntegerOp(op, a, b, &result)) return false;
        out->type = std::is_signed_v<T> ? LiteralValue::INT64 : LiteralValue::UINT64;
    }
    out->wideBits = std::bit_cast<u64>(result);
    return true;
}

bool CompileTimeEvaluatorSoA::EvaluateBinaryValues(EvalStateSoA* state, BinaryOpType op,
                                                  LiteralValue leftVal, LiteralValue rightVal,
                                                  LiteralValue* outValue) {
    if (leftVal.IsWideScalar() || rightVal.IsWideScalar()) {
        auto type = leftVal.IsWideScalar() ? leftVal.type : rightVal.type;
        if (leftVal.type == LiteralValue::DOUBLE || rightVal.type == LiteralValue::DOUBLE)
            type = LiteralValue::DOUBLE;
        else if (leftVal.type == LiteralValue::FLOAT || rightVal.type == LiteralValue::FLOAT)
            return false;
        if (leftVal.type == LiteralValue::BOOL || rightVal.type == LiteralValue::BOOL ||
            !ConvertWideScalar(leftVal, type, &leftVal) || !ConvertWideScalar(rightVal, type, &rightVal))
            return false;
        u64 a = leftVal.wideBits, b = rightVal.wideBits;
        if (type == LiteralValue::DOUBLE)
            return EvaluateWideOp(op, std::bit_cast<double>(a), std::bit_cast<double>(b), outValue);
        if (type == LiteralValue::INT64)
            return EvaluateWideOp(op, static_cast<s64>(a), static_cast<s64>(b), outValue);
        return EvaluateWideOp(op, a, b, outValue);
    }
    // A uint scalar beside a float scalar promotes to float, like an int does
    // below, and takes the scalar float path (comparisons and % included).
    if (leftVal.type == LiteralValue::UINT && rightVal.type == LiteralValue::FLOAT) {
        leftVal.floatValue = static_cast<float>(leftVal.uintValue);
        leftVal.type = LiteralValue::FLOAT;
    } else if (leftVal.type == LiteralValue::FLOAT && rightVal.type == LiteralValue::UINT) {
        rightVal.floatValue = static_cast<float>(rightVal.uintValue);
        rightVal.type = LiteralValue::FLOAT;
    }

    if (leftVal.IsVector() || rightVal.IsVector() ||
        leftVal.type == LiteralValue::UINT || rightVal.type == LiteralValue::UINT) {
        return EvaluateLaneBinaryOp(state, op, leftVal, rightVal, outValue);
    }

    // Type coercion: promote int to float if needed
    if (leftVal.type == LiteralValue::INT && rightVal.type == LiteralValue::FLOAT) {
        leftVal.floatValue = static_cast<float>(leftVal.intValue);
        leftVal.type = LiteralValue::FLOAT;
    } else if (leftVal.type == LiteralValue::FLOAT && rightVal.type == LiteralValue::INT) {
        rightVal.floatValue = static_cast<float>(rightVal.intValue);
        rightVal.type = LiteralValue::FLOAT;
    }

    // Perform operation based on types
    if (leftVal.type == LiteralValue::INT && rightVal.type == LiteralValue::INT) {
        int result;
        if (!PerformIntOp(op, leftVal.intValue, rightVal.intValue, &result)) {
            SetError(state, "Integer operation failed (division by zero?)");
            return false;
        }

        // Comparison operators return bool
        if (op == BinaryOpType::EQUALS || op == BinaryOpType::NOT_EQUALS ||
            op == BinaryOpType::LESS || op == BinaryOpType::GREATER ||
            op == BinaryOpType::LESS_EQUAL || op == BinaryOpType::GREATER_EQUAL) {
            outValue->type = LiteralValue::BOOL;
            outValue->boolValue = (result != 0);
        } else {
            outValue->type = LiteralValue::INT;
            outValue->intValue = result;
        }
        return true;

    } else if (leftVal.type == LiteralValue::FLOAT && rightVal.type == LiteralValue::FLOAT) {
        // Handle comparison operators separately
        if (op == BinaryOpType::EQUALS || op == BinaryOpType::NOT_EQUALS ||
            op == BinaryOpType::LESS || op == BinaryOpType::GREATER ||
            op == BinaryOpType::LESS_EQUAL || op == BinaryOpType::GREATER_EQUAL) {
            bool result = false;
            switch (op) {
                case BinaryOpType::EQUALS: result = (leftVal.floatValue == rightVal.floatValue); break;
                case BinaryOpType::NOT_EQUALS: result = (leftVal.floatValue != rightVal.floatValue); break;
                case BinaryOpType::LESS: result = (leftVal.floatValue < rightVal.floatValue); break;
                case BinaryOpType::GREATER: result = (leftVal.floatValue > rightVal.floatValue); break;
                case BinaryOpType::LESS_EQUAL: result = (leftVal.floatValue <= rightVal.floatValue); break;
                case BinaryOpType::GREATER_EQUAL: result = (leftVal.floatValue >= rightVal.floatValue); break;
                default: break;
            }
            outValue->type = LiteralValue::BOOL;
            outValue->boolValue = result;
            return true;
        }

        float result;
        if (!PerformFloatOp(op, leftVal.floatValue, rightVal.floatValue, &result)) {
            SetError(state, "Float operation failed");
            return false;
        }
        outValue->type = LiteralValue::FLOAT;
        outValue->floatValue = result;
        return true;

    } else if (leftVal.type == LiteralValue::BOOL && rightVal.type == LiteralValue::BOOL) {
        bool result;
        if (!PerformBoolOp(op, leftVal.boolValue, rightVal.boolValue, &result)) {
            SetError(state, "Boolean operation failed");
            return false;
        }
        outValue->type = LiteralValue::BOOL;
        outValue->boolValue = result;
        return true;
    }

    SetError(state, "Type mismatch in binary operation");
    return false;
}

bool CompileTimeEvaluatorSoA::EvaluateUnaryOp(EvalStateSoA* state, NodeRef node, LiteralValue* outValue) {
    const UnaryOpData& unaryOp = state->ast->GetUnaryOp(node);

    if (unaryOp.op == UnaryOpType::PRE_INCREMENT || unaryOp.op == UnaryOpType::POST_INCREMENT ||
        unaryOp.op == UnaryOpType::PRE_DECREMENT || unaryOp.op == UnaryOpType::POST_DECREMENT) {
        return state->evaluateComptimeUpdate && state->evaluateComptimeUpdate(state, node, outValue);
    }

    LiteralValue operandVal;
    if (!EvaluateNode(state, unaryOp.operand, &operandVal)) return false;

    if (operandVal.IsWideScalar()) {
        *outValue = operandVal;
        if (unaryOp.op == UnaryOpType::NEGATE) {
            if (operandVal.type == LiteralValue::DOUBLE) outValue->wideBits ^= u64(1) << 63;
            else outValue->wideBits = 0 - operandVal.wideBits;
            return true;
        }
        if (unaryOp.op == UnaryOpType::BITWISE_NOT && operandVal.type != LiteralValue::DOUBLE) {
            outValue->wideBits = ~operandVal.wideBits;
            return true;
        }
        if (unaryOp.op == UnaryOpType::NOT) {
            bool truth;
            if (!ScalarCondition(operandVal, &truth)) return false;
            outValue->type = LiteralValue::BOOL;
            outValue->boolValue = !truth;
            return true;
        }
        return false;
    }
    if (operandVal.IsVector() || operandVal.type == LiteralValue::UINT) {
        return EvaluateLaneUnaryOp(state, unaryOp.op, operandVal, outValue);
    }

    switch (unaryOp.op) {
        case UnaryOpType::NEGATE:
            if (operandVal.type == LiteralValue::INT) {
                outValue->type = LiteralValue::INT;
                outValue->intValue = (int)(0u - (u32)operandVal.intValue);
                return true;
            } else if (operandVal.type == LiteralValue::FLOAT) {
                outValue->type = LiteralValue::FLOAT;
                outValue->floatValue = -operandVal.floatValue;
                return true;
            }
            break;

        case UnaryOpType::NOT:
            if (operandVal.type == LiteralValue::BOOL) {
                outValue->type = LiteralValue::BOOL;
                outValue->boolValue = !operandVal.boolValue;
                return true;
            }
            // Also support !int (0 is false, non-zero is true)
            if (operandVal.type == LiteralValue::INT) {
                outValue->type = LiteralValue::BOOL;
                outValue->boolValue = (operandVal.intValue == 0);
                return true;
            }
            break;

        case UnaryOpType::BITWISE_NOT:
            if (operandVal.type == LiteralValue::INT) {
                outValue->type = LiteralValue::INT;
                outValue->intValue = ~operandVal.intValue;
                return true;
            }
            break;

        case UnaryOpType::PRE_INCREMENT:
        case UnaryOpType::POST_INCREMENT:
        case UnaryOpType::PRE_DECREMENT:
        case UnaryOpType::POST_DECREMENT:
            break; // Handled above through the mutable comptime environment.

        case UnaryOpType::ADDRESS_OF:
        case UnaryOpType::DEREFERENCE:
            break;
    }

    SetError(state, "Invalid unary operation");
    return false;
}

bool CompileTimeEvaluatorSoA::EvaluateLaneBinaryOp(EvalStateSoA* state, BinaryOpType op,
                                                   LiteralValue left, LiteralValue right,
                                                   LiteralValue* outValue) {
    LaneKind leftKind = GetLaneKind(left.type);
    LaneKind rightKind = GetLaneKind(right.type);
    const bool mixedIntegers = (leftKind == LaneKind::INT && rightKind == LaneKind::UINT) ||
                               (leftKind == LaneKind::UINT && rightKind == LaneKind::INT);
    if (mixedIntegers) {
        // Match IR lowering. Integer operations keep the bits, unlike
        // assignment to a declared eval variable, which checks the range.
        const bool scalarLeft = !left.IsVector() && right.IsVector();
        LiteralValue& value = scalarLeft ? left : right;
        const LaneKind kind = scalarLeft ? rightKind : leftKind;
        const u32 count = value.VectorSize();
        for (u32 i = 0; i < count; ++i) {
            if (kind == LaneKind::UINT) value.uintVec[i] = static_cast<u32>(value.intVec[i]);
            else value.intVec[i] = static_cast<s32>(value.uintVec[i]);
        }
        value.type = MakeLaneType(kind, count);
        leftKind = rightKind = kind;
    } else if (leftKind != rightKind) {
        if (rightKind == LaneKind::FLOAT && ConvertScalarLane(&left, rightKind)) leftKind = rightKind;
        else if (leftKind == LaneKind::FLOAT && ConvertScalarLane(&right, leftKind)) rightKind = leftKind;
    }
    const u32 leftCount = left.VectorSize();
    const u32 rightCount = right.VectorSize();
    if (leftKind == LaneKind::NONE || leftKind != rightKind ||
        (left.IsVector() && right.IsVector() && leftCount != rightCount)) {
        SetError(state, "Type mismatch in binary operation");
        return false;
    }

    const bool isVector = left.IsVector() || right.IsVector();
    if (isVector && IsComparisonOp(op)) {
        SetError(state, "Vector comparisons cannot be evaluated at compile time");
        return false;
    }

    const u32 count = leftCount > rightCount ? leftCount : rightCount;
    LiteralValue result{};
    result.type = MakeLaneType(leftKind, count);
    for (u32 i = 0; i < count; i++) {
        const u32 l = left.IsVector() ? i : 0;
        const u32 r = right.IsVector() ? i : 0;
        bool ok = false;
        switch (leftKind) {
            case LaneKind::FLOAT:
                ok = PerformFloatOp(op, left.floatVec[l], right.floatVec[r], &result.floatVec[i]);
                break;
            case LaneKind::INT:
                ok = PerformIntOp(op, left.intVec[l], right.intVec[r], &result.intVec[i]);
                break;
            default:
                ok = PerformUintOp(op, left.uintVec[l], right.uintVec[r], &result.uintVec[i]);
                break;
        }
        if (!ok) {
            SetError(state, "Compile-time operation failed (division by zero?)");
            return false;
        }
    }

    if (IsComparisonOp(op)) {
        outValue->type = LiteralValue::BOOL;
        outValue->boolValue = result.uintVec[0] != 0;
        return true;
    }
    *outValue = result;
    return true;
}

bool CompileTimeEvaluatorSoA::EvaluateLaneUnaryOp(EvalStateSoA* state, UnaryOpType op,
                                                  const LiteralValue& operand, LiteralValue* outValue) {
    const LaneKind kind = GetLaneKind(operand.type);
    const bool negate = op == UnaryOpType::NEGATE;
    if (kind == LaneKind::NONE || (!negate && op != UnaryOpType::BITWISE_NOT) ||
        (!negate && kind == LaneKind::FLOAT)) {
        SetError(state, "Invalid unary operation");
        return false;
    }
    LiteralValue result = operand;
    for (u32 i = 0; i < operand.VectorSize(); i++) {
        switch (kind) {
            case LaneKind::FLOAT:
                result.floatVec[i] = -operand.floatVec[i];
                break;
            case LaneKind::INT:
                result.intVec[i] = negate ? (int)(0u - (u32)operand.intVec[i]) : ~operand.intVec[i];
                break;
            default:
                result.uintVec[i] = negate ? 0u - operand.uintVec[i] : ~operand.uintVec[i];
                break;
        }
    }
    *outValue = result;
    return true;
}

LiteralValue CompileTimeEvaluatorSoA::ReadLanes(const LiteralValue& vector, const u8* lanes, u32 length) {
    LiteralValue result{};
    const auto kind = GetLaneKind(vector.type);
    result.type = MakeLaneType(kind, length);
    for (u32 i = 0; i < length; ++i) CopyLane(kind, vector, lanes[i], &result, i);
    return result;
}

bool CompileTimeEvaluatorSoA::EvaluateSwizzle(EvalStateSoA* state, NodeRef node, LiteralValue* outValue) {
    const MemberAccessData& access = state->ast->GetMemberAccess(node);
    LiteralValue object;
    if (!EvaluateNode(state, access.object, &object)) return false;

    u8 indices[4] = {};
    u32 length = 0;
    if (object.type == LiteralValue::STRING ||
        !Utils::DecodeSwizzleByHash(access.member.nameHash, access.member.nameLength, indices, &length)) {
        SetError(state, "Non-module member access cannot be evaluated at compile time");
        return false;
    }
    if (!object.IsVector()) {
        if (length != 1 || indices[0] != 0) {
            SetError(state, "A scalar only has the single component .x or .r");
            return false;
        }
        *outValue = object;
        return true;
    }
    for (u32 i = 0; i < length; i++) {
        if (indices[i] >= object.VectorSize()) {
            SetError(state, "Swizzle component is out of range");
            return false;
        }
    }
    *outValue = ReadLanes(object, indices, length);
    return true;
}

bool CompileTimeEvaluatorSoA::StoreLanes(LiteralValue* vector, const u8* indices, u32 length, LiteralValue value) {
    const LaneKind kind = GetLaneKind(vector->type);
    if (length == 1) {
        if (!ConvertScalarLane(&value, kind)) return false;
    } else if (value.type != MakeLaneType(kind, length)) {
        return false;
    }
    for (u32 i = 0; i < length; i++) {
        CopyLane(kind, value, i, vector, indices[i]);
    }
    return true;
}

// Type-named helpers can be visible through a using declaration, a pass,
// or a pipeline. The parser's local symbol scopes have already ended when
// the interpreter expands a stage. Consult the same declarations as lowering.
static const FunctionDeclData* FindConstructorOverload(EvalStateSoA* state, const FunctionCallData& call,
                                                       const LiteralValue* args, u32 count) {
    AST& ast = *state->ast;
    auto& symbols = state->parser->symbolTable;
    OverloadTypeMask local[4];
    std::vector<OverloadTypeMask> extra;
    if (count > std::size(local)) extra.resize(count);
    auto* masks = extra.empty() ? local : extra.data();
    for (u32 i = 0; i < count; ++i)
        masks[i] = MakeOverloadMask(MakeTypeInfoForConstant(args[i]));

    auto matches = [&](const FunctionDeclData& fn, NodeRef) {
        if (fn.parameters.count != count) return false;
        for (u32 j = 0; j < count; ++j) {
            const auto param = FunctionParameterMask(&ast, fn, j, masks, [&](u32 hash) {
                return MakeOverloadMaskFromTypeHash(SymbolTable::ResolveTypeAliasHash(&symbols, hash));
            });
            if (!OverloadMaskMatches(param, masks[j])) return false;
        }
        return true;
    };
    const auto owner = state->owner;
    const auto module = owner.Type() == ASTNodeType::MODULE ? owner.Index() : UINT32_MAX;
    const auto pass = owner.Type() == ASTNodeType::PASS ? owner : NodeRef::Null();
    const auto selected = SymbolTable::FindVisibleFunction(ast, &symbols, call, UINT32_MAX,
                                                           module, state->pipeline, pass, matches);
    return selected.function.IsValid() ? &ast.GetFunction(selected.function) : nullptr;
}

bool CompileTimeEvaluatorSoA::EvaluateFunctionCall(EvalStateSoA* state, NodeRef node, LiteralValue* outValue) {
    const FunctionCallData& func = state->ast->GetFunctionCall(node);

    // Evaluate arguments first
    const u32 argCount = func.arguments.count;
    // Keep constructors and small calls allocation-free. The eval hook
    // distinguishes a zero-argument call from a query by its non-null args.
    LiteralValue localArgs[16];
    std::vector<LiteralValue> largeArgs;
    LiteralValue* args = localArgs;
    if (argCount > std::size(localArgs)) {
        largeArgs.resize(argCount);
        args = largeArgs.data();
    }

    for (u32 i = 0; i < argCount; i++) {
        if (!EvaluateNode(state, func.arguments[i], &args[i])) {
            return false;
        }
    }

    // Handle common intrinsics
    u32 nameHash = func.name.nameHash;

    LiteralValue::Type scalarType, vecType;
    const bool scalarCtor = IsScalarConstructor(nameHash, &scalarType);
    const bool vectorCtor = IsVectorConstructor(nameHash, &vecType);
    // As in IR lowering, an exact user overload wins over a constructor.
    // The argument values give us the types even after parser scopes pop.
    if ((scalarCtor || vectorCtor) && state->parser) {
        const u32 last = state->parser->constructorDeclarations.Find(nameHash);
        if (last) {
            if (!state->comptimeUser && state->parser->current < last) return false;
            if (const auto* selected = FindConstructorOverload(state, func, args, argCount))
                return selected->isEval && state->evaluateComptimeFunction &&
                       state->evaluateComptimeFunction(state->comptimeUser, node, args, argCount, outValue);
        }
    }

    if (scalarCtor) {
        if (argCount != 1) {
            SetError(state, "Scalar constructor requires exactly one argument");
            return false;
        }

        outValue->type = scalarType;
        if (outValue->IsWideScalar() || args[0].IsWideScalar())
            return ConvertWideScalar(args[0], scalarType, outValue);
        switch (scalarType) {
            case LiteralValue::FLOAT:
                if (args[0].type == LiteralValue::FLOAT) outValue->floatValue = args[0].floatValue;
                else if (args[0].type == LiteralValue::INT) outValue->floatValue = (float)args[0].intValue;
                else if (args[0].type == LiteralValue::UINT) outValue->floatValue = (float)args[0].uintValue;
                else if (args[0].type == LiteralValue::BOOL) outValue->floatValue = args[0].boolValue ? 1.0f : 0.0f;
                else return false;
                return true;
            case LiteralValue::INT:
                if (args[0].type == LiteralValue::INT) outValue->intValue = args[0].intValue;
                else if (args[0].type == LiteralValue::UINT) outValue->intValue = (int)args[0].uintValue;
                else if (args[0].type == LiteralValue::FLOAT) outValue->intValue = SafeFloatToInt(args[0].floatValue);
                else if (args[0].type == LiteralValue::BOOL) outValue->intValue = args[0].boolValue ? 1 : 0;
                else return false;
                return true;
            case LiteralValue::UINT:
                if (args[0].type == LiteralValue::UINT) outValue->uintValue = args[0].uintValue;
                else if (args[0].type == LiteralValue::INT) outValue->uintValue = (u32)args[0].intValue;
                else if (args[0].type == LiteralValue::FLOAT) outValue->uintValue = SafeFloatToUint(args[0].floatValue);
                else if (args[0].type == LiteralValue::BOOL) outValue->uintValue = args[0].boolValue ? 1u : 0u;
                else return false;
                return true;
            case LiteralValue::BOOL:
                if (args[0].type == LiteralValue::BOOL) outValue->boolValue = args[0].boolValue;
                else if (args[0].type == LiteralValue::INT) outValue->boolValue = args[0].intValue != 0;
                else if (args[0].type == LiteralValue::UINT) outValue->boolValue = args[0].uintValue != 0;
                else if (args[0].type == LiteralValue::FLOAT) outValue->boolValue = args[0].floatValue != 0.0f;
                else return false;
                return true;
            default:
                return false;
        }
    }

    // Materialize numeric vector constructors without losing unsigned lanes.
    if (vectorCtor) {
        outValue->type = vecType;
        u8 expectedComponents = 0;
        bool isFloat = (vecType == LiteralValue::FLOAT2 || vecType == LiteralValue::FLOAT3 || vecType == LiteralValue::FLOAT4);
        bool isUnsigned = (vecType >= LiteralValue::UINT2 && vecType <= LiteralValue::UINT4);

        switch (vecType) {
            case LiteralValue::FLOAT2: case LiteralValue::INT2: case LiteralValue::UINT2: expectedComponents = 2; break;
            case LiteralValue::FLOAT3: case LiteralValue::INT3: case LiteralValue::UINT3: expectedComponents = 3; break;
            case LiteralValue::FLOAT4: case LiteralValue::INT4: case LiteralValue::UINT4: expectedComponents = 4; break;
            default: break;
        }

        u32 providedComponents = 0;
        for (u32 i = 0; i < argCount; ++i) {
            if (args[i].IsWideScalar()) {
                auto scalar = isFloat ? LiteralValue::FLOAT : isUnsigned ? LiteralValue::UINT : LiteralValue::INT;
                if (!ConvertWideScalar(args[i], scalar, &args[i])) return false;
            }
            if (!args[i].IsVector() && args[i].type != LiteralValue::FLOAT &&
                args[i].type != LiteralValue::INT && args[i].type != LiteralValue::UINT &&
                args[i].type != LiteralValue::BOOL) {
                SetError(state, "Vector constructor requires numeric or bool components");
                return false;
            }
            providedComponents += args[i].VectorSize();
        }
        if (!(argCount == 1 ? providedComponents == 1 || providedComponents >= expectedComponents
                           : providedComponents == expectedComponents)) {
            SetError(state, "Vector constructor has incorrect component count");
            return false;
        }

        // Initialize to zero
        for (u8 i = 0; i < 4; i++) {
            if (isFloat) outValue->floatVec[i] = 0.0f;
            else outValue->intVec[i] = 0;
        }

        // Handle different constructor patterns:
        // 1. float3(x, y, z) - individual components
        // 2. float3(scalar) - broadcast scalar to all components
        // 3. float4(vec3, w) - combine smaller vector with scalar(s)
        u8 componentIndex = 0;
        for (u32 i = 0; i < argCount && componentIndex < expectedComponents; i++) {
            if (args[i].IsVector()) {
                // Copy components from vector argument
                u8 srcSize = args[i].VectorSize();
                bool srcIsFloat = (args[i].type >= LiteralValue::FLOAT2 && args[i].type <= LiteralValue::FLOAT4);
                bool srcIsUnsigned = (args[i].type >= LiteralValue::UINT2 && args[i].type <= LiteralValue::UINT4);
                for (u8 j = 0; j < srcSize && componentIndex < expectedComponents; j++) {
                    if (isFloat) {
                        outValue->floatVec[componentIndex++] = srcIsFloat ? args[i].floatVec[j]
                            : srcIsUnsigned ? (float)args[i].uintVec[j] : (float)args[i].intVec[j];
                    } else if (isUnsigned) {
                        outValue->uintVec[componentIndex++] = srcIsUnsigned ? args[i].uintVec[j]
                            : srcIsFloat ? SafeFloatToUint(args[i].floatVec[j]) : (u32)args[i].intVec[j];
                    } else {
                        outValue->intVec[componentIndex++] = srcIsFloat ? SafeFloatToInt(args[i].floatVec[j])
                            : srcIsUnsigned ? (int)args[i].uintVec[j] : args[i].intVec[j];
                    }
                }
            } else {
                // Scalar argument
                float fval = 0.0f;
                int ival = 0;
                u32 uval = 0;
                switch (args[i].type) {
                    case LiteralValue::FLOAT: fval = args[i].floatValue; ival = SafeFloatToInt(fval); uval = SafeFloatToUint(fval); break;
                    case LiteralValue::INT: ival = args[i].intValue; fval = (float)ival; uval = (u32)ival; break;
                    case LiteralValue::UINT: uval = args[i].uintValue; ival = (int)uval; fval = (float)uval; break;
                    case LiteralValue::BOOL: ival = args[i].boolValue ? 1 : 0; uval = (u32)ival; fval = (float)ival; break;
                    default: break;
                }

                if (argCount == 1) {
                    // Broadcast single scalar to all components
                    for (u8 j = 0; j < expectedComponents; j++) {
                        if (isFloat) outValue->floatVec[j] = fval;
                        else if (isUnsigned) outValue->uintVec[j] = uval;
                        else outValue->intVec[j] = ival;
                    }
                    componentIndex = expectedComponents;
                } else {
                    // Single component
                    if (isFloat) outValue->floatVec[componentIndex++] = fval;
                    else if (isUnsigned) outValue->uintVec[componentIndex++] = uval;
                    else outValue->intVec[componentIndex++] = ival;
                }
            }
        }
        return true;
    }

    // Keep wide arguments out of the 32-bit intrinsic paths below. In
    // particular, their float promotion helpers assume an int payload.
    if (func.flags & FunctionCallFlags::IS_INTRINSIC) {
        bool wide = false;
        for (u32 i = 0; i < argCount; ++i) wide |= args[i].IsWideScalar();
        if (wide) {
            if (!args[0].IsWideScalar()) return false;
            const auto type = args[0].type;
            *outValue = args[0];
            if (argCount == 1) {
                if (nameHash == Utils::HashStr("abs") && type == LiteralValue::INT64) {
                    if (static_cast<s64>(outValue->wideBits) < 0) outValue->wideBits = 0 - outValue->wideBits;
                    return true;
                }
                if (type != LiteralValue::DOUBLE) return false;
                double x = std::bit_cast<double>(args[0].wideBits);
                if (nameHash == Utils::HashStr("abs")) x = std::fabs(x);
                else if (nameHash == Utils::HashStr("sqrt")) x = std::sqrt(x);
                else if (nameHash == Utils::HashStr("floor")) x = std::floor(x);
                else if (nameHash == Utils::HashStr("ceil")) x = std::ceil(x);
                else return false;
                outValue->wideBits = std::bit_cast<u64>(x);
                return true;
            }
            const bool clamp = nameHash == Utils::HashStr("clamp") && argCount == 3;
            const bool min = nameHash == Utils::HashStr("min");
            if (!clamp && !min && nameHash != Utils::HashStr("max")) return false;
            for (u32 i = 1; i < argCount; ++i) {
                if (args[i].type != type) {
                    if (args[i].IsWideScalar() || args[i].type == LiteralValue::BOOL ||
                        (args[i].type == LiteralValue::FLOAT && type != LiteralValue::DOUBLE) ||
                        !ConvertWideScalar(args[i], type, &args[i])) return false;
                }
                // clamp(x, low, high) is min(max(x, low), high).
                const auto op = min || (clamp && i == 2) ? BinaryOpType::LESS : BinaryOpType::GREATER;
                LiteralValue replace;
                if (!EvaluateBinaryValues(state, op, args[i], *outValue, &replace)) return false;
                if (replace.boolValue) *outValue = args[i];
            }
            return true;
        }
    }

    // min(a, b, ...) and max(a, b, ...), folded left to right like the
    // lowering does. Only when every argument has the same scalar type.
    static const u32 minHash = Utils::HashStr("min");
    static const u32 maxHash = Utils::HashStr("max");
    if ((nameHash == minHash || nameHash == maxHash) && argCount >= 2) {
        bool isMin = nameHash == minHash;
        LiteralValue::Type type = args[0].type;
        bool sameType = type == LiteralValue::FLOAT || type == LiteralValue::INT ||
                        type == LiteralValue::UINT;
        for (u32 i = 1; i < argCount && sameType; i++) {
            sameType = args[i].type == type;
        }
        if (sameType) {
            *outValue = args[0];
            for (u32 i = 1; i < argCount; i++) {
                if (type == LiteralValue::FLOAT) {
                    f32 v = args[i].floatValue;
                    if (isMin ? v < outValue->floatValue : v > outValue->floatValue)
                        outValue->floatValue = v;
                } else if (type == LiteralValue::UINT) {
                    u32 v = args[i].uintValue;
                    if (isMin ? v < outValue->uintValue : v > outValue->uintValue)
                        outValue->uintValue = v;
                } else {
                    s32 v = args[i].intValue;
                    if (isMin ? v < outValue->intValue : v > outValue->intValue)
                        outValue->intValue = v;
                }
            }
            return true;
        }
    }

    // abs(a)
    static const u32 absHash = Utils::HashStr("abs");
    if (nameHash == absHash && argCount == 1) {
        if (args[0].type == LiteralValue::FLOAT) {
            outValue->type = LiteralValue::FLOAT;
            outValue->floatValue = std::fabs(args[0].floatValue);
            return true;
        }
        if (args[0].type == LiteralValue::INT) {
            outValue->type = LiteralValue::INT;
            outValue->intValue = (args[0].intValue < 0) ? -args[0].intValue : args[0].intValue;
            return true;
        }
    }

    // sqrt(a)
    static const u32 sqrtHash = Utils::HashStr("sqrt");
    if (nameHash == sqrtHash && argCount == 1) {
        if (args[0].type == LiteralValue::FLOAT) {
            outValue->type = LiteralValue::FLOAT;
            outValue->floatValue = std::sqrt(args[0].floatValue);
            return true;
        }
        if (args[0].type == LiteralValue::INT) {
            outValue->type = LiteralValue::FLOAT;
            outValue->floatValue = std::sqrt(static_cast<float>(args[0].intValue));
            return true;
        }
    }

    // pow(a, b)
    static const u32 powHash = Utils::HashStr("pow");
    if (nameHash == powHash && argCount == 2) {
        float base = (args[0].type == LiteralValue::FLOAT) ? args[0].floatValue : static_cast<float>(args[0].intValue);
        float exp = (args[1].type == LiteralValue::FLOAT) ? args[1].floatValue : static_cast<float>(args[1].intValue);
        outValue->type = LiteralValue::FLOAT;
        outValue->floatValue = std::pow(base, exp);
        return true;
    }

    // floor(a)
    static const u32 floorHash = Utils::HashStr("floor");
    if (nameHash == floorHash && argCount == 1) {
        if (args[0].type == LiteralValue::FLOAT) {
            outValue->type = LiteralValue::FLOAT;
            outValue->floatValue = std::floor(args[0].floatValue);
            return true;
        }
        if (args[0].type == LiteralValue::INT) {
            *outValue = args[0]; // int floor is identity
            return true;
        }
    }

    // ceil(a)
    static const u32 ceilHash = Utils::HashStr("ceil");
    if (nameHash == ceilHash && argCount == 1) {
        if (args[0].type == LiteralValue::FLOAT) {
            outValue->type = LiteralValue::FLOAT;
            outValue->floatValue = std::ceil(args[0].floatValue);
            return true;
        }
        if (args[0].type == LiteralValue::INT) {
            *outValue = args[0]; // int ceil is identity
            return true;
        }
    }

    // clamp(x, min, max)
    static const u32 clampHash = Utils::HashStr("clamp");
    if (nameHash == clampHash && argCount == 3) {
        if (args[0].type == LiteralValue::FLOAT) {
            float minVal = (args[1].type == LiteralValue::FLOAT) ? args[1].floatValue : static_cast<float>(args[1].intValue);
            float maxVal = (args[2].type == LiteralValue::FLOAT) ? args[2].floatValue : static_cast<float>(args[2].intValue);
            outValue->type = LiteralValue::FLOAT;
            float val = args[0].floatValue;
            outValue->floatValue = (val < minVal) ? minVal : ((val > maxVal) ? maxVal : val);
            return true;
        }
        if (args[0].type == LiteralValue::INT && args[1].type == LiteralValue::INT && args[2].type == LiteralValue::INT) {
            outValue->type = LiteralValue::INT;
            int val = args[0].intValue;
            int minVal = args[1].intValue;
            int maxVal = args[2].intValue;
            outValue->intValue = (val < minVal) ? minVal : ((val > maxVal) ? maxVal : val);
            return true;
        }
    }

    if (state->evaluateComptimeFunction &&
        state->evaluateComptimeFunction(state->comptimeUser, node, args, argCount, outValue)) {
        return true;
    }
    SetError(state, "Cannot evaluate function at compile time");
    return false;
}

bool CompileTimeEvaluatorSoA::EvaluateNode(EvalStateSoA* state, NodeRef node, LiteralValue* outValue) {
    if (state->depth >= EvalStateSoA::MAX_DEPTH) {
        SetError(state, "Expression nesting too deep for constant evaluation");
        return false;
    }
    EvalDepthGuard depth(state);
    if (node.IsNull()) {
        SetError(state, "Null node in evaluation");
        return false;
    }

    if (state->hasError) return false;

    // Check iteration limit
    if (++state->iterationCount > state->iterationLimit) {
        SetError(state, "Evaluation iteration limit exceeded");
        return false;
    }

    switch (node.Type()) {
        case ASTNodeType::LITERAL: {
            const LiteralData& lit = state->ast->GetLiteral(node);
            *outValue = lit.value;
            return true;
        }

        case ASTNodeType::IDENTIFIER: {
            const IdentifierData& ident = state->ast->GetIdentifier(node);
            if (state->lookupComptimeBinding) {
                const auto lookup = state->lookupComptimeBinding(state->comptimeUser, ident.name.nameHash, outValue);
                if (lookup != ComptimeLookup::Missing) return lookup == ComptimeLookup::Value;
            }
            if (ident.requiresLocalBinding) return false;
            if (state->parser->allowBareVariantLookup &&
                state->parser->LookupActiveVariantBinding(ident.name.nameHash, outValue)) {
                return true;
            }
            Symbol* sym = SymbolTable::LookupAny(&state->parser->symbolTable, ident.name);
            if (!sym) {
                SetError(state, "Unknown identifier in eval");
                return false;
            }

            if (sym->kind == SymbolKind::EVAL_CONSTANT) {
                *outValue = state->parser->symbolTable.evalConstants[sym->index];
                return true;
            }

            if (sym->kind == SymbolKind::VARIABLE) {
                VariableData& var = state->parser->symbolTable.variables[sym->index];
                if (var.isEval && var.hasEvalValue) {
                    *outValue = var.evalValue;
                    return true;
                }
            }

            SetError(state, "Identifier is not a compile-time constant");
            return false;
        }

        case ASTNodeType::BINARY_OP:
            return EvaluateBinaryOp(state, node, outValue);

        case ASTNodeType::UNARY_OP:
            return EvaluateUnaryOp(state, node, outValue);

        case ASTNodeType::FUNCTION_CALL:
            return EvaluateFunctionCall(state, node, outValue);

        case ASTNodeType::TERNARY_EXPRESSION: {
            const TernaryExprData& expr = state->ast->GetTernaryExpression(node);
            LiteralValue value;
            bool condition;
            if (!EvaluateNode(state, expr.condition, &value) || !ScalarCondition(value, &condition)) return false;
            return EvaluateNode(state, condition ? expr.trueExpr : expr.falseExpr, outValue);
        }

        case ASTNodeType::ARRAY_ACCESS:
            return state->evaluateComptimeArray && state->evaluateComptimeArray(state, node, outValue);

        case ASTNodeType::MEMBER_ACCESS: {
            const MemberAccessData& access = state->ast->GetMemberAccess(node);
            if (!access.isModuleQualified && access.member.nameHash == Utils::HashStr("length") &&
                state->evaluateComptimeArray) return state->evaluateComptimeArray(state, node, outValue);
            if (access.object.Type() == ASTNodeType::IDENTIFIER) {
                const IdentifierData& objectIdent = state->ast->GetIdentifier(access.object);
                if (objectIdent.identifierKind == SpecialIdentifier::VARIANTS &&
                    state->parser->LookupActiveVariantBinding(access.member.nameHash, outValue)) {
                    return true;
                }
            }
            if (access.isModuleQualified) {
                // Get the module name from the object (should be an identifier)
                if (access.object.Type() != ASTNodeType::IDENTIFIER) {
                    SetError(state, "Expected module identifier before ::");
                    return false;
                }
                const IdentifierData& moduleIdent = state->ast->GetIdentifier(access.object);

                Symbol* enumSym = SymbolTable::LookupByHash(&state->parser->symbolTable, moduleIdent.name.nameHash);
                if (enumSym && (enumSym->kind == SymbolKind::ENUM || enumSym->kind == SymbolKind::ENUM_SYMBOL)) {
                    const EnumData& enumData = state->parser->symbolTable.enums[enumSym->index];
                    if (!(enumData.flags & EnumData::IS_SUM_TYPE)) {
                        for (u32 i = 0; i < enumData.variants.count; i++) {
                            if (enumData.variants[i].name.nameHash == access.member.nameHash) {
                                CoreType baseType = enumData.underlyingType;
                                if (baseType == CoreType::UINT) {
                                    outValue->type = LiteralValue::UINT;
                                    outValue->uintValue = enumData.variants[i].value;
                                } else {
                                    outValue->type = LiteralValue::INT;
                                    outValue->intValue = static_cast<int>(enumData.variants[i].value);
                                }
                                return true;
                            }
                        }
                    }
                }

                // Look up as a qualified name (Module::member)
                // Use the pre-computed hash since member may be hash-only ArenaString
                u32 qualifiedHash = access.qualifiedNameHash;

                #ifdef DEBUG_EVAL
                fprintf(stderr, "DEBUG: Looking up module-qualified name (hash=%u)\n", qualifiedHash);
                // Also print all EVAL_CONSTANT symbols
                for (u32 i = 0; i < state->parser->symbolTable.symbols.count; i++) {
                    const Symbol& s = state->parser->symbolTable.symbols[i];
                    if (s.kind == SymbolKind::EVAL_CONSTANT) {
                        fprintf(stderr, "  EVAL_CONSTANT: hash=%u\n", s.name.nameHash);
                    }
                }
                #endif

                Symbol* sym = SymbolTable::LookupByHash(&state->parser->symbolTable, qualifiedHash);
                if (!sym) {
                    SetError(state, "Unknown module-qualified identifier in eval");
                    return false;
                }

                if (sym->kind == SymbolKind::EVAL_CONSTANT) {
                    *outValue = state->parser->symbolTable.evalConstants[sym->index];
                    return true;
                }

                if (sym->kind == SymbolKind::VARIABLE) {
                    VariableData& var = state->parser->symbolTable.variables[sym->index];
                    if (var.isEval && var.hasEvalValue) {
                        *outValue = var.evalValue;
                        return true;
                    }
                }

                SetError(state, "Module member is not a compile-time constant");
                return false;
            }
            return EvaluateSwizzle(state, node, outValue);
        }

        default:
            SetError(state, "Node type cannot be evaluated at compile time");
            return false;
    }
}

} // namespace BWSL
