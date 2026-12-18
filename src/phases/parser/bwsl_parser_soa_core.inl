// Part of bwsl_parser_soa.cpp. Include from that file only.
// Core helpers, token navigation, diagnostics, and primitive parser utilities.
#pragma once
#include "bwsl_parser_soa.cpp"

namespace BWSL {

namespace {

static std::string StripFixedArraySuffixes(const std::string& typeName) {
    std::string base = typeName;
    while (!base.empty() && base.back() == ']') {
        size_t left = base.rfind('[');
        if (left == std::string::npos) break;
        bool digitsOnly = true;
        for (size_t i = left + 1; i + 1 < base.size(); i++) {
            if (!std::isdigit(static_cast<unsigned char>(base[i]))) {
                digitsOnly = false;
                break;
            }
        }
        if (!digitsOnly) break;
        base.erase(left);
    }
    return base;
}

// Returns the trailing fixed-array element count of a type spelling such as
// "float4[8]", or 0 when the type has no (single-dimension) array suffix.
static u32 ExtractFixedArraySize(const std::string& typeName) {
    if (typeName.empty() || typeName.back() != ']') return 0;
    size_t left = typeName.rfind('[');
    if (left == std::string::npos || left + 2 > typeName.size()) return 0;
    u32 size = 0;
    for (size_t i = left + 1; i + 1 < typeName.size(); i++) {
        if (!std::isdigit(static_cast<unsigned char>(typeName[i]))) return 0;
        size = size * 10 + static_cast<u32>(typeName[i] - '0');
    }
    return size;
}

static bool StartsWith(std::string_view value, std::string_view prefix) {
    return value.size() >= prefix.size() && value.substr(0, prefix.size()) == prefix;
}

static bool IsIdentifierName(std::string_view value) {
    if (value.empty()) return false;
    unsigned char first = static_cast<unsigned char>(value.front());
    if (!std::isalpha(first) && value.front() != '_') return false;

    for (char ch : value.substr(1)) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (!std::isalnum(c) && ch != '_') return false;
    }
    return true;
}

static std::string ParseInnerResourceType(std::string_view typeName, std::string_view prefix) {
    if (!StartsWith(typeName, prefix) || typeName.size() <= prefix.size() + 1 || typeName.back() != '>') {
        return {};
    }
    return std::string(typeName.substr(prefix.size(), typeName.size() - prefix.size() - 1));
}

// Type of a folded module constant (EVAL_CONSTANT symbol).
static TypeInfo MakeTypeInfoForConstant(const LiteralValue& value) {
    switch (value.type) {
        case LiteralValue::FLOAT:  return TYPE_INFO(CoreType::FLOAT,  1, 0);
        case LiteralValue::INT:    return TYPE_INFO(CoreType::INT,    1, 0);
        case LiteralValue::UINT:   return TYPE_INFO(CoreType::UINT,   1, 0);
        case LiteralValue::BOOL:   return TYPE_INFO(CoreType::BOOL,   1, 0);
        case LiteralValue::FLOAT2: return TYPE_INFO(CoreType::FLOAT2, 2, 0);
        case LiteralValue::FLOAT3: return TYPE_INFO(CoreType::FLOAT3, 3, 0);
        case LiteralValue::FLOAT4: return TYPE_INFO(CoreType::FLOAT4, 4, 0);
        case LiteralValue::INT2:   return TYPE_INFO(CoreType::INT2,   2, 0);
        case LiteralValue::INT3:   return TYPE_INFO(CoreType::INT3,   3, 0);
        case LiteralValue::INT4:   return TYPE_INFO(CoreType::INT4,   4, 0);
        case LiteralValue::UINT2:  return TYPE_INFO(CoreType::UINT2,  2, 0);
        case LiteralValue::UINT3:  return TYPE_INFO(CoreType::UINT3,  3, 0);
        case LiteralValue::UINT4:  return TYPE_INFO(CoreType::UINT4,  4, 0);
        default:                   return TYPE_INFO(CoreType::INVALID, 0, 0);
    }
}

static TypeInfo MakeTypeInfoForCoreType(CoreType coreType) {
    switch (coreType) {
        case CoreType::BOOL:   return TYPE_INFO(CoreType::BOOL,   1, false);
        case CoreType::INT:    return TYPE_INFO(CoreType::INT,    1, false);
        case CoreType::UINT:   return TYPE_INFO(CoreType::UINT,   1, false);
        case CoreType::FLOAT:  return TYPE_INFO(CoreType::FLOAT,  1, false);
        case CoreType::INT64:  return TYPE_INFO(CoreType::INT64,  1, false);
        case CoreType::UINT64: return TYPE_INFO(CoreType::UINT64, 1, false);
        case CoreType::DOUBLE: return TYPE_INFO(CoreType::DOUBLE, 1, false);
        case CoreType::BOOL2:  return TYPE_INFO(CoreType::BOOL2,  2, true);
        case CoreType::BOOL3:  return TYPE_INFO(CoreType::BOOL3,  3, true);
        case CoreType::BOOL4:  return TYPE_INFO(CoreType::BOOL4,  4, true);
        case CoreType::INT2:   return TYPE_INFO(CoreType::INT2,   2, true);
        case CoreType::INT3:   return TYPE_INFO(CoreType::INT3,   3, true);
        case CoreType::INT4:   return TYPE_INFO(CoreType::INT4,   4, true);
        case CoreType::UINT2:  return TYPE_INFO(CoreType::UINT2,  2, true);
        case CoreType::UINT3:  return TYPE_INFO(CoreType::UINT3,  3, true);
        case CoreType::UINT4:  return TYPE_INFO(CoreType::UINT4,  4, true);
        case CoreType::FLOAT2: return TYPE_INFO(CoreType::FLOAT2, 2, true);
        case CoreType::FLOAT3: return TYPE_INFO(CoreType::FLOAT3, 3, true);
        case CoreType::FLOAT4: return TYPE_INFO(CoreType::FLOAT4, 4, true);
        case CoreType::INT64X2:  return TYPE_INFO(CoreType::INT64X2,  2, true);
        case CoreType::INT64X3:  return TYPE_INFO(CoreType::INT64X3,  3, true);
        case CoreType::INT64X4:  return TYPE_INFO(CoreType::INT64X4,  4, true);
        case CoreType::UINT64X2: return TYPE_INFO(CoreType::UINT64X2, 2, true);
        case CoreType::UINT64X3: return TYPE_INFO(CoreType::UINT64X3, 3, true);
        case CoreType::UINT64X4: return TYPE_INFO(CoreType::UINT64X4, 4, true);
        case CoreType::DOUBLE2:  return TYPE_INFO(CoreType::DOUBLE2,  2, true);
        case CoreType::DOUBLE3:  return TYPE_INFO(CoreType::DOUBLE3,  3, true);
        case CoreType::DOUBLE4:  return TYPE_INFO(CoreType::DOUBLE4,  4, true);
        case CoreType::MAT2:   return TYPE_INFO(CoreType::MAT2,   4, true);
        case CoreType::MAT3:   return TYPE_INFO(CoreType::MAT3,   9, true);
        case CoreType::MAT4:   return TYPE_INFO(CoreType::MAT4,   16, true);
        case CoreType::DMAT2:  return TYPE_INFO(CoreType::DMAT2,  4, true);
        case CoreType::DMAT3:  return TYPE_INFO(CoreType::DMAT3,  9, true);
        case CoreType::DMAT4:  return TYPE_INFO(CoreType::DMAT4,  16, true);
        case CoreType::TEXTURE2D:      return TYPE_INFO(CoreType::TEXTURE2D,      0, false);
        case CoreType::TEXTURE3D:      return TYPE_INFO(CoreType::TEXTURE3D,      0, false);
        case CoreType::TEXTURECUBE:    return TYPE_INFO(CoreType::TEXTURECUBE,    0, false);
        case CoreType::TEXTURE2DARRAY: return TYPE_INFO(CoreType::TEXTURE2DARRAY, 0, false);
        case CoreType::SAMPLER:        return TYPE_INFO(CoreType::SAMPLER,        0, false);
        case CoreType::CBUFFER:        return TYPE_INFO(CoreType::CBUFFER,        0, false);
        case CoreType::BUFFER:         return TYPE_INFO(CoreType::BUFFER,         0, false);
        default:
            return TYPE_INFO(CoreType::INVALID, 0, false);
    }
}

static TypeInfo MakeCustomTypeInfo(SymbolTableData* table, u32 typeHash) {
    if (typeHash == 0) {
        return TYPE_INFO(CoreType::INVALID, 0, false);
    }

    Symbol* sym = SymbolTable::LookupByHash(table, typeHash);
    if (sym && sym->kind == SymbolKind::CUSTOM_TYPE) {
        const StructData& structData = table->structs[sym->index];
        return TypeInfo{
            CoreType::CUSTOM,
            static_cast<u8>(structData.fields.count),
            structData.isIndexable,
            0,
            structData.name.nameHash,
            0,
            0
        };
    }

    return TypeInfo{CoreType::CUSTOM, 1, 0, 0, typeHash, 0, 0};
}

static CoreType ResolveResourceCoreType(const TypeInfo& resolvedType,
                                        const std::string& baseType) {
    if (resolvedType.coreType != CoreType::INVALID &&
        resolvedType.coreType != CoreType::VOID) {
        return resolvedType.coreType;
    }
    return SymbolTable::ParseTypeName(baseType);
}

static u32 ResolveResourceStructHash(const TypeInfo& resolvedType,
                                     CoreType coreType,
                                     const std::string& baseType) {
    if (coreType == CoreType::CUSTOM || coreType == CoreType::ENUM) {
        if (resolvedType.customTypeHash != 0) {
            return resolvedType.customTypeHash;
        }
        return Utils::HashStr(baseType.c_str());
    }
    return 0;
}

static TypeInfo MakeTypeInfoForResource(SymbolTableData* table, const ResourceData& data) {
    CoreType coreType = static_cast<CoreType>(data.coreType);

    switch (data.type) {
        case ResourceBinding::Texture:
            if (coreType == CoreType::INVALID) {
                coreType = data.isArrayTexture ? CoreType::TEXTURE2DARRAY
                         : data.isCubemapTexture ? CoreType::TEXTURECUBE
                         : CoreType::TEXTURE2D;
            }
            return MakeTypeInfoForCoreType(coreType);

        case ResourceBinding::Sampler:
            return MakeTypeInfoForCoreType(CoreType::SAMPLER);

        case ResourceBinding::UniformBuffer: {
            if (data.structTypeHash != 0 || coreType == CoreType::CUSTOM) {
                u32 typeHash = data.structTypeHash != 0 ? data.structTypeHash : data.typeName.nameHash;
                return MakeCustomTypeInfo(table, typeHash);
            }
            return MakeTypeInfoForCoreType(coreType);
        }

        case ResourceBinding::StorageBuffer: {
            TypeInfo elementType = TYPE_INFO(CoreType::INVALID, 0, false);
            if (data.structTypeHash != 0 || coreType == CoreType::CUSTOM) {
                u32 typeHash = data.structTypeHash != 0 ? data.structTypeHash : data.typeName.nameHash;
                elementType = MakeCustomTypeInfo(table, typeHash);
            } else {
                elementType = MakeTypeInfoForCoreType(coreType);
            }

            if (elementType.coreType == CoreType::INVALID) {
                return elementType;
            }

            elementType.arrayDimensions = elementType.arrayDimensions > 0 ? elementType.arrayDimensions : 1;
            if (elementType.arrayStride == 0) {
                elementType.arrayStride = static_cast<u32>(elementType.componentCount ? elementType.componentCount : 1) * 4u;
            }
            return elementType;
        }

        case ResourceBinding::StorageImage:
            return MakeTypeInfoForCoreType(CoreType::TEXTURE2D);

        default:
            return TYPE_INFO(CoreType::INVALID, 0, false);
    }
}

// Consume the entire token and report failure separately from the valid zero
// value. Integers have a 32-bit payload; leading zeroes remain decimal.
inline bool TryParseU32(std::string_view text, u32* outValue) {
    if (!text.empty() && (text.back() == 'u' || text.back() == 'U'))
        text.remove_suffix(1);
    u32 base = 10;
    if (text.size() >= 2 && text[0] == '0') {
        if (text[1] == 'x' || text[1] == 'X') {
            base = 16;
            text.remove_prefix(2);
        } else if (text[1] == 'b' || text[1] == 'B') {
            base = 2;
            text.remove_prefix(2);
        }
    }
    if (text.empty()) return false;
    u32 value = 0;
    for (char c : text) {
        u32 digit = c >= '0' && c <= '9' ? static_cast<u32>(c - '0') :
                    c >= 'a' && c <= 'f' ? static_cast<u32>(c - 'a' + 10) :
                    c >= 'A' && c <= 'F' ? static_cast<u32>(c - 'A' + 10) : 16u;
        if (digit >= base || value > (UINT32_MAX - digit) / base) return false;
        value = value * base + digit;
    }
    *outValue = value;
    return true;
}

inline bool TryParseFloat(std::string_view text, float* outValue) {
    if (!text.empty() && (text.back() == 'f' || text.back() == 'F'))
        text.remove_suffix(1);
    if (text.empty()) return false;
    std::string terminated(text);
    char* end = nullptr;
    float value = std::strtof(terminated.c_str(), &end);
    if (end != terminated.c_str() + terminated.size() ||
        !std::isfinite(value)) return false;
    *outValue = value;
    return true;
}

} // namespace

void Parser::RegisterParsedResource(const std::string& resourceName,
                                    const std::string& typeName,
                                    u32 bindingIndex,
                                    const DeclaredBounds* bounds) {
    ArenaString resourceArena = ArenaString::MakeHashOnly(resourceName);
    Symbol* sym = SymbolTable::AddResource(&symbolTable, resourceArena);
    if (!sym) {
        sym = SymbolTable::LookupResource(&symbolTable, resourceArena);
        if (!sym || sym->kind != SymbolKind::RESOURCE) return;
    }

    ReverseLookup::Register(resourceArena.nameHash, resourceName.c_str());

    ResourceData& data = symbolTable.resources[sym->index];
    data = ResourceData{};
    data.bindingIndex = bindingIndex;
    data.stageFlags = SymbolTable::ShaderStageToBit(ShaderStage::Vertex) |
                      SymbolTable::ShaderStageToBit(ShaderStage::Fragment) |
                      SymbolTable::ShaderStageToBit(ShaderStage::Compute);
    data.typeName = ArenaString::MakeHashOnly(typeName);
    ReverseLookup::Register(data.typeName.nameHash, typeName.c_str());

    if (typeName == "sampler") {
        data.type = ResourceBinding::Sampler;
        data.coreType = static_cast<u8>(CoreType::SAMPLER);
        return;
    }
    // Textures may be declared as fixed arrays ("texture2D[4]"); elements
    // are indexed with a constant or dynamic index in shader code.
    const std::string textureBase = StripFixedArraySuffixes(typeName);
    const u32 textureArraySize = textureBase.size() != typeName.size() ? ExtractFixedArraySize(typeName) : 0;
    if (textureBase == "texture2D") {
        data.type = ResourceBinding::Texture;
        data.coreType = static_cast<u8>(CoreType::TEXTURE2D);
        data.arraySize = textureArraySize;
        return;
    }
    if (textureBase == "texture3D") {
        data.type = ResourceBinding::Texture;
        data.coreType = static_cast<u8>(CoreType::TEXTURE3D);
        data.arraySize = textureArraySize;
        return;
    }
    if (textureBase == "textureCube") {
        data.type = ResourceBinding::Texture;
        data.coreType = static_cast<u8>(CoreType::TEXTURECUBE);
        data.isCubemapTexture = true;
        data.arraySize = textureArraySize;
        return;
    }
    if (textureBase == "texture2DArray") {
        data.type = ResourceBinding::Texture;
        data.coreType = static_cast<u8>(CoreType::TEXTURE2DARRAY);
        data.isArrayTexture = true;
        data.arraySize = textureArraySize;
        return;
    }
    if (typeName == "image2D") {
        data.type = ResourceBinding::StorageImage;
        data.coreType = static_cast<u8>(CoreType::TEXTURE2D);
        return;
    }

    std::string innerType = ParseInnerResourceType(typeName, "buffer<");
    if (!innerType.empty()) {
        data.type = ResourceBinding::StorageBuffer;
        data.typeName = ArenaString::MakeHashOnly(innerType);
        ReverseLookup::Register(data.typeName.nameHash, innerType.c_str());
        std::string baseType = StripFixedArraySuffixes(innerType);
        TypeInfo resolvedType = ResolveType(baseType);
        CoreType coreType = ResolveResourceCoreType(resolvedType, baseType);
        data.coreType = static_cast<u8>(coreType);
        data.structTypeHash = ResolveResourceStructHash(resolvedType, coreType, baseType);
        return;
    }

    innerType = ParseInnerResourceType(typeName, "cbuffer<");
    if (!innerType.empty()) {
        data.type = ResourceBinding::UniformBuffer;
        data.typeName = ArenaString::MakeHashOnly(innerType);
        ReverseLookup::Register(data.typeName.nameHash, innerType.c_str());
        std::string baseType = StripFixedArraySuffixes(innerType);
        TypeInfo resolvedType = ResolveType(baseType);
        CoreType coreType = ResolveResourceCoreType(resolvedType, baseType);
        data.coreType = static_cast<u8>(coreType);
        data.structTypeHash = ResolveResourceStructHash(resolvedType, coreType, baseType);
        return;
    }

    data.type = ResourceBinding::UniformBuffer;
    std::string baseType = StripFixedArraySuffixes(typeName);
    TypeInfo resolvedType = ResolveType(baseType);
    CoreType coreType = ResolveResourceCoreType(resolvedType, baseType);
    data.coreType = static_cast<u8>(coreType);
    data.arraySize = ExtractFixedArraySize(typeName);
    data.structTypeHash = ResolveResourceStructHash(resolvedType, coreType, baseType);
    data.bounds = bounds;
}

// Plan pipeline-wide identities before independently lowering its stages.
void Parser::FinalizeParsedResourceBindings(NodeRef pipeline, u32 firstMemberAccess, u32 firstFunctionCall) {
    const auto& declarations = ast->GetPipeline(pipeline).resources;
    // Vulkan/SPIR-V external storage has no bool representation. Reject the
    // source declaration (including nested fields) before it becomes an
    // invalid uniform/storage block; local bool values remain supported.
    std::vector<u32> visitingTypes;
    auto containsBool = [&](auto&& self, CoreType type, u32 hash) -> bool {
        if (type == CoreType::BOOL || type == CoreType::BOOL2 ||
            type == CoreType::BOOL3 || type == CoreType::BOOL4) return true;
        if (!hash || std::find(visitingTypes.begin(), visitingTypes.end(), hash) != visitingTypes.end()) return false;
        visitingTypes.push_back(hash);
        bool found = false;
        const Symbol* symbol = SymbolTable::LookupByHash(&symbolTable, hash);
        const StructData* structure = nullptr;
        if (symbol && symbol->kind == SymbolKind::CUSTOM_TYPE && symbol->index < symbolTable.structs.count)
            structure = &symbolTable.structs[symbol->index];
        if (!structure) structure = g_customTypes.LookupType(hash);
        if (structure) {
            for (u32 i = 0; i < structure->fields.count && !found; ++i) {
                const auto& field = structure->fields[i];
                found = self(self, field.type.coreType, field.type.customTypeHash);
            }
        } else if (const auto* enumeration = SymbolTable::ResolveEnumDataByHash(&symbolTable, hash)) {
            for (u32 i = 0; i < enumeration->variants.count && !found; ++i) {
                const auto& variant = enumeration->variants[i];
                for (u32 j = 0; j < variant.associatedTypes.count && !found; ++j)
                    found = self(self, variant.associatedTypes[j],
                                 j < variant.associatedTypeHashes.count ? variant.associatedTypeHashes[j] : 0);
            }
        }
        visitingTypes.pop_back();
        return found;
    };
    auto declarationToken = [&](NodeRef declaration) {
        const u32 line = ast->GetLine(declaration), column = ast->GetColumn(declaration);
        for (TokenRef token = 0; token < stream->Count(); ++token) {
            auto location = getLocation(stream->GetOffset(token));
            if (location.line == line && location.column == column) return token;
        }
        return previous;
    };
    std::vector<ResourceData*> resources;
    std::vector<NodeRef> resourceDecls;
    std::vector<u32> hashes;
    std::vector<bool> referenced;
    for (u32 i = 0; i < declarations.count; ++i) {
        const auto& declaration = ast->GetResourceDecl(declarations[i]);
        Symbol* symbol = SymbolTable::LookupResource(&symbolTable, declaration.name);
        if (!symbol || symbol->index >= symbolTable.resources.count) continue;
        auto* resource = &symbolTable.resources[symbol->index];
        if ((resource->type == ResourceBinding::UniformBuffer || resource->type == ResourceBinding::StorageBuffer) &&
            containsBool(containsBool, static_cast<CoreType>(resource->coreType), resource->structTypeHash)) {
            std::string message = "External resource '" + declaration.name.ToString(sourceBase()) +
                "' contains bool storage, which is unsupported; use uint fields and compare them with 0u in shader code";
            ErrorAt(declarationToken(declarations[i]), message);
        }
        resources.push_back(resource);
        resourceDecls.push_back(declarations[i]);
        hashes.push_back(declaration.name.nameHash);
        referenced.push_back(false);
    }
    // A declaration's slot is the number of slots declared before it, as
    // each texture array element takes one (GetResourceSlotCount).
    u32 slotCount = 0;
    const bool hasTextureArray = std::any_of(resources.begin(), resources.end(),
        [](const ResourceData* r) { return GetResourceSlotCount(*r) > 1; });
    for (ResourceData* resource : resources) {
        if (hasTextureArray) resource->bindingIndex = slotCount;
        slotCount += GetResourceSlotCount(*resource);
    }
    auto resourceIndex = [&](NodeRef node) -> int {
        if (!node.IsNull() && node.Type() == ASTNodeType::ARRAY_ACCESS)
            node = ast->GetArrayAccess(node).array;  // texture array element
        if (node.IsNull() || node.Type() != ASTNodeType::MEMBER_ACCESS) return -1;
        const auto& access = ast->GetMemberAccess(node);
        if (access.object.IsNull() || access.object.Type() != ASTNodeType::IDENTIFIER ||
            ast->GetIdentifier(access.object).identifierKind != SpecialIdentifier::RESOURCES) return -1;
        for (size_t i = 0; i < hashes.size(); ++i)
            if (hashes[i] == access.member.nameHash) return static_cast<int>(i);
        return -1;
    };
    for (u32 i = firstMemberAccess; i < ast->memberAccesses.count; ++i) {
        const auto& access = ast->memberAccesses[i];
        if (access.object.IsNull() || access.object.Type() != ASTNodeType::IDENTIFIER ||
            ast->GetIdentifier(access.object).identifierKind != SpecialIdentifier::RESOURCES) continue;
        for (size_t j = 0; j < hashes.size(); ++j)
            if (hashes[j] == access.member.nameHash) referenced[j] = true;
    }
    std::vector<std::pair<int, int>> pairs;
    const size_t samplerCount = std::count_if(resources.begin(), resources.end(), [](const ResourceData* r) {
        return r->type == ResourceBinding::Sampler;
    });
    for (u32 i = firstFunctionCall; i < ast->functionCalls.count; ++i) {
        const auto& call = ast->functionCalls[i];
        if (call.arguments.count < 1) continue;
        if (!(call.flags & FunctionCallFlags::IS_INTRINSIC) && samplerCount > 1) {
            for (u32 argument = 0; argument < call.arguments.count; ++argument) {
                int index = resourceIndex(call.arguments[argument]);
                if (index >= 0 && resources[index]->type == ResourceBinding::Texture)
                    resources[index]->separateSampler = true;
            }
            continue;
        }
        int texture = resourceIndex(call.arguments[0]);
        if (texture < 0 || resources[texture]->type != ResourceBinding::Texture) continue;
        if (call.flags & FunctionCallFlags::IS_INTRINSIC) {
            int sampler = call.arguments.count > 1 ? resourceIndex(call.arguments[1]) : -1;
            if (sampler >= 0 && resources[sampler]->type == ResourceBinding::Sampler)
                pairs.emplace_back(texture, sampler);
        }
    }
    for (const auto& a : pairs) for (const auto& b : pairs) {
        if ((a.first == b.first && a.second != b.second) ||
            (a.second == b.second && a.first != b.first)) {
            resources[a.first]->separateSampler = true;
            resources[a.second]->separateSampler = true;
            resources[b.first]->separateSampler = true;
            resources[b.second]->separateSampler = true;
        }
    }
    bool changed;
    do {
        changed = false;
        for (const auto& pair : pairs) {
            bool separate = resources[pair.first]->separateSampler || resources[pair.second]->separateSampler;
            if (separate && (!resources[pair.first]->separateSampler || !resources[pair.second]->separateSampler)) {
                resources[pair.first]->separateSampler = resources[pair.second]->separateSampler = true;
                changed = true;
            }
        }
    } while (changed);
    // Elements of one array share a descriptor, so they can't be split
    // between combined and separate texture/sampler pairs.
    for (size_t i = 0; i < resources.size(); ++i) {
        if (resources[i]->type != ResourceBinding::Texture || resources[i]->arraySize == 0 ||
            !resources[i]->separateSampler) continue;
        const auto& declaration = ast->GetResourceDecl(resourceDecls[i]);
        ErrorAt(declarationToken(resourceDecls[i]),
                "Texture array '" + declaration.name.ToString(sourceBase()) +
                "' can't share a sampler with other textures, use more than one sampler, "
                "or be passed to a function; sample its elements directly with one sampler of its own");
    }

    if (slotCount <= 32) return;
    if (resources.size() > 255) {
        Error("Pipeline resource declarations exceed the supported limit of 255");
        return;
    }
    u32 referencedSlots = 0;
    for (size_t i = 0; i < resources.size(); ++i)
        if (referenced[i]) referencedSlots += GetResourceSlotCount(*resources[i]);
    if (referencedSlots > 32) {
        Error("Pipeline references more than the supported limit of 32 resources "
              "(each texture array element counts as one)");
        return;
    }
    // Keep live low slots stable; reuse only unused declarations' slots.
    bool occupied[32] = {};
    auto isLow = [&](size_t i) {
        return resources[i]->bindingIndex < 32 &&
               resources[i]->bindingIndex + GetResourceSlotCount(*resources[i]) <= 32;
    };
    for (size_t i = 0; i < resources.size(); ++i) {
        if (!referenced[i] || !isLow(i)) continue;
        for (u32 s = 0; s < GetResourceSlotCount(*resources[i]); ++s)
            occupied[resources[i]->bindingIndex + s] = true;
    }
    for (size_t i = 0; i < resources.size(); ++i) {
        if (!referenced[i]) { resources[i]->bindingIndex = UINT32_MAX; continue; }
        if (isLow(i)) continue;
        // Arrays need a contiguous run; the total fits, but free slots may be split.
        const u32 count = GetResourceSlotCount(*resources[i]);
        u32 slot = 0, run = 0;
        for (; slot < 32 && run < count; ++slot) run = occupied[slot] ? 0 : run + 1;
        if (run < count) {
            ErrorAt(declarationToken(resourceDecls[i]),
                    "No " + std::to_string(count) + " consecutive resource slots are free for texture array '" +
                    ast->GetResourceDecl(resourceDecls[i]).name.ToString(sourceBase()) +
                    "'; declare it before other resources");
            resources[i]->bindingIndex = UINT32_MAX;
            continue;
        }
        resources[i]->bindingIndex = slot - count;
        for (u32 s = 0; s < count; ++s) occupied[slot - count + s] = true;
    }
}

// Global module search paths - can be extended by external tools (e.g., bwslc)
static std::vector<std::string> g_additionalModuleSearchPaths;

void AddModuleSearchPath(const std::string& path) {
    g_additionalModuleSearchPaths.push_back(path);
}

void ClearModuleSearchPaths() {
    g_additionalModuleSearchPaths.clear();
}

// Optional batch-shared module source cache (see bwsl_parser_soa.h).
static ModuleSourceCache* g_moduleSourceCache = nullptr;

void SetModuleSourceCache(ModuleSourceCache* cache) {
    g_moduleSourceCache = cache;
}

// Optional per-job module access recorder (see bwsl_parser_soa.h).
static ModuleAccessRecorder* g_moduleAccessRecorder = nullptr;

void SetModuleAccessRecorder(ModuleAccessRecorder* recorder) {
    g_moduleAccessRecorder = recorder;
}

namespace {
    struct ArenaPath {
        const char* data;
        u32 length;
    };

    ArenaPath MakeArenaPath(BWSL_Arena* arena,
                            const char* prefix,
                            size_t prefixLength,
                            const char* suffix = nullptr) {
        size_t suffixLength = suffix ? std::strlen(suffix) : 0;
        size_t totalLength = prefixLength + suffixLength;
        char* data = static_cast<char*>(arena->Allocate(totalLength + 1, 1));
        if (prefixLength > 0) {
            std::memcpy(data, prefix, prefixLength);
        }
        if (suffixLength > 0) {
            std::memcpy(data + prefixLength, suffix, suffixLength);
        }
        data[totalLength] = '\0';
        return { data, static_cast<u32>(totalLength) };
    }

    void PushArenaPath(BWSL_Arena* arena,
                       ArenaArray<ArenaPath>* paths,
                       const char* prefix,
                       size_t prefixLength,
                       const char* suffix = nullptr) {
        paths->Push(arena, MakeArenaPath(arena, prefix, prefixLength, suffix));
    }

    ArenaPath MakeLowercaseArenaPath(BWSL_Arena* arena, const std::string& value) {
        char* data = static_cast<char*>(arena->Allocate(value.size() + 1, 1));
        for (size_t i = 0; i < value.size(); i++) {
            char c = value[i];
            data[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }
        data[value.size()] = '\0';
        return { data, static_cast<u32>(value.size()) };
    }

    ArenaPath MakeModuleCandidatePath(BWSL_Arena* arena,
                                      const ArenaPath& root,
                                      const ArenaPath& moduleName,
                                      const char* suffix) {
        size_t suffixLength = std::strlen(suffix);
        size_t totalLength = static_cast<size_t>(root.length) + 1 +
                             moduleName.length + suffixLength;
        char* data = static_cast<char*>(arena->Allocate(totalLength + 1, 1));
        size_t at = 0;
        if (root.length > 0) {
            std::memcpy(data + at, root.data, root.length);
            at += root.length;
        }
        data[at++] = '/';
        if (moduleName.length > 0) {
            std::memcpy(data + at, moduleName.data, moduleName.length);
            at += moduleName.length;
        }
        if (suffixLength > 0) {
            std::memcpy(data + at, suffix, suffixLength);
            at += suffixLength;
        }
        data[at] = '\0';
        return { data, static_cast<u32>(at) };
    }

    ArenaArray<ArenaPath> BuildModuleSearchRoots(BWSL_Arena* arena) {
        ArenaArray<ArenaPath> searchRoots;
        u32 initialCapacity =
            static_cast<u32>(g_additionalModuleSearchPaths.size() * 4 + 6);
        searchRoots.Init(arena, initialCapacity);

        // Additional paths added by external tools (e.g., input file directory)
        for (const auto& path : g_additionalModuleSearchPaths) {
            PushArenaPath(arena, &searchRoots, path.data(), path.size());
            PushArenaPath(arena, &searchRoots, path.data(), path.size(), "/modules");
            PushArenaPath(arena, &searchRoots, path.data(), path.size(), "/../modules");
            PushArenaPath(arena, &searchRoots, path.data(), path.size(), "/../bwsl/modules");
        }

        // Built-in paths based on source file location (works in engine builds)
        const char* file = __FILE__;
        const char* slash = std::strrchr(file, '/');
        const char* backslash = std::strrchr(file, '\\');
        const char* separator = slash;
        if (backslash && (!separator || backslash > separator)) {
            separator = backslash;
        }
        const char* sourceDir = separator ? file : ".";
        size_t sourceDirLength = separator
            ? static_cast<size_t>(separator - file)
            : 1;

        PushArenaPath(arena, &searchRoots, sourceDir, sourceDirLength, "/modules");
        PushArenaPath(arena, &searchRoots, sourceDir, sourceDirLength, "/../modules");
        PushArenaPath(arena, &searchRoots, "bwsl/modules", std::strlen("bwsl/modules"));
        PushArenaPath(arena, &searchRoots, "modules", std::strlen("modules"));
        PushArenaPath(arena, &searchRoots, "../modules", std::strlen("../modules"));
        PushArenaPath(arena, &searchRoots, "../../modules", std::strlen("../../modules"));

        return searchRoots;
    }

    std::string NormalizeModuleFilePath(const char* path) {
        if (path == nullptr || path[0] == '\0') {
            return {};
        }

        std::error_code ec;
        std::filesystem::path fsPath(path);
        std::filesystem::path normalized = std::filesystem::weakly_canonical(fsPath, ec);
        if (ec) {
            ec.clear();
            normalized = std::filesystem::absolute(fsPath, ec);
        }
        if (ec) {
            return path;
        }
        return normalized.lexically_normal().string();
    }

    std::string NormalizeModuleFilePath(const std::string& path) {
        return NormalizeModuleFilePath(path.c_str());
    }

    std::string ResolveModulePath(BWSL_Arena* arena, const std::string& moduleName) {
        ArenaPath originalName = {
            moduleName.c_str(),
            static_cast<u32>(moduleName.size())
        };
        ArenaPath lowerName = MakeLowercaseArenaPath(arena, moduleName);
        ArenaArray<ArenaPath> searchRoots = BuildModuleSearchRoots(arena);

        for (u32 rootIndex = 0; rootIndex < searchRoots.count; rootIndex++) {
            const ArenaPath& root = searchRoots[rootIndex];
            for (u32 candidateIndex = 0; candidateIndex < 4; candidateIndex++) {
                const ArenaPath& name = (candidateIndex < 2) ? originalName : lowerName;
                const char* suffix = (candidateIndex % 2 == 0)
                    ? "_module.bwsl"
                    : ".bwsl";
                ArenaPath candidate = MakeModuleCandidatePath(arena, root, name, suffix);
                std::ifstream file(candidate.data);
                if (file.good()) {
                    return NormalizeModuleFilePath(candidate.data);
                }
            }
        }
        return {};
    }

    void BuildParamMasks(const FunctionDeclData& decl, std::vector<OverloadTypeMask>& outMasks) {
        outMasks.clear();
        outMasks.reserve(decl.parameters.count);
        for (u32 i = 0; i < decl.parameters.count; i++) {
            OverloadTypeMask mask = MakeOverloadMaskFromTypeHash(decl.parameters[i].second.nameHash);
            if (IsPointerParameter(decl, i)) mask |= OVERLOAD_POINTER_MASK;
            outMasks.push_back(mask);
        }
    }

    bool HasDuplicateFunctionSignature(SymbolTableData* table, const ArenaString& name,
        const std::vector<OverloadTypeMask>& paramMasks, NamespaceKind ns, u32 moduleIndex,
        u64 signatureKey) {
        u32 scopeStart = table->scopeStartIndices[table->currentScope];
        for (u32 i = SymbolTable::FirstSymbolInBucket(table, name.nameHash);
             i != INVALID_INDEX && i >= scopeStart; i = table->symbolPrevious[i]) {
            Symbol& existing = table->symbols[i];
            if (existing.kind != SymbolKind::FUNCTION) continue;
            if (existing.name.nameHash != name.nameHash) continue;
            if (existing.namespaceKind != ns) continue;
            if (ns == NamespaceKind::MODULE && existing.moduleIndex != moduleIndex) continue;

            const FunctionData& funcData = table->functions[existing.index];
            if (funcData.signatureKey != signatureKey) continue;
            if (funcData.paramTypeMasks.count != paramMasks.size()) continue;

            bool matches = true;
            for (u32 j = 0; j < funcData.paramTypeMasks.count; j++) {
                if (funcData.paramTypeMasks[j] != paramMasks[j]) {
                    matches = false;
                    break;
                }
            }
            if (matches) {
                return true;
            }
        }
        return false;
    }

    bool HasDuplicateFunctionInList(AST* ast, const ArenaArray<NodeRef>& functions,
        const FunctionDeclData& decl, const std::vector<OverloadTypeMask>& paramMasks,
        u64 signatureKey) {
        for (u32 i = 0; i < functions.count; i++) {
            NodeRef fnRef = functions[i];
            if (fnRef.Type() != ASTNodeType::FUNCTION) continue;
            const FunctionDeclData& existing = ast->GetFunction(fnRef);
            if (existing.name.nameHash != decl.name.nameHash) continue;

            std::vector<OverloadTypeMask> existingMasks;
            BuildParamMasks(existing, existingMasks);
            u64 existingKey = HashOverloadSignature(existingMasks.data(),
                static_cast<u32>(existingMasks.size()));
            if (existingKey != signatureKey) continue;
            if (existingMasks.size() != paramMasks.size()) continue;

            bool matches = true;
            for (size_t j = 0; j < existingMasks.size(); j++) {
                if (existingMasks[j] != paramMasks[j]) {
                    matches = false;
                    break;
                }
            }
            if (matches) {
                return true;
            }
        }
        return false;
    }

    bool HasDuplicateMethodInList(AST* ast, const ArenaArray<NodeRef>& functions,
        const FunctionDeclData& decl, const std::vector<OverloadTypeMask>& paramMasks,
        u64 signatureKey) {
        for (u32 i = 0; i < functions.count; i++) {
            NodeRef fnRef = functions[i];
            if (fnRef.Type() != ASTNodeType::FUNCTION) continue;
            const FunctionDeclData& existing = ast->GetFunction(fnRef);
            if (existing.name.nameHash != decl.name.nameHash) continue;
            if (existing.isConstMethod != decl.isConstMethod) continue;

            std::vector<OverloadTypeMask> existingMasks;
            BuildParamMasks(existing, existingMasks);
            u64 existingKey = HashOverloadSignature(existingMasks.data(),
                static_cast<u32>(existingMasks.size()));
            if (existingKey != signatureKey) continue;
            if (existingMasks.size() != paramMasks.size()) continue;

            bool matches = true;
            for (size_t j = 0; j < existingMasks.size(); j++) {
                if (existingMasks[j] != paramMasks[j]) {
                    matches = false;
                    break;
                }
            }
            if (matches) {
                return true;
            }
        }
        return false;
    }

    void FillFunctionData(SymbolTableData* table, BWSL_Arena* arena, const FunctionDeclData& decl,
        NodeRef functionRef, const std::vector<OverloadTypeMask>& paramMasks, u64 signatureKey,
        u32 symbolIndex) {
        FunctionData& funcData = table->functions[symbolIndex];
        funcData.name = decl.name;
        funcData.returnType = decl.returnType;
        funcData.returnTypeHash = decl.returnTypeHash;
        funcData.parameters.Init(arena, decl.parameters.count);
        funcData.paramTypeMasks.Init(arena, static_cast<u32>(paramMasks.size()));
        for (u32 i = 0; i < decl.parameters.count; i++) {
            funcData.parameters.Push(arena, decl.parameters[i]);
            funcData.paramTypeMasks.Push(arena, paramMasks[i]);
        }
        funcData.signatureKey = signatureKey;
        funcData.isEval = decl.isEval;
        funcData.isStructMethod = decl.isStructMethod;
        funcData.isConstMethod = decl.isConstMethod;
        funcData.ownerStructTypeHash = decl.ownerStructTypeHash;
        funcData.astNodeIndex = functionRef.packed;
    }

    // Check if any parameter type is a constraint (making this a generic function)
    // Returns true if at least one parameter uses a constraint type
    // Also fills outConstraintInfo with constraint masks for each parameter
    bool CheckForConstrainedParams(
        SymbolTableData* table,
        const ArenaArray<std::pair<ArenaString, ArenaString>>& params,
        std::vector<TypeMask>& outConstraintMasks,
        std::vector<bool>& outIsConstrained
    ) {
        bool hasAnyConstrained = false;
        outConstraintMasks.clear();
        outIsConstrained.clear();
        outConstraintMasks.reserve(params.count);
        outIsConstrained.reserve(params.count);

        for (u32 i = 0; i < params.count; i++) {
            const ArenaString& typeName = params[i].second;
            TypeMask mask = SymbolTable::LookupConstraint(table, typeName);

            outConstraintMasks.push_back(mask);
            outIsConstrained.push_back(mask != 0);

            if (mask != 0) {
                hasAnyConstrained = true;
            }
        }

        return hasAnyConstrained;
    }

    // Fill GenericFunctionData from parsed function declaration
    void FillGenericFunctionData(
        SymbolTableData* table,
        BWSL_Arena* arena,
        const FunctionDeclData& decl,
        NodeRef functionRef,
        const std::vector<TypeMask>& constraintMasks,
        const std::vector<bool>& isConstrained,
        const ArenaString& returnTypeName,
        TypeMask returnConstraint,
        s32 returnMatchesParam
    ) {
        GenericFunctionData gfn;
        gfn.name = decl.name;
        gfn.nameHash = decl.name.nameHash;
        gfn.astNodeIndex = functionRef.packed;
        gfn.isEval = false;

        // Initialize parameters array
        gfn.parameters.Init(arena, decl.parameters.count);
        for (u32 i = 0; i < decl.parameters.count; i++) {
            GenericParamInfo info;
            info.name = decl.parameters[i].first;
            info.typeName = decl.parameters[i].second;
            info.constraintMask = constraintMasks[i];
            info.isConstrained = isConstrained[i];
            info.isPointer = IsPointerParameter(decl, i);
            gfn.parameters.Push(arena, info);
        }

        // Set return type info
        gfn.returnTypeName = returnTypeName;
        gfn.returnConstraint = returnConstraint;
        gfn.returnMatchesParam = returnMatchesParam;

        SymbolTable::AddGenericFunction(table, gfn);
    }

    // Find which parameter index a return type constraint matches (for -> T style returns)
    s32 FindMatchingParamForReturn(
        const ArenaArray<std::pair<ArenaString, ArenaString>>& params,
        const ArenaString& returnTypeName,
        const std::vector<bool>& isConstrained
    ) {
        for (u32 i = 0; i < params.count; i++) {
            if (isConstrained[i] && params[i].second.nameHash == returnTypeName.nameHash) {
                return static_cast<s32>(i);
            }
        }
        return -1;  // Not matching any parameter
    }
}

// Token management
void Parser::Advance() {
    previous = current;
    current++;

    // Skip error tokens
    while (current < stream->Count() && stream->GetType(current) == TokenType::ERROR_TOKEN) {
        if (!panicMode) {
            ErrorAtCurrent(std::string(stream->GetValue(current)));
        }
        current++;
    }

    // Clamp to EOF
    if (current >= stream->Count()) {
        current = stream->Count() - 1;
    }
}

bool Parser::Match(TokenType type) {
    if (!Check(type)) return false;
    Advance();
    return true;
}

bool Parser::Consume(TokenType type, const char* message) {
    if (stream->GetType(current) == type) {
        Advance();
        return true;
    }

    ErrorAtCurrent(message);
    return false;
}

bool Parser::IsKeywordNameToken(TokenType type) {
    // Word tokens are split around operators/delimiters in the token enum.
    return type <= TokenType::CONSTRAINT || type == TokenType::AS ||
           (type >= TokenType::IF && type <= TokenType::CONFLICT) ||
           (type >= TokenType::DEFAULT && type < TokenType::TOKEN_COUNT);
}

bool Parser::ConsumeDeclarationName(const char* role, const char* message) {
    if (Match(TokenType::IDENTIFIER)) return true;
    if (!IsKeywordNameToken(CurrentTokenType())) {
        ErrorAtCurrent(message);
        return false;
    }

    const bool wasInPanicMode = panicMode;
    ErrorAtCurrent("'" + std::string(CurrentValue()) +
                   "' is a keyword and cannot be used as a " + role + " name");
    recoveredKeywordNames.insert(CurrentTokenType());
    // Consuming the bad name keeps parameter lists and enclosing braces intact.
    // This error is fully recovered, so later declarations can report errors.
    panicMode = wasInPanicMode;
    Advance();
    return true;
}

bool Parser::CheckRecoveredKeywordName() const {
    return !recoveredKeywordNames.empty() &&
           recoveredKeywordNames.count(CurrentTokenType()) != 0;
}

void Parser::MarkNodeEndAtToken(NodeRef node, TokenRef token) {
    if (!node.IsValid() || token == INVALID_TOKEN) return;
    SourceLocation loc = getLocation(stream->GetOffset(token));
    ast->SetEndPosition(node, loc.line, loc.column + stream->GetLength(token));
}

void Parser::MarkNodeEndAtPreviousToken(NodeRef node) {
    MarkNodeEndAtToken(node, previous);
}

// Attach the doc comment block (`///` lines or `/** ... */`) the lexer
// recorded for `firstToken` to `node`. Walks back over `eval` and decorator
// tokens so a doc block above a modifier still reaches the declaration.
// This is the only place doc text is materialized: the raw source spans
// are cleaned once, directly into the AST arena, so module lexers
// (stack-local in RegisterModuleFromSource) can die afterwards.
void Parser::AttachDocComment(NodeRef node, TokenRef firstToken) {
    if (node.IsNull() || lexer == nullptr) return;

    while (firstToken > 0) {
        TokenType prevType = stream->GetType(firstToken - 1);
        if (prevType != TokenType::EVAL && prevType != TokenType::AT) break;
        firstToken--;
    }

    const DocCommentStream& docs = lexer->GetDocComments();
    s32 firstDoc = docs.FindFirst(firstToken);
    if (firstDoc < 0) return;

    // Cleaned text never exceeds the raw span; size the buffer from the
    // raw lengths plus one joining '\n' per extra block.
    u32 endDoc = (u32)firstDoc;
    u32 rawTotal = 0;
    while (endDoc < docs.Count() && docs.tokenIndices[endDoc] == firstToken) {
        rawTotal += docs.rawEnds[endDoc] - docs.rawStarts[endDoc] + 1;
        endDoc++;
    }

    char* buf = (char*)arena->Allocate(rawTotal + 1, 1);
    if (!buf) return;

    const char* src = sourceBase();
    u32 length = 0;
    for (u32 i = (u32)firstDoc; i < endDoc; i++) {
        u32 cleaned = CleanDocCommentText(src + docs.rawStarts[i],
                                          src + docs.rawEnds[i],
                                          buf + length + (length ? 1 : 0));
        if (cleaned == 0) continue;
        if (length) buf[length++] = '\n';
        length += cleaned;
    }
    buf[length] = '\0';

    if (length) ast->AttachDocs(node, buf, length);
}

void Parser::Error(const char* message) {
    ErrorAt(previous, message);
}

void Parser::ErrorAt(TokenRef token, const char* message) {
    if (panicMode || !lexer || !message) return;

    SourceLocation loc = getLocation(stream->GetOffset(token));
    panicMode = true;
    hadError = true;

    ParseError error;
    size_t msgLen = strlen(message);
    char* msgCopy = (char*)arena->Allocate(msgLen + 1, 1);
    if (!msgCopy) return;
    memcpy(msgCopy, message, msgLen);
    msgCopy[msgLen] = '\0';
    error.message = msgCopy;
    error.line = loc.line;
    error.column = loc.column;
    error.token = token;
    errors.Push(arena, error);

    if (context) {
        DiagnosticSpan span;
        span.line = loc.line;
        span.column = loc.column;
        span.token = token;
        span.SetLocation();
        if (token != INVALID_TOKEN) {
            span.offset = stream->GetOffset(token);
            span.length = stream->GetLength(token);
            span.SetOffset();
            if (span.length > 0) {
                span.endLine = loc.line;
                span.endColumn = loc.column + span.length;
                span.SetEndLocation();
            }
        }
        context->Diag().AddRaw(DiagnosticSeverity::Error,
                               diagnosticPhase,
                               message,
                               span,
                               currentSourceName,
                               "",
                               "",
                               DiagnosticMessageId::ParseError);
    }
}

void Parser::Synchronize() {
    panicMode = false;

    while (stream->GetType(current) != TokenType::EOF_TOKEN) {
        if (stream->GetType(previous) == TokenType::SEMICOLON) return;

        switch (stream->GetType(current)) {
            case TokenType::PASS:
            case TokenType::ATTRIBUTES:
            case TokenType::RESOURCES:
            case TokenType::IF:
            case TokenType::FOR:
            case TokenType::FOREACH:
            case TokenType::LOOP:
            case TokenType::SWITCH:
            case TokenType::CASE:
            case TokenType::RETURN:
                return;
            default:
                ;
        }

        Advance();
    }
}

TokenRef Parser::PeekNext() {
    // With pre-tokenized stream, just look at next index
    TokenRef next = current + 1;
    if (next >= stream->Count()) {
        return stream->Count() - 1;  // Return EOF token
    }
    return next;
}

TokenRef Parser::Peek3() {
    // With pre-tokenized stream, look 2 tokens ahead
    TokenRef ahead = current + 2;
    if (ahead >= stream->Count()) {
        return stream->Count() - 1;  // Return EOF token
    }
    return ahead;
}

bool Parser::IsFunctionDeclStart() {
    // Function declaration pattern: name :: (. Names are normally identifiers,
    // but overloaded helpers may intentionally use core type words such as
    // `double`.
    if (!Check(TokenType::IDENTIFIER) && !CheckMask(TokenMasks::CORE_TYPES)) return false;
    if (stream->GetType(PeekNext()) != TokenType::DOUBLE_COLON) return false;
    return stream->GetType(Peek3()) == TokenType::LEFT_PAREN;
}

bool Parser::CheckMask(TokenMask mask) {
    return TokenMasks::matches(mask, stream->GetType(current));
}

bool Parser::MatchMask(TokenMask mask) {
    if (!CheckMask(mask)) return false;
    Advance();
    return true;
}

CoreType Parser::TokenTypeToReturnType(TokenType type) {
    switch (type) {
        case TokenType::INT:    return CoreType::INT;
        case TokenType::INT2:   return CoreType::INT2;
        case TokenType::INT3:   return CoreType::INT3;
        case TokenType::INT4:   return CoreType::INT4;
        case TokenType::UINT:   return CoreType::UINT;
        case TokenType::UINT2:  return CoreType::UINT2;
        case TokenType::UINT3:  return CoreType::UINT3;
        case TokenType::UINT4:  return CoreType::UINT4;
        case TokenType::FLOAT:  return CoreType::FLOAT;
        case TokenType::FLOAT2: return CoreType::FLOAT2;
        case TokenType::FLOAT3: return CoreType::FLOAT3;
        case TokenType::FLOAT4: return CoreType::FLOAT4;
        case TokenType::INT64:    return CoreType::INT64;
        case TokenType::UINT64:   return CoreType::UINT64;
        case TokenType::DOUBLE:   return CoreType::DOUBLE;
        case TokenType::INT64X2:  return CoreType::INT64X2;
        case TokenType::INT64X3:  return CoreType::INT64X3;
        case TokenType::INT64X4:  return CoreType::INT64X4;
        case TokenType::UINT64X2: return CoreType::UINT64X2;
        case TokenType::UINT64X3: return CoreType::UINT64X3;
        case TokenType::UINT64X4: return CoreType::UINT64X4;
        case TokenType::DOUBLE2:  return CoreType::DOUBLE2;
        case TokenType::DOUBLE3:  return CoreType::DOUBLE3;
        case TokenType::DOUBLE4:  return CoreType::DOUBLE4;
        case TokenType::BOOL:   return CoreType::BOOL;
        case TokenType::MAT2:   return CoreType::MAT2;
        case TokenType::MAT3:   return CoreType::MAT3;
        case TokenType::MAT4:   return CoreType::MAT4;
        case TokenType::DMAT2:   return CoreType::DMAT2;
        case TokenType::DMAT3:   return CoreType::DMAT3;
        case TokenType::DMAT4:   return CoreType::DMAT4;
        case TokenType::VERTEX_FUNCTION:   return CoreType::VERTEX_FUNCTION;
        case TokenType::FRAGMENT_FUNCTION: return CoreType::FRAGMENT_FUNCTION;
        case TokenType::COMPUTE_FUNCTION:  return CoreType::COMPUTE_FUNCTION;
        case TokenType::PASS_BLOCK:        return CoreType::PASS_BLOCK;
        default:
            Error("Unknown return type");
            return CoreType::INVALID;
    }
}

BinaryOpType Parser::TokenTypeToBinaryOp(TokenType type) {
    switch (type) {
        case TokenType::PLUS:          return BinaryOpType::ADD;
        case TokenType::MINUS:         return BinaryOpType::SUBTRACT;
        case TokenType::MULTIPLY:      return BinaryOpType::MULTIPLY;
        case TokenType::DIVIDE:        return BinaryOpType::DIVIDE;
        case TokenType::EQUALS:        return BinaryOpType::EQUALS;
        case TokenType::NOT_EQUALS:    return BinaryOpType::NOT_EQUALS;
        case TokenType::LESS:          return BinaryOpType::LESS;
        case TokenType::GREATER:       return BinaryOpType::GREATER;
        case TokenType::LESS_EQUAL:    return BinaryOpType::LESS_EQUAL;
        case TokenType::GREATER_EQUAL: return BinaryOpType::GREATER_EQUAL;
        case TokenType::AND:           return BinaryOpType::AND;
        case TokenType::OR:            return BinaryOpType::OR;
        case TokenType::MODULO:        return BinaryOpType::MODULO;
        case TokenType::BITWISE_AND:   return BinaryOpType::BITWISE_AND;
        case TokenType::BITWISE_OR:    return BinaryOpType::BITWISE_OR;
        case TokenType::BITWISE_XOR:   return BinaryOpType::BITWISE_XOR;
        case TokenType::LEFT_SHIFT:    return BinaryOpType::LEFT_SHIFT;
        case TokenType::RIGHT_SHIFT:   return BinaryOpType::RIGHT_SHIFT;
        default:
            return BinaryOpType::ADD; // Should never happen
    }
}

} // namespace BWSL
