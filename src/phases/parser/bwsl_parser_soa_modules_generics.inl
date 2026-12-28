// Part of bwsl_parser_soa.cpp. Include from that file only.
// Module declarations, constraints, where clauses, generic functions, and shader stage expression resolution.
#pragma once
#include "bwsl_parser_soa.cpp"

//==============================================================================
// Module parsing
//==============================================================================

namespace BWSL {

NodeRef Parser::FindModuleNodeByIndex(u32 moduleIndex) const {
    if (moduleIndex == INVALID_INDEX || moduleIndex >= symbolTable.modules.count) {
        return NodeRef::Null();
    }

    u32 moduleHash = symbolTable.modules[moduleIndex].name.nameHash;
    for (u32 i = 0; i < ast->modules.count; i++) {
        if (ast->modules[i].name.nameHash == moduleHash) {
            return NodeRef(ASTNodeType::MODULE, i);
        }
    }
    return NodeRef::Null();
}

void Parser::RecordDeclarationSource(NodeRef node) {
    if (node.IsNull()) return;
    ast->SetDeclarationSource(node, ast->InternSourceFile(currentSourceName.c_str()));
}

void Parser::RecordMemberSources(NodeRef container) {
    auto recordNew = [&](const ArenaArray<NodeRef>& refs) {
        for (u32 i = 0; i < refs.count; i++) {
            if (ast->GetDeclarationSource(refs[i]) == nullptr) RecordDeclarationSource(refs[i]);
        }
    };
    if (container.Type() == ASTNodeType::MODULE) {
        const ModuleNodeData& module = ast->GetModule(container);
        recordNew(module.consts);
        recordNew(module.functions);
        recordNew(module.structs);
        recordNew(module.enums);
        recordNew(module.attributes);
        recordNew(module.resources);
        for (u32 i = 0; i < module.structs.count; i++) recordNew(ast->GetStructDecl(module.structs[i]).methods);
        for (u32 i = 0; i < module.enums.count; i++) recordNew(ast->GetEnumDecl(module.enums[i]).methods);
    } else if (container.Type() == ASTNodeType::PIPELINE) {
        const PipelineData& pipeline = ast->GetPipeline(container);
        recordNew(pipeline.consts);
        recordNew(pipeline.functions);
        recordNew(pipeline.structs);
        recordNew(pipeline.enums);
        recordNew(pipeline.attributes);
        recordNew(pipeline.resources);
        for (u32 i = 0; i < pipeline.structs.count; i++) recordNew(ast->GetStructDecl(pipeline.structs[i]).methods);
        for (u32 i = 0; i < pipeline.enums.count; i++) recordNew(ast->GetEnumDecl(pipeline.enums[i]).methods);
        recordNew(pipeline.constraints);
        recordNew(pipeline.passes);
        for (u32 i = 0; i < pipeline.passes.count; i++) {
            const PassData& pass = ast->GetPass(pipeline.passes[i]);
            recordNew(pass.consts);
            recordNew(pass.functions);
        }
    }
}

NodeRef Parser::RecordFoldedConstant(NodeRef literal, NodeRef qualifier, TokenRef nameToken) {
    if (literal.IsNull()) return literal;
    FoldedConstantData data{};
    data.literal = literal.packed;
    data.qualifier = qualifier;
    data.name = ArenaString::Make(sourceBase(), stream->GetOffset(nameToken),
                                  stream->GetLength(nameToken));
    SourceLocation loc = getLocation(stream->GetOffset(nameToken));
    data.namePosition = AST::PackPosition(loc.line, loc.column);
    if (qualifier.Type() == ASTNodeType::IDENTIFIER) {
        u32 moduleIdx = ResolveModuleIndexByWrittenName(ast->GetIdentifier(qualifier).name);
        if (moduleIdx != INVALID_INDEX && moduleIdx < symbolTable.modules.count) {
            data.moduleNameHash = symbolTable.modules[moduleIdx].name.nameHash;
        }
    }
    ast->foldedConstants.Push(arena, data);
    return literal;
}

void Parser::RecordTypeQualifierBeforeTypeName() {
    if (previous < 2 ||
        (stream->GetType(previous - 1) != TokenType::DOUBLE_COLON &&
         stream->GetType(previous - 1) != TokenType::DOT) ||
        (stream->GetType(previous - 2) != TokenType::IDENTIFIER &&
         stream->GetType(previous - 2) != TokenType::T &&
         stream->GetType(previous - 2) != TokenType::U &&
         stream->GetType(previous - 2) != TokenType::V)) {
        return;
    }
    const TokenRef qualifier = previous - 2;
    ModuleNameSite data{};
    SourceLocation loc = getLocation(stream->GetOffset(qualifier));
    data.position = AST::PackPosition(loc.line, loc.column);
    data.name = ArenaString::Make(sourceBase(), stream->GetOffset(qualifier),
                                  stream->GetLength(qualifier));
    u32 moduleIdx = ResolveModuleIndexByWrittenName(data.name);
    if (moduleIdx != INVALID_INDEX && moduleIdx < symbolTable.modules.count) {
        data.moduleNameHash = symbolTable.modules[moduleIdx].name.nameHash;
    }
    data.sourceFile = ast->InternSourceFile(currentSourceName.c_str()) + 1;
    ast->typeQualifiers.Push(arena, data);
}

void Parser::ParseModuleBody(NodeRef module, const ArenaString& moduleNameArena,
                             const std::string& moduleName) {
    const u32 firstResource = ast->GetModule(module).resources.count;
    while (!Check(TokenType::RIGHT_BRACE) && !Check(TokenType::EOF_TOKEN)) {
        ProgressGuard _pg_(this);
        if (Match(TokenType::IMPORT)) {
            ParseModuleImportList(module, false);
        } else if (Match(TokenType::USING)) {
            ParseUsingDeclaration(module, false);
        } else if (Match(TokenType::ATTRIBUTES)) {
            ParseAttributes(module, false);
        } else if (Match(TokenType::RESOURCES)) {
            if (ast->GetModule(module).resources.count > 0) {
                Error("Only one resources block is allowed per module");
                continue;
            }
            ParseResources(module, false);
        } else if (Match(TokenType::VARIANTS)) {
            if (ast->GetModule(module).variantDecls.count > 0 ||
                ast->GetModule(module).variantRules.count > 0) {
                Error("Only one variants block is allowed per module");
                continue;
            }
            ParseVariants(module, false);
        } else if (IsFunctionDeclStart()) {
            // Module function (may be generic or regular)
            NodeRef func = ParseFunction();
            if (func.IsValid()) {
                const FunctionDeclData& decl = ast->GetFunction(func);

                // Check if this is a generic function (already registered in ParseFunction)
                // by looking for it in genericFunctions array
                GenericFunctionData* gfn = SymbolTable::FindGenericFunction(&symbolTable, decl.name.nameHash);
                if (gfn != nullptr) {
                    // Generic function - already registered, just add to module's function list
                    ast->GetModule(module).functions.Push(arena, func);
                    // Note: Generic functions don't get AddModuleFunction symbol entry
                    // They'll be instantiated on demand during IR lowering
                } else {
                    // Regular function
                    std::vector<OverloadTypeMask> paramMasks;
                    BuildParamMasks(decl, paramMasks);
                    u64 signatureKey = HashOverloadSignature(paramMasks.data(),
                        static_cast<u32>(paramMasks.size()));

                    if (HasDuplicateFunctionInList(ast, ast->GetModule(module).functions,
                            decl, paramMasks, signatureKey)) {
                        Error("Function overload already declared");
                        continue;
                    }

                    ast->GetModule(module).functions.Push(arena, func);

                    // Add to symbol table with module prefix
                    Symbol* sym = SymbolTable::AddModuleFunction(&symbolTable,
                        decl.name, moduleNameArena);
                    if (!sym) {
                        Error("Function already declared");
                        continue;
                    }
                    FillFunctionData(&symbolTable, arena, decl, func, paramMasks, signatureKey, sym->index);
                }
            }
        } else if (Match(TokenType::STRUCT)) {
            // Module struct
            NodeRef structNode = ParseStruct();
            if (structNode.IsValid()) {
                ast->GetModule(module).structs.Push(arena, structNode);

                SymbolTable::AddModuleStruct(&symbolTable,
                    ast->GetStructDecl(structNode).name, moduleNameArena);
            }
            Match(TokenType::SEMICOLON); // Optional trailing semicolon after struct
        } else if (Match(TokenType::ENUM)) {
            // Module enum declaration
            NodeRef enumDecl = ParseEnum();
            if (enumDecl.IsValid()) {
                ast->GetModule(module).enums.Push(arena, enumDecl);

                std::string qualifiedEnumName = moduleName + "::" +
                    ast->GetEnumDecl(enumDecl).name.ToString(sourceBase());
                ReverseLookup::Register(Utils::HashStr(qualifiedEnumName.c_str()),
                                        qualifiedEnumName.c_str());

                // Register enum type with module prefix
                Symbol* qualifiedEnumSym = SymbolTable::AddModuleEnum(&symbolTable,
                    ast->GetEnumDecl(enumDecl).name, moduleNameArena);
                Symbol* enumSym = SymbolTable::LookupByHash(&symbolTable,
                    ast->GetEnumDecl(enumDecl).name.nameHash);
                if (qualifiedEnumSym && enumSym &&
                    (enumSym->kind == SymbolKind::ENUM || enumSym->kind == SymbolKind::ENUM_SYMBOL)) {
                    symbolTable.enums[enumSym->index].ownerModuleIndex = module.Index();
                    symbolTable.enums[qualifiedEnumSym->index] = symbolTable.enums[enumSym->index];
                }
            }
        } else if (Match(TokenType::CONST)) {
            // Module constant declaration (e.g., const float PI = 3.14)
            SourceLocation constLoc = getLocation(stream->GetOffset(previous));
            if (!MatchMask(TokenMasks::CORE_TYPES)) {
                Error("Expected type after 'const'");
                continue;
            }
            TokenType constType = static_cast<TokenType>(stream->GetType(previous));
            std::string typeStr(stream->GetValue(previous));
            SourceLocation typeLoc = getLocation(stream->GetOffset(previous));

            if (Match(TokenType::LEFT_BRACKET)) {
                NodeRef constDecl = ParseArrayDeclaration(TokenTypeToReturnType(constType),
                                                           StorageClass::Default, true, false);
                if (!constDecl.IsValid()) continue;
                const VariableDeclData& decl = ast->GetVariableDecl(constDecl);
                EvalStateSoA arrayEvalState;
                CompileTimeEvaluatorSoA::Init(&arrayEvalState, this, ast,
                                              &context->evalCache, ast->arena);
                const BlockData& elements = ast->GetBlock(decl.initializer);
                bool allConstant = true;
                for (u32 i = 0; i < elements.statements.count; ++i) {
                    LiteralValue value;
                    if (!CompileTimeEvaluatorSoA::CanEvaluateNode(&arrayEvalState,
                                                                   elements.statements[i]) ||
                        !CompileTimeEvaluatorSoA::EvaluateNode(&arrayEvalState,
                                                               elements.statements[i], &value)) {
                        allConstant = false;
                        break;
                    }
                }
                if (!allConstant) {
                    Error("Module constant array elements must be compile-time expressions");
                    continue;
                }
                ast->IndexPosition(constDecl, constLoc.line, constLoc.column);
                ast->GetVariableDecl(constDecl).typePosition =
                    AST::PackPosition(typeLoc.line, typeLoc.column);
                ast->GetModule(module).consts.Push(arena, constDecl);

                TypeInfo arrayType = GetTypeInfoFromToken(constType);
                arrayType.arrayDimensions = decl.arrayDimensions;
                arrayType.arrayLength = decl.arrayLength;
                arrayType.arrayStride = static_cast<u32>(arrayType.componentCount) * 4u;
                auto registerArray = [&](const ArenaString& name, NamespaceKind ns,
                                         u32 moduleIndex) {
                    Symbol* sym = SymbolTable::AddSymbol(&symbolTable, name,
                        SymbolKind::VARIABLE, ns, moduleIndex);
                    if (!sym) {
                        Error("Constant already declared in this scope");
                        return;
                    }
                    VariableData& data = symbolTable.variables[sym->index];
                    data.typeInfo = arrayType;
                    data.isConst = true;
                    data.constExpr = decl.initializer;
                    data.constDecl = constDecl;
                };
                std::string name = decl.name.ToString(sourceBase());
                if (name.empty()) name = ReverseLookup::GetString(decl.name.nameHash);
                registerArray(ArenaString::MakeHashOnly(moduleName + "::" + name),
                              NamespaceKind::GLOBAL, INVALID_INDEX);
                registerArray(decl.name, NamespaceKind::MODULE,
                              symbolTable.currentModuleIndex);
                continue;
            }

            Consume(TokenType::IDENTIFIER, "Expected constant name");
            SourceLocation nameLoc = getLocation(stream->GetOffset(previous));
            std::string constName(stream->GetValue(previous));

            Consume(TokenType::ASSIGN, "const variables must be initialized");

            NodeRef value = ParseExpression();
            if (!value.IsValid()) {
                Error("Expected initializer expression for const");
                continue;
            }

            Consume(TokenType::SEMICOLON, "Expected ';'");

            // Keep the declaration in the AST (like pass consts) so tooling can
            // locate it; uses are still folded to literals while parsing.
            NodeRef constDecl = ASTFactory::MakeVariableDecl(ast,
                ArenaString::MakeHashOnly(constName), ArenaString::MakeHashOnly(typeStr),
                value, true, constLoc.line, constLoc.column);
            ast->GetVariableDecl(constDecl).typePosition = AST::PackPosition(typeLoc.line, typeLoc.column);
            ast->GetVariableDecl(constDecl).namePosition = AST::PackPosition(nameLoc.line, nameLoc.column);
            ast->GetModule(module).consts.Push(arena, constDecl);

            // Fold the initializer now: uses are replaced by the folded value
            // while parsing, so the declaration itself is never lowered.
            EvalStateSoA evalState;
            CompileTimeEvaluatorSoA::Init(&evalState, this, ast, &context->evalCache, ast->arena);
            // LiteralValue holds at most four components, so matrices (and
            // 64-bit vectors) can't be folded yet.
            TypeInfo constTypeInfo = GetTypeInfoFromToken(constType);
            bool foldableType = false;
            switch (constTypeInfo.coreType) {
                case CoreType::FLOAT: case CoreType::INT: case CoreType::UINT: case CoreType::BOOL:
                case CoreType::FLOAT2: case CoreType::FLOAT3: case CoreType::FLOAT4:
                case CoreType::INT2: case CoreType::INT3: case CoreType::INT4:
                case CoreType::UINT2: case CoreType::UINT3: case CoreType::UINT4:
                    foldableType = true;
                    break;
                default:
                    break;
            }
            LiteralValue constValue;
            bool hasValue = false;
            if (!foldableType) {
                Error(("Module constants of type " + typeStr + " are not supported yet; "
                       "use a scalar or a float, int or uint vector").c_str());
            } else if (CompileTimeEvaluatorSoA::CanEvaluateNode(&evalState, value) &&
                CompileTimeEvaluatorSoA::EvaluateNode(&evalState, value, &constValue)) {
                // Scalar and vector CoreType names are the source spelling in upper case.
                std::string initType = CoreTypeToString(MakeTypeInfoForConstant(constValue).coreType);
                for (char& c : initType) c = static_cast<char>(tolower(c));
                if (CoerceLiteralToType(constTypeInfo, &constValue)) {
                    hasValue = true;
                } else {
                    Error(("Module constant '" + constName + "' is declared " + typeStr +
                           " but its initializer is " + initType).c_str());
                }
            } else {
                Error("Module constant initializers must be built from literals and "
                      "other constants with arithmetic, swizzles and scalar or vector "
                      "constructors, e.g. float2(0.0, -1.0) * 2.0");
            }

            if (hasValue) {
                // Register with qualified name: Module::constName for external access (GLOBAL namespace)
                std::string qualifiedName = moduleName + "::" + constName;
                ArenaString qualifiedNameArena = ArenaString::MakeHashOnly(qualifiedName);
                Symbol* sym = SymbolTable::AddSymbol(&symbolTable, qualifiedNameArena, SymbolKind::EVAL_CONSTANT,
                                                      NamespaceKind::GLOBAL, INVALID_INDEX);
                if (sym) {
                    symbolTable.evalConstants[sym->index] = constValue;
                }
                
                // Also register with local name for module-internal access (MODULE namespace)
                ArenaString localNameArena = ArenaString::MakeHashOnly(constName);
                Symbol* localSym = SymbolTable::AddSymbol(&symbolTable, localNameArena, SymbolKind::EVAL_CONSTANT,
                                                          NamespaceKind::MODULE, symbolTable.currentModuleIndex);
                if (localSym) {
                    symbolTable.evalConstants[localSym->index] = constValue;
                }
            }
        } else {
            ErrorAtCurrent("Expected import, function, or struct declaration in module");
            Advance();
        }
    }
    // A submodule body runs with currentSourceName set to the submodule file,
    // so merged members keep their own file instead of the parent's.
    RecordMemberSources(module);
    ValidateResourceTypes(module, false, firstResource);
}

NodeRef Parser::ParseModule() {
    TokenRef declToken = previous;  // The MODULE keyword; a doc block precedes it
    SourceLocation loc = getLocation(stream->GetOffset(previous));
    u32 line = loc.line;
    u32 col = loc.column;

    // Note: MODULE token already consumed by caller
    if (!Consume(TokenType::IDENTIFIER, "Expected module name")) {
        SkipBracedDeclaration(true);
        return NodeRef::Null();
    }

    std::string moduleName(stream->GetValue(previous));
    ArenaString moduleNameArena = ArenaString::MakeHashOnly(moduleName);
    SourceLocation nameLoc = getLocation(stream->GetOffset(previous));

    if (!parsingEmbeddedModule && IsEmbeddedModuleName(moduleName)) {
        char msg[512];
        snprintf(msg, sizeof(msg),
                 "Module name '%s' is reserved by the embedded standard library. "
                 "Rename this module to a non-standard-library name, for example 'My%s', and update imports to use the new name. "
                 "Use 'import %s' when you want the embedded standard-library module.",
                 moduleName.c_str(), moduleName.c_str(), moduleName.c_str());
        ErrorAtPrevious(msg);
        SkipBracedDeclaration(true);
        return NodeRef::Null();
    }

    // Register module name in reverse lookup for qualified type name resolution
    ReverseLookup::Register(moduleNameArena.nameHash, moduleName.c_str());

    // Create module in symbol table. AddModule returns INVALID_INDEX on
    // duplicate declarations; in that case we stay out of module scope so
    // subsequent struct/enum/function parsing doesn't OOB-read modules[].
    u32 moduleIndex = SymbolTable::AddModule(&symbolTable, moduleNameArena);
    if (moduleIndex == INVALID_INDEX) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Duplicate module declaration for '%s'",
                 moduleName.c_str());
        ErrorAtPrevious(msg);
        SkipBracedDeclaration(true);
        return NodeRef::Null();
    } else {
        symbolTable.currentModuleIndex = moduleIndex;
        symbolTable.inModuleScope = true;
    }

    typeCache.Clear();

    // Create module AST node
    NodeRef module = ASTFactory::MakeModule(ast, moduleName, line, col);
    AttachDocComment(module, declToken);
    ast->SetNamePosition(module, nameLoc.line, nameLoc.column);
    RecordDeclarationSource(module);
    NodeRef previousModule = currentModule;
    NodeRef previousPipeline = currentPipeline;
    currentModule = module;
    currentPipeline = NodeRef::Null();

    Consume(TokenType::LEFT_BRACE, "Expected '{'");
    ParseModuleBody(module, moduleNameArena, moduleName);

    if (Consume(TokenType::RIGHT_BRACE, "Expected '}'")) {
        MarkNodeEndAtPreviousToken(module);
    }

    symbolTable.inModuleScope = false;
    symbolTable.currentModuleIndex = INVALID_INDEX;
    typeCache.Clear();
    currentModule = previousModule;
    currentPipeline = previousPipeline;

    RegisterSubmodulesForParent(moduleName);

    return module;
}

NodeRef Parser::ParseSubmodule() {
    // Note: SUBMODULE token already consumed by caller.
    TokenRef submoduleToken = current;
    if (!Consume(TokenType::IDENTIFIER, "Expected submodule name")) {
        SkipBracedDeclaration(true);
        return NodeRef::Null();
    }
    ArenaString submoduleName = ArenaString::Make(sourceBase(),
        stream->GetOffset(previous), stream->GetLength(previous));

    if (!Consume(TokenType::EXTENDS, "Expected 'extends' after submodule name")) {
        SkipBracedDeclaration(true);
        return NodeRef::Null();
    }

    TokenRef parentToken = current;
    if (!Consume(TokenType::IDENTIFIER, "Expected parent module name after 'extends'")) {
        SkipBracedDeclaration(true);
        return NodeRef::Null();
    }
    ArenaString parentName = ArenaString::Make(sourceBase(),
        stream->GetOffset(previous), stream->GetLength(previous));

    if (submoduleParentFilterHash != 0 &&
        parentName.nameHash != submoduleParentFilterHash) {
        SkipBracedDeclaration(true);
        return NodeRef::Null();
    }

    if (SymbolTable::FindModuleByHash(&symbolTable, submoduleName.nameHash) != INVALID_INDEX) {
        char msg[256];
        std::string submoduleNameString = submoduleName.ToString(sourceBase());
        snprintf(msg, sizeof(msg),
                 "Submodule name '%s' conflicts with an existing module",
                 submoduleNameString.c_str());
        ErrorAt(submoduleToken, msg);
        SkipBracedDeclaration(true);
        return NodeRef::Null();
    }

    for (u32 i = 0; i < submoduleDecls.count; i++) {
        if (submoduleDecls[i].name.nameHash == submoduleName.nameHash) {
            char msg[256];
            std::string submoduleNameString = submoduleName.ToString(sourceBase());
            snprintf(msg, sizeof(msg),
                     "Duplicate submodule declaration for '%s'",
                     submoduleNameString.c_str());
            ErrorAt(submoduleToken, msg);
            SkipBracedDeclaration(true);
            return NodeRef::Null();
        }
    }

    std::string parentNameString = parentName.ToString(sourceBase());
    std::string submoduleNameString = submoduleName.ToString(sourceBase());
    if (!TryRegisterModule(parentNameString)) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Unknown parent module '%s' for submodule '%s'",
                 parentNameString.c_str(), submoduleNameString.c_str());
        ErrorAt(parentToken, msg);
        SkipBracedDeclaration(true);
        return NodeRef::Null();
    }

    u32 parentIndex = SymbolTable::FindModuleByHash(&symbolTable,
        parentName.nameHash);
    NodeRef parentModule = FindModuleNodeByIndex(parentIndex);
    if (parentIndex == INVALID_INDEX || parentModule.IsNull()) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Unknown parent module '%s' for submodule '%s'",
                 parentNameString.c_str(), submoduleNameString.c_str());
        ErrorAt(parentToken, msg);
        SkipBracedDeclaration(true);
        return NodeRef::Null();
    }

    ArenaString parentArena = symbolTable.modules[parentIndex].name;
    std::string resolvedParentName = parentArena.ToString(sourceBase());

    if (!currentSourceName.empty() &&
        currentSourceName.find("://") == std::string::npos) {
        std::string normalizedCurrent = NormalizeModuleFilePath(currentSourceName);
        if (!normalizedCurrent.empty() &&
            parsedSubmoduleFiles.find(normalizedCurrent) != parsedSubmoduleFiles.end()) {
            SkipBracedDeclaration(true);
            return parentModule;
        }
    }

    SubmoduleDeclRecord record{};
    record.name = submoduleName;
    record.parent = parentName;
    submoduleDecls.Push(arena, record);

    bool savedInModuleScope = symbolTable.inModuleScope;
    u32 savedCurrentModuleIdx = symbolTable.currentModuleIndex;
    NodeRef previousModule = currentModule;
    NodeRef previousPipeline = currentPipeline;

    symbolTable.inModuleScope = true;
    symbolTable.currentModuleIndex = parentIndex;
    typeCache.Clear();
    currentModule = parentModule;
    currentPipeline = NodeRef::Null();

    Consume(TokenType::LEFT_BRACE, "Expected '{'");
    ParseModuleBody(parentModule, parentArena, resolvedParentName);
    Consume(TokenType::RIGHT_BRACE, "Expected '}'");

    symbolTable.inModuleScope = savedInModuleScope;
    symbolTable.currentModuleIndex = savedCurrentModuleIdx;
    typeCache.Clear();
    currentModule = previousModule;
    currentPipeline = previousPipeline;

    return parentModule;
}

//==============================================================================
// Constraint and generics parsing
//==============================================================================

NodeRef Parser::ParseConstraint() {
    Consume(TokenType::CONSTRAINT, "Expected 'constraint'");
    Consume(TokenType::IDENTIFIER, "Expected constraint name");

    // Extract name from token
    ArenaString name = ArenaString::Make(sourceBase(), stream->GetOffset(previous), stream->GetLength(previous));

    SourceLocation loc = getLocation(stream->GetOffset(previous));

    Consume(TokenType::ASSIGN, "Expected '=' after constraint name");

    TypeMask allowedTypes = ParseConstraintTypeExpression();
    if (allowedTypes == 0) {
        return NodeRef::Null();
    }

    // Try to add to symbol table
    ArenaString conflictingModule;
    SymbolTable::AddConstraintResult result =
        SymbolTable::AddConstraint(&symbolTable, name, allowedTypes, &conflictingModule);

    switch (result) {
        case SymbolTable::AddConstraintResult::SUCCESS:
            break;

        case SymbolTable::AddConstraintResult::DUPLICATE_IN_MODULE:
            Error("Constraint '" + name.ToString(sourceBase()) + "' is already defined in this module");
            return NodeRef::Null();

        case SymbolTable::AddConstraintResult::DUPLICATE_FROM_IMPORT:
            Error("Constraint '" + name.ToString(sourceBase()) + "' conflicts with imported constraint from module '" +
                  conflictingModule.ToString(sourceBase()) + "'");
            return NodeRef::Null();

        case SymbolTable::AddConstraintResult::DUPLICATE_IN_SCOPE:
            Error("Constraint '" + name.ToString(sourceBase()) + "' is already defined in the current scope");
            return NodeRef::Null();
    }

    Consume(TokenType::SEMICOLON, "Expected ';' after constraint definition");

    return ASTFactory::MakeConstraint(ast, name, allowedTypes, loc.line, loc.column);
}

TypeMask Parser::ParseConstraintTypeExpression() {
    TypeMask result = ParseConstraintType();

    if (result == 0) {
        Error("Constraint must include at least one type. "
              "Example: 'constraint MyConstraint = float2 | float3;'");
        return 0;
    }

    while (Match(TokenType::BITWISE_OR)) {
        TypeMask nextType = ParseConstraintType();
        if (nextType == 0) {
            Error("Expected type after '|' in constraint expression");
            break;
        }
        result |= nextType;
    }

    return result;
}

TypeMask Parser::ParseConstraintType() {
    // Check if it's a core type token
    if (MatchMask(TokenMasks::CORE_TYPES)) {
        TokenType typeToken = PreviousTokenType();
        TypeInfo typeInfo = GetTypeInfoFromToken(typeToken);
        return mask(typeInfo.coreType);
    }

    // Check if it's a constraint reference (identifier)
    if (Match(TokenType::IDENTIFIER)) {
        ArenaString constraintName = ArenaString::Make(sourceBase(), stream->GetOffset(previous), stream->GetLength(previous));

        // Look up the constraint and get its mask
        TypeMask constraintMask = SymbolTable::LookupConstraint(&symbolTable, constraintName);

        if (constraintMask == 0) {
            ErrorAtPrevious(std::string("Unknown constraint: ") + std::string(constraintName.view(sourceBase())));
            return 0;
        }

        return constraintMask;
    }

    ErrorAtPrevious("Expected type or constraint reference");
    return 0;
}

NodeRef Parser::ParseWhereClause() {
    /*
      scale :: (T v, float s) -> T where T is FloatVectors {
        return v * s;
    }
    */

    Consume(TokenType::WHERE, "Expected 'where' keyword");
    Consume(TokenType::T, "Expected type T in where clause");
    Consume(TokenType::IS, "Expected 'is' keyword");
    Consume(TokenType::IDENTIFIER, "Expected type parameter constraint");
    std::string_view typeParamConstraint = stream->GetValue(previous);
    (void)typeParamConstraint; // Reserved for future use
    Consume(TokenType::LEFT_BRACE, "Expected '{' after type parameter constraint");
    // Not implemented yet - generics with where clauses are future work
    return NodeRef::Null();
}

NodeRef Parser::ParseGenericParams() {
    // Generic parameters parsing: <T, U>
    // Not yet implemented - reserved for future generics support
    Error("Generic parameters are not yet supported");
    return NodeRef::Null();
}

NodeRef Parser::ParseGenericFunction() {
    // Generic function parsing: func<T> :: (T arg) -> T { ... }
    // Not yet implemented - reserved for future generics support
    Error("Generic functions are not yet supported");
    return NodeRef::Null();
}

//==============================================================================
// Type resolution helpers
//==============================================================================

TypeInfo Parser::GetTypeInfoFromSymbol(Symbol* sym) {
    if (!sym) {
        return TYPE_INFO(CoreType::INVALID, 0, false);
    }

    switch (sym->kind) {
        case SymbolKind::CUSTOM_TYPE: {
            const StructData& structData = symbolTable.structs[sym->index];
            return TypeInfo{
                CoreType::CUSTOM,
                static_cast<u8>(structData.fields.count),
                structData.isIndexable,
                0, // _padding
                structData.name.nameHash, // customTypeHash
                0, // arrayLength
                0  // arrayStride
            };
        }

        case SymbolKind::VARIABLE: {
            const VariableData& varData = symbolTable.variables[sym->index];
            return varData.typeInfo;
        }

        case SymbolKind::ATTRIBUTE: {
            const AttributeData& attrData = symbolTable.attributes[sym->index];
            return attrData.typeInfo;
        }

        case SymbolKind::RESOURCE: {
            return MakeTypeInfoForResource(&symbolTable, symbolTable.resources[sym->index]);
        }

        case SymbolKind::EVAL_CONSTANT:
            return MakeTypeInfoForConstant(symbolTable.evalConstants[sym->index]);

        case SymbolKind::FUNCTION: {
            const FunctionData& funcData = symbolTable.functions[sym->index];
            return TYPE_INFO(funcData.returnType, 1, false);
        }

        default:
            return TYPE_INFO(CoreType::INVALID, 0, false);
    }
}

TypeInfo Parser::ResolveType(const std::string& typeName) {
    // Fast path 1: If we just parsed a type token, use direct lookup
    if (stream->GetType(previous) >= TokenType::FLOAT && static_cast<u8>(stream->GetType(previous)) <= static_cast<u8>(TokenType::VOID)) {
        TypeInfo info = GetTypeInfoFromToken(static_cast<TokenType>(stream->GetType(previous)));
        if (info.coreType != CoreType::INVALID) {
            return info;  // O(1), no hashing, no caching needed
        }
    }

    // Fast path 2: Hash once and check cache
    u32 typeHash = Utils::HashStr(typeName.c_str());

    if (TypeInfo* cached = typeCache.Find(typeHash)) {
        return *cached;  // Cache hit
    }

    std::string canonicalTypeName = CanonicalizeTypeName(typeName);
    if (canonicalTypeName != typeName) {
        TypeInfo resolved = ResolveType(canonicalTypeName);
        typeCache.Insert(typeHash, resolved);
        return resolved;
    }

    u32 resolvedAliasHash = SymbolTable::ResolveTypeAliasHash(&symbolTable, typeHash);
    if (resolvedAliasHash != typeHash) {
        std::string resolvedName = ReverseLookup::GetString(resolvedAliasHash);
        TypeInfo resolved = ResolveType(resolvedName);
        typeCache.Insert(typeHash, resolved);
        return resolved;
    }

    // Fast path 3: Check pre-computed core type hashes. GENERIC_T/U/V are
    // the short names `T`, `U`, `V` — but a user may have defined a
    // struct or enum with exactly that name (real-world shader code uses
    // `V` for a vertex struct, etc.). A user-defined symbol takes
    // precedence over the generic placeholder, which is only meaningful
    // inside generic-function / constraint contexts.
    for (u32 i = 0; i < TypeHashes::HASH_TABLE_SIZE; i++) {
        if (TypeHashes::HASH_TABLE[i].hash == typeHash) {
            const TypeInfo& info = TypeHashes::HASH_TABLE[i].info;
            if (info.coreType == CoreType::GENERIC_T ||
                info.coreType == CoreType::GENERIC_U ||
                info.coreType == CoreType::GENERIC_V) {
                Symbol* userSym = SymbolTable::LookupByHash(&symbolTable, typeHash);
                const bool isUserType = userSym &&
                    (userSym->kind == SymbolKind::CUSTOM_TYPE ||
                     userSym->kind == SymbolKind::ENUM ||
                     userSym->kind == SymbolKind::ENUM_SYMBOL);
                if (!isUserType && symbolTable.inModuleScope &&
                    symbolTable.currentModuleIndex != INVALID_INDEX) {
                    const ModuleData& module = symbolTable.modules[symbolTable.currentModuleIndex];
                    std::string qualifiedName = module.name.ToString() + "::" + typeName;
                    userSym = SymbolTable::LookupByHash(&symbolTable,
                        Utils::HashStr(qualifiedName.c_str()));
                }
                if (userSym && (userSym->kind == SymbolKind::CUSTOM_TYPE ||
                                userSym->kind == SymbolKind::ENUM ||
                                userSym->kind == SymbolKind::ENUM_SYMBOL)) {
                    break; // fall through to the custom-type path below
                }
            }
            typeCache.Insert(typeHash, info);
            return info;
        }
    }

    // Slow path: Custom types
    TypeInfo result;

    // Check for :: to determine if module-qualified
    const char* colonColon = strstr(typeName.c_str(), "::");

    if (!colonColon) {
        // Module declarations are registered by their complete qualified
        // spelling. Hashing the pieces separately does not produce that hash.
        if (symbolTable.inModuleScope && symbolTable.currentModuleIndex != INVALID_INDEX) {
            const ModuleData& module = symbolTable.modules[symbolTable.currentModuleIndex];
            std::string qualifiedName = module.name.ToString() + "::" + typeName;
            TypeInfo qualified = ResolveType(qualifiedName);
            if (qualified.coreType != CoreType::INVALID) {
                typeCache.Insert(typeHash, qualified);
                return qualified;
            }
        }

        // Simple custom type lookup
        Symbol* sym = SymbolTable::LookupByHash(&symbolTable, typeHash);
        if (sym && sym->kind == SymbolKind::CUSTOM_TYPE) {
            result = GetTypeInfoFromSymbol(sym);
            typeCache.Insert(typeHash, result);
            return result;
        }
        if (sym && (sym->kind == SymbolKind::ENUM || sym->kind == SymbolKind::ENUM_SYMBOL)) {
            EnumData& enumData = symbolTable.enums[sym->index];
            if (enumData.flags & EnumData::IS_SUM_TYPE) {
                result = TypeInfo{CoreType::CUSTOM, 1, 0, 0, enumData.name.nameHash, 0, 0};
            } else {
                CoreType baseType = enumData.underlyingType;
                if (baseType == CoreType::INVALID) baseType = CoreType::INT;
                result = TYPE_INFO(baseType, 1, false);
            }
            typeCache.Insert(typeHash, result);
            return result;
        }
    } else {
        // Module-qualified type: Module::Type
        std::string moduleName(typeName.c_str(), colonColon - typeName.c_str());
        std::string localTypeName(colonColon + 2);
        ArenaString moduleArena = ArenaString::MakeHashOnly(moduleName);
        ArenaString localTypeArena = ArenaString::MakeHashOnly(localTypeName);
        u32 resolvedModuleHash = SymbolTable::ResolveModuleNameHash(&symbolTable, moduleArena.nameHash);

        std::string internalName = "m" + std::to_string(resolvedModuleHash) +
                                   "::s" + std::to_string(localTypeArena.nameHash);
        Symbol* sym = SymbolTable::LookupByHash(&symbolTable,
            Utils::HashStr(internalName.c_str()));
        if (!sym) {
            internalName = "m" + std::to_string(resolvedModuleHash) +
                           "::e" + std::to_string(localTypeArena.nameHash);
            sym = SymbolTable::LookupByHash(&symbolTable,
                Utils::HashStr(internalName.c_str()));
        }
        if (sym && sym->kind == SymbolKind::CUSTOM_TYPE) {
            result = GetTypeInfoFromSymbol(sym);
            result.customTypeHash = localTypeArena.nameHash;
            typeCache.Insert(typeHash, result);
            return result;
        }
        if (sym && (sym->kind == SymbolKind::ENUM || sym->kind == SymbolKind::ENUM_SYMBOL)) {
            EnumData& enumData = symbolTable.enums[sym->index];
            if (enumData.flags & EnumData::IS_SUM_TYPE) {
                result = TypeInfo{CoreType::CUSTOM, 1, 0, 0, enumData.name.nameHash, 0, 0};
            } else {
                CoreType baseType = enumData.underlyingType;
                if (baseType == CoreType::INVALID) baseType = CoreType::INT;
                result = TYPE_INFO(baseType, 1, false);
            }
            typeCache.Insert(typeHash, result);
            return result;
        }

        // First check symbol table for imported types
        sym = SymbolTable::LookupByHash(&symbolTable, typeHash);
        if (sym && sym->kind == SymbolKind::CUSTOM_TYPE) {
            result = GetTypeInfoFromSymbol(sym);
            typeCache.Insert(typeHash, result);
            return result;
        }
        if (sym && (sym->kind == SymbolKind::ENUM || sym->kind == SymbolKind::ENUM_SYMBOL)) {
            EnumData& enumData = symbolTable.enums[sym->index];
            if (enumData.flags & EnumData::IS_SUM_TYPE) {
                result = TypeInfo{CoreType::CUSTOM, 1, 0, 0, enumData.name.nameHash, 0, 0};
            } else {
                CoreType baseType = enumData.underlyingType;
                if (baseType == CoreType::INVALID) baseType = CoreType::INT;
                result = TYPE_INFO(baseType, 1, false);
            }
            typeCache.Insert(typeHash, result);
            return result;
        }
    }

    // Type not found
    return TYPE_INFO(CoreType::INVALID, 0, false);
}

} // namespace BWSL
