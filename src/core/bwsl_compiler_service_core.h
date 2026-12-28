#pragma once

#include "bwsl_spirv_tools.h"
#include "bwsl_spirv_backend.h"
#include "bwsl_ir_lowering.h"
#include "bwsl_ir_analysis.h"
#include "bwsl_cfg.h"
#include "bwsl_gl_names.h"
#include "bwsl_ssa.h"
#include "phases/optimization/bwsl_constant_propagation.h"
#include "phases/optimization/bwsl_split_structs.h"
#include "bwsl_parser_soa.h"
#include "bwsl_comptime_interpreter.h"
#include "bwsl_resource_reflection.h"
#include "bwsl_lexer.h"
#include "bwsl_arena.h"
#include "bwsl_render_config.h"
#include <algorithm>
#include <vector>
#include <string>
#include <unordered_map>
#include <functional>
#include <fstream>
#include <filesystem>
#include <cstdio>
#include <array>
#include <list>

namespace BWSL {

// ============================================================================
// Vertex Input Mode Configuration
// ============================================================================

enum class VertexInputMode : u8 {
    // One buffer per attribute (matches ModelData::attributeStreams from model_types.h)
    // Each attribute gets its own storage buffer binding
    SeparateBuffers,
    
    // Tightly packed streams of 32-bit components in a single buffer.
    // The second buffer contains a 4-byte aligned uint byte offset for
    // each stream, indexed by its declared location (including gaps).
    UnifiedWithOffsets,
};

// Configuration for vertex attribute pulling
struct VertexPullingConfig {
    VertexInputMode mode = VertexInputMode::SeparateBuffers;
    
    // Which attributes are active (bitmask from VertexAttributeType)
    // e.g., AttributeMask(POSITION) | AttributeMask(NORMAL) | AttributeMask(TEXCOORD)
    u16 attributeMask = 0;
    
    // Base binding index for attribute buffers
    // For SeparateBuffers: position at baseBinding, normal at baseBinding+1, etc.
    // For UnifiedWithOffsets: unified buffer at baseBinding, offset table at baseBinding+1
    u32 baseBufferBinding = 0;
    
    // Descriptor set for vertex buffers (Vulkan-style, maps to buffer index on Metal)
    u32 descriptorSet = 0;
};

// ============================================================================
// Target Backend Configuration
// ============================================================================

enum class TargetBackend : u8 {
    SPIRV,      // Raw SPIR-V (for Vulkan or further processing)
    Metal,      // Use spirv-cross to convert to MSL
    HLSL,       // Use spirv-cross to convert to HLSL (DX12)
    GLSL,       // Use spirv-cross to convert to GLSL (OpenGL/ES)
    PSSL,       // Use spirv-cross to convert to PSSL (PlayStation Shader Language)
};

struct CompilationConfig {
    TargetBackend targetBackend = TargetBackend::SPIRV;
    VertexPullingConfig vertexPulling;
    std::string shadesPath = "shaders/";

    // Shader stage to compile
    ShaderStage stage = ShaderStage::Vertex;

    // Debug options
    bool generateDebugInfo = false;
    bool preserveBindings = true;  // Keep original binding numbers through spirv-cross

    // Validation options
    bool validateSpirv = true;     // Validate generated SPIR-V

    // Which optimizations run (see bwsl_optimizations.h)
    OptimizationSet optimizations = Optimizations::Default();
};

// A request compiles the entire pass using the service's shader directory.
// The explicit mask overrides config.vertexPulling.attributeMask. The stage and
// shadesPath fields do not select a different program in this API.
inline std::string MakeVariantKey(const std::string& pipeline, const std::string& pass,
                                  u16 mask, const CompilationConfig& config) {
    // Preserve the familiar key for default variants. Only the numeric mask
    // has a fixed upper bound, pipeline and pass names must never be clipped.
    char suffix[8];
    std::snprintf(suffix, sizeof(suffix), ".0x%02X", static_cast<unsigned>(mask));
    std::string key;
    key.reserve(pipeline.size() + pass.size() + 32);
    key.append(pipeline).append(".").append(pass).append(suffix);
    static const CompilationConfig defaults;
    auto option = [&](const char* name, auto value, auto defaultValue) {
        if (value != defaultValue)
            key.append(name).append(std::to_string(static_cast<u64>(value)));
    };
    option(":target=", config.targetBackend, defaults.targetBackend);
    option(":mode=", config.vertexPulling.mode, defaults.vertexPulling.mode);
    option(":base=", config.vertexPulling.baseBufferBinding, defaults.vertexPulling.baseBufferBinding);
    option(":set=", config.vertexPulling.descriptorSet, defaults.vertexPulling.descriptorSet);
    option(":opt=", config.optimizations.enabled, defaults.optimizations.enabled);
    option(":validate=", config.validateSpirv, defaults.validateSpirv);
    option(":debug=", config.generateDebugInfo, defaults.generateDebugInfo);
    option(":preserve=", config.preserveBindings, defaults.preserveBindings);
    return key;
}

// ============================================================================
// SPIR-V Validation Utility
// ============================================================================

// Keep the stage parameter for source compatibility. It is not a filename.
inline std::string ValidateSpirvBinary(const std::vector<u32>& spirv, const std::string& = "") {
#ifdef USE_SPIRV_TOOLS_LIB
    return ToolCommon::ValidateSpirvInMemory(spirv);
#else
    ToolCommon::TemporarySpirv input;
    if (!input.Write(spirv)) return "Failed to write temp file for validation";
    auto result = ToolCommon::RunCommandWithStatus(
        "spirv-val " + ToolCommon::ShellQuote(input.Path()) + " 2>&1");
    if (!result.launched) return "Failed to run spirv-val";
    if (result.exitCode == 0) return {};
    if (!result.output.empty()) return result.output;
    return "spirv-val returned error code " + std::to_string(result.exitCode);
#endif
}

// ============================================================================
// Compiled Variant (Platform-Agnostic)
// ============================================================================

struct CompiledVariant {
    // Variant identification
    std::string variantKey;          // e.g., "Character.Forward.0xC7"
    std::string pipelineName;
    std::string passName;
    u32 attributeMask;
    
    // Compiled SPIR-V binary (platform-agnostic intermediate)
    std::vector<u32> vertexSpirv;
    std::vector<u32> fragmentSpirv;
    std::vector<u32> computeSpirv;
    u32 workgroupSizeX = 0;
    u32 workgroupSizeY = 0;
    u32 workgroupSizeZ = 0;
    
    // Generated source code (after spirv-cross, if requested)
    std::string vertexSource;        // MSL/HLSL/GLSL depending on target
    std::string fragmentSource;
    std::string computeSource;
    
    // Reflection data for resource binding
    struct ResourceBinding {
        std::string name;
        u32 set;
        u32 binding;
        u8 stages = 0;
        ResourceAccessMode access = ResourceAccessMode::ReadOnly;
        bool combinedSampledImage = false;
        bool separateImageSampler = false;
        std::string combinedWith;
        std::string defaultSamplerFor;
        std::vector<CombinedSamplerUniform> combinedSamplerUniforms;
        std::string builtin;
        u32 byteSize = 0;
        enum class Type { UniformBuffer, StorageBuffer, Texture, Sampler, StorageImage } type;
    };
    std::vector<ResourceBinding> resources;
    std::vector<ResourceBinding> hlslResources;
    
    // Vertex input layout (for validation/debugging)
    struct AttributeBinding {
        VertexAttributeType type;
        u32 binding;
        u32 location;
        u32 set = 0;
    };
    std::vector<AttributeBinding> attributeBindings;
    
    // Platform-specific handle (set by middleware after compilation)
    void* platformHandle = nullptr;
};

// ============================================================================
// Pipeline Shader Set (Caches all variants for a pipeline)
// ============================================================================

struct PipelineShaderSet {
    std::string pipelineName;
    std::string bwslPath;
    std::time_t lastModified;
    
    // Cached AST for this pipeline (avoid re-parsing)
    std::string cachedSource;
    std::unique_ptr<CompilationContext> cachedContext;
    std::unique_ptr<TokenStream> cachedTokens;
    std::unique_ptr<Lexer> cachedLexer;
    std::unique_ptr<Parser> cachedParser;
    bool astCached = false;
    u16 optionalAttributeMask = 0;
    std::unordered_map<u16, NodeRef> specializedPipelines;
    
    // Variant cache: key = "PassName.0xAttributeMask"
    std::unordered_map<std::string, CompiledVariant> variants;
};

// ============================================================================
// BWSL Compiler Service Core (Platform-Agnostic)
// ============================================================================

class BWSLCompilerServiceCore {
public:
    // ========================================================================
    // Initialization
    // ========================================================================
    
    void Initialize(const RenderConfig& config, size_t arenaSize = 32 * 1024 * 1024, const std::string& shadersPath = "shaders/") {
        Shutdown();
        renderConfig = &config;
        shaderPath_ = shadersPath;
        
        if (!std::filesystem::exists(shaderPath_)) {
            return;
        }
         
        // Scan for BWSL files matching pipeline names
        ScanForBWSLFiles();
    }
    
    void Shutdown() {
        recentVariants.clear();
        pipelineShaders.clear();
        renderConfig = nullptr;
    }
    
    // ========================================================================
    // Variant Compilation (Core API)
    // ========================================================================
    
    // Get or compile a variant for a specific attribute configuration
    // This is the main entry point - returns cached variant or compiles on demand
    CompiledVariant* GetOrCompileVariant(
        const std::string& pipelineName,
        const std::string& passName,
        u16 attributeMask,
        const CompilationConfig& config = CompilationConfig()
    ) {
        // Find pipeline shader set
        auto pipelineIt = pipelineShaders.find(pipelineName);
        if (pipelineIt == pipelineShaders.end()) {
            return nullptr;
        }
        
        const auto key = MakeVariantKey(pipelineName, passName, attributeMask, config);
        auto& shaderSet = pipelineIt->second;
        auto found = shaderSet.variants.find(key);
        CompiledVariant* variant = nullptr;
        if (found != shaderSet.variants.end()) {
            variant = &found->second;
        } else {
            CompilationConfig request = config;
            request.vertexPulling.attributeMask = attributeMask;
            variant = CompileVariant(shaderSet, passName, request, key);
        }
        if (variant) TrackVariantUsage(*variant, config);
        return variant;
    }

    // Extra mesh streams are allowed. Match the names declared by this pipeline
    // and use the exact same locations as lowering and vertex reflection.
    bool ResolveAttributeMask(const std::string& pipelineName,
                              const std::vector<std::string>& names, u16& outMask) {
        outMask = 0;
        auto found = pipelineShaders.find(pipelineName);
        if (found == pipelineShaders.end() || !EnsureASTCached(found->second)) return false;
        const auto& shader = found->second;
        const auto& context = *shader.cachedContext;
        const auto& attributes = context.ast.GetPipeline(context.root).attributes;
        for (u32 i = 0; i < attributes.count; ++i) {
            const auto& attr = context.ast.GetAttributeDecl(attributes[i]);
            const auto name = attr.name.isHashOnly() ? ReverseLookup::FindString(attr.name.nameHash)
                                                     : attr.name.view(shader.cachedSource.data());
            if (std::find(names.begin(), names.end(), name) != names.end())
                outMask |= static_cast<u16>(1u << attr.attributeIndex);
        }
        return true;
    }

    // Convenience overload using active attributes list
    CompiledVariant* GetOrCompileVariant(
        const std::string& pipelineName,
        const std::string& passName,
        const std::vector<VertexAttributeType>& activeAttributes,
        const CompilationConfig& config = CompilationConfig()
    ) {
        u16 mask = CalculateAttributeMask(activeAttributes);
        return GetOrCompileVariant(pipelineName, passName, mask, config);
    }
    
    // ========================================================================
    // Precompilation
    // ========================================================================
    
    // Precompile common variants based on usage patterns
    void PrecompileCommonVariants(const CompilationConfig& config = CompilationConfig()) {
        // Common attribute combinations
        const u8 commonMasks[] = {
            // Static meshes: position + normal + texcoord
            AttributeMask(VertexAttributeType::POSITION) | 
            AttributeMask(VertexAttributeType::NORMAL) | 
            AttributeMask(VertexAttributeType::TEXCOORD),
            
            // Static meshes with tangents (for normal mapping)
            AttributeMask(VertexAttributeType::POSITION) | 
            AttributeMask(VertexAttributeType::NORMAL) | 
            AttributeMask(VertexAttributeType::TEXCOORD) |
            AttributeMask(VertexAttributeType::TANGENT) |
            AttributeMask(VertexAttributeType::BITANGENT),
            
            // Animated meshes: full attribute set
            AttributeMask(VertexAttributeType::POSITION) | 
            AttributeMask(VertexAttributeType::NORMAL) | 
            AttributeMask(VertexAttributeType::TEXCOORD) |
            AttributeMask(VertexAttributeType::BONE_INDICES) |
            AttributeMask(VertexAttributeType::BONE_WEIGHTS),
        };
        
        for (auto& [pipelineName, shaderSet] : pipelineShaders) {
            // Get pass names from render config
            for (const auto& pass : renderConfig->passes) {
                if (pass.descriptor.pipelineName == pipelineName) {
                    if (!EnsureASTCached(shaderSet)) continue;
                    const auto& context = *shaderSet.cachedContext;
                    const NodeRef passRef = FindPass(context.ast, context.root, pass.name);
                    if (passRef.IsNull()) continue;
                    auto compile = [&](u16 mask) {
                        CompilationConfig variantConfig = config;
                        variantConfig.vertexPulling.attributeMask = mask;
                        const auto key = MakeVariantKey(pipelineName, pass.name, mask, variantConfig);
                        if (!shaderSet.variants.contains(key))
                            CompileVariant(shaderSet, pass.name, variantConfig, key);
                    };
                    if (!shaderSet.cachedContext->ast.GetPass(passRef).computeShader.IsNull())
                        compile(0);
                    else
                        for (u8 mask : commonMasks) compile(mask);
                }
            }
        }
    }
    
    // ========================================================================
    // Hot Reload Support
    // ========================================================================
    
    void HandleFileChange(const std::string& bwslPath) {
        for (auto& [pipelineName, shaderSet] : pipelineShaders) {
            if (shaderSet.bwslPath == bwslPath) {
                // Invalidate cached AST
                shaderSet.astCached = false;
                shaderSet.cachedParser.reset();
                shaderSet.cachedLexer.reset();
                shaderSet.cachedTokens.reset();
                shaderSet.cachedContext.reset();
                
                // Clear all variants
                shaderSet.variants.clear();
                
                // Recompile recently used variants
                RecompileRecentVariants(pipelineName);
                
                // Notify listeners
                if (onPipelineRecompiled) {
                    onPipelineRecompiled(pipelineName);
                }
                
                break;
            }
        }
    }
    
    // Callback for pipeline recompilation (used by middleware)
    std::function<void(const std::string& pipelineName)> onPipelineRecompiled;
    
    // ========================================================================
    // Accessors
    // ========================================================================
    
    const RenderConfig* GetRenderConfig() const { return renderConfig; }
    
    bool HasPipeline(const std::string& name) const {
        return pipelineShaders.find(name) != pipelineShaders.end();
    }
    
    std::vector<std::string> GetPipelineNames() const {
        std::vector<std::string> names;
        names.reserve(pipelineShaders.size());
        for (const auto& [name, _] : pipelineShaders) {
            names.push_back(name);
        }
        return names;
    }

private:
    const RenderConfig* renderConfig = nullptr;
    std::string shaderPath_;
    
    // Pipeline name -> shader set
    std::unordered_map<std::string, PipelineShaderSet> pipelineShaders;
    
    // Recent variant usage tracking (for hot reload)
    struct VariantUsage {
        std::string pipelineName;
        std::string passName;
        std::string key;
        CompilationConfig config;
    };
    std::list<VariantUsage> recentVariants;

    static u16 CalculateAttributeMask(const std::vector<VertexAttributeType>& attributes) {
        u16 mask = 0;
        for (auto attr : attributes) {
            mask |= AttributeMask(attr);
        }
        return mask;
    }
    
    void TrackVariantUsage(const CompiledVariant& variant, const CompilationConfig& config) {
        for (auto it = recentVariants.begin(); it != recentVariants.end(); ++it) {
            if (it->key == variant.variantKey && it->pipelineName == variant.pipelineName) {
                recentVariants.splice(recentVariants.begin(), recentVariants, it);
                return;
            }
        }
        recentVariants.push_front({variant.pipelineName, variant.passName, variant.variantKey, config});
        recentVariants.front().config.vertexPulling.attributeMask = variant.attributeMask;
        if (recentVariants.size() > 64) recentVariants.pop_back();
    }

    void RecompileRecentVariants(const std::string& pipelineName) {
        auto pipelineIt = pipelineShaders.find(pipelineName);
        if (pipelineIt == pipelineShaders.end()) return;
        for (const auto& usage : recentVariants) {
            if (usage.pipelineName == pipelineName)
                CompileVariant(pipelineIt->second, usage.passName, usage.config, usage.key);
        }
    }

    void ScanForBWSLFiles() {
        if (!std::filesystem::exists(shaderPath_)) {
            return;
        }
        
        for (const auto& entry : std::filesystem::directory_iterator(shaderPath_)) {
            if (entry.path().extension() == ".bwsl") {
                std::string filename = entry.path().stem().string();
                
                // Check if this matches a pipeline name in render config
                for (const auto& pass : renderConfig->passes) {
                    if (pass.descriptor.pipelineName == filename) {
                        PipelineShaderSet shaderSet;
                        shaderSet.pipelineName = filename;
                        shaderSet.bwslPath = entry.path().string();
                        shaderSet.lastModified = std::filesystem::last_write_time(entry.path()).time_since_epoch().count();
                        
                        pipelineShaders[filename] = std::move(shaderSet);
                        break;
                    }
                }
            }
        }
    }
    
    bool EnsureASTCached(PipelineShaderSet& shaderSet) {
        if (shaderSet.astCached) {
            return true;
        }
        
        // Read BWSL source
        std::ifstream file(shaderSet.bwslPath);
        if (!file.is_open()) {
            return false;
        }
        
        shaderSet.cachedSource.assign(std::istreambuf_iterator<char>(file),
                                      std::istreambuf_iterator<char>());
        file.close();
        
        // Create compilation context
        shaderSet.cachedContext = std::make_unique<CompilationContext>();
        
        // Create lexer and parser
        shaderSet.cachedTokens = std::make_unique<TokenStream>();
        shaderSet.cachedTokens->Init(&shaderSet.cachedContext->arena,
                                    shaderSet.cachedSource.data(), shaderSet.cachedSource.size());
        shaderSet.cachedLexer = std::make_unique<Lexer>(shaderSet.cachedSource, *shaderSet.cachedTokens);
        shaderSet.cachedLexer->Tokenize();
        shaderSet.cachedParser = std::make_unique<Parser>();
        shaderSet.cachedParser->Init(shaderSet.cachedLexer.get(), shaderSet.cachedTokens.get(),
                                    shaderSet.cachedContext.get());
        
        shaderSet.cachedParser->currentSourceName = shaderSet.bwslPath;
        // ParseDocument selects the active pipeline. Other declarations in the
        // same file can precede it, including passes of the same name.
        const NodeRef root = shaderSet.cachedParser->ParseDocument();
        if (shaderSet.cachedParser->hadError || root.Type() != ASTNodeType::PIPELINE) {
            return false;
        }

        shaderSet.cachedParser->DiagnoseShadowing();

        std::string variantResolveError;
        if (!shaderSet.cachedParser->ResolveVariants(root, &variantResolveError)) {
            return false;
        }

        std::string comptimeError;
        if (!Comptime::RunComptimeInterpreter(shaderSet.cachedContext.get(),
                                              shaderSet.cachedParser.get(),
                                              root,
                                              &comptimeError)) {
            return false;
        }
        const bool namesValid = shaderSet.cachedParser->ValidateNames();
        {
            const DiagnosticStream& diagnostics = shaderSet.cachedContext->Diag();
            for (u32 i = 0; i < diagnostics.Count(); i++) {
                fprintf(stderr, "%s:%u:%u: %s: %s\n", diagnostics.GetFile(i).c_str(),
                        diagnostics.lines[i], diagnostics.columns[i],
                        DiagnosticStream::SeverityName(diagnostics.GetSeverity(i)),
                        diagnostics.FormatMessage(i).c_str());
            }
        }
        if (!namesValid) return false;
        shaderSet.cachedParser->ResolveShaderStages(root);
        if (shaderSet.cachedParser->hadError) return false;

        AST& ast = shaderSet.cachedContext->ast;
        {
            std::vector<GLReservedName> glNames;
            std::string glNameError;
            u32 glNamePosition = 0;
            if (!GLNames::CheckPipelineNames(ast, ast.GetPipeline(root),
                                             shaderSet.cachedParser->symbolTable, &glNames,
                                             &glNameError, &glNamePosition)) {
                u32 line = 0, column = 0;
                AST::UnpackPosition(glNamePosition, line, column);
                fprintf(stderr, "BWSL Compiler Error: %s:%u:%u: %s\n",
                        shaderSet.pipelineName.c_str(), line, column, glNameError.c_str());
                return false;
            }
        }
        
        shaderSet.specializedPipelines.clear();
        shaderSet.optionalAttributeMask = 0;
        const auto& passes = ast.GetPipeline(root).passes;
        for (u32 i = 0; i < passes.count; ++i)
            shaderSet.optionalAttributeMask |= static_cast<u16>(ast.GetPass(passes[i]).optionalAttributesMask);
        shaderSet.astCached = true;
        return true;
    }
    
    NodeRef SelectPipeline(PipelineShaderSet& shaderSet, u16 attributeMask) {
        if (!EnsureASTCached(shaderSet)) return NodeRef::Null();
        // Only optional attribute facts change the specialized AST. Layout,
        // optimizations and the requested pass can share that AST.
        const u16 mask = attributeMask & shaderSet.optionalAttributeMask;
        auto found = shaderSet.specializedPipelines.find(mask);
        if (found != shaderSet.specializedPipelines.end()) return found->second;

        auto& parser = *shaderSet.cachedParser;
        const NodeRef root = shaderSet.cachedContext->root;
        VariantSelectionData selection;
        std::string error;
        NodeRef selected;
        if (parser.BuildVariantSelection(root, nullptr, mask, true, {}, &selection, &error))
            selected = parser.SpecializePipelineForVariants(root, selection, &error);
        if (selected.IsNull() || parser.hadError) {
            if (!error.empty())
                fprintf(stderr, "BWSL Compiler Error: %s: %s\n", shaderSet.pipelineName.c_str(), error.c_str());
            // A failed specialization must not poison a later legal selection.
            if (parser.hadError) shaderSet.astCached = false;
            return NodeRef::Null();
        }
        shaderSet.specializedPipelines.emplace(mask, selected);
        return selected;
    }

    static NodeRef FindPass(const AST& ast, NodeRef pipeline, const std::string& passName) {
        const auto& passes = ast.GetPipeline(pipeline).passes;
        const u32 nameHash = Utils::HashStr(passName.c_str());
        for (u32 i = 0; i < passes.count; ++i) {
            if (ast.GetPass(passes[i]).name.nameHash == nameHash) return passes[i];
        }
        return NodeRef::Null();
    }

    CompiledVariant* CompileVariant(PipelineShaderSet& shaderSet, const std::string& passName,
                                    const CompilationConfig& config, const std::string& variantKey) {
        const NodeRef pipelineRef = SelectPipeline(shaderSet, config.vertexPulling.attributeMask);
        if (pipelineRef.IsNull()) return nullptr;
        AST& ast = shaderSet.cachedContext->ast;
        const NodeRef targetPassRef = FindPass(ast, pipelineRef, passName);
        if (targetPassRef.IsNull()) return nullptr;
        const PipelineData& pipeline = ast.GetPipeline(pipelineRef);
        const PassData& targetPass = ast.GetPass(targetPassRef);
        if (targetPass.vertexShader.IsNull() && targetPass.fragmentShader.IsNull() &&
            targetPass.computeShader.IsNull()) return nullptr;
        
        // Publish only after every requested stage and its reflection succeed.
        CompiledVariant variant;
        variant.variantKey = variantKey;
        variant.pipelineName = shaderSet.pipelineName;
        variant.passName = passName;
        variant.attributeMask = config.vertexPulling.attributeMask;
        
        // Specialize both stages with the requested mask. Independently reserve
        // space in both stages for every stream the vertex program actually reads.
        VertexPullingConfig layout = config.vertexPulling;
        IRAnalysis vertexAnalysis{};
        IRAnalysis fragmentAnalysis{};
        IRAnalysis computeAnalysis{};
        std::vector<ExplicitSamplerUse> reflectionSamplerUses;
        bool hasVertexAnalysis = false;
        bool hasFragmentAnalysis = false;
        bool hasComputeAnalysis = false;
        IR::PassVaryingContext passVaryings;
        std::vector<GLReservedName> glNames;
        GLNames::CollectPipelineNames(ast, pipeline,
                                     shaderSet.cachedParser->symbolTable, &glNames);
        passVaryings.reservedGLNames = &glNames;

        // Compile vertex shader if present
        if (!targetPass.vertexShader.IsNull()) {
            if (!CompileShaderStage(shaderSet, pipelineRef, targetPassRef, targetPass.vertexShader,
                                    ShaderStage::Vertex, config, layout, variant.vertexSpirv,
                                    &vertexAnalysis, &reflectionSamplerUses, &passVaryings)) {
                return nullptr;
            }
            hasVertexAnalysis = true;
        }
        
        // Compile fragment shader if present
        if (!targetPass.fragmentShader.IsNull()) {
            CompilationConfig fragConfig = config;
            fragConfig.stage = ShaderStage::Fragment;
            if (!CompileShaderStage(shaderSet, pipelineRef, targetPassRef, targetPass.fragmentShader,
                                    ShaderStage::Fragment, fragConfig, layout, variant.fragmentSpirv,
                                    &fragmentAnalysis, &reflectionSamplerUses, &passVaryings)) {
                return nullptr;
            }
            hasFragmentAnalysis = true;
        }

        if (!targetPass.computeShader.IsNull()) {
            // A compute pass has no vertex streams. Neither a graphics mask
            // nor unified vertex buffers can reserve its resource bindings.
            CompilationConfig computeConfig = config;
            computeConfig.stage = ShaderStage::Compute;
            computeConfig.vertexPulling = {};
            layout = {};
            if (!CompileShaderStage(shaderSet, pipelineRef, targetPassRef, targetPass.computeShader,
                                    ShaderStage::Compute, computeConfig, layout, variant.computeSpirv,
                                    &computeAnalysis, &reflectionSamplerUses)) {
                return nullptr;
            }
            const auto& stage = ast.GetShaderStage(targetPass.computeShader);
            variant.workgroupSizeX = stage.workgroupSizeX;
            variant.workgroupSizeY = stage.workgroupSizeY;
            variant.workgroupSizeZ = stage.workgroupSizeZ;
            hasComputeAnalysis = true;
        }

        if (hasVertexAnalysis) PopulateAttributeBindings(variant, layout, vertexAnalysis);
        PopulateResourceBindings(shaderSet, pipeline, targetPass, layout, variant,
                                 hasVertexAnalysis ? &vertexAnalysis : nullptr,
                                 hasFragmentAnalysis ? &fragmentAnalysis : nullptr,
                                 hasComputeAnalysis ? &computeAnalysis : nullptr,
                                 reflectionSamplerUses.empty() ? nullptr : &reflectionSamplerUses);
        
        return &shaderSet.variants.try_emplace(variantKey, std::move(variant)).first->second;
    }
    
    bool CompileShaderStage(PipelineShaderSet& shaderSet, NodeRef pipelineRef,
                            NodeRef passRef, NodeRef stageRef,
                           ShaderStage stage, const CompilationConfig& config,
                           VertexPullingConfig& layout, std::vector<u32>& outSpirv,
                           IRAnalysis* outAnalysis = nullptr,
                           std::vector<ExplicitSamplerUse>* outExplicitSamplerUses = nullptr,
                           IR::PassVaryingContext* passVaryings = nullptr) {
        AST& ast = shaderSet.cachedContext->ast;
        const ShaderStageData& shaderStage = ast.GetShaderStage(stageRef);
        
        if (shaderStage.body.IsNull()) {
            return false;
        }
        
        // Create IR memory pool
        IRMemoryPool irPool;
        
        // Lower AST to IR
        IR::IRLowering lowering;
        lowering.Initialize(&irPool, &shaderSet.cachedParser->symbolTable, &ast,
                            shaderSet.cachedSource.data());
        lowering.currentStage = stage;
        lowering.optimizations = config.optimizations;
        lowering.currentPassVaryings = passVaryings;

        const auto& pass = ast.GetPass(passRef);
        lowering.currentPipeline = pipelineRef;
        lowering.currentPass = passRef;
        lowering.currentPassData = &pass;
        lowering.LowerGlobalArrayConstants(shaderStage.body, pass);
        lowering.LowerPassConstants(pass);

        // Lower the shader body
        lowering.LowerStageBody(shaderStage.body);
        if (lowering.hadError) return false;
        if (stage == ShaderStage::Vertex && passVaryings) {
            passVaryings->vertexStageLowered = true;
        }
        
        if (Optimizations::IsEnabled(config.optimizations, OptimizationId::SPLIT_STRUCTS)) {
            Optimization::SplitLocalStructs(&lowering.builder);
        }
        
        // --- CFG Construction ---
        Memory::BWEMemoryArena cfgArena;
        const size_t stageScratchBytes = std::max<size_t>(512 * 1024,
            static_cast<size_t>(lowering.program.instructionCount) * 512);
        std::vector<char> cfgMem(stageScratchBytes);
        cfgArena.Initialize(cfgMem.data(), cfgMem.size());
        cfgArena.EnableGrowth(stageScratchBytes);
        
        CFGBuilder cfgBuilder;
        cfgBuilder.Init(&lowering.program, &cfgArena);
        cfgBuilder.Build();
        
        // Use the same CFG/SSA path as the CLI. The legacy pre-SSA DCE pass
        // treats output-store destinations as definitions and can delete the
        // actual value producer. SSA handles unreachable blocks after specialization.
        if (cfgBuilder.cfg.blockCount > 1 &&
            !SSA::ConvertToSSA(&lowering.program, &cfgBuilder.cfg, &cfgBuilder, &cfgArena)) {
            NodeRef node;
            node.packed = lowering.program.ssaFailureSourceNode;
            lowering.ReportErrorAt(node, "SSA register limit exceeded (32764 registers). Split or simplify the shader.\n");
            return false;
        }
        auto constantError = Optimization::PropagateConstants(&lowering.builder, &cfgBuilder.cfg, config.optimizations);
        if (constantError.message) {
            NodeRef node;
            node.packed = constantError.sourceNode;
            lowering.ReportErrorAt(node, constantError.message);
            return false;
        }

        if (outExplicitSamplerUses) {
            std::vector<ExplicitSamplerUse> stageUses =
                CollectExplicitSamplerUses(lowering.program, stage);
            outExplicitSamplerUses->insert(outExplicitSamplerUses->end(),
                                           stageUses.begin(), stageUses.end());
        }
        
        // --- Generate SPIR-V ---
        Memory::BWEMemoryArena spirvArena;
        std::vector<char> spirvMem(stageScratchBytes);
        spirvArena.Initialize(spirvMem.data(), spirvMem.size());
        spirvArena.EnableGrowth(stageScratchBytes);
        
        SPIRVBuilder builder;
        builder.Initialize(&spirvArena, &lowering.program, stage,
                          &shaderSet.cachedParser->symbolTable, &cfgBuilder.cfg);
        if (stage == ShaderStage::Compute)
            builder.SetComputeWorkgroupSize(shaderStage.workgroupSizeX, shaderStage.workgroupSizeY,
                                            shaderStage.workgroupSizeZ);
        builder.SetOptimizations(config.optimizations);
        // Every backend but raw SPIR-V goes through SPIRV-Cross, as in bwslc.
        builder.SetPhiVariables(config.targetBackend != TargetBackend::SPIRV &&
                                Optimizations::IsEnabled(config.optimizations,
                                                         OptimizationId::PHI_VARIABLES));
        if (passVaryings) {
            for (u32 i = 0; i < passVaryings->count; i++) {
                builder.SetVaryingName(passVaryings->varyings[i].slot,
                                       passVaryings->varyings[i].name);
            }
        }
        const auto& attributes = ast.GetPipeline(lowering.currentPipeline).attributes;
        for (u32 i = 0; i < attributes.count; ++i) {
            const auto& attribute = ast.GetAttributeDecl(attributes[i]);
            builder.SetAttributeName(attribute.attributeIndex, attribute.name);
        }

        // Configure vertex pulling mode
        if (stage == ShaderStage::Vertex)
            layout.attributeMask |= static_cast<u16>(builder.analysis.usedAttributeMask);
        ConfigureVertexPulling(builder, layout);

        // Generate shader
        builder.EmitFunction();

        outSpirv = builder.Finalize();
        if (outAnalysis) {
            *outAnalysis = builder.analysis;
        }

        if (outSpirv.size() <= 5) {
            return false;  // Invalid SPIR-V (too small)
        }

        // Validate SPIR-V if enabled
        if (config.validateSpirv) {
            std::string stageName = stage == ShaderStage::Vertex ? "vertex" :
                                    stage == ShaderStage::Fragment ? "fragment" : "compute";
            std::string validationError = ValidateSpirvBinary(outSpirv, stageName);
            if (!validationError.empty()) {
                fprintf(stderr, "BWSL Compiler Error: SPIR-V validation failed for %s shader:\n%s\n",
                        stageName.c_str(), validationError.c_str());
                return false;
            }
        }

        return true;
    }
    
    void ConfigureVertexPulling(SPIRVBuilder& builder, const VertexPullingConfig& layout) {
        SPIRVBuilder::VertexPullingConfig vpConfig;
        vpConfig.mode = (layout.mode == VertexInputMode::UnifiedWithOffsets)
            ? SPIRVBuilder::VertexInputMode::UnifiedWithOffsets
            : SPIRVBuilder::VertexInputMode::SeparateBuffers;
        vpConfig.attributeMask = layout.attributeMask;
        vpConfig.baseBufferBinding = layout.baseBufferBinding;
        vpConfig.descriptorSet = layout.descriptorSet;
        builder.SetVertexPullingConfig(vpConfig);
    }

    void PopulateAttributeBindings(CompiledVariant& variant, const VertexPullingConfig& layout,
                                   const IRAnalysis& vertex) {
        // DeclareVertexPullingBuffers packs only live locations, in ascending order.
        u32 binding = layout.baseBufferBinding;
        for (u8 i = 0; i < static_cast<u8>(VertexAttributeType::COUNT); ++i) {
            if (!(vertex.usedAttributeMask & (1u << i))) continue;
            variant.attributeBindings.push_back({
                static_cast<VertexAttributeType>(i), binding, i, layout.descriptorSet});
            if (layout.mode == VertexInputMode::SeparateBuffers) ++binding;
        }
    }

    static CompiledVariant::ResourceBinding::Type MapReflectedResourceType(::ResourceBinding::Type type) {
        switch (type) {
            case ::ResourceBinding::UniformBuffer:
                return CompiledVariant::ResourceBinding::Type::UniformBuffer;
            case ::ResourceBinding::StorageBuffer:
                return CompiledVariant::ResourceBinding::Type::StorageBuffer;
            case ::ResourceBinding::Texture:
                return CompiledVariant::ResourceBinding::Type::Texture;
            case ::ResourceBinding::Sampler:
                return CompiledVariant::ResourceBinding::Type::Sampler;
            case ::ResourceBinding::StorageImage:
                return CompiledVariant::ResourceBinding::Type::StorageImage;
            default:
                return CompiledVariant::ResourceBinding::Type::UniformBuffer;
        }
    }

    void PopulateResourceBindings(PipelineShaderSet& shaderSet,
                                  const PipelineData& pipeline,
                                  const PassData& pass,
                                  const VertexPullingConfig& layout,
                                  CompiledVariant& variant,
                                  const IRAnalysis* vertexAnalysis,
                                  const IRAnalysis* fragmentAnalysis,
                                  const IRAnalysis* computeAnalysis,
                                  const std::vector<ExplicitSamplerUse>* explicitSamplerUses) {
        ResourceReflectionConfig reflectionConfig;
        reflectionConfig.vertexPullingMode = (layout.mode == VertexInputMode::UnifiedWithOffsets)
            ? ResourceReflectionConfig::VertexPullingMode::UnifiedWithOffsets
            : ResourceReflectionConfig::VertexPullingMode::SeparateBuffers;
        reflectionConfig.attributeMask = layout.attributeMask;
        reflectionConfig.baseBufferBinding = layout.baseBufferBinding;
        reflectionConfig.descriptorSet = layout.descriptorSet;

        const std::vector<ReflectedResourceBinding> reflected =
            BuildResolvedResourceReflection(&shaderSet.cachedContext->ast,
                                           &pipeline,
                                           &pass,
                                           shaderSet.cachedParser->symbolTable,
                                           shaderSet.cachedParser->sourceBase(),
                                           vertexAnalysis,
                                           fragmentAnalysis,
                                           computeAnalysis,
                                           reflectionConfig,
                                           explicitSamplerUses);

        variant.resources.clear();
        variant.hlslResources.clear();
        variant.resources.reserve(reflected.size());
        for (const ReflectedResourceBinding& resource : reflected) {
            CompiledVariant::ResourceBinding binding;
            binding.name = resource.name;
            binding.set = resource.set;
            binding.binding = resource.binding;
            binding.stages = resource.stages;
            binding.access = resource.access;
            binding.combinedSampledImage = resource.combinedSampledImage;
            binding.separateImageSampler = resource.separateImageSampler;
            binding.combinedWith = resource.combinedWith;
            binding.defaultSamplerFor = resource.defaultSamplerFor;
            binding.combinedSamplerUniforms = resource.combinedSamplerUniforms;
            binding.builtin = resource.builtin;
            binding.byteSize = resource.byteSize;
            binding.type = MapReflectedResourceType(resource.type);
            if (resource.hlslOnly) variant.hlslResources.push_back(std::move(binding));
            else variant.resources.push_back(std::move(binding));
        }
    }
};

} // namespace BWSL
