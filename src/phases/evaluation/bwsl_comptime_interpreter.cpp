#include "bwsl_comptime_interpreter.h"
#include "phases/parser/bwsl_parser_soa.h"
#include "bwsl_eval_soa.h"
#include <climits>
#include <cstring>
#include <unordered_set>
#include <vector>

namespace BWSL::Comptime {

namespace {

constexpr u32 INVALID_U32 = 0xFFFFFFFFu;
constexpr u8 BINDING_HAS_VALUE = 0x01;
constexpr u8 BINDING_SHADOW = 0x02;
// Stage parameters have a compile-time input and an independent runtime local.
constexpr u8 BINDING_STAGE_INPUT = 0x04;

struct ArrayBinding {
    ArenaString type;
    ArenaArray<u32> dimensions;
    u32 length;
    u32 firstValue = INVALID_U32;
    NodeRef globalDecl{};
    bool compileOnly = false;
};

struct RuntimeScope;
struct EvalControlScope;

struct ComptimeState {
    CompilationContext* context;
    Parser* parser;
    AST* ast;
    SymbolTableData* symbols;
    BWSL_Arena* arena;
    const char* sourceBase;

    ArenaArray<ComptimeValue> values;
    ArenaArray<ComptimeBinding> bindings;
    ArenaArray<ArrayBinding> arrays;
    ArenaArray<ComptimeScope> scopes;
    ArenaArray<ComptimeFrame> frames;
    ArenaArray<NodeRef> emittedStatements;
    ArenaArray<ComptimeEmitList> emitLists;
    ArenaArray<ComptimeDiagnostic> diagnostics;

    ComptimeBudget budget;
    bool hadError;
    NodeRef currentPipeline;
    u32 functionDepth;
    u32 firstFunctionBinding;
    RuntimeScope* runtimeScope;
    EvalControlScope* evalControl;
    bool hasReturn;
    LiteralValue returnValue;
};

static void InitBudget(ComptimeBudget* budget) {
    budget->executedStatements = 0;
    budget->emittedStatements = 0;
    budget->loopIterations = 0;
    budget->cloneNodes = 0;
    budget->cloneDepth = 0;
    budget->maxExecutedStatements = 100000;
    budget->maxEmittedStatements = 100000;
    budget->maxLoopIterations = 10000;
    // A 3000-line material shader with two modules clones ~94k nodes.
    budget->maxCloneNodes = 1000000;
    budget->maxCloneDepth = 2048;
}

static void Report(ComptimeState* state, NodeRef node, const char* message, u32 code = 1) {
    if (state->hadError) return;
    state->hadError = true;

    ComptimeDiagnostic diag{};
    diag.node = node;
    diag.line = state->ast->GetLine(node);
    diag.column = state->ast->GetColumn(node);
    diag.code = code;
    diag.message = message;
    state->diagnostics.Push(state->arena, diag);

    state->parser->hadError = true;
    ParseError err{};
    err.message = message;
    err.line = diag.line;
    err.column = diag.column;
    err.token = INVALID_TOKEN;
    state->parser->errors.Push(state->parser->arena, err);

    if (state->context) {
        DiagnosticSpan span;
        span.line = diag.line;
        span.column = diag.column;
        if (diag.line > 0 && diag.column > 0) {
            span.SetLocation();
        }
        state->context->Diag().AddRaw(DiagnosticSeverity::Error,
                                      DiagnosticPhase::Comptime,
                                      message ? message : "Comptime interpretation failed",
                                      span,
                                      "",
                                      "",
                                      "",
                                      DiagnosticMessageId::ComptimeError);
    }
}

static u32 PushScope(ComptimeState* state) {
    ComptimeScope scope{};
    scope.firstBinding = state->bindings.count;
    scope.firstValue = state->values.count;
    scope.firstArray = state->arrays.count;
    scope.parentScope = state->scopes.count ? state->scopes.count - 1 : INVALID_U32;
    state->scopes.Push(state->arena, scope);
    return state->scopes.count - 1;
}

static void PopScope(ComptimeState* state) {
    if (state->scopes.count == 0) return;
    ComptimeScope& scope = state->scopes[state->scopes.count - 1];
    state->bindings.count = scope.firstBinding;
    state->values.count = scope.firstValue;
    state->arrays.count = scope.firstArray;
    state->scopes.count--;
}

struct BindingScope {
    ComptimeState* state;
    explicit BindingScope(ComptimeState* s) : state(s) { PushScope(state); }
    ~BindingScope() { PopScope(state); }
};

// A runtime branch may use its own eval locals during expansion. Writes to
// enclosing bindings, however, must follow a compile-time control decision.
// Still check ordinary untaken branches, undoing their temporary changes.
enum class Execution { Selected, Unselected, Conditional, Repeated };

struct RuntimeScope {
    ComptimeState* state;
    RuntimeScope* parent;
    u32 firstLocal;
    Execution execution;
    bool switchArm;
    struct Change { u32 slot; LiteralValue previous; };
    std::vector<Change> changes;

    RuntimeScope(ComptimeState* state, Execution execution, bool switchArm = false)
        : state(state), parent(state->runtimeScope), firstLocal(state->bindings.count),
          execution(execution), switchArm(switchArm) {
        if (switchArm || execution != Execution::Selected) state->runtimeScope = this;
    }
    ~RuntimeScope() {
        for (auto it = changes.rbegin(); it != changes.rend(); ++it)
            state->values[it->slot].value = it->previous;
        state->runtimeScope = parent;
    }
    bool BeforeWrite(NodeRef node, u32 binding) {
        if (binding >= firstLocal) return true;
        if (execution == Execution::Selected) return !parent || parent->BeforeWrite(node, binding);
        if (execution == Execution::Unselected) {
            u32 slot = state->bindings[binding].valueSlot;
            changes.push_back({slot, state->values[slot].value});
            return true;
        }
        Report(state, node, execution == Execution::Repeated
            ? "Cannot update an outer eval variable in a runtime loop; use an eval loop"
            : "An update to an eval variable requires a compile-time condition");
        return false;
    }
    static bool HasLoop(const RuntimeScope* scope, const RuntimeScope* limit = nullptr) {
        for (; scope && scope != limit; scope = scope->parent) {
            if (scope->execution == Execution::Repeated) return true;
        }
        return false;
    }

    // A runtime break still goes to IR. An enclosing switch also needs
    // to know if later writes to eval variables can take effect.
    static void NoteBreak(RuntimeScope* scope) {
        bool conditional = false;
        for (; scope; scope = scope->parent) {
            if (scope->execution == Execution::Repeated || scope->execution == Execution::Unselected) return;
            if (scope->execution == Execution::Conditional) conditional = true;
            if (scope->switchArm) {
                scope->execution = conditional ? Execution::Conditional : Execution::Unselected;
                return;
            }
        }
    }
};

// An exit stops the current iteration or switch arm, including any enclosing
// blocks. A called function cannot exit a caller's loop or switch.
struct EvalControlScope {
    enum class Exit { None, Break, Skip };
    enum class Kind { Loop, Arm };
    Kind kind;
    ComptimeState* state;
    EvalControlScope* parent;
    RuntimeScope* runtimeBoundary;
    u32 functionDepth;
    Exit exit = Exit::None;

    explicit EvalControlScope(ComptimeState* state, Kind kind = Kind::Loop)
        : kind(kind), state(state), parent(state->evalControl),
          runtimeBoundary(state->runtimeScope), functionDepth(state->functionDepth) {
        state->evalControl = this;
    }
    ~EvalControlScope() { state->evalControl = parent; }

    static bool InLoop(const ComptimeState* state) {
        const auto* control = state->evalControl;
        return control && control->functionDepth == state->functionDepth && control->kind == Kind::Loop;
    }

    bool FinishIteration() {
        const bool done = state->hasReturn || exit == Exit::Break;
        exit = Exit::None;
        return done;
    }
};

static bool HasExit(const ComptimeState* state) {
    return state->hasReturn || (state->evalControl && state->evalControl->exit != EvalControlScope::Exit::None);
}

static bool LookupBindingIndex(const ComptimeState* state, u32 nameHash, u32* outIndex) {
    for (u32 i = state->bindings.count; i > state->firstFunctionBinding; --i) {
        const ComptimeBinding& binding = state->bindings[i - 1];
        if (binding.nameHash != nameHash) continue;
        if (outIndex) *outIndex = i - 1;
        return true;
    }
    return false;
}

template <bool includeStageInputs>
static ComptimeLookup EvalLookupHook(void* user, u32 nameHash, LiteralValue* outValue) {
    const auto* state = static_cast<const ComptimeState*>(user);
    u32 index = INVALID_U32;
    if (!LookupBindingIndex(state, nameHash, &index)) return ComptimeLookup::Missing;
    const auto& binding = state->bindings[index];
    if (!(binding.flags & BINDING_HAS_VALUE) &&
        !(includeStageInputs && (binding.flags & BINDING_STAGE_INPUT))) return ComptimeLookup::Runtime;
    if (outValue) *outValue = state->values[binding.valueSlot].value;
    return ComptimeLookup::Value;
}

static bool LookupBindingValue(ComptimeState* state, u32 nameHash, LiteralValue* outValue) {
    return EvalLookupHook<false>(state, nameHash, outValue) == ComptimeLookup::Value;
}

static u32 AddValue(ComptimeState* state, const LiteralValue& value) {
    ComptimeValue slot{};
    slot.value = value;
    state->values.Push(state->arena, slot);
    return state->values.count - 1;
}

static void AddBinding(ComptimeState* state, u32 nameHash, const TypeInfo& typeInfo,
                       const LiteralValue& value, u8 flags = BINDING_HAS_VALUE) {
    ComptimeBinding binding{};
    binding.nameHash = nameHash;
    binding.typeInfo = typeInfo;
    binding.valueSlot = AddValue(state, value);
    binding.flags = flags;
    state->bindings.Push(state->arena, binding);
}

static void AddShadow(ComptimeState* state, u32 nameHash) {
    // Only track names for which a compile-time lookup could succeed.
    u32 index = INVALID_U32;
    if (LookupBindingIndex(state, nameHash, &index)) {
        if (state->bindings[index].flags & BINDING_SHADOW) return;
    } else {
        const auto* symbol = SymbolTable::LookupAny(state->symbols, ArenaString::MakeHashOnly(nameHash));
        if (!symbol || (symbol->kind != SymbolKind::EVAL_CONSTANT &&
            (symbol->kind != SymbolKind::VARIABLE || !state->symbols->variables[symbol->index].isEval))) return;
    }
    ComptimeBinding binding{};
    binding.nameHash = nameHash;
    binding.typeInfo = TYPE_INFO(CoreType::INVALID, 0, false);
    binding.valueSlot = INVALID_U32;
    binding.flags = BINDING_SHADOW;
    state->bindings.Push(state->arena, binding);
}

static void ShadowIterator(ComptimeState* state, NodeRef iterator) {
    if (iterator.Type() == ASTNodeType::IDENTIFIER) {
        AddShadow(state, state->ast->GetIdentifier(iterator).name.nameHash);
    } else if (iterator.Type() == ASTNodeType::VARIABLE_DECL) {
        AddShadow(state, state->ast->GetVariableDecl(iterator).name.nameHash);
    }
}

static TypeInfo TypeInfoFromTypeName(ArenaString typeName) {
    u32 hash = typeName.nameHash;
    for (const auto& entry : TypeHashes::HASH_TABLE) {
        if (entry.hash == hash) return entry.info;
    }
    return TYPE_INFO(CoreType::INVALID, 0, false);
}

static bool CoerceLiteralToType(const TypeInfo& typeInfo, LiteralValue* value) {
    switch (typeInfo.coreType) {
        case CoreType::FLOAT:
            if (value->type == LiteralValue::INT) {
                value->floatValue = static_cast<float>(value->intValue);
                value->type = LiteralValue::FLOAT;
            } else if (value->type == LiteralValue::UINT) {
                value->floatValue = static_cast<float>(value->uintValue);
                value->type = LiteralValue::FLOAT;
            }
            return value->type == LiteralValue::FLOAT;
        case CoreType::INT:
            if (value->type == LiteralValue::UINT) {
                if (value->uintValue > static_cast<unsigned int>(INT_MAX)) return false;
                value->intValue = static_cast<int>(value->uintValue);
                value->type = LiteralValue::INT;
            }
            return value->type == LiteralValue::INT;
        case CoreType::UINT:
            if (value->type == LiteralValue::INT) {
                if (value->intValue < 0) return false;
                value->uintValue = static_cast<unsigned int>(value->intValue);
                value->type = LiteralValue::UINT;
            }
            return value->type == LiteralValue::UINT;
        case CoreType::BOOL:
            return value->type == LiteralValue::BOOL;
        case CoreType::FLOAT2: return value->type == LiteralValue::FLOAT2;
        case CoreType::FLOAT3: return value->type == LiteralValue::FLOAT3;
        case CoreType::FLOAT4: return value->type == LiteralValue::FLOAT4;
        case CoreType::INT2: return value->type == LiteralValue::INT2;
        case CoreType::INT3: return value->type == LiteralValue::INT3;
        case CoreType::INT4: return value->type == LiteralValue::INT4;
        case CoreType::UINT2: return value->type == LiteralValue::UINT2;
        case CoreType::UINT3: return value->type == LiteralValue::UINT3;
        case CoreType::UINT4: return value->type == LiteralValue::UINT4;
        default:
            return typeInfo.coreType == CoreType::INVALID;
    }
}

static bool LiteralToBool(const LiteralValue& value, bool* outBool) {
    switch (value.type) {
        case LiteralValue::BOOL: *outBool = value.boolValue; return true;
        case LiteralValue::INT: *outBool = value.intValue != 0; return true;
        case LiteralValue::UINT: *outBool = value.uintValue != 0; return true;
        case LiteralValue::FLOAT: *outBool = value.floatValue != 0.0f; return true;
        default: return false;
    }
}

static NodeRef MakeLiteralNode(AST* ast, const LiteralValue& value, u32 line, u32 col) {
    switch (value.type) {
        case LiteralValue::FLOAT:
            return ASTFactory::MakeLiteralFloat(ast, value.floatValue, line, col);
        case LiteralValue::INT:
            return ASTFactory::MakeLiteralInt(ast, value.intValue, line, col);
        case LiteralValue::UINT:
            return ASTFactory::MakeLiteralUint(ast, value.uintValue, line, col);
        case LiteralValue::BOOL:
            return ASTFactory::MakeLiteralBool(ast, value.boolValue, line, col);
        case LiteralValue::FLOAT2:
        case LiteralValue::FLOAT3:
        case LiteralValue::FLOAT4:
        case LiteralValue::INT2:
        case LiteralValue::INT3:
        case LiteralValue::INT4:
        case LiteralValue::UINT2:
        case LiteralValue::UINT3:
        case LiteralValue::UINT4: {
            static const char* names[] = {
                "float2", "float3", "float4", "int2", "int3", "int4", "uint2", "uint3", "uint4"
            };
            NodeRef result = ASTFactory::MakeFunctionCall(ast,
                ArenaString::MakeHashOnly(names[value.type - LiteralValue::FLOAT2]), line, col);
            for (u8 i = 0; i < value.VectorSize(); ++i) {
                NodeRef component = value.type <= LiteralValue::FLOAT4
                    ? ASTFactory::MakeLiteralFloat(ast, value.floatVec[i], line, col)
                    : value.type <= LiteralValue::INT4
                        ? ASTFactory::MakeLiteralInt(ast, value.intVec[i], line, col)
                        : ASTFactory::MakeLiteralUint(ast, value.uintVec[i], line, col);
                ast->GetFunctionCall(result).arguments.Push(ast->arena, component);
            }
            return result;
        }
        default:
            return NodeRef::Null();
    }
}

static bool EvalFunctionHook(void* user, NodeRef call, const LiteralValue* args,
                             u32 argCount, LiteralValue* outValue);

static bool EvalUpdateHook(EvalStateSoA* eval, NodeRef expr, LiteralValue* result);
static bool EvalArrayHook(EvalStateSoA* eval, NodeRef expr, LiteralValue* result);

static void InitEval(ComptimeState* state, EvalStateSoA& evalState, bool includeStageInputs = true) {
    CompileTimeEvaluatorSoA::Init(&evalState, state->parser, state->ast);
    evalState.comptimeUser = state;
    evalState.lookupComptimeBinding = includeStageInputs ? EvalLookupHook<true> : EvalLookupHook<false>;
    evalState.evaluateComptimeUpdate = EvalUpdateHook;
    evalState.evaluateComptimeFunction = EvalFunctionHook;
    evalState.evaluateComptimeArray = EvalArrayHook;
}

static bool EvalExpression(ComptimeState* state, NodeRef expr, LiteralValue* outValue,
                           bool includeStageInputs = true) {
    EvalStateSoA evalState;
    InitEval(state, evalState, includeStageInputs);
    return CompileTimeEvaluatorSoA::CanEvaluateNode(&evalState, expr) &&
           CompileTimeEvaluatorSoA::EvaluateNode(&evalState, expr, outValue);
}

// Fixed arrays keep their declaration for row-major indexing. Only immutable
// arrays with compile-time elements also have a contiguous range of values.
static bool CollectArrayValues(ComptimeState* state, const VariableDeclData& decl,
                               const TypeInfo& element, bool includeStageInputs) {
    if (!decl.isConst || element.coreType == CoreType::INVALID ||
        decl.initializer.Type() != ASTNodeType::BLOCK) return false;
    const auto items = state->ast->GetBlock(decl.initializer).statements;
    if (items.count != decl.arrayLength) return false;
    const u32 first = state->values.count;
    for (u32 i = 0; i < items.count; ++i) {
        LiteralValue item{};
        if (!EvalExpression(state, items[i], &item, includeStageInputs) ||
            !CoerceLiteralToType(element, &item)) {
            state->values.count = first;
            return false;
        }
        AddValue(state, item);
    }
    return true;
}

static void AddArrayBinding(ComptimeState* state, u32 nameHash, const ArrayBinding& array) {
    ComptimeBinding binding{};
    binding.nameHash = nameHash;
    binding.arraySlot = state->arrays.count;
    state->arrays.Push(state->arena, array);
    state->bindings.Push(state->arena, binding);
}

static void BindArray(ComptimeState* state, NodeRef node, bool requireValues) {
    const auto decl = state->ast->GetVariableDecl(node);
    ArrayBinding array{decl.type, decl.arraySizes, decl.arrayLength};
    array.compileOnly = requireValues;
    if (requireValues || decl.isConst) {
        const u32 first = state->values.count;
        if (CollectArrayValues(state, decl, TypeInfoFromTypeName(decl.type), requireValues)) {
            array.firstValue = first;
        } else if (requireValues) {
            Report(state, node, "Compile-time arrays require const elements with compile-time values");
            return;
        }
    }
    AddArrayBinding(state, decl.name.nameHash, array);
}

static bool FindArray(ComptimeState* state, NodeRef source, ArrayBinding* array) {
    AST& ast = *state->ast;
    u32 hash;
    if (source.Type() == ASTNodeType::IDENTIFIER) {
        hash = ast.identifierConstBindingHashes[source.Index()];
        if (!hash) {
            const auto& id = ast.GetIdentifier(source);
            hash = id.name.nameHash;
            u32 index;
            if (LookupBindingIndex(state, hash, &index)) {
                const u32 slot = state->bindings[index].arraySlot;
                if (slot == INVALID_U32) return false;
                *array = state->arrays[slot];
                return true;
            }
            if (id.requiresLocalBinding) return false;
        }
    } else if (source.Type() == ASTNodeType::MEMBER_ACCESS && ast.GetMemberAccess(source).isModuleQualified) {
        hash = ast.GetMemberAccess(source).qualifiedNameHash;
    } else {
        return false;
    }
    const Symbol* symbol = SymbolTable::LookupByHash(state->symbols, hash);
    if (!symbol || symbol->kind != SymbolKind::VARIABLE) return false;
    const auto& variable = state->symbols->variables[symbol->index];
    if (!variable.isConst || !IsArray(variable.typeInfo) || variable.constDecl.IsNull()) return false;
    const auto decl = ast.GetVariableDecl(variable.constDecl);
    *array = {decl.type, decl.arraySizes, decl.arrayLength};
    array->globalDecl = variable.constDecl;
    return true;
}

static bool EvalIndex(EvalStateSoA* eval, NodeRef index, u32 length, u32* value) {
    auto* state = static_cast<ComptimeState*>(eval->comptimeUser);
    LiteralValue coordinate{};
    if (!CompileTimeEvaluatorSoA::EvaluateNode(eval, index, &coordinate)) return false;
    if (coordinate.type != LiteralValue::INT && coordinate.type != LiteralValue::UINT) {
        Report(state, index, "A compile-time index must be an int or uint scalar");
        return false;
    }
    *value = coordinate.type == LiteralValue::UINT ? coordinate.uintValue : u32(coordinate.intValue);
    if (*value >= length) {
        Report(state, index, "Compile-time index is out of bounds");
        return false;
    }
    return true;
}

// A null result is a feasibility query from CanEvaluateNode. Do not execute
// any indices or check their values until evaluation selects this expression.
static bool EvalArrayHook(EvalStateSoA* eval, NodeRef expr, LiteralValue* result) {
    auto* state = static_cast<ComptimeState*>(eval->comptimeUser);
    AST& ast = *state->ast;
    const bool length = expr.Type() == ASTNodeType::MEMBER_ACCESS;
    NodeRef source = length ? ast.GetMemberAccess(expr).object : expr;
    std::vector<NodeRef> indices;
    while (source.Type() == ASTNodeType::ARRAY_ACCESS) {
        const auto& access = ast.GetArrayAccess(source);
        indices.push_back(access.index);
        source = access.array;
    }

    ArrayBinding array{};
    const bool foundArray = FindArray(state, source, &array);
    const u32 rank = array.dimensions.count;
    if (length) {
        // Like runtime lowering, .length is a property of the dimension.
        // Partial subscripts select the dimension without reading elements.
        if (indices.size() >= rank) return false;
        if (result) {
            result->type = LiteralValue::INT;
            result->intValue = static_cast<int>(array.dimensions[indices.size()]);
        }
        return true;
    }
    // A subscript after the last array dimension indexes a vector, as
    // does a subscript on an eval variable or a constructor result.
    if (!foundArray || indices.size() > rank) {
        const auto access = ast.GetArrayAccess(expr);
        if (!result) {
            return CompileTimeEvaluatorSoA::CanEvaluateNode(eval, access.array) &&
                   CompileTimeEvaluatorSoA::CanEvaluateNode(eval, access.index);
        }
        LiteralValue vector{};
        if (!CompileTimeEvaluatorSoA::EvaluateNode(eval, access.array, &vector)) return false;
        if (!vector.IsVector()) {
            Report(state, expr, "A compile-time subscript requires an array or vector");
            return false;
        }
        u32 index;
        if (!EvalIndex(eval, access.index, vector.VectorSize(), &index)) return false;
        const u8 lane = static_cast<u8>(index);
        *result = CompileTimeEvaluatorSoA::ReadLanes(vector, &lane, 1);
        return true;
    }
    if (array.firstValue == INVALID_U32 && array.globalDecl.IsNull()) return false;
    if (!result) {
        for (auto index : indices)
            if (!CompileTimeEvaluatorSoA::CanEvaluateNode(eval, index)) return false;
        return true;
    }
    if (indices.size() != rank) {
        Report(state, expr, "Compile-time array access requires one index per dimension");
        return false;
    }
    u32 offset = 0;
    for (u32 dim = 0; dim < rank; ++dim) {
        NodeRef index = indices[rank - 1 - dim];
        u32 value;
        if (!EvalIndex(eval, index, array.dimensions[dim], &value)) return false;
        offset = offset * array.dimensions[dim] + value;
    }
    if (array.firstValue != INVALID_U32) {
        *result = state->values[array.firstValue + offset].value;
        return true;
    }

    // Global arrays may be large. Read just the selected initializer under
    // its own lexical scope and share the evaluator's depth and work limits.
    const auto decl = ast.GetVariableDecl(array.globalDecl);
    if (decl.initializer.Type() != ASTNodeType::BLOCK) return false;
    const auto items = ast.GetBlock(decl.initializer).statements;
    if (offset >= items.count) return false;
    const u32 savedFirst = state->firstFunctionBinding;
    state->firstFunctionBinding = state->bindings.count;
    const bool ok = CompileTimeEvaluatorSoA::EvaluateNode(eval, items[offset], result) &&
                    CoerceLiteralToType(TypeInfoFromTypeName(decl.type), result);
    state->firstFunctionBinding = savedFirst;
    return ok;
}

// Only declarations consumed by an eval block need substitution in emitted
// statements. Ordinary arrays retain normal runtime reads and diagnostics.
static bool IsEvalArray(ComptimeState* state, NodeRef object) {
    if (!state->arrays.count) return false;
    while (object.Type() == ASTNodeType::ARRAY_ACCESS)
        object = state->ast->GetArrayAccess(object).array;
    if (object.Type() != ASTNodeType::IDENTIFIER ||
        state->ast->identifierConstBindingHashes[object.Index()]) return false;
    u32 index;
    if (!LookupBindingIndex(state, state->ast->GetIdentifier(object).name.nameHash, &index)) return false;
    const u32 slot = state->bindings[index].arraySlot;
    return slot != INVALID_U32 && state->arrays[slot].compileOnly;
}

// Keep a slot, not a pointer into the arena arrays. Evaluating an index
// or RHS can call functions, grow the arrays and change other lanes.
struct EvalTarget {
    u32 binding;
    u8 lanes[4] = {0, 1, 2, 3};
    u32 length = 0;

    LiteralValue Read(ComptimeState* state) const {
        const auto& value = state->values[state->bindings[binding].valueSlot].value;
        return length ? CompileTimeEvaluatorSoA::ReadLanes(value, lanes, length) : value;
    }

    bool Store(ComptimeState* state, NodeRef node, LiteralValue value) const {
        if (state->runtimeScope && !state->runtimeScope->BeforeWrite(node, binding)) return false;
        const auto& dest = state->bindings[binding];
        auto& current = state->values[dest.valueSlot].value;
        if (length) return CompileTimeEvaluatorSoA::StoreLanes(&current, lanes, length, value);
        if (!CoerceLiteralToType(dest.typeInfo, &value)) return false;
        current = value;
        return true;
    }
};

static NodeRef TargetBase(AST& ast, NodeRef expr) {
    if (expr.Type() == ASTNodeType::ARRAY_ACCESS) return ast.GetArrayAccess(expr).array;
    if (expr.Type() == ASTNodeType::MEMBER_ACCESS && !ast.GetMemberAccess(expr).isModuleQualified)
        return ast.GetMemberAccess(expr).object;
    return NodeRef::Null();
}

static bool FindEvalTarget(ComptimeState* state, NodeRef expr, EvalTarget* target) {
    if (!state->values.count) return false;
    while (expr.Type() != ASTNodeType::IDENTIFIER) {
        expr = TargetBase(*state->ast, expr);
        if (expr.IsNull()) return false;
    }
    const auto hash = state->ast->GetIdentifier(expr).name.nameHash;
    return LookupBindingIndex(state, hash, &target->binding) &&
           (state->bindings[target->binding].flags & BINDING_HAS_VALUE);
}

// Resolve projections in source order. The parser shares the target with
// the left operand of a desugared compound assignment, including any i++.
static bool CaptureLanes(EvalStateSoA* eval, NodeRef expr, EvalTarget* target) {
    if (expr.Type() == ASTNodeType::IDENTIFIER) return true;
    auto* state = static_cast<ComptimeState*>(eval->comptimeUser);
    AST& ast = *state->ast;
    u32 width = target->Read(state).VectorSize();
    auto project = [&](NodeRef part) {
        if (part.Type() == ASTNodeType::ARRAY_ACCESS) {
            if (width <= 1) {
                Report(state, part, "A compile-time subscript requires an array or vector");
                return false;
            }
            const auto index = ast.GetArrayAccess(part).index;
            u32 lane;
            if (!EvalIndex(eval, index, width, &lane)) {
                Report(state, index, "A compile-time vector store requires a compile-time index");
                return false;
            }
            target->lanes[0] = target->lanes[lane];
            target->length = 1;
        } else {
            const auto member = ast.GetMemberAccess(part).member;
            u8 indices[4]{};
            bool valid = width > 1 && Utils::DecodeSwizzleByHash(member.nameHash, member.nameLength,
                                                                 indices, &target->length);
            u32 used = 0;
            for (u32 i = 0; valid && i < target->length; ++i) {
                const u8 lane = indices[i];
                valid = lane < width && !(used & (1u << lane));
                if (valid) {
                    used |= 1u << lane;
                    indices[i] = target->lanes[lane];
                }
            }
            if (!valid) {
                Report(state, part, "Invalid compile-time swizzle assignment: expected distinct components in range");
                return false;
            }
            memcpy(target->lanes, indices, target->length);
        }
        width = target->length;
        return true;
    };
    if (TargetBase(ast, expr).Type() == ASTNodeType::IDENTIFIER) return project(expr);
    // Only chained projections like v.yx[i] need intermediate selectors.
    std::vector<NodeRef> projections;
    for (NodeRef part = expr; part.Type() != ASTNodeType::IDENTIFIER; part = TargetBase(ast, part))
        projections.push_back(part);
    for (auto it = projections.rbegin(); it != projections.rend(); ++it) {
        if (!project(*it)) return false;
    }
    return true;
}

static bool IsUpdate(UnaryOpType op) {
    return op == UnaryOpType::PRE_INCREMENT || op == UnaryOpType::POST_INCREMENT ||
           op == UnaryOpType::PRE_DECREMENT || op == UnaryOpType::POST_DECREMENT;
}

static bool EvalUpdateHook(EvalStateSoA* eval, NodeRef expr, LiteralValue* result) {
    auto* state = static_cast<ComptimeState*>(eval->comptimeUser);
    const auto unary = state->ast->GetUnaryOp(expr);
    EvalTarget target{};
    if (!FindEvalTarget(state, unary.operand, &target) ||
        !CaptureLanes(eval, unary.operand, &target)) return false;
    const auto previous = target.Read(state);
    const bool increment = unary.op == UnaryOpType::PRE_INCREMENT || unary.op == UnaryOpType::POST_INCREMENT;
    LiteralValue one{}, updated{};
    one.type = LiteralValue::INT;
    one.intValue = 1;
    const auto op = increment ? BinaryOpType::ADD : BinaryOpType::SUBTRACT;
    if (!CompileTimeEvaluatorSoA::EvaluateBinaryValues(eval, op, previous, one, &updated) ||
        !target.Store(state, expr, updated)) return false;
    *result = unary.op == UnaryOpType::POST_INCREMENT || unary.op == UnaryOpType::POST_DECREMENT
        ? previous : updated;
    return true;
}

template <typename Match>
static NodeRef FindInExpression(ComptimeState* state, const Match& match, NodeRef expr) {
    if (expr.IsNull()) return NodeRef::Null();
    if (match(expr)) return expr;
    switch (expr.Type()) {
        case ASTNodeType::FUNCTION_CALL: {
            const FunctionCallData& call = state->ast->GetFunctionCall(expr);
            if (call.moduleObject.IsValid()) {
                const auto found = FindInExpression(state, match, call.moduleObject);
                if (found.IsValid()) return found;
            }
            for (u32 i = 0; i < call.arguments.count; i++) {
                NodeRef found = FindInExpression(state, match, call.arguments[i]);
                if (found.IsValid()) return found;
            }
            return NodeRef::Null();
        }
        case ASTNodeType::BINARY_OP: {
            const BinaryOpData& op = state->ast->GetBinaryOp(expr);
            NodeRef found = FindInExpression(state, match, op.left);
            return found.IsValid() ? found : FindInExpression(state, match, op.right);
        }
        case ASTNodeType::UNARY_OP:
            return FindInExpression(state, match, state->ast->GetUnaryOp(expr).operand);
        case ASTNodeType::TERNARY_EXPRESSION: {
            const TernaryExprData& ternary = state->ast->GetTernaryExpression(expr);
            NodeRef found = FindInExpression(state, match, ternary.condition);
            if (found.IsNull()) found = FindInExpression(state, match, ternary.trueExpr);
            return found.IsValid() ? found : FindInExpression(state, match, ternary.falseExpr);
        }
        case ASTNodeType::MEMBER_ACCESS:
            return FindInExpression(state, match, state->ast->GetMemberAccess(expr).object);
        case ASTNodeType::ARRAY_ACCESS: {
            const ArrayAccessData& access = state->ast->GetArrayAccess(expr);
            NodeRef found = FindInExpression(state, match, access.array);
            return found.IsValid() ? found : FindInExpression(state, match, access.index);
        }
        default:
            return NodeRef::Null();
    }
}

static NodeRef FindEvalCall(ComptimeState* state, NodeRef expr) {
    return FindInExpression(state, [&](NodeRef node) {
        return node.Type() == ASTNodeType::FUNCTION_CALL &&
               EvalFunctionHook(state, node, nullptr, state->ast->GetFunctionCall(node).arguments.count, nullptr);
    }, expr);
}

static bool HasEvalUpdate(ComptimeState* state, NodeRef expr) {
    if (!state->values.count) return false;
    return FindInExpression(state, [&](NodeRef node) {
        if (node.Type() != ASTNodeType::UNARY_OP) return false;
        const auto& unary = state->ast->GetUnaryOp(node);
        EvalTarget target{};
        return IsUpdate(unary.op) && FindEvalTarget(state, unary.operand, &target);
    }, expr).IsValid();
}

// Resolve every label before executing an arm. A nonconstant selector in
// an expansion can still be emitted as an ordinary runtime switch. Eval
// functions, which cannot emit runtime statements, require a known selector.
static bool SelectSwitchArm(ComptimeState* state, const SwitchData& sw,
                            bool execute, NodeRef* selected) {
    auto read = [&](NodeRef ref, u32* bits) {
        ref = state->ast->FoldedOperand(ref);
        LiteralValue value;
        if (ref.Type() == ASTNodeType::LITERAL) value = state->ast->GetLiteral(ref).value;
        else if (!EvalExpression(state, ref, &value, execute)) return false;
        switch (value.type) {
            case LiteralValue::INT: *bits = u32(value.intValue); return true;
            case LiteralValue::UINT: *bits = value.uintValue; return true;
            case LiteralValue::BOOL: *bits = u32(value.boolValue); return true;
            default: return false;
        }
    };
    u32 key;
    if (!read(sw.expression, &key)) return false;
    *selected = sw.defaultCase;
    std::unordered_set<u32> labels;
    for (u32 i = 0; i < sw.cases.count; ++i) {
        const NodeRef arm = sw.cases[i];
        const auto values = state->ast->GetSwitchCase(arm).values;
        for (u32 j = 0; j < values.count; ++j) {
            u32 value;
            if ((execute && HasEvalUpdate(state, values[j])) || !read(values[j], &value)) {
                if (execute)
                    Report(state, values[j], "Eval switch case values must be integer, bool or enum constants");
                return false;
            }
            if (execute && !sw.labelsChecked && !labels.insert(value).second) {
                Report(state, values[j], "Duplicate switch case value");
                return false;
            }
            if (value == key) *selected = arm;
        }
    }
    return true;
}

// A runtime condition cannot choose which mutation to execute at compile
// time. Evaluate the cloned condition so any earlier updates run only once.
static bool SelectOperand(ComptimeState* state, NodeRef condition, bool* selected) {
    LiteralValue value;
    if (EvalExpression(state, condition, &value, false) && LiteralToBool(value, selected)) return true;
    Report(state, condition, "An update to an eval variable requires a compile-time condition");
    return false;
}

static bool CheckExecutedBudget(ComptimeState* state, NodeRef node) {
    if (++state->budget.executedStatements > state->budget.maxExecutedStatements) {
        Report(state, node, "Comptime execution exceeded statement budget");
        return false;
    }
    return true;
}

static bool CheckEmitBudget(ComptimeState* state, NodeRef node) {
    if (++state->budget.emittedStatements > state->budget.maxEmittedStatements) {
        Report(state, node, "Comptime expansion exceeded emitted statement budget");
        return false;
    }
    return true;
}

static void AppendStatement(ComptimeState* state, BlockData& outBlock, NodeRef stmt) {
    if (stmt.IsNull()) return;
    outBlock.statements.Push(state->arena, stmt);
    state->emittedStatements.Push(state->arena, stmt);
}

static bool ProcessBlock(ComptimeState* state, NodeRef blockRef);
static NodeRef CloneNode(ComptimeState* state, NodeRef node, bool statement = false);

static NodeRef CloneBlockLike(ComptimeState* state, NodeRef node, bool evalBlock) {
    const BlockData& src = state->ast->GetBlock(node);
    std::vector<NodeRef> statements;
    statements.reserve(src.statements.count);
    for (u32 i = 0; i < src.statements.count; i++) {
        statements.push_back(src.statements[i]);
    }
    NodeRef cloned = evalBlock
        ? ASTFactory::MakeEvalBlock(state->ast, state->ast->GetLine(node), state->ast->GetColumn(node))
        : ASTFactory::MakeBlock(state->ast, state->ast->GetLine(node), state->ast->GetColumn(node));
    for (NodeRef stmt : statements) {
        NodeRef child = CloneNode(state, stmt);
        if (child.IsValid()) {
            state->ast->GetBlock(cloned).statements.Push(state->arena, child);
        }
    }
    return cloned;
}

static NodeRef CloneNodeImpl(ComptimeState* state, NodeRef node, bool statement);

static NodeRef CloneNode(ComptimeState* state, NodeRef node, bool statement) {
    NodeRef cloned = CloneNodeImpl(state, node, statement);
    if (cloned.IsNull() || cloned == node) return cloned;
    AST& ast = *state->ast;
    const u32 namePosition = ast.GetNamePosition(node);
    if (namePosition != 0) ast.namePositions.Set(state->arena, cloned.packed, namePosition);
    if (ast.FindEndPosition(node) != 0) {
        ast.SetEndPosition(cloned, ast.GetEndLine(node), ast.GetEndColumn(node));
    }
    if (const char* file = ast.GetDeclarationSource(node)) {
        ast.SetDeclarationSource(cloned, ast.InternSourceFile(file));
    }
    if (node.Type() == ASTNodeType::VARIABLE_DECL && cloned.Type() == node.Type()) {
        ast.GetVariableDecl(cloned).typePosition = ast.GetVariableDecl(node).typePosition;
        ast.GetVariableDecl(cloned).namePosition = ast.GetVariableDecl(node).namePosition;
    }
    return cloned;
}

static NodeRef CloneNodeImpl(ComptimeState* state, NodeRef node, bool statement) {
    if (node.IsNull()) return NodeRef::Null();
    if (state->budget.cloneDepth >= state->budget.maxCloneDepth) {
        Report(state, node, "Comptime clone depth exceeded");
        return NodeRef::Null();
    }
    if (++state->budget.cloneNodes > state->budget.maxCloneNodes) {
        Report(state, node, "Comptime clone node budget exceeded");
        return NodeRef::Null();
    }

    struct DepthGuard {
        ComptimeBudget* budget;
        explicit DepthGuard(ComptimeBudget* b) : budget(b) { budget->cloneDepth++; }
        ~DepthGuard() { budget->cloneDepth--; }
    } guard(&state->budget);

    u32 line = state->ast->GetLine(node);
    u32 col = state->ast->GetColumn(node);

    if ((node.Type() == ASTNodeType::ARRAY_ACCESS && IsEvalArray(state, node)) ||
        (node.Type() == ASTNodeType::MEMBER_ACCESS &&
         state->ast->GetMemberAccess(node).member.nameHash == Utils::HashStr("length") &&
         IsEvalArray(state, state->ast->GetMemberAccess(node).object))) {
        LiteralValue value{};
        if (EvalExpression(state, node, &value)) return MakeLiteralNode(state->ast, value, line, col);
        if (!state->hadError) Report(state, node, "An eval array requires compile-time indices");
        return NodeRef::Null();
    }

    switch (node.Type()) {
        case ASTNodeType::IDENTIFIER: {
            const IdentifierData& src = state->ast->GetIdentifier(node);
            if (IsEvalArray(state, node)) {
                Report(state, node, "An eval array must be indexed before use in a runtime expression");
                return NodeRef::Null();
            }
            LiteralValue value;
            if (LookupBindingValue(state, src.name.nameHash, &value)) {
                NodeRef lit = MakeLiteralNode(state->ast, value, line, col);
                if (lit.IsValid()) return lit;
            }
            NodeRef cloned = ASTFactory::MakeIdentifier(state->ast, src.name, line, col);
            state->ast->GetIdentifier(cloned) = src;
            state->ast->identifierConstBindingHashes[cloned.Index()] =
                state->ast->identifierConstBindingHashes[node.Index()];
            return cloned;
        }
        case ASTNodeType::LITERAL: {
            const LiteralData& src = state->ast->GetLiteral(node);
            NodeRef lit = MakeLiteralNode(state->ast, src.value, line, col);
            return lit.IsValid() ? lit : node;
        }
        case ASTNodeType::BINARY_OP: {
            const auto src = state->ast->GetBinaryOp(node);
            NodeRef left = CloneNode(state, src.left);
            if ((src.op == BinaryOpType::AND || src.op == BinaryOpType::OR) && HasEvalUpdate(state, src.right)) {
                bool truth;
                if (!SelectOperand(state, left, &truth)) return NodeRef::Null();
                if (truth == (src.op == BinaryOpType::OR))
                    return ASTFactory::MakeLiteralBool(state->ast, truth, line, col);
            }
            NodeRef right = CloneNode(state, src.right);
            return ASTFactory::MakeBinaryOp(state->ast, src.op, left, right, line, col);
        }
        case ASTNodeType::UNARY_OP: {
            const auto src = state->ast->GetUnaryOp(node);
            EvalTarget target{};
            if (IsUpdate(src.op) && FindEvalTarget(state, src.operand, &target)) {
                LiteralValue value;
                if (EvalExpression(state, node, &value)) return MakeLiteralNode(state->ast, value, line, col);
                Report(state, node, "Invalid compile-time increment or decrement");
                return NodeRef::Null();
            }
            return ASTFactory::MakeUnaryOp(state->ast, src.op,
                                           CloneNode(state, src.operand), line, col);
        }
        case ASTNodeType::TERNARY_EXPRESSION: {
            const auto src = state->ast->GetTernaryExpression(node);
            NodeRef condition = CloneNode(state, src.condition);
            if (HasEvalUpdate(state, src.trueExpr) || HasEvalUpdate(state, src.falseExpr)) {
                bool truth;
                if (!SelectOperand(state, condition, &truth)) return NodeRef::Null();
                return CloneNode(state, truth ? src.trueExpr : src.falseExpr);
            }
            NodeRef trueExpr = CloneNode(state, src.trueExpr);
            NodeRef falseExpr = CloneNode(state, src.falseExpr);
            return ASTFactory::MakeTernaryExpr(state->ast, condition, trueExpr, falseExpr, line, col);
        }
        case ASTNodeType::MEMBER_ACCESS: {
            const auto src = state->ast->GetMemberAccess(node);
            NodeRef object = CloneNode(state, src.object);
            NodeRef cloned = ASTFactory::MakeMemberAccess(state->ast, object, src.member, line, col);
            MemberAccessData& dst = state->ast->GetMemberAccess(cloned);
            dst.isModuleQualified = src.isModuleQualified;
            dst.qualifiedNameHash = src.qualifiedNameHash;
            return cloned;
        }
        case ASTNodeType::ARRAY_ACCESS: {
            const auto src = state->ast->GetArrayAccess(node);
            NodeRef array = CloneNode(state, src.array);
            NodeRef index = CloneNode(state, src.index);
            return ASTFactory::MakeArrayAccess(state->ast, array, index, line, col);
        }
        case ASTNodeType::ASSIGNMENT: {
            const auto src = state->ast->GetAssignment(node);
            NodeRef target = CloneNode(state, src.target);
            NodeRef value;
            if (src.isCompound && src.value.Type() == ASTNodeType::BINARY_OP) {
                const auto op = state->ast->GetBinaryOp(src.value);
                NodeRef rhs = CloneNode(state, op.right);
                value = ASTFactory::MakeBinaryOp(state->ast, op.op, target, rhs,
                                                 state->ast->GetLine(src.value), state->ast->GetColumn(src.value));
            } else {
                value = CloneNode(state, src.value);
            }
            return ASTFactory::MakeAssignment(state->ast, target, value, line, col,
                                              src.interpolation, src.isCompound, src.sampling);
        }
        case ASTNodeType::BLOCK: {
            if (!statement) return CloneBlockLike(state, node, false);
            // Process a fresh block once, while its locals are in scope. A
            // second clone in the parent scope could fold shadowed names.
            NodeRef block = ASTFactory::MakeBlock(state->ast, line, col);
            state->ast->GetBlock(block).statements = state->ast->GetBlock(node).statements;
            return ProcessBlock(state, block) ? block : NodeRef::Null();
        }
        case ASTNodeType::EVAL_BLOCK:
            return CloneBlockLike(state, node, true);
        case ASTNodeType::VARIABLE_DECL: {
            const VariableDeclData src = state->ast->GetVariableDecl(node);
            NodeRef initializer = src.isConst ? state->ast->FoldedOperand(src.initializer) : src.initializer;
            NodeRef cloned = ASTFactory::MakeVariableDecl(state->ast, src.name, src.type,
                                                          CloneNode(state, initializer),
                                                          src.isConst, line, col, src.storageClass,
                                                          src.arrayDimensions, src.arrayLength,
                                                          src.arrayElementTypeHash);
            state->ast->GetVariableDecl(cloned).isEval = src.isEval;
            state->ast->GetVariableDecl(cloned).arraySizes = src.arraySizes;
            return cloned;
        }
        case ASTNodeType::FUNCTION_CALL: {
            const FunctionCallData& src = state->ast->GetFunctionCall(node);
            if (EvalFunctionHook(state, node, nullptr, src.arguments.count, nullptr)) {
                LiteralValue value;
                if (EvalExpression(state, node, &value)) {
                    return MakeLiteralNode(state->ast, value, line, col);
                }
            }
            if (src.name.nameHash == TypeHashes::FLOAT && src.arguments.count == 1) {
                LiteralValue argValue;
                if (EvalExpression(state, src.arguments[0], &argValue, false)) {
                    LiteralValue castValue{};
                    castValue.type = LiteralValue::FLOAT;
                    if (argValue.type == LiteralValue::FLOAT) {
                        castValue.floatValue = argValue.floatValue;
                        return ASTFactory::MakeLiteralFloat(state->ast, castValue.floatValue, line, col);
                    }
                    if (argValue.type == LiteralValue::INT) {
                        castValue.floatValue = static_cast<float>(argValue.intValue);
                        return ASTFactory::MakeLiteralFloat(state->ast, castValue.floatValue, line, col);
                    }
                    if (argValue.type == LiteralValue::UINT) {
                        castValue.floatValue = static_cast<float>(argValue.uintValue);
                        return ASTFactory::MakeLiteralFloat(state->ast, castValue.floatValue, line, col);
                    }
                }
            }
            ArenaString name = src.name;
            u16 intrinsicIndex = src.intrinsicIndex;
            u8 flags = src.flags;
            u32 moduleIndex = src.moduleIndex;
            u32 moduleQualifiedHash = src.moduleQualifiedHash;
            NodeRef moduleObject = src.moduleObject;
            std::vector<NodeRef> args;
            args.reserve(src.arguments.count);
            for (u32 i = 0; i < src.arguments.count; i++) {
                args.push_back(src.arguments[i]);
            }
            NodeRef clonedModuleObject = moduleObject.IsValid()
                ? CloneNode(state, moduleObject)
                : NodeRef::Null();

            NodeRef cloned = ASTFactory::MakeFunctionCall(state->ast, name, line, col);
            FunctionCallData& dst = state->ast->GetFunctionCall(cloned);
            dst.intrinsicIndex = intrinsicIndex;
            dst.flags = flags;
            dst.moduleIndex = moduleIndex;
            dst.moduleQualifiedHash = moduleQualifiedHash;
            dst.moduleObject = clonedModuleObject;
            for (NodeRef arg : args) {
                NodeRef clonedArg = CloneNode(state, arg);
                state->ast->GetFunctionCall(cloned).arguments.Push(state->arena, clonedArg);
            }
            return cloned;
        }
        case ASTNodeType::IF_STATEMENT:
        case ASTNodeType::EVAL_IF: {
            const auto statements = state->ast->GetBlock(node).statements;
            NodeRef cloned = node.Type() == ASTNodeType::EVAL_IF
                ? ASTFactory::MakeEvalIfStatement(state->ast, line, col)
                : ASTFactory::MakeIfStatement(state->ast, line, col);
            state->ast->SetSelectionHint(cloned, state->ast->GetSelectionHint(node));
            if (!statements.count) return cloned;
            // Substitute any updates in the condition exactly once.
            NodeRef condition = CloneNode(state, statements[0]);
            if (condition.IsNull()) return NodeRef::Null();
            state->ast->GetBlock(cloned).statements.Push(state->arena, condition);
            bool truth = false;
            LiteralValue value;
            bool known = state->values.count && EvalExpression(state, condition, &value, false) &&
                         LiteralToBool(value, &truth);
            for (u32 i = 1; i < statements.count; ++i) {
                RuntimeScope branch(state, !known ? Execution::Conditional :
                    (i == 1) == truth ? Execution::Selected : Execution::Unselected);
                NodeRef child = CloneNode(state, statements[i], true);
                if (child.IsValid()) {
                    state->ast->GetBlock(cloned).statements.Push(state->arena, child);
                }
            }
            return cloned;
        }
        case ASTNodeType::SWITCH: {
            AST& ast = *state->ast;
            const auto selector = ast.GetSwitch(node).expression;
            auto operand = [&](NodeRef value) {
                if (value != selector && HasEvalUpdate(state, value)) {
                    Report(state, value, "switch case values must be compile-time constants");
                    return NodeRef::Null();
                }
                NodeRef copy = CloneNode(state, value);
                if (copy.IsNull() || copy.Type() == ASTNodeType::LITERAL ||
                    copy.Type() == ASTNodeType::IDENTIFIER || ast.FoldedOperand(value) != value) return copy;
                // A substituted eval variable or call can make an expression
                // constant for the first time, including in an unrolled loop.
                LiteralValue folded;
                if (EvalExpression(state, copy, &folded, false) &&
                    (folded.type == LiteralValue::INT || folded.type == LiteralValue::UINT ||
                     folded.type == LiteralValue::BOOL || folded.type == LiteralValue::FLOAT)) {
                    NodeRef literal = MakeLiteralNode(&ast, folded, ast.GetLine(copy), ast.GetColumn(copy));
                    ast.foldedOperands.Set(state->arena, copy.packed, literal.Index() + 1);
                }
                return copy;
            };
            // Clone the header first. Updates in one arm must not change the
            // values used to resolve labels in another arm.
            NodeRef result = ASTClone::CloneSwitch(&ast, node, operand, [](NodeRef block) { return block; });
            const auto sw = ast.GetSwitch(result);
            NodeRef selected = NodeRef::Null();
            bool known = state->values.count && SelectSwitchArm(state, sw, false, &selected);
            auto lower = [&](NodeRef arm) {
                RuntimeScope branch(state, !known ? Execution::Conditional :
                    arm == selected ? Execution::Selected : Execution::Unselected, true);
                NodeRef body = CloneNode(state, ast.GetSwitchCase(arm).body, true);
                ast.GetSwitchCase(arm).body = body;
            };
            for (u32 i = 0; i < sw.cases.count; ++i) lower(sw.cases[i]);
            if (sw.defaultCase.IsValid()) lower(sw.defaultCase);
            return result;
        }
        case ASTNodeType::FOR_CSTYLE: {
            const auto src = state->ast->GetForCStyle(node);
            NodeRef init = CloneNode(state, src.init);
            BindingScope scope(state);
            if (src.init.Type() == ASTNodeType::VARIABLE_DECL) {
                AddShadow(state, state->ast->GetVariableDecl(src.init).name.nameHash);
            }
            RuntimeScope loop(state, Execution::Repeated);
            NodeRef condition = CloneNode(state, src.condition);
            NodeRef increment = CloneNode(state, src.increment);
            NodeRef body = CloneNode(state, src.body, true);
            return ASTFactory::MakeForCStyle(state->ast, init, condition, increment, body,
                                             src.isEval, line, col, src.isWhile);
        }
        case ASTNodeType::FOR_RANGE: {
            const auto src = state->ast->GetForRange(node);
            NodeRef start = CloneNode(state, src.rangeStart);
            NodeRef end = CloneNode(state, src.rangeEnd);
            NodeRef step = CloneNode(state, src.step);
            BindingScope scope(state);
            ShadowIterator(state, src.iteratorVar);
            RuntimeScope loop(state, Execution::Repeated);
            return ASTFactory::MakeForRange(state->ast, src.iteratorVar, start, end, step,
                                            CloneNode(state, src.body, true),
                                            src.inclusive, src.isEval, line, col);
        }
        case ASTNodeType::FOR_COLLECTION: {
            const auto src = state->ast->GetForCollection(node);
            NodeRef collection = CloneNode(state, src.collection);
            BindingScope scope(state);
            ShadowIterator(state, src.iteratorVar);
            RuntimeScope loop(state, Execution::Repeated);
            return ASTFactory::MakeForCollection(state->ast, src.iteratorVar, collection,
                                                 CloneNode(state, src.body, true),
                                                 src.isEval, src.length, line, col);
        }
        case ASTNodeType::LOOP: {
            const auto src = state->ast->GetLoop(node);
            NodeRef count = CloneNode(state, src.count);
            RuntimeScope loop(state, Execution::Repeated);
            NodeRef body = CloneNode(state, src.body, true);
            return ASTFactory::MakeLoop(state->ast, count, body, CloneNode(state, src.untilCondition),
                                        src.isEval, line, col);
        }
        case ASTNodeType::RETURN: {
            const AssignmentData& src = state->ast->GetAssignment(node);
            return ASTFactory::MakeReturn(state->ast, CloneNode(state, src.value), line, col);
        }
        default:
            return node;
    }
}

static bool ExecuteStatement(ComptimeState* state, NodeRef stmt, BlockData& outBlock, bool evalContext);

static bool BindCompileTimeDecl(ComptimeState* state, NodeRef stmt, bool requireEvalContext) {
    const VariableDeclData& decl = state->ast->GetVariableDecl(stmt);
    if (!decl.isEval && !(requireEvalContext && decl.isConst) && !state->functionDepth) return false;
    if (decl.initializer.IsNull()) {
        Report(state, stmt, "Compile-time declarations must be initialized");
        return true;
    }

    LiteralValue value;
    if (!EvalExpression(state, decl.initializer, &value)) {
        Report(state, decl.initializer, "Compile-time declaration initializer is not a compile-time value");
        return true;
    }

    TypeInfo typeInfo = TypeInfoFromTypeName(decl.type);
    if (!CoerceLiteralToType(typeInfo, &value)) {
        Report(state, stmt, "Type mismatch in compile-time declaration");
        return true;
    }

    // Parsing has already popped this scope. A symbol-table lookup by name
    // here could overwrite an unrelated pipeline constant.
    AddBinding(state, decl.name.nameHash, typeInfo, value);
    return true;
}

static bool ExecuteAssignmentIfComptime(ComptimeState* state, NodeRef stmt) {
    const auto assign = state->ast->GetAssignment(stmt);
    if (IsEvalArray(state, assign.target)) {
        Report(state, assign.target, "Cannot assign to a compile-time constant array");
        return true;
    }
    EvalTarget target{};
    if (!FindEvalTarget(state, assign.target, &target)) return false;
    EvalStateSoA eval;
    InitEval(state, eval);
    if (!CaptureLanes(&eval, assign.target, &target)) return true;

    const bool compound = assign.isCompound && assign.value.Type() == ASTNodeType::BINARY_OP;
    NodeRef rhs = assign.value;
    LiteralValue previous{};
    if (compound) {
        previous = target.Read(state);
        rhs = state->ast->GetBinaryOp(assign.value).right;
    }
    LiteralValue value;
    if (!CompileTimeEvaluatorSoA::CanEvaluateNode(&eval, rhs) ||
        !CompileTimeEvaluatorSoA::EvaluateNode(&eval, rhs, &value) ||
        (compound && !CompileTimeEvaluatorSoA::EvaluateBinaryValues(
            &eval, state->ast->GetBinaryOp(assign.value).op, previous, value, &value))) {
        Report(state, rhs, "Compile-time assignment value is not a compile-time value");
        return true;
    }
    if (!target.Store(state, stmt, value)) {
        Report(state, stmt, assign.target.Type() == ASTNodeType::MEMBER_ACCESS
            ? "Invalid compile-time swizzle assignment: the value must match the selected components"
            : "Type mismatch in compile-time assignment");
    }
    return true;
}

static bool ExecuteBlockAsEval(ComptimeState* state, NodeRef blockRef, BlockData& outBlock) {
    const auto statements = state->ast->GetBlock(blockRef).statements;
    BindingScope scope(state);
    for (u32 i = 0; i < statements.count && !HasExit(state); ++i) {
        if (!ExecuteStatement(state, statements[i], outBlock, true)) return false;
    }
    return !state->hadError;
}

static bool ExecuteEvalIf(ComptimeState* state, NodeRef stmt, BlockData& outBlock, bool evalContext) {
    const auto ifData = state->ast->GetBlock(stmt);
    if (ifData.statements.count == 0) return true;

    LiteralValue condValue;
    if (!EvalExpression(state, ifData.statements[0], &condValue)) {
        Report(state, ifData.statements[0], "Eval if condition must be a compile-time value");
        return false;
    }
    bool conditionTrue = false;
    if (!LiteralToBool(condValue, &conditionTrue)) {
        Report(state, ifData.statements[0], "Eval if condition must resolve to bool, int, uint, or float");
        return false;
    }

    NodeRef selected = NodeRef::Null();
    if (conditionTrue && ifData.statements.count >= 2) selected = ifData.statements[1];
    if (!conditionTrue && ifData.statements.count >= 3) selected = ifData.statements[2];
    if (selected.IsNull()) return true;

    if (evalContext) {
        return ExecuteStatement(state, selected, outBlock, true);
    }

    if (!CheckEmitBudget(state, selected)) return false;
    AppendStatement(state, outBlock, CloneNode(state, selected, true));
    return !state->hadError;
}

// An unrolled runtime array read still occurs at the start of its iteration.
// Retain each coordinate so normal subscript type and bounds checks apply.
static NodeRef CollectionItem(ComptimeState* state, NodeRef source,
                              const ArrayBinding& array, u32 index) {
    AST& ast = *state->ast;
    const u32 line = ast.GetLine(source), col = ast.GetColumn(source);
    NodeRef item = CloneNode(state, source);
    u32 stride = array.length;
    for (u32 j = 0; j < array.dimensions.count; ++j) {
        const u32 dim = array.dimensions[j];
        stride /= dim;
        LiteralValue pos{};
        pos.type = LiteralValue::UINT;
        pos.uintValue = (index / stride) % dim;
        item = ASTFactory::MakeArrayAccess(&ast, item, MakeLiteralNode(&ast, pos, line, col), line, col);
    }
    return item;
}

static bool ExecuteEvalForCollection(ComptimeState* state, NodeRef stmt, BlockData& outBlock) {
    AST& ast = *state->ast;
    const auto loop = ast.GetForCollection(stmt);
    BindingScope scope(state);
    ArrayBinding array{};
    if (!FindArray(state, loop.collection, &array)) {
        Report(state, loop.collection, "Eval collection must be a named fixed-size array");
        return false;
    }
    const auto elementType = TypeInfoFromTypeName(array.type);
    if (array.globalDecl.IsValid()) {
        // Only a collection loop needs all the global elements.
        const auto decl = ast.GetVariableDecl(array.globalDecl);
        const u32 savedFirst = state->firstFunctionBinding;
        state->firstFunctionBinding = state->bindings.count;
        const u32 first = state->values.count;
        if (CollectArrayValues(state, decl, elementType, false)) array.firstValue = first;
        state->firstFunctionBinding = savedFirst;
    }
    const NodeRef iterator = loop.iteratorVar;
    ArenaString name;
    if (iterator.Type() == ASTNodeType::VARIABLE_DECL) {
        const auto& typed = ast.GetVariableDecl(iterator);
        if (typed.type.nameHash != array.type.nameHash || !typed.initializer.IsNull()) {
            Report(state, iterator, "A collection iterator must match the element type and have no initializer");
            return false;
        }
        name = typed.name;
    } else if (iterator.Type() == ASTNodeType::IDENTIFIER) {
        name = ast.GetIdentifier(iterator).name;
    } else {
        Report(state, stmt, "Expected a collection iterator name");
        return false;
    }
    if (array.firstValue == INVALID_U32 && state->functionDepth) {
        Report(state, loop.collection, "Eval function requires compile-time collection elements");
        return false;
    }

    const u32 line = ast.GetLine(iterator), col = ast.GetColumn(iterator);
    EvalControlScope control(state);
    for (u32 i = 0; i < array.length; ++i) {
        if (++state->budget.loopIterations > state->budget.maxLoopIterations) {
            Report(state, stmt, "Eval collection loop exceeded iteration limit");
            return false;
        }
        BindingScope iteration(state);
        BlockData emitted{};
        if (array.firstValue != INVALID_U32) {
            const auto value = state->values[array.firstValue + i].value;
            AddBinding(state, name.nameHash, elementType, value);
        } else {
            if (!CheckEmitBudget(state, stmt)) return false;
            NodeRef item = CollectionItem(state, loop.collection, array, i);
            NodeRef local = ASTFactory::MakeVariableDecl(&ast, name, array.type, item, false, line, col);
            AppendStatement(state, emitted, local);
            AddShadow(state, name.nameHash);
        }
        if (!ExecuteStatement(state, loop.body, emitted, true)) return false;
        if (emitted.statements.count) {
            if (!CheckEmitBudget(state, stmt)) return false;
            NodeRef block = ASTFactory::MakeBlock(&ast, line, col);
            ast.GetBlock(block).statements = emitted.statements;
            AppendStatement(state, outBlock, block);
        }
        if (control.FinishIteration()) return true;
    }
    return !state->hadError;
}

static bool ExecuteEvalForRange(ComptimeState* state, NodeRef stmt, BlockData& outBlock) {
    const auto loop = state->ast->GetForRange(stmt);
    if (loop.iteratorVar.Type() != ASTNodeType::IDENTIFIER &&
        loop.iteratorVar.Type() != ASTNodeType::VARIABLE_DECL) {
        Report(state, stmt, "Eval for iterator must be an identifier");
        return false;
    }

    LiteralValue startValue, endValue;
    if (!EvalExpression(state, loop.rangeStart, &startValue) ||
        !EvalExpression(state, loop.rangeEnd, &endValue)) {
        Report(state, stmt, "Eval for range bounds must be compile-time values");
        return false;
    }
    auto integer = [](const LiteralValue& v) {
        return v.type == LiteralValue::INT || v.type == LiteralValue::UINT;
    };
    if (!integer(startValue) || !integer(endValue)) {
        Report(state, stmt, "Eval for range bounds must resolve to integers");
        return false;
    }
    const CoreType type = loop.IteratorType(*state->ast,
        endValue.type == LiteralValue::UINT ? CoreType::UINT : CoreType::INT);
    // Convert the bounds like runtime lowering, then advance in a wider
    // type so the last inclusive iteration never wraps into another trip.
    auto bound = [&](const LiteralValue& v) {
        const u32 bits = v.type == LiteralValue::UINT ? v.uintValue : u32(v.intValue);
        return type == CoreType::UINT ? s64(bits) : s64(s32(bits));
    };
    const s64 start = bound(startValue), end = bound(endValue);
    s64 step = 1;
    if (!loop.step.IsNull()) {
        LiteralValue stepValue;
        if (!EvalExpression(state, loop.step, &stepValue) || !integer(stepValue)) {
            Report(state, loop.step, "Eval for step must resolve to an integer");
            return false;
        }
        step = stepValue.type == LiteralValue::UINT ? s64(stepValue.uintValue) : s64(stepValue.intValue);
    }
    if (!step) {
        Report(state, loop.step, "Eval for step must not be zero");
        return false;
    }

    const auto name = loop.IteratorName(*state->ast);
    auto shouldContinue = [&](s64 value) {
        if (step > 0) return loop.inclusive ? value <= end : value < end;
        return loop.inclusive ? value >= end : value > end;
    };

    EvalControlScope control(state);
    for (s64 i = start; shouldContinue(i); i += step) {
        if (++state->budget.loopIterations > state->budget.maxLoopIterations) {
            Report(state, stmt, "Eval for exceeded iteration limit");
            return false;
        }
        LiteralValue value{};
        if (type == CoreType::UINT) {
            value.type = LiteralValue::UINT;
            value.uintValue = static_cast<u32>(i);
        } else {
            value.type = LiteralValue::INT;
            value.intValue = static_cast<s32>(i);
        }
        BindingScope iteration(state);
        AddBinding(state, name.nameHash, TYPE_INFO(type, 1, false), value);
        if (!ExecuteStatement(state, loop.body, outBlock, true)) return false;
        if (control.FinishIteration()) return true;
    }
    return true;
}

static bool ExecuteEvalLoop(ComptimeState* state, NodeRef stmt, BlockData& outBlock) {
    const auto loop = state->ast->GetLoop(stmt);
    u32 count = INVALID_U32;
    if (loop.count.IsValid()) {
        LiteralValue value;
        if (!EvalExpression(state, loop.count, &value) ||
            (value.type != LiteralValue::INT && value.type != LiteralValue::UINT)) {
            Report(state, loop.count, "Eval loop count must resolve to an integer");
            return false;
        }
        if (value.type == LiteralValue::INT && value.intValue < 0) {
            Report(state, loop.count, "Eval loop count must not be negative");
            return false;
        }
        count = value.type == LiteralValue::UINT ? value.uintValue : u32(value.intValue);
    } else if (loop.untilCondition.IsNull()) {
        Report(state, stmt, "Infinite eval loops require an until condition");
        return false;
    }

    EvalControlScope control(state);
    for (u32 i = 0; i < count; ++i) {
        if (++state->budget.loopIterations > state->budget.maxLoopIterations) {
            Report(state, stmt, "Eval loop exceeded iteration limit");
            return false;
        }
        if (!ExecuteStatement(state, loop.body, outBlock, true)) return false;
        if (control.FinishIteration()) return true;
        // A skip, like the end of the body, reaches the post-condition.
        if (loop.untilCondition.IsNull()) continue;
        LiteralValue untilValue;
        if (!EvalExpression(state, loop.untilCondition, &untilValue)) {
            Report(state, loop.untilCondition, "Eval loop until condition must be a compile-time value");
            return false;
        }
        bool done;
        if (!LiteralToBool(untilValue, &done)) {
            Report(state, loop.untilCondition, "Eval loop until condition must resolve to bool, int, uint, or float");
            return false;
        }
        if (done) return true;
    }
    return true;
}

static bool ExecuteEvalWhile(ComptimeState* state, NodeRef stmt, BlockData& outBlock) {
    const auto loop = state->ast->GetForCStyle(stmt);
    EvalControlScope control(state);
    while (true) {
        LiteralValue conditionValue;
        if (!EvalExpression(state, loop.condition, &conditionValue)) {
            Report(state, loop.condition, "Eval while condition must be a compile-time value");
            return false;
        }

        bool conditionTrue = false;
        if (!LiteralToBool(conditionValue, &conditionTrue)) {
            Report(state, loop.condition, "Eval while condition must resolve to bool, int, uint, or float");
            return false;
        }
        if (!conditionTrue) return true;

        if (++state->budget.loopIterations > state->budget.maxLoopIterations) {
            Report(state, stmt, "Eval while exceeded iteration limit");
            return false;
        }
        if (!ExecuteStatement(state, loop.body, outBlock, true)) return false;
        if (control.FinishIteration()) return true;
    }
}

static bool ExecuteStatement(ComptimeState* state, NodeRef stmt, BlockData& outBlock, bool evalContext) {
    if (stmt.IsNull()) return true;
    if (HasExit(state)) return true;
    if (!CheckExecutedBudget(state, stmt)) return false;

    switch (stmt.Type()) {
        case ASTNodeType::BREAK_STATEMENT:
        case ASTNodeType::SKIP_STATEMENT:
            if (EvalControlScope::InLoop(state) && state->runtimeScope != state->evalControl->runtimeBoundary) {
                // A runtime switch can be emitted in every unrolled iteration.
                // Its selector cannot decide how many iterations to emit.
                if (RuntimeScope::HasLoop(state->runtimeScope, state->evalControl->runtimeBoundary)) break;
                Report(state, stmt, "Exiting an eval loop requires a compile-time condition");
                return false;
            }
            if (evalContext && state->evalControl && state->evalControl->functionDepth == state->functionDepth &&
                (stmt.Type() == ASTNodeType::BREAK_STATEMENT || EvalControlScope::InLoop(state))) {
                state->evalControl->exit = stmt.Type() == ASTNodeType::BREAK_STATEMENT
                    ? EvalControlScope::Exit::Break : EvalControlScope::Exit::Skip;
                return true;
            }
            if (state->functionDepth) {
                Report(state, stmt, stmt.Type() == ASTNodeType::BREAK_STATEMENT
                    ? "break outside a loop in an eval function" : "skip outside a loop in an eval function");
                return false;
            }
            if (stmt.Type() == ASTNodeType::BREAK_STATEMENT) RuntimeScope::NoteBreak(state->runtimeScope);
            break;
        case ASTNodeType::SWITCH:
            if (evalContext) {
                const auto sw = state->ast->GetSwitch(stmt);
                NodeRef selected = NodeRef::Null();
                if (SelectSwitchArm(state, sw, true, &selected)) {
                    if (selected.IsNull()) return true;
                    NodeRef body = state->ast->GetSwitchCase(selected).body;
                    // In a loop, break exits the loop even from inside an arm.
                    if (EvalControlScope::InLoop(state) ||
                        (!state->functionDepth && RuntimeScope::HasLoop(state->runtimeScope))) {
                        return ExecuteStatement(state, body, outBlock, true);
                    }
                    EvalControlScope control(state, EvalControlScope::Kind::Arm);
                    return ExecuteStatement(state, body, outBlock, true);
                }
                if (state->hadError) return false;
                if (state->functionDepth) {
                    Report(state, sw.expression, "Eval switch selector must be a compile-time integer, bool or enum value");
                    return false;
                }
            }
            break;
        case ASTNodeType::EVAL_BLOCK:
            return ExecuteBlockAsEval(state, stmt, outBlock);
        case ASTNodeType::EVAL_IF:
            return ExecuteEvalIf(state, stmt, outBlock, evalContext);
        case ASTNodeType::BLOCK:
            if (evalContext) return ExecuteBlockAsEval(state, stmt, outBlock);
            break;
        case ASTNodeType::VARIABLE_DECL: {
            const VariableDeclData& decl = state->ast->GetVariableDecl(stmt);
            if (decl.isEval || (evalContext && decl.isConst) || state->functionDepth) {
                if (decl.arrayDimensions) BindArray(state, stmt, true);
                else BindCompileTimeDecl(state, stmt, evalContext);
                return !state->hadError;
            }
            break;
        }
        case ASTNodeType::ASSIGNMENT:
            if (ExecuteAssignmentIfComptime(state, stmt)) return !state->hadError;
            break;
        case ASTNodeType::UNARY_OP: {
            const auto unary = state->ast->GetUnaryOp(stmt);
            EvalTarget target{};
            if (IsUpdate(unary.op) && FindEvalTarget(state, unary.operand, &target)) {
                LiteralValue ignored;
                if (!EvalExpression(state, stmt, &ignored))
                    Report(state, stmt, "Invalid compile-time increment or decrement");
                return !state->hadError;
            }
            break;
        }
        case ASTNodeType::RETURN:
            if (state->functionDepth) {
                const AssignmentData& ret = state->ast->GetAssignment(stmt);
                if (ret.value.IsNull() || !EvalExpression(state, ret.value, &state->returnValue)) {
                    Report(state, stmt, "Eval function must return a compile-time value");
                    return false;
                }
                state->hasReturn = true;
                return true;
            }
            break;
        case ASTNodeType::IF_STATEMENT:
            if (evalContext) return ExecuteEvalIf(state, stmt, outBlock, true);
            break;
        case ASTNodeType::FOR_RANGE: {
            const ForRangeData& loop = state->ast->GetForRange(stmt);
            if (evalContext || loop.isEval) return ExecuteEvalForRange(state, stmt, outBlock);
            break;
        }
        case ASTNodeType::FOR_COLLECTION:
            if (evalContext || state->ast->GetForCollection(stmt).isEval)
                return ExecuteEvalForCollection(state, stmt, outBlock);
            break;
        case ASTNodeType::FOR_CSTYLE: {
            const ForCStyleData& loop = state->ast->GetForCStyle(stmt);
            if (evalContext || loop.isEval) {
                if (loop.isWhile) return ExecuteEvalWhile(state, stmt, outBlock);
                Report(state, stmt, "C-style for loops are not supported in eval contexts");
                return false;
            }
            break;
        }
        case ASTNodeType::LOOP: {
            const LoopData& loop = state->ast->GetLoop(stmt);
            if (evalContext || loop.isEval) return ExecuteEvalLoop(state, stmt, outBlock);
            break;
        }
        default:
            break;
    }

    if (state->functionDepth) {
        Report(state, stmt, "Statement cannot be executed in an eval function");
        return false;
    }
    NodeRef cloned = CloneNode(state, stmt, true);
    if (!cloned.IsValid()) return !state->hadError;
    if (!CheckEmitBudget(state, stmt)) return false;
    AppendStatement(state, outBlock, cloned);

    if (stmt.Type() == ASTNodeType::VARIABLE_DECL) {
        const VariableDeclData& decl = state->ast->GetVariableDecl(cloned);
        if (decl.arrayDimensions) BindArray(state, cloned, false);
        else AddShadow(state, decl.name.nameHash);
    }
    return !state->hadError;
}

static bool EvalFunctionHook(void* user, NodeRef call, const LiteralValue* args,
                             u32 argCount, LiteralValue* outValue) {
    auto* state = static_cast<ComptimeState*>(user);
    if (state->currentPipeline.IsNull()) return false;
    const FunctionCallData& callData = state->ast->GetFunctionCall(call);
    // Module-qualified calls and method calls resolve elsewhere, even when
    // their name matches a pipeline eval function.
    if ((callData.flags & (FunctionCallFlags::IS_MODULE_FUNCTION | FunctionCallFlags::IS_METHOD_CALL)) ||
        callData.moduleQualifiedHash != 0 || callData.moduleObject.IsValid()) {
        return false;
    }
    const PipelineData& pipeline = state->ast->GetPipeline(state->currentPipeline);
    NodeRef selected = NodeRef::Null();
    u32 bestConversions = INVALID_U32;
    for (u32 i = 0; i < pipeline.functions.count; ++i) {
        NodeRef candidate = pipeline.functions[i];
        const FunctionDeclData& fn = state->ast->GetFunction(candidate);
        if (!fn.isEval || fn.name.nameHash != callData.name.nameHash || fn.parameters.count != argCount) continue;
        if (!args) return true;
        u32 conversions = 0;
        bool compatible = true;
        for (u32 p = 0; p < argCount && compatible; ++p) {
            LiteralValue coerced = args[p];
            compatible = CoerceLiteralToType(TypeInfoFromTypeName(fn.parameters[p].second), &coerced);
            if (coerced.type != args[p].type) ++conversions;
        }
        if (compatible && conversions < bestConversions) {
            selected = candidate;
            bestConversions = conversions;
            if (!conversions) break;
        }
    }
    if (selected.IsNull()) return false;
    if (state->functionDepth >= 128) {
        Report(state, call, "Eval function call depth exceeded");
        return false;
    }
    const FunctionDeclData& fn = state->ast->GetFunction(selected);
    bool savedReturn = state->hasReturn;
    LiteralValue savedValue = state->returnValue;
    state->hasReturn = false;
    ++state->functionDepth;
    // Eval functions have lexical scope. Only arguments cross a call.
    const u32 savedFirst = state->firstFunctionBinding;
    state->firstFunctionBinding = state->bindings.count;
    PushScope(state);
    for (u32 p = 0; p < argCount; ++p) {
        const TypeInfo type = TypeInfoFromTypeName(fn.parameters[p].second);
        LiteralValue value = args[p];
        if (bestConversions) CoerceLiteralToType(type, &value);
        AddBinding(state, fn.parameters[p].first.nameHash, type, value);
    }
    BlockData unused{};
    bool ok = ExecuteStatement(state, fn.body, unused, true);
    if (ok && !state->hasReturn) {
        Report(state, call, "Eval function completed without returning a value");
        ok = false;
    }
    if (ok && !CoerceLiteralToType(TYPE_INFO(fn.returnType, 1, false), &state->returnValue)) {
        Report(state, call, "Type mismatch in eval function return");
        ok = false;
    }
    LiteralValue result = state->returnValue;
    PopScope(state);
    --state->functionDepth;
    state->firstFunctionBinding = savedFirst;
    state->hasReturn = savedReturn;
    state->returnValue = savedValue;
    if (ok && outValue) *outValue = result;
    return ok;
}

// Keep the lifetime of a statement list separate from its lexical scope.
// Pass constants remain visible while processing the functions and stages.
static ArenaArray<NodeRef> ProcessStatements(ComptimeState* state, ArenaArray<NodeRef> inputStatements) {
    u32 inputCount = inputStatements.count;
    BlockData rewritten{};
    rewritten.statements.Init(state->arena, inputCount > 0 ? inputCount : 1);

    u32 listStart = state->emittedStatements.count;
    for (u32 i = 0; i < inputCount && !state->hadError; i++) {
        ExecuteStatement(state, inputStatements[i], rewritten, false);
    }

    ComptimeEmitList emitList{};
    emitList.firstStatement = listStart;
    emitList.statementCount = state->emittedStatements.count - listStart;
    state->emitLists.Push(state->arena, emitList);

    return rewritten.statements;
}

static bool ProcessBlock(ComptimeState* state, NodeRef blockRef) {
    if (blockRef.IsNull() || blockRef.Type() != ASTNodeType::BLOCK) return true;
    BindingScope scope(state);
    const auto statements = state->ast->GetBlock(blockRef).statements;
    state->ast->GetBlock(blockRef).statements = ProcessStatements(state, statements);
    return !state->hadError;
}

static bool ProcessFunction(ComptimeState* state, NodeRef functionRef) {
    if (functionRef.IsNull()) return true;
    FunctionDeclData& fn = state->ast->GetFunction(functionRef);
    if (fn.isEval) return true;
    if (fn.body.IsNull()) return true;
    BindingScope scope(state);
    for (u32 i = 0; i < fn.parameters.count; ++i) {
        const auto& [name, type] = fn.parameters[i];
        if (i < fn.parameterArraySizes.count && fn.parameterArraySizes[i].count) {
            const auto sizes = fn.parameterArraySizes[i];
            u32 length = 1;
            for (u32 j = 0; j < sizes.count; ++j) length *= sizes[j];
            AddArrayBinding(state, name.nameHash, {type, sizes, length});
        } else {
            AddShadow(state, name.nameHash);
        }
    }
    if (fn.body.Type() == ASTNodeType::BLOCK) return ProcessBlock(state, fn.body);
    if (fn.body.Type() == ASTNodeType::PATTERN_MATCH) {
        const PatternMatchData& match = state->ast->GetPatternMatch(fn.body);
        for (u32 a = 0; a < match.arms.count; ++a) {
            NodeRef armRef = match.arms[a];
            BindingScope armScope(state);
            const auto& arm = state->ast->GetPatternMatch(armRef);
            for (u32 i = 0; i < arm.bindings.count; ++i) {
                AddShadow(state, arm.bindings[i].first.nameHash);
            }
            NodeRef body = arm.body;
            if (body.Type() == ASTNodeType::BLOCK) {
                if (!ProcessBlock(state, body)) return false;
            } else {
                state->ast->GetPatternMatch(armRef).body = CloneNode(state, body);
            }
        }
        return !state->hadError;
    }
    if (fn.body.Type() == ASTNodeType::VERTEX_STAGE ||
        fn.body.Type() == ASTNodeType::FRAGMENT_STAGE ||
        fn.body.Type() == ASTNodeType::COMPUTE_STAGE) {
        // The template does not yet have values for its eval expressions.
        if (fn.parameters.count) return true;
        ShaderStageData& stage = state->ast->GetShaderStage(fn.body);
        return stage.body.IsNull() || ProcessBlock(state, stage.body);
    }
    return true;
}


static bool ProcessPass(ComptimeState* state, NodeRef passRef) {
    PassData& pass = state->ast->GetPass(passRef);

    auto processStage = [&](NodeRef stageRef) -> bool {
        if (stageRef.IsNull()) return true;
        ShaderStageData& stage = state->ast->GetShaderStage(stageRef);
        // Deferred stage calls live outside the stage block. Fold their eval
        // arguments while the interpreter still has the function bindings.
        if (stage.isDeferred && FindEvalCall(state, stage.deferredExpr).IsValid()) {
            stage.deferredExpr = CloneNode(state, stage.deferredExpr);
            return !state->hadError;
        }
        return stage.body.IsNull() || ProcessBlock(state, stage.body);
    };

    BindingScope scope(state);
    if (pass.consts.count) {
        pass.consts = ProcessStatements(state, pass.consts);
        if (state->hadError) return false;
    }

    for (u32 i = 0; i < pass.functions.count; i++) {
        if (!ProcessFunction(state, pass.functions[i])) return false;
    }

    return processStage(pass.vertexShader) &&
           processStage(pass.fragmentShader) &&
           processStage(pass.computeShader);
}

static bool ProcessEnum(ComptimeState* state, NodeRef enumRef) {
    const EnumDeclData& enumDecl = state->ast->GetEnumDecl(enumRef);
    for (u32 i = 0; i < enumDecl.methods.count; i++) {
        if (!ProcessFunction(state, enumDecl.methods[i])) return false;
    }
    return true;
}

static bool ProcessStruct(ComptimeState* state, NodeRef structRef) {
    const StructDeclData& structDecl = state->ast->GetStructDecl(structRef);
    if (!structDecl.methods.count) return true;
    BindingScope scope(state);
    for (u32 i = 0; i < structDecl.fields.count; ++i) {
        AddShadow(state, structDecl.fields[i].name.nameHash);
    }
    for (u32 i = 0; i < structDecl.methods.count; i++) {
        if (!ProcessFunction(state, structDecl.methods[i])) return false;
    }
    return true;
}

static const char* CopyMessage(ComptimeState* state, const std::string& message) {
    char* copy = static_cast<char*>(state->arena->Allocate(message.size() + 1, 1));
    memcpy(copy, message.c_str(), message.size() + 1);
    return copy;
}

// The parser folds pipeline constants while parsing, before eval functions
// can run. A constant whose initializer calls one is folded here instead, the
// way a stage-local const is; otherwise each use would lower a call to a
// function with no runtime body.
static bool FoldPipelineConst(ComptimeState* state, NodeRef declRef) {
    if (declRef.Type() != ASTNodeType::VARIABLE_DECL) return true;
    const VariableDeclData& decl = state->ast->GetVariableDecl(declRef);
    if (decl.arrayDimensions > 0) return true;
    Symbol* sym = SymbolTable::LookupByHash(state->symbols, decl.name.nameHash);
    if (!sym || sym->kind != SymbolKind::VARIABLE) return true;
    VariableData& var = state->symbols->variables[sym->index];
    if (var.hasEvalValue || var.constExpr != decl.initializer) return true;

    if (FindEvalCall(state, decl.initializer).IsNull()) {
        // No eval call, but the initializer may read a constant folded above
        // (const float B = A * 2.0;). Record its value so later constants and
        // eval code can read it; uses still lower the initializer.
        LiteralValue value;
        if (EvalExpression(state, decl.initializer, &value) &&
            CoerceLiteralToType(var.typeInfo, &value)) {
            var.isEval = true;
            var.hasEvalValue = true;
            var.evalValue = value;
        }
        return !state->hadError;
    }

    // Cloning substitutes each eval call whose arguments are compile-time.
    NodeRef folded = CloneNode(state, decl.initializer);
    if (state->hadError) return false;
    NodeRef evalCall = FindEvalCall(state, folded);
    if (evalCall.IsValid()) {
        Report(state, declRef, CopyMessage(state,
            "Pipeline constant '" + decl.name.ToString(state->sourceBase) +
            "' calls eval function '" +
            state->ast->GetFunctionCall(evalCall).name.ToString(state->sourceBase) +
            "' with arguments that are not compile-time values"));
        return false;
    }

    LiteralValue value;
    if (EvalExpression(state, folded, &value) && CoerceLiteralToType(var.typeInfo, &value)) {
        NodeRef literal = MakeLiteralNode(state->ast, value, state->ast->GetLine(folded),
                                          state->ast->GetColumn(folded));
        if (literal.IsValid()) {
            folded = literal;
            var.isEval = true;
            var.hasEvalValue = true;
            var.evalValue = value;
        }
    }
    state->ast->GetVariableDecl(declRef).initializer = folded;
    var.constExpr = folded;
    return true;
}

static bool ProcessPipeline(ComptimeState* state, NodeRef pipelineRef) {
    state->currentPipeline = pipelineRef;
    PipelineData& pipeline = state->ast->GetPipeline(pipelineRef);
    for (u32 i = 0; i < pipeline.consts.count; i++) {
        if (!FoldPipelineConst(state, pipeline.consts[i])) return false;
    }
    for (u32 i = 0; i < pipeline.functions.count; i++) {
        if (!ProcessFunction(state, pipeline.functions[i])) return false;
    }
    for (u32 i = 0; i < pipeline.enums.count; i++) {
        if (!ProcessEnum(state, pipeline.enums[i])) return false;
    }
    for (u32 i = 0; i < state->ast->structDecls.count; i++) {
        NodeRef structRef(ASTNodeType::STRUCT_DECL, i);
        if (!ProcessStruct(state, structRef)) return false;
    }
    for (u32 i = 0; i < pipeline.passes.count; i++) {
        if (!ProcessPass(state, pipeline.passes[i])) return false;
    }
    return true;
}

static bool ProcessModule(ComptimeState* state, NodeRef moduleRef) {
    ModuleNodeData& module = state->ast->GetModule(moduleRef);
    for (u32 i = 0; i < module.functions.count; i++) {
        if (!ProcessFunction(state, module.functions[i])) return false;
    }
    for (u32 i = 0; i < module.enums.count; i++) {
        if (!ProcessEnum(state, module.enums[i])) return false;
    }
    for (u32 i = 0; i < module.structs.count; i++) {
        if (!ProcessStruct(state, module.structs[i])) return false;
    }
    return true;
}

static bool ValidateNoEvalNodes(ComptimeState* state, NodeRef node) {
    if (node.IsNull() || state->hadError) return !state->hadError;
    switch (node.Type()) {
        case ASTNodeType::EVAL_BLOCK:
        case ASTNodeType::EVAL_IF:
            Report(state, node, "Comptime pass left an eval node before IR lowering");
            return false;
        case ASTNodeType::BLOCK: {
            const BlockData& block = state->ast->GetBlock(node);
            for (u32 i = 0; i < block.statements.count; i++) {
                if (!ValidateNoEvalNodes(state, block.statements[i])) return false;
            }
            return true;
        }
        case ASTNodeType::IF_STATEMENT: {
            const BlockData& block = state->ast->GetBlock(node);
            for (u32 i = 0; i < block.statements.count; i++) {
                if (!ValidateNoEvalNodes(state, block.statements[i])) return false;
            }
            return true;
        }
        case ASTNodeType::SWITCH: {
            const auto& sw = state->ast->GetSwitch(node);
            for (u32 i = 0; i < sw.cases.count; ++i) {
                if (!ValidateNoEvalNodes(state, state->ast->GetSwitchCase(sw.cases[i]).body)) return false;
            }
            return sw.defaultCase.IsNull() ||
                   ValidateNoEvalNodes(state, state->ast->GetSwitchCase(sw.defaultCase).body);
        }
        case ASTNodeType::FOR_CSTYLE: {
            const ForCStyleData& loop = state->ast->GetForCStyle(node);
            return ValidateNoEvalNodes(state, loop.init) &&
                   ValidateNoEvalNodes(state, loop.condition) &&
                   ValidateNoEvalNodes(state, loop.increment) &&
                   ValidateNoEvalNodes(state, loop.body);
        }
        case ASTNodeType::FOR_RANGE: {
            const ForRangeData& loop = state->ast->GetForRange(node);
            if (loop.isEval) {
                Report(state, node, "Comptime pass left an eval for before IR lowering");
                return false;
            }
            return ValidateNoEvalNodes(state, loop.body);
        }
        case ASTNodeType::FOR_COLLECTION: {
            const ForCollectionData& loop = state->ast->GetForCollection(node);
            if (loop.isEval) {
                Report(state, node, "Comptime pass left an eval collection loop before IR lowering");
                return false;
            }
            return ValidateNoEvalNodes(state, loop.body);
        }
        case ASTNodeType::LOOP: {
            const LoopData& loop = state->ast->GetLoop(node);
            if (loop.isEval) {
                Report(state, node, "Comptime pass left an eval loop before IR lowering");
                return false;
            }
            return ValidateNoEvalNodes(state, loop.body);
        }
        default:
            return true;
    }
}

static void InitState(ComptimeState& state, CompilationContext* context, Parser* parser) {
    state.context = context;
    state.parser = parser;
    state.ast = &context->ast;
    state.symbols = &parser->symbolTable;
    state.arena = &context->arena;
    state.sourceBase = parser->sourceBase();
    state.hadError = false;
    state.values.Init(state.arena, 64);
    state.bindings.Init(state.arena, 64);
    state.scopes.Init(state.arena, 32);
    state.frames.Init(state.arena, 32);
    state.emittedStatements.Init(state.arena, 128);
    state.emitLists.Init(state.arena, 32);
    state.diagnostics.Init(state.arena, 8);
    InitBudget(&state.budget);
}

} // namespace

bool StageInstance::Expand(CompilationContext* context, Parser* parser, NodeRef pipeline,
                           NodeRef function, NodeRef stage) const {
    if (stage.IsNull()) return false;
    ComptimeState state{};
    InitState(state, context, parser);
    state.currentPipeline = pipeline;
    AST& ast = *state.ast;
    const auto& fn = ast.GetFunction(function);
    const NodeRef body = ast.GetShaderStage(stage).body;
    if (body.IsNull()) return false;

    // Read-only inputs can fold directly to literals. A write to a shadowing
    // local with the same spelling only makes this test more conservative.
    for (u32 i = 0; i < fn.parameters.count; ++i) {
        const auto& [name, type] = fn.parameters[i];
        AddBinding(&state, name.nameHash, TypeInfoFromTypeName(type), arguments[i]);
    }
    auto requireLocal = [&](NodeRef target) {
        while (target.Type() == ASTNodeType::MEMBER_ACCESS || target.Type() == ASTNodeType::ARRAY_ACCESS) {
            target = target.Type() == ASTNodeType::MEMBER_ACCESS
                ? ast.GetMemberAccess(target).object : ast.GetArrayAccess(target).array;
        }
        u32 index;
        if (target.Type() == ASTNodeType::IDENTIFIER &&
            LookupBindingIndex(&state, ast.GetIdentifier(target).name.nameHash, &index)) {
            state.bindings[index].flags = BINDING_STAGE_INPUT;
        }
    };
    for (u32 i = firstAssignment; i < ast.assignments.count; ++i) {
        requireLocal(ast.assignments[i].target);
    }
    for (u32 i = firstUnaryOp; i < ast.unaryOps.count; ++i) {
        const auto& op = ast.unaryOps[i];
        if (op.op == UnaryOpType::ADDRESS_OF || op.op == UnaryOpType::PRE_INCREMENT ||
            op.op == UnaryOpType::POST_INCREMENT || op.op == UnaryOpType::PRE_DECREMENT ||
            op.op == UnaryOpType::POST_DECREMENT) requireLocal(op.operand);
    }

    // Explicit eval expressions see the original inputs. Ordinary statements
    // get independent local copies of any input they can modify.
    if (!ProcessBlock(&state, body) || !ValidateNoEvalNodes(&state, body)) return false;
    auto& block = ast.GetBlock(body);
    ArenaArray<NodeRef> statements{};
    for (u32 i = 0; i < fn.parameters.count; ++i) {
        if (!(state.bindings[i].flags & BINDING_STAGE_INPUT)) continue;
        if (!statements.count) statements.Init(state.arena, fn.parameters.count + block.statements.count);
        const auto& [name, type] = fn.parameters[i];
        u32 line = ast.GetLine(function), col = ast.GetColumn(function);
        if (i < fn.parameterPositions.count && fn.parameterPositions[i].namePosition) {
            AST::UnpackPosition(fn.parameterPositions[i].namePosition, line, col);
        }
        NodeRef value = MakeLiteralNode(&ast, arguments[i], line, col);
        NodeRef local = ASTFactory::MakeVariableDecl(&ast, name, type, value, false, line, col);
        statements.Push(state.arena, local);
    }
    if (!statements.count) return true;
    for (u32 i = 0; i < block.statements.count; ++i) {
        statements.Push(state.arena, block.statements[i]);
    }
    block.statements = statements;
    return true;
}

bool RunComptimeInterpreter(CompilationContext* context, Parser* parser,
                            NodeRef root, std::string* outError) {
    if (!context || !parser || root.IsNull()) return true;

    ComptimeState state{};
    InitState(state, context, parser);

    bool ok = true;
    if (root.Type() == ASTNodeType::PIPELINE) {
        ok = ProcessPipeline(&state, root);
        if (ok) {
            const PipelineData& pipeline = state.ast->GetPipeline(root);
            for (u32 i = 0; i < pipeline.passes.count && ok; i++) {
                const PassData& pass = state.ast->GetPass(pipeline.passes[i]);
                if (pass.vertexShader.IsValid()) ok = ValidateNoEvalNodes(&state, state.ast->GetShaderStage(pass.vertexShader).body);
                if (ok && pass.fragmentShader.IsValid()) ok = ValidateNoEvalNodes(&state, state.ast->GetShaderStage(pass.fragmentShader).body);
                if (ok && pass.computeShader.IsValid()) ok = ValidateNoEvalNodes(&state, state.ast->GetShaderStage(pass.computeShader).body);
            }
        }
    } else if (root.Type() == ASTNodeType::MODULE) {
        ok = ProcessModule(&state, root);
    }

    if (!ok || state.hadError) {
        if (outError) {
            if (state.diagnostics.count > 0 && state.diagnostics[0].message) {
                *outError = state.diagnostics[0].message;
            } else {
                *outError = "Comptime interpretation failed";
            }
        }
        return false;
    }
    return true;
}

} // namespace BWSL::Comptime
