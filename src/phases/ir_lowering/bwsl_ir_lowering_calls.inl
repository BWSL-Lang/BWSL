// Part of the header-only IRLowering implementation. Include via bwsl_ir_lowering.h only.
#pragma once
#include "bwsl_ir_lowering.h"
namespace BWSL::IR {

inline void IRLowering::RegisterLocalArray(u16 reg, CoreType elementType,
                                            u32 structHash, u32 length, u32 nameHash) {
  if (program.localArrayCount == program.localArrayCapacity) {
    u32 old = program.localArrayCapacity;
    u32 capacity = old ? old * 2 : 16;
    auto grow = [&](auto*& data) {
      using Element = std::remove_pointer_t<std::remove_reference_t<decltype(data)>>;
      Element* next = static_cast<Element*>(pool->Allocate(capacity * sizeof(Element), 64));
      if (old) memcpy(next, data, old * sizeof(Element));
      data = next;
    };
    grow(program.localArrayNameHashes);
    grow(program.localArrayTypes);
    grow(program.localArrayStructTypes);
    grow(program.localArraySizes);
    grow(program.localArrayRegisters);
    program.localArrayCapacity = capacity;
  }
  u32 index = program.localArrayCount++;
  program.localArrayNameHashes[index] = nameHash;
  program.localArrayTypes[index] = static_cast<u16>(elementType);
  program.localArrayStructTypes[index] = structHash;
  program.localArraySizes[index] = length;
  program.localArrayRegisters[index] = reg;
  program.registerStorageInfo[reg] = (index << IRProgram::STORAGE_BINDING_SHIFT) |
      IRProgram::STORAGE_IS_PTR | IRProgram::STORAGE_IS_LOCAL_ARRAY;
  SetRegisterType(reg, elementType);
  program.registerStructTypes[reg] = structHash;
}

// A `T[2][3]` parameter binds a flattened copy of the argument; record the
// parameter's declared shape on that copy so `.length` sees the dimensions.
inline void IRLowering::RecordParameterArrayDimensions(
    u16 paramReg, const FunctionDeclData &fn, u32 paramIndex) {
  if (paramReg >= MAX_REGISTERS || paramIndex >= fn.parameterArraySizes.count ||
      fn.parameterArraySizes[paramIndex].count < 2) {
    return;
  }
  u32 storage = program.registerStorageInfo[paramReg];
  if (storage & IRProgram::STORAGE_IS_LOCAL_ARRAY) {
    localArrayDimensions[paramReg] =
        fn.parameterArraySizes[paramIndex];
  }
}

// A bare local array is represented by its storage register. A struct
// field carries the parent and member index needed to read its elements.
inline bool IRLowering::GetArrayValue(u16 reg, StructArrayValueInfo *out) const {
  auto field = structArrayValueRegs.find(reg);
  if (field != structArrayValueRegs.end()) {
    *out = field->second;
    return true;
  }
  u32 index = IR::LocalArrayIndex(&program, reg);
  if (index >= program.localArrayCount) return false;
  *out = {static_cast<CoreType>(program.localArrayTypes[index]),
          program.localArraySizes[index], IR::InvalidOperand, 0, 0,
          program.localArrayStructTypes[index]};
  return true;
}

inline const ArenaArray<u32> *IRLowering::ArrayDimensions(u16 reg) const {
  const auto it = localArrayDimensions.find(reg);
  return it == localArrayDimensions.end() ? nullptr : &it->second;
}

// Array storage is flat. Equal lengths alone cannot distinguish T[2][3]
// from T[3][2], whose indexing and .length have different meanings.
inline bool IRLowering::ArrayMatches(u16 source, const StructArrayValueInfo &array,
                                     CoreType type, u32 structHash, u32 length,
                                     const ArenaArray<u32> *dims) {
  if (array.length != length || array.elemType != type) return false;
  if ((type == CoreType::CUSTOM || type == CoreType::ENUM) &&
      array.elemStructHash != structHash) {
    const u32 actual = LookupOrRegisterStructType(array.elemStructHash);
    if (!actual || actual != LookupOrRegisterStructType(structHash)) return false;
  }
  const auto *actualDims = ArrayDimensions(source);
  if (!dims || dims->count < 2) return !actualDims;
  if (!actualDims || actualDims->count != dims->count) return false;
  for (u32 i = 0; i < dims->count; ++i) {
    if ((*actualDims)[i] != (*dims)[i]) return false;
  }
  return true;
}

inline bool IRLowering::CheckArrayArguments(const FunctionCallData &call,
                                            const FunctionDeclData &fn,
                                            const u16 *args, u32 argCount) {
  for (u32 i = 0; i < argCount && i < fn.parameters.count; ++i) {
    const auto *dims = i < fn.parameterArraySizes.count ? &fn.parameterArraySizes[i] : nullptr;
    if ((!dims || !dims->count) && !IsArrayValue(args[i])) continue;
    NodeRef arg = i < call.arguments.count ? call.arguments[i] : NodeRef::Null();
    if (IsPointerParameter(fn, i) ||
        GetResourceHandleType(arg, args[i]) != CoreType::INVALID) continue;
    StructArrayValueInfo array;
    const bool isArray = GetArrayValue(args[i], &array);
    if (dims && dims->count) {
      u32 hash = 0, length = 1;
      const auto type = ResolveCoreTypeFromHash(fn.parameters[i].second.nameHash, &hash);
      for (u32 j = 0; j < dims->count; ++j) length *= (*dims)[j];
      if (isArray && ArrayMatches(args[i], array, type, hash, length, dims)) continue;
    }
    ReportErrorAt(arg, "Error: argument must match the parameter's array dimensions and element type\n");
    return false;
  }
  return true;
}

inline void IRLowering::StoreArrayValue(NodeRef target, u16 dest, u16 source,
                                        const LocalPlace *field) {
  StructArrayValueInfo array;
  StructArrayValueInfo local{};
  if (!field && !GetArrayValue(dest, &local)) {
    ReportErrorAt(target, "Error: expected a fixed-size local array destination\n");
    return;
  }
  const u32 length = field ? field->arrayLength : local.length;
  const auto type = field ? field->type : local.elemType;
  const u32 hash = field ? field->structHash : local.elemStructHash;
  if (!GetArrayValue(source, &array) ||
      !ArrayMatches(source, array, type, hash, length, field ? nullptr : ArrayDimensions(dest))) {
    ReportErrorAt(target, "Error: array assignment requires matching dimensions and element type\n");
    return;
  }
  if (field || source != dest) CopyArrayElements(source, array, dest, field);
}

inline void IRLowering::CopyArrayElements(u16 source, const StructArrayValueInfo &array,
                                           u16 copy, const LocalPlace *destinationField) {
  // For a named local struct, take the member address once outside the
  // loop. Extracting from its value would spill a whole struct per element.
  LocalPlace sourceField;
  if (IsInPlaceStructVariable(array.parentStructReg)) {
    const auto it = structTypeMap.find(array.parentStructHash);
    if (it != structTypeMap.end()) {
      LocalPlace base{array.parentStructReg, false, CoreType::CUSTOM, array.parentStructHash};
      if (!ResolveLocalFieldAt(base, program.structTypes[it->second],
                               array.fieldIndex, true, &sourceField)) return;
    }
  }
  // One bounded copy loop works for arbitrary fixed lengths without emitting
  // one IR register per element. Struct elements copy their complete value.
  u16 index = AllocateRegister();
  SetRegisterType(index, CoreType::UINT);
  builder.EmitInstruction(OP_STORE_REG, index, EmitConstantUint(0));
  u32 header = builder.currentInstruction;
  u16 condition = AllocateRegister();
  SetRegisterType(condition, CoreType::BOOL);
  builder.EmitInstruction(OP_ULT, condition, index, EmitConstantUint(array.length));
  u32 branch = builder.currentInstruction;
  builder.EmitInstruction(OP_BRANCH, 0, condition);
  u32 body = builder.currentInstruction;
  u16 value = AllocateRegister();
  SetRegisterType(value, array.elemType);
  program.registerStructTypes[value] = array.elemStructHash;
  if (sourceField.isPointer) {
    if (!EmitLocalElementPointer(&sourceField, index)) return;
    builder.EmitInstruction(OP_LOCAL_LOAD, value, sourceField.reg);
  } else if (array.parentStructReg != IR::InvalidOperand) {
    builder.EmitInstruction(OP_STRUCT_ARRAY_EXTRACT, value, array.parentStructReg, array.fieldIndex, index);
    program.metadata[builder.currentInstruction - 1] = array.parentStructHash;
  } else {
    builder.EmitInstruction(OP_ARRAY_LOAD, value, source, index);
  }
  if (destinationField) {
    LocalPlace element = *destinationField;
    if (!EmitLocalElementPointer(&element, index)) return;
    builder.EmitInstruction(OP_LOCAL_STORE, 0, element.reg, value);
  } else {
    builder.EmitInstruction(OP_ARRAY_STORE, copy, index, value);
  }
  u32 continuation = builder.currentInstruction;
  builder.EmitInstruction(OP_IADD, index, index, EmitConstantUint(1));
  u32 jump = builder.currentInstruction;
  builder.EmitInstruction(OP_JUMP, 0, 0);
  program.metadata[jump] = header;
  u32 merge = builder.currentInstruction;
  builder.EmitInstruction(OP_NOP, 0, 0);
  program.SetBranchTargets(branch, body, merge);
  program.structureInfo[branch] = IRProgram::PackStructure(IRProgram::STRUCT_LOOP_HEADER, merge);
  program.continueInfo[branch] = continuation;
}

// Copy arrays into fresh storage one element at a time. A local array
// register is a pointer, not a composite constituent. A uniform's physical
// array stride can also differ from the element width in Metal.
inline bool IRLowering::ConstructStructWithArrays(
    u16 dest, const IRProgram::StructTypeInfo &info, const u16 *args) {
  if (dest >= MAX_REGISTERS) return false;
  SetRegisterType(dest, CoreType::CUSTOM);
  program.registerStructTypes[dest] = info.nameHash;
  LocalPlace base{dest, false, CoreType::CUSTOM, info.nameHash};
  for (u32 i = 0; i < info.fieldCount; ++i) {
    LocalPlace field;
    if (!ResolveLocalFieldAt(base, info, i, true, &field)) return false;
    if (field.arrayLength == 0) {
      builder.EmitInstruction(OP_LOCAL_STORE, 0, field.reg, args[i]);
    } else {
      StructArrayValueInfo array;
      if (!GetArrayValue(args[i], &array)) return false;
      CopyArrayElements(args[i], array, dest, &field);
    }
  }
  return !hadError;
}

inline u16 IRLowering::CopyArgumentValue(u16 source) {
  u16 copy = AllocateRegister();
  CoreType type = GetRegisterType(source);
  SetRegisterType(copy, type);
  u32 storage = source < MAX_REGISTERS ? program.registerStorageInfo[source] : 0;
  u32 structHash = source < MAX_REGISTERS ? program.registerStructTypes[source] : 0;
  program.registerStructTypes[copy] = structHash;
  StructArrayValueInfo array;
  if (GetArrayValue(source, &array)) {
    if (array.elemStructHash) {
      u32 canonical = LookupOrRegisterStructType(array.elemStructHash);
      if (canonical) array.elemStructHash = canonical;
    }
    RegisterLocalArray(copy, array.elemType, array.elemStructHash, array.length, 0);
    CopyArrayElements(source, array, copy);
  } else {
    // Pointer parameters copy the pointer value, preserving its pointee. Plain
    // values do not inherit the caller's address-taken or storage metadata.
    if (storage & IRProgram::STORAGE_IS_PTR) {
      program.registerStorageInfo[copy] = storage;
      DeclarePointerVariable(copy, source);
    }
    builder.EmitInstruction(OP_STORE_REG, copy, source);
  }
  return copy;
}

// ============= Pointer arguments =============

inline OverloadTypeMask IRLowering::ArgumentOverloadMask(NodeRef argument, u16 reg) {
  bool isRegister = IR::IsRegister(reg);
  if (IsPointerArgument(argument, reg)) {
    CoreType pointee =
        static_cast<CoreType>((program.registerStorageInfo[reg] >> 8) & 0xFF);
    u32 customHash =
        pointee == CoreType::CUSTOM ? program.registerStructTypes[reg] : 0;
    return MakeOverloadMask(pointee, customHash) | OVERLOAD_POINTER_MASK;
  }
  CoreType type = GetRegisterType(reg);
  u32 customHash = type == CoreType::CUSTOM && isRegister
                       ? program.registerStructTypes[reg] : 0;
  return MakeOverloadMask(type, customHash);
}

inline void IRLowering::BindPointerParameter(const FunctionCallData &call,
                                             const FunctionDeclData &function,
                                             u32 index, u16 arg) {
  NodeRef argument = index < call.arguments.count ? call.arguments[index] : NodeRef::Null();
  if (InPointerLoop()) {
    // Checked when the loop ends, against every target it can hold.
    pointerEvents.Push(pool, {PointerEvent::ARGUMENT, false, arg, 0,
                              pointerEventArguments.count, NodeRef::Null()});
    pointerEventArguments.Push(pool, {arg, argument, function.name.nameHash, index});
  } else if (auto problem = pointerProblems.find(arg); problem != pointerProblems.end()) {
    ReportPointerArgumentProblem(argument, function.name.nameHash, index, problem->second);
  }
  // The copy keeps the pointer's target, so writes through it reach the
  // caller's variable, and two parameters given the same address alias.
  u32 nameHash = function.parameters[index].first.nameHash;
  u16 reg = CopyArgumentValue(arg);
  BindVariable(nameHash, reg).initialized = true;
  program.registerNameHashes[reg] = nameHash;
}

inline void IRLowering::ReportPointerArgumentProblem(NodeRef argument,
                                                     u32 functionNameHash,
                                                     u32 index,
                                                     PointerProblem problem) {
  if (argument.IsValid() && !reportedPointerArguments.insert(argument.packed).second)
    return;
  const char *reason = "";
  switch (problem) {
  case PointerProblem::NON_LOCAL:
    reason = "points to a resource, stage input or output, or shared "
             "memory; copy the value into a local variable, pass `^local` "
             "and store the result back";
    break;
  case PointerProblem::TEMPORARY:
    reason = "points to a temporary copy; pass the address of a local "
             "variable, one of its struct fields or an array element, not "
             "a vector component, matrix column or computed value";
    break;
  case PointerProblem::WHOLE_ARRAY:
    reason = "points to a whole array; pass a pointer to one element "
             "(`^values[i]`) or wrap the array in a struct";
    break;
  }
  char msg[384];
  snprintf(msg, sizeof(msg), "Error: pointer argument %u of '%s' %s\n",
           index + 1, ReverseLookup::GetString(functionNameHash).c_str(), reason);
  ReportErrorAt(argument, msg);
}

inline bool IRLowering::CheckPointerWrite(NodeRef target, u16 pointer) {
  if (InPointerLoop()) {
    // At loop exit check every target that can reach this write.
    pointerEvents.Push(pool, {PointerEvent::STORE, false, pointer, 0, 0, target});
  } else if (auto problem = pointerProblems.find(pointer); problem != pointerProblems.end()) {
    ReportPointerStoreProblem(target, problem->second);
    return false;
  }
  return true;
}

inline void IRLowering::ReportPointerStoreProblem(NodeRef target,
                                                  PointerProblem problem) {
  if (target.IsValid() && !reportedPointerArguments.insert(target.packed).second)
    return;
  const char *reason = "";
  switch (problem) {
  case PointerProblem::NON_LOCAL:
    reason = "a resource, stage input or output, or shared memory";
    break;
  case PointerProblem::TEMPORARY:
    reason = "a temporary copy (a vector component, matrix column or "
             "computed value)";
    break;
  case PointerProblem::WHOLE_ARRAY:
    reason = "a whole array";
    break;
  }
  char msg[256];
  snprintf(msg, sizeof(msg),
           "Error: this write through a pointer would be lost: the pointer "
           "points to %s; assign to the place directly\n", reason);
  ReportErrorAt(target, msg);
}

inline void IRLowering::ReportNonLocalPointerVariable(u16 source) {
  for (u32 i = 0; i < nonLocalAddresses.count; i++) {
    NonLocalAddress &address = nonLocalAddresses[i];
    if (address.reg != source) continue;
    ReportErrorAt(address.node,
                  "Error: a pointer variable can't point to a resource, stage "
                  "input or output, or shared memory; copy the value into a "
                  "local variable and point to that\n");
    address.reg = 0xFFFF;
    return;
  }
}

inline OverloadTypeMask IRLowering::ParameterMask(
    const FunctionDeclData &fn, u32 index, const OverloadTypeMask *arguments) {
  return FunctionParameterMask(ast, fn, index, arguments, [&](u32 hash) {
    return MakeOverloadMaskFromResolvedTypeHash(hash);
  });
}

// An argument mask describes a single type, possibly the pointee of a
// pointer. A parameter mask can instead describe an entire constraint.
inline std::string OverloadArgumentType(OverloadTypeMask argument) {
  const OverloadTypeMask type = argument & ~OVERLOAD_POINTER_MASK;
  if (type & OVERLOAD_CUSTOM_MASK)
    return ReverseLookup::GetString(static_cast<u32>(type));
  if (type == 0) return "another type";
  return ReverseLookup::GetString(SymbolTable::GetCoreTypeNameHash(
      static_cast<CoreType>(std::countr_zero(type))));
}

inline bool IRLowering::ReportArgumentMismatch(
    const FunctionCallData &call, const FunctionDeclData &function,
    const OverloadTypeMask *argMasks, u32 argCount) {
  if (function.parameters.count != argCount) return false;
  u32 mismatch = argCount;
  for (u32 i = 0; i < argCount; i++) {
    const OverloadTypeMask paramMask = ParameterMask(function, i, argMasks);
    if (OverloadMaskMatches(paramMask, argMasks[i])) continue;
    bool pointerInvolved =
        ((paramMask | argMasks[i]) & OVERLOAD_POINTER_MASK) != 0;
    if (!pointerInvolved) {
      const auto *param = function.genericIndex == UINT32_MAX ? nullptr
          : &ast->genericSignatures[function.genericIndex].parameters[i];
      auto name = ReverseLookup::GetString(function.name.nameHash);
      auto type = ReverseLookup::GetString(function.parameters[i].second.nameHash);
      char message[384];
      if (param && param->allowedTypes && param->first != i) {
        snprintf(message, sizeof(message),
                 "Error: arguments %u and %u of '%s' must agree on the type of '%s'\n",
                 param->first + 1, i + 1, name.c_str(), type.c_str());
      } else if (!param) {
        snprintf(message, sizeof(message),
                 "Error: no matching overload of '%s'. Candidate expects %s for argument %u, got %s\n",
                 name.c_str(), type.c_str(), i + 1, OverloadArgumentType(argMasks[i]).c_str());
      } else {
        snprintf(message, sizeof(message),
                 "Error: no matching overload of '%s'. Argument %u does not match '%s' in this candidate\n",
                 name.c_str(), i + 1, type.c_str());
      }
      ReportErrorAt(i < call.arguments.count ? call.arguments[i] : NodeRef::Null(), message);
      return true;
    }
    if (mismatch == argCount) mismatch = i;
  }
  if (mismatch == argCount) return false;

  std::string name = ReverseLookup::GetString(function.name.nameHash);
  std::string type =
      ReverseLookup::GetString(function.parameters[mismatch].second.nameHash);
  bool wantsPointer = IsPointerParameter(function, mismatch);
  bool hasPointer = (argMasks[mismatch] & OVERLOAD_POINTER_MASK) != 0;
  char msg[384];
  if (wantsPointer && !hasPointer) {
    snprintf(msg, sizeof(msg),
             "Error: argument %u of '%s' must be a pointer (%s^); pass the "
             "address of a local variable, as in `^value`\n",
             mismatch + 1, name.c_str(), type.c_str());
  } else if (!wantsPointer) {
    snprintf(msg, sizeof(msg),
             "Error: argument %u of '%s' takes a value of type %s, not a "
             "pointer; dereference it (`ptr^`)\n",
             mismatch + 1, name.c_str(), type.c_str());
  } else {
    const std::string passed = OverloadArgumentType(argMasks[mismatch]);
    snprintf(msg, sizeof(msg),
             "Error: argument %u of '%s' must point to %s, but the pointer "
             "passed points to %s\n",
             mismatch + 1, name.c_str(), type.c_str(), passed.c_str());
  }
  ReportErrorAt(mismatch < call.arguments.count ? call.arguments[mismatch]
                                                : NodeRef::Null(),
                msg);
  return true;
}

inline bool IRLowering::ReportInvalidBuiltinArgument(
    const FunctionCallData &call, const u16 *args, u32 argCount, bool allowArray) {
  for (u32 i = 0; i < argCount; i++) {
    NodeRef argument = i < call.arguments.count ? call.arguments[i] : NodeRef::Null();
    if (!allowArray && IsArrayValue(args[i]) &&
        GetResourceHandleType(argument, args[i]) == CoreType::INVALID) {
      ReportErrorAt(argument, "Error: cannot pass a whole array to a built-in function or type constructor\n");
      return true;
    }
    if (!IsPointerArgument(argument, args[i])) continue;
    std::string name = call.name.isHashOnly()
                           ? ReverseLookup::GetString(call.name.nameHash)
                           : call.name.ToString(sourceBase);
    char msg[256];
    snprintf(msg, sizeof(msg),
             "Error: argument %u of '%s' is a pointer, but '%s' takes "
             "values; dereference it (`ptr^`)\n",
             i + 1, name.c_str(), name.c_str());
    ReportErrorAt(argument, msg);
    return true;
  }
  return false;
}

inline bool IRLowering::ReportStructMethodArgumentMismatch(
    const StructData *structData, const FunctionCallData &call,
    const OverloadTypeMask *argMasks, u32 argCount) {
  for (u32 i = 0; i < structData->methodIndices.count; i++) {
    u32 index = structData->methodIndices[i];
    if (index >= symbols->functions.count) continue;
    const FunctionData &method = symbols->functions[index];
    if (method.name.nameHash != call.name.nameHash ||
        method.paramTypeMasks.count != argCount) {
      continue;
    }
    NodeRef methodRef;
    methodRef.packed = method.astNodeIndex;
    if (methodRef.Type() != ASTNodeType::FUNCTION) continue;
    return ReportArgumentMismatch(call, ast->GetFunction(methodRef),
                                  argMasks, argCount);
  }
  return false;
}

inline void IRLowering::LowerEnumPatternBody(NodeRef pattern, u16 receiver,
                                             const EnumData &enumData) {
  const PatternMatchData &match = ast->GetPatternMatch(pattern);
  CallExpressionScope expressions(nodeRegisters);
  bool sumType = (enumData.flags & EnumData::IS_SUM_TYPE) != 0;
  u16 tag = receiver;
  if (sumType) {
    tag = AllocateRegister();
    SetRegisterType(tag, CoreType::INT);
    builder.EmitInstruction(OP_ENUM_TAG, tag, receiver);
  }
  u16 matched = AllocateRegister();
  SetRegisterType(matched, CoreType::BOOL);
  builder.EmitInstruction(OP_STORE_REG, matched, builder.EmitConstantBool(false));
  for (u32 a = 0; a < match.arms.count; ++a) {
    const PatternMatchData &arm = ast->GetPatternMatch(match.arms[a]);
    BindingScope armScope(*this);
    nodeRegisters.entries.clear();
    u32 variantIndex = 0xFFFFFFFF;
    for (u32 v = 0; !arm.isDefault && v < enumData.variants.count; ++v) {
      if (enumData.variants[v].name.nameHash == arm.variantHash) { variantIndex = v; break; }
    }
    u16 condition = AllocateRegister();
    SetRegisterType(condition, CoreType::BOOL);
    builder.EmitInstruction(OP_NOT, condition, matched);
    if (!arm.isDefault) {
      if (variantIndex == 0xFFFFFFFF) {
        ReportError("Error: unknown enum variant in pattern arm\n");
        return;
      }
      u32 value = sumType ? variantIndex : enumData.variants[variantIndex].value;
      u16 expected = GetRegisterType(tag) == CoreType::UINT ? EmitConstantUint(value) : EmitConstantInt(static_cast<s32>(value));
      u16 equal = AllocateRegister();
      SetRegisterType(equal, CoreType::BOOL);
      builder.EmitInstruction(OP_IEQ, equal, tag, expected);
      u16 both = AllocateRegister();
      SetRegisterType(both, CoreType::BOOL);
      builder.EmitInstruction(OP_AND, both, equal, condition);
      condition = both;
    }
    u32 branch = builder.currentInstruction;
    builder.EmitInstruction(OP_BRANCH, 0, condition);
    u32 bodyStart = builder.currentInstruction;
    builder.EmitInstruction(OP_STORE_REG, matched, builder.EmitConstantBool(true));
    if (variantIndex != 0xFFFFFFFF) {
      const EnumData::Variant &variant = enumData.variants[variantIndex];
      u32 payloadIndex = 0;
      for (u32 f = 0; f < variant.associatedTypes.count; ++f) {
        CoreType type = variant.associatedTypes[f];
        u32 hash = f < variant.associatedTypeHashes.count ? variant.associatedTypeHashes[f] : 0;
        u32 width = GetEnumPayloadFieldCount(type, hash);
        if (f < arm.bindings.count && arm.bindings[f].first.nameHash != Utils::HashStr("_")) {
          u32 name = arm.bindings[f].first.nameHash;
          u32 slot = payloadIndex;
          u16 value = ReadEnumPayloadValue(receiver, &slot, type, hash);
          auto &binding = BindVariable(name, value);
          binding.initialized = true;
          if (type == CoreType::CUSTOM) binding.structHash = program.registerStructTypes[value];
        }
        payloadIndex += width;
      }
    }
    LogPointerEvent(PointerEvent::BRANCH_BEGIN);
    LogPointerEvent(PointerEvent::ARM);
    controlDepth++;
    if (arm.body.Type() == ASTNodeType::BLOCK) {
      // A block ending in a bare expression yields that expression.
      const BlockData &block = ast->GetBlock(arm.body);
      NodeRef savedImplicit = implicitReturnStatement;
      implicitReturnStatement = block.PatternArmResult();
      LowerBlock(arm.body);
      implicitReturnStatement = savedImplicit;
    } else {
      StoreInlineReturn(arm.body, LowerExpression(arm.body));
      builder.EmitInstruction(OP_STORE_REG, inlineReturnFlagReg, builder.EmitConstantBool(true));
    }
    controlDepth--;
    LogPointerEvent(PointerEvent::BRANCH_END, true);
    u32 merge = builder.currentInstruction;
    builder.EmitInstruction(OP_NOP, 0, 0);
    program.SetBranchTargets(branch, bodyStart, merge);
    program.structureInfo[branch] = IRProgram::PackStructure(IRProgram::STRUCT_IF_HEADER, merge);
  }
}

// Select the receiver before evaluating the arguments. A struct place
// remains a reference, so changes through an alias are visible in the body.
inline IRLowering::MethodReceiver IRLowering::PrepareMethodReceiver(NodeRef object) {
  bool isConst = false;
  LocalPlace place;
  if (ResolveLocalPlace(object, false, &place, true) && !place.arrayLength &&
      place.type == CoreType::CUSTOM && LookupStructDataByHash(place.structHash)) {
    if (place.isPointer) {
      // Text backends may spell the access path more than once.
      CaptureTargetIndices(object);
      if (!ResolveLocalPlace(object, true, &place, true)) return {};
    }
    if (const auto *root = FindBinding(place.rootNameHash)) {
      // Const on a pointer prevents rebinding it. Const on self or a
      // value protects the receiver and its fields from mutation.
      isConst = root->isConst &&
                (root->reg == currentStructMethodSelfReg || !IsPointerValue(root->reg));
    }
    return {place.reg, isConst, place.inStorage};
  }

  // Keep the address of a storage buffer element across argument evaluation.
  // Loading a value here would lose writes through self and break aliasing.
  StoragePlace storage;
  if (ResolveStoragePlace(object, false, &storage) && !storage.arrayLength &&
      storage.type == CoreType::CUSTOM && LookupStructDataByHash(storage.structHash)) {
    CaptureTargetIndices(object);
    if (!ResolveStoragePlace(object, true, &storage)) return {};
    return {storage.reg, false, true};
  }

  // A field or element reached through a read-only resource stays
  // read-only when loaded as a value for a method call.
  NodeRef root = object;
  while (root.Type() == ASTNodeType::ARRAY_ACCESS || root.Type() == ASTNodeType::MEMBER_ACCESS) {
    if (root.Type() == ASTNodeType::ARRAY_ACCESS) root = ast->GetArrayAccess(root).array;
    else if (!ast->GetMemberAccess(root).isModuleQualified) root = ast->GetMemberAccess(root).object;
    else break;
  }
  if (root.Type() == ASTNodeType::IDENTIFIER) {
    const auto &ident = ast->GetIdentifier(root);
    if (ident.identifierKind == SpecialIdentifier::RESOURCES) isConst = true;
    else if (const auto *binding = FindBinding(ident.name.nameHash)) isConst = binding->isConst;
    else if (ReceiverFieldOffset(ident.name.nameHash) != INVALID_INDEX) isConst = currentStructMethodIsConst;
  }
  u16 value = LowerExpression(object);
  if (IsPointerArgument(object, value)) {
    ReportErrorAt(object, "Error: dereference a pointer before calling a method on its value\n");
    return {};
  }
  return {value, isConst};
}

// TypeHashes also includes placeholders and internal types.
inline bool HasBuiltinConstructor(CoreType type) {
  return (type >= CoreType::BOOL && type <= CoreType::MAT4) || Is64BitType(type);
}

inline u16 IRLowering::LowerFunctionCall(NodeRef ref, bool &integerCast) {
  const FunctionCallData &call = ast->GetFunctionCall(ref);
  // Implicit-LOD sampling and derivatives need fragment quads. The parser
  // checks stage bodies; this also covers helper functions, whose stage is
  // only known once a stage calls them. Check before a dynamic texture array
  // call expands into one call per element, so it's reported once.
  const auto *builtin = (call.flags & FunctionCallFlags::IS_INTRINSIC)
                            ? &StdLib::INTRINSICS[call.intrinsicIndex] : nullptr;
  if (builtin) {
    const StdLib::IntrinsicData &data = *builtin;
    char stageMsg[256];
    if (StdLib::FormatDerivativeStageError(
            static_cast<StdLib::Intrinsic>(data.enumIndex), currentStage,
            stageMsg, sizeof(stageMsg))) {
      std::string error = std::string("Error: ") + stageMsg + "\n";
      ReportErrorAt(ref, error.c_str());
      // Give the result the call's normal type (float4 for a sample, the
      // argument's type for a derivative) so storing or returning it doesn't
      // add a conversion error on top of this one.
      u16 dest = AllocateRegister();
      TypeMask returnTypes = data.returnTypes;
      if (std::has_single_bit(returnTypes)) {
        SetRegisterType(dest, static_cast<CoreType>(std::countr_zero(returnTypes)));
      } else if (call.arguments.count > 0) {
        SetRegisterType(dest, GetRegisterType(LowerExpression(call.arguments[0])));
      }
      return dest;
    }
  }

  const bool methodCall = (call.flags & FunctionCallFlags::IS_METHOD_CALL) &&
                          !call.moduleObject.IsNull();
  const auto receiver = methodCall ? PrepareMethodReceiver(call.moduleObject) : MethodReceiver{};
  const u16 receiverReg = receiver.reg;
  if (methodCall && receiverReg == IR::UnusedOperand) {
    return InvalidValue();
  }

  // Collect argument registers. Use a 16-slot stack buffer for normal calls
  // (including mat4 construction) and fall back to the IR pool for wider calls.
  // Unused slots hold the 0xFFFF sentinel.
  const u32 argCount = call.arguments.count;
  const u32 argSlots = argCount < 16 ? 16 : argCount;
  u16 stackArgs[16] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                       0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                       0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
  u16 *args = stackArgs;
  if (argSlots > 16) {
    args = static_cast<u16 *>(
        pool->Allocate(argSlots * sizeof(u16), alignof(u16)));
    if (!args) {
      ReportErrorAt(ref, "Error: out of IR memory while lowering function call arguments\n");
      return 0;
    }
    for (u32 i = 0; i < argSlots; i++) {
      args[i] = 0xFFFF;
    }
  }
  const u32 lastEffect = LastEffectfulOperand(call.arguments);
  const bool textureOp = builtin && (builtin->flags & StdLib::IntrinsicFlags::TEXTURE_OP);
  const bool imageStore = textureOp &&
      static_cast<StdLib::Intrinsic>(builtin->enumIndex) == StdLib::Intrinsic::STORE;
  TextureSelection selection;
  for (u32 i = 0; i < argCount; i++) {
    const bool alreadyDiagnosed = hadError;
    ExpressionUse use = !builtin || textureOp ? ExpressionUse::Argument : ExpressionUse::Value;
    if (imageStore && i == 0) use = ExpressionUse::ImageTarget;
    const NodeRef argument = call.arguments[i];
    const ResourceData *textures = textureOp && !imageStore && i == 0 &&
        argument.Type() == ASTNodeType::ARRAY_ACCESS
        ? FindTextureArrayResource(ast->GetArrayAccess(argument).array) : nullptr;
    if (textures) {
      args[i] = LowerTextureArrayElement(argument, *textures, &selection);
      // A later argument can modify the variable that chooses the texture.
      if (selection.count && i < lastEffect) selection.index = CaptureOperand(selection.index);
    } else {
      args[i] = LowerExpression(argument, use);
      if (i < lastEffect) args[i] = CaptureOperand(args[i]);
    }
    // The failed argument already has a diagnostic. Its missing type
    // cannot tell us whether the surrounding overload exists.
    if (!alreadyDiagnosed && hadError &&
        (args[i] == IR::UnusedOperand || GetRegisterType(args[i]) == CoreType::INVALID)) {
      return InvalidValue();
    }
  }

  u16 dest = AllocateRegister();

  // A void invocation has effects but never defines a value. Preserve its
  // type for the expression check without reading an unwritten register.
  auto copyResult = [&](u16 result) {
    CoreType type = GetRegisterType(result);
    SetRegisterType(dest, type);
    if (type == CoreType::VOID || type == CoreType::INVALID) return dest;
    builder.EmitInstruction(OP_STORE_REG, dest, result);
    if (auto it = enumReceiverTypes.find(result); it != enumReceiverTypes.end())
      enumReceiverTypes[dest] = it->second;
    if ((type == CoreType::CUSTOM || type == CoreType::ENUM) &&
        IR::IsRegister(dest) && IR::IsRegister(result))
      program.registerStructTypes[dest] = program.registerStructTypes[result];
    return dest;
  };

  // Method calls have a receiver rather than an enum type qualifier.
  if (!call.moduleObject.IsNull() && !(call.flags & FunctionCallFlags::IS_METHOD_CALL)) {
    if (const EnumData *enumeration = ResolveEnumQualifier(call.moduleObject)) {
      const EnumData &enumData = *enumeration;

      // Find the variant by name
      u32 variantIndex = 0xFFFFFFFF;
      for (u32 v = 0; v < enumData.variants.count; v++) {
        if (enumData.variants[v].name.nameHash == call.name.nameHash) {
          variantIndex = v;
          break;
        }
      }

      if (variantIndex != 0xFFFFFFFF) {
        // Extra or missing payload arguments would be silently ignored.
        u32 expectedArgs = enumData.variants[variantIndex].associatedTypes.count;
        if (argCount != expectedArgs) {
          char msg[192];
          snprintf(msg, sizeof(msg),
                   "Error: enum variant constructor expects %u argument(s), "
                   "got %u\n",
                   expectedArgs, argCount);
          ReportError(msg);
          return 0;
        }
        // Register the enum as a struct type if not already done
        u32 enumStructHash =
            LookupOrRegisterStructType(enumData.name.nameHash);

        // A payload keeps its declared shape: a vector for a scalar field
        // would spill into the next field's storage, or be cut short. Its
        // scalar kind converts like an assignment, and slots shared with
        // another type hold its bits as floats.
        const EnumData::Variant &variant = enumData.variants[variantIndex];
        // Struct, matrix and bool vector payloads are written one scalar
        // slot at a time, and so is a payload of more than four fields,
        // which OP_ENUM_CONSTRUCT has no operands for.
        bool flatten = argCount > 4;
        for (u32 i = 0; i < argCount; i++) {
          CoreType type = variant.associatedTypes[i];
          u32 hash = i < variant.associatedTypeHashes.count
                         ? variant.associatedTypeHashes[i] : 0;
          flatten |= (mask(type) & (TypeMasks::MATRIX_TYPES | TypeMasks::BOOL_VECTORS)) != 0 ||
                     (type == CoreType::CUSTOM && hash != 0 && !IsSumEnumTypeHash(hash));
        }
        u32 slot = 0;
        for (u32 i = 0; i < argCount; i++) {
          CoreType type = variant.associatedTypes[i];
          u32 hash = i < variant.associatedTypeHashes.count
                         ? variant.associatedTypeHashes[i] : 0;
          if (!CheckStoreShape(call.arguments[i], args[i], type, hash)) {
            SetRegisterType(dest, CoreType::INVALID);
            return dest;
          }
          args[i] = ConvertRegisterToType(args[i], type);
          if (!flatten)
            args[i] = EnumPayloadToSlots(call.arguments[i], args[i], type,
                                         enumStructHash, slot);
          slot += GetEnumPayloadFieldCount(type, hash);
        }

        if (flatten) {
          PoolArray<PayloadScalar> scalars;
          for (u32 i = 0; i < argCount; i++) {
            u32 hash = i < variant.associatedTypeHashes.count
                           ? variant.associatedTypeHashes[i] : 0;
            if (!FlattenEnumPayload(call.arguments[i], args[i],
                                    variant.associatedTypes[i], hash, scalars)) {
              SetRegisterType(dest, CoreType::INVALID);
              return dest;
            }
          }
          // The enum struct holds at most 64 payload slots
          // (RegisterEnumAsStructType).
          if (scalars.count > 64) {
            ReportErrorAt(ref, "Error: an enum variant's payload can hold at most "
                               "64 scalars; split it across variants\n");
            SetRegisterType(dest, CoreType::INVALID);
            return dest;
          }
          u16 current = AllocateRegister();
          SetRegisterType(current, CoreType::CUSTOM);
          program.registerStructTypes[current] = enumStructHash;
          builder.EmitInstruction(OP_ENUM_CONSTRUCT, current, IR::InvalidOperand,
                                  IR::InvalidOperand, IR::InvalidOperand,
                                  IR::InvalidOperand);
          program.metadata[builder.currentInstruction - 1] =
              (variantIndex << 16) |
              (enumData.name.nameHash & 0xFF);
          for (u32 s = 0; s < scalars.count; s++) {
            u16 scalar = EnumPayloadToSlots(ref, scalars[s].reg, scalars[s].type,
                                            enumStructHash, s);
            u16 next = AllocateRegister();
            SetRegisterType(next, CoreType::CUSTOM);
            program.registerStructTypes[next] = enumStructHash;
            builder.EmitInstruction(OP_STRUCT_INSERT, next, current,
                                    static_cast<u16>(1 + s), scalar);
            program.metadata[builder.currentInstruction - 1] = enumStructHash;
            current = next;
          }
          builder.EmitInstruction(OP_STORE_REG, dest, current);
          SetRegisterType(dest, CoreType::CUSTOM);
          program.registerStructTypes[dest] = enumStructHash;
          return dest;
        }

        // Emit OP_ENUM_CONSTRUCT
        // operands[0..3] = argument values (field data)
        builder.EmitInstruction(OP_ENUM_CONSTRUCT, dest, args[0], args[1],
                                args[2], args[3]);
        // metadata = (variantIndex << 16) | (argCount << 8) | enumStructHash
        // lower bits
        program.metadata[builder.currentInstruction - 1] =
            (variantIndex << 16) | (argCount << 8) |
            (enumData.name.nameHash & 0xFF);

        // Set register type to the enum struct type
        SetRegisterType(dest, CoreType::CUSTOM);
        program.registerStructTypes[dest] = enumStructHash;

        return dest;
      }
    }
  }

  // A method call is resolved on its receiver. A free function with the
  // same name must never be selected just because the method is missing.
  if (methodCall) {
    u32 receiverStructHash = IR::IsRegister(receiverReg)
                                 ? program.registerStructTypes[receiverReg] : 0;
    const EnumData *owner = nullptr;
    if (IsArrayValue(receiverReg)) {
      ReportErrorAt(ref, "Error: a method needs a single receiver, not an array\n");
      SetRegisterType(dest, CoreType::INVALID);
      return dest;
    }
    if (receiverStructHash != 0) {
      if (LookupStructDataByHash(receiverStructHash)) {
        u16 methodResult = TryLowerStructMethodCall(
            ref, call, receiver, args, argCount, dest);
        if (methodResult != IR::UnusedOperand) return methodResult;
      }
      owner = SymbolTable::ResolveEnumDataByHash(symbols, receiverStructHash);
    } else if (IR::IsRegister(receiverReg)) {
      auto it = enumReceiverTypes.find(receiverReg);
      if (it != enumReceiverTypes.end()) owner = it->second;
    } else if (call.moduleObject.Type() == ASTNodeType::MEMBER_ACCESS) {
      // A folded enum member can share its constant with unrelated integers.
      // Look up its declaration from the expression, never from that value.
      const auto &access = ast->GetMemberAccess(call.moduleObject);
      if (access.isModuleQualified) owner = ResolveEnumQualifier(access.object);
    }
    if (owner) {
      u16 result = TryInlineFunction(ref, call, args, argCount, owner, receiverReg);
      if (result != IR::UnusedOperand) return result;
    } else {
      ReportErrorAt(call.moduleObject,
                    "Error: method calls require a struct or enum receiver\n");
    }
    SetRegisterType(dest, CoreType::INVALID);
    return dest;
  }

  if (builtin) {
    bool hasExplicitSampler = false;
    if (ReportInvalidBuiltinArgument(call, args, argCount) ||
        (textureOp && !CheckTextureArguments(ref, call, args, *builtin, hasExplicitSampler))) {
      SetRegisterType(dest, CoreType::INVALID);
      return dest;
    }
    // The 32-bit overload sets include operations that have no matching
    // Float64/Int64 SPIR-V instruction (e.g. sin and 32-bit bitcasts).
    // Only admit verified shapes, including for pointer and atomic calls.
    bool wide = false;
    for (u32 i = 0; i < argCount; ++i) wide |= Is64BitType(GetRegisterType(args[i]));
    if (wide) {
      using Intrinsic = StdLib::Intrinsic;
      const CoreType first = GetRegisterType(args[0]);
      const CoreType scalar = CoreTypeScalarType(first);
      const bool fp = scalar == CoreType::DOUBLE;
      const bool numeric = fp || scalar == CoreType::INT64 || scalar == CoreType::UINT64;
      const bool vector = GetVectorDimension(first) > 1;
      bool valid = true;
      bool splat = false;
      const Intrinsic fn = static_cast<Intrinsic>(builtin->enumIndex);
      switch (fn) {
      case Intrinsic::SELECT: break; // Checked below.
      case Intrinsic::MIN: case Intrinsic::MAX: case Intrinsic::CLAMP:
        valid = numeric;
        splat = true;
        break;
      case Intrinsic::ABS: case Intrinsic::SIGN:
        valid = fp || scalar == CoreType::INT64;
        break;
      case Intrinsic::FLOOR: case Intrinsic::CEIL: case Intrinsic::ROUND:
      case Intrinsic::TRUNC: case Intrinsic::FRACT: case Intrinsic::SQRT:
      case Intrinsic::RSQRT: case Intrinsic::FMA: case Intrinsic::IS_NAN:
      case Intrinsic::IS_INF: case Intrinsic::IS_FINITE:
        valid = fp;
        break;
      case Intrinsic::DOT: case Intrinsic::LENGTH: case Intrinsic::DISTANCE:
      case Intrinsic::NORMALIZE: case Intrinsic::REFLECT: case Intrinsic::FACEFORWARD:
        valid = fp && vector;
        break;
      case Intrinsic::CROSS: valid = first == CoreType::DOUBLE3; break;
      case Intrinsic::TRANSPOSE: case Intrinsic::INVERSE: case Intrinsic::DETERMINANT:
        valid = IsFloat64Type(first) && CoreTypeMatrixDimension(first);
        break;
      default: valid = false; break;
      }
      for (u32 i = 1; valid && fn != Intrinsic::SELECT && i < argCount; ++i) {
        const CoreType type = GetRegisterType(args[i]);
        if (type == first) continue;
        if (splat && (mask(type) & TypeMasks::SCALAR_TYPES) && type != CoreType::BOOL &&
            (type == scalar || (!Is64BitType(type) && (fp || type != CoreType::FLOAT)))) {
          args[i] = ConvertRegisterToType(args[i], scalar);
          if (vector) args[i] = SplatScalar(args[i], first);
        } else valid = false;
      }
      if (!valid) {
        ReportErrorAt(ref, "Error: no matching 64-bit overload for this intrinsic\n");
        return InvalidValue();
      }
    }
    if (textureOp && !imageStore) {
      EmitTextureCall(dest, call, args, hasExplicitSampler, selection);
      return dest;
    }
    using Intrinsic = StdLib::Intrinsic;
    Intrinsic intrinsic = static_cast<Intrinsic>(builtin->enumIndex);
    OpCode op = OP_NOP;

    switch (intrinsic) {
    case Intrinsic::ABS: {
      CoreType argType = GetRegisterType(args[0]);
      op = (mask(argType) & TypeMasks::FLOAT_TYPES) ? OP_FABS : OP_IABS;
      break;
    }
    case Intrinsic::MIN:
    case Intrinsic::MAX: {
        bool isMin = intrinsic == Intrinsic::MIN;
        CoreType argType = GetRegisterType(args[0]);
        // The opcode is picked from the first argument. The backends
        // splat scalars and convert int/uint, but not float/integer or
        // bool, so reject those mixes here rather than in SPIR-V
        // validation.
        constexpr TypeMask INTEGER_TYPES = TypeMasks::INT_TYPES | TypeMasks::UINT_TYPES;
        auto numericKind = [&](CoreType type) {
            if (mask(type) & TypeMasks::FLOAT_TYPES) return 1;
            if (mask(type) & INTEGER_TYPES) return 2;
            return 0;
        };
        int kind = numericKind(argType);
        for (u32 i = 0; i < argCount; i++) {
            CoreType type = GetRegisterType(args[i]);
            if (numericKind(type) == 0 || numericKind(type) != kind) {
                char msg[192];
                snprintf(msg, sizeof(msg),
                         "Error: '%s' argument %u is %s, but argument 1 is %s; "
                         "use all float or all integer arguments\n",
                         isMin ? "min" : "max", i + 1, CoreTypeToString(type),
                         CoreTypeToString(argType));
                if (kind == 0)
                    snprintf(msg, sizeof(msg),
                             "Error: '%s' argument 1 is %s; expected a float "
                             "or integer scalar or vector\n",
                             isMin ? "min" : "max", CoreTypeToString(argType));
                ReportErrorAt(call.arguments[i], msg);
                return 0;
            }
        }
        if (kind == 1)
            op = isMin ? OP_FMIN : OP_FMAX;
        else if (mask(argType) & TypeMasks::UINT_TYPES)
            op = isMin ? OP_UMIN : OP_UMAX;
        else
            op = isMin ? OP_IMIN : OP_IMAX;
        // min/max are variadic: reduce left to right, min(a, b, c) =
        // min(min(a, b), c). The last step is emitted below like any binary
        // intrinsic, so clear consumed arguments out of its operand slots.
        for (u32 i = 2; i < argCount; i++) {
            u16 partial = AllocateRegister();
            builder.EmitInstruction(op, partial, args[0], args[1]);
            SetRegisterType(partial, argType);
            args[0] = partial;
            args[1] = args[i];
            args[i] = 0xFFFF;
        }
        break;
    }
    case Intrinsic::CLAMP: {
      CoreType argType = GetRegisterType(args[0]);
      if (mask(argType) & TypeMasks::FLOAT_TYPES)
        op = OP_FCLAMP;
      else if (mask(argType) & TypeMasks::UINT_TYPES)
        op = OP_UCLAMP;
      else
        op = OP_ICLAMP;
      break;
    }
    case Intrinsic::MOD: {
      CoreType argType = GetRegisterType(args[0]);
      op = (mask(argType) & TypeMasks::FLOAT_TYPES) ? OP_FMOD : OP_IMOD;
      break;
    }
    case Intrinsic::SINCOS: {
      u16 sinDest = dest;
      u16 cosDest = AllocateRegister();
      builder.EmitInstruction(OP_SIN, sinDest, args[0]);
      builder.EmitInstruction(OP_COS, cosDest, args[0]);
      return sinDest;
    }
    case Intrinsic::BARRIER:
    case Intrinsic::MEMORY_BARRIER:
    case Intrinsic::STORAGE_BARRIER: {
      if (currentStage != ShaderStage::Compute) {
        ReportError("Error: barrier intrinsics are only available in "
                    "compute shaders\n");
        return 0;
      }
      op = IntrinsicToOpcode(intrinsic);
      if (op != OP_NOP) {
        builder.EmitInstruction(op, dest, args[0], args[1], args[2]);
        SetRegisterType(dest, CoreType::VOID);
        return dest;
      }
      break;
    }
    case Intrinsic::ATOMIC_ADD:
    case Intrinsic::ATOMIC_MIN:
    case Intrinsic::ATOMIC_MAX:
    case Intrinsic::ATOMIC_AND:
    case Intrinsic::ATOMIC_OR:
    case Intrinsic::ATOMIC_XOR:
    case Intrinsic::ATOMIC_EXCHANGE:
    case Intrinsic::ATOMIC_CMP_EXCHANGE: {
      if (call.arguments.count > 0) {
        args[0] = LowerStoragePointerForAtomic(call.arguments[0]);
      }
      op = IntrinsicToOpcode(intrinsic);
      break;
    }
    case Intrinsic::RCP: {
      u16 one = builder.EmitConstant(1.0f);
      builder.EmitInstruction(OP_FDIV, dest, one, args[0]);
      SetRegisterType(dest, GetRegisterType(args[0]));
      return dest;
    }
    case Intrinsic::LOG10: {
      u16 log2Reg = AllocateRegister();
      builder.EmitInstruction(OP_LOG2, log2Reg, args[0]);
      SetRegisterType(log2Reg, GetRegisterType(args[0]));
      u16 scale = builder.EmitConstant(0.3010299956639812f);
      builder.EmitInstruction(OP_FMUL, dest, log2Reg, scale);
      SetRegisterType(dest, GetRegisterType(args[0]));
      return dest;
    }
    case Intrinsic::F32TOF16: {
      u16 zero = builder.EmitConstant(0.0f);
      u16 pair = AllocateRegister();
      builder.EmitInstruction(OP_VEC_CONSTRUCT, pair, args[0], zero);
      SetRegisterType(pair, CoreType::FLOAT2);
      builder.EmitInstruction(OP_PACK_HALF2X16, dest, pair);
      SetRegisterType(dest, CoreType::UINT);
      return dest;
    }
    case Intrinsic::F16TOF32: {
      u16 pair = AllocateRegister();
      builder.EmitInstruction(OP_UNPACK_HALF2X16, pair, args[0]);
      SetRegisterType(pair, CoreType::FLOAT2);
      builder.EmitInstruction(OP_VEC_EXTRACT, dest, pair, 0);
      SetRegisterType(dest, CoreType::FLOAT);
      return dest;
    }
    case Intrinsic::MODF_SPLIT:
    case Intrinsic::FREXP: {
      // Same registration path as a declared BwslModfResult/BwslFrexpResult,
      // so call results and declared variables share one struct type.
      u32 structHash = LookupOrRegisterStructType(
          StdLib::FindBuiltinStructResult(intrinsic)->nameHash);
      builder.EmitInstruction(intrinsic == Intrinsic::FREXP ? OP_FREXP_STRUCT
                                                            : OP_MODF_STRUCT,
                              dest, args[0]);
      program.metadata[builder.currentInstruction - 1] = structHash;
      SetRegisterType(dest, CoreType::CUSTOM);
      program.registerStructTypes[dest] = structHash;
      return dest;
    }
    case Intrinsic::BITFIELD_INSERT: {
      builder.EmitInstruction(OP_BITFIELD_INSERT, dest, args[0], args[1],
                              args[2], args[3]);
      SetRegisterType(dest, GetRegisterType(args[0]));
      return dest;
    }
    case Intrinsic::SELECT: {
        // select(false_value, true_value, condition). The backends turn a
        // numeric condition into `!= 0` and don't check the value types, so
        // a swapped argument order would otherwise only fail SPIR-V
        // validation.
        if (argCount != 3) return 0; // The parser reported the count.
        CoreType falseType = GetRegisterType(args[0]);
        CoreType trueType = GetRegisterType(args[1]);
        CoreType condType = GetRegisterType(args[2]);
        u32 condWidth = (mask(condType) & TypeMasks::BOOL_VECTORS) ? GetVectorDimension(condType)
                      : condType == CoreType::BOOL                  ? 1
                                                                    : 0;
        // A value's type as the source names it: a struct by its name.
        auto valueTypeName = [&](u16 reg, CoreType type) {
            u32 hash = type == CoreType::CUSTOM ? program.registerStructTypes[reg] : 0;
            if (hash == 0) return SourceTypeName(type);
            std::string name = ReverseLookup::GetString(hash);
            return name.rfind("<hash:", 0) == 0 ? std::string("a struct") : name;
        };
        char msg[256];
        if (condWidth == 0) {
            snprintf(msg, sizeof(msg),
                     "Error: 'select' condition (argument 3) is %s, but must be bool; "
                     "the order is select(false_value, true_value, condition)\n",
                     SourceTypeName(condType).c_str());
            ReportErrorAt(call.arguments[2], msg);
            return 0;
        }
        if (falseType != trueType ||
            (falseType == CoreType::CUSTOM &&
             program.registerStructTypes[args[0]] != program.registerStructTypes[args[1]])) {
            std::string falseName = valueTypeName(args[0], falseType);
            std::string trueName = valueTypeName(args[1], trueType);
            if (falseName == trueName) {
                // Two structs that print alike, such as same-named structs
                // of different modules.
                snprintf(msg, sizeof(msg),
                         "Error: 'select' arguments 1 and 2 must have the same type, "
                         "but they are two different struct types\n");
            } else {
                snprintf(msg, sizeof(msg),
                         "Error: 'select' arguments 1 and 2 must have the same type, "
                         "but they are %s and %s\n",
                         falseName.c_str(), trueName.c_str());
            }
            ReportErrorAt(call.arguments[1], msg);
            return 0;
        }
        u32 valueWidth = GetVectorDimension(falseType);
        if (condWidth > 1 && condWidth != valueWidth) {
            snprintf(msg, sizeof(msg),
                     "Error: 'select' condition is %s, but the values are %s; "
                     "use a bool or a bool vector of the same width\n",
                     SourceTypeName(condType).c_str(), SourceTypeName(falseType).c_str());
            ReportErrorAt(call.arguments[2], msg);
            return 0;
        }
        op = OP_SELECT;
        break;
    }
    default:
      op = IntrinsicToOpcode(intrinsic);
      break;
    }

    if (op != OP_NOP) {
      builder.EmitInstruction(op, dest, args[0], args[1], args[2]);

      // Set the result type based on the intrinsic
      // Most intrinsics return the same type as their first argument
      // Exceptions: length, dot, distance return scalar float
      CoreType resultType = CoreType::FLOAT;
      switch (intrinsic) {
      case Intrinsic::LENGTH:
      case Intrinsic::DISTANCE:
      case Intrinsic::DOT:
      case Intrinsic::DETERMINANT:
        resultType = IsFloat64Type(GetRegisterType(args[0])) ? CoreType::DOUBLE : CoreType::FLOAT;
        break;
      case Intrinsic::ANY:
      case Intrinsic::ALL:
        resultType = CoreType::BOOL;
        break;
      case Intrinsic::STEP:
      case Intrinsic::SMOOTHSTEP:
        // Scalar edges apply to every component of x, the last argument.
        if (argCount > 0) {
          resultType = GetRegisterType(args[argCount - 1]);
        }
        break;
      case Intrinsic::AS_FLOAT: {
        CoreType argType = argCount > 0 ? GetRegisterType(args[0]) : CoreType::UINT;
        resultType = GetVectorType(CoreType::FLOAT, GetVectorDimension(argType));
        break;
      }
      case Intrinsic::AS_INT: {
        CoreType argType = argCount > 0 ? GetRegisterType(args[0]) : CoreType::FLOAT;
        resultType = GetVectorType(CoreType::INT, GetVectorDimension(argType));
        break;
      }
      case Intrinsic::AS_UINT: {
        CoreType argType = argCount > 0 ? GetRegisterType(args[0]) : CoreType::FLOAT;
        resultType = GetVectorType(CoreType::UINT, GetVectorDimension(argType));
        break;
      }
      case Intrinsic::PACK_UNORM4X8:
      case Intrinsic::PACK_UNORM2X16:
      case Intrinsic::PACK_SNORM4X8:
      case Intrinsic::PACK_SNORM2X16:
      case Intrinsic::PACK_HALF2X16:
        resultType = CoreType::UINT;
        break;
      case Intrinsic::UNPACK_UNORM2X16:
      case Intrinsic::UNPACK_SNORM2X16:
        resultType = CoreType::FLOAT2;
        break;
      case Intrinsic::UNPACK_UNORM4X8:
      case Intrinsic::UNPACK_SNORM4X8:
        resultType = CoreType::FLOAT4;
        break;
      case Intrinsic::UNPACK_HALF2X16:
        resultType = CoreType::FLOAT2;
        break;
      case Intrinsic::IS_NAN:
      case Intrinsic::IS_INF:
      case Intrinsic::IS_FINITE:
      case Intrinsic::IS_NORMAL: {
        // isnan/isinf return a bool (or bvec matching input width).
        CoreType argType = argCount > 0 ? GetRegisterType(args[0]) : CoreType::FLOAT;
        resultType = GetVectorType(CoreType::BOOL, GetVectorDimension(argType));
        break;
      }
      default:
        // Most intrinsics return the same type as first arg
        if (argCount > 0) {
          resultType = GetRegisterType(args[0]);
        }
        break;
      }
      SetRegisterType(dest, resultType);
    }
  } else {
    // User overloads take priority, including functions named double or T.
    u16 inlinedResult = TryInlineFunction(ref, call, args, argCount);
    if (inlinedResult != IR::UnusedOperand) return copyResult(inlinedResult);
    const CoreType constructedType = LookupCoreType(SymbolTable::ResolveTypeAliasHashInScope(
        symbols, call.name.nameHash, AliasOwnerKind(), AliasOwnerModuleIndex()));
    if ((mask(constructedType) & TypeMasks::TEXTURE_TYPES) || constructedType == CoreType::SAMPLER) {
      ReportErrorAt(ref, "Error: texture and sampler handles must come from resource bindings\n");
      SetRegisterType(dest, CoreType::INVALID);
      return dest;
    }
    if (HasBuiltinConstructor(constructedType)) {

      if (ReportInvalidBuiltinArgument(call, args, argCount)) {
        SetRegisterType(dest, CoreType::INVALID);
        return dest;
      }

      for (u32 i = 0; i < argCount; i++) {
        if ((mask(constructedType) & TypeMasks::MATRIX_TYPES) &&
            GetResourceHandleType(call.arguments[i], args[i]) != CoreType::INVALID) {
          ReportErrorAt(call.arguments[i], "Error: a matrix constructor requires numeric components\n");
          SetRegisterType(dest, CoreType::INVALID);
          return dest;
        }
        if (GetRegisterType(args[i]) == CoreType::CUSTOM) {
          ReportErrorAt(call.arguments[i], "Error: a built-in type constructor cannot convert a struct; select a field\n");
          SetRegisterType(dest, CoreType::INVALID);
          return dest;
        }
      }

      if (mask(constructedType) & TypeMasks::SCALAR_TYPES) {
        if (argCount != 1) {
          ReportErrorAt(ref, "Error: a scalar constructor requires exactly one argument\n");
          SetRegisterType(dest, CoreType::INVALID);
          return dest;
        }
        const u16 value = args[0];
        const CoreType sourceType = GetRegisterType(value);
        if (!(mask(sourceType) & TypeMasks::SCALAR_TYPES) ||
            GetResourceHandleType(call.arguments[0], value) != CoreType::INVALID) {
          ReportErrorAt(call.arguments[0], "Error: a scalar constructor requires a bool, int, uint or float value\n");
          SetRegisterType(dest, CoreType::INVALID);
          return dest;
        }
        integerCast = constructedType == CoreType::INT || constructedType == CoreType::UINT;
        if (sourceType != CoreType::BOOL && constructedType != CoreType::BOOL)
          return ConvertRegisterToType(value, constructedType, dest);

        // Booleans require an explicit conversion in either direction.
        u16 constant = TryConvertScalarConstant(value, constructedType);
        if (constant != IR::UnusedOperand) return constant;
        if (constructedType == CoreType::BOOL)
          return EnsureBoolCondition(value, call.arguments[0], dest);

        return BoolToNumber(dest, value, constructedType);
      } else if (CoreTypeMatrixDimension(constructedType)) {
        const u32 numColumns = CoreTypeMatrixDimension(constructedType);
        const u32 numRows = numColumns;
        const CoreType columnType = MatrixColumnType(constructedType);
        const CoreType scalarType = MatrixComponentType(constructedType);

        // Matrix-from-matrix conversion (GLSL semantics): a smaller target
        // truncates to the upper-left block, a larger target keeps the
        // source block and fills the rest from the identity matrix.
        if (argCount == 1) {
          CoreType srcMatType = GetRegisterType(args[0]);
          if (CoreTypeMatrixDimension(srcMatType)) {
            const u32 srcColumns = CoreTypeMatrixDimension(srcMatType);
            const CoreType srcColumnType = MatrixColumnType(srcMatType);
            u16 columnRegs[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
            for (u32 col = 0; col < numColumns; col++) {
              if (col < srcColumns) {
                u16 srcCol = AllocateRegister();
                SetRegisterType(srcCol, srcColumnType);
                builder.EmitInstruction(OP_ARRAY_LOAD, srcCol, args[0],
                                        EmitConstantInt(col));
                srcCol = ConvertRegisterToType(srcCol, GetVectorType(scalarType, srcColumns));
                if (numRows == srcColumns) {
                  columnRegs[col] = srcCol;
                } else {
                  // Existing columns only need zeros in newly added rows.
                  columnRegs[col] = AllocateRegister();
                  ResizeFloatVector(columnRegs[col], srcCol, columnType);
                }
              } else {
                // Identity column beyond the source matrix
                u16 lanes[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
                for (u32 row = 0; row < numRows; row++) {
                  lanes[row] = col == row ? EmitOneConstant(scalarType) : EmitZeroConstant(scalarType);
                }
                u16 ident = AllocateRegister();
                SetRegisterType(ident, columnType);
                builder.EmitInstruction(OP_VEC_CONSTRUCT, ident, lanes[0],
                                        lanes[1], lanes[2], lanes[3]);
                program.metadata[builder.currentInstruction - 1] = numRows;
                columnRegs[col] = ident;
              }
            }
            builder.EmitInstruction(OP_MAT_CONSTRUCT, dest, columnRegs[0],
                                    columnRegs[1], columnRegs[2],
                                    columnRegs[3]);
            program.metadata[builder.currentInstruction - 1] = numColumns;
            SetRegisterType(dest, constructedType);
            return dest;
          }
        }

        // Single-scalar constructor builds a diagonal matrix, so that
        // mat4(1.0) is the identity matrix (GLSL semantics).
        if (argCount == 1) {
          CoreType srcScalarType = GetRegisterType(args[0]);
          if ((mask(srcScalarType) & TypeMasks::SCALAR_TYPES) && srcScalarType != CoreType::BOOL) {
            u16 diag = ConvertRegisterToType(args[0], scalarType);
            u16 zero = EmitZeroConstant(scalarType);
            u16 columnRegs[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
            for (u32 col = 0; col < numColumns; col++) {
              u16 lanes[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
              for (u32 row = 0; row < numRows; row++) {
                lanes[row] = (row == col) ? diag : zero;
              }
              u16 colReg = AllocateRegister();
              SetRegisterType(colReg, columnType);
              builder.EmitInstruction(OP_VEC_CONSTRUCT, colReg, lanes[0],
                                      lanes[1], lanes[2], lanes[3]);
              program.metadata[builder.currentInstruction - 1] = numRows;
              columnRegs[col] = colReg;
            }
            builder.EmitInstruction(OP_MAT_CONSTRUCT, dest, columnRegs[0],
                                    columnRegs[1], columnRegs[2],
                                    columnRegs[3]);
            program.metadata[builder.currentInstruction - 1] = numColumns;
            SetRegisterType(dest, constructedType);
            return dest;
          }
        }

        // Check if arguments are already column vectors (e.g., mat4(vec4,
        // vec4, vec4, vec4))
        bool argsAreColumnVectors = (argCount == numColumns);
        if (argsAreColumnVectors) {
          for (u32 i = 0; i < argCount; i++) {
            CoreType argType = GetRegisterType(args[i]);
            if (argType != columnType) {
              argsAreColumnVectors = false;
              break;
            }
          }
        }

        bool exactScalars = call.arguments.count == numColumns * numRows;
        if (exactScalars) {
          for (u32 i = 0; i < argCount; ++i) {
            CoreType type = GetRegisterType(args[i]);
            if (!(mask(type) & TypeMasks::SCALAR_TYPES) || type == CoreType::BOOL)
              exactScalars = false;
          }
        }
        if (!argsAreColumnVectors && !exactScalars) {
          ReportError("Error: matrix constructor requires one scalar, one matrix, exact column vectors, or exactly rows*columns scalar arguments\n");
          SetRegisterType(dest, constructedType);
          return dest;
        }
        if (exactScalars) {
          for (u32 i = 0; i < argCount; ++i)
            args[i] = ConvertRegisterToType(args[i], scalarType);
        }
        u16 columnRegs[4];
        if (argsAreColumnVectors) {
          // Arguments are already column vectors - use them directly
          for (u32 col = 0; col < numColumns; col++) {
            columnRegs[col] = args[col];
          }
        } else {
          // Arguments are scalars - build column vectors
          for (u32 col = 0; col < numColumns; col++) {
            columnRegs[col] = AllocateRegister();
            SetRegisterType(columnRegs[col], columnType);

            // Get the scalars for this column
            u16 s0 = (col * numRows + 0 < argCount) ? args[col * numRows + 0]
                                                    : 0xFFFF;
            u16 s1 = (col * numRows + 1 < argCount) ? args[col * numRows + 1]
                                                    : 0xFFFF;
            u16 s2 = (numRows >= 3 && col * numRows + 2 < argCount)
                         ? args[col * numRows + 2]
                         : 0xFFFF;
            u16 s3 = (numRows >= 4 && col * numRows + 3 < argCount)
                         ? args[col * numRows + 3]
                         : 0xFFFF;

            builder.EmitInstruction(OP_VEC_CONSTRUCT, columnRegs[col], s0, s1,
                                    s2, s3);
            program.metadata[builder.currentInstruction - 1] = numRows;
          }
        }

        // Now construct the matrix from column vectors
        u16 c0 = columnRegs[0];
        u16 c1 = columnRegs[1];
        u16 c2 = (numColumns >= 3) ? columnRegs[2] : 0xFFFF;
        u16 c3 = (numColumns >= 4) ? columnRegs[3] : 0xFFFF;
        builder.EmitInstruction(OP_MAT_CONSTRUCT, dest, c0, c1, c2, c3);
        program.metadata[builder.currentInstruction - 1] = numColumns;
        SetRegisterType(dest, constructedType);
      } else {
        // A single scalar splats and a single wider vector truncates.
        // Every other argument list has to fill the target exactly.
        const u32 width = GetVectorDimension(constructedType);
        u32 components = 0;
        for (u32 i = 0; i < argCount; ++i) {
          const CoreType type = GetRegisterType(args[i]);
          if (type == CoreType::INVALID && hadError) return IR::UnusedOperand;
          if (CoreTypeScalarType(type) == CoreType::INVALID ||
              GetResourceHandleType(call.arguments[i], args[i]) != CoreType::INVALID) {
            ReportErrorAt(call.arguments[i], "Error: vector constructor requires numeric or bool components\n");
            SetRegisterType(dest, CoreType::INVALID);
            return dest;
          }
          components += GetVectorDimension(type);
        }
        const bool valid = argCount == 1 ? components == 1 || components >= width
                                         : components == width;
        if (width > 1 && !valid) {
          char msg[160];
          snprintf(msg, sizeof(msg), "Error: vector constructor expects %u components, got %u\n",
                   width, components);
          ReportErrorAt(ref, msg);
          SetRegisterType(dest, CoreType::INVALID);
          return dest;
        }

        if (argCount == 1 && components > width && width > 1) {
          const CoreType source = GetScalarComponentType(GetRegisterType(args[0]));
          const CoreType narrow = GetVectorType(source, width);
          const u16 narrowed = narrow == constructedType ? dest : AllocateRegister();
          TruncateVector(narrowed, args[0], narrow);
          if (narrowed == dest) return dest;
          args[0] = narrowed;
        }
        // Numeric casts are supported by OP_VEC_CONSTRUCT. Converting
        // between a boolean mask and a number needs a comparison or select
        // with the same width as the source, including for mixed lists.
        const CoreType component = GetScalarComponentType(constructedType);
        for (u32 i = 0; i < argCount; ++i) {
          const CoreType type = GetRegisterType(args[i]);
          const bool toBool = component == CoreType::BOOL;
          if (toBool == (GetScalarComponentType(type) == CoreType::BOOL)) {
            if (Is64BitType(type) || Is64BitType(component)) {
              args[i] = ConvertRegisterToType(args[i], GetVectorType(component, GetVectorDimension(type)));
            }
            continue;
          }
          const u32 count = GetVectorDimension(type);
          if (count == 1) {
            const u16 constant = TryConvertScalarConstant(args[i], component);
            if (constant != IR::UnusedOperand) {
              args[i] = constant;
              continue;
            }
          }
          const u16 target = count == width ? dest : AllocateRegister();
          args[i] = toBool ? NumberToBool(target, args[i])
                           : BoolToNumber(target, args[i], GetVectorType(component, count));
          if (target == dest) return dest;
        }
        builder.EmitInstruction(OP_VEC_CONSTRUCT, dest, args[0], args[1], args[2], args[3]);
        program.metadata[builder.currentInstruction - 1] = argCount;
        SetRegisterType(dest, constructedType);
        RecordConstantVector(dest);
      }
    } else {
      u32 callHash = call.name.nameHash;
      if (callHash == Utils::HashStr("float2x2") ||
          callHash == Utils::HashStr("float3x3") ||
          callHash == Utils::HashStr("float4x4")) {
        ReportError("Error: Matrix aliases float2x2/float3x3/float4x4 are not supported; use mat2, mat3, or mat4\n");
      }

      {
        // Check for a user-struct positional constructor: `V(a, b, c)`
        // where V is a declared struct type. Previously fell through to
        // OP_CALL which emits OpUndef. For structs with up to 4 fields
        // we can fit the args into OP_STRUCT_CONSTRUCT directly (4
        // operand slots). For structs with more fields, start from an
        // undef composite and chain OP_STRUCT_INSERT per field so the
        // backend still produces a fully-populated OpCompositeInsert
        // sequence that matches the struct member count.
        u32 customHash = 0;
        CoreType resolved =
            ResolveCoreTypeFromHash(call.name.nameHash, &customHash);
        if (resolved == CoreType::CUSTOM && customHash != 0) {
          u32 structTypeHash = LookupOrRegisterStructType(customHash);
          if (structTypeHash != 0 &&
              ReportInvalidBuiltinArgument(call, args, argCount, true)) {
            SetRegisterType(dest, CoreType::INVALID);
            return dest;
          }
          if (structTypeHash != 0) {
            auto it = structTypeMap.find(structTypeHash);
            u32 fieldCount = 0;
            if (it != structTypeMap.end()) {
              fieldCount = program.structTypes[it->second].fieldCount;
            }

            // `S(s)` with an S copies it.
            if (argCount == 1 && GetRegisterType(args[0]) == CoreType::CUSTOM &&
                IR::IsRegister(args[0]) &&
                LookupOrRegisterStructType(program.registerStructTypes[args[0]]) ==
                    structTypeHash) {
              return args[0];
            }
            if (it != structTypeMap.end() && argCount != fieldCount) {
              char msg[192];
              snprintf(msg, sizeof(msg),
                       "Error: struct %s constructor expects %u argument(s), "
                       "got %u\n",
                       ReverseLookup::GetString(structTypeHash).c_str(),
                       fieldCount, argCount);
              ReportErrorAt(ref, msg);
              SetRegisterType(dest, CoreType::INVALID);
              return dest;
            }
            if (it != structTypeMap.end()) {
              const IRProgram::StructTypeInfo info = program.structTypes[it->second];
              bool hasArray = false;
              for (u32 i = 0; i < argCount; i++) {
                u32 field = info.fieldOffset + i;
                CoreType fieldType = static_cast<CoreType>(program.structFieldTypes[field]);
                NodeRef argument = i < call.arguments.count ? call.arguments[i] : NodeRef::Null();
                u32 length = program.structFieldArraySizes[field];
                StructArrayValueInfo array;
                bool arrayArgument = GetArrayValue(args[i], &array);
                if (length || arrayArgument) {
                  if (!length || !arrayArgument ||
                      !ArrayMatches(args[i], array, fieldType,
                                    program.structFieldTypeHashes[field], length)) {
                    ReportErrorAt(argument, "Error: struct constructor argument must match the field's array length and element type\n");
                    SetRegisterType(dest, CoreType::INVALID);
                    return dest;
                  }
                  hasArray = true;
                  continue;
                }
                if (!CheckStoreShape(argument, args[i], fieldType,
                                     program.structFieldTypeHashes[field])) {
                  SetRegisterType(dest, CoreType::INVALID);
                  return dest;
                }
                if (fieldType != CoreType::CUSTOM && fieldType != CoreType::ENUM)
                  args[i] = ConvertRegisterToType(args[i], fieldType);
              }
              if (hasArray) {
                if (!ConstructStructWithArrays(dest, info, args))
                  SetRegisterType(dest, CoreType::INVALID);
                return dest;
              }
            }

            if (argCount <= 4 && fieldCount <= 4) {
              u16 op0 = argCount > 0 ? args[0] : 0xFFFF;
              u16 op1 = argCount > 1 ? args[1] : 0xFFFF;
              u16 op2 = argCount > 2 ? args[2] : 0xFFFF;
              u16 op3 = argCount > 3 ? args[3] : 0xFFFF;
              builder.EmitInstruction(OP_STRUCT_CONSTRUCT, dest, op0, op1,
                                      op2, op3);
              program.metadata[builder.currentInstruction - 1] =
                  structTypeHash;
              SetRegisterType(dest, CoreType::CUSTOM);
              if (dest < MAX_REGISTERS) {
                program.registerStructTypes[dest] = structTypeHash;
              }
              return dest;
            }

            // Struct has more than 4 fields (or user passed more than
            // 4 positional args). Build via undef-base + chained
            // STRUCT_INSERTs.
            u16 base = AllocateRegister();
            SetRegisterType(base, CoreType::CUSTOM);
            if (base < MAX_REGISTERS) {
              program.registerStructTypes[base] = structTypeHash;
            }
            AddUndefRegister(base, CoreType::CUSTOM);

            u16 current = base;
            u32 slots = fieldCount > 0 ? fieldCount : argCount;
            if (slots > argCount) slots = argCount;
            for (u32 i = 0; i < slots; i++) {
              u16 next = AllocateRegister();
              builder.EmitInstruction(OP_STRUCT_INSERT, next, current,
                                      static_cast<u16>(i), args[i]);
              program.metadata[builder.currentInstruction - 1] =
                  structTypeHash;
              SetRegisterType(next, CoreType::CUSTOM);
              if (next < MAX_REGISTERS) {
                program.registerStructTypes[next] = structTypeHash;
              }
              current = next;
            }

            // Copy the final composite into the originally-allocated
            // `dest` so subsequent code that references the call's
            // destination sees the fully-built struct.
            builder.EmitInstruction(OP_STORE_REG, dest, current);
            SetRegisterType(dest, CoreType::CUSTOM);
            if (dest < MAX_REGISTERS) {
              program.registerStructTypes[dest] = structTypeHash;
            }
            return dest;
          }
        }

        std::string functionName = call.name.isHashOnly()
            ? ReverseLookup::GetString(call.name.nameHash)
            : call.name.ToString(sourceBase);
        char msg[256];
        snprintf(msg, sizeof(msg), "Error: Function not found: %s\n",
                 functionName.c_str());
        ReportErrorAt(ref, msg);
        // Leave the result untyped so enclosing constructors don't report
        // follow-on arity errors for it.
        SetRegisterType(dest, CoreType::INVALID);
      }
    }
  }

  return dest;
}

inline u16 IRLowering::TryLowerStructMethodCall(NodeRef ref,
                                                const FunctionCallData &call,
                                                MethodReceiver receiver, u16 *args,
                                                u32 argCount, u16 dest) {
  const u16 receiverReg = receiver.reg;
  if (!IR::IsRegister(receiverReg)) {
    return 0xFFFF;
  }

  u32 receiverStructHash = program.registerStructTypes[receiverReg];
  if (receiverStructHash == 0) {
    return 0xFFFF;
  }

  StructData *structData = LookupStructDataByHash(receiverStructHash);
  if (!structData) {
    return 0xFFFF;
  }

  std::vector<OverloadTypeMask> argMasks;
  argMasks.reserve(argCount);
  for (u32 i = 0; i < argCount; i++) {
    argMasks.push_back(ArgumentOverloadMask(
        i < call.arguments.count ? call.arguments[i] : NodeRef::Null(), args[i]));
  }

  bool foundName = false;
  bool foundNonConstOnly = false;
  u32 methodIndex = SymbolTable::LookupStructMethodIndex(
      symbols, structData, call.name, argMasks.data(), argCount,
      receiver.isConst, &foundName, &foundNonConstOnly);

  if (methodIndex == INVALID_INDEX || methodIndex >= symbols->functions.count) {
    if (foundNonConstOnly && receiver.isConst) {
      ReportErrorAt(call.moduleObject,
                    "Error: cannot call non-const struct method on const receiver\n");
    } else if (foundName && ReportStructMethodArgumentMismatch(
                   structData, call, argMasks.data(), argCount)) {
      // Reported at the offending argument.
    } else if (foundName) {
      std::string methodName = call.name.isHashOnly()
                                   ? ReverseLookup::GetString(call.name.nameHash)
                                   : call.name.ToString(sourceBase);
      char msg[256];
      snprintf(msg, sizeof(msg),
               "Error: no matching overload for struct method: %s\n",
               methodName.c_str());
      ReportErrorAt(ref, msg);
    } else {
      std::string methodName = call.name.isHashOnly()
                                   ? ReverseLookup::GetString(call.name.nameHash)
                                   : call.name.ToString(sourceBase);
      char msg[256];
      snprintf(msg, sizeof(msg), "Error: unknown struct method: %s\n",
               methodName.c_str());
      ReportErrorAt(ref, msg);
    }
    return dest;
  }

  const FunctionData &funcData = symbols->functions[methodIndex];
  if (!funcData.isStructMethod) {
    return 0xFFFF;
  }

  NodeRef methodRef;
  methodRef.packed = funcData.astNodeIndex;
  if (methodRef.Type() != ASTNodeType::FUNCTION) {
    return 0xFFFF;
  }

  const FunctionDeclData &method = ast->GetFunction(methodRef);
  if (method.body.IsNull()) {
    return 0xFFFF;
  }
  if (!method.isConstMethod && IsPointerValue(receiverReg)) {
    LocalPlace place;
    if (ResolveLocalPlace(call.moduleObject, false, &place, true) &&
        IsPointerValue(place.rootReg) && !CheckPointerWrite(call.moduleObject, place.rootReg)) {
      SetRegisterType(dest, CoreType::INVALID);
      return dest;
    }
  }
  if (!CheckArrayArguments(call, method, args, argCount)) {
    SetRegisterType(dest, CoreType::INVALID);
    return dest;
  }

  for (u32 i = 0; i < inlineStackDepth; i++) {
    if (inlineStackPacked[i] == methodRef.packed) {
      if (!recursionDiagnosed) {
        recursionDiagnosed = true;
        ReportError("Error: recursion is not supported — a function calls "
                    "itself (directly or through another function). SPIR-V "
                    "execution is stack-less; rewrite the algorithm "
                    "iteratively.\n");
      }
      return dest;
    }
  }

  if (inlineDepth >= MAX_INLINE_DEPTH) {
    return ReportInlineDepthExceeded(ref);
  }

  u32 methodModuleIndex = 0xFFFFFFFF;
  for (u32 m = 0; m < ast->modules.count; m++) {
    const ModuleNodeData &module = ast->modules[m];
    for (u32 s = 0; s < module.structs.count; s++) {
      NodeRef structRef = module.structs[s];
      if (structRef.Type() != ASTNodeType::STRUCT_DECL) {
        continue;
      }
      const StructDeclData &structDecl = ast->GetStructDecl(structRef);
      for (u32 i = 0; i < structDecl.methods.count; i++) {
        if (structDecl.methods[i] == methodRef) {
          methodModuleIndex = m;
          break;
        }
      }
      if (methodModuleIndex != 0xFFFFFFFF) {
        break;
      }
    }
    if (methodModuleIndex != 0xFFFFFFFF) {
      break;
    }
  }

  inlineDepth++;
  BindingScope parameters(*this);
  CallExpressionScope expressions(nodeRegisters);
  u32 savedStructMethodTypeHash = currentStructMethodTypeHash;
  u16 savedStructMethodSelfReg = currentStructMethodSelfReg;
  bool savedStructMethodIsConst = currentStructMethodIsConst;

  // The parameters and the body are the method's debug scope.
  DebugScopeGuard scope(builder, methodRef);
  InlineControlScope control(*this);

  u32 selfHash = Utils::HashStr("self");
  auto &self = BindVariable(selfHash, receiverReg);
  self.structHash = receiverStructHash;
  // `self` aliases the receiver, which already holds a value. Without this,
  // the first `self.field = ...` would zero-initialize it and overwrite the
  // receiver's other fields.
  self.initialized = true;
  if (receiverReg < MAX_REGISTERS) {
    program.registerStructTypes[receiverReg] = receiverStructHash;
  }
  self.isConst = method.isConstMethod;
  self.storageReceiver = receiver.inStorage;

  u32 paramCount =
      method.parameters.count < argCount ? method.parameters.count : argCount;
  for (u32 i = 0; i < paramCount; i++) {
    if (IsPointerParameter(method, i)) {
      BindPointerParameter(call, method, i, args[i]);
      continue;
    }
    const auto &param = method.parameters[i];
    u32 paramNameHash = param.first.nameHash;
    u16 paramReg = CopyArgumentValue(args[i]);
    auto &binding = BindVariable(paramNameHash, paramReg);
    RecordParameterArrayDimensions(paramReg, method, i);
    binding.initialized = true;
    program.registerNameHashes[paramReg] = paramNameHash; // its own variable

    u32 paramTypeHash = 0;
    CoreType paramType =
        ResolveCoreTypeFromHash(param.second.nameHash, &paramTypeHash);
    if (paramType != CoreType::INVALID && paramType != CoreType::VOID) {
      SetRegisterType(paramReg, paramType);
      if ((paramType == CoreType::CUSTOM || paramType == CoreType::ENUM) &&
          paramTypeHash != 0 && paramReg < MAX_REGISTERS) {
        u32 structHash = LookupOrRegisterStructType(paramTypeHash);
        if (structHash != 0) {
          program.registerStructTypes[paramReg] = structHash;
          binding.structHash = structHash;
        }
      }
    }
  }

  u16 returnReg = AllocateRegister();
  u16 savedReturnReg = inlineReturnReg;
  u16 savedReturnFlagReg = inlineReturnFlagReg;
  CoreType savedReturnType = inlineReturnType;
  u32 savedReturnCounter = inlineReturnCounter;
  u32 savedReturnFlagReads = inlineReturnFlagReads;
  u32 savedModuleIndex = inlineModuleIndex;

  u32 savedReturnStructHash = inlineReturnStructHash;
  inlineReturnReg = returnReg;
  inlineReturnType = method.returnType;
  inlineReturnStructHash = method.returnType == CoreType::CUSTOM ? method.returnTypeHash : 0;
  inlineReturnFlagReg = AllocateRegister();
  SetRegisterType(inlineReturnFlagReg, CoreType::BOOL);
  u32 inlineFirstInstruction = builder.currentInstruction;
  builder.EmitInstruction(OP_STORE_REG, inlineReturnFlagReg,
                          builder.EmitConstantBool(false));
  inlineReturnCounter = 0;
  inlineReturnFlagReads = 0;
  inlineModuleIndex = methodModuleIndex;
  if (inlineStackDepth < MAX_INLINE_DEPTH) {
    inlineStackPacked[inlineStackDepth++] = methodRef.packed;
  }

  currentStructMethodTypeHash = receiverStructHash;
  currentStructMethodSelfReg = receiverReg;
  currentStructMethodIsConst = method.isConstMethod;

  if (method.body.Type() == ASTNodeType::BLOCK) {
    LowerBlock(method.body);
  } else {
    StoreInlineReturn(method.body, LowerExpression(method.body));
  }
  builder.currentScope = scope.savedScope;  // What follows is the caller's

  if (inlineStackDepth > 0) {
    inlineStackDepth--;
  }
  inlineDepth--;
  DropUnreadReturnFlag(inlineFirstInstruction);
  inlineReturnReg = savedReturnReg;
  inlineReturnFlagReg = savedReturnFlagReg;
  inlineReturnType = savedReturnType;
  inlineReturnStructHash = savedReturnStructHash;
  inlineReturnCounter = savedReturnCounter;
  inlineReturnFlagReads = savedReturnFlagReads;
  inlineModuleIndex = savedModuleIndex;
  currentStructMethodTypeHash = savedStructMethodTypeHash;
  currentStructMethodSelfReg = savedStructMethodSelfReg;
  currentStructMethodIsConst = savedStructMethodIsConst;

  if (method.returnType != CoreType::INVALID &&
      method.returnType != CoreType::VOID) {
    SetRegisterType(returnReg, method.returnType);
    if ((method.returnType == CoreType::CUSTOM ||
         method.returnType == CoreType::ENUM) &&
        method.returnTypeHash != 0 && returnReg < MAX_REGISTERS) {
      u32 structHash = LookupOrRegisterStructType(method.returnTypeHash);
      if (structHash != 0) {
        program.registerStructTypes[returnReg] = structHash;
      }
    }
  } else if (method.returnType == CoreType::VOID) {
    SetRegisterType(returnReg, CoreType::VOID);
  }

  if (method.returnType == CoreType::VOID) {
    SetRegisterType(dest, CoreType::VOID);
    return dest;
  }

  builder.EmitInstruction(OP_STORE_REG, dest, returnReg);
  CoreType resultType = GetRegisterType(returnReg);
  if (resultType != CoreType::INVALID) {
    SetRegisterType(dest, resultType);
  }
  if ((resultType == CoreType::CUSTOM || resultType == CoreType::ENUM) &&
      dest < MAX_REGISTERS && returnReg < MAX_REGISTERS) {
    u32 structHash = program.registerStructTypes[returnReg];
    if (structHash != 0) {
      program.registerStructTypes[dest] = structHash;
    }
  }

  return dest;
}

inline u16 IRLowering::ReportInlineDepthExceeded(NodeRef ref) {
  if (!inlineDepthDiagnosed) {
    inlineDepthDiagnosed = true;
    char msg[192];
    snprintf(msg, sizeof(msg),
             "Error: calls are nested more than %u deep here; merge some of "
             "the functions\n",
             MAX_INLINE_DEPTH);
    ReportErrorAt(ref, msg);
  }
  return InvalidValue();
}

inline void IRLowering::RecordEnumField(u16 reg, u32 structHash, u32 fieldIndex) {
  CoreType type = GetRegisterType(reg);
  if ((type != CoreType::INT && type != CoreType::UINT) || !symbols->enums.count)
    return;
  const auto *decl = LookupStructDataByHash(structHash);
  if (decl && fieldIndex < decl->fields.count && decl->fields[fieldIndex].enumTypeHash)
    RecordEnumReceiver(reg, decl->fields[fieldIndex].enumTypeHash);
}

inline void IRLowering::RecordEnumReceiver(u16 reg, u32 typeNameHash) {
  CoreType type = GetRegisterType(reg);
  if ((type != CoreType::INT && type != CoreType::UINT) || !typeNameHash ||
      typeNameHash == Utils::HashStr("uint") || typeNameHash == Utils::HashStr("int"))
    return;
  u32 resolved = SymbolTable::ResolveTypeAliasHashInScope(
      symbols, typeNameHash, AliasOwnerKind(), AliasOwnerModuleIndex());
  if (auto *owner = SymbolTable::ResolveEnumDataByHash(symbols, resolved))
    enumReceiverTypes[reg] = owner;
}

inline u16 IRLowering::TryInlineFunction(NodeRef ref, const FunctionCallData &call,
                                         u16 *args, u32 argCount,
                                         const EnumData *methodOwner, u16 receiverReg) {
  // Texture and sampler handles aren't real registers, so their type comes
  // from the argument expression; a texture handle would otherwise read as
  // a uint constant and match no texture2D parameter.
  CoreType stackHandleTypes[16];
  OverloadTypeMask stackMasks[16];
  std::vector<CoreType> extraHandles;
  std::vector<OverloadTypeMask> extraMasks;
  CoreType *argHandleTypes = stackHandleTypes;
  OverloadTypeMask *argMasks = stackMasks;
  if (argCount > 16) {
    extraHandles.resize(argCount);
    extraMasks.resize(argCount);
    argHandleTypes = extraHandles.data();
    argMasks = extraMasks.data();
  }
  for (u32 i = 0; i < argCount; i++) {
    argHandleTypes[i] = i < call.arguments.count
                            ? GetResourceHandleType(call.arguments[i], args[i])
                            : CoreType::INVALID;
    if (argHandleTypes[i] != CoreType::INVALID) {
      argMasks[i] = MakeOverloadMask(argHandleTypes[i]);
      continue;
    }
    argMasks[i] = ArgumentOverloadMask(
        i < call.arguments.count ? call.arguments[i] : NodeRef::Null(), args[i]);
  }

  // Keep the first same-named candidate with the right arity for an
  // argument diagnostic if no overload matches.
  NodeRef rejectedCandidate = NodeRef::Null();
  u32 firstArity = UINT32_MAX;
  bool multipleArities = false;
  auto matchesSignature = [&](const FunctionDeclData &fn, NodeRef fnRef) -> bool {
    if (fn.parameters.count != argCount) {
      if (firstArity == UINT32_MAX) firstArity = fn.parameters.count;
      else if (firstArity != fn.parameters.count) multipleArities = true;
      return false;
    }
    for (u32 i = 0; i < argCount; i++) {
      const OverloadTypeMask paramMask = ParameterMask(fn, i, argMasks);
      if (!OverloadMaskMatches(paramMask, argMasks[i])) {
        if (rejectedCandidate.IsNull()) rejectedCandidate = fnRef;
        return false;
      }
    }
    return true;
  };

  if (methodOwner) {
    // Enum methods, including eval methods, specialize at the call site.
    // Only the receiver's own declarations participate in overload selection.
    bool knownName = false;
    for (u32 i = 0; i < methodOwner->methods.count; ++i) {
      NodeRef candidate = methodOwner->methods[i];
      const FunctionDeclData &method = ast->GetFunction(candidate);
      if (method.name.nameHash != call.name.nameHash) continue;
      knownName = true;
      if (matchesSignature(method, candidate))
        return InlineResolvedFunction(ref, call, args, argCount, candidate,
                                      methodOwner->ownerModuleIndex, argHandleTypes,
                                      methodOwner, receiverReg);
    }
    std::string message = knownName ? "Error: no matching enum method overload for "
                                    : "Error: unknown method on enum receiver ";
    message += ReverseLookup::GetString(methodOwner->name.nameHash) + "." +
               ReverseLookup::GetString(call.name.nameHash) + "\n";
    ReportErrorAt(ref, message.c_str());
    return IR::UnusedOperand;
  }

  u32 targetModuleIndex = call.moduleIndex;
  if ((targetModuleIndex == 0xFFFFFFFF ||
       targetModuleIndex >= ast->modules.count) &&
      !call.moduleObject.IsNull() &&
      call.moduleObject.Type() == ASTNodeType::IDENTIFIER) {
    const IdentifierData &moduleIdent = ast->GetIdentifier(call.moduleObject);
    targetModuleIndex = SymbolTable::ResolveModuleIndexByHashInScope(
        const_cast<SymbolTableData *>(symbols), moduleIdent.name.nameHash,
        AliasOwnerKind(), AliasOwnerModuleIndex());
  }

  const auto selected = SymbolTable::FindVisibleFunction(*ast, symbols, call, targetModuleIndex,
      inlineModuleIndex, currentPipeline, currentPass, matchesSignature);
  NodeRef funcRef = selected.function;
  const u32 foundModuleIndex = selected.moduleIndex;
  if (funcRef.IsValid() && ast->GetFunction(funcRef).genericIndex != UINT32_MAX) {
    funcRef = SpecializeFunction(funcRef, argMasks, ref);
    if (funcRef.IsNull()) return InvalidValue();
  }

  if (funcRef.IsNull() && (rejectedCandidate.IsValid() || firstArity != UINT32_MAX)) {
    // A real constructor can still accept this argument list, even if a
    // same-named user overload did not match.
    const CoreType builtin = LookupCoreType(call.name.nameHash);
    const bool validArity = !(mask(builtin) & TypeMasks::SCALAR_TYPES) || argCount == 1;
    if (call.moduleObject.IsNull() &&
        ((HasBuiltinConstructor(builtin) && validArity) || LookupStructDataByHash(call.name.nameHash)))
      return IR::UnusedOperand;
    if (rejectedCandidate.IsValid()) {
      ReportArgumentMismatch(call, ast->GetFunction(rejectedCandidate), argMasks, argCount);
    } else {
      const std::string name = ReverseLookup::GetString(call.name.nameHash);
      char msg[256];
      if (multipleArities) {
        snprintf(msg, sizeof(msg), "Error: no overload of '%s' accepts %u argument%s\n",
                 name.c_str(), argCount, argCount == 1 ? "" : "s");
      } else {
        snprintf(msg, sizeof(msg), "Error: '%s' expects %u argument%s, got %u\n",
                 name.c_str(), firstArity, firstArity == 1 ? "" : "s", argCount);
      }
      ReportErrorAt(ref, msg);
    }
    return InvalidValue();
  }

  if (funcRef.IsNull()) {
    // "Function not found" is a normal lookup outcome during
    // constructor calls and intrinsics — the parent dispatch has
    // its own handling for truly-unresolved symbols. Staying silent
    // here keeps end-user stderr clean.
    return 0xFFFF;
  }

  const FunctionDeclData &func = ast->GetFunction(funcRef);

  // Skip eval functions for now (they should be evaluated at compile time)
  if (func.isEval) {
    return 0xFFFF;
  }

  return InlineResolvedFunction(ref, call, args, argCount, funcRef,
                                foundModuleIndex, argHandleTypes);
}

inline u16 IRLowering::InlineResolvedFunction(
    NodeRef ref, const FunctionCallData &call, u16 *args, u32 argCount,
    NodeRef funcRef, u32 foundModuleIndex, const CoreType *argHandleTypes,
    const EnumData *methodOwner, u16 receiverReg) {
  const FunctionDeclData &func = ast->GetFunction(funcRef);
  if (func.body.IsNull()) {
    return 0xFFFF; // No function body to inline
  }
  if (!CheckArrayArguments(call, func, args, argCount)) {
    return InvalidValue();
  }

  // Direct / indirect recursion check. SPIR-V has no call-stack
  // semantics — OpFunctionCall cannot target a caller in its own
  // chain. Previously recursive calls silently produced OpUndef
  // operands; validation then surfaced a cryptic "Expected int scalar
  // or vector type" error far from the root cause.
  for (u32 i = 0; i < inlineStackDepth; i++) {
    if (inlineStackPacked[i] == funcRef.packed) {
      if (!recursionDiagnosed) {
        recursionDiagnosed = true;
        ReportError("Error: recursion is not supported — a function calls "
                    "itself (directly or through another function). SPIR-V "
                    "execution is stack-less; rewrite the algorithm "
                    "iteratively.\n");
      }
      return 0xFFFF;
    }
  }

  if (inlineDepth >= MAX_INLINE_DEPTH) {
    return ReportInlineDepthExceeded(ref);
  }

  inlineDepth++;
  BindingScope parameters(*this);
  CallExpressionScope expressions(nodeRegisters);
  u32 savedStructMethodTypeHash = currentStructMethodTypeHash;
  u16 savedStructMethodSelfReg = currentStructMethodSelfReg;
  bool savedStructMethodIsConst = currentStructMethodIsConst;
  currentStructMethodTypeHash = 0;
  currentStructMethodSelfReg = 0xFFFF;
  currentStructMethodIsConst = false;

  // The parameters and the body are the function's debug scope.
  DebugScopeGuard scope(builder, funcRef);
  InlineControlScope control(*this);

  u32 savedModuleIndex = inlineModuleIndex;
  inlineModuleIndex = foundModuleIndex;
  if (methodOwner) {
    const u32 selfHash = Utils::HashStr("self");
    u16 self = CopyArgumentValue(receiverReg);
    auto &binding = BindVariable(selfHash, self);
    binding.initialized = true;
    program.registerNameHashes[self] = selfHash;
    if (methodOwner->flags & EnumData::IS_SUM_TYPE)
      binding.structHash = program.registerStructTypes[self];
    else
      enumReceiverTypes[self] = methodOwner;
  }

  // Bind parameters to argument registers
  u32 paramCount =
      func.parameters.count < argCount ? func.parameters.count : argCount;
  for (u32 i = 0; i < paramCount; i++) {
    const auto &param = func.parameters[i];
    u32 paramNameHash = param.first.nameHash; // Parameter name
    if (argHandleTypes[i] != CoreType::INVALID) {
      // Texture functions read the slot from the handle, so bind it as is.
      auto &binding = BindVariable(paramNameHash, args[i]);
      binding.resourceType = argHandleTypes[i];
      binding.initialized = true;
      continue;
    }
    if (IsPointerParameter(func, i)) {
      BindPointerParameter(call, func, i, args[i]);
      continue;
    }
    u16 paramReg = CopyArgumentValue(args[i]);
    auto &binding = BindVariable(paramNameHash, paramReg);
    RecordParameterArrayDimensions(paramReg, func, i);
    binding.initialized = true;
    program.registerNameHashes[paramReg] = paramNameHash; // its own variable

    // Also set the type for the parameter based on the type name
    // The second element of the pair is the type name (e.g., "uint",
    // "float3")
    u32 paramTypeHash = 0;
    CoreType paramType =
        ResolveCoreTypeFromHash(param.second.nameHash, &paramTypeHash);

    if (paramType != CoreType::INVALID && paramType != CoreType::VOID) {
      SetRegisterType(paramReg, paramType);
      RecordEnumReceiver(paramReg, param.second.nameHash);
      if ((paramType == CoreType::CUSTOM || paramType == CoreType::ENUM) &&
          paramTypeHash != 0) {
        u32 structHash = LookupOrRegisterStructType(paramTypeHash);

        if (structHash != 0) {
          program.registerStructTypes[paramReg] = structHash;
          binding.structHash = structHash;
        }
      }
    }
  }

  // Create a register for the return value
  u16 returnReg = AllocateRegister();

  // Save the current return register and module index for nested inlining
  u16 savedReturnReg = inlineReturnReg;
  u16 savedReturnFlagReg = inlineReturnFlagReg;
  CoreType savedReturnType = inlineReturnType;
  u32 savedReturnCounter = inlineReturnCounter;
  u32 savedReturnFlagReads = inlineReturnFlagReads;
  u32 savedReturnStructHash = inlineReturnStructHash;
  inlineReturnReg = returnReg;
  inlineReturnType = func.returnType;
  inlineReturnStructHash = func.returnType == CoreType::CUSTOM ? func.returnTypeHash : 0;
  inlineReturnFlagReg = AllocateRegister();
  SetRegisterType(inlineReturnFlagReg, CoreType::BOOL);
  u32 inlineFirstInstruction = builder.currentInstruction;
  builder.EmitInstruction(OP_STORE_REG, inlineReturnFlagReg,
                          builder.EmitConstantBool(false));
  inlineReturnCounter = 0;
  inlineReturnFlagReads = 0;
  if (inlineStackDepth < MAX_INLINE_DEPTH) {
    inlineStackPacked[inlineStackDepth++] = funcRef.packed;
  }

  // Lower the function body
  if (func.body.Type() == ASTNodeType::PATTERN_MATCH) {
    const PatternMatchData &match = ast->GetPatternMatch(func.body);
    const EnumData *enumData = methodOwner;
    for (u32 p = 0; !enumData && p < func.parameters.count; ++p) {
      if (func.parameters[p].first.nameHash == match.scrutinee.nameHash) {
        enumData = SymbolTable::ResolveEnumDataByHash(symbols,
            SymbolTable::ResolveTypeAliasHashInScope(symbols, func.parameters[p].second.nameHash,
                                                     AliasOwnerKind(), AliasOwnerModuleIndex()));
        break;
      }
    }
    const auto *receiver = FindBinding(methodOwner ? Utils::HashStr("self")
                                                        : match.scrutinee.nameHash);
    if (!enumData || !receiver) {
      ReportError("Error: pattern function requires an enum argument\n");
    } else {
      SetRegisterType(returnReg, func.returnType);
      builder.EmitInstruction(OP_STORE_REG, returnReg, EmitZeroConstant(func.returnType));
      LowerEnumPatternBody(func.body, receiver->reg, *enumData);
    }
  } else if (func.body.Type() == ASTNodeType::BLOCK) {
    LowerBlock(func.body);
  } else if (func.returnType == CoreType::VOID) {
    const CoreType type = GetRegisterType(LowerExpression(func.body, ExpressionUse::Statement));
    if (type != CoreType::VOID && type != CoreType::INVALID)
      ReportErrorAt(func.body, "Error: void function cannot return a value\n");
  } else {
    // Single expression body
    StoreInlineReturn(func.body, LowerExpression(func.body));
  }
  builder.currentScope = scope.savedScope;  // What follows is the caller's

  // Restore state
  if (inlineStackDepth > 0) {
    inlineStackDepth--;
  }
  inlineDepth--;
  DropUnreadReturnFlag(inlineFirstInstruction);
  inlineReturnReg = savedReturnReg;
  inlineReturnFlagReg = savedReturnFlagReg;
  inlineReturnType = savedReturnType;
  inlineReturnStructHash = savedReturnStructHash;
  inlineReturnCounter = savedReturnCounter;
  inlineReturnFlagReads = savedReturnFlagReads;
  inlineModuleIndex = savedModuleIndex;
  currentStructMethodTypeHash = savedStructMethodTypeHash;
  currentStructMethodSelfReg = savedStructMethodSelfReg;
  currentStructMethodIsConst = savedStructMethodIsConst;

  if (func.returnType != CoreType::INVALID) {
    SetRegisterType(returnReg, func.returnType);
    RecordEnumReceiver(returnReg, func.returnTypeNameHash);
  }

  return returnReg;
}

inline NodeRef IRLowering::SpecializeFunction(
    NodeRef function, const OverloadTypeMask *arguments, NodeRef call) {
  const auto &decl = ast->GetFunction(function);
  auto &signature = ast->genericSignatures[decl.genericIndex];
  const auto &params = signature.parameters;
  auto concreteType = [&](u32 i) {
    return static_cast<CoreType>(std::countr_zero(arguments[i] & ~OVERLOAD_POINTER_MASK));
  };

  // Each declaration owns its instances. Compare the concrete bindings
  // directly, without searching every function or relying on a mangled name.
  for (u32 k = 0; k < signature.instances.count; ++k) {
    const auto &instance = ast->GetFunction(signature.instances[k]);
    bool match = true;
    for (u32 i = 0; i < params.count; ++i) {
      if (!params[i].allowedTypes || params[i].first != i) continue;
      if (instance.parameters[i].second.nameHash != GetCoreTypeNameHash(concreteType(i))) {
        match = false;
        break;
      }
    }
    if (match) return signature.instances[k];
  }

  std::vector<ASTClone::TypeSubstitution> substitutions;
  TypeMask boundTypes = 0;
  for (u32 i = 0; i < params.count; ++i) {
    if (!params[i].allowedTypes || params[i].first != i) continue;
    const auto type = concreteType(i);
    boundTypes |= mask(type);
    ArenaString name{};
    name.nameHash = GetCoreTypeNameHash(type);
    substitutions.push_back({decl.parameters[i].second.nameHash, name, type});
  }

  // Select before cloning so an uncovered call cannot create a bodyless
  // cached instance. With several bindings the first concrete arm wins.
  NodeRef body = decl.body;
  if (body.Type() == ASTNodeType::TYPE_PATTERN_MATCH) {
    const auto &pattern = ast->GetTypePatternMatch(body);
    NodeRef chosen = pattern.defaultArm;
    for (u32 i = 0; i < pattern.arms.count; ++i) {
      NodeRef armRef = pattern.arms[i];
      const auto &arm = ast->GetTypePatternArm(armRef);
      if (!arm.isDefault && (boundTypes & mask(arm.matchType))) {
        chosen = armRef;
        break;
      }
    }
    if (chosen.IsNull()) {
      std::string message = "Error: no matching type pattern in '" + decl.name.ToString() + "' for ";
      for (u32 i = 0; i < substitutions.size(); ++i) {
        if (i) message += ", ";
        message += SourceTypeName(substitutions[i].coreType);
      }
      ReportErrorAt(call, (message + "\n").c_str());
      return NodeRef::Null();
    }
    body = ast->GetTypePatternArm(chosen).body;
  }
  std::string name = "gfn_" + std::to_string(function.Index()) + "$" +
                     std::to_string(signature.instances.count);
  NodeRef instance = ASTClone::CloneFunction(ast, ast->arena, function, body, substitutions.data(),
                                             static_cast<u32>(substitutions.size()), name);
  if (instance.IsValid()) signature.instances.Push(ast->arena, instance);
  return instance;
}

// ============= Resource lookup and texture arrays =============

inline bool IRLowering::CheckTextureArguments(NodeRef ref, const FunctionCallData &call,
                                              u16 *args, const StdLib::IntrinsicData &data,
                                              bool &explicitSampler) {
  using Intrinsic = StdLib::Intrinsic;
  const auto op = static_cast<Intrinsic>(data.enumIndex);
  const u32 count = call.arguments.count;
  if (!count) {
    ReportErrorAt(ref, "Error: a texture operation requires a resource\n");
    return false;
  }
  const NodeRef first = call.arguments[0];
  const CoreType texture = GetResourceHandleType(first, args[0]);
  const bool store = op == Intrinsic::STORE;
  const bool query = op == Intrinsic::TEXTURE_SIZE || op == Intrinsic::TEXTURE_LEVELS;
  if (store) {
    const ResourceData *image = FindResource(first);
    if (!image || image->type != ResourceBinding::StorageImage) {
      ReportErrorAt(first, "Error: store() writes to a storage image; declare the resource as image2D\n");
      return false;
    }
  } else if (!(mask(texture) & TypeMasks::TEXTURE_TYPES)) {
    ReportErrorAt(first, "Error: the first argument of a texture operation must be a sampled texture\n");
    return false;
  }
  explicitSampler = !store && !query && count >= 2 && IsSamplerArgument(call.arguments[1], args[1]);
  const u32 expected = data.minParams + (explicitSampler ? 1 : 0);
  if (count < expected || count > (query ? data.maxParams : expected)) {
    const std::string name = call.name.ToString();
    ReportErrorAt(ref, ("Error: " + name + "() expects " + std::to_string(expected) +
                        (explicitSampler ? " arguments with an explicit sampler\n" :
                                           " arguments without an explicit sampler\n")).c_str());
    return false;
  }
  const u32 coord = explicitSampler ? 2 : 1;
  for (u32 i = coord; i < count; ++i) {
    if (GetResourceHandleType(call.arguments[i], args[i]) != CoreType::INVALID) {
      ReportErrorAt(call.arguments[i], "Error: expected a numeric argument, got a texture or sampler\n");
      return false;
    }
  }
  auto mismatch = [&](u32 i, const std::string &wanted) {
    std::string message = "Error: argument " + std::to_string(i + 1) + " of " +
                          call.name.ToString(sourceBase) + "() requires " + wanted +
                          ", got " + SourceTypeName(GetRegisterType(args[i])) + "\n";
    ReportErrorAt(call.arguments[i], message.c_str());
    return false;
  };
  auto requireType = [&](u32 i, CoreType wanted) {
    return GetRegisterType(args[i]) == wanted || mismatch(i, SourceTypeName(wanted));
  };
  auto integer = [&](u32 i) {
    const CoreType type = GetRegisterType(args[i]);
    return type == CoreType::INT || type == CoreType::UINT;
  };
  auto level = [&](u32 i) {
    return integer(i) || mismatch(i, "an int or uint mip level");
  };
  if (store)
    return requireType(1, CoreType::INT2) && requireType(2, CoreType::FLOAT4);
  if (query)
    return count == 1 || level(1);

  const bool fetch = op == Intrinsic::LOAD || op == Intrinsic::LOAD_OFFSET;
  const bool gather = op == Intrinsic::GATHER || op == Intrinsic::GATHER_OFFSET;
  const bool offset = IR::HasTextureOffset(IntrinsicToOpcode(op));
  program.hasTextureOffsets |= offset;
  if (texture == CoreType::TEXTURECUBE && (fetch || offset)) {
    ReportErrorAt(first, "Error: cube textures do not support texel loads or offsets\n");
    return false;
  }
  if (texture == CoreType::TEXTURE3D && (gather || op == Intrinsic::SAMPLE_CMP)) {
    ReportErrorAt(first, "Error: 3D textures do not support gather or depth comparison\n");
    return false;
  }

  // The layer of a 2D array is part of the coordinate, never a derivative
  // or offset. A cube direction has three derivatives per axis.
  const bool flat = texture == CoreType::TEXTURE2D;
  const CoreType coordinate = fetch ? (flat ? CoreType::INT2 : CoreType::INT3)
                                    : (flat ? CoreType::FLOAT2 : CoreType::FLOAT3);
  if (!requireType(coord, coordinate)) return false;
  const u32 extra = coord + 1;
  if (op == Intrinsic::SAMPLE_GRAD) {
    const CoreType gradient = flat || texture == CoreType::TEXTURE2DARRAY
                                  ? CoreType::FLOAT2 : CoreType::FLOAT3;
    return requireType(extra, gradient) && requireType(extra + 1, gradient);
  }
  if (fetch) {
    if (!level(extra)) return false;
  } else if (gather) {
    s64 component;
    if (!integer(extra) || !TryGetConstIndex(args[extra], call.arguments[extra], &component) ||
        component < 0 || component > 3) {
      ReportErrorAt(call.arguments[extra],
                    "Error: gather component must be a constant integer from 0 through 3\n");
      return false;
    }
    args[extra] = EmitConstantInt(static_cast<s32>(component));
  } else if (op != Intrinsic::SAMPLE && op != Intrinsic::SAMPLE_OFFSET) {
    // Explicit LOD, bias and comparison operands are floating-point scalars.
    if (!integer(extra) && GetRegisterType(args[extra]) != CoreType::FLOAT)
      return mismatch(extra, "a numeric scalar");
    args[extra] = ConvertRegisterToType(args[extra], CoreType::FLOAT);
  }
  return !offset || requireType(count - 1, texture == CoreType::TEXTURE3D
                                            ? CoreType::INT3 : CoreType::INT2);
}

inline const ResourceData *IRLowering::FindResource(NodeRef expr) const {
  if (expr.IsNull() || expr.Type() != ASTNodeType::MEMBER_ACCESS)
    return nullptr;
  const MemberAccessData &access = ast->GetMemberAccess(expr);
  if (access.object.IsNull() || access.object.Type() != ASTNodeType::IDENTIFIER ||
      ast->GetIdentifier(access.object).identifierKind != SpecialIdentifier::RESOURCES)
    return nullptr;
  Symbol *sym = SymbolTable::LookupByHash(const_cast<SymbolTableData *>(symbols),
                                          access.member.nameHash);
  if (!sym || sym->kind != SymbolKind::RESOURCE || sym->index >= symbols->resources.count)
    return nullptr;
  return &symbols->resources[sym->index];
}

inline const ResourceData *IRLowering::FindTextureArrayResource(NodeRef expr) const {
  const ResourceData *resource = FindResource(expr);
  return resource && resource->type == ResourceBinding::Texture && resource->arraySize
             ? resource : nullptr;
}

inline CoreType IRLowering::GetResourceHandleType(NodeRef expr, u16 reg) const {
    if (expr.IsNull())
        return CoreType::INVALID;
    if (expr.Type() == ASTNodeType::IDENTIFIER) {
        const auto *binding = FindBinding(ast->GetIdentifier(expr).name.nameHash);
        return binding && binding->reg == reg ? binding->resourceType : CoreType::INVALID;
    }
    if (expr.Type() == ASTNodeType::ARRAY_ACCESS) {
        const ResourceData* textures = FindTextureArrayResource(ast->GetArrayAccess(expr).array);
        return textures ? static_cast<CoreType>(textures->coreType) : CoreType::INVALID;
    }
    const ResourceData *resource = FindResource(expr);
    // An unindexed texture array is not a handle; its access already reported.
    if (resource && ((resource->type == ResourceBinding::Texture && !resource->arraySize) ||
                     resource->type == ResourceBinding::Sampler))
        return static_cast<CoreType>(resource->coreType);
    return CoreType::INVALID;
}

inline bool IRLowering::IsSamplerArgument(NodeRef argument, u16 reg) const {
    return GetResourceHandleType(argument, reg) == CoreType::SAMPLER;
}

inline u16 IRLowering::LowerTextureArrayElement(NodeRef ref, const ResourceData &textures,
                                                  TextureSelection *selection) {
  const ArrayAccessData &access = ast->GetArrayAccess(ref);
  const auto name = [&] { return ast->GetMemberAccess(access.array).member.ToString(); };
  if (textures.bindingIndex >= 32) {
    ReportErrorAt(ref, ("Error: texture array 'resources." + name() +
                        "' has no binding slot; list it in the pass's 'use resources'\n").c_str());
    return InvalidValue();
  }
  const u16 indexReg = LowerExpression(access.index);
  const CoreType indexType = GetRegisterType(indexReg);
  if (indexType != CoreType::INT && indexType != CoreType::UINT) {
    if (!hadError) ReportErrorAt(access.index, "Error: texture array index must be an int or uint scalar\n");
    return InvalidValue();
  }
  s64 index = 0;
  if (!TryGetConstIndex(indexReg, access.index, &index)) {
    if (!selection) {
      ReportErrorAt(ref, ("Error: texture array 'resources." + name() +
                          "' indexed with a non-constant index can only be passed directly "
                          "to a texture function, e.g. sample(resources." + name() + "[i], uv)\n").c_str());
      return InvalidValue();
    }
    *selection = {indexReg, textures.arraySize};
    return IR::MakeResourceHandle(textures.bindingIndex);
  }
  if (index < 0 || index >= static_cast<s64>(textures.arraySize)) {
    ReportErrorAt(ref, ("Error: index " + std::to_string(index) + " is out of bounds for texture array 'resources." +
                        name() + "' of length " + std::to_string(textures.arraySize) + "\n").c_str());
    return InvalidValue();
  }
  return IR::MakeResourceHandle(static_cast<u32>(textures.bindingIndex + index));
}

inline void IRLowering::EmitTextureCall(u16 dest, const FunctionCallData &call, const u16 *args,
                                         bool explicitSampler, TextureSelection selection) {
  using Intrinsic = StdLib::Intrinsic;
  const auto intrinsic = static_cast<Intrinsic>(StdLib::INTRINSICS[call.intrinsicIndex].enumIndex);
  const OpCode op = IntrinsicToOpcode(intrinsic);
  CoreType resultType = CoreType::FLOAT4;
  if (intrinsic == Intrinsic::TEXTURE_SIZE)
    resultType = StdLib::TextureSizeType(GetResourceHandleType(call.arguments[0], args[0]));
  else if (intrinsic == Intrinsic::TEXTURE_LEVELS)
    resultType = CoreType::INT;
  SetRegisterType(dest, resultType);

  // The optional sampler lives in metadata. Numeric arguments are already
  // evaluated and checked; absent arguments occupy unused operand slots.
  const u32 first = explicitSampler ? 2 : 1;
  const u16 coordinate = intrinsic == Intrinsic::TEXTURE_SIZE && call.arguments.count == 1
                             ? EmitConstantInt(0) : args[first];
  auto emit = [&](u16 result, u16 texture) {
    builder.EmitInstruction(op, result, texture, coordinate, args[first + 1], args[first + 2]);
    if (explicitSampler) {
      BWSL::SetTextureOpExplicitSamplerMetadata(program, builder.currentInstruction - 1,
                                                static_cast<u16>(IR::ResourceHandleSlot(args[1])));
    }
  };
  if (selection.count <= 1) {
    emit(dest, args[0]);
    return;
  }

  // GLSL ES 3.00 needs constant sampler indices, and Vulkan requires
  // dynamically uniform indexing. Emit one instruction per element and
  // select the last for indices outside the array, as before.
  const u16 indexReg = selection.index;
  const CoreType indexType = GetRegisterType(indexReg);
  auto lowerElement = [&](u32 elementIndex) {
    const u16 value = AllocateRegister();
    SetRegisterType(value, resultType);
    emit(value, IR::MakeResourceHandle(IR::ResourceHandleSlot(args[0]) + elementIndex));
    builder.EmitInstruction(OP_STORE_REG, dest, value);
  };
  auto lowerFrom = [&](auto &&self, u32 elementIndex) -> void {
    if (elementIndex + 1 == selection.count) {
      lowerElement(elementIndex);
      return;
    }
    u16 expected = indexType == CoreType::UINT ? EmitConstantUint(elementIndex)
                                               : EmitConstantInt(elementIndex);
    u16 equal = AllocateRegister();
    SetRegisterType(equal, CoreType::BOOL);
    builder.EmitInstruction(OP_IEQ, equal, indexReg, expected);
    u32 branch = builder.currentInstruction;
    builder.EmitInstruction(OP_BRANCH, 0, equal);
    u32 trueTarget = builder.currentInstruction;
    lowerElement(elementIndex);
    u32 jump = builder.currentInstruction;
    builder.EmitInstruction(OP_JUMP, 0, 0);
    u32 falseTarget = builder.currentInstruction;
    self(self, elementIndex + 1);
    u32 merge = builder.currentInstruction;
    builder.EmitInstruction(OP_NOP, 0, 0);
    program.SetBranchTargets(branch, trueTarget, falseTarget);
    program.structureInfo[branch] = IRProgram::PackStructure(IRProgram::STRUCT_IF_HEADER, merge);
    program.metadata[jump] = merge;
  };
  lowerFrom(lowerFrom, 0);
}

inline OpCode IRLowering::IntrinsicToOpcode(StdLib::Intrinsic intrinsic) {
  using Intrinsic = StdLib::Intrinsic;
  switch (intrinsic) {
  // Math
  case Intrinsic::LERP:
    return OP_LERP;
  case Intrinsic::SMOOTHSTEP:
    return OP_SMOOTHSTEP;
  case Intrinsic::SATURATE:
    return OP_SATURATE;
  case Intrinsic::FRACT:
    return OP_FRACT;
  case Intrinsic::STEP:
    return OP_STEP;
  case Intrinsic::SIGN:
    return OP_SIGN;
  case Intrinsic::FLOOR:
    return OP_FLOOR;
  case Intrinsic::CEIL:
    return OP_CEIL;
  case Intrinsic::ROUND:
    return OP_ROUND;
  case Intrinsic::TRUNC:
    return OP_TRUNC;
  case Intrinsic::FMOD:
    return OP_FREM;
  case Intrinsic::FMA:
    return OP_FMA;
  case Intrinsic::POW:
    return OP_POW;
  case Intrinsic::SQRT:
    return OP_SQRT;
  case Intrinsic::RSQRT:
    return OP_RSQRT;
  case Intrinsic::EXP:
    return OP_EXP;
  case Intrinsic::EXP2:
    return OP_EXP2;
  case Intrinsic::LOG:
    return OP_LOG;
  case Intrinsic::LOG2:
    return OP_LOG2;
  case Intrinsic::LDEXP:
    return OP_LDEXP;

  // Trigonometry
  case Intrinsic::SIN:
    return OP_SIN;
  case Intrinsic::COS:
    return OP_COS;
  case Intrinsic::TAN:
    return OP_TAN;
  case Intrinsic::ASIN:
    return OP_ASIN;
  case Intrinsic::ACOS:
    return OP_ACOS;
  case Intrinsic::ATAN:
    return OP_ATAN;
  case Intrinsic::ATAN2:
    return OP_ATAN2;
  case Intrinsic::SINH:
    return OP_SINH;
  case Intrinsic::COSH:
    return OP_COSH;
  case Intrinsic::TANH:
    return OP_TANH;
  case Intrinsic::DEGREES:
    return OP_DEGREES;
  case Intrinsic::RADIANS:
    return OP_RADIANS;

  // Vector
  case Intrinsic::DOT:
    return OP_DOT;
  case Intrinsic::CROSS:
    return OP_CROSS;
  case Intrinsic::NORMALIZE:
    return OP_NORMALIZE;
  case Intrinsic::LENGTH:
    return OP_LENGTH;
  case Intrinsic::DISTANCE:
    return OP_DISTANCE;
  case Intrinsic::REFLECT:
    return OP_REFLECT;
  case Intrinsic::REFRACT:
    return OP_REFRACT;
  case Intrinsic::FACEFORWARD:
    return OP_FACEFORWARD;

  // Matrix
  case Intrinsic::TRANSPOSE:
    return OP_MAT_TRANSPOSE;
  case Intrinsic::DETERMINANT:
    return OP_MAT_DET;
  case Intrinsic::INVERSE:
    return OP_MAT_INVERSE;

  // Derivatives (fragment only)
  case Intrinsic::DDX:
    return OP_DDX;
  case Intrinsic::DDY:
    return OP_DDY;
  case Intrinsic::DDX_FINE:
    return OP_DDX_FINE;
  case Intrinsic::DDY_FINE:
    return OP_DDY_FINE;
  case Intrinsic::DDX_COARSE:
    return OP_DDX_COARSE;
  case Intrinsic::DDY_COARSE:
    return OP_DDY_COARSE;
  case Intrinsic::FWIDTH:
    return OP_FWIDTH;
  case Intrinsic::FWIDTH_FINE:
    return OP_FWIDTH_FINE;
  case Intrinsic::FWIDTH_COARSE:
    return OP_FWIDTH_COARSE;

  // Texture operations - these need special handling
  case Intrinsic::SAMPLE:
    return OP_TEX_SAMPLE;
  case Intrinsic::SAMPLE_LOD:
    return OP_TEX_SAMPLE_LOD;
  case Intrinsic::SAMPLE_BIAS:
    return OP_TEX_SAMPLE_BIAS;
  case Intrinsic::SAMPLE_GRAD:
    return OP_TEX_SAMPLE_GRAD;
  case Intrinsic::SAMPLE_CMP:
    return OP_TEX_SAMPLE_CMP;
  case Intrinsic::SAMPLE_OFFSET:
    return OP_TEX_SAMPLE_OFFSET;
  case Intrinsic::SAMPLE_LOD_OFFSET:
    return OP_TEX_SAMPLE_LOD_OFFSET;
  case Intrinsic::SAMPLE_BIAS_OFFSET:
    return OP_TEX_SAMPLE_BIAS_OFFSET;
  case Intrinsic::GATHER:
    return OP_TEX_GATHER;
  case Intrinsic::GATHER_OFFSET:
    return OP_TEX_GATHER_OFFSET;
  case Intrinsic::LOAD:
    return OP_TEX_FETCH;
  case Intrinsic::LOAD_OFFSET:
    return OP_TEX_FETCH_OFFSET;
  case Intrinsic::STORE:
    return OP_IMG_STORE;

  // Synchronization
  case Intrinsic::BARRIER:
    return OP_BARRIER;
  case Intrinsic::MEMORY_BARRIER:
    return OP_MEM_FENCE;
  case Intrinsic::STORAGE_BARRIER:
    return OP_MEM_FENCE;

  // Wave/SIMD operations
  case Intrinsic::WAVE_ACTIVE_SUM:
    return OP_WAVE_SUM;
  case Intrinsic::WAVE_ACTIVE_PRODUCT:
    return OP_WAVE_MUL;
  case Intrinsic::WAVE_ACTIVE_MIN:
    return OP_WAVE_MIN;
  case Intrinsic::WAVE_ACTIVE_MAX:
    return OP_WAVE_MAX;
  case Intrinsic::WAVE_ACTIVE_ALL:
    return OP_WAVE_ALL;
  case Intrinsic::WAVE_ACTIVE_ANY:
    return OP_WAVE_ANY;
  case Intrinsic::WAVE_BROADCAST:
    return OP_WAVE_READ_LANE;
  case Intrinsic::WAVE_READ_FIRST:
    return OP_WAVE_READ_FIRST;

  // Atomics
  case Intrinsic::ATOMIC_ADD:
    return OP_ATOMIC_ADD;
  case Intrinsic::ATOMIC_MIN:
    return OP_ATOMIC_MIN;
  case Intrinsic::ATOMIC_MAX:
    return OP_ATOMIC_MAX;
  case Intrinsic::ATOMIC_AND:
    return OP_ATOMIC_AND;
  case Intrinsic::ATOMIC_OR:
    return OP_ATOMIC_OR;
  case Intrinsic::ATOMIC_XOR:
    return OP_ATOMIC_XOR;
  case Intrinsic::ATOMIC_EXCHANGE:
    return OP_ATOMIC_XCHG;
  case Intrinsic::ATOMIC_CMP_EXCHANGE:
    return OP_ATOMIC_CMP_XCHG;

  // Bit operations
  case Intrinsic::COUNT_BITS:
    return OP_POPCNT;
  case Intrinsic::REVERSE_BITS:
    return OP_REVERSE_BITS;
  case Intrinsic::FIRST_BIT_LOW:
    return OP_CTZ;
  case Intrinsic::FIRST_BIT_HIGH:
    return OP_CLZ;
  case Intrinsic::BITFIELD_EXTRACT:
    return OP_BITFIELD_EXTRACT;
  case Intrinsic::BITFIELD_INSERT:
    return OP_BITFIELD_INSERT;
  case Intrinsic::PACK_UNORM2X16:
    return OP_PACK_UNORM2X16;
  case Intrinsic::UNPACK_UNORM2X16:
    return OP_UNPACK_UNORM2X16;
  case Intrinsic::PACK_UNORM4X8:
    return OP_PACK_UNORM4X8;
  case Intrinsic::UNPACK_UNORM4X8:
    return OP_UNPACK_UNORM4X8;
  case Intrinsic::PACK_SNORM2X16:
    return OP_PACK_SNORM2X16;
  case Intrinsic::UNPACK_SNORM2X16:
    return OP_UNPACK_SNORM2X16;
  case Intrinsic::PACK_SNORM4X8:
    return OP_PACK_SNORM4X8;
  case Intrinsic::UNPACK_SNORM4X8:
    return OP_UNPACK_SNORM4X8;
  case Intrinsic::PACK_HALF2X16:
    return OP_PACK_HALF2X16;
  case Intrinsic::UNPACK_HALF2X16:
    return OP_UNPACK_HALF2X16;
  case Intrinsic::TEXTURE_SIZE:
    return OP_TEX_SIZE;
  case Intrinsic::TEXTURE_LEVELS:
    return OP_TEX_LEVELS;
  case Intrinsic::AS_FLOAT:
  case Intrinsic::AS_INT:
  case Intrinsic::AS_UINT:
    return OP_BITCAST;

  // Control flow
  case Intrinsic::SELECT:
    return OP_SELECT;

  // Boolean reductions
  case Intrinsic::ANY:
    return OP_ANY;
  case Intrinsic::ALL:
    return OP_ALL;

  // Float classification
  case Intrinsic::IS_NAN:
    return OP_ISNAN;
  case Intrinsic::IS_INF:
    return OP_ISINF;
  case Intrinsic::IS_FINITE:
    return OP_ISFINITE;
  case Intrinsic::IS_NORMAL:
    return OP_ISNORMAL;

  default:
    return OP_NOP;
  }
}


} // namespace BWSL::IR
