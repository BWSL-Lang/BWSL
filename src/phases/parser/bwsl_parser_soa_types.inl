// Part of bwsl_parser_soa.cpp. Include from that file only.
// Arrays, enum/sumtype constructs, pattern matching, and structs.
#pragma once
#include "bwsl_parser_soa.cpp"

//==============================================================================
// Array declaration and construction
//==============================================================================

namespace BWSL {

bool Parser::ParseArraySizeValue(u32* outSize) {
    if (Match(TokenType::NUMBER)) {
        std::string_view sizeStr = PreviousValue();
        u32 size = 0;
        if (!TryParseU32(sizeStr, &size)) {
            Error("Array size must be an integer literal within the 32-bit range");
            return false;
        }
        if (size == 0 || size > MAX_ARRAY_SIZE) {
            Error("Invalid array size. Max 256k elements");
            return false;
        }
        *outSize = static_cast<u32>(size);
        return true;
    }

    if (Match(TokenType::IDENTIFIER)) {
        // Compile-time constant name (e.g. MAX_LIGHTS), optionally
        // module-qualified (e.g. Config::MAX_LIGHTS)
        std::string constName(stream->GetValue(previous));
        if (Match(TokenType::DOUBLE_COLON)) {
            if (!Consume(TokenType::IDENTIFIER,
                         "Expected constant name after '::'")) {
                return false;
            }
            std::string localName(stream->GetValue(previous));
            constName = CanonicalizeModuleQualifiedName(constName, localName);
        }

        bool found = false;
        int value = 0;
        ArenaString constArena = ArenaString::MakeHashOnly(constName);
        Symbol* sym = SymbolTable::LookupAny(&symbolTable, constArena);
        if (sym) {
            if (sym->kind == SymbolKind::VARIABLE) {
                const VariableData& varData = symbolTable.variables[sym->index];
                if (varData.hasEvalValue &&
                    varData.evalValue.type == LiteralValue::INT) {
                    value = varData.evalValue.intValue;
                    found = true;
                }
            } else if (sym->kind == SymbolKind::EVAL_CONSTANT) {
                const LiteralValue& constVal =
                    symbolTable.evalConstants[sym->index];
                if (constVal.type == LiteralValue::INT) {
                    value = constVal.intValue;
                    found = true;
                }
            }
        }

        // Unqualified name inside a module: try the module's own constants
        if (!found && symbolTable.inModuleScope &&
            symbolTable.currentModuleIndex != INVALID_INDEX) {
            const ModuleData& mod =
                symbolTable.modules[symbolTable.currentModuleIndex];
            std::string qualifiedName =
                mod.name.ToString(sourceBase()) + "::" + constName;
            ArenaString qualifiedArena = ArenaString::MakeHashOnly(qualifiedName);
            sym = SymbolTable::LookupAny(&symbolTable, qualifiedArena);
            if (sym && sym->kind == SymbolKind::EVAL_CONSTANT) {
                const LiteralValue& constVal =
                    symbolTable.evalConstants[sym->index];
                if (constVal.type == LiteralValue::INT) {
                    value = constVal.intValue;
                    found = true;
                }
            }
        }

        if (!found) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Unknown constant '%s' for array size",
                     constName.c_str());
            Error(msg);
            return false;
        }
        if (value <= 0 || static_cast<u32>(value) > MAX_ARRAY_SIZE) {
            Error("Invalid array size. Max 256k elements");
            return false;
        }
        *outSize = static_cast<u32>(value);
        return true;
    }

    Error("Expected array size");
    return false;
}

NodeRef Parser::ParseArrayDeclaration(CoreType elementType, StorageClass storageClass,
                                      bool isConst, bool registerSymbol) {
    TypeInfo info{};
    info.coreType = elementType;
    info.componentCount = CoreTypeComponentCount(elementType);
    const auto typeName = ArenaString::MakeHashOnly(
        ReverseLookup::GetString(SymbolTable::GetCoreTypeNameHash(elementType)));
    return ParseArrayDeclaration(info, typeName, storageClass, isConst, registerSymbol);
}

// Keep the written type name. A plain enum may lower to an integer, but a
// subscript must still identify its enum for method calls and overloads.
NodeRef Parser::ParseLocalArray(const std::string& typeName, TypeInfo element,
                                StorageClass storageClass, bool isConst,
                                SourceLocation typeLoc, u32 line, u32 col) {
    if (typeName.ends_with('^')) {
        ErrorAtPrevious("Arrays of pointers are not supported");
        Synchronize();
        return NodeRef::Null();
    }
    NodeRef array = ParseArrayDeclaration(element, ArenaString::MakeHashOnly(typeName),
                                          storageClass, isConst, true);
    if (array.IsValid()) {
        ast->IndexPosition(array, line, col);
        ast->GetVariableDecl(array).typePosition = AST::PackPosition(typeLoc.line, typeLoc.column);
    }
    return array;
}

NodeRef Parser::ParseArrayDeclaration(TypeInfo arrayInfo, ArenaString typeName,
                                      StorageClass storageClass, bool isConst, bool registerSymbol) {
    SourceLocation loc = getLocation(stream->GetOffset(previous));
    u32 line = loc.line;
    u32 col = loc.column;

    // The opening bracket has already been consumed.
    std::vector<u32> arrayDims;
    do {
        if (arrayDims.size() == UINT8_MAX) {
            ErrorAtPrevious("Array declarations support at most 255 dimensions");
            Synchronize();
            return NodeRef::Null();
        }
        u32 size = 0;
        if (!ParseArraySizeValue(&size)) return NodeRef::Null();
        Consume(TokenType::RIGHT_BRACKET, "Expected ']' after array size");
        arrayDims.push_back(size);
    } while (Match(TokenType::LEFT_BRACKET));
    ConsumeDeclarationName("variable", "Expected array variable name");

    SourceLocation nameLoc = getLocation(stream->GetOffset(previous));
    std::string varName(stream->GetValue(previous));

    // Compute array type info for symbol table
    u64 totalSize = 1;
    for (u32 dim : arrayDims) {
        if (dim == 0 || totalSize > (MAX_ARRAY_SIZE / dim)) {
            Error("Invalid array size. Max 256k elements");
            return NodeRef::Null();
        }
        totalSize *= dim;
    }

    arrayInfo.arrayDimensions = static_cast<u8>(arrayDims.size());
    arrayInfo.arrayLength = static_cast<u32>(totalSize);
    arrayInfo.arrayStride = arrayInfo.coreType == CoreType::CUSTOM
        ? 0 : static_cast<u32>(arrayInfo.componentCount) * 4u;

    // Check for initializer
    NodeRef initializer = NodeRef::Null();
    if (Match(TokenType::ASSIGN)) {
        // Check for brace-enclosed array initializer: { expr, expr, ... }
        if (Check(TokenType::LEFT_BRACE)) {
            initializer = ParseArrayInitializer();
        } else {
            initializer = ParseExpression();
        }
    }

    if (storageClass == StorageClass::Shared && initializer.IsValid()) {
        Error("Shared arrays cannot have initializers");
        return NodeRef::Null();
    }
    if (isConst && !initializer.IsValid()) {
        Error("const arrays must be initialized");
        return NodeRef::Null();
    }
    if (isConst && initializer.Type() != ASTNodeType::BLOCK) {
        Error("const arrays require a brace initializer");
        return NodeRef::Null();
    }
    if (isConst && initializer.Type() == ASTNodeType::BLOCK &&
        ast->GetBlock(initializer).statements.count != totalSize) {
        Error("const array initializer must provide exactly one value per element");
        return NodeRef::Null();
    }

    Consume(TokenType::SEMICOLON, "Expected ';' after array declaration");

    NodeRef varDecl = ASTFactory::MakeVariableDecl(ast,
        ArenaString::MakeHashOnly(varName),
        typeName, initializer, isConst, line, col, storageClass, arrayInfo.arrayDimensions,
        arrayInfo.arrayLength, typeName.nameHash);
    RecordDeclarationSource(varDecl);
    ast->GetVariableDecl(varDecl).namePosition = AST::PackPosition(nameLoc.line, nameLoc.column);
    for (u32 dim : arrayDims) ast->GetVariableDecl(varDecl).arraySizes.Push(arena, dim);

    // Add to symbol table
    Symbol* sym = registerSymbol ? SymbolTable::AddSymbol(&symbolTable,
        ArenaString::MakeHashOnly(varName), SymbolKind::VARIABLE) : nullptr;

    if (registerSymbol && !sym) {
        Error("Variable already declared in this scope");
        return NodeRef::Null();
    }
    if (sym) {
        VariableData& varData = symbolTable.variables[sym->index];
        varData.typeInfo = arrayInfo;
        varData.storageClass = storageClass;
        varData.isConst = isConst;
        varData.constExpr = initializer;
        varData.constDecl = varDecl;
    }

    return varDecl;
}

NodeRef Parser::ParseArrayInitializer() {
    // Handle brace-enclosed array initializer: { expr, expr, ... }
    SourceLocation loc = getLocation(stream->GetOffset(current));
    u32 line = loc.line;
    u32 col = loc.column;

    Consume(TokenType::LEFT_BRACE, "Expected '{' for array initializer");

    NodeRef arrayNode = ASTFactory::MakeBlock(ast, line, col);

    // Parse elements
    if (!Check(TokenType::RIGHT_BRACE)) {
        do {
            if (Check(TokenType::RIGHT_BRACE)) {
                break;  // Handle trailing comma
            }

            NodeRef element = ParseExpression();
            if (!element.IsValid()) {
                Error("Expected element expression in array initializer");
                return NodeRef::Null();
            }

            ast->GetBlock(arrayNode).statements.Push(arena, element);
        } while (Match(TokenType::COMMA) &&
                 !Check(TokenType::RIGHT_BRACE));
    }

    Consume(TokenType::RIGHT_BRACE, "Expected '}' after array initializer");

    return arrayNode;
}

NodeRef Parser::ParseInlineArrayConstruction() {
    // Handle: float[4][1.0, 0.5, 0.25, 0.0]
    // Or partially: float[4][1.0, 0.5] -> rest default to 0
    SourceLocation loc = getLocation(stream->GetOffset(previous));
    u32 line = loc.line;
    u32 col = loc.column;

    if (!MatchMask(TokenMasks::CORE_TYPES)) {
        Error("Expected type before array brackets");
        return NodeRef::Null();
    }

    CoreType elementType = TokenTypeToReturnType(static_cast<TokenType>(stream->GetType(previous)));
    (void)elementType;

    Consume(TokenType::LEFT_BRACKET, "Expected '[' for array");

    u32 parsedSize = 0;
    if (!ParseArraySizeValue(&parsedSize)) {
        return NodeRef::Null();
    }
    int size = static_cast<int>(parsedSize);

    Consume(TokenType::RIGHT_BRACKET, "Expected ']' after array size");
    Consume(TokenType::LEFT_BRACKET, "Expected '[' for inline array construction");

    NodeRef arrayNode = ASTFactory::MakeBlock(ast, line, col);

    // Parse elements (can be fewer than size, in which case they get zero initialized)
    u32 elementCount = 0;
    if (!Check(TokenType::RIGHT_BRACKET)) {
        do {
            NodeRef element = ParseExpression();
            if (!element.IsValid()) {
                Error("Expected element expression in array initializer");
                return NodeRef::Null();
            }

            ast->GetBlock(arrayNode).statements.Push(arena, element);
            elementCount++;

            if (elementCount > static_cast<u32>(size)) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                        "Too many elements in array initializer (expected %d, got %d)",
                        size, elementCount);
                Error(msg);
                return NodeRef::Null();
            }
        } while (Match(TokenType::COMMA) &&
                 !Check(TokenType::RIGHT_BRACKET));
    }

    Consume(TokenType::RIGHT_BRACKET, "Expected ']' after inline array construction");

    // Note: elementCount < size is OK - rest will be zero-initialized
    return arrayNode;
}

//==============================================================================
// Type inference
//==============================================================================

TypeInfo Parser::GetExpressionType(NodeRef expr) {
    if (expr.IsNull()) {
        return TypeInfo{CoreType::INVALID, 0, 0, 0, 0, 0, 0};
    }

    switch (expr.Type()) {
        case ASTNodeType::MEMBER_ACCESS: {
            const MemberAccessData& memberData = ast->GetMemberAccess(expr);
            if (memberData.isModuleQualified && memberData.qualifiedNameHash != 0 &&
                memberData.object.Type() == ASTNodeType::IDENTIFIER &&
                ResolveModuleIndexByWrittenName(
                    ast->GetIdentifier(memberData.object).name) != INVALID_INDEX) {
                Symbol* sym = SymbolTable::LookupByHash(&symbolTable,
                                                         memberData.qualifiedNameHash);
                if (sym && sym->kind == SymbolKind::VARIABLE)
                    return symbolTable.variables[sym->index].typeInfo;
            }
            if (memberData.object.Type() == ASTNodeType::IDENTIFIER) {
                const IdentifierData& objIdent = ast->GetIdentifier(memberData.object);
                switch (objIdent.identifierKind) {
                    case SpecialIdentifier::ATTRIBUTES: {
                        Symbol* sym = SymbolTable::LookupAny(&symbolTable, memberData.member);
                        if (sym && sym->kind == SymbolKind::ATTRIBUTE) {
                            AttributeData& data = symbolTable.attributes[sym->index];
                            return data.typeInfo;
                        }
                        break;
                    }

                    case SpecialIdentifier::RESOURCES: {
                        Symbol* sym = SymbolTable::LookupAny(&symbolTable, memberData.member);
                        if (sym && sym->kind == SymbolKind::RESOURCE) {
                            return MakeTypeInfoForResource(&symbolTable, symbolTable.resources[sym->index]);
                        }
                        break;
                    }

                    case SpecialIdentifier::VARIANTS: {
                        TypeInfo variantType;
                        if (LookupVariantType(currentPipeline, memberData.member.nameHash, &variantType)) {
                            return variantType;
                        }
                        break;
                    }

                    case SpecialIdentifier::NONE:
                    default: {
                        // Regular member access on user types
                        TypeInfo objType = GetExpressionType(memberData.object);
                        if (objType.coreType == CoreType::CUSTOM) {
                            StructData* structData = g_customTypes.LookupType(objType.customTypeHash);
                            if (structData) {
                                u32 memberHash = memberData.member.nameHash;
                                for (u32 i = 0; i < structData->fields.count; i++) {
                                    if (structData->fields[i].name.nameHash == memberHash) {
                                        return structData->fields[i].type;
                                    }
                                }
                            }
                        }
                        break;
                    }
                }
            }
            TypeInfo objType = GetExpressionType(memberData.object);
            if (objType.coreType == CoreType::CUSTOM) {
                // Fields read straight off a call, e.g. frexp(x).mantissa.
                const StdLib::BuiltinStructType* builtin =
                    StdLib::FindBuiltinStructType(objType.customTypeHash);
                for (u32 i = 0; builtin && i < builtin->fieldCount; i++) {
                    if (memberData.member.nameHash == Utils::HashStr(builtin->fields[i].name)) {
                        return TypeInfo{builtin->fields[i].type, 1, 0, 0, 0, 0, 0};
                    }
                }
            }
            break;
        }

        case ASTNodeType::IDENTIFIER: {
            const IdentifierData& ident = ast->GetIdentifier(expr);
            u32 boundHash = ast->identifierConstBindingHashes[expr.Index()];
            if (boundHash != 0) {
                Symbol* bound = SymbolTable::LookupByHash(&symbolTable, boundHash);
                if (bound && bound->kind == SymbolKind::VARIABLE)
                    return symbolTable.variables[bound->index].typeInfo;
            }
            TypeInfo activeVariantType;
            if (allowBareVariantLookup &&
                LookupActiveVariantBinding(ident.name.nameHash, nullptr, &activeVariantType)) {
                return activeVariantType;
            }
            Symbol* sym = SymbolTable::LookupAny(&symbolTable, ident.name);
            if (sym) {
                switch (sym->kind) {
                    case SymbolKind::VARIABLE:
                        return symbolTable.variables[sym->index].typeInfo;

                    case SymbolKind::RESOURCE:
                        return MakeTypeInfoForResource(&symbolTable, symbolTable.resources[sym->index]);

                    case SymbolKind::EVAL_CONSTANT:
                        return MakeTypeInfoForConstant(symbolTable.evalConstants[sym->index]);

                    default:
                        break;
                }
            }
            break;
        }

        case ASTNodeType::ARRAY_ACCESS: {
            const ArrayAccessData& arrayData = ast->GetArrayAccess(expr);
            TypeInfo arrayType = GetExpressionType(arrayData.array);
            if (arrayType.arrayDimensions > 0) {
                arrayType.arrayDimensions--;
                if (arrayType.arrayDimensions == 0) {
                    arrayType.arrayLength = 0;
                    arrayType.arrayStride = 0;
                }
                return arrayType;
            }
            switch (arrayType.coreType) {
                case CoreType::FLOAT2:
                case CoreType::FLOAT3:
                case CoreType::FLOAT4:
                    return TypeInfo{CoreType::FLOAT, 1, 0, 0, 0, 0, 0};
                case CoreType::DOUBLE2:
                case CoreType::DOUBLE3:
                case CoreType::DOUBLE4:
                    return TypeInfo{CoreType::DOUBLE, 1, 0, 0, 0, 0, 0};
                case CoreType::INT2:
                case CoreType::INT3:
                case CoreType::INT4:
                    return TypeInfo{CoreType::INT, 1, 0, 0, 0, 0, 0};
                case CoreType::INT64X2:
                case CoreType::INT64X3:
                case CoreType::INT64X4:
                    return TypeInfo{CoreType::INT64, 1, 0, 0, 0, 0, 0};
                case CoreType::UINT2:
                case CoreType::UINT3:
                case CoreType::UINT4:
                    return TypeInfo{CoreType::UINT, 1, 0, 0, 0, 0, 0};
                case CoreType::UINT64X2:
                case CoreType::UINT64X3:
                case CoreType::UINT64X4:
                    return TypeInfo{CoreType::UINT64, 1, 0, 0, 0, 0, 0};
                case CoreType::MAT2:
                    return TypeInfo{CoreType::FLOAT2, 2, 0, 0, 0, 0, 0};
                case CoreType::MAT3:
                    return TypeInfo{CoreType::FLOAT3, 3, 0, 0, 0, 0, 0};
                case CoreType::MAT4:
                    return TypeInfo{CoreType::FLOAT4, 4, 0, 0, 0, 0, 0};
                case CoreType::DMAT2:
                    return TypeInfo{CoreType::DOUBLE2, 2, 0, 0, 0, 0, 0};
                case CoreType::DMAT3:
                    return TypeInfo{CoreType::DOUBLE3, 3, 0, 0, 0, 0, 0};
                case CoreType::DMAT4:
                    return TypeInfo{CoreType::DOUBLE4, 4, 0, 0, 0, 0, 0};
                default:
                    if (arrayType.arrayDimensions > 0) {
                        TypeInfo elementType = arrayType;
                        elementType.arrayDimensions--;
                        elementType.arrayLength = 0;
                        elementType.arrayStride = 0;
                        return elementType;
                    }
                    return TypeInfo{CoreType::INVALID, 0, 0, 0, 0, 0, 0};
            }
        }

        case ASTNodeType::LITERAL: {
            const LiteralData& lit = ast->GetLiteral(expr);
            switch (lit.value.type) {
                case LiteralValue::FLOAT:
                    return TypeInfo{CoreType::FLOAT, 1, 0, 0, 0, 0, 0};
                case LiteralValue::INT:
                    return TypeInfo{CoreType::INT, 1, 0, 0, 0, 0, 0};
                case LiteralValue::BOOL:
                    return TypeInfo{CoreType::BOOL, 1, 0, 0, 0, 0, 0};
                case LiteralValue::STRING:
                    return TypeInfo{CoreType::STRING, 0, 0, 0, 0, 0, 0};
                default:
                    return TypeInfo{CoreType::INVALID, 0, 0, 0, 0, 0, 0};
            }
        }

        case ASTNodeType::BINARY_OP: {
            const BinaryOpData& binOp = ast->GetBinaryOp(expr);
            TypeInfo leftType = GetExpressionType(binOp.left);

            switch (binOp.op) {
                case BinaryOpType::EQUALS:
                case BinaryOpType::NOT_EQUALS:
                case BinaryOpType::LESS:
                case BinaryOpType::GREATER:
                case BinaryOpType::LESS_EQUAL:
                case BinaryOpType::GREATER_EQUAL:
                case BinaryOpType::AND:
                case BinaryOpType::OR:
                    return TypeInfo{CoreType::BOOL, 1, 0, 0, 0, 0, 0};

                case BinaryOpType::ADD:
                case BinaryOpType::SUBTRACT:
                case BinaryOpType::MULTIPLY:
                case BinaryOpType::DIVIDE:
                case BinaryOpType::MODULO:
                    return leftType;

                default:
                    return TypeInfo{CoreType::INVALID, 0, 0, 0, 0, 0, 0};
            }
        }

        case ASTNodeType::UNARY_OP: {
            const UnaryOpData& unaryData = ast->GetUnaryOp(expr);
            return GetExpressionType(unaryData.operand);
        }

        case ASTNodeType::FUNCTION_CALL: {
            const FunctionCallData& funcCall = ast->GetFunctionCall(expr);
            if ((funcCall.flags & FunctionCallFlags::IS_METHOD_CALL) &&
                !funcCall.moduleObject.IsNull()) {
                TypeInfo receiverType = GetExpressionType(funcCall.moduleObject);
                if (receiverType.coreType == CoreType::CUSTOM &&
                    receiverType.customTypeHash != 0) {
                    StructData* structData = g_customTypes.LookupType(receiverType.customTypeHash);
                    if (!structData) {
                        Symbol* structSym = SymbolTable::LookupByHash(&symbolTable,
                            receiverType.customTypeHash);
                        if (structSym && structSym->kind == SymbolKind::CUSTOM_TYPE) {
                            structData = &symbolTable.structs[structSym->index];
                        }
                    }
                    if (structData) {
                        std::vector<OverloadTypeMask> argMasks;
                        argMasks.reserve(funcCall.arguments.count);
                        for (u32 i = 0; i < funcCall.arguments.count; i++) {
                            TypeInfo argType = GetExpressionType(funcCall.arguments[i]);
                            OverloadTypeMask mask = MakeOverloadMask(argType);
                            if (mask == 0) {
                                return TypeInfo{CoreType::INVALID, 0, 0, 0, 0, 0, 0};
                            }
                            argMasks.push_back(mask);
                        }
                        bool receiverIsConst = false;
                        if (funcCall.moduleObject.Type() == ASTNodeType::IDENTIFIER) {
                            const IdentifierData& receiverIdent =
                                ast->GetIdentifier(funcCall.moduleObject);
                            Symbol* receiverSym =
                                SymbolTable::LookupAny(&symbolTable, receiverIdent.name);
                            if (receiverSym && receiverSym->kind == SymbolKind::VARIABLE) {
                                receiverIsConst =
                                    symbolTable.variables[receiverSym->index].isConst;
                            }
                        }
                        u32 methodIdx = SymbolTable::LookupStructMethodIndex(
                            &symbolTable, structData, funcCall.name, argMasks.data(),
                            static_cast<u32>(argMasks.size()), receiverIsConst);
                        if (methodIdx != INVALID_INDEX &&
                            methodIdx < symbolTable.functions.count) {
                            const FunctionData& fn = symbolTable.functions[methodIdx];
                            return TypeInfo{fn.returnType, 1, 0, 0, fn.returnTypeHash, 0, 0};
                        }
                    }
                }
            }

            if (funcCall.flags & FunctionCallFlags::IS_INTRINSIC) {
                StdLib::Intrinsic intrinsic =
                    static_cast<StdLib::Intrinsic>(StdLib::INTRINSICS[funcCall.intrinsicIndex].enumIndex);
                switch (intrinsic) {
                    case StdLib::Intrinsic::FREXP:
                    case StdLib::Intrinsic::MODF_SPLIT:
                        return TypeInfo{CoreType::CUSTOM, 1, 0, 0,
                                        StdLib::FindBuiltinStructResult(intrinsic)->nameHash, 0, 0};
                    case StdLib::Intrinsic::F32TOF16:
                        return TypeInfo{CoreType::UINT, 1, 0, 0, 0, 0, 0};
                    case StdLib::Intrinsic::F16TOF32:
                    case StdLib::Intrinsic::LDEXP:
                    case StdLib::Intrinsic::LOG10:
                        return TypeInfo{CoreType::FLOAT, 1, 0, 0, 0, 0, 0};
                    default:
                        break;
                }
                return TypeInfo{CoreType::FLOAT, 1, 0, 0, 0, 0, 0};
            } else {
                std::vector<OverloadTypeMask> argMasks;
                argMasks.reserve(funcCall.arguments.count);
                for (u32 i = 0; i < funcCall.arguments.count; i++) {
                    TypeInfo argType = GetExpressionType(funcCall.arguments[i]);
                    OverloadTypeMask mask = MakeOverloadMask(argType);
                    if (mask == 0) {
                        return TypeInfo{CoreType::INVALID, 0, 0, 0, 0, 0, 0};
                    }
                    argMasks.push_back(mask);
                }
                Symbol* sym = SymbolTable::LookupFunctionOverload(&symbolTable, funcCall.name,
                    argMasks.data(), static_cast<u32>(argMasks.size()));
                if (sym && sym->kind == SymbolKind::FUNCTION) {
                    FunctionData& funcData = symbolTable.functions[sym->index];
                    return TypeInfo{funcData.returnType, 1, 0, 0, 0, 0, 0};
                }
            }
            break;
        }

        case ASTNodeType::ASSIGNMENT: {
            const AssignmentData& assignData = ast->GetAssignment(expr);
            return GetExpressionType(assignData.value);
        }

        default:
            break;
    }

    return TypeInfo{CoreType::INVALID, 0, 0, 0, 0, 0, 0};
}

//==============================================================================
// Enum parsing
//==============================================================================

NodeRef Parser::ParseEnum() {
    // Note: ENUM token already consumed by ParsePipeline via Match(TokenType::ENUM)
    TokenRef declToken = previous;  // The ENUM keyword; a doc block precedes it
    Consume(TokenType::IDENTIFIER, "Expected enum name");

    std::string enumName(stream->GetValue(previous));
    u32 enumNameOffset = stream->GetOffset(previous);
    u16 enumNameLength = stream->GetLength(previous);
    SourceLocation loc = getLocation(stream->GetOffset(previous));
    u32 line = loc.line;
    u32 col = loc.column;

    // Optional underlying type (for bitflags like `enum Channels : u8`)
    CoreType underlyingType = CoreType::INVALID;
    if (Match(TokenType::COLON)) {
        if (MatchMask(TokenMasks::INT_TYPES | TokenMasks::UINT_TYPES)) {
            underlyingType = TokenTypeToReturnType(PreviousTokenType());
            // Enum values are 32-bit scalars throughout the compiler.
            if (underlyingType != CoreType::INT && underlyingType != CoreType::UINT) {
                ErrorAtPrevious("An enum's underlying type is int or uint");
                underlyingType = CoreType::UINT;
            }
        } else {
            Error("Expected integer type after ':'");
        }
    }

    ArenaString enumNameStr = ArenaString::Make(sourceBase(), enumNameOffset, enumNameLength);
    NodeRef enumNode = ASTFactory::MakeEnumDecl(ast, enumNameStr, underlyingType, line, col);
    AttachDocComment(enumNode, declToken);

    Consume(TokenType::LEFT_BRACE, "Expected '{'");

    // Parse variants and methods.
    // A progress guard keeps malformed input (e.g. `enum::` after a parse
    // error) from trapping us in an allocation-bomb infinite loop: if a full
    // iteration consumes no tokens we force an Advance and bail.
    std::vector<TokenRef> variantTokens;  // Each member's name, for errors about its value
    while (!Check(TokenType::RIGHT_BRACE) && !Check(TokenType::EOF_TOKEN)) {
        ProgressGuard _pg_(this);
        TokenRef loopStart = current;
        bool isCompileTime = Match(TokenType::EVAL);

        if (IsFunctionDeclStart()) {
            // Method declaration
            NodeRef method = ParseEnumMethod();
            if (method.IsValid()) {
                if (isCompileTime) {
                    ast->GetFunction(method).isEval = true;
                }
                auto& methods = ast->GetEnumDecl(enumNode).methods;
                const FunctionDeclData& decl = ast->GetFunction(method);
                for (u32 i = 0; i < methods.count; ++i) {
                    const FunctionDeclData& other = ast->GetFunction(methods[i]);
                    if (other.name.nameHash != decl.name.nameHash ||
                        other.parameters.count != decl.parameters.count) continue;
                    std::vector<OverloadTypeMask> a, b;
                    BuildParamMasks(decl, a);
                    BuildParamMasks(other, b);
                    if (a == b) {
                        Error("Enum method overload already declared");
                        break;
                    }
                }
                methods.Push(arena, method);
            }
        } else if (isCompileTime) {
            Error("'eval' keyword must precede a method declaration");
        } else {
            // Variant declaration
            TokenRef variantToken = current;
            NodeRef variant = ParseEnumVariant();
            if (variant.IsValid()) {
                // A repeated member name would resolve silently to one of
                // the declarations.
                u32 newVariantHash =
                    ast->GetEnumDecl(variant).currentVariant.name.nameHash;
                for (u32 i = 0; i < ast->GetEnumDecl(enumNode).variants.count; i++) {
                    NodeRef existing = ast->GetEnumDecl(enumNode).variants[i];
                    if (ast->GetEnumDecl(existing).currentVariant.name.nameHash ==
                        newVariantHash) {
                        Error("Duplicate enum member name");
                        break;
                    }
                }
                ast->GetEnumDecl(enumNode).variants.Push(arena, variant);
                variantTokens.push_back(variantToken);
            }
            Match(TokenType::COMMA);
        }

        if (current == loopStart) {
            if (stream->GetType(current) == TokenType::EOF_TOKEN) break;
            Advance();
        }
    }

    if (Consume(TokenType::RIGHT_BRACE, "Expected '}'")) {
        MarkNodeEndAtPreviousToken(enumNode);
    }

    // Add to symbol table
    Symbol* sym = SymbolTable::AddSymbol(&symbolTable,
        enumNameStr, SymbolKind::ENUM_SYMBOL);

    if (sym) {
        EnumData& enumData = symbolTable.enums[sym->index];
        enumData.name = enumNameStr;
        enumData.underlyingType = underlyingType;
        enumData.variants.Init(arena, ast->GetEnumDecl(enumNode).variants.count);
        enumData.methods = ast->GetEnumDecl(enumNode).methods;
        enumData.ownerModuleIndex = INVALID_INDEX;

        // Determine enum type flags
        enumData.flags = 0;
        bool hasData = false;
        bool hasExplicitValues = false;

        for (u32 i = 0; i < ast->GetEnumDecl(enumNode).variants.count; i++) {
            NodeRef variantRef = ast->GetEnumDecl(enumNode).variants[i];
            const EnumDeclData& variantData = ast->GetEnumDecl(variantRef);
            if (variantData.currentVariant.associatedTypes.count > 0) hasData = true;
            if (variantData.currentVariant.hasExplicitValue) hasExplicitValues = true;
        }

        if (hasData) {
            enumData.flags |= EnumData::IS_SUM_TYPE;
        }
        (void)hasExplicitValues;

        // A member's value is the one written, or else the previous
        // member's plus one (0 for the first), as in C. Values are of the
        // underlying type (uint without one, int for `: int`), and two
        // members can't share one: a match or comparison couldn't tell them
        // apart.
        bool isSigned = underlyingType == CoreType::INT;
        const char* typeName = isSigned ? "int" : "uint";
        s64 nextValue = 0;

        // Copy variants to symbol table
        for (u32 i = 0; i < ast->GetEnumDecl(enumNode).variants.count; i++) {
            NodeRef variantRef = ast->GetEnumDecl(enumNode).variants[i];
            const EnumDeclData& astVariant = ast->GetEnumDecl(variantRef);

            EnumData::Variant variant;
            variant.name = astVariant.currentVariant.name;
            variant.associatedTypes.Init(arena, astVariant.currentVariant.associatedTypes.count);
            variant.associatedTypeHashes.Init(arena, astVariant.currentVariant.associatedTypes.count);

            for (u32 j = 0; j < astVariant.currentVariant.associatedTypes.count; j++) {
                variant.associatedTypes.Push(arena, astVariant.currentVariant.associatedTypes[j]);
                u32 typeHash = 0;
                if (j < astVariant.currentVariant.associatedTypeHashes.count) {
                    typeHash = astVariant.currentVariant.associatedTypeHashes[j];
                }
                variant.associatedTypeHashes.Push(arena, typeHash);
            }

            // Assign values
            TokenRef variantToken = i < variantTokens.size() ? variantTokens[i] : previous;
            std::string variantName = ReverseLookup::GetString(variant.name.nameHash);
            s64 value = nextValue;
            if (astVariant.currentVariant.hasExplicitValue) {
                // The written value as written: its sign and magnitude, which
                // must fit the type.
                u32 written = astVariant.currentVariant.value;
                bool negative = astVariant.currentVariant.writtenNegative;
                s64 magnitude = negative ? static_cast<s64>(0u - written) : static_cast<s64>(written);
                value = negative ? -magnitude : magnitude;
                if (isSigned ? (value < -2147483648LL || value > 2147483647LL) : value < 0) {
                    ErrorAt(variantToken, "Enum member '" + variantName + "' is " + std::to_string(value) +
                                              ", which isn't " + (isSigned ? "an int" : "a uint") + " value" +
                                              (isSigned ? "" : "; give the enum `: int` for negative values"));
                    value = 0;
                }
            } else if (value > (isSigned ? 2147483647LL : 4294967295LL)) {
                ErrorAt(variantToken, "Enum member '" + variantName + "' follows the largest " + typeName +
                                          " value, so it has none; write its value");
                value = 0;
            }
            variant.value = static_cast<u32>(value);
            nextValue = value + 1;
            for (u32 k = 0; k < enumData.variants.count; k++) {
                if (enumData.variants[k].value != variant.value) continue;
                std::string other = ReverseLookup::GetString(enumData.variants[k].name.nameHash);
                ErrorAt(variantToken, "Enum members '" + other + "' and '" + variantName + "' both have the value " +
                                          std::to_string(value) + "; give '" + variantName + "' another value");
                break;
            }
            // The value tools read from the AST (-ast-json).
            ast->GetEnumDecl(variantRef).currentVariant.value = variant.value;
            ast->GetEnumDecl(variantRef).currentVariant.valueSigned = isSigned;

            enumData.variants.Push(arena, variant);
        }

        // A method can match variants declared after it.
        for (u32 i = 0; i < enumData.methods.count; ++i) {
            FunctionDeclData& method = ast->GetFunction(enumData.methods[i]);
            // The enum wasn't in scope while parsing its own return type.
            if (!(enumData.flags & EnumData::IS_SUM_TYPE) &&
                method.returnTypeNameHash == enumNameStr.nameHash) {
                method.returnType = underlyingType == CoreType::UINT ? CoreType::UINT : CoreType::INT;
                method.returnTypeHash = 0;
            }
            if (method.body.Type() == ASTNodeType::PATTERN_MATCH)
                ValidateEnumPattern(method.body, enumData);
        }
    }

    return enumNode;
}

NodeRef Parser::ParseEnumVariant() {
    Consume(TokenType::IDENTIFIER, "Expected variant name");
    std::string variantName(stream->GetValue(previous));
    u32 variantOffset = stream->GetOffset(previous);
    u16 variantLength = stream->GetLength(previous);
    SourceLocation loc = getLocation(stream->GetOffset(previous));
    u32 line = loc.line;
    u32 col = loc.column;

    // Start with auto-value marker (0xFFFFFFFF)
    NodeRef variant = ASTFactory::MakeVariantDecl(
        ast,
        ArenaString::Make(sourceBase(), variantOffset, variantLength),
        0xFFFFFFFF,
        line,
        col);
    ReverseLookup::Register(ast->GetEnumDecl(variant).currentVariant.name.nameHash, variantName.c_str());

    // Check for associated types (sum type variant)
    // e.g., `Constant(float4)` or `Sampled(Texture2D, float2)`
    if (Match(TokenType::LEFT_PAREN)) {
        if (!Check(TokenType::RIGHT_PAREN)) {
            do {
                // Try built-in types first (CORE_TYPES excludes IDENTIFIER)
                if (MatchMask(TokenMasks::CORE_TYPES)) {
                    CoreType type = TokenTypeToReturnType(PreviousTokenType());
                    ast->GetEnumDecl(variant).currentVariant.associatedTypes.Push(arena, type);
                    ast->GetEnumDecl(variant).currentVariant.associatedTypeHashes.Push(arena, 0);
                    // Consume optional parameter name (e.g., "float radius" -> consume "radius")
                    Match(TokenType::IDENTIFIER);
                } else if (Match(TokenType::IDENTIFIER)) {
                    // Custom type like `SDFShape` or `MyStruct`. Preserve the
                    // resolved hash so lowering can distinguish nested enum
                    // payloads from other CUSTOM payloads.
                    std::string typeName(stream->GetValue(previous));
                    u32 typeHash = Utils::HashStr(typeName.c_str());
                    TypeInfo typeInfo = ResolveType(typeName);
                    CoreType type = typeInfo.coreType;
                    u32 customHash = 0;
                    if (type == CoreType::CUSTOM) {
                        customHash = typeInfo.customTypeHash != 0
                                         ? typeInfo.customTypeHash
                                         : typeHash;
                    } else if (type == CoreType::INVALID ||
                               type == CoreType::VOID) {
                        type = CoreType::CUSTOM;
                        customHash = typeHash;
                    }
                    ast->GetEnumDecl(variant).currentVariant.associatedTypes.Push(arena, type);
                    ast->GetEnumDecl(variant).currentVariant.associatedTypeHashes.Push(arena, customHash);
                    // Consume optional parameter name
                    Match(TokenType::IDENTIFIER);
                } else {
                    Error("Expected type in variant");
                    break;
                }
            } while (Match(TokenType::COMMA) &&
                     !Check(TokenType::RIGHT_PAREN));
        }

        Consume(TokenType::RIGHT_PAREN, "Expected ')' after variant types");
    }

    // Check for explicit value (for flag enums)
    // e.g., `Red = 0b0001`, `Negative = -1`
    if (Match(TokenType::ASSIGN)) {
        bool negative = Match(TokenType::MINUS);
        if (Match(TokenType::NUMBER)) {
            std::string_view numStr = stream->GetValue(previous);

            u32 value = 0;
            if (!TryParseU32(numStr, &value))
                Error("Enum value must be a valid 32-bit integer literal");
            if (negative) {
                value = 0u - value;
            }

            ast->GetEnumDecl(variant).currentVariant.value = value;
            ast->GetEnumDecl(variant).currentVariant.hasExplicitValue = true;
            ast->GetEnumDecl(variant).currentVariant.writtenNegative = negative;
        } else {
            Error("Expected constant value after '='");
        }
    }

    return variant;
}

// A statement such as logValue(x); starts with the same tokens as a
// payload arm. Only a colon after the binding list starts an arm.
bool Parser::StartsEnumPattern() {
    if (!Check(TokenType::IDENTIFIER) && !Check(TokenType::DEFAULT)) return false;
    TokenRef token = PeekNext();
    if (stream->GetType(token) == TokenType::COLON) return true;
    if (stream->GetType(token) != TokenType::LEFT_PAREN) return false;
    while (++token < stream->Count()) {
        TokenType kind = static_cast<TokenType>(stream->GetType(token));
        if (kind == TokenType::RIGHT_PAREN)
            return token + 1 < stream->Count() && stream->GetType(token + 1) == TokenType::COLON;
        if (kind != TokenType::IDENTIFIER && kind != TokenType::UNDERSCORE &&
            kind != TokenType::COMMA) return false;
    }
    return false;
}

NodeRef Parser::ParseEnumMethod() {
    SourceLocation loc = getLocation(stream->GetOffset(current));
    u32 line = loc.line;
    u32 col = loc.column;

    Consume(TokenType::IDENTIFIER, "Expected method name");
    std::string methodName(stream->GetValue(previous));
    if (StdLib::IntrinsicLookup::Find(Utils::HashStr(methodName.c_str()))) {
        ErrorAtPrevious("Function name '" + methodName +
                        "' is reserved for a built-in intrinsic; rename the method");
    }

    Consume(TokenType::DOUBLE_COLON, "Expected '::' after method name");

    NodeRef method = ASTFactory::MakeFunction(ast, methodName, CoreType::FLOAT, line, col);

    Consume(TokenType::LEFT_PAREN, "Expected '(' after '::'");
    // Every pattern arm is evaluated and its result selected, so a write
    // through a pointer parameter would happen once per arm.
    ParseFunctionParameters(method, "Enum methods cannot take pointer parameters");
    Consume(TokenType::RIGHT_PAREN, "Expected ')' after parameters");

    Consume(TokenType::ARROW, "Expected '->' after parameters");
    {
        const SourceLocation returnTypeLoc = getLocation(stream->GetOffset(current));
        ast->GetFunction(method).returnTypePosition =
            AST::PackPosition(returnTypeLoc.line, returnTypeLoc.column);
    }

    if (Check(TokenType::IDENTIFIER)) {
        Advance();
        std::string returnTypeName(stream->GetValue(previous));
        if (Match(TokenType::DOUBLE_COLON)) {
            std::string moduleName = returnTypeName;
            Consume(TokenType::IDENTIFIER, "Expected type name after '::'");
            RecordTypeQualifierBeforeTypeName();
            returnTypeName = CanonicalizeModuleQualifiedName(
                moduleName, std::string(stream->GetValue(previous)));
        }
        ast->GetFunction(method).returnTypeNameHash =
            ArenaString::MakeHashOnly(returnTypeName).nameHash;
        TypeInfo resolved = ResolveType(returnTypeName);
        if (resolved.coreType != CoreType::INVALID) {
            ast->GetFunction(method).returnType = resolved.coreType;
            ast->GetFunction(method).returnTypeHash = resolved.customTypeHash;
        } else {
            ast->GetFunction(method).returnType = CoreType::CUSTOM;
            ast->GetFunction(method).returnTypeHash = Utils::HashStr(returnTypeName.c_str());
        }
    } else if (MatchMask(TokenMasks::CORE_TYPES)) {
        ast->GetFunction(method).returnType = TokenTypeToReturnType(static_cast<TokenType>(stream->GetType(previous)));
        ast->GetFunction(method).returnTypeHash = 0;
    } else if (Match(TokenType::VOID)) {
        ast->GetFunction(method).returnType = CoreType::VOID;
        ast->GetFunction(method).returnTypeHash = 0;
    } else {
        Error("Expected valid return type after '->'");
        return NodeRef::Null();
    }
    RejectPointerReturnType();

    // Parse method body
    Consume(TokenType::LEFT_BRACE, "Expected '{' before method body");

    SymbolTable::EnterScope(&symbolTable);
    BindFunctionParameters(method);
    if (StartsEnumPattern()) {
        // Parse as implicit pattern match on self
        NodeRef selfRef = ASTFactory::MakeIdentifier(ast, "self", line, col);
        NodeRef body = ParsePatternMatch(selfRef);
        ast->GetFunction(method).body = body;
        if (body.IsValid() && ast->GetEndLine(body) != 0) {
            MarkNodeEndAtPreviousToken(method);
        }
    } else {
        // Regular function body
        NodeRef body = ParseBlock();
        ast->GetFunction(method).body = body;
        if (body.IsValid() && ast->GetEndLine(body) != 0) {
            MarkNodeEndAtPreviousToken(method);
        }
    }

    SymbolTable::ExitScope(&symbolTable);
    ValidateFunctionReturns(method);
    return method;
}

NodeRef Parser::ParsePatternMatch(NodeRef scrutinee) {
    // Pattern match syntax (without explicit 'match' keyword):
    // Pattern: expression
    // Pattern(bindings): expression
    // Pattern(bindings): { statements }
    // default: expression
    SourceLocation loc = getLocation(stream->GetOffset(previous));
    u32 line = loc.line;
    u32 col = loc.column;

    // Get the scrutinee name for the match node
    ArenaString scrutineeName;
    if (scrutinee.Type() == ASTNodeType::IDENTIFIER) {
        scrutineeName = ast->GetIdentifier(scrutinee).name;
    } else {
        scrutineeName = ArenaString::MakeHashOnly("_scrutinee");
    }

    NodeRef matchNode = ASTFactory::MakePatternMatch(ast, scrutineeName, line, col);

    // Parse pattern arms until we hit closing brace
    while (!Check(TokenType::RIGHT_BRACE) && !Check(TokenType::EOF_TOKEN)) {
        ProgressGuard _pg_(this);
        ArenaString variantName;
        bool isDefault = false;

        // Check for 'default' pattern
        if (Match(TokenType::DEFAULT)) {
            isDefault = true;
            variantName = ArenaString::MakeHashOnly("default");
        } else {
            Consume(TokenType::IDENTIFIER, "Expected variant name or 'default'");
            variantName = ArenaString::Make(sourceBase(), stream->GetOffset(previous), stream->GetLength(previous));
        }

        NodeRef arm = ASTFactory::MakePatternMatchArm(ast, variantName, isDefault, line, col);

        SymbolTable::EnterScope(&symbolTable);
        // Check for bindings (not for default)
        if (!isDefault && Match(TokenType::LEFT_PAREN)) {
            if (!Check(TokenType::RIGHT_PAREN)) {
                do {
                    if (Match(TokenType::IDENTIFIER)) {
                        ArenaString binding = ArenaString::Make(sourceBase(), stream->GetOffset(previous), stream->GetLength(previous));
                        ast->GetPatternMatch(arm).bindings.Push(arena, std::make_pair(binding, binding));
                        // Payload types are resolved when the arm is matched.
                        // Hide enclosing constants only in this arm.
                        Symbol* payload = SymbolTable::AddSymbol(&symbolTable, binding, SymbolKind::VARIABLE);
                        if (payload) symbolTable.variables[payload->index].typeInfo.coreType = CoreType::INVALID;
                    } else if (Match(TokenType::UNDERSCORE)) {
                        // Wildcard binding
                        ArenaString underscore = ArenaString::MakeHashOnly("_");
                        ast->GetPatternMatch(arm).bindings.Push(arena, std::make_pair(underscore, underscore));
                    } else {
                        Error("Expected identifier or '_' in pattern binding");
                        break;
                    }
                } while (Match(TokenType::COMMA) &&
                         !Check(TokenType::RIGHT_PAREN));
            }

            Consume(TokenType::RIGHT_PAREN, "Expected ')' after pattern bindings");
        }

        Consume(TokenType::COLON, "Expected ':' after pattern");

        // Parse arm body (either expression or block)
        if (Match(TokenType::LEFT_BRACE)) {
            ast->GetPatternMatch(arm).body = ParseBlock();
        } else {
            // Single expression
            ast->GetPatternMatch(arm).body = ParseExpression();
            Match(TokenType::SEMICOLON); // Optional semicolon
        }

        SymbolTable::ExitScope(&symbolTable);
        ast->GetPatternMatch(matchNode).arms.Push(arena, arm);

        // Check if next token starts a new pattern
        if (!Check(TokenType::IDENTIFIER) && !Check(TokenType::DEFAULT) &&
            !Check(TokenType::RIGHT_BRACE)) {
            break;
        }
    }

    if (Consume(TokenType::RIGHT_BRACE, "Expected '}' after pattern match")) {
        MarkNodeEndAtPreviousToken(matchNode);
    }

    return matchNode;
}

//==============================================================================
// Type pattern matching for generics
//==============================================================================

NodeRef Parser::ParseTypePatternMatch(NodeRef function) {
    // Type pattern match body for generic functions:
    //   float2: v * 2.0
    //   float3: cross(v, float3(0.0, 1.0, 0.0))
    //   float4: v.wzyx
    //   default: v  // optional

    SourceLocation loc = getLocation(stream->GetOffset(current));
    NodeRef matchNode = ASTFactory::MakeTypePatternMatch(ast, loc.line, loc.column);
    const auto& decl = ast->GetFunction(function);
    const CoreType returnType = decl.returnType;
    const auto& params = ast->genericSignatures[decl.genericIndex].parameters;
    TypeMask allowed = 0, seen = 0;
    for (u32 i = 0; i < params.count; ++i) allowed |= params[i].allowedTypes;

    while (!Check(TokenType::RIGHT_BRACE) && !Check(TokenType::EOF_TOKEN)) {
        ProgressGuard _pg_(this);
        const TokenRef start = current;
        bool isDefault = false;
        CoreType armType = CoreType::VOID;

        if (Match(TokenType::DEFAULT)) {
            if (ast->GetTypePatternMatch(matchNode).defaultArm.IsValid())
                ErrorAt(start, "Duplicate default arm in type pattern");
            isDefault = true;
        } else if (MatchMask(TokenMasks::CORE_TYPES)) {
            TokenType typeToken = PreviousTokenType();
            TypeInfo typeInfo = GetTypeInfoFromToken(typeToken);
            armType = typeInfo.coreType;
            if (!(allowed & mask(armType)))
                ErrorAt(start, "Type pattern arm cannot match any parameter constraint");
            else if (seen & mask(armType))
                ErrorAt(start, "Duplicate type pattern arm");
            seen |= mask(armType);
        } else {
            // Not a valid arm start - we're done
            break;
        }

        Consume(TokenType::COLON, "Expected ':' after type in type pattern");

        NodeRef body;
        if (Match(TokenType::LEFT_BRACE)) {
            body = ParseBlock();
            ValidateReturnBlock(returnType, body, start);
        } else {
            body = ParseExpression();
        }

        const auto armLoc = getLocation(stream->GetOffset(start));
        NodeRef arm = ASTFactory::MakeTypePatternArm(ast, armType, isDefault, body, armLoc.line, armLoc.column);
        MarkNodeEndAtPreviousToken(arm);

        if (isDefault) {
            ast->GetTypePatternMatch(matchNode).defaultArm = arm;
        }
        ast->GetTypePatternMatch(matchNode).arms.Push(arena, arm);
    }

    return matchNode;
}

//==============================================================================
// Struct parsing
//==============================================================================

NodeRef Parser::ParseStructMethodSignature(u32 ownerStructTypeHash, bool isCompileTime) {
    TokenRef declToken = current;  // Method name token; AttachDocComment walks back over `eval`
    SourceLocation loc = getLocation(stream->GetOffset(current));
    u32 line = loc.line;
    u32 col = loc.column;

    Consume(TokenType::IDENTIFIER, "Expected method name");
    std::string methodName(stream->GetValue(previous));
    if (StdLib::IntrinsicLookup::Find(Utils::HashStr(methodName.c_str()))) {
        ErrorAtPrevious("Function name '" + methodName +
                        "' is reserved for a built-in intrinsic; rename the method");
    }

    Consume(TokenType::DOUBLE_COLON, "Expected '::' after method name");

    NodeRef method = ASTFactory::MakeFunction(ast, methodName, CoreType::FLOAT, line, col);
    AttachDocComment(method, declToken);
    FunctionDeclData& methodDecl = ast->GetFunction(method);
    methodDecl.isEval = isCompileTime;
    methodDecl.isStructMethod = true;
    methodDecl.isConstMethod = false;
    methodDecl.ownerStructTypeHash = ownerStructTypeHash;

    Consume(TokenType::LEFT_PAREN, "Expected '(' after '::'");
    ParseFunctionParameters(method, isCompileTime ? EVAL_POINTER_PARAMETER_ERROR : nullptr);
    Consume(TokenType::RIGHT_PAREN, "Expected ')' after parameters");

    if (Match(TokenType::CONST)) {
        ast->GetFunction(method).isConstMethod = true;
    }

    Consume(TokenType::ARROW, "Expected '->' after parameters");
    {
        const SourceLocation returnTypeLoc = getLocation(stream->GetOffset(current));
        ast->GetFunction(method).returnTypePosition =
            AST::PackPosition(returnTypeLoc.line, returnTypeLoc.column);
    }

    if (Check(TokenType::IDENTIFIER)) {
        Advance();
        std::string returnTypeName(stream->GetValue(previous));
        if (Match(TokenType::DOUBLE_COLON)) {
            std::string moduleName = returnTypeName;
            Consume(TokenType::IDENTIFIER, "Expected type name after '::'");
            RecordTypeQualifierBeforeTypeName();
            returnTypeName = CanonicalizeModuleQualifiedName(
                moduleName, std::string(stream->GetValue(previous)));
        }
        ast->GetFunction(method).returnTypeNameHash =
            ArenaString::MakeHashOnly(returnTypeName).nameHash;
        TypeInfo resolved = ResolveType(returnTypeName);
        if (resolved.coreType != CoreType::INVALID) {
            ast->GetFunction(method).returnType = resolved.coreType;
            ast->GetFunction(method).returnTypeHash = resolved.customTypeHash;
        } else {
            ast->GetFunction(method).returnType = CoreType::CUSTOM;
            ast->GetFunction(method).returnTypeHash = Utils::HashStr(returnTypeName.c_str());
        }
    } else if (MatchMask(TokenMasks::CORE_TYPES)) {
        ast->GetFunction(method).returnType = TokenTypeToReturnType(PreviousTokenType());
        ast->GetFunction(method).returnTypeHash = 0;
    } else if (Match(TokenType::VOID)) {
        ast->GetFunction(method).returnType = CoreType::VOID;
        ast->GetFunction(method).returnTypeHash = 0;
    } else {
        Error("Expected valid return type after '->'");
        return NodeRef::Null();
    }
    RejectPointerReturnType();

    return method;
}

// Declares the intrinsic result structs (BwslFrexpResult, BwslModfResult) as
// global struct types, so source can name them anywhere a type is accepted.
void Parser::RegisterBuiltinStructTypes() {
    for (const StdLib::BuiltinStructType& builtin : StdLib::BUILTIN_STRUCT_TYPES) {
        StructData structData;
        structData.name = ArenaString::MakeHashOnly(builtin.name);
        structData.fields.Init(arena, builtin.fieldCount);
        structData.methodIndices.Init(arena, 1);
        structData.isIndexable = false;
        ReverseLookup::Register(structData.name.nameHash, builtin.name);
        for (u32 i = 0; i < builtin.fieldCount; i++) {
            StructData::Field field;
            field.name = ArenaString::MakeHashOnly(builtin.fields[i].name);
            ReverseLookup::Register(field.name.nameHash, builtin.fields[i].name);
            field.type = TYPE_INFO(builtin.fields[i].type, 1, false);
            field.arraySize = 0;
            structData.fields.Push(arena, field);
        }

        Symbol* sym = SymbolTable::AddSymbol(&symbolTable, structData.name,
                                             SymbolKind::CUSTOM_TYPE);
        if (sym) {
            symbolTable.structs[sym->index] = structData;
            g_customTypes.RegisterType(structData.name, &symbolTable.structs[sym->index]);
        }
    }
}

NodeRef Parser::ParseStruct() {
    // Note: STRUCT token already consumed by caller
    TokenRef declToken = previous;  // The STRUCT keyword; a doc block precedes it
    SourceLocation loc = getLocation(stream->GetOffset(previous));
    u32 line = loc.line;
    u32 col = loc.column;

    Consume(TokenType::IDENTIFIER, "Expected struct name");
    std::string structName(stream->GetValue(previous));
    // Lowering resolves struct types by their unqualified name, so even a
    // module struct with a built-in's name would take over its layout.
    const bool reservedName =
        StdLib::FindBuiltinStructType(Utils::HashStr(structName.c_str())) != nullptr;
    if (reservedName) {
        ErrorAtPrevious("Struct name '" + structName +
                        "' is reserved for a built-in type; rename the struct");
    }
    SourceLocation nameLoc = getLocation(stream->GetOffset(previous));

    NodeRef structNode = ASTFactory::MakeStructDecl(ast, structName, line, col);
    AttachDocComment(structNode, declToken);
    ast->SetNamePosition(structNode, nameLoc.line, nameLoc.column);

    Consume(TokenType::LEFT_BRACE, "Expected '{'");

    StructData structData;
    structData.name = ArenaString::MakeHashOnly(structName);
    structData.fields.Init(arena, 8);
    structData.methodIndices.Init(arena, 4);
    structData.isIndexable = false;

    // A method can refer to fields declared below it. Parse the signature
    // now, but defer the body until the complete receiver scope is known.
    struct MethodBody { NodeRef method; TokenRef brace; };
    std::vector<MethodBody> bodies;

    // Progress guard against malformed struct bodies that could otherwise
    // trap the parser in an allocation-bomb infinite loop (e.g. a field
    // with an embedded `.` like `float3 a.b = ...;`). Same pattern as the
    // variant loop in ParseEnum.
    while (!Check(TokenType::RIGHT_BRACE) && !Check(TokenType::EOF_TOKEN)) {
        ProgressGuard _pg_(this);
        TokenRef loopStart = current;
        bool isCompileTime = Match(TokenType::EVAL);

        if (IsFunctionDeclStart()) {
            NodeRef method = ParseStructMethodSignature(structData.name.nameHash, isCompileTime);
            if (method.IsValid()) {
                if (Check(TokenType::LEFT_BRACE)) {
                    bodies.push_back({method, current});
                    SkipBracedDeclaration(true);
                } else {
                    ErrorAtCurrent("Expected '{' before method body");
                }
                const FunctionDeclData& decl = ast->GetFunction(method);
                std::vector<OverloadTypeMask> paramMasks;
                BuildParamMasks(decl, paramMasks);
                u64 signatureKey = HashOverloadSignature(paramMasks.data(),
                    static_cast<u32>(paramMasks.size()));

                if (HasDuplicateMethodInList(ast, ast->GetStructDecl(structNode).methods,
                        decl, paramMasks, signatureKey)) {
                    Error("Struct method overload already declared");
                } else {
                    u32 methodIndex = symbolTable.functions.count;
                    symbolTable.functions.Push(arena, FunctionData{});
                    FillFunctionData(&symbolTable, arena, decl, method, paramMasks,
                                     signatureKey, methodIndex);
                    structData.methodIndices.Push(arena, methodIndex);
                    ast->GetStructDecl(structNode).methods.Push(arena, method);
                }
            }
            if (current == loopStart) {
                if (stream->GetType(current) == TokenType::EOF_TOKEN) break;
                Advance();
            }
            continue;
        }

        if (isCompileTime) {
            Error("'eval' keyword must precede a method declaration");
            if (current == loopStart) {
                if (stream->GetType(current) == TokenType::EOF_TOKEN) break;
                Advance();
            }
            continue;
        }

        BoundsSpec fieldBounds;
        bool boundsFailed = false;
        while (IsBoundsDecorator(current) && !boundsFailed) {
            Advance();
            boundsFailed = !ParseBoundsDecorator(&fieldBounds);
        }
        if (boundsFailed) {
            Synchronize();
            if (current == loopStart) {
                if (stream->GetType(current) == TokenType::EOF_TOKEN) break;
                Advance();
            }
            continue;
        }

        // Parse field type (core or custom/module-qualified)
        TypeInfo fieldType = TYPE_INFO(CoreType::INVALID, 0, false);
        std::string fieldTypeName;
        SourceLocation fieldTypeLoc = getLocation(stream->GetOffset(current));
        if (MatchMask(TokenMasks::CORE_TYPES)) {
            fieldType = GetTypeInfoFromToken(PreviousTokenType());
            fieldTypeName = std::string(stream->GetValue(previous));
        } else if (Match(TokenType::IDENTIFIER)) {
            fieldTypeName = std::string(stream->GetValue(previous));
            if (Match(TokenType::DOUBLE_COLON)) {
                std::string moduleName = fieldTypeName;
                Consume(TokenType::IDENTIFIER, "Expected type name after '::'");
                RecordTypeQualifierBeforeTypeName();
                fieldTypeName = CanonicalizeModuleQualifiedName(
                    moduleName, std::string(stream->GetValue(previous)));
            }
            fieldType = ResolveType(fieldTypeName);
        } else {
            Error("Expected field type");
            Synchronize();
            if (current == loopStart) {
                if (stream->GetType(current) == TokenType::EOF_TOKEN) break;
                Advance();
            }
            continue;
        }

        if (fieldType.coreType == CoreType::INVALID) {
            Error("Unknown field type '" + fieldTypeName + "'");
            Synchronize();
            if (current == loopStart) {
                if (stream->GetType(current) == TokenType::EOF_TOKEN) break;
                Advance();
            }
            continue;
        }

        auto ParseFieldArraySize = [&]() -> u32 {
            u32 sizeValue = 0;
            bool ok = ParseArraySizeValue(&sizeValue);
            Consume(TokenType::RIGHT_BRACKET, "Expected ']' after array size");
            if (ok) {
                structData.isIndexable = true;
                return sizeValue;
            }
            return 0;
        };

        u32 arraySize = 0;
        if (Match(TokenType::LEFT_BRACKET)) {
            arraySize = ParseFieldArraySize();
        }

        ConsumeDeclarationName("field", "Expected field name");
        SourceLocation fieldNameLoc = getLocation(stream->GetOffset(previous));
        std::string fieldNameStr(stream->GetValue(previous));

        if (Match(TokenType::LEFT_BRACKET)) {
            ErrorAtPrevious("Array size must follow the field type; use 'Type[N] name'");
            Synchronize();
            if (current == loopStart) {
                if (stream->GetType(current) == TokenType::EOF_TOKEN) break;
                Advance();
            }
            continue;
        }

        // Create field with pre-computed hash
        StructData::Field field;
        field.name = ArenaString::MakeHashOnly(fieldNameStr);
        // Register field name for debug symbol lookup
        ReverseLookup::Register(field.name.nameHash, fieldNameStr.c_str());
        field.type = fieldType;
        field.arraySize = arraySize;
        TypeInfo boundedType = fieldType;
        if (arraySize) boundedType = TYPE_INFO(CoreType::INVALID, 0, false);  // One bound per value, not per array
        field.bounds = ResolveBounds(fieldBounds, boundedType);

        // A repeated field name would resolve silently to one declaration.
        for (u32 i = 0; i < structData.fields.count; i++) {
            if (structData.fields[i].name.nameHash == field.name.nameHash) {
                Error("Duplicate struct field name");
                break;
            }
        }

        // Add to AST node (for code generation)
        StructFieldData astField;
        astField.name = field.name;
        astField.type = field.type;
        astField.typeNameHash = ArenaString::MakeHashOnly(fieldTypeName).nameHash;
        if (field.type.coreType == CoreType::UINT || field.type.coreType == CoreType::INT) {
            u32 typeHash = SymbolTable::ResolveTypeAliasHash(&symbolTable, astField.typeNameHash);
            if (typeHash != Utils::HashStr("int") && typeHash != Utils::HashStr("uint") &&
                SymbolTable::ResolveEnumDataByHash(&symbolTable, typeHash))
                field.enumTypeHash = typeHash;
        }
        astField.arraySize = field.arraySize;
        astField.bounds = field.bounds;
        astField.namePosition = AST::PackPosition(fieldNameLoc.line, fieldNameLoc.column);
        astField.typePosition = AST::PackPosition(fieldTypeLoc.line, fieldTypeLoc.column);
        ast->GetStructDecl(structNode).fields.Push(arena, astField);

        // Add to struct data (for symbol table)
        structData.fields.Push(arena, field);

        Match(TokenType::SEMICOLON); // Optional semicolon

        if (current == loopStart) {
            if (stream->GetType(current) == TokenType::EOF_TOKEN) break;
            Advance();
        }
    }

    if (Consume(TokenType::RIGHT_BRACE, "Expected '}'")) {
        MarkNodeEndAtPreviousToken(structNode);
    }

    if (!bodies.empty()) {
        const TokenRef resume = current;
        const TokenRef last = previous;
        SymbolTable::EnterScope(&symbolTable);
        for (u32 i = 0; i < structData.fields.count; ++i) {
            const auto& field = structData.fields[i];
            Symbol* symbol = SymbolTable::AddSymbol(&symbolTable, field.name, SymbolKind::VARIABLE);
            if (!symbol) continue;
            TypeInfo& type = symbolTable.variables[symbol->index].typeInfo;
            type = field.type;
            if (field.arraySize) {
                type.arrayDimensions = 1;
                type.arrayLength = field.arraySize;
            }
        }
        for (const auto& [method, brace] : bodies) {
            current = brace;
            Advance(); // Opening brace
            SymbolTable::EnterScope(&symbolTable);
            BindFunctionParameters(method);
            NodeRef body = ParseBlock();
            SymbolTable::ExitScope(&symbolTable);
            ast->GetFunction(method).body = body;
            if (body.IsValid() && ast->GetEndLine(body) != 0) {
                MarkNodeEndAtPreviousToken(method);
            }
            ValidateFunctionReturns(method);
        }
        SymbolTable::ExitScope(&symbolTable);
        current = resume;
        previous = last;
    }

    // NOTE: Do NOT register with g_customTypes here - we need to use the pointer
    // to the stored copy in symbolTable.structs, not a local variable pointer.
    // Registration happens below after storing in symbol table.

    if (reservedName) return structNode;

    // Register in symbol table
    if (symbolTable.inModuleScope &&
        symbolTable.currentModuleIndex != INVALID_INDEX &&
        symbolTable.currentModuleIndex < symbolTable.modules.count) {
        // Module struct - create human-readable qualified name (e.g., "Globals::LightSourcesSoA")
        const ModuleData& currentModule = symbolTable.modules[symbolTable.currentModuleIndex];
        // Use ReverseLookup to get the actual module name string
        std::string moduleNameStr = ReverseLookup::GetString(currentModule.name.nameHash);
        std::string humanQualifiedName = moduleNameStr + "::" + structName;
        ArenaString humanQualifiedArena = ArenaString::MakeHashOnly(humanQualifiedName);

        // Register qualified name in reverse lookup for later resolution
        ReverseLookup::Register(humanQualifiedArena.nameHash, humanQualifiedName.c_str());

        // Add to symbol table with human-readable qualified name
        Symbol* sym = SymbolTable::AddSymbol(&symbolTable, humanQualifiedArena,
                                            SymbolKind::CUSTOM_TYPE);
        if (sym) {
            symbolTable.structs[sym->index] = structData;

            // Register with human-readable qualified name in global registry
            // Use pointer to the stored copy in symbolTable.structs
            g_customTypes.RegisterType(humanQualifiedArena, &symbolTable.structs[sym->index]);

            // Also register with unqualified name for function signature matching
            // This allows PBR::PBRMaterial variables to match PBRMaterial parameters
            g_customTypes.RegisterType(structData.name, &symbolTable.structs[sym->index]);

            // Add to module's struct list
            symbolTable.modules[symbolTable.currentModuleIndex].structIndices.Push(
                arena, sym->index);
        } else {
            Error("Duplicate struct declaration");
        }
    } else {
        // Global struct - register name for debug symbol lookup
        ReverseLookup::Register(structData.name.nameHash, structName.c_str());

        Symbol* sym = SymbolTable::AddSymbol(&symbolTable, structData.name,
                                            SymbolKind::CUSTOM_TYPE);
        if (sym) {
            symbolTable.structs[sym->index] = structData;

            // Register with global registry using pointer to stored copy
            g_customTypes.RegisterType(structData.name, &symbolTable.structs[sym->index]);
        } else {
            Error("Duplicate struct declaration");
        }
    }

    return structNode;
}

} // namespace BWSL
