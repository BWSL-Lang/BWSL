// Part of the header-only IRLowering implementation. Include via bwsl_ir_lowering.h only.
#pragma once
#include "bwsl_ir_lowering.h"

namespace BWSL::IR {

namespace {

inline std::string IdentifierNameForDiagnostic(const IdentifierData &ident,
                                               const char *sourceBase) {
  std::string name = ident.name.ToString();
  if (!name.empty()) {
    return name;
  }
  if (!ident.name.isHashOnly() && sourceBase != nullptr) {
    return std::string(ident.name.view(sourceBase));
  }
  return {};
}

} // namespace

// An array's register type describes one element. Reject the complete
// array before dispatching arithmetic, indexing and conditions by that type.
inline u16 IRLowering::LowerNonArrayExpression(NodeRef ref) {
  const u16 result = LowerExpression(ref);
  if (!IsArrayValue(result)) return result;
  ReportErrorAt(ref, "Error: expected a single value, got a whole array\n");
  return EmitConstantInt(0);
}

inline u16 IRLowering::LowerExpression(NodeRef ref, bool discardResult) {
    SourceNodeGuard sourceGuard(builder, ref);
  if (ref.IsNull())
    return 0;

  // Recursion guard. Nested function-call / binary-op / ternary AST can
  // cycle or reach extreme depth from pathological inputs, blowing the
  // thread stack inside LowerFunctionCall -> LowerExpression -> ...
  // MAX_LOWER_DEPTH well exceeds any reasonable shader nesting but is
  // far below the ~1MB thread stack (each frame ~200 bytes).
  static constexpr u32 MAX_LOWER_DEPTH = 1024;
  if (lowerDepth >= MAX_LOWER_DEPTH) {
    return 0;
  }
  LowerDepthGuard _guard(lowerDepth);

  {
    // Check if we already computed this (keyed by packed NodeRef)
    auto it = nodeRegisters.find(ref.packed);
    if (it != nodeRegisters.end()) {
      if (it->second != 0xFFFF) {
        return it->second;
      }
      nodeRegisters.erase(it);
    }
}

  u16 result = 0;

  switch (ref.Type()) {
  case ASTNodeType::LITERAL:
    result = LowerLiteral(ref);
    break;
  case ASTNodeType::IDENTIFIER:
    result = LowerIdentifier(ref);
    break;
  case ASTNodeType::BINARY_OP:
    result = LowerBinaryOp(ref);
    break;
  case ASTNodeType::UNARY_OP:
    result = LowerUnaryOp(ref);
    break;
  case ASTNodeType::TERNARY_EXPRESSION: {
    auto &tern = ast->GetTernaryExpression(ref);
    u16 condReg = LowerNonArrayExpression(tern.condition);
    if (mask(GetRegisterType(condReg)) & TypeMasks::SCALAR_TYPES) {
        condReg = EnsureBoolCondition(condReg);
        // Pure, cheap arms are both evaluated and picked with OpSelect (issue
        // #169), as `&&`/`||` operands are. A branch per ternary only adds
        // structured control flow that drivers don't always flatten.
        u32 budget = MAX_SPECULATED_OPERAND_NODES;
        if (!Optimizations::IsEnabled(optimizations, OptimizationId::SELECT_TERNARIES) ||
            !IsSpeculatableExpression(tern.trueExpr, &budget) ||
            !IsSpeculatableExpression(tern.falseExpr, &budget)) {
            return LowerTernaryBranches(ref, condReg, 0xFFFF, 0xFFFF);
        }
        u16 trueReg = LowerNonArrayExpression(tern.trueExpr);
        u16 falseReg = LowerNonArrayExpression(tern.falseExpr);
        CoreType type = GetRegisterType(trueReg);
        TypeMask selectable = TypeMasks::SCALAR_TYPES | TypeMasks::VECTOR_TYPES |
                              TypeMasks::BOOL_VECTORS;
        // Before SPIR-V 1.4, OpSelect takes only scalars and vectors (the
        // backend widens a scalar condition). Other values, and mismatched
        // arms, merge through a branch that no longer computes anything.
        if (type != GetRegisterType(falseReg) || !(mask(type) & selectable)) {
            return LowerTernaryBranches(ref, condReg, trueReg, falseReg);
        }
        u16 dest = AllocateRegister();
        // OP_SELECT operand order is (false, true, cond)
        builder.EmitInstruction(OP_SELECT, dest, falseReg, trueReg, condReg);
        SetRegisterType(dest, type);
        return dest;
    }
    const bool falseMayWrite = MayWriteLocals(tern.falseExpr);
    if (falseMayWrite || MayWriteLocals(tern.trueExpr)) condReg = CaptureOperand(condReg);
    u16 trueReg = LowerNonArrayExpression(tern.trueExpr);
    if (falseMayWrite) trueReg = CaptureOperand(trueReg);
    u16 falseReg = LowerNonArrayExpression(tern.falseExpr);
    CoreType resultType = GetRegisterType(trueReg);

    // Matrix-typed ternary: pre-SPIR-V 1.4 `OpSelect` requires scalar or
    // vector types, so decompose a `cond ? matA : matB` into per-column
    // OpSelects and rebuild via OP_MAT_CONSTRUCT. Matches the struct
    // ternary decomposition below.
    if ((mask(resultType) & TypeMasks::MATRIX_TYPES) != 0) {
      u32 cols = (resultType == CoreType::MAT4)   ? 4
               : (resultType == CoreType::MAT3)   ? 3
                                                  : 2;
      CoreType colType = (resultType == CoreType::MAT4) ? CoreType::FLOAT4
                       : (resultType == CoreType::MAT3) ? CoreType::FLOAT3
                                                        : CoreType::FLOAT2;
      u16 colDests[4] = {0, 0, 0, 0};
      for (u32 c = 0; c < cols; c++) {
        u16 cIdx = EmitConstantInt(static_cast<int>(c));
        u16 colT = AllocateRegister();
        u16 colF = AllocateRegister();
        SetRegisterType(colT, colType);
        SetRegisterType(colF, colType);
        builder.EmitInstruction(OP_ARRAY_LOAD, colT, trueReg, cIdx);
        builder.EmitInstruction(OP_ARRAY_LOAD, colF, falseReg, cIdx);

        u16 pick = AllocateRegister();
        SetRegisterType(pick, colType);
        // OP_SELECT operand order is (false, true, cond)
        builder.EmitInstruction(OP_SELECT, pick, colF, colT, condReg);
        colDests[c] = pick;
      }
      u16 dest = AllocateRegister();
      builder.EmitInstruction(OP_MAT_CONSTRUCT, dest, colDests[0],
                              colDests[1], colDests[2], colDests[3]);
      program.metadata[builder.currentInstruction - 1] = cols;
      SetRegisterType(dest, resultType);
      return dest;
    }

    // Struct-typed ternary can't use a single OpSelect pre-SPIR-V 1.4.
    // Decompose into per-field OpSelect + composite reconstruction.
    if (resultType == CoreType::CUSTOM && trueReg < MAX_REGISTERS &&
        falseReg < MAX_REGISTERS) {
      u32 structHash = program.registerStructTypes[trueReg];
      if (structHash == 0) structHash = program.registerStructTypes[falseReg];
      if (structHash != 0) {
        auto it = structTypeMap.find(structHash);
        if (it != structTypeMap.end()) {
          const IRProgram::StructTypeInfo &info = program.structTypes[it->second];
          // Start from one of the operands and insert selected fields in place.
          u16 current = trueReg;
          for (u16 i = 0; i < info.fieldCount; i++) {
            u16 tf = AllocateRegister();
            builder.EmitInstruction(OP_STRUCT_EXTRACT, tf, trueReg, i);
            program.metadata[builder.currentInstruction - 1] = structHash;
            CoreType fieldType = static_cast<CoreType>(
                program.structFieldTypes[info.fieldOffset + i]);
            SetRegisterType(tf, fieldType);

            u16 ff = AllocateRegister();
            builder.EmitInstruction(OP_STRUCT_EXTRACT, ff, falseReg, i);
            program.metadata[builder.currentInstruction - 1] = structHash;
            SetRegisterType(ff, fieldType);

            u16 pick = AllocateRegister();
            builder.EmitInstruction(OP_SELECT, pick, ff, tf, condReg);
            SetRegisterType(pick, fieldType);

            u16 next = AllocateRegister();
            builder.EmitInstruction(OP_STRUCT_INSERT, next, current, i, pick);
            program.metadata[builder.currentInstruction - 1] = structHash;
            SetRegisterType(next, CoreType::CUSTOM);
            program.registerStructTypes[next] = structHash;
            current = next;
          }
          return current;
        }
      }
    }

    // Diagnose pointer-typed ternaries. A naive OpSelect on pointers
    // produces `Type Id is 0` SPIR-V validation errors (Function-storage
    // pointer select requires VariablePointers and is backend-specific).
    // Print an actionable diagnostic; downstream SPIR-V validation will
    // then fail the compile with a non-zero exit so the error is not
    // silently swallowed.
    if (trueReg < MAX_REGISTERS && falseReg < MAX_REGISTERS) {
      u32 tInfo = program.registerStorageInfo[trueReg];
      u32 fInfo = program.registerStorageInfo[falseReg];
      if ((tInfo & IR::IRProgram::STORAGE_IS_PTR) ||
          (fInfo & IR::IRProgram::STORAGE_IS_PTR)) {
        ReportError(
            "Error: ternary expression with pointer operands is not "
            "supported; select the dereferenced value instead "
            "(e.g. `(c ? pa^ : pb^)`) or branch on the pointer with "
            "if/else.\n");
      }
    }

    u16 dest = AllocateRegister();
    // Note: OP_SELECT order is (false, true, cond)
    builder.EmitInstruction(OP_SELECT, dest, falseReg, trueReg, condReg);
    SetRegisterType(dest, resultType);
    return dest;
  }
  case ASTNodeType::FUNCTION_CALL:
    result = LowerFunctionCall(ref);
    if (!discardResult && GetRegisterType(result) == CoreType::VOID) {
      ReportErrorAt(ref, "Error: a void call cannot be used as a value\n");
      SetRegisterType(result, CoreType::INVALID);
    }
    break;
  case ASTNodeType::MEMBER_ACCESS:
    result = LowerMemberAccess(ref);
    break;
  case ASTNodeType::ARRAY_ACCESS:
    result = LowerArrayAccess(ref);
    break;
  case ASTNodeType::BLOCK: {
    // Block as expression - lower statements and capture return value as
    // result
    const BlockData &block = ast->GetBlock(ref);
    result = 0;
    for (u32 i = 0; i < block.statements.count; i++) {
      NodeRef stmt = block.statements[i];
      // Check for RETURN statement - capture its value instead of emitting
      // return
      if (stmt.Type() == ASTNodeType::RETURN) {
        const AssignmentData &ret = ast->GetAssignment(stmt);
        if (!ret.value.IsNull()) {
          result = LowerExpression(ret.value);
        }
        // Don't emit the actual return, just capture the value
        break; // Return terminates the block
      }
      // Last statement might be an expression whose value is the block result
      else if (i == block.statements.count - 1) {
        // Try to lower as expression first
        switch (stmt.Type()) {
        case ASTNodeType::LITERAL:
        case ASTNodeType::IDENTIFIER:
        case ASTNodeType::BINARY_OP:
        case ASTNodeType::UNARY_OP:
        case ASTNodeType::FUNCTION_CALL:
        case ASTNodeType::MEMBER_ACCESS:
        case ASTNodeType::ARRAY_ACCESS:
          result = LowerExpression(stmt);
          break;
        default:
          // Lower as statement, result is 0
          LowerStatement(stmt);
          break;
        }
      } else {
        // Lower as statement
        LowerStatement(stmt);
      }
    }
    break;
  }
  default:
    result = AllocateRegister();
    break;
  }

  if (result != 0xFFFF) {
    nodeRegisters[ref.packed] = result;
  }
  return result;
}

// Whether `^expr` points into this invocation's function-local memory: a
// local variable, a parameter copy or `self`, or a field or element of one,
// possibly reached through a pointer that is itself local. Resources, stage
// inputs and outputs, shared memory and pipeline-scope values are not.
inline bool IRLowering::IsFunctionLocalPlace(NodeRef expr) {
  while (true) {
    switch (expr.Type()) {
    case ASTNodeType::MEMBER_ACCESS: {
      const MemberAccessData &access = ast->GetMemberAccess(expr);
      if (access.isModuleQualified) return false;
      expr = access.object;
      continue;
    }
    case ASTNodeType::ARRAY_ACCESS:
      expr = ast->GetArrayAccess(expr).array;
      continue;
    case ASTNodeType::UNARY_OP: {
      const UnaryOpData &unop = ast->GetUnaryOp(expr);
      if (unop.op != UnaryOpType::DEREFERENCE ||
          unop.operand.Type() != ASTNodeType::IDENTIFIER) {
        return false;
      }
      auto pointer = variableRegisters.find(
          ast->GetIdentifier(unop.operand).name.nameHash);
      return pointer != variableRegisters.end() &&
             IsPointerValue(pointer->second) &&
             pointerProblems.count(pointer->second) == 0;
    }
    case ASTNodeType::IDENTIFIER: {
      const IdentifierData &ident = ast->GetIdentifier(expr);
      if (ident.identifierKind == SpecialIdentifier::SELF) return true;
      if (ident.identifierKind != SpecialIdentifier::NONE) return false;
      auto var = variableRegisters.find(ident.name.nameHash);
      if (var == variableRegisters.end()) {
        // A receiver field named without `self.` inside a struct method.
        u32 fieldIndex = 0, fieldTypeHash = 0;
        CoreType fieldType = CoreType::INVALID;
        return currentStructMethodTypeHash != 0 &&
               FindStructField(currentStructMethodTypeHash, ident.name.nameHash,
                               &fieldIndex, &fieldType, &fieldTypeHash);
      }
      u16 reg = var->second;
      if (!IR::IsRegister(reg) || reg >= program.registerCount ||
          GetResourceHandleType(expr, reg) != CoreType::INVALID) {
        return false;
      }
      u32 storage = program.registerStorageInfo[reg];
      if (storage & (IRProgram::STORAGE_IS_SHARED |
                     IRProgram::STORAGE_IS_UNIFORM_ARRAY)) {
        return false;
      }
      // Declarations and parameter copies are named after their variable;
      // attribute loads and pipeline-scope values are not.
      return (storage & IRProgram::STORAGE_IS_LOCAL_ARRAY) ||
             program.registerNameHashes[reg] != 0;
    }
    default:
      return false;
    }
  }
}

// A pointer value made by `^`, as opposed to a storage buffer, shared or
// local array register that also carries STORAGE_IS_PTR. Only `^` records a
// pointee type in bits 8-15. Storage info past the allocated registers is
// uninitialized.
inline bool IRLowering::IsPointerValue(u16 reg) const {
  if (!IR::IsRegister(reg) || reg >= program.registerCount) return false;
  u32 storage = program.registerStorageInfo[reg];
  constexpr u32 notPointer = IRProgram::STORAGE_IS_SHARED |
                             IRProgram::STORAGE_IS_LOCAL_ARRAY |
                             IRProgram::STORAGE_IS_UNIFORM_ARRAY;
  return (storage & IRProgram::STORAGE_IS_PTR) && !(storage & notPointer) &&
         ((storage >> 8) & 0xFF) != 0;
}

inline bool IRLowering::IsPointerArgument(NodeRef argument, u16 reg) const {
  return GetResourceHandleType(argument, reg) == CoreType::INVALID &&
         IsPointerValue(reg);
}

// Unlike a scalar assignment, rebinding a pointer cannot convert the
// target. Use the same pointee identity as pointer parameters, including
// the canonical type hash for a struct.
inline void IRLowering::BindLocalPointer(NodeRef node, OverloadTypeMask expected,
                                         u16 reg, u16 value, bool declaration) {
  if (hadError) return;
  if (!IsPointerValue(value)) {
    ReportErrorAt(node, "Error: a pointer variable requires a pointer value, such as `^local`\n");
    return;
  }
  if (!expected) {
    ReportErrorAt(node, "Error: cannot assign a pointer to a value variable. Dereference it with `ptr^`\n");
    return;
  }
  const OverloadTypeMask actual = ArgumentOverloadMask(NodeRef::Null(), value);
  if (!OverloadMaskMatches(expected, actual)) {
    auto name = [](OverloadTypeMask type) {
      if (type & OVERLOAD_CUSTOM_MASK) return ReverseLookup::GetString(static_cast<u32>(type));
      return SourceTypeName(static_cast<CoreType>(std::countr_zero(type & ~OVERLOAD_POINTER_MASK)));
    };
    const std::string message = "Error: pointer must point to " + name(expected) +
                                ", but the assigned pointer points to " + name(actual) + "\n";
    ReportErrorAt(node, message.c_str());
    return;
  }
  builder.EmitInstruction(OP_STORE_REG, reg, value);
  program.registerStorageInfo[reg] = program.registerStorageInfo[value];
  program.registerStructTypes[reg] = program.registerStructTypes[value];
  ReportNonLocalPointerVariable(value);
  if (declaration)
    DeclarePointerVariable(reg, value);
  else
    AssignPointerVariable(reg, value);
  initializedVariables.insert(program.registerNameHashes[reg]);
}

inline void IRLowering::DeclarePointerVariable(u16 reg, u16 source) {
  variableDepth[reg] = controlDepth;
  if (InPointerLoop()) {
    pointerEvents.Push(pool, {PointerEvent::COPY, false, reg, source, 0, NodeRef::Null()});
  }
  auto problem = pointerProblems.find(source);
  if (problem != pointerProblems.end()) {
    pointerProblems[reg] = problem->second;
  } else {
    pointerProblems.erase(reg);
  }
}

inline void IRLowering::AssignPointerVariable(u16 reg, u16 source) {
  if (InPointerLoop()) {
    pointerEvents.Push(pool, {PointerEvent::COPY, false, reg, source, 0, NodeRef::Null()});
  }
  auto problem = pointerProblems.find(source);
  if (problem != pointerProblems.end()) {
    pointerProblems[reg] = problem->second;
    return;
  }
  auto depth = variableDepth.find(reg);
  if (depth != variableDepth.end() && depth->second == controlDepth) {
    pointerProblems.erase(reg);
  }
}

inline void IRLowering::BeginPointerLoop() {
  controlDepth++;
  if (!InPointerLoop()) {
    pointerEvents.Clear();
    pointerEventArguments.Clear();
    pointerProblemsBeforeLoop.Clear();
    for (const auto &[reg, problem] : pointerProblems)
      pointerProblemsBeforeLoop.Push(pool, {reg, problem});
    pointerLoopFirstRegister = static_cast<u16>(program.registerCount);
  }
  pointerLoopDepths.Push(pool, controlDepth);
  pointerEvents.Push(pool, {PointerEvent::LOOP_BEGIN, false, 0, 0, 0, NodeRef::Null()});
}

inline u16 IRLowering::PointerSlot(u16 reg) {
  if (reg >= pointerSlots.count) {
    u32 size = std::max<u32>(program.registerCount, pointerSlots.count * 2);
    if (size <= reg) size = reg + 1u;
    u16 *grown = static_cast<u16 *>(pool->Allocate(size * sizeof(u16), alignof(u16)));
    if (pointerSlots.count) memcpy(grown, pointerSlots.data, pointerSlots.count * sizeof(u16));
    memset(grown + pointerSlots.count, 0xFF, (size - pointerSlots.count) * sizeof(u16));
    pointerSlots.data = grown;
    pointerSlots.count = pointerSlots.capacity = size;
  }
  if (pointerSlots[reg] == 0xFFFF) {
    pointerSlots[reg] = static_cast<u16>(pointerSlotRegisters.count);
    pointerSlotRegisters.Push(pool, reg);
  }
  return pointerSlots[reg];
}

inline u8 *IRLowering::NewPointerState(const u8 *from) {
  u32 slots = pointerSlotRegisters.count;
  u8 *state = static_cast<u8 *>(pool->Allocate(slots ? slots : 1, 1));
  if (from) memcpy(state, from, slots);
  else memset(state, 0, slots);
  return state;
}

inline u32 IRLowering::ReplayPointerLoop(u32 begin, u8 *state) {
  u32 slots = pointerSlotRegisters.count;
  auto merge = [&](u8 *into, const u8 *from) {
    bool changed = false;
    for (u32 slot = 0; slot < slots; slot++) {
      changed |= (into[slot] | from[slot]) != into[slot];
      into[slot] |= from[slot];
    }
    return changed;
  };
  // `entry` holds what a pointer can hold at the top of the body: before
  // the loop, or after an iteration. `skips` and `exits` collect the states
  // at `skip` and `break`. The skips join the end of the body at the
  // continue target and run the `for` increment with it. A path that ended
  // in `skip` or `break` isn't live, and its events are passed over.
  u8 *entry = NewPointerState(state);
  u8 *exits = NewPointerState(nullptr);
  u8 *current = NewPointerState(nullptr);
  u8 *skips = NewPointerState(nullptr);
  u8 *backEdge = NewPointerState(nullptr);
  bool exited = false;
  u32 end = begin;
  for (bool changed = true; changed;) {
    memcpy(current, entry, slots);
    memset(skips, 0, slots);
    memset(backEdge, 0, slots);
    bool live = true, skipped = false;
    u32 i = begin;
    while (pointerEvents[i].kind != PointerEvent::LOOP_END) {
      const PointerEvent &event = pointerEvents[i];
      switch (event.kind) {
      case PointerEvent::COPY:
        if (live) current[pointerSlots[event.pointer]] = current[pointerSlots[event.source]];
        break;
      case PointerEvent::STORE:
      case PointerEvent::ARGUMENT:
        if (live) pointerEventProblems[i] |= current[pointerSlots[event.pointer]];
        break;
      case PointerEvent::SKIP:
        if (live) merge(skips, current), skipped = true;
        live = false;
        break;
      case PointerEvent::BREAK:
        if (live) merge(exits, current), exited = true;
        live = false;
        break;
      case PointerEvent::CONTINUE:
        if (skipped) {
          if (live) merge(current, skips);
          else memcpy(current, skips, slots);
          live = true;
        }
        memset(skips, 0, slots);
        skipped = false;
        break;
      case PointerEvent::BRANCH_BEGIN:
        pointerBranches.Push(pool, {NewPointerState(current), NewPointerState(nullptr),
                                    live, false, false});
        break;
      case PointerEvent::ARM: {
        PointerBranch &branch = pointerBranches.Back();
        if (branch.armOpen && live) merge(branch.join, current), branch.joinLive = true;
        branch.armOpen = true;
        memcpy(current, branch.entry, slots);
        live = branch.entryLive;
        break;
      }
      case PointerEvent::BRANCH_END: {
        PointerBranch &branch = pointerBranches.Back();
        if (branch.armOpen && live) merge(branch.join, current), branch.joinLive = true;
        if (event.mayBypass && branch.entryLive)
          merge(branch.join, branch.entry), branch.joinLive = true;
        memcpy(current, branch.join, slots);
        live = branch.joinLive;
        pointerBranches.Pop();
        break;
      }
      case PointerEvent::LOOP_BEGIN:
        if (live) {
          i = ReplayPointerLoop(i + 1, current);
          continue;
        }
        for (u32 nesting = 1; nesting > 0;) {
          i++;
          if (pointerEvents[i].kind == PointerEvent::LOOP_BEGIN) nesting++;
          if (pointerEvents[i].kind == PointerEvent::LOOP_END) nesting--;
        }
        break;
      case PointerEvent::LOOP_END:
        break;
      }
      i++;
    }
    end = i + 1;
    if (live) merge(backEdge, current);
    if (skipped) merge(backEdge, skips);  // A loop without a continue target event
    changed = merge(entry, backEdge);
  }
  // The loop may run no iterations, stop at its condition or break.
  if (exited) merge(entry, exits);
  memcpy(state, entry, slots);
  return end;
}

inline void IRLowering::EndPointerLoop() {
  pointerEvents.Push(pool, {PointerEvent::LOOP_END, false, 0, 0, 0, NodeRef::Null()});
  pointerLoopDepths.Pop();
  controlDepth--;
  if (InPointerLoop()) return;
  auto firstProblem = [](u8 mask) {
    u32 first = 0;
    while (!(mask & (1u << first))) first++;
    return static_cast<PointerProblem>(first);
  };
  // A slot for each pointer the events mention, starting from what it held
  // before the loop, or for a `^` made in it, its own problem.
  for (u32 i = 0; i < pointerEvents.count; i++) {
    const PointerEvent &event = pointerEvents[i];
    if (event.kind == PointerEvent::COPY) PointerSlot(event.source);
    if (event.kind == PointerEvent::COPY || event.kind == PointerEvent::STORE ||
        event.kind == PointerEvent::ARGUMENT)
      PointerSlot(event.pointer);
  }
  // A pointer variable declared in the loop has no target before its
  // declaration; its lowering-time problem may come from a stale one.
  u8 *declaredInLoop = NewPointerState(nullptr);
  for (u32 i = 0; i < pointerEvents.count; i++) {
    const PointerEvent &event = pointerEvents[i];
    if (event.kind == PointerEvent::COPY && event.pointer >= pointerLoopFirstRegister)
      declaredInLoop[pointerSlots[event.pointer]] = 1;
  }
  u8 *state = NewPointerState(nullptr);
  for (u32 slot = 0; slot < pointerSlotRegisters.count; slot++) {
    u16 reg = pointerSlotRegisters[slot];
    if (declaredInLoop[slot]) continue;
    if (reg < pointerLoopFirstRegister) {
      for (u32 j = 0; j < pointerProblemsBeforeLoop.count; j++)
        if (pointerProblemsBeforeLoop[j].reg == reg)
          state[slot] = static_cast<u8>(1u << static_cast<u32>(pointerProblemsBeforeLoop[j].problem));
    } else if (auto problem = pointerProblems.find(reg); problem != pointerProblems.end()) {
      state[slot] = static_cast<u8>(1u << static_cast<u32>(problem->second));
    }
  }
  pointerEventProblems.Zeroed(pool, pointerEvents.count);
  ReplayPointerLoop(1, state);
  for (u32 i = 0; i < pointerEvents.count; i++) {
    if (!pointerEventProblems[i]) continue;
    PointerProblem problem = firstProblem(pointerEventProblems[i]);
    const PointerEvent &event = pointerEvents[i];
    if (event.kind == PointerEvent::STORE) {
      ReportPointerStoreProblem(event.target, problem);
    } else if (event.kind == PointerEvent::ARGUMENT) {
      const PendingPointerArgument &pending = pointerEventArguments[event.argument];
      ReportPointerArgumentProblem(pending.argument, pending.functionNameHash,
                                   pending.index, problem);
    }
  }
  // What each pointer can hold after the loop.
  for (u32 slot = 0; slot < pointerSlotRegisters.count; slot++) {
    u16 reg = pointerSlotRegisters[slot];
    if (state[slot] == 0) pointerProblems.erase(reg);
    else pointerProblems[reg] = firstProblem(state[slot]);
    pointerSlots[reg] = 0xFFFF;
  }
  pointerSlotRegisters.Clear();
  pointerEvents.Clear();
  pointerEventArguments.Clear();
}

inline u16 IRLowering::LowerUnaryOp(NodeRef ref) {
  const UnaryOpData &unop = ast->GetUnaryOp(ref);
  if (unop.op == UnaryOpType::ADDRESS_OF) {
    // `^p^` is `p` itself, along with what is known about its target.
    if (unop.operand.Type() == ASTNodeType::UNARY_OP &&
        ast->GetUnaryOp(unop.operand).op == UnaryOpType::DEREFERENCE) {
      u16 pointer = LowerExpression(ast->GetUnaryOp(unop.operand).operand);
      if (IsPointerValue(pointer)) return pointer;
    }
    bool isLocal = IsFunctionLocalPlace(unop.operand);
    bool pointsAtCopy = false, pointsAtArray = false;
    u16 pointer = LowerAddressOf(unop, &pointsAtCopy, &pointsAtArray);
    if (IR::IsRegister(pointer)) {
      if (!isLocal) {
        pointerProblems[pointer] = PointerProblem::NON_LOCAL;
        nonLocalAddresses.Push(pool, {pointer, ref});
      } else if (pointsAtArray) {
        pointerProblems[pointer] = PointerProblem::WHOLE_ARRAY;
      } else if (pointsAtCopy) {
        pointerProblems[pointer] = PointerProblem::TEMPORARY;
      }
    }
    return pointer;
  }

  u16 operand = unop.op == UnaryOpType::DEREFERENCE
                    ? LowerExpression(unop.operand) : LowerNonArrayExpression(unop.operand);
  u16 dest = AllocateRegister();

  OpCode op = OP_NOP;
  switch (unop.op) {
  case UnaryOpType::NEGATE: {
    CoreType type = GetRegisterType(operand);
    if (operand != 0xFFFF && IR::IsConstant(operand)) {
      if (type == CoreType::FLOAT)
        return builder.EmitConstant(-program.floatConstants[IR::FloatConstantIndex(operand)]);
      if (type == CoreType::UINT)
        return EmitConstantUint(0u - program.uintConstants[IR::UintConstantIndex(operand)]);
      if (type == CoreType::INT) {
        s64 value = static_cast<s32>(program.intConstants[IR::IntConstantIndex(operand)]);
        if (value != INT32_MIN) return EmitConstantInt(static_cast<u32>(-value));
      }
    }
    TypeMask tmask = mask(type);
    // Matrix types are float-valued but not in FLOAT_TYPES, so test them
    // explicitly to avoid falling into the integer path (which emits
    // OpSNegate on a float matrix and fails SPIR-V validation).
    bool isFloatLike = (tmask & TypeMasks::FLOAT_TYPES) ||
                       (tmask & TypeMasks::MATRIX_TYPES);
    op = isFloatLike ? OP_FNEG : OP_INEG;
    builder.EmitInstruction(op, dest, operand);
    SetRegisterType(dest, type); // Result has same type as operand
    return dest;
  }
  case UnaryOpType::NOT: {
    op = OP_NOT;
    CoreType type = GetRegisterType(operand);
    // Preserve bvec width — `!bvec3` must emit `OpLogicalNot %bvec3`, not
    // `%bool`. Scalar bools stay scalar.
    CoreType resultType = (type == CoreType::BOOL2 ||
                           type == CoreType::BOOL3 ||
                           type == CoreType::BOOL4)
                              ? type
                              : CoreType::BOOL;
    if (resultType == CoreType::BOOL) operand = EnsureBoolCondition(operand);
    builder.EmitInstruction(op, dest, operand);
    SetRegisterType(dest, resultType);
    return dest;
  }
  case UnaryOpType::BITWISE_NOT: {
    CoreType type = GetRegisterType(operand);
    if (!(mask(type) & (TypeMasks::INT_TYPES | TypeMasks::UINT_TYPES))) {
      ReportError("Bitwise operators require integer operands\n");
      return 0xFFFF;
    }
    op = OP_NOT;
    builder.EmitInstruction(op, dest, operand);
    SetRegisterType(dest, type); // Bitwise NOT preserves type
    return dest;
  }
  case UnaryOpType::PRE_INCREMENT: {
    // ++x: Add 1 to operand, store back, return new value
    CoreType type = GetRegisterType(operand);
    bool isFloat = (mask(type) & TypeMasks::FLOAT_TYPES) != 0;
    u16 one = isFloat ? builder.EmitConstant(1.0f) :
              type == CoreType::UINT ? EmitConstantUint(1) : EmitConstantInt(1);
    op = isFloat ? OP_FADD : OP_IADD;
    builder.EmitInstruction(op, dest, operand, one);
    SetRegisterType(dest, type);
    // Store back to the operand location (assuming it's a variable)
    StoreLValue(unop.operand, dest);
    return dest;
  }
  case UnaryOpType::PRE_DECREMENT: {
    // --x: Subtract 1 from operand, store back, return new value
    CoreType type = GetRegisterType(operand);
    bool isFloat = (mask(type) & TypeMasks::FLOAT_TYPES) != 0;
    u16 one = isFloat ? builder.EmitConstant(1.0f) :
              type == CoreType::UINT ? EmitConstantUint(1) : EmitConstantInt(1);
    op = isFloat ? OP_FSUB : OP_ISUB;
    builder.EmitInstruction(op, dest, operand, one);
    SetRegisterType(dest, type);
    StoreLValue(unop.operand, dest);
    return dest;
  }
  case UnaryOpType::POST_INCREMENT: {
    // x++: Save old value, add 1 to operand, store back, return old value
    CoreType type = GetRegisterType(operand);
    builder.EmitInstruction(OP_STORE_REG, dest, operand); // dest = old value
    SetRegisterType(dest, type);
    bool isFloat = (mask(type) & TypeMasks::FLOAT_TYPES) != 0;
    u16 one = isFloat ? builder.EmitConstant(1.0f) :
              type == CoreType::UINT ? EmitConstantUint(1) : EmitConstantInt(1);
    u16 newVal = AllocateRegister();
    op = isFloat ? OP_FADD : OP_IADD;
    builder.EmitInstruction(op, newVal, operand, one);
    SetRegisterType(newVal, type);
    StoreLValue(unop.operand, newVal);
    return dest; // Return old value
  }
  case UnaryOpType::POST_DECREMENT: {
    // x--: Save old value, subtract 1 from operand, store back, return old
    // value
    CoreType type = GetRegisterType(operand);
    builder.EmitInstruction(OP_STORE_REG, dest, operand); // dest = old value
    SetRegisterType(dest, type);
    bool isFloat = (mask(type) & TypeMasks::FLOAT_TYPES) != 0;
    u16 one = isFloat ? builder.EmitConstant(1.0f) :
              type == CoreType::UINT ? EmitConstantUint(1) : EmitConstantInt(1);
    u16 newVal = AllocateRegister();
    op = isFloat ? OP_FSUB : OP_ISUB;
    builder.EmitInstruction(op, newVal, operand, one);
    SetRegisterType(newVal, type);
    StoreLValue(unop.operand, newVal);
    return dest; // Return old value
  }
  case UnaryOpType::ADDRESS_OF:
    break; // Lowered by LowerAddressOf.
  case UnaryOpType::DEREFERENCE: {
    // Constants have no register metadata, and the storage backing an
    // array or a buffer isn't a dereferenceable source-language pointer.
    if (!IsPointerArgument(unop.operand, operand)) {
      // Operand isn't a pointer. This is a common parser-ambiguity
      // symptom: `a ^ -1` parses as `(a^) - 1` where `a` is a scalar
      // int, and the silent codegen used to emit OpLoad on a non-
      // pointer (rejected by SPIR-V validation, confusing error).
      // Explicit compile error: user should parenthesize the intended
      // operator — `a ^ (-1)` for XOR, `(ptr^) - n` for deref.
      ReportErrorAt(ref, "Error: dereference (`^` postfix) applied to a "
                  "non-pointer value. If you meant binary XOR with a "
                  "negative / unary-prefixed operand (e.g. `a ^ -1`), "
                  "wrap the right side in parentheses: `a ^ (-1)`.\n");
      SetRegisterType(dest, CoreType::INT);
      return dest;
    }
    u32 storageInfo = program.registerStorageInfo[operand];
    CoreType pointeeType = static_cast<CoreType>((storageInfo >> 8) & 0xFF);
    builder.EmitInstruction(OP_LOCAL_LOAD, dest, operand);
    SetRegisterType(dest, pointeeType);
    // Propagate the struct type hash to the loaded value so member access
    // on `p^.field` can find the struct layout.
    if (program.registerStructTypes[operand] != 0) {
      program.registerStructTypes[dest] = program.registerStructTypes[operand];
    }
    return dest;
  }
  }

  // Fallthrough for unhandled cases (shouldn't happen)
  builder.EmitInstruction(op, dest, operand);
  return dest;
}

inline u16 IRLowering::LowerAddressOf(const UnaryOpData &unop,
                                      bool *pointsAtCopy,
                                      bool *pointsAtArray) {
  // Special case: address-of a struct-field member access (`^v.pos`).
  // Must fire before the generic LowerExpression path; otherwise
  // LowerMemberAccess emits OP_STRUCT_EXTRACT and we'd be pointing at a
  // by-value copy instead of the field's memory slot.
  if (unop.operand.Type() == ASTNodeType::MEMBER_ACCESS) {
    u16 fieldPtr = TryLowerLocalFieldAddressOf(unop.operand);
    if (fieldPtr != 0) return fieldPtr;
  }

  if (unop.operand.Type() == ASTNodeType::ARRAY_ACCESS) {
    const ArrayAccessData &access = ast->GetArrayAccess(unop.operand);
    u16 array = LowerExpression(access.array);
    if (array < MAX_REGISTERS &&
        (program.registerStorageInfo[array] & IRProgram::STORAGE_IS_LOCAL_ARRAY)) {
      u16 index = LowerNonArrayExpression(access.index);
      if (!CheckConstArrayIndexBounds(array, index, access.index)) return 0xFFFF;
      u16 pointer = AllocateRegister();
      CoreType elementType = GetRegisterType(array);
      SetRegisterType(pointer, elementType);
      program.registerStructTypes[pointer] = program.registerStructTypes[array];
      program.registerStorageInfo[pointer] = IRProgram::STORAGE_IS_PTR |
          IRProgram::STORAGE_IS_FIELD_PTR | (static_cast<u32>(elementType) << 8);
      builder.EmitInstruction(OP_STORAGE_INDEX, pointer, array, index);
      return pointer;
    }
  }

  // A field or element reached through an in-place struct variable,
  // including `self` fields and elements of array fields (`^s.values[i]`).
  if (unop.operand.Type() == ASTNodeType::MEMBER_ACCESS ||
      unop.operand.Type() == ASTNodeType::ARRAY_ACCESS ||
      unop.operand.Type() == ASTNodeType::IDENTIFIER) {
    LocalPlace place;
    if (ResolveLocalPlace(unop.operand, false, &place) && place.isPointer &&
        place.arrayLength == 0 && ResolveLocalPlace(unop.operand, true, &place)) {
      return place.reg;
    }
  }

  // ^x: Get pointer to variable. Rejects constants and anything else that
  // isn't a register: registerStorageInfo has only MAX_REGISTERS entries,
  // and indexing with a constant-encoded operand reads/writes far OOB.
  u16 operand = LowerExpression(unop.operand);
  u16 dest = AllocateRegister();
  if (!IR::IsRegister(operand) || !IR::IsRegister(dest)) {
    builder.EmitInstruction(OP_LOCAL_VAR_PTR, dest, operand);
    SetRegisterType(dest, CoreType::CUSTOM);
    *pointsAtCopy = true;
    return dest;
  }
  // Only a variable's own register is named after it; anything else is a
  // value computed from the operand, and the pointer would target that copy.
  u32 operandStorage = program.registerStorageInfo[operand];
  *pointsAtArray = (operandStorage & IRProgram::STORAGE_IS_LOCAL_ARRAY) != 0;
  *pointsAtCopy = !*pointsAtArray && program.registerNameHashes[operand] == 0;
  builder.EmitInstruction(OP_LOCAL_VAR_PTR, dest, operand);
  // Mark as pointer type - store pointee type and source register in
  // storage info Format: bits 0-7: flags, bits 8-15: pointee type, bits
  // 16-31: source register
  CoreType pointeeType = GetRegisterType(operand);
  SetRegisterType(dest, CoreType::CUSTOM); // Use CUSTOM to indicate pointer
  u32 storageVal = (static_cast<u32>(operand) << 16) |
                   (static_cast<u32>(pointeeType) << 8) |
                   IR::IRProgram::STORAGE_IS_PTR;
  builder.program->registerStorageInfo[dest] = storageVal;
  // Propagate the struct type hash so p^.field lowering can find the
  // struct layout. Without this, dereference falls back to vec-extract.
  if (program.registerStructTypes[operand] != 0) {
    program.registerStructTypes[dest] = program.registerStructTypes[operand];
  }
  // Mark the source register as address-taken so SSA doesn't create phi
  // nodes for it
  builder.program->registerStorageInfo[operand] |=
      IR::IRProgram::STORAGE_IS_ADDRESS_TAKEN;
  return dest;
}

inline u16 IRLowering::LowerIdentifier(NodeRef ref) {
  const IdentifierData &ident = ast->GetIdentifier(ref);
  u32 boundHash = ast->identifierConstBindingHashes[ref.Index()];
  if (boundHash != 0) {
    auto boundRegister = variableRegisters.find(boundHash);
    if (boundRegister != variableRegisters.end()) return boundRegister->second;
    Symbol *bound = SymbolTable::LookupByHash(
        const_cast<SymbolTableData *>(symbols), boundHash);
    if (bound && bound->kind == SymbolKind::VARIABLE) {
      const VariableData &data = symbols->variables[bound->index];
      if (data.isConst && IsArray(data.typeInfo) && data.constDecl.IsValid())
        return LowerModuleArrayConstant(data, boundHash);
    }
  }

  // Check if we already have a register for this variable
  auto it = variableRegisters.find(ident.name.nameHash);
  if (it != variableRegisters.end()) {
    return it->second;
  }

  if (currentStructMethodTypeHash != 0 &&
      currentStructMethodSelfReg != 0xFFFF) {
    u16 inPlace = TryLoadLocalPlace(ref);
    if (inPlace != 0xFFFF) return inPlace;
    u32 fieldIndex = 0xFFFFFFF;
    CoreType fieldType = CoreType::INVALID;
    u32 fieldTypeHash = 0;
    if (FindStructField(currentStructMethodTypeHash, ident.name.nameHash,
                        &fieldIndex, &fieldType, &fieldTypeHash)) {
      u16 dest = AllocateRegister();
      builder.EmitInstruction(OP_STRUCT_EXTRACT, dest,
                              currentStructMethodSelfReg, (u16)fieldIndex);
      program.metadata[builder.currentInstruction - 1] =
          currentStructMethodTypeHash;
      SetRegisterType(dest, fieldType);
      if ((fieldType == CoreType::CUSTOM || fieldType == CoreType::ENUM) &&
          fieldTypeHash != 0 && dest < MAX_REGISTERS) {
        program.registerStructTypes[dest] = fieldTypeHash;
      }
      return dest;
    }
  }

  // Look up in symbol table
  SymbolTableData *table = const_cast<SymbolTableData *>(symbols);
  Symbol *sym = inlineModuleIndex != INVALID_INDEX
      ? SymbolTable::Lookup(table, ident.name, NamespaceKind::MODULE,
                            inlineModuleIndex)
      : nullptr;
  if (!sym) sym = SymbolTable::LookupByHash(table, ident.name.nameHash);
  if (sym && sym->kind == SymbolKind::EVAL_CONSTANT &&
      sym->index < symbols->evalConstants.count) {
    const LiteralValue &val = symbols->evalConstants[sym->index];
    auto emitVec = [&](CoreType vecType, u8 count, const u16 *comps) -> u16 {
      u16 reg = AllocateRegister();
      SetRegisterType(reg, vecType);
      builder.EmitInstruction(OP_VEC_CONSTRUCT, reg, comps[0], comps[1],
                              count > 2 ? comps[2] : 0xFFFF,
                              count > 3 ? comps[3] : 0xFFFF);
      return reg;
    };
    switch (val.type) {
    case LiteralValue::FLOAT:
      return builder.EmitConstant(val.floatValue);
    case LiteralValue::INT:
      return EmitConstantInt(val.intValue);
    case LiteralValue::UINT:
      return EmitConstantUint(val.uintValue);
    case LiteralValue::BOOL:
      return builder.EmitConstantBool(val.boolValue);
    case LiteralValue::FLOAT2:
    case LiteralValue::FLOAT3:
    case LiteralValue::FLOAT4: {
      u8 count = val.VectorSize();
      u16 comps[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
      for (u8 c = 0; c < count; c++) {
        comps[c] = builder.EmitConstant(val.floatVec[c]);
      }
      CoreType vecType = count == 2   ? CoreType::FLOAT2
                         : count == 3 ? CoreType::FLOAT3
                                      : CoreType::FLOAT4;
      return emitVec(vecType, count, comps);
    }
    case LiteralValue::INT2:
    case LiteralValue::INT3:
    case LiteralValue::INT4: {
      u8 count = val.VectorSize();
      u16 comps[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
      for (u8 c = 0; c < count; c++) {
        comps[c] = EmitConstantInt(val.intVec[c]);
      }
      CoreType vecType = count == 2   ? CoreType::INT2
                         : count == 3 ? CoreType::INT3
                                      : CoreType::INT4;
      return emitVec(vecType, count, comps);
    }
    case LiteralValue::UINT2:
    case LiteralValue::UINT3:
    case LiteralValue::UINT4: {
      u8 count = val.VectorSize();
      u16 comps[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
      for (u8 c = 0; c < count; c++) {
        comps[c] = EmitConstantUint(val.uintVec[c]);
      }
      CoreType vecType = count == 2   ? CoreType::UINT2
                         : count == 3 ? CoreType::UINT3
                                      : CoreType::UINT4;
      return emitVec(vecType, count, comps);
    }
    default:
      break;
    }
  }
  if (sym && sym->kind == SymbolKind::VARIABLE) {
    const VariableData &varData = symbols->variables[sym->index];
    if (varData.isConst && IsArray(varData.typeInfo) && varData.constDecl.IsValid()) {
      u32 bindingHash = ident.name.nameHash;
      if (sym->namespaceKind == NamespaceKind::MODULE &&
          sym->moduleIndex < symbols->modules.count) {
        std::string constName = ident.name.ToString();
        if (constName.empty() && sourceBase && !ident.name.isHashOnly()) {
          constName = ident.name.ToString(sourceBase);
        }
        std::string qualified = symbols->modules[sym->moduleIndex].name.ToString() +
                                "::" + constName;
        bindingHash = ArenaString::MakeHashOnly(qualified).nameHash;
      }
      return LowerModuleArrayConstant(varData, bindingHash);
    }
    if (varData.isConst && varData.constExpr.IsValid()) {
      return LowerExpression(varData.constExpr);
    }
    // Allocate and cache
    u16 reg = AllocateRegister();
    variableRegisters[ident.name.nameHash] = reg;

    // Set register type from symbol's variable data
    SetRegisterType(reg, varData.typeInfo.coreType);

    return reg;
  }

  if (currentStage == ShaderStage::Vertex && currentPassData != nullptr) {
    bool isUsedAttribute = false;
    for (u32 i = 0; i < currentPassData->usedAttributes.count; i++) {
      if (currentPassData->usedAttributes[i].nameHash == ident.name.nameHash) {
        isUsedAttribute = true;
        break;
      }
    }

    if (isUsedAttribute) {
      u16 reg = AllocateRegister();
      u16 attrIndex = (u16)GetAttributeIndex(ident.name.nameHash);
        if (attrIndex >= 16) {
            ReportErrorAt(ref, "Error: vertex attribute index exceeds the supported limit of 16 attributes\n");
            return 0;
        }
      builder.EmitInstruction(OP_LOAD_ATTR, reg, attrIndex);

      CompressionFormat compression = GetAttributeCompression(attrIndex);
      CoreType attrType = compression == CompressionFormat::NONE
                              ? GetInputTypeFromAttribute(ident.name.nameHash)
                              : GetRawTypeForCompression(compression);
      if (compression == CompressionFormat::NONE)
        program.attributeBounds[attrIndex] = GetAttributeBounds(ident.name.nameHash);
      SetRegisterType(reg, attrType);
      variableRegisters[ident.name.nameHash] = reg;
      return reg;
    }
  }

  std::string name = IdentifierNameForDiagnostic(ident, sourceBase);
  if (ident.identifierKind != SpecialIdentifier::NONE) {
    std::string message = "Error: '" + name +
                          "' cannot be used as a value; use '" + name +
                          ".<member>' instead\n";
    ReportError(message.c_str());
  } else {
    std::string message = "Error: Unknown identifier '" + name + "'\n";
    ReportError(message.c_str());
  }

  // Give the rest of lowering a typed placeholder after reporting the fatal
  // diagnostic, so error cases do not cascade into malformed IR.
  u16 reg = AllocateRegister();
  variableRegisters[ident.name.nameHash] = reg;
  u16 zero = builder.EmitConstant(0.0f);
  builder.EmitInstruction(OP_STORE_REG, reg, zero);
  SetRegisterType(reg, CoreType::FLOAT);
  return reg;
}

inline u16 IRLowering::LowerLiteral(NodeRef ref) {
  const LiteralData &lit = ast->GetLiteral(ref);
  switch (lit.value.type) {
  case LiteralValue::FLOAT:
    return builder.EmitConstant(lit.value.floatValue);
  case LiteralValue::INT:
    return EmitConstantInt(lit.value.intValue);
  case LiteralValue::UINT:
    return EmitConstantUint(lit.value.uintValue);
  case LiteralValue::BOOL:
    return builder.EmitConstantBool(lit.value.boolValue);
  default:
    return 0;
  }
}

// Math intrinsics that can run unconditionally: no side effects, no texture
// access, derivatives or wave operations (whose results depend on which
// invocations are active), and no out-parameters.
static constexpr StdLib::Intrinsic SPECULATABLE_INTRINSICS[] = {
    StdLib::Intrinsic::LERP, StdLib::Intrinsic::SMOOTHSTEP, StdLib::Intrinsic::SATURATE,
    StdLib::Intrinsic::FRACT, StdLib::Intrinsic::STEP, StdLib::Intrinsic::CLAMP,
    StdLib::Intrinsic::SIGN, StdLib::Intrinsic::ABS, StdLib::Intrinsic::MIN,
    StdLib::Intrinsic::MAX, StdLib::Intrinsic::FLOOR, StdLib::Intrinsic::CEIL,
    StdLib::Intrinsic::ROUND, StdLib::Intrinsic::TRUNC, StdLib::Intrinsic::FMA,
    StdLib::Intrinsic::POW, StdLib::Intrinsic::SQRT, StdLib::Intrinsic::RSQRT,
    StdLib::Intrinsic::RCP, StdLib::Intrinsic::EXP, StdLib::Intrinsic::EXP2,
    StdLib::Intrinsic::LOG, StdLib::Intrinsic::LOG2, StdLib::Intrinsic::LOG10,
    StdLib::Intrinsic::SIN, StdLib::Intrinsic::COS, StdLib::Intrinsic::TAN,
    StdLib::Intrinsic::ASIN, StdLib::Intrinsic::ACOS, StdLib::Intrinsic::ATAN,
    StdLib::Intrinsic::ATAN2, StdLib::Intrinsic::SINH, StdLib::Intrinsic::COSH,
    StdLib::Intrinsic::TANH, StdLib::Intrinsic::DEGREES, StdLib::Intrinsic::RADIANS,
    StdLib::Intrinsic::DOT, StdLib::Intrinsic::CROSS, StdLib::Intrinsic::NORMALIZE,
    StdLib::Intrinsic::LENGTH, StdLib::Intrinsic::DISTANCE, StdLib::Intrinsic::REFLECT,
    StdLib::Intrinsic::REFRACT, StdLib::Intrinsic::FACEFORWARD,
};

static bool IsSpeculatableIntrinsic(StdLib::Intrinsic intrinsic) {
    for (StdLib::Intrinsic allowed : SPECULATABLE_INTRINSICS) {
        if (allowed == intrinsic) return true;
    }
    return false;
}

inline bool IRLowering::IsNonzeroLiteral(NodeRef ref) const {
    if (ref.IsNull() || ref.Type() != ASTNodeType::LITERAL) return false;
    const LiteralValue& value = ast->GetLiteral(ref).value;
    switch (value.type) {
        case LiteralValue::FLOAT: return value.floatValue != 0.0f;
        case LiteralValue::INT:   return value.intValue > 0;
        case LiteralValue::UINT:  return value.uintValue != 0;
        default:                  return false;
    }
}

// Lowers `cond ? a : b` as an if/else whose arms store into one register,
// which SSA turns into a phi. An arm passed as 0xFFFF is lowered inside its
// branch so only the taken arm runs; one already lowered is just stored.
inline u16 IRLowering::LowerTernaryBranches(NodeRef ref, u16 condReg, u16 trueReg,
                                            u16 falseReg) {
    const TernaryExprData& tern = ast->GetTernaryExpression(ref);
    auto dominatingNodes = nodeRegisters;
    u16 selected = AllocateRegister();
    u32 branch = builder.currentInstruction;
    builder.EmitInstruction(OP_BRANCH, 0, condReg);
    u32 trueTarget = builder.currentInstruction;
    if (trueReg == 0xFFFF) trueReg = LowerNonArrayExpression(tern.trueExpr);
    CoreType resultType = GetRegisterType(trueReg);
    SetRegisterType(selected, resultType);
    if (trueReg < MAX_REGISTERS)
        program.registerStructTypes[selected] = program.registerStructTypes[trueReg];
    builder.EmitInstruction(OP_STORE_REG, selected, trueReg);
    u32 jump = builder.currentInstruction;
    builder.EmitInstruction(OP_JUMP, 0, 0);
    nodeRegisters = dominatingNodes;
    u32 falseTarget = builder.currentInstruction;
    if (falseReg == 0xFFFF) falseReg = LowerNonArrayExpression(tern.falseExpr);
    if (trueReg < MAX_REGISTERS && falseReg < MAX_REGISTERS &&
        ((program.registerStorageInfo[trueReg] | program.registerStorageInfo[falseReg]) &
         IRProgram::STORAGE_IS_PTR)) {
        ReportErrorAt(ref, "Error: ternary expression with pointer operands is not supported; select the dereferenced value instead or use if/else.\n");
    }
    // Both arms merge into one value. This used to surface only as a SPIR-V
    // validation failure, which constant propagation hides when the
    // condition is constant and one arm is never taken.
    CoreType falseType = GetRegisterType(falseReg);
    bool typesKnown = resultType != CoreType::INVALID && resultType != CoreType::VOID &&
                      falseType != CoreType::INVALID && falseType != CoreType::VOID;
    bool structsDiffer = resultType == CoreType::CUSTOM && falseType == CoreType::CUSTOM &&
                         trueReg < MAX_REGISTERS && falseReg < MAX_REGISTERS &&
                         program.registerStructTypes[trueReg] != program.registerStructTypes[falseReg];
    if (typesKnown && (resultType != falseType || structsDiffer)) {
        // Source spellings are the lowercase type names (float3, mat4).
        std::string trueName = structsDiffer ? "struct" : CoreTypeToString(resultType);
        std::string falseName = structsDiffer ? "another struct" : CoreTypeToString(falseType);
        for (char& c : trueName) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        for (char& c : falseName) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        std::string message = "Error: ternary arms have different types (" + trueName + " and " +
                              falseName + "); convert one arm so both match\n";
        ReportErrorAt(ref, message.c_str());
    }
    builder.EmitInstruction(OP_STORE_REG, selected, falseReg);
    u32 merge = builder.currentInstruction;
    builder.EmitInstruction(OP_NOP, 0, 0);
    program.SetBranchTargets(branch, trueTarget, falseTarget);
    program.structureInfo[branch] = IRProgram::PackStructure(IRProgram::STRUCT_IF_HEADER, merge);
    program.metadata[jump] = merge;
    nodeRegisters = std::move(dominatingNodes);
    return selected;
}

inline bool IRLowering::IsSpeculatableExpression(NodeRef ref, u32* budget) const {
    if (ref.IsNull() || *budget == 0) return false;
    (*budget)--;
    switch (ref.Type()) {
        case ASTNodeType::LITERAL:
            return true;
        case ASTNodeType::IDENTIFIER: {
            // Reading through a pointer is a load the left operand may guard.
            auto it = variableRegisters.find(ast->GetIdentifier(ref).name.nameHash);
            if (it == variableRegisters.end() || it->second >= MAX_REGISTERS) return true;
            return (program.registerStorageInfo[it->second] & IRProgram::STORAGE_IS_PTR) == 0;
        }
        case ASTNodeType::MEMBER_ACCESS:
            return IsSpeculatableExpression(ast->GetMemberAccess(ref).object, budget);
        case ASTNodeType::UNARY_OP: {
            const UnaryOpData& unop = ast->GetUnaryOp(ref);
            switch (unop.op) {
                case UnaryOpType::NEGATE:
                case UnaryOpType::NOT:
                case UnaryOpType::BITWISE_NOT:
                    return IsSpeculatableExpression(unop.operand, budget);
                default:
                    return false;
            }
        }
        case ASTNodeType::BINARY_OP: {
            const BinaryOpData& binop = ast->GetBinaryOp(ref);
            // Integer division by zero and out-of-range shifts are undefined
            // behaviour in MSL, and are exactly what a guard like
            // `n != 0 && 100 / n > 2` protects against. Dividing by a nonzero
            // literal is always defined (a negative one is a NEGATE node).
            switch (binop.op) {
                case BinaryOpType::DIVIDE:
                case BinaryOpType::MODULO:
                    if (!IsNonzeroLiteral(binop.right)) return false;
                    break;
                case BinaryOpType::LEFT_SHIFT:
                case BinaryOpType::RIGHT_SHIFT:
                    return false;
                default:
                    break;
            }
            return IsSpeculatableExpression(binop.left, budget) &&
                   IsSpeculatableExpression(binop.right, budget);
        }
        case ASTNodeType::TERNARY_EXPRESSION: {
            const TernaryExprData& tern = ast->GetTernaryExpression(ref);
            return IsSpeculatableExpression(tern.condition, budget) &&
                   IsSpeculatableExpression(tern.trueExpr, budget) &&
                   IsSpeculatableExpression(tern.falseExpr, budget);
        }
        case ASTNodeType::FUNCTION_CALL: {
            const FunctionCallData& call = ast->GetFunctionCall(ref);
            if (call.moduleObject.IsValid()) return false;
            if (call.flags & FunctionCallFlags::IS_INTRINSIC) {
                if (!IsSpeculatableIntrinsic(static_cast<StdLib::Intrinsic>(
                        StdLib::INTRINSICS[call.intrinsicIndex].enumIndex))) return false;
            } else {
                // Scalar and vector constructors (float3(x, y, z), float(i))
                // only rearrange or convert their arguments. A user function
                // of the same name wins over the constructor.
                CoreType type = LookupCoreType(call.name.nameHash);
                TypeMask constructible = TypeMasks::SCALAR_TYPES | TypeMasks::VECTOR_TYPES |
                                         TypeMasks::BOOL_VECTORS;
                if (!(mask(type) & constructible)) return false;
                Symbol* sym = SymbolTable::LookupByHash(
                    const_cast<SymbolTableData*>(symbols), call.name.nameHash);
                if (sym && sym->kind == SymbolKind::FUNCTION) return false;
            }
            for (u32 i = 0; i < call.arguments.count; i++) {
                if (!IsSpeculatableExpression(call.arguments[i], budget)) return false;
            }
            return true;
        }
        default:
            // Array indexing may be bounds-guarded by the left operand
            // (`i < n && a[i] > 0`); pointer reads, likewise.
            return false;
    }
}

// A later operand can change a named register through a pointer, a method
// or an increment. Loads and arithmetic alone do not modify local state.
// Stop at a bounded depth and conservatively capture on deeper trees.
inline bool IRLowering::MayWriteLocals(NodeRef ref, u32 depth) const {
  if (depth >= 64) return true;
  auto visit = [&](NodeRef child) { return MayWriteLocals(child, depth + 1); };
  switch (ref.Type()) {
  case ASTNodeType::IDENTIFIER:
  case ASTNodeType::LITERAL:
    return false;
  case ASTNodeType::MEMBER_ACCESS:
    return visit(ast->GetMemberAccess(ref).object);
  case ASTNodeType::ARRAY_ACCESS: {
    const auto &access = ast->GetArrayAccess(ref);
    return visit(access.array) || visit(access.index);
  }
  case ASTNodeType::BINARY_OP: {
    const auto &op = ast->GetBinaryOp(ref);
    return visit(op.left) || visit(op.right);
  }
  case ASTNodeType::UNARY_OP: {
    const auto &op = ast->GetUnaryOp(ref);
    return op.op == UnaryOpType::PRE_INCREMENT || op.op == UnaryOpType::POST_INCREMENT ||
           op.op == UnaryOpType::PRE_DECREMENT || op.op == UnaryOpType::POST_DECREMENT ||
           visit(op.operand);
  }
  case ASTNodeType::TERNARY_EXPRESSION: {
    const auto &tern = ast->GetTernaryExpression(ref);
    return visit(tern.condition) || visit(tern.trueExpr) || visit(tern.falseExpr);
  }
  case ASTNodeType::FUNCTION_CALL: {
    const auto &call = ast->GetFunctionCall(ref);
    // A method can mutate its receiver. Free functions have access to
    // caller locals only through pointers. Also inspect argument evaluation
    // itself, even for constructors and pure intrinsics.
    if (call.flags & FunctionCallFlags::IS_METHOD_CALL) return true;
    for (u32 i = 0; i < call.arguments.count; ++i) {
      NodeRef arg = call.arguments[i];
      if (arg.Type() == ASTNodeType::UNARY_OP &&
          ast->GetUnaryOp(arg).op == UnaryOpType::ADDRESS_OF)
        return true;
      if (arg.Type() == ASTNodeType::IDENTIFIER) {
        auto variable = variableRegisters.find(ast->GetIdentifier(arg).name.nameHash);
        if (variable != variableRegisters.end() && IsPointerValue(variable->second))
          return true;
      }
      if (visit(arg)) return true;
    }
    return false;
  }
  default:
    return true;
  }
}

// A single backward scan keeps long argument and initializer lists linear.
inline u32 IRLowering::LastEffectfulOperand(const ArenaArray<NodeRef> &operands) const {
  for (u32 i = operands.count; i > 1; --i)
    if (MayWriteLocals(operands[i - 1])) return i - 1;
  return 0;
}

// A plain identifier denotes a mutable register until SSA conversion.
// Save its current value before lowering a later operand with side effects.
// Computed temporaries are already values. A pointer retains its identity.
inline u16 IRLowering::CaptureOperand(u16 value) {
  if (!IR::IsRegister(value) || value >= program.registerCount) return value;
  const bool array = IsArrayValue(value);
  if (!array && (!program.registerNameHashes[value] ||
                 (program.registerStorageInfo[value] & IRProgram::STORAGE_IS_PTR)))
    return value;
  u16 copy = CopyArgumentValue(value);
  if (array) {
    if (const auto *dims = ArrayDimensions(value))
      localArrayDimensions[IR::LocalArrayIndex(&program, copy)] = *dims;
  }
  if (auto it = enumReceiverTypes.find(value); it != enumReceiverTypes.end())
    enumReceiverTypes[copy] = it->second;
  return copy;
}

inline u16 IRLowering::LowerBinaryOp(NodeRef ref) {
  const BinaryOpData &binop = ast->GetBinaryOp(ref);
  u16 left = LowerNonArrayExpression(binop.left);
  if ((binop.op == BinaryOpType::AND || binop.op == BinaryOpType::OR) &&
      (mask(GetRegisterType(left)) & TypeMasks::SCALAR_TYPES)) {
    left = EnsureBoolCondition(left);
    // A pure, cheap right operand is evaluated unconditionally and combined
    // with OpLogicalAnd/Or. Branching on it only adds structured control
    // flow that drivers don't always flatten (see issue #157).
    u32 budget = MAX_SPECULATED_OPERAND_NODES;
    if (!shortCircuitAll &&
        Optimizations::IsEnabled(optimizations, OptimizationId::SPECULATE_LOGICAL_OPS) &&
        IsSpeculatableExpression(binop.right, &budget)) {
      u16 right = EnsureBoolCondition(LowerNonArrayExpression(binop.right));
      u16 dest = AllocateRegister();
      SetRegisterType(dest, CoreType::BOOL);
      builder.EmitInstruction(binop.op == BinaryOpType::AND ? OP_AND : OP_OR, dest, left, right);
      return dest;
    }
    auto dominatingNodes = nodeRegisters;
    u16 selected = AllocateRegister();
    SetRegisterType(selected, CoreType::BOOL);
    builder.EmitInstruction(OP_STORE_REG, selected, left);
    u32 branch = builder.currentInstruction;
    builder.EmitInstruction(OP_BRANCH, 0, left);
    u32 rightTarget = builder.currentInstruction;
    u16 right = EnsureBoolCondition(LowerNonArrayExpression(binop.right));
    builder.EmitInstruction(OP_STORE_REG, selected, right);
    u32 merge = builder.currentInstruction;
    builder.EmitInstruction(OP_NOP, 0, 0);
    if (binop.op == BinaryOpType::AND) program.SetBranchTargets(branch, rightTarget, merge);
    else program.SetBranchTargets(branch, merge, rightTarget);
    program.structureInfo[branch] = IRProgram::PackStructure(IRProgram::STRUCT_IF_HEADER, merge);
    nodeRegisters = std::move(dominatingNodes);
    return selected;
  }
  if (IR::IsRegister(left) && program.registerNameHashes[left] && MayWriteLocals(binop.right))
    left = CaptureOperand(left);
  u16 right = LowerNonArrayExpression(binop.right);
  u16 dest = AllocateRegister();

  CoreType leftType = GetRegisterType(left);
  CoreType rightType = GetRegisterType(right);
  TypeMask leftMask = mask(leftType);
  TypeMask rightMask = mask(rightType);

  const bool bitwise = binop.op == BinaryOpType::BITWISE_AND ||
      binop.op == BinaryOpType::BITWISE_OR || binop.op == BinaryOpType::BITWISE_XOR ||
      binop.op == BinaryOpType::LEFT_SHIFT || binop.op == BinaryOpType::RIGHT_SHIFT;
  if (bitwise && (!(leftMask & (TypeMasks::INT_TYPES | TypeMasks::UINT_TYPES)) ||
                  !(rightMask & (TypeMasks::INT_TYPES | TypeMasks::UINT_TYPES)))) {
    ReportError("Bitwise operators require integer operands\n");
    return 0xFFFF;
  }

  auto allowsFloatPromotion = [](BinaryOpType op) {
    switch (op) {
    case BinaryOpType::ADD:
    case BinaryOpType::SUBTRACT:
    case BinaryOpType::MULTIPLY:
    case BinaryOpType::DIVIDE:
    case BinaryOpType::MODULO:
    case BinaryOpType::EQUALS:
    case BinaryOpType::NOT_EQUALS:
    case BinaryOpType::LESS:
    case BinaryOpType::LESS_EQUAL:
    case BinaryOpType::GREATER:
    case BinaryOpType::GREATER_EQUAL:
      return true;
    default:
      return false;
    }
  };

  if (allowsFloatPromotion(binop.op)) {
    bool leftFloatLike = (leftMask & (TypeMasks::FLOAT_TYPES |
                                      TypeMasks::MATRIX_TYPES)) != 0;
    bool rightFloatLike = (rightMask & (TypeMasks::FLOAT_TYPES |
                                        TypeMasks::MATRIX_TYPES)) != 0;
    bool leftIntegerScalar = leftType == CoreType::INT ||
                             leftType == CoreType::UINT;
    bool rightIntegerScalar = rightType == CoreType::INT ||
                              rightType == CoreType::UINT;

    if (leftFloatLike && rightIntegerScalar) {
      right = ConvertRegisterToType(right, CoreType::FLOAT);
      rightType = GetRegisterType(right);
      rightMask = mask(rightType);
    } else if (rightFloatLike && leftIntegerScalar) {
      left = ConvertRegisterToType(left, CoreType::FLOAT);
      leftType = GetRegisterType(left);
      leftMask = mask(leftType);
    }
  }

  // Component-wise operators never pad or truncate a vector operand.
  constexpr TypeMask vectors = TypeMasks::VECTOR_TYPES | TypeMasks::BOOL_VECTORS;
  if ((leftMask & vectors) && (rightMask & vectors) &&
      GetVectorDimension(leftType) != GetVectorDimension(rightType)) {
    char msg[256];
    snprintf(msg, sizeof(msg),
             "Error: vector operands have different widths (%s and %s); use "
             "a swizzle or constructor to match them\n",
             SourceTypeName(leftType).c_str(),
             SourceTypeName(rightType).c_str());
    ReportErrorAt(ref, msg);
    return 0xFFFF;
  }

  OpCode op = OP_NOP;
  CoreType resultType = leftType;

  // Handle matrix operations first (before float types, since mat4 isn't in
  // FLOAT_TYPES)
  if (leftMask & TypeMasks::MATRIX_TYPES) {
    if (binop.op == BinaryOpType::MULTIPLY) {
      if (rightMask & TypeMasks::MATRIX_TYPES) {
        // Matrix * Matrix
        op = OP_MAT_MUL;
        resultType = leftType; // mat4 * mat4 = mat4
      } else if (rightMask & TypeMasks::FLOAT_VECTORS) {
        // Matrix * Vector with dimension handling
        // For normal transformation: mat4 * float3 should return float3
        // (use upper-left 3x3 semantically, extend with w=0, multiply,
        // truncate)
        op = OP_MAT_VEC_MUL;

        u32 matDim = (leftType == CoreType::MAT4)   ? 4
                     : (leftType == CoreType::MAT3) ? 3
                                                    : 2;
        u32 vecDim = GetVectorDimension(rightType);

        if (vecDim < matDim) {
          // Vector is smaller than matrix - extend vector, multiply, truncate
          // This handles mat4 * float3 (normal transform) and mat4 * float2,
          // etc.

          // Step 1: Extend vector to match matrix dimension
          // For normals/directions, use w=0 (homogeneous direction)
          CoreType extendedType = (matDim == 4)   ? CoreType::FLOAT4
                                  : (matDim == 3) ? CoreType::FLOAT3
                                                  : CoreType::FLOAT2;
          u16 extendedVec = AllocateRegister();
          u16 zero = builder.EmitConstant(0.0f);

          // Construct extended vector: (vec.xyz, 0) for mat4*vec3, etc.
          if (vecDim == 3 && matDim == 4) {
            builder.EmitInstruction(OP_VEC_CONSTRUCT, extendedVec, right,
                                    zero);
            program.metadata[builder.currentInstruction - 1] =
                4; // 4 components
          } else if (vecDim == 2 && matDim == 4) {
            builder.EmitInstruction(OP_VEC_CONSTRUCT, extendedVec, right,
                                    zero, zero);
            program.metadata[builder.currentInstruction - 1] = 4;
          } else if (vecDim == 2 && matDim == 3) {
            builder.EmitInstruction(OP_VEC_CONSTRUCT, extendedVec, right,
                                    zero);
            program.metadata[builder.currentInstruction - 1] = 3;
          } else {
            // Fallback: use original
            extendedVec = right;
            extendedType = rightType;
          }
          SetRegisterType(extendedVec, extendedType);

          // Step 2: Matrix * extended vector
          u16 fullResult = AllocateRegister();
          builder.EmitInstruction(OP_MAT_VEC_MUL, fullResult, left,
                                  extendedVec);
          SetRegisterType(fullResult, extendedType);

          // Step 3: Truncate result back to original vector dimension
          u32 shuffleMask = 0;
          for (u32 i = 0; i < vecDim; i++) {
            shuffleMask |= (i << (i * 8));
          }
          builder.EmitInstruction(OP_VEC_SHUFFLE, dest, fullResult,
                                  fullResult);
          program.metadata[builder.currentInstruction - 1] =
              shuffleMask | (vecDim << 24);
          SetRegisterType(dest,
                          rightType); // Result has same type as input vector
          return dest;
        } else {
          // Dimensions match or vector is larger (unusual but handle
          // gracefully) mat4 * vec4 = vec4, mat3 * vec3 = vec3, mat2 * vec2 =
          // vec2
          if (leftType == CoreType::MAT4)
            resultType = CoreType::FLOAT4;
          else if (leftType == CoreType::MAT3)
            resultType = CoreType::FLOAT3;
          else if (leftType == CoreType::MAT2)
            resultType = CoreType::FLOAT2;
        }
      } else if (rightMask & TypeMasks::SCALAR_TYPES) {
        // Matrix * Scalar
        op = OP_MAT_SCALE;
        resultType = leftType;
      }
    } else if ((binop.op == BinaryOpType::ADD ||
                binop.op == BinaryOpType::SUBTRACT ||
                binop.op == BinaryOpType::DIVIDE) &&
               (rightMask & TypeMasks::MATRIX_TYPES)) {
      // Element-wise matrix-matrix arithmetic. OpFAdd / OpFSub / OpFDiv
      // only accept scalar / vector types in SPIR-V, so decompose into
      // per-column column-extract + column-add + matrix-construct. This
      // matches what glslang / dxc emit for mat + mat in source code.
      u32 cols = (leftType == CoreType::MAT4)   ? 4
               : (leftType == CoreType::MAT3)   ? 3
                                                : 2;
      CoreType colType = (leftType == CoreType::MAT4)   ? CoreType::FLOAT4
                       : (leftType == CoreType::MAT3)   ? CoreType::FLOAT3
                                                        : CoreType::FLOAT2;
      OpCode colOp = (binop.op == BinaryOpType::ADD)      ? OP_FADD
                   : (binop.op == BinaryOpType::SUBTRACT) ? OP_FSUB
                                                          : OP_FDIV;

      u16 colDests[4] = {0, 0, 0, 0};
      for (u32 c = 0; c < cols; c++) {
        u16 idx = EmitConstantInt(static_cast<int>(c));
        u16 colL = AllocateRegister();
        u16 colR = AllocateRegister();
        SetRegisterType(colL, colType);
        SetRegisterType(colR, colType);
        builder.EmitInstruction(OP_ARRAY_LOAD, colL, left, idx);
        builder.EmitInstruction(OP_ARRAY_LOAD, colR, right, idx);

        u16 colDest = AllocateRegister();
        SetRegisterType(colDest, colType);
        builder.EmitInstruction(colOp, colDest, colL, colR);
        colDests[c] = colDest;
      }

      builder.EmitInstruction(OP_MAT_CONSTRUCT, dest, colDests[0],
                              colDests[1], colDests[2], colDests[3]);
      program.metadata[builder.currentInstruction - 1] = cols;
      SetRegisterType(dest, leftType);
      return dest;
    } else if ((binop.op == BinaryOpType::ADD ||
                binop.op == BinaryOpType::SUBTRACT ||
                binop.op == BinaryOpType::DIVIDE) &&
               (rightMask & TypeMasks::SCALAR_TYPES)) {
      // Matrix element-wise op scalar. SPIR-V has no OpMatrixPlusScalar —
      // splat the scalar into a column-sized vector and apply the op
      // per column, then reconstruct the matrix.
      u32 cols = (leftType == CoreType::MAT4)   ? 4
               : (leftType == CoreType::MAT3)   ? 3
                                                : 2;
      CoreType colType = (leftType == CoreType::MAT4)   ? CoreType::FLOAT4
                       : (leftType == CoreType::MAT3)   ? CoreType::FLOAT3
                                                        : CoreType::FLOAT2;
      OpCode colOp = (binop.op == BinaryOpType::ADD)      ? OP_FADD
                   : (binop.op == BinaryOpType::SUBTRACT) ? OP_FSUB
                                                          : OP_FDIV;

      u16 splat = AllocateRegister();
      builder.EmitInstruction(OP_VEC_CONSTRUCT, splat, right, right, right,
                              right);
      program.metadata[builder.currentInstruction - 1] = cols;
      SetRegisterType(splat, colType);

      u16 colDests[4] = {0, 0, 0, 0};
      for (u32 c = 0; c < cols; c++) {
        u16 idx = EmitConstantInt(static_cast<int>(c));
        u16 colL = AllocateRegister();
        SetRegisterType(colL, colType);
        builder.EmitInstruction(OP_ARRAY_LOAD, colL, left, idx);

        u16 colDest = AllocateRegister();
        SetRegisterType(colDest, colType);
        builder.EmitInstruction(colOp, colDest, colL, splat);
        colDests[c] = colDest;
      }

      builder.EmitInstruction(OP_MAT_CONSTRUCT, dest, colDests[0],
                              colDests[1], colDests[2], colDests[3]);
      program.metadata[builder.currentInstruction - 1] = cols;
      SetRegisterType(dest, leftType);
      return dest;
    }
    if (op != OP_NOP) {
      builder.EmitInstruction(op, dest, left, right);
      SetRegisterType(dest, resultType);
      return dest;
    }
  } else if ((leftMask & TypeMasks::SCALAR_TYPES) &&
             (rightMask & TypeMasks::MATRIX_TYPES)) {
    // Scalar * Matrix is commutative with the matrix-scalar path;
    // reorder so OP_MAT_SCALE sees (matrix, scalar). Without this the
    // expression falls into the scalar-arithmetic branch and emits
    // OpFMul with a scalar result on matrix operands.
    if (binop.op == BinaryOpType::MULTIPLY) {
      builder.EmitInstruction(OP_MAT_SCALE, dest, right, left);
      SetRegisterType(dest, rightType);
      return dest;
    }
    if (binop.op == BinaryOpType::ADD ||
        binop.op == BinaryOpType::SUBTRACT ||
        binop.op == BinaryOpType::DIVIDE) {
      // Scalar element-wise op matrix. Same splat-then-per-column
      // strategy as the matrix-on-left case. Operand order matters
      // for SUBTRACT / DIVIDE: emit FOP(splat, col).
      u32 cols = (rightType == CoreType::MAT4)   ? 4
               : (rightType == CoreType::MAT3)   ? 3
                                                : 2;
      CoreType colType = (rightType == CoreType::MAT4)   ? CoreType::FLOAT4
                       : (rightType == CoreType::MAT3)   ? CoreType::FLOAT3
                                                        : CoreType::FLOAT2;
      OpCode colOp = (binop.op == BinaryOpType::ADD)      ? OP_FADD
                   : (binop.op == BinaryOpType::SUBTRACT) ? OP_FSUB
                                                          : OP_FDIV;

      u16 splat = AllocateRegister();
      builder.EmitInstruction(OP_VEC_CONSTRUCT, splat, left, left, left,
                              left);
      program.metadata[builder.currentInstruction - 1] = cols;
      SetRegisterType(splat, colType);

      u16 colDests[4] = {0, 0, 0, 0};
      for (u32 c = 0; c < cols; c++) {
        u16 idx = EmitConstantInt(static_cast<int>(c));
        u16 colR = AllocateRegister();
        SetRegisterType(colR, colType);
        builder.EmitInstruction(OP_ARRAY_LOAD, colR, right, idx);

        u16 colDest = AllocateRegister();
        SetRegisterType(colDest, colType);
        builder.EmitInstruction(colOp, colDest, splat, colR);
        colDests[c] = colDest;
      }

      builder.EmitInstruction(OP_MAT_CONSTRUCT, dest, colDests[0],
                              colDests[1], colDests[2], colDests[3]);
      program.metadata[builder.currentInstruction - 1] = cols;
      SetRegisterType(dest, rightType);
      return dest;
    }
  } else if ((leftMask & TypeMasks::FLOAT_VECTORS) &&
             (rightMask & TypeMasks::MATRIX_TYPES)) {
    // Vector * Matrix with dimension handling
    if (binop.op == BinaryOpType::MULTIPLY) {
      op = OP_VEC_MAT_MUL;

      u32 vecDim = GetVectorDimension(leftType);
      u32 matDim = (rightType == CoreType::MAT4)   ? 4
                   : (rightType == CoreType::MAT3) ? 3
                                                   : 2;

      if (vecDim < matDim) {
        // Vector is smaller than matrix - extend, multiply, truncate
        CoreType extendedType = (matDim == 4)   ? CoreType::FLOAT4
                                : (matDim == 3) ? CoreType::FLOAT3
                                                : CoreType::FLOAT2;
        u16 extendedVec = AllocateRegister();
        u16 zero = builder.EmitConstant(0.0f);

        if (vecDim == 3 && matDim == 4) {
          builder.EmitInstruction(OP_VEC_CONSTRUCT, extendedVec, left, zero);
          program.metadata[builder.currentInstruction - 1] = 4;
        } else if (vecDim == 2 && matDim == 4) {
          builder.EmitInstruction(OP_VEC_CONSTRUCT, extendedVec, left, zero,
                                  zero);
          program.metadata[builder.currentInstruction - 1] = 4;
        } else if (vecDim == 2 && matDim == 3) {
          builder.EmitInstruction(OP_VEC_CONSTRUCT, extendedVec, left, zero);
          program.metadata[builder.currentInstruction - 1] = 3;
        } else {
          extendedVec = left;
          extendedType = leftType;
        }
        SetRegisterType(extendedVec, extendedType);

        // Vector * Matrix
        u16 fullResult = AllocateRegister();
        builder.EmitInstruction(OP_VEC_MAT_MUL, fullResult, extendedVec,
                                right);
        SetRegisterType(fullResult, extendedType);

        // Truncate back to original dimension
        u32 shuffleMask = 0;
        for (u32 i = 0; i < vecDim; i++) {
          shuffleMask |= (i << (i * 8));
        }
        builder.EmitInstruction(OP_VEC_SHUFFLE, dest, fullResult, fullResult);
        program.metadata[builder.currentInstruction - 1] =
            shuffleMask | (vecDim << 24);
        SetRegisterType(dest, leftType);
        return dest;
      } else {
        // Dimensions match or vector is larger
        resultType = leftType;
        builder.EmitInstruction(op, dest, left, right);
        SetRegisterType(dest, resultType);
        return dest;
      }
    }
  }

  // Use leftMask for type dispatch (renamed from typeMask for clarity)
  TypeMask typeMask = leftMask;

  // Handle vector dimension mismatch: if both operands are vectors but with
  // different dimensions, truncate the larger vector to match the smaller
  // one. This handles cases like: vec4 - vec3 -> truncate vec4 to vec3, then
  // subtract
  u32 leftDim = GetVectorDimension(leftType);
  u32 rightDim = GetVectorDimension(rightType);

  // Handle vector-scalar ops by splatting the scalar to a matching vector.
  if ((leftDim > 1 && rightDim == 1) || (rightDim > 1 && leftDim == 1)) {
    bool leftIsVector = (leftDim > 1);
    CoreType vectorType = leftIsVector ? leftType : rightType;
    CoreType scalarType = leftIsVector ? rightType : leftType;
    CoreType vectorScalarType = CoreType::INVALID;
    switch (vectorType) {
    case CoreType::FLOAT2:
    case CoreType::FLOAT3:
    case CoreType::FLOAT4:
      vectorScalarType = CoreType::FLOAT;
      break;
    case CoreType::INT2:
    case CoreType::INT3:
    case CoreType::INT4:
      vectorScalarType = CoreType::INT;
      break;
    case CoreType::UINT2:
    case CoreType::UINT3:
    case CoreType::UINT4:
      vectorScalarType = CoreType::UINT;
      break;
    default:
      break;
    }

    if (vectorScalarType != CoreType::INVALID &&
        scalarType == vectorScalarType) {
      u16 scalarReg = leftIsVector ? right : left;
      u16 splat = AllocateRegister();
      builder.EmitInstruction(OP_VEC_CONSTRUCT, splat, scalarReg, scalarReg,
                              scalarReg, scalarReg);
      program.metadata[builder.currentInstruction - 1] =
          GetVectorDimension(vectorType);
      SetRegisterType(splat, vectorType);
      RecordConstantVector(splat);

      if (leftIsVector) {
        right = splat;
        rightType = vectorType;
        rightMask = mask(rightType);
      } else {
        left = splat;
        leftType = vectorType;
        leftMask = mask(leftType);
      }

      leftDim = GetVectorDimension(leftType);
      rightDim = GetVectorDimension(rightType);
      resultType = leftType;
    }
  }

  if (leftDim > 1 && rightDim > 1 && leftDim != rightDim) {
    u32 targetDim = (leftDim < rightDim) ? leftDim : rightDim;
    CoreType targetType = GetVectorTypeWithDimension(leftType, targetDim);

    if (leftDim > targetDim) {
      // Truncate left operand using VEC_SHUFFLE
      u16 truncated = AllocateRegister();
      // Emit VEC_SHUFFLE with identity indices for first targetDim components
      // The metadata encodes the shuffle mask: component indices 0, 1, 2 for
      // vec3
      u32 shuffleMask = 0;
      for (u32 i = 0; i < targetDim; i++) {
        shuffleMask |= (i << (i * 8)); // Each component index in 8 bits
      }
      builder.EmitInstruction(OP_VEC_SHUFFLE, truncated, left, left);
      program.metadata[builder.currentInstruction - 1] =
          shuffleMask | (targetDim << 24);
      SetRegisterType(truncated, targetType);
      left = truncated;
      leftType = targetType;
      leftMask = mask(leftType);
      typeMask = leftMask;
    }

    if (rightDim > targetDim) {
      // Truncate right operand using VEC_SHUFFLE
      u16 truncated = AllocateRegister();
      u32 shuffleMask = 0;
      for (u32 i = 0; i < targetDim; i++) {
        shuffleMask |= (i << (i * 8));
      }
      builder.EmitInstruction(OP_VEC_SHUFFLE, truncated, right, right);
      program.metadata[builder.currentInstruction - 1] =
          shuffleMask | (targetDim << 24);
      SetRegisterType(truncated, targetType);
      right = truncated;
      rightType = targetType;
      rightMask = mask(rightType);
    }

    resultType = targetType;
  }

  if (typeMask & TypeMasks::FLOAT_TYPES) {
    switch (binop.op) {
    case BinaryOpType::ADD:
      op = OP_FADD;
      break;
    case BinaryOpType::SUBTRACT:
      op = OP_FSUB;
      break;
    case BinaryOpType::MULTIPLY:
      op = OP_FMUL;
      break;
    case BinaryOpType::DIVIDE:
      op = OP_FDIV;
      break;
    case BinaryOpType::MODULO:
      op = OP_FMOD;
      break;
    case BinaryOpType::EQUALS:
      op = OP_FEQ;
      break;
    case BinaryOpType::NOT_EQUALS:
      op = OP_FNE;
      break;
    case BinaryOpType::LESS:
      op = OP_FLT;
      break;
    case BinaryOpType::LESS_EQUAL:
      op = OP_FLE;
      break;
    case BinaryOpType::GREATER:
      op = OP_FGT;
      break;
    case BinaryOpType::GREATER_EQUAL:
      op = OP_FGE;
      break;
    case BinaryOpType::AND:
      op = OP_AND;
      break;
    case BinaryOpType::OR:
      op = OP_OR;
      break;
    default:
      op = OP_NOP;
      break;
    }
  } else if (typeMask & TypeMasks::UINT_TYPES) {
    switch (binop.op) {
    case BinaryOpType::ADD:
      op = OP_IADD;
      break;
    case BinaryOpType::SUBTRACT:
      op = OP_ISUB;
      break;
    case BinaryOpType::MULTIPLY:
      op = OP_IMUL;
      break;
    case BinaryOpType::DIVIDE:
      op = OP_IDIV;
      break; // Note: should use UDIV
    case BinaryOpType::MODULO:
      op = OP_IMOD;
      break;
    case BinaryOpType::EQUALS:
      op = OP_IEQ;
      break;
    case BinaryOpType::NOT_EQUALS:
      op = OP_INE;
      break;
    case BinaryOpType::LESS:
      op = OP_ULT;
      break;
    case BinaryOpType::LESS_EQUAL:
      op = OP_ULE;
      break;
    case BinaryOpType::GREATER:
      op = OP_UGT;
      break;
    case BinaryOpType::GREATER_EQUAL:
      op = OP_UGE;
      break;
    case BinaryOpType::AND:
      op = OP_AND;
      break;
    case BinaryOpType::OR:
      op = OP_OR;
      break;
    case BinaryOpType::BITWISE_AND:
      op = OP_AND;
      break;
    case BinaryOpType::BITWISE_OR:
      op = OP_OR;
      break;
    case BinaryOpType::BITWISE_XOR:
      op = OP_XOR;
      break;
    case BinaryOpType::LEFT_SHIFT:
      op = OP_SHL;
      break;
    case BinaryOpType::RIGHT_SHIFT:
      op = OP_SHR;
      break;
    default:
      op = OP_NOP;
      break;
    }
  } else if (typeMask & TypeMasks::INT_TYPES) {
    switch (binop.op) {
    case BinaryOpType::ADD:
      op = OP_IADD;
      break;
    case BinaryOpType::SUBTRACT:
      op = OP_ISUB;
      break;
    case BinaryOpType::MULTIPLY:
      op = OP_IMUL;
      break;
    case BinaryOpType::DIVIDE:
      op = OP_IDIV;
      break;
    case BinaryOpType::MODULO:
      op = OP_IMOD;
      break;
    case BinaryOpType::EQUALS:
      op = OP_IEQ;
      break;
    case BinaryOpType::NOT_EQUALS:
      op = OP_INE;
      break;
    case BinaryOpType::LESS:
      op = OP_ILT;
      break;
    case BinaryOpType::LESS_EQUAL:
      op = OP_ILE;
      break;
    case BinaryOpType::GREATER:
      op = OP_IGT;
      break;
    case BinaryOpType::GREATER_EQUAL:
      op = OP_IGE;
      break;
    case BinaryOpType::AND:
      op = OP_AND;
      break;
    case BinaryOpType::OR:
      op = OP_OR;
      break;
    case BinaryOpType::BITWISE_AND:
      op = OP_AND;
      break;
    case BinaryOpType::BITWISE_OR:
      op = OP_OR;
      break;
    case BinaryOpType::BITWISE_XOR:
      op = OP_XOR;
      break;
    case BinaryOpType::LEFT_SHIFT:
      op = OP_SHL;
      break;
    case BinaryOpType::RIGHT_SHIFT:
      op = OP_ASR;
      break; // Arithmetic shift for signed
    default:
      op = OP_NOP;
      break;
    }
  } else {
    // Bool or other types
    switch (binop.op) {
    case BinaryOpType::EQUALS:
      op = OP_IEQ;
      break;
    case BinaryOpType::NOT_EQUALS:
      op = OP_INE;
      break;
    case BinaryOpType::AND:
      op = OP_AND;
      break;
    case BinaryOpType::OR:
      op = OP_OR;
      break;
    case BinaryOpType::BITWISE_AND:
      op = OP_AND;
      break;
    case BinaryOpType::BITWISE_OR:
      op = OP_OR;
      break;
    case BinaryOpType::BITWISE_XOR:
      op = OP_XOR;
      break;
    case BinaryOpType::LEFT_SHIFT:
      op = OP_SHL;
      break;
    case BinaryOpType::RIGHT_SHIFT:
      op = OP_SHR;
      break;
    default:
      op = OP_NOP;
      break;
    }
  }

  u16 constant = TryFoldScalarArithmetic(op, left, right);
  if (constant == 0xFFFF) constant = TryFoldVectorArithmetic(op, left, right);
  if (constant != 0xFFFF) return constant;
  builder.EmitInstruction(op, dest, left, right);

  // Comparison operations produce BOOL, other operations produce the operand
  // type
  bool isComparison = (binop.op == BinaryOpType::EQUALS ||
                       binop.op == BinaryOpType::NOT_EQUALS ||
                       binop.op == BinaryOpType::LESS ||
                       binop.op == BinaryOpType::LESS_EQUAL ||
                       binop.op == BinaryOpType::GREATER ||
                       binop.op == BinaryOpType::GREATER_EQUAL);

  // For scalar-vector operations, the result type is the wider type (vector)
  // This handles cases like: 1.0 - vec2, 1.0 * vec3, etc.
  if (!isComparison) {
    bool leftIsScalar = (leftMask & TypeMasks::SCALAR_TYPES) != 0;
    bool rightIsVector =
        (rightMask & (TypeMasks::FLOAT_VECTORS | TypeMasks::INT_VECTORS |
                      TypeMasks::UINT_VECTORS)) != 0;
    if (leftIsScalar && rightIsVector) {
      resultType = rightType; // Use the vector type
    }
  }

  // Comparisons over vector operands are component-wise and produce a bool
  // vector of the wider operand's width (a scalar bool otherwise).
  CoreType comparisonType = CoreType::BOOL;
  if (isComparison) {
    u32 leftWidth = GetVectorDimension(leftType);
    u32 rightWidth = GetVectorDimension(rightType);
    u32 width = leftWidth > rightWidth ? leftWidth : rightWidth;
    if (width > 1) {
      comparisonType = GetVectorType(CoreType::BOOL, (int)width);
    }
  }

  SetRegisterType(dest, isComparison ? comparisonType : resultType);
  return dest;
}


} // namespace BWSL::IR
