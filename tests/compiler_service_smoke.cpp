// Integration check using the same unity build as the CLI.
#define main bwsl_cli_main
#include "../src/bwslc.cpp"
#undef main
#include "core/bwsl_compiler_service_core.h"
#include <cassert>
#include <set>

// Service clients can choose the pulling set and start index. Try layouts
// on either side of Metal's capacity, including a start inside an array.
static void CheckResourceBindings() {
    ResourceData resources[24]{};
    resources[0].type = ResourceBinding::Texture;
    resources[0].arraySize = 3;
    for (u32 i = 1; i < 24; ++i) {
        resources[i].type = i % 2 ? ResourceBinding::UniformBuffer : ResourceBinding::StorageBuffer;
        resources[i].bindingIndex = i + 8;
    }
    SymbolTableData table{};
    table.resources.data = resources;
    table.resources.count = 24;
    ResourceReflectionConfig config;
    config.vertexPullingMode = ResourceReflectionConfig::VertexPullingMode::SeparateBuffers;
    for (u32 count = 0; count <= 16; ++count) {
        config.attributeMask = static_cast<u16>((1u << count) - 1);
        for (u32 base : {0u, 2u, 10u}) for (u32 set : {0u, 1u}) {
            config.baseBufferBinding = base;
            config.descriptorSet = set;
            const auto plan = PlanResourceBindings(config, &table);
            assert(plan.set0[1] == plan.set0[0] + 1 && plan.set0[2] == plan.set0[0] + 2);
            std::set<u32> buffers;
            for (u32 i = 0; i < count; ++i) buffers.insert(base + i);
            for (u32 i = 1; i < 24; ++i) {
                const u32 binding = plan.Binding(resources[i]);
                buffers.insert(binding);
                if (resources[i].type == ResourceBinding::UniformBuffer)
                    assert(binding < plan.set0[0] || binding >= plan.set0[0] + 3);
            }
            assert(buffers.size() == count + 23);
            assert((*buffers.rbegin() >= 31) == (buffers.size() > 31));
        }
    }
}

int main(int argc, char** argv) {
    CheckResourceBindings();
    assert(argc == 2);
    std::filesystem::path dir = argv[1];
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "Good.bwsl") << "pipeline Good { pass \"Main\" { vertex { output.position=float4(1.0); } fragment { output.color=float4(2.0); } } }";
    std::ofstream(dir / "Bad.bwsl") << "pipeline Bad { pass \"Main\" { vertex { int[2] a; output.position=float4(a[1+2]); } } }";
    std::ofstream(dir / "UnknownName.bwsl") << "pipeline UnknownName { unused :: () -> float { return missingName; } pass \"Main\" { vertex { output.position=float4(1.0); } } }";
    // Struct `t_atlas` clashes with t_atlas, the GL name of texture `atlas`.
    std::ofstream(dir / "GLNameClash.bwsl") << "pipeline GLNameClash { struct t_atlas { float x; }; resources { atlas: texture2D } pass \"Main\" { use resources { atlas } vertex { output.position=float4(1.0); } fragment { output.color=sample(resources.atlas, float2(0.5)); } } }";
    std::ofstream(dir / "Varyings.bwsl") << "pipeline Varyings { pass \"Main\" { vertex { output.position=float4(1.0); output.uv=float2(0.5); output.tint=float4(0.25); } fragment { output.color=input.tint+float4(input.uv,0.0,1.0); } } }";
    std::ofstream(dir / "VaryingNameClash.bwsl") << "pipeline VaryingNameClash { struct v_uv { float x; } pass \"Main\" { vertex { output.position=float4(1.0); output.uv=float2(0.5); } fragment { output.color=float4(input.uv,0.0,1.0); } } }";
    std::ofstream(dir / "Shadowing.bwsl") << "pipeline Shadowing { helper :: (float value) -> float { { float value=2.0; } return value; } pass \"Main\" { vertex { output.position=float4(helper(1.0)); } fragment { output.color=float4(1.0); } } }";
    RenderConfig config;
    for (auto name : {"Good", "Bad", "UnknownName", "GLNameClash", "Varyings", "VaryingNameClash",
                      "LoweringOverflow", "SSAOverflow", "Shadowing"}) {
        RenderConfig::PassData pass;
        pass.name = "Main";
        pass.descriptor.pipelineName = name;
        config.passes.push_back(pass);
    }
    BWSL::BWSLCompilerServiceCore service;
    service.Initialize(config, 32 * 1024 * 1024, dir.string());
    auto* shadowing = service.GetOrCompileVariant("Shadowing", "Main", 0);
    assert(shadowing && !shadowing->vertexSpirv.empty() && !shadowing->fragmentSpirv.empty());
    assert(service.GetOrCompileVariant("Shadowing", "Main", 0) == shadowing);
    auto* valid = service.GetOrCompileVariant("Good", "Main", 0);
    assert(valid && !valid->vertexSpirv.empty() && !valid->fragmentSpirv.empty());
    assert(service.GetOrCompileVariant("Good", "Main", 0) == valid);
    for (int i=0; i<2; ++i) assert(service.GetOrCompileVariant("Bad", "Main", 0) == nullptr);
    for (int i=0; i<2; ++i) assert(service.GetOrCompileVariant("UnknownName", "Main", 0) == nullptr);
    assert(service.GetOrCompileVariant("GLNameClash", "Main", 0) == nullptr);
    auto* varyings = service.GetOrCompileVariant("Varyings", "Main", 0);
    assert(varyings && !varyings->vertexSpirv.empty() && !varyings->fragmentSpirv.empty());
    auto hasName = [](const std::vector<u32>& words, const char* name) {
        for (size_t i = 5; i < words.size();) {
            u32 count = words[i] >> 16;
            if (count == 0 || i + count > words.size()) return false;
            if ((words[i] & 0xFFFF) == spv::OpName && count >= 3 &&
                strcmp(reinterpret_cast<const char*>(&words[i + 2]), name) == 0) return true;
            i += count;
        }
        return false;
    };
    for (const char* name : {"v_uv", "v_tint"}) {
        assert(hasName(varyings->vertexSpirv, name));
        assert(hasName(varyings->fragmentSpirv, name));
    }
    assert(service.GetOrCompileVariant("VaryingNameClash", "Main", 0) == nullptr);
    assert(service.GetOrCompileVariant("LoweringOverflow", "Main", 0) == nullptr);
    assert(service.GetOrCompileVariant("SSAOverflow", "Main", 0) == nullptr);
    service.HandleFileChange((dir / "Good.bwsl").string());
    assert(service.GetOrCompileVariant("Good", "Main", 0));
    std::puts("Compiler service valid/cache/reload/lowering-error/gl-name checks: PASS");
}
