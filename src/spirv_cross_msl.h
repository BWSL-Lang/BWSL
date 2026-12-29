#pragma once

// Include the selected SPIRV-Cross spirv_msl.hpp before this header. The
// standalone wrapper and the Objective-C++ middleware use the same layout.
namespace spirv_cross_wrapper {

inline bool RequiresDouble(const spirv_cross::CompilerMSL& compiler) {
    for (auto cap : compiler.get_declared_capabilities())
        if (cap == spv::CapabilityFloat64) return true;
    return false;
}

inline uint32_t DescriptorCount(const spirv_cross::CompilerMSL& compiler,
                                const spirv_cross::Resource& resource) {
    const auto& type = compiler.get_type(resource.type_id);
    return type.array.empty() ? 1u : type.array[0];
}

// Metal has separate buffer, texture and sampler tables. A combined image
// keeps its texture slot but needs its own free run in the sampler table.
// Report layout errors without throwing, including in the WebAssembly build.
inline std::string PreserveBindingIndices(spirv_cross::CompilerMSL& compiler,
                                          spv::ExecutionModel stage,
                                          const spirv_cross::ShaderResources& resources) {
    auto binding = [&](const spirv_cross::Resource& res) {
        return compiler.get_decoration(res.id, spv::DecorationBinding);
    };
    auto add = [&](const spirv_cross::Resource& res, uint32_t sampler) {
        spirv_cross::MSLResourceBinding mapping;
        mapping.stage = stage;
        mapping.desc_set = compiler.get_decoration(res.id, spv::DecorationDescriptorSet);
        mapping.binding = binding(res);
        mapping.msl_buffer = mapping.msl_texture = mapping.binding;
        mapping.msl_sampler = sampler;
        compiler.add_msl_resource_binding(mapping);
    };

    for (const auto* buffers : {&resources.uniform_buffers, &resources.storage_buffers}) {
        for (const auto& res : *buffers) {
            if (binding(res) >= 31)
                return "error: Metal supports buffer bindings 0 through 30; reduce buffer resources or vertex-pulling attributes";
            add(res, binding(res));
        }
    }
    for (const auto& res : resources.separate_images) add(res, binding(res));
    for (const auto& res : resources.storage_images) add(res, binding(res));

    bool used[16] = {};
    auto reserve = [&](uint32_t first, uint32_t count) {
        if (first >= 16 || count == 0 || count > 16 - first) return false;
        for (uint32_t i = 0; i < count; ++i)
            if (used[first + i]) return false;
        for (uint32_t i = 0; i < count; ++i) used[first + i] = true;
        return true;
    };
    for (const auto& res : resources.separate_samplers) {
        if (!reserve(binding(res), DescriptorCount(compiler, res)))
            return "error: Metal supports sampler bindings 0 through 15";
        add(res, binding(res));
    }
    for (const auto& res : resources.sampled_images) {
        const auto count = DescriptorCount(compiler, res);
        uint32_t first = 0;
        while (first < 16 && !reserve(first, count)) ++first;
        if (first == 16) return "error: Metal supports at most 16 active samplers";
        add(res, first);
    }
    return {};
}

} // namespace spirv_cross_wrapper
