#pragma once

#include "bwsl_ast_soa.h"
#include "phases/ir_generation/bwsl_ir_analysis.h"
#include "phases/ir_generation/bwsl_ir_gen.h"
#include "bwsl_symbol_table.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <string>
#include <vector>

namespace BWSL {

struct ResourceReflectionConfig {
    enum class VertexPullingMode : u8 {
        Disabled,
        SeparateBuffers,
        UnifiedWithOffsets
    };

    VertexPullingMode vertexPullingMode = VertexPullingMode::Disabled;
    u16 attributeMask = 0;
    u32 baseBufferBinding = 0;
    u32 descriptorSet = 0;
};

struct CombinedSamplerUniform {
    std::string name;
    std::string samplerName;
    u32 samplerSet = 2;
    u32 samplerBinding = 0;
    u8 stages = 0;
};

struct ReflectedAttributeBinding {
    std::string name;
    std::string type;
    u32 location = 0;
    u32 bufferSet = 0;
    u32 bufferBinding = UINT32_MAX;  // No pulled stream for this declaration.
};

struct ReflectedResourceBinding {
    std::string name;
    ::ResourceBinding::Type type = ::ResourceBinding::Buffer;
    u32 set = 0;
    u32 binding = 0;
    u8 stages = 0;
    u8 resourceIndex = 0xFF;
    u8 bindingSlot = 0xFF;
    u32 arraySize = 0;  // Texture array element count (0 = not an array)
    ResourceAccessMode access = ResourceAccessMode::ReadOnly;
    bool combinedSampledImage = false;
    bool separateImageSampler = false;
    bool hlslOnly = false;
    std::string builtin;
    u32 byteSize = 0;
    std::string combinedWith;
    std::string defaultSamplerFor;
    std::vector<CombinedSamplerUniform> combinedSamplerUniforms;
};

constexpr u32 TEX_METADATA_EXPLICIT_SAMPLER_FLAG = 0x80000000u;

inline bool TextureOpHasExplicitSampler(u32 metadata) {
    return (metadata & TEX_METADATA_EXPLICIT_SAMPLER_FLAG) != 0;
}

inline u16 GetTextureOpExplicitSamplerBinding(u32 metadata) {
    return static_cast<u16>(metadata & 0xFFFFu);
}

inline void SetTextureOpExplicitSamplerMetadata(IR::IRProgram& program,
                                                u32 instructionIndex,
                                                u16 samplerBinding) {
    if (instructionIndex < program.instructionCount) {
        program.metadata[instructionIndex] =
            TEX_METADATA_EXPLICIT_SAMPLER_FLAG | static_cast<u32>(samplerBinding);
    }
}

struct ExplicitSamplerUse {
    u16 textureBinding = 0;
    u16 samplerBinding = 0;
    u8 stageFlags = 0;
};

inline bool ReflectionMaskContains(u32 mask, u32 bindingIndex) {
    return bindingIndex < 32 && (mask & (1u << bindingIndex)) != 0;
}

// Texture array elements each have a slot; the array is used when any is.
inline bool TextureSlotsUsed(const ResourceData& resource, u32 usedTextureMask) {
    if (resource.bindingIndex >= 32) return false;  // compacted away
    for (u32 slot = 0; slot < GetResourceSlotCount(resource); ++slot)
        if (ReflectionMaskContains(usedTextureMask, resource.bindingIndex + slot)) return true;
    return false;
}

inline bool ResourceUsedByStage(const ResourceData& resource, const IRAnalysis& analysis) {
    switch (resource.type) {
        case ::ResourceBinding::UniformBuffer:
            return ReflectionMaskContains(analysis.usedUniformMask, resource.bindingIndex);
        case ::ResourceBinding::Texture:
            return TextureSlotsUsed(resource, analysis.usedTextureMask);
        case ::ResourceBinding::Sampler:
            return ReflectionMaskContains(analysis.usedSamplerMask, resource.bindingIndex);
        case ::ResourceBinding::StorageBuffer:
            return ReflectionMaskContains(analysis.usedStorageBufferMask, resource.bindingIndex);
        case ::ResourceBinding::StorageImage:
            return ReflectionMaskContains(analysis.usedStorageImageMask, resource.bindingIndex);
        default:
            return false;
    }
}

inline ResourceAccessMode CombineAccessModes(ResourceAccessMode lhs,
                                             ResourceAccessMode rhs) {
    if (lhs == rhs) return lhs;
    return ResourceAccessMode::ReadWrite;
}

inline ResourceAccessMode DefaultResourceAccess(const ResourceData& resource) {
    switch (resource.type) {
        case ::ResourceBinding::StorageBuffer:
        case ::ResourceBinding::StorageImage:
            return ResourceAccessMode::ReadWrite;
        case ::ResourceBinding::UniformBuffer:
        case ::ResourceBinding::Texture:
        case ::ResourceBinding::Sampler:
        default:
            return ResourceAccessMode::ReadOnly;
    }
}

inline ResourceAccessMode ResourceAccessForStage(const ResourceData& resource,
                                                 const IRAnalysis& analysis) {
    switch (resource.type) {
        case ::ResourceBinding::UniformBuffer:
        case ::ResourceBinding::Texture:
        case ::ResourceBinding::Sampler:
            return ResourceUsedByStage(resource, analysis)
                ? ResourceAccessMode::ReadOnly
                : DefaultResourceAccess(resource);

        case ::ResourceBinding::StorageBuffer: {
            const bool read =
                ReflectionMaskContains(analysis.readStorageBufferMask, resource.bindingIndex);
            const bool write =
                ReflectionMaskContains(analysis.writeStorageBufferMask, resource.bindingIndex);
            if (read && write) return ResourceAccessMode::ReadWrite;
            if (write) return ResourceAccessMode::WriteOnly;
            if (read) return ResourceAccessMode::ReadOnly;
            return ReflectionMaskContains(analysis.usedStorageBufferMask, resource.bindingIndex)
                ? ResourceAccessMode::ReadWrite
                : DefaultResourceAccess(resource);
        }

        case ::ResourceBinding::StorageImage: {
            const bool read =
                ReflectionMaskContains(analysis.readStorageImageMask, resource.bindingIndex);
            const bool write =
                ReflectionMaskContains(analysis.writeStorageImageMask, resource.bindingIndex);
            if (read && write) return ResourceAccessMode::ReadWrite;
            if (write) return ResourceAccessMode::WriteOnly;
            if (read) return ResourceAccessMode::ReadOnly;
            return ReflectionMaskContains(analysis.usedStorageImageMask, resource.bindingIndex)
                ? ResourceAccessMode::ReadWrite
                : DefaultResourceAccess(resource);
        }

        default:
            return DefaultResourceAccess(resource);
    }
}

inline u8 CollectResourceStageFlags(const ResourceData& resource,
                                    const IRAnalysis* vertexAnalysis,
                                    const IRAnalysis* fragmentAnalysis,
                                    const IRAnalysis* computeAnalysis) {
    u8 stageFlags = 0;

    if (vertexAnalysis && ResourceUsedByStage(resource, *vertexAnalysis)) {
        stageFlags |= SymbolTable::ShaderStageToBit(ShaderStage::Vertex);
    }
    if (fragmentAnalysis && ResourceUsedByStage(resource, *fragmentAnalysis)) {
        stageFlags |= SymbolTable::ShaderStageToBit(ShaderStage::Fragment);
    }
    if (computeAnalysis && ResourceUsedByStage(resource, *computeAnalysis)) {
        stageFlags |= SymbolTable::ShaderStageToBit(ShaderStage::Compute);
    }

    if (stageFlags == 0 && !vertexAnalysis && !fragmentAnalysis && !computeAnalysis) {
        stageFlags = resource.stageFlags;
    }

    return stageFlags;
}

inline ResourceAccessMode CollectResourceAccess(const ResourceData& resource,
                                                const IRAnalysis* vertexAnalysis,
                                                const IRAnalysis* fragmentAnalysis,
                                                const IRAnalysis* computeAnalysis) {
    bool found = false;
    ResourceAccessMode access = DefaultResourceAccess(resource);

    auto mergeStageAccess = [&](const IRAnalysis* analysis) {
        if (!analysis || !ResourceUsedByStage(resource, *analysis)) return;
        const ResourceAccessMode stageAccess = ResourceAccessForStage(resource, *analysis);
        if (!found) {
            access = stageAccess;
            found = true;
        } else {
            access = CombineAccessModes(access, stageAccess);
        }
    };

    mergeStageAccess(vertexAnalysis);
    mergeStageAccess(fragmentAnalysis);
    mergeStageAccess(computeAnalysis);

    return found ? access : DefaultResourceAccess(resource);
}

inline bool PassAllowsResource(const PassData& pass, u32 resourceNameHash) {
    if (pass.usedResources.count == 0) return true;

    for (u32 i = 0; i < pass.usedResources.count; i++) {
        if (pass.usedResources[i].nameHash == resourceNameHash) {
            return true;
        }
    }
    return false;
}

inline std::string GetResourceNameByIndex(const SymbolTableData& symbols, u32 resourceIndex, const char* sourceBase = nullptr) {
    std::string fallback;

    for (s32 i = static_cast<s32>(symbols.symbols.count) - 1; i >= 0; --i) {
        const Symbol& sym = symbols.symbols[i];
        if (sym.kind != SymbolKind::RESOURCE ||
            sym.namespaceKind != NamespaceKind::RESOURCES ||
            sym.index != resourceIndex) {
            continue;
        }

        std::string name = sym.name.ToString(sourceBase);
        if (name.rfind("resources.", 0) == 0) {
            if (fallback.empty()) {
                fallback = name.substr(std::strlen("resources."));
            }
            continue;
        }
        return name;
    }

    return fallback;
}

inline u32 GetVertexPullingBindingCount(const ResourceReflectionConfig& config) {
    switch (config.vertexPullingMode) {
        case ResourceReflectionConfig::VertexPullingMode::SeparateBuffers:
            return static_cast<u32>(std::popcount(config.attributeMask));
        case ResourceReflectionConfig::VertexPullingMode::UnifiedWithOffsets:
            return 2;
        case ResourceReflectionConfig::VertexPullingMode::Disabled:
        default:
            return 0;
    }
}

inline u32 ResolveResourceSet(const ResourceData& resource) {
    return resource.type == ::ResourceBinding::StorageBuffer ? 1u : 0u;
}

inline u32 ResolveSeparateSamplerBinding(const SymbolTableData& symbols, u32 slot) {
    u32 binding = 0;
    for (u32 i = 0; i < symbols.resources.count; ++i) {
        const auto& resource = symbols.resources[i];
        if (resource.type == ::ResourceBinding::Sampler && resource.bindingIndex < slot)
            ++binding;
    }
    return binding;
}

inline u32 ResolveDefaultSamplerBinding(const SymbolTableData& symbols, u32 textureSlot) {
    u32 binding = ResolveSeparateSamplerBinding(symbols, 32);
    for (u32 i = 0; i < symbols.resources.count; ++i) {
        const auto& resource = symbols.resources[i];
        if (resource.type == ::ResourceBinding::Texture && resource.bindingIndex < textureSlot)
            ++binding;
    }
    return binding;
}

// A pass uses one mapping for every stage and its reflection. SPIR-V separates
// storage buffers (set 1) from uniforms and images (set 0). Metal instead
// shares buffer indices across both sets and has a separate texture namespace.
struct ResourceBindingPlan {
    u32 set0[32];
    u32 storage[32];

    u32 Binding(const ResourceData& resource) const {
        const u32 slot = resource.bindingIndex;
        if (slot >= 32) return slot;
        return resource.type == ::ResourceBinding::StorageBuffer ? storage[slot] : set0[slot];
    }
};

inline ResourceBindingPlan PlanResourceBindings(const ResourceReflectionConfig& config,
                                                const SymbolTableData* symbols) {
    const u32 count = GetVertexPullingBindingCount(config);
    ResourceBindingPlan plan;
    for (u32 slot = 0; slot < 32; ++slot) {
        plan.set0[slot] = slot + (config.descriptorSet == 0 && slot >= config.baseBufferBinding ? count : 0);
        plan.storage[slot] = slot;
    }
    if (!symbols) return plan;

    // At most 32 resource slots plus 16 attribute buffers. Reserve original
    // positions before relocating anything, including buffers used only by
    // the other stage. Texture arrays occupy consecutive binding indices.
    const u64 vertex = config.baseBufferBinding < 32
        ? ((1ull << count) - 1) << config.baseBufferBinding : 0;
    u32 uniforms = 0, storage = 0;
    u64 images = 0;
    for (u32 i = 0; i < symbols->resources.count; ++i) {
        const auto& resource = symbols->resources[i];
        const u32 slot = resource.bindingIndex;
        if (slot >= 32) continue;
        if (resource.type == ::ResourceBinding::UniformBuffer) uniforms |= 1u << slot;
        if (resource.type == ::ResourceBinding::StorageBuffer) storage |= 1u << slot;
        if (resource.type == ::ResourceBinding::Texture || resource.type == ::ResourceBinding::StorageImage) {
            const u32 width = GetResourceSlotCount(resource);
            if (width > 32 - slot) continue;
            // Pulling may start partway through an array. The descriptor
            // still has a single base and consecutive texture registers.
            for (u32 j = 1; j < width; ++j) plan.set0[slot + j] = plan.set0[slot] + j;
            images |= ((1ull << width) - 1) << plan.set0[slot];
        }
    }

    constexpr u32 metalBufferCount = 31;
    constexpr u64 metalBuffers = (1ull << metalBufferCount) - 1;
    u64 buffers = vertex;
    u32 displaced = 0;
    for (u32 mask = uniforms; mask; mask &= mask - 1) {
        const u32 slot = std::countr_zero(mask);
        const u64 bit = 1ull << plan.set0[slot];
        if (!(metalBuffers & bit) || (vertex & bit)) displaced |= 1u << slot;
        buffers |= bit;
    }
    const u32 collisions = storage & static_cast<u32>(buffers);
    buffers |= storage;
    for (u32 mask = collisions; mask; mask &= mask - 1) {
        const u32 replacement = std::countr_one(buffers);
        plan.storage[std::countr_zero(mask)] = replacement;
        buffers |= 1ull << replacement;
    }

    // Vertex pulling can shift a uniform beyond Metal's buffer indices 0..30
    // even when plenty of buffers are free. Prefer unused descriptors. If all
    // low indices are occupied by images, move the affected image as a unit.
    if (!displaced && !(buffers & ~metalBuffers)) return plan;
    u64 available = metalBuffers & ~buffers;
    u64 movedUniforms = 0;
    for (u32 mask = displaced; mask; mask &= mask - 1) {
        u32& binding = plan.set0[std::countr_zero(mask)];
        if (!available) {
            // Pulling in a nonzero descriptor set can overlap a low uniform.
            // Keep distinct bindings even when the Metal limit is exceeded.
            if (vertex & (1ull << binding)) {
                binding = std::countr_one(buffers | movedUniforms | images);
                buffers |= 1ull << binding;
            }
            continue;
        }
        const u64 preferred = available & ~images;
        binding = std::countr_zero(preferred ? preferred : available);
        available &= ~(1ull << binding);
        movedUniforms |= 1ull << binding;
    }
    for (u32 mask = storage; mask && available; mask &= mask - 1) {
        u32& binding = plan.storage[std::countr_zero(mask)];
        if (binding < metalBufferCount) continue;
        binding = std::countr_zero(available);
        available &= available - 1;
    }
    if (movedUniforms & images) {
        u32 next = 32 + count;
        for (u32 i = 0; i < symbols->resources.count; ++i) {
            const auto& resource = symbols->resources[i];
            if (resource.type != ::ResourceBinding::Texture && resource.type != ::ResourceBinding::StorageImage)
                continue;
            const u32 slot = resource.bindingIndex;
            const u32 width = GetResourceSlotCount(resource);
            if (slot >= 32 || width > 32 - slot) continue;
            if (movedUniforms & (((1ull << width) - 1) << plan.set0[slot])) {
                for (u32 j = 0; j < width; ++j) plan.set0[slot + j] = next++;
            }
        }
    }
    return plan;
}

// Keep the single-resource API for callers outside the compiler.
inline u32 ResolveResourceBindingIndex(const ResourceData& resource,
                                       const ResourceReflectionConfig& config,
                                       const SymbolTableData* symbols = nullptr) {
    if (symbols) return PlanResourceBindings(config, symbols).Binding(resource);
    if (ResolveResourceSet(resource) == config.descriptorSet && resource.bindingIndex >= config.baseBufferBinding)
        return resource.bindingIndex + GetVertexPullingBindingCount(config);
    return resource.bindingIndex;
}

inline std::vector<ExplicitSamplerUse> CollectExplicitSamplerUses(const IR::IRProgram& ir,
                                                                  ShaderStage stage) {
    std::vector<ExplicitSamplerUse> uses;
    const u8 stageFlags = SymbolTable::ShaderStageToBit(stage);

    auto appendUse = [&](u16 textureBinding, u16 samplerBinding) {
        for (ExplicitSamplerUse& use : uses) {
            if (use.textureBinding == textureBinding &&
                use.samplerBinding == samplerBinding) {
                use.stageFlags |= stageFlags;
                return;
            }
        }

        ExplicitSamplerUse use;
        use.textureBinding = textureBinding;
        use.samplerBinding = samplerBinding;
        use.stageFlags = stageFlags;
        uses.push_back(use);
    };

    for (u32 i = 0; i < ir.instructionCount; i++) {
        switch (ir.opcodes[i]) {
            case IR::OP_TEX_SAMPLE:
            case IR::OP_TEX_SAMPLE_LOD:
            case IR::OP_TEX_SAMPLE_BIAS:
            case IR::OP_TEX_SAMPLE_GRAD:
            case IR::OP_TEX_SAMPLE_CMP:
            case IR::OP_TEX_SAMPLE_OFFSET:
            case IR::OP_TEX_SAMPLE_LOD_OFFSET:
            case IR::OP_TEX_SAMPLE_BIAS_OFFSET:
            case IR::OP_TEX_GATHER:
            case IR::OP_TEX_GATHER_OFFSET: {
                const u32 metadata = ir.metadata[i];

                const u16 texReg = ir.GetOperand(i, 0);
                if (!IR::IsResourceHandle(texReg)) {
                    break;
                }

                appendUse(static_cast<u16>(IR::ResourceHandleSlot(texReg)),
                          TextureOpHasExplicitSampler(metadata)
                              ? GetTextureOpExplicitSamplerBinding(metadata) : 0xFFFFu);
                break;
            }
            default:
                break;
        }
    }

    return uses;
}

struct SeparateSamplerPlan {
    u32 textures = 0;
    u32 samplers = 0;
    u32 defaults = 0;
};

inline SeparateSamplerPlan BuildSeparateSamplerPlan(const SymbolTableData& symbols,
                                                     std::vector<ExplicitSamplerUse> uses) {
    // A texture array's elements share one descriptor: pair it as a whole,
    // under its first slot.
    for (ExplicitSamplerUse& use : uses) {
        for (u32 i = 0; i < symbols.resources.count; ++i) {
            const auto& resource = symbols.resources[i];
            if (resource.type == ::ResourceBinding::Texture && resource.bindingIndex < 32 &&
                use.textureBinding > resource.bindingIndex &&
                use.textureBinding < resource.bindingIndex + GetResourceSlotCount(resource))
                use.textureBinding = static_cast<u16>(resource.bindingIndex);
        }
    }
    SeparateSamplerPlan plan;
    for (u32 i = 0; i < symbols.resources.count; ++i) {
        const auto& resource = symbols.resources[i];
        if (!resource.separateSampler || resource.bindingIndex >= 32) continue;
        if (resource.type == ::ResourceBinding::Texture) plan.textures |= 1u << resource.bindingIndex;
    }
    for (const auto& a : uses) for (const auto& b : uses) {
        if (a.textureBinding >= 32 || a.samplerBinding >= 32 ||
            b.textureBinding >= 32 || b.samplerBinding >= 32) continue;
        if ((a.textureBinding == b.textureBinding && a.samplerBinding != b.samplerBinding) ||
            (a.samplerBinding == b.samplerBinding && a.textureBinding != b.textureBinding)) {
            plan.textures |= (1u << a.textureBinding) | (1u << b.textureBinding);
        }
    }
    bool changed;
    do {
        auto before = plan.textures;
        for (const auto& use : uses) {
            if (use.textureBinding >= 32 || use.samplerBinding >= 32) continue;
            if (plan.textures & (1u << use.textureBinding)) plan.samplers |= 1u << use.samplerBinding;
        }
        for (const auto& use : uses) {
            if (use.textureBinding >= 32 || use.samplerBinding >= 32) continue;
            if (plan.samplers & (1u << use.samplerBinding)) plan.textures |= 1u << use.textureBinding;
        }
        changed = before != plan.textures;
    } while (changed);
    for (const auto& use : uses)
        if (use.textureBinding < 32 && use.samplerBinding == 0xFFFFu &&
            (plan.textures & (1u << use.textureBinding))) plan.defaults |= 1u << use.textureBinding;
    return plan;
}

inline ReflectedResourceBinding* FindReflectedResourceBinding(
    std::vector<ReflectedResourceBinding>& bindings,
    ::ResourceBinding::Type type,
    u16 bindingSlot,
    u8 stageFlags) {
    for (ReflectedResourceBinding& binding : bindings) {
        // A texture array's binding covers its elements' slots.
        if (binding.type != type || bindingSlot < binding.bindingSlot ||
            bindingSlot >= binding.bindingSlot + std::max<u32>(binding.arraySize, 1)) {
            continue;
        }
        if (stageFlags != 0 && (binding.stages & stageFlags) == 0) {
            continue;
        }
        return &binding;
    }
    return nullptr;
}

inline std::vector<ReflectedResourceBinding> BuildResolvedResourceReflection(
    const AST* ast,
    const PipelineData* pipeline,
    const PassData* pass,
    const SymbolTableData& symbols,
    const char* sourceBase,
    const IRAnalysis* vertexAnalysis,
    const IRAnalysis* fragmentAnalysis,
    const IRAnalysis* computeAnalysis,
    const ResourceReflectionConfig& config,
    const std::vector<ExplicitSamplerUse>* explicitSamplerUses = nullptr) {

    std::vector<ReflectedResourceBinding> bindings;

    const auto slots = PlanResourceBindings(config, &symbols);
    auto appendResource = [&](const ArenaString& resourceName, u8 declaredIndex) {
        if (pass && !PassAllowsResource(*pass, resourceName.nameHash)) {
            return;
        }

        Symbol* sym = SymbolTable::LookupResource(const_cast<SymbolTableData*>(&symbols), resourceName);
        if (!sym || sym->index >= symbols.resources.count) {
            return;
        }

        const ResourceData& resource = symbols.resources[sym->index];
        const u8 stages = CollectResourceStageFlags(resource, vertexAnalysis, fragmentAnalysis, computeAnalysis);
        if (stages == 0) {
            return;
        }

        std::string name = resourceName.ToString(sourceBase);
        if (name.empty()) {
            name = GetResourceNameByIndex(symbols, sym->index, sourceBase);
        }
        if (name.empty()) {
            return;
        }

        ReflectedResourceBinding binding;
        binding.name = std::move(name);
        binding.type = resource.type;
        binding.set = ResolveResourceSet(resource);
        binding.binding = slots.Binding(resource);
        binding.stages = stages;
        binding.resourceIndex = declaredIndex;
        binding.bindingSlot = static_cast<u8>(resource.bindingIndex);
        binding.arraySize = resource.type == ::ResourceBinding::Texture ? resource.arraySize : 0;
        binding.access = CollectResourceAccess(resource, vertexAnalysis, fragmentAnalysis, computeAnalysis);
        bindings.push_back(std::move(binding));
    };

    if (ast && pipeline && pipeline->resources.count > 0) {
        for (u32 i = 0; i < pipeline->resources.count; i++) {
            const ResourceDeclData& decl = ast->GetResourceDecl(pipeline->resources[i]);
            appendResource(decl.name, decl.resourceIndex);
        }
    } else {
        for (u32 resourceIndex = 0; resourceIndex < symbols.resources.count; resourceIndex++) {
            const ResourceData& resource = symbols.resources[resourceIndex];
            const u8 stages = CollectResourceStageFlags(resource, vertexAnalysis, fragmentAnalysis, computeAnalysis);
            if (stages == 0) {
                continue;
            }

            std::string name = GetResourceNameByIndex(symbols, resourceIndex, sourceBase);
            if (name.empty()) {
                continue;
            }

            ReflectedResourceBinding binding;
            binding.name = std::move(name);
            binding.type = resource.type;
            binding.set = ResolveResourceSet(resource);
            binding.binding = slots.Binding(resource);
            binding.stages = stages;
            binding.bindingSlot = static_cast<u8>(resource.bindingIndex);
            binding.arraySize = resource.type == ::ResourceBinding::Texture ? resource.arraySize : 0;
            binding.access = CollectResourceAccess(resource, vertexAnalysis, fragmentAnalysis, computeAnalysis);
            bindings.push_back(std::move(binding));
        }
    }

    std::sort(bindings.begin(), bindings.end(),
              [](const ReflectedResourceBinding& lhs, const ReflectedResourceBinding& rhs) {
                  if (lhs.set != rhs.set) return lhs.set < rhs.set;
                  if (lhs.binding != rhs.binding) return lhs.binding < rhs.binding;
                  return lhs.name < rhs.name;
              });

    bindings.erase(std::unique(bindings.begin(), bindings.end(),
                               [](const ReflectedResourceBinding& lhs, const ReflectedResourceBinding& rhs) {
                                   return lhs.name == rhs.name &&
                                          lhs.type == rhs.type &&
                                          lhs.set == rhs.set &&
                                          lhs.binding == rhs.binding &&
                                          lhs.stages == rhs.stages;
                               }),
                   bindings.end());

    if (explicitSamplerUses) {
        const auto plan = BuildSeparateSamplerPlan(symbols, *explicitSamplerUses);
        for (auto& binding : bindings) {
            if (binding.bindingSlot >= 32) continue;
            if (binding.type == ::ResourceBinding::Texture && (plan.textures & (1u << binding.bindingSlot)))
                binding.separateImageSampler = true;
            if (binding.type == ::ResourceBinding::Sampler && (plan.samplers & (1u << binding.bindingSlot))) {
                binding.separateImageSampler = true;
                binding.set = 2;
                binding.binding = ResolveSeparateSamplerBinding(symbols, binding.bindingSlot);
            }
        }
        for (const ExplicitSamplerUse& use : *explicitSamplerUses) {
            if (use.samplerBinding == 0xFFFFu) continue;
            ReflectedResourceBinding* textureBinding =
                FindReflectedResourceBinding(bindings, ::ResourceBinding::Texture,
                                             use.textureBinding, use.stageFlags);
            ReflectedResourceBinding* samplerBinding =
                FindReflectedResourceBinding(bindings, ::ResourceBinding::Sampler,
                                             use.samplerBinding, use.stageFlags);
            if (!textureBinding || !samplerBinding) {
                continue;
            }
            if (textureBinding->separateImageSampler) continue;

            if (textureBinding->combinedWith.empty() ||
                textureBinding->combinedWith == samplerBinding->name) {
                textureBinding->combinedSampledImage = true;
                textureBinding->combinedWith = samplerBinding->name;
            }

            if (samplerBinding->combinedWith.empty() ||
                samplerBinding->combinedWith == textureBinding->name) {
                samplerBinding->combinedSampledImage = true;
                samplerBinding->combinedWith = textureBinding->name;
                samplerBinding->set = textureBinding->set;
                samplerBinding->binding = textureBinding->binding;
            }
        }
        for (const auto& use : *explicitSamplerUses) {
            if (use.textureBinding >= 32 || use.samplerBinding != 0xFFFFu ||
                !(plan.defaults & (1u << use.textureBinding))) continue;
            auto* texture = FindReflectedResourceBinding(bindings, ::ResourceBinding::Texture,
                                                        use.textureBinding, use.stageFlags);
            if (!texture) continue;
            std::string textureName = texture->name;
            std::string name = textureName + "__default_sampler";
            auto existing = std::find_if(bindings.begin(), bindings.end(), [&](const auto& binding) {
                return binding.name == name && binding.defaultSamplerFor == textureName;
            });
            if (existing != bindings.end()) { existing->stages |= use.stageFlags; continue; }
            ReflectedResourceBinding binding;
            binding.name = std::move(name);
            binding.type = ::ResourceBinding::Sampler;
            binding.set = 2;
            binding.binding = ResolveDefaultSamplerBinding(symbols, use.textureBinding);
            binding.stages = use.stageFlags;
            binding.separateImageSampler = true;
            binding.defaultSamplerFor = std::move(textureName);
            bindings.push_back(std::move(binding));
        }
        for (const auto& use : *explicitSamplerUses) {
            if (use.textureBinding >= 32 || !(plan.textures & (1u << use.textureBinding))) continue;
            auto* texture = FindReflectedResourceBinding(bindings, ::ResourceBinding::Texture,
                                                        use.textureBinding, use.stageFlags);
            if (!texture) continue;
            const u32 samplerBinding = use.samplerBinding == 0xFFFFu
                ? ResolveDefaultSamplerBinding(symbols, use.textureBinding)
                : ResolveSeparateSamplerBinding(symbols, use.samplerBinding);
            CombinedSamplerUniform uniform;
            uniform.name = "bwsl_tex_" + std::to_string(texture->set) + "_" + std::to_string(texture->binding) +
                "_sampler_2_" + std::to_string(samplerBinding);
            uniform.samplerBinding = samplerBinding;
            uniform.stages = use.stageFlags;
            for (const auto& binding : bindings)
                if (binding.type == ::ResourceBinding::Sampler && binding.set == 2 && binding.binding == samplerBinding)
                    uniform.samplerName = binding.name;
            auto existing = std::find_if(texture->combinedSamplerUniforms.begin(), texture->combinedSamplerUniforms.end(),
                [&](const auto& candidate) { return candidate.name == uniform.name; });
            if (existing == texture->combinedSamplerUniforms.end()) texture->combinedSamplerUniforms.push_back(std::move(uniform));
            else existing->stages |= uniform.stages;
        }
    }

    if (computeAnalysis && computeAnalysis->UsesNumWorkgroups()) {
        ReflectedResourceBinding dispatch;
        dispatch.name = "bwsl_num_workgroups";
        dispatch.type = ::ResourceBinding::UniformBuffer;
        dispatch.set = 3;
        dispatch.binding = 0;
        dispatch.stages = SymbolTable::ShaderStageToBit(ShaderStage::Compute);
        dispatch.hlslOnly = true;
        dispatch.builtin = "num_workgroups";
        dispatch.byteSize = 16;
        bindings.push_back(std::move(dispatch));
    }
    return bindings;
}

inline std::vector<ReflectedAttributeBinding> BuildResolvedAttributeReflection(
    const AST* ast,
    const PipelineData* pipeline,
    const PassData* pass,
    const char* sourceBase,
    const ResourceReflectionConfig* config = nullptr,
    const IRAnalysis* vertex = nullptr) {
    std::vector<ReflectedAttributeBinding> attributes;
    if (!pass) return attributes;
    attributes.reserve(pass->usedAttributes.count);
    for (u32 i = 0; i < pass->usedAttributes.count; i++) {
        const ArenaString& usedAttr = pass->usedAttributes[i];
        ReflectedAttributeBinding entry;
        entry.name = usedAttr.ToString();
        if (entry.name.empty() && sourceBase && !usedAttr.isHashOnly()) {
            entry.name = usedAttr.ToString(sourceBase);
        }
        entry.location = i;
        if (ast && pipeline) {
            for (u32 j = 0; j < pipeline->attributes.count; j++) {
                const NodeRef attrRef = pipeline->attributes[j];
                if (attrRef.Type() != ASTNodeType::ATTRIBUTE_DECL) continue;
                const AttributeDeclData& attr = ast->GetAttributeDecl(attrRef);
                if (attr.name.nameHash == usedAttr.nameHash) {
                    entry.location = attr.attributeIndex;
                    entry.type = attr.dataType.ToString();
                    if (entry.type.empty() && sourceBase && !attr.dataType.isHashOnly()) {
                        entry.type = attr.dataType.ToString(sourceBase);
                    }
                    break;
                }
            }
        }
        if (vertex && config && config->vertexPullingMode != ResourceReflectionConfig::VertexPullingMode::Disabled &&
            entry.location < 16 && (vertex->usedAttributeMask & (1u << entry.location))) {
            entry.bufferSet = config->descriptorSet;
            entry.bufferBinding = config->baseBufferBinding;
            // Separate streams are packed in active location order, independent
            // of the order of the names in the pass's use list.
            if (config->vertexPullingMode == ResourceReflectionConfig::VertexPullingMode::SeparateBuffers)
                entry.bufferBinding += std::popcount(vertex->usedAttributeMask & ((1u << entry.location) - 1));
        }
        attributes.push_back(std::move(entry));
    }
    return attributes;
}

} // namespace BWSL
