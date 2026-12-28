// Part of the header-only IRLowering implementation. Include via bwsl_ir_lowering.h only.
#pragma once
#include "bwsl_ir_lowering.h"

namespace BWSL::IR {

inline void IRLowering::LowerStatement(NodeRef ref) {
    if (loweringStopped) return;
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
    LowerExpression(ref, ExpressionUse::Statement);
    break;
  case ASTNodeType::BREAK_STATEMENT:
    LowerBreak(ref);
    break;
  case ASTNodeType::SKIP_STATEMENT:
    LowerSkip(ref);
    break;
  case ASTNodeType::DISCARD_STATEMENT:
    // A helper's stage is only known at its call site.
    if (currentStage != ShaderStage::Fragment) {
      ReportErrorAt(ref, "Error: discard is only available in fragment shaders\n");
    } else {
      builder.EmitInstruction(OP_DISCARD, 0, 0);
    }
    break;
  default:
    // Other expression statements
    LowerExpression(ref);
    break;
  }
  if (builder.floatConstantLimitExceeded && !loweringStopped) {
    StopLoweringAt(ref, "Float constant limit exceeded (16384 values). Split or simplify the shader.\n");
  }
}

inline void IRLowering::LowerStatements(const BlockData& block, u32 first,
                                        bool guardReturns) {
    for (u32 i = first; i < block.statements.count && !loweringStopped; i++) {
        NodeRef statement = block.statements[i];
        bool hasRest = i + 1 < block.statements.count;
        bool guardBreaks = currentSwitchArm && currentSwitchArm->exitFlag != IR::UnusedOperand;
        if (guardReturns && hasRest && !guardBreaks &&
            statement.Type() == ASTNodeType::IF_STATEMENT &&
            LowerIfWithEarlyReturn(statement, block, i + 1)) {
            return;
        }
        u32 returnCountBefore = inlineReturnCounter;
        u32 breakCountBefore = guardBreaks ? currentSwitchArm->exits : 0;
        LowerStatement(statement);
        bool mayReturn = guardReturns && inlineReturnCounter != returnCountBefore;
        bool mayBreak = guardBreaks && currentSwitchArm->exits != breakCountBefore;
        if (hasRest && (mayReturn || mayBreak)) {
            LowerStatementsWithExitGuard(block, i + 1, mayReturn, mayBreak);
            return;
        }
    }
}

inline void IRLowering::LowerStatementsWithExitGuard(const BlockData &block, u32 first,
                                                     bool onReturn, bool onBreak) {
  u16 stop = onBreak ? currentSwitchArm->exitFlag : inlineReturnFlagReg;
  if (onReturn) {
    inlineReturnFlagReads++;
    if (onBreak) {
      stop = AllocateRegister();
      SetRegisterType(stop, CoreType::BOOL);
      builder.EmitInstruction(OP_OR, stop, inlineReturnFlagReg, currentSwitchArm->exitFlag);
    }
  }
  u32 branchIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_BRANCH, 0, stop, 0, 0);

  u32 falseTarget = builder.currentInstruction;
  LogPointerEvent(PointerEvent::BRANCH_BEGIN);
  LogPointerEvent(PointerEvent::ARM);
  controlDepth++;
  LowerStatements(block, first, inlineDepth > 0 && inlineReturnFlagReg != IR::UnusedOperand);
  controlDepth--;
  LogPointerEvent(PointerEvent::BRANCH_END, true);

  u32 mergePoint = builder.currentInstruction;
  builder.EmitInstruction(OP_NOP, 0, 0);

  program.SetBranchTargets(branchIdx, mergePoint, falseTarget);
  program.structureInfo[branchIdx] =
      IRProgram::PackStructure(IRProgram::STRUCT_IF_HEADER, mergePoint);
}

inline void IRLowering::LowerBreak(NodeRef ref) {
  if (loopExitStarts.count == callerLoopDepth) {
    if (!currentSwitchArm) {
      ReportErrorAt(ref, "Error: 'break' outside of a loop or switch\n");
    } else if (currentSwitchArm->exitFlag != IR::UnusedOperand) {
      builder.EmitInstruction(OP_STORE_REG, currentSwitchArm->exitFlag, builder.EmitConstantBool(true));
      currentSwitchArm->exits++;
    }
    return;
  }
  if (InPointerLoop())
    pointerEvents.Push(pool, {PointerEvent::BREAK, false, 0, 0, 0, NodeRef::Null()});
  u32 jumpIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_JUMP, 0, 0);
  loopExits.Push(pool, {jumpIdx, false});
}

inline void IRLowering::LowerSkip(NodeRef ref) {
  // Emit jump to continue target (will be patched when continue target is
  // known)
  if (loopExitStarts.count == callerLoopDepth) {
    ReportErrorAt(ref, "Error: 'skip' outside of a loop\n");
    return;
  }
  if (InPointerLoop())
    pointerEvents.Push(pool, {PointerEvent::SKIP, false, 0, 0, 0, NodeRef::Null()});
  u32 jumpIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_JUMP, 0, 0);
  loopExits.Push(pool, {jumpIdx, true});
}

inline void IRLowering::PushLoopContext() {
  loopExitStarts.Push(pool, loopExits.count);
}

inline void IRLowering::PopLoopContext(u32 continueTarget, u32 breakTarget) {
  const u32 start = loopExitStarts.Back();
  loopExitStarts.Pop();
  for (u32 i = start; i < loopExits.count; i++) {
    const LoopExit &exit = loopExits[i];
    program.metadata[exit.instruction] = exit.isSkip ? continueTarget : breakTarget;
  }
  loopExits.count = start;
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
                      ? EnsureBoolCondition(LowerNonArrayExpression(forLoop.condition), forLoop.condition)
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
    // Capture the bounds and step in source order. The actual lowered
    // endpoint determines the type of an unannotated iterator, including for
    // conditional expressions, function results and indexed values.
    auto capture = [&](u16 value) { return IR::IsConstant(value) ? value : CopyArgumentValue(value); };
    auto integer = [&](NodeRef expr, const char* message, u16& result) {
        const size_t before = diagnostics.size();
        result = LowerNonArrayExpression(expr);
        if (diagnostics.size() != before) return false;
        CoreType type = GetRegisterType(result);
        if (type == CoreType::INT || type == CoreType::UINT) return true;
        ReportErrorAt(expr, message);
        return false;
    };
    u16 start, end, step;
    if (forLoop.rangeStart.IsNull()) start = EmitConstantInt(0);
    else if (!integer(forLoop.rangeStart, "Error: range start must be an integer\n", start)) return;
    start = capture(start);
    if (!integer(forLoop.rangeEnd, "Error: range end must be an integer\n", end)) return;
    const CoreType iterType = forLoop.IteratorType(*ast, GetRegisterType(end));
    const bool isUnsigned = iterType == CoreType::UINT;
    start = ConvertRegisterToType(start, iterType);
    end = capture(ConvertRegisterToType(end, iterType));
    if (forLoop.step.IsNull()) step = EmitConstantInt(1);
    else if (!integer(forLoop.step, "Error: range step must be an integer\n", step)) return;
    step = capture(step);
    CoreType stepType = GetRegisterType(step);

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
        const u32 name = forLoop.IteratorName(*ast).nameHash;
        BindVariable(name, iterReg).initialized = true;
        program.registerNameHashes[iterReg] = name;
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
  u16 collectionReg = LowerExpression(forLoop.collection, ExpressionUse::Collection);
  StructArrayValueInfo array{};
  u32 length = 0;
  bool uniformArray = false;
  if (GetArrayValue(collectionReg, &array)) {
    length = array.length;
  } else if (IR::IsRegister(collectionReg)) {
    u32 storage = program.registerStorageInfo[collectionReg];
    u32 index = storage >> IRProgram::STORAGE_BINDING_SHIFT;
    if ((storage & IRProgram::STORAGE_IS_SHARED) && index < program.sharedVarCount)
      length = program.sharedArraySizes[index];
    else if ((storage & IRProgram::STORAGE_IS_UNIFORM_ARRAY) && index < 32) {
      uniformArray = true;
      length = program.uniformArrayLengths[index];
    }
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
  if (uniformArray && GetRegisterType(iterReg) == CoreType::CUSTOM) {
    // A uniform struct load may still denote its std140 address. Materialize
    // a local copy before taking field pointers or modifying the iterator.
    const u16 element = iterReg;
    iterReg = AllocateRegister();
    if (iterReg >= MAX_REGISTERS) return;
    SetRegisterType(iterReg, GetRegisterType(element));
    program.registerStructTypes[iterReg] = program.registerStructTypes[element];
    builder.EmitInstruction(OP_STORE_REG, iterReg, element);
  }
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
  const bool counted = loop.count.IsValid();
  const bool hasUntil = loop.untilCondition.IsValid();
  bool unsignedCount = false;
  u16 count = IR::UnusedOperand;
  u16 counter = IR::UnusedOperand;
  if (counted) {
    count = LowerNonArrayExpression(loop.count);
    CoreType type = GetRegisterType(count);
    if (type != CoreType::INT && type != CoreType::UINT) {
      ReportErrorAt(loop.count, "Error: a loop count must be an int or uint scalar\n");
      return;
    }
    // A named count may change in the body. The loop bound is its value
    // on entry, just like the captured end of a range.
    if (IR::IsRegister(count) && program.registerNameHashes[count])
      count = CopyArgumentValue(count);
    unsignedCount = type == CoreType::UINT;
    counter = AllocateRegister();
    SetRegisterType(counter, type);
    builder.EmitInstruction(OP_STORE_REG, counter,
                            unsignedCount ? EmitConstantUint(0) : EmitConstantInt(0));
  }

  u32 loopHeader = builder.currentInstruction;
  u16 condition = builder.EmitConstantBool(true);
  if (counted) {
    condition = AllocateRegister();
    SetRegisterType(condition, CoreType::BOOL);
    builder.EmitInstruction(unsignedCount ? OP_ULT : OP_ILT, condition, counter, count);
  }
  condition = CombineLoopCondition(condition);
  u32 branch = builder.currentInstruction;
  builder.EmitInstruction(OP_BRANCH, 0, condition);
  u32 bodyStart = builder.currentInstruction;

  loopDepth++;
  BeginPointerLoop();
  PushLoopContext();
  u32 returnsBeforeBody = inlineReturnCounter;
  if (loop.body.IsValid()) LowerStatement(loop.body);

  // An inlined return exits without evaluating an effectful post-condition.
  const bool guardUntil = hasUntil && inlineReturnFlagReg != IR::UnusedOperand &&
                          inlineReturnCounter != returnsBeforeBody;
  u32 returnBranch = builder.currentInstruction;
  if (guardUntil) {
    builder.EmitInstruction(OP_BRANCH, 0, inlineReturnFlagReg);
    inlineReturnFlagReads++;
  }

  // Both fallthrough and skip run the post-condition. A break jumps
  // directly to the merge. The counter is private to the loop.
  u32 continueTarget = builder.currentInstruction;
  LogPointerEvent(PointerEvent::CONTINUE);
  if (counted)
    builder.EmitInstruction(OP_IADD, counter, counter,
                            unsignedCount ? EmitConstantUint(1) : EmitConstantInt(1));

  u32 backEdge;
  if (hasUntil) {
    u16 stop = LowerNonArrayExpression(loop.untilCondition);
    if (!(mask(GetRegisterType(stop)) & TypeMasks::SCALAR_TYPES)) {
      ReportErrorAt(loop.untilCondition, "Error: an until condition must be a scalar\n");
      stop = builder.EmitConstantBool(true);
    }
    stop = EnsureBoolCondition(stop, loop.untilCondition);
    backEdge = builder.currentInstruction;
    builder.EmitInstruction(OP_BRANCH, 0, stop);
  } else {
    backEdge = builder.currentInstruction;
    builder.EmitInstruction(OP_JUMP, 0, 0);
    program.metadata[backEdge] = loopHeader;
  }
  loopDepth--;

  u32 loopEnd = builder.currentInstruction;
  builder.EmitInstruction(OP_NOP, 0, 0);
  PopLoopContext(continueTarget, loopEnd);
  EndPointerLoop();
  program.SetBranchTargets(branch, bodyStart, loopEnd);
  if (guardUntil) program.SetBranchTargets(returnBranch, loopEnd, continueTarget);
  if (hasUntil) program.SetBranchTargets(backEdge, loopEnd, loopHeader);
  program.structureInfo[branch] =
      IRProgram::PackStructure(IRProgram::STRUCT_LOOP_HEADER, loopEnd);
  program.continueInfo[branch] = continueTarget;
}

inline void IRLowering::LowerSwitchArm(NodeRef body) {
  if (body.IsNull()) return;
  if (loopExitStarts.count > callerLoopDepth) {
    // Inside a loop both break and skip refer to that loop.
    LowerStatement(body);
    return;
  }

  // Arms do not fall through. A final break is already implicit. Only
  // allocate a flag when a break can bypass a suffix of the arm. Nested
  // loops and switches have their own exits.
  auto needsFlag = [&](auto &&visit, NodeRef node, bool hasRest) -> bool {
    if (node.Type() == ASTNodeType::BREAK_STATEMENT) return hasRest;
    const bool isIf = node.Type() == ASTNodeType::IF_STATEMENT;
    if (!isIf && node.Type() != ASTNodeType::BLOCK) return false;
    const auto &statements = ast->GetBlock(node).statements;
    for (u32 i = isIf ? 1 : 0; i < statements.count; ++i) {
      if (visit(visit, statements[i], hasRest || (!isIf && i + 1 < statements.count))) return true;
    }
    return false;
  };
  SwitchArm arm;
  if (needsFlag(needsFlag, body, false)) {
    arm.exitFlag = AllocateRegister();
    SetRegisterType(arm.exitFlag, CoreType::BOOL);
    builder.EmitInstruction(OP_STORE_REG, arm.exitFlag, builder.EmitConstantBool(false));
  }
  SwitchArm *saved = std::exchange(currentSwitchArm, &arm);
  LowerStatement(body);
  currentSwitchArm = saved;
}

inline void IRLowering::LowerSwitch(NodeRef ref) {
  const SwitchData &sw = ast->GetSwitch(ref);

  // Returns false for a label that isn't an integer, bool or enum constant;
  // `outIsFloat` (if given) is then set when the label is a float constant.
  auto GetCaseLiteralValue = [&](NodeRef valueRef, s32 *outVal,
                                 bool *outIsFloat = nullptr) -> bool {
    valueRef = ast->FoldedOperand(valueRef);
    auto readScalar = [&](const LiteralValue &value) {
      switch (value.type) {
      case LiteralValue::INT: *outVal = value.intValue; return true;
      case LiteralValue::UINT: *outVal = static_cast<s32>(value.uintValue); return true;
      case LiteralValue::BOOL: *outVal = value.boolValue ? 1 : 0; return true;
      case LiteralValue::FLOAT:
        if (outIsFloat) *outIsFloat = true;
        return false;
      default: return false;
      }
    };
    // Negative case labels arrive as unary negation over a literal.
    if (valueRef.Type() == ASTNodeType::UNARY_OP) {
      const UnaryOpData &unary = ast->GetUnaryOp(valueRef);
      if (unary.op == UnaryOpType::NEGATE &&
          unary.operand.Type() == ASTNodeType::LITERAL) {
        const LiteralData &lit = ast->GetLiteral(unary.operand);
        if (lit.value.type == LiteralValue::INT) {
          *outVal = static_cast<s32>(0u - static_cast<u32>(lit.value.intValue));
          return true;
        }
        if (lit.value.type == LiteralValue::UINT) {
          *outVal = static_cast<s32>(0u - lit.value.uintValue);
          return true;
        }
        if (outIsFloat && lit.value.type == LiteralValue::FLOAT) *outIsFloat = true;
      }
      return false;
    }

    if (valueRef.Type() == ASTNodeType::LITERAL)
      return readScalar(ast->GetLiteral(valueRef).value);

    if (valueRef.Type() == ASTNodeType::IDENTIFIER) {
      const auto &name = ast->GetIdentifier(valueRef).name;
      // The parser's local scope is gone at this point. Locals, parameters
      // and receiver fields must still hide constants with the same name.
      if (HasValueBinding(name.nameHash)) return false;
      Symbol *sym = SymbolTable::LookupAny(const_cast<SymbolTableData *>(symbols), name);
      if (!sym) return false;
      if (sym->kind == SymbolKind::EVAL_CONSTANT)
        return readScalar(symbols->evalConstants[sym->index]);
      if (sym->kind == SymbolKind::VARIABLE) {
        const auto &variable = symbols->variables[sym->index];
        if (variable.isConst && variable.hasEvalValue) return readScalar(variable.evalValue);
      }
    }

    if (valueRef.Type() == ASTNodeType::MEMBER_ACCESS) {
      const auto &access = ast->GetMemberAccess(valueRef);
      if (!access.isModuleQualified && access.object.Type() == ASTNodeType::IDENTIFIER &&
          HasValueBinding(ast->GetIdentifier(access.object).name.nameHash)) return false;
      if (const EnumData *type = ResolveEnumQualifier(access.object)) {
        for (u32 v = 0; v < type->variants.count; v++) {
          if (type->variants[v].name.nameHash == access.member.nameHash) {
            *outVal = static_cast<s32>(type->variants[v].value);
            return true;
          }
        }
      }
    }
    return false;
  };

  const u32 caseArmCount = sw.cases.count;
  const bool hasDefault = sw.defaultCase.IsValid();
  s32 selectorVal = 0;
  const bool constantSelector = GetCaseLiteralValue(sw.expression, &selectorVal);
  NodeRef selectedCase = NodeRef::Null();

  // Resolve labels once, before lowering any arm can change the scope.
  std::vector<s32> labels;
  if (!constantSelector) labels.reserve(caseArmCount);
  // Only allocate a second set for labels which were unresolved at parse
  // time. Duplicate labels are invalid even in unselected arms.
  std::unordered_set<s32> seenLabels;
  if (!sw.labelsChecked) seenLabels.reserve(caseArmCount);
  for (u32 i = 0; i < caseArmCount; i++) {
    NodeRef caseRef = sw.cases[i];
    const auto &values = ast->GetSwitchCase(caseRef).values;
    for (u32 v = 0; v < values.count; v++) {
      s32 value = 0;
      bool isFloat = false;
      if (!GetCaseLiteralValue(values[v], &value, &isFloat)) {
        ReportErrorAt(values[v], isFloat
            ? "Error: switch case values must be int, uint or enum constants, got float\n"
            : "Error: switch case values must be compile-time constants\n");
        return;
      }
      if (!sw.labelsChecked && !seenLabels.insert(value).second) {
        ReportErrorAt(values[v], "Error: Duplicate switch case value\n");
        return;
      }
      if (constantSelector && value == selectorVal) selectedCase = caseRef;
      if (!constantSelector) labels.push_back(value);
    }
  }

  if (constantSelector) {
    if (selectedCase.IsNull()) selectedCase = sw.defaultCase;
    if (selectedCase.IsValid()) LowerSwitchArm(ast->GetSwitchCase(selectedCase).body);
    return;
  }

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

  // Reserve the entire range before recursively lowering any nested
  // switches. OpSwitch has a 16-bit word count and two words per label.
  const u32 switchId = program.switchCount;
  const u32 caseOffset = switchId ? program.switchCaseOffsets[switchId] : 0;
  if (labels.size() > (0xFFFFu - 3) / 2 || labels.size() > UINT32_MAX - caseOffset) {
    ReportErrorAt(ref, "Error: too many switch labels to represent in the compiler output\n");
    return;
  }
  if (switchId == program.switchCapacity) {
    const u32 capacity = switchId ? 2 * switchId : 4;
    GrowTable(program.switchDefaultTargets, switchId, capacity);
    GrowTable(program.switchCaseOffsets, switchId ? switchId + 1 : 0, capacity + 1);
    program.switchCapacity = capacity;
  }
  const u32 end = caseOffset + static_cast<u32>(labels.size());
  if (end > program.switchCaseCapacity) {
    const u32 old = program.switchCaseCapacity;
    const u32 capacity = std::max(end, old ? 2 * old : 16u);
    GrowTable(program.switchCaseValues, caseOffset, capacity);
    GrowTable(program.switchCaseTargets, caseOffset, capacity);
    program.switchCaseCapacity = capacity;
  }
  u32 switchIdx = builder.currentInstruction;
  builder.EmitInstruction(OP_SWITCH, 0, exprReg);
  program.metadata[switchIdx] = switchId;
  program.switchCount++;
  program.switchCaseOffsets[switchId + 1] = end;
  if (!labels.empty())
    memcpy(program.switchCaseValues + caseOffset, labels.data(), labels.size() * sizeof(s32));

  // Emit case bodies and collect targets.
  u32 nextTarget = caseOffset;
  std::vector<u32> caseJumps(caseArmCount);

  LogPointerEvent(PointerEvent::BRANCH_BEGIN);
  controlDepth++;
  for (u32 i = 0; i < caseArmCount; i++) {
    NodeRef caseRef = sw.cases[i];
    const SwitchCaseData &caseData = ast->GetSwitchCase(caseRef);
    LogPointerEvent(PointerEvent::ARM);

    for (u32 v = 0; v < caseData.values.count; v++)
      program.switchCaseTargets[nextTarget++] = builder.currentInstruction;

    LowerSwitchArm(caseData.body);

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
    LowerSwitchArm(defaultData.body);
    // Jump to merge point
    defaultJumpIdx = builder.currentInstruction;
    builder.EmitInstruction(OP_JUMP, 0, 0);
  }
  controlDepth--;
  LogPointerEvent(PointerEvent::BRANCH_END, !hasDefault);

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
          LowerStatementsWithExitGuard(*rest, restFirst, true, false);
      } else {
          LowerStatements(*rest, restFirst, true);
      }
      shortCircuitAll = bodyShortCircuitAll;
  };

  const NodeRef condition = block.statements[0];
  u16 condReg = EnsureBoolCondition(LowerNonArrayExpression(condition), condition);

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

// Convert each incoming value before it reaches the common return register.
// Changing the type of the register afterwards cannot convert a phi input.
inline void IRLowering::StoreInlineReturn(NodeRef valueNode, u16 valueReg) {
  if (!CheckStoreShape(valueNode, valueReg, inlineReturnType, inlineReturnStructHash))
    return;
  valueReg = ConvertRegisterToType(valueReg, inlineReturnType);
  builder.EmitInstruction(OP_STORE_REG, inlineReturnReg, valueReg);
  const CoreType valueType = GetRegisterType(valueReg);
  if (valueType != CoreType::INVALID) SetRegisterType(inlineReturnReg, valueType);
  if ((valueType == CoreType::CUSTOM || valueType == CoreType::ENUM) &&
      inlineReturnReg < MAX_REGISTERS && valueReg < MAX_REGISTERS) {
    u32 structHash = program.registerStructTypes[valueReg];
    if (structHash != 0) program.registerStructTypes[inlineReturnReg] = structHash;
  }
}

inline void IRLowering::LowerReturnValue(NodeRef valueNode, u16 valueReg) {
  if (valueReg == IR::UnusedOperand) valueReg = LowerExpression(valueNode);
  if (inlineDepth == 0 || inlineReturnReg == IR::UnusedOperand ||
      inlineReturnFlagReg == IR::UnusedOperand) {
    builder.EmitInstruction(OP_RET, valueReg, 0);
    return;
  }
  StoreInlineReturn(valueNode, valueReg);
  builder.EmitInstruction(OP_STORE_REG, inlineReturnFlagReg, builder.EmitConstantBool(true));
  inlineReturnCounter++;
}

inline u16 IRLowering::EnsureBoolCondition(u16 condReg, NodeRef expr, u16 boolReg) {
  if (condReg == IR::UnusedOperand) return builder.EmitConstantBool(false);
  CoreType condType = GetRegisterType(condReg);
  if (hadError && condType == CoreType::INVALID) return builder.EmitConstantBool(false);
  if (!(mask(condType) & TypeMasks::SCALAR_TYPES) || IsPointerValue(condReg) ||
      GetResourceHandleType(expr, condReg) != CoreType::INVALID) {
    ReportErrorAt(expr, "Error: condition requires a bool, int, uint or float scalar\n");
    return builder.EmitConstantBool(false);
  }
  if (condType == CoreType::BOOL) {
    return condReg;
  }

  return NumberToBool(boolReg, condReg);
}

inline u16 IRLowering::NumberToBool(u16 dest, u16 value) {
  const CoreType source = GetRegisterType(value);
  const u32 width = GetVectorDimension(source);
  if (dest == IR::UnusedOperand) dest = AllocateRegister();
  SetRegisterType(dest, GetVectorType(CoreType::BOOL, width));
  const OpCode op = GetScalarComponentType(source) == CoreType::FLOAT ? OP_FNE : OP_INE;
  const u16 zero = EmitZeroConstant(source);
  builder.EmitInstruction(op, dest, value, zero);
  return dest;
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
