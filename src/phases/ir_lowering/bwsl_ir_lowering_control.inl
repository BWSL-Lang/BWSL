// Part of the header-only IRLowering implementation. Include via bwsl_ir_lowering.h only.
#pragma once
#include "bwsl_ir_lowering.h"

namespace BWSL::IR {

inline void IRLowering::LowerStatement(NodeRef ref) {
    SourceNodeGuard sourceGuard(builder, ref);
  if (implicitReturnStatement.IsValid() && ref.packed == implicitReturnStatement.packed) {
    // A call yields a value unless the function returns nothing.
    u16 value = LowerExpression(ref);
    CoreType type = GetRegisterType(value);
    if (ref.Type() != ASTNodeType::FUNCTION_CALL ||
        (type != CoreType::VOID && type != CoreType::INVALID)) {
      LowerReturnValue(ref, value);
    }
    return;
  }
  switch (ref.Type()) {
  case ASTNodeType::ASSIGNMENT:
    LowerAssignment(ref);
    break;
  case ASTNodeType::IF_STATEMENT:
    LowerIfStatement(ref);
    break;
  case ASTNodeType::FOR_CSTYLE:
    LowerForCStyle(ref);
    break;
  case ASTNodeType::FOR_RANGE:
    LowerForRange(ref);
    break;
  case ASTNodeType::FOR_COLLECTION:
    LowerForCollection(ref);
    break;
  case ASTNodeType::LOOP:
    LowerLoop(ref);
    break;
  case ASTNodeType::SWITCH:
    LowerSwitch(ref);
    break;
  case ASTNodeType::RETURN:
    LowerReturn(ref);
    break;
  case ASTNodeType::VARIABLE_DECL:
    LowerVariableDecl(ref);
    break;
  case ASTNodeType::BLOCK:
    LowerBlock(ref);
    break;
  case ASTNodeType::FUNCTION_CALL:
    LowerExpression(ref, /*discardResult=*/true);
    break;
  case ASTNodeType::BREAK_STATEMENT:
    LowerBreak();
    break;
  case ASTNodeType::SKIP_STATEMENT:
    LowerSkip();
    break;
  case ASTNodeType::DISCARD_STATEMENT:
    LowerDiscard();
    break;
  default:
    // Other expression statements
    LowerExpression(ref);
    break;
  }
  if (builder.floatConstantLimitExceeded && !hadError) {
    ReportErrorAt(ref, "Float constant limit exceeded (16384 values). Split or simplify the shader.\n");
  }
}

inline void IRLowering::LowerStatements(const BlockData& block, u32 first,
                                        bool guardReturns) {
    for (u32 i = first; i < block.statements.count; i++) {
        NodeRef statement = block.statements[i];
        bool hasRest = i + 1 < block.statements.count;
        if (guardReturns && hasRest &&
            statement.Type() == ASTNodeType::IF_STATEMENT &&
            LowerIfWithEarlyReturn(statement, block, i + 1)) {
            return;
        }
        u32 returnCountBefore = inlineReturnCounter;
        LowerStatement(statement);
        // This statement may have returned: one guard for the rest of the
        // block, not one per statement.
        if (guardReturns && hasRest &&
            inlineReturnCounter != returnCountBefore) {
            LowerStatementsWithReturnGuard(block, i + 1);
            return;
        }
    }
}

inline void IRLowering::LowerStatementsWithReturnGuard(const BlockData &block,
                                                       u32 first) {
  u32 branchIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_BRANCH, 0, inlineReturnFlagReg, 0, 0);
  inlineReturnFlagReads++;

  u32 falseTarget = builder.currentInstruction;
  LogPointerEvent(PointerEvent::BRANCH_BEGIN);
  LogPointerEvent(PointerEvent::ARM);
  controlDepth++;
  LowerStatements(block, first, true);
  controlDepth--;
  LogPointerEvent(PointerEvent::BRANCH_END, true);

  u32 mergePoint = builder.currentInstruction;
  builder.EmitInstruction(OP_NOP, 0, 0);

  program.SetBranchTargets(branchIdx, mergePoint, falseTarget);
  program.structureInfo[branchIdx] =
      IRProgram::PackStructure(IRProgram::STRUCT_IF_HEADER, mergePoint);
}

inline void IRLowering::LowerBreak() {
  // Emit jump to break target (will be patched when loop ends)
  if (loopStackDepth == 0) {
    // Inside a switch (outside any loop), `break` is a no-op: case bodies
    // already jump to the switch merge. Anywhere else it is invalid.
    if (switchDepth == 0) {
      ReportError("Error: 'break' outside of a loop or switch\n");
    }
    return;
  }
  if (InPointerLoop())
    pointerEvents.Push(pool, {PointerEvent::BREAK, false, 0, 0, 0, NodeRef::Null()});
  u32 jumpIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_JUMP, 0, 0);
  // Record this break for patching when loop ends
  u32 depth = loopStackDepth - 1;
  if (pendingBreakCounts[depth] < MAX_BREAKS_PER_LOOP) {
    pendingBreaks[depth][pendingBreakCounts[depth]++] = jumpIdx;
  }
}

inline void IRLowering::LowerSkip() {
  // Emit jump to continue target (will be patched when continue target is
  // known)
  if (loopStackDepth == 0) {
    ReportError("Error: 'skip' outside of a loop\n");
    return;
  }
  if (InPointerLoop())
    pointerEvents.Push(pool, {PointerEvent::SKIP, false, 0, 0, 0, NodeRef::Null()});
  u32 jumpIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_JUMP, 0, 0);
  // Record this skip for patching when continue target is known
  u32 depth = loopStackDepth - 1;
  if (pendingSkipCounts[depth] < MAX_BREAKS_PER_LOOP) {
    pendingSkips[depth][pendingSkipCounts[depth]++] = jumpIdx;
  }
}

inline void IRLowering::LowerDiscard() {
  // Emit discard instruction - terminates fragment shader execution
  // This is a terminator instruction (like return) that ends the current
  // block
  builder.EmitInstruction(OP_DISCARD, 0, 0);
}

inline void IRLowering::PushLoopContext() {
  if (loopStackDepth < MAX_LOOP_NESTING) {
    pendingBreakCounts[loopStackDepth] = 0;
    pendingSkipCounts[loopStackDepth] = 0;
    loopStackDepth++;
  }
}

inline void IRLowering::PopLoopContext(u32 continueTarget, u32 breakTarget) {
  if (loopStackDepth == 0)
    return;
  loopStackDepth--;

  // Patch all pending skip jumps to continue target
  for (u32 i = 0; i < pendingSkipCounts[loopStackDepth]; i++) {
    program.metadata[pendingSkips[loopStackDepth][i]] = continueTarget;
  }

  // Patch all pending break jumps to break target (loop end)
  for (u32 i = 0; i < pendingBreakCounts[loopStackDepth]; i++) {
    program.metadata[pendingBreaks[loopStackDepth][i]] = breakTarget;
  }
}

inline void IRLowering::LowerForCStyle(NodeRef ref) {
  const ForCStyleData &forLoop = ast->GetForCStyle(ref);
  UnrollCheckpoint checkpoint = BeginUnrollCandidate();

  // The initializer can declare an iterator that shadows an outer local.
  BindingScope loopScope(*this);

  // Initialization
  if (!forLoop.init.IsNull()) {
    LowerStatement(forLoop.init);
  }

  // The condition and increment run on every iteration, like the body.
  BeginPointerLoop();
  u32 loopHeader = builder.currentInstruction;
  builder.EmitInstruction(OP_JUMP, 0, 0);
  program.metadata[loopHeader] = builder.currentInstruction;

  // Condition check
  bool needsReturnGuard = (inlineDepth > 0 && inlineReturnFlagReg != 0xFFFF);
  bool hasBranch = (!forLoop.condition.IsNull() || needsReturnGuard);
  u32 branchIdx = 0;
  u32 bodyStart = 0;
  if (hasBranch) {
    u16 condReg = !forLoop.condition.IsNull()
                      ? LowerNonArrayExpression(forLoop.condition)
                      : builder.EmitConstantBool(true);
    if (needsReturnGuard) {
      condReg = CombineLoopCondition(condReg);
    }
    branchIdx = builder.currentInstruction;
    builder.EmitInstruction(OP_BRANCH, 0, condReg);
    bodyStart = builder.currentInstruction; // True target = body
  } else {
    bodyStart = builder.currentInstruction;
  }

  // Body - track loop depth for nested if-statement merge handling
  loopDepth++;
  PushLoopContext();
  if (!forLoop.body.IsNull()) {
    BindingScope bodyScope(*this);
    LowerStatement(forLoop.body);
  }
  loopDepth--;

  // Continue target = start of increment
  u32 continueTarget = builder.currentInstruction;
  LogPointerEvent(PointerEvent::CONTINUE);

  // Increment
  if (!forLoop.increment.IsNull()) {
    LowerStatement(forLoop.increment);
  }

  // Jump back to loop header
  u32 backEdgeIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_JUMP, 0, 0);
  program.metadata[backEdgeIdx] = loopHeader;

  // Always emit a dedicated merge block to avoid conflicts with subsequent
  // headers.
  u32 loopEnd = builder.currentInstruction; // NOP is the merge point
  builder.EmitInstruction(OP_NOP, 0, 0);

  // Patch break/skip jumps
  PopLoopContext(continueTarget, loopEnd);
  EndPointerLoop();

  // Patch branch: true = continue into body, false = exit loop
  if (hasBranch) {
    program.SetBranchTargets(branchIdx, bodyStart, loopEnd);

  }
  bool conditionHasControlFlow = false;
  if (hasBranch) {
    for (u32 i = loopHeader + 1; i < branchIdx; ++i) {
      if (IsTerminator(static_cast<OpCode>(program.opcodes[i]))) {
        conditionHasControlFlow = true;
        break;
      }
    }
  }
  // Keep a single ordinary header for straight-line conditions. A separate
  // loop header is needed only when evaluating the condition branches (or
  // when the source loop has no condition at all).
  u32 mergeInstruction = loopHeader;
  if (hasBranch && !conditionHasControlFlow) {
    program.opcodes[loopHeader] = OP_NOP;
    program.metadata[loopHeader] = 0;
    mergeInstruction = branchIdx;
  }
  program.structureInfo[mergeInstruction] =
      IRProgram::PackStructure(IRProgram::STRUCT_LOOP_HEADER, loopEnd);
  program.continueInfo[mergeInstruction] = continueTarget;

  // Restore outer scope — drops the iterator binding (and anything the
  // increment clause introduced) so subsequent references resolve to
  // shadowed outer variables with their original types.
  loopScope.Restore();

  if (hasBranch) {
    UnrollForCStyle(ref, checkpoint,
                    {loopHeader, branchIdx, bodyStart, continueTarget, backEdgeIdx, 0xFFFF});
  }
}

// Whether adding `step` to an iterator that just passed the loop condition
// can wrap it. A non-constant end may be anywhere in the iterator's range.
static bool RangeStepMayWrap(bool isUnsigned, bool inclusive, bool constantEnd,
                             u32 endBits, s64 step) {
    s64 lowest = isUnsigned ? 0 : INT32_MIN;
    s64 highest = isUnsigned ? s64(UINT32_MAX) : INT32_MAX;
    s64 end = isUnsigned ? s64(endBits) : s64(s32(endBits));
    if (step > 0) {
        s64 last = (constantEnd ? end : highest) - (inclusive ? 0 : 1);
        return last + step > highest;
    }
    s64 first = (constantEnd ? end : lowest) + (inclusive ? 0 : 1);
    return first + step < lowest;
}

inline void IRLowering::LowerForRange(NodeRef ref) {
    const ForRangeData& forLoop = ast->GetForRange(ref);
    UnrollCheckpoint checkpoint = BeginUnrollCandidate();
    BindingScope loopScope(*this);
    bool isUnsigned = IsExpressionUnsigned(forLoop.rangeEnd);
    CoreType iterType = isUnsigned ? CoreType::UINT : CoreType::INT;

    // A range captures its bounds and step once, in source order. In
    // particular, a body assignment to the original step variable cannot
    // change direction. Constants need no copy.
    auto capture = [&](u16 value) { return IR::IsConstant(value) ? value : CopyArgumentValue(value); };
    u16 start = forLoop.rangeStart.IsNull() ? EmitConstantInt(0) : LowerNonArrayExpression(forLoop.rangeStart);
    start = capture(ConvertRegisterToType(start, iterType));
    u16 end = capture(ConvertRegisterToType(LowerNonArrayExpression(forLoop.rangeEnd), iterType));
    u16 step = capture(forLoop.step.IsNull() ? EmitConstantInt(1) : LowerNonArrayExpression(forLoop.step));
    CoreType stepType = GetRegisterType(step);
    if (stepType != CoreType::INT && stepType != CoreType::UINT)
        ReportError("Error: range step must be an integer\n");

    auto binary = [&](OpCode op, u16 lhs, u16 rhs) {
        u16 result = AllocateRegister();
        SetRegisterType(result, CoreType::BOOL);
        builder.EmitInstruction(op, result, lhs, rhs);
        return result;
    };

    // A constant step fixes the direction here, so the condition and the
    // wraparound test check only that direction. With a constant end, the
    // wraparound test is often provably false (see below).
    u32 stepBits = 0;
    bool constantStep = IR::TryGetConstantInteger(&program, step, &stepBits);
    s64 stepValue = stepType == CoreType::UINT ? s64(stepBits) : s64(s32(stepBits));
    bool knownDirection = constantStep && stepValue != 0;
    u32 endBits = 0;
    bool constantEnd = IR::TryGetConstantInteger(&program, end, &endBits);
    bool mayWrap = !knownDirection ||
                   RangeStepMayWrap(isUnsigned, forLoop.inclusive, constantEnd, endBits, stepValue);

    u16 ascending = 0xFFFF;
    u16 descending = 0xFFFF;
    if (!knownDirection) {
        u16 zero = stepType == CoreType::UINT ? EmitConstantUint(0) : EmitConstantInt(0);
        ascending = binary(stepType == CoreType::UINT ? OP_UGT : OP_IGT, step, zero);
        descending = stepType == CoreType::UINT ? builder.EmitConstantBool(false)
                                                : binary(OP_ILT, step, zero);
    }
    u16 increment = ConvertRegisterToType(step, iterType);
    u16 iterReg = AllocateRegister();
    SetRegisterType(iterReg, iterType);
    builder.EmitInstruction(OP_STORE_REG, iterReg, start);
    u16 advanceValid = AllocateRegister();
    SetRegisterType(advanceValid, CoreType::BOOL);
    u32 advanceValidInit = builder.currentInstruction;
    builder.EmitInstruction(OP_STORE_REG, advanceValid, builder.EmitConstantBool(true));
    if (!forLoop.iteratorVar.IsNull()) {
        const IdentifierData& iter = ast->GetIdentifier(forLoop.iteratorVar);
        BindVariable(iter.name.nameHash, iterReg).initialized = true;
        program.registerNameHashes[iterReg] = iter.name.nameHash;
    }

    u32 loopHeader = builder.currentInstruction;
    OpCode belowOp = isUnsigned ? (forLoop.inclusive ? OP_ULE : OP_ULT)
                                : (forLoop.inclusive ? OP_ILE : OP_ILT);
    OpCode aboveOp = isUnsigned ? (forLoop.inclusive ? OP_UGE : OP_UGT)
                                : (forLoop.inclusive ? OP_IGE : OP_IGT);
    u16 inRange;
    if (knownDirection) {
        inRange = binary(stepValue > 0 ? belowOp : aboveOp, iterReg, end);
    } else {
        u16 forward = binary(OP_AND, ascending, binary(belowOp, iterReg, end));
        u16 backward = binary(OP_AND, descending, binary(aboveOp, iterReg, end));
        inRange = binary(OP_OR, forward, backward);
    }
    // Emitted even when the wraparound test looks unnecessary: the body may
    // still assign the iterator. Removed below if it doesn't.
    u32 guardIdx = builder.currentInstruction;
    u16 condReg = binary(OP_AND, inRange, advanceValid);
    if (inlineDepth > 0 && inlineReturnFlagReg != 0xFFFF)
        condReg = CombineLoopCondition(condReg);
    u32 branchIdx = builder.currentInstruction;
    builder.EmitInstruction(OP_BRANCH, 0, condReg);
    u32 bodyStart = builder.currentInstruction;
    loopDepth++;
    BeginPointerLoop();
    PushLoopContext();
    if (!forLoop.body.IsNull()) LowerStatement(forLoop.body);
    loopDepth--;

    u32 continueTarget = builder.currentInstruction;

    LogPointerEvent(PointerEvent::CONTINUE);
    // The bounds only rule out wraparound while the body leaves the iterator
    // alone: an assignment or a pointer to it could move it anywhere.
    bool bodyWritesIterator = program.registerStorageInfo[iterReg] != 0;
    for (u32 i = bodyStart; i < continueTarget && !bodyWritesIterator; i++) {
        bodyWritesIterator = program.destinations[i] == iterReg && program.opcodes[i] != OP_NOP;
    }
    bool guarded = mayWrap || bodyWritesIterator;

    u16 next = AllocateRegister();
    SetRegisterType(next, iterType);
    if (isUnsigned || !guarded) {
        builder.EmitInstruction(OP_IADD, next, iterReg, increment);
    } else {
        // Perform the addition as uint so C-like target optimizers cannot
        // assume signed overflow never occurs and remove the termination
        // check below.
        u16 unsignedIter = ConvertRegisterToType(iterReg, CoreType::UINT);
        u16 unsignedStep = ConvertRegisterToType(increment, CoreType::UINT);
        u16 unsignedNext = AllocateRegister();
        SetRegisterType(unsignedNext, CoreType::UINT);
        builder.EmitInstruction(OP_IADD, unsignedNext, unsignedIter, unsignedStep);
        builder.EmitInstruction(OP_U2I, next, unsignedNext);
    }
    if (guarded) {
        // Stop on wraparound, including inclusive ranges at INT/UINT boundaries.
        u16 valid;
        if (knownDirection) {
            OpCode advanced = stepValue > 0 ? (isUnsigned ? OP_UGT : OP_IGT)
                                            : (isUnsigned ? OP_ULT : OP_ILT);
            valid = binary(advanced, next, iterReg);
        } else {
            u16 forwardValid = binary(isUnsigned ? OP_UGT : OP_IGT, next, iterReg);
            u16 backwardValid = binary(isUnsigned ? OP_ULT : OP_ILT, next, iterReg);
            valid = binary(OP_OR, binary(OP_AND, ascending, forwardValid),
                           binary(OP_AND, descending, backwardValid));
        }
        builder.EmitInstruction(OP_STORE_REG, advanceValid, valid);
    } else {
        // The condition is the range test alone.
        program.opcodes[advanceValidInit] = OP_NOP;
        program.destinations[advanceValidInit] = 0;
        program.SetOperand(advanceValidInit, 0, 0xFFFF);
        program.opcodes[guardIdx] = OP_LOAD_REG;
        program.SetOperand(guardIdx, 0, inRange);
        program.SetOperand(guardIdx, 1, 0xFFFF);
    }
    builder.EmitInstruction(OP_STORE_REG, iterReg, next);
    u32 backEdgeIdx = builder.currentInstruction;
    builder.EmitInstruction(OP_JUMP, 0, 0);
    program.metadata[backEdgeIdx] = loopHeader;
    u32 loopEnd = builder.currentInstruction;
    builder.EmitInstruction(OP_NOP, 0, 0);
    PopLoopContext(continueTarget, loopEnd);
    EndPointerLoop();
    program.SetBranchTargets(branchIdx, bodyStart, loopEnd);
    program.structureInfo[branchIdx] = IRProgram::PackStructure(IRProgram::STRUCT_LOOP_HEADER, loopEnd);
    program.continueInfo[branchIdx] = continueTarget;
    loopScope.Restore();
    UnrollForRange(ref, checkpoint, {loopHeader, branchIdx, bodyStart, continueTarget, backEdgeIdx, iterReg},
                   iterType);
}

inline void IRLowering::LowerForCollection(NodeRef ref) {
  const ForCollectionData &forLoop = ast->GetForCollection(ref);

  BindingScope loopScope(*this);

  // The parser cannot know the length of every collection expression.
  // The bound register also covers parameters, fields and module constants.
  u16 collectionReg = LowerExpression(forLoop.collection);
  StructArrayValueInfo array{};
  u32 length = 0;
  if (GetArrayValue(collectionReg, &array)) {
    length = array.length;
  } else if (IR::IsRegister(collectionReg)) {
    u32 storage = program.registerStorageInfo[collectionReg];
    u32 index = storage >> IRProgram::STORAGE_BINDING_SHIFT;
    if ((storage & IRProgram::STORAGE_IS_SHARED) && index < program.sharedVarCount)
      length = program.sharedArraySizes[index];
  }
  if (!length) {
    ReportErrorAt(forLoop.collection, "Error: a collection loop requires a fixed-size array\n");
    return;
  }

  u16 indexReg = AllocateRegister();
  SetRegisterType(indexReg, CoreType::INT);
  builder.EmitInstruction(OP_STORE_REG, indexReg, EmitConstantInt(0));
  u16 lengthReg = EmitConstantInt(length);

  u32 loopHeader = builder.currentInstruction;

  // Condition: index < length
  u16 condReg = AllocateRegister();
  SetRegisterType(condReg, CoreType::BOOL); // Comparison result is BOOL
  builder.EmitInstruction(OP_ILT, condReg, indexReg, lengthReg);
  if (inlineDepth > 0 && inlineReturnFlagReg != 0xFFFF) {
    condReg = CombineLoopCondition(condReg);
  }

  u32 branchIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_BRANCH, 0, condReg);

  u32 bodyStart = builder.currentInstruction;

  u16 iterReg = EmitIndexedLoad(collectionReg, indexReg, NodeRef::Null());
  u32 nameHash;
  if (forLoop.iteratorVar.Type() == ASTNodeType::IDENTIFIER) {
    nameHash = ast->GetIdentifier(forLoop.iteratorVar).name.nameHash;
  } else if (forLoop.iteratorVar.Type() == ASTNodeType::VARIABLE_DECL) {
    const auto &decl = ast->GetVariableDecl(forLoop.iteratorVar);
    if (!decl.initializer.IsNull() || ResolveCoreTypeFromHash(decl.type.nameHash) != GetRegisterType(iterReg)) {
      ReportErrorAt(forLoop.iteratorVar, "Error: a collection iterator must match the element type and have no initializer\n");
      return;
    }
    nameHash = decl.name.nameHash;
  } else {
    ReportErrorAt(forLoop.iteratorVar, "Error: expected a collection iterator name\n");
    return;
  }
  auto &iterator = BindVariable(nameHash, iterReg);
  iterator.initialized = true;
  iterator.structHash = program.registerStructTypes[iterReg];
  program.registerNameHashes[iterReg] = nameHash;
  variableDepth[iterReg] = controlDepth;

  // Body - track loop depth for nested if-statement merge handling
  loopDepth++;
  BeginPointerLoop();
  PushLoopContext();
  if (!forLoop.body.IsNull()) {
    LowerStatement(forLoop.body);
  }
  loopDepth--;

  // Continue target = start of increment
  u32 continueTarget = builder.currentInstruction;
  LogPointerEvent(PointerEvent::CONTINUE);

  // Increment index
  builder.EmitInstruction(OP_IADD, indexReg, indexReg, EmitConstantInt(1));

  // Jump back to loop header
  u32 backEdgeIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_JUMP, 0, 0);
  program.metadata[backEdgeIdx] = loopHeader;

  // If inside an outer loop, emit NOP to create dedicated merge block
  // This prevents inner merge from conflicting with outer continue target
  // The merge point must be the NOP instruction itself
  u32 loopEnd = builder.currentInstruction; // NOP is the merge point
  builder.EmitInstruction(OP_NOP, 0, 0);

  // Patch break/skip jumps
  PopLoopContext(continueTarget, loopEnd);
  EndPointerLoop();

  // Patch branch: true = continue into body, false = exit loop
  program.SetBranchTargets(branchIdx, bodyStart, loopEnd);

  // Annotate loop structure
  program.structureInfo[branchIdx] =
      IRProgram::PackStructure(IRProgram::STRUCT_LOOP_HEADER, loopEnd);
  program.continueInfo[branchIdx] = continueTarget;
}

inline void IRLowering::LowerLoop(NodeRef ref) {
  const LoopData &loop = ast->GetLoop(ref);

  // If count is specified, this is a counted loop
  if (!loop.count.IsNull()) {
    u16 countReg = LowerNonArrayExpression(loop.count);
    u16 iterReg = AllocateRegister();
    SetRegisterType(iterReg, CoreType::INT); // Loop iterator is always INT
    builder.EmitInstruction(OP_STORE_REG, iterReg, EmitConstantInt(0));

    u32 loopHeader = builder.currentInstruction;

    // Check iter < count
    u16 condReg = AllocateRegister();
    SetRegisterType(condReg, CoreType::BOOL); // Comparison result is BOOL
    builder.EmitInstruction(OP_ILT, condReg, iterReg, countReg);
    if (inlineDepth > 0 && inlineReturnFlagReg != 0xFFFF) {
      condReg = CombineLoopCondition(condReg);
    }

    u32 branchIdx = builder.currentInstruction;
    builder.EmitInstruction(OP_BRANCH, 0, condReg);

    u32 bodyStart = builder.currentInstruction;

    // Body - track loop depth for nested if-statement merge handling
    loopDepth++;
    BeginPointerLoop();
    PushLoopContext();
    if (!loop.body.IsNull()) {
      LowerStatement(loop.body);
    }

    // Check until condition if present (early exit)
    u32 untilBranchIdx = 0;
    if (!loop.untilCondition.IsNull()) {
      u16 untilReg = LowerNonArrayExpression(loop.untilCondition);
      untilBranchIdx = builder.currentInstruction;
      builder.EmitInstruction(OP_BRANCH, 0, untilReg);
    }
    loopDepth--;

    // Continue target = start of increment
    u32 continueTarget = builder.currentInstruction;
    LogPointerEvent(PointerEvent::CONTINUE);

    // Increment
    builder.EmitInstruction(OP_IADD, iterReg, iterReg, EmitConstantInt(1));

    // Jump back to loop header
    u32 backEdgeIdx = builder.currentInstruction;
    builder.EmitInstruction(OP_JUMP, 0, 0);
    program.metadata[backEdgeIdx] = loopHeader;

    // If inside an outer loop, emit NOP to create dedicated merge block
    // This prevents inner merge from conflicting with outer continue target
    // The merge point must be the NOP instruction itself
    u32 loopEnd = builder.currentInstruction; // NOP is the merge point
    builder.EmitInstruction(OP_NOP, 0, 0);

    // Patch break/skip jumps
    PopLoopContext(continueTarget, loopEnd);
    EndPointerLoop();

    // Patch main loop branch: true = continue into body, false = exit loop
    program.SetBranchTargets(branchIdx, bodyStart, loopEnd);

    // Patch until branch if present: true = exit, false = continue
    if (!loop.untilCondition.IsNull()) {
      program.SetBranchTargets(untilBranchIdx, loopEnd, continueTarget);
    }

    // Annotate loop structure
    program.structureInfo[branchIdx] =
        IRProgram::PackStructure(IRProgram::STRUCT_LOOP_HEADER, loopEnd);
    program.continueInfo[branchIdx] = continueTarget;
  } else {
    // Infinite loop with until condition
    u32 loopHeader = builder.currentInstruction;

    // For infinite loops, we need a dummy branch at the header for SPIR-V
    // structure Use a constant true condition
    u16 trueReg = builder.EmitConstantBool(true);
    if (inlineDepth > 0 && inlineReturnFlagReg != 0xFFFF) {
      trueReg = CombineLoopCondition(trueReg);
    }
    u32 branchIdx = builder.currentInstruction;
    builder.EmitInstruction(OP_BRANCH, 0, trueReg);

    u32 bodyStart = builder.currentInstruction;

    // Body - track loop depth for nested if-statement merge handling
    loopDepth++;
    BeginPointerLoop();
    PushLoopContext();
    if (!loop.body.IsNull()) {
      LowerStatement(loop.body);
    }

    u32 untilBranchIdx = 0;
    if (!loop.untilCondition.IsNull()) {
      u16 untilReg = LowerNonArrayExpression(loop.untilCondition);
      untilBranchIdx = builder.currentInstruction;
      // Branch out if until condition is true
      builder.EmitInstruction(OP_BRANCH, 0, untilReg);
    }
    loopDepth--;

    // Continue target = back-edge
    u32 continueTarget = builder.currentInstruction;
    LogPointerEvent(PointerEvent::CONTINUE);

    // Jump back to loop header
    u32 backEdgeIdx = builder.currentInstruction;
    builder.EmitInstruction(OP_JUMP, 0, 0);
    program.metadata[backEdgeIdx] = loopHeader;

    // If inside an outer loop, emit NOP to create dedicated merge block
    // This prevents inner merge from conflicting with outer continue target
    // The merge point must be the NOP instruction itself
    u32 loopEnd = builder.currentInstruction; // NOP is the merge point
    builder.EmitInstruction(OP_NOP, 0, 0);

    // Patch break/skip jumps
    PopLoopContext(continueTarget, loopEnd);
    EndPointerLoop();

    // Patch header branch: always enters body (true=body, false=exit for
    // structure)
    program.SetBranchTargets(branchIdx, bodyStart, loopEnd);

    // Patch until branch if present
    if (!loop.untilCondition.IsNull()) {
      program.SetBranchTargets(untilBranchIdx, loopEnd, continueTarget);
    }

    // Annotate loop structure
    program.structureInfo[branchIdx] =
        IRProgram::PackStructure(IRProgram::STRUCT_LOOP_HEADER, loopEnd);
    program.continueInfo[branchIdx] = continueTarget;
  }
}

inline void IRLowering::LowerSwitch(NodeRef ref) {
  const SwitchData &sw = ast->GetSwitch(ref);

  // Returns false for a label that isn't an integer, bool or enum constant;
  // `outIsFloat` (if given) is then set when the label is a float constant.
  auto GetCaseLiteralValue = [&](NodeRef valueRef, s32 *outVal,
                                 bool *outIsFloat = nullptr) -> bool {
    auto noteFloat = [&](LiteralValue::Type type) {
      if (outIsFloat && type == LiteralValue::FLOAT) *outIsFloat = true;
    };
    // Negative case labels arrive as unary negation over a literal.
    if (valueRef.Type() == ASTNodeType::UNARY_OP) {
      const UnaryOpData &unary = ast->GetUnaryOp(valueRef);
      if (unary.op == UnaryOpType::NEGATE &&
          unary.operand.Type() == ASTNodeType::LITERAL) {
        const LiteralData &lit = ast->GetLiteral(unary.operand);
        if (lit.value.type == LiteralValue::INT) {
          *outVal = -static_cast<s32>(lit.value.intValue);
          return true;
        }
        if (lit.value.type == LiteralValue::UINT) {
          *outVal = -static_cast<s32>(lit.value.uintValue);
          return true;
        }
        noteFloat(lit.value.type);
      }
      return false;
    }

    if (valueRef.Type() == ASTNodeType::LITERAL) {
      const LiteralData &lit = ast->GetLiteral(valueRef);
      switch (lit.value.type) {
      case LiteralValue::INT:
        *outVal = static_cast<s32>(lit.value.intValue);
        return true;
      case LiteralValue::UINT:
        *outVal = static_cast<s32>(lit.value.uintValue);
        return true;
      case LiteralValue::BOOL:
        *outVal = lit.value.boolValue ? 1 : 0;
        return true;
      default:
        noteFloat(lit.value.type);
        return false;
      }
    }

    if (valueRef.Type() == ASTNodeType::IDENTIFIER) {
      const IdentifierData &ident = ast->GetIdentifier(valueRef);
      Symbol *sym = SymbolTable::LookupAny(
          const_cast<SymbolTableData *>(symbols), ident.name);
      if (sym) {
        if (sym->kind == SymbolKind::EVAL_CONSTANT) {
          const LiteralValue &val = symbols->evalConstants[sym->index];
          if (val.type == LiteralValue::INT) {
            *outVal = static_cast<s32>(val.intValue);
            return true;
          }
          if (val.type == LiteralValue::UINT) {
            *outVal = static_cast<s32>(val.uintValue);
            return true;
          }
          if (val.type == LiteralValue::BOOL) {
            *outVal = val.boolValue ? 1 : 0;
            return true;
          }
          noteFloat(val.type);
        } else if (sym->kind == SymbolKind::VARIABLE) {
          const VariableData &varData = symbols->variables[sym->index];
          if (varData.isConst) {
            const LiteralValue &val = varData.evalValue;
            if (val.type == LiteralValue::INT) {
              *outVal = static_cast<s32>(val.intValue);
              return true;
            }
            if (val.type == LiteralValue::UINT) {
              *outVal = static_cast<s32>(val.uintValue);
              return true;
            }
            if (val.type == LiteralValue::BOOL) {
              *outVal = val.boolValue ? 1 : 0;
              return true;
            }
            noteFloat(val.type);
          }
        }
      }
    }

    // Enum variant access: `EnumName.Variant` as a case label.
    if (valueRef.Type() == ASTNodeType::MEMBER_ACCESS) {
      const MemberAccessData &access = ast->GetMemberAccess(valueRef);
      if (access.object.Type() == ASTNodeType::IDENTIFIER) {
        const IdentifierData &objIdent = ast->GetIdentifier(access.object);
        Symbol *enumSym = SymbolTable::LookupAny(
            const_cast<SymbolTableData *>(symbols), objIdent.name);
        if (enumSym && (enumSym->kind == SymbolKind::CUSTOM_TYPE ||
                        enumSym->kind == SymbolKind::ENUM_SYMBOL)) {
          const EnumData &enumData = symbols->enums[enumSym->index];
          for (u32 v = 0; v < enumData.variants.count; v++) {
            if (enumData.variants[v].name.nameHash ==
                access.member.nameHash) {
              *outVal = static_cast<s32>(enumData.variants[v].value);
              return true;
            }
          }
        }
      }
    }
    return false;
  };

  // Count case arms and total values (each arm can have multiple values)
  u32 caseArmCount = sw.cases.count;
  bool hasDefault = !sw.defaultCase.IsNull();

  // Count total case values across all arms for array sizing
  u32 totalCaseValues = 0;
  for (u32 i = 0; i < caseArmCount; i++) {
    NodeRef caseRef = sw.cases[i];
    const SwitchCaseData &caseData = ast->GetSwitchCase(caseRef);
    if (!caseData.isDefault) {
      totalCaseValues += caseData.values.count;
    }
  }

  // First pass: collect all case values for jump table analysis
  s32 minCase = INT32_MAX;
  s32 maxCase = INT32_MIN;
  for (u32 i = 0; i < caseArmCount; i++) {
    NodeRef caseRef = sw.cases[i];
    const SwitchCaseData &caseData = ast->GetSwitchCase(caseRef);

    if (!caseData.isDefault) {
      for (u32 v = 0; v < caseData.values.count; v++) {
        NodeRef valueRef = caseData.values[v];
        s32 caseVal = 0;
        bool isFloat = false;
        if (!GetCaseLiteralValue(valueRef, &caseVal, &isFloat)) {
          ReportErrorAt(valueRef,
                        isFloat
                            ? "Error: switch case values must be int, uint or "
                              "enum constants, got float\n"
                            : "Error: switch case values must be "
                              "compile-time literals\n");
          return;
        }
        minCase = (caseVal < minCase) ? caseVal : minCase;
        maxCase = (caseVal > maxCase) ? caseVal : maxCase;
      }
    }
  }

  // If variant specialization (or another compile-time substitution) reduced
  // the selector to a literal value, lower only the matching arm. Keep the body
  // under switchDepth so `break` inside a case keeps the existing switch rules.
  s32 selectorVal = 0;
  if (GetCaseLiteralValue(sw.expression, &selectorVal)) {
    NodeRef selectedCase = NodeRef::Null();
    u32 matchingCaseArms = 0;

    for (u32 i = 0; i < caseArmCount; i++) {
      NodeRef caseRef = sw.cases[i];
      const SwitchCaseData &caseData = ast->GetSwitchCase(caseRef);

      if (caseData.isDefault) continue;

      bool armMatches = false;
      for (u32 v = 0; v < caseData.values.count; v++) {
        s32 caseVal = 0;
        if (!GetCaseLiteralValue(caseData.values[v], &caseVal)) {
          ReportError(
              "Error: switch case values must be compile-time literals\n");
          return;
        }
        if (caseVal == selectorVal) {
          armMatches = true;
        }
      }

      if (armMatches) {
        selectedCase = caseRef;
        matchingCaseArms++;
      }
    }

    if (matchingCaseArms > 1) {
      ReportError(
          "Error: switch selector resolves to multiple case arms\n");
      return;
    }

    NodeRef selectedBody = NodeRef::Null();
    if (selectedCase.IsValid()) {
      selectedBody = ast->GetSwitchCase(selectedCase).body;
    } else if (hasDefault) {
      selectedBody = ast->GetSwitchCase(sw.defaultCase).body;
    }

    if (selectedBody.IsValid()) {
      switchDepth++;
      LowerStatement(selectedBody);
      switchDepth--;
    }
    return;
  }

  // Determine if we should use a jump table
  // Jump table is efficient when density >= 50% and range is reasonable
  s32 range = (totalCaseValues > 0) ? (maxCase - minCase + 1) : 0;
  bool useJumpTable = (totalCaseValues >= 3) && (range <= 256) &&
                      (static_cast<u32>(range) <= totalCaseValues * 2);
  (void)useJumpTable; // For future optimization - currently always use linear

  // Lower switch expression. OpSwitch takes a scalar integer selector; a
  // compile-time bool (e.g. a bool variant) was already pruned above, so any
  // other type would only fail SPIR-V validation.
  size_t diagnosticsBefore = diagnostics.size();
  u16 exprReg = LowerNonArrayExpression(sw.expression);
  CoreType selectorType = GetRegisterType(exprReg);
  if (diagnostics.size() == diagnosticsBefore &&
      selectorType != CoreType::INT && selectorType != CoreType::UINT &&
      selectorType != CoreType::ENUM) {
    // Scalar and vector CoreType names are the source spelling in upper case.
    std::string typeName = CoreTypeToString(selectorType);
    for (char &c : typeName) c = static_cast<char>(tolower(c));
    char msg[256];
    snprintf(msg, sizeof(msg),
             "Error: switch selector must be an int, uint or enum value, got %s\n",
             typeName.c_str());
    ReportErrorAt(sw.expression, msg);
    return;
  }

  // Emit the switch instruction
  u32 switchIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_SWITCH, 0, exprReg);
  // metadata will point to switch data index
  program.metadata[switchIdx] = program.switchCount;

  // Record switch ID and reserve case data range up-front (nested switches
  // rely on this)
  u32 switchId = program.switchCount++;
  program.switchInstructionIndices[switchId] = switchIdx;

  // Get offset for case values in flattened arrays
  u32 caseOffset = program.switchCaseOffsets[switchId];
  program.switchCaseOffsets[switchId + 1] = caseOffset + totalCaseValues;

  // Emit case bodies and collect targets. Track switch nesting so that a
  // `break` in a case body (a no-op here; cases already jump to the merge)
  // is not reported as "break outside of a loop".
  u32 *caseTargets = (u32 *)alloca(caseArmCount * sizeof(u32));
  u32 *caseJumps = (u32 *)alloca(caseArmCount * sizeof(u32));

  switchDepth++;
  LogPointerEvent(PointerEvent::BRANCH_BEGIN);
  controlDepth++;
  for (u32 i = 0; i < caseArmCount; i++) {
    NodeRef caseRef = sw.cases[i];
    const SwitchCaseData &caseData = ast->GetSwitchCase(caseRef);
    LogPointerEvent(PointerEvent::ARM);

    caseTargets[i] = builder.currentInstruction;

    // Lower case body
    if (!caseData.body.IsNull()) {
      LowerStatement(caseData.body);
    }

    // Emit jump to merge point (will patch later)
    caseJumps[i] = builder.currentInstruction;
    builder.EmitInstruction(OP_JUMP, 0, 0);
  }

  // Emit default case if present
  u32 defaultTarget = builder.currentInstruction;
  u32 defaultJumpIdx = 0;
  if (hasDefault) {
    const SwitchCaseData &defaultData = ast->GetSwitchCase(sw.defaultCase);
    LogPointerEvent(PointerEvent::ARM);
    if (!defaultData.body.IsNull()) {
      LowerStatement(defaultData.body);
    }
    // Jump to merge point
    defaultJumpIdx = builder.currentInstruction;
    builder.EmitInstruction(OP_JUMP, 0, 0);
  }
  controlDepth--;
  LogPointerEvent(PointerEvent::BRANCH_END, !hasDefault);
  switchDepth--;

  u32 mergePoint = builder.currentInstruction;
  if (loopDepth > 0) {
    // Keep switch merge inside loop body, distinct from loop continue/merge
    // targets.
    builder.EmitInstruction(OP_NOP, 0, 0, 0);
  }

  // Patch all case jumps to merge point
  for (u32 i = 0; i < caseArmCount; i++) {
    program.metadata[caseJumps[i]] = mergePoint;
  }
  if (defaultJumpIdx != 0) {
    program.metadata[defaultJumpIdx] = mergePoint;
  }

  // Store case data in IR program - each value maps to its arm's target
  u32 valueIdx = 0;
  for (u32 i = 0; i < caseArmCount; i++) {
    NodeRef caseRef = sw.cases[i];
    const SwitchCaseData &caseData = ast->GetSwitchCase(caseRef);

    if (!caseData.isDefault) {
      // Each value in this arm maps to the same target
      for (u32 v = 0; v < caseData.values.count; v++) {
        NodeRef valueRef = caseData.values[v];
        s32 caseVal = 0;
        if (!GetCaseLiteralValue(valueRef, &caseVal)) {
          ReportError(
              "Error: switch case values must be compile-time literals\n");
          return;
        }
        program.switchCaseValues[caseOffset + valueIdx] = caseVal;
        program.switchCaseTargets[caseOffset + valueIdx] = caseTargets[i];
        valueIdx++;
      }
    }
  }

  program.switchDefaultTargets[switchId] =
      hasDefault ? defaultTarget : mergePoint;

  // Annotate switch structure for SPIR-V
  program.structureInfo[switchIdx] =
      IRProgram::PackStructure(IRProgram::STRUCT_SWITCH_HEADER, mergePoint);
}

// ============= Inlined early returns =============

inline bool IRLowering::HasTrailingReturn(NodeRef ref) const {
    switch (ref.Type()) {
        case ASTNodeType::RETURN:
            return true;
        case ASTNodeType::BLOCK: {
            const BlockData& block = ast->GetBlock(ref);
            return block.statements.count > 0 &&
                   HasTrailingReturn(block.statements[block.statements.count - 1]);
        }
        case ASTNodeType::IF_STATEMENT: {
            const BlockData& block = ast->GetBlock(ref);
            return block.statements.count > 2 &&
                   HasTrailingReturn(block.statements[1]) &&
                   HasTrailingReturn(block.statements[2]);
        }
        default:
            return false;
    }
}

inline bool IRLowering::LowerIfWithEarlyReturn(NodeRef ifRef,
                                               const BlockData& block,
                                               u32 restFirst) {
    const BlockData& ifBlock = ast->GetBlock(ifRef);
    if (ifBlock.statements.count < 2) return false;
    bool thenReturns = HasTrailingReturn(ifBlock.statements[1]);
    bool elseReturns = ifBlock.statements.count > 2 &&
                       HasTrailingReturn(ifBlock.statements[2]);
    // Both returning leaves the rest unreachable; the flag guard handles it.
    if (thenReturns == elseReturns) return false;

    SourceNodeGuard sourceGuard(builder, ifRef);
    LowerIfWithRest(ifRef, &block, restFirst, elseReturns);
    return true;
}

inline void IRLowering::DropUnreadReturnFlag(u32 firstInstruction) {
    if (inlineReturnFlagReads != 0) return;
    for (u32 i = firstInstruction; i < builder.currentInstruction; i++) {
        if (program.opcodes[i] == OP_STORE_REG &&
            program.destinations[i] == inlineReturnFlagReg) {
            program.opcodes[i] = OP_NOP;
            program.destinations[i] = 0;
            for (u32 j = 0; j < 4; j++) program.SetOperand(i, j, 0xFFFF);
        }
    }
}

inline void IRLowering::LowerIfStatement(NodeRef ref) {
    LowerIfWithRest(ref, nullptr, 0, false);
}

inline void IRLowering::LowerIfWithRest(NodeRef ref, const BlockData *rest,
                                        u32 restFirst, bool restInThen) {
  const BlockData &block = ast->GetBlock(ref);
  if (block.statements.count < 2)
    return;

    // @branch asks for a real branch that a wave skips when no lane takes it.
    // AMD's compiler turns an if into selects whenever everything inside can
    // be evaluated unconditionally, and DontFlatten alone doesn't stop it (a
    // ray tracer's sphere tests: 6.8 vs 5.4 ms). A read inside a branch, and
    // a value stored to memory on one side only, can't be: so && and || in
    // the condition and body branch on every operand, and the SPIR-V backend
    // keeps the values merged here in memory (see PlanPhiVariables). Both
    // only with ENFORCE_BRANCH_HINTS; the hint itself is always emitted.
    SelectionHint hint = ast->GetSelectionHint(ref);
    bool outerShortCircuitAll = shortCircuitAll;
    if (hint == SelectionHint::Branch &&
        Optimizations::IsEnabled(optimizations, OptimizationId::ENFORCE_BRANCH_HINTS)) {
        shortCircuitAll = true;
    }

  // The rest runs after its branch; guard it if that branch may have
  // returned (e.g. from inside a loop). It isn't part of this if's body.
  auto lowerBranchAndRest = [&](NodeRef branch) {
      u32 returnCountBefore = inlineReturnCounter;
      if (!branch.IsNull()) LowerStatement(branch);
      bool bodyShortCircuitAll = shortCircuitAll;
      shortCircuitAll = outerShortCircuitAll;
      if (inlineReturnCounter != returnCountBefore) {
          LowerStatementsWithReturnGuard(*rest, restFirst);
      } else {
          LowerStatements(*rest, restFirst, true);
      }
      shortCircuitAll = bodyShortCircuitAll;
  };

  u16 condReg = LowerNonArrayExpression(block.statements[0]);

  // Emit branch - targets will be patched after we know where blocks end
  u32 branchIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_BRANCH, 0, condReg, 0, 0);

  // True target is immediately after the branch
  u32 trueTarget = builder.currentInstruction;

  // Lower true branch
  LogPointerEvent(PointerEvent::BRANCH_BEGIN);
  LogPointerEvent(PointerEvent::ARM);
  controlDepth++;
  if (rest && restInThen) {
    lowerBranchAndRest(block.statements[1]);
  } else {
    LowerStatement(block.statements[1]);
  }
  controlDepth--;

  bool restInElse = rest && !restInThen;
  u32 jumpOverElseIdx = 0;
  if (block.statements.count > 2 || restInElse) {
    jumpOverElseIdx = builder.currentInstruction;
    builder.EmitInstruction(OP_JUMP, 0, 0, 0);
  }

  // False target (else block or merge point if no else)
  u32 falseTarget = builder.currentInstruction;

  bool needMergePad = true;
  LogPointerEvent(PointerEvent::ARM);  // The else arm, empty without one
  controlDepth++;
  if (restInElse) {
    lowerBranchAndRest(block.statements.count > 2 ? block.statements[2]
                                                  : NodeRef::Null());
  } else if (block.statements.count > 2) {
    LowerStatement(block.statements[2]);

    // If the else block was an if statement and ended at the same instruction
    // as our merge point would be, emit a NOP to separate merge points
    // This ensures nested if-else chains have distinct merge blocks
    if (block.statements[2].Type() == ASTNodeType::IF_STATEMENT) {
      // The inner if's merge is at currentInstruction
      // We need our merge to be at a DIFFERENT instruction
      // Emit a NOP that will become our distinct merge point
      needMergePad = true;
    }
  } else if (loopDepth > 0) {
    // SPIR-V structured control flow rule: A selection merge block cannot
    // be the same as a loop's continue target. When we're inside a loop
    // and the if-statement has no else clause, the merge point would
    // naturally fall into the continue block. Emit a NOP to create a
    // distinct merge block that will then branch to the continue target.
    needMergePad = true;
  }
  controlDepth--;
  LogPointerEvent(PointerEvent::BRANCH_END);

  // Set merge point to current instruction (NOP location if we emit one)
  u32 mergePoint = builder.currentInstruction;
  if (needMergePad) {
    builder.EmitInstruction(OP_NOP, 0, 0, 0);
  }

  // Patch branch: true = enter then-block, false = else/merge
  program.SetBranchTargets(branchIdx, trueTarget, falseTarget);

  // ANNOTATE: This branch instruction is an if-header, merge at mergePoint
  program.structureInfo[branchIdx] =
      IRProgram::PackStructure(IRProgram::STRUCT_IF_HEADER, mergePoint);
    if (hint == SelectionHint::Branch) {
        program.structureInfo[branchIdx] |= IRProgram::STRUCT_HINT_BRANCH;
    } else if (hint == SelectionHint::Flatten) {
        program.structureInfo[branchIdx] |= IRProgram::STRUCT_HINT_FLATTEN;
    }
    shortCircuitAll = outerShortCircuitAll;

  // Patch jump over else to go to merge point
  if (jumpOverElseIdx != 0) {
    program.metadata[jumpOverElseIdx] = mergePoint;
  }
}

inline void IRLowering::LowerReturn(NodeRef ref) {
  // Return reuses AssignmentData (target unused, value is return expr)
  const AssignmentData &ret = ast->GetAssignment(ref);
  bool inlineReturn = (inlineDepth > 0 && inlineReturnReg != 0xFFFF &&
                       inlineReturnFlagReg != 0xFFFF);
  if (!ret.value.IsNull()) {
    LowerReturnValue(ret.value);
  } else {
    if (inlineReturn) {
      u16 trueConst = builder.EmitConstantBool(true);
      builder.EmitInstruction(OP_STORE_REG, inlineReturnFlagReg, trueConst);
      inlineReturnCounter++;
    } else {
      builder.EmitInstruction(OP_RET, 0, 0);
    }
  }
}

inline void IRLowering::LowerReturnValue(NodeRef valueNode, u16 valueReg) {
  bool inlineReturn = (inlineDepth > 0 && inlineReturnReg != 0xFFFF &&
                       inlineReturnFlagReg != 0xFFFF);
  {
    if (valueReg == 0xFFFF) valueReg = LowerExpression(valueNode);
    if (inlineReturn)
      CheckStoreShape(valueNode, valueReg, inlineReturnType, inlineReturnStructHash);

    // If we're inlining a function, store to the return register instead of
    // emitting OP_RET
    if (inlineReturn) {
      builder.EmitInstruction(OP_STORE_REG, inlineReturnReg, valueReg);
      // Copy the type info to the return register
      CoreType valueType = GetRegisterType(valueReg);
      if (valueType != CoreType::INVALID) {
        SetRegisterType(inlineReturnReg, valueType);
      }
      if ((valueType == CoreType::CUSTOM || valueType == CoreType::ENUM) &&
          inlineReturnReg < MAX_REGISTERS && valueReg < MAX_REGISTERS) {
        u32 structHash = program.registerStructTypes[valueReg];
        if (structHash != 0) {
          program.registerStructTypes[inlineReturnReg] = structHash;
        }
      }
      u16 trueConst = builder.EmitConstantBool(true);
      builder.EmitInstruction(OP_STORE_REG, inlineReturnFlagReg, trueConst);
      inlineReturnCounter++;
    } else {
      builder.EmitInstruction(OP_RET, valueReg, 0);
    }
  }
}

inline u16 IRLowering::EnsureBoolCondition(u16 condReg) {
  CoreType condType = GetRegisterType(condReg);
  if (condType == CoreType::BOOL) {
    return condReg;
  }

  u16 boolReg = AllocateRegister();
  SetRegisterType(boolReg, CoreType::BOOL);

  if (mask(condType) & TypeMasks::FLOAT_TYPES) {
    u16 zero = builder.EmitConstant(0.0f);
    builder.EmitInstruction(OP_FNE, boolReg, condReg, zero);
  } else if (mask(condType) & TypeMasks::UINT_TYPES) {
    u16 zero = EmitConstantUint(0);
    builder.EmitInstruction(OP_INE, boolReg, condReg, zero);
  } else {
    u16 zero = EmitConstantInt(0);
    builder.EmitInstruction(OP_INE, boolReg, condReg, zero);
  }

  return boolReg;
}

inline u16 IRLowering::CombineLoopCondition(u16 condReg) {
  if (inlineDepth == 0 || inlineReturnFlagReg == 0xFFFF) {
    return condReg;
  }

  u16 boolCond = EnsureBoolCondition(condReg);
  u16 notReturn = AllocateRegister();
  builder.EmitInstruction(OP_NOT, notReturn, inlineReturnFlagReg);
  inlineReturnFlagReads++;
  SetRegisterType(notReturn, CoreType::BOOL);

  u16 combined = AllocateRegister();
  builder.EmitInstruction(OP_AND, combined, boolCond, notReturn);
  SetRegisterType(combined, CoreType::BOOL);
  return combined;
}


} // namespace BWSL::IR
