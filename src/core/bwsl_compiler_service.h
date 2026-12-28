#pragma once

// ==============================================================================
// BWSL Compiler Service - Metal Backend
// ==============================================================================
// 
// This is the Metal-specific compiler service that wraps the platform-agnostic
// BWSLCompilerServiceCore. For other platforms (Vulkan, DirectX), use the
// appropriate middleware with BWSLCompilerServiceCore directly.
//
// The service compiles BWSL shaders to Metal, generating optimized variants
// based on which vertex attributes are actually used by each model.
//
// VERTEX ATTRIBUTE PULLING:
// BWSL is designed around vertex attribute pulling, where each attribute
// (position, normal, texcoord, etc.) comes from its own storage buffer
// indexed by the vertex ID. This eliminates vertex descriptors and allows
// maximum flexibility in buffer organization.
//
// ==============================================================================

#include "bwsl_compiler_service_core.h"
#include "middleware/bwsl_middleware_interface.h"
#include "middleware/bwsl_metal_middleware.h"

#ifdef __APPLE__
#import <Metal/Metal.h>

// Metal-specific compiled variant with MTLLibrary handles
struct MetalCompiledVariant {
    std::string variantKey;
    std::string pipelineName;
    std::string passName;
    BWSL::VertexInputMode vertexMode = BWSL::VertexInputMode::SeparateBuffers;
    std::string vertexSource;    // Generated MSL source
    std::string fragmentSource;
    std::string computeSource;
    std::string functionName;    // Actual entry point exported by the Metal libraries
    id<MTLLibrary> vertexLib;
    id<MTLLibrary> fragmentLib;
    id<MTLLibrary> computeLib;
    u32 attributeMask;           // Which attribute streams are enabled
    
    // Reference to underlying platform-agnostic variant
    BWSL::CompiledVariant* coreVariant = nullptr;
};

// Metal-specific compiler service (wraps BWSLCompilerServiceCore)
class BWSLCompilerService {
public:
    // ========================================================================
    // Initialization
    // ========================================================================
    
    BWSLCompilerService() = default;
    BWSLCompilerService(const BWSLCompilerService&) = delete;
    BWSLCompilerService& operator=(const BWSLCompilerService&) = delete;
    ~BWSLCompilerService() { Shutdown(); }

    void Initialize(id<MTLDevice> mtlDevice, const RenderConfig& config,
                    const std::string& shaderPath = "shaders/") {
        Shutdown();
        device_ = mtlDevice;
        
        // Initialize platform-agnostic core
        coreService_.Initialize(config, 32 * 1024 * 1024, shaderPath);
        
        // Initialize Metal middleware
        metalMiddleware_ = BWSL::CreateMetalMiddleware(mtlDevice);
        
        // Set up hot reload callback
        coreService_.onPipelineRecompiled = [this](const std::string& pipelineName) {
            HandlePipelineRecompiled(pipelineName);
        };
    }
    
    void Shutdown() {
        metalVariants_.clear();
        if (metalMiddleware_) {
            metalMiddleware_->Destroy();
            metalMiddleware_ = nullptr;
        }
        coreService_.Shutdown();
        device_ = nil;
    }
    
    // ========================================================================
    // Variant Compilation (Main API)
    // ========================================================================
    
    // Get or compile a variant for specific attributes
    // This is the main entry point for the render system
    MetalCompiledVariant* GetOrCompileVariant(
        const std::string& pipelineName,
        const std::string& passName,
        u16 attributeMask,
        BWSL::VertexInputMode vertexMode = BWSL::VertexInputMode::SeparateBuffers
    ) {
        // Configure compilation
        BWSL::CompilationConfig config;
        config.targetBackend = BWSL::TargetBackend::Metal;
        config.vertexPulling.mode = vertexMode;
        config.vertexPulling.attributeMask = attributeMask;
        
        // Get SPIR-V from core service
        BWSL::CompiledVariant* coreVariant = coreService_.GetOrCompileVariant(
            pipelineName, passName, attributeMask, config);
        
        if (!coreVariant || !metalMiddleware_) {
            return nullptr;
        }

        // The core owns the request key and tracks hits for hot reload.
        auto cached = metalVariants_.find(coreVariant->variantKey);
        if (cached != metalVariants_.end() && cached->second.coreVariant == coreVariant)
            return &cached->second;
        
        // Compile to Metal via middleware 
        BWSL::MiddlewareCompilationResult result = metalMiddleware_->CompileVariant(*coreVariant);
        
        if (!result.success) {
            return nullptr;
        }
        
        // Store in Metal cache
        MetalCompiledVariant metalVariant;
        metalVariant.variantKey = coreVariant->variantKey;
        metalVariant.pipelineName = pipelineName;
        metalVariant.passName = passName;
        metalVariant.vertexMode = vertexMode;
        metalVariant.vertexSource = std::move(result.vertexSource);
        metalVariant.fragmentSource = std::move(result.fragmentSource);
        metalVariant.computeSource = std::move(result.computeSource);
        metalVariant.vertexLib = (__bridge_transfer id<MTLLibrary>)result.handle.vertexShader;
        metalVariant.fragmentLib = (__bridge_transfer id<MTLLibrary>)result.handle.fragmentShader;
        metalVariant.computeLib = (__bridge_transfer id<MTLLibrary>)result.handle.computeShader;
        // SPIRV-Cross renames the reserved SPIR-V entry point "main" in MSL.
        NSString* entry = metalVariant.vertexLib.functionNames.firstObject;
        if (!entry) entry = metalVariant.fragmentLib.functionNames.firstObject;
        if (!entry) entry = metalVariant.computeLib.functionNames.firstObject;
        if (!entry || (metalVariant.fragmentLib &&
                       ![metalVariant.fragmentLib.functionNames containsObject:entry]))
            return nullptr;
        metalVariant.functionName = entry.UTF8String;
        metalVariant.attributeMask = attributeMask;
        metalVariant.coreVariant = coreVariant;
        
        return &metalVariants_.insert_or_assign(coreVariant->variantKey, std::move(metalVariant)).first->second;
    }
    
    // Convenience: Get variant using attribute name list
    MetalCompiledVariant* GetOrCompileVariant(
        const std::string& pipelineName,
        const std::string& passName,
        const std::vector<std::string>& activeAttributes
    ) {
        u16 mask = CalculateAttributeMask(activeAttributes);
        return GetOrCompileVariant(pipelineName, passName, mask);
    }
    
    // Convenience: Get variant using VertexAttributeType list
    MetalCompiledVariant* GetOrCompileVariant(
        const std::string& pipelineName,
        const std::string& passName,
        const std::vector<VertexAttributeType>& activeAttributes
    ) {
        u16 mask = 0;
        for (auto attr : activeAttributes) {
            mask |= AttributeMask(attr);
        }
        return GetOrCompileVariant(pipelineName, passName, mask);
    }
    
    // ========================================================================
    // Precompilation
    // ========================================================================
    
    void PrecompileCommonVariants() {
        BWSL::CompilationConfig config;
        config.targetBackend = BWSL::TargetBackend::Metal;
        config.vertexPulling.mode = BWSL::VertexInputMode::SeparateBuffers;
        
        coreService_.PrecompileCommonVariants(config);
    }
    
    // ========================================================================
    // Hot Reload
    // ========================================================================
    
    void HandleFileChange(const std::string& bwslPath) {
        coreService_.HandleFileChange(bwslPath);
    }
    
    // Callback when a pipeline is recompiled
    std::function<void(const std::string&, const std::string&, id<MTLLibrary>, id<MTLLibrary>)> 
        pipelineUpdateCallback;
    
    // Set the pipeline update callback
    void SetPipelineUpdateCallback(
        std::function<void(const std::string&, const std::string&, id<MTLLibrary>, id<MTLLibrary>)> callback) {
        pipelineUpdateCallback = std::move(callback);
    }

    void SetComputeUpdateCallback(
        std::function<void(const std::string&, const std::string&, id<MTLLibrary>)> callback) {
        computeUpdateCallback_ = std::move(callback);
    }
    
    // ========================================================================
    // Accessors
    // ========================================================================
    
    id<MTLDevice> GetDevice() const { return device_; }
    BWSL::BWSLCompilerServiceCore& GetCoreService() { return coreService_; }
    
private:
    id<MTLDevice> device_ = nil;
    BWSL::BWSLCompilerServiceCore coreService_;
    BWSL::ShaderMiddleware* metalMiddleware_ = nullptr;
    
    // Metal-specific variant cache
    std::unordered_map<std::string, MetalCompiledVariant> metalVariants_;
    std::function<void(const std::string&, const std::string&, id<MTLLibrary>)> computeUpdateCallback_;
    
    static u16 CalculateAttributeMask(const std::vector<std::string>& attributes) {
        static const std::unordered_map<std::string, u8> attributeBits = {
            {"position", 0}, {"normal", 1}, {"texcoord", 2}, {"color", 3},
            {"tangent", 4}, {"bitangent", 5}, {"boneIndices", 6}, {"boneWeights", 7}
        };
        
        u16 mask = 0;
        for (const auto& attr : attributes) {
            auto it = attributeBits.find(attr);
            if (it != attributeBits.end()) {
                mask |= (1 << it->second);
            }
        }
        return mask;
    }
    
    void HandlePipelineRecompiled(std::string pipelineName) {
        struct Request {
            std::string pass;
            u16 mask;
            BWSL::VertexInputMode mode;
        };
        std::vector<Request> requests;
        const auto callback = pipelineUpdateCallback;
        const auto computeCallback = computeUpdateCallback_;
        // The old core pointers are invalid already. Invalidate all matching
        // entries before compiling or calling user code, either can grow the map.
        for (auto it = metalVariants_.begin(); it != metalVariants_.end();) {
            auto& variant = it->second;
            if (variant.pipelineName != pipelineName) {
                ++it;
            } else if (variant.computeLib ? !computeCallback : !callback) {
                it = metalVariants_.erase(it);
            } else {
                // Keep the request on failure so a subsequent edit can retry.
                variant.coreVariant = nullptr;
                requests.push_back({variant.passName, static_cast<u16>(variant.attributeMask), variant.vertexMode});
                ++it;
            }
        }
        for (const auto& request : requests) {
            auto* variant = GetOrCompileVariant(pipelineName, request.pass, request.mask, request.mode);
            if (!variant) continue;
            if (variant->computeLib) {
                if (computeCallback) computeCallback(pipelineName, request.pass, variant->computeLib);
            } else if (callback) {
                callback(pipelineName, request.pass, variant->vertexLib, variant->fragmentLib);
            }
        }
    }
};

#endif // __APPLE__
