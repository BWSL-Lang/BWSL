#pragma once

#include "core/bwsl_ast_soa.h"
#include "core/bwsl_custom_type_registry.h"
#include "core/bwsl_defs.h"
#include "core/bwsl_diagnostics.h"
#include "core/bwsl_gl_names.h"
#include "core/bwsl_optimizations.h"
#include "phases/ir_generation/bwsl_ir_analysis.h" // For OutputSlot constants
#include "phases/ir_generation/bwsl_ir_gen.h"
#include "phases/optimization/bwsl_ir_edit.h"
#include "core/bwsl_mem_pool.h"
#include "core/bwsl_resource_reflection.h"
#include "core/bwsl_symbol_table.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace BWSL::IR {

// Maximum number of registers supported for a single shader pass
// Stay below the 14-bit operand tag boundary while accommodating inlined PBR/IBL.
static constexpr u32 MAX_REGISTERS = IR::RegisterLimit;
using BWSL::IsArray;
using BWSL::MakeOverloadMask;
using BWSL::MakeOverloadMaskFromTypeHash;
using BWSL::OverloadMaskMatches;
using BWSL::OverloadTypeMask;

// A growable array in the stage's IR memory pool, as ArenaArray is in an
// arena: growing leaves the old block in the pool. Cleared, it keeps its
// block; reset with `= {}` when the pool changes.
template <typename T>
struct PoolArray {
  static_assert(std::is_trivially_copyable_v<T>, "PoolArray copies with memcpy");
  T *data = nullptr;
  u32 count = 0;
  u32 capacity = 0;

  void Push(IRMemoryPool *pool, const T &item) {
    if (count == capacity) {
      u32 grown = capacity ? capacity * 2 : 16;
      T *next = static_cast<T *>(pool->Allocate(grown * sizeof(T), alignof(T)));
      if (count) memcpy(next, data, count * sizeof(T));
      data = next;
      capacity = grown;
    }
    data[count++] = item;
  }
  // `count` items, zeroed.
  void Zeroed(IRMemoryPool *pool, u32 items) {
    if (items > capacity) {
      data = static_cast<T *>(pool->Allocate(items * sizeof(T), alignof(T)));
      capacity = items;
    }
    count = items;
    if (items) memset(data, 0, items * sizeof(T));
  }
  void Clear() { count = 0; }
  bool Empty() const { return count == 0; }
  bool Contains(const T &item) const {
    for (u32 i = 0; i < count; i++)
      if (data[i] == item) return true;
    return false;
  }
  T &Back() { return data[count - 1]; }
  void Pop() { count--; }
  T &operator[](u32 index) { return data[index]; }
  const T &operator[](u32 index) const { return data[index]; }
};

// =============================================================================
// PassVaryingContext - Tracks vertex outputs for fragment input resolution
// =============================================================================
// During pass compilation, this context collects all output.xxx assignments
// from the vertex shader and assigns them sequential slot indices. The fragment
// shader then uses this same context to resolve input.xxx to the correct slots.

struct VaryingInfo {
  u32 nameHash;  // Hash of the varying name (e.g., "worldPos")
  u32 slot;      // Assigned slot index (0, 1, 2, ...)
  CoreType type; // Type of the varying (FLOAT3, FLOAT4, etc.)
  InterpolationMode interpolation;
  InterpolationSampling sampling;
  char name[32]; // Actual name string for GLES output
};

struct PassVaryingContext {
  VaryingInfo varyings[OutputSlot::VARYING_COUNT];
  u32 count = 0;
  // What each varying holds, as the vertex stage's optimizer found it
  // (count 0 for nothing known), for the fragment stage's.
  DeclaredBounds bounds[OutputSlot::VARYING_COUNT] = {};
  bool varyingLimitDiagnosed = false;
  // Set by the driver once the vertex stage lowered cleanly, so the varying
  // table is complete and a fragment read of a missing name is a user error.
  // Stays false when there is no vertex stage or its lowering failed.
  bool vertexStageLowered = false;
  // Pipeline-level GL names a new varying's v_<name> must not repeat.
  const std::vector<GLReservedName> *reservedGLNames = nullptr;

  // Add a new varying or return existing slot
  // A store without decorators keeps the varying's qualifiers; a decorated
  // store sets them or, once set, must repeat them (`conflict` otherwise).
  // `typeConflict` reports a store whose type differs from the varying's
  // first-assigned type; `existingType` receives that first type.
  u32 AddOrGetSlot(u32 nameHash, CoreType type, const char *nameStr = nullptr,
                   InterpolationMode interpolation = InterpolationMode::Default,
                   InterpolationSampling sampling = InterpolationSampling::Center,
                   bool *conflict = nullptr, bool *typeConflict = nullptr,
                   CoreType *existingType = nullptr) {
    if (conflict) {
      *conflict = false;
    }
    if (typeConflict) {
      *typeConflict = false;
    }
    // Check if already exists
    for (u32 i = 0; i < count; i++) {
      if (varyings[i].nameHash == nameHash) {
        if (existingType) {
          *existingType = varyings[i].type;
        }
        if (typeConflict && type != CoreType::INVALID &&
            varyings[i].type != CoreType::INVALID && varyings[i].type != type) {
          *typeConflict = true;
        }
        if (interpolation != InterpolationMode::Default ||
            sampling != InterpolationSampling::Center) {
          if (varyings[i].interpolation == InterpolationMode::Default &&
              varyings[i].sampling == InterpolationSampling::Center) {
            varyings[i].interpolation = interpolation;
            varyings[i].sampling = sampling;
          } else if ((varyings[i].interpolation != interpolation ||
                      varyings[i].sampling != sampling) && conflict) {
            *conflict = true;
          }
        }
        return varyings[i].slot;
      }
    }
    // Add new varying
    if (count >= OutputSlot::VARYING_COUNT) return INVALID_INDEX;
    u32 slot = count;
    varyings[count].nameHash = nameHash;
    varyings[count].slot = slot;
    varyings[count].type = type;
    varyings[count].interpolation = interpolation;
    varyings[count].sampling = sampling;
    // Store actual name for GLES output
    if (nameStr) {
      strncpy(varyings[count].name, nameStr, 31);
      varyings[count].name[31] = '\0';
    } else {
      varyings[count].name[0] = '\0';
    }
    count++;
    return slot;
  }

  // Get slot for an existing varying (returns -1 if not found)
  s32 GetSlot(u32 nameHash) const {
    for (u32 i = 0; i < count; i++) {
      if (varyings[i].nameHash == nameHash) {
        return (s32)varyings[i].slot;
      }
    }
    return -1;
  }

  CoreType GetType(u32 slot) const {
    if (slot < count)
      return varyings[slot].type;
    return CoreType::FLOAT3;
  }

  InterpolationMode GetInterpolation(u32 slot) const {
    if (slot < count)
      return varyings[slot].interpolation;
    return InterpolationMode::Default;
  }

  InterpolationSampling GetSampling(u32 slot) const {
    if (slot < count)
      return varyings[slot].sampling;
    return InterpolationSampling::Center;
  }
};

struct IRLowering {
  IRBuilder builder;
  IRProgram program;
  IRMemoryPool *pool;
  const SymbolTableData *symbols;
  AST *ast; // SoA AST - required for all data access

  // Track current context
  ShaderStage currentStage;
  u32 currentFunction;

  // LowerExpression recursion depth — pathological AST (deeply nested
  // binary/function-call trees from fuzzer inputs) blows the thread stack
  // without a cap. Guarded in LowerExpression with MAX_LOWER_DEPTH.
  u32 lowerDepth = 0;
  PoolArray<NodeRef> pendingBinaryOps;

    struct SourceNodeGuard {
        IRBuilder& builder;
        u32 savedNode;
        SourceNodeGuard(IRBuilder& target, NodeRef node)
            : builder(target), savedNode(target.currentSourceNode) {
            builder.currentSourceNode = node.packed;
        }
        ~SourceNodeGuard() { builder.currentSourceNode = savedNode; }
    };

    // Lowers what follows in the debug scope of `function`'s body, inlined
    // at the current source node, until it goes out of scope.
    struct DebugScopeGuard {
        IRBuilder& builder;
        u32 savedScope;
        DebugScopeGuard(IRBuilder& target, NodeRef function)
            : builder(target), savedScope(target.currentScope) {
            builder.currentScope = builder.AddDebugScope(function.packed, builder.currentSourceNode);
        }
        ~DebugScopeGuard() { builder.currentScope = savedScope; }
    };


  // An expression's register is only valid for this particular invocation
  // of its AST. A callee gets a fresh cache, then puts the caller's back.
  struct ExpressionCache {
    struct Entry {
      u16 reg = IR::UnusedOperand;
      bool integerCast = false;
    };
    struct Change {
      u32 node;
      Entry previous;
    };
    std::unordered_map<u32, Entry> entries;
    std::vector<Change> changes;
    u32 depth = 0;

    ExpressionCache() = default;
    ExpressionCache(ExpressionCache&&) = default;
    ExpressionCache& operator=(ExpressionCache&&) = default;

    Entry Lookup(u32 node) const {
      auto it = entries.find(node);
      return it == entries.end() ? Entry{} : it->second;
    }

    u16 Get(u32 node) const { return Lookup(node).reg; }

    void Set(u32 node, u16 reg, bool integerCast = false) {
      Entry &entry = entries[node];
      if (entry.reg == reg) return;
      if (depth) changes.push_back({node, entry});
      entry = {reg, integerCast};
    }
  } nodeRegisters;

  // A call can occur inside an active branch. Preserve the caller's
  // pending changes as well as its entries, even on a diagnostic exit.
  struct CallExpressionScope {
    ExpressionCache& cache;
    ExpressionCache caller;
    explicit CallExpressionScope(ExpressionCache& cache)
        : cache(cache), caller(std::exchange(cache, {})) {}
    ~CallExpressionScope() { cache = std::move(caller); }
  };

  // A branch or unrolled iteration can use every dominating expression.
  // Undo just its own writes, including overrides of cached lvalue indices.
  struct ExpressionScope {
    ExpressionCache& cache;
    size_t start;
    bool active;

    ExpressionScope(ExpressionCache& cache, bool active = true)
        : cache(cache), start(cache.changes.size()), active(active) {
      if (active) ++cache.depth;
    }
    ExpressionScope(const ExpressionScope&) = delete;
    ExpressionScope& operator=(const ExpressionScope&) = delete;

    void Restore() const {
      while (cache.changes.size() > start) {
        const auto& change = cache.changes.back();
        if (change.previous.reg == IR::UnusedOperand) cache.entries.erase(change.node);
        else cache.entries[change.node] = change.previous;
        cache.changes.pop_back();
      }
    }

    ~ExpressionScope() {
      if (active) {
        Restore();
        --cache.depth;
      }
    }
  };

  // Every property of a name belongs to the same lexical binding. A
  // scalar shadowing a struct must hide its field layout just as it hides
  // the register. A texture handle and a uint constant can also share the
  // same operand encoding, so record the resource type on the binding.
  struct LocalBinding {
    u16 reg;
    bool initialized = false;
    bool isConst = false;
    u32 structHash = 0;
    CoreType resourceType = CoreType::INVALID;
    u8 callDepth = 0;
    bool storageReceiver = false;
  };
  struct BindingChange {
    u32 name;
    LocalBinding previous;
    bool shadowed;
  };
  // Snapshot only the shared constants once per stage. A function can see
  // its own locals and these constants, never a caller's local variables.
  std::unordered_map<u32, LocalBinding> stageConstants;
  std::unordered_map<u32, LocalBinding> localBindings;
  std::vector<BindingChange> bindingChanges;

  // The receiver is registered before entering a method. Its implicit
  // fields sit between the method's lexical bindings and stage constants.
  u32 ReceiverFieldOffset(u32 name) const {
    if (!currentStructMethodTypeHash) return INVALID_INDEX;
    auto type = structTypeMap.find(currentStructMethodTypeHash);
    if (type == structTypeMap.end()) return INVALID_INDEX;
    const auto &info = program.structTypes[type->second];
    for (u32 i = 0; i < info.fieldCount; ++i) {
      const u32 offset = info.fieldOffset + i;
      if (program.structFieldNameHashes[offset] == name) return offset;
    }
    return INVALID_INDEX;
  }

  const LocalBinding *FindBinding(u32 name) const {
    auto it = localBindings.find(name);
    if (it == localBindings.end()) return nullptr;
    if (it->second.callDepth == inlineDepth) return &it->second;
    auto global = stageConstants.find(name);
    if (global == stageConstants.end() || ReceiverFieldOffset(name) != INVALID_INDEX)
      return nullptr;
    return &global->second;
  }

  bool HasValueBinding(u32 name) const {
    return FindBinding(name) || ReceiverFieldOffset(name) != INVALID_INDEX;
  }

  LocalBinding &BindVariable(u32 name, u16 reg) {
    auto [it, inserted] = localBindings.try_emplace(name);
    bindingChanges.push_back({name, it->second, !inserted});
    it->second = LocalBinding{reg};
    it->second.callDepth = static_cast<u8>(inlineDepth);
    return it->second;
  }

  // Undo only the declarations made in this scope. Assignments to an
  // outer variable still write through to its original register.
  struct BindingScope {
    IRLowering &lowering;
    size_t start;
    explicit BindingScope(IRLowering &owner)
        : lowering(owner), start(owner.bindingChanges.size()) {}
    BindingScope(const BindingScope &) = delete;
    BindingScope &operator=(const BindingScope &) = delete;
    void Restore() {
      while (lowering.bindingChanges.size() > start) {
        const auto &change = lowering.bindingChanges.back();
        if (change.shadowed)
          lowering.localBindings.at(change.name) = change.previous;
        else
          lowering.localBindings.erase(change.name);
        lowering.bindingChanges.pop_back();
      }
    }
    ~BindingScope() { Restore(); }
  };

  // Map struct type name hash -> IR struct type index
  std::unordered_map<u32, u32> structTypeMap;

  // Plain enums use scalar registers. Retain their declared receiver types
  // separately so their integer representation stays visible to the backends.
  std::unordered_map<u16, const EnumData *> enumReceiverTypes;
  void RecordEnumReceiver(u16 reg, u32 typeNameHash);
  void RecordEnumField(u16 reg, u32 structHash, u32 fieldIndex);

  // Registers holding a struct-field array *value* (the dest of an
  // OP_STRUCT_EXTRACT of an array field, or a value derived from one via
  // element insertion). The registerTypes entry for such a register holds
  // the element CoreType, so subscripting it must not demote the type the
  // way plain vector/matrix subscripts do (vector -> scalar, matrix ->
  // column vector).
  struct StructArrayValueInfo {
    CoreType elemType;
    u32 length;
    u16 parentStructReg;
    u16 fieldIndex;
    u32 parentStructHash;
    u32 elemStructHash;
  };
  std::unordered_map<u16, StructArrayValueInfo> structArrayValueRegs;

  // The actual binding determines the shape, even when a nested scope
  // shadows the name. Storage itself is a flat array of the product size.
  std::unordered_map<u16, ArenaArray<u32>> localArrayDimensions;

  // Vector temporaries built from scalar constants only, mapped to the
  // OP_VEC_CONSTRUCT that defines them. These registers are written once, so
  // arithmetic on them can be folded into another constant vector.
  std::unordered_map<u16, u32> constantVectors;

  // Record `dest` as a struct-field array value when the extracted field is
  // an array. Call after emitting OP_STRUCT_EXTRACT for a struct field.
  void MarkIfStructArrayField(u16 dest, u16 parentStructReg,
                              u32 parentStructHash, u32 fieldOffset,
                              u16 fieldIndex, CoreType fieldType) {
    if (program.structFieldArraySizes) {
      u32 len = program.structFieldArraySizes[fieldOffset + fieldIndex];
      if (len > 0) {
        u32 elemStructHash = 0;
        if (program.structFieldTypeHashes) {
          elemStructHash =
              program.structFieldTypeHashes[fieldOffset + fieldIndex];
        }
        structArrayValueRegs[dest] =
            StructArrayValueInfo{fieldType, len, parentStructReg, fieldIndex,
                                 parentStructHash, elemStructHash};
      }
    }
  }

  u32 currentStructMethodTypeHash = 0;
  u16 currentStructMethodSelfReg = 0xFFFF;
  bool currentStructMethodIsConst = false;

  // Inlining state
  u16 inlineReturnReg =
      0xFFFF; // Register to store return value during inlining
  u16 inlineReturnFlagReg = 0xFFFF; // Bool register for early-return tracking
  CoreType inlineReturnType = CoreType::INVALID; // Declared return type
  u32 inlineReturnStructHash = 0; // Declared struct return type, if any
  u32 inlineReturnCounter = 0;    // Counts returns seen during current inlining
  u32 inlineReturnFlagReads = 0;  // Counts reads of inlineReturnFlagReg
  u32 inlineReturnGuardDepth = 0; // Suppress nested return guards
  u32 inlineDepth = 0; // Current inlining depth (for recursion detection)
  u32 inlineModuleIndex =
      0xFFFFFFFF; // Module index during inlining (for unqualified calls)
  static constexpr u32 MAX_INLINE_DEPTH = 64;
  static_assert(MAX_INLINE_DEPTH <= UINT8_MAX);
  // Largest right operand of `&&`/`||`, or pair of `?:` arms, evaluated
  // without a branch. A few comparisons of locals fit; anything bigger keeps
  // branching so the operand that isn't needed still skips the work.
  static constexpr u32 MAX_SPECULATED_OPERAND_NODES = 16;
    // Set before lowering: SELECT_TERNARIES and SPECULATE_LOGICAL_OPS.
    OptimizationSet optimizations = Optimizations::Default();
    // Set while lowering an @branch if (condition and body): && and || branch
    // on every operand (see LowerIfWithRest).
    bool shortCircuitAll = false;

  // Stack of currently-inlining function AST nodes, for direct /
  // indirect recursion detection. Packed NodeRefs are 32-bit, so a
  // small static stack (sized to MAX_INLINE_DEPTH) is enough.
  u32 inlineStackPacked[MAX_INLINE_DEPTH] = {0};
  u32 inlineStackDepth = 0;
  // Set on the first recursion-detection event. bwslc checks this
  // before attempting SPIR-V validation and cross-compilation.
  bool recursionDiagnosed = false;
  // Tracks lowering-stage diagnostics that should fail the compile even
  // when external SPIR-V validation tooling is unavailable.
  bool hadError = false;
  // Capacity failures leave no valid operands for further diagnostics.
  bool loweringStopped = false;
  void StopLoweringAt(NodeRef node, const char* message) {
    ReportErrorAt(node, message);
    loweringStopped = true;
  }
  bool suppressErrorOutput = false;
  std::vector<std::string> diagnostics;
  DiagnosticStream *diagnosticStream = nullptr;
  std::string diagnosticPassName;

  // Loop nesting depth - used to ensure selection merges don't coincide with
  // continue targets
  u32 loopDepth = 0;
  u32 callerLoopDepth = 0;
  struct SwitchArm {
    u16 exitFlag = IR::UnusedOperand;
    u32 exits = 0;
  };
  SwitchArm *currentSwitchArm = nullptr;

  // A callee cannot transfer control to a caller's loop or switch. Retain
  // physical loop depth for the structured merge and pointer analyses.
  struct InlineControlScope {
    IRLowering &owner;
    u32 savedCallerLoops;
    SwitchArm *savedArm;
    explicit InlineControlScope(IRLowering &lowering)
        : owner(lowering),
          savedCallerLoops(std::exchange(owner.callerLoopDepth, owner.loopExitStarts.count)),
          savedArm(std::exchange(owner.currentSwitchArm, nullptr)) {}
    ~InlineControlScope() {
      owner.callerLoopDepth = savedCallerLoops;
      owner.currentSwitchArm = savedArm;
    }
  };

  // Each loop owns the suffix starting at its marker. Popping an inner
  // loop patches just its exits and reuses their storage for later jumps.
  struct LoopExit {
    u32 instruction;
    bool isSkip;
  };
  PoolArray<u32> loopExitStarts;
  PoolArray<LoopExit> loopExits;

  // Current pipeline for attribute lookup
  NodeRef currentPipeline;

  // Current pass for pass-scoped function lookup
  NodeRef currentPass;
  const PassData *currentPassData = nullptr;

  // Current pass varying context for vertex-to-fragment data flow
  PassVaryingContext *currentPassVaryings = nullptr;
  // Slots overlap between stages. The implicit color has no declaration,
  // so its type is established by its first use in this stage.
  std::array<CoreType, 32> stageOutputTypes{};
  u32 readOutputMask = 0;

  // Source base for string extraction (used for varying names in GLES output)
  const char *sourceBase = nullptr;

  void ReportError(const char *message);
  void ReportErrorAt(NodeRef node, const char *message,
                     DiagnosticMessageId messageId = DiagnosticMessageId::LoweringError);
  // A warning at the source of `node`, in `file` (the compiled file when
  // null); compilation goes on.
  void ReportWarningAt(NodeRef node, const std::string &message, DiagnosticMessageId messageId,
                       const char *file = nullptr);
  DiagnosticSpan SourceSpan(NodeRef node);
  const char *DiagnosticStageName() const;
  std::string DiagnosticPassName() const;
  NamespaceKind AliasOwnerKind() const;
  u32 AliasOwnerModuleIndex() const;

  void Initialize(IRMemoryPool *memPool, const SymbolTableData *symTable,
                  AST *astData, const char *srcBase = nullptr);

  //==========================================================================
  // Top-level lowering entry points
  //==========================================================================

  IRProgram *LowerPipeline(NodeRef pipelineRef);

  void LowerPassConstants(const PassData &pass);
  void LowerGlobalArrayConstants(NodeRef stageBody, const PassData &pass);

  void LowerPass(NodeRef passRef);

  void LowerShaderStage(NodeRef stageRef);
  void LowerStageBody(NodeRef body, u32 first = 0);
  void InitializeReadOutputs(u32 first);
  void RecordWorkgroupSize();

  void LowerBlock(NodeRef blockRef);

  //==========================================================================
  // Statement lowering
  //==========================================================================

  void LowerStatement(NodeRef ref);

  // Lowers block.statements[first..]. With guardReturns (inside an inlined
  // call), the statements after one that may have returned are guarded.
  void LowerStatements(const BlockData &block, u32 first, bool guardReturns);

  // Lowers block.statements[first..] under one "not returned yet" guard
  // (inside an inlined call, after a statement that may have returned).
  void LowerStatementsWithExitGuard(const BlockData &block, u32 first,
                                    bool onReturn, bool onBreak);

  // Inside an inlined call, lowers `if (c) { ...; return; } rest` as
  // `if (c) { ...; return; } else { rest }`: one branch and no flag check.
  // Returns false, emitting nothing, when the if doesn't have that shape.
  bool LowerIfWithEarlyReturn(NodeRef ifRef, const BlockData &block,
                              u32 restFirst);

  bool HasTrailingReturn(NodeRef ref) const;

  // Turns the stores to the return flag into NOPs when nothing read it
  // (every return was folded into an if/else).
  void DropUnreadReturnFlag(u32 firstInstruction);

  void LowerBreak(NodeRef ref);

  void LowerSkip(NodeRef ref);


  void PushLoopContext();

  void PopLoopContext(u32 continueTarget, u32 breakTarget);

  void LowerForCStyle(NodeRef ref);

  void LowerForRange(NodeRef ref);

  void LowerForCollection(NodeRef ref);

  void LowerLoop(NodeRef ref);

  // Loop unrolling (LOOP_UNROLLING, bwsl_ir_lowering_unroll.inl). A for loop
  // is lowered as a loop, then, when its trip count is a compile-time
  // constant, rolled back to the checkpoint taken before it and lowered
  // again as one copy of its body per iteration.
  static constexpr u32 MAX_UNROLL_ITERATIONS = 32;
  static constexpr u32 MAX_UNROLLED_INSTRUCTIONS = 1024;  // Body instructions times iterations
  struct UnrollCheckpoint {
    u32 instruction;  // Where the loop's lowering starts
    u32 undefRegCount;
    u32 switchCount;
    u32 localArrayCount;
    u32 sharedVarCount;
    u32 inlineReturnCounter;
    u32 inlineReturnFlagReads;
    // Lowered expressions are reused by AST node, so every copy of the
    // body starts from what was lowered before the loop.
    ExpressionScope expressions;
  };
  // Instruction indices of a lowered loop: its condition runs in
  // [header, branch), the body in [bodyStart, continueTarget) and the
  // increment in [continueTarget, backEdge).
  struct LoopShape {
    u32 header;
    u32 branch;
    u32 bodyStart;
    u32 continueTarget;
    u32 backEdge;
    u16 iterator;  // A range loop's iterator register
  };
  UnrollCheckpoint BeginUnrollCandidate();
  // Whether the loop can be unrolled, and then its trip count, which may be
  // 0. iteratorValues, when given, gets the iterator's value in each
  // iteration.
  bool CountLoopIterations(const UnrollCheckpoint &checkpoint, const LoopShape &shape,
                           u32 *tripCount, std::vector<u32> *iteratorValues);
  void RollBackLoop(const UnrollCheckpoint &checkpoint);
  void UnrollForCStyle(NodeRef ref, const UnrollCheckpoint &checkpoint, const LoopShape &shape);
  void UnrollForRange(NodeRef ref, const UnrollCheckpoint &checkpoint, const LoopShape &shape,
                      CoreType iterType);

  // The pool owns old allocations. Keep indices rather than raw pointers
  // across recursive lowering, where nested declarations can grow a table.
  template <typename T>
  void GrowTable(T *&items, u32 used, u32 capacity) {
    static_assert(std::is_trivially_copyable_v<T>);
    auto *next = static_cast<T *>(pool->Allocate(sizeof(T) * capacity, 64));
    if (used) memcpy(next, items, sizeof(T) * used);
    memset(next + used, 0, sizeof(T) * (capacity - used));
    items = next;
  }

  void LowerSwitchArm(NodeRef body);
  void LowerSwitch(NodeRef ref);

  //==========================================================================
  // Expression lowering
  //==========================================================================

  struct LowerDepthGuard {
    u32 &d;
    LowerDepthGuard(u32 &d_) : d(d_) { ++d; }
    ~LowerDepthGuard() { --d; }
  };

  // Collection roots and resource handles share the operand encoding of
  // ordinary values. Keep their allowed uses explicit at the call site.
  enum class ExpressionUse { Value, Statement, Collection, Argument, ImageTarget };
  u16 LowerExpression(NodeRef ref, ExpressionUse use = ExpressionUse::Value);
  u16 LowerNonArrayExpression(NodeRef ref);
  bool IsArrayValue(u16 reg) const {
    return IR::LocalArrayIndex(&program, reg) < program.localArrayCount ||
           structArrayValueRegs.count(reg) != 0;
  }

  // ============= In-place struct variables =============
  // A struct local (a declared variable, a parameter copy or `self`) keeps
  // its value in memory, and field reads and writes go through an access
  // chain instead of rebuilding the whole struct value. A rebuilt value is a
  // whole-struct copy at every merge and loop header once SSA runs (#143).
  //
  // A place is the variable itself or a pointer to one of its fields or to an
  // element of an array field.
  struct LocalPlace {
    u16 reg = 0xFFFF;         // Root variable, or the pointer register
    bool isPointer = false;   // false: reg is the root variable
    CoreType type = CoreType::INVALID;  // Value type (element type of an array field)
    u32 structHash = 0;       // Struct type when type is CUSTOM
    u32 arrayLength = 0;      // > 0: an array field, which isn't loaded as a value
    u16 rootReg = 0xFFFF;
    u32 rootNameHash = 0;
    u32 fieldOwnerHash = 0;
    u32 fieldIndex = 0;
    bool inStorage = false;   // self is a storage buffer element or a field of one
  };
  bool IsInPlaceStructVariable(u16 reg) const;
  // Resolves `expr` to a place without emitting anything when !emit, or
  // emits the pointer chain when emit. Fails for anything else (swizzles,
  // resources, non-struct variables). Address-taking and method calls
  // also need the address of a struct array element or dereferenced struct.
  bool ResolveLocalPlace(NodeRef expr, bool emit, LocalPlace *out,
                         bool forAddress = false);
  bool ResolveLocalField(const LocalPlace &base, u32 memberHash, bool emit,
                         LocalPlace *out);
  bool ResolveLocalFieldAt(const LocalPlace &base, const IRProgram::StructTypeInfo &info,
                           u32 index, bool emit, LocalPlace *out);
  bool EmitLocalElementPointer(LocalPlace *place, u16 index);
  // Loads `expr` in place; returns 0xFFFF when it isn't a loadable place.
  u16 TryLoadLocalPlace(NodeRef expr);
  // Stores `valueReg` to `target` in place; returns false when `target`
  // isn't a place, so the caller lowers the store as before.
  bool TryStoreLocalPlace(NodeRef target, u16 valueReg);

  // A place inside a storage buffer element: a field, an array field's
  // element or a vector component of `resources.buffer[i]`. Stores go
  // through a STORAGE_INDEX/STORAGE_FIELD pointer chain, so they write only
  // that place: rebuilding the element would overwrite fields that other
  // invocations write at the same time.
  struct StoragePlace {
    u16 reg = 0xFFFF;         // Pointer register
    CoreType type = CoreType::INVALID;  // Value type (element type of an array field)
    u32 structHash = 0;       // Struct type when type is CUSTOM
    u32 arrayLength = 0;      // > 0: an array field
    // Through a multi-component swizzle, reg still points to the original
    // vector. Map each visible component to its actual component in storage.
    bool swizzled = false;
    u8 lanes[4] = {0, 1, 2, 3};
  };
  // Like ResolveLocalPlace, for places rooted in a storage buffer element.
  bool ResolveStoragePlace(NodeRef expr, bool emit, StoragePlace *out);
  // Stores to a place below a buffer element, and reports stores to
  // read-only resources. Returns false when `target` is neither, so the
  // caller lowers the store as before.
  bool TryStoreStoragePlace(NodeRef target, u16 valueReg);

  u16 LowerUnaryOp(NodeRef ref);
  u16 LowerAddressOf(const UnaryOpData &unop, bool *pointsAtCopy,
                     bool *pointsAtArray);

  // ============= Pointer arguments =============
  // Why a pointer can't be passed to a `Type^` parameter. Each of these
  // pointers targets a loaded or computed copy rather than the place that
  // was written, so the callee's writes would never reach it.
  enum class PointerProblem : u8 {
    NON_LOCAL,    // `^` of a resource, stage input or output, shared memory
                  // or a pipeline-scope value
    TEMPORARY,    // `^` of a vector component, matrix column, a value read
                  // through a pointer or another computed value
    WHOLE_ARRAY,  // `^` of a whole array, which `Type^` can't describe
  };
  // Keyed by register: the `^` result and pointer variables and parameters
  // copied from it.
  std::unordered_map<u16, PointerProblem> pointerProblems;
  // Conditional regions (branch arms, switch cases, loop bodies) around the
  // code being lowered, and the depth each variable was declared at. A store
  // to a pointer variable replaces what is known about its target only when
  // it runs whenever the declaration does; otherwise the old target stays
  // possible, and so does its problem.
  u32 controlDepth = 0;
  std::unordered_map<u16, u32> variableDepth;
  // Inside a loop, a pointer can hold a target from a later point in the
  // body, reached through the back edge. Pointer copies, stores and
  // arguments there are logged in lowering order, and checked when the
  // outermost loop ends: each loop's events are replayed until the states
  // at its start stop changing, so every use sees every target it can have.
  struct PendingPointerArgument {
    u16 source;
    NodeRef argument;
    u32 functionNameHash;
    u32 index;
  };
  struct PointerEvent {
    // CONTINUE: the loop's continue target, where a `for` increment starts;
    // the end of the body and every `skip` reach it.
    // BRANCH_BEGIN, ARM, BRANCH_END: an `if`, `switch`, pattern arm or
    // return guard, and the start of each of its arms. Each arm starts from
    // the state at BRANCH_BEGIN, and the arms that reach their end join at
    // BRANCH_END.
    enum Kind : u8 { COPY, STORE, ARGUMENT, SKIP, BREAK, CONTINUE, BRANCH_BEGIN, ARM,
                     BRANCH_END, LOOP_BEGIN, LOOP_END };
    Kind kind;
    bool mayBypass; // BRANCH_END: control can pass without running an arm
    u16 pointer;  // COPY: the destination
    u16 source;   // COPY
    u32 argument; // ARGUMENT: index into pointerEventArguments
    NodeRef target; // STORE: the `p^ = ...` target
  };
  // A branch being replayed: its entry state, and the arms joined so far.
  struct PointerBranch {
    u8 *entry;
    u8 *join;
    bool entryLive;
    bool joinLive;
    bool armOpen;
  };
  PoolArray<PointerBranch> pointerBranches;
  PoolArray<PointerEvent> pointerEvents;
  PoolArray<PendingPointerArgument> pointerEventArguments;
  PoolArray<u32> pointerLoopDepths; // controlDepth at the top of each loop's body
  // When the outermost loop ends: the problems each store and argument can
  // see, as masks, by event index.
  PoolArray<u8> pointerEventProblems;
  // What the outermost loop starts from: the problems then, and the first
  // register allocated in it. A `^` result made in the loop keeps its
  // problem in pointerProblems.
  struct PointerProblemEntry {
    u16 reg;
    PointerProblem problem;
  };
  PoolArray<PointerProblemEntry> pointerProblemsBeforeLoop;
  u16 pointerLoopFirstRegister = 0;
  // The replay gives each register the events mention a slot. A state is
  // one mask of 1 << PointerProblem per slot.
  PoolArray<u16> pointerSlots;          // By register: its slot, or 0xFFFF
  PoolArray<u16> pointerSlotRegisters;  // By slot: its register
  std::unordered_set<u32> reportedPointerArguments;  // Packed NodeRefs
  void BeginPointerLoop();
  void EndPointerLoop();
  u16 PointerSlot(u16 reg);
  u8 *NewPointerState(const u8 *from);  // A copy of `from`, or zeroed
  // Replays the loop whose body starts at pointerEvents[begin], from
  // `state`, and leaves the state after the loop in it. Marks the problems
  // each store and argument can see in pointerEventProblems. Returns the
  // index after the loop's LOOP_END.
  u32 ReplayPointerLoop(u32 begin, u8 *state);
  bool InPointerLoop() const { return !pointerLoopDepths.Empty(); }
  void LogPointerEvent(PointerEvent::Kind kind, bool mayBypass = false) {
    if (InPointerLoop())
      pointerEvents.Push(pool, {kind, mayBypass, 0, 0, 0, NodeRef::Null()});
  }
  bool IsFunctionLocalPlace(NodeRef expr);
  bool IsPointerValue(u16 reg) const;
  // IsPointerValue for a call argument: a texture or sampler handle shares
  // the register range, so only the argument expression can rule one out.
  bool IsPointerArgument(NodeRef argument, u16 reg) const;
  // A local declared without an initializer has no pointer register
  // metadata yet. Keep its target type until the first assignment.
  struct UnboundPointer {
    u16 reg;
    OverloadTypeMask type;
  };
  PoolArray<UnboundPointer> unboundPointers;
  void BindLocalPointer(NodeRef node, OverloadTypeMask expected, u16 reg,
                        u16 value, bool declaration);
  // `Type^ p = q` and pointer parameter copies, and `p = q`.
  void DeclarePointerVariable(u16 reg, u16 source);
  void AssignPointerVariable(u16 reg, u16 source);
  void ReportPointerArgumentProblem(NodeRef argument, u32 functionNameHash,
                                    u32 index, PointerProblem problem);
  // A store through a pointer to a copy would be lost; reported at `target`.
  bool CheckPointerWrite(NodeRef target, u16 pointer);
  void ReportPointerStoreProblem(NodeRef target, PointerProblem problem);
  // `^` expressions with a NON_LOCAL target, by result register. A pointer
  // variable given one would read and write a copy, so storing one in a
  // variable is reported at the `^`.
  struct NonLocalAddress {
    u16 reg;  // 0xFFFF once reported
    NodeRef node;
  };
  PoolArray<NonLocalAddress> nonLocalAddresses;
  void ReportNonLocalPointerVariable(u16 source);
  // An argument's overload mask; a pointer argument describes its pointee
  // and carries OVERLOAD_POINTER_MASK.
  OverloadTypeMask ArgumentOverloadMask(NodeRef argument, u16 reg);
  // Binds a `Type^` parameter of an inlined call to the caller's pointer.
  void BindPointerParameter(const FunctionCallData &call,
                            const FunctionDeclData &function, u32 index,
                            u16 arg);
  // Report type mismatches at the argument that failed overload resolution.
  bool ReportArgumentMismatch(const FunctionCallData &call,
                              const FunctionDeclData &function,
                              const OverloadTypeMask *argMasks, u32 argCount);
  // Intrinsics and constructors take values only.
  bool ReportInvalidBuiltinArgument(const FunctionCallData &call,
                                    const u16 *args, u32 argCount, bool allowArray = false);
  bool ReportStructMethodArgumentMismatch(const StructData *structData,
                                         const FunctionCallData &call,
                                         const OverloadTypeMask *argMasks,
                                         u32 argCount);

  u16 LowerIdentifier(NodeRef ref);

  void LowerVariableDecl(NodeRef ref, u32 bindingNameHash = 0,
                         const VariableData *bindingData = nullptr);
  u16 LowerModuleArrayConstant(const VariableData &data, u32 bindingNameHash);

  u16 EmitZeroStruct(u32 structTypeHash);

  // Emit a zero constant for a given type
  u16 EmitZeroConstant(CoreType type);

  // Look up or register a struct type in the IR program
  u32 LookupOrRegisterStructType(u32 typeNameHash);

  u32 AllocateStructType(u32 typeNameHash, u32 fieldCount);
  u32 RegisterStructType(u32 typeNameHash, const StructData &structData);

  u32 RegisterBuiltinStructType(const StdLib::BuiltinStructType &builtin);

  bool IsSumEnumTypeHash(u32 typeHash);

  StructData *LookupStructDataByHash(u32 typeHash);
  // The struct type `typeHash` is, or holds at any depth, with no fields;
  // 0 when there is none.
  u32 FindEmptyStruct(u32 typeHash, u32 depth = 0);
  // Buffer layout. Structs reachable from a uniform use std140 rules, and
  // so does any struct holding one, so a block never mixes the two; the
  // rest use std430, which is also WGSL's storage layout. Keyed by the
  // struct's own (unqualified) name hash.
  PoolArray<u32> std140Structs;  // Struct name hashes
  void ComputeStd140Structs();
  // Lays out the fields of program.structTypes[structIdx], whose types are
  // filled in: offsets, array strides, alignment and size.
  void LayoutStructType(u32 structIdx);
  // Size and alignment of one (non-array) value of `type` in a struct.
  void FieldLayout(CoreType type, u32 typeHash, bool std140, u32 *size, u32 *align);
  PoolArray<u32> reportedEmptyStructResources;  // Resource name hashes

  bool FindStructField(u32 structTypeHash, u32 fieldNameHash,
                       u32 *outFieldIndex, CoreType *outFieldType = nullptr,
                       u32 *outFieldTypeHash = nullptr);

  u32 ScalarComponentCount(CoreType type);

  void AppendEnumPayloadLayout(CoreType type, u32 typeHash,
                               CoreType *fieldTypes, u32 *fieldTypeHashes,
                               u32 &fieldCount, u32 maxFields);

  u32 GetEnumPayloadFieldCount(CoreType type, u32 typeHash);
  // The storage type of payload slot `slot` of an enum's struct.
  CoreType EnumPayloadSlotType(u32 enumStructHash, u32 slot);
  // A payload value of `type` starting at `slot`, converted to its storage:
  // float bits when its slots are shared with another type.
  u16 EnumPayloadToSlots(NodeRef node, u16 reg, CoreType type,
                         u32 enumStructHash, u32 slot);
  // Reads payload slot `slot` of `receiver` as a `type` scalar.
  u16 ReadEnumPayloadSlot(u16 receiver, u32 slot, CoreType type);
  // Struct and matrix payloads are flattened into scalar slots
  // (AppendEnumPayloadLayout). Appends `value`'s scalars in slot order;
  // reports at `node` and returns false for a struct with an array field,
  // which the layout can't hold.
  struct PayloadScalar {
    u16 reg;
    CoreType type;
  };
  bool FlattenEnumPayload(NodeRef node, u16 value, CoreType type, u32 typeHash,
                          PoolArray<PayloadScalar> &scalars);
  // Rebuilds a payload value of `type` from slots starting at `*slot`.
  u16 ReadEnumPayloadValue(u16 receiver, u32 *slot, CoreType type, u32 typeHash);

  // Register an enum sum type as a struct in the IR.
  // Layout: { int tag; <flattened payload fields for the widest variant> }.
  // Nested sum-type enums are represented as aggregate struct fields so method
  // dispatch on pattern-bound payloads keeps the nested enum's type identity.
  u32 RegisterEnumAsStructType(u32 enumNameHash, u32 enumIndex);

  // Infer resource type from naming conventions
  // This is used when type information isn't explicitly available
  CoreType InferResourceType(u32 nameHash);

  // std140 type sizes
  u32 GetTypeSize(CoreType type);

  // std140 alignment rules
  u32 GetTypeAlignment(CoreType type);

  void CaptureTargetIndices(NodeRef target);
  void LowerAssignment(NodeRef ref);
  void StoreLValue(NodeRef target, u16 valueReg,
                   InterpolationMode interpolation = InterpolationMode::Default,
                   InterpolationSampling sampling = InterpolationSampling::Center);

  void LowerIfStatement(NodeRef ref);
  // Lowers an if, with block.statements[restFirst..] appended to its then
  // branch (restInThen) or its else branch (rest null: a plain if).
  void LowerIfWithRest(NodeRef ref, const BlockData *rest, u32 restFirst,
                       bool restInThen);

  void LowerReturn(NodeRef ref);
  // Returns `valueNode`'s value: into the inline frame when inlining,
  // otherwise from the function.
  void StoreInlineReturn(NodeRef valueNode, u16 valueReg);
  void LowerReturnValue(NodeRef valueNode, u16 valueReg = 0xFFFF);
  // The trailing bare expression of a pattern arm's block, lowered as the
  // arm's return value.
  NodeRef implicitReturnStatement = NodeRef::Null();

  u16 LowerLiteral(NodeRef ref);

  u16 LowerBinaryOp(NodeRef ref);
  u16 LowerBinaryWithLeft(NodeRef ref, u16 left);
  u16 LowerMatrixBinaryOp(NodeRef ref, u16 dest, u16 left, u16 right);

  u16 LowerArrayAccess(NodeRef ref);
  u16 EmitIndexedLoad(u16 baseReg, u16 indexReg, NodeRef indexExpr);

  u16 LowerStoragePointerForAtomic(NodeRef ref);

  u16 LowerMemberAccess(NodeRef ref, ExpressionUse use);
  const EnumData *ResolveEnumQualifier(NodeRef object) const;

  u16 LowerFunctionCall(NodeRef ref, bool &integerCast);
  bool MayWriteLocals(NodeRef expr, u32 depth = 0) const;
  u32 LastEffectfulOperand(const ArenaArray<NodeRef> &operands) const;
  u16 CaptureOperand(u16 value);
  u16 CopyArgumentValue(u16 source);
  bool GetArrayValue(u16 reg, StructArrayValueInfo *out) const;
  const ArenaArray<u32> *ArrayDimensions(u16 reg) const;
  bool ArrayMatches(u16 source, const StructArrayValueInfo &array,
                    CoreType type, u32 structHash, u32 length,
                    const ArenaArray<u32> *dims = nullptr);
  bool CheckArrayArguments(const FunctionCallData &call, const FunctionDeclData &fn,
                           const u16 *args, u32 argCount);
  void StoreArrayValue(NodeRef target, u16 dest, u16 source,
                       const LocalPlace *field = nullptr);
  void CopyArrayElements(u16 source, const StructArrayValueInfo &array,
                         u16 copy, const LocalPlace *destinationField = nullptr);
  bool ConstructStructWithArrays(u16 dest, const IRProgram::StructTypeInfo &info,
                                 const u16 *args);
  void RegisterLocalArray(u16 reg, CoreType elementType, u32 structHash,
                          u32 length, u32 nameHash);
  void RecordParameterArrayDimensions(u16 paramReg, const FunctionDeclData &fn,
                                      u32 paramIndex);

  struct MethodReceiver {
    u16 reg = IR::UnusedOperand;
    bool isConst = false;
    bool inStorage = false;
  };
  MethodReceiver PrepareMethodReceiver(NodeRef object);
  u16 TryLowerStructMethodCall(NodeRef ref, const FunctionCallData &call,
                               MethodReceiver receiver, u16 *args, u32 argCount, u16 dest);

  // Try to inline a function call, returns the result register or 0xFFFF if
  // inlining failed
  u16 TryInlineFunction(NodeRef ref, const FunctionCallData &call, u16 *args, u32 argCount,
                        const EnumData *methodOwner = nullptr,
                        u16 receiverReg = IR::InvalidOperand);
  u16 InlineResolvedFunction(NodeRef ref, const FunctionCallData &call,
                             u16 *args, u32 argCount, NodeRef funcRef,
                             u32 foundModuleIndex, const CoreType *argHandleTypes,
                             const EnumData *methodOwner = nullptr,
                             u16 receiverReg = IR::InvalidOperand);
  // Calls inline into one another at most MAX_INLINE_DEPTH deep. Reports the
  // call that would go deeper, once, and returns an untyped placeholder.
  u16 ReportInlineDepthExceeded(NodeRef ref);
  bool inlineDepthDiagnosed = false;
  void LowerEnumPatternBody(NodeRef pattern, u16 receiver, const EnumData &enumData);

  // Get type name hash for a CoreType using TypeHashes constants
  static u32 GetCoreTypeNameHash(CoreType type);

  OverloadTypeMask ParameterMask(const FunctionDeclData &fn, u32 index,
                                 const OverloadTypeMask *arguments);
  NodeRef SpecializeFunction(NodeRef function, const OverloadTypeMask *arguments, NodeRef call);

  bool CheckTextureArguments(NodeRef ref, const FunctionCallData &call, u16 *args,
                             const StdLib::IntrinsicData &data, bool &explicitSampler);

  const ResourceData* FindResource(NodeRef expr) const;
  // Texture arrays ("textures: texture2D[4]") bind element i at slot
  // bindingIndex + i. A constant index lowers to that slot's texture; a
  // dynamic one, only allowed as a texture function's texture argument,
  // branches to one call per element.
  const ResourceData* FindTextureArrayResource(NodeRef expr) const;
  // Returns the texture or sampler type of an argument expression that
  // lowered to resource handle `reg` (a bound resource, a constant texture
  // array element, or a texture/sampler parameter), or INVALID otherwise.
  CoreType GetResourceHandleType(NodeRef expr, u16 reg) const;
  // Whether a texture call's argument is a separate sampler. A sampler
  // handle has the same operand code as a texture or uint constant, so
  // only the argument expression can say.
  bool IsSamplerArgument(NodeRef argument, u16 reg) const;
  struct TextureSelection {
    u16 index = IR::UnusedOperand;
    u32 count = 0;
  };
  u16 LowerTextureArrayElement(NodeRef ref, const ResourceData &textures,
                               TextureSelection *selection = nullptr);
  void EmitTextureCall(u16 dest, const FunctionCallData &call, const u16 *args,
                       bool explicitSampler, TextureSelection selection);

  //==========================================================================
  // Helper functions
  //==========================================================================

  u16 EnsureBoolCondition(u16 condReg, NodeRef expr = NodeRef::Null(),
                          u16 boolReg = IR::UnusedOperand);

  // True when `ref` can be evaluated unconditionally: no side effects, no
  // loads that a guard could be protecting (array indexing, dereference),
  // and small enough that skipping it never pays for a branch. `budget` is
  // the node count still allowed and is decremented as nodes are visited.
  bool IsSpeculatableExpression(NodeRef ref, u32* budget) const;
  bool IsNonzeroLiteral(NodeRef ref) const;
  bool CheckTernaryArms(NodeRef ref, u16 trueReg, u16 falseReg);
  u16 LowerTernaryBranches(NodeRef ref, u16 condReg, u16 trueReg, u16 falseReg);

  u16 CombineLoopCondition(u16 condReg);

  u16 AllocateRegister();
  // Cache an invalid value after diagnosing an expression. The unused
  // operand marker is also a cache miss and would cause repeated errors.
  u16 InvalidValue() {
    const u16 reg = AllocateRegister();
    SetRegisterType(reg, CoreType::INVALID);
    return reg;
  }

  u16 EmitConstantInt(u32 value);
  // Reports a constant index past a vector's components or a matrix's
  // columns. Returns false when it reported.
  bool CheckConstComponentIndex(u16 indexReg, NodeRef indexExpr,
                                CoreType containerType);
  u16 LowerIndexExpression(NodeRef index);
  bool LowerSubscript(const ArrayAccessData &access, u16 &base, u16 &index);
  bool LowerGridIndex(const ArrayAccessData &access, const ArenaArray<u32> &dims,
                      u32 dimension, u16 &index);
  bool CheckConstIndexInBounds(u16 indexReg, NodeRef indexExpr, u32 length);
  void CheckStorageIndex(u16 indexReg, NodeRef indexExpr);
  bool TryGetConstIndex(u16 indexReg, NodeRef indexExpr, s64* value);
  bool TryFoldArrayIndex(NodeRef ref, s64* value, bool* isUnsigned, u32 depth = 0);

  u16 EmitConstantUint(u32 value);

  u16 ConvertRegisterToType(u16 reg, CoreType targetType, u16 dest = IR::UnusedOperand);
  // Reports a value that can't be stored as `targetType` without an explicit
  // conversion. `targetStructHash` names the target struct when it is known.
  bool CheckStoreShape(NodeRef node, u16 valueReg, CoreType targetType,
                       u32 targetStructHash = 0);
  static std::string SourceTypeName(CoreType type);
  u16 TryConvertScalarConstant(u16 reg, CoreType targetType);
  u16 TryFoldScalarArithmetic(OpCode op, u16 left, u16 right);
  void RecordConstantVector(u16 reg);
  u16 SplatScalar(u16 scalar, CoreType vectorType);
  void TruncateVector(u16 dest, u16 value, CoreType vectorType);
  u16 NumberToBool(u16 dest, u16 value);
  u16 BoolToNumber(u16 dest, u16 value, CoreType numericType);
  void ResizeFloatVector(u16 dest, u16 value, CoreType vectorType);
  bool GetConstantVectorComponents(u16 reg, u16 components[4], u32 *width);
  u16 TryFoldVectorArithmetic(OpCode op, u16 left, u16 right);

  u16 GetOrAllocateVariable(u32 nameHash);

  // ==========================================================================
  // Output slot helpers for varying management
  // ==========================================================================

  // Check if an output name is a builtin (stage-aware).
  // - Position is a builtin output only in the vertex stage.
  // - Color/depth are builtin outputs only in fragment stage.
  bool IsBuiltinOutput(u32 nameHash);

  // Get the output slot for builtin outputs
  u32 GetBuiltinOutputSlot(u32 nameHash);

  CoreType GetBuiltinOutputType(u32 nameHash);

  const FragmentOutputDeclData *FindFragmentOutput(u32 nameHash) const;
  bool IsAllowedFragmentOutput(u32 nameHash) const;
  CoreType GetFragmentOutputType(u32 nameHash) const;

  void CheckVaryingGLName(u32 varyingIndex, NodeRef diagnosticNode);
  u32 ResolveOutputSlotForStore(u32 nameHash, CoreType valueType,
                                const char *nameStr,
                                InterpolationMode interpolation,
                                InterpolationSampling sampling,
                                NodeRef diagnosticNode = NodeRef::Null());

  u32 FindOutputSlot(u32 nameHash);
  CoreType PartialOutputType(u32 nameHash);

  u32 GetAttributeIndex(u32 nameHash);
  const DeclaredBounds *GetAttributeBounds(u32 nameHash);

  u32 GetInputSlotIndex(u32 nameHash);

  // Get the type of a fragment shader input (varying) from the pipeline
  // attributes
  CoreType GetInputTypeFromAttribute(u32 nameHash);

  // Check if an attribute is compressed and return appropriate type
  // Returns UINT for compressed attributes (raw packed data), otherwise INVALID
  CompressionFormat GetAttributeCompression(u32 attrIndex);

  CoreType GetRegisterType(u16 reg);

  void SetRegisterType(u16 reg, CoreType type);

  void AddUndefRegister(u16 reg, CoreType type);

  // Get the scalar component type of a vector type
  // FLOAT2/3/4 -> FLOAT, INT2/3/4 -> INT, UINT2/3/4 -> UINT
  // For non-vector types, returns the type itself
  CoreType GetScalarComponentType(CoreType type);

  // Infer the type of an expression from the AST without lowering it
  // Used for determining loop iterator types before the loop header
  CoreType InferExpressionType(NodeRef ref);

  // Check if an expression would yield an unsigned integer type

  // Get the number of components for a vector type (1 for scalars, 2-4 for
  // vectors)
  u32 GetVectorDimension(CoreType type);

  CoreType LookupCoreType(u32 typeHash) const;

  CoreType ResolveCoreTypeFromHash(u32 typeHash, u32 *outCustomHash = nullptr);

  OverloadTypeMask MakeOverloadMaskFromResolvedTypeHash(u32 typeHash);

  OpCode IntrinsicToOpcode(StdLib::Intrinsic intrinsic);
  // IRLowering is header-only: the .inl shards below contain member
  // definitions only. Keep lowering state, arena ownership, and parallel-array
  // storage in this struct rather than introducing separate owner objects.
};

} // namespace BWSL::IR

#include "bwsl_ir_lowering_core.inl"
#include "bwsl_ir_lowering_control.inl"
#include "bwsl_ir_lowering_types.inl"
#include "bwsl_ir_lowering_expr.inl"
#include "bwsl_ir_lowering_lvalues.inl"
#include "bwsl_ir_lowering_calls.inl"
#include "bwsl_ir_lowering_unroll.inl"
