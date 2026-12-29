#pragma once
#include "core/bwsl_ast_soa.h"
#include "core/bwsl_types.h"
#include "core/bwsl_utils.h"
#include <cstring>

namespace BWSL {

// Forward declaration
struct Parser;

// A runtime shadow prevents a lookup from falling through to a same-named
// pipeline constant. Missing names still consult the parser symbol table.
enum class ComptimeLookup : u8 { Missing, Runtime, Value };

// SoA-specific eval state
struct EvalStateSoA {
    Parser* parser;
    NodeRef pipeline;
    NodeRef owner; // pass or module, if any
    AST* ast;
    static constexpr u32 MAX_DEPTH = 2048;
    u32 depth;

    // Error tracking
    bool hasError;
    char errorMsg[256];
    u32 errorLine;
    u32 errorColumn;

    // Limits for compile-time evaluation
    u32 iterationLimit;
    u32 iterationCount;

    // Optional data-oriented comptime binding lookup. The parser/symbol-table
    // path remains the default; the comptime interpreter installs this hook
    // while executing expanded scopes.
    void* comptimeUser;
    ComptimeLookup (*lookupComptimeBinding)(void* user, u32 nameHash, LiteralValue* outValue);
    bool (*evaluateComptimeUpdate)(EvalStateSoA* state, NodeRef expr, LiteralValue* outValue);
    bool (*evaluateComptimeArray)(EvalStateSoA* state, NodeRef expr, LiteralValue* outValue);
    bool (*evaluateComptimeFunction)(void* user, NodeRef call, const LiteralValue* args,
                                    u32 argCount, LiteralValue* outValue);
};

// Compile-time evaluator for SoA AST
class CompileTimeEvaluatorSoA {
public:
    // Initialize eval state
    static void Init(EvalStateSoA* state, Parser* parser, AST* ast);

    // Main evaluation entry point
    static bool EvaluateNode(EvalStateSoA* state, NodeRef node, LiteralValue* outValue);

    // Check if expression can be evaluated at compile time
    static bool CanEvaluateNode(EvalStateSoA* state, NodeRef node);

    static bool CoerceWideLiteral(CoreType type, LiteralValue* value);
    static bool ScalarCondition(const LiteralValue& value, bool* result);

    // Specialized evaluators for common cases
    static bool EvaluateBinaryOp(EvalStateSoA* state, NodeRef node, LiteralValue* outValue);
    // Apply an eager operator to values already captured by a compound store.
    static bool EvaluateBinaryValues(EvalStateSoA* state, BinaryOpType op, LiteralValue leftVal,
                                     LiteralValue rightVal, LiteralValue* outValue);
    static bool EvaluateUnaryOp(EvalStateSoA* state, NodeRef node, LiteralValue* outValue);
    static bool EvaluateFunctionCall(EvalStateSoA* state, NodeRef node, LiteralValue* outValue);
    static bool EvaluateSwizzle(EvalStateSoA* state, NodeRef node, LiteralValue* outValue);

    // The caller resolves the indices once and checks their range and
    // uniqueness before a store. A one-lane assignment converts a scalar.
    static LiteralValue ReadLanes(const LiteralValue& vector, const u8* lanes, u32 length);
    static bool StoreLanes(LiteralValue* vector, const u8* lanes, u32 length, LiteralValue value);

private:
    // Arithmetic operations
    static bool PerformIntOp(BinaryOpType op, int left, int right, int* result);
    static bool PerformFloatOp(BinaryOpType op, float left, float right, float* result);
    static bool PerformUintOp(BinaryOpType op, u32 left, u32 right, u32* result);
    static bool PerformBoolOp(BinaryOpType op, bool left, bool right, bool* result);

    // Component-wise arithmetic on numeric vectors and uint scalars. A scalar
    // operand is broadcast to every component.
    static bool EvaluateLaneBinaryOp(EvalStateSoA* state, BinaryOpType op, LiteralValue left,
                                     LiteralValue right, LiteralValue* outValue);
    static bool EvaluateLaneUnaryOp(EvalStateSoA* state, UnaryOpType op,
                                    const LiteralValue& operand, LiteralValue* outValue);

    // Error helpers
    static void SetError(EvalStateSoA* state, const char* msg);
};

} // namespace BWSL
