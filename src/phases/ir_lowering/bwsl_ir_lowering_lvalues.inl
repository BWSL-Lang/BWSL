// Part of the header-only IRLowering implementation. Include via bwsl_ir_lowering.h only.
#pragma once
#include "bwsl_ir_lowering.h"

namespace BWSL::IR {

namespace {

using Utils::DecodeSwizzleByHash;

// Reports an error and returns false if a swizzle on a vector of
// `vectorType` uses a component past its end, e.g. .z or .xyzw on a float2.
// The single .x or .r of a scalar is an identity.
inline bool CheckSwizzleInRange(IRLowering *lowering, NodeRef node,
                                CoreType vectorType, const u8 *indices,
                                u32 length) {
    u32 count = lowering->GetVectorDimension(vectorType);
    if (count < 2) {
        if (!(mask(vectorType) & TypeMasks::SCALAR_TYPES) || (length == 1 && indices[0] == 0))
            return true;
        lowering->ReportErrorAt(node, "Error: a scalar only has the single component .x or .r\n");
        return false;
    }
    for (u32 i = 0; i < length; i++) {
        if (indices[i] >= count) {
            char msg[192];
            snprintf(msg, sizeof(msg),
                     "Error: invalid swizzle - component '%c' ('%c') is out "
                     "of range for %s, which has %u components\n",
                     "xyzw"[indices[i]], "rgba"[indices[i]],
                     CoreTypeToString(vectorType), count);
            lowering->ReportErrorAt(node, msg);
            return false;
        }
    }
    return true;
}

inline u32 FindStructTypeIndex(IRLowering *lowering, u32 structTypeHash) {
  if (!lowering || structTypeHash == 0) return 0xFFFFFFFF;

  u32 canonicalHash = lowering->LookupOrRegisterStructType(structTypeHash);
  if (canonicalHash != 0) {
    auto canonicalIt = lowering->structTypeMap.find(canonicalHash);
    if (canonicalIt != lowering->structTypeMap.end()) {
      return canonicalIt->second;
    }
  }

  auto directIt = lowering->structTypeMap.find(structTypeHash);
  if (directIt != lowering->structTypeMap.end()) {
    return directIt->second;
  }

  return 0xFFFFFFFF;
}

inline u32 ResolveStructHashForStaticAccess(IRLowering *lowering, NodeRef expr) {
  if (!lowering || expr.IsNull()) return 0;

  switch (expr.Type()) {
  case ASTNodeType::IDENTIFIER: {
    const IdentifierData &ident = lowering->ast->GetIdentifier(expr);
    if (const auto *binding = lowering->FindBinding(ident.name.nameHash))
      return binding->structHash;

    const u32 field = lowering->ReceiverFieldOffset(ident.name.nameHash);
    if (field != INVALID_INDEX)
      return lowering->program.structFieldTypeHashes[field];

    Symbol *sym = SymbolTable::LookupAny(
        const_cast<SymbolTableData *>(lowering->symbols), ident.name);
    if (sym && sym->kind == SymbolKind::VARIABLE &&
        sym->index < lowering->symbols->variables.count) {
      const VariableData &varData = lowering->symbols->variables[sym->index];
      if (varData.typeInfo.coreType == CoreType::CUSTOM ||
          varData.typeInfo.coreType == CoreType::ENUM) {
        return varData.typeInfo.customTypeHash;
      }
    }
    return 0;
  }

  case ASTNodeType::MEMBER_ACCESS: {
    const MemberAccessData &access = lowering->ast->GetMemberAccess(expr);

    if (access.object.Type() == ASTNodeType::IDENTIFIER) {
      const IdentifierData &obj = lowering->ast->GetIdentifier(access.object);
      if (obj.identifierKind == SpecialIdentifier::RESOURCES) {
        Symbol *sym = SymbolTable::LookupResource(
            const_cast<SymbolTableData *>(lowering->symbols), access.member);
        if (sym && sym->index < lowering->symbols->resources.count) {
          const ResourceData &resData = lowering->symbols->resources[sym->index];
          if (resData.structTypeHash != 0) {
            return resData.structTypeHash;
          }
          if (static_cast<CoreType>(resData.coreType) == CoreType::CUSTOM) {
            return resData.typeName.nameHash;
          }
        }
        return 0;
      }
    }

    u32 objectStructHash =
        ResolveStructHashForStaticAccess(lowering, access.object);
    u32 structIdx = FindStructTypeIndex(lowering, objectStructHash);
    if (structIdx == 0xFFFFFFFF) return 0;

    const IRProgram::StructTypeInfo &info =
        lowering->program.structTypes[structIdx];
    for (u32 i = 0; i < info.fieldCount; i++) {
      u32 fieldOffset = info.fieldOffset + i;
      if (lowering->program.structFieldNameHashes[fieldOffset] !=
          access.member.nameHash) {
        continue;
      }

      CoreType fieldType =
          static_cast<CoreType>(lowering->program.structFieldTypes[fieldOffset]);
      if (fieldType == CoreType::CUSTOM || fieldType == CoreType::ENUM) {
        return lowering->program.structFieldTypeHashes[fieldOffset];
      }
      return 0;
    }
    return 0;
  }

  case ASTNodeType::ARRAY_ACCESS: {
    const ArrayAccessData &arrayAccess = lowering->ast->GetArrayAccess(expr);
    return ResolveStructHashForStaticAccess(lowering, arrayAccess.array);
  }

  default:
    return 0;
  }
}

// Length of dimension `depth` (0 = outermost) of an array whose declared
// dimensions are `dims`; a one-dimensional array has no `dims` and is
// `flatLength` long. Multi-dimensional arrays are flattened, so their
// flattened length is never the answer.
inline u32 ArrayDimensionLength(const ArenaArray<u32> *dims, u32 flatLength,
                                u32 depth) {
  if (dims && dims->count > 1) return depth < dims->count ? (*dims)[depth] : 0;
  return depth == 0 ? flatLength : 0;
}

inline u32 VariableArrayDimensionLength(IRLowering *lowering,
                                        const VariableData &data, u32 depth) {
  const ArenaArray<u32> *dims = nullptr;
  if (data.constDecl.IsValid() &&
      data.constDecl.Type() == ASTNodeType::VARIABLE_DECL) {
    dims = &lowering->ast->GetVariableDecl(data.constDecl).arraySizes;
  }
  return ArrayDimensionLength(dims, data.typeInfo.arrayLength, depth);
}

// Static `.length` of `expr`. `grid[i]` on a `T[2][3] grid` is the inner
// `T[3]`, so each declared dimension subscripted selects the next one; the
// index values themselves do not matter.
inline u32 ResolveStaticArrayLength(IRLowering *lowering, NodeRef expr) {
  if (!lowering || expr.IsNull()) return 0;

  u32 depth = 0;
  while (expr.Type() == ASTNodeType::ARRAY_ACCESS) {
    const ArrayAccessData &access = lowering->ast->GetArrayAccess(expr);
    ++depth;
    expr = access.array;
  }

  if (expr.Type() == ASTNodeType::IDENTIFIER) {
    const IdentifierData &ident = lowering->ast->GetIdentifier(expr);
    u32 bindingHash = lowering->ast->identifierConstBindingHashes[expr.Index()];
    // Local arrays are declared during lowering, so the symbol table doesn't
    // know them; their length is in the lowering's local-array table.
    const auto *local = lowering->FindBinding(
        bindingHash ? bindingHash : ident.name.nameHash);
    if (local &&
        local->reg < MAX_REGISTERS &&
        lowering->program.registerStorageInfo) {
      u32 info = lowering->program.registerStorageInfo[local->reg];
      u32 arrayIdx = info >> IRProgram::STORAGE_BINDING_SHIFT;
      if ((info & IRProgram::STORAGE_IS_LOCAL_ARRAY) &&
          arrayIdx < lowering->program.localArrayCount) {
        return ArrayDimensionLength(lowering->ArrayDimensions(local->reg),
                                    lowering->program.localArraySizes[arrayIdx], depth);
      }
      if ((info & IRProgram::STORAGE_IS_SHARED) && arrayIdx < lowering->program.sharedVarCount)
        return ArrayDimensionLength(lowering->ArrayDimensions(local->reg),
                                    lowering->program.sharedArraySizes[arrayIdx], depth);
    }
    if (local) return 0;
    if (!bindingHash) {
      const u32 field = lowering->ReceiverFieldOffset(ident.name.nameHash);
      if (field != INVALID_INDEX)
        return depth == 0 ? lowering->program.structFieldArraySizes[field] : 0;
    }
    Symbol *sym = bindingHash
        ? SymbolTable::LookupByHash(
              const_cast<SymbolTableData *>(lowering->symbols), bindingHash)
        : SymbolTable::LookupAny(
              const_cast<SymbolTableData *>(lowering->symbols), ident.name);
    if (sym && sym->kind == SymbolKind::VARIABLE &&
        sym->index < lowering->symbols->variables.count) {
      return VariableArrayDimensionLength(
          lowering, lowering->symbols->variables[sym->index], depth);
    }
    return 0;
  }

  if (expr.Type() != ASTNodeType::MEMBER_ACCESS) {
    return 0;
  }

  if (const ResourceData *resource = lowering->FindResource(expr))
    return ArrayDimensionLength(&resource->arraySizes, resource->arraySize, depth);

  const MemberAccessData &access = lowering->ast->GetMemberAccess(expr);
  if (access.isModuleQualified &&
      access.object.Type() == ASTNodeType::IDENTIFIER &&
      SymbolTable::ResolveModuleIndexByHashInScope(
          const_cast<SymbolTableData *>(lowering->symbols),
          lowering->ast->GetIdentifier(access.object).name.nameHash,
          lowering->AliasOwnerKind(), lowering->AliasOwnerModuleIndex()) !=
          INVALID_INDEX) {
    Symbol *sym = SymbolTable::LookupByHash(
        const_cast<SymbolTableData *>(lowering->symbols), access.qualifiedNameHash);
    if (sym && sym->kind == SymbolKind::VARIABLE)
      return VariableArrayDimensionLength(
          lowering, lowering->symbols->variables[sym->index], depth);
  }
  // Struct array fields are one-dimensional.
  if (depth > 0) return 0;
  u32 objectStructHash =
      ResolveStructHashForStaticAccess(lowering, access.object);
  u32 structIdx = FindStructTypeIndex(lowering, objectStructHash);
  if (structIdx == 0xFFFFFFFF) return 0;

  const IRProgram::StructTypeInfo &info =
      lowering->program.structTypes[structIdx];
  for (u32 i = 0; i < info.fieldCount; i++) {
    u32 fieldOffset = info.fieldOffset + i;
    if (lowering->program.structFieldNameHashes[fieldOffset] ==
        access.member.nameHash) {
      return lowering->program.structFieldArraySizes[fieldOffset];
    }
  }

  return 0;
}

struct DirectStructArrayFieldAccess {
  u16 objectReg = 0xFFFF;
  u32 objectNameHash = 0;
  u32 structTypeHash = 0;
  u16 fieldIndex = 0xFFFF;
  u32 fieldOffset = 0;
  CoreType elemType = CoreType::INVALID;
  u32 elemStructHash = 0;
};

inline bool ResolveDirectStructArrayFieldAccess(
    IRLowering *lowering, NodeRef expr, DirectStructArrayFieldAccess *out) {
  if (!lowering || !out || expr.Type() != ASTNodeType::MEMBER_ACCESS) {
    return false;
  }

  const MemberAccessData &fieldAccess = lowering->ast->GetMemberAccess(expr);
  if (fieldAccess.object.Type() != ASTNodeType::IDENTIFIER) {
    return false;
  }

  const IdentifierData &obj = lowering->ast->GetIdentifier(fieldAccess.object);
  if (obj.identifierKind != SpecialIdentifier::NONE &&
      obj.identifierKind != SpecialIdentifier::SELF) {
    return false;
  }

  u16 objReg = lowering->GetOrAllocateVariable(obj.name.nameHash);
  u32 structTypeHash = 0;
  const auto *binding = lowering->FindBinding(obj.name.nameHash);
  if (binding && binding->structHash) {
    structTypeHash = binding->structHash;
  } else if (objReg < MAX_REGISTERS) {
    structTypeHash = lowering->program.registerStructTypes[objReg];
  }

  auto structIt = structTypeHash != 0
                      ? lowering->structTypeMap.find(structTypeHash)
                      : lowering->structTypeMap.end();
  if (structIt == lowering->structTypeMap.end()) {
    return false;
  }

  const IRProgram::StructTypeInfo &info =
      lowering->program.structTypes[structIt->second];
  for (u16 fi = 0; fi < info.fieldCount; fi++) {
    u32 fieldOffset = info.fieldOffset + fi;
    if (lowering->program.structFieldNameHashes[fieldOffset] !=
        fieldAccess.member.nameHash) {
      continue;
    }
    if (!lowering->program.structFieldArraySizes ||
        lowering->program.structFieldArraySizes[fieldOffset] == 0) {
      return false;
    }

    out->objectReg = objReg;
    out->objectNameHash = obj.name.nameHash;
    out->structTypeHash = structTypeHash;
    out->fieldIndex = fi;
    out->fieldOffset = info.fieldOffset;
    out->elemType =
        static_cast<CoreType>(lowering->program.structFieldTypes[fieldOffset]);
    if (lowering->program.structFieldTypeHashes) {
      out->elemStructHash =
          lowering->program.structFieldTypeHashes[fieldOffset];
    }
    return true;
  }

  return false;
}

} // namespace

// ============= In-place struct variables =============

// A register that holds a struct variable's own value: a declared local, a
// parameter copy or `self`. Declarations and parameter copies get a fresh
// register (registerNameHashes marks it), so writing it in place can't affect
// another value. Pointers, arrays and shared or uniform storage don't qualify.
inline bool IRLowering::IsInPlaceStructVariable(u16 reg) const {
  if (!IR::IsRegister(reg)) return false;
  if (program.registerNameHashes[reg] == 0) return false;
  if (static_cast<CoreType>(program.registerTypes[reg]) != CoreType::CUSTOM)
    return false;
  u32 structHash = program.registerStructTypes[reg];
  if (structHash == 0 || structTypeMap.find(structHash) == structTypeMap.end())
    return false;
  constexpr u32 notInPlace =
      IRProgram::STORAGE_IS_PTR | IRProgram::STORAGE_IS_SHARED |
      IRProgram::STORAGE_IS_LOCAL_ARRAY | IRProgram::STORAGE_IS_FIELD_PTR |
      IRProgram::STORAGE_IS_UNIFORM_ARRAY;
  return (program.registerStorageInfo[reg] & notInPlace) == 0;
}

inline bool IRLowering::ResolveLocalField(const LocalPlace &base,
                                          u32 memberHash, bool emit,
                                          LocalPlace *out) {
  if (base.type != CoreType::CUSTOM || base.structHash == 0 ||
      base.arrayLength != 0) {
    return false;
  }
  auto structIt = structTypeMap.find(base.structHash);
  if (structIt == structTypeMap.end()) return false;
  const IRProgram::StructTypeInfo &info = program.structTypes[structIt->second];
  for (u32 i = 0; i < info.fieldCount; i++) {
    u32 field = info.fieldOffset + i;
    if (program.structFieldNameHashes[field] != memberHash) continue;
    return ResolveLocalFieldAt(base, info, i, emit, out);
  }
  return false;
}

inline bool IRLowering::ResolveLocalFieldAt(
    const LocalPlace &base, const IRProgram::StructTypeInfo &info,
    u32 index, bool emit, LocalPlace *out) {
  if (index >= info.fieldCount) return false;
  u32 field = info.fieldOffset + index;
  CoreType fieldType = static_cast<CoreType>(program.structFieldTypes[field]);
  u32 fieldTypeHash =
      program.structFieldTypeHashes ? program.structFieldTypeHashes[field] : 0;
  *out = base;
  out->isPointer = true;
  out->type = fieldType;
  out->fieldOwnerHash = base.structHash;
  out->fieldIndex = index;
  out->structHash = (fieldType == CoreType::CUSTOM ||
                     fieldType == CoreType::ENUM) ? fieldTypeHash : 0;
  out->arrayLength =
      program.structFieldArraySizes ? program.structFieldArraySizes[field] : 0;
  if (!emit) return true;

  u16 dest = AllocateRegister();
  if (dest >= MAX_REGISTERS) return false;
  builder.EmitInstruction(base.inStorage ? OP_STORAGE_FIELD : OP_LOCAL_FIELD_PTR,
                          dest, base.reg, static_cast<u16>(index));
  program.metadata[builder.currentInstruction - 1] = base.structHash;
  if (base.inStorage) {
    SetRegisterType(dest, fieldType);
    program.registerStructTypes[dest] = out->structHash;
    out->reg = dest;
    return true;
  }
  SetRegisterType(dest, CoreType::CUSTOM);
  program.registerStorageInfo[dest] =
      (static_cast<u32>(base.reg) << 16) |
      (static_cast<u32>(fieldType) << 8) | IRProgram::STORAGE_IS_PTR |
      IRProgram::STORAGE_IS_FIELD_PTR;
  program.registerStructTypes[dest] = out->structHash;
  if (!base.isPointer) {
    // The variable now lives in memory; SSA leaves it alone.
    program.registerStorageInfo[base.reg] |=
        IRProgram::STORAGE_IS_ADDRESS_TAKEN;
  }
  out->reg = dest;
  return true;
}

inline bool IRLowering::ResolveLocalPlace(NodeRef expr, bool emit,
                                          LocalPlace *out, bool forAddress) {
  switch (expr.Type()) {
  case ASTNodeType::IDENTIFIER: {
    const IdentifierData &ident = ast->GetIdentifier(expr);
    if (ident.identifierKind != SpecialIdentifier::NONE &&
        ident.identifierKind != SpecialIdentifier::SELF) {
      return false;
    }
    if (const auto *var = FindBinding(ident.name.nameHash)) {
      const bool indirect = ident.identifierKind == SpecialIdentifier::SELF &&
                            (var->storageReceiver || IsPointerValue(var->reg));
      if (!indirect && !IsInPlaceStructVariable(var->reg)) return false;
      *out = {};
      out->isPointer = indirect;
      out->inStorage = var->storageReceiver;
      out->reg = out->rootReg = var->reg;
      out->type = CoreType::CUSTOM;
      out->structHash = program.registerStructTypes[var->reg];
      out->rootNameHash = ident.name.nameHash;
      return true;
    }
    // A receiver field named without `self.` inside a struct method.
    if (currentStructMethodTypeHash == 0) return false;
    LocalPlace self;
    const auto *binding = FindBinding(Utils::HashStr("self"));
    self.inStorage = binding && binding->storageReceiver;
    self.isPointer = self.inStorage || IsPointerValue(currentStructMethodSelfReg);
    if (!self.isPointer && !IsInPlaceStructVariable(currentStructMethodSelfReg)) return false;
    self.reg = self.rootReg = currentStructMethodSelfReg;
    self.type = CoreType::CUSTOM;
    self.structHash = program.registerStructTypes[currentStructMethodSelfReg];
    self.rootNameHash = Utils::HashStr("self");
    return ResolveLocalField(self, ident.name.nameHash, emit, out);
  }
  case ASTNodeType::UNARY_OP: {
    const auto &op = ast->GetUnaryOp(expr);
    if (!forAddress || op.op != UnaryOpType::DEREFERENCE ||
        op.operand.Type() != ASTNodeType::IDENTIFIER) return false;
    const u32 name = ast->GetIdentifier(op.operand).name.nameHash;
    const auto *binding = FindBinding(name);
    if (!binding || !IsPointerValue(binding->reg) ||
        ((program.registerStorageInfo[binding->reg] >> 8) & 0xFF) != static_cast<u32>(CoreType::CUSTOM))
      return false;
    *out = {};
    out->reg = out->rootReg = binding->reg;
    out->rootNameHash = name;
    out->type = CoreType::CUSTOM;
    out->structHash = program.registerStructTypes[out->reg];
    out->isPointer = true;
    return true;
  }
  case ASTNodeType::MEMBER_ACCESS: {
    const MemberAccessData &access = ast->GetMemberAccess(expr);
    if (access.isModuleQualified) return false;
    LocalPlace base;
    return ResolveLocalPlace(access.object, emit, &base, forAddress) &&
           ResolveLocalField(base, access.member.nameHash, emit, out);
  }
  case ASTNodeType::ARRAY_ACCESS: {
    const ArrayAccessData &access = ast->GetArrayAccess(expr);
    // A pointer or method needs an address into a local array, even when
    // ordinary reads and writes can use direct array load/store operations.
    if (forAddress) {
      NodeRef root = access.array;
      u32 depth = 1;
      while (root.Type() == ASTNodeType::ARRAY_ACCESS) {
        root = ast->GetArrayAccess(root).array;
        ++depth;
      }
      if (root.Type() == ASTNodeType::IDENTIFIER) {
        const u32 name = ast->GetIdentifier(root).name.nameHash;
        const auto *binding = FindBinding(name);
        if (binding && IR::LocalArrayIndex(&program, binding->reg) < program.localArrayCount &&
            GetRegisterType(binding->reg) == CoreType::CUSTOM) {
          const auto *dims = ArrayDimensions(binding->reg);
          if (depth != (dims && dims->count ? dims->count : 1)) return false;
          *out = {};
          out->reg = out->rootReg = binding->reg;
          out->rootNameHash = name;
          out->type = CoreType::CUSTOM;
          out->structHash = program.registerStructTypes[out->reg];
          out->isPointer = true;
          if (!emit) return true;
          u16 index;
          return LowerSubscript(access, out->reg, index) && EmitLocalElementPointer(out, index);
        }
      }
    }
    LocalPlace base;
    if (!ResolveLocalPlace(access.array, emit, &base, forAddress) || base.arrayLength == 0)
      return false;
    *out = base;
    if (!emit) {
      out->arrayLength = 0;
      return true;
    }

    u16 index = LowerIndexExpression(access.index);
    CheckConstIndexInBounds(index, access.index, base.arrayLength);
    return EmitLocalElementPointer(out, index);
  }
  default:
    return false;
  }
}

inline bool IRLowering::EmitLocalElementPointer(LocalPlace *place, u16 index) {
  u16 dest = AllocateRegister();
  if (dest >= MAX_REGISTERS) return false;
  builder.EmitInstruction(place->inStorage ? OP_STORAGE_INDEX : OP_LOCAL_INDEX_PTR,
                          dest, place->reg, index);
  SetRegisterType(dest, place->inStorage ? place->type : CoreType::CUSTOM);
  if (!place->inStorage) {
    program.registerStorageInfo[dest] =
        (static_cast<u32>(place->reg) << 16) |
        (static_cast<u32>(place->type) << 8) | IRProgram::STORAGE_IS_PTR |
        IRProgram::STORAGE_IS_FIELD_PTR;
  }
  program.registerStructTypes[dest] = place->structHash;
  place->reg = dest;
  place->arrayLength = 0;
  return true;
}

inline u16 IRLowering::TryLoadLocalPlace(NodeRef expr) {
  LocalPlace place;
  if (!ResolveLocalPlace(expr, false, &place) || !place.isPointer ||
      place.arrayLength != 0) {
    return 0xFFFF;
  }
  if (!ResolveLocalPlace(expr, true, &place)) return IR::UnusedOperand;
  u16 dest = AllocateRegister();
  builder.EmitInstruction(place.inStorage ? OP_STORAGE_LOAD : OP_LOCAL_LOAD, dest, place.reg);
  SetRegisterType(dest, place.type);
  RecordEnumField(dest, place.fieldOwnerHash, place.fieldIndex);
  if (dest < MAX_REGISTERS) program.registerStructTypes[dest] = place.structHash;
  return dest;
}

inline bool IRLowering::TryStoreLocalPlace(NodeRef target, u16 valueReg) {
  LocalPlace place;
  if (!ResolveLocalPlace(target, false, &place) || !place.isPointer) {
    return false;
  }
  // A const variable keeps its existing diagnostics.
  auto &root = localBindings.at(place.rootNameHash);
  if (root.isConst &&
      !(currentStructMethodIsConst &&
        place.rootReg == currentStructMethodSelfReg)) {
    return false;
  }
  if (currentStructMethodIsConst && place.rootReg == currentStructMethodSelfReg) {
    ReportError("Error: cannot assign to receiver field inside const method\n");
    return true;
  }
  if (!root.initialized) {
    builder.EmitInstruction(OP_STORE_REG, place.rootReg,
                            EmitZeroStruct(program.registerStructTypes[place.rootReg]));
    root.initialized = true;
  }
  if (place.arrayLength != 0) {
    if (place.inStorage) {
      ReportErrorAt(target, "Error: assign a storage buffer's array field one element at a time\n");
      return true;
    }
    if (ResolveLocalPlace(target, true, &place))
      StoreArrayValue(target, place.rootReg, valueReg, &place);
    return true;
  }
  if (!CheckStoreShape(target, valueReg, place.type, place.structHash)) return true;
  ResolveLocalPlace(target, true, &place);
  if (place.type != CoreType::CUSTOM && place.type != CoreType::ENUM)
    valueReg = ConvertRegisterToType(valueReg, place.type);
  builder.EmitInstruction(OP_LOCAL_STORE, 0, place.reg, valueReg);
  return true;
}

// The storage buffer `resources.name` names, or nullptr.
inline const ResourceData *StorageBufferOf(IRLowering *lowering, NodeRef expr) {
  const ResourceData *resource = lowering->FindResource(expr);
  return resource && resource->type == ResourceBinding::StorageBuffer ? resource : nullptr;
}

inline bool IRLowering::ResolveStoragePlace(NodeRef expr, bool emit,
                                            StoragePlace *out) {
  // A pointer below the element carries no binding: the SPIR-V backend reads
  // the binding as "this indexes the buffer itself".
  const auto pointer = [&](const StoragePlace &place, u32 storageInfo) {
    u16 dest = AllocateRegister();
    if (dest >= MAX_REGISTERS) return u16(0xFFFF);
    SetRegisterType(dest, place.type);
    program.registerStructTypes[dest] = place.structHash;
    program.registerStorageInfo[dest] = storageInfo;
    return dest;
  };
  if (expr.Type() == ASTNodeType::ARRAY_ACCESS) {
    const ArrayAccessData &access = ast->GetArrayAccess(expr);
    if (const ResourceData *buffer = StorageBufferOf(this, access.array)) {
      *out = {};
      out->structHash = buffer->structTypeHash;
      out->type = buffer->structTypeHash != 0
                      ? CoreType::CUSTOM
                      : static_cast<CoreType>(buffer->coreType);
      if (!emit) return true;
      u16 base = LowerExpression(access.array, ExpressionUse::Collection);
      u16 index = LowerIndexExpression(access.index);
      CheckStorageIndex(index, access.index);
      out->reg = pointer(*out, (buffer->bindingIndex << IRProgram::STORAGE_BINDING_SHIFT) |
                                   IRProgram::STORAGE_IS_PTR);
      if (out->reg == 0xFFFF) return false;
      builder.EmitInstruction(OP_STORAGE_INDEX, out->reg, base, index);
      return true;
    }
    StoragePlace base;
    if (!ResolveStoragePlace(access.array, emit, &base)) return false;
    *out = base;
    if (base.arrayLength != 0) {
      out->arrayLength = 0;
    } else if (mask(base.type) & TypeMasks::MATRIX_TYPES) {
      out->type = base.type == CoreType::MAT4 ? CoreType::FLOAT4 :
                  base.type == CoreType::MAT3 ? CoreType::FLOAT3 : CoreType::FLOAT2;
    } else if (GetVectorDimension(base.type) > 1) {
      out->type = GetScalarComponentType(base.type);
    } else {
      return false;
    }
    if (!emit) return true;
    u16 index = LowerIndexExpression(access.index);
    if (base.arrayLength != 0) {
      CheckConstIndexInBounds(index, access.index, base.arrayLength);
    } else {
      CheckConstComponentIndex(index, access.index, base.type);
    }
    out->reg = pointer(*out, 0);
    if (out->reg == 0xFFFF) return false;
    builder.EmitInstruction(OP_STORAGE_INDEX, out->reg, base.reg, index);
    return true;
  }
  if (expr.Type() != ASTNodeType::MEMBER_ACCESS) return false;
  const MemberAccessData &access = ast->GetMemberAccess(expr);
  StoragePlace base;
  if (access.isModuleQualified || !ResolveStoragePlace(access.object, false, &base) ||
      base.arrayLength != 0) {
    return false;
  }
  if (base.type == CoreType::CUSTOM) {
    u32 field = 0;
    CoreType fieldType = CoreType::INVALID;
    if (!FindStructField(base.structHash, access.member.nameHash, &field, &fieldType, nullptr))
      return false;
    auto structIt = structTypeMap.find(base.structHash);
    u32 member = program.structTypes[structIt->second].fieldOffset + field;
    *out = {};
    out->type = fieldType;
    out->structHash = (fieldType == CoreType::CUSTOM || fieldType == CoreType::ENUM)
                          ? program.structFieldTypeHashes[member] : 0;
    out->arrayLength = program.structFieldArraySizes ? program.structFieldArraySizes[member] : 0;
    if (!emit) return true;
    ResolveStoragePlace(access.object, true, &base);
    out->reg = pointer(*out, 0);
    if (out->reg == 0xFFFF) return false;
    builder.EmitInstruction(OP_STORAGE_FIELD, out->reg, base.reg, static_cast<u16>(field));
    program.metadata[builder.currentInstruction - 1] = base.structHash;
    return true;
  }
  // One vector component; a longer swizzle is not one place.
  u8 indices[4] = {};
  u32 length = 0;
  if (GetVectorDimension(base.type) < 2 ||
      !DecodeSwizzleByHash(access.member.nameHash, access.member.nameLength, indices, &length) ||
      length != 1 || indices[0] >= GetVectorDimension(base.type)) {
    return false;
  }
  *out = {};
  out->type = GetScalarComponentType(base.type);
  if (!emit) return true;
  ResolveStoragePlace(access.object, true, &base);
  out->reg = pointer(*out, 0);
  if (out->reg == 0xFFFF) return false;
  builder.EmitInstruction(OP_STORAGE_INDEX, out->reg, base.reg,
                          EmitConstantUint(indices[0]));
  return true;
}

inline bool IRLowering::TryStoreStoragePlace(NodeRef target, u16 valueReg) {
  NodeRef root = target;
  NodeRef resource = NodeRef::Null();
  NodeRef element = NodeRef::Null();
  while (root.Type() == ASTNodeType::MEMBER_ACCESS || root.Type() == ASTNodeType::ARRAY_ACCESS) {
    element = resource;
    resource = root;
    root = root.Type() == ASTNodeType::MEMBER_ACCESS ? ast->GetMemberAccess(root).object
                                                     : ast->GetArrayAccess(root).array;
  }
  if (root.Type() != ASTNodeType::IDENTIFIER ||
      ast->GetIdentifier(root).identifierKind != SpecialIdentifier::RESOURCES) {
    return false;
  }
  if (!StorageBufferOf(this, resource)) {
    std::string name = resource.Type() == ASTNodeType::MEMBER_ACCESS
                           ? ast->GetMemberAccess(resource).member.ToString() : std::string();
    ReportErrorAt(target, ("Error: resources." + name +
                           " is read-only; only storage buffer elements can be assigned\n").c_str());
    return true;
  }
  if (element.Type() != ASTNodeType::ARRAY_ACCESS) {
    ReportErrorAt(resource, "Error: index the storage buffer before assigning an element\n");
    return true;
  }
  // `resources.buffer[i] = value` stores the element directly.
  if (target.packed == element.packed) return false;
  StoragePlace place;
  if (ResolveStoragePlace(target, false, &place)) {
    if (place.arrayLength != 0) {
      ReportErrorAt(target, "Error: assign a storage buffer's array field one element at a time\n");
      return true;
    }
    if (!CheckStoreShape(target, valueReg, place.type, place.structHash)) return true;
    if (place.type != CoreType::CUSTOM && place.type != CoreType::ENUM)
      valueReg = ConvertRegisterToType(valueReg, place.type);
    ResolveStoragePlace(target, true, &place);
    builder.EmitInstruction(OP_LOCAL_STORE, 0, place.reg, valueReg);
    return true;
  }
  // A swizzle stores each component through its own pointer.
  if (target.Type() == ASTNodeType::MEMBER_ACCESS) {
    const MemberAccessData &access = ast->GetMemberAccess(target);
    StoragePlace vector;
    u8 indices[4] = {};
    u32 length = 0;
    if (ResolveStoragePlace(access.object, false, &vector) && vector.arrayLength == 0 &&
        GetVectorDimension(vector.type) > 1 &&
        DecodeSwizzleByHash(access.member.nameHash, access.member.nameLength, indices, &length)) {
      if (!CheckSwizzleInRange(this, target, vector.type, indices, length)) return true;
      for (u32 i = 0; i < length; ++i) {
        for (u32 j = 0; j < i; ++j) {
          if (indices[i] == indices[j]) {
            ReportError("Error: swizzle assignment target has duplicate components\n");
            return true;
          }
        }
      }
      CoreType component = GetScalarComponentType(vector.type);
      if (!CheckStoreShape(target, valueReg, GetVectorType(component, length))) return true;
      ResolveStoragePlace(access.object, true, &vector);
      for (u32 i = 0; i < length; ++i) {
        u16 value = AllocateRegister();
        SetRegisterType(value, component);
        builder.EmitInstruction(OP_VEC_EXTRACT, value, valueReg, static_cast<u16>(i));
        u16 element = AllocateRegister();
        SetRegisterType(element, component);
        program.registerStorageInfo[element] = 0;
        builder.EmitInstruction(OP_STORAGE_INDEX, element, vector.reg, EmitConstantUint(indices[i]));
        builder.EmitInstruction(OP_LOCAL_STORE, 0, element, value);
      }
      return true;
    }
  }
  return false;
}

inline void IRLowering::LowerVariableDecl(NodeRef ref, u32 bindingNameHash,
                                          const VariableData *bindingData) {
  const VariableDeclData &varDecl = ast->GetVariableDecl(ref);
  const u32 nameHash = bindingNameHash ? bindingNameHash : varDecl.name.nameHash;

  // Parser scopes for locals have already been popped. A same-named
  // pipeline constant can still be in the table, but its storage and
  // dimensions do not describe the local declaration.
  const VariableData *varData = bindingData;
  if (!varData) {
    Symbol *sym = SymbolTable::LookupByHash(
        const_cast<SymbolTableData *>(symbols), varDecl.name.nameHash);
    if (sym && sym->kind == SymbolKind::VARIABLE) {
      const auto &data = symbols->variables[sym->index];
      if (data.constDecl.packed == ref.packed) varData = &data;
    }
  }
  bool isShared = (varDecl.storageClass == StorageClass::Shared) ||
                  (varData && varData->storageClass == StorageClass::Shared);
  bool isArray = varData && IsArray(varData->typeInfo);
  u32 arrayLength = isArray ? varData->typeInfo.arrayLength : 0;
  if (!isArray && varDecl.arrayDimensions > 0) {
    isArray = true;
    arrayLength = varDecl.arrayLength;
  }

  // Allocate register for the variable
  u16 varReg = AllocateRegister();

  // The initializer sees the enclosing scope, just as it does in the
  // parser and AST reference index. Publish the binding only after its
  // initializer has been lowered, including every element of a brace list.
  auto declare = [&]() -> LocalBinding & {
    auto &local = BindVariable(nameHash, varReg);
    local.isConst = varDecl.isConst;
    local.structHash = program.registerStructTypes[varReg];
    return local;
  };

  // Track type from the declaration first to avoid symbol-table collisions
  // for locals.
  u32 customTypeHash = 0;
  CoreType coreType =
      ResolveCoreTypeFromHash(varDecl.type.nameHash, &customTypeHash);
  // Local pointer types retain the written `^` suffix in the AST. Resolve
  // them before falling back to symbols, which only carry the base type.
  if (!isArray && !isShared && coreType == CoreType::INVALID) {
    u32 typeHash = SymbolTable::ResolveTypeAliasHashInScope(
        symbols, varDecl.type.nameHash, AliasOwnerKind(), AliasOwnerModuleIndex());
    std::string typeName = ReverseLookup::GetString(typeHash);
    if (typeName.ends_with('^')) {
      typeName.pop_back();
      if (typeName.ends_with('^')) {
        ReportErrorAt(ref, "Error: pointer-to-pointer variables are not supported\n");
        return;
      }
      const auto expected = MakeOverloadMaskFromResolvedTypeHash(ReverseLookup::Intern(typeName)) |
                            OVERLOAD_POINTER_MASK;
      program.registerNameHashes[varReg] = nameHash;
      variableDepth[varReg] = controlDepth;
      SetRegisterType(varReg, CoreType::CUSTOM);
      if (varDecl.initializer.IsNull()) {
        declare();
        unboundPointers.Push(pool, {varReg, expected});
        return;
      }
      const u16 init = LowerExpression(varDecl.initializer);
      declare();
      BindLocalPointer(ref, expected, varReg, init, true);
      return;
    }
  }
  if ((coreType == CoreType::INVALID || coreType == CoreType::VOID) &&
      varData && varData->typeInfo.coreType != CoreType::INVALID) {
    coreType = varData->typeInfo.coreType;
    customTypeHash = varData->typeInfo.customTypeHash;
  }
  if ((coreType == CoreType::INVALID || coreType == CoreType::VOID) &&
      varDecl.arrayElementTypeHash != 0) {
    coreType = ResolveCoreTypeFromHash(varDecl.arrayElementTypeHash,
                                       &customTypeHash);
  }

  if (isShared) {
    if (currentStage != ShaderStage::Compute) {
      ReportError(
          "Error: shared variables are only allowed in compute shaders\n");
    }
    if (!isArray) {
      ReportError("Error: shared variables must be declared as arrays\n");
    }

    SetRegisterType(varReg, coreType);

    if (program.sharedVarCount >= program.sharedVarCapacity) {
      u32 newCapacity = program.sharedVarCapacity * 2;
      u32 *newNameHashes =
          (u32 *)pool->Allocate(newCapacity * sizeof(u32), 64);
      u16 *newTypes = (u16 *)pool->Allocate(newCapacity * sizeof(u16), 64);
      u32 *newArraySizes =
          (u32 *)pool->Allocate(newCapacity * sizeof(u32), 64);
      u16 *newRegisters =
          (u16 *)pool->Allocate(newCapacity * sizeof(u16), 64);
      memcpy(newNameHashes, program.sharedNameHashes,
             program.sharedVarCapacity * sizeof(u32));
      memcpy(newTypes, program.sharedTypes,
             program.sharedVarCapacity * sizeof(u16));
      memcpy(newArraySizes, program.sharedArraySizes,
             program.sharedVarCapacity * sizeof(u32));
      memcpy(newRegisters, program.sharedRegisters,
             program.sharedVarCapacity * sizeof(u16));
      program.sharedNameHashes = newNameHashes;
      program.sharedTypes = newTypes;
      program.sharedArraySizes = newArraySizes;
      program.sharedRegisters = newRegisters;
      program.sharedVarCapacity = newCapacity;
    }

    u32 sharedIndex = program.sharedVarCount++;
    program.sharedNameHashes[sharedIndex] = nameHash;
    program.sharedTypes[sharedIndex] = static_cast<u16>(coreType);
    program.sharedArraySizes[sharedIndex] = isArray ? arrayLength : 0;
    program.sharedRegisters[sharedIndex] = varReg;
    if (varDecl.arraySizes.count > 1)
      localArrayDimensions[varReg] = varDecl.arraySizes;

    program.registerStorageInfo[varReg] =
        (sharedIndex << IR::IRProgram::STORAGE_BINDING_SHIFT) |
        IR::IRProgram::STORAGE_IS_PTR | IR::IRProgram::STORAGE_IS_SHARED;
    declare();
    return;
  }

  // This register remains the assignment target throughout lowering, so later
  // stores and component updates retain the declaration's local identity.
  // Arrays have their own declaration table; shared variables are handled above.
  if (!isArray) {
    program.registerNameHashes[varReg] = nameHash;
    variableDepth[varReg] = controlDepth;
  }

  // Check if this is a struct or enum sum type
  if (coreType == CoreType::CUSTOM || coreType == CoreType::INVALID) {
    u32 lookupHash =
        (customTypeHash != 0) ? customTypeHash : varDecl.type.nameHash;
    u32 structTypeHash = LookupOrRegisterStructType(lookupHash);
    if (structTypeHash != 0) {
      coreType = CoreType::CUSTOM;
      program.registerStructTypes[varReg] = structTypeHash;
    }
  }

  SetRegisterType(varReg, coreType);
  RecordEnumReceiver(varReg, varDecl.type.nameHash);

  CoreType arrayElementType = coreType;
  u32 arrayElementStructHash = 0;

  // Register local arrays (with or without initializer)
  if (isArray && arrayLength > 0) {
    // Get element type from the variable's array element type hash
    if (varDecl.arrayElementTypeHash != 0) {
      arrayElementType = ResolveCoreTypeFromHash(varDecl.arrayElementTypeHash,
                                                 &arrayElementStructHash);
    } else if (varData) {
      arrayElementType = varData->typeInfo.coreType;
      arrayElementStructHash = varData->typeInfo.customTypeHash;
    }
    // For struct element types, ensure we have the struct type registered
    if ((arrayElementType == CoreType::CUSTOM ||
         arrayElementType == CoreType::INVALID) &&
        arrayElementStructHash == 0 && varDecl.arrayElementTypeHash != 0) {
      arrayElementStructHash =
          LookupOrRegisterStructType(varDecl.arrayElementTypeHash);
      if (arrayElementStructHash != 0) {
        arrayElementType = CoreType::CUSTOM;
      }
    }

    RegisterLocalArray(varReg, arrayElementType, arrayElementStructHash,
                       arrayLength, nameHash);
    if (varDecl.arraySizes.count > 1) {
      localArrayDimensions[varReg] = varDecl.arraySizes;
    }
  }

  // If there's an initializer, evaluate it
  if (!varDecl.initializer.IsNull()) {
    // Check for array initializer (BLOCK node with element expressions)
    if (isArray && varDecl.initializer.Type() == ASTNodeType::BLOCK) {
      // Array with block initializer. Evaluate every element before storing
      // any, so the stores form one uninterrupted run that the backend can
      // emit as a single whole-array store.
      const BlockData &initBlock = ast->GetBlock(varDecl.initializer);
      u32 elementCount = initBlock.statements.count;
      if (elementCount > arrayLength) {
        char message[128];
        snprintf(message, sizeof(message),
                 "Error: too many elements in array initializer (expected at most %u, got %u)\n",
                 arrayLength, elementCount);
        ReportErrorAt(initBlock.statements[arrayLength], message);
        return;
      }
      std::vector<u16> elementRegs(elementCount);
      const u32 lastEffect = LastEffectfulOperand(initBlock.statements);
      for (u32 i = 0; i < elementCount; i++) {
        u16 elementReg = LowerExpression(initBlock.statements[i]);
        if (i < lastEffect) elementReg = CaptureOperand(elementReg);
        if (!CheckStoreShape(initBlock.statements[i], elementReg,
                             arrayElementType, arrayElementStructHash)) {
          return;
        }
        elementRegs[i] = ConvertRegisterToType(elementReg, arrayElementType);
      }
      for (u32 i = 0; i < elementCount; i++) {
        u16 indexReg = EmitConstantUint(i);
        builder.EmitInstruction(OP_ARRAY_STORE, varReg, indexReg, elementRegs[i]);
      }
      declare().initialized = true;
    } else {
      u16 initReg = LowerExpression(varDecl.initializer);
      auto &local = declare();
      if (!isArray && IsPointerArgument(varDecl.initializer, initReg)) {
        BindLocalPointer(ref, 0, varReg, initReg, true);
        return;
      }

      if (isArray) {
        StoreArrayValue(varDecl.initializer, varReg, initReg);
        local.initialized = true;
        return;
      }

      // Fill in missing struct metadata for untyped storage loads, but
      // never retype a numeric initializer (which might be another local).
      if (coreType == CoreType::CUSTOM && initReg < MAX_REGISTERS &&
          (GetRegisterType(initReg) == CoreType::CUSTOM ||
           GetRegisterType(initReg) == CoreType::INVALID)) {
        u32 varStructHash = local.structHash;
        if (varStructHash == 0 && program.registerStructTypes[initReg] != 0) {
          varStructHash = program.registerStructTypes[initReg];
          local.structHash = varStructHash;
          program.registerStructTypes[varReg] = varStructHash;
        }
        if (varStructHash != 0 && program.registerStructTypes[initReg] == 0) {
          program.registerStructTypes[initReg] = varStructHash;
          SetRegisterType(initReg, CoreType::CUSTOM);

          // If the initializer came from a storage buffer load, record the
          // element struct type for this binding
          u32 storageInfo = program.registerStorageInfo[initReg];
          if (storageInfo != 0) {
            u32 binding =
                (storageInfo >> IR::IRProgram::STORAGE_BINDING_SHIFT);
            if (binding < 32) {
              program.bufferElementStructTypes[binding] = varStructHash;
            }
          }
        }
      }

      // If the initializer came from a storage buffer load, record the
      // element type for this binding (needed for SPIR-V backend to declare
      // correct buffer element types)
      if (initReg < MAX_REGISTERS && coreType != CoreType::CUSTOM) {
        u32 storageInfo = program.registerStorageInfo[initReg];
        if (storageInfo != 0) {
          u32 binding = (storageInfo >> IR::IRProgram::STORAGE_BINDING_SHIFT);
          if (binding < 32 && program.bufferElementCoreTypes[binding] == 0) {
            program.bufferElementCoreTypes[binding] =
                static_cast<u8>(coreType);
          }
        }
      }

      // Vector comparisons produce component-wise bool vectors; collapsing
      // one into a scalar bool needs an explicit all()/any() reduction.
      {
        CoreType initType = GetRegisterType(initReg);
        if (coreType == CoreType::BOOL &&
            (initType == CoreType::BOOL2 || initType == CoreType::BOOL3 ||
             initType == CoreType::BOOL4)) {
          ReportError("Error: cannot assign a vector comparison result to a scalar bool; reduce it with all(...) or any(...)\n");
          return;
        }
      }

      if (!CheckStoreShape(ref, initReg, coreType,
                           coreType == CoreType::CUSTOM ? program.registerStructTypes[varReg] : 0))
        return;
      u16 storedInitReg = ConvertRegisterToType(initReg, coreType);
      builder.EmitInstruction(OP_STORE_REG, varReg, storedInitReg);
      // Propagate pointer storage info if the init expression is a pointer
      if (initReg < MAX_REGISTERS && (program.registerStorageInfo[initReg] &
                                      IR::IRProgram::STORAGE_IS_PTR)) {
        program.registerStorageInfo[varReg] =
            program.registerStorageInfo[initReg];
        ReportNonLocalPointerVariable(initReg);
        DeclarePointerVariable(varReg, initReg);
        // Also propagate the struct type hash for `TypeName^ p = ^s;` so
        // `p^.field` later resolves the struct layout.
        if (program.registerStructTypes[initReg] != 0 &&
            varReg < MAX_REGISTERS) {
          program.registerStructTypes[varReg] =
              program.registerStructTypes[initReg];
        }
      }
      local.initialized = true;
    }
    return;
  }

  auto &local = declare();
  if (!isArray && coreType == CoreType::CUSTOM) {
    // For single struct types without initializer, emit a zero/undef struct
    // value. Note: struct arrays are handled differently - they are
    // pointer-based and individual elements are stored via ARRAY_STORE.
    u32 structTypeHash = local.structHash;
    if (structTypeHash != 0) {
      u16 zeroStruct = EmitZeroStruct(structTypeHash);
      builder.EmitInstruction(OP_STORE_REG, varReg, zeroStruct);
      local.initialized = true;
    }
  } else if (!isArray &&
             (coreType == CoreType::FLOAT2 || coreType == CoreType::FLOAT3 ||
              coreType == CoreType::FLOAT4)) {
    // For vector types without initializer, emit a zero vector construct
    // This ensures the variable has a defined value for OpCompositeInsert to
    // use
    u16 zero = builder.EmitConstant(0.0f);
    u32 componentCount = (coreType == CoreType::FLOAT2)   ? 2
                         : (coreType == CoreType::FLOAT3) ? 3
                                                          : 4;
    builder.EmitInstruction(OP_VEC_CONSTRUCT, varReg, zero, zero, zero, zero);
    program.metadata[program.instructionCount - 1] = componentCount;
    local.initialized = true;
  }
}

inline u16 IRLowering::LowerModuleArrayConstant(const VariableData &data,
                                                u32 bindingNameHash) {
  if (const auto *binding = FindBinding(bindingNameHash)) return binding->reg;
  if (!data.constDecl.IsValid()) {
    ReportError("Error: module array constant has no declaration\n");
    return 0;
  }
  LowerVariableDecl(data.constDecl, bindingNameHash, &data);
  if (const auto *binding = FindBinding(bindingNameHash)) return binding->reg;
  return IR::UnusedOperand;
}

// A read-modify-write must load and store through the same coordinates.
// A cached variable register alone is insufficient because the RHS or a
// later subscript can change that variable before the store.
inline void IRLowering::CaptureTargetIndices(NodeRef target) {
  std::vector<NodeRef> indices;
  while (target.Type() == ASTNodeType::ARRAY_ACCESS ||
         target.Type() == ASTNodeType::MEMBER_ACCESS) {
    if (target.Type() == ASTNodeType::MEMBER_ACCESS) {
      target = ast->GetMemberAccess(target).object;
    } else {
      const auto &access = ast->GetArrayAccess(target);
      indices.push_back(access.index);
      target = access.array;
    }
  }
  for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
    u16 reg = LowerIndexExpression(*it);
    if (IR::IsRegister(reg) && program.registerNameHashes[reg] != 0)
      reg = CopyArgumentValue(reg);
    // Also cache branch-based expressions such as a ternary with i++.
    nodeRegisters.Set(it->packed, reg);
  }
}

inline void IRLowering::LowerAssignment(NodeRef ref) {
  const AssignmentData &assign = ast->GetAssignment(ref);
  if (assign.isCompound && assign.value.Type() == ASTNodeType::BINARY_OP) {
    // Resolve a compound assignment's lvalue exactly once. AST cloning may
    // give the desugared binary operand a different node from the target.
    const auto errorsBefore = diagnostics.size();
    CaptureTargetIndices(assign.target);
    u16 oldValue = LowerExpression(assign.target);
    if (diagnostics.size() != errorsBefore || oldValue == IR::UnusedOperand ||
        GetRegisterType(oldValue) == CoreType::INVALID) return;
    nodeRegisters.Set(ast->GetBinaryOp(assign.value).left.packed, oldValue);
  }
  const auto errorsBefore = diagnostics.size();
  u16 valueReg = LowerExpression(assign.value);
  if (diagnostics.size() != errorsBefore) return;
  StoreLValue(assign.target, valueReg, assign.interpolation, assign.sampling);
}

inline void IRLowering::StoreLValue(NodeRef target, u16 valueReg,
                                  InterpolationMode interpolation,
                                  InterpolationSampling sampling) {
  // Array element and nested field writes must honor the root declaration's
  // const flag. The direct identifier path below only covers whole values.
  NodeRef root = target;
  bool indexed = false;
  while (root.Type() == ASTNodeType::ARRAY_ACCESS ||
         root.Type() == ASTNodeType::MEMBER_ACCESS) {
    if (root.Type() == ASTNodeType::ARRAY_ACCESS) {
      indexed = true;
      root = ast->GetArrayAccess(root).array;
    } else {
      const MemberAccessData &member = ast->GetMemberAccess(root);
      if (member.isModuleQualified) break;
      root = member.object;
    }
  }
  if (currentStage == ShaderStage::Compute &&
      root.Type() == ASTNodeType::IDENTIFIER &&
      ast->GetIdentifier(root).identifierKind == SpecialIdentifier::OUTPUT) {
    ReportErrorAt(target, "Error: output.* is not available in compute shaders; write to a resource instead\n");
    return;
  }
  if (indexed) {
    u32 rootHash = 0;
    if (root.Type() == ASTNodeType::IDENTIFIER) {
      u32 boundHash = ast->identifierConstBindingHashes[root.Index()];
      rootHash = boundHash ? boundHash : ast->GetIdentifier(root).name.nameHash;
    } else if (root.Type() == ASTNodeType::MEMBER_ACCESS &&
             ast->GetMemberAccess(root).isModuleQualified)
      rootHash = ast->GetMemberAccess(root).qualifiedNameHash;
    if (rootHash != 0) {
      const auto *binding = FindBinding(rootHash);
      bool immutable = binding && binding->isConst;
      if (!binding && ReceiverFieldOffset(rootHash) == INVALID_INDEX) {
        Symbol *sym = SymbolTable::LookupByHash(
            const_cast<SymbolTableData *>(symbols), rootHash);
        immutable = immutable || (sym && sym->kind == SymbolKind::VARIABLE &&
                                  symbols->variables[sym->index].isConst);
      }
      if (immutable) {
        ReportError("Error: cannot assign to a const declaration\n");
        return;
      }
    }
  }
  if (TryStoreLocalPlace(target, valueReg)) return;
  if (TryStoreStoragePlace(target, valueReg)) return;

  if (target.Type() == ASTNodeType::IDENTIFIER) {
    const IdentifierData &ident = ast->GetIdentifier(target);
    if (currentStructMethodTypeHash != 0 &&
        currentStructMethodSelfReg != 0xFFFF &&
        !FindBinding(ident.name.nameHash)) {
      u32 fieldIndex = 0xFFFF;
      CoreType fieldType = CoreType::INVALID;
      u32 fieldTypeHash = 0;
      if (FindStructField(currentStructMethodTypeHash, ident.name.nameHash,
                          &fieldIndex, &fieldType, &fieldTypeHash)) {
        if (currentStructMethodIsConst) {
          ReportError("Error: cannot assign to receiver field inside const method\n");
          return;
        }
        if (!CheckStoreShape(target, valueReg, fieldType, fieldTypeHash)) return;
        valueReg = ConvertRegisterToType(valueReg, fieldType);
        u16 newStructReg = AllocateRegister();
        SetRegisterType(newStructReg, CoreType::CUSTOM);
        program.registerStructTypes[newStructReg] = currentStructMethodTypeHash;
        builder.EmitInstruction(OP_STRUCT_INSERT, newStructReg,
                                currentStructMethodSelfReg, (u16)fieldIndex,
                                valueReg);
        program.metadata[builder.currentInstruction - 1] =
            currentStructMethodTypeHash;
        builder.EmitInstruction(OP_STORE_REG, currentStructMethodSelfReg,
                                newStructReg);
        return;
      }
    }

    // Locals can shadow pipeline and pass constants.
    const auto *variable = FindBinding(ident.name.nameHash);
    const bool declared = variable != nullptr;
    bool targetIsConst = declared && variable->isConst;
    if (!targetIsConst && !declared) {
      Symbol *sym = SymbolTable::LookupByHash(
          const_cast<SymbolTableData *>(symbols), ident.name.nameHash);
      if (sym && ((sym->kind == SymbolKind::VARIABLE &&
                   symbols->variables[sym->index].isConst) ||
                  sym->kind == SymbolKind::EVAL_CONSTANT)) {
        targetIsConst = true;
      }
    }
    if (targetIsConst) {
      ReportError("Error: cannot assign to a const declaration\n");
      return;
    }

    if (declared && IR::LocalArrayIndex(&program, variable->reg) < program.localArrayCount) {
      StoreArrayValue(target, variable->reg, valueReg);
      localBindings.at(ident.name.nameHash).initialized = true;
      return;
    }
    u16 varReg = declared ? variable->reg : GetOrAllocateVariable(ident.name.nameHash);
    if (declared && (IsPointerValue(varReg) || IsPointerValue(valueReg) || !unboundPointers.Empty())) {
      OverloadTypeMask expected = IsPointerValue(varReg) ? ArgumentOverloadMask(NodeRef::Null(), varReg) : 0;
      for (u32 i = 0; i < unboundPointers.count; ++i) {
        if (unboundPointers[i].reg == varReg) {
          expected = unboundPointers[i].type;
          unboundPointers[i] = unboundPointers.Back();
          unboundPointers.Pop();
          break;
        }
      }
      if (expected || IsPointerValue(valueReg)) {
        BindLocalPointer(target, expected, varReg, valueReg, false);
        return;
      }
    }
    if (declared && !CheckStoreShape(target, valueReg, GetRegisterType(varReg),
                                     program.registerStructTypes[varReg]))
      return;
    valueReg = ConvertRegisterToType(valueReg, GetRegisterType(varReg));
    builder.EmitInstruction(OP_STORE_REG, varReg, valueReg);
    // Propagate pointer storage info if the value is a pointer
    if (valueReg < MAX_REGISTERS && (program.registerStorageInfo[valueReg] &
                                     IR::IRProgram::STORAGE_IS_PTR)) {
      program.registerStorageInfo[varReg] =
          program.registerStorageInfo[valueReg];
      ReportNonLocalPointerVariable(valueReg);
      AssignPointerVariable(varReg, valueReg);
    }
    localBindings.at(ident.name.nameHash).initialized = true;
  } else if (target.Type() == ASTNodeType::MEMBER_ACCESS) {
    const MemberAccessData &access = ast->GetMemberAccess(target);

    // A nested lvalue updates its immediate aggregate, then writes that
    // aggregate back through its parent. Keep resource/output handling below.
    NodeRef root = access.object;
    while (root.Type() == ASTNodeType::MEMBER_ACCESS ||
           root.Type() == ASTNodeType::ARRAY_ACCESS ||
           root.Type() == ASTNodeType::UNARY_OP) {
      if (root.Type() == ASTNodeType::MEMBER_ACCESS)
        root = ast->GetMemberAccess(root).object;
      else if (root.Type() == ASTNodeType::ARRAY_ACCESS)
        root = ast->GetArrayAccess(root).array;
      else
        root = ast->GetUnaryOp(root).operand;
    }
    bool localRoot = root.Type() == ASTNodeType::IDENTIFIER &&
        (ast->GetIdentifier(root).identifierKind == SpecialIdentifier::NONE ||
         ast->GetIdentifier(root).identifierKind == SpecialIdentifier::SELF);
    if (localRoot && access.object.Type() != ASTNodeType::IDENTIFIER) {
      u16 objectReg = LowerExpression(access.object);
      CoreType objectType = GetRegisterType(objectReg);
      u32 structHash = objectReg < MAX_REGISTERS
                           ? program.registerStructTypes[objectReg] : 0;
      u32 fieldIndex = 0;
      CoreType fieldType = CoreType::INVALID;
      u32 fieldTypeHash = 0;
      if (structHash && FindStructField(structHash, access.member.nameHash,
                                       &fieldIndex, &fieldType, &fieldTypeHash)) {
        u16 updated = AllocateRegister();
        SetRegisterType(updated, objectType);
        program.registerStructTypes[updated] = structHash;
        // For boxes[i].values, preserve the other fields of boxes[i] and
        // write the complete updated struct back through its parent lvalue.
        LocalPlace base{updated, false, objectType, structHash};
        LocalPlace field;
        if (ResolveLocalField(base, access.member.nameHash, false, &field) &&
            field.arrayLength != 0) {
          builder.EmitInstruction(OP_STORE_REG, updated, objectReg);
          if (ResolveLocalField(base, access.member.nameHash, true, &field)) {
            StoreArrayValue(target, updated, valueReg, &field);
            if (!hadError) StoreLValue(access.object, updated, interpolation, sampling);
          }
          return;
        }
        if (!CheckStoreShape(target, valueReg, fieldType, fieldTypeHash)) return;
        valueReg = ConvertRegisterToType(valueReg, fieldType);
        builder.EmitInstruction(OP_STRUCT_INSERT, updated, objectReg,
                                static_cast<u16>(fieldIndex), valueReg);
        program.metadata[builder.currentInstruction - 1] = structHash;
        StoreLValue(access.object, updated, interpolation, sampling);
        return;
      }
      if ((mask(objectType) & (TypeMasks::FLOAT_VECTORS |
                               TypeMasks::INT_VECTORS |
                               TypeMasks::UINT_VECTORS |
                               TypeMasks::BOOL_VECTORS)) != 0) {
        u8 indices[4] = {};
        u32 length = 0;
        if (DecodeSwizzleByHash(access.member.nameHash, access.member.nameLength,
                                indices, &length)) {
          if (!CheckSwizzleInRange(this, target, objectType, indices, length))
              return;
          CoreType component = GetScalarComponentType(objectType);
          CoreType swizzleType = GetVectorType(component, length);
          if (!CheckStoreShape(target, valueReg, swizzleType)) return;
          valueReg = ConvertRegisterToType(valueReg, swizzleType);
          for (u32 j = 0; j < length; ++j) {
            for (u32 k = 0; k < j; ++k) {
              if (indices[j] == indices[k]) {
                ReportError("Error: swizzle assignment target has duplicate components\n");
                return;
              }
            }
          }
          u16 updated = objectReg;
          for (u32 j = 0; j < length; ++j) {
            u16 component = valueReg;
            if (length > 1) {
              component = AllocateRegister();
              SetRegisterType(component, (mask(objectType) & TypeMasks::FLOAT_VECTORS) ? CoreType::FLOAT :
                  (mask(objectType) & TypeMasks::UINT_VECTORS) ? CoreType::UINT :
                  (mask(objectType) & TypeMasks::BOOL_VECTORS) ? CoreType::BOOL : CoreType::INT);
              builder.EmitInstruction(OP_VEC_EXTRACT, component, valueReg,
                                      static_cast<u16>(j));
            }
            u16 next = AllocateRegister();
            SetRegisterType(next, objectType);
            builder.EmitInstruction(OP_VEC_INSERT, next, updated, indices[j], component);
            updated = next;
          }
          StoreLValue(access.object, updated, interpolation, sampling);
          return;
        }
      }
    }

    if (access.object.Type() == ASTNodeType::MEMBER_ACCESS) {
      const MemberAccessData &baseAccess =
          ast->GetMemberAccess(access.object);
      if (baseAccess.object.Type() == ASTNodeType::IDENTIFIER) {
        const IdentifierData &baseObj = ast->GetIdentifier(baseAccess.object);
        if (baseObj.identifierKind == SpecialIdentifier::INPUT) {
          ReportError("Error: cannot assign to input.* - stage inputs are read-only\n");
          return;
        }
        if (baseObj.identifierKind == SpecialIdentifier::ATTRIBUTES) {
          ReportError("Error: cannot assign to attributes.* - vertex attributes are read-only\n");
          return;
        }
        if (baseObj.identifierKind == SpecialIdentifier::OUTPUT) {
          u32 outputNameHash = baseAccess.member.nameHash;
          CoreType outputType = PartialOutputType(outputNameHash);

          const char *nameStr = nullptr;
          char nameBuf[32] = {0};
          std::string resolvedName = baseAccess.member.ToString();
          if (resolvedName.empty() && sourceBase &&
              !baseAccess.member.isHashOnly()) {
            resolvedName = baseAccess.member.ToString(sourceBase);
          }
          if (!resolvedName.empty()) {
            size_t len = resolvedName.length() < 31 ? resolvedName.length() : 31;
            memcpy(nameBuf, resolvedName.data(), len);
            nameBuf[len] = '\0';
            nameStr = nameBuf;
          }
          u32 slot = ResolveOutputSlotForStore(
              outputNameHash, outputType, nameStr, interpolation, sampling, target);
          if (slot == INVALID_INDEX) return;

          u16 outputReg = AllocateRegister();
          SetRegisterType(outputReg, outputType);
          readOutputMask |= 1u << slot;
          builder.EmitInstruction(OP_LOAD_OUTPUT, outputReg, slot);
          program.metadata[builder.currentInstruction - 1] = outputNameHash;

          u32 memberHash = access.member.nameHash;
          u16 componentIndex = 0xFFFF;
          if (memberHash == Utils::HashStr("x") ||
              memberHash == Utils::HashStr("r"))
            componentIndex = 0;
          else if (memberHash == Utils::HashStr("y") ||
                   memberHash == Utils::HashStr("g"))
            componentIndex = 1;
          else if (memberHash == Utils::HashStr("z") ||
                   memberHash == Utils::HashStr("b"))
            componentIndex = 2;
          else if (memberHash == Utils::HashStr("w") ||
                   memberHash == Utils::HashStr("a"))
            componentIndex = 3;

          if (componentIndex != 0xFFFF) {
            u8 index = static_cast<u8>(componentIndex);
            if (!CheckSwizzleInRange(this, target, outputType, &index, 1))
                return;
            CoreType component = GetScalarComponentType(outputType);
            if (!CheckStoreShape(target, valueReg, component)) return;
            valueReg = ConvertRegisterToType(valueReg, component);
            u32 numComponents = GetVectorDimension(outputType);
            if (numComponents < 2) {
              builder.EmitInstruction(OP_STORE_OUTPUT, valueReg, slot);
              program.metadata[builder.currentInstruction - 1] =
                  outputNameHash;
              return;
            }

            u16 newVecReg = AllocateRegister();
            SetRegisterType(newVecReg, outputType);
            builder.EmitInstruction(OP_VEC_INSERT, newVecReg, outputReg,
                                    componentIndex, valueReg);
            builder.EmitInstruction(OP_STORE_OUTPUT, newVecReg, slot);
            program.metadata[builder.currentInstruction - 1] = outputNameHash;
            return;
          }

          u8 swizzleIndices[4] = {0, 0, 0, 0};
          u32 swizzleLen = 0;
          if (DecodeSwizzleByHash(memberHash, access.member.nameLength,
                                  swizzleIndices, &swizzleLen)) {
            if (!CheckSwizzleInRange(this, target, outputType, swizzleIndices, swizzleLen))
                return;
            CoreType component = GetScalarComponentType(outputType);
            if (!CheckStoreShape(target, valueReg,
                                 GetVectorType(component, swizzleLen)))
              return;
            // A repeated component in a swizzle store would silently drop
            // one of the writes.
            for (u32 i = 0; i < swizzleLen; i++) {
              for (u32 j = i + 1; j < swizzleLen; j++) {
                if (swizzleIndices[i] == swizzleIndices[j]) {
                  ReportError("Error: swizzle assignment target has duplicate components\n");
                  return;
                }
              }
            }

            u32 numComponents = GetVectorDimension(outputType);
            if (numComponents < 2) {
              builder.EmitInstruction(OP_STORE_OUTPUT, valueReg, slot);
              program.metadata[builder.currentInstruction - 1] =
                  outputNameHash;
              return;
            }

            u16 newVecReg = AllocateRegister();
            SetRegisterType(newVecReg, outputType);

            u32 shuffleMask = 0;
            for (u32 j = 0; j < numComponents; j++) {
              u8 fromValue = 255;
              for (u32 k = 0; k < swizzleLen; k++) {
                if (swizzleIndices[k] == j) {
                  fromValue = static_cast<u8>(k);
                }
              }
              u8 srcIdx = (fromValue != 255)
                              ? static_cast<u8>(fromValue + numComponents)
                              : static_cast<u8>(j);
              shuffleMask |= (srcIdx & 0xF) << (j * 4);
            }

            builder.EmitInstruction(OP_VEC_SHUFFLE, newVecReg, outputReg,
                                    valueReg);
            program.metadata[builder.currentInstruction - 1] = shuffleMask;
            builder.EmitInstruction(OP_STORE_OUTPUT, newVecReg, slot);
            program.metadata[builder.currentInstruction - 1] =
                outputNameHash;
            return;
          }
        }
      }
    }

    // Check if object is 'output'
    if (access.object.Type() == ASTNodeType::IDENTIFIER) {
      const IdentifierData &obj = ast->GetIdentifier(access.object);
      if (obj.identifierKind == SpecialIdentifier::OUTPUT) {
        u32 nameHash = access.member.nameHash;
        CoreType targetType = GetBuiltinOutputType(nameHash);
        if (!CheckStoreShape(target, valueReg, targetType)) return;
        CoreType valueType = GetRegisterType(valueReg);
        if (valueType == CoreType::INVALID && hadError) return;
        if (currentStage == ShaderStage::Fragment &&
            targetType != CoreType::INVALID && valueType != targetType) {
          if (nameHash != Utils::HashStr("depth")) {
            ReportErrorAt(target, "Error: fragment output assignment type does not match outputs declaration\n");
            return;
          }
          // Depth has a fixed float type. CheckStoreShape permits numeric
          // scalar conversions, so perform the conversion before storing.
          valueReg = ConvertRegisterToType(valueReg, targetType);
          valueType = targetType;
        }
        if (targetType == CoreType::INVALID && !IsStageLocationType(valueType)) {
          ReportErrorAt(target, currentStage == ShaderStage::Vertex
              ? "Error: varyings must be numeric scalars or vectors\n"
              : "Error: fragment color outputs must be numeric scalars or vectors\n");
          return;
        }

        // Extract name string for GLES output
        const char *nameStr = nullptr;
        char nameBuf[32] = {0};
        std::string resolvedName = access.member.ToString();
        if (resolvedName.empty() && sourceBase && !access.member.isHashOnly()) {
          resolvedName = access.member.ToString(sourceBase);
        }
        if (!resolvedName.empty()) {
          size_t len = resolvedName.length() < 31 ? resolvedName.length() : 31;
          memcpy(nameBuf, resolvedName.data(), len);
          nameBuf[len] = '\0';
          nameStr = nameBuf;
        }
        u32 slot = ResolveOutputSlotForStore(nameHash, valueType, nameStr,
                                             interpolation, sampling, target);
        if (slot == INVALID_INDEX) return;

        // Emit OP_STORE_OUTPUT with slot in operand
        builder.EmitInstruction(OP_STORE_OUTPUT, valueReg, slot);
        program.metadata[builder.currentInstruction - 1] =
            nameHash; // Keep name for debugging
      } else if (obj.identifierKind == SpecialIdentifier::INPUT) {
        ReportError("Error: cannot assign to input.* - stage inputs are read-only\n");
        return;
      } else if (obj.identifierKind == SpecialIdentifier::ATTRIBUTES) {
        ReportError("Error: cannot assign to attributes.* - vertex attributes are read-only\n");
        return;
      } else if (obj.identifierKind == SpecialIdentifier::NONE ||
                 obj.identifierKind == SpecialIdentifier::SELF) {
        // Struct member assignment: s.field = value
        if (currentStructMethodIsConst &&
            obj.name.nameHash == Utils::HashStr("self")) {
          ReportError("Error: cannot assign to receiver field inside const method\n");
          return;
        }

        u16 objReg = GetOrAllocateVariable(obj.name.nameHash);

        // Look up the variable's struct type
        u32 structTypeHash = 0;
        auto &binding = localBindings.at(obj.name.nameHash);
        if (binding.structHash) {
          structTypeHash = binding.structHash;
        } else if (objReg < MAX_REGISTERS) {
          structTypeHash = program.registerStructTypes[objReg];
        }

        if (structTypeHash != 0) {
          if (!binding.initialized) {
            u16 zeroStruct = EmitZeroStruct(structTypeHash);
            builder.EmitInstruction(OP_STORE_REG, objReg, zeroStruct);
            binding.initialized = true;
          }

          // Find the field index
          u16 fieldIndex = 0xFFFF;
          auto structIt = structTypeMap.find(structTypeHash);
          if (structIt != structTypeMap.end()) {
            u32 structIdx = structIt->second;
            const IRProgram::StructTypeInfo &info =
                program.structTypes[structIdx];
            for (u16 i = 0; i < info.fieldCount; i++) {
              if (program.structFieldNameHashes[info.fieldOffset + i] ==
                  access.member.nameHash) {
                fieldIndex = i;
                break;
              }
            }
          }

          if (fieldIndex != 0xFFFF) {
            u32 fieldSlot = program.structTypes[structIt->second].fieldOffset + fieldIndex;
            CoreType fieldType = static_cast<CoreType>(program.structFieldTypes[fieldSlot]);
            if (!CheckStoreShape(target, valueReg, fieldType,
                                 program.structFieldTypeHashes[fieldSlot]))
              return;
            valueReg = ConvertRegisterToType(valueReg, fieldType);
            // Emit struct insert: dest = struct with field=value
            // We modify the struct in place by creating a new struct value
            u16 newStructReg = AllocateRegister();
            SetRegisterType(newStructReg, CoreType::CUSTOM);
            program.registerStructTypes[newStructReg] = structTypeHash;
            builder.EmitInstruction(OP_STRUCT_INSERT, newStructReg, objReg,
                                    fieldIndex, valueReg);
            // Store full struct type hash in metadata (field index is in
            // operand 1)
            program.metadata[builder.currentInstruction - 1] = structTypeHash;

            // Copy the new struct value back to the variable
            builder.EmitInstruction(OP_STORE_REG, objReg, newStructReg);

            // Update struct type for the register
            program.registerStructTypes[newStructReg] = structTypeHash;
            return;
          }
        }

        // Check for vector component assignment (pos.x = value, etc.)
        u16 componentIndex = 0xFFFF;
        u32 memberHash = access.member.nameHash;
        if (memberHash == Utils::HashStr("x") ||
            memberHash == Utils::HashStr("r"))
          componentIndex = 0;
        else if (memberHash == Utils::HashStr("y") ||
                 memberHash == Utils::HashStr("g"))
          componentIndex = 1;
        else if (memberHash == Utils::HashStr("z") ||
                 memberHash == Utils::HashStr("b"))
          componentIndex = 2;
        else if (memberHash == Utils::HashStr("w") ||
                 memberHash == Utils::HashStr("a"))
          componentIndex = 3;

        if (componentIndex != 0xFFFF) {
          // Vector component assignment: vec.x = value
          // We need to insert the component into the vector and store back
          CoreType varType = GetRegisterType(objReg);
          u8 index = static_cast<u8>(componentIndex);
          if (!CheckSwizzleInRange(this, target, varType, &index, 1))
              return;
          CoreType component = GetScalarComponentType(varType);
          if (!CheckStoreShape(target, valueReg, component)) return;
          valueReg = ConvertRegisterToType(valueReg, component);

          // Create a new vector with the component inserted
          u16 newVecReg = AllocateRegister();
          SetRegisterType(newVecReg, varType);

          // OP_VEC_INSERT: dest = insert(src_vec, component_index, value)
          builder.EmitInstruction(OP_VEC_INSERT, newVecReg, objReg,
                                  componentIndex, valueReg);

          // Copy the new vector back to the variable
          builder.EmitInstruction(OP_STORE_REG, objReg, newVecReg);
          return;
        }

        // Multi-component swizzle assignment. Parse the member name
        // character-by-character into output-position -> source-index
        // mapping, then build a single OpVectorShuffle picking from
        // value for written positions and from the original otherwise.
        // Handles in-order (xy, xyz), out-of-order (wz, yx, xzy) and
        // repeated components across either xyzw or rgba sets.
        {
          u8 targetIdx[4] = {0, 0, 0, 0};
          u32 swizzleLen = 0;
          if (DecodeSwizzleByHash(access.member.nameHash,
                                  access.member.nameLength, targetIdx,
                                  &swizzleLen)) {
            // A repeated component in a swizzle store (v.xx = ...) would
            // silently drop one of the writes.
            for (u32 i = 0; i < swizzleLen; i++) {
              for (u32 j = i + 1; j < swizzleLen; j++) {
                if (targetIdx[i] == targetIdx[j]) {
                  ReportError("Error: swizzle assignment target has duplicate components\n");
                  return;
                }
              }
            }

            CoreType varType = GetRegisterType(objReg);
            if (!CheckSwizzleInRange(this, target, varType, targetIdx, swizzleLen))
                return;
            CoreType component = GetScalarComponentType(varType);
            if (!CheckStoreShape(target, valueReg,
                                 GetVectorType(component, swizzleLen)))
              return;
            u32 numComponents = GetVectorDimension(varType);
            if (numComponents < 2) {
              builder.EmitInstruction(OP_STORE_REG, objReg, valueReg);
              return;
            }

            // inverse map: for each original-vec position j,
            // which value-vec component (if any) overwrites it?
            u8 fromValue[4] = {255, 255, 255, 255};
            for (u32 i = 0; i < swizzleLen; i++) {
              u8 origSlot = targetIdx[i];
              if (origSlot < numComponents) {
                fromValue[origSlot] = static_cast<u8>(i);
              }
            }

            u32 shuffleMask = 0;
            for (u32 j = 0; j < numComponents; j++) {
              if (fromValue[j] != 255) {
                shuffleMask |=
                    ((fromValue[j] + numComponents) & 0xF) << (j * 4);
              } else {
                shuffleMask |= (j & 0xF) << (j * 4);
              }
            }

            u16 newVecReg = AllocateRegister();
            SetRegisterType(newVecReg, varType);
            builder.EmitInstruction(OP_VEC_SHUFFLE, newVecReg, objReg,
                                    valueReg);
            program.metadata[builder.currentInstruction - 1] = shuffleMask;

            builder.EmitInstruction(OP_STORE_REG, objReg, newVecReg);
            return;
          }
        }

        // Fallback: unknown struct/field - just store directly
        builder.EmitInstruction(OP_STORE_REG, objReg, valueReg);
      }
    } else if (access.object.Type() == ASTNodeType::ARRAY_ACCESS) {
      // Struct array element field assignment: arr[i].field = value
      // e.g., lights[0].position = float3(10, 10, 10)
      const ArrayAccessData &arrAccess = ast->GetArrayAccess(access.object);

      // `s.field[i].member = value` where `field` is an array held by value
      // in a struct must write the updated element back into the parent
      // struct. The generic array path only updates the extracted array
      // temporary, so the assignment is otherwise lost.
      DirectStructArrayFieldAccess direct;
      if (ResolveDirectStructArrayFieldAccess(this, arrAccess.array,
                                              &direct)) {
        if (currentStructMethodIsConst &&
            direct.objectNameHash == Utils::HashStr("self")) {
          ReportError("Error: cannot assign to receiver field inside "
                      "const method\n");
          return;
        }
        auto &binding = localBindings.at(direct.objectNameHash);
        if (!binding.initialized) {
          u16 zeroStruct = EmitZeroStruct(direct.structTypeHash);
          builder.EmitInstruction(OP_STORE_REG, direct.objectReg, zeroStruct);
          binding.initialized = true;
        }

        u32 elemStructHash = direct.elemStructHash;
        u32 elemStructIdx = FindStructTypeIndex(this, elemStructHash);
        if (elemStructIdx != 0xFFFFFFFF) {
          const IRProgram::StructTypeInfo &elemInfo =
              program.structTypes[elemStructIdx];
          for (u16 memberFi = 0; memberFi < elemInfo.fieldCount; memberFi++) {
            u32 memberOffset = elemInfo.fieldOffset + memberFi;
            if (program.structFieldNameHashes[memberOffset] !=
                access.member.nameHash) {
              continue;
            }

            CoreType memberType =
                static_cast<CoreType>(program.structFieldTypes[memberOffset]);
            if (!CheckStoreShape(target, valueReg, memberType,
                                 program.structFieldTypeHashes[memberOffset]))
              return;
            valueReg = ConvertRegisterToType(valueReg, memberType);

            u16 indexReg = LowerIndexExpression(arrAccess.index);
            u32 length = program.structFieldArraySizes[direct.fieldOffset + direct.fieldIndex];
            if (!CheckConstIndexInBounds(indexReg, arrAccess.index, length)) return;
            u16 elemReg = AllocateRegister();
            SetRegisterType(elemReg, direct.elemType);
            if (elemStructHash != 0 && elemReg < MAX_REGISTERS) {
              program.registerStructTypes[elemReg] = elemStructHash;
            }
            builder.EmitInstruction(OP_STRUCT_ARRAY_EXTRACT, elemReg,
                                    direct.objectReg, direct.fieldIndex,
                                    indexReg);
            program.metadata[builder.currentInstruction - 1] =
                direct.structTypeHash;

            u16 newElemReg = AllocateRegister();
            SetRegisterType(newElemReg, direct.elemType);
            if (elemStructHash != 0 && newElemReg < MAX_REGISTERS) {
              program.registerStructTypes[newElemReg] = elemStructHash;
            }
            builder.EmitInstruction(OP_STRUCT_INSERT, newElemReg, elemReg,
                                    memberFi, valueReg);
            program.metadata[builder.currentInstruction - 1] = elemStructHash;

            u16 newStructReg = AllocateRegister();
            SetRegisterType(newStructReg, CoreType::CUSTOM);
            program.registerStructTypes[newStructReg] = direct.structTypeHash;
            builder.EmitInstruction(OP_STRUCT_ARRAY_INSERT, newStructReg,
                                    direct.objectReg, direct.fieldIndex,
                                    indexReg, newElemReg);
            program.metadata[builder.currentInstruction - 1] =
                direct.structTypeHash;
            builder.EmitInstruction(OP_STORE_REG, direct.objectReg,
                                    newStructReg);
            return;
          }
        }
      }

      u16 arrayReg, indexReg;
      if (!LowerSubscript(arrAccess, arrayReg, indexReg)) return;

      // Get the struct type for the array elements
      u32 structTypeHash = 0;
      if (arrayReg < MAX_REGISTERS) {
        structTypeHash = program.registerStructTypes[arrayReg];
      }
      // Check localArrayStructTypes if registerStructTypes doesn't have it
      if (structTypeHash == 0 && program.registerStorageInfo &&
          arrayReg < program.registerCount &&
          (program.registerStorageInfo[arrayReg] &
           IR::IRProgram::STORAGE_IS_LOCAL_ARRAY)) {
        u32 arrayIdx = (program.registerStorageInfo[arrayReg] >>
                        IR::IRProgram::STORAGE_BINDING_SHIFT);
        if (arrayIdx < program.localArrayCount &&
            program.localArrayStructTypes) {
          structTypeHash = program.localArrayStructTypes[arrayIdx];
        }
      }

      if (structTypeHash != 0) {
        // Find the field index
        u16 fieldIndex = 0xFFFF;
        auto structIt = structTypeMap.find(structTypeHash);
        if (structIt != structTypeMap.end()) {
          u32 structIdx = structIt->second;
          const IRProgram::StructTypeInfo &info =
              program.structTypes[structIdx];
          for (u16 i = 0; i < info.fieldCount; i++) {
            if (program.structFieldNameHashes[info.fieldOffset + i] ==
                access.member.nameHash) {
              fieldIndex = i;
              break;
            }
          }
        }

        if (fieldIndex != 0xFFFF) {
          // 1. Load the struct element from the array
          u16 elemReg = AllocateRegister();
          SetRegisterType(elemReg, CoreType::CUSTOM);
          program.registerStructTypes[elemReg] = structTypeHash;
          builder.EmitInstruction(OP_ARRAY_LOAD, elemReg, arrayReg, indexReg);

          // 2. Insert the new field value into the struct
          u16 newStructReg = AllocateRegister();
          SetRegisterType(newStructReg, CoreType::CUSTOM);
          program.registerStructTypes[newStructReg] = structTypeHash;
          builder.EmitInstruction(OP_STRUCT_INSERT, newStructReg, elemReg,
                                  fieldIndex, valueReg);
          program.metadata[builder.currentInstruction - 1] = structTypeHash;

          // 3. Store the modified struct back to the array
          builder.EmitInstruction(OP_ARRAY_STORE, arrayReg, indexReg,
                                  newStructReg);
          return;
        }
      }
    }
  } else if (target.Type() == ASTNodeType::ARRAY_ACCESS) {
    const ArrayAccessData &arrAccess = ast->GetArrayAccess(target);

    // Array fields are held by value inside their immediate struct. Rebuild
    // that struct and write it through the entire parent lvalue, including
    // nested fields and struct-array elements.
    if (arrAccess.array.Type() == ASTNodeType::MEMBER_ACCESS) {
      const MemberAccessData &fieldAccess = ast->GetMemberAccess(arrAccess.array);
      NodeRef root = fieldAccess.object;
      while (root.Type() == ASTNodeType::MEMBER_ACCESS || root.Type() == ASTNodeType::ARRAY_ACCESS) {
        root = root.Type() == ASTNodeType::MEMBER_ACCESS
            ? ast->GetMemberAccess(root).object : ast->GetArrayAccess(root).array;
      }
      bool localRoot = root.Type() == ASTNodeType::IDENTIFIER &&
          (ast->GetIdentifier(root).identifierKind == SpecialIdentifier::NONE ||
           ast->GetIdentifier(root).identifierKind == SpecialIdentifier::SELF);
      if (localRoot) {
        const auto &identifier = ast->GetIdentifier(root);
        if (currentStructMethodIsConst && identifier.name.nameHash == Utils::HashStr("self")) {
          ReportError("Error: cannot assign to receiver field inside const method\n");
          return;
        }
        const auto *binding = FindBinding(identifier.name.nameHash);
        if (binding && binding->structHash && !binding->initialized && !IsArrayValue(binding->reg)) {
          builder.EmitInstruction(OP_STORE_REG, binding->reg, EmitZeroStruct(binding->structHash));
          localBindings.at(identifier.name.nameHash).initialized = true;
        }
        u16 objectReg = LowerExpression(fieldAccess.object);
        u32 structHash = objectReg < MAX_REGISTERS ? program.registerStructTypes[objectReg] : 0;
        auto structure = structTypeMap.find(structHash);
        if (structHash && structure != structTypeMap.end()) {
          const auto &info = program.structTypes[structure->second];
          for (u16 field = 0; field < info.fieldCount; ++field) {
            u32 fieldOffset = info.fieldOffset + field;
            if (program.structFieldNameHashes[fieldOffset] != fieldAccess.member.nameHash) continue;
            if (!program.structFieldArraySizes || !program.structFieldArraySizes[fieldOffset]) break;
            CoreType elementType = static_cast<CoreType>(program.structFieldTypes[fieldOffset]);
            u32 typeHash = program.structFieldTypeHashes[fieldOffset];
            if (!CheckStoreShape(target, valueReg, elementType, typeHash)) return;
            valueReg = ConvertRegisterToType(valueReg, elementType);
            u16 indexReg = LowerIndexExpression(arrAccess.index);
            if (!CheckConstIndexInBounds(indexReg, arrAccess.index, program.structFieldArraySizes[fieldOffset])) return;
            u16 updated = AllocateRegister();
            SetRegisterType(updated, CoreType::CUSTOM);
            program.registerStructTypes[updated] = structHash;
            builder.EmitInstruction(OP_STRUCT_ARRAY_INSERT, updated, objectReg, field, indexReg, valueReg);
            program.metadata[builder.currentInstruction - 1] = structHash;
            StoreLValue(fieldAccess.object, updated, interpolation, sampling);
            return;
          }
        }
      }
    }

    u16 baseReg, indexReg;
    if (!LowerSubscript(arrAccess, baseReg, indexReg)) return;

    // A vector value, an array of vectors and a buffer of vectors can all
    // have the same register type. The storage of the destination decides
    // which is being updated, independently of the right-hand side.
    const u32 storage = IR::IsRegister(baseReg) ? program.registerStorageInfo[baseReg] : 0;
    if (!(storage & IRProgram::STORAGE_IS_PTR) && !IsArrayValue(baseReg)) {
      CoreType baseType = GetRegisterType(baseReg);
      if (mask(baseType) & (TypeMasks::FLOAT_VECTORS | TypeMasks::INT_VECTORS |
                            TypeMasks::UINT_VECTORS | TypeMasks::BOOL_VECTORS)) {
        CoreType component = GetScalarComponentType(baseType);
        if (!CheckConstComponentIndex(indexReg, arrAccess.index, baseType) ||
            !CheckStoreShape(target, valueReg, component)) return;
        valueReg = ConvertRegisterToType(valueReg, component);
        u16 newVecReg = AllocateRegister();
        SetRegisterType(newVecReg, baseType);
        builder.EmitInstruction(OP_VEC_INSERT_DYNAMIC, newVecReg, baseReg,
                                valueReg, indexReg);
        StoreLValue(arrAccess.array, newVecReg, interpolation, sampling);
        return;
      }

      if (mask(baseType) & TypeMasks::MATRIX_TYPES) {
        u32 count = baseType == CoreType::MAT4 ? 4 : baseType == CoreType::MAT3 ? 3 : 2;
        CoreType expectedCol = GetVectorType(CoreType::FLOAT, count);
        if (!CheckConstComponentIndex(indexReg, arrAccess.index, baseType) ||
            !CheckStoreShape(target, valueReg, expectedCol)) return;
        u16 columns[4] = {};
        for (u32 c = 0; c < count; ++c) {
          u16 index = EmitConstantInt(static_cast<int>(c));
          u16 old = AllocateRegister();
          SetRegisterType(old, expectedCol);
          builder.EmitInstruction(OP_ARRAY_LOAD, old, baseReg, index);
          u16 selected = AllocateRegister();
          SetRegisterType(selected, CoreType::BOOL);
          builder.EmitInstruction(OP_IEQ, selected, indexReg,
                                  ConvertRegisterToType(index, GetRegisterType(indexReg)));
          columns[c] = AllocateRegister();
          SetRegisterType(columns[c], expectedCol);
          builder.EmitInstruction(OP_SELECT, columns[c], old, valueReg, selected);
        }
        u16 updated = AllocateRegister();
        SetRegisterType(updated, baseType);
        builder.EmitInstruction(OP_MAT_CONSTRUCT, updated, columns[0], columns[1], columns[2], columns[3]);
        program.metadata[builder.currentInstruction - 1] = count;
        StoreLValue(arrAccess.array, updated, interpolation, sampling);
        return;
      }
    }
    const u32 binding = storage >> IRProgram::STORAGE_BINDING_SHIFT;
    CoreType elementType = CoreType::INVALID;
    u32 elementStructHash = 0;
    if ((storage & IRProgram::STORAGE_IS_LOCAL_ARRAY) && binding < program.localArrayCount) {
      elementType = static_cast<CoreType>(program.localArrayTypes[binding]);
      elementStructHash = program.localArrayStructTypes[binding];
    } else if ((storage & IRProgram::STORAGE_IS_SHARED) && binding < program.sharedVarCount) {
      elementType = static_cast<CoreType>(program.sharedTypes[binding]);
      elementStructHash = program.registerStructTypes[baseReg];
    } else if ((storage & IRProgram::STORAGE_IS_PTR) && binding < 32) {
      elementStructHash = program.bufferElementStructTypes[binding];
      elementType = elementStructHash ? CoreType::CUSTOM
          : static_cast<CoreType>(program.bufferElementCoreTypes[binding]);
    }
    if (elementType != CoreType::INVALID && elementType != CoreType::VOID) {
      if (!CheckStoreShape(target, valueReg, elementType, elementStructHash)) return;
      valueReg = ConvertRegisterToType(valueReg, elementType);
    }
    builder.EmitInstruction(OP_ARRAY_STORE, baseReg, indexReg, valueReg);
  } else if (target.Type() == ASTNodeType::UNARY_OP) {
    // Handle dereference as lvalue: ptr^ = value
    const UnaryOpData &unaryOp = ast->GetUnaryOp(target);
    if (unaryOp.op == UnaryOpType::DEREFERENCE) {
      // Get the pointer value
      u16 ptrReg = LowerExpression(unaryOp.operand);
      if (!IsPointerArgument(unaryOp.operand, ptrReg)) {
        ReportErrorAt(target, "Error: cannot store through a non-pointer value\n");
        return;
      }
      if (!CheckPointerWrite(target, ptrReg)) return;
      if (IsPointerValue(valueReg)) {
        ReportErrorAt(target, "Error: cannot store a pointer through another pointer\n");
        return;
      }
      CoreType pointee = static_cast<CoreType>((program.registerStorageInfo[ptrReg] >> 8) & 0xFF);
      if (!CheckStoreShape(target, valueReg, pointee, program.registerStructTypes[ptrReg])) return;
      valueReg = ConvertRegisterToType(valueReg, pointee);
      if (GetRegisterType(valueReg) != pointee) {
        ReportErrorAt(target, "Error: stored value does not match the pointer's target type\n");
        return;
      }
      // Store through the pointer
      // Format: dest=0 (no result), s0=ptr, s1=value
      builder.EmitInstruction(OP_LOCAL_STORE, 0, ptrReg, valueReg);
    }
  } else if (target.Type() == ASTNodeType::LITERAL) {
    // Assignments to consts reach lowering as literal targets because
    // compile-time constants are substituted by value before this pass.
    ReportError("Error: cannot assign to a compile-time constant\n");
  }
}

inline u16 IRLowering::LowerArrayAccess(NodeRef ref) {
  const ArrayAccessData &access = ast->GetArrayAccess(ref);
  if (const auto *textures = FindTextureArrayResource(access.array))
    return LowerTextureArrayElement(ref, *textures);

  u16 inPlace = TryLoadLocalPlace(ref);
  if (inPlace != 0xFFFF) return inPlace;

  // `s.field[i]` where `field` is an array held by value in a struct
  // register: emit a fused two-level extract instead of materializing the
  // array as a temporary (the array copy mistypes element reads and the
  // array-typed temporary breaks SPIRV-Cross MSL output).
  if (access.array.Type() == ASTNodeType::MEMBER_ACCESS) {
    DirectStructArrayFieldAccess direct;
    if (ResolveDirectStructArrayFieldAccess(this, access.array, &direct)) {
      u16 idxReg = LowerIndexExpression(access.index);
      u32 length = program.structFieldArraySizes[direct.fieldOffset + direct.fieldIndex];
      if (!CheckConstIndexInBounds(idxReg, access.index, length)) return InvalidValue();
      u16 elemReg = AllocateRegister();
      builder.EmitInstruction(OP_STRUCT_ARRAY_EXTRACT, elemReg,
                              direct.objectReg, direct.fieldIndex, idxReg);
      program.metadata[builder.currentInstruction - 1] =
          direct.structTypeHash;

      SetRegisterType(elemReg, direct.elemType);
      RecordEnumField(elemReg, direct.structTypeHash, direct.fieldIndex);
      if ((direct.elemType == CoreType::CUSTOM ||
           direct.elemType == CoreType::ENUM) &&
          direct.elemStructHash != 0 && elemReg < MAX_REGISTERS) {
        u32 canonicalHash = LookupOrRegisterStructType(direct.elemStructHash);
        program.registerStructTypes[elemReg] =
            canonicalHash != 0 ? canonicalHash : direct.elemStructHash;
      }
      return elemReg;
    }
  }

  u16 baseReg, indexReg;
  // Neither register 0 nor an invented scalar has the element's type.
  if (!LowerSubscript(access, baseReg, indexReg)) return InvalidValue();
  return EmitIndexedLoad(baseReg, indexReg, access.index);
}

// Explicit subscripts and collection loops must load exactly the same
// element type, including nominal struct and enum information.
inline u16 IRLowering::EmitIndexedLoad(u16 baseReg, u16 indexReg, NodeRef indexExpr) {
  u16 dest = AllocateRegister();

  auto structArrayIt = structArrayValueRegs.find(baseReg);
  if (structArrayIt != structArrayValueRegs.end() &&
      structArrayIt->second.parentStructReg != 0xFFFF &&
      structArrayIt->second.parentStructHash != 0) {
    const StructArrayValueInfo &info = structArrayIt->second;
    builder.EmitInstruction(OP_STRUCT_ARRAY_EXTRACT, dest,
                            info.parentStructReg, info.fieldIndex, indexReg);
    program.metadata[builder.currentInstruction - 1] = info.parentStructHash;
    SetRegisterType(dest, info.elemType);
    RecordEnumField(dest, info.parentStructHash, info.fieldIndex);
    if ((info.elemType == CoreType::CUSTOM ||
         info.elemType == CoreType::ENUM) &&
        info.elemStructHash != 0 && dest < MAX_REGISTERS) {
      u32 canonicalHash = LookupOrRegisterStructType(info.elemStructHash);
      program.registerStructTypes[dest] =
          canonicalHash != 0 ? canonicalHash : info.elemStructHash;
    }
    return dest;
  }

  // Check if the base register is a storage buffer pointer (but NOT a local
  // array)
  bool isStoragePtr = baseReg < MAX_REGISTERS &&
                      (program.registerStorageInfo[baseReg] &
                       IR::IRProgram::STORAGE_IS_PTR) &&
                      !(program.registerStorageInfo[baseReg] &
                        IR::IRProgram::STORAGE_IS_LOCAL_ARRAY);

  if (isStoragePtr) {
    // Storage buffer array indexing:
    // 1. Emit OP_STORAGE_INDEX to compute the element pointer
    // 2. Emit OP_STORAGE_LOAD to load the value

    u16 ptrReg = AllocateRegister();
    builder.EmitInstruction(OP_STORAGE_INDEX, ptrReg, baseReg, indexReg);

    // Propagate storage info for the pointer (in case of further chaining)
    u32 srcInfo = program.registerStorageInfo[baseReg];
    u32 binding = (srcInfo >> IR::IRProgram::STORAGE_BINDING_SHIFT);
    u32 sharedFlag = srcInfo & IR::IRProgram::STORAGE_IS_SHARED;
    program.registerStorageInfo[ptrReg] =
        (binding << IR::IRProgram::STORAGE_BINDING_SHIFT) |
        IR::IRProgram::STORAGE_IS_PTR | sharedFlag;
    {
      CoreType baseType = GetRegisterType(baseReg);
      if (baseType != CoreType::INVALID && baseType != CoreType::VOID) {
        SetRegisterType(ptrReg, baseType);
      }
    }

    // Now load the value from the element pointer
    builder.EmitInstruction(OP_STORAGE_LOAD, dest, ptrReg);

    // Store the binding info in dest for later struct type association
    // (without IS_PTR flag since this is a loaded value, not a pointer)
    if (dest < MAX_REGISTERS) {
      program.registerStorageInfo[dest] =
          (binding << IR::IRProgram::STORAGE_BINDING_SHIFT);
    }

    // Propagate element type from base array type
    if (baseReg < MAX_REGISTERS) {
      CoreType baseType =
          static_cast<CoreType>(program.registerTypes[baseReg]);
      SetRegisterType(dest, baseType);
      if ((baseType == CoreType::CUSTOM || baseType == CoreType::ENUM) &&
          baseReg < MAX_REGISTERS) {
        u32 srcHash = program.registerStructTypes[baseReg];
        if (srcHash != 0) {
          // Ensure the struct type is registered in structTypeMap
          u32 canonicalHash = LookupOrRegisterStructType(srcHash);
          program.registerStructTypes[dest] =
              canonicalHash != 0 ? canonicalHash : srcHash;
        }
      }
    }
  } else {
    // Regular array load
    builder.EmitInstruction(OP_ARRAY_LOAD, dest, baseReg, indexReg);

    // Compute correct element type based on base type
    if (baseReg < MAX_REGISTERS) {
      CoreType baseType =
          static_cast<CoreType>(program.registerTypes[baseReg]);
      CoreType elemType = baseType;

      // Check if this is a local array (subscripting returns element, not
      // scalar)
      bool isLocalArray = (program.registerStorageInfo[baseReg] &
                           IR::IRProgram::STORAGE_IS_LOCAL_ARRAY);

      // Struct-field array values behave like local arrays: the register's
      // CoreType is already the element type, so subscripting must not
      // demote it (float4 element -> float, mat4 element -> column).
      if (structArrayValueRegs.count(baseReg)) {
        isLocalArray = true;
      }

      if (!isLocalArray) {
        CheckConstComponentIndex(indexReg, indexExpr, baseType);
        // Matrix subscript returns a column vector
        if (baseType == CoreType::MAT2)
          elemType = CoreType::FLOAT2;
        else if (baseType == CoreType::MAT3)
          elemType = CoreType::FLOAT3;
        else if (baseType == CoreType::MAT4)
          elemType = CoreType::FLOAT4;
        // Vector subscript returns a scalar (but NOT for local arrays of
        // vectors)
        else if (baseType == CoreType::FLOAT2 ||
                 baseType == CoreType::FLOAT3 || baseType == CoreType::FLOAT4)
          elemType = CoreType::FLOAT;
        else if (baseType == CoreType::INT2 || baseType == CoreType::INT3 ||
                 baseType == CoreType::INT4)
          elemType = CoreType::INT;
        else if (baseType == CoreType::UINT2 || baseType == CoreType::UINT3 ||
                 baseType == CoreType::UINT4)
          elemType = CoreType::UINT;
        else if (baseType == CoreType::BOOL2 || baseType == CoreType::BOOL3 ||
                 baseType == CoreType::BOOL4)
          elemType = CoreType::BOOL;
      }
      // For local arrays, elemType stays as baseType (the array element type)

      SetRegisterType(dest, elemType);
      if (auto it = enumReceiverTypes.find(baseReg); it != enumReceiverTypes.end())
        enumReceiverTypes[dest] = it->second;
      if ((baseType == CoreType::CUSTOM || baseType == CoreType::ENUM) &&
          baseReg < MAX_REGISTERS) {
        u32 srcHash = program.registerStructTypes[baseReg];
        if (srcHash != 0) {
          // Ensure the struct type is registered in structTypeMap
          u32 canonicalHash = LookupOrRegisterStructType(srcHash);
          program.registerStructTypes[dest] =
              canonicalHash != 0 ? canonicalHash : srcHash;
        }
      }
    }
  }

  return dest;
}

inline u16 IRLowering::LowerStoragePointerForAtomic(NodeRef ref) {
  if (ref.Type() != ASTNodeType::ARRAY_ACCESS) {
    return LowerExpression(ref);
  }

  const ArrayAccessData &access = ast->GetArrayAccess(ref);

  u16 baseReg, indexReg;
  if (!LowerSubscript(access, baseReg, indexReg)) return 0;

  bool isStoragePtr =
      baseReg < MAX_REGISTERS &&
      (program.registerStorageInfo[baseReg] & IR::IRProgram::STORAGE_IS_PTR);

  if (!isStoragePtr && access.array.Type() == ASTNodeType::IDENTIFIER) {
    for (u32 i = 0; i < program.sharedVarCount; i++) {
      if (program.sharedRegisters[i] == baseReg) {
        program.registerStorageInfo[baseReg] =
            (i << IR::IRProgram::STORAGE_BINDING_SHIFT) |
            IR::IRProgram::STORAGE_IS_PTR | IR::IRProgram::STORAGE_IS_SHARED;
        isStoragePtr = true;
        break;
      }
    }
  }

  if (!isStoragePtr) {
    return LowerExpression(ref);
  }

  u16 ptrReg = AllocateRegister();
  builder.EmitInstruction(OP_STORAGE_INDEX, ptrReg, baseReg, indexReg);

  u32 srcInfo = program.registerStorageInfo[baseReg];
  u32 binding = (srcInfo >> IR::IRProgram::STORAGE_BINDING_SHIFT);
  u32 sharedFlag = srcInfo & IR::IRProgram::STORAGE_IS_SHARED;
  program.registerStorageInfo[ptrReg] =
      (binding << IR::IRProgram::STORAGE_BINDING_SHIFT) |
      IR::IRProgram::STORAGE_IS_PTR | sharedFlag;

  CoreType baseType = GetRegisterType(baseReg);
  if (baseType != CoreType::INVALID && baseType != CoreType::VOID) {
    SetRegisterType(ptrReg, baseType);
  }

  return ptrReg;
}

// Type aliases and module aliases occupy different scopes. Resolve the
// former on the written enum name and the latter on the module qualifier.
inline const EnumData *IRLowering::ResolveEnumQualifier(NodeRef object) const {
  if (object.Type() == ASTNodeType::IDENTIFIER) {
    u32 name = ast->GetIdentifier(object).name.nameHash;
    u32 type = SymbolTable::ResolveTypeAliasHashInScope(
        symbols, name, AliasOwnerKind(), AliasOwnerModuleIndex());
    return SymbolTable::ResolveEnumDataByHash(symbols, type, type != name);
  }
  if (object.Type() != ASTNodeType::MEMBER_ACCESS) return nullptr;
  const auto &access = ast->GetMemberAccess(object);
  if (!access.isModuleQualified || access.object.Type() != ASTNodeType::IDENTIFIER)
    return nullptr;
  auto *table = const_cast<SymbolTableData *>(symbols);
  u32 module = SymbolTable::ResolveModuleNameHashInScope(
      table, ast->GetIdentifier(access.object).name.nameHash,
      AliasOwnerKind(), AliasOwnerModuleIndex());
  return SymbolTable::ResolveModuleEnumData(symbols, module, access.member.nameHash);
}

inline u16 IRLowering::LowerMemberAccess(NodeRef ref, ExpressionUse use) {
  const MemberAccessData &access = ast->GetMemberAccess(ref);
  static const u32 HASH_LENGTH = Utils::HashStr("length");

  if (access.member.nameHash == HASH_LENGTH) {
    u32 arrayLength = ResolveStaticArrayLength(this, access.object);
    if (arrayLength > 0) {
      return EmitConstantInt(arrayLength);
    }
  }

  u16 inPlace = TryLoadLocalPlace(ref);
  if (inPlace != 0xFFFF) return inPlace;

  // Sum-type enum variant with no payload, e.g. `Curve::Linear`.
  // Payload variants with arguments lower through LowerFunctionCall.
  // Any remaining module-qualified expression must resolve here; otherwise
  // unknown `Module::member` expressions fall through as struct accesses.
  if (access.isModuleQualified) {
    if (const EnumData *enumeration = ResolveEnumQualifier(access.object)) {
      const EnumData &enumData = *enumeration;
      if (!(enumData.flags & EnumData::IS_SUM_TYPE)) {
        // The parser cannot fold references inside the enum's own methods
        // until all members have been declared and assigned values.
        for (u32 v = 0; v < enumData.variants.count; ++v) {
          const auto &variant = enumData.variants[v];
          if (variant.name.nameHash == access.member.nameHash)
            return enumData.underlyingType == CoreType::UINT
                       ? EmitConstantUint(variant.value)
                       : EmitConstantInt(static_cast<s32>(variant.value));
        }
      } else {
        for (u32 v = 0; v < enumData.variants.count; v++) {
          const EnumData::Variant &variant = enumData.variants[v];
          if (variant.name.nameHash == access.member.nameHash &&
              variant.associatedTypes.count == 0) {
            u16 dest = AllocateRegister();
            u32 enumStructHash = LookupOrRegisterStructType(enumData.name.nameHash);
            builder.EmitInstruction(OP_ENUM_CONSTRUCT, dest, IR::InvalidOperand,
                                    IR::InvalidOperand, IR::InvalidOperand,
                                    IR::InvalidOperand);
            program.metadata[builder.currentInstruction - 1] =
                (v << 16) | (0u << 8) | (enumData.name.nameHash & 0xFF);
            SetRegisterType(dest, CoreType::CUSTOM);
            if (dest < MAX_REGISTERS) {
              program.registerStructTypes[dest] = enumStructHash;
            }
            return dest;
          }
        }
      }
      std::string message = "Error: Unknown enum variant: " +
                            ReverseLookup::GetString(enumData.name.nameHash) + "::" +
                            ReverseLookup::GetString(access.member.nameHash) +
                            "\n";
      ReportError(message.c_str());
      return 0;
    }
  }

  if (access.isModuleQualified &&
      access.object.Type() == ASTNodeType::IDENTIFIER) {
    const IdentifierData &enumIdent = ast->GetIdentifier(access.object);
    u32 qualifierHash = enumIdent.name.nameHash;
    u32 visibleModule = SymbolTable::ResolveModuleIndexByHashInScope(
        const_cast<SymbolTableData *>(symbols), qualifierHash,
        AliasOwnerKind(), AliasOwnerModuleIndex());
    if (visibleModule != INVALID_INDEX) {
      Symbol *constant = SymbolTable::LookupByHash(
          const_cast<SymbolTableData *>(symbols), access.qualifiedNameHash);
      if (constant && constant->kind == SymbolKind::VARIABLE) {
        const VariableData &data = symbols->variables[constant->index];
        if (data.isConst && IsArray(data.typeInfo) && data.constDecl.IsValid())
          return LowerModuleArrayConstant(data, access.qualifiedNameHash);
      }
    }
    if (visibleModule == INVALID_INDEX) {
      std::string message = "Error: Unknown module or enum: " +
                            ReverseLookup::GetString(qualifierHash) + "\n";
      ReportError(message.c_str());
      return 0;
    }
    std::string message = "Error: Unknown module member: " +
                          ReverseLookup::GetString(qualifierHash) + "::" +
                          ReverseLookup::GetString(access.member.nameHash) +
                          "\n";
    ReportError(message.c_str());
    return 0;
  }

  // Resolve `variants.<name>` to the variant's current value as a
  // constant. Raster stages (vertex/fragment) go through
  // CloneShaderStageWithParams which substitutes variants at clone time,
  // but compute / direct stages reach IR lowering with the AST still
  // containing MemberAccess(VARIANTS, name). Without this, the default
  // MemberAccess path treats `variants` as a struct-valued register and
  // emits a bogus OpCompositeExtract on a scalar constant.
  if (access.object.Type() == ASTNodeType::IDENTIFIER &&
      !currentPipeline.IsNull()) {
    const IdentifierData &objIdent = ast->GetIdentifier(access.object);
    if (objIdent.identifierKind == SpecialIdentifier::VARIANTS) {
      const PipelineData &pipeline = ast->GetPipeline(currentPipeline);
      for (u32 i = 0; i < pipeline.variantDecls.count; i++) {
        const PipelineVariantDeclData &decl = pipeline.variantDecls[i];
        if (decl.name.nameHash == access.member.nameHash && decl.defaultResolved) {
          switch (decl.defaultValue.type) {
            case LiteralValue::FLOAT:
              return builder.EmitConstant(decl.defaultValue.floatValue);
            case LiteralValue::INT:
              return EmitConstantInt(decl.defaultValue.intValue);
            case LiteralValue::UINT:
              return EmitConstantUint(decl.defaultValue.uintValue);
            case LiteralValue::BOOL:
              return builder.EmitConstantBool(decl.defaultValue.boolValue);
            default:
              break;
          }
        }
      }
    }
  }

  // Handle chained member access (e.g., attributes.normal.y or
  // resources.lights.positions)
  if (access.object.Type() == ASTNodeType::MEMBER_ACCESS ||
      access.object.Type() == ASTNodeType::ARRAY_ACCESS) {
    // First, lower the object (e.g., attributes.normal -> float3 register)
    u16 objectReg = LowerExpression(access.object);
    if (hadError && GetRegisterType(objectReg) == CoreType::INVALID) return objectReg;

    // Check if the object register has a struct type (e.g., resources.lights
    // -> LightSourcesSoA)
    u32 structTypeHash = 0;
    if (objectReg < MAX_REGISTERS) {
      structTypeHash = program.registerStructTypes[objectReg];
    }

    if (structTypeHash != 0) {
      // This is a struct field access (e.g., lights.positions)
      u16 fieldIndex = 0xFFFF;
      CoreType fieldType = CoreType::FLOAT;
      u32 fieldOffset = 0;

      auto structIt = structTypeMap.find(structTypeHash);

      if (structIt != structTypeMap.end()) {
        u32 structIdx = structIt->second;
        const IRProgram::StructTypeInfo &info =
            program.structTypes[structIdx];
        fieldOffset = info.fieldOffset;
        for (u16 i = 0; i < info.fieldCount; i++) {
          if (program.structFieldNameHashes[info.fieldOffset + i] ==
              access.member.nameHash) {
            fieldIndex = i;
            fieldType = static_cast<CoreType>(
                program.structFieldTypes[info.fieldOffset + i]);
            break;
          }
        }
      }

      if (fieldIndex != 0xFFFF) {
        u16 dest = AllocateRegister();

        // Check if the object register is a storage buffer pointer
        bool isStoragePtr = objectReg < MAX_REGISTERS &&
                            (program.registerStorageInfo[objectReg] &
                             IR::IRProgram::STORAGE_IS_PTR);

        if (isStoragePtr) {
          // Storage buffer field access - emit OP_STORAGE_FIELD to maintain
          // pointer semantics
          builder.EmitInstruction(OP_STORAGE_FIELD, dest, objectReg,
                                  fieldIndex);
          program.metadata[builder.currentInstruction - 1] = structTypeHash;

          // Propagate storage pointer info
          u32 srcInfo = program.registerStorageInfo[objectReg];
          u32 binding = (srcInfo >> IR::IRProgram::STORAGE_BINDING_SHIFT);
          u32 sharedFlag = srcInfo & IR::IRProgram::STORAGE_IS_SHARED;
          program.registerStorageInfo[dest] =
              (binding << IR::IRProgram::STORAGE_BINDING_SHIFT) |
              IR::IRProgram::STORAGE_IS_PTR | sharedFlag;
        } else {
          // Regular struct field access - emit OP_STRUCT_EXTRACT
          builder.EmitInstruction(OP_STRUCT_EXTRACT, dest, objectReg,
                                  fieldIndex);
          program.metadata[builder.currentInstruction - 1] = structTypeHash;
          MarkIfStructArrayField(dest, objectReg, structTypeHash, fieldOffset,
                                 fieldIndex, fieldType);
        }

        SetRegisterType(dest, fieldType);
        RecordEnumField(dest, structTypeHash, fieldIndex);
        if ((fieldType == CoreType::CUSTOM || fieldType == CoreType::ENUM) &&
            program.structFieldTypeHashes) {
          u32 fieldTypeHash =
              program.structFieldTypeHashes[fieldOffset + fieldIndex];
          if (fieldTypeHash != 0 && dest < MAX_REGISTERS) {
            program.registerStructTypes[dest] = fieldTypeHash;
          }
        }
        return dest;
      }
    }

    // Then extract the component based on the member name (x/y/z/w or
    // r/g/b/a)
    u32 memberHash = access.member.nameHash;
    u16 componentIndex = 0xFFFF;

    // Check for xyzw swizzle
    if (memberHash == Utils::HashStr("x") ||
        memberHash == Utils::HashStr("r"))
      componentIndex = 0;
    else if (memberHash == Utils::HashStr("y") ||
             memberHash == Utils::HashStr("g"))
      componentIndex = 1;
    else if (memberHash == Utils::HashStr("z") ||
             memberHash == Utils::HashStr("b"))
      componentIndex = 2;
    else if (memberHash == Utils::HashStr("w") ||
             memberHash == Utils::HashStr("a"))
      componentIndex = 3;

    if (componentIndex != 0xFFFF) {
      // If objectReg is a storage pointer, load it first before swizzle
      u16 srcReg = objectReg;
      if (objectReg < MAX_REGISTERS &&
          (program.registerStorageInfo[objectReg] &
           IR::IRProgram::STORAGE_IS_PTR)) {
        srcReg = AllocateRegister();
        CoreType loadType = GetRegisterType(objectReg);
        SetRegisterType(srcReg, loadType);
        builder.EmitInstruction(OP_STORAGE_LOAD, srcReg, objectReg);
      }
      // `.x` / `.r` on an already-scalar value is a no-op (e.g. the
      // inner `.r` of `v.r.r`). Emitting OP_VEC_EXTRACT on a scalar
      // makes the SPIR-V backend synthesise OpCompositeExtract on a
      // non-composite and trips the validator. Skip when the object
      // came from an ARRAY_ACCESS — array loads of struct-array
      // fields carry an IR-level scalar CoreType but a SPIR-V
      // vector type override, so the guard would incorrectly
      // suppress a needed extract.
      CoreType srcType = GetRegisterType(srcReg);
      bool srcFromArrayAccess =
          access.object.Type() == ASTNodeType::ARRAY_ACCESS;
      if (!srcFromArrayAccess &&
          (mask(srcType) & TypeMasks::SCALAR_TYPES) && componentIndex == 0) {
        return srcReg;
      }
      u8 index = static_cast<u8>(componentIndex);
      if (!CheckSwizzleInRange(this, ref, srcType, &index, 1))
          return srcReg;
      u16 dest = AllocateRegister();
      builder.EmitInstruction(OP_VEC_EXTRACT, dest, srcReg, componentIndex);
      // Get the scalar type from the vector type
      CoreType vectorType = GetRegisterType(srcReg);
      CoreType scalarType = GetScalarComponentType(vectorType);
      SetRegisterType(dest, scalarType);
      return dest;
    }

    // Multi-component swizzle (.xyz/.rgb/.wzy/etc): parse each character
    // from the member name. Supports any 2-, 3-, or 4-character combination
    // of x/y/z/w or r/g/b/a.
    {
      u8 indices[4] = {0, 0, 0, 0};
      u32 swizzleLen = 0;
      if (DecodeSwizzleByHash(access.member.nameHash, access.member.nameLength,
                              indices, &swizzleLen)) {
        u16 srcReg = objectReg;
        if (objectReg < MAX_REGISTERS &&
            (program.registerStorageInfo[objectReg] &
             IR::IRProgram::STORAGE_IS_PTR)) {
          srcReg = AllocateRegister();
          CoreType loadType = GetRegisterType(objectReg);
          SetRegisterType(srcReg, loadType);
          builder.EmitInstruction(OP_STORAGE_LOAD, srcReg, objectReg);
        }
        if (!CheckSwizzleInRange(this, ref, GetRegisterType(srcReg), indices, swizzleLen))
            return srcReg;
        u16 dest = AllocateRegister();
        u32 shuffleMask = 0;
        for (u32 i = 0; i < swizzleLen; i++) {
          shuffleMask |= (indices[i] & 0xF) << (i * 4);
        }
        builder.EmitInstruction(OP_VEC_SHUFFLE, dest, srcReg, srcReg);
        program.metadata[builder.currentInstruction - 1] = shuffleMask;

        CoreType vectorType = GetRegisterType(srcReg);
        CoreType scalarType = GetScalarComponentType(vectorType);
        SetRegisterType(dest, GetVectorType(scalarType, swizzleLen));
        return dest;
      }
    }

    // Vector and scalar values only support swizzle member access, so a
    // member that didn't decode above is invalid: mixed xyzw/rgba sets
    // (v.xg), swizzles longer than 4 components (v.xyzxy), or unknown names.
    {
      CoreType objType = GetRegisterType(objectReg);
      if (mask(objType) &
          (TypeMasks::FLOAT_VECTORS | TypeMasks::INT_VECTORS |
           TypeMasks::UINT_VECTORS | TypeMasks::BOOL_VECTORS |
           TypeMasks::SCALAR_TYPES)) {
        ReportError("Error: invalid swizzle - swizzles use 1-4 components from a single naming set (xyzw or rgba)\n");
        return objectReg;
      }
    }

    // Not a simple component access, fall through to return object
    return objectReg;
  }

  // Handle any expression object (function call, binary/unary expression,
  // constructor, etc.) e.g., sample(tex, uv).rgb, (matrix * vec4).xyz,
  // float4(x,y,z,w).xy
  if (access.object.Type() != ASTNodeType::IDENTIFIER) {
    // Lower the expression first to get the result
    u16 objectReg = LowerExpression(access.object);

    // Struct-field access on a non-identifier expression (e.g.,
    // `makeF(1.0).v`, `(a + b).field`). Without this, falling through
    // to the swizzle-only path returns the whole object for unknown
    // member names and downstream component extracts hit an
    // out-of-bounds index on the composite.
    if (objectReg < MAX_REGISTERS) {
      u32 structTypeHash = program.registerStructTypes[objectReg];
      if (structTypeHash != 0) {
        auto structIt = structTypeMap.find(structTypeHash);
        if (structIt != structTypeMap.end()) {
          u32 structIdx = structIt->second;
          const IRProgram::StructTypeInfo &info =
              program.structTypes[structIdx];
          for (u16 i = 0; i < info.fieldCount; i++) {
            if (program.structFieldNameHashes[info.fieldOffset + i] ==
                access.member.nameHash) {
              u16 dest = AllocateRegister();
              builder.EmitInstruction(OP_STRUCT_EXTRACT, dest, objectReg, i);
              program.metadata[builder.currentInstruction - 1] =
                  structTypeHash;
              CoreType fieldType = static_cast<CoreType>(
                  program.structFieldTypes[info.fieldOffset + i]);
              MarkIfStructArrayField(dest, objectReg, structTypeHash,
                                     info.fieldOffset, i, fieldType);
              SetRegisterType(dest, fieldType);
              RecordEnumField(dest, structTypeHash, i);
              // Propagate nested-struct type info for further chaining.
              if ((fieldType == CoreType::CUSTOM ||
                   fieldType == CoreType::ENUM) &&
                  program.structFieldTypeHashes && dest < MAX_REGISTERS) {
                u32 fieldTypeHash =
                    program.structFieldTypeHashes[info.fieldOffset + i];
                if (fieldTypeHash != 0) {
                  program.registerStructTypes[dest] = fieldTypeHash;
                }
              }
              return dest;
            }
          }
        }
      }
    }

    // Then apply swizzle/member access
    u32 memberHash = access.member.nameHash;
    u16 componentIndex = 0xFFFF;

    // Check for single component swizzle (x/y/z/w or r/g/b/a)
    if (memberHash == Utils::HashStr("x") ||
        memberHash == Utils::HashStr("r"))
      componentIndex = 0;
    else if (memberHash == Utils::HashStr("y") ||
             memberHash == Utils::HashStr("g"))
      componentIndex = 1;
    else if (memberHash == Utils::HashStr("z") ||
             memberHash == Utils::HashStr("b"))
      componentIndex = 2;
    else if (memberHash == Utils::HashStr("w") ||
             memberHash == Utils::HashStr("a"))
      componentIndex = 3;

    if (componentIndex != 0xFFFF) {
      CoreType objType = GetRegisterType(objectReg);
      if ((mask(objType) & TypeMasks::SCALAR_TYPES) && componentIndex == 0) {
        return objectReg;
      }
      u8 index = static_cast<u8>(componentIndex);
      if (!CheckSwizzleInRange(this, ref, objType, &index, 1))
          return objectReg;
      u16 dest = AllocateRegister();
      builder.EmitInstruction(OP_VEC_EXTRACT, dest, objectReg,
                              componentIndex);
      // Get the scalar type from the vector type
      CoreType vectorType = GetRegisterType(objectReg);
      CoreType scalarType = GetScalarComponentType(vectorType);
      SetRegisterType(dest, scalarType);
      return dest;
    }

    // Multi-component swizzle: any 2-4 components from xyzw or rgba, like
    // swizzles on variables. Only .xyz/.rgb/.xy/.rg used to be handled
    // here, so float2(...).xyxy kept the constructor's type.
    {
        u8 indices[4] = {0, 0, 0, 0};
        u32 swizzleLen = 0;
        if (DecodeSwizzleByHash(memberHash, access.member.nameLength, indices,
                                &swizzleLen)) {
            if (!CheckSwizzleInRange(this, ref, GetRegisterType(objectReg), indices,
                                     swizzleLen))
                return objectReg;
            u16 dest = AllocateRegister();
            u32 shuffleMask = 0;
            for (u32 i = 0; i < swizzleLen; i++) {
                shuffleMask |= (indices[i] & 0xF) << (i * 4);
            }
            builder.EmitInstruction(OP_VEC_SHUFFLE, dest, objectReg, objectReg);
            program.metadata[builder.currentInstruction - 1] = shuffleMask;
            CoreType vectorType = GetRegisterType(objectReg);
            CoreType scalarType = GetScalarComponentType(vectorType);
            SetRegisterType(dest, GetVectorType(scalarType, swizzleLen));
            return dest;
        }
    }

    // Vector and scalar values only support swizzle member access, so a
    // member that didn't decode above is invalid.
    {
        CoreType objType = GetRegisterType(objectReg);
        if (mask(objType) &
            (TypeMasks::FLOAT_VECTORS | TypeMasks::INT_VECTORS |
             TypeMasks::UINT_VECTORS | TypeMasks::BOOL_VECTORS |
             TypeMasks::SCALAR_TYPES)) {
            ReportErrorAt(ref, "Error: invalid swizzle - swizzles use 1-4 components from a single naming set (xyzw or rgba)\n");
            return objectReg;
        }
    }

    // Unknown member, return object as-is
    return objectReg;
  }

  const IdentifierData &obj = ast->GetIdentifier(access.object);

  switch (obj.identifierKind) {
  case SpecialIdentifier::ATTRIBUTES: {
    u16 dest = AllocateRegister();
    u32 attrIndex = GetAttributeIndex(access.member.nameHash);
    if (attrIndex >= 16) {
        ReportErrorAt(ref, "Error: vertex attribute index exceeds the supported limit of 16 attributes\n");
        return 0;
    }
    builder.EmitInstruction(OP_LOAD_ATTR, dest, (u16)attrIndex);

    // Check if attribute is compressed - if so, return raw uint type
    CompressionFormat compression = GetAttributeCompression(attrIndex);
    CoreType attrType = CoreType::FLOAT3; // Default for position/normal

    if (compression != CompressionFormat::NONE) {
      // Compressed attributes load raw uint data
      attrType = GetRawTypeForCompression(compression);
    } else {
      // Look up semantic type from AST pipeline attributes
      attrType = GetInputTypeFromAttribute(access.member.nameHash);
      program.attributeBounds[attrIndex] = GetAttributeBounds(access.member.nameHash);
    }
    SetRegisterType(dest, attrType);
    return dest;
  }

  case SpecialIdentifier::OUTPUT: {
    if (currentStage == ShaderStage::Compute) {
      ReportErrorAt(ref, "Error: output.* is not available in compute shaders\n");
      return InvalidValue();
    }
    u32 nameHash = access.member.nameHash;
    const u32 slot = FindOutputSlot(nameHash);
    if (slot == INVALID_INDEX && currentStage == ShaderStage::Fragment) {
      ReportErrorAt(ref, "Error: fragment output load refers to an undeclared output\n");
      return InvalidValue();
    }
    if (slot == INVALID_INDEX) {
      ReportErrorAt(ref, ("Error: output." + access.member.ToString() +
                          " is read before its first assignment in this stage\n").c_str());
      return InvalidValue();
    }
    if (stageOutputTypes[slot] == CoreType::INVALID)
      stageOutputTypes[slot] = PartialOutputType(nameHash);
    readOutputMask |= 1u << slot;
    u16 dest = AllocateRegister();
    builder.EmitInstruction(OP_LOAD_OUTPUT, dest, (u16)slot);
    program.metadata[builder.currentInstruction - 1] = nameHash;
    SetRegisterType(dest, stageOutputTypes[slot]);
    return dest;
  }

  case SpecialIdentifier::RESOURCES: {
    const ResourceData *resource = FindResource(ref);
    if (!resource) return 0;
    const ResourceData &resData = *resource;
    if (use != ExpressionUse::Collection &&
        (resData.type == ResourceBinding::StorageBuffer ||
         (resData.type == ResourceBinding::UniformBuffer && resData.arraySize))) {
      ReportErrorAt(ref, ("Error: index resources." + access.member.ToString() +
                          " to access an individual element\n").c_str());
      return InvalidValue();
    }
    // GLSL, Metal and WGSL have no empty structs to lay out in a buffer.
    if ((resData.type == ResourceBinding::StorageBuffer ||
         resData.type == ResourceBinding::UniformBuffer) &&
        !reportedEmptyStructResources.Contains(access.member.nameHash)) {
      reportedEmptyStructResources.Push(pool, access.member.nameHash);
      if (u32 empty = FindEmptyStruct(resData.structTypeHash)) {
        std::string message = "Error: resources." + access.member.ToString() +
                              " holds struct " + ReverseLookup::GetString(empty) +
                              ", which has no fields; a buffer can't hold an "
                              "empty struct, so give it a field or remove it\n";
        ReportErrorAt(ref, message.c_str());
      }
    }
    u16 dest = AllocateRegister();

    switch (resData.type) {
    case ResourceBinding::UniformBuffer:
      // Uniform buffers (declared with "uniform" keyword) contain a single
      // value They emit OP_LOAD_UNIFORM to load the value directly
      builder.EmitInstruction(OP_LOAD_UNIFORM, dest, (u16)resData.bindingIndex);
      if (resData.bindingIndex < 32 && resData.arraySize == 0)
        program.uniformBounds[resData.bindingIndex] = resData.bounds;

      // Array-typed uniforms (e.g. "weights: float4[8]") are not loaded as a
      // whole; the register becomes a pointer to the UBO so that indexing
      // goes through OP_STORAGE_INDEX/OP_STORAGE_LOAD access chains. The
      // register's CoreType (set below) is the element type.
      if (resData.arraySize > 0 && dest < MAX_REGISTERS &&
          resData.bindingIndex < 32) {
        program.registerStorageInfo[dest] =
            (resData.bindingIndex << IR::IRProgram::STORAGE_BINDING_SHIFT) |
            IR::IRProgram::STORAGE_IS_PTR |
            IR::IRProgram::STORAGE_IS_UNIFORM_ARRAY;
        program.uniformArrayLengths[resData.bindingIndex] = resData.arraySize;
        if (resData.arraySizes.count > 1) localArrayDimensions[dest] = resData.arraySizes;
        CoreType elemType = static_cast<CoreType>(resData.coreType);
        if (elemType != CoreType::VOID && elemType != CoreType::INVALID &&
            elemType != CoreType::CUSTOM) {
          program.bufferElementCoreTypes[resData.bindingIndex] =
              resData.coreType;
        }
      }
      break;

    case ResourceBinding::StorageBuffer:
      // Storage buffers (declared with "buffer" keyword) are arrays
      // They emit OP_STORAGE_PTR to enable dynamic indexing via OpAccessChain
      builder.EmitInstruction(OP_STORAGE_PTR, dest, (u16)resData.bindingIndex);
      program.metadata[builder.currentInstruction - 1] =
          resData.structTypeHash;

      // Mark this register as holding a storage buffer pointer
      if (dest < MAX_REGISTERS) {
        program.registerStorageInfo[dest] =
            (resData.bindingIndex << IR::IRProgram::STORAGE_BINDING_SHIFT) |
            IR::IRProgram::STORAGE_IS_PTR;
      }

      // Register buffer element types for SPIR-V backend
      if (resData.bindingIndex < 32) {
        if (resData.structTypeHash != 0) {
          program.bufferElementStructTypes[resData.bindingIndex] =
              resData.structTypeHash;
        } else {
          CoreType coreType = static_cast<CoreType>(resData.coreType);
          if (coreType != CoreType::VOID && coreType != CoreType::INVALID) {
            program.bufferElementCoreTypes[resData.bindingIndex] =
                resData.coreType;
          }
        }
      }
      break;

    case ResourceBinding::Texture:
        if (resData.arraySize > 0) {
          // Elements are lowered by LowerTextureArrayElement.
          std::string name = access.member.ToString();
          ReportErrorAt(ref, ("Error: texture array 'resources." + name +
                              "' must be indexed, e.g. resources." + name +
                              "[0]\n").c_str());
          return 0;
        }
        // Traditional bound texture - encode slot in register
        dest = IR::MakeResourceHandle(resData.bindingIndex);
        break;

    case ResourceBinding::StorageImage:
        if (use != ExpressionUse::ImageTarget) {
          ReportErrorAt(ref, "Error: an image2D resource must be the target of store()\n");
          return InvalidValue();
        }
        dest = IR::MakeResourceHandle(resData.bindingIndex);
        break;

    case ResourceBinding::Sampler:
      // Same encoding as a texture. Only texture calls take a sampler, and
      // they tell the two apart by the argument's type (IsSamplerArgument).
      dest = IR::MakeResourceHandle(resData.bindingIndex);
      break;

    default:
      break;
    }

    // A texture, storage image or sampler handle is an operand code, not a
    // register, so there is no register metadata to record for it.
    if (IR::IsUintConstant(dest))
      return dest;

    // Use explicit type from render config
    CoreType resourceType = static_cast<CoreType>(resData.coreType);
    SetRegisterType(dest, resourceType);

    // Store struct type hash for storage buffers with struct types
    // Also ensure the struct type is registered in the IRProgram
    if (resData.structTypeHash != 0 && dest < MAX_REGISTERS) {
      // Ensure struct type is registered so field info is available
      LookupOrRegisterStructType(resData.structTypeHash);
      program.registerStructTypes[dest] = resData.structTypeHash;
    }

    return dest;
  }

  case SpecialIdentifier::INPUT: {
    u16 dest = AllocateRegister();
    u32 memberHash = access.member.nameHash;

    // Check for built-in inputs first
    switch (memberHash) {
    case BuiltinHash::VERTEX_ID:
      if (currentStage != ShaderStage::Vertex) {
        ReportError(
            "Error: input.vertex_id is only available in vertex shaders\n");
        return 0;
      }
      builder.EmitInstruction(OP_LOAD_INPUT, dest,
                              BuiltinInputSlot::VERTEX_ID);
      SetRegisterType(dest, CoreType::UINT);
      return dest;

    case BuiltinHash::INSTANCE_ID:
      if (currentStage != ShaderStage::Vertex) {
        ReportError(
            "Error: input.instance_id is only available in vertex shaders\n");
        return 0;
      }
      builder.EmitInstruction(OP_LOAD_INPUT, dest,
                              BuiltinInputSlot::INSTANCE_ID);
      SetRegisterType(dest, CoreType::UINT);
      return dest;

    case BuiltinHash::GLOBAL_ID:
      if (currentStage != ShaderStage::Compute) {
        ReportError(
            "Error: input.global_id is only available in compute shaders\n");
        return 0;
      }
      builder.EmitInstruction(OP_LOAD_INPUT, dest,
                              BuiltinInputSlot::GLOBAL_INVOCATION_ID);
      SetRegisterType(dest, CoreType::UINT3);
      return dest;

    case BuiltinHash::LOCAL_ID:
      if (currentStage != ShaderStage::Compute) {
        ReportError(
            "Error: input.local_id is only available in compute shaders\n");
        return 0;
      }
      builder.EmitInstruction(OP_LOAD_INPUT, dest,
                              BuiltinInputSlot::LOCAL_INVOCATION_ID);
      RecordWorkgroupSize();
      SetRegisterType(dest, CoreType::UINT3);
      return dest;

    case BuiltinHash::WORKGROUP_ID:
      if (currentStage != ShaderStage::Compute) {
        ReportError("Error: input.workgroup_id is only available in "
                    "compute shaders\n");
        return 0;
      }
      builder.EmitInstruction(OP_LOAD_INPUT, dest,
                              BuiltinInputSlot::WORKGROUP_ID);
      SetRegisterType(dest, CoreType::UINT3);
      return dest;

    case BuiltinHash::NUM_WORKGROUPS:
      if (currentStage != ShaderStage::Compute) {
        ReportError("Error: input.num_workgroups is only available in "
                    "compute shaders\n");
        return 0;
      }
      builder.EmitInstruction(OP_LOAD_INPUT, dest,
                              BuiltinInputSlot::NUM_WORKGROUPS);
      SetRegisterType(dest, CoreType::UINT3);
      return dest;

    case BuiltinHash::LOCAL_INDEX:
      if (currentStage != ShaderStage::Compute) {
        ReportError("Error: input.local_index is only available in "
                    "compute shaders\n");
        return 0;
      }
      builder.EmitInstruction(OP_LOAD_INPUT, dest,
                              BuiltinInputSlot::LOCAL_INVOCATION_INDEX);
      RecordWorkgroupSize();
      SetRegisterType(dest, CoreType::UINT);
      return dest;

    case BuiltinHash::POSITION:
      // In fragment shaders, input.position refers to gl_FragCoord
      if (currentStage == ShaderStage::Fragment) {
        builder.EmitInstruction(OP_LOAD_INPUT, dest,
                                BuiltinInputSlot::FRAG_COORD);
        SetRegisterType(dest, CoreType::FLOAT4);
        return dest;
      }
      // In other stages, fall through to varying lookup
      break;

    default:
      break;
    }

    // Non-builtin input.* names a varying interpolated from the previous
    // stage; a vertex shader has no upstream stage, so reads must come from
    // attributes.* instead.
    if (currentStage == ShaderStage::Vertex) {
      std::string memberName = ReverseLookup::GetString(memberHash);
      std::string message =
          "Error: input." + memberName + " is not available in vertex shaders";
      if (!currentPipeline.IsNull()) {
        const PipelineData &pipeline = ast->GetPipeline(currentPipeline);
        for (u32 i = 0; i < pipeline.attributes.count; i++) {
          NodeRef attrRef = pipeline.attributes[i];
          if (attrRef.Type() == ASTNodeType::ATTRIBUTE_DECL &&
              ast->GetAttributeDecl(attrRef).name.nameHash == memberHash) {
            message +=
                " - use attributes." + memberName + " to read the vertex attribute";
            break;
          }
        }
      }
      message += "\n";
      ReportError(message.c_str());
      return 0;
    }

    if (currentStage == ShaderStage::Compute) {
      std::string message = "Error: input." + ReverseLookup::GetString(memberHash) +
                            " is not available in compute shaders\n";
      ReportErrorAt(ref, message.c_str());
      return InvalidValue();
    }

    // Fragment shader reading interpolated varyings from vertex output
    // input.xxx -> OP_LOAD_INPUT with slot index

    // A name the vertex stage never wrote has no slot; GetInputSlotIndex would
    // fall back to a guessed slot and type that the vertex stage doesn't declare.
    if (currentPassVaryings && currentPassVaryings->vertexStageLowered &&
        currentPassVaryings->GetSlot(memberHash) < 0) {
      std::string memberName = ReverseLookup::GetString(memberHash);
      std::string message = "Error: varying '" + memberName +
                            "' is read in the fragment stage but never written "
                            "by the vertex stage - assign output." +
                            memberName + " in the vertex stage\n";
      ReportErrorAt(ref, message.c_str());
      return 0;
    }

    // Map varying name to slot index using pass context if available
    u16 inputSlot = (u16)GetInputSlotIndex(memberHash);
    builder.EmitInstruction(OP_LOAD_INPUT, dest, inputSlot);
    if (inputSlot < 32 && currentPassVaryings) {
      u32 varyingIndex = inputSlot - OutputSlot::VARYING0;
      program.inputInterpolations[inputSlot] =
          static_cast<u8>(currentPassVaryings->GetInterpolation(varyingIndex));
      program.inputSamplings[inputSlot] =
          static_cast<u8>(currentPassVaryings->GetSampling(varyingIndex));
      // A flat varying (integers always are) is one vertex's value, so it
      // keeps the range the vertex stage gave it. So does a centroid one: it's
      // evaluated inside the primitive, a mix of its vertices' values. That
      // takes interpolation as not rounding past them. Helper lanes still run
      // outside the primitive, so derivatives of the varying (and the LOD
      // they give) can change along edges once a clamp is removed.
      if (varyingIndex < currentPassVaryings->count &&
          currentPassVaryings->bounds[varyingIndex].count != 0) {
        if (currentPassVaryings->GetInterpolation(varyingIndex) == InterpolationMode::Flat ||
            currentPassVaryings->GetSampling(varyingIndex) == InterpolationSampling::Centroid) {
          program.inputBounds[inputSlot] = &currentPassVaryings->bounds[varyingIndex];
        }
      }
    }

    // Get type from varying context if available (preferred)
    // Otherwise fall back to pipeline attribute declarations
    CoreType inputType;
    if (currentPassVaryings) {
      // inputSlot is VARYING0 + index, so subtract VARYING0 to get raw index
      u32 varyingIndex = inputSlot - OutputSlot::VARYING0;
      inputType = currentPassVaryings->GetType(varyingIndex);
    } else {
      inputType = GetInputTypeFromAttribute(memberHash);
    }
    SetRegisterType(dest, inputType);
    return dest;
  }

  case SpecialIdentifier::SELF:
  case SpecialIdentifier::NONE: {
    // Regular struct member access
    u16 objReg = LowerExpression(access.object);

    // Look up the variable's struct type
    u32 structTypeHash = 0;
    const auto *binding = FindBinding(obj.name.nameHash);
    if (binding && binding->structHash) {
      structTypeHash = binding->structHash;
    } else if (objReg < MAX_REGISTERS) {
      structTypeHash = program.registerStructTypes[objReg];
    }

    if (structTypeHash != 0) {
      // Find the field index and type
      u16 fieldIndex = 0xFFFF;
      CoreType fieldType = CoreType::FLOAT;
      u32 fieldOffset = 0;
      auto structIt = structTypeMap.find(structTypeHash);
      if (structIt != structTypeMap.end()) {
        u32 structIdx = structIt->second;
        const IRProgram::StructTypeInfo &info =
            program.structTypes[structIdx];
        fieldOffset = info.fieldOffset;
        for (u16 i = 0; i < info.fieldCount; i++) {
          if (program.structFieldNameHashes[info.fieldOffset + i] ==
              access.member.nameHash) {
            fieldIndex = i;
            fieldType = static_cast<CoreType>(
                program.structFieldTypes[info.fieldOffset + i]);
            break;
          }
        }
      }

      if (fieldIndex != 0xFFFF) {
        u16 dest = AllocateRegister();
        // Emit struct extract: dest = struct.field[fieldIndex]
        builder.EmitInstruction(OP_STRUCT_EXTRACT, dest, objReg, fieldIndex);
        // Store full struct type hash in metadata (field index is in operand
        // 1)
        program.metadata[builder.currentInstruction - 1] = structTypeHash;
        MarkIfStructArrayField(dest, objReg, structTypeHash, fieldOffset,
                               fieldIndex, fieldType);
        SetRegisterType(dest, fieldType);
        RecordEnumField(dest, structTypeHash, fieldIndex);
        if ((fieldType == CoreType::CUSTOM || fieldType == CoreType::ENUM) &&
            program.structFieldTypeHashes) {
          u32 fieldTypeHash =
              program.structFieldTypeHashes[fieldOffset + fieldIndex];
          if (fieldTypeHash != 0 && dest < MAX_REGISTERS) {
            program.registerStructTypes[dest] = fieldTypeHash;
          }
        }
        return dest;
      }
    }

    // Fallback: try vector component access (e.g., pos.x, pos.y, pos.z)
    u16 componentIndex = 0xFFFF;
    if (access.member.nameHash == Utils::HashStr("x") ||
        access.member.nameHash == Utils::HashStr("r"))
      componentIndex = 0;
    else if (access.member.nameHash == Utils::HashStr("y") ||
             access.member.nameHash == Utils::HashStr("g"))
      componentIndex = 1;
    else if (access.member.nameHash == Utils::HashStr("z") ||
             access.member.nameHash == Utils::HashStr("b"))
      componentIndex = 2;
    else if (access.member.nameHash == Utils::HashStr("w") ||
             access.member.nameHash == Utils::HashStr("a"))
      componentIndex = 3;

    if (componentIndex != 0xFFFF) {
      CoreType objType = GetRegisterType(objReg);
      if ((mask(objType) & TypeMasks::SCALAR_TYPES) && componentIndex == 0) {
        return objReg;
      }
      u8 index = static_cast<u8>(componentIndex);
      if (!CheckSwizzleInRange(this, ref, objType, &index, 1))
          return 0;
      u16 dest = AllocateRegister();
      builder.EmitInstruction(OP_VEC_EXTRACT, dest, objReg, componentIndex);
      // Get the scalar type from the vector type
      CoreType vectorType = GetRegisterType(objReg);
      CoreType scalarType = GetScalarComponentType(vectorType);
      SetRegisterType(dest, scalarType);
      return dest;
    }

    // Multi-component swizzle reads: parse each character of the member
    // name. Accepts any 2/3/4-character combination of x/y/z/w or r/g/b/a
    // (mixing the two sets is rejected).
    {
      u8 indices[4] = {0, 0, 0, 0};
      u32 swizzleLen = 0;
      if (DecodeSwizzleByHash(access.member.nameHash, access.member.nameLength,
                              indices, &swizzleLen)) {
        if (!CheckSwizzleInRange(this, ref, GetRegisterType(objReg), indices, swizzleLen))
            return 0;
        u16 dest = AllocateRegister();
        u32 shuffleMask = 0;
        for (u32 i = 0; i < swizzleLen; i++) {
          shuffleMask |= (indices[i] & 0xF) << (i * 4);
        }
        builder.EmitInstruction(OP_VEC_SHUFFLE, dest, objReg, objReg);
        program.metadata[builder.currentInstruction - 1] = shuffleMask;

        CoreType vectorType = GetRegisterType(objReg);
        CoreType scalarType = GetScalarComponentType(vectorType);
        CoreType resultType = GetVectorType(scalarType, swizzleLen);
        SetRegisterType(dest, resultType);
        return dest;
      }
    }

    // Vector and scalar values only support swizzle member access, so a
    // member that didn't decode above is invalid: mixed xyzw/rgba sets
    // (v.xg), swizzles longer than 4 components (v.xyzxy), or unknown names.
    {
      CoreType objType = GetRegisterType(objReg);
      if (mask(objType) &
          (TypeMasks::FLOAT_VECTORS | TypeMasks::INT_VECTORS |
           TypeMasks::UINT_VECTORS | TypeMasks::BOOL_VECTORS |
           TypeMasks::SCALAR_TYPES)) {
        ReportError("Error: invalid swizzle - swizzles use 1-4 components from a single naming set (xyzw or rgba)\n");
        return 0;
      }
    }

    // Unknown member access - emit placeholder
    u16 dest = AllocateRegister();
    builder.EmitInstruction(OP_LOAD_REG, dest, objReg);
    program.metadata[builder.currentInstruction - 1] = access.member.nameHash;
    // Copy type from source register
    CoreType srcType = GetRegisterType(objReg);
    SetRegisterType(dest, srcType);
    return dest;
  }

  default:
    return 0;
  }
}

inline bool IRLowering::IsBuiltinOutput(u32 nameHash) {
  if (currentStage == ShaderStage::Vertex)
    return nameHash == Utils::HashStr("position");
  return currentStage == ShaderStage::Fragment && IsAllowedFragmentOutput(nameHash);
}

inline u32 IRLowering::GetBuiltinOutputSlot(u32 nameHash) {
  if (currentStage == ShaderStage::Vertex)
    return OutputSlot::POSITION;
  if (nameHash == Utils::HashStr("depth"))
    return OutputSlot::DEPTH;
  if (const FragmentOutputDeclData *decl = FindFragmentOutput(nameHash))
    return OutputSlot::FragmentColor(decl->location);
  return OutputSlot::COLOR;
}

inline CoreType IRLowering::GetBuiltinOutputType(u32 nameHash) {
  if (currentStage == ShaderStage::Vertex && nameHash == Utils::HashStr("position"))
    return CoreType::FLOAT4;
  if (currentStage == ShaderStage::Fragment) {
    if (nameHash == Utils::HashStr("depth")) return CoreType::FLOAT;
    return GetFragmentOutputType(nameHash);
  }
  return CoreType::INVALID;
}

inline const FragmentOutputDeclData *
IRLowering::FindFragmentOutput(u32 nameHash) const {
  if (!currentPassData || !currentPassData->hasFragmentOutputs) {
    return nullptr;
  }
  for (u32 i = 0; i < currentPassData->fragmentOutputs.count; i++) {
    if (currentPassData->fragmentOutputs[i].name.nameHash == nameHash) {
      return &currentPassData->fragmentOutputs[i];
    }
  }
  return nullptr;
}

inline bool IRLowering::IsAllowedFragmentOutput(u32 nameHash) const {
  static const u32 HASH_COLOR = Utils::HashStr("color");
  static const u32 HASH_DEPTH = Utils::HashStr("depth");
  if (nameHash == HASH_DEPTH) {
    return true;
  }
  if (!currentPassData || !currentPassData->hasFragmentOutputs) {
    return nameHash == HASH_COLOR;
  }
  return FindFragmentOutput(nameHash) != nullptr;
}

inline CoreType IRLowering::GetFragmentOutputType(u32 nameHash) const {
  const FragmentOutputDeclData *decl = FindFragmentOutput(nameHash);
  if (!decl) {
    return CoreType::INVALID;
  }
  return decl->typeInfo.coreType;
}

static inline bool IsPerspectiveInterpolationType(CoreType type) {
  return type == CoreType::FLOAT || type == CoreType::FLOAT2 ||
         type == CoreType::FLOAT3 || type == CoreType::FLOAT4;
}

inline u32 IRLowering::ResolveOutputSlotForStore(
    u32 nameHash, CoreType valueType, const char *nameStr,
    InterpolationMode interpolation, InterpolationSampling sampling,
    NodeRef diagnosticNode) {
  const bool decorated = interpolation != InterpolationMode::Default ||
                         sampling != InterpolationSampling::Center;
  auto reportTypeConflict = [&](CoreType previous) {
    std::string message = "Error: conflicting types for stage output '";
    message += nameStr && *nameStr ? nameStr : "<unnamed>";
    message += "': first assigned as " + SourceTypeName(previous) +
               ", now assigned " + SourceTypeName(valueType) + "\n";
    ReportErrorAt(diagnosticNode, message.c_str());
  };
  if (currentStage == ShaderStage::Fragment && !IsBuiltinOutput(nameHash)) {
    char msg[256];
    if (nameStr && nameStr[0] != '\0') {
      snprintf(msg, sizeof(msg),
               "Error: fragment output '%s' is not declared in this pass's outputs block\n",
               nameStr);
    } else {
      snprintf(msg, sizeof(msg),
               "Error: fragment output is not declared in this pass's outputs block\n");
    }
    ReportErrorAt(diagnosticNode, msg);
    return INVALID_INDEX;
  }
  if (IsBuiltinOutput(nameHash)) {
    if (decorated) {
      ReportError("Error: interpolation decorators can only be used on vertex-to-fragment varyings\n");
    }
    const u32 slot = GetBuiltinOutputSlot(nameHash);
    const CoreType previous = stageOutputTypes[slot];
    if (previous != CoreType::INVALID && previous != valueType) {
      reportTypeConflict(previous);
      return INVALID_INDEX;
    }
    stageOutputTypes[slot] = valueType;
    return slot;
  }
  if (interpolation == InterpolationMode::NoPerspective &&
      !IsPerspectiveInterpolationType(valueType)) {
    ReportErrorAt(diagnosticNode, "Error: @noperspective can only be used on floating-point varyings\n");
  }
  // Integer varyings are always flat, so centroid sampling has nothing to move.
  if (sampling == InterpolationSampling::Centroid &&
      !IsPerspectiveInterpolationType(valueType)) {
    ReportErrorAt(diagnosticNode, "Error: @centroid can only be used on floating-point varyings\n");
  }
  // Both ends of the interface must agree, including when @flat is
  // omitted. Record the effective qualifiers before publishing the slot.
  if (mask(valueType) & (TypeMasks::INT_TYPES | TypeMasks::UINT_TYPES)) {
    interpolation = InterpolationMode::Flat;
    sampling = InterpolationSampling::Center;
  }
  if (decorated &&
      (currentStage != ShaderStage::Vertex || !currentPassVaryings)) {
    ReportError("Error: interpolation decorators can only be used on vertex-to-fragment varyings\n");
  }
  if (currentPassVaryings && currentStage == ShaderStage::Vertex) {
    bool conflict = false;
    bool typeConflict = false;
    CoreType existingType = CoreType::INVALID;
    u32 varyingCount = currentPassVaryings->count;
    u32 varyingIndex = currentPassVaryings->AddOrGetSlot(
        nameHash, valueType, nameStr, interpolation, sampling, &conflict, &typeConflict,
        &existingType);
    if (varyingIndex == INVALID_INDEX) {
      if (!currentPassVaryings->varyingLimitDiagnosed) {
        ReportErrorAt(diagnosticNode, "Error: Maximum 16 user varyings exceeded\n",
                      DiagnosticMessageId::MaxUserVaryingsExceeded);
        currentPassVaryings->varyingLimitDiagnosed = true;
      }
      return INVALID_INDEX;
    }
    if (currentPassVaryings->count > varyingCount) {
      CheckVaryingGLName(varyingIndex, diagnosticNode);
    }
    if (conflict) {
      ReportErrorAt(diagnosticNode,
                    "Error: conflicting interpolation decorators for varying\n");
    }
    if (typeConflict) {
      reportTypeConflict(existingType);
      return INVALID_INDEX;
    }
    u32 slot = OutputSlot::VARYING0 + varyingIndex;
    if (slot < 32) {
      stageOutputTypes[slot] = valueType;
      program.outputInterpolations[slot] = static_cast<u8>(
          currentPassVaryings->GetInterpolation(varyingIndex));
      program.outputSamplings[slot] = static_cast<u8>(
          currentPassVaryings->GetSampling(varyingIndex));
    }
    if (currentStage == ShaderStage::Vertex) program.varyingBoundsOut = currentPassVaryings->bounds;
    return slot;
  }
  return OutputSlot::VARYING0;
}

// A varying is emitted as v_<name> (stored truncated to 31 characters), which
// must not repeat a pipeline-level GL name or another varying's name.
inline void IRLowering::CheckVaryingGLName(u32 varyingIndex,
                                           NodeRef diagnosticNode) {
  const VaryingInfo &varying = currentPassVaryings->varyings[varyingIndex];
  // The emitted name uses the stored (possibly truncated) text; the
  // diagnostic names the varying as written.
  GLReservedName entry{};
  entry.kind = GLNameKind::VARYING;
  entry.name = GLNames::MakeName(GLNameKind::VARYING,
                                 ArenaString::MakeHashOnly(varying.name));
  entry.source = ArenaString::MakeHashOnly(varying.nameHash);
  std::string collision;
  if (currentPassVaryings->reservedGLNames) {
    if (const GLReservedName *earlier = GLNames::FindName(
            *currentPassVaryings->reservedGLNames, entry.name)) {
      collision = GLNames::DescribeCollision(entry, *earlier);
    }
  }
  for (u32 i = 0; i < currentPassVaryings->count && collision.empty(); i++) {
    const VaryingInfo &other = currentPassVaryings->varyings[i];
    if (i != varyingIndex && strcmp(other.name, varying.name) == 0) {
      collision = "GL name '" + entry.name.ToString() + "' of " +
                  GLNames::DescribeOwner(entry) +
                  " collides with another varying; varying names must "
                  "differ within their first 31 characters";
    }
  }
  if (!collision.empty()) {
    ReportErrorAt(diagnosticNode, ("Error: " + collision + "\n").c_str());
  }
}

inline u32 IRLowering::FindOutputSlot(u32 nameHash) {
  if (IsBuiltinOutput(nameHash)) {
    return GetBuiltinOutputSlot(nameHash);
  }
  if (currentPassVaryings && currentStage == ShaderStage::Vertex) {
    s32 varyingIndex = currentPassVaryings->GetSlot(nameHash);
    if (varyingIndex >= 0) {
      return OutputSlot::VARYING0 + (u32)varyingIndex;
    }
  }
  return INVALID_INDEX;
}

inline CoreType IRLowering::PartialOutputType(u32 nameHash) {
  const u32 slot = FindOutputSlot(nameHash);
  if (slot != INVALID_INDEX && stageOutputTypes[slot] != CoreType::INVALID)
    return stageOutputTypes[slot];
  const CoreType declared = GetBuiltinOutputType(nameHash);
  if (declared != CoreType::INVALID) return declared;
  // Preserve the existing type of a first write through a swizzle.
  return CoreType::FLOAT4;
}

// The @bounds of an attribute of the current pipeline, or null.
inline const DeclaredBounds *IRLowering::GetAttributeBounds(u32 nameHash) {
  if (currentPipeline.IsNull())
    return nullptr;
  const PipelineData &pipeline = ast->GetPipeline(currentPipeline);
  for (u32 i = 0; i < pipeline.attributes.count; i++) {
    NodeRef attrRef = pipeline.attributes[i];
    if (attrRef.Type() == ASTNodeType::ATTRIBUTE_DECL &&
        ast->GetAttributeDecl(attrRef).name.nameHash == nameHash) {
      return ast->GetAttributeDecl(attrRef).bounds;
    }
  }
  return nullptr;
}

inline u32 IRLowering::GetAttributeIndex(u32 nameHash) {
  // Look up attribute by name in current pipeline's attribute list
  // Returns the declaration-order index (position is always 0)
  if (currentPipeline.IsNull())
    return 0;

  const PipelineData &pipeline = ast->GetPipeline(currentPipeline);
  for (u32 i = 0; i < pipeline.attributes.count; i++) {
    NodeRef attrRef = pipeline.attributes[i];
    if (attrRef.Type() == ASTNodeType::ATTRIBUTE_DECL) {
      const AttributeDeclData &attr = ast->GetAttributeDecl(attrRef);
      if (attr.name.nameHash == nameHash) {
        return attr.attributeIndex;
      }
    }
  }
  return 0; // Fallback to position
}

inline u32 IRLowering::GetInputSlotIndex(u32 nameHash) {
  // Fragment shader input slot indices (matching vertex output locations)
  // For varyings passed from vertex to fragment shader
  //
  // IMPORTANT: Slots must match vertex output slots which use VARYING0 +
  // index so fragment inputs must also use VARYING0 + index for locations to
  // match

  // First, check the pass varying context for dynamic lookup
  // This allows any name used in output.xxx to be used in input.xxx
  if (currentPassVaryings) {
    s32 varyingIndex = currentPassVaryings->GetSlot(nameHash);
    if (varyingIndex >= 0) {
      // Return VARYING0 + index to match vertex output slot assignments
      return OutputSlot::VARYING0 + (u32)varyingIndex;
    }
    // Not found in vertex outputs - fall through to legacy mappings
  }

  // Fallback to legacy hardcoded mappings for backward compatibility
  // These also need to use VARYING0 + offset to match vertex outputs
  static const u32 NORMAL_HASH = Utils::HashStr("normal");
  static const u32 TEXCOORD_HASH = Utils::HashStr("texcoord");
  static const u32 COLOR_HASH = Utils::HashStr("color");
  static const u32 TANGENT_HASH = Utils::HashStr("tangent");
  static const u32 WORLDPOS_HASH = Utils::HashStr("worldPosition");

  // Slot indices use VARYING0 + offset to match vertex output slots
  if (nameHash == NORMAL_HASH)
    return OutputSlot::VARYING0 + 0;
  if (nameHash == TEXCOORD_HASH)
    return OutputSlot::VARYING0 + 1;
  if (nameHash == COLOR_HASH)
    return OutputSlot::VARYING0 + 2;
  if (nameHash == TANGENT_HASH)
    return OutputSlot::VARYING0 + 3;
  if (nameHash == WORLDPOS_HASH)
    return OutputSlot::VARYING0 + 4;
  return OutputSlot::VARYING0;
}

inline CoreType IRLowering::GetInputTypeFromAttribute(u32 nameHash) {
  if (currentPipeline.IsNull())
    return CoreType::FLOAT3;

  // Type name hashes for common types
  static const u32 FLOAT_HASH = Utils::HashStr("float");
  static const u32 FLOAT2_HASH = Utils::HashStr("float2");
  static const u32 FLOAT3_HASH = Utils::HashStr("float3");
  static const u32 FLOAT4_HASH = Utils::HashStr("float4");
  static const u32 INT_HASH = Utils::HashStr("int");
  static const u32 INT2_HASH = Utils::HashStr("int2");
  static const u32 INT3_HASH = Utils::HashStr("int3");
  static const u32 INT4_HASH = Utils::HashStr("int4");
  static const u32 UINT_HASH = Utils::HashStr("uint");
  static const u32 UINT2_HASH = Utils::HashStr("uint2");
  static const u32 UINT3_HASH = Utils::HashStr("uint3");
  static const u32 UINT4_HASH = Utils::HashStr("uint4");

  const PipelineData &pipeline = ast->GetPipeline(currentPipeline);
  for (u32 i = 0; i < pipeline.attributes.count; i++) {
    NodeRef attrRef = pipeline.attributes[i];
    if (attrRef.Type() == ASTNodeType::ATTRIBUTE_DECL) {
      const AttributeDeclData &attrDecl = ast->GetAttributeDecl(attrRef);
      if (attrDecl.name.nameHash == nameHash) {
        // Found the attribute, parse its type
        u32 typeHash = attrDecl.dataType.nameHash;
        if (typeHash == FLOAT_HASH)
          return CoreType::FLOAT;
        if (typeHash == FLOAT2_HASH)
          return CoreType::FLOAT2;
        if (typeHash == FLOAT3_HASH)
          return CoreType::FLOAT3;
        if (typeHash == FLOAT4_HASH)
          return CoreType::FLOAT4;
        if (typeHash == INT_HASH)
          return CoreType::INT;
        if (typeHash == INT2_HASH)
          return CoreType::INT2;
        if (typeHash == INT3_HASH)
          return CoreType::INT3;
        if (typeHash == INT4_HASH)
          return CoreType::INT4;
        if (typeHash == UINT_HASH)
          return CoreType::UINT;
        if (typeHash == UINT2_HASH)
          return CoreType::UINT2;
        if (typeHash == UINT3_HASH)
          return CoreType::UINT3;
        if (typeHash == UINT4_HASH)
          return CoreType::UINT4;
      }
    }
  }
  return CoreType::FLOAT3; // Default fallback
}

inline CompressionFormat IRLowering::GetAttributeCompression(u32 attrIndex) {
  if (currentPipeline.IsNull())
    return CompressionFormat::NONE;

  const PipelineData &pipeline = ast->GetPipeline(currentPipeline);
  for (u32 i = 0; i < pipeline.attributes.count; i++) {
    NodeRef attrRef = pipeline.attributes[i];
    if (attrRef.Type() == ASTNodeType::ATTRIBUTE_DECL) {
      const AttributeDeclData &attrDecl = ast->GetAttributeDecl(attrRef);
      if (attrDecl.attributeIndex == attrIndex) {
        // Parse compression format from the ArenaString hash
        return ParseCompressionFormat(attrDecl.compression.nameHash);
      }
    }
  }
  return CompressionFormat::NONE;
}


} // namespace BWSL::IR
