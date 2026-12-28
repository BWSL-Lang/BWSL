// Part of bwsl_spirv_backend.cpp. Include from that file only.
// Interface variables, stage inputs/outputs, builtins, shared variables, and vertex pulling declarations.
#pragma once
#include "bwsl_spirv_backend.cpp"

namespace BWSL {

static void EmitInterpolationDecoration(SPIRVBuilder& builder, u32 var_id,
                                        InterpolationMode interpolation,
                                        InterpolationSampling sampling) {
  if (sampling == InterpolationSampling::Centroid) {
    builder.EmitDecoration(var_id, spv::DecorationCentroid, nullptr, 0);
  }
  switch (interpolation) {
  case InterpolationMode::Flat:
    builder.EmitDecoration(var_id, spv::DecorationFlat, nullptr, 0);
    break;
  case InterpolationMode::NoPerspective:
    builder.EmitDecoration(var_id, spv::DecorationNoPerspective, nullptr, 0);
    break;
  case InterpolationMode::Default:
  default:
    break;
  }
}

u32 SPIRVBuilder::CreateInterfaceVariable(CoreType type,
                                          spv::StorageClass storage,
                                          u32 location, spv::BuiltIn builtin) {
  u32 type_id = GetTypeId(type);
  u32 ptr_type_id = GetPointerTypeId(type_id, storage);
  u32 var_id = AllocateId();

  // OpVariable
  u32 ops[] = {ptr_type_id, var_id, static_cast<u32>(storage)};
  EmitToSection(&globals, spv::OpVariable, ops, 3);

  // Apply decoration
  if (builtin != spv::BuiltInMax) {
    // BuiltIn decoration
    u32 builtin_val[] = {static_cast<u32>(builtin)};
    EmitDecoration(var_id, spv::DecorationBuiltIn, builtin_val, 1);
  } else {
    // Location decoration
    u32 loc[] = {location};
    EmitDecoration(var_id, spv::DecorationLocation, loc, 1);
  }

  return var_id;
}

// Names a varying "v_<source name>" when the driver supplied one, otherwise
// "varying<location>". Both stages use the same location.
void SPIRVBuilder::EmitVaryingName(u32 varId, u32 location) {
  const char *sourceName = varyingNames[location];
  if (sourceName && sourceName[0]) {
    EmitGLName(varId, GLNameKind::VARYING, ArenaString::MakeHashOnly(sourceName));
    return;
  }
  char varyingName[16];
  snprintf(varyingName, sizeof(varyingName), "varying%u", location);
  EmitName(varId, varyingName);
}

// Helper: Get fallback attribute type by index
// With user-defined attributes, only position (index 0) is known to be float3
static CoreType GetFallbackAttributeType(u8 attrIdx) {
  // Index 0 is always position (float3), everything else defaults to float4
  return (attrIdx == 0) ? CoreType::FLOAT3 : CoreType::FLOAT4;
}

// Helper: Get fallback output type by slot
static CoreType GetFallbackOutputType(u32 slot) {
  switch (slot) {
  case OutputSlot::POSITION:
    return CoreType::FLOAT4;
  case OutputSlot::COLOR:
    return CoreType::FLOAT4;
  case OutputSlot::DEPTH:
    return CoreType::FLOAT;
  default:
    return CoreType::FLOAT4; // varyings
  }
}

void SPIRVBuilder::DeclareInputOutput() {
  // ============= Vertex Shader =============
  if (stage == ShaderStage::Vertex) {
    // Declare built-in inputs (vertex_id, instance_id) if used by shader code
    // These are separate from vertex pulling which also uses vertex_id
    // internally
    if (analysis.UsesVertexId() && vertexIdVarId == 0) {
      DeclareVertexIdBuiltin();
    }
    if (analysis.UsesInstanceId() && instanceIdVarId == 0) {
      DeclareInstanceIdBuiltin();
    }

    // Check vertex pulling mode
    if (vertexPullingConfig.mode == VertexInputMode::SeparateBuffers ||
        vertexPullingConfig.mode == VertexInputMode::UnifiedWithOffsets) {
      // Use vertex pulling - attributes come from storage buffers
      // DeclareVertexIdBuiltin may have already been called above
      if (vertexIdVarId == 0) {
        DeclareVertexIdBuiltin();
      }
      DeclareVertexPullingBuffers();
    } else {
      // Traditional interleaved mode - attributes via Input variables with
      // Location
      // --- Inputs: Only declare attributes that are actually used ---
      for (u8 attrIdx = 0; attrIdx < 16; attrIdx++) {
        if (!(analysis.usedAttributeMask & (1 << attrIdx)))
          continue;

        // Get type from analysis (captured from IR), fall back to symbol table,
        // then defaults
        CoreType type = static_cast<CoreType>(analysis.attributeTypes[attrIdx]);
        if (type == CoreType::VOID || type == CoreType::INVALID) {
          // Try symbol table
          if (symbols) {
            for (u8 i = 0; i < symbols->attributes.count; i++) {
              if (symbols->attributes[i].attributeIndex == attrIdx) {
                type = symbols->attributes[i].typeInfo.coreType;
                break;
              }
            }
          }
          // Final fallback
          if (type == CoreType::VOID || type == CoreType::INVALID) {
            type = GetFallbackAttributeType(attrIdx);
          }
        }

        u32 var_id = CreateInterfaceVariable(type, spv::StorageClassInput,
                                             attrIdx, spv::BuiltInMax);
        if (attributeNameMask & (1u << attrIdx))
          EmitGLName(var_id, GLNameKind::ATTRIBUTE, attributeNames[attrIdx]);
        inputIds[inputCount] = var_id;
        inputLocations[inputCount] = attrIdx;
        inputCount++;
      }
    }

    // --- Outputs: Position builtin (if used) ---
    if (analysis.usedOutputMask & (1 << OutputSlot::POSITION)) {
      u32 var_id = CreateInterfaceVariable(
          CoreType::FLOAT4, spv::StorageClassOutput, 0, spv::BuiltInPosition);
      outputIds[outputCount] = var_id;
      outputLocations[outputCount] = 0xFF; // Mark as builtin
      outputCount++;
    }

    // --- Outputs: User varyings (if used) ---
    for (u8 slot = OutputSlot::VARYING0; slot < OutputSlot::VARYING_END; slot++) {
      if (!(analysis.usedOutputMask & (1 << slot)))
        continue;

      // Get type from analysis or use fallback
      CoreType type = static_cast<CoreType>(analysis.outputTypes[slot]);
      if (type == CoreType::VOID || type == CoreType::INVALID) {
        type = GetFallbackOutputType(slot);
      }

      const u32 location = slot - OutputSlot::VARYING0;
      u32 var_id = CreateInterfaceVariable(type, spv::StorageClassOutput,
                                           location, spv::BuiltInMax);
      EmitInterpolationDecoration(
          *this, var_id,
          static_cast<InterpolationMode>(analysis.outputInterpolations[slot]),
          static_cast<InterpolationSampling>(analysis.outputSamplings[slot]));

      // GLSL ES 300 matches varyings by name, not location
      EmitVaryingName(var_id, location);

      outputIds[outputCount] = var_id;
      // Store the slot ID for OP_STORE_OUTPUT lookup
      outputLocations[outputCount] = slot;
      outputCount++;
    }
  }

  // ============= Fragment Shader =============
  else if (stage == ShaderStage::Fragment) {
    // Declare built-in inputs (FragCoord) if used by shader code
    if (analysis.UsesFragCoord() && fragCoordVarId == 0) {
      DeclareFragCoordBuiltin();
    }

    // --- Inputs: Varyings from vertex shader ---
    // Use usedInputMask which tracks OP_LOAD_INPUT usage (input.normal, etc.)
    // Slots are VARYING0+index, so location = slot - VARYING0 to match vertex
    // output IMPORTANT: Location must match vertex shader even if some varyings
    // are unused
    for (u8 slot = OutputSlot::VARYING0; slot < OutputSlot::VARYING_END; slot++) {
      if (!(analysis.usedInputMask & (1 << slot)))
        continue;

      // Get type from analysis or use fallback
      CoreType type = static_cast<CoreType>(analysis.inputTypes[slot]);
      if (type == CoreType::VOID || type == CoreType::INVALID) {
        type = CoreType::FLOAT3; // Default for varyings like normal
      }

      // Location = slot - VARYING0 to match vertex shader output locations
      // e.g., slot=VARYING0+1 → location=1, matching vertex "varying1"
      u32 location = slot - OutputSlot::VARYING0;
      u32 var_id = CreateInterfaceVariable(type, spv::StorageClassInput,
                                           location, spv::BuiltInMax);
      EmitInterpolationDecoration(
          *this, var_id,
          static_cast<InterpolationMode>(analysis.inputInterpolations[slot]),
          static_cast<InterpolationSampling>(analysis.inputSamplings[slot]));

      // GLSL ES 300 matches varyings by name, not location
      EmitVaryingName(var_id, location);

      inputIds[inputCount] = var_id;
      inputLocations[inputCount] =
          slot; // Store actual slot for OP_LOAD_INPUT lookup
      inputCount++;
    }

    // --- Outputs: Fragment color attachments (if used) ---
    for (u8 location = 0; location < FragmentOutput::MAX_COLOR_ATTACHMENTS;
         location++) {
      u8 slot = OutputSlot::FragmentColor(location);
      if (!(analysis.usedOutputMask & (1 << slot)))
        continue;

      CoreType type = static_cast<CoreType>(analysis.outputTypes[slot]);
      if (type == CoreType::VOID || type == CoreType::INVALID) {
        type = CoreType::FLOAT4;
      }
      u32 var_id = CreateInterfaceVariable(type, spv::StorageClassOutput,
                                           location, spv::BuiltInMax);
      outputIds[outputCount] = var_id;
      // Store the internal slot ID for OP_STORE_OUTPUT lookup, not the
      // SPIR-V location.
      outputLocations[outputCount] = static_cast<u8>(slot);
      outputCount++;
    }

    // --- Output: Fragment depth (if used) ---
    if (analysis.usedOutputMask & (1 << OutputSlot::DEPTH)) {
      u32 var_id = CreateInterfaceVariable(
          CoreType::FLOAT, spv::StorageClassOutput, 0, spv::BuiltInFragDepth);
      outputIds[outputCount] = var_id;
      // Store the slot ID (DEPTH=16) for OP_STORE_OUTPUT lookup
      outputLocations[outputCount] = OutputSlot::DEPTH;
      outputCount++;
    }
  }

  // ============= Compute Shader =============
  else if (stage == ShaderStage::Compute) {
    // Compute shaders need builtin inputs for dispatch coordinates
    // Declare all compute built-ins and store their variable IDs for later use

    // GlobalInvocationId (uint3) - most commonly used
    if (analysis.UsesGlobalId()) {
      globalInvocationIdVarId =
          CreateInterfaceVariable(CoreType::UINT3, spv::StorageClassInput, 0,
                                  spv::BuiltInGlobalInvocationId);
      inputIds[inputCount] = globalInvocationIdVarId;
      inputLocations[inputCount] = 0xFF; // Mark as builtin
      inputCount++;
    }

    // LocalInvocationId (uint3)
    if (analysis.UsesLocalId()) {
      localInvocationIdVarId =
          CreateInterfaceVariable(CoreType::UINT3, spv::StorageClassInput, 0,
                                  spv::BuiltInLocalInvocationId);
      inputIds[inputCount] = localInvocationIdVarId;
      inputLocations[inputCount] = 0xFF;
      inputCount++;
    }

    // WorkgroupId (uint3)
    if (analysis.UsesWorkgroupId()) {
      workgroupIdVarId = CreateInterfaceVariable(
          CoreType::UINT3, spv::StorageClassInput, 0, spv::BuiltInWorkgroupId);
      inputIds[inputCount] = workgroupIdVarId;
      inputLocations[inputCount] = 0xFF;
      inputCount++;
    }

    // NumWorkgroups (uint3)
    if (analysis.UsesNumWorkgroups()) {
      numWorkgroupsVarId =
          CreateInterfaceVariable(CoreType::UINT3, spv::StorageClassInput, 0,
                                  spv::BuiltInNumWorkgroups);
      inputIds[inputCount] = numWorkgroupsVarId;
      inputLocations[inputCount] = 0xFF;
      inputCount++;
    }

    // LocalInvocationIndex (uint) - single scalar, not uint3
    if (analysis.UsesLocalIndex()) {
      localInvocationIndexVarId =
          CreateInterfaceVariable(CoreType::UINT, spv::StorageClassInput, 0,
                                  spv::BuiltInLocalInvocationIndex);
      inputIds[inputCount] = localInvocationIndexVarId;
      inputLocations[inputCount] = 0xFF;
      inputCount++;
    }
  }
}

void SPIRVBuilder::DeclareSharedVariables() {
  if (!ir || ir->sharedVarCount == 0)
    return;

  for (u32 i = 0; i < ir->sharedVarCount; i++) {
    CoreType elemType = static_cast<CoreType>(ir->sharedTypes[i]);
    u32 elemTypeId = GetTypeId(elemType);
    if (elemTypeId == 0) {
      continue;
    }

    u32 varTypeId = elemTypeId;
    u32 arraySize = ir->sharedArraySizes[i];
    if (arraySize > 0) {
      u32 arrayTypeId = AllocateId();
      u32 lengthConstId = GetIntConstantId(arraySize, true);
      u32 arrayOps[] = {arrayTypeId, elemTypeId, lengthConstId};
      EmitToSection(&typesConstants, spv::OpTypeArray, arrayOps, 3);
      varTypeId = arrayTypeId;
    }

    u32 ptrTypeId = GetPointerTypeId(varTypeId, spv::StorageClassWorkgroup);
    u32 varId = AllocateId();
    u32 varOps[] = {ptrTypeId, varId,
                    static_cast<u32>(spv::StorageClassWorkgroup)};
    EmitToSection(&globals, spv::OpVariable, varOps, 3);

    if (emitDebugNames) {
      std::string name = ReverseLookup::GetString(ir->sharedNameHashes[i]);
      if (!name.empty()) {
        EmitName(varId, name.c_str());
      }
    }

    u16 reg = ir->sharedRegisters[i];
    if (reg < idCapacity) {
      spirvIds[reg] = varId;
    }
  }
}

// ============= Vertex Pulling Implementation =============

void SPIRVBuilder::DeclareVertexIdBuiltin() {
  // Declare gl_VertexIndex (SPIR-V BuiltIn VertexIndex) for indexing into
  // attribute buffers
  u32 uint_type = GetTypeId(CoreType::UINT);
  u32 ptr_type = GetPointerTypeId(uint_type, spv::StorageClassInput);

  vertexIdVarId = AllocateId();

  // OpVariable for vertex ID input
  u32 ops[] = {ptr_type, vertexIdVarId,
               static_cast<u32>(spv::StorageClassInput)};
  EmitToSection(&globals, spv::OpVariable, ops, 3);

  // Decorate as BuiltIn VertexIndex
  u32 builtin_val[] = {static_cast<u32>(spv::BuiltInVertexIndex)};
  EmitDecoration(vertexIdVarId, spv::DecorationBuiltIn, builtin_val, 1);

  // Add to interface list for entry point
  inputIds[inputCount] = vertexIdVarId;
  inputLocations[inputCount] = 0xFF; // Mark as builtin
  inputCount++;
}

void SPIRVBuilder::DeclareInstanceIdBuiltin() {
  // Declare gl_InstanceIndex (SPIR-V BuiltIn InstanceIndex) for instanced
  // rendering
  u32 uint_type = GetTypeId(CoreType::UINT);
  u32 ptr_type = GetPointerTypeId(uint_type, spv::StorageClassInput);

  instanceIdVarId = AllocateId();

  // OpVariable for instance ID input
  u32 ops[] = {ptr_type, instanceIdVarId,
               static_cast<u32>(spv::StorageClassInput)};
  EmitToSection(&globals, spv::OpVariable, ops, 3);

  // Decorate as BuiltIn InstanceIndex
  u32 builtin_val[] = {static_cast<u32>(spv::BuiltInInstanceIndex)};
  EmitDecoration(instanceIdVarId, spv::DecorationBuiltIn, builtin_val, 1);

  // Add to interface list for entry point
  inputIds[inputCount] = instanceIdVarId;
  inputLocations[inputCount] = 0xFF; // Mark as builtin
  inputCount++;
}

void SPIRVBuilder::DeclareFragCoordBuiltin() {
  // Declare gl_FragCoord (SPIR-V BuiltIn FragCoord) for fragment position
  u32 float4_type = GetTypeId(CoreType::FLOAT4);
  u32 ptr_type = GetPointerTypeId(float4_type, spv::StorageClassInput);

  fragCoordVarId = AllocateId();

  // OpVariable for frag coord input
  u32 ops[] = {ptr_type, fragCoordVarId,
               static_cast<u32>(spv::StorageClassInput)};
  EmitToSection(&globals, spv::OpVariable, ops, 3);

  // Decorate as BuiltIn FragCoord
  u32 builtin_val[] = {static_cast<u32>(spv::BuiltInFragCoord)};
  EmitDecoration(fragCoordVarId, spv::DecorationBuiltIn, builtin_val, 1);

  // Add to interface list for entry point
  inputIds[inputCount] = fragCoordVarId;
  inputLocations[inputCount] = 0xFF; // Mark as builtin
  inputCount++;
}

void SPIRVBuilder::DeclareVertexPullingBuffers() {
  if (vertexPullingConfig.mode == VertexInputMode::SeparateBuffers) {
    // Declare one storage buffer per attribute
    u32 binding = vertexPullingConfig.baseBufferBinding;

    for (u8 attrIdx = 0; attrIdx < 16; attrIdx++) {
      if (!(analysis.usedAttributeMask & (1 << attrIdx)))
        continue;

      // Get type from analysis or fallback
      CoreType type = static_cast<CoreType>(analysis.attributeTypes[attrIdx]);
      if (type == CoreType::VOID || type == CoreType::INVALID) {
        type = GetFallbackAttributeType(attrIdx);
      }

      u32 buffer_id = CreateStorageBufferForAttribute(attrIdx, type, binding);
      attributeBufferIds[attrIdx] = buffer_id;
      binding++;
    }
  } else if (vertexPullingConfig.mode == VertexInputMode::UnifiedWithOffsets) {
    // Two read-only uint arrays, first the stream data, then byte offsets.
    for (u32 slot = 0; slot < 2; ++slot) {
      attributeBufferIds[slot] = CreateStorageBufferForAttribute(
          slot, CoreType::UINT, vertexPullingConfig.baseBufferBinding + slot);
    }
  }
}

void SPIRVBuilder::EmitUnifiedAttributeLoad(u32 location, CoreType type, u32 dest) {
  const u32 resultType = GetTypeId(type);
  // Each attribute is a packed stream. The offset table is indexed by
  // declaration location, independent of which other streams are live.
  const u32 uintType = GetTypeId(CoreType::UINT);
  const u32 ptrType = GetPointerTypeId(uintType, spv::StorageClassStorageBuffer);
  const u32 zero = GetIntConstantId(0);
  auto loadWord = [&](u32 buffer, u32 index, u32 result) {
    const u32 ptr = AllocateId();
    Emit(spv::OpAccessChain, ptrType, ptr, buffer, zero, index);
    Emit(spv::OpLoad, uintType, result, ptr);
  };
  const u32 bytes = AllocateId();
  loadWord(attributeBufferIds[1], GetIntConstantId(location, true), bytes);
  const u32 base = AllocateId();
  Emit(spv::OpShiftRightLogical, uintType, base, bytes, GetIntConstantId(2, true));
  const u32 width = CoreTypeScalarComponentCount(type);
  u32 index = AllocateId();
  Emit(spv::OpLoad, uintType, index, vertexIdVarId);
  if (width > 1) {
    const u32 scaled = AllocateId();
    Emit(spv::OpIMul, uintType, scaled, index, GetIntConstantId(width, true));
    index = scaled;
  }
  const u32 first = AllocateId();
  Emit(spv::OpIAdd, uintType, first, base, index);

  // Assemble as unsigned words before reinterpreting the complete value.
  const u32 rawType = GetTypeId(GetVectorType(CoreType::UINT, width));
  const u32 raw = rawType == resultType ? dest : AllocateId();
  if (width == 1) {
    loadWord(attributeBufferIds[0], first, raw);
  } else {
    u32 words[4];
    for (u32 lane = 0; lane < width; ++lane) {
      const u32 address = lane ? AllocateId() : first;
      if (lane)
        Emit(spv::OpIAdd, uintType, address, first, GetIntConstantId(lane, true));
      words[lane] = AllocateId();
      loadWord(attributeBufferIds[0], address, words[lane]);
    }
    if (width == 2)
      Emit(spv::OpCompositeConstruct, rawType, raw, words[0], words[1]);
    else if (width == 3)
      Emit(spv::OpCompositeConstruct, rawType, raw, words[0], words[1], words[2]);
    else
      Emit(spv::OpCompositeConstruct, rawType, raw, words[0], words[1], words[2], words[3]);
  }
  if (raw != dest) Emit(spv::OpBitcast, resultType, dest, raw);
}

u32 SPIRVBuilder::CreateStorageBufferForAttribute(u32 attrIdx,
                                                  CoreType elementType,
                                                  u32 binding) {
  // Create a storage buffer containing a runtime array of the attribute type
  // This maps to ModelData::attributeStreams[attrIdx]

  u32 element_type_id = GetTypeId(elementType);

  // Runtime array of the element type
  u32 runtime_array_type = AllocateId();
  {
    u32 ops[] = {runtime_array_type, element_type_id};
    EmitToSection(&typesConstants, spv::OpTypeRuntimeArray, ops, 2);
  }

  // Decorate array stride based on element type
  // Note: GLSL std430 requires vec3/ivec3/uvec3 to have 16-byte stride (same as
  // vec4) For Metal/HLSL we can use packed 12-byte stride
  u32 stride = 0;
  u32 vec3Stride = useStd430Padding ? 16 : 12;
  switch (elementType) {
  case CoreType::FLOAT:
    stride = 4;
    break;
  case CoreType::FLOAT2:
    stride = 8;
    break;
  case CoreType::FLOAT3:
    stride = vec3Stride;
    break;
  case CoreType::FLOAT4:
    stride = 16;
    break;
  case CoreType::INT:
    stride = 4;
    break;
  case CoreType::INT2:
    stride = 8;
    break;
  case CoreType::INT3:
    stride = vec3Stride;
    break;
  case CoreType::INT4:
    stride = 16;
    break;
  case CoreType::UINT:
    stride = 4;
    break;
  case CoreType::UINT2:
    stride = 8;
    break;
  case CoreType::UINT3:
    stride = vec3Stride;
    break;
  case CoreType::UINT4:
    stride = 16;
    break;
  // Matrices: stored as arrays of column vectors, each aligned to 16 bytes
  case CoreType::MAT2:
    stride = 32;
    break; // 2 columns × 16 bytes
  case CoreType::MAT3:
    stride = 48;
    break; // 3 columns × 16 bytes
  case CoreType::MAT4:
    stride = 64;
    break; // 4 columns × 16 bytes
  default:
    stride = 16;
    break;
  }

  u32 stride_val[] = {stride};
  EmitDecoration(runtime_array_type, spv::DecorationArrayStride, stride_val, 1);

  // Struct wrapper (required for storage buffers)
  u32 struct_type_id = AllocateId();
  {
    u32 ops[] = {struct_type_id, runtime_array_type};
    EmitToSection(&typesConstants, spv::OpTypeStruct, ops, 2);
  }

  // Decorate struct as Block (required for storage buffers)
  EmitDecoration(struct_type_id, spv::DecorationBlock, nullptr, 0);

  // Member 0 offset decoration (OpMemberDecorate requires: target, member,
  // decoration, [operands])
  EmitMemberDecoration(struct_type_id, 0, spv::DecorationOffset, 0);

  // Pointer to struct
  u32 ptr_type_id =
      GetPointerTypeId(struct_type_id, spv::StorageClassStorageBuffer);
  attributeBufferPtrTypeIds[attrIdx] = ptr_type_id;

  // Variable declaration
  u32 var_id = AllocateId();
  {
    u32 ops[] = {ptr_type_id, var_id,
                 static_cast<u32>(spv::StorageClassStorageBuffer)};
    EmitToSection(&globals, spv::OpVariable, ops, 3);
  }

  // Descriptor set decoration
  u32 set_val[] = {vertexPullingConfig.descriptorSet};
  EmitDecoration(var_id, spv::DecorationDescriptorSet, set_val, 1);

  // Binding decoration
  u32 binding_val[] = {binding};
  EmitDecoration(var_id, spv::DecorationBinding, binding_val, 1);

  // Both layouts are read-only inputs. Metal should see const device pointers.
  EmitDecoration(var_id, spv::DecorationNonWritable, nullptr, 0);

  // Emit debug names for attribute buffers if enabled
  if (emitDebugNames && vertexPullingConfig.mode == VertexInputMode::UnifiedWithOffsets) {
    EmitName(var_id, attrIdx == 0 ? "vertex_data" : "vertex_byte_offsets");
  } else if (emitDebugNames && attrIdx < 8) {
    static const char *attrNames[] = {
        "position_buffer",    "normal_buffer",     "texcoord_buffer",
        "tangent_buffer",     "bitangent_buffer",  "color_buffer",
        "boneIndices_buffer", "boneWeights_buffer"};
    EmitName(var_id, attrNames[attrIdx]);
  }

  return var_id;
}

// Helper: Check if type is a matrix


} // namespace BWSL
