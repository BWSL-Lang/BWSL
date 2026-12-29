#pragma once

#include "bwsl_ast_soa.h"
#include "bwsl_ast_reference_index.h"
#include "bwsl_reflection_json.h"
#include "version.h"
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace BWSL::AstJson {

inline void AppendComma(std::ostringstream& json, bool& first) {
    if (!first) {
        json << ",";
    }
    first = false;
}

inline void AppendFieldName(std::ostringstream& json, bool& first, const char* name) {
    AppendComma(json, first);
    json << "\"" << name << "\":";
}

inline void AppendStringValue(std::ostringstream& json, const std::string& value) {
    json << "\"" << ReflectionJson::EscapeJsonString(value) << "\"";
}

inline void AppendStringField(std::ostringstream& json, bool& first,
                              const char* name, const std::string& value) {
    AppendFieldName(json, first, name);
    AppendStringValue(json, value);
}

inline void AppendBoolField(std::ostringstream& json, bool& first,
                            const char* name, bool value) {
    AppendFieldName(json, first, name);
    json << (value ? "true" : "false");
}

inline void AppendUIntField(std::ostringstream& json, bool& first,
                            const char* name, std::uint64_t value) {
    AppendFieldName(json, first, name);
    json << value;
}

inline void AppendIntField(std::ostringstream& json, bool& first,
                           const char* name, std::int64_t value) {
    AppendFieldName(json, first, name);
    json << value;
}

inline const char* ASTNodeTypeToString(ASTNodeType type) {
    switch (type) {
        case ASTNodeType::PIPELINE: return "PIPELINE";
        case ASTNodeType::MODULE: return "MODULE";
        case ASTNodeType::PASS: return "PASS";
        case ASTNodeType::FUNCTION: return "FUNCTION";
        case ASTNodeType::ATTRIBUTE_DECL: return "ATTRIBUTE_DECL";
        case ASTNodeType::RESOURCE_DECL: return "RESOURCE_DECL";
        case ASTNodeType::VARIABLE_DECL: return "VARIABLE_DECL";
        case ASTNodeType::ASSIGNMENT: return "ASSIGNMENT";
        case ASTNodeType::BINARY_OP: return "BINARY_OP";
        case ASTNodeType::UNARY_OP: return "UNARY_OP";
        case ASTNodeType::FUNCTION_CALL: return "FUNCTION_CALL";
        case ASTNodeType::MEMBER_ACCESS: return "MEMBER_ACCESS";
        case ASTNodeType::ARRAY_ACCESS: return "ARRAY_ACCESS";
        case ASTNodeType::LITERAL: return "LITERAL";
        case ASTNodeType::IDENTIFIER: return "IDENTIFIER";
        case ASTNodeType::VARIANT_DECL: return "VARIANT_DECL";
        case ASTNodeType::ENUM_DECL: return "ENUM_DECL";
        case ASTNodeType::BLOCK: return "BLOCK";
        case ASTNodeType::IF_STATEMENT: return "IF_STATEMENT";
        case ASTNodeType::FOR_CSTYLE: return "FOR_CSTYLE";
        case ASTNodeType::FOR_RANGE: return "FOR_RANGE";
        case ASTNodeType::FOR_COLLECTION: return "FOR_COLLECTION";
        case ASTNodeType::LOOP: return "LOOP";
        case ASTNodeType::RETURN: return "RETURN";
        case ASTNodeType::USE_ATTRIBUTES: return "USE_ATTRIBUTES";
        case ASTNodeType::VERTEX_STAGE: return "VERTEX_STAGE";
        case ASTNodeType::FRAGMENT_STAGE: return "FRAGMENT_STAGE";
        case ASTNodeType::COMPUTE_STAGE: return "COMPUTE_STAGE";
        case ASTNodeType::STRUCT_DECL: return "STRUCT_DECL";
        case ASTNodeType::MODULE_FUNCTION: return "MODULE_FUNCTION";
        case ASTNodeType::CONSTRAINT_DECL: return "CONSTRAINT_DECL";
        case ASTNodeType::PATTERN_MATCH_ARM: return "PATTERN_MATCH_ARM";
        case ASTNodeType::PATTERN_MATCH: return "PATTERN_MATCH";
        case ASTNodeType::SWITCH_CASE: return "SWITCH_CASE";
        case ASTNodeType::SWITCH: return "SWITCH";
        case ASTNodeType::TERNARY_EXPRESSION: return "TERNARY_EXPRESSION";
        case ASTNodeType::BREAK_STATEMENT: return "BREAK_STATEMENT";
        case ASTNodeType::SKIP_STATEMENT: return "SKIP_STATEMENT";
        case ASTNodeType::DISCARD_STATEMENT: return "DISCARD_STATEMENT";
        case ASTNodeType::COMPUTE_GRAPH: return "COMPUTE_GRAPH";
        case ASTNodeType::TYPE_PATTERN_MATCH: return "TYPE_PATTERN_MATCH";
        case ASTNodeType::TYPE_PATTERN_ARM: return "TYPE_PATTERN_ARM";
        case ASTNodeType::EVAL_BLOCK: return "EVAL_BLOCK";
        case ASTNodeType::EVAL_IF: return "EVAL_IF";
        case ASTNodeType::INVALID: return "INVALID";
        default: return "UNKNOWN";
    }
}

inline const char* BinaryOpToString(BinaryOpType op) {
    switch (op) {
        case BinaryOpType::ADD: return "ADD";
        case BinaryOpType::SUBTRACT: return "SUBTRACT";
        case BinaryOpType::MULTIPLY: return "MULTIPLY";
        case BinaryOpType::DIVIDE: return "DIVIDE";
        case BinaryOpType::EQUALS: return "EQUALS";
        case BinaryOpType::NOT_EQUALS: return "NOT_EQUALS";
        case BinaryOpType::LESS: return "LESS";
        case BinaryOpType::GREATER: return "GREATER";
        case BinaryOpType::AND: return "AND";
        case BinaryOpType::OR: return "OR";
        case BinaryOpType::MODULO: return "MODULO";
        case BinaryOpType::LESS_EQUAL: return "LESS_EQUAL";
        case BinaryOpType::GREATER_EQUAL: return "GREATER_EQUAL";
        case BinaryOpType::BITWISE_AND: return "BITWISE_AND";
        case BinaryOpType::BITWISE_OR: return "BITWISE_OR";
        case BinaryOpType::BITWISE_XOR: return "BITWISE_XOR";
        case BinaryOpType::LEFT_SHIFT: return "LEFT_SHIFT";
        case BinaryOpType::RIGHT_SHIFT: return "RIGHT_SHIFT";
        default: return "UNKNOWN";
    }
}

inline const char* UnaryOpToString(UnaryOpType op) {
    switch (op) {
        case UnaryOpType::NEGATE: return "NEGATE";
        case UnaryOpType::NOT: return "NOT";
        case UnaryOpType::BITWISE_NOT: return "BITWISE_NOT";
        case UnaryOpType::PRE_INCREMENT: return "PRE_INCREMENT";
        case UnaryOpType::PRE_DECREMENT: return "PRE_DECREMENT";
        case UnaryOpType::POST_INCREMENT: return "POST_INCREMENT";
        case UnaryOpType::POST_DECREMENT: return "POST_DECREMENT";
        case UnaryOpType::ADDRESS_OF: return "ADDRESS_OF";
        case UnaryOpType::DEREFERENCE: return "DEREFERENCE";
        default: return "UNKNOWN";
    }
}

inline const char* StorageClassToString(StorageClass storageClass) {
    switch (storageClass) {
        case StorageClass::Default: return "DEFAULT";
        case StorageClass::Shared: return "SHARED";
        default: return "UNKNOWN";
    }
}

inline const char* InterpolationModeToString(InterpolationMode mode) {
    switch (mode) {
        case InterpolationMode::Default: return "DEFAULT";
        case InterpolationMode::Flat: return "FLAT";
        case InterpolationMode::NoPerspective: return "NO_PERSPECTIVE";
        default: return "UNKNOWN";
    }
}

inline const char* InterpolationSamplingToString(InterpolationSampling sampling) {
    switch (sampling) {
        case InterpolationSampling::Center: return "CENTER";
        case InterpolationSampling::Centroid: return "CENTROID";
        default: return "UNKNOWN";
    }
}

inline const char* SpecialIdentifierToString(SpecialIdentifier kind) {
    switch (kind) {
        case SpecialIdentifier::NONE: return "NONE";
        case SpecialIdentifier::ATTRIBUTES: return "ATTRIBUTES";
        case SpecialIdentifier::RESOURCES: return "RESOURCES";
        case SpecialIdentifier::OUTPUT: return "OUTPUT";
        case SpecialIdentifier::INPUT: return "INPUT";
        case SpecialIdentifier::SELF: return "SELF";
        case SpecialIdentifier::VARIANTS: return "VARIANTS";
        default: return "UNKNOWN";
    }
}

inline std::string CoreTypeToSourceString(CoreType type) {
    std::string value = CoreTypeToString(type);
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

inline std::string FunctionReturnTypeToString(const AST& ast, const FunctionDeclData& function,
                                               const char* sourceFile = nullptr) {
    if (function.returnTypeHash != 0) {
        std::string resolved = ReverseLookup::GetString(function.returnTypeHash);
        if (resolved.find("<hash:") == std::string::npos) {
            return AstReferenceIndex::QualifiedTypeName(ast, resolved, function.returnTypePosition, sourceFile);
        }
    }
    return CoreTypeToSourceString(function.returnType);
}

inline std::string ResolveArenaString(const ArenaString& value) {
    std::string resolved = ReverseLookup::GetString(value.nameHash);
    if (resolved.find("<hash:") == std::string::npos) {
        return resolved;
    }
    return resolved;
}

inline std::string NodeRefId(NodeRef ref) {
    if (ref.IsNull()) {
        return "null";
    }
    return std::string(ASTNodeTypeToString(ref.Type())) + ":" + std::to_string(ref.Index());
}

inline void AppendArenaStringFields(std::ostringstream& json, bool& first,
                                    const char* nameField,
                                    const ArenaString& value) {
    AppendStringField(json, first, nameField, ResolveArenaString(value));
}

inline void AppendFloatValue(std::ostringstream& json, float value) {
    if (std::isfinite(value)) {
        json << value;
        return;
    }
    if (std::isnan(value)) {
        AppendStringValue(json, "NaN");
    } else if (value > 0.0f) {
        AppendStringValue(json, "Infinity");
    } else {
        AppendStringValue(json, "-Infinity");
    }
}

// `value` in as few significant digits, up to 17, as read back to it.
// Streams in the classic locale, since floating std::to_chars needs a newer
// macOS deployment target than the project's.
inline void AppendDoubleValue(std::ostringstream& json, f64 value) {
    if (!std::isfinite(value)) {
        AppendStringValue(json, std::isnan(value) ? "NaN" : value > 0.0 ? "Infinity" : "-Infinity");
        return;
    }
    std::string text;
    for (int precision = 15; precision <= 17; precision++) {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out.precision(precision);
        out << value;
        text = out.str();
        std::istringstream in(text);
        in.imbue(std::locale::classic());
        f64 parsed = 0.0;
        in >> parsed;
        if (parsed == value) break;
    }
    json << text;
}

inline void AppendTypeInfo(std::ostringstream& json, const TypeInfo& typeInfo) {
    bool first = true;
    json << "{";
    AppendStringField(json, first, "coreType", CoreTypeToString(typeInfo.coreType));
    AppendUIntField(json, first, "componentCount", typeInfo.componentCount);
    AppendUIntField(json, first, "arrayDimensions", typeInfo.arrayDimensions);
    if (typeInfo.customTypeHash != 0) {
        AppendStringField(json, first, "customTypeName",
                          ReverseLookup::GetString(typeInfo.customTypeHash));
    }
    AppendUIntField(json, first, "arrayLength", typeInfo.arrayLength);
    AppendUIntField(json, first, "arrayStride", typeInfo.arrayStride);
    json << "}";
}

// TypeInfo's internal indexability flag also marks vectors. Tooling array
// metadata comes exclusively from declaration dimensions, never that flag.
inline void AppendDeclarationTypeInfo(std::ostringstream& json, const std::string& elementType,
                                      const std::vector<u32>& sizes = {},
                                      const TypeInfo* resolved = nullptr) {
    CoreType core = AstReferenceIndex::BuiltinTypeFromName(elementType);
    if (core == CoreType::INVALID) core = resolved ? resolved->coreType : CoreType::CUSTOM;
    u32 length = sizes.empty() ? 0 : 1;
    for (u32 size : sizes) length *= size;
    bool first = true;
    json << "{";
    AppendStringField(json, first, "elementType", elementType);
    AppendStringField(json, first, "coreType", CoreTypeToString(core));
    AppendUIntField(json, first, "componentCount", resolved ? resolved->componentCount :
        (core == CoreType::CUSTOM ? 1 : CoreTypeComponentCount(core)));
    if (resolved && resolved->customTypeHash != 0) {
        AppendStringField(json, first, "customTypeName", ReverseLookup::GetString(resolved->customTypeHash));
    } else if (core == CoreType::CUSTOM) {
        AppendStringField(json, first, "customTypeName", elementType);
    }
    AppendUIntField(json, first, "arrayDimensions", sizes.size());
    AppendUIntField(json, first, "arrayLength", length);
    AppendUIntField(json, first, "arrayStride", resolved && !sizes.empty() ? resolved->arrayStride : 0);
    AppendFieldName(json, first, "arraySizes");
    json << "[";
    for (size_t i = 0; i < sizes.size(); i++) {
        if (i != 0) json << ",";
        json << sizes[i];
    }
    json << "]}";
}

inline std::vector<u32> ArraySizes(const ArenaArray<u32>& sizes) {
    std::vector<u32> result;
    for (u32 i = 0; i < sizes.count; i++) result.push_back(sizes[i]);
    return result;
}

inline void AppendLiteralValue(std::ostringstream& json, const LiteralValue& value) {
    bool first = true;
    json << "{";
    switch (value.type) {
        case LiteralValue::INT64: case LiteralValue::UINT64: case LiteralValue::DOUBLE:
            AppendStringField(json, first, "literalType", CoreTypeToString(MakeTypeInfoForConstant(value).coreType));
            AppendFieldName(json, first, "value");
            if (value.type == LiteralValue::DOUBLE) AppendDoubleValue(json, std::bit_cast<double>(value.wideBits));
            else if (value.type == LiteralValue::INT64) json << static_cast<s64>(value.wideBits);
            else json << value.wideBits;
            break;
        case LiteralValue::FLOAT:
            AppendStringField(json, first, "literalType", "FLOAT");
            AppendFieldName(json, first, "value");
            AppendFloatValue(json, value.floatValue);
            break;
        case LiteralValue::INT:
            AppendStringField(json, first, "literalType", "INT");
            AppendIntField(json, first, "value", value.intValue);
            break;
        case LiteralValue::UINT:
            AppendStringField(json, first, "literalType", "UINT");
            AppendUIntField(json, first, "value", value.uintValue);
            break;
        case LiteralValue::BOOL:
            AppendStringField(json, first, "literalType", "BOOL");
            AppendBoolField(json, first, "value", value.boolValue);
            break;
        case LiteralValue::STRING:
            AppendStringField(json, first, "literalType", "STRING");
            AppendStringField(json, first, "value", ResolveArenaString(value.stringValue));
            break;
        case LiteralValue::FLOAT2:
        case LiteralValue::FLOAT3:
        case LiteralValue::FLOAT4: {
            AppendStringField(json, first, "literalType",
                              value.type == LiteralValue::FLOAT2 ? "FLOAT2" :
                              value.type == LiteralValue::FLOAT3 ? "FLOAT3" : "FLOAT4");
            AppendFieldName(json, first, "value");
            json << "[";
            for (u8 i = 0; i < value.VectorSize(); i++) {
                if (i > 0) json << ",";
                AppendFloatValue(json, value.floatVec[i]);
            }
            json << "]";
            break;
        }
        case LiteralValue::UINT2:
        case LiteralValue::UINT3:
        case LiteralValue::UINT4: {
            AppendStringField(json, first, "literalType",
                              value.type == LiteralValue::UINT2 ? "UINT2" :
                              value.type == LiteralValue::UINT3 ? "UINT3" : "UINT4");
            AppendFieldName(json, first, "value");
            json << "[";
            for (u8 i = 0; i < value.VectorSize(); i++) {
                if (i > 0) json << ",";
                json << value.uintVec[i];
            }
            json << "]";
            break;
        }
        case LiteralValue::INT2:
        case LiteralValue::INT3:
        case LiteralValue::INT4: {
            AppendStringField(json, first, "literalType",
                              value.type == LiteralValue::INT2 ? "INT2" :
                              value.type == LiteralValue::INT3 ? "INT3" : "INT4");
            AppendFieldName(json, first, "value");
            json << "[";
            for (u8 i = 0; i < value.VectorSize(); i++) {
                if (i > 0) json << ",";
                json << value.intVec[i];
            }
            json << "]";
            break;
        }
    }
    json << "}";
}

inline void AppendNode(std::ostringstream& json, const AST& ast, NodeRef ref, u32 depth = 0);

// Source file of the document being serialized; declarations without a
// recorded source (e.g. parsed with no source name) fall back to it.
inline thread_local const std::string* g_documentSourceFile = nullptr;

// GitHub URL of a bundled standard-library module ("stdlib://modules/X.bwsl"),
// pinned to the release tag of this compiler, or empty for other paths.
inline std::string StdlibSourceUrl(const std::string& sourceFile) {
    static constexpr std::string_view prefix = "stdlib://";
    if (sourceFile.compare(0, prefix.size(), prefix) != 0) return {};
    const std::string_view version = VERSION;
    const std::string ref = version.find("-dev") != std::string_view::npos
        ? std::string("master") : "v" + std::string(version);
    return "https://github.com/BWSL-Lang/BWSL/blob/" + ref + "/" +
           sourceFile.substr(prefix.size());
}

inline void AppendSourceFileFields(std::ostringstream& json, bool& first,
                                   const AST& ast, NodeRef ref) {
    const char* recorded = ast.GetDeclarationSource(ref);
    std::string sourceFile = recorded ? recorded : "";
    if (sourceFile.empty()) {
        // Only top-level containers are guaranteed a file.
        if (ref.Type() != ASTNodeType::MODULE && ref.Type() != ASTNodeType::PIPELINE) return;
        if (g_documentSourceFile) sourceFile = *g_documentSourceFile;
    }
    AppendStringField(json, first, "sourceFile", sourceFile);
    const std::string url = StdlibSourceUrl(sourceFile);
    if (!url.empty()) AppendStringField(json, first, "sourceUrl", url);
}

inline void AppendNodeField(std::ostringstream& json, bool& first,
                            const char* name, const AST& ast, NodeRef ref,
                            u32 depth) {
    AppendFieldName(json, first, name);
    AppendNode(json, ast, ref, depth + 1);
}

inline void AppendNodeArray(std::ostringstream& json, const AST& ast,
                            const ArenaArray<NodeRef>& refs, u32 depth) {
    json << "[";
    for (u32 i = 0; i < refs.count; i++) {
        if (i > 0) json << ",";
        AppendNode(json, ast, refs[i], depth + 1);
    }
    json << "]";
}

inline void AppendNodeArrayField(std::ostringstream& json, bool& first,
                                 const char* name, const AST& ast,
                                 const ArenaArray<NodeRef>& refs, u32 depth) {
    AppendFieldName(json, first, name);
    AppendNodeArray(json, ast, refs, depth + 1);
}

inline void AppendPackedPosition(std::ostringstream& json, bool& first, u32 position,
                                 const char* lineField, const char* columnField);

// Named entries such as imports or `use attributes` names. `positions` holds
// packed name positions parallel to `values` (shorter when synthesized).
inline void AppendArenaStringArray(std::ostringstream& json,
                                   const ArenaArray<ArenaString>& values,
                                   const std::string& idPrefix = {},
                                   const ArenaArray<u32>* positions = nullptr) {
    json << "[";
    for (u32 i = 0; i < values.count; i++) {
        if (i > 0) json << ",";
        bool first = true;
        json << "{";
        if (!idPrefix.empty()) AppendStringField(json, first, "id", idPrefix + std::to_string(i));
        if (positions && i < positions->count) {
            AppendPackedPosition(json, first, (*positions)[i], "line", "column");
            AppendPackedPosition(json, first, (*positions)[i], "nameLine", "nameColumn");
        }
        AppendArenaStringFields(json, first, "name", values[i]);
        json << "}";
    }
    json << "]";
}

inline void AppendArenaStringArrayField(std::ostringstream& json, bool& first,
                                        const char* name,
                                        const ArenaArray<ArenaString>& values,
                                        const std::string& idPrefix = {},
                                        const ArenaArray<u32>* positions = nullptr) {
    AppendFieldName(json, first, name);
    AppendArenaStringArray(json, values, idPrefix, positions);
}

inline void AppendCoreTypeArray(std::ostringstream& json,
                                const ArenaArray<CoreType>& values) {
    json << "[";
    for (u32 i = 0; i < values.count; i++) {
        if (i > 0) json << ",";
        AppendStringValue(json, CoreTypeToString(values[i]));
    }
    json << "]";
}

inline void AppendU32Array(std::ostringstream& json,
                           const ArenaArray<u32>& values) {
    json << "[";
    for (u32 i = 0; i < values.count; i++) {
        if (i > 0) json << ",";
        json << values[i];
    }
    json << "]";
}

inline void AppendPackedPosition(std::ostringstream& json, bool& first, u32 position,
                                 const char* lineField, const char* columnField) {
    if (position == 0) return;
    u32 line = 0, column = 0;
    AST::UnpackPosition(position, line, column);
    AppendUIntField(json, first, lineField, line);
    AppendUIntField(json, first, columnField, column);
}

// `using` entries: name is the resolved module; writtenName is the source
// spelling at line/column when it differs (a module alias).
inline void AppendUsingImports(std::ostringstream& json,
                               const ArenaArray<ArenaString>& usingImports,
                               const ArenaArray<ModuleNameSite>& sites,
                               const std::string& owner) {
    json << "[";
    for (u32 i = 0; i < usingImports.count; i++) {
        if (i > 0) json << ",";
        bool first = true;
        json << "{";
        AppendStringField(json, first, "id", owner + "/using:" + std::to_string(i));
        const std::string name = ResolveArenaString(usingImports[i]);
        if (i < sites.count) {
            AppendPackedPosition(json, first, sites[i].position, "line", "column");
            AppendPackedPosition(json, first, sites[i].position, "nameLine", "nameColumn");
        }
        AppendStringField(json, first, "name", name);
        if (i < sites.count) {
            const std::string written = ResolveArenaString(sites[i].name);
            if (written != name) AppendStringField(json, first, "writtenName", written);
        }
        json << "}";
    }
    json << "]";
}

// `Module::Type` in a declaration: the written qualifier as a positioned
// IDENTIFIER-like occurrence with its own id (`<owner>/type-qualifier`, or
// `<function>/return-type-qualifier` under "returnTypeQualifier").
inline void AppendTypeQualifierField(std::ostringstream& json, bool& first,
                                     const AST& ast, u32 typePosition,
                                     const std::string& owner,
                                     const char* field = "typeQualifier",
                                     const char* suffix = "/type-qualifier",
                                     const char* sourceFile = nullptr) {
    const ModuleNameSite* qualifier = ast.FindTypeQualifier(typePosition, sourceFile);
    if (!qualifier) return;
    AppendFieldName(json, first, field);
    bool qualifierFirst = true;
    json << "{";
    AppendStringField(json, qualifierFirst, "id", owner + suffix);
    AppendStringField(json, qualifierFirst, "type", "IDENTIFIER");
    AppendPackedPosition(json, qualifierFirst, qualifier->position, "line", "column");
    AppendPackedPosition(json, qualifierFirst, qualifier->position, "nameLine", "nameColumn");
    AppendArenaStringFields(json, qualifierFirst, "name", qualifier->name);
    json << "}";
}

// Parameters and pattern bindings. The data type is "dataType" so "type"
// keeps meaning the node kind wherever it appears.
inline void AppendFunctionParameters(std::ostringstream& json, const AST& ast,
    const ArenaArray<std::pair<ArenaString, ArenaString>>& params,
    const std::string& idPrefix,
    const ArenaArray<ParameterSourcePositions>* positions = nullptr,
    const ArenaArray<ArenaArray<u32>>* arraySizes = nullptr,
    const char* sourceFile = nullptr,
    const ArenaArray<bool>* isPointer = nullptr) {
    json << "[";
    for (u32 i = 0; i < params.count; i++) {
        if (i > 0) json << ",";
        bool first = true;
        json << "{";
        const std::string id = idPrefix + std::to_string(i);
        AppendStringField(json, first, "id", id);
        if (positions && i < positions->count) {
            const ParameterSourcePositions& position = (*positions)[i];
            AppendPackedPosition(json, first,
                position.namePosition != 0 ? position.namePosition : position.typePosition,
                "line", "column");
            AppendPackedPosition(json, first, position.namePosition, "nameLine", "nameColumn");
            AppendPackedPosition(json, first, position.typePosition, "typeLine", "typeColumn");
            AppendTypeQualifierField(json, first, ast, position.typePosition, id,
                                     "typeQualifier", "/type-qualifier", sourceFile);
        }
        AppendArenaStringFields(json, first, "name", params[i].first);
        const std::string elementType = ResolveArenaString(params[i].second);
        // A `Type^` parameter spells its type as written, like a pointer
        // local's declaredType; typeInfo describes the pointee.
        const bool pointer = isPointer && i < isPointer->count && (*isPointer)[i];
        AppendStringField(json, first, "dataType", pointer ? elementType + "^" : elementType);
        if (pointer) AppendBoolField(json, first, "isPointer", true);
        AppendFieldName(json, first, "typeInfo");
        AppendDeclarationTypeInfo(json, elementType,
            arraySizes && i < arraySizes->count ? ArraySizes((*arraySizes)[i]) : std::vector<u32>{});
        json << "}";
    }
    json << "]";
}

// A declaration's `@bounds(...)`: where it's written, and the range it
// promises per component, resolved (see Parser::ResolveBounds). A side
// without a bound has `min`/`max` null; a component with a bound on either
// side is never NaN.
inline void AppendBoundsField(std::ostringstream& json, bool& first, const DeclaredBounds* bounds) {
    if (!bounds) return;
    AppendFieldName(json, first, "bounds");
    bool inner = true;
    json << "{";
    AppendPackedPosition(json, inner, bounds->position, "line", "column");
    AppendPackedPosition(json, inner, bounds->endPosition, "endLine", "endColumn");
    AppendFieldName(json, inner, "components");
    json << "[";
    for (u32 c = 0; c < bounds->count && c < 4; c++) {
        const ComponentBounds& component = bounds->components[c];
        if (c > 0) json << ",";
        bool field = true;
        json << "{";
        AppendFieldName(json, field, "component");
        if (bounds->count == 1) {
            json << "null";
        } else {
            json << "\"" << "xyzw"[c] << "\"";
        }
        auto side = [&](const char* value, const char* inclusive, u8 has, u8 exclusive, f64 number) {
            AppendFieldName(json, field, value);
            if (!(component.flags & has)) {
                json << "null";
                AppendFieldName(json, field, inclusive);
                json << "null";
                return;
            }
            AppendDoubleValue(json, number);
            AppendBoolField(json, field, inclusive, !(component.flags & exclusive));
        };
        side("min", "minInclusive", ComponentBounds::HAS_LOW, ComponentBounds::LOW_EXCLUSIVE, component.low);
        side("max", "maxInclusive", ComponentBounds::HAS_HIGH, ComponentBounds::HIGH_EXCLUSIVE, component.high);
        AppendBoolField(json, field, "mayBeNaN",
                        !(component.flags & (ComponentBounds::HAS_LOW | ComponentBounds::HAS_HIGH)));
        json << "}";
    }
    json << "]}";
}

inline void AppendStructFields(std::ostringstream& json, const AST& ast,
                               const ArenaArray<StructFieldData>& fields,
                               const std::string& owner, const char* sourceFile = nullptr) {
    json << "[";
    for (u32 i = 0; i < fields.count; i++) {
        if (i > 0) json << ",";
        bool first = true;
        json << "{";
        const std::string id = owner + "/field:" + std::to_string(i);
        AppendStringField(json, first, "id", id);
        AppendPackedPosition(json, first, fields[i].namePosition, "line", "column");
        AppendPackedPosition(json, first, fields[i].namePosition, "nameLine", "nameColumn");
        AppendPackedPosition(json, first, fields[i].typePosition, "typeLine", "typeColumn");
        AppendTypeQualifierField(json, first, ast, fields[i].typePosition, id,
                                 "typeQualifier", "/type-qualifier", sourceFile);
        AppendArenaStringFields(json, first, "name", fields[i].name);
        AppendStringField(json, first, "dataType", AstReferenceIndex::StructFieldTypeName(ast, fields[i], sourceFile));
        AppendFieldName(json, first, "typeInfo");
        AppendDeclarationTypeInfo(json, AstReferenceIndex::StructFieldTypeName(ast, fields[i], sourceFile),
            fields[i].arraySize != 0 ? std::vector<u32>{fields[i].arraySize} : std::vector<u32>{},
            &fields[i].type);
        AppendUIntField(json, first, "arraySize", fields[i].arraySize);
        AppendBoundsField(json, first, fields[i].bounds);
        json << "}";
    }
    json << "]";
}

inline void AppendPassBlockBindings(std::ostringstream& json,
                                    const ArenaArray<PassBlockBindingData>& bindings) {
    json << "[";
    for (u32 i = 0; i < bindings.count; i++) {
        if (i > 0) json << ",";
        bool first = true;
        json << "{";
        AppendArenaStringFields(json, first, "localName", bindings[i].localName);
        AppendArenaStringFields(json, first, "targetName", bindings[i].targetName);
        json << "}";
    }
    json << "]";
}

inline void AppendFragmentOutputs(std::ostringstream& json,
                                  const ArenaArray<FragmentOutputDeclData>& outputs,
                                  const std::string& owner) {
    json << "[";
    for (u32 i = 0; i < outputs.count; i++) {
        if (i > 0) json << ",";
        bool first = true;
        json << "{";
        AppendStringField(json, first, "id", owner + "/fragment-output:" + std::to_string(i));
        AppendPackedPosition(json, first, outputs[i].namePosition, "line", "column");
        AppendPackedPosition(json, first, outputs[i].namePosition, "nameLine", "nameColumn");
        AppendPackedPosition(json, first, outputs[i].typePosition, "typeLine", "typeColumn");
        AppendArenaStringFields(json, first, "name", outputs[i].name);
        AppendArenaStringFields(json, first, "typeName", outputs[i].typeName);
        AppendFieldName(json, first, "typeInfo");
        AppendTypeInfo(json, outputs[i].typeInfo);
        AppendUIntField(json, first, "location", outputs[i].location);
        json << "}";
    }
    json << "]";
}

inline void AppendVariantDecls(std::ostringstream& json,
                               const AST& ast,
                               const ArenaArray<PipelineVariantDeclData>& decls,
                               u32 depth) {
    json << "[";
    for (u32 i = 0; i < decls.count; i++) {
        if (i > 0) json << ",";
        const PipelineVariantDeclData& decl = decls[i];
        bool first = true;
        json << "{";
        AppendArenaStringFields(json, first, "name", decl.name);
        AppendArenaStringFields(json, first, "typeName", decl.typeName);
        AppendFieldName(json, first, "typeInfo");
        AppendTypeInfo(json, decl.typeInfo);
        if (decl.enumTypeHash != 0) {
            AppendStringField(json, first, "enumTypeName",
                              ReverseLookup::GetString(decl.enumTypeHash));
        }
        AppendNodeField(json, first, "defaultExpr", ast, decl.defaultExpr, depth + 1);
        AppendBoolField(json, first, "defaultResolved", decl.defaultResolved);
        if (decl.defaultResolved) {
            AppendFieldName(json, first, "defaultValue");
            AppendLiteralValue(json, decl.defaultValue);
        }
        json << "}";
    }
    json << "]";
}

inline void AppendVariantRules(std::ostringstream& json,
                               const AST& ast,
                               const ArenaArray<VariantRuleData>& rules,
                               u32 depth) {
    json << "[";
    for (u32 i = 0; i < rules.count; i++) {
        if (i > 0) json << ",";
        const VariantRuleData& rule = rules[i];
        bool first = true;
        json << "{";
        AppendStringField(json, first, "ruleType",
                          rule.type == VariantRuleType::Require ? "REQUIRE" : "CONFLICT");
        AppendNodeField(json, first, "lhs", ast, rule.lhs, depth + 1);
        AppendNodeField(json, first, "rhs", ast, rule.rhs, depth + 1);
        json << "}";
    }
    json << "]";
}

inline void AppendGraphResourceRefs(std::ostringstream& json,
                                    const ArenaArray<GraphResourceRef>& refs) {
    json << "[";
    for (u32 i = 0; i < refs.count; i++) {
        if (i > 0) json << ",";
        bool first = true;
        json << "{";
        AppendArenaStringFields(json, first, "name", refs[i].name);
        AppendStringField(json, first, "access", ReflectionJson::ResourceAccessToString(refs[i].access));
        json << "}";
    }
    json << "]";
}

inline void AppendComputeGraphNodes(std::ostringstream& json,
                                    const ArenaArray<ComputeGraphNode>& nodes) {
    json << "[";
    for (u32 i = 0; i < nodes.count; i++) {
        if (i > 0) json << ",";
        bool first = true;
        json << "{";
        AppendArenaStringFields(json, first, "passName", nodes[i].passName);
        AppendFieldName(json, first, "inputs");
        AppendGraphResourceRefs(json, nodes[i].inputs);
        AppendArenaStringArrayField(json, first, "outputs", nodes[i].outputs);
        json << "}";
    }
    json << "]";
}

//==============================================================================
// Doc comment blocks
//==============================================================================

// One section of a docs block: the summary text (empty tag) or a
// `@tag rest-of-line` entry, with continuation lines folded in.
struct DocsSection {
    std::string tag;
    std::string text;
};

inline void ParseDocsSections(const std::string& text,
                              std::vector<DocsSection>& sections) {
    sections.push_back({"", ""});
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string_view line(text.data() + pos, eol - pos);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
            line.remove_prefix(1);
        }

        if (!line.empty() && line.front() == '@') {
            line.remove_prefix(1);
            size_t tagEnd = 0;
            while (tagEnd < line.size() && line[tagEnd] != ' ' && line[tagEnd] != '\t') {
                tagEnd++;
            }
            size_t textStart = tagEnd;
            while (textStart < line.size() &&
                   (line[textStart] == ' ' || line[textStart] == '\t')) {
                textStart++;
            }
            sections.push_back({std::string(line.substr(0, tagEnd)),
                                std::string(line.substr(textStart))});
        } else if (!line.empty()) {
            std::string& target = sections.back().text;
            if (!target.empty()) target.push_back(' ');
            target.append(line);
        }

        if (eol >= text.size()) break;
        pos = eol + 1;
    }
}

// Emits a "docs" object for documented nodes. Nodes without a docs block
// get no "docs" field at all.
inline void AppendDocsField(std::ostringstream& json, bool& first,
                            const AST& ast, NodeRef ref) {
    u32 textLength = 0;
    const char* textPtr = ast.GetDocsText(ref, &textLength);
    if (textPtr == nullptr) return;

    std::string text(textPtr, textLength);
    std::vector<DocsSection> sections;
    ParseDocsSections(text, sections);

    AppendFieldName(json, first, "docs");
    json << "{";
    bool docsFirst = true;
    AppendStringField(json, docsFirst, "text", text);
    AppendStringField(json, docsFirst, "summary", sections[0].text);

    AppendFieldName(json, docsFirst, "params");
    json << "[";
    bool paramFirst = true;
    for (const DocsSection& section : sections) {
        if (section.tag != "param") continue;
        size_t nameEnd = 0;
        while (nameEnd < section.text.size() &&
               section.text[nameEnd] != ' ' && section.text[nameEnd] != '\t') {
            nameEnd++;
        }
        size_t descStart = nameEnd;
        while (descStart < section.text.size() &&
               (section.text[descStart] == ' ' || section.text[descStart] == '\t')) {
            descStart++;
        }
        AppendComma(json, paramFirst);
        bool paramFieldFirst = true;
        json << "{";
        AppendStringField(json, paramFieldFirst, "name", section.text.substr(0, nameEnd));
        AppendStringField(json, paramFieldFirst, "description", section.text.substr(descStart));
        json << "}";
    }
    json << "]";

    for (const DocsSection& section : sections) {
        if (section.tag == "return" || section.tag == "returns") {
            AppendStringField(json, docsFirst, "returns", section.text);
            break;
        }
    }

    AppendFieldName(json, docsFirst, "tags");
    json << "[";
    bool tagFirst = true;
    for (const DocsSection& section : sections) {
        if (section.tag.empty() || section.tag == "param" ||
            section.tag == "return" || section.tag == "returns") {
            continue;
        }
        AppendComma(json, tagFirst);
        bool tagFieldFirst = true;
        json << "{";
        AppendStringField(json, tagFieldFirst, "tag", section.tag);
        AppendStringField(json, tagFieldFirst, "text", section.text);
        json << "}";
    }
    json << "]";

    json << "}";
}

// Packed position of a node's name token, or 0 for unnamed nodes. Kinds
// whose primary position is not the name (keyword, type, '.', '::') record
// it separately while parsing; the rest are positioned at the name.
inline u32 NodeNamePosition(const AST& ast, NodeRef ref) {
    if (u32 recorded = ast.GetNamePosition(ref)) return recorded;
    switch (ref.Type()) {
        case ASTNodeType::IDENTIFIER:
        case ASTNodeType::FUNCTION:
        case ASTNodeType::MODULE_FUNCTION:
        case ASTNodeType::FUNCTION_CALL:
        case ASTNodeType::RESOURCE_DECL:
        case ASTNodeType::ENUM_DECL:
        case ASTNodeType::VARIANT_DECL:
        case ASTNodeType::CONSTRAINT_DECL:
            return AST::PackPosition(ast.GetLine(ref), ast.GetColumn(ref));
        default:
            return 0;
    }
}

inline bool IsDeclarationWithSource(ASTNodeType type) {
    switch (type) {
        case ASTNodeType::MODULE:
        case ASTNodeType::PIPELINE:
        case ASTNodeType::PASS:
        case ASTNodeType::FUNCTION:
        case ASTNodeType::MODULE_FUNCTION:
        case ASTNodeType::STRUCT_DECL:
        case ASTNodeType::ENUM_DECL:
        case ASTNodeType::CONSTRAINT_DECL:
        case ASTNodeType::ATTRIBUTE_DECL:
        case ASTNodeType::RESOURCE_DECL:
        case ASTNodeType::VARIABLE_DECL:
            return true;
        default:
            return false;
    }
}

// A named constant folded to this literal (or, for a vector constant, this
// constructor call) while parsing: keep the written name as a positioned
// IDENTIFIER occurrence.
inline void AppendFoldedFromField(std::ostringstream& json, bool& first,
                                  const AST& ast, NodeRef ref, u32 depth) {
    const FoldedConstantData* folded = ast.FindFoldedConstant(ref);
    if (!folded) return;
    AppendFieldName(json, first, "foldedFrom");
    bool foldedFirst = true;
    json << "{";
    AppendStringField(json, foldedFirst, "id", AstReferenceIndex::FoldedConstantId(ref));
    AppendStringField(json, foldedFirst, "type", "IDENTIFIER");
    AppendPackedPosition(json, foldedFirst, folded->namePosition, "line", "column");
    AppendPackedPosition(json, foldedFirst, folded->namePosition, "nameLine", "nameColumn");
    AppendArenaStringFields(json, foldedFirst, "name", folded->name);
    AppendStringField(json, foldedFirst, "identifierKind", "NONE");
    if (folded->qualifier.IsValid()) {
        AppendNodeField(json, foldedFirst, "qualifier", ast, folded->qualifier, depth);
    }
    json << "}";
}

inline void AppendCommonNodeFields(std::ostringstream& json, bool& first,
                                   const AST& ast, NodeRef ref) {
    AppendStringField(json, first, "id", NodeRefId(ref));
    AppendStringField(json, first, "type", ASTNodeTypeToString(ref.Type()));
    AppendUIntField(json, first, "index", ref.Index());
    AppendUIntField(json, first, "line", ast.GetLine(ref));
    AppendUIntField(json, first, "column", ast.GetColumn(ref));
    u32 endLine = ast.GetEndLine(ref);
    u32 endColumn = ast.GetEndColumn(ref);
    if (endLine != 0 || endColumn != 0) {
        AppendUIntField(json, first, "endLine", endLine);
        AppendUIntField(json, first, "endColumn", endColumn);
    }
    // VARIABLE_DECL reports its own name/type positions.
    if (ref.Type() != ASTNodeType::VARIABLE_DECL) {
        AppendPackedPosition(json, first, NodeNamePosition(ast, ref), "nameLine", "nameColumn");
    }
    if (IsDeclarationWithSource(ref.Type())) {
        AppendSourceFileFields(json, first, ast, ref);
    }
    AppendDocsField(json, first, ast, ref);
}

inline void AppendNode(std::ostringstream& json, const AST& ast, NodeRef ref, u32 depth) {
    if (ref.IsNull()) {
        json << "null";
        return;
    }

    if (depth > 2048) {
        json << "{\"error\":\"AST recursion depth exceeded\",\"ref\":\"";
        json << ReflectionJson::EscapeJsonString(NodeRefId(ref)) << "\"}";
        return;
    }

    bool first = true;
    json << "{";
    AppendCommonNodeFields(json, first, ast, ref);

    switch (ref.Type()) {
        case ASTNodeType::IDENTIFIER: {
            const IdentifierData& node = ast.GetIdentifier(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendStringField(json, first, "identifierKind",
                              SpecialIdentifierToString(node.identifierKind));
            break;
        }
        case ASTNodeType::LITERAL: {
            AppendFieldName(json, first, "literal");
            AppendLiteralValue(json, ast.GetLiteral(ref).value);
            AppendFoldedFromField(json, first, ast, ref, depth);
            break;
        }
        case ASTNodeType::BINARY_OP: {
            const BinaryOpData& node = ast.GetBinaryOp(ref);
            AppendStringField(json, first, "op", BinaryOpToString(node.op));
            AppendNodeField(json, first, "left", ast, node.left, depth);
            AppendNodeField(json, first, "right", ast, node.right, depth);
            break;
        }
        case ASTNodeType::UNARY_OP: {
            const UnaryOpData& node = ast.GetUnaryOp(ref);
            AppendStringField(json, first, "op", UnaryOpToString(node.op));
            AppendNodeField(json, first, "operand", ast, node.operand, depth);
            break;
        }
        case ASTNodeType::TERNARY_EXPRESSION: {
            const TernaryExprData& node = ast.GetTernaryExpression(ref);
            AppendNodeField(json, first, "condition", ast, node.condition, depth);
            AppendNodeField(json, first, "trueExpr", ast, node.trueExpr, depth);
            AppendNodeField(json, first, "falseExpr", ast, node.falseExpr, depth);
            break;
        }
        case ASTNodeType::MEMBER_ACCESS: {
            const MemberAccessData& node = ast.GetMemberAccess(ref);
            AppendNodeField(json, first, "object", ast, node.object, depth);
            AppendArenaStringFields(json, first, "member", node.member);
            AppendBoolField(json, first, "isModuleQualified", node.isModuleQualified);
            break;
        }
        case ASTNodeType::ARRAY_ACCESS: {
            const ArrayAccessData& node = ast.GetArrayAccess(ref);
            AppendNodeField(json, first, "array", ast, node.array, depth);
            AppendNodeField(json, first, "indexExpr", ast, node.index, depth);
            break;
        }
        case ASTNodeType::ASSIGNMENT: {
            const AssignmentData& node = ast.GetAssignment(ref);
            AppendNodeField(json, first, "target", ast, node.target, depth);
            AppendNodeField(json, first, "value", ast, node.value, depth);
            AppendStringField(json, first, "interpolation",
                              InterpolationModeToString(node.interpolation));
            AppendStringField(json, first, "sampling",
                              InterpolationSamplingToString(node.sampling));
            break;
        }
        case ASTNodeType::RETURN: {
            const AssignmentData& node = ast.GetAssignment(ref);
            AppendNodeField(json, first, "value", ast, node.value, depth);
            break;
        }
        case ASTNodeType::BLOCK:
        case ASTNodeType::EVAL_BLOCK:
            AppendNodeArrayField(json, first, "statements", ast,
                                 ast.GetBlock(ref).statements, depth);
            break;
        case ASTNodeType::IF_STATEMENT:
        case ASTNodeType::EVAL_IF: {
            const BlockData& node = ast.GetBlock(ref);
            if (node.statements.count > 0) {
                AppendNodeField(json, first, "condition", ast, node.statements[0], depth);
            }
            if (node.statements.count > 1) {
                AppendNodeField(json, first, "thenBranch", ast, node.statements[1], depth);
            }
            if (node.statements.count > 2) {
                AppendNodeField(json, first, "elseBranch", ast, node.statements[2], depth);
            }
            // These are aliases of the named fields above. Recursively
            // serializing them again doubles the subtree at every nested if.
            AppendFieldName(json, first, "statements");
            json << "[";
            for (u32 i = 0; i < node.statements.count; ++i) {
                if (i) json << ",";
                if (node.statements[i].IsNull()) {
                    json << "null";
                    continue;
                }
                json << "{\"ref\":";
                AppendStringValue(json, NodeRefId(node.statements[i]));
                json << "}";
            }
            json << "]";
            break;
        }
        case ASTNodeType::FUNCTION_CALL: {
            const FunctionCallData& node = ast.GetFunctionCall(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendNodeArrayField(json, first, "arguments", ast, node.arguments, depth);
            if ((node.flags & FunctionCallFlags::IS_MODULE_FUNCTION) != 0 &&
                node.moduleObject.Type() == ASTNodeType::IDENTIFIER) {
                AppendStringField(json, first, "moduleName",
                                  ResolveArenaString(ast.GetIdentifier(node.moduleObject).name));
                AppendNodeField(json, first, "qualifier", ast, node.moduleObject, depth);
            } else if ((node.flags & FunctionCallFlags::IS_METHOD_CALL) != 0 &&
                       node.moduleObject.IsValid()) {
                AppendNodeField(json, first, "receiver", ast, node.moduleObject, depth);
            }
            AppendFoldedFromField(json, first, ast, ref, depth);
            break;
        }
        case ASTNodeType::VARIABLE_DECL: {
            const VariableDeclData& node = ast.GetVariableDecl(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            const std::string elementType = AstReferenceIndex::QualifiedTypeName(ast,
                ResolveArenaString(node.type), node.typePosition, ast.GetDeclarationSource(ref));
            AppendStringField(json, first, "declaredType", elementType);
            AppendFieldName(json, first, "typeInfo");
            AppendDeclarationTypeInfo(json, elementType, ArraySizes(node.arraySizes));
            AppendTypeQualifierField(json, first, ast, node.typePosition, NodeRefId(ref),
                                     "typeQualifier", "/type-qualifier", ast.GetDeclarationSource(ref));
            if (node.typePosition != 0) {
                u32 typeLine = 0, typeColumn = 0;
                AST::UnpackPosition(node.typePosition, typeLine, typeColumn);
                AppendUIntField(json, first, "typeLine", typeLine);
                AppendUIntField(json, first, "typeColumn", typeColumn);
            }
            if (node.namePosition != 0) {
                u32 nameLine = 0, nameColumn = 0;
                AST::UnpackPosition(node.namePosition, nameLine, nameColumn);
                AppendUIntField(json, first, "nameLine", nameLine);
                AppendUIntField(json, first, "nameColumn", nameColumn);
            }
            AppendBoolField(json, first, "isConst", node.isConst);
            AppendBoolField(json, first, "isEval", node.isEval);
            AppendStringField(json, first, "storageClass",
                              StorageClassToString(node.storageClass));
            AppendUIntField(json, first, "arrayDimensions", node.arrayDimensions);
            AppendUIntField(json, first, "arrayLength", node.arrayLength);
            AppendNodeField(json, first, "initializer", ast, node.initializer, depth);
            break;
        }
        case ASTNodeType::VERTEX_STAGE:
        case ASTNodeType::FRAGMENT_STAGE:
        case ASTNodeType::COMPUTE_STAGE: {
            const ShaderStageData& node = ast.GetShaderStage(ref);
            AppendNodeField(json, first, "body", ast, node.body, depth);
            AppendArenaStringFields(json, first, "inheritsFrom", node.inheritsFrom);
            AppendBoolField(json, first, "isInherited", node.isInherited);
            AppendBoolField(json, first, "isDeferred", node.isDeferred);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendUIntField(json, first, "workgroupSizeX", node.workgroupSizeX);
            AppendUIntField(json, first, "workgroupSizeY", node.workgroupSizeY);
            AppendUIntField(json, first, "workgroupSizeZ", node.workgroupSizeZ);
            AppendNodeField(json, first, "deferredExpr", ast, node.deferredExpr, depth);
            break;
        }
        case ASTNodeType::ATTRIBUTE_DECL: {
            const AttributeDeclData& node = ast.GetAttributeDecl(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendArenaStringFields(json, first, "dataType", node.dataType);
            if (node.compression.nameHash == 0) {
                AppendFieldName(json, first, "compression");
                json << "null";
            } else {
                AppendArenaStringFields(json, first, "compression", node.compression);
            }
            AppendUIntField(json, first, "attributeIndex", node.attributeIndex);
            AppendBoolField(json, first, "isInstance", node.isInstance);
            AppendBoundsField(json, first, node.bounds);
            break;
        }
        case ASTNodeType::RESOURCE_DECL: {
            const ResourceDeclData& node = ast.GetResourceDecl(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendArenaStringFields(json, first, "typeName", node.typeName);
            AppendFieldName(json, first, "typeInfo");
            AppendDeclarationTypeInfo(json, AstReferenceIndex::GetResourcePayloadTypeName(node.typeName).ToString(),
                                      ArraySizes(node.arraySizes));
            AppendPackedPosition(json, first, node.typePosition, "typeLine", "typeColumn");
            AppendTypeQualifierField(json, first, ast, node.payloadTypePosition, NodeRefId(ref),
                                     "typeQualifier", "/type-qualifier", ast.GetDeclarationSource(ref));
            AppendUIntField(json, first, "resourceIndex", node.resourceIndex);
            AppendBoundsField(json, first, node.bounds);
            break;
        }
        case ASTNodeType::FOR_CSTYLE: {
            const ForCStyleData& node = ast.GetForCStyle(ref);
            AppendNodeField(json, first, "init", ast, node.init, depth);
            AppendNodeField(json, first, "condition", ast, node.condition, depth);
            AppendNodeField(json, first, "increment", ast, node.increment, depth);
            AppendNodeField(json, first, "body", ast, node.body, depth);
            AppendBoolField(json, first, "isEval", node.isEval);
            AppendBoolField(json, first, "isWhile", node.isWhile);
            break;
        }
        case ASTNodeType::FOR_RANGE: {
            const ForRangeData& node = ast.GetForRange(ref);
            AppendNodeField(json, first, "iteratorVar", ast, node.iteratorVar, depth);
            AppendNodeField(json, first, "rangeStart", ast, node.rangeStart, depth);
            AppendNodeField(json, first, "rangeEnd", ast, node.rangeEnd, depth);
            AppendNodeField(json, first, "step", ast, node.step, depth);
            AppendNodeField(json, first, "body", ast, node.body, depth);
            AppendBoolField(json, first, "inclusive", node.inclusive);
            AppendBoolField(json, first, "isEval", node.isEval);
            break;
        }
        case ASTNodeType::FOR_COLLECTION: {
            const ForCollectionData& node = ast.GetForCollection(ref);
            AppendNodeField(json, first, "iteratorVar", ast, node.iteratorVar, depth);
            AppendNodeField(json, first, "collection", ast, node.collection, depth);
            AppendNodeField(json, first, "body", ast, node.body, depth);
            AppendUIntField(json, first, "length", node.length);
            AppendBoolField(json, first, "isEval", node.isEval);
            break;
        }
        case ASTNodeType::LOOP: {
            const LoopData& node = ast.GetLoop(ref);
            AppendNodeField(json, first, "count", ast, node.count, depth);
            AppendNodeField(json, first, "body", ast, node.body, depth);
            AppendNodeField(json, first, "untilCondition", ast, node.untilCondition, depth);
            AppendBoolField(json, first, "isEval", node.isEval);
            break;
        }
        case ASTNodeType::FUNCTION:
        case ASTNodeType::MODULE_FUNCTION: {
            const FunctionDeclData& node = ast.GetFunction(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendFieldName(json, first, "parameters");
            AppendFunctionParameters(json, ast, node.parameters, NodeRefId(ref) + "/parameter:",
                                     &node.parameterPositions, &node.parameterArraySizes, ast.GetDeclarationSource(ref),
                                     &node.parameterIsPointer);
            const std::string returnType = FunctionReturnTypeToString(ast, node, ast.GetDeclarationSource(ref));
            AppendStringField(json, first, "returnType", returnType);
            AppendFieldName(json, first, "returnTypeInfo");
            AppendDeclarationTypeInfo(json, returnType);
            AppendPackedPosition(json, first, node.returnTypePosition,
                                 "returnTypeLine", "returnTypeColumn");
            AppendTypeQualifierField(json, first, ast, node.returnTypePosition, NodeRefId(ref),
                                     "returnTypeQualifier", "/return-type-qualifier", ast.GetDeclarationSource(ref));
            AppendNodeField(json, first, "body", ast, node.body, depth);
            AppendBoolField(json, first, "isEval", node.isEval);
            AppendBoolField(json, first, "isStructMethod", node.isStructMethod);
            AppendBoolField(json, first, "isConstMethod", node.isConstMethod);
            break;
        }
        case ASTNodeType::STRUCT_DECL: {
            const StructDeclData& node = ast.GetStructDecl(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendFieldName(json, first, "fields");
            AppendStructFields(json, ast, node.fields, NodeRefId(ref), ast.GetDeclarationSource(ref));
            AppendNodeArrayField(json, first, "methods", ast, node.methods, depth);
            break;
        }
        case ASTNodeType::CONSTRAINT_DECL: {
            const ConstraintDeclData& node = ast.GetConstraintDecl(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendUIntField(json, first, "allowedTypes", node.allowedTypes);
            break;
        }
        case ASTNodeType::PASS: {
            const PassData& node = ast.GetPass(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendArenaStringArrayField(json, first, "usedAttributes", node.usedAttributes,
                                        NodeRefId(ref) + "/used-attribute:",
                                        &node.usedAttributePositions);
            AppendArenaStringArrayField(json, first, "usedResources", node.usedResources);
            AppendFieldName(json, first, "fragmentOutputs");
            AppendFragmentOutputs(json, node.fragmentOutputs, NodeRefId(ref));
            AppendNodeArrayField(json, first, "consts", ast, node.consts, depth);
            AppendNodeArrayField(json, first, "functions", ast, node.functions, depth);
            AppendFieldName(json, first, "attributeBindings");
            AppendPassBlockBindings(json, node.attributeBindings);
            AppendFieldName(json, first, "resourceBindings");
            AppendPassBlockBindings(json, node.resourceBindings);
            AppendFieldName(json, first, "variantBindings");
            AppendPassBlockBindings(json, node.variantBindings);
            AppendNodeField(json, first, "vertexShader", ast, node.vertexShader, depth);
            AppendNodeField(json, first, "fragmentShader", ast, node.fragmentShader, depth);
            AppendNodeField(json, first, "computeShader", ast, node.computeShader, depth);
            AppendNodeField(json, first, "passBlockCall", ast, node.passBlockCall, depth);
            AppendUIntField(json, first, "optionalAttributesMask", node.optionalAttributesMask);
            AppendUIntField(json, first, "optionalResourcesMask", node.optionalResourcesMask);
            if (!node.extendedOptionalResources.Empty()) {
                AppendFieldName(json, first, "optionalResourceMaskWords");
                json << '[' << node.optionalResourcesMask;
                for (u32 word : node.extendedOptionalResources.words) json << ',' << word;
                json << ']';
            }
            AppendBoolField(json, first, "hasFragmentOutputs", node.hasFragmentOutputs);
            AppendBoolField(json, first, "isPassBlockInstance", node.isPassBlockInstance);
            break;
        }
        case ASTNodeType::PIPELINE: {
            const PipelineData& node = ast.GetPipeline(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendArenaStringArrayField(json, first, "imports", node.imports, NodeRefId(ref) + "/import:",
                                        &node.importPositions);
            AppendFieldName(json, first, "usingImports");
            AppendUsingImports(json, node.usingImports, node.usingSites, NodeRefId(ref));
            AppendNodeArrayField(json, first, "consts", ast, node.consts, depth);
            AppendNodeArrayField(json, first, "attributes", ast, node.attributes, depth);
            AppendNodeArrayField(json, first, "resources", ast, node.resources, depth);
            AppendFieldName(json, first, "variantDecls");
            AppendVariantDecls(json, ast, node.variantDecls, depth);
            AppendFieldName(json, first, "variantRules");
            AppendVariantRules(json, ast, node.variantRules, depth);
            AppendNodeArrayField(json, first, "passes", ast, node.passes, depth);
            AppendNodeArrayField(json, first, "functions", ast, node.functions, depth);
            AppendNodeArrayField(json, first, "enums", ast, node.enums, depth);
            AppendNodeArrayField(json, first, "structs", ast, node.structs, depth);
            AppendNodeArrayField(json, first, "constraints", ast, node.constraints, depth);
            AppendNodeField(json, first, "computeGraph", ast, node.computeGraph, depth);
            break;
        }
        case ASTNodeType::MODULE: {
            const ModuleNodeData& node = ast.GetModule(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendArenaStringArrayField(json, first, "imports", node.imports, NodeRefId(ref) + "/import:",
                                        &node.importPositions);
            AppendFieldName(json, first, "usingImports");
            AppendUsingImports(json, node.usingImports, node.usingSites, NodeRefId(ref));
            AppendNodeArrayField(json, first, "consts", ast, node.consts, depth);
            AppendNodeArrayField(json, first, "functions", ast, node.functions, depth);
            AppendNodeArrayField(json, first, "structs", ast, node.structs, depth);
            AppendNodeArrayField(json, first, "enums", ast, node.enums, depth);
            AppendNodeArrayField(json, first, "attributes", ast, node.attributes, depth);
            AppendNodeArrayField(json, first, "resources", ast, node.resources, depth);
            AppendFieldName(json, first, "variantDecls");
            AppendVariantDecls(json, ast, node.variantDecls, depth);
            AppendFieldName(json, first, "variantRules");
            AppendVariantRules(json, ast, node.variantRules, depth);
            break;
        }
        case ASTNodeType::ENUM_DECL: {
            const EnumDeclData& node = ast.GetEnumDecl(ref);
            AppendArenaStringFields(json, first, "name", node.name);
            AppendStringField(json, first, "underlyingType",
                              CoreTypeToString(node.underlyingType));
            AppendNodeArrayField(json, first, "variants", ast, node.variants, depth);
            AppendNodeArrayField(json, first, "methods", ast, node.methods, depth);
            AppendFieldName(json, first, "associatedTypes");
            AppendCoreTypeArray(json, node.associatedTypes);
            break;
        }
        case ASTNodeType::VARIANT_DECL: {
            const EnumDeclData& node = ast.GetEnumDecl(ref);
            AppendArenaStringFields(json, first, "name", node.currentVariant.name);
            // The member's value, written or computed (the previous one's
            // plus one), signed for an `: int` enum.
            if (node.currentVariant.valueSigned) {
                AppendIntField(json, first, "value", static_cast<s32>(node.currentVariant.value));
            } else {
                AppendUIntField(json, first, "value", node.currentVariant.value);
            }
            AppendBoolField(json, first, "valueWritten", node.currentVariant.hasExplicitValue);
            AppendFieldName(json, first, "associatedTypes");
            AppendCoreTypeArray(json, node.currentVariant.associatedTypes);
            break;
        }
        case ASTNodeType::PATTERN_MATCH:
        case ASTNodeType::PATTERN_MATCH_ARM: {
            const PatternMatchData& node = ast.GetPatternMatch(ref);
            AppendArenaStringFields(json, first, "scrutinee", node.scrutinee);
            AppendNodeArrayField(json, first, "arms", ast, node.arms, depth);
            AppendNodeField(json, first, "defaultArm", ast, node.defaultArm, depth);
            AppendNodeField(json, first, "body", ast, node.body, depth);
            AppendFieldName(json, first, "bindings");
            AppendFunctionParameters(json, ast, node.bindings, NodeRefId(ref) + "/binding:");
            AppendNodeArrayField(json, first, "statements", ast, node.statements, depth);
            AppendArenaStringFields(json, first, "variantName", node.variantName);
            AppendBoolField(json, first, "isEval", node.isEval);
            AppendBoolField(json, first, "isDefault", node.isDefault);
            break;
        }
        case ASTNodeType::TYPE_PATTERN_MATCH: {
            const TypePatternMatchData& node = ast.GetTypePatternMatch(ref);
            AppendNodeArrayField(json, first, "arms", ast, node.arms, depth);
            AppendNodeField(json, first, "defaultArm", ast, node.defaultArm, depth);
            break;
        }
        case ASTNodeType::TYPE_PATTERN_ARM: {
            const TypePatternArmData& node = ast.GetTypePatternArm(ref);
            AppendStringField(json, first, "matchType", CoreTypeToString(node.matchType));
            AppendNodeField(json, first, "body", ast, node.body, depth);
            AppendBoolField(json, first, "isDefault", node.isDefault);
            break;
        }
        case ASTNodeType::SWITCH_CASE: {
            const SwitchCaseData& node = ast.GetSwitchCase(ref);
            AppendNodeArrayField(json, first, "values", ast, node.values, depth);
            AppendNodeField(json, first, "body", ast, node.body, depth);
            AppendBoolField(json, first, "isDefault", node.isDefault);
            break;
        }
        case ASTNodeType::SWITCH: {
            const SwitchData& node = ast.GetSwitch(ref);
            AppendNodeField(json, first, "expression", ast, node.expression, depth);
            AppendNodeArrayField(json, first, "cases", ast, node.cases, depth);
            AppendNodeField(json, first, "defaultCase", ast, node.defaultCase, depth);
            AppendBoolField(json, first, "isExhaustive", node.isExhaustive);
            break;
        }
        case ASTNodeType::COMPUTE_GRAPH: {
            const ComputeGraphData& node = ast.GetComputeGraph(ref);
            AppendFieldName(json, first, "nodes");
            AppendComputeGraphNodes(json, node.nodes);
            break;
        }
        case ASTNodeType::BREAK_STATEMENT:
        case ASTNodeType::SKIP_STATEMENT:
        case ASTNodeType::DISCARD_STATEMENT:
            break;
        default:
            AppendStringField(json, first, "warning", "unhandled AST node type");
            break;
    }

    json << "}";
}

inline void AppendNodeCounts(std::ostringstream& json, const AST& ast) {
    bool first = true;
    json << "{";
    AppendUIntField(json, first, "total", ast.nodeCount);
    AppendUIntField(json, first, "identifiers", ast.identifiers.count);
    AppendUIntField(json, first, "literals", ast.literals.count);
    AppendUIntField(json, first, "binaryOps", ast.binaryOps.count);
    AppendUIntField(json, first, "unaryOps", ast.unaryOps.count);
    AppendUIntField(json, first, "ternaryExprs", ast.ternaryExprs.count);
    AppendUIntField(json, first, "memberAccesses", ast.memberAccesses.count);
    AppendUIntField(json, first, "arrayAccesses", ast.arrayAccesses.count);
    AppendUIntField(json, first, "assignments", ast.assignments.count);
    AppendUIntField(json, first, "shaderStages", ast.shaderStages.count);
    AppendUIntField(json, first, "blocks", ast.blocks.count);
    AppendUIntField(json, first, "variableDecls", ast.variableDecls.count);
    AppendUIntField(json, first, "functionCalls", ast.functionCalls.count);
    AppendUIntField(json, first, "attributeDecls", ast.attributeDecls.count);
    AppendUIntField(json, first, "resourceDecls", ast.resourceDecls.count);
    AppendUIntField(json, first, "forCStyles", ast.forCStyles.count);
    AppendUIntField(json, first, "forRanges", ast.forRanges.count);
    AppendUIntField(json, first, "forCollections", ast.forCollections.count);
    AppendUIntField(json, first, "loops", ast.loops.count);
    AppendUIntField(json, first, "functions", ast.functions.count);
    AppendUIntField(json, first, "structDecls", ast.structDecls.count);
    AppendUIntField(json, first, "constraintDecls", ast.constraintDecls.count);
    AppendUIntField(json, first, "passes", ast.passes.count);
    AppendUIntField(json, first, "modules", ast.modules.count);
    AppendUIntField(json, first, "enumDecls", ast.enumDecls.count);
    AppendUIntField(json, first, "patternMatches", ast.patternMatches.count);
    AppendUIntField(json, first, "typePatternMatches", ast.typePatternMatches.count);
    AppendUIntField(json, first, "typePatternArms", ast.typePatternArms.count);
    AppendUIntField(json, first, "switchCases", ast.switchCases.count);
    AppendUIntField(json, first, "switches", ast.switches.count);
    AppendUIntField(json, first, "pipelines", ast.pipelines.count);
    AppendUIntField(json, first, "computeGraphs", ast.computeGraphs.count);
    json << "}";
}

inline void AppendReferenceIndex(std::ostringstream& json, const AST& ast,
                                 const std::string& sourceFile) {
    const AstReferenceIndex::Index referenceIndex = AstReferenceIndex::Build(ast);
    bool first = true;
    json << "{";
    AppendStringField(json, first, "format", "bwsl.references.v1");
    AppendStringField(json, first, "unit", sourceFile);
    AppendStringField(json, first, "nodeIdFormat", "TYPE:index");
    AppendStringField(json, first, "syntheticIdFormat",
                      "<owner-id>/<kind>:<index-or-name>");
    AppendStringField(json, first, "stableIdFormat",
                      "qualified semantic path for externally addressable symbols");

    AppendFieldName(json, first, "symbols");
    json << "[";
    for (size_t i = 0; i < referenceIndex.symbols.size(); i++) {
        if (i > 0) json << ",";
        const AstReferenceIndex::Symbol& symbol = referenceIndex.symbols[i];
        bool symbolFirst = true;
        json << "{";
        AppendStringField(json, symbolFirst, "id", symbol.id);
        AppendStringField(json, symbolFirst, "kind", symbol.kind);
        AppendStringField(json, symbolFirst, "name", symbol.name);
        if (!symbol.declaration.empty()) {
            AppendStringField(json, symbolFirst, "declaration", symbol.declaration);
        }
        if (!symbol.owner.empty()) {
            AppendStringField(json, symbolFirst, "owner", symbol.owner);
        }
        if (!symbol.type.empty()) {
            AppendStringField(json, symbolFirst, "type", symbol.type);
            if (symbol.kind == "resource") {
                AppendFieldName(json, symbolFirst, "typeInfo");
                AppendDeclarationTypeInfo(json, AstReferenceIndex::GetResourcePayloadTypeName(
                    ArenaString::MakeHashOnly(symbol.type)).ToString(), symbol.arraySizes);
            } else if (symbol.kind == "parameter" || symbol.kind == "variable" || symbol.kind == "constant" ||
                symbol.kind == "struct-field" || symbol.kind == "function" || symbol.kind == "method" ||
                symbol.kind == "loop-iterator") {
                AppendFieldName(json, symbolFirst, "typeInfo");
                AppendDeclarationTypeInfo(json, symbol.type, symbol.arraySizes);
            }
        }
        if (!symbol.stableId.empty()) {
            AppendStringField(json, symbolFirst, "stableId", symbol.stableId);
        }
        if (!symbol.definitions.empty()) {
            AppendFieldName(json, symbolFirst, "definitions");
            json << "[";
            for (size_t definitionIndex = 0;
                 definitionIndex < symbol.definitions.size(); definitionIndex++) {
                if (definitionIndex > 0) json << ",";
                AppendStringValue(json, symbol.definitions[definitionIndex]);
            }
            json << "]";
        }
        json << "}";
    }
    json << "]";

    AppendFieldName(json, first, "references");
    json << "[";
    for (size_t i = 0; i < referenceIndex.references.size(); i++) {
        if (i > 0) json << ",";
        const AstReferenceIndex::Reference& reference = referenceIndex.references[i];
        bool referenceFirst = true;
        json << "{";
        AppendStringField(json, referenceFirst, "from", reference.from);
        AppendStringField(json, referenceFirst, "to", reference.to);
        AppendStringField(json, referenceFirst, "role", reference.role);
        json << "}";
    }
    json << "]";
    json << "}";
}

inline std::string SerializeASTJson(const AST& ast, NodeRef root,
                                    const std::string& sourceFile) {
    std::ostringstream json;
    bool first = true;
    json << "{";
    g_documentSourceFile = &sourceFile;
    AppendStringField(json, first, "schema", "bwsl.ast.v3");
    AppendStringField(json, first, "sourceFile", sourceFile);
    // Retained for v2 consumers; roots is the document-level entry point.
    AppendFieldName(json, first, "root");
    AppendNode(json, ast, root, 0);
    AppendFieldName(json, first, "roots");
    std::vector<NodeRef> roots;
    for (u32 i = 0; i < ast.documentRoots.count; i++) roots.push_back(ast.documentRoots[i]);
    std::stable_sort(roots.begin(), roots.end(), [&](NodeRef a, NodeRef b) {
        if (ast.GetLine(a) != ast.GetLine(b)) return ast.GetLine(a) < ast.GetLine(b);
        return ast.GetColumn(a) < ast.GetColumn(b);
    });
    json << "[";
    for (size_t i = 0; i < roots.size(); i++) {
        if (i > 0) json << ",";
        AppendStringValue(json, NodeRefId(roots[i]));
    }
    json << "]";

    AppendFieldName(json, first, "modules");
    json << "[";
    for (u32 i = 0; i < ast.modules.count; i++) {
        if (i > 0) json << ",";
        AppendNode(json, ast, NodeRef(ASTNodeType::MODULE, i), 0);
    }
    json << "]";

    AppendFieldName(json, first, "pipelines");
    json << "[";
    for (u32 i = 0; i < ast.pipelines.count; i++) {
        if (i > 0) json << ",";
        AppendNode(json, ast, NodeRef(ASTNodeType::PIPELINE, i), 0);
    }
    json << "]";

    AppendFieldName(json, first, "nodeCounts");
    AppendNodeCounts(json, ast);

    AppendFieldName(json, first, "referenceIndex");
    AppendReferenceIndex(json, ast, sourceFile);
    json << "}";
    g_documentSourceFile = nullptr;
    return json.str();
}

} // namespace BWSL::AstJson
