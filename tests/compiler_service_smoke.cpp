// Integration check using the same unity build as the CLI.
#define main bwsl_cli_main
#include "../src/bwslc.cpp"
#undef main
#include "core/bwsl_compiler_service_core.h"
#include <cassert>
#include <future>
#include <map>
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

using DescriptorSlots = std::multiset<std::pair<u32, u32>>;

static void CheckOptionalResourceSelection() {
    using namespace BWSL;
    std::string source = "pipeline Features { resources {\n";
    for (u32 i = 0; i < 255; ++i)
        source += "item" + std::to_string(i) + ": float\n";
    source += R"(} pass "P" {
        use resources { item0?, item31?, item32?, item63?, item254? }
        compute "M" [1,1,1] { int n = variants.has_resource_item254 ? 1 : 0; }
    } })";
    CompilationContext context;
    TokenStream stream;
    stream.Init(&context.arena, source.data(), source.size());
    Lexer lexer(source, stream);
    lexer.Tokenize();
    Parser parser;
    parser.Init(&lexer, &stream, &context);
    parser.ParseDocument();
    assert(!parser.hadError);

    VariantSelectionData request, selected;
    request.resourceMask = 1u << 31;
    request.IncludeResource(32);
    request.IncludeResource(254);
    assert(parser.BuildVariantSelection(context.root, &request, 0, false, {}, &selected));
    assert(selected.values.size() == 5);
    for (const auto& feature : selected.values) {
        const auto i = feature.resourceIndex;
        assert(feature.value.boolValue == (i == 31 || i == 32 || i == 254));
    }
    VariantReflectionData reflection;
    assert(parser.BuildVariantReflection(context.root, &selected, &reflection));
    const auto json = SerializeVariantReflectionJson(reflection);
    assert(json.find("\"resourceMaskWords\":[2147483648,1,0,0,0,0,0,1073741824]") != std::string::npos);
    assert(parser.BuildVariantSelection(context.root, nullptr, 0, false, {}, &selected));
    assert(!selected.hasResourceMask && selected.extendedResources.Empty());
    for (const auto& feature : selected.values) assert(feature.value.boolValue);
}

static DescriptorSlots ReadDescriptorSlots(const std::vector<u32>& words) {
    std::map<u32, u32> sets, bindings;
    for (size_t i = 5; i < words.size();) {
        const auto count = words[i] >> 16;
        assert(count && i + count <= words.size());
        if ((words[i] & 0xffffu) == spv::OpDecorate && count >= 4) {
            if (words[i + 2] == spv::DecorationDescriptorSet) sets[words[i + 1]] = words[i + 3];
            if (words[i + 2] == spv::DecorationBinding) bindings[words[i + 1]] = words[i + 3];
        }
        i += count;
    }
    DescriptorSlots slots;
    for (const auto& [id, binding] : bindings) slots.emplace(sets.at(id), binding);
    return slots;
}

static void CheckSparseVertexInputs(const std::filesystem::path& dir) {
    using namespace BWSL;
    std::ofstream(dir / "Streams.bwsl") << R"(pipeline Streams {
        resources { scale: float }
        attributes {
            position: float3 uv: float2 a2: float a3: float a4: float a5: float
            a6: float a7: float a8: float a9: float a10: float a11: float
            a12: float a13: float a14: float axis: float3
        }
        pass "Main" {
            use attributes { axis, uv, position }
            use resources { scale }
            vertex { output.position = float4((attributes.position + attributes.axis) * resources.scale, 1.0); }
            fragment { output.color = float4(resources.scale); }
        }
    })";
    RenderConfig render;
    render.passes.emplace_back().descriptor.pipelineName = "Streams";
    BWSLCompilerServiceCore service;
    service.Initialize(render, 32 * 1024 * 1024, dir.string());
    static_assert(AttributeMask(VertexAttributeType::CUSTOM_15) == 0x8000);
    u16 resolvedMask = 0;
    assert(service.ResolveAttributeMask("Streams", {"axis", "position", "position", "color"}, resolvedMask));
    assert(resolvedMask == 0x8001);
    assert(service.ResolveAttributeMask("Streams", {"uv", "axis", "a7"}, resolvedMask));
    assert(resolvedMask == 0x8082);
    assert(!service.ResolveAttributeMask("Unknown", {"position"}, resolvedMask) && resolvedMask == 0);
    const std::vector<VertexAttributeType> inputs{VertexAttributeType::CUSTOM_15,
                                                  VertexAttributeType::POSITION};
    CompilationConfig config;
    for (auto mask : {0, 1, 0x8000, 0x8001, 0x8003, 0xffff}) {
        for (bool shifted : {false, true}) {
            const u32 base = config.vertexPulling.baseBufferBinding = shifted ? 5 : 0;
            const u32 set = config.vertexPulling.descriptorSet = shifted ? 2 : 0;
            const u32 scale = shifted ? 0u : std::popcount(static_cast<unsigned>(mask | 0x8001));
            const auto* v = service.GetOrCompileVariant("Streams", "Main", mask, config);
            assert(v && v->attributeMask == mask && v->attributeBindings.size() == 2);
            if (mask == 0x8001)
                assert(v == service.GetOrCompileVariant("Streams", "Main", inputs, config));
            for (u32 i = 0; i < 2; ++i) {
                const auto& attr = v->attributeBindings[i];
                assert(attr.set == set && attr.binding == base + i);
                assert(attr.type == inputs[1 - i] && attr.location == i * 15);
            }
            assert(v->resources.size() == 1 && v->resources[0].name == "scale");
            assert(v->resources[0].set == 0 && v->resources[0].binding == scale);
            const DescriptorSlots vertex{{set, base}, {set, base + 1}, {0, scale}};
            const DescriptorSlots fragment{{0, scale}};
            assert(ReadDescriptorSlots(v->vertexSpirv) == vertex);
            assert(ReadDescriptorSlots(v->fragmentSpirv) == fragment);
        }
    }
}

static void CompileVertexDraws(const std::filesystem::path& dir) {
    using namespace BWSL;
    // The parser selects the last pipeline in a document as its root.
    std::ofstream(dir / "Packed.bwsl") << R"(pipeline Preview {
        attributes { position: float2 }
        pass "Thumbnail" { vertex { output.position = float4(1.0); } }
    }
    pipeline Packed {
        using Words = uint4
        using Flags = Words
        attributes { position: float3 unused: float2 }
        // These names share a hash. Each must fetch its own type and stream.
        attributes { costarring: int2 liquid: Flags }
        attributes { weight: float }
        pass "Main" {
            use attributes { weight, liquid, position, costarring }
            vertex {
                output.position = float4(attributes.position, 1.0);
                int2 d = attributes.costarring;
                uint4 f = attributes.liquid;
                uint code = (f.x >> 31u) + f.y + 2u * f.z + 4u * f.w;
                output.channels = float4(float(d.x - d.y), float(code), attributes.weight, 1.0);
            }
            fragment { output.color = input.channels; }
        }
    })";
    RenderConfig render;
    render.passes.emplace_back().descriptor.pipelineName = "Packed";
    BWSLCompilerServiceCore service;
    service.Initialize(render, 32 * 1024 * 1024, dir.string());
    assert(!service.GetOrCompileVariant("Packed", "Thumbnail", 0));
    for (bool unified : {false, true}) for (bool optimized : {false, true}) {
        CompilationConfig config;
        if (unified) config.vertexPulling.mode = VertexInputMode::UnifiedWithOffsets;
        config.vertexPulling.baseBufferBinding = 3;
        if (!optimized) config.optimizations.enabled = 0;
        const auto* v = service.GetOrCompileVariant("Packed", "Main", 0x1d, config);
        assert(v && v->attributeBindings.size() == 4);
        DescriptorSlots expected{{0, 3}, {0, 4}};
        if (!unified) {
            expected.emplace(0, 5);
            expected.emplace(0, 6);
        }
        assert(ReadDescriptorSlots(v->vertexSpirv) == expected);
        for (u32 i = 0; i < 4; ++i) {
            const auto& binding = v->attributeBindings[i];
            assert(binding.location == (i == 0 ? 0 : i + 1));
            assert(binding.binding == (unified ? 3 : 3 + i));
        }
        const std::string name = std::string(unified ? "unified" : "separate") + (optimized ? "-on" : "-off");
        auto write = [&](const char* suffix, const std::vector<u32>& words) {
            std::ofstream file(dir / (name + suffix), std::ios::binary);
            file.write(reinterpret_cast<const char*>(words.data()), words.size() * sizeof(u32));
            assert(file);
        };
        write(".vert.spv", v->vertexSpirv);
        write(".frag.spv", v->fragmentSpirv);
    }
}

static void CompileOptionalDraws(const std::filesystem::path& dir) {
    using namespace BWSL;
    auto source = dir / "Optional.bwsl";
    auto writeShader = [&](const char* rule) {
        std::ofstream(source) << R"(pipeline Optional {
            attributes { position: float2 unused: float weight: float }
            variants { enabled: bool = true; )" << rule << R"( }
            weighted :: () -> fragment_function {
                fragment { output.color = float4(input.score, 7.0, 3.0, 1.0); }
            }
            flatFragment :: () -> fragment_function {
                fragment { output.color = float4(input.score, 13.0, 3.0, 1.0); }
            }
            pass "Draw" {
                use attributes { position, weight? }
                vertex {
                    output.position = float4(attributes.position, 0.0, 1.0);
                    float score = 11.0;
                    if (variants.has_weight) {
                        score = attributes.weight * (variants.enabled ? 3.0 : 4.0);
                    }
                    output.score = score;
                }
                fragment = variants.has_weight ? weighted() : flatFragment()
            }
        })";
    };
    writeShader("");
    RenderConfig render;
    render.passes.emplace_back().descriptor.pipelineName = "Optional";
    BWSLCompilerServiceCore service;
    service.Initialize(render, 32 * 1024 * 1024, dir.string());
    for (bool optimized : {true, false}) {
        CompilationConfig config;
        if (!optimized) config.optimizations.enabled = 0;
        for (u16 mask : {1, 5}) {
            const auto* v = service.GetOrCompileVariant("Optional", "Draw", mask, config);
            assert(v && v->attributeBindings.size() == (mask == 1 ? 1 : 2));
            assert(v == service.GetOrCompileVariant("Optional", "Draw", mask, config));
            if (mask == 5) assert(v->attributeBindings[1].location == 2);
            const auto name = std::string(mask == 1 ? "base" : "weighted") + (optimized ? "-on" : "-off");
            assert(WriteBinaryFile(dir / (name + ".vert.spv"), v->vertexSpirv));
            assert(WriteBinaryFile(dir / (name + ".frag.spv"), v->fragmentSpirv));
        }
    }

    // Reload changes which selections are legal. One illegal mask must
    // neither reuse stale results nor prevent a different legal request.
    writeShader("rules { require enabled -> has_weight; }");
    service.HandleFileChange(source.string());
    assert(!service.GetOrCompileVariant("Optional", "Draw", 1));
    assert(service.GetOrCompileVariant("Optional", "Draw", 5));
    writeShader("");
    service.HandleFileChange(source.string());
    assert(service.GetOrCompileVariant("Optional", "Draw", 1));
}

static void CompileComputeDispatches(const std::filesystem::path& dir) {
    using namespace BWSL;
    // A pass with the same name in an earlier pipeline must not win.
    std::ofstream(dir / "Work.bwsl") << R"(pipeline Preview {
        pass "Run" { compute "Main" [1,1,1] {} }
    }
    pipeline Work {
        resources { values: buffer<uint> result: buffer<uint> spare: float }
        pass "Run" {
            use resources { result, spare, values? }
            compute "Main" [4,2,2] {
                uint3 p = input.global_id;
                uint i = p.x + 8u * (p.y + 2u * p.z);
                if (variants.has_resource_values) {
                    resources.result[i] = 3u * resources.values[i] + i;
                } else {
                    resources.result[i] = 99u;
                }
            }
        }
        pass "Empty" {}
        pass "Invalid" { compute "Main" [1,1,1] { int invalid = true; } }
    })";
    RenderConfig render;
    auto& pass = render.passes.emplace_back();
    pass.descriptor.pipelineName = "Work";
    pass.name = "Run";
    BWSLCompilerServiceCore service;
    service.Initialize(render, 32 * 1024 * 1024, dir.string());
    service.PrecompileCommonVariants();
    assert(!service.GetOrCompileVariant("Work", "Empty", 0));
    assert(!service.GetOrCompileVariant("Work", "Invalid", 0));

    for (bool optimized : {true, false}) {
        CompilationConfig config;
        if (!optimized) {
            config.optimizations.enabled = 0;
            config.vertexPulling.mode = VertexInputMode::UnifiedWithOffsets;
            config.vertexPulling.baseBufferBinding = 5;
        }
        const u16 mask = optimized ? 0 : 7;
        const auto* v = service.GetOrCompileVariant("Work", "Run", mask, config);
        assert(v && !v->computeSpirv.empty() && v->vertexSpirv.empty() && v->fragmentSpirv.empty());
        assert(v == service.GetOrCompileVariant("Work", "Run", mask, config));
        assert(v->workgroupSizeX == 4 && v->workgroupSizeY == 2 && v->workgroupSizeZ == 2);
        assert(v->attributeBindings.empty() && v->resources.size() == 2);
        const DescriptorSlots expected{{1, 0}, {1, 1}};
        assert(ReadDescriptorSlots(v->computeSpirv) == expected);
        for (const auto& resource : v->resources) {
            assert(resource.stages == SymbolTable::ShaderStageToBit(ShaderStage::Compute));
            assert(resource.set == 1 && resource.binding < 2);
            assert(resource.name == (resource.binding ? "result" : "values"));
            assert(resource.access == (resource.binding ? ResourceAccessMode::WriteOnly
                                                        : ResourceAccessMode::ReadOnly));
        }
        std::ofstream file(dir / (optimized ? "compute-on.spv" : "compute-off.spv"), std::ios::binary);
        file.write(reinterpret_cast<const char*>(v->computeSpirv.data()), v->computeSpirv.size() * sizeof(u32));
        assert(file.good());
    }
}

static void CheckVariantCache(const std::filesystem::path& dir) {
    using namespace BWSL;
    const std::string prefix(128, 'p');
    const auto path = dir / "Variants.bwsl";
    std::ofstream(path)
        << R"(pipeline Variants {
            attributes { position: float3 }
            pass "Main" { use attributes { position }
                vertex { output.position = float4(attributes.position, 1.0); }
            }
            pass ")" << prefix << R"(A" { vertex { output.position = float4(1.0); } }
            pass ")" << prefix << R"(B" { vertex { output.position = float4(2.0); } }
        })";
    RenderConfig render;
    auto& pass = render.passes.emplace_back();
    pass.name = "Main";
    pass.descriptor.pipelineName = "Variants";
    BWSLCompilerServiceCore service;
    service.Initialize(render, 32 * 1024 * 1024, dir.string());
    auto get = [&](const CompilationConfig& config, u16 mask = 1) {
        auto* v = service.GetOrCompileVariant("Variants", "Main", mask, config);
        assert(v && !v->vertexSpirv.empty() && v->attributeMask == mask);
        return v;
    };

    CompilationConfig config;
    auto* original = get(config);
    assert(original->variantKey == "Variants.Main.0x01");
    config.vertexPulling.attributeMask = 7; // the explicit mask takes precedence
    assert(get(config) == original);
    assert(get(config, 7) != original);
    config.vertexPulling.baseBufferBinding = 5;
    auto* shifted = get(config);
    assert(shifted != original && shifted->vertexSpirv != original->vertexSpirv);
    config.vertexPulling.descriptorSet = 2;
    auto* moved = get(config);
    assert(moved != shifted && moved->vertexSpirv != shifted->vertexSpirv);
    config.optimizations.enabled = 0;
    auto* unoptimized = get(config);
    assert(unoptimized != moved);
    config.targetBackend = TargetBackend::Metal;
    auto* metal = get(config);
    assert(metal != unoptimized);
    config.validateSpirv = false;
    auto* unchecked = get(config);
    assert(unchecked != metal && get(config) == unchecked);
    const auto expected = unchecked->vertexSpirv;
    const auto key = unchecked->variantKey;

    auto* a = service.GetOrCompileVariant("Variants", prefix + "A", 0);
    auto* b = service.GetOrCompileVariant("Variants", prefix + "B", 0);
    assert(a && b && a != b && a->vertexSpirv != b->vertexSpirv);
    CompilationConfig unified;
    unified.vertexPulling.mode = VertexInputMode::UnifiedWithOffsets;
    auto* differentMode = service.GetOrCompileVariant("Variants", prefix + "A", 0, unified);
    assert(differentMode && differentMode != a);

    auto* common = get({}, 7);
    const auto count = common->attributeBindings.size();
    service.PrecompileCommonVariants();
    service.PrecompileCommonVariants();
    assert(get({}, 7) == common && common->attributeBindings.size() == count);
    service.HandleFileChange(path.string());
    auto* reloaded = get(config);
    assert(reloaded->variantKey == key && reloaded->vertexSpirv == expected);
    assert(get({}) != reloaded);

    // A once-used variant must also reload immediately, before the next request.
    service.Initialize(render, 32 * 1024 * 1024, dir.string());
    assert(get(config)->vertexSpirv == expected);
    service.HandleFileChange(path.string());
    std::ofstream(path) << "pipeline Replaced {}";
    assert(get(config)->vertexSpirv == expected);
    service.Initialize(render, 32 * 1024 * 1024, (dir / "missing").string());
    assert(!service.HasPipeline("Variants"));
}

static void CheckConcurrentValidation(const std::vector<u32>& vertex) {
    // Independent compilations can validate different modules for the same
    // stage at once. Each result must describe its own words.
    const std::vector<u32> incomplete(vertex.begin(), vertex.begin() + 5);
    std::vector<std::future<void>> tasks;
    for (unsigned n = 0; n < 4; ++n) {
        tasks.emplace_back(std::async(std::launch::async, [&, n]() {
            for (unsigned i = 0; i < 4; ++i) {
                bool valid = (i + n) % 2 == 0;
                auto result = BWSL::ValidateSpirvBinary(valid ? vertex : incomplete, "vertex");
                assert(result.empty() == valid);
            }
        }));
    }
    for (auto& task : tasks) task.get();
}

int main(int argc, char** argv) {
    CheckResourceBindings();
    CheckOptionalResourceSelection();
    assert(argc == 2);
    std::filesystem::path dir = argv[1];
    std::filesystem::create_directories(dir);
    CheckVariantCache(dir);
    CheckSparseVertexInputs(dir);
    CompileVertexDraws(dir);
    CompileOptionalDraws(dir);
    CompileComputeDispatches(dir);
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
    CheckConcurrentValidation(valid->vertexSpirv);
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
