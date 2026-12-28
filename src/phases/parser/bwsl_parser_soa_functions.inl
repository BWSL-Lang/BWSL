// Part of bwsl_parser_soa.cpp. Include from that file only.
// Module loading validation plus function and compute-body parsing.
#pragma once
#include "bwsl_parser_soa.cpp"
#include "core/bwsl_embedded_modules.generated.h"
#include <chrono>

//==============================================================================
// Helper functions
//==============================================================================

namespace BWSL {

// Compile-time functions run in the compiler, where no variable has an
// address to point at.
static constexpr const char* EVAL_POINTER_PARAMETER_ERROR =
    "Compile-time (eval) functions cannot take pointer parameters";

bool Parser::ValidateAttributeInUse(const ArenaString& attrName) {
    if (!currentPass.IsValid()) return false;

    const PassData& pass = ast->GetPass(currentPass);
    for (u32 i = 0; i < pass.usedAttributes.count; i++) {
        ArenaString usedAttr = pass.usedAttributes[i];
        if (usedAttr.nameLength > 0) {
            std::string_view usedView = usedAttr.view(sourceBase());
            if (!usedView.empty() && usedView.back() == '?') {
                usedView.remove_suffix(1);
                if (Utils::HashStr(usedView.data(), static_cast<u16>(usedView.size())) == attrName.nameHash) {
                    return true;
                }
            } else if (Utils::HashStr(usedView.data(), static_cast<u16>(usedView.size())) == attrName.nameHash) {
                return true;
            }
        }
    }
    return false;
}

bool Parser::ValidateResourceInUse(const ArenaString& resourceName) {
    if (!currentPass.IsValid()) return false;

    const PassData& pass = ast->GetPass(currentPass);
    for (u32 i = 0; i < pass.usedResources.count; i++) {
        if (pass.usedResources[i].nameHash == resourceName.nameHash) {
            return true;
        }
    }
    return false;
}

bool Parser::PipelineDeclaresResources() const {
    return currentPipeline.IsValid() &&
           ast->GetPipeline(currentPipeline).resources.count > 0;
}

const ResourceDeclData* Parser::LookupPipelineResourceDecl(const ArenaString& resourceName) const {
    if (!PipelineDeclaresResources()) return nullptr;

    const PipelineData& pipeline = ast->GetPipeline(currentPipeline);
    for (u32 i = 0; i < pipeline.resources.count; i++) {
        const ResourceDeclData& resourceDecl = ast->GetResourceDecl(pipeline.resources[i]);
        if (resourceDecl.name.nameHash == resourceName.nameHash) {
            return &resourceDecl;
        }
    }
    return nullptr;
}

const AttributeDeclData* Parser::LookupPipelineAttributeDecl(const ArenaString& attrName) const {
    if (currentPipeline.IsNull()) return nullptr;

    const PipelineData& pipeline = ast->GetPipeline(currentPipeline);
    for (u32 i = 0; i < pipeline.attributes.count; i++) {
        NodeRef attrRef = pipeline.attributes[i];
        if (attrRef.Type() != ASTNodeType::ATTRIBUTE_DECL) continue;
        const AttributeDeclData& attr = ast->GetAttributeDecl(attrRef);
        if (attr.name.nameHash == attrName.nameHash) {
            return &attr;
        }
    }
    return nullptr;
}

const AttributeDeclData* Parser::LookupModuleAttributeDecl(NodeRef module, const ArenaString& attrName) const {
    if (module.IsNull() || module.Type() != ASTNodeType::MODULE) return nullptr;

    const ModuleNodeData& moduleData = ast->GetModule(module);
    for (u32 i = 0; i < moduleData.attributes.count; i++) {
        NodeRef attrRef = moduleData.attributes[i];
        if (attrRef.Type() != ASTNodeType::ATTRIBUTE_DECL) continue;
        const AttributeDeclData& attr = ast->GetAttributeDecl(attrRef);
        if (attr.name.nameHash == attrName.nameHash) {
            return &attr;
        }
    }
    return nullptr;
}

const ResourceDeclData* Parser::LookupModuleResourceDecl(NodeRef module, const ArenaString& resourceName) const {
    if (module.IsNull() || module.Type() != ASTNodeType::MODULE) return nullptr;

    const ModuleNodeData& moduleData = ast->GetModule(module);
    for (u32 i = 0; i < moduleData.resources.count; i++) {
        NodeRef resourceRef = moduleData.resources[i];
        if (resourceRef.Type() != ASTNodeType::RESOURCE_DECL) continue;
        const ResourceDeclData& resource = ast->GetResourceDecl(resourceRef);
        if (resource.name.nameHash == resourceName.nameHash) {
            return &resource;
        }
    }
    return nullptr;
}

bool Parser::ValidateAssignmentTarget(NodeRef target) {
    switch (target.Type()) {
        case ASTNodeType::IDENTIFIER: {
            Symbol* sym = SymbolTable::LookupAny(&symbolTable, ast->GetIdentifier(target).name);
            if (sym && sym->kind == SymbolKind::VARIABLE) {
                const VariableData& varData = symbolTable.variables[sym->index];
                if (varData.isConst && !varData.isMutableEval) {
                    char msg[256];
                    snprintf(msg, sizeof(msg), "Cannot assign to const variable '%s'",
                            ast->GetIdentifier(target).name.ToString(sourceBase()).c_str());
                    ErrorAt(previous, msg);
                    return false;
                }
            }
            return true;
        }

        case ASTNodeType::MEMBER_ACCESS:
            return ValidateAssignmentTarget(ast->GetMemberAccess(target).object);

        case ASTNodeType::ARRAY_ACCESS:
            return ValidateAssignmentTarget(ast->GetArrayAccess(target).array);

        case ASTNodeType::UNARY_OP:
            // A const pointer may still point at mutable data. Pointee const
            // protection is checked when taking the address.
            if (ast->GetUnaryOp(target).op == UnaryOpType::DEREFERENCE) return true;
            break;

        case ASTNodeType::LITERAL:
            Error("Invalid assignment target: cannot assign to a compile-time constant");
            return false;

        default:
            break;
    }
    Error("Invalid assignment target");
    return false;
}

bool Parser::TryRegisterModule(const std::string& moduleName) {
    if (moduleName.empty()) {
        return false;
    }

    u32 moduleHash = Utils::HashStr(moduleName.c_str());
    u32 existingIdx = SymbolTable::FindModuleByHash(&symbolTable, moduleHash);
    if (existingIdx != INVALID_INDEX) {
        return true;
    }

    if (const EmbeddedModules::ModuleSource* embedded =
            EmbeddedModules::FindByHash(moduleHash)) {
        return RegisterModuleFromSource(moduleName, embedded->source,
                                        embedded->sourceLength,
                                        embedded->virtualPath);
    }

    return TryRegisterModuleFromDisk(moduleName);
}

bool Parser::IsEmbeddedModuleName(const std::string& moduleName) const {
    if (moduleName.empty()) {
        return false;
    }
    return EmbeddedModules::FindByHash(Utils::HashStr(moduleName.c_str())) != nullptr;
}

namespace {

// Cache key for the batch module source cache. Search paths differ between
// compilation units (each unit's directory is a search root), so the same
// module name can legitimately resolve to different files in one batch.
std::string BuildModuleCacheKey(const std::string& moduleName) {
    std::string key = moduleName;
    for (const std::string& path : g_additionalModuleSearchPaths) {
        key += '\n';
        key += path;
    }
    return key;
}

// Resolve and read a module file, consulting the batch source cache when one
// is installed. Returns false when the module cannot be resolved or read;
// failed resolutions are cached too so the search-root scan runs only once.
bool LoadModuleSourceFromDisk(const std::string& moduleName,
                              BWSL_Arena* arena,
                              std::string* outPath,
                              std::string* outSource) {
    ModuleSourceCache::Entry* cached = nullptr;
    if (g_moduleSourceCache) {
        std::string key = BuildModuleCacheKey(moduleName);
        auto it = g_moduleSourceCache->entries.find(key);
        if (it != g_moduleSourceCache->entries.end()) {
            if (!it->second.found) {
                if (g_moduleAccessRecorder) {
                    g_moduleAccessRecorder->hadFailedResolution = true;
                }
                return false;
            }
            if (g_moduleAccessRecorder) {
                g_moduleAccessRecorder->modulePaths.insert(it->second.path);
            }
            *outPath = it->second.path;
            *outSource = it->second.source;
            return true;
        }
        cached = &g_moduleSourceCache->entries[key];
    }

    std::string modulePath = ResolveModulePath(arena, moduleName);
    if (modulePath.empty()) {
        if (g_moduleAccessRecorder) {
            g_moduleAccessRecorder->hadFailedResolution = true;
        }
        return false;
    }

    std::ifstream moduleFile(modulePath);
    if (!moduleFile.is_open()) {
        if (g_moduleAccessRecorder) {
            g_moduleAccessRecorder->hadFailedResolution = true;
        }
        return false;
    }

    std::string moduleSource((std::istreambuf_iterator<char>(moduleFile)),
                              std::istreambuf_iterator<char>());
    moduleFile.close();

    if (cached) {
        cached->found = true;
        cached->path = modulePath;
        cached->source = moduleSource;
    }
    if (g_moduleAccessRecorder) {
        g_moduleAccessRecorder->modulePaths.insert(modulePath);
    }

    *outPath = std::move(modulePath);
    *outSource = std::move(moduleSource);
    return true;
}

struct SubmoduleHeader {
    ArenaString name;
    ArenaString parent;
};

ArenaString MakeArenaStringFromScanToken(const TokenStream& stream, TokenRef token) {
    ArenaString result{};
    result.nameHash = ReverseLookup::Intern(stream.GetStart(token), stream.GetLength(token));
    result.sourceOffset = stream.GetOffset(token);
    result.nameLength = stream.GetLength(token);
    result._padding[0] = 0;
    result._padding[1] = 0;
    return result;
}

void FindSubmoduleHeadersInSource(const std::string& source,
                                  BWSL_Arena* scanArena,
                                  ArenaArray<SubmoduleHeader>* headers) {
    headers->Init(scanArena, 4);
    if (source.find("submodule") == std::string::npos) {
        return;
    }

    TokenStream scanStream;
    scanStream.Init(scanArena, source.data(), source.size());
    Lexer scanLexer(source, scanStream);
    scanLexer.Tokenize();

    for (TokenRef i = 0; i < scanStream.Count(); i++) {
        if (scanStream.GetType(i) != TokenType::SUBMODULE) {
            continue;
        }
        if (i + 3 >= scanStream.Count() ||
            scanStream.GetType(i + 1) != TokenType::IDENTIFIER ||
            scanStream.GetType(i + 2) != TokenType::EXTENDS ||
            scanStream.GetType(i + 3) != TokenType::IDENTIFIER) {
            continue;
        }

        SubmoduleHeader header;
        header.name = MakeArenaStringFromScanToken(scanStream, i + 1);
        header.parent = MakeArenaStringFromScanToken(scanStream, i + 3);
        headers->Push(scanArena, header);
    }
}

SubmoduleIndex::File ReadSubmoduleFile(const std::string& path, SubmoduleIndex& index) {
    SubmoduleIndex::File result;
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) return result;
    std::string source((std::istreambuf_iterator<char>(file)),
                        std::istreambuf_iterator<char>());
    if (source.find("submodule") == std::string::npos) return result;

    size_t scanArenaSize = std::max<size_t>(64 * 1024, source.size() * 8 + 4096);
    if (scanArenaSize > index.scanCapacity) {
        std::unique_ptr<char[]> memory(new (std::nothrow) char[scanArenaSize]);
        if (!memory) return result;
        index.scanMemory = std::move(memory);
        index.scanCapacity = scanArenaSize;
    }
    BWSL_Arena scanArena;
    scanArena.Initialize(index.scanMemory.get(), index.scanCapacity);
    ArenaArray<SubmoduleHeader> headers;
    FindSubmoduleHeadersInSource(source, &scanArena, &headers);
    for (u32 i = 0; i < headers.count; i++) {
        u32 parent = headers[i].parent.nameHash;
        if (std::find(result.parents.begin(), result.parents.end(), parent) == result.parents.end()) {
            result.parents.push_back(parent);
        }
    }
    if (!result.parents.empty()) result.source = std::move(source);
    return result;
}

const std::string& IndexedModulePath(SubmoduleIndex& index, const std::string& path) {
    auto [it, inserted] = index.normalizedPaths.try_emplace(path);
    if (inserted) it->second = NormalizeModuleFilePath(path);
    return it->second;
}

const SubmoduleIndex::Directory& IndexSubmoduleDirectory(SubmoduleIndex& index,
                                                        const std::string& root) {
    auto [dir, inserted] = index.directories.try_emplace(root);
    if (!inserted) return dir->second;

    std::error_code ec;
    std::filesystem::directory_iterator it(root, ec);
    if (ec) return dir->second;
    std::unordered_set<std::string> seenFiles;
    for (const std::filesystem::directory_entry& entry : it) {
        std::error_code entryEc;
        if (!entry.is_regular_file(entryEc) || entry.path().extension() != ".bwsl") continue;
        // The root is already canonical and an ordinary directory entry is
        // one filename beneath it. Only symlinks need another filesystem walk.
        std::string path = entry.path().string();
        if (entry.is_symlink(entryEc)) path = IndexedModulePath(index, path);
        if (entryEc) continue;
        if (path.empty() || !seenFiles.insert(path).second) continue;
        auto [file, newFile] = index.files.try_emplace(path);
        if (newFile) file->second = ReadSubmoduleFile(path, index);
        for (u32 parent : file->second.parents) {
            dir->second.byParent[parent].push_back(path);
        }
    }
    return dir->second;
}

} // namespace

std::vector<u32> ReadSubmoduleParentsFromFile(const std::string& path) {
    SubmoduleIndex scratch;
    return ReadSubmoduleFile(path, scratch).parents;
}

bool Parser::TryRegisterModuleFromDisk(const std::string& moduleName) {
    if (moduleName.empty()) {
        return false;
    }

    u32 moduleHash = Utils::HashStr(moduleName.c_str());
    u32 existingIdx = SymbolTable::FindModuleByHash(&symbolTable, moduleHash);
    if (existingIdx != INVALID_INDEX) {
        return true;
    }

    std::string modulePath;
    std::string moduleSource;
    if (!LoadModuleSourceFromDisk(moduleName, arena, &modulePath, &moduleSource)) {
        return false;
    }

    return RegisterModuleFromSource(moduleName, moduleSource.data(),
                                    moduleSource.size(), modulePath.c_str());
}

bool Parser::FindConflictingDiskModule(const std::string& moduleName,
                                       std::string* outModulePath) {
    if (moduleName.empty()) {
        return false;
    }

    const EmbeddedModules::ModuleSource* embedded =
        EmbeddedModules::FindByHash(Utils::HashStr(moduleName.c_str()));
    if (!embedded) {
        return false;
    }

    std::string modulePath = ResolveModulePath(arena, moduleName);
    if (modulePath.empty()) {
        return false;
    }

    std::ifstream moduleFile(modulePath, std::ios::binary);
    if (!moduleFile.is_open()) {
        return false;
    }

    std::string moduleSource((std::istreambuf_iterator<char>(moduleFile)),
                              std::istreambuf_iterator<char>());
    moduleFile.close();

    bool differs = moduleSource.size() != embedded->sourceLength ||
                   memcmp(moduleSource.data(), embedded->source,
                          embedded->sourceLength) != 0;
    if (differs && outModulePath) {
        *outModulePath = modulePath;
    }
    return differs;
}

void Parser::RegisterSubmodulesForParent(const std::string& parentModuleName) {
    if (parentModuleName.empty()) return;
    u32 parentHash = Utils::HashStr(parentModuleName.c_str());
    if (!scannedSubmoduleParents.insert(parentHash).second) return;

    using Clock = std::chrono::steady_clock;
    auto start = collectTimings ? Clock::now() : Clock::time_point{};
    SubmoduleIndex& index = g_moduleSourceCache
        ? g_moduleSourceCache->submodules : localSubmoduleIndex;
    if (!submoduleSearchRootsInitialized) {
        std::unordered_set<std::string> seenRoots;
        ArenaArray<ArenaPath> roots = BuildModuleSearchRoots(arena);
        for (u32 i = 0; i < roots.count; i++) {
            const std::string& root = IndexedModulePath(index, roots[i].data);
            if (!root.empty() && seenRoots.insert(root).second) {
                submoduleSearchRoots.push_back(root);
            }
        }
        submoduleSearchRootsInitialized = true;
    }

    std::string currentPath;
    if (!currentSourceName.empty() && currentSourceName.find("://") == std::string::npos) {
        currentPath = IndexedModulePath(index, currentSourceName);
    }
    if (g_moduleAccessRecorder) {
        g_moduleAccessRecorder->submoduleParents.insert(parentHash);
        g_moduleAccessRecorder->submoduleRoots.insert(submoduleSearchRoots.begin(),
                                                     submoduleSearchRoots.end());
    }

    // Gather candidates before parsing them: discovery time excludes grammar
    // work and nested imports. Map elements remain stable across rehashes.
    std::vector<const std::pair<const std::string, SubmoduleIndex::File>*> candidates;
    std::unordered_set<std::string> seenFiles;
    for (const std::string& root : submoduleSearchRoots) {
        const auto& directory = IndexSubmoduleDirectory(index, root);
        auto matches = directory.byParent.find(parentHash);
        if (matches == directory.byParent.end()) continue;
        for (const std::string& path : matches->second) {
            if (path != currentPath && seenFiles.insert(path).second) {
                candidates.push_back(&*index.files.find(path));
            }
        }
    }
    if (collectTimings) {
        moduleDiscoveryMs += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }
    for (const auto* candidate : candidates) {
        const auto& [path, file] = *candidate;
        if (parsedSubmoduleFiles.find(path) != parsedSubmoduleFiles.end()) continue;
        if (g_moduleAccessRecorder) g_moduleAccessRecorder->modulePaths.insert(path);
        (void)RegisterSubmoduleFromSource(file.source.data(), file.source.size(),
                                         path.c_str(), parentHash);
        parsedSubmoduleFiles.insert(path);
    }
}

bool Parser::RegisterSubmoduleFromSource(const char* source,
                                         size_t sourceLength,
                                         const char* sourceName,
                                         u32 parentFilterHash) {
    if (source == nullptr) {
        return false;
    }

    char* persistentSource = (char*)arena->Allocate(sourceLength + 1, 1);
    if (!persistentSource) {
        return false;
    }
    memcpy(persistentSource, source, sourceLength);
    persistentSource[sourceLength] = '\0';

    TokenRef savedCurrent = current;
    TokenRef savedPrevious = previous;
    Lexer* savedLexer = lexer;
    TokenStream* savedStream = stream;
    bool savedHasLookahead = hasLookahead;
    TokenRef savedLookahead = lookahead;
    bool savedHas3TokenLookahead = has3TokenLookahead;
    TokenRef savedLookahead3 = lookahead3;
    bool savedInModuleScope = symbolTable.inModuleScope;
    u32 savedCurrentModuleIdx = symbolTable.currentModuleIndex;
    NodeRef savedRoot = context->root;
    NodeRef savedCurrentPipeline = currentPipeline;
    NodeRef savedCurrentPass = currentPass;
    NodeRef savedCurrentModule = currentModule;
    bool savedInShaderStage = inShaderStage;
    ShaderStage savedCurrentShaderStage = currentShaderStage;
    bool savedParsingEmbeddedModule = parsingEmbeddedModule;
    u32 savedSubmoduleParentFilterHash = submoduleParentFilterHash;
    std::string savedSourceName = currentSourceName;

    TokenStream submoduleStream;
    submoduleStream.Init(arena, persistentSource, sourceLength);
    Lexer submoduleLexer(std::string(persistentSource, sourceLength), submoduleStream);
    submoduleLexer.Tokenize();
    lexer = &submoduleLexer;
    stream = &submoduleStream;
    hasLookahead = false;
    has3TokenLookahead = false;
    lookahead = INVALID_TOKEN;
    lookahead3 = INVALID_TOKEN;
    parsingEmbeddedModule = false;
    submoduleParentFilterHash = parentFilterHash;
    currentSourceName = sourceName ? sourceName : "";
    ast->SetSourceText(ast->InternSourceFile(currentSourceName.c_str()), persistentSource,
                       static_cast<u32>(sourceLength));

    bool success = false;
    current = 0;
    previous = 0;

    while (!Check(TokenType::EOF_TOKEN)) {
        ProgressGuard _pg_(this);
        if (Match(TokenType::SUBMODULE)) {
            NodeRef moduleNode = ParseSubmodule();
            if (moduleNode.IsValid()) {
                success = true;
            }
        } else if (Check(TokenType::MODULE) || Check(TokenType::PIPELINE)) {
            SkipBracedDeclaration(false);
        } else {
            Advance();
        }
        panicMode = false;
    }

    current = savedCurrent;
    previous = savedPrevious;
    lexer = savedLexer;
    stream = savedStream;
    hasLookahead = savedHasLookahead;
    lookahead = savedLookahead;
    has3TokenLookahead = savedHas3TokenLookahead;
    lookahead3 = savedLookahead3;
    symbolTable.inModuleScope = savedInModuleScope;
    symbolTable.currentModuleIndex = savedCurrentModuleIdx;
    context->root = savedRoot;
    currentPipeline = savedCurrentPipeline;
    currentPass = savedCurrentPass;
    currentModule = savedCurrentModule;
    inShaderStage = savedInShaderStage;
    currentShaderStage = savedCurrentShaderStage;
    parsingEmbeddedModule = savedParsingEmbeddedModule;
    submoduleParentFilterHash = savedSubmoduleParentFilterHash;
    currentSourceName = std::move(savedSourceName);

    return success;
}

bool Parser::RegisterModuleFromSource(const std::string& moduleName,
                                      const char* source,
                                      size_t sourceLength,
                                      const char* sourceName) {
    if (moduleName.empty() || source == nullptr) {
        return false;
    }

    u32 moduleHash = Utils::HashStr(moduleName.c_str());
    u32 existingIdx = SymbolTable::FindModuleByHash(&symbolTable, moduleHash);
    if (existingIdx != INVALID_INDEX) {
        return true;
    }

    // Copy source into arena so it lives as long as AST
    // ArenaStrings store sourceOffset values into the lexer's source buffer,
    // so we need the source to persist after this function returns
    char* persistentSource = (char*)arena->Allocate(sourceLength + 1, 1);
    if (!persistentSource) {
        return false;
    }
    memcpy(persistentSource, source, sourceLength);
    persistentSource[sourceLength] = '\0';

    // Save current parser state
    TokenRef savedCurrent = current;
    TokenRef savedPrevious = previous;
    Lexer* savedLexer = lexer;
    TokenStream* savedStream = stream;
    bool savedHasLookahead = hasLookahead;
    TokenRef savedLookahead = lookahead;
    bool savedHas3TokenLookahead = has3TokenLookahead;
    TokenRef savedLookahead3 = lookahead3;
    bool savedInModuleScope = symbolTable.inModuleScope;
    u32 savedCurrentModuleIdx = symbolTable.currentModuleIndex;
    NodeRef savedRoot = context->root;
    NodeRef savedCurrentPipeline = currentPipeline;
    NodeRef savedCurrentPass = currentPass;
    NodeRef savedCurrentModule = currentModule;
    bool savedInShaderStage = inShaderStage;
    ShaderStage savedCurrentShaderStage = currentShaderStage;
    bool savedParsingEmbeddedModule = parsingEmbeddedModule;
    std::string savedSourceName = currentSourceName;

    // Create new TokenStream and lexer for arena-persistent module source
    TokenStream moduleStream;
    moduleStream.Init(arena, persistentSource, sourceLength);
    Lexer moduleLexer(std::string(persistentSource, sourceLength), moduleStream);
    moduleLexer.Tokenize();  // Must tokenize before parsing!
    lexer = &moduleLexer;
    stream = &moduleStream;
    hasLookahead = false;
    has3TokenLookahead = false;
    lookahead = INVALID_TOKEN;
    lookahead3 = INVALID_TOKEN;
    parsingEmbeddedModule =
        sourceName && strncmp(sourceName, "stdlib://", 9) == 0;
    currentSourceName = sourceName ? sourceName : "";
    ast->SetSourceText(ast->InternSourceFile(currentSourceName.c_str()), persistentSource,
                       static_cast<u32>(sourceLength));

    bool success = false;
    current = 0;
    previous = 0;

    // First collect modules from this source, so submodules in the same file
    // can extend a parent declared later in the file.
    while (!Check(TokenType::EOF_TOKEN)) {
        ProgressGuard _pg_(this);
        if (Match(TokenType::MODULE)) {
            NodeRef moduleNode = ParseModule();
            if (moduleNode.IsValid()) {
                const ModuleNodeData& moduleData = ast->GetModule(moduleNode);
                u32 parsedModuleIdx = SymbolTable::FindModuleByHash(&symbolTable,
                    moduleData.name.nameHash);
                if (parsedModuleIdx != INVALID_INDEX && parsedModuleIdx < symbolTable.modules.count) {
                    symbolTable.modules[parsedModuleIdx].sourcePtr = persistentSource;
                    symbolTable.modules[parsedModuleIdx].sourceLength = static_cast<u32>(sourceLength);
                }
                if (moduleData.name.nameHash == moduleHash) {
                    success = true;
                }
            }
        } else if (Check(TokenType::SUBMODULE) || Check(TokenType::PIPELINE)) {
            SkipBracedDeclaration(false);
        } else {
            Advance();
        }
        panicMode = false;
    }

    current = 0;
    previous = 0;
    hasLookahead = false;
    has3TokenLookahead = false;
    lookahead = INVALID_TOKEN;
    lookahead3 = INVALID_TOKEN;
    currentPipeline = NodeRef::Null();
    currentPass = NodeRef::Null();
    currentModule = NodeRef::Null();
    inShaderStage = false;

    // Then fold submodules into any parent modules loaded above or already
    // present in the parser's symbol table.
    while (!Check(TokenType::EOF_TOKEN)) {
        ProgressGuard _pg_(this);
        if (Match(TokenType::SUBMODULE)) {
            (void)ParseSubmodule();
        } else if (Check(TokenType::MODULE) || Check(TokenType::PIPELINE)) {
            SkipBracedDeclaration(false);
        } else {
            Advance();
        }
        panicMode = false;
    }

    // Restore parser state
    current = savedCurrent;
    previous = savedPrevious;
    lexer = savedLexer;
    stream = savedStream;
    hasLookahead = savedHasLookahead;
    lookahead = savedLookahead;
    has3TokenLookahead = savedHas3TokenLookahead;
    lookahead3 = savedLookahead3;
    symbolTable.inModuleScope = savedInModuleScope;
    symbolTable.currentModuleIndex = savedCurrentModuleIdx;
    context->root = savedRoot;
    currentPipeline = savedCurrentPipeline;
    currentPass = savedCurrentPass;
    currentModule = savedCurrentModule;
    inShaderStage = savedInShaderStage;
    currentShaderStage = savedCurrentShaderStage;
    parsingEmbeddedModule = savedParsingEmbeddedModule;
    currentSourceName = std::move(savedSourceName);

    return success;
}

//==============================================================================
// Function parsing
//==============================================================================

namespace {
enum FunctionExit : u32 {
    FunctionFallsThrough = 1, FunctionReturnsValue = 2,
    FunctionReturnsWithoutValue = 4, FunctionBreaks = 8, FunctionContinues = 16,
    FunctionDiscards = 32
};

bool GetLiteralCondition(const AST* ast, NodeRef condition, bool& truth) {
    if (condition.Type() != ASTNodeType::LITERAL) return false;
    const auto& value = ast->GetLiteral(condition).value;
    switch (value.type) {
    case LiteralValue::BOOL: truth = value.boolValue; return true;
    case LiteralValue::INT: truth = value.intValue != 0; return true;
    case LiteralValue::UINT: truth = value.uintValue != 0; return true;
    case LiteralValue::FLOAT: truth = value.floatValue != 0.0f; return true;
    default: return false;
    }
}

u32 AnalyzeFunctionExits(const AST* ast, NodeRef node, u32 loopDepth = 0) {
    if (node.IsNull()) return FunctionFallsThrough;
    switch (node.Type()) {
    case ASTNodeType::RETURN:
        return ast->GetAssignment(node).value.IsNull() ? FunctionReturnsWithoutValue : FunctionReturnsValue;
    case ASTNodeType::DISCARD_STATEMENT: return FunctionDiscards;
    case ASTNodeType::BREAK_STATEMENT: return FunctionBreaks;
    case ASTNodeType::SKIP_STATEMENT: return FunctionContinues;
    case ASTNodeType::BLOCK: {
        u32 exits = FunctionFallsThrough;
        const auto& statements = ast->GetBlock(node).statements;
        for (u32 i = 0; i < statements.count; ++i) {
            NodeRef statement = statements[i];
            if (!(exits & FunctionFallsThrough)) break;
            exits = (exits & ~FunctionFallsThrough) | AnalyzeFunctionExits(ast, statement, loopDepth);
        }
        return exits;
    }
    case ASTNodeType::IF_STATEMENT: {
        const auto& statements = ast->GetBlock(node).statements;
        if (statements.count < 2) return FunctionFallsThrough;
        u32 yes = AnalyzeFunctionExits(ast, statements[1], loopDepth);
        u32 no = statements.count > 2 ? AnalyzeFunctionExits(ast, statements[2], loopDepth) : FunctionFallsThrough;
        bool truth;
        if (GetLiteralCondition(ast, statements[0], truth)) return truth ? yes : no;
        return yes | no;
    }
    case ASTNodeType::SWITCH: {
        const auto& sw = ast->GetSwitch(node);
        u32 exits = 0;
        bool hasDefault = false;
        for (u32 i = 0; i < sw.cases.count; ++i) {
            NodeRef armRef = sw.cases[i];
            const auto& arm = ast->GetSwitchCase(armRef);
            hasDefault |= arm.isDefault;
            exits |= AnalyzeFunctionExits(ast, arm.body, loopDepth);
        }
        if (sw.defaultCase.IsValid()) {
            hasDefault = true;
            exits |= AnalyzeFunctionExits(ast, ast->GetSwitchCase(sw.defaultCase).body, loopDepth);
        }
        if (!hasDefault && !sw.isExhaustive) exits |= FunctionFallsThrough;
        if (!loopDepth && (exits & FunctionBreaks))
            exits = (exits & ~FunctionBreaks) | FunctionFallsThrough;
        return exits;
    }
    case ASTNodeType::FOR_CSTYLE: {
        const auto& loop = ast->GetForCStyle(node);
        bool infinite = loop.condition.IsNull();
        bool truth;
        if (GetLiteralCondition(ast, loop.condition, truth)) {
            if (!truth) return FunctionFallsThrough;
            infinite = true;
        }
        u32 exits = AnalyzeFunctionExits(ast, loop.body, loopDepth + 1);
        return (exits & (FunctionReturnsValue | FunctionReturnsWithoutValue | FunctionDiscards)) |
               ((!infinite || (exits & FunctionBreaks)) ? FunctionFallsThrough : 0);
    }
    case ASTNodeType::LOOP: {
        const auto& loop = ast->GetLoop(node);
        u32 exits = AnalyzeFunctionExits(ast, loop.body, loopDepth + 1);
        bool definitelyRuns = loop.count.IsNull();
        if (loop.count.Type() == ASTNodeType::LITERAL) {
            const auto& value = ast->GetLiteral(loop.count).value;
            definitelyRuns = (value.type == LiteralValue::INT && value.intValue > 0) ||
                             (value.type == LiteralValue::UINT && value.uintValue > 0);
        }
        bool canFinish = !loop.count.IsNull() || !loop.untilCondition.IsNull() || (exits & FunctionBreaks);
        if (definitelyRuns && !(exits & (FunctionFallsThrough | FunctionBreaks | FunctionContinues))) canFinish = false;
        return (exits & (FunctionReturnsValue | FunctionReturnsWithoutValue | FunctionDiscards)) |
               (canFinish ? FunctionFallsThrough : 0);
    }
    case ASTNodeType::FOR_RANGE:
        return FunctionFallsThrough | (AnalyzeFunctionExits(ast, ast->GetForRange(node).body, loopDepth + 1) &
            (FunctionReturnsValue | FunctionReturnsWithoutValue | FunctionDiscards));
    case ASTNodeType::FOR_COLLECTION:
        return FunctionFallsThrough | (AnalyzeFunctionExits(ast, ast->GetForCollection(node).body, loopDepth + 1) &
            (FunctionReturnsValue | FunctionReturnsWithoutValue | FunctionDiscards));
    default: return FunctionFallsThrough;
    }
}
} // namespace

void Parser::ValidateEnumPattern(NodeRef body, const EnumData& patternEnum) {
    const PatternMatchData& match = ast->GetPatternMatch(body);
    std::vector<bool> covered(patternEnum.variants.count, false);
    bool hasDefault = false;
    for (u32 a = 0; a < match.arms.count; ++a) {
        const PatternMatchData& arm = ast->GetPatternMatch(match.arms[a]);
        if (hasDefault) Error("Pattern arms after default are unreachable");
        if (arm.isDefault) {
            hasDefault = true;
        } else {
            u32 variant = patternEnum.variants.count;
            for (u32 v = 0; v < patternEnum.variants.count; ++v) {
                if (patternEnum.variants[v].name.nameHash == arm.variantHash) { variant = v; break; }
            }
            if (variant == patternEnum.variants.count) {
                Error("Unknown enum variant in pattern arm");
            } else {
                if (covered[variant]) Error("Duplicate enum variant in pattern arms");
                covered[variant] = true;
                if (arm.bindings.count != 0 && arm.bindings.count != patternEnum.variants[variant].associatedTypes.count)
                    Error("Pattern binding count does not match enum variant payload");
            }
        }
        if (arm.body.Type() == ASTNodeType::BLOCK) {
            u32 exits = AnalyzeFunctionExits(ast, arm.body);
            if ((exits & FunctionReturnsWithoutValue) ||
                ((exits & FunctionFallsThrough) && ast->GetBlock(arm.body).PatternArmResult().IsNull()))
                Error("Pattern arm must return a value on every path");
        }
    }
    if (!hasDefault && std::find(covered.begin(), covered.end(), false) != covered.end())
        Error("Pattern function must cover every enum variant or provide default");
}

void Parser::ValidateFunctionReturns(NodeRef function) {
    const FunctionDeclData& parsedFunction = ast->GetFunction(function);
    if (parsedFunction.body.Type() == ASTNodeType::BLOCK &&
        parsedFunction.returnType == CoreType::VOID &&
        (AnalyzeFunctionExits(ast, parsedFunction.body) & FunctionReturnsValue)) {
        Error("Void function cannot return a value");
    }
    if (parsedFunction.body.Type() == ASTNodeType::BLOCK &&
        parsedFunction.returnType != CoreType::VOID && parsedFunction.returnType != CoreType::INVALID &&
        (AnalyzeFunctionExits(ast, parsedFunction.body) &
         (FunctionFallsThrough | FunctionReturnsWithoutValue))) {
        Error("Non-void function must return a value on every reachable path");
    }
}

NodeRef Parser::ParseFunction(bool isEval) {
    TokenRef declToken = current;  // Function name token; a doc block precedes it

    // Get function name
    if (Check(TokenType::IDENTIFIER) || CheckMask(TokenMasks::CORE_TYPES)) {
        Advance();
    } else {
        Error("Expected function name");
        return NodeRef::Null();
    }
    std::string functionName(stream->GetValue(previous));
    if (StdLib::IntrinsicLookup::Find(Utils::HashStr(functionName.c_str()))) {
        ErrorAtPrevious("Function name '" + functionName +
                        "' is reserved for a built-in intrinsic; rename the function");
    }
    SourceLocation loc = getLocation(stream->GetOffset(previous));
    u32 line = loc.line;
    u32 col = loc.column;

    Consume(TokenType::DOUBLE_COLON, "Expected '::' after function name");

    // Create function node with temporary return type
    NodeRef function = ASTFactory::MakeFunction(ast, functionName, CoreType::FLOAT, line, col);
    AttachDocComment(function, declToken);

    // Parse parameters
    Consume(TokenType::LEFT_PAREN, "Expected '(' after '::'");
    ParseFunctionParameters(function, isEval ? EVAL_POINTER_PARAMETER_ERROR : nullptr);
    Consume(TokenType::RIGHT_PAREN, "Expected ')' after parameters");

    // Parse return type
    Consume(TokenType::ARROW, "Expected '->' after parameters");

    {
        const SourceLocation returnTypeLoc = getLocation(stream->GetOffset(current));
        ast->GetFunction(function).returnTypePosition =
            AST::PackPosition(returnTypeLoc.line, returnTypeLoc.column);
    }

    // Check all possible return types
    std::string customReturnTypeName;
    if (Check(TokenType::IDENTIFIER)) {
        // Custom type return (struct name)
        Advance();
        std::string returnTypeName(stream->GetValue(previous));

        // Check for module-qualified type: Module::Type
        if (Match(TokenType::DOUBLE_COLON)) {
            Consume(TokenType::IDENTIFIER, "Expected type name after '::'");
            RecordTypeQualifierBeforeTypeName();
            customReturnTypeName = CanonicalizeModuleQualifiedName(
                returnTypeName, std::string(stream->GetValue(previous)));
        } else {
            customReturnTypeName = returnTypeName;
        }
        ast->GetFunction(function).returnTypeNameHash =
            ArenaString::MakeHashOnly(customReturnTypeName).nameHash;
        TypeInfo resolved = ResolveType(customReturnTypeName);
        if (resolved.coreType != CoreType::INVALID) {
            ast->GetFunction(function).returnType = resolved.coreType;
            ast->GetFunction(function).returnTypeHash = resolved.customTypeHash;
        } else {
            ast->GetFunction(function).returnType = CoreType::CUSTOM;
            ast->GetFunction(function).returnTypeHash =
                Utils::HashStr(customReturnTypeName.c_str());
        }
    } else if (MatchMask(TokenMasks::CORE_TYPES)) {
        ast->GetFunction(function).returnType = TokenTypeToReturnType(static_cast<TokenType>(stream->GetType(previous)));
        ast->GetFunction(function).returnTypeHash = 0;
    } else if (Match(TokenType::VOID)) {
        ast->GetFunction(function).returnType = CoreType::VOID;
        ast->GetFunction(function).returnTypeHash = 0;
    } else if (Match(TokenType::VERTEX_FUNCTION)) {
        ast->GetFunction(function).returnType = CoreType::VERTEX_FUNCTION;
        ast->GetFunction(function).returnTypeHash = 0;
    } else if (Match(TokenType::FRAGMENT_FUNCTION)) {
        ast->GetFunction(function).returnType = CoreType::FRAGMENT_FUNCTION;
        ast->GetFunction(function).returnTypeHash = 0;
    } else if (Match(TokenType::COMPUTE_FUNCTION)) {
        ast->GetFunction(function).returnType = CoreType::COMPUTE_FUNCTION;
        ast->GetFunction(function).returnTypeHash = 0;
    } else if (Match(TokenType::PASS_BLOCK)) {
        ast->GetFunction(function).returnType = CoreType::PASS_BLOCK;
        ast->GetFunction(function).returnTypeHash = 0;
    } else {
        Error("Expected valid return type after '->'");
        return NodeRef::Null();
    }
    RejectPointerReturnType();

    const FunctionDeclData& decl = ast->GetFunction(function);

    // Check if any parameter uses a constraint type (making this a generic function)
    std::vector<TypeMask> constraintMasks;
    std::vector<bool> isConstrained;
    bool isGenericFunction = CheckForConstrainedParams(&symbolTable, decl.parameters,
                                                        constraintMasks, isConstrained);

    // Check if return type is also a constraint
    ArenaString returnTypeName = customReturnTypeName.empty()
        ? ArenaString::MakeHashOnly("")
        : ArenaString::MakeHashOnly(customReturnTypeName);
    TypeMask returnConstraint = 0;
    s32 returnMatchesParam = -1;

    if (!customReturnTypeName.empty()) {
        returnConstraint = SymbolTable::LookupConstraint(&symbolTable, returnTypeName);
        if (returnConstraint != 0) {
            // Return type is a constraint - check if it matches a parameter's constraint
            returnMatchesParam = FindMatchingParamForReturn(decl.parameters, returnTypeName, isConstrained);
            isGenericFunction = true;
        }
    }

    if (isGenericFunction) {
        // Register as a generic function template
        // Generic functions are not added as regular symbols - they're templates
        FillGenericFunctionData(&symbolTable, arena, decl, function,
                                constraintMasks, isConstrained,
                                returnTypeName, returnConstraint, returnMatchesParam);
    } else {
        // Regular function - add to symbol table as before
        std::vector<OverloadTypeMask> paramMasks;
        BuildParamMasks(decl, paramMasks);
        u64 signatureKey = HashOverloadSignature(paramMasks.data(), static_cast<u32>(paramMasks.size()));

        // Only add unqualified function symbol when NOT in module scope
        // Module functions get their qualified name added by AddModuleFunction() after parsing
        if (!symbolTable.inModuleScope) {
            if (HasDuplicateFunctionSignature(&symbolTable, decl.name, paramMasks, NamespaceKind::GLOBAL,
                    INVALID_INDEX, signatureKey)) {
                Error("Function overload already declared");
                return NodeRef::Null();
            }

            Symbol* sym = SymbolTable::AddSymbol(&symbolTable, decl.name, SymbolKind::FUNCTION);
            if (!sym) {
                Error("Function already declared");
                return NodeRef::Null();
            }
            FillFunctionData(&symbolTable, arena, decl, function, paramMasks, signatureKey, sym->index);
        }
    }

    SymbolTable::EnterScope(&symbolTable);

    // The body indexes a multi-dimensional parameter like a local array.
    {
        const FunctionDeclData& fn = ast->GetFunction(function);
        for (u32 i = 0; i < fn.parameters.count && i < fn.parameterArraySizes.count; i++) {
            const ArenaArray<u32>& sizes = fn.parameterArraySizes[i];
            BindArrayShape(fn.parameters[i].first.nameHash,
                           std::vector<u32>(sizes.data, sizes.data + sizes.count));
        }
    }

    // Parse function body
    Consume(TokenType::LEFT_BRACE, "Expected '{' before function body");

    // Check if this is a shader block function
    if (ast->GetFunction(function).returnType == CoreType::VERTEX_FUNCTION ||
        ast->GetFunction(function).returnType == CoreType::FRAGMENT_FUNCTION ||
        ast->GetFunction(function).returnType == CoreType::COMPUTE_FUNCTION ||
        ast->GetFunction(function).returnType == CoreType::PASS_BLOCK) {

        // For shader block functions, we expect a shader stage inside
        if (ast->GetFunction(function).returnType == CoreType::VERTEX_FUNCTION) {
            if (!Match(TokenType::VERTEX)) {
                Error("Expected 'vertex' block in vertex_function");
                SymbolTable::ExitScope(&symbolTable);
                return NodeRef::Null();
            }
            ast->GetFunction(function).body = ParseShaderStage(ASTNodeType::VERTEX_STAGE);
        } else if (ast->GetFunction(function).returnType == CoreType::FRAGMENT_FUNCTION) {
            if (!Match(TokenType::FRAGMENT)) {
                Error("Expected 'fragment' block in fragment_function");
                SymbolTable::ExitScope(&symbolTable);
                return NodeRef::Null();
            }
            ast->GetFunction(function).body = ParseShaderStage(ASTNodeType::FRAGMENT_STAGE);
        } else if (ast->GetFunction(function).returnType == CoreType::PASS_BLOCK) {
            if (!Match(TokenType::PASS)) {
                Error("Expected 'pass' block in pass_block function");
                u32 depth = 1;
                while (depth > 0 && !Check(TokenType::EOF_TOKEN)) {
                    if (Match(TokenType::LEFT_BRACE)) {
                        depth++;
                    } else if (Match(TokenType::RIGHT_BRACE)) {
                        depth--;
                    } else {
                        Advance();
                    }
                }
                SymbolTable::ExitScope(&symbolTable);
                return NodeRef::Null();
            }
            SourceLocation ploc = getLocation(stream->GetOffset(previous));
            ast->GetFunction(function).body = ASTFactory::MakePass(ast, "", ploc.line, ploc.column);
            NodeRef oldPass = currentPass;
            currentPass = ast->GetFunction(function).body;
            SymbolTable::EnterScope(&symbolTable);
            Consume(TokenType::LEFT_BRACE, "Expected '{' after pass in pass_block function");
            ParsePassBody(ast->GetFunction(function).body);
            if (Consume(TokenType::RIGHT_BRACE, "Expected '}' after pass block")) {
                MarkNodeEndAtPreviousToken(ast->GetFunction(function).body);
            }
            SymbolTable::ExitScope(&symbolTable);
            currentPass = oldPass;
        } else if (ast->GetFunction(function).returnType == CoreType::COMPUTE_FUNCTION) {
            // For compute functions, parse the compute body
            SourceLocation cloc = getLocation(stream->GetOffset(current));
            ast->GetFunction(function).body = ASTFactory::MakeShaderStage(ast, ASTNodeType::COMPUTE_STAGE, NodeRef::Null(), cloc.line, cloc.column);
            ParseComputeBody(ast->GetFunction(function).body);
        }

        if (Consume(TokenType::RIGHT_BRACE, "Expected '}' after function body")) {
            NodeRef body = ast->GetFunction(function).body;
            if (body.IsValid() && body.Type() == ASTNodeType::COMPUTE_STAGE &&
                ast->GetEndLine(body) == 0) {
                MarkNodeEndAtPreviousToken(body);
                NodeRef computeBody = ast->GetShaderStage(body).body;
                if (computeBody.IsValid() && ast->GetEndLine(computeBody) == 0) {
                    MarkNodeEndAtPreviousToken(computeBody);
                }
            }
            MarkNodeEndAtPreviousToken(function);
        }
    } else {
        // Check if this is a type pattern match body (for generic functions)
        // Syntax: type: expression  (e.g., float2: v * 2.0)
        bool isTypePatternBody = false;
        if (isGenericFunction) {
            // Look ahead: if we see CORE_TYPE followed by COLON, it's a type pattern
            if (CheckMask(TokenMasks::CORE_TYPES)) {
                TokenRef nextTok = PeekNext();
                if (stream->GetType(nextTok) == static_cast<u8>(TokenType::COLON)) {
                    isTypePatternBody = true;
                }
            } else if (Check(TokenType::DEFAULT)) {
                TokenRef nextTok = PeekNext();
                if (stream->GetType(nextTok) == static_cast<u8>(TokenType::COLON)) {
                    isTypePatternBody = true;
                }
            }
        }

        NodeRef enumScrutinee = NodeRef::Null();
        const EnumData* patternEnum = nullptr;
        if (!isGenericFunction) {
            const FunctionDeclData& fn = ast->GetFunction(function);
            for (u32 p = 0; p < fn.parameters.count; ++p) {
                const EnumData* enumData = SymbolTable::ResolveEnumDataByHash(
                    &symbolTable, SymbolTable::ResolveTypeAliasHash(&symbolTable, fn.parameters[p].second.nameHash));
                if (!enumData) continue;
                bool startsArm = Check(TokenType::DEFAULT) &&
                    stream->GetType(PeekNext()) == static_cast<u8>(TokenType::COLON);
                if (Check(TokenType::IDENTIFIER)) {
                    TokenType nextType = static_cast<TokenType>(stream->GetType(PeekNext()));
                    if (nextType == TokenType::COLON || nextType == TokenType::LEFT_PAREN) {
                        u32 variantHash = Utils::HashStr(std::string(stream->GetValue(current)).c_str());
                        for (u32 v = 0; v < enumData->variants.count; ++v) {
                            startsArm |= enumData->variants[v].name.nameHash == variantHash;
                        }
                    }
                }
                if (startsArm) {
                    enumScrutinee = ASTFactory::MakeIdentifier(ast, fn.parameters[p].first, line, col);
                    patternEnum = enumData;
                }
                break; // Implicit arm bodies dispatch on the first enum parameter.
            }
        }

        if (enumScrutinee.IsValid()) {
            NodeRef body = ParsePatternMatch(enumScrutinee);
            ast->GetFunction(function).body = body;
            ValidateEnumPattern(body, *patternEnum);
            if (body.IsValid() && ast->GetEndLine(body) != 0) MarkNodeEndAtPreviousToken(function);
        } else if (isTypePatternBody) {
            NodeRef body = ParseTypePatternMatch();
            ast->GetFunction(function).body = body;
            if (Consume(TokenType::RIGHT_BRACE, "Expected '}' after type pattern match")) {
                MarkNodeEndAtPreviousToken(body);
                MarkNodeEndAtPreviousToken(function);
            }
        } else {
            // Regular function with statements
            NodeRef body = ParseBlock(false);
            ast->GetFunction(function).body = body;
            if (body.IsValid() && ast->GetEndLine(body) != 0) {
                MarkNodeEndAtPreviousToken(function);
            }
        }
    }

    ValidateFunctionReturns(function);
    SymbolTable::ExitScope(&symbolTable);

    return function;
}

// A returned pointer could only point at the callee's own locals, which end
// with the call.
void Parser::RejectPointerReturnType() {
    if (!Check(TokenType::BITWISE_XOR)) return;
    ReportRecoveredError(current, "Functions cannot return pointers; take a pointer "
                                  "parameter (`Type^ out`) and write the result through it");
    while (Match(TokenType::BITWISE_XOR)) {}
}

// Reports an unsupported but well-formed declaration without entering panic
// mode, so parsing continues and later declarations can still report errors.
void Parser::ReportRecoveredError(TokenRef token, const char* message) {
    const bool wasInPanicMode = panicMode;
    ErrorAt(token, message);
    panicMode = wasInPanicMode;
}

void Parser::ParseFunctionParameters(NodeRef function, const char* pointerError) {
    if (Check(TokenType::RIGHT_PAREN)) return;
    do {
        std::string paramName;
        std::string paramType;
        ParameterSourcePositions positions;
        ArenaArray<u32> arraySizes{};
        SourceLocation typeLoc = getLocation(stream->GetOffset(current));

        // Both Type name and name: Type share the same type/suffix parser.
        if ((Check(TokenType::IDENTIFIER) || IsKeywordNameToken(CurrentTokenType())) &&
            stream->GetType(PeekNext()) == TokenType::COLON) {
            ConsumeDeclarationName("parameter", "Expected parameter name");
            paramName = std::string(stream->GetValue(previous));
            positions.namePosition = AST::PackPosition(typeLoc.line, typeLoc.column);
            Advance(); // ':'
            typeLoc = getLocation(stream->GetOffset(current));
        }
        positions.typePosition = AST::PackPosition(typeLoc.line, typeLoc.column);
        bool isHandleType = false;
        if (MatchMask(TokenMasks::CORE_TYPES)) {
            paramType = std::string(stream->GetValue(previous));
        } else if (Match(TokenType::TEXTURE2D) || Match(TokenType::TEXTURE3D) ||
                   Match(TokenType::TEXTURECUBE) || Match(TokenType::TEXTURE2DARRAY) ||
                   Match(TokenType::SAMPLER)) {
            paramType = std::string(stream->GetValue(previous));
            isHandleType = true;
        } else if (Match(TokenType::IDENTIFIER)) {
            paramType = std::string(stream->GetValue(previous));
            if (Match(TokenType::DOUBLE_COLON)) {
                if (!Consume(TokenType::IDENTIFIER, "Expected type name after '::'")) return;
                RecordTypeQualifierBeforeTypeName();
                paramType = CanonicalizeModuleQualifiedName(
                    paramType, std::string(stream->GetValue(previous)));
            }
        } else {
            Error("Expected parameter type");
            return;
        }
        // `Type^ name` passes a pointer to the caller's variable. Only
        // single-level pointers to non-handle values are allowed, matching
        // what a local `Type^` can point at.
        bool isPointer = false;
        if (Match(TokenType::BITWISE_XOR)) {
            isPointer = true;
            if (pointerError) {
                ReportRecoveredError(previous, pointerError);
            } else if (isHandleType) {
                ReportRecoveredError(previous, "Pointer parameters cannot point to textures "
                                               "or samplers; pass the handle by value");
            } else if (Check(TokenType::BITWISE_XOR)) {
                ReportRecoveredError(current, "Pointer-to-pointer parameters are not supported");
            }
            while (Match(TokenType::BITWISE_XOR)) {}
        }
        u32 totalSize = 1;
        while (Match(TokenType::LEFT_BRACKET)) {
            u32 size = 0;
            if (!ParseArraySizeValue(&size) ||
                !Consume(TokenType::RIGHT_BRACKET, "Expected ']' after array size")) return;
            if (arraySizes.count == UINT8_MAX || totalSize > MAX_ARRAY_SIZE / size) {
                Error("Invalid array size. Max 256k elements");
                return;
            }
            totalSize *= size;
            arraySizes.Push(arena, size);
        }
        if (isPointer && arraySizes.count > 0) {
            ReportRecoveredError(previous, "Arrays of pointers are not supported as parameters");
        }
        if (arraySizes.count > 0 && Check(TokenType::BITWISE_XOR)) {
            ReportRecoveredError(current, "Pointers to whole arrays are not supported; pass a "
                                          "pointer to an element (`^values[i]`) or wrap the "
                                          "array in a struct");
            while (Match(TokenType::BITWISE_XOR)) {}
        }
        if (paramName.empty() &&
            (Check(TokenType::IDENTIFIER) || IsKeywordNameToken(CurrentTokenType()))) {
            ConsumeDeclarationName("parameter", "Expected parameter name");
            paramName = std::string(stream->GetValue(previous));
            const SourceLocation loc = getLocation(stream->GetOffset(previous));
            positions.namePosition = AST::PackPosition(loc.line, loc.column);
        }
        if (!paramName.empty()) {
            u32 newParamHash = ArenaString::MakeHashOnly(paramName).nameHash;
            const auto& existing = ast->GetFunction(function).parameters;
            for (u32 i = 0; i < existing.count; i++) {
                if (existing[i].first.nameHash == newParamHash) {
                    Error("Duplicate parameter name in function declaration");
                    return;
                }
            }
        }
        auto& declaration = ast->GetFunction(function);
        declaration.parameters.Push(arena,
            std::make_pair(ArenaString::MakeHashOnly(paramName), ArenaString::MakeHashOnly(paramType)));
        declaration.parameterPositions.Push(arena, positions);
        declaration.parameterArraySizes.Push(arena, arraySizes);
        declaration.parameterIsPointer.Push(arena, isPointer);
    } while (Match(TokenType::COMMA) && !Check(TokenType::RIGHT_PAREN));
}

void Parser::ParseComputeBody(NodeRef compute) {
    // Parse the compute shader body - for now just parse statements into a block
    SourceLocation loc = getLocation(stream->GetOffset(current));
    NodeRef body = ASTFactory::MakeBlock(ast, loc.line, loc.column);

    while (!Check(TokenType::RIGHT_BRACE) && !Check(TokenType::EOF_TOKEN)) {
        ProgressGuard _pg_(this);
        NodeRef stmt = ParseStatement();
        if (stmt.IsValid()) {
            ast->GetBlock(body).statements.Push(arena, stmt);
        }
    }

    ast->GetShaderStage(compute).body = body;
}

void Parser::ParseFunctionsBlockBody(NodeRef block) {
    // Parse a block of function definitions
    while (!Check(TokenType::RIGHT_BRACE) && !Check(TokenType::EOF_TOKEN)) {
        ProgressGuard _pg_(this);
        if (IsFunctionDeclStart()) {
            NodeRef func = ParseFunction();
            if (func.IsValid()) {
                ast->GetBlock(block).statements.Push(arena, func);
            }
        } else {
            ErrorAtCurrent("Expected function definition");
            Advance();
        }
    }
}

} // namespace BWSL
