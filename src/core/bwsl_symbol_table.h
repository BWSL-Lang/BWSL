#pragma once
#include <string_view>
#include <vector>
#include "bwsl_utils.h"
#include "phases/lexing/bwsl_lexer.h"
#include "bwsl_types.h"
#include "bwsl_value_bounds.h"
#include "bwsl_ast_soa.h"
#include "bwsl_module_cache.h"
#include <cassert>
#include <cstring>
#include <cstdio>

#include "bwsl_defs.h"
#include "bwsl_compiler_types.h"
namespace BWSL {

enum class NamespaceKind : u8 {
    GLOBAL = 0,
    MODULE = 1,      // Use moduleIndex
    RESOURCES = 2,   // bound resources from Render Config
    ATTRIBUTES = 3,  // vertex pulling attributes
};

enum class SymbolKind {
    VARIABLE,
    FUNCTION,
    ATTRIBUTE,
    RESOURCE,           // Textures, buffers, samplers etc
    SHADER_STAGE,
    PASS,
    RENDER_TARGET,   
    BUFFER_GROUP,       
    UNIFORM_BUFFER,
    EVAL_CONSTANT,
    EVAL_FUNCTION,
    ENUM_SYMBOL,        // Enum variant (e.g., LightType::Point)
    ENUM,               // Enum type itself (e.g., LightType)
    CONSTRAINT,
    GENERIC_FUNCTION,
    CUSTOM_TYPE,        // Structs and custom types      
};

struct Symbol {
    ArenaString name;
    SymbolKind kind;
    u32 moduleIndex;// Only used if namespaceKind == MODULE
    NamespaceKind namespaceKind;
    u32 scopeLevel;
    u32 index;  // Index in type-specific arrays
};

// Type-specific data stored in separate arrays
struct VariableData {
    TypeInfo typeInfo;
    bool isConst;
    bool isEval;
    bool isMutableEval;
    bool hasEvalValue;
    StorageClass storageClass;
    LiteralValue evalValue;
    NodeRef constExpr;
    NodeRef constDecl; // Array constants retain their AST declaration for lowering.
};
using OverloadTypeMask = u64;
static constexpr OverloadTypeMask OVERLOAD_CUSTOM_MASK = (1ULL << 63);
// Set on a `Type^` parameter or a pointer argument; the rest of the mask
// describes the pointee. Core type bits stop below 62 and custom hashes are
// 32-bit, so the bit never collides with a type.
static constexpr OverloadTypeMask OVERLOAD_POINTER_MASK = (1ULL << 62);
static_assert(static_cast<u32>(CoreType::COUNT) < 62, "core type bits overlap OVERLOAD_POINTER_MASK");

inline OverloadTypeMask MakeOverloadMask(CoreType type, u32 customHash = 0) {
    if (type == CoreType::CUSTOM) {
        return OVERLOAD_CUSTOM_MASK | static_cast<OverloadTypeMask>(customHash);
    }
    if (type == CoreType::INVALID || type == CoreType::VOID) {
        return 0;
    }
    return 1ULL << static_cast<u32>(type);
}

inline OverloadTypeMask MakeOverloadMask(const TypeInfo& info) {
    return MakeOverloadMask(info.coreType, info.customTypeHash);
}

inline OverloadTypeMask MakeOverloadMaskFromTypeHash(u32 typeHash) {
    for (u32 i = 0; i < TypeHashes::HASH_TABLE_SIZE; i++) {
        if (TypeHashes::HASH_TABLE[i].hash == typeHash) {
            return MakeOverloadMask(TypeHashes::HASH_TABLE[i].info);
        }
    }
    return OVERLOAD_CUSTOM_MASK | static_cast<OverloadTypeMask>(typeHash);
}

inline bool OverloadMaskMatches(OverloadTypeMask paramMask, OverloadTypeMask argMask) {
    // A pointer only matches a pointer parameter, and a value only a value one.
    if ((paramMask ^ argMask) & OVERLOAD_POINTER_MASK) return false;
    if ((paramMask & OVERLOAD_CUSTOM_MASK) || (argMask & OVERLOAD_CUSTOM_MASK)) {
        return paramMask == argMask;
    }
    return (paramMask & argMask & ~OVERLOAD_POINTER_MASK) != 0;
}

inline u64 HashOverloadSignature(const OverloadTypeMask* masks, u32 count) {
    u64 hash = 1469598103934665603ULL;
    auto mix = [&hash](u64 value) {
        for (u32 i = 0; i < 8; i++) {
            hash ^= static_cast<u8>(value & 0xFF);
            hash *= 1099511628211ULL;
            value >>= 8;
        }
    };
    mix(static_cast<u64>(count));
    for (u32 i = 0; i < count; i++) {
        mix(masks[i]);
    }
    return hash;
}
struct FunctionData {
    ArenaString name;
    CoreType returnType;
    u32 returnTypeHash;
    ArenaArray<std::pair<ArenaString, ArenaString>> parameters;
    ArenaArray<OverloadTypeMask> paramTypeMasks;
    u64 signatureKey;
    bool isEval;           
    bool isStructMethod;
    bool isConstMethod;
    u8 _pad;
    u32 ownerStructTypeHash;
    u32 astNodeIndex;      // For eval functions, store AST location
};

// Compression format for vertex attributes
enum class CompressionFormat : u8 {
    NONE = 0,
    PACKED_10_10_10,     // 3x10-bit components packed in uint32
    OCTAHEDRAL16,        // 2x8-bit octahedral encoding in uint16/uint32
    UNORM16_16,          // 2x16-bit unorm in uint32
    UNORM8888,           // 4x8-bit unorm in uint32
    UINT8888,            // 4x8-bit uint in uint32
};

struct AttributeData {
    TypeInfo typeInfo;          // Semantic type (e.g., float3 for position)
    CompressionFormat compression;  // Compression format
    u8 attributeIndex;
    u8 _pad;
};

// Get the raw storage type for a compression format
// All compressed formats pack data into uint (32-bit)
inline CoreType GetRawTypeForCompression(CompressionFormat fmt) {
    switch (fmt) {
        case CompressionFormat::PACKED_10_10_10:
        case CompressionFormat::OCTAHEDRAL16:
        case CompressionFormat::UNORM16_16:
        case CompressionFormat::UNORM8888:
        case CompressionFormat::UINT8888:
            return CoreType::UINT;
        case CompressionFormat::NONE:
        default:
            return CoreType::INVALID;  // No compression, use semantic type
    }
}

// Parse compression format string to enum
inline CompressionFormat ParseCompressionFormat(u32 nameHash) {
    // Pre-computed hashes for compression format names
    static const u32 hash_10_10_10 = Utils::HashStr("10_10_10");
    static const u32 hash_octahedral16 = Utils::HashStr("octahedral16");
    static const u32 hash_unorm16_16 = Utils::HashStr("unorm16_16");
    static const u32 hash_unorm8888 = Utils::HashStr("unorm8888");
    static const u32 hash_uint8888 = Utils::HashStr("uint8888");

    if (nameHash == hash_10_10_10) return CompressionFormat::PACKED_10_10_10;
    if (nameHash == hash_octahedral16) return CompressionFormat::OCTAHEDRAL16;
    if (nameHash == hash_unorm16_16) return CompressionFormat::UNORM16_16;
    if (nameHash == hash_unorm8888) return CompressionFormat::UNORM8888;
    if (nameHash == hash_uint8888) return CompressionFormat::UINT8888;

    return CompressionFormat::NONE;
}

struct ResourceData {
    ResourceBinding::Type type = ResourceBinding::Buffer;
    u32 bindingIndex = 0;
    u8 stageFlags = 0;
    u8 coreType = static_cast<u8>(CoreType::FLOAT4);
    bool isArrayTexture = false;   // For texture arrays (sampler2DArray)
    bool isCubemapTexture = false; // For cubemap textures (samplerCube)
    bool separateSampler = false; // Reused texture/sampler pairs need separate descriptors.
    u32 arraySize = 0;       // Fixed element count for array-typed uniforms and textures (0 = not an array)
    u32 structTypeHash = 0;  // For struct types (storage buffers), hash of the fully qualified type name
    ArenaString renderTargetName;
    ArenaString typeName;
    const DeclaredBounds* bounds = nullptr;  // A scalar or vector uniform's @bounds; arena-owned
};

// Binding slots a resource occupies, starting at bindingIndex. Each texture
// array element has its own slot, as it has its own GL texture unit and
// Metal/HLSL texture register; the SPIR-V backend declares the array once.
inline u32 GetResourceSlotCount(const ResourceData& resource) {
    return resource.type == ResourceBinding::Texture && resource.arraySize > 0 ? resource.arraySize : 1;
}

struct StructData {
    ArenaString name;
    struct Field {
        ArenaString name;
        TypeInfo type;
        u32 arraySize;  // 0 = not an array, >0 = fixed-size array
        u32 enumTypeHash = 0; // Scalar enum, including fixed arrays of enum values
        const DeclaredBounds* bounds = nullptr;  // From @bounds(...); arena-owned
    };
    ArenaArray<Field> fields;
    ArenaArray<u32> methodIndices;
    
    bool isIndexable;
};
struct ModuleData {
    ArenaString name;
    ArenaArray<u32> functionIndices;  
    ArenaArray<u32> structIndices;
    ArenaArray<u32> enumIndices;
    ArenaString sourcePath;
    
    // Arena-persistent source for module (ArenaStrings store offsets into this)
    const char* sourcePtr = nullptr;
    u32 sourceLength = 0;
    
    ArenaString translatedCode;           // Cached Metal/HLSL translation
    std::time_t lastModified;             // File modification time
    std::time_t lastTranslated;           // When we translated it
    ArenaArray<ArenaString> dependencies; // Other modules this depends on
    
};

struct EnumData {

    ArenaString name;
    CoreType underlyingType;  // INVALID for sum types, INT/UINT for flag enums
    
    struct Variant {
        ArenaString name;
        ArenaArray<CoreType> associatedTypes;  // Empty if no data
        ArenaArray<u32> associatedTypeHashes;  // Parallel custom type hashes
        u32 value;  // Computed or explicit
    };
    ArenaArray<Variant> variants;
    
    // Methods are scoped to this enum, never to the global function namespace.
    ArenaArray<NodeRef> methods;
    u32 ownerModuleIndex = INVALID_INDEX;
    
    // Packed flags: isSumType (bit 0)
    u8 flags;
    
    static constexpr u8 IS_SUM_TYPE = 0x01;
};

// Generics
struct ConstraintData {
    ArenaString name;
    TypeMask allowedTypes;
};

// Information about a generic function parameter
struct GenericParamInfo {
    ArenaString name;           // Parameter name (e.g., "a", "b")
    ArenaString typeName;       // Type name as written (e.g., "FloatVectors", "float", "T")
    TypeMask constraintMask;    // 0 if concrete type, non-zero if constraint
    bool isConstrained;         // true = uses constraint, false = concrete type
    bool isPointer = false;     // `Type^`: the argument is a pointer to Type
};

// Generic function template - specializations become normal FunctionData
struct GenericFunctionData {
    ArenaString name;
    u32 nameHash;
    u32 astNodeIndex;           // Points to the template AST (function declaration)

    // Parameters with their constraint info
    ArenaArray<GenericParamInfo> parameters;

    // Return type handling
    ArenaString returnTypeName; // Type name as written
    TypeMask returnConstraint;  // 0 if concrete, non-zero if constrained
    s32 returnMatchesParam;     // -1 = concrete/own constraint, 0+ = matches param N's type

    bool isEval;

    // Check if a type satisfies a constraint mask
    static inline bool TypeSatisfiesConstraint(CoreType type, TypeMask constraintMask) {
        if (constraintMask == 0) return false;
        return (constraintMask & mask(type)) != 0;
    }
};

// Lightweight registry mapping (generic + concrete types) -> specialized function index
// Specializations are stored as normal FunctionData entries
struct SpecializationRegistry {
    static constexpr u32 MAX_ENTRIES = 512;

    // Parallel arrays for cache-friendly lookup
    u32 genericNameHashes[MAX_ENTRIES];
    u64 specializationHashes[MAX_ENTRIES];
    u32 functionIndices[MAX_ENTRIES];  // Points into normal FunctionData array
    u32 count = 0;

    // Hash concrete type arguments for a specialization
    // Each constrained parameter contributes its concrete type to the hash
    // isPointer marks `Type^` parameters. Value and pointer templates can
    // share a name (`f(Num)` and `f(Num^)`), so the pointer shape is part of
    // the key or one would reuse the other's specialization.
    static inline u64 HashSpecialization(const CoreType* types, const bool* isConstrained,
                                         u32 paramCount, const bool* isPointer = nullptr) {
        u64 hash = 0xcbf29ce484222325ULL;  // FNV offset basis
        for (u32 i = 0; i < paramCount; i++) {
            if (isConstrained[i]) {
                hash ^= static_cast<u64>(types[i]);
                hash *= 0x100000001b3ULL;
            }
            if (isPointer && isPointer[i]) {
                hash ^= 0x100ULL + i;  // Above every CoreType value
                hash *= 0x100000001b3ULL;
            }
        }
        return hash;
    }

    // Find existing specialization, returns function index or UINT32_MAX
    inline u32 Find(u32 nameHash, u64 specHash) const {
        for (u32 i = 0; i < count; i++) {
            if (genericNameHashes[i] == nameHash && specializationHashes[i] == specHash) {
                return functionIndices[i];
            }
        }
        return UINT32_MAX;
    }

    // Register new specialization, returns true on success
    inline bool Register(u32 nameHash, u64 specHash, u32 funcIndex) {
        if (count >= MAX_ENTRIES) return false;
        genericNameHashes[count] = nameHash;
        specializationHashes[count] = specHash;
        functionIndices[count] = funcIndex;
        count++;
        return true;
    }
};
struct SymbolTableData {

    BWSL_Arena* arena;

    ArenaArray<Symbol> symbols;
    // Index chains are newest-first. Keep links out of Symbol so payload scans
    // retain their existing stride, and use indices so arena growth is safe.
    ArenaArray<u32> symbolBucketHeads;
    ArenaArray<u32> symbolPrevious;  // Parallel to symbols; previous in bucket

    //------------ Type-specific data arrays (parallel to symbols via index) ---------------//
    
    ArenaArray<VariableData>                            variables;
    ArenaArray<FunctionData>                            functions;
    ArenaArray<GenericFunctionData>                     genericFunctions;
    ArenaArray<AttributeData>                           attributes;
    ArenaArray<ResourceData>                            resources;
    ArenaArray<StructData>                              structs;
    ArenaArray<ModuleData>                              modules;
    ArenaArray<EnumData>                                enums;
    ArenaArray<ConstraintData>                          constraints;
    
    //---------------------------- Scope management ----------------------------------//
    
    u32 currentScope;
    ArenaArray<u32> scopeStartIndices;  // Where each scope starts in symbols array
    ArenaArray<u32> scopeSerials;       // Unique id of each open scope, parallel to scopeStartIndices
    u32 nextScopeSerial;
    
    //---------------------------- Module data -----------------------------------//
    
    static constexpr u32 MODULE_HASH_TABLE_SIZE = 64; // Power of 2
    struct ModuleHashEntry {
        u32 nameHash;
        u32 moduleIndex;
        u32 nextIndex;  // For collision chaining
    };

    static constexpr u32 MODULE_ALIAS_TABLE_SIZE = 128; // Power of 2
    struct ModuleAliasEntry {
        ArenaString alias;
        ArenaString moduleName;
        u32 aliasHash;
        u32 moduleNameHash;
        u32 moduleIndex;
        NamespaceKind ownerKind;
        u32 ownerModuleIndex;
    };

    static constexpr u32 TYPE_ALIAS_TABLE_SIZE = 128; // Power of 2
    struct TypeAliasEntry {
        ArenaString alias;
        ArenaString target;
        u32 aliasHash;
        u32 targetHash;
        NamespaceKind ownerKind;
        u32 ownerModuleIndex;
    };
    
    ModuleHashEntry moduleHashTable[MODULE_HASH_TABLE_SIZE];
    u32 moduleHashChain[ModuleCache::MAX_MODULES * 2];  // Collision overflow
    u32 moduleHashChainUsed;
    ModuleAliasEntry moduleAliasTable[MODULE_ALIAS_TABLE_SIZE];
    TypeAliasEntry typeAliasTable[TYPE_ALIAS_TABLE_SIZE];
    
    // module data is indexed by hash
    ArenaArray<u32> moduleNameHashes;  // Parallel array for fast validation
    ArenaArray<u32> importedModules;
    // state tracking
    u32 currentModuleIndex;
    bool inModuleScope;

    // --------------------------- Eval -------------------------------------//

    ArenaArray<LiteralValue> evalConstants;
    ArenaArray<u32> evalFunctionIndices;  // AST node indices for eval functions

    // --------------------------- Generics ----------------------------------//

    SpecializationRegistry specializationRegistry;

};


namespace SymbolTable {
    // Helper constructors for ArenaString from non-source strings (hash-only views)
    inline ArenaString MakeFromLiteral(const char* literal) {
        return ArenaString::MakeHashOnly(literal);
    }

    inline void InitModules(SymbolTableData* table, BWSL_Arena* arena) {
        table->modules.Init(arena, 16);
        table->moduleNameHashes.Init(arena, 16);
        
        // Initialize hash table to empty
        for (u32 i = 0; i < SymbolTableData::MODULE_HASH_TABLE_SIZE; i++) {
            table->moduleHashTable[i].moduleIndex = 0xFFFFFFFF;
            table->moduleHashTable[i].nextIndex = 0xFFFFFFFF;
        }
        for (u32 i = 0; i < SymbolTableData::MODULE_ALIAS_TABLE_SIZE; i++) {
            table->moduleAliasTable[i].aliasHash = 0;
            table->moduleAliasTable[i].moduleNameHash = 0;
            table->moduleAliasTable[i].moduleIndex = INVALID_INDEX;
            table->moduleAliasTable[i].ownerKind = NamespaceKind::GLOBAL;
            table->moduleAliasTable[i].ownerModuleIndex = INVALID_INDEX;
        }
        for (u32 i = 0; i < SymbolTableData::TYPE_ALIAS_TABLE_SIZE; i++) {
            table->typeAliasTable[i].aliasHash = 0;
            table->typeAliasTable[i].targetHash = 0;
            table->typeAliasTable[i].ownerKind = NamespaceKind::GLOBAL;
            table->typeAliasTable[i].ownerModuleIndex = INVALID_INDEX;
        }
        table->moduleHashChainUsed = 0;
        
        table->currentModuleIndex = INVALID_INDEX;
        table->inModuleScope = false;
    }
    inline void Init(SymbolTableData* table, BWSL_Arena* arena) {
        table->arena = arena;
        table->symbols.Init(arena, 64);
        table->symbolPrevious.Init(arena, 64);
        table->symbolBucketHeads.Init(arena, 64);
        table->symbolBucketHeads.count = table->symbolBucketHeads.capacity;
        for (u32 i = 0; i < table->symbolBucketHeads.count; ++i) {
            table->symbolBucketHeads[i] = INVALID_INDEX;
        }
        table->variables.Init(arena, 32);
        table->functions.Init(arena, 32);
        table->genericFunctions.Init(arena, 16);
        table->attributes.Init(arena, 16);
        table->resources.Init(arena, 32);
        table->structs.Init(arena, 16);
        table->enums.Init(arena, 32);
        table->constraints.Init(arena, 16);
        table->scopeStartIndices.Init(arena, 16);
        table->scopeSerials.Init(arena, 16);
        table->evalConstants.Init(arena, 16);      // Initialize eval constants array
        table->evalFunctionIndices.Init(arena, 8); // Initialize eval function indices
        table->specializationRegistry.count = 0;   // Initialize specialization registry
        table->currentScope = 0;
        table->importedModules.Init(arena, 8);
        table->currentModuleIndex = INVALID_INDEX;
        table->inModuleScope = false;
        InitModules(table, arena);

        // Global scope starts at index 0
        table->scopeStartIndices.Push(arena, 0);
        table->scopeSerials.Push(arena, 0);
        table->nextScopeSerial = 1;
    }

    
    inline u32 SymbolBucket(const SymbolTableData* table, u32 hash) {
        // Mix the full string ID before masking: interned collision IDs and
        // reserved names need not have well-distributed low bits.
        hash ^= hash >> 16;
        hash *= 0x7feb352du;
        hash ^= hash >> 15;
        hash *= 0x846ca68bu;
        hash ^= hash >> 16;
        return hash & (table->symbolBucketHeads.count - 1);
    }

    // Candidates can have different full hashes; callers must check the name.
    inline u32 FirstSymbolInBucket(const SymbolTableData* table, u32 hash) {
        return table->symbolBucketHeads[SymbolBucket(table, hash)];
    }

    inline void GrowSymbolIndex(SymbolTableData* table) {
        const u32 bucketCount = table->symbolBucketHeads.count * 2;
        table->symbolBucketHeads.Init(table->arena, bucketCount);
        table->symbolBucketHeads.count = bucketCount;
        for (u32 i = 0; i < bucketCount; ++i) {
            table->symbolBucketHeads[i] = INVALID_INDEX;
        }
        // Rebuild oldest-first to preserve shadowing and scope-exit ordering.
        for (u32 i = 0; i < table->symbols.count; ++i) {
            const u32 bucket = SymbolBucket(table, table->symbols[i].name.nameHash);
            table->symbolPrevious[i] = table->symbolBucketHeads[bucket];
            table->symbolBucketHeads[bucket] = i;
        }
    }

    inline Symbol* LookupByHash(SymbolTableData* table, u32 hash) {
        for (u32 i = FirstSymbolInBucket(table, hash); i != INVALID_INDEX;
             i = table->symbolPrevious[i]) {
            if (table->symbols[i].name.nameHash == hash) {
                return &table->symbols[i];
            }
        }
        return nullptr;
    }

    inline u32 FindModuleByHash(SymbolTableData* table, u32 hash);

    inline const EnumData* ResolveModuleEnumData(const SymbolTableData* table, u32 moduleHash,
                                                 u32 enumHash) {
        std::string syntheticQualifiedName;
        syntheticQualifiedName.reserve(2 + 10 + 10);
        syntheticQualifiedName.append("m").append(std::to_string(moduleHash));
        syntheticQualifiedName.append("::");
        syntheticQualifiedName.append("e").append(std::to_string(enumHash));

        Symbol* enumSym = LookupByHash(const_cast<SymbolTableData*>(table),
                                       Utils::HashStr(syntheticQualifiedName.c_str()));
        if (enumSym && (enumSym->kind == SymbolKind::ENUM || enumSym->kind == SymbolKind::ENUM_SYMBOL)) {
            return &table->enums[enumSym->index];
        }

        u32 moduleIdx = FindModuleByHash(const_cast<SymbolTableData*>(table),
                                         moduleHash);
        if (moduleIdx == INVALID_INDEX) {
            return nullptr;
        }

        const ModuleData& mod = table->modules[moduleIdx];
        for (u32 i = 0; i < mod.enumIndices.count; i++) {
            u32 enumIdx = mod.enumIndices[i];
            if (enumIdx >= table->enums.count) continue;
            const EnumData& enumData = table->enums[enumIdx];
            if (enumData.name.nameHash == enumHash) {
                return &enumData;
            }
        }

        return nullptr;
    }

    inline const EnumData* ResolveEnumDataByHash(const SymbolTableData* table, u32 enumTypeHash,
                                                  bool allowQualified = true) {
        if (!table || enumTypeHash == 0) return nullptr;

        Symbol* enumSym = LookupByHash(const_cast<SymbolTableData*>(table), enumTypeHash);
        if (enumSym && (enumSym->kind == SymbolKind::ENUM || enumSym->kind == SymbolKind::ENUM_SYMBOL)) {
            return &table->enums[enumSym->index];
        }

        // Unqualified names that aren't aliases need no reverse lookup.
        if (!allowQualified) return nullptr;
        std::string qualifiedName = ReverseLookup::GetString(enumTypeHash);
        if (qualifiedName.rfind("<hash:", 0) == 0) {
            return nullptr;
        }

        size_t lastScope = qualifiedName.rfind("::");
        if (lastScope == std::string::npos) {
            return nullptr;
        }

        std::string moduleName = qualifiedName.substr(0, lastScope);
        std::string enumName = qualifiedName.substr(lastScope + 2);
        u32 moduleHash = Utils::HashStr(moduleName.c_str());
        u32 enumHash = Utils::HashStr(enumName.c_str());

        return ResolveModuleEnumData(table, moduleHash, enumHash);
    }

    inline u32 GetCoreTypeNameHash(CoreType type) {
        switch (type) {
            case CoreType::BOOL:   return TypeHashes::BOOL;
            case CoreType::INT:    return TypeHashes::INT;
            case CoreType::UINT:   return TypeHashes::UINT;
            case CoreType::FLOAT:  return TypeHashes::FLOAT;
            case CoreType::INT64:  return TypeHashes::INT64;
            case CoreType::UINT64: return TypeHashes::UINT64;
            case CoreType::DOUBLE: return TypeHashes::DOUBLE;
            case CoreType::INT2:   return TypeHashes::INT2;
            case CoreType::INT3:   return TypeHashes::INT3;
            case CoreType::INT4:   return TypeHashes::INT4;
            case CoreType::UINT2:  return TypeHashes::UINT2;
            case CoreType::UINT3:  return TypeHashes::UINT3;
            case CoreType::UINT4:  return TypeHashes::UINT4;
            case CoreType::FLOAT2: return TypeHashes::FLOAT2;
            case CoreType::FLOAT3: return TypeHashes::FLOAT3;
            case CoreType::FLOAT4: return TypeHashes::FLOAT4;
            case CoreType::INT64X2:  return TypeHashes::INT64X2;
            case CoreType::INT64X3:  return TypeHashes::INT64X3;
            case CoreType::INT64X4:  return TypeHashes::INT64X4;
            case CoreType::UINT64X2: return TypeHashes::UINT64X2;
            case CoreType::UINT64X3: return TypeHashes::UINT64X3;
            case CoreType::UINT64X4: return TypeHashes::UINT64X4;
            case CoreType::DOUBLE2:  return TypeHashes::DOUBLE2;
            case CoreType::DOUBLE3:  return TypeHashes::DOUBLE3;
            case CoreType::DOUBLE4:  return TypeHashes::DOUBLE4;
            case CoreType::MAT2:   return TypeHashes::MAT2;
            case CoreType::MAT3:   return TypeHashes::MAT3;
            case CoreType::MAT4:   return TypeHashes::MAT4;
            case CoreType::DMAT2:  return TypeHashes::DMAT2;
            case CoreType::DMAT3:  return TypeHashes::DMAT3;
            case CoreType::DMAT4:  return TypeHashes::DMAT4;
            default:               return 0;
        }
    }

    inline std::string FormatTypeInfo(const TypeInfo& typeInfo, u32 enumTypeHash = 0,
                                      const SymbolTableData* table = nullptr,
                                      const char* sourceBase = nullptr) {
        if (enumTypeHash != 0 && table) {
            if (const EnumData* enumData = ResolveEnumDataByHash(table, enumTypeHash)) {
                std::string qualifiedName = ReverseLookup::GetString(enumTypeHash);
                if (qualifiedName.rfind("<hash:", 0) != 0) {
                    return qualifiedName;
                }
                return enumData->name.ToString(sourceBase);
            }
        }

        u32 coreTypeHash = GetCoreTypeNameHash(typeInfo.coreType);
        if (coreTypeHash != 0) {
            return ReverseLookup::GetString(coreTypeHash);
        }

        if (typeInfo.customTypeHash != 0) {
            return ReverseLookup::GetString(typeInfo.customTypeHash);
        }

        return "invalid";
    }

    inline std::string FormatLiteralValue(const LiteralValue& value,
                                          const SymbolTableData* table = nullptr,
                                          const char* sourceBase = nullptr,
                                          u32 enumTypeHash = 0) {
        if (enumTypeHash != 0 && table) {
            if (const EnumData* enumData = ResolveEnumDataByHash(table, enumTypeHash)) {
                u32 rawValue = (value.type == LiteralValue::UINT)
                    ? value.uintValue
                    : static_cast<u32>(value.intValue);
                for (u32 i = 0; i < enumData->variants.count; i++) {
                    if (enumData->variants[i].value == rawValue) {
                        std::string variantName = ReverseLookup::GetString(enumData->variants[i].name.nameHash);
                        if (variantName.rfind("<hash:", 0) != 0) {
                            return variantName;
                        }
                        return enumData->variants[i].name.ToString(sourceBase);
                    }
                }
            }
        }

        switch (value.type) {
            case LiteralValue::BOOL:
                return value.boolValue ? "true" : "false";
            case LiteralValue::INT:
                return std::to_string(value.intValue);
            case LiteralValue::UINT:
                return std::to_string(value.uintValue);
            case LiteralValue::FLOAT: {
                char buf[64];
                snprintf(buf, sizeof(buf), "%.6g", value.floatValue);
                return buf;
            }
            case LiteralValue::STRING:
                return value.stringValue.ToString(sourceBase);
            default:
                return "<value>";
        }
    }

    inline Symbol* LookupResource(SymbolTableData* table, const ArenaString& name) {
        for (u32 i = FirstSymbolInBucket(table, name.nameHash); i != INVALID_INDEX;
             i = table->symbolPrevious[i]) {
            if (table->symbols[i].namespaceKind == NamespaceKind::RESOURCES &&
                table->symbols[i].name.nameHash == name.nameHash) {
                return &table->symbols[i];
            }
        }
        return nullptr;
    }

    inline u32 FindModuleByHash(SymbolTableData* table, u32 hash) {
        u32 slot = hash & (SymbolTableData::MODULE_HASH_TABLE_SIZE - 1);
        
        SymbolTableData::ModuleHashEntry* entry = &table->moduleHashTable[slot];
        
        // Check main slot
        if (entry->nameHash == hash && entry->moduleIndex != 0xFFFFFFFF) {
            return entry->moduleIndex;
        }
        
        // Check collision chain
        u32 chainIndex = entry->nextIndex;
        while (chainIndex != 0xFFFFFFFF && chainIndex < table->moduleHashChainUsed) {
            if (table->moduleHashChain[chainIndex] < table->modules.count) {
                u32 moduleIdx = table->moduleHashChain[chainIndex];
                if (table->moduleNameHashes[moduleIdx] == hash) {
                    return moduleIdx;
                }
            }
            // Move to next in chain
            chainIndex++;  
        }
        
        return INVALID_INDEX;
    }

    inline void CurrentAliasOwner(const SymbolTableData* table, NamespaceKind* ownerKind,
                                  u32* ownerModuleIndex) {
        bool moduleOwned = table && table->inModuleScope &&
                           table->currentModuleIndex != INVALID_INDEX;
        if (ownerKind) {
            *ownerKind = moduleOwned ? NamespaceKind::MODULE : NamespaceKind::GLOBAL;
        }
        if (ownerModuleIndex) {
            *ownerModuleIndex = moduleOwned ? table->currentModuleIndex : INVALID_INDEX;
        }
    }

    inline bool AliasOwnerMatches(NamespaceKind entryKind, u32 entryModuleIndex,
                                  NamespaceKind ownerKind, u32 ownerModuleIndex) {
        if (entryKind != ownerKind) {
            return false;
        }
        if (entryKind == NamespaceKind::MODULE) {
            return entryModuleIndex == ownerModuleIndex;
        }
        return true;
    }

    inline Symbol* FindSymbolInAliasScope(SymbolTableData* table, u32 nameHash,
                                          NamespaceKind ownerKind, u32 ownerModuleIndex) {
        for (u32 i = FirstSymbolInBucket(table, nameHash); i != INVALID_INDEX;
             i = table->symbolPrevious[i]) {
            Symbol& sym = table->symbols[i];
            if (sym.name.nameHash != nameHash || sym.namespaceKind != ownerKind) {
                continue;
            }
            if (ownerKind == NamespaceKind::MODULE && sym.moduleIndex != ownerModuleIndex) {
                continue;
            }
            return &sym;
        }
        return nullptr;
    }

    inline u32 FindModuleByAliasHashInScope(SymbolTableData* table, u32 aliasHash,
                                            NamespaceKind ownerKind, u32 ownerModuleIndex) {
        u32 slot = aliasHash & (SymbolTableData::MODULE_ALIAS_TABLE_SIZE - 1);
        for (u32 probe = 0; probe < SymbolTableData::MODULE_ALIAS_TABLE_SIZE; probe++) {
            SymbolTableData::ModuleAliasEntry& entry =
                table->moduleAliasTable[(slot + probe) &
                                        (SymbolTableData::MODULE_ALIAS_TABLE_SIZE - 1)];
            if (entry.moduleIndex == INVALID_INDEX) {
                return INVALID_INDEX;
            }
            if (entry.aliasHash == aliasHash &&
                AliasOwnerMatches(entry.ownerKind, entry.ownerModuleIndex,
                                  ownerKind, ownerModuleIndex)) {
                return entry.moduleIndex;
            }
        }
        return INVALID_INDEX;
    }

    inline u32 FindModuleByAliasHash(SymbolTableData* table, u32 aliasHash) {
        NamespaceKind ownerKind;
        u32 ownerModuleIndex;
        CurrentAliasOwner(table, &ownerKind, &ownerModuleIndex);
        return FindModuleByAliasHashInScope(table, aliasHash, ownerKind, ownerModuleIndex);
    }

    inline u32 ResolveModuleIndexByHashInScope(SymbolTableData* table, u32 moduleOrAliasHash,
                                               NamespaceKind ownerKind, u32 ownerModuleIndex) {
        u32 moduleIndex = FindModuleByHash(table, moduleOrAliasHash);
        if (moduleIndex != INVALID_INDEX) {
            return moduleIndex;
        }
        return FindModuleByAliasHashInScope(table, moduleOrAliasHash,
                                            ownerKind, ownerModuleIndex);
    }

    inline u32 ResolveModuleIndexByHash(SymbolTableData* table, u32 moduleOrAliasHash) {
        NamespaceKind ownerKind;
        u32 ownerModuleIndex;
        CurrentAliasOwner(table, &ownerKind, &ownerModuleIndex);
        return ResolveModuleIndexByHashInScope(table, moduleOrAliasHash,
                                               ownerKind, ownerModuleIndex);
    }

    inline u32 ResolveModuleNameHashInScope(SymbolTableData* table, u32 moduleOrAliasHash,
                                            NamespaceKind ownerKind, u32 ownerModuleIndex) {
        u32 moduleIndex = ResolveModuleIndexByHashInScope(table, moduleOrAliasHash,
                                                          ownerKind, ownerModuleIndex);
        if (moduleIndex != INVALID_INDEX && moduleIndex < table->moduleNameHashes.count) {
            return table->moduleNameHashes[moduleIndex];
        }
        return moduleOrAliasHash;
    }

    inline u32 ResolveModuleNameHash(SymbolTableData* table, u32 moduleOrAliasHash) {
        NamespaceKind ownerKind;
        u32 ownerModuleIndex;
        CurrentAliasOwner(table, &ownerKind, &ownerModuleIndex);
        return ResolveModuleNameHashInScope(table, moduleOrAliasHash,
                                            ownerKind, ownerModuleIndex);
    }

    inline ArenaString ResolveModuleNameInScope(SymbolTableData* table,
                                                const ArenaString& moduleOrAlias,
                                                NamespaceKind ownerKind,
                                                u32 ownerModuleIndex) {
        u32 moduleIndex = ResolveModuleIndexByHashInScope(table, moduleOrAlias.nameHash,
                                                          ownerKind, ownerModuleIndex);
        if (moduleIndex != INVALID_INDEX && moduleIndex < table->modules.count) {
            return table->modules[moduleIndex].name;
        }
        return moduleOrAlias;
    }

    inline ArenaString ResolveModuleName(SymbolTableData* table, const ArenaString& moduleOrAlias) {
        NamespaceKind ownerKind;
        u32 ownerModuleIndex;
        CurrentAliasOwner(table, &ownerKind, &ownerModuleIndex);
        return ResolveModuleNameInScope(table, moduleOrAlias, ownerKind, ownerModuleIndex);
    }

    inline SymbolTableData::TypeAliasEntry* FindTypeAliasEntryInScope(
        SymbolTableData* table, u32 aliasHash,
        NamespaceKind ownerKind, u32 ownerModuleIndex) {
        u32 slot = aliasHash & (SymbolTableData::TYPE_ALIAS_TABLE_SIZE - 1);
        for (u32 probe = 0; probe < SymbolTableData::TYPE_ALIAS_TABLE_SIZE; probe++) {
            SymbolTableData::TypeAliasEntry& entry =
                table->typeAliasTable[(slot + probe) &
                                      (SymbolTableData::TYPE_ALIAS_TABLE_SIZE - 1)];
            if (entry.aliasHash == 0) {
                return nullptr;
            }
            if (entry.aliasHash == aliasHash &&
                AliasOwnerMatches(entry.ownerKind, entry.ownerModuleIndex,
                                  ownerKind, ownerModuleIndex)) {
                return &entry;
            }
        }
        return nullptr;
    }

    inline const SymbolTableData::TypeAliasEntry* FindTypeAliasEntryInScope(
        const SymbolTableData* table, u32 aliasHash,
        NamespaceKind ownerKind, u32 ownerModuleIndex) {
        return FindTypeAliasEntryInScope(const_cast<SymbolTableData*>(table),
                                         aliasHash, ownerKind, ownerModuleIndex);
    }

    inline SymbolTableData::TypeAliasEntry* FindTypeAliasEntry(SymbolTableData* table,
                                                               u32 aliasHash) {
        NamespaceKind ownerKind;
        u32 ownerModuleIndex;
        CurrentAliasOwner(table, &ownerKind, &ownerModuleIndex);
        return FindTypeAliasEntryInScope(table, aliasHash, ownerKind, ownerModuleIndex);
    }

    inline const SymbolTableData::TypeAliasEntry* FindTypeAliasEntry(const SymbolTableData* table,
                                                                     u32 aliasHash) {
        return FindTypeAliasEntry(const_cast<SymbolTableData*>(table), aliasHash);
    }

    inline u32 ResolveTypeAliasHashInScope(const SymbolTableData* table, u32 typeHash,
                                           NamespaceKind ownerKind, u32 ownerModuleIndex) {
        u32 resolvedHash = typeHash;
        for (u32 depth = 0; depth < SymbolTableData::TYPE_ALIAS_TABLE_SIZE; depth++) {
            const SymbolTableData::TypeAliasEntry* entry =
                FindTypeAliasEntryInScope(table, resolvedHash,
                                          ownerKind, ownerModuleIndex);
            if (!entry || entry->targetHash == 0 || entry->targetHash == resolvedHash) {
                break;
            }
            resolvedHash = entry->targetHash;
        }
        return resolvedHash;
    }

    inline u32 ResolveTypeAliasHash(const SymbolTableData* table, u32 typeHash) {
        NamespaceKind ownerKind;
        u32 ownerModuleIndex;
        CurrentAliasOwner(table, &ownerKind, &ownerModuleIndex);
        return ResolveTypeAliasHashInScope(table, typeHash, ownerKind, ownerModuleIndex);
    }

    inline ArenaString ResolveTypeAliasTarget(const SymbolTableData* table,
                                              const ArenaString& typeName) {
        const SymbolTableData::TypeAliasEntry* entry =
            FindTypeAliasEntry(table, typeName.nameHash);
        if (entry && entry->targetHash != 0) {
            return entry->target;
        }
        return typeName;
    }

    inline bool RegisterModuleAlias(SymbolTableData* table, const ArenaString& alias,
                                    const ArenaString& moduleName, u32 moduleIndex) {
        NamespaceKind ownerKind;
        u32 ownerModuleIndex;
        CurrentAliasOwner(table, &ownerKind, &ownerModuleIndex);

        u32 existingModule = FindModuleByHash(table, alias.nameHash);
        if (existingModule != INVALID_INDEX) {
            return false;
        }
        if (FindTypeAliasEntryInScope(table, alias.nameHash,
                                      ownerKind, ownerModuleIndex) != nullptr) {
            return false;
        }
        if (FindSymbolInAliasScope(table, alias.nameHash,
                                   ownerKind, ownerModuleIndex) != nullptr) {
            return false;
        }

        u32 slot = alias.nameHash & (SymbolTableData::MODULE_ALIAS_TABLE_SIZE - 1);
        for (u32 probe = 0; probe < SymbolTableData::MODULE_ALIAS_TABLE_SIZE; probe++) {
            SymbolTableData::ModuleAliasEntry& entry =
                table->moduleAliasTable[(slot + probe) &
                                        (SymbolTableData::MODULE_ALIAS_TABLE_SIZE - 1)];
            if (entry.moduleIndex == INVALID_INDEX) {
                entry.alias = alias;
                entry.moduleName = moduleName;
                entry.aliasHash = alias.nameHash;
                entry.moduleNameHash = moduleName.nameHash;
                entry.moduleIndex = moduleIndex;
                entry.ownerKind = ownerKind;
                entry.ownerModuleIndex = ownerModuleIndex;
                return true;
            }
            if (entry.aliasHash == alias.nameHash &&
                AliasOwnerMatches(entry.ownerKind, entry.ownerModuleIndex,
                                  ownerKind, ownerModuleIndex)) {
                return false;
            }
        }
        return false;
    }

    inline bool RegisterTypeAlias(SymbolTableData* table, const ArenaString& alias,
                                  const ArenaString& target) {
        NamespaceKind ownerKind;
        u32 ownerModuleIndex;
        CurrentAliasOwner(table, &ownerKind, &ownerModuleIndex);

        if (alias.nameHash == 0 || target.nameHash == 0 ||
            alias.nameHash == target.nameHash) {
            return false;
        }
        for (u32 i = 0; i < TypeHashes::HASH_TABLE_SIZE; i++) {
            if (TypeHashes::HASH_TABLE[i].hash == alias.nameHash) {
                return false;
            }
        }
        if (FindModuleByHash(table, alias.nameHash) != INVALID_INDEX ||
            FindModuleByAliasHashInScope(table, alias.nameHash,
                                         ownerKind, ownerModuleIndex) != INVALID_INDEX ||
            FindSymbolInAliasScope(table, alias.nameHash,
                                   ownerKind, ownerModuleIndex) != nullptr) {
            return false;
        }

        u32 existingTarget = ResolveTypeAliasHashInScope(table, alias.nameHash,
                                                         ownerKind, ownerModuleIndex);
        if (existingTarget != alias.nameHash) {
            return false;
        }

        u32 slot = alias.nameHash & (SymbolTableData::TYPE_ALIAS_TABLE_SIZE - 1);
        for (u32 probe = 0; probe < SymbolTableData::TYPE_ALIAS_TABLE_SIZE; probe++) {
            SymbolTableData::TypeAliasEntry& entry =
                table->typeAliasTable[(slot + probe) &
                                      (SymbolTableData::TYPE_ALIAS_TABLE_SIZE - 1)];
            if (entry.aliasHash == 0) {
                entry.alias = alias;
                // Targets must already be declared. Keep the written chain in
                // the AST, and cache the final type here for every later use.
                entry.target = ResolveTypeAliasTarget(table, target);
                entry.aliasHash = alias.nameHash;
                entry.targetHash = entry.target.nameHash;
                entry.ownerKind = ownerKind;
                entry.ownerModuleIndex = ownerModuleIndex;
                return true;
            }
            if (entry.aliasHash == alias.nameHash &&
                AliasOwnerMatches(entry.ownerKind, entry.ownerModuleIndex,
                                  ownerKind, ownerModuleIndex)) {
                return false;
            }
        }
        return false;
    }
    
    // We keep the string version for convenience but have it use the hash version
    inline u32 FindModule(SymbolTableData* table, const ArenaString& moduleName) {
        return FindModuleByHash(table,moduleName.nameHash);
    }

    inline bool IsModuleImported(SymbolTableData* table, u32 moduleIndex) {
        for (u32 i = 0; i < table->importedModules.count; i++) {
            if (table->importedModules[i] == moduleIndex) {
                return true;
            }
        }
        return false;
    }

    inline void AddImportedModule(SymbolTableData* table, u32 moduleIndex) {
        if (!IsModuleImported(table, moduleIndex)) {
            table->importedModules.Push(table->arena, moduleIndex);
        }
    }

    inline u8 ShaderStageToBit(ShaderStage stage) {
        return 1 << static_cast<u8>(stage);
    }

    inline bool HasShaderStage(u8 stageFlags, ShaderStage stage) {
        return (stageFlags & ShaderStageToBit(stage)) != 0;
    }

    // Parse type name string to CoreType
    inline CoreType ParseTypeName(const std::string& typeName) {
        // Strip array suffix if present (e.g., "mat4[]" -> "mat4")
        std::string baseType = typeName;
        if (baseType.size() >= 2 && baseType.substr(baseType.size() - 2) == "[]") {
            baseType = baseType.substr(0, baseType.size() - 2);
        }

        if (baseType == "int") return CoreType::INT;
        if (baseType == "uint") return CoreType::UINT;
        if (baseType == "float") return CoreType::FLOAT;
        if (baseType == "int64") return CoreType::INT64;
        if (baseType == "uint64") return CoreType::UINT64;
        if (baseType == "double") return CoreType::DOUBLE;
        if (baseType == "float2") return CoreType::FLOAT2;
        if (baseType == "float3") return CoreType::FLOAT3;
        if (baseType == "float4") return CoreType::FLOAT4;
        if (baseType == "int2") return CoreType::INT2;
        if (baseType == "int3") return CoreType::INT3;
        if (baseType == "int4") return CoreType::INT4;
        if (baseType == "uint2") return CoreType::UINT2;
        if (baseType == "uint3") return CoreType::UINT3;
        if (baseType == "uint4") return CoreType::UINT4;
        if (baseType == "double2") return CoreType::DOUBLE2;
        if (baseType == "double3") return CoreType::DOUBLE3;
        if (baseType == "double4") return CoreType::DOUBLE4;
        if (baseType == "int64x2") return CoreType::INT64X2;
        if (baseType == "int64x3") return CoreType::INT64X3;
        if (baseType == "int64x4") return CoreType::INT64X4;
        if (baseType == "uint64x2") return CoreType::UINT64X2;
        if (baseType == "uint64x3") return CoreType::UINT64X3;
        if (baseType == "uint64x4") return CoreType::UINT64X4;
        if (baseType == "mat2") return CoreType::MAT2;
        if (baseType == "mat3") return CoreType::MAT3;
        if (baseType == "mat4") return CoreType::MAT4;
        if (baseType == "dmat2") return CoreType::DMAT2;
        if (baseType == "dmat3") return CoreType::DMAT3;
        if (baseType == "dmat4") return CoreType::DMAT4;
        if (baseType == "bool") return CoreType::BOOL;
        return CoreType::CUSTOM;  // Unknown type - treat as custom struct
    }

    inline void EnterScope(SymbolTableData* table) {
        table->currentScope++;
        table->scopeStartIndices.Push(table->arena, table->symbols.count);
        table->scopeSerials.Push(table->arena, table->nextScopeSerial++);
    }

    // True while the scope that was open at `level` with `serial` has not exited.
    inline bool IsScopeOpen(const SymbolTableData* table, u32 level, u32 serial) {
        return level <= table->currentScope && table->scopeSerials[level] == serial;
    }

    inline void ExitScope(SymbolTableData* table) {
        if (table->currentScope == 0) return;

        // Undo insertions in reverse order before truncating. This restores
        // outer bindings even when this scope caused the index to grow.
        u32 scopeStart = table->scopeStartIndices[table->currentScope];
        for (u32 i = table->symbols.count; i > scopeStart;) {
            --i;
            const u32 bucket = SymbolBucket(table, table->symbols[i].name.nameHash);
            assert(table->symbolBucketHeads[bucket] == i);
            table->symbolBucketHeads[bucket] = table->symbolPrevious[i];
        }
        table->symbols.count = scopeStart;
        table->symbolPrevious.count = scopeStart;
        table->scopeStartIndices.count--;  // Pop the scope start index
        table->scopeSerials.count--;
        table->currentScope--;
    }
    
    inline Symbol* AddSymbol(SymbolTableData* table, const ArenaString& name, 
        SymbolKind kind, NamespaceKind ns = NamespaceKind::GLOBAL, u32 moduleIndex = INVALID_INDEX) {
            if ((ns == NamespaceKind::GLOBAL || ns == NamespaceKind::MODULE) &&
                (FindTypeAliasEntryInScope(table, name.nameHash, ns, moduleIndex) != nullptr ||
                 FindModuleByAliasHashInScope(table, name.nameHash, ns, moduleIndex) != INVALID_INDEX)) {
                return nullptr;
            }

            // Check for duplicates in same namespace/module
            u32 scopeStart = table->scopeStartIndices[table->currentScope];
            for (u32 i = FirstSymbolInBucket(table, name.nameHash);
                 i != INVALID_INDEX && i >= scopeStart; i = table->symbolPrevious[i]) {
            Symbol& existing = table->symbols[i];
            if (existing.name.nameHash == name.nameHash &&
            existing.namespaceKind == ns &&
            existing.moduleIndex == moduleIndex) {
            if (existing.kind == SymbolKind::FUNCTION && kind == SymbolKind::FUNCTION) {
                continue;
            }
            return nullptr;  // Already exists
            }
            }

            Symbol sym;
            sym.name = name;
            sym.moduleIndex = moduleIndex;
            sym.namespaceKind = ns;
            sym.kind = kind;
            sym.scopeLevel = table->currentScope;
            sym.index = 0;

            // Assign type-specific index
            switch (kind) {

            case SymbolKind::VARIABLE:
            sym.index = table->variables.count;
            table->variables.Push(table->arena, VariableData{});
            break;

            case SymbolKind::FUNCTION:
            sym.index = table->functions.count;
            table->functions.Push(table->arena, FunctionData{});
            break;

            case SymbolKind::ATTRIBUTE:
            sym.index = table->attributes.count;
            table->attributes.Push(table->arena, AttributeData{});
            break;

            case SymbolKind::RESOURCE:
            sym.index = table->resources.count;
            table->resources.Push(table->arena, ResourceData{});
            break;

            case SymbolKind::ENUM_SYMBOL:
            case SymbolKind::ENUM:
            sym.index = table->enums.count;
            table->enums.Push(table->arena, EnumData{});
            break;

            case SymbolKind::CUSTOM_TYPE:
            // Allocate index in structs array - caller will fill in the data
            sym.index = table->structs.count;
            table->structs.Push(table->arena, StructData{});
            break;

            case SymbolKind::EVAL_CONSTANT:
            sym.index = table->evalConstants.count;
            table->evalConstants.Push(table->arena, LiteralValue{});
            break;

            case SymbolKind::PASS:
            case SymbolKind::RENDER_TARGET:
            case SymbolKind::BUFFER_GROUP:
            case SymbolKind::UNIFORM_BUFFER:
            case SymbolKind::SHADER_STAGE:
            case SymbolKind::EVAL_FUNCTION:
            case SymbolKind::GENERIC_FUNCTION:
            case SymbolKind::CONSTRAINT:
            break;
            }

            // Keep load at most one live symbol per bucket on average. Retain
            // capacity across scope exits to avoid repeated arena allocations.
            if (table->symbols.count == table->symbolBucketHeads.count) {
                GrowSymbolIndex(table);
            }
            const u32 symbolIndex = table->symbols.count;
            const u32 bucket = SymbolBucket(table, name.nameHash);
            table->symbols.Push(table->arena, sym);
            table->symbolPrevious.Push(table->arena, table->symbolBucketHeads[bucket]);
            table->symbolBucketHeads[bucket] = symbolIndex;
            return &table->symbols[table->symbols.count - 1];
    }
    
    inline Symbol* Lookup(SymbolTableData* table, const ArenaString& name) {
        return LookupByHash(table, name.nameHash);
    }

    inline Symbol* Lookup(SymbolTableData* table, const ArenaString& name,
        NamespaceKind ns = NamespaceKind::GLOBAL, u32 moduleIndex = INVALID_INDEX) {
            // Search from current scope outward
            for (u32 i = FirstSymbolInBucket(table, name.nameHash); i != INVALID_INDEX;
                 i = table->symbolPrevious[i]) {
                Symbol& sym = table->symbols[i];
                bool isMatch = sym.name == name && sym.namespaceKind == ns && (ns != NamespaceKind::MODULE || sym.moduleIndex == moduleIndex);
               
                if (isMatch) return &sym;
            }
            return nullptr;

    }

    // Generic lookup that checks all imported modules
    inline Symbol* LookupAny(SymbolTableData* table, const ArenaString& name) {
        if (table->inModuleScope) {
            // Parameters and block locals live in lexical scopes, even in
            // a module. Only fall back to a module member after checking
            // them. Pipeline globals must remain invisible in the module.
            if (table->currentScope) {
                Symbol* local = Lookup(table, name, NamespaceKind::GLOBAL);
                if (local && local->scopeLevel && local->kind == SymbolKind::VARIABLE)
                    return local;
            }
            return Lookup(table, name, NamespaceKind::MODULE, table->currentModuleIndex);
        }
        Symbol* sym = Lookup(table, name, NamespaceKind::GLOBAL);
        if (sym) return sym;
        for (u32 i = 0; i < table->importedModules.count; i++) {
            sym = Lookup(table, name, NamespaceKind::MODULE, table->importedModules[i]);
            if (sym) return sym;
        }
        return nullptr;
    }

    inline Symbol* LookupFunctionOverloadInNamespace(SymbolTableData* table, const ArenaString& name,
        const OverloadTypeMask* argMasks, u32 argCount, NamespaceKind ns, u32 moduleIndex) {
            for (u32 i = FirstSymbolInBucket(table, name.nameHash); i != INVALID_INDEX;
                 i = table->symbolPrevious[i]) {
                Symbol& sym = table->symbols[i];
                if (sym.kind != SymbolKind::FUNCTION) continue;
                if (sym.name.nameHash != name.nameHash) continue;
                if (sym.namespaceKind != ns) continue;
                if (ns == NamespaceKind::MODULE && sym.moduleIndex != moduleIndex) continue;

                const FunctionData& funcData = table->functions[sym.index];
                if (funcData.paramTypeMasks.count != argCount) continue;
                bool matches = true;
                for (u32 j = 0; j < argCount; j++) {
                    if (!OverloadMaskMatches(funcData.paramTypeMasks[j], argMasks[j])) {
                        matches = false;
                        break;
                    }
                }
                if (matches) {
                    return &sym;
                }
            }
            return nullptr;
    }

	    inline Symbol* LookupFunctionOverload(SymbolTableData* table, const ArenaString& name,
	        const OverloadTypeMask* argMasks, u32 argCount) {
            NamespaceKind currentNs = table->inModuleScope ?  NamespaceKind::MODULE : NamespaceKind::GLOBAL;
            u32 currentModule   = table->inModuleScope ? table->currentModuleIndex : INVALID_INDEX;

            Symbol* sym = LookupFunctionOverloadInNamespace(table, name, argMasks, argCount,
                currentNs, currentModule);
            if (sym) return sym;

            if (currentNs != NamespaceKind::MODULE) {
                for (u32 i = 0; i < table->importedModules.count; i++) {
                    u32 modIdx = table->importedModules[i];
                    sym = LookupFunctionOverloadInNamespace(table, name, argMasks, argCount,
                        NamespaceKind::MODULE, modIdx);
                    if (sym) return sym;
                }
            }

	            return nullptr;
	    }

	    inline bool FunctionSignatureMatches(const FunctionData& funcData,
	        const ArenaString& name, const OverloadTypeMask* argMasks, u32 argCount) {
	        if (funcData.name.nameHash != name.nameHash) return false;
	        if (funcData.paramTypeMasks.count != argCount) return false;
	        for (u32 j = 0; j < argCount; j++) {
	            if (!OverloadMaskMatches(funcData.paramTypeMasks[j], argMasks[j])) {
	                return false;
	            }
	        }
	        return true;
	    }

	    inline u32 LookupStructMethodIndex(const SymbolTableData* table,
	        const StructData* structData, const ArenaString& name,
	        const OverloadTypeMask* argMasks, u32 argCount, bool receiverIsConst,
	        bool* outFoundName = nullptr, bool* outFoundNonConstOnly = nullptr) {
	        if (outFoundName) *outFoundName = false;
	        if (outFoundNonConstOnly) *outFoundNonConstOnly = false;
	        if (!table || !structData) return INVALID_INDEX;

	        u32 constCandidate = INVALID_INDEX;
	        for (u32 i = 0; i < structData->methodIndices.count; i++) {
	            u32 funcIdx = structData->methodIndices[i];
	            if (funcIdx >= table->functions.count) continue;
	            const FunctionData& funcData = table->functions[funcIdx];
	            if (funcData.name.nameHash != name.nameHash) continue;
	            if (outFoundName) *outFoundName = true;
	            if (!FunctionSignatureMatches(funcData, name, argMasks, argCount)) {
	                continue;
	            }
	            if (funcData.isConstMethod) {
	                if (constCandidate == INVALID_INDEX) {
	                    constCandidate = funcIdx;
	                }
	                continue;
	            }
	            if (receiverIsConst) {
	                if (outFoundNonConstOnly) *outFoundNonConstOnly = true;
	                continue;
	            }
	            return funcIdx;
	        }

	        return constCandidate;
	    }
    
    inline bool ValidateResourceAccess(SymbolTableData* table, const ArenaString& resourceName, ShaderStage stage, [[maybe_unused]] const char* sourceBase = nullptr) {
        // Resources are registered with their short name in the RESOURCES namespace
        // The namespace disambiguates them from other symbols
        for (u32 i = FirstSymbolInBucket(table, resourceName.nameHash); i != INVALID_INDEX;
             i = table->symbolPrevious[i]) {
            Symbol& sym = table->symbols[i];
            if (sym.namespaceKind == NamespaceKind::RESOURCES &&
                sym.name.nameHash == resourceName.nameHash &&
                sym.kind == SymbolKind::RESOURCE) {

                const ResourceData& data = table->resources[sym.index];
                return HasShaderStage(data.stageFlags, stage);
            }
        }
        return false;
    }  

    inline Symbol* AddStruct(SymbolTableData* table, const ArenaString& name, 
        const StructData& data) {
        // Determine namespace based on current parsing context
        NamespaceKind ns = table->inModuleScope ? 
        NamespaceKind::MODULE : NamespaceKind::GLOBAL;

        u32 moduleIdx = table->inModuleScope ? 
        table->currentModuleIndex : INVALID_INDEX;

        Symbol* sym = AddSymbol(table, name, SymbolKind::CUSTOM_TYPE, ns, moduleIdx);
        if (sym) {
        sym->index = table->structs.count;
        table->structs.Push(table->arena, data);
        }
        return sym;
     }

    inline Symbol* AddResource(SymbolTableData* table, const ArenaString& name) {
        return AddSymbol(table, name, SymbolKind::RESOURCE, 
                        NamespaceKind::RESOURCES, INVALID_INDEX);
    }

    inline Symbol* AddAttribute(SymbolTableData* table, const ArenaString& name) {
        return AddSymbol(table, name, SymbolKind::ATTRIBUTE,
                        NamespaceKind::ATTRIBUTES, INVALID_INDEX);
    }

    inline u32 AddModule(SymbolTableData* table, const ArenaString& name) {
        u32 hash = name.nameHash;
        
        // Check if already exists
        if (FindModule(table, name) != INVALID_INDEX) {
            return INVALID_INDEX;
        }
        
        u32 moduleIndex = table->modules.count;
        
        // Add module data
        ModuleData module;
        module.name = name;
        module.functionIndices.Init(table->arena, 16);
        module.structIndices.Init(table->arena, 8);
        table->modules.Push(table->arena, module);
        table->moduleNameHashes.Push(table->arena, hash);
        
        // Insert into hash table
        u32 slot = hash & (SymbolTableData::MODULE_HASH_TABLE_SIZE - 1);
        
        if (table->moduleHashTable[slot].moduleIndex == 0xFFFFFFFF) {
            // Empty slot
            table->moduleHashTable[slot].nameHash = hash;
            table->moduleHashTable[slot].moduleIndex = moduleIndex;
            table->moduleHashTable[slot].nextIndex = 0xFFFFFFFF;
        } else {
            // Collision - add to chain
            u32 chainIndex = table->moduleHashChainUsed++;
            table->moduleHashChain[chainIndex] = moduleIndex;
            
            // Find end of chain
            while (table->moduleHashTable[slot].nextIndex != 0xFFFFFFFF) {
                slot = table->moduleHashTable[slot].nextIndex;
            }
            table->moduleHashTable[slot].nextIndex = chainIndex;
        }
        
        return moduleIndex;
    }
    
    inline Symbol* AddModuleFunction(SymbolTableData* table, const ArenaString& name, 
                                    const ArenaString& moduleName) {
        // Create qualified name: module::function (hash-only)
        std::string qualifiedName = std::string("<mod>::<fn>"); // placeholder for length
        qualifiedName = std::string("::"); // reset
        // We don't have source strings here; build a synthetic key using hashes to ensure uniqueness
        // Format: hash(module) + '::' + hash(name)
        qualifiedName.reserve(2 + 10 + 10);
        qualifiedName.append("m").append(std::to_string(moduleName.nameHash));
        qualifiedName.append("::");
        qualifiedName.append("f").append(std::to_string(name.nameHash));
        ArenaString fullName = ArenaString::MakeHashOnly(qualifiedName);
       
        Symbol* sym = AddSymbol(table, fullName, SymbolKind::FUNCTION);
        if (sym && table->currentModuleIndex != INVALID_INDEX) {
            table->modules[table->currentModuleIndex].functionIndices.Push(
                table->arena, sym->index);
        }
        return sym;
    }

    inline Symbol* AddModuleStruct(SymbolTableData* table, const ArenaString& name, const ArenaString& moduleName) {
        // Create qualified name: module::struct (hash-only)
        std::string qualifiedName;
        qualifiedName.reserve(2 + 10 + 10);
        qualifiedName.append("m").append(std::to_string(moduleName.nameHash));
        qualifiedName.append("::");
        qualifiedName.append("s").append(std::to_string(name.nameHash));
        ArenaString fullName = ArenaString::MakeHashOnly(qualifiedName);
        
        Symbol* sym = AddSymbol(table, fullName, SymbolKind::CUSTOM_TYPE);
        if (sym && table->currentModuleIndex != INVALID_INDEX) {
            table->modules[table->currentModuleIndex].structIndices.Push(
                table->arena, sym->index);
        }
        return sym;
    }
    
    inline Symbol* AddModuleEnum(SymbolTableData* table, const ArenaString& name, const ArenaString& moduleName) {
        // Create qualified name: module::enum (hash-only)
        std::string qualifiedName;
        qualifiedName.reserve(2 + 10 + 10);
        qualifiedName.append("m").append(std::to_string(moduleName.nameHash));
        qualifiedName.append("::");
        qualifiedName.append("e").append(std::to_string(name.nameHash));
        ArenaString fullName = ArenaString::MakeHashOnly(qualifiedName);
        
        Symbol* sym = AddSymbol(table, fullName, SymbolKind::ENUM);
        if (sym && table->currentModuleIndex != INVALID_INDEX) {
            table->modules[table->currentModuleIndex].enumIndices.Push(
                table->arena, sym->index);
        }
        return sym;
    }

    enum class AddConstraintResult {
        SUCCESS,
        DUPLICATE_IN_SCOPE,
        DUPLICATE_IN_MODULE,
        DUPLICATE_FROM_IMPORT
    };

    inline AddConstraintResult AddConstraint(SymbolTableData* table, ArenaString name, TypeMask allowedTypes, ArenaString* outConflictingModule = nullptr) {
        ArenaString finalName = name;
        u32 finalHash = name.nameHash;
        
        // If we're in a module scope, qualify the name
        if (table->inModuleScope && table->currentModuleIndex != INVALID_INDEX) {
            const ModuleData& currentModule = table->modules[table->currentModuleIndex];
            
            // Build qualified name: "ModuleName::ConstraintName"
            // We don't have access to source strings here; synthesize a stable combined key
            std::string qualifiedName;
            qualifiedName.reserve(2 + 10 + 10);
            qualifiedName.append("m").append(std::to_string(currentModule.name.nameHash));
            qualifiedName.append("::");
            qualifiedName.append("c").append(std::to_string(name.nameHash));
            finalName = ArenaString::MakeHashOnly(qualifiedName);
            
            finalHash = finalName.nameHash;
        }
        
        // Check for collision using the (possibly qualified) hash
        if (LookupByHash(table, finalHash)) {
            if (table->inModuleScope) {
                if (outConflictingModule) { *outConflictingModule = table->modules[table->currentModuleIndex].name; }
                return AddConstraintResult::DUPLICATE_IN_MODULE;
            } else {

                if (outConflictingModule) { *outConflictingModule = MakeFromLiteral("<global>"); }
                return AddConstraintResult::DUPLICATE_IN_SCOPE;
            }
        }
        
        ConstraintData constraintData;
        constraintData.name = finalName;
        constraintData.allowedTypes = allowedTypes;

        u32 constraintIndex = table->constraints.count;
        table->constraints.Push(table->arena, constraintData);

        // Register in symbol table for lookup
        Symbol* sym = AddSymbol(table, finalName, SymbolKind::CONSTRAINT);
        if (sym) {
            sym->index = constraintIndex;
        }

        return AddConstraintResult::SUCCESS; 
    }

    inline TypeMask LookupConstraint(SymbolTableData* table, const ArenaString& name) {
        u32 nameHash = name.nameHash;

        // Try direct lookup first (works for both qualified and local names)
        Symbol* sym = LookupByHash(table, nameHash);
        if (sym && sym->kind == SymbolKind::CONSTRAINT) {
            return table->constraints[sym->index].allowedTypes;
        }

        // If not found and we're NOT using qualified syntax,
        // try looking in imported modules
        // Without access to source strings here, skip qualified lookup by text

            for (u32 i = 0; i < table->importedModules.count; i++) {
                u32 moduleIdx = table->importedModules[i];
                // Compose a synthetic qualified hash using the same scheme as AddConstraint
                std::string qualifiedName;
                qualifiedName.reserve(2 + 10 + 10);
                qualifiedName.append("m").append(std::to_string(table->moduleNameHashes[moduleIdx]));
                qualifiedName.append("::");
                qualifiedName.append("c").append(std::to_string(nameHash));
                u32 qualifiedHash = Utils::HashStr(qualifiedName.c_str());
                sym = LookupByHash(table, qualifiedHash);
                if (sym && sym->kind == SymbolKind::CONSTRAINT) {
                    return table->constraints[sym->index].allowedTypes;
                }
            }

        return 0;  // Not found
    }

    //---------------------------- Generic Functions ----------------------------------//

    // Check if a type name refers to a constraint (returns mask) or concrete type (returns 0)
    inline TypeMask GetConstraintMaskForTypeName(SymbolTableData* table, const ArenaString& typeName) {
        // First check if it's a known constraint
        TypeMask mask = LookupConstraint(table, typeName);
        if (mask != 0) return mask;

        // Check if it's a single uppercase letter (T, U, V, etc.) - pure generic
        // For now, we don't support pure generics without constraints
        // They would need body analysis to infer constraints

        return 0;  // Concrete type
    }

    // Add a generic function to the symbol table
    inline u32 AddGenericFunction(SymbolTableData* table, const GenericFunctionData& data) {
        u32 index = table->genericFunctions.count;
        table->genericFunctions.Push(table->arena, data);
        return index;
    }

    // Find a generic function by name hash
    inline GenericFunctionData* FindGenericFunction(SymbolTableData* table, u32 nameHash) {
        for (u32 i = 0; i < table->genericFunctions.count; i++) {
            if (table->genericFunctions[i].nameHash == nameHash) {
                return &table->genericFunctions[i];
            }
        }
        return nullptr;
    }

    // Find a generic function that matches the given argument types
    // Returns the generic function data if found and all constraints are satisfied
    inline GenericFunctionData* FindMatchingGenericFunction(
        SymbolTableData* table,
        u32 nameHash,
        const CoreType* argTypes,
        u32 argCount,
        const bool* argIsPointer = nullptr  // argTypes then name the pointees
    ) {
        for (u32 i = 0; i < table->genericFunctions.count; i++) {
            GenericFunctionData& gfn = table->genericFunctions[i];
            if (gfn.nameHash != nameHash) continue;
            if (gfn.parameters.count != argCount) continue;

            // Check if all constrained parameters are satisfied
            bool allSatisfied = true;
            for (u32 j = 0; j < argCount; j++) {
                bool isPointer = argIsPointer && argIsPointer[j];
                if (gfn.parameters[j].isPointer != isPointer) {
                    allSatisfied = false;
                    break;
                }
                if (gfn.parameters[j].isConstrained) {
                    if (!GenericFunctionData::TypeSatisfiesConstraint(
                            argTypes[j], gfn.parameters[j].constraintMask)) {
                        allSatisfied = false;
                        break;
                    }
                }
            }

            if (allSatisfied) {
                return &gfn;
            }
        }
        return nullptr;
    }

    // Build mangled name for a specialization: "funcname$type1$type2"
    inline std::string MangleSpecializationName(
        const ArenaString& baseName,
        const CoreType* types,
        const bool* isConstrained,
        u32 paramCount,
        const bool* isPointer = nullptr
    ) {
        std::string result;
        result.reserve(64);

        // We only have the hash, so use that for the base
        result.append("gfn_").append(std::to_string(baseName.nameHash));

        for (u32 i = 0; i < paramCount; i++) {
            if (isConstrained[i]) {
                result.append("$");
                result.append(std::to_string(static_cast<u32>(types[i])));
            }
            if (isPointer && isPointer[i]) {
                result.append("^").append(std::to_string(i));
            }
        }

        return result;
    }
}


}
