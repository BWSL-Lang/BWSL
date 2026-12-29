#pragma once
#include "core/bwsl_optimizations.h"
#include "phases/ir_generation/bwsl_ir_gen.h"
#include "phases/ir_generation/bwsl_local_pointer_plan.h"
#include "phases/ir_generation/bwsl_ir_analysis.h"
#include "phases/control_flow/bwsl_cfg.h"
#include "core/bwsl_ast_common.h" // For BWSL_Arena
#include "core/bwsl_symbol_table.h"
#include "core/bwsl_ast_soa.h"
#include "core/bwsl_defs.h"
#include "core/bwsl_compiler_types.h"  // For ShaderStage, VertexAttributeType
#include "core/bwsl_arena.h"
#include "core/bwsl_gl_names.h"
#include "SPIRV-Headers/include/spirv/unified1/spirv.hpp"
#include <vector>
#include <unordered_map>

// Constants from SPIRV spec
constexpr u32 SpvMagicNumber = spv::MagicNumber;
constexpr u32 SpvVersion_1_2 = 0x00010200; // SPIR-V 1.2
constexpr u32 SpvVersion_1_3 = 0x00010300; // SPIR-V 1.3

namespace BWSL {

struct SPIRVBuilder {
    // ============= Core ID Management (Hot Data) =============
    alignas(64) u32* spirvIds;           // Maps IR register -> SPIR-V ID
    alignas(64) u16* idTypes;            // CoreType for each SPIR-V ID
    alignas(64) u32* idDecorations;      // Packed decoration flags per ID
    alignas(64) bool* hasPreAllocatedId; // True if register has pre-allocated ID needing definition
    alignas(64) u32* localVarIds;        // Maps IR register -> OpVariable ID (for address-taken vars)
    alignas(64) u32* localArrayVarIds;   // SPIR-V IDs for local array variables
    alignas(64) u32* localArrayTypeIds;  // Value types for whole-array initialization
    alignas(64) bool* constantComposites; // Register is an OpConstantComposite
    alignas(64) u32* localArrayElemPtrTypes;  // Pointer types for local array elements
    // Rebound local pointers carry a runtime producer tag, without requiring
    // VariablePointers support in downstream GLSL/HLSL/Metal compilers.
    IR::LocalPointerPlan pointerPlan;
    std::vector<u32> localPointerTagVars;
    std::vector<u32> localPointerIndexOffsets;
    std::vector<u32> localPointerIndexVars;
    u32 nextId;
    u32 idCapacity;
    u32 spvVersion = SpvVersion_1_2;
    
    // ============= Type Deduplication =============
    alignas(64) u32 typeIds[static_cast<u32>(CoreType::COUNT)];  // Direct indexed by CoreType
    alignas(64) u32* compositeTypeIds;  // For struct/array types
    alignas(64) u32* compositeTypeHashes;
    u32 compositeTypeCount;

    // Indexed by IR struct index. Each cached OpTypeStruct operand list
    // holds the result ID followed by its exact member type IDs.
    const u32** structTypeOperands = nullptr;

    // Track registers that hold struct field array values
    // When OP_STRUCT_EXTRACT extracts an array field, mark the dest register here
    // This is checked by OP_ARRAY_LOAD to do array element extraction instead of matrix column
    alignas(64) bool* regIsStructArrayField;  // True if register holds a struct field array value

    // Override SPIR-V type IDs for registers where IR type differs from actual SPIR-V type
    // This handles cases like struct array element extraction where IR says FLOAT4 but actual is MAT4
    // 0 = no override (use normal type lookup), non-zero = use this SPIR-V type ID
    alignas(64) u32* spirvTypeOverrides;

    // Scratch Function-storage variables used to implement dynamic indexing
    // of struct-field array *values* (which live in SSA registers, not
    // memory). One variable per distinct array type, pre-declared in the
    // entry block (OpVariable must appear there) by scanning the IR for
    // OP_STRUCT_EXTRACT of array fields.
    static constexpr u32 MAX_STRUCT_ARRAY_SCRATCH = 16;
    u32 structArrayScratchTypeIds[MAX_STRUCT_ARRAY_SCRATCH] = {0};
    u32 structArrayScratchVarIds[MAX_STRUCT_ARRAY_SCRATCH] = {0};
    u32 structArrayScratchCount = 0;

    u32 GetStructArrayScratchVar(u32 arrayTypeId) {
        for (u32 i = 0; i < structArrayScratchCount; i++) {
            if (structArrayScratchTypeIds[i] == arrayTypeId) {
                return structArrayScratchVarIds[i];
            }
        }
        return 0;
    }

    // Texture type IDs (cached for reuse)
    u32 imageTypeId = 0;              // OpTypeImage for 2D sampled texture
    u32 arrayImageTypeId = 0;         // OpTypeImage for 2D array sampled texture
    u32 cubeImageTypeId = 0;          // OpTypeImage for cube sampled texture
    u32 volumeImageTypeId = 0;        // OpTypeImage for 3D sampled texture
    u32 samplerTypeId = 0;            // OpTypeSampler
    u32 sampledImageTypeId = 0;       // OpTypeSampledImage
    u32 arraySampledImageTypeId = 0;  // OpTypeSampledImage for array textures
    u32 cubeSampledImageTypeId = 0;   // OpTypeSampledImage for cube textures
    u32 volumeSampledImageTypeId = 0;

    // Storage image type IDs (for image load/store operations)
    u32 storageImageTypeId = 0;       // OpTypeImage for 2D storage image (read/write)
    u32 ptrStorageImageTypeId = 0;    // Pointer to storage image type

    // Track which texture bindings are array/cubemap textures
    bool textureIsArray[32] = {false};
    bool textureIsCubemap[32] = {false};
    bool textureIsVolume[32] = {false};
    bool textureIsSeparate[32] = {false};
    // Texture array elements: every element slot maps to the array's one
    // variable in textureIds; the length is 0 for slots of plain textures.
    u8 textureArrayLength[32] = {};
    u8 textureArrayElement[32] = {};
    u32 defaultSamplerIds[32] = {};

    // Built-in input type IDs (cached for reuse)
    u32 globalInvocationIdVarId = 0;
    u32 localInvocationIdVarId = 0;
    u32 workgroupIdVarId = 0;
    u32 numWorkgroupsVarId = 0;
    u32 localInvocationIndexVarId = 0;
    u32 workgroupSizeX = 1;
    u32 workgroupSizeY = 1;
    u32 workgroupSizeZ = 1;

    // SPIR-V also synthesizes constants for array lengths, indices and
    // memory scopes that may not be present in any IR constant pool.
    U32Map floatConstantIds;
    U32Map intConstantIds;
    U32Map uintConstantIds;
    u32 boolTrueId = 0;                  // Cached OpConstantTrue ID
    u32 boolFalseId = 0;                 // Cached OpConstantFalse ID
    
    // ============= Binary Sections =============
    struct Section {
        alignas(64) u32* words;
        u32 count;
        u32 capacity;
    };
    
    // Each Section declared in the order they MUST appear in the binary.

    Section capabilities; // All OpCapability instructions must appear first. These declare the feature sets used by the module.

    Section extensions; // All OpExtension instructions, which declare the use of SPIR-V extensions.

    Section extInstImports; // extended instruction sets -  All OpExtInstImport instructions, used to import libraries of functions like GLSL.std.450.

    Section memoryModel; // The single, mandatory OpMemoryModel instruction.

    Section entryPoints; // OpEntryPoint declarations, which define the shader's entry points.

    Section executionModes; //  All OpExecutionMode or OpExecutionModeId instructions, specifying modes for the declared entry points.

    Section debugSources; // OpString, OpSource and OpSourceContinued for source debug info: before every OpName.

    Section debugNames; //  All debug instructions, such as OpString, OpSourceContinued, OpSource, and OpSourceExtension.

    Section decorations; //  All decoration instructions, such as OpDecorate, OpMemberDecorate, OpDecorationGroup, and OpGroupDecorate.

    Section typesConstants; // This is the main declaration section. All OpType*, OpConstant*, OpSpecConstant*, and global OpVariable instructions must be placed here. This section must precede all function definitions.
    
    Section globals; // see abov - we just seperate out the globals

    Section debugGlobals; // NonSemantic.Shader.DebugInfo.100 instructions outside the function: after the globals
    
    Section functions; // Finally, all functions are defined. Each function definition starts with OpFunction and ends with OpFunctionEnd. Inside, the instructions are organized into a control-flow graph of basic blocks, each starting with OpLabel.
    
    // ============= Instruction Building (Hot Path) =============
    alignas(64) u32* currentFunction;    // Current function being built
    u32 currentFunctionSize;
    u32 currentFunctionCapacity;
    
    // ============= Block Management =============
    u32* blockLabels;             // Lazily allocated SPIR-V ID per CFG block
    U32Map otherLabels;           // Instruction targets without a CFG block

    // ============= Branch Condition Override =============
    // Used to pre-convert branch conditions to bool before OpSelectionMerge
    u32 branchConditionOverride = 0;     // Pre-converted bool SPIR-V ID
    u16 branchConditionOverrideReg = 0;  // Which register was overridden
    
    // ============= Interface Variables =============
    alignas(64) u32* inputIds;           // Vertex attributes, etc.
    alignas(64) u8* inputLocations;      // Location decorations
    alignas(64) u32* outputIds;          // Fragment outputs, etc.
    alignas(64) u8* outputLocations;
    u32 inputCount;
    u32 outputCount;
    
    // ============= Resource Bindings =============
    alignas(64) u32* uniformBufferIds;
    alignas(64) u32* textureIds;
    alignas(64) u32* samplerIds;
    alignas(64) u32* storageBufferIds;
    alignas(64) u32* storageImageIds;    // Storage images (read/write textures)
    alignas(64) u8* bindingSets;         // Descriptor set indices
    alignas(64) u8* bindingIndices;      // Binding within set
    u32 resourceCount;

    // ============= Storage Pointer Type Tracking =============
    // Tracks element type IDs for STORAGE_INDEX results (IR register -> SPIR-V element type ID)
    alignas(64) u32* storagePtrElemTypes;
    // Tracks storage class for pointer registers (IR register -> spv::StorageClass)
    // 0 = use default/IR-based lookup, non-zero = use this storage class
    alignas(64) u32* storagePtrStorageClass;

    // Immutable uniform struct values retain their source address. Key by
    // SPIR-V value ID (not a mutable IR register), so edited local copies and
    // phi-selected values keep ordinary value semantics.
    std::unordered_map<u32, u32> uniformStructPointers;

    // ============= IR Mapping Tables =============
    IR::IRProgram* ir;
    BWSL_Arena* arena;
    ShaderStage stage;
    u32 entryPointId;
    u32 glslStd450Id;  // Extended instruction set
    
    // ============= IR Analysis (populated during Initialize) =============
    IRAnalysis analysis;
    const SymbolTableData* symbols;
    CFG* cfg;  // Control flow graph for proper block ordering and PHI emission
    // How EmitFunctionBody emits each block, and which CFG edges it emits
    // (parallel to cfg->predecessorData). See FindEmittedBlocks.
    enum class BlockEmission : u8 {
        SKIPPED,      // A constant branch skips it: label and OpUnreachable
        REACHABLE,    // Emitted in full
        BACK_EDGE,    // An unreachable continue target: label and the back edge
    };
    BlockEmission* blockEmission = nullptr;
    u32* backEdgeTargets = nullptr;  // [blockCount] header block of a BACK_EDGE block
    bool* edgeEmitted = nullptr;

    // Phi webs kept in Function variables for SPIRV-Cross, and webs merged
    // at an @branch if (see PlanPhiVariables), in arena arrays.
    bool usePhiVariables = false;
    struct PhiVariable {
        u32 variableId;
        u32 pointerTypeId;
    };
    struct PhiEdgeStore {
        u32 variableId;
        u16 value;
        u32 elementPointerTypeId;  // 0: the variable is the value itself
    };
    u32* phiVariableIds = nullptr;       // [phiVariableIdCount] variable, 0: OpPhi
    u32 phiVariableIdCount = 0;
    PhiVariable* phiVariables = nullptr; // [phiVariableCount] declared in the entry block
    u32 phiVariableCount = 0;
    // A block's stores, before its terminator: phiEdgeStores from
    // phiEdgeStoreOffsets[block] up to phiEdgeStoreOffsets[block + 1].
    u32* phiEdgeStoreOffsets = nullptr;  // [phiEdgeBlockCount + 1]
    PhiEdgeStore* phiEdgeStores = nullptr;
    u32 phiEdgeBlockCount = 0;
    // [phiLoadCount] for a register that is a phi kept in a variable: the
    // variable, and the type each read loads (GetSpirvId loads it where it's
    // used); 0 otherwise.
    u32* phiLoadVariables = nullptr;
    u32* phiLoadTypeIds = nullptr;
    // [phiLoadCount] the pointer type of the variable's one element when it
    // is a one-element array (an @branch merge), 0 to load the variable.
    u32* phiLoadElementPointerTypeIds = nullptr;
    u32 phiLoadCount = 0;

    // ============= Debug Options =============
    bool emitDebugNames = false;  // Emit OpName/OpMemberName for debugging
    // Suffix local debug names that are reserved in GLSL ("vec4" -> "vec4_").
    // SPIRV-Cross does not rename OpNames on plain result IDs, so these would
    // reach GLSL/ESSL output verbatim and fail to compile.
    bool avoidGlslReservedNames = false;
    OptimizationSet optimizations = Optimizations::Default();  // ARRAY_FILL_STORES

    // ============= Source Debug Info =============
    // Set by SetDebugInfo: the source text (OpSource), line information
    // (OpLine) and NonSemantic.Shader.DebugInfo.100 for the IR's source
    // nodes and debug scopes; see bwsl_spirv_backend_debug.inl.
    const AST* debugAst = nullptr;
    u32 debugMainFile = 0;              // sourceFiles index of the stage body's file
    NodeRef debugStage;                 // The stage, where the entry function starts
    std::string debugEntryName;         // Its name in a debugger, such as "Main.fragment"
    u32 debugInfoImportId = 0;
    u32 debugCompilationUnit = 0;
    u32 debugFunctionType = 0;
    std::vector<u32> debugFileStrings;  // Per source file: OpString of its path, 0 until used
    std::vector<u32> debugSourceIds;    // Per source file: its DebugSource, 0 until used
    std::vector<u32> debugScopeIds;     // Per IR debug scope: its DebugFunction, 0 until used
    std::vector<u32> debugInlinedAtIds; // Per IR debug scope: its DebugInlinedAt, 0 until used
    std::vector<std::pair<u32, u32>> debugFunctionIds;  // FUNCTION node -> DebugFunction
    std::vector<u32> debugTypeIds;      // Per CoreType: its debug type, 0 until used
    std::vector<std::pair<u32, u32>> debugStructTypes;  // Struct hash -> DebugTypeComposite (0: not described)
    struct DebugArrayType {
        u32 element;  // Element debug type
        u32 count;
        u32 id;       // DebugTypeArray
    };
    std::vector<DebugArrayType> debugArrayTypes;
    u32 debugExpression = 0;            // The empty DebugExpression, 0 until used
    struct DebugVariable {
        u32 nameHash;
        u32 scope;      // IR debug scope
        u32 id;         // DebugLocalVariable
        bool declared;  // In memory (DebugDeclare), so values don't describe it
    };
    std::vector<DebugVariable> debugVariables;
    std::vector<std::pair<u32, u32>> debugBlockValues;  // Variable -> the value the block last gave it
    // The location the current block last emitted.
    bool debugLocationValid = false;
    u32 debugLastScope = 0, debugLastFile = 0, debugLastLine = 0;

    // ============= Interface Names =============
    // Source names of vertex->fragment varyings, indexed by 0-based varying
    // slot. Both stages of a pass must receive the same names, so the driver
    // fills them from the shared PassVaryingContext. Unset slots fall back
    // to "varying<N>".
    const char* varyingNames[OutputSlot::VARYING_COUNT] = {};
    // Source names of vertex attributes, indexed by attribute location.
    // Bit i of attributeNameMask says whether attributeNames[i] is set.
    ArenaString attributeNames[16] = {};
    u16 attributeNameMask = 0;

    // ============= Layout Options =============
    bool useStd430Padding = true;   // Use 16-byte stride for vec3[] in SSBOs.
                                    // REQUIRED for Vulkan: std140/std430/relaxed
                                    // block layout all mandate 16-byte-aligned
                                    // ArrayStride for vec3 elements. Stride 12
                                    // yields SPIR-V that fails spirv-val and is
                                    // rejected by conformant drivers. The flag
                                    // remains togglable only for experimentation.
    
    // ============= Vertex Pulling Configuration =============
    enum class VertexInputMode : u8 {
        // Traditional interleaved vertex attributes via Input variables
        // Uses Location decorations - compatible with vertex descriptors
        Interleaved,
        
        // One storage buffer per attribute (matches ModelData::attributeStreams)
        // Each attribute gets its own Binding decoration
        SeparateBuffers,
        
        // Single unified buffer with per-attribute offset table
        // Used by current Metal shader approach
        UnifiedWithOffsets,
    };
    
    struct VertexPullingConfig {
        VertexInputMode mode = VertexInputMode::SeparateBuffers;
        u16 attributeMask = 0;         // Which attributes are active (bit per slot 0-15)
        u32 baseBufferBinding = 0;     // Starting binding index for attribute buffers
        u32 descriptorSet = 0;         // Descriptor set for vertex buffers
        u32 vertexIdBinding = 0;       // Binding for vertex ID (when using pulling)
    };
    
    VertexPullingConfig vertexPullingConfig;
    
    // Storage buffer IDs for vertex pulling (one per attribute slot)
    u32 attributeBufferIds[16] = {0};
    u32 attributeBufferPtrTypeIds[16] = {0};
    
    // Built-in input variables (vertex shader)
    u32 vertexIdVarId = 0;     // BuiltIn VertexIndex (gl_VertexID)
    u32 instanceIdVarId = 0;   // BuiltIn InstanceIndex (gl_InstanceID)

    // Built-in input variables (fragment shader)
    u32 fragCoordVarId = 0;    // BuiltIn FragCoord (gl_FragCoord)
    
    // ============= Methods =============
    
    void Initialize(BWSL_Arena* arena, IR::IRProgram* ir, ShaderStage stage,
                    const SymbolTableData* symbols = nullptr, CFG* cfg = nullptr);
    void SetComputeWorkgroupSize(u32 x, u32 y, u32 z) {
        workgroupSizeX = x;
        workgroupSizeY = y;
        workgroupSizeZ = z;
    }
    
    // ID allocation
    u32 AllocateId() { return nextId++; }
    u32 GetSpirvId(u16 ir_register, bool readValue = true);
    u32 GetSpirvIdForBitwise(u16 ir_register, bool useUint);

    // Type management (cached)
    u32 GetTypeId(CoreType type);
    u32 GetVectorTypeId(CoreType base, u32 components);
    u32 GetPointerTypeId(u32 type_id, spv::StorageClass storage);
    u32 GetResultType(u16 dest_reg, u16 op1_reg); // Helper for arithmetic result types
    CoreType GetOperandType(u16 reg);
    // XOR and the shifts take their signedness from this register's type.
    CoreType GetBitwiseLegacyType(u16 reg);
    u32 GetFunctionTypeId(u32 return_type, u32* param_types, u32 param_count);

    // Struct type management
    const u32* GetStructTypeOperands(u32 structTypeHash, u32* memberCount = nullptr);
    u32 GetStructTypeId(u32 structTypeHash);  // Get or create SPIR-V struct type from IR struct info
    u32 GetStructMemberTypeId(u32 structTypeHash, u32 fieldIndex);

    // Texture type management
    u32 GetImageTypeId();               // Get OpTypeImage ID for 2D sampled texture
    u32 GetArrayImageTypeId();          // Get OpTypeImage ID for 2D array sampled texture
    u32 GetCubeImageTypeId();           // Get OpTypeImage ID for cube sampled texture
    u32 GetVolumeImageTypeId();
    u32 GetSamplerTypeId();             // Get OpTypeSampler ID
    u32 GetSampledImageTypeId();        // Get OpTypeSampledImage ID
    u32 GetArraySampledImageTypeId();   // Get OpTypeSampledImage ID for array textures
    u32 GetCubeSampledImageTypeId();    // Get OpTypeSampledImage ID for cube textures
    u32 GetVolumeSampledImageTypeId();
    u32 GetStorageImageTypeId();        // Get OpTypeImage ID for 2D storage image (read/write)

    // Constant management
    u32 GetNumericConstantId(CoreType type, u32 bits);
    u32 GetFloatConstantId(float value);
    u32 GetIntConstantId(u32 value, bool isUnsigned = false);
    u32 GetBoolConstantId(bool value);  // Returns OpConstantTrue or OpConstantFalse
    u32 GetCompositeConstantId(u32 type_id, u32* constituents, u32 count);
    
    // Section builders
    void EmitToSection(Section* section, spv::Op op, u32* operands, u32 operand_count);
    void EmitCapability(spv::Capability cap);
    void EmitExtension(const char* extName);
    void EmitDecoration(u32 id, spv::Decoration decoration, u32* params, u32 param_count);
    void EmitMemberDecoration(u32 structTypeId, u32 memberIndex, spv::Decoration decoration, u32 value);
    void EmitName(u32 id, const char* name);
    void EmitMemberName(u32 structTypeId, u32 memberIndex, const char* name);

    // Direct binary emission (hot path)
    template<typename... Args>
    void Emit(spv::Op op, Args... args) {
        constexpr u32 word_count = sizeof...(args) + 1;
        if (currentFunctionSize + word_count > currentFunctionCapacity) {
            GrowCurrentFunction();
        }
        currentFunction[currentFunctionSize++] = (word_count << 16) | op;
        ((currentFunction[currentFunctionSize++] = args), ...);
    }
    
    // IR translation
    void TranslateInstruction(u32 ir_idx);
    bool IsConstantValue(u16 reg) const {
        if (IR::IsConstant(reg)) return reg != IR::UnusedOperand;
        // Address-taken registers read from a mutable Function slot.
        return reg < idCapacity && constantComposites[reg] && !localVarIds[reg];
    }
    u32 TranslateArrayStoreSequence(u32 first, u32 end);
    u32 LocalPointerValueType(u16 reg);
    bool HasPointerState(u16 reg) const {
        return reg < localPointerTagVars.size() &&
               (localPointerTagVars[reg] || localPointerIndexOffsets[reg] != localPointerIndexOffsets[reg + 1]);
    }
    u32 LocalPointerAddress(u16 reg);
    u32 LocalPointerTag(u16 reg);
    void PlanLocalPointers();
    void CaptureLocalPointer(u32 instruction);
    u32 LocalPointerTarget(u32 path, u16 pointer, u32 selected);
    u32 SelectLocalValue(u32 type, u32 condition, u32 whenTrue, u32 whenFalse);
    spv::Op IRToSpvOp(IR::OpCode op);
    
    // Control flow
    u32 BlockLabel(u32 block);
    u32 TargetLabel(u32 instruction);
    void EmitBranch(u32 ir_idx);
    bool DropsPhiEdge(u32 branchInst, u32 targetInst) const;
    bool TakesConstantEdge(u32 branchInst, u32* targetInst) const;
    void FindEmittedBlocks();
    bool IsEdgeEmitted(u32 fromBlock, u32 toBlock) const;
    bool IsBackEdgeOnly(u32 fromBlock, u32 toBlock) const;
    enum class PhiShape : u8 {
        EMPTY,       // No operands
        TRIVIAL,     // Every emitted edge carries one value
        MIXED,       // Emitted edges carry different values
        UNDEFINED,   // No emitted edge carries a value
    };
    PhiShape GetPhiShape(u32 phi, u16* trivialValue) const;
    u32 GetPhiTypeId(u32 phi);
    u32 EmitUndefConstant(u32 typeId);
    void DropBlockBody(u32 firstInst, u32 lastInst);
    void EmitStructuredControlFlow(u32 ir_idx);
    
    // PHI nodes
    void EmitPhiNodes(u32 blockIndex);
    void SimplifyTrivialPhis();  // Pre-simplify PHIs with all-same operands
    void PlanPhiVariables();
    void EmitPhiEdgeStores(u32 blockIndex);
    bool IsUndefRegister(u16 reg) const;
    u32 GetEmittedSuccessorCount(u32 block) const;
    
    // Source debug info (bwsl_spirv_backend_debug.inl)
    void BeginDebugInfo();
    void BeginDebugFunction();
    void EmitDebugFunctionDefinition();
    void EmitDebugLocation(u32 irIdx);
    void ResetDebugLocation() {
        debugLocationValid = false;
        debugBlockValues.clear();
    }
    u32 DebugConstant(u32 value);
    u32 DebugString(const char* text, u32 length);
    u32 DebugGlobal(u32 instruction, const u32* operands, u32 count);
    void DebugInFunction(u32 instruction, const u32* operands, u32 count);
    u32 DebugFileString(u32 file);
    u32 DebugSourceOf(u32 file);
    u32 DebugFileOfScope(u32 scope);
    u32 DebugFunctionOf(NodeRef function);
    u32 DebugScopeFunction(u32 scope);
    u32 DebugInlinedAt(u32 scope);
    bool DebugPosition(u32 packedNode, u32* line, u32* column) const;
    u32 DebugTypeOf(CoreType type);
    u32 DebugTypeOf(CoreType type, u32 structHash);
    u32 DebugStructType(u32 structHash);
    u32 DebugArrayTypeOf(u32 element, u32 count);
    u32 DebugBitsOf(CoreType type, u32 structHash) const;
    u32 DebugFirstDefinition(u16 reg) const;
    u32 DebugScopeAt(u32 irIdx) const;
    u32 DebugVariableOf(u32 nameHash, u32 type, u32 scope, u32 packedNode);
    void EmitDebugDeclare(u32 nameHash, u32 type, u32 scope, u32 packedNode, u32 pointer);
    u32 DebugEmptyExpression();
    void EmitDebugValue(u16 reg, u32 irIdx);
    void EmitDebugValues(u32 irIdx);
    void EmitDebugPhiValues(u32 block);
    void EmitDebugDeclares();

    // Function emission
    void EmitFunction();
    void EmitLocalNames();
    void EmitFunctionBody();
    
    // Preamble (capabilities, imports, memory model)
    void EmitPreamble();
    void EmitEntryPoint();
    
    // Interface setup
    void DeclareInputOutput();
    void DeclareResources();
    void DeclareSharedVariables();
    u32 CreateInterfaceVariable(CoreType type, spv::StorageClass storage, 
                                u32 location, spv::BuiltIn builtin);
    
    // Debug options
    void SetEmitDebugNames(bool emit) { emitDebugNames = emit; }
    // Source-level debug info for GPU debuggers, from `ast`'s positions and
    // source texts: `mainFile` is the sourceFiles index of the file `stage`
    // (the shader stage's node) is in, and `entryName` the entry function's
    // name in a debugger.
    void SetDebugInfo(const AST* ast, u32 mainFile, NodeRef stage, const std::string& entryName) {
        debugAst = ast;
        debugMainFile = mainFile;
        debugStage = stage;
        debugEntryName = entryName;
    }
    void SetAvoidGlslReservedNames(bool avoid) { avoidGlslReservedNames = avoid; }
    void SetOptimizations(OptimizationSet set) { optimizations = set; }
    // Output for SPIRV-Cross: keep the versions of a variable that pass
    // through phis in one Function variable (see PlanPhiVariables).
    void SetPhiVariables(bool use) { usePhiVariables = use; }

    // Interface names. These are emitted regardless of emitDebugNames:
    // GL hosts without layout(binding) look blocks and samplers up by name,
    // and ES 3.00 links varyings by name.
    void SetVaryingName(u32 slot, const char* name) {
        if (slot < OutputSlot::VARYING_COUNT) varyingNames[slot] = name;
    }
    void SetAttributeName(u32 attributeIndex, ArenaString name) {
        if (attributeIndex >= 16) return;
        attributeNames[attributeIndex] = name;
        attributeNameMask |= static_cast<u16>(1u << attributeIndex);
    }
    bool FindResourceName(ResourceBinding::Type type, u32 bindingIndex,
                          ArenaString* name) const;
    void EmitGLName(u32 id, GLNameKind kind, ArenaString source);
    void EmitVaryingName(u32 varId, u32 location);

    // Layout options
    void SetUseStd430Padding(bool use) { useStd430Padding = use; }

    // Vertex pulling setup
    void SetVertexPullingConfig(const VertexPullingConfig& config) { vertexPullingConfig = config; }
    void DeclareVertexPullingBuffers();
    void EmitUnifiedAttributeLoad(u32 location, CoreType type, u32 dest);
    void DeclareVertexIdBuiltin();
    void DeclareInstanceIdBuiltin();
    void DeclareFragCoordBuiltin();
    u32 CreateStorageBufferForAttribute(u32 attrIdx, CoreType elementType, u32 binding);
    
    // Final assembly
    std::vector<u32> Finalize();
    
private:
    struct SampledTextureLoad {
        u16 slot = 0;
        u32 variableId = 0;
        u32 sampledImageTypeId = 0;
        u32 imageTypeId = 0;
        u32 sampledImageId = 0;
        u32 imageId = 0;
    };

    void GrowSection(Section* section);
    void GrowCurrentFunction();
    void GetSampledTextureTypeIds(u16 texSlot, u32* sampledImageType, u32* imageType);
    bool LoadSampledTexture(u16 texReg, CoreType missingResultType, u32 dest,
                            bool needImage, SampledTextureLoad* outLoad,
                            u32 metadata = 0);
    
    // Fast parallel array helpers
    inline void SetSpirvId(u16 ir_reg, u32 spv_id) {
        if (ir_reg >= idCapacity) GrowIdArrays();
        spirvIds[ir_reg] = spv_id;
    }
    
    void GrowIdArrays();
    
    // Type hashing for deduplication
    u32 HashCompositeType(u32* components, u32 count);
};

// ============= Inline Implementations (Hot Path) =============

inline u32 SPIRVBuilder::GetSpirvId(u16 ir_register, bool readValue) {
    // Handle special encoding for constants
    if (ir_register == IR::UnusedOperand) return 0;
    if (IR::IsBoolConstant(ir_register)) {
        u32 idx = IR::BoolConstantIndex(ir_register);
        // Guard against malformed IR (fuzzed / error-recovery inputs) that
        // reference a constant index outside the pool. Falling back to a 0
        // id here keeps emission moving; the surrounding validation layer
        // will reject the module.
        if (idx >= ir->boolCount) return 0;
        return GetBoolConstantId(ir->boolConstants[idx] != 0);
    }
    if (IR::IsFloatConstant(ir_register)) {
        u32 idx = IR::FloatConstantIndex(ir_register);
        if (idx >= ir->floatCount) return 0;
        return GetFloatConstantId(ir->floatConstants[idx]);
    }
    if (IR::IsIntConstant(ir_register)) {
        u32 idx = IR::IntConstantIndex(ir_register);
        if (idx >= ir->intCount) return 0;
        return GetIntConstantId(ir->intConstants[idx], false);
    }
    if (IR::IsUintConstant(ir_register)) {
        u32 idx = IR::UintConstantIndex(ir_register);
        if (idx >= ir->uintCount) return 0;
        return GetIntConstantId(ir->uintConstants[idx], true);
    }

    // Regular register
    if (ir_register >= idCapacity) return 0;

    if (readValue && localVarIds && localVarIds[ir_register] != 0) {
        // Address-taken locals have one authoritative Function-storage slot.
        // Every ordinary value use must observe stores through any alias.
        CoreType type = static_cast<CoreType>(ir->registerTypes[ir_register]);
        u32 typeId = (type == CoreType::CUSTOM || type == CoreType::ENUM)
            ? GetStructTypeId(ir->registerStructTypes[ir_register]) : GetTypeId(type);
        u32 loaded = AllocateId();
        Emit(spv::OpLoad, typeId, loaded, localVarIds[ir_register]);
        return loaded;
    }

    if (readValue && ir_register < phiLoadCount && phiLoadVariables[ir_register] != 0) {
        // A phi kept in a variable (see PlanPhiVariables) is read where it's
        // used, as glslang does, so SPIRV-Cross keeps loops in `for` form.
        u32 pointer = phiLoadVariables[ir_register];
        if (phiLoadElementPointerTypeIds[ir_register] != 0) {
            u32 element = AllocateId();
            Emit(spv::OpAccessChain, phiLoadElementPointerTypeIds[ir_register], element, pointer,
                 GetIntConstantId(0));
            pointer = element;
        }
        u32 loaded = AllocateId();
        Emit(spv::OpLoad, phiLoadTypeIds[ir_register], loaded, pointer);
        return loaded;
    }

    u32 id = spirvIds[ir_register];
    if (id == 0) {
        // Check if this is an undef register (from SSA for uninitialized variables)
        bool isUndef = false;
        u16 undefType = 0;
        for (u32 i = 0; i < ir->undefRegCount; i++) {
            if (ir->undefRegs[i] == ir_register) {
                isUndef = true;
                undefType = ir->undefRegTypes[i];
                break;
            }
        }

        if (isUndef) {
            // Emit OpUndef for this register
            id = AllocateId();
            spirvIds[ir_register] = id;
            idTypes[id] = undefType;
            // Emit OpUndef in the types/constants section
            CoreType undefCore = static_cast<CoreType>(undefType);
            u32 type_id = 0;
            if (undefCore == CoreType::INVALID || undefCore == CoreType::VOID) {
                if (ir_register < ir->registerCount && ir->registerTypes) {
                    undefCore = static_cast<CoreType>(ir->registerTypes[ir_register]);
                }
            }
            if ((undefCore == CoreType::CUSTOM || undefCore == CoreType::ENUM) &&
                ir->registerStructTypes && ir_register < ir->registerCount) {
                u32 structHash = ir->registerStructTypes[ir_register];
                if (structHash != 0) {
                    type_id = GetStructTypeId(structHash);
                }
            } else {
                type_id = GetTypeId(undefCore);
            }
            if (type_id == 0) {
                // Fallback to float to avoid invalid SPIR-V type IDs
                type_id = GetTypeId(CoreType::FLOAT);
                printf("Warning: Undefined type %d\n", undefCore);
            }
            u32 ops[] = {type_id, id};
            EmitToSection(&typesConstants, spv::OpUndef, ops, 2);
        } else {
            // Allocate on first use
            id = AllocateId();
            spirvIds[ir_register] = id;
            if (ir_register < ir->registerCount && ir->registerTypes) {
                idTypes[id] = ir->registerTypes[ir_register];
            }
        }
    }
    return id;
}

// Get SPIR-V ID for bitwise operations, using uint for int constants when needed
inline u32 SPIRVBuilder::GetSpirvIdForBitwise(u16 ir_register, bool useUint) {
    if (IR::IsFloatConstant(ir_register)) {
        // Float constant - shouldn't happen for bitwise ops
        u32 idx = IR::FloatConstantIndex(ir_register);
        return GetFloatConstantId(ir->floatConstants[idx]);
    }
    if (IR::IsIntConstant(ir_register)) {
        // Int constant - use the appropriate signedness
        u32 idx = IR::IntConstantIndex(ir_register);
        return GetIntConstantId(ir->intConstants[idx], useUint);
    }
    if (IR::IsUintConstant(ir_register)) {
        // Uint constant - always unsigned
        u32 idx = IR::UintConstantIndex(ir_register);
        return GetIntConstantId(ir->uintConstants[idx], true);
    }

    // Regular register - use normal GetSpirvId
    return GetSpirvId(ir_register);
}

inline u32 SPIRVBuilder::GetTypeId(CoreType type) {
    u32 idx = static_cast<u32>(type);
    if (idx >= static_cast<u32>(CoreType::COUNT)) return 0;

    // Early check for types that don't have SPIR-V equivalents
    // Return 0 for invalid, string, enum, generic types, and resources
    // These should not allocate IDs as they won't emit OpType instructions
    switch (type) {
        case CoreType::INVALID:
        case CoreType::STRING:
        case CoreType::CUSTOM:  // Structs handled separately via GetStructTypeId
        case CoreType::ENUM:
        case CoreType::GENERIC_T:
        case CoreType::GENERIC_U:
        case CoreType::GENERIC_V:
        case CoreType::CONSTRAINT:
        case CoreType::CBUFFER:
        case CoreType::BUFFER:
        case CoreType::TEXTURE2D:
        case CoreType::TEXTURE3D:
        case CoreType::TEXTURECUBE:
        case CoreType::TEXTURE2DARRAY:
        case CoreType::SAMPLER:
        case CoreType::VERTEX_FUNCTION:
        case CoreType::FRAGMENT_FUNCTION:
        case CoreType::COMPUTE_FUNCTION:
        case CoreType::PASS_BLOCK:
            return 0;  // These don't have direct SPIR-V type equivalents
        default:
            break;
    }

    u32 id = typeIds[idx];
    if (id == 0) {
        // Lazy creation: allocate a new <id> and store it.
        id = AllocateId();
        typeIds[idx] = id;

        // Emit the corresponding OpType* instruction to the types_constants section.
        switch (type) {
            // ============ Scalar Types ============
            case CoreType::VOID:   EmitToSection(&typesConstants, spv::OpTypeVoid, &id, 1); break;
            case CoreType::BOOL:   EmitToSection(&typesConstants, spv::OpTypeBool, &id, 1); break;
            case CoreType::FLOAT:  { u32 ops[] = {id, 32}; EmitToSection(&typesConstants, spv::OpTypeFloat, ops, 2); break; }
            case CoreType::INT:    { u32 ops[] = {id, 32, 1}; EmitToSection(&typesConstants, spv::OpTypeInt, ops, 3); break; } // Signed
            case CoreType::UINT:   { u32 ops[] = {id, 32, 0}; EmitToSection(&typesConstants, spv::OpTypeInt, ops, 3); break; } // Unsigned

            // Request features only when the corresponding scalar type
            // actually reaches the module, including through aggregate fields.
            case CoreType::DOUBLE: {
                EmitCapability(spv::CapabilityFloat64);
                analysis.Set(IRAnalysis::CAP_FLOAT64);
                u32 ops[] = {id, 64};
                EmitToSection(&typesConstants, spv::OpTypeFloat, ops, 2);
                break;
            }
            case CoreType::INT64: case CoreType::UINT64: {
                if (!typeIds[static_cast<u32>(type == CoreType::INT64 ? CoreType::UINT64 : CoreType::INT64)])
                    EmitCapability(spv::CapabilityInt64);
                analysis.Set(IRAnalysis::CAP_INT64);
                u32 ops[] = {id, 64, type == CoreType::INT64 ? 1u : 0u};
                EmitToSection(&typesConstants, spv::OpTypeInt, ops, 3);
                break;
            }
            case CoreType::INT64X2: case CoreType::INT64X3: case CoreType::INT64X4:
            case CoreType::UINT64X2: case CoreType::UINT64X3: case CoreType::UINT64X4:
            case CoreType::DOUBLE2: case CoreType::DOUBLE3: case CoreType::DOUBLE4: {
                u32 ops[] = {id, GetTypeId(CoreTypeScalarType(type)), CoreTypeScalarComponentCount(type)};
                EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3);
                break;
            }
            case CoreType::DMAT2: case CoreType::DMAT3: case CoreType::DMAT4: {
                u32 ops[] = {id, GetTypeId(MatrixColumnType(type)), CoreTypeMatrixDimension(type)};
                EmitToSection(&typesConstants, spv::OpTypeMatrix, ops, 3);
                break;
            }

            // ============ Bool Vector Types ============
            case CoreType::BOOL2:  { u32 ops[] = {id, GetTypeId(CoreType::BOOL), 2}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }
            case CoreType::BOOL3:  { u32 ops[] = {id, GetTypeId(CoreType::BOOL), 3}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }
            case CoreType::BOOL4:  { u32 ops[] = {id, GetTypeId(CoreType::BOOL), 4}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }

            // ============ Float Vector Types ============
            case CoreType::FLOAT2: { u32 ops[] = {id, GetTypeId(CoreType::FLOAT), 2}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }
            case CoreType::FLOAT3: { u32 ops[] = {id, GetTypeId(CoreType::FLOAT), 3}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }
            case CoreType::FLOAT4: { u32 ops[] = {id, GetTypeId(CoreType::FLOAT), 4}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }

            // ============ Int Vector Types ============
            case CoreType::INT2:   { u32 ops[] = {id, GetTypeId(CoreType::INT), 2}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }
            case CoreType::INT3:   { u32 ops[] = {id, GetTypeId(CoreType::INT), 3}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }
            case CoreType::INT4:   { u32 ops[] = {id, GetTypeId(CoreType::INT), 4}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }

            // ============ Unsigned Int Vector Types ============
            case CoreType::UINT2:  { u32 ops[] = {id, GetTypeId(CoreType::UINT), 2}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }
            case CoreType::UINT3:  { u32 ops[] = {id, GetTypeId(CoreType::UINT), 3}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }
            case CoreType::UINT4:  { u32 ops[] = {id, GetTypeId(CoreType::UINT), 4}; EmitToSection(&typesConstants, spv::OpTypeVector, ops, 3); break; }

            // ============ Matrix Types (Column-Major) ============
            case CoreType::MAT2:   { u32 ops[] = {id, GetTypeId(CoreType::FLOAT2), 2}; EmitToSection(&typesConstants, spv::OpTypeMatrix, ops, 3); break; }
            case CoreType::MAT3:   { u32 ops[] = {id, GetTypeId(CoreType::FLOAT3), 3}; EmitToSection(&typesConstants, spv::OpTypeMatrix, ops, 3); break; }
            case CoreType::MAT4:   { u32 ops[] = {id, GetTypeId(CoreType::FLOAT4), 4}; EmitToSection(&typesConstants, spv::OpTypeMatrix, ops, 3); break; }

            default:
                // All handled types should be in this switch - if we get here something is wrong
                // Don't allocate an ID for unknown types
                typeIds[idx] = 0;  // Clear the allocated ID
                return 0;
        }
    }
    return id;
}

} // namespace BWSL
