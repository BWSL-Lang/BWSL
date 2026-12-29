#pragma once

#include "bwsl_ast_soa.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace BWSL::AstReferenceIndex {

// Semantic references are deliberately kept outside the AST.  This model is
// shared by AST JSON and the name-validation pass. Validation walks every
// declaration, including functions that shader lowering never reaches.
struct Symbol {
    std::string id;
    std::string kind;
    std::string name;
    std::string declaration;
    std::string owner;
    std::string type;
    std::vector<std::string> definitions;
    // Present for externally addressable declarations. This is the stable
    // sidecar mapping for caches spanning compiler invocations; local syntax
    // continues to use the compact TYPE:index ID above.
    std::string stableId;
    std::vector<u32> arraySizes;

    Symbol() = default;
    Symbol(std::string symbolId, std::string symbolKind, std::string symbolName,
           std::string symbolDeclaration, std::string symbolOwner,
           std::string symbolType, std::vector<std::string> symbolDefinitions = {},
           std::string symbolStableId = {})
        : id(std::move(symbolId)), kind(std::move(symbolKind)), name(std::move(symbolName)),
          declaration(std::move(symbolDeclaration)), owner(std::move(symbolOwner)),
          type(std::move(symbolType)), definitions(std::move(symbolDefinitions)),
          stableId(std::move(symbolStableId)) {}
};

struct Reference {
    std::string from;
    std::string to;
    std::string role;
};

struct Index {
    std::vector<Symbol> symbols;
    std::vector<Reference> references;
};

inline const char* NodeTypeName(ASTNodeType type) {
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

inline std::string NodeId(NodeRef ref) {
    if (ref.IsNull()) return {};
    return std::string(NodeTypeName(ref.Type())) + ":" + std::to_string(ref.Index());
}

// Synthetic occurrence of a constant name whose use was folded to `literal`.
inline std::string FoldedConstantId(NodeRef literal) {
    return NodeId(literal) + "/folded-constant";
}

inline std::string ResolveName(const ArenaString& value) {
    return ReverseLookup::GetString(value.nameHash);
}

inline std::string SourceTypeName(CoreType type) {
    std::string result = CoreTypeToString(type);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return result;
}

inline bool IsBuiltinValueType(CoreType type) {
    return type != CoreType::INVALID && type != CoreType::CUSTOM &&
           type != CoreType::ENUM && type != CoreType::CONSTRAINT;
}

inline CoreType BuiltinTypeFromName(const std::string& name) {
    for (u32 i = 1; i < static_cast<u32>(CoreType::COUNT); i++) {
        CoreType core = static_cast<CoreType>(i);
        if (IsBuiltinValueType(core) && SourceTypeName(core) == name) return core;
    }
    return CoreType::INVALID;
}

// Result type of an intrinsic call from its stdlib entry: the fixed return
// type when there is one, else the widest argument the return mask accepts
// (normalize, lerp, smoothstep), else the mask's type of that argument's width
// (asfloat, isnan). texture_size follows its texture's dimensions. Empty when
// the arguments are untyped.
inline std::string IntrinsicResultType(const StdLib::IntrinsicData& intrinsic,
                                       const std::vector<std::string>& argumentTypes) {
    const TypeMask returns = intrinsic.returnTypes;
    if (returns == 0) return {};
    if (intrinsic.enumIndex == static_cast<u8>(StdLib::Intrinsic::TEXTURE_SIZE)) {
        // Texture types are spelled in camel case (texture3D).
        std::string texture = argumentTypes.empty() ? std::string() : argumentTypes[0];
        std::transform(texture.begin(), texture.end(), texture.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return SourceTypeName(StdLib::TextureSizeType(BuiltinTypeFromName(texture)));
    }
    if ((returns & (returns - 1)) == 0) {
        for (u32 i = 1; i < static_cast<u32>(CoreType::COUNT); i++) {
            CoreType core = static_cast<CoreType>(i);
            if (mask(core) == returns) {
                return IsBuiltinValueType(core) ? SourceTypeName(core) : std::string();
            }
        }
        return {};
    }

    CoreType widest = CoreType::INVALID;
    CoreType widestAccepted = CoreType::INVALID;
    for (const std::string& name : argumentTypes) {
        const CoreType type = BuiltinTypeFromName(name);
        if (type == CoreType::INVALID) continue;
        if (widest == CoreType::INVALID ||
            CoreTypeComponentCount(type) > CoreTypeComponentCount(widest)) {
            widest = type;
        }
        if ((returns & mask(type)) != 0 &&
            (widestAccepted == CoreType::INVALID ||
             CoreTypeComponentCount(type) > CoreTypeComponentCount(widestAccepted))) {
            widestAccepted = type;
        }
    }
    if (widestAccepted != CoreType::INVALID) return SourceTypeName(widestAccepted);
    if (widest == CoreType::INVALID) return {};

    const TypeMask shapes = returns & ~TypeMasks::MATRIX_TYPES;
    for (u32 i = 1; i < static_cast<u32>(CoreType::COUNT); i++) {
        CoreType core = static_cast<CoreType>(i);
        if ((shapes & mask(core)) != 0 &&
            CoreTypeComponentCount(core) == CoreTypeComponentCount(widest)) {
            return SourceTypeName(core);
        }
    }
    return {};
}

// Prefixes the module of a `Module::Type` written at `typePosition`; resolved
// type hashes only keep the unqualified custom type name.
inline std::string QualifiedTypeName(const AST& ast, std::string name, u32 typePosition,
                                     const char* sourceFile = nullptr) {
    const ModuleNameSite* qualifier = ast.FindTypeQualifier(typePosition, sourceFile);
    if (qualifier && name.find("::") == std::string::npos) {
        name = (qualifier->moduleNameHash != 0
            ? ReverseLookup::GetString(qualifier->moduleNameHash) : ResolveName(qualifier->name)) + "::" + name;
    }
    return name;
}

inline ArenaString GetResourcePayloadTypeName(ArenaString typeName) {
    std::string name = typeName.ToString();
    if ((name.rfind("buffer<", 0) == 0 || name.rfind("cbuffer<", 0) == 0) &&
        name.back() == '>') {
        size_t start = name.find('<') + 1;
        name = name.substr(start, name.size() - start - 1);
    }
    size_t array = name.find('[');
    if (array != std::string::npos) name.resize(array);
    return ArenaString::MakeHashOnly(name);
}

inline std::string ReturnTypeName(const AST& ast, const FunctionDeclData& function,
                                  const char* sourceFile = nullptr) {
    if (function.returnTypeHash != 0) {
        std::string result = ReverseLookup::GetString(function.returnTypeHash);
        if (result.find("<hash:") == std::string::npos) {
            return QualifiedTypeName(ast, result, function.returnTypePosition, sourceFile);
        }
    }
    return SourceTypeName(function.returnType);
}

// Source spelling of a struct field type, qualified when it was written as
// `Module::Type`.
inline std::string StructFieldTypeName(const AST& ast, const StructFieldData& field,
                                       const char* sourceFile = nullptr) {
    if (field.type.customTypeHash == 0) return SourceTypeName(field.type.coreType);
    return QualifiedTypeName(ast, ReverseLookup::GetString(field.type.customTypeHash),
                             field.typePosition, sourceFile);
}

struct NameDiagnostic {
    std::string message;
    std::string file;
    u32 position;
    u32 length;
};

class Builder {
public:
    explicit Builder(const AST& ast, std::vector<NameDiagnostic>* errors = nullptr,
                     std::vector<NameDiagnostic>* shadowNotes = nullptr)
        : ast_(ast), errors_(errors), shadowNotes_(shadowNotes) {}

    Index Build() {
        Predeclare();

        for (u32 i = 0; i < ast_.modules.count; i++) {
            VisitModule(NodeRef(ASTNodeType::MODULE, i));
        }
        for (u32 i = 0; i < ast_.pipelines.count; i++) {
            VisitPipeline(NodeRef(ASTNodeType::PIPELINE, i));
        }

        // Keep declarations useful even when a parser transform left them
        // detached from a container array.
        for (u32 i = 0; i < ast_.variableDecls.count; i++) {
            NodeRef ref(ASTNodeType::VARIABLE_DECL, i);
            if (!errors_ && !shadowNotes_ && visitedVariables_.find(ref.packed) == visitedVariables_.end()) {
                PushScope();
                VisitVariableDecl(ref);
                PopScope();
            }
        }
        for (u32 i = 0; i < ast_.functions.count; i++) {
            NodeRef ref = functionRefs_[i];
            if (visitedFunctions_.find(ref.packed) == visitedFunctions_.end()) {
                VisitFunction(ref, OwnerOf(ref));
            }
        }

        return std::move(index_);
    }

private:
    struct Binding {
        std::string id;
        // Expression bindings use declaration IDs for custom types, so a short
        // name cannot be reinterpreted in the caller's module.
        std::string type;
    };

    struct FunctionTarget {
        std::string id;
        std::string returnType;
        std::vector<std::string> parameterTypes;
    };

    struct ExprInfo {
        std::string type;
        std::string target;
    };

    const AST& ast_;
    std::vector<NameDiagnostic>* errors_ = nullptr;
    std::vector<NameDiagnostic>* shadowNotes_ = nullptr;
    struct DeclarationSite {
        std::string file;
        u32 position;
    };
    std::unordered_map<std::string, DeclarationSite> declarationSites_;

    void RememberDeclaration(const std::string& id, NodeRef node, u32 position) {
        if (!shadowNotes_) return;
        const char* file = ast_.GetDeclarationSource(node);
        if (!file) file = ast_.GetDeclarationSource(sourceDeclaration_);
        declarationSites_[id] = {file ? file : "", position};
    }

    void CheckShadowing(NodeRef node, const std::string& id, const std::string& name,
                        u32 position, const char* declarationKind) {
        if (!shadowNotes_ || name.empty() || position == 0) return;
        RememberDeclaration(id, node, position);
        Binding hidden;
        for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
            auto found = scope->find(name);
            if (found != scope->end() && found->second.id != id) {
                hidden = found->second;
                break;
            }
        }
        if (hidden.id.empty()) {
            for (const auto& owner : VisibleScopes(CurrentOwner())) {
                auto field = fields_.find(ScopedKey(owner, name));
                if (field != fields_.end() && field->second.id != id) {
                    hidden = field->second;
                    break;
                }
                auto constant = consts_.find(ScopedKey(owner, name));
                if (constant != consts_.end() && constant->second.id != id) {
                    hidden = constant->second;
                    break;
                }
            }
        }
        const Symbol* previous = FindSymbol(hidden.id);
        if (!previous) return;
        const auto site = declarationSites_.find(hidden.id);
        if (site == declarationSites_.end() || site->second.position == 0) return;
        u32 line = 0, column = 0;
        AST::UnpackPosition(site->second.position, line, column);
        std::string kind = previous->kind == "loop-iterator" ? "loop variable" :
                           previous->kind == "struct-field" ? "field" : previous->kind;
        std::string message = std::string(declarationKind) + " '" + name + "' shadows " + kind +
            " declared at " + (site->second.file.empty() ? "" : site->second.file + ":") +
            std::to_string(line) + ":" + std::to_string(column);
        const DeclarationSite& current = declarationSites_.at(id);
        const std::string key = current.file + ":" + std::to_string(position) + ":" + message;
        if (shadowKeys_.insert(key).second) {
            shadowNotes_->push_back({message, current.file, position, static_cast<u32>(name.size())});
        }
    }
    std::unordered_set<std::string> shadowKeys_;
    NodeRef sourceDeclaration_;
    std::unordered_set<std::string> errorKeys_;

    void Error(NodeRef node, const std::string& message, const std::string& name,
               u32 position = 0, const char* sourceFile = nullptr) {
        if (!errors_) return;
        if (position == 0) position = ast_.GetNamePosition(node);
        if (position == 0) position = ast_.FindPosition(node);
        if (position == 0) return; // Synthesized syntax has no written name.
        const char* file = sourceFile ? sourceFile : ast_.GetDeclarationSource(node);
        if (!file) file = ast_.GetDeclarationSource(sourceDeclaration_);
        const std::string path = file ? file : "";
        const std::string key = path + ":" + std::to_string(position) + ":" + message;
        if (errorKeys_.insert(key).second) {
            errors_->push_back({message, path, position, static_cast<u32>(name.size())});
        }
    }

    void CheckType(NodeRef declaration, std::string name, u32 position,
                   const char* sourceFile = nullptr) {
        if (!errors_ || position == 0 || name.empty() || name == "void" || name == "invalid") return;
        // Pointer/array shape is checked elsewhere; name resolution uses the element type.
        const size_t suffix = name.find_first_of("^[");
        if (suffix != std::string::npos) name.resize(suffix);
        const char* file = sourceFile ? sourceFile : ast_.GetDeclarationSource(declaration);
        if (!file) file = ast_.GetDeclarationSource(sourceDeclaration_);
        name = QualifiedTypeName(ast_, name, position, file);
        if (name == "T" || name == "U" || name == "V") return;
        if (!EnsureType(name).id.empty()) return;
        const size_t separator = name.find("::");
        if (separator != std::string::npos) {
            const ModuleNameSite* qualifier = ast_.FindTypeQualifier(position, file);
            const std::string module = name.substr(0, separator);
            const std::string written = qualifier ? ResolveName(qualifier->name) : module;
            if (modulesByName_.find(module) == modulesByName_.end()) {
                Error(declaration, "Unknown module '" + written + "'", written, position, file);
                return;
            }
            position += static_cast<u32>(written.size() + 2);
            Error(declaration, "Unknown type '" + name + "'", name.substr(separator + 2), position, file);
            return;
        }
        Error(declaration, "Unknown type '" + name + "'", name, position, file);
    }

    bool HasFunction(const std::string& scope, const std::string& name) const {
        const auto visible = scope.empty() ? VisibleScopes(CurrentOwner())
                                          : std::vector<std::string>{scope};
        for (const std::string& owner : visible) {
            if (functionsByScope_.find(ScopedKey(owner, name)) != functionsByScope_.end()) return true;
        }
        return false;
    }

    std::string FunctionReturnType(NodeRef ref) const {
        const auto& function = ast_.GetFunction(ref);
        if (errors_ && function.returnTypeNameHash != 0) {
            return ReverseLookup::GetString(function.returnTypeNameHash);
        }
        return ReturnTypeName(ast_, function, ast_.GetDeclarationSource(ref));
    }

    std::string FieldTypeName(NodeRef owner, const StructFieldData& field) const {
        if (errors_ && field.typeNameHash != 0) return ReverseLookup::GetString(field.typeNameHash);
        return StructFieldTypeName(ast_, field, ast_.GetDeclarationSource(owner));
    }

    Index index_;
    std::unordered_map<std::string, size_t> symbolIndices_;
    std::unordered_set<std::string> referenceKeys_;
    std::unordered_map<u32, std::string> owners_;
    std::unordered_map<u32, std::string> ownerNames_;
    std::vector<NodeRef> functionRefs_;

    std::unordered_map<std::string, Binding> typesByScope_;
    std::unordered_map<std::string, std::string> typeAliases_;
    std::unordered_map<std::string, std::vector<std::string>> usingScopes_;
    std::unordered_map<std::string, Binding> typesByName_;
    std::unordered_map<std::string, std::string> modulesByName_;
    std::unordered_map<std::string, std::vector<FunctionTarget>> functionsByScope_;
    std::unordered_map<std::string, Binding> attributes_;
    std::unordered_map<std::string, Binding> resources_;
    std::unordered_map<std::string, Binding> variants_;
    std::unordered_map<std::string, Binding> fragmentOutputs_;
    std::unordered_map<std::string, Binding> fields_;
    std::unordered_map<std::string, Binding> interfaces_;
    // Module- and pipeline-level constants, keyed by ScopedKey(owner, name).
    std::unordered_map<std::string, Binding> consts_;

    std::vector<std::unordered_map<std::string, Binding>> scopes_;
    std::unordered_set<u32> visitedFunctions_;
    std::unordered_set<u32> visitedVariables_;
    std::unordered_set<u32> visitedStages_;

    std::string currentOwner_;
    std::string currentModule_;
    std::string currentPipeline_;
    std::string currentPass_;
    ASTNodeType currentStage_ = ASTNodeType::INVALID;
    bool inVariantRule_ = false;

    static std::string ScopedKey(const std::string& owner, const std::string& name) {
        return owner + "\n" + name;
    }

    Symbol& AddSymbol(const Symbol& candidate) {
        auto existing = symbolIndices_.find(candidate.id);
        if (existing != symbolIndices_.end()) {
            Symbol& symbol = index_.symbols[existing->second];
            if (symbol.kind.empty()) symbol.kind = candidate.kind;
            if (symbol.name.empty()) symbol.name = candidate.name;
            if (symbol.declaration.empty()) symbol.declaration = candidate.declaration;
            if (symbol.owner.empty()) symbol.owner = candidate.owner;
            if (symbol.type.empty()) symbol.type = candidate.type;
            if (symbol.stableId.empty()) symbol.stableId = candidate.stableId;
            return symbol;
        }
        symbolIndices_[candidate.id] = index_.symbols.size();
        index_.symbols.push_back(candidate);
        return index_.symbols.back();
    }

    Symbol* FindSymbol(const std::string& id) {
        auto found = symbolIndices_.find(id);
        return found == symbolIndices_.end() ? nullptr : &index_.symbols[found->second];
    }

    std::string StableIdOf(const std::string& id) const {
        auto found = symbolIndices_.find(id);
        if (found == symbolIndices_.end()) return {};
        return index_.symbols[found->second].stableId;
    }

    void SetStableId(const std::string& id, const std::string& stableId) {
        if (errors_) return;
        Symbol* symbol = FindSymbol(id);
        if (symbol && symbol->stableId.empty()) symbol->stableId = stableId;
    }

    void AddReference(const std::string& from, const std::string& to,
                      const std::string& role) {
        if (errors_ || from.empty() || to.empty()) return;
        const std::string key = from + "\n" + to + "\n" + role;
        if (referenceKeys_.insert(key).second) {
            index_.references.push_back({from, to, role});
        }
    }

    void AddDefinition(const std::string& symbolId, const std::string& nodeId) {
        if (errors_) return;
        Symbol* symbol = FindSymbol(symbolId);
        if (!symbol || nodeId.empty()) return;
        if (std::find(symbol->definitions.begin(), symbol->definitions.end(), nodeId) ==
            symbol->definitions.end()) {
            symbol->definitions.push_back(nodeId);
        }
    }

    std::string OwnerOf(NodeRef ref) const {
        auto found = owners_.find(ref.packed);
        return found == owners_.end() ? std::string() : found->second;
    }

    std::string OwnerName(NodeRef ref) const {
        auto found = ownerNames_.find(ref.packed);
        return found == ownerNames_.end() ? std::string() : found->second;
    }

    void SetOwner(NodeRef child, const std::string& owner, const std::string& ownerName) {
        if (child.IsNull()) return;
        owners_[child.packed] = owner;
        ownerNames_[child.packed] = ownerName;
    }

    template<typename T>
    void SetOwners(const ArenaArray<T>& refs, const std::string& owner,
                   const std::string& ownerName) {
        for (u32 i = 0; i < refs.count; i++) SetOwner(refs[i], owner, ownerName);
    }

    void AddFunctionTarget(NodeRef ref, const std::string& owner) {
        const FunctionDeclData& function = ast_.GetFunction(ref);
        const std::string name = ResolveName(function.name);
        FunctionTarget target;
        target.id = NodeId(ref);
        target.returnType = CanonicalType(FunctionReturnType(ref), owner);
        for (u32 i = 0; i < function.parameters.count; i++) {
            std::string type = CanonicalType(ResolveName(function.parameters[i].second), owner);
            if (IsPointerParameter(function, i)) type = PointerType(type);
            target.parameterTypes.push_back(type);
        }
        functionsByScope_[ScopedKey(owner, name)].push_back(target);
    }

    std::string FunctionStableId(NodeRef ref, const std::string& owner) const {
        const std::string stableOwner = StableIdOf(owner);
        if (stableOwner.empty()) return {};
        const FunctionDeclData& function = ast_.GetFunction(ref);
        std::string result = stableOwner +
            (function.isStructMethod ? "/method:" : "/function:") +
            ResolveName(function.name) + "(";
        for (u32 i = 0; i < function.parameters.count; i++) {
            if (i > 0) result += ",";
            result += ResolveName(function.parameters[i].second);
            if (IsPointerParameter(function, i)) result += "^";
            if (i < function.parameterArraySizes.count) {
                const auto& sizes = function.parameterArraySizes[i];
                for (u32 j = 0; j < sizes.count; j++) result += "[" + std::to_string(sizes[j]) + "]";
            }
        }
        result += ")->" + FunctionReturnType(ref);
        return result;
    }

    void Predeclare() {
        functionRefs_.resize(ast_.functions.count);
        for (u32 i = 0; i < ast_.functions.count; i++) {
            functionRefs_[i] = NodeRef(ASTNodeType::FUNCTION, i);
        }

        for (u32 i = 0; i < ast_.modules.count; i++) {
            NodeRef ref(ASTNodeType::MODULE, i);
            const ModuleNodeData& module = ast_.GetModule(ref);
            const std::string name = ResolveName(module.name);
            const std::string id = NodeId(ref);
            AddSymbol({id, "module", name, id, {}, {}, {}});
            SetStableId(id, "module:" + name);
            modulesByName_[name] = id;
            SetOwners(module.consts, id, name);
            SetOwners(module.functions, id, name);
            SetOwners(module.structs, id, name);
            SetOwners(module.enums, id, name);
            SetOwners(module.attributes, id, name);
            SetOwners(module.resources, id, name);
            for (u32 j = 0; j < module.functions.count; j++) {
                if (module.functions[j].Index() < functionRefs_.size()) {
                    functionRefs_[module.functions[j].Index()] = module.functions[j];
                }
            }
        }

        for (u32 i = 0; i < ast_.pipelines.count; i++) {
            NodeRef ref(ASTNodeType::PIPELINE, i);
            const PipelineData& pipeline = ast_.GetPipeline(ref);
            const std::string name = ResolveName(pipeline.name);
            const std::string id = NodeId(ref);
            AddSymbol({id, "pipeline", name, id, {}, {}, {}});
            SetStableId(id, "pipeline:" + name);
            SetOwners(pipeline.consts, id, name);
            SetOwners(pipeline.functions, id, name);
            SetOwners(pipeline.structs, id, name);
            SetOwners(pipeline.enums, id, name);
            SetOwners(pipeline.attributes, id, name);
            SetOwners(pipeline.resources, id, name);
            SetOwners(pipeline.constraints, id, name);
            SetOwners(pipeline.passes, id, name);
            for (u32 j = 0; j < pipeline.functions.count; j++) {
                if (pipeline.functions[j].Index() < functionRefs_.size()) {
                    functionRefs_[pipeline.functions[j].Index()] = pipeline.functions[j];
                }
            }
        }

        for (u32 i = 0; i < ast_.modules.count; i++) {
            const ModuleNodeData& module = ast_.modules[i];
            for (u32 j = 0; j < module.functions.count; j++) {
                NodeRef fnRef = module.functions[j];
                if (fnRef.Type() != ASTNodeType::FUNCTION) continue;
                const FunctionDeclData& fn = ast_.GetFunction(fnRef);
                if (fn.body.IsValid() && fn.body.Type() == ASTNodeType::PASS) {
                    SetOwner(fn.body, NodeId(fnRef), ResolveName(fn.name));
                }
            }
        }
        for (u32 i = 0; i < ast_.pipelines.count; i++) {
            const PipelineData& pipeline = ast_.GetPipeline(NodeRef(ASTNodeType::PIPELINE, i));
            for (u32 j = 0; j < pipeline.functions.count; j++) {
                NodeRef fnRef = pipeline.functions[j];
                if (fnRef.Type() != ASTNodeType::FUNCTION) continue;
                const FunctionDeclData& fn = ast_.GetFunction(fnRef);
                if (fn.body.IsValid() && fn.body.Type() == ASTNodeType::PASS) {
                    SetOwner(fn.body, NodeId(fnRef), ResolveName(fn.name));
                }
            }
        }

        for (u32 i = 0; i < ast_.passes.count; i++) {
            NodeRef ref(ASTNodeType::PASS, i);
            const PassData& pass = ast_.GetPass(ref);
            const std::string id = NodeId(ref);
            AddSymbol({id, "pass", ResolveName(pass.name), id, OwnerOf(ref), {}, {}});
            const std::string stableOwner = StableIdOf(OwnerOf(ref));
            if (!stableOwner.empty()) {
                SetStableId(id, stableOwner + "/pass:" + ResolveName(pass.name));
            }
            SetOwners(pass.consts, id, ResolveName(pass.name));
            SetOwners(pass.functions, id, ResolveName(pass.name));
            for (u32 j = 0; j < pass.functions.count; j++) {
                if (pass.functions[j].Index() < functionRefs_.size()) {
                    functionRefs_[pass.functions[j].Index()] = pass.functions[j];
                }
            }
            SetOwner(pass.vertexShader, id, ResolveName(pass.name));
            SetOwner(pass.fragmentShader, id, ResolveName(pass.name));
            SetOwner(pass.computeShader, id, ResolveName(pass.name));
        }

        auto addUsingScopes = [&](const std::string& owner, const ArenaArray<ArenaString>& imports) {
            for (u32 i = 0; i < imports.count; i++) {
                auto module = modulesByName_.find(ResolveName(imports[i]));
                if (module != modulesByName_.end()) usingScopes_[owner].push_back(module->second);
            }
        };
        for (u32 i = 0; i < ast_.modules.count; i++) {
            addUsingScopes(NodeId(NodeRef(ASTNodeType::MODULE, i)), ast_.modules[i].usingImports);
        }
        for (u32 i = 0; i < ast_.pipelines.count; i++) {
            addUsingScopes(NodeId(NodeRef(ASTNodeType::PIPELINE, i)), ast_.pipelines[i].usingImports);
        }

        for (u32 i = 0; i < ast_.structDecls.count; i++) {
            NodeRef ref(ASTNodeType::STRUCT_DECL, i);
            const StructDeclData& structure = ast_.GetStructDecl(ref);
            const std::string name = ResolveName(structure.name);
            const std::string id = NodeId(ref);
            const std::string owner = OwnerOf(ref);
            AddSymbol({id, "struct", name, id, owner, {}, {}});
            const std::string stableOwner = StableIdOf(owner);
            if (!stableOwner.empty()) SetStableId(id, stableOwner + "/type:" + name);
            typesByScope_[ScopedKey(owner, name)] = {id, id};
            typesByName_[id] = {id, id};
            const std::string ownerName = OwnerName(ref);
            if (!ownerName.empty()) {
                typesByName_[ownerName + "::" + name] = {id, id};
            }
            for (u32 fieldIndex = 0; fieldIndex < structure.fields.count; fieldIndex++) {
                const StructFieldData& field = structure.fields[fieldIndex];
                const std::string fieldId = id + "/field:" + std::to_string(fieldIndex);
                const std::string fieldName = ResolveName(field.name);
                const std::string fieldType = FieldTypeName(ref, field);
                AddSymbol({fieldId, "struct-field", fieldName, fieldId, id, fieldType, {}});
                RememberDeclaration(fieldId, ref, field.namePosition);
                if (field.arraySize != 0) FindSymbol(fieldId)->arraySizes = {field.arraySize};
                AddQualifierReference(fieldId, field.typePosition,
                                      "/type-qualifier", ast_.GetDeclarationSource(ref));
                const std::string stableStruct = StableIdOf(id);
                if (!stableStruct.empty()) {
                    SetStableId(fieldId, stableStruct + "/field:" + fieldName);
                }
                fields_[ScopedKey(id, fieldName)] = {fieldId, fieldType};
            }
            SetOwners(structure.methods, id, name);
            for (u32 j = 0; j < structure.methods.count; j++) {
                if (structure.methods[j].Index() < functionRefs_.size()) {
                    functionRefs_[structure.methods[j].Index()] = structure.methods[j];
                }
            }
        }

        for (u32 i = 0; i < ast_.enumDecls.count; i++) {
            NodeRef ref(ASTNodeType::ENUM_DECL, i);
            const EnumDeclData& enumeration = ast_.GetEnumDecl(ref);
            const std::string name = ResolveName(enumeration.name);
            const std::string id = NodeId(ref);
            AddSymbol({id, "enum", name, id, OwnerOf(ref), {}, {}});
            const std::string stableOwner = StableIdOf(OwnerOf(ref));
            if (!stableOwner.empty()) SetStableId(id, stableOwner + "/type:" + name);
            typesByScope_[ScopedKey(OwnerOf(ref), name)] = {id, id};
            typesByName_[id] = {id, id};
            const std::string ownerName = OwnerName(ref);
            if (!ownerName.empty()) typesByName_[ownerName + "::" + name] = {id, id};
            for (u32 j = 0; j < enumeration.variants.count; j++) {
                NodeRef variantRef = enumeration.variants[j];
                const EnumDeclData& variant = ast_.GetEnumDecl(variantRef);
                const std::string variantId = NodeId(variantRef);
                AddSymbol({variantId, "enum-variant", ResolveName(variant.currentVariant.name),
                           variantId, id, name, {}});
                const std::string stableEnum = StableIdOf(id);
                if (!stableEnum.empty()) {
                    SetStableId(variantId, stableEnum + "/variant:" +
                                ResolveName(variant.currentVariant.name));
                }
            }
        }

        for (u32 i = 0; i < ast_.enumDecls.count; i++) {
            const EnumDeclData& enumeration = ast_.enumDecls[i];
            const std::string id = NodeId(NodeRef(ASTNodeType::ENUM_DECL, i));
            SetOwners(enumeration.methods, id, ResolveName(enumeration.name));
            for (u32 j = 0; j < enumeration.methods.count; j++) {
                functionRefs_[enumeration.methods[j].Index()] = enumeration.methods[j];
            }
        }

        for (u32 i = 0; i < ast_.constraintDecls.count; i++) {
            NodeRef ref(ASTNodeType::CONSTRAINT_DECL, i);
            AddSymbol({NodeId(ref), "constraint",
                       ResolveName(ast_.GetConstraintDecl(ref).name), NodeId(ref),
                       OwnerOf(ref), {}, {}});
            typesByScope_[ScopedKey(OwnerOf(ref), ResolveName(ast_.GetConstraintDecl(ref).name))] =
                {NodeId(ref), NodeId(ref)};
            typesByName_[NodeId(ref)] = {NodeId(ref), NodeId(ref)};
            const std::string stableOwner = StableIdOf(OwnerOf(ref));
            if (!stableOwner.empty()) {
                SetStableId(NodeId(ref), stableOwner + "/constraint:" +
                            ResolveName(ast_.GetConstraintDecl(ref).name));
            }
        }

        for (u32 i = 0; i < ast_.attributeDecls.count; i++) {
            NodeRef ref(ASTNodeType::ATTRIBUTE_DECL, i);
            const AttributeDeclData& attribute = ast_.GetAttributeDecl(ref);
            Binding binding{NodeId(ref), ResolveName(attribute.dataType)};
            AddSymbol({binding.id, "attribute", ResolveName(attribute.name), binding.id,
                       OwnerOf(ref), binding.type, {}});
            const std::string stableOwner = StableIdOf(OwnerOf(ref));
            if (!stableOwner.empty()) {
                SetStableId(binding.id, stableOwner + "/attribute:" + ResolveName(attribute.name));
            }
            attributes_[ScopedKey(OwnerOf(ref), ResolveName(attribute.name))] = binding;
        }

        for (u32 i = 0; i < ast_.resourceDecls.count; i++) {
            NodeRef ref(ASTNodeType::RESOURCE_DECL, i);
            const ResourceDeclData& resource = ast_.GetResourceDecl(ref);
            Binding binding{NodeId(ref), ResolveName(resource.typeName)};
            AddSymbol({binding.id, "resource", ResolveName(resource.name), binding.id,
                       OwnerOf(ref), binding.type, {}});
            // Keep the full resource spelling on the symbol. A subscript
            // refers to that symbol but has the element type for field lookup.
            Symbol* symbol = FindSymbol(binding.id);
            for (u32 j = 0; j < resource.arraySizes.count; j++)
                symbol->arraySizes.push_back(resource.arraySizes[j]);
            binding.type = GetResourcePayloadTypeName(resource.typeName).ToString();
            const std::string stableOwner = StableIdOf(OwnerOf(ref));
            if (!stableOwner.empty()) {
                SetStableId(binding.id, stableOwner + "/resource:" + ResolveName(resource.name));
            }
            resources_[ScopedKey(OwnerOf(ref), ResolveName(resource.name))] = binding;
            AddQualifierReference(binding.id, resource.payloadTypePosition,
                                  "/type-qualifier", ast_.GetDeclarationSource(ref));
        }

        for (u32 i = 0; i < ast_.variableDecls.count; i++) {
            NodeRef ref(ASTNodeType::VARIABLE_DECL, i);
            const VariableDeclData& variable = ast_.GetVariableDecl(ref);
            const std::string name = ResolveName(variable.name);
            const std::string type = QualifiedTypeName(ast_, ResolveName(variable.type),
                variable.typePosition, ast_.GetDeclarationSource(ref));
            AddSymbol({NodeId(ref), variable.isConst ? "constant" : "variable", name,
                       NodeId(ref), OwnerOf(ref), type, {}});
            RememberDeclaration(NodeId(ref), ref, variable.namePosition);
            for (u32 j = 0; j < variable.arraySizes.count; j++) {
                FindSymbol(NodeId(ref))->arraySizes.push_back(variable.arraySizes[j]);
            }
            const std::string stableOwner = StableIdOf(OwnerOf(ref));
            if (variable.isConst && !stableOwner.empty()) {
                SetStableId(NodeId(ref), stableOwner + "/const:" + name);
            }
        }
        auto declareConsts = [&](const ArenaArray<NodeRef>& consts, const std::string& owner) {
            for (u32 i = 0; i < consts.count; i++) {
                const VariableDeclData& variable = ast_.GetVariableDecl(consts[i]);
                consts_[ScopedKey(owner, ResolveName(variable.name))] =
                    {NodeId(consts[i]), CanonicalType(ResolveName(variable.type), owner)};
            }
        };
        for (u32 i = 0; i < ast_.modules.count; i++) {
            declareConsts(ast_.modules[i].consts, NodeId(NodeRef(ASTNodeType::MODULE, i)));
        }
        for (u32 i = 0; i < ast_.pipelines.count; i++) {
            declareConsts(ast_.pipelines[i].consts, NodeId(NodeRef(ASTNodeType::PIPELINE, i)));
        }

        for (u32 i = 0; i < ast_.typeAliases.count; i++) {
            const TypeAliasSite& alias = ast_.typeAliases[i];
            const auto owner = NodeId(alias.owner);
            auto target = ResolveName(alias.target);
            // Preserve the alias site in the AST. Resolve already declared
            // aliases in the same scope once, matching the symbol table.
            const auto previous = typeAliases_.find(ScopedKey(owner, target));
            if (previous != typeAliases_.end()) target = previous->second;
            typeAliases_[ScopedKey(owner, ResolveName(alias.name))] = std::move(target);
        }

        for (u32 i = 0; i < ast_.functions.count; i++) {
            NodeRef ref = functionRefs_[i];
            const FunctionDeclData& function = ast_.GetFunction(ref);
            const std::string owner = OwnerOf(ref);
            AddSymbol({NodeId(ref), function.isStructMethod ? "method" : "function",
                       ResolveName(function.name), NodeId(ref), owner,
                       FunctionReturnType(ref), {}});
            SetStableId(NodeId(ref), FunctionStableId(ref, owner));
            AddFunctionTarget(ref, owner);
        }

        for (u32 i = 0; i < ast_.pipelines.count; i++) {
            NodeRef pipelineRef(ASTNodeType::PIPELINE, i);
            const PipelineData& pipeline = ast_.GetPipeline(pipelineRef);
            const std::string owner = NodeId(pipelineRef);
            for (u32 j = 0; j < pipeline.variantDecls.count; j++) {
                const PipelineVariantDeclData& variant = pipeline.variantDecls[j];
                const std::string id = owner + "/variant:" + std::to_string(j);
                const std::string name = ResolveName(variant.name);
                const std::string type = ResolveName(variant.typeName);
                AddSymbol({id, "pipeline-variant", name, id, owner, type, {}});
                const std::string stableOwner = StableIdOf(owner);
                if (!stableOwner.empty()) SetStableId(id, stableOwner + "/variant:" + name);
                variants_[ScopedKey(owner, name)] = {id, type};
            }
        }

        for (u32 i = 0; i < ast_.passes.count; i++) {
            NodeRef passRef(ASTNodeType::PASS, i);
            const PassData& pass = ast_.GetPass(passRef);
            const std::string owner = NodeId(passRef);
            for (u32 j = 0; j < pass.fragmentOutputs.count; j++) {
                const FragmentOutputDeclData& output = pass.fragmentOutputs[j];
                const std::string id = owner + "/fragment-output:" + std::to_string(j);
                const std::string name = ResolveName(output.name);
                const std::string type = ResolveName(output.typeName);
                AddSymbol({id, "fragment-output", name, id, owner, type, {}});
                const std::string stableOwner = StableIdOf(owner);
                if (!stableOwner.empty()) {
                    SetStableId(id, stableOwner + "/fragment-output:" + name);
                }
                fragmentOutputs_[ScopedKey(owner, name)] = {id, type};
            }
        }

        auto declareVariants = [&](const std::string& owner,
                                   const ArenaArray<PipelineVariantDeclData>& declarations,
                                   const ArenaArray<NodeRef>& attributes,
                                   const ArenaArray<NodeRef>& resources) {
            for (u32 i = 0; i < declarations.count; i++) {
                const std::string name = ResolveName(declarations[i].name);
                variants_[ScopedKey(owner, name)] = {owner + "/variant:" + std::to_string(i),
                                                    ResolveName(declarations[i].typeName)};
            }
            for (u32 i = 0; i < attributes.count; i++) {
                const std::string name = "has_" + ResolveName(ast_.GetAttributeDecl(attributes[i]).name);
                variants_[ScopedKey(owner, name)] = {owner + "/implicit:" + name, "bool"};
            }
            for (u32 i = 0; i < resources.count; i++) {
                const std::string name = "has_resource_" + ResolveName(ast_.GetResourceDecl(resources[i]).name);
                variants_[ScopedKey(owner, name)] = {owner + "/implicit:" + name, "bool"};
            }
        };
        // Implicit variant symbols are only needed for validation; AST JSON
        // retains its existing sidecar schema.
        if (errors_) {
            for (u32 i = 0; i < ast_.modules.count; i++) {
                const auto& module = ast_.modules[i];
                declareVariants(NodeId(NodeRef(ASTNodeType::MODULE, i)), module.variantDecls,
                                module.attributes, module.resources);
            }
            for (u32 i = 0; i < ast_.pipelines.count; i++) {
                const auto& pipeline = ast_.pipelines[i];
                declareVariants(NodeId(NodeRef(ASTNodeType::PIPELINE, i)), pipeline.variantDecls,
                                pipeline.attributes, pipeline.resources);
            }
        }

        // Declaration-to-type edges are useful even when the declaration is
        // never referenced by executable code.
        for (const Symbol& symbol : std::vector<Symbol>(index_.symbols)) {
            // Locals need their lexical context, which is only available when visited.
            if (!symbol.type.empty() && symbol.kind != "function" && symbol.kind != "method" &&
                symbol.kind != "variable" && symbol.kind != "constant") {
                const std::string type = symbol.kind == "resource"
                    ? GetResourcePayloadTypeName(ArenaString::MakeHashOnly(symbol.type)).ToString() : symbol.type;
                AddReference(symbol.id, EnsureType(type, symbol.owner).id, "type");
            }
        }
        for (auto& entry : fields_) {
            const Symbol* field = FindSymbol(entry.second.id);
            if (field) entry.second.type = CanonicalType(field->type, field->owner);
        }
        // Canonicalize resource elements and variants for overload matching
        // by declaration ID. The symbols keep the declared type spelling.
        auto canonicalize = [&](auto& bindings) {
            for (auto& entry : bindings) {
                const std::string owner = entry.first.substr(0, entry.first.find('\n'));
                const std::string type = CanonicalType(entry.second.type, owner);
                if (!type.empty()) entry.second.type = type;
            }
        };
        canonicalize(resources_);
        canonicalize(variants_);
    }

    std::string CurrentOwner() const {
        if (!currentOwner_.empty()) return currentOwner_;
        if (!currentPass_.empty()) return currentPass_;
        if (!currentPipeline_.empty()) return currentPipeline_;
        return currentModule_;
    }

    std::vector<std::string> VisibleScopes(std::string owner) const {
        std::vector<std::string> result;
        while (!owner.empty()) {
            result.push_back(owner);
            auto symbol = symbolIndices_.find(owner);
            if (symbol == symbolIndices_.end()) break;
            owner = index_.symbols[symbol->second].owner;
        }
        // A using declaration exposes names; a plain import only exposes its qualifier.
        const size_t lexicalCount = result.size();
        for (size_t i = 0; i < lexicalCount; i++) {
            auto imported = usingScopes_.find(result[i]);
            if (imported != usingScopes_.end()) {
                for (const auto& module : imported->second) {
                    if (std::find(result.begin(), result.end(), module) == result.end()) {
                        result.push_back(module);
                    }
                }
            }
        }
        return result;
    }

    Binding EnsureType(const std::string& typeName, const std::string& owner, u32 aliasDepth = 0) {
        if (typeName.empty() || typeName == "void" || typeName == "invalid") return {};
        auto exact = typesByName_.find(typeName);
        if (exact != typesByName_.end()) return exact->second;
        if (typeName.find("::") != std::string::npos) return {};
        for (const auto& scope : VisibleScopes(owner)) {
            auto alias = typeAliases_.find(ScopedKey(scope, typeName));
            if (alias != typeAliases_.end()) {
                if (aliasDepth >= typeAliases_.size()) return {};
                return EnsureType(alias->second, scope, aliasDepth + 1);
            }
            auto found = typesByScope_.find(ScopedKey(scope, typeName));
            if (found != typesByScope_.end()) return found->second;
        }

        if (const StdLib::BuiltinStructType* structure =
                StdLib::FindBuiltinStructType(Utils::HashStr(typeName.c_str()))) {
            return EnsureBuiltinStruct(*structure);
        }

        // Unknown user types must not become invented builtin symbols.
        bool builtin = false;
        for (u32 i = 1; i < static_cast<u32>(CoreType::COUNT); i++) {
            CoreType core = static_cast<CoreType>(i);
            if (core == CoreType::CUSTOM || core == CoreType::ENUM ||
                core == CoreType::CONSTRAINT) continue;
            if (SourceTypeName(core) == typeName ||
                (core == CoreType::TEXTURE2D && typeName == "texture2D") ||
                (core == CoreType::TEXTURE3D && typeName == "texture3D") ||
                (core == CoreType::TEXTURECUBE && typeName == "textureCube") ||
                (core == CoreType::TEXTURE2DARRAY && typeName == "texture2DArray")) {
                builtin = true;
                break;
            }
        }
        if (!builtin) return {};
        const std::string id = "builtin:type:" + typeName;
        AddSymbol({id, "core-type", typeName, id, "builtin", {}, {}});
        SetStableId(id, id);
        return {id, typeName};
    }

    Binding EnsureType(const std::string& typeName) {
        return EnsureType(typeName, CurrentOwner());
    }

    // Expression and overload types spell a pointer as its pointee's type
    // followed by `^`, so `f(int)` and `f(int^)` resolve separately.
    static std::string PointerType(const std::string& pointee) {
        return pointee.empty() ? std::string() : pointee + "^";
    }

    // Intrinsic result structs (frexp, modf) have no declaration in source;
    // their fields still resolve like those of a declared struct.
    Binding EnsureBuiltinStruct(const StdLib::BuiltinStructType& structure) {
        const std::string id = std::string("builtin:type:") + structure.name;
        auto known = typesByName_.find(id);
        if (known != typesByName_.end()) return known->second;
        AddSymbol({id, "struct", structure.name, id, "builtin", {}, {}});
        SetStableId(id, id);
        for (u32 i = 0; i < structure.fieldCount; i++) {
            const std::string fieldName = structure.fields[i].name;
            const std::string fieldId = id + "/field:" + fieldName;
            const std::string fieldType = SourceTypeName(structure.fields[i].type);
            AddSymbol({fieldId, "struct-field", fieldName, fieldId, id, fieldType, {}});
            SetStableId(fieldId, fieldId);
            fields_[ScopedKey(id, fieldName)] = {fieldId, fieldType};
        }
        typesByName_[id] = {id, id};
        return {id, id};
    }

    std::string CanonicalType(std::string name, std::string owner) {
        Binding type = EnsureType(name, owner);
        return type.id.empty() ? std::string() : type.type;
    }

    std::string TypeSpelling(const std::string& type) const {
        auto found = symbolIndices_.find(type);
        if (found == symbolIndices_.end()) return type;
        const Symbol& symbol = index_.symbols[found->second];
        auto owner = symbolIndices_.find(symbol.owner);
        if (owner != symbolIndices_.end() && index_.symbols[owner->second].kind == "module") {
            return index_.symbols[owner->second].name + "::" + symbol.name;
        }
        return symbol.name;
    }

    void AddTypeReference(const std::string& from, const std::string& typeName,
                          const std::string& role) {
        const Binding target = EnsureType(typeName);
        AddReference(from, target.id, role);
    }

    void PushScope() { scopes_.emplace_back(); }
    void PopScope() { if (!scopes_.empty()) scopes_.pop_back(); }

    void Bind(const std::string& name, const Binding& binding) {
        if (scopes_.empty()) PushScope();
        scopes_.back()[name] = binding;
    }

    Binding Lookup(const std::string& name) const {
        for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
            auto found = scope->find(name);
            if (found != scope->end()) return found->second;
        }
        const auto visible = VisibleScopes(CurrentOwner());
        for (const auto& scope : visible) {
            auto field = fields_.find(ScopedKey(scope, name));
            if (field != fields_.end()) return field->second;
        }
        for (const auto& scope : visible) {
            auto constant = consts_.find(ScopedKey(scope, name));
            if (constant != consts_.end()) return constant->second;
        }
        if (errors_ && currentStage_ != ASTNodeType::INVALID) {
            for (const auto& scope : visible) {
                auto attribute = attributes_.find(ScopedKey(scope, name));
                if (attribute != attributes_.end()) return attribute->second;
            }
        }
        if (errors_ && inVariantRule_) {
            for (const auto& scope : visible) {
                auto variant = variants_.find(ScopedKey(scope, name));
                if (variant != variants_.end()) return variant->second;
            }
        }
        return {};
    }

    std::string ModuleIdByNameHash(u32 nameHash) const {
        if (nameHash == 0) return {};
        auto module = modulesByName_.find(ReverseLookup::GetString(nameHash));
        return module == modulesByName_.end() ? std::string() : module->second;
    }

    // `Module::Type` written in a declaration whose type starts at `typePosition`.
    // The qualifier occurrence is `<owner>/type-qualifier`, or
    // `<function>/return-type-qualifier` for a function's return type.
    void AddQualifierReference(const std::string& owner, u32 typePosition,
                               const char* suffix = "/type-qualifier",
                               const char* sourceFile = nullptr) {
        const ModuleNameSite* qualifier = ast_.FindTypeQualifier(typePosition, sourceFile);
        if (!qualifier) return;
        AddReference(owner + suffix, ModuleIdByNameHash(qualifier->moduleNameHash),
                     "qualifier");
    }

    ExprInfo VisitFoldedConstant(NodeRef literal, const FoldedConstantData& folded) {
        const std::string name = ResolveName(folded.name);
        Binding target;
        if (folded.qualifier.IsValid()) {
            const std::string module = ModuleIdByNameHash(folded.moduleNameHash);
            AddReference(NodeId(folded.qualifier), module, "qualifier");
            auto constant = consts_.find(ScopedKey(module, name));
            if (constant != consts_.end()) target = constant->second;
        } else {
            target = Lookup(name);
        }
        AddReference(FoldedConstantId(literal), target.id, "read");
        return {target.type, target.id};
    }

    void VisitConstDecls(const ArenaArray<NodeRef>& consts) {
        for (u32 i = 0; i < consts.count; i++) {
            NodeRef ref = consts[i];
            if (!visitedVariables_.insert(ref.packed).second) continue;
            const VariableDeclData& variable = ast_.GetVariableDecl(ref);
            VisitExpr(variable.initializer, "read");
            CheckShadowing(ref, NodeId(ref), ResolveName(variable.name), variable.namePosition, "Constant");
            CheckType(ref, ResolveName(variable.type), variable.typePosition);
            AddTypeReference(NodeId(ref), ResolveName(variable.type), "type");
        }
    }

    FunctionTarget ResolveFunction(const std::string& scope, const std::string& name,
                                   const std::vector<ExprInfo>& arguments) const {
        // Explicit receivers/qualifiers cannot fall back into a different scope.
        const auto scopes = scope.empty() ? VisibleScopes(CurrentOwner())
                                         : std::vector<std::string>{scope};
        for (const std::string& candidateScope : scopes) {
            auto found = functionsByScope_.find(ScopedKey(candidateScope, name));
            if (found == functionsByScope_.end()) continue;
            const FunctionTarget* match = nullptr;
            for (const FunctionTarget& target : found->second) {
                if (target.parameterTypes.size() != arguments.size()) continue;
                bool matches = true;
                for (size_t i = 0; i < arguments.size(); i++) {
                    if (!arguments[i].type.empty() && !target.parameterTypes[i].empty() &&
                        target.parameterTypes[i] != arguments[i].type) {
                        matches = false;
                        break;
                    }
                }
                if (matches) {
                    if (match) return {}; // Ambiguous, so do not claim a semantic target.
                    match = &target;
                }
            }
            if (match) return *match;
            // A non-matching overload does not hide viable outer overloads.
        }
        return {};
    }

    std::string ResolveQualifiedModule(const ArenaString& writtenName,
                                       u32 qualifiedNameHash) const {
        // The parser canonicalizes this name using the aliases in the source
        // scope, while preserving the written qualifier in the identifier node.
        // moduleIndex is a symbol-table index, not an AST module-pool index.
        if (qualifiedNameHash != 0) {
            const std::string qualifiedName = ReverseLookup::GetString(qualifiedNameHash);
            const size_t separator = qualifiedName.find("::");
            if (separator != std::string::npos) {
                auto module = modulesByName_.find(qualifiedName.substr(0, separator));
                if (module != modulesByName_.end()) return module->second;
            }
        }
        auto module = modulesByName_.find(ResolveName(writtenName));
        return module == modulesByName_.end() ? std::string() : module->second;
    }

    void VisitAliases(NodeRef owner) {
        if (!errors_) return;
        for (u32 i = 0; i < ast_.typeAliases.count; i++) {
            const TypeAliasSite& alias = ast_.typeAliases[i];
            if (alias.owner != owner) continue;
            CheckType(owner, ResolveName(alias.target), alias.targetPosition,
                      ast_.sourceFiles[alias.sourceFile]);
        }
    }

    void VisitImports(const std::string& owner, const ArenaArray<ArenaString>& imports,
                      const ArenaArray<ArenaString>& usingImports) {
        for (u32 i = 0; i < imports.count; i++) {
            const std::string name = ResolveName(imports[i]);
            auto module = modulesByName_.find(name);
            if (module != modulesByName_.end()) {
                AddReference(owner + "/import:" + std::to_string(i), module->second, "import");
            }
        }
        for (u32 i = 0; i < usingImports.count; i++) {
            auto module = modulesByName_.find(ResolveName(usingImports[i]));
            if (module != modulesByName_.end()) {
                AddReference(owner + "/using:" + std::to_string(i), module->second, "using");
            }
        }
    }

    void VisitModule(NodeRef ref) {
        const ModuleNodeData& module = ast_.GetModule(ref);
        const std::string previousModule = currentModule_;
        const NodeRef previousSource = sourceDeclaration_;
        sourceDeclaration_ = ref;
        currentModule_ = NodeId(ref);
        VisitAliases(ref);
        VisitImports(currentModule_, module.imports, module.usingImports);
        VisitConstDecls(module.consts);
        for (u32 i = 0; i < module.functions.count; i++) VisitFunction(module.functions[i], currentModule_);
        for (u32 i = 0; i < module.structs.count; i++) VisitStructMethods(module.structs[i]);
        if (errors_) VisitVariants(module.variantDecls, module.variantRules);
        currentModule_ = previousModule;
        sourceDeclaration_ = previousSource;
    }

    void VisitPipeline(NodeRef ref) {
        const PipelineData& pipeline = ast_.GetPipeline(ref);
        const std::string previousPipeline = currentPipeline_;
        const NodeRef previousSource = sourceDeclaration_;
        sourceDeclaration_ = ref;
        currentPipeline_ = NodeId(ref);
        VisitAliases(ref);
        VisitImports(currentPipeline_, pipeline.imports, pipeline.usingImports);
        VisitConstDecls(pipeline.consts);

        for (u32 i = 0; i < pipeline.functions.count; i++) {
            VisitFunction(pipeline.functions[i], currentPipeline_);
        }
        for (u32 i = 0; i < pipeline.structs.count; i++) VisitStructMethods(pipeline.structs[i]);
        VisitVariants(pipeline.variantDecls, pipeline.variantRules);
        for (u32 i = 0; i < pipeline.passes.count; i++) VisitPass(pipeline.passes[i]);
        VisitNode(pipeline.computeGraph);
        currentPipeline_ = previousPipeline;
        sourceDeclaration_ = previousSource;
    }

    void VisitVariants(const ArenaArray<PipelineVariantDeclData>& declarations,
                       const ArenaArray<VariantRuleData>& rules) {
        for (u32 i = 0; i < declarations.count; i++) {
            const PipelineVariantDeclData& variant = declarations[i];
            VisitExpr(variant.defaultExpr, "read");
        }
        const bool previousRule = inVariantRule_;
        inVariantRule_ = true;
        for (u32 i = 0; i < rules.count; i++) {
            VisitExpr(rules[i].lhs, "read");
            VisitExpr(rules[i].rhs, "read");
        }
        inVariantRule_ = previousRule;
    }

    void VisitStructMethods(NodeRef ref) {
        if (ref.IsNull() || ref.Type() != ASTNodeType::STRUCT_DECL) return;
        const StructDeclData& structure = ast_.GetStructDecl(ref);
        const NodeRef previousSource = sourceDeclaration_;
        sourceDeclaration_ = ref;
        const std::string previousOwner = currentOwner_;
        currentOwner_ = NodeId(ref);
        for (u32 i = 0; i < structure.fields.count; i++) {
            CheckType(ref, FieldTypeName(ref, structure.fields[i]), structure.fields[i].typePosition);
        }
        for (u32 i = 0; i < structure.methods.count; i++) {
            VisitFunction(structure.methods[i], NodeId(ref));
        }
        currentOwner_ = previousOwner;
        sourceDeclaration_ = previousSource;
    }

    void VisitPass(NodeRef ref) {
        if (ref.IsNull()) return;
        const PassData& pass = ast_.GetPass(ref);
        const std::string previousPass = currentPass_;
        const std::string previousOwner = currentOwner_;
        currentPass_ = NodeId(ref);
        currentOwner_ = currentPass_;

        for (u32 i = 0; i < pass.usedAttributes.count; i++) {
            auto attribute = attributes_.find(ScopedKey(currentPipeline_, ResolveName(pass.usedAttributes[i])));
            if (attribute != attributes_.end()) {
                AddReference(currentPass_ + "/used-attribute:" + std::to_string(i),
                             attribute->second.id, "attribute");
            }
        }
        PushScope();
        for (u32 i = 0; i < pass.consts.count; i++) {
            VisitVariableDecl(pass.consts[i]);
        }
        for (u32 i = 0; i < pass.functions.count; i++) VisitFunction(pass.functions[i], currentPass_);
        VisitStage(pass.vertexShader, ASTNodeType::VERTEX_STAGE);
        VisitStage(pass.fragmentShader, ASTNodeType::FRAGMENT_STAGE);
        VisitStage(pass.computeShader, ASTNodeType::COMPUTE_STAGE);
        VisitExpr(pass.passBlockCall, "call");
        PopScope();

        currentPass_ = previousPass;
        currentOwner_ = previousOwner;
    }

    void VisitStage(NodeRef ref, ASTNodeType stage) {
        if (ref.IsNull() || !visitedStages_.insert(ref.packed).second) return;
        const ASTNodeType previousStage = currentStage_;
        currentStage_ = stage;
        PushScope();
        VisitNode(ast_.GetShaderStage(ref).body);
        VisitExpr(ast_.GetShaderStage(ref).deferredExpr, "read");
        PopScope();
        currentStage_ = previousStage;
    }

    void VisitFunction(NodeRef ref, const std::string& owner) {
        if (ref.IsNull() || !visitedFunctions_.insert(ref.packed).second) return;
        const FunctionDeclData& function = ast_.GetFunction(ref);
        const std::string functionId = NodeId(ref);
        const NodeRef previousSource = sourceDeclaration_;
        sourceDeclaration_ = ref;
        const std::string previousOwner = currentOwner_;
        currentOwner_ = functionId;
        const std::string previousModule = currentModule_;
        const std::string previousPipeline = currentPipeline_;
        const std::string previousPass = currentPass_;
        if (owner.rfind("MODULE:", 0) == 0) currentModule_ = owner;
        if (owner.rfind("PIPELINE:", 0) == 0) currentPipeline_ = owner;
        if (owner.rfind("PASS:", 0) == 0) currentPass_ = owner;

        CheckType(ref, FunctionReturnType(ref), function.returnTypePosition);
        AddTypeReference(functionId, FunctionReturnType(ref), "return-type");
        AddQualifierReference(functionId, function.returnTypePosition,
                              "/return-type-qualifier", ast_.GetDeclarationSource(ref));
        PushScope();
        for (u32 i = 0; i < function.parameters.count; i++) {
            const std::string parameterId = functionId + "/parameter:" + std::to_string(i);
            const std::string name = ResolveName(function.parameters[i].first);
            const std::string type = ResolveName(function.parameters[i].second);
            AddSymbol({parameterId, "parameter", name, parameterId, functionId, type, {}});
            if (i < function.parameterArraySizes.count) {
                const auto& sizes = function.parameterArraySizes[i];
                for (u32 j = 0; j < sizes.count; j++) FindSymbol(parameterId)->arraySizes.push_back(sizes[j]);
            }
            const std::string stableFunction = StableIdOf(functionId);
            if (!stableFunction.empty()) {
                SetStableId(parameterId, stableFunction + "/parameter:" + std::to_string(i));
            }
            AddTypeReference(parameterId, type, "type");
            if (i < function.parameterPositions.count) {
                CheckType(ref, type, function.parameterPositions[i].typePosition);
                AddQualifierReference(parameterId, function.parameterPositions[i].typePosition,
                                      "/type-qualifier", ast_.GetDeclarationSource(ref));
            }
            if (i < function.parameterPositions.count) {
                CheckShadowing(ref, parameterId, name, function.parameterPositions[i].namePosition, "Parameter");
            }
            std::string boundType = CanonicalType(type, functionId);
            if (IsPointerParameter(function, i)) boundType = PointerType(boundType);
            Bind(name, {parameterId, boundType});
        }
        VisitNode(function.body);
        PopScope();

        sourceDeclaration_ = previousSource;
        currentOwner_ = previousOwner;
        currentModule_ = previousModule;
        currentPipeline_ = previousPipeline;
        currentPass_ = previousPass;
    }

    void VisitVariableDecl(NodeRef ref) {
        if (ref.IsNull() || ref.Type() != ASTNodeType::VARIABLE_DECL) return;
        if (!visitedVariables_.insert(ref.packed).second) return;
        const VariableDeclData& variable = ast_.GetVariableDecl(ref);
        VisitExpr(variable.initializer, "read");
        const std::string name = ResolveName(variable.name);
        const std::string type = QualifiedTypeName(ast_, ResolveName(variable.type),
            variable.typePosition, ast_.GetDeclarationSource(ref));
        CheckType(ref, type, variable.typePosition);
        AddTypeReference(NodeId(ref), type, "type");
        AddQualifierReference(NodeId(ref), variable.typePosition,
                              "/type-qualifier", ast_.GetDeclarationSource(ref));
        CheckShadowing(ref, NodeId(ref), name, variable.namePosition, "Variable");
        // A pointer local (`Type^ p`) has its pointee's type plus `^`, like a
        // pointer parameter.
        const size_t caret = type.find('^');
        Bind(name, {NodeId(ref), caret == std::string::npos
                                     ? CanonicalType(type, CurrentOwner())
                                     : PointerType(CanonicalType(type.substr(0, caret), CurrentOwner()))});
    }

    Binding EnsureInterface(const std::string& name, bool fragmentOutput) {
        if (currentPass_.empty()) return {};
        if (fragmentOutput) {
            auto declared = fragmentOutputs_.find(ScopedKey(currentPass_, name));
            if (declared != fragmentOutputs_.end()) return declared->second;
        }

        const std::string key = ScopedKey(currentPass_,
                                           fragmentOutput ? "fragment-output:" + name : name);
        auto existing = interfaces_.find(key);
        if (existing != interfaces_.end()) return existing->second;

        const std::string id = currentPass_ +
            (fragmentOutput ? "/fragment-output:" : "/interface:") + name;
        const std::string kind = fragmentOutput ? "fragment-output" : "stage-interface";
        AddSymbol({id, kind, name, id, currentPass_, {}, {}});
        const std::string stablePass = StableIdOf(currentPass_);
        if (!stablePass.empty()) {
            SetStableId(id, stablePass +
                (fragmentOutput ? "/fragment-output:" : "/interface:") + name);
        }
        Binding binding{id, {}};
        interfaces_[key] = binding;
        return binding;
    }

    ExprInfo VisitMember(NodeRef ref, const std::string& role) {
        const MemberAccessData& member = ast_.GetMemberAccess(ref);
        const std::string memberName = ResolveName(member.member);

        if (member.object.Type() == ASTNodeType::IDENTIFIER) {
            const IdentifierData& object = ast_.GetIdentifier(member.object);
            Binding target;
            auto visibleBinding = [&](const auto& bindings) -> Binding {
                for (const auto& owner : VisibleScopes(CurrentOwner())) {
                    auto found = bindings.find(ScopedKey(owner, memberName));
                    if (found != bindings.end()) return found->second;
                }
                return {};
            };
            std::string edgeRole = role;
            switch (object.identifierKind) {
                case SpecialIdentifier::ATTRIBUTES:
                    target = visibleBinding(attributes_);
                    edgeRole = "attribute";
                    break;
                case SpecialIdentifier::RESOURCES:
                    target = visibleBinding(resources_);
                    edgeRole = "resource";
                    break;
                case SpecialIdentifier::VARIANTS:
                    target = visibleBinding(variants_);
                    edgeRole = "variant";
                    break;
                case SpecialIdentifier::INPUT:
                    target = EnsureInterface(memberName, false);
                    edgeRole = "input";
                    break;
                case SpecialIdentifier::OUTPUT:
                    target = EnsureInterface(memberName,
                        currentStage_ == ASTNodeType::FRAGMENT_STAGE);
                    edgeRole = "output";
                    break;
                default:
                    break;
            }
            if (!target.id.empty()) {
                AddReference(NodeId(ref), target.id, edgeRole);
                return {target.type, target.id};
            }

            if (errors_ && member.isModuleQualified) {
                Binding enumType = EnsureType(ResolveName(object.name));
                if (enumType.id.rfind("ENUM_DECL:", 0) == 0) {
                    const u32 index = static_cast<u32>(std::strtoul(enumType.id.c_str() + 10, nullptr, 10));
                    const EnumDeclData& enumeration = ast_.enumDecls[index];
                    for (u32 i = 0; i < enumeration.variants.count; i++) {
                        if (ResolveName(ast_.GetEnumDecl(enumeration.variants[i]).currentVariant.name) == memberName) {
                            return {enumType.type, NodeId(enumeration.variants[i])};
                        }
                    }
                    Error(ref, "Unknown enum variant '" + memberName + "'", memberName);
                    return {};
                }
            }
            if (member.isModuleQualified) {
                const std::string module = ResolveQualifiedModule(object.name, member.qualifiedNameHash);
                if (!module.empty()) {
                    AddReference(NodeId(member.object), module, "qualifier");
                    FunctionTarget function = ResolveFunction(module, memberName, {});
                    if (!function.id.empty()) {
                        AddReference(NodeId(ref), function.id, role);
                        return {function.returnType, function.id};
                    }
                    auto type = typesByScope_.find(ScopedKey(module, memberName));
                    if (type != typesByScope_.end()) {
                        AddReference(NodeId(ref), type->second.id, "type");
                        return {type->second.type, type->second.id};
                    }
                    auto constant = consts_.find(ScopedKey(module, memberName));
                    if (constant != consts_.end()) return {constant->second.type, constant->second.id};
                    Error(ref, "Unknown name '" + ResolveName(object.name) + "::" + memberName + "'", memberName);
                } else {
                    const std::string name = ResolveName(object.name);
                    Error(member.object, "Unknown module '" + name + "'", name);
                }
                return {};
            }
            if (object.identifierKind == SpecialIdentifier::ATTRIBUTES ||
                object.identifierKind == SpecialIdentifier::RESOURCES ||
                object.identifierKind == SpecialIdentifier::VARIANTS) {
                Error(ref, "Unknown member '" + memberName + "'", memberName);
                return {};
            }
        }

        ExprInfo objectInfo = VisitExpr(member.object, "read");
        const Symbol* objectSymbol = objectInfo.target.empty() ? nullptr : FindSymbol(objectInfo.target);
        if (objectSymbol && !objectSymbol->arraySizes.empty()) {
            // Array subscripts retain the declaration target. Only remaining
            // dimensions have a built-in length. An element can have its own
            // struct field named length.
            u32 consumed = 0;
            NodeRef object = member.object;
            while (object.Type() == ASTNodeType::ARRAY_ACCESS) {
                ++consumed;
                object = ast_.GetArrayAccess(object).array;
            }
            // Arithmetic may infer its result type from an array element
            // without denoting the array itself (e.g. (mats[i] * v).xyz).
            const bool named = object.Type() == ASTNodeType::IDENTIFIER ||
                               object.Type() == ASTNodeType::MEMBER_ACCESS;
            if (named && consumed < objectSymbol->arraySizes.size()) {
                if (memberName == "length") return {"int", {}};
                Error(ref, "Index the array before accessing member '" + memberName + "'", memberName);
                return {};
            }
        }
        Binding type = EnsureType(objectInfo.type);
        auto field = fields_.find(ScopedKey(type.id, memberName));
        if (field != fields_.end()) {
            AddReference(NodeId(ref), field->second.id, role == "write" ? "write" : "member");
            return {field->second.type, field->second.id};
        }

        const std::string builtinPrefix = "builtin:type:";
        const bool builtinStruct = type.id.rfind(builtinPrefix, 0) == 0 &&
            StdLib::FindBuiltinStructType(
                Utils::HashStr(type.id.c_str() + builtinPrefix.size())) != nullptr;
        if (type.id.rfind("STRUCT_DECL:", 0) == 0 || builtinStruct) {
            Error(ref, "Unknown field '" + memberName + "' on type '" + TypeSpelling(type.id) + "'", memberName);
        }
        // Vector component/swizzle access is structural, not a declaration, so
        // it intentionally has no semantic target in the sidecar.
        return {};
    }

    ExprInfo VisitCall(NodeRef ref) {
        const FunctionCallData& call = ast_.GetFunctionCall(ref);
        std::vector<ExprInfo> arguments;
        arguments.reserve(call.arguments.count);
        for (u32 i = 0; i < call.arguments.count; i++) {
            arguments.push_back(VisitExpr(call.arguments[i], "read"));
        }

        const std::string name = ResolveName(call.name);
        if (errors_ && (call.flags & FunctionCallFlags::IS_MODULE_FUNCTION) != 0) {
            Binding type;
            if (call.moduleObject.Type() == ASTNodeType::IDENTIFIER) {
                type = EnsureType(ResolveName(ast_.GetIdentifier(call.moduleObject).name));
            } else if (call.moduleObject.Type() == ASTNodeType::MEMBER_ACCESS) {
                type = EnsureType(VisitMember(call.moduleObject, "type").type);
            }
            if (type.id.rfind("ENUM_DECL:", 0) == 0) {
                const u32 enumIndex = static_cast<u32>(std::strtoul(type.id.c_str() + 10, nullptr, 10));
                const EnumDeclData& enumeration = ast_.enumDecls[enumIndex];
                for (u32 i = 0; i < enumeration.variants.count; i++) {
                    if (ResolveName(ast_.GetEnumDecl(enumeration.variants[i]).currentVariant.name) == name) {
                        return {type.type, NodeId(enumeration.variants[i])};
                    }
                }
                Error(ref, "Unknown enum variant '" + name + "'", name);
                return {};
            }
        }
        if ((call.flags & FunctionCallFlags::IS_MODULE_FUNCTION) != 0 &&
            call.moduleObject.Type() == ASTNodeType::IDENTIFIER) {
            const std::string module = ResolveQualifiedModule(
                ast_.GetIdentifier(call.moduleObject).name, call.moduleQualifiedHash);
            if (!module.empty()) {
                AddReference(NodeId(call.moduleObject), module, "qualifier");
                FunctionTarget target = ResolveFunction(module, name, arguments);
                if (!target.id.empty()) {
                    AddReference(NodeId(ref), target.id, "call");
                    return {target.returnType, target.id};
                }
                if (!HasFunction(module, name) && typesByScope_.find(ScopedKey(module, name)) == typesByScope_.end()) {
                    Error(ref, "Unknown function '" + ResolveName(ast_.GetIdentifier(call.moduleObject).name) + "::" + name + "'", name);
                }
            } else {
                const std::string written = ResolveName(ast_.GetIdentifier(call.moduleObject).name);
                Error(call.moduleObject, "Unknown module '" + written + "'", written);
            }
            return {};
        }

        if ((call.flags & FunctionCallFlags::IS_METHOD_CALL) != 0 && call.moduleObject.IsValid()) {
            ExprInfo receiver = VisitExpr(call.moduleObject, "read");
            Binding receiverType = EnsureType(receiver.type);
            if (receiverType.id.empty()) return {};
            FunctionTarget target = ResolveFunction(receiverType.id, name, arguments);
            if (!target.id.empty()) {
                AddReference(NodeId(ref), target.id, "call");
                return {target.returnType, target.id};
            }
            if (receiverType.id.rfind("STRUCT_DECL:", 0) == 0 && !HasFunction(receiverType.id, name)) {
                Error(ref, "Unknown method '" + name + "' on type '" + TypeSpelling(receiverType.id) + "'", name);
            }
            return {};
        }

        Binding declaredType = EnsureType(name);
        if (!declaredType.id.empty() && declaredType.id.rfind("builtin:", 0) != 0) {
            AddReference(NodeId(ref), declaredType.id, "construct");
            return {declaredType.type, declaredType.id};
        }

        FunctionTarget target = ResolveFunction({}, name, arguments);
        if (!target.id.empty() && (call.flags & FunctionCallFlags::IS_INTRINSIC) == 0) {
            AddReference(NodeId(ref), target.id, "call");
            return {target.returnType, target.id};
        }

        // Constructors and intrinsics are static semantic symbols. They are
        // emitted only when used, keeping the sidecar compact.
        if ((call.flags & FunctionCallFlags::IS_INTRINSIC) == 0) {
            Binding type = EnsureType(name);
            if (type.id.empty() && !HasFunction({}, name)) {
                Error(ref, "Unknown function '" + name + "'", name);
            }
            AddReference(NodeId(ref), type.id, "construct");
            // Builtin structs are typed by their id, like declared structs.
            return {type.id.empty() ? name : type.type, type.id};
        }
        const std::string builtinId = "builtin:function:" + name;
        AddSymbol({builtinId, "intrinsic", name, builtinId, "builtin", {}, {}});
        SetStableId(builtinId, builtinId);
        AddReference(NodeId(ref), builtinId, "call");
        if (call.intrinsicIndex >= std::size(StdLib::INTRINSICS)) return {};
        std::vector<std::string> argumentTypes;
        argumentTypes.reserve(arguments.size());
        for (const ExprInfo& argument : arguments) argumentTypes.push_back(argument.type);
        const StdLib::IntrinsicData& intrinsic = StdLib::INTRINSICS[call.intrinsicIndex];
        if (const StdLib::BuiltinStructType* structure = StdLib::FindBuiltinStructResult(
                static_cast<StdLib::Intrinsic>(intrinsic.enumIndex))) {
            return {EnsureBuiltinStruct(*structure).type, builtinId};
        }
        return {IntrinsicResultType(intrinsic, argumentTypes), builtinId};
    }

    ExprInfo VisitExpr(NodeRef ref, const std::string& role) {
        if (ref.IsNull()) return {};
        switch (ref.Type()) {
            case ASTNodeType::IDENTIFIER: {
                const IdentifierData& identifier = ast_.GetIdentifier(ref);
                if (identifier.identifierKind != SpecialIdentifier::NONE) {
                    if (identifier.identifierKind == SpecialIdentifier::SELF) {
                        // Receiver typing is needed by AST export as well as validation.
                        for (const auto& owner : VisibleScopes(CurrentOwner())) {
                            if (owner.rfind("STRUCT_DECL:", 0) == 0 || owner.rfind("ENUM_DECL:", 0) == 0) {
                                AddReference(NodeId(ref), owner, "type");
                                return {owner, {}};
                            }
                        }
                    }
                    if (identifier.identifierKind == SpecialIdentifier::ATTRIBUTES ||
                        identifier.identifierKind == SpecialIdentifier::RESOURCES ||
                        identifier.identifierKind == SpecialIdentifier::VARIANTS) {
                        const std::string name = ResolveName(identifier.name);
                        Error(ref, "'" + name + "' cannot be used as a value", name);
                    }
                    return {};
                }
                Binding binding = Lookup(ResolveName(identifier.name));
                if (!binding.id.empty()) AddReference(NodeId(ref), binding.id, role);
                else Error(ref, "Unknown identifier '" + ResolveName(identifier.name) + "'", ResolveName(identifier.name));
                return {binding.type, binding.id};
            }
            case ASTNodeType::LITERAL: {
                if (const auto* folded = ast_.FindFoldedConstant(ref)) {
                    ExprInfo constant = VisitFoldedConstant(ref, *folded);
                    if (!constant.type.empty()) return constant;
                }
                const LiteralValue& value = ast_.GetLiteral(ref).value;
                switch (value.type) {
                    case LiteralValue::INT64: return {"int64", {}};
                    case LiteralValue::UINT64: return {"uint64", {}};
                    case LiteralValue::DOUBLE: return {"double", {}};
                    case LiteralValue::FLOAT: return {"float", {}};
                    case LiteralValue::INT: return {"int", {}};
                    case LiteralValue::UINT: return {"uint", {}};
                    case LiteralValue::BOOL: return {"bool", {}};
                    case LiteralValue::STRING: return {"string", {}};
                    case LiteralValue::FLOAT2: return {"float2", {}};
                    case LiteralValue::FLOAT3: return {"float3", {}};
                    case LiteralValue::FLOAT4: return {"float4", {}};
                    case LiteralValue::INT2: return {"int2", {}};
                    case LiteralValue::INT3: return {"int3", {}};
                    case LiteralValue::INT4: return {"int4", {}};
                    case LiteralValue::UINT2: return {"uint2", {}};
                    case LiteralValue::UINT3: return {"uint3", {}};
                    case LiteralValue::UINT4: return {"uint4", {}};
                }
                return {};
            }
            case ASTNodeType::BINARY_OP: {
                const BinaryOpData& binary = ast_.GetBinaryOp(ref);
                ExprInfo left = VisitExpr(binary.left, "read");
                ExprInfo right = VisitExpr(binary.right, "read");
                return left.type.empty() ? right : left;
            }
            case ASTNodeType::UNARY_OP: {
                const UnaryOpData& unary = ast_.GetUnaryOp(ref);
                const bool mutating = unary.op == UnaryOpType::PRE_INCREMENT ||
                    unary.op == UnaryOpType::PRE_DECREMENT ||
                    unary.op == UnaryOpType::POST_INCREMENT ||
                    unary.op == UnaryOpType::POST_DECREMENT;
                ExprInfo info = VisitExpr(unary.operand, mutating ? "write" : "read");
                if (unary.op == UnaryOpType::ADDRESS_OF) {
                    info.type = PointerType(info.type);
                } else if (unary.op == UnaryOpType::DEREFERENCE && !info.type.empty() &&
                           info.type.back() == '^') {
                    info.type.pop_back();
                }
                return info;
            }
            case ASTNodeType::TERNARY_EXPRESSION: {
                const TernaryExprData& ternary = ast_.GetTernaryExpression(ref);
                VisitExpr(ternary.condition, "read");
                ExprInfo whenTrue = VisitExpr(ternary.trueExpr, "read");
                ExprInfo whenFalse = VisitExpr(ternary.falseExpr, "read");
                return whenTrue.type.empty() ? whenFalse : whenTrue;
            }
            case ASTNodeType::MEMBER_ACCESS:
                return VisitMember(ref, role);
            case ASTNodeType::ARRAY_ACCESS: {
                const ArrayAccessData& access = ast_.GetArrayAccess(ref);
                ExprInfo array = VisitExpr(access.array, role);
                VisitExpr(access.index, "read");
                return array;
            }
            case ASTNodeType::FUNCTION_CALL: {
                // A folded vector constant is a synthesized constructor call;
                // index the constant it was written as, not the constructor.
                if (const auto* folded = ast_.FindFoldedConstant(ref)) {
                    ExprInfo constant = VisitFoldedConstant(ref, *folded);
                    if (!constant.type.empty()) return constant;
                }
                return VisitCall(ref);
            }
            default:
                VisitNode(ref);
                return {};
        }
    }

    void VisitNode(NodeRef ref) {
        if (ref.IsNull()) return;
        switch (ref.Type()) {
            case ASTNodeType::VARIABLE_DECL:
                VisitVariableDecl(ref);
                break;
            case ASTNodeType::ASSIGNMENT: {
                const AssignmentData& assignment = ast_.GetAssignment(ref);
                ExprInfo target = VisitExpr(assignment.target, "write");
                ExprInfo value = VisitExpr(assignment.value, "read");
                if (!target.target.empty()) {
                    AddDefinition(target.target, NodeId(ref));
                    Symbol* symbol = FindSymbol(target.target);
                    if (symbol && symbol->type.empty() && !value.type.empty()) symbol->type = TypeSpelling(value.type);
                }
                break;
            }
            case ASTNodeType::RETURN:
                VisitExpr(ast_.GetAssignment(ref).value, "read");
                break;
            case ASTNodeType::BLOCK:
            case ASTNodeType::EVAL_BLOCK: {
                PushScope();
                const BlockData& block = ast_.GetBlock(ref);
                for (u32 i = 0; i < block.statements.count; i++) VisitNode(block.statements[i]);
                PopScope();
                break;
            }
            case ASTNodeType::IF_STATEMENT:
            case ASTNodeType::EVAL_IF: {
                const BlockData& conditional = ast_.GetBlock(ref);
                if (conditional.statements.count > 0) VisitExpr(conditional.statements[0], "read");
                for (u32 i = 1; i < conditional.statements.count; i++) VisitNode(conditional.statements[i]);
                break;
            }
            case ASTNodeType::FOR_CSTYLE: {
                const ForCStyleData& loop = ast_.GetForCStyle(ref);
                PushScope();
                VisitNode(loop.init);
                VisitExpr(loop.condition, "read");
                VisitExpr(loop.increment, "read");
                VisitNode(loop.body);
                PopScope();
                break;
            }
            case ASTNodeType::FOR_RANGE: {
                const ForRangeData& loop = ast_.GetForRange(ref);
                PushScope();
                VisitExpr(loop.rangeStart, "read");
                VisitExpr(loop.rangeEnd, "read");
                VisitExpr(loop.step, "read");
                if (loop.iteratorVar.Type() == ASTNodeType::VARIABLE_DECL) {
                    VisitVariableDecl(loop.iteratorVar);
                } else if (loop.iteratorVar.Type() == ASTNodeType::IDENTIFIER) {
                    const std::string id = NodeId(ref) + "/iterator:0";
                    const std::string name = ResolveName(ast_.GetIdentifier(loop.iteratorVar).name);
                    AddSymbol({id, "loop-iterator", name, id, NodeId(ref), {}, {}});
                    CheckShadowing(loop.iteratorVar, id, name, ast_.FindPosition(loop.iteratorVar), "Loop variable");
                    Bind(name, {id, {}});
                }
                VisitNode(loop.body);
                PopScope();
                break;
            }
            case ASTNodeType::FOR_COLLECTION: {
                const ForCollectionData& loop = ast_.GetForCollection(ref);
                const ExprInfo collection = VisitExpr(loop.collection, "read");
                PushScope();
                if (loop.iteratorVar.Type() == ASTNodeType::VARIABLE_DECL) {
                    VisitVariableDecl(loop.iteratorVar);
                } else if (loop.iteratorVar.Type() == ASTNodeType::IDENTIFIER) {
                    const std::string id = NodeId(ref) + "/iterator:0";
                    const std::string name = ResolveName(ast_.GetIdentifier(loop.iteratorVar).name);
                    AddSymbol({id, "loop-iterator", name, id, NodeId(ref), TypeSpelling(collection.type), {}});
                    CheckShadowing(loop.iteratorVar, id, name, ast_.FindPosition(loop.iteratorVar), "Loop variable");
                    Bind(name, {id, collection.type});
                }
                VisitNode(loop.body);
                PopScope();
                break;
            }
            case ASTNodeType::LOOP: {
                const LoopData& loop = ast_.GetLoop(ref);
                VisitExpr(loop.count, "read");
                VisitNode(loop.body);
                VisitExpr(loop.untilCondition, "read");
                break;
            }
            case ASTNodeType::PATTERN_MATCH:
            case ASTNodeType::PATTERN_MATCH_ARM: {
                const PatternMatchData& match = ast_.GetPatternMatch(ref);
                Binding scrutinee = Lookup(ResolveName(match.scrutinee));
                if (!scrutinee.id.empty()) AddReference(NodeId(ref), scrutinee.id, "read");
                PushScope();
                for (u32 i = 0; i < match.bindings.count; i++) {
                    const std::string id = NodeId(ref) + "/binding:" + std::to_string(i);
                    const std::string name = ResolveName(match.bindings[i].first);
                    const std::string type = ResolveName(match.bindings[i].second);
                    AddSymbol({id, "pattern-binding", name, id, NodeId(ref), type, {}});
                    AddTypeReference(id, type, "type");
                    Bind(name, {id, type});
                }
                VisitNode(match.body);
                for (u32 i = 0; i < match.statements.count; i++) VisitNode(match.statements[i]);
                for (u32 i = 0; i < match.arms.count; i++) VisitNode(match.arms[i]);
                VisitNode(match.defaultArm);
                PopScope();
                break;
            }
            case ASTNodeType::TYPE_PATTERN_MATCH: {
                const TypePatternMatchData& match = ast_.GetTypePatternMatch(ref);
                for (u32 i = 0; i < match.arms.count; i++) VisitNode(match.arms[i]);
                VisitNode(match.defaultArm);
                break;
            }
            case ASTNodeType::TYPE_PATTERN_ARM:
                VisitNode(ast_.GetTypePatternArm(ref).body);
                break;
            case ASTNodeType::SWITCH: {
                const SwitchData& switchNode = ast_.GetSwitch(ref);
                VisitExpr(switchNode.expression, "read");
                for (u32 i = 0; i < switchNode.cases.count; i++) VisitNode(switchNode.cases[i]);
                VisitNode(switchNode.defaultCase);
                break;
            }
            case ASTNodeType::SWITCH_CASE: {
                const SwitchCaseData& switchCase = ast_.GetSwitchCase(ref);
                for (u32 i = 0; i < switchCase.values.count; i++) VisitExpr(switchCase.values[i], "read");
                VisitNode(switchCase.body);
                break;
            }
            case ASTNodeType::PASS:
                VisitPass(ref);
                break;
            case ASTNodeType::FUNCTION:
            case ASTNodeType::MODULE_FUNCTION:
                VisitFunction(ref, OwnerOf(ref));
                break;
            case ASTNodeType::VERTEX_STAGE:
            case ASTNodeType::FRAGMENT_STAGE:
            case ASTNodeType::COMPUTE_STAGE:
                VisitStage(ref, ref.Type());
                break;
            case ASTNodeType::COMPUTE_GRAPH: {
                const ComputeGraphData& graph = ast_.GetComputeGraph(ref);
                for (u32 i = 0; i < graph.nodes.count; i++) {
                    const ComputeGraphNode& node = graph.nodes[i];
                    const std::string source = NodeId(ref) + "/node:" + std::to_string(i);
                    for (u32 j = 0; j < node.inputs.count; j++) {
                        Binding resource = resources_[ScopedKey(currentPipeline_, ResolveName(node.inputs[j].name))];
                        AddReference(source + "/input:" + std::to_string(j), resource.id, "resource-input");
                    }
                    for (u32 j = 0; j < node.outputs.count; j++) {
                        Binding resource = resources_[ScopedKey(currentPipeline_, ResolveName(node.outputs[j]))];
                        AddReference(source + "/output:" + std::to_string(j), resource.id, "resource-output");
                    }
                }
                break;
            }
            case ASTNodeType::IDENTIFIER:
            case ASTNodeType::LITERAL:
            case ASTNodeType::BINARY_OP:
            case ASTNodeType::UNARY_OP:
            case ASTNodeType::TERNARY_EXPRESSION:
            case ASTNodeType::MEMBER_ACCESS:
            case ASTNodeType::ARRAY_ACCESS:
            case ASTNodeType::FUNCTION_CALL:
                VisitExpr(ref, "read");
                break;
            default:
                break;
        }
    }
};

inline Index Build(const AST& ast) {
    return Builder(ast).Build();
}

} // namespace BWSL::AstReferenceIndex
