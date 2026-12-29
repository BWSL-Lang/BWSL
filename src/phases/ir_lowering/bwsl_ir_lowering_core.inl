// Part of the header-only IRLowering implementation. Include via bwsl_ir_lowering.h only.
#pragma once
#include "bwsl_ir_lowering.h"

namespace BWSL::IR {

inline void IRLowering::ReportError(const char *message) {
  ReportErrorAt(NodeRef::Null(), message);
}

inline DiagnosticSpan IRLowering::SourceSpan(NodeRef node) {
    DiagnosticSpan span{};
    if (node.IsValid() && ast) {
        u32 position = ast->GetNamePosition(node);
        if (position == 0)
            position = ast->FindPosition(node);
        AST::UnpackPosition(position, span.line, span.column);
        if (span.line != 0)
            span.SetLocation();
    }
    return span;
}

inline const char *IRLowering::DiagnosticStageName() const {
    switch (currentStage) {
    case ShaderStage::Vertex:
        return "vertex";
    case ShaderStage::Fragment:
        return "fragment";
    case ShaderStage::Compute:
        return "compute";
    default:
        return "unknown";
    }
}

inline std::string IRLowering::DiagnosticPassName() const {
    if (!diagnosticPassName.empty()) {
        return diagnosticPassName;
    }
    if (currentPassData) {
        return currentPassData->name.ToString(sourceBase);
    }
    return {};
}

inline void IRLowering::ReportErrorAt(NodeRef node, const char *message,
                                      DiagnosticMessageId messageId) {
    if (loweringStopped) return;
    if (message) {
        const DiagnosticSpan span = SourceSpan(node);
        std::string locatedMessage = message;
        if (span.HasLocation()) {
            locatedMessage = "line " + std::to_string(span.line) + ":" +
                             std::to_string(span.column) + ": " + locatedMessage;
        }
        diagnostics.emplace_back(locatedMessage);
        if (diagnosticStream) {
            diagnosticStream->AddRaw(DiagnosticSeverity::Error, DiagnosticPhase::Lowering, message,
                                     span, "", DiagnosticPassName(), DiagnosticStageName(),
                                     messageId);
        }
        if (!suppressErrorOutput) {
            fprintf(stderr, "%s", locatedMessage.c_str());
        }
    }
    hadError = true;
}

inline void IRLowering::ReportWarningAt(NodeRef node, const std::string &message,
                                        DiagnosticMessageId messageId, const char *file) {
    if (loweringStopped) return;
    const DiagnosticSpan span = SourceSpan(node);
    if (diagnosticStream) {
        diagnosticStream->AddRaw(DiagnosticSeverity::Warning, DiagnosticPhase::Lowering, message,
                                 span, file ? file : "", DiagnosticPassName(), DiagnosticStageName(),
                                 messageId);
    } else if (!suppressErrorOutput) {
        if (span.HasLocation()) {
            fprintf(stderr, "warning: line %u:%u: %s\n", span.line, span.column, message.c_str());
        } else {
            fprintf(stderr, "warning: %s\n", message.c_str());
        }
    }
}

inline NamespaceKind IRLowering::AliasOwnerKind() const {
  return (inlineModuleIndex != 0xFFFFFFFF)
             ? NamespaceKind::MODULE
             : NamespaceKind::GLOBAL;
}

inline u32 IRLowering::AliasOwnerModuleIndex() const {
  return (inlineModuleIndex != 0xFFFFFFFF) ? inlineModuleIndex : INVALID_INDEX;
}

inline void IRLowering::Initialize(IRMemoryPool *memPool, const SymbolTableData *symTable,
                AST *astData, const char *srcBase) {
  pool = memPool;
  symbols = symTable;
  ast = astData;
  sourceBase = srcBase;
  constantVectors.clear();
  builder.pool = pool;
  builder.program = &program;
  builder.currentInstruction = 0;
    builder.currentSourceNode = 0xFFFFFFFF;
  builder.nextRegister = 0;
  builder.floatConstantLimitExceeded = false;
  pendingBinaryOps = {};
  lowerDepth = 0;
  loweringStopped = false;
  recursionDiagnosed = false;
  inlineDepthDiagnosed = false;
  hadError = false;
  suppressErrorOutput = false;
  diagnostics.clear();
  diagnosticStream = nullptr;
  diagnosticPassName.clear();
  currentPassData = nullptr;
  stageOutputTypes.fill(CoreType::INVALID);
  currentStructMethodTypeHash = 0;
  currentStructMethodSelfReg = 0xFFFF;
  currentStructMethodIsConst = false;

  // Allocate IR arrays. instructionCount must be zeroed explicitly — it's
  // a plain u32 field with no inline initializer, and the enclosing
  // IRLowering is stack-allocated in the fuzz/test harnesses, so without
  // this we read stack garbage if no instructions end up being emitted.
  u32 initialSize = 1024;
  program.instructionCount = 0;
  program.instructionCapacity = initialSize;
    program.sourceNodes = (u32*)pool->Allocate(initialSize * sizeof(u32), 64);
    program.sourceScopes = (u32*)pool->Allocate(initialSize * sizeof(u32), 64);
    program.ssaFailureSourceNode = 0xFFFFFFFF;
  program.hasTextureOffsets = false;
    // Scope 0: the stage's own body.
    program.debugScopeFunctions = program.debugScopeCalls = program.debugScopeParents = nullptr;
    program.debugScopeCount = program.debugScopeCapacity = 0;
    builder.currentScope = 0;
    builder.AddDebugScope(0xFFFFFFFF, 0xFFFFFFFF);
    program.debugScopeParents[0] = 0xFFFFFFFF;
  program.opcodes = (u16 *)pool->Allocate(initialSize * sizeof(u16), 64);
  program.types = (u16 *)pool->Allocate(initialSize * sizeof(u16), 64);
  program.flags = (u16 *)pool->Allocate(initialSize * sizeof(u16), 64);
  program.destinations = (u16 *)pool->Allocate(initialSize * sizeof(u16), 64);
  program.operands = (u16 *)pool->Allocate(initialSize * 4 * sizeof(u16), 64);
  // Initialize unused operand slots to the explicit sentinel used by SSA and
  // the backends.
  for (u32 i = 0; i < initialSize * 4; i++) {
    program.operands[i] = 0xFFFF;
  }
  program.metadata = (u32 *)pool->Allocate(initialSize * sizeof(u32), 64);
  memset(program.metadata, 0, initialSize * sizeof(u32));
  memset(program.outputInterpolations, 0, sizeof(program.outputInterpolations));
  memset(program.inputInterpolations, 0, sizeof(program.inputInterpolations));
  memset(program.outputSamplings, 0, sizeof(program.outputSamplings));
  memset(program.inputSamplings, 0, sizeof(program.inputSamplings));
  program.branchTrueTargets =
      (u32 *)pool->Allocate(initialSize * sizeof(u32), 64);
  program.branchFalseTargets =
      (u32 *)pool->Allocate(initialSize * sizeof(u32), 64);
  memset(program.branchTrueTargets, 0xFF, initialSize * sizeof(u32));
  memset(program.branchFalseTargets, 0xFF, initialSize * sizeof(u32));

  // Allocate structure info arrays for control flow
  program.structureInfo =
      (u32 *)pool->Allocate(initialSize * sizeof(u32), 64);
  program.continueInfo = (u32 *)pool->Allocate(initialSize * sizeof(u32), 64);
  memset(program.structureInfo, 0, initialSize * sizeof(u32));
  memset(program.continueInfo, 0xFF,
         initialSize * sizeof(u32)); // 0xFFFFFFFF = no continue target

  // Allocate switch metadata only for stages containing a runtime switch.
  program.switchCaseOffsets = nullptr;
  program.switchCaseValues = nullptr;
  program.switchCaseTargets = nullptr;
  program.switchDefaultTargets = nullptr;
  program.switchCount = 0;
  program.switchCapacity = 0;
  program.switchCaseCapacity = 0;

  // Initialize constant pools
  program.floatConstants = (float *)pool->Allocate(256 * sizeof(float), 64);
  program.intConstants = (u32 *)pool->Allocate(256 * sizeof(u32), 64);
  program.uintConstants = (u32 *)pool->Allocate(256 * sizeof(u32), 64);
  program.boolConstants =
      (u8 *)pool->Allocate(8 * sizeof(u8), 64); // Only need 2 (true/false)
  program.wideConstants = nullptr;
  program.wideCount = program.wideCapacity = 0;
  program.floatCount = 0;
  program.floatCapacity = 256;
  program.intCapacity = 256;
  program.uintCapacity = 256;
  program.intCount = 0;
  program.uintCount = 0;
  program.boolCount = 0;

  builder.floatConstantIndices = {};
  builder.intConstantIndices = {};
  builder.uintConstantIndices = {};

  // Register info
  program.registerTypes =
      (u16 *)pool->Allocate(MAX_REGISTERS * sizeof(u16), 64);
  // AllocateRegister initializes each live slot, including placeholders whose
  // final type is patched later. Unused register capacity need not be touched.
  program.registerCount = 0;
  program.ssaRegisterEnd = 0;
  program.registerNameHashes =
      (u32 *)pool->Allocate(MAX_REGISTERS * sizeof(u32), 64);
  memset(program.registerNameHashes, 0, MAX_REGISTERS * sizeof(u32));

  // Allocate struct metadata only for stages that use it.
  program.structTypes = nullptr;
  program.structFieldTypes = nullptr;
  program.structFieldNameHashes = nullptr;
  program.structFieldTypeHashes = nullptr;
  program.structFieldByteOffsets = nullptr;
  program.structFieldArraySizes = nullptr;
  program.structFieldArrayStrides = nullptr;
  program.structFieldBounds = nullptr;
  memset(program.attributeBounds, 0, sizeof(program.attributeBounds));
  memset(program.uniformBounds, 0, sizeof(program.uniformBounds));
  memset(program.workgroupSize, 0, sizeof(program.workgroupSize));
  program.varyingBoundsOut = nullptr;
  memset(program.inputBounds, 0, sizeof(program.inputBounds));
  program.registerStructTypes =
      (u32 *)pool->Allocate(MAX_REGISTERS * sizeof(u32), 64);
  program.registerStorageInfo =
      (u32 *)pool->Allocate(MAX_REGISTERS * sizeof(u32), 64);
  program.structTypeCount = 0;
  program.structTypeCapacity = 0;
  program.structFieldCapacity = 0;

  u32 sharedCapacity = 16;
  program.sharedNameHashes =
      (u32 *)pool->Allocate(sharedCapacity * sizeof(u32), 64);
  program.sharedTypes =
      (u16 *)pool->Allocate(sharedCapacity * sizeof(u16), 64);
  program.sharedArraySizes =
      (u32 *)pool->Allocate(sharedCapacity * sizeof(u32), 64);
  program.sharedRegisters =
      (u16 *)pool->Allocate(sharedCapacity * sizeof(u16), 64);
  program.sharedVarCount = 0;
  program.sharedVarCapacity = sharedCapacity;

  // Local array tracking
  u32 localArrayCapacity = 16;
  program.localArrayNameHashes =
      (u32 *)pool->Allocate(localArrayCapacity * sizeof(u32), 64);
  program.localArrayTypes =
      (u16 *)pool->Allocate(localArrayCapacity * sizeof(u16), 64);
  program.localArrayStructTypes =
      (u32 *)pool->Allocate(localArrayCapacity * sizeof(u32), 64);
  program.localArraySizes =
      (u32 *)pool->Allocate(localArrayCapacity * sizeof(u32), 64);
  program.localArrayRegisters =
      (u16 *)pool->Allocate(localArrayCapacity * sizeof(u16), 64);
  memset(program.localArrayStructTypes, 0, localArrayCapacity * sizeof(u32));
  program.localArrayCount = 0;
  program.localArrayCapacity = localArrayCapacity;

  // Buffer element types (initialized to 0 = unknown)
  memset(program.bufferElementStructTypes, 0,
         sizeof(program.bufferElementStructTypes));
  memset(program.bufferElementCoreTypes, 0,
         sizeof(program.bufferElementCoreTypes));
  memset(program.uniformArrayLengths, 0, sizeof(program.uniformArrayLengths));

  // PHI fields (will be populated by SSA if needed)
  program.phiBlockIndices = nullptr;
  program.blockPhiOffsets = nullptr;
  program.blockPhis = nullptr;
  program.phiBlockCount = 0;
  program.phiResultRegs = nullptr;
  program.phiTypes = nullptr;
    program.phiVariables = nullptr;
  program.phiOperandOffsets = nullptr;
  program.phiOperandValues = nullptr;
  program.phiOperandBlocks = nullptr;
  program.phiCount = 0;

  // Undef register tracking (populated by SSA for variables without entry
  // block defs)
  u32 undefCapacity = 64; // Initial capacity
  program.undefRegs = (u16 *)pool->Allocate(undefCapacity * sizeof(u16), 64);
  program.undefRegTypes =
      (u16 *)pool->Allocate(undefCapacity * sizeof(u16), 64);
  program.undefRegCount = 0;
  program.undefRegCapacity = undefCapacity;

  // Clear maps
  nodeRegisters.entries.clear();
  stageConstants.clear();
  localBindings.clear();
  bindingChanges.clear();
  constantVectors.clear();
  structArrayValueRegs.clear();
  localArrayDimensions.clear();
  structTypeMap.clear();
  enumReceiverTypes.clear();
  pointerProblems.clear();
  unboundPointers = {};
  ComputeStd140Structs();
  nonLocalAddresses = {};
  reportedEmptyStructResources = {};
  controlDepth = 0;
  variableDepth.clear();
  // Their blocks were in the previous stage's pool.
  loopExitStarts = {};
  loopExits = {};
  pointerEvents = {};
  pointerEventArguments = {};
  pointerLoopDepths = {};
  pointerEventProblems = {};
  pointerProblemsBeforeLoop = {};
  pointerSlots = {};
  pointerSlotRegisters = {};
  pointerBranches = {};
  reportedPointerArguments.clear();
}

inline IRProgram *IRLowering::LowerPipeline(NodeRef pipelineRef) {
  currentPipeline = pipelineRef;
  const PipelineData &pipeline = ast->GetPipeline(pipelineRef);
  for (u32 i = 0; i < pipeline.passes.count; i++) {
    LowerPass(pipeline.passes[i]);
  }
  return &program;
}

inline void IRLowering::LowerPassConstants(const PassData &pass) {
  stageConstants = localBindings;
  for (u32 i = 0; i < pass.consts.count; i++) {
    NodeRef decl = pass.consts[i];
    LowerStatement(decl);
    const u32 name = ast->GetVariableDecl(decl).name.nameHash;
    if (const auto *binding = FindBinding(name)) stageConstants[name] = *binding;
  }
}

inline void IRLowering::LowerGlobalArrayConstants(NodeRef stageBody,
                                                  const PassData &pass) {
  // These arrays are materialized in function storage. Emit their initializer
  // before stage control flow so a cached register is initialized on every path.
  // Scan the stage and pass constants first. Function bodies are included
  // conservatively because calls may be inlined from inside control flow.
  std::vector<NodeRef> pending;
  pending.push_back(stageBody);
  for (u32 i = 0; i < pass.consts.count; ++i) pending.push_back(pass.consts[i]);
  for (u32 i = 0; i < ast->functions.count; ++i)
    pending.push_back(ast->functions[i].body);
  std::unordered_set<u32> visited;
  std::unordered_set<u32> usedNames;
  std::vector<u32> bindings;
  while (!pending.empty()) {
    NodeRef ref = pending.back();
    pending.pop_back();
    if (!ref.IsValid() || !visited.insert(ref.packed).second) continue;
    auto push = [&](NodeRef child) { if (child.IsValid()) pending.push_back(child); };
    auto pushBlock = [&](const BlockData &block) {
      for (u32 i = 0; i < block.statements.count; ++i) push(block.statements[i]);
    };
    switch (ref.Type()) {
    case ASTNodeType::IDENTIFIER:
      usedNames.insert(ast->GetIdentifier(ref).name.nameHash);
      bindings.push_back(ast->identifierConstBindingHashes[ref.Index()]);
      break;
    case ASTNodeType::MEMBER_ACCESS: {
      const MemberAccessData &member = ast->GetMemberAccess(ref);
      if (member.isModuleQualified) bindings.push_back(member.qualifiedNameHash);
      push(member.object);
      break;
    }
    case ASTNodeType::ARRAY_ACCESS: {
      const ArrayAccessData &access = ast->GetArrayAccess(ref);
      push(access.array); push(access.index);
      break;
    }
    case ASTNodeType::BINARY_OP: {
      const BinaryOpData &op = ast->GetBinaryOp(ref);
      push(op.left); push(op.right);
      break;
    }
    case ASTNodeType::UNARY_OP:
      push(ast->GetUnaryOp(ref).operand);
      break;
    case ASTNodeType::TERNARY_EXPRESSION: {
      const TernaryExprData &expr = ast->GetTernaryExpression(ref);
      push(expr.condition); push(expr.trueExpr); push(expr.falseExpr);
      break;
    }
    case ASTNodeType::ASSIGNMENT:
    case ASTNodeType::RETURN: {
      const AssignmentData &assignment = ast->GetAssignment(ref);
      push(assignment.target); push(assignment.value);
      break;
    }
    case ASTNodeType::VARIABLE_DECL:
      push(ast->GetVariableDecl(ref).initializer);
      break;
    case ASTNodeType::FUNCTION_CALL: {
      const FunctionCallData &call = ast->GetFunctionCall(ref);
      push(call.moduleObject);
      for (u32 i = 0; i < call.arguments.count; ++i) push(call.arguments[i]);
      break;
    }
    case ASTNodeType::BLOCK:
    case ASTNodeType::EVAL_BLOCK:
    case ASTNodeType::IF_STATEMENT:
    case ASTNodeType::EVAL_IF:
      pushBlock(ast->GetBlock(ref));
      break;
    case ASTNodeType::FOR_CSTYLE: {
      const ForCStyleData &loop = ast->GetForCStyle(ref);
      push(loop.init); push(loop.condition); push(loop.increment); push(loop.body);
      break;
    }
    case ASTNodeType::FOR_RANGE: {
      const ForRangeData &loop = ast->GetForRange(ref);
      push(loop.iteratorVar); push(loop.rangeStart); push(loop.rangeEnd);
      push(loop.step); push(loop.body);
      break;
    }
    case ASTNodeType::FOR_COLLECTION: {
      const ForCollectionData &loop = ast->GetForCollection(ref);
      push(loop.iteratorVar); push(loop.collection); push(loop.body);
      break;
    }
    case ASTNodeType::LOOP: {
      const LoopData &loop = ast->GetLoop(ref);
      push(loop.count); push(loop.body); push(loop.untilCondition);
      break;
    }
    case ASTNodeType::SWITCH: {
      const SwitchData &branch = ast->GetSwitch(ref);
      push(branch.expression); push(branch.defaultCase);
      for (u32 i = 0; i < branch.cases.count; ++i) push(branch.cases[i]);
      break;
    }
    case ASTNodeType::SWITCH_CASE: {
      const SwitchCaseData &arm = ast->GetSwitchCase(ref);
      push(arm.body);
      for (u32 i = 0; i < arm.values.count; ++i) push(arm.values[i]);
      break;
    }
    case ASTNodeType::PATTERN_MATCH:
    case ASTNodeType::PATTERN_MATCH_ARM: {
      const PatternMatchData &match = ast->GetPatternMatch(ref);
      push(match.body); push(match.defaultArm);
      for (u32 i = 0; i < match.statements.count; ++i) push(match.statements[i]);
      for (u32 i = 0; i < match.arms.count; ++i) push(match.arms[i]);
      break;
    }
    case ASTNodeType::TYPE_PATTERN_MATCH: {
      const TypePatternMatchData &match = ast->GetTypePatternMatch(ref);
      push(match.defaultArm);
      for (u32 i = 0; i < match.arms.count; ++i) push(match.arms[i]);
      break;
    }
    case ASTNodeType::TYPE_PATTERN_ARM:
      push(ast->GetTypePatternArm(ref).body);
      break;
    default:
      break;
    }
  }

  if (currentPipeline.Type() == ASTNodeType::PIPELINE &&
      currentPipeline.Index() < ast->pipelines.count) {
    const PipelineData &pipeline = ast->GetPipeline(currentPipeline);
    for (u32 i = 0; i < pipeline.consts.count; ++i) {
      NodeRef decl = pipeline.consts[i];
      if (decl.Type() == ASTNodeType::VARIABLE_DECL &&
          ast->GetVariableDecl(decl).arrayDimensions > 0 &&
          usedNames.count(ast->GetVariableDecl(decl).name.nameHash))
        LowerVariableDecl(decl);
    }
  }

  auto lowerBinding = [&](u32 hash) {
    if (hash == 0 || FindBinding(hash)) return;
    Symbol *sym = SymbolTable::LookupByHash(
        const_cast<SymbolTableData *>(symbols), hash);
    if (!sym || sym->kind != SymbolKind::VARIABLE) return;
    const VariableData &data = symbols->variables[sym->index];
    if (data.isConst && IsArray(data.typeInfo) && data.constDecl.IsValid())
      LowerModuleArrayConstant(data, hash);
  };
  std::sort(bindings.begin(), bindings.end());
  bindings.erase(std::unique(bindings.begin(), bindings.end()), bindings.end());
  for (u32 hash : bindings) lowerBinding(hash);
}

inline void IRLowering::LowerPass(NodeRef passRef) {
  const PassData &pass = ast->GetPass(passRef);
  currentPass = passRef; // Track current pass for pass-scoped function lookup
  currentPassData = &pass;

  // Create varying context for this pass - tracks vertex outputs
  // so fragment shader can resolve input.xxx to matching slots
  PassVaryingContext varyingContext;
  currentPassVaryings = &varyingContext;

  // Phase 1: Lower vertex shader (collects output.xxx usages)
  if (!pass.vertexShader.IsNull()) {
    currentStage = ShaderStage::Vertex;
    LowerGlobalArrayConstants(ast->GetShaderStage(pass.vertexShader).body, pass);
    LowerPassConstants(pass);
    LowerShaderStage(pass.vertexShader);
    varyingContext.vertexStageLowered = !hadError;
  }

  // Phase 2: Lower fragment shader (uses collected varyings for input
  // resolution)
  if (!hadError && !pass.fragmentShader.IsNull()) {
    currentStage = ShaderStage::Fragment;
    LowerGlobalArrayConstants(ast->GetShaderStage(pass.fragmentShader).body, pass);
    LowerPassConstants(pass);
    LowerShaderStage(pass.fragmentShader);
  }

  if (!pass.computeShader.IsNull()) {
    currentStage = ShaderStage::Compute;
    LowerGlobalArrayConstants(ast->GetShaderStage(pass.computeShader).body, pass);
    LowerPassConstants(pass);
    LowerShaderStage(pass.computeShader);
  }

  currentPassVaryings = nullptr;
  currentPassData = nullptr;
  currentPass = NodeRef::Null();
}

// The workgroup size the backends declare for this pass's compute stage,
// which bounds input.local_id and input.local_index.
inline void IRLowering::RecordWorkgroupSize() {
  if (!currentPassData || currentPassData->computeShader.IsNull()) return;
  const ShaderStageData &stage = ast->GetShaderStage(currentPassData->computeShader);
  program.workgroupSize[0] = stage.workgroupSizeX;
  program.workgroupSize[1] = stage.workgroupSizeY;
  program.workgroupSize[2] = stage.workgroupSizeZ;
}

inline void IRLowering::LowerShaderStage(NodeRef stageRef) {
  BindingScope locals(*this);
  LowerStageBody(ast->GetShaderStage(stageRef).body, program.instructionCount);
}

inline void IRLowering::LowerStageBody(NodeRef body, u32 first) {
  stageOutputTypes.fill(CoreType::INVALID);
  readOutputMask = 0;
  if (!body.IsNull()) {
    const BlockData &block = ast->GetBlock(body);
    for (u32 i = 0; i < block.statements.count && !loweringStopped; ++i)
      LowerStatement(block.statements[i]);
  }
  if (hadError) return;
  if (program.instructionCount == first || program.opcodes[program.instructionCount - 1] != OP_RET)
    builder.EmitInstruction(OP_RET, 0, 0);
  if (readOutputMask) InitializeReadOutputs(first);
}

// A slot needs its initial zero if some path reaches a read without
// passing through a store. Propagate only newly arriving slots at joins
// and loop headers. No work or storage is needed for write-only stages.
inline u32 OutputsReadBeforeWrite(const IRProgram &ir, u32 first, u32 slots) {
  struct Path { u32 instruction, unwritten; };
  std::vector<u32> seen(ir.instructionCount - first);
  std::vector<Path> paths;
  u32 required = 0;
  auto visit = [&](u32 next, u32 unwritten) {
    if (next < first || next >= ir.instructionCount) return;
    u32 &arrived = seen[next - first];
    unwritten &= ~(arrived | required);
    if (!unwritten) return;
    arrived |= unwritten;
    paths.push_back({next, unwritten});
  };
  visit(first, slots);
  while (!paths.empty()) {
    auto [i, unwritten] = paths.back();
    paths.pop_back();
    switch (ir.opcodes[i]) {
    case OP_RET: case OP_DISCARD: continue;
    case OP_JUMP:
      visit(ir.metadata[i], unwritten);
      continue;
    case OP_BRANCH:
      visit(ir.GetBranchTrueTarget(i), unwritten);
      visit(ir.GetBranchFalseTarget(i), unwritten);
      continue;
    case OP_SWITCH: {
      const u32 id = ir.metadata[i];
      visit(ir.GetSwitchDefaultTarget(id), unwritten);
      for (u32 c = 0; c < ir.GetSwitchCaseCount(id); ++c)
        visit(ir.GetSwitchCaseTarget(id, c), unwritten);
      continue;
    }
    case OP_LOAD_OUTPUT: required |= unwritten & (1u << ir.GetOperand(i, 0)); break;
    case OP_STORE_OUTPUT: unwritten &= ~(1u << ir.GetOperand(i, 0)); break;
    }
    visit(i + 1, unwritten);
  }
  return required;
}

inline void IRLowering::InitializeReadOutputs(u32 first) {
  const u32 needsZero = OutputsReadBeforeWrite(program, first, readOutputMask);
  if (!needsZero) return;
  u32 stored = 0;
  u32 names[32] = {};
  for (u32 i = first; i < program.instructionCount; ++i) {
    if (program.opcodes[i] != OP_STORE_OUTPUT) continue;
    const u32 slot = program.GetOperand(i, 0);
    stored |= 1u << slot;
    names[slot] = program.metadata[i];
  }

  Optimization::InstructionInsertions prologue{};
  auto emit = [&](u16 opcode, u16 dest, const u16 operands[4], u32 metadata) {
    Optimization::QueueInstruction(&builder, &prologue, first, opcode, dest, operands, metadata);
    // A loop back edge targeting the original first instruction skips setup.
    prologue.items[prologue.count - 1].after = true;
  };
  u16 zeros[32] = {};
  for (u32 slots = needsZero; slots; slots &= slots - 1) {
    const u32 slot = std::countr_zero(slots);
    const CoreType type = stageOutputTypes[slot];
    const u32 width = GetVectorDimension(type);
    const u16 zero = EmitZeroConstant(GetScalarComponentType(type));
    zeros[slot] = zero;
    if (width > 1) {
      zeros[slot] = AllocateRegister();
      SetRegisterType(zeros[slot], type);
      const u16 components[] = {zero, zero, zero, zero};
      emit(OP_VEC_CONSTRUCT, zeros[slot], components, width);
    }
    if (stored & (1u << slot)) {
      const u16 operands[] = {static_cast<u16>(slot), UnusedOperand, UnusedOperand, UnusedOperand};
      emit(OP_STORE_OUTPUT, zeros[slot], operands, names[slot]);
    }
  }
  // Reading a never-written output must not add an attachment or enable
  // depth replacement. Use the zero directly in that case.
  if (needsZero & ~stored) {
    for (u32 i = first; i < program.instructionCount; ++i) {
      if (program.opcodes[i] != OP_LOAD_OUTPUT) continue;
      const u32 slot = program.GetOperand(i, 0);
      if (!(needsZero & ~stored & (1u << slot))) continue;
      program.opcodes[i] = OP_LOAD_REG;
      program.SetOperand(i, 0, zeros[slot]);
      program.metadata[i] = 0;
    }
  }
  Optimization::ApplyInsertions(&builder, nullptr, &prologue);
  builder.currentInstruction = program.instructionCount;
}

inline void IRLowering::LowerBlock(NodeRef blockRef) {
  const BlockData &block = ast->GetBlock(blockRef);
  bool guardInlineReturns =
      (inlineDepth > 0 && inlineReturnFlagReg != 0xFFFF);

  BindingScope locals(*this);
  LowerStatements(block, 0, guardInlineReturns);
}


} // namespace BWSL::IR
